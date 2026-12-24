#ifndef VEX_COMPACTOR_TRIM_H
#define VEX_COMPACTOR_TRIM_H

#include "compactor/compactor.h"

/**
 * Per-register block-local constant and copy tracking state used by the .vexc IR trimmer.
 *
 * bool hasConstI64 - true when register holds a known 64-bit integer constant in current block
 * bool hasConstBool - true when register holds a known boolean constant in current block
 * bool hasCopy - true when register is an exact copy of copySrc in current block
 * i64 constI64 - known integer constant value
 * u16 constBool - known boolean constant value (0 or 1)
 * u16 copySrc - source register index for active copy mapping
 */
typedef struct VexTrimRegState {
    bool hasConstI64;
    bool hasConstBool;
    bool hasCopy;
    i64  constI64;
    u16  constBool;
    u16  copySrc;
} VexTrimRegState;

/**
 * Summary statistics returned by the .vexc register-IR trimmer.
 *
 * u32 instrsBefore - total instructions across all trimmed methods before trimming
 * u32 instrsAfter  - total instructions across all trimmed methods after trimming
 * u32 foldedOps    - number of instructions constant-folded or algebraically simplified
 * u32 deadRemoved  - number of dead or unreachable instructions eliminated
 */
typedef struct VexCompTrimStats {
    u32 instrsBefore;
    u32 instrsAfter;
    u32 foldedOps;
    u32 deadRemoved;
} VexCompTrimStats;

/**
 * Runs multi-pass target-agnostic IR trimming on a single compacted method in place.
 *
 * Performs block-local copy propagation, integer/boolean constant folding, algebraic
 * identities, constant branch folding, jump-to-next and unreachable-code pruning,
 * dead-instruction elimination, and NOP compaction while keeping instrLines/instrCols
 * synchronized.
 *
 * @param arena compiler arena for temporary pass tables
 * @param unit  owning VexCompUnit (used for type-name lookup)
 * @param meth  compacted method to trim in place
 * @param stats optional statistics accumulator (may be nullptr)
 */
fn vex_compactor_trim_method(VexCompilerArena *arena,
                             readonly VexCompUnit *unit,
                             VexCompMethod *meth,
                             VexCompTrimStats *stats);

/**
 * Runs multi-pass target-agnostic IR trimming across every method in a VexCompUnit.
 *
 * @param arena compiler arena for temporary pass tables
 * @param unit  compacted unit whose methods will be trimmed in place
 * @param stats optional statistics accumulator (may be nullptr)
 */
fn vex_compactor_trim_unit(VexCompilerArena *arena,
                           VexCompUnit *unit,
                           VexCompTrimStats *stats);

#endif
