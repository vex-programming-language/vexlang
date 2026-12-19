#ifndef VEX_RELATIONAL_H
#define VEX_RELATIONAL_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define VEX_RETABLE_MAGIC 0xBE6C0000u

/**
 * 16-byte generational handle into a homogeneous per-class ReTable.
 *
 * uint64_t tablePtr - pointer to owning ReTable
 * uint32_t row      - dense row index inside the ReTable
 * uint32_t gen      - monotonic generation counter for stale-handle detection
 */
typedef struct VexReHandle {
    uint64_t tablePtr;
    uint32_t row;
    uint32_t gen;
} VexReHandle;

/**
 * Cold field descriptor exposed by a class schema for public fields only.
 * Private and secure<T> fields are never registered in VexReFieldDesc.
 *
 * const char *name   - NUL-terminated public field name
 * uint32_t    offset - byte offset inside the row payload
 * uint32_t    size   - field width in bytes (1, 2, 4, 8, or 16)
 * uint8_t     kind   - 0=i64/u64, 1=f64, 2=bool, 3=string, 4=handle
 */
typedef struct VexReFieldDesc {
    const char *name;
    uint32_t    offset;
    uint32_t    size;
    uint8_t     kind;
} VexReFieldDesc;

/**
 * Homogeneous per-class table with BE6C typeId header and generational rows.
 *
 * uint32_t              magic      - VEX_RETABLE_MAGIC | (typeId & 0xFFFFu)
 * uint32_t              typeId     - 32-bit class type identifier
 * const char           *typeName   - NUL-terminated class name
 * uint32_t              rowStride  - payload bytes per row
 * uint32_t              count      - allocated row slots
 * uint32_t              capacity   - current row capacity
 * uint8_t              *data       - contiguous row payload storage
 * uint32_t             *gens       - per-row generation counters
 * uint8_t              *alive      - per-row liveness flags (1=live, 0=free)
 * const VexReFieldDesc *fields     - cold public field metadata array
 * uint32_t              fieldCount - number of public fields
 */
typedef struct VexReTable {
    uint32_t              magic;
    uint32_t              typeId;
    const char           *typeName;
    uint32_t              rowStride;
    uint32_t              count;
    uint32_t              capacity;
    uint8_t              *data;
    uint32_t             *gens;
    uint8_t              *alive;
    const VexReFieldDesc *fields;
    uint32_t              fieldCount;
} VexReTable;

/**
 * One open-addressed hash slot in the cold Relational symbol registry.
 *
 * char       *key      - owned NUL-terminated symbol name
 * const char *typeName - optional NUL-terminated type name
 * uint64_t    value    - stored 64-bit value or handle bits
 * uint32_t    hash     - cached FNV-1a hash of key
 * bool        occupied - true when slot holds a live binding
 */
typedef struct VexRelEntry {
    char       *key;
    const char *typeName;
    uint64_t    value;
    uint32_t    hash;
    bool        occupied;
} VexRelEntry;

/**
 * One registered class public-field schema entry for Relational.fields().
 *
 * char *typeName   - owned NUL-terminated class name
 * char *fieldsList - owned comma-separated public field list
 */
typedef struct VexRelSchema {
    char *typeName;
    char *fieldsList;
} VexRelSchema;

/**
 * Initializes a homogeneous ReTable with BE6C magic header and initial capacity.
 * @param tbl        table to initialize
 * @param typeId     numeric class type identifier
 * @param typeName   NUL-terminated class name
 * @param rowStride  bytes per row
 * @param initialCap initial row capacity
 * @param fields     optional public field metadata array
 * @param fieldCount number of entries in fields
 * @return true on success
 */
bool vex_retable_init(VexReTable *tbl, uint32_t typeId, const char *typeName,
                      uint32_t rowStride, uint32_t initialCap,
                      const VexReFieldDesc *fields, uint32_t fieldCount);

/**
 * Allocates a new live row inside tbl and returns its 16-byte generational handle.
 * @param tbl owning ReTable
 * @return 16-byte VexReHandle (tablePtr == 0 on failure)
 */
VexReHandle vex_retable_alloc(VexReTable *tbl);

/**
 * Releases a row inside tbl and bumps its generation counter.
 * @param h 16-byte generational handle
 * @return true if the handle was live and released
 */
bool vex_retable_free(VexReHandle h);

/**
 * Resolves a live 16-byte generational handle to its row payload pointer.
 * @param h 16-byte generational handle
 * @return row payload pointer, or nullptr if stale or invalid
 */
void *vex_retable_resolve(VexReHandle h);

/**
 * Registers a named symbol in the cold Relational registry (O(1) hash lookup).
 * @param name     NUL-terminated symbol key
 * @param value    64-bit payload or object handle bits
 * @param typeName optional NUL-terminated class or type name
 * @return true on success
 */
bool vex_rel_define(const char *name, uint64_t value, const char *typeName);

/**
 * Looks up a named symbol or dotted public-field path in the cold Relational registry.
 * @param path NUL-terminated key or dotted path (e.g. "camera" or "camera.yaw")
 * @return stored 64-bit value, or 0 if not found
 */
uint64_t vex_rel_get(const char *path);

/**
 * Updates an existing named symbol or dotted public-field path in the cold Relational registry.
 * @param path  NUL-terminated key or dotted path
 * @param value new 64-bit value
 * @return true if the symbol or public field existed and was updated
 */
bool vex_rel_set(const char *path, uint64_t value);

/**
 * Checks whether a symbol key exists in the cold Relational registry.
 * @param path NUL-terminated key
 * @return true if present
 */
bool vex_rel_has(const char *path);

/**
 * Registers a cold class schema (public fields only) for Relational.fields().
 * @param typeName   NUL-terminated class name
 * @param fieldsList comma-separated public field names
 * @return true on success
 */
bool vex_rel_register_schema(const char *typeName, const char *fieldsList);

/**
 * Returns the comma-separated public field list for a registered class name.
 * @param typeName NUL-terminated class name
 * @return NUL-terminated public field list, or "" if unknown
 */
const char *vex_rel_fields(const char *typeName);

/**
 * Clears all entries in the cold Relational registry (for test isolation).
 */
void vex_rel_clear(void);

#endif
