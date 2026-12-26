#ifndef VEX_X86_64_CODEGEN_H
#define VEX_X86_64_CODEGEN_H

#include "vex_vm.h"
#include "vex_x86_64_enc.h"

#define VEX_X64_MAX_UNITS 64u
#define VEX_X64_CALLEE_POOL_COUNT 5u

/**
 * Flattened method table entry mapping a global x86-64 method ID back to its
 * owning loaded `.vexc` unit and local method index.
 *
 * u32 unitIdx   - index into VexX64ModuleCtx.units
 * u32 localIdx  - index into owning unit's methods array
 * u32 globalIdx - global method ID used in VEX_X64_FIX_CALL_METHOD fixups
 */
typedef struct VexX64MethodSlot {
    u32 unitIdx;
    u32 localIdx;
    u32 globalIdx;
} VexX64MethodSlot;

/**
 * Multi-unit linking context shared across all methods during x86-64 lowering.
 *
 * const VexVmUnit *const *units          - loaded units (units[0] is the entry unit)
 * u32                     unitCount      - number of loaded units
 * VexX64MethodSlot       *slots          - flattened global method table across all units
 * u32                     slotCount      - total number of methods across all units
 * u32                    *unitMethodBase - starting global method ID for each unit
 */
typedef struct VexX64ModuleCtx {
    const VexVmUnit *const *units;
    u32                     unitCount;
    VexX64MethodSlot       *slots;
    u32                     slotCount;
    u32                    *unitMethodBase;
} VexX64ModuleCtx;

/**
 * Per-method x86-64 callee-saved register allocation and stack frame layout.
 *
 * u8  *physReg                          - physical GPR per vreg (RBX/R12..R15) or 0xFF when spilled
 * i32 *spillDisp                        - negative RBP displacement per vreg when spilled
 * u8   savedRegs[VEX_X64_CALLEE_POOL_COUNT] - callee-saved GPRs actually used by the method
 * u32  savedCount                       - count of saved callee-saved GPRs (0..5)
 * u32  spillCount                       - count of stack-spilled virtual registers
 * u32  frameBytes                       - 16-byte-aligned total frame size subtracted from RSP
 * u32  regCount                         - virtual register count of the method
 */
typedef struct VexX64RegAlloc {
    u8  *physReg;
    i32 *spillDisp;
    u8   savedRegs[VEX_X64_CALLEE_POOL_COUNT];
    u32  savedCount;
    u32  spillCount;
    u32  frameBytes;
    u32  regCount;
} VexX64RegAlloc;

/**
 * Shared lowering output from one or more `.vexc` units to position-independent
 * x86-64 machine code, rodata strings, and rel32 fixups, ready to be packaged
 * into macOS Mach-O, Linux ELF64, or Windows PE32+ executables.
 *
 * VexX64Buf     code        - emitted x86-64 machine code (stubs + methods)
 * VexX64Buf     rodata      - length-prefixed read-only string pool
 * VexX64FixList fixups      - pending rel32 fixups for calls, stubs, rodata, data, and Win32 IAT
 * u32           stubOffs[]  - byte offsets of built-in runtime stubs inside code
 * u32          *methodOffs  - byte offsets of each lowered global method inside code
 * u32           methodCount - number of entries in methodOffs
 * u32           entryOff    - byte offset of entry `main` inside code
 */
typedef struct VexX64CodegenOut {
    VexX64Buf     code;
    VexX64Buf     rodata;
    VexX64FixList fixups;
    u32           stubOffs[VEX_X64_STUB_COUNT];
    u32          *methodOffs;
    u32           methodCount;
    u32           entryOff;
} VexX64CodegenOut;

/**
 * Loads an entry `.vexc` v2 file along with any explicit extra `.vexc` files
 * and transitive `VEX_CDEP_VEXC` dependencies into arena-allocated VexVmUnit
 * records.
 *
 * @param arena          arena receiving decoded units
 * @param vexcPath       path to entry `.vexc` v2 file
 * @param extraVexcPaths optional array of extra `.vexc` dependency paths
 * @param extraCount     number of entries in extraVexcPaths
 * @param searchDirs     optional array of directories searched for transitive deps
 * @param searchDirCount number of entries in searchDirs
 * @param outUnits       caller array receiving loaded unit pointers (units[0] is entry)
 * @param maxUnits       capacity of outUnits
 * @param outUnitCount   receives total number of loaded units
 * @return true on success
 */
bool vex_x64_load_units(VexArena *arena, const char *vexcPath,
                        const char *const *extraVexcPaths, u32 extraCount,
                        const char *const *searchDirs, u32 searchDirCount,
                        VexVmUnit **outUnits, u32 maxUnits, u32 *outUnitCount);

/**
 * Lowers a set of linked `.vexc` units (with units[0] as the entry unit) into
 * x86-64 machine code targeting targetOs, using per-method callee-saved
 * register allocation.
 *
 * @param units     array of loaded `.vexc` v2 units (units[0] holds entry `main`)
 * @param unitCount number of units in units
 * @param targetOs  target operating system (macOS, Linux, or Windows)
 * @param out       receives emitted code, rodata, fixups, and entry offset
 * @return true on success
 */
bool vex_x64_codegen_units(const VexVmUnit *const *units, u32 unitCount,
                           VexX64TargetOs targetOs, VexX64CodegenOut *out);

/**
 * Lowers a single loaded `.vexc` unit into x86-64 machine code targeting targetOs.
 *
 * @param unit     loaded `.vexc` v2 unit
 * @param targetOs target operating system (macOS, Linux, or Windows)
 * @param out      receives emitted code, rodata, fixups, and entry offset
 * @return true on success
 */
bool vex_x64_codegen_unit(const VexVmUnit *unit, VexX64TargetOs targetOs, VexX64CodegenOut *out);

/**
 * Releases all heap buffers owned by a VexX64CodegenOut structure.
 *
 * @param out codegen output to free
 */
void vex_x64_codegen_free(VexX64CodegenOut *out);

#endif
