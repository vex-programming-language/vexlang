#ifndef VEXLANG_BASE_H
#define VEXLANG_BASE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int8_t       i8;
typedef int16_t      i16;
typedef int32_t      i32;
typedef int64_t      i64;
typedef uint8_t      u8;
typedef uint16_t     u16;
typedef uint32_t     u32;
typedef uint64_t     u64;
typedef float        f32;
typedef double       f64;
typedef size_t       bytes;
typedef const char  *string;
typedef void        *any;

#define fn       void
#define readonly const
#define discard  void

#define VEXC_ARENA_CAP (8u * 1024u * 1024u)

/**
 * Borrowed non-owning UTF-8 slice into a source buffer.
 * @field data pointer to first byte
 * @field len  byte length of slice
 */
typedef struct VexStr {
    string data;
    bytes  len;
} VexStr;

#include "diag/diag.h"

/**
 * Single heap slab inside a growable VexCompilerArena.
 * @field base   slab bytes
 * @field offset current bump offset
 * @field cap    slab capacity in bytes
 * @field next   previous slab in chain
 */
typedef struct VexCompilerSlab {
    u8                     *base;
    bytes                   offset;
    bytes                   cap;
    struct VexCompilerSlab *next;
} VexCompilerSlab;

/**
 * Growable bump-pointer compiler arena backing all AST, token, and checker allocations.
 * @field head current active slab
 */
typedef struct VexCompilerArena {
    VexCompilerSlab *head;
} VexCompilerArena;

/**
 * Classification bitflags for built-in vex primitive types.
 */
typedef enum VexPrimFlags {
    VEX_PRIM_NONE         = 0u,
    VEX_PRIM_INT          = 1u << 0,
    VEX_PRIM_UNSIGNED     = 1u << 1,
    VEX_PRIM_FLOAT        = 1u << 2,
    VEX_PRIM_VEC          = 1u << 3,
    VEX_PRIM_MAT          = 1u << 4,
    VEX_PRIM_NON_NULLABLE = 1u << 5,
    VEX_PRIM_RESERVED     = 1u << 6,
    VEX_PRIM_COLOR        = 1u << 7,
    VEX_PRIM_BITS         = 1u << 8,
    VEX_PRIM_FIXED        = 1u << 9,
    VEX_PRIM_RECT         = 1u << 10
} VexPrimFlags;

/**
 * Metadata entry for a built-in vex primitive type.
 * @field name  canonical vex type name
 * @field flags VexPrimFlags bitmask
 * @field bits  scalar bit width (0 when not applicable)
 * @field msl   Metal Shading Language type name (nullptr if unsupported)
 * @field glsl  GLSL compute shader type name (nullptr if unsupported)
 */
typedef struct VexPrimMeta {
    string name;
    u32    flags;
    u32    bits;
    string msl;
    string glsl;
} VexPrimMeta;

/**
 * Constructs a VexStr slice from a pointer and byte length.
 * @param data pointer to first byte (may be nullptr)
 * @param len  byte length
 * @return VexStr value
 */
VexStr VexStr_fromParts(string data, bytes len);

/**
 * Constructs a VexStr slice from a NUL-terminated C string.
 * @param c NUL-terminated string (may be nullptr)
 * @return VexStr value
 */
VexStr VexStr_fromC(string c);

/**
 * Compares two VexStr slices for exact byte equality.
 * @param a first slice
 * @param b second slice
 * @return true when both slices have identical bytes
 */
bool VexStr_equals(VexStr a, VexStr b);

/**
 * Compares a VexStr slice against a NUL-terminated C string.
 * @param a slice
 * @param c C string (may be nullptr)
 * @return true when equal
 */
bool VexStr_equalsC(VexStr a, string c);

/**
 * Allocates a NUL-terminated copy of s inside arena.
 * @param arena compiler arena
 * @param s     source slice
 * @return NUL-terminated string owned by arena
 */
string VexStr_dupC(VexCompilerArena *arena, VexStr s);

/**
 * Allocates a new zero-initialized compiler slab of capacity cap.
 * @param cap slab capacity in bytes
 * @return newly allocated slab or nullptr on OOM
 */
VexCompilerSlab *VexCompilerSlab_new(bytes cap);

/**
 * Initializes a growable compiler arena with an initial slab capacity.
 * @param arena arena to initialize
 * @param cap   initial slab capacity (0 uses VEXC_ARENA_CAP)
 * @return true on success
 */
bool VexCompilerArena_init(VexCompilerArena *arena, bytes cap);

/**
 * Releases all heap slabs owned by arena.
 * @param arena arena to destroy
 */
fn VexCompilerArena_destroy(VexCompilerArena *arena);

/**
 * Allocates sz zero-initialized 16-byte aligned bytes from arena.
 * @param arena compiler arena
 * @param sz    requested size in bytes
 * @return pointer to allocated memory
 */
any VexCompilerArena_alloc(VexCompilerArena *arena, bytes sz);

/**
 * Grows an arena allocation by copying oldBytes into a fresh newBytes block.
 * @param arena    compiler arena
 * @param oldPtr   existing pointer (may be nullptr)
 * @param oldBytes existing byte size
 * @param newBytes new byte size
 * @return pointer to new block
 */
any VexCompilerArena_grow(VexCompilerArena *arena, any oldPtr, bytes oldBytes, bytes newBytes);

/**
 * Looks up built-in primitive metadata by canonical vex type name.
 * @param name type name slice
 * @return metadata pointer, or nullptr if not a built-in primitive
 */
readonly VexPrimMeta *vex_prim_find(VexStr name);

/**
 * Checks whether a built-in primitive carries all bits in flag.
 * @param name type name slice
 * @param flag VexPrimFlags mask
 * @return true when matching
 */
bool vex_prim_has_flag(VexStr name, u32 flag);

bool vex_prim_is_reserved(VexStr name);
bool vex_prim_is_int(VexStr name);
bool vex_prim_is_unsigned(VexStr name);
bool vex_prim_is_float(VexStr name);
bool vex_prim_is_vec(VexStr name);
bool vex_prim_is_mat(VexStr name);
bool vex_prim_is_rect(VexStr name);
bool vex_prim_is_numeric_scalar(VexStr name);
bool vex_prim_decode_math_type(VexStr name, VexStr genericArg,
                               char *outKind, u32 *outDim, VexStr *outElem);
bool vex_prim_is_non_nullable_scalar(VexStr name);
bool vex_prim_is_bits(VexStr name);
bool vex_prim_is_fixed(VexStr name);
bool vex_prim_is_varutf8(VexStr name, u32 *outCap);
bool vex_prim_is_varutf16(VexStr name, u32 *outCap);
bool vex_prim_is_varutf(VexStr name, u32 *outCap, bool *outIs16);
u32  vex_prim_int_bit_width(VexStr name);

#endif
