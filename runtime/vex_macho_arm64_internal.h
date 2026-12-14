#ifndef VEX_MACHO_ARM64_INTERNAL_H
#define VEX_MACHO_ARM64_INTERNAL_H

#include "vex_macho_arm64.h"
#include "vex_arm64_enc.h"
#include "vex_crypto.h"
#include "vex_jit_arm64.h"

#define VEX_MACHO_PAGE_SIZE      0x4000ULL
#define VEX_MACHO_TEXT_VMADDR    0x100000000ULL
#define VEX_MACHO_ARENA_BSS_SIZE (4u * 1024u * 1024u)
#define VEX_MACHO_MAX_ARGS       32u

/**
 * Interned NUL-terminated string entry for the __TEXT,__cstring section.
 *
 * string text - borrowed string pointer
 * u32    off  - byte offset within __cstring
 * u32    len  - byte length excluding NUL terminator
 */
typedef struct VexMachoStr {
    string text;
    u32    off;
    u32    len;
} VexMachoStr;

/**
 * Deferred ADRP+ADD PC-relative relocation record.
 *
 * u32 instrIdx   - instruction word index of ADRP in code buffer
 * u32 rd         - destination register
 * u32 targetKind - 0=__cstring, 1=__data, 2=__bss
 * u32 targetOff  - byte offset within target section
 */
typedef struct VexMachoAdrpFix {
    u32 instrIdx;
    u32 rd;
    u32 targetKind;
    u32 targetOff;
} VexMachoAdrpFix;

/**
 * Deferred BL branch relocation record targeting a stub or compiled method.
 *
 * u32 instrIdx   - instruction word index of BL in code buffer
 * u32 targetKind - 0=micro-runtime stub, 1=compiled Vex method
 * u32 targetIdx  - stub ID or global method index
 */
typedef struct VexMachoBlFix {
    u32 instrIdx;
    u32 targetKind;
    u32 targetIdx;
} VexMachoBlFix;

/**
 * Instruction word offsets of embedded micro-runtime ARM64 stubs.
 *
 * u32 strlenOff    - C string length stub
 * u32 streqOff     - C string equality stub
 * u32 allocOff     - arena bump allocator stub
 * u32 freeOff      - LIFO arena free stub
 * u32 nanosOff     - cntvct_el0/cntfrq_el0 monotonic nanosecond clock stub
 * u32 writeCstrOff - stdout C string syscall stub
 * u32 writeU64Off  - stdout unsigned decimal integer stub
 * u32 writeI64Off  - stdout signed decimal integer stub
 * u32 writeBoolOff - stdout boolean literal stub
 * u32 writeNlOff   - stdout newline stub
 * u32 trapOff      - stderr trap message + exit(1) stub
 * u32 entryOff     - LC_MAIN entry stub initializing arena and calling main
 */
typedef struct VexMachoStubs {
    u32 strlenOff;
    u32 streqOff;
    u32 allocOff;
    u32 freeOff;
    u32 nanosOff;
    u32 writeCstrOff;
    u32 writeU64Off;
    u32 writeI64Off;
    u32 writeBoolOff;
    u32 writeNlOff;
    u32 trapOff;
    u32 entryOff;
} VexMachoStubs;

/**
 * Whole-image compilation and linking context for direct Mach-O emission.
 *
 * VexVmUnit         **units          - loaded bytecode units (borrowed)
 * u32                 unitCount      - number of loaded units
 * const VexVmUnit   **mUnits         - owning unit per global method
 * const VexVmMethod **methods        - method pointer per global method
 * u32                *methodOffs     - emitted code word offset per method
 * u32                 methodCount    - total global method count
 * u32                *unitModVarBase - base modvar slot per unit in __data
 * VexMachoStr        *strs           - interned string table
 * u32                 strCount       - number of interned strings
 * u32                 strCap         - allocated capacity of strs
 * u32                 strBytes       - total byte length of __cstring
 * VexMachoAdrpFix    *adrps          - pending ADRP+ADD relocations
 * u32                 adrpCount      - count of pending ADRP relocations
 * u32                 adrpCap        - allocated capacity of adrps
 * VexMachoBlFix      *bls            - pending BL relocations
 * u32                 blCount        - count of pending BL relocations
 * u32                 blCap          - allocated capacity of bls
 * VexMachoStubs       stubs          - word offsets of emitted stubs
 * u32                 trapStrIdx     - interned index of trap string
 * u32                 trueStrIdx     - interned index of "true"
 * u32                 falseStrIdx    - interned index of "false"
 * u32                 nlStrIdx       - interned index of newline
 * bool                failed         - sticky failure flag
 */
typedef struct VexMachoCtx {
    VexVmUnit         **units;
    u32                 unitCount;
    const VexVmUnit   **mUnits;
    const VexVmMethod **methods;
    u32                *methodOffs;
    u32                 methodCount;
    u32                *unitModVarBase;
    VexMachoStr        *strs;
    u32                 strCount;
    u32                 strCap;
    u32                 strBytes;
    VexMachoAdrpFix    *adrps;
    u32                 adrpCount;
    u32                 adrpCap;
    VexMachoBlFix      *bls;
    u32                 blCount;
    u32                 blCap;
    VexMachoStubs       stubs;
    u32                 trapStrIdx;
    u32                 trueStrIdx;
    u32                 falseStrIdx;
    u32                 nlStrIdx;
    bool                failed;
} VexMachoCtx;

/**
 * Linear-scan sub-value interval for standalone Mach-O register allocation.
 *
 * u16  vreg        - owning virtual register index
 * u8   part        - 0 for low half, 1 for high half
 * u8   isFp        - reserved FP bank flag
 * u32  startPc     - first bytecode PC touching this sub-value
 * u32  endPc       - last bytecode PC touching this sub-value
 * u64  weight      - loop-weighted spill priority
 * bool crossesCall - true when live across a call or stub
 * i8   physReg     - assigned ARM64 GPR or -1 when spilled
 * i32  spillOff    - stack frame offset when physReg < 0
 */
typedef struct VexMachoSv {
    u16  vreg;
    u8   part;
    u8   isFp;
    u32  startPc;
    u32  endPc;
    u64  weight;
    bool crossesCall;
    i8   physReg;
    i32  spillOff;
} VexMachoSv;

/**
 * Per-method compilation state for direct Mach-O code generation.
 *
 * VexMachoCtx       *mc            - owning Mach-O context (borrowed)
 * const VexVmUnit   *unit          - owning bytecode unit (borrowed)
 * const VexVmMethod *method        - optimized method view (borrowed)
 * u32                unitIdx       - unit index in mc
 * u16                regCount      - virtual register count
 * u8                *kinds         - per-vreg storage kind tags
 * u32               *defCount      - static definition count per vreg
 * bool              *isConst       - single-def constant flags
 * u64               *constVal      - folded constant values
 * bool              *isDeadConst   - constant-only vregs elided from emission
 * u32               *vregToSvLo    - vreg to low sub-value map
 * u32               *vregToSvHi    - vreg to high sub-value map
 * VexMachoSv        *svs           - sub-value interval table
 * u32                svCount       - number of sub-values
 * u32               *labelRefs     - incoming branch counts per label
 * u32               *labelOffs     - emitted word offsets per label
 * VexArm64Patch     *patches       - intra-method branch patch table
 * u32                patchCount    - number of pending patches
 * u32                patchCap      - allocated capacity of patches
 * u32                epilogueLabel - synthetic epilogue label index
 * u32                frameBytes    - 16-byte aligned stack frame size
 * u32                argSlotsOff   - frame offset of outgoing arg slots
 * u32                argHintsOff   - frame offset of outgoing arg hints
 * bool               hasAnyCall    - true when method emits any call
 * bool               usedCalleeGpr - used flags for x20..x28
 * u8                 savedGprList  - compact list of callee-saved GPRs
 * u32                savedGprCount - count of callee-saved GPRs
 */
typedef struct VexMachoMState {
    VexMachoCtx       *mc;
    const VexVmUnit   *unit;
    const VexVmMethod *method;
    u32                unitIdx;
    u16                regCount;
    u8                *kinds;
    u32               *defCount;
    bool              *isConst;
    u64               *constVal;
    bool              *isDeadConst;
    u32               *vregToSvLo;
    u32               *vregToSvHi;
    VexMachoSv        *svs;
    u32                svCount;
    u32               *labelRefs;
    u32               *labelOffs;
    VexArm64Patch     *patches;
    u32                patchCount;
    u32                patchCap;
    u32                epilogueLabel;
    u32                frameBytes;
    u32                argSlotsOff;
    u32                argHintsOff;
    bool               hasAnyCall;
    bool               usedCalleeGpr[10];
    u8                 savedGprList[10];
    u32                savedGprCount;
    bool              *stackSlice;
    u32               *stackSliceOff;
    u32               *stackSliceBytes;
} VexMachoMState;

#endif
