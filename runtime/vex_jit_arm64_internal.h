#ifndef VEX_JIT_ARM64_INTERNAL_H
#define VEX_JIT_ARM64_INTERNAL_H

#include "vex_jit_arm64.h"
#include "vex_arm64_enc.h"

#define VEX_JIT_MAX_ARGS     64u
#define VEX_JIT_CALLEE_GPRS  9u
#define VEX_JIT_CALLER_GPRS  11u
#define VEX_JIT_CALLEE_FPRS  8u
#define VEX_JIT_CALLER_FPRS  4u

/**
 * Storage classification for JIT virtual registers.
 */
typedef enum VexJitValKind {
    VEX_JK_INT    = 0,
    VEX_JK_UINT   = 1,
    VEX_JK_STR    = 2,
    VEX_JK_F64    = 3,
    VEX_JK_SLICE  = 4,
    VEX_JK_HANDLE = 5,
    VEX_JK_SECURE = 6,
    VEX_JK_WIDE   = 7
} VexJitValKind;

/**
 * Linear-scan sub-value interval for one 64-bit register half.
 *
 * u16  vreg        - owning virtual register index
 * u8   part        - 0 for low half, 1 for high half
 * u8   isFp        - 1 when allocated in SIMD/FP register bank
 * u32  startPc     - first bytecode PC using or defining this sub-value
 * u32  endPc       - last bytecode PC using or defining this sub-value
 * u64  weight      - loop-weighted spill priority
 * bool crossesCall - true when live across any C helper or method call
 * i8   physReg     - assigned ARM64 register number or -1 when spilled
 * i32  spillOff    - stack frame offset when physReg < 0
 */
typedef struct VexJitSv {
    u16  vreg;
    u8   part;
    u8   isFp;
    u32  startPc;
    u32  endPc;
    u64  weight;
    bool crossesCall;
    i8   physReg;
    i32  spillOff;
} VexJitSv;

/**
 * Deferred direct BL call patch targeting another compiled JIT method.
 *
 * u32 instrIdx        - instruction word index of the BL in the code buffer
 * u32 targetMethodIdx - global method index in VexJitContext.methods
 */
typedef struct VexJitCallPatch {
    u32 instrIdx;
    u32 targetMethodIdx;
} VexJitCallPatch;

/**
 * Per-method analysis, register-allocation, and frame-layout state.
 *
 * VexJitContext     *ctx             - owning JIT context (borrowed)
 * const VexVmUnit   *unit            - owning bytecode unit (borrowed)
 * const VexVmMethod *method          - optimized method view (borrowed)
 * u32                unitIdx         - unit index in ctx
 * u32                methodIdx       - method index within unit
 * u16                regCount        - virtual register count
 * u8                *kinds           - per-vreg VexJitValKind array
 * u32               *defCount        - per-vreg static definition counts
 * bool              *isConst         - single-def constant flags
 * u64               *constVal        - folded 64-bit constant values
 * bool              *isDeadConst     - constant-only vregs elided from emission
 * u32               *vregToSvLo      - vreg to low sub-value index map
 * u32               *vregToSvHi      - vreg to high sub-value index map
 * u32               *vregWideOff     - stack offset for wide 32-byte vregs
 * VexJitSv          *svs             - sub-value interval array
 * u32                svCount         - number of sub-values
 * u32               *labelRefs       - incoming branch counts per label
 * u32               *labelOffs       - emitted word offsets per label
 * VexArm64Patch     *patches         - intra-method branch patch list
 * u32                patchCount      - number of queued branch patches
 * u32                patchCap        - allocated capacity of patches
 * u32                epilogueLabel   - synthetic label index for epilogue
 * u32                saveAreaBytes   - callee-saved register save area size
 * u32                spillBaseOff    - frame offset of scalar spill slots
 * u32                wideBaseOff     - frame offset of wide value slots
 * u32                callArgsOff     - frame offset of outgoing VexVmVal args
 * u32                argHintsOff     - frame offset of outgoing arg reg hints
 * u32                tmpValOff       - frame offset of scratch VexVmVal pair
 * u32                inArgsOff       - frame offset storing uniform args pointer
 * u32                inArgcOff       - frame offset storing uniform argc
 * u32                retPtrOff       - frame offset storing uniform outRet pointer
 * u32                frameBytes      - 16-byte aligned total stack frame size
 * bool               hasFastAbi      - true when scalar fast ABI is eligible
 * bool               hasAnyCall      - true when method emits any call opcode
 * bool               hasBuiltinOrCap - true when method calls builtin/cap/extern
 * bool               usedCalleeGpr   - used flags for x20..x28
 * bool               usedCalleeFpr   - used flags for d8..d15
 * u8                 savedGprList    - compact list of callee-saved GPRs
 * u32                savedGprCount   - count of saved GPRs
 * u8                 savedFprList    - compact list of callee-saved FPRs
 * u32                savedFprCount   - count of saved FPRs
 * u8                 retKind         - VexJitValKind of return value
 */
typedef struct VexJitMethodState {
    VexJitContext     *ctx;
    const VexVmUnit   *unit;
    const VexVmMethod *method;
    u32                unitIdx;
    u32                methodIdx;
    u16                regCount;
    u8                *kinds;
    u32               *defCount;
    bool              *isConst;
    u64               *constVal;
    bool              *isDeadConst;
    u32               *vregToSvLo;
    u32               *vregToSvHi;
    u32               *vregWideOff;
    VexJitSv          *svs;
    u32                svCount;
    u32               *labelRefs;
    u32               *labelOffs;
    VexArm64Patch     *patches;
    u32                patchCount;
    u32                patchCap;
    u32                epilogueLabel;
    u32                saveAreaBytes;
    u32                spillBaseOff;
    u32                wideBaseOff;
    u32                callArgsOff;
    u32                argHintsOff;
    u32                tmpValOff;
    u32                inArgsOff;
    u32                inArgcOff;
    u32                retPtrOff;
    u32                frameBytes;
    bool               hasFastAbi;
    bool               hasAnyCall;
    bool               hasBuiltinOrCap;
    bool               usedCalleeGpr[VEX_JIT_CALLEE_GPRS];
    bool               usedCalleeFpr[VEX_JIT_CALLEE_FPRS];
    u8                 savedGprList[VEX_JIT_CALLEE_GPRS];
    u32                savedGprCount;
    u8                 savedFprList[VEX_JIT_CALLEE_FPRS];
    u32                savedFprCount;
    u8                 retKind;
    bool              *stackSlice;
    u32               *stackSliceOff;
    u32               *stackSliceBytes;
    bool               hasCarryLoop;
    u32                carryHdrPc;
    u32                carryCmpPc;
    u32                carryBrPc;
    u32                carryJmpPc;
    u32                carryExitLbl;
    u32                carryGetPc;
    u32                carryAboveGetPc;
    u32                carryIdxAddPc;
    u32                carryByteGetPc;
    u32                carryIncPc;
    u32                carrySetPc;
    u32                carrySv;
    u32                carryPtrSv;
    u32                carryBytePtrSv;
    u16                carryArrReg;
    u16                carryByteStrReg;
    u16                carryIdxReg;
    u16                carryLimitReg;
    u16                carryValReg;
    bool               carryIsUnsigned;
    bool               carryUseCountdown;
} VexJitMethodState;

/**
 * Unit-wide link table for cross-method BL patches during compilation.
 *
 * VexJitCallPatch *callPatches    - dynamic array of pending BL patches
 * u32              callPatchCount - number of pending patches
 * u32              callPatchCap   - allocated capacity of callPatches
 */
typedef struct VexJitUnitPlan {
    VexJitCallPatch *callPatches;
    u32              callPatchCount;
    u32              callPatchCap;
} VexJitUnitPlan;

typedef u64 (*VexJitFastFn)(VexVmThread *t, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6);
typedef bool (*VexJitUniformFn)(VexVmThread *t, const VexVmVal *args, u16 argc, VexVmVal *outRet);

#endif
