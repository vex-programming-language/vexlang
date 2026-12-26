#ifndef VEX_EMIT_SPIRV_H
#define VEX_EMIT_SPIRV_H

#include "compactor/compactor.h"

/**
 * SPIR-V shader execution model stages supported by the direct emitter.
 *
 * VEX_SPV_STAGE_COMPUTE  - GLCompute shader stage (ExecutionModel = 5)
 * VEX_SPV_STAGE_FRAGMENT - Fragment shader stage (ExecutionModel = 4)
 */
typedef enum VexSpvStage {
    VEX_SPV_STAGE_COMPUTE  = 0,
    VEX_SPV_STAGE_FRAGMENT = 1
} VexSpvStage;

/**
 * Simplified SPIR-V scalar, vector, and storage buffer register kinds.
 */
typedef enum VexSpvValKind {
    VEX_SPV_VK_VOID     = 0,
    VEX_SPV_VK_BOOL     = 1,
    VEX_SPV_VK_I32      = 2,
    VEX_SPV_VK_U32      = 3,
    VEX_SPV_VK_F32      = 4,
    VEX_SPV_VK_VEC4     = 5,
    VEX_SPV_VK_BUF_U32  = 6,
    VEX_SPV_VK_BUF_I32  = 7,
    VEX_SPV_VK_BUF_F32  = 8,
    VEX_SPV_VK_BUF_VEC4 = 9
} VexSpvValKind;

/**
 * Growable 32-bit SPIR-V word stream backed by VexCompilerArena.
 *
 * VexCompilerArena *arena - compiler arena owning the word array
 * u32              *words - little-endian SPIR-V 32-bit instruction words
 * bytes             len   - number of emitted 32-bit words
 * bytes             cap   - allocated capacity in 32-bit words
 */
typedef struct VexSpvWordBuf {
    VexCompilerArena *arena;
    u32              *words;
    bytes             len;
    bytes             cap;
} VexSpvWordBuf;

/**
 * Deduplicated global OpConstant pool entry.
 *
 * u8  kind  - VexSpvValKind (BOOL, I32, U32, or F32)
 * u32 bits  - 32-bit payload bits
 * u32 id    - assigned SPIR-V SSA result id
 */
typedef struct VexSpvConstEntry {
    u8  kind;
    u32 bits;
    u32 id;
} VexSpvConstEntry;

/**
 * Complete serialized SPIR-V binary image in arena memory.
 *
 * u8   *data - binary bytes starting with 0x07230203 (little-endian)
 * bytes len  - total byte length (always a multiple of 4)
 */
typedef struct VexSpvModule {
    u8   *data;
    bytes len;
} VexSpvModule;

/**
 * Per-shader lowering context holding section word buffers and SPIR-V id maps.
 */
typedef struct VexSpvCtx {
    VexCompilerArena       *arena;
    readonly VexCompUnit   *unit;
    readonly VexCompMethod *meth;
    VexSpvStage             stage;
    VexSpvWordBuf           caps;
    VexSpvWordBuf           names;
    VexSpvWordBuf           decor;
    VexSpvWordBuf           types;
    VexSpvWordBuf           funcs;
    u32                     nextId;
    u32                     glslExtId;
    u32                     tyVoid;
    u32                     tyFnVoid;
    u32                     tyBool;
    u32                     tyI32;
    u32                     tyU32;
    u32                     tyF32;
    u32                     tyVec4;
    u32                     tyUVec3;
    u32                     ptrFnBool;
    u32                     ptrFnI32;
    u32                     ptrFnU32;
    u32                     ptrFnF32;
    u32                     ptrFnVec4;
    u32                     ptrSbI32;
    u32                     ptrSbU32;
    u32                     ptrSbF32;
    u32                     ptrSbVec4;
    u32                     ptrInUVec3;
    u32                     ptrInU32;
    u32                     ptrInVec4;
    u32                     ptrOutVec4;
    u32                     varGid;
    u32                     varFragCoord;
    u32                     varFragOut;
    u32                     varParams;
    u32                     tyParamsStruct;
    u32                     ptrSbParams;
    u32                     constI32Zero;
    u32                     constU32Zero;
    u32                     constF32Zero;
    u32                     constBoolTrue;
    u32                     constBoolFalse;
    VexSpvConstEntry       *consts;
    u32                     constCount;
    u32                     constCap;
    u8                     *regKind;
    u32                    *regVarId;
    u32                    *regBufVarId;
    u8                     *regBufElemKind;
    u32                     argRegs[8];
    u32                     argCount;
} VexSpvCtx;

/**
 * Lowers a single trimmed `#discrete` method from a `.vexc` unit directly into
 * a standalone SPIR-V 1.3 binary module with zero external tools (no glslang).
 *
 * @param arena     compiler arena for allocations
 * @param unit      compacted `.vexc` unit containing the method
 * @param meth      `#discrete` method to lower
 * @param entryName entry point name emitted in OpEntryPoint (typically "main")
 * @param stage     SPIR-V pipeline stage (compute or fragment)
 * @param localX    compute workgroup local_size_x (0 defaults to 64)
 * @param localY    compute workgroup local_size_y (0 defaults to 1)
 * @param localZ    compute workgroup local_size_z (0 defaults to 1)
 * @param outMod    receives serialized SPIR-V binary bytes and length
 * @return true on success
 */
bool vex_spirv_emit_discrete_method(VexCompilerArena *arena,
                                    readonly VexCompUnit *unit,
                                    readonly VexCompMethod *meth,
                                    VexStr entryName,
                                    VexSpvStage stage,
                                    u32 localX,
                                    u32 localY,
                                    u32 localZ,
                                    VexSpvModule *outMod);

/**
 * Finds the first `#discrete` shader method in unit (or matches optional
 * methodName when non-empty) and lowers it directly to a SPIR-V 1.3 binary.
 *
 * @param arena        compiler arena for allocations
 * @param unit         loaded `.vexc` unit
 * @param methodName   optional method name filter (empty selects first `#discrete`)
 * @param stageOverride -1 to auto-detect stage, or VexSpvStage value
 * @param outMod       receives serialized SPIR-V binary bytes
 * @param outMethodName optional output receiving the lowered method name
 * @return true on success
 */
bool vex_spirv_emit_unit(VexCompilerArena *arena,
                         readonly VexCompUnit *unit,
                         VexStr methodName,
                         i32 stageOverride,
                         VexSpvModule *outMod,
                         VexStr *outMethodName);

#endif
