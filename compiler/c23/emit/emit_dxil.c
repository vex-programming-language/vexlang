#include "emit/emit_dxil.h"
#include "emit/emit_air_metallib.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DXIL_BLOCK_MODULE          8u
#define DXIL_BLOCK_CONSTANTS       11u
#define DXIL_BLOCK_FUNCTION        12u
#define DXIL_BLOCK_IDENTIFICATION  13u
#define DXIL_BLOCK_VALUE_SYMTAB    14u
#define DXIL_BLOCK_METADATA        15u
#define DXIL_BLOCK_TYPE            17u

#define DXIL_TY_VOID               0u
#define DXIL_TY_I1                 1u
#define DXIL_TY_I8                 2u
#define DXIL_TY_I32                3u
#define DXIL_TY_I64                4u
#define DXIL_TY_F32                5u
#define DXIL_TY_PTR_I8             6u
#define DXIL_TY_HANDLE             7u
#define DXIL_TY_RESRET_I32         8u
#define DXIL_TY_RESRET_F32         9u
#define DXIL_TY_CBUFRET_I32        10u
#define DXIL_TY_CBUFRET_F32        11u
#define DXIL_TY_PTR_I1             12u
#define DXIL_TY_PTR_I32            13u
#define DXIL_TY_PTR_F32            14u
#define DXIL_TY_PTR_HANDLE         15u
#define DXIL_TY_FN_THREADID        16u
#define DXIL_TY_FN_CREATE_HANDLE   17u
#define DXIL_TY_FN_RAW_LD_I32      18u
#define DXIL_TY_FN_RAW_LD_F32      19u
#define DXIL_TY_FN_RAW_ST_I32      20u
#define DXIL_TY_FN_RAW_ST_F32      21u
#define DXIL_TY_FN_CBUF_I32        22u
#define DXIL_TY_FN_CBUF_F32        23u
#define DXIL_TY_FN_UNARY_F32       24u
#define DXIL_TY_FN_BINARY_F32      25u
#define DXIL_TY_FN_TERTIARY_F32    26u
#define DXIL_TY_FN_ENTRY           27u
#define DXIL_TY_PTR_FN_ENTRY       28u
#define DXIL_TY_METADATA           29u
#define DXIL_TY_COUNT              30u

#define DXIL_FN_THREADID           0u
#define DXIL_FN_CREATE_HANDLE      1u
#define DXIL_FN_RAW_LD_I32         2u
#define DXIL_FN_RAW_LD_F32         3u
#define DXIL_FN_RAW_ST_I32         4u
#define DXIL_FN_RAW_ST_F32         5u
#define DXIL_FN_CBUF_I32           6u
#define DXIL_FN_CBUF_F32           7u
#define DXIL_FN_UNARY_F32          8u
#define DXIL_FN_BINARY_F32         9u
#define DXIL_FN_TERTIARY_F32       10u
#define DXIL_INTR_COUNT            11u
#define DXIL_FN_ENTRY_ID           11u

#define DXIL_OP_CREATE_HANDLE      57u
#define DXIL_OP_CBUF_LOAD_LEGACY   59u
#define DXIL_OP_THREAD_ID          93u
#define DXIL_OP_RAW_BUF_LOAD       139u
#define DXIL_OP_RAW_BUF_STORE      140u
#define DXIL_OP_FABS               6u
#define DXIL_OP_COS                12u
#define DXIL_OP_SIN                13u
#define DXIL_OP_SQRT               24u
#define DXIL_OP_FLOOR              27u
#define DXIL_OP_CEIL               28u
#define DXIL_OP_FMAX               35u
#define DXIL_OP_FMIN               36u
#define DXIL_OP_FMA                46u

#define DXIL_CALL_CC_EXPLICIT_TY   0x8000ull

#define DXIL_VK_VOID               0u
#define DXIL_VK_I1                 1u
#define DXIL_VK_I8                 2u
#define DXIL_VK_I32                3u
#define DXIL_VK_U32                4u
#define DXIL_VK_F32                5u
#define DXIL_VK_BUF_I32            6u
#define DXIL_VK_BUF_U32            7u
#define DXIL_VK_BUF_F32            8u

static readonly string DXIL_INTR_NAMES[11] = {
    "dx.op.threadId.i32",
    "dx.op.createHandle",
    "dx.op.rawBufferLoad.i32",
    "dx.op.rawBufferLoad.f32",
    "dx.op.rawBufferStore.i32",
    "dx.op.rawBufferStore.f32",
    "dx.op.cbufferLoadLegacy.i32",
    "dx.op.cbufferLoadLegacy.f32",
    "dx.op.unary.f32",
    "dx.op.binary.f32",
    "dx.op.tertiary.f32"
};

static fn dxilWriteU16Le(u8 *dst, u16 v)
{
    dst[0] = (u8) (v & 0xFFu);
    dst[1] = (u8) ((v >> 8u) & 0xFFu);
}

static fn dxilWriteU32Le(u8 *dst, u32 v)
{
    dst[0] = (u8) (v & 0xFFu);
    dst[1] = (u8) ((v >> 8u) & 0xFFu);
    dst[2] = (u8) ((v >> 16u) & 0xFFu);
    dst[3] = (u8) ((v >> 24u) & 0xFFu);
}

static fn dxilWriteU64Le(u8 *dst, u64 v)
{
    dxilWriteU32Le(dst, (u32) (v & 0xFFFFFFFFull));
    dxilWriteU32Le(dst + 4u, (u32) ((v >> 32u) & 0xFFFFFFFFull));
}

static u64 dxilEncodeSignedVbr(i64 v)
{
    if (v >= 0) {
        return ((u64) v) << 1u;
    }
    return (((u64) (-v)) << 1u) | 1ull;
}

static fn dxilEmitStringRec(VexAirBitWriter *w, u32 code, VexStr s)
{
    u64 stackOps[128];
    u64 *ops = stackOps;
    if (s.len > 128u) {
        ops = (u64 *) VexCompilerArena_alloc((*w).arena, s.len * sizeof(u64));
        if (!ops) {
            return;
        }
    }
    for (bytes i = 0u; i < s.len; i++) {
        ops[i] = (u64) (u8) s.data[i];
    }
    VexAirBitWriter_emitUnabbrevRecord(w, code, ops, s.len);
}

static fn dxilEmitSymtabEntry(VexAirBitWriter *w, u32 valId, VexStr name)
{
    u64 ops[129];
    bytes n = name.len < 128u ? name.len : 128u;
    ops[0] = (u64) valId;
    for (bytes i = 0u; i < n; i++) {
        ops[1u + i] = (u64) (u8) name.data[i];
    }
    VexAirBitWriter_emitUnabbrevRecord(w, 1u, ops, 1u + n);
}

static VexStr dxilNameText(readonly VexCompUnit *unit, u16 idx)
{
    if (!unit || !(*unit).names || idx >= (*unit).nameCount) {
        return VexStr_fromC("");
    }
    return (*unit).names[idx].text;
}

static bool dxilIsBufKind(u8 k)
{
    return k == DXIL_VK_BUF_I32 || k == DXIL_VK_BUF_U32 || k == DXIL_VK_BUF_F32;
}

static u8 dxilBufElemKind(u8 k)
{
    if (k == DXIL_VK_BUF_F32) { return DXIL_VK_F32; }
    if (k == DXIL_VK_BUF_I32) { return DXIL_VK_I32; }
    return DXIL_VK_U32;
}

static u8 dxilClassifyType(VexStr tname, bool isSlice)
{
    if (isSlice) {
        if (VexStr_equalsC(tname, "f32") || VexStr_equalsC(tname, "f64") || VexStr_equalsC(tname, "float")) {
            return DXIL_VK_BUF_F32;
        }
        if (VexStr_equalsC(tname, "i32") || VexStr_equalsC(tname, "int")) {
            return DXIL_VK_BUF_I32;
        }
        return DXIL_VK_BUF_U32;
    }
    if (VexStr_equalsC(tname, "bool")) { return DXIL_VK_I1; }
    if (VexStr_equalsC(tname, "f32") || VexStr_equalsC(tname, "f64") || VexStr_equalsC(tname, "float")) {
        return DXIL_VK_F32;
    }
    if (VexStr_equalsC(tname, "i32") || VexStr_equalsC(tname, "int") || VexStr_equalsC(tname, "i64")) {
        return DXIL_VK_I32;
    }
    if (VexStr_equalsC(tname, "u32") || VexStr_equalsC(tname, "u64") || VexStr_equalsC(tname, "u16") || VexStr_equalsC(tname, "u8")) {
        return DXIL_VK_U32;
    }
    if (VexStr_equalsC(tname, "void") || tname.len == 0u) {
        return DXIL_VK_VOID;
    }
    return DXIL_VK_U32;
}

static u32 dxilTypeIdx(u8 k)
{
    if (k == DXIL_VK_I1)  { return DXIL_TY_I1; }
    if (k == DXIL_VK_I8)  { return DXIL_TY_I8; }
    if (k == DXIL_VK_F32) { return DXIL_TY_F32; }
    return DXIL_TY_I32;
}

static u32 dxilPtrTypeIdx(u8 k)
{
    if (k == DXIL_VK_I1)  { return DXIL_TY_PTR_I1; }
    if (k == DXIL_VK_F32) { return DXIL_TY_PTR_F32; }
    return DXIL_TY_PTR_I32;
}

static u32 dxilImmF64ToF32Bits(i64 imm)
{
    double dv = 0.0;
    memcpy(&dv, &imm, sizeof(double));
    float fv = (float) dv;
    u32 fb = 0u;
    memcpy(&fb, &fv, sizeof(u32));
    return fb;
}

static fn dxilPoolAddConst(VexDxilCtx *ctx, u8 kind, u64 bits)
{
    u8 normK = (kind == DXIL_VK_U32) ? DXIL_VK_I32 : kind;
    for (u32 i = 0u; i < (*ctx).constCount; i++) {
        if ((*ctx).consts[i].kind == normK && (*ctx).consts[i].bits == bits) {
            return;
        }
    }
    if ((*ctx).constCount >= (*ctx).constCap) {
        u32 next = (*ctx).constCap > 0u ? (*ctx).constCap * 2u : 64u;
        (*ctx).consts = (VexDxilConst *) VexCompilerArena_grow(
            (*ctx).arena, (*ctx).consts,
            (*ctx).constCap * sizeof(VexDxilConst),
            next * sizeof(VexDxilConst));
        (*ctx).constCap = next;
    }
    (*ctx).consts[(*ctx).constCount].kind = normK;
    (*ctx).consts[(*ctx).constCount].bits = bits;
    (*ctx).consts[(*ctx).constCount].valId = 0u;
    (*ctx).constCount = (*ctx).constCount + 1u;
}

static u32 dxilPoolFindConst(readonly VexDxilCtx *ctx, u8 kind, u64 bits)
{
    u8 normK = (kind == DXIL_VK_U32) ? DXIL_VK_I32 : kind;
    for (u32 i = 0u; i < (*ctx).constCount; i++) {
        if ((*ctx).consts[i].kind == normK && (*ctx).consts[i].bits == bits) {
            return (*ctx).consts[i].valId;
        }
    }
    return (*ctx).constCount > 0u ? (*ctx).consts[0].valId : 0u;
}

static u64 dxilRelVal(readonly VexDxilCtx *ctx, u32 valId)
{
    return (u64) ((*ctx).nextValId - valId);
}

static u32 dxilEmitCast(VexDxilCtx *ctx, u32 valId, u8 fromK, u8 toK)
{
    if (fromK == toK || (fromK == DXIL_VK_I32 && toK == DXIL_VK_U32) ||
        (fromK == DXIL_VK_U32 && toK == DXIL_VK_I32)) {
        return valId;
    }
    u64 castOp = 0ull;
    if (fromK == DXIL_VK_I32 && toK == DXIL_VK_F32) { castOp = 7ull; }
    else if (fromK == DXIL_VK_U32 && toK == DXIL_VK_F32) { castOp = 6ull; }
    else if (fromK == DXIL_VK_F32 && toK == DXIL_VK_I32) { castOp = 5ull; }
    else if (fromK == DXIL_VK_F32 && toK == DXIL_VK_U32) { castOp = 4ull; }
    else if (fromK == DXIL_VK_I1 && (toK == DXIL_VK_I32 || toK == DXIL_VK_U32)) { castOp = 1ull; }
    else if ((fromK == DXIL_VK_I32 || fromK == DXIL_VK_U32) && toK == DXIL_VK_I1) {
        u32 z = dxilPoolFindConst(ctx, DXIL_VK_I32, 0ull);
        u64 cmpOps[3] = { dxilRelVal(ctx, valId), dxilRelVal(ctx, z), 33ull };
        VexAirBitWriter_emitUnabbrevRecord((*ctx).w, 28u, cmpOps, 3u);
        u32 res = (*ctx).nextValId;
        (*ctx).nextValId = (*ctx).nextValId + 1u;
        return res;
    } else {
        return valId;
    }
    u64 ops[3] = { dxilRelVal(ctx, valId), (u64) dxilTypeIdx(toK), castOp };
    VexAirBitWriter_emitUnabbrevRecord((*ctx).w, 3u, ops, 3u);
    u32 res = (*ctx).nextValId;
    (*ctx).nextValId = (*ctx).nextValId + 1u;
    return res;
}

static u32 dxilLoadReg(VexDxilCtx *ctx, u16 reg, u8 wantK)
{
    if (reg >= (*(*ctx).meth).regCount || (*ctx).regAlloca[reg] == 0u) {
        return dxilPoolFindConst(ctx, wantK, 0ull);
    }
    u8 rk = (*ctx).regKind[reg];
    u64 ldOps[4] = { dxilRelVal(ctx, (*ctx).regAlloca[reg]), (u64) dxilTypeIdx(rk), 3ull, 0ull };
    VexAirBitWriter_emitUnabbrevRecord((*ctx).w, 20u, ldOps, 4u);
    u32 v = (*ctx).nextValId;
    (*ctx).nextValId = (*ctx).nextValId + 1u;
    return dxilEmitCast(ctx, v, rk, wantK);
}

static fn dxilStoreReg(VexDxilCtx *ctx, u16 reg, u32 valId, u8 valK)
{
    if (reg >= (*(*ctx).meth).regCount || (*ctx).regAlloca[reg] == 0u) {
        return;
    }
    u8 dk = (*ctx).regKind[reg];
    u32 cv = dxilEmitCast(ctx, valId, valK, dk);
    u64 stOps[4] = { dxilRelVal(ctx, (*ctx).regAlloca[reg]), dxilRelVal(ctx, cv), 3ull, 0ull };
    VexAirBitWriter_emitUnabbrevRecord((*ctx).w, 44u, stOps, 4u);
}

static fn dxilFindDiscreteLocalSize(readonly VexCompUnit *unit, u16 methIdx, u32 *lx, u32 *ly, u32 *lz)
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
            VexStr_equalsC(dxilNameText(unit, (*ae).nameIdx), "discrete")) {
            if ((*ae).argCount >= 1u) {
                VexStr s0 = dxilNameText(unit, (*ae).argStrIdx[0]);
                if (s0.data && s0.len > 0u) {
                    u32 v = (u32) strtoul(s0.data, nullptr, 10);
                    if (v > 0u) { *lx = v; }
                }
            }
            if ((*ae).argCount >= 2u) {
                VexStr s1 = dxilNameText(unit, (*ae).argStrIdx[1]);
                if (s1.data && s1.len > 0u) {
                    u32 v = (u32) strtoul(s1.data, nullptr, 10);
                    if (v > 0u) { *ly = v; }
                }
            }
            if ((*ae).argCount >= 3u) {
                VexStr s2 = dxilNameText(unit, (*ae).argStrIdx[2]);
                if (s2.data && s2.len > 0u) {
                    u32 v = (u32) strtoul(s2.data, nullptr, 10);
                    if (v > 0u) { *lz = v; }
                }
            }
            break;
        }
    }
}

static bool dxilPackContainer(VexCompilerArena *arena,
                              readonly u8 *bitcode,
                              bytes bitcodeLen,
                              VexDxilStage stage,
                              u32 uavCount,
                              bool hasCbv,
                              VexDxilContainer *outCont)
{
    u32 bcAligned = (u32) ((bitcodeLen + 3u) & ~3u);
    u32 sfiDataSize = 8u;

    u32 resCount = uavCount + (hasCbv ? 1u : 0u);
    u32 psvInfoSize = 36u;
    u32 psvDataSize = 4u + psvInfoSize + 4u + (resCount > 0u ? (4u + resCount * 24u) : 0u) + 8u + 4u;
    u32 dxilDataSize = 24u + bcAligned;

    u32 headerSize = 32u + 3u * 4u;
    u32 offSfi = headerSize;
    u32 offPsv = offSfi + 8u + sfiDataSize;
    u32 offDxil = offPsv + 8u + psvDataSize;
    u32 totalSize = offDxil + 8u + dxilDataSize;

    u8 *buf = (u8 *) VexCompilerArena_alloc(arena, totalSize);
    if (!buf) {
        return false;
    }
    memset(buf, 0, totalSize);

    buf[0] = (u8) 'D';
    buf[1] = (u8) 'X';
    buf[2] = (u8) 'B';
    buf[3] = (u8) 'C';
    for (u32 i = 0u; i < 16u; i++) {
        buf[4u + i] = 0x01u;
    }
    dxilWriteU16Le(buf + 20u, 1u);
    dxilWriteU16Le(buf + 22u, 0u);
    dxilWriteU32Le(buf + 24u, totalSize);
    dxilWriteU32Le(buf + 28u, 3u);
    dxilWriteU32Le(buf + 32u, offSfi);
    dxilWriteU32Le(buf + 36u, offPsv);
    dxilWriteU32Le(buf + 40u, offDxil);

    u8 *p = buf + offSfi;
    p[0] = (u8) 'S';
    p[1] = (u8) 'F';
    p[2] = (u8) 'I';
    p[3] = (u8) '0';
    dxilWriteU32Le(p + 4u, sfiDataSize);
    dxilWriteU64Le(p + 8u, 0ull);

    p = buf + offPsv;
    p[0] = (u8) 'P';
    p[1] = (u8) 'S';
    p[2] = (u8) 'V';
    p[3] = (u8) '0';
    dxilWriteU32Le(p + 4u, psvDataSize);
    u8 *psv = p + 8u;
    dxilWriteU32Le(psv + 0u, psvInfoSize);
    dxilWriteU32Le(psv + 24u, 0u);
    psv[28u] = (stage == VEX_DXIL_STAGE_COMPUTE) ? 5u : 1u;
    u32 psvCur = 4u + psvInfoSize;
    dxilWriteU32Le(psv + psvCur, resCount);
    psvCur = psvCur + 4u;
    if (resCount > 0u) {
        dxilWriteU32Le(psv + psvCur, 24u);
        psvCur = psvCur + 4u;
        for (u32 u = 0u; u < uavCount; u++) {
            dxilWriteU32Le(psv + psvCur + 0u, 5u);
            dxilWriteU32Le(psv + psvCur + 4u, 0u);
            dxilWriteU32Le(psv + psvCur + 8u, u);
            dxilWriteU32Le(psv + psvCur + 12u, u);
            dxilWriteU32Le(psv + psvCur + 16u, 11u);
            dxilWriteU32Le(psv + psvCur + 20u, 0u);
            psvCur = psvCur + 24u;
        }
        if (hasCbv) {
            dxilWriteU32Le(psv + psvCur + 0u, 1u);
            dxilWriteU32Le(psv + psvCur + 4u, 0u);
            dxilWriteU32Le(psv + psvCur + 8u, 0u);
            dxilWriteU32Le(psv + psvCur + 12u, 0u);
            dxilWriteU32Le(psv + psvCur + 16u, 13u);
            dxilWriteU32Le(psv + psvCur + 20u, 0u);
            psvCur = psvCur + 24u;
        }
    }
    dxilWriteU32Le(psv + psvCur, 4u);
    psvCur = psvCur + 8u;
    dxilWriteU32Le(psv + psvCur, 0u);

    p = buf + offDxil;
    p[0] = (u8) 'D';
    p[1] = (u8) 'X';
    p[2] = (u8) 'I';
    p[3] = (u8) 'L';
    dxilWriteU32Le(p + 4u, dxilDataSize);
    u8 *dh = p + 8u;
    u32 shaderKind = (stage == VEX_DXIL_STAGE_COMPUTE) ? 5u : 0u;
    u32 progVer = (shaderKind << 16u) | (6u << 4u) | 0u;
    dxilWriteU32Le(dh + 0u, progVer);
    dxilWriteU32Le(dh + 4u, dxilDataSize / 4u);
    dh[8u] = (u8) 'D';
    dh[9u] = (u8) 'X';
    dh[10u] = (u8) 'I';
    dh[11u] = (u8) 'L';
    dxilWriteU32Le(dh + 12u, 0x00000100u);
    dxilWriteU32Le(dh + 16u, 16u);
    dxilWriteU32Le(dh + 20u, (u32) bitcodeLen);
    memcpy(dh + 24u, bitcode, bitcodeLen);

    (*outCont).data = buf;
    (*outCont).len = totalSize;
    return true;
}

bool vex_dxil_emit_discrete_method(VexCompilerArena *arena,
                                   readonly VexCompUnit *unit,
                                   readonly VexCompMethod *meth,
                                   VexStr entryName,
                                   VexDxilStage stage,
                                   u32 localX,
                                   u32 localY,
                                   u32 localZ,
                                   VexDxilContainer *outCont)
{
    if (!arena || !unit || !meth || entryName.len == 0u || !outCont) {
        return false;
    }

    VexAirBitWriter w;
    if (!VexAirBitWriter_init(&w, arena)) {
        return false;
    }

    VexDxilCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.w = &w;
    ctx.arena = arena;
    ctx.unit = unit;
    ctx.meth = meth;

    u16 regCount = (*meth).regCount;
    ctx.regKind = (u8 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u));
    ctx.regAlloca = (u32 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u) * sizeof(u32));
    ctx.regHandleVal = (u32 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u) * sizeof(u32));
    ctx.regBufElem = (u8 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u));
    if (!ctx.regKind || !ctx.regAlloca || !ctx.regHandleVal || !ctx.regBufElem) {
        return false;
    }
    memset(ctx.regKind, 0, (bytes) (regCount + 1u));
    memset(ctx.regAlloca, 0, (bytes) (regCount + 1u) * sizeof(u32));
    memset(ctx.regHandleVal, 0, (bytes) (regCount + 1u) * sizeof(u32));
    memset(ctx.regBufElem, 0, (bytes) (regCount + 1u));

    for (u16 r = 0u; r < regCount; r++) {
        VexStr tname = dxilNameText(unit, (*meth).regTypes[r].typeIdx);
        bool isSlice = (*meth).regTypes[r].isSlice;
        if (r < (*meth).paramCount && (*meth).params[r].isSlice) {
            isSlice = true;
        }
        ctx.regKind[r] = dxilClassifyType(tname, isSlice);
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
                next = DXIL_VK_F32;
            } else if (op == (u8) VEX_OP_CONST_BOOL || op == (u8) VEX_OP_AND ||
                       op == (u8) VEX_OP_OR || op == (u8) VEX_OP_NOT ||
                       op == (u8) VEX_OP_CMP_EQ || op == (u8) VEX_OP_CMP_NEQ ||
                       op == (u8) VEX_OP_CMP_LT || op == (u8) VEX_OP_CMP_LTE ||
                       op == (u8) VEX_OP_CMP_GT || op == (u8) VEX_OP_CMP_GTE) {
                next = DXIL_VK_I1;
            } else if (op == (u8) VEX_OP_SLICE_LEN) {
                next = DXIL_VK_U32;
            } else if (op == (u8) VEX_OP_INDEX_GET && ins.a < regCount && dxilIsBufKind(ctx.regKind[ins.a])) {
                next = dxilBufElemKind(ctx.regKind[ins.a]);
            } else if (op == (u8) VEX_OP_ADD || op == (u8) VEX_OP_SUB ||
                       op == (u8) VEX_OP_MUL || op == (u8) VEX_OP_DIV) {
                if ((ins.a < regCount && ctx.regKind[ins.a] == DXIL_VK_F32) ||
                    (ins.b < regCount && ctx.regKind[ins.b] == DXIL_VK_F32)) {
                    next = DXIL_VK_F32;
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

    u32 uavRegs[16];
    u32 uavCount = 0u;
    u32 scalarParamRegs[16];
    u32 scalarParamCount = 0u;
    i32 gidParamReg = -1;
    for (u16 p = 0u; p < (*meth).paramCount && p < regCount; p++) {
        VexStr pname = dxilNameText(unit, (*meth).params[p].nameIdx);
        u8 pk = ctx.regKind[p];
        if (dxilIsBufKind(pk) && uavCount < 16u) {
            uavRegs[uavCount] = p;
            ctx.regBufElem[p] = dxilBufElemKind(pk);
            uavCount = uavCount + 1u;
        } else if (VexStr_equalsC(pname, "gid")) {
            gidParamReg = (i32) p;
        } else if (pk != DXIL_VK_VOID && scalarParamCount < 16u) {
            scalarParamRegs[scalarParamCount] = p;
            scalarParamCount = scalarParamCount + 1u;
        }
    }

    u32 maxLbl = 1u;
    for (u32 i = 0u; i < (*meth).instrCount; i++) {
        if ((*meth).instrs[i].op == (u8) VEX_OP_LABEL) {
            u32 lid = (u32) (*meth).instrs[i].dst;
            if (lid + 1u > maxLbl) { maxLbl = lid + 1u; }
        }
    }
    ctx.maxLabel = maxLbl;
    ctx.labelToBb = (u32 *) VexCompilerArena_alloc(arena, (bytes) maxLbl * sizeof(u32));
    if (!ctx.labelToBb) {
        return false;
    }
    memset(ctx.labelToBb, 0, (bytes) maxLbl * sizeof(u32));
    ctx.bbCount = 1u;
    for (u32 i = 0u; i < (*meth).instrCount; i++) {
        u8 op = (*meth).instrs[i].op;
        if (op == (u8) VEX_OP_LABEL) {
            ctx.labelToBb[(*meth).instrs[i].dst] = ctx.bbCount;
            ctx.bbCount = ctx.bbCount + 1u;
        } else if (op == (u8) VEX_OP_BR_IF_FALSE) {
            ctx.bbCount = ctx.bbCount + 1u;
        }
    }

    dxilPoolAddConst(&ctx, DXIL_VK_I1, 0ull);
    dxilPoolAddConst(&ctx, DXIL_VK_I1, 1ull);
    dxilPoolAddConst(&ctx, DXIL_VK_I8, 1ull);
    dxilPoolAddConst(&ctx, DXIL_VK_I8, 2ull);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, 0ull);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, 1ull);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, 4ull);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, 0xFFFFFFFFull);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_CREATE_HANDLE);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_CBUF_LOAD_LEGACY);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_THREAD_ID);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_RAW_BUF_LOAD);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_RAW_BUF_STORE);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_FABS);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_COS);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_SIN);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_SQRT);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_FLOOR);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_CEIL);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_FMAX);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_FMIN);
    dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_FMA);
    dxilPoolAddConst(&ctx, DXIL_VK_F32, 0ull);
    dxilPoolAddConst(&ctx, DXIL_VK_F32, 0x3F800000ull);
    for (u32 u = 0u; u < uavCount; u++) {
        dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) u);
    }
    for (u32 s = 0u; s < scalarParamCount; s++) {
        dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) s);
    }
    for (u32 i = 0u; i < (*meth).instrCount; i++) {
        VexCompInstr ins = (*meth).instrs[i];
        if (ins.op == (u8) VEX_OP_CONST_I64) {
            u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : DXIL_VK_I32;
            if (dk == DXIL_VK_F32) {
                float fv = (float) ins.imm;
                u32 fb = 0u;
                memcpy(&fb, &fv, sizeof(u32));
                dxilPoolAddConst(&ctx, DXIL_VK_F32, (u64) fb);
            } else {
                dxilPoolAddConst(&ctx, DXIL_VK_I32, (u64) (u32) ins.imm);
            }
        } else if (ins.op == (u8) VEX_OP_CONST_F64) {
            dxilPoolAddConst(&ctx, DXIL_VK_F32, (u64) dxilImmF64ToF32Bits(ins.imm));
        }
    }

    if (!VexAirBitWriter_enterSubblock(&w, DXIL_BLOCK_IDENTIFICATION, 4u)) {
        return false;
    }
    dxilEmitStringRec(&w, 1u, VexStr_fromC("vexlang-dxil 1.0 (zero-dxc)"));
    u64 epochOp[1] = { 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 2u, epochOp, 1u);
    if (!VexAirBitWriter_exitBlock(&w)) {
        return false;
    }

    if (!VexAirBitWriter_enterSubblock(&w, DXIL_BLOCK_MODULE, 4u)) {
        return false;
    }
    u64 verOp[1] = { 1ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 1u, verOp, 1u);
    dxilEmitStringRec(&w, 2u, VexStr_fromC("dxil-ms-dx"));
    dxilEmitStringRec(&w, 3u, VexStr_fromC("e-m:e-p:32:32-i1:32-i8:32-i16:32-i32:32-i64:64-f16:32-f32:32-f64:64-n8:16:32:64"));

    if (!VexAirBitWriter_enterSubblock(&w, DXIL_BLOCK_TYPE, 4u)) {
        return false;
    }
    u64 numTypes[1] = { (u64) DXIL_TY_COUNT };
    VexAirBitWriter_emitUnabbrevRecord(&w, 1u, numTypes, 1u);
    VexAirBitWriter_emitUnabbrevRecord(&w, 2u, nullptr, 0u);
    u64 int1[1] = { 1ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 7u, int1, 1u);
    u64 int8[1] = { 8ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 7u, int8, 1u);
    u64 int32[1] = { 32ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 7u, int32, 1u);
    u64 int64[1] = { 64ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 7u, int64, 1u);
    VexAirBitWriter_emitUnabbrevRecord(&w, 3u, nullptr, 0u);
    u64 ptrI8[2] = { (u64) DXIL_TY_I8, 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, ptrI8, 2u);

    dxilEmitStringRec(&w, 19u, VexStr_fromC("dx.types.Handle"));
    u64 stHandle[2] = { 0ull, (u64) DXIL_TY_PTR_I8 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 20u, stHandle, 2u);

    dxilEmitStringRec(&w, 19u, VexStr_fromC("dx.types.ResRet.i32"));
    u64 stResI32[6] = { 0ull, DXIL_TY_I32, DXIL_TY_I32, DXIL_TY_I32, DXIL_TY_I32, DXIL_TY_I32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 20u, stResI32, 6u);

    dxilEmitStringRec(&w, 19u, VexStr_fromC("dx.types.ResRet.f32"));
    u64 stResF32[6] = { 0ull, DXIL_TY_F32, DXIL_TY_F32, DXIL_TY_F32, DXIL_TY_F32, DXIL_TY_I32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 20u, stResF32, 6u);

    dxilEmitStringRec(&w, 19u, VexStr_fromC("dx.types.CBufRet.i32"));
    u64 stCbI32[5] = { 0ull, DXIL_TY_I32, DXIL_TY_I32, DXIL_TY_I32, DXIL_TY_I32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 20u, stCbI32, 5u);

    dxilEmitStringRec(&w, 19u, VexStr_fromC("dx.types.CBufRet.f32"));
    u64 stCbF32[5] = { 0ull, DXIL_TY_F32, DXIL_TY_F32, DXIL_TY_F32, DXIL_TY_F32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 20u, stCbF32, 5u);

    u64 ptrI1[2] = { DXIL_TY_I1, 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, ptrI1, 2u);
    u64 ptrI32[2] = { DXIL_TY_I32, 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, ptrI32, 2u);
    u64 ptrF32[2] = { DXIL_TY_F32, 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, ptrF32, 2u);
    u64 ptrHnd[2] = { DXIL_TY_HANDLE, 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, ptrHnd, 2u);

    u64 fnTid[4] = { 0ull, DXIL_TY_I32, DXIL_TY_I32, DXIL_TY_I32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnTid, 4u);
    u64 fnCh[7] = { 0ull, DXIL_TY_HANDLE, DXIL_TY_I32, DXIL_TY_I8, DXIL_TY_I32, DXIL_TY_I32, DXIL_TY_I1 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnCh, 7u);
    u64 fnRLI[8] = { 0ull, DXIL_TY_RESRET_I32, DXIL_TY_I32, DXIL_TY_HANDLE, DXIL_TY_I32, DXIL_TY_I32, DXIL_TY_I8, DXIL_TY_I32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnRLI, 8u);
    u64 fnRLF[8] = { 0ull, DXIL_TY_RESRET_F32, DXIL_TY_I32, DXIL_TY_HANDLE, DXIL_TY_I32, DXIL_TY_I32, DXIL_TY_I8, DXIL_TY_I32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnRLF, 8u);
    u64 fnRSI[12] = { 0ull, DXIL_TY_VOID, DXIL_TY_I32, DXIL_TY_HANDLE, DXIL_TY_I32, DXIL_TY_I32, DXIL_TY_I32, DXIL_TY_I32, DXIL_TY_I32, DXIL_TY_I32, DXIL_TY_I8, DXIL_TY_I32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnRSI, 12u);
    u64 fnRSF[12] = { 0ull, DXIL_TY_VOID, DXIL_TY_I32, DXIL_TY_HANDLE, DXIL_TY_I32, DXIL_TY_I32, DXIL_TY_F32, DXIL_TY_F32, DXIL_TY_F32, DXIL_TY_F32, DXIL_TY_I8, DXIL_TY_I32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnRSF, 12u);
    u64 fnCbI[5] = { 0ull, DXIL_TY_CBUFRET_I32, DXIL_TY_I32, DXIL_TY_HANDLE, DXIL_TY_I32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnCbI, 5u);
    u64 fnCbF[5] = { 0ull, DXIL_TY_CBUFRET_F32, DXIL_TY_I32, DXIL_TY_HANDLE, DXIL_TY_I32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnCbF, 5u);
    u64 fnUn[4] = { 0ull, DXIL_TY_F32, DXIL_TY_I32, DXIL_TY_F32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnUn, 4u);
    u64 fnBin[5] = { 0ull, DXIL_TY_F32, DXIL_TY_I32, DXIL_TY_F32, DXIL_TY_F32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnBin, 5u);
    u64 fnTer[6] = { 0ull, DXIL_TY_F32, DXIL_TY_I32, DXIL_TY_F32, DXIL_TY_F32, DXIL_TY_F32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnTer, 6u);
    u64 fnEnt[2] = { 0ull, DXIL_TY_VOID };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnEnt, 2u);
    u64 ptrEnt[2] = { DXIL_TY_FN_ENTRY, 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, ptrEnt, 2u);
    VexAirBitWriter_emitUnabbrevRecord(&w, 16u, nullptr, 0u);
    if (!VexAirBitWriter_exitBlock(&w)) {
        return false;
    }

    for (u32 k = 0u; k < DXIL_INTR_COUNT; k++) {
        u64 declOps[8] = { (u64) (DXIL_TY_FN_THREADID + k), 0ull, 1ull, 0ull, 0ull, 0ull, 0ull, 0ull };
        VexAirBitWriter_emitUnabbrevRecord(&w, 8u, declOps, 8u);
    }
    u64 entDecl[8] = { (u64) DXIL_TY_FN_ENTRY, 0ull, 0ull, 0ull, 0ull, 0ull, 0ull, 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, entDecl, 8u);

    if (!VexAirBitWriter_enterSubblock(&w, DXIL_BLOCK_VALUE_SYMTAB, 4u)) {
        return false;
    }
    for (u32 k = 0u; k < DXIL_INTR_COUNT; k++) {
        dxilEmitSymtabEntry(&w, k, VexStr_fromC(DXIL_INTR_NAMES[k]));
    }
    dxilEmitSymtabEntry(&w, DXIL_FN_ENTRY_ID, entryName);
    if (!VexAirBitWriter_exitBlock(&w)) {
        return false;
    }

    if (!VexAirBitWriter_enterSubblock(&w, DXIL_BLOCK_FUNCTION, 4u)) {
        return false;
    }
    u64 numBlocks[1] = { (u64) ctx.bbCount };
    VexAirBitWriter_emitUnabbrevRecord(&w, 1u, numBlocks, 1u);
    ctx.nextValId = DXIL_INTR_COUNT + 1u;

    if (!VexAirBitWriter_enterSubblock(&w, DXIL_BLOCK_CONSTANTS, 4u)) {
        return false;
    }
    u32 curTy = 0xFFFFFFFFu;
    for (u32 ci = 0u; ci < ctx.constCount; ci++) {
        u8 ck = ctx.consts[ci].kind;
        u32 tyIdx = dxilTypeIdx(ck);
        if (tyIdx != curTy) {
            u64 setTy[1] = { (u64) tyIdx };
            VexAirBitWriter_emitUnabbrevRecord(&w, 1u, setTy, 1u);
            curTy = tyIdx;
        }
        if (ck == DXIL_VK_F32) {
            u64 fop[1] = { ctx.consts[ci].bits & 0xFFFFFFFFull };
            VexAirBitWriter_emitUnabbrevRecord(&w, 6u, fop, 1u);
        } else {
            u64 iop[1] = { dxilEncodeSignedVbr((i64) ctx.consts[ci].bits) };
            VexAirBitWriter_emitUnabbrevRecord(&w, 4u, iop, 1u);
        }
        ctx.consts[ci].valId = ctx.nextValId;
        ctx.nextValId = ctx.nextValId + 1u;
    }
    if (!VexAirBitWriter_exitBlock(&w)) {
        return false;
    }

    u32 cI32Zero = dxilPoolFindConst(&ctx, DXIL_VK_I32, 0ull);
    u32 cI32One = dxilPoolFindConst(&ctx, DXIL_VK_I32, 1ull);
    u32 cI32Four = dxilPoolFindConst(&ctx, DXIL_VK_I32, 4ull);
    u32 cI1False = dxilPoolFindConst(&ctx, DXIL_VK_I1, 0ull);
    u32 cI8One = dxilPoolFindConst(&ctx, DXIL_VK_I8, 1ull);
    u32 cI8Two = dxilPoolFindConst(&ctx, DXIL_VK_I8, 2ull);
    u32 cF32Zero = dxilPoolFindConst(&ctx, DXIL_VK_F32, 0ull);

    for (u16 r = 0u; r < regCount; r++) {
        u8 rk = ctx.regKind[r];
        if (rk == DXIL_VK_VOID || dxilIsBufKind(rk)) {
            continue;
        }
        u64 allocaOps[4] = { (u64) dxilPtrTypeIdx(rk), (u64) DXIL_TY_I32, (u64) cI32One, 3ull };
        VexAirBitWriter_emitUnabbrevRecord(&w, 19u, allocaOps, 4u);
        ctx.regAlloca[r] = ctx.nextValId;
        ctx.nextValId = ctx.nextValId + 1u;
    }

    u32 cOpCreateHnd = dxilPoolFindConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_CREATE_HANDLE);
    for (u32 u = 0u; u < uavCount; u++) {
        u32 uIdxC = dxilPoolFindConst(&ctx, DXIL_VK_I32, (u64) u);
        u64 chOps[9] = {
            0ull, DXIL_CALL_CC_EXPLICIT_TY, (u64) DXIL_TY_FN_CREATE_HANDLE,
            dxilRelVal(&ctx, DXIL_FN_CREATE_HANDLE),
            dxilRelVal(&ctx, cOpCreateHnd),
            dxilRelVal(&ctx, cI8One),
            dxilRelVal(&ctx, uIdxC),
            dxilRelVal(&ctx, uIdxC),
            dxilRelVal(&ctx, cI1False)
        };
        VexAirBitWriter_emitUnabbrevRecord(&w, 34u, chOps, 9u);
        ctx.regHandleVal[uavRegs[u]] = ctx.nextValId;
        ctx.nextValId = ctx.nextValId + 1u;
    }

    if (scalarParamCount > 0u) {
        u64 cbHndOps[9] = {
            0ull, DXIL_CALL_CC_EXPLICIT_TY, (u64) DXIL_TY_FN_CREATE_HANDLE,
            dxilRelVal(&ctx, DXIL_FN_CREATE_HANDLE),
            dxilRelVal(&ctx, cOpCreateHnd),
            dxilRelVal(&ctx, cI8Two),
            dxilRelVal(&ctx, cI32Zero),
            dxilRelVal(&ctx, cI32Zero),
            dxilRelVal(&ctx, cI1False)
        };
        VexAirBitWriter_emitUnabbrevRecord(&w, 34u, cbHndOps, 9u);
        u32 cbHandle = ctx.nextValId;
        ctx.nextValId = ctx.nextValId + 1u;

        u32 cOpCbuf = dxilPoolFindConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_CBUF_LOAD_LEGACY);
        for (u32 si = 0u; si < scalarParamCount; si++) {
            u16 preg = (u16) scalarParamRegs[si];
            u8 pk = ctx.regKind[preg];
            u32 rowC = dxilPoolFindConst(&ctx, DXIL_VK_I32, (u64) si);
            u32 fty = (pk == DXIL_VK_F32) ? DXIL_TY_FN_CBUF_F32 : DXIL_TY_FN_CBUF_I32;
            u32 fid = (pk == DXIL_VK_F32) ? DXIL_FN_CBUF_F32 : DXIL_FN_CBUF_I32;
            u64 ldCbOps[7] = {
                0ull, DXIL_CALL_CC_EXPLICIT_TY, (u64) fty,
                dxilRelVal(&ctx, fid),
                dxilRelVal(&ctx, cOpCbuf),
                dxilRelVal(&ctx, cbHandle),
                dxilRelVal(&ctx, rowC)
            };
            VexAirBitWriter_emitUnabbrevRecord(&w, 34u, ldCbOps, 7u);
            u32 retAgg = ctx.nextValId;
            ctx.nextValId = ctx.nextValId + 1u;
            u64 evOps[2] = { dxilRelVal(&ctx, retAgg), 0ull };
            VexAirBitWriter_emitUnabbrevRecord(&w, 26u, evOps, 2u);
            u32 elem0 = ctx.nextValId;
            ctx.nextValId = ctx.nextValId + 1u;
            dxilStoreReg(&ctx, preg, elem0, pk == DXIL_VK_F32 ? DXIL_VK_F32 : DXIL_VK_I32);
        }
    }

    if (gidParamReg >= 0) {
        u32 cOpTid = dxilPoolFindConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_THREAD_ID);
        u64 tidOps[6] = {
            0ull, DXIL_CALL_CC_EXPLICIT_TY, (u64) DXIL_TY_FN_THREADID,
            dxilRelVal(&ctx, DXIL_FN_THREADID),
            dxilRelVal(&ctx, cOpTid),
            dxilRelVal(&ctx, cI32Zero)
        };
        VexAirBitWriter_emitUnabbrevRecord(&w, 34u, tidOps, 6u);
        u32 gidVal = ctx.nextValId;
        ctx.nextValId = ctx.nextValId + 1u;
        dxilStoreReg(&ctx, (u16) gidParamReg, gidVal, DXIL_VK_U32);
    }

    u32 curBb = 0u;
    bool blockTerm = false;
    for (u32 i = 0u; i < (*meth).instrCount; i++) {
        VexCompInstr ins = (*meth).instrs[i];
        u8 op = ins.op;
        if (op == (u8) VEX_OP_LABEL) {
            u32 targetBb = ins.dst < ctx.maxLabel ? ctx.labelToBb[ins.dst] : 0u;
            if (!blockTerm) {
                u64 brOps[1] = { (u64) targetBb };
                VexAirBitWriter_emitUnabbrevRecord(&w, 11u, brOps, 1u);
            }
            curBb = targetBb;
            blockTerm = false;
            continue;
        }
        if (blockTerm) {
            continue;
        }
        if (op == (u8) VEX_OP_CONST_I64) {
            u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : DXIL_VK_I32;
            if (dk == DXIL_VK_F32) {
                float fv = (float) ins.imm;
                u32 fb = 0u;
                memcpy(&fb, &fv, sizeof(u32));
                dxilStoreReg(&ctx, ins.dst, dxilPoolFindConst(&ctx, DXIL_VK_F32, (u64) fb), DXIL_VK_F32);
            } else {
                dxilStoreReg(&ctx, ins.dst, dxilPoolFindConst(&ctx, DXIL_VK_I32, (u64) (u32) ins.imm), DXIL_VK_I32);
            }
        } else if (op == (u8) VEX_OP_CONST_F64) {
            u32 fb = dxilImmF64ToF32Bits(ins.imm);
            dxilStoreReg(&ctx, ins.dst, dxilPoolFindConst(&ctx, DXIL_VK_F32, (u64) fb), DXIL_VK_F32);
        } else if (op == (u8) VEX_OP_CONST_BOOL) {
            dxilStoreReg(&ctx, ins.dst, dxilPoolFindConst(&ctx, DXIL_VK_I1, (ins.a != 0u || ins.imm != 0) ? 1ull : 0ull), DXIL_VK_I1);
        } else if (op == (u8) VEX_OP_MOV || op == (u8) VEX_OP_CAST) {
            if (ins.dst < regCount && ins.a < regCount) {
                if (dxilIsBufKind(ctx.regKind[ins.a])) {
                    ctx.regHandleVal[ins.dst] = ctx.regHandleVal[ins.a];
                    ctx.regBufElem[ins.dst] = ctx.regBufElem[ins.a];
                } else {
                    u8 dk = ctx.regKind[ins.dst];
                    u32 v = dxilLoadReg(&ctx, ins.a, dk);
                    dxilStoreReg(&ctx, ins.dst, v, dk);
                }
            }
        } else if (op == (u8) VEX_OP_ADD || op == (u8) VEX_OP_SUB ||
                   op == (u8) VEX_OP_MUL || op == (u8) VEX_OP_DIV ||
                   op == (u8) VEX_OP_MOD || op == (u8) VEX_OP_BAND ||
                   op == (u8) VEX_OP_BOR || op == (u8) VEX_OP_BXOR ||
                   op == (u8) VEX_OP_SHL || op == (u8) VEX_OP_SHR) {
            u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : DXIL_VK_I32;
            u32 lhs = dxilLoadReg(&ctx, ins.a, dk);
            u32 rhs = dxilLoadReg(&ctx, ins.b, dk);
            bool isF = (dk == DXIL_VK_F32);
            bool isU = (dk == DXIL_VK_U32);
            u64 binCode = 0ull;
            if (op == (u8) VEX_OP_ADD) { binCode = 0ull; }
            else if (op == (u8) VEX_OP_SUB) { binCode = 1ull; }
            else if (op == (u8) VEX_OP_MUL) { binCode = 2ull; }
            else if (op == (u8) VEX_OP_DIV) { binCode = isF ? 4ull : (isU ? 3ull : 4ull); }
            else if (op == (u8) VEX_OP_MOD) { binCode = isU ? 5ull : 6ull; }
            else if (op == (u8) VEX_OP_SHL) { binCode = 7ull; }
            else if (op == (u8) VEX_OP_SHR) { binCode = isU ? 8ull : 9ull; }
            else if (op == (u8) VEX_OP_BAND) { binCode = 10ull; }
            else if (op == (u8) VEX_OP_BOR) { binCode = 11ull; }
            else { binCode = 12ull; }
            u64 binOps[3] = { dxilRelVal(&ctx, lhs), dxilRelVal(&ctx, rhs), binCode };
            VexAirBitWriter_emitUnabbrevRecord(&w, 2u, binOps, 3u);
            u32 res = ctx.nextValId;
            ctx.nextValId = ctx.nextValId + 1u;
            dxilStoreReg(&ctx, ins.dst, res, dk);
        } else if (op == (u8) VEX_OP_NEG) {
            u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : DXIL_VK_F32;
            u32 v = dxilLoadReg(&ctx, ins.a, dk);
            u32 z = (dk == DXIL_VK_F32) ? cF32Zero : cI32Zero;
            u64 subOps[3] = { dxilRelVal(&ctx, z), dxilRelVal(&ctx, v), 1ull };
            VexAirBitWriter_emitUnabbrevRecord(&w, 2u, subOps, 3u);
            u32 res = ctx.nextValId;
            ctx.nextValId = ctx.nextValId + 1u;
            dxilStoreReg(&ctx, ins.dst, res, dk);
        } else if (op == (u8) VEX_OP_NOT || op == (u8) VEX_OP_BNOT) {
            u8 dk = (op == (u8) VEX_OP_NOT) ? DXIL_VK_I1 : DXIL_VK_I32;
            u32 v = dxilLoadReg(&ctx, ins.a, dk);
            u32 mask = dxilPoolFindConst(&ctx, dk, dk == DXIL_VK_I1 ? 1ull : 0xFFFFFFFFull);
            u64 xorOps[3] = { dxilRelVal(&ctx, v), dxilRelVal(&ctx, mask), 12ull };
            VexAirBitWriter_emitUnabbrevRecord(&w, 2u, xorOps, 3u);
            u32 res = ctx.nextValId;
            ctx.nextValId = ctx.nextValId + 1u;
            dxilStoreReg(&ctx, ins.dst, res, dk);
        } else if (op == (u8) VEX_OP_AND || op == (u8) VEX_OP_OR) {
            u32 lhs = dxilLoadReg(&ctx, ins.a, DXIL_VK_I1);
            u32 rhs = dxilLoadReg(&ctx, ins.b, DXIL_VK_I1);
            u64 binOps[3] = { dxilRelVal(&ctx, lhs), dxilRelVal(&ctx, rhs), op == (u8) VEX_OP_AND ? 10ull : 11ull };
            VexAirBitWriter_emitUnabbrevRecord(&w, 2u, binOps, 3u);
            u32 res = ctx.nextValId;
            ctx.nextValId = ctx.nextValId + 1u;
            dxilStoreReg(&ctx, ins.dst, res, DXIL_VK_I1);
        } else if (op == (u8) VEX_OP_CMP_EQ || op == (u8) VEX_OP_CMP_NEQ ||
                   op == (u8) VEX_OP_CMP_LT || op == (u8) VEX_OP_CMP_LTE ||
                   op == (u8) VEX_OP_CMP_GT || op == (u8) VEX_OP_CMP_GTE) {
            u8 ak = ins.a < regCount ? ctx.regKind[ins.a] : DXIL_VK_I32;
            u8 bk = ins.b < regCount ? ctx.regKind[ins.b] : ak;
            u8 ck = (ak == DXIL_VK_F32 || bk == DXIL_VK_F32) ? DXIL_VK_F32 : ak;
            u32 lhs = dxilLoadReg(&ctx, ins.a, ck);
            u32 rhs = dxilLoadReg(&ctx, ins.b, ck);
            bool isF = (ck == DXIL_VK_F32);
            bool isU = (ck == DXIL_VK_U32);
            u64 pred = 32ull;
            if (isF) {
                if (op == (u8) VEX_OP_CMP_EQ) { pred = 1ull; }
                else if (op == (u8) VEX_OP_CMP_GT) { pred = 2ull; }
                else if (op == (u8) VEX_OP_CMP_GTE) { pred = 3ull; }
                else if (op == (u8) VEX_OP_CMP_LT) { pred = 4ull; }
                else if (op == (u8) VEX_OP_CMP_LTE) { pred = 5ull; }
                else { pred = 6ull; }
            } else {
                if (op == (u8) VEX_OP_CMP_EQ) { pred = 32ull; }
                else if (op == (u8) VEX_OP_CMP_NEQ) { pred = 33ull; }
                else if (op == (u8) VEX_OP_CMP_GT) { pred = isU ? 34ull : 38ull; }
                else if (op == (u8) VEX_OP_CMP_GTE) { pred = isU ? 35ull : 39ull; }
                else if (op == (u8) VEX_OP_CMP_LT) { pred = isU ? 36ull : 40ull; }
                else { pred = isU ? 37ull : 41ull; }
            }
            u64 cmpOps[3] = { dxilRelVal(&ctx, lhs), dxilRelVal(&ctx, rhs), pred };
            VexAirBitWriter_emitUnabbrevRecord(&w, 28u, cmpOps, 3u);
            u32 res = ctx.nextValId;
            ctx.nextValId = ctx.nextValId + 1u;
            dxilStoreReg(&ctx, ins.dst, res, DXIL_VK_I1);
        } else if (op == (u8) VEX_OP_INDEX_GET) {
            if (ins.a < regCount && ctx.regHandleVal[ins.a] != 0u) {
                u8 ek = ctx.regBufElem[ins.a];
                u32 idx = dxilLoadReg(&ctx, ins.b, DXIL_VK_I32);
                u64 mulOps[3] = { dxilRelVal(&ctx, idx), dxilRelVal(&ctx, cI32Four), 2ull };
                VexAirBitWriter_emitUnabbrevRecord(&w, 2u, mulOps, 3u);
                u32 byteOff = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                u32 cOpLd = dxilPoolFindConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_RAW_BUF_LOAD);
                u32 fty = (ek == DXIL_VK_F32) ? DXIL_TY_FN_RAW_LD_F32 : DXIL_TY_FN_RAW_LD_I32;
                u32 fid = (ek == DXIL_VK_F32) ? DXIL_FN_RAW_LD_F32 : DXIL_FN_RAW_LD_I32;
                u64 ldOps[10] = {
                    0ull, DXIL_CALL_CC_EXPLICIT_TY, (u64) fty,
                    dxilRelVal(&ctx, fid),
                    dxilRelVal(&ctx, cOpLd),
                    dxilRelVal(&ctx, ctx.regHandleVal[ins.a]),
                    dxilRelVal(&ctx, byteOff),
                    dxilRelVal(&ctx, cI32Zero),
                    dxilRelVal(&ctx, cI8One),
                    dxilRelVal(&ctx, cI32Four)
                };
                VexAirBitWriter_emitUnabbrevRecord(&w, 34u, ldOps, 10u);
                u32 resAgg = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                u64 evOps[2] = { dxilRelVal(&ctx, resAgg), 0ull };
                VexAirBitWriter_emitUnabbrevRecord(&w, 26u, evOps, 2u);
                u32 lane0 = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                dxilStoreReg(&ctx, ins.dst, lane0, ek);
            }
        } else if (op == (u8) VEX_OP_INDEX_SET) {
            if (ins.dst < regCount && ctx.regHandleVal[ins.dst] != 0u) {
                u8 ek = ctx.regBufElem[ins.dst];
                u32 idx = dxilLoadReg(&ctx, ins.a, DXIL_VK_I32);
                u32 val = dxilLoadReg(&ctx, ins.b, ek);
                u64 mulOps[3] = { dxilRelVal(&ctx, idx), dxilRelVal(&ctx, cI32Four), 2ull };
                VexAirBitWriter_emitUnabbrevRecord(&w, 2u, mulOps, 3u);
                u32 byteOff = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                u32 cOpSt = dxilPoolFindConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_RAW_BUF_STORE);
                u32 fty = (ek == DXIL_VK_F32) ? DXIL_TY_FN_RAW_ST_F32 : DXIL_TY_FN_RAW_ST_I32;
                u32 fid = (ek == DXIL_VK_F32) ? DXIL_FN_RAW_ST_F32 : DXIL_FN_RAW_ST_I32;
                u32 padV = (ek == DXIL_VK_F32) ? cF32Zero : cI32Zero;
                u64 stOps[14] = {
                    0ull, DXIL_CALL_CC_EXPLICIT_TY, (u64) fty,
                    dxilRelVal(&ctx, fid),
                    dxilRelVal(&ctx, cOpSt),
                    dxilRelVal(&ctx, ctx.regHandleVal[ins.dst]),
                    dxilRelVal(&ctx, byteOff),
                    dxilRelVal(&ctx, cI32Zero),
                    dxilRelVal(&ctx, val),
                    dxilRelVal(&ctx, padV),
                    dxilRelVal(&ctx, padV),
                    dxilRelVal(&ctx, padV),
                    dxilRelVal(&ctx, cI8One),
                    dxilRelVal(&ctx, cI32Four)
                };
                VexAirBitWriter_emitUnabbrevRecord(&w, 34u, stOps, 14u);
            }
        } else if (op == (u8) VEX_OP_ARG) {
            if (ctx.argCount < 8u) {
                ctx.argRegs[ctx.argCount] = (u32) ins.a;
                ctx.argCount = ctx.argCount + 1u;
            }
        } else if (op == (u8) VEX_OP_CALL_CLASS || op == (u8) VEX_OP_CALL_BUILTIN) {
            VexStr clsN = dxilNameText(unit, ins.a);
            VexStr mthN = dxilNameText(unit, ins.b);
            if (VexStr_equalsC(clsN, "Discrete") &&
                (VexStr_equalsC(mthN, "globalId") || VexStr_equalsC(mthN, "threadId"))) {
                u32 cOpTid = dxilPoolFindConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_THREAD_ID);
                u64 tidOps[6] = {
                    0ull, DXIL_CALL_CC_EXPLICIT_TY, (u64) DXIL_TY_FN_THREADID,
                    dxilRelVal(&ctx, DXIL_FN_THREADID),
                    dxilRelVal(&ctx, cOpTid),
                    dxilRelVal(&ctx, cI32Zero)
                };
                VexAirBitWriter_emitUnabbrevRecord(&w, 34u, tidOps, 6u);
                u32 gidVal = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                dxilStoreReg(&ctx, ins.dst, gidVal, DXIL_VK_U32);
            } else if (ctx.argCount >= 1u) {
                u32 unOp = 0u;
                if (VexStr_equalsC(mthN, "sin")) { unOp = DXIL_OP_SIN; }
                else if (VexStr_equalsC(mthN, "cos")) { unOp = DXIL_OP_COS; }
                else if (VexStr_equalsC(mthN, "sqrt")) { unOp = DXIL_OP_SQRT; }
                else if (VexStr_equalsC(mthN, "abs")) { unOp = DXIL_OP_FABS; }
                else if (VexStr_equalsC(mthN, "floor")) { unOp = DXIL_OP_FLOOR; }
                else if (VexStr_equalsC(mthN, "ceil")) { unOp = DXIL_OP_CEIL; }
                if (unOp != 0u) {
                    u32 a0 = dxilLoadReg(&ctx, (u16) ctx.argRegs[0], DXIL_VK_F32);
                    u32 opC = dxilPoolFindConst(&ctx, DXIL_VK_I32, (u64) unOp);
                    u64 cOps[6] = {
                        0ull, DXIL_CALL_CC_EXPLICIT_TY, (u64) DXIL_TY_FN_UNARY_F32,
                        dxilRelVal(&ctx, DXIL_FN_UNARY_F32),
                        dxilRelVal(&ctx, opC),
                        dxilRelVal(&ctx, a0)
                    };
                    VexAirBitWriter_emitUnabbrevRecord(&w, 34u, cOps, 6u);
                    u32 res = ctx.nextValId;
                    ctx.nextValId = ctx.nextValId + 1u;
                    dxilStoreReg(&ctx, ins.dst, res, DXIL_VK_F32);
                } else if ((VexStr_equalsC(mthN, "min") || VexStr_equalsC(mthN, "max")) && ctx.argCount >= 2u) {
                    u32 a0 = dxilLoadReg(&ctx, (u16) ctx.argRegs[0], DXIL_VK_F32);
                    u32 a1 = dxilLoadReg(&ctx, (u16) ctx.argRegs[1], DXIL_VK_F32);
                    u32 opC = dxilPoolFindConst(&ctx, DXIL_VK_I32,
                                                VexStr_equalsC(mthN, "min") ? (u64) DXIL_OP_FMIN : (u64) DXIL_OP_FMAX);
                    u64 cOps[7] = {
                        0ull, DXIL_CALL_CC_EXPLICIT_TY, (u64) DXIL_TY_FN_BINARY_F32,
                        dxilRelVal(&ctx, DXIL_FN_BINARY_F32),
                        dxilRelVal(&ctx, opC),
                        dxilRelVal(&ctx, a0),
                        dxilRelVal(&ctx, a1)
                    };
                    VexAirBitWriter_emitUnabbrevRecord(&w, 34u, cOps, 7u);
                    u32 res = ctx.nextValId;
                    ctx.nextValId = ctx.nextValId + 1u;
                    dxilStoreReg(&ctx, ins.dst, res, DXIL_VK_F32);
                } else if (VexStr_equalsC(mthN, "fma") && ctx.argCount >= 3u) {
                    u32 a0 = dxilLoadReg(&ctx, (u16) ctx.argRegs[0], DXIL_VK_F32);
                    u32 a1 = dxilLoadReg(&ctx, (u16) ctx.argRegs[1], DXIL_VK_F32);
                    u32 a2 = dxilLoadReg(&ctx, (u16) ctx.argRegs[2], DXIL_VK_F32);
                    u32 opC = dxilPoolFindConst(&ctx, DXIL_VK_I32, (u64) DXIL_OP_FMA);
                    u64 cOps[8] = {
                        0ull, DXIL_CALL_CC_EXPLICIT_TY, (u64) DXIL_TY_FN_TERTIARY_F32,
                        dxilRelVal(&ctx, DXIL_FN_TERTIARY_F32),
                        dxilRelVal(&ctx, opC),
                        dxilRelVal(&ctx, a0),
                        dxilRelVal(&ctx, a1),
                        dxilRelVal(&ctx, a2)
                    };
                    VexAirBitWriter_emitUnabbrevRecord(&w, 34u, cOps, 8u);
                    u32 res = ctx.nextValId;
                    ctx.nextValId = ctx.nextValId + 1u;
                    dxilStoreReg(&ctx, ins.dst, res, DXIL_VK_F32);
                }
            }
            ctx.argCount = 0u;
        } else if (op == (u8) VEX_OP_JMP) {
            u32 targetBb = ins.dst < ctx.maxLabel ? ctx.labelToBb[ins.dst] : 0u;
            u64 brOps[1] = { (u64) targetBb };
            VexAirBitWriter_emitUnabbrevRecord(&w, 11u, brOps, 1u);
            blockTerm = true;
        } else if (op == (u8) VEX_OP_BR_IF_FALSE) {
            u32 condI1 = dxilLoadReg(&ctx, ins.a, DXIL_VK_I1);
            u32 falseBb = ins.dst < ctx.maxLabel ? ctx.labelToBb[ins.dst] : 0u;
            u32 trueBb = curBb + 1u;
            u64 brOps[3] = { (u64) trueBb, (u64) falseBb, dxilRelVal(&ctx, condI1) };
            VexAirBitWriter_emitUnabbrevRecord(&w, 11u, brOps, 3u);
            curBb = trueBb;
            blockTerm = false;
        } else if (op == (u8) VEX_OP_RET || op == (u8) VEX_OP_RET_VOID) {
            VexAirBitWriter_emitUnabbrevRecord(&w, 10u, nullptr, 0u);
            blockTerm = true;
        }
    }
    if (!blockTerm) {
        VexAirBitWriter_emitUnabbrevRecord(&w, 10u, nullptr, 0u);
    }
    if (!VexAirBitWriter_exitBlock(&w)) {
        return false;
    }

    u32 lx = localX > 0u ? localX : 64u;
    u32 ly = localY > 0u ? localY : 1u;
    u32 lz = localZ > 0u ? localZ : 1u;
    if (!VexAirBitWriter_enterSubblock(&w, DXIL_BLOCK_CONSTANTS, 4u)) {
        return false;
    }
    u64 setI32[1] = { (u64) DXIL_TY_I32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 1u, setI32, 1u);
    u32 modConsts[7] = { 0u, 1u, 6u, 4u, lx, ly, lz };
    for (u32 mi = 0u; mi < 7u; mi++) {
        u64 enc[1] = { dxilEncodeSignedVbr((i64) modConsts[mi]) };
        VexAirBitWriter_emitUnabbrevRecord(&w, 4u, enc, 1u);
    }
    if (!VexAirBitWriter_exitBlock(&w)) {
        return false;
    }

    if (!VexAirBitWriter_enterSubblock(&w, DXIL_BLOCK_METADATA, 4u)) {
        return false;
    }
    u32 modValBase = DXIL_INTR_COUNT + 1u;
    u64 mdI32Ref[7];
    u32 mdCount = 0u;
    for (u32 mi = 0u; mi < 7u; mi++) {
        u64 mv[2] = { (u64) DXIL_TY_I32, (u64) (modValBase + mi) };
        VexAirBitWriter_emitUnabbrevRecord(&w, 2u, mv, 2u);
        mdCount = mdCount + 1u;
        mdI32Ref[mi] = (u64) mdCount;
    }
    u64 mdFnVal[2] = { (u64) DXIL_TY_PTR_FN_ENTRY, (u64) DXIL_FN_ENTRY_ID };
    VexAirBitWriter_emitUnabbrevRecord(&w, 2u, mdFnVal, 2u);
    mdCount = mdCount + 1u;
    u64 mdFnRef = (u64) mdCount;

    dxilEmitStringRec(&w, 1u, stage == VEX_DXIL_STAGE_COMPUTE ? VexStr_fromC("cs") : VexStr_fromC("ps"));
    mdCount = mdCount + 1u;
    u64 mdStrStage = (u64) mdCount;
    dxilEmitStringRec(&w, 1u, entryName);
    mdCount = mdCount + 1u;
    u64 mdStrEntry = (u64) mdCount;

    u32 dxVerIdx = mdCount;
    u64 dxVerTup[2] = { mdI32Ref[1], mdI32Ref[0] };
    VexAirBitWriter_emitUnabbrevRecord(&w, 3u, dxVerTup, 2u);
    mdCount = mdCount + 1u;

    u32 smIdx = mdCount;
    u64 smTup[3] = { mdStrStage, mdI32Ref[2], mdI32Ref[0] };
    VexAirBitWriter_emitUnabbrevRecord(&w, 3u, smTup, 3u);
    mdCount = mdCount + 1u;

    u64 ntTup[3] = { mdI32Ref[4], mdI32Ref[5], mdI32Ref[6] };
    VexAirBitWriter_emitUnabbrevRecord(&w, 3u, ntTup, 3u);
    mdCount = mdCount + 1u;
    u64 mdNtRef = (u64) mdCount;

    u64 propsTup[2] = { mdI32Ref[3], mdNtRef };
    VexAirBitWriter_emitUnabbrevRecord(&w, 3u, propsTup, 2u);
    mdCount = mdCount + 1u;
    u64 mdPropsRef = (u64) mdCount;

    u32 epIdx = mdCount;
    u64 epTup[5] = { mdFnRef, mdStrEntry, 0ull, 0ull, mdPropsRef };
    VexAirBitWriter_emitUnabbrevRecord(&w, 3u, epTup, 5u);
    mdCount = mdCount + 1u;

    dxilEmitStringRec(&w, 6u, VexStr_fromC("dx.version"));
    u64 nmVer[1] = { (u64) dxVerIdx };
    VexAirBitWriter_emitUnabbrevRecord(&w, 10u, nmVer, 1u);

    dxilEmitStringRec(&w, 6u, VexStr_fromC("dx.shaderModel"));
    u64 nmSm[1] = { (u64) smIdx };
    VexAirBitWriter_emitUnabbrevRecord(&w, 10u, nmSm, 1u);

    dxilEmitStringRec(&w, 6u, VexStr_fromC("dx.entryPoints"));
    u64 nmEp[1] = { (u64) epIdx };
    VexAirBitWriter_emitUnabbrevRecord(&w, 10u, nmEp, 1u);

    if (!VexAirBitWriter_exitBlock(&w)) {
        return false;
    }
    if (!VexAirBitWriter_exitBlock(&w)) {
        return false;
    }
    VexAirBitWriter_align32(&w);
    if (w.failed || w.frameDepth != 0u || w.len < 8u) {
        return false;
    }

    return dxilPackContainer(arena, w.data, w.len, stage, uavCount, scalarParamCount > 0u, outCont);
}

bool vex_dxil_emit_unit(VexCompilerArena *arena,
                        readonly VexCompUnit *unit,
                        VexStr methodName,
                        i32 stageOverride,
                        VexDxilContainer *outCont,
                        VexStr *outMethodName)
{
    if (!arena || !unit || !outCont) {
        return false;
    }
    for (u32 m = 0u; m < (*unit).methodCount; m++) {
        readonly VexCompMethod *meth = &(*unit).methods[m];
        if (((*meth).flags & VEX_CFN_DISCRETE) == 0u) {
            continue;
        }
        VexStr mname = dxilNameText(unit, (*meth).nameIdx);
        if (methodName.len > 0u && !VexStr_equals(mname, methodName)) {
            continue;
        }
        VexDxilStage stage = VEX_DXIL_STAGE_COMPUTE;
        if (stageOverride >= 0) {
            stage = (VexDxilStage) stageOverride;
        } else {
            VexStr rty = dxilNameText(unit, (*meth).retTypeIdx);
            if (!(*meth).retIsSlice && (VexStr_equalsC(rty, "vec4") || VexStr_equalsC(rty, "color"))) {
                stage = VEX_DXIL_STAGE_PIXEL;
            }
        }
        u32 lx = 64u;
        u32 ly = 1u;
        u32 lz = 1u;
        dxilFindDiscreteLocalSize(unit, (u16) m, &lx, &ly, &lz);
        if (outMethodName) {
            *outMethodName = mname;
        }
        return vex_dxil_emit_discrete_method(arena, unit, meth, VexStr_fromC("main"),
                                             stage, lx, ly, lz, outCont);
    }
    return false;
}
