#ifndef VEX_EMIT_AIR_METALLIB_H
#define VEX_EMIT_AIR_METALLIB_H

#include "compactor/compactor.h"
#include "overseer/overseer.h"

/**
 * Metal shader pipeline stage values encoded in MTLB TYPE tags.
 *
 * VEX_AIR_STAGE_VERTEX   - vertex shader stage (MTLB TYPE = 0)
 * VEX_AIR_STAGE_FRAGMENT - fragment shader stage (MTLB TYPE = 1)
 * VEX_AIR_STAGE_KERNEL   - compute kernel stage (MTLB TYPE = 2)
 */
typedef enum VexAirStage {
    VEX_AIR_STAGE_VERTEX   = 0,
    VEX_AIR_STAGE_FRAGMENT = 1,
    VEX_AIR_STAGE_KERNEL   = 2
} VexAirStage;

/**
 * Simplified AIR scalar and vector value kinds mapped from .vexc register types.
 *
 * VEX_AIR_VK_VOID   - void / unused slot
 * VEX_AIR_VK_I1     - 1-bit boolean (i1)
 * VEX_AIR_VK_I8     - 8-bit integer (i8)
 * VEX_AIR_VK_I32    - 32-bit integer (i32)
 * VEX_AIR_VK_I64    - 64-bit integer (i64)
 * VEX_AIR_VK_F32    - 32-bit IEEE float (float)
 * VEX_AIR_VK_VEC4F  - 4-lane float vector (<4 x float>, used for vec4<f32> and color)
 * VEX_AIR_VK_PTR_C2 - constant address-space byte pointer (i8 addrspace(2)*)
 * VEX_AIR_VK_TEX2D  - 2D Metal texture handle (i8 addrspace(1)*, GraphicsImage)
 */
typedef enum VexAirValKind {
    VEX_AIR_VK_VOID   = 0,
    VEX_AIR_VK_I1     = 1,
    VEX_AIR_VK_I8     = 2,
    VEX_AIR_VK_I32    = 3,
    VEX_AIR_VK_I64    = 4,
    VEX_AIR_VK_F32    = 5,
    VEX_AIR_VK_VEC4F  = 6,
    VEX_AIR_VK_PTR_C2 = 7,
    VEX_AIR_VK_TEX2D  = 8
} VexAirValKind;

/**
 * Active LLVM bitstream subblock frame tracked during bit-packed emission.
 *
 * u32   blockId        - LLVM bitstream block identifier
 * u32   outerAbbrevLen - enclosing block abbreviation width in bits
 * bytes lenWordByteOff - byte offset of the 32-bit block length word to patch on exit
 */
typedef struct VexAirBlockFrame {
    u32   blockId;
    u32   outerAbbrevLen;
    bytes lenWordByteOff;
} VexAirBlockFrame;

/**
 * Bit-packed LLVM bitstream writer backed by VexCompilerArena.
 *
 * VexCompilerArena *arena      - compiler arena owning the output byte buffer
 * u8               *data       - growable output byte array
 * bytes             len        - committed byte length
 * bytes             cap        - allocated byte capacity
 * u64               bitBuf     - pending LSB-first bit accumulator
 * u32               bitCount   - number of valid low bits in bitBuf (0..63)
 * u32               abbrevLen  - active block abbreviation code width in bits
 * VexAirBlockFrame  frames[16] - open subblock stack
 * u32               frameDepth - current open subblock nesting depth
 * bool              failed     - true if an invariant or stack overflow occurred
 */
typedef struct VexAirBitWriter {
    VexCompilerArena *arena;
    u8               *data;
    bytes             len;
    bytes             cap;
    u64               bitBuf;
    u32               bitCount;
    u32               abbrevLen;
    VexAirBlockFrame  frames[16];
    u32               frameDepth;
    bool              failed;
} VexAirBitWriter;

/**
 * Deduplicated constant pool entry emitted in a function CONSTANTS_BLOCK.
 *
 * u8  kind  - VexAirValKind of the constant
 * u64 bits  - raw bit pattern (integer value or IEEE 754 float32 bits)
 * u32 valId - assigned LLVM value ID inside FUNCTION_BLOCK
 */
typedef struct VexAirConstEntry {
    u8  kind;
    u64 bits;
    u32 valId;
} VexAirConstEntry;

/**
 * Per-method lowering context translating trimmed .vexc bytecode into AIR bitcode.
 *
 * VexAirBitWriter        *w             - active LLVM bitstream writer
 * VexCompilerArena       *arena         - compiler arena for scratch tables
 * readonly VexCompUnit   *unit          - owning compacted unit
 * readonly VexCompMethod *meth          - trimmed #discrete method being lowered
 * u32                     nextValId     - next LLVM SSA value ID inside FUNCTION_BLOCK
 * u32                    *regAllocaId   - entry-block alloca value ID per virtual register
 * u8                     *regKind       - VexAirValKind per virtual register
 * u8                     *regUnsigned   - 1 when register is unsigned integer
 * u8                     *regNeedAlloca - 1 when register requires an alloca slot
 * u32                    *regSsaVal     - cached LLVM SSA value ID for register
 * u8                     *regSsaValid   - 0 invalid, 1 valid in current BB, 2 permanent across BBs
 * u32                    *labelToBb     - maps .vexc label ID to LLVM basic block index
 * u32                     maxLabel      - allocated size of labelToBb
 * u32                     bbCount       - total LLVM basic blocks declared in FUNCTION_BLOCK
 * VexAirConstEntry       *consts        - deduplicated function constant table
 * u32                     constCount    - number of entries in consts
 * u32                     constCap      - allocated capacity of consts
 * u32                     argRegs[8]    - pending VEX_OP_ARG register queue for next call
 * u32                     argCount      - number of queued arguments
 * u32                     zeroVec4ValId - LLVM value ID of <4 x float> zeroinitializer
 * u32                     zeroVec2IValId - LLVM value ID of <2 x i32> zeroinitializer
 */
typedef struct VexAirLowerCtx {
    VexAirBitWriter        *w;
    VexCompilerArena       *arena;
    readonly VexCompUnit   *unit;
    readonly VexCompMethod *meth;
    u32                     nextValId;
    u32                    *regAllocaId;
    u8                     *regKind;
    u8                     *regUnsigned;
    u8                     *regNeedAlloca;
    u32                    *regSsaVal;
    u8                     *regSsaValid;
    u32                    *labelToBb;
    u32                     maxLabel;
    u32                     bbCount;
    VexAirConstEntry       *consts;
    u32                     constCount;
    u32                     constCap;
    u32                     argRegs[8];
    u32                     argCount;
    u32                     zeroVec4ValId;
    u32                     zeroVec2IValId;
} VexAirLowerCtx;

/**
 * Single compiled AIR shader entry packaged into an MTLB container.
 *
 * VexStr       name       - Metal entry point symbol name
 * VexAirStage  stage      - pipeline stage (vertex, fragment, or kernel)
 * readonly u8 *bitcode    - Darwin-wrapped LLVM/AIR bitcode bytes (0x0B17C0DE)
 * bytes        bitcodeLen - byte length of bitcode
 */
typedef struct VexAirFuncDesc {
    VexStr       name;
    VexAirStage  stage;
    readonly u8 *bitcode;
    bytes        bitcodeLen;
} VexAirFuncDesc;

/**
 * Complete serialized macOS MTLB .metallib binary image in arena memory.
 *
 * u8   *data - MTLB binary bytes starting with "MTLB"
 * bytes len  - total file length in bytes
 */
typedef struct VexAirMetallib {
    u8   *data;
    bytes len;
} VexAirMetallib;

/**
 * Initializes a VexAirBitWriter backed by arena and emits the 4-byte BC\xC0\xDE magic.
 *
 * @param w     bit writer to initialize
 * @param arena compiler arena for buffer growth
 * @return true on success
 */
bool VexAirBitWriter_init(VexAirBitWriter *w, VexCompilerArena *arena);

/**
 * Appends the low bitWidth bits of value (LSB-first) to the LLVM bitstream.
 *
 * @param w        active bit writer
 * @param value    bit payload to emit
 * @param bitWidth number of bits to emit (1..32)
 */
fn VexAirBitWriter_writeBits(VexAirBitWriter *w, u32 value, u32 bitWidth);

/**
 * Appends an unsigned variable-bit-rate (VBR) integer to the LLVM bitstream.
 *
 * @param w     active bit writer
 * @param value unsigned 64-bit integer to encode
 * @param width VBR chunk width in bits (must be >= 2)
 */
fn VexAirBitWriter_writeVbr(VexAirBitWriter *w, u64 value, u32 width);

/**
 * Pads the bitstream with zero bits to the next 32-bit word boundary.
 *
 * @param w active bit writer
 */
fn VexAirBitWriter_align32(VexAirBitWriter *w);

/**
 * Enters an LLVM bitstream subblock and pushes its length-patch frame.
 *
 * @param w         active bit writer
 * @param blockId   LLVM block ID (e.g. 8 for MODULE_BLOCK)
 * @param abbrevLen abbreviation ID bit width inside the new block (>= 2)
 * @return true on success
 */
bool VexAirBitWriter_enterSubblock(VexAirBitWriter *w, u32 blockId, u32 abbrevLen);

/**
 * Exits the innermost LLVM bitstream subblock and patches its 32-bit word length.
 *
 * @param w active bit writer
 * @return true on success
 */
bool VexAirBitWriter_exitBlock(VexAirBitWriter *w);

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
                                      bytes opCount);

/**
 * Finalizes the raw BC\xC0\xDE bitstream and wraps it in a 20-byte Darwin 0x0B17C0DE header.
 *
 * @param w       active bit writer
 * @param outData receives arena-allocated wrapped bitcode buffer
 * @param outLen  receives wrapped bitcode byte length
 * @return true on success
 */
bool VexAirBitWriter_finishWrapped(VexAirBitWriter *w, u8 **outData, bytes *outLen);

/**
 * Computes FIPS 180-4 SHA-256 digest of data into a 32-byte output buffer.
 *
 * @param data   input byte buffer
 * @param len    input byte length
 * @param out32  32-byte destination digest buffer
 */
fn vex_air_sha256(readonly u8 *data, bytes len, u8 out32[32]);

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
                                      bytes *outLen);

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
                                     bytes *outLen);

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
                           VexAirMetallib *outLib);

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
                                u32 *outFnCount);

#endif
