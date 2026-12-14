#ifndef VEXLANG_CLI_H
#define VEXLANG_CLI_H

#include "base/base.h"
#include "compactor/compactor.h"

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
 * Runs the vexc command-line driver.
 * @param argc argument count
 * @param argv argument vector
 * @return process exit code (0 on success)
 */
i32 VexCli_run(int argc, char **argv);

#endif
