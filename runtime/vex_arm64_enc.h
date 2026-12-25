#ifndef VEX_ARM64_ENC_H
#define VEX_ARM64_ENC_H

#include "vex_runtime.h"

/**
 * ARM64 architectural condition codes matching instruction bits [15:12] / [3:0].
 */
typedef enum VexArm64Cond {
    VEX_A64_EQ = 0,
    VEX_A64_NE = 1,
    VEX_A64_HS = 2,
    VEX_A64_LO = 3,
    VEX_A64_MI = 4,
    VEX_A64_PL = 5,
    VEX_A64_VS = 6,
    VEX_A64_VC = 7,
    VEX_A64_HI = 8,
    VEX_A64_LS = 9,
    VEX_A64_GE = 10,
    VEX_A64_LT = 11,
    VEX_A64_GT = 12,
    VEX_A64_LE = 13,
    VEX_A64_AL = 14
} VexArm64Cond;

/**
 * Heap-backed dynamic buffer of 32-bit little-endian ARM64 instructions.
 * @field code instruction word array
 * @field len  number of emitted words
 * @field cap  allocated word capacity
 * @field oom  set true if allocation fails
 */
typedef struct VexArm64Buf {
    u32 *code;
    u32  len;
    u32  cap;
    bool oom;
} VexArm64Buf;

/**
 * Pending branch or PC-relative address relocation record.
 * @field instrIdx word index of instruction to patch
 * @field targetId label id, method id, or string index
 * @field kind     0=B, 1=B_COND, 2=CBZ, 3=CBNZ, 4=BL, 5=ADRP_ADD
 * @field cond     condition code for B_COND
 * @field reg      register number for CBZ/CBNZ/ADRP_ADD
 */
typedef struct VexArm64Patch {
    u32 instrIdx;
    u32 targetId;
    u8  kind;
    u8  cond;
    u8  reg;
} VexArm64Patch;

/**
 * Initializes an empty ARM64 instruction buffer.
 * @param b buffer to initialize
 */
fn vex_a64_buf_init(VexArm64Buf *b);

/**
 * Releases memory owned by an ARM64 instruction buffer.
 * @param b buffer to release
 */
fn vex_a64_buf_free(VexArm64Buf *b);

/**
 * Appends a raw 32-bit ARM64 instruction word to the buffer.
 * @param b   destination buffer
 * @param ins encoded instruction word
 */
fn vex_a64_emit(VexArm64Buf *b, u32 ins);

/**
 * Returns the current write position in instruction words.
 * @param b buffer to query
 * @return current instruction count
 */
u32 vex_a64_pos(const VexArm64Buf *b);

/**
 * Emits MOV xd, xm (ORR xd, xzr, xm).
 * @param b  destination buffer
 * @param rd destination register
 * @param rm source register
 */
fn vex_a64_mov_reg(VexArm64Buf *b, u32 rd, u32 rm);

/**
 * Emits MOV xd, xn supporting SP as rd or rn (ADD xd, xn, #0).
 * @param b  destination buffer
 * @param rd destination register (0..31 where 31=SP)
 * @param rn source register (0..31 where 31=SP)
 */
fn vex_a64_mov_sp(VexArm64Buf *b, u32 rd, u32 rn);

/**
 * Emits MOVZ xd, #imm16, lsl #(hw*16).
 * @param b     destination buffer
 * @param rd    destination register
 * @param imm16 16-bit immediate
 * @param hw    halfword shift index (0..3)
 */
fn vex_a64_movz(VexArm64Buf *b, u32 rd, u16 imm16, u32 hw);

/**
 * Emits MOVN xd, #imm16, lsl #(hw*16).
 * @param b     destination buffer
 * @param rd    destination register
 * @param imm16 16-bit inverted immediate
 * @param hw    halfword shift index (0..3)
 */
fn vex_a64_movn(VexArm64Buf *b, u32 rd, u16 imm16, u32 hw);

/**
 * Emits MOVK xd, #imm16, lsl #(hw*16).
 * @param b     destination buffer
 * @param rd    destination register
 * @param imm16 16-bit immediate
 * @param hw    halfword shift index (0..3)
 */
fn vex_a64_movk(VexArm64Buf *b, u32 rd, u16 imm16, u32 hw);

/**
 * Materializes an arbitrary 64-bit constant using the minimal movz/movn/movk sequence.
 * @param b   destination buffer
 * @param rd  destination register
 * @param val 64-bit constant value
 */
fn vex_a64_mov_imm64(VexArm64Buf *b, u32 rd, u64 val);

/**
 * Emits ADD xd, xn, #imm12.
 * @param b     destination buffer
 * @param rd    destination register
 * @param rn    source register
 * @param imm12 12-bit unsigned immediate
 */
fn vex_a64_add_imm(VexArm64Buf *b, u32 rd, u32 rn, u32 imm12);

/**
 * Emits ADD xd, xn, #imm12, lsl #12.
 * @param b     destination buffer
 * @param rd    destination register
 * @param rn    source register
 * @param imm12 12-bit unsigned immediate scaled by 4096
 */
fn vex_a64_add_imm_lsl12(VexArm64Buf *b, u32 rd, u32 rn, u32 imm12);

/**
 * Emits SUB xd, xn, #imm12.
 * @param b     destination buffer
 * @param rd    destination register
 * @param rn    source register
 * @param imm12 12-bit unsigned immediate
 */
fn vex_a64_sub_imm(VexArm64Buf *b, u32 rd, u32 rn, u32 imm12);

/**
 * Emits SUB xd, xn, #imm12, lsl #12.
 * @param b     destination buffer
 * @param rd    destination register
 * @param rn    source register
 * @param imm12 12-bit unsigned immediate scaled by 4096
 */
fn vex_a64_sub_imm_lsl12(VexArm64Buf *b, u32 rd, u32 rn, u32 imm12);

/**
 * Emits CMP xn, #imm12 (SUBS xzr, xn, #imm12).
 * @param b     destination buffer
 * @param rn    source register
 * @param imm12 12-bit unsigned immediate
 */
fn vex_a64_cmp_imm(VexArm64Buf *b, u32 rn, u32 imm12);

/**
 * Emits ADD xd, xn, xm.
 * @param b  destination buffer
 * @param rd destination register
 * @param rn first operand
 * @param rm second operand
 */
fn vex_a64_add_reg(VexArm64Buf *b, u32 rd, u32 rn, u32 rm);

/**
 * Emits SUB xd, xn, xm.
 * @param b  destination buffer
 * @param rd destination register
 * @param rn first operand
 * @param rm second operand
 */
fn vex_a64_sub_reg(VexArm64Buf *b, u32 rd, u32 rn, u32 rm);

/**
 * Emits 64-bit CMP xn, xm (SUBS xzr, xn, xm).
 * @param b  destination buffer
 * @param rn first operand
 * @param rm second operand
 */
fn vex_a64_cmp_reg(VexArm64Buf *b, u32 rn, u32 rm);

/**
 * Emits 32-bit CMP wn, wm (SUBS wzr, wn, wm).
 * @param b  destination buffer
 * @param rn first operand
 * @param rm second operand
 */
fn vex_a64_cmp_reg32(VexArm64Buf *b, u32 rn, u32 rm);

/**
 * Emits NEG xd, xm (SUB xd, xzr, xm).
 * @param b  destination buffer
 * @param rd destination register
 * @param rm source register
 */
fn vex_a64_neg(VexArm64Buf *b, u32 rd, u32 rm);

/**
 * Emits MUL xd, xn, xm (MADD xd, xn, xm, xzr).
 * @param b  destination buffer
 * @param rd destination register
 * @param rn first operand
 * @param rm second operand
 */
fn vex_a64_mul(VexArm64Buf *b, u32 rd, u32 rn, u32 rm);

/**
 * Emits ADD xd, xn, xm, lsl #shift.
 * @param b     destination buffer
 * @param rd    destination register
 * @param rn    unshifted operand
 * @param rm    shifted operand
 * @param shift left shift count in 0..63
 */
fn vex_a64_add_lsl(VexArm64Buf *b, u32 rd, u32 rn, u32 rm, u32 shift);

/**
 * Emits SUB xd, xn, xm, lsl #shift.
 * @param b     destination buffer
 * @param rd    destination register
 * @param rn    unshifted minuend
 * @param rm    shifted subtrahend
 * @param shift left shift count in 0..63
 */
fn vex_a64_sub_lsl(VexArm64Buf *b, u32 rd, u32 rn, u32 rm, u32 shift);

/**
 * Emits UBFX xd, xn, #0, #width (zero-extending low width bits, equivalent to xn & ((1<<width)-1)).
 * @param b     destination buffer
 * @param rd    destination register
 * @param rn    source register
 * @param width bit width in 1..63
 */
fn vex_a64_ubfx_low(VexArm64Buf *b, u32 rd, u32 rn, u32 width);

/**
 * Emits MADD xd, xn, xm, xa (xa + xn * xm).
 * @param b  destination buffer
 * @param rd destination register
 * @param rn multiplicand
 * @param rm multiplier
 * @param ra addend
 */
fn vex_a64_madd(VexArm64Buf *b, u32 rd, u32 rn, u32 rm, u32 ra);

/**
 * Emits MSUB xd, xn, xm, xa (xa - xn * xm).
 * @param b  destination buffer
 * @param rd destination register
 * @param rn multiplicand
 * @param rm multiplier
 * @param ra minuend
 */
fn vex_a64_msub(VexArm64Buf *b, u32 rd, u32 rn, u32 rm, u32 ra);

/**
 * Emits UMULH xd, xn, xm (unsigned high 64 bits of 64x64 multiply).
 * @param b  destination buffer
 * @param rd destination register
 * @param rn first operand
 * @param rm second operand
 */
fn vex_a64_umulh(VexArm64Buf *b, u32 rd, u32 rn, u32 rm);

/**
 * Emits SDIV xd, xn, xm.
 * @param b  destination buffer
 * @param rd destination register
 * @param rn dividend
 * @param rm divisor
 */
fn vex_a64_sdiv(VexArm64Buf *b, u32 rd, u32 rn, u32 rm);

/**
 * Emits UDIV xd, xn, xm.
 * @param b  destination buffer
 * @param rd destination register
 * @param rn dividend
 * @param rm divisor
 */
fn vex_a64_udiv(VexArm64Buf *b, u32 rd, u32 rn, u32 rm);

/**
 * Emits AND xd, xn, xm.
 * @param b  destination buffer
 * @param rd destination register
 * @param rn first operand
 * @param rm second operand
 */
fn vex_a64_and_reg(VexArm64Buf *b, u32 rd, u32 rn, u32 rm);

/**
 * Emits ORR xd, xn, xm.
 * @param b  destination buffer
 * @param rd destination register
 * @param rn first operand
 * @param rm second operand
 */
fn vex_a64_orr_reg(VexArm64Buf *b, u32 rd, u32 rn, u32 rm);

/**
 * Emits EOR xd, xn, xm.
 * @param b  destination buffer
 * @param rd destination register
 * @param rn first operand
 * @param rm second operand
 */
fn vex_a64_eor_reg(VexArm64Buf *b, u32 rd, u32 rn, u32 rm);

/**
 * Emits ORR xd, xn, xm, LSL #shift.
 * @param b     destination buffer
 * @param rd    destination register
 * @param rn    unshifted operand
 * @param rm    shifted operand
 * @param shift left shift amount (0..63)
 */
fn vex_a64_orr_lsl(VexArm64Buf *b, u32 rd, u32 rn, u32 rm, u32 shift);

/**
 * Emits ORN xd, xn, xm (xd = xn | ~xm).
 * @param b  destination buffer
 * @param rd destination register
 * @param rn first operand
 * @param rm inverted second operand
 */
fn vex_a64_orn_reg(VexArm64Buf *b, u32 rd, u32 rn, u32 rm);

/**
 * Emits MVN xd, xm (ORN xd, xzr, xm).
 * @param b  destination buffer
 * @param rd destination register
 * @param rm source register
 */
fn vex_a64_mvn_reg(VexArm64Buf *b, u32 rd, u32 rm);

/**
 * Emits LSLV xd, xn, xm.
 * @param b  destination buffer
 * @param rd destination register
 * @param rn value
 * @param rm shift count register
 */
fn vex_a64_lslv(VexArm64Buf *b, u32 rd, u32 rn, u32 rm);

/**
 * Emits LSRV xd, xn, xm.
 * @param b  destination buffer
 * @param rd destination register
 * @param rn value
 * @param rm shift count register
 */
fn vex_a64_lsrv(VexArm64Buf *b, u32 rd, u32 rn, u32 rm);

/**
 * Emits ASRV xd, xn, xm.
 * @param b  destination buffer
 * @param rd destination register
 * @param rn value
 * @param rm shift count register
 */
fn vex_a64_asrv(VexArm64Buf *b, u32 rd, u32 rn, u32 rm);

/**
 * Emits LSL xd, xn, #shift via UBFM.
 * @param b     destination buffer
 * @param rd    destination register
 * @param rn    source register
 * @param shift shift count in 0..63
 */
fn vex_a64_lsl_imm(VexArm64Buf *b, u32 rd, u32 rn, u32 shift);

/**
 * Emits LSR xd, xn, #shift via UBFM.
 * @param b     destination buffer
 * @param rd    destination register
 * @param rn    source register
 * @param shift shift count in 0..63
 */
fn vex_a64_lsr_imm(VexArm64Buf *b, u32 rd, u32 rn, u32 shift);

/**
 * Emits SXTB xd, wn.
 * @param b  destination buffer
 * @param rd destination register
 * @param rn source register
 */
fn vex_a64_sxtb(VexArm64Buf *b, u32 rd, u32 rn);

/**
 * Emits SXTH xd, wn.
 * @param b  destination buffer
 * @param rd destination register
 * @param rn source register
 */
fn vex_a64_sxth(VexArm64Buf *b, u32 rd, u32 rn);

/**
 * Emits SXTW xd, wn.
 * @param b  destination buffer
 * @param rd destination register
 * @param rn source register
 */
fn vex_a64_sxtw(VexArm64Buf *b, u32 rd, u32 rn);

/**
 * Emits UXTB xd, wn.
 * @param b  destination buffer
 * @param rd destination register
 * @param rn source register
 */
fn vex_a64_uxtb(VexArm64Buf *b, u32 rd, u32 rn);

/**
 * Emits UXTH xd, wn.
 * @param b  destination buffer
 * @param rd destination register
 * @param rn source register
 */
fn vex_a64_uxth(VexArm64Buf *b, u32 rd, u32 rn);

/**
 * Emits UXTW xd, wn (MOV wd, wn).
 * @param b  destination buffer
 * @param rd destination register
 * @param rn source register
 */
fn vex_a64_uxtw(VexArm64Buf *b, u32 rd, u32 rn);

/**
 * Emits CSET xd, cond.
 * @param b    destination buffer
 * @param rd   destination register
 * @param cond condition code
 */
fn vex_a64_cset(VexArm64Buf *b, u32 rd, VexArm64Cond cond);

/**
 * Emits CSEL xd, xn, xm, cond.
 * @param b    destination buffer
 * @param rd   destination register
 * @param rn   value when cond is true
 * @param rm   value when cond is false
 * @param cond condition code
 */
fn vex_a64_csel(VexArm64Buf *b, u32 rd, u32 rn, u32 rm, VexArm64Cond cond);

/**
 * Emits CSINC xd, xn, xm, cond (xd = cond ? xn : xm + 1).
 * @param b    destination buffer
 * @param rd   destination register
 * @param rn   value when cond is true
 * @param rm   value incremented when cond is false
 * @param cond condition code
 */
fn vex_a64_csinc(VexArm64Buf *b, u32 rd, u32 rn, u32 rm, VexArm64Cond cond);

/**
 * Emits unconditional PC-relative branch B with word offset.
 * @param b         destination buffer
 * @param imm26Word signed 26-bit offset in instruction words
 */
fn vex_a64_b(VexArm64Buf *b, i32 imm26Word);

/**
 * Emits PC-relative branch-with-link BL with word offset.
 * @param b         destination buffer
 * @param imm26Word signed 26-bit offset in instruction words
 */
fn vex_a64_bl(VexArm64Buf *b, i32 imm26Word);

/**
 * Emits conditional branch B.cond with word offset.
 * @param b         destination buffer
 * @param cond      condition code
 * @param imm19Word signed 19-bit offset in instruction words
 */
fn vex_a64_b_cond(VexArm64Buf *b, VexArm64Cond cond, i32 imm19Word);

/**
 * Emits CBZ xt, offset.
 * @param b         destination buffer
 * @param rt        register to test
 * @param imm19Word signed 19-bit offset in instruction words
 */
fn vex_a64_cbz(VexArm64Buf *b, u32 rt, i32 imm19Word);

/**
 * Emits CBNZ xt, offset.
 * @param b         destination buffer
 * @param rt        register to test
 * @param imm19Word signed 19-bit offset in instruction words
 */
fn vex_a64_cbnz(VexArm64Buf *b, u32 rt, i32 imm19Word);

/**
 * Emits BLR xn.
 * @param b  destination buffer
 * @param rn target address register
 */
fn vex_a64_blr(VexArm64Buf *b, u32 rn);

/**
 * Emits BR xn.
 * @param b  destination buffer
 * @param rn target address register
 */
fn vex_a64_br(VexArm64Buf *b, u32 rn);

/**
 * Emits RET (x30).
 * @param b destination buffer
 */
fn vex_a64_ret(VexArm64Buf *b);

/**
 * Emits NOP.
 * @param b destination buffer
 */
fn vex_a64_nop(VexArm64Buf *b);

/**
 * Emits SVC #imm16.
 * @param b     destination buffer
 * @param imm16 16-bit supervisor call immediate
 */
fn vex_a64_svc(VexArm64Buf *b, u16 imm16);

/**
 * Emits MRS xd, CNTVCT_EL0.
 * @param b  destination buffer
 * @param rd destination register
 */
fn vex_a64_mrs_cntvct(VexArm64Buf *b, u32 rd);

/**
 * Emits MRS xd, CNTFRQ_EL0.
 * @param b  destination buffer
 * @param rd destination register
 */
fn vex_a64_mrs_cntfrq(VexArm64Buf *b, u32 rd);

/**
 * Emits ADRP xd, pageDelta.
 * @param b     destination buffer
 * @param rd    destination register
 * @param imm21 signed 21-bit 4KB-page delta
 */
fn vex_a64_adrp(VexArm64Buf *b, u32 rd, i32 imm21);

/**
 * Emits ADR xd, byteDelta.
 * @param b     destination buffer
 * @param rd    destination register
 * @param imm21 signed 21-bit byte delta
 */
fn vex_a64_adr(VexArm64Buf *b, u32 rd, i32 imm21);

/**
 * Patches an existing B instruction to jump to targetIdx.
 * @param b         buffer containing instruction
 * @param instrIdx  word index of B
 * @param targetIdx word index of target
 */
fn vex_a64_patch_b(VexArm64Buf *b, u32 instrIdx, u32 targetIdx);

/**
 * Patches an existing BL instruction to call targetIdx.
 * @param b         buffer containing instruction
 * @param instrIdx  word index of BL
 * @param targetIdx word index of target
 */
fn vex_a64_patch_bl(VexArm64Buf *b, u32 instrIdx, u32 targetIdx);

/**
 * Patches an existing B.cond instruction to jump to targetIdx.
 * @param b         buffer containing instruction
 * @param instrIdx  word index of B.cond
 * @param targetIdx word index of target
 */
fn vex_a64_patch_bcond(VexArm64Buf *b, u32 instrIdx, u32 targetIdx);

/**
 * Patches an existing CBZ or CBNZ instruction to jump to targetIdx.
 * @param b         buffer containing instruction
 * @param instrIdx  word index of CBZ/CBNZ
 * @param targetIdx word index of target
 */
fn vex_a64_patch_cbz(VexArm64Buf *b, u32 instrIdx, u32 targetIdx);

/**
 * Patches an ADRP followed immediately by ADD xd, xd, #lo12 for VM addresses.
 * @param b        buffer containing pair
 * @param adrpIdx  word index of ADRP
 * @param rd       target register
 * @param instrVm  virtual address of ADRP instruction
 * @param targetVm virtual address of target symbol or string
 */
fn vex_a64_patch_adrp_add(VexArm64Buf *b, u32 adrpIdx, u32 rd, u64 instrVm, u64 targetVm);

/**
 * Emits LDR xt, [xn, #byteOff] (unsigned 8-byte scaled immediate).
 * @param b       destination buffer
 * @param rt      destination register
 * @param rn      base register (31=SP)
 * @param byteOff 8-byte aligned offset in 0..32760
 */
fn vex_a64_ldr_x(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff);

/**
 * Emits STR xt, [xn, #byteOff] (unsigned 8-byte scaled immediate).
 * @param b       destination buffer
 * @param rt      source register
 * @param rn      base register (31=SP)
 * @param byteOff 8-byte aligned offset in 0..32760
 */
fn vex_a64_str_x(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff);

/**
 * Emits STR xt, [xn], #simm9 (64-bit post-indexed store).
 * @param b     destination buffer
 * @param rt    source register
 * @param rn    base register updated in place
 * @param simm9 signed byte offset in -256..255
 */
fn vex_a64_str_x_post(VexArm64Buf *b, u32 rt, u32 rn, i32 simm9);

/**
 * Emits LDRB wt, [xn], #simm9 (zero-extending post-indexed byte load).
 * @param b     destination buffer
 * @param rt    destination register
 * @param rn    base register updated in place
 * @param simm9 signed byte offset in -256..255
 */
fn vex_a64_ldrb_post(VexArm64Buf *b, u32 rt, u32 rn, i32 simm9);

/**
 * Emits SUBS xd, xn, #imm12 (64-bit flag-setting subtract immediate).
 * @param b     destination buffer
 * @param rd    destination register
 * @param rn    source register
 * @param imm12 unsigned 12-bit immediate
 */
fn vex_a64_subs_imm(VexArm64Buf *b, u32 rd, u32 rn, u32 imm12);

/**
 * Emits LDR wt, [xn, #byteOff] (zero-extending 32-bit load).
 * @param b       destination buffer
 * @param rt      destination register
 * @param rn      base register
 * @param byteOff 4-byte aligned offset in 0..16380
 */
fn vex_a64_ldr_w(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff);

/**
 * Emits LDRSW xt, [xn, #byteOff] (sign-extending 32-bit load).
 * @param b       destination buffer
 * @param rt      destination register
 * @param rn      base register
 * @param byteOff 4-byte aligned offset in 0..16380
 */
fn vex_a64_ldrsw(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff);

/**
 * Emits STR wt, [xn, #byteOff].
 * @param b       destination buffer
 * @param rt      source register
 * @param rn      base register
 * @param byteOff 4-byte aligned offset in 0..16380
 */
fn vex_a64_str_w(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff);

/**
 * Emits LDRH wt, [xn, #byteOff].
 * @param b       destination buffer
 * @param rt      destination register
 * @param rn      base register
 * @param byteOff 2-byte aligned offset in 0..8190
 */
fn vex_a64_ldrh(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff);

/**
 * Emits LDRSH xt, [xn, #byteOff].
 * @param b       destination buffer
 * @param rt      destination register
 * @param rn      base register
 * @param byteOff 2-byte aligned offset in 0..8190
 */
fn vex_a64_ldrsh(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff);

/**
 * Emits STRH wt, [xn, #byteOff].
 * @param b       destination buffer
 * @param rt      source register
 * @param rn      base register
 * @param byteOff 2-byte aligned offset in 0..8190
 */
fn vex_a64_strh(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff);

/**
 * Emits LDRB wt, [xn, #byteOff].
 * @param b       destination buffer
 * @param rt      destination register
 * @param rn      base register
 * @param byteOff byte offset in 0..4095
 */
fn vex_a64_ldrb(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff);

/**
 * Emits LDRSB xt, [xn, #byteOff].
 * @param b       destination buffer
 * @param rt      destination register
 * @param rn      base register
 * @param byteOff byte offset in 0..4095
 */
fn vex_a64_ldrsb(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff);

/**
 * Emits STRB wt, [xn, #byteOff].
 * @param b       destination buffer
 * @param rt      source register
 * @param rn      base register
 * @param byteOff byte offset in 0..4095
 */
fn vex_a64_strb(VexArm64Buf *b, u32 rt, u32 rn, u32 byteOff);

/**
 * Emits LDRB wt, [xn, xm].
 * @param b  destination buffer
 * @param rt destination register
 * @param rn base register
 * @param rm byte index register
 */
fn vex_a64_ldrb_reg(VexArm64Buf *b, u32 rt, u32 rn, u32 rm);

/**
 * Emits STRB wt, [xn, xm].
 * @param b  destination buffer
 * @param rt source register
 * @param rn base register
 * @param rm byte index register
 */
fn vex_a64_strb_reg(VexArm64Buf *b, u32 rt, u32 rn, u32 rm);

/**
 * Emits LDRH wt, [xn, xm, lsl #1].
 * @param b  destination buffer
 * @param rt destination register
 * @param rn base register
 * @param rm element index register
 */
fn vex_a64_ldrh_reg_lsl1(VexArm64Buf *b, u32 rt, u32 rn, u32 rm);

/**
 * Emits STRH wt, [xn, xm, lsl #1].
 * @param b  destination buffer
 * @param rt source register
 * @param rn base register
 * @param rm element index register
 */
fn vex_a64_strh_reg_lsl1(VexArm64Buf *b, u32 rt, u32 rn, u32 rm);

/**
 * Emits LDR wt, [xn, xm, lsl #2].
 * @param b  destination buffer
 * @param rt destination register
 * @param rn base register
 * @param rm element index register
 */
fn vex_a64_ldr_w_reg_lsl2(VexArm64Buf *b, u32 rt, u32 rn, u32 rm);

/**
 * Emits LDRSW xt, [xn, xm, lsl #2].
 * @param b  destination buffer
 * @param rt destination register
 * @param rn base register
 * @param rm element index register
 */
fn vex_a64_ldrsw_reg_lsl2(VexArm64Buf *b, u32 rt, u32 rn, u32 rm);

/**
 * Emits STR wt, [xn, xm, lsl #2].
 * @param b  destination buffer
 * @param rt source register
 * @param rn base register
 * @param rm element index register
 */
fn vex_a64_str_w_reg_lsl2(VexArm64Buf *b, u32 rt, u32 rn, u32 rm);

/**
 * Emits LDR xt, [xn, xm, lsl #3].
 * @param b  destination buffer
 * @param rt destination register
 * @param rn base register
 * @param rm element index register
 */
fn vex_a64_ldr_x_reg_lsl3(VexArm64Buf *b, u32 rt, u32 rn, u32 rm);

/**
 * Emits STR xt, [xn, xm, lsl #3].
 * @param b  destination buffer
 * @param rt source register
 * @param rn base register
 * @param rm element index register
 */
fn vex_a64_str_x_reg_lsl3(VexArm64Buf *b, u32 rt, u32 rn, u32 rm);

/**
 * Emits STP rt1, rt2, [rn, #byteOff]!.
 * @param b       destination buffer
 * @param rt1     first register
 * @param rt2     second register
 * @param rn      base register (31=SP)
 * @param byteOff signed 8-byte aligned offset in -512..504
 */
fn vex_a64_stp_pre(VexArm64Buf *b, u32 rt1, u32 rt2, u32 rn, i32 byteOff);

/**
 * Emits STP rt1, rt2, [rn, #byteOff].
 * @param b       destination buffer
 * @param rt1     first register
 * @param rt2     second register
 * @param rn      base register (31=SP)
 * @param byteOff signed 8-byte aligned offset in -512..504
 */
fn vex_a64_stp_off(VexArm64Buf *b, u32 rt1, u32 rt2, u32 rn, i32 byteOff);

/**
 * Emits LDP rt1, rt2, [rn], #byteOff.
 * @param b       destination buffer
 * @param rt1     first register
 * @param rt2     second register
 * @param rn      base register (31=SP)
 * @param byteOff signed 8-byte aligned offset in -512..504
 */
fn vex_a64_ldp_post(VexArm64Buf *b, u32 rt1, u32 rt2, u32 rn, i32 byteOff);

/**
 * Emits LDP rt1, rt2, [rn, #byteOff].
 * @param b       destination buffer
 * @param rt1     first register
 * @param rt2     second register
 * @param rn      base register (31=SP)
 * @param byteOff signed 8-byte aligned offset in -512..504
 */
fn vex_a64_ldp_off(VexArm64Buf *b, u32 rt1, u32 rt2, u32 rn, i32 byteOff);

/**
 * Emits LDR dt, [xn, #byteOff].
 * @param b       destination buffer
 * @param dt      destination FP register
 * @param rn      base register (31=SP)
 * @param byteOff 8-byte aligned offset in 0..32760
 */
fn vex_a64_ldr_d(VexArm64Buf *b, u32 dt, u32 rn, u32 byteOff);

/**
 * Emits STR dt, [xn, #byteOff].
 * @param b       destination buffer
 * @param dt      source FP register
 * @param rn      base register (31=SP)
 * @param byteOff 8-byte aligned offset in 0..32760
 */
fn vex_a64_str_d(VexArm64Buf *b, u32 dt, u32 rn, u32 byteOff);

/**
 * Emits LDR xt, [base, #byteOff], spilling offset through scratch if out of range.
 * @param b       destination buffer
 * @param rt      destination GPR
 * @param base    base register (31=SP)
 * @param byteOff unsigned 8-byte aligned byte offset
 * @param scratch scratch GPR used only for large offsets
 */
fn vex_a64_ldr_x_off(VexArm64Buf *b, u32 rt, u32 base, u32 byteOff, u32 scratch);

/**
 * Emits STR xt, [base, #byteOff], spilling offset through scratch if out of range.
 * @param b       destination buffer
 * @param rt      source GPR
 * @param base    base register (31=SP)
 * @param byteOff unsigned 8-byte aligned byte offset
 * @param scratch scratch GPR used only for large offsets
 */
fn vex_a64_str_x_off(VexArm64Buf *b, u32 rt, u32 base, u32 byteOff, u32 scratch);

/**
 * Emits LDR dt, [base, #byteOff], spilling offset through scratch if out of range.
 * @param b       destination buffer
 * @param dt      destination FPR
 * @param base    base register (31=SP)
 * @param byteOff unsigned 8-byte aligned byte offset
 * @param scratch scratch GPR used only for large offsets
 */
fn vex_a64_ldr_d_off(VexArm64Buf *b, u32 dt, u32 base, u32 byteOff, u32 scratch);

/**
 * Emits STR dt, [base, #byteOff], spilling offset through scratch if out of range.
 * @param b       destination buffer
 * @param dt      source FPR
 * @param base    base register (31=SP)
 * @param byteOff unsigned 8-byte aligned byte offset
 * @param scratch scratch GPR used only for large offsets
 */
fn vex_a64_str_d_off(VexArm64Buf *b, u32 dt, u32 base, u32 byteOff, u32 scratch);

/**
 * Subtracts an arbitrary 16-byte aligned frame size from SP.
 * @param b       destination buffer
 * @param nBytes  byte count to subtract
 * @param scratch scratch GPR used only when nBytes exceeds 4095
 */
fn vex_a64_sub_sp(VexArm64Buf *b, u32 nBytes, u32 scratch);

/**
 * Adds an arbitrary 16-byte aligned frame size to SP.
 * @param b       destination buffer
 * @param nBytes  byte count to add
 * @param scratch scratch GPR used only when nBytes exceeds 4095
 */
fn vex_a64_add_sp(VexArm64Buf *b, u32 nBytes, u32 scratch);

/**
 * Emits FMOV dd, xn.
 * @param b  destination buffer
 * @param dd destination FP register
 * @param rn source GPR
 */
fn vex_a64_fmov_d_x(VexArm64Buf *b, u32 dd, u32 rn);

/**
 * Emits FMOV xd, dn.
 * @param b  destination buffer
 * @param rd destination GPR
 * @param dn source FP register
 */
fn vex_a64_fmov_x_d(VexArm64Buf *b, u32 rd, u32 dn);

/**
 * Emits FMOV dd, dn.
 * @param b  destination buffer
 * @param dd destination FP register
 * @param dn source FP register
 */
fn vex_a64_fmov_d_d(VexArm64Buf *b, u32 dd, u32 dn);

/**
 * Emits FADD dd, dn, dm.
 * @param b  destination buffer
 * @param dd destination FP register
 * @param dn first operand
 * @param dm second operand
 */
fn vex_a64_fadd_d(VexArm64Buf *b, u32 dd, u32 dn, u32 dm);

/**
 * Emits FSUB dd, dn, dm.
 * @param b  destination buffer
 * @param dd destination FP register
 * @param dn first operand
 * @param dm second operand
 */
fn vex_a64_fsub_d(VexArm64Buf *b, u32 dd, u32 dn, u32 dm);

/**
 * Emits FMUL dd, dn, dm.
 * @param b  destination buffer
 * @param dd destination FP register
 * @param dn first operand
 * @param dm second operand
 */
fn vex_a64_fmul_d(VexArm64Buf *b, u32 dd, u32 dn, u32 dm);

/**
 * Emits FDIV dd, dn, dm.
 * @param b  destination buffer
 * @param dd destination FP register
 * @param dn dividend
 * @param dm divisor
 */
fn vex_a64_fdiv_d(VexArm64Buf *b, u32 dd, u32 dn, u32 dm);

/**
 * Emits FNEG dd, dn.
 * @param b  destination buffer
 * @param dd destination FP register
 * @param dn source FP register
 */
fn vex_a64_fneg_d(VexArm64Buf *b, u32 dd, u32 dn);

/**
 * Emits FCMP dn, dm.
 * @param b  destination buffer
 * @param dn first operand
 * @param dm second operand
 */
fn vex_a64_fcmp_d(VexArm64Buf *b, u32 dn, u32 dm);

/**
 * Emits SCVTF dd, xn.
 * @param b  destination buffer
 * @param dd destination FP register
 * @param rn source signed integer GPR
 */
fn vex_a64_scvtf_d_x(VexArm64Buf *b, u32 dd, u32 rn);

/**
 * Emits UCVTF dd, xn.
 * @param b  destination buffer
 * @param dd destination FP register
 * @param rn source unsigned integer GPR
 */
fn vex_a64_ucvtf_d_x(VexArm64Buf *b, u32 dd, u32 rn);

/**
 * Emits FCVTZS xd, dn.
 * @param b  destination buffer
 * @param rd destination signed integer GPR
 * @param dn source FP register
 */
fn vex_a64_fcvtzs_x_d(VexArm64Buf *b, u32 rd, u32 dn);

/**
 * Emits FCVTZU xd, dn.
 * @param b  destination buffer
 * @param rd destination unsigned integer GPR
 * @param dn source FP register
 */
fn vex_a64_fcvtzu_x_d(VexArm64Buf *b, u32 rd, u32 dn);

/**
 * Emits FCVT sd, dn.
 * @param b  destination buffer
 * @param sd destination 32-bit FP register
 * @param dn source 64-bit FP register
 */
fn vex_a64_fcvt_s_d(VexArm64Buf *b, u32 sd, u32 dn);

/**
 * Emits FCVT dd, sn.
 * @param b  destination buffer
 * @param dd destination 64-bit FP register
 * @param sn source 32-bit FP register
 */
fn vex_a64_fcvt_d_s(VexArm64Buf *b, u32 dd, u32 sn);

/**
 * Emits LDR qt, [xn, #byteOff] (128-bit NEON load, 16-byte scaled offset).
 * @param b       destination buffer
 * @param qt      destination 128-bit vector register
 * @param rn      base register
 * @param byteOff 16-byte aligned byte offset in 0..65520
 */
fn vex_a64_ldr_q(VexArm64Buf *b, u32 qt, u32 rn, u32 byteOff);

/**
 * Emits LDR qt, [xn], #simm9 (128-bit NEON post-indexed load).
 * @param b     destination buffer
 * @param qt    destination 128-bit vector register
 * @param rn    base register updated in place
 * @param simm9 signed byte offset in -256..255
 */
fn vex_a64_ldr_q_post(VexArm64Buf *b, u32 qt, u32 rn, i32 simm9);

/**
 * Emits STR qt, [xn, #byteOff] (128-bit NEON store, 16-byte scaled offset).
 * @param b       destination buffer
 * @param qt      source 128-bit vector register
 * @param rn      base register
 * @param byteOff 16-byte aligned byte offset in 0..65520
 */
fn vex_a64_str_q(VexArm64Buf *b, u32 qt, u32 rn, u32 byteOff);

/**
 * Emits STR qt, [xn], #simm9 (128-bit NEON post-indexed store).
 * @param b     destination buffer
 * @param qt    source 128-bit vector register
 * @param rn    base register updated in place
 * @param simm9 signed byte offset in -256..255
 */
fn vex_a64_str_q_post(VexArm64Buf *b, u32 qt, u32 rn, i32 simm9);

/**
 * Emits ADD vd.2d, vn.2d, vm.2d (two 64-bit integer lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn first source vector register
 * @param vm second source vector register
 */
fn vex_a64_add_2d(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits SUB vd.2d, vn.2d, vm.2d (two 64-bit integer lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn first source vector register
 * @param vm second source vector register
 */
fn vex_a64_sub_2d(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits ADD vd.4s, vn.4s, vm.4s (four 32-bit integer lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn first source vector register
 * @param vm second source vector register
 */
fn vex_a64_add_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits SUB vd.4s, vn.4s, vm.4s (four 32-bit integer lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn first source vector register
 * @param vm second source vector register
 */
fn vex_a64_sub_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits MUL vd.4s, vn.4s, vm.4s (four 32-bit integer lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn first source vector register
 * @param vm second source vector register
 */
fn vex_a64_mul_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits FADD vd.2d, vn.2d, vm.2d (two 64-bit IEEE-754 float lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn first source vector register
 * @param vm second source vector register
 */
fn vex_a64_fadd_2d(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits FSUB vd.2d, vn.2d, vm.2d (two 64-bit IEEE-754 float lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn first source vector register
 * @param vm second source vector register
 */
fn vex_a64_fsub_2d(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits FMUL vd.2d, vn.2d, vm.2d (two 64-bit IEEE-754 float lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn first source vector register
 * @param vm second source vector register
 */
fn vex_a64_fmul_2d(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits FDIV vd.2d, vn.2d, vm.2d (two 64-bit IEEE-754 float lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn first source vector register
 * @param vm second source vector register
 */
fn vex_a64_fdiv_2d(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits FMLA vd.2d, vn.2d, vm.2d (fused multiply-accumulate, two f64 lanes).
 * @param b  destination buffer
 * @param vd accumulator and destination vector register
 * @param vn first multiplicand vector register
 * @param vm second multiplicand vector register
 */
fn vex_a64_fmla_2d(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits DUP vd.2d, xn (broadcast 64-bit GPR into both 64-bit lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param rn source 64-bit GPR
 */
fn vex_a64_dup_2d_x(VexArm64Buf *b, u32 vd, u32 rn);

/**
 * Emits DUP vd.4s, wn (broadcast 32-bit GPR into all four 32-bit lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param rn source 32-bit GPR
 */
fn vex_a64_dup_4s_w(VexArm64Buf *b, u32 vd, u32 rn);

/**
 * Emits DUP vd.2d, vn.d[0] (broadcast low 64-bit lane into both lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn source vector register
 */
fn vex_a64_dup_2d_d0(VexArm64Buf *b, u32 vd, u32 vn);

/**
 * Emits EOR vd.16b, vn.16b, vm.16b (128-bit bitwise XOR, used to zero accumulators).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn first source vector register
 * @param vm second source vector register
 */
fn vex_a64_eor_16b(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits ADDP dd, vn.2d (pairwise sum of two 64-bit integer lanes into scalar d).
 * @param b  destination buffer
 * @param dd destination scalar D register
 * @param vn source vector register
 */
fn vex_a64_addp_2d(VexArm64Buf *b, u32 dd, u32 vn);

/**
 * Emits FADDP dd, vn.2d (pairwise sum of two 64-bit float lanes into scalar d).
 * @param b  destination buffer
 * @param dd destination scalar D register
 * @param vn source vector register
 */
fn vex_a64_faddp_2d(VexArm64Buf *b, u32 dd, u32 vn);

/**
 * Emits ADDV sd, vn.4s (horizontal sum of four 32-bit integer lanes into scalar s).
 * @param b  destination buffer
 * @param sd destination scalar S register
 * @param vn source vector register
 */
fn vex_a64_addv_4s(VexArm64Buf *b, u32 sd, u32 vn);

/**
 * Emits FMOV wd, sn (moves 32-bit scalar S register into 32-bit GPR).
 * @param b  destination buffer
 * @param rd destination 32-bit GPR
 * @param sn source scalar S register
 */
fn vex_a64_fmov_w_s(VexArm64Buf *b, u32 rd, u32 sn);

/**
 * Emits FMOV sd, wn (moves 32-bit GPR into 32-bit scalar S register).
 * @param b  destination buffer
 * @param sd destination scalar S register
 * @param rn source 32-bit GPR
 */
fn vex_a64_fmov_s_w(VexArm64Buf *b, u32 sd, u32 rn);

/**
 * Emits SMULH xd, xn, xm (signed high 64 bits of 64x64 multiply).
 * @param b  destination buffer
 * @param rd destination 64-bit GPR
 * @param rn first source 64-bit GPR
 * @param rm second source 64-bit GPR
 */
fn vex_a64_smulh(VexArm64Buf *b, u32 rd, u32 rn, u32 rm);

/**
 * Emits EXTR xd, xn, xm, #lsb (extracts 64-bit window from xn:xm at bit offset lsb).
 * @param b   destination buffer
 * @param rd  destination 64-bit GPR
 * @param rn  high source 64-bit GPR
 * @param rm  low source 64-bit GPR
 * @param lsb bit offset (0..63)
 */
fn vex_a64_extr(VexArm64Buf *b, u32 rd, u32 rn, u32 rm, u32 lsb);

/**
 * Emits ASR xd, xn, #shift (64-bit arithmetic shift right by immediate).
 * @param b     destination buffer
 * @param rd    destination 64-bit GPR
 * @param rn    source 64-bit GPR
 * @param shift shift count (0..63)
 */
fn vex_a64_asr_imm(VexArm64Buf *b, u32 rd, u32 rn, u32 shift);

/**
 * Emits LSL xd, xn, #shift (64-bit logical shift left by immediate).
 * @param b     destination buffer
 * @param rd    destination 64-bit GPR
 * @param rn    source 64-bit GPR
 * @param shift shift count (1..63)
 */
fn vex_a64_lsl_imm64(VexArm64Buf *b, u32 rd, u32 rn, u32 shift);

/**
 * Emits SCVTF dd, xn, #fbits (signed 64-bit fixed-point to f64 conversion).
 * @param b     destination buffer
 * @param dd    destination scalar D register
 * @param rn    source 64-bit GPR
 * @param fbits fractional bit count (1..64)
 */
fn vex_a64_scvtf_d_x_fbits(VexArm64Buf *b, u32 dd, u32 rn, u32 fbits);

/**
 * Emits FCVTZS xd, dn, #fbits (f64 to signed 64-bit fixed-point conversion).
 * @param b     destination buffer
 * @param rd    destination 64-bit GPR
 * @param dn    source scalar D register
 * @param fbits fractional bit count (1..64)
 */
fn vex_a64_fcvtzs_x_d_fbits(VexArm64Buf *b, u32 rd, u32 dn, u32 fbits);

/**
 * Emits FMADD dd, dn, dm, da (da + dn * dm).
 * @param b  destination buffer
 * @param dd destination FP register
 * @param dn multiplicand
 * @param dm multiplier
 * @param da addend
 */
fn vex_a64_fmadd_d(VexArm64Buf *b, u32 dd, u32 dn, u32 dm, u32 da);

/**
 * Emits FMSUB dd, dn, dm, da (da - dn * dm).
 * @param b  destination buffer
 * @param dd destination FP register
 * @param dn multiplicand
 * @param dm multiplier
 * @param da minuend
 */
fn vex_a64_fmsub_d(VexArm64Buf *b, u32 dd, u32 dn, u32 dm, u32 da);

/**
 * Emits FNMSUB dd, dn, dm, da (dn * dm - da).
 * @param b  destination buffer
 * @param dd destination FP register
 * @param dn multiplicand
 * @param dm multiplier
 * @param da subtrahend
 */
fn vex_a64_fnmsub_d(VexArm64Buf *b, u32 dd, u32 dn, u32 dm, u32 da);

/**
 * Emits FCSEL dd, dn, dm, cond.
 * @param b    destination buffer
 * @param dd   destination FP register
 * @param dn   value when cond is true
 * @param dm   value when cond is false
 * @param cond condition code
 */
fn vex_a64_fcsel_d(VexArm64Buf *b, u32 dd, u32 dn, u32 dm, VexArm64Cond cond);

/**
 * Emits MOVI dd, #0 (zeroes scalar/vector D register without a GPR).
 * @param b  destination buffer
 * @param dd destination FP register
 */
fn vex_a64_movi_d_zero(VexArm64Buf *b, u32 dd);

/**
 * Encodes an IEEE-754 f64 bit-pattern as an ARM64 8-bit FMOV immediate when possible.
 * @param bits    IEEE-754 binary64 bit pattern
 * @param outImm8 receives encoded 8-bit immediate on success
 * @return true when representable as FMOV dd, #imm8
 */
bool vex_a64_encode_fmov_d_imm8(u64 bits, u8 *outImm8);

/**
 * Emits FMOV dd, #imm8.
 * @param b    destination buffer
 * @param dd   destination FP register
 * @param imm8 encoded 8-bit floating-point immediate
 */
fn vex_a64_fmov_d_imm8(VexArm64Buf *b, u32 dd, u8 imm8);

/**
 * Materializes an arbitrary f64 constant into dd using MOVI #0, FMOV #imm8, or scratch GPR.
 * @param b       destination buffer
 * @param dd      destination FP register
 * @param bits    IEEE-754 binary64 bit pattern
 * @param scratch scratch GPR used only when not representable as immediate
 */
fn vex_a64_mov_f64_imm(VexArm64Buf *b, u32 dd, u64 bits, u32 scratch);

/**
 * Emits STP dt1, dt2, [rn, #byteOff] (signed 8-byte scaled offset).
 * @param b       destination buffer
 * @param dt1     first FP register
 * @param dt2     second FP register
 * @param rn      base register (31=SP)
 * @param byteOff signed 8-byte aligned offset in -512..504
 */
fn vex_a64_stp_d_off(VexArm64Buf *b, u32 dt1, u32 dt2, u32 rn, i32 byteOff);

/**
 * Emits LDP dt1, dt2, [rn, #byteOff] (signed 8-byte scaled offset).
 * @param b       destination buffer
 * @param dt1     first FP register
 * @param dt2     second FP register
 * @param rn      base register (31=SP)
 * @param byteOff signed 8-byte aligned offset in -512..504
 */
fn vex_a64_ldp_d_off(VexArm64Buf *b, u32 dt1, u32 dt2, u32 rn, i32 byteOff);

/**
 * Emits LDR dt, [xn, xm, lsl #3].
 * @param b  destination buffer
 * @param dt destination FP register
 * @param rn base register
 * @param rm element index register
 */
fn vex_a64_ldr_d_reg_lsl3(VexArm64Buf *b, u32 dt, u32 rn, u32 rm);

/**
 * Emits STR dt, [xn, xm, lsl #3].
 * @param b  destination buffer
 * @param dt source FP register
 * @param rn base register
 * @param rm element index register
 */
fn vex_a64_str_d_reg_lsl3(VexArm64Buf *b, u32 dt, u32 rn, u32 rm);

/**
 * Emits LDR st, [xn, xm, lsl #2].
 * @param b  destination buffer
 * @param st destination 32-bit FP register
 * @param rn base register
 * @param rm element index register
 */
fn vex_a64_ldr_s_reg_lsl2(VexArm64Buf *b, u32 st, u32 rn, u32 rm);

/**
 * Emits STR st, [xn, xm, lsl #2].
 * @param b  destination buffer
 * @param st source 32-bit FP register
 * @param rn base register
 * @param rm element index register
 */
fn vex_a64_str_s_reg_lsl2(VexArm64Buf *b, u32 st, u32 rn, u32 rm);

/**
 * Emits LDR st, [xn, #byteOff] (4-byte scaled unsigned offset).
 * @param b       destination buffer
 * @param st      destination 32-bit FP register
 * @param rn      base register
 * @param byteOff 4-byte aligned offset in 0..16380
 */
fn vex_a64_ldr_s(VexArm64Buf *b, u32 st, u32 rn, u32 byteOff);

/**
 * Emits STR st, [xn, #byteOff] (4-byte scaled unsigned offset).
 * @param b       destination buffer
 * @param st      source 32-bit FP register
 * @param rn      base register
 * @param byteOff 4-byte aligned offset in 0..16380
 */
fn vex_a64_str_s(VexArm64Buf *b, u32 st, u32 rn, u32 byteOff);

/**
 * Emits LDP qt1, qt2, [rn], #byteOff (128-bit NEON post-indexed pair load).
 * @param b       destination buffer
 * @param qt1     first vector register
 * @param qt2     second vector register
 * @param rn      base register updated in place
 * @param byteOff signed 16-byte aligned offset in -1024..1008
 */
fn vex_a64_ldp_q_post(VexArm64Buf *b, u32 qt1, u32 qt2, u32 rn, i32 byteOff);

/**
 * Emits STP qt1, qt2, [rn], #byteOff (128-bit NEON post-indexed pair store).
 * @param b       destination buffer
 * @param qt1     first vector register
 * @param qt2     second vector register
 * @param rn      base register updated in place
 * @param byteOff signed 16-byte aligned offset in -1024..1008
 */
fn vex_a64_stp_q_post(VexArm64Buf *b, u32 qt1, u32 qt2, u32 rn, i32 byteOff);

/**
 * Emits FADD vd.4s, vn.4s, vm.4s (four f32 lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn first source vector register
 * @param vm second source vector register
 */
fn vex_a64_fadd_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits FSUB vd.4s, vn.4s, vm.4s (four f32 lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn first source vector register
 * @param vm second source vector register
 */
fn vex_a64_fsub_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits FMUL vd.4s, vn.4s, vm.4s (four f32 lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn first source vector register
 * @param vm second source vector register
 */
fn vex_a64_fmul_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits FDIV vd.4s, vn.4s, vm.4s (four f32 lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn first source vector register
 * @param vm second source vector register
 */
fn vex_a64_fdiv_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits FMLA vd.4s, vn.4s, vm.4s (fused multiply-accumulate, four f32 lanes).
 * @param b  destination buffer
 * @param vd accumulator and destination vector register
 * @param vn first multiplicand vector register
 * @param vm second multiplicand vector register
 */
fn vex_a64_fmla_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits FADDP vd.4s, vn.4s, vm.4s (pairwise float32 sum).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn first source vector register
 * @param vm second source vector register
 */
fn vex_a64_faddp_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

/**
 * Emits FADDP sd, vn.2s (scalar pairwise float32 sum).
 * @param b  destination buffer
 * @param sd destination scalar S register
 * @param vn source vector register
 */
fn vex_a64_faddp_2s(VexArm64Buf *b, u32 sd, u32 vn);

/**
 * Emits DUP vd.4s, vn.s[0] (broadcast low f32 lane into all four lanes).
 * @param b  destination buffer
 * @param vd destination vector register
 * @param vn source vector register
 */
fn vex_a64_dup_4s_s0(VexArm64Buf *b, u32 vd, u32 vn);

/**
 * Emits MLA vd.4s, vn.4s, vm.4s (integer multiply-accumulate, four 32-bit lanes).
 * @param b  destination buffer
 * @param vd accumulator and destination vector register
 * @param vn first multiplicand vector register
 * @param vm second multiplicand vector register
 */
fn vex_a64_mla_4s(VexArm64Buf *b, u32 vd, u32 vn, u32 vm);

#endif
