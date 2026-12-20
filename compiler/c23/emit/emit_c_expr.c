#include "emit/emit_c.h"
#include <sys/stat.h>

/**
 * Emits a zero-allocation null check expression matching Object.isNull semantics.
 *
 * @param ctx emitter context
 * @param arg expression to test for null
 */
static void VexEmit_emitSingleNullCheck(VexEmitCtx *ctx, readonly VexExpr *arg)
{
    FILE *out = (*ctx).out;
    VexStr hty;
    VexStr sly;
    if (VexEmit_exprIsClassHandle(ctx, arg, &hty)) {
        fputc('(', out);
        VexEmit_expr(ctx, arg);
        fputs(".ptr == nullptr || ", out);
        VexEmit_expr(ctx, arg);
        fputs(".id == 0u)", out);
    } else if (VexEmit_exprIsSlice(ctx, arg, &sly) || VexEmit_exprIsString(ctx, arg)) {
        fputs("((", out);
        VexEmit_emitExprUnwrapped(ctx, arg);
        fputs(").ptr == nullptr)", out);
    } else {
        bool isSl = false;
        VexStr at = VexEmit_inferExprType(ctx, arg, &isSl);
        if (VexStr_equalsC(at, "any")) {
            fputc('(', out);
            VexEmit_expr(ctx, arg);
            fputs(".ptr == nullptr)", out);
        } else {
            fputs("((", out);
            VexEmit_expr(ctx, arg);
            fputs(") == nullptr)", out);
        }
    }
}

static bool VexEmit_tryEmitMathIntrinsic(VexEmitCtx *ctx, readonly VexMethod *m,
                                         VexExpr *readonly *args, bytes argCount)
{
    if (!m || !(*m).isIntrinsic || (*m).paramCount == 0u) {
        return false;
    }
    VexStr pty = (*m).params[0].typeName;
    bool isF16 = VexStr_equalsC(pty, "f16");
    bool isB16 = VexStr_equalsC(pty, "b16");
    bool isF32 = VexStr_equalsC(pty, "f32");
    bool isF64 = VexStr_equalsC(pty, "f64");
    if (!isF16 && !isB16 && !isF32 && !isF64) {
        return false;
    }
    struct VexMathIntrEntry {
        string name;
        string fn32;
        string fn64;
    };
    static readonly struct VexMathIntrEntry table[] = {
        { "sin",        "sinf",                   "sin"                   },
        { "cos",        "cosf",                   "cos"                   },
        { "tan",        "tanf",                   "tan"                   },
        { "tanh",       "tanhf",                  "tanh"                  },
        { "asin",       "asinf",                  "asin"                  },
        { "acos",       "acosf",                  "acos"                  },
        { "atan",       "atanf",                  "atan"                  },
        { "atan2",      "atan2f",                 "atan2"                 },
        { "sqrt",       "sqrtf",                  "sqrt"                  },
        { "invSqrt",    "vex_math_invsqrt_f32",   "vex_math_invsqrt_f64"  },
        { "pow",        "powf",                   "pow"                   },
        { "exp",        "expf",                   "exp"                   },
        { "log",        "logf",                   "log"                   },
        { "abs",        "fabsf",                  "fabs"                  },
        { "floor",      "floorf",                 "floor"                 },
        { "ceil",       "ceilf",                  "ceil"                  },
        { "round",      "roundf",                 "round"                 },
        { "trunc",      "truncf",                 "trunc"                 },
        { "min",        "vex_math_min_f32",       "vex_math_min_f64"      },
        { "max",        "vex_math_max_f32",       "vex_math_max_f64"      },
        { "clamp",      "vex_math_clamp_f32",     "vex_math_clamp_f64"    },
        { "lerp",       "vex_math_lerp_f32",      "vex_math_lerp_f64"     },
        { "sign",       "vex_math_sign_f32",      "vex_math_sign_f64"     },
        { "smoothstep", "vex_math_smoothstep_f32","vex_math_smoothstep_f64"},
        { "roundi",     "vex_math_roundi_f32",    nullptr                 },
        { "roundl",     nullptr,                  "vex_math_roundl_f64"   }
    };
    string cFn = nullptr;
    for (bytes i = 0u; i < sizeof(table) / sizeof(table[0]); i++) {
        if (VexStr_equalsC((*m).name, table[i].name)) {
            cFn = isF64 ? table[i].fn64 : table[i].fn32;
            break;
        }
    }
    if (!cFn) {
        return false;
    }
    FILE *out = (*ctx).out;
    if (isF16) {
        fputs("((f16) ", out);
    } else if (isB16) {
        fputs("((b16) ", out);
    }
    fputs(cFn, out);
    fputc('(', out);
    for (bytes i = 0u; i < argCount; i++) {
        if (i > 0u) {
            fputs(", ", out);
        }
        if (isF16 || isB16) {
            fputs("(f32)(", out);
            VexEmit_emitExprUnwrapped(ctx, args[i]);
            fputc(')', out);
        } else {
            VexEmit_emitExprUnwrapped(ctx, args[i]);
        }
    }
    fputc(')', out);
    if (isF16 || isB16) {
        fputc(')', out);
    }
    return true;
}

static u32 VexEmit_bitLaneWidth(VexStr ty);

fn VexEmit_emitBitCastExpr(VexEmitCtx *ctx, VexStr dstTy, readonly VexExpr *srcExpr)
{
    FILE *out = (*ctx).out;
    readonly VexExpr *inner = srcExpr;
    while (inner && (*inner).kind == VEX_EXPR_UNARY &&
           ((*inner).as.unary.op == VEX_TOK_MINUS || (*inner).as.unary.op == VEX_TOK_PLUS)) {
        inner = (*inner).as.unary.operand;
    }
    if (vex_prim_is_bits(dstTy)) {
        u32 dstLaneW = VexEmit_bitLaneWidth(dstTy);
        if (dstLaneW > 0u && dstLaneW < 8u) {
            u32 mask = (1u << dstLaneW) - 1u;
            fputs("((", out);
            VexEmit_typeCtx(ctx, out, dstTy);
            fputs(")(((u64)(", out);
            VexEmit_emitExprUnwrapped(ctx, srcExpr);
            fprintf(out, ")) & %uu))", mask);
            return;
        }
        if (inner && (*inner).kind == VEX_EXPR_INT) {
            fputs("((", out);
            VexEmit_typeCtx(ctx, out, dstTy);
            fputs(")(", out);
            VexEmit_emitExprUnwrapped(ctx, srcExpr);
            fputs("))", out);
            return;
        }
        if (inner && (*inner).kind == VEX_EXPR_FLOAT) {
            char suf = (*inner).as.lit.len > 0u ? (*inner).as.lit.data[(*inner).as.lit.len - 1u] : '\0';
            bool untypedFloat = (suf != 'f' && suf != 'F' && suf != 'd' && suf != 'D');
            if (untypedFloat) {
                if (VexStr_equalsC(dstTy, "bit16")) {
                    fputs("VEX_BITCAST(bit16, (f16)(", out);
                    VexEmit_emitExprUnwrapped(ctx, srcExpr);
                    fputs("))", out);
                    return;
                }
                if (VexStr_equalsC(dstTy, "bit32")) {
                    fputs("VEX_BITCAST(bit32, (f32)(", out);
                    VexEmit_emitExprUnwrapped(ctx, srcExpr);
                    fputs("))", out);
                    return;
                }
                if (VexStr_equalsC(dstTy, "bit64")) {
                    fputs("VEX_BITCAST(bit64, (f64)(", out);
                    VexEmit_emitExprUnwrapped(ctx, srcExpr);
                    fputs("))", out);
                    return;
                }
            }
        }
    }
    bool srcSlice = false;
    VexStr srcTy = VexEmit_inferExprType(ctx, srcExpr, &srcSlice);
    u32 srcLaneW = !srcSlice ? VexEmit_bitLaneWidth(srcTy) : 0u;
    if (srcLaneW > 0u && srcLaneW < 8u) {
        fputs("((", out);
        VexEmit_typeCtx(ctx, out, dstTy);
        fputs(")(", out);
        VexEmit_emitExprUnwrapped(ctx, srcExpr);
        fputs("))", out);
        return;
    }
    fputs("VEX_BITCAST(", out);
    VexEmit_typeCtx(ctx, out, dstTy);
    fputs(", ", out);
    VexEmit_emitExprUnwrapped(ctx, srcExpr);
    fputc(')', out);
}

static bool VexEmit_exprUsesLast(readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_IDENT:
            return VexStr_equalsC((*e).as.lit, "last");
        case VEX_EXPR_UNARY:
            return VexEmit_exprUsesLast((*e).as.unary.operand);
        case VEX_EXPR_BINARY:
            return VexEmit_exprUsesLast((*e).as.binary.left) ||
                   VexEmit_exprUsesLast((*e).as.binary.right);
        case VEX_EXPR_CAST:
            return VexEmit_exprUsesLast((*e).as.cast.operand);
        case VEX_EXPR_TERNARY:
            return VexEmit_exprUsesLast((*e).as.ternary.cond) ||
                   VexEmit_exprUsesLast((*e).as.ternary.thenExpr) ||
                   VexEmit_exprUsesLast((*e).as.ternary.elseExpr);
        case VEX_EXPR_INDEX:
            return VexEmit_exprUsesLast((*e).as.index.object);
        case VEX_EXPR_MEMBER:
            return VexEmit_exprUsesLast((*e).as.member.object);
        case VEX_EXPR_CALL:
            if (VexEmit_exprUsesLast((*e).as.call.callee)) {
                return true;
            }
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (VexEmit_exprUsesLast((*e).as.call.args[i])) {
                    return true;
                }
            }
            return false;
        default:
            return false;
    }
}

static u32 VexEmit_scalarBitLaneBits(VexStr ty)
{
    if (VexStr_equalsC(ty, "i8") || VexStr_equalsC(ty, "u8") ||
        VexStr_equalsC(ty, "utf8") || VexStr_equalsC(ty, "bit8")) {
        return 8u;
    }
    if (VexStr_equalsC(ty, "i16") || VexStr_equalsC(ty, "u16") ||
        VexStr_equalsC(ty, "f16") || VexStr_equalsC(ty, "b16") ||
        VexStr_equalsC(ty, "bit16")) {
        return 16u;
    }
    if (VexStr_equalsC(ty, "i32") || VexStr_equalsC(ty, "u32") ||
        VexStr_equalsC(ty, "f32") || VexStr_equalsC(ty, "rgba8") ||
        VexStr_equalsC(ty, "bit32")) {
        return 32u;
    }
    if (VexStr_equalsC(ty, "i64") || VexStr_equalsC(ty, "u64") ||
        VexStr_equalsC(ty, "bytes") || VexStr_equalsC(ty, "f64") ||
        VexStr_equalsC(ty, "fix64") || VexStr_equalsC(ty, "bit64")) {
        return 64u;
    }
    if (VexStr_equalsC(ty, "fix128")) {
        return 128u;
    }
    return 0u;
}

static u32 VexEmit_bitLaneWidth(VexStr ty)
{
    if (VexStr_equalsC(ty, "bit1")) {
        return 1u;
    }
    if (VexStr_equalsC(ty, "bit2")) {
        return 2u;
    }
    if (VexStr_equalsC(ty, "bit4")) {
        return 4u;
    }
    if (VexStr_equalsC(ty, "bit8")) {
        return 8u;
    }
    if (VexStr_equalsC(ty, "bit16")) {
        return 16u;
    }
    if (VexStr_equalsC(ty, "bit32")) {
        return 32u;
    }
    if (VexStr_equalsC(ty, "bit64")) {
        return 64u;
    }
    return 0u;
}

static string VexEmit_unsignedTypeForBits(u32 bits)
{
    if (bits == 8u) { return "u8"; }
    if (bits == 16u) { return "u16"; }
    if (bits == 32u) { return "u32"; }
    if (bits == 128u) { return "u128"; }
    return "u64";
}

static fn VexEmit_emitScalarBitLaneRead(VexEmitCtx *ctx, VexStr laneTy, readonly VexExpr *idxExpr)
{
    FILE *out = (*ctx).out;
    readonly VexExpr *base = (*idxExpr).as.index.object;
    readonly VexExpr *idx = (*idxExpr).as.index.index;
    bool baseIsSlice = false;
    VexStr baseTy = VexEmit_inferExprType(ctx, base, &baseIsSlice);
    u32 baseBits = VexEmit_scalarBitLaneBits(baseTy);
    u32 laneW = VexEmit_bitLaneWidth(laneTy);
    if (baseBits == 0u || laneW == 0u || laneW > baseBits || (baseBits % laneW) != 0u) {
        fputs("((u8)0u)", out);
        return;
    }
    u32 lanes = baseBits / laneW;
    string rawTy = VexEmit_unsignedTypeForBits(baseBits);
    fprintf(out, "({ %s _vex_raw = VEX_BITCAST(%s, ", rawTy, rawTy);
    VexEmit_emitExprUnwrapped(ctx, base);
    fputs("); ", out);
    if (VexEmit_exprUsesLast(idx)) {
        fprintf(out, "const i64 last = %lldLL; ", (long long)(lanes - 1u));
    }
    fputs("bytes _vex_lidx = vex_checked_idx((i64)(", out);
    VexEmit_emitExprUnwrapped(ctx, idx);
    fprintf(out, "), %uu, __FILE__, __LINE__); ", lanes);
    fprintf(out, "u32 _vex_sh = %uu - (u32)(_vex_lidx * %uu); ", baseBits - laneW, laneW);
    if (laneW == 64u) {
        fprintf(out, "(%.*s)(_vex_raw >> _vex_sh); })", (i32) laneTy.len, laneTy.data);
    } else {
        u64 mask = (1ULL << laneW) - 1ULL;
        fprintf(out, "(%.*s)((_vex_raw >> _vex_sh) & (%s)0x%llxULL); })",
                (i32) laneTy.len, laneTy.data, rawTy, (unsigned long long) mask);
    }
}

static fn VexEmit_emitScalarBitLaneWrite(VexEmitCtx *ctx, VexStr laneTy,
                                         readonly VexExpr *idxExpr, readonly VexExpr *rhs)
{
    FILE *out = (*ctx).out;
    readonly VexExpr *base = (*idxExpr).as.index.object;
    readonly VexExpr *idx = (*idxExpr).as.index.index;
    bool baseIsSlice = false;
    VexStr baseTy = VexEmit_inferExprType(ctx, base, &baseIsSlice);
    u32 baseBits = VexEmit_scalarBitLaneBits(baseTy);
    u32 laneW = VexEmit_bitLaneWidth(laneTy);
    if (baseBits == 0u || laneW == 0u || laneW > baseBits || (baseBits % laneW) != 0u) {
        fputs("(void)0;\n", out);
        return;
    }
    u32 lanes = baseBits / laneW;
    string rawTy = VexEmit_unsignedTypeForBits(baseBits);
    fputs("{ __auto_type *_vex_bp = &(", out);
    VexEmit_emitExprUnwrapped(ctx, base);
    fprintf(out, "); %s _vex_raw = VEX_BITCAST(%s, *_vex_bp); ", rawTy, rawTy);
    if (VexEmit_exprUsesLast(idx)) {
        fprintf(out, "const i64 last = %lldLL; ", (long long)(lanes - 1u));
    }
    fputs("bytes _vex_lidx = vex_checked_idx((i64)(", out);
    VexEmit_emitExprUnwrapped(ctx, idx);
    fprintf(out, "), %uu, __FILE__, __LINE__); ", lanes);
    fprintf(out, "u32 _vex_sh = %uu - (u32)(_vex_lidx * %uu); ", baseBits - laneW, laneW);
    if (laneW == 64u && baseBits == 64u) {
        fputs("_vex_raw = (u64)(", out);
        VexEmit_emitExprUnwrapped(ctx, rhs);
        fputs("); ", out);
    } else {
        u64 mask = (laneW == 64u) ? 0xFFFFFFFFFFFFFFFFULL : ((1ULL << laneW) - 1ULL);
        fprintf(out, "%s _vex_mask = (%s)0x%llxULL; %s _vex_v = (%s)(", rawTy, rawTy,
                (unsigned long long) mask, rawTy, rawTy);
        VexEmit_emitExprUnwrapped(ctx, rhs);
        fprintf(out, ") & _vex_mask; _vex_raw = (%s)((_vex_raw & (%s)~((%s)(_vex_mask << _vex_sh))) | (%s)(_vex_v << _vex_sh)); ",
                rawTy, rawTy, rawTy, rawTy);
    }
    fputs("*_vex_bp = VEX_BITCAST(typeof(*_vex_bp), _vex_raw); }\n", out);
}

static fn VexEmit_emitFixedExpr(VexEmitCtx *ctx, VexStr dstTy, readonly VexExpr *e)
{
    FILE *out = (*ctx).out;
    bool is128 = VexStr_equalsC(dstTy, "fix128");
    if (!e) {
        fputs(is128 ? "((fix128)0)" : "((fix64)0)", out);
        return;
    }
    if ((*e).kind == VEX_EXPR_INT) {
        fputs(is128 ? "vex_fix128_from_i64((i64)(" : "vex_fix64_from_i64((i64)(", out);
        VexEmit_expr(ctx, e);
        fputs("))", out);
        return;
    }
    if ((*e).kind == VEX_EXPR_FLOAT) {
        fputs(is128 ? "vex_fix128_from_f64((f64)(" : "vex_fix64_from_f64((f64)(", out);
        VexEmit_expr(ctx, e);
        fputs("))", out);
        return;
    }
    if ((*e).kind == VEX_EXPR_UNARY && (*e).as.unary.op == VEX_TOK_MINUS && (*e).as.unary.operand) {
        readonly VexExpr *inner = (*e).as.unary.operand;
        if ((*inner).kind == VEX_EXPR_INT) {
            fputs(is128 ? "vex_fix128_from_i64(-(i64)(" : "vex_fix64_from_i64(-(i64)(", out);
            VexEmit_expr(ctx, inner);
            fputs("))", out);
            return;
        }
        if ((*inner).kind == VEX_EXPR_FLOAT) {
            fputs(is128 ? "vex_fix128_from_f64(-(f64)(" : "vex_fix64_from_f64(-(f64)(", out);
            VexEmit_expr(ctx, inner);
            fputs("))", out);
            return;
        }
    }
    bool srcSl = false;
    VexStr srcTy = VexEmit_inferExprType(ctx, e, &srcSl);
    if (!srcSl && is128 && VexStr_equalsC(srcTy, "fix64")) {
        fputs("(((fix128)(", out);
        VexEmit_emitExprUnwrapped(ctx, e);
        fputs(")) << 32)", out);
        return;
    }
    VexEmit_emitExprUnwrapped(ctx, e);
}

static fn VexEmit_emitVarUtfFromExpr(VexEmitCtx *ctx, VexStr dstTy, readonly VexExpr *e)
{
    FILE *out = (*ctx).out;
    u32 cap = 0u;
    bool is16 = false;
    if (!vex_prim_is_varutf(dstTy, &cap, &is16)) {
        VexEmit_emitExprUnwrapped(ctx, e);
        return;
    }
    bool srcSl = false;
    VexStr srcTy = VexEmit_inferExprType(ctx, e, &srcSl);
    if (!srcSl && VexStr_equals(dstTy, srcTy)) {
        VexEmit_emitExprUnwrapped(ctx, e);
        return;
    }
    if (is16) {
        fprintf(out, "({ VexVarUtf16_%u _vex_vu; vex_varutf16_copy(_vex_vu.data, &_vex_vu.len, %uu, ", cap, cap);
        VexEmit_emitExprUnwrapped(ctx, e);
        fputs(", __FILE__, __LINE__); _vex_vu; })", out);
    } else {
        fprintf(out, "({ VexVarUtf8_%u _vex_vu; vex_varutf8_copy(_vex_vu.data, &_vex_vu.len, %uu, ", cap, cap);
        if (!srcSl && vex_prim_is_varutf8(srcTy, nullptr)) {
            fputs("({ __auto_type _vex_vu8 = (", out);
            VexEmit_emitExprUnwrapped(ctx, e);
            fputs("); vex_str_from_parts((const char*) _vex_vu8.data, (bytes) _vex_vu8.len); })", out);
        } else {
            VexEmit_emitExprUnwrapped(ctx, e);
        }
        fputs(", __FILE__, __LINE__); _vex_vu; })", out);
    }
}

fn VexEmit_expr(VexEmitCtx *ctx, readonly VexExpr *e)
{
    if (!e) {
        return;
    }

    FILE *out = (*ctx).out;

    switch ((*e).kind) {
        case VEX_EXPR_INT:
            for (bytes li = 0u; li < (*e).as.lit.len; li++) {
                if ((*e).as.lit.data[li] != '_') {
                    fputc((*e).as.lit.data[li], out);
                }
            }
            break;

        case VEX_EXPR_FLOAT:
            for (bytes li = 0u; li < (*e).as.lit.len; li++) {
                char ch = (*e).as.lit.data[li];
                if (ch == '_') {
                    continue;
                }
                if (li + 1u == (*e).as.lit.len && (ch == 'd' || ch == 'D')) {
                    continue;
                }
                fputc(ch, out);
            }
            break;

        case VEX_EXPR_STRING:
            fprintf(out, (*ctx).inConstInit ? "VEX_STR_INIT(%.*s)" : "VEX_STR_LIT(%.*s)",
                    (i32) (*e).as.lit.len, (*e).as.lit.data);
            break;

        case VEX_EXPR_CHAR:
            if ((*e).as.lit.len == 2u && (*e).as.lit.data[0] == '\'' && (*e).as.lit.data[1] == '\'') {
                fputs("'\\0'", out);
            } else {
                fprintf(out, "%.*s", (i32) (*e).as.lit.len, (*e).as.lit.data);
            }
            break;

        case VEX_EXPR_BOOL:
            fputs((*e).as.boolVal ? "true" : "false", out);
            break;

        case VEX_EXPR_NULL:
            fputs("nullptr", out);
            break;

        case VEX_EXPR_EMPTY_BLOCK:
            fputs("{0}", out);
            break;

        case VEX_EXPR_SELF:
            fputs("self", out);
            break;

        case VEX_EXPR_IDENT:
            if (VexEmit_isLocalAtomic(ctx, (*e).as.lit)) {
                fprintf(out, "atomic_load_explicit(&%.*s, memory_order_acquire)",
                        (i32) (*e).as.lit.len, (*e).as.lit.data);
            } else {
                bool isModAtomic = false;
                if ((*ctx).cur) {
                    for (bytes mi = 0u; mi < (*(*ctx).cur).modVarCount; mi++) {
                        if (VexStr_equals((*(*ctx).cur).modVars[mi].name, (*e).as.lit) &&
                            (*(*ctx).cur).modVars[mi].isAtomic) {
                            isModAtomic = true;
                            break;
                        }
                    }
                }
                if (isModAtomic) {
                    fprintf(out, "atomic_load_explicit(&%.*s, memory_order_acquire)",
                            (i32) (*e).as.lit.len, (*e).as.lit.data);
                } else {
                    fprintf(out, "%.*s", (i32) (*e).as.lit.len, (*e).as.lit.data);
                }
            }
            break;

        case VEX_EXPR_LAMBDA:
            fprintf(out, "&_vex_lambda_%u", (*e).as.lambda.lambdaId);
            break;

        case VEX_EXPR_TERNARY:
            fputc('(', out);
            VexEmit_condExpr(ctx, (*e).as.ternary.cond);
            fputs(" ? ", out);
            VexEmit_emitExprUnwrapped(ctx, (*e).as.ternary.thenExpr);
            fputs(" : ", out);
            VexEmit_emitExprUnwrapped(ctx, (*e).as.ternary.elseExpr);
            fputc(')', out);
            break;

        case VEX_EXPR_VIEW_LIT: {
            bool vlSlice = false;
            VexStr vlElem = VexEmit_inferExprType(ctx, e, &vlSlice);
            VexEmit_emitViewLit(ctx, e, vlElem);
            break;
        }

        case VEX_EXPR_INDEX: {
            readonly VexExpr *obj = (*e).as.index.object;
            VexStr elemTy;
            memset(&elemTy, 0, sizeof(VexStr));
            bool isSliceObj = VexEmit_exprIsSlice(ctx, obj, &elemTy);
            bool isStrObj = VexEmit_exprIsString(ctx, obj);
            bool idxSafe = VexEmit_isProofSafe(ctx, e, VEX_CHECK_BOUNDS);
            bool slSafe = VexEmit_isProofSafe(ctx, e, VEX_CHECK_SLICE);
            bool usesLast = VexEmit_exprUsesLast((*e).as.index.index);
            bool idxIsSl = false;
            VexStr idxTy = VexEmit_inferExprType(ctx, (*e).as.index.index, &idxIsSl);
            bool idxIsRangeLit = (*e).as.index.index &&
                                 (*(*e).as.index.index).kind == VEX_EXPR_VIEW_LIT &&
                                 (*(*e).as.index.index).as.viewLit.itemCount == 2u;
            if (idxIsRangeLit || (!idxIsSl && VexStr_equalsC(idxTy, "range"))) {
                if (isSliceObj) {
                    fputs("({ __auto_type _vex_so = (", out);
                    VexEmit_emitExprUnwrapped(ctx, obj);
                    fputs("); VexRange _vex_r = (", out);
                    if (idxIsRangeLit) {
                        fputs("vex_range_make((i64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*(*e).as.index.index).as.viewLit.items[0]);
                        fputs("), (i64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*(*e).as.index.index).as.viewLit.items[1]);
                        fputs("))", out);
                    } else {
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.index.index);
                    }
                    if (slSafe) {
                        fputs("); bytes _vex_rl = (bytes)(_vex_r.end - _vex_r.start); (VexSlice_", out);
                    } else {
                        fputs("); bytes _vex_rl = vex_checked_slice_len(_vex_r.start, _vex_r.end, _vex_so.len, __FILE__, __LINE__); (VexSlice_", out);
                    }
                    fprintf(out, "%.*s){ _vex_so.ptr + (bytes) _vex_r.start, _vex_rl }; })",
                            (i32) elemTy.len, elemTy.data);
                    break;
                }
                if (isStrObj) {
                    fputs("({ VexString _vex_ss = (", out);
                    VexEmit_expr(ctx, obj);
                    fputs("); VexRange _vex_r = (", out);
                    if (idxIsRangeLit) {
                        fputs("vex_range_make((i64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*(*e).as.index.index).as.viewLit.items[0]);
                        fputs("), (i64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*(*e).as.index.index).as.viewLit.items[1]);
                        fputs("))", out);
                    } else {
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.index.index);
                    }
                    if (slSafe) {
                        fputs("); bytes _vex_rl = (bytes)(_vex_r.end - _vex_r.start); vex_str_from_parts(_vex_ss.ptr + (bytes) _vex_r.start, _vex_rl); })", out);
                    } else {
                        fputs("); bytes _vex_rl = vex_checked_slice_len(_vex_r.start, _vex_r.end, _vex_ss.len, __FILE__, __LINE__); vex_str_from_parts(_vex_ss.ptr + (bytes) _vex_r.start, _vex_rl); })", out);
                    }
                    break;
                }
                bool objSl = false;
                VexStr objTy = VexEmit_inferExprType(ctx, obj, &objSl);
                u32 bw = !objSl ? vex_prim_int_bit_width(objTy) : 0u;
                if (bw > 0u) {
                    fputs("({ VexRange _vex_r = (", out);
                    if (idxIsRangeLit) {
                        fputs("vex_range_make((i64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*(*e).as.index.index).as.viewLit.items[0]);
                        fputs("), (i64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*(*e).as.index.index).as.viewLit.items[1]);
                        fputs("))", out);
                    } else {
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.index.index);
                    }
                    fputs("); (", out);
                    VexEmit_typeCtx(ctx, out, objTy);
                    if (idxSafe) {
                        fputs(") vex_bit_window_unchecked((u64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, obj);
                        fputs("), _vex_r.start, _vex_r.end); })", out);
                    } else {
                        fputs(") vex_bit_window((u64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, obj);
                        fprintf(out, "), _vex_r.start, _vex_r.end, %uu, __FILE__, __LINE__); })", bw);
                    }
                    break;
                }
            }
            if (!isSliceObj && !isStrObj) {
                bool objSl = false;
                VexStr objTy = VexEmit_inferExprType(ctx, obj, &objSl);
                if (!objSl && vex_prim_is_varutf(objTy, nullptr, nullptr)) {
                    fputs("({ __auto_type _vex_vu = (", out);
                    VexEmit_emitExprUnwrapped(ctx, obj);
                    fputs("); ", out);
                    if (usesLast) {
                        fputs("const i64 last = (i64)_vex_vu.len - 1LL; ", out);
                    }
                    fputs("_vex_vu.data[vex_checked_idx((i64)(", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.index.index);
                    fputs("), (bytes)_vex_vu.len, __FILE__, __LINE__)]; })", out);
                    break;
                }
            }
            if (isSliceObj) {
                if (usesLast) {
                    fputs("(*({ __auto_type _vex_so = (", out);
                    VexEmit_emitExprUnwrapped(ctx, obj);
                    fputs("); const i64 last = (i64)_vex_so.len - 1LL; &_vex_so.ptr[vex_checked_idx((i64)(", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.index.index);
                    fputs("), _vex_so.len, __FILE__, __LINE__)]; }))", out);
                } else if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                    VexEmit_emitExprUnwrapped(ctx, obj);
                    if (idxSafe) {
                        fputs(".ptr[(bytes)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.index.index);
                        fputs(")]", out);
                    } else {
                        fputs(".ptr[vex_checked_idx((i64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.index.index);
                        fputs("), ", out);
                        VexEmit_emitExprUnwrapped(ctx, obj);
                        fputs(".len, __FILE__, __LINE__)]", out);
                    }
                } else {
                    fputs("(*({ __auto_type _vex_so = (", out);
                    VexEmit_emitExprUnwrapped(ctx, obj);
                    if (idxSafe) {
                        fputs("); &_vex_so.ptr[(bytes)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.index.index);
                        fputs(")]; }))", out);
                    } else {
                        fputs("); &_vex_so.ptr[vex_checked_idx((i64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.index.index);
                        fputs("), _vex_so.len, __FILE__, __LINE__)]; }))", out);
                    }
                }
                break;
            }
            if (isStrObj) {
                if (usesLast) {
                    fputs("({ str _vex_str = (", out);
                    VexEmit_expr(ctx, obj);
                    fputs("); const i64 last = (i64)_vex_str.len - 1LL; _vex_str.ptr[vex_checked_idx((i64)(", out);
                    VexEmit_expr(ctx, (*e).as.index.index);
                    fputs("), _vex_str.len, __FILE__, __LINE__)]; })", out);
                } else if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                    VexEmit_expr(ctx, obj);
                    fputs(".ptr[", out);
                    if (idxSafe) {
                        fputs("(bytes)(", out);
                        VexEmit_expr(ctx, (*e).as.index.index);
                        fputc(')', out);
                    } else {
                        fputs("vex_checked_idx((i64)(", out);
                        VexEmit_expr(ctx, (*e).as.index.index);
                        fputs("), ", out);
                        VexEmit_expr(ctx, obj);
                        fputs(".len, __FILE__, __LINE__)", out);
                    }
                    fputc(']', out);
                } else {
                    fputs("({ str _vex_str = (", out);
                    VexEmit_expr(ctx, obj);
                    fputs("); _vex_str.ptr[", out);
                    if (idxSafe) {
                        fputs("(bytes)(", out);
                        VexEmit_expr(ctx, (*e).as.index.index);
                        fputc(')', out);
                    } else {
                        fputs("vex_checked_idx((i64)(", out);
                        VexEmit_expr(ctx, (*e).as.index.index);
                        fputs("), _vex_str.len, __FILE__, __LINE__)", out);
                    }
                    fputs("]; })", out);
                }
                break;
            }
            {
                bool objIsSl = false;
                VexStr objTy = VexEmit_inferExprType(ctx, obj, &objIsSl);
                if (!objIsSl && VexEmit_scalarBitLaneBits(objTy) > 0u) {
                    VexEmit_emitScalarBitLaneRead(ctx, VexStr_fromC("bit1"), e);
                    break;
                }
            }
            VexEmit_expr(ctx, obj);
            fputc('[', out);
            if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*obj).as.lit);
                if (loc && (*loc).arrayLen.len > 0u) {
                    if (usesLast) {
                        fprintf(out, "({ const i64 last = (i64)(%.*su) - 1LL; vex_checked_idx((i64)(",
                                (i32) (*loc).arrayLen.len, (*loc).arrayLen.data);
                        VexEmit_expr(ctx, (*e).as.index.index);
                        fprintf(out, "), %.*su, __FILE__, __LINE__); })",
                                (i32) (*loc).arrayLen.len, (*loc).arrayLen.data);
                    } else if (idxSafe) {
                        fputs("(bytes)(", out);
                        VexEmit_expr(ctx, (*e).as.index.index);
                        fputc(')', out);
                    } else {
                        fputs("vex_checked_idx((i64)(", out);
                        VexEmit_expr(ctx, (*e).as.index.index);
                        fprintf(out, "), %.*su, __FILE__, __LINE__)",
                                (i32) (*loc).arrayLen.len, (*loc).arrayLen.data);
                    }
                    fputc(']', out);
                    break;
                }
                VexEmit_expr(ctx, (*e).as.index.index);
            } else {
                VexEmit_expr(ctx, (*e).as.index.index);
            }
            fputc(']', out);
            break;
        }

        case VEX_EXPR_SLICE: {
            readonly VexExpr *obj = (*e).as.slice.object;
            VexStr elemTy;
            memset(&elemTy, 0, sizeof(VexStr));
            {
                bool objSl = false;
                VexStr objTy = VexEmit_inferExprType(ctx, obj, &objSl);
                if (!objSl && vex_prim_is_varutf8(objTy, nullptr)) {
                    fputs("({ __auto_type *_vex_vup = &(", out);
                    VexEmit_emitExprUnwrapped(ctx, obj);
                    fputs("); vex_varutf8_view_slice((*_vex_vup).data, (*_vex_vup).len, (i64)(", out);
                    if ((*e).as.slice.start) {
                        VexEmit_expr(ctx, (*e).as.slice.start);
                    } else {
                        fputc('0', out);
                    }
                    fputs("), (i64)(", out);
                    if ((*e).as.slice.end) {
                        VexEmit_expr(ctx, (*e).as.slice.end);
                    } else {
                        fputs("(*_vex_vup).len", out);
                    }
                    fputs("), __FILE__, __LINE__); })", out);
                    break;
                }
            }
            if (VexEmit_exprIsString(ctx, obj)) {
                fputs("({ str _vex_str = (", out);
                VexEmit_expr(ctx, obj);
                fputs("); vex_str_slice(vex_ctx_arena(), _vex_str, (i64)(", out);
                if ((*e).as.slice.start) {
                    VexEmit_expr(ctx, (*e).as.slice.start);
                } else {
                    fputc('0', out);
                }
                fputs("), (i64)(", out);
                if ((*e).as.slice.end) {
                    VexEmit_expr(ctx, (*e).as.slice.end);
                } else {
                    fputs("_vex_str.len", out);
                }
                fputs("), __FILE__, __LINE__); })", out);
                break;
            }
            bool slSafe = VexEmit_isProofSafe(ctx, e, VEX_CHECK_SLICE);
            if (VexEmit_exprIsSlice(ctx, obj, &elemTy)) {
                fputs("({ __auto_type _vex_so = (", out);
                VexEmit_emitExprUnwrapped(ctx, obj);
                fputs("); i64 _vex_st = (i64)(", out);
                if ((*e).as.slice.start) {
                    VexEmit_expr(ctx, (*e).as.slice.start);
                } else {
                    fputc('0', out);
                }
                fputs("); i64 _vex_en = (i64)(", out);
                if ((*e).as.slice.end) {
                    VexEmit_expr(ctx, (*e).as.slice.end);
                } else {
                    fputs("_vex_so.len", out);
                }
                if (slSafe) {
                    fputs("); bytes _vex_slen = (bytes)(_vex_en - _vex_st); ", out);
                } else {
                    fputs("); bytes _vex_slen = vex_checked_slice_len(_vex_st, _vex_en, _vex_so.len, __FILE__, __LINE__); ", out);
                }
                fprintf(out, "(VexSlice_%.*s){ _vex_slen > 0u ? (_vex_so.ptr + _vex_st) : nullptr, _vex_slen }; })", (i32) elemTy.len, elemTy.data);
                break;
            }
            if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*obj).as.lit);
                if (loc && (*loc).arrayLen.len > 0u) {
                    VexStr lt = VexEmit_substType(ctx, (*loc).typeName);
                    fprintf(out, "((VexSlice_%.*s){ %.*s + (",
                            (i32) lt.len, lt.data,
                            (i32) (*obj).as.lit.len, (*obj).as.lit.data);
                    if ((*e).as.slice.start) {
                        VexEmit_expr(ctx, (*e).as.slice.start);
                    } else {
                        fputc('0', out);
                    }
                    if (!slSafe) {
                        fputs("), vex_checked_slice_len((i64)(", out);
                        if ((*e).as.slice.start) {
                            VexEmit_expr(ctx, (*e).as.slice.start);
                        } else {
                            fputc('0', out);
                        }
                        fputs("), (i64)(", out);
                        if ((*e).as.slice.end) {
                            VexEmit_expr(ctx, (*e).as.slice.end);
                        } else {
                            fprintf(out, "%.*su", (i32) (*loc).arrayLen.len, (*loc).arrayLen.data);
                        }
                        fprintf(out, "), %.*su, __FILE__, __LINE__) })",
                                (i32) (*loc).arrayLen.len, (*loc).arrayLen.data);
                    } else {
                        fputs("), (bytes)((", out);
                        if ((*e).as.slice.end) {
                            VexEmit_expr(ctx, (*e).as.slice.end);
                        } else {
                            fprintf(out, "%.*su", (i32) (*loc).arrayLen.len, (*loc).arrayLen.data);
                        }
                        fputs(") - (", out);
                        if ((*e).as.slice.start) {
                            VexEmit_expr(ctx, (*e).as.slice.start);
                        } else {
                            fputc('0', out);
                        }
                        fputs(")) })", out);
                    }
                    break;
                }
            }
            {
                bool objSl = false;
                VexStr objTy = VexEmit_inferExprType(ctx, obj, &objSl);
                u32 bw = !objSl ? vex_prim_int_bit_width(objTy) : 0u;
                if (bw == 0u && !objSl && vex_prim_is_bits(objTy)) {
                    bw = VexEmit_scalarBitLaneBits(objTy);
                }
                if (bw > 0u) {
                    bool idxSafe = VexEmit_isProofSafe(ctx, e, VEX_CHECK_BOUNDS);
                    fputs("((", out);
                    VexEmit_typeCtx(ctx, out, objTy);
                    if (idxSafe) {
                        fputs(") vex_bit_window_unchecked((u64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, obj);
                        fputs("), (i64)(", out);
                        if ((*e).as.slice.start) {
                            VexEmit_expr(ctx, (*e).as.slice.start);
                        } else {
                            fputc('0', out);
                        }
                        fputs("), (i64)(", out);
                        if ((*e).as.slice.end) {
                            VexEmit_expr(ctx, (*e).as.slice.end);
                        } else {
                            fprintf(out, "%uu", bw);
                        }
                        fputs(")))", out);
                    } else {
                        fputs(") vex_bit_window((u64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, obj);
                        fputs("), (i64)(", out);
                        if ((*e).as.slice.start) {
                            VexEmit_expr(ctx, (*e).as.slice.start);
                        } else {
                            fputc('0', out);
                        }
                        fputs("), (i64)(", out);
                        if ((*e).as.slice.end) {
                            VexEmit_expr(ctx, (*e).as.slice.end);
                        } else {
                            fprintf(out, "%uu", bw);
                        }
                        fprintf(out, "), %uu, __FILE__, __LINE__))", bw);
                    }
                    break;
                }
            }
            VexEmit_expr(ctx, obj);
            break;
        }

        case VEX_EXPR_CAST: {
            bool castOpIsRangeIdx = false;
            if ((*e).as.cast.operand && (*(*e).as.cast.operand).kind == VEX_EXPR_INDEX) {
                readonly VexExpr *cIdxE = (*(*e).as.cast.operand).as.index.index;
                bool cIdxSl = false;
                VexStr cIdxTy = VexEmit_inferExprType(ctx, cIdxE, &cIdxSl);
                castOpIsRangeIdx = (cIdxE && (*cIdxE).kind == VEX_EXPR_VIEW_LIT && (*cIdxE).as.viewLit.itemCount == 2u) ||
                                   (!cIdxSl && VexStr_equalsC(cIdxTy, "range"));
            }
            if ((*e).as.cast.isDiscard) {
                fputs("(void)(", out);
                VexEmit_expr(ctx, (*e).as.cast.operand);
                fputc(')', out);
            } else if (!(*e).as.cast.isAtomicCast && !(*e).as.cast.isSlice &&
                       !castOpIsRangeIdx &&
                       vex_prim_is_bits((*e).as.cast.typeName) &&
                       (*e).as.cast.operand && (*(*e).as.cast.operand).kind == VEX_EXPR_INDEX) {
                VexEmit_emitScalarBitLaneRead(ctx, (*e).as.cast.typeName, (*e).as.cast.operand);
            } else if ((*e).as.cast.isAtomicCast) {
                fputc('(', out);
                VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand);
                fputc(')', out);
            } else if (!(*e).as.cast.isSlice && VexStr_equalsC((*e).as.cast.typeName, "any")) {
                readonly VexExpr *op = (*e).as.cast.operand;
                if (op && (*op).kind == VEX_EXPR_SELF && (*ctx).cur && (*(*ctx).cur).hasStruct) {
                    VexStr cname = (*ctx).activeMangledClass.len > 0u
                                   ? (*ctx).activeMangledClass
                                   : (*(*ctx).cur).className;
                    fprintf(out, "vex_any_box(&%.*s_CLASS, self.id, self.ptr)",
                            (i32) cname.len, cname.data);
                    break;
                }
                if (op && (*op).kind == VEX_EXPR_IDENT) {
                    VexStr lt = VexEmit_findLocalType(ctx, (*op).as.lit);
                    readonly VexFile *lcls = VexEmit_findClass(ctx, lt);
                    if (lcls && (*lcls).hasStruct) {
                        VexStr mt = VexEmit_findLocalMangledType(ctx, (*op).as.lit);
                        fprintf(out, "vex_any_box(&%.*s_CLASS, %.*s.id, %.*s.ptr)",
                                (i32) mt.len, mt.data,
                                (i32) (*op).as.lit.len, (*op).as.lit.data,
                                (i32) (*op).as.lit.len, (*op).as.lit.data);
                        break;
                    }
                }
                if (VexEmit_exprIsString(ctx, op)) {
                    fputs("vex_any_naked((void*)(", out);
                    VexEmit_expr(ctx, op);
                    fputs(").ptr)", out);
                    break;
                }
                fputs("vex_any_naked((void*)(uintptr_t)(", out);
                VexEmit_expr(ctx, (*e).as.cast.operand);
                fputs("))", out);
            } else if (!(*e).as.cast.isSlice &&
                       (*e).as.cast.operand &&
                       VexEmit_isAnyExpr(ctx, (*e).as.cast.operand)) {
                VexStr target = VexEmit_substType(ctx, (*e).as.cast.typeName);
                if (VexEmit_isClassHandleType(ctx, (*e).as.cast.typeName, false)) {
                    if ((*(*e).as.cast.operand).kind == VEX_EXPR_IDENT) {
                        VexStr argName = (*(*e).as.cast.operand).as.lit;
                        fprintf(out, "((%.*s){ vex_unbox_handle(%.*s, &%.*s_CLASS, __FILE__, __LINE__), (%.*sData*) %.*s.ptr })",
                                (i32) target.len, target.data,
                                (i32) argName.len, argName.data,
                                (i32) target.len, target.data,
                                (i32) target.len, target.data,
                                (i32) argName.len, argName.data);
                    } else {
                        fputs("({ VexAny _vex_a = (", out);
                        VexEmit_expr(ctx, (*e).as.cast.operand);
                        fprintf(out, "); ((%.*s){ vex_unbox_handle(_vex_a, &%.*s_CLASS, __FILE__, __LINE__), (%.*sData*) _vex_a.ptr }); })",
                                (i32) target.len, target.data,
                                (i32) target.len, target.data,
                                (i32) target.len, target.data);
                    }
                } else if (VexStr_equalsC(target, "f32") || VexStr_equalsC(target, "f64")) {
                    fputs("({ union { f64 f; uintptr_t u; } _u = { 0 }; _u.u = (uintptr_t) (", out);
                    VexEmit_expr(ctx, (*e).as.cast.operand);
                    fprintf(out, ").ptr; (%.*s) _u.f; })", (i32) target.len, target.data);
                } else if (VexStr_equalsC(target, "string") || VexStr_equalsC(target, "str")) {
                    fputs("vex_str_from_cstr((const char*)(", out);
                    VexEmit_expr(ctx, (*e).as.cast.operand);
                    fputs(").ptr)", out);
                } else {
                    fputs("((", out);
                    VexEmit_typeCtx(ctx, out, target);
                    fputs(")(uintptr_t)(", out);
                    VexEmit_expr(ctx, (*e).as.cast.operand);
                    fputs(").ptr)", out);
                }
            } else if ((*e).as.cast.operand &&
                       (*(*e).as.cast.operand).kind == VEX_EXPR_EMPTY_BLOCK) {
                fputs("((", out);
                VexEmit_typeSpec(ctx, out, (*e).as.cast.typeName, (*e).as.cast.isSlice);
                fputs("){0})", out);
            } else {
                bool emittedChecked = false;
                if (!(*e).as.cast.isSlice) {
                    bool srcSlice = false;
                    VexStr srcTy = VexEmit_inferExprType(ctx, (*e).as.cast.operand, &srcSlice);
                    if (!srcSlice && (*(*e).as.cast.operand).kind == VEX_EXPR_IDENT) {
                        VexStr locMang = VexEmit_findLocalMangledType(ctx, (*(*e).as.cast.operand).as.lit);
                        if (locMang.len > 0u) {
                            srcTy = locMang;
                        }
                    }
                    VexStr dstTy = VexEmit_substType(ctx, (*e).as.cast.typeName);
                    if ((*e).as.cast.genericArgCount > 0u) {
                        VexStr base = dstTy;
                        readonly VexFile *bCls = VexEmit_findClass(ctx, base);
                        if (bCls) {
                            base = (*bCls).className;
                        }
                        VexStr subArgs[8];
                        bytes gn = (*e).as.cast.genericArgCount < 8u ? (*e).as.cast.genericArgCount : 8u;
                        for (bytes g = 0u; g < gn; g++) {
                            subArgs[g] = VexEmit_substType(ctx, (*e).as.cast.genericArgs[g]);
                        }
                        dstTy = VexEmit_mangleGeneric((*ctx).arena, base, subArgs, gn);
                    }
                    if (!srcSlice && (vex_prim_is_bits(dstTy) || vex_prim_is_bits(srcTy))) {
                        VexEmit_emitBitCastExpr(ctx, dstTy, (*e).as.cast.operand);
                        emittedChecked = true;
                    } else if (!srcSlice && VexStr_equalsC(dstTy, "string") && vex_prim_is_varutf8(srcTy, nullptr)) {
                        fputs("({ __auto_type _vex_vu8 = (", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand);
                        fputs("); vex_str_from_parts((const char*) _vex_vu8.data, (bytes) _vex_vu8.len); })", out);
                        emittedChecked = true;
                    } else if (!srcSlice && VexStr_equalsC(dstTy, "string") && vex_prim_is_varutf16(srcTy, nullptr)) {
                        fputs("({ __auto_type _vex_v16 = (", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand);
                        fputs("); vex_varutf16_to_string(vex_ctx_arena(), _vex_v16.data, _vex_v16.len); })", out);
                        emittedChecked = true;
                    } else if (!srcSlice && vex_prim_is_varutf(dstTy, nullptr, nullptr)) {
                        VexEmit_emitVarUtfFromExpr(ctx, dstTy, (*e).as.cast.operand);
                        emittedChecked = true;
                    } else if (!srcSlice && VexStr_equalsC(srcTy, "fix64") && !VexStr_equalsC(dstTy, "fix64")) {
                        if (VexStr_equalsC(dstTy, "f32")) {
                            fputs("vex_fix64_to_f32(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                            emittedChecked = true;
                        } else if (VexStr_equalsC(dstTy, "f64")) {
                            fputs("vex_fix64_to_f64(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                            emittedChecked = true;
                        } else if (VexStr_equalsC(dstTy, "i32")) {
                            fputs("vex_fix64_to_i32(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                            emittedChecked = true;
                        } else if (VexStr_equalsC(dstTy, "i64")) {
                            fputs("vex_fix64_to_i64(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                            emittedChecked = true;
                        } else if (VexStr_equalsC(dstTy, "fix128")) {
                            fputs("(((fix128)(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputs(")) << 32)", out);
                            emittedChecked = true;
                        }
                    } else if (!srcSlice && VexStr_equalsC(srcTy, "Vec2_fix64") && VexStr_equalsC(dstTy, "Vec2_f32")) {
                        fputs("vex_vec2q_to_vec2f(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                        emittedChecked = true;
                    } else if (!srcSlice && VexStr_equalsC(srcTy, "Vec3_fix64") && VexStr_equalsC(dstTy, "Vec3_f32")) {
                        fputs("vex_vec3q_to_vec3f(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                        emittedChecked = true;
                    } else if (!srcSlice && VexStr_equalsC(srcTy, "Vec4_fix64") && VexStr_equalsC(dstTy, "Vec4_f32")) {
                        fputs("vex_vec4q_to_vec4f(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                        emittedChecked = true;
                    } else if (!srcSlice && VexStr_equalsC(srcTy, "Vec2_fix64") && VexStr_equalsC(dstTy, "Vec2_f64")) {
                        fputs("vex_vec2q_to_vec2d(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                        emittedChecked = true;
                    } else if (!srcSlice && VexStr_equalsC(srcTy, "Vec3_fix64") && VexStr_equalsC(dstTy, "Vec3_f64")) {
                        fputs("vex_vec3q_to_vec3d(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                        emittedChecked = true;
                    } else if (!srcSlice && VexStr_equalsC(srcTy, "Vec4_fix64") && VexStr_equalsC(dstTy, "Vec4_f64")) {
                        fputs("vex_vec4q_to_vec4d(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                        emittedChecked = true;
                    } else if (!srcSlice && VexStr_equalsC(srcTy, "Vec2_f32") && VexStr_equalsC(dstTy, "Vec2_fix64")) {
                        fputs("vex_vec2q_from_vec2f(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                        emittedChecked = true;
                    } else if (!srcSlice && VexStr_equalsC(srcTy, "Vec3_f32") && VexStr_equalsC(dstTy, "Vec3_fix64")) {
                        fputs("vex_vec3q_from_vec3f(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                        emittedChecked = true;
                    } else if (!srcSlice && VexStr_equalsC(srcTy, "Vec4_f32") && VexStr_equalsC(dstTy, "Vec4_fix64")) {
                        fputs("vex_vec4q_from_vec4f(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                        emittedChecked = true;
                    } else if (!srcSlice && VexStr_equalsC(srcTy, "Vec2_f64") && VexStr_equalsC(dstTy, "Vec2_fix64")) {
                        fputs("vex_vec2q_from_vec2d(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                        emittedChecked = true;
                    } else if (!srcSlice && VexStr_equalsC(srcTy, "Vec3_f64") && VexStr_equalsC(dstTy, "Vec3_fix64")) {
                        fputs("vex_vec3q_from_vec3d(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                        emittedChecked = true;
                    } else if (!srcSlice && VexStr_equalsC(srcTy, "Vec4_f64") && VexStr_equalsC(dstTy, "Vec4_fix64")) {
                        fputs("vex_vec4q_from_vec4d(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                        emittedChecked = true;
                    } else if (!srcSlice && VexStr_equalsC(srcTy, "fix128") && !VexStr_equalsC(dstTy, "fix128")) {
                        if (VexStr_equalsC(dstTy, "f32")) {
                            fputs("vex_fix128_to_f32(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                            emittedChecked = true;
                        } else if (VexStr_equalsC(dstTy, "f64")) {
                            fputs("vex_fix128_to_f64(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                            emittedChecked = true;
                        } else if (VexStr_equalsC(dstTy, "i32")) {
                            fputs("vex_fix128_to_i32(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                            emittedChecked = true;
                        } else if (VexStr_equalsC(dstTy, "i64")) {
                            fputs("vex_fix128_to_i64(", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputc(')', out);
                            emittedChecked = true;
                        } else if (VexStr_equalsC(dstTy, "fix64")) {
                            fputs("((fix64)((", out); VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand); fputs(") >> 32))", out);
                            emittedChecked = true;
                        }
                    } else if (!srcSlice && vex_prim_is_fixed(dstTy) && !vex_prim_is_fixed(srcTy)) {
                        bool is128 = VexStr_equalsC(dstTy, "fix128");
                        if (VexEmit_isFloatTypeName(srcTy) || VexStr_equalsC(srcTy, "float_lit")) {
                            fputs(is128 ? "vex_fix128_from_f64((f64)(" : "vex_fix64_from_f64((f64)(", out);
                            VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand);
                            fputs("))", out);
                            emittedChecked = true;
                        } else {
                            fputs(is128 ? "vex_fix128_from_i64((i64)(" : "vex_fix64_from_i64((i64)(", out);
                            VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand);
                            fputs("))", out);
                            emittedChecked = true;
                        }
                    } else if (!srcSlice && VexStr_equalsC(dstTy, "rgba8") && VexStr_equalsC(srcTy, "color")) {
                        fputs("vex_rgba8_from_color(", out);
                        VexEmit_expr(ctx, (*e).as.cast.operand);
                        fputc(')', out);
                        emittedChecked = true;
                    } else if (!srcSlice && VexStr_equalsC(dstTy, "color")) {
                        if ((*e).as.cast.operand && (*(*e).as.cast.operand).kind == VEX_EXPR_INT) {
                            VexEmit_emitColorFromIntLit(out, (*e).as.cast.operand);
                        } else {
                            fputs("vex_color_from_rgba8((u32)(", out);
                            VexEmit_expr(ctx, (*e).as.cast.operand);
                            fputs("))", out);
                        }
                        emittedChecked = true;
                    } else if (!(*ctx).inConstInit && !srcSlice && (VexEmit_isFloatTypeName(srcTy) || VexStr_equalsC(srcTy, "float_lit"))) {
                        if (VexStr_equalsC(dstTy, "i32")) {
                            fputs("vex_checked_f64_to_i32((f64)(", out);
                            VexEmit_expr(ctx, (*e).as.cast.operand);
                            fputs("), __FILE__, __LINE__)", out);
                            emittedChecked = true;
                        } else if (VexStr_equalsC(dstTy, "i64")) {
                            fputs("vex_checked_f64_to_i64((f64)(", out);
                            VexEmit_expr(ctx, (*e).as.cast.operand);
                            fputs("), __FILE__, __LINE__)", out);
                            emittedChecked = true;
                        } else if (VexStr_equalsC(dstTy, "u32")) {
                            fputs("vex_checked_f64_to_u32((f64)(", out);
                            VexEmit_expr(ctx, (*e).as.cast.operand);
                            fputs("), __FILE__, __LINE__)", out);
                            emittedChecked = true;
                        } else if (VexStr_equalsC(dstTy, "u64") || VexStr_equalsC(dstTy, "bytes")) {
                            fputs("((bytes) vex_checked_f64_to_u64((f64)(", out);
                            VexEmit_expr(ctx, (*e).as.cast.operand);
                            fputs("), __FILE__, __LINE__))", out);
                            emittedChecked = true;
                        }
                    }
                }
                if (!emittedChecked) {
                    VexStr castTy = (*e).as.cast.typeName;
                    if ((*e).as.cast.genericArgCount > 0u) {
                        VexStr subArgs[8];
                        bytes n = (*e).as.cast.genericArgCount < 8u ? (*e).as.cast.genericArgCount : 8u;
                        for (bytes g = 0u; g < n; g++) {
                            subArgs[g] = VexEmit_substType(ctx, (*e).as.cast.genericArgs[g]);
                        }
                        castTy = VexEmit_mangleGeneric((*ctx).arena, VexEmit_substType(ctx, castTy), subArgs, n);
                    }
                    fputs("((", out);
                    VexEmit_typeSpec(ctx, out, castTy, (*e).as.cast.isSlice);
                    fputs(")(", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand);
                    fputs("))", out);
                }
            }
            break;
        }

        case VEX_EXPR_POSTFIX: {
            readonly VexExpr *op = (*e).as.postfix.operand;
            readonly VexFile *pcls = VexEmit_getPrimWrapperClass(ctx, op);
            if (pcls) {
                VexStr vn = (*op).as.lit;
                bool isInc = (*e).as.postfix.op == VEX_TOK_PLUS_PLUS;
                if (VexStr_equalsC((*pcls).className, "Reactive")) {
                    fprintf(out,
                            "({ typeof_unqual(%.*s.value) _vex_old = %s(&%.*s.value, 1, memory_order_acq_rel); typeof_unqual(%.*s.value) _vex_new = (typeof_unqual(%.*s.value))(_vex_old %s 1); if (%.*s.onSet != nullptr) { %.*s.onSet(_vex_new); } if (%.*s.onChange != nullptr) { %.*s.onChange(_vex_new); } _vex_old; })",
                            (i32) vn.len, vn.data,
                            isInc ? "atomic_fetch_add_explicit" : "atomic_fetch_sub_explicit",
                            (i32) vn.len, vn.data,
                            (i32) vn.len, vn.data,
                            (i32) vn.len, vn.data,
                            isInc ? "+" : "-",
                            (i32) vn.len, vn.data,
                            (i32) vn.len, vn.data,
                            (i32) vn.len, vn.data,
                            (i32) vn.len, vn.data);
                } else if (VexStr_equalsC((*pcls).className, "Atomic")) {
                    fprintf(out, "%s(&%.*s.value, 1, memory_order_acq_rel)",
                            isInc ? "atomic_fetch_add_explicit" : "atomic_fetch_sub_explicit",
                            (i32) vn.len, vn.data);
                } else if (VexStr_equalsC((*pcls).className, "Sync")) {
                    fprintf(out,
                            "({ vex_sync_lock(&%.*s.locked); typeof_unqual(%.*s.value) _vex_old = %.*s.value%s; vex_sync_unlock(&%.*s.locked); _vex_old; })",
                            (i32) vn.len, vn.data,
                            (i32) vn.len, vn.data,
                            (i32) vn.len, vn.data,
                            isInc ? "++" : "--",
                            (i32) vn.len, vn.data);
                } else if (VexStr_equalsC((*pcls).className, "Maybe")) {
                    fprintf(out, "({ %.*s.present = true; %.*s.value%s; })",
                            (i32) vn.len, vn.data,
                            (i32) vn.len, vn.data,
                            isInc ? "++" : "--");
                } else {
                    VexStr pf = (*pcls).fields[0].name;
                    fprintf(out, "(%.*s.%.*s%s)",
                            (i32) vn.len, vn.data,
                            (i32) pf.len, pf.data,
                            isInc ? "++" : "--");
                }
            } else if (VexEmit_isTargetAtomic(ctx, op)) {
                fputs((*e).as.postfix.op == VEX_TOK_PLUS_PLUS
                          ? "atomic_fetch_add_explicit(&("
                          : "atomic_fetch_sub_explicit(&(", out);
                VexEmit_emitAtomicLValue(ctx, op);
                fputs("), 1, memory_order_acq_rel)", out);
            } else {
                fputc('(', out);
                VexEmit_expr(ctx, op);
                fputs((*e).as.postfix.op == VEX_TOK_PLUS_PLUS ? "++" : "--", out);
                fputc(')', out);
            }
            break;
        }

        case VEX_EXPR_FN_REF: {
            VexStr owner = (*e).as.fnRef.owner;
            VexStr target = (*e).as.fnRef.target;
            if (VexStr_equalsC(owner, "Console") && VexStr_equalsC(target, "print")) {
                fputs("&vex_console_print_strings", out);
                break;
            }
            readonly VexFile *targetCls = VexEmit_findClass(ctx, owner);
            if (targetCls && VexEmit_classHasExternFn(targetCls, target)) {
                fprintf(out, "(void*) &%.*s", (i32) target.len, target.data);
            } else {
                fprintf(out, "&%.*s_%.*s",
                        (i32) owner.len, owner.data,
                        (i32) target.len, target.data);
            }
            break;
        }

        case VEX_EXPR_MEMBER: {
            readonly VexExpr *obj = (*e).as.member.object;
            VexStr fld = (*e).as.member.field;
            if ((*obj).kind == VEX_EXPR_SELF) {
                readonly VexField *sf = VexEmit_resolveMemberField(ctx, e, nullptr);
                bool isWrap = VexEmit_isAtomicWrapperField(sf);
                if (sf && ((*sf).isAtomic || isWrap)) {
                    fputs("atomic_load_explicit(&(", out);
                    VexEmit_selfFieldAccess(ctx, fld);
                    if (isWrap) {
                        fputs(".value", out);
                    }
                    fputs("), memory_order_acquire)", out);
                } else {
                    VexEmit_selfFieldAccess(ctx, fld);
                }
                break;
            }
            if ((*obj).kind == VEX_EXPR_IDENT && VexStr_equalsC((*obj).as.lit, "context")) {
                if (VexStr_equalsC(fld, "arena")) {
                    fputs("vex_ctx_arena()", out);
                    break;
                }
                if (VexStr_equalsC(fld, "temp")) {
                    fputs("vex_ctx_temp()", out);
                    break;
                }
            }
            if (VexStr_equalsC(fld, "len")) {
                VexStr sliceElem;
                if (VexEmit_exprIsSlice(ctx, obj, &sliceElem)) {
                    VexEmit_emitExprUnwrapped(ctx, obj);
                    fputs(".len", out);
                    break;
                }
                if (VexEmit_exprIsString(ctx, obj)) {
                    fputs("vex_str_len(", out);
                    VexEmit_expr(ctx, obj);
                    fputc(')', out);
                    break;
                }
                bool objSl = false;
                VexStr objTy = VexEmit_inferExprType(ctx, obj, &objSl);
                if (!objSl && VexStr_equalsC(objTy, "range")) {
                    fputs("vex_range_len(", out);
                    VexEmit_emitExprUnwrapped(ctx, obj);
                    fputc(')', out);
                    break;
                }
            }
            if (VexStr_equalsC(fld, "r") || VexStr_equalsC(fld, "g") ||
                VexStr_equalsC(fld, "b") || VexStr_equalsC(fld, "a")) {
                bool objIsSlice = false;
                VexStr objTy = VexEmit_inferExprType(ctx, obj, &objIsSlice);
                if (!objIsSlice && VexStr_equalsC(objTy, "rgba8")) {
                    u32 shift = 0u;
                    if (VexStr_equalsC(fld, "r")) {
                        shift = 24u;
                    } else if (VexStr_equalsC(fld, "g")) {
                        shift = 16u;
                    } else if (VexStr_equalsC(fld, "b")) {
                        shift = 8u;
                    }
                    fputs("((u8)(((u32)(", out);
                    VexEmit_expr(ctx, obj);
                    fprintf(out, ") >> %uu) & 0xFFu))", shift);
                    break;
                }
            }
            if ((*obj).kind == VEX_EXPR_IDENT) {
                if ((*ctx).overseer) {
                    readonly VexFile *pOwner = nullptr;
                    readonly VexParamDecl *pDecl = vex_overseer_find_param_decl((*ctx).overseer, (*ctx).cur, (*obj).as.lit, &pOwner);
                    bytes pIdx = 0u;
                    if (pDecl && pOwner && vex_overseer_find_param_variant(pDecl, fld, &pIdx) != nullptr) {
                        fprintf(out, "((%.*s_%.*s){ .tag = %zuULL })",
                                (i32) (*pOwner).className.len, (*pOwner).className.data,
                                (i32) (*pDecl).name.len, (*pDecl).name.data,
                                pIdx);
                        break;
                    }
                    readonly VexEmitLocal *pLoc = VexEmit_findLocal(ctx, (*obj).as.lit);
                    if (pLoc && !(*pLoc).isSlice && (*pLoc).paramVariant.len > 0u) {
                        fprintf(out, "(%.*s.payload.%.*s_%.*s)",
                                (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                (i32) (*pLoc).paramVariant.len, (*pLoc).paramVariant.data,
                                (i32) fld.len, fld.data);
                        break;
                    }
                }
                if (VexStr_equalsC((*obj).as.lit, "File")) {
                    if (VexStr_equalsC(fld, "separator")) {
                        fputs("vex_os_file_separator()", out);
                        return;
                    }
                    if (VexStr_equalsC(fld, "pathSeparator")) {
                        fputs("vex_os_path_separator()", out);
                        return;
                    }
                }
                if (VexStr_equalsC((*obj).as.lit, "System") && VexStr_equalsC(fld, "lineSeparator")) {
                    fputs("vex_os_line_separator()", out);
                    return;
                }
                for (bytes i = 0u; i < (*ctx).fileCount; i++) {
                    if (VexEmit_classHasEnum(&(*ctx).files[i], (*obj).as.lit)) {
                        fprintf(out, "%.*s_%.*s",
                                (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                (i32) fld.len, fld.data);
                        return;
                    }
                }
                readonly VexFile *mcls = VexEmit_findClass(ctx, (*obj).as.lit);
                if (mcls && VexEmit_classHasExportedConst(mcls, fld)) {
                    fprintf(out, "%.*s_%.*s",
                            (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                            (i32) fld.len, fld.data);
                    return;
                }
                VexStr ltype = VexEmit_findLocalType(ctx, (*obj).as.lit);
                if (ltype.len > 0u) {
                    readonly VexFile *lcls = VexEmit_findClass(ctx, ltype);
                    if (lcls) {
                        readonly VexField *mf = VexEmit_resolveMemberField(ctx, e, nullptr);
                        bool isWrap = VexEmit_isAtomicWrapperField(mf);
                        bool isAt = mf && ((*mf).isAtomic || isWrap);
                        if (isAt) {
                            fputs("atomic_load_explicit(&(", out);
                        }
                        if (VexEmit_isValueClass(lcls)) {
                            fprintf(out, "%.*s.%.*s",
                                    (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                    (i32) fld.len, fld.data);
                        } else {
                            if (VexEmit_isProofSafe(ctx, e, VEX_CHECK_LIVE)) {
                                fprintf(out, "(*%.*s.ptr).",
                                        (i32) (*obj).as.lit.len, (*obj).as.lit.data);
                            } else {
                                fprintf(out, "(*(vex_checked_handle(%.*s.id, %.*s.ptr, __FILE__, __LINE__), %.*s.ptr)).",
                                        (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                        (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                        (i32) (*obj).as.lit.len, (*obj).as.lit.data);
                            }
                            VexEmit_emitBaseChain(ctx, out, lcls, fld);
                            fprintf(out, "%.*s", (i32) fld.len, fld.data);
                        }
                        if (isAt) {
                            fputs(isWrap ? ".value), memory_order_acquire)" : "), memory_order_acquire)", out);
                        }
                        return;
                    }
                }
            }
            if ((*obj).kind == VEX_EXPR_MEMBER && (*(*obj).as.member.object).kind == VEX_EXPR_IDENT) {
                readonly VexFile *owner = VexEmit_findClass(ctx, (*(*obj).as.member.object).as.lit);
                readonly VexFile *nestedCls = VexEmit_findClass(ctx, (*obj).as.member.field);
                if ((owner && VexEmit_classHasEnum(owner, (*obj).as.member.field)) ||
                    (nestedCls && VexEmit_classHasEnum(nestedCls, (*obj).as.member.field))) {
                    fprintf(out, "%.*s_%.*s",
                            (i32) (*obj).as.member.field.len, (*obj).as.member.field.data,
                            (i32) fld.len, fld.data);
                    return;
                }
            }
            readonly VexField *gmf = VexEmit_resolveMemberField(ctx, e, nullptr);
            bool isGWrap = VexEmit_isAtomicWrapperField(gmf);
            bool gObjSlice = false;
            VexStr gObjTy = VexEmit_inferExprType(ctx, obj, &gObjSlice);
            readonly VexFile *gObjCls = (!gObjSlice && gObjTy.len > 0u) ? VexEmit_findClass(ctx, gObjTy) : nullptr;
            bool gObjIsRef = (gObjCls && !VexEmit_isValueClass(gObjCls));
            if (gmf && ((*gmf).isAtomic || isGWrap)) {
                fputs("atomic_load_explicit(&(", out);
                if (gObjIsRef) {
                    fputs("(*(", out);
                    VexEmit_expr(ctx, obj);
                    fputs(").ptr).", out);
                    VexEmit_emitBaseChain(ctx, out, gObjCls, fld);
                    fprintf(out, "%.*s%s), memory_order_acquire)",
                            (i32) fld.len, fld.data, isGWrap ? ".value" : "");
                } else {
                    VexEmit_expr(ctx, obj);
                    fprintf(out, ".%.*s%s), memory_order_acquire)",
                            (i32) fld.len, fld.data, isGWrap ? ".value" : "");
                }
            } else if (gObjIsRef) {
                fputs("(*(", out);
                VexEmit_expr(ctx, obj);
                fputs(").ptr).", out);
                VexEmit_emitBaseChain(ctx, out, gObjCls, fld);
                fprintf(out, "%.*s", (i32) fld.len, fld.data);
            } else {
                VexEmit_expr(ctx, obj);
                fprintf(out, ".%.*s", (i32) fld.len, fld.data);
            }
            break;
        }

        case VEX_EXPR_CALL: {
            readonly VexExpr *callee = (*e).as.call.callee;

            if ((*e).as.call.isConstructDelegate) {
                VexStr cname = (*ctx).activeMangledClass.len > 0u
                                   ? (*ctx).activeMangledClass
                                   : (*(*ctx).cur).className;
                if (VexEmit_isValueClass((*ctx).cur)) {
                    fprintf(out, "self = %.*s_%zu(", (i32) cname.len, cname.data, (*e).as.call.argCount);
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        if (i > 0u) {
                            fputs(", ", out);
                        }
                        VexEmit_expr(ctx, (*e).as.call.args[i]);
                    }
                } else {
                    fprintf(out, "self = %.*s_%zu(vex_arena", (i32) cname.len, cname.data, (*e).as.call.argCount);
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        fputs(", ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[i]);
                    }
                }
                fputc(')', out);
                return;
            }

            if ((*callee).kind == VEX_EXPR_IDENT) {
                readonly VexEmitLocal *fnLoc = VexEmit_findLocal(ctx, (*callee).as.lit);
                if (fnLoc && (*fnLoc).isFnVar && (*fnLoc).fnVariadic) {
                    VexStr vty = (*fnLoc).fnVarParam0.len > 0u
                                 ? (*fnLoc).fnVarParam0
                                 : VexStr_fromC("string");
                    fprintf(out, "%.*s(", (i32) (*callee).as.lit.len, (*callee).as.lit.data);
                    VexStr dummyElem;
                    if ((*e).as.call.argCount == 1u &&
                        VexEmit_exprIsSlice(ctx, (*e).as.call.args[0], &dummyElem)) {
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                    } else if ((*e).as.call.argCount == 0u) {
                        fputs("((", out);
                        VexEmit_typeSpec(ctx, out, vty, true);
                        fputs("){ nullptr, 0u })", out);
                    } else {
                        fputs("((", out);
                        VexEmit_typeSpec(ctx, out, vty, true);
                        fputs("){ (", out);
                        VexEmit_typeCtx(ctx, out, vty);
                        fputs("[]){ ", out);
                        for (bytes k = 0u; k < (*e).as.call.argCount; k++) {
                            if (k > 0u) {
                                fputs(", ", out);
                            }
                            VexEmit_expr(ctx, (*e).as.call.args[k]);
                        }
                        fprintf(out, " }, %zuu })", (*e).as.call.argCount);
                    }
                    fputc(')', out);
                    return;
                }
                if (VexStr_equalsC((*callee).as.lit, "String") && (*e).as.call.argCount == 1u) {
                    fputs("vex_utf8_to_string(vex_ctx_arena(), ", out);
                    VexEmit_expr(ctx, (*e).as.call.args[0]);
                    fputc(')', out);
                    return;
                }
                if (VexEmit_isVecType((*callee).as.lit)) {
                    bool isVecQ = VexStr_equalsC((*callee).as.lit, "Vec2_fix64") ||
                                  VexStr_equalsC((*callee).as.lit, "Vec3_fix64") ||
                                  VexStr_equalsC((*callee).as.lit, "Vec4_fix64");
                    fprintf(out, "((%.*s){ ", (i32) (*callee).as.lit.len, (*callee).as.lit.data);
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        if (i > 0u) {
                            fputs(", ", out);
                        }
                        if (isVecQ) {
                            VexEmit_emitFixedExpr(ctx, VexStr_fromC("fix64"), (*e).as.call.args[i]);
                        } else {
                            VexEmit_expr(ctx, (*e).as.call.args[i]);
                        }
                    }
                    fputs(" })", out);
                    return;
                }
                readonly VexFile *targetCls = VexEmit_findClass(ctx, (*callee).as.lit);
                if (targetCls && (*targetCls).hasStruct) {
                    VexStr cname = (*targetCls).className;
                    if ((*e).as.call.genericArgCount > 0u) {
                        VexStr subArgs[8];
                        bytes n = (*e).as.call.genericArgCount < 8u ? (*e).as.call.genericArgCount : 8u;
                        for (bytes g = 0u; g < n; g++) {
                            subArgs[g] = VexEmit_substType(ctx, (*e).as.call.genericArgs[g]);
                        }
                        cname = VexEmit_mangleGeneric((*ctx).arena, cname, subArgs, n);
                    }
                    readonly VexMethod *ctor = nullptr;
                    for (bytes mi = 0u; mi < (*targetCls).methodCount; mi++) {
                        if ((*targetCls).methods[mi].isConstruct &&
                            (*targetCls).methods[mi].paramCount == (*e).as.call.argCount) {
                            ctor = &(*targetCls).methods[mi];
                            break;
                        }
                    }
                    VexStr ctorSubArgs[8];
                    bytes ctorSubN = 0u;
                    if ((*e).as.call.genericArgCount > 0u) {
                        ctorSubN = (*e).as.call.genericArgCount < 8u ? (*e).as.call.genericArgCount : 8u;
                        for (bytes g = 0u; g < ctorSubN; g++) {
                            ctorSubArgs[g] = VexEmit_substType(ctx, (*e).as.call.genericArgs[g]);
                        }
                    }
                    if (VexEmit_isValueClass(targetCls)) {
                        fprintf(out, "%.*s_%zu(", (i32) cname.len, cname.data, (*e).as.call.argCount);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            if (i > 0u) {
                                fputs(", ", out);
                            }
                            VexStr pTy;
                            pTy.data = nullptr;
                            pTy.len = 0u;
                            if (ctor && i < (*ctor).paramCount) {
                                pTy = VexEmit_substType(ctx, (*ctor).params[i].typeName);
                                for (bytes g = 0u; g < ctorSubN && g < (*targetCls).genericParamCount; g++) {
                                    if (VexStr_equals(pTy, (*targetCls).genericParams[g])) {
                                        pTy = ctorSubArgs[g];
                                        break;
                                    }
                                }
                            }
                            if (ctor && i < (*ctor).paramCount && !(*ctor).params[i].isSlice &&
                                vex_prim_is_fixed(pTy)) {
                                VexEmit_emitFixedExpr(ctx, pTy, (*e).as.call.args[i]);
                            } else if (!ctor || i >= (*ctor).paramCount ||
                                       !VexEmit_emitSubclassUpcastIfNeeded(
                                           ctx, (*e).as.call.args[i], pTy, (*ctor).params[i].isSlice)) {
                                VexEmit_expr(ctx, (*e).as.call.args[i]);
                            }
                        }
                    } else {
                        fprintf(out, "%.*s_%zu(vex_ctx_arena()", (i32) cname.len, cname.data, (*e).as.call.argCount);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            fputs(", ", out);
                            if (!ctor || i >= (*ctor).paramCount ||
                                !VexEmit_emitSubclassUpcastIfNeeded(
                                    ctx, (*e).as.call.args[i],
                                    VexEmit_substType(ctx, (*ctor).params[i].typeName),
                                    (*ctor).params[i].isSlice)) {
                                VexEmit_expr(ctx, (*e).as.call.args[i]);
                            }
                        }
                    }
                    fputc(')', out);
                    return;
                }
                if (!VexEmit_classHasExternFn((*ctx).cur, (*callee).as.lit) &&
                    (VexEmit_classHasMethod((*ctx).cur, (*callee).as.lit) ||
                     vex_overseer_find_impl_method((*ctx).overseer, (*ctx).cur, (*callee).as.lit, nullptr) != nullptr)) {
                    VexStr cname = (*ctx).activeMangledClass.len > 0u
                                       ? (*ctx).activeMangledClass
                                       : (*(*ctx).cur).className;
                    readonly VexMethod *resolved = VexEmit_resolveMethodOverload(
                        ctx, (*ctx).cur, (*callee).as.lit, false,
                        (*e).as.call.args, (*e).as.call.argCount);
                    if (resolved && !VexEmit_methodUsesGenericParam((*ctx).cur, resolved)) {
                        cname = (*(*ctx).cur).className;
                    }
                    if (resolved && (*ctx).overseer && (*e).as.call.argCount >= 1u &&
                        (*resolved).paramCount >= 1u && !(*resolved).params[0].isSelf && !(*resolved).params[0].isSlice) {
                        readonly VexFile *dpOwner = nullptr;
                        readonly VexParamDecl *dpDecl = nullptr;
                        VexStr p0Ty = (*resolved).params[0].typeName;
                        bool isVariantOverload = false;
                        if ((*resolved).params[0].paramVariantName.len > 0u) {
                            dpDecl = vex_overseer_find_param_decl((*ctx).overseer, (*ctx).cur, p0Ty, &dpOwner);
                            if (!dpDecl && VexStr_equals(p0Ty, (*(*ctx).cur).className)) {
                                (discard) vex_overseer_find_param_variant_unqualified((*ctx).overseer, (*ctx).cur, (*resolved).params[0].paramVariantName, &dpDecl, &dpOwner, nullptr);
                            }
                            isVariantOverload = (dpDecl != nullptr && dpOwner != nullptr);
                        } else if (p0Ty.len > 0u && !vex_overseer_is_known_type((*ctx).overseer, (*ctx).cur, p0Ty)) {
                            isVariantOverload = (vex_overseer_find_param_variant_unqualified((*ctx).overseer, (*ctx).cur, p0Ty, &dpDecl, &dpOwner, nullptr) != nullptr && dpDecl != nullptr && dpOwner != nullptr);
                        }
                        if (isVariantOverload && dpDecl && dpOwner) {
                            bool retVoid = ((*resolved).returnType.len == 0u || VexStr_equalsC((*resolved).returnType, "void") || VexStr_equalsC((*resolved).returnType, "fn"));
                            fprintf(out, "({ %.*s_%.*s _vex_pv = (",
                                    (i32) (*dpOwner).className.len, (*dpOwner).className.data,
                                    (i32) (*dpDecl).name.len, (*dpDecl).name.data);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs("); ", out);
                            if (!retVoid) {
                                VexEmit_typeSpec(ctx, out, (*resolved).returnType, (*resolved).returnIsSlice);
                                fputs(" _vex_pvr = {0}; ", out);
                            }
                            fputs("switch (_vex_pv.tag) { ", out);
                            for (bytes vi = 0u; vi < (*dpDecl).variantCount; vi++) {
                                readonly VexMethod *vm = nullptr;
                                for (bytes mi = 0u; mi < (*(*ctx).cur).methodCount; mi++) {
                                    readonly VexMethod *cand = &(*(*ctx).cur).methods[mi];
                                    if ((*cand).isConstruct || (*cand).isDeconstruct || !VexStr_equals((*cand).name, (*callee).as.lit) || (*cand).paramCount == 0u) {
                                        continue;
                                    }
                                    if (VexStr_equals((*cand).params[0].paramVariantName, (*dpDecl).variants[vi].name) ||
                                        ((*cand).params[0].paramVariantName.len == 0u && VexStr_equals((*cand).params[0].typeName, (*dpDecl).variants[vi].name))) {
                                        vm = cand;
                                        break;
                                    }
                                }
                                if (vm) {
                                    fprintf(out, "case %zuULL: ", vi);
                                    if (!retVoid) {
                                        fputs("_vex_pvr = ", out);
                                    }
                                    VexEmit_emitMethodCName(ctx, out, cname, (*ctx).cur, vm);
                                    fputs("(_vex_pv", out);
                                    for (bytes ai = 1u; ai < (*e).as.call.argCount; ai++) {
                                        fputs(", ", out);
                                        VexEmit_expr(ctx, (*e).as.call.args[ai]);
                                    }
                                    fputs("); break; ", out);
                                }
                            }
                            fputs("default: break; } ", out);
                            if (!retVoid) {
                                fputs("_vex_pvr; ", out);
                            }
                            fputs("})", out);
                            return;
                        }
                    }
                    if (resolved) {
                        VexEmit_emitMethodCName(ctx, out, cname, (*ctx).cur, resolved);
                    } else {
                        resolved = vex_overseer_find_impl_method((*ctx).overseer, (*ctx).cur, (*callee).as.lit, nullptr);
                        fprintf(out, "%.*s_%.*s",
                                (i32) cname.len, cname.data,
                                (i32) (*callee).as.lit.len, (*callee).as.lit.data);
                    }
                    fputc('(', out);
                    bytes emittedArgs = 0u;
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        readonly VexExpr *ca = (*e).as.call.args[i];
                        if (ca && (*ca).kind == VEX_EXPR_IDENT &&
                            (*ctx).activePackParamName.len > 0u &&
                            VexStr_equals((*ca).as.lit, (*ctx).activePackParamName)) {
                            for (bytes k = (*ctx).activePackStartIdx; k < (*ctx).substArgCount; k++) {
                                if (emittedArgs > 0u) {
                                    fputs(", ", out);
                                }
                                fprintf(out, "_vex_pack_%zu", k - (*ctx).activePackStartIdx);
                                emittedArgs = emittedArgs + 1u;
                            }
                        } else {
                            if (emittedArgs > 0u) {
                                fputs(", ", out);
                            }
                            bool emittedUp = false;
                            if (resolved && i < (*resolved).paramCount) {
                                VexStr pty = (*resolved).params[i].isSelf
                                             ? (*(*ctx).cur).className
                                             : VexEmit_substType(ctx, (*resolved).params[i].typeName);
                                if (!(*resolved).params[i].isSelf && !(*resolved).params[i].isSlice &&
                                    VexStr_equalsC(pty, "range") && ca &&
                                    (*ca).kind == VEX_EXPR_VIEW_LIT && (*ca).as.viewLit.itemCount == 2u) {
                                    fputs("vex_range_make((i64)(", out);
                                    VexEmit_emitExprUnwrapped(ctx, (*ca).as.viewLit.items[0]);
                                    fputs("), (i64)(", out);
                                    VexEmit_emitExprUnwrapped(ctx, (*ca).as.viewLit.items[1]);
                                    fputs("))", out);
                                    emittedUp = true;
                                }
                                if (!emittedUp && !(*resolved).params[i].isSelf && !(*resolved).params[i].isSlice) {
                                    bool argSlice = false;
                                    VexStr argTy = VexEmit_inferExprType(ctx, ca, &argSlice);
                                    if (!argSlice && (vex_prim_is_bits(pty) || (vex_prim_is_bits(argTy) && !VexStr_equals(pty, argTy)))) {
                                        VexEmit_emitBitCastExpr(ctx, pty, ca);
                                        emittedUp = true;
                                    }
                                }
                                if (!emittedUp) {
                                    emittedUp = VexEmit_emitSubclassUpcastIfNeeded(
                                        ctx, ca, pty, (*resolved).params[i].isSlice);
                                }
                            }
                            if (!emittedUp) {
                                VexEmit_expr(ctx, ca);
                            }
                            emittedArgs = emittedArgs + 1u;
                        }
                    }
                    fputc(')', out);
                    return;
                }
            }

            if ((*callee).kind == VEX_EXPR_MEMBER &&
                (*(*callee).as.member.object).kind == VEX_EXPR_SELF &&
                !VexEmit_classHasOwnFnField((*ctx).cur, (*callee).as.member.field) &&
                (VexEmit_classHasMethod((*ctx).cur, (*callee).as.member.field) ||
                 vex_overseer_find_impl_method((*ctx).overseer, (*ctx).cur, (*callee).as.member.field, nullptr) != nullptr)) {
                VexStr cname = (*ctx).activeMangledClass.len > 0u
                                   ? (*ctx).activeMangledClass
                                   : (*(*ctx).cur).className;
                readonly VexMethod *resolved = VexEmit_resolveMethodOverload(
                    ctx, (*ctx).cur, (*callee).as.member.field, true,
                    (*e).as.call.args, (*e).as.call.argCount);
                if (resolved && !VexEmit_methodUsesGenericParam((*ctx).cur, resolved)) {
                    cname = (*(*ctx).cur).className;
                }
                bool takesSelf = resolved ? (*resolved).hasSelf : true;
                if (resolved) {
                    VexEmit_emitMethodCName(ctx, out, cname, (*ctx).cur, resolved);
                } else {
                    fprintf(out, "%.*s_%.*s",
                            (i32) cname.len, cname.data,
                            (i32) (*callee).as.member.field.len, (*callee).as.member.field.data);
                }
                fputc('(', out);
                if (takesSelf) {
                    if (VexEmit_isValueClass((*ctx).cur) && (*ctx).inConstruct) {
                        fputs("&self", out);
                    } else {
                        fputs("self", out);
                    }
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        fputs(", ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[i]);
                    }
                } else {
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        if (i > 0u) {
                            fputs(", ", out);
                        }
                        VexEmit_expr(ctx, (*e).as.call.args[i]);
                    }
                }
                fputc(')', out);
                return;
            }

            if ((*callee).kind == VEX_EXPR_MEMBER && (*(*callee).as.member.object).kind == VEX_EXPR_IDENT) {
                VexStr clsName = (*(*callee).as.member.object).as.lit;
                VexStr fnName = (*callee).as.member.field;

                if (VexStr_equalsC(clsName, "Console")) {
                    if (VexStr_equalsC(fnName, "print") || VexStr_equalsC(fnName, "println")) {
                        if ((*e).as.call.argCount == 0u) {
                            fputs("do { (void) putchar('\\n'); } while (0)", out);
                            return;
                        }
                        if ((*e).as.call.argCount == 1u &&
                            (*e).as.call.args[0] &&
                            (*(*e).as.call.args[0]).kind == VEX_EXPR_STRING) {
                            VexStr lit = (*(*e).as.call.args[0]).as.lit;
                            fprintf(out, "do { (void) puts(%.*s); } while (0)", (i32) lit.len, lit.data);
                            return;
                        }
                        fputs("do { ", out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            fputs("vex_print_one(", out);
                            VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[i]);
                            fputs("); ", out);
                        }
                        fputs("vex_print_nl(); } while (0)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "write")) {
                        fputs("do { ", out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            fputs("vex_print_one(", out);
                            VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[i]);
                            fputs("); ", out);
                        }
                        fputs("} while (0)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "cprint")) {
                        fputs("do { ", out);
                        if ((*e).as.call.argCount > 0u) {
                            fputs("vex_console_color_begin(", out);
                            VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                            fputs("); ", out);
                            for (bytes i = 1u; i < (*e).as.call.argCount; i++) {
                                fputs("vex_print_one(", out);
                                VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[i]);
                                fputs("); ", out);
                            }
                            fputs("vex_console_color_end(); ", out);
                        }
                        fputs("vex_print_nl(); } while (0)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "cwrite")) {
                        fputs("do { ", out);
                        if ((*e).as.call.argCount > 0u) {
                            fputs("vex_console_color_begin(", out);
                            VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                            fputs("); ", out);
                            for (bytes i = 1u; i < (*e).as.call.argCount; i++) {
                                fputs("vex_print_one(", out);
                                VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[i]);
                                fputs("); ", out);
                            }
                            fputs("vex_console_color_end(); ", out);
                        }
                        fputs("} while (0)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "printf")) {
                        if ((*e).as.call.argCount == 0u) {
                            fputs("((int) 0)", out);
                            return;
                        }
                        fputs("printf(", out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            if (i > 0u) {
                                fputs(", ", out);
                            }
                            readonly VexExpr *pa = (*e).as.call.args[i];
                            if (pa && (*pa).kind == VEX_EXPR_STRING) {
                                fprintf(out, "%.*s", (i32) (*pa).as.lit.len, (*pa).as.lit.data);
                            } else if (VexEmit_exprIsString(ctx, pa)) {
                                fputs("vex_str_cstr(vex_ctx_temp(), ", out);
                                VexEmit_emitExprUnwrapped(ctx, pa);
                                fputc(')', out);
                            } else {
                                VexEmit_emitExprUnwrapped(ctx, pa);
                            }
                        }
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "arguments")) {
                        if ((*e).as.call.argCount == 1u) {
                            VexStr elemTy;
                            if (VexEmit_exprIsSlice(ctx, (*e).as.call.args[0], &elemTy)) {
                                VexEmit_expr(ctx, (*e).as.call.args[0]);
                                return;
                            }
                        }
                        if ((*e).as.call.argCount == 0u) {
                            fputs("((VexSlice_string){ nullptr, 0u })", out);
                        } else {
                            fputs("((VexSlice_string){ (str[]){ ", out);
                            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                                if (i > 0u) {
                                    fputs(", ", out);
                                }
                                VexEmit_expr(ctx, (*e).as.call.args[i]);
                            }
                            fprintf(out, " }, %zuu })", (*e).as.call.argCount);
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "throw")) {
                        fputs("do { vex_throw_prefix(__FILE__, __LINE__); ", out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            fputs("vex_throw_one(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[i]);
                            fputs("); ", out);
                        }
                        fputs("vex_print_nl_stream(stderr); } while (0)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "error")) {
                        fputs("do { ", out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            fputs("vex_throw_one(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[i]);
                            fputs("); ", out);
                        }
                        fputs("vex_print_nl_stream(stderr); } while (0)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "warn")) {
                        fputs("do { vex_console_warn_prefix(__FILE__, __LINE__); ", out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            fputs("vex_throw_one(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[i]);
                            fputs("); ", out);
                        }
                        fputs("vex_print_nl_stream(stderr); } while (0)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "flush") && (*e).as.call.argCount == 0u) {
                        fputs("vex_console_flush()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "readLine") && (*e).as.call.argCount == 0u) {
                        fputs("vex_console_read_line(vex_ctx_arena())", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "readChar") && (*e).as.call.argCount == 0u) {
                        fputs("vex_console_read_char()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "isTty") && (*e).as.call.argCount == 0u) {
                        fputs("vex_console_is_tty()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "clear") && (*e).as.call.argCount == 0u) {
                        fputs("vex_console_clear()", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "System")) {
                    if (VexStr_equalsC(fnName, "crash")) {
                        fputs("do { vex_throw_prefix(__FILE__, __LINE__); ", out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            fputs("vex_throw_one(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[i]);
                            fputs("); ", out);
                        }
                        fputs("vex_print_nl_stream(stderr); vex_crash_now(__FILE__, __LINE__); } while (0)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "exit") && (*e).as.call.argCount == 1u) {
                        fputs("exit((int)(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs("))", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "osName") && (*e).as.call.argCount == 0u) {
                        fputs("vex_sys_os_name()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "arch") && (*e).as.call.argCount == 0u) {
                        fputs("vex_sys_arch()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "cpuCount") && (*e).as.call.argCount == 0u) {
                        fputs("vex_sys_cpu_count()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "pageSize") && (*e).as.call.argCount == 0u) {
                        fputs("vex_sys_page_size()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "pid") && (*e).as.call.argCount == 0u) {
                        fputs("vex_sys_pid()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "env") && (*e).as.call.argCount == 1u) {
                        fputs("vex_sys_env(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "currentTimeMillis") && (*e).as.call.argCount == 0u) {
                        fputs("vex_sys_time_millis()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "nanoTime") && (*e).as.call.argCount == 0u) {
                        fputs("vex_sys_time_nanos()", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "RawAbi")) {
                    if (VexStr_equalsC(fnName, "bufferAddress") && (*e).as.call.argCount == 1u) {
                        bool raSl = false;
                        VexStr raTy = VexEmit_inferExprType(ctx, (*e).as.call.args[0], &raSl);
                        if (raSl || (!VexStr_equalsC(raTy, "Array") && !VexStr_equalsC(raTy, "array"))) {
                            fputs("({ VexSlice_u8 _vex_ra = (", out);
                            VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                            fputs("); (_vex_ra.len > 0u && _vex_ra.ptr != nullptr) ? (u64)(uintptr_t)_vex_ra.ptr : 0ULL; })", out);
                            return;
                        }
                    }
                    if (VexStr_equalsC(fnName, "callPtr") && (*e).as.call.argCount == 7u) {
                        fputs("vex_raw_abi_call_ptr(", out);
                        for (bytes i = 0u; i < 7u; i++) {
                            if (i > 0u) {
                                fputs(", ", out);
                            }
                            fputs("(u64)(", out);
                            VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[i]);
                            fputc(')', out);
                        }
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "readI32") && (*e).as.call.argCount == 1u) {
                        fputs("vex_raw_abi_read_i32((u64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs("))", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Parallel")) {
                    if ((VexStr_equalsC(fnName, "setCPULanes") || VexStr_equalsC(fnName, "setCpuLanes")) &&
                        (*e).as.call.argCount == 1u) {
                        fputs("vex_parallel_set_cpu_lanes((u32)(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs("))", out);
                        return;
                    }
                    if ((VexStr_equalsC(fnName, "cpuLanes") || VexStr_equalsC(fnName, "getCPULanes")) &&
                        (*e).as.call.argCount == 0u) {
                        fputs("vex_parallel_cpu_lanes()", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Object")) {
                    if (VexStr_equalsC(fnName, "size") && (*e).as.call.argCount == 1u) {
                        readonly VexExpr *arg0 = (*e).as.call.args[0];
                        fputs("((bytes) sizeof(", out);
                        if (arg0 && (*arg0).kind == VEX_EXPR_IDENT && !VexEmit_findLocal(ctx, (*arg0).as.lit)) {
                            readonly VexFile *szCls = VexEmit_findClass(ctx, (*arg0).as.lit);
                            if (szCls && (*szCls).hasStruct && !VexEmit_isValueClass(szCls)) {
                                fprintf(out, "%.*sData", (i32) (*arg0).as.lit.len, (*arg0).as.lit.data);
                            } else {
                                VexEmit_typeCtx(ctx, out, (*arg0).as.lit);
                            }
                        } else {
                            VexEmit_expr(ctx, arg0);
                        }
                        fputs("))", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "align") && (*e).as.call.argCount == 1u) {
                        readonly VexExpr *arg0 = (*e).as.call.args[0];
                        fputs("((bytes) _Alignof(", out);
                        if (arg0 && (*arg0).kind == VEX_EXPR_IDENT && !VexEmit_findLocal(ctx, (*arg0).as.lit)) {
                            readonly VexFile *szCls = VexEmit_findClass(ctx, (*arg0).as.lit);
                            if (szCls && (*szCls).hasStruct && !VexEmit_isValueClass(szCls)) {
                                fprintf(out, "%.*sData", (i32) (*arg0).as.lit.len, (*arg0).as.lit.data);
                            } else {
                                VexEmit_typeCtx(ctx, out, (*arg0).as.lit);
                            }
                        } else {
                            fputs("typeof(", out);
                            VexEmit_expr(ctx, arg0);
                            fputc(')', out);
                        }
                        fputs("))", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "hash") && (*e).as.call.argCount == 1u) {
                        readonly VexExpr *arg0 = (*e).as.call.args[0];
                        VexStr hty;
                        if (VexEmit_exprIsClassHandle(ctx, arg0, &hty)) {
                            fputs("vex_hash_mix64((", out);
                            VexEmit_expr(ctx, arg0);
                            fputs(").id ^ (u64)(uintptr_t)(", out);
                            VexEmit_expr(ctx, arg0);
                            fputs(").ptr)", out);
                        } else if (VexEmit_exprIsString(ctx, arg0)) {
                            fputs("vex_hash_str(", out);
                            VexEmit_expr(ctx, arg0);
                            fputc(')', out);
                        } else {
                            fputs("vex_hash_mix64((u64)(", out);
                            VexEmit_expr(ctx, arg0);
                            fputs("))", out);
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "address") && (*e).as.call.argCount == 1u) {
                        readonly VexExpr *arg0 = (*e).as.call.args[0];
                        VexStr hty;
                        bool argSlice = false;
                        VexStr inferred = VexEmit_inferExprType(ctx, arg0, &argSlice);
                        if (VexEmit_exprIsClassHandle(ctx, arg0, &hty) ||
                            VexEmit_exprIsSlice(ctx, arg0, &hty) ||
                            VexStr_equalsC(inferred, "any")) {
                            fputs("((u64)(uintptr_t)(", out);
                            VexEmit_emitExprUnwrapped(ctx, arg0);
                            fputs(").ptr)", out);
                        } else if (VexEmit_exprIsString(ctx, arg0)) {
                            fputs("((u64)(uintptr_t)(", out);
                            VexEmit_expr(ctx, arg0);
                            fputs(").ptr)", out);
                        } else {
                            fputs("((u64)(uintptr_t)&(", out);
                            VexEmit_expr(ctx, arg0);
                            fputs("))", out);
                        }
                        return;
                    }
                    if ((VexStr_equalsC(fnName, "equals") || VexStr_equalsC(fnName, "isSame")) &&
                        (*e).as.call.argCount == 2u) {
                        VexStr hty;
                        if (VexEmit_exprIsClassHandle(ctx, (*e).as.call.args[0], &hty)) {
                            fputc('(', out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs(".ptr == ", out);
                            VexEmit_expr(ctx, (*e).as.call.args[1]);
                            fputs(".ptr && ", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs(".id == ", out);
                            VexEmit_expr(ctx, (*e).as.call.args[1]);
                            fputs(".id)", out);
                        } else if (VexStr_equalsC(fnName, "equals") &&
                                   (VexEmit_exprIsString(ctx, (*e).as.call.args[0]) ||
                                    VexEmit_exprIsString(ctx, (*e).as.call.args[1]))) {
                            fputs("vex_str_eq(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs(", ", out);
                            VexEmit_expr(ctx, (*e).as.call.args[1]);
                            fputc(')', out);
                        } else {
                            fputs("((", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs(") == (", out);
                            VexEmit_expr(ctx, (*e).as.call.args[1]);
                            fputs("))", out);
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "typeOf") && (*e).as.call.argCount == 1u) {
                        VexStr hty;
                        if (VexEmit_exprIsClassHandle(ctx, (*e).as.call.args[0], &hty)) {
                            fprintf(out, "(&%.*s_CLASS)", (i32) hty.len, hty.data);
                        } else {
                            fputs("VexClass_of(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputc(')', out);
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "typeName") && (*e).as.call.argCount == 1u) {
                        VexStr hty;
                        if (VexEmit_exprIsClassHandle(ctx, (*e).as.call.args[0], &hty)) {
                            fprintf(out, "VEX_STR_LIT(\"%.*s\")", (i32) hty.len, hty.data);
                        } else {
                            fputs("VexClass_name(VexClass_of(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs("))", out);
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "isNull") && (*e).as.call.argCount == 1u) {
                        VexEmit_emitSingleNullCheck(ctx, (*e).as.call.args[0]);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "anyNull")) {
                        if ((*e).as.call.argCount == 0u) {
                            fputs("false", out);
                            return;
                        }
                        fputc('(', out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            if (i > 0u) {
                                fputs(" || ", out);
                            }
                            VexEmit_emitSingleNullCheck(ctx, (*e).as.call.args[i]);
                        }
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "allNull")) {
                        if ((*e).as.call.argCount == 0u) {
                            fputs("true", out);
                            return;
                        }
                        fputc('(', out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            if (i > 0u) {
                                fputs(" && ", out);
                            }
                            VexEmit_emitSingleNullCheck(ctx, (*e).as.call.args[i]);
                        }
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "allLive")) {
                        if ((*e).as.call.argCount == 0u) {
                            fputs("true", out);
                            return;
                        }
                        fputc('(', out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            if (i > 0u) {
                                fputs(" && ", out);
                            }
                            fputs("(!", out);
                            VexEmit_emitSingleNullCheck(ctx, (*e).as.call.args[i]);
                            fputc(')', out);
                        }
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "requireNotNull") &&
                        ((*e).as.call.argCount == 1u || (*e).as.call.argCount == 2u)) {
                        readonly VexExpr *arg0 = (*e).as.call.args[0];
                        VexStr hty;
                        VexStr sly;
                        fputs("vex_require_not_null(", out);
                        if (VexEmit_exprIsClassHandle(ctx, arg0, &hty)) {
                            fputc('(', out);
                            VexEmit_expr(ctx, arg0);
                            fputs(".ptr == nullptr || ", out);
                            VexEmit_expr(ctx, arg0);
                            fputs(".id == 0u)", out);
                        } else if (VexEmit_exprIsSlice(ctx, arg0, &sly) || VexEmit_exprIsString(ctx, arg0)) {
                            fputs("((", out);
                            VexEmit_emitExprUnwrapped(ctx, arg0);
                            fputs(").ptr == nullptr)", out);
                        } else {
                            bool isSl = false;
                            VexStr at = VexEmit_inferExprType(ctx, arg0, &isSl);
                            if (VexStr_equalsC(at, "any")) {
                                fputc('(', out);
                                VexEmit_expr(ctx, arg0);
                                fputs(".ptr == nullptr)", out);
                            } else {
                                fputs("((", out);
                                VexEmit_expr(ctx, arg0);
                                fputs(") == nullptr)", out);
                            }
                        }
                        fputs(", ", out);
                        if ((*e).as.call.argCount == 2u) {
                            VexEmit_expr(ctx, (*e).as.call.args[1]);
                        } else {
                            fputs("VEX_STR_EMPTY", out);
                        }
                        fputs(", __FILE__, __LINE__)", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Class")) {
                    if (VexStr_equalsC(fnName, "of") && (*e).as.call.argCount == 1u) {
                        VexStr hty;
                        if (VexEmit_exprIsClassHandle(ctx, (*e).as.call.args[0], &hty)) {
                            fprintf(out, "(&%.*s_CLASS)", (i32) hty.len, hty.data);
                        } else {
                            fputs("VexClass_of(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputc(')', out);
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "name") && (*e).as.call.argCount == 1u) {
                        fputs("VexClass_name(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "size") && (*e).as.call.argCount == 1u) {
                        fputs("((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(") ? (*(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(")).size : (bytes) 0u)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "isInstance") && (*e).as.call.argCount == 2u) {
                        fputs("((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").cls != nullptr && (", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs(") != nullptr && ((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").cls == (", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs(") || vex_str_eq((*(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").cls).name, (*(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs(")).name)))", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "equals") && (*e).as.call.argCount == 2u) {
                        fputc('(', out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(".ptr == ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs(".ptr && ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(".id == ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs(".id)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "fields") && (*e).as.call.argCount == 1u) {
                        fputs("VexClass_fields(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "functions") && (*e).as.call.argCount == 1u) {
                        fputs("VexClass_functions(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "interfaces") && (*e).as.call.argCount == 1u) {
                        fputs("VexClass_interfaces(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Type") || VexStr_equalsC(clsName, "Coexist")) {
                    if (((VexStr_equalsC(clsName, "Type") && VexStr_equalsC(fnName, "of")) ||
                         (VexStr_equalsC(clsName, "Coexist") && VexStr_equalsC(fnName, "typeOf"))) &&
                        (*e).as.call.argCount == 1u) {
                        readonly VexExpr *arg0 = (*e).as.call.args[0];
                        bool argSlice = false;
                        VexStr argTy = VexEmit_inferExprType(ctx, arg0, &argSlice);
                        const VexStr *cArgs = nullptr;
                        bytes cArgCount = 0u;
                        VexStr cMangled;
                        cMangled.data = nullptr;
                        cMangled.len = 0u;
                        if (!argSlice && VexEmit_isCoexistType(argTy) &&
                            VexEmit_resolveExprGenericArgs(ctx, arg0, &cArgs, &cArgCount, &cMangled) &&
                            cMangled.len > 0u) {
                            fprintf(out, "(%.*s_ARM_TYPES[(", (i32) cMangled.len, cMangled.data);
                            VexEmit_expr(ctx, arg0);
                            fputs(").tag])", out);
                            return;
                        }
                        if (arg0 && (*arg0).kind == VEX_EXPR_IDENT && !VexEmit_findLocal(ctx, (*arg0).as.lit)) {
                            bool isModVar = false;
                            if ((*ctx).cur) {
                                for (bytes mi = 0u; mi < (*(*ctx).cur).modVarCount; mi++) {
                                    if (VexStr_equals((*(*ctx).cur).modVars[mi].name, (*arg0).as.lit)) {
                                        isModVar = true;
                                        break;
                                    }
                                }
                            }
                            if (!isModVar) {
                                VexEmit_emitTypeDescriptorRef(ctx, out, (*arg0).as.lit);
                                return;
                            }
                        }
                        VexEmit_emitTypeDescriptorRef(ctx, out, argTy);
                        return;
                    }
                    if (((VexStr_equalsC(clsName, "Type") && VexStr_equalsC(fnName, "is")) ||
                         (VexStr_equalsC(clsName, "Coexist") && VexStr_equalsC(fnName, "is"))) &&
                        (*e).as.call.argCount == 2u) {
                        readonly VexExpr *valE = (*e).as.call.args[0];
                        readonly VexExpr *tyE = (*e).as.call.args[1];
                        bool valSlice = false;
                        VexStr valTy = VexEmit_inferExprType(ctx, valE, &valSlice);
                        const VexStr *cArgs = nullptr;
                        bytes cArgCount = 0u;
                        VexStr cMangled;
                        cMangled.data = nullptr;
                        cMangled.len = 0u;
                        VexStr targetTy;
                        targetTy.data = nullptr;
                        targetTy.len = 0u;
                        if (tyE && (*tyE).kind == VEX_EXPR_IDENT) {
                            targetTy = (*tyE).as.lit;
                        }
                        if (!valSlice && VexEmit_isCoexistType(valTy) && targetTy.len > 0u &&
                            VexEmit_resolveExprGenericArgs(ctx, valE, &cArgs, &cArgCount, &cMangled)) {
                            bytes armIdx = 0u;
                            if (VexEmit_resolveCoexistArmIndex(ctx, cArgs, cArgCount, targetTy, false, &armIdx)) {
                                fputs("((", out);
                                VexEmit_expr(ctx, valE);
                                fprintf(out, ").tag == (u8) %zuu)", armIdx);
                            } else {
                                fputs("(false)", out);
                            }
                            return;
                        }
                        fputs("VexType_equals(", out);
                        VexEmit_emitTypeDescriptorRef(ctx, out, valTy);
                        fputs(", ", out);
                        if (targetTy.len > 0u) {
                            VexEmit_emitTypeDescriptorRef(ctx, out, targetTy);
                        } else {
                            VexEmit_expr(ctx, tyE);
                        }
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(clsName, "Type") && VexStr_equalsC(fnName, "name") && (*e).as.call.argCount == 1u) {
                        fputs("VexType_name(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(clsName, "Type") && VexStr_equalsC(fnName, "size") && (*e).as.call.argCount == 1u) {
                        fputs("VexType_size(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(clsName, "Type") && VexStr_equalsC(fnName, "isClass") && (*e).as.call.argCount == 1u) {
                        fputs("VexType_isClass(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(clsName, "Type") && VexStr_equalsC(fnName, "isPrimitive") && (*e).as.call.argCount == 1u) {
                        fputs("VexType_isPrimitive(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(clsName, "Type") && VexStr_equalsC(fnName, "asClass") && (*e).as.call.argCount == 1u) {
                        fputs("VexType_asClass(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(clsName, "Type") && VexStr_equalsC(fnName, "equals") && (*e).as.call.argCount == 2u) {
                        fputs("VexType_equals(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(", ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputc(')', out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Field")) {
                    if (VexStr_equalsC(fnName, "name") && (*e).as.call.argCount == 1u) {
                        fputs("VexField_name(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "type") && (*e).as.call.argCount == 1u) {
                        fputs("VexField_type(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "offset") && (*e).as.call.argCount == 1u) {
                        fputs("VexField_offset(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "isFinal") && (*e).as.call.argCount == 1u) {
                        fputs("VexField_isFinal(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "get") && (*e).as.call.argCount == 2u && (*e).as.call.genericArgCount == 1u) {
                        VexStr subT = VexEmit_substType(ctx, (*e).as.call.genericArgs[0]);
                        VexStr maybeMangled = VexEmit_mangleGeneric((*ctx).arena, VexStr_fromC("Maybe"), &subT, 1u);
                        readonly VexExpr *objArg = (*e).as.call.args[0];
                        readonly VexExpr *fldArg = (*e).as.call.args[1];
                        bool objSlice = false;
                        VexStr objTy = VexEmit_inferExprType(ctx, objArg, &objSlice);
                        VexStr hty;
                        bool objIsAny = !objSlice && VexStr_equalsC(objTy, "any");
                        bool objIsHandle = !objIsAny && VexEmit_exprIsClassHandle(ctx, objArg, &hty);
                        fputs("({ ", out);
                        fprintf(out, "%.*s _r = {0}; ", (i32) maybeMangled.len, maybeMangled.data);
                        fputs("const VexField *_f = (", out);
                        VexEmit_expr(ctx, fldArg);
                        fputs("); ", out);
                        if (objIsAny) {
                            fputs("VexAny _o = (", out);
                            VexEmit_expr(ctx, objArg);
                            fputs("); const void *_p = (_o.id != 0u) ? (vex_handle_truthy(_o.id, _o.ptr, __FILE__, __LINE__) ? _o.ptr : nullptr) : _o.ptr; ", out);
                            fputs("bytes _sz = (_o.cls != nullptr) ? (*_o.cls).size : 0u; ", out);
                        } else if (objIsHandle) {
                            fprintf(out, "%.*s _o = (", (i32) hty.len, hty.data);
                            VexEmit_expr(ctx, objArg);
                            fputs("); const void *_p = vex_handle_truthy(_o.id, _o.ptr, __FILE__, __LINE__) ? (const void*) _o.ptr : nullptr; ", out);
                            fputs("bytes _sz = sizeof(*_o.ptr); ", out);
                        } else {
                            fputs("auto _o = (", out);
                            VexEmit_expr(ctx, objArg);
                            fputs("); const void *_p = (const void*) &_o; bytes _sz = sizeof(_o); ", out);
                        }
                        fputs("if (_p != nullptr && _f != nullptr && (*_f).offset + sizeof(_r.value) <= _sz && VexType_equals((*_f).type, ", out);
                        VexEmit_emitTypeDescriptorRef(ctx, out, subT);
                        fputs(")) { memcpy(&_r.value, (const u8*) _p + (*_f).offset, sizeof(_r.value)); _r.present = true; } _r; })", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Relational")) {
                    if (VexStr_equalsC(fnName, "define") && (*e).as.call.argCount >= 2u) {
                        fputs("vex_rel_define(vex_str_cstr(vex_ctx_temp(), ", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs("), (u64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[1]);
                        fputs("), \"\")", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "get") && (*e).as.call.argCount >= 1u) {
                        fputs("((i64) vex_rel_get(vex_str_cstr(vex_ctx_temp(), ", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs(")))", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "set") && (*e).as.call.argCount >= 2u) {
                        fputs("vex_rel_set(vex_str_cstr(vex_ctx_temp(), ", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs("), (u64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[1]);
                        fputs("))", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "has") && (*e).as.call.argCount >= 1u) {
                        fputs("vex_rel_has(vex_str_cstr(vex_ctx_temp(), ", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs("))", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "fields") && (*e).as.call.argCount >= 1u) {
                        fputs("vex_str_from_cstr(vex_rel_fields(vex_str_cstr(vex_ctx_temp(), ", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs(")))", out);
                        return;
                    }
                }
                if (VexStr_equalsC(clsName, "Function") && (*e).as.call.argCount == 1u) {
                    readonly VexExpr *arg0 = (*e).as.call.args[0];
                    readonly VexFile *refCls = nullptr;
                    readonly VexMethod *refMeth = nullptr;
                    bool isLambdaRef = (arg0 && (*arg0).kind == VEX_EXPR_LAMBDA);
                    bool isBuiltinIntrRef = false;
                    VexStr builtinClsName;
                    VexStr builtinMethName;
                    memset(&builtinClsName, 0, sizeof(VexStr));
                    memset(&builtinMethName, 0, sizeof(VexStr));
                    if (arg0 && (*arg0).kind == VEX_EXPR_FN_REF) {
                        VexStr objLit = (*arg0).as.fnRef.owner;
                        VexStr tgtLit = (*arg0).as.fnRef.target;
                        refCls = VexEmit_findClass(ctx, objLit);
                        if (refCls) {
                            for (bytes mi = 0u; mi < (*refCls).methodCount; mi++) {
                                if (VexStr_equals((*refCls).methods[mi].name, tgtLit)) {
                                    refMeth = &(*refCls).methods[mi];
                                    break;
                                }
                            }
                        }
                        if (!refMeth && (VexEmit_isBuiltinIntrinsicClass(objLit) ||
                                         VexStr_equalsC(objLit, "String") ||
                                         VexStr_equalsC(objLit, "Array") ||
                                         VexStr_equalsC(objLit, "UTF8") ||
                                         VexStr_equalsC(objLit, "Math") ||
                                         VexStr_equalsC(objLit, "Memory"))) {
                            isBuiltinIntrRef = true;
                            builtinClsName = objLit;
                            builtinMethName = tgtLit;
                        }
                    } else if (arg0 && (*arg0).kind == VEX_EXPR_IDENT && (*ctx).cur) {
                        for (bytes mi = 0u; mi < (*(*ctx).cur).methodCount; mi++) {
                            if (VexStr_equals((*(*ctx).cur).methods[mi].name, (*arg0).as.lit)) {
                                refCls = (*ctx).cur;
                                refMeth = &(*(*ctx).cur).methods[mi];
                                break;
                            }
                        }
                    }
                    if (VexStr_equalsC(fnName, "getName")) {
                        if (refMeth) {
                            fprintf(out, "VEX_STR_LIT(\"%.*s\")", (i32) (*refMeth).name.len, (*refMeth).name.data);
                        } else if (isBuiltinIntrRef) {
                            fprintf(out, "VEX_STR_LIT(\"%.*s\")", (i32) builtinMethName.len, builtinMethName.data);
                        } else {
                            fputs("VEX_STR_LIT(\"anonymous\")", out);
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "getFullName")) {
                        if (refCls && refMeth) {
                            if ((*refCls).packageName.len > 0u) {
                                fprintf(out, "VEX_STR_LIT(\"%.*s.%.*s.%.*s\")",
                                        (i32) (*refCls).packageName.len, (*refCls).packageName.data,
                                        (i32) (*refCls).className.len, (*refCls).className.data,
                                        (i32) (*refMeth).name.len, (*refMeth).name.data);
                            } else {
                                fprintf(out, "VEX_STR_LIT(\"%.*s.%.*s\")",
                                        (i32) (*refCls).className.len, (*refCls).className.data,
                                        (i32) (*refMeth).name.len, (*refMeth).name.data);
                            }
                        } else if (isBuiltinIntrRef) {
                            fprintf(out, "VEX_STR_LIT(\"vex.lang.%.*s.%.*s\")",
                                    (i32) builtinClsName.len, builtinClsName.data,
                                    (i32) builtinMethName.len, builtinMethName.data);
                        } else {
                            fputs("VEX_STR_LIT(\"anonymous\")", out);
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "isDiscrete")) {
                        bool val = refCls && refMeth && ((*refCls).isDiscrete || (*refMeth).isDiscrete);
                        fputs(val ? "true" : "false", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "isHotcode")) {
                        bool val = refCls && refMeth && ((*refCls).isHotcode || (*refMeth).isHotcode || (*refCls).isDiscrete || (*refMeth).isDiscrete);
                        fputs(val ? "true" : "false", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "isColdcode")) {
                        bool val = refCls && refMeth && ((*refCls).isColdcode || (*refMeth).isColdcode);
                        fputs(val ? "true" : "false", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "isIntrinsic")) {
                        bool val = (refMeth && (*refMeth).isIntrinsic) || isBuiltinIntrRef;
                        fputs(val ? "true" : "false", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "address")) {
                        if (isLambdaRef) {
                            fprintf(out, "((u64)(uintptr_t)&_vex_lambda_%u)", (*arg0).as.lambda.lambdaId);
                        } else if (refCls && refMeth && !(*refMeth).isIntrinsic && !(*refMeth).isAbstract) {
                            fprintf(out, "((u64)(uintptr_t)&%.*s_%.*s)",
                                    (i32) (*refCls).className.len, (*refCls).className.data,
                                    (i32) (*refMeth).name.len, (*refMeth).name.data);
                        } else if ((refMeth && ((*refMeth).isIntrinsic || (*refMeth).isAbstract)) || isBuiltinIntrRef) {
                            fputs("0ull", out);
                        } else {
                            fputs("((u64)(uintptr_t)(", out);
                            VexEmit_expr(ctx, arg0);
                            fputs("))", out);
                        }
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "GpuCompute") && VexStr_equalsC(fnName, "fromDiscrete") &&
                    (*e).as.call.argCount == 2u && (*e).as.call.args[1] &&
                    (*(*e).as.call.args[1]).kind == VEX_EXPR_FN_REF) {
                    VexStr owner = (*(*e).as.call.args[1]).as.fnRef.owner;
                    VexStr target = (*(*e).as.call.args[1]).as.fnRef.target;
                    readonly VexFile *refCls = owner.len > 0u ? vex_overseer_find_class((*ctx).overseer, owner) : (*ctx).cur;
                    if (refCls) {
                        fputs("GpuCompute_fromCompiled(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fprintf(out, ", VEX_STR_LIT(vex_gpu_msl_%.*s_%.*s), VEX_STR_LIT(\"%.*s_%.*s\"), vex_gpu_spv_%.*s_%.*s, VEX_STR_LIT(\"main\"))",
                                (i32) (*refCls).className.len, (*refCls).className.data,
                                (i32) target.len, target.data,
                                (i32) (*refCls).className.len, (*refCls).className.data,
                                (i32) target.len, target.data,
                                (i32) (*refCls).className.len, (*refCls).className.data,
                                (i32) target.len, target.data);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Range") && VexStr_equalsC(fnName, "of") && (*e).as.call.argCount == 2u) {
                    fputs("VexRange_of(", out);
                    VexEmit_expr(ctx, (*e).as.call.args[0]);
                    fputs(", ", out);
                    VexEmit_expr(ctx, (*e).as.call.args[1]);
                    fputc(')', out);
                    return;
                }

                if (VexStr_equalsC(clsName, "Array") && VexStr_equalsC(fnName, "length") &&
                    (*e).as.call.argCount == 1u) {
                    VexStr elemTy;
                    if (VexEmit_exprIsSlice(ctx, (*e).as.call.args[0], &elemTy)) {
                        fputc('(', out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs(").len", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Array") &&
                    (VexStr_equalsC(fnName, "isEmpty") || VexStr_equalsC(fnName, "hasItems")) &&
                    (*e).as.call.argCount == 1u) {
                    VexStr elemTy;
                    bool isEmpty = VexStr_equalsC(fnName, "isEmpty");
                    if (VexEmit_exprIsSlice(ctx, (*e).as.call.args[0], &elemTy)) {
                        fputs("({ typeof(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs(") _vex_sl = (", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs(isEmpty ? "); (_vex_sl.ptr == nullptr || _vex_sl.len == 0u); })"
                                      : "); (_vex_sl.ptr != nullptr && _vex_sl.len > 0u); })", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Array") && VexStr_equalsC(fnName, "has") &&
                    (*e).as.call.argCount == 2u) {
                    VexStr elemTy;
                    if (VexEmit_exprIsSlice(ctx, (*e).as.call.args[0], &elemTy)) {
                        fputs("({ typeof(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs(") _vex_sl = (", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs("); typeof(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs(") _vex_v = (", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs("); bool _vex_hit = false; if (_vex_sl.ptr != nullptr) { for (bytes _vex_i = 0u; _vex_i < _vex_sl.len; _vex_i++) { if (", out);
                        if (VexStr_equalsC(elemTy, "string")) {
                            fputs("vex_str_eq(_vex_sl.ptr[_vex_i], _vex_v)", out);
                        } else {
                            fputs("_vex_sl.ptr[_vex_i] == _vex_v", out);
                        }
                        fputs(") { _vex_hit = true; break; } } } _vex_hit; })", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Array") && VexStr_equalsC(fnName, "copy") &&
                    (*e).as.call.argCount == 1u) {
                    VexStr elemTy;
                    if (VexEmit_exprIsSlice(ctx, (*e).as.call.args[0], &elemTy)) {
                        fprintf(out, "VexSlice_%.*s_copy(vex_ctx_arena(), ", (i32) elemTy.len, elemTy.data);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Array") && (*e).as.call.argCount == 2u &&
                    (VexStr_equalsC(fnName, "filter") || VexStr_equalsC(fnName, "forEach") ||
                     VexStr_equalsC(fnName, "any") || VexStr_equalsC(fnName, "all") ||
                     VexStr_equalsC(fnName, "count"))) {
                    VexStr elemTy;
                    if (VexEmit_exprIsSlice(ctx, (*e).as.call.args[0], &elemTy)) {
                        if (VexStr_equalsC(fnName, "filter")) {
                            fprintf(out, "VexSlice_%.*s_filter(vex_ctx_arena(), ", (i32) elemTy.len, elemTy.data);
                        } else {
                            fprintf(out, "VexSlice_%.*s_%.*s(", (i32) elemTy.len, elemTy.data,
                                    (i32) fnName.len, fnName.data);
                        }
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs(", ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputc(')', out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "UTF8")) {
                    if (VexStr_equalsC(fnName, "toString") && (*e).as.call.argCount == 1u) {
                        fputs("vex_utf8_to_string(vex_ctx_arena(), ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "fromString") && (*e).as.call.argCount == 1u) {
                        fputs("vex_utf8_from_string(vex_ctx_arena(), ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "are") || VexStr_equalsC(fnName, "none")) {
                        bool isNone = VexStr_equalsC(fnName, "none");
                        if ((*e).as.call.argCount <= 1u) {
                            fputs(isNone ? "true" : "false", out);
                            return;
                        }
                        fputs("({ u8 _vex_uc = (u8)(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(isNone ? "); (!(" : "); (", out);
                        for (bytes i = 1u; i < (*e).as.call.argCount; i++) {
                            if (i > 1u) {
                                fputs(" || ", out);
                            }
                            fputs("(_vex_uc == (u8)(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[i]);
                            fputs("))", out);
                        }
                        fputs(isNone ? ")); })" : "); })", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "between") && (*e).as.call.argCount == 3u) {
                        fputs("({ u8 _vex_uc = (u8)(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs("); (_vex_uc >= (u8)(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs(") && _vex_uc <= (u8)(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[2]);
                        fputs(")); })", out);
                        return;
                    }
                    if ((*e).as.call.argCount == 1u) {
                        if (VexStr_equalsC(fnName, "isAlpha")) {
                            fputs("({ u8 _vex_uc = (u8)(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs("); ((_vex_uc >= (u8)'A' && _vex_uc <= (u8)'Z') || (_vex_uc >= (u8)'a' && _vex_uc <= (u8)'z')); })", out);
                            return;
                        }
                        if (VexStr_equalsC(fnName, "isDigit")) {
                            fputs("({ u8 _vex_uc = (u8)(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs("); (_vex_uc >= (u8)'0' && _vex_uc <= (u8)'9'); })", out);
                            return;
                        }
                        if (VexStr_equalsC(fnName, "isHex")) {
                            fputs("({ u8 _vex_uc = (u8)(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs("); ((_vex_uc >= (u8)'0' && _vex_uc <= (u8)'9') || (_vex_uc >= (u8)'a' && _vex_uc <= (u8)'f') || (_vex_uc >= (u8)'A' && _vex_uc <= (u8)'F')); })", out);
                            return;
                        }
                        if (VexStr_equalsC(fnName, "isSpace")) {
                            fputs("({ u8 _vex_uc = (u8)(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs("); (_vex_uc == (u8)' ' || _vex_uc == (u8)'\\t' || _vex_uc == (u8)'\\n' || _vex_uc == (u8)'\\r'); })", out);
                            return;
                        }
                        if (VexStr_equalsC(fnName, "isIdentStart")) {
                            fputs("({ u8 _vex_uc = (u8)(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs("); ((_vex_uc >= (u8)'A' && _vex_uc <= (u8)'Z') || (_vex_uc >= (u8)'a' && _vex_uc <= (u8)'z') || _vex_uc == (u8)'_'); })", out);
                            return;
                        }
                        if (VexStr_equalsC(fnName, "isIdentPart")) {
                            fputs("({ u8 _vex_uc = (u8)(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs("); ((_vex_uc >= (u8)'A' && _vex_uc <= (u8)'Z') || (_vex_uc >= (u8)'a' && _vex_uc <= (u8)'z') || (_vex_uc >= (u8)'0' && _vex_uc <= (u8)'9') || _vex_uc == (u8)'_'); })", out);
                            return;
                        }
                    }
                }

                if (VexStr_equalsC(clsName, "String") && VexStr_equalsC(fnName, "parse") && (*e).as.call.argCount == 1u) {
                    fputs("vex_string_parse(vex_ctx_arena(), ", out);
                    VexEmit_expr(ctx, (*e).as.call.args[0]);
                    fputc(')', out);
                    return;
                }

                if (VexStr_equalsC(clsName, "Bool")) {
                    if (VexStr_equalsC(fnName, "or")) {
                        if ((*e).as.call.argCount == 0u) {
                            fputs("false", out);
                            return;
                        }
                        fputc('(', out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            if (i > 0u) {
                                fputs(" || ", out);
                            }
                            fputc('(', out);
                            VexEmit_condExpr(ctx, (*e).as.call.args[i]);
                            fputc(')', out);
                        }
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "and")) {
                        if ((*e).as.call.argCount == 0u) {
                            fputs("true", out);
                            return;
                        }
                        fputc('(', out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            if (i > 0u) {
                                fputs(" && ", out);
                            }
                            fputc('(', out);
                            VexEmit_condExpr(ctx, (*e).as.call.args[i]);
                            fputc(')', out);
                        }
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "none")) {
                        if ((*e).as.call.argCount == 0u) {
                            fputs("true", out);
                            return;
                        }
                        fputs("(!(", out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            if (i > 0u) {
                                fputs(" || ", out);
                            }
                            fputc('(', out);
                            VexEmit_condExpr(ctx, (*e).as.call.args[i]);
                            fputc(')', out);
                        }
                        fputs("))", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "xor") && (*e).as.call.argCount == 2u) {
                        fputs("(((bool)(", out);
                        VexEmit_condExpr(ctx, (*e).as.call.args[0]);
                        fputs(")) != ((bool)(", out);
                        VexEmit_condExpr(ctx, (*e).as.call.args[1]);
                        fputs(")))", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Number")) {
                    if (VexStr_equalsC(fnName, "are") || VexStr_equalsC(fnName, "none")) {
                        bool isNone = VexStr_equalsC(fnName, "none");
                        if ((*e).as.call.argCount <= 1u) {
                            fputs(isNone ? "true" : "false", out);
                            return;
                        }
                        fputs("({ typeof(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(") _vex_nv = (", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(isNone ? "); (!(" : "); (", out);
                        for (bytes i = 1u; i < (*e).as.call.argCount; i++) {
                            if (i > 1u) {
                                fputs(" || ", out);
                            }
                            fputs("(_vex_nv == (", out);
                            VexEmit_expr(ctx, (*e).as.call.args[i]);
                            fputs("))", out);
                        }
                        fputs(isNone ? ")); })" : "); })", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "between") && (*e).as.call.argCount == 3u) {
                        fputs("({ typeof(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(") _vex_nv = (", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs("); (_vex_nv >= (", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs(") && _vex_nv <= (", out);
                        VexEmit_expr(ctx, (*e).as.call.args[2]);
                        fputs(")); })", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "outside") && (*e).as.call.argCount == 3u) {
                        fputs("({ typeof(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(") _vex_nv = (", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs("); (_vex_nv < (", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs(") || _vex_nv > (", out);
                        VexEmit_expr(ctx, (*e).as.call.args[2]);
                        fputs(")); })", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "String")) {
                    if (VexStr_equalsC(fnName, "hasText") && (*e).as.call.argCount == 1u) {
                        fputs("({ str _vex_s = (", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs("); (_vex_s.ptr != nullptr && _vex_s.len > 0u); })", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "startsWithAny") || VexStr_equalsC(fnName, "endsWithAny")) {
                        bool isEnd = VexStr_equalsC(fnName, "endsWithAny");
                        if ((*e).as.call.argCount <= 1u) {
                            fputs("false", out);
                            return;
                        }
                        fputs("({ str _vex_s = (", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs("); (", out);
                        for (bytes i = 1u; i < (*e).as.call.argCount; i++) {
                            if (i > 1u) {
                                fputs(" || ", out);
                            }
                            fputs("({ str _vex_p = (", out);
                            VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[i]);
                            if (isEnd) {
                                fputs("); (_vex_s.ptr != nullptr && _vex_p.ptr != nullptr && _vex_p.len <= _vex_s.len && (_vex_p.len == 0u || memcmp(_vex_s.ptr + (_vex_s.len - _vex_p.len), _vex_p.ptr, _vex_p.len) == 0)); })", out);
                            } else {
                                fputs("); (_vex_s.ptr != nullptr && _vex_p.ptr != nullptr && _vex_p.len <= _vex_s.len && (_vex_p.len == 0u || memcmp(_vex_s.ptr, _vex_p.ptr, _vex_p.len) == 0)); })", out);
                            }
                        }
                        fputs("); })", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "containsAny")) {
                        if ((*e).as.call.argCount <= 1u) {
                            fputs("false", out);
                            return;
                        }
                        fputs("({ str _vex_s = (", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs("); (", out);
                        for (bytes i = 1u; i < (*e).as.call.argCount; i++) {
                            if (i > 1u) {
                                fputs(" || ", out);
                            }
                            fputs("vex_str_contains(_vex_s, ", out);
                            VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[i]);
                            fputc(')', out);
                        }
                        fputs("); })", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "equals") && (*e).as.call.argCount == 2u) {
                        fputs("vex_str_eq(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs(", ", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[1]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "equalsIgnoreCase") && (*e).as.call.argCount == 2u) {
                        fputs("({ str _vex_sa = (", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs("); str _vex_sb = (", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[1]);
                        fputs("); bool _vex_eq = (_vex_sa.len == _vex_sb.len && _vex_sa.ptr == _vex_sb.ptr); if (!_vex_eq && _vex_sa.len == _vex_sb.len && _vex_sa.ptr != nullptr && _vex_sb.ptr != nullptr) { _vex_eq = true; for (bytes _vex_i = 0u; _vex_i < _vex_sa.len; _vex_i++) { u8 _vex_ca = (u8) _vex_sa.ptr[_vex_i]; u8 _vex_cb = (u8) _vex_sb.ptr[_vex_i]; if (_vex_ca >= 'A' && _vex_ca <= 'Z') { _vex_ca = (u8)(_vex_ca + 32u); } if (_vex_cb >= 'A' && _vex_cb <= 'Z') { _vex_cb = (u8)(_vex_cb + 32u); } if (_vex_ca != _vex_cb) { _vex_eq = false; break; } } } _vex_eq; })", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "are") || VexStr_equalsC(fnName, "none") ||
                        VexStr_equalsC(fnName, "areIgnoreCase")) {
                        bool isNone = VexStr_equalsC(fnName, "none");
                        bool isIcase = VexStr_equalsC(fnName, "areIgnoreCase");
                        if ((*e).as.call.argCount <= 1u) {
                            fputs(isNone ? "true" : "false", out);
                            return;
                        }
                        fputs("({ str _vex_s = (", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[0]);
                        fputs(isNone ? "); (!(" : "); (", out);
                        for (bytes i = 1u; i < (*e).as.call.argCount; i++) {
                            if (i > 1u) {
                                fputs(" || ", out);
                            }
                            if (isIcase) {
                                fputs("({ str _vex_sb = (", out);
                                VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[i]);
                                fputs("); bool _vex_eq = (_vex_s.len == _vex_sb.len && _vex_s.ptr == _vex_sb.ptr); if (!_vex_eq && _vex_s.len == _vex_sb.len && _vex_s.ptr != nullptr && _vex_sb.ptr != nullptr) { _vex_eq = true; for (bytes _vex_i = 0u; _vex_i < _vex_s.len; _vex_i++) { u8 _vex_ca = (u8) _vex_s.ptr[_vex_i]; u8 _vex_cb = (u8) _vex_sb.ptr[_vex_i]; if (_vex_ca >= 'A' && _vex_ca <= 'Z') { _vex_ca = (u8)(_vex_ca + 32u); } if (_vex_cb >= 'A' && _vex_cb <= 'Z') { _vex_cb = (u8)(_vex_cb + 32u); } if (_vex_ca != _vex_cb) { _vex_eq = false; break; } } } _vex_eq; })", out);
                            } else {
                                fputs("vex_str_eq(_vex_s, ", out);
                                VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[i]);
                                fputc(')', out);
                            }
                        }
                        fputs(isNone ? ")); })" : "); })", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Mail") && (*e).as.call.argCount == 1u) {
                    if (VexStr_equalsC(fnName, "hasUpdate")) {
                        fputs("vex_mail_has_update((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").box)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "version")) {
                        fputs("vex_mail_version((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").box)", out);
                        return;
                    }
                }
                if (VexStr_equalsC(clsName, "Secure")) {
                    if ((*e).as.call.argCount == 1u && VexStr_equalsC(fnName, "isIsolated")) {
                        fputs("vex_secure_is_isolated((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").box)", out);
                        return;
                    }
                    if ((*e).as.call.argCount == 1u && VexStr_equalsC(fnName, "wipe")) {
                        fputs("vex_secure_wipe((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").box)", out);
                        return;
                    }
                    if ((*e).as.call.argCount == 2u && VexStr_equalsC(fnName, "equals")) {
                        fputs("vex_secure_equals((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").box, (", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs(").box)", out);
                        return;
                    }
                }
                if (VexStr_equalsC(clsName, "Transient")) {
                    if ((*e).as.call.argCount == 1u && VexStr_equalsC(fnName, "isAlive")) {
                        fputs("vex_transient_is_alive((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").box)", out);
                        return;
                    }
                    if ((*e).as.call.argCount == 1u && VexStr_equalsC(fnName, "isLocked")) {
                        fputs("vex_transient_is_locked((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").box)", out);
                        return;
                    }
                    if ((*e).as.call.argCount == 1u && VexStr_equalsC(fnName, "burn")) {
                        fputs("vex_transient_burn((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").box)", out);
                        return;
                    }
                    if ((*e).as.call.argCount == 1u && VexStr_equalsC(fnName, "wipe")) {
                        fputs("vex_transient_wipe((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").box)", out);
                        return;
                    }
                    if ((*e).as.call.argCount == 2u && VexStr_equalsC(fnName, "equals")) {
                        fputs("vex_transient_equals((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").box, (", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs(").box)", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "F16") && (*e).as.call.argCount == 1u) {
                    if (VexStr_equalsC(fnName, "toBits")) {
                        fputs("vex_f16_to_bits(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "fromBits")) {
                        fputs("vex_f16_from_bits(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "F32") && (*e).as.call.argCount == 1u) {
                    if (VexStr_equalsC(fnName, "toBits")) {
                        fputs("vex_f32_to_bits(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "fromBits")) {
                        fputs("vex_f32_from_bits(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "F64") && (*e).as.call.argCount == 1u) {
                    if (VexStr_equalsC(fnName, "toBits")) {
                        fputs("vex_f64_to_bits(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "fromBits")) {
                        fputs("vex_f64_from_bits(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "ObjC")) {
                    string cFn = nullptr;
                    if (VexStr_equalsC(fnName, "getClass")) { cFn = "vex_objc_get_class"; }
                    else if (VexStr_equalsC(fnName, "sel")) { cFn = "vex_objc_sel"; }
                    else if (VexStr_equalsC(fnName, "nsString")) { cFn = "vex_objc_ns_string"; }
                    else if (VexStr_equalsC(fnName, "poolPush")) { cFn = "vex_objc_pool_push"; }
                    else if (VexStr_equalsC(fnName, "poolPop")) { cFn = "vex_objc_pool_pop"; }
                    else if (VexStr_equalsC(fnName, "retain")) { cFn = "vex_objc_retain"; }
                    else if (VexStr_equalsC(fnName, "release")) { cFn = "vex_objc_release"; }
                    else if (VexStr_equalsC(fnName, "defaultMetalDevice")) { cFn = "vex_objc_default_metal_device"; }
                    else if (VexStr_equalsC(fnName, "send0")) { cFn = "vex_objc_send0"; }
                    else if (VexStr_equalsC(fnName, "send1")) { cFn = "vex_objc_send1"; }
                    else if (VexStr_equalsC(fnName, "send2")) { cFn = "vex_objc_send2"; }
                    else if (VexStr_equalsC(fnName, "send3")) { cFn = "vex_objc_send3"; }
                    else if (VexStr_equalsC(fnName, "send4")) { cFn = "vex_objc_send4"; }
                    else if (VexStr_equalsC(fnName, "sendBool0")) { cFn = "vex_objc_send_bool0"; }
                    else if (VexStr_equalsC(fnName, "sendBool1")) { cFn = "vex_objc_send_bool1"; }
                    else if (VexStr_equalsC(fnName, "sendF64")) { cFn = "vex_objc_send_f64"; }
                    else if (VexStr_equalsC(fnName, "sendSetF64")) { cFn = "vex_objc_send_set_f64"; }
                    else if (VexStr_equalsC(fnName, "sendRect")) { cFn = "vex_objc_send_rect"; }
                    else if (VexStr_equalsC(fnName, "sendSetSize")) { cFn = "vex_objc_send_set_size"; }
                    else if (VexStr_equalsC(fnName, "sendInitRect")) { cFn = "vex_objc_send_init_rect"; }
                    else if (VexStr_equalsC(fnName, "sendClearColor")) { cFn = "vex_objc_send_clear_color"; }
                    if (cFn) {
                        fprintf(out, "%s(", cFn);
                        for (bytes a = 0u; a < (*e).as.call.argCount; a++) {
                            if (a > 0u) {
                                fputs(", ", out);
                            }
                            VexEmit_expr(ctx, (*e).as.call.args[a]);
                        }
                        fputc(')', out);
                        return;
                    }
                }

                for (bytes i = 0u; i < (*ctx).fileCount; i++) {
                    if (VexEmit_classHasEnum(&(*ctx).files[i], clsName) && VexStr_equalsC(fnName, "name")) {
                        fprintf(out, "%.*s_name(", (i32) clsName.len, clsName.data);
                        for (bytes a = 0u; a < (*e).as.call.argCount; a++) {
                            if (a > 0u) {
                                fputs(", ", out);
                            }
                            VexEmit_expr(ctx, (*e).as.call.args[a]);
                        }
                        fputc(')', out);
                        return;
                    }
                }

                if ((*ctx).overseer) {
                    readonly VexFile *pOwner = nullptr;
                    readonly VexParamDecl *pDecl = vex_overseer_find_param_decl((*ctx).overseer, (*ctx).cur, clsName, &pOwner);
                    bytes pIdx = 0u;
                    readonly VexParamVariant *pVar = pDecl ? vex_overseer_find_param_variant(pDecl, fnName, &pIdx) : nullptr;
                    if (pDecl && pOwner && pVar) {
                        fprintf(out, "((%.*s_%.*s){ .tag = %zuULL",
                                (i32) (*pOwner).className.len, (*pOwner).className.data,
                                (i32) (*pDecl).name.len, (*pDecl).name.data,
                                pIdx);
                        if ((*pVar).hasPayload && (*e).as.call.argCount >= 1u) {
                            fprintf(out, ", .payload.%.*s_%.*s = (",
                                    (i32) (*pVar).name.len, (*pVar).name.data,
                                    (i32) (*pVar).payloadField.len, (*pVar).payloadField.data);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputc(')', out);
                        }
                        fputs(" })", out);
                        return;
                    }
                }
                readonly VexFile *targetCls = VexEmit_findClass(ctx, clsName);
                if (targetCls) {
                    if (VexEmit_classHasExternFn(targetCls, fnName)) {
                        VexStr extHdr;
                        memset(&extHdr, 0, sizeof(VexStr));
                        readonly VexExternFn *ef = VexEmit_findExternFn(targetCls, fnName, &extHdr);
                        bool rawC = ef && VexEmit_externHeaderIsRawC(extHdr);
                        bool wrapRet = rawC && !(*ef).returnIsSlice &&
                                       (VexStr_equalsC((*ef).returnType, "string") ||
                                        VexStr_equalsC((*ef).returnType, "str"));
                        if (wrapRet) {
                            fputs("vex_str_from_cstr(", out);
                        }
                        fprintf(out, "%.*s(", (i32) fnName.len, fnName.data);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            if (i > 0u) {
                                fputs(", ", out);
                            }
                            readonly VexExpr *ca = (*e).as.call.args[i];
                            if (rawC && VexEmit_exprIsString(ctx, ca)) {
                                fputs("vex_str_cstr(vex_ctx_temp(), ", out);
                                VexEmit_emitExprUnwrapped(ctx, ca);
                                fputc(')', out);
                            } else {
                                VexEmit_emitExprUnwrapped(ctx, ca);
                            }
                        }
                        fputc(')', out);
                        if (wrapRet) {
                            fputc(')', out);
                        }
                        return;
                    }
                    readonly VexMethod *calledMeth = VexEmit_resolveMethodOverload(
                        ctx, targetCls, fnName, false,
                        (*e).as.call.args, (*e).as.call.argCount);
                    bool isImplWrapper = false;
                    if (!calledMeth) {
                        calledMeth = vex_overseer_find_impl_method((*ctx).overseer, targetCls, fnName, nullptr);
                        if (calledMeth) {
                            isImplWrapper = true;
                        }
                    }
                    VexStr dispatchCls = (*targetCls).isFromVexc && (*targetCls).vexcSymbolPrefix.len > 0u
                                             ? (*targetCls).vexcSymbolPrefix
                                             : (*targetCls).className;
                    if ((*targetCls).genericParamCount > 0u && (*e).as.call.argCount > 0u &&
                        calledMeth && (*calledMeth).hasSelf) {
                        if ((*(*e).as.call.args[0]).kind == VEX_EXPR_IDENT) {
                            VexStr mt = VexEmit_findLocalMangledType(ctx, (*(*e).as.call.args[0]).as.lit);
                            if (mt.len > 0u) {
                                dispatchCls = mt;
                            }
                        } else if ((*(*e).as.call.args[0]).kind == VEX_EXPR_MEMBER) {
                            VexStr mt;
                            if (VexEmit_resolveMemberField(ctx, (*e).as.call.args[0], &mt) && mt.len > 0u) {
                                dispatchCls = mt;
                            }
                        }
                    }
                    if (VexStr_equals(dispatchCls, clsName) && (*targetCls).genericParamCount > 0u &&
                        (*e).as.call.genericArgCount > 0u) {
                        VexStr subArgs[8];
                        bytes n = (*e).as.call.genericArgCount < 8u ? (*e).as.call.genericArgCount : 8u;
                        for (bytes g = 0u; g < n; g++) {
                            subArgs[g] = VexEmit_substType(ctx, (*e).as.call.genericArgs[g]);
                        }
                        dispatchCls = VexEmit_mangleGeneric((*ctx).arena, clsName, subArgs, n);
                    }
                    if (calledMeth && (*calledMeth).isIntrinsic &&
                        VexStr_equalsC((*targetCls).className, "Math") &&
                        VexEmit_tryEmitMathIntrinsic(ctx, calledMeth,
                                                     (*e).as.call.args, (*e).as.call.argCount)) {
                        return;
                    }
                    if (calledMeth && !isImplWrapper) {
                        VexEmit_emitMethodCName(ctx, out, dispatchCls, targetCls, calledMeth);
                    } else {
                        fprintf(out, "%.*s_%.*s",
                                (i32) dispatchCls.len, dispatchCls.data,
                                (i32) fnName.len, fnName.data);
                    }
                    fputc('(', out);
                    bool isPackVarTail = calledMeth && (*calledMeth).isVariadic && (*calledMeth).paramCount > 0u &&
                                         (*calledMeth).params[(*calledMeth).paramCount - 1u].isVariadic &&
                                         targetCls && (*targetCls).hasVariadicGeneric &&
                                         (*targetCls).genericParamCount > 0u &&
                                         VexStr_equals((*targetCls).genericParams[(*targetCls).genericParamCount - 1u],
                                                       (*calledMeth).params[(*calledMeth).paramCount - 1u].typeName);
                    bool hasVarTail = !isPackVarTail && calledMeth && (*calledMeth).isVariadic && (*calledMeth).paramCount > 0u &&
                                      (*calledMeth).params[(*calledMeth).paramCount - 1u].isVariadic;
                    bytes fixedCount = hasVarTail ? ((*calledMeth).paramCount - 1u) : (*e).as.call.argCount;
                    for (bytes i = 0u; i < fixedCount && i < (*e).as.call.argCount; i++) {
                        if (i > 0u) {
                            fputs(", ", out);
                        }
                        if (calledMeth && i < (*calledMeth).paramCount &&
                            (*calledMeth).params[i].isSlice &&
                            (*(*e).as.call.args[i]).kind == VEX_EXPR_VIEW_LIT) {
                            VexEmit_emitViewLit(ctx, (*e).as.call.args[i], (*calledMeth).params[i].typeName);
                        } else if (calledMeth && i < (*calledMeth).paramCount &&
                                   !(*calledMeth).params[i].isSlice &&
                                   VexStr_equalsC((*calledMeth).params[i].typeName, "range") &&
                                   (*(*e).as.call.args[i]).kind == VEX_EXPR_VIEW_LIT &&
                                   (*(*e).as.call.args[i]).as.viewLit.itemCount == 2u) {
                            fputs("vex_range_make((i64)(", out);
                            VexEmit_emitExprUnwrapped(ctx, (*(*e).as.call.args[i]).as.viewLit.items[0]);
                            fputs("), (i64)(", out);
                            VexEmit_emitExprUnwrapped(ctx, (*(*e).as.call.args[i]).as.viewLit.items[1]);
                            fputs("))", out);
                        } else if (calledMeth && i < (*calledMeth).paramCount &&
                                   ((*(*e).as.call.args[i]).kind == VEX_EXPR_NULL ||
                                    (*(*e).as.call.args[i]).kind == VEX_EXPR_EMPTY_BLOCK) &&
                                   VexEmit_isAggregateZeroType(ctx, (*calledMeth).params[i].typeName,
                                                               (*calledMeth).params[i].isSlice)) {
                            fputc('(', out);
                            VexEmit_typeSpec(ctx, out, (*calledMeth).params[i].typeName,
                                             (*calledMeth).params[i].isSlice);
                            fputs("){0}", out);
                        } else {
                            bool keepWrapper = false;
                            bool passPrimSelfPtr = false;
                            if (calledMeth && i < (*calledMeth).paramCount) {
                                if ((*calledMeth).params[i].isSelf) {
                                    keepWrapper = true;
                                    if (VexEmit_isValueClass(targetCls)) {
                                        passPrimSelfPtr = true;
                                    }
                                } else if (!(*calledMeth).params[i].isSlice) {
                                    readonly VexFile *pCls = VexEmit_findClass(ctx, (*calledMeth).params[i].typeName);
                                    if (pCls && (*pCls).isPrimitive && (*pCls).primitiveFieldCount > 0u) {
                                        keepWrapper = true;
                                    }
                                }
                            }
                            if (passPrimSelfPtr) {
                                if ((*(*e).as.call.args[i]).kind == VEX_EXPR_SELF &&
                                    !(*ctx).inConstruct && VexEmit_isValueClass((*ctx).cur)) {
                                    fputs("self", out);
                                } else {
                                    fputs("&(", out);
                                    VexEmit_expr(ctx, (*e).as.call.args[i]);
                                    fputc(')', out);
                                }
                            } else {
                                bool emittedArg = false;
                                if (calledMeth && i < (*calledMeth).paramCount && !(*calledMeth).params[i].isSelf && !(*calledMeth).params[i].isSlice) {
                                    VexStr pty = VexEmit_substType(ctx, (*calledMeth).params[i].typeName);
                                    bool argSlice = false;
                                    VexStr argTy = VexEmit_inferExprType(ctx, (*e).as.call.args[i], &argSlice);
                                    if (!argSlice && (vex_prim_is_bits(pty) || (vex_prim_is_bits(argTy) && !VexStr_equals(pty, argTy)))) {
                                        VexEmit_emitBitCastExpr(ctx, pty, (*e).as.call.args[i]);
                                        emittedArg = true;
                                    }
                                }
                                if (!emittedArg && calledMeth && i < (*calledMeth).paramCount &&
                                    VexEmit_emitSubclassUpcastIfNeeded(
                                        ctx, (*e).as.call.args[i],
                                        (*calledMeth).params[i].isSelf
                                            ? (*targetCls).className
                                            : VexEmit_substType(ctx, (*calledMeth).params[i].typeName),
                                        (*calledMeth).params[i].isSlice)) {
                                    emittedArg = true;
                                }
                                if (!emittedArg) {
                                    if (keepWrapper) {
                                        VexEmit_expr(ctx, (*e).as.call.args[i]);
                                    } else {
                                        VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[i]);
                                    }
                                }
                            }
                        }
                    }
                    if (hasVarTail) {
                        if (fixedCount > 0u) {
                            fputs(", ", out);
                        }
                        VexStr vty = (*calledMeth).params[fixedCount].typeName.len > 0u
                                     ? (*calledMeth).params[fixedCount].typeName
                                     : VexStr_fromC("string");
                        bytes vcount = (*e).as.call.argCount > fixedCount
                                       ? ((*e).as.call.argCount - fixedCount) : 0u;
                        VexStr dummyElem;
                        if (vcount == 1u && (*(*e).as.call.args[fixedCount]).kind == VEX_EXPR_VIEW_LIT) {
                            VexEmit_emitViewLit(ctx, (*e).as.call.args[fixedCount], vty);
                        } else if (vcount == 1u &&
                                   VexEmit_exprIsSlice(ctx, (*e).as.call.args[fixedCount], &dummyElem) &&
                                   VexStr_equals(dummyElem, vty)) {
                            VexEmit_expr(ctx, (*e).as.call.args[fixedCount]);
                        } else if (vcount == 0u) {
                            fputs("((", out);
                            VexEmit_typeSpec(ctx, out, vty, true);
                            fputs("){ nullptr, 0u })", out);
                        } else {
                            bool isAnyVar = VexStr_equalsC(vty, "any");
                            fputs("((", out);
                            VexEmit_typeSpec(ctx, out, vty, true);
                            fputs("){ (", out);
                            VexEmit_typeCtx(ctx, out, vty);
                            fputs("[]){ ", out);
                            for (bytes k = 0u; k < vcount; k++) {
                                if (k > 0u) {
                                    fputs(", ", out);
                                }
                                if (isAnyVar) {
                                    VexEmit_emitAsAny(ctx, (*e).as.call.args[fixedCount + k]);
                                } else {
                                    VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[fixedCount + k]);
                                }
                            }
                            fprintf(out, " }, %zuu })", vcount);
                        }
                    }
                    fputc(')', out);
                    return;
                }
            }

            if ((*callee).kind == VEX_EXPR_MEMBER && (*callee).as.member.object) {
                readonly VexExpr *mobj = (*callee).as.member.object;
                VexStr mfield = (*callee).as.member.field;
                bool recvSlice = false;
                VexStr recvTy = VexEmit_inferExprType(ctx, mobj, &recvSlice);
                if (!recvSlice && recvTy.len > 0u) {
                    readonly VexFile *recvCls = VexEmit_findClass(ctx, recvTy);
                    if (recvCls && !VexEmit_classHasOwnFnField(recvCls, mfield)) {
                        readonly VexFile *ownerCls = recvCls;
                        readonly VexMethod *im = nullptr;
                        for (u32 hop = 0u; ownerCls && hop < 16u; hop++) {
                            for (bytes mi = 0u; mi < (*ownerCls).methodCount; mi++) {
                                readonly VexMethod *cand = &(*ownerCls).methods[mi];
                                if ((*cand).hasSelf && VexStr_equals((*cand).name, mfield)) {
                                    if (!(*cand).isVariadic && (*cand).paramCount == (*e).as.call.argCount + 1u) {
                                        im = cand;
                                        break;
                                    }
                                    if ((*cand).isVariadic && (*cand).paramCount > 0u &&
                                        (*e).as.call.argCount + 2u >= (*cand).paramCount) {
                                        im = cand;
                                        break;
                                    }
                                }
                            }
                            if (im || (*ownerCls).parentName.len == 0u) {
                                break;
                            }
                            ownerCls = VexEmit_findClass(ctx, (*ownerCls).parentName);
                        }
                        if (im && ownerCls) {
                            VexStr dispatchCls = (*ownerCls).className;
                            if ((*ownerCls).genericParamCount > 0u) {
                                if ((*mobj).kind == VEX_EXPR_IDENT) {
                                    VexStr lm = VexEmit_findLocalMangledType(ctx, (*mobj).as.lit);
                                    if (lm.len > 0u) {
                                        dispatchCls = lm;
                                    }
                                } else if ((*mobj).kind == VEX_EXPR_MEMBER) {
                                    VexStr fm = VexStr_fromC("");
                                    if (VexEmit_resolveMemberField(ctx, mobj, &fm) != nullptr && fm.len > 0u) {
                                        dispatchCls = fm;
                                    }
                                } else {
                                    const VexStr *ga = nullptr;
                                    bytes gc = 0u;
                                    VexStr gm = VexStr_fromC("");
                                    if (VexEmit_resolveExprGenericArgs(ctx, mobj, &ga, &gc, &gm) && gm.len > 0u) {
                                        dispatchCls = gm;
                                    }
                                }
                            }
                            VexEmit_emitMethodCName(ctx, out, dispatchCls, ownerCls, im);
                            fputc('(', out);
                            if (VexEmit_isValueClass(ownerCls)) {
                                if ((*mobj).kind == VEX_EXPR_SELF &&
                                    !(*ctx).inConstruct && VexEmit_isValueClass((*ctx).cur)) {
                                    fputs("self", out);
                                } else if ((*mobj).kind == VEX_EXPR_IDENT ||
                                           (*mobj).kind == VEX_EXPR_MEMBER ||
                                           (*mobj).kind == VEX_EXPR_INDEX) {
                                    fputs("&(", out);
                                    VexEmit_expr(ctx, mobj);
                                    fputc(')', out);
                                } else {
                                    fprintf(out, "((%.*s[1]){ ", (i32) dispatchCls.len, dispatchCls.data);
                                    VexEmit_expr(ctx, mobj);
                                    fputs(" })", out);
                                }
                            } else {
                                VexEmit_expr(ctx, mobj);
                            }
                            for (bytes ai = 0u; ai < (*e).as.call.argCount; ai++) {
                                fputs(", ", out);
                                VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[ai]);
                            }
                            fputc(')', out);
                            return;
                        }
                    }
                }
            }

            if (callee && (*callee).kind == VEX_EXPR_IDENT && (*ctx).cur) {
                VexStr extHdr;
                memset(&extHdr, 0, sizeof(VexStr));
                readonly VexExternFn *ef = VexEmit_findExternFn((*ctx).cur, (*callee).as.lit, &extHdr);
                if (ef && VexEmit_externHeaderIsRawC(extHdr)) {
                    bool wrapRet = !(*ef).returnIsSlice &&
                                   (VexStr_equalsC((*ef).returnType, "string") ||
                                    VexStr_equalsC((*ef).returnType, "str"));
                    if (wrapRet) {
                        fputs("vex_str_from_cstr(", out);
                    }
                    if (VexEmit_isDynamicLibHeader(extHdr)) {
                        fputs("_vex_dyn_", out);
                    }
                    VexEmit_expr(ctx, callee);
                    fputc('(', out);
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        if (i > 0u) {
                            fputs(", ", out);
                        }
                        readonly VexExpr *ca = (*e).as.call.args[i];
                        if (VexEmit_exprIsString(ctx, ca)) {
                            fputs("vex_str_cstr(vex_ctx_temp(), ", out);
                            VexEmit_emitExprUnwrapped(ctx, ca);
                            fputc(')', out);
                        } else {
                            VexEmit_emitExprUnwrapped(ctx, ca);
                        }
                    }
                    fputc(')', out);
                    if (wrapRet) {
                        fputc(')', out);
                    }
                    break;
                }
            }
            VexEmit_expr(ctx, callee);
            fputc('(', out);
            bytes emittedFallbackArgs = 0u;
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                readonly VexExpr *ca = (*e).as.call.args[i];
                if (ca && (*ca).kind == VEX_EXPR_IDENT &&
                    (*ctx).activePackParamName.len > 0u &&
                    VexStr_equals((*ca).as.lit, (*ctx).activePackParamName)) {
                    for (bytes k = (*ctx).activePackStartIdx; k < (*ctx).substArgCount; k++) {
                        if (emittedFallbackArgs > 0u) {
                            fputs(", ", out);
                        }
                        fprintf(out, "_vex_pack_%zu", k - (*ctx).activePackStartIdx);
                        emittedFallbackArgs = emittedFallbackArgs + 1u;
                    }
                } else {
                    if (emittedFallbackArgs > 0u) {
                        fputs(", ", out);
                    }
                    VexEmit_emitExprUnwrapped(ctx, ca);
                    emittedFallbackArgs = emittedFallbackArgs + 1u;
                }
            }
            fputc(')', out);
            break;
        }

        case VEX_EXPR_UNARY:
            if ((*e).as.unary.op == VEX_TOK_BANG) {
                fputs("(!", out);
                VexEmit_condExpr(ctx, (*e).as.unary.operand);
                fputc(')', out);
            } else if ((*e).as.unary.op == VEX_TOK_PLUS_PLUS || (*e).as.unary.op == VEX_TOK_MINUS_MINUS) {
                readonly VexExpr *op = (*e).as.unary.operand;
                readonly VexFile *pcls = VexEmit_getPrimWrapperClass(ctx, op);
                if (pcls) {
                    VexStr vn = (*op).as.lit;
                    bool isInc = (*e).as.unary.op == VEX_TOK_PLUS_PLUS;
                    if (VexStr_equalsC((*pcls).className, "Reactive")) {
                        fprintf(out,
                                "({ typeof_unqual(%.*s.value) _vex_old = %s(&%.*s.value, 1, memory_order_acq_rel); typeof_unqual(%.*s.value) _vex_new = (typeof_unqual(%.*s.value))(_vex_old %s 1); if (%.*s.onSet != nullptr) { %.*s.onSet(_vex_new); } if (%.*s.onChange != nullptr) { %.*s.onChange(_vex_new); } _vex_new; })",
                                (i32) vn.len, vn.data,
                                isInc ? "atomic_fetch_add_explicit" : "atomic_fetch_sub_explicit",
                                (i32) vn.len, vn.data,
                                (i32) vn.len, vn.data,
                                (i32) vn.len, vn.data,
                                isInc ? "+" : "-",
                                (i32) vn.len, vn.data,
                                (i32) vn.len, vn.data,
                                (i32) vn.len, vn.data,
                                (i32) vn.len, vn.data);
                    } else if (VexStr_equalsC((*pcls).className, "Atomic")) {
                        fprintf(out, "(%s(&%.*s.value, 1, memory_order_acq_rel) %s 1)",
                                isInc ? "atomic_fetch_add_explicit" : "atomic_fetch_sub_explicit",
                                (i32) vn.len, vn.data,
                                isInc ? "+" : "-");
                    } else if (VexStr_equalsC((*pcls).className, "Sync")) {
                        fprintf(out,
                                "({ vex_sync_lock(&%.*s.locked); typeof_unqual(%.*s.value) _vex_new = %s%.*s.value; vex_sync_unlock(&%.*s.locked); _vex_new; })",
                                (i32) vn.len, vn.data,
                                (i32) vn.len, vn.data,
                                isInc ? "++" : "--",
                                (i32) vn.len, vn.data,
                                (i32) vn.len, vn.data);
                    } else if (VexStr_equalsC((*pcls).className, "Maybe")) {
                        fprintf(out, "({ %.*s.present = true; %s%.*s.value; })",
                                (i32) vn.len, vn.data,
                                isInc ? "++" : "--",
                                (i32) vn.len, vn.data);
                    } else {
                        VexStr pf = (*pcls).fields[0].name;
                        fprintf(out, "(%s%.*s.%.*s)",
                                isInc ? "++" : "--",
                                (i32) vn.len, vn.data,
                                (i32) pf.len, pf.data);
                    }
                } else if (VexEmit_isTargetAtomic(ctx, op)) {
                    fputs((*e).as.unary.op == VEX_TOK_PLUS_PLUS
                              ? "(atomic_fetch_add_explicit(&("
                              : "(atomic_fetch_sub_explicit(&(", out);
                    VexEmit_emitAtomicLValue(ctx, op);
                    fputs((*e).as.unary.op == VEX_TOK_PLUS_PLUS
                              ? "), 1, memory_order_acq_rel) + 1)"
                              : "), 1, memory_order_acq_rel) - 1)", out);
                } else {
                    fputc('(', out);
                    fputs((*e).as.unary.op == VEX_TOK_PLUS_PLUS ? "++" : "--", out);
                    VexEmit_expr(ctx, op);
                    fputc(')', out);
                }
            } else {
                fputc('(', out);
                VexEmit_op(out, (*e).as.unary.op);
                VexEmit_emitExprUnwrapped(ctx, (*e).as.unary.operand);
                fputc(')', out);
            }
            break;

        case VEX_EXPR_BINARY: {
            {
                bool lSl = false;
                bool rSl = false;
                VexStr lTy = VexEmit_inferExprType(ctx, (*e).as.binary.left, &lSl);
                VexStr rTy = VexEmit_inferExprType(ctx, (*e).as.binary.right, &rSl);
                if (!lSl && !rSl && (vex_prim_is_fixed(lTy) || vex_prim_is_fixed(rTy))) {
                    bool is128 = VexStr_equalsC(lTy, "fix128") || VexStr_equalsC(rTy, "fix128");
                    VexStr fTy = VexStr_fromC(is128 ? "fix128" : "fix64");
                    if ((*e).as.binary.op == VEX_TOK_STAR) {
                        fputs(is128 ? "vex_fix128_mul(" : "vex_fix64_mul(", out);
                        VexEmit_emitFixedExpr(ctx, fTy, (*e).as.binary.left);
                        fputs(", ", out);
                        VexEmit_emitFixedExpr(ctx, fTy, (*e).as.binary.right);
                        fputc(')', out);
                        break;
                    }
                    if ((*e).as.binary.op == VEX_TOK_SLASH) {
                        fputs(is128 ? "vex_fix128_div(" : "vex_fix64_div(", out);
                        VexEmit_emitFixedExpr(ctx, fTy, (*e).as.binary.left);
                        fputs(", ", out);
                        VexEmit_emitFixedExpr(ctx, fTy, (*e).as.binary.right);
                        fputs(", __FILE__, __LINE__)", out);
                        break;
                    }
                    if ((*e).as.binary.op == VEX_TOK_PLUS || (*e).as.binary.op == VEX_TOK_MINUS ||
                        (*e).as.binary.op == VEX_TOK_LT || (*e).as.binary.op == VEX_TOK_LTE ||
                        (*e).as.binary.op == VEX_TOK_GT || (*e).as.binary.op == VEX_TOK_GTE ||
                        (*e).as.binary.op == VEX_TOK_EQ || (*e).as.binary.op == VEX_TOK_NEQ ||
                        (*e).as.binary.op == VEX_TOK_AMP || (*e).as.binary.op == VEX_TOK_PIPE ||
                        (*e).as.binary.op == VEX_TOK_CARET) {
                        fputc('(', out);
                        VexEmit_emitFixedExpr(ctx, fTy, (*e).as.binary.left);
                        fputc(' ', out);
                        VexEmit_op(out, (*e).as.binary.op);
                        fputc(' ', out);
                        VexEmit_emitFixedExpr(ctx, fTy, (*e).as.binary.right);
                        fputc(')', out);
                        break;
                    }
                }
                if (!lSl && !rSl && (*e).as.binary.op == VEX_TOK_STAR) {
                    VexStr lmTy = lTy;
                    VexStr rmTy = rTy;
                    if ((*(*e).as.binary.left).kind == VEX_EXPR_IDENT) {
                        VexStr lm = VexEmit_findLocalMangledType(ctx, (*(*e).as.binary.left).as.lit);
                        if (lm.len > 0u) {
                            lmTy = lm;
                        }
                    }
                    if ((*(*e).as.binary.right).kind == VEX_EXPR_IDENT) {
                        VexStr rm = VexEmit_findLocalMangledType(ctx, (*(*e).as.binary.right).as.lit);
                        if (rm.len > 0u) {
                            rmTy = rm;
                        }
                    }
                    bool lVecQ = VexStr_equalsC(lmTy, "Vec2_fix64") || VexStr_equalsC(lmTy, "Vec3_fix64") || VexStr_equalsC(lmTy, "Vec4_fix64");
                    bool rVecQ = VexStr_equalsC(rmTy, "Vec2_fix64") || VexStr_equalsC(rmTy, "Vec3_fix64") || VexStr_equalsC(rmTy, "Vec4_fix64");
                    string lqName = VexStr_equalsC(lmTy, "Vec2_fix64") ? "vec2q" :
                                    (VexStr_equalsC(lmTy, "Vec3_fix64") ? "vec3q" : "vec4q");
                    string rqName = VexStr_equalsC(rmTy, "Vec2_fix64") ? "vec2q" :
                                    (VexStr_equalsC(rmTy, "Vec3_fix64") ? "vec3q" : "vec4q");
                    if (lVecQ && rVecQ && strcmp(lqName, rqName) == 0) {
                        fprintf(out, "vex_%s_mul(", lqName);
                        VexEmit_expr(ctx, (*e).as.binary.left);
                        fputs(", ", out);
                        VexEmit_expr(ctx, (*e).as.binary.right);
                        fputc(')', out);
                        break;
                    }
                    if (lVecQ && !rVecQ) {
                        fprintf(out, "vex_%s_scale(", lqName);
                        VexEmit_expr(ctx, (*e).as.binary.left);
                        fputs(", ", out);
                        VexEmit_emitFixedExpr(ctx, VexStr_fromC("fix64"), (*e).as.binary.right);
                        fputc(')', out);
                        break;
                    }
                    if (!lVecQ && rVecQ) {
                        fprintf(out, "vex_%s_scale(", rqName);
                        VexEmit_expr(ctx, (*e).as.binary.right);
                        fputs(", ", out);
                        VexEmit_emitFixedExpr(ctx, VexStr_fromC("fix64"), (*e).as.binary.left);
                        fputc(')', out);
                        break;
                    }
                }
                if (!lSl && !rSl &&
                    ((*e).as.binary.op == VEX_TOK_PLUS || (*e).as.binary.op == VEX_TOK_MINUS ||
                     (*e).as.binary.op == VEX_TOK_STAR || (*e).as.binary.op == VEX_TOK_SLASH)) {
                    char lKind = 0;
                    char rKind = 0;
                    u32 lDim = 0u;
                    u32 rDim = 0u;
                    VexStr lElem;
                    VexStr rElem;
                    lElem.data = nullptr; lElem.len = 0u;
                    rElem.data = nullptr; rElem.len = 0u;
                    bool lMath = vex_prim_decode_math_type(lTy, VexStr_fromParts(nullptr, 0u), &lKind, &lDim, &lElem);
                    bool rMath = vex_prim_decode_math_type(rTy, VexStr_fromParts(nullptr, 0u), &rKind, &rDim, &rElem);
                    if (lMath && lKind == 'm') {
                        if (rMath && rKind == 'v' && (*e).as.binary.op == VEX_TOK_STAR && lDim == rDim) {
                            fputs("({ __auto_type _ma = (", out);
                            VexEmit_expr(ctx, (*e).as.binary.left);
                            fputs("); __auto_type _mv = (", out);
                            VexEmit_expr(ctx, (*e).as.binary.right);
                            if (lDim == 2u) {
                                fputs("); __auto_type _mr = _ma.c0 * _mv.x + _ma.c1 * _mv.y; _mr; })", out);
                            } else if (lDim == 3u) {
                                fputs("); __auto_type _mr = _ma.c0 * _mv.x + _ma.c1 * _mv.y + _ma.c2 * _mv.z; _mr; })", out);
                            } else {
                                fputs("); __auto_type _mr = _ma.c0 * _mv.x + _ma.c1 * _mv.y + _ma.c2 * _mv.z + _ma.c3 * _mv.w; _mr; })", out);
                            }
                            break;
                        }
                        if (rMath && rKind == 'm' && lDim == rDim && (*e).as.binary.op == VEX_TOK_STAR) {
                            fputs("({ __auto_type _ma = (", out);
                            VexEmit_expr(ctx, (*e).as.binary.left);
                            fputs("); __auto_type _mb = (", out);
                            VexEmit_expr(ctx, (*e).as.binary.right);
                            fputs("); __typeof__(_ma) _mr;", out);
                            if (lDim == 2u) {
                                fputs(" _mr.c0 = _ma.c0 * _mb.c0.x + _ma.c1 * _mb.c0.y; _mr.c1 = _ma.c0 * _mb.c1.x + _ma.c1 * _mb.c1.y; _mr; })", out);
                            } else if (lDim == 3u) {
                                fputs(" _mr.c0 = _ma.c0 * _mb.c0.x + _ma.c1 * _mb.c0.y + _ma.c2 * _mb.c0.z; _mr.c1 = _ma.c0 * _mb.c1.x + _ma.c1 * _mb.c1.y + _ma.c2 * _mb.c1.z; _mr.c2 = _ma.c0 * _mb.c2.x + _ma.c1 * _mb.c2.y + _ma.c2 * _mb.c2.z; _mr; })", out);
                            } else {
                                fputs(" _mr.c0 = _ma.c0 * _mb.c0.x + _ma.c1 * _mb.c0.y + _ma.c2 * _mb.c0.z + _ma.c3 * _mb.c0.w; _mr.c1 = _ma.c0 * _mb.c1.x + _ma.c1 * _mb.c1.y + _ma.c2 * _mb.c1.z + _ma.c3 * _mb.c1.w; _mr.c2 = _ma.c0 * _mb.c2.x + _ma.c1 * _mb.c2.y + _ma.c2 * _mb.c2.z + _ma.c3 * _mb.c2.w; _mr.c3 = _ma.c0 * _mb.c3.x + _ma.c1 * _mb.c3.y + _ma.c2 * _mb.c3.z + _ma.c3 * _mb.c3.w; _mr; })", out);
                            }
                            break;
                        }
                        if (rMath && rKind == 'm' && lDim == rDim &&
                            ((*e).as.binary.op == VEX_TOK_PLUS || (*e).as.binary.op == VEX_TOK_MINUS)) {
                            string opStr = (*e).as.binary.op == VEX_TOK_PLUS ? "+" : "-";
                            fputs("({ __auto_type _ma = (", out);
                            VexEmit_expr(ctx, (*e).as.binary.left);
                            fputs("); __auto_type _mb = (", out);
                            VexEmit_expr(ctx, (*e).as.binary.right);
                            fputs("); __typeof__(_ma) _mr;", out);
                            for (u32 ci = 0u; ci < lDim; ci++) {
                                fprintf(out, " _mr.c%u = _ma.c%u %s _mb.c%u;", ci, ci, opStr, ci);
                            }
                            fputs(" _mr; })", out);
                            break;
                        }
                        if (!rMath && ((*e).as.binary.op == VEX_TOK_STAR || (*e).as.binary.op == VEX_TOK_SLASH)) {
                            string opStr = (*e).as.binary.op == VEX_TOK_STAR ? "*" : "/";
                            fputs("({ __auto_type _ma = (", out);
                            VexEmit_expr(ctx, (*e).as.binary.left);
                            fputs("); __typeof__(_ma.c0.x) _ms = (__typeof__(_ma.c0.x))(", out);
                            VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.right);
                            fputs("); __typeof__(_ma) _mr;", out);
                            for (u32 ci = 0u; ci < lDim; ci++) {
                                fprintf(out, " _mr.c%u = _ma.c%u %s _ms;", ci, ci, opStr);
                            }
                            fputs(" _mr; })", out);
                            break;
                        }
                    } else if (!lMath && rMath && rKind == 'm' && (*e).as.binary.op == VEX_TOK_STAR) {
                        fputs("({ __auto_type _mb = (", out);
                        VexEmit_expr(ctx, (*e).as.binary.right);
                        fputs("); __typeof__(_mb.c0.x) _ms = (__typeof__(_mb.c0.x))(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.left);
                        fputs("); __typeof__(_mb) _mr;", out);
                        for (u32 ci = 0u; ci < rDim; ci++) {
                            fprintf(out, " _mr.c%u = _ms * _mb.c%u;", ci, ci);
                        }
                        fputs(" _mr; })", out);
                        break;
                    }
                }
            }
            if ((*e).as.binary.op == VEX_TOK_STAR_STAR) {
                fputs("vex_checked_pow_f64((f64)(", out);
                VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.left);
                fputs("), (f64)(", out);
                VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.right);
                fputs("), __FILE__, __LINE__)", out);
                break;
            }
            if ((*e).as.binary.op == VEX_TOK_SLASH || (*e).as.binary.op == VEX_TOK_PERCENT) {
                if (VexEmit_isProofSafe(ctx, e, VEX_CHECK_DIV)) {
                    fputs("((", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.left);
                    fputs((*e).as.binary.op == VEX_TOK_SLASH ? ") / (" : ") % (", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.right);
                    fputs("))", out);
                } else {
                    fputs((*e).as.binary.op == VEX_TOK_SLASH ? "VEX_DBG_DIV(" : "VEX_DBG_MOD(", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.left);
                    fputs(", ", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.right);
                    fputs(", __FILE__, __LINE__)", out);
                }
                break;
            }
            if (!(*ctx).inConstInit && ((*e).as.binary.op == VEX_TOK_SHL || (*e).as.binary.op == VEX_TOK_SHR)) {
                if (VexEmit_isProofSafe(ctx, e, VEX_CHECK_SHIFT)) {
                    fputs("((", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.left);
                    fputs((*e).as.binary.op == VEX_TOK_SHL ? ") << (" : ") >> (", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.right);
                    fputs("))", out);
                } else {
                    fputs((*e).as.binary.op == VEX_TOK_SHL ? "VEX_DBG_SHL(" : "VEX_DBG_SHR(", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.left);
                    fputs(", ", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.right);
                    fputs(", __FILE__, __LINE__)", out);
                }
                break;
            }
            if ((*e).as.binary.op == VEX_TOK_AND || (*e).as.binary.op == VEX_TOK_OR) {
                fputc('(', out);
                VexEmit_condExpr(ctx, (*e).as.binary.left);
                fputs((*e).as.binary.op == VEX_TOK_AND ? " && " : " || ", out);
                VexEmit_condExpr(ctx, (*e).as.binary.right);
                fputc(')', out);
                break;
            }
            if ((*e).as.binary.op == VEX_TOK_EQ || (*e).as.binary.op == VEX_TOK_NEQ) {
                VexStr hType;
                bool lHandle = VexEmit_exprIsClassHandle(ctx, (*e).as.binary.left, &hType);
                bool rHandle = VexEmit_exprIsClassHandle(ctx, (*e).as.binary.right, &hType);
                if (lHandle && (*e).as.binary.right && (*(*e).as.binary.right).kind == VEX_EXPR_NULL) {
                    if ((*e).as.binary.op == VEX_TOK_EQ) {
                        fputc('(', out);
                        VexEmit_expr(ctx, (*e).as.binary.left);
                        fputs(".ptr == nullptr || ", out);
                        VexEmit_expr(ctx, (*e).as.binary.left);
                        fputs(".id == 0u)", out);
                    } else {
                        fputc('(', out);
                        VexEmit_expr(ctx, (*e).as.binary.left);
                        fputs(".ptr != nullptr && ", out);
                        VexEmit_expr(ctx, (*e).as.binary.left);
                        fputs(".id != 0u)", out);
                    }
                    break;
                }
                if (rHandle && (*e).as.binary.left && (*(*e).as.binary.left).kind == VEX_EXPR_NULL) {
                    if ((*e).as.binary.op == VEX_TOK_EQ) {
                        fputc('(', out);
                        VexEmit_expr(ctx, (*e).as.binary.right);
                        fputs(".ptr == nullptr || ", out);
                        VexEmit_expr(ctx, (*e).as.binary.right);
                        fputs(".id == 0u)", out);
                    } else {
                        fputc('(', out);
                        VexEmit_expr(ctx, (*e).as.binary.right);
                        fputs(".ptr != nullptr && ", out);
                        VexEmit_expr(ctx, (*e).as.binary.right);
                        fputs(".id != 0u)", out);
                    }
                    break;
                }
                if (VexEmit_exprIsString(ctx, (*e).as.binary.left) &&
                    (*e).as.binary.right && (*(*e).as.binary.right).kind == VEX_EXPR_NULL) {
                    fputs("((", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.left);
                    fputs((*e).as.binary.op == VEX_TOK_EQ ? ").ptr == nullptr)" : ").ptr != nullptr)", out);
                    break;
                }
                if (VexEmit_exprIsString(ctx, (*e).as.binary.right) &&
                    (*e).as.binary.left && (*(*e).as.binary.left).kind == VEX_EXPR_NULL) {
                    fputs("((", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.right);
                    fputs((*e).as.binary.op == VEX_TOK_EQ ? ").ptr == nullptr)" : ").ptr != nullptr)", out);
                    break;
                }
                if ((VexEmit_exprIsString(ctx, (*e).as.binary.left) ||
                     VexEmit_exprIsString(ctx, (*e).as.binary.right)) &&
                    (!(*e).as.binary.left || (*(*e).as.binary.left).kind != VEX_EXPR_NULL) &&
                    (!(*e).as.binary.right || (*(*e).as.binary.right).kind != VEX_EXPR_NULL)) {
                    if ((*e).as.binary.op == VEX_TOK_NEQ) {
                        fputc('!', out);
                    }
                    fputs("vex_str_eq(", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.left);
                    fputs(", ", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.right);
                    fputc(')', out);
                    break;
                }
            }
            fputc('(', out);
            VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.left);
            fputc(' ', out);
            VexEmit_op(out, (*e).as.binary.op);
            fputc(' ', out);
            VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.right);
            fputc(')', out);
            break;
        }
    }
}

static fn VexEmit_indent(FILE *out, i32 depth)
{
    for (i32 i = 0; i < depth; i++) {
        fputs("    ", out);
    }
}

static fn VexEmit_popContextsDownTo(VexEmitCtx *ctx, u32 targetDepth, i32 indentDepth)
{
    for (u32 d = (*ctx).ctxDepth; d > targetDepth; d--) {
        VexEmit_indent((*ctx).out, indentDepth);
        fprintf((*ctx).out, "vex_ctx_pop(_vex_ctx_%u);\n", (*ctx).ctxIds[d - 1u]);
    }
}

static bool VexEmit_hasAutoDropDownTo(readonly VexEmitCtx *ctx, bytes targetDepth)
{
    for (bytes i = (*ctx).localCount; i > targetDepth; i--) {
        if ((*ctx).locals[i - 1u].autoDrop) {
            return true;
        }
    }
    return false;
}

static fn VexEmit_emitAutoDropsDownTo(VexEmitCtx *ctx, bytes targetDepth, i32 indentDepth)
{
    FILE *out = (*ctx).out;
    for (bytes i = (*ctx).localCount; i > targetDepth; i--) {
        readonly VexEmitLocal *loc = &(*ctx).locals[i - 1u];
        if (!(*loc).autoDrop) {
            continue;
        }
        VexEmit_indent(out, indentDepth);
        if ((*loc).isSlice) {
            fprintf(out, "vex_arena_free_raw(nullptr, %.*s.ptr, __FILE__, __LINE__); %.*s.ptr = nullptr; %.*s.len = 0u;\n",
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data);
            continue;
        }
        readonly VexFile *targetCls = VexEmit_findClass(ctx, (*loc).typeName);
        if (targetCls && (*targetCls).isPrimitive && VexStr_equalsC((*targetCls).className, "Array")) {
            fprintf(out, "vex_arena_free_raw(nullptr, %.*s.data.ptr, __FILE__, __LINE__); %.*s.data.ptr = nullptr; %.*s.data.len = 0u;\n",
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data);
            continue;
        }
        if (targetCls && (*targetCls).isPrimitive && VexStr_equalsC((*targetCls).className, "Virtual")) {
            fprintf(out, "if (%.*s.gpuBuf != 0u) { vex_virtual_free(%.*s.device, %.*s.gpuBuf); %.*s.gpuBuf = 0u; %.*s.device = 0u; %.*s.byteOffset = 0u; %.*s.byteLen = 0u; %.*s.dirtyOnGpu = false; }\n",
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data);
            continue;
        }
        if (targetCls && (*targetCls).isPrimitive && VexStr_equalsC((*targetCls).className, "Mail")) {
            fprintf(out, "if (%.*s.box != 0u) { vex_mail_free(%.*s.box); %.*s.box = 0u; %.*s.elemSize = 0u; }\n",
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data);
            continue;
        }
        if (targetCls && (*targetCls).isPrimitive && VexStr_equalsC((*targetCls).className, "Secure")) {
            fprintf(out, "if (%.*s.box != 0u) { vex_secure_free(%.*s.box); %.*s.box = 0u; %.*s.elemSize = 0u; }\n",
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data);
            continue;
        }
        if (targetCls && (*targetCls).isPrimitive && VexStr_equalsC((*targetCls).className, "Transient")) {
            fprintf(out, "if (%.*s.box != 0u) { vex_transient_free(%.*s.box); %.*s.box = 0u; %.*s.elemSize = 0u; }\n",
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data,
                    (i32) (*loc).name.len, (*loc).name.data);
            continue;
        }
        fprintf(out, "if (%.*s.ptr != nullptr && %.*s.id != 0u) { vex_arena_free_handle(&%.*s.id, (void**) &%.*s.ptr, __FILE__, __LINE__); }\n",
                (i32) (*loc).name.len, (*loc).name.data,
                (i32) (*loc).name.len, (*loc).name.data,
                (i32) (*loc).name.len, (*loc).name.data,
                (i32) (*loc).name.len, (*loc).name.data);
    }
}

static bool VexEmit_fnv1aStringLit(VexStr lit, u32 *outHash)
{
    if (lit.len < 2u || lit.data[0] != '"' || lit.data[lit.len - 1u] != '"') {
        return false;
    }
    u32 h = 2166136261u;
    for (bytes i = 1u; i + 1u < lit.len; i++) {
        u8 b = (u8) lit.data[i];
        if (b == '\\' && i + 2u < lit.len) {
            i = i + 1u;
            u8 esc = (u8) lit.data[i];
            switch (esc) {
                case 'n': b = '\n'; break;
                case 'r': b = '\r'; break;
                case 't': b = '\t'; break;
                case '\\': b = '\\'; break;
                case '"': b = '"'; break;
                case '\'': b = '\''; break;
                case '0': b = '\0'; break;
                case 'x':
                    if (i + 2u < lit.len - 1u) {
                        u8 d1 = (u8) lit.data[i + 1u];
                        u8 d2 = (u8) lit.data[i + 2u];
                        u32 v1 = (d1 >= '0' && d1 <= '9') ? (u32) (d1 - '0') :
                                 (d1 >= 'a' && d1 <= 'f') ? (u32) (d1 - 'a' + 10) :
                                 (d1 >= 'A' && d1 <= 'F') ? (u32) (d1 - 'A' + 10) : 0u;
                        u32 v2 = (d2 >= '0' && d2 <= '9') ? (u32) (d2 - '0') :
                                 (d2 >= 'a' && d2 <= 'f') ? (u32) (d2 - 'a' + 10) :
                                 (d2 >= 'A' && d2 <= 'F') ? (u32) (d2 - 'A' + 10) : 0u;
                        b = (u8) ((v1 << 4u) | v2);
                        i = i + 2u;
                    } else {
                        b = esc;
                    }
                    break;
                default: b = esc; break;
            }
        }
        if (b == 0u) {
            break;
        }
        h = (h ^ (u32) b) * 16777619u;
    }
    *outHash = h;
    return true;
}

static bool VexEmit_enumCaseHash(readonly VexEmitCtx *ctx, readonly VexExpr *val, u32 *outHash)
{
    if (!ctx || !(*ctx).overseer || !val || (*val).kind != VEX_EXPR_MEMBER || !(*val).as.member.object) {
        return false;
    }
    readonly VexExpr *obj = (*val).as.member.object;
    VexStr enumName;
    enumName.data = nullptr;
    enumName.len = 0u;
    if ((*obj).kind == VEX_EXPR_IDENT) {
        enumName = (*obj).as.lit;
    } else if ((*obj).kind == VEX_EXPR_MEMBER) {
        enumName = (*obj).as.member.field;
    } else {
        return false;
    }
    if (!vex_overseer_find_enum((*ctx).overseer, enumName)) {
        return false;
    }
    u32 eh = 2166136261u;
    for (bytes c = 0u; c < enumName.len; c++) {
        eh = (eh ^ (u32) (u8) enumName.data[c]) * 16777619u;
    }
    eh = (eh ^ (u32) '.') * 16777619u;
    for (bytes c = 0u; c < (*val).as.member.field.len; c++) {
        eh = (eh ^ (u32) (u8) (*val).as.member.field.data[c]) * 16777619u;
    }
    if (eh == 0u) {
        eh = 1u;
    }
    *outHash = eh;
    return true;
}

static bool VexEmit_findSwitchMph(readonly u32 *hashes, bytes count,
                                  u32 *outMagic, u32 *outShift, u32 *outSize)
{
    if (count < 6u || count > 2048u) {
        return false;
    }
    for (bytes i = 0u; i < count; i++) {
        for (bytes j = i + 1u; j < count; j++) {
            if (hashes[i] == hashes[j]) {
                return false;
            }
        }
    }
    u32 bMin = 3u;
    while ((1u << bMin) < (u32) count && bMin < 12u) {
        bMin = bMin + 1u;
    }
    u32 bMax = bMin + 2u;
    if (bMax > 12u) {
        bMax = 12u;
    }
    bool used[4096];
    u32 rng = 0x9E3779B9u;
    for (u32 b = bMin; b <= bMax; b++) {
        u32 m = 1u << b;
        u32 shift = 32u - b;
        for (u32 trial = 0u; trial < 16384u; trial++) {
            rng = rng ^ (rng << 13u);
            rng = rng ^ (rng >> 17u);
            rng = rng ^ (rng << 5u);
            u32 magic = rng | 1u;
            for (u32 s = 0u; s < m; s++) {
                used[s] = false;
            }
            bool ok = true;
            for (bytes i = 0u; i < count; i++) {
                u32 idx = (hashes[i] * magic) >> shift;
                if (used[idx]) {
                    ok = false;
                    break;
                }
                used[idx] = true;
            }
            if (ok) {
                *outMagic = magic;
                *outShift = shift;
                *outSize = m;
                return true;
            }
        }
    }
    return false;
}

static fn VexEmit_emitSwitchArms(VexEmitCtx *ctx, readonly VexStmt *s, i32 depth, bool isExhaustive)
{
    FILE *out = (*ctx).out;
    bool hasDefault = false;
    bool allArmsReturn = (*s).as.switchStmt.caseCount > 0u;
    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
        VexEmit_indent(out, depth + 2);
        if ((*s).as.switchStmt.cases[c].isDefault) {
            fputs("default: {\n", out);
            hasDefault = true;
        } else {
            fprintf(out, "case %zu: {\n", c);
        }
        bytes bc = (*s).as.switchStmt.cases[c].bodyCount;
        if (bc == 0u || (*(*s).as.switchStmt.cases[c].body[bc - 1u]).kind != VEX_STMT_RETURN) {
            allArmsReturn = false;
        }
        VexEmit_stmts(ctx, (*s).as.switchStmt.cases[c].body, bc, depth + 3);
        VexEmit_indent(out, depth + 3);
        fputs("break;\n", out);
        VexEmit_indent(out, depth + 2);
        fputs("}\n", out);
    }
    if (!hasDefault) {
        VexEmit_indent(out, depth + 2);
        fputs("default: {\n", out);
        VexEmit_indent(out, depth + 3);
        fputs((isExhaustive && allArmsReturn) ? "abort();\n" : "break;\n", out);
        VexEmit_indent(out, depth + 2);
        fputs("}\n", out);
    }
}

static fn VexEmit_switchStmt(VexEmitCtx *ctx, readonly VexStmt *s, i32 depth)
{
    FILE *out = (*ctx).out;
    bytes totalLabels = 0u;
    readonly VexExpr *firstVal = nullptr;
    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
        if ((*s).as.switchStmt.cases[c].isDefault) {
            continue;
        }
        totalLabels = totalLabels + (*s).as.switchStmt.cases[c].valueCount;
        if (!firstVal && (*s).as.switchStmt.cases[c].valueCount > 0u) {
            firstVal = (*s).as.switchStmt.cases[c].values[0];
        }
    }
    bool dummySlice = false;
    VexStr swTy = VexEmit_inferExprType(ctx, (*s).as.switchStmt.expr, &dummySlice);
    if (!dummySlice && (*ctx).overseer) {
        readonly VexParamDecl *swPd = vex_overseer_find_param_decl((*ctx).overseer, (*ctx).cur, swTy, nullptr);
        if (swPd) {
            fputs("switch ((", out);
            VexEmit_expr(ctx, (*s).as.switchStmt.expr);
            fputs(").tag) {\n", out);
            VexEmitLocal *swLoc = nullptr;
            if ((*s).as.switchStmt.expr && (*(*s).as.switchStmt.expr).kind == VEX_EXPR_IDENT) {
                for (bytes li = (*ctx).localCount; li > 0u; li--) {
                    if (VexStr_equals((*ctx).locals[li - 1u].name, (*(*s).as.switchStmt.expr).as.lit)) {
                        swLoc = &(*ctx).locals[li - 1u];
                        break;
                    }
                }
            }
            bool hasDefault = false;
            for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                readonly VexSwitchCase *cs = &(*s).as.switchStmt.cases[c];
                VexStr prevVar;
                memset(&prevVar, 0, sizeof(VexStr));
                bool narrowed = false;
                if ((*cs).isDefault) {
                    hasDefault = true;
                    VexEmit_indent(out, depth + 1);
                    fputs("default: {\n", out);
                } else {
                    for (bytes vi = 0u; vi < (*cs).valueCount; vi++) {
                        readonly VexExpr *ve = (*cs).values[vi];
                        bytes tagIdx = 0u;
                        if (ve && (*ve).kind == VEX_EXPR_MEMBER &&
                            vex_overseer_find_param_variant(swPd, (*ve).as.member.field, &tagIdx) != nullptr) {
                            VexEmit_indent(out, depth + 1);
                            fprintf(out, "case %zuULL:\n", tagIdx);
                            if (swLoc && (*cs).valueCount == 1u) {
                                prevVar = (*swLoc).paramVariant;
                                (*swLoc).paramVariant = (*ve).as.member.field;
                                narrowed = true;
                            }
                        }
                    }
                    VexEmit_indent(out, depth + 1);
                    fputs("{\n", out);
                }
                VexEmit_stmts(ctx, (*cs).body, (*cs).bodyCount, depth + 2);
                if (narrowed && swLoc) {
                    (*swLoc).paramVariant = prevVar;
                }
                VexEmit_indent(out, depth + 2);
                fputs("break;\n", out);
                VexEmit_indent(out, depth + 1);
                fputs("}\n", out);
            }
            if (!hasDefault) {
                VexEmit_indent(out, depth + 1);
                fputs("default: __builtin_unreachable();\n", out);
            }
            VexEmit_indent(out, depth);
            fputs("}\n", out);
            return;
        }
    }
    if (!dummySlice && VexEmit_isCoexistType(swTy)) {
        const VexStr *swArms = nullptr;
        bytes swArmCount = 0u;
        VexStr swMangled;
        swMangled.data = nullptr;
        swMangled.len = 0u;
        if (VexEmit_resolveExprGenericArgs(ctx, (*s).as.switchStmt.expr, &swArms, &swArmCount, &swMangled) &&
            swMangled.len > 0u) {
            fputs("{\n", out);
            VexEmit_indent(out, depth + 1);
            fprintf(out, "%.*s _vex_sw = (", (i32) swMangled.len, swMangled.data);
            VexEmit_expr(ctx, (*s).as.switchStmt.expr);
            fputs(");\n", out);
            VexEmit_indent(out, depth + 1);
            fputs("switch (_vex_sw.tag) {\n", out);
            bool hasDefault = false;
            for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                readonly VexSwitchCase *sc = &(*s).as.switchStmt.cases[c];
                if ((*sc).isDefault) {
                    hasDefault = true;
                    VexEmit_indent(out, depth + 2);
                    fputs("default: {\n", out);
                    VexEmit_stmts(ctx, (*sc).body, (*sc).bodyCount, depth + 3);
                    VexEmit_indent(out, depth + 3);
                    fputs("break;\n", out);
                    VexEmit_indent(out, depth + 2);
                    fputs("}\n", out);
                    continue;
                }
                if (!(*sc).isTypeCase) {
                    continue;
                }
                bytes armIdx = 0u;
                if (!VexEmit_resolveCoexistArmIndex(ctx, swArms, swArmCount,
                                                    (*sc).caseTypeName, (*sc).caseIsSlice, &armIdx)) {
                    continue;
                }
                VexEmit_indent(out, depth + 2);
                fprintf(out, "case %zuu: {\n", armIdx);
                bytes savedLoc = (*ctx).localCount;
                if ((*sc).caseVarName.len > 0u) {
                    VexStr armTy = VexEmit_substType(ctx, (*sc).caseTypeName);
                    VexStr armMang = armTy;
                    if ((*sc).caseGenericArgCount > 0u) {
                        VexStr aBase = armTy;
                        readonly VexFile *aCls = VexEmit_findClass(ctx, aBase);
                        if (aCls) {
                            aBase = (*aCls).className;
                        }
                        armMang = VexEmit_mangleGeneric((*ctx).arena, aBase,
                                                        (*sc).caseGenericArgs, (*sc).caseGenericArgCount);
                    }
                    VexEmit_indent(out, depth + 3);
                    fputs("[[maybe_unused]] ", out);
                    VexEmit_typeSpec(ctx, out, armMang, (*sc).caseIsSlice);
                    fprintf(out, " %.*s = _vex_sw.data.v%zu;\n",
                            (i32) (*sc).caseVarName.len, (*sc).caseVarName.data, armIdx);
                    VexStr emptyLen;
                    emptyLen.data = nullptr;
                    emptyLen.len = 0u;
                    VexEmit_pushLocal(ctx, (*sc).caseVarName, armTy, armMang, emptyLen, (*sc).caseIsSlice, false);
                    if ((*sc).caseGenericArgCount > 0u) {
                        VexEmit_setLastLocalGenericArgs(ctx, (*sc).caseGenericArgs, (*sc).caseGenericArgCount);
                    }
                }
                VexEmit_stmts(ctx, (*sc).body, (*sc).bodyCount, depth + 3);
                (*ctx).localCount = savedLoc;
                VexEmit_indent(out, depth + 3);
                fputs("break;\n", out);
                VexEmit_indent(out, depth + 2);
                fputs("}\n", out);
            }
            if (!hasDefault) {
                VexEmit_indent(out, depth + 2);
                fputs("default: { break; }\n", out);
            }
            VexEmit_indent(out, depth + 1);
            fputs("}\n", out);
            VexEmit_indent(out, depth);
            fputs("}\n", out);
            return;
        }
    }
    bool isStringSw = VexEmit_exprIsString(ctx, (*s).as.switchStmt.expr) ||
                      (!dummySlice && VexStr_equalsC(swTy, "string"));

    if (isStringSw) {
        if (totalLabels >= 6u) {
            u32 *hashes = (u32*) VexCompilerArena_alloc((*ctx).arena, totalLabels * sizeof(u32));
            bytes *armIdx = (bytes*) VexCompilerArena_alloc((*ctx).arena, totalLabels * sizeof(bytes));
            readonly VexExpr **exprs = (readonly VexExpr**) VexCompilerArena_alloc((*ctx).arena, totalLabels * sizeof(VexExpr*));
            bytes li = 0u;
            bool allStrLit = true;
            for (bytes c = 0u; c < (*s).as.switchStmt.caseCount && allStrLit; c++) {
                if ((*s).as.switchStmt.cases[c].isDefault) {
                    continue;
                }
                for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
                    readonly VexExpr *v = (*s).as.switchStmt.cases[c].values[vi];
                    if (!v || (*v).kind != VEX_EXPR_STRING || !VexEmit_fnv1aStringLit((*v).as.lit, &hashes[li])) {
                        allStrLit = false;
                        break;
                    }
                    armIdx[li] = c;
                    exprs[li] = v;
                    li = li + 1u;
                }
            }
            u32 magic = 0u;
            u32 shift = 0u;
            u32 m = 0u;
            if (allStrLit && VexEmit_findSwitchMph(hashes, totalLabels, &magic, &shift, &m)) {
                readonly VexExpr **slotExpr = (readonly VexExpr**) VexCompilerArena_alloc((*ctx).arena, m * sizeof(VexExpr*));
                i32 *slotArm = (i32*) VexCompilerArena_alloc((*ctx).arena, m * sizeof(i32));
                for (u32 si = 0u; si < m; si++) {
                    slotExpr[si] = nullptr;
                    slotArm[si] = -1;
                }
                for (bytes i = 0u; i < totalLabels; i++) {
                    u32 idx = (hashes[i] * magic) >> shift;
                    slotExpr[idx] = exprs[i];
                    slotArm[idx] = (i32) armIdx[i];
                }
                fputs("{\n", out);
                VexEmit_indent(out, depth + 1);
                fputs("str _sw_s = (", out);
                VexEmit_emitExprUnwrapped(ctx, (*s).as.switchStmt.expr);
                fputs(");\n", out);
                VexEmit_indent(out, depth + 1);
                fputs("i32 _sw_arm = -1;\n", out);
                VexEmit_indent(out, depth + 1);
                fputs("if (_sw_s.ptr) {\n", out);
                VexEmit_indent(out, depth + 2);
                fputs("u32 _sw_h = 2166136261u;\n", out);
                VexEmit_indent(out, depth + 2);
                fputs("for (bytes _sw_i = 0u; _sw_i < _sw_s.len; _sw_i++) {\n", out);
                VexEmit_indent(out, depth + 3);
                fputs("_sw_h = (_sw_h ^ (u32) (u8) _sw_s.ptr[_sw_i]) * 16777619u;\n", out);
                VexEmit_indent(out, depth + 2);
                fputs("}\n", out);
                VexEmit_indent(out, depth + 2);
                fprintf(out, "static const str _sw_keys[%u] = {", m);
                bool prevConst = (*ctx).inConstInit;
                (*ctx).inConstInit = true;
                for (u32 si = 0u; si < m; si++) {
                    if (si > 0u) {
                        fputs(", ", out);
                    }
                    if (slotExpr[si]) {
                        VexEmit_expr(ctx, slotExpr[si]);
                    } else {
                        fputs("VEX_STR_NULL", out);
                    }
                }
                (*ctx).inConstInit = prevConst;
                fputs("};\n", out);
                VexEmit_indent(out, depth + 2);
                fprintf(out, "static const i32 _sw_arms[%u] = {", m);
                for (u32 si = 0u; si < m; si++) {
                    if (si > 0u) {
                        fputs(", ", out);
                    }
                    fprintf(out, "%d", slotArm[si]);
                }
                fputs("};\n", out);
                VexEmit_indent(out, depth + 2);
                fprintf(out, "u32 _sw_idx = (_sw_h * 0x%08Xu) >> %uu;\n", magic, shift);
                VexEmit_indent(out, depth + 2);
                fputs("if (_sw_keys[_sw_idx].ptr && vex_str_eq(_sw_s, _sw_keys[_sw_idx])) {\n", out);
                VexEmit_indent(out, depth + 3);
                fputs("_sw_arm = _sw_arms[_sw_idx];\n", out);
                VexEmit_indent(out, depth + 2);
                fputs("}\n", out);
                VexEmit_indent(out, depth + 1);
                fputs("}\n", out);
                VexEmit_indent(out, depth + 1);
                fputs("switch (_sw_arm) {\n", out);
                VexEmit_emitSwitchArms(ctx, s, depth, false);
                VexEmit_indent(out, depth + 1);
                fputs("}\n", out);
                VexEmit_indent(out, depth);
                fputs("}\n", out);
                return;
            }
        }
        fputs("{\n", out);
        VexEmit_indent(out, depth + 1);
        fputs("str _sw_s = (", out);
        VexEmit_emitExprUnwrapped(ctx, (*s).as.switchStmt.expr);
        fputs(");\n", out);
        VexEmit_indent(out, depth + 1);
        fputs("i32 _sw_arm = -1;\n", out);
        if (totalLabels > 0u) {
            VexEmit_indent(out, depth + 1);
            fputs("if (_sw_s.ptr) {\n", out);
            bool firstIf = true;
            for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                if ((*s).as.switchStmt.cases[c].isDefault || (*s).as.switchStmt.cases[c].valueCount == 0u) {
                    continue;
                }
                VexEmit_indent(out, depth + 2);
                fputs(firstIf ? "if (" : "} else if (", out);
                firstIf = false;
                for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
                    if (vi > 0u) {
                        fputs(" || ", out);
                    }
                    fputs("vex_str_eq(_sw_s, ", out);
                    VexEmit_expr(ctx, (*s).as.switchStmt.cases[c].values[vi]);
                    fputc(')', out);
                }
                fputs(") {\n", out);
                VexEmit_indent(out, depth + 3);
                fprintf(out, "_sw_arm = %zu;\n", c);
            }
            if (!firstIf) {
                VexEmit_indent(out, depth + 2);
                fputs("}\n", out);
            }
            VexEmit_indent(out, depth + 1);
            fputs("}\n", out);
        }
        VexEmit_indent(out, depth + 1);
        fputs("switch (_sw_arm) {\n", out);
        VexEmit_emitSwitchArms(ctx, s, depth, false);
        VexEmit_indent(out, depth + 1);
        fputs("}\n", out);
        VexEmit_indent(out, depth);
        fputs("}\n", out);
        return;
    }

    u32 probeHash = 0u;
    if (totalLabels >= 6u && firstVal && VexEmit_enumCaseHash(ctx, firstVal, &probeHash)) {
        u32 *hashes = (u32*) VexCompilerArena_alloc((*ctx).arena, totalLabels * sizeof(u32));
        bytes *armIdx = (bytes*) VexCompilerArena_alloc((*ctx).arena, totalLabels * sizeof(bytes));
        bytes li = 0u;
        bool allEnum = true;
        for (bytes c = 0u; c < (*s).as.switchStmt.caseCount && allEnum; c++) {
            if ((*s).as.switchStmt.cases[c].isDefault) {
                continue;
            }
            for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
                if (!VexEmit_enumCaseHash(ctx, (*s).as.switchStmt.cases[c].values[vi], &hashes[li])) {
                    allEnum = false;
                    break;
                }
                armIdx[li] = c;
                li = li + 1u;
            }
        }
        u32 magic = 0u;
        u32 shift = 0u;
        u32 m = 0u;
        if (allEnum && VexEmit_findSwitchMph(hashes, totalLabels, &magic, &shift, &m)) {
            u32 *slotKey = (u32*) VexCompilerArena_alloc((*ctx).arena, m * sizeof(u32));
            i32 *slotArm = (i32*) VexCompilerArena_alloc((*ctx).arena, m * sizeof(i32));
            for (u32 si = 0u; si < m; si++) {
                slotKey[si] = 0u;
                slotArm[si] = -1;
            }
            for (bytes i = 0u; i < totalLabels; i++) {
                u32 idx = (hashes[i] * magic) >> shift;
                slotKey[idx] = hashes[i];
                slotArm[idx] = (i32) armIdx[i];
            }
            fputs("{\n", out);
            VexEmit_indent(out, depth + 1);
            fputs("u32 _sw_h = (u32) (", out);
            VexEmit_emitExprUnwrapped(ctx, (*s).as.switchStmt.expr);
            fputs(");\n", out);
            VexEmit_indent(out, depth + 1);
            fprintf(out, "static const u32 _sw_keys[%u] = {", m);
            for (u32 si = 0u; si < m; si++) {
                if (si > 0u) {
                    fputs(", ", out);
                }
                fprintf(out, "0x%08Xu", slotKey[si]);
            }
            fputs("};\n", out);
            VexEmit_indent(out, depth + 1);
            fprintf(out, "static const i32 _sw_arms[%u] = {", m);
            for (u32 si = 0u; si < m; si++) {
                if (si > 0u) {
                    fputs(", ", out);
                }
                fprintf(out, "%d", slotArm[si]);
            }
            fputs("};\n", out);
            VexEmit_indent(out, depth + 1);
            fprintf(out, "u32 _sw_idx = (_sw_h * 0x%08Xu) >> %uu;\n", magic, shift);
            VexEmit_indent(out, depth + 1);
            fputs("i32 _sw_arm = (_sw_keys[_sw_idx] == _sw_h) ? _sw_arms[_sw_idx] : -1;\n", out);
            VexEmit_indent(out, depth + 1);
            fputs("switch (_sw_arm) {\n", out);
            VexEmit_emitSwitchArms(ctx, s, depth, true);
            VexEmit_indent(out, depth + 1);
            fputs("}\n", out);
            VexEmit_indent(out, depth);
            fputs("}\n", out);
            return;
        }
    }

    fputs("switch (", out);
    VexEmit_emitExprUnwrapped(ctx, (*s).as.switchStmt.expr);
    fputs(") {\n", out);
    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
        if ((*s).as.switchStmt.cases[c].isDefault) {
            VexEmit_indent(out, depth + 1);
            fputs("default: {\n", out);
        } else {
            for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
                VexEmit_indent(out, depth + 1);
                fputs("case ", out);
                VexEmit_expr(ctx, (*s).as.switchStmt.cases[c].values[vi]);
                if (vi + 1u < (*s).as.switchStmt.cases[c].valueCount) {
                    fputs(":\n", out);
                } else {
                    fputs(": {\n", out);
                }
            }
        }
        VexEmit_stmts(ctx, (*s).as.switchStmt.cases[c].body,
                      (*s).as.switchStmt.cases[c].bodyCount, depth + 2);
        VexEmit_indent(out, depth + 2);
        fputs("break;\n", out);
        VexEmit_indent(out, depth + 1);
        fputs("}\n", out);
    }
    VexEmit_indent(out, depth);
    fputs("}\n", out);
}

fn VexEmit_stmts(VexEmitCtx *ctx, VexStmt *readonly *stmts, bytes count, i32 depth)
{
    FILE *out = (*ctx).out;
    bytes saved = (*ctx).localCount;

    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        VexEmit_indent(out, depth);
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL: {
                if ((*s).as.varDecl.isFnVar) {
                    if ((*s).as.varDecl.isFinal) {
                        fputs("const ", out);
                    }
                    VexEmit_typeCtx(ctx, out, (*s).as.varDecl.fnReturnType);
                    fprintf(out, " (*%.*s)(", (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data);
                    if ((*s).as.varDecl.fnParamCount == 0u) {
                        fputs("void", out);
                    } else {
                        for (bytes pi = 0u; pi < (*s).as.varDecl.fnParamCount; pi++) {
                            if (pi > 0u) {
                                fputs(", ", out);
                            }
                            VexEmit_typeSpec(ctx, out, (*s).as.varDecl.fnParamTypes[pi],
                                             (*s).as.varDecl.fnParamSlices[pi]);
                        }
                    }
                    fputc(')', out);
                    if ((*s).as.varDecl.init) {
                        fputs(" = ", out);
                        if ((*(*s).as.varDecl.init).kind == VEX_EXPR_EMPTY_BLOCK) {
                            fprintf(out, "&_vex_noop_%u_%u", (*s).line, (*s).col);
                        } else {
                            VexEmit_expr(ctx, (*s).as.varDecl.init);
                        }
                    } else {
                        fputs(" = nullptr", out);
                    }
                    fputs(";\n", out);
                    VexStr empty;
                    empty.data = nullptr;
                    empty.len = 0u;
                    VexEmit_pushLocal(ctx,
                                      (*s).as.varDecl.varName,
                                      VexStr_fromC("fn"),
                                      VexStr_fromC("fn"),
                                      empty, false, false);
                    VexEmitLocal *pushed = &(*ctx).locals[(*ctx).localCount - 1u];
                    (*pushed).isFnVar = true;
                    (*pushed).fnVariadic = (*s).as.varDecl.fnVariadic;
                    if ((*s).as.varDecl.fnParamCount > 0u) {
                        (*pushed).fnVarParam0 = (*s).as.varDecl.fnParamTypes[0];
                    }
                    break;
                }
                VexStr resolvedTy = VexEmit_substType(ctx, (*s).as.varDecl.typeName);
                readonly VexFile *rCls = VexEmit_findClass(ctx, resolvedTy);
                if (rCls) {
                    resolvedTy = (*rCls).className;
                }
                VexStr mangled = resolvedTy;
                if ((*s).as.varDecl.genericArgCount > 0u) {
                    VexStr subArgs[8];
                    bytes n = (*s).as.varDecl.genericArgCount < 8u ? (*s).as.varDecl.genericArgCount : 8u;
                    for (bytes g = 0u; g < n; g++) {
                        subArgs[g] = VexEmit_substType(ctx, (*s).as.varDecl.genericArgs[g]);
                    }
                    mangled = VexEmit_mangleGeneric((*ctx).arena, resolvedTy, subArgs, n);
                }
                if ((*s).as.varDecl.isFinal) {
                    fputs("const ", out);
                }
                if ((*s).as.varDecl.isAtomic) {
                    fputs("_Atomic ", out);
                }
                VexEmit_typeSpec(ctx, out, mangled, (*s).as.varDecl.isSlice);
                fprintf(out, " %.*s", (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data);
                if ((*s).as.varDecl.arrayLen.len > 0u) {
                    fprintf(out, "[%.*s]", (i32) (*s).as.varDecl.arrayLen.len, (*s).as.varDecl.arrayLen.data);
                }
                if ((*s).as.varDecl.init) {
                    fputs(" = ", out);
                    readonly VexExpr *initE = (*s).as.varDecl.init;
                    readonly VexFile *lhsCls = VexEmit_findClass(ctx, resolvedTy);
                    bool emittedPolyInit = false;
                    if (VexEmit_isStatelessAbstract(lhsCls) &&
                        (*initE).kind == VEX_EXPR_CALL &&
                        (*initE).as.call.callee &&
                        (*(*initE).as.call.callee).kind == VEX_EXPR_IDENT) {
                        VexStr subName = (*(*initE).as.call.callee).as.lit;
                        readonly VexFile *subCls = VexEmit_findClass(ctx, subName);
                        if (subCls && (*subCls).hasStruct && VexEmit_isSubclassOf(ctx, subName, resolvedTy)) {
                            VexStr subMangled = (*subCls).className;
                            if ((*initE).as.call.genericArgCount > 0u) {
                                VexStr subArgs[8];
                                bytes n = (*initE).as.call.genericArgCount < 8u ? (*initE).as.call.genericArgCount : 8u;
                                for (bytes g = 0u; g < n; g++) {
                                    subArgs[g] = VexEmit_substType(ctx, (*initE).as.call.genericArgs[g]);
                                }
                                subMangled = VexEmit_mangleGeneric((*ctx).arena, subName, subArgs, n);
                            } else if ((*subCls).genericParamCount > 0u && (*s).as.varDecl.genericArgCount > 0u) {
                                VexStr subArgs[8];
                                bytes n = (*s).as.varDecl.genericArgCount < 8u ? (*s).as.varDecl.genericArgCount : 8u;
                                for (bytes g = 0u; g < n; g++) {
                                    subArgs[g] = VexEmit_substType(ctx, (*s).as.varDecl.genericArgs[g]);
                                }
                                subMangled = VexEmit_mangleGeneric((*ctx).arena, subName, subArgs, n);
                            }
                            fprintf(out, "%.*s_to_%.*s(%.*s_%zu(vex_ctx_arena()",
                                    (i32) subMangled.len, subMangled.data,
                                    (i32) mangled.len, mangled.data,
                                    (i32) subMangled.len, subMangled.data,
                                    (*initE).as.call.argCount);
                            for (bytes a = 0u; a < (*initE).as.call.argCount; a++) {
                                fputs(", ", out);
                                VexEmit_expr(ctx, (*initE).as.call.args[a]);
                            }
                            fputs("))", out);
                            emittedPolyInit = true;
                        }
                    }
                    if (emittedPolyInit) {
                    } else if (!(*s).as.varDecl.isSlice && VexEmit_isCoexistType(resolvedTy) &&
                               (*s).as.varDecl.genericArgCount > 0u) {
                        bool initSlice = false;
                        VexStr initTy = VexEmit_inferExprType(ctx, initE, &initSlice);
                        if (VexEmit_isCoexistType(initTy) && !initSlice) {
                            VexEmit_expr(ctx, initE);
                        } else {
                            bytes armIdx = 0u;
                            if (VexEmit_resolveCoexistArmIndex(ctx, (*s).as.varDecl.genericArgs,
                                                               (*s).as.varDecl.genericArgCount,
                                                               initTy, initSlice, &armIdx)) {
                                fprintf(out, "((%.*s){ .tag = (u8) %zuu, .data = { .v%zu = ",
                                        (i32) mangled.len, mangled.data, armIdx, armIdx);
                                VexEmit_emitExprUnwrapped(ctx, initE);
                                fputs(" } })", out);
                            } else {
                                VexEmit_expr(ctx, initE);
                            }
                        }
                    } else if (!(*s).as.varDecl.isSlice && VexStr_equalsC((*s).as.varDecl.typeName, "range") &&
                               (*initE).kind == VEX_EXPR_VIEW_LIT && (*initE).as.viewLit.itemCount == 2u) {
                        fputs("vex_range_make((i64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*initE).as.viewLit.items[0]);
                        fputs("), (i64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*initE).as.viewLit.items[1]);
                        fputs("))", out);
                    } else if ((*s).as.varDecl.isSlice && (*initE).kind == VEX_EXPR_VIEW_LIT) {
                        VexEmit_emitViewLit(ctx, initE, mangled);
                    } else if ((*s).as.varDecl.isSlice && (*initE).kind == VEX_EXPR_CALL &&
                               (*initE).as.call.callee &&
                               (*(*initE).as.call.callee).kind == VEX_EXPR_IDENT &&
                               VexStr_equalsC((*(*initE).as.call.callee).as.lit, "Array") &&
                               (*initE).as.call.argCount == 1u) {
                        fputs("({ bytes _vex_n = vex_checked_alloc_len((i64)(", out);
                        VexEmit_expr(ctx, (*initE).as.call.args[0]);
                        fprintf(out, "), __FILE__, __LINE__); (VexSlice_%.*s){ (", (i32) mangled.len, mangled.data);
                        VexEmit_typeCtx(ctx, out, mangled);
                        fputs("*) vex_slice_alloc_raw(vex_ctx_arena(), sizeof(", out);
                        VexEmit_typeCtx(ctx, out, mangled);
                        fputs("), _vex_n), _vex_n }; })", out);
                    } else if (!(*s).as.varDecl.isSlice &&
                               (VexStr_equalsC((*s).as.varDecl.typeName, "array") ||
                                VexStr_equalsC((*s).as.varDecl.typeName, "Array")) &&
                               (*s).as.varDecl.genericArgCount >= 1u &&
                               (*initE).kind == VEX_EXPR_CALL &&
                               (*initE).as.call.callee &&
                               (*(*initE).as.call.callee).kind == VEX_EXPR_IDENT &&
                               VexStr_equalsC((*(*initE).as.call.callee).as.lit, "Array") &&
                               (*initE).as.call.argCount == 1u) {
                        VexStr arrElem = VexEmit_substType(ctx, (*s).as.varDecl.genericArgs[0]);
                        fputs("({ bytes _vex_n = vex_checked_alloc_len((i64)(", out);
                        VexEmit_expr(ctx, (*initE).as.call.args[0]);
                        fprintf(out, "), __FILE__, __LINE__); (%.*s){ .data = (VexSlice_%.*s){ (",
                                (i32) mangled.len, mangled.data, (i32) arrElem.len, arrElem.data);
                        VexEmit_typeCtx(ctx, out, arrElem);
                        fputs("*) vex_slice_alloc_raw(vex_ctx_arena(), sizeof(", out);
                        VexEmit_typeCtx(ctx, out, arrElem);
                        fputs("), _vex_n), _vex_n } }; })", out);
                    } else if (((*initE).kind == VEX_EXPR_NULL || (*initE).kind == VEX_EXPR_EMPTY_BLOCK) &&
                               VexEmit_isAggregateZeroType(ctx, mangled, (*s).as.varDecl.isSlice)) {
                        fputs("{0}", out);
                    } else if ((*initE).kind == VEX_EXPR_IDENT &&
                               VexEmit_findLocalMangledType(ctx, (*initE).as.lit).len > 8u &&
                               memcmp(VexEmit_findLocalMangledType(ctx, (*initE).as.lit).data, "Virtual_", 8u) == 0 &&
                               VexStr_equals(
                                   (VexStr){ VexEmit_findLocalMangledType(ctx, (*initE).as.lit).data + 8u,
                                             VexEmit_findLocalMangledType(ctx, (*initE).as.lit).len - 8u },
                                   mangled)) {
                        VexEmit_emitExprUnwrapped(ctx, initE);
                    } else if ((*initE).kind == VEX_EXPR_IDENT &&
                               VexEmit_findLocalMangledType(ctx, (*initE).as.lit).len > 5u &&
                               memcmp(VexEmit_findLocalMangledType(ctx, (*initE).as.lit).data, "Mail_", 5u) == 0 &&
                               VexStr_equals(
                                   (VexStr){ VexEmit_findLocalMangledType(ctx, (*initE).as.lit).data + 5u,
                                             VexEmit_findLocalMangledType(ctx, (*initE).as.lit).len - 5u },
                                   mangled)) {
                        VexEmit_emitExprUnwrapped(ctx, initE);
                    } else if ((*initE).kind == VEX_EXPR_IDENT &&
                               VexEmit_findLocalMangledType(ctx, (*initE).as.lit).len > 7u &&
                               memcmp(VexEmit_findLocalMangledType(ctx, (*initE).as.lit).data, "Secure_", 7u) == 0 &&
                               VexStr_equals(
                                   (VexStr){ VexEmit_findLocalMangledType(ctx, (*initE).as.lit).data + 7u,
                                             VexEmit_findLocalMangledType(ctx, (*initE).as.lit).len - 7u },
                                   mangled)) {
                        VexEmit_emitExprUnwrapped(ctx, initE);
                    } else if ((*initE).kind == VEX_EXPR_IDENT &&
                               VexEmit_findLocalMangledType(ctx, (*initE).as.lit).len > 10u &&
                               memcmp(VexEmit_findLocalMangledType(ctx, (*initE).as.lit).data, "Transient_", 10u) == 0 &&
                               VexStr_equals(
                                   (VexStr){ VexEmit_findLocalMangledType(ctx, (*initE).as.lit).data + 10u,
                                             VexEmit_findLocalMangledType(ctx, (*initE).as.lit).len - 10u },
                                   mangled)) {
                        VexEmit_emitExprUnwrapped(ctx, initE);
                    } else if (lhsCls && (*lhsCls).isPrimitive && (*lhsCls).primitiveFieldCount == 1u &&
                               !(*s).as.varDecl.isSlice &&
                               !((*initE).kind == VEX_EXPR_IDENT &&
                                 VexEmit_findClass(ctx, VexEmit_findLocalType(ctx, (*initE).as.lit)) == lhsCls) &&
                               !((*initE).kind == VEX_EXPR_CALL && (*initE).as.call.callee &&
                                 (*(*initE).as.call.callee).kind == VEX_EXPR_IDENT &&
                                 VexEmit_findClass(ctx, (*(*initE).as.call.callee).as.lit) == lhsCls) &&
                               !(VexEmit_findClass(ctx, VexEmit_inferExprType(ctx, initE, nullptr)) == lhsCls)) {
                        VexStr primFld = (*lhsCls).fields[0].name;
                        if (VexStr_equalsC((*lhsCls).className, "Virtual")) {
                            bool isVArr = mangled.len >= 14u && memcmp(mangled.data, "Virtual_Array_", 14u) == 0;
                            bool isVStr = VexStr_equalsC(mangled, "Virtual_string");
                            fprintf(out, "({ %.*s _vv = { .value = ", (i32) mangled.len, mangled.data);
                            if (isVArr) {
                                VexEmit_expr(ctx, initE);
                            } else {
                                VexEmit_emitExprUnwrapped(ctx, initE);
                            }
                            if (isVArr) {
                                fputs(" }; bytes _vbl = _vv.value.data.len * sizeof(*_vv.value.data.ptr); _vv.gpuBuf = vex_virtual_alloc(&_vv.device, _vv.value.data.ptr, _vbl); _vv.byteLen = _vbl; _vv; })", out);
                            } else if (isVStr) {
                                fputs(" }; bytes _vbl = _vv.value.ptr ? (_vv.value.len + 1u) : 0u; _vv.gpuBuf = vex_virtual_alloc(&_vv.device, _vv.value.ptr, _vbl); _vv.byteLen = _vbl; _vv; })", out);
                            } else {
                                fputs(" }; _vv.gpuBuf = vex_virtual_alloc(&_vv.device, &_vv.value, sizeof(_vv.value)); _vv.byteLen = sizeof(_vv.value); _vv; })", out);
                            }
                        } else if (VexStr_equalsC((*lhsCls).className, "Mail")) {
                            bool isMArr = mangled.len >= 11u && memcmp(mangled.data, "Mail_Array_", 11u) == 0;
                            fprintf(out, "({ %.*s _mm = { .value = ", (i32) mangled.len, mangled.data);
                            if (isMArr) {
                                VexEmit_expr(ctx, initE);
                            } else {
                                VexEmit_emitExprUnwrapped(ctx, initE);
                            }
                            fputs(" }; _mm.elemSize = sizeof(_mm.value); _mm.box = vex_mail_alloc(_mm.elemSize, &_mm.value); _mm; })", out);
                        } else if (VexStr_equalsC((*lhsCls).className, "Secure")) {
                            bool isSArr = mangled.len >= 13u && memcmp(mangled.data, "Secure_Array_", 13u) == 0;
                            fprintf(out, "({ %.*s _ss = { .value = ", (i32) mangled.len, mangled.data);
                            if (isSArr) {
                                VexEmit_expr(ctx, initE);
                            } else {
                                VexEmit_emitExprUnwrapped(ctx, initE);
                            }
                            fputs(" }; _ss.elemSize = sizeof(_ss.value); _ss.box = vex_secure_alloc(_ss.elemSize, &_ss.value); _ss.value = (typeof(_ss.value)){0}; _ss; })", out);
                        } else if (VexStr_equalsC((*lhsCls).className, "Transient")) {
                            bool isTArr = mangled.len >= 16u && memcmp(mangled.data, "Transient_Array_", 16u) == 0;
                            fprintf(out, "({ %.*s _tt = { .value = ", (i32) mangled.len, mangled.data);
                            if (isTArr) {
                                VexEmit_expr(ctx, initE);
                            } else {
                                VexEmit_emitExprUnwrapped(ctx, initE);
                            }
                            fputs(" }; _tt.elemSize = sizeof(_tt.value); _tt.box = vex_transient_alloc(_tt.elemSize, &_tt.value); _tt.value = (typeof(_tt.value)){0}; _tt; })", out);
                        } else if (VexStr_equalsC((*lhsCls).className, "Maybe") && (*initE).kind == VEX_EXPR_NULL) {
                            fprintf(out, "((%.*s){0})", (i32) mangled.len, mangled.data);
                        } else {
                            fprintf(out, "((%.*s){ .%.*s = ",
                                    (i32) mangled.len, mangled.data,
                                    (i32) primFld.len, primFld.data);
                            VexEmit_emitExprUnwrapped(ctx, initE);
                            if (VexStr_equalsC((*lhsCls).className, "Maybe")) {
                                fputs(", .present = true", out);
                            } else if (VexStr_equalsC((*lhsCls).className, "Probable")) {
                                fputs(", .weight = 1u, .total = 2u", out);
                            }
                            fputs(" })", out);
                        }
                    } else if ((*s).as.varDecl.genericArgCount > 0u &&
                               (*initE).kind == VEX_EXPR_CALL &&
                               (*(*initE).as.call.callee).kind == VEX_EXPR_IDENT &&
                               (VexStr_equals((*(*initE).as.call.callee).as.lit, (*s).as.varDecl.typeName) ||
                                (lhsCls && VexEmit_findClass(ctx, (*(*initE).as.call.callee).as.lit) == lhsCls)) &&
                               (*initE).as.call.genericArgCount == 0u) {
                        readonly VexFile *vcls = VexEmit_findClass(ctx, (*s).as.varDecl.typeName);
                        if (VexEmit_isValueClass(vcls)) {
                            fprintf(out, "%.*s_%zu(",
                                    (i32) mangled.len, mangled.data, (*initE).as.call.argCount);
                            for (bytes a = 0u; a < (*initE).as.call.argCount; a++) {
                                if (a > 0u) {
                                    fputs(", ", out);
                                }
                                VexEmit_expr(ctx, (*initE).as.call.args[a]);
                            }
                        } else {
                            fprintf(out, "%.*s_%zu(vex_ctx_arena()",
                                    (i32) mangled.len, mangled.data, (*initE).as.call.argCount);
                            for (bytes a = 0u; a < (*initE).as.call.argCount; a++) {
                                fputs(", ", out);
                                VexEmit_expr(ctx, (*initE).as.call.args[a]);
                            }
                        }
                        fputc(')', out);
                    } else if ((*s).as.varDecl.isSlice && VexStr_equalsC(mangled, "utf8") &&
                               (*initE).kind == VEX_EXPR_SLICE &&
                               VexEmit_exprIsString(ctx, (*initE).as.slice.object)) {
                        fputs("vex_str_view_slice(", out);
                        VexEmit_expr(ctx, (*initE).as.slice.object);
                        fputs(", (i64)(", out);
                        if ((*initE).as.slice.start) {
                            VexEmit_expr(ctx, (*initE).as.slice.start);
                        } else {
                            fputc('0', out);
                        }
                        fputs("), (i64)(", out);
                        if ((*initE).as.slice.end) {
                            VexEmit_expr(ctx, (*initE).as.slice.end);
                        } else {
                            fputs("vex_str_len(", out);
                            VexEmit_expr(ctx, (*initE).as.slice.object);
                            fputc(')', out);
                        }
                        fputs("), __FILE__, __LINE__)", out);
                    } else if (!(*s).as.varDecl.isSlice && vex_prim_is_fixed(mangled)) {
                        VexEmit_emitFixedExpr(ctx, mangled, initE);
                    } else if (!(*s).as.varDecl.isSlice && vex_prim_is_varutf(mangled, nullptr, nullptr)) {
                        VexEmit_emitVarUtfFromExpr(ctx, mangled, initE);
                    } else if (!(*s).as.varDecl.isSlice && VexStr_equalsC(mangled, "color") &&
                               (*initE).kind == VEX_EXPR_INT) {
                        VexEmit_emitColorFromIntLit(out, initE);
                    } else {
                        bool emittedBits = false;
                        if (!(*s).as.varDecl.isSlice) {
                            bool initSlice = false;
                            VexStr initTy = VexEmit_inferExprType(ctx, initE, &initSlice);
                            if (!initSlice && VexStr_equalsC(mangled, "string") && vex_prim_is_varutf8(initTy, nullptr)) {
                                fputs("({ __auto_type _vex_vu8 = (", out);
                                VexEmit_emitExprUnwrapped(ctx, initE);
                                fputs("); vex_str_from_parts((const char*) _vex_vu8.data, (bytes) _vex_vu8.len); })", out);
                                emittedBits = true;
                            } else if (!initSlice && (vex_prim_is_bits(mangled) || (vex_prim_is_bits(initTy) && !VexStr_equals(mangled, initTy)))) {
                                VexEmit_emitBitCastExpr(ctx, mangled, initE);
                                emittedBits = true;
                            }
                        }
                        if (!emittedBits && !(*s).as.varDecl.isSlice &&
                            VexEmit_emitSubclassUpcastIfNeeded(ctx, initE, mangled, false)) {
                            emittedBits = true;
                        }
                        if (!emittedBits) {
                            if (!(*s).as.varDecl.isSlice &&
                                (!lhsCls || !VexEmit_isValueClass(lhsCls))) {
                                VexEmit_emitExprUnwrapped(ctx, initE);
                            } else {
                                VexEmit_expr(ctx, initE);
                            }
                        }
                    }
                } else {
                    fputs(" = {0}", out);
                }
                fputs(";\n", out);
                VexEmit_pushLocal(ctx,
                                  (*s).as.varDecl.varName,
                                  resolvedTy,
                                  mangled,
                                  (*s).as.varDecl.arrayLen,
                                  (*s).as.varDecl.isSlice,
                                  (*s).as.varDecl.isAtomic);
                if ((*ctx).localCount > 0u && VexEmit_isProofSafe(ctx, s, VEX_CHECK_AUTO_DROP)) {
                    (*ctx).locals[(*ctx).localCount - 1u].autoDrop = true;
                }
                if ((*s).as.varDecl.genericArgCount > 0u) {
                    VexStr *locArgs = (VexStr*) VexCompilerArena_alloc(
                        (*ctx).arena, (*s).as.varDecl.genericArgCount * sizeof(VexStr));
                    for (bytes g = 0u; g < (*s).as.varDecl.genericArgCount; g++) {
                        locArgs[g] = VexEmit_substType(ctx, (*s).as.varDecl.genericArgs[g]);
                    }
                    VexEmit_setLastLocalGenericArgs(ctx, locArgs, (*s).as.varDecl.genericArgCount);
                }
                break;
            }

            case VEX_STMT_ASSIGN: {
                readonly VexExpr *tgt = (*s).as.assign.target;
                if (tgt && (*tgt).kind == VEX_EXPR_CAST && !(*tgt).as.cast.isDiscard &&
                    !(*tgt).as.cast.isAtomicCast && !(*tgt).as.cast.isSlice &&
                    vex_prim_is_bits((*tgt).as.cast.typeName) &&
                    (*tgt).as.cast.operand && (*(*tgt).as.cast.operand).kind == VEX_EXPR_INDEX) {
                    VexEmit_emitScalarBitLaneWrite(ctx, (*tgt).as.cast.typeName,
                                                   (*tgt).as.cast.operand, (*s).as.assign.value);
                    break;
                }
                readonly VexFile *primTgtCls = VexEmit_getPrimWrapperClass(ctx, tgt);
                if (primTgtCls &&
                    !((*s).as.assign.op == VEX_TOK_ASSIGN &&
                      (VexStr_equalsC((*primTgtCls).className, "Array") ||
                       VexEmit_getPrimWrapperClass(ctx, (*s).as.assign.value) == primTgtCls))) {
                    VexEmit_emitPrimWrite(ctx, (*tgt).as.lit, primTgtCls,
                                          (*s).as.assign.op, (*s).as.assign.value);
                    break;
                }
                if (VexEmit_isTargetAtomic(ctx, tgt)) {
                    VexTokenKind aop = (*s).as.assign.op;
                    if (aop == VEX_TOK_ASSIGN) {
                        fputs("atomic_store_explicit(&(", out);
                        VexEmit_emitAtomicLValue(ctx, tgt);
                        fputs("), ", out);
                        VexEmit_expr(ctx, (*s).as.assign.value);
                        fputs(", memory_order_release);\n", out);
                        break;
                    }
                    if (aop == VEX_TOK_PLUS_ASSIGN || aop == VEX_TOK_MINUS_ASSIGN ||
                        aop == VEX_TOK_AMP_ASSIGN || aop == VEX_TOK_PIPE_ASSIGN ||
                        aop == VEX_TOK_CARET_ASSIGN) {
                        string fnName = "atomic_fetch_add_explicit";
                        if (aop == VEX_TOK_MINUS_ASSIGN) {
                            fnName = "atomic_fetch_sub_explicit";
                        } else if (aop == VEX_TOK_AMP_ASSIGN) {
                            fnName = "atomic_fetch_and_explicit";
                        } else if (aop == VEX_TOK_PIPE_ASSIGN) {
                            fnName = "atomic_fetch_or_explicit";
                        } else if (aop == VEX_TOK_CARET_ASSIGN) {
                            fnName = "atomic_fetch_xor_explicit";
                        }
                        fprintf(out, "%s(&(", fnName);
                        VexEmit_emitAtomicLValue(ctx, tgt);
                        fputs("), ", out);
                        VexEmit_expr(ctx, (*s).as.assign.value);
                        fputs(", memory_order_acq_rel);\n", out);
                        break;
                    }
                    if (aop == VEX_TOK_STAR_ASSIGN || aop == VEX_TOK_SLASH_ASSIGN ||
                        aop == VEX_TOK_PERCENT_ASSIGN || aop == VEX_TOK_SHL_ASSIGN ||
                        aop == VEX_TOK_SHR_ASSIGN) {
                        string binOp = "*";
                        if (aop == VEX_TOK_SLASH_ASSIGN) {
                            binOp = "/";
                        } else if (aop == VEX_TOK_PERCENT_ASSIGN) {
                            binOp = "%";
                        } else if (aop == VEX_TOK_SHL_ASSIGN) {
                            binOp = "<<";
                        } else if (aop == VEX_TOK_SHR_ASSIGN) {
                            binOp = ">>";
                        }
                        fputs("{ auto _vex_ap = &(", out);
                        VexEmit_emitAtomicLValue(ctx, tgt);
                        fputs("); auto _vex_old = atomic_load_explicit(_vex_ap, memory_order_relaxed); auto _vex_rhs = (", out);
                        VexEmit_expr(ctx, (*s).as.assign.value);
                        fprintf(out, "); auto _vex_new = _vex_old; do { _vex_new = (_vex_old %s _vex_rhs); } while (!atomic_compare_exchange_weak_explicit(_vex_ap, &_vex_old, _vex_new, memory_order_acq_rel, memory_order_relaxed)); }\n", binOp);
                        break;
                    }
                }
                if (tgt && (*s).as.assign.op == VEX_TOK_ASSIGN && (*s).as.assign.value &&
                    ((*(*s).as.assign.value).kind == VEX_EXPR_NULL ||
                     (*(*s).as.assign.value).kind == VEX_EXPR_EMPTY_BLOCK)) {
                    if ((*tgt).kind == VEX_EXPR_IDENT) {
                        readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*tgt).as.lit);
                        if (loc && VexEmit_isAggregateZeroType(ctx, (*loc).mangledType, (*loc).isSlice)) {
                            fprintf(out, "%.*s = (", (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                            VexEmit_typeSpec(ctx, out, (*loc).mangledType, (*loc).isSlice);
                            fputs("){0};\n", out);
                            break;
                        }
                    } else if ((*tgt).kind == VEX_EXPR_MEMBER) {
                        VexStr fty;
                        readonly VexField *fld = VexEmit_resolveMemberField(ctx, tgt, &fty);
                        if (fld && VexEmit_isAggregateZeroType(ctx, fty, (*fld).isSlice)) {
                            VexEmit_expr(ctx, tgt);
                            fputs(" = (", out);
                            VexEmit_typeSpec(ctx, out, fty, (*fld).isSlice);
                            fputs("){0};\n", out);
                            break;
                        }
                    } else if ((*tgt).kind == VEX_EXPR_INDEX) {
                        bool idxSlice = false;
                        VexStr ity = VexEmit_inferExprType(ctx, tgt, &idxSlice);
                        if (ity.len > 0u && VexEmit_isAggregateZeroType(ctx, ity, idxSlice)) {
                            VexEmit_expr(ctx, tgt);
                            fputs(" = (", out);
                            VexEmit_typeSpec(ctx, out, ity, idxSlice);
                            fputs("){0};\n", out);
                            break;
                        }
                    }
                }
                if (tgt && (*tgt).kind == VEX_EXPR_IDENT && VexEmit_isLocalAtomic(ctx, (*tgt).as.lit)) {
                    fprintf(out, "%.*s", (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                } else if (tgt && (*tgt).kind == VEX_EXPR_MEMBER && (*tgt).as.member.object &&
                           (*(*tgt).as.member.object).kind == VEX_EXPR_SELF) {
                    VexEmit_selfFieldAccess(ctx, (*tgt).as.member.field);
                } else {
                    VexEmit_expr(ctx, tgt);
                }
                fputc(' ', out);
                VexEmit_op(out, (*s).as.assign.op);
                fputc(' ', out);
                bool emittedAssignSpecial = false;
                bool keepPrimVal = (primTgtCls != nullptr);
                if ((*s).as.assign.op == VEX_TOK_ASSIGN && (*s).as.assign.value) {
                    bool tgtSlice = false;
                    bool valSlice = false;
                    VexStr tgtTy = VexEmit_inferExprType(ctx, tgt, &tgtSlice);
                    VexStr valTy = VexEmit_inferExprType(ctx, (*s).as.assign.value, &valSlice);
                    if (!keepPrimVal && !tgtSlice && tgtTy.len > 0u) {
                        readonly VexFile *tPrimCls = VexEmit_findClass(ctx, tgtTy);
                        if (tPrimCls && (*tPrimCls).isPrimitive && (*tPrimCls).primitiveFieldCount > 0u) {
                            keepPrimVal = true;
                        }
                    }
                    if (!tgtSlice && VexEmit_isCoexistType(tgtTy) && !VexEmit_isCoexistType(valTy)) {
                        const VexStr *tArgs = nullptr;
                        bytes tArgCount = 0u;
                        VexStr tMangled;
                        tMangled.data = nullptr;
                        tMangled.len = 0u;
                        bytes armIdx = 0u;
                        if (VexEmit_resolveExprGenericArgs(ctx, tgt, &tArgs, &tArgCount, &tMangled) &&
                            tMangled.len > 0u &&
                            VexEmit_resolveCoexistArmIndex(ctx, tArgs, tArgCount, valTy, valSlice, &armIdx)) {
                            fprintf(out, "((%.*s){ .tag = (u8) %zuu, .data = { .v%zu = ",
                                    (i32) tMangled.len, tMangled.data, armIdx, armIdx);
                            VexEmit_emitExprUnwrapped(ctx, (*s).as.assign.value);
                            fputs(" } })", out);
                            emittedAssignSpecial = true;
                        }
                    } else if (tgtSlice && VexStr_equalsC(tgtTy, "utf8") &&
                               (*(*s).as.assign.value).kind == VEX_EXPR_SLICE &&
                               VexEmit_exprIsString(ctx, (*(*s).as.assign.value).as.slice.object)) {
                        readonly VexExpr *slE = (*s).as.assign.value;
                        fputs("vex_str_view_slice(", out);
                        VexEmit_expr(ctx, (*slE).as.slice.object);
                        fputs(", (i64)(", out);
                        if ((*slE).as.slice.start) {
                            VexEmit_expr(ctx, (*slE).as.slice.start);
                        } else {
                            fputc('0', out);
                        }
                        fputs("), (i64)(", out);
                        if ((*slE).as.slice.end) {
                            VexEmit_expr(ctx, (*slE).as.slice.end);
                        } else {
                            fputs("vex_str_len(", out);
                            VexEmit_expr(ctx, (*slE).as.slice.object);
                            fputc(')', out);
                        }
                        fputs("), __FILE__, __LINE__)", out);
                        emittedAssignSpecial = true;
                    } else if (!tgtSlice && vex_prim_is_fixed(tgtTy)) {
                        VexEmit_emitFixedExpr(ctx, tgtTy, (*s).as.assign.value);
                        emittedAssignSpecial = true;
                    } else if (!tgtSlice && vex_prim_is_varutf(tgtTy, nullptr, nullptr)) {
                        VexEmit_emitVarUtfFromExpr(ctx, tgtTy, (*s).as.assign.value);
                        emittedAssignSpecial = true;
                    } else if (!tgtSlice && !valSlice && VexStr_equalsC(tgtTy, "string") && vex_prim_is_varutf8(valTy, nullptr)) {
                        fputs("({ __auto_type _vex_vu8 = (", out);
                        VexEmit_emitExprUnwrapped(ctx, (*s).as.assign.value);
                        fputs("); vex_str_from_parts((const char*) _vex_vu8.data, (bytes) _vex_vu8.len); })", out);
                        emittedAssignSpecial = true;
                    } else if (!tgtSlice && VexStr_equalsC(tgtTy, "range") &&
                               (*(*s).as.assign.value).kind == VEX_EXPR_VIEW_LIT &&
                               (*(*s).as.assign.value).as.viewLit.itemCount == 2u) {
                        fputs("vex_range_make((i64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*(*s).as.assign.value).as.viewLit.items[0]);
                        fputs("), (i64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*(*s).as.assign.value).as.viewLit.items[1]);
                        fputs("))", out);
                        emittedAssignSpecial = true;
                    } else if (!tgtSlice && VexStr_equalsC(tgtTy, "color") && (*(*s).as.assign.value).kind == VEX_EXPR_INT) {
                        VexEmit_emitColorFromIntLit(out, (*s).as.assign.value);
                        emittedAssignSpecial = true;
                    } else if (!tgtSlice && !valSlice && (vex_prim_is_bits(tgtTy) || (vex_prim_is_bits(valTy) && !VexStr_equals(tgtTy, valTy)))) {
                        VexEmit_emitBitCastExpr(ctx, tgtTy, (*s).as.assign.value);
                        emittedAssignSpecial = true;
                    } else if (tgtSlice && (*(*s).as.assign.value).kind == VEX_EXPR_CALL &&
                               (*(*s).as.assign.value).as.call.callee &&
                               (*(*(*s).as.assign.value).as.call.callee).kind == VEX_EXPR_IDENT &&
                               VexStr_equalsC((*(*(*s).as.assign.value).as.call.callee).as.lit, "Array") &&
                               (*(*s).as.assign.value).as.call.argCount == 1u) {
                        readonly VexExpr *arrCall = (*s).as.assign.value;
                        fputs("({ bytes _vex_n = vex_checked_alloc_len((i64)(", out);
                        VexEmit_expr(ctx, (*arrCall).as.call.args[0]);
                        fprintf(out, "), __FILE__, __LINE__); (VexSlice_%.*s){ (", (i32) tgtTy.len, tgtTy.data);
                        VexEmit_typeCtx(ctx, out, tgtTy);
                        fputs("*) vex_slice_alloc_raw(vex_ctx_arena(), sizeof(", out);
                        VexEmit_typeCtx(ctx, out, tgtTy);
                        fputs("), _vex_n), _vex_n }; })", out);
                        emittedAssignSpecial = true;
                    } else if (!tgtSlice && (*(*s).as.assign.value).kind == VEX_EXPR_CALL &&
                               (*(*s).as.assign.value).as.call.callee &&
                               (*(*(*s).as.assign.value).as.call.callee).kind == VEX_EXPR_IDENT &&
                               (*(*s).as.assign.value).as.call.genericArgCount == 0u) {
                        readonly VexExpr *valCall = (*s).as.assign.value;
                        VexStr calName = (*(*valCall).as.call.callee).as.lit;
                        readonly VexFile *calCls = VexEmit_findClass(ctx, calName);
                        readonly VexFile *tgtCls = VexEmit_findClass(ctx, tgtTy);
                        const VexStr *tArgs = nullptr;
                        bytes tArgCount = 0u;
                        VexStr tMangled;
                        tMangled.data = nullptr;
                        tMangled.len = 0u;
                        if (calCls && tgtCls && calCls == tgtCls &&
                            VexEmit_resolveExprGenericArgs(ctx, tgt, &tArgs, &tArgCount, &tMangled) &&
                            tArgCount > 0u && tMangled.len > 0u) {
                            if ((*calCls).isPrimitive && VexStr_equalsC((*calCls).className, "Array") &&
                                (*valCall).as.call.argCount == 1u) {
                                VexStr arrElem = VexEmit_substType(ctx, tArgs[0]);
                                fputs("({ bytes _vex_n = vex_checked_alloc_len((i64)(", out);
                                VexEmit_expr(ctx, (*valCall).as.call.args[0]);
                                fprintf(out, "), __FILE__, __LINE__); (%.*s){ .data = (VexSlice_%.*s){ (",
                                        (i32) tMangled.len, tMangled.data, (i32) arrElem.len, arrElem.data);
                                VexEmit_typeCtx(ctx, out, arrElem);
                                fputs("*) vex_slice_alloc_raw(vex_ctx_arena(), sizeof(", out);
                                VexEmit_typeCtx(ctx, out, arrElem);
                                fputs("), _vex_n), _vex_n } }; })", out);
                                emittedAssignSpecial = true;
                            } else if (VexEmit_isValueClass(calCls)) {
                                fprintf(out, "%.*s_%zu(",
                                        (i32) tMangled.len, tMangled.data, (*valCall).as.call.argCount);
                                for (bytes a = 0u; a < (*valCall).as.call.argCount; a++) {
                                    if (a > 0u) {
                                        fputs(", ", out);
                                    }
                                    VexEmit_expr(ctx, (*valCall).as.call.args[a]);
                                }
                                fputc(')', out);
                                emittedAssignSpecial = true;
                            } else {
                                fprintf(out, "%.*s_%zu(vex_ctx_arena()",
                                        (i32) tMangled.len, tMangled.data, (*valCall).as.call.argCount);
                                for (bytes a = 0u; a < (*valCall).as.call.argCount; a++) {
                                    fputs(", ", out);
                                    VexEmit_expr(ctx, (*valCall).as.call.args[a]);
                                }
                                fputc(')', out);
                                emittedAssignSpecial = true;
                            }
                        } else if (VexEmit_emitSubclassUpcastIfNeeded(ctx, (*s).as.assign.value, tgtTy, tgtSlice)) {
                            emittedAssignSpecial = true;
                        }
                    } else if (VexEmit_emitSubclassUpcastIfNeeded(ctx, (*s).as.assign.value, tgtTy, tgtSlice)) {
                        emittedAssignSpecial = true;
                    }
                }
                if (!emittedAssignSpecial) {
                    if (keepPrimVal) {
                        VexEmit_expr(ctx, (*s).as.assign.value);
                    } else {
                        VexEmit_emitExprUnwrapped(ctx, (*s).as.assign.value);
                    }
                }
                fputs(";\n", out);
                break;
            }

            case VEX_STMT_RETURN:
                if ((*ctx).ctxDepth > 0u || VexEmit_hasAutoDropDownTo(ctx, 0u)) {
                    if ((*s).as.ret.value) {
                        VexStr retEmitTy = (*ctx).activeReturnMangled.len > 0u ? (*ctx).activeReturnMangled : (*ctx).activeReturnType;
                        fputs("{\n", out);
                        VexEmit_indent(out, depth + 1);
                        VexEmit_typeSpec(ctx, out, retEmitTy, (*ctx).activeReturnIsSlice);
                        fputs(" _vex_ret = ", out);
                        bool emittedRetCoexist = false;
                        if (!(*ctx).activeReturnIsSlice && VexEmit_isCoexistType((*ctx).activeReturnType) &&
                            (*ctx).activeReturnGenericArgCount > 0u) {
                            bool valSlice = false;
                            VexStr valTy = VexEmit_inferExprType(ctx, (*s).as.ret.value, &valSlice);
                            bytes armIdx = 0u;
                            if (!VexEmit_isCoexistType(valTy) &&
                                VexEmit_resolveCoexistArmIndex(ctx, (*ctx).activeReturnGenericArgs,
                                                               (*ctx).activeReturnGenericArgCount,
                                                               valTy, valSlice, &armIdx)) {
                                fprintf(out, "((%.*s){ .tag = (u8) %zuu, .data = { .v%zu = ",
                                        (i32) retEmitTy.len, retEmitTy.data, armIdx, armIdx);
                                VexEmit_emitExprUnwrapped(ctx, (*s).as.ret.value);
                                fputs(" } })", out);
                                emittedRetCoexist = true;
                            }
                        }
                        if (emittedRetCoexist) {
                        } else if (((*(*s).as.ret.value).kind == VEX_EXPR_NULL ||
                             (*(*s).as.ret.value).kind == VEX_EXPR_EMPTY_BLOCK) &&
                            VexEmit_isAggregateZeroType(ctx, retEmitTy, (*ctx).activeReturnIsSlice)) {
                            fputs("{0}", out);
                        } else if (!(*ctx).activeReturnIsSlice &&
                                   VexStr_equalsC((*ctx).activeReturnType, "range") &&
                                   (*(*s).as.ret.value).kind == VEX_EXPR_VIEW_LIT &&
                                   (*(*s).as.ret.value).as.viewLit.itemCount == 2u) {
                            fputs("vex_range_make((i64)(", out);
                            VexEmit_emitExprUnwrapped(ctx, (*(*s).as.ret.value).as.viewLit.items[0]);
                            fputs("), (i64)(", out);
                            VexEmit_emitExprUnwrapped(ctx, (*(*s).as.ret.value).as.viewLit.items[1]);
                            fputs("))", out);
                        } else if (!(*ctx).activeReturnIsSlice &&
                                   VexStr_equalsC((*ctx).activeReturnType, "color") &&
                                   (*(*s).as.ret.value).kind == VEX_EXPR_INT) {
                            VexEmit_emitColorFromIntLit(out, (*s).as.ret.value);
                        } else {
                            bool emittedRetBits = false;
                            if (!(*ctx).activeReturnIsSlice) {
                                bool valSlice = false;
                                VexStr valTy = VexEmit_inferExprType(ctx, (*s).as.ret.value, &valSlice);
                                if (!valSlice && (vex_prim_is_bits((*ctx).activeReturnType) || (vex_prim_is_bits(valTy) && !VexStr_equals((*ctx).activeReturnType, valTy)))) {
                                    VexEmit_emitBitCastExpr(ctx, (*ctx).activeReturnType, (*s).as.ret.value);
                                    emittedRetBits = true;
                                }
                            }
                            if (!emittedRetBits &&
                                VexEmit_emitSubclassUpcastIfNeeded(ctx, (*s).as.ret.value, retEmitTy, (*ctx).activeReturnIsSlice)) {
                                emittedRetBits = true;
                            }
                            if (!emittedRetBits) {
                                readonly VexFile *retCls = VexEmit_findClass(ctx, (*ctx).activeReturnType);
                                readonly VexFile *valCls = VexEmit_getPrimWrapperClass(ctx, (*s).as.ret.value);
                                if ((*(*s).as.ret.value).kind == VEX_EXPR_SELF && VexEmit_isValueClass((*ctx).cur) && !(*ctx).inConstruct) {
                                    fputs("(*self)", out);
                                } else if (valCls && valCls != retCls) {
                                    VexEmit_emitExprUnwrapped(ctx, (*s).as.ret.value);
                                } else {
                                    VexEmit_expr(ctx, (*s).as.ret.value);
                                }
                            }
                        }
                        fputs(";\n", out);
                        VexEmit_emitAutoDropsDownTo(ctx, 0u, depth + 1);
                        VexEmit_popContextsDownTo(ctx, 0u, depth + 1);
                        VexEmit_indent(out, depth + 1);
                        fputs("return _vex_ret;\n", out);
                        VexEmit_indent(out, depth);
                        fputs("}\n", out);
                    } else {
                        fputs("{\n", out);
                        VexEmit_emitAutoDropsDownTo(ctx, 0u, depth + 1);
                        VexEmit_popContextsDownTo(ctx, 0u, depth + 1);
                        VexEmit_indent(out, depth + 1);
                        fputs((*ctx).inConstruct ? "return self;\n" : "return;\n", out);
                        VexEmit_indent(out, depth);
                        fputs("}\n", out);
                    }
                    break;
                }
                if ((*s).as.ret.value) {
                    VexStr retEmitTy = (*ctx).activeReturnMangled.len > 0u ? (*ctx).activeReturnMangled : (*ctx).activeReturnType;
                    fputs("return ", out);
                    bool emittedRetCoexist = false;
                    if (!(*ctx).activeReturnIsSlice && VexEmit_isCoexistType((*ctx).activeReturnType) &&
                        (*ctx).activeReturnGenericArgCount > 0u) {
                        bool valSlice = false;
                        VexStr valTy = VexEmit_inferExprType(ctx, (*s).as.ret.value, &valSlice);
                        bytes armIdx = 0u;
                        if (!VexEmit_isCoexistType(valTy) &&
                            VexEmit_resolveCoexistArmIndex(ctx, (*ctx).activeReturnGenericArgs,
                                                           (*ctx).activeReturnGenericArgCount,
                                                           valTy, valSlice, &armIdx)) {
                            fprintf(out, "((%.*s){ .tag = (u8) %zuu, .data = { .v%zu = ",
                                    (i32) retEmitTy.len, retEmitTy.data, armIdx, armIdx);
                            VexEmit_emitExprUnwrapped(ctx, (*s).as.ret.value);
                            fputs(" } })", out);
                            emittedRetCoexist = true;
                        }
                    }
                    if (emittedRetCoexist) {
                    } else if (((*(*s).as.ret.value).kind == VEX_EXPR_NULL ||
                         (*(*s).as.ret.value).kind == VEX_EXPR_EMPTY_BLOCK) &&
                        VexEmit_isAggregateZeroType(ctx, retEmitTy, (*ctx).activeReturnIsSlice)) {
                        fputc('(', out);
                        VexEmit_typeSpec(ctx, out, retEmitTy, (*ctx).activeReturnIsSlice);
                        fputs("){0}", out);
                    } else if (!(*ctx).activeReturnIsSlice &&
                               VexStr_equalsC((*ctx).activeReturnType, "range") &&
                               (*(*s).as.ret.value).kind == VEX_EXPR_VIEW_LIT &&
                               (*(*s).as.ret.value).as.viewLit.itemCount == 2u) {
                        fputs("vex_range_make((i64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*(*s).as.ret.value).as.viewLit.items[0]);
                        fputs("), (i64)(", out);
                        VexEmit_emitExprUnwrapped(ctx, (*(*s).as.ret.value).as.viewLit.items[1]);
                        fputs("))", out);
                    } else if (!(*ctx).activeReturnIsSlice &&
                               VexStr_equalsC((*ctx).activeReturnType, "color") &&
                               (*(*s).as.ret.value).kind == VEX_EXPR_INT) {
                        VexEmit_emitColorFromIntLit(out, (*s).as.ret.value);
                    } else {
                        bool emittedRetBits = false;
                        if (!(*ctx).activeReturnIsSlice) {
                            bool valSlice = false;
                            VexStr valTy = VexEmit_inferExprType(ctx, (*s).as.ret.value, &valSlice);
                            if (!valSlice && (vex_prim_is_bits((*ctx).activeReturnType) || (vex_prim_is_bits(valTy) && !VexStr_equals((*ctx).activeReturnType, valTy)))) {
                                VexEmit_emitBitCastExpr(ctx, (*ctx).activeReturnType, (*s).as.ret.value);
                                emittedRetBits = true;
                            }
                        }
                        if (!emittedRetBits &&
                            VexEmit_emitSubclassUpcastIfNeeded(ctx, (*s).as.ret.value, retEmitTy, (*ctx).activeReturnIsSlice)) {
                            emittedRetBits = true;
                        }
                        if (!emittedRetBits) {
                            readonly VexFile *retCls = VexEmit_findClass(ctx, (*ctx).activeReturnType);
                            readonly VexFile *valCls = VexEmit_getPrimWrapperClass(ctx, (*s).as.ret.value);
                            if ((*(*s).as.ret.value).kind == VEX_EXPR_SELF && VexEmit_isValueClass((*ctx).cur) && !(*ctx).inConstruct) {
                                fputs("(*self)", out);
                            } else if (valCls && valCls != retCls) {
                                VexEmit_emitExprUnwrapped(ctx, (*s).as.ret.value);
                            } else {
                                VexEmit_expr(ctx, (*s).as.ret.value);
                            }
                        }
                    }
                    fputs(";\n", out);
                } else {
                    fputs((*ctx).inConstruct ? "return self;\n" : "return;\n", out);
                }
                break;

            case VEX_STMT_IF:
                fputs("if (", out);
                VexEmit_condExpr(ctx, (*s).as.ifStmt.cond);
                fputs(") {\n", out);
                VexEmit_stmts(ctx, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, depth + 1);
                VexEmit_indent(out, depth);
                if ((*s).as.ifStmt.elseCount > 0u) {
                    fputs("} else {\n", out);
                    VexEmit_stmts(ctx, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, depth + 1);
                    VexEmit_indent(out, depth);
                }
                fputs("}\n", out);
                break;

            case VEX_STMT_WHILE:
                if ((*ctx).loopDepth >= 32u || (*ctx).breakDepth >= 32u) {
                    vex_err_emit_depth_loop_nesting_depth_exceeds_limit();
                    (*ctx).hadError = true;
                    break;
                }
                (*ctx).loopCtxDepths[(*ctx).loopDepth] = (*ctx).ctxDepth;
                (*ctx).loopLocalDepths[(*ctx).loopDepth] = (*ctx).localCount;
                (*ctx).loopDepth = (*ctx).loopDepth + 1u;
                (*ctx).breakLocalDepths[(*ctx).breakDepth] = (*ctx).localCount;
                (*ctx).breakDepth = (*ctx).breakDepth + 1u;
                fputs("while (", out);
                VexEmit_condExpr(ctx, (*s).as.whileStmt.cond);
                fputs(") {\n", out);
                VexEmit_stmts(ctx, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, depth + 1);
                VexEmit_indent(out, depth);
                fputs("}\n", out);
                (*ctx).loopDepth = (*ctx).loopDepth - 1u;
                (*ctx).breakDepth = (*ctx).breakDepth - 1u;
                break;

            case VEX_STMT_FOR_C: {
                readonly VexParLoopThunk *parThunk = nullptr;
                for (bytes pi = 0u; pi < (*ctx).parThunkCount; pi++) {
                    if ((*ctx).parThunks[pi].stmt == s) {
                        parThunk = &(*ctx).parThunks[pi];
                        break;
                    }
                }
                if (parThunk) {
                    fprintf(out, "{\n");
                    VexEmit_indent(out, depth + 1);
                    fprintf(out, "struct _vex_par_ctx_%u _vex_pc;\n", (*parThunk).thunkId);
                    readonly VexExpr *callE = (*parThunk).callExpr;
                    for (bytes ai = 0u; ai < (*callE).as.call.argCount; ai++) {
                        if (ai == (*parThunk).gidArgIdx) {
                            continue;
                        }
                        VexEmit_indent(out, depth + 1);
                        fprintf(out, "_vex_pc.a%zu = ", ai);
                        VexEmit_expr(ctx, (*callE).as.call.args[ai]);
                        fputs(";\n", out);
                    }
                    VexEmit_indent(out, depth + 1);
                    fputs("vex_parallel_dispatch((u32)(", out);
                    VexEmit_expr(ctx, (*parThunk).limitExpr);
                    fprintf(out, "), _vex_par_thunk_%u, &_vex_pc);\n", (*parThunk).thunkId);
                    VexEmit_indent(out, depth);
                    fputs("}\n", out);
                    break;
                }
                if ((*ctx).loopDepth >= 32u || (*ctx).breakDepth >= 32u) {
                    vex_err_emit_depth_loop_nesting_depth_exceeds_limit();
                    (*ctx).hadError = true;
                    break;
                }
                bytes loopSaved = (*ctx).localCount;
                (*ctx).loopCtxDepths[(*ctx).loopDepth] = (*ctx).ctxDepth;
                (*ctx).loopLocalDepths[(*ctx).loopDepth] = loopSaved;
                (*ctx).loopDepth = (*ctx).loopDepth + 1u;
                (*ctx).breakLocalDepths[(*ctx).breakDepth] = loopSaved;
                (*ctx).breakDepth = (*ctx).breakDepth + 1u;
                bool mixedTypes = false;
                for (bytes k = 1u; k < (*s).as.forC.initCount; k++) {
                    if (!VexStr_equals((*s).as.forC.inits[k].typeName, (*s).as.forC.inits[0].typeName) ||
                        (*s).as.forC.inits[k].isSlice != (*s).as.forC.inits[0].isSlice) {
                        mixedTypes = true;
                        break;
                    }
                }
                bool wrapBlock = mixedTypes;
                if (mixedTypes) {
                    fputs("{\n", out);
                    for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                        VexEmit_indent(out, depth + 1);
                        VexStr initCTy = (*s).as.forC.inits[k].typeName;
                        if ((*s).as.forC.inits[k].genericArgCount > 0u) {
                            VexStr subArgs[8];
                            bytes gn = (*s).as.forC.inits[k].genericArgCount < 8u ? (*s).as.forC.inits[k].genericArgCount : 8u;
                            for (bytes g = 0u; g < gn; g++) {
                                subArgs[g] = VexEmit_substType(ctx, (*s).as.forC.inits[k].genericArgs[g]);
                            }
                            initCTy = VexEmit_mangleGeneric((*ctx).arena, VexEmit_substType(ctx, initCTy), subArgs, gn);
                        }
                        if (initCTy.len > 0u) {
                            VexEmit_typeSpec(ctx, out, initCTy, (*s).as.forC.inits[k].isSlice);
                        } else {
                            fputs("i64", out);
                        }
                        fprintf(out, " %.*s",
                                (i32) (*s).as.forC.inits[k].varName.len,
                                (*s).as.forC.inits[k].varName.data);
                        if ((*s).as.forC.inits[k].init) {
                            fputs(" = ", out);
                            readonly VexFile *lCls = VexEmit_findClass(ctx, (*s).as.forC.inits[k].typeName);
                            readonly VexFile *rCls = VexEmit_getPrimWrapperClass(ctx, (*s).as.forC.inits[k].init);
                            if (rCls && rCls != lCls) {
                                VexEmit_emitExprUnwrapped(ctx, (*s).as.forC.inits[k].init);
                            } else {
                                VexEmit_expr(ctx, (*s).as.forC.inits[k].init);
                            }
                        }
                        fputs(";\n", out);
                        VexStr empty;
                        empty.data = nullptr;
                        empty.len = 0u;
                        VexEmit_pushLocal(ctx,
                                          (*s).as.forC.inits[k].varName,
                                          (*s).as.forC.inits[k].typeName,
                                          initCTy,
                                          empty, (*s).as.forC.inits[k].isSlice, false);
                    }
                    VexEmit_indent(out, depth + 1);
                    fputs("for (; ", out);
                } else {
                    fputs("for (", out);
                    if ((*s).as.forC.initCount > 0u) {
                        VexStr headCTy = (*s).as.forC.inits[0].typeName;
                        if ((*s).as.forC.inits[0].genericArgCount > 0u) {
                            VexStr subArgs[8];
                            bytes gn = (*s).as.forC.inits[0].genericArgCount < 8u ? (*s).as.forC.inits[0].genericArgCount : 8u;
                            for (bytes g = 0u; g < gn; g++) {
                                subArgs[g] = VexEmit_substType(ctx, (*s).as.forC.inits[0].genericArgs[g]);
                            }
                            headCTy = VexEmit_mangleGeneric((*ctx).arena, VexEmit_substType(ctx, headCTy), subArgs, gn);
                        }
                        if (headCTy.len > 0u) {
                            VexEmit_typeSpec(ctx, out, headCTy, (*s).as.forC.inits[0].isSlice);
                        } else {
                            fputs("i64", out);
                        }
                        fputc(' ', out);
                        for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                            if (k > 0u) {
                                fputs(", ", out);
                            }
                            fprintf(out, "%.*s",
                                    (i32) (*s).as.forC.inits[k].varName.len,
                                    (*s).as.forC.inits[k].varName.data);
                            if ((*s).as.forC.inits[k].init) {
                                fputs(" = ", out);
                                readonly VexExpr *fi = (*s).as.forC.inits[k].init;
                                readonly VexFile *lCls = VexEmit_findClass(ctx, (*s).as.forC.inits[k].typeName);
                                readonly VexFile *rCls = VexEmit_getPrimWrapperClass(ctx, fi);
                                if (!(*s).as.forC.inits[k].isSlice && rCls && rCls != lCls) {
                                    VexEmit_emitExprUnwrapped(ctx, fi);
                                } else {
                                    VexEmit_expr(ctx, fi);
                                }
                            }
                            VexStr empty;
                            empty.data = nullptr;
                            empty.len = 0u;
                            VexEmit_pushLocal(ctx,
                                              (*s).as.forC.inits[k].varName,
                                              (*s).as.forC.inits[k].typeName,
                                              headCTy,
                                              empty, (*s).as.forC.inits[k].isSlice, false);
                        }
                    }
                    fputs("; ", out);
                }
                if ((*s).as.forC.cond) {
                    VexEmit_condExpr(ctx, (*s).as.forC.cond);
                }
                fputs("; ", out);
                if ((*s).as.forC.stepStmt) {
                    readonly VexStmt *st = (*s).as.forC.stepStmt;
                    VexEmit_expr(ctx, (*st).as.assign.target);
                    fputc(' ', out);
                    VexEmit_op(out, (*st).as.assign.op);
                    fputc(' ', out);
                    VexEmit_expr(ctx, (*st).as.assign.value);
                } else if ((*s).as.forC.step) {
                    VexEmit_expr(ctx, (*s).as.forC.step);
                }
                fputs(") {\n", out);
                VexEmit_stmts(ctx, (*s).as.forC.body, (*s).as.forC.bodyCount, wrapBlock ? depth + 2 : depth + 1);
                VexEmit_indent(out, wrapBlock ? depth + 1 : depth);
                fputs("}\n", out);
                if (wrapBlock) {
                    VexEmit_indent(out, depth);
                    fputs("}\n", out);
                }
                (*ctx).loopDepth = (*ctx).loopDepth - 1u;
                (*ctx).breakDepth = (*ctx).breakDepth - 1u;
                (*ctx).localCount = loopSaved;
                break;
            }

            case VEX_STMT_FOR_IN: {
                if ((*ctx).loopDepth >= 32u || (*ctx).breakDepth >= 32u) {
                    vex_err_emit_depth_loop_nesting_depth_exceeds_limit();
                    (*ctx).hadError = true;
                    break;
                }
                bytes loopSaved = (*ctx).localCount;
                (*ctx).loopCtxDepths[(*ctx).loopDepth] = (*ctx).ctxDepth;
                (*ctx).loopLocalDepths[(*ctx).loopDepth] = loopSaved;
                (*ctx).loopDepth = (*ctx).loopDepth + 1u;
                (*ctx).breakLocalDepths[(*ctx).breakDepth] = loopSaved;
                (*ctx).breakDepth = (*ctx).breakDepth + 1u;
                readonly VexExpr *itExpr = (*s).as.forIn.iterable;
                bool isScalarRange = itExpr &&
                                     (*itExpr).kind == VEX_EXPR_SLICE &&
                                     (*itExpr).as.slice.object &&
                                     (*(*itExpr).as.slice.object).kind == VEX_EXPR_IDENT &&
                                     vex_prim_is_int((*(*itExpr).as.slice.object).as.lit) &&
                                     VexEmit_findLocalType(ctx, (*(*itExpr).as.slice.object).as.lit).len == 0u;
                bool isBareRange = !isScalarRange && itExpr &&
                                   (*itExpr).kind == VEX_EXPR_VIEW_LIT &&
                                   ((*itExpr).as.viewLit.itemCount == 2u || (*itExpr).as.viewLit.itemCount == 3u) &&
                                   !(*s).as.forIn.isSlice &&
                                   ((*s).as.forIn.typeName.len == 0u || vex_prim_is_int((*s).as.forIn.typeName));
                VexStr sliceElem;
                bool isSliceIt = !isScalarRange && !isBareRange && VexEmit_exprIsSlice(ctx, (*s).as.forIn.iterable, &sliceElem);
                bool iterExprSlice = false;
                VexStr iterExprTy = (isScalarRange || isBareRange) ? VexStr_fromC("") : VexEmit_inferExprType(ctx, (*s).as.forIn.iterable, &iterExprSlice);
                bool isRangeVar = !isScalarRange && !isBareRange && !isSliceIt && !iterExprSlice && VexStr_equalsC(iterExprTy, "range");
                bool isArrayIter = !isScalarRange && !isBareRange && !isRangeVar && !isSliceIt && !iterExprSlice && iterExprTy.len > 0u &&
                                   VexEmit_isSubclassOf(ctx, iterExprTy, VexStr_fromC("ArrayIterator"));
                bool isLinkedIter = !isScalarRange && !isBareRange && !isRangeVar && !isSliceIt && !iterExprSlice && !isArrayIter && iterExprTy.len > 0u &&
                                    VexEmit_isSubclassOf(ctx, iterExprTy, VexStr_fromC("LinkedIterator"));
                fputs("{\n", out);
                if (isScalarRange || isBareRange) {
                    VexStr rangeTy = isScalarRange
                                         ? (*(*itExpr).as.slice.object).as.lit
                                         : ((*s).as.forIn.typeName.len > 0u ? (*s).as.forIn.typeName : VexStr_fromC("i32"));
                    readonly VexExpr *rStart = isScalarRange ? (*itExpr).as.slice.start : (*itExpr).as.viewLit.items[0];
                    readonly VexExpr *rEnd = isScalarRange ? (*itExpr).as.slice.end : (*itExpr).as.viewLit.items[1];
                    readonly VexExpr *rStep = isScalarRange
                                                  ? (*itExpr).as.slice.step
                                                  : ((*itExpr).as.viewLit.itemCount == 3u ? (*itExpr).as.viewLit.items[2] : nullptr);
                    bool isUnsigned = vex_prim_is_unsigned(rangeTy);
                    VexStr varTy = (*s).as.forIn.typeName.len > 0u ? (*s).as.forIn.typeName : rangeTy;
                    VexEmit_indent(out, depth + 1);
                    fputs(isUnsigned ? "u64 _vex_cur = (u64) (" : "i64 _vex_cur = (i64) (", out);
                    VexEmit_expr(ctx, rStart);
                    fputs(");\n", out);
                    VexEmit_indent(out, depth + 1);
                    fputs(isUnsigned ? "u64 _vex_end = (u64) (" : "i64 _vex_end = (i64) (", out);
                    VexEmit_expr(ctx, rEnd);
                    fputs(");\n", out);
                    VexEmit_indent(out, depth + 1);
                    fputs("i64 _vex_step = ", out);
                    if (rStep) {
                        fputs("(i64) (", out);
                        VexEmit_expr(ctx, rStep);
                        fputs(")", out);
                    } else {
                        fputs("1LL", out);
                    }
                    fputs(";\n", out);
                    VexEmit_indent(out, depth + 1);
                    fputs("if (_vex_step == 0LL) { vex_crash_now(__FILE__, __LINE__); }\n", out);
                    VexEmit_indent(out, depth + 1);
                    fputs("u64 _vex_mag = _vex_step > 0LL ? (u64) _vex_step : ((u64) (-(_vex_step + 1LL)) + 1ULL);\n", out);
                    VexEmit_indent(out, depth + 1);
                    if (isUnsigned) {
                        fputs("for (bool _vex_go = _vex_step > 0LL ? (_vex_cur < _vex_end) : (_vex_cur > _vex_end); _vex_go; _vex_go = _vex_step > 0LL ? ((_vex_end - _vex_cur > _vex_mag) ? ((_vex_cur = _vex_cur + _vex_mag), true) : false) : ((_vex_cur - _vex_end > _vex_mag) ? ((_vex_cur = _vex_cur - _vex_mag), true) : false)) {\n", out);
                    } else {
                        fputs("for (bool _vex_go = _vex_step > 0LL ? (_vex_cur < _vex_end) : (_vex_cur > _vex_end); _vex_go; _vex_go = _vex_step > 0LL ? (((u64) _vex_end - (u64) _vex_cur > _vex_mag) ? ((_vex_cur = (i64) ((u64) _vex_cur + _vex_mag)), true) : false) : (((u64) _vex_cur - (u64) _vex_end > _vex_mag) ? ((_vex_cur = (i64) ((u64) _vex_cur - _vex_mag)), true) : false)) {\n", out);
                    }
                    VexEmit_indent(out, depth + 2);
                    VexEmit_typeCtx(ctx, out, varTy);
                    fprintf(out, " %.*s = (", (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data);
                    VexEmit_typeCtx(ctx, out, varTy);
                    fputs(") _vex_cur;\n", out);
                    VexStr empty;
                    empty.data = nullptr;
                    empty.len = 0u;
                    VexEmit_pushLocal(ctx, (*s).as.forIn.varName, varTy, varTy, empty, false, false);
                    VexEmit_stmts(ctx, (*s).as.forIn.body, (*s).as.forIn.bodyCount, depth + 2);
                } else if (isRangeVar) {
                    VexStr varTy = (*s).as.forIn.typeName.len > 0u ? (*s).as.forIn.typeName : VexStr_fromC("i64");
                    VexEmit_indent(out, depth + 1);
                    fputs("VexRange _vex_rng = (", out);
                    VexEmit_emitExprUnwrapped(ctx, itExpr);
                    fputs(");\n", out);
                    VexEmit_indent(out, depth + 1);
                    fputs("for (i64 _vex_cur = _vex_rng.start; _vex_cur < _vex_rng.end; _vex_cur = _vex_cur + 1LL) {\n", out);
                    VexEmit_indent(out, depth + 2);
                    VexEmit_typeCtx(ctx, out, varTy);
                    fprintf(out, " %.*s = (", (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data);
                    VexEmit_typeCtx(ctx, out, varTy);
                    fputs(") _vex_cur;\n", out);
                    VexStr empty;
                    empty.data = nullptr;
                    empty.len = 0u;
                    VexEmit_pushLocal(ctx, (*s).as.forIn.varName, varTy, varTy, empty, false, false);
                    VexEmit_stmts(ctx, (*s).as.forIn.body, (*s).as.forIn.bodyCount, depth + 2);
                } else if (isSliceIt) {
                    VexStr elemTy = sliceElem;
                    VexEmit_indent(out, depth + 1);
                    VexEmit_typeSpec(ctx, out, elemTy, true);
                    fputs(" _vex_it = ", out);
                    VexEmit_emitExprUnwrapped(ctx, (*s).as.forIn.iterable);
                    fputs(";\n", out);
                    VexEmit_indent(out, depth + 1);
                    fputs("for (bytes _vex_idx = 0u; _vex_idx < _vex_it.len; _vex_idx = _vex_idx + 1u) {\n", out);
                    VexEmit_indent(out, depth + 2);
                    VexStr varBaseTy = (*s).as.forIn.typeName.len > 0u ? (*s).as.forIn.typeName : elemTy;
                    VexStr varCTy = varBaseTy;
                    if ((*s).as.forIn.genericArgCount > 0u) {
                        VexStr subArgs[8];
                        bytes gn = (*s).as.forIn.genericArgCount < 8u ? (*s).as.forIn.genericArgCount : 8u;
                        for (bytes g = 0u; g < gn; g++) {
                            subArgs[g] = VexEmit_substType(ctx, (*s).as.forIn.genericArgs[g]);
                        }
                        varCTy = VexEmit_mangleGeneric((*ctx).arena, VexEmit_substType(ctx, varCTy), subArgs, gn);
                    }
                    VexEmit_typeSpec(ctx, out, varCTy, (*s).as.forIn.isSlice);
                    fprintf(out, " %.*s = _vex_it.ptr[_vex_idx];\n",
                            (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data);
                    VexStr empty;
                    empty.data = nullptr;
                    empty.len = 0u;
                    VexEmit_pushLocal(ctx, (*s).as.forIn.varName, varBaseTy, varCTy, empty, (*s).as.forIn.isSlice, false);
                    VexEmit_stmts(ctx, (*s).as.forIn.body, (*s).as.forIn.bodyCount, depth + 2);
                } else if (isArrayIter) {
                    VexStr mangledIt = VexEmit_substType(ctx, iterExprTy);
                    if ((*s).as.forIn.iterable && (*(*s).as.forIn.iterable).kind == VEX_EXPR_IDENT) {
                        VexStr lm = VexEmit_findLocalMangledType(ctx, (*(*s).as.forIn.iterable).as.lit);
                        if (lm.len > 0u) {
                            mangledIt = lm;
                        }
                    }
                    VexEmit_indent(out, depth + 1);
                    fprintf(out, "__auto_type _vex_it = %.*s_iterator(", (i32) mangledIt.len, mangledIt.data);
                    VexEmit_expr(ctx, (*s).as.forIn.iterable);
                    fputs(");\n", out);
                    VexEmit_indent(out, depth + 1);
                    fputs("for (bytes _vex_idx = 0u; _vex_idx < _vex_it.len; _vex_idx = _vex_idx + 1u) {\n", out);
                    VexEmit_indent(out, depth + 2);
                    VexStr varBaseTy = (*s).as.forIn.typeName;
                    VexStr varCTy = varBaseTy;
                    if (varBaseTy.len > 0u) {
                        if ((*s).as.forIn.genericArgCount > 0u) {
                            VexStr subArgs[8];
                            bytes gn = (*s).as.forIn.genericArgCount < 8u ? (*s).as.forIn.genericArgCount : 8u;
                            for (bytes g = 0u; g < gn; g++) {
                                subArgs[g] = VexEmit_substType(ctx, (*s).as.forIn.genericArgs[g]);
                            }
                            varCTy = VexEmit_mangleGeneric((*ctx).arena, VexEmit_substType(ctx, varCTy), subArgs, gn);
                        }
                        VexEmit_typeSpec(ctx, out, varCTy, (*s).as.forIn.isSlice);
                    } else {
                        fputs("__auto_type", out);
                    }
                    fprintf(out, " %.*s = _vex_it.ptr[_vex_idx];\n",
                            (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data);
                    VexStr empty;
                    empty.data = nullptr;
                    empty.len = 0u;
                    VexEmit_pushLocal(ctx, (*s).as.forIn.varName, varBaseTy, varCTy, empty, (*s).as.forIn.isSlice, false);
                    VexEmit_stmts(ctx, (*s).as.forIn.body, (*s).as.forIn.bodyCount, depth + 2);
                } else if (isLinkedIter) {
                    VexStr mangledIt = VexEmit_substType(ctx, iterExprTy);
                    if ((*s).as.forIn.iterable && (*(*s).as.forIn.iterable).kind == VEX_EXPR_IDENT) {
                        VexStr lm = VexEmit_findLocalMangledType(ctx, (*(*s).as.forIn.iterable).as.lit);
                        if (lm.len > 0u) {
                            mangledIt = lm;
                        }
                    }
                    VexEmit_indent(out, depth + 1);
                    fputs("__auto_type _vex_lit = ", out);
                    VexEmit_expr(ctx, (*s).as.forIn.iterable);
                    fputs(";\n", out);
                    VexEmit_indent(out, depth + 1);
                    fputs("while (true) {\n", out);
                    VexEmit_indent(out, depth + 2);
                    fprintf(out, "__auto_type _vex_next = %.*s_next(_vex_lit);\n", (i32) mangledIt.len, mangledIt.data);
                    VexEmit_indent(out, depth + 2);
                    fputs("if (!_vex_next.present) { break; }\n", out);
                    VexEmit_indent(out, depth + 2);
                    VexStr varBaseTy = (*s).as.forIn.typeName;
                    VexStr varCTy = varBaseTy;
                    if (varBaseTy.len > 0u) {
                        if ((*s).as.forIn.genericArgCount > 0u) {
                            VexStr subArgs[8];
                            bytes gn = (*s).as.forIn.genericArgCount < 8u ? (*s).as.forIn.genericArgCount : 8u;
                            for (bytes g = 0u; g < gn; g++) {
                                subArgs[g] = VexEmit_substType(ctx, (*s).as.forIn.genericArgs[g]);
                            }
                            varCTy = VexEmit_mangleGeneric((*ctx).arena, VexEmit_substType(ctx, varCTy), subArgs, gn);
                        }
                        VexEmit_typeSpec(ctx, out, varCTy, (*s).as.forIn.isSlice);
                    } else {
                        fputs("__auto_type", out);
                    }
                    fprintf(out, " %.*s = _vex_next.value;\n",
                            (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data);
                    VexStr empty;
                    empty.data = nullptr;
                    empty.len = 0u;
                    VexEmit_pushLocal(ctx, (*s).as.forIn.varName, varBaseTy, varCTy, empty, (*s).as.forIn.isSlice, false);
                    VexEmit_stmts(ctx, (*s).as.forIn.body, (*s).as.forIn.bodyCount, depth + 2);
                } else {
                    VexEmit_indent(out, depth + 1);
                    fputs("VexRange _vex_r = ", out);
                    VexEmit_expr(ctx, (*s).as.forIn.iterable);
                    fputs(";\n", out);
                    VexEmit_indent(out, depth + 1);
                    fputs("for (", out);
                    if ((*s).as.forIn.typeName.len > 0u) {
                        VexEmit_typeCtx(ctx, out, (*s).as.forIn.typeName);
                    } else {
                        fputs("i64", out);
                    }
                    fprintf(out, " %.*s = _vex_r.min; %.*s < _vex_r.max; %.*s = %.*s + 1) {\n",
                            (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data,
                            (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data,
                            (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data,
                            (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data);
                    VexStr empty;
                    empty.data = nullptr;
                    empty.len = 0u;
                    VexEmit_pushLocal(ctx, (*s).as.forIn.varName, (*s).as.forIn.typeName,
                                      (*s).as.forIn.typeName, empty, false, false);
                    VexEmit_stmts(ctx, (*s).as.forIn.body, (*s).as.forIn.bodyCount, depth + 2);
                }
                VexEmit_indent(out, depth + 1);
                fputs("}\n", out);
                VexEmit_indent(out, depth);
                fputs("}\n", out);
                (*ctx).loopDepth = (*ctx).loopDepth - 1u;
                (*ctx).breakDepth = (*ctx).breakDepth - 1u;
                (*ctx).localCount = loopSaved;
                break;
            }

            case VEX_STMT_SWITCH: {
                bool pushedBreak = false;
                if ((*ctx).breakDepth < 32u) {
                    (*ctx).breakLocalDepths[(*ctx).breakDepth] = (*ctx).localCount;
                    (*ctx).breakDepth = (*ctx).breakDepth + 1u;
                    pushedBreak = true;
                }
                VexEmit_switchStmt(ctx, s, depth);
                if (pushedBreak) {
                    (*ctx).breakDepth = (*ctx).breakDepth - 1u;
                }
                break;
            }

            case VEX_STMT_BREAK: {
                bool needCtx = (*ctx).loopDepth > 0u && (*ctx).loopDepth <= 32u &&
                               (*ctx).ctxDepth > (*ctx).loopCtxDepths[(*ctx).loopDepth - 1u];
                bytes brkTarget = ((*ctx).breakDepth > 0u && (*ctx).breakDepth <= 32u)
                                      ? (*ctx).breakLocalDepths[(*ctx).breakDepth - 1u]
                                      : (*ctx).localCount;
                bool needDrop = VexEmit_hasAutoDropDownTo(ctx, brkTarget);
                if (needCtx || needDrop) {
                    fputs("{\n", out);
                    if (needDrop) {
                        VexEmit_emitAutoDropsDownTo(ctx, brkTarget, depth + 1);
                    }
                    if (needCtx) {
                        VexEmit_popContextsDownTo(ctx, (*ctx).loopCtxDepths[(*ctx).loopDepth - 1u], depth + 1);
                    }
                    VexEmit_indent(out, depth + 1);
                    fputs("break;\n", out);
                    VexEmit_indent(out, depth);
                    fputs("}\n", out);
                } else {
                    fputs("break;\n", out);
                }
                break;
            }

            case VEX_STMT_CONTINUE: {
                bool needCtx = (*ctx).loopDepth > 0u && (*ctx).loopDepth <= 32u &&
                               (*ctx).ctxDepth > (*ctx).loopCtxDepths[(*ctx).loopDepth - 1u];
                bytes contTarget = ((*ctx).loopDepth > 0u && (*ctx).loopDepth <= 32u)
                                       ? (*ctx).loopLocalDepths[(*ctx).loopDepth - 1u]
                                       : (*ctx).localCount;
                bool needDrop = VexEmit_hasAutoDropDownTo(ctx, contTarget);
                if (needCtx || needDrop) {
                    fputs("{\n", out);
                    if (needDrop) {
                        VexEmit_emitAutoDropsDownTo(ctx, contTarget, depth + 1);
                    }
                    if (needCtx) {
                        VexEmit_popContextsDownTo(ctx, (*ctx).loopCtxDepths[(*ctx).loopDepth - 1u], depth + 1);
                    }
                    VexEmit_indent(out, depth + 1);
                    fputs("continue;\n", out);
                    VexEmit_indent(out, depth);
                    fputs("}\n", out);
                } else {
                    fputs("continue;\n", out);
                }
                break;
            }

            case VEX_STMT_DECONSTRUCT: {
                readonly VexExpr *tgt = (*s).as.decon.target;
                if (tgt && (*tgt).kind == VEX_EXPR_IDENT) {
                    readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*tgt).as.lit);
                    if (loc && (*loc).isSlice) {
                        fprintf(out, "vex_arena_free_raw(nullptr, %.*s.ptr, __FILE__, __LINE__); ",
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                        fprintf(out, "%.*s.ptr = nullptr; %.*s.len = 0u;\n",
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                        break;
                    }
                    VexStr rawType = VexEmit_findLocalType(ctx, (*tgt).as.lit);
                    VexStr ltype = VexEmit_findLocalMangledType(ctx, (*tgt).as.lit);
                    readonly VexFile *targetCls = VexEmit_findClass(ctx, rawType);
                    if (targetCls && (*targetCls).isPrimitive && VexStr_equalsC((*targetCls).className, "Array")) {
                        fprintf(out, "vex_arena_free_raw(nullptr, %.*s.data.ptr, __FILE__, __LINE__); %.*s.data.ptr = nullptr; %.*s.data.len = 0u;\n",
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                        break;
                    }
                    if (targetCls && (*targetCls).isPrimitive && VexStr_equalsC((*targetCls).className, "Virtual")) {
                        fprintf(out, "vex_virtual_free(%.*s.device, %.*s.gpuBuf); %.*s.gpuBuf = 0u; %.*s.device = 0u; %.*s.byteOffset = 0u; %.*s.byteLen = 0u; %.*s.dirtyOnGpu = false;\n",
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                        break;
                    }
                    if (targetCls && (*targetCls).isPrimitive && VexStr_equalsC((*targetCls).className, "Mail")) {
                        fprintf(out, "vex_mail_free(%.*s.box); %.*s.box = 0u; %.*s.elemSize = 0u;\n",
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                        break;
                    }
                    if (targetCls && (*targetCls).isPrimitive && VexStr_equalsC((*targetCls).className, "Secure")) {
                        fprintf(out, "vex_secure_free(%.*s.box); %.*s.box = 0u; %.*s.elemSize = 0u;\n",
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                        break;
                    }
                    if (targetCls && (*targetCls).isPrimitive && VexStr_equalsC((*targetCls).className, "Transient")) {
                        fprintf(out, "vex_transient_free(%.*s.box); %.*s.box = 0u; %.*s.elemSize = 0u;\n",
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                        break;
                    }
                    if (targetCls && VexEmit_classHasClose(targetCls)) {
                        fprintf(out, "%.*s_close(%.*s); ",
                                (i32) ltype.len, ltype.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                    }
                    fprintf(out, "vex_arena_free_handle(&%.*s.id, (void**) &%.*s.ptr, __FILE__, __LINE__);\n",
                            (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                            (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                    break;
                }
                if (tgt && (*tgt).kind == VEX_EXPR_MEMBER) {
                    VexStr fty;
                    readonly VexField *fld = VexEmit_resolveMemberField(ctx, tgt, &fty);
                    if (fld && (*fld).isSlice) {
                        fputs("vex_arena_free_raw(nullptr, (", out);
                        VexEmit_expr(ctx, tgt);
                        fputs(").ptr, __FILE__, __LINE__); ", out);
                        VexEmit_expr(ctx, tgt);
                        fputs(".ptr = nullptr; ", out);
                        VexEmit_expr(ctx, tgt);
                        fputs(".len = 0u;\n", out);
                        break;
                    }
                    if (fld) {
                        readonly VexFile *targetCls = VexEmit_findClass(ctx, (*fld).typeName);
                        if (targetCls && (*targetCls).isPrimitive && VexStr_equalsC((*targetCls).className, "Array")) {
                            fputs("vex_arena_free_raw(nullptr, (", out);
                            VexEmit_expr(ctx, tgt);
                            fputs(").data.ptr, __FILE__, __LINE__); (", out);
                            VexEmit_expr(ctx, tgt);
                            fputs(").data.ptr = nullptr; (", out);
                            VexEmit_expr(ctx, tgt);
                            fputs(").data.len = 0u;\n", out);
                            break;
                        }
                        if (targetCls && (*targetCls).hasStruct) {
                            if (VexEmit_classHasClose(targetCls)) {
                                fprintf(out, "%.*s_close(", (i32) fty.len, fty.data);
                                VexEmit_expr(ctx, tgt);
                                fputs("); ", out);
                            }
                            fputs("vex_arena_free_handle(&(", out);
                            VexEmit_expr(ctx, tgt);
                            fputs(").id, (void**) &(", out);
                            VexEmit_expr(ctx, tgt);
                            fputs(").ptr, __FILE__, __LINE__);\n", out);
                            break;
                        }
                    }
                }
                fputs("(void) 0;\n", out);
                break;
            }

            case VEX_STMT_EXPR:
                VexEmit_expr(ctx, (*s).as.exprStmt.expr);
                fputs(";\n", out);
                break;

            case VEX_STMT_BLOCK:
                fputs("{\n", out);
                VexEmit_stmts(ctx, (*s).as.block.stmts, (*s).as.block.count, depth + 1);
                VexEmit_indent(out, depth);
                fputs("}\n", out);
                break;
        }
    }

    bool endedWithJump = false;
    if (count > 0u && stmts[count - 1u]) {
        VexStmtKind lk = (*stmts[count - 1u]).kind;
        if (lk == VEX_STMT_RETURN || lk == VEX_STMT_BREAK || lk == VEX_STMT_CONTINUE) {
            endedWithJump = true;
        }
    }
    if (!endedWithJump) {
        VexEmit_emitAutoDropsDownTo(ctx, saved, depth);
    }
    (*ctx).localCount = saved;
}

