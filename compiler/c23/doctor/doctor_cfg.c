#include "doctor/doctor.h"
#include "instance/instance.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

VexLiveness VexDoctor_joinLiveness(VexLiveness a, VexLiveness b)
{
    if (a == VEX_LIVENESS_UNINIT) {
        return b;
    }
    if (b == VEX_LIVENESS_UNINIT) {
        return a;
    }
    if (a == VEX_LIVENESS_ALIVE && b == VEX_LIVENESS_ALIVE) {
        return VEX_LIVENESS_ALIVE;
    }
    if (a == VEX_LIVENESS_DECONSTRUCTED && b == VEX_LIVENESS_DECONSTRUCTED) {
        return VEX_LIVENESS_DECONSTRUCTED;
    }
    return VEX_LIVENESS_MAYBE_DEAD;
}

VexCloseState VexDoctor_joinClose(VexCloseState a, VexCloseState b)
{
    if (a == VEX_CLOSE_UNINIT) {
        return b;
    }
    if (b == VEX_CLOSE_UNINIT) {
        return a;
    }
    if (a == VEX_CLOSE_OPEN && b == VEX_CLOSE_OPEN) {
        return VEX_CLOSE_OPEN;
    }
    if (a == VEX_CLOSE_CLOSED && b == VEX_CLOSE_CLOSED) {
        return VEX_CLOSE_CLOSED;
    }
    return VEX_CLOSE_MAYBE_CLOSED;
}

VexNullState VexDoctor_joinNull(VexNullState a, VexNullState b)
{
    if (a == VEX_NULL_NON_NULL && b == VEX_NULL_NON_NULL) {
        return VEX_NULL_NON_NULL;
    }
    if (a == VEX_NULL_DEFINITELY_NULL && b == VEX_NULL_DEFINITELY_NULL) {
        return VEX_NULL_DEFINITELY_NULL;
    }
    return VEX_NULL_MAYBE_NULL;
}

static bool VexDoctor_isClassHandleType(readonly VexOverseer *ov, VexStr typeName, bool isSlice)
{
    if (isSlice) {
        return true;
    }
    if (typeName.len == 0u ||
        VexStr_equalsC(typeName, "string") ||
        VexStr_equalsC(typeName, "Class") ||
        VexStr_equalsC(typeName, "fn")) {
        return false;
    }
    readonly VexFile *cls = vex_overseer_find_class(ov, typeName);
    if (!cls || (*cls).isPrimitive || (*cls).isScalar) {
        return false;
    }
    return vex_overseer_has_struct(ov, cls) || (*cls).isAbstract;
}

static u32 VexDoctor_newBlock(VexDocCfgBuilder *b)
{
    if ((*b).cfg.blockCount >= (*b).cfg.blockCap) {
        bytes nextCap = (*b).cfg.blockCap == 0u ? 16u : (*b).cfg.blockCap * 2u;
        VexCfgBlock *nb = (VexCfgBlock*) VexCompilerArena_alloc(
            (*b).arena, nextCap * sizeof(VexCfgBlock));
        if ((*b).cfg.blockCount > 0u) {
            memcpy(nb, (*b).cfg.blocks, (*b).cfg.blockCount * sizeof(VexCfgBlock));
        }
        (*b).cfg.blocks = nb;
        (*b).cfg.blockCap = nextCap;
    }
    u32 id = (u32) (*b).cfg.blockCount;
    VexCfgBlock *blk = &(*b).cfg.blocks[id];
    memset(blk, 0, sizeof(VexCfgBlock));
    (*blk).id = id;
    (*b).cfg.blockCount = (*b).cfg.blockCount + 1u;
    return id;
}

static fn VexDoctor_addStmt(VexDocCfgBuilder *b, u32 blockId, readonly VexStmt *s)
{
    VexCfgBlock *blk = &(*b).cfg.blocks[blockId];
    if ((*blk).terminated) {
        return;
    }
    if ((*blk).stmtCount >= (*blk).stmtCap) {
        bytes nextCap = (*blk).stmtCap == 0u ? 8u : (*blk).stmtCap * 2u;
        VexStmt *readonly *ns = (VexStmt *readonly *) VexCompilerArena_alloc(
            (*b).arena, nextCap * sizeof(VexStmt*));
        if ((*blk).stmtCount > 0u) {
            memcpy((any) ns, (readonly any) (*blk).stmts, (*blk).stmtCount * sizeof(VexStmt*));
        }
        (*blk).stmts = ns;
        (*blk).stmtCap = nextCap;
    }
    ((readonly VexStmt **) (*blk).stmts)[(*blk).stmtCount] = s;
    (*blk).stmtCount = (*blk).stmtCount + 1u;
}

static fn VexDoctor_addEdge(VexDocCfgBuilder *b, u32 fromId, u32 toId, VexEdgeKind kind)
{
    VexCfgBlock *blk = &(*b).cfg.blocks[fromId];
    for (bytes i = 0u; i < (*blk).edgeCount; i++) {
        if ((*blk).edges[i].targetBlock == toId && (*blk).edges[i].kind == kind) {
            return;
        }
    }
    if ((*blk).edgeCount >= (*blk).edgeCap) {
        bytes nextCap = (*blk).edgeCap == 0u ? 4u : (*blk).edgeCap * 2u;
        VexCfgEdge *ne = (VexCfgEdge*) VexCompilerArena_alloc(
            (*b).arena, nextCap * sizeof(VexCfgEdge));
        if ((*blk).edgeCount > 0u) {
            memcpy(ne, (*blk).edges, (*blk).edgeCount * sizeof(VexCfgEdge));
        }
        (*blk).edges = ne;
        (*blk).edgeCap = nextCap;
    }
    (*blk).edges[(*blk).edgeCount].targetBlock = toId;
    (*blk).edges[(*blk).edgeCount].kind = kind;
    (*blk).edgeCount = (*blk).edgeCount + 1u;
}

static fn VexDoctor_pushTarget(VexDocCfgBuilder *b, u32 contTarget, u32 brkTarget, bool isSwitch)
{
    if ((*b).targetDepth < 64u) {
        (*b).targets[(*b).targetDepth].continueTarget = contTarget;
        (*b).targets[(*b).targetDepth].breakTarget = brkTarget;
        (*b).targets[(*b).targetDepth].isSwitch = isSwitch;
        (*b).targetDepth = (*b).targetDepth + 1u;
    }
}

static fn VexDoctor_popTarget(VexDocCfgBuilder *b)
{
    if ((*b).targetDepth > 0u) {
        (*b).targetDepth = (*b).targetDepth - 1u;
    }
}

static bool VexDoctor_isSystemCrashExpr(readonly VexExpr *e)
{
    if (!e || (*e).kind != VEX_EXPR_CALL || !(*e).as.call.callee) {
        return false;
    }
    readonly VexExpr *cal = (*e).as.call.callee;
    if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
        (*(*cal).as.member.object).kind == VEX_EXPR_IDENT &&
        VexStr_equalsC((*(*cal).as.member.object).as.lit, "System") &&
        VexStr_equalsC((*cal).as.member.field, "crash")) {
        return true;
    }
    return false;
}

static u32 VexDoctor_buildStmts(VexDocCfgBuilder *b, u32 curBlock,
                                VexStmt *readonly *stmts, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s || (*b).cfg.blocks[curBlock].terminated) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_IF: {
                u32 thenBlk = VexDoctor_newBlock(b);
                u32 elseBlk = (*s).as.ifStmt.elseCount > 0u ? VexDoctor_newBlock(b) : 0u;
                u32 mergeBlk = VexDoctor_newBlock(b);
                u32 falseTarget = (*s).as.ifStmt.elseCount > 0u ? elseBlk : mergeBlk;

                (*b).cfg.blocks[curBlock].branchCond = (*s).as.ifStmt.cond;
                (*b).cfg.blocks[curBlock].trueTarget = thenBlk;
                (*b).cfg.blocks[curBlock].falseTarget = falseTarget;
                (*b).cfg.blocks[curBlock].hasBranchCond = true;

                VexDoctor_addEdge(b, curBlock, thenBlk, VEX_EDGE_FALLTHROUGH);
                VexDoctor_addEdge(b, curBlock, falseTarget, VEX_EDGE_FALLTHROUGH);
                (*b).cfg.blocks[curBlock].terminated = true;

                u32 thenEnd = VexDoctor_buildStmts(b, thenBlk,
                                                   (*s).as.ifStmt.thenStmts,
                                                   (*s).as.ifStmt.thenCount);
                if (!(*b).cfg.blocks[thenEnd].terminated) {
                    VexDoctor_addEdge(b, thenEnd, mergeBlk, VEX_EDGE_FALLTHROUGH);
                }

                if ((*s).as.ifStmt.elseCount > 0u) {
                    u32 elseEnd = VexDoctor_buildStmts(b, elseBlk,
                                                       (*s).as.ifStmt.elseStmts,
                                                       (*s).as.ifStmt.elseCount);
                    if (!(*b).cfg.blocks[elseEnd].terminated) {
                        VexDoctor_addEdge(b, elseEnd, mergeBlk, VEX_EDGE_FALLTHROUGH);
                    }
                }
                curBlock = mergeBlk;
                break;
            }

            case VEX_STMT_WHILE: {
                u32 hdrBlk = VexDoctor_newBlock(b);
                u32 bodyBlk = VexDoctor_newBlock(b);
                u32 exitBlk = VexDoctor_newBlock(b);

                VexDoctor_addEdge(b, curBlock, hdrBlk, VEX_EDGE_FALLTHROUGH);
                (*b).cfg.blocks[curBlock].terminated = true;

                (*b).cfg.blocks[hdrBlk].branchCond = (*s).as.whileStmt.cond;
                (*b).cfg.blocks[hdrBlk].trueTarget = bodyBlk;
                (*b).cfg.blocks[hdrBlk].falseTarget = exitBlk;
                (*b).cfg.blocks[hdrBlk].hasBranchCond = true;
                VexDoctor_addEdge(b, hdrBlk, bodyBlk, VEX_EDGE_FALLTHROUGH);
                VexDoctor_addEdge(b, hdrBlk, exitBlk, VEX_EDGE_FALLTHROUGH);
                (*b).cfg.blocks[hdrBlk].terminated = true;

                VexDoctor_pushTarget(b, hdrBlk, exitBlk, false);
                u32 bodyEnd = VexDoctor_buildStmts(b, bodyBlk,
                                                   (*s).as.whileStmt.body,
                                                   (*s).as.whileStmt.bodyCount);
                VexDoctor_popTarget(b);
                if (!(*b).cfg.blocks[bodyEnd].terminated) {
                    VexDoctor_addEdge(b, bodyEnd, hdrBlk, VEX_EDGE_CONTINUE);
                }
                curBlock = exitBlk;
                break;
            }

            case VEX_STMT_FOR_C: {
                VexDoctor_addStmt(b, curBlock, s);
                u32 condBlk = VexDoctor_newBlock(b);
                u32 bodyBlk = VexDoctor_newBlock(b);
                u32 stepBlk = VexDoctor_newBlock(b);
                u32 exitBlk = VexDoctor_newBlock(b);

                VexDoctor_addEdge(b, curBlock, condBlk, VEX_EDGE_FALLTHROUGH);
                (*b).cfg.blocks[curBlock].terminated = true;

                if ((*s).as.forC.cond) {
                    (*b).cfg.blocks[condBlk].branchCond = (*s).as.forC.cond;
                    (*b).cfg.blocks[condBlk].trueTarget = bodyBlk;
                    (*b).cfg.blocks[condBlk].falseTarget = exitBlk;
                    (*b).cfg.blocks[condBlk].hasBranchCond = true;
                }
                VexDoctor_addEdge(b, condBlk, bodyBlk, VEX_EDGE_FALLTHROUGH);
                VexDoctor_addEdge(b, condBlk, exitBlk, VEX_EDGE_FALLTHROUGH);
                (*b).cfg.blocks[condBlk].terminated = true;

                VexDoctor_pushTarget(b, stepBlk, exitBlk, false);
                u32 bodyEnd = VexDoctor_buildStmts(b, bodyBlk,
                                                   (*s).as.forC.body,
                                                   (*s).as.forC.bodyCount);
                VexDoctor_popTarget(b);
                if (!(*b).cfg.blocks[bodyEnd].terminated) {
                    VexDoctor_addEdge(b, bodyEnd, stepBlk, VEX_EDGE_FALLTHROUGH);
                }

                if ((*s).as.forC.stepStmt) {
                    VexDoctor_addStmt(b, stepBlk, (*s).as.forC.stepStmt);
                } else if ((*s).as.forC.step) {
                    (*b).cfg.blocks[stepBlk].stepExpr = (*s).as.forC.step;
                }
                VexDoctor_addEdge(b, stepBlk, condBlk, VEX_EDGE_CONTINUE);
                (*b).cfg.blocks[stepBlk].terminated = true;

                curBlock = exitBlk;
                break;
            }

            case VEX_STMT_FOR_IN: {
                VexDoctor_addStmt(b, curBlock, s);
                u32 hdrBlk = VexDoctor_newBlock(b);
                u32 bodyBlk = VexDoctor_newBlock(b);
                u32 exitBlk = VexDoctor_newBlock(b);

                VexDoctor_addEdge(b, curBlock, hdrBlk, VEX_EDGE_FALLTHROUGH);
                (*b).cfg.blocks[curBlock].terminated = true;

                VexDoctor_addEdge(b, hdrBlk, bodyBlk, VEX_EDGE_FALLTHROUGH);
                VexDoctor_addEdge(b, hdrBlk, exitBlk, VEX_EDGE_FALLTHROUGH);
                (*b).cfg.blocks[hdrBlk].terminated = true;

                VexDoctor_pushTarget(b, hdrBlk, exitBlk, false);
                u32 bodyEnd = VexDoctor_buildStmts(b, bodyBlk,
                                                   (*s).as.forIn.body,
                                                   (*s).as.forIn.bodyCount);
                VexDoctor_popTarget(b);
                if (!(*b).cfg.blocks[bodyEnd].terminated) {
                    VexDoctor_addEdge(b, bodyEnd, hdrBlk, VEX_EDGE_CONTINUE);
                }
                curBlock = exitBlk;
                break;
            }

            case VEX_STMT_SWITCH: {
                VexDoctor_addStmt(b, curBlock, s);
                u32 mergeBlk = VexDoctor_newBlock(b);
                bool hasDefault = false;
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    if ((*s).as.switchStmt.cases[c].isDefault) {
                        hasDefault = true;
                        break;
                    }
                }
                u32 defaultBlk = hasDefault ? VexDoctor_newBlock(b) : mergeBlk;
                bool usedDefault = false;

                u32 outerCont = 0u;
                for (bytes t = (*b).targetDepth; t > 0u; t--) {
                    if (!(*b).targets[t - 1u].isSwitch) {
                        outerCont = (*b).targets[t - 1u].continueTarget;
                        break;
                    }
                }

                VexDoctor_pushTarget(b, outerCont, mergeBlk, true);
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    u32 caseBlk = 0u;
                    if ((*s).as.switchStmt.cases[c].isDefault && !usedDefault) {
                        caseBlk = defaultBlk;
                        usedDefault = true;
                        VexDoctor_addEdge(b, curBlock, caseBlk, VEX_EDGE_FALLTHROUGH);
                    } else {
                        caseBlk = VexDoctor_newBlock(b);
                        if ((*s).as.switchStmt.cases[c].guard) {
                            u32 guardBlk = VexDoctor_newBlock(b);
                            VexDoctor_addEdge(b, curBlock, guardBlk, VEX_EDGE_FALLTHROUGH);
                            (*b).cfg.blocks[guardBlk].branchCond = (*s).as.switchStmt.cases[c].guard;
                            (*b).cfg.blocks[guardBlk].trueTarget = caseBlk;
                            (*b).cfg.blocks[guardBlk].falseTarget = defaultBlk;
                            (*b).cfg.blocks[guardBlk].hasBranchCond = true;
                            VexDoctor_addEdge(b, guardBlk, caseBlk, VEX_EDGE_FALLTHROUGH);
                            VexDoctor_addEdge(b, guardBlk, defaultBlk, VEX_EDGE_FALLTHROUGH);
                            (*b).cfg.blocks[guardBlk].terminated = true;
                        } else {
                            VexDoctor_addEdge(b, curBlock, caseBlk, VEX_EDGE_FALLTHROUGH);
                        }
                    }
                    u32 caseEnd = VexDoctor_buildStmts(b, caseBlk,
                                                       (*s).as.switchStmt.cases[c].body,
                                                       (*s).as.switchStmt.cases[c].bodyCount);
                    if (!(*b).cfg.blocks[caseEnd].terminated) {
                        VexDoctor_addEdge(b, caseEnd, mergeBlk, VEX_EDGE_SWITCH_BREAK);
                    }
                }
                VexDoctor_popTarget(b);

                if (!hasDefault) {
                    VexDoctor_addEdge(b, curBlock, mergeBlk, VEX_EDGE_FALLTHROUGH);
                }
                (*b).cfg.blocks[curBlock].terminated = true;
                curBlock = mergeBlk;
                break;
            }

            case VEX_STMT_BLOCK: {
                curBlock = VexDoctor_buildStmts(b, curBlock, (*s).as.block.stmts, (*s).as.block.count);
                break;
            }

            case VEX_STMT_BREAK: {
                if ((*b).targetDepth > 0u) {
                    VexDocLoopCtx top = (*b).targets[(*b).targetDepth - 1u];
                    VexEdgeKind ek = top.isSwitch ? VEX_EDGE_SWITCH_BREAK : VEX_EDGE_LOOP_BREAK;
                    VexDoctor_addEdge(b, curBlock, top.breakTarget, ek);
                }
                (*b).cfg.blocks[curBlock].terminated = true;
                break;
            }

            case VEX_STMT_CONTINUE: {
                for (bytes t = (*b).targetDepth; t > 0u; t--) {
                    if (!(*b).targets[t - 1u].isSwitch) {
                        VexDoctor_addEdge(b, curBlock, (*b).targets[t - 1u].continueTarget, VEX_EDGE_CONTINUE);
                        break;
                    }
                }
                (*b).cfg.blocks[curBlock].terminated = true;
                break;
            }

            case VEX_STMT_RETURN: {
                VexDoctor_addStmt(b, curBlock, s);
                VexDoctor_addEdge(b, curBlock, (*b).cfg.exitBlock, VEX_EDGE_RETURN_CRASH);
                (*b).cfg.blocks[curBlock].terminated = true;
                break;
            }

            case VEX_STMT_EXPR: {
                VexDoctor_addStmt(b, curBlock, s);
                if (VexDoctor_isSystemCrashExpr((*s).as.exprStmt.expr)) {
                    VexDoctor_addEdge(b, curBlock, (*b).cfg.exitBlock, VEX_EDGE_RETURN_CRASH);
                    (*b).cfg.blocks[curBlock].terminated = true;
                }
                break;
            }

            default:
                VexDoctor_addStmt(b, curBlock, s);
                break;
        }
    }
    return curBlock;
}

VexCfg VexDoctor_buildCfg(VexCompilerArena *arena, VexStmt *readonly *stmts, bytes count)
{
    VexDocCfgBuilder b;
    memset(&b, 0, sizeof(VexDocCfgBuilder));
    b.arena = arena;
    b.cfg.entryBlock = VexDoctor_newBlock(&b);
    b.cfg.exitBlock = VexDoctor_newBlock(&b);
    b.cfg.blocks[b.cfg.exitBlock].terminated = true;

    u32 endBlk = VexDoctor_buildStmts(&b, b.cfg.entryBlock, stmts, count);
    if (!b.cfg.blocks[endBlk].terminated) {
        VexDoctor_addEdge(&b, endBlk, b.cfg.exitBlock, VEX_EDGE_FALLTHROUGH);
    }
    return b.cfg;
}

bytes VexDoctor_findSlot(readonly VexDocMethodCtx *mc, VexStr name, bool isSelfField)
{
    for (bytes i = 0u; i < (*mc).slotCount; i++) {
        if ((*mc).slots[i].isSelfField == isSelfField && VexStr_equals((*mc).slots[i].name, name)) {
            return i;
        }
    }
    return (bytes) -1;
}

bytes VexDoctor_addSlot(VexDocMethodCtx *mc, VexStr name, VexStr typeName,
                               bool isSlice, bool isSelfField, bool isNotNull, bool isFnVar)
{
    bytes existing = VexDoctor_findSlot(mc, name, isSelfField);
    if (existing != (bytes) -1) {
        return existing;
    }
    if ((*mc).slotCount >= (*mc).slotCap) {
        bytes nextCap = (*mc).slotCap == 0u ? 16u : (*mc).slotCap * 2u;
        VexDocSlot *ns = (VexDocSlot*) VexCompilerArena_alloc((*mc).arena, nextCap * sizeof(VexDocSlot));
        if ((*mc).slotCount > 0u) {
            memcpy(ns, (*mc).slots, (*mc).slotCount * sizeof(VexDocSlot));
        }
        (*mc).slots = ns;
        (*mc).slotCap = nextCap;
    }
    bytes idx = (*mc).slotCount;
    VexDocSlot *sl = &(*mc).slots[idx];
    memset(sl, 0, sizeof(VexDocSlot));
    (*sl).name = name;
    (*sl).typeName = typeName;
    (*sl).isSlice = isSlice;
    (*sl).isString = !isSlice && VexStr_equalsC(typeName, "string");
    (*sl).isFloat = !isSlice && (vex_prim_is_float(typeName) || vex_prim_is_fixed(typeName) || vex_prim_is_vec(typeName) || vex_prim_is_mat(typeName));
    (*sl).isSelfField = isSelfField;
    (*sl).isHandle = VexDoctor_isClassHandleType((*mc).ov, typeName, isSlice);
    (*sl).isNotNull = isNotNull;
    (*sl).isFnVar = isFnVar;
    (*sl).isLocalArray = !isSlice && !isSelfField &&
                         (VexStr_equalsC(typeName, "array") || VexStr_equalsC(typeName, "Array"));
    (*sl).isMaybe = !isSlice &&
                    (VexStr_equalsC(typeName, "maybe") || VexStr_equalsC(typeName, "Maybe"));
    (*sl).isTry = !isSlice &&
                  (VexStr_equalsC(typeName, "try") || VexStr_equalsC(typeName, "Try"));
    (*sl).isSync = !isSlice &&
                   (VexStr_equalsC(typeName, "sync") || VexStr_equalsC(typeName, "Sync"));
    (*sl).isSecure = !isSlice &&
                     (VexStr_equalsC(typeName, "secure") ||
                      VexStr_equalsC(typeName, "Secure"));
    (*sl).isTransient = !isSlice &&
                        (VexStr_equalsC(typeName, "transient") ||
                         VexStr_equalsC(typeName, "Transient"));
    (*sl).isOwnedAlloc = !isSlice && !isSelfField &&
                         ((*sl).isLocalArray ||
                          VexStr_equalsC(typeName, "virtual") ||
                          VexStr_equalsC(typeName, "Virtual") ||
                          (*sl).isSecure ||
                          (*sl).isTransient);
    if (!isSlice && !isSelfField) {
        readonly VexFile *ccls = vex_overseer_find_class((*mc).ov, typeName);
        if (ccls && (*ccls).isCloseable) {
            (*sl).isCloseable = true;
        }
    }
    if (!isSlice && Primitive_intBounds(typeName, &(*sl).typeLo, &(*sl).typeHi)) {
        (*sl).isInt = true;
        (*sl).isUnsigned = vex_prim_is_unsigned(typeName);
    }
    (*mc).slotCount = (*mc).slotCount + 1u;
    return idx;
}

static fn VexDoctor_collectSlotsExpr(VexDocMethodCtx *mc, readonly VexExpr *e)
{
    if (!e) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_MEMBER:
            if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_SELF && (*mc).file) {
                readonly VexField *fld = vex_overseer_find_field(
                    (*mc).ov, (*mc).file, (*e).as.member.field, nullptr);
                if (fld) {
                    bytes fIdx = VexDoctor_addSlot(mc, (*fld).name, (*fld).typeName,
                                                   (*fld).isSlice, true, false, false);
                    (*mc).slots[fIdx].isNonZero = (*fld).isNonZero;
                    (*mc).slots[fIdx].isAbsolute = (*fld).isAbsolute;
                    if ((*fld).isAbsolute && (*mc).slots[fIdx].isInt && (*mc).slots[fIdx].typeLo < 0LL) {
                        (*mc).slots[fIdx].typeLo = 0LL;
                    }
                }
            }
            VexDoctor_collectSlotsExpr(mc, (*e).as.member.object);
            break;
        case VEX_EXPR_BINARY:
            VexDoctor_collectSlotsExpr(mc, (*e).as.binary.left);
            VexDoctor_collectSlotsExpr(mc, (*e).as.binary.right);
            break;
        case VEX_EXPR_UNARY:
        case VEX_EXPR_CAST:
            VexDoctor_collectSlotsExpr(mc, (*e).kind == VEX_EXPR_UNARY
                                           ? (*e).as.unary.operand
                                           : (*e).as.cast.operand);
            break;
        case VEX_EXPR_CALL:
            VexDoctor_collectSlotsExpr(mc, (*e).as.call.callee);
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                VexDoctor_collectSlotsExpr(mc, (*e).as.call.args[i]);
            }
            break;
        case VEX_EXPR_INDEX:
            VexDoctor_collectSlotsExpr(mc, (*e).as.index.object);
            VexDoctor_collectSlotsExpr(mc, (*e).as.index.index);
            break;
        case VEX_EXPR_SLICE:
            VexDoctor_collectSlotsExpr(mc, (*e).as.slice.object);
            VexDoctor_collectSlotsExpr(mc, (*e).as.slice.start);
            VexDoctor_collectSlotsExpr(mc, (*e).as.slice.end);
            VexDoctor_collectSlotsExpr(mc, (*e).as.slice.step);
            break;
        default:
            break;
    }
}

fn VexDoctor_collectSlotsStmts(VexDocMethodCtx *mc, VexStmt *readonly *stmts, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL: {
                VexStr ty = (*s).as.varDecl.isFnVar ? VexStr_fromC("fn") : (*s).as.varDecl.typeName;
                bytes vIdx = VexDoctor_addSlot(mc, (*s).as.varDecl.varName, ty,
                                               (*s).as.varDecl.isSlice, false,
                                               false, (*s).as.varDecl.isFnVar);
                (*mc).slots[vIdx].isNonZero = (*s).as.varDecl.isNonZero;
                (*mc).slots[vIdx].isAbsolute = (*s).as.varDecl.isAbsolute;
                if ((*s).as.varDecl.isAbsolute && (*mc).slots[vIdx].isInt && (*mc).slots[vIdx].typeLo < 0LL) {
                    (*mc).slots[vIdx].typeLo = 0LL;
                }
                VexDoctor_collectSlotsExpr(mc, (*s).as.varDecl.init);
                break;
            }
            case VEX_STMT_ASSIGN:
                VexDoctor_collectSlotsExpr(mc, (*s).as.assign.target);
                VexDoctor_collectSlotsExpr(mc, (*s).as.assign.value);
                break;
            case VEX_STMT_IF:
                VexDoctor_collectSlotsExpr(mc, (*s).as.ifStmt.cond);
                VexDoctor_collectSlotsStmts(mc, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount);
                VexDoctor_collectSlotsStmts(mc, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount);
                break;
            case VEX_STMT_WHILE:
                VexDoctor_collectSlotsExpr(mc, (*s).as.whileStmt.cond);
                VexDoctor_collectSlotsStmts(mc, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount);
                break;
            case VEX_STMT_FOR_C:
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    bytes fIdx = VexDoctor_addSlot(mc, (*s).as.forC.inits[k].varName,
                                                   (*s).as.forC.inits[k].typeName,
                                                   (*s).as.forC.inits[k].isSlice,
                                                   false, false, false);
                    (*mc).slots[fIdx].isNonZero = (*s).as.forC.inits[k].isNonZero;
                    (*mc).slots[fIdx].isAbsolute = (*s).as.forC.inits[k].isAbsolute;
                    if ((*s).as.forC.inits[k].isAbsolute && (*mc).slots[fIdx].isInt && (*mc).slots[fIdx].typeLo < 0LL) {
                        (*mc).slots[fIdx].typeLo = 0LL;
                    }
                    VexDoctor_collectSlotsExpr(mc, (*s).as.forC.inits[k].init);
                }
                VexDoctor_collectSlotsExpr(mc, (*s).as.forC.cond);
                VexDoctor_collectSlotsExpr(mc, (*s).as.forC.step);
                VexDoctor_collectSlotsStmts(mc, (*s).as.forC.body, (*s).as.forC.bodyCount);
                break;
            case VEX_STMT_FOR_IN: {
                VexStr slotTy = (*s).as.forIn.typeName;
                readonly VexExpr *it = (*s).as.forIn.iterable;
                if (slotTy.len == 0u && it && (*it).kind == VEX_EXPR_SLICE &&
                    (*it).as.slice.object && (*(*it).as.slice.object).kind == VEX_EXPR_IDENT &&
                    vex_prim_is_int((*(*it).as.slice.object).as.lit)) {
                    slotTy = (*(*it).as.slice.object).as.lit;
                } else if (slotTy.len == 0u && it && (*it).kind == VEX_EXPR_VIEW_LIT &&
                           ((*it).as.viewLit.itemCount == 2u || (*it).as.viewLit.itemCount == 3u)) {
                    slotTy = VexStr_fromC("i32");
                } else if (slotTy.len == 0u && it && (*it).kind == VEX_EXPR_IDENT) {
                    bytes rSlot = VexDoctor_findSlot(mc, (*it).as.lit, false);
                    if (rSlot != (bytes) -1 && !(*mc).slots[rSlot].isSlice &&
                        VexStr_equalsC((*mc).slots[rSlot].typeName, "range")) {
                        slotTy = VexStr_fromC("i64");
                    }
                }
                VexDoctor_addSlot(mc, (*s).as.forIn.varName, slotTy,
                                  (*s).as.forIn.isSlice, false, false, false);
                VexDoctor_collectSlotsExpr(mc, (*s).as.forIn.iterable);
                VexDoctor_collectSlotsStmts(mc, (*s).as.forIn.body, (*s).as.forIn.bodyCount);
                break;
            }
            case VEX_STMT_SWITCH: {
                VexDoctor_collectSlotsExpr(mc, (*s).as.switchStmt.expr);
                if ((*s).as.switchStmt.bindName.len > 0u) {
                    VexStr bTy = VexStr_fromC("i64");
                    bool bSl = false;
                    readonly VexExpr *se = (*s).as.switchStmt.expr;
                    if (se) {
                        if ((*se).kind == VEX_EXPR_IDENT) {
                            bytes srcIdx = VexDoctor_findSlot(mc, (*se).as.lit, false);
                            if (srcIdx != (bytes) -1) {
                                bTy = (*mc).slots[srcIdx].typeName;
                                bSl = (*mc).slots[srcIdx].isSlice;
                            }
                        } else if ((*se).kind == VEX_EXPR_CALL) {
                            readonly VexMethod *cm = VexDoctor_resolveCallMethod((*mc).ov, (*mc).file, mc, se, nullptr);
                            if (cm && (*cm).returnType.len > 0u) {
                                bTy = (*cm).returnType;
                                bSl = (*cm).returnIsSlice;
                            }
                        } else if ((*se).kind == VEX_EXPR_CAST && (*se).as.cast.typeName.len > 0u) {
                            bTy = (*se).as.cast.typeName;
                            bSl = (*se).as.cast.isSlice;
                        } else if ((*se).kind == VEX_EXPR_STRING) {
                            bTy = VexStr_fromC("string");
                        } else if ((*se).kind == VEX_EXPR_MEMBER && (*se).as.member.object &&
                                   (*(*se).as.member.object).kind == VEX_EXPR_SELF) {
                            bytes fIdx = VexDoctor_findSlot(mc, (*se).as.member.field, true);
                            if (fIdx != (bytes) -1) {
                                bTy = (*mc).slots[fIdx].typeName;
                                bSl = (*mc).slots[fIdx].isSlice;
                            }
                        }
                    }
                    VexDoctor_addSlot(mc, (*s).as.switchStmt.bindName, bTy, bSl, false, false, false);
                }
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
                        VexDoctor_collectSlotsExpr(mc, (*s).as.switchStmt.cases[c].values[vi]);
                    }
                    if ((*s).as.switchStmt.cases[c].guard) {
                        VexDoctor_collectSlotsExpr(mc, (*s).as.switchStmt.cases[c].guard);
                    }
                    VexDoctor_collectSlotsStmts(mc, (*s).as.switchStmt.cases[c].body,
                                                (*s).as.switchStmt.cases[c].bodyCount);
                }
                break;
            }
            case VEX_STMT_RETURN:
                VexDoctor_collectSlotsExpr(mc, (*s).as.ret.value);
                break;
            case VEX_STMT_DECONSTRUCT:
                VexDoctor_collectSlotsExpr(mc, (*s).as.decon.target);
                if ((*s).as.decon.replacement) {
                    VexDoctor_collectSlotsExpr(mc, (*s).as.decon.replacement);
                }
                break;
            case VEX_STMT_BLOCK:
                VexDoctor_collectSlotsStmts(mc, (*s).as.block.stmts, (*s).as.block.count);
                break;
            case VEX_STMT_EXPR:
                VexDoctor_collectSlotsExpr(mc, (*s).as.exprStmt.expr);
                break;
            default:
                break;
        }
    }
}

fn VexDoctor_aliasSetBit(u64 *bits, bytes words, bytes row, bytes bit)
{
    if (!bits || words == 0u) {
        return;
    }
    bytes w = bit / 64u;
    if (w < words) {
        bits[row * words + w] |= (1ULL << (bit % 64u));
    }
}

bool VexDoctor_aliasTestBit(readonly u64 *bits, bytes words, bytes row, bytes bit)
{
    if (!bits || words == 0u) {
        return false;
    }
    bytes w = bit / 64u;
    if (w >= words) {
        return false;
    }
    return (bits[row * words + w] & (1ULL << (bit % 64u))) != 0ULL;
}

fn VexDoctor_aliasClearRow(u64 *bits, bytes words, bytes row)
{
    if (!bits || words == 0u) {
        return;
    }
    memset(&bits[row * words], 0, words * sizeof(u64));
}

fn VexDoctor_aliasCopyRow(u64 *bits, bytes words, bytes dstRow, bytes srcRow)
{
    if (!bits || words == 0u || dstRow == srcRow) {
        return;
    }
    memcpy(&bits[dstRow * words], &bits[srcRow * words], words * sizeof(u64));
}

fn VexDoctor_aliasOrRow(u64 *dstBits, readonly u64 *srcBits, bytes words, bytes row)
{
    if (!dstBits || !srcBits || words == 0u) {
        return;
    }
    for (bytes w = 0u; w < words; w++) {
        dstBits[row * words + w] |= srcBits[row * words + w];
    }
}

bool VexDoctor_aliasIntersects(readonly u64 *bits, bytes words, bytes rowA, readonly u64 *mask)
{
    if (!bits || !mask || words == 0u) {
        return false;
    }
    for (bytes w = 0u; w < words; w++) {
        if ((bits[rowA * words + w] & mask[w]) != 0ULL) {
            return true;
        }
    }
    return false;
}

bool VexDoctor_aliasIsSubset(readonly u64 *bits, bytes words, bytes row, readonly u64 *mask)
{
    if (!bits || !mask || words == 0u) {
        return true;
    }
    for (bytes w = 0u; w < words; w++) {
        if ((bits[row * words + w] & ~mask[w]) != 0ULL) {
            return false;
        }
    }
    return true;
}

VexInterval VexDoctor_intervalUnknown(void)
{
    VexInterval r;
    r.hasRange = false;
    r.lo = 0LL;
    r.hi = 0LL;
    return r;
}

VexInterval VexDoctor_intervalExact(i64 v)
{
    VexInterval r;
    r.hasRange = true;
    r.lo = v;
    r.hi = v;
    return r;
}

VexInterval VexDoctor_intervalRange(i64 lo, i64 hi)
{
    VexInterval r;
    r.hasRange = true;
    r.lo = lo;
    r.hi = hi;
    return r;
}

fn VexDoctor_addRel(VexDocState *st, u16 lhs, u16 rhs, i64 offset, VexRelKind kind)
{
    for (u32 i = 0u; i < (*st).relCount; i++) {
        if ((*st).rels[i].lhsSlot == lhs && (*st).rels[i].rhsSlot == rhs &&
            (*st).rels[i].offset == offset && (*st).rels[i].kind == kind) {
            return;
        }
    }
    if ((*st).relCount < VEX_DOC_MAX_RELS) {
        (*st).rels[(*st).relCount].lhsSlot = lhs;
        (*st).rels[(*st).relCount].rhsSlot = rhs;
        (*st).rels[(*st).relCount].offset = offset;
        (*st).rels[(*st).relCount].kind = kind;
        (*st).relCount = (*st).relCount + 1u;
    }
}

fn VexDoctor_addSumRel(VexDocState *st, u16 slotA, u16 slotB, u16 arrSlot, i64 offset, bool isLe)
{
    if (slotA > slotB) {
        u16 tmp = slotA;
        slotA = slotB;
        slotB = tmp;
    }
    for (u32 i = 0u; i < (*st).sumRelCount; i++) {
        if ((*st).sumRels[i].slotA == slotA && (*st).sumRels[i].slotB == slotB &&
            (*st).sumRels[i].arrSlot == arrSlot && (*st).sumRels[i].offset == offset &&
            (*st).sumRels[i].isLe == isLe) {
            return;
        }
    }
    if ((*st).sumRelCount < VEX_DOC_MAX_SUM_RELS) {
        (*st).sumRels[(*st).sumRelCount].slotA = slotA;
        (*st).sumRels[(*st).sumRelCount].slotB = slotB;
        (*st).sumRels[(*st).sumRelCount].arrSlot = arrSlot;
        (*st).sumRels[(*st).sumRelCount].offset = offset;
        (*st).sumRels[(*st).sumRelCount].isLe = isLe;
        (*st).sumRelCount = (*st).sumRelCount + 1u;
    }
}

static bool VexDoctor_hasSumRelLtLenDirect(readonly VexDocState *st, bytes slotA, bytes slotB, bytes arrIdx, i64 offset)
{
    if (slotA > slotB) {
        bytes tmp = slotA;
        slotA = slotB;
        slotB = tmp;
    }
    for (u32 i = 0u; i < (*st).sumRelCount; i++) {
        VexSumRelFact sf = (*st).sumRels[i];
        if ((bytes) sf.slotA != slotA || (bytes) sf.slotB != slotB || (bytes) sf.arrSlot != arrIdx) {
            continue;
        }
        if (!sf.isLe && offset <= sf.offset) {
            return true;
        }
        if (sf.isLe && offset < sf.offset) {
            return true;
        }
    }
    return false;
}

bool VexDoctor_hasSumRelLtLen(readonly VexDocState *st, bytes slotA, bytes slotB, bytes arrIdx, i64 offset)
{
    if (VexDoctor_hasSumRelLtLenDirect(st, slotA, slotB, arrIdx, offset)) {
        return true;
    }
    for (u32 i = 0u; i < (*st).relCount; i++) {
        VexRelFact rf = (*st).rels[i];
        if ((bytes) rf.lhsSlot == slotB && rf.kind == VEX_REL_LT_SLOT) {
            if (VexDoctor_hasSumRelLtLenDirect(st, slotA, (bytes) rf.rhsSlot, arrIdx, offset - rf.offset - 1LL)) {
                return true;
            }
        }
        if ((bytes) rf.lhsSlot == slotA && rf.kind == VEX_REL_LT_SLOT) {
            if (VexDoctor_hasSumRelLtLenDirect(st, (bytes) rf.rhsSlot, slotB, arrIdx, offset - rf.offset - 1LL)) {
                return true;
            }
        }
        if ((bytes) rf.lhsSlot == slotB && rf.kind == VEX_REL_LE_SLOT) {
            if (VexDoctor_hasSumRelLtLenDirect(st, slotA, (bytes) rf.rhsSlot, arrIdx, offset - rf.offset)) {
                return true;
            }
        }
        if ((bytes) rf.lhsSlot == slotA && rf.kind == VEX_REL_LE_SLOT) {
            if (VexDoctor_hasSumRelLtLenDirect(st, (bytes) rf.rhsSlot, slotB, arrIdx, offset - rf.offset)) {
                return true;
            }
        }
    }
    return false;
}

fn VexDoctor_addScaleRel(VexDocState *st, u16 dstArrSlot, u16 srcArrSlot, i64 scale)
{
    if (scale < 1LL) {
        return;
    }
    for (u32 i = 0u; i < (*st).scaleRelCount; i++) {
        if ((*st).scaleRels[i].dstArrSlot == dstArrSlot && (*st).scaleRels[i].srcArrSlot == srcArrSlot) {
            if (scale > (*st).scaleRels[i].scale) {
                (*st).scaleRels[i].scale = scale;
            }
            return;
        }
    }
    if ((*st).scaleRelCount < VEX_DOC_MAX_SCALE_RELS) {
        (*st).scaleRels[(*st).scaleRelCount].dstArrSlot = dstArrSlot;
        (*st).scaleRels[(*st).scaleRelCount].srcArrSlot = srcArrSlot;
        (*st).scaleRels[(*st).scaleRelCount].scale = scale;
        (*st).scaleRelCount = (*st).scaleRelCount + 1u;
    }
}

bool VexDoctor_hasScaleRel(readonly VexDocState *st, bytes dstArrSlot, bytes srcArrSlot, i64 minScale)
{
    for (u32 i = 0u; i < (*st).scaleRelCount; i++) {
        VexScaleRelFact sf = (*st).scaleRels[i];
        if ((bytes) sf.dstArrSlot == dstArrSlot && (bytes) sf.srcArrSlot == srcArrSlot && sf.scale >= minScale) {
            return true;
        }
    }
    return false;
}

fn VexDoctor_addAffine(VexDocState *st, u16 slot, u16 baseSlot, i64 scale, i64 offset)
{
    if (scale < 1LL) {
        return;
    }
    for (u32 i = 0u; i < (*st).affineCount; i++) {
        if ((*st).affines[i].slot == slot) {
            (*st).affines[i].baseSlot = baseSlot;
            (*st).affines[i].scale = scale;
            (*st).affines[i].offset = offset;
            return;
        }
    }
    if ((*st).affineCount < VEX_DOC_MAX_AFFINES) {
        (*st).affines[(*st).affineCount].slot = slot;
        (*st).affines[(*st).affineCount].baseSlot = baseSlot;
        (*st).affines[(*st).affineCount].scale = scale;
        (*st).affines[(*st).affineCount].offset = offset;
        (*st).affineCount = (*st).affineCount + 1u;
    }
}

fn VexDoctor_addDivLen(VexDocState *st, u16 slot, u16 arrSlot, i64 scale, bool strictLt)
{
    if (scale < 1LL) {
        return;
    }
    for (u32 i = 0u; i < (*st).divLenRelCount; i++) {
        if ((*st).divLenRels[i].slot == slot && (*st).divLenRels[i].arrSlot == arrSlot &&
            (*st).divLenRels[i].strictLt == strictLt) {
            if (scale > (*st).divLenRels[i].scale) {
                (*st).divLenRels[i].scale = scale;
            }
            return;
        }
    }
    if ((*st).divLenRelCount < VEX_DOC_MAX_DIV_LEN) {
        (*st).divLenRels[(*st).divLenRelCount].slot = slot;
        (*st).divLenRels[(*st).divLenRelCount].arrSlot = arrSlot;
        (*st).divLenRels[(*st).divLenRelCount].scale = scale;
        (*st).divLenRels[(*st).divLenRelCount].strictLt = strictLt;
        (*st).divLenRelCount = (*st).divLenRelCount + 1u;
    }
}

VexMethodBoundSummary *VexDoctor_findBoundSummary(readonly VexDocBoundTable *tbl,
                                                  readonly VexMethod *meth)
{
    if (!tbl || !meth) {
        return nullptr;
    }
    for (bytes i = 0u; i < (*tbl).count; i++) {
        if ((*tbl).entries[i].method == meth) {
            return &(*tbl).entries[i];
        }
    }
    return nullptr;
}

bool VexDoctor_addBoundReq(VexMethodBoundSummary *sum, u16 arrParamIdx, u16 idxParamIdx,
                           i64 maxOffset, bool isConstIdx)
{
    if (!sum || maxOffset < 1LL) {
        return false;
    }
    for (u32 i = 0u; i < (*sum).reqCount; i++) {
        if ((*sum).reqs[i].arrParamIdx == arrParamIdx &&
            (*sum).reqs[i].isConstIdx == isConstIdx &&
            (isConstIdx || (*sum).reqs[i].idxParamIdx == idxParamIdx)) {
            if (maxOffset > (*sum).reqs[i].maxOffset) {
                (*sum).reqs[i].maxOffset = maxOffset;
                return true;
            }
            return false;
        }
    }
    if ((*sum).reqCount < VEX_DOC_MAX_BOUND_REQS) {
        (*sum).reqs[(*sum).reqCount].arrParamIdx = arrParamIdx;
        (*sum).reqs[(*sum).reqCount].idxParamIdx = isConstIdx ? (u16) VEX_DOC_BOUND_CONST_IDX : idxParamIdx;
        (*sum).reqs[(*sum).reqCount].maxOffset = maxOffset;
        (*sum).reqs[(*sum).reqCount].isConstIdx = isConstIdx;
        (*sum).reqCount = (*sum).reqCount + 1u;
        return true;
    }
    (*sum).overflowed = true;
    return false;
}

fn VexDoctor_invalidateSlot(VexDocState *st, bytes slotIdx)
{
    if ((*st).nonZero) {
        (*st).nonZero[slotIdx] = 0u;
    }
    u32 out = 0u;
    for (u32 i = 0u; i < (*st).relCount; i++) {
        if ((bytes) (*st).rels[i].lhsSlot == slotIdx || (bytes) (*st).rels[i].rhsSlot == slotIdx) {
            continue;
        }
        if (out != i) {
            (*st).rels[out] = (*st).rels[i];
        }
        out = out + 1u;
    }
    (*st).relCount = out;
    u32 sumOut = 0u;
    for (u32 i = 0u; i < (*st).sumRelCount; i++) {
        if ((bytes) (*st).sumRels[i].slotA == slotIdx ||
            (bytes) (*st).sumRels[i].slotB == slotIdx ||
            (bytes) (*st).sumRels[i].arrSlot == slotIdx) {
            continue;
        }
        if (sumOut != i) {
            (*st).sumRels[sumOut] = (*st).sumRels[i];
        }
        sumOut = sumOut + 1u;
    }
    (*st).sumRelCount = sumOut;
    u32 scOut = 0u;
    for (u32 i = 0u; i < (*st).scaleRelCount; i++) {
        if ((bytes) (*st).scaleRels[i].dstArrSlot == slotIdx ||
            (bytes) (*st).scaleRels[i].srcArrSlot == slotIdx) {
            continue;
        }
        if (scOut != i) {
            (*st).scaleRels[scOut] = (*st).scaleRels[i];
        }
        scOut = scOut + 1u;
    }
    (*st).scaleRelCount = scOut;
    u32 afOut = 0u;
    for (u32 i = 0u; i < (*st).affineCount; i++) {
        if ((bytes) (*st).affines[i].slot == slotIdx ||
            (bytes) (*st).affines[i].baseSlot == slotIdx) {
            continue;
        }
        if (afOut != i) {
            (*st).affines[afOut] = (*st).affines[i];
        }
        afOut = afOut + 1u;
    }
    (*st).affineCount = afOut;
    u32 dvOut = 0u;
    for (u32 i = 0u; i < (*st).divLenRelCount; i++) {
        if ((bytes) (*st).divLenRels[i].slot == slotIdx ||
            (bytes) (*st).divLenRels[i].arrSlot == slotIdx) {
            continue;
        }
        if (dvOut != i) {
            (*st).divLenRels[dvOut] = (*st).divLenRels[i];
        }
        dvOut = dvOut + 1u;
    }
    (*st).divLenRelCount = dvOut;
}

static bool VexDoctor_hasRelLeOrEqLen(readonly VexDocState *st, bytes slotIdx, bytes arrIdx)
{
    for (u32 i = 0u; i < (*st).relCount; i++) {
        VexRelFact rf = (*st).rels[i];
        if ((bytes) rf.lhsSlot != slotIdx || (bytes) rf.rhsSlot != arrIdx) {
            continue;
        }
        if (rf.kind == VEX_REL_EQ_LEN) {
            return true;
        }
        if ((rf.kind == VEX_REL_LE_LEN || rf.kind == VEX_REL_LT_LEN) && rf.offset >= 0LL) {
            return true;
        }
    }
    return false;
}

static bool VexDoctor_hasRelLtLenDepth(readonly VexDocState *st, bytes lhsIdx, bytes arrIdx, i64 offset, u32 depth)
{
    if (depth >= 4u) {
        return false;
    }
    for (u32 i = 0u; i < (*st).relCount; i++) {
        VexRelFact rf = (*st).rels[i];
        if ((bytes) rf.lhsSlot != lhsIdx) {
            continue;
        }
        if ((bytes) rf.rhsSlot == arrIdx) {
            if (rf.kind == VEX_REL_LT_LEN && offset <= rf.offset) {
                return true;
            }
            if (rf.kind == VEX_REL_LE_LEN && offset < rf.offset) {
                return true;
            }
            if (rf.kind == VEX_REL_EQ_LEN && offset < 0LL) {
                return true;
            }
        }
        if (rf.kind == VEX_REL_LT_SLOT && offset <= rf.offset &&
            VexDoctor_hasRelLeOrEqLen(st, (bytes) rf.rhsSlot, arrIdx)) {
            return true;
        }
        if (rf.kind == VEX_REL_LE_SLOT && offset < rf.offset &&
            VexDoctor_hasRelLeOrEqLen(st, (bytes) rf.rhsSlot, arrIdx)) {
            return true;
        }
        if (rf.kind == VEX_REL_LT_LEN) {
            for (u32 j = 0u; j < (*st).relCount; j++) {
                VexRelFact rf2 = (*st).rels[j];
                if (rf2.kind == VEX_REL_EQ_LEN && (bytes) rf2.rhsSlot == (bytes) rf.rhsSlot &&
                    VexDoctor_hasRelLtLenDepth(st, (bytes) rf2.lhsSlot, arrIdx, offset - rf.offset - 1LL, depth + 1u)) {
                    return true;
                }
            }
        }
        if (rf.kind == VEX_REL_LT_SLOT &&
            VexDoctor_hasRelLtLenDepth(st, (bytes) rf.rhsSlot, arrIdx, offset - rf.offset - 1LL, depth + 1u)) {
            return true;
        }
    }
    return false;
}

bool VexDoctor_hasRelLtLen(readonly VexDocState *st, bytes lhsIdx, bytes arrIdx, i64 offset)
{
    return VexDoctor_hasRelLtLenDepth(st, lhsIdx, arrIdx, offset, 0u);
}

bool VexDoctor_hasRelLeLen(readonly VexDocState *st, bytes lhsIdx, bytes arrIdx, i64 offset)
{
    for (u32 i = 0u; i < (*st).relCount; i++) {
        VexRelFact rf = (*st).rels[i];
        if ((bytes) rf.lhsSlot != lhsIdx) {
            continue;
        }
        if ((bytes) rf.rhsSlot == arrIdx) {
            if ((rf.kind == VEX_REL_LT_LEN || rf.kind == VEX_REL_LE_LEN) && offset <= rf.offset) {
                return true;
            }
            if (rf.kind == VEX_REL_EQ_LEN && offset <= 0LL) {
                return true;
            }
        }
        if ((rf.kind == VEX_REL_LT_SLOT || rf.kind == VEX_REL_LE_SLOT) && offset <= rf.offset &&
            VexDoctor_hasRelLeOrEqLen(st, (bytes) rf.rhsSlot, arrIdx)) {
            return true;
        }
    }
    return false;
}

bool VexDoctor_hasRelLeSlot(readonly VexDocState *st, bytes lhsIdx, bytes rhsIdx, i64 offset)
{
    if (lhsIdx == rhsIdx && offset <= 0LL) {
        return true;
    }
    for (u32 i = 0u; i < (*st).relCount; i++) {
        VexRelFact rf = (*st).rels[i];
        if ((bytes) rf.lhsSlot == lhsIdx && (bytes) rf.rhsSlot == rhsIdx) {
            if ((rf.kind == VEX_REL_LT_SLOT || rf.kind == VEX_REL_LE_SLOT) && offset <= rf.offset) {
                return true;
            }
        }
    }
    return false;
}

bool VexDoctor_hasRelLtSlot(readonly VexDocState *st, bytes lhsIdx, bytes rhsIdx, i64 offset)
{
    if (lhsIdx == rhsIdx && offset < 0LL) {
        return true;
    }
    for (u32 i = 0u; i < (*st).relCount; i++) {
        VexRelFact rf = (*st).rels[i];
        if ((bytes) rf.lhsSlot == lhsIdx && (bytes) rf.rhsSlot == rhsIdx) {
            if (rf.kind == VEX_REL_LT_SLOT && offset <= rf.offset) {
                return true;
            }
            if (rf.kind == VEX_REL_LE_SLOT && offset < rf.offset) {
                return true;
            }
        }
    }
    return false;
}

bytes VexDoctor_resolveSliceSlot(readonly VexDocMethodCtx *mc, readonly VexExpr *e)
{
    if (!e) {
        return (bytes) -1;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
        if (idx != (bytes) -1 &&
            ((*mc).slots[idx].isSlice || (*mc).slots[idx].isString || (*mc).slots[idx].isLocalArray)) {
            return idx;
        }
    } else if ((*e).kind == VEX_EXPR_MEMBER && (*e).as.member.object &&
               (*(*e).as.member.object).kind == VEX_EXPR_SELF) {
        bytes idx = VexDoctor_findSlot(mc, (*e).as.member.field, true);
        if (idx != (bytes) -1 &&
            ((*mc).slots[idx].isSlice || (*mc).slots[idx].isString || (*mc).slots[idx].isLocalArray)) {
            return idx;
        }
    }
    return (bytes) -1;
}

bytes VexDoctor_resolveLenTarget(readonly VexDocMethodCtx *mc, readonly VexExpr *e)
{
    if (!e) {
        return (bytes) -1;
    }
    while ((*e).kind == VEX_EXPR_CAST && !(*e).as.cast.isDiscard && !(*e).as.cast.isSlice) {
        e = (*e).as.cast.operand;
        if (!e) {
            return (bytes) -1;
        }
    }
    if ((*e).kind == VEX_EXPR_MEMBER &&
        (VexStr_equalsC((*e).as.member.field, "len") ||
         VexStr_equalsC((*e).as.member.field, "length"))) {
        return VexDoctor_resolveSliceSlot(mc, (*e).as.member.object);
    }
    return (bytes) -1;
}

bytes VexDoctor_strLitByteLen(VexStr raw)
{
    if (raw.len < 2u) {
        return 0u;
    }
    bytes n = 0u;
    for (bytes i = 1u; i + 1u < raw.len; i++) {
        if (raw.data[i] == '\\' && i + 2u < raw.len) {
            i = i + 1u;
        }
        n = n + 1u;
    }
    return n;
}

static bool VexDoctor_parseIntLit(VexStr lit, i64 *outVal)
{
    char buf[128];
    bytes p = 0u;
    for (bytes i = 0u; i < lit.len && p + 1u < sizeof(buf); i++) {
        if (lit.data[i] != '_') {
            buf[p] = lit.data[i];
            p = p + 1u;
        }
    }
    buf[p] = '\0';
    if (p == 0u) {
        return false;
    }
    if (p > 2u && buf[0] == '0' && (buf[1] == 'b' || buf[1] == 'B')) {
        i64 acc = 0LL;
        for (bytes i = 2u; i < p; i++) {
            acc = (acc << 1) | (buf[i] == '1' ? 1LL : 0LL);
        }
        *outVal = acc;
        return true;
    }
    char *endp = nullptr;
    long long v = strtoll(buf, &endp, 0);
    if (endp && *endp == '\0') {
        *outVal = (i64) v;
        return true;
    }
    return false;
}

VexInterval VexDoctor_evalInterval(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                          readonly VexExpr *e)
{
    if (!e) {
        return VexDoctor_intervalUnknown();
    }
    switch ((*e).kind) {
        case VEX_EXPR_INT: {
            i64 v = 0LL;
            if (VexDoctor_parseIntLit((*e).as.lit, &v)) {
                return VexDoctor_intervalExact(v);
            }
            return VexDoctor_intervalUnknown();
        }
        case VEX_EXPR_IDENT: {
            bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
            if (idx != (bytes) -1 && (*mc).slots[idx].isInt) {
                if ((*st).ival[idx].hasRange) {
                    return (*st).ival[idx];
                }
                return VexDoctor_intervalRange((*mc).slots[idx].typeLo, (*mc).slots[idx].typeHi);
            }
            if ((*mc).file) {
                for (bytes mv = 0u; mv < (*(*mc).file).modVarCount; mv++) {
                    readonly VexModuleVar *mvar = &(*(*mc).file).modVars[mv];
                    if ((*mvar).isFinal && (*mvar).init && VexStr_equals((*mvar).name, (*e).as.lit)) {
                        return VexDoctor_evalInterval(mc, st, (*mvar).init);
                    }
                }
            }
            return VexDoctor_intervalUnknown();
        }
        case VEX_EXPR_MEMBER: {
            if (VexStr_equalsC((*e).as.member.field, "len")) {
                bytes idx = VexDoctor_resolveSliceSlot(mc, (*e).as.member.object);
                if (idx != (bytes) -1 && (*st).sliceLen[idx].hasRange) {
                    return (*st).sliceLen[idx];
                }
                return VexDoctor_intervalRange(0LL, LLONG_MAX);
            }
            if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_SELF) {
                bytes idx = VexDoctor_findSlot(mc, (*e).as.member.field, true);
                if (idx != (bytes) -1 && (*mc).slots[idx].isInt) {
                    if ((*st).ival[idx].hasRange) {
                        return (*st).ival[idx];
                    }
                    return VexDoctor_intervalRange((*mc).slots[idx].typeLo, (*mc).slots[idx].typeHi);
                }
            }
            return VexDoctor_intervalUnknown();
        }
        case VEX_EXPR_UNARY: {
            if ((*e).as.unary.op == VEX_TOK_MINUS) {
                VexInterval sub = VexDoctor_evalInterval(mc, st, (*e).as.unary.operand);
                if (sub.hasRange && sub.lo > LLONG_MIN && sub.hi > LLONG_MIN) {
                    return VexDoctor_intervalRange(-sub.hi, -sub.lo);
                }
            }
            return VexDoctor_intervalUnknown();
        }
        case VEX_EXPR_BINARY: {
            VexInterval a = VexDoctor_evalInterval(mc, st, (*e).as.binary.left);
            VexInterval b = VexDoctor_evalInterval(mc, st, (*e).as.binary.right);
            if ((*e).as.binary.op == VEX_TOK_AMP) {
                if (b.hasRange && b.lo == b.hi && b.lo >= 0LL) {
                    return VexDoctor_intervalRange(0LL, b.lo);
                }
                if (a.hasRange && a.lo == a.hi && a.lo >= 0LL) {
                    return VexDoctor_intervalRange(0LL, a.lo);
                }
                return VexDoctor_intervalUnknown();
            }
            if (!a.hasRange || !b.hasRange) {
                return VexDoctor_intervalUnknown();
            }
            if ((*e).as.binary.op == VEX_TOK_PLUS) {
                if (a.lo > LLONG_MIN / 2 && a.hi < LLONG_MAX / 2 &&
                    b.lo > LLONG_MIN / 2 && b.hi < LLONG_MAX / 2) {
                    return VexDoctor_intervalRange(a.lo + b.lo, a.hi + b.hi);
                }
                if (a.lo >= 0LL && b.lo >= 0LL) {
                    i64 sumLo = (a.lo <= LLONG_MAX - b.lo) ? (a.lo + b.lo) : LLONG_MAX;
                    return VexDoctor_intervalRange(sumLo, LLONG_MAX);
                }
            } else if ((*e).as.binary.op == VEX_TOK_MINUS) {
                if (a.lo > LLONG_MIN / 2 && a.hi < LLONG_MAX / 2 &&
                    b.lo > LLONG_MIN / 2 && b.hi < LLONG_MAX / 2) {
                    return VexDoctor_intervalRange(a.lo - b.hi, a.hi - b.lo);
                }
                if (a.lo >= 0LL && b.lo >= 0LL && b.hi < LLONG_MAX / 2 && a.lo >= b.hi) {
                    i64 hi = (a.hi == LLONG_MAX) ? LLONG_MAX : (a.hi - b.lo);
                    return VexDoctor_intervalRange(a.lo - b.hi, hi);
                }
            } else if ((*e).as.binary.op == VEX_TOK_STAR) {
                if (a.lo >= -1000000000LL && a.hi <= 1000000000LL &&
                    b.lo >= -1000000000LL && b.hi <= 1000000000LL) {
                    i64 p1 = a.lo * b.lo;
                    i64 p2 = a.lo * b.hi;
                    i64 p3 = a.hi * b.lo;
                    i64 p4 = a.hi * b.hi;
                    i64 mn = p1;
                    i64 mx = p1;
                    if (p2 < mn) { mn = p2; }
                    if (p3 < mn) { mn = p3; }
                    if (p4 < mn) { mn = p4; }
                    if (p2 > mx) { mx = p2; }
                    if (p3 > mx) { mx = p3; }
                    if (p4 > mx) { mx = p4; }
                    return VexDoctor_intervalRange(mn, mx);
                }
                if (a.lo >= 0LL && b.lo >= 0LL) {
                    i64 prodLo = (a.lo == 0LL || b.lo == 0LL)
                                     ? 0LL
                                     : ((a.lo <= LLONG_MAX / b.lo) ? (a.lo * b.lo) : LLONG_MAX);
                    return VexDoctor_intervalRange(prodLo, LLONG_MAX);
                }
            } else if ((*e).as.binary.op == VEX_TOK_SLASH && b.lo == b.hi && b.lo != 0LL) {
                if (!(a.lo == LLONG_MIN && b.lo == -1LL)) {
                    i64 q1 = a.lo / b.lo;
                    i64 q2 = a.hi / b.lo;
                    return q1 <= q2 ? VexDoctor_intervalRange(q1, q2) : VexDoctor_intervalRange(q2, q1);
                }
            } else if ((*e).as.binary.op == VEX_TOK_PERCENT && b.lo == b.hi && b.lo > 0LL) {
                if (a.lo >= 0LL) {
                    return VexDoctor_intervalRange(0LL, b.lo - 1LL);
                }
                return VexDoctor_intervalRange(-(b.lo - 1LL), b.lo - 1LL);
            } else if ((*e).as.binary.op == VEX_TOK_SHR && b.lo == b.hi && b.lo >= 0LL && b.lo < 64LL) {
                if (a.lo >= 0LL) {
                    return VexDoctor_intervalRange(a.lo >> b.lo, a.hi >> b.lo);
                }
            }
            return VexDoctor_intervalUnknown();
        }
        case VEX_EXPR_INDEX: {
            if ((*e).as.index.object) {
                bytes oidx = VexDoctor_resolveSliceSlot(mc, (*e).as.index.object);
                if (oidx != (bytes) -1) {
                    VexStr et = (*mc).slots[oidx].typeName;
                    if ((*mc).slots[oidx].isString || VexStr_equalsC(et, "u8") || VexStr_equalsC(et, "utf8")) {
                        return VexDoctor_intervalRange(0LL, 255LL);
                    }
                    if (VexStr_equalsC(et, "u16")) {
                        return VexDoctor_intervalRange(0LL, 65535LL);
                    }
                }
            }
            return VexDoctor_intervalUnknown();
        }
        case VEX_EXPR_CAST: {
            VexInterval sub = VexDoctor_evalInterval(mc, st, (*e).as.cast.operand);
            if (!(*e).as.cast.isSlice && !(*e).as.cast.isDiscard && (*e).as.cast.typeName.len > 0u) {
                VexStr tn = (*e).as.cast.typeName;
                if (VexStr_equalsC(tn, "u8") || VexStr_equalsC(tn, "utf8")) {
                    if (sub.hasRange && sub.lo >= 0LL && sub.hi <= 255LL) {
                        return sub;
                    }
                    return VexDoctor_intervalRange(0LL, 255LL);
                }
                if (VexStr_equalsC(tn, "u16")) {
                    if (sub.hasRange && sub.lo >= 0LL && sub.hi <= 65535LL) {
                        return sub;
                    }
                    return VexDoctor_intervalRange(0LL, 65535LL);
                }
                if (vex_prim_is_unsigned(tn)) {
                    if (sub.hasRange && sub.lo >= 0LL) {
                        return sub;
                    }
                    return VexDoctor_intervalRange(0LL, LLONG_MAX);
                }
            }
            return sub;
        }
        case VEX_EXPR_TERNARY: {
            VexInterval ta = VexDoctor_evalInterval(mc, st, (*e).as.ternary.thenExpr);
            VexInterval tb = VexDoctor_evalInterval(mc, st, (*e).as.ternary.elseExpr);
            if (ta.hasRange && tb.hasRange) {
                i64 lo = ta.lo < tb.lo ? ta.lo : tb.lo;
                i64 hi = ta.hi > tb.hi ? ta.hi : tb.hi;
                return VexDoctor_intervalRange(lo, hi);
            }
            return VexDoctor_intervalUnknown();
        }
        case VEX_EXPR_CALL: {
            readonly VexMethod *calleeMeth = VexDoctor_resolveCallMethod((*mc).ov, (*mc).file, mc, e, nullptr);
            if (calleeMeth && !(*calleeMeth).returnIsSlice) {
                i64 tLo = 0LL;
                i64 tHi = 0LL;
                if (Primitive_intBounds((*calleeMeth).returnType, &tLo, &tHi)) {
                    if ((*calleeMeth).isAbsolute) {
                        i64 minLo = (*calleeMeth).isNonZero ? 1LL : 0LL;
                        if (tLo < minLo) {
                            tLo = minLo;
                        }
                        return VexDoctor_intervalRange(tLo, tHi);
                    }
                    if (vex_prim_is_unsigned((*calleeMeth).returnType)) {
                        if ((*calleeMeth).isNonZero && tLo < 1LL) {
                            tLo = 1LL;
                        }
                        return VexDoctor_intervalRange(tLo, tHi);
                    }
                }
            }
            return VexDoctor_intervalUnknown();
        }
        default:
            return VexDoctor_intervalUnknown();
    }
}

bool VexDoctor_extractLinear(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                    readonly VexExpr *e, bytes *outSlot, i64 *outOffset)
{
    if (!e || !outSlot || !outOffset) {
        return false;
    }
    while ((*e).kind == VEX_EXPR_CAST && !(*e).as.cast.isDiscard && !(*e).as.cast.isSlice) {
        e = (*e).as.cast.operand;
        if (!e) {
            return false;
        }
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
        if (idx != (bytes) -1 && (*mc).slots[idx].isInt) {
            *outSlot = idx;
            *outOffset = 0LL;
            return true;
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_MEMBER && (*e).as.member.object &&
        (*(*e).as.member.object).kind == VEX_EXPR_SELF) {
        bytes idx = VexDoctor_findSlot(mc, (*e).as.member.field, true);
        if (idx != (bytes) -1 && (*mc).slots[idx].isInt) {
            *outSlot = idx;
            *outOffset = 0LL;
            return true;
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_BINARY &&
        ((*e).as.binary.op == VEX_TOK_PLUS || (*e).as.binary.op == VEX_TOK_MINUS)) {
        VexInterval rv = VexDoctor_evalInterval(mc, st, (*e).as.binary.right);
        if (rv.hasRange && rv.lo == rv.hi) {
            bytes s = 0u;
            i64 off = 0LL;
            if (VexDoctor_extractLinear(mc, st, (*e).as.binary.left, &s, &off)) {
                *outSlot = s;
                *outOffset = (*e).as.binary.op == VEX_TOK_PLUS ? (off + rv.lo) : (off - rv.lo);
                return true;
            }
        }
        if ((*e).as.binary.op == VEX_TOK_PLUS) {
            VexInterval lv = VexDoctor_evalInterval(mc, st, (*e).as.binary.left);
            if (lv.hasRange && lv.lo == lv.hi) {
                bytes s = 0u;
                i64 off = 0LL;
                if (VexDoctor_extractLinear(mc, st, (*e).as.binary.right, &s, &off)) {
                    *outSlot = s;
                    *outOffset = off + lv.lo;
                    return true;
                }
            }
        }
    }
    return false;
}

bool VexDoctor_extractScaledLinear(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                   readonly VexExpr *e, bytes *outBase, i64 *outScale, i64 *outOffset)
{
    if (!e || !outBase || !outScale || !outOffset) {
        return false;
    }
    while ((*e).kind == VEX_EXPR_CAST && !(*e).as.cast.isDiscard && !(*e).as.cast.isSlice) {
        e = (*e).as.cast.operand;
        if (!e) {
            return false;
        }
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
        if (idx != (bytes) -1 && (*mc).slots[idx].isInt) {
            for (u32 i = 0u; i < (*st).affineCount; i++) {
                if ((bytes) (*st).affines[i].slot == idx) {
                    *outBase = (bytes) (*st).affines[i].baseSlot;
                    *outScale = (*st).affines[i].scale;
                    *outOffset = (*st).affines[i].offset;
                    return true;
                }
            }
            *outBase = idx;
            *outScale = 1LL;
            *outOffset = 0LL;
            return true;
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_MEMBER && (*e).as.member.object &&
        (*(*e).as.member.object).kind == VEX_EXPR_SELF) {
        bytes idx = VexDoctor_findSlot(mc, (*e).as.member.field, true);
        if (idx != (bytes) -1 && (*mc).slots[idx].isInt) {
            for (u32 i = 0u; i < (*st).affineCount; i++) {
                if ((bytes) (*st).affines[i].slot == idx) {
                    *outBase = (bytes) (*st).affines[i].baseSlot;
                    *outScale = (*st).affines[i].scale;
                    *outOffset = (*st).affines[i].offset;
                    return true;
                }
            }
            *outBase = idx;
            *outScale = 1LL;
            *outOffset = 0LL;
            return true;
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_BINARY) {
        if ((*e).as.binary.op == VEX_TOK_PLUS || (*e).as.binary.op == VEX_TOK_MINUS) {
            VexInterval rv = VexDoctor_evalInterval(mc, st, (*e).as.binary.right);
            if (rv.hasRange && rv.lo == rv.hi) {
                bytes s = 0u;
                i64 sc = 0LL;
                i64 off = 0LL;
                if (VexDoctor_extractScaledLinear(mc, st, (*e).as.binary.left, &s, &sc, &off)) {
                    *outBase = s;
                    *outScale = sc;
                    *outOffset = (*e).as.binary.op == VEX_TOK_PLUS ? (off + rv.lo) : (off - rv.lo);
                    return true;
                }
            }
            if ((*e).as.binary.op == VEX_TOK_PLUS) {
                VexInterval lv = VexDoctor_evalInterval(mc, st, (*e).as.binary.left);
                if (lv.hasRange && lv.lo == lv.hi) {
                    bytes s = 0u;
                    i64 sc = 0LL;
                    i64 off = 0LL;
                    if (VexDoctor_extractScaledLinear(mc, st, (*e).as.binary.right, &s, &sc, &off)) {
                        *outBase = s;
                        *outScale = sc;
                        *outOffset = off + lv.lo;
                        return true;
                    }
                }
            }
        } else if ((*e).as.binary.op == VEX_TOK_STAR) {
            VexInterval rv = VexDoctor_evalInterval(mc, st, (*e).as.binary.right);
            if (rv.hasRange && rv.lo == rv.hi && rv.lo >= 1LL && rv.lo < 1000000000LL) {
                bytes s = 0u;
                i64 sc = 0LL;
                i64 off = 0LL;
                if (VexDoctor_extractScaledLinear(mc, st, (*e).as.binary.left, &s, &sc, &off) &&
                    sc <= LLONG_MAX / rv.lo && off > LLONG_MIN / 2 && off < LLONG_MAX / 2) {
                    *outBase = s;
                    *outScale = sc * rv.lo;
                    *outOffset = off * rv.lo;
                    return true;
                }
            }
            VexInterval lv = VexDoctor_evalInterval(mc, st, (*e).as.binary.left);
            if (lv.hasRange && lv.lo == lv.hi && lv.lo >= 1LL && lv.lo < 1000000000LL) {
                bytes s = 0u;
                i64 sc = 0LL;
                i64 off = 0LL;
                if (VexDoctor_extractScaledLinear(mc, st, (*e).as.binary.right, &s, &sc, &off) &&
                    sc <= LLONG_MAX / lv.lo && off > LLONG_MIN / 2 && off < LLONG_MAX / 2) {
                    *outBase = s;
                    *outScale = sc * lv.lo;
                    *outOffset = off * lv.lo;
                    return true;
                }
            }
        }
    }
    return false;
}

bool VexDoctor_extractSumLinear(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                       readonly VexExpr *e, bytes *outA, bytes *outB, i64 *outOffset)
{
    if (!e || !outA || !outB || !outOffset) {
        return false;
    }
    while ((*e).kind == VEX_EXPR_CAST && !(*e).as.cast.isDiscard && !(*e).as.cast.isSlice) {
        e = (*e).as.cast.operand;
        if (!e) {
            return false;
        }
    }
    if ((*e).kind != VEX_EXPR_BINARY) {
        return false;
    }
    if ((*e).as.binary.op == VEX_TOK_PLUS) {
        bytes sA = 0u;
        bytes sB = 0u;
        i64 offA = 0LL;
        i64 offB = 0LL;
        if (VexDoctor_extractLinear(mc, st, (*e).as.binary.left, &sA, &offA) &&
            VexDoctor_extractLinear(mc, st, (*e).as.binary.right, &sB, &offB)) {
            *outA = sA;
            *outB = sB;
            *outOffset = offA + offB;
            return true;
        }
        VexInterval rv = VexDoctor_evalInterval(mc, st, (*e).as.binary.right);
        if (rv.hasRange && rv.lo == rv.hi) {
            i64 innerOff = 0LL;
            if (VexDoctor_extractSumLinear(mc, st, (*e).as.binary.left, &sA, &sB, &innerOff)) {
                *outA = sA;
                *outB = sB;
                *outOffset = innerOff + rv.lo;
                return true;
            }
        }
        VexInterval lv = VexDoctor_evalInterval(mc, st, (*e).as.binary.left);
        if (lv.hasRange && lv.lo == lv.hi) {
            i64 innerOff = 0LL;
            if (VexDoctor_extractSumLinear(mc, st, (*e).as.binary.right, &sA, &sB, &innerOff)) {
                *outA = sA;
                *outB = sB;
                *outOffset = innerOff + lv.lo;
                return true;
            }
        }
    } else if ((*e).as.binary.op == VEX_TOK_MINUS) {
        VexInterval rv = VexDoctor_evalInterval(mc, st, (*e).as.binary.right);
        if (rv.hasRange && rv.lo == rv.hi) {
            bytes sA = 0u;
            bytes sB = 0u;
            i64 innerOff = 0LL;
            if (VexDoctor_extractSumLinear(mc, st, (*e).as.binary.left, &sA, &sB, &innerOff)) {
                *outA = sA;
                *outB = sB;
                *outOffset = innerOff - rv.lo;
                return true;
            }
        }
    }
    return false;
}

bool VexDoctor_evalExprNonZero(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                      readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    VexInterval iv = VexDoctor_evalInterval(mc, st, e);
    if (iv.hasRange && (iv.lo > 0LL || iv.hi < 0LL)) {
        return true;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
        if (idx != (bytes) -1) {
            if ((*mc).slots[idx].isNonZero) {
                return true;
            }
            if ((*st).nonZero && (*st).nonZero[idx] != 0u) {
                return true;
            }
        }
    } else if ((*e).kind == VEX_EXPR_MEMBER && (*e).as.member.object &&
               (*(*e).as.member.object).kind == VEX_EXPR_SELF) {
        bytes idx = VexDoctor_findSlot(mc, (*e).as.member.field, true);
        if (idx != (bytes) -1) {
            if ((*mc).slots[idx].isNonZero) {
                return true;
            }
            if ((*st).nonZero && (*st).nonZero[idx] != 0u) {
                return true;
            }
        }
    } else if ((*e).kind == VEX_EXPR_CAST && !(*e).as.cast.isDiscard && !(*e).as.cast.isSlice) {
        return VexDoctor_evalExprNonZero(mc, st, (*e).as.cast.operand);
    } else if ((*e).kind == VEX_EXPR_BINARY && (*e).as.binary.op == VEX_TOK_PIPE) {
        return VexDoctor_evalExprNonZero(mc, st, (*e).as.binary.left) ||
               VexDoctor_evalExprNonZero(mc, st, (*e).as.binary.right);
    } else if ((*e).kind == VEX_EXPR_CALL) {
        readonly VexMethod *calleeMeth = VexDoctor_resolveCallMethod((*mc).ov, (*mc).file, mc, e, nullptr);
        if (calleeMeth && (*calleeMeth).isNonZero) {
            return true;
        }
    }
    return false;
}

bool VexDoctor_isFloatOrVecExpr(readonly VexDocMethodCtx *mc, readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_FLOAT:
            return true;
        case VEX_EXPR_IDENT: {
            bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
            if (idx != (bytes) -1) {
                return (*mc).slots[idx].isFloat;
            }
            return false;
        }
        case VEX_EXPR_CAST:
            return !(*e).as.cast.isSlice &&
                   (vex_prim_is_float((*e).as.cast.typeName) ||
                    vex_prim_is_fixed((*e).as.cast.typeName) ||
                    vex_prim_is_vec((*e).as.cast.typeName) ||
                    vex_prim_is_mat((*e).as.cast.typeName));
        case VEX_EXPR_UNARY:
            return VexDoctor_isFloatOrVecExpr(mc, (*e).as.unary.operand);
        case VEX_EXPR_BINARY:
            return VexDoctor_isFloatOrVecExpr(mc, (*e).as.binary.left) ||
                   VexDoctor_isFloatOrVecExpr(mc, (*e).as.binary.right);
        case VEX_EXPR_MEMBER:
            if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_SELF) {
                bytes idx = VexDoctor_findSlot(mc, (*e).as.member.field, true);
                if (idx != (bytes) -1) {
                    return (*mc).slots[idx].isFloat;
                }
            }
            if (VexStr_equalsC((*e).as.member.field, "x") || VexStr_equalsC((*e).as.member.field, "y") ||
                VexStr_equalsC((*e).as.member.field, "z") || VexStr_equalsC((*e).as.member.field, "w")) {
                return VexDoctor_isFloatOrVecExpr(mc, (*e).as.member.object);
            }
            return false;
        case VEX_EXPR_CALL:
            if ((*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                (*(*e).as.call.callee).as.member.object &&
                (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT &&
                VexStr_equalsC((*(*(*e).as.call.callee).as.member.object).as.lit, "Math")) {
                return true;
            }
            return false;
        default:
            return false;
    }
}

u32 VexDoctor_intExprBitWidth(readonly VexDocMethodCtx *mc, readonly VexExpr *e)
{
    if (!e) {
        return 64u;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
        if (idx != (bytes) -1) {
            u32 w = vex_prim_int_bit_width((*mc).slots[idx].typeName);
            if (w > 0u) {
                return w;
            }
        }
    } else if ((*e).kind == VEX_EXPR_CAST && !(*e).as.cast.isSlice) {
        u32 w = vex_prim_int_bit_width((*e).as.cast.typeName);
        if (w > 0u) {
            return w;
        }
    }
    return 64u;
}

