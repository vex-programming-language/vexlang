#ifndef VEXLANG_SUBSTRATE_H
#define VEXLANG_SUBSTRATE_H

#include "base/base.h"
#include "overseer/overseer.h"

/**
 * Computed 64-bit ABI layout for a class struct block.
 *
 * bytes fileIdx      - index into Overseer.files
 * VexStr className   - declaring class name
 * bytes sizeBytes    - total struct size including trailing alignment padding
 * bytes alignBytes   - natural alignment in bytes (1 when #packed)
 * bytes paddingBytes - internal and trailing padding bytes
 * bool  isPacked     - true when class carries #packed
 * bool  isScalar     - true when class carries #scalar
 */
typedef struct SubstrateStructLayout {
    bytes  fileIdx;
    VexStr className;
    bytes  sizeBytes;
    bytes  alignBytes;
    bytes  paddingBytes;
    bool   isPacked;
    bool   isScalar;
} SubstrateStructLayout;

/**
 * Computed 64-bit ABI layout for a single field inside a class struct block.
 *
 * VexStr name        - field name
 * bytes  offsetBytes - byte offset from start of enclosing struct
 * bytes  sizeBytes   - total byte size including fixed arrayLen multiplier
 * bytes  alignBytes  - effective natural alignment in bytes
 * u32    arrayLen    - fixed array element count (1 when non-array)
 */
typedef struct SubstrateFieldLayout {
    VexStr name;
    bytes  offsetBytes;
    bytes  sizeBytes;
    bytes  alignBytes;
    u32    arrayLen;
} SubstrateFieldLayout;

/**
 * Static lowest/largest stack and heap footprint for a single method.
 *
 * bytes fileIdx          - index into Overseer.files
 * bytes methodIdx        - index into files[fileIdx].methods
 * VexStr className       - owning class name
 * VexStr methodName      - method name (or "construct")
 * bytes localStackBytes  - own frame bytes (locals + parameters + ABI frame)
 * bytes minStackBytes    - lowest total stack bytes along any execution path
 * bytes maxStackBytes    - largest total stack bytes along any acyclic path
 * bytes minHeapBytes     - lowest arena/heap allocation bytes along any path
 * bytes maxHeapBytes     - largest arena/heap allocation bytes along any acyclic path
 * bool  isRecursive      - true when call graph contains a cycle reachable from this method
 * bool  hasUnboundedHeap - true when loop or dynamic-sized allocation occurs
 * bool  isHotcode        - true when method carries #hotcode
 * bool  isColdcode       - true when method carries #coldcode
 * u8    visitState       - internal DFS state (0 = unvisited, 1 = active, 2 = done)
 */
typedef struct SubstrateMethodFootprint {
    bytes  fileIdx;
    bytes  methodIdx;
    VexStr className;
    VexStr methodName;
    bytes  localStackBytes;
    bytes  minStackBytes;
    bytes  maxStackBytes;
    bytes  minHeapBytes;
    bytes  maxHeapBytes;
    bool   isRecursive;
    bool   hasUnboundedHeap;
    bool   isHotcode;
    bool   isColdcode;
    u8     visitState;
} SubstrateMethodFootprint;

/**
 * Application-wide static substrate footprint report.
 *
 * SubstrateStructLayout    *structs              - per-class struct layouts
 * bytes                     structCount          - number of struct layouts
 * SubstrateMethodFootprint *methods              - per-method footprints
 * bytes                     methodCount          - number of analyzed methods
 * bytes                     staticGlobalsBytes   - static module variable storage
 * bytes                     appMinStackBytes     - lowest application stack bytes
 * bytes                     appMaxStackBytes     - largest application stack bytes
 * bytes                     appMinHeapBytes      - lowest application heap/arena bytes
 * bytes                     appMaxHeapBytes      - largest application heap/arena bytes
 * bytes                     appLowestTotalBytes  - static + min stack + min heap
 * bytes                     appLargestTotalBytes - static + max stack + max heap
 * bool                      hasUnboundedStack    - true if recursion is reachable from entry
 * bool                      hasUnboundedHeap     - true if dynamic/loop heap is reachable
 */
typedef struct SubstrateReport {
    SubstrateStructLayout    *structs;
    bytes                     structCount;
    SubstrateMethodFootprint *methods;
    bytes                     methodCount;
    bytes                     staticGlobalsBytes;
    bytes                     appMinStackBytes;
    bytes                     appMaxStackBytes;
    bytes                     appMinHeapBytes;
    bytes                     appMaxHeapBytes;
    bytes                     appLowestTotalBytes;
    bytes                     appLargestTotalBytes;
    bool                      hasUnboundedStack;
    bool                      hasUnboundedHeap;
} SubstrateReport;

/**
 * Internal bounds accumulator for statement/expression path analysis.
 */
typedef struct SubstrateBounds {
    bytes minStack;
    bytes maxStack;
    bytes minHeap;
    bytes maxHeap;
    bool  recursive;
    bool  unboundedHeap;
} SubstrateBounds;

/**
 * Computes field-by-field 64-bit ABI layout for a single class struct block,
 * including inherited base-class embedding at offset 0 and fixed arrayLen multipliers.
 * @param ov              populated Overseer state
 * @param f               target class file AST
 * @param arena           optional arena used to allocate outFields
 * @param outFields       optional output pointer for field layout array
 * @param outFieldCount   optional output pointer for number of layout fields
 * @param outSizeBytes    optional output pointer for total padded struct size
 * @param outAlignBytes   optional output pointer for struct alignment
 * @param outPaddingBytes optional output pointer for internal + trailing padding bytes
 * @return true on success
 */
bool Substrate_computeClassLayout(readonly VexOverseer *ov, readonly VexFile *f,
                                  VexCompilerArena *arena,
                                  SubstrateFieldLayout **outFields, bytes *outFieldCount,
                                  bytes *outSizeBytes, bytes *outAlignBytes,
                                  bytes *outPaddingBytes);

/**
 * Computes static per-struct, per-function, and application-wide min/max footprint.
 * @param report output report populated in arena
 * @param arena  compiler arena for report arrays
 * @param ov     populated Overseer state
 * @return true on success
 */
bool Substrate_analyze(SubstrateReport *report, VexCompilerArena *arena, readonly VexOverseer *ov);

/**
 * Prints a human-readable substrate footprint report to out.
 * @param report analyzed SubstrateReport
 * @param out    output stream (e.g. stdout)
 */
fn Substrate_printReport(readonly SubstrateReport *report, FILE *out);

#endif
