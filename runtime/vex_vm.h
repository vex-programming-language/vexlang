#ifndef VEX_VM_H
#define VEX_VM_H

#include "vex_runtime.h"
#include "vex_cap.h"
#include "vex_vexc_format.h"
#include "vex_vm_host.h"

#define VEX_VM_MAX_TRUST_KEYS 16u

/**
 * Raw slice value stored inside a VM virtual register.
 * @field ptr pointer to contiguous element storage
 * @field len number of elements in the slice
 */
typedef struct VexVmSliceVal {
    void *ptr;
    bytes len;
} VexVmSliceVal;

/**
 * Tracked arena object handle stored inside a VM virtual register.
 * @field id  monotonic generation handle identifier
 * @field ptr payload address inside VexArena
 */
typedef struct VexVmHandleVal {
    u64   id;
    void *ptr;
} VexVmHandleVal;

/**
 * Runtime reflection descriptor for one class field returned inside Class.fields().
 *
 * VexString name      - field name string
 * VexVmHandleVal type - Class handle for the field's declared type when resolvable
 * u64 offset          - byte offset of the field inside the owning object struct
 * u64 isFinal         - 1 when VEX_CFLD_FINAL is set, 0 otherwise
 */
typedef struct VexVmReflectField {
    VexString      name;
    VexVmHandleVal type;
    u64            offset;
    u64            isFinal;
} VexVmReflectField;

/**
 * Tagged-less 32-byte VM register value union.
 * @field i         signed 64-bit integer view
 * @field u         unsigned 64-bit integer view
 * @field f         64-bit IEEE-754 float view
 * @field f32v      32-bit IEEE-754 float view
 * @field b         boolean view
 * @field s         null-terminated C string view
 * @field slice     raw slice pointer and element count
 * @field handle    tracked arena object handle
 * @field color     linear RGBA color value
 * @field anyVal    boxed dynamic value
 * @field secureBox opaque handle to isolated secure or transient box
 */
typedef union VexVmVal {
    i64            i;
    u64            u;
    f64            f;
    f32            f32v;
    bool           b;
    VexString      str;
    VexRange       range;
    VexVmSliceVal  slice;
    VexVmHandleVal handle;
    VexColor       color;
    VexAny         anyVal;
    u64            secureBox;
} VexVmVal;

/**
 * Dependency entry decoded from a .vexc v2 unit.
 * @field kind         dependency kind tag
 * @field path         dependency path string
 * @field alias        import alias string
 * @field targetPrefix symbol prefix of target unit
 */
typedef struct VexVmDep {
    u8     kind;
    const char * path;
    const char * alias;
    const char * targetPrefix;
} VexVmDep;

/**
 * Indexed name table entry decoded from a .vexc v2 unit.
 * @field kind  name entry kind tag
 * @field flags name entry flags
 * @field auxA  auxiliary 16-bit metadata
 * @field auxB  auxiliary 16-bit metadata
 * @field text  null-terminated entry string
 * @field len   byte length of entry string
 */
typedef struct VexVmName {
    u8     kind;
    u8     flags;
    u16    auxA;
    u16    auxB;
    const char * text;
    bytes  len;
} VexVmName;

/**
 * Struct field layout descriptor decoded from a .vexc v2 unit.
 * @field nameIdx     index into unit names table
 * @field typeIdx     index into unit names table
 * @field flags       VEX_CFLD_* flags
 * @field offsetBytes byte offset from object payload start
 * @field sizeBytes   storage width in bytes
 * @field alignBytes  alignment in bytes
 * @field arrayLen    fixed array element count (0 if scalar)
 */
typedef struct VexVmField {
    u16 nameIdx;
    u16 typeIdx;
    u16 flags;
    u32 offsetBytes;
    u32 sizeBytes;
    u16 alignBytes;
    u32 arrayLen;
} VexVmField;

/**
 * Module-level variable descriptor and live slot decoded from a .vexc v2 unit.
 * @field nameIdx index into unit names table
 * @field typeIdx index into unit names table
 * @field flags   variable flags
 * @field initImm initial immediate bit pattern
 * @field value   live runtime register value
 */
typedef struct VexVmModVar {
    u16      nameIdx;
    u16      typeIdx;
    u16      flags;
    i64      initImm;
    VexVmVal value;
} VexVmModVar;

/**
 * Embedded compute shader payload decoded from a .vexc v2 unit.
 * @field symNameIdx       index into unit names table
 * @field mslEntryIdx      Metal entry point name index
 * @field vkEntryIdx       Vulkan entry point name index
 * @field sliceBufCount    number of bound slice buffers
 * @field hasUniforms      non-zero if uniform buffer is present
 * @field uniformSizeBytes uniform buffer size in bytes
 * @field localX           workgroup X dimension
 * @field localY           workgroup Y dimension
 * @field localZ           workgroup Z dimension
 * @field mslSrc           embedded Metal source string
 * @field glslSrc          embedded GLSL source string
 * @field spvBytes         embedded SPIR-V binary bytes
 * @field spvByteLen       length of SPIR-V payload in bytes
 */
typedef struct VexVmShader {
    u16    symNameIdx;
    u16    mslEntryIdx;
    u16    vkEntryIdx;
    u8     sliceBufCount;
    u8     hasUniforms;
    u16    uniformSizeBytes;
    u32    localX;
    u32    localY;
    u32    localZ;
    const char * mslSrc;
    const char * glslSrc;
    u8    *spvBytes;
    u32    spvByteLen;
} VexVmShader;

/**
 * Method parameter descriptor decoded from a .vexc v2 unit.
 * @field nameIdx index into unit names table
 * @field typeIdx index into unit names table
 * @field flags   VEX_CPARAM_* flags
 */
typedef struct VexVmParam {
    u16 nameIdx;
    u16 typeIdx;
    u8  flags;
} VexVmParam;

/**
 * Virtual register type descriptor decoded from a .vexc v2 unit.
 * @field typeIdx     index into unit names table
 * @field elemTypeIdx slice element type name index
 * @field flags       VEX_CREG_* flags
 */
typedef struct VexVmRegType {
    u16 typeIdx;
    u16 elemTypeIdx;
    u8  flags;
} VexVmRegType;

/**
 * Single 3-address register VM instruction decoded from a .vexc v2 unit.
 * @field op    VEX_OP_* opcode byte
 * @field flags VEX_CIFLAG_* proof and trap flags
 * @field dst   destination register or label index
 * @field a     first operand register or name index
 * @field b     second operand register or name index
 * @field c     third operand or auxiliary field
 * @field d     fourth operand or argument count
 * @field imm   64-bit immediate payload
 */
typedef struct VexVmInstr {
    u8  op;
    u8  flags;
    u16 dst;
    u16 a;
    u16 b;
    u16 c;
    u16 d;
    u64 imm;
} VexVmInstr;

/**
 * Loaded method descriptor and bytecode stream inside a VexVmUnit.
 * @field nameIdx         index into unit names table
 * @field retTypeIdx      return type name index
 * @field retFlags        return type flags
 * @field flags           VEX_CFN_* method flags
 * @field requiredCaps    method-level VEX_CAP_* bitmask
 * @field checkCount      total Doctor safety checks in method
 * @field provedSafeCount checks statically proved safe by Doctor
 * @field externAliasIdx  extern library alias index
 * @field params          parameter descriptor array
 * @field paramCount      number of parameters
 * @field regTypes        virtual register type descriptor array
 * @field regKinds        precomputed per-register fast type flag bitmask
 * @field regCastKinds    precomputed per-register fast cast kind tag
 * @field regElemSizes    precomputed per-register default slice element size (bit 15 = force override)
 * @field regCount        number of virtual registers
 * @field instrs          bytecode instruction array
 * @field instrCount      number of instructions
 * @field labelPcs        precomputed label-id to PC map
 * @field labelCount      length of labelPcs table
 */
typedef struct VexVmMethod {
    u16           nameIdx;
    u16           retTypeIdx;
    u8            retFlags;
    u32           flags;
    u64           requiredCaps;
    u16           checkCount;
    u16           provedSafeCount;
    u16           externAliasIdx;
    VexVmParam   *params;
    u16           paramCount;
    VexVmRegType *regTypes;
    u8           *regKinds;
    u8           *regCastKinds;
    u16          *regElemSizes;
    u16           regCount;
    VexVmInstr   *instrs;
    u32           instrCount;
    u32          *instrLines;
    u16          *instrCols;
    u32          *labelPcs;
    u32           labelCount;
} VexVmMethod;

/**
 * Annotation entry decoded from the .vexc ANNT trailing section.
 * @field targetKind   0 = class, 1 = field, 2 = method
 * @field targetIdx    0 for class, field index for field, method index for method
 * @field retention    VEX_ANNOT_RET_VEXC (1) or VEX_ANNOT_RET_RUNTIME (2)
 * @field nameIdx      index into unit names table
 * @field ownerNameIdx owner class name index, or 0xFFFF if none
 * @field argCount     number of stringified constant arguments
 * @field argStrIdx    array of indices into unit names table
 */
typedef struct VexVmAnnot {
    u8   targetKind;
    u16  targetIdx;
    u8   retention;
    u16  nameIdx;
    u16  ownerNameIdx;
    u16  argCount;
    u16 *argStrIdx;
} VexVmAnnot;

/**
 * Complete loaded .vexc v2 bytecode unit allocated in a VexArena.
 * @field versionMajor  wire format major version (must be 2)
 * @field versionMinor  wire format minor version
 * @field flags         VEX_CUNIT_* unit flags
 * @field abiHash       64-bit structural ABI hash
 * @field requiredCaps  unit-level VEX_CAP_* bitmask
 * @field structSize    payload byte size for struct instances
 * @field structAlign   payload byte alignment for struct instances
 * @field structPadding trailing padding bytes
 * @field parentTypeIdx parent class type name index
 * @field className     unit class name
 * @field packageName   unit package name
 * @field symbolPrefix  unit symbol prefix
 * @field deps          dependencies array
 * @field depCount      number of dependencies
 * @field names         flat names table array
 * @field nameCount     number of name entries
 * @field fields        struct fields array
 * @field fieldCount    number of fields
 * @field modVars       module variables array
 * @field modVarCount   number of module variables
 * @field shaders       embedded shaders array
 * @field shaderCount   number of shaders
 * @field methods       methods array
 * @field methodCount   number of methods
 */
typedef struct VexVmUnit {
    u16          versionMajor;
    u16          versionMinor;
    u32          flags;
    u64          abiHash;
    u64          requiredCaps;
    u32          structSize;
    u16          structAlign;
    u16          structPadding;
    u16          parentTypeIdx;
    const char *       className;
    const char *       packageName;
    const char *       symbolPrefix;
    const char *       sourceFilename;
    const char *       loadedPath;
    VexVmDep    *deps;
    u32          depCount;
    VexVmName   *names;
    u32          nameCount;
    VexVmField  *fields;
    u32          fieldCount;
    VexVmModVar *modVars;
    u32          modVarCount;
    VexVmShader *shaders;
    u32          shaderCount;
    VexVmMethod *methods;
    u32          methodCount;
    VexVmAnnot  *annots;
    u32          annotCount;
    bool         hasSignature;
    bool         sigValid;
    bool         trustedProofs;
    u8           signerPubKey[32];
} VexVmUnit;

/**
 * Single activation frame on the VM execution thread stack.
 * @field method executing method descriptor
 * @field regs   slice of virtual registers owned by this frame
 * @field args   pending outgoing call arguments buffer
 * @field pc     program counter index into method instructions
 */
typedef struct VexVmFrame {
    const VexVmMethod *method;
    VexVmVal          *regs;
    VexVmVal          *args;
    u32                pc;
} VexVmFrame;

/**
 * Dynamically loaded .vexc module and optional compiled JIT context.
 * @field unit        loaded VexVmUnit allocated in the module arena
 * @field jitCtx      optional VexJitContext compiled for fast native execution
 * @field fastEntries direct ARM64 fast-ABI entry table indexed by method index
 * @field arena       per-module VexArena destroyed on unload or thread destroy
 * @field methodCount number of entries in fastEntries
 * @field modFlags    bit 0 = unloaded
 * @field reserved0   reserved for future ABI expansion
 * @field reserved1   reserved for future ABI expansion
 * @field reserved2   reserved for future ABI expansion
 */
typedef struct VexVmDynMod {
    VexVmUnit *unit;
    void      *jitCtx;
    void     **fastEntries;
    VexArena  *arena;
    u32        methodCount;
    u32        modFlags;
    u64        reserved0;
    u64        reserved1;
    u64        reserved2;
} VexVmDynMod;

_Static_assert(sizeof(VexVmDynMod) == 64u, "VexVmDynMod must be 64 bytes");

typedef struct VexVmThread VexVmThread;

typedef bool (*VexVmHostCallback)(VexVmThread *t, const VexVmVal *args, u16 argc,
                                  VexVmVal *outRet, void *ud);

typedef struct VexVmHostFnEntry {
    const char *            name;
    VexVmHostCallback cb;
    void             *ud;
} VexVmHostFnEntry;

/**
 * GC-free register VM execution thread state.
 * @field arena     owning VexArena for all VM allocations
 * @field caps      host capability gate context
 * @field unit      loaded .vexc v2 bytecode unit
 * @field sourceTag diagnostic source name for traps
 * @field denied    set true when a capability check fails
 * @field trapped   set true on unrecoverable VM trap
 * @field exitCode  status code returned to host
 * @field depth     current call recursion depth
 * @field maxDepth  maximum permitted call depth
 * @field dynMods   dynamically loaded .vexc plugin modules
 */
struct VexVmThread {
    VexArena         *arena;
    VexCapContext    *caps;
    VexVmUnit        *unit;
    const char *            sourceTag;
    bool              denied;
    bool              trapped;
    i32               exitCode;
    u32               depth;
    u32               maxDepth;
    VexVmUnit       **extraUnits;
    u32               extraUnitCount;
    u32               extraUnitCap;
    void             *jitCtx;
    VexVmUnit        *mainUnit;
    void             *mainJitCtx;
    VexArena         *mainArena;
    void            **mainFastEntries;
    u32               mainMethodCount;
    VexVmDynMod      *dynMods;
    u32               dynModCount;
    u32               dynModCap;
    u32               curDynSlotPlus;
    VexVmHostFnEntry *hostFns;
    u32               hostFnCount;
    u32               hostFnCap;
    bool              forceUntrusted;
    bool              requireSigned;
    u8                trustKeys[VEX_VM_MAX_TRUST_KEYS][32];
    u32               trustKeyCount;
    utf8              lastError[512];
    u64               fuelLimit;
    u64               fuelUsed;
    u32               curPc;
};

/**
 * Bounds-checked little-endian binary reader for .vexc v2 deserialization.
 * @field arena    arena receiving decoded strings and arrays
 * @field data     pointer to raw file bytes
 * @field len      total raw byte length
 * @field pos      current read cursor offset
 * @field hadError set true on any bounds or format violation
 */
typedef struct VexVmReader {
    VexArena  *arena;
    const u8  *data;
    bytes      len;
    bytes      pos;
    bool       hadError;
} VexVmReader;

/**
 * Decodes raw .vexc v2 bytes into a VexVmUnit allocated inside arena.
 * @param arena  destination VexArena
 * @param data   raw .vexc v2 byte buffer
 * @param len    buffer length in bytes
 * @param source diagnostic path or label
 * @param out    receives populated VexVmUnit
 * @return true when valid and loaded cleanly
 */
bool vex_vm_load_bytes(VexArena *arena, const u8 *data, bytes len, const char * source, VexVmUnit *out);

/**
 * Reads and decodes a .vexc v2 file from disk into a VexVmUnit allocated inside arena.
 * @param arena destination VexArena
 * @param path  filesystem path to the .vexc file
 * @param out   receives populated VexVmUnit
 * @return true when valid and loaded cleanly
 */
bool vex_vm_load_file(VexArena *arena, const char * path, VexVmUnit *out);

/**
 * Initializes a VM execution thread bound to arena, caps, and unit.
 * @param t      thread state to initialize
 * @param arena  owning VexArena
 * @param caps   host capability gate context
 * @param unit   loaded VexVmUnit
 * @param source diagnostic source tag
 */
fn vex_vm_thread_init(VexVmThread *t, VexArena *arena, VexCapContext *caps, VexVmUnit *unit, const char * source);

/**
 * Releases any host-side JIT contexts and module arenas owned by dynamically
 * loaded modules on thread t.
 * @param t VM execution thread to clean up
 */
fn vex_vm_thread_destroy(VexVmThread *t);

/**
 * Registers or replaces a host callback function on thread t for extern calls.
 * @param t    VM execution thread
 * @param name extern function name
 * @param cb   host callback function pointer
 * @param ud   opaque user data passed to cb
 * @return true on success
 */
bool vex_vm_register_host_fn(VexVmThread *t, const char * name, VexVmHostCallback cb, void *ud);

/**
 * Invokes an #export-ed function resolved via Function.get(mod, name).
 * @param t        active VM execution thread
 * @param fnHandle encoded module/method function handle
 * @param args     incoming argument values
 * @param argc     number of incoming arguments
 * @param outRet   receives return value (may be nullptr)
 * @return true on clean return, false on denial or trap
 */
bool vex_vm_exec_call_indirect(VexVmThread *t, u64 fnHandle, const VexVmVal *args, u16 argc, VexVmVal *outRet);

/**
 * Executes a single method in the thread's unit with capability gating
 * and optional automatic frame scrubbing on return.
 * @param t      VM execution thread
 * @param method method descriptor to execute
 * @param args   incoming argument values
 * @param argc   number of incoming arguments
 * @param outRet receives return value (may be nullptr)
 * @return true on clean return, false on denial or trap
 */
bool vex_vm_call_method(VexVmThread *t, const VexVmMethod *method, const VexVmVal *args, u16 argc, VexVmVal *outRet);

fn vex_vm_method_loc(const VexVmUnit *unit, const VexVmMethod *m, u32 pc,
                     const char * fallbackFile, const char * *outFile, u32 *outLine, u16 *outCol);

bool vex_vm_call_guarded(VexVmThread *t, u32 methodIdx, const VexVmVal *args, u16 argc, VexVmVal *outRet);

/**
 * Checks unit-level capabilities, locates main, invokes it with argv if needed,
 * and returns the process exit code (77 on capability denial).
 * @param t    VM execution thread
 * @param argc application argument count
 * @param argv application argument vector
 * @return exit code for the host process
 */
i32 vex_vm_run_main(VexVmThread *t, i32 argc, char **argv);

/**
 * Invokes an explicit named static entry method on the loaded unit.
 * @param t          VM thread state
 * @param methodName exact method name (nullptr defaults to "main")
 * @param argc       application argument count
 * @param argv       application argument vector
 * @return exit code returned by the entry method
 */
i32 vex_vm_run_entry(VexVmThread *t, const char *methodName, i32 argc, char **argv);

/**
 * Callback invoked after capability context initialization and before executing
 * a guest program so host binaries can register optional capability packs.
 * @param caps     initialized capability context
 * @param userData caller-supplied opaque context pointer
 */
typedef fn (*VexVmCapSetupFn)(VexCapContext *caps, void *userData);

/**
 * Options controlling .vexc v2 execution mode and external unit loading.
 * @field useJit          enable embedded ARM64 JIT when supported
 * @field jitStats        print JIT compile time and emitted byte count to stderr
 * @field extraVexcPaths  explicit extra .vexc module paths to pre-load
 * @field extraCount      number of entries in extraVexcPaths
 * @field searchDirs      directories searched for VEX_CDEP_VEXC dependencies
 * @field searchDirCount  number of entries in searchDirs
 */
typedef struct VexVmRunOptions {
    bool          useJit;
    bool          jitStats;
    bool          untrusted;
    bool          requireSigned;
    const char *const *trustKeySpecs;
    u32           trustKeyCount;
    const char *const *extraVexcPaths;
    u32           extraCount;
    const char *const *searchDirs;
    u32           searchDirCount;
    const char   *entryMethod;
} VexVmRunOptions;

/**
 * Strips all Doctor proof flags from every instruction in unit and forces
 * field liveness+bounds checks on all GET_FIELD and SET_FIELD instructions.
 * @param unit loaded unit to sanitize
 */
fn vex_vm_strip_proof_flags(VexVmUnit *unit);

/**
 * Applies the active trust/signing policy to a loaded unit, stripping proof
 * flags whenever untrusted or rejecting when requireSigned is enforced.
 * @param unit           loaded unit
 * @param source         diagnostic path
 * @param isDynamic      true when loaded dynamically via Compiler.load
 * @param forceUntrusted true to force untrusted checked execution
 * @param requireSigned  true to reject unsigned or untrusted modules
 * @param trustKeys      pinned Ed25519 public keys
 * @param trustKeyCount  number of pinned keys
 * @return true if allowed to execute, false if rejected
 */
bool vex_vm_apply_trust_policy(VexVmUnit *unit, const char * source, bool isDynamic,
                               bool forceUntrusted, bool requireSigned,
                               const u8 trustKeys[][32], u32 trustKeyCount);

/**
 * Checks whether a capability bitmask is granted on thread t, setting denied/exitCode on failure.
 * @param t            VM execution thread
 * @param requiredCaps VEX_CAP_* bitmask required
 * @param scope        human-readable scope name for diagnostic output
 * @return true if allowed, false if denied
 */
bool vex_vm_check_cap_gate(VexVmThread *t, u64 requiredCaps, const char * scope);

/**
 * Finds a method by name inside a loaded VexVmUnit.
 * @param unit loaded unit
 * @param name method name
 * @return matching method descriptor or nullptr
 */
const VexVmMethod *vex_vm_find_method(const VexVmUnit *unit, const char * name);

/**
 * Resolves field byte offset and size metadata from a unit's struct layout table.
 * @param unit      loaded unit
 * @param nameIdx   name table index of the field
 * @param outOffset receives field byte offset
 * @param outSize   receives field byte size
 * @return true if metadata was found
 */
bool vex_vm_find_field_meta(const VexVmUnit *unit, u16 nameIdx, u32 *outOffset, u32 *outSize);

/**
 * Returns the element byte width for a slice register using hint or register metadata.
 * @param unit loaded unit
 * @param cm   enclosing method
 * @param reg  virtual register index
 * @param hint explicit element byte size hint (0 to inspect metadata)
 * @return element byte width (defaults to 8)
 */
bytes vex_vm_elem_size_for_reg(const VexVmUnit *unit, const VexVmMethod *cm, u16 reg, u16 hint);

/**
 * Prints a single formatted VM value to stdout using register type metadata.
 * @param unit loaded unit
 * @param cm   enclosing method
 * @param reg  virtual register index hint
 * @param v    value to print
 */
fn vex_vm_exec_print_val(const VexVmUnit *unit, const VexVmMethod *cm, u16 reg, VexVmVal v);

/**
 * Dispatches a builtin method call (Console, System, String, Object, UTF8, Array, Struct).
 * @param t           VM execution thread
 * @param cm          enclosing method
 * @param ins         CALL_BUILTIN instruction
 * @param regs        caller register file
 * @param argRegHints source register indices for each argument
 * @param args        evaluated argument array
 * @param argc        number of arguments
 * @param outDst      receives return value
 * @return true on success, false on capability denial or trap
 */
bool vex_vm_exec_builtin(VexVmThread *t, const VexVmMethod *cm, const VexVmInstr *ins,
                         const VexVmVal *regs, const u16 *argRegHints,
                         const VexVmVal *args, u16 argc, VexVmVal *outDst);

/**
 * Dispatches a capability-gated CALL_CAP instruction.
 * @param t      VM execution thread
 * @param ins    CALL_CAP instruction
 * @param args   evaluated argument array
 * @param argc   number of arguments
 * @param outDst receives return value
 * @return true on success, false on capability denial or trap
 */
bool vex_vm_exec_cap(VexVmThread *t, const VexVmInstr *ins,
                     const VexVmVal *args, u16 argc, VexVmVal *outDst);

/**
 * Cached dynamic library handle opened by the VM/JIT extern resolver.
 * @field path   library install name or filesystem path
 * @field handle opaque OS handle from dlopen or LoadLibraryA
 */
typedef struct VexVmDynLibEntry {
    char  path[256];
    void *handle;
} VexVmDynLibEntry;

/**
 * Cached resolved C symbol address for a loaded unit and function name.
 * @field unit    owning VexVmUnit pointer
 * @field name    exact C symbol name
 * @field symAddr resolved symbol address as u64
 */
typedef struct VexVmDynSymEntry {
    const VexVmUnit *unit;
    char             name[128];
    u64              symAddr;
} VexVmDynSymEntry;

/**
 * Resolves and invokes a dynamic-library #extern C function from the active
 * unit's foreign dependencies via cached dlopen/dlsym (POSIX) or
 * LoadLibraryA/GetProcAddress (Win32) with C-ABI argument marshalling.
 * @param t           VM execution thread
 * @param cm          enclosing method (may be nullptr from JIT)
 * @param ins         CALL_EXTERN instruction (may be nullptr from JIT)
 * @param argRegHints source register indices for each argument (may be nullptr)
 * @param fnName      exact C symbol name to resolve
 * @param strMask     bitmask of string arguments when cm is nullptr
 * @param args        evaluated argument array
 * @param argc        number of arguments
 * @param outDst      receives return value
 * @return true on success, false if symbol cannot be resolved
 */
bool vex_vm_exec_extern(VexVmThread *t, const VexVmMethod *cm, const VexVmInstr *ins,
                        const u16 *argRegHints, const char * fnName, u32 strMask,
                        const VexVmVal *args, u16 argc, VexVmVal *outDst);

/**
 * Converts a scalar VM value between the source and destination register types.
 * @param unit   loaded unit
 * @param cm     enclosing method
 * @param dstReg destination register index
 * @param srcReg source register index
 * @param srcVal input value
 * @param outDst receives converted value
 */
fn vex_vm_do_cast(const VexVmUnit *unit, const VexVmMethod *cm,
                  u16 dstReg, u16 srcReg, VexVmVal srcVal, VexVmVal *outDst);

/**
 * Loads and executes a .vexc v2 file with full JIT/interpreter and multi-unit options.
 * @param vexcPath    filesystem path to the entry .vexc file
 * @param enabledCaps bitmask of VEX_CAP_* flags granted to the guest
 * @param setupFn     optional callback registering pack vtables or probe hooks
 * @param userData    opaque pointer forwarded to setupFn
 * @param opts        execution options (nullptr uses defaults)
 * @param argc        application argument count
 * @param argv        application argument vector
 * @return exit code returned by the guest program (77 on capability denial)
 */
i32 vex_vm_run_file_ex(const char * vexcPath, u64 enabledCaps, VexVmCapSetupFn setupFn,
                       void *userData, const VexVmRunOptions *opts, i32 argc, char **argv);

/**
 * Loads and executes a .vexc v2 file with an optional capability setup callback
 * invoked before guest execution begins.
 * @param vexcPath    filesystem path to the .vexc file
 * @param enabledCaps bitmask of VEX_CAP_* flags granted to the guest
 * @param setupFn     optional callback registering pack vtables or probe hooks
 * @param userData    opaque pointer forwarded to setupFn
 * @param argc        application argument count
 * @param argv        application argument vector
 * @return exit code returned by the guest program (77 on capability denial)
 */
i32 vex_vm_run_file_with_setup(const char * vexcPath, u64 enabledCaps, VexVmCapSetupFn setupFn,
                               void *userData, i32 argc, char **argv);

/**
 * Compiles a .vex source file into an in-memory .vexc byte buffer using the
 * registered frontend compiler adapter.
 * @param path     filesystem path to the .vex file
 * @param outBytes receives allocated .vexc byte buffer (free via vex_vm_free_compiled_bytes)
 * @param outLen   receives byte length of the compiled buffer
 * @return true on success
 */
bool vex_vm_compile_vex_file(const char *path, u8 **outBytes, bytes *outLen);

/**
 * Releases a buffer returned by vex_vm_compile_vex_file.
 * @param buf buffer pointer returned by vex_vm_compile_vex_file
 */
fn vex_vm_free_compiled_bytes(u8 *buf);

#endif
