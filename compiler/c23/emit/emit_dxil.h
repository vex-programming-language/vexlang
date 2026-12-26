#ifndef VEX_EMIT_DXIL_H
#define VEX_EMIT_DXIL_H

#include "compactor/compactor.h"
#include "emit/emit_air_metallib.h"

/**
 * DirectX 12 DXIL shader model stage classification.
 *
 * VEX_DXIL_STAGE_COMPUTE - Compute shader (cs_6_0, ShaderKind = 5)
 * VEX_DXIL_STAGE_PIXEL   - Pixel/fragment shader (ps_6_0, ShaderKind = 0)
 */
typedef enum VexDxilStage {
    VEX_DXIL_STAGE_COMPUTE = 0,
    VEX_DXIL_STAGE_PIXEL   = 1
} VexDxilStage;

/**
 * Serialized DirectX Container (DXBC) holding SFI0, PSV0, and DXIL (LLVM 3.7
 * bitcode) parts stamped with the official DirectX 12 Agility SDK 1.615+
 * BYPASS validator hash sentinel (16 bytes of 0x01).
 *
 * u8   *data - DXBC container bytes starting with "DXBC"
 * bytes len  - total container byte length
 */
typedef struct VexDxilContainer {
    u8   *data;
    bytes len;
} VexDxilContainer;

/**
 * Deduplicated constant pool entry inside a DXIL FUNCTION_BLOCK.
 */
typedef struct VexDxilConst {
    u8  kind;
    u64 bits;
    u32 valId;
} VexDxilConst;

/**
 * Per-shader DXIL lowering context built atop VexAirBitWriter.
 */
typedef struct VexDxilCtx {
    VexAirBitWriter        *w;
    VexCompilerArena       *arena;
    readonly VexCompUnit   *unit;
    readonly VexCompMethod *meth;
    u32                     nextValId;
    u8                     *regKind;
    u32                    *regAlloca;
    u32                    *regHandleVal;
    u8                     *regBufElem;
    u32                    *labelToBb;
    u32                     maxLabel;
    u32                     bbCount;
    VexDxilConst           *consts;
    u32                     constCount;
    u32                     constCap;
    u32                     argRegs[8];
    u32                     argCount;
} VexDxilCtx;

/**
 * Lowers a single trimmed #discrete method from a .vexc unit directly into a
 * DXBC/DXIL shader binary container with zero external tools (no dxc or dxil.dll).
 * Reuses VexAirBitWriter to emit LLVM 3.7 DXIL bitcode wrapped in SFI0 + PSV0 +
 * DXIL chunks.
 *
 * @param arena      compiler arena for allocations
 * @param unit       compacted .vexc unit containing meth
 * @param meth       #discrete method to lower
 * @param entryName  shader entry symbol name (typically "main")
 * @param stage      target DXIL shader stage (compute or pixel)
 * @param localX     compute numthreads X (0 defaults to 64)
 * @param localY     compute numthreads Y (0 defaults to 1)
 * @param localZ     compute numthreads Z (0 defaults to 1)
 * @param outCont    receives serialized DXBC/DXIL container bytes and length
 * @return true on success
 */
bool vex_dxil_emit_discrete_method(VexCompilerArena *arena,
                                   readonly VexCompUnit *unit,
                                   readonly VexCompMethod *meth,
                                   VexStr entryName,
                                   VexDxilStage stage,
                                   u32 localX,
                                   u32 localY,
                                   u32 localZ,
                                   VexDxilContainer *outCont);

/**
 * Finds a #discrete shader method in unit (or matches optional methodName when
 * non-empty) and lowers it directly into a DX12 DXBC/DXIL container binary.
 *
 * @param arena         compiler arena for allocations
 * @param unit          loaded .vexc unit
 * @param methodName    optional method name filter (empty selects first #discrete)
 * @param stageOverride -1 to auto-detect stage, or VexDxilStage value
 * @param outCont       receives serialized DXBC/DXIL container
 * @param outMethodName optional output receiving the lowered method name
 * @return true on success
 */
bool vex_dxil_emit_unit(VexCompilerArena *arena,
                        readonly VexCompUnit *unit,
                        VexStr methodName,
                        i32 stageOverride,
                        VexDxilContainer *outCont,
                        VexStr *outMethodName);

#endif
