#include "vex_relational.h"
#include <stdlib.h>
#include <string.h>

#define VEX_REL_BUCKET_CAP 256u
#define VEX_REL_SCHEMA_CAP 128u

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

static VexRelEntry  s_relEntries[VEX_REL_BUCKET_CAP];
static VexRelSchema s_relSchemas[VEX_REL_SCHEMA_CAP];
static uint32_t     s_relSchemaCount = 0u;

/**
 * Computes a 32-bit FNV-1a hash over a NUL-terminated string.
 * @param s input string
 * @return 32-bit hash value
 */
static uint32_t vex_rel_hash(const char *s)
{
    uint32_t h = 2166136261u;
    if (!s) {
        return h;
    }
    for (const unsigned char *p = (const unsigned char *) s; *p != 0u; p++) {
        h = (h ^ (uint32_t) (*p)) * 16777619u;
    }
    return h;
}

/**
 * Allocates a NUL-terminated copy of s using the standard runtime allocator.
 * @param s source string
 * @return newly allocated copy, or nullptr on allocation failure
 */
static char *vex_rel_dup(const char *s)
{
    if (!s) {
        return nullptr;
    }
    size_t len = strlen(s);
    char *out = (char *) malloc(len + 1u);
    if (!out) {
        return nullptr;
    }
    memcpy(out, s, len + 1u);
    return out;
}

bool vex_retable_init(VexReTable *tbl, uint32_t typeId, const char *typeName,
                      uint32_t rowStride, uint32_t initialCap,
                      const VexReFieldDesc *fields, uint32_t fieldCount)
{
    if (!tbl || rowStride == 0u) {
        return false;
    }
    uint32_t cap = initialCap > 0u ? initialCap : 16u;
    memset(tbl, 0, sizeof(VexReTable));
    (*tbl).magic = VEX_RETABLE_MAGIC | (typeId & 0xFFFFu);
    (*tbl).typeId = typeId;
    (*tbl).typeName = typeName ? typeName : "";
    (*tbl).rowStride = rowStride;
    (*tbl).capacity = cap;
    (*tbl).fields = fields;
    (*tbl).fieldCount = fieldCount;
    (*tbl).data = (uint8_t *) calloc((size_t) cap, (size_t) rowStride);
    (*tbl).gens = (uint32_t *) calloc((size_t) cap, sizeof(uint32_t));
    (*tbl).alive = (uint8_t *) calloc((size_t) cap, sizeof(uint8_t));
    if (!(*tbl).data || !(*tbl).gens || !(*tbl).alive) {
        free((*tbl).data);
        free((*tbl).gens);
        free((*tbl).alive);
        memset(tbl, 0, sizeof(VexReTable));
        return false;
    }
    return true;
}

VexReHandle vex_retable_alloc(VexReTable *tbl)
{
    VexReHandle h;
    memset(&h, 0, sizeof(h));
    if (!tbl || ((*tbl).magic & 0xFFFF0000u) != VEX_RETABLE_MAGIC) {
        return h;
    }
    uint32_t row = (*tbl).count;
    for (uint32_t i = 0u; i < (*tbl).count; i++) {
        if ((*tbl).alive[i] == 0u) {
            row = i;
            break;
        }
    }
    if (row >= (*tbl).capacity) {
        uint32_t newCap = (*tbl).capacity * 2u;
        uint8_t *nd = (uint8_t *) realloc((*tbl).data, (size_t) newCap * (size_t) (*tbl).rowStride);
        uint32_t *ng = (uint32_t *) realloc((*tbl).gens, (size_t) newCap * sizeof(uint32_t));
        uint8_t *na = (uint8_t *) realloc((*tbl).alive, (size_t) newCap * sizeof(uint8_t));
        if (!nd || !ng || !na) {
            return h;
        }
        memset(nd + (size_t) (*tbl).capacity * (size_t) (*tbl).rowStride, 0,
               (size_t) (newCap - (*tbl).capacity) * (size_t) (*tbl).rowStride);
        memset(ng + (*tbl).capacity, 0, (size_t) (newCap - (*tbl).capacity) * sizeof(uint32_t));
        memset(na + (*tbl).capacity, 0, (size_t) (newCap - (*tbl).capacity) * sizeof(uint8_t));
        (*tbl).data = nd;
        (*tbl).gens = ng;
        (*tbl).alive = na;
        (*tbl).capacity = newCap;
    }
    if (row == (*tbl).count) {
        (*tbl).count = (*tbl).count + 1u;
    }
    (*tbl).gens[row] = (*tbl).gens[row] + 1u;
    if ((*tbl).gens[row] == 0u) {
        (*tbl).gens[row] = 1u;
    }
    (*tbl).alive[row] = 1u;
    memset((*tbl).data + (size_t) row * (size_t) (*tbl).rowStride, 0, (size_t) (*tbl).rowStride);
    h.tablePtr = (uint64_t) (uintptr_t) tbl;
    h.row = row;
    h.gen = (*tbl).gens[row];
    return h;
}

bool vex_retable_free(VexReHandle h)
{
    if (h.tablePtr == 0u) {
        return false;
    }
    VexReTable *tbl = (VexReTable *) (uintptr_t) h.tablePtr;
    if (((*tbl).magic & 0xFFFF0000u) != VEX_RETABLE_MAGIC) {
        return false;
    }
    if (h.row >= (*tbl).count || (*tbl).alive[h.row] == 0u || (*tbl).gens[h.row] != h.gen) {
        return false;
    }
    (*tbl).alive[h.row] = 0u;
    (*tbl).gens[h.row] = (*tbl).gens[h.row] + 1u;
    return true;
}

void *vex_retable_resolve(VexReHandle h)
{
    if (h.tablePtr == 0u) {
        return nullptr;
    }
    VexReTable *tbl = (VexReTable *) (uintptr_t) h.tablePtr;
    if (((*tbl).magic & 0xFFFF0000u) != VEX_RETABLE_MAGIC) {
        return nullptr;
    }
    if (h.row >= (*tbl).count || (*tbl).alive[h.row] == 0u || (*tbl).gens[h.row] != h.gen) {
        return nullptr;
    }
    return (void *) ((*tbl).data + (size_t) h.row * (size_t) (*tbl).rowStride);
}

bool vex_rel_define(const char *name, uint64_t value, const char *typeName)
{
    if (!name || name[0] == '\0') {
        return false;
    }
    uint32_t h = vex_rel_hash(name);
    uint32_t mask = VEX_REL_BUCKET_CAP - 1u;
    for (uint32_t step = 0u; step < VEX_REL_BUCKET_CAP; step++) {
        uint32_t slot = (h + step) & mask;
        if (!s_relEntries[slot].occupied) {
            s_relEntries[slot].key = vex_rel_dup(name);
            s_relEntries[slot].typeName = typeName ? typeName : "";
            s_relEntries[slot].value = value;
            s_relEntries[slot].hash = h;
            s_relEntries[slot].occupied = true;
            return true;
        }
        if (s_relEntries[slot].hash == h && strcmp(s_relEntries[slot].key, name) == 0) {
            s_relEntries[slot].value = value;
            if (typeName && typeName[0] != '\0') {
                s_relEntries[slot].typeName = typeName;
            }
            return true;
        }
    }
    return false;
}

uint64_t vex_rel_get(const char *path)
{
    if (!path || path[0] == '\0') {
        return 0u;
    }
    uint32_t h = vex_rel_hash(path);
    uint32_t mask = VEX_REL_BUCKET_CAP - 1u;
    for (uint32_t step = 0u; step < VEX_REL_BUCKET_CAP; step++) {
        uint32_t slot = (h + step) & mask;
        if (!s_relEntries[slot].occupied) {
            return 0u;
        }
        if (s_relEntries[slot].hash == h && strcmp(s_relEntries[slot].key, path) == 0) {
            return s_relEntries[slot].value;
        }
    }
    return 0u;
}

bool vex_rel_set(const char *path, uint64_t value)
{
    if (!path || path[0] == '\0') {
        return false;
    }
    uint32_t h = vex_rel_hash(path);
    uint32_t mask = VEX_REL_BUCKET_CAP - 1u;
    for (uint32_t step = 0u; step < VEX_REL_BUCKET_CAP; step++) {
        uint32_t slot = (h + step) & mask;
        if (!s_relEntries[slot].occupied) {
            return false;
        }
        if (s_relEntries[slot].hash == h && strcmp(s_relEntries[slot].key, path) == 0) {
            s_relEntries[slot].value = value;
            return true;
        }
    }
    return false;
}

bool vex_rel_has(const char *path)
{
    if (!path || path[0] == '\0') {
        return false;
    }
    uint32_t h = vex_rel_hash(path);
    uint32_t mask = VEX_REL_BUCKET_CAP - 1u;
    for (uint32_t step = 0u; step < VEX_REL_BUCKET_CAP; step++) {
        uint32_t slot = (h + step) & mask;
        if (!s_relEntries[slot].occupied) {
            return false;
        }
        if (s_relEntries[slot].hash == h && strcmp(s_relEntries[slot].key, path) == 0) {
            return true;
        }
    }
    return false;
}

bool vex_rel_register_schema(const char *typeName, const char *fieldsList)
{
    if (!typeName || typeName[0] == '\0') {
        return false;
    }
    for (uint32_t i = 0u; i < s_relSchemaCount; i++) {
        if (strcmp(s_relSchemas[i].typeName, typeName) == 0) {
            free(s_relSchemas[i].fieldsList);
            s_relSchemas[i].fieldsList = vex_rel_dup(fieldsList ? fieldsList : "");
            return true;
        }
    }
    if (s_relSchemaCount >= VEX_REL_SCHEMA_CAP) {
        return false;
    }
    s_relSchemas[s_relSchemaCount].typeName = vex_rel_dup(typeName);
    s_relSchemas[s_relSchemaCount].fieldsList = vex_rel_dup(fieldsList ? fieldsList : "");
    s_relSchemaCount = s_relSchemaCount + 1u;
    return true;
}

const char *vex_rel_fields(const char *typeName)
{
    if (!typeName || typeName[0] == '\0') {
        return "";
    }
    for (uint32_t i = 0u; i < s_relSchemaCount; i++) {
        if (strcmp(s_relSchemas[i].typeName, typeName) == 0) {
            return s_relSchemas[i].fieldsList ? s_relSchemas[i].fieldsList : "";
        }
    }
    return "";
}

void vex_rel_clear(void)
{
    for (uint32_t i = 0u; i < VEX_REL_BUCKET_CAP; i++) {
        if (s_relEntries[i].occupied) {
            free(s_relEntries[i].key);
            s_relEntries[i].key = nullptr;
            s_relEntries[i].typeName = nullptr;
            s_relEntries[i].value = 0u;
            s_relEntries[i].hash = 0u;
            s_relEntries[i].occupied = false;
        }
    }
}
