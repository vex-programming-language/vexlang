#include "vex_macho_arm64_internal.h"

#if defined(__APPLE__) || defined(__unix__)
#include <sys/stat.h>
#endif

static const u8 s_mCalleeGprs[10] = { 19u, 20u, 21u, 22u, 23u, 24u, 25u, 26u, 27u, 28u };
static const u8 s_mCallerGprs[11] = { 11u, 12u, 13u, 14u, 15u, 8u, 5u, 4u, 3u, 2u, 1u };

static fn vex_wr_u32_le(u8 *dst, u32 v)
{
    dst[0] = (u8) (v & 0xFFu);
    dst[1] = (u8) ((v >> 8u) & 0xFFu);
    dst[2] = (u8) ((v >> 16u) & 0xFFu);
    dst[3] = (u8) ((v >> 24u) & 0xFFu);
}

static fn vex_wr_u64_le(u8 *dst, u64 v)
{
    for (u32 i = 0u; i < 8u; i++) {
        dst[i] = (u8) ((v >> (i * 8u)) & 0xFFu);
    }
}

static fn vex_wr_u32_be(u8 *dst, u32 v)
{
    dst[0] = (u8) ((v >> 24u) & 0xFFu);
    dst[1] = (u8) ((v >> 16u) & 0xFFu);
    dst[2] = (u8) ((v >> 8u) & 0xFFu);
    dst[3] = (u8) (v & 0xFFu);
}

static fn vex_wr_u64_be(u8 *dst, u64 v)
{
    for (u32 i = 0u; i < 8u; i++) {
        dst[i] = (u8) ((v >> ((7u - i) * 8u)) & 0xFFu);
    }
}

static u64 vex_m_align_up(u64 v, u64 a)
{
    return (v + (a - 1u)) & ~(a - 1u);
}

static string vex_m_name(const VexVmUnit *u, u16 idx)
{
    if (!u || (u32) idx >= (*u).nameCount || !(*u).names[idx].text) {
        return "";
    }
    return (*u).names[idx].text;
}

static u32 vex_m_intern_str(VexMachoCtx *mc, string s)
{
    if (!s) {
        s = "";
    }
    for (u32 i = 0u; i < (*mc).strCount; i++) {
        if (vex_str_eq((*mc).strs[i].text, s)) {
            return i;
        }
    }
    if ((*mc).strCount >= (*mc).strCap) {
        u32 nc = (*mc).strCap == 0u ? 32u : (*mc).strCap * 2u;
        VexMachoStr *ns = (VexMachoStr *) realloc((*mc).strs, (bytes) nc * sizeof(VexMachoStr));
        if (!ns) {
            (*mc).failed = true;
            return 0u;
        }
        (*mc).strs = ns;
        (*mc).strCap = nc;
    }
    u32 slen = (u32) strlen(s);
    u32 idx = (*mc).strCount;
    (*mc).strs[idx].text = s;
    (*mc).strs[idx].off = (*mc).strBytes;
    (*mc).strs[idx].len = slen;
    (*mc).strBytes = (*mc).strBytes + slen + 1u;
    (*mc).strCount = (*mc).strCount + 1u;
    return idx;
}

static fn vex_m_add_adrp(VexMachoCtx *mc, u32 instrIdx, u32 rd, u32 kind, u32 targetOff)
{
    if ((*mc).adrpCount >= (*mc).adrpCap) {
        u32 nc = (*mc).adrpCap == 0u ? 32u : (*mc).adrpCap * 2u;
        VexMachoAdrpFix *na = (VexMachoAdrpFix *) realloc((*mc).adrps, (bytes) nc * sizeof(VexMachoAdrpFix));
        if (!na) {
            (*mc).failed = true;
            return;
        }
        (*mc).adrps = na;
        (*mc).adrpCap = nc;
    }
    (*mc).adrps[(*mc).adrpCount].instrIdx = instrIdx;
    (*mc).adrps[(*mc).adrpCount].rd = rd;
    (*mc).adrps[(*mc).adrpCount].targetKind = kind;
    (*mc).adrps[(*mc).adrpCount].targetOff = targetOff;
    (*mc).adrpCount = (*mc).adrpCount + 1u;
}

static fn vex_m_add_bl(VexMachoCtx *mc, u32 instrIdx, u32 kind, u32 targetIdx)
{
    if ((*mc).blCount >= (*mc).blCap) {
        u32 nc = (*mc).blCap == 0u ? 64u : (*mc).blCap * 2u;
        VexMachoBlFix *nb = (VexMachoBlFix *) realloc((*mc).bls, (bytes) nc * sizeof(VexMachoBlFix));
        if (!nb) {
            (*mc).failed = true;
            return;
        }
        (*mc).bls = nb;
        (*mc).blCap = nc;
    }
    (*mc).bls[(*mc).blCount].instrIdx = instrIdx;
    (*mc).bls[(*mc).blCount].targetKind = kind;
    (*mc).bls[(*mc).blCount].targetIdx = targetIdx;
    (*mc).blCount = (*mc).blCount + 1u;
}

static fn vex_m_emit_adrp_str(VexMachoCtx *mc, VexArm64Buf *b, u32 rd, u32 strIdx)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_adrp(b, rd, 0);
    vex_a64_add_imm(b, rd, rd, 0u);
    vex_m_add_adrp(mc, idx, rd, 0u, (*mc).strs[strIdx].off);
}

static fn vex_m_emit_adrp_data(VexMachoCtx *mc, VexArm64Buf *b, u32 rd, u32 dataOff)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_adrp(b, rd, 0);
    vex_a64_add_imm(b, rd, rd, 0u);
    vex_m_add_adrp(mc, idx, rd, 1u, dataOff);
}

static fn vex_m_emit_adrp_bss(VexMachoCtx *mc, VexArm64Buf *b, u32 rd, u32 bssOff)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_adrp(b, rd, 0);
    vex_a64_add_imm(b, rd, rd, 0u);
    vex_m_add_adrp(mc, idx, rd, 2u, bssOff);
}

static fn vex_m_emit_bl_stub(VexMachoCtx *mc, VexArm64Buf *b, u32 stubId)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_bl(b, 0);
    vex_m_add_bl(mc, idx, 0u, stubId);
}

static fn vex_m_emit_bl_method(VexMachoCtx *mc, VexArm64Buf *b, u32 mIdx)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_bl(b, 0);
    vex_m_add_bl(mc, idx, 1u, mIdx);
}

static fn vex_m_emit_stubs(VexMachoCtx *mc, VexArm64Buf *b)
{
    (*mc).stubs.strlenOff = vex_a64_pos(b);
    {
        vex_a64_mov_reg(b, 9u, 0u);
        u32 doneBr = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        u32 loopTop = vex_a64_pos(b);
        vex_a64_ldrb(b, 10u, 9u, 0u);
        u32 endBr = vex_a64_pos(b);
        vex_a64_cbz(b, 10u, 0);
        vex_a64_add_imm(b, 9u, 9u, 1u);
        vex_a64_b(b, (i32) loopTop - (i32) vex_a64_pos(b));
        u32 endLbl = vex_a64_pos(b);
        vex_a64_sub_reg(b, 0u, 9u, 0u);
        vex_a64_ret(b);
        vex_a64_patch_cbz(b, doneBr, vex_a64_pos(b));
        vex_a64_movz(b, 0u, 0u, 0u);
        vex_a64_ret(b);
        vex_a64_patch_cbz(b, endBr, endLbl);
    }

    (*mc).stubs.streqOff = vex_a64_pos(b);
    {
        u32 loopTop = vex_a64_pos(b);
        vex_a64_ldrb(b, 9u, 0u, 0u);
        vex_a64_ldrb(b, 10u, 1u, 0u);
        vex_a64_cmp_reg(b, 9u, 10u);
        u32 neqBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        u32 endBr = vex_a64_pos(b);
        vex_a64_cbz(b, 9u, 0);
        vex_a64_add_imm(b, 0u, 0u, 1u);
        vex_a64_add_imm(b, 1u, 1u, 1u);
        vex_a64_b(b, (i32) loopTop - (i32) vex_a64_pos(b));
        vex_a64_patch_cbz(b, endBr, vex_a64_pos(b));
        vex_a64_movz(b, 0u, 1u, 0u);
        vex_a64_ret(b);
        vex_a64_patch_bcond(b, neqBr, vex_a64_pos(b));
        vex_a64_movz(b, 0u, 0u, 0u);
        vex_a64_ret(b);
    }

    (*mc).stubs.allocOff = vex_a64_pos(b);
    {
        vex_a64_add_imm(b, 9u, 0u, 15u);
        vex_a64_mov_imm64(b, 10u, ~15ULL);
        vex_a64_and_reg(b, 9u, 9u, 10u);
        vex_m_emit_adrp_data(mc, b, 11u, 0u);
        vex_a64_ldr_x(b, 12u, 11u, 0u);
        vex_a64_ldr_x(b, 13u, 11u, 8u);
        vex_a64_add_imm(b, 14u, 9u, 16u);
        vex_a64_add_reg(b, 15u, 12u, 14u);
        vex_a64_cmp_reg(b, 15u, 13u);
        u32 oomBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HI, 0);
        vex_a64_str_x(b, 9u, 12u, 0u);
        vex_a64_str_x(b, 12u, 12u, 8u);
        vex_a64_add_imm(b, 0u, 12u, 16u);
        vex_a64_str_x(b, 15u, 11u, 0u);
        vex_a64_mov_reg(b, 12u, 0u);
        u32 zDone = vex_a64_pos(b);
        vex_a64_cbz(b, 9u, 0);
        u32 zLoop = vex_a64_pos(b);
        vex_a64_stp_off(b, 31u, 31u, 12u, 0);
        vex_a64_add_imm(b, 12u, 12u, 16u);
        vex_a64_sub_imm(b, 9u, 9u, 16u);
        vex_a64_cbnz(b, 9u, (i32) zLoop - (i32) vex_a64_pos(b));
        vex_a64_patch_cbz(b, zDone, vex_a64_pos(b));
        vex_a64_ret(b);
        vex_a64_patch_bcond(b, oomBr, vex_a64_pos(b));
        vex_m_emit_bl_stub(mc, b, 10u);
    }

    (*mc).stubs.freeOff = vex_a64_pos(b);
    {
        u32 nullBr = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        vex_a64_sub_imm(b, 9u, 0u, 16u);
        vex_a64_ldr_x(b, 10u, 9u, 0u);
        vex_a64_add_reg(b, 11u, 0u, 10u);
        vex_m_emit_adrp_data(mc, b, 12u, 0u);
        vex_a64_ldr_x(b, 13u, 12u, 0u);
        vex_a64_cmp_reg(b, 11u, 13u);
        u32 skipBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_str_x(b, 9u, 12u, 0u);
        vex_a64_patch_cbz(b, nullBr, vex_a64_pos(b));
        vex_a64_patch_bcond(b, skipBr, vex_a64_pos(b));
        vex_a64_ret(b);
    }

    (*mc).stubs.nanosOff = vex_a64_pos(b);
    {
        vex_a64_mrs_cntvct(b, 9u);
        vex_a64_mrs_cntfrq(b, 10u);
        vex_a64_mov_imm64(b, 11u, 1000000000ULL);
        vex_a64_udiv(b, 12u, 9u, 10u);
        vex_a64_msub(b, 13u, 12u, 10u, 9u);
        vex_a64_mul(b, 12u, 12u, 11u);
        vex_a64_mul(b, 13u, 13u, 11u);
        vex_a64_udiv(b, 13u, 13u, 10u);
        vex_a64_add_reg(b, 0u, 12u, 13u);
        vex_a64_ret(b);
    }

    (*mc).stubs.writeCstrOff = vex_a64_pos(b);
    {
        vex_a64_stp_pre(b, 29u, 30u, 31u, -32);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_str_x(b, 0u, 31u, 16u);
        vex_m_emit_bl_stub(mc, b, 0u);
        vex_a64_mov_reg(b, 2u, 0u);
        vex_a64_ldr_x(b, 1u, 31u, 16u);
        vex_a64_movz(b, 0u, 1u, 0u);
        vex_a64_movz(b, 16u, 4u, 0u);
        vex_a64_svc(b, 0x80u);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 32);
        vex_a64_ret(b);
    }

    (*mc).stubs.writeU64Off = vex_a64_pos(b);
    {
        vex_a64_stp_pre(b, 29u, 30u, 31u, -48);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_add_imm(b, 9u, 31u, 47u);
        vex_a64_mov_reg(b, 10u, 9u);
        vex_a64_movz(b, 11u, 10u, 0u);
        u32 nzBr = vex_a64_pos(b);
        vex_a64_cbnz(b, 0u, 0);
        vex_a64_sub_imm(b, 9u, 9u, 1u);
        vex_a64_movz(b, 12u, (u16) '0', 0u);
        vex_a64_strb(b, 12u, 9u, 0u);
        u32 wrBr = vex_a64_pos(b);
        vex_a64_b(b, 0);
        u32 loopLbl = vex_a64_pos(b);
        vex_a64_patch_cbz(b, nzBr, loopLbl);
        vex_a64_udiv(b, 12u, 0u, 11u);
        vex_a64_msub(b, 13u, 12u, 11u, 0u);
        vex_a64_add_imm(b, 13u, 13u, (u32) '0');
        vex_a64_sub_imm(b, 9u, 9u, 1u);
        vex_a64_strb(b, 13u, 9u, 0u);
        vex_a64_mov_reg(b, 0u, 12u);
        vex_a64_cbnz(b, 0u, (i32) loopLbl - (i32) vex_a64_pos(b));
        vex_a64_patch_b(b, wrBr, vex_a64_pos(b));
        vex_a64_mov_reg(b, 1u, 9u);
        vex_a64_sub_reg(b, 2u, 10u, 9u);
        vex_a64_movz(b, 0u, 1u, 0u);
        vex_a64_movz(b, 16u, 4u, 0u);
        vex_a64_svc(b, 0x80u);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 48);
        vex_a64_ret(b);
    }

    (*mc).stubs.writeI64Off = vex_a64_pos(b);
    {
        vex_a64_stp_pre(b, 29u, 30u, 31u, -32);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_cmp_imm(b, 0u, 0u);
        u32 posBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_GE, 0);
        vex_a64_neg(b, 9u, 0u);
        vex_a64_str_x(b, 9u, 31u, 16u);
        vex_a64_movz(b, 10u, (u16) '-', 0u);
        vex_a64_strb(b, 10u, 31u, 24u);
        vex_a64_add_imm(b, 1u, 31u, 24u);
        vex_a64_movz(b, 2u, 1u, 0u);
        vex_a64_movz(b, 0u, 1u, 0u);
        vex_a64_movz(b, 16u, 4u, 0u);
        vex_a64_svc(b, 0x80u);
        vex_a64_ldr_x(b, 0u, 31u, 16u);
        vex_a64_patch_bcond(b, posBr, vex_a64_pos(b));
        vex_m_emit_bl_stub(mc, b, 6u);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 32);
        vex_a64_ret(b);
    }

    (*mc).stubs.writeBoolOff = vex_a64_pos(b);
    {
        u32 fBr = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        vex_m_emit_adrp_str(mc, b, 0u, (*mc).trueStrIdx);
        u32 goBr = vex_a64_pos(b);
        vex_a64_b(b, 0);
        vex_a64_patch_cbz(b, fBr, vex_a64_pos(b));
        vex_m_emit_adrp_str(mc, b, 0u, (*mc).falseStrIdx);
        vex_a64_patch_b(b, goBr, vex_a64_pos(b));
        vex_m_emit_bl_stub(mc, b, 5u);
        vex_a64_ret(b);
    }

    (*mc).stubs.writeNlOff = vex_a64_pos(b);
    {
        vex_m_emit_adrp_str(mc, b, 1u, (*mc).nlStrIdx);
        vex_a64_movz(b, 0u, 1u, 0u);
        vex_a64_movz(b, 2u, 1u, 0u);
        vex_a64_movz(b, 16u, 4u, 0u);
        vex_a64_svc(b, 0x80u);
        vex_a64_ret(b);
    }

    (*mc).stubs.trapOff = vex_a64_pos(b);
    {
        vex_m_emit_adrp_str(mc, b, 1u, (*mc).trapStrIdx);
        vex_a64_movz(b, 0u, 2u, 0u);
        vex_a64_movz(b, 2u, (*mc).strs[(*mc).trapStrIdx].len, 0u);
        vex_a64_movz(b, 16u, 4u, 0u);
        vex_a64_svc(b, 0x80u);
        vex_a64_movz(b, 0u, 1u, 0u);
        vex_a64_movz(b, 16u, 1u, 0u);
        vex_a64_svc(b, 0x80u);
    }
}

static u8 vex_m_type_kind(string tn, bool isSlice)
{
    if (isSlice) {
        return 4u;
    }
    if (!tn || tn[0] == '\0' || vex_str_eq(tn, "void") || vex_str_eq(tn, "fn")) {
        return 0u;
    }
    if (vex_str_eq(tn, "string") || vex_str_eq(tn, "str")) {
        return 2u;
    }
    if (vex_str_eq(tn, "u8") || vex_str_eq(tn, "u16") || vex_str_eq(tn, "u32") ||
        vex_str_eq(tn, "u64") || vex_str_eq(tn, "bytes") || vex_str_eq(tn, "bool") ||
        vex_str_eq(tn, "utf8")) {
        return 1u;
    }
    if (vex_str_eq(tn, "i8") || vex_str_eq(tn, "i16") || vex_str_eq(tn, "i32") ||
        vex_str_eq(tn, "i64") || vex_str_eq(tn, "char") || vex_str_eq(tn, "enum")) {
        return 0u;
    }
    if (vex_str_eq(tn, "f64") || vex_str_eq(tn, "f32")) {
        return 3u;
    }
    return 5u;
}

static u64 vex_m_cast_const_int(u64 val, string dt)
{
    if (vex_str_eq(dt, "u8") || vex_str_eq(dt, "utf8")) {
        return (u64) (u8) val;
    }
    if (vex_str_eq(dt, "u16")) {
        return (u64) (u16) val;
    }
    if (vex_str_eq(dt, "u32")) {
        return (u64) (u32) val;
    }
    if (vex_str_eq(dt, "i8")) {
        return (u64) (i64) (i8) val;
    }
    if (vex_str_eq(dt, "i16")) {
        return (u64) (i64) (i16) val;
    }
    if (vex_str_eq(dt, "i32")) {
        return (u64) (i64) (i32) val;
    }
    if (vex_str_eq(dt, "bool")) {
        return val != 0u ? 1u : 0u;
    }
    return val;
}

static u32 vex_m_find_method(const VexMachoCtx *mc, const VexVmUnit *prefer,
                             string clsName, string fnName)
{
    if (prefer) {
        for (u32 i = 0u; i < (*mc).methodCount; i++) {
            if ((*mc).mUnits[i] == prefer &&
                vex_str_eq(vex_m_name((*mc).mUnits[i], (*(*mc).methods[i]).nameIdx), fnName)) {
                return i;
            }
        }
    }
    if (clsName && clsName[0] != '\0') {
        for (u32 i = 0u; i < (*mc).methodCount; i++) {
            const VexVmUnit *u = (*mc).mUnits[i];
            if (((*u).className && vex_str_eq((*u).className, clsName)) ||
                ((*u).symbolPrefix && vex_str_eq((*u).symbolPrefix, clsName))) {
                if (vex_str_eq(vex_m_name(u, (*(*mc).methods[i]).nameIdx), fnName)) {
                    return i;
                }
            }
        }
    }
    for (u32 i = 0u; i < (*mc).methodCount; i++) {
        if (vex_str_eq(vex_m_name((*mc).mUnits[i], (*(*mc).methods[i]).nameIdx), fnName)) {
            return i;
        }
    }
    return 0xFFFFFFFFu;
}

static u32 vex_m_load_sv(VexArm64Buf *b, const VexMachoMState *st, u32 sv, u32 scratch)
{
    const VexMachoSv *s = &(*st).svs[sv];
    if ((*s).physReg >= 0) {
        return (u32) (*s).physReg;
    }
    vex_a64_ldr_x_off(b, scratch, 31u, (u32) (*s).spillOff, 17u);
    return scratch;
}

static u32 vex_m_load_vreg(VexArm64Buf *b, const VexMachoMState *st, u16 vreg, u32 scratch)
{
    if (vreg < (*st).regCount && (*st).isConst[vreg]) {
        vex_a64_mov_imm64(b, scratch, (*st).constVal[vreg]);
        return scratch;
    }
    u32 sv = (*st).vregToSvLo[vreg];
    if (sv == 0xFFFFFFFFu) {
        vex_a64_movz(b, scratch, 0u, 0u);
        return scratch;
    }
    return vex_m_load_sv(b, st, sv, scratch);
}

static fn vex_m_load_vreg_into(VexArm64Buf *b, const VexMachoMState *st, u16 vreg, u32 dst)
{
    if (vreg < (*st).regCount && (*st).isConst[vreg]) {
        vex_a64_mov_imm64(b, dst, (*st).constVal[vreg]);
        return;
    }
    u32 sv = (*st).vregToSvLo[vreg];
    if (sv == 0xFFFFFFFFu) {
        vex_a64_movz(b, dst, 0u, 0u);
        return;
    }
    const VexMachoSv *s = &(*st).svs[sv];
    if ((*s).physReg >= 0) {
        vex_a64_mov_reg(b, dst, (u32) (*s).physReg);
    } else {
        vex_a64_ldr_x_off(b, dst, 31u, (u32) (*s).spillOff, 17u);
    }
}

static fn vex_m_store_sv(VexArm64Buf *b, const VexMachoMState *st, u32 sv, u32 src)
{
    const VexMachoSv *s = &(*st).svs[sv];
    if ((*s).physReg >= 0) {
        vex_a64_mov_reg(b, (u32) (*s).physReg, src);
    } else {
        vex_a64_str_x_off(b, src, 31u, (u32) (*s).spillOff, 17u);
    }
}

static u32 vex_m_dst_sv(const VexMachoMState *st, u32 sv, u32 scratch)
{
    const VexMachoSv *s = &(*st).svs[sv];
    return (*s).physReg >= 0 ? (u32) (*s).physReg : scratch;
}

static fn vex_m_add_patch(VexMachoMState *st, u32 instrIdx, u32 targetId, u8 kind, u8 cond, u8 reg)
{
    if ((*st).patchCount >= (*st).patchCap) {
        u32 nc = (*st).patchCap == 0u ? 64u : (*st).patchCap * 2u;
        VexArm64Patch *np = (VexArm64Patch *) realloc((*st).patches, (bytes) nc * sizeof(VexArm64Patch));
        if (!np) {
            return;
        }
        (*st).patches = np;
        (*st).patchCap = nc;
    }
    (*st).patches[(*st).patchCount].instrIdx = instrIdx;
    (*st).patches[(*st).patchCount].targetId = targetId;
    (*st).patches[(*st).patchCount].kind = kind;
    (*st).patches[(*st).patchCount].cond = cond;
    (*st).patches[(*st).patchCount].reg = reg;
    (*st).patchCount = (*st).patchCount + 1u;
}

static VexArm64Cond vex_m_cmp_cond(u8 op, bool isU)
{
    if (op == VEX_OP_CMP_EQ_VAL) {
        return VEX_A64_EQ;
    }
    if (op == VEX_OP_CMP_NEQ_VAL) {
        return VEX_A64_NE;
    }
    if (op == VEX_OP_CMP_LT_VAL) {
        return isU ? VEX_A64_LO : VEX_A64_LT;
    }
    if (op == VEX_OP_CMP_LTE_VAL) {
        return isU ? VEX_A64_LS : VEX_A64_LE;
    }
    if (op == VEX_OP_CMP_GT_VAL) {
        return isU ? VEX_A64_HI : VEX_A64_GT;
    }
    return isU ? VEX_A64_HS : VEX_A64_GE;
}

static bool vex_m_is_cmp(u8 op)
{
    return op >= VEX_OP_CMP_EQ_VAL && op <= VEX_OP_CMP_GTE_VAL;
}

static fn vex_m_touch(const VexMachoMState *st, u16 vreg, u32 pc, u64 w)
{
    if (vreg >= (*st).regCount) {
        return;
    }
    u32 lo = (*st).vregToSvLo[vreg];
    if (lo != 0xFFFFFFFFu) {
        if (pc < (*st).svs[lo].startPc) {
            (*st).svs[lo].startPc = pc;
        }
        if (pc > (*st).svs[lo].endPc) {
            (*st).svs[lo].endPc = pc;
        }
        (*st).svs[lo].weight = (*st).svs[lo].weight + w;
    }
    u32 hi = (*st).vregToSvHi[vreg];
    if (hi != 0xFFFFFFFFu) {
        if (pc < (*st).svs[hi].startPc) {
            (*st).svs[hi].startPc = pc;
        }
        if (pc > (*st).svs[hi].endPc) {
            (*st).svs[hi].endPc = pc;
        }
        (*st).svs[hi].weight = (*st).svs[hi].weight + w;
    }
}

static bool vex_m_instr_calls(const VexVmUnit *u, const VexVmMethod *m, const VexVmInstr *ins)
{
    u8 op = (*ins).op;
    u8 fl = (*ins).flags;
    if (op == VEX_OP_ALLOC_OBJ_VAL || op == VEX_OP_ALLOC_SLICE_VAL ||
        op == VEX_OP_DECONSTRUCT_VAL || op == VEX_OP_CALL_LOCAL_VAL ||
        op == VEX_OP_CALL_CLASS_VAL || op == VEX_OP_CALL_BUILTIN_VAL ||
        op == VEX_OP_TRAP_VAL) {
        return true;
    }
    if (op == VEX_OP_INDEX_GET_VAL || op == VEX_OP_INDEX_SET_VAL) {
        return (fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u;
    }
    if (op == VEX_OP_SLICE_LEN_VAL && (*ins).a < (*m).regCount && (*m).regTypes) {
        bool isSl = ((*m).regTypes[(*ins).a].flags & VEX_CREG_SLICE) != 0u;
        string tn = vex_m_name(u, (*m).regTypes[(*ins).a].typeIdx);
        return !isSl && (vex_str_eq(tn, "string") || vex_str_eq(tn, "str"));
    }
    if ((op == VEX_OP_CMP_EQ_VAL || op == VEX_OP_CMP_NEQ_VAL) &&
        (*ins).a < (*m).regCount && (*m).regTypes) {
        string tn = vex_m_name(u, (*m).regTypes[(*ins).a].typeIdx);
        return vex_str_eq(tn, "string") || vex_str_eq(tn, "str");
    }
    return false;
}

static bool vex_m_compile_method(VexMachoCtx *mc, VexArm64Buf *b, u32 mIdx)
{
    const VexVmUnit *unit = (*mc).mUnits[mIdx];
    const VexVmMethod *origM = (*mc).methods[mIdx];
    VexVmMethod optM = *origM;
    VexVmInstr *optInstrs = nullptr;
    u32 *optLabelPcs = nullptr;
    if ((*origM).instrCount > 0u) {
        optInstrs = (VexVmInstr *) malloc((bytes) (*origM).instrCount * sizeof(VexVmInstr));
        if (optInstrs) {
            memcpy(optInstrs, (*origM).instrs, (bytes) (*origM).instrCount * sizeof(VexVmInstr));
            optM.instrs = optInstrs;
        }
    }
    if ((*origM).labelCount > 0u) {
        optLabelPcs = (u32 *) malloc((bytes) (*origM).labelCount * sizeof(u32));
        if (optLabelPcs) {
            memcpy(optLabelPcs, (*origM).labelPcs, (bytes) (*origM).labelCount * sizeof(u32));
            optM.labelPcs = optLabelPcs;
        }
    }
    if (optInstrs && optLabelPcs && (*origM).regCount > 0u) {
        u8 *tmpKinds = (u8 *) calloc((*origM).regCount, 1u);
        if (tmpKinds) {
            for (u16 r = 0u; r < (*origM).regCount; r++) {
                bool isSl = (*origM).regTypes && ((*origM).regTypes[r].flags & VEX_CREG_SLICE) != 0u;
                string tn = (*origM).regTypes ? vex_m_name(unit, (*origM).regTypes[r].typeIdx) : "i64";
                tmpKinds[r] = vex_m_type_kind(tn, isSl);
            }
            vex_jit_opt_instrs(optInstrs, (*origM).instrCount, tmpKinds, (*origM).regCount,
                               optLabelPcs, (*origM).labelCount);
            free(tmpKinds);
        }
    }
    const VexVmMethod *m = &optM;
    u32 unitIdx = 0u;
    for (u32 ui = 0u; ui < (*mc).unitCount; ui++) {
        if ((*mc).units[ui] == unit) {
            unitIdx = ui;
            break;
        }
    }
    u16 rc = (*m).regCount;
    u32 n = (*m).instrCount;

    VexMachoMState st;
    memset(&st, 0, sizeof(st));
    st.mc = mc;
    st.unit = unit;
    st.method = m;
    st.unitIdx = unitIdx;
    st.regCount = rc;
    st.kinds = rc > 0u ? (u8 *) calloc(rc, 1u) : nullptr;
    st.defCount = rc > 0u ? (u32 *) calloc(rc, sizeof(u32)) : nullptr;
    st.isConst = rc > 0u ? (bool *) calloc(rc, sizeof(bool)) : nullptr;
    st.constVal = rc > 0u ? (u64 *) calloc(rc, sizeof(u64)) : nullptr;
    st.isDeadConst = rc > 0u ? (bool *) calloc(rc, sizeof(bool)) : nullptr;
    st.vregToSvLo = rc > 0u ? (u32 *) malloc((bytes) rc * sizeof(u32)) : nullptr;
    st.vregToSvHi = rc > 0u ? (u32 *) malloc((bytes) rc * sizeof(u32)) : nullptr;
    st.stackSlice = rc > 0u ? (bool *) calloc(rc, sizeof(bool)) : nullptr;
    st.stackSliceOff = rc > 0u ? (u32 *) calloc(rc, sizeof(u32)) : nullptr;
    st.stackSliceBytes = rc > 0u ? (u32 *) calloc(rc, sizeof(u32)) : nullptr;
    st.labelRefs = (u32 *) calloc((*m).labelCount + 2u, sizeof(u32));
    st.labelOffs = (u32 *) calloc((*m).labelCount + 2u, sizeof(u32));
    st.epilogueLabel = (*m).labelCount;

    for (u16 r = 0u; r < rc; r++) {
        st.vregToSvLo[r] = 0xFFFFFFFFu;
        st.vregToSvHi[r] = 0xFFFFFFFFu;
        bool isSl = (*m).regTypes && ((*m).regTypes[r].flags & VEX_CREG_SLICE) != 0u;
        string tn = (*m).regTypes ? vex_m_name(unit, (*m).regTypes[r].typeIdx) : "i64";
        st.kinds[r] = vex_m_type_kind(tn, isSl);
    }

    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        if (op == VEX_OP_GPU_FROM_DISCRETE_VAL || op == VEX_OP_CALL_CAP_VAL ||
            op == VEX_OP_SECURE_ALLOC_VAL || op == VEX_OP_SECURE_READ_VAL ||
            op == VEX_OP_SECURE_WRITE_VAL || op == VEX_OP_SECURE_WIPE_VAL) {
            fprintf(stderr, "error: [vex-macho]: opcode 0x%02x requires full runtime; run with vexrun/vexrun-gpu\n", (u32) op);
            (*mc).failed = true;
            return false;
        }
        if (op == VEX_OP_INDEX_GET_VAL && (*ins).a < rc && (*ins).dst < rc) {
            bool isSl = (*m).regTypes && ((*m).regTypes[(*ins).a].flags & VEX_CREG_SLICE) != 0u;
            string tn = (*m).regTypes ? vex_m_name(unit, (*m).regTypes[(*ins).a].typeIdx) : "";
            if (!isSl && (vex_str_eq(tn, "string") || vex_str_eq(tn, "str"))) {
                st.kinds[(*ins).dst] = 1u;
            }
        } else if (op == VEX_OP_SLICE_LEN_VAL && (*ins).dst < rc) {
            st.kinds[(*ins).dst] = 1u;
        } else if ((vex_m_is_cmp(op) || op == VEX_OP_AND_VAL || op == VEX_OP_OR_VAL ||
                    op == VEX_OP_NOT_VAL || op == VEX_OP_CONST_BOOL_VAL) && (*ins).dst < rc) {
            st.kinds[(*ins).dst] = 1u;
        } else if (op == VEX_OP_CONST_STR_VAL && (*ins).dst < rc) {
            st.kinds[(*ins).dst] = 2u;
        } else if (op == VEX_OP_ALLOC_SLICE_VAL && (*ins).dst < rc) {
            st.kinds[(*ins).dst] = 4u;
        } else if (op == VEX_OP_ALLOC_OBJ_VAL && (*ins).dst < rc) {
            st.kinds[(*ins).dst] = 5u;
        }
        if ((op == VEX_OP_JMP_VAL || op == VEX_OP_BR_IF_FALSE_VAL) && (*ins).dst < (*m).labelCount) {
            st.labelRefs[(*ins).dst] = st.labelRefs[(*ins).dst] + 1u;
        }
        if (op == VEX_OP_CALL_LOCAL_VAL || op == VEX_OP_CALL_CLASS_VAL || op == VEX_OP_CALL_BUILTIN_VAL) {
            st.hasAnyCall = true;
        }
    }

    for (u16 p = 0u; p < (*m).paramCount && p < rc; p++) {
        st.defCount[p] = st.defCount[p] + 1u;
    }
    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        if (op != VEX_OP_NOP_VAL && op != VEX_OP_LABEL_VAL && op != VEX_OP_JMP_VAL &&
            op != VEX_OP_BR_IF_FALSE_VAL && op != VEX_OP_RET_VAL && op != VEX_OP_RET_VOID_VAL &&
            op != VEX_OP_TRAP_VAL && op != VEX_OP_ARG_VAL && op != VEX_OP_DECONSTRUCT_VAL &&
            op != VEX_OP_INDEX_SET_VAL && op != VEX_OP_SET_FIELD_VAL && op != VEX_OP_SET_MODVAR_VAL) {
            if ((*ins).dst < rc) {
                st.defCount[(*ins).dst] = st.defCount[(*ins).dst] + 1u;
            }
        }
    }
    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        if ((*ins).dst >= rc || st.defCount[(*ins).dst] != 1u) {
            continue;
        }
        if (op == VEX_OP_CONST_I64_VAL && st.kinds[(*ins).dst] <= 2u) {
            st.isConst[(*ins).dst] = true;
            st.constVal[(*ins).dst] = (*ins).imm;
        } else if (op == VEX_OP_CONST_BOOL_VAL) {
            st.isConst[(*ins).dst] = true;
            st.constVal[(*ins).dst] = ((*ins).a != 0u || (*ins).imm != 0u) ? 1u : 0u;
        } else if (op == VEX_OP_CAST_VAL && (*ins).a < rc && st.isConst[(*ins).a] &&
                   st.kinds[(*ins).dst] <= 1u && st.kinds[(*ins).a] <= 1u) {
            string dt = (*m).regTypes ? vex_m_name(unit, (*m).regTypes[(*ins).dst].typeIdx) : "i64";
            st.isConst[(*ins).dst] = true;
            st.constVal[(*ins).dst] = vex_m_cast_const_int(st.constVal[(*ins).a], dt);
        }
    }

    vex_jit_analyze_stack_slices_raw(unit, m, rc, st.defCount, st.isConst, st.constVal,
                                     st.stackSlice, st.stackSliceBytes);

    st.svs = (VexMachoSv *) calloc((bytes) rc * 2u + 1u, sizeof(VexMachoSv));
    st.svCount = 0u;
    for (u16 r = 0u; r < rc; r++) {
        if (st.isConst[r]) {
            st.isDeadConst[r] = true;
            continue;
        }
        u32 lo = st.svCount++;
        st.svs[lo].vreg = r;
        st.svs[lo].part = 0u;
        st.svs[lo].startPc = n + 1u;
        st.svs[lo].physReg = -1;
        st.vregToSvLo[r] = lo;
        if (st.kinds[r] == 4u || st.kinds[r] == 5u) {
            u32 hi = st.svCount++;
            st.svs[hi].vreg = r;
            st.svs[hi].part = 1u;
            st.svs[hi].startPc = n + 1u;
            st.svs[hi].physReg = -1;
            st.vregToSvHi[r] = hi;
        }
    }

    u32 *ld = (u32 *) calloc(n + 1u, sizeof(u32));
    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        if (((*ins).op == VEX_OP_JMP_VAL || (*ins).op == VEX_OP_BR_IF_FALSE_VAL) &&
            (*ins).dst < (*m).labelCount) {
            u32 t = (*m).labelPcs[(*ins).dst];
            if (t < pc) {
                for (u32 k = t; k <= pc; k++) {
                    ld[k] = ld[k] + 1u;
                }
            }
        }
    }
    for (u16 p = 0u; p < (*m).paramCount && p < rc; p++) {
        vex_m_touch(&st, p, 0u, 4u);
    }
    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        u32 d = ld[pc] > 4u ? 4u : ld[pc];
        u64 w = 1ULL << (d * 2u);
        if (op == VEX_OP_NOP_VAL || op == VEX_OP_LABEL_VAL || op == VEX_OP_JMP_VAL ||
            op == VEX_OP_RET_VOID_VAL || op == VEX_OP_TRAP_VAL) {
            continue;
        }
        if (op == VEX_OP_BR_IF_FALSE_VAL || op == VEX_OP_RET_VAL || op == VEX_OP_ARG_VAL ||
            op == VEX_OP_DECONSTRUCT_VAL || op == VEX_OP_SET_MODVAR_VAL) {
            vex_m_touch(&st, (*ins).a, pc, w);
        } else if (op == VEX_OP_CONST_I64_VAL || op == VEX_OP_CONST_STR_VAL ||
                   op == VEX_OP_CONST_BOOL_VAL || op == VEX_OP_CONST_NULL_VAL ||
                   op == VEX_OP_ALLOC_OBJ_VAL || op == VEX_OP_GET_MODVAR_VAL) {
            vex_m_touch(&st, (*ins).dst, pc, w);
        } else if (op == VEX_OP_MOV_VAL || op == VEX_OP_NEG_VAL || op == VEX_OP_NOT_VAL ||
                   op == VEX_OP_BNOT_VAL || op == VEX_OP_CAST_VAL || op == VEX_OP_SLICE_LEN_VAL ||
                   op == VEX_OP_GET_FIELD_VAL) {
            vex_m_touch(&st, (*ins).dst, pc, w);
            vex_m_touch(&st, (*ins).a, pc, w);
        } else if (op == VEX_OP_SET_FIELD_VAL) {
            vex_m_touch(&st, (*ins).dst, pc, w);
            vex_m_touch(&st, (*ins).b, pc, w);
        } else if (op == VEX_OP_INDEX_SET_VAL) {
            vex_m_touch(&st, (*ins).dst, pc, w);
            vex_m_touch(&st, (*ins).a, pc, w);
            vex_m_touch(&st, (*ins).b, pc, w);
        } else if (op == VEX_OP_ALLOC_SLICE_VAL) {
            vex_m_touch(&st, (*ins).dst, pc, w);
            vex_m_touch(&st, (*ins).b, pc, w);
        } else if (op == VEX_OP_CALL_LOCAL_VAL || op == VEX_OP_CALL_CLASS_VAL ||
                   op == VEX_OP_CALL_BUILTIN_VAL) {
            vex_m_touch(&st, (*ins).dst, pc, w);
        } else {
            vex_m_touch(&st, (*ins).dst, pc, w);
            vex_m_touch(&st, (*ins).a, pc, w);
            vex_m_touch(&st, (*ins).b, pc, w);
        }
    }

    bool chg = true;
    for (u32 it = 0u; chg && it < 8u; it++) {
        chg = false;
        for (u32 pc = 0u; pc < n; pc++) {
            const VexVmInstr *ins = &(*m).instrs[pc];
            if (((*ins).op == VEX_OP_JMP_VAL || (*ins).op == VEX_OP_BR_IF_FALSE_VAL) &&
                (*ins).dst < (*m).labelCount) {
                u32 t = (*m).labelPcs[(*ins).dst];
                if (t < pc) {
                    for (u32 s = 0u; s < st.svCount; s++) {
                        if (st.svs[s].startPc <= t && st.svs[s].endPc >= t && st.svs[s].endPc < pc) {
                            st.svs[s].endPc = pc;
                            chg = true;
                        }
                    }
                }
            }
        }
    }

    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *cins = &(*m).instrs[pc];
        if (((*cins).op == VEX_OP_ALLOC_SLICE_VAL && (*cins).dst < rc && st.stackSlice[(*cins).dst]) ||
            ((*cins).op == VEX_OP_DECONSTRUCT_VAL && (*cins).b == VEX_DECON_SLICE &&
             (*cins).a < rc && st.stackSlice[(*cins).a])) {
            continue;
        }
        if (!vex_m_instr_calls(unit, m, cins)) {
            continue;
        }
        for (u32 s = 0u; s < st.svCount; s++) {
            bool liveBefore = (st.svs[s].startPc < pc) ||
                              (pc == 0u && st.svs[s].vreg < (*m).paramCount);
            if (liveBefore && st.svs[s].endPc >= pc) {
                st.svs[s].crossesCall = true;
            }
        }
    }

    u32 *ord = (u32 *) malloc((bytes) (st.svCount + 1u) * sizeof(u32));
    u32 liveN = 0u;
    for (u32 s = 0u; s < st.svCount; s++) {
        if (st.svs[s].startPc <= st.svs[s].endPc) {
            ord[liveN++] = s;
        }
    }
    for (u32 i = 1u; i < liveN; i++) {
        u32 key = ord[i];
        u64 kw = st.svs[key].weight;
        u32 j = i;
        while (j > 0u && st.svs[ord[j - 1u]].weight < kw) {
            ord[j] = ord[j - 1u];
            j--;
        }
        ord[j] = key;
    }

    u32 spillBytes = 0u;
    for (u32 oi = 0u; oi < liveN; oi++) {
        VexMachoSv *sv = &st.svs[ord[oi]];
        bool ok = false;
        if (!(*sv).crossesCall) {
            for (u32 ri = 0u; ri < 11u; ri++) {
                u8 pr = s_mCallerGprs[ri];
                if ((*sv).vreg < (*m).paramCount && pr <= 7u) {
                    continue;
                }
                bool busy = false;
                for (u32 pj = 0u; pj < oi; pj++) {
                    VexMachoSv *o = &st.svs[ord[pj]];
                    if ((*o).physReg == (i8) pr && !((*o).endPc < (*sv).startPc || (*sv).endPc < (*o).startPc)) {
                        busy = true;
                        break;
                    }
                }
                if (!busy) {
                    (*sv).physReg = (i8) pr;
                    ok = true;
                    break;
                }
            }
        }
        if (!ok) {
            for (u32 ri = 0u; ri < 10u; ri++) {
                u8 pr = s_mCalleeGprs[ri];
                bool busy = false;
                for (u32 pj = 0u; pj < oi; pj++) {
                    VexMachoSv *o = &st.svs[ord[pj]];
                    if ((*o).physReg == (i8) pr && !((*o).endPc < (*sv).startPc || (*sv).endPc < (*o).startPc)) {
                        busy = true;
                        break;
                    }
                }
                if (!busy) {
                    (*sv).physReg = (i8) pr;
                    st.usedCalleeGpr[ri] = true;
                    ok = true;
                    break;
                }
            }
        }
        if (!ok) {
            (*sv).spillOff = (i32) spillBytes;
            spillBytes = spillBytes + 8u;
        }
    }
    free(ord);
    free(ld);

    for (u32 ri = 0u; ri < 10u; ri++) {
        if (st.usedCalleeGpr[ri]) {
            st.savedGprList[st.savedGprCount++] = s_mCalleeGprs[ri];
        }
    }
    u32 saveBytes = 16u + (st.savedGprCount + 1u) / 2u * 16u;
    for (u32 s = 0u; s < st.svCount; s++) {
        if (st.svs[s].physReg < 0) {
            st.svs[s].spillOff = st.svs[s].spillOff + (i32) saveBytes;
        }
    }
    u32 curOff = saveBytes + ((spillBytes + 15u) & ~15u);
    st.argSlotsOff = curOff;
    st.argHintsOff = curOff;
    if (st.hasAnyCall) {
        curOff = curOff + VEX_MACHO_MAX_ARGS * 8u;
        st.argHintsOff = curOff;
        curOff = curOff + VEX_MACHO_MAX_ARGS * 2u;
    }
    for (u16 r = 0u; r < rc; r++) {
        if (st.stackSlice[r]) {
            curOff = (curOff + 15u) & ~15u;
            st.stackSliceOff[r] = curOff;
            curOff = curOff + st.stackSliceBytes[r];
        }
    }
    st.frameBytes = (curOff + 15u) & ~15u;

    (*mc).methodOffs[mIdx] = vex_a64_pos(b);

    vex_a64_sub_sp(b, st.frameBytes, 16u);
    vex_a64_stp_off(b, 29u, 30u, 31u, 0);
    vex_a64_mov_sp(b, 29u, 31u);
    u32 off = 16u;
    for (u32 i = 0u; i < st.savedGprCount; i = i + 2u) {
        u32 r1 = st.savedGprList[i];
        u32 r2 = (i + 1u < st.savedGprCount) ? st.savedGprList[i + 1u] : 31u;
        vex_a64_stp_off(b, r1, r2, 31u, (i32) off);
        off = off + 16u;
    }

    for (u16 p = 0u; p < (*m).paramCount && p < rc && p < 8u; p++) {
        vex_m_store_sv(b, &st, st.vregToSvLo[p], (u32) p);
    }

    u32 callArgRegs[VEX_MACHO_MAX_ARGS];
    memset(callArgRegs, 0, sizeof(callArgRegs));
    u32 callArgCount = 0u;

    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        u8 fl = (*ins).flags;
        u16 dst = (*ins).dst;
        u16 a = (*ins).a;
        u16 bOp = (*ins).b;
        u16 c = (*ins).c;
        u16 d = (*ins).d;
        u64 imm = (*ins).imm;

        if (op == VEX_OP_LABEL_VAL) {
            if (dst < (*m).labelCount) {
                st.labelOffs[dst] = vex_a64_pos(b);
            }
            continue;
        }
        if (op == VEX_OP_NOP_VAL) {
            continue;
        }

        if (vex_m_is_cmp(op) && pc + 1u < n &&
            (*m).instrs[pc + 1u].op == VEX_OP_BR_IF_FALSE_VAL &&
            (*m).instrs[pc + 1u].a == dst &&
            a < rc && bOp < rc && st.kinds[a] != 2u && st.kinds[bOp] != 2u) {
            u32 tmpSv = st.vregToSvLo[dst];
            bool tmpDies = (tmpSv != 0xFFFFFFFFu && st.svs[tmpSv].endPc == pc + 1u);
            u32 targetLbl = (*m).instrs[pc + 1u].dst;
            bool isU = (st.kinds[a] == 1u || st.kinds[bOp] == 1u);
            VexArm64Cond cc = vex_m_cmp_cond(op, isU);

            if (tmpDies && targetLbl < (*m).labelCount && st.labelRefs[targetLbl] == 1u) {
                if (pc + 3u < n &&
                    (*m).instrs[pc + 2u].op == VEX_OP_MOV_VAL &&
                    (*m).instrs[pc + 3u].op == VEX_OP_LABEL_VAL &&
                    (*m).instrs[pc + 3u].dst == targetLbl) {
                    u16 tgt = (*m).instrs[pc + 2u].dst;
                    u16 rhs = (*m).instrs[pc + 2u].a;
                    if (tgt < rc && st.kinds[tgt] <= 2u) {
                        u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                        if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                            vex_a64_cmp_imm(b, ra, (u32) st.constVal[bOp]);
                        } else {
                            u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                            vex_a64_cmp_reg(b, ra, rb);
                        }
                        u32 rt = vex_m_load_vreg(b, &st, tgt, 9u);
                        u32 rr = vex_m_load_vreg(b, &st, rhs, 10u);
                        u32 outR = vex_m_dst_sv(&st, st.vregToSvLo[tgt], 9u);
                        vex_a64_csel(b, outR, rr, rt, cc);
                        vex_m_store_sv(b, &st, st.vregToSvLo[tgt], outR);
                        st.labelOffs[targetLbl] = vex_a64_pos(b);
                        pc = pc + 3u;
                        continue;
                    }
                }
                if (pc + 4u < n &&
                    (*m).instrs[pc + 2u].op == VEX_OP_CONST_I64_VAL &&
                    (*m).instrs[pc + 3u].op == VEX_OP_MOV_VAL &&
                    (*m).instrs[pc + 3u].a == (*m).instrs[pc + 2u].dst &&
                    (*m).instrs[pc + 4u].op == VEX_OP_LABEL_VAL &&
                    (*m).instrs[pc + 4u].dst == targetLbl) {
                    u16 tgt = (*m).instrs[pc + 3u].dst;
                    u64 cval = (*m).instrs[pc + 2u].imm;
                    if (tgt < rc && st.kinds[tgt] <= 2u) {
                        u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                        if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                            vex_a64_cmp_imm(b, ra, (u32) st.constVal[bOp]);
                        } else {
                            u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                            vex_a64_cmp_reg(b, ra, rb);
                        }
                        u32 rt = vex_m_load_vreg(b, &st, tgt, 9u);
                        u32 outR = vex_m_dst_sv(&st, st.vregToSvLo[tgt], 9u);
                        if (cval == 0u) {
                            vex_a64_csel(b, outR, 31u, rt, cc);
                        } else {
                            vex_a64_mov_imm64(b, 10u, cval);
                            vex_a64_csel(b, outR, 10u, rt, cc);
                        }
                        vex_m_store_sv(b, &st, st.vregToSvLo[tgt], outR);
                        st.labelOffs[targetLbl] = vex_a64_pos(b);
                        pc = pc + 4u;
                        continue;
                    }
                }
            }

            if (tmpDies && targetLbl < (*m).labelCount) {
                u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                    vex_a64_cmp_imm(b, ra, (u32) st.constVal[bOp]);
                } else {
                    u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                    vex_a64_cmp_reg(b, ra, rb);
                }
                VexArm64Cond inv = (VexArm64Cond) ((u32) cc ^ 1u);
                u32 brIdx = vex_a64_pos(b);
                vex_a64_b_cond(b, inv, 0);
                vex_m_add_patch(&st, brIdx, targetLbl, 1u, (u8) inv, 0u);
                pc = pc + 1u;
                continue;
            }
        }

        switch (op) {
            case VEX_OP_CONST_I64_VAL:
                if (dst < rc && !st.isDeadConst[dst]) {
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_mov_imm64(b, dr, imm);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_CONST_STR_VAL:
                if (dst < rc) {
                    u32 sidx = vex_m_intern_str(mc, vex_m_name(unit, a));
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_m_emit_adrp_str(mc, b, dr, sidx);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_CONST_BOOL_VAL:
                if (dst < rc && !st.isDeadConst[dst]) {
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_movz(b, dr, (u16) ((a != 0u || imm != 0u) ? 1u : 0u), 0u);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_CONST_NULL_VAL:
                if (dst < rc) {
                    vex_a64_movz(b, 9u, 0u, 0u);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], 9u);
                    if (st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], 9u);
                    }
                }
                break;

            case VEX_OP_MOV_VAL:
                if (dst < rc && a < rc) {
                    if (st.kinds[dst] == 4u || st.kinds[dst] == 5u) {
                        u32 lo = vex_m_load_sv(b, &st, st.vregToSvLo[a], 9u);
                        u32 hi = vex_m_load_sv(b, &st, st.vregToSvHi[a], 10u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], lo);
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], hi);
                    } else {
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                        vex_m_load_vreg_into(b, &st, a, dr);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_ADD_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                        vex_a64_add_imm(b, dr, ra, (u32) st.constVal[bOp]);
                    } else {
                        u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                        vex_a64_add_reg(b, dr, ra, rb);
                    }
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_SUB_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                        vex_a64_sub_imm(b, dr, ra, (u32) st.constVal[bOp]);
                    } else {
                        u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                        vex_a64_sub_reg(b, dr, ra, rb);
                    }
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_MUL_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_mul(b, dr, ra, rb);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_DIV_VAL:
            case VEX_OP_MOD_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                    if ((fl & VEX_CIFLAG_PROVED_DIV) == 0u) {
                        u32 okBr = vex_a64_pos(b);
                        vex_a64_cbnz(b, rb, 0);
                        vex_m_emit_bl_stub(mc, b, 10u);
                        vex_a64_patch_cbz(b, okBr, vex_a64_pos(b));
                    }
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    if (op == VEX_OP_DIV_VAL) {
                        if (st.kinds[dst] == 1u) {
                            vex_a64_udiv(b, dr, ra, rb);
                        } else {
                            vex_a64_sdiv(b, dr, ra, rb);
                        }
                    } else {
                        if (st.kinds[dst] == 1u) {
                            vex_a64_udiv(b, 16u, ra, rb);
                        } else {
                            vex_a64_sdiv(b, 16u, ra, rb);
                        }
                        vex_a64_msub(b, dr, 16u, rb, ra);
                    }
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_BAND_VAL:
            case VEX_OP_BOR_VAL:
            case VEX_OP_BXOR_VAL:
            case VEX_OP_SHL_VAL:
            case VEX_OP_SHR_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    if (op == VEX_OP_SHL_VAL && st.isConst[bOp] && st.constVal[bOp] < 64u) {
                        vex_a64_lsl_imm(b, dr, ra, (u32) st.constVal[bOp]);
                    } else if (op == VEX_OP_SHR_VAL && st.kinds[dst] == 1u &&
                               st.isConst[bOp] && st.constVal[bOp] < 64u) {
                        vex_a64_lsr_imm(b, dr, ra, (u32) st.constVal[bOp]);
                    } else {
                        u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                        if (op == VEX_OP_BAND_VAL) {
                            vex_a64_and_reg(b, dr, ra, rb);
                        } else if (op == VEX_OP_BOR_VAL) {
                            vex_a64_orr_reg(b, dr, ra, rb);
                        } else if (op == VEX_OP_BXOR_VAL) {
                            vex_a64_eor_reg(b, dr, ra, rb);
                        } else if (op == VEX_OP_SHL_VAL) {
                            vex_a64_lslv(b, dr, ra, rb);
                        } else if (st.kinds[dst] == 1u) {
                            vex_a64_lsrv(b, dr, ra, rb);
                        } else {
                            vex_a64_asrv(b, dr, ra, rb);
                        }
                    }
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_NEG_VAL:
                if (dst < rc && a < rc) {
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_neg(b, dr, ra);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_NOT_VAL:
                if (dst < rc && a < rc) {
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_cmp_imm(b, ra, 0u);
                    vex_a64_cset(b, dr, VEX_A64_EQ);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_BNOT_VAL:
                if (dst < rc && a < rc) {
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_mvn_reg(b, dr, ra);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_CMP_EQ_VAL:
            case VEX_OP_CMP_NEQ_VAL:
            case VEX_OP_CMP_LT_VAL:
            case VEX_OP_CMP_LTE_VAL:
            case VEX_OP_CMP_GT_VAL:
            case VEX_OP_CMP_GTE_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    if ((op == VEX_OP_CMP_EQ_VAL || op == VEX_OP_CMP_NEQ_VAL) && st.kinds[a] == 2u) {
                        vex_m_load_vreg_into(b, &st, a, 0u);
                        vex_m_load_vreg_into(b, &st, bOp, 1u);
                        vex_m_emit_bl_stub(mc, b, 1u);
                        if (op == VEX_OP_CMP_NEQ_VAL) {
                            vex_a64_cmp_imm(b, 0u, 0u);
                            vex_a64_cset(b, 0u, VEX_A64_EQ);
                        }
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    } else {
                        bool isU = (st.kinds[a] == 1u || st.kinds[bOp] == 1u);
                        u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                        if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                            vex_a64_cmp_imm(b, ra, (u32) st.constVal[bOp]);
                        } else {
                            u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                            vex_a64_cmp_reg(b, ra, rb);
                        }
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_cset(b, dr, vex_m_cmp_cond(op, isU));
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_AND_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_cmp_imm(b, ra, 0u);
                    vex_a64_cset(b, 9u, VEX_A64_NE);
                    vex_a64_cmp_imm(b, rb, 0u);
                    vex_a64_cset(b, 10u, VEX_A64_NE);
                    vex_a64_and_reg(b, dr, 9u, 10u);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_OR_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_orr_reg(b, 9u, ra, rb);
                    vex_a64_cmp_imm(b, 9u, 0u);
                    vex_a64_cset(b, dr, VEX_A64_NE);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_CAST_VAL:
                if (dst < rc && a < rc && !st.isDeadConst[dst]) {
                    string dt = (*m).regTypes ? vex_m_name(unit, (*m).regTypes[dst].typeIdx) : "i64";
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    if (vex_str_eq(dt, "i8")) {
                        vex_a64_sxtb(b, dr, ra);
                    } else if (vex_str_eq(dt, "i16")) {
                        vex_a64_sxth(b, dr, ra);
                    } else if (vex_str_eq(dt, "i32")) {
                        vex_a64_sxtw(b, dr, ra);
                    } else if (vex_str_eq(dt, "u8") || vex_str_eq(dt, "utf8")) {
                        vex_a64_uxtb(b, dr, ra);
                    } else if (vex_str_eq(dt, "u16")) {
                        vex_a64_uxth(b, dr, ra);
                    } else if (vex_str_eq(dt, "u32")) {
                        vex_a64_uxtw(b, dr, ra);
                    } else if (vex_str_eq(dt, "bool")) {
                        vex_a64_cmp_imm(b, ra, 0u);
                        vex_a64_cset(b, dr, VEX_A64_NE);
                    } else {
                        vex_a64_mov_reg(b, dr, ra);
                    }
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_ALLOC_SLICE_VAL:
                if (dst < rc && bOp < rc) {
                    if (st.stackSlice[dst]) {
                        u32 sOff = st.stackSliceOff[dst];
                        if (sOff <= 4095u) {
                            vex_a64_add_imm(b, 16u, 31u, sOff);
                        } else {
                            vex_a64_mov_imm64(b, 16u, (u64) sOff);
                            vex_a64_add_reg(b, 16u, 31u, 16u);
                        }
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 16u);
                        vex_m_load_vreg_into(b, &st, bOp, 9u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], 9u);
                        vex_a64_mov_imm64(b, 17u, (u64) st.stackSliceBytes[dst]);
                        u32 zeroLoopPos = vex_a64_pos(b);
                        vex_a64_stp_off(b, 31u, 31u, 16u, 0);
                        vex_a64_stp_off(b, 31u, 31u, 16u, 16);
                        vex_a64_add_imm(b, 16u, 16u, 32u);
                        vex_a64_sub_imm(b, 17u, 17u, 32u);
                        i32 backOff = (i32) zeroLoopPos - (i32) vex_a64_pos(b);
                        vex_a64_cbnz(b, 17u, backOff);
                    } else {
                        bytes esz = vex_vm_elem_size_for_reg(unit, m, dst, c);
                        vex_m_load_vreg_into(b, &st, bOp, 0u);
                        vex_a64_mov_imm64(b, 1u, (u64) esz);
                        vex_a64_mul(b, 0u, 0u, 1u);
                        vex_m_emit_bl_stub(mc, b, 2u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                        vex_m_load_vreg_into(b, &st, bOp, 9u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], 9u);
                    }
                }
                break;

            case VEX_OP_ALLOC_OBJ_VAL:
                if (dst < rc) {
                    u64 sz = imm > 0u ? imm : (u64) (*unit).structSize;
                    if (sz == 0u) {
                        sz = 8u;
                    }
                    vex_a64_mov_imm64(b, 0u, sz);
                    vex_m_emit_bl_stub(mc, b, 2u);
                    vex_a64_movz(b, 9u, 1u, 0u);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], 9u);
                    vex_m_store_sv(b, &st, st.vregToSvHi[dst], 0u);
                }
                break;

            case VEX_OP_DECONSTRUCT_VAL:
                if (a < rc) {
                    if (bOp == VEX_DECON_SLICE) {
                        if (!st.stackSlice[a]) {
                            u32 ptrR = vex_m_load_sv(b, &st, st.vregToSvLo[a], 0u);
                            vex_a64_mov_reg(b, 0u, ptrR);
                            vex_m_emit_bl_stub(mc, b, 3u);
                        }
                        vex_a64_movz(b, 9u, 0u, 0u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[a], 9u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[a], 9u);
                    } else if (bOp == VEX_DECON_OBJ) {
                        u32 ptrR = vex_m_load_sv(b, &st, st.vregToSvHi[a], 0u);
                        vex_a64_mov_reg(b, 0u, ptrR);
                        vex_m_emit_bl_stub(mc, b, 3u);
                        vex_a64_movz(b, 9u, 0u, 0u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[a], 9u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[a], 9u);
                    }
                }
                break;

            case VEX_OP_INDEX_GET_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    bool isSl = (*m).regTypes && ((*m).regTypes[a].flags & VEX_CREG_SLICE) != 0u;
                    bool isStr = !isSl && st.kinds[a] == 2u;
                    if (isStr) {
                        u32 base = vex_m_load_vreg(b, &st, a, 9u);
                        u32 idxR = vex_m_load_vreg(b, &st, bOp, 10u);
                        if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
                            vex_m_load_vreg_into(b, &st, a, 0u);
                            vex_m_emit_bl_stub(mc, b, 0u);
                            u32 idxChk = vex_m_load_vreg(b, &st, bOp, 10u);
                            vex_a64_cmp_reg(b, idxChk, 0u);
                            u32 okBr = vex_a64_pos(b);
                            vex_a64_b_cond(b, VEX_A64_LO, 0);
                            vex_m_emit_bl_stub(mc, b, 10u);
                            vex_a64_patch_bcond(b, okBr, vex_a64_pos(b));
                            base = vex_m_load_vreg(b, &st, a, 9u);
                            idxR = vex_m_load_vreg(b, &st, bOp, 10u);
                        }
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_ldrb_reg(b, dr, base, idxR);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    } else {
                        bytes esz = vex_vm_elem_size_for_reg(unit, m, a, c);
                        u32 base = vex_m_load_sv(b, &st, st.vregToSvLo[a], 9u);
                        u32 idxR = vex_m_load_vreg(b, &st, bOp, 10u);
                        if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
                            u32 lenR = vex_m_load_sv(b, &st, st.vregToSvHi[a], 16u);
                            vex_a64_cmp_reg(b, idxR, lenR);
                            u32 okBr = vex_a64_pos(b);
                            vex_a64_b_cond(b, VEX_A64_LO, 0);
                            vex_m_emit_bl_stub(mc, b, 10u);
                            vex_a64_patch_bcond(b, okBr, vex_a64_pos(b));
                        }
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                        if (esz == 1u) {
                            vex_a64_ldrb_reg(b, dr, base, idxR);
                        } else if (esz == 2u) {
                            vex_a64_ldrh_reg_lsl1(b, dr, base, idxR);
                        } else if (esz == 4u) {
                            if (st.kinds[dst] == 1u) {
                                vex_a64_ldr_w_reg_lsl2(b, dr, base, idxR);
                            } else {
                                vex_a64_ldrsw_reg_lsl2(b, dr, base, idxR);
                            }
                        } else {
                            vex_a64_ldr_x_reg_lsl3(b, dr, base, idxR);
                        }
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_INDEX_SET_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    bytes esz = vex_vm_elem_size_for_reg(unit, m, dst, c);
                    u32 base = vex_m_load_sv(b, &st, st.vregToSvLo[dst], 9u);
                    u32 idxR = vex_m_load_vreg(b, &st, a, 10u);
                    if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
                        u32 lenR = vex_m_load_sv(b, &st, st.vregToSvHi[dst], 16u);
                        vex_a64_cmp_reg(b, idxR, lenR);
                        u32 okBr = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_LO, 0);
                        vex_m_emit_bl_stub(mc, b, 10u);
                        vex_a64_patch_bcond(b, okBr, vex_a64_pos(b));
                    }
                    u32 valR = vex_m_load_vreg(b, &st, bOp, 16u);
                    if (esz == 1u) {
                        vex_a64_strb_reg(b, valR, base, idxR);
                    } else if (esz == 2u) {
                        vex_a64_strh_reg_lsl1(b, valR, base, idxR);
                    } else if (esz == 4u) {
                        vex_a64_str_w_reg_lsl2(b, valR, base, idxR);
                    } else {
                        vex_a64_str_x_reg_lsl3(b, valR, base, idxR);
                    }
                }
                break;

            case VEX_OP_SLICE_LEN_VAL:
                if (dst < rc && a < rc) {
                    bool isSl = (*m).regTypes && ((*m).regTypes[a].flags & VEX_CREG_SLICE) != 0u;
                    if (!isSl && st.kinds[a] == 2u) {
                        vex_m_load_vreg_into(b, &st, a, 0u);
                        vex_m_emit_bl_stub(mc, b, 0u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    } else {
                        u32 lenR = vex_m_load_sv(b, &st, st.vregToSvHi[a], 9u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], lenR);
                    }
                }
                break;

            case VEX_OP_GET_FIELD_VAL:
                if (dst < rc && a < rc) {
                    u32 offset = (u32) imm;
                    u32 fsz = c > 0u ? (u32) c : 8u;
                    u32 mo = 0u;
                    u32 ms = 0u;
                    if (imm == 0u && vex_vm_find_field_meta(unit, bOp, &mo, &ms)) {
                        offset = mo;
                        fsz = ms;
                    }
                    u32 base = vex_m_load_sv(b, &st, st.vregToSvHi[a], 9u);
                    if (offset > 0u) {
                        vex_a64_mov_imm64(b, 16u, (u64) offset);
                        vex_a64_add_reg(b, 16u, base, 16u);
                        base = 16u;
                    }
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    if (fsz == 1u) {
                        vex_a64_ldrb(b, dr, base, 0u);
                    } else if (fsz == 2u) {
                        vex_a64_ldrh(b, dr, base, 0u);
                    } else if (fsz == 4u) {
                        vex_a64_ldr_w(b, dr, base, 0u);
                    } else {
                        vex_a64_ldr_x(b, dr, base, 0u);
                    }
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_SET_FIELD_VAL:
                if (dst < rc && bOp < rc) {
                    u32 offset = (u32) imm;
                    u32 fsz = (c > 0u && c <= 64u) ? (u32) c : 8u;
                    u32 mo = 0u;
                    u32 ms = 0u;
                    if (imm == 0u && vex_vm_find_field_meta(unit, a, &mo, &ms)) {
                        offset = mo;
                        fsz = ms;
                    }
                    u32 base = vex_m_load_sv(b, &st, st.vregToSvHi[dst], 10u);
                    if (offset > 0u) {
                        vex_a64_mov_imm64(b, 16u, (u64) offset);
                        vex_a64_add_reg(b, 16u, base, 16u);
                        base = 16u;
                    }
                    u32 valR = vex_m_load_vreg(b, &st, bOp, 9u);
                    if (fsz == 1u) {
                        vex_a64_strb(b, valR, base, 0u);
                    } else if (fsz == 2u) {
                        vex_a64_strh(b, valR, base, 0u);
                    } else if (fsz == 4u) {
                        vex_a64_str_w(b, valR, base, 0u);
                    } else {
                        vex_a64_str_x(b, valR, base, 0u);
                    }
                }
                break;

            case VEX_OP_GET_MODVAR_VAL:
                if (dst < rc && (u32) a < (*unit).modVarCount) {
                    u32 dataOff = 16u + ((*mc).unitModVarBase[unitIdx] + (u32) a) * 8u;
                    vex_m_emit_adrp_data(mc, b, 16u, dataOff);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_ldr_x(b, dr, 16u, 0u);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_SET_MODVAR_VAL:
                if ((u32) dst < (*unit).modVarCount && a < rc) {
                    u32 dataOff = 16u + ((*mc).unitModVarBase[unitIdx] + (u32) dst) * 8u;
                    vex_m_emit_adrp_data(mc, b, 16u, dataOff);
                    u32 valR = vex_m_load_vreg(b, &st, a, 9u);
                    vex_a64_str_x(b, valR, 16u, 0u);
                }
                break;

            case VEX_OP_ARG_VAL:
                if (dst < VEX_MACHO_MAX_ARGS && a < rc && st.hasAnyCall) {
                    u32 slotOff = st.argSlotsOff + (u32) dst * 8u;
                    u32 valR = vex_m_load_vreg(b, &st, a, 9u);
                    vex_a64_str_x_off(b, valR, 31u, slotOff, 17u);
                    callArgRegs[dst] = a;
                    if ((u32) (dst + 1u) > callArgCount) {
                        callArgCount = (u32) (dst + 1u);
                    }
                }
                break;

            case VEX_OP_CALL_LOCAL_VAL:
            case VEX_OP_CALL_CLASS_VAL: {
                bool isCls = (op == VEX_OP_CALL_CLASS_VAL);
                string clsN = isCls ? vex_m_name(unit, a) : nullptr;
                string fnN = vex_m_name(unit, isCls ? bOp : a);
                u32 nArgs = isCls ? (u32) d : (u32) c;
                if (nArgs > callArgCount) {
                    nArgs = callArgCount;
                }
                u32 tgt = vex_m_find_method(mc, unit, clsN, fnN);
                if (tgt == 0xFFFFFFFFu) {
                    fprintf(stderr, "error: [vex-macho]: unresolved call '%s'\n", fnN);
                    (*mc).failed = true;
                    return false;
                }
                for (u32 ai = 0u; ai < nArgs && ai < 8u; ai++) {
                    vex_a64_ldr_x_off(b, ai, 31u, st.argSlotsOff + ai * 8u, 17u);
                }
                vex_m_emit_bl_method(mc, b, tgt);
                if (dst < rc) {
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                }
                callArgCount = 0u;
                break;
            }

            case VEX_OP_CALL_BUILTIN_VAL: {
                u32 nArgs = d <= callArgCount ? (u32) d : callArgCount;
                string objN = vex_m_name(unit, a);
                string mN = vex_m_name(unit, bOp);
                if (vex_str_eq(objN, "System") &&
                    (vex_str_eq(mN, "nanoTime") || vex_str_eq(mN, "timeNanos") || vex_str_eq(mN, "nanos"))) {
                    vex_m_emit_bl_stub(mc, b, 4u);
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_str_eq(objN, "Console") &&
                           (vex_str_eq(mN, "print") || vex_str_eq(mN, "println") || vex_str_eq(mN, "write"))) {
                    for (u32 ai = 0u; ai < nArgs; ai++) {
                        u32 ar = callArgRegs[ai];
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + ai * 8u, 17u);
                        u8 ak = (ar < rc) ? st.kinds[ar] : 0u;
                        string at = (ar < rc && (*m).regTypes) ? vex_m_name(unit, (*m).regTypes[ar].typeIdx) : "";
                        if (ak == 2u) {
                            vex_m_emit_bl_stub(mc, b, 5u);
                        } else if (vex_str_eq(at, "bool")) {
                            vex_m_emit_bl_stub(mc, b, 8u);
                        } else if (ak == 1u) {
                            vex_m_emit_bl_stub(mc, b, 6u);
                        } else {
                            vex_m_emit_bl_stub(mc, b, 7u);
                        }
                    }
                    if (!vex_str_eq(mN, "write")) {
                        vex_m_emit_bl_stub(mc, b, 9u);
                    }
                } else if (vex_str_eq(objN, "String") && vex_str_eq(mN, "equals") && nArgs >= 2u) {
                    vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                    vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 8u, 17u);
                    vex_m_emit_bl_stub(mc, b, 1u);
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_str_eq(objN, "String") && (vex_str_eq(mN, "len") || vex_str_eq(mN, "length")) && nArgs >= 1u) {
                    vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                    vex_m_emit_bl_stub(mc, b, 0u);
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else {
                    fprintf(stderr, "error: [vex-macho]: builtin '%s.%s' requires full runtime; run with vexrun\n", objN, mN);
                    (*mc).failed = true;
                    return false;
                }
                callArgCount = 0u;
                break;
            }

            case VEX_OP_JMP_VAL:
                if (dst < (*m).labelCount) {
                    u32 idx = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_m_add_patch(&st, idx, dst, 0u, 0u, 0u);
                }
                break;

            case VEX_OP_BR_IF_FALSE_VAL:
                if (dst < (*m).labelCount && a < rc) {
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 idx = vex_a64_pos(b);
                    vex_a64_cbz(b, ra, 0);
                    vex_m_add_patch(&st, idx, dst, 2u, 0u, (u8) ra);
                }
                break;

            case VEX_OP_RET_VAL:
                if (a < rc) {
                    vex_m_load_vreg_into(b, &st, a, 0u);
                } else {
                    vex_a64_movz(b, 0u, 0u, 0u);
                }
                {
                    u32 idx = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_m_add_patch(&st, idx, st.epilogueLabel, 0u, 0u, 0u);
                }
                break;

            case VEX_OP_RET_VOID_VAL:
                vex_a64_movz(b, 0u, 0u, 0u);
                {
                    u32 idx = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_m_add_patch(&st, idx, st.epilogueLabel, 0u, 0u, 0u);
                }
                break;

            case VEX_OP_TRAP_VAL:
                vex_m_emit_bl_stub(mc, b, 10u);
                break;

            default:
                fprintf(stderr, "error: [vex-macho]: unsupported opcode 0x%02x in standalone Mach-O emitter\n", (u32) op);
                (*mc).failed = true;
                return false;
        }
    }

    st.labelOffs[st.epilogueLabel] = vex_a64_pos(b);
    off = 16u;
    for (u32 i = 0u; i < st.savedGprCount; i = i + 2u) {
        u32 r1 = st.savedGprList[i];
        u32 r2 = (i + 1u < st.savedGprCount) ? st.savedGprList[i + 1u] : 31u;
        vex_a64_ldp_off(b, r1, r2, 31u, (i32) off);
        off = off + 16u;
    }
    vex_a64_ldp_off(b, 29u, 30u, 31u, 0);
    vex_a64_add_sp(b, st.frameBytes, 16u);
    vex_a64_ret(b);

    for (u32 pi = 0u; pi < st.patchCount; pi++) {
        VexArm64Patch *p = &st.patches[pi];
        u32 tgt = st.labelOffs[(*p).targetId];
        if ((*p).kind == 0u) {
            vex_a64_patch_b(b, (*p).instrIdx, tgt);
        } else if ((*p).kind == 1u) {
            vex_a64_patch_bcond(b, (*p).instrIdx, tgt);
        } else if ((*p).kind == 2u) {
            vex_a64_patch_cbz(b, (*p).instrIdx, tgt);
        }
    }

    free(st.kinds);
    free(st.defCount);
    free(st.isConst);
    free(st.constVal);
    free(st.isDeadConst);
    free(st.vregToSvLo);
    free(st.vregToSvHi);
    free(st.stackSlice);
    free(st.stackSliceOff);
    free(st.stackSliceBytes);
    free(st.svs);
    free(st.labelRefs);
    free(st.labelOffs);
    free(st.patches);
    free(optInstrs);
    free(optLabelPcs);
    return true;
}

static u32 vex_m_stub_off(const VexMachoStubs *s, u32 id)
{
    switch (id) {
        case 0u: return (*s).strlenOff;
        case 1u: return (*s).streqOff;
        case 2u: return (*s).allocOff;
        case 3u: return (*s).freeOff;
        case 4u: return (*s).nanosOff;
        case 5u: return (*s).writeCstrOff;
        case 6u: return (*s).writeU64Off;
        case 7u: return (*s).writeI64Off;
        case 8u: return (*s).writeBoolOff;
        case 9u: return (*s).writeNlOff;
        default: return (*s).trapOff;
    }
}

static fn vex_m_write_seg64(u8 *p, string name, u64 vmaddr, u64 vmsize, u64 fileoff, u64 filesize,
                            u32 maxprot, u32 initprot, u32 nsects, u32 cmdsize)
{
    memset(p, 0, cmdsize);
    vex_wr_u32_le(p + 0, 0x19u);
    vex_wr_u32_le(p + 4, cmdsize);
    memcpy(p + 8, name, strlen(name));
    vex_wr_u64_le(p + 24, vmaddr);
    vex_wr_u64_le(p + 32, vmsize);
    vex_wr_u64_le(p + 40, fileoff);
    vex_wr_u64_le(p + 48, filesize);
    vex_wr_u32_le(p + 56, maxprot);
    vex_wr_u32_le(p + 60, initprot);
    vex_wr_u32_le(p + 64, nsects);
}

static fn vex_m_write_sect64(u8 *p, string sect, string seg, u64 addr, u64 size, u32 offset,
                             u32 align, u32 flags)
{
    memset(p, 0, 80);
    memcpy(p + 0, sect, strlen(sect));
    memcpy(p + 16, seg, strlen(seg));
    vex_wr_u64_le(p + 32, addr);
    vex_wr_u64_le(p + 40, size);
    vex_wr_u32_le(p + 48, offset);
    vex_wr_u32_le(p + 52, align);
    vex_wr_u32_le(p + 64, flags);
}

bool vex_macho_emit_vexc_file_ex(const char *vexcPath, const char *outPath,
                                 bool untrusted,
                                 const char *const *extraVexcPaths, uint32_t extraCount,
                                 const char *const *searchDirs, uint32_t searchDirCount)
{
    if (!vexcPath || !outPath) {
        return false;
    }
    vex_runtime_init();
    VexArena *arena = vex_arena_create((bytes) 32u * 1024u * 1024u, 4096u);
    if (!arena) {
        vex_runtime_shutdown();
        return false;
    }
    VexJitContext *loader = vex_jit_create(arena);
    VexVmUnit *mainUnit = nullptr;
    bool loaded = loader && vex_jit_load_unit_file(loader, arena, vexcPath,
                                                   (const string *) searchDirs, (u32) searchDirCount, &mainUnit);
    for (u32 i = 0u; loaded && i < (u32) extraCount; i++) {
        if (extraVexcPaths && extraVexcPaths[i]) {
            VexVmUnit *eu = nullptr;
            if (!vex_jit_load_unit_file(loader, arena, extraVexcPaths[i],
                                        (const string *) searchDirs, (u32) searchDirCount, &eu)) {
                loaded = false;
            }
        }
    }
    if (!loaded || !mainUnit) {
        fprintf(stderr, "error: [vex-macho]: failed to load '%s'\n", vexcPath);
        vex_jit_destroy(loader);
        vex_arena_destroy(arena);
        vex_runtime_shutdown();
        return false;
    }
    if (untrusted) {
        for (u32 ui = 0u; ui < (*loader).unitCount; ui++) {
            vex_vm_strip_proof_flags((*loader).units[ui]);
        }
    }

    VexMachoCtx mc;
    memset(&mc, 0, sizeof(mc));
    mc.units = (*loader).units;
    mc.unitCount = (*loader).unitCount;
    mc.unitModVarBase = (u32 *) calloc(mc.unitCount + 1u, sizeof(u32));
    u32 totalMv = 0u;
    u32 totalM = 0u;
    for (u32 ui = 0u; ui < mc.unitCount; ui++) {
        mc.unitModVarBase[ui] = totalMv;
        totalMv = totalMv + (*mc.units[ui]).modVarCount;
        totalM = totalM + (*mc.units[ui]).methodCount;
    }
    mc.mUnits = (const VexVmUnit **) calloc(totalM + 1u, sizeof(VexVmUnit *));
    mc.methods = (const VexVmMethod **) calloc(totalM + 1u, sizeof(VexVmMethod *));
    mc.methodOffs = (u32 *) calloc(totalM + 1u, sizeof(u32));
    mc.methodCount = totalM;

    u32 g = 0u;
    for (u32 ui = 0u; ui < mc.unitCount; ui++) {
        const VexVmUnit *u = mc.units[ui];
        for (u32 mi = 0u; mi < (*u).methodCount; mi++) {
            mc.mUnits[g] = u;
            mc.methods[g] = &(*u).methods[mi];
            g = g + 1u;
        }
    }

    u32 mainIdx = vex_m_find_method(&mc, mainUnit, nullptr, "main");
    if (mainIdx == 0xFFFFFFFFu) {
        fprintf(stderr, "error: [vex-macho]: no 'main' method found in '%s'\n", vexcPath);
        free(mc.unitModVarBase);
        free(mc.mUnits);
        free(mc.methods);
        free(mc.methodOffs);
        vex_jit_destroy(loader);
        vex_arena_destroy(arena);
        vex_runtime_shutdown();
        return false;
    }

    mc.trapStrIdx = vex_m_intern_str(&mc, "vex trap\n");
    mc.trueStrIdx = vex_m_intern_str(&mc, "true");
    mc.falseStrIdx = vex_m_intern_str(&mc, "false");
    mc.nlStrIdx = vex_m_intern_str(&mc, "\n");

    VexArm64Buf buf;
    vex_a64_buf_init(&buf);

    mc.stubs.entryOff = vex_a64_pos(&buf);
    vex_a64_stp_pre(&buf, 29u, 30u, 31u, -16);
    vex_a64_mov_sp(&buf, 29u, 31u);
    vex_m_emit_adrp_data(&mc, &buf, 9u, 0u);
    vex_m_emit_adrp_bss(&mc, &buf, 10u, 0u);
    vex_a64_mov_imm64(&buf, 11u, VEX_MACHO_ARENA_BSS_SIZE);
    vex_a64_add_reg(&buf, 11u, 10u, 11u);
    vex_a64_stp_off(&buf, 10u, 11u, 9u, 0);
    vex_m_emit_bl_method(&mc, &buf, mainIdx);
    vex_a64_ldp_post(&buf, 29u, 30u, 31u, 16);
    vex_a64_ret(&buf);

    vex_m_emit_stubs(&mc, &buf);

    bool ok = true;
    for (u32 mi = 0u; ok && mi < mc.methodCount; mi++) {
        if (!vex_m_compile_method(&mc, &buf, mi)) {
            ok = false;
        }
    }

    if (!ok || mc.failed || buf.oom) {
        vex_a64_buf_free(&buf);
        free(mc.strs);
        free(mc.adrps);
        free(mc.bls);
        free(mc.unitModVarBase);
        free(mc.mUnits);
        free(mc.methods);
        free(mc.methodOffs);
        vex_jit_destroy(loader);
        vex_arena_destroy(arena);
        vex_runtime_shutdown();
        return false;
    }

    for (u32 pi = 0u; pi < mc.blCount; pi++) {
        u32 idx = mc.bls[pi].instrIdx;
        u32 tgt = (mc.bls[pi].targetKind == 0u)
                      ? vex_m_stub_off(&mc.stubs, mc.bls[pi].targetIdx)
                      : mc.methodOffs[mc.bls[pi].targetIdx];
        vex_a64_patch_bl(&buf, idx, tgt);
    }

    u32 nCmds = 15u;
    u32 cmdPageZero = 72u;
    u32 cmdText = 72u + 80u * 2u;
    u32 cmdData = 72u + 80u * 2u;
    u32 cmdLinkedit = 72u;
    u32 cmdFixups = 16u;
    u32 cmdExports = 16u;
    u32 cmdSymtab = 24u;
    u32 cmdDysymtab = 80u;
    u32 cmdDylinker = 32u;
    u32 cmdUuid = 24u;
    u32 cmdBuild = 24u;
    u32 cmdSrcVer = 16u;
    u32 cmdMain = 24u;
    u32 cmdDylib = 56u;
    u32 cmdSig = 16u;
    u32 sizeOfCmds = cmdPageZero + cmdText + cmdData + cmdLinkedit + cmdFixups + cmdExports +
                     cmdSymtab + cmdDysymtab + cmdDylinker + cmdUuid + cmdBuild + cmdSrcVer +
                     cmdMain + cmdDylib + cmdSig;

    u32 codeStartOff = (u32) vex_m_align_up(32u + sizeOfCmds, 16u);
    u32 codeBytes = buf.len * 4u;
    u32 cstrStartOff = codeStartOff + codeBytes;
    u32 textEndOff = cstrStartOff + mc.strBytes;
    u32 textFileSize = (u32) vex_m_align_up(textEndOff, VEX_MACHO_PAGE_SIZE);

    u64 dataVmAddr = VEX_MACHO_TEXT_VMADDR + textFileSize;
    u32 dataFileOff = textFileSize;
    u32 dataFileSize = (u32) VEX_MACHO_PAGE_SIZE;
    u64 bssVmAddr = dataVmAddr + dataFileSize;
    u64 dataVmSize = (u64) dataFileSize + VEX_MACHO_ARENA_BSS_SIZE;

    for (u32 ai = 0u; ai < mc.adrpCount; ai++) {
        VexMachoAdrpFix *af = &mc.adrps[ai];
        u64 instrVm = VEX_MACHO_TEXT_VMADDR + codeStartOff + (u64) (*af).instrIdx * 4u;
        u64 targetVm = 0u;
        if ((*af).targetKind == 0u) {
            targetVm = VEX_MACHO_TEXT_VMADDR + cstrStartOff + (*af).targetOff;
        } else if ((*af).targetKind == 1u) {
            targetVm = dataVmAddr + (*af).targetOff;
        } else {
            targetVm = bssVmAddr + (*af).targetOff;
        }
        vex_a64_patch_adrp_add(&buf, (*af).instrIdx, (*af).rd, instrVm, targetVm);
    }

    const char *slash = strrchr(outPath, '/');
    string ident = slash ? (slash + 1) : outPath;
    u32 identLen = (u32) strlen(ident);

    u32 linkeditFileOff = dataFileOff + dataFileSize;
    u32 fixupsSize = 32u;
    u32 strtabOff = linkeditFileOff + fixupsSize;
    u32 strtabSize = 8u;
    u32 sigFileOff = (u32) vex_m_align_up(strtabOff + strtabSize, 16u);
    u32 nCodeSlots = (sigFileOff + 4095u) / 4096u;
    u32 cdHdrLen = 88u;
    u32 cdHashOff = cdHdrLen + identLen + 1u;
    u32 cdLen = cdHashOff + nCodeSlots * 32u;
    u32 sigSize = 20u + cdLen;
    u32 linkeditFileSize = (sigFileOff - linkeditFileOff) + sigSize;
    u64 linkeditVmSize = vex_m_align_up(linkeditFileSize, VEX_MACHO_PAGE_SIZE);
    u32 totalFileSize = sigFileOff + sigSize;

    u8 *img = (u8 *) calloc(totalFileSize, 1u);
    if (!img) {
        vex_a64_buf_free(&buf);
        free(mc.strs);
        free(mc.adrps);
        free(mc.bls);
        free(mc.unitModVarBase);
        free(mc.mUnits);
        free(mc.methods);
        free(mc.methodOffs);
        vex_jit_destroy(loader);
        vex_arena_destroy(arena);
        vex_runtime_shutdown();
        return false;
    }

    vex_wr_u32_le(img + 0, 0xFEEDFACFu);
    vex_wr_u32_le(img + 4, 0x0100000Cu);
    vex_wr_u32_le(img + 8, 0u);
    vex_wr_u32_le(img + 12, 2u);
    vex_wr_u32_le(img + 16, nCmds);
    vex_wr_u32_le(img + 20, sizeOfCmds);
    vex_wr_u32_le(img + 24, 0x00200085u);
    vex_wr_u32_le(img + 28, 0u);

    u32 cur = 32u;
    vex_m_write_seg64(img + cur, "__PAGEZERO", 0u, VEX_MACHO_TEXT_VMADDR, 0u, 0u, 0u, 0u, 0u, cmdPageZero);
    cur = cur + cmdPageZero;

    vex_m_write_seg64(img + cur, "__TEXT", VEX_MACHO_TEXT_VMADDR, textFileSize, 0u, textFileSize, 5u, 5u, 2u, cmdText);
    vex_m_write_sect64(img + cur + 72u, "__text", "__TEXT", VEX_MACHO_TEXT_VMADDR + codeStartOff,
                       codeBytes, codeStartOff, 2u, 0x80000400u);
    vex_m_write_sect64(img + cur + 152u, "__cstring", "__TEXT", VEX_MACHO_TEXT_VMADDR + cstrStartOff,
                       mc.strBytes, cstrStartOff, 0u, 0x00000002u);
    cur = cur + cmdText;

    vex_m_write_seg64(img + cur, "__DATA", dataVmAddr, dataVmSize, dataFileOff, dataFileSize, 3u, 3u, 2u, cmdData);
    vex_m_write_sect64(img + cur + 72u, "__data", "__DATA", dataVmAddr, dataFileSize, dataFileOff, 3u, 0u);
    vex_m_write_sect64(img + cur + 152u, "__bss", "__DATA", bssVmAddr, VEX_MACHO_ARENA_BSS_SIZE, 0u, 4u, 1u);
    cur = cur + cmdData;

    vex_m_write_seg64(img + cur, "__LINKEDIT", bssVmAddr + VEX_MACHO_ARENA_BSS_SIZE, linkeditVmSize,
                      linkeditFileOff, linkeditFileSize, 1u, 1u, 0u, cmdLinkedit);
    cur = cur + cmdLinkedit;

    vex_wr_u32_le(img + cur + 0, 0x80000034u);
    vex_wr_u32_le(img + cur + 4, cmdFixups);
    vex_wr_u32_le(img + cur + 8, linkeditFileOff);
    vex_wr_u32_le(img + cur + 12, fixupsSize);
    cur = cur + cmdFixups;

    vex_wr_u32_le(img + cur + 0, 0x80000033u);
    vex_wr_u32_le(img + cur + 4, cmdExports);
    vex_wr_u32_le(img + cur + 8, strtabOff);
    vex_wr_u32_le(img + cur + 12, 0u);
    cur = cur + cmdExports;

    vex_wr_u32_le(img + cur + 0, 0x2u);
    vex_wr_u32_le(img + cur + 4, cmdSymtab);
    vex_wr_u32_le(img + cur + 8, strtabOff);
    vex_wr_u32_le(img + cur + 12, 0u);
    vex_wr_u32_le(img + cur + 16, strtabOff);
    vex_wr_u32_le(img + cur + 20, strtabSize);
    cur = cur + cmdSymtab;

    vex_wr_u32_le(img + cur + 0, 0xBu);
    vex_wr_u32_le(img + cur + 4, cmdDysymtab);
    cur = cur + cmdDysymtab;

    vex_wr_u32_le(img + cur + 0, 0xEu);
    vex_wr_u32_le(img + cur + 4, cmdDylinker);
    vex_wr_u32_le(img + cur + 8, 12u);
    memcpy(img + cur + 12u, "/usr/lib/dyld", 14u);
    cur = cur + cmdDylinker;

    u32 uuidCmdOff = cur;
    vex_wr_u32_le(img + cur + 0, 0x1Bu);
    vex_wr_u32_le(img + cur + 4, cmdUuid);
    cur = cur + cmdUuid;

    vex_wr_u32_le(img + cur + 0, 0x32u);
    vex_wr_u32_le(img + cur + 4, cmdBuild);
    vex_wr_u32_le(img + cur + 8, 1u);
    vex_wr_u32_le(img + cur + 12, 0x000E0000u);
    vex_wr_u32_le(img + cur + 16, 0x000E0000u);
    vex_wr_u32_le(img + cur + 20, 0u);
    cur = cur + cmdBuild;

    vex_wr_u32_le(img + cur + 0, 0x2Au);
    vex_wr_u32_le(img + cur + 4, cmdSrcVer);
    cur = cur + cmdSrcVer;

    vex_wr_u32_le(img + cur + 0, 0x80000028u);
    vex_wr_u32_le(img + cur + 4, cmdMain);
    vex_wr_u64_le(img + cur + 8, (u64) codeStartOff + (u64) mc.stubs.entryOff * 4u);
    vex_wr_u64_le(img + cur + 16, 0u);
    cur = cur + cmdMain;

    vex_wr_u32_le(img + cur + 0, 0xCu);
    vex_wr_u32_le(img + cur + 4, cmdDylib);
    vex_wr_u32_le(img + cur + 8, 24u);
    vex_wr_u32_le(img + cur + 12, 2u);
    vex_wr_u32_le(img + cur + 16, 0x054F2803u);
    vex_wr_u32_le(img + cur + 20, 0x00010000u);
    memcpy(img + cur + 24u, "/usr/lib/libSystem.B.dylib", 27u);
    cur = cur + cmdDylib;

    vex_wr_u32_le(img + cur + 0, 0x1Du);
    vex_wr_u32_le(img + cur + 4, cmdSig);
    vex_wr_u32_le(img + cur + 8, sigFileOff);
    vex_wr_u32_le(img + cur + 12, sigSize);

    memcpy(img + codeStartOff, buf.code, codeBytes);
    for (u32 si = 0u; si < mc.strCount; si++) {
        memcpy(img + cstrStartOff + mc.strs[si].off, mc.strs[si].text, mc.strs[si].len + 1u);
    }

    u8 textHash[32];
    vex_sha256(img + codeStartOff, codeBytes + mc.strBytes, textHash);
    memcpy(img + uuidCmdOff + 8u, textHash, 16u);

    u8 *fx = img + linkeditFileOff;
    vex_wr_u32_le(fx + 0, 0u);
    vex_wr_u32_le(fx + 4, 28u);
    vex_wr_u32_le(fx + 8, 32u);
    vex_wr_u32_le(fx + 12, 32u);
    vex_wr_u32_le(fx + 16, 0u);
    vex_wr_u32_le(fx + 20, 1u);
    vex_wr_u32_le(fx + 24, 0u);
    vex_wr_u32_le(fx + 28, 0u);

    u8 *sig = img + sigFileOff;
    vex_wr_u32_be(sig + 0, 0xFADE0CC0u);
    vex_wr_u32_be(sig + 4, sigSize);
    vex_wr_u32_be(sig + 8, 1u);
    vex_wr_u32_be(sig + 12, 0u);
    vex_wr_u32_be(sig + 16, 20u);

    u8 *cd = sig + 20u;
    vex_wr_u32_be(cd + 0, 0xFADE0C02u);
    vex_wr_u32_be(cd + 4, cdLen);
    vex_wr_u32_be(cd + 8, 0x00020400u);
    vex_wr_u32_be(cd + 12, 0x00020002u);
    vex_wr_u32_be(cd + 16, cdHashOff);
    vex_wr_u32_be(cd + 20, cdHdrLen);
    vex_wr_u32_be(cd + 24, 0u);
    vex_wr_u32_be(cd + 28, nCodeSlots);
    vex_wr_u32_be(cd + 32, sigFileOff);
    cd[36] = 32u;
    cd[37] = 2u;
    cd[38] = 0u;
    cd[39] = 12u;
    vex_wr_u64_be(cd + 64, 0u);
    vex_wr_u64_be(cd + 72, textFileSize);
    vex_wr_u64_be(cd + 80, 1u);
    memcpy(cd + cdHdrLen, ident, identLen + 1u);

    for (u32 slot = 0u; slot < nCodeSlots; slot++) {
        u32 start = slot * 4096u;
        u32 chunk = sigFileOff - start;
        if (chunk > 4096u) {
            chunk = 4096u;
        }
        vex_sha256(img + start, chunk, cd + cdHashOff + slot * 32u);
    }

    FILE *out = fopen(outPath, "wb");
    bool wrote = false;
    if (out) {
        wrote = (fwrite(img, 1u, totalFileSize, out) == (bytes) totalFileSize);
        fclose(out);
    }
#if defined(__APPLE__) || defined(__unix__)
    if (wrote) {
        chmod(outPath, 0755);
    }
#endif

    free(img);
    vex_a64_buf_free(&buf);
    free(mc.strs);
    free(mc.adrps);
    free(mc.bls);
    free(mc.unitModVarBase);
    free(mc.mUnits);
    free(mc.methods);
    free(mc.methodOffs);
    vex_jit_destroy(loader);
    vex_arena_destroy(arena);
    vex_runtime_shutdown();
    return wrote;
}

bool vex_macho_emit_vexc_file(const char *vexcPath, const char *outPath,
                              const char *const *extraVexcPaths, uint32_t extraCount,
                              const char *const *searchDirs, uint32_t searchDirCount)
{
    return vex_macho_emit_vexc_file_ex(vexcPath, outPath, false,
                                       extraVexcPaths, extraCount,
                                       searchDirs, searchDirCount);
}
