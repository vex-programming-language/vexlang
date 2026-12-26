#include "emit/emit_ptx.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static fn ptxBufInit(VexPtxBuf *b, VexCompilerArena *arena, bytes initCap)
{
    (*b).arena = arena;
    (*b).len = 0u;
    (*b).cap = initCap > 0u ? initCap : 512u;
    (*b).data = (char *) VexCompilerArena_alloc(arena, (*b).cap);
    if ((*b).data) {
        (*b).data[0] = '\0';
    }
}

static fn ptxBufReserve(VexPtxBuf *b, bytes extra)
{
    bytes need = (*b).len + extra + 1u;
    if (need <= (*b).cap) {
        return;
    }
    bytes next = (*b).cap > 0u ? (*b).cap * 2u : 512u;
    while (next < need) {
        next = next * 2u;
    }
    (*b).data = (char *) VexCompilerArena_grow((*b).arena, (*b).data, (*b).cap, next);
    (*b).cap = next;
}

static fn ptxBufAppend(VexPtxBuf *b, string s)
{
    if (!s) {
        return;
    }
    bytes slen = strlen(s);
    ptxBufReserve(b, slen);
    if (!(*b).data) {
        return;
    }
    memcpy((*b).data + (*b).len, s, slen);
    (*b).len = (*b).len + slen;
    (*b).data[(*b).len] = '\0';
}

static fn ptxBufAppendFmt(VexPtxBuf *b, string fmt, ...)
{
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return;
    }
    bytes copyLen = (bytes) n < sizeof(tmp) ? (bytes) n : (sizeof(tmp) - 1u);
    ptxBufReserve(b, copyLen);
    if (!(*b).data) {
        return;
    }
    memcpy((*b).data + (*b).len, tmp, copyLen);
    (*b).len = (*b).len + copyLen;
    (*b).data[(*b).len] = '\0';
}

static VexStr ptxNameText(readonly VexCompUnit *unit, u16 idx)
{
    if (!unit || !(*unit).names || idx >= (*unit).nameCount) {
        return VexStr_fromC("");
    }
    return (*unit).names[idx].text;
}

static bool ptxIsBufKind(u8 k)
{
    return k == (u8) VEX_PTX_VK_BUF_U32 ||
           k == (u8) VEX_PTX_VK_BUF_S32 ||
           k == (u8) VEX_PTX_VK_BUF_F32;
}

static u8 ptxBufElemKind(u8 k)
{
    if (k == (u8) VEX_PTX_VK_BUF_S32) { return (u8) VEX_PTX_VK_S32; }
    if (k == (u8) VEX_PTX_VK_BUF_F32) { return (u8) VEX_PTX_VK_F32; }
    return (u8) VEX_PTX_VK_U32;
}

static u8 ptxClassifyType(VexStr tname, bool isSlice)
{
    if (isSlice) {
        if (VexStr_equalsC(tname, "f32") || VexStr_equalsC(tname, "f64") || VexStr_equalsC(tname, "float")) {
            return (u8) VEX_PTX_VK_BUF_F32;
        }
        if (VexStr_equalsC(tname, "i32") || VexStr_equalsC(tname, "int") || VexStr_equalsC(tname, "i16") || VexStr_equalsC(tname, "i8")) {
            return (u8) VEX_PTX_VK_BUF_S32;
        }
        return (u8) VEX_PTX_VK_BUF_U32;
    }
    if (VexStr_equalsC(tname, "bool")) { return (u8) VEX_PTX_VK_PRED; }
    if (VexStr_equalsC(tname, "f32") || VexStr_equalsC(tname, "f64") || VexStr_equalsC(tname, "float")) {
        return (u8) VEX_PTX_VK_F32;
    }
    if (VexStr_equalsC(tname, "u64") || VexStr_equalsC(tname, "i64") || VexStr_equalsC(tname, "bytes")) {
        return (u8) VEX_PTX_VK_U64;
    }
    if (VexStr_equalsC(tname, "i32") || VexStr_equalsC(tname, "int") || VexStr_equalsC(tname, "i16") || VexStr_equalsC(tname, "i8")) {
        return (u8) VEX_PTX_VK_S32;
    }
    if (VexStr_equalsC(tname, "u32") || VexStr_equalsC(tname, "u16") || VexStr_equalsC(tname, "u8")) {
        return (u8) VEX_PTX_VK_U32;
    }
    if (VexStr_equalsC(tname, "void") || tname.len == 0u) {
        return (u8) VEX_PTX_VK_VOID;
    }
    return (u8) VEX_PTX_VK_U32;
}

static u32 ptxImmF64ToF32Bits(i64 imm)
{
    double dv = 0.0;
    memcpy(&dv, &imm, sizeof(double));
    float fv = (float) dv;
    u32 fb = 0u;
    memcpy(&fb, &fv, sizeof(u32));
    return fb;
}

static fn ptxFormatRegName(readonly VexPtxCtx *ctx, u16 reg, char *buf, bytes cap)
{
    u8 k = (reg < (*(*ctx).meth).regCount) ? (*ctx).regKind[reg] : (u8) VEX_PTX_VK_U32;
    u32 s = (reg < (*(*ctx).meth).regCount) ? (*ctx).regSlot[reg] : 0u;
    if (k == (u8) VEX_PTX_VK_PRED) {
        snprintf(buf, cap, "%%p%u", (unsigned int) s);
    } else if (k == (u8) VEX_PTX_VK_S32) {
        snprintf(buf, cap, "%%rs%u", (unsigned int) s);
    } else if (k == (u8) VEX_PTX_VK_F32) {
        snprintf(buf, cap, "%%rf%u", (unsigned int) s);
    } else if (k == (u8) VEX_PTX_VK_U64 || ptxIsBufKind(k)) {
        snprintf(buf, cap, "%%rd%u", (unsigned int) s);
    } else {
        snprintf(buf, cap, "%%ru%u", (unsigned int) s);
    }
}

static string ptxTempName(u8 kind, u32 idx)
{
    static readonly string uNames[4] = { "%tu0", "%tu1", "%tu2", "%tu3" };
    static readonly string sNames[4] = { "%ts0", "%ts1", "%ts2", "%ts3" };
    static readonly string dNames[4] = { "%td0", "%td1", "%td2", "%td3" };
    static readonly string fNames[4] = { "%tf0", "%tf1", "%tf2", "%tf3" };
    static readonly string pNames[4] = { "%tp0", "%tp1", "%tp2", "%tp3" };
    u32 slot = idx & 3u;
    if (kind == (u8) VEX_PTX_VK_PRED) { return pNames[slot]; }
    if (kind == (u8) VEX_PTX_VK_S32) { return sNames[slot]; }
    if (kind == (u8) VEX_PTX_VK_F32) { return fNames[slot]; }
    if (kind == (u8) VEX_PTX_VK_U64 || ptxIsBufKind(kind)) { return dNames[slot]; }
    return uNames[slot];
}

static fn ptxEmitConvertTo(VexPtxCtx *ctx, string srcName, u8 srcK, string dstName, u8 dstK)
{
    if (srcK == dstK || (ptxIsBufKind(srcK) && dstK == (u8) VEX_PTX_VK_U64)) {
        if (strcmp(srcName, dstName) == 0) {
            return;
        }
        if (dstK == (u8) VEX_PTX_VK_PRED) {
            ptxBufAppendFmt(&(*ctx).out, "    mov.pred %s, %s;\n", dstName, srcName);
        } else if (dstK == (u8) VEX_PTX_VK_S32) {
            ptxBufAppendFmt(&(*ctx).out, "    mov.s32 %s, %s;\n", dstName, srcName);
        } else if (dstK == (u8) VEX_PTX_VK_F32) {
            ptxBufAppendFmt(&(*ctx).out, "    mov.f32 %s, %s;\n", dstName, srcName);
        } else if (dstK == (u8) VEX_PTX_VK_U64 || ptxIsBufKind(dstK)) {
            ptxBufAppendFmt(&(*ctx).out, "    mov.u64 %s, %s;\n", dstName, srcName);
        } else {
            ptxBufAppendFmt(&(*ctx).out, "    mov.u32 %s, %s;\n", dstName, srcName);
        }
        return;
    }
    if ((srcK == (u8) VEX_PTX_VK_U32 && dstK == (u8) VEX_PTX_VK_S32) ||
        (srcK == (u8) VEX_PTX_VK_S32 && dstK == (u8) VEX_PTX_VK_U32)) {
        ptxBufAppendFmt(&(*ctx).out, "    mov.b32 %s, %s;\n", dstName, srcName);
    } else if (srcK == (u8) VEX_PTX_VK_S32 && dstK == (u8) VEX_PTX_VK_F32) {
        ptxBufAppendFmt(&(*ctx).out, "    cvt.rn.f32.s32 %s, %s;\n", dstName, srcName);
    } else if (srcK == (u8) VEX_PTX_VK_U32 && dstK == (u8) VEX_PTX_VK_F32) {
        ptxBufAppendFmt(&(*ctx).out, "    cvt.rn.f32.u32 %s, %s;\n", dstName, srcName);
    } else if (srcK == (u8) VEX_PTX_VK_F32 && dstK == (u8) VEX_PTX_VK_S32) {
        ptxBufAppendFmt(&(*ctx).out, "    cvt.rzi.s32.f32 %s, %s;\n", dstName, srcName);
    } else if (srcK == (u8) VEX_PTX_VK_F32 && dstK == (u8) VEX_PTX_VK_U32) {
        ptxBufAppendFmt(&(*ctx).out, "    cvt.rzi.u32.f32 %s, %s;\n", dstName, srcName);
    } else if (srcK == (u8) VEX_PTX_VK_U32 && dstK == (u8) VEX_PTX_VK_U64) {
        ptxBufAppendFmt(&(*ctx).out, "    cvt.u64.u32 %s, %s;\n", dstName, srcName);
    } else if (srcK == (u8) VEX_PTX_VK_S32 && dstK == (u8) VEX_PTX_VK_U64) {
        ptxBufAppendFmt(&(*ctx).out, "    cvt.u64.s32 %s, %s;\n", dstName, srcName);
    } else if (srcK == (u8) VEX_PTX_VK_U64 && dstK == (u8) VEX_PTX_VK_U32) {
        ptxBufAppendFmt(&(*ctx).out, "    cvt.u32.u64 %s, %s;\n", dstName, srcName);
    } else if (srcK == (u8) VEX_PTX_VK_U64 && dstK == (u8) VEX_PTX_VK_S32) {
        ptxBufAppendFmt(&(*ctx).out, "    cvt.s32.u64 %s, %s;\n", dstName, srcName);
    } else if (srcK == (u8) VEX_PTX_VK_PRED && dstK == (u8) VEX_PTX_VK_U32) {
        ptxBufAppendFmt(&(*ctx).out, "    selp.u32 %s, 1, 0, %s;\n", dstName, srcName);
    } else if (srcK == (u8) VEX_PTX_VK_PRED && dstK == (u8) VEX_PTX_VK_S32) {
        ptxBufAppendFmt(&(*ctx).out, "    selp.s32 %s, 1, 0, %s;\n", dstName, srcName);
    } else if ((srcK == (u8) VEX_PTX_VK_U32 || srcK == (u8) VEX_PTX_VK_S32) && dstK == (u8) VEX_PTX_VK_PRED) {
        ptxBufAppendFmt(&(*ctx).out, "    setp.ne.u32 %s, %s, 0;\n", dstName, srcName);
    } else if (srcK == (u8) VEX_PTX_VK_F32 && dstK == (u8) VEX_PTX_VK_PRED) {
        ptxBufAppendFmt(&(*ctx).out, "    setp.ne.f32 %s, %s, 0f00000000;\n", dstName, srcName);
    }
}

static string ptxLoadAsTemp(VexPtxCtx *ctx, u16 reg, u8 wantKind, u32 tempIdx)
{
    string tdst = ptxTempName(wantKind, tempIdx);
    if (reg >= (*(*ctx).meth).regCount || (*ctx).regKind[reg] == (u8) VEX_PTX_VK_VOID) {
        if (wantKind == (u8) VEX_PTX_VK_F32) {
            ptxBufAppendFmt(&(*ctx).out, "    mov.f32 %s, 0f00000000;\n", tdst);
        } else if (wantKind == (u8) VEX_PTX_VK_PRED) {
            ptxBufAppendFmt(&(*ctx).out, "    setp.ne.u32 %s, 0, 0;\n", tdst);
        } else if (wantKind == (u8) VEX_PTX_VK_S32) {
            ptxBufAppendFmt(&(*ctx).out, "    mov.s32 %s, 0;\n", tdst);
        } else if (wantKind == (u8) VEX_PTX_VK_U64) {
            ptxBufAppendFmt(&(*ctx).out, "    mov.u64 %s, 0;\n", tdst);
        } else {
            ptxBufAppendFmt(&(*ctx).out, "    mov.u32 %s, 0;\n", tdst);
        }
        return tdst;
    }
    char rbuf[32];
    ptxFormatRegName(ctx, reg, rbuf, sizeof(rbuf));
    ptxEmitConvertTo(ctx, rbuf, (*ctx).regKind[reg], tdst, wantKind);
    return tdst;
}

static fn ptxStoreFromTemp(VexPtxCtx *ctx, u16 dstReg, string srcName, u8 srcKind)
{
    if (dstReg >= (*(*ctx).meth).regCount || (*ctx).regKind[dstReg] == (u8) VEX_PTX_VK_VOID) {
        return;
    }
    char dbuf[32];
    ptxFormatRegName(ctx, dstReg, dbuf, sizeof(dbuf));
    ptxEmitConvertTo(ctx, srcName, srcKind, dbuf, (*ctx).regKind[dstReg]);
}

static fn ptxFindDiscreteLocalSize(readonly VexCompUnit *unit, u16 methIdx, u32 *lx, u32 *ly, u32 *lz)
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
            VexStr_equalsC(ptxNameText(unit, (*ae).nameIdx), "discrete")) {
            if ((*ae).argCount >= 1u) {
                VexStr s0 = ptxNameText(unit, (*ae).argStrIdx[0]);
                if (s0.data && s0.len > 0u) {
                    u32 v = (u32) strtoul(s0.data, nullptr, 10);
                    if (v > 0u) { *lx = v; }
                }
            }
            if ((*ae).argCount >= 2u) {
                VexStr s1 = ptxNameText(unit, (*ae).argStrIdx[1]);
                if (s1.data && s1.len > 0u) {
                    u32 v = (u32) strtoul(s1.data, nullptr, 10);
                    if (v > 0u) { *ly = v; }
                }
            }
            if ((*ae).argCount >= 3u) {
                VexStr s2 = ptxNameText(unit, (*ae).argStrIdx[2]);
                if (s2.data && s2.len > 0u) {
                    u32 v = (u32) strtoul(s2.data, nullptr, 10);
                    if (v > 0u) { *lz = v; }
                }
            }
            break;
        }
    }
}

bool vex_ptx_emit_discrete_method(VexCompilerArena *arena,
                                  readonly VexCompUnit *unit,
                                  readonly VexCompMethod *meth,
                                  VexStr entryName,
                                  VexStr smArch,
                                  u32 localX,
                                  u32 localY,
                                  u32 localZ,
                                  VexPtxModule *outMod)
{
    if (!arena || !unit || !meth || entryName.len == 0u || !outMod) {
        return false;
    }

    VexPtxCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.arena = arena;
    ctx.unit = unit;
    ctx.meth = meth;
    ptxBufInit(&ctx.out, arena, 2048u);

    u16 regCount = (*meth).regCount;
    ctx.regKind = (u8 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u));
    ctx.regSlot = (u32 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u) * sizeof(u32));
    ctx.regLenSlot = (u32 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u) * sizeof(u32));
    ctx.regBufElem = (u8 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u));
    if (!ctx.regKind || !ctx.regSlot || !ctx.regLenSlot || !ctx.regBufElem) {
        return false;
    }
    memset(ctx.regKind, 0, (bytes) (regCount + 1u));
    memset(ctx.regSlot, 0, (bytes) (regCount + 1u) * sizeof(u32));
    memset(ctx.regLenSlot, 0, (bytes) (regCount + 1u) * sizeof(u32));
    memset(ctx.regBufElem, 0, (bytes) (regCount + 1u));

    for (u16 r = 0u; r < regCount; r++) {
        VexStr tname = ptxNameText(unit, (*meth).regTypes[r].typeIdx);
        bool isSlice = (*meth).regTypes[r].isSlice;
        if (r < (*meth).paramCount && (*meth).params[r].isSlice) {
            isSlice = true;
        }
        ctx.regKind[r] = ptxClassifyType(tname, isSlice);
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
                next = (u8) VEX_PTX_VK_F32;
            } else if (op == (u8) VEX_OP_CONST_BOOL || op == (u8) VEX_OP_AND ||
                       op == (u8) VEX_OP_OR || op == (u8) VEX_OP_NOT ||
                       op == (u8) VEX_OP_CMP_EQ || op == (u8) VEX_OP_CMP_NEQ ||
                       op == (u8) VEX_OP_CMP_LT || op == (u8) VEX_OP_CMP_LTE ||
                       op == (u8) VEX_OP_CMP_GT || op == (u8) VEX_OP_CMP_GTE) {
                next = (u8) VEX_PTX_VK_PRED;
            } else if (op == (u8) VEX_OP_SLICE_LEN) {
                next = (u8) VEX_PTX_VK_U32;
            } else if (op == (u8) VEX_OP_INDEX_GET && ins.a < regCount && ptxIsBufKind(ctx.regKind[ins.a])) {
                next = ptxBufElemKind(ctx.regKind[ins.a]);
            } else if (op == (u8) VEX_OP_ADD || op == (u8) VEX_OP_SUB ||
                       op == (u8) VEX_OP_MUL || op == (u8) VEX_OP_DIV ||
                       op == (u8) VEX_OP_MOD) {
                bool aF = ins.a < regCount && ctx.regKind[ins.a] == (u8) VEX_PTX_VK_F32;
                bool bF = ins.b < regCount && ctx.regKind[ins.b] == (u8) VEX_PTX_VK_F32;
                if (aF || bF) {
                    next = (u8) VEX_PTX_VK_F32;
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

    for (u16 r = 0u; r < regCount; r++) {
        u8 k = ctx.regKind[r];
        if (k == (u8) VEX_PTX_VK_PRED) {
            ctx.regSlot[r] = ctx.cntPred++;
        } else if (k == (u8) VEX_PTX_VK_S32) {
            ctx.regSlot[r] = ctx.cntS32++;
        } else if (k == (u8) VEX_PTX_VK_F32) {
            ctx.regSlot[r] = ctx.cntF32++;
        } else if (k == (u8) VEX_PTX_VK_U64) {
            ctx.regSlot[r] = ctx.cntU64++;
        } else if (ptxIsBufKind(k)) {
            ctx.regSlot[r] = ctx.cntU64++;
            ctx.regLenSlot[r] = ctx.cntU32++;
            ctx.regBufElem[r] = ptxBufElemKind(k);
        } else if (k == (u8) VEX_PTX_VK_U32) {
            ctx.regSlot[r] = ctx.cntU32++;
        }
    }

    string archStr = (smArch.data && smArch.len > 0u) ? smArch.data : "sm_75";
    ptxBufAppend(&ctx.out, ".version 7.5\n");
    ptxBufAppendFmt(&ctx.out, ".target %s\n", archStr);
    ptxBufAppend(&ctx.out, ".address_size 64\n\n");

    ptxBufAppendFmt(&ctx.out, ".visible .entry %.*s(\n", (int) entryName.len, entryName.data);
    bool firstParam = true;
    i32 gidParamReg = -1;
    for (u16 p = 0u; p < (*meth).paramCount && p < regCount; p++) {
        VexStr pname = ptxNameText(unit, (*meth).params[p].nameIdx);
        u8 pk = ctx.regKind[p];
        if (VexStr_equalsC(pname, "gid")) {
            gidParamReg = (i32) p;
            continue;
        }
        if (ptxIsBufKind(pk)) {
            if (!firstParam) { ptxBufAppend(&ctx.out, ",\n"); }
            ptxBufAppendFmt(&ctx.out, "    .param .u64 _p%u_ptr,\n    .param .u32 _p%u_len",
                            (unsigned int) p, (unsigned int) p);
            firstParam = false;
        } else if (pk != (u8) VEX_PTX_VK_VOID) {
            if (!firstParam) { ptxBufAppend(&ctx.out, ",\n"); }
            string pty = ".u32";
            if (pk == (u8) VEX_PTX_VK_S32) { pty = ".s32"; }
            else if (pk == (u8) VEX_PTX_VK_F32) { pty = ".f32"; }
            else if (pk == (u8) VEX_PTX_VK_U64) { pty = ".u64"; }
            ptxBufAppendFmt(&ctx.out, "    .param %s _p%u", pty, (unsigned int) p);
            firstParam = false;
        }
    }
    ptxBufAppend(&ctx.out, "\n)");
    u32 lx = localX > 0u ? localX : 64u;
    u32 ly = localY > 0u ? localY : 1u;
    u32 lz = localZ > 0u ? localZ : 1u;
    ptxBufAppendFmt(&ctx.out, "\n.reqntid %u, %u, %u\n{\n",
                    (unsigned int) lx, (unsigned int) ly, (unsigned int) lz);

    ptxBufAppend(&ctx.out, "    .reg .pred %tp<4>;\n");
    ptxBufAppend(&ctx.out, "    .reg .u32  %tu<4>;\n");
    ptxBufAppend(&ctx.out, "    .reg .s32  %ts<4>;\n");
    ptxBufAppend(&ctx.out, "    .reg .u64  %td<4>;\n");
    ptxBufAppend(&ctx.out, "    .reg .f32  %tf<4>;\n");
    if (ctx.cntPred > 0u) { ptxBufAppendFmt(&ctx.out, "    .reg .pred %%p<%u>;\n", (unsigned int) ctx.cntPred); }
    if (ctx.cntU32 > 0u)  { ptxBufAppendFmt(&ctx.out, "    .reg .u32  %%ru<%u>;\n", (unsigned int) ctx.cntU32); }
    if (ctx.cntS32 > 0u)  { ptxBufAppendFmt(&ctx.out, "    .reg .s32  %%rs<%u>;\n", (unsigned int) ctx.cntS32); }
    if (ctx.cntU64 > 0u)  { ptxBufAppendFmt(&ctx.out, "    .reg .u64  %%rd<%u>;\n", (unsigned int) ctx.cntU64); }
    if (ctx.cntF32 > 0u)  { ptxBufAppendFmt(&ctx.out, "    .reg .f32  %%rf<%u>;\n", (unsigned int) ctx.cntF32); }
    ptxBufAppend(&ctx.out, "\n");

    for (u16 p = 0u; p < (*meth).paramCount && p < regCount; p++) {
        u8 pk = ctx.regKind[p];
        if ((i32) p == gidParamReg) {
            ptxBufAppend(&ctx.out, "    mov.u32 %tu0, %ctaid.x;\n");
            ptxBufAppend(&ctx.out, "    mov.u32 %tu1, %ntid.x;\n");
            ptxBufAppend(&ctx.out, "    mov.u32 %tu2, %tid.x;\n");
            ptxBufAppend(&ctx.out, "    mad.lo.u32 %tu3, %tu0, %tu1, %tu2;\n");
            ptxStoreFromTemp(&ctx, p, "%tu3", (u8) VEX_PTX_VK_U32);
        } else if (ptxIsBufKind(pk)) {
            ptxBufAppendFmt(&ctx.out, "    ld.param.u64 %%rd%u, [_p%u_ptr];\n",
                            (unsigned int) ctx.regSlot[p], (unsigned int) p);
            ptxBufAppendFmt(&ctx.out, "    ld.param.u32 %%ru%u, [_p%u_len];\n",
                            (unsigned int) ctx.regLenSlot[p], (unsigned int) p);
        } else if (pk == (u8) VEX_PTX_VK_PRED) {
            ptxBufAppendFmt(&ctx.out, "    ld.param.u32 %%tu0, [_p%u];\n", (unsigned int) p);
            ptxBufAppendFmt(&ctx.out, "    setp.ne.u32 %%p%u, %%tu0, 0;\n", (unsigned int) ctx.regSlot[p]);
        } else if (pk != (u8) VEX_PTX_VK_VOID) {
            char rbuf[32];
            ptxFormatRegName(&ctx, p, rbuf, sizeof(rbuf));
            string pty = ".u32";
            if (pk == (u8) VEX_PTX_VK_S32) { pty = ".s32"; }
            else if (pk == (u8) VEX_PTX_VK_F32) { pty = ".f32"; }
            else if (pk == (u8) VEX_PTX_VK_U64) { pty = ".u64"; }
            ptxBufAppendFmt(&ctx.out, "    ld.param%s %s, [_p%u];\n", pty, rbuf, (unsigned int) p);
        }
    }

    bool lastWasRet = false;
    for (u32 i = 0u; i < (*meth).instrCount; i++) {
        VexCompInstr ins = (*meth).instrs[i];
        lastWasRet = false;
        switch ((VexCompOp) ins.op) {
            case VEX_OP_NOP:
            case VEX_OP_DECONSTRUCT:
                break;

            case VEX_OP_CONST_I64: {
                if (ins.dst >= regCount) { break; }
                u8 dk = ctx.regKind[ins.dst];
                char dbuf[32];
                ptxFormatRegName(&ctx, ins.dst, dbuf, sizeof(dbuf));
                if (dk == (u8) VEX_PTX_VK_F32) {
                    float fv = (float) ins.imm;
                    u32 fb = 0u;
                    memcpy(&fb, &fv, sizeof(u32));
                    ptxBufAppendFmt(&ctx.out, "    mov.f32 %s, 0f%08X;\n", dbuf, (unsigned int) fb);
                } else if (dk == (u8) VEX_PTX_VK_S32) {
                    ptxBufAppendFmt(&ctx.out, "    mov.s32 %s, %d;\n", dbuf, (int) (i32) ins.imm);
                } else if (dk == (u8) VEX_PTX_VK_U64) {
                    ptxBufAppendFmt(&ctx.out, "    mov.u64 %s, %llu;\n", dbuf, (unsigned long long) (u64) ins.imm);
                } else if (dk == (u8) VEX_PTX_VK_PRED) {
                    ptxBufAppendFmt(&ctx.out, "    setp.ne.u32 %s, %u, 0;\n", dbuf, ins.imm != 0 ? 1u : 0u);
                } else if (dk == (u8) VEX_PTX_VK_U32) {
                    ptxBufAppendFmt(&ctx.out, "    mov.u32 %s, %u;\n", dbuf, (unsigned int) (u32) ins.imm);
                }
                break;
            }

            case VEX_OP_CONST_F64: {
                if (ins.dst >= regCount) { break; }
                u32 fb = ptxImmF64ToF32Bits(ins.imm);
                ptxBufAppendFmt(&ctx.out, "    mov.f32 %%tf0, 0f%08X;\n", (unsigned int) fb);
                ptxStoreFromTemp(&ctx, ins.dst, "%tf0", (u8) VEX_PTX_VK_F32);
                break;
            }

            case VEX_OP_CONST_BOOL: {
                if (ins.dst >= regCount) { break; }
                ptxBufAppendFmt(&ctx.out, "    setp.ne.u32 %%tp0, %u, 0;\n",
                                (ins.a != 0u || ins.imm != 0) ? 1u : 0u);
                ptxStoreFromTemp(&ctx, ins.dst, "%tp0", (u8) VEX_PTX_VK_PRED);
                break;
            }

            case VEX_OP_MOV:
            case VEX_OP_CAST: {
                if (ins.dst >= regCount || ins.a >= regCount) { break; }
                u8 dk = ctx.regKind[ins.dst];
                if (dk == (u8) VEX_PTX_VK_VOID) { break; }
                if (ptxIsBufKind(ctx.regKind[ins.a]) && ptxIsBufKind(dk)) {
                    ptxBufAppendFmt(&ctx.out, "    mov.u64 %%rd%u, %%rd%u;\n",
                                    (unsigned int) ctx.regSlot[ins.dst], (unsigned int) ctx.regSlot[ins.a]);
                    ptxBufAppendFmt(&ctx.out, "    mov.u32 %%ru%u, %%ru%u;\n",
                                    (unsigned int) ctx.regLenSlot[ins.dst], (unsigned int) ctx.regLenSlot[ins.a]);
                } else {
                    string v = ptxLoadAsTemp(&ctx, ins.a, dk, 0u);
                    ptxStoreFromTemp(&ctx, ins.dst, v, dk);
                }
                break;
            }

            case VEX_OP_BITCAST: {
                if (ins.dst >= regCount || ins.a >= regCount) { break; }
                char abuf[32];
                char dbuf[32];
                ptxFormatRegName(&ctx, ins.a, abuf, sizeof(abuf));
                ptxFormatRegName(&ctx, ins.dst, dbuf, sizeof(dbuf));
                ptxBufAppendFmt(&ctx.out, "    mov.b32 %s, %s;\n", dbuf, abuf);
                break;
            }

            case VEX_OP_ADD:
            case VEX_OP_SUB:
            case VEX_OP_MUL:
            case VEX_OP_DIV:
            case VEX_OP_MOD: {
                if (ins.dst >= regCount) { break; }
                u8 dk = ctx.regKind[ins.dst];
                if (dk == (u8) VEX_PTX_VK_VOID) { dk = (u8) VEX_PTX_VK_U32; }
                string lhs = ptxLoadAsTemp(&ctx, ins.a, dk, 0u);
                string rhs = ptxLoadAsTemp(&ctx, ins.b, dk, 1u);
                string res = ptxTempName(dk, 2u);
                if (dk == (u8) VEX_PTX_VK_F32) {
                    if (ins.op == (u8) VEX_OP_ADD) {
                        ptxBufAppendFmt(&ctx.out, "    add.f32 %s, %s, %s;\n", res, lhs, rhs);
                    } else if (ins.op == (u8) VEX_OP_SUB) {
                        ptxBufAppendFmt(&ctx.out, "    sub.f32 %s, %s, %s;\n", res, lhs, rhs);
                    } else if (ins.op == (u8) VEX_OP_MUL) {
                        ptxBufAppendFmt(&ctx.out, "    mul.f32 %s, %s, %s;\n", res, lhs, rhs);
                    } else {
                        ptxBufAppendFmt(&ctx.out, "    div.rn.f32 %s, %s, %s;\n", res, lhs, rhs);
                    }
                } else {
                    string ty = (dk == (u8) VEX_PTX_VK_S32) ? ".s32"
                                : (dk == (u8) VEX_PTX_VK_U64 ? ".u64" : ".u32");
                    if (ins.op == (u8) VEX_OP_ADD) {
                        ptxBufAppendFmt(&ctx.out, "    add%s %s, %s, %s;\n", ty, res, lhs, rhs);
                    } else if (ins.op == (u8) VEX_OP_SUB) {
                        ptxBufAppendFmt(&ctx.out, "    sub%s %s, %s, %s;\n", ty, res, lhs, rhs);
                    } else if (ins.op == (u8) VEX_OP_MUL) {
                        ptxBufAppendFmt(&ctx.out, "    mul.lo%s %s, %s, %s;\n", ty, res, lhs, rhs);
                    } else if (ins.op == (u8) VEX_OP_DIV) {
                        ptxBufAppendFmt(&ctx.out, "    div%s %s, %s, %s;\n", ty, res, lhs, rhs);
                    } else {
                        ptxBufAppendFmt(&ctx.out, "    rem%s %s, %s, %s;\n", ty, res, lhs, rhs);
                    }
                }
                ptxStoreFromTemp(&ctx, ins.dst, res, dk);
                break;
            }

            case VEX_OP_BAND:
            case VEX_OP_BOR:
            case VEX_OP_BXOR:
            case VEX_OP_SHL:
            case VEX_OP_SHR: {
                if (ins.dst >= regCount) { break; }
                u8 dk = ctx.regKind[ins.dst];
                if (dk != (u8) VEX_PTX_VK_S32 && dk != (u8) VEX_PTX_VK_U32) {
                    dk = (u8) VEX_PTX_VK_U32;
                }
                string lhs = ptxLoadAsTemp(&ctx, ins.a, dk, 0u);
                string rhs = ptxLoadAsTemp(&ctx, ins.b, (u8) VEX_PTX_VK_U32, 1u);
                string res = ptxTempName(dk, 2u);
                if (ins.op == (u8) VEX_OP_BAND) {
                    ptxBufAppendFmt(&ctx.out, "    and.b32 %s, %s, %s;\n", res, lhs, rhs);
                } else if (ins.op == (u8) VEX_OP_BOR) {
                    ptxBufAppendFmt(&ctx.out, "    or.b32 %s, %s, %s;\n", res, lhs, rhs);
                } else if (ins.op == (u8) VEX_OP_BXOR) {
                    ptxBufAppendFmt(&ctx.out, "    xor.b32 %s, %s, %s;\n", res, lhs, rhs);
                } else if (ins.op == (u8) VEX_OP_SHL) {
                    ptxBufAppendFmt(&ctx.out, "    shl.b32 %s, %s, %s;\n", res, lhs, rhs);
                } else if (dk == (u8) VEX_PTX_VK_S32) {
                    ptxBufAppendFmt(&ctx.out, "    shr.s32 %s, %s, %s;\n", res, lhs, rhs);
                } else {
                    ptxBufAppendFmt(&ctx.out, "    shr.u32 %s, %s, %s;\n", res, lhs, rhs);
                }
                ptxStoreFromTemp(&ctx, ins.dst, res, dk);
                break;
            }

            case VEX_OP_NEG: {
                if (ins.dst >= regCount) { break; }
                u8 dk = ctx.regKind[ins.dst];
                if (dk == (u8) VEX_PTX_VK_F32) {
                    string v = ptxLoadAsTemp(&ctx, ins.a, (u8) VEX_PTX_VK_F32, 0u);
                    ptxBufAppendFmt(&ctx.out, "    neg.f32 %%tf1, %s;\n", v);
                    ptxStoreFromTemp(&ctx, ins.dst, "%tf1", (u8) VEX_PTX_VK_F32);
                } else {
                    string v = ptxLoadAsTemp(&ctx, ins.a, (u8) VEX_PTX_VK_S32, 0u);
                    ptxBufAppendFmt(&ctx.out, "    neg.s32 %%ts1, %s;\n", v);
                    ptxStoreFromTemp(&ctx, ins.dst, "%ts1", (u8) VEX_PTX_VK_S32);
                }
                break;
            }

            case VEX_OP_BNOT: {
                if (ins.dst >= regCount) { break; }
                string v = ptxLoadAsTemp(&ctx, ins.a, (u8) VEX_PTX_VK_U32, 0u);
                ptxBufAppendFmt(&ctx.out, "    not.b32 %%tu1, %s;\n", v);
                ptxStoreFromTemp(&ctx, ins.dst, "%tu1", (u8) VEX_PTX_VK_U32);
                break;
            }

            case VEX_OP_NOT: {
                if (ins.dst >= regCount) { break; }
                string v = ptxLoadAsTemp(&ctx, ins.a, (u8) VEX_PTX_VK_PRED, 0u);
                ptxBufAppendFmt(&ctx.out, "    not.pred %%tp1, %s;\n", v);
                ptxStoreFromTemp(&ctx, ins.dst, "%tp1", (u8) VEX_PTX_VK_PRED);
                break;
            }

            case VEX_OP_AND:
            case VEX_OP_OR: {
                if (ins.dst >= regCount) { break; }
                string a = ptxLoadAsTemp(&ctx, ins.a, (u8) VEX_PTX_VK_PRED, 0u);
                string b = ptxLoadAsTemp(&ctx, ins.b, (u8) VEX_PTX_VK_PRED, 1u);
                ptxBufAppendFmt(&ctx.out, "    %s.pred %%tp2, %s, %s;\n",
                                ins.op == (u8) VEX_OP_AND ? "and" : "or", a, b);
                ptxStoreFromTemp(&ctx, ins.dst, "%tp2", (u8) VEX_PTX_VK_PRED);
                break;
            }

            case VEX_OP_CMP_EQ:
            case VEX_OP_CMP_NEQ:
            case VEX_OP_CMP_LT:
            case VEX_OP_CMP_LTE:
            case VEX_OP_CMP_GT:
            case VEX_OP_CMP_GTE: {
                if (ins.dst >= regCount) { break; }
                u8 ak = ins.a < regCount ? ctx.regKind[ins.a] : (u8) VEX_PTX_VK_U32;
                u8 bk = ins.b < regCount ? ctx.regKind[ins.b] : ak;
                u8 ck = (ak == (u8) VEX_PTX_VK_F32 || bk == (u8) VEX_PTX_VK_F32)
                            ? (u8) VEX_PTX_VK_F32
                            : ((ak == (u8) VEX_PTX_VK_S32) ? (u8) VEX_PTX_VK_S32 : (u8) VEX_PTX_VK_U32);
                string lhs = ptxLoadAsTemp(&ctx, ins.a, ck, 0u);
                string rhs = ptxLoadAsTemp(&ctx, ins.b, ck, 1u);
                string cmp = "eq";
                if (ins.op == (u8) VEX_OP_CMP_NEQ) { cmp = "ne"; }
                else if (ins.op == (u8) VEX_OP_CMP_LT) { cmp = "lt"; }
                else if (ins.op == (u8) VEX_OP_CMP_LTE) { cmp = "le"; }
                else if (ins.op == (u8) VEX_OP_CMP_GT) { cmp = "gt"; }
                else if (ins.op == (u8) VEX_OP_CMP_GTE) { cmp = "ge"; }
                string ty = (ck == (u8) VEX_PTX_VK_F32) ? ".f32"
                            : ((ck == (u8) VEX_PTX_VK_S32) ? ".s32" : ".u32");
                ptxBufAppendFmt(&ctx.out, "    setp.%s%s %%tp0, %s, %s;\n", cmp, ty, lhs, rhs);
                ptxStoreFromTemp(&ctx, ins.dst, "%tp0", (u8) VEX_PTX_VK_PRED);
                break;
            }

            case VEX_OP_SLICE_LEN: {
                if (ins.dst >= regCount || ins.a >= regCount || !ptxIsBufKind(ctx.regKind[ins.a])) { break; }
                char lbuf[32];
                snprintf(lbuf, sizeof(lbuf), "%%ru%u", (unsigned int) ctx.regLenSlot[ins.a]);
                ptxStoreFromTemp(&ctx, ins.dst, lbuf, (u8) VEX_PTX_VK_U32);
                break;
            }

            case VEX_OP_INDEX_GET: {
                if (ins.dst >= regCount || ins.a >= regCount || !ptxIsBufKind(ctx.regKind[ins.a])) { break; }
                u8 ek = ctx.regBufElem[ins.a];
                string idx = ptxLoadAsTemp(&ctx, ins.b, (u8) VEX_PTX_VK_U32, 0u);
                ptxBufAppendFmt(&ctx.out, "    mul.wide.u32 %%td0, %s, 4;\n", idx);
                ptxBufAppendFmt(&ctx.out, "    add.u64 %%td0, %%rd%u, %%td0;\n",
                                (unsigned int) ctx.regSlot[ins.a]);
                string dstT = ptxTempName(ek, 2u);
                string ty = (ek == (u8) VEX_PTX_VK_F32) ? ".f32"
                            : ((ek == (u8) VEX_PTX_VK_S32) ? ".s32" : ".u32");
                ptxBufAppendFmt(&ctx.out, "    ld.global%s %s, [%%td0];\n", ty, dstT);
                ptxStoreFromTemp(&ctx, ins.dst, dstT, ek);
                break;
            }

            case VEX_OP_INDEX_SET: {
                if (ins.dst >= regCount || !ptxIsBufKind(ctx.regKind[ins.dst])) { break; }
                u8 ek = ctx.regBufElem[ins.dst];
                string idx = ptxLoadAsTemp(&ctx, ins.a, (u8) VEX_PTX_VK_U32, 0u);
                string val = ptxLoadAsTemp(&ctx, ins.b, ek, 1u);
                ptxBufAppendFmt(&ctx.out, "    mul.wide.u32 %%td0, %s, 4;\n", idx);
                ptxBufAppendFmt(&ctx.out, "    add.u64 %%td0, %%rd%u, %%td0;\n",
                                (unsigned int) ctx.regSlot[ins.dst]);
                string ty = (ek == (u8) VEX_PTX_VK_F32) ? ".f32"
                            : ((ek == (u8) VEX_PTX_VK_S32) ? ".s32" : ".u32");
                ptxBufAppendFmt(&ctx.out, "    st.global%s [%%td0], %s;\n", ty, val);
                break;
            }

            case VEX_OP_ARG:
                if (ctx.argCount < 8u) {
                    ctx.argRegs[ctx.argCount] = (u32) ins.a;
                    ctx.argCount = ctx.argCount + 1u;
                }
                break;

            case VEX_OP_CALL_CLASS:
            case VEX_OP_CALL_BUILTIN: {
                VexStr clsN = ptxNameText(unit, ins.a);
                VexStr mthN = ptxNameText(unit, ins.b);
                if (VexStr_equalsC(clsN, "Discrete") &&
                    (VexStr_equalsC(mthN, "globalId") || VexStr_equalsC(mthN, "threadId"))) {
                    ptxBufAppend(&ctx.out, "    mov.u32 %tu0, %ctaid.x;\n");
                    ptxBufAppend(&ctx.out, "    mov.u32 %tu1, %ntid.x;\n");
                    ptxBufAppend(&ctx.out, "    mov.u32 %tu2, %tid.x;\n");
                    ptxBufAppend(&ctx.out, "    mad.lo.u32 %tu3, %tu0, %tu1, %tu2;\n");
                    ptxStoreFromTemp(&ctx, ins.dst, "%tu3", (u8) VEX_PTX_VK_U32);
                } else if (VexStr_equalsC(mthN, "sin") && ctx.argCount >= 1u) {
                    string a0 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[0], (u8) VEX_PTX_VK_F32, 0u);
                    ptxBufAppendFmt(&ctx.out, "    sin.approx.f32 %%tf2, %s;\n", a0);
                    ptxStoreFromTemp(&ctx, ins.dst, "%tf2", (u8) VEX_PTX_VK_F32);
                } else if (VexStr_equalsC(mthN, "cos") && ctx.argCount >= 1u) {
                    string a0 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[0], (u8) VEX_PTX_VK_F32, 0u);
                    ptxBufAppendFmt(&ctx.out, "    cos.approx.f32 %%tf2, %s;\n", a0);
                    ptxStoreFromTemp(&ctx, ins.dst, "%tf2", (u8) VEX_PTX_VK_F32);
                } else if (VexStr_equalsC(mthN, "sqrt") && ctx.argCount >= 1u) {
                    string a0 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[0], (u8) VEX_PTX_VK_F32, 0u);
                    ptxBufAppendFmt(&ctx.out, "    sqrt.approx.f32 %%tf2, %s;\n", a0);
                    ptxStoreFromTemp(&ctx, ins.dst, "%tf2", (u8) VEX_PTX_VK_F32);
                } else if (VexStr_equalsC(mthN, "abs") && ctx.argCount >= 1u) {
                    u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : (u8) VEX_PTX_VK_F32;
                    if (dk == (u8) VEX_PTX_VK_S32) {
                        string a0 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[0], (u8) VEX_PTX_VK_S32, 0u);
                        ptxBufAppendFmt(&ctx.out, "    abs.s32 %%ts2, %s;\n", a0);
                        ptxStoreFromTemp(&ctx, ins.dst, "%ts2", (u8) VEX_PTX_VK_S32);
                    } else {
                        string a0 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[0], (u8) VEX_PTX_VK_F32, 0u);
                        ptxBufAppendFmt(&ctx.out, "    abs.f32 %%tf2, %s;\n", a0);
                        ptxStoreFromTemp(&ctx, ins.dst, "%tf2", (u8) VEX_PTX_VK_F32);
                    }
                } else if (VexStr_equalsC(mthN, "floor") && ctx.argCount >= 1u) {
                    string a0 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[0], (u8) VEX_PTX_VK_F32, 0u);
                    ptxBufAppendFmt(&ctx.out, "    cvt.rmi.f32.f32 %%tf2, %s;\n", a0);
                    ptxStoreFromTemp(&ctx, ins.dst, "%tf2", (u8) VEX_PTX_VK_F32);
                } else if (VexStr_equalsC(mthN, "ceil") && ctx.argCount >= 1u) {
                    string a0 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[0], (u8) VEX_PTX_VK_F32, 0u);
                    ptxBufAppendFmt(&ctx.out, "    cvt.rpi.f32.f32 %%tf2, %s;\n", a0);
                    ptxStoreFromTemp(&ctx, ins.dst, "%tf2", (u8) VEX_PTX_VK_F32);
                } else if (VexStr_equalsC(mthN, "exp") && ctx.argCount >= 1u) {
                    string a0 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[0], (u8) VEX_PTX_VK_F32, 0u);
                    ptxBufAppendFmt(&ctx.out, "    mul.f32 %%tf1, %s, 0f3FB8AA3B;\n", a0);
                    ptxBufAppend(&ctx.out, "    ex2.approx.f32 %tf2, %tf1;\n");
                    ptxStoreFromTemp(&ctx, ins.dst, "%tf2", (u8) VEX_PTX_VK_F32);
                } else if (VexStr_equalsC(mthN, "log") && ctx.argCount >= 1u) {
                    string a0 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[0], (u8) VEX_PTX_VK_F32, 0u);
                    ptxBufAppendFmt(&ctx.out, "    lg2.approx.f32 %%tf1, %s;\n", a0);
                    ptxBufAppend(&ctx.out, "    mul.f32 %tf2, %tf1, 0f3F317218;\n");
                    ptxStoreFromTemp(&ctx, ins.dst, "%tf2", (u8) VEX_PTX_VK_F32);
                } else if ((VexStr_equalsC(mthN, "min") || VexStr_equalsC(mthN, "max")) && ctx.argCount >= 2u) {
                    u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : (u8) VEX_PTX_VK_F32;
                    string opS = VexStr_equalsC(mthN, "min") ? "min" : "max";
                    string a0 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[0], dk, 0u);
                    string a1 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[1], dk, 1u);
                    string res = ptxTempName(dk, 2u);
                    string ty = (dk == (u8) VEX_PTX_VK_F32) ? ".f32"
                                : ((dk == (u8) VEX_PTX_VK_S32) ? ".s32" : ".u32");
                    ptxBufAppendFmt(&ctx.out, "    %s%s %s, %s, %s;\n", opS, ty, res, a0, a1);
                    ptxStoreFromTemp(&ctx, ins.dst, res, dk);
                } else if (VexStr_equalsC(mthN, "clamp") && ctx.argCount >= 3u) {
                    string a0 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[0], (u8) VEX_PTX_VK_F32, 0u);
                    string a1 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[1], (u8) VEX_PTX_VK_F32, 1u);
                    string a2 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[2], (u8) VEX_PTX_VK_F32, 2u);
                    ptxBufAppendFmt(&ctx.out, "    max.f32 %%tf3, %s, %s;\n", a0, a1);
                    ptxBufAppendFmt(&ctx.out, "    min.f32 %%tf3, %%tf3, %s;\n", a2);
                    ptxStoreFromTemp(&ctx, ins.dst, "%tf3", (u8) VEX_PTX_VK_F32);
                } else if (VexStr_equalsC(mthN, "fma") && ctx.argCount >= 3u) {
                    string a0 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[0], (u8) VEX_PTX_VK_F32, 0u);
                    string a1 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[1], (u8) VEX_PTX_VK_F32, 1u);
                    string a2 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[2], (u8) VEX_PTX_VK_F32, 2u);
                    ptxBufAppendFmt(&ctx.out, "    fma.rn.f32 %%tf3, %s, %s, %s;\n", a0, a1, a2);
                    ptxStoreFromTemp(&ctx, ins.dst, "%tf3", (u8) VEX_PTX_VK_F32);
                } else if ((VexStr_equalsC(mthN, "mix") || VexStr_equalsC(mthN, "lerp")) && ctx.argCount >= 3u) {
                    string a0 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[0], (u8) VEX_PTX_VK_F32, 0u);
                    string a1 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[1], (u8) VEX_PTX_VK_F32, 1u);
                    string a2 = ptxLoadAsTemp(&ctx, (u16) ctx.argRegs[2], (u8) VEX_PTX_VK_F32, 2u);
                    ptxBufAppendFmt(&ctx.out, "    sub.f32 %%tf3, %s, %s;\n", a1, a0);
                    ptxBufAppendFmt(&ctx.out, "    fma.rn.f32 %%tf3, %%tf3, %s, %s;\n", a2, a0);
                    ptxStoreFromTemp(&ctx, ins.dst, "%tf3", (u8) VEX_PTX_VK_F32);
                }
                ctx.argCount = 0u;
                break;
            }

            case VEX_OP_LABEL:
                ptxBufAppendFmt(&ctx.out, "L_%u:\n", (unsigned int) ins.dst);
                break;

            case VEX_OP_JMP:
                ptxBufAppendFmt(&ctx.out, "    bra L_%u;\n", (unsigned int) ins.dst);
                break;

            case VEX_OP_BR_IF_FALSE: {
                string c = ptxLoadAsTemp(&ctx, ins.a, (u8) VEX_PTX_VK_PRED, 0u);
                ptxBufAppendFmt(&ctx.out, "    @!%s bra L_%u;\n", c, (unsigned int) ins.dst);
                break;
            }

            case VEX_OP_RET:
            case VEX_OP_RET_VOID:
                ptxBufAppend(&ctx.out, "    ret;\n");
                lastWasRet = true;
                break;

            default:
                break;
        }
    }

    if (!lastWasRet) {
        ptxBufAppend(&ctx.out, "    ret;\n");
    }
    ptxBufAppend(&ctx.out, "}\n");
    (*outMod).data = ctx.out.data;
    (*outMod).len = ctx.out.len;
    return ctx.out.data != nullptr;
}

bool vex_ptx_emit_unit(VexCompilerArena *arena,
                       readonly VexCompUnit *unit,
                       VexStr methodName,
                       VexStr smArch,
                       VexPtxModule *outMod,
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
        VexStr mname = ptxNameText(unit, (*meth).nameIdx);
        if (methodName.len > 0u && !VexStr_equals(mname, methodName)) {
            continue;
        }
        u32 lx = 64u;
        u32 ly = 1u;
        u32 lz = 1u;
        ptxFindDiscreteLocalSize(unit, (u16) m, &lx, &ly, &lz);
        if (outMethodName) {
            *outMethodName = mname;
        }
        return vex_ptx_emit_discrete_method(arena, unit, meth, mname, smArch, lx, ly, lz, outMod);
    }
    return false;
}
