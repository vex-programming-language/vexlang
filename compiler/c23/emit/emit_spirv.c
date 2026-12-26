#include "emit/emit_spirv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SPV_MAGIC                  0x07230203u
#define SPV_VERSION_1_3            0x00010300u
#define SPV_GENERATOR_VEX          0x00564558u

#define SPV_OP_NAME                5u
#define SPV_OP_MEMBER_NAME         6u
#define SPV_OP_EXT_INST_IMPORT     11u
#define SPV_OP_EXT_INST            12u
#define SPV_OP_MEMORY_MODEL        14u
#define SPV_OP_ENTRY_POINT         15u
#define SPV_OP_EXECUTION_MODE      16u
#define SPV_OP_CAPABILITY          17u
#define SPV_OP_TYPE_VOID           19u
#define SPV_OP_TYPE_BOOL           20u
#define SPV_OP_TYPE_INT            21u
#define SPV_OP_TYPE_FLOAT          22u
#define SPV_OP_TYPE_VECTOR         23u
#define SPV_OP_TYPE_RUNTIME_ARRAY  29u
#define SPV_OP_TYPE_STRUCT         30u
#define SPV_OP_TYPE_POINTER        32u
#define SPV_OP_TYPE_FUNCTION       33u
#define SPV_OP_CONSTANT_TRUE       41u
#define SPV_OP_CONSTANT_FALSE      42u
#define SPV_OP_CONSTANT            43u
#define SPV_OP_FUNCTION            54u
#define SPV_OP_FUNCTION_END        56u
#define SPV_OP_VARIABLE            59u
#define SPV_OP_LOAD                61u
#define SPV_OP_STORE               62u
#define SPV_OP_ACCESS_CHAIN        65u
#define SPV_OP_DECORATE            71u
#define SPV_OP_MEMBER_DECORATE     72u
#define SPV_OP_COMPOSITE_CONSTRUCT 80u
#define SPV_OP_COMPOSITE_EXTRACT   81u
#define SPV_OP_COMPOSITE_INSERT    82u
#define SPV_OP_CONVERT_F_TO_U      109u
#define SPV_OP_CONVERT_F_TO_S      110u
#define SPV_OP_CONVERT_S_TO_F      111u
#define SPV_OP_CONVERT_U_TO_F      112u
#define SPV_OP_BITCAST             124u
#define SPV_OP_SNEGATE             126u
#define SPV_OP_FNEGATE             127u
#define SPV_OP_IADD                128u
#define SPV_OP_FADD                129u
#define SPV_OP_ISUB                130u
#define SPV_OP_FSUB                131u
#define SPV_OP_IMUL                132u
#define SPV_OP_FMUL                133u
#define SPV_OP_UDIV                134u
#define SPV_OP_SDIV                135u
#define SPV_OP_FDIV                136u
#define SPV_OP_UMOD                137u
#define SPV_OP_SREM                138u
#define SPV_OP_FREM                140u
#define SPV_OP_LOGICAL_OR          166u
#define SPV_OP_LOGICAL_AND         167u
#define SPV_OP_LOGICAL_NOT         168u
#define SPV_OP_IEQUAL              170u
#define SPV_OP_INOT_EQUAL          171u
#define SPV_OP_UGREATER_THAN       172u
#define SPV_OP_SGREATER_THAN       173u
#define SPV_OP_UGREATER_THAN_EQUAL 174u
#define SPV_OP_SGREATER_THAN_EQUAL 175u
#define SPV_OP_ULESS_THAN          176u
#define SPV_OP_SLESS_THAN          177u
#define SPV_OP_ULESS_THAN_EQUAL    178u
#define SPV_OP_SLESS_THAN_EQUAL    179u
#define SPV_OP_FORD_EQUAL          180u
#define SPV_OP_FORD_NOT_EQUAL      182u
#define SPV_OP_FORD_LESS_THAN      184u
#define SPV_OP_FORD_GREATER_THAN   186u
#define SPV_OP_FORD_LESS_EQUAL     188u
#define SPV_OP_FORD_GREATER_EQUAL  190u
#define SPV_OP_SHIFT_RIGHT_LOGICAL 194u
#define SPV_OP_SHIFT_RIGHT_ARITH   195u
#define SPV_OP_SHIFT_LEFT_LOGICAL  196u
#define SPV_OP_BITWISE_OR          197u
#define SPV_OP_BITWISE_XOR         198u
#define SPV_OP_BITWISE_AND         199u
#define SPV_OP_NOT                 200u
#define SPV_OP_LOOP_MERGE          246u
#define SPV_OP_SELECTION_MERGE     247u
#define SPV_OP_LABEL               248u
#define SPV_OP_BRANCH              249u
#define SPV_OP_BRANCH_CONDITIONAL  250u
#define SPV_OP_RETURN              253u
#define SPV_OP_ARRAY_LENGTH        68u

#define SPV_CAP_SHADER             1u
#define SPV_ADDR_LOGICAL           0u
#define SPV_MEM_GLSL450            1u
#define SPV_EXEC_FRAGMENT          4u
#define SPV_EXEC_GLCOMPUTE         5u
#define SPV_MODE_ORIGIN_UPPER_LEFT 7u
#define SPV_MODE_LOCAL_SIZE        17u

#define SPV_SC_INPUT               1u
#define SPV_SC_OUTPUT              3u
#define SPV_SC_FUNCTION            7u
#define SPV_SC_STORAGE_BUFFER      12u

#define SPV_DEC_BLOCK              2u
#define SPV_DEC_ARRAY_STRIDE       6u
#define SPV_DEC_BUILTIN            11u
#define SPV_DEC_NON_WRITABLE       24u
#define SPV_DEC_LOCATION           30u
#define SPV_DEC_BINDING            33u
#define SPV_DEC_DESCRIPTOR_SET     34u
#define SPV_DEC_OFFSET             35u

#define SPV_BUILTIN_FRAG_COORD     15u
#define SPV_BUILTIN_GLOBAL_INV_ID  28u

#define GLSL450_FABS               4u
#define GLSL450_SABS               5u
#define GLSL450_FLOOR              8u
#define GLSL450_CEIL               9u
#define GLSL450_FRACT              10u
#define GLSL450_SIN                13u
#define GLSL450_COS                14u
#define GLSL450_TAN                15u
#define GLSL450_ASIN               16u
#define GLSL450_ACOS               17u
#define GLSL450_ATAN               18u
#define GLSL450_ATAN2              25u
#define GLSL450_POW                26u
#define GLSL450_EXP                27u
#define GLSL450_LOG                28u
#define GLSL450_SQRT               31u
#define GLSL450_FMIN               37u
#define GLSL450_UMIN               38u
#define GLSL450_SMIN               39u
#define GLSL450_FMAX               40u
#define GLSL450_UMAX               41u
#define GLSL450_SMAX               42u
#define GLSL450_FCLAMP             43u
#define GLSL450_UCLAMP             44u
#define GLSL450_SCLAMP             45u
#define GLSL450_FMIX               46u
#define GLSL450_FMA                50u

static fn spvBufInit(VexSpvWordBuf *b, VexCompilerArena *arena, bytes initCap)
{
    (*b).arena = arena;
    (*b).len = 0u;
    (*b).cap = initCap > 0u ? initCap : 64u;
    (*b).words = (u32 *) VexCompilerArena_alloc(arena, (*b).cap * sizeof(u32));
}

static fn spvBufPush(VexSpvWordBuf *b, u32 word)
{
    if ((*b).len >= (*b).cap) {
        bytes next = (*b).cap > 0u ? (*b).cap * 2u : 64u;
        (*b).words = (u32 *) VexCompilerArena_grow((*b).arena, (*b).words,
                                                   (*b).cap * sizeof(u32),
                                                   next * sizeof(u32));
        (*b).cap = next;
    }
    (*b).words[(*b).len] = word;
    (*b).len = (*b).len + 1u;
}

static fn spvEmitOp(VexSpvWordBuf *b, u32 opcode, readonly u32 *ops, u32 opCount)
{
    u32 wc = opCount + 1u;
    spvBufPush(b, (wc << 16u) | (opcode & 0xFFFFu));
    for (u32 i = 0u; i < opCount; i++) {
        spvBufPush(b, ops[i]);
    }
}

static u32 spvStrWordCount(VexStr s)
{
    return (u32) ((s.len + 4u) / 4u);
}

static fn spvPushStrWords(VexSpvWordBuf *b, VexStr s)
{
    u32 wc = spvStrWordCount(s);
    for (u32 w = 0u; w < wc; w++) {
        u32 word = 0u;
        for (u32 j = 0u; j < 4u; j++) {
            bytes idx = (bytes) (w * 4u + j);
            u8 ch = (idx < s.len && s.data) ? (u8) s.data[idx] : 0u;
            word = word | ((u32) ch << (j * 8u));
        }
        spvBufPush(b, word);
    }
}

static fn spvEmitName(VexSpvWordBuf *b, u32 targetId, VexStr name)
{
    u32 wc = 2u + spvStrWordCount(name);
    spvBufPush(b, (wc << 16u) | SPV_OP_NAME);
    spvBufPush(b, targetId);
    spvPushStrWords(b, name);
}

static fn spvEmitDecorate(VexSpvWordBuf *b, u32 targetId, u32 dec, bool hasLit, u32 lit)
{
    if (hasLit) {
        u32 ops[3] = { targetId, dec, lit };
        spvEmitOp(b, SPV_OP_DECORATE, ops, 3u);
    } else {
        u32 ops[2] = { targetId, dec };
        spvEmitOp(b, SPV_OP_DECORATE, ops, 2u);
    }
}

static fn spvEmitMemberDecorate(VexSpvWordBuf *b, u32 structId, u32 memberIdx, u32 dec, bool hasLit, u32 lit)
{
    if (hasLit) {
        u32 ops[4] = { structId, memberIdx, dec, lit };
        spvEmitOp(b, SPV_OP_MEMBER_DECORATE, ops, 4u);
    } else {
        u32 ops[3] = { structId, memberIdx, dec };
        spvEmitOp(b, SPV_OP_MEMBER_DECORATE, ops, 3u);
    }
}

static u32 spvAllocId(VexSpvCtx *ctx)
{
    u32 id = (*ctx).nextId;
    (*ctx).nextId = (*ctx).nextId + 1u;
    return id;
}

static VexStr spvNameText(readonly VexCompUnit *u, u16 idx)
{
    if (!u || idx >= (*u).nameCount) {
        return VexStr_fromC("");
    }
    return (*u).names[idx].text;
}

static bool spvIsBufKind(u8 k)
{
    return k >= (u8) VEX_SPV_VK_BUF_U32 && k <= (u8) VEX_SPV_VK_BUF_VEC4;
}

static u8 spvBufElemKind(u8 bufKind)
{
    if (bufKind == (u8) VEX_SPV_VK_BUF_I32) { return (u8) VEX_SPV_VK_I32; }
    if (bufKind == (u8) VEX_SPV_VK_BUF_F32) { return (u8) VEX_SPV_VK_F32; }
    if (bufKind == (u8) VEX_SPV_VK_BUF_VEC4) { return (u8) VEX_SPV_VK_VEC4; }
    return (u8) VEX_SPV_VK_U32;
}

static u8 spvClassifyType(VexStr tname, bool isSlice)
{
    if (isSlice) {
        if (VexStr_equalsC(tname, "f32") || VexStr_equalsC(tname, "f64")) {
            return (u8) VEX_SPV_VK_BUF_F32;
        }
        if (VexStr_equalsC(tname, "i32") || VexStr_equalsC(tname, "i64") ||
            VexStr_equalsC(tname, "i16") || VexStr_equalsC(tname, "i8") ||
            VexStr_equalsC(tname, "int")) {
            return (u8) VEX_SPV_VK_BUF_I32;
        }
        if (VexStr_equalsC(tname, "vec4") || VexStr_equalsC(tname, "color")) {
            return (u8) VEX_SPV_VK_BUF_VEC4;
        }
        return (u8) VEX_SPV_VK_BUF_U32;
    }
    if (VexStr_equalsC(tname, "void") || VexStr_equalsC(tname, "fn") || tname.len == 0u) {
        return (u8) VEX_SPV_VK_VOID;
    }
    if (VexStr_equalsC(tname, "bool")) {
        return (u8) VEX_SPV_VK_BOOL;
    }
    if (VexStr_equalsC(tname, "f32") || VexStr_equalsC(tname, "f64") ||
        VexStr_equalsC(tname, "f16") || VexStr_equalsC(tname, "b16")) {
        return (u8) VEX_SPV_VK_F32;
    }
    if (VexStr_equalsC(tname, "vec4") || VexStr_equalsC(tname, "color") ||
        VexStr_equalsC(tname, "Vec4")) {
        return (u8) VEX_SPV_VK_VEC4;
    }
    if (VexStr_equalsC(tname, "u8") || VexStr_equalsC(tname, "u16") ||
        VexStr_equalsC(tname, "u32") || VexStr_equalsC(tname, "u64") ||
        VexStr_equalsC(tname, "bytes") || VexStr_equalsC(tname, "utf8")) {
        return (u8) VEX_SPV_VK_U32;
    }
    return (u8) VEX_SPV_VK_I32;
}

static u32 spvTypeId(readonly VexSpvCtx *ctx, u8 kind)
{
    if (kind == (u8) VEX_SPV_VK_BOOL) { return (*ctx).tyBool; }
    if (kind == (u8) VEX_SPV_VK_I32) { return (*ctx).tyI32; }
    if (kind == (u8) VEX_SPV_VK_U32) { return (*ctx).tyU32; }
    if (kind == (u8) VEX_SPV_VK_F32) { return (*ctx).tyF32; }
    if (kind == (u8) VEX_SPV_VK_VEC4) { return (*ctx).tyVec4; }
    return (*ctx).tyU32;
}

static u32 spvPtrFnId(readonly VexSpvCtx *ctx, u8 kind)
{
    if (kind == (u8) VEX_SPV_VK_BOOL) { return (*ctx).ptrFnBool; }
    if (kind == (u8) VEX_SPV_VK_I32) { return (*ctx).ptrFnI32; }
    if (kind == (u8) VEX_SPV_VK_U32) { return (*ctx).ptrFnU32; }
    if (kind == (u8) VEX_SPV_VK_F32) { return (*ctx).ptrFnF32; }
    if (kind == (u8) VEX_SPV_VK_VEC4) { return (*ctx).ptrFnVec4; }
    return (*ctx).ptrFnU32;
}

static u32 spvPtrSbId(readonly VexSpvCtx *ctx, u8 kind)
{
    if (kind == (u8) VEX_SPV_VK_I32) { return (*ctx).ptrSbI32; }
    if (kind == (u8) VEX_SPV_VK_F32) { return (*ctx).ptrSbF32; }
    if (kind == (u8) VEX_SPV_VK_VEC4) { return (*ctx).ptrSbVec4; }
    return (*ctx).ptrSbU32;
}

static u32 spvGetConst(VexSpvCtx *ctx, u8 kind, u32 bits)
{
    if (kind == (u8) VEX_SPV_VK_BOOL) {
        return bits != 0u ? (*ctx).constBoolTrue : (*ctx).constBoolFalse;
    }
    for (u32 i = 0u; i < (*ctx).constCount; i++) {
        if ((*ctx).consts[i].kind == kind && (*ctx).consts[i].bits == bits) {
            return (*ctx).consts[i].id;
        }
    }
    if ((*ctx).constCount >= (*ctx).constCap) {
        u32 next = (*ctx).constCap > 0u ? (*ctx).constCap * 2u : 32u;
        (*ctx).consts = (VexSpvConstEntry *) VexCompilerArena_grow(
            (*ctx).arena, (*ctx).consts,
            (bytes) (*ctx).constCap * sizeof(VexSpvConstEntry),
            (bytes) next * sizeof(VexSpvConstEntry));
        (*ctx).constCap = next;
    }
    u32 id = spvAllocId(ctx);
    u32 ops[3] = { spvTypeId(ctx, kind), id, bits };
    spvEmitOp(&(*ctx).types, SPV_OP_CONSTANT, ops, 3u);
    (*ctx).consts[(*ctx).constCount].kind = kind;
    (*ctx).consts[(*ctx).constCount].bits = bits;
    (*ctx).consts[(*ctx).constCount].id = id;
    (*ctx).constCount = (*ctx).constCount + 1u;
    return id;
}

static u32 spvEmitConvert(VexSpvCtx *ctx, u32 valId, u8 fromK, u8 toK)
{
    if (fromK == toK) {
        return valId;
    }
    if (toK == (u8) VEX_SPV_VK_BOOL) {
        if (fromK == (u8) VEX_SPV_VK_F32) {
            u32 res = spvAllocId(ctx);
            u32 ops[4] = { (*ctx).tyBool, res, valId, (*ctx).constF32Zero };
            spvEmitOp(&(*ctx).funcs, SPV_OP_FORD_NOT_EQUAL, ops, 4u);
            return res;
        }
        u32 z = (fromK == (u8) VEX_SPV_VK_I32) ? (*ctx).constI32Zero : (*ctx).constU32Zero;
        u32 res = spvAllocId(ctx);
        u32 ops[4] = { (*ctx).tyBool, res, valId, z };
        spvEmitOp(&(*ctx).funcs, SPV_OP_INOT_EQUAL, ops, 4u);
        return res;
    }
    if (fromK == (u8) VEX_SPV_VK_BOOL) {
        u32 one = spvGetConst(ctx, toK, toK == (u8) VEX_SPV_VK_F32 ? 0x3F800000u : 1u);
        u32 zero = spvGetConst(ctx, toK, 0u);
        u32 res = spvAllocId(ctx);
        u32 ops[5] = { spvTypeId(ctx, toK), res, valId, one, zero };
        spvEmitOp(&(*ctx).funcs, 169u, ops, 5u);
        return res;
    }
    if ((fromK == (u8) VEX_SPV_VK_I32 && toK == (u8) VEX_SPV_VK_U32) ||
        (fromK == (u8) VEX_SPV_VK_U32 && toK == (u8) VEX_SPV_VK_I32)) {
        u32 res = spvAllocId(ctx);
        u32 ops[3] = { spvTypeId(ctx, toK), res, valId };
        spvEmitOp(&(*ctx).funcs, SPV_OP_BITCAST, ops, 3u);
        return res;
    }
    if (fromK == (u8) VEX_SPV_VK_I32 && toK == (u8) VEX_SPV_VK_F32) {
        u32 res = spvAllocId(ctx);
        u32 ops[3] = { (*ctx).tyF32, res, valId };
        spvEmitOp(&(*ctx).funcs, SPV_OP_CONVERT_S_TO_F, ops, 3u);
        return res;
    }
    if (fromK == (u8) VEX_SPV_VK_U32 && toK == (u8) VEX_SPV_VK_F32) {
        u32 res = spvAllocId(ctx);
        u32 ops[3] = { (*ctx).tyF32, res, valId };
        spvEmitOp(&(*ctx).funcs, SPV_OP_CONVERT_U_TO_F, ops, 3u);
        return res;
    }
    if (fromK == (u8) VEX_SPV_VK_F32 && toK == (u8) VEX_SPV_VK_I32) {
        u32 res = spvAllocId(ctx);
        u32 ops[3] = { (*ctx).tyI32, res, valId };
        spvEmitOp(&(*ctx).funcs, SPV_OP_CONVERT_F_TO_S, ops, 3u);
        return res;
    }
    if (fromK == (u8) VEX_SPV_VK_F32 && toK == (u8) VEX_SPV_VK_U32) {
        u32 res = spvAllocId(ctx);
        u32 ops[3] = { (*ctx).tyU32, res, valId };
        spvEmitOp(&(*ctx).funcs, SPV_OP_CONVERT_F_TO_U, ops, 3u);
        return res;
    }
    if (fromK == (u8) VEX_SPV_VK_F32 && toK == (u8) VEX_SPV_VK_VEC4) {
        u32 res = spvAllocId(ctx);
        u32 ops[6] = { (*ctx).tyVec4, res, valId, valId, valId, valId };
        spvEmitOp(&(*ctx).funcs, SPV_OP_COMPOSITE_CONSTRUCT, ops, 6u);
        return res;
    }
    return valId;
}

static u32 spvLoadReg(VexSpvCtx *ctx, u16 reg, u8 wantKind)
{
    if (reg >= (*(*ctx).meth).regCount || (*ctx).regVarId[reg] == 0u) {
        if (wantKind == (u8) VEX_SPV_VK_VEC4) {
            u32 z = (*ctx).constF32Zero;
            u32 id = spvAllocId(ctx);
            u32 ops[6] = { (*ctx).tyVec4, id, z, z, z, z };
            spvEmitOp(&(*ctx).funcs, SPV_OP_COMPOSITE_CONSTRUCT, ops, 6u);
            return id;
        }
        return spvGetConst(ctx, wantKind, 0u);
    }
    u8 rk = (*ctx).regKind[reg];
    u32 loaded = spvAllocId(ctx);
    u32 ops[3] = { spvTypeId(ctx, rk), loaded, (*ctx).regVarId[reg] };
    spvEmitOp(&(*ctx).funcs, SPV_OP_LOAD, ops, 3u);
    return spvEmitConvert(ctx, loaded, rk, wantKind);
}

static fn spvStoreReg(VexSpvCtx *ctx, u16 reg, u32 valId, u8 valKind)
{
    if (reg >= (*(*ctx).meth).regCount || (*ctx).regVarId[reg] == 0u) {
        return;
    }
    u8 dstK = (*ctx).regKind[reg];
    u32 conv = spvEmitConvert(ctx, valId, valKind, dstK);
    u32 ops[2] = { (*ctx).regVarId[reg], conv };
    spvEmitOp(&(*ctx).funcs, SPV_OP_STORE, ops, 2u);
}

static u32 spvMatchGlslMath(VexStr name, u8 kind, u32 *outArgCount)
{
    if (VexStr_equalsC(name, "sin")) { *outArgCount = 1u; return GLSL450_SIN; }
    if (VexStr_equalsC(name, "cos")) { *outArgCount = 1u; return GLSL450_COS; }
    if (VexStr_equalsC(name, "tan")) { *outArgCount = 1u; return GLSL450_TAN; }
    if (VexStr_equalsC(name, "asin")) { *outArgCount = 1u; return GLSL450_ASIN; }
    if (VexStr_equalsC(name, "acos")) { *outArgCount = 1u; return GLSL450_ACOS; }
    if (VexStr_equalsC(name, "atan")) { *outArgCount = 1u; return GLSL450_ATAN; }
    if (VexStr_equalsC(name, "atan2")) { *outArgCount = 2u; return GLSL450_ATAN2; }
    if (VexStr_equalsC(name, "sqrt")) { *outArgCount = 1u; return GLSL450_SQRT; }
    if (VexStr_equalsC(name, "exp")) { *outArgCount = 1u; return GLSL450_EXP; }
    if (VexStr_equalsC(name, "log")) { *outArgCount = 1u; return GLSL450_LOG; }
    if (VexStr_equalsC(name, "floor")) { *outArgCount = 1u; return GLSL450_FLOOR; }
    if (VexStr_equalsC(name, "ceil")) { *outArgCount = 1u; return GLSL450_CEIL; }
    if (VexStr_equalsC(name, "fract")) { *outArgCount = 1u; return GLSL450_FRACT; }
    if (VexStr_equalsC(name, "pow")) { *outArgCount = 2u; return GLSL450_POW; }
    if (VexStr_equalsC(name, "abs")) {
        *outArgCount = 1u;
        return kind == (u8) VEX_SPV_VK_F32 ? GLSL450_FABS : GLSL450_SABS;
    }
    if (VexStr_equalsC(name, "min")) {
        *outArgCount = 2u;
        if (kind == (u8) VEX_SPV_VK_F32) { return GLSL450_FMIN; }
        return kind == (u8) VEX_SPV_VK_U32 ? GLSL450_UMIN : GLSL450_SMIN;
    }
    if (VexStr_equalsC(name, "max")) {
        *outArgCount = 2u;
        if (kind == (u8) VEX_SPV_VK_F32) { return GLSL450_FMAX; }
        return kind == (u8) VEX_SPV_VK_U32 ? GLSL450_UMAX : GLSL450_SMAX;
    }
    if (VexStr_equalsC(name, "clamp")) {
        *outArgCount = 3u;
        if (kind == (u8) VEX_SPV_VK_F32) { return GLSL450_FCLAMP; }
        return kind == (u8) VEX_SPV_VK_U32 ? GLSL450_UCLAMP : GLSL450_SCLAMP;
    }
    if (VexStr_equalsC(name, "mix") || VexStr_equalsC(name, "lerp")) {
        *outArgCount = 3u;
        return GLSL450_FMIX;
    }
    if (VexStr_equalsC(name, "fma")) {
        *outArgCount = 3u;
        return GLSL450_FMA;
    }
    *outArgCount = 0u;
    return 0u;
}

static fn spvEmitGidLoad(VexSpvCtx *ctx, u16 dstReg)
{
    u32 ptrId = spvAllocId(ctx);
    u32 acOps[4] = { (*ctx).ptrInU32, ptrId, (*ctx).varGid, (*ctx).constU32Zero };
    spvEmitOp(&(*ctx).funcs, SPV_OP_ACCESS_CHAIN, acOps, 4u);
    u32 valId = spvAllocId(ctx);
    u32 ldOps[3] = { (*ctx).tyU32, valId, ptrId };
    spvEmitOp(&(*ctx).funcs, SPV_OP_LOAD, ldOps, 3u);
    spvStoreReg(ctx, dstReg, valId, (u8) VEX_SPV_VK_U32);
}

static fn spvInitBaseTypes(VexSpvCtx *ctx)
{
    (*ctx).glslExtId = spvAllocId(ctx);
    {
        VexStr glslName = VexStr_fromC("GLSL.std.450");
        u32 wc = 2u + spvStrWordCount(glslName);
        spvBufPush(&(*ctx).caps, (wc << 16u) | SPV_OP_EXT_INST_IMPORT);
        spvBufPush(&(*ctx).caps, (*ctx).glslExtId);
        spvPushStrWords(&(*ctx).caps, glslName);
    }

    (*ctx).tyVoid = spvAllocId(ctx);
    spvEmitOp(&(*ctx).types, SPV_OP_TYPE_VOID, &(*ctx).tyVoid, 1u);

    (*ctx).tyFnVoid = spvAllocId(ctx);
    {
        u32 ops[2] = { (*ctx).tyFnVoid, (*ctx).tyVoid };
        spvEmitOp(&(*ctx).types, SPV_OP_TYPE_FUNCTION, ops, 2u);
    }

    (*ctx).tyBool = spvAllocId(ctx);
    spvEmitOp(&(*ctx).types, SPV_OP_TYPE_BOOL, &(*ctx).tyBool, 1u);

    (*ctx).tyI32 = spvAllocId(ctx);
    {
        u32 ops[3] = { (*ctx).tyI32, 32u, 1u };
        spvEmitOp(&(*ctx).types, SPV_OP_TYPE_INT, ops, 3u);
    }

    (*ctx).tyU32 = spvAllocId(ctx);
    {
        u32 ops[3] = { (*ctx).tyU32, 32u, 0u };
        spvEmitOp(&(*ctx).types, SPV_OP_TYPE_INT, ops, 3u);
    }

    (*ctx).tyF32 = spvAllocId(ctx);
    {
        u32 ops[2] = { (*ctx).tyF32, 32u };
        spvEmitOp(&(*ctx).types, SPV_OP_TYPE_FLOAT, ops, 2u);
    }

    (*ctx).tyVec4 = spvAllocId(ctx);
    {
        u32 ops[3] = { (*ctx).tyVec4, (*ctx).tyF32, 4u };
        spvEmitOp(&(*ctx).types, SPV_OP_TYPE_VECTOR, ops, 3u);
    }

    (*ctx).tyUVec3 = spvAllocId(ctx);
    {
        u32 ops[3] = { (*ctx).tyUVec3, (*ctx).tyU32, 3u };
        spvEmitOp(&(*ctx).types, SPV_OP_TYPE_VECTOR, ops, 3u);
    }

    (*ctx).ptrFnBool = spvAllocId(ctx);
    {
        u32 ops[3] = { (*ctx).ptrFnBool, SPV_SC_FUNCTION, (*ctx).tyBool };
        spvEmitOp(&(*ctx).types, SPV_OP_TYPE_POINTER, ops, 3u);
    }
    (*ctx).ptrFnI32 = spvAllocId(ctx);
    {
        u32 ops[3] = { (*ctx).ptrFnI32, SPV_SC_FUNCTION, (*ctx).tyI32 };
        spvEmitOp(&(*ctx).types, SPV_OP_TYPE_POINTER, ops, 3u);
    }
    (*ctx).ptrFnU32 = spvAllocId(ctx);
    {
        u32 ops[3] = { (*ctx).ptrFnU32, SPV_SC_FUNCTION, (*ctx).tyU32 };
        spvEmitOp(&(*ctx).types, SPV_OP_TYPE_POINTER, ops, 3u);
    }
    (*ctx).ptrFnF32 = spvAllocId(ctx);
    {
        u32 ops[3] = { (*ctx).ptrFnF32, SPV_SC_FUNCTION, (*ctx).tyF32 };
        spvEmitOp(&(*ctx).types, SPV_OP_TYPE_POINTER, ops, 3u);
    }
    (*ctx).ptrFnVec4 = spvAllocId(ctx);
    {
        u32 ops[3] = { (*ctx).ptrFnVec4, SPV_SC_FUNCTION, (*ctx).tyVec4 };
        spvEmitOp(&(*ctx).types, SPV_OP_TYPE_POINTER, ops, 3u);
    }

    (*ctx).ptrSbI32 = spvAllocId(ctx);
    {
        u32 ops[3] = { (*ctx).ptrSbI32, SPV_SC_STORAGE_BUFFER, (*ctx).tyI32 };
        spvEmitOp(&(*ctx).types, SPV_OP_TYPE_POINTER, ops, 3u);
    }
    (*ctx).ptrSbU32 = spvAllocId(ctx);
    {
        u32 ops[3] = { (*ctx).ptrSbU32, SPV_SC_STORAGE_BUFFER, (*ctx).tyU32 };
        spvEmitOp(&(*ctx).types, SPV_OP_TYPE_POINTER, ops, 3u);
    }
    (*ctx).ptrSbF32 = spvAllocId(ctx);
    {
        u32 ops[3] = { (*ctx).ptrSbF32, SPV_SC_STORAGE_BUFFER, (*ctx).tyF32 };
        spvEmitOp(&(*ctx).types, SPV_OP_TYPE_POINTER, ops, 3u);
    }
    (*ctx).ptrSbVec4 = spvAllocId(ctx);
    {
        u32 ops[3] = { (*ctx).ptrSbVec4, SPV_SC_STORAGE_BUFFER, (*ctx).tyVec4 };
        spvEmitOp(&(*ctx).types, SPV_OP_TYPE_POINTER, ops, 3u);
    }

    (*ctx).constBoolTrue = spvAllocId(ctx);
    {
        u32 ops[2] = { (*ctx).tyBool, (*ctx).constBoolTrue };
        spvEmitOp(&(*ctx).types, SPV_OP_CONSTANT_TRUE, ops, 2u);
    }
    (*ctx).constBoolFalse = spvAllocId(ctx);
    {
        u32 ops[2] = { (*ctx).tyBool, (*ctx).constBoolFalse };
        spvEmitOp(&(*ctx).types, SPV_OP_CONSTANT_FALSE, ops, 2u);
    }
    (*ctx).constI32Zero = spvGetConst(ctx, (u8) VEX_SPV_VK_I32, 0u);
    (*ctx).constU32Zero = spvGetConst(ctx, (u8) VEX_SPV_VK_U32, 0u);
    (*ctx).constF32Zero = spvGetConst(ctx, (u8) VEX_SPV_VK_F32, 0u);
}

bool vex_spirv_emit_discrete_method(VexCompilerArena *arena,
                                    readonly VexCompUnit *unit,
                                    readonly VexCompMethod *meth,
                                    VexStr entryName,
                                    VexSpvStage stage,
                                    u32 localX,
                                    u32 localY,
                                    u32 localZ,
                                    VexSpvModule *outMod)
{
    if (!arena || !unit || !meth || entryName.len == 0u || !outMod) {
        return false;
    }

    VexSpvCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.arena = arena;
    ctx.unit = unit;
    ctx.meth = meth;
    ctx.stage = stage;
    ctx.nextId = 1u;

    spvBufInit(&ctx.caps, arena, 64u);
    spvBufInit(&ctx.names, arena, 64u);
    spvBufInit(&ctx.decor, arena, 128u);
    spvBufInit(&ctx.types, arena, 256u);
    spvBufInit(&ctx.funcs, arena, 512u);

    {
        u32 capShader = SPV_CAP_SHADER;
        spvEmitOp(&ctx.caps, SPV_OP_CAPABILITY, &capShader, 1u);
    }

    spvInitBaseTypes(&ctx);

    {
        u32 mmOps[2] = { SPV_ADDR_LOGICAL, SPV_MEM_GLSL450 };
        spvEmitOp(&ctx.caps, SPV_OP_MEMORY_MODEL, mmOps, 2u);
    }

    u32 fnId = spvAllocId(&ctx);
    spvEmitName(&ctx.names, fnId, entryName);

    if (stage == VEX_SPV_STAGE_COMPUTE) {
        ctx.ptrInUVec3 = spvAllocId(&ctx);
        {
            u32 ops[3] = { ctx.ptrInUVec3, SPV_SC_INPUT, ctx.tyUVec3 };
            spvEmitOp(&ctx.types, SPV_OP_TYPE_POINTER, ops, 3u);
        }
        ctx.ptrInU32 = spvAllocId(&ctx);
        {
            u32 ops[3] = { ctx.ptrInU32, SPV_SC_INPUT, ctx.tyU32 };
            spvEmitOp(&ctx.types, SPV_OP_TYPE_POINTER, ops, 3u);
        }
        ctx.varGid = spvAllocId(&ctx);
        {
            u32 ops[3] = { ctx.ptrInUVec3, ctx.varGid, SPV_SC_INPUT };
            spvEmitOp(&ctx.types, SPV_OP_VARIABLE, ops, 3u);
        }
        spvEmitName(&ctx.names, ctx.varGid, VexStr_fromC("gl_GlobalInvocationID"));
        spvEmitDecorate(&ctx.decor, ctx.varGid, SPV_DEC_BUILTIN, true, SPV_BUILTIN_GLOBAL_INV_ID);

        u32 epWc = 3u + spvStrWordCount(entryName) + 1u;
        spvBufPush(&ctx.caps, (epWc << 16u) | SPV_OP_ENTRY_POINT);
        spvBufPush(&ctx.caps, SPV_EXEC_GLCOMPUTE);
        spvBufPush(&ctx.caps, fnId);
        spvPushStrWords(&ctx.caps, entryName);
        spvBufPush(&ctx.caps, ctx.varGid);

        u32 lx = localX > 0u ? localX : 64u;
        u32 ly = localY > 0u ? localY : 1u;
        u32 lz = localZ > 0u ? localZ : 1u;
        u32 emOps[5] = { fnId, SPV_MODE_LOCAL_SIZE, lx, ly, lz };
        spvEmitOp(&ctx.caps, SPV_OP_EXECUTION_MODE, emOps, 5u);
    } else {
        ctx.ptrInVec4 = spvAllocId(&ctx);
        {
            u32 ops[3] = { ctx.ptrInVec4, SPV_SC_INPUT, ctx.tyVec4 };
            spvEmitOp(&ctx.types, SPV_OP_TYPE_POINTER, ops, 3u);
        }
        ctx.ptrOutVec4 = spvAllocId(&ctx);
        {
            u32 ops[3] = { ctx.ptrOutVec4, SPV_SC_OUTPUT, ctx.tyVec4 };
            spvEmitOp(&ctx.types, SPV_OP_TYPE_POINTER, ops, 3u);
        }
        ctx.varFragCoord = spvAllocId(&ctx);
        {
            u32 ops[3] = { ctx.ptrInVec4, ctx.varFragCoord, SPV_SC_INPUT };
            spvEmitOp(&ctx.types, SPV_OP_VARIABLE, ops, 3u);
        }
        ctx.varFragOut = spvAllocId(&ctx);
        {
            u32 ops[3] = { ctx.ptrOutVec4, ctx.varFragOut, SPV_SC_OUTPUT };
            spvEmitOp(&ctx.types, SPV_OP_VARIABLE, ops, 3u);
        }
        spvEmitName(&ctx.names, ctx.varFragCoord, VexStr_fromC("gl_FragCoord"));
        spvEmitName(&ctx.names, ctx.varFragOut, VexStr_fromC("_vex_frag_out"));
        spvEmitDecorate(&ctx.decor, ctx.varFragCoord, SPV_DEC_BUILTIN, true, SPV_BUILTIN_FRAG_COORD);
        spvEmitDecorate(&ctx.decor, ctx.varFragOut, SPV_DEC_LOCATION, true, 0u);

        u32 epWc = 3u + spvStrWordCount(entryName) + 2u;
        spvBufPush(&ctx.caps, (epWc << 16u) | SPV_OP_ENTRY_POINT);
        spvBufPush(&ctx.caps, SPV_EXEC_FRAGMENT);
        spvBufPush(&ctx.caps, fnId);
        spvPushStrWords(&ctx.caps, entryName);
        spvBufPush(&ctx.caps, ctx.varFragCoord);
        spvBufPush(&ctx.caps, ctx.varFragOut);

        u32 emOps[2] = { fnId, SPV_MODE_ORIGIN_UPPER_LEFT };
        spvEmitOp(&ctx.caps, SPV_OP_EXECUTION_MODE, emOps, 2u);
    }

    u16 regCount = (*meth).regCount;
    ctx.regKind = (u8 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u));
    ctx.regVarId = (u32 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u) * sizeof(u32));
    ctx.regBufVarId = (u32 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u) * sizeof(u32));
    ctx.regBufElemKind = (u8 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u));
    memset(ctx.regKind, 0, (bytes) (regCount + 1u));
    memset(ctx.regVarId, 0, (bytes) (regCount + 1u) * sizeof(u32));
    memset(ctx.regBufVarId, 0, (bytes) (regCount + 1u) * sizeof(u32));
    memset(ctx.regBufElemKind, 0, (bytes) (regCount + 1u));

    for (u16 r = 0u; r < regCount; r++) {
        VexStr tname = spvNameText(unit, (*meth).regTypes[r].typeIdx);
        bool isSlice = (*meth).regTypes[r].isSlice;
        if (r < (*meth).paramCount && (*meth).params[r].isSlice) {
            isSlice = true;
        }
        ctx.regKind[r] = spvClassifyType(tname, isSlice);
    }

    for (u32 pass = 0u; pass < 4u; pass++) {
        bool changed = false;
        for (u32 i = 0u; i < (*meth).instrCount; i++) {
            VexCompInstr ins = (*meth).instrs[i];
            if (ins.dst >= regCount) {
                continue;
            }
            u8 op = ins.op;
            u8 cur = ctx.regKind[ins.dst];
            u8 next = cur;
            if (op == (u8) VEX_OP_CONST_F64) {
                next = (u8) VEX_SPV_VK_F32;
            } else if (op == (u8) VEX_OP_CONST_BOOL || op == (u8) VEX_OP_AND ||
                       op == (u8) VEX_OP_OR || op == (u8) VEX_OP_NOT ||
                       op == (u8) VEX_OP_CMP_EQ || op == (u8) VEX_OP_CMP_NEQ ||
                       op == (u8) VEX_OP_CMP_LT || op == (u8) VEX_OP_CMP_LTE ||
                       op == (u8) VEX_OP_CMP_GT || op == (u8) VEX_OP_CMP_GTE) {
                next = (u8) VEX_SPV_VK_BOOL;
            } else if (op == (u8) VEX_OP_SLICE_LEN) {
                next = (u8) VEX_SPV_VK_U32;
            } else if (op == (u8) VEX_OP_INDEX_GET && ins.a < regCount && spvIsBufKind(ctx.regKind[ins.a])) {
                next = spvBufElemKind(ctx.regKind[ins.a]);
            } else if (op == (u8) VEX_OP_GET_FIELD && ins.a < regCount && ctx.regKind[ins.a] == (u8) VEX_SPV_VK_VEC4) {
                next = (u8) VEX_SPV_VK_F32;
            } else if (op == (u8) VEX_OP_ADD || op == (u8) VEX_OP_SUB ||
                       op == (u8) VEX_OP_MUL || op == (u8) VEX_OP_DIV ||
                       op == (u8) VEX_OP_MOD) {
                bool aVec = ins.a < regCount && ctx.regKind[ins.a] == (u8) VEX_SPV_VK_VEC4;
                bool bVec = ins.b < regCount && ctx.regKind[ins.b] == (u8) VEX_SPV_VK_VEC4;
                bool aF = ins.a < regCount && ctx.regKind[ins.a] == (u8) VEX_SPV_VK_F32;
                bool bF = ins.b < regCount && ctx.regKind[ins.b] == (u8) VEX_SPV_VK_F32;
                if (aVec || bVec) {
                    next = (u8) VEX_SPV_VK_VEC4;
                } else if (aF || bF) {
                    next = (u8) VEX_SPV_VK_F32;
                }
            } else if (op == (u8) VEX_OP_MOV && (*meth).regTypes[ins.dst].typeIdx == 0u && ins.a < regCount) {
                next = ctx.regKind[ins.a];
            }
            if (next != cur) {
                ctx.regKind[ins.dst] = next;
                changed = true;
            }
        }
        if (!changed) {
            break;
        }
    }

    u32 bindingIdx = 0u;
    u16 scalarParamRegs[32];
    u8  scalarParamKinds[32];
    u32 scalarParamCount = 0u;
    i32 gidParamReg = -1;
    i32 fragPosParamReg = -1;

    for (u16 p = 0u; p < (*meth).paramCount && p < regCount; p++) {
        VexStr pname = spvNameText(unit, (*meth).params[p].nameIdx);
        u8 pk = ctx.regKind[p];
        if (spvIsBufKind(pk)) {
            u8 ek = spvBufElemKind(pk);
            u32 stride = (ek == (u8) VEX_SPV_VK_VEC4) ? 16u : 4u;
            u32 arrTy = spvAllocId(&ctx);
            {
                u32 ops[2] = { arrTy, spvTypeId(&ctx, ek) };
                spvEmitOp(&ctx.types, SPV_OP_TYPE_RUNTIME_ARRAY, ops, 2u);
            }
            spvEmitDecorate(&ctx.decor, arrTy, SPV_DEC_ARRAY_STRIDE, true, stride);

            u32 stTy = spvAllocId(&ctx);
            {
                u32 ops[2] = { stTy, arrTy };
                spvEmitOp(&ctx.types, SPV_OP_TYPE_STRUCT, ops, 2u);
            }
            spvEmitDecorate(&ctx.decor, stTy, SPV_DEC_BLOCK, false, 0u);
            spvEmitMemberDecorate(&ctx.decor, stTy, 0u, SPV_DEC_OFFSET, true, 0u);

            u32 ptrStTy = spvAllocId(&ctx);
            {
                u32 ops[3] = { ptrStTy, SPV_SC_STORAGE_BUFFER, stTy };
                spvEmitOp(&ctx.types, SPV_OP_TYPE_POINTER, ops, 3u);
            }

            u32 varId = spvAllocId(&ctx);
            {
                u32 ops[3] = { ptrStTy, varId, SPV_SC_STORAGE_BUFFER };
                spvEmitOp(&ctx.types, SPV_OP_VARIABLE, ops, 3u);
            }
            if (pname.len > 0u) {
                spvEmitName(&ctx.names, varId, pname);
            }
            spvEmitDecorate(&ctx.decor, varId, SPV_DEC_DESCRIPTOR_SET, true, 0u);
            spvEmitDecorate(&ctx.decor, varId, SPV_DEC_BINDING, true, bindingIdx);
            ctx.regBufVarId[p] = varId;
            ctx.regBufElemKind[p] = ek;
            bindingIdx = bindingIdx + 1u;
        } else if (stage == VEX_SPV_STAGE_COMPUTE && VexStr_equalsC(pname, "gid")) {
            gidParamReg = (i32) p;
        } else if (stage == VEX_SPV_STAGE_FRAGMENT &&
                   (VexStr_equalsC(pname, "pos") || VexStr_equalsC(pname, "fragCoord") ||
                    VexStr_equalsC(pname, "_vex_pos") || pk == (u8) VEX_SPV_VK_VEC4) &&
                   fragPosParamReg < 0) {
            fragPosParamReg = (i32) p;
        } else if (pk != (u8) VEX_SPV_VK_VOID && scalarParamCount < 32u) {
            scalarParamRegs[scalarParamCount] = p;
            scalarParamKinds[scalarParamCount] = (pk == (u8) VEX_SPV_VK_BOOL) ? (u8) VEX_SPV_VK_U32 : pk;
            scalarParamCount = scalarParamCount + 1u;
        }
    }

    if (scalarParamCount > 0u) {
        ctx.tyParamsStruct = spvAllocId(&ctx);
        {
            u32 ops[33];
            ops[0] = ctx.tyParamsStruct;
            for (u32 si = 0u; si < scalarParamCount; si++) {
                ops[si + 1u] = spvTypeId(&ctx, scalarParamKinds[si]);
            }
            spvEmitOp(&ctx.types, SPV_OP_TYPE_STRUCT, ops, scalarParamCount + 1u);
        }
        spvEmitDecorate(&ctx.decor, ctx.tyParamsStruct, SPV_DEC_BLOCK, false, 0u);
        u32 curOff = 0u;
        for (u32 si = 0u; si < scalarParamCount; si++) {
            u32 sz = scalarParamKinds[si] == (u8) VEX_SPV_VK_VEC4 ? 16u : 4u;
            u32 al = sz;
            curOff = (curOff + al - 1u) & ~(al - 1u);
            spvEmitMemberDecorate(&ctx.decor, ctx.tyParamsStruct, si, SPV_DEC_OFFSET, true, curOff);
            spvEmitMemberDecorate(&ctx.decor, ctx.tyParamsStruct, si, SPV_DEC_NON_WRITABLE, false, 0u);
            curOff = curOff + sz;
        }
        ctx.ptrSbParams = spvAllocId(&ctx);
        {
            u32 ops[3] = { ctx.ptrSbParams, SPV_SC_STORAGE_BUFFER, ctx.tyParamsStruct };
            spvEmitOp(&ctx.types, SPV_OP_TYPE_POINTER, ops, 3u);
        }
        ctx.varParams = spvAllocId(&ctx);
        {
            u32 ops[3] = { ctx.ptrSbParams, ctx.varParams, SPV_SC_STORAGE_BUFFER };
            spvEmitOp(&ctx.types, SPV_OP_VARIABLE, ops, 3u);
        }
        spvEmitName(&ctx.names, ctx.varParams, VexStr_fromC("_VexParams"));
        spvEmitDecorate(&ctx.decor, ctx.varParams, SPV_DEC_NON_WRITABLE, false, 0u);
        spvEmitDecorate(&ctx.decor, ctx.varParams, SPV_DEC_DESCRIPTOR_SET, true, 0u);
        spvEmitDecorate(&ctx.decor, ctx.varParams, SPV_DEC_BINDING, true, bindingIdx);
        bindingIdx = bindingIdx + 1u;
    }

    u32 maxLbl = 1u;
    for (u32 i = 0u; i < (*meth).instrCount; i++) {
        VexCompInstr ins = (*meth).instrs[i];
        if (ins.op == (u8) VEX_OP_LABEL || ins.op == (u8) VEX_OP_JMP || ins.op == (u8) VEX_OP_BR_IF_FALSE) {
            if ((u32) ins.dst + 1u > maxLbl) {
                maxLbl = (u32) ins.dst + 1u;
            }
        }
    }

    u32 *lblPos = (u32 *) VexCompilerArena_alloc(arena, (bytes) maxLbl * sizeof(u32));
    u32 *lblBlockId = (u32 *) VexCompilerArena_alloc(arena, (bytes) maxLbl * sizeof(u32));
    u8  *lblIsLoopHdr = (u8 *) VexCompilerArena_alloc(arena, (bytes) maxLbl);
    u32 *lblLoopMerge = (u32 *) VexCompilerArena_alloc(arena, (bytes) maxLbl * sizeof(u32));
    u32 *lblLoopContId = (u32 *) VexCompilerArena_alloc(arena, (bytes) maxLbl * sizeof(u32));
    for (u32 l = 0u; l < maxLbl; l++) {
        lblPos[l] = 0xFFFFFFFFu;
        lblBlockId[l] = spvAllocId(&ctx);
        lblIsLoopHdr[l] = 0u;
        lblLoopMerge[l] = 0xFFFFFFFFu;
        lblLoopContId[l] = 0u;
    }
    for (u32 i = 0u; i < (*meth).instrCount; i++) {
        if ((*meth).instrs[i].op == (u8) VEX_OP_LABEL) {
            lblPos[(*meth).instrs[i].dst] = i;
        }
    }
    for (u32 i = 0u; i < (*meth).instrCount; i++) {
        VexCompInstr ins = (*meth).instrs[i];
        if (ins.op == (u8) VEX_OP_JMP && lblPos[ins.dst] < i) {
            u32 hdr = ins.dst;
            lblIsLoopHdr[hdr] = 1u;
            if (lblLoopContId[hdr] == 0u) {
                lblLoopContId[hdr] = spvAllocId(&ctx);
            }
            for (u32 j = lblPos[hdr]; j < i; j++) {
                if ((*meth).instrs[j].op == (u8) VEX_OP_BR_IF_FALSE &&
                    lblPos[(*meth).instrs[j].dst] > i) {
                    lblLoopMerge[hdr] = (*meth).instrs[j].dst;
                    break;
                }
            }
        }
    }

    {
        u32 fnOps[4] = { ctx.tyVoid, fnId, 0u, ctx.tyFnVoid };
        spvEmitOp(&ctx.funcs, SPV_OP_FUNCTION, fnOps, 4u);
    }

    u32 entryBb = spvAllocId(&ctx);
    spvEmitOp(&ctx.funcs, SPV_OP_LABEL, &entryBb, 1u);

    for (u16 r = 0u; r < regCount; r++) {
        u8 rk = ctx.regKind[r];
        if (rk != (u8) VEX_SPV_VK_VOID && !spvIsBufKind(rk)) {
            u32 vid = spvAllocId(&ctx);
            u32 ops[3] = { spvPtrFnId(&ctx, rk), vid, SPV_SC_FUNCTION };
            spvEmitOp(&ctx.funcs, SPV_OP_VARIABLE, ops, 3u);
            ctx.regVarId[r] = vid;
        }
    }

    if (gidParamReg >= 0) {
        spvEmitGidLoad(&ctx, (u16) gidParamReg);
    }
    if (fragPosParamReg >= 0 && ctx.varFragCoord != 0u) {
        u32 loaded = spvAllocId(&ctx);
        u32 ops[3] = { ctx.tyVec4, loaded, ctx.varFragCoord };
        spvEmitOp(&ctx.funcs, SPV_OP_LOAD, ops, 3u);
        spvStoreReg(&ctx, (u16) fragPosParamReg, loaded, (u8) VEX_SPV_VK_VEC4);
    }
    for (u32 si = 0u; si < scalarParamCount; si++) {
        u32 idxConst = spvGetConst(&ctx, (u8) VEX_SPV_VK_I32, si);
        u32 ptrId = spvAllocId(&ctx);
        u32 acOps[4] = { spvPtrSbId(&ctx, scalarParamKinds[si]), ptrId, ctx.varParams, idxConst };
        spvEmitOp(&ctx.funcs, SPV_OP_ACCESS_CHAIN, acOps, 4u);
        u32 valId = spvAllocId(&ctx);
        u32 ldOps[3] = { spvTypeId(&ctx, scalarParamKinds[si]), valId, ptrId };
        spvEmitOp(&ctx.funcs, SPV_OP_LOAD, ldOps, 3u);
        spvStoreReg(&ctx, scalarParamRegs[si], valId, scalarParamKinds[si]);
    }

    bool blockTerminated = false;
    u32 activeLoopHdr = 0xFFFFFFFFu;

    for (u32 i = 0u; i < (*meth).instrCount; i++) {
        VexCompInstr ins = (*meth).instrs[i];
        u8 op = ins.op;

        if (op == (u8) VEX_OP_LABEL) {
            u32 lid = ins.dst;
            if (!blockTerminated) {
                spvEmitOp(&ctx.funcs, SPV_OP_BRANCH, &lblBlockId[lid], 1u);
            }
            spvEmitOp(&ctx.funcs, SPV_OP_LABEL, &lblBlockId[lid], 1u);
            blockTerminated = false;
            if (lblIsLoopHdr[lid]) {
                activeLoopHdr = lid;
            }
            continue;
        }

        if (blockTerminated) {
            continue;
        }

        switch (op) {
            case VEX_OP_NOP:
                break;

            case VEX_OP_CONST_I64: {
                u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : (u8) VEX_SPV_VK_I32;
                if (dk == (u8) VEX_SPV_VK_F32) {
                    f32 fv = (f32) ins.imm;
                    u32 bits = 0u;
                    memcpy(&bits, &fv, 4u);
                    spvStoreReg(&ctx, ins.dst, spvGetConst(&ctx, (u8) VEX_SPV_VK_F32, bits), (u8) VEX_SPV_VK_F32);
                } else {
                    u8 ck = (dk == (u8) VEX_SPV_VK_U32) ? (u8) VEX_SPV_VK_U32 : (u8) VEX_SPV_VK_I32;
                    u32 bits = (u32) (i32) ins.imm;
                    spvStoreReg(&ctx, ins.dst, spvGetConst(&ctx, ck, bits), ck);
                }
                break;
            }

            case VEX_OP_CONST_F64: {
                f64 dv = 0.0;
                memcpy(&dv, &ins.imm, 8u);
                f32 fv = (f32) dv;
                u32 bits = 0u;
                memcpy(&bits, &fv, 4u);
                spvStoreReg(&ctx, ins.dst, spvGetConst(&ctx, (u8) VEX_SPV_VK_F32, bits), (u8) VEX_SPV_VK_F32);
                break;
            }

            case VEX_OP_CONST_BOOL:
                spvStoreReg(&ctx, ins.dst, spvGetConst(&ctx, (u8) VEX_SPV_VK_BOOL, (ins.a != 0u || ins.imm != 0) ? 1u : 0u), (u8) VEX_SPV_VK_BOOL);
                break;

            case VEX_OP_MOV:
            case VEX_OP_CAST:
            case VEX_OP_BITCAST: {
                if (ins.dst < regCount && ins.a < regCount) {
                    if (spvIsBufKind(ctx.regKind[ins.a])) {
                        ctx.regBufVarId[ins.dst] = ctx.regBufVarId[ins.a];
                        ctx.regBufElemKind[ins.dst] = ctx.regBufElemKind[ins.a];
                    } else {
                        u8 dk = ctx.regKind[ins.dst];
                        u32 v = spvLoadReg(&ctx, ins.a, dk);
                        spvStoreReg(&ctx, ins.dst, v, dk);
                    }
                }
                break;
            }

            case VEX_OP_ADD:
            case VEX_OP_SUB:
            case VEX_OP_MUL:
            case VEX_OP_DIV:
            case VEX_OP_MOD: {
                u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : (u8) VEX_SPV_VK_I32;
                u32 lhs = spvLoadReg(&ctx, ins.a, dk);
                u32 rhs = spvLoadReg(&ctx, ins.b, dk);
                u32 spvOp = SPV_OP_IADD;
                bool isF = (dk == (u8) VEX_SPV_VK_F32 || dk == (u8) VEX_SPV_VK_VEC4);
                bool isU = (dk == (u8) VEX_SPV_VK_U32);
                if (op == (u8) VEX_OP_ADD) { spvOp = isF ? SPV_OP_FADD : SPV_OP_IADD; }
                else if (op == (u8) VEX_OP_SUB) { spvOp = isF ? SPV_OP_FSUB : SPV_OP_ISUB; }
                else if (op == (u8) VEX_OP_MUL) { spvOp = isF ? SPV_OP_FMUL : SPV_OP_IMUL; }
                else if (op == (u8) VEX_OP_DIV) { spvOp = isF ? SPV_OP_FDIV : (isU ? SPV_OP_UDIV : SPV_OP_SDIV); }
                else { spvOp = isF ? SPV_OP_FREM : (isU ? SPV_OP_UMOD : SPV_OP_SREM); }
                u32 res = spvAllocId(&ctx);
                u32 ops[4] = { spvTypeId(&ctx, dk), res, lhs, rhs };
                spvEmitOp(&ctx.funcs, spvOp, ops, 4u);
                spvStoreReg(&ctx, ins.dst, res, dk);
                break;
            }

            case VEX_OP_BAND:
            case VEX_OP_BOR:
            case VEX_OP_BXOR:
            case VEX_OP_SHL:
            case VEX_OP_SHR: {
                u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : (u8) VEX_SPV_VK_U32;
                if (dk != (u8) VEX_SPV_VK_I32 && dk != (u8) VEX_SPV_VK_U32) {
                    dk = (u8) VEX_SPV_VK_U32;
                }
                u32 lhs = spvLoadReg(&ctx, ins.a, dk);
                u32 rhs = spvLoadReg(&ctx, ins.b, dk);
                u32 spvOp = SPV_OP_BITWISE_AND;
                if (op == (u8) VEX_OP_BOR) { spvOp = SPV_OP_BITWISE_OR; }
                else if (op == (u8) VEX_OP_BXOR) { spvOp = SPV_OP_BITWISE_XOR; }
                else if (op == (u8) VEX_OP_SHL) { spvOp = SPV_OP_SHIFT_LEFT_LOGICAL; }
                else if (op == (u8) VEX_OP_SHR) {
                    spvOp = (dk == (u8) VEX_SPV_VK_U32) ? SPV_OP_SHIFT_RIGHT_LOGICAL : SPV_OP_SHIFT_RIGHT_ARITH;
                }
                u32 res = spvAllocId(&ctx);
                u32 ops[4] = { spvTypeId(&ctx, dk), res, lhs, rhs };
                spvEmitOp(&ctx.funcs, spvOp, ops, 4u);
                spvStoreReg(&ctx, ins.dst, res, dk);
                break;
            }

            case VEX_OP_AND:
            case VEX_OP_OR: {
                u32 lhs = spvLoadReg(&ctx, ins.a, (u8) VEX_SPV_VK_BOOL);
                u32 rhs = spvLoadReg(&ctx, ins.b, (u8) VEX_SPV_VK_BOOL);
                u32 res = spvAllocId(&ctx);
                u32 ops[4] = { ctx.tyBool, res, lhs, rhs };
                spvEmitOp(&ctx.funcs, op == (u8) VEX_OP_AND ? SPV_OP_LOGICAL_AND : SPV_OP_LOGICAL_OR, ops, 4u);
                spvStoreReg(&ctx, ins.dst, res, (u8) VEX_SPV_VK_BOOL);
                break;
            }

            case VEX_OP_NEG: {
                u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : (u8) VEX_SPV_VK_I32;
                u32 v = spvLoadReg(&ctx, ins.a, dk);
                u32 res = spvAllocId(&ctx);
                u32 ops[3] = { spvTypeId(&ctx, dk), res, v };
                bool isF = (dk == (u8) VEX_SPV_VK_F32 || dk == (u8) VEX_SPV_VK_VEC4);
                spvEmitOp(&ctx.funcs, isF ? SPV_OP_FNEGATE : SPV_OP_SNEGATE, ops, 3u);
                spvStoreReg(&ctx, ins.dst, res, dk);
                break;
            }

            case VEX_OP_NOT: {
                u32 v = spvLoadReg(&ctx, ins.a, (u8) VEX_SPV_VK_BOOL);
                u32 res = spvAllocId(&ctx);
                u32 ops[3] = { ctx.tyBool, res, v };
                spvEmitOp(&ctx.funcs, SPV_OP_LOGICAL_NOT, ops, 3u);
                spvStoreReg(&ctx, ins.dst, res, (u8) VEX_SPV_VK_BOOL);
                break;
            }

            case VEX_OP_BNOT: {
                u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : (u8) VEX_SPV_VK_U32;
                u32 v = spvLoadReg(&ctx, ins.a, dk);
                u32 res = spvAllocId(&ctx);
                u32 ops[3] = { spvTypeId(&ctx, dk), res, v };
                spvEmitOp(&ctx.funcs, SPV_OP_NOT, ops, 3u);
                spvStoreReg(&ctx, ins.dst, res, dk);
                break;
            }

            case VEX_OP_CMP_EQ:
            case VEX_OP_CMP_NEQ:
            case VEX_OP_CMP_LT:
            case VEX_OP_CMP_LTE:
            case VEX_OP_CMP_GT:
            case VEX_OP_CMP_GTE: {
                u8 ak = ins.a < regCount ? ctx.regKind[ins.a] : (u8) VEX_SPV_VK_I32;
                u8 bk = ins.b < regCount ? ctx.regKind[ins.b] : ak;
                u8 ck = ak;
                if (ak == (u8) VEX_SPV_VK_F32 || bk == (u8) VEX_SPV_VK_F32) {
                    ck = (u8) VEX_SPV_VK_F32;
                } else if (ak == (u8) VEX_SPV_VK_U32 || bk == (u8) VEX_SPV_VK_U32) {
                    ck = (u8) VEX_SPV_VK_U32;
                }
                u32 lhs = spvLoadReg(&ctx, ins.a, ck);
                u32 rhs = spvLoadReg(&ctx, ins.b, ck);
                u32 spvOp = SPV_OP_IEQUAL;
                if (ck == (u8) VEX_SPV_VK_F32) {
                    if (op == (u8) VEX_OP_CMP_EQ) { spvOp = SPV_OP_FORD_EQUAL; }
                    else if (op == (u8) VEX_OP_CMP_NEQ) { spvOp = SPV_OP_FORD_NOT_EQUAL; }
                    else if (op == (u8) VEX_OP_CMP_LT) { spvOp = SPV_OP_FORD_LESS_THAN; }
                    else if (op == (u8) VEX_OP_CMP_LTE) { spvOp = SPV_OP_FORD_LESS_EQUAL; }
                    else if (op == (u8) VEX_OP_CMP_GT) { spvOp = SPV_OP_FORD_GREATER_THAN; }
                    else { spvOp = SPV_OP_FORD_GREATER_EQUAL; }
                } else if (ck == (u8) VEX_SPV_VK_U32) {
                    if (op == (u8) VEX_OP_CMP_EQ) { spvOp = SPV_OP_IEQUAL; }
                    else if (op == (u8) VEX_OP_CMP_NEQ) { spvOp = SPV_OP_INOT_EQUAL; }
                    else if (op == (u8) VEX_OP_CMP_LT) { spvOp = SPV_OP_ULESS_THAN; }
                    else if (op == (u8) VEX_OP_CMP_LTE) { spvOp = SPV_OP_ULESS_THAN_EQUAL; }
                    else if (op == (u8) VEX_OP_CMP_GT) { spvOp = SPV_OP_UGREATER_THAN; }
                    else { spvOp = SPV_OP_UGREATER_THAN_EQUAL; }
                } else {
                    if (op == (u8) VEX_OP_CMP_EQ) { spvOp = SPV_OP_IEQUAL; }
                    else if (op == (u8) VEX_OP_CMP_NEQ) { spvOp = SPV_OP_INOT_EQUAL; }
                    else if (op == (u8) VEX_OP_CMP_LT) { spvOp = SPV_OP_SLESS_THAN; }
                    else if (op == (u8) VEX_OP_CMP_LTE) { spvOp = SPV_OP_SLESS_THAN_EQUAL; }
                    else if (op == (u8) VEX_OP_CMP_GT) { spvOp = SPV_OP_SGREATER_THAN; }
                    else { spvOp = SPV_OP_SGREATER_THAN_EQUAL; }
                }
                u32 res = spvAllocId(&ctx);
                u32 ops[4] = { ctx.tyBool, res, lhs, rhs };
                spvEmitOp(&ctx.funcs, spvOp, ops, 4u);
                spvStoreReg(&ctx, ins.dst, res, (u8) VEX_SPV_VK_BOOL);
                break;
            }

            case VEX_OP_SLICE_LEN: {
                if (ins.a < regCount && ctx.regBufVarId[ins.a] != 0u) {
                    u32 res = spvAllocId(&ctx);
                    u32 ops[4] = { ctx.tyU32, res, ctx.regBufVarId[ins.a], 0u };
                    spvEmitOp(&ctx.funcs, SPV_OP_ARRAY_LENGTH, ops, 4u);
                    spvStoreReg(&ctx, ins.dst, res, (u8) VEX_SPV_VK_U32);
                }
                break;
            }

            case VEX_OP_INDEX_GET: {
                if (ins.a < regCount && ctx.regBufVarId[ins.a] != 0u) {
                    u8 ek = ctx.regBufElemKind[ins.a];
                    u32 idxVal = spvLoadReg(&ctx, ins.b, (u8) VEX_SPV_VK_U32);
                    u32 ptrId = spvAllocId(&ctx);
                    u32 acOps[5] = { spvPtrSbId(&ctx, ek), ptrId, ctx.regBufVarId[ins.a], ctx.constI32Zero, idxVal };
                    spvEmitOp(&ctx.funcs, SPV_OP_ACCESS_CHAIN, acOps, 5u);
                    u32 valId = spvAllocId(&ctx);
                    u32 ldOps[3] = { spvTypeId(&ctx, ek), valId, ptrId };
                    spvEmitOp(&ctx.funcs, SPV_OP_LOAD, ldOps, 3u);
                    spvStoreReg(&ctx, ins.dst, valId, ek);
                }
                break;
            }

            case VEX_OP_INDEX_SET: {
                if (ins.dst < regCount && ctx.regBufVarId[ins.dst] != 0u) {
                    u8 ek = ctx.regBufElemKind[ins.dst];
                    u32 idxVal = spvLoadReg(&ctx, ins.a, (u8) VEX_SPV_VK_U32);
                    u32 valId = spvLoadReg(&ctx, ins.b, ek);
                    u32 ptrId = spvAllocId(&ctx);
                    u32 acOps[5] = { spvPtrSbId(&ctx, ek), ptrId, ctx.regBufVarId[ins.dst], ctx.constI32Zero, idxVal };
                    spvEmitOp(&ctx.funcs, SPV_OP_ACCESS_CHAIN, acOps, 5u);
                    u32 stOps[2] = { ptrId, valId };
                    spvEmitOp(&ctx.funcs, SPV_OP_STORE, stOps, 2u);
                }
                break;
            }

            case VEX_OP_ALLOC_OBJ: {
                if (ins.dst < regCount && ctx.regKind[ins.dst] == (u8) VEX_SPV_VK_VEC4) {
                    u32 z = ctx.constF32Zero;
                    u32 v = spvAllocId(&ctx);
                    u32 ops[6] = { ctx.tyVec4, v, z, z, z, z };
                    spvEmitOp(&ctx.funcs, SPV_OP_COMPOSITE_CONSTRUCT, ops, 6u);
                    spvStoreReg(&ctx, ins.dst, v, (u8) VEX_SPV_VK_VEC4);
                }
                break;
            }

            case VEX_OP_GET_FIELD: {
                if (ins.a < regCount && ctx.regKind[ins.a] == (u8) VEX_SPV_VK_VEC4) {
                    VexStr fldName = spvNameText(unit, ins.b);
                    u32 lane = 0u;
                    if (VexStr_equalsC(fldName, "y") || VexStr_equalsC(fldName, "g")) { lane = 1u; }
                    else if (VexStr_equalsC(fldName, "z") || VexStr_equalsC(fldName, "b")) { lane = 2u; }
                    else if (VexStr_equalsC(fldName, "w") || VexStr_equalsC(fldName, "a")) { lane = 3u; }
                    u32 vec = spvLoadReg(&ctx, ins.a, (u8) VEX_SPV_VK_VEC4);
                    u32 res = spvAllocId(&ctx);
                    u32 ops[4] = { ctx.tyF32, res, vec, lane };
                    spvEmitOp(&ctx.funcs, SPV_OP_COMPOSITE_EXTRACT, ops, 4u);
                    spvStoreReg(&ctx, ins.dst, res, (u8) VEX_SPV_VK_F32);
                }
                break;
            }

            case VEX_OP_SET_FIELD: {
                if (ins.dst < regCount && ctx.regKind[ins.dst] == (u8) VEX_SPV_VK_VEC4) {
                    VexStr fldName = spvNameText(unit, ins.a);
                    u32 lane = 0u;
                    if (VexStr_equalsC(fldName, "y") || VexStr_equalsC(fldName, "g")) { lane = 1u; }
                    else if (VexStr_equalsC(fldName, "z") || VexStr_equalsC(fldName, "b")) { lane = 2u; }
                    else if (VexStr_equalsC(fldName, "w") || VexStr_equalsC(fldName, "a")) { lane = 3u; }
                    u32 vec = spvLoadReg(&ctx, ins.dst, (u8) VEX_SPV_VK_VEC4);
                    u32 sc = spvLoadReg(&ctx, ins.b, (u8) VEX_SPV_VK_F32);
                    u32 res = spvAllocId(&ctx);
                    u32 ops[5] = { ctx.tyVec4, res, sc, vec, lane };
                    spvEmitOp(&ctx.funcs, SPV_OP_COMPOSITE_INSERT, ops, 5u);
                    spvStoreReg(&ctx, ins.dst, res, (u8) VEX_SPV_VK_VEC4);
                }
                break;
            }

            case VEX_OP_ARG:
                if (ins.dst < 8u) {
                    ctx.argRegs[ins.dst] = ins.a;
                    if ((u32) ins.dst + 1u > ctx.argCount) {
                        ctx.argCount = (u32) ins.dst + 1u;
                    }
                }
                break;

            case VEX_OP_CALL_BUILTIN:
            case VEX_OP_CALL_CLASS:
            case VEX_OP_CALL_LOCAL: {
                VexStr clsN = (op == (u8) VEX_OP_CALL_LOCAL) ? VexStr_fromC("") : spvNameText(unit, ins.a);
                VexStr fnN = (op == (u8) VEX_OP_CALL_LOCAL) ? spvNameText(unit, ins.a) : spvNameText(unit, ins.b);
                if (VexStr_equalsC(clsN, "Discrete") &&
                    (VexStr_equalsC(fnN, "globalId") || VexStr_equalsC(fnN, "threadId")) &&
                    stage == VEX_SPV_STAGE_COMPUTE) {
                    spvEmitGidLoad(&ctx, ins.dst);
                } else if ((VexStr_equalsC(fnN, "vec4") || VexStr_equalsC(fnN, "color")) && ctx.argCount >= 4u) {
                    u32 c0 = spvLoadReg(&ctx, (u16) ctx.argRegs[0], (u8) VEX_SPV_VK_F32);
                    u32 c1 = spvLoadReg(&ctx, (u16) ctx.argRegs[1], (u8) VEX_SPV_VK_F32);
                    u32 c2 = spvLoadReg(&ctx, (u16) ctx.argRegs[2], (u8) VEX_SPV_VK_F32);
                    u32 c3 = spvLoadReg(&ctx, (u16) ctx.argRegs[3], (u8) VEX_SPV_VK_F32);
                    u32 res = spvAllocId(&ctx);
                    u32 ops[6] = { ctx.tyVec4, res, c0, c1, c2, c3 };
                    spvEmitOp(&ctx.funcs, SPV_OP_COMPOSITE_CONSTRUCT, ops, 6u);
                    spvStoreReg(&ctx, ins.dst, res, (u8) VEX_SPV_VK_VEC4);
                } else {
                    u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : (u8) VEX_SPV_VK_F32;
                    if (dk == (u8) VEX_SPV_VK_VOID) {
                        dk = (u8) VEX_SPV_VK_F32;
                    }
                    u32 reqArgs = 0u;
                    u32 extOp = spvMatchGlslMath(fnN, dk, &reqArgs);
                    if (extOp != 0u && ctx.argCount >= reqArgs) {
                        u32 res = spvAllocId(&ctx);
                        u32 ops[7];
                        ops[0] = spvTypeId(&ctx, dk);
                        ops[1] = res;
                        ops[2] = ctx.glslExtId;
                        ops[3] = extOp;
                        for (u32 a = 0u; a < reqArgs; a++) {
                            ops[4u + a] = spvLoadReg(&ctx, (u16) ctx.argRegs[a], dk);
                        }
                        spvEmitOp(&ctx.funcs, SPV_OP_EXT_INST, ops, 4u + reqArgs);
                        spvStoreReg(&ctx, ins.dst, res, dk);
                    }
                }
                ctx.argCount = 0u;
                break;
            }

            case VEX_OP_BR_IF_FALSE: {
                u32 condId = spvLoadReg(&ctx, ins.a, (u8) VEX_SPV_VK_BOOL);
                u32 falseLbl = ins.dst;
                u32 trueBb = spvAllocId(&ctx);
                if (activeLoopHdr != 0xFFFFFFFFu && lblLoopMerge[activeLoopHdr] == falseLbl) {
                    u32 lmOps[3] = { lblBlockId[falseLbl], lblLoopContId[activeLoopHdr], 0u };
                    spvEmitOp(&ctx.funcs, SPV_OP_LOOP_MERGE, lmOps, 3u);
                    activeLoopHdr = 0xFFFFFFFFu;
                } else {
                    u32 mergeLbl = falseLbl;
                    if (lblPos[falseLbl] > 0u && lblPos[falseLbl] < (*meth).instrCount) {
                        VexCompInstr prevIns = (*meth).instrs[lblPos[falseLbl] - 1u];
                        if (prevIns.op == (u8) VEX_OP_JMP && lblPos[prevIns.dst] > lblPos[falseLbl]) {
                            mergeLbl = prevIns.dst;
                        }
                    }
                    u32 smOps[2] = { lblBlockId[mergeLbl], 0u };
                    spvEmitOp(&ctx.funcs, SPV_OP_SELECTION_MERGE, smOps, 2u);
                }
                u32 bcOps[3] = { condId, trueBb, lblBlockId[falseLbl] };
                spvEmitOp(&ctx.funcs, SPV_OP_BRANCH_CONDITIONAL, bcOps, 3u);
                spvEmitOp(&ctx.funcs, SPV_OP_LABEL, &trueBb, 1u);
                blockTerminated = false;
                break;
            }

            case VEX_OP_JMP: {
                u32 tgt = ins.dst;
                if (lblPos[tgt] < i && lblLoopContId[tgt] != 0u) {
                    spvEmitOp(&ctx.funcs, SPV_OP_BRANCH, &lblLoopContId[tgt], 1u);
                    spvEmitOp(&ctx.funcs, SPV_OP_LABEL, &lblLoopContId[tgt], 1u);
                    spvEmitOp(&ctx.funcs, SPV_OP_BRANCH, &lblBlockId[tgt], 1u);
                } else {
                    spvEmitOp(&ctx.funcs, SPV_OP_BRANCH, &lblBlockId[tgt], 1u);
                }
                blockTerminated = true;
                break;
            }

            case VEX_OP_RET: {
                if (stage == VEX_SPV_STAGE_FRAGMENT && ctx.varFragOut != 0u && ins.a < regCount) {
                    u32 outV = spvLoadReg(&ctx, ins.a, (u8) VEX_SPV_VK_VEC4);
                    u32 stOps[2] = { ctx.varFragOut, outV };
                    spvEmitOp(&ctx.funcs, SPV_OP_STORE, stOps, 2u);
                }
                spvEmitOp(&ctx.funcs, SPV_OP_RETURN, nullptr, 0u);
                blockTerminated = true;
                break;
            }

            default:
                break;
        }
    }

    if (!blockTerminated) {
        spvEmitOp(&ctx.funcs, SPV_OP_RETURN, nullptr, 0u);
    }
    spvEmitOp(&ctx.funcs, SPV_OP_FUNCTION_END, nullptr, 0u);

    bytes totalWords = 5u + ctx.caps.len + ctx.names.len + ctx.decor.len + ctx.types.len + ctx.funcs.len;
    u32 *outWords = (u32 *) VexCompilerArena_alloc(arena, totalWords * sizeof(u32));
    if (!outWords) {
        return false;
    }

    bytes wpos = 0u;
    outWords[wpos++] = SPV_MAGIC;
    outWords[wpos++] = SPV_VERSION_1_3;
    outWords[wpos++] = SPV_GENERATOR_VEX;
    outWords[wpos++] = ctx.nextId;
    outWords[wpos++] = 0u;

    if (ctx.caps.len > 0u) {
        memcpy(outWords + wpos, ctx.caps.words, ctx.caps.len * sizeof(u32));
        wpos = wpos + ctx.caps.len;
    }
    if (ctx.names.len > 0u) {
        memcpy(outWords + wpos, ctx.names.words, ctx.names.len * sizeof(u32));
        wpos = wpos + ctx.names.len;
    }
    if (ctx.decor.len > 0u) {
        memcpy(outWords + wpos, ctx.decor.words, ctx.decor.len * sizeof(u32));
        wpos = wpos + ctx.decor.len;
    }
    if (ctx.types.len > 0u) {
        memcpy(outWords + wpos, ctx.types.words, ctx.types.len * sizeof(u32));
        wpos = wpos + ctx.types.len;
    }
    if (ctx.funcs.len > 0u) {
        memcpy(outWords + wpos, ctx.funcs.words, ctx.funcs.len * sizeof(u32));
        wpos = wpos + ctx.funcs.len;
    }

    (*outMod).data = (u8 *) outWords;
    (*outMod).len = totalWords * sizeof(u32);
    return true;
}

static fn spvFindDiscreteLocalSize(readonly VexCompUnit *unit, u16 methIdx, u32 *lx, u32 *ly, u32 *lz)
{
    *lx = 64u;
    *ly = 1u;
    *lz = 1u;
    if (!unit) {
        return;
    }
    for (u32 a = 0u; a < (*unit).annotCount; a++) {
        readonly VexCompAnnotEntry *ae = &(*unit).annots[a];
        if ((*ae).targetKind == 2u && (*ae).targetIdx == methIdx &&
            VexStr_equalsC(spvNameText(unit, (*ae).nameIdx), "discrete")) {
            if ((*ae).argCount >= 1u) {
                VexStr s0 = spvNameText(unit, (*ae).argStrIdx[0]);
                if (s0.data && s0.len > 0u) {
                    u32 v = (u32) strtoul(s0.data, nullptr, 10);
                    if (v > 0u) { *lx = v; }
                }
            }
            if ((*ae).argCount >= 2u) {
                VexStr s1 = spvNameText(unit, (*ae).argStrIdx[1]);
                if (s1.data && s1.len > 0u) {
                    u32 v = (u32) strtoul(s1.data, nullptr, 10);
                    if (v > 0u) { *ly = v; }
                }
            }
            if ((*ae).argCount >= 3u) {
                VexStr s2 = spvNameText(unit, (*ae).argStrIdx[2]);
                if (s2.data && s2.len > 0u) {
                    u32 v = (u32) strtoul(s2.data, nullptr, 10);
                    if (v > 0u) { *lz = v; }
                }
            }
            break;
        }
    }
}

bool vex_spirv_emit_unit(VexCompilerArena *arena,
                         readonly VexCompUnit *unit,
                         VexStr methodName,
                         i32 stageOverride,
                         VexSpvModule *outMod,
                         VexStr *outMethodName)
{
    if (!arena || !unit || !outMod) {
        return false;
    }
    for (u32 m = 0u; m < (*unit).methodCount; m++) {
        readonly VexCompMethod *meth = &(*unit).methods[m];
        if (((*meth).flags & VEX_CFN_DISCRETE) == 0u) {
            continue;
        }
        VexStr mname = spvNameText(unit, (*meth).nameIdx);
        if (methodName.len > 0u && !VexStr_equals(mname, methodName)) {
            continue;
        }
        VexSpvStage stage = VEX_SPV_STAGE_COMPUTE;
        if (stageOverride >= 0) {
            stage = (VexSpvStage) stageOverride;
        } else {
            VexStr rty = spvNameText(unit, (*meth).retTypeIdx);
            if (!(*meth).retIsSlice && (VexStr_equalsC(rty, "vec4") || VexStr_equalsC(rty, "color"))) {
                stage = VEX_SPV_STAGE_FRAGMENT;
            }
        }
        u32 lx = 64u;
        u32 ly = 1u;
        u32 lz = 1u;
        spvFindDiscreteLocalSize(unit, (u16) m, &lx, &ly, &lz);
        if (outMethodName) {
            *outMethodName = mname;
        }
        return vex_spirv_emit_discrete_method(arena, unit, meth,
                                              VexStr_fromC("main"),
                                              stage, lx, ly, lz, outMod);
    }
    return false;
}
