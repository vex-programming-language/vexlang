#include "vex_x86_64_enc.h"

#include <stdlib.h>
#include <string.h>

static void vex_x64_reserve(VexX64Buf *b, u32 extra)
{
    if ((*b).oom) {
        return;
    }
    if ((*b).len + extra <= (*b).cap) {
        return;
    }
    u32 ncap = (*b).cap > 0u ? (*b).cap : 256u;
    while (ncap < (*b).len + extra) {
        ncap = ncap * 2u;
    }
    u8 *nd = (u8 *) realloc((*b).data, (size_t) ncap);
    if (!nd) {
        (*b).oom = true;
        return;
    }
    (*b).data = nd;
    (*b).cap = ncap;
}

static u8 vex_x64_rex(bool w, u8 r, u8 x, u8 b_reg)
{
    u8 v = 0x40u;
    if (w) {
        v = (u8) (v | 0x08u);
    }
    if (r >= 8u) {
        v = (u8) (v | 0x04u);
    }
    if (x >= 8u) {
        v = (u8) (v | 0x02u);
    }
    if (b_reg >= 8u) {
        v = (u8) (v | 0x01u);
    }
    return v;
}

void vex_x64_buf_init(VexX64Buf *b, u32 cap)
{
    (*b).data = nullptr;
    (*b).len = 0u;
    (*b).cap = 0u;
    (*b).oom = false;
    if (cap > 0u) {
        vex_x64_reserve(b, cap);
    }
}

void vex_x64_buf_free(VexX64Buf *b)
{
    if ((*b).data) {
        free((*b).data);
    }
    (*b).data = nullptr;
    (*b).len = 0u;
    (*b).cap = 0u;
    (*b).oom = false;
}

void vex_x64_emit_u8(VexX64Buf *b, u8 v)
{
    vex_x64_reserve(b, 1u);
    if ((*b).oom) {
        return;
    }
    (*b).data[(*b).len] = v;
    (*b).len = (*b).len + 1u;
}

void vex_x64_emit_u32(VexX64Buf *b, u32 v)
{
    vex_x64_reserve(b, 4u);
    if ((*b).oom) {
        return;
    }
    (*b).data[(*b).len] = (u8) (v & 0xFFu);
    (*b).data[(*b).len + 1u] = (u8) ((v >> 8u) & 0xFFu);
    (*b).data[(*b).len + 2u] = (u8) ((v >> 16u) & 0xFFu);
    (*b).data[(*b).len + 3u] = (u8) ((v >> 24u) & 0xFFu);
    (*b).len = (*b).len + 4u;
}

void vex_x64_emit_u64(VexX64Buf *b, u64 v)
{
    vex_x64_emit_u32(b, (u32) (v & 0xFFFFFFFFu));
    vex_x64_emit_u32(b, (u32) ((v >> 32u) & 0xFFFFFFFFu));
}

void vex_x64_patch_u32(VexX64Buf *b, u32 off, u32 v)
{
    if ((*b).oom || off + 4u > (*b).len) {
        return;
    }
    (*b).data[off] = (u8) (v & 0xFFu);
    (*b).data[off + 1u] = (u8) ((v >> 8u) & 0xFFu);
    (*b).data[off + 2u] = (u8) ((v >> 16u) & 0xFFu);
    (*b).data[off + 3u] = (u8) ((v >> 24u) & 0xFFu);
}

void vex_x64_push_reg(VexX64Buf *b, u8 reg)
{
    if (reg >= 8u) {
        vex_x64_emit_u8(b, 0x41u);
    }
    vex_x64_emit_u8(b, (u8) (0x50u + (reg & 7u)));
}

void vex_x64_pop_reg(VexX64Buf *b, u8 reg)
{
    if (reg >= 8u) {
        vex_x64_emit_u8(b, 0x41u);
    }
    vex_x64_emit_u8(b, (u8) (0x58u + (reg & 7u)));
}

void vex_x64_mov_rr(VexX64Buf *b, u8 dst, u8 src)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, src, 0u, dst));
    vex_x64_emit_u8(b, 0x89u);
    vex_x64_emit_u8(b, (u8) (0xC0u | ((src & 7u) << 3u) | (dst & 7u)));
}

void vex_x64_mov_imm64(VexX64Buf *b, u8 dst, u64 imm)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, 0u, 0u, dst));
    vex_x64_emit_u8(b, (u8) (0xB8u + (dst & 7u)));
    vex_x64_emit_u64(b, imm);
}

void vex_x64_mov_imm32(VexX64Buf *b, u8 dst, u32 imm)
{
    if (dst >= 8u) {
        vex_x64_emit_u8(b, 0x41u);
    }
    vex_x64_emit_u8(b, (u8) (0xB8u + (dst & 7u)));
    vex_x64_emit_u32(b, imm);
}

void vex_x64_load_rbp(VexX64Buf *b, u8 dst, i32 disp)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, dst, 0u, 5u));
    vex_x64_emit_u8(b, 0x8Bu);
    vex_x64_emit_u8(b, (u8) (0x85u | ((dst & 7u) << 3u)));
    vex_x64_emit_u32(b, (u32) disp);
}

void vex_x64_store_rbp(VexX64Buf *b, i32 disp, u8 src)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, src, 0u, 5u));
    vex_x64_emit_u8(b, 0x89u);
    vex_x64_emit_u8(b, (u8) (0x85u | ((src & 7u) << 3u)));
    vex_x64_emit_u32(b, (u32) disp);
}

void vex_x64_sub_rsp_imm32(VexX64Buf *b, u32 imm)
{
    vex_x64_emit_u8(b, 0x48u);
    vex_x64_emit_u8(b, 0x81u);
    vex_x64_emit_u8(b, 0xECu);
    vex_x64_emit_u32(b, imm);
}

void vex_x64_add_rr(VexX64Buf *b, u8 dst, u8 src)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, src, 0u, dst));
    vex_x64_emit_u8(b, 0x01u);
    vex_x64_emit_u8(b, (u8) (0xC0u | ((src & 7u) << 3u) | (dst & 7u)));
}

void vex_x64_sub_rr(VexX64Buf *b, u8 dst, u8 src)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, src, 0u, dst));
    vex_x64_emit_u8(b, 0x29u);
    vex_x64_emit_u8(b, (u8) (0xC0u | ((src & 7u) << 3u) | (dst & 7u)));
}

void vex_x64_imul_rr(VexX64Buf *b, u8 dst, u8 src)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, dst, 0u, src));
    vex_x64_emit_u8(b, 0x0Fu);
    vex_x64_emit_u8(b, 0xAFu);
    vex_x64_emit_u8(b, (u8) (0xC0u | ((dst & 7u) << 3u) | (src & 7u)));
}

void vex_x64_cqo(VexX64Buf *b)
{
    vex_x64_emit_u8(b, 0x48u);
    vex_x64_emit_u8(b, 0x99u);
}

void vex_x64_idiv_r(VexX64Buf *b, u8 divisor)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, 0u, 0u, divisor));
    vex_x64_emit_u8(b, 0xF7u);
    vex_x64_emit_u8(b, (u8) (0xF8u | (divisor & 7u)));
}

void vex_x64_and_rr(VexX64Buf *b, u8 dst, u8 src)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, src, 0u, dst));
    vex_x64_emit_u8(b, 0x21u);
    vex_x64_emit_u8(b, (u8) (0xC0u | ((src & 7u) << 3u) | (dst & 7u)));
}

void vex_x64_or_rr(VexX64Buf *b, u8 dst, u8 src)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, src, 0u, dst));
    vex_x64_emit_u8(b, 0x09u);
    vex_x64_emit_u8(b, (u8) (0xC0u | ((src & 7u) << 3u) | (dst & 7u)));
}

void vex_x64_xor_rr(VexX64Buf *b, u8 dst, u8 src)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, src, 0u, dst));
    vex_x64_emit_u8(b, 0x31u);
    vex_x64_emit_u8(b, (u8) (0xC0u | ((src & 7u) << 3u) | (dst & 7u)));
}

void vex_x64_neg_r(VexX64Buf *b, u8 dst)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, 0u, 0u, dst));
    vex_x64_emit_u8(b, 0xF7u);
    vex_x64_emit_u8(b, (u8) (0xD8u | (dst & 7u)));
}

void vex_x64_not_r(VexX64Buf *b, u8 dst)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, 0u, 0u, dst));
    vex_x64_emit_u8(b, 0xF7u);
    vex_x64_emit_u8(b, (u8) (0xD0u | (dst & 7u)));
}

void vex_x64_shl_cl(VexX64Buf *b, u8 dst)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, 0u, 0u, dst));
    vex_x64_emit_u8(b, 0xD3u);
    vex_x64_emit_u8(b, (u8) (0xE0u | (dst & 7u)));
}

void vex_x64_sar_cl(VexX64Buf *b, u8 dst)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, 0u, 0u, dst));
    vex_x64_emit_u8(b, 0xD3u);
    vex_x64_emit_u8(b, (u8) (0xF8u | (dst & 7u)));
}

void vex_x64_cmp_rr(VexX64Buf *b, u8 a, u8 b_reg)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, b_reg, 0u, a));
    vex_x64_emit_u8(b, 0x39u);
    vex_x64_emit_u8(b, (u8) (0xC0u | ((b_reg & 7u) << 3u) | (a & 7u)));
}

void vex_x64_test_rr(VexX64Buf *b, u8 a, u8 b_reg)
{
    vex_x64_emit_u8(b, vex_x64_rex(true, b_reg, 0u, a));
    vex_x64_emit_u8(b, 0x85u);
    vex_x64_emit_u8(b, (u8) (0xC0u | ((b_reg & 7u) << 3u) | (a & 7u)));
}

void vex_x64_setcc_al(VexX64Buf *b, u8 cc)
{
    vex_x64_emit_u8(b, 0x0Fu);
    vex_x64_emit_u8(b, (u8) (0x90u | (cc & 0x0Fu)));
    vex_x64_emit_u8(b, 0xC0u);
}

void vex_x64_movzx_rax_al(VexX64Buf *b)
{
    vex_x64_emit_u8(b, 0x48u);
    vex_x64_emit_u8(b, 0x0Fu);
    vex_x64_emit_u8(b, 0xB6u);
    vex_x64_emit_u8(b, 0xC0u);
}

u32 vex_x64_jmp_rel32(VexX64Buf *b)
{
    vex_x64_emit_u8(b, 0xE9u);
    u32 off = (*b).len;
    vex_x64_emit_u32(b, 0u);
    return off;
}

u32 vex_x64_je_rel32(VexX64Buf *b)
{
    vex_x64_emit_u8(b, 0x0Fu);
    vex_x64_emit_u8(b, 0x84u);
    u32 off = (*b).len;
    vex_x64_emit_u32(b, 0u);
    return off;
}

u32 vex_x64_call_rel32(VexX64Buf *b)
{
    vex_x64_emit_u8(b, 0xE8u);
    u32 off = (*b).len;
    vex_x64_emit_u32(b, 0u);
    return off;
}

void vex_x64_leave(VexX64Buf *b)
{
    vex_x64_emit_u8(b, 0xC9u);
}

void vex_x64_ret(VexX64Buf *b)
{
    vex_x64_emit_u8(b, 0xC3u);
}

void vex_x64_syscall(VexX64Buf *b)
{
    vex_x64_emit_u8(b, 0x0Fu);
    vex_x64_emit_u8(b, 0x05u);
}
