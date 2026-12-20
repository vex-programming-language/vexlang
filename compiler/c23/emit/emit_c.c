#include "emit/emit_c.h"
#include <sys/stat.h>

static fn VexEmit_hoistExprLambdas(VexEmitCtx *ctx, readonly VexExpr *e);
static fn VexEmit_hoistStmtLambdas(VexEmitCtx *ctx, VexStmt *readonly *stmts, bytes count);

static fn VexEmit_hoistExprLambdas(VexEmitCtx *ctx, readonly VexExpr *e)
{
    if (!e) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_LAMBDA: {
            VexEmit_hoistStmtLambdas(ctx, (*e).as.lambda.body, (*e).as.lambda.bodyCount);
            FILE *out = (*ctx).out;
            fputs("[[maybe_unused]] static ", out);
            VexEmit_typeSpec(ctx, out, (*e).as.lambda.returnType, (*e).as.lambda.returnIsSlice);
            fprintf(out, " _vex_lambda_%u(", (*e).as.lambda.lambdaId);
            if ((*e).as.lambda.paramCount == 0u) {
                fputs("void", out);
            } else {
                for (bytes p = 0u; p < (*e).as.lambda.paramCount; p++) {
                    if (p > 0u) {
                        fputs(", ", out);
                    }
                    fputs("[[maybe_unused]] ", out);
                    if ((*e).as.lambda.params[p].isFinal) {
                        fputs("const ", out);
                    }
                    VexEmit_typeSpec(ctx, out, (*e).as.lambda.params[p].typeName,
                                     (*e).as.lambda.params[p].isSlice);
                    fprintf(out, " %.*s",
                            (i32) (*e).as.lambda.params[p].name.len,
                            (*e).as.lambda.params[p].name.data);
                }
            }
            fputs(")\n{\n", out);
            bytes saved = (*ctx).localCount;
            VexStr savedRet = (*ctx).activeReturnType;
            bool savedRetSl = (*ctx).activeReturnIsSlice;
            (*ctx).localCount = 0u;
            (*ctx).activeReturnType = (*e).as.lambda.returnType;
            (*ctx).activeReturnIsSlice = (*e).as.lambda.returnIsSlice;
            VexStr empty;
            empty.data = nullptr;
            empty.len = 0u;
            for (bytes p = 0u; p < (*e).as.lambda.paramCount; p++) {
                VexEmit_pushLocal(ctx, (*e).as.lambda.params[p].name,
                                  (*e).as.lambda.params[p].typeName,
                                  (*e).as.lambda.params[p].typeName,
                                  empty, (*e).as.lambda.params[p].isSlice,
                                  (*e).as.lambda.params[p].isAtomic);
            }
            VexEmit_stmts(ctx, (*e).as.lambda.body, (*e).as.lambda.bodyCount, 1);
            (*ctx).localCount = saved;
            (*ctx).activeReturnType = savedRet;
            (*ctx).activeReturnIsSlice = savedRetSl;
            fputs("}\n\n", out);
            break;
        }
        case VEX_EXPR_MEMBER:
            VexEmit_hoistExprLambdas(ctx, (*e).as.member.object);
            break;
        case VEX_EXPR_INDEX:
            VexEmit_hoistExprLambdas(ctx, (*e).as.index.object);
            VexEmit_hoistExprLambdas(ctx, (*e).as.index.index);
            break;
        case VEX_EXPR_SLICE:
            VexEmit_hoistExprLambdas(ctx, (*e).as.slice.object);
            VexEmit_hoistExprLambdas(ctx, (*e).as.slice.start);
            VexEmit_hoistExprLambdas(ctx, (*e).as.slice.end);
            break;
        case VEX_EXPR_CALL:
            VexEmit_hoistExprLambdas(ctx, (*e).as.call.callee);
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                VexEmit_hoistExprLambdas(ctx, (*e).as.call.args[i]);
            }
            break;
        case VEX_EXPR_CAST:
            VexEmit_hoistExprLambdas(ctx, (*e).as.cast.operand);
            break;
        case VEX_EXPR_UNARY:
            VexEmit_hoistExprLambdas(ctx, (*e).as.unary.operand);
            break;
        case VEX_EXPR_POSTFIX:
            VexEmit_hoistExprLambdas(ctx, (*e).as.postfix.operand);
            break;
        case VEX_EXPR_BINARY:
            VexEmit_hoistExprLambdas(ctx, (*e).as.binary.left);
            VexEmit_hoistExprLambdas(ctx, (*e).as.binary.right);
            break;
        case VEX_EXPR_TERNARY:
            VexEmit_hoistExprLambdas(ctx, (*e).as.ternary.cond);
            VexEmit_hoistExprLambdas(ctx, (*e).as.ternary.thenExpr);
            VexEmit_hoistExprLambdas(ctx, (*e).as.ternary.elseExpr);
            break;
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                VexEmit_hoistExprLambdas(ctx, (*e).as.viewLit.items[i]);
            }
            break;
        default:
            break;
    }
}

struct VexEmitIdentRefCtx {
    VexStr ident;
    bool   found;
};

static bool VexEmit_onIdentRefExpr(readonly VexExpr *e, any ud)
{
    struct VexEmitIdentRefCtx *c = (struct VexEmitIdentRefCtx *) ud;
    if ((*e).kind == VEX_EXPR_IDENT && VexStr_equals((*e).as.lit, (*c).ident)) {
        (*c).found = true;
        return false;
    }
    return true;
}

static bool VexEmit_exprRefsIdent(readonly VexExpr *e, VexStr ident)
{
    struct VexEmitIdentRefCtx c = { ident, false };
    vex_ast_walk_expr(e, VexEmit_onIdentRefExpr, nullptr, &c);
    return c.found;
}

static bool VexEmit_isConstUintExpr(readonly VexExpr *e, string litStr)
{
    while (e && (*e).kind == VEX_EXPR_CAST) {
        e = (*e).as.cast.operand;
    }
    return e && (*e).kind == VEX_EXPR_INT && VexStr_equalsC((*e).as.lit, litStr);
}

static bool VexEmit_isStepPlusOne(readonly VexStmt *s, VexStr iv)
{
    if ((*s).as.forC.step) {
        readonly VexExpr *st = (*s).as.forC.step;
        if ((*st).kind == VEX_EXPR_POSTFIX &&
            (*st).as.postfix.op == VEX_TOK_PLUS_PLUS &&
            (*st).as.postfix.operand && (*(*st).as.postfix.operand).kind == VEX_EXPR_IDENT &&
            VexStr_equals((*(*st).as.postfix.operand).as.lit, iv)) {
            return true;
        }
        if ((*st).kind == VEX_EXPR_UNARY &&
            (*st).as.unary.op == VEX_TOK_PLUS_PLUS &&
            (*st).as.unary.operand && (*(*st).as.unary.operand).kind == VEX_EXPR_IDENT &&
            VexStr_equals((*(*st).as.unary.operand).as.lit, iv)) {
            return true;
        }
    }
    if ((*s).as.forC.stepStmt && (*(*s).as.forC.stepStmt).kind == VEX_STMT_ASSIGN) {
        readonly VexStmt *as = (*s).as.forC.stepStmt;
        readonly VexExpr *tgt = (*as).as.assign.target;
        if (!tgt || (*tgt).kind != VEX_EXPR_IDENT || !VexStr_equals((*tgt).as.lit, iv)) {
            return false;
        }
        if ((*as).as.assign.op == VEX_TOK_PLUS_ASSIGN) {
            return VexEmit_isConstUintExpr((*as).as.assign.value, "1");
        }
        if ((*as).as.assign.op == VEX_TOK_ASSIGN && (*as).as.assign.value &&
            (*(*as).as.assign.value).kind == VEX_EXPR_BINARY &&
            (*(*as).as.assign.value).as.binary.op == VEX_TOK_PLUS) {
            readonly VexExpr *l = (*(*as).as.assign.value).as.binary.left;
            readonly VexExpr *r = (*(*as).as.assign.value).as.binary.right;
            if (l && (*l).kind == VEX_EXPR_IDENT && VexStr_equals((*l).as.lit, iv) &&
                VexEmit_isConstUintExpr(r, "1")) {
                return true;
            }
            if (r && (*r).kind == VEX_EXPR_IDENT && VexStr_equals((*r).as.lit, iv) &&
                VexEmit_isConstUintExpr(l, "1")) {
                return true;
            }
        }
    }
    return false;
}

static fn VexEmit_tryHoistDiscreteFor(VexEmitCtx *ctx, readonly VexStmt *s)
{
    if (!ctx || !s || (*s).kind != VEX_STMT_FOR_C) {
        return;
    }
    if ((*s).as.forC.initCount != 1u || (*s).as.forC.bodyCount != 1u) {
        return;
    }
    readonly VexForInitVar *ivVar = &(*s).as.forC.inits[0];
    if ((*ivVar).isSlice || !VexStr_equalsC((*ivVar).typeName, "u32") ||
        !VexEmit_isConstUintExpr((*ivVar).init, "0")) {
        return;
    }
    VexStr iv = (*ivVar).varName;
    readonly VexExpr *cond = (*s).as.forC.cond;
    if (!cond || (*cond).kind != VEX_EXPR_BINARY || (*cond).as.binary.op != VEX_TOK_LT) {
        return;
    }
    readonly VexExpr *cl = (*cond).as.binary.left;
    readonly VexExpr *cr = (*cond).as.binary.right;
    if (!cl || (*cl).kind != VEX_EXPR_IDENT || !VexStr_equals((*cl).as.lit, iv) ||
        !cr || VexEmit_exprRefsIdent(cr, iv)) {
        return;
    }
    if (!VexEmit_isStepPlusOne(s, iv)) {
        return;
    }
    readonly VexStmt *body0 = (*s).as.forC.body[0];
    if (!body0 || (*body0).kind != VEX_STMT_EXPR || !(*body0).as.exprStmt.expr ||
        (*(*body0).as.exprStmt.expr).kind != VEX_EXPR_CALL) {
        return;
    }
    readonly VexExpr *callE = (*body0).as.exprStmt.expr;
    if ((*callE).as.call.genericArgCount > 0u || (*callE).as.call.argCount == 0u ||
        (*callE).as.call.argCount > 16u || !(*callE).as.call.callee) {
        return;
    }
    readonly VexExpr *cal = (*callE).as.call.callee;
    readonly VexFile *targetCls = nullptr;
    VexStr mname;
    memset(&mname, 0, sizeof(VexStr));
    if ((*cal).kind == VEX_EXPR_IDENT) {
        targetCls = (*ctx).cur;
        mname = (*cal).as.lit;
    } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
               (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
        targetCls = VexEmit_findClass(ctx, (*(*cal).as.member.object).as.lit);
        mname = (*cal).as.member.field;
    }
    if (!targetCls || mname.len == 0u) {
        return;
    }
    readonly VexMethod *tm = VexEmit_findMethod(targetCls, mname);
    if (!tm || (!(*targetCls).isDiscrete && !(*tm).isDiscrete) ||
        (*tm).hasSelf || (*tm).isVariadic || (*tm).paramCount != (*callE).as.call.argCount) {
        return;
    }
    if ((*tm).returnType.len > 0u && !VexStr_equalsC((*tm).returnType, "fn") &&
        !VexStr_equalsC((*tm).returnType, "void")) {
        return;
    }
    bytes gidIdx = SIZE_MAX;
    for (bytes i = 0u; i < (*callE).as.call.argCount; i++) {
        if ((*tm).params[i].isFnParam || (*tm).params[i].genericArgCount > 0u) {
            return;
        }
        readonly VexExpr *a = (*callE).as.call.args[i];
        if (!a) {
            return;
        }
        if ((*a).kind == VEX_EXPR_IDENT && VexStr_equals((*a).as.lit, iv)) {
            if (gidIdx != SIZE_MAX || (*tm).params[i].isSlice ||
                !VexStr_equalsC((*tm).params[i].typeName, "u32")) {
                return;
            }
            gidIdx = i;
        } else if (VexEmit_exprRefsIdent(a, iv)) {
            return;
        }
    }
    if (gidIdx == SIZE_MAX) {
        return;
    }

    (*ctx).nextParThunkId = (*ctx).nextParThunkId + 1u;
    u32 id = (*ctx).nextParThunkId;
    FILE *out = (*ctx).out;

    fprintf(out, "struct _vex_par_ctx_%u {\n", id);
    bool hasField = false;
    for (bytes i = 0u; i < (*tm).paramCount; i++) {
        if (i == gidIdx) {
            continue;
        }
        fputs("    ", out);
        VexEmit_typeSpec(ctx, out, (*tm).params[i].typeName, (*tm).params[i].isSlice);
        fprintf(out, " a%zu;\n", i);
        hasField = true;
    }
    if (!hasField) {
        fputs("    u8 _pad;\n", out);
    }
    fprintf(out, "};\n\n");

    fprintf(out, "static void _vex_par_thunk_%u(u32 _vex_s, u32 _vex_e, void *_vex_ud)\n{\n", id);
    fprintf(out, "    struct _vex_par_ctx_%u *_vex_c = (struct _vex_par_ctx_%u *) _vex_ud;\n", id, id);
    if (!hasField) {
        fputs("    (void) _vex_c;\n", out);
    } else {
        for (bytes i = 0u; i < (*tm).paramCount; i++) {
            if (i == gidIdx) {
                continue;
            }
            fputs("    const ", out);
            VexEmit_typeSpec(ctx, out, (*tm).params[i].typeName, (*tm).params[i].isSlice);
            fprintf(out, " _vex_a%zu = (*_vex_c).a%zu;\n", i, i);
        }
    }
    fputs("    for (u32 _vex_gid = _vex_s; _vex_gid < _vex_e; _vex_gid = _vex_gid + 1u) {\n", out);
    fprintf(out, "        %.*s_%.*s(",
            (i32) (*targetCls).className.len, (*targetCls).className.data,
            (i32) (*tm).name.len, (*tm).name.data);
    for (bytes i = 0u; i < (*tm).paramCount; i++) {
        if (i > 0u) {
            fputs(", ", out);
        }
        if (i == gidIdx) {
            fputs("_vex_gid", out);
        } else {
            fprintf(out, "_vex_a%zu", i);
        }
    }
    fputs(");\n    }\n}\n\n", out);

    if ((*ctx).parThunkCount == (*ctx).parThunkCap) {
        bytes next = (*ctx).parThunkCap > 0u ? (*ctx).parThunkCap * 2u : 8u;
        (*ctx).parThunks = (VexParLoopThunk *) VexCompilerArena_grow(
            (*ctx).arena, (*ctx).parThunks,
            (*ctx).parThunkCap * sizeof(VexParLoopThunk),
            next * sizeof(VexParLoopThunk));
        (*ctx).parThunkCap = next;
    }
    VexParLoopThunk *slot = &(*ctx).parThunks[(*ctx).parThunkCount];
    (*slot).stmt = s;
    (*slot).thunkId = id;
    (*slot).targetCls = targetCls;
    (*slot).targetMeth = tm;
    (*slot).callExpr = callE;
    (*slot).limitExpr = cr;
    (*slot).gidArgIdx = gidIdx;
    (*ctx).parThunkCount = (*ctx).parThunkCount + 1u;
}

static fn VexEmit_hoistStmtLambdas(VexEmitCtx *ctx, VexStmt *readonly *stmts, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL:
                if ((*s).as.varDecl.isFnVar && (*s).as.varDecl.init &&
                    (*(*s).as.varDecl.init).kind == VEX_EXPR_EMPTY_BLOCK) {
                    FILE *out = (*ctx).out;
                    fputs("static ", out);
                    VexEmit_typeCtx(ctx, out, (*s).as.varDecl.fnReturnType);
                    fprintf(out, " _vex_noop_%u_%u(", (*s).line, (*s).col);
                    if ((*s).as.varDecl.fnParamCount == 0u) {
                        fputs("void", out);
                    } else {
                        for (bytes pi = 0u; pi < (*s).as.varDecl.fnParamCount; pi++) {
                            if (pi > 0u) {
                                fputs(", ", out);
                            }
                            fputs("[[maybe_unused]] ", out);
                            VexEmit_typeSpec(ctx, out, (*s).as.varDecl.fnParamTypes[pi],
                                             (*s).as.varDecl.fnParamSlices[pi]);
                            fprintf(out, " _vex_p%zu", pi);
                        }
                    }
                    fputs(")\n{\n", out);
                    if ((*s).as.varDecl.fnReturnType.len > 0u &&
                        !VexStr_equalsC((*s).as.varDecl.fnReturnType, "fn")) {
                        fputs("    return (", out);
                        VexEmit_typeCtx(ctx, out, (*s).as.varDecl.fnReturnType);
                        fputs("){0};\n", out);
                    }
                    fputs("}\n\n", out);
                }
                VexEmit_hoistExprLambdas(ctx, (*s).as.varDecl.init);
                break;
            case VEX_STMT_ASSIGN:
                VexEmit_hoistExprLambdas(ctx, (*s).as.assign.target);
                VexEmit_hoistExprLambdas(ctx, (*s).as.assign.value);
                break;
            case VEX_STMT_RETURN:
                VexEmit_hoistExprLambdas(ctx, (*s).as.ret.value);
                break;
            case VEX_STMT_IF:
                VexEmit_hoistExprLambdas(ctx, (*s).as.ifStmt.cond);
                VexEmit_hoistStmtLambdas(ctx, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount);
                VexEmit_hoistStmtLambdas(ctx, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount);
                break;
            case VEX_STMT_WHILE:
                VexEmit_hoistExprLambdas(ctx, (*s).as.whileStmt.cond);
                VexEmit_hoistStmtLambdas(ctx, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount);
                break;
            case VEX_STMT_FOR_C:
                VexEmit_tryHoistDiscreteFor(ctx, s);
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    VexEmit_hoistExprLambdas(ctx, (*s).as.forC.inits[k].init);
                }
                VexEmit_hoistExprLambdas(ctx, (*s).as.forC.cond);
                VexEmit_hoistExprLambdas(ctx, (*s).as.forC.step);
                VexEmit_hoistStmtLambdas(ctx, (*s).as.forC.body, (*s).as.forC.bodyCount);
                break;
            case VEX_STMT_FOR_IN:
                VexEmit_hoistExprLambdas(ctx, (*s).as.forIn.iterable);
                VexEmit_hoistStmtLambdas(ctx, (*s).as.forIn.body, (*s).as.forIn.bodyCount);
                break;
            case VEX_STMT_SWITCH:
                VexEmit_hoistExprLambdas(ctx, (*s).as.switchStmt.expr);
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    VexEmit_hoistStmtLambdas(ctx, (*s).as.switchStmt.cases[c].body,
                                             (*s).as.switchStmt.cases[c].bodyCount);
                }
                break;
            case VEX_STMT_EXPR:
                VexEmit_hoistExprLambdas(ctx, (*s).as.exprStmt.expr);
                break;
            case VEX_STMT_BLOCK:
                VexEmit_hoistStmtLambdas(ctx, (*s).as.block.stmts, (*s).as.block.count);
                break;
            default:
                break;
        }
    }
}

static fn VexEmit_methodSigCtx(readonly VexEmitCtx *ctx, FILE *out, VexStr clsName, readonly VexMethod *m)
{
    if ((*m).isPrivate) {
        fputs("static ", out);
    }

    if ((*m).isConstruct) {
        bool isPrimCtor = VexEmit_isValueClass((*ctx).cur);
        if (isPrimCtor) {
            fprintf(out, "%.*s %.*s_%zu(",
                    (i32) clsName.len, clsName.data,
                    (i32) clsName.len, clsName.data,
                    (*m).paramCount);
            if ((*m).paramCount == 0u) {
                fputs("void", out);
            }
        } else {
            fprintf(out, "%.*s %.*s_%zu(VexArena *vex_arena",
                    (i32) clsName.len, clsName.data,
                    (i32) clsName.len, clsName.data,
                    (*m).paramCount);
        }
        for (bytes i = 0u; i < (*m).paramCount; i++) {
            if (!isPrimCtor || i > 0u) {
                fputs(", ", out);
            }
            fputs("[[maybe_unused]] ", out);
            if ((*m).params[i].isFnParam) {
                VexEmit_fnParamDecl(ctx, out, &(*m).params[i]);
            } else {
                if ((*m).params[i].isFinal) {
                    fputs("const ", out);
                }
                if ((*m).params[i].genericArgCount > 0u) {
                    VexStr pBase = (*m).params[i].typeName;
                    readonly VexFile *pCls = VexEmit_findClass(ctx, pBase);
                    if (pCls) {
                        pBase = (*pCls).className;
                    }
                    VexStr mang = VexEmit_mangleGeneric((*ctx).arena, pBase,
                                                        (*m).params[i].genericArgs,
                                                        (*m).params[i].genericArgCount);
                    VexEmit_typeSpec(ctx, out, mang, (*m).params[i].isSlice);
                } else {
                    VexEmit_typeSpec(ctx, out, (*m).params[i].typeName, (*m).params[i].isSlice);
                }
                fprintf(out, " %.*s", (i32) (*m).params[i].name.len, (*m).params[i].name.data);
            }
        }
        fputc(')', out);
        return;
    }

    if ((*m).returnGenericArgCount > 0u) {
        VexStr rBase = VexEmit_substType(ctx, (*m).returnType);
        readonly VexFile *rCls = VexEmit_findClass(ctx, rBase);
        if (rCls) {
            rBase = (*rCls).className;
        }
        VexStr rSub[16];
        bytes rn = (*m).returnGenericArgCount < 16u ? (*m).returnGenericArgCount : 16u;
        for (bytes g = 0u; g < rn; g++) {
            rSub[g] = VexEmit_substType(ctx, (*m).returnGenericArgs[g]);
        }
        VexStr rmang = VexEmit_mangleGeneric((*ctx).arena, rBase, rSub, rn);
        VexEmit_typeSpec(ctx, out, rmang, (*m).returnIsSlice);
    } else {
        VexEmit_typeSpec(ctx, out, (*m).returnType, (*m).returnIsSlice);
    }
    fputc(' ', out);
    VexEmit_emitMethodCName(ctx, out, clsName, (*ctx).cur, m);
    fputc('(', out);
    if ((*m).paramCount == 0u) {
        fputs("void", out);
    } else {
        for (bytes i = 0u; i < (*m).paramCount; i++) {
            if (i > 0u) {
                fputs(", ", out);
            }
            fputs("[[maybe_unused]] ", out);
            if ((*m).params[i].isSelf) {
                if ((*m).isInterface) {
                    fputs("VexAny self", out);
                } else if (VexEmit_isValueClass((*ctx).cur)) {
                    fprintf(out, "%.*s *self", (i32) clsName.len, clsName.data);
                } else {
                    fprintf(out, "%.*s self", (i32) clsName.len, clsName.data);
                }
            } else if ((*m).params[i].isFnParam) {
                VexEmit_fnParamDecl(ctx, out, &(*m).params[i]);
            } else if ((*m).params[i].isVariadic) {
                bytes packIdx = 0u;
                if (VexEmit_isVariadicPackType(ctx, (*m).params[i].typeName, &packIdx)) {
                    for (bytes k = packIdx; k < (*ctx).substArgCount; k++) {
                        if (k > packIdx) {
                            fputs(", [[maybe_unused]] ", out);
                        }
                        VexEmit_typeSpec(ctx, out, (*ctx).substArgs[k], false);
                        fprintf(out, " _vex_pack_%zu", k - packIdx);
                    }
                } else {
                    VexStr vty = (*m).params[i].typeName.len > 0u
                                 ? (*m).params[i].typeName
                                 : VexStr_fromC("string");
                    VexEmit_typeSpec(ctx, out, vty, true);
                    if ((*m).params[i].name.len > 0u) {
                        fprintf(out, " %.*s", (i32) (*m).params[i].name.len, (*m).params[i].name.data);
                    } else {
                        fputs(" args", out);
                    }
                }
            } else {
                if ((*m).params[i].isFinal) {
                    fputs("const ", out);
                }
                if ((*m).params[i].genericArgCount > 0u) {
                    VexStr pBase = VexEmit_substType(ctx, (*m).params[i].typeName);
                    readonly VexFile *pCls = VexEmit_findClass(ctx, pBase);
                    if (pCls) {
                        pBase = (*pCls).className;
                    }
                    VexStr pSub[16];
                    bytes pn = (*m).params[i].genericArgCount < 16u ? (*m).params[i].genericArgCount : 16u;
                    for (bytes g = 0u; g < pn; g++) {
                        pSub[g] = VexEmit_substType(ctx, (*m).params[i].genericArgs[g]);
                    }
                    VexStr mang = VexEmit_mangleGeneric((*ctx).arena, pBase, pSub, pn);
                    VexEmit_typeSpec(ctx, out, mang, (*m).params[i].isSlice);
                } else {
                    VexStr pt = (*m).params[i].typeName;
                    if (!(*m).params[i].isSlice && (*m).params[i].paramVariantName.len > 0u && (*ctx).overseer) {
                        readonly VexParamDecl *pd = vex_overseer_find_param_decl((*ctx).overseer, (*ctx).cur, pt, nullptr);
                        if (!pd && (*ctx).cur && VexStr_equals(pt, (*(*ctx).cur).className)) {
                            (discard) vex_overseer_find_param_variant_unqualified((*ctx).overseer, (*ctx).cur, (*m).params[i].paramVariantName, &pd, nullptr, nullptr);
                        }
                        if (pd) {
                            pt = (*pd).name;
                        }
                    }
                    VexEmit_typeSpec(ctx, out, pt, (*m).params[i].isSlice);
                }
                fprintf(out, " %.*s", (i32) (*m).params[i].name.len, (*m).params[i].name.data);
            }
        }
    }
    fputc(')', out);
}

static bool VexEmit_collectInst(VexCompilerArena *arena, VexGenericInst **insts,
                                bytes *instCount, VexStr clsName,
                                const VexStr *args, bytes argCount)
{
    if (argCount == 0u) {
        return false;
    }
    VexStr mangled = VexEmit_mangleGeneric(arena, clsName, args, argCount);
    for (bytes i = 0u; i < *instCount; i++) {
        if (VexStr_equals((*insts)[i].mangledName, mangled)) {
            return false;
        }
    }
    VexGenericInst entry;
    entry.className = clsName;
    entry.typeArgs = (VexStr*) args;
    entry.typeArgCount = argCount;
    entry.mangledName = mangled;
    *insts = (VexGenericInst*) VexCompilerArena_grow(
        arena, *insts,
        (*instCount) * sizeof(VexGenericInst),
        ((*instCount) + 1u) * sizeof(VexGenericInst));
    (*insts)[*instCount] = entry;
    *instCount = (*instCount) + 1u;
    return true;
}

struct VexEmitGenericScanCtx {
    VexCompilerArena     *arena;
    readonly VexEmitCtx  *subCtx;
    VexGenericInst      **insts;
    bytes                *instCount;
    bool                  added;
};

static bool VexEmit_onGenericExpr(readonly VexExpr *e, any ud)
{
    struct VexEmitGenericScanCtx *ctx = (struct VexEmitGenericScanCtx *) ud;
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.genericArgCount > 0u && (*e).as.call.callee) {
        VexStr clsName;
        clsName.data = nullptr;
        clsName.len = 0u;
        if ((*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
            clsName = (*(*e).as.call.callee).as.lit;
        } else if ((*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                   (*(*e).as.call.callee).as.member.object &&
                   (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT) {
            clsName = (*(*(*e).as.call.callee).as.member.object).as.lit;
            if (VexStr_equalsC(clsName, "Field") &&
                VexStr_equalsC((*(*e).as.call.callee).as.member.field, "get")) {
                clsName = VexStr_fromC("Maybe");
            }
        }
        if (clsName.len > 0u) {
            readonly VexFile *cCls = VexEmit_findClass((*ctx).subCtx, clsName);
            if (cCls) {
                clsName = (*cCls).className;
            }
            VexStr *subArgs = (VexStr *) VexCompilerArena_alloc(
                (*ctx).arena, (*e).as.call.genericArgCount * sizeof(VexStr));
            for (bytes g = 0u; g < (*e).as.call.genericArgCount; g++) {
                subArgs[g] = VexEmit_substType((*ctx).subCtx, (*e).as.call.genericArgs[g]);
            }
            if (VexEmit_collectInst((*ctx).arena, (*ctx).insts, (*ctx).instCount, clsName,
                                    subArgs, (*e).as.call.genericArgCount)) {
                (*ctx).added = true;
            }
        }
    } else if ((*e).kind == VEX_EXPR_INDEX && (*e).as.index.genericArgCount > 0u &&
               (*e).as.index.object && (*(*e).as.index.object).kind == VEX_EXPR_IDENT) {
        VexStr clsName = (*(*e).as.index.object).as.lit;
        readonly VexFile *cCls = VexEmit_findClass((*ctx).subCtx, clsName);
        if (cCls) {
            clsName = (*cCls).className;
        }
        VexStr *subArgs = (VexStr *) VexCompilerArena_alloc(
            (*ctx).arena, (*e).as.index.genericArgCount * sizeof(VexStr));
        for (bytes g = 0u; g < (*e).as.index.genericArgCount; g++) {
            subArgs[g] = VexEmit_substType((*ctx).subCtx, (*e).as.index.genericArgs[g]);
        }
        if (VexEmit_collectInst((*ctx).arena, (*ctx).insts, (*ctx).instCount, clsName,
                                subArgs, (*e).as.index.genericArgCount)) {
            (*ctx).added = true;
        }
    }
    return true;
}

static bool VexEmit_onGenericStmt(readonly VexStmt *s, any ud)
{
    struct VexEmitGenericScanCtx *ctx = (struct VexEmitGenericScanCtx *) ud;
    if ((*s).kind == VEX_STMT_VAR_DECL && (*s).as.varDecl.genericArgCount > 0u) {
        VexStr vClsName = (*s).as.varDecl.typeName;
        readonly VexFile *vCls = VexEmit_findClass((*ctx).subCtx, vClsName);
        if (vCls) {
            vClsName = (*vCls).className;
        }
        VexStr *subArgs = (VexStr *) VexCompilerArena_alloc(
            (*ctx).arena, (*s).as.varDecl.genericArgCount * sizeof(VexStr));
        for (bytes g = 0u; g < (*s).as.varDecl.genericArgCount; g++) {
            subArgs[g] = VexEmit_substType((*ctx).subCtx, (*s).as.varDecl.genericArgs[g]);
        }
        if (VexEmit_collectInst((*ctx).arena, (*ctx).insts, (*ctx).instCount,
                                vClsName, subArgs, (*s).as.varDecl.genericArgCount)) {
            (*ctx).added = true;
        }
        readonly VexExpr *initE = (*s).as.varDecl.init;
        if (initE && (*initE).kind == VEX_EXPR_CALL &&
            (*initE).as.call.genericArgCount == 0u &&
            (*initE).as.call.callee &&
            (*(*initE).as.call.callee).kind == VEX_EXPR_IDENT) {
            VexStr subName = (*(*initE).as.call.callee).as.lit;
            readonly VexFile *subCls = VexEmit_findClass((*ctx).subCtx, subName);
            if (subCls && (*subCls).genericParamCount > 0u &&
                VexEmit_isSubclassOf((*ctx).subCtx, subName, (*s).as.varDecl.typeName)) {
                if (VexEmit_collectInst((*ctx).arena, (*ctx).insts, (*ctx).instCount,
                                        subName, subArgs, (*s).as.varDecl.genericArgCount)) {
                    (*ctx).added = true;
                }
            }
        }
    }
    return true;
}

static bool VexEmit_scanStmtsForGenerics(VexCompilerArena *arena, readonly VexEmitCtx *subCtx,
                                         VexStmt *readonly *stmts, bytes count,
                                         VexGenericInst **insts, bytes *instCount)
{
    struct VexEmitGenericScanCtx ctx = { arena, subCtx, insts, instCount, false };
    vex_ast_walk_stmts(stmts, count, VexEmit_onGenericExpr, VexEmit_onGenericStmt, &ctx);
    return ctx.added;
}

static bool VexEmit_isReflectableFieldType(readonly VexEmitCtx *ctx, readonly VexFile *ownerFile, VexStr rawTy)
{
    VexStr ty = VexEmit_substType(ctx, rawTy);
    if (ty.len == 0u) {
        return false;
    }
    if (VexStr_equalsC(ty, "i8") || VexStr_equalsC(ty, "i16") || VexStr_equalsC(ty, "i32") ||
        VexStr_equalsC(ty, "i64") || VexStr_equalsC(ty, "i128") ||
        VexStr_equalsC(ty, "u8") || VexStr_equalsC(ty, "u16") || VexStr_equalsC(ty, "u32") ||
        VexStr_equalsC(ty, "u64") || VexStr_equalsC(ty, "u128") ||
        VexStr_equalsC(ty, "bytes") || VexStr_equalsC(ty, "f16") || VexStr_equalsC(ty, "b16") ||
        VexStr_equalsC(ty, "f32") || VexStr_equalsC(ty, "f64") || VexStr_equalsC(ty, "bool") ||
        VexStr_equalsC(ty, "utf8") || VexStr_equalsC(ty, "string") || VexStr_equalsC(ty, "any") ||
        VexStr_equalsC(ty, "rgba8") || VexStr_equalsC(ty, "color") ||
        VexStr_equalsC(ty, "bit1") || VexStr_equalsC(ty, "bit2") || VexStr_equalsC(ty, "bit4") ||
        VexStr_equalsC(ty, "fix64") || VexStr_equalsC(ty, "fix128") ||
        VexStr_equalsC(ty, "bit8") || VexStr_equalsC(ty, "bit16") ||
        VexStr_equalsC(ty, "bit32") || VexStr_equalsC(ty, "bit64") ||
        VexStr_equalsC(ty, "Class") || VexStr_equalsC(ty, "Type") ||
        VexStr_equalsC(ty, "Field") || VexStr_equalsC(ty, "Range")) {
        return true;
    }
    readonly VexFile *fcls = VexEmit_findClass(ctx, ty);
    if (fcls && fcls != ownerFile && (*fcls).genericParamCount == 0u &&
        ((*fcls).hasStruct || (*fcls).isAbstract)) {
        return true;
    }
    return false;
}

static fn VexEmit_emitClassReflectionMeta(readonly VexEmitCtx *ctx, FILE *hf,
                                          readonly VexFile *f, VexStr clsName,
                                          VexStr sizeTypeExpr, bool includeFields,
                                          bool isValueStruct)
{
    bytes fieldCount = 0u;
    if (includeFields) {
        readonly VexFile *chain[32];
        bytes chainLen = 0u;
        readonly VexFile *cur = f;
        while (cur && chainLen < 32u) {
            chain[chainLen] = cur;
            chainLen = chainLen + 1u;
            if (isValueStruct || !(*cur).inheritsStruct || (*cur).parentName.len == 0u) {
                break;
            }
            cur = VexEmit_findClass(ctx, (*cur).parentName);
        }
        for (bytes ci = chainLen; ci > 0u; ci--) {
            readonly VexFile *owner = chain[ci - 1u];
            for (bytes fi = 0u; fi < (*owner).fieldCount; fi++) {
                readonly VexField *fld = &(*owner).fields[fi];
                if ((*fld).isPrivate || (*fld).isFnField || (*fld).isSlice ||
                    (*fld).arrayLen.len > 0u || (*fld).genericArgCount > 0u || (*fld).isAtomic) {
                    continue;
                }
                if (!VexEmit_isReflectableFieldType(ctx, f, (*fld).typeName)) {
                    continue;
                }
                VexStr fty = VexEmit_substType(ctx, (*fld).typeName);
                fprintf(hf, "[[maybe_unused]] static const VexField %.*s_FIELD_%zu = { VEX_STR_INIT(\"%.*s\"), ",
                        (i32) clsName.len, clsName.data, fieldCount,
                        (i32) (*fld).name.len, (*fld).name.data);
                VexEmit_emitTypeDescriptorRef(ctx, hf, fty);
                if (isValueStruct) {
                    fprintf(hf, ", offsetof(%.*s, %.*s), %s };\n",
                            (i32) clsName.len, clsName.data,
                            (i32) (*fld).name.len, (*fld).name.data,
                            (*fld).isFinal ? "true" : "false");
                } else {
                    VexStr ownerStruct = (owner == f) ? clsName : (*owner).className;
                    fprintf(hf, ", offsetof(%.*sData, %.*s), %s };\n",
                            (i32) ownerStruct.len, ownerStruct.data,
                            (i32) (*fld).name.len, (*fld).name.data,
                            (*fld).isFinal ? "true" : "false");
                }
                fieldCount = fieldCount + 1u;
            }
        }
        if (fieldCount > 0u) {
            fprintf(hf, "[[maybe_unused]] static const VexField *const %.*s_FIELDS[] = { ",
                    (i32) clsName.len, clsName.data);
            for (bytes k = 0u; k < fieldCount; k++) {
                if (k > 0u) {
                    fputs(", ", hf);
                }
                fprintf(hf, "&%.*s_FIELD_%zu", (i32) clsName.len, clsName.data, k);
            }
            fputs(" };\n", hf);
        }
    }

    bytes fnCount = 0u;
    for (bytes mi = 0u; mi < (*f).methodCount; mi++) {
        readonly VexMethod *m = &(*f).methods[mi];
        if ((*m).isPrivate || (*m).isConstruct || (*m).isDeconstruct || (*m).isInterface) {
            continue;
        }
        fnCount = fnCount + 1u;
    }
    if (fnCount > 0u) {
        fprintf(hf, "[[maybe_unused]] static const string %.*s_FUNCTIONS[] = { ",
                (i32) clsName.len, clsName.data);
        bytes emitted = 0u;
        for (bytes mi = 0u; mi < (*f).methodCount; mi++) {
            readonly VexMethod *m = &(*f).methods[mi];
            if ((*m).isPrivate || (*m).isConstruct || (*m).isDeconstruct || (*m).isInterface) {
                continue;
            }
            if (emitted > 0u) {
                fputs(", ", hf);
            }
            fprintf(hf, "VEX_STR_INIT(\"%.*s\")", (i32) (*m).name.len, (*m).name.data);
            emitted = emitted + 1u;
        }
        fputs(" };\n", hf);
    }

    VexStr seenIfaces[64];
    VexStr seenOwners[64];
    bytes ifaceCount = 0u;
    readonly VexFile *icur = f;
    for (bytes depth = 0u; icur && depth < 32u; depth++) {
        for (bytes ii = 0u; ii < (*icur).implEntryCount; ii++) {
            VexStr mname = (*icur).implEntries[ii].methodName;
            bool dup = false;
            for (bytes s = 0u; s < ifaceCount; s++) {
                if (VexStr_equals(seenIfaces[s], mname)) {
                    dup = true;
                    break;
                }
            }
            if (!dup && ifaceCount < 64u) {
                seenOwners[ifaceCount] = (*icur).implEntries[ii].ownerClass;
                seenIfaces[ifaceCount] = mname;
                ifaceCount = ifaceCount + 1u;
            }
        }
        if ((*icur).parentName.len == 0u) {
            break;
        }
        icur = VexEmit_findClass(ctx, (*icur).parentName);
    }
    if (ifaceCount > 0u) {
        fprintf(hf, "[[maybe_unused]] static const string %.*s_INTERFACES[] = { ",
                (i32) clsName.len, clsName.data);
        for (bytes s = 0u; s < ifaceCount; s++) {
            if (s > 0u) {
                fputs(", ", hf);
            }
            fprintf(hf, "VEX_STR_INIT(\"%.*s::%.*s\")",
                    (i32) seenOwners[s].len, seenOwners[s].data,
                    (i32) seenIfaces[s].len, seenIfaces[s].data);
        }
        fputs(" };\n", hf);
    }

    fprintf(hf, "[[maybe_unused]] static const VexClass %.*s_CLASS = { VEX_STR_INIT(\"%.*s\"), sizeof(%.*s), ",
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data,
            (i32) sizeTypeExpr.len, sizeTypeExpr.data);
    if (fieldCount > 0u) {
        fprintf(hf, "%.*s_FIELDS, %zuu, ", (i32) clsName.len, clsName.data, fieldCount);
    } else {
        fputs("nullptr, 0u, ", hf);
    }
    if (fnCount > 0u) {
        fprintf(hf, "%.*s_FUNCTIONS, %zuu, ", (i32) clsName.len, clsName.data, fnCount);
    } else {
        fputs("nullptr, 0u, ", hf);
    }
    if (ifaceCount > 0u) {
        fprintf(hf, "%.*s_INTERFACES, %zuu };\n", (i32) clsName.len, clsName.data, ifaceCount);
    } else {
        fputs("nullptr, 0u };\n", hf);
    }
}

static fn VexEmit_emitStructAndAccessors(readonly VexEmitCtx *ctx, FILE *hf,
                                         readonly VexFile *f, VexStr clsName)
{
    if (VexStr_equalsC((*f).className, "Coexist") && (*ctx).substArgCount > 0u) {
        fprintf(hf, "typedef struct %.*s {\n    u8 tag;\n    union {\n",
                (i32) clsName.len, clsName.data);
        for (bytes a = 0u; a < (*ctx).substArgCount; a++) {
            VexStr arm = (*ctx).substArgs[a];
            bool armSlice = arm.len >= 2u && arm.data[arm.len - 2u] == '[' && arm.data[arm.len - 1u] == ']';
            VexStr armBase = arm;
            if (armSlice) {
                armBase.len = armBase.len - 2u;
            }
            fputs("        ", hf);
            VexEmit_typeSpec(ctx, hf, armBase, armSlice);
            fprintf(hf, " v%zu;\n", a);
        }
        fprintf(hf, "    } data;\n} %.*s;\n", (i32) clsName.len, clsName.data);
        fprintf(hf, "typedef struct VexSlice_%.*s {\n    %.*s *ptr;\n    bytes len;\n} VexSlice_%.*s;\n",
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data);
        fprintf(hf, "VEX_SLICE_COPY_HELPER(%.*s, VexSlice_%.*s)\n\n",
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data);
        VexEmit_emitClassReflectionMeta(ctx, hf, f, clsName, clsName, false, true);
        fprintf(hf, "[[maybe_unused]] static const VexType %.*s_TYPE = { %lluULL, VEX_STR_INIT(\"%.*s\"), sizeof(%.*s), false, false, &%.*s_CLASS };\n",
                (i32) clsName.len, clsName.data,
                (unsigned long long) VexEmit_typeId64(clsName),
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data);
        fprintf(hf, "[[maybe_unused]] static const VexType *const %.*s_ARM_TYPES[] = { ",
                (i32) clsName.len, clsName.data);
        for (bytes a = 0u; a < (*ctx).substArgCount; a++) {
            if (a > 0u) {
                fputs(", ", hf);
            }
            VexEmit_emitTypeDescriptorRef(ctx, hf, (*ctx).substArgs[a]);
        }
        fputs(" };\n\n", hf);
        return;
    }
    if (VexEmit_isValueClass(f)) {
        if ((*ctx).substArgCount == 1u) {
            VexStr tArg = (*ctx).substArgs[0];
            bool isVec2 = VexStr_equalsC((*f).className, "Vec2");
            bool isVec3 = VexStr_equalsC((*f).className, "Vec3");
            bool isVec4 = VexStr_equalsC((*f).className, "Vec4");
            if (isVec2 || isVec3 || isVec4) {
                u32 dim = isVec2 ? 2u : (isVec3 ? 3u : 4u);
                bool canExtVec = VexStr_equalsC(tArg, "f32") || VexStr_equalsC(tArg, "f64") ||
                                 VexStr_equalsC(tArg, "i32") || VexStr_equalsC(tArg, "u32") ||
                                 VexStr_equalsC(tArg, "fix64") ||
                                 VexStr_equalsC(tArg, "i8") || VexStr_equalsC(tArg, "i16") ||
                                 VexStr_equalsC(tArg, "i64") || VexStr_equalsC(tArg, "u8") ||
                                 VexStr_equalsC(tArg, "u16") || VexStr_equalsC(tArg, "u64") ||
                                 VexStr_equalsC(tArg, "bytes") || VexStr_equalsC(tArg, "f16");
                if (canExtVec) {
                    fputs("typedef ", hf);
                    VexEmit_typeSpec(ctx, hf, tArg, false);
                    fprintf(hf, " %.*s __attribute__((ext_vector_type(%u)));\n",
                            (i32) clsName.len, clsName.data, dim);
                    fprintf(hf, "typedef struct VexSlice_%.*s {\n    %.*s *ptr;\n    bytes len;\n} VexSlice_%.*s;\n",
                            (i32) clsName.len, clsName.data,
                            (i32) clsName.len, clsName.data,
                            (i32) clsName.len, clsName.data);
                    fprintf(hf, "VEX_SLICE_COPY_HELPER(%.*s, VexSlice_%.*s)\n\n",
                            (i32) clsName.len, clsName.data,
                            (i32) clsName.len, clsName.data);
                    VexEmit_emitClassReflectionMeta(ctx, hf, f, clsName, clsName, false, true);
                    fprintf(hf, "[[maybe_unused]] static const VexType %.*s_TYPE = { %lluULL, VEX_STR_INIT(\"%.*s\"), sizeof(%.*s), true, true, &%.*s_CLASS };\n\n",
                            (i32) clsName.len, clsName.data,
                            (unsigned long long) VexEmit_typeId64(clsName),
                            (i32) clsName.len, clsName.data,
                            (i32) clsName.len, clsName.data,
                            (i32) clsName.len, clsName.data);
                    return;
                }
            }
        }
        fprintf(hf, "typedef struct %.*s {\n", (i32) clsName.len, clsName.data);
        if ((*f).fieldCount == 0u) {
            fputs("    u8 _vex_empty;\n", hf);
        }
        for (bytes i = 0u; i < (*f).fieldCount; i++) {
            fputs("    ", hf);
            if ((*f).fields[i].isFnField) {
                VexEmit_fnFieldDecl(ctx, hf, &(*f).fields[i]);
                fputs(";\n", hf);
            } else {
                if ((*f).fields[i].isAtomic ||
                    (i == 0u && !(*f).fields[i].isSlice && !(*f).fields[i].isFnField &&
                     (VexStr_equalsC((*f).className, "Atomic") ||
                      VexStr_equalsC((*f).className, "Reactive")))) {
                    fputs("_Atomic ", hf);
                }
                if ((*f).fields[i].genericArgCount > 0u) {
                    VexStr subArgs[8];
                    bytes n = (*f).fields[i].genericArgCount < 8u ? (*f).fields[i].genericArgCount : 8u;
                    for (bytes g = 0u; g < n; g++) {
                        subArgs[g] = VexEmit_substType(ctx, (*f).fields[i].genericArgs[g]);
                    }
                    VexStr fldBase = (*f).fields[i].typeName;
                    readonly VexFile *fCls = VexEmit_findClass(ctx, fldBase);
                    if (fCls) {
                        fldBase = (*fCls).className;
                    }
                    VexStr mang = VexEmit_mangleGeneric((*ctx).arena, fldBase, subArgs, n);
                    VexEmit_typeSpec(ctx, hf, mang, (*f).fields[i].isSlice);
                } else {
                    VexEmit_typeSpec(ctx, hf, (*f).fields[i].typeName, (*f).fields[i].isSlice);
                }
                fprintf(hf, " %.*s", (i32) (*f).fields[i].name.len, (*f).fields[i].name.data);
                if ((*f).fields[i].arrayLen.len > 0u) {
                    fprintf(hf, "[%.*s]", (i32) (*f).fields[i].arrayLen.len, (*f).fields[i].arrayLen.data);
                }
                fputs(";\n", hf);
            }
        }
        if (VexStr_equalsC((*f).className, "Sync")) {
            fputs("    VexSyncLock locked;\n", hf);
        }
        fprintf(hf, "} %.*s;\n", (i32) clsName.len, clsName.data);
        fprintf(hf, "typedef struct VexSlice_%.*s {\n    %.*s *ptr;\n    bytes len;\n} VexSlice_%.*s;\n",
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data);
        fprintf(hf, "VEX_SLICE_COPY_HELPER(%.*s, VexSlice_%.*s)\n\n",
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data);
        VexEmit_emitClassReflectionMeta(ctx, hf, f, clsName, clsName, true, true);
        fprintf(hf, "[[maybe_unused]] static const VexType %.*s_TYPE = { %lluULL, VEX_STR_INIT(\"%.*s\"), sizeof(%.*s), true, true, &%.*s_CLASS };\n\n",
                (i32) clsName.len, clsName.data,
                (unsigned long long) VexEmit_typeId64(clsName),
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data);
        return;
    }
    if ((*f).genericParamCount > 0u) {
        fprintf(hf, "#ifndef VEX_HANDLE_%.*s_DEFINED\n#define VEX_HANDLE_%.*s_DEFINED\n",
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data);
        fprintf(hf, "typedef struct %.*sData %.*sData;\n",
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data);
        fprintf(hf, "typedef struct %.*s {\n    u64 id;\n    %.*sData *ptr;\n} %.*s;\n",
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data);
        fprintf(hf, "_Static_assert(sizeof(%.*s) == 16u, \"16-byte handle required\");\n",
                (i32) clsName.len, clsName.data);
        fprintf(hf, "typedef struct VexSlice_%.*s {\n    %.*s *ptr;\n    bytes len;\n} VexSlice_%.*s;\n",
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data);
        fprintf(hf, "VEX_SLICE_COPY_HELPER(%.*s, VexSlice_%.*s)\n#endif\n\n",
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data);
    }
    bool isStatefulAbs = VexEmit_isStatefulAbstract(f);
    if (isStatefulAbs) {
        fprintf(hf, "typedef struct %.*sVTable {\n", (i32) clsName.len, clsName.data);
        for (bytes i = 0u; i < (*f).methodCount; i++) {
            readonly VexMethod *m = &(*f).methods[i];
            if (!(*m).isAbstract || (*m).isPrivate || !(*m).hasSelf) {
                continue;
            }
            fputs("    ", hf);
            VexEmit_typeSpec(ctx, hf, (*m).returnType, (*m).returnIsSlice);
            fprintf(hf, " (*%.*s)(u64 id, void *ptr", (i32) (*m).name.len, (*m).name.data);
            for (bytes p = 0u; p < (*m).paramCount; p++) {
                if ((*m).params[p].isSelf) {
                    continue;
                }
                fputs(", ", hf);
                VexEmit_typeSpec(ctx, hf, (*m).params[p].typeName, (*m).params[p].isSlice);
                fprintf(hf, " %.*s", (i32) (*m).params[p].name.len, (*m).params[p].name.data);
            }
            fputs(");\n", hf);
        }
        fprintf(hf, "} %.*sVTable;\n\n", (i32) clsName.len, clsName.data);
    }
    readonly VexFile *parentCls = ((*f).inheritsStruct && (*f).parentName.len > 0u)
                                  ? VexEmit_findClass(ctx, (*f).parentName) : nullptr;
    bool embedBase = parentCls && (*parentCls).hasStruct;
    fprintf(hf, "struct %.*sData {\n", (i32) clsName.len, clsName.data);
    if (embedBase) {
        fprintf(hf, "    %.*sData base;\n", (i32) (*f).parentName.len, (*f).parentName.data);
    }
    if (isStatefulAbs) {
        fprintf(hf, "    const %.*sVTable *_vex_vt;\n", (i32) clsName.len, clsName.data);
    }

    for (bytes i = 0u; i < (*f).fieldCount; i++) {
        fputs("    ", hf);
        if ((*f).fields[i].isFnField) {
            VexEmit_fnFieldDecl(ctx, hf, &(*f).fields[i]);
            fputs(";\n", hf);
        } else {
            if ((*f).fields[i].isAtomic) {
                fputs("_Atomic ", hf);
            }
            if ((*f).fields[i].genericArgCount > 0u) {
                VexStr subArgs[8];
                bytes n = (*f).fields[i].genericArgCount < 8u ? (*f).fields[i].genericArgCount : 8u;
                for (bytes g = 0u; g < n; g++) {
                    subArgs[g] = VexEmit_substType(ctx, (*f).fields[i].genericArgs[g]);
                }
                VexStr fldBase = (*f).fields[i].typeName;
                readonly VexFile *fCls = VexEmit_findClass(ctx, fldBase);
                if (fCls) {
                    fldBase = (*fCls).className;
                }
                VexStr mang = VexEmit_mangleGeneric((*ctx).arena, fldBase, subArgs, n);
                VexEmit_typeSpec(ctx, hf, mang, (*f).fields[i].isSlice);
            } else {
                VexEmit_typeSpec(ctx, hf, (*f).fields[i].typeName, (*f).fields[i].isSlice);
            }
            fprintf(hf, " %.*s", (i32) (*f).fields[i].name.len, (*f).fields[i].name.data);
            if ((*f).fields[i].arrayLen.len > 0u) {
                fprintf(hf, "[%.*s]", (i32) (*f).fields[i].arrayLen.len, (*f).fields[i].arrayLen.data);
            }
            fputs(";\n", hf);
        }
    }
    fputs("};\n\n", hf);

    if (embedBase) {
        fprintf(hf, "_Static_assert(offsetof(%.*sData, base) == 0, \"inherited struct must be at offset 0\");\n\n",
                (i32) clsName.len, clsName.data);
    }

    char dataTypeBuf[256];
    int dataTypeLen = snprintf(dataTypeBuf, sizeof(dataTypeBuf), "%.*sData", (i32) clsName.len, clsName.data);
    VexStr dataTypeExpr = VexStr_fromParts(dataTypeBuf, dataTypeLen > 0 ? (bytes) dataTypeLen : 0u);
    VexEmit_emitClassReflectionMeta(ctx, hf, f, clsName, dataTypeExpr, true, false);
    fprintf(hf, "[[maybe_unused]] static const VexType %.*s_TYPE = { %lluULL, VEX_STR_INIT(\"%.*s\"), sizeof(%.*sData), true, false, &%.*s_CLASS };\n\n",
            (i32) clsName.len, clsName.data,
            (unsigned long long) VexEmit_typeId64(clsName),
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);
    if (isStatefulAbs) {
        for (bytes i = 0u; i < (*f).methodCount; i++) {
            readonly VexMethod *m = &(*f).methods[i];
            if (!(*m).isAbstract || (*m).isPrivate || !(*m).hasSelf) {
                continue;
            }
            fputs("static inline ", hf);
            VexEmit_typeSpec(ctx, hf, (*m).returnType, (*m).returnIsSlice);
            fprintf(hf, " %.*s_%.*s(%.*s self",
                    (i32) clsName.len, clsName.data,
                    (i32) (*m).name.len, (*m).name.data,
                    (i32) clsName.len, clsName.data);
            for (bytes p = 0u; p < (*m).paramCount; p++) {
                if ((*m).params[p].isSelf) {
                    continue;
                }
                fputs(", ", hf);
                VexEmit_typeSpec(ctx, hf, (*m).params[p].typeName, (*m).params[p].isSlice);
                fprintf(hf, " %.*s", (i32) (*m).params[p].name.len, (*m).params[p].name.data);
            }
            fputs(")\n{\n", hf);
            if (VexStr_equalsC((*m).name, "close") && (*m).returnType.len == 0u) {
                fputs("    if (self.ptr != nullptr && (*self.ptr)._vex_vt != nullptr && (*(*self.ptr)._vex_vt).close != nullptr) {\n", hf);
                fputs("        (*(*self.ptr)._vex_vt).close(self.id, self.ptr);\n    }\n}\n\n", hf);
            } else {
                fputs("    vex_checked_handle(self.id, self.ptr, __FILE__, __LINE__);\n    ", hf);
                if ((*m).returnType.len > 0u && !VexStr_equalsC((*m).returnType, "fn")) {
                    fputs("return ", hf);
                }
                fprintf(hf, "(*(*self.ptr)._vex_vt).%.*s(self.id, self.ptr", (i32) (*m).name.len, (*m).name.data);
                for (bytes p = 0u; p < (*m).paramCount; p++) {
                    if ((*m).params[p].isSelf) {
                        continue;
                    }
                    fprintf(hf, ", %.*s", (i32) (*m).params[p].name.len, (*m).params[p].name.data);
                }
                fputs(");\n}\n\n", hf);
            }
        }
    }
}

static fn VexEmit_emitAbstractVTableAndHandle(readonly VexEmitCtx *ctx, FILE *hf,
                                              readonly VexFile *f, VexStr clsName)
{
    fprintf(hf, "typedef struct %.*sVTable {\n", (i32) clsName.len, clsName.data);
    for (bytes i = 0u; i < (*f).methodCount; i++) {
        readonly VexMethod *m = &(*f).methods[i];
        if (!(*m).isAbstract || (*m).isPrivate || !(*m).hasSelf) {
            continue;
        }
        fputs("    ", hf);
        VexEmit_typeSpec(ctx, hf, (*m).returnType, (*m).returnIsSlice);
        fprintf(hf, " (*%.*s)(u64 id, void *ptr", (i32) (*m).name.len, (*m).name.data);
        for (bytes p = 0u; p < (*m).paramCount; p++) {
            if ((*m).params[p].isSelf) {
                continue;
            }
            fputs(", ", hf);
            VexEmit_typeSpec(ctx, hf, (*m).params[p].typeName, (*m).params[p].isSlice);
            fprintf(hf, " %.*s", (i32) (*m).params[p].name.len, (*m).params[p].name.data);
        }
        fputs(");\n", hf);
    }
    fprintf(hf, "} %.*sVTable;\n\n", (i32) clsName.len, clsName.data);

    fprintf(hf, "typedef struct %.*s {\n    u64 id;\n    void *ptr;\n    const %.*sVTable *vt;\n} %.*s;\n",
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);
    fprintf(hf, "typedef struct VexSlice_%.*s {\n    %.*s *ptr;\n    bytes len;\n} VexSlice_%.*s;\n",
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);
    fprintf(hf, "VEX_SLICE_COPY_HELPER(%.*s, VexSlice_%.*s)\n\n",
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);
    VexEmit_emitClassReflectionMeta(ctx, hf, f, clsName, clsName, false, false);
    fprintf(hf, "[[maybe_unused]] static const VexType %.*s_TYPE = { %lluULL, VEX_STR_INIT(\"%.*s\"), sizeof(%.*s), true, false, &%.*s_CLASS };\n\n",
            (i32) clsName.len, clsName.data,
            (unsigned long long) VexEmit_typeId64(clsName),
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);

    for (bytes i = 0u; i < (*f).methodCount; i++) {
        readonly VexMethod *m = &(*f).methods[i];
        if (!(*m).isAbstract || (*m).isPrivate || !(*m).hasSelf) {
            continue;
        }
        fputs("static inline ", hf);
        VexEmit_typeSpec(ctx, hf, (*m).returnType, (*m).returnIsSlice);
        fprintf(hf, " %.*s_%.*s(%.*s self",
                (i32) clsName.len, clsName.data,
                (i32) (*m).name.len, (*m).name.data,
                (i32) clsName.len, clsName.data);
        for (bytes p = 0u; p < (*m).paramCount; p++) {
            if ((*m).params[p].isSelf) {
                continue;
            }
            fputs(", ", hf);
            VexEmit_typeSpec(ctx, hf, (*m).params[p].typeName, (*m).params[p].isSlice);
            fprintf(hf, " %.*s", (i32) (*m).params[p].name.len, (*m).params[p].name.data);
        }
        fputs(")\n{\n", hf);
        if (VexStr_equalsC((*m).name, "close") && (*m).returnType.len == 0u) {
            fputs("    if (self.vt && (*self.vt).close) { (*self.vt).close(self.id, self.ptr); }\n}\n\n", hf);
        } else {
            fputs("    ", hf);
            if ((*m).returnType.len > 0u && !VexStr_equalsC((*m).returnType, "fn")) {
                fputs("return ", hf);
            }
            fprintf(hf, "(*self.vt).%.*s(self.id, self.ptr", (i32) (*m).name.len, (*m).name.data);
            for (bytes p = 0u; p < (*m).paramCount; p++) {
                if ((*m).params[p].isSelf) {
                    continue;
                }
                fprintf(hf, ", %.*s", (i32) (*m).params[p].name.len, (*m).params[p].name.data);
            }
            fputs(");\n}\n\n", hf);
        }
    }
}

static fn VexEmit_emitOneAbstractBridge(readonly VexEmitCtx *subCtx, FILE *hf,
                                        readonly VexFile *subCls, VexStr subMangled,
                                        readonly VexFile *baseCls, VexStr baseMangled,
                                        readonly VexEmitCtx *baseCtx)
{
    for (bytes i = 0u; i < (*baseCls).methodCount; i++) {
        readonly VexMethod *bm = &(*baseCls).methods[i];
        if (!(*bm).isAbstract || (*bm).isPrivate || !(*bm).hasSelf) {
            continue;
        }
        VexStr baseRet = VexEmit_substType(baseCtx, (*bm).returnType);
        VexStr subRet = VexEmit_substType(subCtx, (*bm).returnType);
        bool boxRet = VexStr_equalsC(baseRet, "any") && subRet.len > 0u && !VexStr_equalsC(subRet, "any");

        fputs("[[maybe_unused]] static ", hf);
        VexEmit_typeSpec(baseCtx, hf, (*bm).returnType, (*bm).returnIsSlice);
        fprintf(hf, " _vex_vt_%.*s_as_%.*s_%.*s(u64 id, void *ptr",
                (i32) subMangled.len, subMangled.data,
                (i32) baseMangled.len, baseMangled.data,
                (i32) (*bm).name.len, (*bm).name.data);
        for (bytes p = 0u; p < (*bm).paramCount; p++) {
            if ((*bm).params[p].isSelf) {
                continue;
            }
            fputs(", ", hf);
            VexEmit_typeSpec(baseCtx, hf, (*bm).params[p].typeName, (*bm).params[p].isSlice);
            fprintf(hf, " %.*s", (i32) (*bm).params[p].name.len, (*bm).params[p].name.data);
        }
        fputs(")\n{\n", hf);
        fprintf(hf, "    %.*s h = { id, (%.*sData*) ptr };\n",
                (i32) subMangled.len, subMangled.data,
                (i32) subMangled.len, subMangled.data);
        if (boxRet) {
            fputs("    ", hf);
            VexEmit_typeSpec(subCtx, hf, (*bm).returnType, (*bm).returnIsSlice);
            fprintf(hf, " _vex_r = %.*s_%.*s(h",
                    (i32) subMangled.len, subMangled.data,
                    (i32) (*bm).name.len, (*bm).name.data);
        } else {
            fputs("    ", hf);
            if ((*bm).returnType.len > 0u && !VexStr_equalsC((*bm).returnType, "fn")) {
                fputs("return ", hf);
            }
            fprintf(hf, "%.*s_%.*s(h",
                    (i32) subMangled.len, subMangled.data,
                    (i32) (*bm).name.len, (*bm).name.data);
        }
        for (bytes p = 0u; p < (*bm).paramCount; p++) {
            if ((*bm).params[p].isSelf) {
                continue;
            }
            fputs(", ", hf);
            VexStr basePT = VexEmit_substType(baseCtx, (*bm).params[p].typeName);
            VexStr subPT = VexEmit_substType(subCtx, (*bm).params[p].typeName);
            bool unboxArg = VexStr_equalsC(basePT, "any") && subPT.len > 0u && !VexStr_equalsC(subPT, "any");
            if (unboxArg) {
                if (VexEmit_isClassHandleType(subCtx, subPT, (*bm).params[p].isSlice)) {
                    fprintf(hf, "((%.*s){ vex_unbox_handle(%.*s, &%.*s_CLASS, __FILE__, __LINE__), (%.*sData*) %.*s.ptr })",
                            (i32) subPT.len, subPT.data,
                            (i32) (*bm).params[p].name.len, (*bm).params[p].name.data,
                            (i32) subPT.len, subPT.data,
                            (i32) subPT.len, subPT.data,
                            (i32) (*bm).params[p].name.len, (*bm).params[p].name.data);
                } else if (VexStr_equalsC(subPT, "f32") || VexStr_equalsC(subPT, "f64")) {
                    fprintf(hf, "({ union { uintptr_t u; %.*s f; } _u = { (uintptr_t) %.*s.ptr }; _u.f; })",
                            (i32) subPT.len, subPT.data,
                            (i32) (*bm).params[p].name.len, (*bm).params[p].name.data);
                } else {
                    fputs("((", hf);
                    VexEmit_typeSpec(subCtx, hf, (*bm).params[p].typeName, (*bm).params[p].isSlice);
                    fprintf(hf, ")(uintptr_t) %.*s.ptr)",
                            (i32) (*bm).params[p].name.len, (*bm).params[p].name.data);
                }
            } else {
                fprintf(hf, "%.*s", (i32) (*bm).params[p].name.len, (*bm).params[p].name.data);
            }
        }
        fputs(");\n", hf);
        if (boxRet) {
            if (VexEmit_isClassHandleType(subCtx, subRet, (*bm).returnIsSlice)) {
                fprintf(hf, "    return vex_any_box(&%.*s_CLASS, _vex_r.id, _vex_r.ptr);\n", (i32) subRet.len, subRet.data);
            } else if (VexStr_equalsC(subRet, "f32") || VexStr_equalsC(subRet, "f64")) {
                fprintf(hf, "    union { %.*s f; uintptr_t u; } _u = { 0 }; _u.f = _vex_r; return vex_any_naked((void*) _u.u);\n",
                        (i32) subRet.len, subRet.data);
            } else {
                fputs("    return vex_any_naked((void*)(uintptr_t) _vex_r);\n", hf);
            }
        }
        fputs("}\n", hf);
    }
    fprintf(hf, "[[maybe_unused]] static const %.*sVTable %.*s_as_%.*s_VT = {\n",
            (i32) baseMangled.len, baseMangled.data,
            (i32) subMangled.len, subMangled.data,
            (i32) baseMangled.len, baseMangled.data);
    for (bytes i = 0u; i < (*baseCls).methodCount; i++) {
        readonly VexMethod *bm = &(*baseCls).methods[i];
        if (!(*bm).isAbstract || (*bm).isPrivate || !(*bm).hasSelf) {
            continue;
        }
        fprintf(hf, "    .%.*s = _vex_vt_%.*s_as_%.*s_%.*s,\n",
                (i32) (*bm).name.len, (*bm).name.data,
                (i32) subMangled.len, subMangled.data,
                (i32) baseMangled.len, baseMangled.data,
                (i32) (*bm).name.len, (*bm).name.data);
    }
    fputs("};\n", hf);
    if (VexEmit_isStatelessAbstract(baseCls)) {
        fprintf(hf, "[[maybe_unused]] static inline %.*s %.*s_to_%.*s(%.*s h)\n{\n",
                (i32) baseMangled.len, baseMangled.data,
                (i32) subMangled.len, subMangled.data,
                (i32) baseMangled.len, baseMangled.data,
                (i32) subMangled.len, subMangled.data);
        fprintf(hf, "    return (%.*s){ h.id, h.ptr, &%.*s_as_%.*s_VT };\n}\n\n",
                (i32) baseMangled.len, baseMangled.data,
                (i32) subMangled.len, subMangled.data,
                (i32) baseMangled.len, baseMangled.data);
    } else {
        fputc('\n', hf);
    }
    (void) subCls;
}

static fn VexEmit_emitAbstractBridges(readonly VexEmitCtx *subCtx, FILE *hf,
                                      readonly VexFile *subCls, VexStr subMangled)
{
    if ((*subCls).isAbstract || !(*subCls).hasStruct || (*subCls).parentName.len == 0u) {
        return;
    }
    readonly VexFile *walk = VexEmit_findClass(subCtx, (*subCls).parentName);
    for (bytes depth = 0u; walk && depth < 32u; depth++) {
        if (VexEmit_isStatelessAbstract(walk) || VexEmit_isStatefulAbstract(walk)) {
            if ((*walk).genericParamCount == 0u) {
                VexEmitCtx baseCtx = *subCtx;
                baseCtx.cur = walk;
                baseCtx.substParams = nullptr;
                baseCtx.substArgs = nullptr;
                baseCtx.substCount = 0u;
                VexEmit_emitOneAbstractBridge(subCtx, hf, subCls, subMangled, walk, (*walk).className, &baseCtx);
            } else {
                for (bytes bi = 0u; bi < (*subCtx).instCount; bi++) {
                    if (!VexStr_equals((*subCtx).insts[bi].className, (*walk).className)) {
                        continue;
                    }
                    bool compat = ((*subCtx).insts[bi].typeArgCount == (*subCtx).substCount);
                    for (bytes g = 0u; compat && g < (*subCtx).substCount; g++) {
                        if (!VexStr_equals((*subCtx).insts[bi].typeArgs[g], (*subCtx).substArgs[g]) &&
                            !VexStr_equalsC((*subCtx).insts[bi].typeArgs[g], "any")) {
                            compat = false;
                        }
                    }
                    if (!compat) {
                        continue;
                    }
                    VexEmitCtx baseCtx = *subCtx;
                    baseCtx.cur = walk;
                    baseCtx.substParams = (*walk).genericParams;
                    baseCtx.substArgs = (*subCtx).insts[bi].typeArgs;
                    baseCtx.substCount = (*walk).genericParamCount < (*subCtx).insts[bi].typeArgCount
                                         ? (*walk).genericParamCount : (*subCtx).insts[bi].typeArgCount;
                    baseCtx.substArgCount = (*subCtx).insts[bi].typeArgCount;
                    VexEmit_emitOneAbstractBridge(subCtx, hf, subCls, subMangled, walk, (*subCtx).insts[bi].mangledName, &baseCtx);
                }
            }
        }
        if ((*walk).parentName.len == 0u) {
            break;
        }
        walk = VexEmit_findClass(subCtx, (*walk).parentName);
    }
}

static fn VexEmit_writeEscapedCString(FILE *out, string s)
{
    if (!s) {
        return;
    }
    for (bytes i = 0u; s[i] != '\0'; i++) {
        unsigned char c = (unsigned char) s[i];
        if (c == '\\') {
            fputs("\\\\", out);
        } else if (c == '"') {
            fputs("\\\"", out);
        } else if (c < 0x20u || c == 0x7Fu) {
            fputc(' ', out);
        } else {
            fputc((int) c, out);
        }
    }
}

static bool VexEmit_isSafeExternHeader(VexStr h)
{
    if (h.len == 0u || h.data[0] == '/') {
        return false;
    }
    bytes segLen = 0u;
    bytes dotCount = 0u;
    for (bytes i = 0u; i < h.len; i++) {
        char c = h.data[i];
        if (c == '/') {
            if (segLen == 2u && dotCount == 2u) {
                return false;
            }
            segLen = 0u;
            dotCount = 0u;
            continue;
        }
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
        if (!ok) {
            return false;
        }
        if (c == '.') {
            dotCount = dotCount + 1u;
        }
        segLen = segLen + 1u;
    }
    if (segLen == 2u && dotCount == 2u) {
        return false;
    }
    return true;
}

static fn VexEmit_emitMethodBody(VexEmitCtx *ctx, FILE *cf, readonly VexFile *f,
                                 VexStr clsName, readonly VexMethod *m, bool isStaticInline)
{
    if ((*m).isIntrinsic || (*m).isExtern || (*m).isAbstract) {
        return;
    }
    fprintf(cf, "#line %u \"", (*m).line);
    VexEmit_writeEscapedCString(cf, (*f).filename);
    fputs("\"\n", cf);
    if (isStaticInline) {
        fputs("static inline ", cf);
    }
    VexEmit_methodSigCtx(ctx, cf, clsName, m);
    fputs("\n{\n", cf);

    (*ctx).localCount = 0u;
    (*ctx).inConstruct = (*m).isConstruct;
    (*ctx).inInterface = (*m).isInterface;
    (*ctx).ctxDepth = 0u;
    (*ctx).loopDepth = 0u;
    (*ctx).activeReturnType = VexEmit_substType(ctx, (*m).returnType);
    (*ctx).activeReturnIsSlice = (*m).returnIsSlice;
    (*ctx).activeReturnGenericArgs = (*m).returnGenericArgs;
    (*ctx).activeReturnGenericArgCount = (*m).returnGenericArgCount;
    (*ctx).activeReturnMangled = (*ctx).activeReturnType;
    if ((*m).returnGenericArgCount > 0u) {
        VexStr rBase = (*ctx).activeReturnType;
        readonly VexFile *rCls = VexEmit_findClass(ctx, rBase);
        if (rCls) {
            rBase = (*rCls).className;
        }
        VexStr *rSub = (VexStr*) VexCompilerArena_alloc((*ctx).arena, (*m).returnGenericArgCount * sizeof(VexStr));
        for (bytes g = 0u; g < (*m).returnGenericArgCount; g++) {
            rSub[g] = VexEmit_substType(ctx, (*m).returnGenericArgs[g]);
        }
        (*ctx).activeReturnGenericArgs = rSub;
        (*ctx).activeReturnMangled = VexEmit_mangleGeneric((*ctx).arena, rBase, rSub, (*m).returnGenericArgCount);
    }
    (*ctx).activePackParamName.data = nullptr;
    (*ctx).activePackParamName.len = 0u;
    (*ctx).activePackStartIdx = 0u;

    VexStr empty;
    empty.data = nullptr;
    empty.len = 0u;
    for (bytes p = 0u; p < (*m).paramCount; p++) {
        if ((*m).params[p].isSelf) {
            if ((*m).isInterface) {
                VexStr anyTy = VexStr_fromC("any");
                VexEmit_pushLocal(ctx, (*m).params[p].name, anyTy, anyTy, empty, false, false);
            } else {
                VexEmit_pushLocal(ctx, (*m).params[p].name, (*f).className, clsName, empty, false, false);
            }
        } else if ((*m).params[p].isVariadic) {
            VexStr vname = (*m).params[p].name.len > 0u ? (*m).params[p].name : VexStr_fromC("args");
            VexStr vty = (*m).params[p].typeName.len > 0u ? (*m).params[p].typeName : VexStr_fromC("string");
            bytes packIdx = 0u;
            if (VexEmit_isVariadicPackType(ctx, vty, &packIdx)) {
                (*ctx).activePackParamName = vname;
                (*ctx).activePackStartIdx = packIdx;
            }
            VexEmit_pushLocal(ctx, vname, vty, vty, empty, true, false);
        } else {
            VexStr pt = VexEmit_substType(ctx, (*m).params[p].typeName);
            VexStr mang = pt;
            VexStr *pSub = nullptr;
            if ((*m).params[p].genericArgCount > 0u) {
                VexStr pBase = pt;
                readonly VexFile *pCls = VexEmit_findClass(ctx, pBase);
                if (pCls) {
                    pBase = (*pCls).className;
                }
                pSub = (VexStr*) VexCompilerArena_alloc((*ctx).arena, (*m).params[p].genericArgCount * sizeof(VexStr));
                for (bytes g = 0u; g < (*m).params[p].genericArgCount; g++) {
                    pSub[g] = VexEmit_substType(ctx, (*m).params[p].genericArgs[g]);
                }
                mang = VexEmit_mangleGeneric((*ctx).arena, pBase, pSub, (*m).params[p].genericArgCount);
            }
            VexStr pVariant;
            memset(&pVariant, 0, sizeof(VexStr));
            if (!(*m).params[p].isSlice && (*ctx).overseer) {
                if ((*m).params[p].paramVariantName.len > 0u) {
                    readonly VexParamDecl *pd = vex_overseer_find_param_decl((*ctx).overseer, (*ctx).cur, pt, nullptr);
                    if (!pd && (*ctx).cur && VexStr_equals(pt, (*(*ctx).cur).className)) {
                        (discard) vex_overseer_find_param_variant_unqualified((*ctx).overseer, (*ctx).cur, (*m).params[p].paramVariantName, &pd, nullptr, nullptr);
                    }
                    if (pd) {
                        pt = (*pd).name;
                        mang = (*pd).name;
                        pVariant = (*m).params[p].paramVariantName;
                    }
                } else if (pt.len > 0u && !vex_overseer_is_known_type((*ctx).overseer, (*ctx).cur, pt)) {
                    readonly VexParamDecl *pd = nullptr;
                    readonly VexParamVariant *pv = vex_overseer_find_param_variant_unqualified((*ctx).overseer, (*ctx).cur, pt, &pd, nullptr, nullptr);
                    if (pd && pv) {
                        pt = (*pd).name;
                        mang = (*pd).name;
                        pVariant = (*pv).name;
                    }
                }
            }
            VexEmit_pushLocal(ctx, (*m).params[p].name, pt, mang,
                              (*m).params[p].arrayLen, (*m).params[p].isSlice,
                              (*m).params[p].isAtomic);
            if (pVariant.len > 0u && (*ctx).localCount > 0u) {
                (*ctx).locals[(*ctx).localCount - 1u].paramVariant = pVariant;
            }
            if (pSub) {
                VexEmit_setLastLocalGenericArgs(ctx, pSub, (*m).params[p].genericArgCount);
            }
        }
    }

    if ((*m).isConstruct) {
        if (VexEmit_isValueClass(f)) {
            fprintf(cf, "    %.*s self = {0};\n", (i32) clsName.len, clsName.data);
            VexEmit_stmts(ctx, (*m).body, (*m).bodyCount, 1);
            fputs("    return self;\n", cf);
        } else {
            u64 tag = VexEmit_classTag(clsName);
            fprintf(cf, "    %.*s self;\n", (i32) clsName.len, clsName.data);
            fprintf(cf, "    self.ptr = (%.*sData*) vex_arena_alloc(vex_arena, 0x%04llXULL, sizeof(%.*sData), &self.id);\n",
                    (i32) clsName.len, clsName.data,
                    (unsigned long long) tag,
                    (i32) clsName.len, clsName.data);
            if (!(*f).isAbstract && (*f).inheritsStruct && (*f).parentName.len > 0u) {
                readonly VexFile *curAnc = f;
                for (bytes bDepth = 1u; curAnc && (*curAnc).inheritsStruct && (*curAnc).parentName.len > 0u && bDepth < 32u; bDepth++) {
                    readonly VexFile *anc = VexEmit_findClass(ctx, (*curAnc).parentName);
                    if (!anc || !(*anc).hasStruct) {
                        break;
                    }
                    if (VexEmit_isStatefulAbstract(anc)) {
                        fputs("    (*self.ptr).", cf);
                        for (bytes bd = 0u; bd < bDepth; bd++) {
                            fputs("base.", cf);
                        }
                        fprintf(cf, "_vex_vt = &%.*s_as_%.*s_VT;\n",
                                (i32) clsName.len, clsName.data,
                                (i32) (*anc).className.len, (*anc).className.data);
                    }
                    curAnc = anc;
                }
            }
            VexEmit_stmts(ctx, (*m).body, (*m).bodyCount, 1);
            fputs("    return self;\n", cf);
        }
    } else {
        VexEmit_stmts(ctx, (*m).body, (*m).bodyCount, 1);
    }
    fputs("}\n\n", cf);
}

bool VexEmit_methodUsesGenericParam(readonly VexFile *f, readonly VexMethod *m)
{
    if ((*m).isConstruct || (*m).hasSelf) {
        return true;
    }
    for (bytes g = 0u; g < (*f).genericParamCount; g++) {
        VexStr gp = (*f).genericParams[g];
        if (VexStr_equals((*m).returnType, gp)) {
            return true;
        }
        for (bytes rg = 0u; rg < (*m).returnGenericArgCount; rg++) {
            if (VexStr_equals((*m).returnGenericArgs[rg], gp)) {
                return true;
            }
        }
        for (bytes p = 0u; p < (*m).paramCount; p++) {
            if (VexStr_equals((*m).params[p].typeName, gp)) {
                return true;
            }
            for (bytes pg = 0u; pg < (*m).params[p].genericArgCount; pg++) {
                if (VexStr_equals((*m).params[p].genericArgs[pg], gp)) {
                    return true;
                }
            }
        }
    }
    return false;
}

static fn VexEmit_emitOneVarUtfTypedef(FILE *hf, VexStr ty)
{
    u32 cap = 0u;
    if (vex_prim_is_varutf8(ty, &cap)) {
        fprintf(hf, "#ifndef VEX_VARUTF8_%u_DEFINED\n#define VEX_VARUTF8_%u_DEFINED\n", cap, cap);
        fprintf(hf, "typedef struct VexVarUtf8_%u {\n    u16 len;\n    u8 data[%uu];\n} VexVarUtf8_%u;\n",
                cap, cap + 1u, cap);
        fputs("#endif\n", hf);
    } else if (vex_prim_is_varutf16(ty, &cap)) {
        fprintf(hf, "#ifndef VEX_VARUTF16_%u_DEFINED\n#define VEX_VARUTF16_%u_DEFINED\n", cap, cap);
        fprintf(hf, "typedef struct VexVarUtf16_%u {\n    u16 len;\n    u16 data[%uu];\n} VexVarUtf16_%u;\n",
                cap, cap + 1u, cap);
        fputs("#endif\n", hf);
    }
}

static fn VexEmit_collectVarUtfStmts(FILE *hf, VexStmt *readonly *stmts, bytes count)
{
    if (!stmts) {
        return;
    }
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL:
                VexEmit_emitOneVarUtfTypedef(hf, (*s).as.varDecl.typeName);
                break;
            case VEX_STMT_BLOCK:
                VexEmit_collectVarUtfStmts(hf, (*s).as.block.stmts, (*s).as.block.count);
                break;
            case VEX_STMT_IF:
                VexEmit_collectVarUtfStmts(hf, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount);
                VexEmit_collectVarUtfStmts(hf, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount);
                break;
            case VEX_STMT_WHILE:
                VexEmit_collectVarUtfStmts(hf, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount);
                break;
            case VEX_STMT_FOR_C:
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    VexEmit_emitOneVarUtfTypedef(hf, (*s).as.forC.inits[k].typeName);
                }
                VexEmit_collectVarUtfStmts(hf, (*s).as.forC.body, (*s).as.forC.bodyCount);
                break;
            case VEX_STMT_FOR_IN:
                VexEmit_emitOneVarUtfTypedef(hf, (*s).as.forIn.typeName);
                VexEmit_collectVarUtfStmts(hf, (*s).as.forIn.body, (*s).as.forIn.bodyCount);
                break;
            default:
                break;
        }
    }
}

static fn VexEmit_emitVarUtfTypedefs(FILE *hf, readonly VexFile *f)
{
    for (bytes i = 0u; i < (*f).fieldCount; i++) {
        VexEmit_emitOneVarUtfTypedef(hf, (*f).fields[i].typeName);
    }
    for (bytes i = 0u; i < (*f).modVarCount; i++) {
        VexEmit_emitOneVarUtfTypedef(hf, (*f).modVars[i].typeName);
    }
    for (bytes m = 0u; m < (*f).methodCount; m++) {
        readonly VexMethod *meth = &(*f).methods[m];
        VexEmit_emitOneVarUtfTypedef(hf, (*meth).returnType);
        for (bytes p = 0u; p < (*meth).paramCount; p++) {
            VexEmit_emitOneVarUtfTypedef(hf, (*meth).params[p].typeName);
        }
        VexEmit_collectVarUtfStmts(hf, (*meth).body, (*meth).bodyCount);
    }
}

static bool VexEmit_endsWithC(VexStr s, string suffix)
{
    bytes slen = strlen(suffix);
    if (s.len < slen) {
        return false;
    }
    return memcmp(s.data + (s.len - slen), suffix, slen) == 0;
}

bool VexEmit_isDynamicLibHeader(VexStr h)
{
    if (h.len == 0u) {
        return false;
    }
    if (VexEmit_endsWithC(h, ".dylib") || VexEmit_endsWithC(h, ".so") ||
        VexEmit_endsWithC(h, ".dll") || VexEmit_endsWithC(h, ".framework")) {
        return true;
    }
    for (bytes i = 0u; i + 4u <= h.len; i++) {
        if (h.data[i] == '.' && h.data[i + 1u] == 's' && h.data[i + 2u] == 'o' && h.data[i + 3u] == '.') {
            bool ok = (i + 4u < h.len);
            for (bytes j = i + 4u; j < h.len; j++) {
                char ch = h.data[j];
                if (!((ch >= '0' && ch <= '9') || ch == '.')) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                return true;
            }
        }
    }
    for (bytes i = 0u; i + 11u < h.len; i++) {
        if (memcmp(h.data + i, ".framework/", 11u) == 0) {
            return true;
        }
    }
    return false;
}

static fn VexEmit_dynamicExternType(readonly VexEmitCtx *ctx, FILE *out, VexStr ty, bool isSlice)
{
    if (!isSlice && (VexStr_equalsC(ty, "string") || VexStr_equalsC(ty, "str"))) {
        fputs("const char *", out);
        return;
    }
    if (!isSlice && (ty.len == 0u || VexStr_equalsC(ty, "fn") || VexStr_equalsC(ty, "void"))) {
        fputs("void", out);
        return;
    }
    VexEmit_typeSpec(ctx, out, ty, isSlice);
}

static fn VexEmit_emitDynamicExternWrappers(readonly VexEmitCtx *ctx, FILE *cf, readonly VexFile *f)
{
    VexStr emitted[128];
    bytes emittedCount = 0u;
    for (bytes ei = 0u; ei < (*f).externCount; ei++) {
        VexStr hdr = (*f).externs[ei].header;
        if (!VexEmit_isDynamicLibHeader(hdr)) {
            continue;
        }
        for (bytes j = 0u; j < (*f).externs[ei].fnCount; j++) {
            readonly VexExternFn *ef = &(*f).externs[ei].fns[j];
            bool dup = false;
            for (bytes k = 0u; k < emittedCount; k++) {
                if (VexStr_equals(emitted[k], (*ef).name)) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                continue;
            }
            if (emittedCount < 128u) {
                emitted[emittedCount] = (*ef).name;
                emittedCount = emittedCount + 1u;
            }
            bool isVoid = !(*ef).returnIsSlice &&
                          ((*ef).returnType.len == 0u ||
                           VexStr_equalsC((*ef).returnType, "fn") ||
                           VexStr_equalsC((*ef).returnType, "void"));
            bool isStrRet = !(*ef).returnIsSlice &&
                            (VexStr_equalsC((*ef).returnType, "string") ||
                             VexStr_equalsC((*ef).returnType, "str"));
            bool isVariadicOpen = VexStr_equalsC((*ef).name, "open") && (*ef).paramCount == 3u;
            bool isVariadicFcntl = VexStr_equalsC((*ef).name, "fcntl") && (*ef).paramCount == 3u;
            fputs("[[maybe_unused]] static ", cf);
            VexEmit_dynamicExternType(ctx, cf, (*ef).returnType, (*ef).returnIsSlice);
            fprintf(cf, " _vex_dyn_%.*s(", (i32) (*ef).name.len, (*ef).name.data);
            if ((*ef).paramCount == 0u) {
                fputs("void", cf);
            } else {
                for (bytes p = 0u; p < (*ef).paramCount; p++) {
                    if (p > 0u) {
                        fputs(", ", cf);
                    }
                    if ((*ef).params[p].isFnParam) {
                        VexEmit_typeCtx(ctx, cf, (*ef).params[p].fnReturnType);
                        fprintf(cf, " (*_p%zu)(", p);
                        if ((*ef).params[p].fnParamCount == 0u) {
                            fputs("void", cf);
                        } else {
                            for (bytes fp = 0u; fp < (*ef).params[p].fnParamCount; fp++) {
                                if (fp > 0u) {
                                    fputs(", ", cf);
                                }
                                VexEmit_typeCtx(ctx, cf, (*ef).params[p].fnParamTypes[fp]);
                            }
                        }
                        fputc(')', cf);
                    } else {
                        VexEmit_dynamicExternType(ctx, cf, (*ef).params[p].typeName, (*ef).params[p].isSlice);
                        fprintf(cf, " _p%zu", p);
                    }
                }
            }
            fputs(")\n{\n", cf);
            fprintf(cf, "    static void *_vex_sym = nullptr;\n");
            fprintf(cf, "    if (_vex_sym == nullptr) { _vex_sym = vex_dyn_resolve(\"%.*s\", \"%.*s\"); }\n",
                    (i32) hdr.len, hdr.data,
                    (i32) (*ef).name.len, (*ef).name.data);
            if (isVoid) {
                fputs("    if (_vex_sym == nullptr) { return; }\n    ", cf);
            } else if (isStrRet) {
                fputs("    if (_vex_sym == nullptr) { return nullptr; }\n    return ", cf);
            } else if (!(*ef).returnIsSlice && VexStr_equalsC((*ef).returnType, "bool")) {
                fputs("    if (_vex_sym == nullptr) { return false; }\n    return ", cf);
            } else {
                fputs("    if (_vex_sym == nullptr) { return (", cf);
                VexEmit_dynamicExternType(ctx, cf, (*ef).returnType, (*ef).returnIsSlice);
                fputs("){0}; }\n    return ", cf);
            }
            fputs("((", cf);
            VexEmit_dynamicExternType(ctx, cf, (*ef).returnType, (*ef).returnIsSlice);
            fputs(" (*)(", cf);
            if (isVariadicOpen) {
                fputs("const char *, i32, ...", cf);
            } else if (isVariadicFcntl) {
                fputs("i32, i32, ...", cf);
            } else if ((*ef).paramCount == 0u) {
                fputs("void", cf);
            } else {
                for (bytes p = 0u; p < (*ef).paramCount; p++) {
                    if (p > 0u) {
                        fputs(", ", cf);
                    }
                    if ((*ef).params[p].isFnParam) {
                        VexEmit_typeCtx(ctx, cf, (*ef).params[p].fnReturnType);
                        fputs(" (*)(", cf);
                        if ((*ef).params[p].fnParamCount == 0u) {
                            fputs("void", cf);
                        } else {
                            for (bytes fp = 0u; fp < (*ef).params[p].fnParamCount; fp++) {
                                if (fp > 0u) {
                                    fputs(", ", cf);
                                }
                                VexEmit_typeCtx(ctx, cf, (*ef).params[p].fnParamTypes[fp]);
                            }
                        }
                        fputc(')', cf);
                    } else {
                        VexEmit_dynamicExternType(ctx, cf, (*ef).params[p].typeName, (*ef).params[p].isSlice);
                    }
                }
            }
            fputs(")) _vex_sym)(", cf);
            for (bytes p = 0u; p < (*ef).paramCount; p++) {
                if (p > 0u) {
                    fputs(", ", cf);
                }
                fprintf(cf, "_p%zu", p);
            }
            fputs(");\n}\n\n", cf);
        }
    }
}

static bool VexEmit_oneFile(readonly VexOverseer *ov, readonly VexMirProgram *mir,
                            VexCompilerArena *arena, readonly VexFile *files,
                            bytes fileCount, bytes fileIdx, string outDir,
                            const VexGenericInst *insts, bytes instCount, bool isDebug)
{
    readonly VexFile *f = &files[fileIdx];
    if ((*f).isFromVexc) {
        return true;
    }
    char hPath[512];
    char cPath[512];
    int hLen = snprintf(hPath, sizeof(hPath), "%s/vex_gen_%.*s.h",
                        outDir, (i32) (*f).className.len, (*f).className.data);
    int cLen = snprintf(cPath, sizeof(cPath), "%s/vex_gen_%.*s.c",
                        outDir, (i32) (*f).className.len, (*f).className.data);
    if (hLen < 0 || (bytes) hLen >= sizeof(hPath) || cLen < 0 || (bytes) cLen >= sizeof(cPath)) {
        vex_err_emit_output_path_exceeds_buffer_limit(VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
        return false;
    }

    FILE *hf = fopen(hPath, "w");
    if (!hf) {
        vex_err_emit_cannot_open_writing(hPath);
        return false;
    }

    fprintf(hf, "#ifndef VEX_GEN_%.*s_H\n#define VEX_GEN_%.*s_H\n\n",
            (i32) (*f).className.len, (*f).className.data,
            (i32) (*f).className.len, (*f).className.data);
    fputs("#include \"vex_runtime.h\"\n", hf);
    fputs("#include \"vex_gpu_shaders.h\"\n", hf);
    for (bytes i = 0u; i < (*f).importCount; i++) {
        if (VexStr_equalsC((*f).imports[i].className, "ObjC")) {
            fputs("#include \"vex_objc.h\"\n", hf);
            break;
        }
    }
    fputs("_Static_assert(VEX_RUNTIME_ABI == 3, \"vex runtime ABI mismatch\");\n", hf);
    VexEmit_emitVarUtfTypedefs(hf, f);
    if ((*f).genericParamCount == 0u && (*f).hasStruct && !VexEmit_isValueClass(f)) {
        fprintf(hf, "#ifndef VEX_HANDLE_%.*s_DEFINED\n#define VEX_HANDLE_%.*s_DEFINED\n",
                (i32) (*f).className.len, (*f).className.data,
                (i32) (*f).className.len, (*f).className.data);
        fprintf(hf, "typedef struct %.*sData %.*sData;\n",
                (i32) (*f).className.len, (*f).className.data,
                (i32) (*f).className.len, (*f).className.data);
        fprintf(hf, "typedef struct %.*s {\n    u64 id;\n    %.*sData *ptr;\n} %.*s;\n",
                (i32) (*f).className.len, (*f).className.data,
                (i32) (*f).className.len, (*f).className.data,
                (i32) (*f).className.len, (*f).className.data);
        fprintf(hf, "_Static_assert(sizeof(%.*s) == 16u, \"16-byte handle required\");\n",
                (i32) (*f).className.len, (*f).className.data);
        fprintf(hf, "typedef struct VexSlice_%.*s {\n    %.*s *ptr;\n    bytes len;\n} VexSlice_%.*s;\n",
                (i32) (*f).className.len, (*f).className.data,
                (i32) (*f).className.len, (*f).className.data,
                (i32) (*f).className.len, (*f).className.data);
        fprintf(hf, "VEX_SLICE_COPY_HELPER(%.*s, VexSlice_%.*s)\n",
                (i32) (*f).className.len, (*f).className.data,
                (i32) (*f).className.len, (*f).className.data);
        fputs("#endif\n", hf);
    }

    for (bytes i = 0u; i < (*f).externCount; i++) {
        if ((*f).externs[i].header.len > 0u && !VexEmit_isSafeExternHeader((*f).externs[i].header)) {
            vex_err_ffi_001_unsafe_extern_header(VexStr_fromParts((*f).externs[i].header.data, (bytes)((i32) (*f).externs[i].header.len)));
            fclose(hf);
            return false;
        }
    }

    for (bytes i = 0u; i < (*f).importCount; i++) {
        readonly VexImport *imp = &(*f).imports[i];
        if ((*imp).isExtern) {
            if ((*imp).isVexc) {
                readonly VexFile *ic = vex_overseer_find_class(ov, (*imp).externAlias);
                if (!ic && (*imp).resolvedClassName.len > 0u) {
                    ic = vex_overseer_find_class(ov, (*imp).resolvedClassName);
                }
                if (ic) {
                    VexStr incName = (*ic).vexcSymbolPrefix.len > 0u ? (*ic).vexcSymbolPrefix : (*ic).className;
                    fprintf(hf, "#include \"vex_gen_%.*s.h\"\n",
                            (i32) incName.len, incName.data);
                }
            } else if ((*imp).path.len >= 2u &&
                       (((*imp).path.data[(*imp).path.len - 2u] == '.' && (*imp).path.data[(*imp).path.len - 1u] == 'h') ||
                        ((*imp).path.len >= 4u && memcmp((*imp).path.data + (*imp).path.len - 4u, ".hpp", 4u) == 0))) {
                if (!VexEmit_isSafeExternHeader((*imp).path)) {
                    vex_err_ffi_001_unsafe_extern_header(VexStr_fromParts((*imp).path.data, (bytes)((i32) (*imp).path.len)));
                    fclose(hf);
                    return false;
                }
                fprintf(hf, "#include <%.*s>\n",
                        (i32) (*imp).path.len, (*imp).path.data);
            }
            continue;
        }
        if (VexEmit_isBuiltinIntrinsicClass((*imp).className)) {
            continue;
        }
        VexStr incName = (*imp).className;
        readonly VexFile *ic = vex_overseer_find_class(ov, incName);
        if (!ic) {
            continue;
        }
        incName = (*ic).vexcSymbolPrefix.len > 0u ? (*ic).vexcSymbolPrefix : (*ic).className;
        fprintf(hf, "#include \"vex_gen_%.*s.h\"\n",
                (i32) incName.len, incName.data);
    }
    readonly VexFile *impWalk = f;
    for (bytes depth = 0u; impWalk && depth < 32u; depth++) {
        for (bytes ii = 0u; ii < (*impWalk).implEntryCount; ii++) {
            readonly VexFile *oc = vex_overseer_find_class(ov, (*impWalk).implEntries[ii].ownerClass);
            if (oc && oc != f) {
                VexStr incName = (*oc).vexcSymbolPrefix.len > 0u ? (*oc).vexcSymbolPrefix : (*oc).className;
                fprintf(hf, "#include \"vex_gen_%.*s.h\"\n",
                        (i32) incName.len, incName.data);
            }
        }
        if ((*impWalk).parentName.len == 0u) {
            break;
        }
        impWalk = vex_overseer_find_class(ov, (*impWalk).parentName);
    }
    bool hasCoexistField = false;
    for (bytes fi = 0u; fi < (*f).fieldCount; fi++) {
        if (VexEmit_isCoexistType((*f).fields[fi].typeName)) {
            hasCoexistField = true;
            break;
        }
    }
    if (!(*f).isPrimitive) {
        for (bytes k = 0u; k < fileCount; k++) {
            bool isPrimRegistry = files[k].primitiveDeclCount > 0u && files[k].modVarCount > 0u;
            if (((files[k].isPrimitive && files[k].primitiveFieldCount > 0u) || isPrimRegistry) &&
                !VexStr_equals(files[k].className, (*f).className)) {
                if (VexStr_equalsC(files[k].className, "Coexist") && !hasCoexistField) {
                    continue;
                }
                fprintf(hf, "#include \"vex_gen_%.*s.h\"\n",
                        (i32) files[k].className.len, files[k].className.data);
            }
        }
    } else {
        for (bytes fi = 0u; fi < (*f).fieldCount; fi++) {
            readonly VexFile *fCls = vex_overseer_find_class(ov, (*f).fields[fi].typeName);
            if (!fCls || !(*fCls).isPrimitive || VexStr_equals((*fCls).className, (*f).className)) {
                continue;
            }
            bool already = false;
            for (bytes prev = 0u; prev < fi; prev++) {
                readonly VexFile *pCls = vex_overseer_find_class(ov, (*f).fields[prev].typeName);
                if (pCls && VexStr_equals((*pCls).className, (*fCls).className)) {
                    already = true;
                    break;
                }
            }
            if (!already) {
                fprintf(hf, "#include \"vex_gen_%.*s.h\"\n",
                        (i32) (*fCls).className.len, (*fCls).className.data);
            }
        }
    }
    for (bytes i = 0u; i < (*f).nestedClassCount; i++) {
        fprintf(hf, "#include \"vex_gen_%.*s.h\"\n",
                (i32) (*f).nestedClasses[i].className.len, (*f).nestedClasses[i].className.data);
    }
    for (bytes k = 0u; k < fileCount; k++) {
        if (!files[k].isScalar || VexStr_equals(files[k].className, (*f).className)) {
            continue;
        }
        bool referenced = false;
        for (bytes i = 0u; i < (*f).fieldCount && !referenced; i++) {
            if (VexStr_equals((*f).fields[i].typeName, files[k].className)) {
                referenced = true;
            }
        }
        for (bytes m = 0u; m < (*f).methodCount && !referenced; m++) {
            if (VexStr_equals((*f).methods[m].returnType, files[k].className)) {
                referenced = true;
            }
            for (bytes p = 0u; p < (*f).methods[m].paramCount && !referenced; p++) {
                if (VexStr_equals((*f).methods[m].params[p].typeName, files[k].className)) {
                    referenced = true;
                }
            }
        }
        if (referenced) {
            fprintf(hf, "#include \"vex_gen_%.*s.h\"\n",
                    (i32) files[k].className.len, files[k].className.data);
        }
    }
    if ((*f).parentName.len > 0u) {
        bool already = false;
        for (bytes i = 0u; i < (*f).importCount; i++) {
            if (VexStr_equals((*f).imports[i].className, (*f).parentName)) {
                already = true;
            }
        }
        if (!already) {
            fprintf(hf, "#include \"vex_gen_%.*s.h\"\n", (i32) (*f).parentName.len, (*f).parentName.data);
        }
    }
    if (VexStr_equalsC((*f).className, "Coexist")) {
        for (bytes i = 0u; i < instCount; i++) {
            if (VexStr_equals(insts[i].className, (*f).className)) {
                fprintf(hf, "typedef struct %.*s %.*s;\n",
                        (i32) insts[i].mangledName.len, insts[i].mangledName.data,
                        (i32) insts[i].mangledName.len, insts[i].mangledName.data);
            }
        }
    }
    if ((*f).genericParamCount > 0u) {
        for (bytes i = 0u; i < instCount; i++) {
            if (!VexStr_equals(insts[i].className, (*f).className)) {
                continue;
            }
            for (bytes a = 0u; a < insts[i].typeArgCount; a++) {
                VexStr targ = insts[i].typeArgs[a];
                VexStr baseTarg = targ;
                for (bytes ci = 0u; ci < targ.len; ci++) {
                    if (targ.data[ci] == '_') {
                        baseTarg.len = ci;
                        break;
                    }
                }
                if (VexStr_equals(baseTarg, (*f).className)) {
                    continue;
                }
                readonly VexFile *targCls = nullptr;
                for (bytes fc = 0u; fc < fileCount; fc++) {
                    if (VexStr_equals(files[fc].className, baseTarg)) {
                        targCls = &files[fc];
                        break;
                    }
                }
                if (!targCls) {
                    continue;
                }
                bool already = false;
                for (bytes k = 0u; k < (*f).importCount; k++) {
                    if (VexStr_equals((*f).imports[k].className, baseTarg)) {
                        already = true;
                        break;
                    }
                }
                if (!already) {
                    if ((*targCls).hasStruct && !VexEmit_isValueClass(targCls)) {
                        VexStr hName = (*targCls).genericParamCount > 0u ? targ : baseTarg;
                        fprintf(hf, "#ifndef VEX_HANDLE_%.*s_DEFINED\n#define VEX_HANDLE_%.*s_DEFINED\n",
                                (i32) hName.len, hName.data,
                                (i32) hName.len, hName.data);
                        fprintf(hf, "typedef struct %.*sData %.*sData;\n",
                                (i32) hName.len, hName.data,
                                (i32) hName.len, hName.data);
                        fprintf(hf, "typedef struct %.*s {\n    u64 id;\n    %.*sData *ptr;\n} %.*s;\n",
                                (i32) hName.len, hName.data,
                                (i32) hName.len, hName.data,
                                (i32) hName.len, hName.data);
                        fprintf(hf, "_Static_assert(sizeof(%.*s) == 16u, \"16-byte handle required\");\n",
                                (i32) hName.len, hName.data);
                        fprintf(hf, "typedef struct VexSlice_%.*s {\n    %.*s *ptr;\n    bytes len;\n} VexSlice_%.*s;\n",
                                (i32) hName.len, hName.data,
                                (i32) hName.len, hName.data,
                                (i32) hName.len, hName.data);
                        fprintf(hf, "VEX_SLICE_COPY_HELPER(%.*s, VexSlice_%.*s)\n",
                                (i32) hName.len, hName.data,
                                (i32) hName.len, hName.data);
                        fputs("#endif\n", hf);
                    } else {
                        fprintf(hf, "#include \"vex_gen_%.*s.h\"\n", (i32) baseTarg.len, baseTarg.data);
                    }
                }
            }
        }
    }
    for (bytes mi = 0u; mi < (*f).methodCount; mi++) {
        readonly VexMethod *mm = &(*f).methods[mi];
        if ((*mm).isPrivate || (*mm).isIntrinsic || (*mm).isExtern) {
            continue;
        }
        readonly VexFile *retDep = vex_overseer_find_class(ov, (*mm).returnType);
        if (retDep && retDep != f && VexEmit_isValueClass(retDep) &&
            !VexEmit_isBuiltinIntrinsicClass((*retDep).className)) {
            fprintf(hf, "#include \"vex_gen_%.*s.h\"\n",
                    (i32) (*retDep).className.len, (*retDep).className.data);
        }
        for (bytes pi = 0u; pi < (*mm).paramCount; pi++) {
            if ((*mm).params[pi].isSelf) {
                continue;
            }
            readonly VexFile *pDep = vex_overseer_find_class(ov, (*mm).params[pi].typeName);
            if (pDep && pDep != f && VexEmit_isValueClass(pDep) &&
                !VexEmit_isBuiltinIntrinsicClass((*pDep).className)) {
                fprintf(hf, "#include \"vex_gen_%.*s.h\"\n",
                        (i32) (*pDep).className.len, (*pDep).className.data);
            }
        }
    }
    fputc('\n', hf);

    for (bytes i = 0u; i < (*f).enumCount; i++) {
        readonly VexEnumDecl *ed = &(*f).enums[i];
        bool collideWithStruct = (*f).hasStruct && VexStr_equals((*ed).name, (*f).className);
        if (collideWithStruct) {
            fputs("enum : u32 {\n", hf);
        } else {
            fprintf(hf, "typedef enum %.*s : u32 {\n", (i32) (*ed).name.len, (*ed).name.data);
        }
        for (bytes v = 0u; v < (*ed).variantCount; v++) {
            u32 eh = 2166136261u;
            for (bytes c = 0u; c < (*ed).name.len; c++) {
                eh = (eh ^ (u32) (u8) (*ed).name.data[c]) * 16777619u;
            }
            eh = (eh ^ (u32) '.') * 16777619u;
            for (bytes c = 0u; c < (*ed).variants[v].len; c++) {
                eh = (eh ^ (u32) (u8) (*ed).variants[v].data[c]) * 16777619u;
            }
            if (eh == 0u) {
                eh = 1u;
            }
            fprintf(hf, "    %.*s_%.*s = 0x%08Xu%s\n",
                    (i32) (*ed).name.len, (*ed).name.data,
                    (i32) (*ed).variants[v].len, (*ed).variants[v].data,
                    eh,
                    (v + 1u < (*ed).variantCount) ? "," : "");
        }
        if (collideWithStruct) {
            fputs("};\n\n", hf);
            fprintf(hf, "static inline str %.*s_name(u32 v)\n{\n    switch (v) {\n",
                    (i32) (*ed).name.len, (*ed).name.data);
        } else {
            fprintf(hf, "} %.*s;\n\n", (i32) (*ed).name.len, (*ed).name.data);
            fprintf(hf, "static inline str %.*s_name(%.*s v)\n{\n    switch (v) {\n",
                    (i32) (*ed).name.len, (*ed).name.data,
                    (i32) (*ed).name.len, (*ed).name.data);
        }
        for (bytes v = 0u; v < (*ed).variantCount; v++) {
            fprintf(hf, "        case %.*s_%.*s: return VEX_STR_LIT(\"%.*s\");\n",
                    (i32) (*ed).name.len, (*ed).name.data,
                    (i32) (*ed).variants[v].len, (*ed).variants[v].data,
                    (i32) (*ed).variants[v].len, (*ed).variants[v].data);
        }
        fputs("        default: return VEX_STR_LIT(\"?\");\n    }\n}\n\n", hf);
        if (!collideWithStruct) {
            fprintf(hf, "[[maybe_unused]] static const VexType %.*s_TYPE = { %lluULL, VEX_STR_INIT(\"%.*s\"), sizeof(%.*s), false, false, nullptr };\n\n",
                    (i32) (*ed).name.len, (*ed).name.data,
                    (unsigned long long) VexEmit_typeId64((*ed).name),
                    (i32) (*ed).name.len, (*ed).name.data,
                    (i32) (*ed).name.len, (*ed).name.data);
        }
    }

    for (bytes i = 0u; i < (*f).paramDeclCount; i++) {
        readonly VexParamDecl *pd = &(*f).paramDecls[i];
        fprintf(hf, "typedef struct %.*s_%.*s {\n    u64 tag;\n    union {\n        u8 _vex_empty;\n",
                (i32) (*f).className.len, (*f).className.data,
                (i32) (*pd).name.len, (*pd).name.data);
        for (bytes vi = 0u; vi < (*pd).variantCount; vi++) {
            readonly VexParamVariant *pv = &(*pd).variants[vi];
            if ((*pv).hasPayload) {
                fputs("        ", hf);
                VexEmit_typeSpec(nullptr, hf, (*pv).payloadType, (*pv).payloadIsSlice);
                fprintf(hf, " %.*s_%.*s;\n",
                        (i32) (*pv).name.len, (*pv).name.data,
                        (i32) (*pv).payloadField.len, (*pv).payloadField.data);
            }
        }
        fprintf(hf, "    } payload;\n} %.*s_%.*s;\n\n",
                (i32) (*f).className.len, (*f).className.data,
                (i32) (*pd).name.len, (*pd).name.data);
    }

    for (bytes i = 0u; i < (*f).annotationCount; i++) {
        readonly VexAnnotationItem *an = &(*f).annotations[i];
        fprintf(hf, "typedef struct %.*s_Annotation_%.*s {\n",
                (i32) (*f).className.len, (*f).className.data,
                (i32) (*an).name.len, (*an).name.data);
        if ((*an).paramCount == 0u) {
            fputs("    u8 present;\n", hf);
        } else {
            for (bytes p = 0u; p < (*an).paramCount; p++) {
                fputs("    ", hf);
                VexEmit_typeCtx(nullptr, hf, (*an).params[p].typeName);
                fprintf(hf, " %.*s;\n", (i32) (*an).params[p].name.len, (*an).params[p].name.data);
            }
        }
        fprintf(hf, "} %.*s_Annotation_%.*s;\n\n",
                (i32) (*f).className.len, (*f).className.data,
                (i32) (*an).name.len, (*an).name.data);
    }

    VexEmitCtx ctx;
    memset(&ctx, 0, sizeof(VexEmitCtx));
    ctx.overseer = ov;
    ctx.arena = arena;
    ctx.files = files;
    ctx.fileCount = fileCount;
    ctx.cur = f;
    ctx.insts = insts;
    ctx.instCount = instCount;
    ctx.mir = mir;
    ctx.isDebug = isDebug;

    if ((*f).genericParamCount > 0u) {
        ctx.substParams = nullptr;
        ctx.substArgs = nullptr;
        ctx.substCount = 0u;
        ctx.substArgCount = 0u;
        ctx.activeMangledClass = (*f).className;
        for (bytes m = 0u; m < (*f).methodCount; m++) {
            if ((*f).methods[m].isPrivate || (*f).methods[m].isIntrinsic || (*f).methods[m].isExtern ||
                (*f).methods[m].isAbstract || !vex_overseer_is_method_live(ov, fileIdx, m) ||
                VexEmit_methodUsesGenericParam(f, &(*f).methods[m])) {
                continue;
            }
            VexEmit_methodSigCtx(&ctx, hf, (*f).className, &(*f).methods[m]);
            fputs(";\n", hf);
        }
        for (bytes gi = 0u; gi < instCount; gi++) {
            if (!VexStr_equals(insts[gi].className, (*f).className)) {
                continue;
            }
            ctx.substParams = (*f).genericParams;
            ctx.substArgs = insts[gi].typeArgs;
            ctx.substCount = (*f).genericParamCount < insts[gi].typeArgCount
                                 ? (*f).genericParamCount : insts[gi].typeArgCount;
            ctx.substArgCount = insts[gi].typeArgCount;
            ctx.activeMangledClass = insts[gi].mangledName;
            if ((*f).hasStruct) {
                VexEmit_emitStructAndAccessors(&ctx, hf, f, insts[gi].mangledName);
            } else if (VexEmit_isStatelessAbstract(f)) {
                VexEmit_emitAbstractVTableAndHandle(&ctx, hf, f, insts[gi].mangledName);
            }
            for (bytes m = 0u; m < (*f).methodCount; m++) {
                if ((*f).methods[m].isPrivate || (*f).methods[m].isIntrinsic || (*f).methods[m].isExtern ||
                    (*f).methods[m].isAbstract || !VexEmit_methodUsesGenericParam(f, &(*f).methods[m])) {
                    continue;
                }
                VexEmit_methodSigCtx(&ctx, hf, insts[gi].mangledName, &(*f).methods[m]);
                fputs(";\n", hf);
            }
            if ((*f).hasStruct) {
                VexEmit_emitAbstractBridges(&ctx, hf, f, insts[gi].mangledName);
            }
            fputc('\n', hf);
        }
        fputs("\n#endif\n", hf);
        fclose(hf);

        FILE *cf = fopen(cPath, "w");
        if (!cf) {
            vex_err_emit_cannot_open_writing(cPath);
            return false;
        }
        for (bytes i = 0u; i < instCount; i++) {
            if (!VexStr_equals(insts[i].className, (*f).className)) {
                continue;
            }
            for (bytes a = 0u; a < insts[i].typeArgCount; a++) {
                VexStr targ = insts[i].typeArgs[a];
                VexStr baseTarg = targ;
                for (bytes ci = 0u; ci < targ.len; ci++) {
                    if (targ.data[ci] == '_') {
                        baseTarg.len = ci;
                        break;
                    }
                }
                if (VexStr_equals(baseTarg, (*f).className)) {
                    continue;
                }
                for (bytes fc = 0u; fc < fileCount; fc++) {
                    if (VexStr_equals(files[fc].className, baseTarg) &&
                        files[fc].genericParamCount == 0u && files[fc].hasStruct && !VexEmit_isValueClass(&files[fc])) {
                        fprintf(cf, "#include \"vex_gen_%.*s.h\"\n", (i32) baseTarg.len, baseTarg.data);
                        break;
                    }
                }
            }
        }
        fprintf(cf, "#include \"vex_gen_%.*s.h\"\n", (i32) (*f).className.len, (*f).className.data);
        for (bytes si = 0u; si < fileCount; si++) {
            if (si != fileIdx && (*f).filename && files[si].filename &&
                strcmp((*f).filename, files[si].filename) == 0 &&
                !VexEmit_isBuiltinIntrinsicClass(files[si].className)) {
                fprintf(cf, "#include \"vex_gen_%.*s.h\"\n",
                        (i32) files[si].className.len, files[si].className.data);
            }
        }
        for (bytes ei = 0u; ei < (*f).externCount; ei++) {
            if ((*f).externs[ei].header.len > 0u && !VexEmit_isDynamicLibHeader((*f).externs[ei].header)) {
                fprintf(cf, "#include \"%.*s\"\n",
                        (i32) (*f).externs[ei].header.len, (*f).externs[ei].header.data);
            }
        }
        fputc('\n', cf);
        ctx.out = cf;
        VexEmit_emitDynamicExternWrappers(&ctx, cf, f);
        ctx.substParams = nullptr;
        ctx.substArgs = nullptr;
        ctx.substCount = 0u;
        ctx.substArgCount = 0u;
        ctx.activeMangledClass = (*f).className;
        for (bytes m = 0u; m < (*f).methodCount; m++) {
            if (VexEmit_methodUsesGenericParam(f, &(*f).methods[m])) {
                continue;
            }
            if (!(*f).methods[m].isIntrinsic && !(*f).methods[m].isExtern &&
                vex_overseer_is_method_live(ov, fileIdx, m)) {
                VexEmit_hoistStmtLambdas(&ctx, (*f).methods[m].body, (*f).methods[m].bodyCount);
            }
        }
        for (bytes m = 0u; m < (*f).methodCount; m++) {
            if (VexEmit_methodUsesGenericParam(f, &(*f).methods[m])) {
                continue;
            }
            if (!(*f).methods[m].isPrivate || (*f).methods[m].isIntrinsic || (*f).methods[m].isExtern ||
                !vex_overseer_is_method_live(ov, fileIdx, m)) {
                continue;
            }
            VexEmit_methodSigCtx(&ctx, cf, (*f).className, &(*f).methods[m]);
            fputs(";\n", cf);
        }
        for (bytes m = 0u; m < (*f).methodCount; m++) {
            if (VexEmit_methodUsesGenericParam(f, &(*f).methods[m])) {
                continue;
            }
            if (!vex_overseer_is_method_live(ov, fileIdx, m)) {
                continue;
            }
            VexEmit_emitMethodBody(&ctx, cf, f, (*f).className, &(*f).methods[m], false);
        }
        for (bytes gi = 0u; gi < instCount; gi++) {
            if (!VexStr_equals(insts[gi].className, (*f).className)) {
                continue;
            }
            ctx.substParams = (*f).genericParams;
            ctx.substArgs = insts[gi].typeArgs;
            ctx.substCount = (*f).genericParamCount < insts[gi].typeArgCount
                                 ? (*f).genericParamCount : insts[gi].typeArgCount;
            ctx.substArgCount = insts[gi].typeArgCount;
            ctx.activeMangledClass = insts[gi].mangledName;
            for (bytes m = 0u; m < (*f).methodCount; m++) {
                if (!VexEmit_methodUsesGenericParam(f, &(*f).methods[m])) {
                    continue;
                }
                if (!(*f).methods[m].isIntrinsic && !(*f).methods[m].isExtern &&
                    (!(*f).methods[m].isPrivate || vex_overseer_is_method_live(ov, fileIdx, m))) {
                    VexEmit_hoistStmtLambdas(&ctx, (*f).methods[m].body, (*f).methods[m].bodyCount);
                }
            }
            for (bytes m = 0u; m < (*f).methodCount; m++) {
                if (!VexEmit_methodUsesGenericParam(f, &(*f).methods[m])) {
                    continue;
                }
                if (!(*f).methods[m].isPrivate || (*f).methods[m].isIntrinsic || (*f).methods[m].isExtern ||
                    !vex_overseer_is_method_live(ov, fileIdx, m)) {
                    continue;
                }
                VexEmit_methodSigCtx(&ctx, cf, insts[gi].mangledName, &(*f).methods[m]);
                fputs(";\n", cf);
            }
            for (bytes m = 0u; m < (*f).methodCount; m++) {
                if (!VexEmit_methodUsesGenericParam(f, &(*f).methods[m])) {
                    continue;
                }
                if ((*f).methods[m].isPrivate && !vex_overseer_is_method_live(ov, fileIdx, m)) {
                    continue;
                }
                VexEmit_emitMethodBody(&ctx, cf, f, insts[gi].mangledName, &(*f).methods[m], false);
            }
        }
        fclose(cf);
        return !ctx.hadError;
    }

    if ((*f).hasStruct) {
        VexEmit_emitStructAndAccessors(&ctx, hf, f, (*f).className);
    } else if (VexEmit_isStatelessAbstract(f)) {
        VexEmit_emitAbstractVTableAndHandle(&ctx, hf, f, (*f).className);
    }
    bool needsCoexistInHeader = false;
    for (bytes mi = 0u; mi < (*f).methodCount && !needsCoexistInHeader; mi++) {
        if (VexEmit_isCoexistType((*f).methods[mi].returnType)) {
            needsCoexistInHeader = true;
            break;
        }
        for (bytes pi = 0u; pi < (*f).methods[mi].paramCount; pi++) {
            if (VexEmit_isCoexistType((*f).methods[mi].params[pi].typeName)) {
                needsCoexistInHeader = true;
                break;
            }
        }
    }
    for (bytes mv = 0u; mv < (*f).modVarCount && !needsCoexistInHeader; mv++) {
        if (VexEmit_isCoexistType((*f).modVars[mv].typeName)) {
            needsCoexistInHeader = true;
        }
    }
    if (!(*f).isPrimitive && !hasCoexistField && needsCoexistInHeader) {
        for (bytes k = 0u; k < fileCount; k++) {
            if (VexStr_equalsC(files[k].className, "Coexist")) {
                fputs("#include \"vex_gen_Coexist.h\"\n\n", hf);
                break;
            }
        }
    }

    FILE *prevOut = ctx.out;
    bool savedDebug = ctx.isDebug;
    ctx.out = hf;
    ctx.isDebug = false;
    ctx.inConstInit = true;
    bool emittedConst = false;
    for (bytes i = 0u; i < (*f).modVarCount; i++) {
        readonly VexModuleVar *mv = &(*f).modVars[i];
        if ((*mv).isIntrinsic || !(*mv).isFinal || (*mv).isAtomic || (*mv).isSlice ||
            (*mv).arrayLen.len > 0u || !VexEmit_isHeaderConstExpr((*mv).init)) {
            continue;
        }
        fputs("[[maybe_unused]] static const ", hf);
        VexEmit_typeSpec(&ctx, hf, (*mv).typeName, false);
        fprintf(hf, " %.*s_%.*s = ",
                (i32) (*f).className.len, (*f).className.data,
                (i32) (*mv).name.len, (*mv).name.data);
        if (VexStr_equalsC((*mv).typeName, "color") && (*(*mv).init).kind == VEX_EXPR_INT) {
            VexEmit_emitColorFromIntLit(hf, (*mv).init);
        } else if (VexStr_equalsC((*mv).typeName, "any") &&
                   ((*(*mv).init).kind == VEX_EXPR_INT || (*(*mv).init).kind == VEX_EXPR_NULL)) {
            fputs("{0}", hf);
        } else if (vex_prim_is_bits((*mv).typeName)) {
            VexEmit_emitBitCastExpr(&ctx, (*mv).typeName, (*mv).init);
        } else {
            VexEmit_expr(&ctx, (*mv).init);
        }
        fputs(";\n", hf);
        emittedConst = true;
    }
    if (emittedConst) {
        fputc('\n', hf);
    }
    ctx.inConstInit = false;
    ctx.isDebug = savedDebug;
    ctx.out = prevOut;

    for (bytes i = 0u; i < (*f).methodCount; i++) {
        readonly VexMethod *m = &(*f).methods[i];
        if ((*m).isPrivate || (*m).isIntrinsic || (*m).isExtern || (*m).isAbstract || !vex_overseer_is_method_live(ov, fileIdx, i)) {
            continue;
        }
        if (!(*m).isConstruct && ((*m).isGetter || (*m).isSetter)) {
            continue;
        }
        VexEmit_methodSigCtx(&ctx, hf, (*f).className, m);
        fputs(";\n", hf);
    }
    ctx.out = hf;
    for (bytes i = 0u; i < (*f).methodCount; i++) {
        readonly VexMethod *m = &(*f).methods[i];
        if ((*m).isPrivate || (*m).isIntrinsic || (*m).isExtern || (*m).isAbstract || (*m).isConstruct ||
            !vex_overseer_is_method_live(ov, fileIdx, i)) {
            continue;
        }
        if ((*m).isGetter || (*m).isSetter) {
            VexEmit_emitMethodBody(&ctx, hf, f, (*f).className, m, true);
        }
    }
    ctx.out = prevOut;

    if ((*f).parentName.len > 0u && (*f).hasStruct) {
        VexStr emittedInh[128];
        bytes emittedInhCount = 0u;
        readonly VexFile *anc = VexEmit_findClass(&ctx, (*f).parentName);
        for (bytes depth = 0u; anc && depth < 32u; depth++) {
            if ((*anc).hasStruct) {
                bytes ancIdx = (bytes) (anc - files);
                fputc('\n', hf);
                for (bytes i = 0u; i < (*anc).methodCount; i++) {
                    readonly VexMethod *pm = &(*anc).methods[i];
                    if ((*pm).isPrivate || (*pm).isConstruct || (*pm).isDeconstruct || (*pm).isIntrinsic ||
                        (*pm).isAbstract || (*pm).isInterface || !vex_overseer_is_method_live(ov, ancIdx, i)) {
                        continue;
                    }
                    if (VexEmit_classHasMethod(f, (*pm).name)) {
                        continue;
                    }
                    bool alreadyInh = false;
                    for (bytes ei = 0u; ei < emittedInhCount; ei++) {
                        if (VexStr_equals(emittedInh[ei], (*pm).name)) {
                            alreadyInh = true;
                            break;
                        }
                    }
                    if (alreadyInh) {
                        continue;
                    }
                    if (emittedInhCount < 128u) {
                        emittedInh[emittedInhCount] = (*pm).name;
                        emittedInhCount = emittedInhCount + 1u;
                    }

                    fputs("static inline ", hf);
                    VexEmit_typeSpec(&ctx, hf, (*pm).returnType, (*pm).returnIsSlice);
                    fprintf(hf, " %.*s_%.*s(",
                            (i32) (*f).className.len, (*f).className.data,
                            (i32) (*pm).name.len, (*pm).name.data);
                    if ((*pm).paramCount == 0u) {
                        fputs("void", hf);
                    } else {
                        for (bytes p = 0u; p < (*pm).paramCount; p++) {
                            if (p > 0u) {
                                fputs(", ", hf);
                            }
                            if ((*pm).params[p].isSelf) {
                                fprintf(hf, "%.*s self", (i32) (*f).className.len, (*f).className.data);
                            } else {
                                VexEmit_typeSpec(&ctx, hf, (*pm).params[p].typeName, (*pm).params[p].isSlice);
                                fprintf(hf, " %.*s", (i32) (*pm).params[p].name.len, (*pm).params[p].name.data);
                            }
                        }
                    }
                    fputs(")\n{\n    ", hf);
                    if ((*pm).returnType.len > 0u) {
                        fputs("return ", hf);
                    }
                    fprintf(hf, "%.*s_%.*s(",
                            (i32) (*anc).className.len, (*anc).className.data,
                            (i32) (*pm).name.len, (*pm).name.data);
                    for (bytes p = 0u; p < (*pm).paramCount; p++) {
                        if (p > 0u) {
                            fputs(", ", hf);
                        }
                        if ((*pm).params[p].isSelf) {
                            fprintf(hf, "(%.*s){ self.id, (%.*sData*) self.ptr }",
                                    (i32) (*anc).className.len, (*anc).className.data,
                                    (i32) (*anc).className.len, (*anc).className.data);
                        } else {
                            fprintf(hf, "%.*s", (i32) (*pm).params[p].name.len, (*pm).params[p].name.data);
                        }
                    }
                    fputs(");\n}\n\n", hf);
                }
            }
            if ((*anc).parentName.len == 0u) {
                break;
            }
            anc = VexEmit_findClass(&ctx, (*anc).parentName);
        }
    }

    if ((*f).hasStruct || VexEmit_isValueClass(f)) {
        VexStr emittedIfaces[64];
        bytes emittedCount = 0u;
        readonly VexFile *iw = f;
        for (bytes depth = 0u; iw && depth < 32u; depth++) {
            for (bytes ii = 0u; ii < (*iw).implEntryCount; ii++) {
                VexStr mname = (*iw).implEntries[ii].methodName;
                if (VexEmit_classHasMethod(f, mname)) {
                    continue;
                }
                bool dup = false;
                for (bytes s = 0u; s < emittedCount; s++) {
                    if (VexStr_equals(emittedIfaces[s], mname)) {
                        dup = true;
                        break;
                    }
                }
                if (dup || emittedCount >= 64u) {
                    continue;
                }
                readonly VexFile *ownerCls = nullptr;
                readonly VexMethod *im = vex_overseer_find_impl_method(ov, f, mname, &ownerCls);
                if (!im || !ownerCls) {
                    continue;
                }
                emittedIfaces[emittedCount] = mname;
                emittedCount = emittedCount + 1u;
                fputs("static inline ", hf);
                if ((*im).returnGenericArgCount > 0u) {
                    VexStr rBase = VexEmit_substType(&ctx, (*im).returnType);
                    readonly VexFile *rCls = VexEmit_findClass(&ctx, rBase);
                    if (rCls) {
                        rBase = (*rCls).className;
                    }
                    VexStr rSub[16];
                    bytes rn = (*im).returnGenericArgCount < 16u ? (*im).returnGenericArgCount : 16u;
                    for (bytes g = 0u; g < rn; g++) {
                        rSub[g] = VexEmit_substType(&ctx, (*im).returnGenericArgs[g]);
                    }
                    VexStr rmang = VexEmit_mangleGeneric(ctx.arena, rBase, rSub, rn);
                    VexEmit_typeSpec(&ctx, hf, rmang, (*im).returnIsSlice);
                } else {
                    VexEmit_typeSpec(&ctx, hf, (*im).returnType, (*im).returnIsSlice);
                }
                fprintf(hf, " %.*s_%.*s(",
                        (i32) (*f).className.len, (*f).className.data,
                        (i32) (*im).name.len, (*im).name.data);
                if ((*im).paramCount == 0u) {
                    fputs("void", hf);
                } else {
                    for (bytes p = 0u; p < (*im).paramCount; p++) {
                        if (p > 0u) {
                            fputs(", ", hf);
                        }
                        if ((*im).params[p].isSelf) {
                            if (VexEmit_isValueClass(f)) {
                                fprintf(hf, "%.*s *self", (i32) (*f).className.len, (*f).className.data);
                            } else {
                                fprintf(hf, "%.*s self", (i32) (*f).className.len, (*f).className.data);
                            }
                        } else {
                            VexEmit_typeSpec(&ctx, hf, (*im).params[p].typeName, (*im).params[p].isSlice);
                            fprintf(hf, " %.*s", (i32) (*im).params[p].name.len, (*im).params[p].name.data);
                        }
                    }
                }
                fputs(")\n{\n    ", hf);
                if ((*im).returnType.len > 0u) {
                    fputs("return ", hf);
                }
                fprintf(hf, "%.*s_%.*s(",
                        (i32) (*ownerCls).className.len, (*ownerCls).className.data,
                        (i32) (*im).name.len, (*im).name.data);
                for (bytes p = 0u; p < (*im).paramCount; p++) {
                    if (p > 0u) {
                        fputs(", ", hf);
                    }
                    if ((*im).params[p].isSelf) {
                        if (VexEmit_isValueClass(f)) {
                            fprintf(hf, "vex_any_box(&%.*s_CLASS, 0u, (void*) self)",
                                    (i32) (*f).className.len, (*f).className.data);
                        } else {
                            fprintf(hf, "vex_any_box(&%.*s_CLASS, self.id, self.ptr)",
                                    (i32) (*f).className.len, (*f).className.data);
                        }
                    } else {
                        fprintf(hf, "%.*s", (i32) (*im).params[p].name.len, (*im).params[p].name.data);
                    }
                }
                fputs(");\n}\n\n", hf);
            }
            if ((*iw).parentName.len == 0u) {
                break;
            }
            iw = vex_overseer_find_class(ov, (*iw).parentName);
        }
    }

    if ((*f).hasStruct) {
        VexEmit_emitAbstractBridges(&ctx, hf, f, (*f).className);
    }

    fputs("\n#endif\n", hf);
    fclose(hf);

    FILE *cf = fopen(cPath, "w");
    if (!cf) {
        vex_err_emit_cannot_open_writing(cPath);
        return false;
    }

    fprintf(cf, "#include \"vex_gen_%.*s.h\"\n", (i32) (*f).className.len, (*f).className.data);
    for (bytes si = 0u; si < fileCount; si++) {
        if (si != fileIdx && (*f).filename && files[si].filename &&
            strcmp((*f).filename, files[si].filename) == 0 &&
            !VexEmit_isBuiltinIntrinsicClass(files[si].className)) {
            fprintf(cf, "#include \"vex_gen_%.*s.h\"\n",
                    (i32) files[si].className.len, files[si].className.data);
        }
    }
    for (bytes ei = 0u; ei < (*f).externCount; ei++) {
        if ((*f).externs[ei].header.len > 0u && !VexEmit_isDynamicLibHeader((*f).externs[ei].header)) {
            fprintf(cf, "#include \"%.*s\"\n",
                    (i32) (*f).externs[ei].header.len, (*f).externs[ei].header.data);
        }
    }
    if (!VexStr_equalsC((*f).className, "Coexist")) {
        for (bytes k = 0u; k < fileCount; k++) {
            if (VexStr_equalsC(files[k].className, "Coexist")) {
                for (bytes ci = 0u; ci < instCount; ci++) {
                    if (!VexStr_equalsC(insts[ci].className, "Coexist")) {
                        continue;
                    }
                    for (bytes ca = 0u; ca < insts[ci].typeArgCount; ca++) {
                        VexStr targ = insts[ci].typeArgs[ca];
                        for (bytes fc = 0u; fc < fileCount; fc++) {
                            if (VexStr_equals(files[fc].className, targ) &&
                                files[fc].genericParamCount == 0u && files[fc].hasStruct && !VexEmit_isValueClass(&files[fc])) {
                                fprintf(cf, "#include \"vex_gen_%.*s.h\"\n", (i32) targ.len, targ.data);
                                break;
                            }
                        }
                    }
                }
                fputs("#include \"vex_gen_Coexist.h\"\n", cf);
                break;
            }
        }
    }
    fputc('\n', cf);
    ctx.out = cf;
    VexEmit_emitDynamicExternWrappers(&ctx, cf, f);

    ctx.isDebug = false;
    ctx.inConstInit = true;
    bool hasBodyMethod = false;
    for (bytes mi = 0u; mi < (*f).methodCount; mi++) {
        if (!(*f).methods[mi].isIntrinsic && !(*f).methods[mi].isExtern && !(*f).methods[mi].isAbstract) {
            hasBodyMethod = true;
            break;
        }
    }
    for (bytes i = 0u; i < (*f).modVarCount; i++) {
        if ((*f).modVars[i].isIntrinsic) {
            continue;
        }
        if (!hasBodyMethod && (*f).modVars[i].isFinal && !(*f).modVars[i].isAtomic &&
            !(*f).modVars[i].isSlice && (*f).modVars[i].arrayLen.len == 0u &&
            VexEmit_isHeaderConstExpr((*f).modVars[i].init)) {
            continue;
        }
        if ((*f).modVars[i].isFinal && !(*f).modVars[i].isAtomic &&
            !(*f).modVars[i].isSlice && (*f).modVars[i].arrayLen.len == 0u &&
            VexEmit_isHeaderConstExpr((*f).modVars[i].init)) {
            fprintf(cf, "#ifdef %.*s\n#undef %.*s\n#endif\n",
                    (i32) (*f).modVars[i].name.len, (*f).modVars[i].name.data,
                    (i32) (*f).modVars[i].name.len, (*f).modVars[i].name.data);
        }
        fputs("[[maybe_unused]] static ", cf);
        if ((*f).modVars[i].isFinal) {
            fputs("const ", cf);
        }
        if ((*f).modVars[i].isAtomic) {
            fputs("_Atomic ", cf);
        }
        bool isAtomicWrapModVar = false;
        if ((*f).modVars[i].genericArgCount > 0u) {
            VexStr subArgs[8];
            bytes n = (*f).modVars[i].genericArgCount < 8u ? (*f).modVars[i].genericArgCount : 8u;
            for (bytes g = 0u; g < n; g++) {
                subArgs[g] = VexEmit_substType(&ctx, (*f).modVars[i].genericArgs[g]);
            }
            VexStr mvBase = (*f).modVars[i].typeName;
            readonly VexFile *mvCls = VexEmit_findClass(&ctx, mvBase);
            if (mvCls) {
                mvBase = (*mvCls).className;
            }
            if (VexStr_equalsC(mvBase, "Atomic") || VexStr_equalsC((*f).modVars[i].typeName, "atomic")) {
                isAtomicWrapModVar = true;
            }
            VexStr mang = VexEmit_mangleGeneric(ctx.arena, mvBase, subArgs, n);
            VexEmit_typeSpec(&ctx, cf, mang, (*f).modVars[i].isSlice);
        } else {
            VexEmit_typeSpec(&ctx, cf, (*f).modVars[i].typeName, (*f).modVars[i].isSlice);
        }
        fprintf(cf, " %.*s", (i32) (*f).modVars[i].name.len, (*f).modVars[i].name.data);
        if ((*f).modVars[i].arrayLen.len > 0u) {
            fprintf(cf, "[%.*s]", (i32) (*f).modVars[i].arrayLen.len, (*f).modVars[i].arrayLen.data);
        }
        if ((*f).modVars[i].init) {
            fputs(" = ", cf);
            if (isAtomicWrapModVar) {
                fputs("{ .value = ", cf);
                VexEmit_expr(&ctx, (*f).modVars[i].init);
                fputs(" }", cf);
            } else if (!(*f).modVars[i].isSlice && VexStr_equalsC((*f).modVars[i].typeName, "color") &&
                (*(*f).modVars[i].init).kind == VEX_EXPR_INT) {
                VexEmit_emitColorFromIntLit(cf, (*f).modVars[i].init);
            } else if (!(*f).modVars[i].isSlice && VexStr_equalsC((*f).modVars[i].typeName, "any") &&
                       ((*(*f).modVars[i].init).kind == VEX_EXPR_INT || (*(*f).modVars[i].init).kind == VEX_EXPR_NULL)) {
                fputs("{0}", cf);
            } else if (!(*f).modVars[i].isSlice && vex_prim_is_bits((*f).modVars[i].typeName)) {
                VexEmit_emitBitCastExpr(&ctx, (*f).modVars[i].typeName, (*f).modVars[i].init);
            } else {
                VexEmit_expr(&ctx, (*f).modVars[i].init);
            }
        }
        fputs(";\n", cf);
    }
    ctx.inConstInit = false;
    ctx.isDebug = savedDebug;
    if ((*f).modVarCount > 0u) {
        fputc('\n', cf);
    }

    for (bytes i = 0u; i < (*f).methodCount; i++) {
        if (!(*f).methods[i].isPrivate || (*f).methods[i].isIntrinsic || (*f).methods[i].isExtern || (*f).methods[i].isAbstract ||
            !vex_overseer_is_method_live(ov, fileIdx, i)) {
            continue;
        }
        VexEmit_methodSigCtx(&ctx, cf, (*f).className, &(*f).methods[i]);
        fputs(";\n", cf);
    }
    fputc('\n', cf);

    for (bytes i = 0u; i < (*f).methodCount; i++) {
        if (!(*f).methods[i].isIntrinsic && !(*f).methods[i].isExtern && vex_overseer_is_method_live(ov, fileIdx, i)) {
            VexEmit_hoistStmtLambdas(&ctx, (*f).methods[i].body, (*f).methods[i].bodyCount);
        }
    }

    readonly VexMethod *mainMeth = nullptr;
    for (bytes i = 0u; i < (*f).methodCount; i++) {
        readonly VexMethod *m = &(*f).methods[i];
        if (f == &files[0] && !(*m).hasSelf && VexStr_equalsC((*m).name, "main")) {
            mainMeth = m;
        }
        if (!vex_overseer_is_method_live(ov, fileIdx, i)) {
            continue;
        }
        if (!(*m).isPrivate && !(*m).isConstruct && ((*m).isGetter || (*m).isSetter)) {
            continue;
        }
        VexEmit_emitMethodBody(&ctx, cf, f, (*f).className, m, false);
    }

    if (mainMeth) {
        bool hasArgs = (*mainMeth).paramCount > 0u;
        bool hasRet = (*mainMeth).returnType.len > 0u;
        if (hasArgs) {
            fputs("int main(int argc, char **argv)\n{\n", cf);
            fputs("    vex_runtime_init();\n", cf);
            fputs("    VexSlice_string vex_args = vex_args_from_argv(vex_ctx_arena(), argc, argv);\n", cf);
            if (hasRet) {
                fprintf(cf, "    i32 vex_rc = %.*s_main(vex_args);\n",
                        (i32) (*f).className.len, (*f).className.data);
                fputs("    vex_runtime_shutdown();\n", cf);
                fputs("    return (int) vex_rc;\n", cf);
            } else {
                fprintf(cf, "    %.*s_main(vex_args);\n",
                        (i32) (*f).className.len, (*f).className.data);
                fputs("    vex_runtime_shutdown();\n", cf);
                fputs("    return 0;\n", cf);
            }
            fputs("}\n", cf);
        } else {
            fputs("int main(void)\n{\n", cf);
            fputs("    vex_runtime_init();\n", cf);
            if (hasRet) {
                fprintf(cf, "    i32 vex_rc = %.*s_main();\n",
                        (i32) (*f).className.len, (*f).className.data);
                fputs("    vex_runtime_shutdown();\n", cf);
                fputs("    return (int) vex_rc;\n", cf);
            } else {
                fprintf(cf, "    %.*s_main();\n",
                        (i32) (*f).className.len, (*f).className.data);
                fputs("    vex_runtime_shutdown();\n", cf);
                fputs("    return 0;\n", cf);
            }
            fputs("}\n", cf);
        }
    }

    fclose(cf);
    return !ctx.hadError;
}

/**
 * Emits clean C23 .h and .c pairs for every parsed VexFile into outDir,
 * including monomorphized generic classes and hoisted captureless lambdas.
 * @param arena     compiler arena
 * @param files     array of parsed VexFile units
 * @param fileCount number of files
 * @param outDir    destination directory for generated C23 files
 * @param isDebug   true when compiling with --debug runtime traps
 * @return true when all files were emitted successfully
 */
bool vex_emit_c_program(readonly VexOverseer *ov, readonly VexMirProgram *mir,
                        VexCompilerArena *arena, readonly VexFile *files,
                        bytes fileCount, string outDir, bool isDebug, bool isLib)
{
    (discard) isLib;
    (discard) mkdir(outDir, 0755);

    VexGenericInst *insts = nullptr;
    bytes instCount = 0u;
    bool changed = true;
    while (changed) {
        changed = false;
        for (bytes i = 0u; i < fileCount; i++) {
            readonly VexFile *f = &files[i];
            if ((*f).genericParamCount == 0u) {
                VexEmitCtx scanCtx;
                memset(&scanCtx, 0, sizeof(VexEmitCtx));
                scanCtx.arena = arena;
                scanCtx.overseer = ov;
                scanCtx.files = files;
                scanCtx.fileCount = fileCount;
                for (bytes m = 0u; m < (*f).methodCount; m++) {
                    if ((*f).methods[m].returnGenericArgCount > 0u) {
                        VexStr rClsName = (*f).methods[m].returnType;
                        readonly VexFile *rCls = vex_overseer_find_class(ov, rClsName);
                        if (rCls) {
                            rClsName = (*rCls).className;
                        }
                        changed |= VexEmit_collectInst(
                            arena, &insts, &instCount, rClsName,
                            (*f).methods[m].returnGenericArgs, (*f).methods[m].returnGenericArgCount);
                    }
                    for (bytes p = 0u; p < (*f).methods[m].paramCount; p++) {
                        if ((*f).methods[m].params[p].genericArgCount > 0u) {
                            VexStr pClsName = (*f).methods[m].params[p].typeName;
                            readonly VexFile *pCls = vex_overseer_find_class(ov, pClsName);
                            if (pCls) {
                                pClsName = (*pCls).className;
                            }
                            changed |= VexEmit_collectInst(
                                arena, &insts, &instCount, pClsName,
                                (*f).methods[m].params[p].genericArgs, (*f).methods[m].params[p].genericArgCount);
                        }
                    }
                    if (!(*f).methods[m].isIntrinsic) {
                        changed |= VexEmit_scanStmtsForGenerics(
                            arena, &scanCtx, (*f).methods[m].body,
                            (*f).methods[m].bodyCount, &insts, &instCount);
                    }
                }
                for (bytes mv = 0u; mv < (*f).modVarCount; mv++) {
                    if ((*f).modVars[mv].genericArgCount > 0u) {
                        VexStr mClsName = (*f).modVars[mv].typeName;
                        readonly VexFile *mCls = vex_overseer_find_class(ov, mClsName);
                        if (mCls) {
                            mClsName = (*mCls).className;
                        }
                        changed |= VexEmit_collectInst(
                            arena, &insts, &instCount, mClsName,
                            (*f).modVars[mv].genericArgs, (*f).modVars[mv].genericArgCount);
                    }
                }
                for (bytes fi = 0u; fi < (*f).fieldCount; fi++) {
                    if ((*f).fields[fi].genericArgCount > 0u) {
                        VexStr fClsName = (*f).fields[fi].typeName;
                        readonly VexFile *fCls = vex_overseer_find_class(ov, fClsName);
                        if (fCls) {
                            fClsName = (*fCls).className;
                        }
                        changed |= VexEmit_collectInst(
                            arena, &insts, &instCount, fClsName,
                            (*f).fields[fi].genericArgs, (*f).fields[fi].genericArgCount);
                    }
                }
            } else {
                for (bytes gi = 0u; gi < instCount; gi++) {
                    if (!VexStr_equals(insts[gi].className, (*f).className)) {
                        continue;
                    }
                    VexEmitCtx scanCtx;
                    memset(&scanCtx, 0, sizeof(VexEmitCtx));
                    scanCtx.arena = arena;
                    scanCtx.overseer = ov;
                    scanCtx.files = files;
                    scanCtx.fileCount = fileCount;
                    scanCtx.substParams = (*f).genericParams;
                    scanCtx.substArgs = insts[gi].typeArgs;
                    scanCtx.substCount = (*f).genericParamCount < insts[gi].typeArgCount
                                             ? (*f).genericParamCount : insts[gi].typeArgCount;
                    scanCtx.substArgCount = insts[gi].typeArgCount;
                    for (bytes m = 0u; m < (*f).methodCount; m++) {
                        if ((*f).methods[m].returnGenericArgCount > 0u) {
                            VexStr rClsName = (*f).methods[m].returnType;
                            readonly VexFile *rCls = vex_overseer_find_class(ov, rClsName);
                            if (rCls) {
                                rClsName = (*rCls).className;
                            }
                            VexStr *subArgs = (VexStr*) VexCompilerArena_alloc(
                                arena, (*f).methods[m].returnGenericArgCount * sizeof(VexStr));
                            for (bytes g = 0u; g < (*f).methods[m].returnGenericArgCount; g++) {
                                subArgs[g] = VexEmit_substType(&scanCtx, (*f).methods[m].returnGenericArgs[g]);
                            }
                            changed |= VexEmit_collectInst(
                                arena, &insts, &instCount, rClsName,
                                subArgs, (*f).methods[m].returnGenericArgCount);
                        }
                        for (bytes p = 0u; p < (*f).methods[m].paramCount; p++) {
                            if ((*f).methods[m].params[p].genericArgCount > 0u) {
                                VexStr pClsName = (*f).methods[m].params[p].typeName;
                                readonly VexFile *pCls = vex_overseer_find_class(ov, pClsName);
                                if (pCls) {
                                    pClsName = (*pCls).className;
                                }
                                VexStr *subArgs = (VexStr*) VexCompilerArena_alloc(
                                    arena, (*f).methods[m].params[p].genericArgCount * sizeof(VexStr));
                                for (bytes g = 0u; g < (*f).methods[m].params[p].genericArgCount; g++) {
                                    subArgs[g] = VexEmit_substType(&scanCtx, (*f).methods[m].params[p].genericArgs[g]);
                                }
                                changed |= VexEmit_collectInst(
                                    arena, &insts, &instCount, pClsName,
                                    subArgs, (*f).methods[m].params[p].genericArgCount);
                            }
                        }
                        if (!(*f).methods[m].isIntrinsic) {
                            changed |= VexEmit_scanStmtsForGenerics(
                                arena, &scanCtx, (*f).methods[m].body,
                                (*f).methods[m].bodyCount, &insts, &instCount);
                        }
                    }
                    for (bytes fi = 0u; fi < (*f).fieldCount; fi++) {
                        if ((*f).fields[fi].genericArgCount > 0u) {
                            VexStr fClsName = (*f).fields[fi].typeName;
                            readonly VexFile *fCls = vex_overseer_find_class(ov, fClsName);
                            if (fCls) {
                                fClsName = (*fCls).className;
                            }
                            VexStr *subArgs = (VexStr*) VexCompilerArena_alloc(
                                arena, (*f).fields[fi].genericArgCount * sizeof(VexStr));
                            for (bytes g = 0u; g < (*f).fields[fi].genericArgCount; g++) {
                                subArgs[g] = VexEmit_substType(&scanCtx, (*f).fields[fi].genericArgs[g]);
                            }
                            changed |= VexEmit_collectInst(
                                arena, &insts, &instCount, fClsName,
                                subArgs, (*f).fields[fi].genericArgCount);
                        }
                    }
                }
            }
        }
    }

    for (bytes i = 0u; i < fileCount; i++) {
        if (VexEmit_isBuiltinIntrinsicClass(files[i].className)) {
            continue;
        }
        if (!VexEmit_oneFile(ov, mir, arena, files, fileCount, i, outDir, insts, instCount, isDebug)) {
            return false;
        }
    }
    return true;
}
