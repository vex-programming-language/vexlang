#include "parse/parse.h"
#include "instance/instance.h"

VexExpr *VexParser_allocExpr(VexParser *p, VexExprKind kind, VexToken t)
{
    VexExpr *e = (VexExpr*) VexCompilerArena_alloc((*p).arena, sizeof(VexExpr));
    (*e).kind = kind;
    (*e).line = t.line;
    (*e).col = t.col;
    return e;
}

VexStmt *VexParser_allocStmt(VexParser *p, VexStmtKind kind, VexToken t)
{
    VexStmt *s = (VexStmt*) VexCompilerArena_alloc((*p).arena, sizeof(VexStmt));
    (*s).kind = kind;
    (*s).line = t.line;
    (*s).col = t.col;
    return s;
}

static VexExpr *VexParser_exprResetTernary(VexParser *p)
{
    u32 saved = (*p).ternaryDepth;
    (*p).ternaryDepth = 0u;
    VexExpr *res = VexParser_expr(p);
    (*p).ternaryDepth = saved;
    return res;
}

static bool VexParser_questionStartsTernary(readonly VexParser *p)
{
    VexTokenKind nxt = VexParser_peekAt(p, 1u).kind;
    if (nxt != VEX_TOK_MINUS && nxt != VEX_TOK_PLUS && nxt != VEX_TOK_AMP) {
        return false;
    }
    u32 nest = 0u;
    u32 colons = 0u;
    for (bytes off = 2u; (*p).pos + off < (*p).count; off = off + 1u) {
        VexTokenKind k = VexParser_peekAt(p, off).kind;
        if (k == VEX_TOK_LPAREN || k == VEX_TOK_LBRACKET || k == VEX_TOK_LBRACE) {
            nest = nest + 1u;
        } else if (k == VEX_TOK_RPAREN || k == VEX_TOK_RBRACKET || k == VEX_TOK_RBRACE) {
            if (nest == 0u) {
                break;
            }
            nest = nest - 1u;
        } else if (nest == 0u) {
            if (k == VEX_TOK_COLON) {
                colons = colons + 1u;
                if (colons > (*p).ternaryDepth) {
                    return true;
                }
            } else if (k == VEX_TOK_SEMI || k == VEX_TOK_COMMA || k == VEX_TOK_EOF) {
                break;
            }
        }
    }
    return false;
}

static bool VexParser_looksLikeLambda(readonly VexParser *p)
{
    if (!VexParser_check(p, VEX_TOK_LPAREN)) {
        return false;
    }
    bytes off = 1u;
    if (VexParser_peekAt(p, off).kind == VEX_TOK_RPAREN) {
        return VexParser_peekAt(p, off + 1u).kind == VEX_TOK_LBRACE;
    }
    while (VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
        while (VexParser_peekAt(p, off).kind == VEX_TOK_DIR_ANNOTATION) {
            off = off + 1u;
        }
        if (VexParser_peekAt(p, off).kind != VEX_TOK_IDENT) {
            return false;
        }
        off = off + 1u;
        if (VexParser_peekAt(p, off).kind == VEX_TOK_COMMA) {
            off = off + 1u;
            continue;
        }
        if (VexParser_peekAt(p, off).kind == VEX_TOK_RPAREN) {
            return VexParser_peekAt(p, off + 1u).kind == VEX_TOK_LBRACE;
        }
        if (VexParser_peekAt(p, off).kind == VEX_TOK_LBRACKET &&
            VexParser_peekAt(p, off + 1u).kind == VEX_TOK_RBRACKET) {
            off = off + 2u;
        }
        if (VexParser_peekAt(p, off).kind != VEX_TOK_IDENT) {
            return false;
        }
        off = off + 1u;
        if (VexParser_peekAt(p, off).kind == VEX_TOK_COMMA) {
            off = off + 1u;
            continue;
        }
        if (VexParser_peekAt(p, off).kind == VEX_TOK_RPAREN) {
            return VexParser_peekAt(p, off + 1u).kind == VEX_TOK_LBRACE;
        }
        return false;
    }
    return false;
}

static VexExpr *VexParser_lambdaExpr(VexParser *p)
{
    VexToken lp = VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' for lambda");
    VexExpr *lam = VexParser_allocExpr(p, VEX_EXPR_LAMBDA, lp);
    (*lam).as.lambda.lambdaId = (*p).nextLambdaId;
    (*p).nextLambdaId = (*p).nextLambdaId + 1u;

    bytes cap = 0u;
    if (!VexParser_check(p, VEX_TOK_RPAREN)) {
        do {
            VexParam pr;
            memset(&pr, 0, sizeof(VexParam));
            pr.line = VexParser_peek(p).line;
            while (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
                VexToken at = VexParser_advance(p);
                if (Annotation_is(VexParser_tokStr(at), ANNOT_FINAL)) {
                    pr.isFinal = true;
                }
            }
            VexToken firstTok = VexParser_expect(p, VEX_TOK_IDENT, "expected lambda parameter type or name");
            if (VexParser_check(p, VEX_TOK_COMMA) || VexParser_check(p, VEX_TOK_RPAREN)) {
                pr.typeName.data = nullptr;
                pr.typeName.len = 0u;
                pr.name = VexParser_tokStr(firstTok);
            } else {
                if (VexParser_match(p, VEX_TOK_LBRACKET)) {
                    (discard) VexParser_expect(p, VEX_TOK_RBRACKET, "expected ']'");
                    pr.isSlice = true;
                }
                VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected lambda parameter name");
                pr.typeName = VexParser_tokStr(firstTok);
                pr.name = VexParser_tokStr(nm);
            }
            if ((*lam).as.lambda.paramCount == cap) {
                bytes next = cap > 0u ? cap * 2u : 4u;
                (*lam).as.lambda.params = (VexParam*) VexCompilerArena_grow(
                    (*p).arena,
                    (*lam).as.lambda.params,
                    cap * sizeof(VexParam),
                    next * sizeof(VexParam));
                cap = next;
            }
            (*lam).as.lambda.params[(*lam).as.lambda.paramCount] = pr;
            (*lam).as.lambda.paramCount = (*lam).as.lambda.paramCount + 1u;
        } while (VexParser_match(p, VEX_TOK_COMMA));
    }
    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after lambda parameters");
    (*lam).as.lambda.body = VexParser_blockStmts(p, &(*lam).as.lambda.bodyCount);
    return lam;
}

static VexExpr *VexParser_primary(VexParser *p)
{
    VexToken t = VexParser_peek(p);
    if (VexParser_looksLikeLambda(p)) {
        return VexParser_lambdaExpr(p);
    }
    if (VexParser_match(p, VEX_TOK_INT)) {
        VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_INT, t);
        (*e).as.lit = VexParser_tokStr(t);
        return e;
    }
    if (VexParser_match(p, VEX_TOK_FLOAT)) {
        VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_FLOAT, t);
        (*e).as.lit = VexParser_tokStr(t);
        return e;
    }
    if (VexParser_match(p, VEX_TOK_STRING)) {
        VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_STRING, t);
        VexStr first = VexParser_tokStr(t);
        if (!VexParser_check(p, VEX_TOK_STRING)) {
            (*e).as.lit = first;
            return e;
        }
        bytes segCount = 1u;
        bytes segCap = 8u;
        VexStr *segs = (VexStr*) VexCompilerArena_alloc((*p).arena, segCap * sizeof(VexStr));
        segs[0] = first;
        u32 prevLine = t.line;
        while (VexParser_check(p, VEX_TOK_STRING)) {
            VexToken nxt = VexParser_advance(p);
            if (nxt.line == prevLine) {
                VexParser_error(p, nxt, "same-line adjacent string literals are not allowed; use '+' to concatenate or ',' to separate arguments");
            }
            prevLine = nxt.line;
            if (segCount == segCap) {
                bytes nextCap = segCap * 2u;
                segs = (VexStr*) VexCompilerArena_grow(
                    (*p).arena, segs, segCap * sizeof(VexStr), nextCap * sizeof(VexStr));
                segCap = nextCap;
            }
            segs[segCount] = VexParser_tokStr(nxt);
            segCount = segCount + 1u;
        }
        bytes totalLen = 2u + (segCount - 1u) * 2u;
        for (bytes si = 0u; si < segCount; si++) {
            if (segs[si].len >= 2u) {
                totalLen = totalLen + (segs[si].len - 2u);
            }
        }
        char *buf = (char*) VexCompilerArena_alloc((*p).arena, totalLen + 1u);
        bytes pos = 0u;
        buf[pos] = '"';
        pos = pos + 1u;
        for (bytes si = 0u; si < segCount; si++) {
            if (si > 0u) {
                buf[pos] = '\\';
                buf[pos + 1u] = 'n';
                pos = pos + 2u;
            }
            if (segs[si].len >= 2u) {
                bytes innerLen = segs[si].len - 2u;
                if (innerLen > 0u) {
                    memcpy(buf + pos, segs[si].data + 1u, innerLen);
                    pos = pos + innerLen;
                }
            }
        }
        buf[pos] = '"';
        pos = pos + 1u;
        buf[pos] = '\0';
        (*e).as.lit = VexStr_fromParts(buf, pos);
        return e;
    }
    if (VexParser_match(p, VEX_TOK_CHAR)) {
        VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_CHAR, t);
        (*e).as.lit = VexParser_tokStr(t);
        return e;
    }
    if (VexParser_check(p, VEX_TOK_LBRACE) &&
        VexParser_peekAt(p, 1u).kind == VEX_TOK_RBRACE) {
        (discard) VexParser_advance(p);
        (discard) VexParser_advance(p);
        return VexParser_allocExpr(p, VEX_EXPR_EMPTY_BLOCK, t);
    }
    if (VexParser_check(p, VEX_TOK_LBRACE)) {
        VexExpr *lam = VexParser_allocExpr(p, VEX_EXPR_LAMBDA, t);
        (*lam).as.lambda.lambdaId = (*p).nextLambdaId;
        (*p).nextLambdaId = (*p).nextLambdaId + 1u;
        (*lam).as.lambda.body = VexParser_blockStmts(p, &(*lam).as.lambda.bodyCount);
        return lam;
    }
    if (VexParser_match(p, VEX_TOK_KW_SELF)) {
        return VexParser_allocExpr(p, VEX_EXPR_SELF, t);
    }
    if (VexParser_match(p, VEX_TOK_KW_CONSTRUCT)) {
        VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_IDENT, t);
        (*e).as.lit = VexParser_tokStr(t);
        return e;
    }
    if (VexParser_match(p, VEX_TOK_IDENT)) {
        VexStr idStr = VexParser_tokStr(t);
        if (VexStr_equalsC(idStr, "true")) {
            VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_BOOL, t);
            (*e).as.boolVal = true;
            return e;
        }
        if (VexStr_equalsC(idStr, "false")) {
            VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_BOOL, t);
            (*e).as.boolVal = false;
            return e;
        }
        if (VexStr_equalsC(idStr, "null")) {
            return VexParser_allocExpr(p, VEX_EXPR_NULL, t);
        }
        if (VexParser_match(p, VEX_TOK_COLON_COLON)) {
            VexToken target = VexParser_expect(p, VEX_TOK_IDENT, "expected function name after '::'");
            VexExpr *ref = VexParser_allocExpr(p, VEX_EXPR_FN_REF, t);
            (*ref).as.fnRef.owner = idStr;
            (*ref).as.fnRef.target = VexParser_tokStr(target);
            return ref;
        }
        VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_IDENT, t);
        (*e).as.lit = idStr;
        return e;
    }
    if (VexParser_match(p, VEX_TOK_LBRACKET)) {
        VexExpr *vl = VexParser_allocExpr(p, VEX_EXPR_VIEW_LIT, t);
        bytes vcap = 0u;
        if (!VexParser_check(p, VEX_TOK_RBRACKET)) {
            do {
                VexExpr *item = VexParser_exprResetTernary(p);
                if ((*vl).as.viewLit.itemCount == vcap) {
                    bytes next = vcap > 0u ? vcap * 2u : 4u;
                    (*vl).as.viewLit.items = (VexExpr**) VexCompilerArena_grow(
                        (*p).arena,
                        (*vl).as.viewLit.items,
                        vcap * sizeof(VexExpr*),
                        next * sizeof(VexExpr*));
                    vcap = next;
                }
                (*vl).as.viewLit.items[(*vl).as.viewLit.itemCount] = item;
                (*vl).as.viewLit.itemCount = (*vl).as.viewLit.itemCount + 1u;
            } while (VexParser_match(p, VEX_TOK_COMMA));
        }
        (discard) VexParser_expect(p, VEX_TOK_RBRACKET, "expected ']' after view literal");
        return vl;
    }
    if (VexParser_match(p, VEX_TOK_LPAREN)) {
        VexExpr *inner = VexParser_exprResetTernary(p);
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')'");
        if (inner && (*inner).parenDepth < 255u) {
            (*inner).parenDepth = (u8) ((*inner).parenDepth + 1u);
        }
        return inner;
    }

    VexParser_error(p, t, "expected expression");
    (discard) VexParser_advance(p);
    return VexParser_allocExpr(p, VEX_EXPR_NULL, t);
}

static VexExpr *VexParser_postfix(VexParser *p)
{
    VexExpr *expr = VexParser_primary(p);
    for (;;) {
        if (VexParser_match(p, VEX_TOK_DOT)) {
            VexToken fld = VexParser_expect(p, VEX_TOK_IDENT, "expected member name after '.'");
            VexExpr *m = VexParser_allocExpr(p, VEX_EXPR_MEMBER, fld);
            (*m).as.member.object = expr;
            (*m).as.member.field = VexParser_tokStr(fld);
            expr = m;
        } else if (VexParser_match(p, VEX_TOK_LBRACKET)) {
            VexToken lb = VexParser_peek(p);
            if (VexParser_match(p, VEX_TOK_DOT_DOT)) {
                VexParser_error(p, lb, "use '[first, last]' instead of '[first..last]'");
                while (!VexParser_check(p, VEX_TOK_RBRACKET) && !VexParser_check(p, VEX_TOK_EOF)) {
                    (discard) VexParser_advance(p);
                }
                (discard) VexParser_match(p, VEX_TOK_RBRACKET);
                return expr;
            }
            if (VexParser_match(p, VEX_TOK_COMMA)) {
                VexExpr *endExpr = nullptr;
                if (!VexParser_check(p, VEX_TOK_RBRACKET)) {
                    endExpr = VexParser_exprResetTernary(p);
                }
                (discard) VexParser_expect(p, VEX_TOK_RBRACKET, "expected ']' after sub-block range");
                VexExpr *sl = VexParser_allocExpr(p, VEX_EXPR_SLICE, lb);
                (*sl).as.slice.object = expr;
                (*sl).as.slice.start = nullptr;
                (*sl).as.slice.end = endExpr;
                expr = sl;
            } else {
                VexExpr *idx = VexParser_exprResetTernary(p);
                if (VexParser_match(p, VEX_TOK_DOT_DOT)) {
                    VexParser_error(p, lb, "use '[first, last]' instead of '[first..last]'");
                    while (!VexParser_check(p, VEX_TOK_RBRACKET) && !VexParser_check(p, VEX_TOK_EOF)) {
                        (discard) VexParser_advance(p);
                    }
                    (discard) VexParser_match(p, VEX_TOK_RBRACKET);
                    return expr;
                }
                if (VexParser_match(p, VEX_TOK_COMMA)) {
                    VexExpr *endExpr = nullptr;
                    if (!VexParser_check(p, VEX_TOK_RBRACKET) && !VexParser_check(p, VEX_TOK_COMMA)) {
                        endExpr = VexParser_exprResetTernary(p);
                    }
                    VexExpr *stepExpr = nullptr;
                    if (VexParser_match(p, VEX_TOK_COMMA)) {
                        if (!VexParser_check(p, VEX_TOK_RBRACKET)) {
                            stepExpr = VexParser_exprResetTernary(p);
                        }
                    }
                    (discard) VexParser_expect(p, VEX_TOK_RBRACKET, "expected ']' after sub-block range");
                    VexExpr *sl = VexParser_allocExpr(p, VEX_EXPR_SLICE, lb);
                    (*sl).as.slice.object = expr;
                    (*sl).as.slice.start = idx;
                    (*sl).as.slice.end = endExpr;
                    (*sl).as.slice.step = stepExpr;
                    expr = sl;
                } else {
                    (discard) VexParser_expect(p, VEX_TOK_RBRACKET, "expected ']' after index");
                    VexExpr *node = VexParser_allocExpr(p, VEX_EXPR_INDEX, lb);
                    (*node).as.index.object = expr;
                    (*node).as.index.index = idx;
                    expr = node;
                }
            }
        } else {
            bytes savePos = (*p).pos;
            VexStr *gargs = nullptr;
            bytes gcount = 0u;
            bool hasGenerics = false;
            if (((*expr).kind == VEX_EXPR_IDENT || (*expr).kind == VEX_EXPR_MEMBER) &&
                VexParser_check(p, VEX_TOK_LT)) {
                if (VexParser_parseGenericArgs(p, &gargs, &gcount)) {
                    if (VexParser_check(p, VEX_TOK_LPAREN)) {
                        hasGenerics = true;
                    } else if ((*expr).kind == VEX_EXPR_IDENT && VexParser_match(p, VEX_TOK_LBRACKET)) {
                        VexToken lb = VexParser_peek(p);
                        VexExpr *idx = VexParser_exprResetTernary(p);
                        (discard) VexParser_expect(p, VEX_TOK_RBRACKET, "expected ']' after block length");
                        VexExpr *node = VexParser_allocExpr(p, VEX_EXPR_INDEX, lb);
                        (*node).as.index.object = expr;
                        (*node).as.index.index = idx;
                        (*node).as.index.genericArgs = gargs;
                        (*node).as.index.genericArgCount = gcount;
                        expr = node;
                        continue;
                    } else if ((*expr).kind == VEX_EXPR_IDENT && VexParser_match(p, VEX_TOK_DOT)) {
                        VexToken dot = VexParser_peek(p);
                        VexToken field = VexParser_expect(p, VEX_TOK_IDENT, "expected member name after '.'");
                        VexExpr *mem = VexParser_allocExpr(p, VEX_EXPR_MEMBER, dot);
                        (*mem).as.member.object = expr;
                        (*mem).as.member.field = VexParser_tokStr(field);
                        expr = mem;
                        if (VexParser_check(p, VEX_TOK_LPAREN)) {
                            hasGenerics = true;
                        } else {
                            continue;
                        }
                    } else {
                        (*p).pos = savePos;
                        gargs = nullptr;
                        gcount = 0u;
                    }
                } else {
                    (*p).pos = savePos;
                    gargs = nullptr;
                    gcount = 0u;
                }
            }
            if (VexParser_match(p, VEX_TOK_LPAREN)) {
                VexToken lp = VexParser_peek(p);
                VexExpr *call = VexParser_allocExpr(p, VEX_EXPR_CALL, lp);
                (*call).as.call.callee = expr;
                (*call).as.call.genericArgs = hasGenerics ? gargs : nullptr;
                (*call).as.call.genericArgCount = hasGenerics ? gcount : 0u;
                if (((*expr).kind == VEX_EXPR_IDENT && VexStr_equalsC((*expr).as.lit, "construct")) ||
                    (*expr).kind == VEX_EXPR_SELF) {
                    (*call).as.call.isConstructDelegate = true;
                }

                bytes cap = 0u;
                if (!VexParser_check(p, VEX_TOK_RPAREN)) {
                    do {
                        VexExpr *arg = VexParser_exprResetTernary(p);
                        if ((*call).as.call.argCount == cap) {
                            bytes next = cap > 0u ? cap * 2u : 4u;
                            (*call).as.call.args = (VexExpr**) VexCompilerArena_grow(
                                (*p).arena,
                                (*call).as.call.args,
                                cap * sizeof(VexExpr*),
                                next * sizeof(VexExpr*));
                            cap = next;
                        }
                        (*call).as.call.args[(*call).as.call.argCount] = arg;
                        (*call).as.call.argCount = (*call).as.call.argCount + 1u;
                    } while (VexParser_match(p, VEX_TOK_COMMA));
                }
                (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after arguments");
                expr = call;
            } else if (VexParser_check(p, VEX_TOK_PLUS_PLUS) || VexParser_check(p, VEX_TOK_MINUS_MINUS)) {
                VexToken op = VexParser_advance(p);
                VexExpr *pf = VexParser_allocExpr(p, VEX_EXPR_POSTFIX, op);
                (*pf).as.postfix.op = op.kind;
                (*pf).as.postfix.operand = expr;
                expr = pf;
            } else if (VexParser_check(p, VEX_TOK_QUESTION)) {
                VexTokenKind nxt = VexParser_peekAt(p, 1u).kind;
                bool isPostfixQ = (nxt == VEX_TOK_SEMI || nxt == VEX_TOK_RPAREN ||
                                   nxt == VEX_TOK_COMMA || nxt == VEX_TOK_RBRACKET ||
                                   nxt == VEX_TOK_RBRACE || nxt == VEX_TOK_DOT ||
                                   nxt == VEX_TOK_LBRACKET || nxt == VEX_TOK_COLON ||
                                   nxt == VEX_TOK_PLUS || nxt == VEX_TOK_MINUS ||
                                   nxt == VEX_TOK_STAR || nxt == VEX_TOK_SLASH ||
                                   nxt == VEX_TOK_PERCENT || nxt == VEX_TOK_EQ ||
                                   nxt == VEX_TOK_NEQ || nxt == VEX_TOK_LT ||
                                   nxt == VEX_TOK_LTE || nxt == VEX_TOK_GT ||
                                   nxt == VEX_TOK_GTE || nxt == VEX_TOK_AND ||
                                   nxt == VEX_TOK_OR || nxt == VEX_TOK_AMP ||
                                   nxt == VEX_TOK_PIPE || nxt == VEX_TOK_CARET ||
                                   nxt == VEX_TOK_SHL || nxt == VEX_TOK_SHR ||
                                   nxt == VEX_TOK_QUESTION || nxt == VEX_TOK_EOF);
                if (!isPostfixQ || VexParser_questionStartsTernary(p)) {
                    break;
                }
                VexToken op = VexParser_advance(p);
                VexExpr *pf = VexParser_allocExpr(p, VEX_EXPR_POSTFIX, op);
                (*pf).as.postfix.op = op.kind;
                (*pf).as.postfix.operand = expr;
                expr = pf;
            } else {
                break;
            }
        }
    }
    return expr;
}

static bool VexParser_isPrimitiveTypeTok(VexStr name)
{
    return Primitive_find(name) != nullptr;
}

static VexExpr *VexParser_unaryImpl(VexParser *p)
{
    VexToken t = VexParser_peek(p);
    if (t.kind == VEX_TOK_LPAREN && !VexParser_looksLikeLambda(p)) {
        VexToken t1 = VexParser_peekAt(p, 1u);
        VexToken t2 = VexParser_peekAt(p, 2u);
        VexToken t3 = VexParser_peekAt(p, 3u);
        if (t1.kind == VEX_TOK_KW_FN && t2.kind == VEX_TOK_RPAREN) {
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            VexExpr *c = VexParser_allocExpr(p, VEX_EXPR_CAST, t);
            (*c).as.cast.isDiscard = true;
            (*c).as.cast.operand = VexParser_unary(p);
            return c;
        }
        if (t1.kind == VEX_TOK_IDENT && t2.kind == VEX_TOK_LT) {
            bytes off = 3u;
            i32 gdepth = 1;
            bool validGen = true;
            while (gdepth > 0 && VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
                VexTokenKind gk = VexParser_peekAt(p, off).kind;
                if (gk == VEX_TOK_LT) {
                    gdepth = gdepth + 1;
                } else if (gk == VEX_TOK_GT) {
                    gdepth = gdepth - 1;
                } else if (gk == VEX_TOK_SHR) {
                    gdepth = gdepth - 2;
                } else if (gk != VEX_TOK_IDENT && gk != VEX_TOK_COMMA &&
                           gk != VEX_TOK_LBRACKET && gk != VEX_TOK_RBRACKET) {
                    validGen = false;
                    break;
                }
                off = off + 1u;
            }
            if (validGen && gdepth == 0) {
                if (VexParser_peekAt(p, off).kind == VEX_TOK_LBRACKET &&
                    VexParser_peekAt(p, off + 1u).kind == VEX_TOK_RBRACKET) {
                    off = off + 2u;
                }
                if (VexParser_peekAt(p, off).kind == VEX_TOK_RPAREN &&
                    VexParser_isExprStart(VexParser_peekAt(p, off + 1u).kind)) {
                    (discard) VexParser_advance(p);
                    VexToken tyTok = VexParser_advance(p);
                    VexStr *gargs = nullptr;
                    bytes gcount = 0u;
                    (discard) VexParser_parseGenericArgs(p, &gargs, &gcount);
                    bool isSl = false;
                    if (VexParser_check(p, VEX_TOK_LBRACKET) && VexParser_peekAt(p, 1u).kind == VEX_TOK_RBRACKET) {
                        (discard) VexParser_advance(p);
                        (discard) VexParser_advance(p);
                        isSl = true;
                    }
                    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after cast type");
                    VexExpr *c = VexParser_allocExpr(p, VEX_EXPR_CAST, t);
                    (*c).as.cast.typeName = VexParser_tokStr(tyTok);
                    (*c).as.cast.genericArgs = gargs;
                    (*c).as.cast.genericArgCount = gcount;
                    (*c).as.cast.isSlice = isSl;
                    (*c).as.cast.operand = VexParser_unary(p);
                    return c;
                }
            }
        }
        if (t1.kind == VEX_TOK_IDENT &&
            t2.kind == VEX_TOK_LBRACKET && t3.kind == VEX_TOK_RBRACKET &&
            VexParser_peekAt(p, 4u).kind == VEX_TOK_RPAREN &&
            VexParser_isExprStart(VexParser_peekAt(p, 5u).kind)) {
            (discard) VexParser_advance(p);
            VexToken tyTok = VexParser_advance(p);
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            VexExpr *c = VexParser_allocExpr(p, VEX_EXPR_CAST, t);
            (*c).as.cast.typeName = VexParser_tokStr(tyTok);
            (*c).as.cast.isSlice = true;
            (*c).as.cast.operand = VexParser_unary(p);
            return c;
        }
        bool allowCast = t1.kind == VEX_TOK_IDENT && t2.kind == VEX_TOK_RPAREN && VexParser_isExprStart(t3.kind);
        if (allowCast && (t3.kind == VEX_TOK_MINUS || t3.kind == VEX_TOK_PLUS_PLUS ||
                          t3.kind == VEX_TOK_MINUS_MINUS || t3.kind == VEX_TOK_AMP)) {
            allowCast = VexParser_isPrimitiveTypeTok(VexParser_tokStr(t1));
        }
        if (allowCast) {
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            VexExpr *c = VexParser_allocExpr(p, VEX_EXPR_CAST, t);
            (*c).as.cast.typeName = VexParser_tokStr(t1);
            (*c).as.cast.operand = VexParser_unary(p);
            return c;
        }
    }
    if (t.kind == VEX_TOK_MINUS || t.kind == VEX_TOK_BANG || t.kind == VEX_TOK_TILDE ||
        t.kind == VEX_TOK_AMP || t.kind == VEX_TOK_PLUS_PLUS || t.kind == VEX_TOK_MINUS_MINUS) {
        (discard) VexParser_advance(p);
        VexExpr *u = VexParser_allocExpr(p, VEX_EXPR_UNARY, t);
        (*u).as.unary.op = t.kind;
        (*u).as.unary.operand = VexParser_unary(p);
        return u;
    }
    return VexParser_postfix(p);
}

VexExpr *VexParser_unary(VexParser *p)
{
    if ((*p).depth >= VEX_MAX_PARSE_DEPTH) {
        VexToken t = VexParser_peek(p);
        VexParser_error(p, t, "maximum expression nesting depth exceeded");
        VexExpr *dummy = VexParser_allocExpr(p, VEX_EXPR_INT, t);
        (*dummy).as.lit = VexStr_fromC("0");
        return dummy;
    }
    (*p).depth = (*p).depth + 1u;
    VexExpr *res = VexParser_unaryImpl(p);
    (*p).depth = (*p).depth - 1u;
    return res;
}

static VexExpr *VexParser_power(VexParser *p)
{
    VexExpr *left = VexParser_unary(p);
    if (VexParser_check(p, VEX_TOK_STAR_STAR)) {
        VexToken op = VexParser_advance(p);
        if ((*p).depth >= VEX_MAX_PARSE_DEPTH) {
            VexParser_error(p, op, "maximum expression nesting depth exceeded");
            return left;
        }
        (*p).depth = (*p).depth + 1u;
        VexExpr *right = VexParser_power(p);
        (*p).depth = (*p).depth - 1u;
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        return b;
    }
    return left;
}

static VexExpr *VexParser_factor(VexParser *p)
{
    VexExpr *left = VexParser_power(p);
    while (VexParser_check(p, VEX_TOK_STAR) ||
           VexParser_check(p, VEX_TOK_SLASH) ||
           VexParser_check(p, VEX_TOK_PERCENT)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_power(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_term(VexParser *p)
{
    VexExpr *left = VexParser_factor(p);
    while (VexParser_check(p, VEX_TOK_PLUS) || VexParser_check(p, VEX_TOK_MINUS)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_factor(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_shift(VexParser *p)
{
    VexExpr *left = VexParser_term(p);
    while (VexParser_check(p, VEX_TOK_SHL) || VexParser_check(p, VEX_TOK_SHR)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_term(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_comparison(VexParser *p)
{
    VexExpr *left = VexParser_shift(p);
    while (VexParser_check(p, VEX_TOK_LT) || VexParser_check(p, VEX_TOK_LTE) ||
           VexParser_check(p, VEX_TOK_GT) || VexParser_check(p, VEX_TOK_GTE)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_shift(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_equality(VexParser *p)
{
    VexExpr *left = VexParser_comparison(p);
    while (VexParser_check(p, VEX_TOK_EQ) || VexParser_check(p, VEX_TOK_NEQ)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_comparison(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_bitAnd(VexParser *p)
{
    VexExpr *left = VexParser_equality(p);
    while (VexParser_check(p, VEX_TOK_AMP)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_equality(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_bitXor(VexParser *p)
{
    VexExpr *left = VexParser_bitAnd(p);
    while (VexParser_check(p, VEX_TOK_CARET)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_bitAnd(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_bitOr(VexParser *p)
{
    VexExpr *left = VexParser_bitXor(p);
    while (VexParser_check(p, VEX_TOK_PIPE)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_bitXor(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_logicAnd(VexParser *p)
{
    VexExpr *left = VexParser_bitOr(p);
    while (VexParser_check(p, VEX_TOK_AND)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_bitOr(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_logicOr(VexParser *p)
{
    VexExpr *left = VexParser_logicAnd(p);
    while (VexParser_check(p, VEX_TOK_OR)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_logicAnd(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_exprImpl(VexParser *p)
{
    VexExpr *cond = VexParser_logicOr(p);
    if (VexParser_check(p, VEX_TOK_QUESTION)) {
        VexToken q = VexParser_advance(p);
        (*p).ternaryDepth = (*p).ternaryDepth + 1u;
        VexExpr *thenE = VexParser_expr(p);
        (*p).ternaryDepth = (*p).ternaryDepth - 1u;
        (discard) VexParser_expect(p, VEX_TOK_COLON, "expected ':' in ternary expression");
        VexExpr *elseE = VexParser_expr(p);
        VexExpr *ter = VexParser_allocExpr(p, VEX_EXPR_TERNARY, q);
        (*ter).as.ternary.cond = cond;
        (*ter).as.ternary.thenExpr = thenE;
        (*ter).as.ternary.elseExpr = elseE;
        return ter;
    }
    return cond;
}

VexExpr *VexParser_expr(VexParser *p)
{
    if ((*p).depth >= VEX_MAX_PARSE_DEPTH) {
        VexToken t = VexParser_peek(p);
        VexParser_error(p, t, "maximum expression nesting depth exceeded");
        VexExpr *dummy = VexParser_allocExpr(p, VEX_EXPR_INT, t);
        (*dummy).as.lit = VexStr_fromC("0");
        return dummy;
    }
    (*p).depth = (*p).depth + 1u;
    VexExpr *res = VexParser_exprImpl(p);
    (*p).depth = (*p).depth - 1u;
    return res;
}

