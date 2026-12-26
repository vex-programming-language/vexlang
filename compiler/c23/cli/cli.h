#ifndef VEXLANG_CLI_H
#define VEXLANG_CLI_H

#include "base/base.h"
#include "compactor/compactor.h"
#include "diag/diag.h"

typedef struct VexStrVec {
    string *items;
    bytes   count;
    bytes   cap;
} VexStrVec;

/**
 * Loaded .vexc units and transitive dependency tracking for the CLI driver.
 */
typedef struct VexCliVexcTable {
    VexCompUnit *units;
    string      *paths;
    bool        *isDynamic;
    bytes        count;
    bytes        cap;
    VexStrVec    visiting;
} VexCliVexcTable;


/**
 * Single buffered diagnostic captured when `--json` output mode is active.
 *
 * VexDiagSeverity sev     - severity level
 * string          code    - bracketed diagnostic code (or empty string)
 * string          file    - source file path (or empty string)
 * u32             line    - 1-based source line (or 0)
 * u32             col     - 1-based source column (or 0)
 * string          message - formatted diagnostic message without trailing newline
 */
typedef struct VexCliJsonDiag {
    VexDiagSeverity sev;
    string          code;
    string          file;
    u32             line;
    u32             col;
    string          message;
} VexCliJsonDiag;

/**
 * Arena-backed bag collecting diagnostics emitted under `--json`.
 *
 * VexCompilerArena *arena     - owning CLI arena
 * VexCliJsonDiag   *items     - captured diagnostics array
 * bytes             count     - number of captured diagnostics
 * bytes             cap       - allocated capacity of items
 * u32               errCount  - captured error count
 * u32               warnCount - captured warning count
 */
typedef struct VexCliJsonDiagBag {
    VexCompilerArena *arena;
    VexCliJsonDiag   *items;
    bytes             count;
    bytes             cap;
    u32               errCount;
    u32               warnCount;
} VexCliJsonDiagBag;

/**
 * Runs the vexc command-line driver.
 * @param argc argument count
 * @param argv argument vector
 * @return process exit code (0 on success)
 */
i32 VexCli_run(int argc, char **argv);

#endif
