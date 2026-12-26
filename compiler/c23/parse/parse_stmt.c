#include "parse/parse.h"
#include "instance/instance.h"

VexStmt **VexParser_blockStmts(VexParser *p, bytes *outCount)
{
    (discard) VexParser_expect(p, VEX_TOK_LBRACE, "expected '{'");
    VexStmt **stmts = nullptr;
    bytes count = 0u;
    bytes cap = 0u;
    while (!VexParser_check(p, VEX_TOK_RBRACE) && !VexParser_check(p, VEX_TOK_EOF)) {
        VexStmt *s = VexParser_stmt(p);
        if (s && (*s).kind == VEX_STMT_BLOCK && (*s).as.block.isFlatChain) {
            for (bytes fi = 0u; fi < (*s).as.block.count; fi++) {
                if (count == cap) {
                    bytes next = cap > 0u ? cap * 2u : 8u;
                    stmts = (VexStmt**) VexCompilerArena_grow(
                        (*p).arena, stmts, cap * sizeof(VexStmt*), next * sizeof(VexStmt*));
                    cap = next;
                }
                stmts[count] = (*s).as.block.stmts[fi];
                count = count + 1u;
            }
            continue;
        }
        if (count == cap) {
            bytes next = cap > 0u ? cap * 2u : 8u;
            stmts = (VexStmt**) VexCompilerArena_grow(
                (*p).arena, stmts, cap * sizeof(VexStmt*), next * sizeof(VexStmt*));
            cap = next;
        }
        stmts[count] = s;
        count = count + 1u;
    }
    (discard) VexParser_expect(p, VEX_TOK_RBRACE, "expected '}'");
    *outCount = count;
    return stmts;
}

/**
 * Parses a braced block `{ ... }`, an empty statement `;`, or a single statement body.
 */
static VexStmt **VexParser_bodyStmts(VexParser *p, bytes *outCount)
{
    if (VexParser_check(p, VEX_TOK_LBRACE)) {
        return VexParser_blockStmts(p, outCount);
    }
    if (VexParser_match(p, VEX_TOK_SEMI)) {
        *outCount = 0u;
        return nullptr;
    }
    if (VexParser_check(p, VEX_TOK_RBRACE) || VexParser_check(p, VEX_TOK_EOF) ||
        VexParser_check(p, VEX_TOK_KW_CASE) ||
        (VexParser_check(p, VEX_TOK_KW_ELSE) && VexParser_peekAt(p, 1u).kind == VEX_TOK_COLON)) {
        VexParser_error(p, VexParser_peek(p), "expected '{', ';', or statement");
        *outCount = 0u;
        return nullptr;
    }
    VexStmt *single = VexParser_stmt(p);
    VexStmt **arr = (VexStmt**) VexCompilerArena_alloc((*p).arena, sizeof(VexStmt*));
    arr[0] = single;
    *outCount = 1u;
    return arr;
}

bool VexParser_parsePostfixBlock(VexParser *p)
{
    if (!VexParser_check(p, VEX_TOK_LBRACKET)) {
        return false;
    }
    VexToken lb = VexParser_advance(p);
    if (VexParser_match(p, VEX_TOK_RBRACKET)) {
        return true;
    }
    VexParser_error(p, lb, "[TYPE]: fixed-size array type 'T[N]' is forbidden; use 'array<T> name = Array(N);'");
    while (!VexParser_check(p, VEX_TOK_RBRACKET) && !VexParser_check(p, VEX_TOK_EOF)) {
        (discard) VexParser_advance(p);
    }
    (discard) VexParser_match(p, VEX_TOK_RBRACKET);
    return true;
}

static bool VexParser_looksLikeVarDecl(readonly VexParser *p)
{
    bytes off = 0u;
    while (VexParser_peekAt(p, off).kind == VEX_TOK_DIR_ANNOTATION) {
        off = off + 1u;
        if (VexParser_peekAt(p, off).kind == VEX_TOK_DOT &&
            VexParser_peekAt(p, off + 1u).kind == VEX_TOK_IDENT) {
            off = off + 2u;
        }
        if (VexParser_peekAt(p, off).kind == VEX_TOK_LPAREN) {
            off = off + 1u;
            i32 adepth = 1;
            while (adepth > 0 && VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
                VexTokenKind ak = VexParser_peekAt(p, off).kind;
                if (ak == VEX_TOK_LPAREN) {
                    adepth = adepth + 1;
                } else if (ak == VEX_TOK_RPAREN) {
                    adepth = adepth - 1;
                }
                off = off + 1u;
            }
        }
    }
    if (VexParser_peekAt(p, off).kind == VEX_TOK_KW_FN &&
        VexParser_peekAt(p, off + 1u).kind == VEX_TOK_LPAREN) {
        off = off + 2u;
        i32 pdepth = 1;
        while (pdepth > 0 && VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
            VexTokenKind k = VexParser_peekAt(p, off).kind;
            if (k == VEX_TOK_LPAREN) {
                pdepth = pdepth + 1;
            } else if (k == VEX_TOK_RPAREN) {
                pdepth = pdepth - 1;
            }
            off = off + 1u;
        }
        return pdepth == 0 && VexParser_peekAt(p, off).kind == VEX_TOK_IDENT;
    }
    if (VexParser_peekAt(p, off).kind != VEX_TOK_IDENT) {
        return false;
    }
    off = off + 1u;
    if (VexParser_peekAt(p, off).kind == VEX_TOK_KW_FN &&
        VexParser_peekAt(p, off + 1u).kind == VEX_TOK_LPAREN) {
        off = off + 2u;
        i32 pdepth = 1;
        while (pdepth > 0 && VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
            VexTokenKind k = VexParser_peekAt(p, off).kind;
            if (k == VEX_TOK_LPAREN) {
                pdepth = pdepth + 1;
            } else if (k == VEX_TOK_RPAREN) {
                pdepth = pdepth - 1;
            }
            off = off + 1u;
        }
        return pdepth == 0 && VexParser_peekAt(p, off).kind == VEX_TOK_IDENT;
    }
    if (VexParser_peekAt(p, off).kind == VEX_TOK_LPAREN) {
        off = off + 1u;
        i32 pdepth = 1;
        while (pdepth > 0 && VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
            VexTokenKind k = VexParser_peekAt(p, off).kind;
            if (k == VEX_TOK_LPAREN) {
                pdepth = pdepth + 1;
            } else if (k == VEX_TOK_RPAREN) {
                pdepth = pdepth - 1;
            }
            off = off + 1u;
        }
        return pdepth == 0 && VexParser_peekAt(p, off).kind == VEX_TOK_IDENT;
    }
    if (VexParser_peekAt(p, off).kind == VEX_TOK_LT) {
        i32 depth = 1;
        i32 pdepth = 0;
        off = off + 1u;
        while (depth > 0 && VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
            VexTokenKind k = VexParser_peekAt(p, off).kind;
            if (k == VEX_TOK_LT) {
                depth = depth + 1;
            } else if (k == VEX_TOK_GT) {
                depth = depth - 1;
            } else if (k == VEX_TOK_SHR) {
                depth = depth - 2;
            } else if (k == VEX_TOK_LPAREN) {
                pdepth = pdepth + 1;
            } else if (k == VEX_TOK_RPAREN) {
                if (pdepth == 0) {
                    return false;
                }
                pdepth = pdepth - 1;
            } else if (k != VEX_TOK_IDENT && k != VEX_TOK_COMMA &&
                       k != VEX_TOK_LBRACKET && k != VEX_TOK_RBRACKET &&
                       k != VEX_TOK_KW_FN && k != VEX_TOK_ELLIPSIS) {
                return false;
            }
            off = off + 1u;
        }
        if (depth != 0 || pdepth != 0) {
            return false;
        }
    }
    if (VexParser_peekAt(p, off).kind == VEX_TOK_LBRACKET) {
        off = off + 1u;
        while (VexParser_peekAt(p, off).kind != VEX_TOK_RBRACKET &&
               VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
            off = off + 1u;
        }
        if (VexParser_peekAt(p, off).kind != VEX_TOK_RBRACKET) {
            return false;
        }
        off = off + 1u;
    }
    return VexParser_peekAt(p, off).kind == VEX_TOK_IDENT;
}

static fn VexParser_parseForQualifiers(VexParser *p, bool *isFinal, bool *isAtomic,
                                       bool *isNotNull, bool *isNonZero, bool *isAbsolute)
{
    (discard) isAtomic;
    while (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
        {
            VexToken at = VexParser_advance(p);
            AnnotationId aid = Annotation_findId(VexParser_tokStr(at));
            if (aid == ANNOT_FINAL && isFinal) {
                *isFinal = true;
            } else if (aid == ANNOT_NOTNULL && isNotNull) {
                *isNotNull = true;
            } else if (aid == ANNOT_NONZERO && isNonZero) {
                *isNonZero = true;
            } else if (aid == ANNOT_ABSOLUTE && isAbsolute) {
                *isAbsolute = true;
            }
            if (VexParser_match(p, VEX_TOK_DOT)) {
                (discard) VexParser_expect(p, VEX_TOK_IDENT, "expected annotation name");
            }
            if (VexParser_match(p, VEX_TOK_LPAREN)) {
                i32 d = 1;
                while (d > 0 && !VexParser_check(p, VEX_TOK_EOF)) {
                    VexTokenKind k = VexParser_advance(p).kind;
                    if (k == VEX_TOK_LPAREN) {
                        d = d + 1;
                    } else if (k == VEX_TOK_RPAREN) {
                        d = d - 1;
                    }
                }
            }
        }
    }
}

static fn VexParser_checkAssignInCond(VexParser *p)
{
    if (!VexParser_isAssignOp(VexParser_peek(p).kind)) {
        return;
    }
    VexToken op = VexParser_advance(p);
    if (op.kind == VEX_TOK_ASSIGN) {
        VexParser_error(p, op, "[OP-ASSIGN-COND]: assignment '=' is not allowed in a condition (did you mean '=='?)");
    } else if (op.kind == VEX_TOK_SHR_ASSIGN) {
        VexParser_error(p, op, "[OP-ASSIGN-COND]: shift-assign '>>=' is not allowed in a condition (did you mean '>='?)");
    } else if (op.kind == VEX_TOK_SHL_ASSIGN) {
        VexParser_error(p, op, "[OP-ASSIGN-COND]: shift-assign '<<=' is not allowed in a condition (did you mean '<='?)");
    } else {
        VexParser_error(p, op, "[OP-ASSIGN-COND]: compound assignment operator is not allowed in a condition");
    }
    (discard) VexParser_expr(p);
}

static VexStmt *VexParser_forStmt(VexParser *p, VexToken kw)
{
    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'for'");

    bool leadFinal = false;
    bool leadAtomic = false;
    bool leadNotNull = false;
    bool leadNonZero = false;
    bool leadAbsolute = false;
    bytes headerStart = (*p).pos;
    VexParser_parseForQualifiers(p, &leadFinal, &leadAtomic, &leadNotNull, &leadNonZero, &leadAbsolute);

    bool isForInTyped = false;
    bool isForInUntyped = false;
    if (VexParser_check(p, VEX_TOK_IDENT)) {
        if (VexParser_peekAt(p, 1u).kind == VEX_TOK_COLON) {
            isForInUntyped = true;
        } else {
            bytes off = 1u;
            if (VexParser_peekAt(p, off).kind == VEX_TOK_LT) {
                i32 gd = 1;
                off = off + 1u;
                while (gd > 0 && VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
                    VexTokenKind gk = VexParser_peekAt(p, off).kind;
                    if (gk == VEX_TOK_LT) {
                        gd = gd + 1;
                    } else if (gk == VEX_TOK_GT) {
                        gd = gd - 1;
                    } else if (gk == VEX_TOK_SHR) {
                        gd = gd - 2;
                    } else if (gk != VEX_TOK_IDENT && gk != VEX_TOK_COMMA &&
                               gk != VEX_TOK_LBRACKET && gk != VEX_TOK_RBRACKET) {
                        gd = -1;
                        break;
                    }
                    off = off + 1u;
                }
                if (gd != 0) {
                    off = 0u;
                }
            }
            if (off > 0u) {
                if (VexParser_peekAt(p, off).kind == VEX_TOK_LBRACKET &&
                    VexParser_peekAt(p, off + 1u).kind == VEX_TOK_RBRACKET) {
                    off = off + 2u;
                }
                if (VexParser_peekAt(p, off).kind == VEX_TOK_IDENT &&
                    VexParser_peekAt(p, off + 1u).kind == VEX_TOK_COLON) {
                    isForInTyped = true;
                }
            }
        }
    }

    if (isForInTyped || isForInUntyped) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_FOR_IN, kw);
        (*s).as.forIn.isFinal = leadFinal;
        (*s).as.forIn.isAtomic = leadAtomic;
        (*s).as.forIn.isNotNull = leadNotNull;
        if (isForInTyped) {
            VexToken ty = VexParser_advance(p);
            VexStr *gargs = nullptr;
            bytes gcount = 0u;
            if (VexParser_check(p, VEX_TOK_LT)) {
                (discard) VexParser_parseGenericArgs(p, &gargs, &gcount);
            }
            (*s).as.forIn.isSlice = VexParser_parsePostfixBlock(p);
            VexToken nm = VexParser_advance(p);
            (*s).as.forIn.typeName = VexParser_tokStr(ty);
            (*s).as.forIn.genericArgs = gargs;
            (*s).as.forIn.genericArgCount = gcount;
            (*s).as.forIn.varName = VexParser_tokStr(nm);
        } else {
            VexToken nm = VexParser_advance(p);
            (*s).as.forIn.varName = VexParser_tokStr(nm);
        }
        (discard) VexParser_expect(p, VEX_TOK_COLON, "expected ':' in for-in loop");
        (*s).as.forIn.iterable = VexParser_expr(p);
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after for-in iterable");
        (*s).as.forIn.body = VexParser_bodyStmts(p, &(*s).as.forIn.bodyCount);
        return s;
    }

    (*p).pos = headerStart;
    bool hasSemi = false;
    {
        i32 pdepth = 0;
        for (bytes off = 0u; VexParser_peekAt(p, off).kind != VEX_TOK_EOF; off = off + 1u) {
            VexTokenKind k = VexParser_peekAt(p, off).kind;
            if (k == VEX_TOK_LPAREN) {
                pdepth = pdepth + 1;
            } else if (k == VEX_TOK_RPAREN) {
                if (pdepth == 0) {
                    break;
                }
                pdepth = pdepth - 1;
            } else if (k == VEX_TOK_SEMI && pdepth == 0) {
                hasSemi = true;
                break;
            }
        }
    }
    if (!hasSemi) {
        VexParser_error(p, kw, "[PARSE]: condition-only 'for (cond)' is not supported; use 'while (cond)' or 'for (init; cond; step)'");
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_FOR_C, kw);
        if (!VexParser_check(p, VEX_TOK_RPAREN)) {
            (*s).as.forC.cond = VexParser_expr(p);
            VexParser_checkAssignInCond(p);
        }
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after for header");
        (*s).as.forC.body = VexParser_bodyStmts(p, &(*s).as.forC.bodyCount);
        return s;
    }

    VexStmt *s = VexParser_allocStmt(p, VEX_STMT_FOR_C, kw);
    if (!VexParser_check(p, VEX_TOK_SEMI)) {
        VexStr sharedType;
        sharedType.data = nullptr;
        sharedType.len = 0u;
        VexStr *sharedGargs = nullptr;
        bytes sharedGcount = 0u;
        bool sharedSlice = false;
        bool sharedFinal = false;
        bool sharedAtomic = false;
        bool sharedNotNull = false;
        bool sharedNonZero = false;
        bool sharedAbsolute = false;
        bytes cap = 0u;
        do {
            VexForInitVar iv;
            memset(&iv, 0, sizeof(VexForInitVar));
            bool qFinal = false;
            bool qAtomic = false;
            bool qNotNull = false;
            bool qNonZero = false;
            bool qAbsolute = false;
            VexParser_parseForQualifiers(p, &qFinal, &qAtomic, &qNotNull, &qNonZero, &qAbsolute);
            bool hasOwnType = VexParser_looksLikeVarDecl(p);
            if (hasOwnType) {
                VexToken ty = VexParser_advance(p);
                VexStr *gargs = nullptr;
                bytes gcount = 0u;
                if (VexParser_check(p, VEX_TOK_LT)) {
                    (discard) VexParser_parseGenericArgs(p, &gargs, &gcount);
                }
                iv.isSlice = VexParser_parsePostfixBlock(p);
                iv.typeName = VexParser_tokStr(ty);
                iv.genericArgs = gargs;
                iv.genericArgCount = gcount;
                iv.isFinal = qFinal;
                iv.isAtomic = qAtomic;
                iv.isNotNull = qNotNull;
                iv.isNonZero = qNonZero;
                iv.isAbsolute = qAbsolute;
                if ((*s).as.forC.initCount == 0u) {
                    sharedType = iv.typeName;
                    sharedGargs = gargs;
                    sharedGcount = gcount;
                    sharedSlice = iv.isSlice;
                    sharedFinal = qFinal;
                    sharedAtomic = qAtomic;
                    sharedNotNull = qNotNull;
                    sharedNonZero = qNonZero;
                    sharedAbsolute = qAbsolute;
                }
            } else {
                iv.typeName = sharedType;
                iv.genericArgs = sharedGargs;
                iv.genericArgCount = sharedGcount;
                iv.isSlice = sharedSlice;
                iv.isFinal = qFinal || sharedFinal;
                iv.isAtomic = qAtomic || sharedAtomic;
                iv.isNotNull = qNotNull || sharedNotNull;
                iv.isNonZero = qNonZero || sharedNonZero;
                iv.isAbsolute = qAbsolute || sharedAbsolute;
            }
            VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected loop variable name");
            iv.varName = VexParser_tokStr(nm);
            if (VexParser_match(p, VEX_TOK_ASSIGN)) {
                iv.init = VexParser_expr(p);
            }
            if ((*s).as.forC.initCount == cap) {
                bytes next = cap > 0u ? cap * 2u : 4u;
                (*s).as.forC.inits = (VexForInitVar*) VexCompilerArena_grow(
                    (*p).arena,
                    (*s).as.forC.inits,
                    cap * sizeof(VexForInitVar),
                    next * sizeof(VexForInitVar));
                cap = next;
            }
            (*s).as.forC.inits[(*s).as.forC.initCount] = iv;
            (*s).as.forC.initCount = (*s).as.forC.initCount + 1u;
        } while (VexParser_match(p, VEX_TOK_COMMA));
    }
    (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after for-init");
    if (!VexParser_check(p, VEX_TOK_SEMI)) {
        (*s).as.forC.cond = VexParser_expr(p);
        VexParser_checkAssignInCond(p);
    }
    (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after for-condition");
    if (!VexParser_check(p, VEX_TOK_RPAREN)) {
        VexExpr *stepLhs = VexParser_expr(p);
        if (VexParser_isAssignOp(VexParser_peek(p).kind)) {
            VexToken sop = VexParser_advance(p);
            VexStmt *st = VexParser_allocStmt(p, VEX_STMT_ASSIGN, sop);
            (*st).as.assign.target = stepLhs;
            (*st).as.assign.op = sop.kind;
            (*st).as.assign.value = VexParser_expr(p);
            (*s).as.forC.stepStmt = st;
        } else {
            (*s).as.forC.step = stepLhs;
        }
    }
    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after for header");
    (*s).as.forC.body = VexParser_bodyStmts(p, &(*s).as.forC.bodyCount);
    return s;
}

static bool VexParser_looksLikeTypeCase(readonly VexParser *p)
{
    if (VexParser_peekAt(p, 0u).kind != VEX_TOK_IDENT) {
        return false;
    }
    bytes off = 1u;
    bool hadGenericOrSlice = false;
    if (VexParser_peekAt(p, off).kind == VEX_TOK_LT) {
        i32 depth = 1;
        off = off + 1u;
        while (depth > 0 && VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
            VexTokenKind k = VexParser_peekAt(p, off).kind;
            if (k == VEX_TOK_LT) {
                depth = depth + 1;
            } else if (k == VEX_TOK_GT) {
                depth = depth - 1;
            } else if (k == VEX_TOK_SHR) {
                depth = depth - 2;
            } else if (k != VEX_TOK_IDENT && k != VEX_TOK_COMMA &&
                       k != VEX_TOK_LBRACKET && k != VEX_TOK_RBRACKET) {
                return false;
            }
            off = off + 1u;
        }
        if (depth != 0) {
            return false;
        }
        hadGenericOrSlice = true;
    }
    if (VexParser_peekAt(p, off).kind == VEX_TOK_LBRACKET &&
        VexParser_peekAt(p, off + 1u).kind == VEX_TOK_RBRACKET) {
        off = off + 2u;
        hadGenericOrSlice = true;
    }
    VexTokenKind tokAtOff = VexParser_peekAt(p, off).kind;
    if (hadGenericOrSlice && (tokAtOff == VEX_TOK_COLON || tokAtOff == VEX_TOK_KW_IF)) {
        return true;
    }
    VexTokenKind afterVar = VexParser_peekAt(p, off + 1u).kind;
    return tokAtOff == VEX_TOK_IDENT &&
           (afterVar == VEX_TOK_COLON || afterVar == VEX_TOK_KW_IF);
}

static VexStmt *VexParser_switchStmt(VexParser *p, VexToken kw)
{
    VexStmt *s = VexParser_allocStmt(p, VEX_STMT_SWITCH, kw);
    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'switch'");
    if (VexParser_peek(p).kind == VEX_TOK_IDENT &&
        VexParser_peekAt(p, 1u).kind == VEX_TOK_ASSIGN) {
        (*s).as.switchStmt.bindName = VexParser_tokStr(VexParser_advance(p));
        (discard) VexParser_advance(p);
    }
    (*s).as.switchStmt.expr = VexParser_expr(p);
    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after switch expression");
    (discard) VexParser_expect(p, VEX_TOK_LBRACE, "expected '{' to open switch");

    bytes cap = 0u;
    while (!VexParser_check(p, VEX_TOK_RBRACE) && !VexParser_check(p, VEX_TOK_EOF)) {
        VexSwitchCase arm;
        memset(&arm, 0, sizeof(VexSwitchCase));
        arm.line = VexParser_peek(p).line;
        if (VexParser_match(p, VEX_TOK_KW_CASE)) {
            if (VexParser_looksLikeTypeCase(p)) {
                arm.isTypeCase = true;
                VexToken ty = VexParser_advance(p);
                arm.caseTypeName = VexParser_tokStr(ty);
                if (VexParser_check(p, VEX_TOK_LT)) {
                    (discard) VexParser_parseGenericArgs(p, &arm.caseGenericArgs, &arm.caseGenericArgCount);
                }
                arm.caseIsSlice = VexParser_parsePostfixBlock(p);
                if (VexParser_check(p, VEX_TOK_IDENT)) {
                    VexToken varTok = VexParser_advance(p);
                    arm.caseVarName = VexParser_tokStr(varTok);
                }
                if (VexParser_match(p, VEX_TOK_KW_IF)) {
                    arm.guard = VexParser_expr(p);
                }
                (discard) VexParser_expect(p, VEX_TOK_COLON, "expected ':' after typed case arm");
            } else {
                bytes valCap = 2u;
                arm.values = (VexExpr**) VexCompilerArena_alloc((*p).arena, valCap * sizeof(VexExpr*));
                arm.values[0] = VexParser_expr(p);
                arm.valueCount = 1u;
                while (VexParser_match(p, VEX_TOK_COMMA)) {
                    if (arm.valueCount == valCap) {
                        bytes nextValCap = valCap * 2u;
                        arm.values = (VexExpr**) VexCompilerArena_grow(
                            (*p).arena,
                            arm.values,
                            valCap * sizeof(VexExpr*),
                            nextValCap * sizeof(VexExpr*));
                        valCap = nextValCap;
                    }
                    arm.values[arm.valueCount] = VexParser_expr(p);
                    arm.valueCount = arm.valueCount + 1u;
                }
                if (VexParser_match(p, VEX_TOK_KW_IF)) {
                    arm.guard = VexParser_expr(p);
                }
                (discard) VexParser_expect(p, VEX_TOK_COLON, "expected ':' after case label");
            }
        } else if (VexParser_match(p, VEX_TOK_KW_ELSE)) {
            arm.isDefault = true;
            (discard) VexParser_expect(p, VEX_TOK_COLON, "expected ':' after 'else'");
        } else {
            VexParser_error(p, VexParser_peek(p), "expected 'case' or 'else' in switch");
            (discard) VexParser_advance(p);
            continue;
        }
        if (VexParser_check(p, VEX_TOK_LBRACE)) {
            VexToken bodyTok = VexParser_peek(p);
            arm.body = VexParser_blockStmts(p, &arm.bodyCount);
            if (arm.bodyCount == 0u) {
                VexParser_error(p, bodyTok, "[EMPTY]: switch arm body cannot be empty");
            }
        } else if (VexParser_check(p, VEX_TOK_SEMI) ||
                   VexParser_check(p, VEX_TOK_RBRACE) ||
                   VexParser_check(p, VEX_TOK_EOF) ||
                   VexParser_check(p, VEX_TOK_KW_CASE) ||
                   (VexParser_check(p, VEX_TOK_KW_ELSE) && VexParser_peekAt(p, 1u).kind == VEX_TOK_COLON)) {
            VexParser_error(p, VexParser_peek(p),
                            "[EMPTY]: switch arm requires a statement or '{ ... }' block (fallthrough is forbidden)");
            if (VexParser_check(p, VEX_TOK_SEMI)) {
                (discard) VexParser_advance(p);
            }
        } else {
            VexStmt *single = VexParser_stmt(p);
            VexStmt **arr = (VexStmt**) VexCompilerArena_alloc((*p).arena, sizeof(VexStmt*));
            arr[0] = single;
            arm.body = arr;
            arm.bodyCount = 1u;
        }
        if ((*s).as.switchStmt.caseCount == cap) {
            bytes next = cap > 0u ? cap * 2u : 4u;
            (*s).as.switchStmt.cases = (VexSwitchCase*) VexCompilerArena_grow(
                (*p).arena,
                (*s).as.switchStmt.cases,
                cap * sizeof(VexSwitchCase),
                next * sizeof(VexSwitchCase));
            cap = next;
        }
        (*s).as.switchStmt.cases[(*s).as.switchStmt.caseCount] = arm;
        (*s).as.switchStmt.caseCount = (*s).as.switchStmt.caseCount + 1u;
    }

    (discard) VexParser_expect(p, VEX_TOK_RBRACE, "expected '}' to close switch");
    return s;
}

static VexStmt *VexParser_ifStmt(VexParser *p, VexToken kw)
{
    VexStmt *s = VexParser_allocStmt(p, VEX_STMT_IF, kw);
    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'if'");
    (*s).as.ifStmt.cond = VexParser_expr(p);
    VexParser_checkAssignInCond(p);
    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after if condition");
    (*s).as.ifStmt.thenStmts = VexParser_bodyStmts(p, &(*s).as.ifStmt.thenCount);
    if (VexParser_check(p, VEX_TOK_KW_ELSE) && VexParser_peekAt(p, 1u).kind != VEX_TOK_COLON) {
        (discard) VexParser_advance(p);
        if (VexParser_check(p, VEX_TOK_KW_IF)) {
            VexToken nestedIf = VexParser_advance(p);
            VexStmt **elseArr = (VexStmt**) VexCompilerArena_alloc((*p).arena, sizeof(VexStmt*));
            elseArr[0] = VexParser_ifStmt(p, nestedIf);
            (*s).as.ifStmt.elseStmts = elseArr;
            (*s).as.ifStmt.elseCount = 1u;
        } else {
            (*s).as.ifStmt.elseStmts = VexParser_bodyStmts(p, &(*s).as.ifStmt.elseCount);
        }
    }
    return s;
}

static VexStmt *VexParser_stmtImpl(VexParser *p)
{
    VexToken t = VexParser_peek(p);

    if (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
        AnnotationId pid = Annotation_findId(VexParser_tokStr(t));
        if (Annotation_isPlatformAnnot(pid) && VexParser_peekAt(p, 1u).kind == VEX_TOK_LBRACE) {
            (discard) VexParser_advance(p);
            bytes pCount = 0u;
            VexStmt **pStmts = VexParser_blockStmts(p, &pCount);
            VexStmt *blk = VexParser_allocStmt(p, VEX_STMT_BLOCK, t);
            (*blk).as.block.isFlatChain = true;
            if (Annotation_matchesActiveTarget(pid)) {
                (*blk).as.block.stmts = pStmts;
                (*blk).as.block.count = pCount;
            } else {
                (*blk).as.block.stmts = nullptr;
                (*blk).as.block.count = 0u;
            }
            return blk;
        }
    }

    if (VexParser_match(p, VEX_TOK_KW_RETURN)) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_RETURN, t);
        if (!VexParser_check(p, VEX_TOK_SEMI)) {
            (*s).as.ret.value = VexParser_expr(p);
        }
        (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after return");
        return s;
    }

    if (VexParser_match(p, VEX_TOK_KW_IF)) {
        return VexParser_ifStmt(p, t);
    }

    if (VexParser_match(p, VEX_TOK_KW_WHILE)) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_WHILE, t);
        (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'while'");
        (*s).as.whileStmt.cond = VexParser_expr(p);
        VexParser_checkAssignInCond(p);
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after while condition");
        (*s).as.whileStmt.body = VexParser_bodyStmts(p, &(*s).as.whileStmt.bodyCount);
        return s;
    }

    if (VexParser_match(p, VEX_TOK_KW_FOR)) {
        return VexParser_forStmt(p, t);
    }

    if (VexParser_match(p, VEX_TOK_KW_SWITCH)) {
        return VexParser_switchStmt(p, t);
    }

    if (VexParser_match(p, VEX_TOK_KW_BREAK)) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_BREAK, t);
        (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after break");
        return s;
    }

    if (VexParser_match(p, VEX_TOK_KW_CONTINUE)) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_CONTINUE, t);
        (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after continue");
        return s;
    }

    if (VexParser_check(p, VEX_TOK_IDENT) &&
        VexStr_equalsC(VexParser_tokStr(t), "deconstruct") &&
        VexParser_peekAt(p, 1u).kind == VEX_TOK_LPAREN) {
        (discard) VexParser_advance(p);
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_DECONSTRUCT, t);
        (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'deconstruct'");
        VexExpr *dt = VexParser_unary(p);
        if (dt && (*dt).kind == VEX_EXPR_POSTFIX && (*dt).as.postfix.op == VEX_TOK_QUESTION) {
            (*s).as.decon.target = (*dt).as.postfix.operand;
            (*s).as.decon.isNullSafe = true;
            if (!VexParser_check(p, VEX_TOK_RPAREN)) {
                (*s).as.decon.replacement = VexParser_expr(p);
            }
        } else {
            (*s).as.decon.target = dt;
            if (VexParser_match(p, VEX_TOK_QUESTION)) {
                (*s).as.decon.isNullSafe = true;
                if (!VexParser_check(p, VEX_TOK_RPAREN)) {
                    (*s).as.decon.replacement = VexParser_expr(p);
                }
            }
        }
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after deconstruct target");
        (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after deconstruct(...)");
        return s;
    }

    if (VexParser_check(p, VEX_TOK_LBRACE)) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_BLOCK, t);
        (*s).as.block.stmts = VexParser_blockStmts(p, &(*s).as.block.count);
        return s;
    }

    if (VexParser_looksLikeVarDecl(p)) {
        bool isFinal = false;
        bool isAtomic = false;
        bool isNonZero = false;
        bool isAbsolute = false;
        bool hasIntention = false;
        bool isSlice = false;
        while (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
            VexAnnotUse use = VexParser_parseAnnotationUse(p);
            AnnotationId aid = Annotation_findId(use.name);
            if (aid == ANNOT_FINAL) {
                isFinal = true;
            } else if (aid == ANNOT_NONZERO) {
                isNonZero = true;
            } else if (aid == ANNOT_ABSOLUTE) {
                isAbsolute = true;
            } else if (aid == ANNOT_INTENTION) {
                hasIntention = true;
            }
        }
        bool isVoidFn = VexParser_check(p, VEX_TOK_KW_FN) &&
                        VexParser_peekAt(p, 1u).kind == VEX_TOK_LPAREN;
        bool isParamPrim = VexParser_check(p, VEX_TOK_IDENT) &&
                           (VexStr_equalsC(VexParser_tokStr(VexParser_peek(p)), "varutf8") ||
                            VexStr_equalsC(VexParser_tokStr(VexParser_peek(p)), "varutf16")) &&
                           VexParser_peekAt(p, 1u).kind == VEX_TOK_LPAREN;
        bool isTypedFn = !isParamPrim && VexParser_check(p, VEX_TOK_IDENT) &&
                         (VexParser_peekAt(p, 1u).kind == VEX_TOK_KW_FN ||
                          VexParser_peekAt(p, 1u).kind == VEX_TOK_LPAREN);
        if (isVoidFn || isTypedFn) {
            VexToken startTok = VexParser_peek(p);
            VexStr fnRet;
            fnRet.data = nullptr;
            fnRet.len = 0u;
            if (isTypedFn) {
                VexToken rt = VexParser_advance(p);
                fnRet = VexParser_tokStr(rt);
                if (VexParser_check(p, VEX_TOK_KW_FN)) {
                    VexToken fnTok = VexParser_advance(p);
                    VexParser_error(p, fnTok, "[PARSE]: function types do not use 'T fn(...)'; write 'T(...)' for value-returning functions or 'fn(...)' for void functions");
                }
            } else {
                (discard) VexParser_expect(p, VEX_TOK_KW_FN, "expected 'fn'");
            }
            (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' for function variable type");
            VexStr *pTypes = nullptr;
            VexStr *pNames = nullptr;
            bool *pSlices = nullptr;
            bytes pCount = 0u;
            bytes pCap = 0u;
            bool fnVariadic = false;
            if (!VexParser_check(p, VEX_TOK_RPAREN)) {
                do {
                    VexToken pt = VexParser_expect(p, VEX_TOK_IDENT, "expected function parameter type");
                    bool pSl = VexParser_parsePostfixBlock(p);
                    if (VexParser_match(p, VEX_TOK_ELLIPSIS)) {
                        fnVariadic = true;
                        pSl = true;
                    }
                    VexStr pNm;
                    pNm.data = nullptr;
                    pNm.len = 0u;
                    if (VexParser_check(p, VEX_TOK_IDENT)) {
                        VexToken pn = VexParser_advance(p);
                        pNm = VexParser_tokStr(pn);
                    }
                    if (pCount == pCap) {
                        bytes next = pCap > 0u ? pCap * 2u : 4u;
                        pTypes = (VexStr*) VexCompilerArena_grow((*p).arena, pTypes, pCap * sizeof(VexStr), next * sizeof(VexStr));
                        pNames = (VexStr*) VexCompilerArena_grow((*p).arena, pNames, pCap * sizeof(VexStr), next * sizeof(VexStr));
                        pSlices = (bool*) VexCompilerArena_grow((*p).arena, pSlices, pCap * sizeof(bool), next * sizeof(bool));
                        pCap = next;
                    }
                    pTypes[pCount] = VexParser_tokStr(pt);
                    pNames[pCount] = pNm;
                    pSlices[pCount] = pSl;
                    pCount = pCount + 1u;
                } while (VexParser_match(p, VEX_TOK_COMMA));
            }
            (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after function parameter types");
            VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected variable name");
            VexStmt *s = VexParser_allocStmt(p, VEX_STMT_VAR_DECL, startTok);
            (*s).as.varDecl.varName = VexParser_tokStr(nm);
            (*s).as.varDecl.isFinal = isFinal;
            (*s).as.varDecl.isAtomic = isAtomic;
            (*s).as.varDecl.hasIntention = hasIntention;
            (*s).as.varDecl.isFnVar = true;
            (*s).as.varDecl.fnVariadic = fnVariadic;
            (*s).as.varDecl.fnReturnType = fnRet;
            (*s).as.varDecl.fnParamTypes = pTypes;
            (*s).as.varDecl.fnParamNames = pNames;
            (*s).as.varDecl.fnParamSlices = pSlices;
            (*s).as.varDecl.fnParamCount = pCount;
            if (VexParser_match(p, VEX_TOK_ASSIGN)) {
                if (VexParser_check(p, VEX_TOK_LBRACE) &&
                    VexParser_peekAt(p, 1u).kind != VEX_TOK_RBRACE) {
                    VexToken lb = VexParser_peek(p);
                    VexExpr *lam = VexParser_allocExpr(p, VEX_EXPR_LAMBDA, lb);
                    (*lam).as.lambda.lambdaId = (*p).nextLambdaId;
                    (*p).nextLambdaId = (*p).nextLambdaId + 1u;
                    (*lam).as.lambda.returnType = fnRet;
                    (*lam).as.lambda.paramCount = pCount;
                    if (pCount > 0u) {
                        (*lam).as.lambda.params = (VexParam*) VexCompilerArena_alloc(
                            (*p).arena, pCount * sizeof(VexParam));
                        for (bytes pi = 0u; pi < pCount; pi++) {
                            VexParam pr;
                            memset(&pr, 0, sizeof(VexParam));
                            pr.typeName = pTypes[pi];
                            pr.isSlice = pSlices[pi];
                            pr.line = lb.line;
                            if (pNames[pi].len > 0u) {
                                pr.name = pNames[pi];
                            } else {
                                char *syn = (char*) VexCompilerArena_alloc((*p).arena, 24u);
                                int slen = snprintf(syn, 24u, "_vex_p%zu", pi);
                                pr.name.data = syn;
                                pr.name.len = slen > 0 ? (bytes) slen : 0u;
                            }
                            (*lam).as.lambda.params[pi] = pr;
                        }
                    }
                    (*lam).as.lambda.body = VexParser_blockStmts(p, &(*lam).as.lambda.bodyCount);
                    (*s).as.varDecl.init = lam;
                } else {
                    (*s).as.varDecl.init = VexParser_expr(p);
                    if ((*s).as.varDecl.init && (*(*s).as.varDecl.init).kind == VEX_EXPR_LAMBDA) {
                        VexExpr *lam = (*s).as.varDecl.init;
                        (*lam).as.lambda.returnType = fnRet;
                        for (bytes pi = 0u; pi < (*lam).as.lambda.paramCount && pi < pCount; pi++) {
                            if ((*lam).as.lambda.params[pi].typeName.len == 0u) {
                                (*lam).as.lambda.params[pi].typeName = pTypes[pi];
                                (*lam).as.lambda.params[pi].isSlice = pSlices[pi];
                            }
                        }
                    }
                }
            }
            (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after variable declaration");
            return s;
        }
        VexToken ty = VexParser_advance(p);
        VexStr tyName = VexParser_parseParameterizedPrimType(p, ty);
        VexStr arrayLen;
        arrayLen.data = nullptr;
        arrayLen.len = 0u;
        VexStr *gargs = nullptr;
        bytes gcount = 0u;
        (discard) VexParser_parseGenericArgs(p, &gargs, &gcount);
        isSlice = VexParser_parsePostfixBlock(p);
        VexToken nm = VexParser_advance(p);
        VexToken chainToks[32];
        bytes chainCount = 1u;
        chainToks[0] = nm;
        VexExpr *initExpr = nullptr;
        if (VexParser_match(p, VEX_TOK_ASSIGN)) {
            while (chainCount < 32u &&
                   VexParser_check(p, VEX_TOK_IDENT) &&
                   VexParser_peekAt(p, 1u).kind == VEX_TOK_ASSIGN) {
                chainToks[chainCount] = VexParser_advance(p);
                chainCount = chainCount + 1u;
                (discard) VexParser_advance(p);
            }
            initExpr = VexParser_expr(p);
        }
        (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after variable declaration");
        if (chainCount == 1u) {
            VexStmt *s = VexParser_allocStmt(p, VEX_STMT_VAR_DECL, ty);
            (*s).as.varDecl.typeName = tyName;
            (*s).as.varDecl.genericArgs = gargs;
            (*s).as.varDecl.genericArgCount = gcount;
            (*s).as.varDecl.varName = VexParser_tokStr(nm);
            (*s).as.varDecl.arrayLen = arrayLen;
            (*s).as.varDecl.isSlice = isSlice;
            (*s).as.varDecl.isFinal = isFinal;
            (*s).as.varDecl.isAtomic = isAtomic;
            (*s).as.varDecl.isNonZero = isNonZero;
            (*s).as.varDecl.isAbsolute = isAbsolute;
            (*s).as.varDecl.hasIntention = hasIntention;
            (*s).as.varDecl.init = initExpr;
            if (initExpr && (*initExpr).kind == VEX_EXPR_LAMBDA &&
                (*initExpr).as.lambda.returnType.len == 0u &&
                (*s).as.varDecl.genericArgCount > 0u) {
                (*initExpr).as.lambda.returnType = (*s).as.varDecl.genericArgs[0];
            }
            return s;
        }
        VexStmt *blk = VexParser_allocStmt(p, VEX_STMT_BLOCK, ty);
        (*blk).as.block.isFlatChain = true;
        (*blk).as.block.count = chainCount;
        (*blk).as.block.stmts = (VexStmt**) VexCompilerArena_alloc((*p).arena, chainCount * sizeof(VexStmt*));
        for (bytes ci = 0u; ci < chainCount; ci++) {
            bytes srcIdx = chainCount - 1u - ci;
            VexStmt *ds = VexParser_allocStmt(p, VEX_STMT_VAR_DECL, ty);
            (*ds).as.varDecl.typeName = tyName;
            (*ds).as.varDecl.genericArgs = gargs;
            (*ds).as.varDecl.genericArgCount = gcount;
            (*ds).as.varDecl.varName = VexParser_tokStr(chainToks[srcIdx]);
            (*ds).as.varDecl.arrayLen = arrayLen;
            (*ds).as.varDecl.isSlice = isSlice;
            (*ds).as.varDecl.isFinal = isFinal;
            (*ds).as.varDecl.isAtomic = isAtomic;
            (*ds).as.varDecl.isNonZero = isNonZero;
            (*ds).as.varDecl.isAbsolute = isAbsolute;
            (*ds).as.varDecl.hasIntention = hasIntention;
            if (ci == 0u) {
                (*ds).as.varDecl.init = initExpr;
            } else {
                VexExpr *ref = VexParser_allocExpr(p, VEX_EXPR_IDENT, chainToks[srcIdx + 1u]);
                (*ref).as.lit = VexParser_tokStr(chainToks[srcIdx + 1u]);
                (*ds).as.varDecl.init = ref;
            }
            (*blk).as.block.stmts[ci] = ds;
        }
        return blk;
    }

    VexExpr *lhs = VexParser_expr(p);
    if (VexParser_isAssignOp(VexParser_peek(p).kind)) {
        VexToken op = VexParser_advance(p);
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_ASSIGN, op);
        (*s).as.assign.target = lhs;
        (*s).as.assign.op = op.kind;
        (*s).as.assign.value = VexParser_expr(p);
        (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after assignment");
        return s;
    }

    VexStmt *s = VexParser_allocStmt(p, VEX_STMT_EXPR, t);
    (*s).as.exprStmt.expr = lhs;
    (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after expression");
    return s;
}

VexStmt *VexParser_stmt(VexParser *p)
{
    if ((*p).depth >= VEX_MAX_PARSE_DEPTH) {
        VexToken t = VexParser_peek(p);
        VexParser_error(p, t, "maximum statement nesting depth exceeded");
        if (!VexParser_check(p, VEX_TOK_RBRACE) && !VexParser_check(p, VEX_TOK_EOF)) {
            (discard) VexParser_advance(p);
        }
        return VexParser_allocStmt(p, VEX_STMT_BREAK, t);
    }
    (*p).depth = (*p).depth + 1u;
    VexStmt *res = VexParser_stmtImpl(p);
    (*p).depth = (*p).depth - 1u;
    return res;
}

