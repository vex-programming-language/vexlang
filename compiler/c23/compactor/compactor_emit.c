#include "compactor/compactor.h"
#include "diag/diag.h"

static bool VexCompEmit_endsWithC(VexStr s, string suf)
{
    bytes sl = strlen(suf);
    if (s.len < sl) {
        return false;
    }
    return memcmp(s.data + (s.len - sl), suf, sl) == 0;
}

static fn VexCompEmit_cType(FILE *out, VexStr ty, bool isSlice)
{
    if (isSlice) {
        fprintf(out, "VexSlice_%.*s", (i32) ty.len, ty.data);
        return;
    }
    if (ty.len == 0u || VexStr_equalsC(ty, "void") || VexStr_equalsC(ty, "fn")) {
        fputs("void", out);
        return;
    }
    if (VexStr_equalsC(ty, "int")) { fputs("i32", out); return; }
    if (VexStr_equalsC(ty, "float")) { fputs("f32", out); return; }
    if (VexStr_equalsC(ty, "double")) { fputs("f64", out); return; }
    if (VexStr_equalsC(ty, "string")) { fputs("str", out); return; }
    if (VexStr_equalsC(ty, "color")) { fputs("VexColor", out); return; }
    if (VexStr_equalsC(ty, "enum")) { fputs("u32", out); return; }
    if (VexStr_equalsC(ty, "any")) { fputs("VexAny", out); return; }
    if (VexStr_equalsC(ty, "bool")) { fputs("bool", out); return; }
    if (VexStr_equalsC(ty, "bytes")) { fputs("bytes", out); return; }
    if (VexStr_equalsC(ty, "utf8")) { fputs("utf8", out); return; }
    fprintf(out, "%.*s", (i32) ty.len, ty.data);
}

static bool VexCompEmit_isVoidType(VexStr ty, bool isSlice)
{
    return !isSlice && (ty.len == 0u || VexStr_equalsC(ty, "void") || VexStr_equalsC(ty, "fn"));
}

static fn VexCompEmit_methodSig(FILE *out, readonly VexCompUnit *unit, readonly VexCompMethod *cm)
{
    VexStr prefix = (*unit).symbolPrefix.len > 0u ? (*unit).symbolPrefix : (*unit).className;
    VexStr mname = (*unit).names[(*cm).nameIdx].text;
    VexStr rty = (*unit).names[(*cm).retTypeIdx].text;
    if (((*cm).flags & VEX_CFN_PRIVATE) != 0u) {
        fputs("static ", out);
    }
    VexCompEmit_cType(out, rty, (*cm).retIsSlice);
    fprintf(out, " %.*s_%.*s(",
            (i32) prefix.len, prefix.data,
            (i32) mname.len, mname.data);
    if ((*cm).paramCount == 0u) {
        fputs("void", out);
    } else {
        for (u16 p = 0u; p < (*cm).paramCount; p++) {
            if (p > 0u) {
                fputs(", ", out);
            }
            VexStr pty = (*unit).names[(*cm).params[p].typeIdx].text;
            VexCompEmit_cType(out, pty, (*cm).params[p].isSlice);
            fprintf(out, " r%u", p);
        }
    }
    fputc(')', out);
}

static fn VexCompEmit_escapedStr(FILE *out, VexStr s)
{
    fputc('"', out);
    for (bytes i = 0u; i < s.len; i++) {
        char c = s.data[i];
        if (c == '\\' || c == '"') {
            fputc('\\', out);
            fputc(c, out);
        } else if (c == '\n') {
            fputs("\\n", out);
        } else if (c == '\t') {
            fputs("\\t", out);
        } else if (c == '\r') {
            fputs("\\r", out);
        } else {
            fputc(c, out);
        }
    }
    fputc('"', out);
}

static fn VexCompEmit_methodBody(FILE *cf, readonly VexCompUnit *unit, readonly VexCompMethod *cm)
{
    VexStr prefix = (*unit).symbolPrefix.len > 0u ? (*unit).symbolPrefix : (*unit).className;
    VexCompEmit_methodSig(cf, unit, cm);
    fputs("\n{\n", cf);

    for (u16 r = (*cm).paramCount; r < (*cm).regCount; r++) {
        VexStr rty = (*unit).names[(*cm).regTypes[r].typeIdx].text;
        bool isSlice = (*cm).regTypes[r].isSlice;
        if (!isSlice && VexStr_equalsC(rty, "string")) {
            for (u32 k = 0u; k < (*cm).instrCount; k++) {
                readonly VexCompInstr *ix = &(*cm).instrs[k];
                if ((*ix).op == (u8) VEX_OP_INDEX_GET && (*ix).dst == r) {
                    VexStr aty = (*unit).names[(*cm).regTypes[(*ix).a].typeIdx].text;
                    if (!(*cm).regTypes[(*ix).a].isSlice && VexStr_equalsC(aty, "string")) {
                        rty = VexStr_fromC("utf8");
                        break;
                    }
                }
            }
        }
        if (VexCompEmit_isVoidType(rty, isSlice)) {
            continue;
        }
        fputs("    ", cf);
        VexCompEmit_cType(cf, rty, isSlice);
        fprintf(cf, " r%u = {0};\n", r);
    }

    u16 pendingArgs[16];
    memset(pendingArgs, 0, sizeof(pendingArgs));

    for (u32 k = 0u; k < (*cm).instrCount; k++) {
        readonly VexCompInstr *ins = &(*cm).instrs[k];
        switch ((*ins).op) {
            case VEX_OP_NOP:
                break;
            case VEX_OP_CONST_I64: {
                VexStr dty = (*unit).names[(*cm).regTypes[(*ins).dst].typeIdx].text;
                fprintf(cf, "    r%u = (", (*ins).dst);
                VexCompEmit_cType(cf, dty, (*cm).regTypes[(*ins).dst].isSlice);
                fprintf(cf, ") %lldLL;\n", (long long) (*ins).imm);
                break;
            }
            case VEX_OP_CONST_F64: {
                f64 fv = 0.0;
                u64 bits = (u64) (*ins).imm;
                memcpy(&fv, &bits, sizeof(fv));
                VexStr dty = (*unit).names[(*cm).regTypes[(*ins).dst].typeIdx].text;
                fprintf(cf, "    r%u = (", (*ins).dst);
                VexCompEmit_cType(cf, dty, (*cm).regTypes[(*ins).dst].isSlice);
                fprintf(cf, ") %.17g;\n", fv);
                break;
            }
            case VEX_OP_CONST_STR: {
                VexStr sv = (*unit).names[(*ins).a].text;
                fprintf(cf, "    r%u = VEX_STR_LIT(", (*ins).dst);
                VexCompEmit_escapedStr(cf, sv);
                fputs(");\n", cf);
                break;
            }
            case VEX_OP_CONST_BOOL:
                fprintf(cf, "    r%u = %s;\n", (*ins).dst, (*ins).a != 0u ? "true" : "false");
                break;
            case VEX_OP_CONST_NULL: {
                VexStr dty = (*unit).names[(*cm).regTypes[(*ins).dst].typeIdx].text;
                fprintf(cf, "    r%u = (", (*ins).dst);
                VexCompEmit_cType(cf, dty, (*cm).regTypes[(*ins).dst].isSlice);
                fputs("){0};\n", cf);
                break;
            }
            case VEX_OP_MOV: {
                VexStr dty = (*unit).names[(*cm).regTypes[(*ins).dst].typeIdx].text;
                if (!VexCompEmit_isVoidType(dty, (*cm).regTypes[(*ins).dst].isSlice)) {
                    fprintf(cf, "    r%u = (", (*ins).dst);
                    VexCompEmit_cType(cf, dty, (*cm).regTypes[(*ins).dst].isSlice);
                    fprintf(cf, ") r%u;\n", (*ins).a);
                }
                break;
            }
            case VEX_OP_ADD:
                fprintf(cf, "    r%u = r%u + r%u;\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_SUB:
                fprintf(cf, "    r%u = r%u - r%u;\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_MUL:
                fprintf(cf, "    r%u = r%u * r%u;\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_DIV:
                fprintf(cf, "    r%u = r%u / r%u;\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_MOD:
                fprintf(cf, "    r%u = r%u %% r%u;\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_BAND:
                fprintf(cf, "    r%u = r%u & r%u;\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_BOR:
                fprintf(cf, "    r%u = r%u | r%u;\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_BXOR:
                fprintf(cf, "    r%u = r%u ^ r%u;\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_SHL:
                fprintf(cf, "    r%u = r%u << r%u;\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_SHR:
                fprintf(cf, "    r%u = r%u >> r%u;\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_NEG:
                fprintf(cf, "    r%u = -r%u;\n", (*ins).dst, (*ins).a);
                break;
            case VEX_OP_NOT:
                fprintf(cf, "    r%u = !r%u;\n", (*ins).dst, (*ins).a);
                break;
            case VEX_OP_BNOT:
                fprintf(cf, "    r%u = ~r%u;\n", (*ins).dst, (*ins).a);
                break;
            case VEX_OP_CMP_EQ:
                fprintf(cf, "    r%u = (r%u == r%u);\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_CMP_NEQ:
                fprintf(cf, "    r%u = (r%u != r%u);\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_CMP_LT:
                fprintf(cf, "    r%u = (r%u < r%u);\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_CMP_LTE:
                fprintf(cf, "    r%u = (r%u <= r%u);\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_CMP_GT:
                fprintf(cf, "    r%u = (r%u > r%u);\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_CMP_GTE:
                fprintf(cf, "    r%u = (r%u >= r%u);\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_AND:
                fprintf(cf, "    r%u = (r%u && r%u);\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_OR:
                fprintf(cf, "    r%u = (r%u || r%u);\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_CAST: {
                VexStr dty = (*unit).names[(*ins).b].text;
                fprintf(cf, "    r%u = (", (*ins).dst);
                VexCompEmit_cType(cf, dty, (*cm).regTypes[(*ins).dst].isSlice);
                fprintf(cf, ") r%u;\n", (*ins).a);
                break;
            }
            case VEX_OP_BITCAST: {
                fprintf(cf, "    memcpy(&r%u, &r%u, sizeof(r%u));\n", (*ins).dst, (*ins).a, (*ins).dst);
                break;
            }
            case VEX_OP_GET_FIELD: {
                VexStr fieldName = (*unit).names[(*ins).b].text;
                fprintf(cf, "    r%u = r%u.%.*s;\n", (*ins).dst, (*ins).a, (i32) fieldName.len, fieldName.data);
                break;
            }
            case VEX_OP_SET_FIELD: {
                VexStr fieldName = (*unit).names[(*ins).a].text;
                fprintf(cf, "    r%u.%.*s = r%u;\n", (*ins).dst, (i32) fieldName.len, fieldName.data, (*ins).b);
                break;
            }
            case VEX_OP_ALLOC_OBJ: {
                VexStr dty = (*unit).names[(*cm).regTypes[(*ins).dst].typeIdx].text;
                if (!VexCompEmit_isVoidType(dty, (*cm).regTypes[(*ins).dst].isSlice)) {
                    fprintf(cf, "    { u64 _vh = 0u; void *_vp = vex_arena_try_alloc(vex_ctx_arena(), 0x564F424AULL, sizeof(");
                    VexCompEmit_cType(cf, dty, false);
                    fprintf(cf, "), &_vh); if (_vp) { memset(_vp, 0, sizeof(");
                    VexCompEmit_cType(cf, dty, false);
                    fprintf(cf, ")); } r%u = (", (*ins).dst);
                    VexCompEmit_cType(cf, dty, false);
                    fputs("){0}; (void) _vp; }\n", cf);
                }
                break;
            }
            case VEX_OP_ALLOC_SLICE: {
                VexStr ety = (*unit).names[(*ins).a].text;
                if (ety.len == 0u) {
                    ety = (*unit).names[(*cm).regTypes[(*ins).dst].typeIdx].text;
                }
                fprintf(cf, "    { u64 _vh = 0u; bytes _vn = (bytes) r%u; bytes _vsz = _vn * sizeof(", (*ins).b);
                VexCompEmit_cType(cf, ety, false);
                fprintf(cf, "); void *_vp = _vsz > 0u ? vex_arena_try_alloc(vex_ctx_arena(), 0x56534C01ULL, _vsz, &_vh) : nullptr; if (_vp) { memset(_vp, 0, _vsz); } r%u.ptr = (", (*ins).dst);
                VexCompEmit_cType(cf, ety, false);
                fprintf(cf, " *) _vp; r%u.len = _vp ? _vn : 0u; }\n", (*ins).dst);
                break;
            }
            case VEX_OP_SECURE_ALLOC: {
                VexStr dty = (*unit).names[(*cm).regTypes[(*ins).dst].typeIdx].text;
                if (!VexCompEmit_isVoidType(dty, (*cm).regTypes[(*ins).dst].isSlice)) {
                    fprintf(cf, "    r%u = (", (*ins).dst);
                    VexCompEmit_cType(cf, dty, (*cm).regTypes[(*ins).dst].isSlice);
                    fputs("){0};\n", cf);
                }
                break;
            }
            case VEX_OP_DECONSTRUCT:
                if ((*ins).b == (u16) VEX_DECON_SECURE || (*ins).b == (u16) VEX_DECON_TRANSIENT) {
                    fprintf(cf, "    vex_secure_wipe_mem(&r%u, sizeof(r%u));\n", (*ins).a, (*ins).a);
                } else if ((*ins).b == (u16) VEX_DECON_SLICE) {
                    fprintf(cf, "    r%u.ptr = nullptr; r%u.len = 0u;\n", (*ins).a, (*ins).a);
                }
                break;
            case VEX_OP_SECURE_WIPE:
                fprintf(cf, "    vex_secure_wipe_mem(&r%u, sizeof(r%u));\n", (*ins).a, (*ins).a);
                break;
            case VEX_OP_INDEX_GET: {
                VexStr aty = (*unit).names[(*cm).regTypes[(*ins).a].typeIdx].text;
                if (!(*cm).regTypes[(*ins).a].isSlice && VexStr_equalsC(aty, "string")) {
                    fprintf(cf, "    r%u = (utf8) r%u[r%u];\n", (*ins).dst, (*ins).a, (*ins).b);
                } else {
                    fprintf(cf, "    r%u = r%u.ptr[r%u];\n", (*ins).dst, (*ins).a, (*ins).b);
                }
                break;
            }
            case VEX_OP_INDEX_SET:
                fprintf(cf, "    r%u.ptr[r%u] = r%u;\n", (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_SLICE_SUB: {
                VexStr aty = (*unit).names[(*cm).regTypes[(*ins).a].typeIdx].text;
                if (!(*cm).regTypes[(*ins).a].isSlice && VexStr_equalsC(aty, "string")) {
                    fprintf(cf,
                            "    { bytes _va = (bytes) r%u; bytes _vb = (bytes) r%u; bytes _vn = (_vb > _va) ? (_vb - _va) : 0u; u64 _vh = 0u; char *_vp = (char *) vex_arena_try_alloc(vex_ctx_arena(), 0x56535452ULL, _vn + 1u, &_vh); if (_vp) { if (_vn > 0u && r%u) { memcpy(_vp, r%u + _va, _vn); } _vp[_vn] = '\\0'; } r%u = _vp ? _vp : \"\"; }\n",
                            (*ins).b, (*ins).c, (*ins).a, (*ins).a, (*ins).dst);
                } else {
                    fprintf(cf, "    r%u.ptr = r%u.ptr + r%u; r%u.len = (bytes)(r%u - r%u);\n",
                            (*ins).dst, (*ins).a, (*ins).b, (*ins).dst, (*ins).c, (*ins).b);
                }
                break;
            }
            case VEX_OP_SLICE_LEN: {
                VexStr aty = (*unit).names[(*cm).regTypes[(*ins).a].typeIdx].text;
                if (!(*cm).regTypes[(*ins).a].isSlice && VexStr_equalsC(aty, "string")) {
                    fprintf(cf, "    r%u = (bytes) vex_str_len(r%u);\n", (*ins).dst, (*ins).a);
                } else {
                    fprintf(cf, "    r%u = (bytes) r%u.len;\n", (*ins).dst, (*ins).a);
                }
                break;
            }
            case VEX_OP_RANGE_MAKE:
                fprintf(cf, "    r%u = vex_range_make((i64) r%u, (i64) r%u);\n",
                        (*ins).dst, (*ins).a, (*ins).b);
                break;
            case VEX_OP_RANGE_START:
                fprintf(cf, "    r%u = (i64) r%u.start;\n", (*ins).dst, (*ins).a);
                break;
            case VEX_OP_RANGE_END:
                fprintf(cf, "    r%u = (i64) r%u.end;\n", (*ins).dst, (*ins).a);
                break;
            case VEX_OP_BIT_WINDOW:
                if (((*ins).flags & VEX_CIFLAG_PROVED_BOUNDS) != 0u) {
                    fprintf(cf, "    r%u = vex_bit_window_unchecked((u64) r%u, (i64) r%u, (i64) r%u);\n",
                            (*ins).dst, (*ins).a, (*ins).b, (*ins).c);
                } else {
                    fprintf(cf, "    r%u = vex_bit_window((u64) r%u, (i64) r%u, (i64) r%u, %uu, __FILE__, __LINE__);\n",
                            (*ins).dst, (*ins).a, (*ins).b, (*ins).c, (u32) (*ins).d);
                }
                break;
            case VEX_OP_GET_MODVAR:
                if ((*ins).a < (*unit).modVarCount) {
                    VexStr mvName = (*unit).names[(*unit).modVars[(*ins).a].nameIdx].text;
                    fprintf(cf, "    r%u = %.*s_mv_%.*s;\n",
                            (*ins).dst,
                            (i32) prefix.len, prefix.data,
                            (i32) mvName.len, mvName.data);
                }
                break;
            case VEX_OP_SET_MODVAR:
                if ((*ins).dst < (*unit).modVarCount) {
                    VexStr mvName = (*unit).names[(*unit).modVars[(*ins).dst].nameIdx].text;
                    fprintf(cf, "    %.*s_mv_%.*s = r%u;\n",
                            (i32) prefix.len, prefix.data,
                            (i32) mvName.len, mvName.data,
                            (*ins).a);
                }
                break;
            case VEX_OP_SECURE_READ:
                fprintf(cf, "    r%u = r%u;\n", (*ins).dst, (*ins).a);
                break;
            case VEX_OP_SECURE_WRITE:
                fprintf(cf, "    r%u = r%u;\n", (*ins).dst, (*ins).a);
                break;
            case VEX_OP_CALL_CAP:
            case VEX_OP_GPU_FROM_DISCRETE:
                break;
            case VEX_OP_TRAP:
                fprintf(cf, "    abort();\n");
                break;
            case VEX_OP_ARG:
                if ((*ins).dst < 16u) {
                    pendingArgs[(*ins).dst] = (*ins).a;
                }
                break;
            case VEX_OP_CALL_LOCAL:
            case VEX_OP_CALL_EXTERN: {
                VexStr fnName = (*unit).names[(*ins).a].text;
                VexStr dty = (*unit).names[(*cm).regTypes[(*ins).dst].typeIdx].text;
                bool isVoid = VexCompEmit_isVoidType(dty, (*cm).regTypes[(*ins).dst].isSlice);
                fputs("    ", cf);
                if (!isVoid) {
                    fprintf(cf, "r%u = ", (*ins).dst);
                }
                if ((*ins).op == (u8) VEX_OP_CALL_EXTERN) {
                    fprintf(cf, "%.*s(", (i32) fnName.len, fnName.data);
                } else {
                    fprintf(cf, "%.*s_%.*s(", (i32) prefix.len, prefix.data, (i32) fnName.len, fnName.data);
                }
                for (u16 a = 0u; a < (*ins).c && a < 16u; a++) {
                    if (a > 0u) {
                        fputs(", ", cf);
                    }
                    fprintf(cf, "r%u", pendingArgs[a]);
                }
                fputs(");\n", cf);
                break;
            }
            case VEX_OP_CALL_CLASS: {
                VexStr objName = (*unit).names[(*ins).a].text;
                VexStr mName = (*unit).names[(*ins).b].text;
                VexStr dty = (*unit).names[(*cm).regTypes[(*ins).dst].typeIdx].text;
                bool isVoid = VexCompEmit_isVoidType(dty, (*cm).regTypes[(*ins).dst].isSlice);
                fputs("    ", cf);
                if (!isVoid) {
                    fprintf(cf, "r%u = ", (*ins).dst);
                }
                VexStr targetPrefix = VexStr_equals(objName, (*unit).className) ? prefix : objName;
                fprintf(cf, "%.*s_%.*s(", (i32) targetPrefix.len, targetPrefix.data, (i32) mName.len, mName.data);
                for (u16 a = 0u; a < (*ins).d && a < 16u; a++) {
                    if (a > 0u) {
                        fputs(", ", cf);
                    }
                    fprintf(cf, "r%u", pendingArgs[a]);
                }
                fputs(");\n", cf);
                break;
            }
            case VEX_OP_CALL_BUILTIN: {
                VexStr clsName = (*unit).names[(*ins).a].text;
                VexStr mName = (*unit).names[(*ins).b].text;
                if (VexStr_equalsC(clsName, "Console") &&
                    (VexStr_equalsC(mName, "print") || VexStr_equalsC(mName, "println") ||
                     VexStr_equalsC(mName, "write"))) {
                    bool addNl = !VexStr_equalsC(mName, "write");
                    fputs("    do { ", cf);
                    for (u16 a = 0u; a < (*ins).d && a < 16u; a++) {
                        fprintf(cf, "vex_print_one(r%u); ", pendingArgs[a]);
                    }
                    if (addNl) {
                        fputs("vex_print_nl(); ", cf);
                    }
                    fputs("} while (0);\n", cf);
                } else if (VexStr_equalsC(clsName, "System")) {
                    if (VexStr_equalsC(mName, "exit") && (*ins).d == 1u) {
                        fprintf(cf, "    exit((int) r%u);\n", pendingArgs[0]);
                    } else if (VexStr_equalsC(mName, "nanoTime") || VexStr_equalsC(mName, "nanotime")) {
                        fprintf(cf, "    r%u = vex_sys_time_nanos();\n", (*ins).dst);
                    } else if (VexStr_equalsC(mName, "currentTimeMillis") || VexStr_equalsC(mName, "timeMillis")) {
                        fprintf(cf, "    r%u = vex_sys_time_millis();\n", (*ins).dst);
                    } else if (VexStr_equalsC(mName, "osName")) {
                        fprintf(cf, "    r%u = vex_sys_os_name();\n", (*ins).dst);
                    }
                } else if (VexStr_equalsC(clsName, "String")) {
                    if (VexStr_equalsC(mName, "equals") && (*ins).d == 2u) {
                        fprintf(cf, "    r%u = vex_str_eq(r%u, r%u);\n",
                                (*ins).dst, pendingArgs[0], pendingArgs[1]);
                    } else if (VexStr_equalsC(mName, "equalsIgnoreCase") && (*ins).d == 2u) {
                        fprintf(cf,
                                "    { str _sa = r%u; str _sb = r%u; bool _eq = (_sa.len == _sb.len); if (_eq && _sa.ptr != nullptr && _sb.ptr != nullptr) { for (bytes _i = 0u; _i < _sa.len; _i = _i + 1u) { u8 _ca = (u8) _sa.ptr[_i]; u8 _cb = (u8) _sb.ptr[_i]; if (_ca >= 'A' && _ca <= 'Z') { _ca = (u8)(_ca + 32u); } if (_cb >= 'A' && _cb <= 'Z') { _cb = (u8)(_cb + 32u); } if (_ca != _cb) { _eq = false; break; } } } else if (_sa.ptr != _sb.ptr) { _eq = false; } r%u = _eq; }\n",
                                pendingArgs[0], pendingArgs[1], (*ins).dst);
                    } else if (VexStr_equalsC(mName, "hasText") && (*ins).d == 1u) {
                        fprintf(cf, "    r%u = (r%u.ptr != nullptr && r%u.len > 0u);\n",
                                (*ins).dst, pendingArgs[0], pendingArgs[0]);
                    } else if (VexStr_equalsC(mName, "startsWith") && (*ins).d == 2u) {
                        fprintf(cf,
                                "    { str _s = r%u; str _p = r%u; r%u = (_s.ptr != nullptr && _p.ptr != nullptr && _p.len <= _s.len && memcmp(_s.ptr, _p.ptr, _p.len) == 0); }\n",
                                pendingArgs[0], pendingArgs[1], (*ins).dst);
                    } else if (VexStr_equalsC(mName, "endsWith") && (*ins).d == 2u) {
                        fprintf(cf,
                                "    { str _s = r%u; str _p = r%u; r%u = (_s.ptr != nullptr && _p.ptr != nullptr && _p.len <= _s.len && memcmp(_s.ptr + (_s.len - _p.len), _p.ptr, _p.len) == 0); }\n",
                                pendingArgs[0], pendingArgs[1], (*ins).dst);
                    } else if (VexStr_equalsC(mName, "contains") && (*ins).d == 2u) {
                        fprintf(cf,
                                "    r%u = vex_str_contains(r%u, r%u);\n",
                                (*ins).dst, pendingArgs[0], pendingArgs[1]);
                    }
                } else if (VexStr_equalsC(clsName, "UTF8") && (*ins).d >= 1u) {
                    if (VexStr_equalsC(mName, "toString")) {
                        fprintf(cf, "    r%u = vex_utf8_to_string(vex_ctx_arena(), r%u);\n", (*ins).dst, pendingArgs[0]);
                    } else if (VexStr_equalsC(mName, "fromString")) {
                        fprintf(cf, "    r%u = vex_utf8_from_string(vex_ctx_arena(), r%u);\n", (*ins).dst, pendingArgs[0]);
                    } else if (VexStr_equalsC(mName, "isAlpha")) {
                        fprintf(cf, "    { u8 _c = (u8) r%u; r%u = ((_c >= 'a' && _c <= 'z') || (_c >= 'A' && _c <= 'Z')); }\n",
                                pendingArgs[0], (*ins).dst);
                    } else if (VexStr_equalsC(mName, "isDigit")) {
                        fprintf(cf, "    { u8 _c = (u8) r%u; r%u = (_c >= '0' && _c <= '9'); }\n",
                                pendingArgs[0], (*ins).dst);
                    } else if (VexStr_equalsC(mName, "isHex")) {
                        fprintf(cf, "    { u8 _c = (u8) r%u; r%u = ((_c >= '0' && _c <= '9') || (_c >= 'a' && _c <= 'f') || (_c >= 'A' && _c <= 'F')); }\n",
                                pendingArgs[0], (*ins).dst);
                    } else if (VexStr_equalsC(mName, "isSpace")) {
                        fprintf(cf, "    { u8 _c = (u8) r%u; r%u = (_c == ' ' || _c == '\\t' || _c == '\\n' || _c == '\\r'); }\n",
                                pendingArgs[0], (*ins).dst);
                    } else if (VexStr_equalsC(mName, "isIdentStart")) {
                        fprintf(cf, "    { u8 _c = (u8) r%u; r%u = ((_c >= 'a' && _c <= 'z') || (_c >= 'A' && _c <= 'Z') || _c == '_'); }\n",
                                pendingArgs[0], (*ins).dst);
                    } else if (VexStr_equalsC(mName, "isIdentPart")) {
                        fprintf(cf, "    { u8 _c = (u8) r%u; r%u = ((_c >= 'a' && _c <= 'z') || (_c >= 'A' && _c <= 'Z') || (_c >= '0' && _c <= '9') || _c == '_'); }\n",
                                pendingArgs[0], (*ins).dst);
                    }
                } else if (VexStr_equalsC(clsName, "Object") && VexStr_equalsC(mName, "isNull") && (*ins).d >= 1u) {
                    u16 ar = pendingArgs[0];
                    VexStr aty = (*unit).names[(*cm).regTypes[ar].typeIdx].text;
                    if ((*cm).regTypes[ar].isSlice) {
                        fprintf(cf, "    r%u = (r%u.ptr == nullptr);\n", (*ins).dst, ar);
                    } else if (VexStr_equalsC(aty, "string")) {
                        fprintf(cf, "    r%u = (r%u.ptr == nullptr);\n", (*ins).dst, ar);
                    } else {
                        fprintf(cf, "    r%u = (r%u == 0);\n", (*ins).dst, ar);
                    }
                }
                break;
            }
            case VEX_OP_LABEL:
                fprintf(cf, "L%u:;\n", (*ins).dst);
                break;
            case VEX_OP_JMP:
                fprintf(cf, "    goto L%u;\n", (*ins).dst);
                break;
            case VEX_OP_BR_IF_FALSE:
                fprintf(cf, "    if (!r%u) { goto L%u; }\n", (*ins).a, (*ins).dst);
                break;
            case VEX_OP_RET:
                fprintf(cf, "    return r%u;\n", (*ins).a);
                break;
            case VEX_OP_RET_VOID: {
                VexStr rty = (*unit).names[(*cm).retTypeIdx].text;
                if (VexCompEmit_isVoidType(rty, (*cm).retIsSlice)) {
                    fputs("    return;\n", cf);
                } else {
                    fputs("    return (", cf);
                    VexCompEmit_cType(cf, rty, (*cm).retIsSlice);
                    fputs("){0};\n", cf);
                }
                break;
            }
            default:
                break;
        }
    }
    fputs("}\n\n", cf);
}

/**
 * Emits only the C23 header declaration file for a VexCompUnit (used for dynamic .dylib/.so externs).
 * @param unit   loaded VexCompUnit
 * @param outDir destination directory for generated C23 header
 * @return true on success
 */
bool vex_compactor_emit_c_header(readonly VexCompUnit *unit, string outDir)
{
    VexStr prefix = (*unit).symbolPrefix.len > 0u ? (*unit).symbolPrefix : (*unit).className;
    char hPath[512];
    int hl = snprintf(hPath, sizeof(hPath), "%s/vex_gen_%.*s.h", outDir, (i32) prefix.len, prefix.data);
    if (hl < 0 || (bytes) hl >= sizeof(hPath)) {
        vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "error: [COMPACTOR]: output path too long\n");
        return false;
    }

    FILE *hf = fopen(hPath, "w");
    if (!hf) {
        vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "error: [COMPACTOR]: cannot open '%s' for writing\n", hPath);
        return false;
    }
    fprintf(hf, "#ifndef VEX_GEN_%.*s_H\n#define VEX_GEN_%.*s_H\n\n",
            (i32) prefix.len, prefix.data,
            (i32) prefix.len, prefix.data);
    fputs("#include \"vex_runtime.h\"\n", hf);
    fputs("#include \"vex_os_shim.h\"\n", hf);
    fputs("#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n", hf);

    for (u32 i = 0u; i < (*unit).depCount; i++) {
        readonly VexCompDep *d = &(*unit).deps[i];
        if ((*d).kind == (u8) VEX_CDEP_FOREIGN &&
            (VexCompEmit_endsWithC((*d).path, ".h") || VexCompEmit_endsWithC((*d).path, ".hpp"))) {
            fprintf(hf, "#include <%.*s>\n", (i32) (*d).path.len, (*d).path.data);
        } else if ((*d).kind == (u8) VEX_CDEP_VEXC) {
            VexStr inc = (*d).targetPrefix.len > 0u ? (*d).targetPrefix : (*d).alias;
            if (inc.len > 0u) {
                fprintf(hf, "#include \"vex_gen_%.*s.h\"\n", (i32) inc.len, inc.data);
            }
        }
    }
    fputc('\n', hf);

    if (((*unit).flags & VEX_CUNIT_HAS_STRUCT) != 0u && (*unit).fieldCount > 0u) {
        fprintf(hf, "typedef struct %.*s {\n", (i32) prefix.len, prefix.data);
        for (u32 i = 0u; i < (*unit).fieldCount; i++) {
            VexStr fty = (*unit).names[(*unit).fields[i].typeIdx].text;
            VexStr fnm = (*unit).names[(*unit).fields[i].nameIdx].text;
            fputs("    ", hf);
            VexCompEmit_cType(hf, fty, (*unit).fields[i].isSlice);
            fprintf(hf, " %.*s;\n", (i32) fnm.len, fnm.data);
        }
        fprintf(hf, "} %.*s;\n\n", (i32) prefix.len, prefix.data);
    }

    for (u32 m = 0u; m < (*unit).methodCount; m++) {
        readonly VexCompMethod *cm = &(*unit).methods[m];
        if (((*cm).flags & (VEX_CFN_PRIVATE | VEX_CFN_EXTERN | VEX_CFN_INTRINSIC)) != 0u) {
            continue;
        }
        VexCompEmit_methodSig(hf, unit, cm);
        fputs(";\n", hf);
    }
    fputs("\n#endif\n", hf);
    fclose(hf);
    return true;
}

/**
 * Lowers a VexCompUnit into thin C23 header and source files in outDir.
 * @param unit     loaded VexCompUnit
 * @param outDir   destination directory for generated C23 files
 * @param emitMain true to emit C int main() if the unit defines static main()
 * @return true on success
 */
bool vex_compactor_emit_c(readonly VexCompUnit *unit, string outDir, bool emitMain)
{
    if (!vex_compactor_emit_c_header(unit, outDir)) {
        return false;
    }

    VexStr prefix = (*unit).symbolPrefix.len > 0u ? (*unit).symbolPrefix : (*unit).className;
    char cPath[512];
    int cl = snprintf(cPath, sizeof(cPath), "%s/vex_gen_%.*s.c", outDir, (i32) prefix.len, prefix.data);
    if (cl < 0 || (bytes) cl >= sizeof(cPath)) {
        vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "error: [COMPACTOR]: output path too long\n");
        return false;
    }

    FILE *cf = fopen(cPath, "w");
    if (!cf) {
        vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "error: [COMPACTOR]: cannot open '%s' for writing\n", cPath);
        return false;
    }
    fprintf(cf, "#include \"vex_gen_%.*s.h\"\n\n", (i32) prefix.len, prefix.data);

    for (u32 mv = 0u; mv < (*unit).modVarCount; mv++) {
        VexStr mty = (*unit).names[(*unit).modVars[mv].typeIdx].text;
        VexStr mnm = (*unit).names[(*unit).modVars[mv].nameIdx].text;
        fputs("static ", cf);
        VexCompEmit_cType(cf, mty, false);
        fprintf(cf, " %.*s_mv_%.*s = (", (i32) prefix.len, prefix.data, (i32) mnm.len, mnm.data);
        VexCompEmit_cType(cf, mty, false);
        fprintf(cf, ") %lldLL;\n", (long long) (*unit).modVars[mv].initImm);
    }
    if ((*unit).modVarCount > 0u) {
        fputc('\n', cf);
    }

    for (u32 m = 0u; m < (*unit).methodCount; m++) {
        readonly VexCompMethod *cm = &(*unit).methods[m];
        if (((*cm).flags & VEX_CFN_PRIVATE) == 0u ||
            ((*cm).flags & (VEX_CFN_EXTERN | VEX_CFN_INTRINSIC)) != 0u) {
            continue;
        }
        VexCompEmit_methodSig(cf, unit, cm);
        fputs(";\n", cf);
    }
    fputc('\n', cf);

    readonly VexCompMethod *mainMeth = nullptr;
    for (u32 m = 0u; m < (*unit).methodCount; m++) {
        readonly VexCompMethod *cm = &(*unit).methods[m];
        if (((*cm).flags & (VEX_CFN_EXTERN | VEX_CFN_INTRINSIC)) != 0u) {
            continue;
        }
        VexStr mname = (*unit).names[(*cm).nameIdx].text;
        if (emitMain && ((*cm).flags & VEX_CFN_HAS_SELF) == 0u && VexStr_equalsC(mname, "main")) {
            mainMeth = cm;
        }
        VexCompEmit_methodBody(cf, unit, cm);
    }

    if (mainMeth) {
        VexStr rty = (*unit).names[(*mainMeth).retTypeIdx].text;
        bool hasRet = !VexCompEmit_isVoidType(rty, (*mainMeth).retIsSlice);
        fputs("int main(void)\n{\n    vex_runtime_init();\n", cf);
        fputs("    VexArena *vex_main_arena = vex_arena_create((bytes) 64u * 1024u * 1024u, (bytes) 4096u);\n", cf);
        fputs("    VexContext vex_prev = vex_ctx_push(vex_main_arena);\n", cf);
        if (hasRet) {
            fprintf(cf, "    i32 vex_rc = (i32) %.*s_main();\n", (i32) prefix.len, prefix.data);
            fputs("    vex_ctx_pop(vex_prev);\n    vex_arena_destroy(vex_main_arena);\n", cf);
            fputs("    vex_runtime_shutdown();\n    return (int) vex_rc;\n}\n", cf);
        } else {
            fprintf(cf, "    %.*s_main();\n", (i32) prefix.len, prefix.data);
            fputs("    vex_ctx_pop(vex_prev);\n    vex_arena_destroy(vex_main_arena);\n", cf);
            fputs("    vex_runtime_shutdown();\n    return 0;\n}\n", cf);
        }
    }

    fclose(cf);
    return true;
}
