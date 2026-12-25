#include "vex_arm64_enc.h"

fn vex_a64_buf_init(VexArm64Buf *b)
{
    (*b).code = nullptr;
    (*b).len = 0u;
    (*b).cap = 0u;
    (*b).oom = false;
}

fn vex_a64_buf_free(VexArm64Buf *b)
{
    if ((*b).code) {
        free((*b).code);
    }
    (*b).code = nullptr;
    (*b).len = 0u;
    (*b).cap = 0u;
    (*b).oom = false;
}

fn vex_a64_emit(VexArm64Buf *b, u32 ins)
{
    if ((*b).oom) {
        return;
    }
    if ((*b).len >= (*b).cap) {
        u32 nextCap = (*b).cap == 0u ? 256u : (*b).cap * 2u;
        if (nextCap <= (*b).cap || (bytes) nextCap > SIZE_MAX / sizeof(u32)) {
            (*b).oom = true;
            return;
        }
        u32 *nextBuf = (u32 *) realloc((*b).code, (bytes) nextCap * sizeof(u32));
        if (!nextBuf) {
            (*b).oom = true;
            return;
        }
        (*b).code = nextBuf;
        (*b).cap = nextCap;
    }
    (*b).code[(*b).len] = ins;
    (*b).len = (*b).len + 1u;
}

u32 vex_a64_pos(const VexArm64Buf *b)
{
    return (*b).len;
}

fn vex_a64_mov_reg(VexArm64Buf *b, u32 rd, u32 rm)
{
    if ((rd & 31u) == (rm & 31u)) {
        return;
    }
    vex_a64_emit(b, 0xAA0003E0u | ((rm & 31u) << 16u) | (rd & 31u));
}

fn vex_a64_mov_sp(VexArm64Buf *b, u32 rd, u32 rn)
{
    vex_a64_emit(b, 0x91000000u | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_movz(VexArm64Buf *b, u32 rd, u16 imm16, u32 hw)
{
    vex_a64_emit(b, 0xD2800000u | ((hw & 3u) << 21u) | ((u32) imm16 << 5u) | (rd & 31u));
}

fn vex_a64_movn(VexArm64Buf *b, u32 rd, u16 imm16, u32 hw)
{
    vex_a64_emit(b, 0x92800000u | ((hw & 3u) << 21u) | ((u32) imm16 << 5u) | (rd & 31u));
}

fn vex_a64_movk(VexArm64Buf *b, u32 rd, u16 imm16, u32 hw)
{
    vex_a64_emit(b, 0xF2800000u | ((hw & 3u) << 21u) | ((u32) imm16 << 5u) | (rd & 31u));
}

fn vex_a64_mov_imm64(VexArm64Buf *b, u32 rd, u64 val)
{
    if (val == 0u) {
        vex_a64_movz(b, rd, 0u, 0u);
        return;
    }
    if ((val >> 16u) == 0xFFFFFFFFFFFFULL) {
        u16 inv = (u16) (~val & 0xFFFFu);
        vex_a64_movn(b, rd, inv, 0u);
        return;
    }
    bool first = true;
    for (u32 hw = 0u; hw < 4u; hw++) {
        u16 part = (u16) ((val >> (hw * 16u)) & 0xFFFFu);
        if (part == 0u) {
            continue;
        }
        if (first) {
            vex_a64_movz(b, rd, part, hw);
            first = false;
        } else {
            vex_a64_movk(b, rd, part, hw);
        }
    }
}

fn vex_a64_add_imm(VexArm64Buf *b, u32 rd, u32 rn, u32 imm12)
{
    vex_a64_emit(b, 0x91000000u | ((imm12 & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_add_imm_lsl12(VexArm64Buf *b, u32 rd, u32 rn, u32 imm12)
{
    vex_a64_emit(b, 0x91400000u | ((imm12 & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_sub_imm(VexArm64Buf *b, u32 rd, u32 rn, u32 imm12)
{
    vex_a64_emit(b, 0xD1000000u | ((imm12 & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_sub_imm_lsl12(VexArm64Buf *b, u32 rd, u32 rn, u32 imm12)
{
    vex_a64_emit(b, 0xD1400000u | ((imm12 & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_cmp_imm(VexArm64Buf *b, u32 rn, u32 imm12)
{
    vex_a64_emit(b, 0xF100001Fu | ((imm12 & 0xFFFu) << 10u) | ((rn & 31u) << 5u));
}

fn vex_a64_add_reg(VexArm64Buf *b, u32 rd, u32 rn, u32 rm)
{
    if ((rd & 31u) == 31u || (rn & 31u) == 31u) {
        vex_a64_emit(b, 0x8B206000u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
        return;
    }
    vex_a64_emit(b, 0x8B000000u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_sub_reg(VexArm64Buf *b, u32 rd, u32 rn, u32 rm)
{
    if ((rd & 31u) == 31u || (rn & 31u) == 31u) {
        vex_a64_emit(b, 0xCB206000u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
        return;
    }
    vex_a64_emit(b, 0xCB000000u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_cmp_reg(VexArm64Buf *b, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0xEB00001Fu | ((rm & 31u) << 16u) | ((rn & 31u) << 5u));
}

fn vex_a64_cmp_reg32(VexArm64Buf *b, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0x6B00001Fu | ((rm & 31u) << 16u) | ((rn & 31u) << 5u));
}

fn vex_a64_neg(VexArm64Buf *b, u32 rd, u32 rm)
{
    vex_a64_emit(b, 0xCB0003E0u | ((rm & 31u) << 16u) | (rd & 31u));
}

fn vex_a64_mul(VexArm64Buf *b, u32 rd, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0x9B007C00u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_add_lsl(VexArm64Buf *b, u32 rd, u32 rn, u32 rm, u32 shift)
{
    vex_a64_emit(b, 0x8B000000u | ((rm & 31u) << 16u) | ((shift & 63u) << 10u) |
                        ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_sub_lsl(VexArm64Buf *b, u32 rd, u32 rn, u32 rm, u32 shift)
{
    vex_a64_emit(b, 0xCB000000u | ((rm & 31u) << 16u) | ((shift & 63u) << 10u) |
                        ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_ubfx_low(VexArm64Buf *b, u32 rd, u32 rn, u32 width)
{
    u32 imms = (width - 1u) & 63u;
    vex_a64_emit(b, 0xD3400000u | (imms << 10u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_madd(VexArm64Buf *b, u32 rd, u32 rn, u32 rm, u32 ra)
{
    vex_a64_emit(b, 0x9B000000u | ((rm & 31u) << 16u) | ((ra & 31u) << 10u) |
                        ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_msub(VexArm64Buf *b, u32 rd, u32 rn, u32 rm, u32 ra)
{
    vex_a64_emit(b, 0x9B008000u | ((rm & 31u) << 16u) | ((ra & 31u) << 10u) |
                        ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_umulh(VexArm64Buf *b, u32 rd, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0x9BC07C00u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_sdiv(VexArm64Buf *b, u32 rd, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0x9AC00C00u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_udiv(VexArm64Buf *b, u32 rd, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0x9AC00800u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_and_reg(VexArm64Buf *b, u32 rd, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0x8A000000u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_orr_reg(VexArm64Buf *b, u32 rd, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0xAA000000u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_eor_reg(VexArm64Buf *b, u32 rd, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0xCA000000u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_orr_lsl(VexArm64Buf *b, u32 rd, u32 rn, u32 rm, u32 shift)
{
    vex_a64_emit(b, 0xAA000000u | ((rm & 31u) << 16u) | ((shift & 63u) << 10u) |
                        ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_orn_reg(VexArm64Buf *b, u32 rd, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0xAA200000u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_mvn_reg(VexArm64Buf *b, u32 rd, u32 rm)
{
    vex_a64_emit(b, 0xAA2003E0u | ((rm & 31u) << 16u) | (rd & 31u));
}

fn vex_a64_lslv(VexArm64Buf *b, u32 rd, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0x9AC02000u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_lsrv(VexArm64Buf *b, u32 rd, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0x9AC02400u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_asrv(VexArm64Buf *b, u32 rd, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0x9AC02800u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_lsl_imm(VexArm64Buf *b, u32 rd, u32 rn, u32 shift)
{
    u32 sh = shift & 63u;
    if (sh == 0u) {
        vex_a64_mov_reg(b, rd, rn);
        return;
    }
    u32 immr = (64u - sh) & 63u;
    u32 imms = 63u - sh;
    vex_a64_emit(b, 0xD3400000u | (immr << 16u) | (imms << 10u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_lsr_imm(VexArm64Buf *b, u32 rd, u32 rn, u32 shift)
{
    u32 sh = shift & 63u;
    if (sh == 0u) {
        vex_a64_mov_reg(b, rd, rn);
        return;
    }
    vex_a64_emit(b, 0xD340FC00u | (sh << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_sxtb(VexArm64Buf *b, u32 rd, u32 rn)
{
    vex_a64_emit(b, 0x93401C00u | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_sxth(VexArm64Buf *b, u32 rd, u32 rn)
{
    vex_a64_emit(b, 0x93403C00u | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_sxtw(VexArm64Buf *b, u32 rd, u32 rn)
{
    vex_a64_emit(b, 0x93407C00u | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_uxtb(VexArm64Buf *b, u32 rd, u32 rn)
{
    vex_a64_emit(b, 0xD3401C00u | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_uxth(VexArm64Buf *b, u32 rd, u32 rn)
{
    vex_a64_emit(b, 0xD3403C00u | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_uxtw(VexArm64Buf *b, u32 rd, u32 rn)
{
    vex_a64_emit(b, 0x2A0003E0u | ((rn & 31u) << 16u) | (rd & 31u));
}

fn vex_a64_cset(VexArm64Buf *b, u32 rd, VexArm64Cond cond)
{
    u32 inv = ((u32) cond ^ 1u) & 0xFu;
    vex_a64_emit(b, 0x9A9F07E0u | (inv << 12u) | (rd & 31u));
}

fn vex_a64_csel(VexArm64Buf *b, u32 rd, u32 rn, u32 rm, VexArm64Cond cond)
{
    vex_a64_emit(b, 0x9A800000u | ((rm & 31u) << 16u) | (((u32) cond & 0xFu) << 12u) |
                        ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_csinc(VexArm64Buf *b, u32 rd, u32 rn, u32 rm, VexArm64Cond cond)
{
    vex_a64_emit(b, 0x9A800400u | ((rm & 31u) << 16u) | (((u32) cond & 0xFu) << 12u) |
                        ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_b(VexArm64Buf *b, i32 imm26Word)
{
    vex_a64_emit(b, 0x14000000u | ((u32) imm26Word & 0x03FFFFFFu));
}

fn vex_a64_bl(VexArm64Buf *b, i32 imm26Word)
{
    vex_a64_emit(b, 0x94000000u | ((u32) imm26Word & 0x03FFFFFFu));
}

fn vex_a64_b_cond(VexArm64Buf *b, VexArm64Cond cond, i32 imm19Word)
{
    vex_a64_emit(b, 0x54000000u | (((u32) imm19Word & 0x7FFFFu) << 5u) | ((u32) cond & 0xFu));
}

fn vex_a64_cbz(VexArm64Buf *b, u32 rt, i32 imm19Word)
{
    vex_a64_emit(b, 0xB4000000u | (((u32) imm19Word & 0x7FFFFu) << 5u) | (rt & 31u));
}

fn vex_a64_cbnz(VexArm64Buf *b, u32 rt, i32 imm19Word)
{
    vex_a64_emit(b, 0xB5000000u | (((u32) imm19Word & 0x7FFFFu) << 5u) | (rt & 31u));
}

fn vex_a64_blr(VexArm64Buf *b, u32 rn)
{
    vex_a64_emit(b, 0xD63F0000u | ((rn & 31u) << 5u));
}

fn vex_a64_br(VexArm64Buf *b, u32 rn)
{
    vex_a64_emit(b, 0xD61F0000u | ((rn & 31u) << 5u));
}

fn vex_a64_ret(VexArm64Buf *b)
{
    vex_a64_emit(b, 0xD65F03C0u);
}

fn vex_a64_nop(VexArm64Buf *b)
{
    vex_a64_emit(b, 0xD503201Fu);
}

fn vex_a64_svc(VexArm64Buf *b, u16 imm16)
{
    vex_a64_emit(b, 0xD4000001u | ((u32) imm16 << 5u));
}

fn vex_a64_mrs_cntvct(VexArm64Buf *b, u32 rd)
{
    vex_a64_emit(b, 0xD53BE040u | (rd & 31u));
}

fn vex_a64_mrs_cntfrq(VexArm64Buf *b, u32 rd)
{
    vex_a64_emit(b, 0xD53BE000u | (rd & 31u));
}

fn vex_a64_adrp(VexArm64Buf *b, u32 rd, i32 imm21)
{
    u32 u = (u32) imm21 & 0x1FFFFFu;
    u32 immlo = u & 3u;
    u32 immhi = (u >> 2u) & 0x7FFFFu;
    vex_a64_emit(b, 0x90000000u | (immlo << 29u) | (immhi << 5u) | (rd & 31u));
}

fn vex_a64_adr(VexArm64Buf *b, u32 rd, i32 imm21)
{
    u32 u = (u32) imm21 & 0x1FFFFFu;
    u32 immlo = u & 3u;
    u32 immhi = (u >> 2u) & 0x7FFFFu;
    vex_a64_emit(b, 0x10000000u | (immlo << 29u) | (immhi << 5u) | (rd & 31u));
}

fn vex_a64_patch_b(VexArm64Buf *b, u32 instrIdx, u32 targetIdx)
{
    if (!(*b).code || instrIdx >= (*b).len) {
        return;
    }
    i32 delta = (i32) targetIdx - (i32) instrIdx;
    (*b).code[instrIdx] = 0x14000000u | ((u32) delta & 0x03FFFFFFu);
}

fn vex_a64_patch_bl(VexArm64Buf *b, u32 instrIdx, u32 targetIdx)
{
    if (!(*b).code || instrIdx >= (*b).len) {
        return;
    }
    i32 delta = (i32) targetIdx - (i32) instrIdx;
    (*b).code[instrIdx] = 0x94000000u | ((u32) delta & 0x03FFFFFFu);
}

fn vex_a64_patch_bcond(VexArm64Buf *b, u32 instrIdx, u32 targetIdx)
{
    if (!(*b).code || instrIdx >= (*b).len) {
        return;
    }
    i32 delta = (i32) targetIdx - (i32) instrIdx;
    u32 cond = (*b).code[instrIdx] & 0xFu;
    (*b).code[instrIdx] = 0x54000000u | (((u32) delta & 0x7FFFFu) << 5u) | cond;
}

fn vex_a64_patch_cbz(VexArm64Buf *b, u32 instrIdx, u32 targetIdx)
{
    if (!(*b).code || instrIdx >= (*b).len) {
        return;
    }
    i32 delta = (i32) targetIdx - (i32) instrIdx;
    u32 base = (*b).code[instrIdx] & 0xFF00001Fu;
    (*b).code[instrIdx] = base | (((u32) delta & 0x7FFFFu) << 5u);
}

fn vex_a64_patch_adrp_add(VexArm64Buf *b, u32 adrpIdx, u32 rd, u64 instrVm, u64 targetVm)
{
    if (!(*b).code || adrpIdx + 1u >= (*b).len) {
        return;
    }
    i64 pageDelta = (i64) (targetVm >> 12u) - (i64) (instrVm >> 12u);
    u32 u = (u32) pageDelta & 0x1FFFFFu;
    u32 immlo = u & 3u;
    u32 immhi = (u >> 2u) & 0x7FFFFu;
    u32 lo12 = (u32) (targetVm & 0xFFFu);
    (*b).code[adrpIdx] = 0x90000000u | (immlo << 29u) | (immhi << 5u) | (rd & 31u);
    (*b).code[adrpIdx + 1u] = 0x91000000u | (lo12 << 10u) | ((rd & 31u) << 5u) | (rd & 31u);
}

fn vex_a64_ldr_x(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0xF9400000u | (((byteOff >> 3u) & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_str_x(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0xF9000000u | (((byteOff >> 3u) & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_str_x_post(VexArm64Buf *b, u32 rt, u32 rn, i32 simm9)
{
    vex_a64_emit(b, 0xF8000400u | (((u32) simm9 & 0x1FFu) << 12u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_ldrb_post(VexArm64Buf *b, u32 rt, u32 rn, i32 simm9)
{
    vex_a64_emit(b, 0x38400400u | (((u32) simm9 & 0x1FFu) << 12u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_subs_imm(VexArm64Buf *b, u32 rd, u32 rn, u32 imm12)
{
    vex_a64_emit(b, 0xF1000000u | ((imm12 & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_ldr_w(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0xB9400000u | (((byteOff >> 2u) & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_ldrsw(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0xB9800000u | (((byteOff >> 2u) & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_str_w(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0xB9000000u | (((byteOff >> 2u) & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_ldrh(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0x79400000u | (((byteOff >> 1u) & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_ldrsh(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0x79800000u | (((byteOff >> 1u) & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_strh(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0x79000000u | (((byteOff >> 1u) & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_ldrb(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0x39400000u | ((byteOff & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_ldrsb(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0x39800000u | ((byteOff & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_strb(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0x39000000u | ((byteOff & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_ldrb_reg(VexArm64Buf *b, u32 rt, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0x38606800u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_strb_reg(VexArm64Buf *b, u32 rt, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0x38206800u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_ldrh_reg_lsl1(VexArm64Buf *b, u32 rt, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0x78607800u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_strh_reg_lsl1(VexArm64Buf *b, u32 rt, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0x78207800u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_ldr_w_reg_lsl2(VexArm64Buf *b, u32 rt, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0xB8607800u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_ldrsw_reg_lsl2(VexArm64Buf *b, u32 rt, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0xB8A07800u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_str_w_reg_lsl2(VexArm64Buf *b, u32 rt, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0xB8207800u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_ldr_x_reg_lsl3(VexArm64Buf *b, u32 rt, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0xF8607800u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_str_x_reg_lsl3(VexArm64Buf *b, u32 rt, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0xF8207800u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rt & 31u));
}

fn vex_a64_stp_pre(VexArm64Buf *b, u32 rt1, u32 rt2, u32 rn, i32 byteOff)
{
    u32 imm7 = (u32) (byteOff >> 3) & 0x7Fu;
    vex_a64_emit(b, 0xA9800000u | (imm7 << 15u) | ((rt2 & 31u) << 10u) |
                        ((rn & 31u) << 5u) | (rt1 & 31u));
}

fn vex_a64_stp_off(VexArm64Buf *b, u32 rt1, u32 rt2, u32 rn, i32 byteOff)
{
    u32 imm7 = (u32) (byteOff >> 3) & 0x7Fu;
    vex_a64_emit(b, 0xA9000000u | (imm7 << 15u) | ((rt2 & 31u) << 10u) |
                        ((rn & 31u) << 5u) | (rt1 & 31u));
}

fn vex_a64_ldp_post(VexArm64Buf *b, u32 rt1, u32 rt2, u32 rn, i32 byteOff)
{
    u32 imm7 = (u32) (byteOff >> 3) & 0x7Fu;
    vex_a64_emit(b, 0xA8C00000u | (imm7 << 15u) | ((rt2 & 31u) << 10u) |
                        ((rn & 31u) << 5u) | (rt1 & 31u));
}

fn vex_a64_ldp_off(VexArm64Buf *b, u32 rt1, u32 rt2, u32 rn, i32 byteOff)
{
    u32 imm7 = (u32) (byteOff >> 3) & 0x7Fu;
    vex_a64_emit(b, 0xA9400000u | (imm7 << 15u) | ((rt2 & 31u) << 10u) |
                        ((rn & 31u) << 5u) | (rt1 & 31u));
}

fn vex_a64_ldr_d(VexArm64Buf *b, u32 dt, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0xFD400000u | (((byteOff >> 3u) & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (dt & 31u));
}

fn vex_a64_str_d(VexArm64Buf *b, u32 dt, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0xFD000000u | (((byteOff >> 3u) & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (dt & 31u));
}

fn vex_a64_ldr_x_off(VexArm64Buf *b, u32 rt, u32 base, u32 byteOff, u32 scratch)
{
    if ((byteOff & 7u) == 0u && byteOff <= 32760u) {
        vex_a64_ldr_x(b, rt, base, byteOff);
        return;
    }
    vex_a64_mov_imm64(b, scratch, (u64) byteOff);
    vex_a64_add_reg(b, scratch, base, scratch);
    vex_a64_ldr_x(b, rt, scratch, 0u);
}

fn vex_a64_str_x_off(VexArm64Buf *b, u32 rt, u32 base, u32 byteOff, u32 scratch)
{
    if ((byteOff & 7u) == 0u && byteOff <= 32760u) {
        vex_a64_str_x(b, rt, base, byteOff);
        return;
    }
    vex_a64_mov_imm64(b, scratch, (u64) byteOff);
    vex_a64_add_reg(b, scratch, base, scratch);
    vex_a64_str_x(b, rt, scratch, 0u);
}

fn vex_a64_ldr_d_off(VexArm64Buf *b, u32 dt, u32 base, u32 byteOff, u32 scratch)
{
    if ((byteOff & 7u) == 0u && byteOff <= 32760u) {
        vex_a64_ldr_d(b, dt, base, byteOff);
        return;
    }
    vex_a64_mov_imm64(b, scratch, (u64) byteOff);
    vex_a64_add_reg(b, scratch, base, scratch);
    vex_a64_ldr_d(b, dt, scratch, 0u);
}

fn vex_a64_str_d_off(VexArm64Buf *b, u32 dt, u32 base, u32 byteOff, u32 scratch)
{
    if ((byteOff & 7u) == 0u && byteOff <= 32760u) {
        vex_a64_str_d(b, dt, base, byteOff);
        return;
    }
    vex_a64_mov_imm64(b, scratch, (u64) byteOff);
    vex_a64_add_reg(b, scratch, base, scratch);
    vex_a64_str_d(b, dt, scratch, 0u);
}

fn vex_a64_sub_sp(VexArm64Buf *b, u32 nBytes, u32 scratch)
{
    if (nBytes == 0u) {
        return;
    }
    if (nBytes <= 4095u) {
        vex_a64_sub_imm(b, 31u, 31u, nBytes);
        return;
    }
    if (nBytes <= 16773120u && (nBytes & 0xFFFu) == 0u) {
        vex_a64_sub_imm_lsl12(b, 31u, 31u, nBytes >> 12u);
        return;
    }
    vex_a64_mov_imm64(b, scratch, (u64) nBytes);
    vex_a64_emit(b, 0xCB2063FFu | ((scratch & 31u) << 16u));
}

fn vex_a64_add_sp(VexArm64Buf *b, u32 nBytes, u32 scratch)
{
    if (nBytes == 0u) {
        return;
    }
    if (nBytes <= 4095u) {
        vex_a64_add_imm(b, 31u, 31u, nBytes);
        return;
    }
    if (nBytes <= 16773120u && (nBytes & 0xFFFu) == 0u) {
        vex_a64_add_imm_lsl12(b, 31u, 31u, nBytes >> 12u);
        return;
    }
    vex_a64_mov_imm64(b, scratch, (u64) nBytes);
    vex_a64_emit(b, 0x8B2063FFu | ((scratch & 31u) << 16u));
}

fn vex_a64_fmov_d_x(VexArm64Buf *b, u32 dd, u32 rn)
{
    vex_a64_emit(b, 0x9E670000u | ((rn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_fmov_x_d(VexArm64Buf *b, u32 rd, u32 dn)
{
    vex_a64_emit(b, 0x9E660000u | ((dn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_fmov_d_d(VexArm64Buf *b, u32 dd, u32 dn)
{
    vex_a64_emit(b, 0x1E604000u | ((dn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_fadd_d(VexArm64Buf *b, u32 dd, u32 dn, u32 dm)
{
    vex_a64_emit(b, 0x1E602800u | ((dm & 31u) << 16u) | ((dn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_fsub_d(VexArm64Buf *b, u32 dd, u32 dn, u32 dm)
{
    vex_a64_emit(b, 0x1E603800u | ((dm & 31u) << 16u) | ((dn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_fmul_d(VexArm64Buf *b, u32 dd, u32 dn, u32 dm)
{
    vex_a64_emit(b, 0x1E600800u | ((dm & 31u) << 16u) | ((dn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_fdiv_d(VexArm64Buf *b, u32 dd, u32 dn, u32 dm)
{
    vex_a64_emit(b, 0x1E601800u | ((dm & 31u) << 16u) | ((dn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_fneg_d(VexArm64Buf *b, u32 dd, u32 dn)
{
    vex_a64_emit(b, 0x1E614000u | ((dn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_fcmp_d(VexArm64Buf *b, u32 dn, u32 dm)
{
    vex_a64_emit(b, 0x1E602000u | ((dm & 31u) << 16u) | ((dn & 31u) << 5u));
}

fn vex_a64_scvtf_d_x(VexArm64Buf *b, u32 dd, u32 rn)
{
    vex_a64_emit(b, 0x9E620000u | ((rn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_ucvtf_d_x(VexArm64Buf *b, u32 dd, u32 rn)
{
    vex_a64_emit(b, 0x9E630000u | ((rn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_fcvtzs_x_d(VexArm64Buf *b, u32 rd, u32 dn)
{
    vex_a64_emit(b, 0x9E780000u | ((dn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_fcvtzu_x_d(VexArm64Buf *b, u32 rd, u32 dn)
{
    vex_a64_emit(b, 0x9E790000u | ((dn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_fcvt_s_d(VexArm64Buf *b, u32 sd, u32 dn)
{
    vex_a64_emit(b, 0x1E624000u | ((dn & 31u) << 5u) | (sd & 31u));
}

fn vex_a64_fcvt_d_s(VexArm64Buf *b, u32 dd, u32 sn)
{
    vex_a64_emit(b, 0x1E22C000u | ((sn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_ldr_q(VexArm64Buf *b, u32 qt, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0x3DC00000u | (((byteOff >> 4u) & 0xFFFu) << 10u) |
                        ((rn & 31u) << 5u) | (qt & 31u));
}

fn vex_a64_ldr_q_post(VexArm64Buf *b, u32 qt, u32 rn, i32 simm9)
{
    vex_a64_emit(b, 0x3CC00400u | (((u32) simm9 & 0x1FFu) << 12u) |
                        ((rn & 31u) << 5u) | (qt & 31u));
}

fn vex_a64_str_q(VexArm64Buf *b, u32 qt, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0x3D800000u | (((byteOff >> 4u) & 0xFFFu) << 10u) |
                        ((rn & 31u) << 5u) | (qt & 31u));
}

fn vex_a64_str_q_post(VexArm64Buf *b, u32 qt, u32 rn, i32 simm9)
{
    vex_a64_emit(b, 0x3C800400u | (((u32) simm9 & 0x1FFu) << 12u) |
                        ((rn & 31u) << 5u) | (qt & 31u));
}

fn vex_a64_add_2d(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x4EE08400u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_sub_2d(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x6EE08400u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_add_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x4EA08400u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_sub_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x6EA08400u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_mul_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x4EA09C00u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_fadd_2d(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x4E60D400u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_fsub_2d(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x4EE0D400u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_fmul_2d(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x6E60DC00u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_fdiv_2d(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x6E60FC00u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_fmla_2d(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x4E60CC00u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_dup_2d_x(VexArm64Buf *b, u32 vd, u32 rn)
{
    vex_a64_emit(b, 0x4E080C00u | ((rn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_dup_4s_w(VexArm64Buf *b, u32 vd, u32 rn)
{
    vex_a64_emit(b, 0x4E040C00u | ((rn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_dup_2d_d0(VexArm64Buf *b, u32 vd, u32 vn)
{
    vex_a64_emit(b, 0x4E080400u | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_eor_16b(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x6E201C00u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_addp_2d(VexArm64Buf *b, u32 dd, u32 vn)
{
    vex_a64_emit(b, 0x5EF1B800u | ((vn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_faddp_2d(VexArm64Buf *b, u32 dd, u32 vn)
{
    vex_a64_emit(b, 0x7E70D800u | ((vn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_addv_4s(VexArm64Buf *b, u32 sd, u32 vn)
{
    vex_a64_emit(b, 0x4EB1B800u | ((vn & 31u) << 5u) | (sd & 31u));
}

fn vex_a64_fmov_w_s(VexArm64Buf *b, u32 rd, u32 sn)
{
    vex_a64_emit(b, 0x1E260000u | ((sn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_fmov_s_w(VexArm64Buf *b, u32 sd, u32 rn)
{
    vex_a64_emit(b, 0x1E270000u | ((rn & 31u) << 5u) | (sd & 31u));
}

fn vex_a64_smulh(VexArm64Buf *b, u32 rd, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0x9B407C00u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_extr(VexArm64Buf *b, u32 rd, u32 rn, u32 rm, u32 lsb)
{
    vex_a64_emit(b, 0x93C00000u | ((rm & 31u) << 16u) | ((lsb & 63u) << 10u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_asr_imm(VexArm64Buf *b, u32 rd, u32 rn, u32 shift)
{
    vex_a64_emit(b, 0x9340FC00u | ((shift & 63u) << 16u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_lsl_imm64(VexArm64Buf *b, u32 rd, u32 rn, u32 shift)
{
    u32 immr = (64u - (shift & 63u)) & 63u;
    u32 imms = (63u - (shift & 63u)) & 63u;
    vex_a64_emit(b, 0xD3400000u | (immr << 16u) | (imms << 10u) | ((rn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_scvtf_d_x_fbits(VexArm64Buf *b, u32 dd, u32 rn, u32 fbits)
{
    u32 scale = (64u - fbits) & 63u;
    vex_a64_emit(b, 0x9E420000u | (scale << 10u) | ((rn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_fcvtzs_x_d_fbits(VexArm64Buf *b, u32 rd, u32 dn, u32 fbits)
{
    u32 scale = (64u - fbits) & 63u;
    vex_a64_emit(b, 0x9E580000u | (scale << 10u) | ((dn & 31u) << 5u) | (rd & 31u));
}

fn vex_a64_fmadd_d(VexArm64Buf *b, u32 dd, u32 dn, u32 dm, u32 da)
{
    vex_a64_emit(b, 0x1F400000u | ((dm & 31u) << 16u) | ((da & 31u) << 10u) |
                        ((dn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_fmsub_d(VexArm64Buf *b, u32 dd, u32 dn, u32 dm, u32 da)
{
    vex_a64_emit(b, 0x1F408000u | ((dm & 31u) << 16u) | ((da & 31u) << 10u) |
                        ((dn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_fnmsub_d(VexArm64Buf *b, u32 dd, u32 dn, u32 dm, u32 da)
{
    vex_a64_emit(b, 0x1F608000u | ((dm & 31u) << 16u) | ((da & 31u) << 10u) |
                        ((dn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_fcsel_d(VexArm64Buf *b, u32 dd, u32 dn, u32 dm, VexArm64Cond cond)
{
    vex_a64_emit(b, 0x1E600C00u | ((dm & 31u) << 16u) | (((u32) cond & 15u) << 12u) |
                        ((dn & 31u) << 5u) | (dd & 31u));
}

fn vex_a64_movi_d_zero(VexArm64Buf *b, u32 dd)
{
    vex_a64_emit(b, 0x2F00E400u | (dd & 31u));
}

bool vex_a64_encode_fmov_d_imm8(u64 bits, u8 *outImm8)
{
    u64 sign = (bits >> 63u) & 1ULL;
    u64 exp = (bits >> 52u) & 0x7FFULL;
    u64 frac = bits & 0x000FFFFFFFFFFFFFULL;
    if (exp < 1020ULL || exp > 1027ULL || (frac & 0x0000FFFFFFFFFFFFULL) != 0ULL) {
        return false;
    }
    u64 bBit = (exp < 1024ULL) ? 1ULL : 0ULL;
    u64 cd = exp & 3ULL;
    u64 efgh = (frac >> 48u) & 0xFULL;
    if (outImm8) {
        *outImm8 = (u8) ((sign << 7u) | (bBit << 6u) | (cd << 4u) | efgh);
    }
    return true;
}

fn vex_a64_fmov_d_imm8(VexArm64Buf *b, u32 dd, u8 imm8)
{
    vex_a64_emit(b, 0x1E601000u | ((u32) imm8 << 13u) | (dd & 31u));
}

fn vex_a64_mov_f64_imm(VexArm64Buf *b, u32 dd, u64 bits, u32 scratch)
{
    if (bits == 0ULL) {
        vex_a64_movi_d_zero(b, dd);
        return;
    }
    u8 imm8 = 0u;
    if (vex_a64_encode_fmov_d_imm8(bits, &imm8)) {
        vex_a64_fmov_d_imm8(b, dd, imm8);
        return;
    }
    vex_a64_mov_imm64(b, scratch, bits);
    vex_a64_fmov_d_x(b, dd, scratch);
}

fn vex_a64_stp_d_off(VexArm64Buf *b, u32 dt1, u32 dt2, u32 rn, i32 byteOff)
{
    u32 imm7 = (u32) (byteOff >> 3) & 0x7Fu;
    vex_a64_emit(b, 0x6D000000u | (imm7 << 15u) | ((dt2 & 31u) << 10u) |
                        ((rn & 31u) << 5u) | (dt1 & 31u));
}

fn vex_a64_ldp_d_off(VexArm64Buf *b, u32 dt1, u32 dt2, u32 rn, i32 byteOff)
{
    u32 imm7 = (u32) (byteOff >> 3) & 0x7Fu;
    vex_a64_emit(b, 0x6D400000u | (imm7 << 15u) | ((dt2 & 31u) << 10u) |
                        ((rn & 31u) << 5u) | (dt1 & 31u));
}

fn vex_a64_ldr_d_reg_lsl3(VexArm64Buf *b, u32 dt, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0xFC607800u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (dt & 31u));
}

fn vex_a64_str_d_reg_lsl3(VexArm64Buf *b, u32 dt, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0xFC207800u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (dt & 31u));
}

fn vex_a64_ldr_s_reg_lsl2(VexArm64Buf *b, u32 st, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0xBC607800u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (st & 31u));
}

fn vex_a64_str_s_reg_lsl2(VexArm64Buf *b, u32 st, u32 rn, u32 rm)
{
    vex_a64_emit(b, 0xBC207800u | ((rm & 31u) << 16u) | ((rn & 31u) << 5u) | (st & 31u));
}

fn vex_a64_ldr_s(VexArm64Buf *b, u32 st, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0xBD400000u | (((byteOff >> 2u) & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (st & 31u));
}

fn vex_a64_str_s(VexArm64Buf *b, u32 st, u32 rn, u32 byteOff)
{
    vex_a64_emit(b, 0xBD000000u | (((byteOff >> 2u) & 0xFFFu) << 10u) | ((rn & 31u) << 5u) | (st & 31u));
}

fn vex_a64_ldp_q_post(VexArm64Buf *b, u32 qt1, u32 qt2, u32 rn, i32 byteOff)
{
    u32 imm7 = (u32) (byteOff >> 4) & 0x7Fu;
    vex_a64_emit(b, 0xACC00000u | (imm7 << 15u) | ((qt2 & 31u) << 10u) |
                        ((rn & 31u) << 5u) | (qt1 & 31u));
}

fn vex_a64_stp_q_post(VexArm64Buf *b, u32 qt1, u32 qt2, u32 rn, i32 byteOff)
{
    u32 imm7 = (u32) (byteOff >> 4) & 0x7Fu;
    vex_a64_emit(b, 0xAC800000u | (imm7 << 15u) | ((qt2 & 31u) << 10u) |
                        ((rn & 31u) << 5u) | (qt1 & 31u));
}

fn vex_a64_fadd_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x4E20D400u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_fsub_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x4EA0D400u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_fmul_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x6E20DC00u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_fdiv_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x6E20FC00u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_fmla_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x4E20CC00u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_faddp_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x6E20D400u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_faddp_2s(VexArm64Buf *b, u32 sd, u32 vn)
{
    vex_a64_emit(b, 0x7E30D800u | ((vn & 31u) << 5u) | (sd & 31u));
}

fn vex_a64_dup_4s_s0(VexArm64Buf *b, u32 vd, u32 vn)
{
    vex_a64_emit(b, 0x4E040400u | ((vn & 31u) << 5u) | (vd & 31u));
}

fn vex_a64_mla_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm)
{
    vex_a64_emit(b, 0x4EA09400u | ((vm & 31u) << 16u) | ((vn & 31u) << 5u) | (vd & 31u));
}
