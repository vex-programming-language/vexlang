#ifndef VEX_EMIT_PTX_H
#define VEX_EMIT_PTX_H

#include "compactor/compactor.h"

/**
 * Simplified PTX virtual register kinds lowered from trimmed .vexc bytecode.
 */
typedef enum VexPtxValKind {
    VEX_PTX_VK_VOID    = 0,
    VEX_PTX_VK_PRED    = 1,
    VEX_PTX_VK_U32     = 2,
    VEX_PTX_VK_S32     = 3,
    VEX_PTX_VK_U64     = 4,
    VEX_PTX_VK_F32     = 5,
    VEX_PTX_VK_BUF_U32 = 6,
    VEX_PTX_VK_BUF_S32 = 7,
    VEX_PTX_VK_BUF_F32 = 8
} VexPtxValKind;

/**
 * Serialized CUDA PTX 7.5 assembly module in compiler arena memory, loadable
 * directly via the CUDA Driver API (cuModuleLoadData) with zero nvcc required.
 *
 * char  *data - NUL-terminated PTX text bytes
 * bytes  len  - byte length excluding trailing NUL
 */
typedef struct VexPtxModule {
    char  *data;
    bytes  len;
} VexPtxModule;

/**
 * Growable ASCII text buffer backed by VexCompilerArena for PTX emission.
 */
typedef struct VexPtxBuf {
    VexCompilerArena *arena;
    char             *data;
    bytes             len;
    bytes             cap;
} VexPtxBuf;

/**
 * Per-kernel lowering context mapping .vexc registers to typed PTX registers.
 */
typedef struct VexPtxCtx {
    VexCompilerArena       *arena;
    readonly VexCompUnit   *unit;
    readonly VexCompMethod *meth;
    VexPtxBuf               out;
    u8                     *regKind;
    u32                    *regSlot;
    u32                    *regLenSlot;
    u8                     *regBufElem;
    u32                     cntPred;
    u32                     cntU32;
    u32                     cntS32;
    u32                     cntU64;
    u32                     cntF32;
    u32                     argRegs[8];
    u32                     argCount;
} VexPtxCtx;

/**
 * Lowers a single trimmed #discrete method from a .vexc unit directly into
 * CUDA PTX 7.5 assembly with zero external toolchain binaries (no nvcc).
 *
 * @param arena      compiler arena for output and scratch buffers
 * @param unit       compacted .vexc unit containing meth
 * @param meth       #discrete compute kernel method to lower
 * @param entryName  kernel symbol name emitted in .visible .entry
 * @param smArch     target SM architecture string (e.g. "sm_75", empty defaults to "sm_75")
 * @param localX     workgroup X threads for .reqntid (0 defaults to 64)
 * @param localY     workgroup Y threads for .reqntid (0 defaults to 1)
 * @param localZ     workgroup Z threads for .reqntid (0 defaults to 1)
 * @param outMod     receives serialized PTX text buffer and length
 * @return true on success
 */
bool vex_ptx_emit_discrete_method(VexCompilerArena *arena,
                                  readonly VexCompUnit *unit,
                                  readonly VexCompMethod *meth,
                                  VexStr entryName,
                                  VexStr smArch,
                                  u32 localX,
                                  u32 localY,
                                  u32 localZ,
                                  VexPtxModule *outMod);

/**
 * Finds a #discrete compute kernel method in unit (or matches optional
 * methodName when non-empty) and lowers it directly to PTX 7.5 text.
 *
 * @param arena         compiler arena for allocations
 * @param unit          loaded .vexc unit
 * @param methodName    optional method name filter (empty selects first #discrete)
 * @param smArch        target SM architecture string (empty defaults to "sm_75")
 * @param outMod        receives serialized PTX module
 * @param outMethodName optional output receiving the lowered method name
 * @return true on success
 */
bool vex_ptx_emit_unit(VexCompilerArena *arena,
                       readonly VexCompUnit *unit,
                       VexStr methodName,
                       VexStr smArch,
                       VexPtxModule *outMod,
                       VexStr *outMethodName);

#endif
