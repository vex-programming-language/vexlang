#include "parse/parse.h"
#include "instance/instance.h"

static bytes VexParser_skipDoc(readonly VexParser *p, bytes pos)
{
    while (pos < (*p).count && (*p).tokens[pos].kind == VEX_TOK_DOC_COMMENT) {
        pos = pos + 1u;
    }
    return pos;
}

static VexStr VexParser_cleanDoc(VexCompilerArena *arena, VexStr raw)
{
    VexStr empty;
    empty.data = nullptr;
    empty.len = 0u;
    if (raw.len < 5u || !raw.data) {
        return empty;
    }
    string s = raw.data + 3;
    bytes len = raw.len - 5u;
    char *buf = (char*) VexCompilerArena_alloc(arena, len + 1u);
    if (!buf) {
        return empty;
    }
    bytes outLen = 0u;
    bytes i = 0u;
    bool started = false;
    while (i < len) {
        bytes lineStart = i;
        while (i < len && s[i] != '\n') {
            i = i + 1u;
        }
        bytes lineEnd = i;
        if (i < len && s[i] == '\n') {
            i = i + 1u;
        }
        while (lineStart < lineEnd && (s[lineStart] == ' ' || s[lineStart] == '\t' || s[lineStart] == '\r')) {
            lineStart = lineStart + 1u;
        }
        if (lineStart < lineEnd && s[lineStart] == '*') {
            lineStart = lineStart + 1u;
            if (lineStart < lineEnd && (s[lineStart] == ' ' || s[lineStart] == '\t')) {
                lineStart = lineStart + 1u;
            }
        }
        while (lineEnd > lineStart && (s[lineEnd - 1u] == ' ' || s[lineEnd - 1u] == '\t' || s[lineEnd - 1u] == '\r')) {
            lineEnd = lineEnd - 1u;
        }
        bytes segLen = lineEnd - lineStart;
        if (!started && segLen == 0u) {
            continue;
        }
        if (started) {
            buf[outLen] = '\n';
            outLen = outLen + 1u;
        }
        if (segLen > 0u) {
            memcpy(buf + outLen, s + lineStart, segLen);
            outLen = outLen + segLen;
        }
        started = true;
    }
    while (outLen > 0u && buf[outLen - 1u] == '\n') {
        outLen = outLen - 1u;
    }
    buf[outLen] = '\0';
    VexStr cleaned;
    cleaned.data = buf;
    cleaned.len = outLen;
    return cleaned;
}

static VexStr VexParser_takeDoc(VexParser *p)
{
    VexStr lastRaw;
    lastRaw.data = nullptr;
    lastRaw.len = 0u;
    while ((*p).pos < (*p).count && (*p).tokens[(*p).pos].kind == VEX_TOK_DOC_COMMENT) {
        VexToken dt = (*p).tokens[(*p).pos];
        lastRaw.data = dt.start;
        lastRaw.len = dt.len;
        (*p).pos = (*p).pos + 1u;
    }
    if (lastRaw.len == 0u) {
        return lastRaw;
    }
    return VexParser_cleanDoc((*p).arena, lastRaw);
}

VexToken VexParser_peek(readonly VexParser *p)
{
    if ((*p).count == 0u) {
        VexToken eof;
        memset(&eof, 0, sizeof(VexToken));
        eof.kind = VEX_TOK_EOF;
        return eof;
    }
    bytes idx = VexParser_skipDoc(p, (*p).pos);
    if (idx < (*p).count) {
        return (*p).tokens[idx];
    }
    return (*p).tokens[(*p).count - 1u];
}

VexToken VexParser_peekAt(readonly VexParser *p, bytes offset)
{
    if ((*p).count == 0u) {
        VexToken eof;
        memset(&eof, 0, sizeof(VexToken));
        eof.kind = VEX_TOK_EOF;
        return eof;
    }
    bytes idx = VexParser_skipDoc(p, (*p).pos);
    for (bytes step = 0u; step < offset && idx + 1u < (*p).count; step++) {
        idx = VexParser_skipDoc(p, idx + 1u);
    }
    if (idx < (*p).count) {
        return (*p).tokens[idx];
    }
    return (*p).tokens[(*p).count - 1u];
}

VexToken VexParser_advance(VexParser *p)
{
    if ((*p).count == 0u) {
        VexToken eof;
        memset(&eof, 0, sizeof(VexToken));
        eof.kind = VEX_TOK_EOF;
        return eof;
    }
    (*p).pos = VexParser_skipDoc(p, (*p).pos);
    VexToken t = (*p).pos < (*p).count ? (*p).tokens[(*p).pos] : (*p).tokens[(*p).count - 1u];
    if ((*p).pos + 1u < (*p).count) {
        (*p).pos = (*p).pos + 1u;
    }
    return t;
}

bool VexParser_check(readonly VexParser *p, VexTokenKind kind)
{
    return VexParser_peek(p).kind == kind;
}

bool VexParser_match(VexParser *p, VexTokenKind kind)
{
    if (VexParser_check(p, kind)) {
        (discard) VexParser_advance(p);
        return true;
    }
    return false;
}

fn VexParser_error(VexParser *p, VexToken t, string msg)
{
    vex_err_parse_got((*p).filename, (u32)(t.line), (u32)(t.col), msg, VexStr_fromParts(t.start, (bytes)((i32) t.len)));
    (*p).hadError = true;
}

VexToken VexParser_expect(VexParser *p, VexTokenKind kind, string msg)
{
    if (VexParser_check(p, kind)) {
        return VexParser_advance(p);
    }
    VexToken cur = VexParser_peek(p);
    if (cur.kind == VEX_TOK_EOF &&
        (kind == VEX_TOK_RPAREN || kind == VEX_TOK_RBRACKET || kind == VEX_TOK_SEMI || kind == VEX_TOK_DOT)) {
        vex_err_parse_punct_missing_delimiter((*p).filename, (u32)(cur.line), (u32)(cur.col));
        (*p).hadError = true;
        return cur;
    }
    VexParser_error(p, cur, msg);
    return cur;
}

VexStr VexParser_tokStr(VexToken t)
{
    VexStr s;
    s.data = t.start;
    s.len = t.len;
    return s;
}

static VexStr VexParser_stripQuotes(VexToken t)
{
    if (t.len >= 2u && t.start[0] == '"' && t.start[t.len - 1u] == '"') {
        VexStr s;
        s.data = t.start + 1;
        s.len = t.len - 2u;
        return s;
    }
    return VexParser_tokStr(t);
}

static bool VexParser_isPathSeg(VexTokenKind kind)
{
    return kind == VEX_TOK_IDENT ||
           (kind >= VEX_TOK_KW_CLASS && kind <= VEX_TOK_KW_CONTINUE);
}

static VexToken VexParser_expectPathSeg(VexParser *p, string msg)
{
    if (VexParser_isPathSeg(VexParser_peek(p).kind)) {
        return VexParser_advance(p);
    }
    VexParser_error(p, VexParser_peek(p), msg);
    return VexParser_advance(p);
}

static VexStr VexParser_dottedPath(VexParser *p, VexStr *lastSeg)
{
    VexToken first = VexParser_expectPathSeg(p, "expected identifier in path");
    VexStr firstStr = VexParser_tokStr(first);
    if (lastSeg) {
        *lastSeg = firstStr;
    }
    if (!VexParser_check(p, VEX_TOK_DOT)) {
        return firstStr;
    }

    VexStr stackSegs[16];
    VexStr *segs = stackSegs;
    bytes cap = 16u;
    bytes count = 0u;
    segs[count] = firstStr;
    count = count + 1u;
    bytes totalLen = firstStr.len;

    while (VexParser_match(p, VEX_TOK_DOT)) {
        VexToken seg = VexParser_expectPathSeg(p, "expected identifier after '.'");
        VexStr segStr = VexParser_tokStr(seg);
        if (lastSeg) {
            *lastSeg = segStr;
        }
        if (count == cap) {
            bytes next = cap * 2u;
            VexStr *grown = (VexStr*) VexCompilerArena_alloc((*p).arena, next * sizeof(VexStr));
            if (grown) {
                memcpy(grown, segs, count * sizeof(VexStr));
                segs = grown;
                cap = next;
            }
        }
        if (count < cap) {
            segs[count] = segStr;
            count = count + 1u;
            totalLen = totalLen + 1u + segStr.len;
        }
    }

    char *buf = (char*) VexCompilerArena_alloc((*p).arena, totalLen + 1u);
    bytes pos = 0u;
    for (bytes i = 0u; i < count; i++) {
        if (i > 0u) {
            buf[pos] = '.';
            pos = pos + 1u;
        }
        if (segs[i].len > 0u) {
            memcpy(buf + pos, segs[i].data, segs[i].len);
            pos = pos + segs[i].len;
        }
    }
    buf[pos] = '\0';

    VexStr full;
    full.data = buf;
    full.len = pos;
    return full;
}

static VexStr VexParser_joinMangled(VexCompilerArena *arena, VexStr base,
                                    const VexStr *args, bytes argCount)
{
    bytes total = base.len;
    for (bytes i = 0u; i < argCount; i++) {
        total = total + 1u + args[i].len;
    }
    char *buf = (char*) VexCompilerArena_alloc(arena, total + 1u);
    bytes pos = 0u;
    memcpy(buf + pos, base.data, base.len);
    pos = pos + base.len;
    for (bytes i = 0u; i < argCount; i++) {
        buf[pos] = '_';
        pos = pos + 1u;
        memcpy(buf + pos, args[i].data, args[i].len);
        pos = pos + args[i].len;
    }
    buf[pos] = '\0';
    VexStr out;
    out.data = buf;
    out.len = pos;
    return out;
}

static bool VexParser_parseGenericArgsDepth(VexParser *p, VexStr **outArgs, bytes *outCount, i32 *pendingGt)
{
    *outArgs = nullptr;
    *outCount = 0u;
    if (!VexParser_check(p, VEX_TOK_LT)) {
        return false;
    }
    bytes save = (*p).pos;
    i32 saveGt = *pendingGt;
    (discard) VexParser_advance(p);
    VexStr *args = nullptr;
    bytes count = 0u;
    bytes cap = 0u;
    while (*pendingGt == 0 && !VexParser_check(p, VEX_TOK_GT) &&
           !VexParser_check(p, VEX_TOK_SHR) && !VexParser_check(p, VEX_TOK_EOF)) {
        if (!VexParser_check(p, VEX_TOK_IDENT) && !VexParser_check(p, VEX_TOK_KW_FN)) {
            (*p).pos = save;
            *pendingGt = saveGt;
            return false;
        }
        VexToken id = VexParser_advance(p);
        VexStr argName = VexParser_tokStr(id);
        if (VexParser_check(p, VEX_TOK_LT)) {
            if ((*p).depth >= VEX_MAX_PARSE_DEPTH) {
                VexParser_error(p, VexParser_peek(p), "maximum generic nesting depth exceeded");
                (*p).pos = save;
                *pendingGt = saveGt;
                return false;
            }
            (*p).depth = (*p).depth + 1u;
            VexStr *subArgs = nullptr;
            bytes subCount = 0u;
            bool okSub = VexParser_parseGenericArgsDepth(p, &subArgs, &subCount, pendingGt);
            (*p).depth = (*p).depth - 1u;
            if (!okSub) {
                (*p).pos = save;
                *pendingGt = saveGt;
                return false;
            }
            argName = VexParser_joinMangled((*p).arena, argName, subArgs, subCount);
        }
        if (VexParser_check(p, VEX_TOK_LBRACKET) && VexParser_peekAt(p, 1u).kind == VEX_TOK_RBRACKET) {
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            char *sbuf = (char*) VexCompilerArena_alloc((*p).arena, argName.len + 3u);
            memcpy(sbuf, argName.data, argName.len);
            sbuf[argName.len] = '[';
            sbuf[argName.len + 1u] = ']';
            sbuf[argName.len + 2u] = '\0';
            argName.data = sbuf;
            argName.len = argName.len + 2u;
        }
        if (VexParser_check(p, VEX_TOK_LPAREN)) {
            (discard) VexParser_advance(p);
            bytes sigCap = argName.len + 32u;
            char *sigBuf = (char*) VexCompilerArena_alloc((*p).arena, sigCap);
            memcpy(sigBuf, argName.data, argName.len);
            bytes sigLen = argName.len;
            sigBuf[sigLen] = '(';
            sigLen = sigLen + 1u;
            i32 pdepth = 1;
            while (pdepth > 0 && !VexParser_check(p, VEX_TOK_EOF)) {
                VexToken pt = VexParser_advance(p);
                if (pt.kind == VEX_TOK_LPAREN) {
                    pdepth = pdepth + 1;
                } else if (pt.kind == VEX_TOK_RPAREN) {
                    pdepth = pdepth - 1;
                    if (pdepth == 0) {
                        break;
                    }
                }
                VexStr ps = VexParser_tokStr(pt);
                if (sigLen + ps.len + 2u >= sigCap) {
                    bytes nextCap = (sigCap + ps.len + 16u) * 2u;
                    sigBuf = (char*) VexCompilerArena_grow((*p).arena, sigBuf, sigCap, nextCap);
                    sigCap = nextCap;
                }
                memcpy(sigBuf + sigLen, ps.data, ps.len);
                sigLen = sigLen + ps.len;
            }
            if (pdepth != 0) {
                (*p).pos = save;
                *pendingGt = saveGt;
                return false;
            }
            sigBuf[sigLen] = ')';
            sigLen = sigLen + 1u;
            sigBuf[sigLen] = '\0';
            argName.data = sigBuf;
            argName.len = sigLen;
        }
        if (count == cap) {
            bytes next = cap > 0u ? cap * 2u : 4u;
            args = (VexStr*) VexCompilerArena_grow(
                (*p).arena, args, cap * sizeof(VexStr), next * sizeof(VexStr));
            cap = next;
        }
        args[count] = argName;
        count = count + 1u;
        if (*pendingGt > 0) {
            break;
        }
        if (!VexParser_match(p, VEX_TOK_COMMA)) {
            break;
        }
    }
    if (*pendingGt > 0) {
        *pendingGt = *pendingGt - 1;
    } else if (VexParser_match(p, VEX_TOK_GT)) {
    } else if (VexParser_match(p, VEX_TOK_SHR)) {
        *pendingGt = *pendingGt + 1;
    } else {
        (*p).pos = save;
        *pendingGt = saveGt;
        return false;
    }
    *outArgs = args;
    *outCount = count;
    return true;
}

bool VexParser_parseGenericArgs(VexParser *p, VexStr **outArgs, bytes *outCount)
{
    i32 pendingGt = 0;
    bytes save = (*p).pos;
    if (!VexParser_parseGenericArgsDepth(p, outArgs, outCount, &pendingGt) || pendingGt != 0) {
        (*p).pos = save;
        *outArgs = nullptr;
        *outCount = 0u;
        return false;
    }
    return true;
}

static bool VexParser_parseU32Token(VexToken tok, u32 *outVal);

VexStr VexParser_parseParameterizedPrimType(VexParser *p, VexToken tyTok)
{
    VexStr base = VexParser_tokStr(tyTok);
    if ((VexStr_equalsC(base, "varutf8") || VexStr_equalsC(base, "varutf16")) &&
        VexParser_check(p, VEX_TOK_LPAREN)) {
        (discard) VexParser_advance(p);
        VexToken capTok = VexParser_expect(p, VEX_TOK_INT, "expected positive integer capacity for varutf8/varutf16");
        u32 cap = 0u;
        if (!VexParser_parseU32Token(capTok, &cap) || cap == 0u || cap > 65535u) {
            VexParser_error(p, capTok, "[VARUTF]: capacity must be a compile-time integer in 1..65535");
            cap = 1u;
        }
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after varutf8/varutf16 capacity");
        char *buf = (char*) VexCompilerArena_alloc((*p).arena, 24u);
        int n = snprintf(buf, 24u, "%.*s_%u", (int) base.len, base.data, cap);
        return VexStr_fromParts(buf, n > 0 ? (bytes) n : 0u);
    }
    return base;
}

bool VexParser_isExprStart(VexTokenKind kind)
{
    switch (kind) {
        case VEX_TOK_INT:
        case VEX_TOK_FLOAT:
        case VEX_TOK_STRING:
        case VEX_TOK_CHAR:
        case VEX_TOK_KW_SELF:
        case VEX_TOK_IDENT:
        case VEX_TOK_LPAREN:
        case VEX_TOK_LBRACE:
        case VEX_TOK_LBRACKET:
        case VEX_TOK_MINUS:
        case VEX_TOK_BANG:
        case VEX_TOK_TILDE:
        case VEX_TOK_AMP:
        case VEX_TOK_PLUS_PLUS:
        case VEX_TOK_MINUS_MINUS:
            return true;
        default:
            return false;
    }
}

bool VexParser_isAssignOp(VexTokenKind kind)
{
    return Operator_isAssign(kind);
}

static fn VexParser_pushAnnot(VexCompilerArena *arena, VexAnnotUse **arr, bytes *count, VexAnnotUse use);

static bool VexParser_parseU32Token(VexToken tok, u32 *outVal)
{
    if (tok.kind != VEX_TOK_INT || !tok.start || tok.len == 0u || !outVal) {
        return false;
    }
    u64 acc = 0u;
    bool sawDigit = false;
    for (bytes i = 0u; i < tok.len; i++) {
        char ch = tok.start[i];
        if (ch == '_') {
            continue;
        }
        if (ch < '0' || ch > '9') {
            return false;
        }
        sawDigit = true;
        acc = acc * 10u + (u64) (ch - '0');
        if (acc > 0xFFFFFFFFULL) {
            return false;
        }
    }
    if (!sawDigit) {
        return false;
    }
    *outVal = (u32) acc;
    return true;
}

static bool VexParser_looksLikeTypedFnParam(readonly VexParser *p)
{
    if (!VexParser_check(p, VEX_TOK_IDENT)) {
        return false;
    }
    if (VexStr_equalsC(VexParser_tokStr(VexParser_peek(p)), "param")) {
        return false;
    }
    bytes la = 1u;
    if (VexParser_peekAt(p, la).kind == VEX_TOK_LT) {
        i32 depth = 1;
        la = la + 1u;
        while (depth > 0 && VexParser_peekAt(p, la).kind != VEX_TOK_EOF) {
            VexTokenKind k = VexParser_peekAt(p, la).kind;
            if (k == VEX_TOK_LT) {
                depth = depth + 1;
            } else if (k == VEX_TOK_GT) {
                depth = depth - 1;
            } else if (k == VEX_TOK_SHR) {
                depth = depth - 2;
            }
            la = la + 1u;
        }
    }
    VexTokenKind next = VexParser_peekAt(p, la).kind;
    return next == VEX_TOK_KW_FN || next == VEX_TOK_LPAREN;
}

static fn VexParser_parseParamFieldBindings(VexParser *p, VexParam *param)
{
    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' for param field bindings");
    bytes fcap = 0u;
    if (!VexParser_check(p, VEX_TOK_RPAREN)) {
        do {
            VexToken ftyTok = VexParser_expect(p, VEX_TOK_IDENT, "expected param field type");
            VexStr fty = VexParser_parseParameterizedPrimType(p, ftyTok);
            VexStr *fgArgs = nullptr;
            bytes fgCount = 0u;
            (discard) VexParser_parseGenericArgs(p, &fgArgs, &fgCount);
            (discard) VexParser_parsePostfixBlock(p);
            VexStr fnm;
            fnm.data = nullptr;
            fnm.len = 0u;
            if (VexParser_check(p, VEX_TOK_IDENT)) {
                VexToken fnmTok = VexParser_advance(p);
                fnm = VexParser_tokStr(fnmTok);
            }
            if ((*param).paramFieldCount == fcap) {
                bytes next = fcap > 0u ? fcap * 2u : 4u;
                (*param).paramFieldTypes = (VexStr*) VexCompilerArena_grow(
                    (*p).arena, (*param).paramFieldTypes,
                    fcap * sizeof(VexStr), next * sizeof(VexStr));
                (*param).paramFieldNames = (VexStr*) VexCompilerArena_grow(
                    (*p).arena, (*param).paramFieldNames,
                    fcap * sizeof(VexStr), next * sizeof(VexStr));
                fcap = next;
            }
            (*param).paramFieldTypes[(*param).paramFieldCount] = fty;
            (*param).paramFieldNames[(*param).paramFieldCount] = fnm;
            (*param).paramFieldCount = (*param).paramFieldCount + 1u;
        } while (VexParser_match(p, VEX_TOK_COMMA));
    }
    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after param field bindings");
}

static fn VexParser_paramList(VexParser *p, VexMethod *m)
{
    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' for parameter list");
    bytes cap = 0u;
    if (!VexParser_check(p, VEX_TOK_RPAREN)) {
        do {
            VexParam param;
            memset(&param, 0, sizeof(VexParam));
            param.line = VexParser_peek(p).line;
            if (VexParser_check(p, VEX_TOK_KW_SELF)) {
                VexToken skw = VexParser_advance(p);
                if ((*m).paramCount > 0u) {
                    vex_err_param_self_must_first_parameter((*p).filename, (u32)(skw.line), (u32)(skw.col));
                    (*p).hadError = true;
                }
                param.isSelf = true;
                param.name.data = "self";
                param.name.len = 4u;
                (*m).hasSelf = true;
            } else if (VexParser_match(p, VEX_TOK_ELLIPSIS)) {
                param.isVariadic = true;
                (*m).isVariadic = true;
            } else {
                while (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
                    {
                        VexToken at = VexParser_advance(p);
                        AnnotationId aid = Annotation_findId(VexParser_tokStr(at));
                        if (aid == ANNOT_NOTNULL) {
                            param.isNotNull = true;
                        } else if (aid == ANNOT_NONZERO) {
                            param.isNonZero = true;
                        } else if (aid == ANNOT_ABSOLUTE) {
                            param.isAbsolute = true;
                        } else if (aid == ANNOT_BOUNDED) {
                            param.isBounded = true;
                        } else if (aid == ANNOT_FINAL) {
                            param.isFinal = true;
                        } else if (aid == ANNOT_HANDLE) {
                            param.isHandle = true;
                        } else if (aid == ANNOT_DISCRETE) {
                            param.isDiscrete = true;
                        }
                        if (VexParser_match(p, VEX_TOK_DOT)) {
                            (discard) VexParser_expect(p, VEX_TOK_IDENT, "expected annotation name");
                        }
                        if (VexParser_match(p, VEX_TOK_LPAREN)) {
                            i32 d = 1;
                            while (d > 0 && !VexParser_check(p, VEX_TOK_EOF)) {
                                VexTokenKind k = VexParser_advance(p).kind;
                                if (k == VEX_TOK_LPAREN) { d = d + 1; }
                                else if (k == VEX_TOK_RPAREN) { d = d - 1; }
                            }
                        }
                    }
                }
                bool isTypedFn = VexParser_looksLikeTypedFnParam(p);
                bool isVoidFn = VexParser_check(p, VEX_TOK_KW_FN);
                if (isTypedFn || isVoidFn) {
                    param.isFnParam = true;
                    if (isTypedFn) {
                        VexToken rt = VexParser_advance(p);
                        param.fnReturnType = VexParser_tokStr(rt);
                        (discard) VexParser_parseGenericArgs(p, &param.fnReturnGenericArgs, &param.fnReturnGenericArgCount);
                        if (VexParser_check(p, VEX_TOK_KW_FN)) {
                            VexToken fnTok = VexParser_advance(p);
                            VexParser_error(p, fnTok, "[PARSE]: function types do not use 'T fn(...)'; write 'T(...)' for value-returning functions or 'fn(...)' for void functions");
                        }
                    } else {
                        (discard) VexParser_expect(p, VEX_TOK_KW_FN, "expected 'fn'");
                    }
                    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' for function parameter type");
                    bytes fcap = 0u;
                    if (!VexParser_check(p, VEX_TOK_RPAREN)) {
                        do {
                            while (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
                                (discard) VexParser_advance(p);
                            }
                            VexToken pt = VexParser_expect(p, VEX_TOK_IDENT, "expected fn param type");
                            if (VexParser_match(p, VEX_TOK_DOT)) {
                                (discard) VexParser_expect(p, VEX_TOK_IDENT, "expected param member name after '.'");
                            }
                            if (VexStr_equalsC(VexParser_tokStr(pt), "param") && VexParser_match(p, VEX_TOK_LPAREN)) {
                                i32 pd = 1;
                                while (pd > 0 && !VexParser_check(p, VEX_TOK_EOF)) {
                                    VexTokenKind pk = VexParser_advance(p).kind;
                                    if (pk == VEX_TOK_LPAREN) { pd = pd + 1; }
                                    else if (pk == VEX_TOK_RPAREN) { pd = pd - 1; }
                                }
                            }
                            VexStr *ptGenericArgs = nullptr;
                            bytes ptGenericArgCount = 0u;
                            (discard) VexParser_parseGenericArgs(p, &ptGenericArgs, &ptGenericArgCount);
                            bool ptSlice = VexParser_parsePostfixBlock(p);
                            bool ptPack = VexParser_match(p, VEX_TOK_ELLIPSIS);
                            if (VexParser_check(p, VEX_TOK_IDENT)) {
                                (discard) VexParser_advance(p);
                            }
                            if (param.fnParamCount == fcap) {
                                bytes next = fcap > 0u ? fcap * 2u : 4u;
                                param.fnParamTypes = (VexStr*) VexCompilerArena_grow(
                                    (*p).arena, param.fnParamTypes,
                                    fcap * sizeof(VexStr), next * sizeof(VexStr));
                                param.fnParamSlices = (bool*) VexCompilerArena_grow(
                                    (*p).arena, param.fnParamSlices,
                                    fcap * sizeof(bool), next * sizeof(bool));
                                fcap = next;
                            }
                            param.fnParamTypes[param.fnParamCount] = VexParser_tokStr(pt);
                            param.fnParamSlices[param.fnParamCount] = ptSlice;
                            param.fnParamCount = param.fnParamCount + 1u;
                            if (ptPack) {
                                param.fnParamHasPack = true;
                                break;
                            }
                        } while (VexParser_match(p, VEX_TOK_COMMA));
                    }
                    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after fn param types");
                    param.isSlice = VexParser_parsePostfixBlock(p);
                    if (VexParser_match(p, VEX_TOK_ELLIPSIS)) {
                        param.isVariadic = true;
                        (*m).isVariadic = true;
                        if (VexParser_check(p, VEX_TOK_INT)) {
                            VexToken cntTok = VexParser_advance(p);
                            u32 maxN = 0u;
                            if (!VexParser_parseU32Token(cntTok, &maxN) || maxN == 0u) {
                                VexParser_error(p, cntTok, "[VARARGS]: bounded variadic count must be >= 1");
                            } else {
                                param.variadicMax = maxN;
                            }
                        }
                        if (VexParser_check(p, VEX_TOK_IDENT)) {
                            VexToken nm = VexParser_advance(p);
                            param.name = VexParser_tokStr(nm);
                        }
                    } else {
                        VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected parameter name");
                        param.name = VexParser_tokStr(nm);
                        if (VexParser_match(p, VEX_TOK_ELLIPSIS)) {
                            param.isVariadic = true;
                            (*m).isVariadic = true;
                            if (VexParser_check(p, VEX_TOK_INT)) {
                                VexToken cntTok = VexParser_advance(p);
                                u32 maxN = 0u;
                                if (!VexParser_parseU32Token(cntTok, &maxN) || maxN == 0u) {
                                    VexParser_error(p, cntTok, "[VARARGS]: bounded variadic count must be >= 1");
                                } else {
                                    param.variadicMax = maxN;
                                }
                            }
                        }
                    }
                } else {
                    VexToken ty = VexParser_expect(p, VEX_TOK_IDENT, "expected parameter type");
                    param.typeName = VexParser_parseParameterizedPrimType(p, ty);
                    if (VexStr_equalsC(param.typeName, "param") && VexParser_check(p, VEX_TOK_LPAREN)) {
                        param.isAnonParam = true;
                        VexParser_parseParamFieldBindings(p, &param);
                    } else if (VexParser_match(p, VEX_TOK_DOT)) {
                        VexToken vTok = VexParser_expect(p, VEX_TOK_IDENT, "expected param variant name after '.'");
                        if (VexParser_match(p, VEX_TOK_DOT)) {
                            VexToken vTok2 = VexParser_expect(p, VEX_TOK_IDENT, "expected param variant name after '.'");
                            param.typeName = VexParser_tokStr(vTok);
                            param.paramVariantName = VexParser_tokStr(vTok2);
                        } else {
                            param.paramVariantName = VexParser_tokStr(vTok);
                        }
                        param.paramQualExplicit = true;
                        if (VexParser_check(p, VEX_TOK_LPAREN)) {
                            VexParser_parseParamFieldBindings(p, &param);
                        }
                    }
                    (discard) VexParser_parseGenericArgs(p, &param.genericArgs, &param.genericArgCount);
                    param.isSlice = VexParser_parsePostfixBlock(p);
                    if (VexParser_match(p, VEX_TOK_ELLIPSIS)) {
                        param.isVariadic = true;
                        (*m).isVariadic = true;
                        if (VexParser_check(p, VEX_TOK_INT)) {
                            VexToken cntTok = VexParser_advance(p);
                            u32 maxN = 0u;
                            if (!VexParser_parseU32Token(cntTok, &maxN) || maxN == 0u) {
                                VexParser_error(p, cntTok, "[VARARGS]: bounded variadic count must be >= 1");
                            } else {
                                param.variadicMax = maxN;
                            }
                        }
                        if (VexParser_check(p, VEX_TOK_IDENT)) {
                            VexToken nm = VexParser_advance(p);
                            param.name = VexParser_tokStr(nm);
                        }
                    } else {
                        VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected parameter name");
                        param.name = VexParser_tokStr(nm);
                        if (VexParser_match(p, VEX_TOK_ELLIPSIS)) {
                            param.isVariadic = true;
                            (*m).isVariadic = true;
                            if (VexParser_check(p, VEX_TOK_INT)) {
                                VexToken cntTok = VexParser_advance(p);
                                u32 maxN = 0u;
                                if (!VexParser_parseU32Token(cntTok, &maxN) || maxN == 0u) {
                                    VexParser_error(p, cntTok, "[VARARGS]: bounded variadic count must be >= 1");
                                } else {
                                    param.variadicMax = maxN;
                                }
                            }
                        }
                    }
                }
            }
            if ((*m).paramCount == cap) {
                bytes next = cap > 0u ? cap * 2u : 4u;
                (*m).params = (VexParam*) VexCompilerArena_grow(
                    (*p).arena,
                    (*m).params,
                    cap * sizeof(VexParam),
                    next * sizeof(VexParam));
                cap = next;
            }
            (*m).params[(*m).paramCount] = param;
            (*m).paramCount = (*m).paramCount + 1u;
            if (param.isVariadic && VexParser_check(p, VEX_TOK_COMMA)) {
                VexParser_error(p, VexParser_peek(p), "[VARARGS]: variadic '...' parameter must be the last parameter");
            }
        } while (VexParser_match(p, VEX_TOK_COMMA));
    }
    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after parameter list");
}

/**
 * Parses a grouped param pack declaration:
 *   param Name { (T1, T2, ...) member; ... }
 * @param p  parser state
 * @param f  enclosing class AST
 * @param kw the 'param' identifier token
 */
static fn VexParser_paramDecl(VexParser *p, VexFile *f, VexToken kw)
{
    VexToken nameTok = VexParser_expect(p, VEX_TOK_IDENT, "expected param group name");
    (discard) VexParser_expect(p, VEX_TOK_LBRACE, "expected '{' after param name");

    VexParamDecl decl;
    memset(&decl, 0, sizeof(VexParamDecl));
    decl.name = VexParser_tokStr(nameTok);
    decl.line = kw.line;

    while (!VexParser_check(p, VEX_TOK_RBRACE) && !VexParser_check(p, VEX_TOK_EOF)) {
        VexParamVariant var;
        memset(&var, 0, sizeof(VexParamVariant));
        var.line = VexParser_peek(p).line;

        if (VexParser_match(p, VEX_TOK_LPAREN)) {
            bytes fcap = 0u;
            if (!VexParser_check(p, VEX_TOK_RPAREN)) {
                do {
                    VexToken ptyTok = VexParser_expect(p, VEX_TOK_IDENT, "expected param field type");
                    VexStr pty = VexParser_parseParameterizedPrimType(p, ptyTok);
                    VexStr *pgArgs = nullptr;
                    bytes pgCount = 0u;
                    (discard) VexParser_parseGenericArgs(p, &pgArgs, &pgCount);
                    bool pSl = VexParser_parsePostfixBlock(p);
                    if (var.fieldCount == fcap) {
                        bytes next = fcap > 0u ? fcap * 2u : 4u;
                        var.fieldTypes = (VexStr*) VexCompilerArena_grow(
                            (*p).arena, var.fieldTypes,
                            fcap * sizeof(VexStr), next * sizeof(VexStr));
                        var.fieldSlices = (bool*) VexCompilerArena_grow(
                            (*p).arena, var.fieldSlices,
                            fcap * sizeof(bool), next * sizeof(bool));
                        fcap = next;
                    }
                    var.fieldTypes[var.fieldCount] = pty;
                    var.fieldSlices[var.fieldCount] = pSl;
                    var.fieldCount = var.fieldCount + 1u;
                } while (VexParser_match(p, VEX_TOK_COMMA));
            }
            (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after param field types");
            VexToken mTok = VexParser_expect(p, VEX_TOK_IDENT, "expected param member name after type tuple");
            var.name = VexParser_tokStr(mTok);
            if (var.fieldCount > 0u) {
                var.payloadType = var.fieldTypes[0];
                var.payloadIsSlice = var.fieldSlices[0];
                var.hasPayload = true;
            }
        } else {
            VexToken vTok = VexParser_expect(p, VEX_TOK_IDENT, "expected param member declaration");
            var.name = VexParser_tokStr(vTok);
            if (VexParser_match(p, VEX_TOK_LPAREN)) {
                if (!VexParser_check(p, VEX_TOK_RPAREN)) {
                    VexToken ptyTok = VexParser_expect(p, VEX_TOK_IDENT, "expected param field type");
                    var.payloadType = VexParser_parseParameterizedPrimType(p, ptyTok);
                    var.payloadIsSlice = VexParser_parsePostfixBlock(p);
                    VexToken pfTok = VexParser_expect(p, VEX_TOK_IDENT, "expected param field name");
                    var.payloadField = VexParser_tokStr(pfTok);
                    var.hasPayload = true;
                    var.fieldTypes = (VexStr*) VexCompilerArena_alloc((*p).arena, sizeof(VexStr));
                    var.fieldSlices = (bool*) VexCompilerArena_alloc((*p).arena, sizeof(bool));
                    var.fieldTypes[0] = var.payloadType;
                    var.fieldSlices[0] = var.payloadIsSlice;
                    var.fieldCount = 1u;
                }
                (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after param payload");
            }
        }

        bytes n = decl.variantCount;
        decl.variants = (VexParamVariant*) VexCompilerArena_grow(
            (*p).arena, decl.variants,
            n * sizeof(VexParamVariant), (n + 1u) * sizeof(VexParamVariant));
        decl.variants[n] = var;
        decl.variantCount = n + 1u;

        if (!VexParser_match(p, VEX_TOK_SEMI)) {
            (discard) VexParser_match(p, VEX_TOK_COMMA);
        }
    }

    (discard) VexParser_expect(p, VEX_TOK_RBRACE, "expected '}' to close param declaration");
    (discard) VexParser_match(p, VEX_TOK_SEMI);

    bytes dn = (*f).paramDeclCount;
    (*f).paramDecls = (VexParamDecl*) VexCompilerArena_grow(
        (*p).arena, (*f).paramDecls,
        dn * sizeof(VexParamDecl), (dn + 1u) * sizeof(VexParamDecl));
    (*f).paramDecls[dn] = decl;
    (*f).paramDeclCount = dn + 1u;
}

static fn VexParser_enumFieldDecl(VexParser *p, VexFile *f, VexToken kw)
{
    VexEnumDecl *ed = nullptr;
    for (bytes i = 0u; i < (*f).enumCount; i++) {
        if (VexStr_equals((*f).enums[i].name, (*f).className)) {
            ed = &(*f).enums[i];
            break;
        }
    }
    if (!ed) {
        VexEnumDecl fresh;
        memset(&fresh, 0, sizeof(VexEnumDecl));
        fresh.name = (*f).className;
        fresh.line = kw.line;
        (*f).enums = (VexEnumDecl*) VexCompilerArena_grow(
            (*p).arena, (*f).enums,
            (*f).enumCount * sizeof(VexEnumDecl),
            ((*f).enumCount + 1u) * sizeof(VexEnumDecl));
        (*f).enums[(*f).enumCount] = fresh;
        ed = &(*f).enums[(*f).enumCount];
        (*f).enumCount = (*f).enumCount + 1u;
    }
    do {
        VexToken v = VexParser_expect(p, VEX_TOK_IDENT, "expected Enum variant name");
        bytes n = (*ed).variantCount;
        (*ed).variants = (VexStr*) VexCompilerArena_grow(
            (*p).arena, (*ed).variants,
            n * sizeof(VexStr), (n + 1u) * sizeof(VexStr));
        (*ed).variantValues = (i64*) VexCompilerArena_grow(
            (*p).arena, (*ed).variantValues,
            n * sizeof(i64), (n + 1u) * sizeof(i64));
        (*ed).hasVariantValue = (bool*) VexCompilerArena_grow(
            (*p).arena, (*ed).hasVariantValue,
            n * sizeof(bool), (n + 1u) * sizeof(bool));
        (*ed).variants[n] = VexParser_tokStr(v);
        (*ed).variantValues[n] = 0;
        (*ed).hasVariantValue[n] = false;
        if (VexParser_check(p, VEX_TOK_ASSIGN)) {
            VexToken eqTok = VexParser_advance(p);
            VexParser_error(p, eqTok, "[ENUM]: explicit '= value' on enum variant is forbidden; enum variants have automatic unique 4-byte IDs");
            (discard) VexParser_match(p, VEX_TOK_MINUS);
            if (VexParser_check(p, VEX_TOK_INT)) {
                (discard) VexParser_advance(p);
            }
        }
        (*ed).variantCount = n + 1u;
    } while (VexParser_match(p, VEX_TOK_COMMA));
    (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after enum declaration");
}

static fn VexParser_annotationFieldDecl(VexParser *p, VexFile *f, bool isInternal, bool isPrivate)
{
    VexToken nm = VexParser_advance(p);
    VexStr raw = VexParser_tokStr(nm);
    if (raw.len > 1u && raw.data[0] == '#') {
        raw.data = raw.data + 1;
        raw.len = raw.len - 1u;
    }
    VexAnnotationItem item;
    memset(&item, 0, sizeof(VexAnnotationItem));
    item.name = raw;
    item.isInternal = isInternal;
    item.isPrivate = isPrivate;
    item.line = nm.line;

    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after Annotation name");
    bytes cap = 0u;
    if (!VexParser_check(p, VEX_TOK_RPAREN)) {
        do {
            VexToken ty = VexParser_expect(p, VEX_TOK_IDENT, "expected Annotation param type");
            bool isSlice = false;
            bool isVar = VexParser_match(p, VEX_TOK_ELLIPSIS);
            u32 varMax = 0u;
            if (isVar && VexParser_check(p, VEX_TOK_INT)) {
                VexToken cntTok = VexParser_advance(p);
                if (!VexParser_parseU32Token(cntTok, &varMax) || varMax == 0u) {
                    VexParser_error(p, cntTok, "[VARARGS]: bounded variadic count must be >= 1");
                }
            } else if (!isVar && VexParser_match(p, VEX_TOK_LBRACKET)) {
                (discard) VexParser_expect(p, VEX_TOK_RBRACKET, "expected ']' in Annotation slice param type");
                isSlice = true;
            }
            VexToken pn = VexParser_expect(p, VEX_TOK_IDENT, "expected Annotation param name");
            VexParam pr;
            memset(&pr, 0, sizeof(VexParam));
            pr.typeName = VexParser_tokStr(ty);
            pr.name = VexParser_tokStr(pn);
            pr.isVariadic = isVar;
            pr.variadicMax = varMax;
            pr.isSlice = isVar || isSlice;
            pr.line = ty.line;
            if (item.paramCount == cap) {
                bytes next = cap > 0u ? cap * 2u : 4u;
                item.params = (VexParam*) VexCompilerArena_grow(
                    (*p).arena, item.params,
                    cap * sizeof(VexParam), next * sizeof(VexParam));
                cap = next;
            }
            item.params[item.paramCount] = pr;
            item.paramCount = item.paramCount + 1u;
        } while (VexParser_match(p, VEX_TOK_COMMA));
    }
    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after Annotation params");
    if (VexParser_match(p, VEX_TOK_ASSIGN)) {
        item.init = VexParser_expr(p);
    }
    (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after Annotation declaration");

    (*f).annotations = (VexAnnotationItem*) VexCompilerArena_grow(
        (*p).arena, (*f).annotations,
        (*f).annotationCount * sizeof(VexAnnotationItem),
        ((*f).annotationCount + 1u) * sizeof(VexAnnotationItem));
    (*f).annotations[(*f).annotationCount] = item;
    (*f).annotationCount = (*f).annotationCount + 1u;
}

static bool VexParser_platformMatches(const VexAnnotUse *annots, bytes count)
{
    bool sawPlatform = false;
    bool anyMatch = false;
    for (bytes i = 0u; i < count; i++) {
        if (annots[i].owner.len == 0u || VexStr_equalsC(annots[i].owner, "Annotation")) {
            AnnotationId aid = Annotation_findId(annots[i].name);
            if (Annotation_isPlatformAnnot(aid)) {
                sawPlatform = true;
                if (Annotation_matchesActiveTarget(aid)) {
                    anyMatch = true;
                }
            }
        }
    }
    return !sawPlatform || anyMatch;
}

static fn VexParser_fieldBlock(VexParser *p, VexFile *f, bool keep);

static VexGenericBound VexParser_parseGenericBound(VexParser *p)
{
    VexGenericBound bound = VEX_GBOUND_NONE;
    while (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
        VexToken at = VexParser_advance(p);
        AnnotationId aid = Annotation_findId(VexParser_tokStr(at));
        VexGenericBound next = VEX_GBOUND_NONE;
        if (aid == ANNOT_HANDLE) {
            next = VEX_GBOUND_HANDLE;
        } else if (aid == ANNOT_PRIMITIVE) {
            next = VEX_GBOUND_PRIMITIVE;
        } else if (aid == ANNOT_SCALAR) {
            next = VEX_GBOUND_SCALAR;
        } else {
            vex_err_parse_unsupported_annotation_generic_type_parameter((*p).filename, (u32)(at.line), (u32)(at.col), VexStr_fromParts(at.start, (bytes)((i32) at.len)));
            (*p).hadError = true;
            continue;
        }
        if (bound != VEX_GBOUND_NONE && bound != next) {
            vex_err_parse_conflicting_generic_bound_annotation((*p).filename, (u32)(at.line), (u32)(at.col), VexStr_fromParts(at.start, (bytes)((i32) at.len)));
            (*p).hadError = true;
        } else {
            bound = next;
        }
    }
    return bound;
}

static fn VexParser_structBlock(VexParser *p, VexFile *f, bool keep)
{
    VexToken skw = VexParser_expect(p, VEX_TOK_KW_STRUCT, "expected 'struct'");
    if ((*f).hasExplicitStruct) {
        vex_err_struct_duplicate_struct_block_class((*p).filename, (u32)(skw.line), (u32)(skw.col), VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
        (*p).hadError = true;
    }
    (*f).hasExplicitStruct = true;
    if (VexParser_match(p, VEX_TOK_LT)) {
        bool recordParams = (*f).genericParamCount == 0u;
        bytes gcap = 0u;
        if (!VexParser_check(p, VEX_TOK_GT)) {
            do {
                VexGenericBound gpBound = VexParser_parseGenericBound(p);
                VexToken gp = VexParser_expect(p, VEX_TOK_IDENT, "expected generic type parameter");
                bool isPack = VexParser_match(p, VEX_TOK_ELLIPSIS);
                if (recordParams) {
                    if ((*f).genericParamCount == gcap) {
                        bytes next = gcap > 0u ? gcap * 2u : 4u;
                        (*f).genericParams = (VexStr*) VexCompilerArena_grow(
                            (*p).arena, (*f).genericParams,
                            gcap * sizeof(VexStr), next * sizeof(VexStr));
                        (*f).genericParamBounds = (VexGenericBound*) VexCompilerArena_grow(
                            (*p).arena, (*f).genericParamBounds,
                            gcap * sizeof(VexGenericBound), next * sizeof(VexGenericBound));
                        gcap = next;
                    }
                    (*f).genericParams[(*f).genericParamCount] = VexParser_tokStr(gp);
                    (*f).genericParamBounds[(*f).genericParamCount] = gpBound;
                    (*f).genericParamCount = (*f).genericParamCount + 1u;
                }
                if (isPack) {
                    (*f).hasVariadicGeneric = true;
                    break;
                }
            } while (VexParser_match(p, VEX_TOK_COMMA));
        }
        (discard) VexParser_expect(p, VEX_TOK_GT, "expected '>' after generic type parameters");
    }
    VexParser_fieldBlock(p, f, keep);
}

static fn VexParser_fieldBlock(VexParser *p, VexFile *f, bool keep)
{
    (discard) VexParser_expect(p, VEX_TOK_LBRACE, "expected '{' after 'struct'");
    (*f).hasStruct = true;
    if ((*f).parentName.len > 0u) {
        (*f).inheritsStruct = true;
    }

    bytes fieldCap = (*f).fieldCount;
    while (!VexParser_check(p, VEX_TOK_RBRACE) && !VexParser_check(p, VEX_TOK_EOF)) {
        VexStr fldDoc = VexParser_takeDoc(p);
        bytes startPos = (*p).pos;
        bool errBefore = (*p).hadError;
        VexField fld;
        memset(&fld, 0, sizeof(VexField));
        fld.docComment = fldDoc;
        fld.line = VexParser_peek(p).line;
        fld.isPublic = true;
        while (VexParser_check(p, VEX_TOK_KW_PRIVATE) ||
               VexParser_check(p, VEX_TOK_KW_INTERNAL) ||
               VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
            if (VexParser_match(p, VEX_TOK_KW_PRIVATE)) { fld.isPrivate = true; fld.isPublic = false; }
            if (VexParser_match(p, VEX_TOK_KW_INTERNAL)) { fld.isInternal = true; fld.isPublic = false; }
            if (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
                VexAnnotUse use = VexParser_parseAnnotationUse(p);
                VexParser_pushAnnot((*p).arena, &fld.annots, &fld.annotCount, use);
                if (use.owner.len == 0u || VexStr_equalsC(use.owner, "Annotation")) {
                    AnnotationId aid = Annotation_findId(use.name);
                    if (aid == ANNOT_FINAL) {
                        fld.isFinal = true;
                    } else if (aid == ANNOT_NOTNULL) {
                        fld.isNotNull = true;
                    } else if (aid == ANNOT_NONZERO) {
                        fld.isNonZero = true;
                    } else if (aid == ANNOT_ABSOLUTE) {
                        fld.isAbsolute = true;
                    }
                }
            }
        }

        bool isTypedFn = VexParser_check(p, VEX_TOK_IDENT) &&
                         (VexParser_peekAt(p, 1u).kind == VEX_TOK_KW_FN ||
                          VexParser_peekAt(p, 1u).kind == VEX_TOK_LPAREN);
        bool isVoidFn = VexParser_check(p, VEX_TOK_KW_FN);

        if (isTypedFn || isVoidFn) {
            fld.isFnField = true;
            if (isTypedFn) {
                VexToken rt = VexParser_advance(p);
                fld.fnReturnType = VexParser_tokStr(rt);
                if (VexParser_check(p, VEX_TOK_KW_FN)) {
                    VexToken fnTok = VexParser_advance(p);
                    VexParser_error(p, fnTok, "[PARSE]: function types do not use 'T fn(...)'; write 'T(...)' for value-returning functions or 'fn(...)' for void functions");
                }
            } else {
                (discard) VexParser_expect(p, VEX_TOK_KW_FN, "expected 'fn'");
            }
            (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' for function field type");
            bytes cap = 0u;
            if (!VexParser_check(p, VEX_TOK_RPAREN)) {
                if (VexParser_match(p, VEX_TOK_ELLIPSIS)) {
                    fld.fnVariadic = true;
                } else {
                    do {
                        VexToken pt = VexParser_expect(p, VEX_TOK_IDENT, "expected fn parameter type");
                        bool pSl = VexParser_parsePostfixBlock(p);
                        bool pPack = VexParser_match(p, VEX_TOK_ELLIPSIS);
                        if (VexParser_check(p, VEX_TOK_IDENT)) {
                            (discard) VexParser_advance(p);
                        }
                        if (fld.fnParamCount == cap) {
                            bytes next = cap > 0u ? cap * 2u : 4u;
                            fld.fnParamTypes = (VexStr*) VexCompilerArena_grow(
                                (*p).arena, fld.fnParamTypes,
                                cap * sizeof(VexStr), next * sizeof(VexStr));
                            fld.fnParamSlices = (bool*) VexCompilerArena_grow(
                                (*p).arena, fld.fnParamSlices,
                                cap * sizeof(bool), next * sizeof(bool));
                            cap = next;
                        }
                        fld.fnParamTypes[fld.fnParamCount] = VexParser_tokStr(pt);
                        fld.fnParamSlices[fld.fnParamCount] = pSl;
                        fld.fnParamCount = fld.fnParamCount + 1u;
                        if (pPack) {
                            fld.fnParamIsPack = true;
                            break;
                        }
                    } while (VexParser_match(p, VEX_TOK_COMMA));
                }
            }
            (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after fn parameter types");
            VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected field name");
            fld.name = VexParser_tokStr(nm);
        } else {
            VexToken ty = VexParser_expect(p, VEX_TOK_IDENT, "expected field type");
            fld.typeName = VexParser_parseParameterizedPrimType(p, ty);
            (discard) VexParser_parseGenericArgs(p, &fld.genericArgs, &fld.genericArgCount);
            fld.isSlice = VexParser_parsePostfixBlock(p);
            VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected field name");
            fld.name = VexParser_tokStr(nm);
        }

        if ((*p).pos == startPos || (!errBefore && (*p).hadError)) {
            while (!VexParser_check(p, VEX_TOK_COMMA) &&
                   !VexParser_check(p, VEX_TOK_SEMI) &&
                   !VexParser_check(p, VEX_TOK_RBRACE) &&
                   !VexParser_check(p, VEX_TOK_EOF)) {
                (discard) VexParser_advance(p);
            }
            if (!VexParser_match(p, VEX_TOK_COMMA)) {
                (discard) VexParser_match(p, VEX_TOK_SEMI);
            }
            if ((*p).pos == startPos &&
                !VexParser_check(p, VEX_TOK_RBRACE) &&
                !VexParser_check(p, VEX_TOK_EOF)) {
                (discard) VexParser_advance(p);
            }
            continue;
        }

        if (keep && VexParser_platformMatches(fld.annots, fld.annotCount)) {
            if ((*f).fieldCount == fieldCap) {
                bytes next = fieldCap > 0u ? fieldCap * 2u : 8u;
                (*f).fields = (VexField*) VexCompilerArena_grow(
                    (*p).arena, (*f).fields,
                    fieldCap * sizeof(VexField),
                    next * sizeof(VexField));
                fieldCap = next;
            }
            (*f).fields[(*f).fieldCount] = fld;
            (*f).fieldCount = (*f).fieldCount + 1u;
        }

        if (!VexParser_match(p, VEX_TOK_COMMA)) {
            (discard) VexParser_match(p, VEX_TOK_SEMI);
        }
    }

    (discard) VexParser_expect(p, VEX_TOK_RBRACE, "expected '}' after struct");
    (discard) VexParser_match(p, VEX_TOK_SEMI);
}

static fn VexParser_pushMethod(VexParser *p, VexFile *f, VexMethod m);



static bool VexParser_isSafeExternHeader(VexStr h)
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

static VexStr VexParser_pathStem(VexStr path)
{
    bytes start = 0u;
    for (bytes i = 0u; i < path.len; i++) {
        if (path.data[i] == '/') {
            start = i + 1u;
        }
    }
    bytes end = path.len;
    for (bytes i = path.len; i > start; i--) {
        if (path.data[i - 1u] == '.') {
            end = i - 1u;
            break;
        }
    }
    VexStr stem;
    stem.data = path.data + start;
    stem.len = end > start ? (end - start) : 0u;
    return stem;
}

static bool VexParser_endsWithC(VexStr s, string suf)
{
    bytes slen = strlen(suf);
    if (s.len < slen) {
        return false;
    }
    return memcmp(s.data + (s.len - slen), suf, slen) == 0;
}

static fn VexParser_externBlock(VexParser *p, VexFile *f, bool keep)
{
    VexToken kw = VexParser_expect(p, VEX_TOK_DIR_ANNOTATION, "expected '#extern'");
    VexExternBlock eb;
    memset(&eb, 0, sizeof(VexExternBlock));
    eb.line = kw.line;
    if (VexParser_check(p, VEX_TOK_STRING)) {
        VexToken hdrTok = VexParser_advance(p);
        eb.header = VexParser_stripQuotes(hdrTok);
        if (!VexParser_isSafeExternHeader(eb.header)) {
            VexParser_error(p, hdrTok, "[FFI-001]: invalid extern header path");
            eb.header.data = nullptr;
            eb.header.len = 0u;
        }
    }

    (discard) VexParser_expect(p, VEX_TOK_LBRACE, "expected '{' after extern");

    while (!VexParser_check(p, VEX_TOK_RBRACE) && !VexParser_check(p, VEX_TOK_EOF)) {
        VexExternFn ef;
        memset(&ef, 0, sizeof(VexExternFn));
        ef.line = VexParser_peek(p).line;
        if (VexParser_match(p, VEX_TOK_KW_FN)) {
            ef.returnType.data = nullptr;
            ef.returnType.len = 0u;
        } else {
            VexToken rt = VexParser_expect(p, VEX_TOK_IDENT, "expected extern return type or 'fn'");
            ef.returnType = VexParser_tokStr(rt);
            ef.returnIsSlice = VexParser_parsePostfixBlock(p);
            (discard) VexParser_match(p, VEX_TOK_KW_FN);
        }
        VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected extern function name");
        ef.name = VexParser_tokStr(nm);
        (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' in extern declaration");
        if (!VexParser_check(p, VEX_TOK_RPAREN)) {
            ef.hasParams = true;
            while (!VexParser_check(p, VEX_TOK_RPAREN) && !VexParser_check(p, VEX_TOK_EOF)) {
                VexParam pr;
                memset(&pr, 0, sizeof(VexParam));
                pr.line = VexParser_peek(p).line;
                bool isTypedFn = VexParser_check(p, VEX_TOK_IDENT) &&
                                 VexParser_peekAt(p, 1u).kind == VEX_TOK_LPAREN;
                bool isVoidFn = VexParser_check(p, VEX_TOK_KW_FN);
                if (isTypedFn || isVoidFn) {
                    pr.isFnParam = true;
                    if (isTypedFn) {
                        VexToken rt = VexParser_advance(p);
                        pr.fnReturnType = VexParser_tokStr(rt);
                    } else {
                        (discard) VexParser_advance(p);
                    }
                    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' for extern fn parameter type");
                    bytes fcap = 0u;
                    if (!VexParser_check(p, VEX_TOK_RPAREN)) {
                        do {
                            VexToken pt = VexParser_expect(p, VEX_TOK_IDENT, "expected extern fn param type");
                            if (VexParser_check(p, VEX_TOK_IDENT)) {
                                (discard) VexParser_advance(p);
                            }
                            if (pr.fnParamCount == fcap) {
                                bytes next = fcap > 0u ? fcap * 2u : 4u;
                                pr.fnParamTypes = (VexStr*) VexCompilerArena_grow(
                                    (*p).arena, pr.fnParamTypes,
                                    fcap * sizeof(VexStr), next * sizeof(VexStr));
                                fcap = next;
                            }
                            pr.fnParamTypes[pr.fnParamCount] = VexParser_tokStr(pt);
                            pr.fnParamCount = pr.fnParamCount + 1u;
                        } while (VexParser_match(p, VEX_TOK_COMMA));
                    }
                    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after extern fn param types");
                    if (VexParser_check(p, VEX_TOK_IDENT)) {
                        VexToken pnm = VexParser_advance(p);
                        pr.name = VexParser_tokStr(pnm);
                    }
                } else if (VexParser_check(p, VEX_TOK_IDENT)) {
                    VexToken pty = VexParser_advance(p);
                    pr.typeName = VexParser_tokStr(pty);
                    pr.isSlice = VexParser_parsePostfixBlock(p);
                    if (VexParser_check(p, VEX_TOK_IDENT)) {
                        VexToken pnm = VexParser_advance(p);
                        pr.name = VexParser_tokStr(pnm);
                    }
                }
                i32 pdepth = 0;
                while (!VexParser_check(p, VEX_TOK_EOF)) {
                    if (VexParser_check(p, VEX_TOK_LPAREN)) {
                        pdepth = pdepth + 1;
                        (discard) VexParser_advance(p);
                    } else if (VexParser_check(p, VEX_TOK_RPAREN)) {
                        if (pdepth == 0) {
                            break;
                        }
                        pdepth = pdepth - 1;
                        (discard) VexParser_advance(p);
                    } else if (VexParser_check(p, VEX_TOK_COMMA) && pdepth == 0) {
                        break;
                    } else {
                        (discard) VexParser_advance(p);
                    }
                }
                ef.params = (VexParam*) VexCompilerArena_grow(
                    (*p).arena, ef.params,
                    ef.paramCount * sizeof(VexParam),
                    (ef.paramCount + 1u) * sizeof(VexParam));
                ef.params[ef.paramCount] = pr;
                ef.paramCount = ef.paramCount + 1u;
                (discard) VexParser_match(p, VEX_TOK_COMMA);
            }
        }
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' in extern declaration");
        if (!VexParser_match(p, VEX_TOK_SEMI)) {
            (discard) VexParser_match(p, VEX_TOK_COMMA);
        }

        eb.fns = (VexExternFn*) VexCompilerArena_grow(
            (*p).arena, eb.fns,
            eb.fnCount * sizeof(VexExternFn),
            (eb.fnCount + 1u) * sizeof(VexExternFn));
        eb.fns[eb.fnCount] = ef;
        eb.fnCount = eb.fnCount + 1u;
    }

    (discard) VexParser_expect(p, VEX_TOK_RBRACE, "expected '}' after extern block");
    (discard) VexParser_match(p, VEX_TOK_SEMI);

    if (keep) {
        (*f).externs = (VexExternBlock*) VexCompilerArena_grow(
            (*p).arena, (*f).externs,
            (*f).externCount * sizeof(VexExternBlock),
            ((*f).externCount + 1u) * sizeof(VexExternBlock));
        (*f).externs[(*f).externCount] = eb;
        (*f).externCount = (*f).externCount + 1u;
    }
}

VexAnnotUse VexParser_parseAnnotationUse(VexParser *p)
{
    VexToken tok = VexParser_advance(p);
    VexAnnotUse use;
    memset(&use, 0, sizeof(VexAnnotUse));
    use.line = tok.line;
    VexStr raw = VexParser_tokStr(tok);
    if (raw.len > 1u && raw.data[0] == '#') {
        raw.data = raw.data + 1;
        raw.len = raw.len - 1u;
    }
    if (VexParser_match(p, VEX_TOK_DOT)) {
        VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected annotation name after '.'");
        use.owner = raw;
        use.name = VexParser_tokStr(nm);
    } else {
        use.name = raw;
    }
    if (VexParser_match(p, VEX_TOK_LPAREN)) {
        use.hasArgs = true;
        bytes cap = 0u;
        if (!VexParser_check(p, VEX_TOK_RPAREN) && !VexParser_check(p, VEX_TOK_EOF)) {
            do {
                VexExpr *argExpr = VexParser_expr(p);
                bytes ai = use.argCount;
                if (ai == cap) {
                    bytes next = cap > 0u ? cap * 2u : 4u;
                    use.args = (VexExpr**) VexCompilerArena_grow(
                        (*p).arena, use.args,
                        cap * sizeof(VexExpr*),
                        next * sizeof(VexExpr*));
                    cap = next;
                }
                use.args[ai] = argExpr;
                if (argExpr) {
                    if (ai == 0u && (*argExpr).kind == VEX_EXPR_IDENT) {
                        use.firstArg = (*argExpr).as.lit;
                    }
                    if (ai < 4u && (*argExpr).kind == VEX_EXPR_INT) {
                        VexToken itok;
                        memset(&itok, 0, sizeof(VexToken));
                        itok.kind = VEX_TOK_INT;
                        itok.start = (*argExpr).as.lit.data;
                        itok.len = (*argExpr).as.lit.len;
                        u32 iv = 0u;
                        if (VexParser_parseU32Token(itok, &iv)) {
                            use.intArgs[ai] = iv;
                            use.intArgValid[ai] = true;
                        }
                    }
                }
                use.argCount = ai + 1u;
            } while (VexParser_match(p, VEX_TOK_COMMA) && !VexParser_check(p, VEX_TOK_EOF));
        }
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after annotation arguments");
    }
    return use;
}

static fn VexParser_pushAnnot(VexCompilerArena *arena, VexAnnotUse **arr, bytes *count, VexAnnotUse use)
{
    *arr = (VexAnnotUse*) VexCompilerArena_grow(
        arena, *arr,
        (*count) * sizeof(VexAnnotUse),
        ((*count) + 1u) * sizeof(VexAnnotUse));
    (*arr)[*count] = use;
    *count = (*count) + 1u;
}

static fn VexParser_pushMethod(VexParser *p, VexFile *f, VexMethod m)
{
    (*f).methods = (VexMethod*) VexCompilerArena_grow(
        (*p).arena, (*f).methods,
        (*f).methodCount * sizeof(VexMethod),
        ((*f).methodCount + 1u) * sizeof(VexMethod));
    (*f).methods[(*f).methodCount] = m;
    (*f).methodCount = (*f).methodCount + 1u;
}

static fn VexParser_implementsBlock(VexParser *p, VexFile *f)
{
    (discard) VexParser_advance(p);
    (discard) VexParser_expect(p, VEX_TOK_LBRACE, "expected '{' after '#implements'");
    while (!VexParser_check(p, VEX_TOK_RBRACE) && !VexParser_check(p, VEX_TOK_EOF)) {
        VexToken ownerTok = VexParser_expect(p, VEX_TOK_IDENT, "expected abstract class name in '#implements'");
        (discard) VexParser_expect(p, VEX_TOK_COLON_COLON, "expected '::' between class and interface method name in '#implements'");
        VexToken methTok = VexParser_expect(p, VEX_TOK_IDENT, "expected interface method name after '::' in '#implements'");
        VexImplEntry entry;
        entry.ownerClass = VexParser_tokStr(ownerTok);
        entry.methodName = VexParser_tokStr(methTok);
        entry.line = ownerTok.line;
        (*f).implEntries = (VexImplEntry*) VexCompilerArena_grow(
            (*p).arena, (*f).implEntries,
            (*f).implEntryCount * sizeof(VexImplEntry),
            ((*f).implEntryCount + 1u) * sizeof(VexImplEntry));
        (*f).implEntries[(*f).implEntryCount] = entry;
        (*f).implEntryCount = (*f).implEntryCount + 1u;
        if (!VexParser_match(p, VEX_TOK_COMMA)) {
            (discard) VexParser_match(p, VEX_TOK_SEMI);
        }
    }
    (discard) VexParser_expect(p, VEX_TOK_RBRACE, "expected '}' after '#implements' block");
    (discard) VexParser_match(p, VEX_TOK_SEMI);
}

static fn VexParser_parseClassBody(VexParser *p, VexFile *rootFile, VexFile *out, bool keepBody)
{
    if ((*p).depth >= VEX_MAX_PARSE_DEPTH) {
        VexParser_error(p, VexParser_peek(p), "maximum class nesting depth exceeded");
        return;
    }
    (*p).depth = (*p).depth + 1u;
    VexCompilerArena *arena = (*p).arena;
    string filename = (*p).filename;

    (discard) VexParser_expect(p, VEX_TOK_LBRACE, "expected '{' to open class body");

    while (!VexParser_check(p, VEX_TOK_RBRACE) && !VexParser_check(p, VEX_TOK_EOF)) {
        VexStr memDoc = VexParser_takeDoc(p);
        if (VexParser_check(p, VEX_TOK_IDENT) &&
            VexStr_equalsC(VexParser_tokStr(VexParser_peek(p)), "enum") &&
            VexParser_peekAt(p, 1u).kind == VEX_TOK_IDENT &&
            VexParser_peekAt(p, 2u).kind != VEX_TOK_LPAREN) {
            VexToken ekw = VexParser_advance(p);
            VexParser_enumFieldDecl(p, out, ekw);
            continue;
        }
        if (VexParser_check(p, VEX_TOK_IDENT) &&
            VexStr_equalsC(VexParser_tokStr(VexParser_peek(p)), "param") &&
            VexParser_peekAt(p, 1u).kind == VEX_TOK_IDENT &&
            VexParser_peekAt(p, 2u).kind == VEX_TOK_LBRACE) {
            VexToken pkw = VexParser_advance(p);
            VexParser_paramDecl(p, out, pkw);
            continue;
        }
        if (VexParser_check(p, VEX_TOK_IDENT) &&
            VexStr_equalsC(VexParser_tokStr(VexParser_peek(p)), "Annotation") &&
            (VexParser_peekAt(p, 1u).kind == VEX_TOK_DIR_ANNOTATION ||
             VexParser_peekAt(p, 1u).kind == VEX_TOK_DIR_OVERRIDE)) {
            (discard) VexParser_advance(p);
            VexParser_annotationFieldDecl(p, out, false, false);
            continue;
        }
        if (VexParser_check(p, VEX_TOK_KW_STRUCT)) {
            VexParser_structBlock(p, out, keepBody);
            continue;
        }
        if (VexParser_check(p, VEX_TOK_DIR_ANNOTATION) &&
            Annotation_is(VexParser_tokStr(VexParser_peek(p)), ANNOT_IMPLEMENTS) &&
            VexParser_peekAt(p, 1u).kind == VEX_TOK_LBRACE) {
            VexParser_implementsBlock(p, out);
            continue;
        }
        if (VexParser_check(p, VEX_TOK_DIR_ANNOTATION) &&
            VexStr_equalsC(VexParser_tokStr(VexParser_peek(p)), "#extern") &&
            (VexParser_peekAt(p, 1u).kind == VEX_TOK_STRING ||
             VexParser_peekAt(p, 1u).kind == VEX_TOK_LBRACE)) {
            VexParser_externBlock(p, out, keepBody);
            continue;
        }
        if (VexParser_check(p, VEX_TOK_IDENT) &&
            VexStr_equalsC(VexParser_tokStr(VexParser_peek(p)), "deconstruct") &&
            VexParser_peekAt(p, 1u).kind == VEX_TOK_LPAREN) {
            VexToken kw = VexParser_advance(p);
            vex_err_life_004_custom_deconstruct_self_declarations_forbidden(filename, (u32)(kw.line), (u32)(kw.col));
            (*p).hadError = true;
            VexMethod dummy;
            memset(&dummy, 0, sizeof(VexMethod));
            VexParser_paramList(p, &dummy);
            (discard) VexParser_blockStmts(p, &dummy.bodyCount);
            continue;
        }

        bool isPrimBlock = false;
        if (VexParser_check(p, VEX_TOK_DIR_ANNOTATION) &&
            Annotation_is(VexParser_tokStr(VexParser_peek(p)), ANNOT_PRIMITIVE) &&
            VexParser_peekAt(p, 1u).kind != VEX_TOK_DIR_ANNOTATION &&
            VexParser_peekAt(p, 1u).kind != VEX_TOK_DIR_OVERRIDE &&
            VexParser_peekAt(p, 1u).kind != VEX_TOK_KW_CLASS &&
            VexParser_peekAt(p, 1u).kind != VEX_TOK_KW_ABSTRACT &&
            VexParser_peekAt(p, 1u).kind != VEX_TOK_KW_PRIVATE &&
            VexParser_peekAt(p, 1u).kind != VEX_TOK_KW_INTERNAL) {
            bytes la = 2u;
            if (VexParser_peekAt(p, la).kind == VEX_TOK_LT) {
                i32 gd = 1;
                la = la + 1u;
                while (gd > 0 && VexParser_peekAt(p, la).kind != VEX_TOK_EOF) {
                    if (VexParser_peekAt(p, la).kind == VEX_TOK_LT) {
                        gd = gd + 1;
                    } else if (VexParser_peekAt(p, la).kind == VEX_TOK_GT) {
                        gd = gd - 1;
                    }
                    la = la + 1u;
                }
            }
            if (VexParser_peekAt(p, la).kind == VEX_TOK_LBRACKET &&
                VexParser_peekAt(p, la + 1u).kind == VEX_TOK_RBRACKET) {
                la = la + 2u;
            }
            bool looksLikeMethod = (VexParser_peekAt(p, la).kind == VEX_TOK_IDENT &&
                                    VexParser_peekAt(p, la + 1u).kind == VEX_TOK_LPAREN);
            if (!looksLikeMethod) {
                isPrimBlock = true;
            }
        }
        if (isPrimBlock) {
            (discard) VexParser_advance(p);
            VexToken aliasTok = VexParser_advance(p);
            if (VexParser_match(p, VEX_TOK_LT)) {
                i32 gd = 1;
                while (gd > 0 && !VexParser_check(p, VEX_TOK_EOF)) {
                    if (VexParser_match(p, VEX_TOK_LT)) {
                        gd = gd + 1;
                    } else if (VexParser_match(p, VEX_TOK_GT)) {
                        gd = gd - 1;
                    } else {
                        (discard) VexParser_advance(p);
                    }
                }
            }
            if (VexParser_check(p, VEX_TOK_LBRACE)) {
                bytes beforeFields = (*out).fieldCount;
                VexParser_fieldBlock(p, out, keepBody);
                (*out).primitiveFieldCount = (*out).fieldCount - beforeFields;
            } else {
                (discard) VexParser_match(p, VEX_TOK_SEMI);
            }
            VexStr aliasStr = VexParser_tokStr(aliasTok);
            (*out).primitiveDecls = (VexStr*) VexCompilerArena_grow(
                arena, (*out).primitiveDecls,
                (*out).primitiveDeclCount * sizeof(VexStr),
                ((*out).primitiveDeclCount + 1u) * sizeof(VexStr));
            (*out).primitiveDecls[(*out).primitiveDeclCount] = aliasStr;
            (*out).primitiveDeclCount = (*out).primitiveDeclCount + 1u;
            if ((*out).primitiveDeclCount == 1u) {
                (*out).isPrimitive = true;
                (*out).primitiveAlias = aliasStr;
            } else {
                (*out).isPrimitive = false;
                (*out).primitiveAlias.data = nullptr;
                (*out).primitiveAlias.len = 0u;
            }
            continue;
        }

        bool isOverride = false;
        bool isIntrinsic = false;
        bool isInterface = false;
        bool isExtern = false;
        VexStr externAlias;
        memset(&externAlias, 0, sizeof(VexStr));
        bool isGetter = false;
        bool isSetter = false;
        bool isPrivate = false;
        bool isInternal = false;
        bool isAbstract = false;
        bool isFinal = false;
        bool isAtomic = false;
        bool isHotcode = false;
        bool isColdcode = false;
        bool isDiscrete = false;
        u32 discreteLocalX = 0u;
        u32 discreteLocalY = 0u;
        u32 discreteLocalZ = 0u;
        bool isNotNull = false;
        bool isNonZero = false;
        bool isAbsolute = false;
        bool isExport = false;
        bool isTest = false;
        VexStr testLabel;
        memset(&testLabel, 0, sizeof(VexStr));
        bool isPrimitive = false;
        bool isScalar = false;
        bool isCloseable = false;
        VexAnnotUse *mAnnots = nullptr;
        bytes mAnnotCount = 0u;

        while (VexParser_check(p, VEX_TOK_DIR_OVERRIDE) ||
               VexParser_check(p, VEX_TOK_DIR_ANNOTATION) ||
               VexParser_check(p, VEX_TOK_KW_PRIVATE) ||
               VexParser_check(p, VEX_TOK_KW_INTERNAL) ||
               VexParser_check(p, VEX_TOK_KW_ABSTRACT)) {
            if (VexParser_match(p, VEX_TOK_DIR_OVERRIDE)) {
                isOverride = true;
            } else if (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
                if (VexStr_equalsC(VexParser_tokStr(VexParser_peek(p)), "#extern") &&
                    (VexParser_peekAt(p, 1u).kind == VEX_TOK_STRING ||
                     VexParser_peekAt(p, 1u).kind == VEX_TOK_LBRACE)) {
                    break;
                }
                VexAnnotUse use = VexParser_parseAnnotationUse(p);
                if (use.owner.len == 0u && VexStr_equalsC(use.name, "extern")) {
                    isExtern = true;
                    externAlias = use.firstArg;
                    continue;
                }
                VexParser_pushAnnot(arena, &mAnnots, &mAnnotCount, use);
                if (use.owner.len == 0u || VexStr_equalsC(use.owner, "Annotation")) {
                    switch (Annotation_findId(use.name)) {
                        case ANNOT_HOTCODE:   isHotcode = true; break;
                        case ANNOT_COLDCODE:  isColdcode = true; break;
                        case ANNOT_DISCRETE:
                            isDiscrete = true;
                            if (use.hasArgs && use.argCount > 0u) {
                                if (use.argCount >= 1u && use.intArgValid[0]) {
                                    discreteLocalX = use.intArgs[0];
                                }
                                if (use.argCount >= 2u && use.intArgValid[1]) {
                                    discreteLocalY = use.intArgs[1];
                                }
                                if (use.argCount >= 3u && use.intArgValid[2]) {
                                    discreteLocalZ = use.intArgs[2];
                                }
                            }
                            break;
                        case ANNOT_NOTNULL:   isNotNull = true; break;
                        case ANNOT_NONZERO:   isNonZero = true; break;
                        case ANNOT_ABSOLUTE:  isAbsolute = true; break;
                        case ANNOT_EXPORT:    isExport = true; break;
                        case ANNOT_FINAL:     isFinal = true; break;
                        case ANNOT_INTRINSIC: isIntrinsic = true; break;
                        case ANNOT_REFLECT: isInterface = true; break;
                        case ANNOT_GETTER:    isGetter = true; break;
                        case ANNOT_SETTER:    isSetter = true; break;
                        case ANNOT_TEST:
                            isTest = true;
                            if (use.argCount >= 1u && use.args[0] &&
                                (*use.args[0]).kind == VEX_EXPR_STRING) {
                                testLabel = (*use.args[0]).as.lit;
                            } else if (use.firstArg.len > 0u) {
                                testLabel = use.firstArg;
                            }
                            break;
                        case ANNOT_PRIMITIVE: isPrimitive = true; break;
                        case ANNOT_SCALAR:    isScalar = true; break;
                        case ANNOT_CLOSEABLE: isCloseable = true; break;
                        default: break;
                    }
                }
            } else if (VexParser_match(p, VEX_TOK_KW_PRIVATE)) {
                isPrivate = true;
            } else if (VexParser_match(p, VEX_TOK_KW_INTERNAL)) {
                isInternal = true;
            } else if (VexParser_match(p, VEX_TOK_KW_ABSTRACT)) {
                isAbstract = true;
            }
        }

        bool keepMember = keepBody && VexParser_platformMatches(mAnnots, mAnnotCount);

        if (VexParser_check(p, VEX_TOK_DIR_ANNOTATION) &&
            VexStr_equalsC(VexParser_tokStr(VexParser_peek(p)), "#extern") &&
            (VexParser_peekAt(p, 1u).kind == VEX_TOK_STRING ||
             VexParser_peekAt(p, 1u).kind == VEX_TOK_LBRACE)) {
            VexParser_externBlock(p, out, keepMember);
            continue;
        }

        if (VexParser_check(p, VEX_TOK_IDENT) &&
            VexStr_equalsC(VexParser_tokStr(VexParser_peek(p)), "Annotation") &&
            (VexParser_peekAt(p, 1u).kind == VEX_TOK_DIR_ANNOTATION ||
             VexParser_peekAt(p, 1u).kind == VEX_TOK_DIR_OVERRIDE)) {
            (discard) VexParser_advance(p);
            VexParser_annotationFieldDecl(p, out, isInternal, isPrivate);
            continue;
        }

        if (VexParser_check(p, VEX_TOK_KW_CONSTRUCT)) {
            VexToken kw = VexParser_advance(p);
            if (isAbstract || isOverride || isFinal || isAtomic || isInterface ||
                isGetter || isSetter || isNotNull || isExport || isPrimitive || isScalar || isCloseable) {
                vex_err_ctor_invalid_modifier_annotation_construct(filename, (u32)(kw.line), (u32)(kw.col));
                (*p).hadError = true;
            }
            VexMethod m;
            memset(&m, 0, sizeof(VexMethod));
            m.docComment = memDoc;
            m.name = VexParser_tokStr(kw);
            m.isConstruct = true;
            m.isIntrinsic = isIntrinsic;
            m.isPrivate = isPrivate;
            m.isInternal = isInternal;
            m.isHotcode = isHotcode;
            m.isColdcode = isColdcode;
            m.isDiscrete = isDiscrete;
            m.discreteLocalX = discreteLocalX;
            m.discreteLocalY = discreteLocalY;
            m.discreteLocalZ = discreteLocalZ;
            m.annots = mAnnots;
            m.annotCount = mAnnotCount;
            m.line = kw.line;
            VexParser_paramList(p, &m);
            if (isIntrinsic) {
                if (VexParser_match(p, VEX_TOK_SEMI)) {
                    m.body = nullptr;
                    m.bodyCount = 0u;
                } else {
                    VexParser_error(p, VexParser_peek(p), "[INTRINSIC]: #intrinsic construct must be bodyless and end with ';'");
                    m.body = VexParser_blockStmts(p, &m.bodyCount);
                }
            } else if (VexParser_match(p, VEX_TOK_SEMI)) {
                VexParser_error(p, kw, "[INTRINSIC]: bodyless construct must be marked '#intrinsic'");
                m.body = nullptr;
                m.bodyCount = 0u;
            } else {
                m.body = VexParser_blockStmts(p, &m.bodyCount);
            }
            if (keepMember) {
                VexParser_pushMethod(p, out, m);
            }
            continue;
        }

        if (VexParser_match(p, VEX_TOK_KW_CLASS)) {
            VexFile nested;
            memset(&nested, 0, sizeof(VexFile));
            nested.docComment = memDoc;
            nested.filename = (*rootFile).filename;
            nested.source = (*rootFile).source;
            nested.packageName = (*rootFile).packageName;
            nested.imports = (*rootFile).imports;
            nested.importCount = (*rootFile).importCount;
            nested.outerClassName = (*out).className;
            nested.isPrivate = isPrivate;
            nested.isInternal = isInternal;
            nested.isAbstract = isAbstract;
            nested.isFinal = isFinal;
            nested.isHotcode = isHotcode;
            nested.isColdcode = isColdcode;
            nested.isDiscrete = isDiscrete;
            nested.isPrimitive = isPrimitive;
            nested.isScalar = isScalar;
            nested.isCloseable = isCloseable;
            nested.annots = mAnnots;
            nested.annotCount = mAnnotCount;
            VexToken nname = VexParser_expect(p, VEX_TOK_IDENT, "expected nested class name");
            nested.className = VexParser_tokStr(nname);
            if (VexParser_match(p, VEX_TOK_LT)) {
                bytes gcap = 0u;
                if (!VexParser_check(p, VEX_TOK_GT)) {
                    do {
                        VexGenericBound gpBound = VexParser_parseGenericBound(p);
                        VexToken gp = VexParser_expect(p, VEX_TOK_IDENT, "expected generic type parameter");
                        bool isPack = VexParser_match(p, VEX_TOK_ELLIPSIS);
                        if (nested.genericParamCount == gcap) {
                            bytes next = gcap > 0u ? gcap * 2u : 4u;
                            nested.genericParams = (VexStr*) VexCompilerArena_grow(
                                arena, nested.genericParams,
                                gcap * sizeof(VexStr), next * sizeof(VexStr));
                            nested.genericParamBounds = (VexGenericBound*) VexCompilerArena_grow(
                                arena, nested.genericParamBounds,
                                gcap * sizeof(VexGenericBound), next * sizeof(VexGenericBound));
                            gcap = next;
                        }
                        nested.genericParams[nested.genericParamCount] = VexParser_tokStr(gp);
                        nested.genericParamBounds[nested.genericParamCount] = gpBound;
                        nested.genericParamCount = nested.genericParamCount + 1u;
                        if (isPack) {
                            nested.hasVariadicGeneric = true;
                            break;
                        }
                    } while (VexParser_match(p, VEX_TOK_COMMA));
                }
                (discard) VexParser_expect(p, VEX_TOK_GT, "expected '>' after generic type parameters");
            }
            if (VexParser_match(p, VEX_TOK_COLON)) {
                VexToken npname = VexParser_expect(p, VEX_TOK_IDENT, "expected parent class name after ':'");
                nested.parentName = VexParser_tokStr(npname);
                VexStr *pgArgs = nullptr;
                bytes pgCount = 0u;
                (discard) VexParser_parseGenericArgs(p, &pgArgs, &pgCount);
            }
            VexParser_parseClassBody(p, rootFile, &nested, keepMember);
            if (keepMember) {
                (*rootFile).nestedClasses = (VexFile*) VexCompilerArena_grow(
                    arena, (*rootFile).nestedClasses,
                    (*rootFile).nestedClassCount * sizeof(VexFile),
                    ((*rootFile).nestedClassCount + 1u) * sizeof(VexFile));
                (*rootFile).nestedClasses[(*rootFile).nestedClassCount] = nested;
                (*rootFile).nestedClassCount = (*rootFile).nestedClassCount + 1u;
            }
            continue;
        }

        if (VexParser_match(p, VEX_TOK_KW_FN)) {
            VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected function name after 'fn'");
            VexMethod m;
            memset(&m, 0, sizeof(VexMethod));
            m.docComment = memDoc;
            m.name = VexParser_tokStr(nm);
            m.isPrivate = isPrivate;
            m.isInternal = isInternal;
            m.isAbstract = isAbstract;
            m.isFinal = isFinal;
            m.isOverride = isOverride;
            m.isIntrinsic = isIntrinsic;
            m.isInterface = isInterface;
            m.isExtern = isExtern;
            m.externAlias = externAlias;
            m.isPrimitive = isPrimitive;
            m.isGetter = isGetter;
            m.isSetter = isSetter;
            m.isHotcode = isHotcode;
            m.isColdcode = isColdcode;
            m.isDiscrete = isDiscrete;
            m.discreteLocalX = discreteLocalX;
            m.discreteLocalY = discreteLocalY;
            m.discreteLocalZ = discreteLocalZ;
            m.isNotNull = isNotNull;
            m.isNonZero = isNonZero;
            m.isAbsolute = isAbsolute;
            m.isExport = isExport;
            m.isTest = isTest;
            m.testLabel = testLabel;
            m.annots = mAnnots;
            m.annotCount = mAnnotCount;
            m.line = nm.line;
            VexParser_paramList(p, &m);
            if (isExtern) {
                if (VexParser_match(p, VEX_TOK_SEMI)) {
                    m.body = nullptr;
                    m.bodyCount = 0u;
                } else {
                    VexParser_error(p, VexParser_peek(p), "[EXTERN]: #extern method must be bodyless and end with ';'");
                    m.body = VexParser_blockStmts(p, &m.bodyCount);
                }
            } else if (isIntrinsic) {
                if (VexParser_match(p, VEX_TOK_SEMI)) {
                    m.body = nullptr;
                    m.bodyCount = 0u;
                } else {
                    VexParser_error(p, VexParser_peek(p), "[INTRINSIC]: #intrinsic method must be bodyless and end with ';'");
                    m.body = VexParser_blockStmts(p, &m.bodyCount);
                }
            } else if (isAbstract && VexParser_match(p, VEX_TOK_SEMI)) {
                m.body = nullptr;
                m.bodyCount = 0u;
            } else if (VexParser_check(p, VEX_TOK_SEMI)) {
                VexParser_error(p, VexParser_advance(p), "[INTRINSIC]: bodyless method requires #intrinsic or abstract");
                m.body = nullptr;
                m.bodyCount = 0u;
            } else {
                m.body = VexParser_blockStmts(p, &m.bodyCount);
            }
            if (keepMember) {
                VexParser_pushMethod(p, out, m);
            }
            continue;
        }

        if (VexParser_check(p, VEX_TOK_IDENT)) {
            VexToken ty = VexParser_expect(p, VEX_TOK_IDENT, "expected type name");
            VexStr tyName = VexParser_parseParameterizedPrimType(p, ty);
            VexStr arrayLen;
            arrayLen.data = nullptr;
            arrayLen.len = 0u;
            VexStr *gargs = nullptr;
            bytes gcount = 0u;
            (discard) VexParser_parseGenericArgs(p, &gargs, &gcount);
            bool retIsSlice = VexParser_parsePostfixBlock(p);
            VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected member name");
            if (VexParser_check(p, VEX_TOK_LPAREN)) {
                VexMethod m;
                memset(&m, 0, sizeof(VexMethod));
                m.docComment = memDoc;
                m.returnType = tyName;
                m.returnGenericArgs = gargs;
                m.returnGenericArgCount = gcount;
                m.returnIsSlice = retIsSlice;
                m.name = VexParser_tokStr(nm);
                m.isPrivate = isPrivate;
                m.isInternal = isInternal;
                m.isAbstract = isAbstract;
                m.isFinal = isFinal;
                m.isOverride = isOverride;
                m.isIntrinsic = isIntrinsic;
                m.isInterface = isInterface;
                m.isExtern = isExtern;
                m.externAlias = externAlias;
                m.isPrimitive = isPrimitive;
                m.isGetter = isGetter;
                m.isSetter = isSetter;
                m.isHotcode = isHotcode;
                m.isColdcode = isColdcode;
                m.isDiscrete = isDiscrete;
                m.discreteLocalX = discreteLocalX;
                m.discreteLocalY = discreteLocalY;
                m.discreteLocalZ = discreteLocalZ;
                m.isNotNull = isNotNull;
                m.isNonZero = isNonZero;
                m.isAbsolute = isAbsolute;
                m.isExport = isExport;
                m.isTest = isTest;
                m.testLabel = testLabel;
                m.annots = mAnnots;
                m.annotCount = mAnnotCount;
                m.line = ty.line;
                VexParser_paramList(p, &m);
                if (isExtern) {
                    if (VexParser_match(p, VEX_TOK_SEMI)) {
                        m.body = nullptr;
                        m.bodyCount = 0u;
                    } else {
                        VexParser_error(p, VexParser_peek(p), "[EXTERN]: #extern method must be bodyless and end with ';'");
                        m.body = VexParser_blockStmts(p, &m.bodyCount);
                    }
                } else if (isIntrinsic) {
                    if (VexParser_match(p, VEX_TOK_SEMI)) {
                        m.body = nullptr;
                        m.bodyCount = 0u;
                    } else {
                        VexParser_error(p, VexParser_peek(p), "[INTRINSIC]: #intrinsic method must be bodyless and end with ';'");
                        m.body = VexParser_blockStmts(p, &m.bodyCount);
                    }
                } else if (isAbstract && VexParser_match(p, VEX_TOK_SEMI)) {
                    m.body = nullptr;
                    m.bodyCount = 0u;
                } else if (VexParser_check(p, VEX_TOK_SEMI)) {
                    VexParser_error(p, VexParser_advance(p), "[INTRINSIC]: bodyless method requires #intrinsic or abstract");
                    m.body = nullptr;
                    m.bodyCount = 0u;
                } else {
                    m.body = VexParser_blockStmts(p, &m.bodyCount);
                }
                if (keepMember) {
                    VexParser_pushMethod(p, out, m);
                }
            } else {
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
                (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after module variable");
                if (keepMember) {
                    for (bytes ci = 0u; ci < chainCount; ci++) {
                        VexModuleVar mv;
                        memset(&mv, 0, sizeof(VexModuleVar));
                        mv.typeName = VexParser_tokStr(ty);
                        mv.genericArgs = gargs;
                        mv.genericArgCount = gcount;
                        mv.name = VexParser_tokStr(chainToks[ci]);
                        mv.arrayLen = arrayLen;
                        mv.isSlice = retIsSlice;
                        mv.isFinal = isFinal;
                        mv.isAtomic = isAtomic;
                        mv.isIntrinsic = isIntrinsic;
                        mv.line = ty.line;
                        mv.init = initExpr;
                        (*out).modVars = (VexModuleVar*) VexCompilerArena_grow(
                            arena, (*out).modVars,
                            (*out).modVarCount * sizeof(VexModuleVar),
                            ((*out).modVarCount + 1u) * sizeof(VexModuleVar));
                        (*out).modVars[(*out).modVarCount] = mv;
                        (*out).modVarCount = (*out).modVarCount + 1u;
                    }
                }
            }
            continue;
        }

        VexParser_error(p, VexParser_peek(p), "unexpected token in class body");
        (discard) VexParser_advance(p);
    }

    (discard) VexParser_expect(p, VEX_TOK_RBRACE, "expected '}' to close class");
    (*p).depth = (*p).depth - 1u;
}

/**
 * Parses a lexed token stream into a VexFile AST (including nested classes).
 * @param arena    compiler arena
 * @param tokens   token list from vex_lex_all
 * @param filename source filename for diagnostics
 * @param source   raw source buffer
 * @param out      receives populated VexFile AST
 * @return true when parsing succeeded without syntax errors
 */
bool vex_parse_file(VexCompilerArena *arena, readonly VexTokenList *tokens,
                    string filename, string source, VexFile *out)
{
    memset(out, 0, sizeof(VexFile));
    (*out).filename = filename;
    (*out).source = source;

    VexParser p;
    memset(&p, 0, sizeof(VexParser));
    p.arena = arena;
    p.tokens = (*tokens).items;
    p.count = (*tokens).count;
    p.pos = 0u;
    p.depth = 0u;
    p.ternaryDepth = 0u;
    p.nextLambdaId = 1u;
    p.filename = filename;
    p.hadError = false;

    VexStr pendingDoc;
    pendingDoc.data = nullptr;
    pendingDoc.len = 0u;

    while (VexParser_check(&p, VEX_TOK_DIR_PACKAGE) ||
           VexParser_check(&p, VEX_TOK_DIR_IMPORT) ||
           VexParser_check(&p, VEX_TOK_DIR_ANNOTATION)) {
        VexStr iterDoc = VexParser_takeDoc(&p);
        if (iterDoc.len > 0u) {
            pendingDoc = iterDoc;
        }
        if (VexParser_match(&p, VEX_TOK_DIR_PACKAGE)) {
            (*out).packageName = VexParser_dottedPath(&p, nullptr);
            (discard) VexParser_match(&p, VEX_TOK_SEMI);
            pendingDoc.data = nullptr;
            pendingDoc.len = 0u;
        } else if (VexParser_match(&p, VEX_TOK_DIR_IMPORT)) {
            VexImport imp;
            memset(&imp, 0, sizeof(VexImport));
            imp.line = VexParser_peek(&p).line;
            bool isExtImp = false;
            if (VexParser_check(&p, VEX_TOK_DIR_ANNOTATION) && VexStr_equalsC(VexParser_tokStr(VexParser_peek(&p)), "#extern")) {
                (discard) VexParser_advance(&p);
                isExtImp = true;
            }
            if (isExtImp) {
                imp.isExtern = true;
                VexToken pathTok = VexParser_expect(&p, VEX_TOK_STRING, "expected quoted path after '#import #extern'");
                imp.path = VexParser_stripQuotes(pathTok);
                if (!VexParser_isSafeExternHeader(imp.path)) {
                    VexParser_error(&p, pathTok, "[FFI-001]: invalid extern import path");
                }
                imp.isVexc = VexParser_endsWithC(imp.path, ".vexc");
                if (VexParser_match(&p, VEX_TOK_COLON_COLON)) {
                    VexToken aliasTok = VexParser_expect(&p, VEX_TOK_IDENT, "expected alias identifier after '::'");
                    imp.externAlias = VexParser_tokStr(aliasTok);
                } else {
                    imp.externAlias = VexParser_pathStem(imp.path);
                }
                imp.className = imp.externAlias;
            } else {
                imp.path = VexParser_dottedPath(&p, &imp.className);
                while (VexParser_match(&p, VEX_TOK_COLON_COLON)) {
                    VexToken nseg = VexParser_expect(&p, VEX_TOK_IDENT, "expected nested class name after '::'");
                    imp.className = VexParser_tokStr(nseg);
                }
            }
            (discard) VexParser_match(&p, VEX_TOK_SEMI);
            (*out).imports = (VexImport*) VexCompilerArena_grow(
                arena, (*out).imports,
                (*out).importCount * sizeof(VexImport),
                ((*out).importCount + 1u) * sizeof(VexImport));
            (*out).imports[(*out).importCount] = imp;
            (*out).importCount = (*out).importCount + 1u;
            pendingDoc.data = nullptr;
            pendingDoc.len = 0u;
        } else {
            VexAnnotUse use = VexParser_parseAnnotationUse(&p);
            AnnotationId aid = Annotation_findId(use.name);
            if (use.owner.len == 0u && aid == ANNOT_DOCUMENT) {
                (*out).isDocument = true;
                if (pendingDoc.len > 0u) {
                    (*out).packageDoc = pendingDoc;
                }
                pendingDoc.data = nullptr;
                pendingDoc.len = 0u;
                continue;
            }
            VexParser_pushAnnot(arena, &(*out).annots, &(*out).annotCount, use);
            if (use.owner.len == 0u || VexStr_equalsC(use.owner, "Annotation")) {
                switch (aid) {
                    case ANNOT_HOTCODE:   (*out).isHotcode = true; break;
                    case ANNOT_COLDCODE:  (*out).isColdcode = true; break;
                    case ANNOT_DISCRETE:  (*out).isDiscrete = true; break;
                    case ANNOT_FINAL:     (*out).isFinal = true; break;
                    case ANNOT_PRIMITIVE: (*out).isPrimitive = true; break;
                    case ANNOT_SCALAR:    (*out).isScalar = true; break;
                    case ANNOT_CLOSEABLE: (*out).isCloseable = true; break;
                    default: break;
                }
            }
        }
    }

    VexStr postDoc = VexParser_takeDoc(&p);
    if (postDoc.len > 0u) {
        pendingDoc = postDoc;
    }
    if ((*out).isDocument && VexParser_check(&p, VEX_TOK_EOF)) {
        return !p.hadError;
    }
    (*out).docComment = pendingDoc;

    while (VexParser_check(&p, VEX_TOK_KW_PRIVATE) ||
           VexParser_check(&p, VEX_TOK_KW_INTERNAL) ||
           VexParser_check(&p, VEX_TOK_KW_ABSTRACT)) {
        if (VexParser_match(&p, VEX_TOK_KW_PRIVATE)) { (*out).isPrivate = true; }
        if (VexParser_match(&p, VEX_TOK_KW_INTERNAL)) { (*out).isInternal = true; }
        if (VexParser_match(&p, VEX_TOK_KW_ABSTRACT)) { (*out).isAbstract = true; }
    }

    (discard) VexParser_expect(&p, VEX_TOK_KW_CLASS, "expected top-level 'class'");
    VexToken cname = VexParser_expect(&p, VEX_TOK_IDENT, "expected class name");
    (*out).className = VexParser_tokStr(cname);
    if (VexParser_match(&p, VEX_TOK_LT)) {
        bytes gcap = 0u;
        if (!VexParser_check(&p, VEX_TOK_GT)) {
            do {
                VexGenericBound gpBound = VexParser_parseGenericBound(&p);
                VexToken gp = VexParser_expect(&p, VEX_TOK_IDENT, "expected generic type parameter");
                bool isPack = VexParser_match(&p, VEX_TOK_ELLIPSIS);
                if ((*out).genericParamCount == gcap) {
                    bytes next = gcap > 0u ? gcap * 2u : 4u;
                    (*out).genericParams = (VexStr*) VexCompilerArena_grow(
                        arena, (*out).genericParams,
                        gcap * sizeof(VexStr), next * sizeof(VexStr));
                    (*out).genericParamBounds = (VexGenericBound*) VexCompilerArena_grow(
                        arena, (*out).genericParamBounds,
                        gcap * sizeof(VexGenericBound), next * sizeof(VexGenericBound));
                    gcap = next;
                }
                (*out).genericParams[(*out).genericParamCount] = VexParser_tokStr(gp);
                (*out).genericParamBounds[(*out).genericParamCount] = gpBound;
                (*out).genericParamCount = (*out).genericParamCount + 1u;
                if (isPack) {
                    (*out).hasVariadicGeneric = true;
                    break;
                }
            } while (VexParser_match(&p, VEX_TOK_COMMA));
        }
        (discard) VexParser_expect(&p, VEX_TOK_GT, "expected '>' after generic type parameters");
    }
    if (VexParser_match(&p, VEX_TOK_COLON)) {
        VexToken pname = VexParser_expect(&p, VEX_TOK_IDENT, "expected parent class name after ':'");
        (*out).parentName = VexParser_tokStr(pname);
        VexStr *pgArgs = nullptr;
        bytes pgCount = 0u;
        (discard) VexParser_parseGenericArgs(&p, &pgArgs, &pgCount);
    }

    bool keepClass = VexParser_platformMatches((*out).annots, (*out).annotCount);
    VexParser_parseClassBody(&p, out, out, keepClass);
    if (!VexParser_check(&p, VEX_TOK_EOF)) {
        VexToken extra = VexParser_peek(&p);
        if (extra.kind == VEX_TOK_RBRACE) {
            VexParser_error(&p, extra, "[PARSE-BRACES]: unmatched closing brace '}' at top level");
        } else {
            VexParser_error(&p, extra, "[PARSE-TOP]: unexpected top-level token after class body (only one top-level class per file is allowed)");
        }
    }
    return !p.hadError;
}

/**
 * Prints a human-readable AST summary for a parsed VexFile.
 * @param f parsed VexFile
 */
fn vex_file_dump_ast(readonly VexFile *f)
{
    printf("File: %s\n", (*f).filename);
    if ((*f).packageName.len > 0u) {
        printf("  #package %.*s\n", (i32) (*f).packageName.len, (*f).packageName.data);
    }
    for (bytes i = 0u; i < (*f).importCount; i++) {
        printf("  #import %.*s (class %.*s)\n",
               (i32) (*f).imports[i].path.len, (*f).imports[i].path.data,
               (i32) (*f).imports[i].className.len, (*f).imports[i].className.data);
    }
    printf("  %sclass %.*s", (*f).isFinal ? "final " : "",
           (i32) (*f).className.len, (*f).className.data);
    if ((*f).parentName.len > 0u) {
        printf(" : %.*s", (i32) (*f).parentName.len, (*f).parentName.data);
    }
    printf("\n");
    if ((*f).hasStruct) {
        printf("    struct (inherits=%s, generics=%zu, %zu fields)\n",
               (*f).inheritsStruct ? "true" : "false",
               (*f).genericParamCount, (*f).fieldCount);
    }
    for (bytes i = 0u; i < (*f).methodCount; i++) {
        readonly VexMethod *m = &(*f).methods[i];
        printf("    %s%s%s%s%s%.*s %.*s(%zu params)\n",
               (*m).isIntrinsic ? "#intrinsic " : "",
               (*m).isGetter ? "#getter " : ((*m).isSetter ? "#setter " : ""),
               (*m).isOverride ? "#override " : "",
               (*m).isPrivate ? "private " : "",
               (*m).isFinal ? "final " : "",
               (i32) (*m).returnType.len, (*m).returnType.data ? (*m).returnType.data : "fn",
               (i32) (*m).name.len, (*m).name.data,
               (*m).paramCount);
    }
}
