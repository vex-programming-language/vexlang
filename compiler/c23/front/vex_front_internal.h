#ifndef VEX_FRONT_INTERNAL_H
#define VEX_FRONT_INTERNAL_H

#include "base/base.h"
#include "vex_front.h"

/**
 * Dynamic diagnostic accumulator used by vex_front_analyze_source.
 *
 * VexFrontDiag *items - heap-allocated diagnostics array
 * size_t count        - number of populated diagnostics
 * size_t cap          - allocated slot capacity
 */
typedef struct VexFrontDiagVec {
    VexFrontDiag *items;
    size_t        count;
    size_t        cap;
} VexFrontDiagVec;

/**
 * Dynamic symbol accumulator used by vex_front_analyze_source.
 *
 * VexFrontSymbol *items - heap-allocated symbols array
 * size_t count          - number of populated symbols
 * size_t cap            - allocated slot capacity
 */
typedef struct VexFrontSymVec {
    VexFrontSymbol *items;
    size_t          count;
    size_t          cap;
} VexFrontSymVec;

/**
 * Dynamic import accumulator used by vex_front_analyze_source.
 *
 * VexFrontImport *items - heap-allocated imports array
 * size_t count          - number of populated imports
 * size_t cap            - allocated slot capacity
 */
typedef struct VexFrontImpVec {
    VexFrontImport *items;
    size_t          count;
    size_t          cap;
} VexFrontImpVec;

/**
 * Dynamic expression metadata accumulator used by vex_front_analyze_source.
 *
 * VexFrontExprInfo *items - heap-allocated expression info array
 * size_t count            - number of populated entries
 * size_t cap              - allocated slot capacity
 */
typedef struct VexFrontExprVec {
    VexFrontExprInfo *items;
    size_t            count;
    size_t            cap;
} VexFrontExprVec;

/**
 * Statement walker context for collecting local variable symbols inside a method.
 *
 * VexFrontSymVec *syms    - target symbol vector
 * string ownerName        - enclosing class name
 * string fileName         - primary file path
 * uint32_t scopeStartLine - 1-based start line of enclosing method
 * uint32_t scopeEndLine   - 1-based end line of enclosing method
 */
typedef struct VexFrontLocalCtx {
    VexFrontSymVec *syms;
    string          ownerName;
    string          fileName;
    uint32_t        scopeStartLine;
    uint32_t        scopeEndLine;
} VexFrontLocalCtx;

#endif
