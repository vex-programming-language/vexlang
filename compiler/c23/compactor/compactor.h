#ifndef VEX_COMPACTOR_H
#define VEX_COMPACTOR_H

#include "ast/ast.h"
#include "mir/mir.h"
#include "overseer/overseer.h"
#include "substrate/substrate.h"
#include "vex_vexc_format.h"

/**
 * Dependency entry kind stored in a .vexc deps table.
 */
typedef enum VexCompDepKind {
    VEX_CDEP_VEXC    = 0,
    VEX_CDEP_FOREIGN = 1,
    VEX_CDEP_SHIM    = 2
} VexCompDepKind;

/**
 * Entry kind in a .vexc flat names table.
 */
typedef enum VexCompNameKind {
    VEX_CNAME_STR       = 0,
    VEX_CNAME_TYPE      = 1,
    VEX_CNAME_OBJ       = 2,
    VEX_CNAME_FIELD     = 3,
    VEX_CNAME_EXTERN_FN = 4,
    VEX_CNAME_FN        = 5
} VexCompNameKind;

/**
 * Register / 3-address bytecode opcodes for .vexc method bodies.
 */
typedef enum VexCompOp {
    VEX_OP_NOP               = VEX_OP_NOP_VAL,
    VEX_OP_CONST_I64         = VEX_OP_CONST_I64_VAL,
    VEX_OP_CONST_F64         = VEX_OP_CONST_F64_VAL,
    VEX_OP_CONST_STR         = VEX_OP_CONST_STR_VAL,
    VEX_OP_CONST_BOOL        = VEX_OP_CONST_BOOL_VAL,
    VEX_OP_CONST_NULL        = VEX_OP_CONST_NULL_VAL,
    VEX_OP_MOV               = VEX_OP_MOV_VAL,

    VEX_OP_ADD               = VEX_OP_ADD_VAL,
    VEX_OP_SUB               = VEX_OP_SUB_VAL,
    VEX_OP_MUL               = VEX_OP_MUL_VAL,
    VEX_OP_DIV               = VEX_OP_DIV_VAL,
    VEX_OP_MOD               = VEX_OP_MOD_VAL,
    VEX_OP_BAND              = VEX_OP_BAND_VAL,
    VEX_OP_BOR               = VEX_OP_BOR_VAL,
    VEX_OP_BXOR              = VEX_OP_BXOR_VAL,
    VEX_OP_SHL               = VEX_OP_SHL_VAL,
    VEX_OP_SHR               = VEX_OP_SHR_VAL,
    VEX_OP_NEG               = VEX_OP_NEG_VAL,
    VEX_OP_NOT               = VEX_OP_NOT_VAL,
    VEX_OP_BNOT              = VEX_OP_BNOT_VAL,
    VEX_OP_BIT_WINDOW        = VEX_OP_BIT_WINDOW_VAL,

    VEX_OP_CMP_EQ            = VEX_OP_CMP_EQ_VAL,
    VEX_OP_CMP_NEQ           = VEX_OP_CMP_NEQ_VAL,
    VEX_OP_CMP_LT            = VEX_OP_CMP_LT_VAL,
    VEX_OP_CMP_LTE           = VEX_OP_CMP_LTE_VAL,
    VEX_OP_CMP_GT            = VEX_OP_CMP_GT_VAL,
    VEX_OP_CMP_GTE           = VEX_OP_CMP_GTE_VAL,
    VEX_OP_AND               = VEX_OP_AND_VAL,
    VEX_OP_OR                = VEX_OP_OR_VAL,

    VEX_OP_CAST              = VEX_OP_CAST_VAL,
    VEX_OP_BITCAST           = VEX_OP_BITCAST_VAL,

    VEX_OP_GET_FIELD         = VEX_OP_GET_FIELD_VAL,
    VEX_OP_SET_FIELD         = VEX_OP_SET_FIELD_VAL,
    VEX_OP_ALLOC_OBJ         = VEX_OP_ALLOC_OBJ_VAL,
    VEX_OP_DECONSTRUCT       = VEX_OP_DECONSTRUCT_VAL,
    VEX_OP_ALLOC_SLICE       = VEX_OP_ALLOC_SLICE_VAL,
    VEX_OP_INDEX_GET         = VEX_OP_INDEX_GET_VAL,
    VEX_OP_INDEX_SET         = VEX_OP_INDEX_SET_VAL,
    VEX_OP_SLICE_SUB         = VEX_OP_SLICE_SUB_VAL,
    VEX_OP_SLICE_LEN         = VEX_OP_SLICE_LEN_VAL,
    VEX_OP_GET_MODVAR        = VEX_OP_GET_MODVAR_VAL,
    VEX_OP_SET_MODVAR        = VEX_OP_SET_MODVAR_VAL,
    VEX_OP_SECURE_ALLOC      = VEX_OP_SECURE_ALLOC_VAL,
    VEX_OP_SECURE_READ       = VEX_OP_SECURE_READ_VAL,
    VEX_OP_SECURE_WRITE      = VEX_OP_SECURE_WRITE_VAL,
    VEX_OP_SECURE_WIPE       = VEX_OP_SECURE_WIPE_VAL,
    VEX_OP_RANGE_MAKE        = VEX_OP_RANGE_MAKE_VAL,

    VEX_OP_CALL_LOCAL        = VEX_OP_CALL_LOCAL_VAL,
    VEX_OP_CALL_EXTERN       = VEX_OP_CALL_EXTERN_VAL,
    VEX_OP_CALL_CLASS        = VEX_OP_CALL_CLASS_VAL,
    VEX_OP_CALL_BUILTIN      = VEX_OP_CALL_BUILTIN_VAL,
    VEX_OP_ARG               = VEX_OP_ARG_VAL,
    VEX_OP_CALL_CAP          = VEX_OP_CALL_CAP_VAL,
    VEX_OP_GPU_FROM_DISCRETE = VEX_OP_GPU_FROM_DISCRETE_VAL,
    VEX_OP_CALL_INDIRECT     = VEX_OP_CALL_INDIRECT_VAL,
    VEX_OP_CONST_FN          = VEX_OP_CONST_FN_VAL,
    VEX_OP_RANGE_START       = VEX_OP_RANGE_START_VAL,
    VEX_OP_RANGE_END         = VEX_OP_RANGE_END_VAL,

    VEX_OP_LABEL             = VEX_OP_LABEL_VAL,
    VEX_OP_JMP               = VEX_OP_JMP_VAL,
    VEX_OP_BR_IF_FALSE       = VEX_OP_BR_IF_FALSE_VAL,

    VEX_OP_RET               = VEX_OP_RET_VAL,
    VEX_OP_RET_VOID          = VEX_OP_RET_VOID_VAL,
    VEX_OP_TRAP              = VEX_OP_TRAP_VAL
} VexCompOp;

/**
 * Single dependency entry inside a .vexc unit.
 */
typedef struct VexCompDep {
    u8     kind;
    VexStr path;
    VexStr alias;
    VexStr targetPrefix;
} VexCompDep;

/**
 * Single indexed entry in the .vexc names table.
 */
typedef struct VexCompNameEntry {
    u8     kind;
    u8     flags;
    u16    auxA;
    u16    auxB;
    VexStr text;
} VexCompNameEntry;

/**
 * Module-level variable descriptor stored in a .vexc unit.
 */
typedef struct VexCompModVar {
    u16 nameIdx;
    u16 typeIdx;
    u16 flags;
    i64 initImm;
} VexCompModVar;

/**
 * Embedded GPU compute shader descriptor stored in a .vexc unit.
 */
typedef struct VexCompShader {
    u16    symNameIdx;
    u16    mslEntryIdx;
    u16    vkEntryIdx;
    u8     sliceBufCount;
    u8     hasUniforms;
    u16    uniformSizeBytes;
    u32    localX;
    u32    localY;
    u32    localZ;
    VexStr mslSrc;
    VexStr glslSrc;
    u8    *spvBytes;
    u32    spvByteLen;
} VexCompShader;

/**
 * Struct field descriptor stored in a .vexc unit.
 */
typedef struct VexCompField {
    u16  nameIdx;
    u16  typeIdx;
    u16  flags;
    u32  offsetBytes;
    u32  sizeBytes;
    u16  alignBytes;
    u32  arrayLen;
    bool   isSlice;
    bool   isPrivate;
    bool   isFinal;
    VexStr docComment;
} VexCompField;

/**
 * Method parameter descriptor stored in a .vexc unit.
 */
typedef struct VexCompParam {
    u16  nameIdx;
    u16  typeIdx;
    u8   flags;
    bool isSlice;
    bool isSelf;
} VexCompParam;

/**
 * Virtual register type descriptor inside a compacted method.
 */
typedef struct VexCompRegType {
    u16  typeIdx;
    u16  elemTypeIdx;
    u8   regFlags;
    bool isSlice;
} VexCompRegType;

/**
 * Single 3-address bytecode instruction.
 */
typedef struct VexCompInstr {
    u8  op;
    u8  flags;
    u16 dst;
    u16 a;
    u16 b;
    u16 c;
    u16 d;
    i64 imm;
} VexCompInstr;

/**
 * Compacted method descriptor and register bytecode stream.
 */
typedef struct VexCompMethod {
    u16             nameIdx;
    u16             retTypeIdx;
    u8              retFlags;
    bool            retIsSlice;
    u32             flags;
    u64             requiredCaps;
    u16             checkCount;
    u16             provedSafeCount;
    u16             externAliasIdx;
    VexCompParam   *params;
    u16             paramCount;
    VexCompRegType *regTypes;
    u16             regCount;
    VexCompInstr   *instrs;
    u32             instrCount;
    u32            *instrLines;
    u16            *instrCols;
    VexStr          docComment;
} VexCompMethod;

/**
 * Retained annotation entry stored in the .vexc ANNT trailing section.
 */
typedef struct VexCompAnnotEntry {
    u8   targetKind;
    u16  targetIdx;
    u8   retention;
    u16  nameIdx;
    u16  ownerNameIdx;
    u16  argCount;
    u16 *argStrIdx;
} VexCompAnnotEntry;

/**
 * Complete in-memory representation of a .vexc unit.
 */
typedef struct VexCompUnit {
    u16                versionMajor;
    u16                versionMinor;
    u32                flags;
    u64                abiHash;
    u64                requiredCaps;
    u32                structSize;
    u16                structAlign;
    u16                structPadding;
    u16                parentTypeIdx;
    VexStr             className;
    VexStr             packageName;
    VexStr             symbolPrefix;
    VexStr             sourceFilename;
    VexCompDep        *deps;
    u32                depCount;
    VexCompNameEntry  *names;
    u32                nameCount;
    VexCompField      *fields;
    u32                fieldCount;
    VexCompModVar     *modVars;
    u32                modVarCount;
    VexCompShader     *shaders;
    u32                shaderCount;
    VexCompMethod     *methods;
    u32                methodCount;
    VexStr             packageDoc;
    VexStr             classDoc;
    VexCompAnnotEntry *annots;
    u32                annotCount;
} VexCompUnit;

/**
 * Growable byte buffer for binary .vexc serialization.
 */
typedef struct VexCompBuf {
    VexCompilerArena *arena;
    u8               *data;
    bytes             len;
    bytes             cap;
} VexCompBuf;

/**
 * Cursor for bounds-checked binary .vexc deserialization.
 */
typedef struct VexCompReader {
    VexCompilerArena *arena;
    const u8         *data;
    bytes             len;
    bytes             pos;
    bool              hadError;
} VexCompReader;

/**
 * Local variable to virtual register binding during AST-to-bytecode lowering.
 */
typedef struct VexCompLocal {
    VexStr name;
    u16    reg;
    u16    typeIdx;
    u16    elemTypeIdx;
    u16    tryErrTypeIdx;
    u16    tryOkPagedElemIdx;
    u16    fnRetTypeIdx;
    u16    coexistOuterReg;
    u8     regFlags;
    bool   isSlice;
    bool   tryOkIsSlice;
    bool   tryOkIsPaged;
    bool   tryErrIsSlice;
    bool   isFnVar;
    bool   autoDrop;
    VexStr paramDeclName;
    VexStr paramVariant;
    readonly VexParam *paramPackAst;
    readonly VexStr   *coexistArms;
    bytes              coexistArmCount;
} VexCompLocal;

/**
 * Per-method lowering state for AST-to-bytecode compaction.
 */
typedef struct VexCompLowerer {
    VexCompilerArena       *arena;
    readonly VexOverseer   *ov;
    readonly VexMirProgram *mir;
    readonly VexFile       *file;
    readonly VexMethod     *curMethod;
    VexCompUnit            *unit;
    u32                     nameCap;
    u32                     shaderCap;
    VexCompRegType         *regTypes;
    u16                     regCount;
    u16                     regCap;
    VexCompInstr           *instrs;
    u32                     instrCount;
    u32                     instrCap;
    u32                    *instrLines;
    u16                    *instrCols;
    u32                     curLine;
    u32                     curCol;
    VexCompLocal           *locals;
    bytes                   localCount;
    bytes                   localCap;
    u16                     nextLabel;
    u16                     breakLabel;
    u16                     continueLabel;
    bytes                   breakLocalDepth;
    bytes                   continueLocalDepth;
    bool                    methodTouchesSecure;
    bool                    emitTrace;
    u64                     methodCaps;
    readonly VexExpr      **synthExprs;
    u32                    *synthMethIdx;
    u32                     synthCount;
    u32                     synthCap;
    u16                     airSlotNameIdx[16];
    VexStr                  airSlotMethName[16];
    VexStr                  airSlotEntryName[16];
    u32                     airSlotCount;
} VexCompLowerer;

/**
 * Packs a checked VexFile into a VexCompUnit (header, deps, names, opcodes).
 * @param arena compiler arena
 * @param ov    populated overseer state
 * @param mir   doctor MIR program (optional)
 * @param f     parsed and checked VexFile
 * @param out   receives populated VexCompUnit
 * @return true on success
 */
bool vex_compactor_pack_file(VexCompilerArena *arena,
                             readonly VexOverseer *ov,
                             readonly VexMirProgram *mir,
                             readonly VexFile *f,
                             VexCompUnit *out);

/**
 * Controls whether shader lowering may shell out to external tools (glslangValidator).
 * @param allow true to allow external tool invocation, false to disable
 * @return previous setting
 */
bool vex_compactor_set_allow_gpu_shell_out(bool allow);

/**
 * Controls whether `#test` method bodies are lowered into `.vexc` bytecode.
 * Defaults to false so production binaries omit test bodies.
 * @param include true to emit `#test` methods (`__vex_test_0`, ...), false to omit
 * @return previous setting
 */
bool vex_compactor_set_include_tests(bool include);

/**
 * Serializes a VexCompUnit into an arena-allocated binary .vexc byte buffer.
 * @param arena   compiler arena for buffer allocation
 * @param unit    compacted unit to serialize
 * @param outData receives pointer to serialized bytes
 * @param outLen  receives serialized byte length
 * @return true on success
 */
bool vex_compactor_write_bytes(VexCompilerArena *arena,
                               readonly VexCompUnit *unit,
                               u8 **outData,
                               bytes *outLen);

/**
 * Serializes a VexCompUnit to a binary .vexc file on disk.
 * @param arena   compiler arena for temporary buffer allocation
 * @param unit    compacted unit to serialize
 * @param outPath destination .vexc file path
 * @return true on success
 */
bool vex_compactor_write_file(VexCompilerArena *arena,
                              readonly VexCompUnit *unit,
                              string outPath);

/**
 * Reads and validates a binary .vexc file into a VexCompUnit.
 * @param arena compiler arena
 * @param path  path to .vexc file
 * @param out   receives populated VexCompUnit
 * @return true when valid and loaded cleanly
 */
bool vex_compactor_read_file(VexCompilerArena *arena,
                             string path,
                             VexCompUnit *out);

/**
 * Reconstructs a VexFile interface AST from a loaded VexCompUnit.
 * @param arena      compiler arena
 * @param unit       loaded VexCompUnit
 * @param sourcePath filesystem path of the .vexc file
 * @param alias      import alias (or empty to use className)
 * @param out        receives populated interface VexFile
 * @return true on success
 */
bool vex_compactor_to_vex_file(VexCompilerArena *arena,
                               readonly VexCompUnit *unit,
                               string sourcePath,
                               VexStr alias,
                               VexFile *out);

/**
 * Prints a human-readable disassembly of a VexCompUnit (class, deps, names, opcodes).
 * @param unit loaded VexCompUnit
 * @param out  destination stream
 */
fn vex_compactor_dump(readonly VexCompUnit *unit, FILE *out);

/**
 * Prints human-readable package, class, field, and method documentation from a VexCompUnit.
 * @param unit loaded VexCompUnit
 * @param out  destination stream
 */
fn vex_compactor_print_docs(readonly VexCompUnit *unit, FILE *out);

/**
 * Lowers a VexCompUnit directly into Apple Silicon ARM64 macOS Mach-O assembly (.s).
 * @param unit     loaded VexCompUnit
 * @param out      destination output stream for generated ARM64 assembly
 * @param emitMain true to emit _main entry point if the unit defines static main()
 * @return true on success
 */
bool vex_compactor_emit_arm64_macos(readonly VexCompUnit *unit, FILE *out, bool emitMain);

#endif
