#ifndef VEX_MACHO_ARM64_INTERNAL_H
#define VEX_MACHO_ARM64_INTERNAL_H

#include "vex_macho_arm64.h"
#include "vex_arm64_enc.h"
#include "vex_crypto.h"
#include "vex_jit_arm64.h"

#define VEX_MACHO_PAGE_SIZE         0x4000ULL
#define VEX_MACHO_TEXT_VMADDR       0x100000000ULL
#define VEX_MACHO_ARENA_BSS_SIZE    (16u * 1024u)
#define VEX_MACHO_STACK_ARG_FAST    32u
#define VEX_MACHO_DATA_HEADER_BYTES 192u

/**
 * Interned NUL-terminated string entry for the __TEXT,__cstring section.
 *
 * string text - borrowed string pointer
 * u32    off  - byte offset within __cstring
 * u32    len  - byte length excluding NUL terminator
 */
typedef struct VexMachoStr {
    const char * text;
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
 * Deferred BL branch relocation record targeting a stub, method, or external symbol.
 *
 * u32 instrIdx   - instruction word index of BL in code buffer
 * u32 targetKind - 0=micro-runtime stub, 1=compiled Vex method, 2=external symbol
 * u32 targetIdx  - stub ID, global method index, or external symbol index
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
 * u32 writeF64Off  - stdout decimal floating-point stub
 * u32 fix64DivOff  - signed Q32.32 fixed-point division stub
 * u32 splitLineOff - string line-splitter stub returning string[] slice
 * u32 u64ToStrOff  - arena-allocated unsigned decimal string formatter stub
 * u32 i64ToStrOff  - arena-allocated signed decimal string formatter stub
 * u32 entryOff     - LC_MAIN or _main entry stub initializing arena and calling main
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
    u32 writeF64Off;
    u32 fix64DivOff;
    u32 splitLineOff;
    u32 u64ToStrOff;
    u32 i64ToStrOff;
    u32 strAppendOff;
    u32 strReserveOff;
    u32 strDeconOff;
    u32 bitsToStrOff;
    u32 classFindOff;
    u32 classIsInstOff;
    u32 classFieldsOff;
    u32 classStrSliceOff;
    u32 soaAllocOff;
    u32 soaFindColOff;
    u32 soaCopyOff;
    u32 entryOff;
} VexMachoStubs;

/**
 * Mach-O 64-bit relocation entry for MH_OBJECT emission.
 *
 * u32 address - byte offset inside __text section
 * u32 word    - packed symbolnum/pcrel/length/extern/type bitfield
 */
typedef struct VexMachoObjReloc {
    u32 address;
    u32 word;
} VexMachoObjReloc;

/**
 * Emitted O(1) PC-relative jump table record for dense switch and if/else-if chains.
 *
 * u32 adrIdx     - word index of the ADR x16, #0 base-PC instruction in __text
 * u32 entryBase  - starting slot index in VexMachoCtx.jtTargets
 * u32 entryCount - number of 32-bit signed-offset slots in this jump table
 */
typedef struct VexMachoJt {
    u32 adrIdx;
    u32 entryBase;
    u32 entryCount;
} VexMachoJt;

/**
 * Pending per-method jump-table slot target resolved either by label ID or bytecode PC.
 *
 * u32  jtEntryIdx - global slot index in VexMachoCtx.jtTargets
 * u32  targetId   - Vex bytecode label ID (when byPc is false) or bytecode PC (when byPc is true)
 * bool byPc       - true to resolve when method emission reaches targetId PC
 */
typedef struct VexMachoJtPending {
    u32  jtEntryIdx;
    u32  targetId;
    bool byPc;
} VexMachoJtPending;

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
 * string             *extSyms        - interned external C symbol names (unprefixed)
 * u32                 extSymCount    - number of interned external symbols
 * u32                 extSymCap      - allocated capacity of extSyms
 * VexMachoStubs       stubs          - word offsets of emitted stubs
 * u32                 trapStrIdx     - interned index of trap string
 * u32                 trueStrIdx     - interned index of "true"
 * u32                 falseStrIdx    - interned index of "false"
 * u32                 nlStrIdx       - interned index of newline
 * u32                 dotStrIdx      - interned index of decimal point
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
    const char *             *extSyms;
    u32                 extSymCount;
    u32                 extSymCap;
    VexMachoStubs       stubs;
    VexMachoJt         *jts;
    u32                 jtCount;
    u32                 jtCap;
    u32                *jtTargets;
    u32                 jtEntryCount;
    u32                 jtEntryCap;
    u32                 trapStrIdx;
    u32                 trueStrIdx;
    u32                 falseStrIdx;
    u32                 nlStrIdx;
    u32                 dotStrIdx;
    u8                 *reflectBlob;
    u32                 reflectBytes;
    bool                isObj;
    bool                usesSoa;
    bool                usesTrace;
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
 * bool addrTaken   - true when scalar address is taken (must reside in stack slot)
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
    bool addrTaken;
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
 * u32                coldTrapLabel - synthetic cold trap stub label index
 * bool               hasColdTrap   - true when any guard jumps to coldTrapLabel
 * u32                frameBytes    - 16-byte aligned stack frame size
 * u32                argSlotsOff   - frame offset of outgoing arg slots
 * u32                argHintsOff   - frame offset of outgoing arg hints
 * u32                maxCallArgs   - dynamic max outgoing call arg count in this method
 * bool               hasAnyCall    - true when method emits any call
 * bool               usedCalleeGpr - used flags for x20..x28
 * u8                 savedGprList  - compact list of callee-saved GPRs
 * u32                savedGprCount - count of callee-saved GPRs
 * bool              *stackSlice    - per-vreg stack-allocated slice flags
 * u32               *stackSliceOff - per-vreg stack slice frame byte offsets
 * u32               *stackSliceBytes - per-vreg stack slice byte sizes
 * u32                vecScratchOff - frame offset of 176-byte NEON loop scratch save area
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
    u32                coldTrapLabel;
    bool               hasColdTrap;
    u32                frameBytes;
    u32                argSlotsOff;
    u32                argHintsOff;
    u32                maxCallArgs;
    bool               hasAnyCall;
    bool               usedCalleeGpr[10];
    u8                 savedGprList[10];
    u32                savedGprCount;
    bool               usedCalleeFpr[8];
    u8                 savedFprList[8];
    u32                savedFprCount;
    bool               framelessLeaf;
    bool              *stackSlice;
    u32               *stackSliceOff;
    u32               *stackSliceBytes;
    bool              *stackObj;
    u32               *stackObjOff;
    u32               *stackObjBytes;
    u32                vecScratchOff;
} VexMachoMState;

/**
 * Recognized counted slice loop descriptor for ARM64 NEON 128-bit auto-vectorization.
 *
 * u8   kind            - 1=slice-slice map, 2=slice-scalar map, 3=AXPY, 4=sum reduction, 5=dot reduction
 * u8   op              - arithmetic opcode (ADD, SUB, MUL, DIV)
 * u8   elemSize        - element byte width (4 or 8)
 * u8   elemKind        - element storage kind (0=signed int, 1=unsigned int, 3=f64)
 * u8   lanes           - NEON lane count per 128-bit vector (2 or 4)
 * bool scalarFirst     - true when scalar operand appears on the left of op
 * bool scalarIsImm     - true when scalar operand is an immediate constant defined in the loop body
 * bool limitIsSliceLen - true when loop bound is loaded from limitSliceReg.len
 * u16  idxReg          - induction variable virtual register
 * u16  limitReg        - loop bound virtual register when limitIsSliceLen is false
 * u16  limitSliceReg   - slice virtual register when limitIsSliceLen is true
 * u16  dstSlice        - destination slice virtual register for map and AXPY loops
 * u16  srcASlice       - primary source slice virtual register
 * u16  srcBSlice       - secondary source slice virtual register for binary map and dot loops
 * u16  scalarReg       - loop-invariant scalar operand virtual register
 * u16  accReg          - reduction accumulator virtual register
 * u64  scalarImm       - raw 64-bit constant bit-pattern when scalarIsImm is true
 * u32  hdrPc           - bytecode PC of loop header LABEL
 * u32  endPc           - bytecode PC of loop back-edge JMP
 */
typedef struct VexMachoVecLoop {
    u8   kind;
    u8   op;
    u8   elemSize;
    u8   elemKind;
    u8   lanes;
    bool scalarFirst;
    bool scalarIsImm;
    bool limitIsSliceLen;
    u16  idxReg;
    u16  limitReg;
    u16  limitSliceReg;
    u16  dstSlice;
    u16  srcASlice;
    u16  srcBSlice;
    u16  scalarReg;
    u16  accReg;
    u64  scalarImm;
    u32  hdrPc;
    u32  endPc;
} VexMachoVecLoop;

/**
 * Symbolic body value entry used during single-block auto-vectorization matching.
 *
 * u8   tag         - 0=none, 1=slice load, 2=slice-slice op, 3=slice-scalar op, 4=AXPY, 5=body const
 * u8   op          - arithmetic opcode for compound values
 * u8   elemSize    - element byte width (4 or 8)
 * u8   elemKind    - element storage kind (0=signed int, 1=unsigned int, 3=f64)
 * bool scalarFirst - true when scalar operand is on the left
 * bool scalarIsImm - true when scalar operand uses scalarImm instead of scalarReg
 * u16  vreg        - virtual register holding this value
 * u16  sliceA      - primary source slice virtual register
 * u16  sliceB      - secondary source slice or destination slice for AXPY
 * u16  scalarReg   - invariant scalar operand virtual register
 * u64  scalarImm   - raw 64-bit constant bit-pattern for body constants
 */
typedef struct VexMachoVecVal {
    u8   tag;
    u8   op;
    u8   elemSize;
    u8   elemKind;
    bool scalarFirst;
    bool scalarIsImm;
    u16  vreg;
    u16  sliceA;
    u16  sliceB;
    u16  scalarReg;
    u64  scalarImm;
} VexMachoVecVal;

#endif
