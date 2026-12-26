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
 * Target operating system for x86-64 native binary emission.
 */
typedef enum VexX64TargetOs {
    VEX_X64_OS_MACOS   = 0,
    VEX_X64_OS_LINUX   = 1,
    VEX_X64_OS_WINDOWS = 2
} VexX64TargetOs;

/**
 * Fixup target classification for rel32 patches inside x86-64 __text / .text.
 */
enum VexX64FixKind {
    VEX_X64_FIX_LABEL                 = 0,
    VEX_X64_FIX_CALL_METHOD           = 1,
    VEX_X64_FIX_CALL_STUB             = 2,
    VEX_X64_FIX_LEA_RODATA            = 3,
    VEX_X64_FIX_LEA_DATA              = 4,
    VEX_X64_FIX_WIN_IAT_GETSTDHANDLE  = 5,
    VEX_X64_FIX_WIN_IAT_WRITEFILE     = 6,
    VEX_X64_FIX_WIN_IAT_VIRTUALALLOC  = 7,
    VEX_X64_FIX_WIN_IAT_EXITPROCESS   = 8
};

/**
 * Built-in runtime stub identifiers emitted at the start of x86-64 text.
 */
enum VexX64StubId {
    VEX_X64_STUB_ALLOC      = 0,
    VEX_X64_STUB_PRINT_STR  = 1,
    VEX_X64_STUB_PRINT_NL   = 2,
    VEX_X64_STUB_PRINT_I64  = 3,
    VEX_X64_STUB_PRINT_BOOL = 4,
    VEX_X64_STUB_I64_TO_STR = 5,
    VEX_X64_STUB_PRINT_U64  = 6,
    VEX_X64_STUB_STR_EQ     = 7,
    VEX_X64_STUB_WRITE_RAW  = 8,
    VEX_X64_STUB_PRINT_F64  = 9,
    VEX_X64_STUB_COUNT      = 10
};

/**
 * Pending rel32 patch entry inside the emitted x86-64 __text buffer.
 *
 * u32 patchOff - byte offset of the rel32 displacement field
 * u32 targetId - label id, method index, stub id, rodata offset, or __DATA offset
 * u8  kind     - VexX64FixKind tag
 */
typedef struct VexX64Fixup {
    u32 patchOff;
    u32 targetId;
    u8  kind;
} VexX64Fixup;

/**
 * Dynamic array of pending rel32 fixups for cross-method, stub, rodata, and __DATA references.
 *
 * VexX64Fixup *items - heap-backed fixup array
 * u32          len   - current entry count
 * u32          cap   - allocated capacity
 * bool         oom   - sticky allocation failure flag
 */
typedef struct VexX64FixList {
    VexX64Fixup *items;
    u32          len;
    u32          cap;
    bool         oom;
} VexX64FixList;

/**
 * Maps a bytecode label id to a byte offset inside __text.
 *
 * u16 labelId - .vexc label id
 * u32 off     - byte offset inside __text
 */
typedef struct VexX64Label {
    u16 labelId;
    u32 off;
} VexX64Label;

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
 * @param off byte offset previously returned by (*b).len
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
void vex_x64_lea_rbp(VexX64Buf *b, u8 dst, i32 disp);
u32  vex_x64_lea_rip_rel32(VexX64Buf *b, u8 dst);
void vex_x64_load_mem64(VexX64Buf *b, u8 dst, u8 base, i32 disp);
void vex_x64_store_mem64(VexX64Buf *b, u8 base, i32 disp, u8 src);
void vex_x64_load_mem32(VexX64Buf *b, u8 dst, u8 base, i32 disp);
void vex_x64_load_mem32_sx(VexX64Buf *b, u8 dst, u8 base, i32 disp);
void vex_x64_store_mem32(VexX64Buf *b, u8 base, i32 disp, u8 src);
void vex_x64_load_mem16(VexX64Buf *b, u8 dst, u8 base, i32 disp);
void vex_x64_load_mem16_sx(VexX64Buf *b, u8 dst, u8 base, i32 disp);
void vex_x64_store_mem16(VexX64Buf *b, u8 base, i32 disp, u8 src);
void vex_x64_load_mem8(VexX64Buf *b, u8 dst, u8 base, i32 disp);
void vex_x64_load_mem8_sx(VexX64Buf *b, u8 dst, u8 base, i32 disp);
void vex_x64_store_mem8(VexX64Buf *b, u8 base, i32 disp, u8 src);
void vex_x64_sub_rsp_imm32(VexX64Buf *b, u32 imm);
void vex_x64_add_rsp_imm32(VexX64Buf *b, u32 imm);
void vex_x64_add_ri32(VexX64Buf *b, u8 dst, i32 imm);
void vex_x64_sub_ri32(VexX64Buf *b, u8 dst, i32 imm);
void vex_x64_cmp_ri32(VexX64Buf *b, u8 reg, i32 imm);
void vex_x64_add_rr(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_sub_rr(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_imul_rr(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_cqo(VexX64Buf *b);
void vex_x64_idiv_r(VexX64Buf *b, u8 divisor);
void vex_x64_div_r(VexX64Buf *b, u8 divisor);
void vex_x64_and_rr(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_or_rr(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_xor_rr(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_neg_r(VexX64Buf *b, u8 dst);
void vex_x64_not_r(VexX64Buf *b, u8 dst);
void vex_x64_shl_cl(VexX64Buf *b, u8 dst);
void vex_x64_shr_cl(VexX64Buf *b, u8 dst);
void vex_x64_sar_cl(VexX64Buf *b, u8 dst);
void vex_x64_cmp_rr(VexX64Buf *b, u8 a, u8 b_reg);
void vex_x64_test_rr(VexX64Buf *b, u8 a, u8 b_reg);
void vex_x64_setcc_al(VexX64Buf *b, u8 cc);
void vex_x64_movzx_rax_al(VexX64Buf *b);
u32  vex_x64_jmp_rel32(VexX64Buf *b);
u32  vex_x64_je_rel32(VexX64Buf *b);
u32  vex_x64_jcc_rel32(VexX64Buf *b, u8 cc);
u32  vex_x64_call_rel32(VexX64Buf *b);
u32  vex_x64_call_mem_rip_rel32(VexX64Buf *b);
void vex_x64_movq_xmm_gpr(VexX64Buf *b, u8 xmm, u8 gpr);
void vex_x64_movq_gpr_xmm(VexX64Buf *b, u8 gpr, u8 xmm);
void vex_x64_addsd(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_subsd(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_mulsd(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_divsd(VexX64Buf *b, u8 dst, u8 src);
void vex_x64_ucomisd(VexX64Buf *b, u8 a, u8 b_xmm);
void vex_x64_cvtsi2sd(VexX64Buf *b, u8 dst_xmm, u8 src_gpr);
void vex_x64_cvttsd2si(VexX64Buf *b, u8 dst_gpr, u8 src_xmm);
void vex_x64_cvtsd2ss(VexX64Buf *b, u8 dst_xmm, u8 src_xmm);
void vex_x64_cvtss2sd(VexX64Buf *b, u8 dst_xmm, u8 src_xmm);
void vex_x64_leave(VexX64Buf *b);
void vex_x64_ret(VexX64Buf *b);
void vex_x64_syscall(VexX64Buf *b);

#endif
