#include "emit/emit_air_metallib.h"

#include <stdio.h>
#include <string.h>

/**
 * ============================================================================
 * DEFINITION: VexAirMetallibEmitter
 * ============================================================================
 * Zero-Xcode, zero-clang direct AIR bitcode and macOS MTLB .metallib backend
 * for vexc. Provides an LSB-first LLVM bitstream writer (VexAirBitWriter),
 * a built-in FIPS 180-4 SHA-256 hasher, a Stage B trimmed-.vexc-to-AIR
 * register lowerer (alloca/load/store SSA with AIR math intrinsics, vector
 * extract/insert, constant-buffer uniform byte loads, and multi-block control
 * flow), and an Apple-compatible 88-byte MTLB container packer backed solely
 * by VexCompilerArena.
 * ============================================================================
 */

static readonly u32 AIR_BITCODE_WRAPPER_MAGIC = 0x0B17C0DEu;
static readonly u32 AIR_BLOCK_MODULE          = 8u;
static readonly u32 AIR_BLOCK_CONSTANTS       = 11u;
static readonly u32 AIR_BLOCK_FUNCTION        = 12u;
static readonly u32 AIR_BLOCK_IDENTIFICATION  = 13u;
static readonly u32 AIR_BLOCK_VALUE_SYMTAB    = 14u;
static readonly u32 AIR_BLOCK_METADATA        = 15u;
static readonly u32 AIR_BLOCK_TYPE            = 17u;

static readonly u32 AIR_ABBREV_END_BLOCK      = 0u;
static readonly u32 AIR_ABBREV_ENTER_SUBBLOCK = 1u;
static readonly u32 AIR_ABBREV_UNABBREV       = 3u;

static readonly u32 AIR_TY_VOID               = 0u;
static readonly u32 AIR_TY_I1                 = 1u;
static readonly u32 AIR_TY_I8                 = 2u;
static readonly u32 AIR_TY_I32                = 3u;
static readonly u32 AIR_TY_I64                = 4u;
static readonly u32 AIR_TY_F32                = 5u;
static readonly u32 AIR_TY_VEC4F              = 6u;
static readonly u32 AIR_TY_PTR_C2             = 7u;
static readonly u32 AIR_TY_PTR_TEX2D          = 8u;
static readonly u32 AIR_TY_VEC2I              = 9u;
static readonly u32 AIR_TY_FN_F32_1           = 17u;
static readonly u32 AIR_TY_FN_F32_2           = 18u;
static readonly u32 AIR_TY_FN_READ_TEX2D      = 19u;
static readonly u32 AIR_TY_FN_TEX2D_DIM       = 20u;
static readonly u32 AIR_TY_FN_ENTRY           = 21u;
static readonly u32 AIR_TY_PTR_FN_ENTRY       = 22u;

static readonly u32 AIR_INTRINSIC_COUNT       = 12u;
static readonly u32 AIR_INTR_READ_TEX2D       = 9u;
static readonly u32 AIR_INTR_TEX2D_WIDTH      = 10u;
static readonly u32 AIR_INTR_TEX2D_HEIGHT     = 11u;
static readonly u64 AIR_FMF_FAST              = 0xFEull;
static readonly u64 AIR_CALL_CC_EXPLICIT_TY   = 0x8000ull;
static readonly u64 AIR_CALL_CC_FMF           = 0x28000ull;

static readonly string AIR_INTRINSIC_NAMES[12] = {
    "air.fast_sin.f32",
    "air.fast_cos.f32",
    "air.fast_sqrt.f32",
    "air.fast_tanh.f32",
    "air.fast_fabs.f32",
    "air.fast_floor.f32",
    "air.fast_fmax.f32",
    "air.fast_fmin.f32",
    "air.fast_pow.f32",
    "air.read_texture_2d.v4f32",
    "air.get_width_texture_2d",
    "air.get_height_texture_2d"
};

/**
 * Ensures the bit writer buffer has capacity for at least extra bytes.
 *
 * @param w     active bit writer
 * @param extra additional bytes needed
 * @return true when capacity is available
 */
static bool airWriterReserve(VexAirBitWriter *w, bytes extra)
{
    if (!w || !(*w).arena)
        return false;

    bytes need = (*w).len + extra;
    if (need <= (*w).cap)
        return true;

    bytes nextCap = (*w).cap > 0u ? (*w).cap : 256u;
    while (nextCap < need)
        nextCap = nextCap * 2u;

    u8 *nextBuf = (u8 *) VexCompilerArena_grow((*w).arena, (*w).data, (*w).cap, nextCap);
    if (!nextBuf) {
        (*w).failed = true;
        return false;
    }

    (*w).data = nextBuf;
    (*w).cap = nextCap;
    return true;
}

/**
 * Appends a single committed byte to the bit writer output buffer.
 *
 * @param w active bit writer
 * @param b byte value to append
 */
static fn airWriterPushByte(VexAirBitWriter *w, u8 b)
{
    if (!airWriterReserve(w, 1u))
        return;

    (*w).data[(*w).len] = b;
    (*w).len = (*w).len + 1u;
}

/**
 * Writes a 16-bit unsigned integer in little-endian order into dst.
 *
 * @param dst destination 2-byte slot
 * @param val 16-bit value
 */
static fn airWriteU16Le(u8 *dst, u16 val)
{
    dst[0] = (u8) (val & 0xFFu);
    dst[1] = (u8) ((val >> 8u) & 0xFFu);
}

/**
 * Writes a 32-bit unsigned integer in little-endian order into dst.
 *
 * @param dst destination 4-byte slot
 * @param val 32-bit value
 */
static fn airWriteU32Le(u8 *dst, u32 val)
{
    dst[0] = (u8) (val & 0xFFu);
    dst[1] = (u8) ((val >> 8u) & 0xFFu);
    dst[2] = (u8) ((val >> 16u) & 0xFFu);
    dst[3] = (u8) ((val >> 24u) & 0xFFu);
}

/**
 * Writes a 64-bit unsigned integer in little-endian order into dst.
 *
 * @param dst destination 8-byte slot
 * @param val 64-bit value
 */
static fn airWriteU64Le(u8 *dst, u64 val)
{
    dst[0] = (u8) (val & 0xFFu);
    dst[1] = (u8) ((val >> 8u) & 0xFFu);
    dst[2] = (u8) ((val >> 16u) & 0xFFu);
    dst[3] = (u8) ((val >> 24u) & 0xFFu);
    dst[4] = (u8) ((val >> 32u) & 0xFFu);
    dst[5] = (u8) ((val >> 40u) & 0xFFu);
    dst[6] = (u8) ((val >> 48u) & 0xFFu);
    dst[7] = (u8) ((val >> 56u) & 0xFFu);
}

/**
 * Initializes a VexAirBitWriter backed by arena and emits the 4-byte BC\xC0\xDE magic.
 *
 * @param w     bit writer to initialize
 * @param arena compiler arena for buffer growth
 * @return true on success
 */
bool VexAirBitWriter_init(VexAirBitWriter *w, VexCompilerArena *arena)
{
    if (!w || !arena)
        return false;

    memset(w, 0, sizeof(VexAirBitWriter));
    (*w).arena = arena;
    (*w).abbrevLen = 2u;

    airWriterPushByte(w, (u8) 'B');
    airWriterPushByte(w, (u8) 'C');
    airWriterPushByte(w, (u8) 0xC0u);
    airWriterPushByte(w, (u8) 0xDEu);
    return !(*w).failed;
}

/**
 * Appends the low bitWidth bits of value (LSB-first) to the LLVM bitstream.
 *
 * @param w        active bit writer
 * @param value    bit payload to emit
 * @param bitWidth number of bits to emit (1..32)
 */
fn VexAirBitWriter_writeBits(VexAirBitWriter *w, u32 value, u32 bitWidth)
{
    if (!w || (*w).failed || bitWidth == 0u || bitWidth > 32u)
        return;

    u64 mask = (bitWidth == 32u) ? 0xFFFFFFFFull : ((1ull << bitWidth) - 1ull);
    (*w).bitBuf = (*w).bitBuf | (((u64) value & mask) << (*w).bitCount);
    (*w).bitCount = (*w).bitCount + bitWidth;

    while ((*w).bitCount >= 8u) {
        airWriterPushByte(w, (u8) ((*w).bitBuf & 0xFFu));
        (*w).bitBuf = (*w).bitBuf >> 8u;
        (*w).bitCount = (*w).bitCount - 8u;
    }
}

/**
 * Appends an unsigned variable-bit-rate (VBR) integer to the LLVM bitstream.
 *
 * @param w     active bit writer
 * @param value unsigned 64-bit integer to encode
 * @param width VBR chunk width in bits (must be >= 2)
 */
fn VexAirBitWriter_writeVbr(VexAirBitWriter *w, u64 value, u32 width)
{
    if (!w || (*w).failed || width < 2u || width > 32u)
        return;

    u64 threshold = 1ull << (width - 1u);
    u64 cur = value;
    while (cur >= threshold) {
        u32 chunk = (u32) ((cur & (threshold - 1ull)) | threshold);
        VexAirBitWriter_writeBits(w, chunk, width);
        cur = cur >> (width - 1u);
    }

    VexAirBitWriter_writeBits(w, (u32) cur, width);
}

/**
 * Pads the bitstream with zero bits to the next 32-bit word boundary.
 *
 * @param w active bit writer
 */
fn VexAirBitWriter_align32(VexAirBitWriter *w)
{
    if (!w || (*w).failed)
        return;

    if ((*w).bitCount > 0u) {
        airWriterPushByte(w, (u8) ((*w).bitBuf & 0xFFu));
        (*w).bitBuf = 0u;
        (*w).bitCount = 0u;
    }

    while (((*w).len & 3u) != 0u)
        airWriterPushByte(w, 0u);
}

/**
 * Enters an LLVM bitstream subblock and pushes its length-patch frame.
 *
 * @param w         active bit writer
 * @param blockId   LLVM block ID (e.g. 8 for MODULE_BLOCK)
 * @param abbrevLen abbreviation ID bit width inside the new block (>= 2)
 * @return true on success
 */
bool VexAirBitWriter_enterSubblock(VexAirBitWriter *w, u32 blockId, u32 abbrevLen)
{
    if (!w || (*w).failed || abbrevLen < 2u || (*w).frameDepth >= 16u)
        return false;

    VexAirBitWriter_writeBits(w, AIR_ABBREV_ENTER_SUBBLOCK, (*w).abbrevLen);
    VexAirBitWriter_writeVbr(w, (u64) blockId, 8u);
    VexAirBitWriter_writeVbr(w, (u64) abbrevLen, 4u);
    VexAirBitWriter_align32(w);

    bytes lenOff = (*w).len;
    VexAirBitWriter_writeBits(w, 0u, 32u);

    VexAirBlockFrame *frame = &(*w).frames[(*w).frameDepth];
    (*frame).blockId = blockId;
    (*frame).outerAbbrevLen = (*w).abbrevLen;
    (*frame).lenWordByteOff = lenOff;
    (*w).frameDepth = (*w).frameDepth + 1u;
    (*w).abbrevLen = abbrevLen;
    return !(*w).failed;
}

/**
 * Exits the innermost LLVM bitstream subblock and patches its 32-bit word length.
 *
 * @param w active bit writer
 * @return true on success
 */
bool VexAirBitWriter_exitBlock(VexAirBitWriter *w)
{
    if (!w || (*w).failed || (*w).frameDepth == 0u)
        return false;

    VexAirBitWriter_writeBits(w, AIR_ABBREV_END_BLOCK, (*w).abbrevLen);
    VexAirBitWriter_align32(w);

    (*w).frameDepth = (*w).frameDepth - 1u;
    VexAirBlockFrame *frame = &(*w).frames[(*w).frameDepth];
    bytes bodyBytes = (*w).len - ((*frame).lenWordByteOff + 4u);
    u32 bodyWords = (u32) (bodyBytes / 4u);
    airWriteU32Le((*w).data + (*frame).lenWordByteOff, bodyWords);
    (*w).abbrevLen = (*frame).outerAbbrevLen;
    return !(*w).failed;
}

/**
 * Emits an unabbreviated LLVM bitstream record (abbrev ID 3) with VBR6 operands.
 *
 * @param w        active bit writer
 * @param code     record opcode within the current block
 * @param ops      array of unsigned 64-bit operand values (may be nullptr if opCount == 0)
 * @param opCount  number of operands in ops
 */
fn VexAirBitWriter_emitUnabbrevRecord(VexAirBitWriter *w,
                                      u32 code,
                                      readonly u64 *ops,
                                      bytes opCount)
{
    if (!w || (*w).failed)
        return;

    VexAirBitWriter_writeBits(w, AIR_ABBREV_UNABBREV, (*w).abbrevLen);
    VexAirBitWriter_writeVbr(w, (u64) code, 6u);
    VexAirBitWriter_writeVbr(w, (u64) opCount, 6u);
    for (bytes i = 0u; i < opCount; i++)
        VexAirBitWriter_writeVbr(w, ops[i], 6u);
}

/**
 * Finalizes the raw BC\xC0\xDE bitstream and wraps it in a 20-byte Darwin 0x0B17C0DE header.
 *
 * @param w       active bit writer
 * @param outData receives arena-allocated wrapped bitcode buffer
 * @param outLen  receives wrapped bitcode byte length
 * @return true on success
 */
bool VexAirBitWriter_finishWrapped(VexAirBitWriter *w, u8 **outData, bytes *outLen)
{
    if (!w || !outData || !outLen || (*w).failed || (*w).frameDepth != 0u)
        return false;

    VexAirBitWriter_align32(w);

    bytes total = 20u + (*w).len;
    u8 *wrapped = (u8 *) VexCompilerArena_alloc((*w).arena, total);
    if (!wrapped)
        return false;

    airWriteU32Le(wrapped + 0u, AIR_BITCODE_WRAPPER_MAGIC);
    airWriteU32Le(wrapped + 4u, 0u);
    airWriteU32Le(wrapped + 8u, 20u);
    airWriteU32Le(wrapped + 12u, (u32) (*w).len);
    airWriteU32Le(wrapped + 16u, 0xFFFFFFFFu);
    memcpy(wrapped + 20u, (*w).data, (*w).len);

    *outData = wrapped;
    *outLen = total;
    return true;
}

/**
 * Right-rotates a 32-bit unsigned integer by shift bits.
 *
 * @param x     input 32-bit word
 * @param shift rotation distance in bits (1..31)
 * @return rotated 32-bit word
 */
static u32 airRotr32(u32 x, u32 shift)
{
    return (x >> shift) | (x << (32u - shift));
}

/**
 * Runs one 64-byte FIPS 180-4 SHA-256 compression round into state[8].
 *
 * @param state 8-word SHA-256 hash state
 * @param block 64-byte input message block
 */
static fn airSha256Transform(u32 state[8], readonly u8 block[64])
{
    static readonly u32 K[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };

    u32 w[64];
    for (u32 i = 0u; i < 16u; i++) {
        u32 o = i * 4u;
        w[i] = ((u32) block[o] << 24u) |
               ((u32) block[o + 1u] << 16u) |
               ((u32) block[o + 2u] << 8u) |
               ((u32) block[o + 3u]);
    }

    for (u32 i = 16u; i < 64u; i++) {
        u32 s0 = airRotr32(w[i - 15u], 7u) ^ airRotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
        u32 s1 = airRotr32(w[i - 2u], 17u) ^ airRotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }

    u32 a = state[0];
    u32 b = state[1];
    u32 c = state[2];
    u32 d = state[3];
    u32 e = state[4];
    u32 f = state[5];
    u32 g = state[6];
    u32 h = state[7];

    for (u32 i = 0u; i < 64u; i++) {
        u32 s1 = airRotr32(e, 6u) ^ airRotr32(e, 11u) ^ airRotr32(e, 25u);
        u32 ch = (e & f) ^ ((~e) & g);
        u32 temp1 = h + s1 + ch + K[i] + w[i];
        u32 s0 = airRotr32(a, 2u) ^ airRotr32(a, 13u) ^ airRotr32(a, 22u);
        u32 maj = (a & b) ^ (a & c) ^ (b & c);
        u32 temp2 = s0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state[0] = state[0] + a;
    state[1] = state[1] + b;
    state[2] = state[2] + c;
    state[3] = state[3] + d;
    state[4] = state[4] + e;
    state[5] = state[5] + f;
    state[6] = state[6] + g;
    state[7] = state[7] + h;
}

/**
 * Computes FIPS 180-4 SHA-256 digest of data into a 32-byte output buffer.
 *
 * @param data   input byte buffer
 * @param len    input byte length
 * @param out32  32-byte destination digest buffer
 */
fn vex_air_sha256(readonly u8 *data, bytes len, u8 out32[32])
{
    u32 state[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };

    bytes pos = 0u;
    while (len - pos >= 64u) {
        airSha256Transform(state, data + pos);
        pos = pos + 64u;
    }

    u8 tail[64];
    memset(tail, 0, sizeof(tail));
    bytes rem = len - pos;
    if (rem > 0u && data)
        memcpy(tail, data + pos, rem);

    tail[rem] = 0x80u;
    if (rem >= 56u) {
        airSha256Transform(state, tail);
        memset(tail, 0, sizeof(tail));
    }

    u64 bitLen = (u64) len * 8ull;
    for (u32 i = 0u; i < 8u; i++)
        tail[63u - i] = (u8) ((bitLen >> (i * 8u)) & 0xFFu);

    airSha256Transform(state, tail);

    for (u32 i = 0u; i < 8u; i++) {
        u32 o = i * 4u;
        out32[o] = (u8) ((state[i] >> 24u) & 0xFFu);
        out32[o + 1u] = (u8) ((state[i] >> 16u) & 0xFFu);
        out32[o + 2u] = (u8) ((state[i] >> 8u) & 0xFFu);
        out32[o + 3u] = (u8) (state[i] & 0xFFu);
    }
}

/**
 * Emits an unabbreviated record whose operands are the ASCII bytes of text.
 *
 * @param w    active bit writer
 * @param code record opcode
 * @param text ASCII string slice to encode
 */
static fn airEmitStringRecord(VexAirBitWriter *w, u32 code, VexStr text)
{
    u64 stackOps[128];
    u64 *ops = stackOps;
    if (text.len > 128u) {
        ops = (u64 *) VexCompilerArena_alloc((*w).arena, text.len * sizeof(u64));
        if (!ops) {
            (*w).failed = true;
            return;
        }
    }

    for (bytes i = 0u; i < text.len; i++)
        ops[i] = (u64) (u8) text.data[i];

    VexAirBitWriter_emitUnabbrevRecord(w, code, ops, text.len);
}

/**
 * Emits a VALUE_SYMTAB_BLOCK entry binding valueId to ASCII symbol name.
 *
 * @param w       active bit writer
 * @param valueId module-level value index
 * @param name    ASCII symbol name
 */
static fn airEmitSymtabEntry(VexAirBitWriter *w, u32 valueId, VexStr name)
{
    u64 ops[130];
    bytes n = name.len < 128u ? name.len : 128u;
    ops[0] = (u64) valueId;
    for (bytes i = 0u; i < n; i++)
        ops[1u + i] = (u64) (u8) name.data[i];

    VexAirBitWriter_emitUnabbrevRecord(w, 1u, ops, 1u + n);
}

/**
 * ZigZag encodes a signed 64-bit integer for LLVM CONSTANTS_BLOCK INTEGER records.
 *
 * @param v signed 64-bit value
 * @return ZigZag encoded unsigned 64-bit value
 */
static u64 airEncodeSignedVbr(i64 v)
{
    if (v >= 0)
        return ((u64) v) << 1u;

    u64 mag = (u64) (-(v + 1)) + 1ull;
    return (mag << 1u) | 1ull;
}

/**
 * Maps a VexCompUnit name table index to VexStr safely.
 *
 * @param unit compacted unit
 * @param idx  name table index
 * @return name string slice, or empty VexStr if out of range
 */
static VexStr airNameText(readonly VexCompUnit *unit, u16 idx)
{
    if (!unit || idx >= (*unit).nameCount)
        return VexStr_fromC("");

    return (*unit).names[idx].text;
}

/**
 * Classifies a .vexc type name into VexAirValKind and signedness.
 *
 * @param name       type name string
 * @param isSlice    true if the register is a slice (mapped to constant byte pointer)
 * @param outUnsign  optional pointer set to 1 for unsigned integer types
 * @return corresponding VexAirValKind
 */
static u8 airClassifyType(VexStr name, bool isSlice, u8 *outUnsign)
{
    if (outUnsign)
        *outUnsign = 0u;

    if (isSlice)
        return (u8) VEX_AIR_VK_PTR_C2;

    if (VexStr_equalsC(name, "bool")) {
        if (outUnsign)
            *outUnsign = 1u;

        return (u8) VEX_AIR_VK_I1;
    }

    if (VexStr_equalsC(name, "u8") || VexStr_equalsC(name, "i8") || VexStr_equalsC(name, "char")) {
        if (outUnsign && !VexStr_equalsC(name, "i8"))
            *outUnsign = 1u;

        return (u8) VEX_AIR_VK_I8;
    }

    if (VexStr_equalsC(name, "u32") || VexStr_equalsC(name, "i32") ||
        VexStr_equalsC(name, "u16") || VexStr_equalsC(name, "i16")) {
        if (outUnsign && (VexStr_equalsC(name, "u32") || VexStr_equalsC(name, "u16")))
            *outUnsign = 1u;

        return (u8) VEX_AIR_VK_I32;
    }

    if (VexStr_equalsC(name, "u64") || VexStr_equalsC(name, "i64") || VexStr_equalsC(name, "bytes")) {
        if (outUnsign && !VexStr_equalsC(name, "i64"))
            *outUnsign = 1u;

        return (u8) VEX_AIR_VK_I64;
    }

    if (VexStr_equalsC(name, "f32") || VexStr_equalsC(name, "f64") || VexStr_equalsC(name, "f16"))
        return (u8) VEX_AIR_VK_F32;

    if (VexStr_equalsC(name, "color") || VexStr_equalsC(name, "vec4") ||
        VexStr_equalsC(name, "vec4<f32>"))
        return (u8) VEX_AIR_VK_VEC4F;

    if (VexStr_equalsC(name, "GraphicsImage") ||
        VexStr_equalsC(name, "vex.graphics.GraphicsImage"))
        return (u8) VEX_AIR_VK_TEX2D;

    if (VexStr_equalsC(name, "void"))
        return (u8) VEX_AIR_VK_VOID;

    return (u8) VEX_AIR_VK_I64;
}

/**
 * Returns the fixed LLVM TYPE_BLOCK index for a VexAirValKind value type.
 *
 * @param kind VexAirValKind value
 * @return TYPE_BLOCK index
 */
static u32 airTypeIdxForKind(u8 kind)
{
    switch ((VexAirValKind) kind) {
        case VEX_AIR_VK_VOID:   return AIR_TY_VOID;
        case VEX_AIR_VK_I1:     return AIR_TY_I1;
        case VEX_AIR_VK_I8:     return AIR_TY_I8;
        case VEX_AIR_VK_I32:    return AIR_TY_I32;
        case VEX_AIR_VK_I64:    return AIR_TY_I64;
        case VEX_AIR_VK_F32:    return AIR_TY_F32;
        case VEX_AIR_VK_VEC4F:  return AIR_TY_VEC4F;
        case VEX_AIR_VK_PTR_C2: return AIR_TY_PTR_C2;
        case VEX_AIR_VK_TEX2D:  return AIR_TY_PTR_TEX2D;
    }
    return AIR_TY_I64;
}


/**
 * Registers or finds a deduplicated constant in ctx before emitting CONSTANTS_BLOCK.
 *
 * @param ctx  active lowering context
 * @param kind VexAirValKind of the constant
 * @param bits raw constant bits
 */
static fn airPoolAddConst(VexAirLowerCtx *ctx, u8 kind, u64 bits)
{
    for (u32 i = 0u; i < (*ctx).constCount; i++) {
        if ((*ctx).consts[i].kind == kind && (*ctx).consts[i].bits == bits)
            return;
    }

    if ((*ctx).constCount >= (*ctx).constCap) {
        u32 nextCap = (*ctx).constCap > 0u ? (*ctx).constCap * 2u : 64u;
        (*ctx).consts = (VexAirConstEntry *) VexCompilerArena_grow(
            (*ctx).arena, (*ctx).consts,
            (bytes) (*ctx).constCap * sizeof(VexAirConstEntry),
            (bytes) nextCap * sizeof(VexAirConstEntry));
        if (!(*ctx).consts)
            return;

        (*ctx).constCap = nextCap;
    }

    (*ctx).consts[(*ctx).constCount].kind = kind;
    (*ctx).consts[(*ctx).constCount].bits = bits;
    (*ctx).consts[(*ctx).constCount].valId = 0u;
    (*ctx).constCount = (*ctx).constCount + 1u;
}

/**
 * Looks up the LLVM value ID of a previously pooled constant.
 *
 * @param ctx  active lowering context
 * @param kind VexAirValKind of the constant
 * @param bits raw constant bits
 * @return LLVM value ID (0 if missing)
 */
static u32 airPoolFindConst(readonly VexAirLowerCtx *ctx, u8 kind, u64 bits)
{
    for (u32 i = 0u; i < (*ctx).constCount; i++) {
        if ((*ctx).consts[i].kind == kind && (*ctx).consts[i].bits == bits)
            return (*ctx).consts[i].valId;
    }
    return 0u;
}

/**
 * Converts a .vexc CONST_F64 i64 bit payload into an IEEE 754 float32 bit pattern.
 *
 * @param imm64 raw 64-bit IEEE double bits from VexCompInstr.imm
 * @return 32-bit IEEE float bits
 */
static u32 airImmF64ToF32Bits(i64 imm64)
{
    double d = 0.0;
    memcpy(&d, &imm64, sizeof(double));
    float f = (float) d;
    u32 fbits = 0u;
    memcpy(&fbits, &f, sizeof(u32));
    return fbits;
}

/**
 * Computes the LLVM relative value ID operand for referencing valId at nextValId.
 *
 * @param ctx   active lowering context
 * @param valId absolute LLVM value ID defined earlier in the function or module
 * @return relative value ID operand
 */
static u64 airRelVal(readonly VexAirLowerCtx *ctx, u32 valId)
{
    if ((*ctx).nextValId <= valId)
        return 0ull;

    return (u64) ((*ctx).nextValId - valId);
}

/**
 * Invalidates basic-block-local SSA cache entries at control-flow boundaries
 * while preserving permanent function-wide entries (constants and immutable params).
 *
 * @param ctx active lowering context
 */
static fn airInvalidateBlockSsa(VexAirLowerCtx *ctx)
{
    u16 regCount = (*(*ctx).meth).regCount;
    for (u16 r = 0u; r < regCount; r++) {
        if ((*ctx).regSsaValid[r] == 1u)
            (*ctx).regSsaValid[r] = 0u;
    }
}

/**
 * Records a virtual register read during the SSA liveness pre-scan.
 *
 * @param reg      register being read
 * @param regCount total virtual registers in method
 * @param curBb    active basic block index during scan
 * @param defCount per-register write count
 * @param defBb    basic block index of latest write per register
 * @param crossBb  output flag set to 1 when read crosses a BB boundary
 */
static fn airMarkRegRead(u16 reg,
                         u16 regCount,
                         u32 curBb,
                         readonly u32 *defCount,
                         readonly i32 *defBb,
                         u8 *crossBb)
{
    if (reg >= regCount)
        return;

    if (defCount[reg] == 0u || defBb[reg] != (i32) curBb)
        crossBb[reg] = 1u;
}

/**
 * Records a virtual register write during the SSA liveness pre-scan.
 *
 * @param reg        register being written
 * @param regCount   total virtual registers in method
 * @param curBb      active basic block index during scan
 * @param isConst    true when write is a compile-time constant opcode
 * @param defCount   per-register write count
 * @param defBb      basic block index of latest write per register
 * @param isConstDef output flag set to 1 when latest write is constant
 */
static fn airMarkRegWrite(u16 reg,
                          u16 regCount,
                          u32 curBb,
                          bool isConst,
                          u32 *defCount,
                          i32 *defBb,
                          u8 *isConstDef)
{
    if (reg >= regCount)
        return;

    defCount[reg] = defCount[reg] + 1u;
    defBb[reg] = (i32) curBb;
    isConstDef[reg] = isConst ? 1u : 0u;
}

/**
 * Returns the cached LLVM SSA value for reg, or emits an LLVM LOAD from its alloca slot.
 *
 * @param ctx active lowering context
 * @param reg virtual register index
 * @return LLVM value ID holding the register value
 */
static u32 airLoadReg(VexAirLowerCtx *ctx, u16 reg)
{
    if (reg >= (*(*ctx).meth).regCount)
        return airPoolFindConst(ctx, (u8) VEX_AIR_VK_I64, 0ull);

    if ((*ctx).regKind[reg] == (u8) VEX_AIR_VK_PTR_C2 || (*ctx).regKind[reg] == (u8) VEX_AIR_VK_TEX2D)
        return (*ctx).regAllocaId[reg];

    if ((*ctx).regSsaValid[reg] != 0u)
        return (*ctx).regSsaVal[reg];

    u32 ptrId = (*ctx).regAllocaId[reg];
    u32 tyIdx = airTypeIdxForKind((*ctx).regKind[reg]);
    u64 ops[4] = { airRelVal(ctx, ptrId), (u64) tyIdx, 0ull, 0ull };
    VexAirBitWriter_emitUnabbrevRecord((*ctx).w, 20u, ops, 4u);
    u32 res = (*ctx).nextValId;
    (*ctx).nextValId = (*ctx).nextValId + 1u;
    (*ctx).regSsaVal[reg] = res;
    (*ctx).regSsaValid[reg] = 1u;
    return res;
}

/**
 * Updates the SSA cache for reg and emits an LLVM STORE only when reg requires an alloca.
 *
 * @param ctx   active lowering context
 * @param reg   destination virtual register index
 * @param valId LLVM value ID to store
 */
static fn airStoreReg(VexAirLowerCtx *ctx, u16 reg, u32 valId)
{
    if (reg >= (*(*ctx).meth).regCount)
        return;

    if ((*ctx).regKind[reg] == (u8) VEX_AIR_VK_PTR_C2 || (*ctx).regKind[reg] == (u8) VEX_AIR_VK_TEX2D) {
        (*ctx).regAllocaId[reg] = valId;
        return;
    }

    if ((*ctx).regNeedAlloca[reg] == 0u) {
        if ((*ctx).regSsaValid[reg] != 2u) {
            (*ctx).regSsaVal[reg] = valId;
            (*ctx).regSsaValid[reg] = 1u;
        }
        return;
    }

    (*ctx).regSsaVal[reg] = valId;
    (*ctx).regSsaValid[reg] = 1u;
    u32 ptrId = (*ctx).regAllocaId[reg];
    u64 ops[4] = { airRelVal(ctx, ptrId), airRelVal(ctx, valId), 0ull, 0ull };
    VexAirBitWriter_emitUnabbrevRecord((*ctx).w, 24u, ops, 4u);
}

/**
 * Emits an LLVM CAST instruction converting valId from srcKind to dstKind when needed.
 *
 * @param ctx         active lowering context
 * @param valId       source LLVM value ID
 * @param srcKind     source VexAirValKind
 * @param srcUnsigned non-zero if source integer is unsigned
 * @param dstKind     destination VexAirValKind
 * @param dstUnsigned non-zero if destination integer is unsigned
 * @param isBitcast   true for BITCAST opcode
 * @return LLVM value ID of the converted value
 */
static u32 airEmitCast(VexAirLowerCtx *ctx,
                       u32 valId,
                       u8 srcKind,
                       u8 srcUnsigned,
                       u8 dstKind,
                       u8 dstUnsigned,
                       bool isBitcast)
{
    if (srcKind == dstKind)
        return valId;

    if (srcKind == (u8) VEX_AIR_VK_VEC4F || dstKind == (u8) VEX_AIR_VK_VEC4F ||
        srcKind == (u8) VEX_AIR_VK_PTR_C2 || dstKind == (u8) VEX_AIR_VK_PTR_C2 ||
        srcKind == (u8) VEX_AIR_VK_TEX2D || dstKind == (u8) VEX_AIR_VK_TEX2D ||
        srcKind == (u8) VEX_AIR_VK_VOID || dstKind == (u8) VEX_AIR_VK_VOID)
        return valId;

    u64 castOp = 11ull;
    if (!isBitcast) {
        if (srcKind == (u8) VEX_AIR_VK_F32 &&
            (dstKind == (u8) VEX_AIR_VK_I8 || dstKind == (u8) VEX_AIR_VK_I32 || dstKind == (u8) VEX_AIR_VK_I64)) {
            castOp = dstUnsigned ? 3ull : 4ull;
        } else if ((srcKind == (u8) VEX_AIR_VK_I1 || srcKind == (u8) VEX_AIR_VK_I8 ||
                    srcKind == (u8) VEX_AIR_VK_I32 || srcKind == (u8) VEX_AIR_VK_I64) &&
                   dstKind == (u8) VEX_AIR_VK_F32) {
            castOp = srcUnsigned ? 5ull : 6ull;
        } else if (srcKind > dstKind) {
            castOp = 0ull;
        } else {
            castOp = srcUnsigned ? 1ull : 2ull;
        }
    }

    u64 ops[3] = { airRelVal(ctx, valId), (u64) airTypeIdxForKind(dstKind), castOp };
    VexAirBitWriter_emitUnabbrevRecord((*ctx).w, 3u, ops, 3u);
    u32 res = (*ctx).nextValId;
    (*ctx).nextValId = (*ctx).nextValId + 1u;
    return res;
}

/**
 * Maps a Math.<name> method name to its AIR intrinsic index (0..8), or -1 if unknown.
 *
 * @param fnName method name string
 * @return intrinsic index 0..8, or -1
 */
static i32 airMatchMathIntrinsic(VexStr fnName)
{
    if (VexStr_equalsC(fnName, "sin"))
        return 0;

    if (VexStr_equalsC(fnName, "cos"))
        return 1;

    if (VexStr_equalsC(fnName, "sqrt"))
        return 2;

    if (VexStr_equalsC(fnName, "tanh"))
        return 3;

    if (VexStr_equalsC(fnName, "abs") || VexStr_equalsC(fnName, "fabs"))
        return 4;

    if (VexStr_equalsC(fnName, "floor"))
        return 5;

    if (VexStr_equalsC(fnName, "max") || VexStr_equalsC(fnName, "fmax"))
        return 6;

    if (VexStr_equalsC(fnName, "min") || VexStr_equalsC(fnName, "fmin"))
        return 7;

    if (VexStr_equalsC(fnName, "pow"))
        return 8;

    return -1;
}

/**
 * Emits a structurally valid Stage A Darwin-wrapped AIR bitcode module for a minimal
 * constant-color fragment entry point.
 *
 * @param arena      compiler arena for output allocation
 * @param entryName  Metal fragment entry point symbol name
 * @param outData    receives wrapped bitcode bytes
 * @param outLen     receives wrapped bitcode byte length
 * @return true on success
 */
bool vex_air_emit_minimal_fragment_bc(VexCompilerArena *arena,
                                      VexStr entryName,
                                      u8 **outData,
                                      bytes *outLen)
{
    if (!arena || entryName.len == 0u || !outData || !outLen)
        return false;

    VexAirBitWriter w;
    if (!VexAirBitWriter_init(&w, arena))
        return false;

    if (!VexAirBitWriter_enterSubblock(&w, AIR_BLOCK_IDENTIFICATION, 4u))
        return false;

    airEmitStringRecord(&w, 1u, VexStr_fromC("Apple metal version 32023.850 (vexlang-air-stageB)"));
    u64 epochOp[1] = { 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 2u, epochOp, 1u);
    if (!VexAirBitWriter_exitBlock(&w))
        return false;

    if (!VexAirBitWriter_enterSubblock(&w, AIR_BLOCK_MODULE, 4u))
        return false;

    u64 versionOp[1] = { 1ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 1u, versionOp, 1u);
    airEmitStringRecord(&w, 2u, VexStr_fromC("air64-apple-macosx15.0.0"));
    airEmitStringRecord(&w, 3u, VexStr_fromC("e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"));

    if (!VexAirBitWriter_enterSubblock(&w, AIR_BLOCK_TYPE, 4u))
        return false;

    u64 numTypes[1] = { 5ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 1u, numTypes, 1u);
    VexAirBitWriter_emitUnabbrevRecord(&w, 2u, nullptr, 0u);
    VexAirBitWriter_emitUnabbrevRecord(&w, 3u, nullptr, 0u);
    u64 vec4Ops[2] = { 4ull, 1ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 12u, vec4Ops, 2u);
    u64 fnTypeOps[2] = { 0ull, 2ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnTypeOps, 2u);
    VexAirBitWriter_emitUnabbrevRecord(&w, 16u, nullptr, 0u);
    if (!VexAirBitWriter_exitBlock(&w))
        return false;

    u64 fnDeclOps[8] = { 3ull, 0ull, 0ull, 0ull, 0ull, 0ull, 0ull, 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, fnDeclOps, 8u);

    if (!VexAirBitWriter_enterSubblock(&w, AIR_BLOCK_VALUE_SYMTAB, 4u))
        return false;

    airEmitSymtabEntry(&w, 0u, entryName);
    if (!VexAirBitWriter_exitBlock(&w))
        return false;

    if (!VexAirBitWriter_enterSubblock(&w, AIR_BLOCK_FUNCTION, 4u))
        return false;

    u64 numBlocks[1] = { 1ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 1u, numBlocks, 1u);

    if (!VexAirBitWriter_enterSubblock(&w, AIR_BLOCK_CONSTANTS, 4u))
        return false;

    u64 setTypeFloat[1] = { 1ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 1u, setTypeFloat, 1u);
    u64 floatOne[1] = { 0x3F800000ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 6u, floatOne, 1u);
    u64 setTypeVec4[1] = { 2ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 1u, setTypeVec4, 1u);
    u64 vecSplat[4] = { 1ull, 1ull, 1ull, 1ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 7u, vecSplat, 4u);
    if (!VexAirBitWriter_exitBlock(&w))
        return false;

    u64 retOps[1] = { 1ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 10u, retOps, 1u);
    if (!VexAirBitWriter_exitBlock(&w))
        return false;

    if (!VexAirBitWriter_enterSubblock(&w, AIR_BLOCK_METADATA, 4u))
        return false;

    airEmitStringRecord(&w, 1u, VexStr_fromC("air.fragment"));
    airEmitStringRecord(&w, 1u, VexStr_fromC("air.version"));
    airEmitStringRecord(&w, 1u, VexStr_fromC("air.language_version"));
    if (!VexAirBitWriter_exitBlock(&w))
        return false;

    if (!VexAirBitWriter_exitBlock(&w))
        return false;

    return VexAirBitWriter_finishWrapped(&w, outData, outLen);
}

/**
 * Lowers a trimmed #discrete VexCompMethod directly into Darwin-wrapped AIR bitcode.
 *
 * @param arena      compiler arena for output and scratch allocation
 * @param unit       owning compacted .vexc unit
 * @param meth       trimmed #discrete method to lower
 * @param entryName  Metal entry point symbol name
 * @param stage      target Metal pipeline stage
 * @param outData    receives Darwin-wrapped AIR bitcode bytes
 * @param outLen     receives wrapped bitcode byte length
 * @return true on success
 */
bool vex_air_emit_discrete_method_bc(VexCompilerArena *arena,
                                     readonly VexCompUnit *unit,
                                     readonly VexCompMethod *meth,
                                     VexStr entryName,
                                     VexAirStage stage,
                                     u8 **outData,
                                     bytes *outLen)
{
    if (!arena || !unit || !meth || entryName.len == 0u || !outData || !outLen)
        return false;

    VexAirBitWriter w;
    if (!VexAirBitWriter_init(&w, arena))
        return false;

    VexAirLowerCtx ctx;
    memset(&ctx, 0, sizeof(VexAirLowerCtx));
    ctx.w = &w;
    ctx.arena = arena;
    ctx.unit = unit;
    ctx.meth = meth;

    u16 regCount = (*meth).regCount;
    ctx.regAllocaId = (u32 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u) * sizeof(u32));
    ctx.regKind = (u8 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u));
    ctx.regUnsigned = (u8 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u));
    ctx.regNeedAlloca = (u8 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u));
    ctx.regSsaVal = (u32 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u) * sizeof(u32));
    ctx.regSsaValid = (u8 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u));
    if (!ctx.regAllocaId || !ctx.regKind || !ctx.regUnsigned ||
        !ctx.regNeedAlloca || !ctx.regSsaVal || !ctx.regSsaValid)
        return false;

    memset(ctx.regAllocaId, 0, (bytes) (regCount + 1u) * sizeof(u32));
    memset(ctx.regKind, 0, (bytes) (regCount + 1u));
    memset(ctx.regUnsigned, 0, (bytes) (regCount + 1u));
    memset(ctx.regNeedAlloca, 0, (bytes) (regCount + 1u));
    memset(ctx.regSsaVal, 0, (bytes) (regCount + 1u) * sizeof(u32));
    memset(ctx.regSsaValid, 0, (bytes) (regCount + 1u));

    for (u16 r = 0u; r < regCount; r++) {
        VexStr tname = airNameText(unit, (*meth).regTypes[r].typeIdx);
        bool isSlice = (*meth).regTypes[r].isSlice;
        if (r < (*meth).paramCount && (*meth).params[r].isSlice)
            isSlice = true;

        if (r < (*meth).paramCount && VexStr_equalsC(tname, "u8"))
            isSlice = true;

        ctx.regKind[r] = airClassifyType(tname, isSlice, &ctx.regUnsigned[r]);
    }

    for (u32 pass = 0u; pass < 4u; pass++) {
        bool changed = false;
        for (u32 i = 0u; i < (*meth).instrCount; i++) {
            VexCompInstr ins = (*meth).instrs[i];
            if (ins.dst >= regCount)
                continue;

            u8 op = ins.op;
            u8 cur = ctx.regKind[ins.dst];
            u8 next = cur;
            if (op == (u8) VEX_OP_GET_FIELD) {
                if (ins.a < regCount && ctx.regKind[ins.a] == (u8) VEX_AIR_VK_VEC4F)
                    next = (u8) VEX_AIR_VK_F32;
            } else if (op == (u8) VEX_OP_CONST_F64) {
                next = (u8) VEX_AIR_VK_F32;
            } else if (op == (u8) VEX_OP_CONST_BOOL || op == (u8) VEX_OP_CMP_EQ ||
                       op == (u8) VEX_OP_CMP_NEQ || op == (u8) VEX_OP_CMP_LT ||
                       op == (u8) VEX_OP_CMP_LTE || op == (u8) VEX_OP_CMP_GT ||
                       op == (u8) VEX_OP_CMP_GTE) {
                next = (u8) VEX_AIR_VK_I1;
            } else if (op == (u8) VEX_OP_CALL_CLASS) {
                VexStr fnName = airNameText(unit, ins.b);
                if (VexStr_equalsC(fnName, "getColor") || VexStr_equalsC(fnName, "sample"))
                    next = (u8) VEX_AIR_VK_VEC4F;
                else if (VexStr_equalsC(fnName, "clamp") || airMatchMathIntrinsic(fnName) >= 0)
                    next = (u8) VEX_AIR_VK_F32;
            } else if (op == (u8) VEX_OP_CALL_LOCAL) {
                VexStr fnName = airNameText(unit, ins.a);
                if (VexStr_equalsC(fnName, "color") || VexStr_equalsC(fnName, "vec4"))
                    next = (u8) VEX_AIR_VK_VEC4F;
            } else if (op == (u8) VEX_OP_ADD || op == (u8) VEX_OP_SUB ||
                       op == (u8) VEX_OP_MUL || op == (u8) VEX_OP_DIV ||
                       op == (u8) VEX_OP_MOD) {
                bool aIsF = (ins.a < regCount && ctx.regKind[ins.a] == (u8) VEX_AIR_VK_F32);
                bool bIsF = (ins.b < regCount && ctx.regKind[ins.b] == (u8) VEX_AIR_VK_F32);
                if (aIsF || bIsF)
                    next = (u8) VEX_AIR_VK_F32;
            } else if (op == (u8) VEX_OP_NEG) {
                if (ins.a < regCount && ctx.regKind[ins.a] == (u8) VEX_AIR_VK_F32)
                    next = (u8) VEX_AIR_VK_F32;
            } else if (op == (u8) VEX_OP_MOV && (*meth).regTypes[ins.dst].typeIdx == 0u) {
                if (ins.a < regCount)
                    next = ctx.regKind[ins.a];
            }

            if (next != cur) {
                ctx.regKind[ins.dst] = next;
                changed = true;
            }
        }
        if (!changed)
            break;
    }

    u32 maxLbl = 1u;
    for (u32 i = 0u; i < (*meth).instrCount; i++) {
        if ((*meth).instrs[i].op == (u8) VEX_OP_LABEL) {
            u32 lid = (u32) (*meth).instrs[i].dst;
            if (lid + 1u > maxLbl)
                maxLbl = lid + 1u;
        }
    }

    ctx.maxLabel = maxLbl;
    ctx.labelToBb = (u32 *) VexCompilerArena_alloc(arena, (bytes) maxLbl * sizeof(u32));
    if (!ctx.labelToBb)
        return false;

    memset(ctx.labelToBb, 0, (bytes) maxLbl * sizeof(u32));
    ctx.bbCount = 1u;
    for (u32 i = 0u; i < (*meth).instrCount; i++) {
        u8 op = (*meth).instrs[i].op;
        if (op == (u8) VEX_OP_LABEL) {
            u32 lid = (u32) (*meth).instrs[i].dst;
            ctx.labelToBb[lid] = ctx.bbCount;
            ctx.bbCount = ctx.bbCount + 1u;
        } else if (op == (u8) VEX_OP_BR_IF_FALSE) {
            ctx.bbCount = ctx.bbCount + 1u;
        }
    }

    airPoolAddConst(&ctx, (u8) VEX_AIR_VK_I1, 0ull);
    airPoolAddConst(&ctx, (u8) VEX_AIR_VK_I1, 1ull);
    airPoolAddConst(&ctx, (u8) VEX_AIR_VK_I8, 0ull);
    airPoolAddConst(&ctx, (u8) VEX_AIR_VK_I32, 0ull);
    airPoolAddConst(&ctx, (u8) VEX_AIR_VK_I32, 1ull);
    airPoolAddConst(&ctx, (u8) VEX_AIR_VK_I32, 2ull);
    airPoolAddConst(&ctx, (u8) VEX_AIR_VK_I32, 3ull);
    airPoolAddConst(&ctx, (u8) VEX_AIR_VK_I64, 0ull);
    airPoolAddConst(&ctx, (u8) VEX_AIR_VK_I64, 1ull);
    airPoolAddConst(&ctx, (u8) VEX_AIR_VK_I64, 0xFFFFFFFFFFFFFFFFull);
    airPoolAddConst(&ctx, (u8) VEX_AIR_VK_F32, 0ull);
    airPoolAddConst(&ctx, (u8) VEX_AIR_VK_F32, 0x3F800000ull);

    for (u32 i = 0u; i < (*meth).instrCount; i++) {
        VexCompInstr ins = (*meth).instrs[i];
        if (ins.op == (u8) VEX_OP_CONST_I64) {
            u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : (u8) VEX_AIR_VK_I64;
            if (dk == (u8) VEX_AIR_VK_F32) {
                float f = (float) ins.imm;
                u32 fb = 0u;
                memcpy(&fb, &f, sizeof(u32));
                airPoolAddConst(&ctx, (u8) VEX_AIR_VK_F32, (u64) fb);
            } else {
                airPoolAddConst(&ctx, dk, (u64) ins.imm);
            }
        } else if (ins.op == (u8) VEX_OP_CONST_F64) {
            u32 fb = airImmF64ToF32Bits(ins.imm);
            airPoolAddConst(&ctx, (u8) VEX_AIR_VK_F32, (u64) fb);
        } else if (ins.op == (u8) VEX_OP_CONST_BOOL) {
            airPoolAddConst(&ctx, (u8) VEX_AIR_VK_I1, ins.imm != 0 ? 1ull : 0ull);
        }
    }

    if (!VexAirBitWriter_enterSubblock(&w, AIR_BLOCK_IDENTIFICATION, 4u))
        return false;

    airEmitStringRecord(&w, 1u, VexStr_fromC("Apple metal version 32023.850 (vexlang-air-stageB)"));
    u64 epochOp[1] = { 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 2u, epochOp, 1u);
    if (!VexAirBitWriter_exitBlock(&w))
        return false;

    if (!VexAirBitWriter_enterSubblock(&w, AIR_BLOCK_MODULE, 4u))
        return false;

    u64 versionOp[1] = { 1ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 1u, versionOp, 1u);
    airEmitStringRecord(&w, 2u, VexStr_fromC("air64-apple-macosx15.0.0"));
    airEmitStringRecord(&w, 3u, VexStr_fromC("e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"));

    if (!VexAirBitWriter_enterSubblock(&w, AIR_BLOCK_TYPE, 4u))
        return false;

    u64 numTypes[1] = { 24ull };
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
    u64 vec4Ops[2] = { 4ull, (u64) AIR_TY_F32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 12u, vec4Ops, 2u);
    u64 ptrC2[2] = { (u64) AIR_TY_I8, 2ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, ptrC2, 2u);
    u64 ptrTex2d[2] = { (u64) AIR_TY_I8, 1ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, ptrTex2d, 2u);
    u64 vec2IOps[2] = { 2ull, (u64) AIR_TY_I32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 12u, vec2IOps, 2u);
    u64 vec2FOps[2] = { 2ull, (u64) AIR_TY_F32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 12u, vec2FOps, 2u);
    u64 ptrI1[2] = { (u64) AIR_TY_I1, 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, ptrI1, 2u);
    u64 ptrI8[2] = { (u64) AIR_TY_I8, 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, ptrI8, 2u);
    u64 ptrI32[2] = { (u64) AIR_TY_I32, 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, ptrI32, 2u);
    u64 ptrI64[2] = { (u64) AIR_TY_I64, 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, ptrI64, 2u);
    u64 ptrF32[2] = { (u64) AIR_TY_F32, 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, ptrF32, 2u);
    u64 ptrVec4[2] = { (u64) AIR_TY_VEC4F, 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, ptrVec4, 2u);
    u64 fnF32_1[3] = { 0ull, (u64) AIR_TY_F32, (u64) AIR_TY_F32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnF32_1, 3u);
    u64 fnF32_2[4] = { 0ull, (u64) AIR_TY_F32, (u64) AIR_TY_F32, (u64) AIR_TY_F32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnF32_2, 4u);
    u64 fnReadTex2d[5] = { 0ull, (u64) AIR_TY_VEC4F, (u64) AIR_TY_PTR_TEX2D, (u64) AIR_TY_VEC2I, (u64) AIR_TY_I32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnReadTex2d, 5u);
    u64 fnTex2dDim[4] = { 0ull, (u64) AIR_TY_I32, (u64) AIR_TY_PTR_TEX2D, (u64) AIR_TY_I32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, fnTex2dDim, 4u);

    u8 retKind = airClassifyType(airNameText(unit, (*meth).retTypeIdx), (*meth).retIsSlice, nullptr);
    u64 entryFnOps[12];
    entryFnOps[0] = 0ull;
    entryFnOps[1] = (u64) airTypeIdxForKind(retKind);
    u16 emitParams = (*meth).paramCount < 8u ? (*meth).paramCount : 8u;
    for (u16 p = 0u; p < emitParams; p++)
        entryFnOps[2u + p] = (u64) airTypeIdxForKind(ctx.regKind[p]);

    VexAirBitWriter_emitUnabbrevRecord(&w, 21u, entryFnOps, (bytes) (2u + emitParams));
    u64 ptrFnEntry[2] = { (u64) AIR_TY_FN_ENTRY, 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, ptrFnEntry, 2u);
    VexAirBitWriter_emitUnabbrevRecord(&w, 16u, nullptr, 0u);
    if (!VexAirBitWriter_exitBlock(&w))
        return false;

    for (u32 k = 0u; k < AIR_INTRINSIC_COUNT; k++) {
        u32 fty = AIR_TY_FN_F32_1;
        if (k < 6u)
            fty = AIR_TY_FN_F32_1;
        else if (k < 9u)
            fty = AIR_TY_FN_F32_2;
        else if (k == AIR_INTR_READ_TEX2D)
            fty = AIR_TY_FN_READ_TEX2D;
        else
            fty = AIR_TY_FN_TEX2D_DIM;

        u64 declOps[8] = { (u64) fty, 0ull, 1ull, 0ull, 0ull, 0ull, 0ull, 0ull };
        VexAirBitWriter_emitUnabbrevRecord(&w, 8u, declOps, 8u);
    }

    u64 entryDeclOps[8] = { (u64) AIR_TY_FN_ENTRY, 0ull, 0ull, 0ull, 0ull, 0ull, 0ull, 0ull };
    VexAirBitWriter_emitUnabbrevRecord(&w, 8u, entryDeclOps, 8u);

    if (!VexAirBitWriter_enterSubblock(&w, AIR_BLOCK_VALUE_SYMTAB, 4u))
        return false;

    for (u32 k = 0u; k < AIR_INTRINSIC_COUNT; k++)
        airEmitSymtabEntry(&w, k, VexStr_fromC(AIR_INTRINSIC_NAMES[k]));

    airEmitSymtabEntry(&w, AIR_INTRINSIC_COUNT, entryName);
    if (!VexAirBitWriter_exitBlock(&w))
        return false;

    if (!VexAirBitWriter_enterSubblock(&w, AIR_BLOCK_FUNCTION, 4u))
        return false;

    u64 numBlocks[1] = { (u64) ctx.bbCount };
    VexAirBitWriter_emitUnabbrevRecord(&w, 1u, numBlocks, 1u);

    ctx.nextValId = AIR_INTRINSIC_COUNT + 1u + (u32) emitParams;

    if (!VexAirBitWriter_enterSubblock(&w, AIR_BLOCK_CONSTANTS, 4u))
        return false;

    u32 curTy = 0xFFFFFFFFu;
    for (u32 ci = 0u; ci < ctx.constCount; ci++) {
        u8 ck = ctx.consts[ci].kind;
        u32 tyIdx = airTypeIdxForKind(ck);
        if (tyIdx != curTy) {
            u64 setTy[1] = { (u64) tyIdx };
            VexAirBitWriter_emitUnabbrevRecord(&w, 1u, setTy, 1u);
            curTy = tyIdx;
        }
        if (ck == (u8) VEX_AIR_VK_F32) {
            u64 fop[1] = { ctx.consts[ci].bits & 0xFFFFFFFFull };
            VexAirBitWriter_emitUnabbrevRecord(&w, 6u, fop, 1u);
        } else {
            u64 iop[1] = { airEncodeSignedVbr((i64) ctx.consts[ci].bits) };
            VexAirBitWriter_emitUnabbrevRecord(&w, 4u, iop, 1u);
        }
        ctx.consts[ci].valId = ctx.nextValId;
        ctx.nextValId = ctx.nextValId + 1u;
    }

    u64 setVecTy[1] = { (u64) AIR_TY_VEC4F };
    VexAirBitWriter_emitUnabbrevRecord(&w, 1u, setVecTy, 1u);
    VexAirBitWriter_emitUnabbrevRecord(&w, 2u, nullptr, 0u);
    ctx.zeroVec4ValId = ctx.nextValId;
    ctx.nextValId = ctx.nextValId + 1u;

    u64 setVec2ITy[1] = { (u64) AIR_TY_VEC2I };
    VexAirBitWriter_emitUnabbrevRecord(&w, 1u, setVec2ITy, 1u);
    VexAirBitWriter_emitUnabbrevRecord(&w, 2u, nullptr, 0u);
    ctx.zeroVec2IValId = ctx.nextValId;
    ctx.nextValId = ctx.nextValId + 1u;

    if (!VexAirBitWriter_exitBlock(&w))
        return false;

    u32 *defCount = (u32 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u) * sizeof(u32));
    i32 *defBb = (i32 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u) * sizeof(i32));
    u8 *crossBb = (u8 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u));
    u8 *isConstDef = (u8 *) VexCompilerArena_alloc(arena, (bytes) (regCount + 1u));
    if (!defCount || !defBb || !crossBb || !isConstDef)
        return false;

    memset(defCount, 0, (bytes) (regCount + 1u) * sizeof(u32));
    memset(crossBb, 0, (bytes) (regCount + 1u));
    memset(isConstDef, 0, (bytes) (regCount + 1u));
    for (u16 r = 0u; r < regCount; r++)
        defBb[r] = -1;

    u32 scanBb = 0u;
    for (u32 i = 0u; i < (*meth).instrCount; i++) {
        VexCompInstr ins = (*meth).instrs[i];
        u8 op = ins.op;
        if (op == (u8) VEX_OP_LABEL) {
            scanBb = ctx.labelToBb[ins.dst];
            continue;
        }
        if (op == (u8) VEX_OP_NOP || op == (u8) VEX_OP_JMP || op == (u8) VEX_OP_RET_VOID)
            continue;

        if (op == (u8) VEX_OP_CONST_I64 || op == (u8) VEX_OP_CONST_F64 || op == (u8) VEX_OP_CONST_BOOL) {
            airMarkRegWrite(ins.dst, regCount, scanBb, true, defCount, defBb, isConstDef);
        } else if (op == (u8) VEX_OP_MOV || op == (u8) VEX_OP_CAST || op == (u8) VEX_OP_BITCAST ||
                   op == (u8) VEX_OP_NEG || op == (u8) VEX_OP_NOT || op == (u8) VEX_OP_BNOT ||
                   op == (u8) VEX_OP_GET_FIELD) {
            airMarkRegRead(ins.a, regCount, scanBb, defCount, defBb, crossBb);
            airMarkRegWrite(ins.dst, regCount, scanBb, false, defCount, defBb, isConstDef);
        } else if (op == (u8) VEX_OP_ADD || op == (u8) VEX_OP_SUB || op == (u8) VEX_OP_MUL ||
                   op == (u8) VEX_OP_DIV || op == (u8) VEX_OP_MOD || op == (u8) VEX_OP_BAND ||
                   op == (u8) VEX_OP_BOR || op == (u8) VEX_OP_BXOR || op == (u8) VEX_OP_SHL ||
                   op == (u8) VEX_OP_SHR || op == (u8) VEX_OP_CMP_EQ || op == (u8) VEX_OP_CMP_NEQ ||
                   op == (u8) VEX_OP_CMP_LT || op == (u8) VEX_OP_CMP_LTE || op == (u8) VEX_OP_CMP_GT ||
                   op == (u8) VEX_OP_CMP_GTE || op == (u8) VEX_OP_INDEX_GET) {
            airMarkRegRead(ins.a, regCount, scanBb, defCount, defBb, crossBb);
            airMarkRegRead(ins.b, regCount, scanBb, defCount, defBb, crossBb);
            airMarkRegWrite(ins.dst, regCount, scanBb, false, defCount, defBb, isConstDef);
        } else if (op == (u8) VEX_OP_ALLOC_OBJ) {
            airMarkRegWrite(ins.dst, regCount, scanBb, false, defCount, defBb, isConstDef);
        } else if (op == (u8) VEX_OP_SET_FIELD) {
            airMarkRegRead(ins.dst, regCount, scanBb, defCount, defBb, crossBb);
            airMarkRegRead(ins.a, regCount, scanBb, defCount, defBb, crossBb);
            airMarkRegWrite(ins.dst, regCount, scanBb, false, defCount, defBb, isConstDef);
        } else if (op == (u8) VEX_OP_ARG || op == (u8) VEX_OP_RET) {
            airMarkRegRead(ins.a, regCount, scanBb, defCount, defBb, crossBb);
        } else if (op == (u8) VEX_OP_CALL_CLASS || op == (u8) VEX_OP_CALL_LOCAL) {
            airMarkRegWrite(ins.dst, regCount, scanBb, false, defCount, defBb, isConstDef);
        } else if (op == (u8) VEX_OP_BR_IF_FALSE) {
            airMarkRegRead(ins.a, regCount, scanBb, defCount, defBb, crossBb);
            scanBb = scanBb + 1u;
        }
    }

    u32 oneI32Id = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_I32, 1ull);
    for (u16 r = 0u; r < regCount; r++) {
        if (ctx.regKind[r] == (u8) VEX_AIR_VK_PTR_C2 || ctx.regKind[r] == (u8) VEX_AIR_VK_TEX2D) {
            if (r < emitParams)
                ctx.regAllocaId[r] = AIR_INTRINSIC_COUNT + 1u + (u32) r;

            continue;
        }

        if (ctx.regKind[r] == (u8) VEX_AIR_VK_VOID)
            continue;

        if (r < emitParams) {
            if (defCount[r] == 0u) {
                ctx.regNeedAlloca[r] = 0u;
                ctx.regSsaVal[r] = AIR_INTRINSIC_COUNT + 1u + (u32) r;
                ctx.regSsaValid[r] = 2u;
                continue;
            }
            ctx.regNeedAlloca[r] = 1u;
        } else if (defCount[r] == 1u && (isConstDef[r] != 0u || crossBb[r] == 0u)) {
            ctx.regNeedAlloca[r] = 0u;
            continue;
        } else if (defCount[r] == 0u) {
            ctx.regNeedAlloca[r] = 0u;
            continue;
        } else {
            ctx.regNeedAlloca[r] = 1u;
        }

        u32 elemTy = airTypeIdxForKind(ctx.regKind[r]);
        u64 allocaOps[4] = { (u64) elemTy, (u64) AIR_TY_I32, (u64) oneI32Id, 64ull };
        VexAirBitWriter_emitUnabbrevRecord(&w, 19u, allocaOps, 4u);
        ctx.regAllocaId[r] = ctx.nextValId;
        ctx.nextValId = ctx.nextValId + 1u;
    }

    for (u32 i = 0u; i < (*meth).instrCount; i++) {
        VexCompInstr ins = (*meth).instrs[i];
        if (ins.dst >= regCount || ctx.regNeedAlloca[ins.dst] != 0u || defCount[ins.dst] != 1u || isConstDef[ins.dst] == 0u)
            continue;

        u32 cid = 0u;
        if (ins.op == (u8) VEX_OP_CONST_I64) {
            u8 dk = ctx.regKind[ins.dst];
            if (dk == (u8) VEX_AIR_VK_F32) {
                float f = (float) ins.imm;
                u32 fb = 0u;
                memcpy(&fb, &f, sizeof(u32));
                cid = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_F32, (u64) fb);
            } else {
                cid = airPoolFindConst(&ctx, dk, (u64) ins.imm);
            }
        } else if (ins.op == (u8) VEX_OP_CONST_F64) {
            u32 fb = airImmF64ToF32Bits(ins.imm);
            cid = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_F32, (u64) fb);
        } else if (ins.op == (u8) VEX_OP_CONST_BOOL) {
            cid = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_I1, ins.imm != 0 ? 1ull : 0ull);
        } else {
            continue;
        }
        ctx.regSsaVal[ins.dst] = cid;
        ctx.regSsaValid[ins.dst] = 2u;
    }

    for (u16 p = 0u; p < emitParams; p++) {
        if (ctx.regKind[p] == (u8) VEX_AIR_VK_PTR_C2 || ctx.regKind[p] == (u8) VEX_AIR_VK_TEX2D || ctx.regNeedAlloca[p] == 0u)
            continue;

        u32 paramValId = AIR_INTRINSIC_COUNT + 1u + (u32) p;
        airStoreReg(&ctx, p, paramValId);
    }

    u32 curBb = 0u;

    bool blockTerminated = false;
    for (u32 i = 0u; i < (*meth).instrCount; i++) {
        VexCompInstr ins = (*meth).instrs[i];
        u8 op = ins.op;

        if (op == (u8) VEX_OP_LABEL) {
            u32 targetBb = ctx.labelToBb[ins.dst];
            if (!blockTerminated) {
                u64 brOps[1] = { (u64) targetBb };
                VexAirBitWriter_emitUnabbrevRecord(&w, 11u, brOps, 1u);
            }
            curBb = targetBb;
            blockTerminated = false;
            airInvalidateBlockSsa(&ctx);
            continue;
        }

        if (blockTerminated)
            continue;

        if (op == (u8) VEX_OP_NOP)
            continue;

        if (op == (u8) VEX_OP_CONST_I64) {
            u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : (u8) VEX_AIR_VK_I64;
            u32 cid = 0u;
            if (dk == (u8) VEX_AIR_VK_F32) {
                float f = (float) ins.imm;
                u32 fb = 0u;
                memcpy(&fb, &f, sizeof(u32));
                cid = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_F32, (u64) fb);
            } else {
                cid = airPoolFindConst(&ctx, dk, (u64) ins.imm);
            }
            airStoreReg(&ctx, ins.dst, cid);
        } else if (op == (u8) VEX_OP_CONST_F64) {
            u32 fb = airImmF64ToF32Bits(ins.imm);
            u32 cid = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_F32, (u64) fb);
            airStoreReg(&ctx, ins.dst, cid);
        } else if (op == (u8) VEX_OP_CONST_BOOL) {
            u32 cid = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_I1, ins.imm != 0 ? 1ull : 0ull);
            airStoreReg(&ctx, ins.dst, cid);
        } else if (op == (u8) VEX_OP_MOV) {
            u32 srcVal = airLoadReg(&ctx, ins.a);
            u8 sk = ins.a < regCount ? ctx.regKind[ins.a] : (u8) VEX_AIR_VK_I64;
            u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : sk;
            u32 conv = airEmitCast(&ctx, srcVal, sk, ctx.regUnsigned[ins.a], dk, ctx.regUnsigned[ins.dst], false);
            airStoreReg(&ctx, ins.dst, conv);
        } else if (op == (u8) VEX_OP_CAST || op == (u8) VEX_OP_BITCAST) {
            u32 srcVal = airLoadReg(&ctx, ins.a);
            u8 sk = ins.a < regCount ? ctx.regKind[ins.a] : (u8) VEX_AIR_VK_I64;
            u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : sk;
            u32 conv = airEmitCast(&ctx, srcVal, sk, ctx.regUnsigned[ins.a], dk, ctx.regUnsigned[ins.dst],
                                   op == (u8) VEX_OP_BITCAST);
            airStoreReg(&ctx, ins.dst, conv);
        } else if (op == (u8) VEX_OP_ADD || op == (u8) VEX_OP_SUB || op == (u8) VEX_OP_MUL ||
                   op == (u8) VEX_OP_DIV || op == (u8) VEX_OP_MOD || op == (u8) VEX_OP_BAND ||
                   op == (u8) VEX_OP_BOR || op == (u8) VEX_OP_BXOR || op == (u8) VEX_OP_SHL ||
                   op == (u8) VEX_OP_SHR) {
            u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : (u8) VEX_AIR_VK_I64;
            u8 ak = ins.a < regCount ? ctx.regKind[ins.a] : dk;
            u8 bk = ins.b < regCount ? ctx.regKind[ins.b] : dk;
            u32 lhs = airEmitCast(&ctx, airLoadReg(&ctx, ins.a), ak, ctx.regUnsigned[ins.a],
                                  dk, ctx.regUnsigned[ins.dst], false);
            u32 rhs = airEmitCast(&ctx, airLoadReg(&ctx, ins.b), bk, ctx.regUnsigned[ins.b],
                                  dk, ctx.regUnsigned[ins.dst], false);
            bool isF = (dk == (u8) VEX_AIR_VK_F32);
            bool isU = (ctx.regUnsigned[ins.dst] != 0u);
            u64 binCode = 0ull;
            if (op == (u8) VEX_OP_ADD)
                binCode = 0ull;
            else if (op == (u8) VEX_OP_SUB)
                binCode = 1ull;
            else if (op == (u8) VEX_OP_MUL)
                binCode = 2ull;
            else if (op == (u8) VEX_OP_DIV)
                binCode = isF ? 4ull : (isU ? 3ull : 4ull);
            else if (op == (u8) VEX_OP_MOD)
                binCode = isF ? 6ull : (isU ? 5ull : 6ull);
            else if (op == (u8) VEX_OP_SHL)
                binCode = 7ull;
            else if (op == (u8) VEX_OP_SHR)
                binCode = isU ? 8ull : 9ull;
            else if (op == (u8) VEX_OP_BAND)
                binCode = 10ull;
            else if (op == (u8) VEX_OP_BOR)
                binCode = 11ull;
            else
                binCode = 12ull;

            if (isF) {
                u64 binOps[4] = { airRelVal(&ctx, lhs), airRelVal(&ctx, rhs), binCode, AIR_FMF_FAST };
                VexAirBitWriter_emitUnabbrevRecord(&w, 2u, binOps, 4u);
            } else {
                u64 binOps[3] = { airRelVal(&ctx, lhs), airRelVal(&ctx, rhs), binCode };
                VexAirBitWriter_emitUnabbrevRecord(&w, 2u, binOps, 3u);
            }
            u32 res = ctx.nextValId;
            ctx.nextValId = ctx.nextValId + 1u;
            airStoreReg(&ctx, ins.dst, res);
        } else if (op == (u8) VEX_OP_NEG) {
            u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : (u8) VEX_AIR_VK_F32;
            u32 val = airLoadReg(&ctx, ins.a);
            if (dk == (u8) VEX_AIR_VK_F32) {
                u64 unOps[3] = { airRelVal(&ctx, val), 0ull, AIR_FMF_FAST };
                VexAirBitWriter_emitUnabbrevRecord(&w, 55u, unOps, 3u);
            } else {
                u32 zId = airPoolFindConst(&ctx, dk, 0ull);
                u64 subOps[3] = { airRelVal(&ctx, zId), airRelVal(&ctx, val), 1ull };
                VexAirBitWriter_emitUnabbrevRecord(&w, 2u, subOps, 3u);
            }
            u32 res = ctx.nextValId;
            ctx.nextValId = ctx.nextValId + 1u;
            airStoreReg(&ctx, ins.dst, res);
        } else if (op == (u8) VEX_OP_NOT || op == (u8) VEX_OP_BNOT) {
            u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : (u8) VEX_AIR_VK_I1;
            u32 val = airLoadReg(&ctx, ins.a);
            u32 maskId = airPoolFindConst(&ctx, dk, dk == (u8) VEX_AIR_VK_I1 ? 1ull : 0xFFFFFFFFFFFFFFFFull);
            u64 xorOps[3] = { airRelVal(&ctx, val), airRelVal(&ctx, maskId), 12ull };
            VexAirBitWriter_emitUnabbrevRecord(&w, 2u, xorOps, 3u);
            u32 res = ctx.nextValId;
            ctx.nextValId = ctx.nextValId + 1u;
            airStoreReg(&ctx, ins.dst, res);
        } else if (op == (u8) VEX_OP_CMP_EQ || op == (u8) VEX_OP_CMP_NEQ ||
                   op == (u8) VEX_OP_CMP_LT || op == (u8) VEX_OP_CMP_LTE ||
                   op == (u8) VEX_OP_CMP_GT || op == (u8) VEX_OP_CMP_GTE) {
            u8 ak = ins.a < regCount ? ctx.regKind[ins.a] : (u8) VEX_AIR_VK_I64;
            u8 bk = ins.b < regCount ? ctx.regKind[ins.b] : ak;
            u32 lhs = airLoadReg(&ctx, ins.a);
            u32 rhs = airEmitCast(&ctx, airLoadReg(&ctx, ins.b), bk, ctx.regUnsigned[ins.b],
                                  ak, ctx.regUnsigned[ins.a], false);
            bool isF = (ak == (u8) VEX_AIR_VK_F32);
            bool isU = (ctx.regUnsigned[ins.a] != 0u);
            u64 pred = 32ull;
            if (isF) {
                if (op == (u8) VEX_OP_CMP_EQ)
                    pred = 1ull;
                else if (op == (u8) VEX_OP_CMP_GT)
                    pred = 2ull;
                else if (op == (u8) VEX_OP_CMP_GTE)
                    pred = 3ull;
                else if (op == (u8) VEX_OP_CMP_LT)
                    pred = 4ull;
                else if (op == (u8) VEX_OP_CMP_LTE)
                    pred = 5ull;
                else
                    pred = 6ull;
            } else {
                if (op == (u8) VEX_OP_CMP_EQ)
                    pred = 32ull;
                else if (op == (u8) VEX_OP_CMP_NEQ)
                    pred = 33ull;
                else if (op == (u8) VEX_OP_CMP_GT)
                    pred = isU ? 34ull : 38ull;
                else if (op == (u8) VEX_OP_CMP_GTE)
                    pred = isU ? 35ull : 39ull;
                else if (op == (u8) VEX_OP_CMP_LT)
                    pred = isU ? 36ull : 40ull;
                else
                    pred = isU ? 37ull : 41ull;
            }
            if (isF) {
                u64 cmpOps[4] = { airRelVal(&ctx, lhs), airRelVal(&ctx, rhs), pred, AIR_FMF_FAST };
                VexAirBitWriter_emitUnabbrevRecord(&w, 28u, cmpOps, 4u);
            } else {
                u64 cmpOps[3] = { airRelVal(&ctx, lhs), airRelVal(&ctx, rhs), pred };
                VexAirBitWriter_emitUnabbrevRecord(&w, 28u, cmpOps, 3u);
            }
            u32 res = ctx.nextValId;
            ctx.nextValId = ctx.nextValId + 1u;
            airStoreReg(&ctx, ins.dst, res);
        } else if (op == (u8) VEX_OP_GET_FIELD) {
            VexStr fname = airNameText(unit, ins.b);
            u32 lane = 0u;
            if (VexStr_equalsC(fname, "y") || VexStr_equalsC(fname, "g"))
                lane = 1u;
            else if (VexStr_equalsC(fname, "z") || VexStr_equalsC(fname, "b"))
                lane = 2u;
            else if (VexStr_equalsC(fname, "w") || VexStr_equalsC(fname, "a"))
                lane = 3u;

            u32 vecVal = airLoadReg(&ctx, ins.a);
            u32 idxVal = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_I32, (u64) lane);
            u64 extOps[2] = { airRelVal(&ctx, vecVal), airRelVal(&ctx, idxVal) };
            VexAirBitWriter_emitUnabbrevRecord(&w, 6u, extOps, 2u);
            u32 res = ctx.nextValId;
            ctx.nextValId = ctx.nextValId + 1u;
            airStoreReg(&ctx, ins.dst, res);
        } else if (op == (u8) VEX_OP_ALLOC_OBJ) {
            if (ins.dst < regCount && ctx.regKind[ins.dst] == (u8) VEX_AIR_VK_VEC4F) {
                airStoreReg(&ctx, ins.dst, ctx.zeroVec4ValId);
            }
        } else if (op == (u8) VEX_OP_SET_FIELD) {
            if (ins.dst < regCount && ctx.regKind[ins.dst] == (u8) VEX_AIR_VK_VEC4F) {
                u32 lane = ((u32) ins.b) / 4u;
                if (lane < 4u) {
                    u32 curVec = airLoadReg(&ctx, ins.dst);
                    u32 elemVal = airEmitCast(&ctx, airLoadReg(&ctx, ins.a),
                                              ctx.regKind[ins.a], ctx.regUnsigned[ins.a],
                                              (u8) VEX_AIR_VK_F32, 0u, false);
                    u32 laneIdx = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_I32, (u64) lane);
                    u64 insOps[3] = { airRelVal(&ctx, curVec), airRelVal(&ctx, elemVal), airRelVal(&ctx, laneIdx) };
                    VexAirBitWriter_emitUnabbrevRecord(&w, 7u, insOps, 3u);
                    u32 newVec = ctx.nextValId;
                    ctx.nextValId = ctx.nextValId + 1u;
                    airStoreReg(&ctx, ins.dst, newVec);
                }
            }
        } else if (op == (u8) VEX_OP_INDEX_GET) {
            u32 basePtr = airLoadReg(&ctx, ins.a);
            u32 idxVal = airLoadReg(&ctx, ins.b);
            u8 ik = ins.b < regCount ? ctx.regKind[ins.b] : (u8) VEX_AIR_VK_I64;
            u32 idx64 = airEmitCast(&ctx, idxVal, ik, ctx.regUnsigned[ins.b], (u8) VEX_AIR_VK_I64, 1u, false);
            u64 gepOps[4] = { 1ull, (u64) AIR_TY_I8, airRelVal(&ctx, basePtr), airRelVal(&ctx, idx64) };
            VexAirBitWriter_emitUnabbrevRecord(&w, 43u, gepOps, 4u);
            u32 gepId = ctx.nextValId;
            ctx.nextValId = ctx.nextValId + 1u;

            u64 ldOps[4] = { airRelVal(&ctx, gepId), (u64) AIR_TY_I8, 1ull, 0ull };
            VexAirBitWriter_emitUnabbrevRecord(&w, 20u, ldOps, 4u);
            u32 byteId = ctx.nextValId;
            ctx.nextValId = ctx.nextValId + 1u;

            u8 dk = ins.dst < regCount ? ctx.regKind[ins.dst] : (u8) VEX_AIR_VK_I8;
            u32 conv = airEmitCast(&ctx, byteId, (u8) VEX_AIR_VK_I8, 1u, dk, ctx.regUnsigned[ins.dst], false);
            airStoreReg(&ctx, ins.dst, conv);
        } else if (op == (u8) VEX_OP_ARG) {
            if (ctx.argCount < 8u) {
                ctx.argRegs[ctx.argCount] = (u32) ins.a;
                ctx.argCount = ctx.argCount + 1u;
            }
        } else if (op == (u8) VEX_OP_CALL_CLASS) {
            VexStr fnName = airNameText(unit, ins.b);
            i32 intrIdx = airMatchMathIntrinsic(fnName);
            if (VexStr_equalsC(fnName, "getColor") && ctx.argCount >= 3u) {
                u32 texReg = ctx.argRegs[0];
                u32 xReg = ctx.argRegs[1];
                u32 yReg = ctx.argRegs[2];
                u32 texVal = airLoadReg(&ctx, (u16) texReg);
                u32 xI32 = airEmitCast(&ctx, airLoadReg(&ctx, (u16) xReg),
                                       ctx.regKind[xReg], ctx.regUnsigned[xReg],
                                       (u8) VEX_AIR_VK_I32, 0u, false);
                u32 yI32 = airEmitCast(&ctx, airLoadReg(&ctx, (u16) yReg),
                                       ctx.regKind[yReg], ctx.regUnsigned[yReg],
                                       (u8) VEX_AIR_VK_I32, 0u, false);
                u32 lane0 = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_I32, 0ull);
                u32 lane1 = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_I32, 1ull);
                u64 ins0[3] = { airRelVal(&ctx, ctx.zeroVec2IValId), airRelVal(&ctx, xI32), airRelVal(&ctx, lane0) };
                VexAirBitWriter_emitUnabbrevRecord(&w, 7u, ins0, 3u);
                u32 vec0 = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                u64 ins1[3] = { airRelVal(&ctx, vec0), airRelVal(&ctx, yI32), airRelVal(&ctx, lane1) };
                VexAirBitWriter_emitUnabbrevRecord(&w, 7u, ins1, 3u);
                u32 coord = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                u64 readOps[7] = {
                    0ull, AIR_CALL_CC_EXPLICIT_TY, (u64) AIR_TY_FN_READ_TEX2D,
                    airRelVal(&ctx, AIR_INTR_READ_TEX2D),
                    airRelVal(&ctx, texVal),
                    airRelVal(&ctx, coord),
                    airRelVal(&ctx, lane0)
                };
                VexAirBitWriter_emitUnabbrevRecord(&w, 34u, readOps, 7u);
                u32 res = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                airStoreReg(&ctx, ins.dst, res);
            } else if (VexStr_equalsC(fnName, "sample") && ctx.argCount >= 3u) {
                u32 texReg = ctx.argRegs[0];
                u32 uReg = ctx.argRegs[1];
                u32 vReg = ctx.argRegs[2];
                u32 texVal = airLoadReg(&ctx, (u16) texReg);
                u32 uF32 = airEmitCast(&ctx, airLoadReg(&ctx, (u16) uReg),
                                       ctx.regKind[uReg], ctx.regUnsigned[uReg],
                                       (u8) VEX_AIR_VK_F32, 0u, false);
                u32 vF32 = airEmitCast(&ctx, airLoadReg(&ctx, (u16) vReg),
                                       ctx.regKind[vReg], ctx.regUnsigned[vReg],
                                       (u8) VEX_AIR_VK_F32, 0u, false);
                u32 lane0 = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_I32, 0ull);
                u32 lane1 = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_I32, 1ull);
                u32 zeroF = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_F32, 0ull);
                u32 oneF = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_F32, 0x3F800000ull);
                u64 wOps[6] = {
                    0ull, AIR_CALL_CC_EXPLICIT_TY, (u64) AIR_TY_FN_TEX2D_DIM,
                    airRelVal(&ctx, AIR_INTR_TEX2D_WIDTH),
                    airRelVal(&ctx, texVal),
                    airRelVal(&ctx, lane0)
                };
                VexAirBitWriter_emitUnabbrevRecord(&w, 34u, wOps, 6u);
                u32 texW = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                u64 hOps[6] = {
                    0ull, AIR_CALL_CC_EXPLICIT_TY, (u64) AIR_TY_FN_TEX2D_DIM,
                    airRelVal(&ctx, AIR_INTR_TEX2D_HEIGHT),
                    airRelVal(&ctx, texVal),
                    airRelVal(&ctx, lane0)
                };
                VexAirBitWriter_emitUnabbrevRecord(&w, 34u, hOps, 6u);
                u32 texH = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                u32 wF32 = airEmitCast(&ctx, texW, (u8) VEX_AIR_VK_I32, 1u, (u8) VEX_AIR_VK_F32, 0u, false);
                u32 hF32 = airEmitCast(&ctx, texH, (u8) VEX_AIR_VK_I32, 1u, (u8) VEX_AIR_VK_F32, 0u, false);
                u64 uMax[7] = {
                    0ull, AIR_CALL_CC_FMF, AIR_FMF_FAST, (u64) AIR_TY_FN_F32_2,
                    airRelVal(&ctx, 6u), airRelVal(&ctx, uF32), airRelVal(&ctx, zeroF)
                };
                VexAirBitWriter_emitUnabbrevRecord(&w, 34u, uMax, 7u);
                u32 uLo = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                u64 uMin[7] = {
                    0ull, AIR_CALL_CC_FMF, AIR_FMF_FAST, (u64) AIR_TY_FN_F32_2,
                    airRelVal(&ctx, 7u), airRelVal(&ctx, uLo), airRelVal(&ctx, oneF)
                };
                VexAirBitWriter_emitUnabbrevRecord(&w, 34u, uMin, 7u);
                u32 uClamp = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                u64 vMax[7] = {
                    0ull, AIR_CALL_CC_FMF, AIR_FMF_FAST, (u64) AIR_TY_FN_F32_2,
                    airRelVal(&ctx, 6u), airRelVal(&ctx, vF32), airRelVal(&ctx, zeroF)
                };
                VexAirBitWriter_emitUnabbrevRecord(&w, 34u, vMax, 7u);
                u32 vLo = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                u64 vMin[7] = {
                    0ull, AIR_CALL_CC_FMF, AIR_FMF_FAST, (u64) AIR_TY_FN_F32_2,
                    airRelVal(&ctx, 7u), airRelVal(&ctx, vLo), airRelVal(&ctx, oneF)
                };
                VexAirBitWriter_emitUnabbrevRecord(&w, 34u, vMin, 7u);
                u32 vClamp = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                u64 pxMul[4] = { airRelVal(&ctx, uClamp), airRelVal(&ctx, wF32), 2ull, AIR_FMF_FAST };
                VexAirBitWriter_emitUnabbrevRecord(&w, 2u, pxMul, 4u);
                u32 pxF = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                u64 pyMul[4] = { airRelVal(&ctx, vClamp), airRelVal(&ctx, hF32), 2ull, AIR_FMF_FAST };
                VexAirBitWriter_emitUnabbrevRecord(&w, 2u, pyMul, 4u);
                u32 pyF = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                u32 xI32 = airEmitCast(&ctx, pxF, (u8) VEX_AIR_VK_F32, 0u, (u8) VEX_AIR_VK_I32, 1u, false);
                u32 yI32 = airEmitCast(&ctx, pyF, (u8) VEX_AIR_VK_F32, 0u, (u8) VEX_AIR_VK_I32, 1u, false);
                u64 ins0[3] = { airRelVal(&ctx, ctx.zeroVec2IValId), airRelVal(&ctx, xI32), airRelVal(&ctx, lane0) };
                VexAirBitWriter_emitUnabbrevRecord(&w, 7u, ins0, 3u);
                u32 vec0 = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                u64 ins1[3] = { airRelVal(&ctx, vec0), airRelVal(&ctx, yI32), airRelVal(&ctx, lane1) };
                VexAirBitWriter_emitUnabbrevRecord(&w, 7u, ins1, 3u);
                u32 coord = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                u64 readOps[7] = {
                    0ull, AIR_CALL_CC_EXPLICIT_TY, (u64) AIR_TY_FN_READ_TEX2D,
                    airRelVal(&ctx, AIR_INTR_READ_TEX2D),
                    airRelVal(&ctx, texVal),
                    airRelVal(&ctx, coord),
                    airRelVal(&ctx, lane0)
                };
                VexAirBitWriter_emitUnabbrevRecord(&w, 34u, readOps, 7u);
                u32 res = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                airStoreReg(&ctx, ins.dst, res);
            } else if (VexStr_equalsC(fnName, "clamp") && ctx.argCount >= 3u) {
                u32 a0Reg = ctx.argRegs[0];
                u32 a1Reg = ctx.argRegs[1];
                u32 a2Reg = ctx.argRegs[2];
                u32 a0 = airEmitCast(&ctx, airLoadReg(&ctx, (u16) a0Reg),
                                     ctx.regKind[a0Reg], ctx.regUnsigned[a0Reg],
                                     (u8) VEX_AIR_VK_F32, 0u, false);
                u32 a1 = airEmitCast(&ctx, airLoadReg(&ctx, (u16) a1Reg),
                                     ctx.regKind[a1Reg], ctx.regUnsigned[a1Reg],
                                     (u8) VEX_AIR_VK_F32, 0u, false);
                u32 a2 = airEmitCast(&ctx, airLoadReg(&ctx, (u16) a2Reg),
                                     ctx.regKind[a2Reg], ctx.regUnsigned[a2Reg],
                                     (u8) VEX_AIR_VK_F32, 0u, false);
                u64 maxOps[7] = {
                    0ull, AIR_CALL_CC_FMF, AIR_FMF_FAST, (u64) AIR_TY_FN_F32_2,
                    airRelVal(&ctx, 6u),
                    airRelVal(&ctx, a0),
                    airRelVal(&ctx, a1)
                };
                VexAirBitWriter_emitUnabbrevRecord(&w, 34u, maxOps, 7u);
                u32 loClamped = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                u64 minOps[7] = {
                    0ull, AIR_CALL_CC_FMF, AIR_FMF_FAST, (u64) AIR_TY_FN_F32_2,
                    airRelVal(&ctx, 7u),
                    airRelVal(&ctx, loClamped),
                    airRelVal(&ctx, a2)
                };
                VexAirBitWriter_emitUnabbrevRecord(&w, 34u, minOps, 7u);
                u32 res = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                airStoreReg(&ctx, ins.dst, res);
            } else if (intrIdx >= 0 && ctx.argCount >= 1u) {
                u32 fty = (intrIdx < 6) ? AIR_TY_FN_F32_1 : AIR_TY_FN_F32_2;
                u32 a0Reg = ctx.argRegs[0];
                u32 a0 = airEmitCast(&ctx, airLoadReg(&ctx, (u16) a0Reg),
                                     ctx.regKind[a0Reg], ctx.regUnsigned[a0Reg],
                                     (u8) VEX_AIR_VK_F32, 0u, false);
                if (intrIdx < 6) {
                    u64 callOps[6] = {
                        0ull, AIR_CALL_CC_FMF, AIR_FMF_FAST, (u64) fty,
                        airRelVal(&ctx, (u32) intrIdx),
                        airRelVal(&ctx, a0)
                    };
                    VexAirBitWriter_emitUnabbrevRecord(&w, 34u, callOps, 6u);
                } else {
                    u32 a1Reg = ctx.argCount > 1u ? ctx.argRegs[1] : a0Reg;
                    u32 a1 = airEmitCast(&ctx, airLoadReg(&ctx, (u16) a1Reg),
                                         ctx.regKind[a1Reg], ctx.regUnsigned[a1Reg],
                                         (u8) VEX_AIR_VK_F32, 0u, false);
                    u64 callOps[7] = {
                        0ull, AIR_CALL_CC_FMF, AIR_FMF_FAST, (u64) fty,
                        airRelVal(&ctx, (u32) intrIdx),
                        airRelVal(&ctx, a0),
                        airRelVal(&ctx, a1)
                    };
                    VexAirBitWriter_emitUnabbrevRecord(&w, 34u, callOps, 7u);
                }
                u32 res = ctx.nextValId;
                ctx.nextValId = ctx.nextValId + 1u;
                airStoreReg(&ctx, ins.dst, res);
            }
            ctx.argCount = 0u;
        } else if (op == (u8) VEX_OP_CALL_LOCAL) {
            VexStr fnName = airNameText(unit, ins.a);
            if ((VexStr_equalsC(fnName, "color") || VexStr_equalsC(fnName, "vec4")) && ctx.argCount >= 3u) {
                u32 curVec = ctx.zeroVec4ValId;
                for (u32 lane = 0u; lane < 4u; lane++) {
                    u32 elemVal = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_F32, 0x3F800000ull);
                    if (lane < ctx.argCount) {
                        u32 ar = ctx.argRegs[lane];
                        elemVal = airEmitCast(&ctx, airLoadReg(&ctx, (u16) ar),
                                              ctx.regKind[ar], ctx.regUnsigned[ar],
                                              (u8) VEX_AIR_VK_F32, 0u, false);
                    }
                    u32 laneIdx = airPoolFindConst(&ctx, (u8) VEX_AIR_VK_I32, (u64) lane);
                    u64 insOps[3] = { airRelVal(&ctx, curVec), airRelVal(&ctx, elemVal), airRelVal(&ctx, laneIdx) };
                    VexAirBitWriter_emitUnabbrevRecord(&w, 7u, insOps, 3u);
                    curVec = ctx.nextValId;
                    ctx.nextValId = ctx.nextValId + 1u;
                }
                airStoreReg(&ctx, ins.dst, curVec);
            }
            ctx.argCount = 0u;
        } else if (op == (u8) VEX_OP_JMP) {
            u32 targetBb = ins.dst < ctx.maxLabel ? ctx.labelToBb[ins.dst] : 0u;
            u64 brOps[1] = { (u64) targetBb };
            VexAirBitWriter_emitUnabbrevRecord(&w, 11u, brOps, 1u);
            blockTerminated = true;
        } else if (op == (u8) VEX_OP_BR_IF_FALSE) {
            u32 condVal = airLoadReg(&ctx, ins.a);
            u8 ck = ins.a < regCount ? ctx.regKind[ins.a] : (u8) VEX_AIR_VK_I1;
            u32 condI1 = airEmitCast(&ctx, condVal, ck, ctx.regUnsigned[ins.a], (u8) VEX_AIR_VK_I1, 1u, false);
            u32 falseBb = ins.dst < ctx.maxLabel ? ctx.labelToBb[ins.dst] : 0u;
            u32 trueBb = curBb + 1u;
            u64 brOps[3] = { (u64) trueBb, (u64) falseBb, airRelVal(&ctx, condI1) };
            VexAirBitWriter_emitUnabbrevRecord(&w, 11u, brOps, 3u);
            curBb = trueBb;
            blockTerminated = false;
            airInvalidateBlockSsa(&ctx);
        } else if (op == (u8) VEX_OP_RET) {
            u32 retVal = airLoadReg(&ctx, ins.a);
            u64 retOps[1] = { airRelVal(&ctx, retVal) };
            VexAirBitWriter_emitUnabbrevRecord(&w, 10u, retOps, 1u);
            blockTerminated = true;
        } else if (op == (u8) VEX_OP_RET_VOID) {
            VexAirBitWriter_emitUnabbrevRecord(&w, 10u, nullptr, 0u);
            blockTerminated = true;
        }
    }

    if (!blockTerminated) {
        if (retKind == (u8) VEX_AIR_VK_VEC4F) {
            u64 retOps[1] = { airRelVal(&ctx, ctx.zeroVec4ValId) };
            VexAirBitWriter_emitUnabbrevRecord(&w, 10u, retOps, 1u);
        } else {
            VexAirBitWriter_emitUnabbrevRecord(&w, 10u, nullptr, 0u);
        }
    }
    (discard) curBb;

    if (!VexAirBitWriter_exitBlock(&w))
        return false;

    if (!VexAirBitWriter_enterSubblock(&w, AIR_BLOCK_CONSTANTS, 4u))
        return false;

    u64 modSetI32[1] = { (u64) AIR_TY_I32 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 1u, modSetI32, 1u);
    for (u32 mi = 0u; mi < 8u; mi++) {
        u64 enc[1] = { airEncodeSignedVbr((i64) mi) };
        VexAirBitWriter_emitUnabbrevRecord(&w, 4u, enc, 1u);
    }
    if (!VexAirBitWriter_exitBlock(&w))
        return false;

    if (!VexAirBitWriter_enterSubblock(&w, AIR_BLOCK_METADATA, 4u))
        return false;

    u32 modValBase = AIR_INTRINSIC_COUNT + 1u;
    u64 mdI32Ref[8];
    u32 mdCount = 0u;
    for (u32 mi = 0u; mi < 8u; mi++) {
        u64 mdVal[2] = { (u64) AIR_TY_I32, (u64) (modValBase + mi) };
        VexAirBitWriter_emitUnabbrevRecord(&w, 2u, mdVal, 2u);
        mdCount = mdCount + 1u;
        mdI32Ref[mi] = (u64) mdCount;
    }
    u64 mdFnVal[2] = { (u64) AIR_TY_PTR_FN_ENTRY, (u64) AIR_INTRINSIC_COUNT };
    VexAirBitWriter_emitUnabbrevRecord(&w, 2u, mdFnVal, 2u);
    mdCount = mdCount + 1u;
    u64 mdFnRef = (u64) mdCount;

    airEmitStringRecord(&w, 1u, VexStr_fromC("Metal"));
    mdCount = mdCount + 1u;
    u64 mdStrMetal = (u64) mdCount;
    airEmitStringRecord(&w, 1u, VexStr_fromC("air.render_target"));
    mdCount = mdCount + 1u;
    u64 mdStrRt = (u64) mdCount;
    airEmitStringRecord(&w, 1u, VexStr_fromC("air.arg_type_name"));
    mdCount = mdCount + 1u;
    u64 mdStrArgTy = (u64) mdCount;
    airEmitStringRecord(&w, 1u, VexStr_fromC("float4"));
    mdCount = mdCount + 1u;
    u64 mdStrFloat4 = (u64) mdCount;
    airEmitStringRecord(&w, 1u, VexStr_fromC("air.position"));
    mdCount = mdCount + 1u;
    u64 mdStrPos = (u64) mdCount;
    airEmitStringRecord(&w, 1u, VexStr_fromC("air.center"));
    mdCount = mdCount + 1u;
    u64 mdStrCenter = (u64) mdCount;
    airEmitStringRecord(&w, 1u, VexStr_fromC("air.no_perspective"));
    mdCount = mdCount + 1u;
    u64 mdStrNoPersp = (u64) mdCount;
    airEmitStringRecord(&w, 1u, VexStr_fromC("air.buffer"));
    mdCount = mdCount + 1u;
    u64 mdStrBuf = (u64) mdCount;
    airEmitStringRecord(&w, 1u, VexStr_fromC("air.location_index"));
    mdCount = mdCount + 1u;
    u64 mdStrLocIdx = (u64) mdCount;
    airEmitStringRecord(&w, 1u, VexStr_fromC("air.read"));
    mdCount = mdCount + 1u;
    u64 mdStrRead = (u64) mdCount;
    airEmitStringRecord(&w, 1u, VexStr_fromC("air.address_space"));
    mdCount = mdCount + 1u;
    u64 mdStrAddrSp = (u64) mdCount;
    airEmitStringRecord(&w, 1u, VexStr_fromC("uchar"));
    mdCount = mdCount + 1u;
    u64 mdStrUchar = (u64) mdCount;
    airEmitStringRecord(&w, 1u, VexStr_fromC("air.texture"));
    mdCount = mdCount + 1u;
    u64 mdStrTex = (u64) mdCount;
    airEmitStringRecord(&w, 1u, VexStr_fromC("texture2d<float, access::read>"));
    mdCount = mdCount + 1u;
    u64 mdStrTex2d = (u64) mdCount;

    u32 airVerNodeIdx = mdCount;
    u64 airVerTuple[3] = { mdI32Ref[2], mdI32Ref[7], mdI32Ref[0] };
    VexAirBitWriter_emitUnabbrevRecord(&w, 3u, airVerTuple, 3u);
    mdCount = mdCount + 1u;

    u32 langVerNodeIdx = mdCount;
    u64 langVerTuple[4] = { mdStrMetal, mdI32Ref[3], mdI32Ref[2], mdI32Ref[0] };
    VexAirBitWriter_emitUnabbrevRecord(&w, 3u, langVerTuple, 4u);
    mdCount = mdCount + 1u;

    u64 outRtTuple[5] = { mdStrRt, mdI32Ref[0], mdI32Ref[0], mdStrArgTy, mdStrFloat4 };
    VexAirBitWriter_emitUnabbrevRecord(&w, 3u, outRtTuple, 5u);
    mdCount = mdCount + 1u;
    u64 mdOutRtRef = (u64) mdCount;

    u64 outList[1] = { mdOutRtRef };
    VexAirBitWriter_emitUnabbrevRecord(&w, 3u, outList, 1u);
    mdCount = mdCount + 1u;
    u64 mdOutListRef = (u64) mdCount;

    u64 inList[8];
    bytes inListCount = 0u;
    u32 bufSlot = 0u;
    u32 texSlot = 0u;
    for (u16 p = 0u; p < emitParams && p < 8u; p++) {
        u8 pk = ctx.regKind[p];
        if (pk == (u8) VEX_AIR_VK_VEC4F) {
            u64 inPosTuple[6] = { mdI32Ref[p], mdStrPos, mdStrCenter, mdStrNoPersp, mdStrArgTy, mdStrFloat4 };
            VexAirBitWriter_emitUnabbrevRecord(&w, 3u, inPosTuple, 6u);
            mdCount = mdCount + 1u;
            inList[inListCount] = (u64) mdCount;
            inListCount = inListCount + 1u;
        } else if (pk == (u8) VEX_AIR_VK_PTR_C2 && bufSlot < 8u) {
            u64 inBufTuple[10] = {
                mdI32Ref[p], mdStrBuf, mdStrLocIdx, mdI32Ref[bufSlot], mdI32Ref[1],
                mdStrRead, mdStrAddrSp, mdI32Ref[2], mdStrArgTy, mdStrUchar
            };
            VexAirBitWriter_emitUnabbrevRecord(&w, 3u, inBufTuple, 10u);
            mdCount = mdCount + 1u;
            inList[inListCount] = (u64) mdCount;
            inListCount = inListCount + 1u;
            bufSlot = bufSlot + 1u;
        } else if (pk == (u8) VEX_AIR_VK_TEX2D && texSlot < 8u) {
            u64 inTexTuple[8] = {
                mdI32Ref[p], mdStrTex, mdStrLocIdx, mdI32Ref[texSlot], mdI32Ref[1],
                mdStrRead, mdStrArgTy, mdStrTex2d
            };
            VexAirBitWriter_emitUnabbrevRecord(&w, 3u, inTexTuple, 8u);
            mdCount = mdCount + 1u;
            inList[inListCount] = (u64) mdCount;
            inListCount = inListCount + 1u;
            texSlot = texSlot + 1u;
        }
    }
    VexAirBitWriter_emitUnabbrevRecord(&w, 3u, inList, inListCount);
    mdCount = mdCount + 1u;
    u64 mdInListRef = (u64) mdCount;

    u32 entryNodeIdx = mdCount;
    u64 entryTuple[3] = { mdFnRef, mdOutListRef, mdInListRef };
    VexAirBitWriter_emitUnabbrevRecord(&w, 3u, entryTuple, 3u);
    mdCount = mdCount + 1u;

    VexStr stageTag = VexStr_fromC("air.fragment");
    if (stage == VEX_AIR_STAGE_VERTEX)
        stageTag = VexStr_fromC("air.vertex");
    else if (stage == VEX_AIR_STAGE_KERNEL)
        stageTag = VexStr_fromC("air.kernel");

    airEmitStringRecord(&w, 4u, VexStr_fromC("air.version"));
    u64 namedAirVer[1] = { (u64) airVerNodeIdx };
    VexAirBitWriter_emitUnabbrevRecord(&w, 10u, namedAirVer, 1u);

    airEmitStringRecord(&w, 4u, VexStr_fromC("air.language_version"));
    u64 namedLangVer[1] = { (u64) langVerNodeIdx };
    VexAirBitWriter_emitUnabbrevRecord(&w, 10u, namedLangVer, 1u);

    airEmitStringRecord(&w, 4u, stageTag);
    u64 namedStage[1] = { (u64) entryNodeIdx };
    VexAirBitWriter_emitUnabbrevRecord(&w, 10u, namedStage, 1u);

    if (!VexAirBitWriter_exitBlock(&w))
        return false;

    if (!VexAirBitWriter_exitBlock(&w))
        return false;

    return VexAirBitWriter_finishWrapped(&w, outData, outLen);
}

/**
 * Packs one or more compiled AIR shader functions into a macOS MTLB .metallib binary.
 *
 * @param arena     compiler arena for output allocation
 * @param funcs     array of function descriptors
 * @param funcCount number of entries in funcs (must be >= 1)
 * @param outLib    receives serialized MTLB .metallib buffer and length
 * @return true on success
 */
bool vex_air_pack_metallib(VexCompilerArena *arena,
                           readonly VexAirFuncDesc *funcs,
                           bytes funcCount,
                           VexAirMetallib *outLib)
{
    if (!arena || !funcs || funcCount == 0u || !outLib)
        return false;

    bytes fnEntriesBytes = 0u;
    bytes totalBcBytes = 0u;
    for (bytes i = 0u; i < funcCount; i++) {
        if (funcs[i].name.len == 0u || !funcs[i].bitcode || funcs[i].bitcodeLen == 0u)
            return false;

        bytes namePayload = funcs[i].name.len + 1u;
        bytes entryBytes = 4u +
                           (6u + namePayload) +
                           (6u + 1u) +
                           (6u + 32u) +
                           (6u + 24u) +
                           (6u + 8u) +
                           (6u + 8u) +
                           4u;
        fnEntriesBytes = fnEntriesBytes + entryBytes;
        totalBcBytes = totalBcBytes + funcs[i].bitcodeLen;
    }

    bytes fnListOff = 88u;
    bytes fnListSize = fnEntriesBytes;
    bytes pubMetaOff = fnListOff + 4u + fnEntriesBytes + 4u;
    bytes pubMetaSize = funcCount * 8u;
    bytes privMetaOff = pubMetaOff + pubMetaSize;
    bytes privMetaSize = funcCount * 8u;
    bytes bcOff = privMetaOff + privMetaSize;
    bytes totalSize = bcOff + totalBcBytes;

    u8 *buf = (u8 *) VexCompilerArena_alloc(arena, totalSize);
    if (!buf)
        return false;

    memset(buf, 0, totalSize);
    buf[0] = (u8) 'M';
    buf[1] = (u8) 'T';
    buf[2] = (u8) 'L';
    buf[3] = (u8) 'B';
    airWriteU16Le(buf + 4u, (u16) 0x8001u);
    airWriteU16Le(buf + 6u, (u16) 2u);
    airWriteU16Le(buf + 8u, (u16) 7u);
    buf[10] = 0u;
    buf[11] = (u8) 0x81u;
    airWriteU16Le(buf + 12u, (u16) 15u);
    airWriteU16Le(buf + 14u, (u16) 0u);
    airWriteU64Le(buf + 16u, (u64) totalSize);
    airWriteU64Le(buf + 24u, (u64) fnListOff);
    airWriteU64Le(buf + 32u, (u64) fnListSize);
    airWriteU64Le(buf + 40u, (u64) pubMetaOff);
    airWriteU64Le(buf + 48u, (u64) pubMetaSize);
    airWriteU64Le(buf + 56u, (u64) privMetaOff);
    airWriteU64Le(buf + 64u, (u64) privMetaSize);
    airWriteU64Le(buf + 72u, (u64) bcOff);
    airWriteU64Le(buf + 80u, (u64) totalBcBytes);

    bytes p = fnListOff;
    airWriteU32Le(buf + p, (u32) funcCount);
    p = p + 4u;

    bytes curBcRel = 0u;
    for (bytes i = 0u; i < funcCount; i++) {
        bytes namePayload = funcs[i].name.len + 1u;
        bytes entryBytes = 4u +
                           (6u + namePayload) +
                           (6u + 1u) +
                           (6u + 32u) +
                           (6u + 24u) +
                           (6u + 8u) +
                           (6u + 8u) +
                           4u;

        airWriteU32Le(buf + p, (u32) entryBytes);
        p = p + 4u;

        memcpy(buf + p, "NAME", 4u);
        airWriteU16Le(buf + p + 4u, (u16) namePayload);
        memcpy(buf + p + 6u, funcs[i].name.data, funcs[i].name.len);
        buf[p + 6u + funcs[i].name.len] = 0u;
        p = p + 6u + namePayload;

        memcpy(buf + p, "TYPE", 4u);
        airWriteU16Le(buf + p + 4u, 1u);
        buf[p + 6u] = (u8) funcs[i].stage;
        p = p + 7u;

        u8 digest[32];
        vex_air_sha256(funcs[i].bitcode, funcs[i].bitcodeLen, digest);
        memcpy(buf + p, "HASH", 4u);
        airWriteU16Le(buf + p + 4u, 32u);
        memcpy(buf + p + 6u, digest, 32u);
        p = p + 38u;

        memcpy(buf + p, "OFFT", 4u);
        airWriteU16Le(buf + p + 4u, 24u);
        airWriteU64Le(buf + p + 6u, (u64) (i * 8u));
        airWriteU64Le(buf + p + 14u, (u64) (i * 8u));
        airWriteU64Le(buf + p + 22u, (u64) curBcRel);
        p = p + 30u;

        memcpy(buf + p, "VERS", 4u);
        airWriteU16Le(buf + p + 4u, 8u);
        airWriteU16Le(buf + p + 6u, 2u);
        airWriteU16Le(buf + p + 8u, 7u);
        airWriteU16Le(buf + p + 10u, 3u);
        airWriteU16Le(buf + p + 12u, 2u);
        p = p + 14u;

        memcpy(buf + p, "MDSZ", 4u);
        airWriteU16Le(buf + p + 4u, 8u);
        airWriteU64Le(buf + p + 6u, (u64) funcs[i].bitcodeLen);
        p = p + 14u;

        memcpy(buf + p, "ENDT", 4u);
        p = p + 4u;

        airWriteU32Le(buf + pubMetaOff + (i * 8u), 8u);
        memcpy(buf + pubMetaOff + (i * 8u) + 4u, "ENDT", 4u);
        airWriteU32Le(buf + privMetaOff + (i * 8u), 8u);
        memcpy(buf + privMetaOff + (i * 8u) + 4u, "ENDT", 4u);
        memcpy(buf + bcOff + curBcRel, funcs[i].bitcode, funcs[i].bitcodeLen);
        curBcRel = curBcRel + funcs[i].bitcodeLen;
    }

    memcpy(buf + p, "ENDT", 4u);

    (*outLib).data = buf;
    (*outLib).len = totalSize;
    return true;
}

/**
 * Compiles all #discrete methods in a compacted VexCompUnit into a single macOS
 * MTLB .metallib binary image.
 *
 * @param arena       compiler arena for output allocation
 * @param unit        loaded and trimmed VexCompUnit
 * @param outLib      receives serialized MTLB .metallib buffer and length
 * @param outFnCount  optional pointer receiving number of compiled shader functions
 * @return true on success
 */
bool vex_air_emit_unit_metallib(VexCompilerArena *arena,
                                readonly VexCompUnit *unit,
                                VexAirMetallib *outLib,
                                u32 *outFnCount)
{
    if (!arena || !unit || !outLib)
        return false;

    u32 count = 0u;
    for (u32 i = 0u; i < (*unit).methodCount; i++) {
        if (((*unit).methods[i].flags & VEX_CFN_DISCRETE) != 0u)
            count = count + 1u;
    }

    if (count == 0u)
        return false;

    VexAirFuncDesc *descs = (VexAirFuncDesc *) VexCompilerArena_alloc(arena, (bytes) count * sizeof(VexAirFuncDesc));
    if (!descs)
        return false;

    u32 idx = 0u;
    for (u32 i = 0u; i < (*unit).methodCount; i++) {
        readonly VexCompMethod *meth = &(*unit).methods[i];
        if (((*meth).flags & VEX_CFN_DISCRETE) == 0u)
            continue;

        VexStr mname = airNameText(unit, (*meth).nameIdx);
        VexStr cname = (*unit).className;
        bytes symCap = cname.len + 1u + mname.len + 1u;
        char *symBuf = (char *) VexCompilerArena_alloc(arena, symCap);
        if (!symBuf)
            return false;

        snprintf(symBuf, symCap, "%.*s_%.*s",
                 (i32) cname.len, cname.data,
                 (i32) mname.len, mname.data);
        VexStr entryName = VexStr_fromC(symBuf);

        VexStr retName = airNameText(unit, (*meth).retTypeIdx);
        VexAirStage stage = VEX_AIR_STAGE_KERNEL;
        if (VexStr_equalsC(retName, "color") || VexStr_equalsC(retName, "vec4"))
            stage = VEX_AIR_STAGE_FRAGMENT;

        u8 *bcData = nullptr;
        bytes bcLen = 0u;
        if (!vex_air_emit_discrete_method_bc(arena, unit, meth, entryName, stage, &bcData, &bcLen))
            return false;

        descs[idx].name = entryName;
        descs[idx].stage = stage;
        descs[idx].bitcode = bcData;
        descs[idx].bitcodeLen = bcLen;
        idx = idx + 1u;
    }

    if (outFnCount)
        *outFnCount = count;

    return vex_air_pack_metallib(arena, descs, (bytes) count, outLib);
}
