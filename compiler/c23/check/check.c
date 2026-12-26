#include "check/check.h"

static bytes VexCheck_arrayDimDepth(VexStr typeName, const VexStr *genericArgs, bytes genericArgCount)
{
    if (!VexStr_equalsC(typeName, "array") && !VexStr_equalsC(typeName, "Array")) {
        return 0u;
    }
    bytes dims = 1u;
    if (genericArgCount == 1u && genericArgs) {
        VexStr cur = genericArgs[0];
        while (cur.len > 6u && memcmp(cur.data, "array_", 6u) == 0) {
            dims = dims + 1u;
            cur = VexStr_fromParts(cur.data + 6u, cur.len - 6u);
        }
    }
    return dims;
}

static fn VexCheck_checkArrayCtorDims(VexScope *sc, VexStr dstType, const VexStr *dstGargs,
                                      bytes dstGcount, bool dstSlice, readonly VexExpr *rhs,
                                      u32 line, u32 col)
{
    if (dstSlice || !rhs || (*rhs).kind != VEX_EXPR_CALL || !(*rhs).as.call.callee ||
        (*(*rhs).as.call.callee).kind != VEX_EXPR_IDENT ||
        !VexStr_equalsC((*(*rhs).as.call.callee).as.lit, "Array")) {
        return;
    }
    bytes expectedDims = VexCheck_arrayDimDepth(dstType, dstGargs, dstGcount);
    if (expectedDims == 0u) {
        return;
    }
    bytes givenDims = (*rhs).as.call.argCount;
    if (givenDims == 0u) {
        return;
    }
    if (givenDims != expectedDims) {
        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, line, col,
                          "[ARRAY-DIM] Array(...) constructor requires %zu dimension argument(s) for %zuD array type, got %zu",
                          (size_t) expectedDims, (size_t) expectedDims, (size_t) givenDims);
        (*sc).hadError = true;
    }
}

static bool VexCheck_isStdlibPath(string filename)
{
    if (!filename) {
        return false;
    }
    if (strncmp(filename, "library/", 8u) == 0) {
        return true;
    }
    return strstr(filename, "/library/") != nullptr;
}

fn VexCheck_emitDeconDiag(VexScope *sc, u32 line, u32 col, string msg)
{
    if (!sc || !msg) {
        return;
    }
    if (VexCheck_isStdlibPath((*sc).filename)) {
        vex_diag_emit_raw(VEX_DIAG_WARN, (*sc).filename, line, col, "%s:%u:%u: warning %s\n", (*sc).filename, line, col, msg);
    } else {
        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, line, col, "%s:%u:%u: lifetime error %s\n", (*sc).filename, line, col, msg);
        (*sc).hadError = true;
    }
}

static bool VexCheck_exprRootMatches(readonly VexExpr *e, VexStr paramName, bool isSelfParam)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_SELF) {
        return isSelfParam;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        return !isSelfParam && paramName.len > 0u && VexStr_equals((*e).as.lit, paramName);
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        return VexCheck_exprRootMatches((*e).as.member.object, paramName, isSelfParam);
    }
    if ((*e).kind == VEX_EXPR_INDEX) {
        return VexCheck_exprRootMatches((*e).as.index.object, paramName, isSelfParam);
    }
    if ((*e).kind == VEX_EXPR_SLICE) {
        return VexCheck_exprRootMatches((*e).as.slice.object, paramName, isSelfParam);
    }
    if ((*e).kind == VEX_EXPR_CAST) {
        return VexCheck_exprRootMatches((*e).as.cast.operand, paramName, isSelfParam);
    }
    return false;
}

static bool VexCheck_isKnownMutatingIntrinsic(VexStr name)
{
    return VexStr_equalsC(name, "push") ||
           VexStr_equalsC(name, "add") ||
           VexStr_equalsC(name, "append") ||
           VexStr_equalsC(name, "appendAll") ||
           VexStr_equalsC(name, "set") ||
           VexStr_equalsC(name, "remove") ||
           VexStr_equalsC(name, "clear") ||
           VexStr_equalsC(name, "pop") ||
           VexStr_equalsC(name, "resize") ||
           VexStr_equalsC(name, "grow") ||
           VexStr_equalsC(name, "write") ||
           VexStr_equalsC(name, "close") ||
           VexStr_equalsC(name, "free") ||
           VexStr_equalsC(name, "put") ||
           VexStr_equalsC(name, "insert") ||
           VexStr_equalsC(name, "delete") ||
           VexStr_equalsC(name, "swap") ||
           VexStr_equalsC(name, "sort") ||
           VexStr_equalsC(name, "reverse") ||
           VexStr_equalsC(name, "fill") ||
           VexStr_equalsC(name, "reset");
}

static bool VexCheck_stmtsMutateOrDeconParam(readonly VexFile *files, bytes fileCount,
                                             readonly VexFile *curCls,
                                             VexStmt *readonly *stmts, bytes count,
                                             VexStr paramName, VexStr paramType,
                                             bool isSelfParam, u32 depth);

static bool VexCheck_exprMutatesOrDeconsParam(readonly VexFile *files, bytes fileCount,
                                              readonly VexFile *curCls, readonly VexExpr *e,
                                              VexStr paramName, VexStr paramType,
                                              bool isSelfParam, u32 depth)
{
    if (!e || depth >= 5u) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_POSTFIX) {
        readonly VexExpr *opnd = (*e).as.postfix.operand;
        if (opnd && (*opnd).kind != VEX_EXPR_IDENT &&
            VexCheck_exprRootMatches(opnd, paramName, isSelfParam)) {
            return true;
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee) {
        readonly VexExpr *cal = (*e).as.call.callee;
        if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
            readonly VexExpr *obj = (*cal).as.member.object;
            VexStr mname = (*cal).as.member.field;
            if (VexCheck_exprRootMatches(obj, paramName, isSelfParam)) {
                readonly VexFile *recvCls = isSelfParam
                                                ? curCls
                                                : (paramType.len > 0u ? VexCheck_findClass(files, fileCount, paramType) : nullptr);
                if (recvCls) {
                    readonly VexMethod *rm = VexCheck_findMethod(recvCls, mname);
                    if (rm) {
                        if ((*rm).isIntrinsic) {
                            if (VexCheck_isKnownMutatingIntrinsic(mname)) {
                                return true;
                            }
                        } else if (!(*rm).isAbstract && (*rm).hasSelf) {
                            if (VexCheck_stmtsMutateOrDeconParam(files, fileCount, recvCls,
                                                                 (*rm).body, (*rm).bodyCount,
                                                                 VexStr_fromC("self"), (*recvCls).className,
                                                                 true, depth + 1u)) {
                                return true;
                            }
                        }
                    }
                } else if (VexCheck_isKnownMutatingIntrinsic(mname)) {
                    return true;
                }
            }
            readonly VexFile *tgtCls = nullptr;
            bool isStatic = false;
            if ((*obj).kind == VEX_EXPR_SELF) {
                tgtCls = curCls;
            } else if ((*obj).kind == VEX_EXPR_IDENT) {
                tgtCls = VexCheck_findClass(files, fileCount, (*obj).as.lit);
                if (tgtCls) {
                    isStatic = true;
                }
            }
            if (tgtCls) {
                readonly VexMethod *tm = VexCheck_findMethod(tgtCls, mname);
                if (tm && !(*tm).isIntrinsic && !(*tm).isAbstract) {
                    bytes offset = (!isStatic && (*tm).hasSelf) ? 1u : 0u;
                    for (bytes a = 0u; a < (*e).as.call.argCount; a++) {
                        if (VexCheck_exprRootMatches((*e).as.call.args[a], paramName, isSelfParam) &&
                            offset + a < (*tm).paramCount) {
                            readonly VexParam *tp = &(*tm).params[offset + a];
                            if (VexCheck_stmtsMutateOrDeconParam(files, fileCount, tgtCls,
                                                                 (*tm).body, (*tm).bodyCount,
                                                                 (*tp).name, (*tp).typeName,
                                                                 (*tp).isSelf, depth + 1u)) {
                                return true;
                            }
                        }
                    }
                }
            }
        } else if ((*cal).kind == VEX_EXPR_IDENT && curCls) {
            readonly VexMethod *tm = VexCheck_findMethod(curCls, (*cal).as.lit);
            if (tm && !(*tm).isIntrinsic && !(*tm).isAbstract) {
                bytes offset = (*tm).hasSelf ? 1u : 0u;
                for (bytes a = 0u; a < (*e).as.call.argCount; a++) {
                    if (VexCheck_exprRootMatches((*e).as.call.args[a], paramName, isSelfParam) &&
                        offset + a < (*tm).paramCount) {
                        readonly VexParam *tp = &(*tm).params[offset + a];
                        if (VexCheck_stmtsMutateOrDeconParam(files, fileCount, curCls,
                                                             (*tm).body, (*tm).bodyCount,
                                                             (*tp).name, (*tp).typeName,
                                                             (*tp).isSelf, depth + 1u)) {
                            return true;
                        }
                    }
                }
            }
        }
        for (bytes a = 0u; a < (*e).as.call.argCount; a++) {
            if (VexCheck_exprMutatesOrDeconsParam(files, fileCount, curCls, (*e).as.call.args[a],
                                                  paramName, paramType, isSelfParam, depth)) {
                return true;
            }
        }
    }
    return false;
}

static bool VexCheck_stmtsMutateOrDeconParam(readonly VexFile *files, bytes fileCount,
                                             readonly VexFile *curCls,
                                             VexStmt *readonly *stmts, bytes count,
                                             VexStr paramName, VexStr paramType,
                                             bool isSelfParam, u32 depth)
{
    if (!stmts || count == 0u || depth >= 5u) {
        return false;
    }
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_ASSIGN:
                if ((*s).as.assign.target &&
                    (*(*s).as.assign.target).kind != VEX_EXPR_IDENT &&
                    VexCheck_exprRootMatches((*s).as.assign.target, paramName, isSelfParam)) {
                    return true;
                }
                if (VexCheck_exprMutatesOrDeconsParam(files, fileCount, curCls, (*s).as.assign.value,
                                                      paramName, paramType, isSelfParam, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_DECONSTRUCT:
                if (VexCheck_exprRootMatches((*s).as.decon.target, paramName, isSelfParam)) {
                    return true;
                }
                if (VexCheck_exprMutatesOrDeconsParam(files, fileCount, curCls, (*s).as.decon.replacement,
                                                      paramName, paramType, isSelfParam, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_EXPR:
                if (VexCheck_exprMutatesOrDeconsParam(files, fileCount, curCls, (*s).as.exprStmt.expr,
                                                      paramName, paramType, isSelfParam, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_VAR_DECL:
                if (VexCheck_exprMutatesOrDeconsParam(files, fileCount, curCls, (*s).as.varDecl.init,
                                                      paramName, paramType, isSelfParam, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_RETURN:
                if (VexCheck_exprMutatesOrDeconsParam(files, fileCount, curCls, (*s).as.ret.value,
                                                      paramName, paramType, isSelfParam, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_IF:
                if (VexCheck_stmtsMutateOrDeconParam(files, fileCount, curCls,
                                                     (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount,
                                                     paramName, paramType, isSelfParam, depth) ||
                    VexCheck_stmtsMutateOrDeconParam(files, fileCount, curCls,
                                                     (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount,
                                                     paramName, paramType, isSelfParam, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_WHILE:
                if (VexCheck_stmtsMutateOrDeconParam(files, fileCount, curCls,
                                                     (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount,
                                                     paramName, paramType, isSelfParam, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_C:
                if (VexCheck_stmtsMutateOrDeconParam(files, fileCount, curCls,
                                                     (*s).as.forC.body, (*s).as.forC.bodyCount,
                                                     paramName, paramType, isSelfParam, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_IN:
                if (VexCheck_stmtsMutateOrDeconParam(files, fileCount, curCls,
                                                     (*s).as.forIn.body, (*s).as.forIn.bodyCount,
                                                     paramName, paramType, isSelfParam, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_SWITCH:
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    if (VexCheck_stmtsMutateOrDeconParam(files, fileCount, curCls,
                                                         (*s).as.switchStmt.cases[c].body,
                                                         (*s).as.switchStmt.cases[c].bodyCount,
                                                         paramName, paramType, isSelfParam, depth)) {
                        return true;
                    }
                }
                break;
            case VEX_STMT_BLOCK:
                if (VexCheck_stmtsMutateOrDeconParam(files, fileCount, curCls,
                                                     (*s).as.block.stmts, (*s).as.block.count,
                                                     paramName, paramType, isSelfParam, depth)) {
                    return true;
                }
                break;
            default:
                break;
        }
    }
    return false;
}

static bool VexCheck_exprTargetsOwnerField(readonly VexExpr *e, VexStr ownerParam,
                                           bool isSelfOwner, VexStr fieldName)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        if (VexStr_equals((*e).as.member.field, fieldName) &&
            VexCheck_exprRootMatches((*e).as.member.object, ownerParam, isSelfOwner)) {
            return true;
        }
        return VexCheck_exprTargetsOwnerField((*e).as.member.object, ownerParam, isSelfOwner, fieldName);
    }
    if ((*e).kind == VEX_EXPR_INDEX) {
        return VexCheck_exprTargetsOwnerField((*e).as.index.object, ownerParam, isSelfOwner, fieldName);
    }
    return false;
}

static bool VexCheck_stmtsMutateOwnerField(readonly VexFile *files, bytes fileCount,
                                           readonly VexFile *curCls,
                                           VexStmt *readonly *stmts, bytes count,
                                           VexStr ownerParam, VexStr ownerType,
                                           bool isSelfOwner, VexStr fieldName, u32 depth)
{
    if (!stmts || count == 0u || depth >= 5u) {
        return false;
    }
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_ASSIGN:
                if (VexCheck_exprTargetsOwnerField((*s).as.assign.target, ownerParam, isSelfOwner, fieldName)) {
                    return true;
                }
                break;
            case VEX_STMT_DECONSTRUCT:
                if (VexCheck_exprTargetsOwnerField((*s).as.decon.target, ownerParam, isSelfOwner, fieldName)) {
                    return true;
                }
                if ((*s).as.decon.target &&
                    ((isSelfOwner && (*(*s).as.decon.target).kind == VEX_EXPR_SELF) ||
                     (!isSelfOwner && (*(*s).as.decon.target).kind == VEX_EXPR_IDENT &&
                      VexStr_equals((*(*s).as.decon.target).as.lit, ownerParam)))) {
                    return true;
                }
                break;
            case VEX_STMT_EXPR: {
                readonly VexExpr *ex = (*s).as.exprStmt.expr;
                if (ex && (*ex).kind == VEX_EXPR_CALL && (*ex).as.call.callee &&
                    (*(*ex).as.call.callee).kind == VEX_EXPR_MEMBER &&
                    (*(*ex).as.call.callee).as.member.object) {
                    readonly VexExpr *obj = (*(*ex).as.call.callee).as.member.object;
                    VexStr mname = (*(*ex).as.call.callee).as.member.field;
                    if (VexCheck_exprRootMatches(obj, ownerParam, isSelfOwner)) {
                        readonly VexFile *oCls = isSelfOwner
                                                     ? curCls
                                                     : (ownerType.len > 0u ? VexCheck_findClass(files, fileCount, ownerType) : nullptr);
                        if (oCls) {
                            readonly VexMethod *hm = VexCheck_findMethod(oCls, mname);
                            if (hm && !(*hm).isIntrinsic && !(*hm).isAbstract && (*hm).hasSelf) {
                                if (VexCheck_stmtsMutateOwnerField(files, fileCount, oCls,
                                                                   (*hm).body, (*hm).bodyCount,
                                                                   VexStr_fromC("self"), (*oCls).className,
                                                                   true, fieldName, depth + 1u)) {
                                    return true;
                                }
                            }
                        }
                    } else if (VexCheck_exprTargetsOwnerField(obj, ownerParam, isSelfOwner, fieldName) &&
                               VexCheck_isKnownMutatingIntrinsic(mname)) {
                        return true;
                    }
                }
                break;
            }
            case VEX_STMT_IF:
                if (VexCheck_stmtsMutateOwnerField(files, fileCount, curCls,
                                                   (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount,
                                                   ownerParam, ownerType, isSelfOwner, fieldName, depth) ||
                    VexCheck_stmtsMutateOwnerField(files, fileCount, curCls,
                                                   (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount,
                                                   ownerParam, ownerType, isSelfOwner, fieldName, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_WHILE:
                if (VexCheck_stmtsMutateOwnerField(files, fileCount, curCls,
                                                   (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount,
                                                   ownerParam, ownerType, isSelfOwner, fieldName, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_C:
                if (VexCheck_stmtsMutateOwnerField(files, fileCount, curCls,
                                                   (*s).as.forC.body, (*s).as.forC.bodyCount,
                                                   ownerParam, ownerType, isSelfOwner, fieldName, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_IN:
                if (VexCheck_stmtsMutateOwnerField(files, fileCount, curCls,
                                                   (*s).as.forIn.body, (*s).as.forIn.bodyCount,
                                                   ownerParam, ownerType, isSelfOwner, fieldName, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_SWITCH:
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    if (VexCheck_stmtsMutateOwnerField(files, fileCount, curCls,
                                                       (*s).as.switchStmt.cases[c].body,
                                                       (*s).as.switchStmt.cases[c].bodyCount,
                                                       ownerParam, ownerType, isSelfOwner, fieldName, depth)) {
                        return true;
                    }
                }
                break;
            case VEX_STMT_BLOCK:
                if (VexCheck_stmtsMutateOwnerField(files, fileCount, curCls,
                                                   (*s).as.block.stmts, (*s).as.block.count,
                                                   ownerParam, ownerType, isSelfOwner, fieldName, depth)) {
                    return true;
                }
                break;
            default:
                break;
        }
    }
    return false;
}

static bool VexCheck_stmtsDeconstructParam(readonly VexFile *files, bytes fileCount,
                                           readonly VexFile *curCls,
                                           VexStmt *readonly *stmts, bytes count,
                                           VexStr paramName, u32 depth)
{
    if (!stmts || count == 0u || paramName.len == 0u || depth >= 5u) {
        return false;
    }
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_DECONSTRUCT:
                if (!(*s).as.decon.replacement &&
                    (*s).as.decon.target &&
                    (*(*s).as.decon.target).kind == VEX_EXPR_IDENT &&
                    VexStr_equals((*(*s).as.decon.target).as.lit, paramName)) {
                    return true;
                }
                break;
            case VEX_STMT_EXPR: {
                readonly VexExpr *ex = (*s).as.exprStmt.expr;
                if (ex && (*ex).kind == VEX_EXPR_CALL && (*ex).as.call.callee) {
                    readonly VexExpr *cal = (*ex).as.call.callee;
                    readonly VexFile *tgtCls = nullptr;
                    VexStr mname;
                    memset(&mname, 0, sizeof(VexStr));
                    bool isStatic = false;
                    if ((*cal).kind == VEX_EXPR_IDENT) {
                        tgtCls = curCls;
                        mname = (*cal).as.lit;
                    } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
                        readonly VexExpr *obj = (*cal).as.member.object;
                        mname = (*cal).as.member.field;
                        if ((*obj).kind == VEX_EXPR_SELF) {
                            tgtCls = curCls;
                        } else if ((*obj).kind == VEX_EXPR_IDENT) {
                            tgtCls = VexCheck_findClass(files, fileCount, (*obj).as.lit);
                            if (tgtCls) {
                                isStatic = true;
                            }
                        }
                    }
                    if (tgtCls && mname.len > 0u) {
                        readonly VexMethod *tm = VexCheck_findMethod(tgtCls, mname);
                        if (tm && !(*tm).isIntrinsic && !(*tm).isAbstract) {
                            bytes offset = (!isStatic && (*tm).hasSelf) ? 1u : 0u;
                            for (bytes a = 0u; a < (*ex).as.call.argCount; a++) {
                                readonly VexExpr *arg = (*ex).as.call.args[a];
                                if (arg && (*arg).kind == VEX_EXPR_IDENT &&
                                    VexStr_equals((*arg).as.lit, paramName) &&
                                    offset + a < (*tm).paramCount) {
                                    if (VexCheck_stmtsDeconstructParam(files, fileCount, tgtCls,
                                                                       (*tm).body, (*tm).bodyCount,
                                                                       (*tm).params[offset + a].name,
                                                                       depth + 1u)) {
                                        return true;
                                    }
                                }
                            }
                        }
                    }
                }
                break;
            }
            case VEX_STMT_BLOCK:
                if (VexCheck_stmtsDeconstructParam(files, fileCount, curCls,
                                                   (*s).as.block.stmts, (*s).as.block.count,
                                                   paramName, depth)) {
                    return true;
                }
                break;
            default:
                break;
        }
    }
    return false;
}

static u32 VexCheck_argLiveGroup(VexScope *sc, readonly VexExpr *e)
{
    if (!sc || !e) {
        return 0u;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        VexLocalVar *v = VexScope_find(sc, (*e).as.lit);
        if (!v || (*v).liveGroupId == 0u || (*v).isFnVar) {
            return 0u;
        }
        bool isHandleLike = (*v).isSlice ||
                            VexCheck_isClassTypeName(sc, (*v).typeName) ||
                            VexCheck_isPrimWrapperType(sc, (*v).typeName) ||
                            VexStr_equalsC((*v).typeName, "string");
        if (!isHandleLike) {
            return 0u;
        }
        return (*v).liveGroupId;
    }
    if ((*e).kind == VEX_EXPR_SLICE) {
        return VexCheck_argLiveGroup(sc, (*e).as.slice.object);
    }
    return 0u;
}

static bool VexCheck_exprsSameOwner(VexScope *sc, readonly VexExpr *a, readonly VexExpr *b)
{
    if (!a || !b) {
        return false;
    }
    if ((*a).kind == VEX_EXPR_SELF && (*b).kind == VEX_EXPR_SELF) {
        return true;
    }
    if ((*a).kind == VEX_EXPR_IDENT && (*b).kind == VEX_EXPR_IDENT &&
        VexStr_equals((*a).as.lit, (*b).as.lit)) {
        return true;
    }
    u32 ga = VexCheck_argLiveGroup(sc, a);
    u32 gb = VexCheck_argLiveGroup(sc, b);
    return ga != 0u && ga == gb;
}

fn VexCheck_checkCallAliasing(VexScope *sc, readonly VexExpr *callExpr)
{
    if (!sc || !callExpr || (*callExpr).kind != VEX_EXPR_CALL || !(*callExpr).as.call.callee) {
        return;
    }
    readonly VexExpr *cal = (*callExpr).as.call.callee;
    readonly VexFile *ownerCls = nullptr;
    readonly VexMethod *meth = nullptr;
    readonly VexExpr *recvExpr = nullptr;
    bool isStaticCall = false;

    if ((*cal).kind == VEX_EXPR_IDENT) {
        if ((*sc).currentFile) {
            ownerCls = (*sc).currentFile;
            meth = VexCheck_findMethodOverload(sc, ownerCls, (*cal).as.lit,
                                               (*callExpr).as.call.args, (*callExpr).as.call.argCount);
            if (!meth) {
                meth = VexCheck_findMethod(ownerCls, (*cal).as.lit);
            }
        }
    } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
        recvExpr = (*cal).as.member.object;
        VexStr mname = (*cal).as.member.field;
        if ((*recvExpr).kind == VEX_EXPR_SELF) {
            ownerCls = (*sc).currentFile;
        } else if ((*recvExpr).kind == VEX_EXPR_IDENT && !VexScope_find(sc, (*recvExpr).as.lit)) {
            ownerCls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*recvExpr).as.lit);
            if (ownerCls) {
                isStaticCall = true;
            }
        } else {
            VexInferredType rt = VexCheck_inferType(sc, recvExpr);
            if (rt.isKnown && !rt.isSlice && rt.name.len > 0u) {
                ownerCls = VexCheck_findClass((*sc).files, (*sc).fileCount, rt.name);
            }
        }
        if (ownerCls) {
            if (isStaticCall) {
                meth = VexCheck_findMethodOverload(sc, ownerCls, mname,
                                                   (*callExpr).as.call.args, (*callExpr).as.call.argCount);
            } else {
                meth = VexCheck_findInstanceMethodOverload(sc, ownerCls, mname,
                                                           (*callExpr).as.call.args, (*callExpr).as.call.argCount,
                                                           nullptr);
            }
            if (!meth) {
                meth = VexCheck_findMethod(ownerCls, mname);
            }
        }
    }

    if (!meth) {
        bool isIndirectFn = false;
        if ((*cal).kind == VEX_EXPR_IDENT) {
            readonly VexLocalVar *fv = VexScope_find(sc, (*cal).as.lit);
            if (fv && (*fv).isFnVar) {
                isIndirectFn = true;
            }
        } else if ((*cal).kind == VEX_EXPR_INDEX) {
            isIndirectFn = true;
        } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
            VexInferredType cty = VexCheck_inferType(sc, cal);
            if (cty.isKnown && VexStr_equalsC(cty.name, "fn")) {
                isIndirectFn = true;
            } else {
                readonly VexFile *recvCls = nullptr;
                if ((*(*cal).as.member.object).kind == VEX_EXPR_SELF) {
                    recvCls = (*sc).currentFile;
                } else {
                    VexInferredType rty = VexCheck_inferType(sc, (*cal).as.member.object);
                    if (rty.isKnown && !rty.isSlice) {
                        recvCls = VexCheck_findClass((*sc).files, (*sc).fileCount, rty.name);
                    }
                }
                if (recvCls) {
                    readonly VexField *fld = VexCheck_findField(sc, recvCls, (*cal).as.member.field);
                    if (fld && (*fld).isFnField) {
                        isIndirectFn = true;
                    }
                }
            }
        }
        if (isIndirectFn) {
            bytes argc = (*callExpr).as.call.argCount;
            for (bytes i = 0u; i < argc; i++) {
                readonly VexExpr *ai = (*callExpr).as.call.args[i];
                u32 gi = VexCheck_argLiveGroup(sc, ai);
                for (bytes j = i + 1u; j < argc; j++) {
                    readonly VexExpr *aj = (*callExpr).as.call.args[j];
                    u32 gj = VexCheck_argLiveGroup(sc, aj);
                    if (gi != 0u && gj != 0u && gi == gj) {
                        VexCheck_emitDeconDiag(
                            sc, (u32) (*callExpr).line, (u32) (*callExpr).col,
                            "[ALIAS]: aliasing conflict (ALIAS-004): passing the same live handle twice to an indirect fn(...) call");
                    }
                }
                for (bytes j = 0u; j < argc; j++) {
                    readonly VexExpr *aj = (*callExpr).as.call.args[j];
                    if (i == j || !ai || !aj || (*aj).kind != VEX_EXPR_MEMBER || !(*aj).as.member.object) {
                        continue;
                    }
                    if (!VexCheck_exprsSameOwner(sc, ai, (*aj).as.member.object)) {
                        continue;
                    }
                    VexInferredType ft = VexCheck_inferType(sc, aj);
                    bool isHandleLike = ft.isKnown &&
                                        (ft.isSlice ||
                                         VexCheck_isClassTypeName(sc, ft.name) ||
                                         VexCheck_isPrimWrapperType(sc, ft.name) ||
                                         VexStr_equalsC(ft.name, "string"));
                    if (isHandleLike) {
                        VexCheck_emitDeconDiag(
                            sc, (u32) (*callExpr).line, (u32) (*callExpr).col,
                            "[ALIAS]: aliasing conflict (ALIAS-004): passing owner and its handle field to an indirect fn(...) call");
                    }
                }
            }
        }
        return;
    }
    if (!ownerCls || (*meth).isConstruct || (*meth).isIntrinsic || (*meth).isAbstract || (*meth).isExtern) {
        return;
    }

    readonly VexExpr *effArgs[32];
    bytes effCount = 0u;
    if ((*meth).hasSelf && !isStaticCall) {
        effArgs[effCount] = recvExpr;
        effCount = effCount + 1u;
    }
    for (bytes a = 0u; a < (*callExpr).as.call.argCount && effCount < 32u; a++) {
        effArgs[effCount] = (*callExpr).as.call.args[a];
        effCount = effCount + 1u;
    }

    for (bytes i = 0u; i < effCount && i < (*meth).paramCount; i++) {
        u32 gi = VexCheck_argLiveGroup(sc, effArgs[i]);
        if (gi == 0u) {
            continue;
        }
        for (bytes j = i + 1u; j < effCount && j < (*meth).paramCount; j++) {
            u32 gj = VexCheck_argLiveGroup(sc, effArgs[j]);
            if (gj != 0u && gj == gi) {
                bool mutI = VexCheck_stmtsMutateOrDeconParam(
                    (*sc).files, (*sc).fileCount, ownerCls,
                    (*meth).body, (*meth).bodyCount,
                    (*meth).params[i].name, (*meth).params[i].typeName,
                    (*meth).params[i].isSelf, 0u);
                bool mutJ = VexCheck_stmtsMutateOrDeconParam(
                    (*sc).files, (*sc).fileCount, ownerCls,
                    (*meth).body, (*meth).bodyCount,
                    (*meth).params[j].name, (*meth).params[j].typeName,
                    (*meth).params[j].isSelf, 0u);
                if (mutI || mutJ) {
                    VexCheck_emitDeconDiag(
                        sc, (u32) (*callExpr).line, (u32) (*callExpr).col,
                        "[ALIAS]: aliasing conflict (ALIAS-001): arguments share the same live handle while callee mutates or deconstructs one of them");
                }
            }
        }
    }

    for (bytes i = 0u; i < effCount && i < (*meth).paramCount; i++) {
        if (!effArgs[i]) {
            continue;
        }
        for (bytes j = 0u; j < effCount && j < (*meth).paramCount; j++) {
            if (i == j || !effArgs[j] || (*effArgs[j]).kind != VEX_EXPR_MEMBER ||
                !(*effArgs[j]).as.member.object) {
                continue;
            }
            if (!VexCheck_exprsSameOwner(sc, effArgs[i], (*effArgs[j]).as.member.object)) {
                continue;
            }
            VexInferredType ft = VexCheck_inferType(sc, effArgs[j]);
            bool isHandleLike = ft.isKnown &&
                                (ft.isSlice ||
                                 VexCheck_isClassTypeName(sc, ft.name) ||
                                 VexCheck_isPrimWrapperType(sc, ft.name) ||
                                 VexStr_equalsC(ft.name, "string"));
            if (!isHandleLike) {
                continue;
            }
            if (VexCheck_stmtsMutateOwnerField(
                    (*sc).files, (*sc).fileCount, ownerCls,
                    (*meth).body, (*meth).bodyCount,
                    (*meth).params[i].name, (*meth).params[i].typeName,
                    (*meth).params[i].isSelf, (*effArgs[j]).as.member.field, 0u)) {
                VexCheck_emitDeconDiag(
                    sc, (u32) (*callExpr).line, (u32) (*callExpr).col,
                    "[ALIAS]: aliasing conflict (ALIAS-002): passing owner and its handle field while callee mutates or replaces that field");
            }
        }
    }

    for (bytes i = 0u; i < effCount && i < (*meth).paramCount; i++) {
        if ((*meth).params[i].isSelf || !effArgs[i]) {
            continue;
        }
        u32 gi = VexCheck_argLiveGroup(sc, effArgs[i]);
        if (gi == 0u) {
            continue;
        }
        if (VexCheck_stmtsDeconstructParam(
                (*sc).files, (*sc).fileCount, ownerCls,
                (*meth).body, (*meth).bodyCount,
                (*meth).params[i].name, 0u)) {
            VexScope_markGroupDeconstructed(sc, gi, (*callExpr).line);
        }
    }
}

static bool VexCheck_exprCallsStandaloneDecon(readonly VexFile *files, bytes fileCount,
                                              readonly VexFile *curFile, readonly VexExpr *e, u32 depth);

static bool VexCheck_stmtsHaveStandaloneDecon(readonly VexFile *files, bytes fileCount,
                                              readonly VexFile *curFile,
                                              VexStmt *readonly *stmts, bytes count, u32 depth)
{
    if (!stmts || count == 0u) {
        return false;
    }
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_DECONSTRUCT:
                if (!(*s).as.decon.replacement && !(*s).as.decon.isNullSafe) {
                    return true;
                }
                if (VexCheck_exprCallsStandaloneDecon(files, fileCount, curFile, (*s).as.decon.replacement, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_IF:
                if (VexCheck_stmtsHaveStandaloneDecon(files, fileCount, curFile, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, depth) ||
                    VexCheck_stmtsHaveStandaloneDecon(files, fileCount, curFile, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_WHILE:
                if (VexCheck_stmtsHaveStandaloneDecon(files, fileCount, curFile, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_C:
                if (VexCheck_stmtsHaveStandaloneDecon(files, fileCount, curFile, (*s).as.forC.body, (*s).as.forC.bodyCount, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_IN:
                if (VexCheck_stmtsHaveStandaloneDecon(files, fileCount, curFile, (*s).as.forIn.body, (*s).as.forIn.bodyCount, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_SWITCH:
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    if (VexCheck_stmtsHaveStandaloneDecon(files, fileCount, curFile,
                                                          (*s).as.switchStmt.cases[c].body,
                                                          (*s).as.switchStmt.cases[c].bodyCount, depth)) {
                        return true;
                    }
                }
                break;
            case VEX_STMT_BLOCK:
                if (VexCheck_stmtsHaveStandaloneDecon(files, fileCount, curFile, (*s).as.block.stmts, (*s).as.block.count, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_EXPR:
                if (VexCheck_exprCallsStandaloneDecon(files, fileCount, curFile, (*s).as.exprStmt.expr, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_VAR_DECL:
                if (VexCheck_exprCallsStandaloneDecon(files, fileCount, curFile, (*s).as.varDecl.init, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_ASSIGN:
                if (VexCheck_exprCallsStandaloneDecon(files, fileCount, curFile, (*s).as.assign.value, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_RETURN:
                if (VexCheck_exprCallsStandaloneDecon(files, fileCount, curFile, (*s).as.ret.value, depth)) {
                    return true;
                }
                break;
            default:
                break;
        }
    }
    return false;
}

static bool VexCheck_exprCallsStandaloneDecon(readonly VexFile *files, bytes fileCount,
                                              readonly VexFile *curFile, readonly VexExpr *e, u32 depth)
{
    if (!e || depth >= 6u) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee) {
        readonly VexExpr *cal = (*e).as.call.callee;
        if ((*cal).kind == VEX_EXPR_IDENT && curFile) {
            if (VexCheck_methodHasStandaloneDecon(files, fileCount, curFile, (*cal).as.lit, depth + 1u)) {
                return true;
            }
        } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
            readonly VexExpr *obj = (*cal).as.member.object;
            readonly VexFile *tgtCls = nullptr;
            if ((*obj).kind == VEX_EXPR_SELF) {
                tgtCls = curFile;
            } else if ((*obj).kind == VEX_EXPR_IDENT) {
                tgtCls = VexCheck_findClass(files, fileCount, (*obj).as.lit);
            }
            if (tgtCls && VexCheck_methodHasStandaloneDecon(files, fileCount, tgtCls, (*cal).as.member.field, depth + 1u)) {
                return true;
            }
        }
        for (bytes a = 0u; a < (*e).as.call.argCount; a++) {
            if (VexCheck_exprCallsStandaloneDecon(files, fileCount, curFile, (*e).as.call.args[a], depth)) {
                return true;
            }
        }
    }
    return false;
}

bool VexCheck_methodHasStandaloneDecon(readonly VexFile *files, bytes fileCount,
                                       readonly VexFile *ownerCls, VexStr methName, u32 depth)
{
    if (!ownerCls || depth >= 6u || VexStr_equalsC(methName, "close") ||
        VexCheck_isStdlibPath((*ownerCls).filename)) {
        return false;
    }
    for (bytes m = 0u; m < (*ownerCls).methodCount; m++) {
        readonly VexMethod *meth = &(*ownerCls).methods[m];
        if (!(*meth).isConstruct && !(*meth).isIntrinsic && !(*meth).isAbstract &&
            VexStr_equals((*meth).name, methName)) {
            if (VexCheck_stmtsHaveStandaloneDecon(files, fileCount, ownerCls, (*meth).body, (*meth).bodyCount, depth)) {
                return true;
            }
        }
    }
    return false;
}
#include <ctype.h>
#include <math.h>
#include <stdarg.h>

fn VexCheck_stmts(VexScope *sc, VexStmt *readonly *stmts, bytes count)
{
    bytes savedCount = (*sc).count;
    (*sc).scopeDepth = (*sc).scopeDepth + 1u;
    bool blockTerminated = false;
    bool warnedUnreachable = false;
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        if (blockTerminated && !warnedUnreachable) {
            vex_warn_w_dead_005_unreachable_statement((*sc).filename, (u32)((*s).line), (u32)((*s).col));
            warnedUnreachable = true;
        }
        if ((*s).kind == VEX_STMT_RETURN || (*s).kind == VEX_STMT_BREAK || (*s).kind == VEX_STMT_CONTINUE ||
            ((*s).kind == VEX_STMT_EXPR && VexCheck_isSystemCrashCall((*s).as.exprStmt.expr))) {
            blockTerminated = true;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL: {
                if ((*s).as.varDecl.isFnVar) {
                    if (VexCheck_isReservedIdent((*s).as.varDecl.varName)) {
                        vex_err_lex_004_variable_shadows_reserved_primitive_type((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)));
                        (*sc).hadError = true;
                    }
                    if (VexScope_findInCurrentScope(sc, (*s).as.varDecl.varName)) {
                        vex_err_scope_duplicate_local_variable_same_scope((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)));
                        (*sc).hadError = true;
                    } else {
                        VexLocalVar *outerFnV = VexScope_find(sc, (*s).as.varDecl.varName);
                        if (outerFnV) {
                            vex_warn_w_shadow_001_local_variable_shadows_outer_local((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)), (u32)((*outerFnV).declLine));
                        } else if ((*sc).currentFile && VexCheck_findField(sc, (*sc).currentFile, (*s).as.varDecl.varName)) {
                            vex_warn_w_shadow_002_local_variable_shadows_struct_field((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)), VexStr_fromParts((*(*sc).currentFile).className.data, (bytes)((i32) (*(*sc).currentFile).className.len)));
                        } else if ((*sc).currentFile && VexCheck_findModVar((*sc).currentFile, (*s).as.varDecl.varName)) {
                            vex_warn_w_shadow_002_local_variable_shadows_module_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)), VexStr_fromParts((*(*sc).currentFile).className.data, (bytes)((i32) (*(*sc).currentFile).className.len)));
                        }
                    }
                    if ((*s).as.varDecl.isAtomic) {
                        vex_err_atomic_atomic_not_valid_function_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)));
                        (*sc).hadError = true;
                    }
                    if ((*s).as.varDecl.init &&
                        (*(*s).as.varDecl.init).kind == VEX_EXPR_EMPTY_BLOCK &&
                        !(*s).as.varDecl.hasIntention) {
                        vex_warn_empty_empty_anonymous_function_without_intention((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                    }
                    if ((*s).as.varDecl.init &&
                        (*(*s).as.varDecl.init).kind == VEX_EXPR_LAMBDA) {
                        readonly VexExpr *lam = (*s).as.varDecl.init;
                        if (!(*s).as.varDecl.fnVariadic &&
                            (*lam).as.lambda.paramCount != (*s).as.varDecl.fnParamCount) {
                            vex_err_arity_lambda_has_parameter_but_expects((*sc).filename, (u32)((*lam).line), (u32)((*lam).col), (bytes)((*lam).as.lambda.paramCount), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)), (bytes)((*s).as.varDecl.fnParamCount));
                            (*sc).hadError = true;
                        }
                        for (bytes p = 0u; p < (*lam).as.lambda.paramCount; p++) {
                            if ((*lam).as.lambda.params[p].typeName.len == 0u) {
                                vex_err_type_could_not_infer_type_lambda((*sc).filename, (u32)((*lam).line), (u32)((*lam).col), VexStr_fromParts((*lam).as.lambda.params[p].name.data, (bytes)((i32) (*lam).as.lambda.params[p].name.len)));
                                (*sc).hadError = true;
                            }
                        }
                    }
                    VexCheck_exprLiveness(sc, (*s).as.varDecl.init);
                    bool initNull = !(*s).as.varDecl.init ||
                                    ((*(*s).as.varDecl.init).kind == VEX_EXPR_NULL);
                    VexStr fnTag = VexStr_fromC("fn");
                    VexScope_add(sc,
                                 (*s).as.varDecl.varName,
                                 fnTag, false,
                                 (*s).as.varDecl.isFinal,
                                 false, false, initNull, 0u,
                                 (*s).line);
                    VexLocalVar *added = &(*sc).vars[(*sc).count - 1u];
                    (*added).isFnVar = true;
                    (*added).fnVariadic = (*s).as.varDecl.fnVariadic;
                    (*added).fnReturnType = (*s).as.varDecl.fnReturnType;
                    (*added).fnParamTypes = (*s).as.varDecl.fnParamTypes;
                    (*added).fnParamSlices = (*s).as.varDecl.fnParamSlices;
                    (*added).fnParamCount = (*s).as.varDecl.fnParamCount;
                    break;
                }
                if (VexCheck_isReservedIdent((*s).as.varDecl.varName)) {
                    vex_err_lex_004_variable_shadows_reserved_primitive_type((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)));
                    (*sc).hadError = true;
                }
                if (VexScope_findInCurrentScope(sc, (*s).as.varDecl.varName)) {
                    vex_err_scope_duplicate_local_variable_same_scope((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)));
                    (*sc).hadError = true;
                } else {
                    VexLocalVar *outerV = VexScope_find(sc, (*s).as.varDecl.varName);
                    if (outerV) {
                        vex_warn_w_shadow_001_local_variable_shadows_outer_local((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)), (u32)((*outerV).declLine));
                    } else if ((*sc).currentFile && VexCheck_findField(sc, (*sc).currentFile, (*s).as.varDecl.varName)) {
                        vex_warn_w_shadow_002_local_variable_shadows_struct_field((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)), VexStr_fromParts((*(*sc).currentFile).className.data, (bytes)((i32) (*(*sc).currentFile).className.len)));
                    } else if ((*sc).currentFile && VexCheck_findModVar((*sc).currentFile, (*s).as.varDecl.varName)) {
                        vex_warn_w_shadow_002_local_variable_shadows_module_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)), VexStr_fromParts((*(*sc).currentFile).className.data, (bytes)((i32) (*(*sc).currentFile).className.len)));
                    }
                }
                if (!(*s).as.varDecl.isFnVar && (*s).as.varDecl.typeName.len > 0u &&
                    !vex_overseer_is_known_type((*sc).overseer, (*sc).currentFile, (*s).as.varDecl.typeName)) {
                    vex_err_type_unknown_type((*sc).filename, (u32)((*s).line),
                                              VexStr_fromParts((*s).as.varDecl.typeName.data, (bytes)((i32) (*s).as.varDecl.typeName.len)));
                    (*sc).hadError = true;
                }
                if ((*s).as.varDecl.genericArgCount > 0u) {
                    VexCheck_checkGenericArity(sc, (*s).as.varDecl.typeName,
                                               (*s).as.varDecl.genericArgCount, (*s).line, (*s).col);
                    VexCheck_checkGenericBounds(sc, (*s).as.varDecl.typeName, (*s).as.varDecl.genericArgs,
                                                (*s).as.varDecl.genericArgCount, (*s).line, (*s).col);
                }

                if ((*s).as.varDecl.isAtomic &&
                    !VexCheck_isScalarAtomicType((*s).as.varDecl.typeName, (*s).as.varDecl.isSlice)) {
                    vex_err_atomic_atomic_only_valid_scalar_numeric((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.typeName.data, (bytes)((i32) (*s).as.varDecl.typeName.len)), (*s).as.varDecl.isSlice ? "[]" : "");
                    (*sc).hadError = true;
                }
                bool prevExpectUtf8View = (*sc).expectUtf8ViewSlice;
                bool prevDeclHasExp = (*sc).hasExpectedRet;
                VexStr prevDeclExpTy = (*sc).expectedRetType;
                bool prevDeclExpSl = (*sc).expectedRetIsSlice;
                if ((*s).as.varDecl.isSlice && VexStr_equalsC((*s).as.varDecl.typeName, "utf8") &&
                    (*s).as.varDecl.init && (*(*s).as.varDecl.init).kind == VEX_EXPR_SLICE) {
                    (*sc).expectUtf8ViewSlice = true;
                }
                if ((*s).as.varDecl.typeName.len > 0u) {
                    (*sc).expectedRetType = (*s).as.varDecl.typeName;
                    (*sc).expectedRetIsSlice = (*s).as.varDecl.isSlice;
                    (*sc).hasExpectedRet = true;
                }
                VexCheck_exprLiveness(sc, (*s).as.varDecl.init);
                if (!(*s).as.varDecl.init) {
                    (*sc).expectUtf8ViewSlice = prevExpectUtf8View;
                    (*sc).hasExpectedRet = prevDeclHasExp;
                    (*sc).expectedRetType = prevDeclExpTy;
                    (*sc).expectedRetIsSlice = prevDeclExpSl;
                }
                if ((*s).as.varDecl.isAtomic && (*s).as.varDecl.init &&
                    !VexCheck_exprIsAtomic((*s).as.varDecl.init)) {
                    vex_err_atomic_initializing_atomic_non_atomic_value((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)));
                    (*sc).hadError = true;
                }
                if ((*s).as.varDecl.init) {
                    VexCheck_checkIntLitRange(sc, (*s).as.varDecl.typeName, (*s).as.varDecl.isSlice,
                                              (*s).as.varDecl.init, (*s).line, (*s).col);
                    VexCheck_checkFloatLitInf(sc, (*s).as.varDecl.typeName, (*s).as.varDecl.isSlice,
                                              (*s).as.varDecl.init, (*s).line, (*s).col);
                    u32 varUtfCap = 0u;
                    if (!(*s).as.varDecl.isSlice &&
                        vex_prim_is_varutf((*s).as.varDecl.typeName, &varUtfCap, nullptr) &&
                        (*(*s).as.varDecl.init).kind == VEX_EXPR_STRING) {
                        bytes litLen = VexCheck_strLitByteLen((*(*s).as.varDecl.init).as.lit);
                        if (litLen > (bytes) varUtfCap) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                              "[VARUTF] string literal of length %llu exceeds %.*s capacity %u",
                                              (unsigned long long) litLen,
                                              (int)(*s).as.varDecl.typeName.len, (*s).as.varDecl.typeName.data,
                                              varUtfCap);
                            (*sc).hadError = true;
                        }
                    }
                    bool isRangeLitInit = !(*s).as.varDecl.isSlice &&
                                          VexStr_equalsC((*s).as.varDecl.typeName, "range") &&
                                          VexCheck_validateRangeLit(sc, (*s).as.varDecl.init);
                    VexInferredType rhsTy = VexCheck_inferType(sc, (*s).as.varDecl.init);
                    bool initCompat = isRangeLitInit
                                          ? true
                                          : ((!(*s).as.varDecl.isSlice &&
                                              VexCheck_isCoexistType((*s).as.varDecl.typeName) &&
                                              (*s).as.varDecl.genericArgCount > 0u)
                                                 ? VexCheck_coexistAccepts(sc, (*s).as.varDecl.genericArgs,
                                                                           (*s).as.varDecl.genericArgCount, rhsTy)
                                                 : ((!(*s).as.varDecl.isSlice &&
                                                     VexCheck_isTryType((*s).as.varDecl.typeName) &&
                                                     (*s).as.varDecl.genericArgCount > 0u)
                                                        ? VexCheck_tryAccepts(sc, (*s).as.varDecl.genericArgs,
                                                                              (*s).as.varDecl.genericArgCount, rhsTy)
                                                        : VexCheck_typesCompatible(sc, (*s).as.varDecl.typeName,
                                                                                   (*s).as.varDecl.isSlice, rhsTy)));
                    (*sc).expectUtf8ViewSlice = prevExpectUtf8View;
                    (*sc).hasExpectedRet = prevDeclHasExp;
                    (*sc).expectedRetType = prevDeclExpTy;
                    (*sc).expectedRetIsSlice = prevDeclExpSl;
                    if (!initCompat) {
                        bool isEnumErr = VexCheck_isEnumType(sc, (*s).as.varDecl.typeName) ||
                                         VexCheck_isEnumType(sc, rhsTy.name);
                        if (isEnumErr) { vex_err_enum_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.typeName.data, (bytes)((i32) (*s).as.varDecl.typeName.len)), (*s).as.varDecl.isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); } else { vex_err_cast_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.typeName.data, (bytes)((i32) (*s).as.varDecl.typeName.len)), (*s).as.varDecl.isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); }
                        (*sc).hadError = true;
                    } else if ((*s).as.varDecl.genericArgCount > 0u &&
                               (*(*s).as.varDecl.init).kind == VEX_EXPR_CALL &&
                               (*(*s).as.varDecl.init).as.call.callee &&
                               (*(*(*s).as.varDecl.init).as.call.callee).kind == VEX_EXPR_IDENT) {
                        readonly VexExpr *initCall = (*s).as.varDecl.init;
                        VexStr subName = (*(*initCall).as.call.callee).as.lit;
                        readonly VexFile *subCls = VexCheck_findClass((*sc).files, (*sc).fileCount, subName);
                        if (subCls && (*subCls).genericParamCount > 0u &&
                            VexCheck_isSubclassOf(sc, subName, (*s).as.varDecl.typeName)) {
                            if ((*initCall).as.call.genericArgCount == 0u) {
                                for (bytes g = 0u; g < (*s).as.varDecl.genericArgCount; g++) {
                                    if (VexStr_equalsC((*s).as.varDecl.genericArgs[g], "any")) {
                                        vex_err_generic_cannot_infer_concrete_type_argument((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts(subName.data, (bytes)((i32) subName.len)), VexStr_fromParts((*s).as.varDecl.typeName.data, (bytes)((i32) (*s).as.varDecl.typeName.len)), VexStr_fromParts(subName.data, (bytes)((i32) subName.len)));
                                        (*sc).hadError = true;
                                        break;
                                    }
                                }
                            } else {
                                bytes cmpN = (*s).as.varDecl.genericArgCount < (*initCall).as.call.genericArgCount
                                             ? (*s).as.varDecl.genericArgCount : (*initCall).as.call.genericArgCount;
                                for (bytes g = 0u; g < cmpN; g++) {
                                    if (!VexStr_equalsC((*s).as.varDecl.genericArgs[g], "any") &&
                                        !VexStr_equals((*s).as.varDecl.genericArgs[g], (*initCall).as.call.genericArgs[g])) {
                                        vex_err_generic_generic_type_argument_mismatch_expected((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.genericArgs[g].data, (bytes)((i32) (*s).as.varDecl.genericArgs[g].len)), VexStr_fromParts((*initCall).as.call.genericArgs[g].data, (bytes)((i32) (*initCall).as.call.genericArgs[g].len)));
                                        (*sc).hadError = true;
                                    }
                                }
                            }
                        }
                    }
                    VexCheck_checkArrayCtorDims(sc, (*s).as.varDecl.typeName,
                                                (*s).as.varDecl.genericArgs,
                                                (*s).as.varDecl.genericArgCount,
                                                (*s).as.varDecl.isSlice,
                                                (*s).as.varDecl.init,
                                                (u32) (*s).line, (u32) (*s).col);
                }
                u32 groupId = 0u;
                bool initNull = false;
                if (!(*s).as.varDecl.init && !(*s).as.varDecl.isSlice &&
                    VexCheck_isClassTypeName(sc, (*s).as.varDecl.typeName)) {
                    initNull = true;
                } else if ((*s).as.varDecl.init) {
                    if ((*(*s).as.varDecl.init).kind == VEX_EXPR_NULL &&
                        !(!(*s).as.varDecl.isSlice && VexCheck_isPrimWrapperType(sc, (*s).as.varDecl.typeName))) {
                        initNull = true;
                    } else if ((*(*s).as.varDecl.init).kind == VEX_EXPR_IDENT) {
                        VexLocalVar *srcVar = VexScope_find(sc, (*(*s).as.varDecl.init).as.lit);
                        bool lhsIsOwnedWrapper = !(*s).as.varDecl.isSlice &&
                                                 (VexStr_equalsC((*s).as.varDecl.typeName, "virtual") ||
                                                  VexStr_equalsC((*s).as.varDecl.typeName, "mail") ||
                                                  VexStr_equalsC((*s).as.varDecl.typeName, "secure") ||
                                                  VexStr_equalsC((*s).as.varDecl.typeName, "transient") ||
                                                  VexStr_equalsC((*s).as.varDecl.typeName, "paged"));
                        bool unwrappingPrim = srcVar && !(*srcVar).isSlice &&
                                              VexCheck_isPrimWrapperType(sc, (*srcVar).typeName) &&
                                              !VexStr_equals((*srcVar).typeName, (*s).as.varDecl.typeName);
                        if (srcVar && !lhsIsOwnedWrapper && !unwrappingPrim &&
                            ((*srcVar).isSlice ||
                             VexCheck_isClassTypeName(sc, (*srcVar).typeName) ||
                             VexCheck_isPrimWrapperType(sc, (*srcVar).typeName))) {
                            groupId = (*srcVar).liveGroupId;
                            initNull = (*srcVar).isNullKnown;
                        }
                    } else if ((*(*s).as.varDecl.init).kind == VEX_EXPR_SLICE &&
                               (*(*s).as.varDecl.init).as.slice.object &&
                               (*(*(*s).as.varDecl.init).as.slice.object).kind == VEX_EXPR_IDENT) {
                        VexLocalVar *srcVar = VexScope_find(sc, (*(*(*s).as.varDecl.init).as.slice.object).as.lit);
                        if (srcVar) {
                            groupId = (*srcVar).liveGroupId;
                        }
                    }
                }

                VexScope_add(sc,
                             (*s).as.varDecl.varName,
                             (*s).as.varDecl.typeName,
                             (*s).as.varDecl.isSlice,
                             (*s).as.varDecl.isFinal,
                             (*s).as.varDecl.isAtomic,
                             false, initNull, groupId,
                             (*s).line);
                if ((*sc).count > 0u) {
                    (*sc).vars[(*sc).count - 1u].genericArgs = (*s).as.varDecl.genericArgs;
                    (*sc).vars[(*sc).count - 1u].genericArgCount = (*s).as.varDecl.genericArgCount;
                }
                break;
            }

            case VEX_STMT_ASSIGN:
                if (!(*s).as.assign.target) {
                    break;
                }
                {
                    bool prevAssignUtf8View = (*sc).expectUtf8ViewSlice;
                    if ((*(*s).as.assign.target).kind == VEX_EXPR_IDENT && (*s).as.assign.value) {
                        VexLocalVar *av = VexScope_find(sc, (*(*s).as.assign.target).as.lit);
                        if (av && (*(*s).as.assign.value).kind == VEX_EXPR_SLICE &&
                            (*av).isSlice && VexStr_equalsC((*av).typeName, "utf8")) {
                            (*sc).expectUtf8ViewSlice = true;
                        }
                        if (av && (*av).isFnVar && (*(*s).as.assign.value).kind == VEX_EXPR_LAMBDA) {
                            VexExpr *lam = (*s).as.assign.value;
                            for (bytes lp = 0u; lp < (*lam).as.lambda.paramCount && lp < (*av).fnParamCount; lp++) {
                                if ((*lam).as.lambda.params[lp].typeName.len == 0u) {
                                    (*lam).as.lambda.params[lp].typeName = (*av).fnParamTypes[lp];
                                }
                            }
                            if ((*lam).as.lambda.returnType.len == 0u && (*av).fnReturnType.len > 0u) {
                                (*lam).as.lambda.returnType = (*av).fnReturnType;
                            }
                        }
                    }
                    bool prevAssignHasExp = (*sc).hasExpectedRet;
                    VexStr prevAssignExpTy = (*sc).expectedRetType;
                    bool prevAssignExpSl = (*sc).expectedRetIsSlice;
                    bool isBareScalarBitAssign = false;
                    if ((*s).as.assign.target && (*(*s).as.assign.target).kind == VEX_EXPR_INDEX) {
                        VexInferredType bOt = VexCheck_inferType(sc, (*(*s).as.assign.target).as.index.object);
                        if (bOt.isKnown && !bOt.isSlice && VexCheck_scalarBitLaneBits(bOt.name) > 0u) {
                            isBareScalarBitAssign = true;
                        }
                    }
                    if ((*s).as.assign.op == VEX_TOK_ASSIGN && (*s).as.assign.target && !isBareScalarBitAssign) {
                        VexInferredType tgtExp = VexCheck_inferType(sc, (*s).as.assign.target);
                        if (tgtExp.isKnown && tgtExp.name.len > 0u) {
                            (*sc).expectedRetType = tgtExp.name;
                            (*sc).expectedRetIsSlice = tgtExp.isSlice;
                            (*sc).hasExpectedRet = true;
                        }
                    }
                    VexCheck_exprLiveness(sc, (*s).as.assign.value);
                    (*sc).hasExpectedRet = prevAssignHasExp;
                    (*sc).expectedRetType = prevAssignExpTy;
                    (*sc).expectedRetIsSlice = prevAssignExpSl;
                    (*sc).expectUtf8ViewSlice = prevAssignUtf8View;
                }
                {
                    readonly VexExpr *atgt = (*s).as.assign.target;
                    bool isExplicitBitViewAssign = (*atgt).kind == VEX_EXPR_CAST && !(*atgt).as.cast.isDiscard &&
                        !(*atgt).as.cast.isAtomicCast && !(*atgt).as.cast.isSlice &&
                        vex_prim_is_bits((*atgt).as.cast.typeName) &&
                        (*atgt).as.cast.operand && (*(*atgt).as.cast.operand).kind == VEX_EXPR_INDEX;
                    bool isBareBitViewAssign = false;
                    VexInferredType bareBaseTy;
                    memset(&bareBaseTy, 0, sizeof(bareBaseTy));
                    if (!isExplicitBitViewAssign && (*atgt).kind == VEX_EXPR_INDEX) {
                        bareBaseTy = VexCheck_inferType(sc, (*atgt).as.index.object);
                        if (bareBaseTy.isKnown && !bareBaseTy.isSlice &&
                            VexCheck_scalarBitLaneBits(bareBaseTy.name) > 0u) {
                            isBareBitViewAssign = true;
                        }
                    }
                    if (isExplicitBitViewAssign || isBareBitViewAssign) {
                        if ((*s).as.assign.op != VEX_TOK_ASSIGN) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                              "[BIT-VIEW] only plain '=' assignment is supported on bit-lane views");
                            (*sc).hadError = true;
                        }
                        readonly VexExpr *idxExpr = isExplicitBitViewAssign ? (*atgt).as.cast.operand : atgt;
                        readonly VexExpr *base = (*idxExpr).as.index.object;
                        VexStr laneTy = isExplicitBitViewAssign ? (*atgt).as.cast.typeName : VexStr_fromC("bit1");
                        u32 baseBits = 0u;
                        if (isExplicitBitViewAssign) {
                            VexCheck_exprLiveness(sc, atgt);
                            VexInferredType ebt = VexCheck_inferType(sc, base);
                            baseBits = (ebt.isKnown && !ebt.isSlice) ? VexCheck_scalarBitLaneBits(ebt.name) : 0u;
                        } else {
                            baseBits = VexCheck_scalarBitLaneBits(bareBaseTy.name);
                            VexCheck_exprLiveness(sc, base);
                            bool prevInIdx = (*sc).inIndexExpr;
                            (*sc).inIndexExpr = true;
                            VexCheck_exprLiveness(sc, (*idxExpr).as.index.index);
                            VexInferredType it = VexCheck_inferType(sc, (*idxExpr).as.index.index);
                            (*sc).inIndexExpr = prevInIdx;
                            if (it.isKnown && (it.isSlice || (!VexCheck_isIntType(it.name) &&
                                                              !VexStr_equalsC(it.name, "int_lit") &&
                                                              !VexStr_equalsC(it.name, "utf8")))) {
                                vex_err_index_index_expression_must_integer_type((*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                                                                 VexStr_fromParts(it.name.data, (bytes)((i32) it.name.len)),
                                                                                 it.isSlice ? "[]" : "");
                                (*sc).hadError = true;
                            }
                            VexInferredType rt0 = VexCheck_inferType(sc, (*s).as.assign.value);
                            if (rt0.isKnown && !rt0.isSlice &&
                                !VexStr_equalsC(rt0.name, "int_lit") &&
                                !VexStr_equalsC(rt0.name, "float_lit")) {
                                VexStr mapped = VexCheck_bitLaneTypeForTarget(rt0.name, baseBits);
                                if (mapped.len > 0u) {
                                    laneTy = mapped;
                                } else {
                                    vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                                      "[BIT-VIEW] cannot assign %.*s to %u-bit scalar '%.*s' bit-lane",
                                                      (int) rt0.name.len, rt0.name.data, baseBits,
                                                      (int) bareBaseTy.name.len, bareBaseTy.name.data);
                                    (*sc).hadError = true;
                                }
                            }
                        }
                        if (base && (*base).kind == VEX_EXPR_IDENT) {
                            VexLocalVar *bv = VexScope_find(sc, (*base).as.lit);
                            if (bv) {
                                if ((*bv).isFinal || (!(*bv).isSlice && VexCheck_isFinalWrapperType(sc, (*bv).typeName))) {
                                    vex_err_final_cannot_reassign_final_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                                                                 VexStr_fromParts((*bv).name.data, (bytes)((i32) (*bv).name.len)));
                                    (*sc).hadError = true;
                                }
                            } else if ((*sc).currentFile) {
                                readonly VexModuleVar *bmv = VexCheck_findModVar((*sc).currentFile, (*base).as.lit);
                                if (bmv && (*bmv).isFinal) {
                                    vex_err_final_cannot_reassign_final_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                                                                 VexStr_fromParts((*bmv).name.data, (bytes)((i32) (*bmv).name.len)));
                                    (*sc).hadError = true;
                                }
                            }
                        } else if (base && (*base).kind == VEX_EXPR_MEMBER) {
                            VexCheck_checkFinalMemberMutation(sc, base, (*s).line, (*s).col);
                        } else {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                              "[BIT-VIEW] bit-lane assignment target must be a mutable variable or field");
                            (*sc).hadError = true;
                        }
                        u32 laneW = VexCheck_bitLaneWidth(laneTy);
                        if (isBareBitViewAssign && baseBits > 0u && laneW > 0u && (baseBits % laneW) == 0u) {
                            u32 lanes = baseBits / laneW;
                            i64 cIdx = 0;
                            if (VexCheck_evalConstIntWithLast((*idxExpr).as.index.index, (i64)(lanes - 1u), &cIdx) &&
                                (cIdx < 0 || cIdx >= (i64) lanes)) {
                                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                                  "[BIT-VIEW] bit-lane index %lld out of bounds for %u-bit scalar divided into %u %.*s lanes (0..%u)",
                                                  (long long) cIdx, baseBits, lanes,
                                                  (int) laneTy.len, laneTy.data,
                                                  lanes - 1u);
                                (*sc).hadError = true;
                            } else if (lanes == 1u) {
                                vex_diag_emit_raw(VEX_DIAG_WARN, (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                                  "%s:%u:%u: warning [W-BIT-VIEW]: redundant single-lane index [0] on %u-bit scalar '%.*s' (%.*s already covers the full value)\n",
                                                  (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                                  baseBits, (int) bareBaseTy.name.len, bareBaseTy.name.data,
                                                  (int) laneTy.len, laneTy.data);
                            }
                        }
                        i64 rhsConst = 0;
                        if (laneW > 0u && VexCheck_evalConstInt((*s).as.assign.value, &rhsConst)) {
                            if (rhsConst < 0 || (laneW < 64u && (u64) rhsConst >= (1ULL << laneW))) {
                                u64 maxV = (laneW == 64u) ? ~(u64)0u : ((1ULL << laneW) - 1ULL);
                                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                                  "[BIT-VIEW] value %lld out of range for %.*s lane (0..%llu)",
                                                  (long long) rhsConst,
                                                  (int) laneTy.len, laneTy.data,
                                                  (unsigned long long) maxV);
                                (*sc).hadError = true;
                            }
                        } else {
                            VexInferredType rt = VexCheck_inferType(sc, (*s).as.assign.value);
                            if (rt.isKnown && (rt.isSlice || (!VexCheck_isIntType(rt.name) &&
                                                              !VexCheck_isFloatType(rt.name) &&
                                                              !vex_prim_is_bits(rt.name) &&
                                                              !VexStr_equalsC(rt.name, "bool") &&
                                                              !VexStr_equalsC(rt.name, "int_lit") &&
                                                              !VexStr_equalsC(rt.name, "utf8") &&
                                                              !VexStr_equalsC(rt.name, "rgba8")))) {
                                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                                  "[BIT-VIEW] cannot assign %.*s%s to %.*s bit-lane",
                                                  (int)rt.name.len, rt.name.data, rt.isSlice ? "[]" : "",
                                                  (int) laneTy.len, laneTy.data);
                                (*sc).hadError = true;
                            }
                        }
                        break;
                    }
                }
                if ((*s).as.assign.op != VEX_TOK_ASSIGN) {
                    VexInferredType ctgt = VexCheck_inferType(sc, (*s).as.assign.target);
                    if (ctgt.isKnown && !ctgt.isSlice && vex_prim_is_bits(ctgt.name)) {
                        vex_err_op_unary_requires_numeric_operand_got((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts(ctgt.name.data, (bytes)((i32) ctgt.name.len)), "");
                        (*sc).hadError = true;
                    }
                }
                if ((*(*s).as.assign.target).kind == VEX_EXPR_IDENT) {
                    VexLocalVar *v = VexScope_find(sc, (*(*s).as.assign.target).as.lit);
                    if (v) {
                        if ((*v).isFinal || (!(*v).isSlice && VexCheck_isFinalWrapperType(sc, (*v).typeName))) {
                            vex_err_final_cannot_reassign_final_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                            (*sc).hadError = true;
                        }
                        if ((*v).isAtomic && (*s).as.assign.op == VEX_TOK_ASSIGN &&
                            !VexCheck_exprIsAtomic((*s).as.assign.value)) {
                            vex_err_atomic_assigning_non_atomic_value_atomic((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                            (*sc).hadError = true;
                        }
                        if ((*s).as.assign.op == VEX_TOK_SLASH_ASSIGN || (*s).as.assign.op == VEX_TOK_PERCENT_ASSIGN) {
                            i64 rhsInt = 0;
                            if (VexCheck_evalConstInt((*s).as.assign.value, &rhsInt) && rhsInt == 0) {
                                vex_err_div_zero_compound_division_modulo_constant_zero((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                                (*sc).hadError = true;
                            }
                        } else if ((*s).as.assign.op == VEX_TOK_SHL_ASSIGN || (*s).as.assign.op == VEX_TOK_SHR_ASSIGN) {
                            i64 shAmt = 0;
                            if (VexCheck_evalConstInt((*s).as.assign.value, &shAmt)) {
                                u32 width = VexCheck_intBitWidth((*v).typeName);
                                if (width == 0u) { width = 64u; }
                                if (shAmt < 0 || (u64) shAmt >= (u64) width) {
                                    vex_err_shift_shift_count_out_range_bit((*sc).filename, (u32)((*s).line), (u32)((*s).col), (i64)((long long) shAmt), (u32)(width));
                                    (*sc).hadError = true;
                                }
                            }
                        }
                        if ((*s).as.assign.op != VEX_TOK_ASSIGN) {
                            (*v).wasRead = true;
                        }
                        if ((*s).as.assign.op == VEX_TOK_ASSIGN && (*s).as.assign.value &&
                            (*(*s).as.assign.value).kind == VEX_EXPR_IDENT &&
                            VexStr_equals((*(*s).as.assign.value).as.lit, (*v).name)) {
                            vex_warn_w_empty_004_self_assignment_has_no_effect((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                        } else if ((*s).as.assign.op == VEX_TOK_PLUS_ASSIGN || (*s).as.assign.op == VEX_TOK_MINUS_ASSIGN ||
                                   (*s).as.assign.op == VEX_TOK_PIPE_ASSIGN || (*s).as.assign.op == VEX_TOK_CARET_ASSIGN ||
                                   (*s).as.assign.op == VEX_TOK_SHL_ASSIGN || (*s).as.assign.op == VEX_TOK_SHR_ASSIGN) {
                            i64 rhsZero = 0;
                            if (VexCheck_evalConstIntUnwrap((*s).as.assign.value, &rhsZero) && rhsZero == 0) {
                                vex_warn_w_empty_004_compound_assignment_0_has_no((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                            }
                        } else if ((*s).as.assign.op == VEX_TOK_STAR_ASSIGN || (*s).as.assign.op == VEX_TOK_SLASH_ASSIGN) {
                            i64 rhsOne = 0;
                            if (VexCheck_evalConstIntUnwrap((*s).as.assign.value, &rhsOne) && rhsOne == 1) {
                                vex_warn_w_empty_004_compound_assignment_1_has_no((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                            }
                        }
                        if (((*v).isAtomic || (!(*v).isSlice && VexStr_equalsC((*v).typeName, "atomic"))) &&
                            (*s).as.assign.op == VEX_TOK_ASSIGN && (*s).as.assign.value &&
                            (*(*s).as.assign.value).kind == VEX_EXPR_BINARY &&
                            (*(*s).as.assign.value).as.binary.left &&
                            (*(*(*s).as.assign.value).as.binary.left).kind == VEX_EXPR_IDENT &&
                            VexStr_equals((*(*(*s).as.assign.value).as.binary.left).as.lit, (*v).name)) {
                            vex_warn_w_thread_002_non_atomic_read_modify_write((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                        }
                        if ((*s).as.assign.op == VEX_TOK_ASSIGN) {
                            VexCheck_checkIntLitRange(sc, (*v).typeName, (*v).isSlice,
                                                      (*s).as.assign.value, (*s).line, (*s).col);
                            VexCheck_checkFloatLitInf(sc, (*v).typeName, (*v).isSlice,
                                                      (*s).as.assign.value, (*s).line, (*s).col);
                            u32 aVarUtfCap = 0u;
                            if (!(*v).isSlice && vex_prim_is_varutf((*v).typeName, &aVarUtfCap, nullptr) &&
                                (*s).as.assign.value && (*(*s).as.assign.value).kind == VEX_EXPR_STRING) {
                                bytes litLen = VexCheck_strLitByteLen((*(*s).as.assign.value).as.lit);
                                if (litLen > (bytes) aVarUtfCap) {
                                    vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                                      "[VARUTF] string literal of length %llu exceeds %.*s capacity %u",
                                                      (unsigned long long) litLen,
                                                      (int)(*v).typeName.len, (*v).typeName.data,
                                                      aVarUtfCap);
                                    (*sc).hadError = true;
                                }
                            }
                            bool prevAC = (*sc).expectUtf8ViewSlice;
                            bool prevLocExp = (*sc).hasExpectedRet;
                            VexStr prevLocExpTy = (*sc).expectedRetType;
                            bool prevLocExpSl = (*sc).expectedRetIsSlice;
                            if ((*v).isSlice && VexStr_equalsC((*v).typeName, "utf8") &&
                                (*s).as.assign.value && (*(*s).as.assign.value).kind == VEX_EXPR_SLICE) {
                                (*sc).expectUtf8ViewSlice = true;
                            }
                            if ((*v).typeName.len > 0u) {
                                (*sc).expectedRetType = (*v).typeName;
                                (*sc).expectedRetIsSlice = (*v).isSlice;
                                (*sc).hasExpectedRet = true;
                            }
                            bool isRangeLitAssign = !(*v).isSlice &&
                                                    VexStr_equalsC((*v).typeName, "range") &&
                                                    VexCheck_validateRangeLit(sc, (*s).as.assign.value);
                            VexInferredType rhsTy = VexCheck_inferType(sc, (*s).as.assign.value);
                            (*sc).hasExpectedRet = prevLocExp;
                            (*sc).expectedRetType = prevLocExpTy;
                            (*sc).expectedRetIsSlice = prevLocExpSl;
                            bool assignCompat = isRangeLitAssign
                                                    ? true
                                                    : ((!(*v).isSlice && VexCheck_isCoexistType((*v).typeName) &&
                                                        (*v).genericArgCount > 0u)
                                                           ? VexCheck_coexistAccepts(sc, (*v).genericArgs,
                                                                                     (*v).genericArgCount, rhsTy)
                                                           : ((!(*v).isSlice && VexCheck_isTryType((*v).typeName) &&
                                                               (*v).genericArgCount > 0u)
                                                                  ? VexCheck_tryAccepts(sc, (*v).genericArgs,
                                                                                        (*v).genericArgCount, rhsTy)
                                                                  : VexCheck_typesCompatible(sc, (*v).typeName, (*v).isSlice, rhsTy)));
                            (*sc).expectUtf8ViewSlice = prevAC;
                            if (!assignCompat) {
                                bool isEnumErr = VexCheck_isEnumType(sc, (*v).typeName) ||
                                                 VexCheck_isEnumType(sc, rhsTy.name);
                                if (isEnumErr) { vex_err_enum_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).typeName.data, (bytes)((i32) (*v).typeName.len)), (*v).isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); } else { vex_err_cast_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).typeName.data, (bytes)((i32) (*v).typeName.len)), (*v).isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); }
                                (*sc).hadError = true;
                            }
                            VexCheck_checkArrayCtorDims(sc, (*v).typeName, (*v).genericArgs,
                                                        (*v).genericArgCount, (*v).isSlice,
                                                        (*s).as.assign.value,
                                                        (u32) (*s).line, (u32) (*s).col);
                            (*v).state = VEX_LIVE_ALIVE;
                            (*v).deconLine = 0u;
                            (*v).liveGroupId = VexScope_nextGroup(sc);
                            (*v).isNullKnown = (*s).as.assign.value &&
                                               (*(*s).as.assign.value).kind == VEX_EXPR_NULL &&
                                               !(!(*v).isSlice && VexCheck_isPrimWrapperType(sc, (*v).typeName));
                        } else {
                            VexCheck_exprLivenessImpl(sc, (*s).as.assign.target, true);
                        }
                    } else {
                        readonly VexModuleVar *mv = (*sc).currentFile
                                                        ? VexCheck_findModVar((*sc).currentFile,
                                                                              (*(*s).as.assign.target).as.lit)
                                                        : nullptr;
                        if (mv) {
                            if ((*mv).isFinal || (!(*mv).isSlice && VexCheck_isFinalWrapperType(sc, (*mv).typeName))) {
                                vex_err_final_cannot_reassign_final_module_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*mv).name.data, (bytes)((i32) (*mv).name.len)));
                                (*sc).hadError = true;
                            }
                            if ((*s).as.assign.op == VEX_TOK_SLASH_ASSIGN || (*s).as.assign.op == VEX_TOK_PERCENT_ASSIGN) {
                                i64 rhsInt = 0;
                                if (VexCheck_evalConstInt((*s).as.assign.value, &rhsInt) && rhsInt == 0) {
                                    vex_err_div_zero_compound_division_modulo_constant_zero((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                                    (*sc).hadError = true;
                                }
                            } else if ((*s).as.assign.op == VEX_TOK_SHL_ASSIGN || (*s).as.assign.op == VEX_TOK_SHR_ASSIGN) {
                                i64 shAmt = 0;
                                if (VexCheck_evalConstInt((*s).as.assign.value, &shAmt)) {
                                    u32 width = VexCheck_intBitWidth((*mv).typeName);
                                    if (width == 0u) {
                                        width = 64u;
                                    }
                                    if (shAmt < 0 || (u64) shAmt >= (u64) width) {
                                        vex_err_shift_shift_count_out_range_bit((*sc).filename, (u32)((*s).line), (u32)((*s).col), (i64)((long long) shAmt), (u32)(width));
                                        (*sc).hadError = true;
                                    }
                                }
                            }
                            if ((*s).as.assign.op == VEX_TOK_ASSIGN && (*mv).typeName.len > 0u) {
                                VexCheck_checkIntLitRange(sc, (*mv).typeName, (*mv).isSlice,
                                                          (*s).as.assign.value, (*s).line, (*s).col);
                                VexCheck_checkFloatLitInf(sc, (*mv).typeName, (*mv).isSlice,
                                                          (*s).as.assign.value, (*s).line, (*s).col);
                                bool prevMvExp = (*sc).hasExpectedRet;
                                VexStr prevMvExpTy = (*sc).expectedRetType;
                                bool prevMvExpSl = (*sc).expectedRetIsSlice;
                                (*sc).expectedRetType = (*mv).typeName;
                                (*sc).expectedRetIsSlice = (*mv).isSlice;
                                (*sc).hasExpectedRet = true;
                                VexInferredType rhsTy = VexCheck_inferType(sc, (*s).as.assign.value);
                                (*sc).hasExpectedRet = prevMvExp;
                                (*sc).expectedRetType = prevMvExpTy;
                                (*sc).expectedRetIsSlice = prevMvExpSl;
                                if (!VexCheck_typesCompatible(sc, (*mv).typeName, (*mv).isSlice, rhsTy)) {
                                    bool isEnumErr = VexCheck_isEnumType(sc, (*mv).typeName) ||
                                                     VexCheck_isEnumType(sc, rhsTy.name);
                                    if (isEnumErr) { vex_err_enum_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*mv).typeName.data, (bytes)((i32) (*mv).typeName.len)), (*mv).isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); } else { vex_err_cast_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*mv).typeName.data, (bytes)((i32) (*mv).typeName.len)), (*mv).isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); }
                                    (*sc).hadError = true;
                                }
                            }
                        }
                        if (VexCheck_isAtomicSlot(sc, (*s).as.assign.target) &&
                            (*s).as.assign.op == VEX_TOK_ASSIGN &&
                            !VexCheck_exprIsAtomic((*s).as.assign.value)) {
                            vex_err_atomic_assigning_non_atomic_value_atomic((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*(*s).as.assign.target).as.lit.data, (bytes)((i32) (*(*s).as.assign.target).as.lit.len)));
                            (*sc).hadError = true;
                        }
                        VexCheck_exprLivenessImpl(sc, (*s).as.assign.target, true);
                    }
                } else {
                    if ((*s).as.assign.op == VEX_TOK_SLASH_ASSIGN || (*s).as.assign.op == VEX_TOK_PERCENT_ASSIGN) {
                        i64 rhsInt = 0;
                        if (VexCheck_evalConstInt((*s).as.assign.value, &rhsInt) && rhsInt == 0) {
                            vex_err_div_zero_compound_division_modulo_constant_zero((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                            (*sc).hadError = true;
                        }
                    } else if ((*s).as.assign.op == VEX_TOK_SHL_ASSIGN || (*s).as.assign.op == VEX_TOK_SHR_ASSIGN) {
                        i64 shAmt = 0;
                        if (VexCheck_evalConstInt((*s).as.assign.value, &shAmt)) {
                            VexInferredType tgtTy = VexCheck_inferType(sc, (*s).as.assign.target);
                            u32 width = tgtTy.isKnown ? VexCheck_intBitWidth(tgtTy.name) : 0u;
                            if (width == 0u) {
                                width = 64u;
                            }
                            if (shAmt < 0 || (u64) shAmt >= (u64) width) {
                                vex_err_shift_shift_count_out_range_bit((*sc).filename, (u32)((*s).line), (u32)((*s).col), (i64)((long long) shAmt), (u32)(width));
                                (*sc).hadError = true;
                            }
                        }
                    }
                    if ((*(*s).as.assign.target).kind == VEX_EXPR_SLICE) {
                        vex_err_op_cannot_assign_slice_range((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                        (*sc).hadError = true;
                    } else if ((*(*s).as.assign.target).kind == VEX_EXPR_INDEX) {
                        VexInferredType ot = VexCheck_inferType(sc, (*(*s).as.assign.target).as.index.object);
                        if (ot.isKnown && !ot.isSlice && VexStr_equalsC(ot.name, "string")) {
                            vex_err_index_cannot_assign_immutable_string_element((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                            (*sc).hadError = true;
                        } else if ((*s).as.assign.op == VEX_TOK_ASSIGN) {
                            VexInferredType elemTy = VexCheck_inferType(sc, (*s).as.assign.target);
                            if (elemTy.isKnown && elemTy.name.len > 0u &&
                                !((*sc).currentFile && VexCheck_isClassGenericParam((*sc).currentFile, elemTy.name))) {
                                VexCheck_checkIntLitRange(sc, elemTy.name, elemTy.isSlice,
                                                          (*s).as.assign.value, (*s).line, (*s).col);
                                VexCheck_checkFloatLitInf(sc, elemTy.name, elemTy.isSlice,
                                                          (*s).as.assign.value, (*s).line, (*s).col);
                                bool prevIdxExp = (*sc).hasExpectedRet;
                                VexStr prevIdxExpTy = (*sc).expectedRetType;
                                bool prevIdxExpSl = (*sc).expectedRetIsSlice;
                                (*sc).expectedRetType = elemTy.name;
                                (*sc).expectedRetIsSlice = elemTy.isSlice;
                                (*sc).hasExpectedRet = true;
                                VexInferredType rhsTy = VexCheck_inferType(sc, (*s).as.assign.value);
                                (*sc).hasExpectedRet = prevIdxExp;
                                (*sc).expectedRetType = prevIdxExpTy;
                                (*sc).expectedRetIsSlice = prevIdxExpSl;
                                if (!VexCheck_typesCompatible(sc, elemTy.name, elemTy.isSlice, rhsTy)) {
                                    bool isEnumErr = VexCheck_isEnumType(sc, elemTy.name) ||
                                                     VexCheck_isEnumType(sc, rhsTy.name);
                                    if (isEnumErr) { vex_err_enum_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts(elemTy.name.data, (bytes)((i32) elemTy.name.len)), elemTy.isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); } else { vex_err_cast_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts(elemTy.name.data, (bytes)((i32) elemTy.name.len)), elemTy.isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); }
                                    (*sc).hadError = true;
                                }
                            }
                        }
                    }
                    if ((*(*s).as.assign.target).kind == VEX_EXPR_MEMBER &&
                        (*(*s).as.assign.target).as.member.object) {
                        readonly VexExpr *mobj = (*(*s).as.assign.target).as.member.object;
                        VexStr fName = (*(*s).as.assign.target).as.member.field;
                        if ((*mobj).kind == VEX_EXPR_SELF && (*s).as.assign.op == VEX_TOK_ASSIGN) {
                            VexScope_clearSelfFieldDecon(sc, fName);
                        }
                        VexCheck_checkFinalMemberMutation(sc, (*s).as.assign.target, (*s).line, (*s).col);
                        readonly VexFile *ownerCls = nullptr;
                        if ((*mobj).kind == VEX_EXPR_SELF) {
                            ownerCls = (*sc).currentFile;
                        } else {
                            VexInferredType ot = VexCheck_inferType(sc, mobj);
                            if (ot.isKnown && !ot.isSlice && ot.name.len > 0u) {
                                ownerCls = VexCheck_findClass((*sc).files, (*sc).fileCount, ot.name);
                            }
                        }
                        if (ownerCls && (*s).as.assign.op == VEX_TOK_ASSIGN) {
                            readonly VexField *sfld = VexCheck_findField(sc, ownerCls, fName);
                            if (sfld && !VexCheck_isClassGenericParam(ownerCls, (*sfld).typeName)) {
                                VexCheck_checkIntLitRange(sc, (*sfld).typeName, (*sfld).isSlice,
                                                          (*s).as.assign.value, (*s).line, (*s).col);
                                VexCheck_checkFloatLitInf(sc, (*sfld).typeName, (*sfld).isSlice,
                                                          (*s).as.assign.value, (*s).line, (*s).col);
                                bool prevFldExp = (*sc).hasExpectedRet;
                                VexStr prevFldExpTy = (*sc).expectedRetType;
                                bool prevFldExpSl = (*sc).expectedRetIsSlice;
                                (*sc).expectedRetType = (*sfld).typeName;
                                (*sc).expectedRetIsSlice = (*sfld).isSlice;
                                (*sc).hasExpectedRet = true;
                                VexInferredType rhsTy = VexCheck_inferType(sc, (*s).as.assign.value);
                                (*sc).hasExpectedRet = prevFldExp;
                                (*sc).expectedRetType = prevFldExpTy;
                                (*sc).expectedRetIsSlice = prevFldExpSl;
                                if (!VexCheck_typesCompatible(sc, (*sfld).typeName, (*sfld).isSlice, rhsTy)) {
                                    bool isEnumErr = VexCheck_isEnumType(sc, (*sfld).typeName) ||
                                                     VexCheck_isEnumType(sc, rhsTy.name);
                                    if (isEnumErr) { vex_err_enum_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*sfld).typeName.data, (bytes)((i32) (*sfld).typeName.len)), (*sfld).isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); } else { vex_err_cast_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*sfld).typeName.data, (bytes)((i32) (*sfld).typeName.len)), (*sfld).isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); }
                                    (*sc).hadError = true;
                                }
                            }
                        }
                    }
                    if (VexCheck_isAtomicSlot(sc, (*s).as.assign.target) &&
                        (*s).as.assign.op == VEX_TOK_ASSIGN &&
                        !VexCheck_exprIsAtomic((*s).as.assign.value)) {
                        vex_err_atomic_assigning_non_atomic_value_atomic_file_line_col((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                        (*sc).hadError = true;
                    }
                    VexCheck_exprLivenessImpl(sc, (*s).as.assign.target, true);
                }
                break;

            case VEX_STMT_RETURN:
                if ((*sc).currentMethod && (*(*sc).currentMethod).isNotNull &&
                    (*s).as.ret.value && (*(*s).as.ret.value).kind == VEX_EXPR_NULL) {
                    vex_err_null_returning_null_notnull_method((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*(*sc).currentMethod).name.data, (bytes)((i32) (*(*sc).currentMethod).name.len)));
                    (*sc).hadError = true;
                }
                if ((*sc).currentMethod && !(*(*sc).currentMethod).isConstruct && !(*(*sc).currentMethod).isDeconstruct) {
                    VexStr rty = (*(*sc).currentMethod).returnType;
                    bool rsl = (*(*sc).currentMethod).returnIsSlice;
                    if (VexStr_equalsC(rty, "fn")) {
                        if ((*s).as.ret.value) {
                            vex_err_return_void_fn_method_cannot_return((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*(*sc).currentMethod).name.data, (bytes)((i32) (*(*sc).currentMethod).name.len)));
                            (*sc).hadError = true;
                        }
                    } else if (rty.len > 0u) {
                        if (!(*s).as.ret.value) {
                            vex_err_return_method_must_return_value((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*(*sc).currentMethod).name.data, (bytes)((i32) (*(*sc).currentMethod).name.len)), VexStr_fromParts(rty.data, (bytes)((i32) rty.len)), rsl ? "[]" : "");
                            (*sc).hadError = true;
                        } else if (!VexCheck_isClassGenericParam((*sc).currentFile, rty)) {
                            VexCheck_checkIntLitRange(sc, rty, rsl, (*s).as.ret.value, (*s).line, (*s).col);
                            VexCheck_checkFloatLitInf(sc, rty, rsl, (*s).as.ret.value, (*s).line, (*s).col);
                            bool prevRetHasExp = (*sc).hasExpectedRet;
                            VexStr prevRetExpTy = (*sc).expectedRetType;
                            bool prevRetExpSl = (*sc).expectedRetIsSlice;
                            (*sc).expectedRetType = rty;
                            (*sc).expectedRetIsSlice = rsl;
                            (*sc).hasExpectedRet = true;
                            bool isRangeLitRet = !rsl && VexStr_equalsC(rty, "range") &&
                                                 VexCheck_validateRangeLit(sc, (*s).as.ret.value);
                            VexInferredType vt = VexCheck_inferType(sc, (*s).as.ret.value);
                            (*sc).hasExpectedRet = prevRetHasExp;
                            (*sc).expectedRetType = prevRetExpTy;
                            (*sc).expectedRetIsSlice = prevRetExpSl;
                            bool retCompat = isRangeLitRet
                                                 ? true
                                                 : ((!rsl && VexCheck_isCoexistType(rty) &&
                                                     (*(*sc).currentMethod).returnGenericArgCount > 0u)
                                                        ? VexCheck_coexistAccepts(
                                                              sc, (*(*sc).currentMethod).returnGenericArgs,
                                                              (*(*sc).currentMethod).returnGenericArgCount, vt)
                                                        : ((!rsl && VexCheck_isTryType(rty) &&
                                                            (*(*sc).currentMethod).returnGenericArgCount > 0u)
                                                               ? VexCheck_tryAccepts(
                                                                     sc, (*(*sc).currentMethod).returnGenericArgs,
                                                                     (*(*sc).currentMethod).returnGenericArgCount, vt)
                                                               : (VexCheck_typesCompatible(sc, rty, rsl, vt) ||
                                                                  (!rsl && !vt.isSlice && VexCheck_isSubclassOf(sc, vt.name, rty)))));
                            if (vt.isKnown && !retCompat) {
                                vex_err_return_return_type_mismatch_expected_got((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*(*sc).currentMethod).name.data, (bytes)((i32) (*(*sc).currentMethod).name.len)), VexStr_fromParts(rty.data, (bytes)((i32) rty.len)), rsl ? "[]" : "", VexStr_fromParts(vt.name.data, (bytes)((i32) vt.name.len)), vt.isSlice ? "[]" : "");
                                (*sc).hadError = true;
                            }
                        }
                    }
                }
                {
                    bool prevRetLiveExp = (*sc).hasExpectedRet;
                    VexStr prevRetLiveTy = (*sc).expectedRetType;
                    bool prevRetLiveSl = (*sc).expectedRetIsSlice;
                    if ((*sc).currentMethod && !(*(*sc).currentMethod).isConstruct &&
                        !(*(*sc).currentMethod).isDeconstruct &&
                        (*(*sc).currentMethod).returnType.len > 0u &&
                        !VexStr_equalsC((*(*sc).currentMethod).returnType, "fn")) {
                        (*sc).expectedRetType = (*(*sc).currentMethod).returnType;
                        (*sc).expectedRetIsSlice = (*(*sc).currentMethod).returnIsSlice;
                        (*sc).hasExpectedRet = true;
                    }
                    VexCheck_exprLiveness(sc, (*s).as.ret.value);
                    (*sc).hasExpectedRet = prevRetLiveExp;
                    (*sc).expectedRetType = prevRetLiveTy;
                    (*sc).expectedRetIsSlice = prevRetLiveSl;
                }
                break;

            case VEX_STMT_DECONSTRUCT: {
                if ((*sc).inHotcode) {
                    vex_err_hot_cannot_call_deconstruct_inside_hotcode((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                    (*sc).hadError = true;
                }
                readonly VexExpr *tgt = (*s).as.decon.target;
                readonly VexExpr *repl = (*s).as.decon.replacement;
                bool isNullSafe = (*s).as.decon.isNullSafe;
                if (repl) {
                    VexCheck_exprLiveness(sc, repl);
                }
                if (((*sc).branchDepth > 0u || (*sc).loopDepth > 0u) && !repl && !isNullSafe) {
                    bool isOwnSelfOrField = tgt &&
                                            ((*tgt).kind == VEX_EXPR_SELF ||
                                             ((*tgt).kind == VEX_EXPR_MEMBER &&
                                              (*tgt).as.member.object &&
                                              (*(*tgt).as.member.object).kind == VEX_EXPR_SELF));
                    bool allowCloseField = (*sc).currentMethod &&
                                           VexStr_equalsC((*(*sc).currentMethod).name, "close") &&
                                           isOwnSelfOrField;
                    bool allowOneScopeSelf = (*sc).currentFile &&
                                             (*sc).branchDepth <= 1u &&
                                             (*sc).loopDepth == 0u &&
                                             isOwnSelfOrField;
                    if (!allowCloseField && !allowOneScopeSelf) {
                        VexCheck_emitDeconDiag(
                            sc, (u32) (*s).line, (u32) (*s).col,
                            "[LIFE-DECON]: standalone deconstruct(...) is forbidden inside if/switch/loops; use atomic replace 'deconstruct(slot ? replacement)' or let scope exit clean it up");
                    }
                }
                if (tgt && (*tgt).kind == VEX_EXPR_NULL) {
                    if (!isNullSafe) {
                        vex_err_null_cannot_deconstruct_null((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                        (*sc).hadError = true;
                    }
                } else if (tgt && (*tgt).kind == VEX_EXPR_IDENT) {
                    VexLocalVar *v = VexScope_find(sc, (*tgt).as.lit);
                    if (v) {
                        if ((*v).isFinal || (*v).isAtomic ||
                            (!(*v).isSlice &&
                             (VexStr_equalsC((*v).typeName, "atomic") ||
                              VexStr_equalsC((*v).typeName, "sync")))) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                              "%s:%u:%u: lifetime error [LIFE-DECON]: cannot deconstruct pinned (#final) or concurrent (atomic/sync) handle '%.*s'\n",
                                              (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                              (int) (*v).name.len, (*v).name.data);
                            (*sc).hadError = true;
                        } else if (!(*v).isSlice && !VexCheck_isClassTypeName(sc, (*v).typeName) &&
                            !VexCheck_isPrimWrapperType(sc, (*v).typeName) &&
                            !VexStr_equalsC((*v).typeName, "string")) {
                            vex_err_life_deconstruct_obj_accepts_class_handles((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).typeName.data, (bytes)((i32) (*v).typeName.len)), (*v).isSlice ? "[]" : "");
                            (*sc).hadError = true;
                        } else if ((*v).isNullKnown && !isNullSafe) {
                            vex_err_null_cannot_deconstruct_provably_null_handle((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                            (*sc).hadError = true;
                        } else if ((*v).state == VEX_LIVE_DECONSTRUCTED && !isNullSafe) {
                            vex_err_double_free_was_already_deconstructed_line((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)), (u32)((*v).deconLine));
                            (*sc).hadError = true;
                        } else if (repl) {
                            VexInferredType rty = VexCheck_inferType(sc, repl);
                            if (rty.isKnown && !VexCheck_typesCompatible(sc, (*v).typeName, (*v).isSlice, rty)) {
                                vex_err_cast_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).typeName.data, (bytes)((i32) (*v).typeName.len)), (*v).isSlice ? "[]" : "", VexStr_fromParts(rty.name.data, (bytes)((i32) rty.name.len)), rty.isSlice ? "[]" : "");
                                (*sc).hadError = true;
                            }
                            (*v).state = VEX_LIVE_ALIVE;
                            (*v).deconLine = 0u;
                            (*v).liveGroupId = VexScope_nextGroup(sc);
                            (*v).isNullKnown = ((*repl).kind == VEX_EXPR_NULL);
                        } else {
                            if (!(*v).isParam) {
                                VexCheck_emitDeconDiag(
                                    sc, (u32) (*s).line, (u32) (*s).col,
                                    "[LIFE-DECON]: manual deconstruct(...) on local variable is forbidden; locals auto-deconstruct at scope exit");
                            }
                            VexScope_markGroupDeconstructed(sc, (*v).liveGroupId, (*s).line);
                        }
                    } else if ((*sc).currentFile && VexCheck_findModVar((*sc).currentFile, (*tgt).as.lit)) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                          "%s:%u:%u: lifetime error [LIFE-DECON]: cannot deconstruct static module variable '%.*s'; static handles tear down at exit\n",
                                          (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                          (int) (*tgt).as.lit.len, (*tgt).as.lit.data);
                        (*sc).hadError = true;
                    } else {
                        vex_err_life_cannot_deconstruct_unknown_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*tgt).as.lit.data, (bytes)((i32) (*tgt).as.lit.len)));
                        (*sc).hadError = true;
                    }
                } else if (tgt && (*tgt).kind == VEX_EXPR_SELF) {
                    if (!(*sc).currentMethod || !(*(*sc).currentMethod).hasSelf) {
                        vex_err_scope_self_cannot_used_inside_static((*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                                                     (*sc).currentMethod
                                                                         ? VexStr_fromParts((*(*sc).currentMethod).name.data, (bytes)((i32) (*(*sc).currentMethod).name.len))
                                                                         : VexStr_fromC("method"));
                        (*sc).hadError = true;
                    } else if (!(*sc).currentFile || (*(*sc).currentFile).isScalar || (*(*sc).currentFile).isPrimitive) {
                        vex_err_life_deconstruct_requires_class_handle_block((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                        (*sc).hadError = true;
                    } else if (repl) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                          "%s:%u:%u: lifetime error [LIFE-DECON]: cannot atomically replace 'self' handle\n",
                                          (*sc).filename, (u32)((*s).line), (u32)((*s).col));
                        (*sc).hadError = true;
                    } else if ((*sc).selfDeconLine > 0u && !isNullSafe) {
                        vex_err_double_free_was_already_deconstructed_line((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromC("self"), (*sc).selfDeconLine);
                        (*sc).hadError = true;
                    } else if (!isNullSafe) {
                        (*sc).selfDeconLine = (*s).line;
                    }
                } else if (tgt && (*tgt).kind == VEX_EXPR_MEMBER &&
                           (*tgt).as.member.object &&
                           (*(*tgt).as.member.object).kind == VEX_EXPR_SELF &&
                           (*sc).currentFile) {
                    readonly VexField *fld = VexCheck_findField(sc, (*sc).currentFile, (*tgt).as.member.field);
                    if (!fld) {
                        vex_err_life_unknown_field_self_deconstruct((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*tgt).as.member.field.data, (bytes)((i32) (*tgt).as.member.field.len)));
                        (*sc).hadError = true;
                    } else if ((*fld).isFinal || (*fld).isAtomic ||
                               (!(*fld).isSlice &&
                                (VexStr_equalsC((*fld).typeName, "atomic") ||
                                 VexStr_equalsC((*fld).typeName, "sync")))) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                          "%s:%u:%u: lifetime error [LIFE-DECON]: cannot deconstruct pinned (#final) or concurrent (atomic/sync) field 'self.%.*s'\n",
                                          (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                          (int) (*fld).name.len, (*fld).name.data);
                        (*sc).hadError = true;
                    } else if (!(*fld).isSlice &&
                               !VexCheck_isClassTypeName(sc, (*fld).typeName) &&
                               !VexCheck_isPrimWrapperType(sc, (*fld).typeName) &&
                               !VexStr_equalsC((*fld).typeName, "string")) {
                        vex_err_life_deconstruct_self_accepts_class_handles((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*tgt).as.member.field.data, (bytes)((i32) (*tgt).as.member.field.len)), VexStr_fromParts((*fld).typeName.data, (bytes)((i32) (*fld).typeName.len)), (*fld).isSlice ? "[]" : "");
                        (*sc).hadError = true;
                    } else if (repl) {
                        VexInferredType rty = VexCheck_inferType(sc, repl);
                        if (rty.isKnown && !VexCheck_isClassGenericParam((*sc).currentFile, (*fld).typeName) &&
                            !VexCheck_typesCompatible(sc, (*fld).typeName, (*fld).isSlice, rty)) {
                            vex_err_cast_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*fld).typeName.data, (bytes)((i32) (*fld).typeName.len)), (*fld).isSlice ? "[]" : "", VexStr_fromParts(rty.name.data, (bytes)((i32) rty.name.len)), rty.isSlice ? "[]" : "");
                            (*sc).hadError = true;
                        }
                        VexScope_clearSelfFieldDecon(sc, (*tgt).as.member.field);
                    } else {
                        u32 prevDecon = VexScope_findSelfFieldDecon(sc, (*tgt).as.member.field);
                        if (prevDecon > 0u && !isNullSafe) {
                            vex_err_double_free_self_was_already_deconstructed_line((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*tgt).as.member.field.data, (bytes)((i32) (*tgt).as.member.field.len)), (u32)(prevDecon));
                            (*sc).hadError = true;
                        } else if (!isNullSafe) {
                            VexScope_markSelfFieldDecon(sc, (*tgt).as.member.field, (*s).line);
                        }
                    }
                } else if (tgt && (*tgt).kind == VEX_EXPR_INDEX) {
                    VexCheck_exprLiveness(sc, tgt);
                    VexInferredType it = VexCheck_inferType(sc, tgt);
                    if (it.isKnown && !it.isSlice &&
                        !VexCheck_isClassTypeName(sc, it.name) &&
                        !VexCheck_isPrimWrapperType(sc, it.name) &&
                        !VexStr_equalsC(it.name, "string")) {
                        vex_err_life_deconstruct_obj_accepts_class_handles(
                            (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                            VexStr_fromParts(it.name.data, (bytes)((i32) it.name.len)),
                            it.isSlice ? "[]" : "");
                        (*sc).hadError = true;
                    } else if (repl && it.isKnown) {
                        VexInferredType rty = VexCheck_inferType(sc, repl);
                        if (rty.isKnown && !VexCheck_typesCompatible(sc, it.name, it.isSlice, rty)) {
                            vex_err_cast_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts(it.name.data, (bytes)((i32) it.name.len)), it.isSlice ? "[]" : "", VexStr_fromParts(rty.name.data, (bytes)((i32) rty.name.len)), rty.isSlice ? "[]" : "");
                            (*sc).hadError = true;
                        }
                    }
                } else if (tgt && (*tgt).kind == VEX_EXPR_MEMBER) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                      "%s:%u:%u: lifetime error [LIFE-DECON]: cannot deconstruct foreign field '.%.*s'; only the owning class may deconstruct its own 'self.%.*s' (call a method on the owner instead)\n",
                                      (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                      (int) (*tgt).as.member.field.len, (*tgt).as.member.field.data,
                                      (int) (*tgt).as.member.field.len, (*tgt).as.member.field.data);
                    (*sc).hadError = true;
                } else {
                    vex_err_life_deconstruct_requires_class_handle_block((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                    (*sc).hadError = true;
                }
                break;
            }

            case VEX_STMT_IF: {
                VexCheck_exprLiveness(sc, (*s).as.ifStmt.cond);
                VexCheck_checkCondExpr(sc, (*s).as.ifStmt.cond, "if", (*s).line, (*s).col);
                if ((*s).as.ifStmt.cond && (*(*s).as.ifStmt.cond).kind == VEX_EXPR_BOOL) {
                    vex_warn_w_dead_007_constant_condition_if_always((*sc).filename, (u32)((*s).line), (u32)((*s).col), (*(*s).as.ifStmt.cond).as.boolVal ? "true" : "false");
                }
                if ((*s).as.ifStmt.thenCount == 0u) {
                    vex_warn_w_empty_001_empty_if_body((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                }
                bytes snapN = (*sc).count;
                u32 beforeSelfDecon = (*sc).selfDeconLine;
                VexLiveState *before = nullptr;
                VexLiveState *afterThen = nullptr;
                bool *beforeNull = nullptr;
                bool *afterThenNull = nullptr;
                if (snapN > 0u) {
                    before = (VexLiveState*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(VexLiveState));
                    afterThen = (VexLiveState*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(VexLiveState));
                    beforeNull = (bool*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(bool));
                    afterThenNull = (bool*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(bool));
                    for (bytes k = 0u; k < snapN; k++) {
                        before[k] = (*sc).vars[k].state;
                        beforeNull[k] = (*sc).vars[k].isNullKnown;
                    }
                }
                readonly VexExpr *ifCond = (*s).as.ifStmt.cond;
                VexLocalVar *tryNarrowVar = nullptr;
                VexStr tryOrigType = VexStr_fromParts(nullptr, 0u);
                const VexStr *tryOrigGArgs = nullptr;
                bytes tryOrigGCount = 0u;
                bool tryOrigIsSlice = false;
                bool tryCondNegated = false;
                if (ifCond) {
                    if ((*ifCond).kind == VEX_EXPR_BINARY &&
                        (*ifCond).as.binary.op == VEX_TOK_NEQ &&
                        (*ifCond).as.binary.left &&
                        (*(*ifCond).as.binary.left).kind == VEX_EXPR_IDENT &&
                        (*ifCond).as.binary.right &&
                        (*(*ifCond).as.binary.right).kind == VEX_EXPR_NULL) {
                        VexLocalVar *nv = VexScope_find(sc, (*(*ifCond).as.binary.left).as.lit);
                        if (nv) {
                            (*nv).isNullKnown = false;
                        }
                    } else if ((*ifCond).kind == VEX_EXPR_IDENT) {
                        VexLocalVar *nv = VexScope_find(sc, (*ifCond).as.lit);
                        if (nv) {
                            (*nv).isNullKnown = false;
                            if (!(*nv).isSlice && VexCheck_isTryType((*nv).typeName) &&
                                (*nv).genericArgCount >= 1u) {
                                tryNarrowVar = nv;
                                tryOrigType = (*nv).typeName;
                                tryOrigGArgs = (*nv).genericArgs;
                                tryOrigGCount = (*nv).genericArgCount;
                                tryOrigIsSlice = (*nv).isSlice;
                                tryCondNegated = false;
                            }
                        }
                    } else if ((*ifCond).kind == VEX_EXPR_UNARY &&
                               (*ifCond).as.unary.op == VEX_TOK_BANG &&
                               (*ifCond).as.unary.operand &&
                               (*(*ifCond).as.unary.operand).kind == VEX_EXPR_IDENT) {
                        VexLocalVar *nv = VexScope_find(sc, (*(*ifCond).as.unary.operand).as.lit);
                        if (nv && !(*nv).isSlice && VexCheck_isTryType((*nv).typeName) &&
                            (*nv).genericArgCount >= 1u) {
                            tryNarrowVar = nv;
                            tryOrigType = (*nv).typeName;
                            tryOrigGArgs = (*nv).genericArgs;
                            tryOrigGCount = (*nv).genericArgCount;
                            tryOrigIsSlice = (*nv).isSlice;
                            tryCondNegated = true;
                        } else if (nv && !(*nv).isSlice &&
                            (VexCheck_isClassTypeName(sc, (*nv).typeName) || (*nv).isFnVar ||
                             VexStr_equalsC((*nv).typeName, "any"))) {
                            (*nv).isNullKnown = true;
                        }
                    }
                }
                VexStr tryNarrowArg = VexStr_fromParts(nullptr, 0u);
                if (tryNarrowVar) {
                    VexStr thenTy = tryCondNegated
                                        ? (tryOrigGCount >= 2u ? tryOrigGArgs[1] : VexStr_fromC("Error"))
                                        : tryOrigGArgs[0];
                    bool thenSl = false;
                    if (thenTy.len > 6u && memcmp(thenTy.data, "paged_", 6u) == 0) {
                        tryNarrowArg = VexStr_fromParts(thenTy.data + 6u, thenTy.len - 6u);
                        (*tryNarrowVar).typeName = VexStr_fromC("paged");
                        (*tryNarrowVar).genericArgs = &tryNarrowArg;
                        (*tryNarrowVar).genericArgCount = 1u;
                        (*tryNarrowVar).isSlice = false;
                    } else {
                        if (thenTy.len > 2u && thenTy.data[thenTy.len - 2u] == '[' &&
                            thenTy.data[thenTy.len - 1u] == ']') {
                            thenTy = VexStr_fromParts(thenTy.data, thenTy.len - 2u);
                            thenSl = true;
                        }
                        (*tryNarrowVar).typeName = thenTy;
                        (*tryNarrowVar).genericArgs = nullptr;
                        (*tryNarrowVar).genericArgCount = 0u;
                        (*tryNarrowVar).isSlice = thenSl;
                    }
                }
                (*sc).branchDepth = (*sc).branchDepth + 1u;
                VexCheck_stmts(sc, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount);
                (*sc).branchDepth = (*sc).branchDepth - 1u;
                if (tryNarrowVar) {
                    (*tryNarrowVar).typeName = tryOrigType;
                    (*tryNarrowVar).genericArgs = tryOrigGArgs;
                    (*tryNarrowVar).genericArgCount = tryOrigGCount;
                    (*tryNarrowVar).isSlice = tryOrigIsSlice;
                }
                bool thenExits = VexCheck_stmtsAlwaysExit(sc, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, true);
                u32 afterThenSelfDecon = (*sc).selfDeconLine;
                (*sc).selfDeconLine = beforeSelfDecon;
                for (bytes k = 0u; k < snapN; k++) {
                    afterThen[k] = (*sc).vars[k].state;
                    afterThenNull[k] = (*sc).vars[k].isNullKnown;
                    (*sc).vars[k].state = before[k];
                    (*sc).vars[k].isNullKnown = beforeNull[k];
                }
                if ((*s).as.ifStmt.elseCount > 0u && ifCond) {
                    if ((*ifCond).kind == VEX_EXPR_BINARY &&
                        (*ifCond).as.binary.left &&
                        (*ifCond).as.binary.right) {
                        VexTokenKind cop = (*ifCond).as.binary.op;
                        readonly VexExpr *cl = (*ifCond).as.binary.left;
                        readonly VexExpr *cr = (*ifCond).as.binary.right;
                        readonly VexExpr *identNode = nullptr;
                        if ((*cl).kind == VEX_EXPR_IDENT && (*cr).kind == VEX_EXPR_NULL) {
                            identNode = cl;
                        } else if ((*cr).kind == VEX_EXPR_IDENT && (*cl).kind == VEX_EXPR_NULL) {
                            identNode = cr;
                        }
                        if (identNode && (cop == VEX_TOK_EQ || cop == VEX_TOK_NEQ)) {
                            VexLocalVar *nv = VexScope_find(sc, (*identNode).as.lit);
                            if (nv) {
                                (*nv).isNullKnown = (cop == VEX_TOK_NEQ);
                            }
                        }
                    } else if ((*ifCond).kind == VEX_EXPR_IDENT) {
                        VexLocalVar *nv = VexScope_find(sc, (*ifCond).as.lit);
                        if (nv && !(*nv).isSlice &&
                            (VexCheck_isClassTypeName(sc, (*nv).typeName) || (*nv).isFnVar ||
                             VexStr_equalsC((*nv).typeName, "any"))) {
                            (*nv).isNullKnown = true;
                        }
                    } else if ((*ifCond).kind == VEX_EXPR_UNARY &&
                               (*ifCond).as.unary.op == VEX_TOK_BANG &&
                               (*ifCond).as.unary.operand &&
                               (*(*ifCond).as.unary.operand).kind == VEX_EXPR_IDENT) {
                        VexLocalVar *nv = VexScope_find(sc, (*(*ifCond).as.unary.operand).as.lit);
                        if (nv) {
                            (*nv).isNullKnown = false;
                        }
                    }
                }
                if (tryNarrowVar && (*s).as.ifStmt.elseCount > 0u) {
                    VexStr elseTy = tryCondNegated
                                        ? tryOrigGArgs[0]
                                        : (tryOrigGCount >= 2u ? tryOrigGArgs[1] : VexStr_fromC("Error"));
                    bool elseSl = false;
                    if (elseTy.len > 6u && memcmp(elseTy.data, "paged_", 6u) == 0) {
                        tryNarrowArg = VexStr_fromParts(elseTy.data + 6u, elseTy.len - 6u);
                        (*tryNarrowVar).typeName = VexStr_fromC("paged");
                        (*tryNarrowVar).genericArgs = &tryNarrowArg;
                        (*tryNarrowVar).genericArgCount = 1u;
                        (*tryNarrowVar).isSlice = false;
                    } else {
                        if (elseTy.len > 2u && elseTy.data[elseTy.len - 2u] == '[' &&
                            elseTy.data[elseTy.len - 1u] == ']') {
                            elseTy = VexStr_fromParts(elseTy.data, elseTy.len - 2u);
                            elseSl = true;
                        }
                        (*tryNarrowVar).typeName = elseTy;
                        (*tryNarrowVar).genericArgs = nullptr;
                        (*tryNarrowVar).genericArgCount = 0u;
                        (*tryNarrowVar).isSlice = elseSl;
                    }
                }
                (*sc).branchDepth = (*sc).branchDepth + 1u;
                VexCheck_stmts(sc, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount);
                (*sc).branchDepth = (*sc).branchDepth - 1u;
                if (tryNarrowVar) {
                    (*tryNarrowVar).typeName = tryOrigType;
                    (*tryNarrowVar).genericArgs = tryOrigGArgs;
                    (*tryNarrowVar).genericArgCount = tryOrigGCount;
                    (*tryNarrowVar).isSlice = tryOrigIsSlice;
                }
                bool elseExits = (*s).as.ifStmt.elseCount > 0u &&
                                 VexCheck_stmtsAlwaysExit(sc, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, true);
                if (thenExits && elseExits) {
                    (*sc).selfDeconLine = beforeSelfDecon;
                } else if (thenExits) {
                    (*sc).selfDeconLine = (*sc).selfDeconLine;
                } else if (elseExits) {
                    (*sc).selfDeconLine = afterThenSelfDecon;
                } else if (afterThenSelfDecon > 0u && (*sc).selfDeconLine == 0u) {
                    (*sc).selfDeconLine = afterThenSelfDecon;
                }
                for (bytes k = 0u; k < snapN; k++) {
                    if (thenExits && elseExits) {
                        (*sc).vars[k].state = before[k];
                        (*sc).vars[k].isNullKnown = beforeNull[k];
                    } else if (thenExits) {
                        (*sc).vars[k].state = (*sc).vars[k].state;
                        (*sc).vars[k].isNullKnown = (*sc).vars[k].isNullKnown;
                    } else if (elseExits) {
                        (*sc).vars[k].state = afterThen[k];
                        (*sc).vars[k].isNullKnown = afterThenNull[k];
                    } else {
                        if (afterThen[k] == VEX_LIVE_DECONSTRUCTED) {
                            (*sc).vars[k].state = VEX_LIVE_DECONSTRUCTED;
                        }
                        (*sc).vars[k].isNullKnown = afterThenNull[k] || (*sc).vars[k].isNullKnown;
                    }
                }
                if (thenExits && ifCond) {
                    if ((*ifCond).kind == VEX_EXPR_BINARY &&
                        (*ifCond).as.binary.op == VEX_TOK_EQ &&
                        (*ifCond).as.binary.left &&
                        (*(*ifCond).as.binary.left).kind == VEX_EXPR_IDENT &&
                        (*ifCond).as.binary.right &&
                        (*(*ifCond).as.binary.right).kind == VEX_EXPR_NULL) {
                        VexLocalVar *nv = VexScope_find(sc, (*(*ifCond).as.binary.left).as.lit);
                        if (nv) {
                            (*nv).isNullKnown = false;
                        }
                    } else if ((*ifCond).kind == VEX_EXPR_UNARY &&
                               (*ifCond).as.unary.op == VEX_TOK_BANG &&
                               (*ifCond).as.unary.operand &&
                               (*(*ifCond).as.unary.operand).kind == VEX_EXPR_IDENT) {
                        VexLocalVar *nv = VexScope_find(sc, (*(*ifCond).as.unary.operand).as.lit);
                        if (nv) {
                            (*nv).isNullKnown = false;
                        }
                    }
                }
                break;
            }

            case VEX_STMT_WHILE: {
                VexCheck_exprLiveness(sc, (*s).as.whileStmt.cond);
                VexCheck_checkCondExpr(sc, (*s).as.whileStmt.cond, "while", (*s).line, (*s).col);
                if ((*s).as.whileStmt.cond && (*(*s).as.whileStmt.cond).kind == VEX_EXPR_BOOL &&
                    !(*(*s).as.whileStmt.cond).as.boolVal) {
                    vex_warn_w_dead_007_constant_condition_while_always_false((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                }
                if ((*s).as.whileStmt.bodyCount == 0u) {
                    vex_warn_w_empty_001_empty_while_body((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                }
                bool knownCond = false;
                bool hasKnown = VexCheck_evalConstBoolWithInits((*s).as.whileStmt.cond, nullptr, 0u, &knownCond);
                bool isAlwaysTrue = hasKnown && knownCond;
                bool isAlwaysFalse = hasKnown && !knownCond;
                bool isInvariant = (*s).as.whileStmt.cond && !isAlwaysFalse &&
                                   VexCheck_condDependsOnlyOnFinal(sc, (*s).as.whileStmt.cond,
                                                                   (*s).as.whileStmt.cond, nullptr,
                                                                   (*s).as.whileStmt.body,
                                                                   (*s).as.whileStmt.bodyCount);
                if ((isAlwaysTrue || isInvariant) &&
                    !VexCheck_loopHasReachableExit(sc, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount,
                                                   (*s).as.whileStmt.cond, nullptr,
                                                   (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, true)) {
                    vex_err_infinite_loop_diag((*sc).filename, (u32)((*s).line), (u32)((*s).col), isAlwaysTrue
                                ? "infinite loop has no reachable non-final exit"
                                : "loop condition is invariant (never mutated in loop) and has no reachable non-final exit");
                    (*sc).hadError = true;
                }
                VexCheck_checkLoopBody(sc, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount);
                VexCheck_exprLiveness(sc, (*s).as.whileStmt.cond);
                break;
            }

            case VEX_STMT_FOR_C: {
                if ((*s).as.forC.bodyCount == 0u) {
                    vex_warn_w_empty_001_empty_body((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                }
                bytes loopSaved = (*sc).count;
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    if (VexCheck_isReservedIdent((*s).as.forC.inits[k].varName)) {
                        vex_err_lex_004_loop_variable_shadows_reserved_primitive((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.forC.inits[k].varName.data, (bytes)((i32) (*s).as.forC.inits[k].varName.len)));
                        (*sc).hadError = true;
                    }
                    if (VexScope_findInCurrentScope(sc, (*s).as.forC.inits[k].varName)) {
                        vex_err_scope_duplicate_loop_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.forC.inits[k].varName.data, (bytes)((i32) (*s).as.forC.inits[k].varName.len)));
                        (*sc).hadError = true;
                    }
                    VexCheck_exprLiveness(sc, (*s).as.forC.inits[k].init);
                    if ((*s).as.forC.inits[k].init && (*s).as.forC.inits[k].typeName.len > 0u) {
                        VexCheck_checkIntLitRange(sc, (*s).as.forC.inits[k].typeName,
                                                  (*s).as.forC.inits[k].isSlice,
                                                  (*s).as.forC.inits[k].init, (*s).line, (*s).col);
                        VexInferredType itTy = VexCheck_inferType(sc, (*s).as.forC.inits[k].init);
                        if (!VexCheck_typesCompatible(sc, (*s).as.forC.inits[k].typeName,
                                                      (*s).as.forC.inits[k].isSlice, itTy)) {
                            vex_err_cast_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.forC.inits[k].typeName.data, (bytes)((i32) (*s).as.forC.inits[k].typeName.len)), (*s).as.forC.inits[k].isSlice ? "[]" : "", VexStr_fromParts(itTy.name.data, (bytes)((i32) itTy.name.len)), itTy.isSlice ? "[]" : "");
                            (*sc).hadError = true;
                        }
                    }
                    VexStr initTy = (*s).as.forC.inits[k].typeName.len > 0u
                                        ? (*s).as.forC.inits[k].typeName
                                        : VexStr_fromC("i64");
                    VexScope_add(sc,
                                 (*s).as.forC.inits[k].varName,
                                 initTy,
                                 (*s).as.forC.inits[k].isSlice,
                                 (*s).as.forC.inits[k].isFinal,
                                 (*s).as.forC.inits[k].isAtomic,
                                 false, false, 0u, (*s).line);
                }
                VexCheck_exprLiveness(sc, (*s).as.forC.cond);
                VexCheck_checkCondExpr(sc, (*s).as.forC.cond, "for", (*s).line, (*s).col);
                if ((*s).as.forC.stepStmt) {
                    VexStmt *stepArr[1];
                    stepArr[0] = (*s).as.forC.stepStmt;
                    VexCheck_stmts(sc, stepArr, 1u);
                } else {
                    VexCheck_exprLiveness(sc, (*s).as.forC.step);
                    if ((*s).as.forC.step && !VexCheck_exprHasSideEffect((*s).as.forC.step)) {
                        vex_err_for_step_loop_step_expression_has_no((*sc).filename, (u32)((*(*s).as.forC.step).line), (u32)((*(*s).as.forC.step).col));
                        (*sc).hadError = true;
                    }
                }
                bool knownCond = false;
                bool hasKnown = (*s).as.forC.cond &&
                                VexCheck_evalConstBoolWithInits((*s).as.forC.cond,
                                                                (*s).as.forC.inits,
                                                                (*s).as.forC.initCount,
                                                                &knownCond);
                bool isAlwaysFalse = hasKnown && !knownCond;
                bool isEmptyOrTrue = !(*s).as.forC.cond ||
                                     ((*(*s).as.forC.cond).kind == VEX_EXPR_BOOL && (*(*s).as.forC.cond).as.boolVal);
                bool stepMutates = (*s).as.forC.stepStmt != nullptr;
                bool isInvariant = !stepMutates && (*s).as.forC.cond && !isAlwaysFalse &&
                                   VexCheck_condDependsOnlyOnFinal(sc, (*s).as.forC.cond,
                                                                   (*s).as.forC.cond, (*s).as.forC.step,
                                                                   (*s).as.forC.body, (*s).as.forC.bodyCount);
                if ((isEmptyOrTrue || isInvariant) &&
                    !VexCheck_loopHasReachableExit(sc, (*s).as.forC.body, (*s).as.forC.bodyCount,
                                                   (*s).as.forC.cond, (*s).as.forC.step,
                                                   (*s).as.forC.body, (*s).as.forC.bodyCount, true)) {
                    vex_err_infinite_loop_diag((*sc).filename, (u32)((*s).line), (u32)((*s).col), isEmptyOrTrue
                                ? "infinite loop has no reachable non-final exit"
                                : "loop condition is invariant (never mutated in loop) and has no reachable non-final exit");
                    (*sc).hadError = true;
                }
                VexCheck_checkLoopBody(sc, (*s).as.forC.body, (*s).as.forC.bodyCount);
                (*sc).count = loopSaved;
                break;
            }

            case VEX_STMT_FOR_IN: {
                bytes loopSaved = (*sc).count;
                if (VexCheck_isReservedIdent((*s).as.forIn.varName)) {
                    vex_err_lex_004_loop_variable_shadows_reserved_primitive((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.forIn.varName.data, (bytes)((i32) (*s).as.forIn.varName.len)));
                    (*sc).hadError = true;
                }
                readonly VexExpr *iterExpr = (*s).as.forIn.iterable;
                bool isScalarRange = iterExpr &&
                                     (*iterExpr).kind == VEX_EXPR_SLICE &&
                                     (*iterExpr).as.slice.object &&
                                     (*(*iterExpr).as.slice.object).kind == VEX_EXPR_IDENT &&
                                     !VexScope_find(sc, (*(*iterExpr).as.slice.object).as.lit) &&
                                     VexCheck_isTypeName(sc, (*(*iterExpr).as.slice.object).as.lit);
                VexStr loopTy = (*s).as.forIn.typeName;
                bool isSteppedRange = false;
                if (!isScalarRange && iterExpr &&
                    (*iterExpr).kind == VEX_EXPR_VIEW_LIT &&
                    (*iterExpr).as.viewLit.itemCount == 2u &&
                    !(*s).as.forIn.isSlice &&
                    (loopTy.len == 0u || VexCheck_isIntType(loopTy))) {
                    VexInferredType firstTy = VexCheck_inferType(sc, (*iterExpr).as.viewLit.items[0]);
                    if (firstTy.isKnown && !firstTy.isSlice &&
                        (VexStr_equalsC(firstTy.name, "range") || VexStr_equalsC(firstTy.name, "Range"))) {
                        isSteppedRange = true;
                    }
                }
                bool isBareRange = !isScalarRange && !isSteppedRange && iterExpr &&
                                   (*iterExpr).kind == VEX_EXPR_VIEW_LIT &&
                                   ((*iterExpr).as.viewLit.itemCount == 2u || (*iterExpr).as.viewLit.itemCount == 3u) &&
                                   !(*s).as.forIn.isSlice &&
                                   (loopTy.len == 0u || VexCheck_isIntType(loopTy));
                if (isSteppedRange) {
                    readonly VexExpr *rBase = (*iterExpr).as.viewLit.items[0];
                    readonly VexExpr *rStep = (*iterExpr).as.viewLit.items[1];
                    VexCheck_exprLiveness(sc, rBase);
                    VexCheck_exprLiveness(sc, rStep);
                    if (rStep) {
                        VexInferredType spt = VexCheck_inferType(sc, rStep);
                        if (spt.isKnown && (spt.isSlice || (!VexCheck_isIntType(spt.name) && !VexStr_equalsC(spt.name, "int_lit")))) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*rStep).line), (u32)((*rStep).col),
                                              "[RANGE] scalar range step must be an integer, got '%.*s%s'",
                                              (int) spt.name.len, spt.name.data, spt.isSlice ? "[]" : "");
                            (*sc).hadError = true;
                        }
                        i64 stepConst = 1;
                        if (VexCheck_evalConstIntWithInits(rStep, nullptr, 0u, &stepConst) && stepConst == 0) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*iterExpr).line), (u32)((*iterExpr).col),
                                              "[RANGE] scalar range step cannot be 0 (infinite loop)");
                            (*sc).hadError = true;
                        }
                    }
                    if (loopTy.len == 0u) {
                        loopTy = VexStr_fromC("u64");
                    }
                } else if (isScalarRange || isBareRange) {
                    VexStr rangeTy = isScalarRange
                                         ? (*(*iterExpr).as.slice.object).as.lit
                                         : (loopTy.len > 0u ? loopTy : VexStr_fromC("i32"));
                    readonly VexExpr *rStart = isScalarRange ? (*iterExpr).as.slice.start : (*iterExpr).as.viewLit.items[0];
                    readonly VexExpr *rEnd = isScalarRange ? (*iterExpr).as.slice.end : (*iterExpr).as.viewLit.items[1];
                    readonly VexExpr *rStep = isScalarRange
                                                  ? (*iterExpr).as.slice.step
                                                  : ((*iterExpr).as.viewLit.itemCount == 3u ? (*iterExpr).as.viewLit.items[2] : nullptr);
                    if (!VexCheck_isIntType(rangeTy)) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*iterExpr).line), (u32)((*iterExpr).col),
                                          "[RANGE] scalar range requires an integer primitive type (i8..i64, u8..u64, bytes), got '%.*s'",
                                          (int) rangeTy.len, rangeTy.data);
                        (*sc).hadError = true;
                    }
                    if (!rStart || !rEnd) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*iterExpr).line), (u32)((*iterExpr).col),
                                          "[RANGE] scalar range '%.*s[first, last]' requires both 'first' and 'last' bounds",
                                          (int) rangeTy.len, rangeTy.data);
                        (*sc).hadError = true;
                    }
                    VexCheck_exprLiveness(sc, rStart);
                    VexCheck_exprLiveness(sc, rEnd);
                    VexCheck_exprLiveness(sc, rStep);
                    if (rStart) {
                        VexInferredType st = VexCheck_inferType(sc, rStart);
                        if (st.isKnown && (st.isSlice || (!VexCheck_isIntType(st.name) && !VexStr_equalsC(st.name, "int_lit")))) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*rStart).line), (u32)((*rStart).col),
                                              "[RANGE] scalar range start bound must be an integer, got '%.*s%s'",
                                              (int) st.name.len, st.name.data, st.isSlice ? "[]" : "");
                            (*sc).hadError = true;
                        }
                    }
                    if (rEnd) {
                        VexInferredType et = VexCheck_inferType(sc, rEnd);
                        if (et.isKnown && (et.isSlice || (!VexCheck_isIntType(et.name) && !VexStr_equalsC(et.name, "int_lit")))) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*rEnd).line), (u32)((*rEnd).col),
                                              "[RANGE] scalar range end bound must be an integer, got '%.*s%s'",
                                              (int) et.name.len, et.name.data, et.isSlice ? "[]" : "");
                            (*sc).hadError = true;
                        }
                    }
                    if (rStep) {
                        VexInferredType spt = VexCheck_inferType(sc, rStep);
                        if (spt.isKnown && (spt.isSlice || (!VexCheck_isIntType(spt.name) && !VexStr_equalsC(spt.name, "int_lit")))) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*rStep).line), (u32)((*rStep).col),
                                              "[RANGE] scalar range step must be an integer, got '%.*s%s'",
                                              (int) spt.name.len, spt.name.data, spt.isSlice ? "[]" : "");
                            (*sc).hadError = true;
                        }
                    }
                    i64 startConst = 0;
                    i64 endConst = 0;
                    i64 stepConst = 1;
                    bool hasStartConst = rStart &&
                                         VexCheck_evalConstIntWithInits(rStart, nullptr, 0u, &startConst);
                    bool hasEndConst = rEnd &&
                                       VexCheck_evalConstIntWithInits(rEnd, nullptr, 0u, &endConst);
                    bool hasStepConst = rStep
                                            ? VexCheck_evalConstIntWithInits(rStep, nullptr, 0u, &stepConst)
                                            : true;
                    if (VexCheck_isIntType(rangeTy) && vex_prim_is_unsigned(rangeTy)) {
                        if (hasStartConst && startConst < 0) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*iterExpr).line), (u32)((*iterExpr).col),
                                              "[RANGE] unsigned scalar range '%.*s' cannot have negative start bound %lld",
                                              (int) rangeTy.len, rangeTy.data, (long long) startConst);
                            (*sc).hadError = true;
                        }
                        if (hasEndConst && endConst < 0) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*iterExpr).line), (u32)((*iterExpr).col),
                                              "[RANGE] unsigned scalar range '%.*s' cannot have negative end bound %lld",
                                              (int) rangeTy.len, rangeTy.data, (long long) endConst);
                            (*sc).hadError = true;
                        }
                    }
                    if (hasStepConst && stepConst == 0) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*iterExpr).line), (u32)((*iterExpr).col),
                                          "[RANGE] scalar range step cannot be 0 (infinite loop)");
                        (*sc).hadError = true;
                    }
                    if (hasStartConst && hasEndConst && hasStepConst && stepConst != 0) {
                        if (stepConst > 0 && startConst > endConst) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*iterExpr).line), (u32)((*iterExpr).col),
                                              "[RANGE] scalar range '%.*s[%lld, %lld, %lld]' has positive step with first > last (mismatched direction)",
                                              (int) rangeTy.len, rangeTy.data, (long long) startConst, (long long) endConst, (long long) stepConst);
                            (*sc).hadError = true;
                        } else if (stepConst < 0 && startConst < endConst) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*iterExpr).line), (u32)((*iterExpr).col),
                                              "[RANGE] scalar range '%.*s[%lld, %lld, %lld]' has negative step with first < last (mismatched direction)",
                                              (int) rangeTy.len, rangeTy.data, (long long) startConst, (long long) endConst, (long long) stepConst);
                            (*sc).hadError = true;
                        }
                    }
                    if (loopTy.len > 0u) {
                        VexInferredType elemTy;
                        elemTy.name = rangeTy;
                        elemTy.isSlice = false;
                        elemTy.isLiteral = false;
                        elemTy.isKnown = true;
                        if ((*s).as.forIn.isSlice || !VexCheck_typesCompatible(sc, loopTy, false, elemTy)) {
                            vex_err_cast_variable_type_does_not_match((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.forIn.typeName.data, (bytes)((i32) (*s).as.forIn.typeName.len)), (*s).as.forIn.isSlice ? "[]" : "", VexStr_fromParts(rangeTy.data, (bytes)((i32) rangeTy.len)));
                            (*sc).hadError = true;
                        }
                    } else {
                        loopTy = rangeTy;
                    }
                } else {
                    VexCheck_exprLiveness(sc, (*s).as.forIn.iterable);
                    VexInferredType itTy = VexCheck_inferType(sc, (*s).as.forIn.iterable);
                    if (itTy.isKnown && !itTy.isSlice &&
                        (VexStr_equalsC(itTy.name, "Array") || VexStr_equalsC(itTy.name, "array"))) {
                        const VexStr *gArgs = nullptr;
                        bytes gCount = 0u;
                        if (VexCheck_resolveExprGenericArgs(sc, (*s).as.forIn.iterable, &gArgs, &gCount) && gCount == 1u) {
                            itTy.name = gArgs[0];
                            itTy.isSlice = true;
                        }
                    }
                    if (itTy.isKnown && !itTy.isSlice &&
                        !VexStr_equalsC(itTy.name, "Range") &&
                        !VexStr_equalsC(itTy.name, "range") &&
                        !VexStr_equalsC(itTy.name, "any") &&
                        !VexCheck_isSubclassOf(sc, itTy.name, VexStr_fromC("Iterable")) &&
                        !VexCheck_isSubclassOf(sc, itTy.name, VexStr_fromC("ArrayIterator")) &&
                        !VexCheck_isSubclassOf(sc, itTy.name, VexStr_fromC("LinkedIterator"))) {
                        vex_err_type_iterable_must_slice_t_range((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts(itTy.name.data, (bytes)((i32) itTy.name.len)));
                        (*sc).hadError = true;
                    } else if (itTy.isKnown && (*s).as.forIn.typeName.len > 0u &&
                               !VexStr_equalsC(itTy.name, "any") &&
                               !((*sc).currentFile && VexCheck_isClassGenericParam((*sc).currentFile, (*s).as.forIn.typeName)) &&
                               !((*sc).currentFile && VexCheck_isClassGenericParam((*sc).currentFile, itTy.name))) {
                        if (itTy.isSlice) {
                            VexInferredType elemTy;
                            elemTy.name = itTy.name;
                            elemTy.isSlice = false;
                            elemTy.isLiteral = false;
                            elemTy.isKnown = true;
                            if (!VexCheck_typesCompatible(sc, (*s).as.forIn.typeName, (*s).as.forIn.isSlice, elemTy)) {
                                vex_err_cast_variable_type_does_not_match((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.forIn.typeName.data, (bytes)((i32) (*s).as.forIn.typeName.len)), (*s).as.forIn.isSlice ? "[]" : "", VexStr_fromParts(itTy.name.data, (bytes)((i32) itTy.name.len)));
                                (*sc).hadError = true;
                            }
                        } else if (VexStr_equalsC(itTy.name, "Range") || VexStr_equalsC(itTy.name, "range")) {
                            if ((*s).as.forIn.isSlice || !VexCheck_isIntType((*s).as.forIn.typeName)) {
                                vex_err_cast_over_range_requires_integer_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.forIn.typeName.data, (bytes)((i32) (*s).as.forIn.typeName.len)), (*s).as.forIn.isSlice ? "[]" : "");
                                (*sc).hadError = true;
                            }
                        }
                    }
                    if (loopTy.len == 0u) {
                        if (itTy.isKnown && itTy.isSlice) {
                            loopTy = itTy.name;
                        } else if (itTy.isKnown && VexStr_equalsC(itTy.name, "Range")) {
                            loopTy = VexStr_fromC("i64");
                        }
                    }
                }
                VexScope_add(sc, (*s).as.forIn.varName, loopTy,
                             (*s).as.forIn.isSlice, (*s).as.forIn.isFinal,
                             (*s).as.forIn.isAtomic, false, false, 0u, (*s).line);
                VexCheck_checkLoopBody(sc, (*s).as.forIn.body, (*s).as.forIn.bodyCount);
                (*sc).count = loopSaved;
                break;
            }

            case VEX_STMT_SWITCH: {
                VexCheck_exprLiveness(sc, (*s).as.switchStmt.expr);
                if ((*s).as.switchStmt.caseCount == 0u) {
                    vex_warn_switch_empty_switch_statement((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                }
                VexInferredType swTy = VexCheck_inferType(sc, (*s).as.switchStmt.expr);
                readonly VexParamDecl *swParamDecl = (swTy.isKnown && !swTy.isSlice)
                                                         ? vex_overseer_find_param_decl((*sc).overseer, (*sc).currentFile, swTy.name, nullptr)
                                                         : nullptr;
                if (swTy.isKnown && (swTy.isSlice ||
                                     (!VexCheck_isIntType(swTy.name) &&
                                      !vex_prim_is_bits(swTy.name) &&
                                      !VexStr_equalsC(swTy.name, "int_lit") &&
                                      !VexStr_equalsC(swTy.name, "utf8") &&
                                      !VexStr_equalsC(swTy.name, "string") &&
                                      !VexStr_equalsC(swTy.name, "any") &&
                                      !VexStr_equalsC(swTy.name, "Enum") &&
                                      !VexCheck_isEnumType(sc, swTy.name) &&
                                      !VexCheck_isCoexistType(swTy.name) &&
                                      swParamDecl == nullptr &&
                                      !VexCheck_isPrimWrapperType(sc, swTy.name)))) {
                    vex_err_switch_switch_expression_must_integer_utf8((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts(swTy.name.data, (bytes)((i32) swTy.name.len)), swTy.isSlice ? "[]" : "");
                    (*sc).hadError = true;
                }
                VexCheck_switchExhaustive(sc, s);
                bool hasSwBind = (*s).as.switchStmt.bindName.len > 0u;
                bytes swBindScopeStart = (*sc).count;
                if (hasSwBind) {
                    (*sc).scopeDepth = (*sc).scopeDepth + 1u;
                    VexScope_add(sc, (*s).as.switchStmt.bindName,
                                 swTy.isKnown ? swTy.name : VexStr_fromC("any"),
                                 swTy.isKnown ? swTy.isSlice : false,
                                 false, false, false, false, VexScope_nextGroup(sc),
                                 (*s).line);
                    VexLocalVar *bv = &(*sc).vars[(*sc).count - 1u];
                    const VexStr *swGenArgs = nullptr;
                    bytes swGenCount = 0u;
                    if (VexCheck_resolveExprGenericArgs(sc, (*s).as.switchStmt.expr, &swGenArgs, &swGenCount)) {
                        (*bv).genericArgs = swGenArgs;
                        (*bv).genericArgCount = swGenCount;
                    }
                    (*bv).wasRead = true;
                }
                bool isCoexistSw = swTy.isKnown && !swTy.isSlice && VexCheck_isCoexistType(swTy.name);
                VexStr coexistSubjName = VexStr_fromC("");
                if (hasSwBind) {
                    coexistSubjName = (*s).as.switchStmt.bindName;
                } else if ((*s).as.switchStmt.expr && (*(*s).as.switchStmt.expr).kind == VEX_EXPR_IDENT) {
                    coexistSubjName = (*(*s).as.switchStmt.expr).as.lit;
                }
                bytes snapN = (*sc).count;
                u32 beforeSelfDecon = (*sc).selfDeconLine;
                u32 mergedSelfDecon = beforeSelfDecon;
                VexLiveState *before = nullptr;
                VexLiveState *merged = nullptr;
                bool *beforeNull = nullptr;
                bool *mergedNull = nullptr;
                if (snapN > 0u) {
                    before = (VexLiveState*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(VexLiveState));
                    merged = (VexLiveState*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(VexLiveState));
                    beforeNull = (bool*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(bool));
                    mergedNull = (bool*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(bool));
                    bool hasDefaultArm = false;
                    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                        if ((*s).as.switchStmt.cases[c].isDefault) {
                            hasDefaultArm = true;
                            break;
                        }
                    }
                    for (bytes k = 0u; k < snapN; k++) {
                        before[k] = (*sc).vars[k].state;
                        merged[k] = (*sc).vars[k].state;
                        beforeNull[k] = (*sc).vars[k].isNullKnown;
                        mergedNull[k] = hasDefaultArm ? true : (*sc).vars[k].isNullKnown;
                    }
                }
                (*sc).switchDepth = (*sc).switchDepth + 1u;
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    (*sc).selfDeconLine = beforeSelfDecon;
                    for (bytes k = 0u; k < snapN; k++) {
                        (*sc).vars[k].state = before[k];
                        (*sc).vars[k].isNullKnown = beforeNull[k];
                    }
                    VexStr cTy = VexStr_fromC("");
                    bool cSl = false;
                    const VexStr *cGenArgs = nullptr;
                    bytes cGenCount = 0u;
                    VexStr cVar = VexStr_fromC("");
                    bool isCoexistArm = isCoexistSw &&
                                        VexCheck_extractCoexistCase(&(*s).as.switchStmt.cases[c],
                                                                    &cTy, &cSl, &cGenArgs, &cGenCount, &cVar);
                    if (!isCoexistArm) {
                        for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
                            VexCheck_exprLiveness(sc, (*s).as.switchStmt.cases[c].values[vi]);
                        }
                    }
                    VexLocalVar *narrowedSwVar = nullptr;
                    VexStr prevNarrowVariant;
                    memset(&prevNarrowVariant, 0, sizeof(VexStr));
                    VexStr paramSubjName = hasSwBind ? (*s).as.switchStmt.bindName
                                                     : (((*s).as.switchStmt.expr && (*(*s).as.switchStmt.expr).kind == VEX_EXPR_IDENT)
                                                            ? (*(*s).as.switchStmt.expr).as.lit
                                                            : VexStr_fromC(""));
                    if (swParamDecl && paramSubjName.len > 0u &&
                        !(*s).as.switchStmt.cases[c].isDefault && (*s).as.switchStmt.cases[c].valueCount == 1u) {
                        readonly VexExpr *cvExpr = (*s).as.switchStmt.cases[c].values[0];
                        if (cvExpr && (*cvExpr).kind == VEX_EXPR_MEMBER &&
                            (*cvExpr).as.member.object && (*(*cvExpr).as.member.object).kind == VEX_EXPR_IDENT &&
                            VexStr_equals((*(*cvExpr).as.member.object).as.lit, (*swParamDecl).name) &&
                            vex_overseer_find_param_variant(swParamDecl, (*cvExpr).as.member.field, nullptr) != nullptr) {
                            narrowedSwVar = VexScope_find(sc, paramSubjName);
                            if (narrowedSwVar) {
                                prevNarrowVariant = (*narrowedSwVar).paramVariant;
                                (*narrowedSwVar).paramVariant = (*cvExpr).as.member.field;
                            }
                        }
                    }
                    bytes caseScopeStart = (*sc).count;
                    bool pushedCaseBind = false;
                    VexStr bindTargetName = cVar.len > 0u ? cVar : (isCoexistArm ? coexistSubjName : VexStr_fromC(""));
                    if (isCoexistArm && bindTargetName.len > 0u) {
                        (*sc).scopeDepth = (*sc).scopeDepth + 1u;
                        VexScope_add(sc, bindTargetName, cTy, cSl,
                                     false, false, false, false, VexScope_nextGroup(sc),
                                     (*s).as.switchStmt.cases[c].line);
                        VexLocalVar *cv = &(*sc).vars[(*sc).count - 1u];
                        (*cv).genericArgs = cGenArgs;
                        (*cv).genericArgCount = cGenCount;
                        (*cv).wasRead = true;
                        pushedCaseBind = true;
                    } else if (!isCoexistSw && (*s).as.switchStmt.cases[c].isTypeCase &&
                               (*s).as.switchStmt.cases[c].caseVarName.len > 0u) {
                        (*sc).scopeDepth = (*sc).scopeDepth + 1u;
                        VexScope_add(sc, (*s).as.switchStmt.cases[c].caseVarName,
                                     (*s).as.switchStmt.cases[c].caseTypeName,
                                     (*s).as.switchStmt.cases[c].caseIsSlice,
                                     false, false, false, false, VexScope_nextGroup(sc),
                                     (*s).as.switchStmt.cases[c].line);
                        VexLocalVar *cv = &(*sc).vars[(*sc).count - 1u];
                        (*cv).genericArgs = (*s).as.switchStmt.cases[c].caseGenericArgs;
                        (*cv).genericArgCount = (*s).as.switchStmt.cases[c].caseGenericArgCount;
                        (*cv).wasRead = true;
                        pushedCaseBind = true;
                    }
                    if ((*s).as.switchStmt.cases[c].guard) {
                        readonly VexExpr *gexpr = (*s).as.switchStmt.cases[c].guard;
                        VexCheck_exprLiveness(sc, gexpr);
                        VexInferredType gty = VexCheck_inferType(sc, gexpr);
                        if (gty.isKnown && (gty.isSlice || !VexStr_equalsC(gty.name, "bool"))) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*gexpr).line), (u32)((*gexpr).col),
                                              "%s:%u:%u: error: [SWITCH]: case guard expression must have type 'bool' (got '%.*s%s')\n",
                                              (*sc).filename, (u32)((*gexpr).line), (u32)((*gexpr).col),
                                              (i32) gty.name.len, gty.name.data, gty.isSlice ? "[]" : "");
                            (*sc).hadError = true;
                        }
                    }
                    (*sc).branchDepth = (*sc).branchDepth + 1u;
                    VexCheck_stmts(sc, (*s).as.switchStmt.cases[c].body, (*s).as.switchStmt.cases[c].bodyCount);
                    (*sc).branchDepth = (*sc).branchDepth - 1u;
                    if (narrowedSwVar) {
                        (*narrowedSwVar).paramVariant = prevNarrowVariant;
                    }
                    if (pushedCaseBind) {
                        (*sc).count = caseScopeStart;
                        (*sc).scopeDepth = (*sc).scopeDepth - 1u;
                    }
                    bool caseExits = VexCheck_stmtsAlwaysExit(
                        sc, (*s).as.switchStmt.cases[c].body, (*s).as.switchStmt.cases[c].bodyCount, false);
                    if (!caseExits) {
                        if ((*sc).selfDeconLine > 0u && mergedSelfDecon == 0u) {
                            mergedSelfDecon = (*sc).selfDeconLine;
                        }
                        for (bytes k = 0u; k < snapN; k++) {
                            if ((*sc).vars[k].state == VEX_LIVE_DECONSTRUCTED) {
                                merged[k] = VEX_LIVE_DECONSTRUCTED;
                            }
                            if (!(*sc).vars[k].isNullKnown) {
                                mergedNull[k] = false;
                            }
                        }
                    }
                }
                (*sc).switchDepth = (*sc).switchDepth - 1u;
                (*sc).selfDeconLine = mergedSelfDecon;
                for (bytes k = 0u; k < snapN; k++) {
                    (*sc).vars[k].state = merged[k];
                    (*sc).vars[k].isNullKnown = mergedNull[k];
                }
                if (hasSwBind) {
                    (*sc).count = swBindScopeStart;
                    (*sc).scopeDepth = (*sc).scopeDepth - 1u;
                }
                break;
            }

            case VEX_STMT_BREAK:
                if ((*sc).loopDepth == 0u && (*sc).switchDepth == 0u) {
                    vex_err_ctrl_break_only_valid_inside_loop((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                    (*sc).hadError = true;
                }
                break;

            case VEX_STMT_CONTINUE:
                if ((*sc).loopDepth == 0u) {
                    vex_err_ctrl_continue_only_valid_inside_loop((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                    (*sc).hadError = true;
                }
                break;

            case VEX_STMT_EXPR:
                if ((*s).as.exprStmt.expr && !VexCheck_exprHasSideEffect((*s).as.exprStmt.expr)) {
                    readonly VexExpr *se = (*s).as.exprStmt.expr;
                    string hint = "";
                    if ((*se).kind == VEX_EXPR_BINARY) {
                        if ((*se).as.binary.op == VEX_TOK_GTE) {
                            hint = " (did you mean '>>='?)";
                        } else if ((*se).as.binary.op == VEX_TOK_LTE) {
                            hint = " (did you mean '<<='?)";
                        } else if ((*se).as.binary.op == VEX_TOK_EQ) {
                            hint = " (did you mean '='?)";
                        }
                    }
                    vex_err_op_no_effect_expression_statement_has_no_side((*sc).filename, (u32)((*s).line), (u32)((*s).col), hint);
                    (*sc).hadError = true;
                }
                VexCheck_exprLiveness(sc, (*s).as.exprStmt.expr);
                break;

            case VEX_STMT_BLOCK:
                vex_warn_block_standalone_bare_block((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                VexCheck_stmts(sc, (*s).as.block.stmts, (*s).as.block.count);
                break;
        }
    }
    for (bytes k = savedCount; k < (*sc).count; k++) {
        readonly VexLocalVar *uv = &(*sc).vars[k];
        if (!(*uv).wasRead && !(*uv).isParam && (*uv).name.len > 0u &&
            (*uv).name.data[0] != '_' && !VexStr_equalsC((*uv).name, "self")) {
            vex_warn_w_dead_001_unused_local_variable((*sc).filename, (u32)((*uv).declLine), VexStr_fromParts((*uv).name.data, (bytes)((i32) (*uv).name.len)));
        }
    }
    (*sc).scopeDepth = (*sc).scopeDepth - 1u;
    (*sc).count = savedCount;
}



/**
 * Validates case-sensitive file/class naming, duplicate directory collisions,
 * package rules, primitive shadowing, annotations, final/atomic qualifiers,
 * exhaustive enum switch, primitive-only ==, #hotcode, #notnull, and UAF/DF.
 * @param arena     compiler arena
 * @param files     array of parsed VexFile units
 * @param fileCount number of files
 * @return true when all checks pass with zero errors
 */
static bool VexCheck_isNonAbiSafeType(VexStr ty)
{
    return VexStr_equalsC(ty, "sync") ||
           VexStr_equalsC(ty, "lazy") ||
           VexStr_equalsC(ty, "reactive") ||
           VexStr_equalsC(ty, "future") ||
           VexStr_equalsC(ty, "maybe") ||
           VexStr_equalsC(ty, "probable") ||
           VexStr_equalsC(ty, "virtual") ||
           VexStr_equalsC(ty, "mail") ||
           VexStr_equalsC(ty, "secure") ||
           VexStr_equalsC(ty, "transient") ||
           VexStr_equalsC(ty, "paged") ||
           VexStr_equalsC(ty, "str256") ||
           VexStr_equalsC(ty, "str512") ||
           VexStr_equalsC(ty, "coexist") ||
           VexStr_equalsC(ty, "try");
}

static bool VexCheck_endsWithC(VexStr s, const char *suffix)
{
    bytes slen = strlen(suffix);
    if (s.len < slen) {
        return false;
    }
    return memcmp(s.data + (s.len - slen), suffix, slen) == 0;
}

static bool VexCheck_isVersionedSo(VexStr hdr)
{
    if (hdr.len < 5u) {
        return false;
    }
    for (bytes i = 0u; i + 4u <= hdr.len; i++) {
        if (hdr.data[i] == '.' && hdr.data[i + 1u] == 's' &&
            hdr.data[i + 2u] == 'o' && hdr.data[i + 3u] == '.') {
            if (i == 0u || i + 4u >= hdr.len) {
                return false;
            }
            bool sawDigit = false;
            bool prevDot = true;
            for (bytes j = i + 4u; j < hdr.len; j++) {
                char c = hdr.data[j];
                if (c >= '0' && c <= '9') {
                    sawDigit = true;
                    prevDot = false;
                } else if (c == '.' && !prevDot && j + 1u < hdr.len) {
                    prevDot = true;
                } else {
                    return false;
                }
            }
            return sawDigit;
        }
    }
    return false;
}

static bool VexCheck_isFrameworkInstallPath(VexStr hdr)
{
    const char *needle = ".framework/";
    bytes nlen = 11u;
    if (hdr.len <= nlen) {
        return false;
    }
    for (bytes i = 0u; i + nlen < hdr.len; i++) {
        if (memcmp(hdr.data + i, needle, nlen) == 0) {
            if (i == 0u) {
                return false;
            }
            bytes nameStart = i + nlen;
            if (nameStart >= hdr.len) {
                return false;
            }
            for (bytes j = nameStart; j < hdr.len; j++) {
                char c = hdr.data[j];
                if (c == '/' || c == '\\') {
                    return false;
                }
            }
            return true;
        }
    }
    return false;
}

static bool VexCheck_isValidExternTarget(VexStr hdr)
{
    if (hdr.len == 0u) {
        return false;
    }
    return VexCheck_endsWithC(hdr, ".h") ||
           VexCheck_endsWithC(hdr, ".hpp") ||
           VexCheck_endsWithC(hdr, ".rs") ||
           VexCheck_endsWithC(hdr, ".framework") ||
           VexCheck_isFrameworkInstallPath(hdr) ||
           VexCheck_endsWithC(hdr, ".class") ||
           VexCheck_endsWithC(hdr, ".jar") ||
           VexCheck_endsWithC(hdr, ".so") ||
           VexCheck_isVersionedSo(hdr) ||
           VexCheck_endsWithC(hdr, ".dylib") ||
           VexCheck_endsWithC(hdr, ".dll") ||
           VexCheck_endsWithC(hdr, ".a") ||
           VexCheck_endsWithC(hdr, ".o") ||
           VexCheck_endsWithC(hdr, ".wasm") ||
           VexCheck_endsWithC(hdr, ".vexc");
}

static fn VexCheck_checkUnusedVars(VexScope *sc)
{
    readonly VexMethod *meth = (*sc).currentMethod;
    bool skipParams = meth && ((*meth).isOverride || (*meth).isAbstract || (*meth).isIntrinsic);
    for (bytes k = 0u; k < (*sc).count; k++) {
        readonly VexLocalVar *v = &(*sc).vars[k];
        if ((*v).wasRead || (*v).name.len == 0u || (*v).name.data[0] == '_' ||
            VexStr_equalsC((*v).name, "self")) {
            continue;
        }
        if ((*v).isParam) {
            if (skipParams) {
                continue;
            }
            if (meth && VexStr_equalsC((*meth).name, "main") && VexStr_equalsC((*v).name, "args")) {
                continue;
            }
            vex_warn_w_dead_002_unused_parameter((*sc).filename, (u32)((*v).declLine), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
        } else {
            vex_warn_w_dead_001_unused_local_variable((*sc).filename, (u32)((*v).declLine), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
        }
    }
}

static bool VexCheck_isBitwiseOp(VexTokenKind op)
{
    return op == VEX_TOK_AMP || op == VEX_TOK_PIPE || op == VEX_TOK_CARET;
}

static bool VexCheck_isCmpOrLogicOp(VexTokenKind op)
{
    return op == VEX_TOK_EQ || op == VEX_TOK_NEQ ||
           op == VEX_TOK_LT || op == VEX_TOK_LTE ||
           op == VEX_TOK_GT || op == VEX_TOK_GTE ||
           op == VEX_TOK_AND || op == VEX_TOK_OR;
}

static u32 VexCheck_numWidth(VexStr ty)
{
    if (VexStr_equalsC(ty, "i8") || VexStr_equalsC(ty, "u8")) {
        return 8u;
    }
    if (VexStr_equalsC(ty, "i16") || VexStr_equalsC(ty, "u16") ||
        VexStr_equalsC(ty, "f16") || VexStr_equalsC(ty, "b16")) {
        return 16u;
    }
    if (VexStr_equalsC(ty, "i32") || VexStr_equalsC(ty, "u32") || VexStr_equalsC(ty, "f32")) {
        return 32u;
    }
    if (VexStr_equalsC(ty, "i64") || VexStr_equalsC(ty, "u64") ||
        VexStr_equalsC(ty, "f64") || VexStr_equalsC(ty, "bytes")) {
        return 64u;
    }
    if (VexStr_equalsC(ty, "i128") || VexStr_equalsC(ty, "u128")) {
        return 128u;
    }
    return 0u;
}



static VexPlannedLocal *VexPlanned_findLocal(VexPlannedCtx *pc, VexStr name)
{
    for (bytes i = (*pc).localCount; i > 0u; i--) {
        if (VexStr_equals((*pc).locals[i - 1u].name, name)) {
            return &(*pc).locals[i - 1u];
        }
    }
    return nullptr;
}

static fn VexPlanned_markImportType(VexPlannedCtx *pc, VexStr ty)
{
    if (ty.len == 0u) {
        return;
    }
    for (bytes i = 0u; i < (*(*pc).file).importCount && i < 256u; i++) {
        if (VexStr_equals((*(*pc).file).imports[i].className, ty)) {
            (*pc).usedImport[i] = true;
        }
    }
}

static fn VexPlanned_markMemberName(VexPlannedCtx *pc, VexStr name)
{
    for (bytes i = 0u; i < (*(*pc).file).fieldCount && i < 256u; i++) {
        if (VexStr_equals((*(*pc).file).fields[i].name, name)) {
            (*pc).usedField[i] = true;
        }
    }
    for (bytes i = 0u; i < (*(*pc).file).methodCount && i < 256u; i++) {
        if (VexStr_equals((*(*pc).file).methods[i].name, name)) {
            (*pc).usedMethod[i] = true;
        }
    }
    VexPlanned_markImportType(pc, name);
}

static fn VexPlanned_walkStmts(VexPlannedCtx *pc, VexStmt *readonly *stmts, bytes count);

/**
 * Walks a target method body under inTaskLambda = true to catch unprotected
 * module-global accesses through indirect Class::method or fn(...) callbacks.
 * @param pc       current planned-checks context
 * @param ownerCls class declaring the callback method
 * @param methName method name to resolve and inspect
 */
static fn VexPlanned_walkTaskCallbackMethod(VexPlannedCtx *pc, readonly VexFile *ownerCls, VexStr methName)
{
    if (!pc || !ownerCls || (*pc).taskWalkDepth >= 4u || VexCheck_isStdlibPath((*ownerCls).filename)) {
        return;
    }
    readonly VexMethod *tm = VexCheck_findMethod(ownerCls, methName);
    if (!tm || (*tm).isIntrinsic || (*tm).isAbstract || (*tm).bodyCount == 0u) {
        return;
    }
    readonly VexFile *prevFile = (*pc).file;
    bool prevTask = (*pc).inTaskLambda;
    (*pc).file = ownerCls;
    (*pc).inTaskLambda = true;
    (*pc).taskWalkDepth = (*pc).taskWalkDepth + 1u;
    VexPlanned_walkStmts(pc, (*tm).body, (*tm).bodyCount);
    (*pc).taskWalkDepth = (*pc).taskWalkDepth - 1u;
    (*pc).inTaskLambda = prevTask;
    (*pc).file = prevFile;
}

static fn VexPlanned_walkExpr(VexPlannedCtx *pc, readonly VexExpr *e)
{
    if (!e) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_IDENT: {
            VexPlanned_markMemberName(pc, (*e).as.lit);
            VexPlannedLocal *loc = VexPlanned_findLocal(pc, (*e).as.lit);
            if (loc && (*loc).isSync && (*pc).inHotcode && (*pc).loopDepth > 0u) {
                vex_warn_w_thread_004_sync_in_hotcode_loop((*(*pc).file).filename, (u32)((*e).line), (u32)((*e).col));
            }
            if ((*pc).inTaskLambda && !VexCheck_isStdlibPath((*(*pc).file).filename)) {
                for (bytes m = 0u; m < (*(*pc).file).modVarCount; m++) {
                    readonly VexModuleVar *mv = &(*(*pc).file).modVars[m];
                    if (VexStr_equals((*mv).name, (*e).as.lit) &&
                        !(*mv).isAtomic && !(*mv).isFinal &&
                        !VexStr_equalsC((*mv).typeName, "sync") &&
                        !VexStr_equalsC((*mv).typeName, "atomic") &&
                        !VexStr_equalsC((*mv).typeName, "final")) {
                        vex_err_thread_global_unprotected_module_var((*(*pc).file).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*mv).name.data, (bytes)((i32) (*mv).name.len)));
                        *(*pc).ok = false;
                    }
                }
            }
            break;
        }
        case VEX_EXPR_MEMBER: {
            VexPlanned_markMemberName(pc, (*e).as.member.field);
            VexPlanned_walkExpr(pc, (*e).as.member.object);
            break;
        }
        case VEX_EXPR_BINARY: {
            VexTokenKind op = (*e).as.binary.op;
            readonly VexExpr *lhs = (*e).as.binary.left;
            readonly VexExpr *rhs = (*e).as.binary.right;
            if ((VexCheck_isBitwiseOp(op) &&
                 ((lhs && (*lhs).kind == VEX_EXPR_BINARY && (*lhs).parenDepth == 0u && VexCheck_isCmpOrLogicOp((*lhs).as.binary.op)) ||
                  (rhs && (*rhs).kind == VEX_EXPR_BINARY && (*rhs).parenDepth == 0u && VexCheck_isCmpOrLogicOp((*rhs).as.binary.op)))) ||
                (VexCheck_isCmpOrLogicOp(op) &&
                 ((lhs && (*lhs).kind == VEX_EXPR_BINARY && (*lhs).parenDepth == 0u && VexCheck_isBitwiseOp((*lhs).as.binary.op)) ||
                  (rhs && (*rhs).kind == VEX_EXPR_BINARY && (*rhs).parenDepth == 0u && VexCheck_isBitwiseOp((*rhs).as.binary.op))))) {
                vex_warn_w_shadow_004_precedence_ambiguity((*(*pc).file).filename, (u32)((*e).line), (u32)((*e).col));
            }
            VexPlanned_walkExpr(pc, lhs);
            VexPlanned_walkExpr(pc, rhs);
            break;
        }
        case VEX_EXPR_UNARY:
            VexPlanned_walkExpr(pc, (*e).as.unary.operand);
            break;
        case VEX_EXPR_POSTFIX:
            VexPlanned_walkExpr(pc, (*e).as.postfix.operand);
            break;
        case VEX_EXPR_CAST: {
            VexStr dstTy = (*e).as.cast.typeName;
            VexPlanned_markImportType(pc, dstTy);
            readonly VexExpr *opnd = (*e).as.cast.operand;
            if (opnd && (*opnd).kind == VEX_EXPR_FLOAT &&
                (VexStr_equalsC(dstTy, "f16") || VexStr_equalsC(dstTy, "b16") || VexStr_equalsC(dstTy, "f32"))) {
                char buf[128];
                bytes blen = (*opnd).as.lit.len < 127u ? (*opnd).as.lit.len : 127u;
                memcpy(buf, (*opnd).as.lit.data, blen);
                buf[blen] = '\0';
                double fv = strtod(buf, nullptr);
                if (fv < 0.0) {
                    fv = -fv;
                }
                if ((VexStr_equalsC(dstTy, "f16") && fv > 65504.0) ||
                    (VexStr_equalsC(dstTy, "f32") && fv > 3.4028235e38)) {
                    vex_err_cast_wide_literal_range((*(*pc).file).filename, (u32)((*e).line), (u32)((*e).col));
                    *(*pc).ok = false;
                }
            } else if (opnd && (*opnd).kind == VEX_EXPR_IDENT) {
                VexPlannedLocal *loc = VexPlanned_findLocal(pc, (*opnd).as.lit);
                if (loc) {
                    u32 sw = VexCheck_numWidth((*loc).typeName);
                    u32 dw = VexCheck_numWidth(dstTy);
                    if (sw > 0u && dw > 0u && dw < sw) {
                        vex_warn_w_num_002_narrowing_cast((*(*pc).file).filename, (u32)((*e).line), (u32)((*e).col));
                    }
                }
            }
            VexPlanned_walkExpr(pc, opnd);
            break;
        }
        case VEX_EXPR_CALL: {
            bool isTaskCall = false;
            if ((*e).as.call.callee) {
                if ((*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                    VexStr cn = (*(*e).as.call.callee).as.lit;
                    if (VexStr_equalsC(cn, "Thread")) {
                        isTaskCall = true;
                    }
                    if (VexStr_equalsC(cn, "probable")) {
                        for (bytes ai = 0u; ai < (*e).as.call.argCount; ai++) {
                            readonly VexExpr *arg = (*e).as.call.args[ai];
                            if (arg && (*arg).kind == VEX_EXPR_FLOAT) {
                                char buf[128];
                                bytes blen = (*arg).as.lit.len < 127u ? (*arg).as.lit.len : 127u;
                                memcpy(buf, (*arg).as.lit.data, blen);
                                buf[blen] = '\0';
                                double pv = strtod(buf, nullptr);
                                if (pv < 0.0 || pv > 1.0) {
                                    vex_err_prob_range_out_of_unit_interval((*(*pc).file).filename, (u32)((*arg).line), (u32)((*arg).col));
                                    *(*pc).ok = false;
                                }
                            }
                        }
                    }
                } else if ((*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                           (*(*e).as.call.callee).as.member.object &&
                           (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT) {
                    VexStr on = (*(*(*e).as.call.callee).as.member.object).as.lit;
                    VexStr mn = (*(*e).as.call.callee).as.member.field;
                    if (VexStr_equalsC(on, "Thread") || VexStr_equalsC(on, "Future") || VexStr_equalsC(on, "Discrete")) {
                        isTaskCall = true;
                    }
                    if (VexStr_equalsC(on, "probable") &&
                        (*e).as.call.argCount > 0u) {
                        for (bytes ai = 0u; ai < (*e).as.call.argCount; ai++) {
                            readonly VexExpr *arg = (*e).as.call.args[ai];
                            if (arg && (*arg).kind == VEX_EXPR_FLOAT) {
                                char buf[128];
                                bytes blen = (*arg).as.lit.len < 127u ? (*arg).as.lit.len : 127u;
                                memcpy(buf, (*arg).as.lit.data, blen);
                                buf[blen] = '\0';
                                double pv = strtod(buf, nullptr);
                                if (pv < 0.0 || pv > 1.0) {
                                    vex_err_prob_range_out_of_unit_interval((*(*pc).file).filename, (u32)((*arg).line), (u32)((*arg).col));
                                    *(*pc).ok = false;
                                }
                            }
                        }
                    }
                    VexPlannedLocal *loc = VexPlanned_findLocal(pc, on);
                    if (loc) {
                        if ((*loc).isVirtual && (*pc).loopDepth > 0u &&
                            (VexStr_equalsC(mn, "read") || VexStr_equalsC(mn, "get") || VexStr_equalsC(mn, "download"))) {
                            vex_warn_w_mem_003_virtual_gpu_readback_loop((*(*pc).file).filename, (u32)((*e).line), (u32)((*e).col));
                        }
                        if ((*loc).isFuture) {
                            if (VexStr_equalsC(mn, "isReady") || VexStr_equalsC(mn, "isDone")) {
                                (*loc).futureChecked = true;
                            } else if ((VexStr_equalsC(mn, "get") || VexStr_equalsC(mn, "await") || VexStr_equalsC(mn, "wait")) &&
                                       !(*loc).futureChecked && ((*pc).inHotcode || (*pc).loopDepth > 0u)) {
                                vex_warn_w_mem_005_future_unchecked_read((*(*pc).file).filename, (u32)((*e).line), (u32)((*e).col));
                            }
                        }
                        if ((*loc).isReactive) {
                            if (VexStr_equalsC(mn, "subscribe") || VexStr_equalsC(mn, "onChange") ||
                                VexStr_equalsC(mn, "watch") || VexStr_equalsC(mn, "hook")) {
                                (*loc).reactiveHooked = true;
                            } else if (VexStr_equalsC(mn, "set") || VexStr_equalsC(mn, "update")) {
                                (*loc).reactiveMutated = true;
                            }
                        }
                    }
                }
            }
            VexPlanned_walkExpr(pc, (*e).as.call.callee);
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                readonly VexExpr *arg = (*e).as.call.args[i];
                bool prevTask = (*pc).inTaskLambda;
                if (isTaskCall && arg) {
                    if ((*arg).kind == VEX_EXPR_LAMBDA) {
                        (*pc).inTaskLambda = true;
                    } else if ((*arg).kind == VEX_EXPR_FN_REF) {
                        readonly VexFile *targetCls = ((*arg).as.fnRef.owner.len > 0u && (*pc).ov)
                                                          ? vex_overseer_find_class((*pc).ov, (*arg).as.fnRef.owner)
                                                          : (*pc).file;
                        VexPlanned_walkTaskCallbackMethod(pc, targetCls, (*arg).as.fnRef.target);
                    } else if ((*arg).kind == VEX_EXPR_IDENT) {
                        VexPlannedLocal *cbLoc = VexPlanned_findLocal(pc, (*arg).as.lit);
                        if (cbLoc && (*cbLoc).boundInit) {
                            if ((*(*cbLoc).boundInit).kind == VEX_EXPR_LAMBDA) {
                                (*pc).inTaskLambda = true;
                                VexPlanned_walkExpr(pc, (*cbLoc).boundInit);
                                (*pc).inTaskLambda = prevTask;
                            } else if ((*(*cbLoc).boundInit).kind == VEX_EXPR_FN_REF) {
                                readonly VexExpr *fr = (*cbLoc).boundInit;
                                readonly VexFile *targetCls = ((*fr).as.fnRef.owner.len > 0u && (*pc).ov)
                                                                  ? vex_overseer_find_class((*pc).ov, (*fr).as.fnRef.owner)
                                                                  : (*pc).file;
                                VexPlanned_walkTaskCallbackMethod(pc, targetCls, (*fr).as.fnRef.target);
                            }
                        } else if (!cbLoc && VexCheck_findMethod((*pc).file, (*arg).as.lit) != nullptr) {
                            VexPlanned_walkTaskCallbackMethod(pc, (*pc).file, (*arg).as.lit);
                        }
                    }
                }
                VexPlanned_walkExpr(pc, arg);
                (*pc).inTaskLambda = prevTask;
            }
            break;
        }
        case VEX_EXPR_INDEX:
            VexPlanned_walkExpr(pc, (*e).as.index.object);
            VexPlanned_walkExpr(pc, (*e).as.index.index);
            break;
        case VEX_EXPR_SLICE:
            VexPlanned_walkExpr(pc, (*e).as.slice.object);
            VexPlanned_walkExpr(pc, (*e).as.slice.start);
            VexPlanned_walkExpr(pc, (*e).as.slice.end);
            break;
        case VEX_EXPR_LAMBDA:
            VexPlanned_walkStmts(pc, (*e).as.lambda.body, (*e).as.lambda.bodyCount);
            break;
        default:
            break;
    }
}

static fn VexPlanned_walkStmts(VexPlannedCtx *pc, VexStmt *readonly *stmts, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL: {
                VexPlanned_markImportType(pc, (*s).as.varDecl.typeName);
                for (bytes g = 0u; g < (*s).as.varDecl.genericArgCount; g++) {
                    VexPlanned_markImportType(pc, (*s).as.varDecl.genericArgs[g]);
                }
                if ((*s).as.varDecl.hasIntention && (*s).as.varDecl.init &&
                    (*(*s).as.varDecl.init).kind == VEX_EXPR_EMPTY_BLOCK &&
                    (*s).as.varDecl.varName.len == 0u) {
                    vex_warn_w_empty_002_blank_intention_reason((*(*pc).file).filename, (u32)((*s).line), (u32)((*s).col));
                }
                if ((*pc).localCount < 128u) {
                    VexPlannedLocal *loc = &(*pc).locals[(*pc).localCount];
                    memset(loc, 0, sizeof(VexPlannedLocal));
                    (*loc).name = (*s).as.varDecl.varName;
                    (*loc).typeName = (*s).as.varDecl.typeName;
                    (*loc).boundInit = (*s).as.varDecl.init;
                    (*loc).line = (*s).line;
                    (*loc).col = (*s).col;
                    (*loc).isReactive = VexStr_equalsC((*loc).typeName, "reactive");
                    (*loc).isFuture = VexStr_equalsC((*loc).typeName, "future");
                    (*loc).isVirtual = VexStr_equalsC((*loc).typeName, "virtual");
                    (*loc).isSync = VexStr_equalsC((*loc).typeName, "sync");
                    (*pc).localCount = (*pc).localCount + 1u;
                }
                VexPlanned_walkExpr(pc, (*s).as.varDecl.init);
                break;
            }
            case VEX_STMT_ASSIGN: {
                if ((*s).as.assign.target && (*(*s).as.assign.target).kind == VEX_EXPR_IDENT) {
                    VexPlannedLocal *loc = VexPlanned_findLocal(pc, (*(*s).as.assign.target).as.lit);
                    if (loc && (*loc).isReactive) {
                        (*loc).reactiveMutated = true;
                    }
                }
                VexPlanned_walkExpr(pc, (*s).as.assign.target);
                VexPlanned_walkExpr(pc, (*s).as.assign.value);
                break;
            }
            case VEX_STMT_IF:
                VexPlanned_walkExpr(pc, (*s).as.ifStmt.cond);
                VexPlanned_walkStmts(pc, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount);
                VexPlanned_walkStmts(pc, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount);
                break;
            case VEX_STMT_WHILE:
                VexPlanned_walkExpr(pc, (*s).as.whileStmt.cond);
                (*pc).loopDepth = (*pc).loopDepth + 1u;
                VexPlanned_walkStmts(pc, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount);
                (*pc).loopDepth = (*pc).loopDepth - 1u;
                break;
            case VEX_STMT_FOR_C:
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    VexPlanned_walkExpr(pc, (*s).as.forC.inits[k].init);
                }
                VexPlanned_walkExpr(pc, (*s).as.forC.cond);
                VexPlanned_walkExpr(pc, (*s).as.forC.step);
                (*pc).loopDepth = (*pc).loopDepth + 1u;
                VexPlanned_walkStmts(pc, (*s).as.forC.body, (*s).as.forC.bodyCount);
                (*pc).loopDepth = (*pc).loopDepth - 1u;
                break;
            case VEX_STMT_FOR_IN:
                VexPlanned_walkExpr(pc, (*s).as.forIn.iterable);
                (*pc).loopDepth = (*pc).loopDepth + 1u;
                VexPlanned_walkStmts(pc, (*s).as.forIn.body, (*s).as.forIn.bodyCount);
                (*pc).loopDepth = (*pc).loopDepth - 1u;
                break;
            case VEX_STMT_SWITCH:
                VexPlanned_walkExpr(pc, (*s).as.switchStmt.expr);
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    if ((*s).as.switchStmt.cases[c].isTypeCase) {
                        VexPlanned_markImportType(pc, (*s).as.switchStmt.cases[c].caseTypeName);
                        for (bytes g = 0u; g < (*s).as.switchStmt.cases[c].caseGenericArgCount; g++) {
                            VexPlanned_markImportType(pc, (*s).as.switchStmt.cases[c].caseGenericArgs[g]);
                        }
                    }
                    if ((*s).as.switchStmt.cases[c].guard) {
                        VexPlanned_walkExpr(pc, (*s).as.switchStmt.cases[c].guard);
                    }
                    VexPlanned_walkStmts(pc, (*s).as.switchStmt.cases[c].body, (*s).as.switchStmt.cases[c].bodyCount);
                }
                break;
            case VEX_STMT_RETURN:
                VexPlanned_walkExpr(pc, (*s).as.ret.value);
                break;
            case VEX_STMT_DECONSTRUCT:
                VexPlanned_walkExpr(pc, (*s).as.decon.target);
                if ((*s).as.decon.replacement) {
                    VexPlanned_walkExpr(pc, (*s).as.decon.replacement);
                }
                break;
            case VEX_STMT_BLOCK:
                VexPlanned_walkStmts(pc, (*s).as.block.stmts, (*s).as.block.count);
                break;
            case VEX_STMT_EXPR: {
                readonly VexExpr *ex = (*s).as.exprStmt.expr;
                if (!ex) {
                    vex_warn_w_empty_006_redundant_semicolon((*(*pc).file).filename, (u32)((*s).line), (u32)((*s).col));
                    break;
                }
                if ((*ex).kind == VEX_EXPR_CALL && (*ex).as.call.callee &&
                    (*(*ex).as.call.callee).kind == VEX_EXPR_MEMBER) {
                    VexStr mname = (*(*ex).as.call.callee).as.member.field;
                    for (bytes mi = 0u; mi < (*(*pc).file).methodCount; mi++) {
                        readonly VexMethod *rm = &(*(*pc).file).methods[mi];
                        if (VexStr_equals((*rm).name, mname) &&
                            (*rm).returnType.len > 0u &&
                            !VexStr_equalsC((*rm).returnType, "fn") &&
                            !(*rm).isConstruct) {
                            VexStr rty = (*rm).returnType;
                            bool mustUse = VexStr_equalsC(rty, "Error") ||
                                           VexStr_equalsC(rty, "coexist") ||
                                           VexStr_equalsC(rty, "secure") ||
                                           VexCheck_isCoexistType(rty) ||
                                           VexCheck_isTryType(rty);
                            if (!mustUse && (*pc).ov) {
                                readonly VexFile *retCls = vex_overseer_find_class((*pc).ov, rty);
                                if (retCls && (*retCls).isCloseable) {
                                    mustUse = true;
                                }
                            }
                            if (mustUse) {
                                vex_warn_w_dead_008_discarded_return_value((*(*pc).file).filename, (u32)((*s).line), (u32)((*s).col));
                            }
                            break;
                        }
                    }
                }
                VexPlanned_walkExpr(pc, ex);
                break;
            }
            default:
                break;
        }
    }
}

static fn VexCheck_runPlannedChecks(readonly VexOverseer *ov, readonly VexFile *f, bool *ok, u64 *usedImportBits)
{
    if ((*f).isFromVexc) {
        return;
    }
    if ((*f).isPrimitive && (*f).hasExplicitStruct && (*f).fieldCount == 0u) {
        vex_warn_w_empty_003_redundant_primitive_struct((*f).filename, 1u, 1u);
    }
    for (bytes eb = 0u; eb < (*f).externCount; eb++) {
        readonly VexExternBlock *blk = &(*f).externs[eb];
        if (VexCheck_endsWithC((*blk).header, ".class") || VexCheck_endsWithC((*blk).header, ".jar")) {
            for (bytes ef = 0u; ef < (*blk).fnCount; ef++) {
                VexStr fnName = (*blk).fns[ef].name;
                if (fnName.len > 0u && fnName.data[0] == '_') {
                    vex_err_extern_static_non_static_symbol((*f).filename, (u32)((*blk).fns[ef].line), 1u);
                    *ok = false;
                }
            }
        }
    }
    VexPlannedCtx pc;
    memset(&pc, 0, sizeof(VexPlannedCtx));
    pc.ov = ov;
    pc.file = f;
    pc.ok = ok;
    VexPlanned_markImportType(&pc, (*f).parentName);
    for (bytes ii = 0u; ii < (*f).implEntryCount; ii++) {
        VexPlanned_markImportType(&pc, (*f).implEntries[ii].ownerClass);
    }
    for (bytes fi = 0u; fi < (*f).fieldCount; fi++) {
        VexPlanned_markImportType(&pc, (*f).fields[fi].typeName);
        for (bytes g = 0u; g < (*f).fields[fi].genericArgCount; g++) {
            VexPlanned_markImportType(&pc, (*f).fields[fi].genericArgs[g]);
        }
    }
    for (bytes mi = 0u; mi < (*f).methodCount; mi++) {
        readonly VexMethod *meth = &(*f).methods[mi];
        VexPlanned_markImportType(&pc, (*meth).returnType);
        for (bytes g = 0u; g < (*meth).returnGenericArgCount; g++) {
            VexPlanned_markImportType(&pc, (*meth).returnGenericArgs[g]);
        }
        pc.localCount = 0u;
        pc.inHotcode = (*f).isHotcode || (*meth).isHotcode;
        pc.inTaskLambda = false;
        pc.loopDepth = 0u;
        for (bytes pi = 0u; pi < (*meth).paramCount; pi++) {
            VexPlanned_markImportType(&pc, (*meth).params[pi].typeName);
            for (bytes g = 0u; g < (*meth).params[pi].genericArgCount; g++) {
                VexPlanned_markImportType(&pc, (*meth).params[pi].genericArgs[g]);
            }
            if ((*meth).params[pi].isFnParam) {
                VexPlanned_markImportType(&pc, (*meth).params[pi].fnReturnType);
                for (bytes g = 0u; g < (*meth).params[pi].fnReturnGenericArgCount; g++) {
                    VexPlanned_markImportType(&pc, (*meth).params[pi].fnReturnGenericArgs[g]);
                }
                for (bytes fp = 0u; fp < (*meth).params[pi].fnParamCount; fp++) {
                    VexPlanned_markImportType(&pc, (*meth).params[pi].fnParamTypes[fp]);
                }
            }
            if (pc.localCount < 128u && (*meth).params[pi].name.len > 0u) {
                VexPlannedLocal *loc = &pc.locals[pc.localCount];
                memset(loc, 0, sizeof(VexPlannedLocal));
                (*loc).name = (*meth).params[pi].name;
                (*loc).typeName = (*meth).params[pi].typeName;
                (*loc).line = (*meth).params[pi].line;
                (*loc).col = 1u;
                (*loc).isReactive = VexStr_equalsC((*loc).typeName, "reactive");
                (*loc).isFuture = VexStr_equalsC((*loc).typeName, "future");
                (*loc).isVirtual = VexStr_equalsC((*loc).typeName, "virtual");
                (*loc).isSync = VexStr_equalsC((*loc).typeName, "sync");
                pc.localCount = pc.localCount + 1u;
            }
        }
        VexPlanned_walkStmts(&pc, (*meth).body, (*meth).bodyCount);
        for (bytes li = 0u; li < pc.localCount; li++) {
            if (pc.locals[li].isReactive && pc.locals[li].reactiveMutated && !pc.locals[li].reactiveHooked) {
                vex_warn_w_mem_006_reactive_no_hooks((*f).filename, (u32)(pc.locals[li].line), (u32)(pc.locals[li].col));
            }
        }
    }
    if (!(*f).isPrimitive) {
        for (bytes fi = 0u; fi < (*f).fieldCount && fi < 256u; fi++) {
            if ((*f).fields[fi].isPrivate && !pc.usedField[fi]) {
                vex_warn_w_dead_003_unused_private_member((*f).filename, (u32)((*f).fields[fi].line), 1u);
            }
        }
        for (bytes mi = 0u; mi < (*f).methodCount && mi < 256u; mi++) {
            if ((*f).methods[mi].isExtern && (*f).methods[mi].externAlias.len > 0u) {
                for (bytes ii = 0u; ii < (*f).importCount && ii < 256u; ii++) {
                    if ((*f).imports[ii].isExtern &&
                        VexStr_equals((*f).imports[ii].externAlias, (*f).methods[mi].externAlias)) {
                        pc.usedImport[ii] = true;
                    }
                }
            }
            if ((*f).methods[mi].isPrivate && !(*f).methods[mi].isConstruct && !(*f).methods[mi].isIntrinsic && !(*f).methods[mi].isExtern && !pc.usedMethod[mi]) {
                vex_warn_w_dead_003_unused_private_member((*f).filename, (u32)((*f).methods[mi].line), 1u);
            }
        }
    }
    if (usedImportBits) {
        for (bytes ii = 0u; ii < (*f).importCount && ii < 256u; ii++) {
            if (pc.usedImport[ii]) {
                usedImportBits[ii >> 6u] |= (1ULL << (ii & 63u));
            }
        }
    }
}

static fn VexCheck_validateAnnotList(readonly VexOverseer *ov,
                                     readonly VexFile *f,
                                     readonly VexAnnotUse *annots,
                                     bytes annotCount,
                                     u32 targetMask,
                                     VexStr itemName,
                                     u32 itemKind,
                                     bool *ok)
{
    for (bytes a = 0u; a < annotCount; a++) {
        VexAnnotUse au = annots[a];
        bool isBuiltinOwner = (au.owner.len == 0u || VexStr_equalsC(au.owner, "Annotation"));
        AnnotationId aid = isBuiltinOwner ? Annotation_findId(au.name) : ANNOT_UNKNOWN;
        readonly VexFile *declOwner = nullptr;
        bool isAmbig = false;
        readonly VexAnnotationItem *matchedItem = vex_overseer_find_annotation(
            ov, f, au.owner, au.name, &declOwner, &isAmbig);
        VexAnnotPolicy pol;
        bool hasPolicy = matchedItem != nullptr &&
                         vex_overseer_get_annot_policy(ov, matchedItem, &pol);

        bool targetOk = true;
        if (hasPolicy && pol.hasExplicitPolicy) {
            targetOk = (pol.allowedTargets & targetMask) != 0u;
        } else if (isBuiltinOwner) {
            targetOk = Annotation_allowsTarget(aid, targetMask);
        }
        if (itemKind == 1u && isBuiltinOwner && VexStr_equalsC(au.name, "hot")) {
            targetOk = false;
        }
        if (!targetOk) {
            if (itemKind == 0u) {
                vex_err_annot_target_not_allowed_class_declaration(
                    (*f).filename, (u32)(au.line),
                    VexStr_fromParts(au.name.data, (bytes)((i32) au.name.len)));
            } else if (itemKind == 1u) {
                vex_err_annot_target_not_allowed_struct_field(
                    (*f).filename, (u32)(au.line),
                    VexStr_fromParts(au.name.data, (bytes)((i32) au.name.len)),
                    VexStr_fromParts(itemName.data, (bytes)((i32) itemName.len)));
            } else {
                vex_err_annot_target_not_allowed_method(
                    (*f).filename, (u32)(au.line),
                    VexStr_fromParts(au.name.data, (bytes)((i32) au.name.len)),
                    VexStr_fromParts(itemName.data, (bytes)((i32) itemName.len)));
            }
            *ok = false;
        } else if (isBuiltinOwner && aid == ANNOT_DISCRETE && au.hasArgs && itemKind != 1u) {
            if (au.argCount > 3u) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32) au.line, 1u,
                        "%s:%u:1: error: [DISCRETE]: #discrete accepts at most 3 threadgroup dimensions (u32...3), got %zu\n",
                        (*f).filename, (u32) au.line, au.argCount);
                *ok = false;
            } else {
                for (bytes ai = 0u; ai < au.argCount; ai++) {
                    if (ai >= 4u || !au.intArgValid[ai] || au.intArgs[ai] == 0u) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32) au.line, 1u,
                                "%s:%u:1: error: [DISCRETE]: #discrete threadgroup dimension %zu must be a positive integer (>= 1)\n",
                                (*f).filename, (u32) au.line, ai + 1u);
                        *ok = false;
                    }
                }
            }
        }

        if (matchedItem && !(hasPolicy && pol.repeatable)) {
            for (bytes prev = 0u; prev < a; prev++) {
                readonly VexFile *prevOwner = nullptr;
                bool prevAmbig = false;
                readonly VexAnnotationItem *prevItem = vex_overseer_find_annotation(
                    ov, f, annots[prev].owner, annots[prev].name, &prevOwner, &prevAmbig);
                if (prevItem == matchedItem && prevOwner == declOwner) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32) au.line, 1u,
                            "%s:%u:1: error: [ANNOT-REPEAT]: annotation '#%.*s' is not repeatable on '%.*s'\n",
                            (*f).filename, (u32) au.line,
                            (i32) au.name.len, au.name.data,
                            (i32) itemName.len, itemName.data);
                    *ok = false;
                    break;
                }
            }
        }
    }
}

bool vex_check_program(VexOverseer *ov, VexCompilerArena *arena,
                       readonly VexFile *files, bytes fileCount)
{
    bool ok = true;
    g_vexCheckHadWarning = false;
    vex_diag_set_warn_hook(VexCheck_onWarn);
    u64 *importUsedBits = (fileCount > 0u && arena)
                              ? (u64*) VexCompilerArena_alloc(arena, fileCount * 4u * sizeof(u64))
                              : nullptr;
    if (importUsedBits) {
        memset(importUsedBits, 0, fileCount * 4u * sizeof(u64));
    }

    for (bytes i = 0u; i < fileCount; i++) {
        readonly VexFile *f = &files[i];
        if ((*f).isFromVexc) {
            continue;
        }

        for (bytes g = 0u; g < (*f).genericParamCount; g++) {
            VexStr gp = (*f).genericParams[g];
            if (VexCheck_findClass(files, fileCount, gp) != nullptr ||
                VexCheck_findEnum(files, fileCount, gp) != nullptr) {
                vex_warn_w_shadow_003_generic_type_parameter_shadows_class((*f).filename, VexStr_fromParts(gp.data, (bytes)((i32) gp.len)), VexStr_fromParts(gp.data, (bytes)((i32) gp.len)));
            }
        }

        VexCheck_validateAnnotList(ov, f, (*f).annots, (*f).annotCount,
                                   ANNOT_TARGET_CLASS, (*f).className, 0u, &ok);

        if ((*f).isCloseable && !(*f).isAbstract) {
            readonly VexMethod *closeMeth = nullptr;
            for (bytes mi = 0u; mi < (*f).methodCount; mi++) {
                if (VexStr_equalsC((*f).methods[mi].name, "close")) {
                    closeMeth = &(*f).methods[mi];
                    break;
                }
            }
            bool closeOk = closeMeth != nullptr &&
                           (*closeMeth).isOverride &&
                           !(*closeMeth).returnIsSlice &&
                           VexStr_equalsC((*closeMeth).returnType, "bool") &&
                           (*closeMeth).hasSelf &&
                           (*closeMeth).paramCount == 1u;
            if (!closeOk) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename,
                        closeMeth ? (u32)(*closeMeth).line : 1u, 1u,
                        "%s:%u:1: error: [CLOSEABLE]: #closeable class '%.*s' must declare '#override bool close(self)'\n",
                        (*f).filename,
                        closeMeth ? (u32)(*closeMeth).line : 1u,
                        (i32)(*f).className.len,
                        (*f).className.data);
                ok = false;
            }
        }

        VexScope declSc;
        memset(&declSc, 0, sizeof(VexScope));
        declSc.overseer = ov;
        declSc.arena = arena;
        declSc.files = files;
        declSc.fileCount = fileCount;
        declSc.currentFile = f;
        declSc.filename = (*f).filename;

        for (bytes fk = 0u; fk < (*f).fieldCount; fk++) {
            readonly VexField *fld = &(*f).fields[fk];
            u32 fldTarget = (*fld).isFnField ? ANNOT_TARGET_FN_FIELD : ANNOT_TARGET_FIELD;
            VexCheck_validateAnnotList(ov, f, (*fld).annots, (*fld).annotCount,
                                       fldTarget, (*fld).name, 1u, &ok);
            if ((*fld).genericArgCount > 0u) {
                VexCheck_checkGenericBounds(&declSc, (*fld).typeName, (*fld).genericArgs,
                                            (*fld).genericArgCount, (*fld).line, 1u);
            }
        }
        for (bytes mv = 0u; mv < (*f).modVarCount; mv++) {
            readonly VexModuleVar *mvar = &(*f).modVars[mv];
            if ((*mvar).genericArgCount > 0u) {
                VexCheck_checkGenericBounds(&declSc, (*mvar).typeName, (*mvar).genericArgs,
                                            (*mvar).genericArgCount, (*mvar).line, 1u);
            }
        }
        if (declSc.hadError) {
            ok = false;
        }

        for (bytes ii = 0u; ii < (*f).importCount; ii++) {
            readonly VexImport *imp = &(*f).imports[ii];
            if ((*imp).isExtern && !VexCheck_isValidExternTarget((*imp).path)) {
                vex_err_extern_file_unsupported_invalid_extern_target_expected((*f).filename, (u32)((*imp).line), VexStr_fromParts((*imp).path.data, (bytes)((i32) (*imp).path.len)));
                ok = false;
            }
        }

        for (bytes eb = 0u; eb < (*f).externCount; eb++) {
            readonly VexExternBlock *blk = &(*f).externs[eb];
            if (!VexCheck_isValidExternTarget((*blk).header)) {
                vex_err_extern_file_unsupported_invalid_extern_target_expected((*f).filename, (u32)((*blk).line), VexStr_fromParts((*blk).header.data, (bytes)((i32) (*blk).header.len)));
                ok = false;
            }
            for (bytes ef = 0u; ef < (*blk).fnCount; ef++) {
                readonly VexExternFn *efn = &(*blk).fns[ef];
                if (VexCheck_isNonAbiSafeType((*efn).returnType)) {
                    vex_err_extern_abi_non_abi_safe_type_cannot((*f).filename, (u32)((*efn).line), VexStr_fromParts((*efn).returnType.data, (bytes)((i32) (*efn).returnType.len)), (*efn).returnIsSlice ? "[]" : "", VexStr_fromParts((*efn).name.data, (bytes)((i32) (*efn).name.len)));
                    ok = false;
                }
                for (bytes pi = 0u; pi < (*efn).paramCount; pi++) {
                    if (VexCheck_isNonAbiSafeType((*efn).params[pi].typeName)) {
                        vex_err_extern_abi_non_abi_safe_type_cannot((*f).filename, (u32)((*efn).params[pi].line), VexStr_fromParts((*efn).params[pi].typeName.data, (bytes)((i32) (*efn).params[pi].typeName.len)), (*efn).params[pi].isSlice ? "[]" : "", VexStr_fromParts((*efn).name.data, (bytes)((i32) (*efn).name.len)));
                        ok = false;
                    }
                }
            }
        }

        for (bytes m = 0u; m < (*f).methodCount; m++) {
            readonly VexMethod *meth = &(*f).methods[m];
            u32 methTarget = (*meth).isConstruct ? ANNOT_TARGET_CTOR : ANNOT_TARGET_METHOD;
            VexCheck_validateAnnotList(ov, f, (*meth).annots, (*meth).annotCount,
                                       methTarget, (*meth).name, 2u, &ok);
            if ((*meth).isExtern) {
                bool aliasFound = false;
                if ((*meth).externAlias.len > 0u) {
                    for (bytes ii = 0u; ii < (*f).importCount; ii++) {
                        if ((*f).imports[ii].isExtern &&
                            VexStr_equals((*f).imports[ii].externAlias, (*meth).externAlias)) {
                            aliasFound = true;
                            break;
                        }
                    }
                }
                if (!aliasFound) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32)((*meth).line), 1u,
                            "%s:%u:1: error: [EXTERN-ALIAS]: #extern(%.*s) on '%.*s' does not match any #import #extern alias\n",
                            (*f).filename, (u32)((*meth).line),
                            (i32) (*meth).externAlias.len, (*meth).externAlias.data ? (*meth).externAlias.data : "",
                            (i32) (*meth).name.len, (*meth).name.data);
                    ok = false;
                }
                if (VexCheck_isNonAbiSafeType((*meth).returnType)) {
                    vex_err_extern_abi_non_abi_safe_type_cannot((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).returnType.data, (bytes)((i32) (*meth).returnType.len)), (*meth).returnIsSlice ? "[]" : "", VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                    ok = false;
                }
                for (bytes pi = 0u; pi < (*meth).paramCount; pi++) {
                    if (!(*meth).params[pi].isSelf && VexCheck_isNonAbiSafeType((*meth).params[pi].typeName)) {
                        vex_err_extern_abi_non_abi_safe_type_cannot((*f).filename, (u32)((*meth).params[pi].line), VexStr_fromParts((*meth).params[pi].typeName.data, (bytes)((i32) (*meth).params[pi].typeName.len)), (*meth).params[pi].isSlice ? "[]" : "", VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                        ok = false;
                    }
                }
                continue;
            }
            if ((*meth).isExport) {
                if ((*meth).hasSelf) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32)((*meth).line), 1u,
                            "%s:%u:1: error: [EXPORT]: #export function '%.*s' cannot take 'self' (must be a static function)\n",
                            (*f).filename, (u32)((*meth).line),
                            (i32) (*meth).name.len, (*meth).name.data);
                    ok = false;
                }
                VexStr rty = (*meth).returnType;
                if (rty.len > 0u &&
                    !VexStr_equalsC(rty, "fn") &&
                    !VexStr_equalsC(rty, "void") &&
                    !VexStr_equalsC(rty, "any") &&
                    Primitive_find(rty) == nullptr &&
                    !VexCheck_isReservedPrimitive(rty) &&
                    Method_findBuiltinClass(rty) == nullptr) {
                    readonly VexFile *retCls = VexCheck_findClass(files, fileCount, rty);
                    bool isCoreCls = retCls != nullptr &&
                                     (((*retCls).packageName.len >= 5u &&
                                       memcmp((*retCls).packageName.data, "core.", 5u) == 0) ||
                                      VexStr_equalsC((*retCls).packageName, "core") ||
                                      ((*retCls).packageName.len >= 4u &&
                                       memcmp((*retCls).packageName.data, "vex.", 4u) == 0) ||
                                      VexStr_equalsC((*retCls).packageName, "vex"));
                    if (!isCoreCls) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32)((*meth).line), 1u,
                                "%s:%u:1: error: [EXPORT]: #export function '%.*s' cannot return '%.*s' (only primitives, core classes, any, or void are allowed)\n",
                                (*f).filename, (u32)((*meth).line),
                                (i32) (*meth).name.len, (*meth).name.data,
                                (i32) rty.len, rty.data);
                        ok = false;
                    }
                }
            }
            if ((*meth).isGetter && !(*meth).isAbstract && (*meth).hasSelf &&
                (*meth).returnType.len > 0u && !VexStr_equalsC((*meth).returnType, "fn") &&
                VexCheck_stmtsMutatesState(f, (*meth).body, (*meth).bodyCount)) {
                vex_err_getter_getter_must_not_mutate_object((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                ok = false;
            }
            bool isHotMark = (*f).isHotcode || (*meth).isHotcode || (*f).isDiscrete || (*meth).isDiscrete;
            bool isColdMark = (*f).isColdcode || (*meth).isColdcode;
            if (isHotMark && isColdMark) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32)((*meth).line), 1u,
                                  "%s:%u:1: error: [HOT-COLD]: method '%.*s.%.*s' cannot be both #hotcode and #coldcode\n",
                                  (*f).filename, (u32)((*meth).line),
                                  (i32) (*f).className.len, (*f).className.data,
                                  (i32) (*meth).name.len, (*meth).name.data);
                ok = false;
            }
            if ((*meth).returnGenericArgCount > 0u) {
                VexCheck_checkGenericBounds(&declSc, (*meth).returnType, (*meth).returnGenericArgs,
                                            (*meth).returnGenericArgCount, (*meth).line, 1u);
            }
            for (bytes pi = 0u; pi < (*meth).paramCount; pi++) {
                if (!(*meth).params[pi].isSelf && (*meth).params[pi].genericArgCount > 0u) {
                    VexCheck_checkGenericBounds(&declSc, (*meth).params[pi].typeName,
                                                (*meth).params[pi].genericArgs,
                                                (*meth).params[pi].genericArgCount,
                                                (*meth).params[pi].line, 1u);
                }
            }
            if (declSc.hadError) {
                ok = false;
            }
            if ((*meth).isIntrinsic || (*meth).isAbstract) {
                continue;
            }

            VexScope sc;
            memset(&sc, 0, sizeof(VexScope));
            sc.overseer = ov;
            sc.outerScope = nullptr;
            sc.arena = arena;
            sc.files = files;
            sc.fileCount = fileCount;
            sc.currentFile = f;
            sc.currentMethod = meth;
            bool isDisc = (*f).isDiscrete || (*meth).isDiscrete;
            sc.inDiscrete = isDisc;
            sc.inHotcode = isHotMark;
            sc.inCallCallee = false;
            sc.inIndexExpr = false;
            sc.vars = nullptr;
            sc.count = 0u;
            sc.cap = 0u;
            sc.filename = (*f).filename;
            sc.loopDepth = 0u;
            sc.switchDepth = 0u;
            sc.scopeDepth = 0u;
            sc.nextGroupId = 1u;
            sc.deconSelfFields = nullptr;
            sc.deconSelfLines = nullptr;
            sc.deconSelfCount = 0u;
            sc.selfDeconLine = 0u;
            sc.hadError = false;



            for (bytes p = 0u; p < (*meth).paramCount; p++) {
                if ((*meth).params[p].name.len > 0u && VexScope_findInCurrentScope(&sc, (*meth).params[p].name)) {
                    vex_err_scope_duplicate_parameter((*f).filename, (u32)((*meth).params[p].line), VexStr_fromParts((*meth).params[p].name.data, (bytes)((i32) (*meth).params[p].name.len)), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                    ok = false;
                }
                if (!(*meth).params[p].isVariadic) {
                    if (!(*meth).params[p].isSelf && VexCheck_isReservedIdent((*meth).params[p].name)) {
                        vex_err_lex_004_param_shadows_reserved_primitive((*f).filename, (u32)((*meth).params[p].line), VexStr_fromParts((*meth).params[p].name.data, (bytes)((i32) (*meth).params[p].name.len)));
                        ok = false;
                    }
                    if ((*meth).params[p].isHandle && !(*meth).params[p].isSelf) {
                        VexStr hty = (*meth).params[p].typeName;
                        bool hSlice = (*meth).params[p].isSlice;
                        bool allowedDecl = (!hSlice && VexStr_equalsC(hty, "any")) ||
                                           VexCheck_isHandleType(&sc, hty, hSlice);
                        if (!allowedDecl) {
                            vex_err_handle_handle_parameter_cannot_have_non((*f).filename, (u32)((*meth).params[p].line), VexStr_fromParts((*meth).params[p].name.data, (bytes)((i32) (*meth).params[p].name.len)), VexStr_fromParts(hty.data, (bytes)((i32) hty.len)), hSlice ? "[]" : "");
                            ok = false;
                        }
                    }
                    VexStr pTypeName = ((*meth).isInterface && (*meth).params[p].isSelf)
                                           ? VexStr_fromC("any")
                                           : (*meth).params[p].typeName;
                    VexStr pParamVariant;
                    memset(&pParamVariant, 0, sizeof(VexStr));
                    if (!(*meth).params[p].isSelf && !(*meth).params[p].isFnParam && !(*meth).params[p].isSlice) {
                        if ((*meth).params[p].paramVariantName.len > 0u) {
                            readonly VexParamDecl *pd = vex_overseer_find_param_decl(ov, f, pTypeName, nullptr);
                            readonly VexParamVariant *pv = pd ? vex_overseer_find_param_variant(pd, (*meth).params[p].paramVariantName, nullptr) : nullptr;
                            if (!pd && VexStr_equals(pTypeName, (*f).className)) {
                                pv = vex_overseer_find_param_variant_unqualified(ov, f, (*meth).params[p].paramVariantName, &pd, nullptr, nullptr);
                            }
                            if (pd && pv) {
                                pTypeName = (*pd).name;
                                pParamVariant = (*pv).name;
                                if ((*meth).params[p].paramFieldCount > 0u) {
                                    if ((*meth).params[p].paramFieldCount != (*pv).fieldCount) {
                                        vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (*meth).params[p].line, 1u,
                                                          "[PARAM-ARITY]: param '%.*s.%.*s' expects %zu field binding(s), got %zu",
                                                          (i32) (*pd).name.len, (*pd).name.data,
                                                          (i32) (*pv).name.len, (*pv).name.data,
                                                          (size_t) (*pv).fieldCount,
                                                          (size_t) (*meth).params[p].paramFieldCount);
                                        ok = false;
                                    } else {
                                        for (bytes fk = 0u; fk < (*pv).fieldCount; fk++) {
                                            if (!VexStr_equals((*meth).params[p].paramFieldTypes[fk], (*pv).fieldTypes[fk])) {
                                                vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (*meth).params[p].line, 1u,
                                                                  "[PARAM-TYPE]: field %zu of '%.*s.%.*s' expects '%.*s', got '%.*s'",
                                                                  (size_t) (fk + 1u),
                                                                  (i32) (*pd).name.len, (*pd).name.data,
                                                                  (i32) (*pv).name.len, (*pv).name.data,
                                                                  (i32) (*pv).fieldTypes[fk].len, (*pv).fieldTypes[fk].data,
                                                                  (i32) (*meth).params[p].paramFieldTypes[fk].len,
                                                                  (*meth).params[p].paramFieldTypes[fk].data);
                                                ok = false;
                                            }
                                        }
                                    }
                                }
                            } else {
                                vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (*meth).params[p].line, 1u,
                                                  "[PARAM-TAG]: unknown param variant '%.*s.%.*s'",
                                                  (i32) pTypeName.len, pTypeName.data,
                                                  (i32) (*meth).params[p].paramVariantName.len, (*meth).params[p].paramVariantName.data);
                                ok = false;
                            }
                        } else if (pTypeName.len > 0u && !vex_overseer_is_known_type(ov, f, pTypeName)) {
                            readonly VexParamDecl *pd = nullptr;
                            readonly VexParamVariant *pv = vex_overseer_find_param_variant_unqualified(ov, f, pTypeName, &pd, nullptr, nullptr);
                            if (pd && pv) {
                                if (VexStr_equals((*meth).name, pTypeName)) {
                                    vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (*meth).params[p].line, 1u,
                                                      "[PARAM-QUAL]: function '%.*s' collides with param variant '%.*s'; qualify the parameter type as '%.*s.%.*s'",
                                                      (i32) (*meth).name.len, (*meth).name.data,
                                                      (i32) pTypeName.len, pTypeName.data,
                                                      (i32) (*pd).name.len, (*pd).name.data,
                                                      (i32) (*pv).name.len, (*pv).name.data);
                                    ok = false;
                                }
                                pTypeName = (*pd).name;
                                pParamVariant = (*pv).name;
                            }
                        }
                    }
                    VexScope_add(&sc,
                                 (*meth).params[p].name,
                                 pTypeName,
                                 (*meth).params[p].isSlice,
                                 (*meth).params[p].isFinal,
                                 (*meth).params[p].isAtomic,
                                 (*meth).params[p].isNotNull,
                                 false, 0u,
                                 (*meth).params[p].line);
                    sc.vars[sc.count - 1u].isParam = true;
                    sc.vars[sc.count - 1u].isHandle = (*meth).params[p].isHandle;
                    sc.vars[sc.count - 1u].paramVariant = pParamVariant;
                    sc.vars[sc.count - 1u].isAnonParam = (*meth).params[p].isAnonParam;
                    sc.vars[sc.count - 1u].paramFieldTypes = (*meth).params[p].paramFieldTypes;
                    sc.vars[sc.count - 1u].paramFieldNames = (*meth).params[p].paramFieldNames;
                    sc.vars[sc.count - 1u].paramFieldCount = (*meth).params[p].paramFieldCount;
                    sc.vars[sc.count - 1u].genericArgs = (*meth).params[p].genericArgs;
                    sc.vars[sc.count - 1u].genericArgCount = (*meth).params[p].genericArgCount;
                    if ((*meth).params[p].isFnParam) {
                        sc.vars[sc.count - 1u].isFnVar = !(*meth).params[p].isSlice;
                        sc.vars[sc.count - 1u].fnReturnType = (*meth).params[p].fnReturnType;
                        sc.vars[sc.count - 1u].fnParamTypes = (*meth).params[p].fnParamTypes;
                        sc.vars[sc.count - 1u].fnParamCount = (*meth).params[p].fnParamCount;
                    }
                } else if ((*meth).params[p].name.len > 0u) {
                    VexStr vty = (*meth).params[p].isFnParam
                                 ? VexStr_fromC("fn")
                                 : ((*meth).params[p].typeName.len > 0u
                                        ? (*meth).params[p].typeName
                                        : VexStr_fromC("string"));
                    VexScope_add(&sc,
                                 (*meth).params[p].name,
                                 vty, true,
                                 (*meth).params[p].isFinal,
                                 false, false, false, 0u,
                                 (*meth).params[p].line);
                    sc.vars[sc.count - 1u].isParam = true;
                    if ((*meth).params[p].isFnParam) {
                        sc.vars[sc.count - 1u].fnReturnType = (*meth).params[p].fnReturnType;
                        sc.vars[sc.count - 1u].fnParamTypes = (*meth).params[p].fnParamTypes;
                        sc.vars[sc.count - 1u].fnParamCount = (*meth).params[p].fnParamCount;
                    }
                }
            }
            if ((*meth).isConstruct) {
                for (bytes prev = 0u; prev < m; prev++) {
                    readonly VexMethod *other = &(*f).methods[prev];
                    if ((*other).isConstruct &&
                        (*other).paramCount == (*meth).paramCount &&
                        (*other).isVariadic == (*meth).isVariadic) {
                        bool sameCtorSig = true;
                        for (bytes p = 0u; p < (*meth).paramCount; p++) {
                            readonly VexParam *pa = &(*meth).params[p];
                            readonly VexParam *pb = &(*other).params[p];
                            if ((*pa).isFnParam != (*pb).isFnParam) {
                                sameCtorSig = false;
                                break;
                            }
                            if ((*pa).isFnParam) {
                                if (!VexStr_equals((*pa).fnReturnType, (*pb).fnReturnType) ||
                                    (*pa).fnParamCount != (*pb).fnParamCount ||
                                    (*pa).fnParamHasPack != (*pb).fnParamHasPack) {
                                    sameCtorSig = false;
                                    break;
                                }
                                for (bytes fp = 0u; fp < (*pa).fnParamCount; fp++) {
                                    if (!VexStr_equals((*pa).fnParamTypes[fp], (*pb).fnParamTypes[fp])) {
                                        sameCtorSig = false;
                                        break;
                                    }
                                }
                                if (!sameCtorSig) {
                                    break;
                                }
                            } else if (!VexStr_equals((*pa).typeName, (*pb).typeName) ||
                                       (*pa).isSlice != (*pb).isSlice) {
                                sameCtorSig = false;
                                break;
                            }
                        }
                        if (sameCtorSig) {
                            vex_err_ctor_duplicate_constructor_arity_class((*f).filename, (u32)((*meth).line), (bytes)((*meth).paramCount), VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
                            ok = false;
                            break;
                        }
                    }
                }
            }
            if (!(*meth).isIntrinsic && (*meth).bodyCount == 0u &&
                !((*meth).isConstruct && (*meth).isPrivate)) {
                vex_warn_empty_empty_method_body((*f).filename, (u32)((*meth).line));
            }
            VexCheck_stmts(&sc, (*meth).body, (*meth).bodyCount);
            VexCheck_checkUnusedVars(&sc);
            if (!(*meth).isIntrinsic && !(*meth).isConstruct &&
                (*meth).returnType.len > 0u && !VexStr_equalsC((*meth).returnType, "fn") &&
                !VexCheck_stmtsAlwaysExit(&sc, (*meth).body, (*meth).bodyCount, false)) {
                vex_err_return_non_fn_method_must_return((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                ok = false;
            }
            if (!(*meth).isIntrinsic && !(*meth).isConstruct && (*meth).name.len > 0u &&
                VexCheck_hasUnconditionalSelfRec(&sc, (*f).className, meth, (*meth).body, (*meth).bodyCount)) {
                vex_err_recursion_unconditional_self_recursion_without_base((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                ok = false;
            }
            if (sc.hadError) {
                ok = false;
            }
        }
        bytes importOwner = i;
        if ((*f).filename) {
            for (bytes j = 0u; j < i; j++) {
                if (files[j].filename && strcmp(files[j].filename, (*f).filename) == 0) {
                    importOwner = j;
                    break;
                }
            }
        }
        VexCheck_runPlannedChecks(ov, f, &ok, importUsedBits ? &importUsedBits[importOwner * 4u] : nullptr);
    }

    if (importUsedBits) {
        for (bytes i = 0u; i < fileCount; i++) {
            readonly VexFile *f = &files[i];
            if ((*f).isFromVexc) {
                continue;
            }
            bool isNestedCopy = false;
            if ((*f).filename) {
                for (bytes j = 0u; j < i; j++) {
                    if (files[j].filename && strcmp(files[j].filename, (*f).filename) == 0) {
                        isNestedCopy = true;
                        break;
                    }
                }
            }
            if (isNestedCopy) {
                continue;
            }
            for (bytes ii = 0u; ii < (*f).importCount && ii < 256u; ii++) {
                if (((importUsedBits[i * 4u + (ii >> 6u)] >> (ii & 63u)) & 1ULL) == 0ULL) {
                    vex_warn_w_dead_004_unused_import((*f).filename, (u32)((*f).imports[ii].line), 1u);
                }
            }
        }
    }

    if (g_vexCheckStrict && g_vexCheckHadWarning) {
        return false;
    }
    return ok;
}
