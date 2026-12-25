#include "ast/ast.h"

/**
 * Walks an expression tree in pre-order, invoking optional expression and statement callbacks.
 * @param e      root expression node (nullptr is a no-op returning true)
 * @param onExpr optional expression visitor (return false to short-circuit)
 * @param onStmt optional statement visitor for nested lambda bodies
 * @param ud     opaque user context forwarded to callbacks
 * @return true if traversal completed, false if a callback requested early stop
 */
bool vex_ast_walk_expr(readonly VexExpr *e,
                                     VexAstExprFn onExpr,
                                     VexAstStmtFn onStmt,
                                     any ud)
{
    if (!e) {
        return true;
    }
    if (onExpr && !onExpr(e, ud)) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_CALL:
            if (!vex_ast_walk_expr((*e).as.call.callee, onExpr, onStmt, ud)) {
                return false;
            }
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (!vex_ast_walk_expr((*e).as.call.args[i], onExpr, onStmt, ud)) {
                    return false;
                }
            }
            return true;
        case VEX_EXPR_MEMBER:
            return vex_ast_walk_expr((*e).as.member.object, onExpr, onStmt, ud);
        case VEX_EXPR_INDEX:
            if (!vex_ast_walk_expr((*e).as.index.object, onExpr, onStmt, ud)) {
                return false;
            }
            return vex_ast_walk_expr((*e).as.index.index, onExpr, onStmt, ud);
        case VEX_EXPR_SLICE:
            if (!vex_ast_walk_expr((*e).as.slice.object, onExpr, onStmt, ud)) {
                return false;
            }
            if (!vex_ast_walk_expr((*e).as.slice.start, onExpr, onStmt, ud)) {
                return false;
            }
            if (!vex_ast_walk_expr((*e).as.slice.end, onExpr, onStmt, ud)) {
                return false;
            }
            return vex_ast_walk_expr((*e).as.slice.step, onExpr, onStmt, ud);
        case VEX_EXPR_CAST:
            return vex_ast_walk_expr((*e).as.cast.operand, onExpr, onStmt, ud);
        case VEX_EXPR_UNARY:
            return vex_ast_walk_expr((*e).as.unary.operand, onExpr, onStmt, ud);
        case VEX_EXPR_POSTFIX:
            return vex_ast_walk_expr((*e).as.postfix.operand, onExpr, onStmt, ud);
        case VEX_EXPR_BINARY:
            if (!vex_ast_walk_expr((*e).as.binary.left, onExpr, onStmt, ud)) {
                return false;
            }
            return vex_ast_walk_expr((*e).as.binary.right, onExpr, onStmt, ud);
        case VEX_EXPR_TERNARY:
            if (!vex_ast_walk_expr((*e).as.ternary.cond, onExpr, onStmt, ud)) {
                return false;
            }
            if (!vex_ast_walk_expr((*e).as.ternary.thenExpr, onExpr, onStmt, ud)) {
                return false;
            }
            return vex_ast_walk_expr((*e).as.ternary.elseExpr, onExpr, onStmt, ud);
        case VEX_EXPR_LAMBDA:
            return vex_ast_walk_stmts((*e).as.lambda.body, (*e).as.lambda.bodyCount, onExpr, onStmt, ud);
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                if (!vex_ast_walk_expr((*e).as.viewLit.items[i], onExpr, onStmt, ud)) {
                    return false;
                }
            }
            return true;
        default:
            return true;
    }
}

/**
 * Walks a statement list in pre-order, invoking optional statement and expression callbacks.
 * @param stmts  statement pointer array
 * @param count  number of statements
 * @param onExpr optional expression visitor (return false to short-circuit)
 * @param onStmt optional statement visitor (return false to short-circuit)
 * @param ud     opaque user context forwarded to callbacks
 * @return true if traversal completed, false if a callback requested early stop
 */
bool vex_ast_walk_stmts(VexStmt *readonly *stmts,
                                      bytes count,
                                      VexAstExprFn onExpr,
                                      VexAstStmtFn onStmt,
                                      any ud)
{
    if (!stmts) {
        return true;
    }
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        if (onStmt && !onStmt(s, ud)) {
            return false;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL:
                if (!vex_ast_walk_expr((*s).as.varDecl.init, onExpr, onStmt, ud)) {
                    return false;
                }
                break;
            case VEX_STMT_ASSIGN:
                if (!vex_ast_walk_expr((*s).as.assign.target, onExpr, onStmt, ud)) {
                    return false;
                }
                if (!vex_ast_walk_expr((*s).as.assign.value, onExpr, onStmt, ud)) {
                    return false;
                }
                break;
            case VEX_STMT_RETURN:
                if (!vex_ast_walk_expr((*s).as.ret.value, onExpr, onStmt, ud)) {
                    return false;
                }
                break;
            case VEX_STMT_IF:
                if (!vex_ast_walk_expr((*s).as.ifStmt.cond, onExpr, onStmt, ud)) {
                    return false;
                }
                if (!vex_ast_walk_stmts((*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, onExpr, onStmt, ud)) {
                    return false;
                }
                if (!vex_ast_walk_stmts((*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, onExpr, onStmt, ud)) {
                    return false;
                }
                break;
            case VEX_STMT_WHILE:
                if (!vex_ast_walk_expr((*s).as.whileStmt.cond, onExpr, onStmt, ud)) {
                    return false;
                }
                if (!vex_ast_walk_stmts((*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, onExpr, onStmt, ud)) {
                    return false;
                }
                break;
            case VEX_STMT_FOR_C:
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    if (!vex_ast_walk_expr((*s).as.forC.inits[k].init, onExpr, onStmt, ud)) {
                        return false;
                    }
                }
                if (!vex_ast_walk_expr((*s).as.forC.cond, onExpr, onStmt, ud)) {
                    return false;
                }
                if (!vex_ast_walk_expr((*s).as.forC.step, onExpr, onStmt, ud)) {
                    return false;
                }
                if ((*s).as.forC.stepStmt &&
                    !vex_ast_walk_stmts(&(*s).as.forC.stepStmt, 1u, onExpr, onStmt, ud)) {
                    return false;
                }
                if (!vex_ast_walk_stmts((*s).as.forC.body, (*s).as.forC.bodyCount, onExpr, onStmt, ud)) {
                    return false;
                }
                break;
            case VEX_STMT_FOR_IN:
                if (!vex_ast_walk_expr((*s).as.forIn.iterable, onExpr, onStmt, ud)) {
                    return false;
                }
                if (!vex_ast_walk_stmts((*s).as.forIn.body, (*s).as.forIn.bodyCount, onExpr, onStmt, ud)) {
                    return false;
                }
                break;
            case VEX_STMT_SWITCH:
                if (!vex_ast_walk_expr((*s).as.switchStmt.expr, onExpr, onStmt, ud)) {
                    return false;
                }
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    for (bytes v = 0u; v < (*s).as.switchStmt.cases[c].valueCount; v++) {
                        if (!vex_ast_walk_expr((*s).as.switchStmt.cases[c].values[v], onExpr, onStmt, ud)) {
                            return false;
                        }
                    }
                    if ((*s).as.switchStmt.cases[c].guard &&
                        !vex_ast_walk_expr((*s).as.switchStmt.cases[c].guard, onExpr, onStmt, ud)) {
                        return false;
                    }
                    if (!vex_ast_walk_stmts((*s).as.switchStmt.cases[c].body,
                                            (*s).as.switchStmt.cases[c].bodyCount, onExpr, onStmt, ud)) {
                        return false;
                    }
                }
                break;
            case VEX_STMT_DECONSTRUCT:
                if (!vex_ast_walk_expr((*s).as.decon.target, onExpr, onStmt, ud)) {
                    return false;
                }
                if ((*s).as.decon.replacement &&
                    !vex_ast_walk_expr((*s).as.decon.replacement, onExpr, onStmt, ud)) {
                    return false;
                }
                break;
            case VEX_STMT_EXPR:
                if (!vex_ast_walk_expr((*s).as.exprStmt.expr, onExpr, onStmt, ud)) {
                    return false;
                }
                break;
            case VEX_STMT_BLOCK:
                if (!vex_ast_walk_stmts((*s).as.block.stmts, (*s).as.block.count, onExpr, onStmt, ud)) {
                    return false;
                }
                break;
            default:
                break;
        }
    }
    return true;
}

