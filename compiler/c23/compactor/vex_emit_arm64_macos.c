#include "compactor/compactor.h"

static bool VexArm64_isVoid(VexStr ty, bool isSlice)
{
    return !isSlice && (ty.len == 0u || VexStr_equalsC(ty, "void"));
}

static bool VexArm64_isF32(VexStr ty)
{
    return VexStr_equalsC(ty, "f32") || VexStr_equalsC(ty, "float");
}

static bool VexArm64_isF64(VexStr ty)
{
    return VexStr_equalsC(ty, "f64") || VexStr_equalsC(ty, "double");
}

static bool VexArm64_isFloat(VexStr ty)
{
    return VexArm64_isF32(ty) || VexArm64_isF64(ty);
}

static bool VexArm64_startsWithC(VexStr s, string pre)
{
    bytes plen = strlen(pre);
    if (s.len < plen) {
        return false;
    }
    return memcmp(s.data, pre, plen) == 0;
}

static bool VexArm64_endsWithC(VexStr s, string suf)
{
    bytes slen = strlen(suf);
    if (s.len < slen) {
        return false;
    }
    return memcmp(s.data + (s.len - slen), suf, slen) == 0;
}

static bool VexArm64_isUnsigned(VexStr ty)
{
    return VexStr_equalsC(ty, "u8") || VexStr_equalsC(ty, "utf8") ||
           VexStr_equalsC(ty, "u16") || VexStr_equalsC(ty, "u32") ||
           VexStr_equalsC(ty, "u64") || VexStr_equalsC(ty, "bytes") ||
           VexStr_equalsC(ty, "u128") || VexStr_equalsC(ty, "bool") ||
           VexStr_equalsC(ty, "enum") || VexStr_equalsC(ty, "bit1") ||
           VexStr_equalsC(ty, "bit2") || VexStr_equalsC(ty, "bit4") ||
           VexStr_equalsC(ty, "bit8") || VexStr_equalsC(ty, "bit16") ||
           VexStr_equalsC(ty, "bit32") || VexStr_equalsC(ty, "bit64");
}

static VexStr VexArm64_regType(readonly VexCompUnit *unit, readonly VexCompMethod *cm, u16 reg)
{
    if (reg >= (*cm).regCount) {
        return VexStr_fromC("i64");
    }
    u16 tidx = (*cm).regTypes[reg].typeIdx;
    if (tidx >= (*unit).nameCount) {
        return VexStr_fromC("i64");
    }
    return (*unit).names[tidx].text;
}

static fn VexArm64_emitEscapedAsciz(FILE *out, VexStr s)
{
    fputs("    .asciz \"", out);
    for (bytes i = 0u; i < s.len; i++) {
        u8 ch = (u8) s.data[i];
        if (ch == '\\' && i + 1u < s.len) {
            u8 nxt = (u8) s.data[i + 1u];
            if (nxt == 'n' || nxt == 't' || nxt == 'r' || nxt == '"' || nxt == '\\') {
                fputc('\\', out);
                fputc((int) nxt, out);
                i++;
                continue;
            }
        }
        if (ch == '\\' || ch == '"') {
            fputc('\\', out);
            fputc((int) ch, out);
        } else if (ch == '\n') {
            fputs("\\n", out);
        } else if (ch == '\t') {
            fputs("\\t", out);
        } else if (ch == '\r') {
            fputs("\\r", out);
        } else if (ch < 32u || ch >= 127u) {
            fprintf(out, "\\%03o", (unsigned int) ch);
        } else {
            fputc((int) ch, out);
        }
    }
    fputs("\"\n", out);
}

static fn VexArm64_emitImm64(FILE *out, string reg, u64 val)
{
    u16 h0 = (u16) (val & 0xFFFFu);
    u16 h1 = (u16) ((val >> 16u) & 0xFFFFu);
    u16 h2 = (u16) ((val >> 32u) & 0xFFFFu);
    u16 h3 = (u16) ((val >> 48u) & 0xFFFFu);
    fprintf(out, "    movz %s, #%u\n", reg, (unsigned int) h0);
    if (h1 != 0u) {
        fprintf(out, "    movk %s, #%u, lsl #16\n", reg, (unsigned int) h1);
    }
    if (h2 != 0u) {
        fprintf(out, "    movk %s, #%u, lsl #32\n", reg, (unsigned int) h2);
    }
    if (h3 != 0u) {
        fprintf(out, "    movk %s, #%u, lsl #48\n", reg, (unsigned int) h3);
    }
}

static string VexArm64_savedGprName(i8 slot)
{
    static readonly string names[10] = {
        "x19", "x20", "x21", "x22", "x23",
        "x24", "x25", "x26", "x27", "x28"
    };
    return names[(u32) slot];
}

static string VexArm64_gpr32From64(string reg64)
{
    static readonly string xnames[13] = {
        "x0", "x1", "x2", "x19", "x20", "x21", "x22",
        "x23", "x24", "x25", "x26", "x27", "x28"
    };
    static readonly string wnames[13] = {
        "w0", "w1", "w2", "w19", "w20", "w21", "w22",
        "w23", "w24", "w25", "w26", "w27", "w28"
    };
    for (u32 i = 0u; i < 13u; i++) {
        if (strcmp(reg64, xnames[i]) == 0) {
            return wnames[i];
        }
    }
    return "w0";
}

static string VexArm64_savedFprName(i8 slot, bool isF32)
{
    static readonly string dnames[8] = {
        "d8", "d9", "d10", "d11", "d12", "d13", "d14", "d15"
    };
    static readonly string snames[8] = {
        "s8", "s9", "s10", "s11", "s12", "s13", "s14", "s15"
    };
    u32 idx = (u32) (slot - 10);
    return isF32 ? snames[idx] : dnames[idx];
}

static fn VexArm64_emitLoadGpr(FILE *out, readonly i8 *regSlot, u16 regCount, string reg, u16 vreg)
{
    if (vreg < 512u && vreg < regCount && regSlot[vreg] >= 0 && regSlot[vreg] < 10) {
        string src = VexArm64_savedGprName(regSlot[vreg]);
        if (strcmp(reg, src) != 0) {
            fprintf(out, "    mov %s, %s\n", reg, src);
        }
        return;
    }
    u32 off = 16u + (u32) vreg * 8u;
    if (off <= 32760u) {
        fprintf(out, "    ldr %s, [sp, #%u]\n", reg, (unsigned int) off);
    } else {
        VexArm64_emitImm64(out, "x16", (u64) off);
        fprintf(out, "    ldr %s, [sp, x16]\n", reg);
    }
}

static fn VexArm64_emitStoreGpr(FILE *out, readonly i8 *regSlot, u16 regCount, string reg, u16 vreg)
{
    if (vreg < 512u && vreg < regCount && regSlot[vreg] >= 0 && regSlot[vreg] < 10) {
        string dst = VexArm64_savedGprName(regSlot[vreg]);
        if (strcmp(reg, "xzr") == 0) {
            fprintf(out, "    mov %s, #0\n", dst);
        } else if (strcmp(dst, reg) != 0) {
            fprintf(out, "    mov %s, %s\n", dst, reg);
        }
        return;
    }
    u32 off = 16u + (u32) vreg * 8u;
    if (off <= 32760u) {
        fprintf(out, "    str %s, [sp, #%u]\n", reg, (unsigned int) off);
    } else {
        VexArm64_emitImm64(out, "x16", (u64) off);
        fprintf(out, "    str %s, [sp, x16]\n", reg);
    }
}

static fn VexArm64_emitLoadFpr(FILE *out, readonly i8 *regSlot, u16 regCount, string regNum, u16 vreg, bool isF32)
{
    char prefix = isF32 ? 's' : 'd';
    if (vreg < 512u && vreg < regCount && regSlot[vreg] >= 10 && regSlot[vreg] < 18) {
        string src = VexArm64_savedFprName(regSlot[vreg], isF32);
        fprintf(out, "    fmov %c%s, %s\n", prefix, regNum, src);
        return;
    }
    u32 off = 16u + (u32) vreg * 8u;
    if (off <= 16380u) {
        fprintf(out, "    ldr %c%s, [sp, #%u]\n", prefix, regNum, (unsigned int) off);
    } else {
        VexArm64_emitImm64(out, "x16", (u64) off);
        fprintf(out, "    ldr %c%s, [sp, x16]\n", prefix, regNum);
    }
}

static fn VexArm64_emitStoreFpr(FILE *out, readonly i8 *regSlot, u16 regCount, string regNum, u16 vreg, bool isF32)
{
    char prefix = isF32 ? 's' : 'd';
    if (vreg < 512u && vreg < regCount && regSlot[vreg] >= 10 && regSlot[vreg] < 18) {
        string dst = VexArm64_savedFprName(regSlot[vreg], isF32);
        fprintf(out, "    fmov %s, %c%s\n", dst, prefix, regNum);
        return;
    }
    u32 off = 16u + (u32) vreg * 8u;
    if (off <= 16380u) {
        fprintf(out, "    str %c%s, [sp, #%u]\n", prefix, regNum, (unsigned int) off);
    } else {
        VexArm64_emitImm64(out, "x16", (u64) off);
        fprintf(out, "    str %c%s, [sp, x16]\n", prefix, regNum);
    }
}

static string VexArm64_readGpr(FILE *out, readonly i8 *regSlot, u16 regCount, u16 vreg, string scratch)
{
    if (vreg < 512u && vreg < regCount && regSlot[vreg] >= 0 && regSlot[vreg] < 10) {
        return VexArm64_savedGprName(regSlot[vreg]);
    }
    VexArm64_emitLoadGpr(out, regSlot, regCount, scratch, vreg);
    return scratch;
}

static string VexArm64_dstGpr(readonly i8 *regSlot, u16 regCount, u16 vreg, string scratch)
{
    if (vreg < 512u && vreg < regCount && regSlot[vreg] >= 0 && regSlot[vreg] < 10) {
        return VexArm64_savedGprName(regSlot[vreg]);
    }
    return scratch;
}

static fn VexArm64_finishGpr(FILE *out, readonly i8 *regSlot, u16 regCount, u16 vreg, string scratch)
{
    if (vreg < 512u && vreg < regCount && regSlot[vreg] >= 0 && regSlot[vreg] < 10) {
        return;
    }
    VexArm64_emitStoreGpr(out, regSlot, regCount, scratch, vreg);
}

static string VexArm64_readFpr(FILE *out, readonly i8 *regSlot, u16 regCount, u16 vreg, bool isF32, string scratchNum, string scratchFull)
{
    if (vreg < 512u && vreg < regCount && regSlot[vreg] >= 10 && regSlot[vreg] < 18) {
        return VexArm64_savedFprName(regSlot[vreg], isF32);
    }
    VexArm64_emitLoadFpr(out, regSlot, regCount, scratchNum, vreg, isF32);
    return scratchFull;
}

static string VexArm64_dstFpr(readonly i8 *regSlot, u16 regCount, u16 vreg, bool isF32, string scratchFull)
{
    if (vreg < 512u && vreg < regCount && regSlot[vreg] >= 10 && regSlot[vreg] < 18) {
        return VexArm64_savedFprName(regSlot[vreg], isF32);
    }
    return scratchFull;
}

static fn VexArm64_finishFpr(FILE *out, readonly i8 *regSlot, u16 regCount, u16 vreg, bool isF32, string scratchNum)
{
    if (vreg < 512u && vreg < regCount && regSlot[vreg] >= 10 && regSlot[vreg] < 18) {
        return;
    }
    VexArm64_emitStoreFpr(out, regSlot, regCount, scratchNum, vreg, isF32);
}

static fn VexArm64_emitSubSp(FILE *out, u32 bytesCount)
{
    if (bytesCount <= 4095u) {
        fprintf(out, "    sub sp, sp, #%u\n", (unsigned int) bytesCount);
    } else {
        VexArm64_emitImm64(out, "x16", (u64) bytesCount);
        fputs("    sub sp, sp, x16\n", out);
    }
}

static fn VexArm64_emitAddSp(FILE *out, u32 bytesCount)
{
    if (bytesCount <= 4095u) {
        fprintf(out, "    add sp, sp, #%u\n", (unsigned int) bytesCount);
    } else {
        VexArm64_emitImm64(out, "x16", (u64) bytesCount);
        fputs("    add sp, sp, x16\n", out);
    }
}

static fn VexArm64_emitPairOp(FILE *out, string op, string r0, string r1, u32 off)
{
    if (off <= 504u) {
        fprintf(out, "    %s %s, %s, [sp, #%u]\n", op, r0, r1, (unsigned int) off);
    } else {
        VexArm64_emitImm64(out, "x16", (u64) off);
        fputs("    add x16, sp, x16\n", out);
        fprintf(out, "    %s %s, %s, [x16]\n", op, r0, r1);
    }
}

static fn VexArm64_analyzeRegs(readonly VexCompUnit *unit, readonly VexCompMethod *cm,
                               i8 *regSlot, u32 *useCount, u32 *outGprUsed, u32 *outFprUsed)
{
    u32 score[512];
    memset(score, 0, sizeof(score));
    memset(useCount, 0, sizeof(u32) * 512u);
    for (u32 i = 0u; i < 512u; i++) {
        regSlot[i] = -1;
    }

    u32 labelPos[256];
    for (u32 i = 0u; i < 256u; i++) {
        labelPos[i] = 0xFFFFFFFFu;
    }
    u32 loopStart[64];
    u32 loopEnd[64];
    u32 loopCount = 0u;

    for (u32 k = 0u; k < (*cm).instrCount; k++) {
        readonly VexCompInstr *ins = &(*cm).instrs[k];
        if ((*ins).op == (u8) VEX_OP_LABEL && (*ins).dst < 256u) {
            labelPos[(*ins).dst] = k;
        } else if (((*ins).op == (u8) VEX_OP_JMP || (*ins).op == (u8) VEX_OP_BR_IF_FALSE) &&
                   (*ins).dst < 256u && labelPos[(*ins).dst] < k && loopCount < 64u) {
            loopStart[loopCount] = labelPos[(*ins).dst];
            loopEnd[loopCount] = k;
            loopCount++;
        }
    }

    for (u32 k = 0u; k < (*cm).instrCount; k++) {
        readonly VexCompInstr *ins = &(*cm).instrs[k];
        u32 w = 1u;
        for (u32 lp = 0u; lp < loopCount; lp++) {
            if (k >= loopStart[lp] && k <= loopEnd[lp] && w < 10000u) {
                w *= 10u;
            }
        }
        u8 op = (*ins).op;
        if (op == (u8) VEX_OP_CONST_I64 || op == (u8) VEX_OP_CONST_F64 ||
            op == (u8) VEX_OP_CONST_STR || op == (u8) VEX_OP_CONST_BOOL ||
            op == (u8) VEX_OP_CONST_NULL || op == (u8) VEX_OP_CALL_LOCAL ||
            op == (u8) VEX_OP_CALL_EXTERN || op == (u8) VEX_OP_CALL_CLASS ||
            op == (u8) VEX_OP_CALL_BUILTIN) {
            if ((*ins).dst < 512u) {
                score[(*ins).dst] += w;
            }
        } else if (op == (u8) VEX_OP_MOV || op == (u8) VEX_OP_NEG ||
                   op == (u8) VEX_OP_NOT || op == (u8) VEX_OP_BNOT ||
                   op == (u8) VEX_OP_CAST || op == (u8) VEX_OP_BITCAST) {
            if ((*ins).dst < 512u) {
                score[(*ins).dst] += w;
            }
            if ((*ins).a < 512u) {
                score[(*ins).a] += w;
                useCount[(*ins).a]++;
            }
        } else if (op == (u8) VEX_OP_ADD || op == (u8) VEX_OP_SUB ||
                   op == (u8) VEX_OP_MUL || op == (u8) VEX_OP_DIV ||
                   op == (u8) VEX_OP_MOD || op == (u8) VEX_OP_BAND ||
                   op == (u8) VEX_OP_BOR || op == (u8) VEX_OP_BXOR ||
                   op == (u8) VEX_OP_SHL || op == (u8) VEX_OP_SHR ||
                   op == (u8) VEX_OP_CMP_EQ || op == (u8) VEX_OP_CMP_NEQ ||
                   op == (u8) VEX_OP_CMP_LT || op == (u8) VEX_OP_CMP_LTE ||
                   op == (u8) VEX_OP_CMP_GT || op == (u8) VEX_OP_CMP_GTE ||
                   op == (u8) VEX_OP_AND || op == (u8) VEX_OP_OR) {
            if ((*ins).dst < 512u) {
                score[(*ins).dst] += w;
            }
            if ((*ins).a < 512u) {
                score[(*ins).a] += w;
                useCount[(*ins).a]++;
            }
            if ((*ins).b < 512u) {
                score[(*ins).b] += w;
                useCount[(*ins).b]++;
            }
        } else if (op == (u8) VEX_OP_ARG || op == (u8) VEX_OP_BR_IF_FALSE ||
                   op == (u8) VEX_OP_RET) {
            if ((*ins).a < 512u) {
                score[(*ins).a] += w;
                useCount[(*ins).a]++;
            }
        }
    }

    u32 maxR = (*cm).regCount < 512u ? (u32) (*cm).regCount : 512u;
    u32 gprUsed = 0u;
    for (u32 slot = 0u; slot < 10u; slot++) {
        u32 bestScore = 0u;
        u32 bestReg = 0xFFFFFFFFu;
        for (u32 r = 0u; r < maxR; r++) {
            if (regSlot[r] >= 0 || score[r] <= bestScore) {
                continue;
            }
            VexStr rty = VexArm64_regType(unit, cm, (u16) r);
            if (VexArm64_isVoid(rty, (*cm).regTypes[r].isSlice) || VexArm64_isFloat(rty)) {
                continue;
            }
            bestScore = score[r];
            bestReg = r;
        }
        if (bestReg == 0xFFFFFFFFu) {
            break;
        }
        regSlot[bestReg] = (i8) slot;
        gprUsed++;
    }

    u32 fprUsed = 0u;
    for (u32 slot = 0u; slot < 8u; slot++) {
        u32 bestScore = 0u;
        u32 bestReg = 0xFFFFFFFFu;
        for (u32 r = 0u; r < maxR; r++) {
            if (regSlot[r] >= 0 || score[r] <= bestScore) {
                continue;
            }
            VexStr rty = VexArm64_regType(unit, cm, (u16) r);
            if (VexArm64_isVoid(rty, (*cm).regTypes[r].isSlice) || !VexArm64_isFloat(rty)) {
                continue;
            }
            bestScore = score[r];
            bestReg = r;
        }
        if (bestReg == 0xFFFFFFFFu) {
            break;
        }
        regSlot[bestReg] = (i8) (10u + slot);
        fprUsed++;
    }

    *outGprUsed = gprUsed;
    *outFprUsed = fprUsed;
}

static bool VexArm64_isCmpOp(u8 op)
{
    return op == (u8) VEX_OP_CMP_EQ || op == (u8) VEX_OP_CMP_NEQ ||
           op == (u8) VEX_OP_CMP_LT || op == (u8) VEX_OP_CMP_LTE ||
           op == (u8) VEX_OP_CMP_GT || op == (u8) VEX_OP_CMP_GTE;
}

static fn VexArm64_emitCmp(FILE *out, readonly VexCompUnit *unit, readonly VexCompMethod *cm,
                           readonly i8 *regSlot, readonly VexCompInstr *ins,
                           string *outCond, string *outInvCond)
{
    VexStr aty = VexArm64_regType(unit, cm, (*ins).a);
    string cond = "eq";
    string invCond = "ne";
    if (VexArm64_isFloat(aty)) {
        bool f32 = VexArm64_isF32(aty);
        string rA = VexArm64_readFpr(out, regSlot, (*cm).regCount, (*ins).a, f32, "0", f32 ? "s0" : "d0");
        string rB = VexArm64_readFpr(out, regSlot, (*cm).regCount, (*ins).b, f32, "1", f32 ? "s1" : "d1");
        fprintf(out, "    fcmp %s, %s\n", rA, rB);
        if ((*ins).op == (u8) VEX_OP_CMP_EQ) {
            cond = "eq";
            invCond = "ne";
        } else if ((*ins).op == (u8) VEX_OP_CMP_NEQ) {
            cond = "ne";
            invCond = "eq";
        } else if ((*ins).op == (u8) VEX_OP_CMP_LT) {
            cond = "mi";
            invCond = "pl";
        } else if ((*ins).op == (u8) VEX_OP_CMP_LTE) {
            cond = "ls";
            invCond = "hi";
        } else if ((*ins).op == (u8) VEX_OP_CMP_GT) {
            cond = "gt";
            invCond = "le";
        } else {
            cond = "ge";
            invCond = "lt";
        }
    } else {
        bool isU = VexArm64_isUnsigned(aty);
        string rA = VexArm64_readGpr(out, regSlot, (*cm).regCount, (*ins).a, "x0");
        string rB = VexArm64_readGpr(out, regSlot, (*cm).regCount, (*ins).b, "x1");
        fprintf(out, "    cmp %s, %s\n", rA, rB);
        if ((*ins).op == (u8) VEX_OP_CMP_EQ) {
            cond = "eq";
            invCond = "ne";
        } else if ((*ins).op == (u8) VEX_OP_CMP_NEQ) {
            cond = "ne";
            invCond = "eq";
        } else if ((*ins).op == (u8) VEX_OP_CMP_LT) {
            cond = isU ? "lo" : "lt";
            invCond = isU ? "hs" : "ge";
        } else if ((*ins).op == (u8) VEX_OP_CMP_LTE) {
            cond = isU ? "ls" : "le";
            invCond = isU ? "hi" : "gt";
        } else if ((*ins).op == (u8) VEX_OP_CMP_GT) {
            cond = isU ? "hi" : "gt";
            invCond = isU ? "ls" : "le";
        } else {
            cond = isU ? "hs" : "ge";
            invCond = isU ? "lo" : "lt";
        }
    }
    *outCond = cond;
    *outInvCond = invCond;
}

static fn VexArm64_emitBitcast(FILE *out, readonly VexCompUnit *unit, readonly VexCompMethod *cm,
                               readonly i8 *regSlot, u16 dstReg, u16 srcReg)
{
    VexStr dty = VexArm64_regType(unit, cm, dstReg);
    VexStr sty = VexArm64_regType(unit, cm, srcReg);
    bool dstFloat = VexArm64_isFloat(dty);
    bool srcFloat = VexArm64_isFloat(sty);
    if (dstFloat && !srcFloat) {
        bool df32 = VexArm64_isF32(dty);
        string rA = VexArm64_readGpr(out, regSlot, (*cm).regCount, srcReg, "x0");
        string rD = VexArm64_dstFpr(regSlot, (*cm).regCount, dstReg, df32, df32 ? "s0" : "d0");
        if (df32) {
            fprintf(out, "    fmov %s, %s\n", rD, VexArm64_gpr32From64(rA));
        } else {
            fprintf(out, "    fmov %s, %s\n", rD, rA);
        }
        VexArm64_finishFpr(out, regSlot, (*cm).regCount, dstReg, df32, "0");
    } else if (!dstFloat && srcFloat) {
        bool sf32 = VexArm64_isF32(sty);
        string rA = VexArm64_readFpr(out, regSlot, (*cm).regCount, srcReg, sf32, "0", sf32 ? "s0" : "d0");
        string rD = VexArm64_dstGpr(regSlot, (*cm).regCount, dstReg, "x0");
        if (sf32) {
            fprintf(out, "    fmov %s, %s\n", VexArm64_gpr32From64(rD), rA);
        } else {
            fprintf(out, "    fmov %s, %s\n", rD, rA);
        }
        VexArm64_finishGpr(out, regSlot, (*cm).regCount, dstReg, "x0");
    } else if (dstFloat && srcFloat) {
        bool sf32 = VexArm64_isF32(sty);
        bool df32 = VexArm64_isF32(dty);
        string rA = VexArm64_readFpr(out, regSlot, (*cm).regCount, srcReg, sf32, "0", sf32 ? "s0" : "d0");
        string rD = VexArm64_dstFpr(regSlot, (*cm).regCount, dstReg, df32, df32 ? "s0" : "d0");
        if (sf32 != df32) {
            fprintf(out, "    fcvt %s, %s\n", rD, rA);
        } else if (strcmp(rD, rA) != 0) {
            fprintf(out, "    fmov %s, %s\n", rD, rA);
        }
        VexArm64_finishFpr(out, regSlot, (*cm).regCount, dstReg, df32, "0");
    } else {
        string rA = VexArm64_readGpr(out, regSlot, (*cm).regCount, srcReg, "x0");
        string rD = VexArm64_dstGpr(regSlot, (*cm).regCount, dstReg, "x0");
        if (VexStr_equalsC(dty, "bit32") || VexStr_equalsC(dty, "u32")) {
            fprintf(out, "    mov %s, %s\n", VexArm64_gpr32From64(rD), VexArm64_gpr32From64(rA));
        } else if (VexStr_equalsC(dty, "bit16") || VexStr_equalsC(dty, "u16")) {
            fprintf(out, "    and %s, %s, #65535\n", rD, rA);
        } else if (VexStr_equalsC(dty, "bit8") || VexStr_equalsC(dty, "u8")) {
            fprintf(out, "    and %s, %s, #255\n", rD, rA);
        } else if (VexStr_equalsC(dty, "bit4")) {
            fprintf(out, "    and %s, %s, #15\n", rD, rA);
        } else if (VexStr_equalsC(dty, "bit2")) {
            fprintf(out, "    and %s, %s, #3\n", rD, rA);
        } else if (VexStr_equalsC(dty, "bit1")) {
            fprintf(out, "    and %s, %s, #1\n", rD, rA);
        } else if (strcmp(rD, rA) != 0) {
            fprintf(out, "    mov %s, %s\n", rD, rA);
        }
        VexArm64_finishGpr(out, regSlot, (*cm).regCount, dstReg, "x0");
    }
}

static fn VexArm64_emitNeonMatmulF32(FILE *out)
{
    fputs("\n    .p2align 4\n", out);
    fputs("L_vex_neon_matmul_f32:\n", out);
    fputs("    mov x4, #0\n", out);
    fputs("    mov x5, x3\n", out);
    fputs("L_vex_neon_matmul_f32_rows:\n", out);
    fputs("    cmp x3, #8\n", out);
    fputs("    b.lt L_vex_mm_done\n", out);
    fputs("    cmp x4, x5\n", out);
    fputs("    b.ge L_vex_mm_done\n", out);
    fputs("    lsl x17, x3, #2\n", out);
    fputs("    lsl x16, x17, #2\n", out);
    fputs("    madd x7, x4, x17, x0\n", out);
    fputs("    madd x15, x4, x17, x2\n", out);
    fputs("L_vex_mm_i:\n", out);
    fputs("    mov x6, #0\n", out);
    fputs("L_vex_mm_j:\n", out);
    fputs("    movi v16.4s, #0\n", out);
    fputs("    movi v17.4s, #0\n", out);
    fputs("    movi v18.4s, #0\n", out);
    fputs("    movi v19.4s, #0\n", out);
    fputs("    movi v20.4s, #0\n", out);
    fputs("    movi v21.4s, #0\n", out);
    fputs("    movi v22.4s, #0\n", out);
    fputs("    movi v23.4s, #0\n", out);
    fputs("    mov x8, x7\n", out);
    fputs("    add x9, x8, x17\n", out);
    fputs("    add x10, x9, x17\n", out);
    fputs("    add x11, x10, x17\n", out);
    fputs("    add x12, x1, x6, lsl #2\n", out);
    fputs("    mov x13, x3\n", out);
    fputs("L_vex_mm_k:\n", out);
    fputs("    ldp q0, q5, [x12]\n", out);
    fputs("    add x12, x12, x17\n", out);
    fputs("    ldr s1, [x8], #4\n", out);
    fputs("    ldr s2, [x9], #4\n", out);
    fputs("    ldr s3, [x10], #4\n", out);
    fputs("    ldr s4, [x11], #4\n", out);
    fputs("    fmla v16.4s, v0.4s, v1.s[0]\n", out);
    fputs("    fmla v17.4s, v0.4s, v2.s[0]\n", out);
    fputs("    fmla v18.4s, v0.4s, v3.s[0]\n", out);
    fputs("    fmla v19.4s, v0.4s, v4.s[0]\n", out);
    fputs("    fmla v20.4s, v5.4s, v1.s[0]\n", out);
    fputs("    fmla v21.4s, v5.4s, v2.s[0]\n", out);
    fputs("    fmla v22.4s, v5.4s, v3.s[0]\n", out);
    fputs("    fmla v23.4s, v5.4s, v4.s[0]\n", out);
    fputs("    subs x13, x13, #1\n", out);
    fputs("    b.ne L_vex_mm_k\n", out);
    fputs("    add x14, x15, x6, lsl #2\n", out);
    fputs("    stp q16, q20, [x14]\n", out);
    fputs("    add x14, x14, x17\n", out);
    fputs("    stp q17, q21, [x14]\n", out);
    fputs("    add x14, x14, x17\n", out);
    fputs("    stp q18, q22, [x14]\n", out);
    fputs("    add x14, x14, x17\n", out);
    fputs("    stp q19, q23, [x14]\n", out);
    fputs("    add x6, x6, #8\n", out);
    fputs("    cmp x6, x3\n", out);
    fputs("    b.lt L_vex_mm_j\n", out);
    fputs("    add x7, x7, x16\n", out);
    fputs("    add x15, x15, x16\n", out);
    fputs("    add x4, x4, #4\n", out);
    fputs("    cmp x4, x5\n", out);
    fputs("    b.lt L_vex_mm_i\n", out);
    fputs("L_vex_mm_done:\n", out);
    fputs("    ret\n", out);
}

static fn VexArm64_emitMethod(FILE *out, readonly VexCompUnit *unit, readonly VexCompMethod *cm,
                              u32 methodIdx, bool *needNeonMatmul)
{
    VexStr prefix = (*unit).symbolPrefix.len > 0u ? (*unit).symbolPrefix : (*unit).className;
    VexStr mname = (*unit).names[(*cm).nameIdx].text;
    VexStr rty = (*unit).names[(*cm).retTypeIdx].text;
    bool retVoid = VexArm64_isVoid(rty, (*cm).retIsSlice);
    bool retFloat = !retVoid && VexArm64_isFloat(rty);
    bool retF32 = !retVoid && VexArm64_isF32(rty);

    i8 regSlot[512];
    u32 useCount[512];
    u32 gprUsed = 0u;
    u32 fprUsed = 0u;
    VexArm64_analyzeRegs(unit, cm, regSlot, useCount, &gprUsed, &fprUsed);

    u32 slotsBytes = (u32) (*cm).regCount * 8u;
    u32 saveBase = (16u + slotsBytes + 15u) & ~15u;
    u32 gprPairs = (gprUsed + 1u) / 2u;
    u32 fprPairs = (fprUsed + 1u) / 2u;
    u32 fpOff = saveBase + (gprPairs + fprPairs) * 16u;
    u32 frameSize = fpOff + 16u;

    fputs("\n    .p2align 2\n", out);
    if (((*cm).flags & VEX_CFN_PRIVATE) == 0u) {
        fprintf(out, "    .globl _%.*s_%.*s\n",
                (i32) prefix.len, prefix.data,
                (i32) mname.len, mname.data);
    }
    fprintf(out, "_%.*s_%.*s:\n",
            (i32) prefix.len, prefix.data,
            (i32) mname.len, mname.data);

    VexArm64_emitSubSp(out, frameSize);
    for (u32 p = 0u; p < gprPairs; p++) {
        string r0 = VexArm64_savedGprName((i8) (p * 2u));
        string r1 = VexArm64_savedGprName((i8) (p * 2u + 1u));
        VexArm64_emitPairOp(out, "stp", r0, r1, saveBase + p * 16u);
    }
    for (u32 p = 0u; p < fprPairs; p++) {
        string r0 = VexArm64_savedFprName((i8) (10u + p * 2u), false);
        string r1 = VexArm64_savedFprName((i8) (10u + p * 2u + 1u), false);
        VexArm64_emitPairOp(out, "stp", r0, r1, saveBase + (gprPairs + p) * 16u);
    }
    if (fpOff <= 504u) {
        fprintf(out, "    stp x29, x30, [sp, #%u]\n", (unsigned int) fpOff);
        fprintf(out, "    add x29, sp, #%u\n", (unsigned int) fpOff);
    } else {
        VexArm64_emitImm64(out, "x16", (u64) fpOff);
        fputs("    add x16, sp, x16\n", out);
        fputs("    stp x29, x30, [x16]\n", out);
        fputs("    mov x29, x16\n", out);
    }

    u32 gIdx = 0u;
    u32 fIdx = 0u;
    for (u16 p = 0u; p < (*cm).paramCount; p++) {
        VexStr pty = (*unit).names[(*cm).params[p].typeIdx].text;
        if (VexArm64_isFloat(pty) && fIdx < 8u) {
            char fnum[4];
            snprintf(fnum, sizeof(fnum), "%u", (unsigned int) fIdx);
            VexArm64_emitStoreFpr(out, regSlot, (*cm).regCount, fnum, p, VexArm64_isF32(pty));
            fIdx++;
        } else if (gIdx < 8u) {
            char xreg[8];
            snprintf(xreg, sizeof(xreg), "x%u", (unsigned int) gIdx);
            VexArm64_emitStoreGpr(out, regSlot, (*cm).regCount, xreg, p);
            gIdx++;
        }
    }

    for (u16 r = (*cm).paramCount; r < (*cm).regCount; r++) {
        if (r < 512u && regSlot[r] >= 10 && regSlot[r] < 18) {
            string dreg = VexArm64_savedFprName(regSlot[r], false);
            fprintf(out, "    fmov %s, xzr\n", dreg);
        } else {
            VexArm64_emitStoreGpr(out, regSlot, (*cm).regCount, "xzr", r);
        }
    }

    u16 pendingArgs[16];
    memset(pendingArgs, 0, sizeof(pendingArgs));
    u16 regStrIdx[512];
    for (u32 i = 0u; i < 512u; i++) {
        regStrIdx[i] = 0xFFFFu;
    }

    u32 invLoopCmp[256];
    u16 invLoopEnd[256];
    for (u32 i = 0u; i < 256u; i++) {
        invLoopCmp[i] = 0xFFFFFFFFu;
        invLoopEnd[i] = 0u;
    }
    for (u32 k = 0u; k + 2u < (*cm).instrCount; k++) {
        readonly VexCompInstr *i0 = &(*cm).instrs[k];
        readonly VexCompInstr *i1 = &(*cm).instrs[k + 1u];
        readonly VexCompInstr *i2 = &(*cm).instrs[k + 2u];
        if ((*i0).op != (u8) VEX_OP_LABEL || (*i0).dst >= 256u) {
            continue;
        }
        if (!VexArm64_isCmpOp((*i1).op) || (*i1).dst >= 512u || useCount[(*i1).dst] != 1u) {
            continue;
        }
        if ((*i2).op != (u8) VEX_OP_BR_IF_FALSE || (*i2).a != (*i1).dst) {
            continue;
        }
        u16 topLbl = (*i0).dst;
        bool ok = true;
        bool hasBack = false;
        for (u32 j = 0u; j < (*cm).instrCount; j++) {
            readonly VexCompInstr *ij = &(*cm).instrs[j];
            if ((*ij).op == (u8) VEX_OP_JMP && (*ij).dst == topLbl) {
                if (j <= k + 2u) {
                    ok = false;
                    break;
                }
                hasBack = true;
            } else if ((*ij).op == (u8) VEX_OP_BR_IF_FALSE && (*ij).dst == topLbl) {
                ok = false;
                break;
            }
        }
        if (ok && hasBack) {
            invLoopCmp[topLbl] = k + 1u;
            invLoopEnd[topLbl] = (*i2).dst;
        }
    }

    for (u32 k = 0u; k < (*cm).instrCount; k++) {
        readonly VexCompInstr *ins = &(*cm).instrs[k];
        switch ((*ins).op) {
            case VEX_OP_NOP:
                break;
            case VEX_OP_CONST_I64: {
                u64 immVal = (u64) (*ins).imm;
                if (immVal <= 4095u && (*ins).dst < 512u && useCount[(*ins).dst] == 1u && k + 1u < (*cm).instrCount) {
                    readonly VexCompInstr *next = &(*cm).instrs[k + 1u];
                    bool isImmAdd = (*next).op == (u8) VEX_OP_ADD && ((*next).a == (*ins).dst || (*next).b == (*ins).dst);
                    bool isImmSub = (*next).op == (u8) VEX_OP_SUB && (*next).b == (*ins).dst;
                    if (isImmAdd || isImmSub) {
                        VexStr nty = VexArm64_regType(unit, cm, (*next).dst);
                        if (!VexArm64_isFloat(nty)) {
                            u16 otherReg = ((*next).a == (*ins).dst) ? (*next).b : (*next).a;
                            u16 finalDst = (*next).dst;
                            u32 skip = 1u;
                            if (finalDst < 512u && useCount[finalDst] == 1u && k + 2u < (*cm).instrCount) {
                                readonly VexCompInstr *movIns = &(*cm).instrs[k + 2u];
                                if ((*movIns).op == (u8) VEX_OP_MOV && (*movIns).a == finalDst) {
                                    VexStr mty = VexArm64_regType(unit, cm, (*movIns).dst);
                                    if (!VexArm64_isVoid(mty, (*cm).regTypes[(*movIns).dst].isSlice) && !VexArm64_isFloat(mty)) {
                                        finalDst = (*movIns).dst;
                                        skip = 2u;
                                    }
                                }
                            }
                            string rO = VexArm64_readGpr(out, regSlot, (*cm).regCount, otherReg, "x0");
                            string rD = VexArm64_dstGpr(regSlot, (*cm).regCount, finalDst, "x0");
                            fprintf(out, "    %s %s, %s, #%u\n", isImmSub ? "sub" : "add", rD, rO, (unsigned int) immVal);
                            VexArm64_finishGpr(out, regSlot, (*cm).regCount, finalDst, "x0");
                            k += skip;
                            break;
                        }
                    }
                }
                string dstR = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                VexArm64_emitImm64(out, dstR, immVal);
                VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                break;
            }
            case VEX_OP_CONST_F64: {
                VexStr dty = VexArm64_regType(unit, cm, (*ins).dst);
                bool f32 = VexArm64_isF32(dty);
                VexArm64_emitImm64(out, "x0", (u64) (*ins).imm);
                if (f32) {
                    string dstR = VexArm64_dstFpr(regSlot, (*cm).regCount, (*ins).dst, true, "s0");
                    fputs("    fmov d0, x0\n", out);
                    fprintf(out, "    fcvt %s, d0\n", dstR);
                    VexArm64_finishFpr(out, regSlot, (*cm).regCount, (*ins).dst, true, "0");
                } else {
                    string dstR = VexArm64_dstFpr(regSlot, (*cm).regCount, (*ins).dst, false, "d0");
                    fprintf(out, "    fmov %s, x0\n", dstR);
                    VexArm64_finishFpr(out, regSlot, (*cm).regCount, (*ins).dst, false, "0");
                }
                break;
            }
            case VEX_OP_CONST_STR: {
                if ((*ins).dst < 512u) {
                    regStrIdx[(*ins).dst] = (*ins).a;
                }
                string dstR = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                fprintf(out, "    adrp %s, L_vex_name_%u@PAGE\n", dstR, (unsigned int) (*ins).a);
                fprintf(out, "    add %s, %s, L_vex_name_%u@PAGEOFF\n", dstR, dstR, (unsigned int) (*ins).a);
                VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                break;
            }
            case VEX_OP_CONST_BOOL: {
                string dstR = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                fprintf(out, "    mov %s, #%u\n", dstR, (*ins).a != 0u ? 1u : 0u);
                VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                break;
            }
            case VEX_OP_CONST_NULL: {
                if ((*ins).dst < 512u && regSlot[(*ins).dst] >= 10 && regSlot[(*ins).dst] < 18) {
                    string dreg = VexArm64_savedFprName(regSlot[(*ins).dst], false);
                    fprintf(out, "    fmov %s, xzr\n", dreg);
                } else {
                    VexArm64_emitStoreGpr(out, regSlot, (*cm).regCount, "xzr", (*ins).dst);
                }
                break;
            }
            case VEX_OP_MOV: {
                if ((*ins).dst < 512u && (*ins).a < 512u) {
                    regStrIdx[(*ins).dst] = regStrIdx[(*ins).a];
                }
                VexStr dty = VexArm64_regType(unit, cm, (*ins).dst);
                VexStr sty = VexArm64_regType(unit, cm, (*ins).a);
                if (VexArm64_isVoid(dty, (*cm).regTypes[(*ins).dst].isSlice)) {
                    break;
                }
                if (VexArm64_isFloat(dty) != VexArm64_isFloat(sty)) {
                    VexArm64_emitBitcast(out, unit, cm, regSlot, (*ins).dst, (*ins).a);
                } else if (VexArm64_isFloat(dty)) {
                    bool sf32 = VexArm64_isF32(sty);
                    bool df32 = VexArm64_isF32(dty);
                    string srcR = VexArm64_readFpr(out, regSlot, (*cm).regCount, (*ins).a, sf32, "0", sf32 ? "s0" : "d0");
                    string dstR = VexArm64_dstFpr(regSlot, (*cm).regCount, (*ins).dst, df32, df32 ? "s0" : "d0");
                    if (sf32 && !df32) {
                        fprintf(out, "    fcvt %s, %s\n", dstR, srcR);
                    } else if (!sf32 && df32) {
                        fprintf(out, "    fcvt %s, %s\n", dstR, srcR);
                    } else if (strcmp(dstR, srcR) != 0) {
                        fprintf(out, "    fmov %s, %s\n", dstR, srcR);
                    }
                    VexArm64_finishFpr(out, regSlot, (*cm).regCount, (*ins).dst, df32, "0");
                } else {
                    string srcR = VexArm64_readGpr(out, regSlot, (*cm).regCount, (*ins).a, "x0");
                    string dstR = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                    if (strcmp(dstR, srcR) != 0) {
                        fprintf(out, "    mov %s, %s\n", dstR, srcR);
                    }
                    VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                }
                break;
            }
            case VEX_OP_ADD:
            case VEX_OP_SUB:
            case VEX_OP_MUL:
            case VEX_OP_DIV:
            case VEX_OP_MOD:
            case VEX_OP_BAND:
            case VEX_OP_BOR:
            case VEX_OP_BXOR:
            case VEX_OP_SHL:
            case VEX_OP_SHR: {
                VexStr dty = VexArm64_regType(unit, cm, (*ins).dst);
                if ((*ins).op == (u8) VEX_OP_MUL && (*ins).dst < 512u &&
                    useCount[(*ins).dst] == 1u && k + 1u < (*cm).instrCount) {
                    readonly VexCompInstr *next = &(*cm).instrs[k + 1u];
                    bool canFma = false;
                    bool isSub = false;
                    u16 cReg = 0u;
                    if ((*next).op == (u8) VEX_OP_ADD) {
                        if ((*next).a == (*ins).dst && (*next).b != (*ins).dst) {
                            canFma = true;
                            cReg = (*next).b;
                        } else if ((*next).b == (*ins).dst && (*next).a != (*ins).dst) {
                            canFma = true;
                            cReg = (*next).a;
                        }
                    } else if ((*next).op == (u8) VEX_OP_SUB && (*next).b == (*ins).dst && (*next).a != (*ins).dst) {
                        canFma = true;
                        isSub = true;
                        cReg = (*next).a;
                    }
                    if (canFma) {
                        VexStr nty = VexArm64_regType(unit, cm, (*next).dst);
                        if (VexArm64_isFloat(dty) == VexArm64_isFloat(nty) &&
                            VexArm64_isF32(dty) == VexArm64_isF32(nty)) {
                            u16 fmaDst = (*next).dst;
                            u32 fmaSkip = 1u;
                            if (fmaDst < 512u && useCount[fmaDst] == 1u && k + 2u < (*cm).instrCount) {
                                readonly VexCompInstr *movIns = &(*cm).instrs[k + 2u];
                                if ((*movIns).op == (u8) VEX_OP_MOV && (*movIns).a == fmaDst) {
                                    VexStr mty = VexArm64_regType(unit, cm, (*movIns).dst);
                                    if (!VexArm64_isVoid(mty, (*cm).regTypes[(*movIns).dst].isSlice) &&
                                        VexArm64_isFloat(mty) == VexArm64_isFloat(nty) &&
                                        VexArm64_isF32(mty) == VexArm64_isF32(nty)) {
                                        fmaDst = (*movIns).dst;
                                        fmaSkip = 2u;
                                    }
                                }
                            }
                            if (VexArm64_isFloat(nty)) {
                                bool f32 = VexArm64_isF32(nty);
                                string rA = VexArm64_readFpr(out, regSlot, (*cm).regCount, (*ins).a, f32, "0", f32 ? "s0" : "d0");
                                string rB = VexArm64_readFpr(out, regSlot, (*cm).regCount, (*ins).b, f32, "1", f32 ? "s1" : "d1");
                                string rC = VexArm64_readFpr(out, regSlot, (*cm).regCount, cReg, f32, "2", f32 ? "s2" : "d2");
                                string rD = VexArm64_dstFpr(regSlot, (*cm).regCount, fmaDst, f32, f32 ? "s0" : "d0");
                                fprintf(out, "    %s %s, %s, %s, %s\n", isSub ? "fmsub" : "fmadd", rD, rA, rB, rC);
                                VexArm64_finishFpr(out, regSlot, (*cm).regCount, fmaDst, f32, "0");
                            } else {
                                string rA = VexArm64_readGpr(out, regSlot, (*cm).regCount, (*ins).a, "x0");
                                string rB = VexArm64_readGpr(out, regSlot, (*cm).regCount, (*ins).b, "x1");
                                string rC = VexArm64_readGpr(out, regSlot, (*cm).regCount, cReg, "x2");
                                string rD = VexArm64_dstGpr(regSlot, (*cm).regCount, fmaDst, "x0");
                                fprintf(out, "    %s %s, %s, %s, %s\n", isSub ? "msub" : "madd", rD, rA, rB, rC);
                                VexArm64_finishGpr(out, regSlot, (*cm).regCount, fmaDst, "x0");
                            }
                            k += fmaSkip;
                            break;
                        }
                    }
                }
                u16 opDst = (*ins).dst;
                u32 opSkip = 0u;
                if (opDst < 512u && useCount[opDst] == 1u && k + 1u < (*cm).instrCount) {
                    readonly VexCompInstr *movIns = &(*cm).instrs[k + 1u];
                    if ((*movIns).op == (u8) VEX_OP_MOV && (*movIns).a == opDst) {
                        VexStr mty = VexArm64_regType(unit, cm, (*movIns).dst);
                        if (!VexArm64_isVoid(mty, (*cm).regTypes[(*movIns).dst].isSlice) &&
                            VexArm64_isFloat(mty) == VexArm64_isFloat(dty) &&
                            VexArm64_isF32(mty) == VexArm64_isF32(dty)) {
                            opDst = (*movIns).dst;
                            opSkip = 1u;
                        }
                    }
                }
                if (VexArm64_isFloat(dty)) {
                    bool f32 = VexArm64_isF32(dty);
                    string rA = VexArm64_readFpr(out, regSlot, (*cm).regCount, (*ins).a, f32, "0", f32 ? "s0" : "d0");
                    string rB = VexArm64_readFpr(out, regSlot, (*cm).regCount, (*ins).b, f32, "1", f32 ? "s1" : "d1");
                    string rD = VexArm64_dstFpr(regSlot, (*cm).regCount, opDst, f32, f32 ? "s0" : "d0");
                    if ((*ins).op == (u8) VEX_OP_ADD) {
                        fprintf(out, "    fadd %s, %s, %s\n", rD, rA, rB);
                    } else if ((*ins).op == (u8) VEX_OP_SUB) {
                        fprintf(out, "    fsub %s, %s, %s\n", rD, rA, rB);
                    } else if ((*ins).op == (u8) VEX_OP_MUL) {
                        fprintf(out, "    fmul %s, %s, %s\n", rD, rA, rB);
                    } else if ((*ins).op == (u8) VEX_OP_DIV) {
                        fprintf(out, "    fdiv %s, %s, %s\n", rD, rA, rB);
                    }
                    VexArm64_finishFpr(out, regSlot, (*cm).regCount, opDst, f32, "0");
                } else {
                    bool isU = VexArm64_isUnsigned(dty);
                    string rA = VexArm64_readGpr(out, regSlot, (*cm).regCount, (*ins).a, "x0");
                    string rB = VexArm64_readGpr(out, regSlot, (*cm).regCount, (*ins).b, "x1");
                    string rD = VexArm64_dstGpr(regSlot, (*cm).regCount, opDst, "x0");
                    if ((*ins).op == (u8) VEX_OP_ADD) {
                        fprintf(out, "    add %s, %s, %s\n", rD, rA, rB);
                    } else if ((*ins).op == (u8) VEX_OP_SUB) {
                        fprintf(out, "    sub %s, %s, %s\n", rD, rA, rB);
                    } else if ((*ins).op == (u8) VEX_OP_MUL) {
                        fprintf(out, "    mul %s, %s, %s\n", rD, rA, rB);
                    } else if ((*ins).op == (u8) VEX_OP_DIV) {
                        fprintf(out, "    %s %s, %s, %s\n", isU ? "udiv" : "sdiv", rD, rA, rB);
                    } else if ((*ins).op == (u8) VEX_OP_MOD) {
                        fprintf(out, "    %s x2, %s, %s\n", isU ? "udiv" : "sdiv", rA, rB);
                        fprintf(out, "    msub %s, x2, %s, %s\n", rD, rB, rA);
                    } else if ((*ins).op == (u8) VEX_OP_BAND) {
                        fprintf(out, "    and %s, %s, %s\n", rD, rA, rB);
                    } else if ((*ins).op == (u8) VEX_OP_BOR) {
                        fprintf(out, "    orr %s, %s, %s\n", rD, rA, rB);
                    } else if ((*ins).op == (u8) VEX_OP_BXOR) {
                        fprintf(out, "    eor %s, %s, %s\n", rD, rA, rB);
                    } else if ((*ins).op == (u8) VEX_OP_SHL) {
                        fprintf(out, "    lsl %s, %s, %s\n", rD, rA, rB);
                    } else if ((*ins).op == (u8) VEX_OP_SHR) {
                        fprintf(out, "    %s %s, %s, %s\n", isU ? "lsr" : "asr", rD, rA, rB);
                    }
                    VexArm64_finishGpr(out, regSlot, (*cm).regCount, opDst, "x0");
                }
                k += opSkip;
                break;
            }
            case VEX_OP_NEG: {
                VexStr dty = VexArm64_regType(unit, cm, (*ins).dst);
                if (VexArm64_isFloat(dty)) {
                    bool f32 = VexArm64_isF32(dty);
                    string rA = VexArm64_readFpr(out, regSlot, (*cm).regCount, (*ins).a, f32, "0", f32 ? "s0" : "d0");
                    string rD = VexArm64_dstFpr(regSlot, (*cm).regCount, (*ins).dst, f32, f32 ? "s0" : "d0");
                    fprintf(out, "    fneg %s, %s\n", rD, rA);
                    VexArm64_finishFpr(out, regSlot, (*cm).regCount, (*ins).dst, f32, "0");
                } else {
                    string rA = VexArm64_readGpr(out, regSlot, (*cm).regCount, (*ins).a, "x0");
                    string rD = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                    fprintf(out, "    neg %s, %s\n", rD, rA);
                    VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                }
                break;
            }
            case VEX_OP_NOT: {
                string rA = VexArm64_readGpr(out, regSlot, (*cm).regCount, (*ins).a, "x0");
                string rD = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                fprintf(out, "    cmp %s, #0\n", rA);
                fprintf(out, "    cset %s, eq\n", rD);
                VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                break;
            }
            case VEX_OP_BNOT: {
                string rA = VexArm64_readGpr(out, regSlot, (*cm).regCount, (*ins).a, "x0");
                string rD = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                fprintf(out, "    mvn %s, %s\n", rD, rA);
                VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                break;
            }
            case VEX_OP_CMP_EQ:
            case VEX_OP_CMP_NEQ:
            case VEX_OP_CMP_LT:
            case VEX_OP_CMP_LTE:
            case VEX_OP_CMP_GT:
            case VEX_OP_CMP_GTE: {
                string cond = "eq";
                string invCond = "ne";
                VexArm64_emitCmp(out, unit, cm, regSlot, ins, &cond, &invCond);
                if ((*ins).dst < 512u && useCount[(*ins).dst] == 1u && k + 1u < (*cm).instrCount &&
                    (*cm).instrs[k + 1u].op == (u8) VEX_OP_BR_IF_FALSE &&
                    (*cm).instrs[k + 1u].a == (*ins).dst) {
                    fprintf(out, "    b.%s L_vex_m%u_%u\n",
                            invCond, (unsigned int) methodIdx, (unsigned int) (*cm).instrs[k + 1u].dst);
                    k++;
                    break;
                }
                string rD = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                fprintf(out, "    cset %s, %s\n", rD, cond);
                VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                break;
            }
            case VEX_OP_AND: {
                string rA = VexArm64_readGpr(out, regSlot, (*cm).regCount, (*ins).a, "x0");
                string rB = VexArm64_readGpr(out, regSlot, (*cm).regCount, (*ins).b, "x1");
                string rD = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                fprintf(out, "    cmp %s, #0\n", rA);
                fputs("    cset x0, ne\n", out);
                fprintf(out, "    cmp %s, #0\n", rB);
                fputs("    cset x1, ne\n", out);
                fprintf(out, "    and %s, x0, x1\n", rD);
                VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                break;
            }
            case VEX_OP_OR: {
                string rA = VexArm64_readGpr(out, regSlot, (*cm).regCount, (*ins).a, "x0");
                string rB = VexArm64_readGpr(out, regSlot, (*cm).regCount, (*ins).b, "x1");
                string rD = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                fprintf(out, "    orr x0, %s, %s\n", rA, rB);
                fputs("    cmp x0, #0\n", out);
                fprintf(out, "    cset %s, ne\n", rD);
                VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                break;
            }
            case VEX_OP_CAST: {
                VexStr dty = (*unit).names[(*ins).b].text;
                VexStr sty = VexArm64_regType(unit, cm, (*ins).a);
                bool dstFloat = VexArm64_isFloat(dty);
                bool srcFloat = VexArm64_isFloat(sty);
                if (dstFloat && srcFloat) {
                    bool sf32 = VexArm64_isF32(sty);
                    bool df32 = VexArm64_isF32(dty);
                    string rA = VexArm64_readFpr(out, regSlot, (*cm).regCount, (*ins).a, sf32, "0", sf32 ? "s0" : "d0");
                    string rD = VexArm64_dstFpr(regSlot, (*cm).regCount, (*ins).dst, df32, df32 ? "s0" : "d0");
                    if (sf32 && !df32) {
                        fprintf(out, "    fcvt %s, %s\n", rD, rA);
                    } else if (!sf32 && df32) {
                        fprintf(out, "    fcvt %s, %s\n", rD, rA);
                    } else if (strcmp(rD, rA) != 0) {
                        fprintf(out, "    fmov %s, %s\n", rD, rA);
                    }
                    VexArm64_finishFpr(out, regSlot, (*cm).regCount, (*ins).dst, df32, "0");
                } else if (dstFloat && !srcFloat) {
                    bool df32 = VexArm64_isF32(dty);
                    bool srcU = VexArm64_isUnsigned(sty);
                    string rA = VexArm64_readGpr(out, regSlot, (*cm).regCount, (*ins).a, "x0");
                    string rD = VexArm64_dstFpr(regSlot, (*cm).regCount, (*ins).dst, df32, df32 ? "s0" : "d0");
                    fprintf(out, "    %s %s, %s\n", srcU ? "ucvtf" : "scvtf", rD, rA);
                    VexArm64_finishFpr(out, regSlot, (*cm).regCount, (*ins).dst, df32, "0");
                } else if (!dstFloat && srcFloat) {
                    bool sf32 = VexArm64_isF32(sty);
                    bool dstU = VexArm64_isUnsigned(dty);
                    string rA = VexArm64_readFpr(out, regSlot, (*cm).regCount, (*ins).a, sf32, "0", sf32 ? "s0" : "d0");
                    string rD = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                    fprintf(out, "    %s %s, %s\n", dstU ? "fcvtzu" : "fcvtzs", rD, rA);
                    VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                } else {
                    VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x0", (*ins).a);
                    if (VexStr_equalsC(dty, "u8") || VexStr_equalsC(dty, "utf8")) {
                        fputs("    and x0, x0, #255\n", out);
                    } else if (VexStr_equalsC(dty, "u16")) {
                        fputs("    and x0, x0, #65535\n", out);
                    } else if (VexStr_equalsC(dty, "u32")) {
                        fputs("    mov w0, w0\n", out);
                    } else if (VexStr_equalsC(dty, "i8")) {
                        fputs("    sxtb x0, w0\n", out);
                    } else if (VexStr_equalsC(dty, "i16")) {
                        fputs("    sxth x0, w0\n", out);
                    } else if (VexStr_equalsC(dty, "i32") || VexStr_equalsC(dty, "int")) {
                        fputs("    sxtw x0, w0\n", out);
                    }
                    VexArm64_emitStoreGpr(out, regSlot, (*cm).regCount, "x0", (*ins).dst);
                }
                break;
            }
            case VEX_OP_BITCAST: {
                VexArm64_emitBitcast(out, unit, cm, regSlot, (*ins).dst, (*ins).a);
                break;
            }
            case VEX_OP_ARG: {
                if ((*ins).dst < 16u) {
                    pendingArgs[(*ins).dst] = (*ins).a;
                }
                break;
            }
            case VEX_OP_CALL_LOCAL:
            case VEX_OP_CALL_EXTERN:
            case VEX_OP_CALL_CLASS: {
                u16 argCount = ((*ins).op == (u8) VEX_OP_CALL_CLASS) ? (*ins).d : (*ins).c;
                if ((*ins).op == (u8) VEX_OP_CALL_EXTERN) {
                    VexStr fnName = (*unit).names[(*ins).a].text;
                    if (VexStr_equalsC(fnName, "vex_trace_push") ||
                        VexStr_equalsC(fnName, "vex_trace_set_loc") ||
                        VexStr_equalsC(fnName, "vex_trace_pop")) {
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_fn_ptr") && argCount == 1u) {
                        u16 ar = pendingArgs[0];
                        u16 sidx = (ar < 512u) ? regStrIdx[ar] : 0xFFFFu;
                        if (sidx < (*unit).nameCount) {
                            VexStr target = (*unit).names[sidx].text;
                            string dstR = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                            fprintf(out, "    adrp %s, _%.*s_%.*s@PAGE\n",
                                    dstR,
                                    (i32) prefix.len, prefix.data,
                                    (i32) target.len, target.data);
                            fprintf(out, "    add %s, %s, _%.*s_%.*s@PAGEOFF\n",
                                    dstR, dstR,
                                    (i32) prefix.len, prefix.data,
                                    (i32) target.len, target.data);
                            VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                        }
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_extern_ptr") && argCount == 1u) {
                        u16 ar = pendingArgs[0];
                        u16 sidx = (ar < 512u) ? regStrIdx[ar] : 0xFFFFu;
                        if (sidx < (*unit).nameCount) {
                            VexStr sym = (*unit).names[sidx].text;
                            string dstR = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                            fprintf(out, "    adrp %s, _%.*s@GOTPAGE\n", dstR, (i32) sym.len, sym.data);
                            fprintf(out, "    ldr %s, [%s, _%.*s@GOTPAGEOFF]\n", dstR, dstR, (i32) sym.len, sym.data);
                            fprintf(out, "    ldr %s, [%s]\n", dstR, dstR);
                            VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                        }
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_state_get") && argCount == 1u) {
                        string idxR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[0], "x0");
                        string dstR = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                        fputs("    adrp x1, L_vex_state@PAGE\n", out);
                        fputs("    add x1, x1, L_vex_state@PAGEOFF\n", out);
                        fprintf(out, "    ldr %s, [x1, %s, lsl #3]\n", dstR, idxR);
                        VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_state_set") && argCount == 2u) {
                        string idxR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[0], "x0");
                        string valR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[1], "x2");
                        fputs("    adrp x1, L_vex_state@PAGE\n", out);
                        fputs("    add x1, x1, L_vex_state@PAGEOFF\n", out);
                        fprintf(out, "    str %s, [x1, %s, lsl #3]\n", valR, idxR);
                        break;
                    }
                    if (VexArm64_startsWithC(fnName, "vex_ret_d") && fnName.len == 10u) {
                        u32 dOff = (u32) (fnName.data[9] - '0') * 8u;
                        string dstR = VexArm64_dstFpr(regSlot, (*cm).regCount, (*ins).dst, false, "d0");
                        fputs("    adrp x16, L_vex_ret_rect@PAGE\n", out);
                        fputs("    add x16, x16, L_vex_ret_rect@PAGEOFF\n", out);
                        fprintf(out, "    ldr %s, [x16, #%u]\n", dstR, (unsigned int) dOff);
                        VexArm64_finishFpr(out, regSlot, (*cm).regCount, (*ins).dst, false, "0");
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_fma") && argCount == 3u) {
                        VexStr dty = VexArm64_regType(unit, cm, (*ins).dst);
                        bool f32 = VexArm64_isF32(dty);
                        string rA = VexArm64_readFpr(out, regSlot, (*cm).regCount, pendingArgs[0], f32, "0", f32 ? "s0" : "d0");
                        string rB = VexArm64_readFpr(out, regSlot, (*cm).regCount, pendingArgs[1], f32, "1", f32 ? "s1" : "d1");
                        string rC = VexArm64_readFpr(out, regSlot, (*cm).regCount, pendingArgs[2], f32, "2", f32 ? "s2" : "d2");
                        string rD = VexArm64_dstFpr(regSlot, (*cm).regCount, (*ins).dst, f32, f32 ? "s0" : "d0");
                        fprintf(out, "    fmadd %s, %s, %s, %s\n", rD, rA, rB, rC);
                        VexArm64_finishFpr(out, regSlot, (*cm).regCount, (*ins).dst, f32, "0");
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_f32_get") && argCount == 2u) {
                        VexStr dty = VexArm64_regType(unit, cm, (*ins).dst);
                        bool df32 = VexArm64_isF32(dty);
                        string ptrR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[0], "x0");
                        string idxR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[1], "x1");
                        if (df32) {
                            string dstR = VexArm64_dstFpr(regSlot, (*cm).regCount, (*ins).dst, true, "s0");
                            fprintf(out, "    ldr %s, [%s, %s, lsl #2]\n", dstR, ptrR, idxR);
                            VexArm64_finishFpr(out, regSlot, (*cm).regCount, (*ins).dst, true, "0");
                        } else {
                            string dstR = VexArm64_dstFpr(regSlot, (*cm).regCount, (*ins).dst, false, "d0");
                            fprintf(out, "    ldr s0, [%s, %s, lsl #2]\n", ptrR, idxR);
                            fprintf(out, "    fcvt %s, s0\n", dstR);
                            VexArm64_finishFpr(out, regSlot, (*cm).regCount, (*ins).dst, false, "0");
                        }
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_f32_set") && argCount == 3u) {
                        VexStr vty = VexArm64_regType(unit, cm, pendingArgs[2]);
                        bool vf32 = VexArm64_isF32(vty);
                        string ptrR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[0], "x0");
                        string idxR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[1], "x1");
                        if (vf32) {
                            string valR = VexArm64_readFpr(out, regSlot, (*cm).regCount, pendingArgs[2], true, "0", "s0");
                            fprintf(out, "    str %s, [%s, %s, lsl #2]\n", valR, ptrR, idxR);
                        } else {
                            string valR = VexArm64_readFpr(out, regSlot, (*cm).regCount, pendingArgs[2], false, "0", "d0");
                            fprintf(out, "    fcvt s0, %s\n", valR);
                            fprintf(out, "    str s0, [%s, %s, lsl #2]\n", ptrR, idxR);
                        }
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_f64_get") && argCount == 2u) {
                        string ptrR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[0], "x0");
                        string idxR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[1], "x1");
                        string dstR = VexArm64_dstFpr(regSlot, (*cm).regCount, (*ins).dst, false, "d0");
                        fprintf(out, "    ldr %s, [%s, %s, lsl #3]\n", dstR, ptrR, idxR);
                        VexArm64_finishFpr(out, regSlot, (*cm).regCount, (*ins).dst, false, "0");
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_f64_set") && argCount == 3u) {
                        string ptrR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[0], "x0");
                        string idxR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[1], "x1");
                        string valR = VexArm64_readFpr(out, regSlot, (*cm).regCount, pendingArgs[2], false, "0", "d0");
                        fprintf(out, "    str %s, [%s, %s, lsl #3]\n", valR, ptrR, idxR);
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_matmul_f32") && argCount == 4u) {
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x0", pendingArgs[0]);
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x1", pendingArgs[1]);
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x2", pendingArgs[2]);
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x3", pendingArgs[3]);
                        fputs("    bl L_vex_neon_matmul_f32\n", out);
                        *needNeonMatmul = true;
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_u32_set") && argCount == 3u) {
                        string ptrR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[0], "x0");
                        string idxR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[1], "x1");
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x2", pendingArgs[2]);
                        fprintf(out, "    str w2, [%s, %s, lsl #2]\n", ptrR, idxR);
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_matmul_f32_rows") && argCount == 6u) {
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x0", pendingArgs[0]);
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x1", pendingArgs[1]);
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x2", pendingArgs[2]);
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x3", pendingArgs[3]);
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x4", pendingArgs[4]);
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x5", pendingArgs[5]);
                        fputs("    bl L_vex_neon_matmul_f32_rows\n", out);
                        *needNeonMatmul = true;
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_ticks") && argCount == 0u) {
                        string dstR = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                        fprintf(out, "    mrs %s, cntvct_el0\n", dstR);
                        VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_tick_freq") && argCount == 0u) {
                        string dstR = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                        fprintf(out, "    mrs %s, cntfrq_el0\n", dstR);
                        VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_atomic_add_u64") && argCount == 2u) {
                        string ptrR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[0], "x0");
                        string deltaR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[1], "x1");
                        string dstR = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x2");
                        fprintf(out, "    ldaddal %s, %s, [%s]\n", deltaR, dstR, ptrR);
                        VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x2");
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_atomic_load_u64") && argCount == 1u) {
                        string ptrR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[0], "x0");
                        string dstR = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                        fprintf(out, "    ldar %s, [%s]\n", dstR, ptrR);
                        VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_atomic_store_u64") && argCount == 2u) {
                        string ptrR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[0], "x0");
                        string valR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[1], "x1");
                        fprintf(out, "    stlr %s, [%s]\n", valR, ptrR);
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_atomic_cas_u64") && argCount == 3u) {
                        string ptrR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[0], "x1");
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x0", pendingArgs[1]);
                        string desR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[2], "x2");
                        fprintf(out, "    casal x0, %s, [%s]\n", desR, ptrR);
                        VexArm64_emitStoreGpr(out, regSlot, (*cm).regCount, "x0", (*ins).dst);
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_u64_get") && argCount == 2u) {
                        string ptrR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[0], "x0");
                        string idxR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[1], "x1");
                        string dstR = VexArm64_dstGpr(regSlot, (*cm).regCount, (*ins).dst, "x0");
                        fprintf(out, "    ldr %s, [%s, %s, lsl #3]\n", dstR, ptrR, idxR);
                        VexArm64_finishGpr(out, regSlot, (*cm).regCount, (*ins).dst, "x0");
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_u64_set") && argCount == 3u) {
                        string ptrR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[0], "x0");
                        string idxR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[1], "x1");
                        string valR = VexArm64_readGpr(out, regSlot, (*cm).regCount, pendingArgs[2], "x2");
                        fprintf(out, "    str %s, [%s, %s, lsl #3]\n", valR, ptrR, idxR);
                        break;
                    }
                    if (VexStr_equalsC(fnName, "vex_mtl_dispatch") && argCount == 8u) {
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x0", pendingArgs[0]);
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x1", pendingArgs[1]);
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x2", pendingArgs[2]);
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x3", pendingArgs[3]);
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x4", pendingArgs[4]);
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x5", pendingArgs[5]);
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x6", pendingArgs[6]);
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x7", pendingArgs[7]);
                        fputs("    sub sp, sp, #48\n", out);
                        fputs("    stp x2, x3, [sp]\n", out);
                        fputs("    str x4, [sp, #16]\n", out);
                        fputs("    stp x5, x6, [sp, #24]\n", out);
                        fputs("    str x7, [sp, #40]\n", out);
                        fputs("    mov x2, sp\n", out);
                        fputs("    add x3, sp, #24\n", out);
                        fputs("    bl _objc_msgSend\n", out);
                        fputs("    add sp, sp, #48\n", out);
                        break;
                    }
                }
                u32 cg = 0u;
                u32 cf = 0u;
                for (u16 a = 0u; a < argCount && a < 16u; a++) {
                    u16 ar = pendingArgs[a];
                    VexStr aty = VexArm64_regType(unit, cm, ar);
                    if (VexArm64_isFloat(aty) && cf < 8u) {
                        char fnum[4];
                        snprintf(fnum, sizeof(fnum), "%u", (unsigned int) cf);
                        VexArm64_emitLoadFpr(out, regSlot, (*cm).regCount, fnum, ar, VexArm64_isF32(aty));
                        cf++;
                    } else if (cg < 8u) {
                        char xreg[8];
                        snprintf(xreg, sizeof(xreg), "x%u", (unsigned int) cg);
                        VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, xreg, ar);
                        cg++;
                    }
                }
                bool captureRect = false;
                if ((*ins).op == (u8) VEX_OP_CALL_EXTERN) {
                    VexStr fnName = (*unit).names[(*ins).a].text;
                    if (VexArm64_startsWithC(fnName, "objc_msgSend_")) {
                        fputs("    bl _objc_msgSend\n", out);
                        if (VexArm64_endsWithC(fnName, "_rect_ret")) {
                            captureRect = true;
                        }
                    } else {
                        fprintf(out, "    bl _%.*s\n", (i32) fnName.len, fnName.data);
                    }
                } else if ((*ins).op == (u8) VEX_OP_CALL_LOCAL) {
                    VexStr fnName = (*unit).names[(*ins).a].text;
                    fprintf(out, "    bl _%.*s_%.*s\n",
                            (i32) prefix.len, prefix.data,
                            (i32) fnName.len, fnName.data);
                } else {
                    VexStr objName = (*unit).names[(*ins).a].text;
                    VexStr mName = (*unit).names[(*ins).b].text;
                    fprintf(out, "    bl _%.*s_%.*s\n",
                            (i32) objName.len, objName.data,
                            (i32) mName.len, mName.data);
                }
                if (captureRect) {
                    fputs("    adrp x16, L_vex_ret_rect@PAGE\n", out);
                    fputs("    add x16, x16, L_vex_ret_rect@PAGEOFF\n", out);
                    fputs("    stp d0, d1, [x16]\n", out);
                    fputs("    stp d2, d3, [x16, #16]\n", out);
                }
                VexStr dty = VexArm64_regType(unit, cm, (*ins).dst);
                if (!VexArm64_isVoid(dty, (*cm).regTypes[(*ins).dst].isSlice)) {
                    if (VexArm64_isFloat(dty)) {
                        VexArm64_emitStoreFpr(out, regSlot, (*cm).regCount, "0", (*ins).dst, VexArm64_isF32(dty));
                    } else {
                        VexArm64_emitStoreGpr(out, regSlot, (*cm).regCount, "x0", (*ins).dst);
                    }
                }
                break;
            }
            case VEX_OP_CALL_BUILTIN: {
                VexStr clsName = (*unit).names[(*ins).a].text;
                VexStr mName = (*unit).names[(*ins).b].text;
                if (VexStr_equalsC(clsName, "Console") &&
                    (VexStr_equalsC(mName, "print") || VexStr_equalsC(mName, "println"))) {
                    if ((*ins).d == 1u) {
                        u16 ar = pendingArgs[0];
                        VexStr aty = VexArm64_regType(unit, cm, ar);
                        if (VexStr_equalsC(aty, "string")) {
                            VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x0", ar);
                            fputs("    bl _puts\n", out);
                        } else if (VexArm64_isFloat(aty)) {
                            bool f32 = VexArm64_isF32(aty);
                            VexArm64_emitLoadFpr(out, regSlot, (*cm).regCount, "0", ar, f32);
                            if (f32) {
                                fputs("    fcvt d0, s0\n", out);
                            }
                            fputs("    str d0, [sp]\n", out);
                            fputs("    adrp x0, L_vex_fmt_f64@PAGE\n", out);
                            fputs("    add x0, x0, L_vex_fmt_f64@PAGEOFF\n", out);
                            fputs("    bl _printf\n", out);
                        } else if (VexStr_equalsC(aty, "bool")) {
                            VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x2", ar);
                            fputs("    adrp x0, L_vex_str_true@PAGE\n", out);
                            fputs("    add x0, x0, L_vex_str_true@PAGEOFF\n", out);
                            fputs("    adrp x1, L_vex_str_false@PAGE\n", out);
                            fputs("    add x1, x1, L_vex_str_false@PAGEOFF\n", out);
                            fputs("    cmp x2, #0\n", out);
                            fputs("    csel x0, x0, x1, ne\n", out);
                            fputs("    bl _puts\n", out);
                        } else {
                            VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x1", ar);
                            fputs("    str x1, [sp]\n", out);
                            if (VexArm64_isUnsigned(aty)) {
                                fputs("    adrp x0, L_vex_fmt_u64@PAGE\n", out);
                                fputs("    add x0, x0, L_vex_fmt_u64@PAGEOFF\n", out);
                            } else {
                                fputs("    adrp x0, L_vex_fmt_i64@PAGE\n", out);
                                fputs("    add x0, x0, L_vex_fmt_i64@PAGEOFF\n", out);
                            }
                            fputs("    bl _printf\n", out);
                        }
                    } else {
                        fputs("    mov w0, #10\n", out);
                        fputs("    bl _putchar\n", out);
                    }
                } else if (VexStr_equalsC(clsName, "System") && VexStr_equalsC(mName, "exit") && (*ins).d == 1u) {
                    VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x0", pendingArgs[0]);
                    fputs("    bl _exit\n", out);
                } else if (VexStr_equalsC(clsName, "String") && (*ins).d == 2u &&
                           (VexStr_equalsC(mName, "equals") || VexStr_equalsC(mName, "equalsIgnoreCase"))) {
                    bool isIcase = VexStr_equalsC(mName, "equalsIgnoreCase");
                    VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x0", pendingArgs[0]);
                    VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x1", pendingArgs[1]);
                    fputs("    cmp x0, x1\n", out);
                    fprintf(out, "    b.ne L_vex_m%u_seq_c_%u\n", (unsigned int) methodIdx, (unsigned int) k);
                    fputs("    mov x0, #1\n", out);
                    fprintf(out, "    b L_vex_m%u_seq_d_%u\n", (unsigned int) methodIdx, (unsigned int) k);
                    fprintf(out, "L_vex_m%u_seq_c_%u:\n", (unsigned int) methodIdx, (unsigned int) k);
                    fprintf(out, "    cbz x0, L_vex_m%u_seq_f_%u\n", (unsigned int) methodIdx, (unsigned int) k);
                    fprintf(out, "    cbz x1, L_vex_m%u_seq_f_%u\n", (unsigned int) methodIdx, (unsigned int) k);
                    fputs(isIcase ? "    bl _strcasecmp\n" : "    bl _strcmp\n", out);
                    fputs("    cmp w0, #0\n", out);
                    fputs("    cset x0, eq\n", out);
                    fprintf(out, "    b L_vex_m%u_seq_d_%u\n", (unsigned int) methodIdx, (unsigned int) k);
                    fprintf(out, "L_vex_m%u_seq_f_%u:\n", (unsigned int) methodIdx, (unsigned int) k);
                    fputs("    mov x0, #0\n", out);
                    fprintf(out, "L_vex_m%u_seq_d_%u:\n", (unsigned int) methodIdx, (unsigned int) k);
                    VexArm64_emitStoreGpr(out, regSlot, (*cm).regCount, "x0", (*ins).dst);
                }
                break;
            }
            case VEX_OP_LABEL: {
                if ((*ins).dst < 256u && invLoopCmp[(*ins).dst] == k + 1u) {
                    string cond = "eq";
                    string invCond = "ne";
                    VexArm64_emitCmp(out, unit, cm, regSlot, &(*cm).instrs[k + 1u], &cond, &invCond);
                    fprintf(out, "    b.%s L_vex_m%u_%u\n",
                            invCond, (unsigned int) methodIdx, (unsigned int) invLoopEnd[(*ins).dst]);
                    fprintf(out, "L_vex_m%u_%u:\n", (unsigned int) methodIdx, (unsigned int) (*ins).dst);
                    k += 2u;
                } else {
                    fprintf(out, "L_vex_m%u_%u:\n", (unsigned int) methodIdx, (unsigned int) (*ins).dst);
                }
                break;
            }
            case VEX_OP_JMP: {
                if ((*ins).dst < 256u && invLoopCmp[(*ins).dst] != 0xFFFFFFFFu) {
                    string cond = "eq";
                    string invCond = "ne";
                    VexArm64_emitCmp(out, unit, cm, regSlot, &(*cm).instrs[invLoopCmp[(*ins).dst]], &cond, &invCond);
                    fprintf(out, "    b.%s L_vex_m%u_%u\n",
                            cond, (unsigned int) methodIdx, (unsigned int) (*ins).dst);
                } else {
                    fprintf(out, "    b L_vex_m%u_%u\n", (unsigned int) methodIdx, (unsigned int) (*ins).dst);
                }
                break;
            }
            case VEX_OP_BR_IF_FALSE: {
                string rA = VexArm64_readGpr(out, regSlot, (*cm).regCount, (*ins).a, "x0");
                fprintf(out, "    cbz %s, L_vex_m%u_%u\n", rA, (unsigned int) methodIdx, (unsigned int) (*ins).dst);
                break;
            }
            case VEX_OP_RET: {
                if (retFloat) {
                    VexArm64_emitLoadFpr(out, regSlot, (*cm).regCount, "0", (*ins).a, retF32);
                } else {
                    VexArm64_emitLoadGpr(out, regSlot, (*cm).regCount, "x0", (*ins).a);
                }
                fprintf(out, "    b L_vex_m%u_ret\n", (unsigned int) methodIdx);
                break;
            }
            case VEX_OP_RET_VOID: {
                if (!retVoid) {
                    if (retFloat) {
                        fputs("    fmov d0, xzr\n", out);
                    } else {
                        fputs("    mov x0, #0\n", out);
                    }
                }
                fprintf(out, "    b L_vex_m%u_ret\n", (unsigned int) methodIdx);
                break;
            }
            default:
                break;
        }
    }

    fprintf(out, "L_vex_m%u_ret:\n", (unsigned int) methodIdx);
    if (fpOff <= 504u) {
        fprintf(out, "    ldp x29, x30, [sp, #%u]\n", (unsigned int) fpOff);
    } else {
        VexArm64_emitImm64(out, "x16", (u64) fpOff);
        fputs("    add x16, sp, x16\n", out);
        fputs("    ldp x29, x30, [x16]\n", out);
    }
    for (u32 p = 0u; p < fprPairs; p++) {
        string r0 = VexArm64_savedFprName((i8) (10u + p * 2u), false);
        string r1 = VexArm64_savedFprName((i8) (10u + p * 2u + 1u), false);
        VexArm64_emitPairOp(out, "ldp", r0, r1, saveBase + (gprPairs + p) * 16u);
    }
    for (u32 p = 0u; p < gprPairs; p++) {
        string r0 = VexArm64_savedGprName((i8) (p * 2u));
        string r1 = VexArm64_savedGprName((i8) (p * 2u + 1u));
        VexArm64_emitPairOp(out, "ldp", r0, r1, saveBase + p * 16u);
    }
    VexArm64_emitAddSp(out, frameSize);
    fputs("    ret\n", out);
}

/**
 * Lowers a VexCompUnit directly into Apple Silicon ARM64 macOS Mach-O assembly (.s).
 * @param unit     loaded VexCompUnit
 * @param out      destination output stream for generated ARM64 assembly
 * @param emitMain true to emit _main entry point if the unit defines static main()
 * @return true on success
 */
bool vex_compactor_emit_arm64_macos(readonly VexCompUnit *unit, FILE *out, bool emitMain)
{
    if (!unit || !out) {
        return false;
    }

    VexStr prefix = (*unit).symbolPrefix.len > 0u ? (*unit).symbolPrefix : (*unit).className;

    fputs("    .section __TEXT,__text,regular,pure_instructions\n", out);

    bool hasMain = false;
    bool needNeonMatmul = false;
    for (u32 m = 0u; m < (*unit).methodCount; m++) {
        readonly VexCompMethod *cm = &(*unit).methods[m];
        if (((*cm).flags & (VEX_CFN_EXTERN | VEX_CFN_INTRINSIC)) != 0u) {
            continue;
        }
        VexStr mname = (*unit).names[(*cm).nameIdx].text;
        if (VexStr_equalsC(mname, "main") && (*cm).paramCount == 0u) {
            hasMain = true;
        }
        VexArm64_emitMethod(out, unit, cm, m, &needNeonMatmul);
    }

    if (needNeonMatmul) {
        VexArm64_emitNeonMatmulF32(out);
    }

    if (emitMain && hasMain) {
        fputs("\n    .p2align 2\n", out);
        fputs("    .globl _main\n", out);
        fputs("_main:\n", out);
        fputs("    stp x29, x30, [sp, #-16]!\n", out);
        fputs("    mov x29, sp\n", out);
        fprintf(out, "    bl _%.*s_main\n", (i32) prefix.len, prefix.data);
        fputs("    mov w0, #0\n", out);
        fputs("    ldp x29, x30, [sp], #16\n", out);
        fputs("    ret\n", out);
    }

    fputs("\n    .section __TEXT,__cstring,cstring_literals\n", out);
    fputs("L_vex_fmt_i64:\n    .asciz \"%lld\\n\"\n", out);
    fputs("L_vex_fmt_u64:\n    .asciz \"%llu\\n\"\n", out);
    fputs("L_vex_fmt_f64:\n    .asciz \"%g\\n\"\n", out);
    fputs("L_vex_str_true:\n    .asciz \"true\"\n", out);
    fputs("L_vex_str_false:\n    .asciz \"false\"\n", out);

    for (u32 i = 0u; i < (*unit).nameCount; i++) {
        if ((*unit).names[i].kind == (u8) VEX_CNAME_STR) {
            fprintf(out, "L_vex_name_%u:\n", (unsigned int) i);
            VexArm64_emitEscapedAsciz(out, (*unit).names[i].text);
        }
    }

    fputs("\n    .zerofill __DATA,__bss,L_vex_state,128,3\n", out);
    fputs("    .zerofill __DATA,__bss,L_vex_ret_rect,32,3\n", out);
    fputs("\n.subsections_via_symbols\n", out);
    return true;
}
