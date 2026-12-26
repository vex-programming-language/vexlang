#include "doctor/doctor.h"
#include "instance/instance.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool VexDoctor_exprBorrowsLocal(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                     readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
        if (idx != (bytes) -1) {
            if ((*mc).slots[idx].isLocalArray && !(*mc).slots[idx].isParam) {
                return true;
            }
            return (*st).borrowsLocal[idx] != 0u;
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_SLICE) {
        return VexDoctor_exprBorrowsLocal(mc, st, (*e).as.slice.object);
    }
    if ((*e).kind == VEX_EXPR_INDEX) {
        return VexDoctor_exprBorrowsLocal(mc, st, (*e).as.index.object);
    }
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee &&
        (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER) {
        VexStr mname = (*(*e).as.call.callee).as.member.field;
        if (VexStr_equalsC(mname, "view") || VexStr_equalsC(mname, "slice") ||
            VexStr_equalsC(mname, "asSlice") || VexStr_equalsC(mname, "borrow")) {
            return VexDoctor_exprBorrowsLocal(mc, st, (*(*e).as.call.callee).as.member.object);
        }
    }
    return false;
}

static bool VexDoctor_exprHasLocalView(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                       readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_CAST) {
        return VexDoctor_exprHasLocalView(mc, st, (*e).as.cast.operand);
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
        if (idx != (bytes) -1) {
            if (((*mc).slots[idx].isSlice && !(*mc).slots[idx].isParam) ||
                (*st).borrowsLocal[idx] != 0u) {
                return true;
            }
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_SLICE) {
        return true;
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        return VexDoctor_exprHasLocalView(mc, st, (*e).as.member.object);
    }
    if ((*e).kind == VEX_EXPR_CALL) {
        if (VexDoctor_exprBorrowsLocal(mc, st, e)) {
            return true;
        }
        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
            if (VexDoctor_exprHasLocalView(mc, st, (*e).as.call.args[i])) {
                return true;
            }
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_BINARY) {
        return VexDoctor_exprHasLocalView(mc, st, (*e).as.binary.left) ||
               VexDoctor_exprHasLocalView(mc, st, (*e).as.binary.right);
    }
    if ((*e).kind == VEX_EXPR_LAMBDA) {
        for (bytes i = 0u; i < (*e).as.lambda.bodyCount; i++) {
            readonly VexStmt *bs = (*e).as.lambda.body[i];
            if (!bs) {
                continue;
            }
            if ((*bs).kind == VEX_STMT_EXPR && VexDoctor_exprHasLocalView(mc, st, (*bs).as.exprStmt.expr)) {
                return true;
            }
            if ((*bs).kind == VEX_STMT_RETURN && VexDoctor_exprHasLocalView(mc, st, (*bs).as.ret.value)) {
                return true;
            }
            if ((*bs).kind == VEX_STMT_ASSIGN && VexDoctor_exprHasLocalView(mc, st, (*bs).as.assign.value)) {
                return true;
            }
            if ((*bs).kind == VEX_STMT_VAR_DECL && VexDoctor_exprHasLocalView(mc, st, (*bs).as.varDecl.init)) {
                return true;
            }
        }
        return false;
    }
    return false;
}

static fn VexDoctor_checkSyncReentrant(VexDocMethodCtx *mc, readonly VexExpr *e, u8 *seenBuf)
{
    if (!e || !seenBuf) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_IDENT: {
            bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
            if (idx != (bytes) -1 && (*mc).slots[idx].isSync) {
                if (seenBuf[idx] != 0u) {
                    vex_err_sync_deadlock_reentrant_access((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
                    (*mc).hadError = true;
                } else {
                    seenBuf[idx] = 1u;
                }
            }
            break;
        }
        case VEX_EXPR_MEMBER:
            VexDoctor_checkSyncReentrant(mc, (*e).as.member.object, seenBuf);
            break;
        case VEX_EXPR_BINARY:
            VexDoctor_checkSyncReentrant(mc, (*e).as.binary.left, seenBuf);
            VexDoctor_checkSyncReentrant(mc, (*e).as.binary.right, seenBuf);
            break;
        case VEX_EXPR_UNARY:
            VexDoctor_checkSyncReentrant(mc, (*e).as.unary.operand, seenBuf);
            break;
        case VEX_EXPR_POSTFIX:
            VexDoctor_checkSyncReentrant(mc, (*e).as.postfix.operand, seenBuf);
            break;
        case VEX_EXPR_CAST:
            VexDoctor_checkSyncReentrant(mc, (*e).as.cast.operand, seenBuf);
            break;
        case VEX_EXPR_CALL:
            VexDoctor_checkSyncReentrant(mc, (*e).as.call.callee, seenBuf);
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                VexDoctor_checkSyncReentrant(mc, (*e).as.call.args[i], seenBuf);
            }
            break;
        case VEX_EXPR_INDEX:
            VexDoctor_checkSyncReentrant(mc, (*e).as.index.object, seenBuf);
            VexDoctor_checkSyncReentrant(mc, (*e).as.index.index, seenBuf);
            break;
        case VEX_EXPR_SLICE:
            VexDoctor_checkSyncReentrant(mc, (*e).as.slice.object, seenBuf);
            VexDoctor_checkSyncReentrant(mc, (*e).as.slice.start, seenBuf);
            VexDoctor_checkSyncReentrant(mc, (*e).as.slice.end, seenBuf);
            VexDoctor_checkSyncReentrant(mc, (*e).as.slice.step, seenBuf);
            break;
        default:
            break;
    }
}

static fn VexDoctor_checkSyncReentrantExpr(VexDocMethodCtx *mc, readonly VexExpr *e)
{
    if (!e || (*mc).slotCount == 0u) {
        return;
    }
    u8 syncStack[64];
    u8 *seenBuf = syncStack;
    if ((*mc).slotCount > 64u) {
        seenBuf = (u8*) VexCompilerArena_alloc((*mc).arena, (*mc).slotCount * sizeof(u8));
    }
    memset(seenBuf, 0, (*mc).slotCount * sizeof(u8));
    VexDoctor_checkSyncReentrant(mc, e, seenBuf);
}

fn VexDoctor_markExprReads(readonly VexDocMethodCtx *mc, VexDocState *st,
                                  readonly VexExpr *e, bool markEscape)
{
    if (!e) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_IDENT: {
            bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
            if (idx != (bytes) -1) {
                (*st).unreadStore[idx] = 0u;
                if (markEscape) {
                    (*st).escaped[idx] = 1u;
                    if ((*st).aliasWords > 0u && (*st).aliasBits) {
                        for (bytes k = 0u; k < (*mc).slotCount; k++) {
                            if (VexDoctor_aliasTestBit((*st).aliasBits, (*st).aliasWords, idx, k) ||
                                VexDoctor_aliasTestBit((*st).aliasBits, (*st).aliasWords, k, idx)) {
                                (*st).escaped[k] = 1u;
                            }
                        }
                    }
                }
            }
            break;
        }
        case VEX_EXPR_MEMBER:
            VexDoctor_markExprReads(mc, st, (*e).as.member.object, false);
            break;
        case VEX_EXPR_BINARY:
            VexDoctor_markExprReads(mc, st, (*e).as.binary.left, false);
            VexDoctor_markExprReads(mc, st, (*e).as.binary.right, false);
            break;
        case VEX_EXPR_TERNARY:
            VexDoctor_markExprReads(mc, st, (*e).as.ternary.cond, false);
            VexDoctor_markExprReads(mc, st, (*e).as.ternary.thenExpr, markEscape);
            VexDoctor_markExprReads(mc, st, (*e).as.ternary.elseExpr, markEscape);
            break;
        case VEX_EXPR_UNARY:
            VexDoctor_markExprReads(mc, st, (*e).as.unary.operand, false);
            break;
        case VEX_EXPR_POSTFIX:
            VexDoctor_markExprReads(mc, st, (*e).as.postfix.operand, false);
            break;
        case VEX_EXPR_CAST:
            VexDoctor_markExprReads(mc, st, (*e).as.cast.operand, markEscape);
            break;
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                VexDoctor_markExprReads(mc, st, (*e).as.viewLit.items[i], markEscape);
            }
            break;
        case VEX_EXPR_CALL: {
            VexDoctor_markExprReads(mc, st, (*e).as.call.callee, false);
            bool argsEscape = true;
            readonly VexExpr *cal = (*e).as.call.callee;
            if (cal && (*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
                VexStr clsN = (*(*cal).as.member.object).as.lit;
                VexStr fnN = (*cal).as.member.field;
                if (VexStr_equalsC(clsN, "String") &&
                    (VexStr_equalsC(fnN, "equals") || VexStr_equalsC(fnN, "isEmpty") ||
                     VexStr_equalsC(fnN, "concatenate") || VexStr_equalsC(fnN, "join") ||
                     VexStr_equalsC(fnN, "startsWith") || VexStr_equalsC(fnN, "endsWith") ||
                     VexStr_equalsC(fnN, "contains") || VexStr_equalsC(fnN, "indexOf") ||
                     VexStr_equalsC(fnN, "lastIndexOf") || VexStr_equalsC(fnN, "compare") ||
                     VexStr_equalsC(fnN, "split") || VexStr_equalsC(fnN, "splitLine") ||
                     VexStr_equalsC(fnN, "hash"))) {
                    argsEscape = false;
                } else if (VexStr_equalsC(clsN, "File") &&
                           (VexStr_equalsC(fnN, "exists") || VexStr_equalsC(fnN, "sizeOf") ||
                            VexStr_equalsC(fnN, "mtimeMs") || VexStr_equalsC(fnN, "inode") ||
                            VexStr_equalsC(fnN, "readAllBytes") || VexStr_equalsC(fnN, "readAllText") ||
                            VexStr_equalsC(fnN, "isBinary"))) {
                    argsEscape = false;
                } else if (VexStr_equalsC(clsN, "Directory") &&
                           (VexStr_equalsC(fnN, "exists") || VexStr_equalsC(fnN, "list") ||
                            VexStr_equalsC(fnN, "listEntries"))) {
                    argsEscape = false;
                } else if (VexStr_equalsC(clsN, "FileWatchProps") &&
                           VexStr_equalsC(fnN, "matchesIgnore")) {
                    argsEscape = false;
                } else if (VexStr_equalsC(clsN, "Object") &&
                           VexStr_equalsC(fnN, "equals")) {
                    argsEscape = false;
                }
            }
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                VexDoctor_markExprReads(mc, st, (*e).as.call.args[i], argsEscape);
            }
            break;
        }
        case VEX_EXPR_INDEX: {
            bool idxMaySlice = false;
            readonly VexExpr *idxE = (*e).as.index.index;
            if (idxE && (*idxE).kind == VEX_EXPR_VIEW_LIT) {
                idxMaySlice = true;
            } else if (idxE && (*idxE).kind == VEX_EXPR_IDENT) {
                bytes iSlot = VexDoctor_findSlot(mc, (*idxE).as.lit, false);
                if (iSlot != (bytes) -1 && VexStr_equalsC((*mc).slots[iSlot].typeName, "range")) {
                    idxMaySlice = true;
                }
            }
            VexDoctor_markExprReads(mc, st, (*e).as.index.object, idxMaySlice ? markEscape : false);
            VexDoctor_markExprReads(mc, st, (*e).as.index.index, false);
            break;
        }
        case VEX_EXPR_SLICE:
            VexDoctor_markExprReads(mc, st, (*e).as.slice.object, markEscape);
            VexDoctor_markExprReads(mc, st, (*e).as.slice.start, false);
            VexDoctor_markExprReads(mc, st, (*e).as.slice.end, false);
            VexDoctor_markExprReads(mc, st, (*e).as.slice.step, false);
            break;
        default:
            break;
    }
}

fn VexDoctor_checkLeaksAtExit(VexDocMethodCtx *mc, readonly VexDocState *st)
{
    for (bytes i = 0u; i < (*mc).slotCount; i++) {
        readonly VexDocSlot *sl = &(*mc).slots[i];
        if ((*sl).isCloseable && !(*sl).isParam && !(*sl).isSelfField) {
            if ((*st).escaped[i] == 0u &&
                ((*st).closeSt[i] == VEX_CLOSE_OPEN || (*st).closeSt[i] == VEX_CLOSE_MAYBE_CLOSED)) {
                if (!(*mc).unclosedErr || (*mc).unclosedErr[i] == 0u) {
                    if ((*mc).unclosedErr) {
                        (*mc).unclosedErr[i] = 1u;
                    }
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*sl).declLine, (*sl).declCol,
                            "%s:%u:%u: error: [UNCLOSED] closeable local '%.*s' is not closed on all exit paths before leaving scope\n",
                            (*(*mc).file).filename, (*sl).declLine, (*sl).declCol,
                            (i32) (*sl).name.len, (*sl).name.data);
                    (*mc).hadError = true;
                }
            }
        }
    }
}

fn VexDoctor_mustAliasDetach(u64 *bits, bytes words, bytes slotCount, bytes idx)
{
    if (!bits || words == 0u || idx >= slotCount) {
        return;
    }
    bytes w = idx / 64u;
    u64 mask = ~(1ULL << (idx % 64u));
    for (bytes k = 0u; k < slotCount; k++) {
        if (k != idx) {
            bits[k * words + w] &= mask;
        }
    }
    VexDoctor_aliasClearRow(bits, words, idx);
    VexDoctor_aliasSetBit(bits, words, idx, idx);
}

fn VexDoctor_mustAliasJoinEq(u64 *bits, bytes words, bytes slotCount, bytes dst, bytes src)
{
    if (!bits || words == 0u || dst >= slotCount || src >= slotCount) {
        return;
    }
    if (dst == src) {
        return;
    }
    VexDoctor_mustAliasDetach(bits, words, slotCount, dst);
    VexDoctor_aliasCopyRow(bits, words, dst, src);
    VexDoctor_aliasSetBit(bits, words, dst, dst);
    VexDoctor_aliasSetBit(bits, words, dst, src);
    for (bytes k = 0u; k < slotCount; k++) {
        if (VexDoctor_aliasTestBit(bits, words, src, k)) {
            VexDoctor_aliasSetBit(bits, words, k, dst);
        }
    }
}

bool VexDoctor_hasOtherLiveMustAlias(readonly VexDocMethodCtx *mc, readonly VexDocState *st, bytes idx)
{
    if (!mc || !st || !(*st).mustAliasBits || (*st).aliasWords == 0u || idx >= (*mc).slotCount) {
        return false;
    }
    for (bytes k = 0u; k < (*mc).slotCount; k++) {
        if (k == idx) {
            continue;
        }
        if (VexDoctor_aliasTestBit((*st).mustAliasBits, (*st).aliasWords, idx, k) &&
            (*st).live[k] == VEX_LIVENESS_ALIVE &&
            (*st).nullSt[k] != VEX_NULL_DEFINITELY_NULL) {
            return true;
        }
    }
    return false;
}

static bool VexDoctor_exprIsOwningAlloc(readonly VexDocMethodCtx *mc, bytes idx, readonly VexExpr *e)
{
    if (!mc || !e || idx >= (*mc).slotCount) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_NULL) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
        VexStr cname = (*(*e).as.call.callee).as.lit;
        if (VexStr_equalsC(cname, "Array")) {
            return true;
        }
        readonly VexFile *cls = (*mc).ov ? vex_overseer_find_class((*mc).ov, cname) : nullptr;
        if (cls && !(*cls).isScalar && !(*cls).isPrimitive && (*mc).slots[idx].isHandle) {
            return true;
        }
    }
    if ((*mc).slots[idx].isOwnedAlloc && (*e).kind != VEX_EXPR_IDENT) {
        return true;
    }
    return false;
}

static bool VexDoctor_methodReturnsFreshArray(readonly VexOverseer *ov, readonly VexFile *cls,
                                              readonly VexMethod *m, u32 depth);

/**
 * Resolves a call expression to its target method definition in the overseer.
 *
 * @param ov       overseer containing parsed classes
 * @param curFile  enclosing class file for unqualified or self calls
 * @param mc       optional caller method context for local receiver lookup
 * @param callExpr call expression to resolve
 * @param outCls   receives the declaring class file when found
 * @return matching method declaration, or nullptr if unresolved
 */
readonly VexMethod *VexDoctor_resolveCallMethod(readonly VexOverseer *ov,
                                                readonly VexFile *curFile,
                                                readonly VexDocMethodCtx *mc,
                                                readonly VexExpr *callExpr,
                                                readonly VexFile **outCls)
{
    if (!ov || !callExpr || (*callExpr).kind != VEX_EXPR_CALL || !(*callExpr).as.call.callee) {
        return nullptr;
    }
    readonly VexExpr *cal = (*callExpr).as.call.callee;
    readonly VexFile *cls = nullptr;
    VexStr mname;
    memset(&mname, 0, sizeof(VexStr));
    if ((*cal).kind == VEX_EXPR_IDENT) {
        cls = curFile;
        mname = (*cal).as.lit;
    } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
        mname = (*cal).as.member.field;
        readonly VexExpr *obj = (*cal).as.member.object;
        if ((*obj).kind == VEX_EXPR_SELF) {
            cls = curFile;
        } else if ((*obj).kind == VEX_EXPR_IDENT) {
            cls = vex_overseer_find_class(ov, (*obj).as.lit);
            if (!cls && mc) {
                bytes oidx = VexDoctor_findSlot(mc, (*obj).as.lit, false);
                if (oidx != (bytes) -1 && (*mc).slots[oidx].typeName.len > 0u) {
                    cls = vex_overseer_find_class(ov, (*mc).slots[oidx].typeName);
                }
            }
        }
    }
    if (!cls || mname.len == 0u) {
        return nullptr;
    }
    readonly VexFile *cur = cls;
    for (u32 hop = 0u; cur && hop < 16u; hop++) {
        for (bytes mi = 0u; mi < (*cur).methodCount; mi++) {
            readonly VexMethod *m = &(*cur).methods[mi];
            if ((*m).isConstruct || (*m).isDeconstruct || !VexStr_equals((*m).name, mname)) {
                continue;
            }
            bytes nonSelf = 0u;
            for (bytes pi = 0u; pi < (*m).paramCount; pi++) {
                if (!(*m).params[pi].isSelf) {
                    nonSelf = nonSelf + 1u;
                }
            }
            if (nonSelf == (*callExpr).as.call.argCount || (*m).paramCount == (*callExpr).as.call.argCount) {
                if (outCls) {
                    *outCls = cur;
                }
                return m;
            }
        }
        if ((*cur).parentName.len == 0u) {
            break;
        }
        cur = vex_overseer_find_class(ov, (*cur).parentName);
    }
    return nullptr;
}

/**
 * Checks whether an expression directly produces a freshly allocated array or null.
 *
 * @param ov    overseer for resolving transitive factory calls
 * @param cls   enclosing class file
 * @param e     expression to inspect
 * @param depth recursion depth bound
 * @return true when e provably produces a fresh owned array or null
 */
static bool VexDoctor_exprIsFreshArrayExpr(readonly VexOverseer *ov, readonly VexFile *cls,
                                           readonly VexExpr *e, u32 depth)
{
    if (!e || (*e).kind == VEX_EXPR_NULL || (*e).kind == VEX_EXPR_EMPTY_BLOCK) {
        return true;
    }
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee) {
        if ((*(*e).as.call.callee).kind == VEX_EXPR_IDENT &&
            VexStr_equalsC((*(*e).as.call.callee).as.lit, "Array")) {
            return true;
        }
        if (depth < 4u) {
            readonly VexFile *calleeCls = nullptr;
            readonly VexMethod *calleeMeth = VexDoctor_resolveCallMethod(ov, cls, nullptr, e, &calleeCls);
            if (calleeMeth) {
                return VexDoctor_methodReturnsFreshArray(ov, calleeCls, calleeMeth, depth + 1u);
            }
        }
    }
    return false;
}

/**
 * Walks a statement list verifying that a named local is only initialized or
 * assigned fresh arrays and never stored into an object field.
 *
 * @param ov      overseer for transitive call inspection
 * @param cls     enclosing class file
 * @param stmts   statement list to inspect
 * @param count   number of statements in stmts
 * @param varName local variable name being verified
 * @param depth   recursion depth bound
 * @param sawDecl set to true when the local declaration is encountered
 * @param ok      set to false when a non-fresh assignment or field store occurs
 */
static fn VexDoctor_scanFreshArrayLocalStmts(readonly VexOverseer *ov, readonly VexFile *cls,
                                             VexStmt *readonly *stmts, bytes count,
                                             VexStr varName, u32 depth,
                                             bool *sawDecl, bool *ok)
{
    if (!stmts || !*ok) {
        return;
    }
    for (bytes i = 0u; i < count && *ok; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL: {
                if (VexStr_equals((*s).as.varDecl.varName, varName)) {
                    *sawDecl = true;
                    if (!VexDoctor_exprIsFreshArrayExpr(ov, cls, (*s).as.varDecl.init, depth)) {
                        *ok = false;
                    }
                }
                break;
            }
            case VEX_STMT_ASSIGN: {
                readonly VexExpr *tgt = (*s).as.assign.target;
                readonly VexExpr *val = (*s).as.assign.value;
                if (tgt && (*tgt).kind == VEX_EXPR_IDENT && VexStr_equals((*tgt).as.lit, varName)) {
                    if (!VexDoctor_exprIsFreshArrayExpr(ov, cls, val, depth)) {
                        *ok = false;
                    }
                } else if (tgt && (*tgt).kind == VEX_EXPR_MEMBER &&
                           val && (*val).kind == VEX_EXPR_IDENT && VexStr_equals((*val).as.lit, varName)) {
                    *ok = false;
                }
                break;
            }
            case VEX_STMT_IF:
                VexDoctor_scanFreshArrayLocalStmts(ov, cls, (*s).as.ifStmt.thenStmts,
                                                   (*s).as.ifStmt.thenCount, varName, depth, sawDecl, ok);
                VexDoctor_scanFreshArrayLocalStmts(ov, cls, (*s).as.ifStmt.elseStmts,
                                                   (*s).as.ifStmt.elseCount, varName, depth, sawDecl, ok);
                break;
            case VEX_STMT_WHILE:
                VexDoctor_scanFreshArrayLocalStmts(ov, cls, (*s).as.whileStmt.body,
                                                   (*s).as.whileStmt.bodyCount, varName, depth, sawDecl, ok);
                break;
            case VEX_STMT_FOR_C:
                VexDoctor_scanFreshArrayLocalStmts(ov, cls, (*s).as.forC.body,
                                                   (*s).as.forC.bodyCount, varName, depth, sawDecl, ok);
                break;
            case VEX_STMT_FOR_IN:
                VexDoctor_scanFreshArrayLocalStmts(ov, cls, (*s).as.forIn.body,
                                                   (*s).as.forIn.bodyCount, varName, depth, sawDecl, ok);
                break;
            case VEX_STMT_SWITCH: {
                for (bytes ci = 0u; ci < (*s).as.switchStmt.caseCount && *ok; ci++) {
                    VexDoctor_scanFreshArrayLocalStmts(ov, cls, (*s).as.switchStmt.cases[ci].body,
                                                       (*s).as.switchStmt.cases[ci].bodyCount,
                                                       varName, depth, sawDecl, ok);
                }
                break;
            }

            case VEX_STMT_BLOCK:
                VexDoctor_scanFreshArrayLocalStmts(ov, cls, (*s).as.block.stmts,
                                                   (*s).as.block.count, varName, depth, sawDecl, ok);
                break;
            default:
                break;
        }
    }
}

/**
 * Checks whether varName is a non-parameter local of m holding only a fresh array.
 *
 * @param ov      overseer for transitive call inspection
 * @param cls     enclosing class file
 * @param m       method containing varName
 * @param varName local variable name returned by m
 * @param depth   recursion depth bound
 * @return true when varName is a local initialized solely from fresh arrays
 */
static bool VexDoctor_varIsFreshArrayLocal(readonly VexOverseer *ov, readonly VexFile *cls,
                                           readonly VexMethod *m, VexStr varName, u32 depth)
{
    for (bytes pi = 0u; pi < (*m).paramCount; pi++) {
        if (VexStr_equals((*m).params[pi].name, varName)) {
            return false;
        }
    }
    bool sawDecl = false;
    bool ok = true;
    VexDoctor_scanFreshArrayLocalStmts(ov, cls, (*m).body, (*m).bodyCount, varName, depth, &sawDecl, &ok);
    return sawDecl && ok;
}

/**
 * Walks all return statements inside stmts checking that every return yields a fresh array.
 *
 * @param ov        overseer for transitive call inspection
 * @param cls       enclosing class file
 * @param m         enclosing method
 * @param stmts     statement list to inspect
 * @param count     number of statements in stmts
 * @param depth     recursion depth bound
 * @param sawReturn set to true when at least one return statement is seen
 * @param allFresh  set to false if any return path may return a borrowed array
 */
static fn VexDoctor_scanFreshArrayReturns(readonly VexOverseer *ov, readonly VexFile *cls,
                                          readonly VexMethod *m, VexStmt *readonly *stmts, bytes count,
                                          u32 depth, bool *sawReturn, bool *allFresh)
{
    if (!stmts || !*allFresh) {
        return;
    }
    for (bytes i = 0u; i < count && *allFresh; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_RETURN: {
                *sawReturn = true;
                readonly VexExpr *rv = (*s).as.ret.value;
                if (VexDoctor_exprIsFreshArrayExpr(ov, cls, rv, depth)) {
                    break;
                }
                if (rv && (*rv).kind == VEX_EXPR_IDENT &&
                    VexDoctor_varIsFreshArrayLocal(ov, cls, m, (*rv).as.lit, depth)) {
                    break;
                }
                *allFresh = false;
                break;
            }
            case VEX_STMT_IF:
                VexDoctor_scanFreshArrayReturns(ov, cls, m, (*s).as.ifStmt.thenStmts,
                                                (*s).as.ifStmt.thenCount, depth, sawReturn, allFresh);
                VexDoctor_scanFreshArrayReturns(ov, cls, m, (*s).as.ifStmt.elseStmts,
                                                (*s).as.ifStmt.elseCount, depth, sawReturn, allFresh);
                break;
            case VEX_STMT_WHILE:
                VexDoctor_scanFreshArrayReturns(ov, cls, m, (*s).as.whileStmt.body,
                                                (*s).as.whileStmt.bodyCount, depth, sawReturn, allFresh);
                break;
            case VEX_STMT_FOR_C:
                VexDoctor_scanFreshArrayReturns(ov, cls, m, (*s).as.forC.body,
                                                (*s).as.forC.bodyCount, depth, sawReturn, allFresh);
                break;
            case VEX_STMT_FOR_IN:
                VexDoctor_scanFreshArrayReturns(ov, cls, m, (*s).as.forIn.body,
                                                (*s).as.forIn.bodyCount, depth, sawReturn, allFresh);
                break;
            case VEX_STMT_SWITCH: {
                for (bytes ci = 0u; ci < (*s).as.switchStmt.caseCount && *allFresh; ci++) {
                    VexDoctor_scanFreshArrayReturns(ov, cls, m, (*s).as.switchStmt.cases[ci].body,
                                                    (*s).as.switchStmt.cases[ci].bodyCount,
                                                    depth, sawReturn, allFresh);
                }
                break;
            }

            case VEX_STMT_BLOCK:
                VexDoctor_scanFreshArrayReturns(ov, cls, m, (*s).as.block.stmts,
                                                (*s).as.block.count, depth, sawReturn, allFresh);
                break;
            default:
                break;
        }
    }
}

/**
 * Proves whether every return path of method m yields a freshly allocated owned array.
 *
 * @param ov    overseer for transitive call resolution
 * @param cls   declaring class file of m
 * @param m     method to inspect
 * @param depth recursion depth bound
 * @return true when m provably returns a fresh owned array on every return path
 */
static bool VexDoctor_methodReturnsFreshArray(readonly VexOverseer *ov, readonly VexFile *cls,
                                              readonly VexMethod *m, u32 depth)
{
    if (!ov || !cls || !m || (*m).bodyCount == 0u || depth > 4u) {
        return false;
    }
    bool sawReturn = false;
    bool allFresh = true;
    VexDoctor_scanFreshArrayReturns(ov, cls, m, (*m).body, (*m).bodyCount, depth, &sawReturn, &allFresh);
    return sawReturn && allFresh;
}

static bool VexDoctor_exprIsOwningDecl(readonly VexDocMethodCtx *mc, bytes idx, readonly VexExpr *e)
{
    if (!mc || idx >= (*mc).slotCount) {
        return false;
    }
    if (!e) {
        readonly VexDocSlot *usl = &(*mc).slots[idx];
        if (!(*usl).isSlice &&
            (VexStr_equalsC((*usl).typeName, "paged") || VexStr_equalsC((*usl).typeName, "Paged"))) {
            return true;
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_NULL) {
        return false;
    }
    readonly VexDocSlot *sl = &(*mc).slots[idx];
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee) {
        if ((*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
            VexStr cname = (*(*e).as.call.callee).as.lit;
            if (VexStr_equalsC(cname, "Array") &&
                ((*sl).isSlice || VexStr_equalsC((*sl).typeName, "array") || VexStr_equalsC((*sl).typeName, "Array"))) {
                return true;
            }
            readonly VexFile *cls = (*mc).ov ? vex_overseer_find_class((*mc).ov, cname) : nullptr;
            if (cls && !(*cls).isScalar && !(*cls).isPrimitive && (*sl).isHandle && !(*sl).isSlice) {
                return true;
            }
        }
        bool isArraySlot = ((*sl).isSlice ||
                            VexStr_equalsC((*sl).typeName, "array") ||
                            VexStr_equalsC((*sl).typeName, "Array")) &&
                           !VexStr_equalsC((*sl).typeName, "view") &&
                           !VexStr_equalsC((*sl).typeName, "View");
        if (isArraySlot && (*mc).ov) {
            readonly VexFile *calleeCls = nullptr;
            readonly VexMethod *calleeMeth = VexDoctor_resolveCallMethod((*mc).ov, (*mc).file, mc, e, &calleeCls);
            if (calleeMeth && VexDoctor_methodReturnsFreshArray((*mc).ov, calleeCls, calleeMeth, 0u)) {
                return true;
            }
        }
    }
    if (!(*sl).isSlice && VexStr_equalsC((*sl).typeName, "string")) {
        if ((*e).kind == VEX_EXPR_SLICE) {
            return true;
        }
        if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee &&
            (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
            (*(*e).as.call.callee).as.member.object &&
            (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT) {
            VexStr clsN = (*(*(*e).as.call.callee).as.member.object).as.lit;
            VexStr fnN = (*(*e).as.call.callee).as.member.field;
            if ((VexStr_equalsC(clsN, "String") &&
                 (VexStr_equalsC(fnN, "concatenate") || VexStr_equalsC(fnN, "join") ||
                  VexStr_equalsC(fnN, "parse") || VexStr_equalsC(fnN, "substring"))) ||
                (VexStr_equalsC(clsN, "UTF8") && VexStr_equalsC(fnN, "toString"))) {
                return true;
            }
        }
        return false;
    }
    if (!(*sl).isSlice &&
        (VexStr_equalsC((*sl).typeName, "paged") || VexStr_equalsC((*sl).typeName, "Paged"))) {
        if ((*e).kind == VEX_EXPR_MEMBER || (*e).kind == VEX_EXPR_INDEX) {
            return false;
        }
        if ((*e).kind == VEX_EXPR_IDENT) {
            bytes srcIdx = VexDoctor_findSlot(mc, (*e).as.lit, false);
            if (srcIdx != (bytes) -1 && srcIdx < (*mc).slotCount &&
                (VexStr_equalsC((*mc).slots[srcIdx].typeName, "paged") ||
                 VexStr_equalsC((*mc).slots[srcIdx].typeName, "Paged"))) {
                return false;
            }
        }
        return true;
    }
    if (!(*sl).isSlice &&
        (VexStr_equalsC((*sl).typeName, "virtual") || VexStr_equalsC((*sl).typeName, "Virtual") ||
         VexStr_equalsC((*sl).typeName, "mail") || VexStr_equalsC((*sl).typeName, "Mail") ||
         VexStr_equalsC((*sl).typeName, "secure") || VexStr_equalsC((*sl).typeName, "Secure") ||
         VexStr_equalsC((*sl).typeName, "transient") || VexStr_equalsC((*sl).typeName, "Transient"))) {
        if ((*e).kind != VEX_EXPR_IDENT && (*e).kind != VEX_EXPR_MEMBER &&
            (*e).kind != VEX_EXPR_INDEX && (*e).kind != VEX_EXPR_SLICE &&
            (*e).kind != VEX_EXPR_VIEW_LIT) {
            return true;
        }
    }
    return false;
}

static bool VexDoctor_matchCloseCall(readonly VexDocMethodCtx *mc, readonly VexExpr *e,
                                     bytes *outSlotIdx)
{
    while (e && (*e).kind == VEX_EXPR_CAST) {
        e = (*e).as.cast.operand;
    }
    if (!e || (*e).kind != VEX_EXPR_CALL || !(*e).as.call.callee ||
        (*(*e).as.call.callee).kind != VEX_EXPR_MEMBER ||
        !VexStr_equalsC((*(*e).as.call.callee).as.member.field, "close")) {
        return false;
    }
    readonly VexExpr *recv = (*(*e).as.call.callee).as.member.object;
    if (recv && (*recv).kind == VEX_EXPR_IDENT && (*e).as.call.argCount == 0u) {
        bytes idx = VexDoctor_findSlot(mc, (*recv).as.lit, false);
        if (idx != (bytes) -1 && (*mc).slots[idx].isCloseable) {
            if (outSlotIdx) {
                *outSlotIdx = idx;
            }
            return true;
        }
    }
    if ((*e).as.call.argCount == 1u && (*e).as.call.args[0] &&
        (*(*e).as.call.args[0]).kind == VEX_EXPR_IDENT) {
        bytes idx = VexDoctor_findSlot(mc, (*(*e).as.call.args[0]).as.lit, false);
        if (idx != (bytes) -1 && (*mc).slots[idx].isCloseable) {
            if (outSlotIdx) {
                *outSlotIdx = idx;
            }
            return true;
        }
    }
    return false;
}

static fn VexDoctor_applyCloseExpr(VexDocMethodCtx *mc, VexDocState *st,
                                   readonly VexExpr *e, bool emitDiag)
{
    if (!e) {
        return;
    }
    bytes closeIdx = (bytes) -1;
    if (VexDoctor_matchCloseCall(mc, e, &closeIdx)) {
        if ((*st).closeSt[closeIdx] == VEX_CLOSE_CLOSED ||
            (*st).closeSt[closeIdx] == VEX_CLOSE_MAYBE_CLOSED) {
            if (emitDiag) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*e).line, (*e).col,
                        "%s:%u:%u: error: [DOUBLE-CLOSE] closeable local '%.*s' was already closed (line %u)\n",
                        (*(*mc).file).filename, (*e).line, (*e).col,
                        (i32) (*mc).slots[closeIdx].name.len, (*mc).slots[closeIdx].name.data,
                        (*st).closeLine[closeIdx]);
                (*mc).hadError = true;
            }
        }
        (*st).closeSt[closeIdx] = VEX_CLOSE_CLOSED;
        (*st).closeLine[closeIdx] = (*e).line;
        for (bytes a = 0u; a < (*mc).slotCount; a++) {
            if (VexDoctor_aliasTestBit((*st).aliasBits, (*st).aliasWords, closeIdx, a) &&
                (*mc).slots[a].isCloseable) {
                (*st).closeSt[a] = VEX_CLOSE_CLOSED;
                (*st).closeLine[a] = (*e).line;
            }
        }
        return;
    }
}

static fn VexDoctor_recordProof(VexDocMethodCtx *mc, const void * node,
                                VexMirCheckKind kind, VexMirProofState state,
                                u32 line, u32 col)
{
    if ((*mc).mir && node) {
        vex_mir_record_proof((*mc).mir, (*mc).mirMethod, node, kind, state,
                             (*mc).curBlockId, line, col);
    }
}

static fn VexDoctor_checkDivProof(VexDocMethodCtx *mc, readonly VexDocState *st,
                                  const void * node, readonly VexExpr *lhs,
                                  readonly VexExpr *rhs, bool isCompound,
                                  u32 line, u32 col)
{
    if (VexDoctor_isFloatOrVecExpr(mc, lhs) || VexDoctor_isFloatOrVecExpr(mc, rhs)) {
        VexDoctor_recordProof(mc, node, VEX_CHECK_DIV, VEX_PROOF_SAFE, line, col);
        return;
    }
    VexInterval rv = VexDoctor_evalInterval(mc, st, rhs);
    if (rv.hasRange && rv.lo == 0LL && rv.hi == 0LL) {
        if (isCompound) {
            vex_err_div_zero_compound_divisor_provably_zero_along((*(*mc).file).filename, line, col);
        } else {
            vex_err_div_zero_divisor_provably_zero_along_path((*(*mc).file).filename, line, col);
        }
        (*mc).hadError = true;
        VexDoctor_recordProof(mc, node, VEX_CHECK_DIV, VEX_PROOF_ERROR, line, col);
        return;
    }
    if (VexDoctor_evalExprNonZero(mc, st, rhs)) {
        bool mayOverflowNegOne = rv.hasRange && rv.lo == -1LL && rv.hi == -1LL;
        VexDoctor_recordProof(mc, node, VEX_CHECK_DIV,
                              mayOverflowNegOne ? VEX_PROOF_ASSERT_TRAPPED : VEX_PROOF_SAFE,
                              line, col);
        return;
    }
    vex_err_proof_unproved_div_zero((*(*mc).file).filename, line, col);
    (*mc).hadError = true;
    VexDoctor_recordProof(mc, node, VEX_CHECK_DIV, VEX_PROOF_ERROR, line, col);
}

static fn VexDoctor_checkShiftProof(VexDocMethodCtx *mc, readonly VexDocState *st,
                                    const void * node, readonly VexExpr *lhs,
                                    readonly VexExpr *rhs, u32 line, u32 col)
{
    u32 width = VexDoctor_intExprBitWidth(mc, lhs);
    VexInterval rv = VexDoctor_evalInterval(mc, st, rhs);
    if (rv.hasRange && rv.hi < 0LL) {
        vex_err_shift_shift_amount_provably_negative((*(*mc).file).filename, line, col);
        (*mc).hadError = true;
        VexDoctor_recordProof(mc, node, VEX_CHECK_SHIFT, VEX_PROOF_ERROR, line, col);
        return;
    }
    if (rv.hasRange && rv.lo >= (i64) width) {
        vex_err_shift_shift_amount_exceeds_bit_width((*(*mc).file).filename, line, col, (i64)((long long) rv.lo));
        (*mc).hadError = true;
        VexDoctor_recordProof(mc, node, VEX_CHECK_SHIFT, VEX_PROOF_ERROR, line, col);
        return;
    }
    if (rv.hasRange && rv.lo >= 0LL && rv.hi < (i64) width) {
        VexDoctor_recordProof(mc, node, VEX_CHECK_SHIFT, VEX_PROOF_SAFE, line, col);
        return;
    }
    vex_err_proof_unproved_shift_count((*(*mc).file).filename, line, col, width);
    (*mc).hadError = true;
    VexDoctor_recordProof(mc, node, VEX_CHECK_SHIFT, VEX_PROOF_ERROR, line, col);
}

static fn VexDoctor_checkIntRefinement(VexDocMethodCtx *mc, readonly VexDocState *st,
                                       bool reqAbs, bool reqNz, VexStr targetName,
                                       readonly VexExpr *valExpr, u32 line, u32 col)
{
    if (reqAbs) {
        VexInterval iv = valExpr ? VexDoctor_evalInterval(mc, st, valExpr) : VexDoctor_intervalExact(0LL);
        if (!iv.hasRange || iv.lo < 0LL) {
            if (iv.hasRange && iv.hi < 0LL) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, line, col,
                        "%s:%u:%u: proof error [PROOF]: value is provably negative (%lld) for #absolute target '%.*s'\n",
                        (*(*mc).file).filename, line, col, (long long) iv.hi,
                        (i32) targetName.len, targetName.data ? targetName.data : "");
            } else {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, line, col,
                        "%s:%u:%u: proof error [PROOF]: cannot prove value is >= 0 for #absolute target '%.*s'; guard with >= 0 or annotate with #absolute\n",
                        (*(*mc).file).filename, line, col,
                        (i32) targetName.len, targetName.data ? targetName.data : "");
            }
            (*mc).hadError = true;
        }
    }
    if (reqNz) {
        bool isNz = valExpr ? VexDoctor_evalExprNonZero(mc, st, valExpr) : false;
        if (!isNz) {
            vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, line, col,
                    "%s:%u:%u: proof error [PROOF]: cannot prove value is non-zero for #nonzero target '%.*s'; guard with != 0 or annotate with #nonzero\n",
                    (*(*mc).file).filename, line, col,
                    (i32) targetName.len, targetName.data ? targetName.data : "");
            (*mc).hadError = true;
        }
    }
}

static bool VexDoctor_isProvenGeOne(readonly VexDocMethodCtx *mc, readonly VexDocState *st, bytes idx)
{
    if ((*st).ival[idx].hasRange && (*st).ival[idx].lo >= 1LL) {
        return true;
    }
    for (u32 i = 0u; i < (*st).relCount; i++) {
        VexRelFact rf = (*st).rels[i];
        if (rf.kind == VEX_REL_LT_SLOT && (bytes) rf.rhsSlot == idx && rf.offset >= 0LL) {
            bytes l = (bytes) rf.lhsSlot;
            if ((*mc).slots[l].isUnsigned || ((*st).ival[l].hasRange && (*st).ival[l].lo >= 0LL)) {
                return true;
            }
        }
    }
    return false;
}

static fn VexDoctor_recordLenMinusConstRel(readonly VexDocMethodCtx *mc, VexDocState *st,
                                           bytes idx, readonly VexExpr *expr)
{
    if (!expr || (*expr).kind != VEX_EXPR_BINARY || (*expr).as.binary.op != VEX_TOK_MINUS) {
        return;
    }
    bytes lenArr = VexDoctor_resolveLenTarget(mc, (*expr).as.binary.left);
    if (lenArr == (bytes) -1) {
        return;
    }
    VexInterval rv = VexDoctor_evalInterval(mc, st, (*expr).as.binary.right);
    if (!rv.hasRange || rv.lo != rv.hi || rv.lo < 1LL) {
        return;
    }
    if ((*st).sliceLen[lenArr].hasRange && (*st).sliceLen[lenArr].lo >= rv.lo) {
        VexDoctor_addRel(st, (u16) idx, (u16) lenArr, rv.lo - 1LL, VEX_REL_LT_LEN);
    }
}

static fn VexDoctor_recordSliceAllocRels(readonly VexDocMethodCtx *mc, VexDocState *st,
                                         bytes idx, readonly VexExpr *expr)
{
    if (!expr || (*expr).kind != VEX_EXPR_CALL || !(*expr).as.call.callee ||
        (*(*expr).as.call.callee).kind != VEX_EXPR_IDENT ||
        !VexStr_equalsC((*(*expr).as.call.callee).as.lit, "Array") ||
        (*expr).as.call.argCount < 1u || !(*expr).as.call.args[0]) {
        return;
    }
    readonly VexExpr *lenExpr = (*expr).as.call.args[0];
    bytes srcArr = VexDoctor_resolveLenTarget(mc, lenExpr);
    if (srcArr != (bytes) -1 && srcArr != idx) {
        VexDoctor_addScaleRel(st, (u16) idx, (u16) srcArr, 1LL);
        VexDoctor_addScaleRel(st, (u16) srcArr, (u16) idx, 1LL);
        return;
    }
    bytes lenSlot = 0u;
    i64 lenOff = 0LL;
    if (VexDoctor_extractLinear(mc, st, lenExpr, &lenSlot, &lenOff) && lenOff == 0LL) {
        VexDoctor_addRel(st, (u16) lenSlot, (u16) idx, 0LL, VEX_REL_EQ_LEN);
        u32 rc = (*st).relCount;
        for (u32 i = 0u; i < rc; i++) {
            VexRelFact rf = (*st).rels[i];
            if (rf.kind == VEX_REL_EQ_LEN && (bytes) rf.lhsSlot == lenSlot &&
                (bytes) rf.rhsSlot != idx && rf.offset == 0LL) {
                VexDoctor_addScaleRel(st, (u16) idx, rf.rhsSlot, 1LL);
                VexDoctor_addScaleRel(st, rf.rhsSlot, (u16) idx, 1LL);
            }
        }
    }
}

static fn VexDoctor_recordTernaryMinRels(readonly VexDocMethodCtx *mc, VexDocState *st,
                                         bytes idx, readonly VexExpr *expr)
{
    if (!expr || (*expr).kind != VEX_EXPR_TERNARY) {
        return;
    }
    readonly VexExpr *cond = (*expr).as.ternary.cond;
    if (!cond || (*cond).kind != VEX_EXPR_BINARY) {
        return;
    }
    VexTokenKind cop = (*cond).as.binary.op;
    bytes cL = VexDoctor_resolveLenTarget(mc, (*cond).as.binary.left);
    bytes cR = VexDoctor_resolveLenTarget(mc, (*cond).as.binary.right);
    bytes tL = VexDoctor_resolveLenTarget(mc, (*expr).as.ternary.thenExpr);
    bytes eL = VexDoctor_resolveLenTarget(mc, (*expr).as.ternary.elseExpr);
    if (cL == (bytes) -1 || cR == (bytes) -1 || tL == (bytes) -1 || eL == (bytes) -1) {
        return;
    }
    bool isMin = ((cop == VEX_TOK_LT || cop == VEX_TOK_LTE) && tL == cL && eL == cR) ||
                 ((cop == VEX_TOK_GT || cop == VEX_TOK_GTE) && tL == cR && eL == cL);
    if (isMin) {
        VexDoctor_addRel(st, (u16) idx, (u16) cL, 0LL, VEX_REL_LE_LEN);
        VexDoctor_addRel(st, (u16) idx, (u16) cR, 0LL, VEX_REL_LE_LEN);
    }
}

static bool VexDoctor_extractDivLen(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                    readonly VexExpr *e, bytes *outArr, i64 *outScale)
{
    if (!e || !outArr || !outScale) {
        return false;
    }
    while ((*e).kind == VEX_EXPR_CAST && !(*e).as.cast.isDiscard && !(*e).as.cast.isSlice) {
        e = (*e).as.cast.operand;
        if (!e) {
            return false;
        }
    }
    if ((*e).kind == VEX_EXPR_BINARY && (*e).as.binary.op == VEX_TOK_SLASH) {
        bytes lArr = VexDoctor_resolveLenTarget(mc, (*e).as.binary.left);
        if (lArr != (bytes) -1) {
            VexInterval rv = VexDoctor_evalInterval(mc, st, (*e).as.binary.right);
            if (rv.hasRange && rv.lo == rv.hi && rv.lo >= 1LL) {
                *outArr = lArr;
                *outScale = rv.lo;
                return true;
            }
        }
    }
    return false;
}

static bool VexDoctor_isProvenOffsetLtLen(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                          readonly VexExpr *idxExpr, bytes objIdx, i64 extraOff)
{
    if (!idxExpr || extraOff < 0LL) {
        return false;
    }
    VexInterval iv = VexDoctor_evalInterval(mc, st, idxExpr);
    if (!iv.hasRange || iv.lo < 0LL) {
        return false;
    }
    if ((*st).sliceLen[objIdx].hasRange && (*st).sliceLen[objIdx].lo > 0LL &&
        iv.hi <= LLONG_MAX - extraOff && (iv.hi + extraOff) < (*st).sliceLen[objIdx].lo) {
        return true;
    }
    bytes idxSlot = 0u;
    i64 idxOff = 0LL;
    if (VexDoctor_extractLinear(mc, st, idxExpr, &idxSlot, &idxOff) &&
        idxOff <= LLONG_MAX - extraOff &&
        VexDoctor_hasRelLtLen(st, idxSlot, objIdx, idxOff + extraOff)) {
        return true;
    }
    bytes sA = 0u;
    bytes sB = 0u;
    i64 sOff = 0LL;
    if (VexDoctor_extractSumLinear(mc, st, idxExpr, &sA, &sB, &sOff) &&
        sOff <= LLONG_MAX - extraOff &&
        VexDoctor_hasSumRelLtLen(st, sA, sB, objIdx, sOff + extraOff)) {
        return true;
    }
    bytes scBase = 0u;
    i64 scScale = 0LL;
    i64 scOff = 0LL;
    if (VexDoctor_extractScaledLinear(mc, st, idxExpr, &scBase, &scScale, &scOff)) {
        if (scScale == 1LL && scOff <= LLONG_MAX - extraOff &&
            VexDoctor_hasRelLtLen(st, scBase, objIdx, scOff + extraOff)) {
            return true;
        }
        if (scScale >= 1LL && scOff >= 0LL && scOff <= LLONG_MAX - extraOff &&
            (scOff + extraOff) < scScale) {
            bool baseNonNeg = (*mc).slots[scBase].isUnsigned ||
                              ((*st).ival[scBase].hasRange && (*st).ival[scBase].lo >= 0LL);
            if (baseNonNeg) {
                for (u32 si = 0u; si < (*st).scaleRelCount; si++) {
                    VexScaleRelFact sf = (*st).scaleRels[si];
                    if ((bytes) sf.dstArrSlot == objIdx && sf.scale >= scScale &&
                        VexDoctor_hasRelLtLen(st, scBase, (bytes) sf.srcArrSlot, 0LL)) {
                        return true;
                    }
                }
                for (u32 di = 0u; di < (*st).divLenRelCount; di++) {
                    VexDivLenFact df = (*st).divLenRels[di];
                    if ((bytes) df.arrSlot == objIdx && df.scale >= scScale) {
                        if (df.strictLt && ((bytes) df.slot == scBase ||
                            VexDoctor_hasRelLeSlot(st, scBase, (bytes) df.slot, 0LL))) {
                            return true;
                        }
                        if (!df.strictLt && VexDoctor_hasRelLtSlot(st, scBase, (bytes) df.slot, 0LL)) {
                            return true;
                        }
                    }
                }
            }
        }
    }
    if (extraOff == 0LL && (*idxExpr).kind == VEX_EXPR_BINARY &&
        (*idxExpr).as.binary.op == VEX_TOK_PERCENT) {
        bytes lenTgt = VexDoctor_resolveLenTarget(mc, (*idxExpr).as.binary.right);
        if (lenTgt == objIdx) {
            VexInterval lv = VexDoctor_evalInterval(mc, st, (*idxExpr).as.binary.left);
            if (lv.hasRange && lv.lo >= 0LL) {
                return true;
            }
        }
    }
    return false;
}

static fn VexDoctor_checkCallParamRefinements(VexDocMethodCtx *mc, readonly VexDocState *st,
                                              readonly VexExpr *callExpr, bool emitDiag)
{
    if (!callExpr || (*callExpr).kind != VEX_EXPR_CALL || !(*callExpr).as.call.callee) {
        return;
    }
    readonly VexExpr *cal = (*callExpr).as.call.callee;
    readonly VexFile *cls = nullptr;
    VexStr mname;
    memset(&mname, 0, sizeof(VexStr));
    if ((*cal).kind == VEX_EXPR_IDENT) {
        cls = (*mc).file;
        mname = (*cal).as.lit;
    } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
        mname = (*cal).as.member.field;
        readonly VexExpr *obj = (*cal).as.member.object;
        if ((*obj).kind == VEX_EXPR_SELF) {
            cls = (*mc).file;
        } else if ((*obj).kind == VEX_EXPR_IDENT) {
            cls = vex_overseer_find_class((*mc).ov, (*obj).as.lit);
            if (!cls) {
                bytes oidx = VexDoctor_findSlot(mc, (*obj).as.lit, false);
                if (oidx != (bytes) -1 && (*mc).slots[oidx].typeName.len > 0u) {
                    cls = vex_overseer_find_class((*mc).ov, (*mc).slots[oidx].typeName);
                }
            }
        }
    }
    if (!cls || mname.len == 0u) {
        return;
    }
    readonly VexMethod *targetMeth = nullptr;
    readonly VexFile *cur = cls;
    for (u32 hop = 0u; cur && hop < 16u && !targetMeth; hop++) {
        for (bytes mi = 0u; mi < (*cur).methodCount; mi++) {
            readonly VexMethod *m = &(*cur).methods[mi];
            if ((*m).isConstruct || (*m).isDeconstruct || !VexStr_equals((*m).name, mname)) {
                continue;
            }
            bytes nonSelf = 0u;
            for (bytes pi = 0u; pi < (*m).paramCount; pi++) {
                if (!(*m).params[pi].isSelf) {
                    nonSelf = nonSelf + 1u;
                }
            }
            if (nonSelf == (*callExpr).as.call.argCount) {
                targetMeth = m;
                break;
            }
        }
        if ((*cur).parentName.len == 0u) {
            break;
        }
        cur = vex_overseer_find_class((*mc).ov, (*cur).parentName);
    }
    if (!targetMeth) {
        return;
    }
    if (emitDiag) {
        bytes ai = 0u;
        for (bytes pi = 0u; pi < (*targetMeth).paramCount && ai < (*callExpr).as.call.argCount; pi++) {
            if ((*targetMeth).params[pi].isSelf) {
                continue;
            }
            if ((*targetMeth).params[pi].isAbsolute || (*targetMeth).params[pi].isNonZero) {
                readonly VexExpr *arg = (*callExpr).as.call.args[ai];
                VexDoctor_checkIntRefinement(mc, st,
                                             (*targetMeth).params[pi].isAbsolute,
                                             (*targetMeth).params[pi].isNonZero,
                                             (*targetMeth).params[pi].name,
                                             arg,
                                             arg ? (*arg).line : (*callExpr).line,
                                             arg ? (*arg).col : (*callExpr).col);
            }
            ai = ai + 1u;
        }
    }
    readonly VexMethodBoundSummary *calSum = VexDoctor_findBoundSummary((*mc).boundTable, targetMeth);
    if (!calSum) {
        return;
    }
    if ((*calSum).overflowed && emitDiag) {
        vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*callExpr).line, (*callExpr).col,
                "%s:%u:%u: proof error [PROOF]: #bounded precondition table overflowed for '%.*s'\n",
                (*(*mc).file).filename, (*callExpr).line, (*callExpr).col,
                (i32) (*targetMeth).name.len, (*targetMeth).name.data);
        (*mc).hadError = true;
        return;
    }
    for (u32 ri = 0u; ri < (*calSum).reqCount; ri++) {
        VexBoundReq req = (*calSum).reqs[ri];
        if ((bytes) req.arrParamIdx >= (*callExpr).as.call.argCount) {
            continue;
        }
        readonly VexExpr *arrArg = (*callExpr).as.call.args[req.arrParamIdx];
        bool proved = false;
        if (req.isConstIdx) {
            if (arrArg && (*arrArg).kind == VEX_EXPR_STRING) {
                bytes slen = VexDoctor_strLitByteLen((*arrArg).as.lit);
                if ((u64) slen >= (u64) req.maxOffset) {
                    proved = true;
                }
            } else {
                bytes arrSlot = VexDoctor_resolveSliceSlot(mc, arrArg);
                if (arrSlot != (bytes) -1 && (*st).sliceLen[arrSlot].hasRange &&
                    (*st).sliceLen[arrSlot].lo >= req.maxOffset) {
                    proved = true;
                } else if (arrSlot != (bytes) -1 && (*mc).curSummary &&
                           (*mc).slots[arrSlot].isParam && (*mc).slots[arrSlot].isBounded &&
                           (*st).paramModified[arrSlot] == 0u) {
                    u16 callerArrP = (*mc).slots[arrSlot].nonSelfParamIdx;
                    if ((bytes) callerArrP < (*mc).nonSelfParamCount && (*mc).paramUsedBounded) {
                        (*mc).paramUsedBounded[callerArrP] = 1u;
                    }
                    if ((*mc).inferringBounds) {
                        if (VexDoctor_addBoundReq((*mc).curSummary, callerArrP,
                                                  VEX_DOC_BOUND_CONST_IDX, req.maxOffset, true)) {
                            (*mc).summaryChanged = true;
                        }
                    }
                    proved = true;
                }
            }
            if (!proved && emitDiag) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*callExpr).line, (*callExpr).col,
                        "%s:%u:%u: proof error [PROOF]: call to #bounded method '%.*s' requires slice length >= %lld; hoist a length guard before calling or mark caller parameter #bounded\n",
                        (*(*mc).file).filename, (*callExpr).line, (*callExpr).col,
                        (i32) (*targetMeth).name.len, (*targetMeth).name.data,
                        (long long) req.maxOffset);
                (*mc).hadError = true;
            }
        } else {
            if ((bytes) req.idxParamIdx >= (*callExpr).as.call.argCount) {
                continue;
            }
            readonly VexExpr *idxArg = (*callExpr).as.call.args[req.idxParamIdx];
            i64 extraOff = req.maxOffset > 0LL ? (req.maxOffset - 1LL) : 0LL;
            if (arrArg && (*arrArg).kind == VEX_EXPR_STRING) {
                bytes slen = VexDoctor_strLitByteLen((*arrArg).as.lit);
                VexInterval iv = VexDoctor_evalInterval(mc, st, idxArg);
                if (iv.hasRange && iv.lo >= 0LL && iv.hi <= LLONG_MAX - extraOff &&
                    (u64) (iv.hi + extraOff) < (u64) slen) {
                    proved = true;
                }
            } else {
                bytes arrSlot = VexDoctor_resolveSliceSlot(mc, arrArg);
                if (arrSlot != (bytes) -1 &&
                    VexDoctor_isProvenOffsetLtLen(mc, st, idxArg, arrSlot, extraOff)) {
                    proved = true;
                } else if (arrSlot != (bytes) -1 && (*mc).curSummary &&
                           (*mc).slots[arrSlot].isParam && (*mc).slots[arrSlot].isBounded &&
                           (*st).paramModified[arrSlot] == 0u) {
                    VexInterval iv = VexDoctor_evalInterval(mc, st, idxArg);
                    u16 callerArrP = (*mc).slots[arrSlot].nonSelfParamIdx;
                    if (iv.hasRange && iv.lo == iv.hi && iv.lo >= 0LL &&
                        iv.lo <= LLONG_MAX - req.maxOffset) {
                        if ((bytes) callerArrP < (*mc).nonSelfParamCount && (*mc).paramUsedBounded) {
                            (*mc).paramUsedBounded[callerArrP] = 1u;
                        }
                        if ((*mc).inferringBounds) {
                            if (VexDoctor_addBoundReq((*mc).curSummary, callerArrP,
                                                      VEX_DOC_BOUND_CONST_IDX, iv.lo + req.maxOffset, true)) {
                                (*mc).summaryChanged = true;
                            }
                        }
                        proved = true;
                    } else {
                        bytes idxBase = 0u;
                        i64 idxScale = 0LL;
                        i64 idxOff = 0LL;
                        if (VexDoctor_extractScaledLinear(mc, st, idxArg, &idxBase, &idxScale, &idxOff) &&
                            idxScale == 1LL && idxOff >= 0LL && idxOff <= LLONG_MAX - req.maxOffset &&
                            (*mc).slots[idxBase].isParam && (*mc).slots[idxBase].isInt &&
                            (*st).paramModified[idxBase] == 0u) {
                            bool idxNonNeg = (*mc).slots[idxBase].isUnsigned ||
                                             (*mc).slots[idxBase].isAbsolute ||
                                             (iv.hasRange && iv.lo >= 0LL);
                            if (idxNonNeg) {
                                if ((bytes) callerArrP < (*mc).nonSelfParamCount && (*mc).paramUsedBounded) {
                                    (*mc).paramUsedBounded[callerArrP] = 1u;
                                }
                                if ((*mc).inferringBounds) {
                                    if (VexDoctor_addBoundReq((*mc).curSummary, callerArrP,
                                                              (*mc).slots[idxBase].nonSelfParamIdx,
                                                              idxOff + req.maxOffset, false)) {
                                        (*mc).summaryChanged = true;
                                    }
                                }
                                proved = true;
                            }
                        }
                    }
                }
            }
            if (!proved && emitDiag) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*callExpr).line, (*callExpr).col,
                        "%s:%u:%u: proof error [PROOF]: call to #bounded method '%.*s' requires index + %lld <= slice.len (and index >= 0); hoist a bounds guard before calling or mark caller parameter #bounded\n",
                        (*(*mc).file).filename, (*callExpr).line, (*callExpr).col,
                        (i32) (*targetMeth).name.len, (*targetMeth).name.data,
                        (long long) req.maxOffset);
                (*mc).hadError = true;
            }
        }
    }
}

static bool VexDoctor_isProvenLtLen(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                    readonly VexExpr *idxExpr, bytes objIdx, VexInterval iv)
{
    if (iv.hasRange && (*st).sliceLen[objIdx].hasRange &&
        (*st).sliceLen[objIdx].lo > 0LL && iv.hi < (*st).sliceLen[objIdx].lo) {
        return true;
    }
    bytes idxSlot = 0u;
    i64 idxOff = 0LL;
    if (VexDoctor_extractLinear(mc, st, idxExpr, &idxSlot, &idxOff) &&
        VexDoctor_hasRelLtLen(st, idxSlot, objIdx, idxOff)) {
        return true;
    }
    bytes sA = 0u;
    bytes sB = 0u;
    i64 sOff = 0LL;
    if (VexDoctor_extractSumLinear(mc, st, idxExpr, &sA, &sB, &sOff) &&
        VexDoctor_hasSumRelLtLen(st, sA, sB, objIdx, sOff)) {
        return true;
    }
    bytes scBase = 0u;
    i64 scScale = 0LL;
    i64 scOff = 0LL;
    if (VexDoctor_extractScaledLinear(mc, st, idxExpr, &scBase, &scScale, &scOff)) {
        if (scScale == 1LL && VexDoctor_hasRelLtLen(st, scBase, objIdx, scOff)) {
            return true;
        }
        if (scScale >= 1LL && scOff >= 0LL && scOff < scScale) {
            bool baseNonNeg = (*mc).slots[scBase].isUnsigned ||
                              ((*st).ival[scBase].hasRange && (*st).ival[scBase].lo >= 0LL);
            if (baseNonNeg) {
                for (u32 si = 0u; si < (*st).scaleRelCount; si++) {
                    VexScaleRelFact sf = (*st).scaleRels[si];
                    if ((bytes) sf.dstArrSlot == objIdx && sf.scale >= scScale &&
                        VexDoctor_hasRelLtLen(st, scBase, (bytes) sf.srcArrSlot, 0LL)) {
                        return true;
                    }
                }
                for (u32 di = 0u; di < (*st).divLenRelCount; di++) {
                    VexDivLenFact df = (*st).divLenRels[di];
                    if ((bytes) df.arrSlot == objIdx && df.scale >= scScale) {
                        if (df.strictLt && ((bytes) df.slot == scBase ||
                            VexDoctor_hasRelLeSlot(st, scBase, (bytes) df.slot, 0LL))) {
                            return true;
                        }
                        if (!df.strictLt && VexDoctor_hasRelLtSlot(st, scBase, (bytes) df.slot, 0LL)) {
                            return true;
                        }
                    }
                }
            }
        }
    }
    if (idxExpr && (*idxExpr).kind == VEX_EXPR_BINARY && (*idxExpr).as.binary.op == VEX_TOK_PERCENT) {
        bytes lenTgt = VexDoctor_resolveLenTarget(mc, (*idxExpr).as.binary.right);
        if (lenTgt == objIdx) {
            VexInterval lv = VexDoctor_evalInterval(mc, st, (*idxExpr).as.binary.left);
            if (lv.hasRange && lv.lo >= 0LL) {
                return true;
            }
        }
    }
    return false;
}

static bool VexDoctor_isProvenLeLen(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                    readonly VexExpr *boundExpr, bytes objIdx, VexInterval bv)
{
    if (!boundExpr) {
        return true;
    }
    if (VexDoctor_resolveLenTarget(mc, boundExpr) == objIdx) {
        return true;
    }
    if (bv.hasRange && (*st).sliceLen[objIdx].hasRange && bv.hi <= (*st).sliceLen[objIdx].lo) {
        return true;
    }
    bytes bSlot = 0u;
    i64 bOff = 0LL;
    if (VexDoctor_extractLinear(mc, st, boundExpr, &bSlot, &bOff) &&
        VexDoctor_hasRelLeLen(st, bSlot, objIdx, bOff)) {
        return true;
    }
    return false;
}

static bool VexDoctor_isLastMinusNonNeg(readonly VexDocMethodCtx *mc,
                                        readonly VexDocState *st,
                                        readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_IDENT && VexStr_equalsC((*e).as.lit, "last")) {
        return true;
    }
    if ((*e).kind == VEX_EXPR_BINARY && (*e).as.binary.op == VEX_TOK_MINUS &&
        (*e).as.binary.left && (*(*e).as.binary.left).kind == VEX_EXPR_IDENT &&
        VexStr_equalsC((*(*e).as.binary.left).as.lit, "last")) {
        VexInterval rv = VexDoctor_evalInterval(mc, st, (*e).as.binary.right);
        if (rv.hasRange && rv.lo >= 0LL) {
            return true;
        }
    }
    return false;
}

static VexInterval VexDoctor_evalIndexIntervalWithLast(readonly VexDocMethodCtx *mc,
                                                     readonly VexDocState *st,
                                                     readonly VexExpr *e,
                                                     VexInterval lenIv)
{
    if (!e) {
        return VexDoctor_intervalUnknown();
    }
    if ((*e).kind == VEX_EXPR_IDENT && VexStr_equalsC((*e).as.lit, "last")) {
        if (!lenIv.hasRange) {
            return VexDoctor_intervalUnknown();
        }
        VexInterval r;
        r.lo = (lenIv.lo > LLONG_MIN) ? (lenIv.lo - 1LL) : LLONG_MIN;
        r.hi = (lenIv.hi > LLONG_MIN) ? (lenIv.hi - 1LL) : LLONG_MIN;
        r.hasRange = true;
        return r;
    }
    if ((*e).kind == VEX_EXPR_BINARY &&
        ((*e).as.binary.op == VEX_TOK_PLUS || (*e).as.binary.op == VEX_TOK_MINUS)) {
        VexInterval lv = VexDoctor_evalIndexIntervalWithLast(mc, st, (*e).as.binary.left, lenIv);
        VexInterval rv = VexDoctor_evalIndexIntervalWithLast(mc, st, (*e).as.binary.right, lenIv);
        if (lv.hasRange && rv.hasRange) {
            VexInterval r;
            r.hasRange = true;
            if ((*e).as.binary.op == VEX_TOK_PLUS) {
                r.lo = (lv.lo > 0LL && rv.lo > LLONG_MAX - lv.lo) ? LLONG_MAX :
                       (lv.lo < 0LL && rv.lo < LLONG_MIN - lv.lo) ? LLONG_MIN : (lv.lo + rv.lo);
                r.hi = (lv.hi > 0LL && rv.hi > LLONG_MAX - lv.hi) ? LLONG_MAX :
                       (lv.hi < 0LL && rv.hi < LLONG_MIN - lv.hi) ? LLONG_MIN : (lv.hi + rv.hi);
            } else {
                r.lo = (rv.hi < 0LL && lv.lo > LLONG_MAX + rv.hi) ? LLONG_MAX :
                       (rv.hi > 0LL && lv.lo < LLONG_MIN + rv.hi) ? LLONG_MIN : (lv.lo - rv.hi);
                r.hi = (rv.lo < 0LL && lv.hi > LLONG_MAX + rv.lo) ? LLONG_MAX :
                       (rv.lo > 0LL && lv.hi < LLONG_MIN + rv.lo) ? LLONG_MIN : (lv.hi - rv.lo);
            }
            return r;
        }
        return VexDoctor_intervalUnknown();
    }
    return VexDoctor_evalInterval(mc, st, e);
}

static fn VexDoctor_checkIndexProof(VexDocMethodCtx *mc, readonly VexDocState *st,
                                    readonly VexExpr *e, bool emitDiag)
{
    readonly VexExpr *obj = (*e).as.index.object;
    readonly VexExpr *idxExpr = (*e).as.index.index;
    if (!obj || !idxExpr) {
        return;
    }
    if ((*idxExpr).kind == VEX_EXPR_IDENT) {
        bytes rSlot = VexDoctor_findSlot(mc, (*idxExpr).as.lit, false);
        if (rSlot != (bytes) -1 && !(*mc).slots[rSlot].isSlice &&
            VexStr_equalsC((*mc).slots[rSlot].typeName, "range")) {
            VexInterval sIv = (*st).rangeStart[rSlot];
            VexInterval eIv = (*st).rangeEnd[rSlot];
            bool rangeOrdered = sIv.hasRange && eIv.hasRange && sIv.lo >= 0LL && sIv.hi <= eIv.lo;
            if ((*obj).kind == VEX_EXPR_STRING) {
                bytes slen = VexDoctor_strLitByteLen((*obj).as.lit);
                if (emitDiag && rangeOrdered && (u64) eIv.hi <= (u64) slen) {
                    VexDoctor_recordProof(mc, e, VEX_CHECK_SLICE, VEX_PROOF_SAFE, (*e).line, (*e).col);
                }
                return;
            }
            bytes objIdx = VexDoctor_resolveSliceSlot(mc, obj);
            if (objIdx != (bytes) -1) {
                if (emitDiag && rangeOrdered && (*st).sliceLen[objIdx].hasRange &&
                    eIv.hi <= (*st).sliceLen[objIdx].lo) {
                    VexDoctor_recordProof(mc, e, VEX_CHECK_SLICE, VEX_PROOF_SAFE, (*e).line, (*e).col);
                }
                return;
            }
            if ((*obj).kind == VEX_EXPR_IDENT) {
                bytes bSlot = VexDoctor_findSlot(mc, (*obj).as.lit, false);
                if (bSlot != (bytes) -1 && !(*mc).slots[bSlot].isSlice) {
                    u32 bw = vex_prim_int_bit_width((*mc).slots[bSlot].typeName);
                    if (emitDiag && bw > 0u && rangeOrdered && eIv.hi <= (i64) bw) {
                        VexDoctor_recordProof(mc, e, VEX_CHECK_BOUNDS, VEX_PROOF_SAFE, (*e).line, (*e).col);
                    }
                }
            }
            return;
        }
    }
    if ((*obj).kind == VEX_EXPR_STRING) {
        bytes slen = VexDoctor_strLitByteLen((*obj).as.lit);
        VexInterval slenIv = VexDoctor_intervalExact((i64) slen);
        VexInterval iv = VexDoctor_evalIndexIntervalWithLast(mc, st, idxExpr, slenIv);
        if (iv.hasRange && iv.lo >= 0LL && (u64) iv.hi < (u64) slen) {
            if (emitDiag) {
                VexDoctor_recordProof(mc, e, VEX_CHECK_BOUNDS, VEX_PROOF_SAFE, (*e).line, (*e).col);
            }
        } else if (emitDiag) {
            vex_err_proof_unproved_index_bounds((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
            (*mc).hadError = true;
            VexDoctor_recordProof(mc, e, VEX_CHECK_BOUNDS, VEX_PROOF_ERROR, (*e).line, (*e).col);
        }
        return;
    }
    bytes objIdx = VexDoctor_resolveSliceSlot(mc, obj);
    if (objIdx == (bytes) -1) {
        return;
    }
    VexInterval iv = VexDoctor_evalIndexIntervalWithLast(mc, st, idxExpr, (*st).sliceLen[objIdx]);
    if (iv.hasRange && iv.hi < 0LL) {
        if (emitDiag) {
            vex_err_index_index_provably_negative((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) iv.hi));
            (*mc).hadError = true;
            VexDoctor_recordProof(mc, e, VEX_CHECK_BOUNDS, VEX_PROOF_ERROR, (*e).line, (*e).col);
        }
        return;
    }
    if (iv.hasRange && (*st).sliceLen[objIdx].hasRange &&
        (*st).sliceLen[objIdx].hi >= 0LL &&
        iv.lo >= (*st).sliceLen[objIdx].hi) {
        if (emitDiag) {
            vex_err_index_index_out_bounds_length((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) iv.lo), (i64)((long long) iv.hi), VexStr_fromParts((*mc).slots[objIdx].name.data, (bytes)((i32) (*mc).slots[objIdx].name.len)), (i64)((long long) (*st).sliceLen[objIdx].hi));
            (*mc).hadError = true;
            VexDoctor_recordProof(mc, e, VEX_CHECK_BOUNDS, VEX_PROOF_ERROR, (*e).line, (*e).col);
        }
        return;
    }
    bool isLastSub = VexDoctor_isLastMinusNonNeg(mc, st, idxExpr);
    bool nonNeg = iv.hasRange && iv.lo >= 0LL;
    bool inUpper = isLastSub || VexDoctor_isProvenLtLen(mc, st, idxExpr, objIdx, iv);
    if (nonNeg && inUpper) {
        if (emitDiag) {
            VexDoctor_recordProof(mc, e, VEX_CHECK_BOUNDS, VEX_PROOF_SAFE, (*e).line, (*e).col);
        }
        return;
    }

    if ((*mc).curSummary && (*mc).slots[objIdx].isParam && (*mc).slots[objIdx].isBounded &&
        (*st).paramModified[objIdx] == 0u) {
        u16 arrP = (*mc).slots[objIdx].nonSelfParamIdx;
        if (iv.hasRange && iv.lo == iv.hi && iv.lo >= 0LL && iv.lo < LLONG_MAX) {
            if ((bytes) arrP < (*mc).nonSelfParamCount && (*mc).paramUsedBounded) {
                (*mc).paramUsedBounded[arrP] = 1u;
            }
            if ((*mc).inferringBounds) {
                if (VexDoctor_addBoundReq((*mc).curSummary, arrP,
                                          VEX_DOC_BOUND_CONST_IDX, iv.lo + 1LL, true)) {
                    (*mc).summaryChanged = true;
                }
            }
            if (emitDiag) {
                VexDoctor_recordProof(mc, e, VEX_CHECK_BOUNDS, VEX_PROOF_SAFE, (*e).line, (*e).col);
            }
            return;
        }
        bytes idxBase = 0u;
        i64 idxScale = 0LL;
        i64 idxOff = 0LL;
        if (VexDoctor_extractScaledLinear(mc, st, idxExpr, &idxBase, &idxScale, &idxOff) &&
            idxScale == 1LL && idxOff >= 0LL && idxOff < LLONG_MAX &&
            (*mc).slots[idxBase].isParam && (*mc).slots[idxBase].isInt &&
            (*st).paramModified[idxBase] == 0u) {
            bool baseNonNeg = (*mc).slots[idxBase].isUnsigned ||
                              (*mc).slots[idxBase].isAbsolute || nonNeg;
            if (baseNonNeg) {
                if ((bytes) arrP < (*mc).nonSelfParamCount && (*mc).paramUsedBounded) {
                    (*mc).paramUsedBounded[arrP] = 1u;
                }
                if ((*mc).inferringBounds) {
                    if (VexDoctor_addBoundReq((*mc).curSummary, arrP,
                                              (*mc).slots[idxBase].nonSelfParamIdx,
                                              idxOff + 1LL, false)) {
                        (*mc).summaryChanged = true;
                    }
                }
                if (emitDiag) {
                    VexDoctor_recordProof(mc, e, VEX_CHECK_BOUNDS, VEX_PROOF_SAFE, (*e).line, (*e).col);
                }
                return;
            }
        }
        if (emitDiag) {
            vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col),
                    "%s:%u:%u: proof error [PROOF]: index on #bounded parameter '%.*s' cannot be lifted to a caller precondition (index must be a non-negative constant or unmodified non-negative parameter + constant)\n",
                    (*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col),
                    (i32) (*mc).slots[objIdx].name.len, (*mc).slots[objIdx].name.data);
            (*mc).hadError = true;
            VexDoctor_recordProof(mc, e, VEX_CHECK_BOUNDS, VEX_PROOF_ERROR, (*e).line, (*e).col);
        }
        return;
    }
    if (!emitDiag) {
        return;
    }
    if (nonNeg && iv.hasRange && iv.hi >= 0LL && iv.hi < 1000000000LL &&
        (*mc).slots[objIdx].name.len > 0u) {
        if ((*st).sliceLen[objIdx].hasRange &&
            (*st).sliceLen[objIdx].hi >= 0LL &&
            (*st).sliceLen[objIdx].hi < 1000000000LL &&
            iv.hi >= (*st).sliceLen[objIdx].hi) {
            vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col),
                    "%s:%u:%u: error: [INDEX] index reaches %lld on '%.*s' of length %lld (out of bounds by %lld)\n",
                    (*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col),
                    (long long) iv.hi,
                    (i32) (*mc).slots[objIdx].name.len, (*mc).slots[objIdx].name.data,
                    (long long) (*st).sliceLen[objIdx].hi,
                    (long long) (iv.hi - (*st).sliceLen[objIdx].hi + 1LL));
        } else {
            vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col),
                    "%s:%u:%u: proof error [PROOF]: cannot prove index is within bounds (index reaches %lld on '%.*s'); hoist a guard like 'if (%.*s.len < %lld) return;' before the loop\n",
                    (*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col),
                    (long long) iv.hi,
                    (i32) (*mc).slots[objIdx].name.len, (*mc).slots[objIdx].name.data,
                    (i32) (*mc).slots[objIdx].name.len, (*mc).slots[objIdx].name.data,
                    (long long) (iv.hi + 1LL));
        }
    } else {
        vex_err_proof_unproved_index_bounds((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
    }
    (*mc).hadError = true;
    VexDoctor_recordProof(mc, e, VEX_CHECK_BOUNDS, VEX_PROOF_ERROR, (*e).line, (*e).col);
}

static fn VexDoctor_checkSliceProof(VexDocMethodCtx *mc, readonly VexDocState *st,
                                    readonly VexExpr *e)
{
    readonly VexExpr *obj = (*e).as.slice.object;
    readonly VexExpr *startExpr = (*e).as.slice.start;
    readonly VexExpr *endExpr = (*e).as.slice.end;
    bytes objIdx = VexDoctor_resolveSliceSlot(mc, obj);
    VexInterval sv = startExpr ? VexDoctor_evalInterval(mc, st, startExpr) : VexDoctor_intervalExact(0LL);
    VexInterval ev = endExpr ? VexDoctor_evalInterval(mc, st, endExpr) : VexDoctor_intervalUnknown();
    if (startExpr && sv.hasRange && sv.hi < 0LL) {
        vex_err_index_slice_start_provably_negative((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
        (*mc).hadError = true;
        VexDoctor_recordProof(mc, e, VEX_CHECK_SLICE, VEX_PROOF_ERROR, (*e).line, (*e).col);
        return;
    }
    if (endExpr && ev.hasRange && ev.hi < 0LL) {
        vex_err_index_slice_end_provably_negative((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
        (*mc).hadError = true;
        VexDoctor_recordProof(mc, e, VEX_CHECK_SLICE, VEX_PROOF_ERROR, (*e).line, (*e).col);
        return;
    }
    if (startExpr && endExpr && sv.hasRange && ev.hasRange && sv.lo > ev.hi) {
        vex_err_index_slice_start_exceeds_end((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) sv.lo), (i64)((long long) ev.hi));
        (*mc).hadError = true;
        VexDoctor_recordProof(mc, e, VEX_CHECK_SLICE, VEX_PROOF_ERROR, (*e).line, (*e).col);
        return;
    }
    if (objIdx != (bytes) -1 && endExpr && ev.hasRange && (*st).sliceLen[objIdx].hasRange &&
        (*st).sliceLen[objIdx].hi >= 0LL && ev.lo > (*st).sliceLen[objIdx].hi) {
        vex_err_index_slice_end_exceeds_length((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) ev.lo), VexStr_fromParts((*mc).slots[objIdx].name.data, (bytes)((i32) (*mc).slots[objIdx].name.len)), (i64)((long long) (*st).sliceLen[objIdx].hi));
        (*mc).hadError = true;
        VexDoctor_recordProof(mc, e, VEX_CHECK_SLICE, VEX_PROOF_ERROR, (*e).line, (*e).col);
        return;
    }
    if (objIdx == (bytes) -1) {
        return;
    }
    bool startNonNeg = !startExpr || (sv.hasRange && sv.lo >= 0LL);
    bool endLeLen = VexDoctor_isProvenLeLen(mc, st, endExpr, objIdx, ev);
    bool startLeEnd = false;
    if (!startExpr && !endExpr) {
        startLeEnd = true;
    } else if (!startExpr) {
        startLeEnd = ev.hasRange && ev.lo >= 0LL;
    } else if (!endExpr) {
        startLeEnd = VexDoctor_isProvenLeLen(mc, st, startExpr, objIdx, sv);
    } else {
        if (sv.hasRange && ev.hasRange && sv.hi <= ev.lo) {
            startLeEnd = true;
        } else if (VexDoctor_resolveLenTarget(mc, endExpr) == objIdx) {
            startLeEnd = VexDoctor_isProvenLeLen(mc, st, startExpr, objIdx, sv);
        } else {
            bytes sSlot = 0u;
            bytes eSlot = 0u;
            i64 sOff = 0LL;
            i64 eOff = 0LL;
            if (VexDoctor_extractLinear(mc, st, startExpr, &sSlot, &sOff) &&
                VexDoctor_extractLinear(mc, st, endExpr, &eSlot, &eOff) &&
                VexDoctor_hasRelLeSlot(st, sSlot, eSlot, sOff - eOff)) {
                startLeEnd = true;
            }
        }
    }
    if (startNonNeg && endLeLen && startLeEnd) {
        VexDoctor_recordProof(mc, e, VEX_CHECK_SLICE, VEX_PROOF_SAFE, (*e).line, (*e).col);
        return;
    }
    vex_err_proof_unproved_slice_bounds((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
    (*mc).hadError = true;
    VexDoctor_recordProof(mc, e, VEX_CHECK_SLICE, VEX_PROOF_ERROR, (*e).line, (*e).col);
}

bool VexDoctor_exprHasSecureSlot(readonly VexDocMethodCtx *mc, readonly VexExpr *e, VexStr *outName)
{
    if (!e) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_IDENT: {
            bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
            if (idx != (bytes) -1 && (*mc).slots[idx].isSecure) {
                if (outName) {
                    *outName = (*e).as.lit;
                }
                return true;
            }
            return false;
        }
        case VEX_EXPR_MEMBER:
            if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_SELF) {
                bytes idx = VexDoctor_findSlot(mc, (*e).as.member.field, true);
                if (idx != (bytes) -1 && (*mc).slots[idx].isSecure) {
                    if (outName) {
                        *outName = (*e).as.member.field;
                    }
                    return true;
                }
                return false;
            }
            return VexDoctor_exprHasSecureSlot(mc, (*e).as.member.object, outName);
        case VEX_EXPR_BINARY:
            return VexDoctor_exprHasSecureSlot(mc, (*e).as.binary.left, outName) ||
                   VexDoctor_exprHasSecureSlot(mc, (*e).as.binary.right, outName);
        case VEX_EXPR_UNARY:
            return VexDoctor_exprHasSecureSlot(mc, (*e).as.unary.operand, outName);
        case VEX_EXPR_POSTFIX:
            return VexDoctor_exprHasSecureSlot(mc, (*e).as.postfix.operand, outName);
        case VEX_EXPR_CAST:
            return VexDoctor_exprHasSecureSlot(mc, (*e).as.cast.operand, outName);
        case VEX_EXPR_INDEX:
            return VexDoctor_exprHasSecureSlot(mc, (*e).as.index.object, outName) ||
                   VexDoctor_exprHasSecureSlot(mc, (*e).as.index.index, outName);
        case VEX_EXPR_TERNARY:
            return VexDoctor_exprHasSecureSlot(mc, (*e).as.ternary.cond, outName) ||
                   VexDoctor_exprHasSecureSlot(mc, (*e).as.ternary.thenExpr, outName) ||
                   VexDoctor_exprHasSecureSlot(mc, (*e).as.ternary.elseExpr, outName);
        case VEX_EXPR_CALL:
            if (VexDoctor_exprHasSecureSlot(mc, (*e).as.call.callee, outName)) {
                return true;
            }
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (VexDoctor_exprHasSecureSlot(mc, (*e).as.call.args[i], outName)) {
                    return true;
                }
            }
            return false;
        default:
            return false;
    }
}

static bool VexDoctor_exprHasTransientSlot(readonly VexDocMethodCtx *mc, readonly VexExpr *e, VexStr *outName)
{
    if (!e) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_IDENT: {
            bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
            if (idx != (bytes) -1 && (*mc).slots[idx].isTransient) {
                if (outName) {
                    *outName = (*e).as.lit;
                }
                return true;
            }
            return false;
        }
        case VEX_EXPR_CAST:
            return VexDoctor_exprHasTransientSlot(mc, (*e).as.cast.operand, outName);
        case VEX_EXPR_TERNARY:
            return VexDoctor_exprHasTransientSlot(mc, (*e).as.ternary.thenExpr, outName) ||
                   VexDoctor_exprHasTransientSlot(mc, (*e).as.ternary.elseExpr, outName);
        default:
            return false;
    }
}

/**
 * Returns true when filename belongs to the standard library tree.
 * @param filename source file path
 * @return true for library/ paths
 */
static bool VexDoctor_isStdlibPath(string filename)
{
    if (!filename) {
        return false;
    }
    if (strncmp(filename, "library/", 8u) == 0) {
        return true;
    }
    return strstr(filename, "/library/") != nullptr;
}

/**
 * Checks whether a call expression spawns work on Thread, Future, or Discrete.
 * @param e call expression to classify
 * @return true when e is Thread(...), Thread.*, Future.*, or Discrete.*
 */
static bool VexDoctor_isTaskSpawnCall(readonly VexExpr *e)
{
    if (!e || (*e).kind != VEX_EXPR_CALL || !(*e).as.call.callee) {
        return false;
    }
    readonly VexExpr *cal = (*e).as.call.callee;
    if ((*cal).kind == VEX_EXPR_IDENT) {
        return VexStr_equalsC((*cal).as.lit, "Thread");
    }
    if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
        (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
        VexStr objName = (*(*cal).as.member.object).as.lit;
        return VexStr_equalsC(objName, "Thread") ||
               VexStr_equalsC(objName, "Future") ||
               VexStr_equalsC(objName, "Discrete");
    }
    return false;
}

/**
 * Checks whether a type is safe to cross a thread/task boundary without a wrapper.
 * Primitives, #scalar/#primitive values, sync<T>, mail<T>, atomic<T>, future<T>,
 * and #final classes whose fields are all #final/atomic/sync/mail are thread-safe.
 * @param ov       overseer containing class definitions
 * @param typeName type name to verify
 * @param depth    recursion depth guard
 * @return true when values of typeName may cross a thread boundary
 */
static bool VexDoctor_isThreadSafeHandleType(readonly VexOverseer *ov, VexStr typeName, u32 depth)
{
    if (typeName.len == 0u || depth >= 8u) {
        return true;
    }
    if (VexStr_equalsC(typeName, "sync") || VexStr_equalsC(typeName, "Sync") ||
        VexStr_equalsC(typeName, "mail") || VexStr_equalsC(typeName, "Mail") ||
        VexStr_equalsC(typeName, "atomic") || VexStr_equalsC(typeName, "Atomic") ||
        VexStr_equalsC(typeName, "future") || VexStr_equalsC(typeName, "Future") ||
        VexStr_equalsC(typeName, "final") || VexStr_equalsC(typeName, "Final") ||
        VexStr_equalsC(typeName, "Thread") || VexStr_equalsC(typeName, "string") ||
        VexStr_equalsC(typeName, "any") || VexStr_equalsC(typeName, "fn") ||
        VexStr_equalsC(typeName, "array") || VexStr_equalsC(typeName, "Array") ||
        VexStr_equalsC(typeName, "virtual") || VexStr_equalsC(typeName, "Virtual") ||
        VexStr_equalsC(typeName, "paged") || VexStr_equalsC(typeName, "Paged")) {
        return true;
    }
    if (!ov) {
        return true;
    }
    readonly VexFile *cls = vex_overseer_find_class(ov, typeName);
    if (!cls) {
        return true;
    }
    if ((*cls).isScalar || (*cls).isPrimitive) {
        return true;
    }
    if (!(*cls).isFinal) {
        return false;
    }
    for (bytes fi = 0u; fi < (*cls).fieldCount; fi++) {
        readonly VexField *fld = &(*cls).fields[fi];
        bool fldSafeWrapper = VexStr_equalsC((*fld).typeName, "sync") ||
                              VexStr_equalsC((*fld).typeName, "Sync") ||
                              VexStr_equalsC((*fld).typeName, "mail") ||
                              VexStr_equalsC((*fld).typeName, "Mail") ||
                              VexStr_equalsC((*fld).typeName, "atomic") ||
                              VexStr_equalsC((*fld).typeName, "Atomic") ||
                              VexStr_equalsC((*fld).typeName, "final") ||
                              VexStr_equalsC((*fld).typeName, "Final");
        if (!(*fld).isFinal && !(*fld).isAtomic && !fldSafeWrapper) {
            return false;
        }
        if (!fldSafeWrapper && !(*fld).isSlice &&
            !VexDoctor_isThreadSafeHandleType(ov, (*fld).typeName, depth + 1u)) {
            return false;
        }
    }
    return true;
}

/**
 * Checks whether an expression passes a raw mutable boxed class handle across a
 * Thread, Future, or Discrete boundary (looking through casts such as (any)).
 * @param mc      enclosing method doctor context
 * @param e       argument or lambda expression to inspect
 * @param outName receives the offending variable/self name when rejected
 * @param outType receives the offending class type name when rejected
 * @return true when e contains a raw mutable class handle
 */
static bool VexDoctor_exprHasMutableHandle(readonly VexDocMethodCtx *mc, readonly VexExpr *e,
                                           VexStr *outName, VexStr *outType)
{
    if (!e || !mc) {
        return false;
    }
    while ((*e).kind == VEX_EXPR_CAST && (*e).as.cast.operand) {
        e = (*e).as.cast.operand;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
        if (idx != (bytes) -1 && (*mc).slots[idx].isHandle && !(*mc).slots[idx].isSlice &&
            !(*mc).slots[idx].isFnVar &&
            !VexDoctor_isThreadSafeHandleType((*mc).ov, (*mc).slots[idx].typeName, 0u)) {
            if (outName) {
                *outName = (*e).as.lit;
            }
            if (outType) {
                *outType = (*mc).slots[idx].typeName;
            }
            return true;
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_SELF && (*mc).file) {
        if (!VexDoctor_isThreadSafeHandleType((*mc).ov, (*(*mc).file).className, 0u)) {
            if (outName) {
                *outName = VexStr_fromC("self");
            }
            if (outType) {
                *outType = (*(*mc).file).className;
            }
            return true;
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_LAMBDA) {
        for (bytes i = 0u; i < (*e).as.lambda.bodyCount; i++) {
            readonly VexStmt *bs = (*e).as.lambda.body[i];
            if (!bs) {
                continue;
            }
            if ((*bs).kind == VEX_STMT_EXPR && VexDoctor_exprHasMutableHandle(mc, (*bs).as.exprStmt.expr, outName, outType)) {
                return true;
            }
            if ((*bs).kind == VEX_STMT_RETURN && VexDoctor_exprHasMutableHandle(mc, (*bs).as.ret.value, outName, outType)) {
                return true;
            }
            if ((*bs).kind == VEX_STMT_ASSIGN && (VexDoctor_exprHasMutableHandle(mc, (*bs).as.assign.target, outName, outType) || VexDoctor_exprHasMutableHandle(mc, (*bs).as.assign.value, outName, outType))) {
                return true;
            }
            if ((*bs).kind == VEX_STMT_VAR_DECL && VexDoctor_exprHasMutableHandle(mc, (*bs).as.varDecl.init, outName, outType)) {
                return true;
            }
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_CALL) {
        if ((*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
            VexDoctor_exprHasMutableHandle(mc, (*(*e).as.call.callee).as.member.object, outName, outType)) {
            return true;
        }
        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
            if (VexDoctor_exprHasMutableHandle(mc, (*e).as.call.args[i], outName, outType)) {
                return true;
            }
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        return VexDoctor_exprHasMutableHandle(mc, (*e).as.member.object, outName, outType);
    }
    return false;
}

/**
 * Enforces [THREAD-VIEW] and [THREAD-HANDLE] hard errors on Thread, Future, and
 * Discrete task spawn calls.
 * @param mc enclosing method doctor context
 * @param st current dataflow state
 * @param e  task spawn call expression
 */
static fn VexDoctor_checkThreadBoundaryArgs(VexDocMethodCtx *mc, readonly VexDocState *st,
                                            readonly VexExpr *e)
{
    if (!mc || !e || VexDoctor_isStdlibPath((*(*mc).file).filename)) {
        return;
    }
    for (bytes ai = 0u; ai < (*e).as.call.argCount; ai++) {
        readonly VexExpr *arg = (*e).as.call.args[ai];
        if (VexDoctor_exprHasLocalView(mc, st, arg)) {
            vex_err_thread_view_view_escapes_task((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
            (*mc).hadError = true;
        }
        VexStr badName;
        VexStr badType;
        memset(&badName, 0, sizeof(VexStr));
        memset(&badType, 0, sizeof(VexStr));
        if (VexDoctor_exprHasMutableHandle(mc, arg, &badName, &badType)) {
            vex_err_thread_handle_mutable_handle_crosses_thread(
                (*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col),
                VexStr_fromParts(badName.data, (bytes)((i32) badName.len)),
                VexStr_fromParts(badType.data, (bytes)((i32) badType.len)));
            (*mc).hadError = true;
        }
    }
}

fn VexDoctor_checkExprUse(VexDocMethodCtx *mc, readonly VexDocState *st,
                                 readonly VexExpr *e, bool emitDiag)
{
    if (!e) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_IDENT: {
            bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
            if (idx != (bytes) -1 && (*mc).slots[idx].isTransient) {
                if ((*st).burned && (*st).burned[idx] != 0u) {
                    if (emitDiag) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*e).line, (*e).col,
                                          "%s:%u:%u: error: [TRANSIENT-BURNED]: use of transient<T> variable '%.*s' after it was already consumed/burned\n",
                                          (*(*mc).file).filename, (*e).line, (*e).col,
                                          (i32) (*e).as.lit.len, (*e).as.lit.data);
                        (*mc).hadError = true;
                    }
                }
            }
            if (idx != (bytes) -1 && (*mc).slots[idx].isSecure &&
                ((*(*mc).file).isDiscrete || (*(*mc).method).isDiscrete)) {
                if (emitDiag) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*e).line, (*e).col,
                                      "%s:%u:%u: error: [SECURE-GPU]: secure<T> variable '%.*s' cannot be used inside a #discrete GPU kernel\n",
                                      (*(*mc).file).filename, (*e).line, (*e).col,
                                      (i32) (*e).as.lit.len, (*e).as.lit.data);
                    (*mc).hadError = true;
                }
            }
            if (idx != (bytes) -1 && (*mc).slots[idx].isHandle) {
                VexLiveness lv = (*st).live[idx];
                if (lv == VEX_LIVENESS_DECONSTRUCTED || lv == VEX_LIVENESS_MAYBE_DEAD) {
                    if (emitDiag) {
                        vex_err_uaf_use_after_deconstruct_line((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.lit.data, (bytes)((i32) (*e).as.lit.len)), (u32)((*st).deconLine[idx]));
                        (*mc).hadError = true;
                    }
                }
            }
            if (idx != (bytes) -1 && (*mc).slots[idx].isCloseable) {
                VexCloseState cs = (*st).closeSt[idx];
                if (cs == VEX_CLOSE_CLOSED || cs == VEX_CLOSE_MAYBE_CLOSED) {
                    if (emitDiag) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*e).line, (*e).col,
                                "%s:%u:%u: error: [CLOSEABLE] use of '%.*s' after close() (line %u)\n",
                                (*(*mc).file).filename, (*e).line, (*e).col,
                                (i32) (*e).as.lit.len, (*e).as.lit.data,
                                (*st).closeLine[idx]);
                        (*mc).hadError = true;
                    }
                }
            }
            break;
        }
        case VEX_EXPR_MEMBER: {
            if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_SELF) {
                bytes idx = VexDoctor_findSlot(mc, (*e).as.member.field, true);
                if (idx != (bytes) -1 && (*mc).slots[idx].isHandle) {
                    VexLiveness lv = (*st).live[idx];
                    if (lv == VEX_LIVENESS_DECONSTRUCTED || lv == VEX_LIVENESS_MAYBE_DEAD) {
                        if (emitDiag) {
                            vex_err_uaf_use_self_after_deconstruct_line((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.member.field.data, (bytes)((i32) (*e).as.member.field.len)), (u32)((*st).deconLine[idx]));
                            (*mc).hadError = true;
                        }
                    }
                }
            } else {
                VexDoctor_checkExprUse(mc, st, (*e).as.member.object, emitDiag);
                if (emitDiag && (*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_IDENT) {
                    bytes idx = VexDoctor_findSlot(mc, (*(*e).as.member.object).as.lit, false);
                    if (idx != (bytes) -1 && (*mc).slots[idx].isHandle && !(*mc).slots[idx].isParam &&
                        !(*mc).slots[idx].isSlice && (*st).live[idx] == VEX_LIVENESS_ALIVE &&
                        (*st).nullSt[idx] == VEX_NULL_NON_NULL) {
                        VexDoctor_recordProof(mc, e, VEX_CHECK_LIVE, VEX_PROOF_SAFE, (*e).line, (*e).col);
                    }
                }
            }
            break;
        }
        case VEX_EXPR_BINARY: {
            VexTokenKind bop = (*e).as.binary.op;
            if (bop == VEX_TOK_AND || bop == VEX_TOK_OR) {
                VexDoctor_checkExprUse(mc, st, (*e).as.binary.left, emitDiag);
                VexDocState rhsSt;
                VexDoctor_initState((*mc).arena, &rhsSt, (*mc).slotCount);
                VexDoctor_copyState(&rhsSt, st, (*mc).slotCount);
                VexDoctor_refineNullBranch(mc, &rhsSt, (*e).as.binary.left, bop == VEX_TOK_AND);
                VexDoctor_checkExprUse(mc, &rhsSt, (*e).as.binary.right, emitDiag);
                break;
            }
            VexDoctor_checkExprUse(mc, st, (*e).as.binary.left, emitDiag);
            VexDoctor_checkExprUse(mc, st, (*e).as.binary.right, emitDiag);
            if (emitDiag) {
                if (bop == VEX_TOK_SLASH || bop == VEX_TOK_PERCENT) {
                    VexDoctor_checkDivProof(mc, st, e, (*e).as.binary.left, (*e).as.binary.right,
                                            false, (*e).line, (*e).col);
                } else if (bop == VEX_TOK_SHL || bop == VEX_TOK_SHR) {
                    VexDoctor_checkShiftProof(mc, st, e, (*e).as.binary.left, (*e).as.binary.right,
                                              (*e).line, (*e).col);
                }
            }
            break;
        }
        case VEX_EXPR_TERNARY: {
            if (emitDiag) {
                VexStr secName;
                memset(&secName, 0, sizeof(secName));
                if (VexDoctor_exprHasSecureSlot(mc, (*e).as.ternary.cond, &secName)) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*e).line, (*e).col,
                                      "%s:%u:%u: error: [SECURE-TIMING]: secret-dependent ternary condition on secure<T> variable '%.*s' creates a timing side channel\n",
                                      (*(*mc).file).filename, (*e).line, (*e).col,
                                      (i32) secName.len, secName.data);
                    (*mc).hadError = true;
                }
            }
            VexDoctor_checkExprUse(mc, st, (*e).as.ternary.cond, emitDiag);
            VexDocState thenSt;
            VexDoctor_initState((*mc).arena, &thenSt, (*mc).slotCount);
            VexDoctor_copyState(&thenSt, st, (*mc).slotCount);
            VexDoctor_refineNullBranch(mc, &thenSt, (*e).as.ternary.cond, true);
            VexDoctor_checkExprUse(mc, &thenSt, (*e).as.ternary.thenExpr, emitDiag);
            VexDocState elseSt;
            VexDoctor_initState((*mc).arena, &elseSt, (*mc).slotCount);
            VexDoctor_copyState(&elseSt, st, (*mc).slotCount);
            VexDoctor_refineNullBranch(mc, &elseSt, (*e).as.ternary.cond, false);
            VexDoctor_checkExprUse(mc, &elseSt, (*e).as.ternary.elseExpr, emitDiag);
            break;
        }
        case VEX_EXPR_UNARY:
            VexDoctor_checkExprUse(mc, st, (*e).as.unary.operand, emitDiag);
            break;
        case VEX_EXPR_POSTFIX:
            VexDoctor_checkExprUse(mc, st, (*e).as.postfix.operand, emitDiag);
            break;
        case VEX_EXPR_CAST:
            VexDoctor_checkExprUse(mc, st, (*e).as.cast.operand, emitDiag);
            break;
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                VexDoctor_checkExprUse(mc, st, (*e).as.viewLit.items[i], emitDiag);
            }
            break;
        case VEX_EXPR_CALL:
            if (VexDoctor_matchCloseCall(mc, e, nullptr)) {
                break;
            }
            if (emitDiag && (*e).as.call.callee) {
                if ((*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                    VexStr calName = (*(*e).as.call.callee).as.lit;
                    bytes calIdx = VexDoctor_findSlot(mc, calName, false);
                    if (calIdx != (bytes) -1 && (*mc).slots[calIdx].isFnVar &&
                        (*st).nullSt[calIdx] == VEX_NULL_DEFINITELY_NULL) {
                        vex_err_null_cannot_invoke_null_function_variable((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(calName.data, (bytes)((i32) calName.len)));
                        (*mc).hadError = true;
                    }
                } else if ((*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                           (*(*e).as.call.callee).as.member.object &&
                           (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT) {
                    VexStr objName = (*(*(*e).as.call.callee).as.member.object).as.lit;
                    VexStr mName = (*(*e).as.call.callee).as.member.field;
                    bool isLeakSink = (VexStr_equalsC(objName, "Console") &&
                                       (VexStr_equalsC(mName, "print") || VexStr_equalsC(mName, "println") || VexStr_equalsC(mName, "printf"))) ||
                                      VexStr_equalsC(objName, "Relational");
                    bool isGpuSink = VexStr_equalsC(objName, "Gpu") || VexStr_equalsC(objName, "Buffer");
                    if (!isGpuSink && (*mc).ov) {
                        readonly VexFile *tcls = vex_overseer_find_class((*mc).ov, objName);
                        if (tcls) {
                            readonly VexMethod *tm = vex_overseer_find_method(tcls, mName);
                            if ((*tcls).isDiscrete || (tm && (*tm).isDiscrete)) {
                                isGpuSink = true;
                            }
                        }
                    }
                    if (isLeakSink || isGpuSink) {
                        for (bytes ai = 0u; ai < (*e).as.call.argCount; ai++) {
                            VexStr secName;
                            memset(&secName, 0, sizeof(secName));
                            if (VexDoctor_exprHasSecureSlot(mc, (*e).as.call.args[ai], &secName)) {
                                if (isGpuSink) {
                                    vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*e).line, (*e).col,
                                                      "%s:%u:%u: error: [SECURE-GPU]: cannot pass secure<T> value '%.*s' to GPU/discrete target '%.*s.%.*s'\n",
                                                      (*(*mc).file).filename, (*e).line, (*e).col,
                                                      (i32) secName.len, secName.data,
                                                      (i32) objName.len, objName.data,
                                                      (i32) mName.len, mName.data);
                                } else {
                                    vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*e).line, (*e).col,
                                                      "%s:%u:%u: error: [SECURE-LEAK]: cannot pass secure<T> value '%.*s' to '%.*s.%.*s'\n",
                                                      (*(*mc).file).filename, (*e).line, (*e).col,
                                                      (i32) secName.len, secName.data,
                                                      (i32) objName.len, objName.data,
                                                      (i32) mName.len, mName.data);
                                }
                                (*mc).hadError = true;
                            }
                        }
                    }
                    bytes objIdx = VexDoctor_findSlot(mc, objName, false);
                    if (objIdx != (bytes) -1 && (*mc).slots[objIdx].isMaybe &&
                        (VexStr_equalsC(mName, "get") || VexStr_equalsC(mName, "value") ||
                         VexStr_equalsC(mName, "unwrap") || VexStr_equalsC(mName, "read"))) {
                        if ((*st).nullSt[objIdx] == VEX_NULL_DEFINITELY_NULL) {
                            vex_err_maybe_empty_unchecked_read((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
                            (*mc).hadError = true;
                        } else if ((*st).nullSt[objIdx] == VEX_NULL_MAYBE_NULL) {
                            vex_warn_w_mem_004_maybe_unchecked_read((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
                        }
                    }
                    if (objIdx != (bytes) -1 && (*mc).slots[objIdx].isTry &&
                        (VexStr_equalsC(mName, "get") || VexStr_equalsC(mName, "value") ||
                         VexStr_equalsC(mName, "unwrap") || VexStr_equalsC(mName, "read"))) {
                        if ((*st).nullSt[objIdx] != VEX_NULL_NON_NULL) {
                            vex_err_try_unchecked_unchecked_read((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col), objName);
                            (*mc).hadError = true;
                        }
                    }
                }
                if (VexDoctor_isTaskSpawnCall(e)) {
                    VexDoctor_checkThreadBoundaryArgs(mc, st, e);
                }
            }
            VexDoctor_checkExprUse(mc, st, (*e).as.call.callee, emitDiag);
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                VexDoctor_checkExprUse(mc, st, (*e).as.call.args[i], emitDiag);
            }
            if (emitDiag || (*mc).inferringBounds) {
                VexDoctor_checkCallParamRefinements(mc, st, e, emitDiag);
            }
            break;
        case VEX_EXPR_INDEX:
            VexDoctor_checkExprUse(mc, st, (*e).as.index.object, emitDiag);
            VexDoctor_checkExprUse(mc, st, (*e).as.index.index, emitDiag);
            if (emitDiag || (*mc).inferringBounds) {
                VexDoctor_checkIndexProof(mc, st, e, emitDiag);
            }
            break;
        case VEX_EXPR_SLICE: {
            bool isScalarRange = (*e).as.slice.object &&
                                 (*(*e).as.slice.object).kind == VEX_EXPR_IDENT &&
                                 VexDoctor_findSlot(mc, (*(*e).as.slice.object).as.lit, false) == (bytes) -1 &&
                                 vex_prim_is_int((*(*e).as.slice.object).as.lit);
            if (!isScalarRange) {
                VexDoctor_checkExprUse(mc, st, (*e).as.slice.object, emitDiag);
            }
            VexDoctor_checkExprUse(mc, st, (*e).as.slice.start, emitDiag);
            VexDoctor_checkExprUse(mc, st, (*e).as.slice.end, emitDiag);
            VexDoctor_checkExprUse(mc, st, (*e).as.slice.step, emitDiag);
            if (emitDiag && !isScalarRange) {
                VexDoctor_checkSliceProof(mc, st, e);
            }
            break;
        }
            break;
        default:
            break;
    }
}

static VexInterval VexDoctor_inferSliceLen(readonly VexDocMethodCtx *mc,
                                           readonly VexDocState *st,
                                           readonly VexExpr *e)
{
    if (!e) {
        return VexDoctor_intervalUnknown();
    }
    if ((*e).kind == VEX_EXPR_INDEX && (*e).as.index.object && (*e).as.index.index) {
        if ((*(*e).as.index.index).kind == VEX_EXPR_IDENT) {
            bytes rSlot = VexDoctor_findSlot(mc, (*(*e).as.index.index).as.lit, false);
            if (rSlot != (bytes) -1 && !(*mc).slots[rSlot].isSlice &&
                VexStr_equalsC((*mc).slots[rSlot].typeName, "range")) {
                VexInterval sIv = (*st).rangeStart[rSlot];
                VexInterval eIv = (*st).rangeEnd[rSlot];
                if (sIv.hasRange && eIv.hasRange && sIv.hi <= eIv.lo &&
                    eIv.hi > LLONG_MIN / 2 && sIv.lo > LLONG_MIN / 2 &&
                    eIv.hi < LLONG_MAX / 2 && sIv.hi < LLONG_MAX / 2) {
                    i64 lo = eIv.lo - sIv.hi;
                    i64 hi = eIv.hi - sIv.lo;
                    if (lo < 0LL) {
                        lo = 0LL;
                    }
                    if (hi >= lo) {
                        return VexDoctor_intervalRange(lo, hi);
                    }
                }
                return VexDoctor_intervalUnknown();
            }
        }
        if ((*(*e).as.index.object).kind == VEX_EXPR_IDENT &&
            VexDoctor_findSlot(mc, (*(*e).as.index.object).as.lit, false) == (bytes) -1) {
            return VexDoctor_evalInterval(mc, st, (*e).as.index.index);
        }
    }
    if ((*e).kind == VEX_EXPR_VIEW_LIT) {
        return VexDoctor_intervalExact((i64) (*e).as.viewLit.itemCount);
    }
    if ((*e).kind == VEX_EXPR_STRING) {
        return VexDoctor_intervalExact((i64) VexDoctor_strLitByteLen((*e).as.lit));
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        bytes src = VexDoctor_resolveSliceSlot(mc, e);
        if (src != (bytes) -1) {
            return (*st).sliceLen[src];
        }
        return VexDoctor_intervalUnknown();
    }
    if ((*e).kind == VEX_EXPR_SLICE) {
        bytes objIdx = VexDoctor_resolveSliceSlot(mc, (*e).as.slice.object);
        VexInterval sv = (*e).as.slice.start
                             ? VexDoctor_evalInterval(mc, st, (*e).as.slice.start)
                             : VexDoctor_intervalExact(0LL);
        VexInterval ev = (*e).as.slice.end
                             ? VexDoctor_evalInterval(mc, st, (*e).as.slice.end)
                             : (objIdx != (bytes) -1 ? (*st).sliceLen[objIdx] : VexDoctor_intervalUnknown());
        if (sv.hasRange && ev.hasRange && sv.lo >= 0LL && ev.lo >= sv.hi) {
            i64 lo = ev.lo - sv.hi;
            i64 hi = (ev.hi < LLONG_MAX && sv.lo <= ev.hi) ? (ev.hi - sv.lo) : LLONG_MAX;
            return VexDoctor_intervalRange(lo, hi);
        }
        return VexDoctor_intervalUnknown();
    }
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee) {
        readonly VexExpr *cal = (*e).as.call.callee;
        if ((*cal).kind == VEX_EXPR_IDENT && VexStr_equalsC((*cal).as.lit, "Array") &&
            (*e).as.call.argCount >= 1u) {
            return VexDoctor_evalInterval(mc, st, (*e).as.call.args[0]);
        }
        if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
            VexStr fnName = (*cal).as.member.field;
            if ((*(*cal).as.member.object).kind == VEX_EXPR_IDENT &&
                VexStr_equalsC((*(*cal).as.member.object).as.lit, "Array") &&
                (VexStr_equalsC(fnName, "view") || VexStr_equalsC(fnName, "asSlice") ||
                 VexStr_equalsC(fnName, "slice") || VexStr_equalsC(fnName, "borrow")) &&
                (*e).as.call.argCount == 1u) {
                bytes src = VexDoctor_resolveSliceSlot(mc, (*e).as.call.args[0]);
                if (src != (bytes) -1) {
                    return (*st).sliceLen[src];
                }
            } else if ((VexStr_equalsC(fnName, "view") || VexStr_equalsC(fnName, "asSlice") ||
                        VexStr_equalsC(fnName, "slice") || VexStr_equalsC(fnName, "borrow")) &&
                       (*e).as.call.argCount == 0u) {
                bytes src = VexDoctor_resolveSliceSlot(mc, (*cal).as.member.object);
                if (src != (bytes) -1) {
                    return (*st).sliceLen[src];
                }
            }
        }
    }
    return VexDoctor_intervalUnknown();
}

static VexNullState VexDoctor_evalExprNull(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                           readonly VexExpr *e)
{
    if (!e) {
        return VEX_NULL_MAYBE_NULL;
    }
    if ((*e).kind == VEX_EXPR_NULL) {
        return VEX_NULL_DEFINITELY_NULL;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
        if (idx != (bytes) -1) {
            return (*st).nullSt[idx];
        }
    }
    if ((*e).kind == VEX_EXPR_CAST) {
        return VexDoctor_evalExprNull(mc, st, (*e).as.cast.operand);
    }
    if ((*e).kind == VEX_EXPR_CALL) {
        readonly VexMethod *calleeMeth = VexDoctor_resolveCallMethod((*mc).ov, (*mc).file, mc, e, nullptr);
        if (calleeMeth) {
            if ((*calleeMeth).isNotNull) {
                return VEX_NULL_NON_NULL;
            }
            if (!(*calleeMeth).returnIsSlice &&
                (VexStr_equalsC((*calleeMeth).returnType, "maybe") ||
                 VexStr_equalsC((*calleeMeth).returnType, "Maybe"))) {
                return VEX_NULL_MAYBE_NULL;
            }
        }
    }
    return VEX_NULL_NON_NULL;
}

fn VexDoctor_transferStmt(VexDocMethodCtx *mc, VexDocState *st,
                                 readonly VexStmt *s, bool emitDiag)
{
    if (!s) {
        return;
    }
    switch ((*s).kind) {
        case VEX_STMT_VAR_DECL: {
            if (emitDiag) {
                VexDoctor_checkSyncReentrantExpr(mc, (*s).as.varDecl.init);
            }
            VexDoctor_checkExprUse(mc, st, (*s).as.varDecl.init, emitDiag);
            VexDoctor_markExprReads(mc, st, (*s).as.varDecl.init, false);
            bytes idx = VexDoctor_findSlot(mc, (*s).as.varDecl.varName, false);
            if (idx == (bytes) -1) {
                break;
            }
            if ((*mc).slots[idx].declLine == 0u) {
                (*mc).slots[idx].declLine = (*s).line;
                (*mc).slots[idx].declCol = (*s).col;
            }
            if (emitDiag) {
                if (!(*mc).slots[idx].declStmt) {
                    (*mc).slots[idx].declStmt = s;
                    (*mc).slots[idx].hasOwningDecl = VexDoctor_exprIsOwningDecl(mc, idx, (*s).as.varDecl.init);
                } else if ((*mc).slots[idx].declStmt != s) {
                    (*mc).slots[idx].everReassigned = true;
                }
            }
            VexDoctor_applyCloseExpr(mc, st, (*s).as.varDecl.init, emitDiag);
            (*st).live[idx] = VEX_LIVENESS_ALIVE;
            (*st).deconLine[idx] = 0u;
            (*st).escaped[idx] = 0u;
            if ((*mc).slots[idx].isCloseable) {
                (*st).closeSt[idx] = ((*s).as.varDecl.init && (*(*s).as.varDecl.init).kind != VEX_EXPR_NULL)
                                         ? VEX_CLOSE_OPEN
                                         : VEX_CLOSE_CLOSED;
                (*st).closeLine[idx] = 0u;
            }
            (*st).unreadStore[idx] = ((*s).as.varDecl.init != nullptr && !(*mc).slots[idx].isHandle && !(*mc).slots[idx].isOwnedAlloc) ? 1u : 0u;
            (*st).borrowsLocal[idx] = VexDoctor_exprBorrowsLocal(mc, st, (*s).as.varDecl.init) ? 1u : 0u;
            if ((*mc).slots[idx].isMaybe) {
                if (!(*s).as.varDecl.init || (*(*s).as.varDecl.init).kind == VEX_EXPR_NULL) {
                    (*st).nullSt[idx] = VEX_NULL_DEFINITELY_NULL;
                } else if ((*(*s).as.varDecl.init).kind == VEX_EXPR_CALL ||
                           (*(*s).as.varDecl.init).kind == VEX_EXPR_IDENT) {
                    (*st).nullSt[idx] = VEX_NULL_MAYBE_NULL;
                } else {
                    (*st).nullSt[idx] = VEX_NULL_NON_NULL;
                }
            } else if ((*mc).slots[idx].isTry) {
                (*st).nullSt[idx] = VEX_NULL_MAYBE_NULL;
            } else {
                bool isPagedDecl = !(*mc).slots[idx].isSlice &&
                                   (VexStr_equalsC((*mc).slots[idx].typeName, "paged") ||
                                    VexStr_equalsC((*mc).slots[idx].typeName, "Paged"));
                (*st).nullSt[idx] = (*s).as.varDecl.init
                                        ? VexDoctor_evalExprNull(mc, st, (*s).as.varDecl.init)
                                        : (isPagedDecl ? VEX_NULL_NON_NULL : VEX_NULL_DEFINITELY_NULL);
            }

            if (emitDiag) {
                if ((*s).as.varDecl.isNonZero && !(*mc).slots[idx].isInt) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*s).line, (*s).col,
                            "%s:%u:%u: error: [ANNOT] #nonzero is only valid on integer types (found '%.*s')\n",
                            (*(*mc).file).filename, (*s).line, (*s).col,
                            (i32) (*s).as.varDecl.typeName.len,
                            (*s).as.varDecl.typeName.data ? (*s).as.varDecl.typeName.data : "");
                    (*mc).hadError = true;
                }
                if ((*s).as.varDecl.isAbsolute) {
                    if (!(*mc).slots[idx].isInt) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*s).line, (*s).col,
                                "%s:%u:%u: error: [ANNOT] #absolute is only valid on integer types (found '%.*s')\n",
                                (*(*mc).file).filename, (*s).line, (*s).col,
                                (i32) (*s).as.varDecl.typeName.len,
                                (*s).as.varDecl.typeName.data ? (*s).as.varDecl.typeName.data : "");
                        (*mc).hadError = true;
                    } else if ((*mc).slots[idx].isUnsigned) {
                        vex_diag_emit_raw(VEX_DIAG_WARN, (*(*mc).file).filename, (*s).line, (*s).col,
                                "%s:%u:%u: warning [W-ANNOT-001]: redundant #absolute on unsigned type '%.*s' (already non-negative)\n",
                                (*(*mc).file).filename, (*s).line, (*s).col,
                                (i32) (*s).as.varDecl.typeName.len,
                                (*s).as.varDecl.typeName.data ? (*s).as.varDecl.typeName.data : "");
                    }
                }
                if ((*mc).slots[idx].isInt && ((*s).as.varDecl.isAbsolute || (*s).as.varDecl.isNonZero)) {
                    VexDoctor_checkIntRefinement(mc, st,
                                                 (*s).as.varDecl.isAbsolute,
                                                 (*s).as.varDecl.isNonZero,
                                                 (*s).as.varDecl.varName,
                                                 (*s).as.varDecl.init,
                                                 (*s).line, (*s).col);
                }
            }
            VexDoctor_invalidateSlot(st, idx);
            if ((*mc).slots[idx].isInt) {
                (*st).ival[idx] = (*s).as.varDecl.init
                                      ? VexDoctor_evalInterval(mc, st, (*s).as.varDecl.init)
                                      : VexDoctor_intervalExact(0LL);
                if ((*mc).slots[idx].isUnsigned || (*mc).slots[idx].isAbsolute) {
                    i64 minLo = ((*mc).slots[idx].isAbsolute && (*mc).slots[idx].isNonZero) ? 1LL : 0LL;
                    if (!(*st).ival[idx].hasRange || (*st).ival[idx].hi < minLo) {
                        (*st).ival[idx] = VexDoctor_intervalRange(minLo, (*mc).slots[idx].typeHi);
                    } else if ((*st).ival[idx].lo < minLo) {
                        (*st).ival[idx].lo = minLo;
                    }
                }
                if ((*mc).slots[idx].isNonZero) {
                    (*st).nonZero[idx] = 1u;
                }
                if ((*s).as.varDecl.init) {
                    if (VexDoctor_evalExprNonZero(mc, st, (*s).as.varDecl.init)) {
                        (*st).nonZero[idx] = 1u;
                    }
                    bytes lenTgt = VexDoctor_resolveLenTarget(mc, (*s).as.varDecl.init);
                    if (lenTgt != (bytes) -1) {
                        VexDoctor_addRel(st, (u16) idx, (u16) lenTgt, 0LL, VEX_REL_EQ_LEN);
                    }
                    VexDoctor_recordLenMinusConstRel(mc, st, idx, (*s).as.varDecl.init);
                    VexDoctor_recordTernaryMinRels(mc, st, idx, (*s).as.varDecl.init);
                    bytes dArr = 0u;
                    i64 dScale = 0LL;
                    if (VexDoctor_extractDivLen(mc, st, (*s).as.varDecl.init, &dArr, &dScale)) {
                        VexDoctor_addDivLen(st, (u16) idx, (u16) dArr, dScale, false);
                    }
                    bytes aBase = 0u;
                    i64 aScale = 0LL;
                    i64 aOff = 0LL;
                    if (VexDoctor_extractScaledLinear(mc, st, (*s).as.varDecl.init, &aBase, &aScale, &aOff) &&
                        aBase != idx && aScale >= 1LL) {
                        VexDoctor_addAffine(st, (u16) idx, (u16) aBase, aScale, aOff);
                    }
                }
            }
            if ((*mc).slots[idx].isSlice || (*mc).slots[idx].isString || (*mc).slots[idx].isLocalArray) {
                (*st).sliceLen[idx] = VexDoctor_inferSliceLen(mc, st, (*s).as.varDecl.init);
                VexDoctor_recordSliceAllocRels(mc, st, idx, (*s).as.varDecl.init);
            }
            if (!(*mc).slots[idx].isSlice && VexStr_equalsC((*mc).slots[idx].typeName, "range")) {
                (*st).rangeStart[idx] = VexDoctor_intervalUnknown();
                (*st).rangeEnd[idx] = VexDoctor_intervalUnknown();
                if ((*s).as.varDecl.init && (*(*s).as.varDecl.init).kind == VEX_EXPR_VIEW_LIT &&
                    (*(*s).as.varDecl.init).as.viewLit.itemCount == 2u) {
                    (*st).rangeStart[idx] = VexDoctor_evalInterval(mc, st, (*(*s).as.varDecl.init).as.viewLit.items[0]);
                    (*st).rangeEnd[idx] = VexDoctor_evalInterval(mc, st, (*(*s).as.varDecl.init).as.viewLit.items[1]);
                } else if ((*s).as.varDecl.init && (*(*s).as.varDecl.init).kind == VEX_EXPR_MEMBER &&
                           VexStr_equalsC((*(*s).as.varDecl.init).as.member.field, "range")) {
                    (*st).rangeStart[idx] = VexDoctor_intervalExact(0LL);
                    bytes rObj = VexDoctor_resolveSliceSlot(mc, (*(*s).as.varDecl.init).as.member.object);
                    if (rObj != (bytes) -1) {
                        (*st).rangeEnd[idx] = (*st).sliceLen[rObj];
                    }
                } else if ((*s).as.varDecl.init && (*(*s).as.varDecl.init).kind == VEX_EXPR_IDENT) {
                    bytes rSrc = VexDoctor_findSlot(mc, (*(*s).as.varDecl.init).as.lit, false);
                    if (rSrc != (bytes) -1) {
                        (*st).rangeStart[idx] = (*st).rangeStart[rSrc];
                        (*st).rangeEnd[idx] = (*st).rangeEnd[rSrc];
                    }
                }
            }
            VexDoctor_aliasClearRow((*st).aliasBits, (*st).aliasWords, idx);
            VexDoctor_aliasSetBit((*st).aliasBits, (*st).aliasWords, idx, idx);
            VexDoctor_mustAliasDetach((*st).mustAliasBits, (*st).aliasWords, (*mc).slotCount, idx);
            (*st).ownsHandle[idx] = VexDoctor_exprIsOwningAlloc(mc, idx, (*s).as.varDecl.init) ? 1u : 0u;
            if ((*s).as.varDecl.init && (*(*s).as.varDecl.init).kind == VEX_EXPR_IDENT) {
                bytes src = VexDoctor_findSlot(mc, (*(*s).as.varDecl.init).as.lit, false);
                if (src != (bytes) -1) {
                    bool lhsIsMaybe = !(*mc).slots[idx].isSlice &&
                                      (VexStr_equalsC((*mc).slots[idx].typeName, "maybe") ||
                                       VexStr_equalsC((*mc).slots[idx].typeName, "Maybe"));
                    if (emitDiag && !lhsIsMaybe &&
                        (*mc).slots[idx].isHandle && !(*mc).slots[idx].isSlice &&
                        (*mc).slots[src].isHandle && !(*mc).slots[src].isSlice &&
                        (*st).nullSt[src] == VEX_NULL_DEFINITELY_NULL) {
                        vex_err_null_copy_provably_null_handle(
                            (*(*mc).file).filename, (u32)((*s).line), (u32)((*s).col),
                            VexStr_fromParts((*mc).slots[src].name.data, (bytes)((i32) (*mc).slots[src].name.len)),
                            VexStr_fromParts((*mc).slots[idx].name.data, (bytes)((i32) (*mc).slots[idx].name.len)));
                        (*mc).hadError = true;
                    }
                    bool lhsIsOwnedWrapper = !(*mc).slots[idx].isSlice &&
                                             (VexStr_equalsC((*mc).slots[idx].typeName, "virtual") ||
                                              VexStr_equalsC((*mc).slots[idx].typeName, "Virtual") ||
                                              VexStr_equalsC((*mc).slots[idx].typeName, "paged") ||
                                              VexStr_equalsC((*mc).slots[idx].typeName, "Paged") ||
                                              VexStr_equalsC((*mc).slots[idx].typeName, "mail") ||
                                              VexStr_equalsC((*mc).slots[idx].typeName, "Mail") ||
                                              VexStr_equalsC((*mc).slots[idx].typeName, "secure") ||
                                              VexStr_equalsC((*mc).slots[idx].typeName, "Secure") ||
                                              VexStr_equalsC((*mc).slots[idx].typeName, "transient") ||
                                              VexStr_equalsC((*mc).slots[idx].typeName, "Transient"));
                    readonly VexFile *srcCls = (!(*mc).slots[src].isSlice && (*mc).slots[src].typeName.len > 0u)
                                                   ? vex_overseer_find_class((*mc).ov, (*mc).slots[src].typeName)
                                                   : nullptr;
                    bool unwrappingPrim = srcCls && (*srcCls).isPrimitive &&
                                          (*srcCls).primitiveFieldCount == 1u &&
                                          !VexStr_equals((*mc).slots[src].typeName, (*mc).slots[idx].typeName);
                    if (!lhsIsOwnedWrapper && !unwrappingPrim) {
                        VexDoctor_aliasCopyRow((*st).aliasBits, (*st).aliasWords, idx, src);
                        VexDoctor_mustAliasJoinEq((*st).mustAliasBits, (*st).aliasWords, (*mc).slotCount, idx, src);
                        (*st).ownsHandle[idx] = (*st).ownsHandle[src];
                        (*st).live[idx] = (*st).live[src];
                        (*st).deconLine[idx] = (*st).deconLine[src];
                        if (((*mc).slots[idx].isSlice || (*mc).slots[idx].isString) &&
                            ((*mc).slots[src].isSlice || (*mc).slots[src].isString)) {
                            (*st).sliceLen[idx] = (*st).sliceLen[src];
                        }
                    }
                }
            }
            break;
        }

        case VEX_STMT_ASSIGN: {
            if (emitDiag) {
                VexDoctor_checkSyncReentrantExpr(mc, (*s).as.assign.value);
            }
            VexDoctor_checkExprUse(mc, st, (*s).as.assign.value, emitDiag);
            bool assignToEscape = (*s).as.assign.target &&
                                  ((*(*s).as.assign.target).kind == VEX_EXPR_MEMBER ||
                                   (*(*s).as.assign.target).kind == VEX_EXPR_INDEX);
            VexDoctor_markExprReads(mc, st, (*s).as.assign.value, assignToEscape);
            if (emitDiag && ((*s).as.assign.op == VEX_TOK_SLASH_ASSIGN || (*s).as.assign.op == VEX_TOK_PERCENT_ASSIGN)) {
                VexDoctor_checkDivProof(mc, st, s, (*s).as.assign.target, (*s).as.assign.value,
                                        true, (*s).line, (*s).col);
            }
            readonly VexExpr *tgt = (*s).as.assign.target;
            if (tgt && (*tgt).kind == VEX_EXPR_IDENT) {
                bytes idx = VexDoctor_findSlot(mc, (*tgt).as.lit, false);
                if (idx != (bytes) -1) {
                    if (emitDiag) {
                        (*mc).slots[idx].everReassigned = true;
                    }
                    (*st).paramModified[idx] = 1u;
                    if (emitDiag && (*s).as.assign.op == VEX_TOK_ASSIGN &&
                        (*st).unreadStore[idx] == 1u && !(*mc).slots[idx].isSelfField &&
                        (*mc).slots[idx].name.len > 0u && (*mc).slots[idx].name.data[0] != '_') {
                        vex_warn_w_dead_006_dead_store((*(*mc).file).filename, (u32)((*s).line), (u32)((*s).col));
                    }
                    (*st).unreadStore[idx] = ((*s).as.assign.op == VEX_TOK_ASSIGN && !(*mc).slots[idx].isHandle && !(*mc).slots[idx].isOwnedAlloc) ? 1u : 0u;
                    (*st).borrowsLocal[idx] = VexDoctor_exprBorrowsLocal(mc, st, (*s).as.assign.value) ? 1u : 0u;
                    VexRelFact savedUpper[16];
                    u32 savedUpperCount = 0u;
                    if ((*mc).slots[idx].isInt) {
                        bool isSafeDec = false;
                        if ((*s).as.assign.op == VEX_TOK_MINUS_ASSIGN) {
                            VexInterval dv = VexDoctor_evalInterval(mc, st, (*s).as.assign.value);
                            if (dv.hasRange && dv.lo == dv.hi && dv.lo == 1LL && VexDoctor_isProvenGeOne(mc, st, idx)) {
                                isSafeDec = true;
                            } else if (dv.hasRange && dv.lo >= 1LL && (*st).ival[idx].hasRange && (*st).ival[idx].lo >= dv.hi) {
                                isSafeDec = true;
                            }
                        } else if ((*s).as.assign.op == VEX_TOK_ASSIGN && (*s).as.assign.value &&
                                   (*(*s).as.assign.value).kind == VEX_EXPR_BINARY &&
                                   (*(*s).as.assign.value).as.binary.op == VEX_TOK_MINUS &&
                                   (*(*s).as.assign.value).as.binary.left &&
                                   (*(*(*s).as.assign.value).as.binary.left).kind == VEX_EXPR_IDENT &&
                                   VexDoctor_findSlot(mc, (*(*(*s).as.assign.value).as.binary.left).as.lit, false) == idx) {
                            VexInterval dv = VexDoctor_evalInterval(mc, st, (*(*s).as.assign.value).as.binary.right);
                            if (dv.hasRange && dv.lo == dv.hi && dv.lo == 1LL && VexDoctor_isProvenGeOne(mc, st, idx)) {
                                isSafeDec = true;
                            } else if (dv.hasRange && dv.lo >= 1LL && (*st).ival[idx].hasRange && (*st).ival[idx].lo >= dv.hi) {
                                isSafeDec = true;
                            }
                        }
                        if (isSafeDec) {
                            for (u32 ri = 0u; ri < (*st).relCount && savedUpperCount < 16u; ri++) {
                                VexRelFact rf = (*st).rels[ri];
                                if ((bytes) rf.lhsSlot == idx &&
                                    (rf.kind == VEX_REL_EQ_LEN || rf.kind == VEX_REL_LE_LEN || rf.kind == VEX_REL_LT_LEN)) {
                                    savedUpper[savedUpperCount] = rf;
                                    if (rf.kind == VEX_REL_EQ_LEN || rf.kind == VEX_REL_LE_LEN) {
                                        savedUpper[savedUpperCount].kind = VEX_REL_LT_LEN;
                                    }
                                    savedUpperCount = savedUpperCount + 1u;
                                }
                            }
                        }
                    }
                    VexDoctor_invalidateSlot(st, idx);
                    for (u32 si = 0u; si < savedUpperCount; si++) {
                        VexDoctor_addRel(st, savedUpper[si].lhsSlot, savedUpper[si].rhsSlot,
                                         savedUpper[si].offset, savedUpper[si].kind);
                    }
                    if ((*mc).slots[idx].isInt) {
                        VexInterval rv = VexDoctor_evalInterval(mc, st, (*s).as.assign.value);
                        bool rhsNz = (*s).as.assign.op == VEX_TOK_ASSIGN &&
                                     VexDoctor_evalExprNonZero(mc, st, (*s).as.assign.value);
                        if (emitDiag && ((*mc).slots[idx].isAbsolute || (*mc).slots[idx].isNonZero)) {
                            if ((*s).as.assign.op == VEX_TOK_ASSIGN) {
                                VexDoctor_checkIntRefinement(mc, st,
                                                             (*mc).slots[idx].isAbsolute,
                                                             (*mc).slots[idx].isNonZero,
                                                             (*mc).slots[idx].name,
                                                             (*s).as.assign.value,
                                                             (*s).line, (*s).col);
                            } else {
                                VexInterval nextIv = VexDoctor_intervalUnknown();
                                if ((*s).as.assign.op == VEX_TOK_PLUS_ASSIGN && (*st).ival[idx].hasRange && rv.hasRange &&
                                    (*st).ival[idx].lo > LLONG_MIN / 2 && (*st).ival[idx].hi < LLONG_MAX / 2 &&
                                    rv.lo > LLONG_MIN / 2 && rv.hi < LLONG_MAX / 2) {
                                    nextIv = VexDoctor_intervalRange((*st).ival[idx].lo + rv.lo,
                                                                     (*st).ival[idx].hi + rv.hi);
                                } else if ((*s).as.assign.op == VEX_TOK_MINUS_ASSIGN && (*st).ival[idx].hasRange && rv.hasRange &&
                                           (*st).ival[idx].lo > LLONG_MIN / 2 && (*st).ival[idx].hi < LLONG_MAX / 2 &&
                                           rv.lo > LLONG_MIN / 2 && rv.hi < LLONG_MAX / 2) {
                                    nextIv = VexDoctor_intervalRange((*st).ival[idx].lo - rv.hi,
                                                                     (*st).ival[idx].hi - rv.lo);
                                }
                                if ((*mc).slots[idx].isAbsolute && (!nextIv.hasRange || nextIv.lo < 0LL)) {
                                    vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*s).line, (*s).col,
                                            "%s:%u:%u: proof error [PROOF]: compound assignment may violate #absolute on '%.*s'\n",
                                            (*(*mc).file).filename, (*s).line, (*s).col,
                                            (i32) (*mc).slots[idx].name.len, (*mc).slots[idx].name.data);
                                    (*mc).hadError = true;
                                }
                                if ((*mc).slots[idx].isNonZero && (!nextIv.hasRange || (nextIv.lo <= 0LL && nextIv.hi >= 0LL))) {
                                    vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*s).line, (*s).col,
                                            "%s:%u:%u: proof error [PROOF]: compound assignment may produce 0 for #nonzero '%.*s'\n",
                                            (*(*mc).file).filename, (*s).line, (*s).col,
                                            (i32) (*mc).slots[idx].name.len, (*mc).slots[idx].name.data);
                                    (*mc).hadError = true;
                                }
                            }
                        }
                        if ((*s).as.assign.op == VEX_TOK_ASSIGN) {
                            (*st).ival[idx] = rv;
                        } else if ((*s).as.assign.op == VEX_TOK_PLUS_ASSIGN && (*st).ival[idx].hasRange && rv.hasRange &&
                                   (*st).ival[idx].lo > LLONG_MIN / 2 && (*st).ival[idx].hi < LLONG_MAX / 2 &&
                                   rv.lo > LLONG_MIN / 2 && rv.hi < LLONG_MAX / 2) {
                            (*st).ival[idx] = VexDoctor_intervalRange((*st).ival[idx].lo + rv.lo,
                                                                      (*st).ival[idx].hi + rv.hi);
                        } else if ((*s).as.assign.op == VEX_TOK_MINUS_ASSIGN && (*st).ival[idx].hasRange && rv.hasRange &&
                                   (*st).ival[idx].lo > LLONG_MIN / 2 && (*st).ival[idx].hi < LLONG_MAX / 2 &&
                                   rv.lo > LLONG_MIN / 2 && rv.hi < LLONG_MAX / 2) {
                            (*st).ival[idx] = VexDoctor_intervalRange((*st).ival[idx].lo - rv.hi,
                                                                      (*st).ival[idx].hi - rv.lo);
                        } else {
                            (*st).ival[idx] = VexDoctor_intervalUnknown();
                        }
                        if ((*mc).slots[idx].isUnsigned || (*mc).slots[idx].isAbsolute) {
                            i64 minLo = ((*mc).slots[idx].isAbsolute && (*mc).slots[idx].isNonZero) ? 1LL : 0LL;
                            if (!(*st).ival[idx].hasRange || (*st).ival[idx].hi < minLo) {
                                (*st).ival[idx] = VexDoctor_intervalRange(minLo, (*mc).slots[idx].typeHi);
                            } else if ((*st).ival[idx].lo < minLo) {
                                (*st).ival[idx].lo = minLo;
                            }
                        }
                        if ((*mc).slots[idx].isNonZero || rhsNz || ((*st).ival[idx].hasRange && ((*st).ival[idx].lo > 0LL || (*st).ival[idx].hi < 0LL))) {
                            (*st).nonZero[idx] = 1u;
                        }
                        if ((*s).as.assign.op == VEX_TOK_ASSIGN) {
                            bytes lenTgt = VexDoctor_resolveLenTarget(mc, (*s).as.assign.value);
                            if (lenTgt != (bytes) -1) {
                                VexDoctor_addRel(st, (u16) idx, (u16) lenTgt, 0LL, VEX_REL_EQ_LEN);
                            }
                            VexDoctor_recordLenMinusConstRel(mc, st, idx, (*s).as.assign.value);
                            VexDoctor_recordTernaryMinRels(mc, st, idx, (*s).as.assign.value);
                            bytes dArr = 0u;
                            i64 dScale = 0LL;
                            if (VexDoctor_extractDivLen(mc, st, (*s).as.assign.value, &dArr, &dScale)) {
                                VexDoctor_addDivLen(st, (u16) idx, (u16) dArr, dScale, false);
                            }
                            bytes aBase = 0u;
                            i64 aScale = 0LL;
                            i64 aOff = 0LL;
                            if (VexDoctor_extractScaledLinear(mc, st, (*s).as.assign.value, &aBase, &aScale, &aOff) &&
                                aBase != idx && aScale >= 1LL) {
                                VexDoctor_addAffine(st, (u16) idx, (u16) aBase, aScale, aOff);
                            }
                        }
                    }
                    if (((*mc).slots[idx].isSlice || (*mc).slots[idx].isString || (*mc).slots[idx].isLocalArray) &&
                        (*s).as.assign.op == VEX_TOK_ASSIGN) {
                        (*st).sliceLen[idx] = VexDoctor_inferSliceLen(mc, st, (*s).as.assign.value);
                        VexDoctor_recordSliceAllocRels(mc, st, idx, (*s).as.assign.value);
                    }
                    bool isSelfAssign = (*s).as.assign.value &&
                                        (*(*s).as.assign.value).kind == VEX_EXPR_IDENT &&
                                        VexDoctor_findSlot(mc, (*(*s).as.assign.value).as.lit, false) == idx;
                    if ((*s).as.assign.op == VEX_TOK_ASSIGN && !isSelfAssign &&
                        !(*mc).slots[idx].isParam && !(*mc).slots[idx].isSelfField && (*st).escaped[idx] == 0u) {
                        bool liveOwned = (*st).ownsHandle[idx] != 0u &&
                                         (*st).live[idx] == VEX_LIVENESS_ALIVE &&
                                         (*st).nullSt[idx] != VEX_NULL_DEFINITELY_NULL;
                        bool liveClose = (*mc).slots[idx].isCloseable &&
                                         ((*st).closeSt[idx] == VEX_CLOSE_OPEN ||
                                          (*st).closeSt[idx] == VEX_CLOSE_MAYBE_CLOSED) &&
                                         (*st).nullSt[idx] != VEX_NULL_DEFINITELY_NULL;
                        if ((liveOwned || liveClose) && !VexDoctor_hasOtherLiveMustAlias(mc, st, idx)) {
                            if (emitDiag) {
                                vex_err_leak_overwrite_cannot_overwrite_sole_live_owner(
                                    (*(*mc).file).filename, (u32)((*s).line), (u32)((*s).col),
                                    VexStr_fromParts((*mc).slots[idx].name.data, (bytes)((i32) (*mc).slots[idx].name.len)));
                                (*mc).hadError = true;
                            }
                        }
                    }
                    (*st).live[idx] = VEX_LIVENESS_ALIVE;
                    (*st).deconLine[idx] = 0u;
                    (*st).nullSt[idx] = VexDoctor_evalExprNull(mc, st, (*s).as.assign.value);
                    if (!isSelfAssign) {
                        VexDoctor_aliasClearRow((*st).aliasBits, (*st).aliasWords, idx);
                        VexDoctor_aliasSetBit((*st).aliasBits, (*st).aliasWords, idx, idx);
                        VexDoctor_mustAliasDetach((*st).mustAliasBits, (*st).aliasWords, (*mc).slotCount, idx);
                    }
                    if ((*s).as.assign.value && (*(*s).as.assign.value).kind == VEX_EXPR_NULL) {
                        (*st).ownsHandle[idx] = 0u;
                        if ((*mc).slots[idx].isCloseable) {
                            (*st).closeSt[idx] = VEX_CLOSE_CLOSED;
                        }
                    } else if (VexDoctor_exprIsOwningAlloc(mc, idx, (*s).as.assign.value)) {
                        (*st).ownsHandle[idx] = 1u;
                        (*st).escaped[idx] = 0u;
                        if ((*mc).slots[idx].isCloseable) {
                            (*st).closeSt[idx] = VEX_CLOSE_OPEN;
                        }
                    } else if (!isSelfAssign) {
                        (*st).ownsHandle[idx] = 0u;
                    }
                    if ((*s).as.assign.value && (*(*s).as.assign.value).kind == VEX_EXPR_IDENT) {
                        bytes src = VexDoctor_findSlot(mc, (*(*s).as.assign.value).as.lit, false);
                        if (src != (bytes) -1 && src != idx) {
                            bool lhsIsMaybe = !(*mc).slots[idx].isSlice &&
                                              (VexStr_equalsC((*mc).slots[idx].typeName, "maybe") ||
                                               VexStr_equalsC((*mc).slots[idx].typeName, "Maybe"));
                            if (emitDiag && !lhsIsMaybe &&
                                (*mc).slots[idx].isHandle && !(*mc).slots[idx].isSlice &&
                                (*mc).slots[src].isHandle && !(*mc).slots[src].isSlice &&
                                (*st).nullSt[src] == VEX_NULL_DEFINITELY_NULL) {
                                vex_err_null_copy_provably_null_handle(
                                    (*(*mc).file).filename, (u32)((*s).line), (u32)((*s).col),
                                    VexStr_fromParts((*mc).slots[src].name.data, (bytes)((i32) (*mc).slots[src].name.len)),
                                    VexStr_fromParts((*mc).slots[idx].name.data, (bytes)((i32) (*mc).slots[idx].name.len)));
                                (*mc).hadError = true;
                            }
                            bool lhsIsOwnedWrapper = !(*mc).slots[idx].isSlice &&
                                                     (VexStr_equalsC((*mc).slots[idx].typeName, "virtual") ||
                                                      VexStr_equalsC((*mc).slots[idx].typeName, "Virtual") ||
                                                      VexStr_equalsC((*mc).slots[idx].typeName, "paged") ||
                                                      VexStr_equalsC((*mc).slots[idx].typeName, "Paged") ||
                                                      VexStr_equalsC((*mc).slots[idx].typeName, "mail") ||
                                                      VexStr_equalsC((*mc).slots[idx].typeName, "Mail") ||
                                                      VexStr_equalsC((*mc).slots[idx].typeName, "secure") ||
                                                      VexStr_equalsC((*mc).slots[idx].typeName, "Secure") ||
                                                      VexStr_equalsC((*mc).slots[idx].typeName, "transient") ||
                                                      VexStr_equalsC((*mc).slots[idx].typeName, "Transient"));
                            readonly VexFile *srcCls = (!(*mc).slots[src].isSlice && (*mc).slots[src].typeName.len > 0u)
                                                           ? vex_overseer_find_class((*mc).ov, (*mc).slots[src].typeName)
                                                           : nullptr;
                            bool unwrappingPrim = srcCls && (*srcCls).isPrimitive &&
                                                  (*srcCls).primitiveFieldCount == 1u &&
                                                  !VexStr_equals((*mc).slots[src].typeName, (*mc).slots[idx].typeName);
                            if (!lhsIsOwnedWrapper && !unwrappingPrim) {
                                VexDoctor_aliasCopyRow((*st).aliasBits, (*st).aliasWords, idx, src);
                                VexDoctor_mustAliasJoinEq((*st).mustAliasBits, (*st).aliasWords, (*mc).slotCount, idx, src);
                                (*st).ownsHandle[idx] = (*st).ownsHandle[src];
                                (*st).escaped[idx] = (*st).escaped[src];
                                (*st).live[idx] = (*st).live[src];
                                (*st).deconLine[idx] = (*st).deconLine[src];
                                if ((*mc).slots[idx].isSlice && (*mc).slots[src].isSlice) {
                                    (*st).sliceLen[idx] = (*st).sliceLen[src];
                                }
                                if (!(*mc).slots[idx].isSlice && VexStr_equalsC((*mc).slots[idx].typeName, "range")) {
                                    (*st).rangeStart[idx] = (*st).rangeStart[src];
                                    (*st).rangeEnd[idx] = (*st).rangeEnd[src];
                                }
                            }
                        }
                    }
                }
            } else if (tgt && (*tgt).kind == VEX_EXPR_MEMBER &&
                       (*tgt).as.member.object && (*(*tgt).as.member.object).kind == VEX_EXPR_SELF) {
                bytes idx = VexDoctor_findSlot(mc, (*tgt).as.member.field, true);
                if (idx != (bytes) -1) {
                    VexDoctor_invalidateSlot(st, idx);
                    (*st).live[idx] = VEX_LIVENESS_ALIVE;
                    (*st).deconLine[idx] = 0u;
                    (*st).nullSt[idx] = VexDoctor_evalExprNull(mc, st, (*s).as.assign.value);
                    if ((*mc).slots[idx].isInt) {
                        VexInterval rv = VexDoctor_evalInterval(mc, st, (*s).as.assign.value);
                        (*st).ival[idx] = ((*s).as.assign.op == VEX_TOK_ASSIGN) ? rv : VexDoctor_intervalUnknown();
                        if ((*st).ival[idx].hasRange && ((*st).ival[idx].lo > 0LL || (*st).ival[idx].hi < 0LL)) {
                            (*st).nonZero[idx] = 1u;
                        }
                    }
                    if (emitDiag) {
                        VexStr trName;
                        memset(&trName, 0, sizeof(trName));
                        if (VexDoctor_exprHasTransientSlot(mc, (*s).as.assign.value, &trName)) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*s).line, (*s).col,
                                              "%s:%u:%u: error: [TRANSIENT-ESCAPE]: transient<T> value '%.*s' cannot escape into object field '%.*s'\n",
                                              (*(*mc).file).filename, (*s).line, (*s).col,
                                              (i32) trName.len, trName.data,
                                              (i32) (*tgt).as.member.field.len, (*tgt).as.member.field.data);
                            (*mc).hadError = true;
                        }
                        VexStr secName;
                        memset(&secName, 0, sizeof(secName));
                        if (!(*mc).slots[idx].isSecure && VexDoctor_exprHasSecureSlot(mc, (*s).as.assign.value, &secName)) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*s).line, (*s).col,
                                              "%s:%u:%u: error: [SECURE-LEAK]: secure<T> value '%.*s' cannot be stored into non-secure field '%.*s'\n",
                                              (*(*mc).file).filename, (*s).line, (*s).col,
                                              (i32) secName.len, secName.data,
                                              (i32) (*tgt).as.member.field.len, (*tgt).as.member.field.data);
                            (*mc).hadError = true;
                        }
                    }
                }
            } else if (tgt && ((*tgt).kind == VEX_EXPR_INDEX || (*tgt).kind == VEX_EXPR_MEMBER)) {
                if (emitDiag && (*tgt).kind == VEX_EXPR_MEMBER) {
                    VexStr trName;
                    memset(&trName, 0, sizeof(trName));
                    if (VexDoctor_exprHasTransientSlot(mc, (*s).as.assign.value, &trName)) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*s).line, (*s).col,
                                          "%s:%u:%u: error: [TRANSIENT-ESCAPE]: transient<T> value '%.*s' cannot escape into object field '%.*s'\n",
                                          (*(*mc).file).filename, (*s).line, (*s).col,
                                          (i32) trName.len, trName.data,
                                          (i32) (*tgt).as.member.field.len, (*tgt).as.member.field.data);
                        (*mc).hadError = true;
                    }
                    VexStr secName;
                    memset(&secName, 0, sizeof(secName));
                    if (VexDoctor_exprHasSecureSlot(mc, (*s).as.assign.value, &secName)) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*s).line, (*s).col,
                                          "%s:%u:%u: error: [SECURE-LEAK]: secure<T> value '%.*s' cannot be stored into non-secure field '%.*s'\n",
                                          (*(*mc).file).filename, (*s).line, (*s).col,
                                          (i32) secName.len, secName.data,
                                          (i32) (*tgt).as.member.field.len, (*tgt).as.member.field.data);
                        (*mc).hadError = true;
                    }
                }
                VexDoctor_checkExprUse(mc, st, tgt, emitDiag);
                VexDoctor_markExprReads(mc, st, tgt, false);
            }
            break;
        }

        case VEX_STMT_DECONSTRUCT: {
            readonly VexExpr *tgt = (*s).as.decon.target;
            readonly VexExpr *repl = (*s).as.decon.replacement;
            bool isNullSafe = (*s).as.decon.isNullSafe;
            if (repl) {
                VexDoctor_checkExprUse(mc, st, repl, emitDiag);
                VexDoctor_markExprReads(mc, st, repl, false);
            }
            if (tgt && (*tgt).kind == VEX_EXPR_IDENT) {
                bytes idx = VexDoctor_findSlot(mc, (*tgt).as.lit, false);
                if (idx != (bytes) -1) {
                    if ((*st).nullSt[idx] == VEX_NULL_DEFINITELY_NULL && !isNullSafe) {
                        if (emitDiag) {
                            vex_err_null_cannot_deconstruct_provably_null_handle((*(*mc).file).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*tgt).as.lit.data, (bytes)((i32) (*tgt).as.lit.len)));
                            (*mc).hadError = true;
                        }
                    } else if (((*st).live[idx] == VEX_LIVENESS_DECONSTRUCTED ||
                                (*st).live[idx] == VEX_LIVENESS_MAYBE_DEAD) && !isNullSafe) {
                        if (emitDiag) {
                            vex_err_double_free_was_already_deconstructed_line((*(*mc).file).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*tgt).as.lit.data, (bytes)((i32) (*tgt).as.lit.len)), (u32)((*st).deconLine[idx]));
                            (*mc).hadError = true;
                        }
                    } else if (repl) {
                        (*st).live[idx] = VEX_LIVENESS_ALIVE;
                        (*st).deconLine[idx] = 0u;
                        (*st).nullSt[idx] = VexDoctor_evalExprNull(mc, st, repl);
                    } else {
                        bytes words = (*st).aliasWords;
                        u64 freedStack[4];
                        u64 *freedSites = freedStack;
                        if (words > 4u) {
                            freedSites = (u64*) VexCompilerArena_alloc((*mc).arena, words * sizeof(u64));
                        }
                        if (words > 0u && (*st).aliasBits) {
                            memcpy(freedSites, &(*st).aliasBits[idx * words], words * sizeof(u64));
                            bool anyBit = false;
                            for (bytes w = 0u; w < words; w++) {
                                if (freedSites[w] != 0ULL) {
                                    anyBit = true;
                                    break;
                                }
                            }
                            if (!anyBit) {
                                VexDoctor_aliasSetBit(freedSites, words, 0u, idx);
                            }
                        }
                        if (emitDiag) {
                            (*mc).slots[idx].everDeconstructed = true;
                        }
                        (*st).live[idx] = VEX_LIVENESS_DECONSTRUCTED;
                        (*st).escaped[idx] = 1u;
                        (*st).ownsHandle[idx] = 0u;
                        (*st).deconLine[idx] = (*s).line;
                        if ((*mc).slots[idx].isTransient && (*st).burned) {
                            (*st).burned[idx] = 1u;
                        }
                        for (bytes k = 0u; k < (*mc).slotCount; k++) {
                            if (k != idx && VexDoctor_aliasIntersects((*st).aliasBits, words, k, freedSites)) {
                                bool mustAlias = VexDoctor_aliasIsSubset((*st).aliasBits, words, k, freedSites);
                                if (emitDiag) {
                                    (*mc).slots[k].everDeconstructed = true;
                                }
                                (*st).live[k] = mustAlias
                                                    ? VEX_LIVENESS_DECONSTRUCTED
                                                    : VEX_LIVENESS_MAYBE_DEAD;
                                if (mustAlias) {
                                    (*st).ownsHandle[k] = 0u;
                                    (*st).escaped[k] = 1u;
                                }
                                if ((*st).deconLine[k] == 0u) {
                                    (*st).deconLine[k] = (*s).line;
                                }
                            }
                        }
                    }
                }
            } else if (tgt && (*tgt).kind == VEX_EXPR_MEMBER &&
                       (*tgt).as.member.object && (*(*tgt).as.member.object).kind == VEX_EXPR_SELF) {
                bytes idx = VexDoctor_findSlot(mc, (*tgt).as.member.field, true);
                if (idx != (bytes) -1) {
                    if (((*st).live[idx] == VEX_LIVENESS_DECONSTRUCTED ||
                         (*st).live[idx] == VEX_LIVENESS_MAYBE_DEAD) && !isNullSafe) {
                        if (emitDiag) {
                            vex_err_double_free_self_was_already_deconstructed_line((*(*mc).file).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*tgt).as.member.field.data, (bytes)((i32) (*tgt).as.member.field.len)), (u32)((*st).deconLine[idx]));
                            (*mc).hadError = true;
                        }
                    } else if (repl) {
                        (*st).live[idx] = VEX_LIVENESS_ALIVE;
                        (*st).deconLine[idx] = 0u;
                        (*st).nullSt[idx] = VexDoctor_evalExprNull(mc, st, repl);
                        if ((*repl).kind == VEX_EXPR_IDENT) {
                            bytes ridx = VexDoctor_findSlot(mc, (*repl).as.lit, false);
                            if (ridx != (bytes) -1) {
                                (*st).escaped[ridx] = 1u;
                                (*st).ownsHandle[ridx] = 0u;
                            }
                        }
                    } else if (!isNullSafe) {
                        (*st).live[idx] = VEX_LIVENESS_DECONSTRUCTED;
                        (*st).deconLine[idx] = (*s).line;
                    }
                }
            }
            break;
        }

        case VEX_STMT_FOR_C:
            for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                VexDoctor_checkExprUse(mc, st, (*s).as.forC.inits[k].init, emitDiag);
                VexDoctor_markExprReads(mc, st, (*s).as.forC.inits[k].init, false);
                bytes idx = VexDoctor_findSlot(mc, (*s).as.forC.inits[k].varName, false);
                if (idx != (bytes) -1) {
                    (*st).live[idx] = VEX_LIVENESS_ALIVE;
                    (*st).nullSt[idx] = VEX_NULL_NON_NULL;
                    (*st).ownsHandle[idx] = 0u;
                    VexDoctor_aliasClearRow((*st).aliasBits, (*st).aliasWords, idx);
                    VexDoctor_aliasSetBit((*st).aliasBits, (*st).aliasWords, idx, idx);
                    VexDoctor_mustAliasDetach((*st).mustAliasBits, (*st).aliasWords, (*mc).slotCount, idx);
                    VexDoctor_invalidateSlot(st, idx);
                    if ((*mc).slots[idx].isInt) {
                        (*st).ival[idx] = (*s).as.forC.inits[k].init
                                              ? VexDoctor_evalInterval(mc, st, (*s).as.forC.inits[k].init)
                                              : VexDoctor_intervalExact(0LL);
                        if ((*st).ival[idx].hasRange && ((*st).ival[idx].lo > 0LL || (*st).ival[idx].hi < 0LL)) {
                            (*st).nonZero[idx] = 1u;
                        }
                        if ((*s).as.forC.inits[k].init) {
                            bytes lenTgt = VexDoctor_resolveLenTarget(mc, (*s).as.forC.inits[k].init);
                            if (lenTgt != (bytes) -1) {
                                VexDoctor_addRel(st, (u16) idx, (u16) lenTgt, 0LL, VEX_REL_EQ_LEN);
                            }
                        }
                    }
                }
            }
            break;

        case VEX_STMT_FOR_IN: {
            VexDoctor_checkExprUse(mc, st, (*s).as.forIn.iterable, emitDiag);
            VexDoctor_markExprReads(mc, st, (*s).as.forIn.iterable, false);
            bytes idx = VexDoctor_findSlot(mc, (*s).as.forIn.varName, false);
            if (idx != (bytes) -1) {
                (*st).live[idx] = VEX_LIVENESS_ALIVE;
                (*st).nullSt[idx] = VEX_NULL_NON_NULL;
                VexDoctor_aliasClearRow((*st).aliasBits, (*st).aliasWords, idx);
                VexDoctor_aliasSetBit((*st).aliasBits, (*st).aliasWords, idx, idx);
                VexDoctor_invalidateSlot(st, idx);
                if ((*mc).slots[idx].isInt) {
                    (*st).ival[idx] = VexDoctor_intervalUnknown();
                    readonly VexExpr *it = (*s).as.forIn.iterable;
                    if (it && (*it).kind == VEX_EXPR_CALL && (*it).as.call.callee &&
                        (*(*it).as.call.callee).kind == VEX_EXPR_MEMBER &&
                        (*(*it).as.call.callee).as.member.object &&
                        (*(*(*it).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT &&
                        VexStr_equalsC((*(*(*it).as.call.callee).as.member.object).as.lit, "Range") &&
                        VexStr_equalsC((*(*it).as.call.callee).as.member.field, "of") &&
                        (*it).as.call.argCount == 2u) {
                        VexInterval loIv = VexDoctor_evalInterval(mc, st, (*it).as.call.args[0]);
                        VexInterval hiIv = VexDoctor_evalInterval(mc, st, (*it).as.call.args[1]);
                        i64 rLo = loIv.hasRange ? loIv.lo : (*mc).slots[idx].typeLo;
                        i64 rHi = (hiIv.hasRange && hiIv.hi > LLONG_MIN) ? (hiIv.hi - 1LL) : (*mc).slots[idx].typeHi;
                        if (rLo <= rHi) {
                            (*st).ival[idx] = VexDoctor_intervalRange(rLo, rHi);
                            if (rLo > 0LL || rHi < 0LL) {
                                (*st).nonZero[idx] = 1u;
                            }
                        }
                        bytes lenTgt = VexDoctor_resolveLenTarget(mc, (*it).as.call.args[1]);
                        if (lenTgt != (bytes) -1) {
                            VexDoctor_addRel(st, (u16) idx, (u16) lenTgt, 0LL, VEX_REL_LT_LEN);
                        }
                    } else if (it && (*it).kind == VEX_EXPR_MEMBER &&
                               VexStr_equalsC((*it).as.member.field, "range")) {
                        bytes objSlot = VexDoctor_resolveSliceSlot(mc, (*it).as.member.object);
                        i64 rLo = 0LL;
                        i64 rHi = (*mc).slots[idx].typeHi;
                        if (objSlot != (bytes) -1) {
                            if ((*st).sliceLen[objSlot].hasRange && (*st).sliceLen[objSlot].hi > LLONG_MIN) {
                                rHi = (*st).sliceLen[objSlot].hi - 1LL;
                            }
                            VexDoctor_addRel(st, (u16) idx, (u16) objSlot, 0LL, VEX_REL_LT_LEN);
                        }
                        if (rLo <= rHi) {
                            (*st).ival[idx] = VexDoctor_intervalRange(rLo, rHi);
                        }
                    } else if (it && (*it).kind == VEX_EXPR_VIEW_LIT &&
                               (*it).as.viewLit.itemCount == 2u &&
                               (*it).as.viewLit.items[0] &&
                               (((*(*it).as.viewLit.items[0]).kind == VEX_EXPR_MEMBER &&
                                 VexStr_equalsC((*(*it).as.viewLit.items[0]).as.member.field, "range")) ||
                                ((*(*it).as.viewLit.items[0]).kind == VEX_EXPR_IDENT &&
                                 VexDoctor_findSlot(mc, (*(*it).as.viewLit.items[0]).as.lit, false) != (bytes) -1 &&
                                 !(*mc).slots[VexDoctor_findSlot(mc, (*(*it).as.viewLit.items[0]).as.lit, false)].isSlice &&
                                 VexStr_equalsC((*mc).slots[VexDoctor_findSlot(mc, (*(*it).as.viewLit.items[0]).as.lit, false)].typeName, "range")))) {
                        readonly VexExpr *rBaseE = (*it).as.viewLit.items[0];
                        readonly VexExpr *rStepE = (*it).as.viewLit.items[1];
                        VexInterval stepIv = VexDoctor_evalInterval(mc, st, rStepE);
                        if ((*rBaseE).kind == VEX_EXPR_MEMBER) {
                            bytes objSlot = VexDoctor_resolveSliceSlot(mc, (*rBaseE).as.member.object);
                            if (stepIv.hasRange && stepIv.lo > 0LL) {
                                i64 rLo = 0LL;
                                i64 rHi = (*mc).slots[idx].typeHi;
                                if (objSlot != (bytes) -1) {
                                    if ((*st).sliceLen[objSlot].hasRange && (*st).sliceLen[objSlot].hi > LLONG_MIN) {
                                        rHi = (*st).sliceLen[objSlot].hi - 1LL;
                                    }
                                    VexDoctor_addRel(st, (u16) idx, (u16) objSlot, 0LL, VEX_REL_LT_LEN);
                                }
                                if (rLo <= rHi) {
                                    (*st).ival[idx] = VexDoctor_intervalRange(rLo, rHi);
                                }
                            }
                        } else {
                            bytes rSlot = VexDoctor_findSlot(mc, (*rBaseE).as.lit, false);
                            VexInterval loIv = (*st).rangeStart[rSlot];
                            VexInterval hiIv = (*st).rangeEnd[rSlot];
                            if (stepIv.hasRange && stepIv.lo > 0LL) {
                                i64 rLo = loIv.hasRange ? loIv.lo : (*mc).slots[idx].typeLo;
                                i64 rHi = (hiIv.hasRange && hiIv.hi > LLONG_MIN) ? (hiIv.hi - 1LL) : (*mc).slots[idx].typeHi;
                                if (rLo <= rHi) {
                                    (*st).ival[idx] = VexDoctor_intervalRange(rLo, rHi);
                                    if (rLo > 0LL || rHi < 0LL) {
                                        (*st).nonZero[idx] = 1u;
                                    }
                                }
                            }
                        }
                    } else if (it && (((*it).kind == VEX_EXPR_SLICE && (*it).as.slice.object &&
                                       (*(*it).as.slice.object).kind == VEX_EXPR_IDENT &&
                                       VexDoctor_findSlot(mc, (*(*it).as.slice.object).as.lit, false) == (bytes) -1 &&
                                       vex_prim_is_int((*(*it).as.slice.object).as.lit)) ||
                                      ((*it).kind == VEX_EXPR_VIEW_LIT &&
                                       ((*it).as.viewLit.itemCount == 2u || (*it).as.viewLit.itemCount == 3u)))) {
                        readonly VexExpr *rStartE = (*it).kind == VEX_EXPR_SLICE ? (*it).as.slice.start : (*it).as.viewLit.items[0];
                        readonly VexExpr *rEndE = (*it).kind == VEX_EXPR_SLICE ? (*it).as.slice.end : (*it).as.viewLit.items[1];
                        readonly VexExpr *rStepE = (*it).kind == VEX_EXPR_SLICE
                                                       ? (*it).as.slice.step
                                                       : ((*it).as.viewLit.itemCount == 3u ? (*it).as.viewLit.items[2] : nullptr);
                        VexInterval loIv = VexDoctor_evalInterval(mc, st, rStartE);
                        VexInterval hiIv = VexDoctor_evalInterval(mc, st, rEndE);
                        VexInterval stepIv = rStepE
                                                 ? VexDoctor_evalInterval(mc, st, rStepE)
                                                 : VexDoctor_intervalExact(1LL);
                        if (stepIv.hasRange && stepIv.lo > 0LL) {
                            i64 rLo = loIv.hasRange ? loIv.lo : (*mc).slots[idx].typeLo;
                            i64 rHi = (hiIv.hasRange && hiIv.hi > LLONG_MIN) ? (hiIv.hi - 1LL) : (*mc).slots[idx].typeHi;
                            if (rLo <= rHi) {
                                (*st).ival[idx] = VexDoctor_intervalRange(rLo, rHi);
                                if (rLo > 0LL || rHi < 0LL) {
                                    (*st).nonZero[idx] = 1u;
                                }
                            }
                            bytes lenTgt = VexDoctor_resolveLenTarget(mc, rEndE);
                            if (lenTgt != (bytes) -1) {
                                VexDoctor_addRel(st, (u16) idx, (u16) lenTgt, 0LL, VEX_REL_LT_LEN);
                            }
                        } else if (stepIv.hasRange && stepIv.hi < 0LL) {
                            i64 rLo = (hiIv.hasRange && hiIv.lo < LLONG_MAX) ? (hiIv.lo + 1LL) : (*mc).slots[idx].typeLo;
                            i64 rHi = loIv.hasRange ? loIv.hi : (*mc).slots[idx].typeHi;
                            if (rLo <= rHi) {
                                (*st).ival[idx] = VexDoctor_intervalRange(rLo, rHi);
                                if (rLo > 0LL || rHi < 0LL) {
                                    (*st).nonZero[idx] = 1u;
                                }
                            }
                        }
                    } else if (it && (*it).kind == VEX_EXPR_IDENT) {
                        bytes rSlot = VexDoctor_findSlot(mc, (*it).as.lit, false);
                        if (rSlot != (bytes) -1 && !(*mc).slots[rSlot].isSlice &&
                            VexStr_equalsC((*mc).slots[rSlot].typeName, "range")) {
                            VexInterval loIv = (*st).rangeStart[rSlot];
                            VexInterval hiIv = (*st).rangeEnd[rSlot];
                            i64 rLo = loIv.hasRange ? loIv.lo : (*mc).slots[idx].typeLo;
                            i64 rHi = (hiIv.hasRange && hiIv.hi > LLONG_MIN) ? (hiIv.hi - 1LL) : (*mc).slots[idx].typeHi;
                            if (rLo <= rHi) {
                                (*st).ival[idx] = VexDoctor_intervalRange(rLo, rHi);
                                if (rLo > 0LL || rHi < 0LL) {
                                    (*st).nonZero[idx] = 1u;
                                }
                            }
                        }
                    }
                }
            }
            break;
        }

        case VEX_STMT_RETURN:
            if (emitDiag && (*s).as.ret.value) {
                VexDoctor_checkSyncReentrantExpr(mc, (*s).as.ret.value);
                VexStr retTy = (*(*mc).method).returnType;
                readonly VexFile *retCls = (!VexStr_equalsC(retTy, "array") && (*mc).ov)
                                               ? vex_overseer_find_class((*mc).ov, retTy)
                                               : nullptr;
                bool retIsClassBorrow = retCls && !(*retCls).isPrimitive && !(*retCls).isScalar;
                if (((*(*mc).method).returnIsSlice || retIsClassBorrow) &&
                    VexDoctor_exprBorrowsLocal(mc, st, (*s).as.ret.value)) {
                    vex_err_life_escape_borrowed_view_escapes((*(*mc).file).filename, (u32)((*s).line), (u32)((*s).col));
                    (*mc).hadError = true;
                }
                VexStr trName;
                memset(&trName, 0, sizeof(trName));
                if (VexDoctor_exprHasTransientSlot(mc, (*s).as.ret.value, &trName)) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*s).line, (*s).col,
                                      "%s:%u:%u: error: [TRANSIENT-ESCAPE]: transient<T> value '%.*s' cannot escape by return\n",
                                      (*(*mc).file).filename, (*s).line, (*s).col,
                                      (i32) trName.len, trName.data);
                    (*mc).hadError = true;
                }
                VexStr secName;
                memset(&secName, 0, sizeof(secName));
                if (VexDoctor_exprHasSecureSlot(mc, (*s).as.ret.value, &secName)) {
                    VexStr rty = (*(*mc).method).returnType;
                    if (!VexStr_equalsC(rty, "secure") && !VexStr_equalsC(rty, "Secure")) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*s).line, (*s).col,
                                          "%s:%u:%u: error: [SECURE-LEAK]: secure<T> value '%.*s' cannot be returned as non-secure type '%.*s'\n",
                                          (*(*mc).file).filename, (*s).line, (*s).col,
                                          (i32) secName.len, secName.data,
                                          (i32) rty.len, rty.data);
                        (*mc).hadError = true;
                    }
                }
                if ((*(*mc).method).isAbsolute || (*(*mc).method).isNonZero) {
                    i64 retLo = 0LL;
                    i64 retHi = 0LL;
                    bool retIsInt = !(*(*mc).method).returnIsSlice &&
                                    Primitive_intBounds(retTy, &retLo, &retHi);
                    if (retIsInt) {
                        VexDoctor_checkIntRefinement(mc, st,
                                                     (*(*mc).method).isAbsolute,
                                                     (*(*mc).method).isNonZero,
                                                     (*(*mc).method).name,
                                                     (*s).as.ret.value,
                                                     (*s).line, (*s).col);
                    }
                }
                if ((*(*mc).method).isNotNull) {
                    VexNullState retNs = VexDoctor_evalExprNull(mc, st, (*s).as.ret.value);
                    if (retNs != VEX_NULL_NON_NULL) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*s).line, (*s).col,
                                          "%s:%u:%u: error: [NULL]: cannot prove return value is non-null for #notnull method '%.*s'\n",
                                          (*(*mc).file).filename, (*s).line, (*s).col,
                                          (i32) (*(*mc).method).name.len, (*(*mc).method).name.data);
                        (*mc).hadError = true;
                    }
                }
            }
            VexDoctor_checkExprUse(mc, st, (*s).as.ret.value, emitDiag);
            VexDoctor_markExprReads(mc, st, (*s).as.ret.value, true);
            if (emitDiag) {
                VexDoctor_checkLeaksAtExit(mc, st);
            }
            break;

        case VEX_STMT_EXPR:
            if (emitDiag) {
                VexDoctor_checkSyncReentrantExpr(mc, (*s).as.exprStmt.expr);
            }
            VexDoctor_checkExprUse(mc, st, (*s).as.exprStmt.expr, emitDiag);
            VexDoctor_markExprReads(mc, st, (*s).as.exprStmt.expr, false);
            VexDoctor_applyCloseExpr(mc, st, (*s).as.exprStmt.expr, emitDiag);
            if ((*s).as.exprStmt.expr) {
                readonly VexExpr *incOp = nullptr;
                VexTokenKind incTok = VEX_TOK_EOF;
                if ((*(*s).as.exprStmt.expr).kind == VEX_EXPR_POSTFIX) {
                    incOp = (*(*s).as.exprStmt.expr).as.postfix.operand;
                    incTok = (*(*s).as.exprStmt.expr).as.postfix.op;
                } else if ((*(*s).as.exprStmt.expr).kind == VEX_EXPR_UNARY &&
                           ((*(*s).as.exprStmt.expr).as.unary.op == VEX_TOK_PLUS_PLUS ||
                            (*(*s).as.exprStmt.expr).as.unary.op == VEX_TOK_MINUS_MINUS)) {
                    incOp = (*(*s).as.exprStmt.expr).as.unary.operand;
                    incTok = (*(*s).as.exprStmt.expr).as.unary.op;
                }
                if (incOp && (*incOp).kind == VEX_EXPR_IDENT) {
                    bytes idx = VexDoctor_findSlot(mc, (*incOp).as.lit, false);
                    if (idx != (bytes) -1 && (*mc).slots[idx].isInt) {
                        (*st).paramModified[idx] = 1u;
                        VexRelFact savedUpper[16];
                        u32 savedUpperCount = 0u;
                        if (incTok == VEX_TOK_MINUS_MINUS && VexDoctor_isProvenGeOne(mc, st, idx)) {
                            for (u32 ri = 0u; ri < (*st).relCount && savedUpperCount < 16u; ri++) {
                                VexRelFact rf = (*st).rels[ri];
                                if ((bytes) rf.lhsSlot == idx &&
                                    (rf.kind == VEX_REL_EQ_LEN || rf.kind == VEX_REL_LE_LEN || rf.kind == VEX_REL_LT_LEN)) {
                                    savedUpper[savedUpperCount] = rf;
                                    if (rf.kind == VEX_REL_EQ_LEN || rf.kind == VEX_REL_LE_LEN) {
                                        savedUpper[savedUpperCount].kind = VEX_REL_LT_LEN;
                                    }
                                    savedUpperCount = savedUpperCount + 1u;
                                }
                            }
                        }
                        VexDoctor_invalidateSlot(st, idx);
                        for (u32 si = 0u; si < savedUpperCount; si++) {
                            VexDoctor_addRel(st, savedUpper[si].lhsSlot, savedUpper[si].rhsSlot,
                                             savedUpper[si].offset, savedUpper[si].kind);
                        }
                        if ((*st).ival[idx].hasRange) {
                            if (incTok == VEX_TOK_PLUS_PLUS && (*st).ival[idx].hi < LLONG_MAX) {
                                (*st).ival[idx].lo = (*st).ival[idx].lo + 1LL;
                                (*st).ival[idx].hi = (*st).ival[idx].hi + 1LL;
                            } else if (incTok == VEX_TOK_MINUS_MINUS && (*st).ival[idx].lo > LLONG_MIN) {
                                (*st).ival[idx].lo = (*st).ival[idx].lo - 1LL;
                                (*st).ival[idx].hi = (*st).ival[idx].hi - 1LL;
                            }
                            if ((*st).ival[idx].hasRange && ((*st).ival[idx].lo > 0LL || (*st).ival[idx].hi < 0LL)) {
                                (*st).nonZero[idx] = 1u;
                            }
                        }
                    }
                }
            }
            break;

        case VEX_STMT_SWITCH:
            if (emitDiag && (*s).as.switchStmt.expr) {
                VexStr secName;
                memset(&secName, 0, sizeof(secName));
                if (VexDoctor_exprHasSecureSlot(mc, (*s).as.switchStmt.expr, &secName)) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*s).line, (*s).col,
                                      "%s:%u:%u: error: [SECURE-TIMING]: secret-dependent switch on secure<T> variable '%.*s' creates a timing side channel\n",
                                      (*(*mc).file).filename, (*s).line, (*s).col,
                                      (i32) secName.len, secName.data);
                    (*mc).hadError = true;
                }
            }
            VexDoctor_checkExprUse(mc, st, (*s).as.switchStmt.expr, emitDiag);
            VexDoctor_markExprReads(mc, st, (*s).as.switchStmt.expr, false);
            if ((*s).as.switchStmt.bindName.len > 0u) {
                bytes bIdx = VexDoctor_findSlot(mc, (*s).as.switchStmt.bindName, false);
                if (bIdx != (bytes) -1) {
                    VexDoctor_invalidateSlot(st, bIdx);
                    (*st).live[bIdx] = VEX_LIVENESS_ALIVE;
                    (*st).closeSt[bIdx] = VEX_CLOSE_CLOSED;
                    (*st).nullSt[bIdx] = (*s).as.switchStmt.expr
                                             ? VexDoctor_evalExprNull(mc, st, (*s).as.switchStmt.expr)
                                             : VEX_NULL_MAYBE_NULL;
                    if ((*mc).slots[bIdx].isInt) {
                        (*st).ival[bIdx] = VexDoctor_evalInterval(mc, st, (*s).as.switchStmt.expr);
                        (*st).nonZero[bIdx] = VexDoctor_evalExprNonZero(mc, st, (*s).as.switchStmt.expr) ? 1u : 0u;
                    }
                    if ((*mc).slots[bIdx].isSlice || (*mc).slots[bIdx].isString) {
                        (*st).sliceLen[bIdx] = VexDoctor_inferSliceLen(mc, st, (*s).as.switchStmt.expr);
                    }
                }
            }
            for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
                    VexDoctor_checkExprUse(mc, st, (*s).as.switchStmt.cases[c].values[vi], emitDiag);
                    VexDoctor_markExprReads(mc, st, (*s).as.switchStmt.cases[c].values[vi], false);
                }
                if ((*s).as.switchStmt.cases[c].guard) {
                    readonly VexExpr *gexpr = (*s).as.switchStmt.cases[c].guard;
                    if (emitDiag) {
                        VexStr gSecName;
                        memset(&gSecName, 0, sizeof(gSecName));
                        if (VexDoctor_exprHasSecureSlot(mc, gexpr, &gSecName)) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*(*mc).file).filename, (*gexpr).line, (*gexpr).col,
                                              "%s:%u:%u: error: [SECURE-TIMING]: secret-dependent switch guard on secure<T> variable '%.*s' creates a timing side channel\n",
                                              (*(*mc).file).filename, (*gexpr).line, (*gexpr).col,
                                              (i32) gSecName.len, gSecName.data);
                            (*mc).hadError = true;
                        }
                    }
                    VexDoctor_checkExprUse(mc, st, gexpr, emitDiag);
                    VexDoctor_markExprReads(mc, st, gexpr, false);
                }
            }
            break;

        default:
            break;
    }
}

static bool VexDoctor_extractScaledLen(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                       readonly VexExpr *e, bytes *outArr, i64 *outScale)
{
    if (!e || !outArr || !outScale) {
        return false;
    }
    while ((*e).kind == VEX_EXPR_CAST && !(*e).as.cast.isDiscard && !(*e).as.cast.isSlice) {
        e = (*e).as.cast.operand;
        if (!e) {
            return false;
        }
    }
    bytes direct = VexDoctor_resolveLenTarget(mc, e);
    if (direct != (bytes) -1) {
        *outArr = direct;
        *outScale = 1LL;
        return true;
    }
    if ((*e).kind == VEX_EXPR_BINARY && (*e).as.binary.op == VEX_TOK_STAR) {
        bytes lArr = VexDoctor_resolveLenTarget(mc, (*e).as.binary.left);
        if (lArr != (bytes) -1) {
            VexInterval rv = VexDoctor_evalInterval(mc, st, (*e).as.binary.right);
            if (rv.hasRange && rv.lo == rv.hi && rv.lo >= 1LL) {
                *outArr = lArr;
                *outScale = rv.lo;
                return true;
            }
        }
        bytes rArr = VexDoctor_resolveLenTarget(mc, (*e).as.binary.right);
        if (rArr != (bytes) -1) {
            VexInterval lv = VexDoctor_evalInterval(mc, st, (*e).as.binary.left);
            if (lv.hasRange && lv.lo == lv.hi && lv.lo >= 1LL) {
                *outArr = rArr;
                *outScale = lv.lo;
                return true;
            }
        }
    }
    return false;
}

fn VexDoctor_refineNullBranch(readonly VexDocMethodCtx *mc, VexDocState *st,
                                     readonly VexExpr *cond, bool isTrueBranch)
{
    if (!cond) {
        return;
    }
    if ((*cond).kind == VEX_EXPR_UNARY && (*cond).as.unary.op == VEX_TOK_BANG) {
        VexDoctor_refineNullBranch(mc, st, (*cond).as.unary.operand, !isTrueBranch);
        return;
    }
    if ((*cond).kind == VEX_EXPR_CALL && (*cond).as.call.callee &&
        (*(*cond).as.call.callee).kind == VEX_EXPR_MEMBER &&
        (*(*cond).as.call.callee).as.member.object &&
        (*(*(*cond).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT) {
        bytes midx = VexDoctor_findSlot(mc, (*(*(*cond).as.call.callee).as.member.object).as.lit, false);
        VexStr mname = (*(*cond).as.call.callee).as.member.field;
        if (midx != (bytes) -1 && (*mc).slots[midx].isMaybe) {
            if (VexStr_equalsC(mname, "isPresent") || VexStr_equalsC(mname, "hasValue")) {
                (*st).nullSt[midx] = isTrueBranch ? VEX_NULL_NON_NULL : VEX_NULL_DEFINITELY_NULL;
            } else if (VexStr_equalsC(mname, "isEmpty")) {
                (*st).nullSt[midx] = isTrueBranch ? VEX_NULL_DEFINITELY_NULL : VEX_NULL_NON_NULL;
            }
        } else if (midx != (bytes) -1 && (*mc).slots[midx].isTry) {
            if (VexStr_equalsC(mname, "isOk")) {
                (*st).nullSt[midx] = isTrueBranch ? VEX_NULL_NON_NULL : VEX_NULL_DEFINITELY_NULL;
            } else if (VexStr_equalsC(mname, "isErr")) {
                (*st).nullSt[midx] = isTrueBranch ? VEX_NULL_DEFINITELY_NULL : VEX_NULL_NON_NULL;
            }
        }
        return;
    }
    if ((*cond).kind == VEX_EXPR_IDENT) {
        bytes idx = VexDoctor_findSlot(mc, (*cond).as.lit, false);
        if (idx != (bytes) -1) {
            readonly VexDocSlot *sl = &(*mc).slots[idx];
            if ((*sl).isHandle || (*sl).isFnVar || (*sl).isMaybe || (*sl).isTry ||
                (!(*sl).isSlice && VexStr_equalsC((*sl).typeName, "any"))) {
                (*st).nullSt[idx] = isTrueBranch ? VEX_NULL_NON_NULL : VEX_NULL_DEFINITELY_NULL;
            } else if (((*sl).isSlice || (*sl).isString) && isTrueBranch) {
                (*st).nullSt[idx] = VEX_NULL_NON_NULL;
            }
        }
        return;
    }
    if ((*cond).kind == VEX_EXPR_MEMBER && (*cond).as.member.object &&
        (*(*cond).as.member.object).kind == VEX_EXPR_SELF) {
        bytes idx = VexDoctor_findSlot(mc, (*cond).as.member.field, true);
        if (idx != (bytes) -1) {
            readonly VexDocSlot *sl = &(*mc).slots[idx];
            if ((*sl).isHandle || (*sl).isFnVar || (*sl).isMaybe || (*sl).isTry ||
                (!(*sl).isSlice && VexStr_equalsC((*sl).typeName, "any"))) {
                (*st).nullSt[idx] = isTrueBranch ? VEX_NULL_NON_NULL : VEX_NULL_DEFINITELY_NULL;
            } else if (((*sl).isSlice || (*sl).isString) && isTrueBranch) {
                (*st).nullSt[idx] = VEX_NULL_NON_NULL;
            }
        }
        return;
    }
    if ((*cond).kind != VEX_EXPR_BINARY) {
        return;
    }
    VexTokenKind op = (*cond).as.binary.op;
    readonly VexExpr *lhs = (*cond).as.binary.left;
    readonly VexExpr *rhs = (*cond).as.binary.right;
    if (!lhs || !rhs) {
        return;
    }
    if (op == VEX_TOK_AND) {
        if (isTrueBranch) {
            VexDoctor_refineNullBranch(mc, st, lhs, true);
            VexDoctor_refineNullBranch(mc, st, rhs, true);
        }
        return;
    }
    if (op == VEX_TOK_OR) {
        if (!isTrueBranch) {
            VexDoctor_refineNullBranch(mc, st, lhs, false);
            VexDoctor_refineNullBranch(mc, st, rhs, false);
        }
        return;
    }
    VexTokenKind eff = op;
    if (!isTrueBranch) {
        if (op == VEX_TOK_LT) { eff = VEX_TOK_GTE; }
        else if (op == VEX_TOK_LTE) { eff = VEX_TOK_GT; }
        else if (op == VEX_TOK_GT) { eff = VEX_TOK_LTE; }
        else if (op == VEX_TOK_GTE) { eff = VEX_TOK_LT; }
        else if (op == VEX_TOK_EQ) { eff = VEX_TOK_NEQ; }
        else if (op == VEX_TOK_NEQ) { eff = VEX_TOK_EQ; }
        else { return; }
    }
    if ((*lhs).kind == VEX_EXPR_NULL && (*rhs).kind == VEX_EXPR_IDENT) {
        readonly VexExpr *tmp = lhs;
        lhs = rhs;
        rhs = tmp;
    }
    if ((*lhs).kind == VEX_EXPR_IDENT && (*rhs).kind == VEX_EXPR_NULL &&
        (eff == VEX_TOK_EQ || eff == VEX_TOK_NEQ)) {
        bytes idx = VexDoctor_findSlot(mc, (*lhs).as.lit, false);
        if (idx != (bytes) -1) {
            (*st).nullSt[idx] = (eff == VEX_TOK_EQ) ? VEX_NULL_DEFINITELY_NULL : VEX_NULL_NON_NULL;
        }
        return;
    }
    bytes lhsSlot = 0u;
    i64 lhsOff = 0LL;
    bool lhsLinear = VexDoctor_extractLinear(mc, st, lhs, &lhsSlot, &lhsOff);
    bytes rhsSlot = 0u;
    i64 rhsOff = 0LL;
    bool rhsLinear = VexDoctor_extractLinear(mc, st, rhs, &rhsSlot, &rhsOff);
    bytes lhsLenArr = VexDoctor_resolveLenTarget(mc, lhs);
    bytes rhsLenArr = VexDoctor_resolveLenTarget(mc, rhs);
    if (!lhsLinear && rhsLinear) {
        readonly VexExpr *tmpE = lhs;
        lhs = rhs;
        rhs = tmpE;
        bytes tmpS = lhsSlot;
        lhsSlot = rhsSlot;
        rhsSlot = tmpS;
        i64 tmpO = lhsOff;
        lhsOff = rhsOff;
        rhsOff = tmpO;
        lhsLinear = true;
        rhsLinear = false;
        bytes tmpA = lhsLenArr;
        lhsLenArr = rhsLenArr;
        rhsLenArr = tmpA;
        if (eff == VEX_TOK_LT) { eff = VEX_TOK_GT; }
        else if (eff == VEX_TOK_LTE) { eff = VEX_TOK_GTE; }
        else if (eff == VEX_TOK_GT) { eff = VEX_TOK_LT; }
        else if (eff == VEX_TOK_GTE) { eff = VEX_TOK_LTE; }
    }
    bytes lhsScaleArr = 0u;
    i64 lhsScaleK = 0LL;
    bool lhsScaled = VexDoctor_extractScaledLen(mc, st, lhs, &lhsScaleArr, &lhsScaleK);
    bytes rhsScaleArr = 0u;
    i64 rhsScaleK = 0LL;
    bool rhsScaled = VexDoctor_extractScaledLen(mc, st, rhs, &rhsScaleArr, &rhsScaleK);
    if (lhsLenArr != (bytes) -1 && rhsScaled && rhsScaleArr != lhsLenArr &&
        (eff == VEX_TOK_GTE || eff == VEX_TOK_GT || eff == VEX_TOK_EQ)) {
        VexDoctor_addScaleRel(st, (u16) lhsLenArr, (u16) rhsScaleArr, rhsScaleK);
    }
    if (rhsLenArr != (bytes) -1 && lhsScaled && lhsScaleArr != rhsLenArr &&
        (eff == VEX_TOK_LTE || eff == VEX_TOK_LT || eff == VEX_TOK_EQ)) {
        VexDoctor_addScaleRel(st, (u16) rhsLenArr, (u16) lhsScaleArr, lhsScaleK);
    }
    if (lhsLenArr != (bytes) -1 && !lhsLinear) {
        VexInterval rv = VexDoctor_evalInterval(mc, st, rhs);
        if (rv.hasRange) {
            i64 curLo = (*st).sliceLen[lhsLenArr].hasRange ? (*st).sliceLen[lhsLenArr].lo : 0LL;
            i64 curHi = (*st).sliceLen[lhsLenArr].hasRange ? (*st).sliceLen[lhsLenArr].hi : LLONG_MAX;
            if (eff == VEX_TOK_EQ && rv.lo == rv.hi && rv.lo >= 0LL) {
                (*st).sliceLen[lhsLenArr] = VexDoctor_intervalExact(rv.lo);
            } else if (eff == VEX_TOK_GT && rv.lo < LLONG_MAX) {
                i64 nlo = rv.lo + 1LL;
                if (nlo > curLo) { curLo = nlo; }
                if (curLo <= curHi) { (*st).sliceLen[lhsLenArr] = VexDoctor_intervalRange(curLo, curHi); }
            } else if (eff == VEX_TOK_GTE) {
                if (rv.lo > curLo) { curLo = rv.lo; }
                if (curLo <= curHi) { (*st).sliceLen[lhsLenArr] = VexDoctor_intervalRange(curLo, curHi); }
            } else if (eff == VEX_TOK_LT && rv.hi > 0LL) {
                i64 nhi = rv.hi - 1LL;
                if (nhi < curHi) { curHi = nhi; }
                if (curLo <= curHi) { (*st).sliceLen[lhsLenArr] = VexDoctor_intervalRange(curLo, curHi); }
            } else if (eff == VEX_TOK_LTE && rv.hi >= 0LL) {
                if (rv.hi < curHi) { curHi = rv.hi; }
                if (curLo <= curHi) { (*st).sliceLen[lhsLenArr] = VexDoctor_intervalRange(curLo, curHi); }
            }
        }
        return;
    }
    if (rhsLenArr != (bytes) -1) {
        bytes sA = 0u;
        bytes sB = 0u;
        i64 sOff = 0LL;
        if (VexDoctor_extractSumLinear(mc, st, lhs, &sA, &sB, &sOff)) {
            if (eff == VEX_TOK_LT) {
                VexDoctor_addSumRel(st, (u16) sA, (u16) sB, (u16) rhsLenArr, sOff, false);
            } else if (eff == VEX_TOK_LTE) {
                VexDoctor_addSumRel(st, (u16) sA, (u16) sB, (u16) rhsLenArr, sOff, true);
            }
        }
    }
    if (!lhsLinear) {
        return;
    }
    if (eff == VEX_TOK_LT && lhsOff == 0LL) {
        VexInterval lv = VexDoctor_evalInterval(mc, st, lhs);
        if (lv.hasRange && lv.lo >= 0LL) {
            readonly VexExpr *prod = rhs;
            while (prod && (*prod).kind == VEX_EXPR_CAST && !(*prod).as.cast.isDiscard && !(*prod).as.cast.isSlice) {
                prod = (*prod).as.cast.operand;
            }
            if (prod && (*prod).kind == VEX_EXPR_BINARY && (*prod).as.binary.op == VEX_TOK_STAR) {
                bytes fA = 0u;
                i64 fAOff = 0LL;
                if (VexDoctor_extractLinear(mc, st, (*prod).as.binary.left, &fA, &fAOff) && fAOff == 0LL) {
                    (*st).nonZero[fA] = 1u;
                    if ((*mc).slots[fA].isUnsigned || ((*st).ival[fA].hasRange && (*st).ival[fA].lo >= 0LL)) {
                        i64 hi = (*st).ival[fA].hasRange ? (*st).ival[fA].hi : (*mc).slots[fA].typeHi;
                        if (1LL <= hi) {
                            (*st).ival[fA] = VexDoctor_intervalRange(1LL, hi);
                        }
                    }
                }
                bytes fB = 0u;
                i64 fBOff = 0LL;
                if (VexDoctor_extractLinear(mc, st, (*prod).as.binary.right, &fB, &fBOff) && fBOff == 0LL) {
                    (*st).nonZero[fB] = 1u;
                    if ((*mc).slots[fB].isUnsigned || ((*st).ival[fB].hasRange && (*st).ival[fB].lo >= 0LL)) {
                        i64 hi = (*st).ival[fB].hasRange ? (*st).ival[fB].hi : (*mc).slots[fB].typeHi;
                        if (1LL <= hi) {
                            (*st).ival[fB] = VexDoctor_intervalRange(1LL, hi);
                        }
                    }
                }
            }
        }
    }
    if (rhsLenArr != (bytes) -1) {
        if (eff == VEX_TOK_LT) {
            VexDoctor_addRel(st, (u16) lhsSlot, (u16) rhsLenArr, lhsOff, VEX_REL_LT_LEN);
        } else if (eff == VEX_TOK_LTE) {
            VexDoctor_addRel(st, (u16) lhsSlot, (u16) rhsLenArr, lhsOff, VEX_REL_LE_LEN);
        } else if (eff == VEX_TOK_EQ && lhsOff == 0LL) {
            VexDoctor_addRel(st, (u16) lhsSlot, (u16) rhsLenArr, 0LL, VEX_REL_EQ_LEN);
        } else if (eff == VEX_TOK_NEQ && VexDoctor_hasRelLeLen(st, lhsSlot, rhsLenArr, lhsOff)) {
            VexDoctor_addRel(st, (u16) lhsSlot, (u16) rhsLenArr, lhsOff, VEX_REL_LT_LEN);
        }
    } else if (rhsLinear && lhsSlot != rhsSlot) {
        if (eff == VEX_TOK_LT) {
            VexDoctor_addRel(st, (u16) lhsSlot, (u16) rhsSlot, lhsOff - rhsOff, VEX_REL_LT_SLOT);
        } else if (eff == VEX_TOK_LTE) {
            VexDoctor_addRel(st, (u16) lhsSlot, (u16) rhsSlot, lhsOff - rhsOff, VEX_REL_LE_SLOT);
        } else if (eff == VEX_TOK_GT) {
            VexDoctor_addRel(st, (u16) rhsSlot, (u16) lhsSlot, rhsOff - lhsOff, VEX_REL_LT_SLOT);
        } else if (eff == VEX_TOK_GTE) {
            VexDoctor_addRel(st, (u16) rhsSlot, (u16) lhsSlot, rhsOff - lhsOff, VEX_REL_LE_SLOT);
        } else if (eff == VEX_TOK_NEQ && VexDoctor_hasRelLeSlot(st, lhsSlot, rhsSlot, lhsOff - rhsOff)) {
            VexDoctor_addRel(st, (u16) lhsSlot, (u16) rhsSlot, lhsOff - rhsOff, VEX_REL_LT_SLOT);
        }
    } else if (lhsOff == 0LL) {
        bytes dArr = 0u;
        i64 dScale = 0LL;
        if (VexDoctor_extractDivLen(mc, st, rhs, &dArr, &dScale)) {
            if (eff == VEX_TOK_LTE || eff == VEX_TOK_EQ) {
                VexDoctor_addDivLen(st, (u16) lhsSlot, (u16) dArr, dScale, false);
            } else if (eff == VEX_TOK_LT) {
                VexDoctor_addDivLen(st, (u16) lhsSlot, (u16) dArr, dScale, true);
            }
        }
    }
    if (rhsLinear && rhsOff == 0LL) {
        VexInterval lv = VexDoctor_evalInterval(mc, st, lhs);
        if (lv.hasRange) {
            i64 rLo = (*st).ival[rhsSlot].hasRange ? (*st).ival[rhsSlot].lo : (*mc).slots[rhsSlot].typeLo;
            i64 rHi = (*st).ival[rhsSlot].hasRange ? (*st).ival[rhsSlot].hi : (*mc).slots[rhsSlot].typeHi;
            if (eff == VEX_TOK_LT && lv.lo < LLONG_MAX) {
                i64 nlo = lv.lo + 1LL;
                if (nlo > rLo) {
                    rLo = nlo;
                }
                if (rLo <= rHi) {
                    (*st).ival[rhsSlot] = VexDoctor_intervalRange(rLo, rHi);
                }
            } else if (eff == VEX_TOK_LTE) {
                if (lv.lo > rLo) {
                    rLo = lv.lo;
                }
                if (rLo <= rHi) {
                    (*st).ival[rhsSlot] = VexDoctor_intervalRange(rLo, rHi);
                }
            } else if (eff == VEX_TOK_GT && lv.hi > LLONG_MIN) {
                i64 nhi = lv.hi - 1LL;
                if (nhi < rHi) {
                    rHi = nhi;
                }
                if (rLo <= rHi) {
                    (*st).ival[rhsSlot] = VexDoctor_intervalRange(rLo, rHi);
                }
            } else if (eff == VEX_TOK_GTE) {
                if (lv.hi < rHi) {
                    rHi = lv.hi;
                }
                if (rLo <= rHi) {
                    (*st).ival[rhsSlot] = VexDoctor_intervalRange(rLo, rHi);
                }
            }
            if ((*st).ival[rhsSlot].hasRange &&
                ((*st).ival[rhsSlot].lo > 0LL || (*st).ival[rhsSlot].hi < 0LL)) {
                (*st).nonZero[rhsSlot] = 1u;
            }
        }
    }
    if (lhsOff != 0LL) {
        return;
    }
    bytes idx = lhsSlot;
    VexInterval rv = VexDoctor_evalInterval(mc, st, rhs);
    if (!rv.hasRange) {
        return;
    }
    if ((eff == VEX_TOK_NEQ && rv.lo == 0LL && rv.hi == 0LL) ||
        (eff == VEX_TOK_GT && rv.lo >= 0LL) ||
        (eff == VEX_TOK_GTE && rv.lo > 0LL) ||
        (eff == VEX_TOK_LT && rv.hi <= 0LL) ||
        (eff == VEX_TOK_LTE && rv.hi < 0LL) ||
        (eff == VEX_TOK_EQ && (rv.lo > 0LL || rv.hi < 0LL))) {
        (*st).nonZero[idx] = 1u;
    }
    i64 curLo = (*st).ival[idx].hasRange ? (*st).ival[idx].lo : (*mc).slots[idx].typeLo;
    i64 curHi = (*st).ival[idx].hasRange ? (*st).ival[idx].hi : (*mc).slots[idx].typeHi;
    if (eff == VEX_TOK_EQ && rv.lo == rv.hi) {
        (*st).ival[idx] = VexDoctor_intervalExact(rv.lo);
    } else if (eff == VEX_TOK_LT && rv.hi > LLONG_MIN) {
        i64 nhi = rv.hi - 1LL;
        if (nhi < curHi) { curHi = nhi; }
        if (curLo <= curHi) { (*st).ival[idx] = VexDoctor_intervalRange(curLo, curHi); }
    } else if (eff == VEX_TOK_LTE) {
        if (rv.hi < curHi) { curHi = rv.hi; }
        if (curLo <= curHi) { (*st).ival[idx] = VexDoctor_intervalRange(curLo, curHi); }
    } else if (eff == VEX_TOK_GT && rv.lo < LLONG_MAX) {
        i64 nlo = rv.lo + 1LL;
        if (nlo > curLo) { curLo = nlo; }
        if (curLo <= curHi) { (*st).ival[idx] = VexDoctor_intervalRange(curLo, curHi); }
    } else if (eff == VEX_TOK_GTE) {
        if (rv.lo > curLo) { curLo = rv.lo; }
        if (curLo <= curHi) { (*st).ival[idx] = VexDoctor_intervalRange(curLo, curHi); }
    }
}

