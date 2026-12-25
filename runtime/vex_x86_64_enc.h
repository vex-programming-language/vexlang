#ifndef VEX_X86_64_ENC_H
#define VEX_X86_64_ENC_H

#include "vex_runtime.h"

/**
 * Dynamic byte buffer used to emit raw x86-64 machine code instructions.
 *
 * u8 *data  - heap-backed instruction byte buffer
 * u32 len   - bytes currently emitted
 * u32 cap   - allocated byte capacity
 * bool oom  - sticky allocation failure flag
 */
typedef struct VexX64Buf {
    u8 *data;
    u32 len;
    u32 cap;
    bool oom;
} VexX64Buf;

/**
 * Standard x86-64 general-purpose register indices (0..15).
 */
enum VexX64Reg {
    VEX_X64_RAX = 0,
    VEX_X64_RCX = 1,
    VEX_X64_RDX = 2,
    VEX_X64_RBX = 3,
    VEX_X64_RSP = 4,
    VEX_X64_RBP = 5,
    VEX_X64_RSI = 6,
    VEX_X64_RDI = 7,
    VEX_X64_R8  = 8,
    VEX_X64_R9  = 9,
    VEX_X64_R10 = 10,
    VEX_X64_R11 = 11,
    VEX_X64_R12 = 12,
    VEX_X64_R13 = 13,
    VEX_X64_R14 = 14,
    VEX_X64_R15 = 15
};

/**
 * Initializes an x86-64 byte buffer with the requested initial capacity.
 *
 * @param b   buffer to initialize
 * @param cap initial byte capacity
 */
void vex_x64_buf_init(VexX64Buf *b, u32 cap);

/**
 * Releases memory owned by an x86-64 byte buffer.
 *
 * @param b buffer to release
 */
void vex_x64_buf_free(VexX64Buf *b);

/**
 * Appends a single byte to the buffer.
 *
 * @param b buffer
 * @param v byte value
 */
void vex_x64_emit_u8(VexX64Buf *b, u8 v);

/**
 * Appends a 32-bit little-endian integer to the buffer.
 *
 * @param b buffer
 * @param v 32-bit value
 */
void vex_x64_emit_u32(VexX64Buf *b, u32 v);

/**
 * Appends a 64-bit little-endian integer to the buffer.
 *
 * @param b buffer
 * @param v 64-bit value
 */
void vex_x64_emit_u64(VexX64Buf *b, u64 v);

/**
 * Patches a 32-bit little-endian value at an existing offset.
 *
 * @param b   buffer
 * @param off byte offset previously returned by b->len
 * @param v   replacement 32-bit value
 */
void vex_x64_patch_u32(VexX64Buf *b, u32 off, u32 v);

void vex_x64_push_reg(VexX64Buf *b, u8 reg);
void vex_x64_pop_reg(VexX64Buf *b, u8 reg);
void vex_x64_mov_rr(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_mov_imm64(VexX64Buf *b, u8 dst, u64 imm);
void vex_x64_mov_imm32(VexX64Buf *b, u8 dst, u32 imm);
void vex_x64_load_rbp(VexX64Buf *b, u8 dst, i32 disp);
void vex_x64_store_rbp(VexX64Buf *b, i32 disp, u8 src);
void vex_x64_sub_rsp_imm32(VexX64Buf *b, u32 imm);
void vex_x64_add_rr(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_sub_rr(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_imul_rr(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_cqo(VexX64Buf *b);
void vex_x64_idiv_r(VexX64Buf *b, u8 divisor);
void vex_x64_and_rr(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_or_rr(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_xor_rr(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_neg_r(VexX64Buf *b, u8 dst);
void vex_x64_not_r(VexX64Buf *b, u8 dst);
void vex_x64_shl_cl(VexX64Buf *b, u8 dst);
void vex_x64_sar_cl(VexX64Buf *b, u8 dst);
void vex_x64_cmp_rr(VexX64Buf *b, u8 a, u8 b_reg);
void vex_x64_test_rr(VexX64Buf *b, u8 a, u8 b_reg);
void vex_x64_setcc_al(VexX64Buf *b, u8 cc);
void vex_x64_movzx_rax_al(VexX64Buf *b);
u32  vex_x64_jmp_rel32(VexX64Buf *b);
u32  vex_x64_je_rel32(VexX64Buf *b);
u32  vex_x64_call_rel32(VexX64Buf *b);
void vex_x64_leave(VexX64Buf *b);
void vex_x64_ret(VexX64Buf *b);
void vex_x64_syscall(VexX64Buf *b);

#endif
