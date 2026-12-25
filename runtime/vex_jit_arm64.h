#ifndef VEX_JIT_ARM64_H
#define VEX_JIT_ARM64_H

#include "vex_vm.h"

/**
 * Host C callback signature invoked by VEX_OP_CALL_EXTERN inside the JIT.
 * @param t      active VM execution thread
 * @param args   evaluated argument values
 * @param argc   number of arguments
 * @param outRet receives return value
 * @return true on success, false on trap
 */
typedef bool (*VexJitHostCallback)(VexVmThread *t, const VexVmVal *args, u16 argc, VexVmVal *outRet);

/**
 * Named host function registration entry for VEX_OP_CALL_EXTERN resolution.
 * @field name exported extern function name
 * @field fn   native C callback
 */
typedef struct VexJitHostFn {
    const char *             name;
    VexJitHostCallback callback;
} VexJitHostFn;

/**
 * Compiled ARM64 JIT descriptor for a single method inside a loaded unit.
 * @field unitIdx     index into VexJitContext.units
 * @field methodIdx   index into (*unit).methods
 * @field unit        owning unit descriptor
 * @field method      owning method descriptor
 * @field entryOff    byte offset of uniform ABI wrapper inside execMem
 * @field fastOff     byte offset of register fast ABI entry inside execMem
 * @field hasFastAbi  true when method supports direct register BL calls
 * @field retKind     VexJitValKind of return value
 * @field paramCount  number of parameters
 * @field paramKinds  VexJitValKind of first 8 parameters
 */
typedef struct VexJitMethod {
    u32                unitIdx;
    u32                methodIdx;
    const VexVmUnit   *unit;
    const VexVmMethod *method;
    u32                entryOff;
    u32                fastOff;
    bool               hasFastAbi;
    u8                 retKind;
    u8                 paramCount;
    u8                 paramKinds[8];
} VexJitMethod;

/**
 * Embedded ARM64 machine-code JIT context holding loaded units and MAP_JIT code.
 * @field arena        owning arena for loaded units
 * @field units        array of loaded VexVmUnit pointers
 * @field unitCount    number of loaded units
 * @field unitCap      allocated capacity of units array
 * @field methods      array of compiled method descriptors
 * @field methodCount  number of compiled methods
 * @field methodCap    allocated capacity of methods array
 * @field hostFns      array of registered host callbacks
 * @field hostFnCount  number of registered host callbacks
 * @field hostFnCap    allocated capacity of hostFns array
 * @field execMem      MAP_JIT executable memory region
 * @field execSize     size of execMem in bytes
 * @field codeBytes    actual emitted machine-code size in bytes
 * @field compileNanos wall-clock compile duration in nanoseconds
 */
typedef struct VexJitContext {
    VexArena      *arena;
    VexVmUnit    **units;
    u32            unitCount;
    u32            unitCap;
    VexJitMethod  *methods;
    u32            methodCount;
    u32            methodCap;
    VexJitHostFn  *hostFns;
    u32            hostFnCount;
    u32            hostFnCap;
    void          *execMem;
    bytes          execSize;
    u32            codeBytes;
    u64            compileNanos;
} VexJitContext;

/**
 * Returns true when the current host OS and CPU support MAP_JIT ARM64 execution.
 * @return true on Apple Silicon macOS
 */
bool vex_jit_is_supported(void);

/**
 * Allocates a new embedded ARM64 JIT context bound to arena.
 * @param arena owning VexArena
 * @return initialized context or nullptr on OOM
 */
VexJitContext *vex_jit_create(VexArena *arena);

/**
 * Unmaps executable memory and frees all host allocations owned by ctx.
 * @param ctx context to destroy
 */
fn vex_jit_destroy(VexJitContext *ctx);

/**
 * Registers a native C callback resolvable by VEX_OP_CALL_EXTERN.
 * @param ctx  JIT context
 * @param name extern function name
 * @param fn   callback pointer
 * @return true on success
 */
bool vex_jit_register_host_fn(VexJitContext *ctx, const char * name, VexJitHostCallback callback);

/**
 * Adds an already-loaded VexVmUnit to the JIT compilation group.
 * @param ctx  JIT context
 * @param unit loaded unit pointer
 * @return true on success
 */
bool vex_jit_add_unit(VexJitContext *ctx, VexVmUnit *unit);

/**
 * Loads a .vexc v2 file and recursively loads any VEX_CDEP_VEXC dependencies.
 * @param ctx            JIT context
 * @param arena          arena receiving decoded units
 * @param path           path to the entry .vexc file
 * @param searchDirs     optional extra search directories
 * @param searchDirCount number of entries in searchDirs
 * @param outMain        receives pointer to the loaded entry unit
 * @return true on success
 */
bool vex_jit_load_unit_file(VexJitContext *ctx, VexArena *arena, const char * path,
                            const char *const *searchDirs, u32 searchDirCount,
                            VexVmUnit **outMain);

/**
 * Compiles all methods across all loaded units into a single contiguous MAP_JIT buffer.
 * @param ctx JIT context
 * @return true on success
 */
bool vex_jit_compile_all(VexJitContext *ctx);

/**
 * Looks up a compiled JIT method by optional class name/prefix and method name.
 * @param ctx           JIT context
 * @param classOrPrefix className or symbolPrefix (nullptr or "" matches any)
 * @param methodName    target method name
 * @return matching compiled method descriptor or nullptr
 */
const VexJitMethod *vex_jit_find(const VexJitContext *ctx, const char * classOrPrefix, const char * methodName);

/**
 * Invokes a compiled JIT method using the uniform VexVmVal ABI wrapper.
 * @param ctx    JIT context
 * @param t      active VM execution thread
 * @param jm     compiled method descriptor
 * @param args   incoming argument values
 * @param argc   number of incoming arguments
 * @param outRet receives return value (may be nullptr)
 * @return true on clean return, false on denial or trap
 */
bool vex_jit_call_method(VexJitContext *ctx, VexVmThread *t, const VexJitMethod *jm,
                         const VexVmVal *args, u16 argc, VexVmVal *outRet);

/**
 * Runs shared in-place bytecode peepholes (short-circuit && branch threading,
 * single-use MOV copy coalescing, and label table rebuild) on a working copy
 * of a method instruction stream prior to register allocation.
 * @param instrs     mutable copy of method instructions
 * @param instrCount number of instructions
 * @param kinds      per-register VexJitValKind array
 * @param regCount   length of kinds array
 * @param labelPcs   mutable label-id to PC map
 * @param labelCount length of labelPcs array
 */
fn vex_jit_opt_instrs(VexVmInstr *instrs, u32 instrCount, const u8 *kinds,
                      u16 regCount, u32 *labelPcs, u32 labelCount);

/**
 * Shared escape analysis marking non-escaping fixed-size ALLOC_SLICE registers
 * for stack-frame promotion (used by both the ARM64 JIT and Direct Mach-O emitters).
 * @param unit               owning unit
 * @param m                  method bytecode
 * @param rc                 register count
 * @param defCount           per-register definition counts
 * @param isConst            per-register single-def constant flags
 * @param constVal           per-register folded constant values
 * @param outStackSlice      output flags marking stack-promoted slices
 * @param outStackSliceBytes output 32-byte-aligned stack byte sizes
 */
fn vex_jit_analyze_stack_slices_raw(const VexVmUnit *unit, const VexVmMethod *m,
                                    u16 rc, const u32 *defCount, const bool *isConst,
                                    const u64 *constVal, bool *outStackSlice,
                                    u32 *outStackSliceBytes);

/**
 * Checks unit-level capabilities, locates main, invokes it via ARM64 JIT, and returns exit code.
 * @param ctx  JIT context
 * @param t    VM execution thread
 * @param argc application argument count
 * @param argv application argument vector
 * @return exit code for the host process (77 on capability denial)
 */
i32 vex_jit_run_main(VexJitContext *ctx, VexVmThread *t, i32 argc, char **argv);

/**
 * Runs a named static entry method through the ARM64 JIT context.
 * @param ctx        compiled JIT context
 * @param t          VM thread state
 * @param methodName exact method symbol name (nullptr defaults to "main")
 * @param argc       application argument count
 * @param argv       application argument vector
 * @return exit code returned by the entry method
 */
i32 vex_jit_run_entry(VexJitContext *ctx, VexVmThread *t, const char *methodName,
                      i32 argc, char **argv);

#endif
