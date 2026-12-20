#ifndef VEX_MIR_H
#define VEX_MIR_H

#include "overseer/overseer.h"

/**
 * Control-flow graph edge classification shared by MIR and Doctor.
 */
typedef enum VexEdgeKind {
    VEX_EDGE_FALLTHROUGH = 0,
    VEX_EDGE_CONTINUE,
    VEX_EDGE_LOOP_BREAK,
    VEX_EDGE_SWITCH_BREAK,
    VEX_EDGE_RETURN_CRASH
} VexEdgeKind;

/**
 * Directed edge in a per-method control-flow graph.
 */
typedef struct VexCfgEdge {
    u32         targetBlock;
    VexEdgeKind kind;
} VexCfgEdge;

/**
 * Basic block in a per-method control-flow graph.
 */
typedef struct VexCfgBlock {
    u32               id;
    VexStmt *readonly *stmts;
    bytes             stmtCount;
    bytes             stmtCap;
    VexCfgEdge       *edges;
    bytes             edgeCount;
    bytes             edgeCap;
    readonly VexExpr *branchCond;
    readonly VexExpr *stepExpr;
    u32               trueTarget;
    u32               falseTarget;
    bool              hasBranchCond;
    bool              terminated;
} VexCfgBlock;

/**
 * Per-method control-flow graph owned by the compiler arena.
 */
typedef struct VexCfg {
    VexCfgBlock *blocks;
    bytes        blockCount;
    bytes        blockCap;
    u32          entryBlock;
    u32          exitBlock;
} VexCfg;

/**
 * Runtime-check obligation kind tracked in Vex MIR.
 */
typedef enum VexMirCheckKind {
    VEX_CHECK_BOUNDS = 0,
    VEX_CHECK_SLICE = 1,
    VEX_CHECK_DIV = 2,
    VEX_CHECK_SHIFT = 3,
    VEX_CHECK_NULL = 4,
    VEX_CHECK_LIVE = 5,
    VEX_CHECK_AUTO_DROP = 6
} VexMirCheckKind;

/**
 * Proof verdict assigned by Doctor to each MIR check obligation.
 */
typedef enum VexMirProofState {
    VEX_PROOF_UNPROVED = 0,
    VEX_PROOF_SAFE = 1,
    VEX_PROOF_ASSERT_TRAPPED = 2,
    VEX_PROOF_ERROR = 3
} VexMirProofState;

/**
 * Single proof-tracked runtime check obligation inside a MIR method.
 */
typedef struct VexMirCheckOp {
    VexMirCheckKind  kind;
    VexMirProofState proof;
    const void *     node;
    u32              blockId;
    u32              line;
    u32              col;
} VexMirCheckOp;

/**
 * Per-method MIR record storing its CFG and check proof obligations.
 */
typedef struct VexMirMethod {
    readonly VexFile   *file;
    readonly VexMethod *method;
    VexCfg              cfg;
    VexMirCheckOp      *checks;
    bytes               checkCount;
    bytes               checkCap;
} VexMirMethod;

/**
 * Open-addressing hash entry mapping (AST node, check kind) to its proof verdict.
 */
typedef struct VexMirProofEntry {
    const void *     node;
    VexMirCheckKind  kind;
    VexMirProofState proof;
    bool             occupied;
} VexMirProofEntry;

/**
 * Whole-program Vex MIR proof table populated by Doctor and consumed by codegen.
 */
typedef struct VexMirProgram {
    VexCompilerArena *arena;
    VexMirMethod     *methods;
    bytes             methodCount;
    bytes             methodCap;
    VexMirProofEntry *table;
    bytes             tableCap;
    bytes             tableCount;
} VexMirProgram;

/**
 * Initializes an empty MIR program backed by the given compiler arena.
 * @param prog  MIR program container to initialize
 * @param arena compiler arena used for all allocations
 */
fn vex_mir_init(VexMirProgram *prog, VexCompilerArena *arena);

/**
 * Registers a method CFG in the MIR program.
 * @param prog     MIR program container
 * @param file     owning class AST file
 * @param method   method AST node
 * @param cfg      method control-flow graph
 * @return pointer to the newly appended MIR method record
 */
VexMirMethod *vex_mir_add_method(VexMirProgram *prog, readonly VexFile *file,
                                 readonly VexMethod *method, VexCfg cfg);

/**
 * Records a Doctor proof verdict for a check obligation on an AST node.
 * @param prog    MIR program container
 * @param mm      enclosing MIR method record (optional)
 * @param node    AST expression or statement pointer
 * @param kind    check obligation kind
 * @param state   proof verdict to record
 * @param blockId CFG basic block identifier
 * @param line    1-based source line
 * @param col     1-based source column
 */
fn vex_mir_record_proof(VexMirProgram *prog, VexMirMethod *mm,
                        const void * node, VexMirCheckKind kind,
                        VexMirProofState state, u32 blockId, u32 line, u32 col);

/**
 * Looks up the Doctor proof verdict for a given (AST node, check kind) pair in O(1).
 * @param prog MIR program container (nullptr returns VEX_PROOF_UNPROVED)
 * @param node AST expression or statement pointer
 * @param kind check obligation kind
 * @return recorded VexMirProofState, or VEX_PROOF_UNPROVED if not recorded
 */
VexMirProofState vex_mir_lookup_proof(readonly VexMirProgram *prog,
                                      const void *node, VexMirCheckKind kind);

#endif
