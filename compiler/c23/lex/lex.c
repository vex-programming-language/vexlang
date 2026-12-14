#include "lex/lex.h"

#include <ctype.h>

static bool VexLex_push(VexCompilerArena *arena, VexTokenList *list, VexToken tok)
{
    if ((*list).count == (*list).cap) {
        bytes next = (*list).cap > 0u ? (*list).cap * 2u : 128u;
        VexToken *grown = (VexToken*) VexCompilerArena_grow(
            arena,
            (*list).items,
            (*list).cap * sizeof(VexToken),
            next * sizeof(VexToken));
        if (!grown) {
            return false;
        }
        (*list).items = grown;
        (*list).cap = next;
    }

    (*list).items[(*list).count] = tok;
    (*list).count = (*list).count + 1u;
    return true;
}

static VexTokenKind VexLex_classifyIdent(string s, bytes len)
{
    return Grammar_classifyIdent(s, len);
}

static VexToken VexLex_makeToken(VexTokenKind kind, string start, bytes len, u32 line, u32 col)
{
    VexToken tok;
    tok.kind = kind;
    tok.start = start;
    tok.len = len;
    tok.line = line;
    tok.col = col;
    return tok;
}

/**
 * Validates an escape sequence starting at backslash `p` within `[p, end)`.
 * Advances `*ioPtr` and `*ioCol` past the escape sequence.
 * @param ioPtr    in/out cursor pointing at '\\'
 * @param end      end of source buffer
 * @param line     current 1-based line
 * @param ioCol    in/out 1-based column
 * @param filename source filename for diagnostics
 * @return true when escape sequence is valid
 */
static bool VexLex_scanEscape(string *ioPtr, string end, u32 line, u32 *ioCol, string filename)
{
    string p = *ioPtr;
    u32 startCol = *ioCol;
    if (p + 1 >= end) {
        vex_err_lex_014_truncated_escape_sequence(filename, (u32)(line), (u32)(startCol));
        *ioPtr = p + 1;
        *ioCol = *ioCol + 1u;
        return false;
    }
    char esc = p[1];
    if (esc == 'n' || esc == 'r' || esc == 't' || esc == '\\' ||
        esc == '"' || esc == '\'' || esc == '0' || esc == 'a' ||
        esc == 'b' || esc == 'f' || esc == 'v') {
        *ioPtr = p + 2;
        *ioCol = *ioCol + 2u;
        return true;
    }
    if (esc == 'x') {
        if (p + 3 < end && isxdigit((unsigned char) p[2]) && isxdigit((unsigned char) p[3])) {
            *ioPtr = p + 4;
            *ioCol = *ioCol + 4u;
            return true;
        }
        vex_err_lex_014_invalid_hex_escape_expected_hex(filename, (u32)(line), (u32)(startCol));
        *ioPtr = p + 2;
        *ioCol = *ioCol + 2u;
        return false;
    }
    if (esc == 'u') {
        if (p + 2 < end && p[2] == '{') {
            string q = p + 3;
            u32 digits = 0u;
            u32 cp = 0u;
            bool overflow = false;
            while (q < end && isxdigit((unsigned char) *q)) {
                u32 d = (*q >= '0' && *q <= '9') ? (u32) (*q - '0')
                      : ((*q >= 'a' && *q <= 'f') ? (u32) (*q - 'a' + 10)
                                                  : (u32) (*q - 'A' + 10));
                if (digits < 8u) {
                    cp = (cp << 4) | d;
                } else {
                    overflow = true;
                }
                digits = digits + 1u;
                q = q + 1;
            }
            if (q < end && *q == '}' && digits >= 1u && digits <= 6u && !overflow && cp <= 0x10FFFFu) {
                bytes adv = (bytes) ((q + 1) - p);
                *ioPtr = q + 1;
                *ioCol = *ioCol + (u32) adv;
                return true;
            }
            vex_err_lex_014_invalid_unicode_escape(filename, (u32)(line), (u32)(startCol));
            if (q < end && *q == '}') {
                q = q + 1;
            }
            *ioCol = *ioCol + (u32) (q - p);
            *ioPtr = q;
            return false;
        }
        vex_err_lex_014_invalid_unicode_escape_expected(filename, (u32)(line), (u32)(startCol));
        *ioPtr = p + 2;
        *ioCol = *ioCol + 2u;
        return false;
    }
    vex_err_lex_014_invalid_escape_sequence(filename, (u32)(line), (u32)(startCol), (char)(esc));
    *ioPtr = p + 2;
    *ioCol = *ioCol + 2u;
    return false;
}

/**
 * Lexes a complete vexlang source buffer into an arena-backed token list.
 * Enforces LEX-008, LEX-009, LEX-010, LEX-011, LEX-012, LEX-014, LEX-015,
 * and LEX-016.
 * @param arena    compiler arena
 * @param src      UTF-8 source text buffer
 * @param srcLen   exact byte length of src
 * @param filename source filename for diagnostics
 * @param out      receives token list
 * @return true when lexing succeeded with no errors
 */
bool vex_lex_all(VexCompilerArena *arena, string src, bytes srcLen, string filename, VexTokenList *out)
{
    memset(out, 0, sizeof(VexTokenList));
    string p = src;
    string end = src + srcLen;
    u32 line = 1u;
    u32 col = 1u;
    bool ok = true;

    if (srcLen >= 3u && (u8) p[0] == 0xEFu && (u8) p[1] == 0xBBu && (u8) p[2] == 0xBFu) {
        p = p + 3;
    }

    while (p < end) {
        char c = *p;

        if (c == '\0') {
            vex_err_lex_011_embedded_nul_byte_source_file(filename, (u32)(line), (u32)(col));
            ok = false;
            p = p + 1;
            col = col + 1u;
            continue;
        }

        if (c == ' ' || c == '\t' || c == '\r') {
            p = p + 1;
            col = col + 1u;
            continue;
        }

        if (c == '\n') {
            p = p + 1;
            line = line + 1u;
            col = 1u;
            continue;
        }

        if (c == '/' && p + 1 < end && p[1] == '/') {
            p = p + 2;
            col = col + 2u;
            while (p < end && *p != '\n') {
                if (*p == '\0') {
                    vex_err_lex_011_embedded_nul_byte_comment(filename, (u32)(line), (u32)(col));
                    ok = false;
                }
                p = p + 1;
                col = col + 1u;
            }
            continue;
        }

        if (c == '/' && p + 1 < end && p[1] == '*') {
            string openStart = p;
            u32 openLine = line;
            u32 openCol = col;
            bool isDoc = (p + 2 < end && p[2] == '*' && !(p + 3 < end && p[3] == '/'));
            p = p + 2;
            col = col + 2u;
            bool closed = false;
            while (p < end) {
                if (p + 1 < end && p[0] == '*' && p[1] == '/') {
                    p = p + 2;
                    col = col + 2u;
                    closed = true;
                    break;
                }
                if (*p == '\0') {
                    vex_err_lex_011_embedded_nul_byte_block_comment(filename, (u32)(line), (u32)(col));
                    ok = false;
                }
                if (*p == '\n') {
                    line = line + 1u;
                    col = 1u;
                } else {
                    col = col + 1u;
                }
                p = p + 1;
            }
            if (!closed) {
                vex_err_lex_010_unterminated_block_comment(filename, (u32)(openLine), (u32)(openCol));
                ok = false;
            } else if (isDoc) {
                if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_DOC_COMMENT, openStart, (bytes) (p - openStart), openLine, openCol))) {
                    return false;
                }
            }
            continue;
        }

        string start = p;
        u32 startLine = line;
        u32 startCol = col;

        if (c == '#') {
            p = p + 1;
            col = col + 1u;
            string name = p;
            while (p < end && (isalnum((unsigned char) *p) || *p == '_')) {
                p = p + 1;
                col = col + 1u;
            }
            bytes nlen = (bytes) (p - name);
            VexTokenKind kind = VEX_TOK_DIR_ANNOTATION;
            readonly KeywordRule *dirRule = Grammar_findDirective(name, nlen);
            if (dirRule) {
                kind = (*dirRule).token;
            } else if (nlen == 0u) {
                vex_err_lex_012_expected_directive_annotation_name_after(filename, (u32)(startLine), (u32)(startCol));
                kind = VEX_TOK_ERROR;
                ok = false;
            }
            if (!VexLex_push(arena, out, VexLex_makeToken(kind, start, (bytes) (p - start), startLine, startCol))) {
                return false;
            }
            continue;
        }

        if (c == '"') {
            p = p + 1;
            col = col + 1u;
            while (p < end && *p != '"' && *p != '\n' && *p != '\r') {
                if (*p == '\0') {
                    vex_err_lex_011_embedded_nul_byte_string_literal(filename, (u32)(line), (u32)(col));
                    ok = false;
                    p = p + 1;
                    col = col + 1u;
                    continue;
                }
                if (*p == '\\' && p + 1 < end) {
                    if (p[1] == '\n') {
                        p = p + 2;
                        line = line + 1u;
                        col = 1u;
                        continue;
                    }
                    if (p[1] == '\r') {
                        break;
                    }
                    if (!VexLex_scanEscape(&p, end, line, &col, filename)) {
                        ok = false;
                    }
                    continue;
                }
                col = col + 1u;
                p = p + 1;
            }
            if (p >= end || *p != '"') {
                vex_err_lex_010_unterminated_string_literal(filename, (u32)(startLine), (u32)(startCol));
                ok = false;
                if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_ERROR, start, (bytes) (p - start), startLine, startCol))) {
                    return false;
                }
                continue;
            }
            p = p + 1;
            col = col + 1u;
            if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_STRING, start, (bytes) (p - start), startLine, startCol))) {
                return false;
            }
            continue;
        }

        if (c == '\'') {
            p = p + 1;
            col = col + 1u;
            u32 cpCount = 0u;
            bool charBad = false;
            while (p < end && *p != '\'' && *p != '\n' && *p != '\r') {
                if (*p == '\0') {
                    vex_err_lex_011_embedded_nul_byte_char_literal(filename, (u32)(line), (u32)(col));
                    ok = false;
                    charBad = true;
                    p = p + 1;
                    col = col + 1u;
                    continue;
                }
                if (*p == '\\') {
                    if (!VexLex_scanEscape(&p, end, line, &col, filename)) {
                        ok = false;
                        charBad = true;
                    }
                    cpCount = cpCount + 1u;
                    continue;
                }
                u8 b0 = (u8) *p;
                bytes seqLen = 1u;
                if ((b0 & 0x80u) == 0u) {
                    seqLen = 1u;
                } else if ((b0 & 0xE0u) == 0xC0u) {
                    seqLen = 2u;
                } else if ((b0 & 0xF0u) == 0xE0u) {
                    seqLen = 3u;
                } else if ((b0 & 0xF8u) == 0xF0u) {
                    seqLen = 4u;
                }
                if (p + seqLen > end) {
                    seqLen = (bytes) (end - p);
                }
                p = p + seqLen;
                col = col + (u32) seqLen;
                cpCount = cpCount + 1u;
            }
            if (p >= end || *p != '\'') {
                vex_err_lex_010_unterminated_char_literal(filename, (u32)(startLine), (u32)(startCol));
                ok = false;
                if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_ERROR, start, (bytes) (p - start), startLine, startCol))) {
                    return false;
                }
                continue;
            }
            p = p + 1;
            col = col + 1u;
            if (cpCount > 1u) {
                vex_err_lex_015_character_literal_must_contain_exactly(filename, (u32)(startLine), (u32)(startCol), (u32)(cpCount));
                ok = false;
                charBad = true;
            }
            VexTokenKind ckind = charBad ? VEX_TOK_ERROR : VEX_TOK_CHAR;
            if (!VexLex_push(arena, out, VexLex_makeToken(ckind, start, (bytes) (p - start), startLine, startCol))) {
                return false;
            }
            continue;
        }

        if (isdigit((unsigned char) c)) {
            bool isFloat = false;
            bool badNum = false;
            string badNumMsg = nullptr;
            if (c == '0' && p + 1 < end && (p[1] == 'x' || p[1] == 'X')) {
                p = p + 2;
                col = col + 2u;
                bytes digits = 0u;
                bool prevUs = false;
                if (p < end && *p == '_') {
                    badNum = true;
                    badNumMsg = "underscore cannot immediately follow '0x' prefix";
                }
                while (p < end && (isxdigit((unsigned char) *p) || *p == '_')) {
                    if (*p == '_') {
                        if (prevUs) {
                            badNum = true;
                            badNumMsg = "consecutive underscores in numeric literal";
                        }
                        prevUs = true;
                    } else {
                        digits = digits + 1u;
                        prevUs = false;
                    }
                    p = p + 1;
                    col = col + 1u;
                }
                if (digits == 0u) {
                    badNum = true;
                    badNumMsg = "hex literal requires at least one hex digit";
                } else if (prevUs) {
                    badNum = true;
                    badNumMsg = "trailing underscore in numeric literal";
                }
            } else if (c == '0' && p + 1 < end && (p[1] == 'b' || p[1] == 'B')) {
                p = p + 2;
                col = col + 2u;
                bytes digits = 0u;
                bool prevUs = false;
                if (p < end && *p == '_') {
                    badNum = true;
                    badNumMsg = "underscore cannot immediately follow '0b' prefix";
                }
                while (p < end && (*p == '0' || *p == '1' || *p == '_')) {
                    if (*p == '_') {
                        if (prevUs) {
                            badNum = true;
                            badNumMsg = "consecutive underscores in numeric literal";
                        }
                        prevUs = true;
                    } else {
                        digits = digits + 1u;
                        prevUs = false;
                    }
                    p = p + 1;
                    col = col + 1u;
                }
                if (digits == 0u) {
                    badNum = true;
                    badNumMsg = "binary literal requires at least one binary digit";
                } else if (prevUs) {
                    badNum = true;
                    badNumMsg = "trailing underscore in numeric literal";
                }
            } else {
                bool leadingZero = (c == '0' && p + 1 < end && (isdigit((unsigned char) p[1]) || p[1] == '_'));
                bool prevUs = false;
                while (p < end && (isdigit((unsigned char) *p) || *p == '_')) {
                    if (*p == '_') {
                        if (prevUs) {
                            badNum = true;
                            badNumMsg = "consecutive underscores in numeric literal";
                        }
                        prevUs = true;
                    } else {
                        prevUs = false;
                    }
                    p = p + 1;
                    col = col + 1u;
                }
                if (prevUs) {
                    badNum = true;
                    badNumMsg = "trailing underscore in numeric literal";
                }
                if (p + 1 < end && *p == '.' && (isdigit((unsigned char) p[1]) || p[1] == '_')) {
                    isFloat = true;
                    if (p[1] == '_') {
                        badNum = true;
                        badNumMsg = "underscore cannot immediately follow decimal point";
                    }
                    p = p + 1;
                    col = col + 1u;
                    bool fracUs = false;
                    while (p < end && (isdigit((unsigned char) *p) || *p == '_')) {
                        if (*p == '_') {
                            if (fracUs) {
                                badNum = true;
                                badNumMsg = "consecutive underscores in numeric literal";
                            }
                            fracUs = true;
                        } else {
                            fracUs = false;
                        }
                        p = p + 1;
                        col = col + 1u;
                    }
                    if (fracUs) {
                        badNum = true;
                        badNumMsg = "trailing underscore in numeric literal";
                    }
                }
                if (p < end && (*p == 'e' || *p == 'E')) {
                    isFloat = true;
                    p = p + 1;
                    col = col + 1u;
                    if (p < end && (*p == '+' || *p == '-')) {
                        p = p + 1;
                        col = col + 1u;
                    }
                    if (p >= end || !isdigit((unsigned char) *p)) {
                        badNum = true;
                        badNumMsg = "malformed float exponent";
                        while (p < end && (isalnum((unsigned char) *p) || *p == '_')) {
                            p = p + 1;
                            col = col + 1u;
                        }
                    } else {
                        bool expUs = false;
                        while (p < end && (isdigit((unsigned char) *p) || *p == '_')) {
                            if (*p == '_') {
                                if (expUs) {
                                    badNum = true;
                                    badNumMsg = "consecutive underscores in numeric literal";
                                }
                                expUs = true;
                            } else {
                                expUs = false;
                            }
                            p = p + 1;
                            col = col + 1u;
                        }
                        if (expUs) {
                            badNum = true;
                            badNumMsg = "trailing underscore in numeric literal";
                        }
                    }
                }
                if (!isFloat && leadingZero && !badNum) {
                    badNum = true;
                    badNumMsg = "leading zeros are forbidden in decimal integer literals";
                }
                if (isFloat && p < end && (*p == 'f' || *p == 'F' || *p == 'd' || *p == 'D')) {
                    p = p + 1;
                    col = col + 1u;
                }
            }
            if (badNum) {
                vex_err_lex_009_diag(filename, (u32)(startLine), (u32)(startCol), badNumMsg ? badNumMsg : "malformed numeric literal");
                ok = false;
            }
            VexTokenKind kind = badNum ? VEX_TOK_ERROR : (isFloat ? VEX_TOK_FLOAT : VEX_TOK_INT);
            if (!VexLex_push(arena, out, VexLex_makeToken(kind, start, (bytes) (p - start), startLine, startCol))) {
                return false;
            }
            continue;
        }

        if (isalpha((unsigned char) c) || c == '_') {
            while (p < end && (isalnum((unsigned char) *p) || *p == '_')) {
                p = p + 1;
                col = col + 1u;
            }
            bytes len = (bytes) (p - start);
            VexTokenKind kind = VexLex_classifyIdent(start, len);
            if (!VexLex_push(arena, out, VexLex_makeToken(kind, start, len, startLine, startCol))) {
                return false;
            }
            continue;
        }

        readonly OperatorRule *opRule = Operator_matchLongest(p, (bytes) (end - p));
        if (opRule) {
            bytes opLen = (bytes) (*opRule).len;
            p = p + opLen;
            col = col + (u32) opLen;
            if (!VexLex_push(arena, out, VexLex_makeToken((*opRule).token, start, opLen, startLine, startCol))) {
                return false;
            }
            continue;
        }

        if ((unsigned char) c >= 128u) {
            vex_err_lex_016_non_ascii_byte_0x_outside(filename, (u32)(startLine), (u32)(startCol), (u32)((unsigned int) (unsigned char) c));
        } else {
            vex_err_lex_012_unexpected_character_identifiers_may_only(filename, (u32)(startLine), (u32)(startCol), (char)(c));
        }
        ok = false;
        p = p + 1;
        col = col + 1u;
        if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_ERROR, start, 1u, startLine, startCol))) {
            return false;
        }
    }

    if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_EOF, p, 0u, line, col))) {
        return false;
    }

    return ok;
}

/**
 * Returns a human-readable display string for a token kind.
 * @param kind token kind enum
 * @return static string spelling
 */
string vex_token_kind_name(VexTokenKind kind)
{
    return Operator_tokenDisplayName(kind);
}

string vex_tok_op_str(VexTokenKind op)
{
    return Operator_emitSpelling(op);
}

string vex_tok_compound_bin_str(VexTokenKind op)
{
    return Operator_compoundBaseSpelling(op);
}

bool vex_tok_is_assign(VexTokenKind op)
{
    return Operator_isAssign(op);
}
