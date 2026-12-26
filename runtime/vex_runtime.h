#ifndef VEXLANG_RUNTIME_H
#define VEXLANG_RUNTIME_H

#define VEX_RUNTIME_ABI 3

#include <math.h>
#include <setjmp.h>
#include <stdalign.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__APPLE__)
#include <os/lock.h>
#endif
#if defined(__APPLE__) || defined(__unix__)
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>
#endif
#if defined(_WIN32)
#include <windows.h>
#endif

typedef int8_t              i8;
typedef int16_t             i16;
typedef int32_t             i32;
typedef int64_t             i64;
#if defined(__SIZEOF_INT128__)
typedef __int128            i128;
#else
typedef struct {
    u64 lo;
    i64 hi;
} i128;
#endif
typedef uint8_t             u8;
typedef uint16_t            u16;
typedef uint32_t            u32;
typedef uint64_t            u64;
#if defined(__SIZEOF_INT128__)
typedef unsigned __int128   u128;
#else
typedef struct {
    u64 lo;
    u64 hi;
} u128;
#endif
typedef _Float16            f16;
#if defined(__FLT16_MANT_DIG__) && defined(__ARM_BF16_FORMAT_ALTERNATIVE) || defined(__clang__)
typedef __bf16              b16;
#else
typedef u16                 b16;
#endif
typedef float               f32;
typedef double              f64;
typedef size_t              bytes;
typedef char                utf8;

/**
 * 16-byte immutable UTF-8 string view carrying pointer and byte length.
 * Literals and arena-constructed strings also maintain a trailing NUL byte
 * at ptr[len] so C FFI calls can pass ptr directly without copying.
 * @field ptr pointer to UTF-8 byte sequence (nullptr for null string)
 * @field len byte length excluding any trailing NUL
 */
typedef struct VexString {
    const char *ptr;
    bytes       len;
} VexString;

typedef VexString           str;
typedef VexString           string;

#define VEX_STR_INIT(lit) { (lit), (bytes) (sizeof(lit) - 1u) }
#define VEX_STR_LIT(lit)  ((VexString) VEX_STR_INIT(lit))
#define VEX_STR_EMPTY     ((VexString){ "", (bytes) 0u })
#define VEX_STR_NULL      ((VexString){ nullptr, (bytes) 0u })

static inline VexString vex_str_from_parts(const char *ptr, bytes len)
{
    VexString s;
    s.ptr = ptr;
    s.len = len;
    return s;
}

static inline VexString vex_str_from_cstr(const char *cstr)
{
    VexString s;
    if (!cstr) {
        s.ptr = nullptr;
        s.len = 0u;
        return s;
    }
    s.ptr = cstr;
    s.len = (bytes) strlen(cstr);
    return s;
}

/**
 * 16-byte half-open index range [start, end) carrying two signed 64-bit bounds.
 * Serves as a reusable cursor for slice views, bit-window extraction, loops,
 * and Range.of(min, max) compatibility.
 * @field start inclusive lower bound (aliased as min)
 * @field end   exclusive upper bound (aliased as max)
 */
typedef struct VexRange {
    union {
        i64 start;
        i64 min;
    };
    union {
        i64 end;
        i64 max;
    };
} VexRange;

typedef VexRange            range;

static inline VexRange vex_range_make(i64 start, i64 end)
{
    VexRange r;
    r.start = start;
    r.end = end;
    return r;
}

static inline bytes vex_range_len(VexRange r)
{
    if (r.end <= r.start) {
        return 0u;
    }
    return (bytes) ((u64) r.end - (u64) r.start);
}

static inline u64 vex_bit_window_unchecked(u64 val, i64 start, i64 end)
{
    i64 w = end - start;
    if (w <= 0) {
        return 0ULL;
    }
    if (w >= 64) {
        return val >> (u64) start;
    }
    return (val >> (u64) start) & ((1ULL << (u64) w) - 1ULL);
}
typedef u32                 rgba8;
typedef u8                  bit1;
typedef u8                  bit2;
typedef u8                  bit4;
typedef u8                  bit8;
typedef u16                 bit16;
typedef u32                 bit32;
typedef u64                 bit64;
typedef i64                 fix64;
typedef i128                fix128;

#define VEX_BITCAST(DstType, expr) \
    __extension__ ({ \
        auto _vex_bc_src = (expr); \
        _Static_assert(sizeof(_vex_bc_src) == sizeof(DstType), "bitN reinterpret requires identical byte width"); \
        DstType _vex_bc_dst; \
        memcpy(&_vex_bc_dst, &_vex_bc_src, sizeof(DstType)); \
        _vex_bc_dst; \
    })

/**
 * 16-byte linear RGBA color primitive (4 x f32 channels in [0.0, 1.0]).
 * @field r red channel
 * @field g green channel
 * @field b blue channel
 * @field a alpha channel
 */
typedef struct VexColor {
    f32 r;
    f32 g;
    f32 b;
    f32 a;
} VexColor;

#define fn      void
#define final   const
#define atomic  _Atomic
#define discard void

typedef f32 vec2f __attribute__((ext_vector_type(2)));
typedef f32 vec3f __attribute__((ext_vector_type(3)));
typedef f32 vec4f __attribute__((ext_vector_type(4)));
typedef f64 vec2d __attribute__((ext_vector_type(2)));
typedef f64 vec3d __attribute__((ext_vector_type(3)));
typedef f64 vec4d __attribute__((ext_vector_type(4)));
typedef i32 vec2i __attribute__((ext_vector_type(2)));
typedef i32 vec3i __attribute__((ext_vector_type(3)));
typedef i32 vec4i __attribute__((ext_vector_type(4)));
typedef u32 vec2u __attribute__((ext_vector_type(2)));
typedef u32 vec3u __attribute__((ext_vector_type(3)));
typedef u32 vec4u __attribute__((ext_vector_type(4)));
typedef fix64 vec2q __attribute__((ext_vector_type(2)));
typedef fix64 vec3q __attribute__((ext_vector_type(3)));
typedef fix64 vec4q __attribute__((ext_vector_type(4)));

/**
 * 2x2 single-precision column-major matrix.
 * @field col column vectors
 */
typedef struct mat2f {
    union {
        vec2f col[2];
        struct { vec2f c0; vec2f c1; };
    };
} mat2f;

/**
 * 3x3 single-precision column-major matrix.
 * @field col column vectors
 */
typedef struct mat3f {
    union {
        vec3f col[3];
        struct { vec3f c0; vec3f c1; vec3f c2; };
    };
} mat3f;

/**
 * 4x4 single-precision column-major matrix.
 * @field col column vectors
 */
typedef struct mat4f {
    union {
        vec4f col[4];
        struct { vec4f c0; vec4f c1; vec4f c2; vec4f c3; };
    };
} mat4f;

/**
 * 2x2 double-precision column-major matrix.
 * @field col column vectors
 */
typedef struct mat2d {
    union {
        vec2d col[2];
        struct { vec2d c0; vec2d c1; };
    };
} mat2d;

/**
 * 3x3 double-precision column-major matrix.
 * @field col column vectors
 */
typedef struct mat3d {
    union {
        vec3d col[3];
        struct { vec3d c0; vec3d c1; vec3d c2; };
    };
} mat3d;

/**
 * 4x4 double-precision column-major matrix.
 * @field col column vectors
 */
typedef struct mat4d {
    union {
        vec4d col[4];
        struct { vec4d c0; vec4d c1; vec4d c2; vec4d c3; };
    };
} mat4d;

/**
 * Axis-aligned 2D rectangle with f32 components.
 * @field x origin x
 * @field y origin y
 * @field w width
 * @field h height
 */
typedef struct rectf {
    f32 x;
    f32 y;
    f32 w;
    f32 h;
} rectf;

/**
 * Axis-aligned 2D rectangle with f64 components.
 * @field x origin x
 * @field y origin y
 * @field w width
 * @field h height
 */
typedef struct rectd {
    f64 x;
    f64 y;
    f64 w;
    f64 h;
} rectd;

/**
 * Axis-aligned 2D rectangle with i32 components.
 * @field x origin x
 * @field y origin y
 * @field w width
 * @field h height
 */
typedef struct recti {
    i32 x;
    i32 y;
    i32 w;
    i32 h;
} recti;

/**
 * Axis-aligned 2D rectangle with u32 components.
 * @field x origin x
 * @field y origin y
 * @field w width
 * @field h height
 */
typedef struct rectu {
    u32 x;
    u32 y;
    u32 w;
    u32 h;
} rectu;

/**
 * Axis-aligned 2D rectangle with fix64 components.
 * @field x origin x
 * @field y origin y
 * @field w width
 * @field h height
 */
typedef struct rectq {
    fix64 x;
    fix64 y;
    fix64 w;
    fix64 h;
} rectq;

typedef struct VexField VexField;

/**
 * Runtime class metadata descriptor returned by Class.of(any).
 * @field name           class name
 * @field size           byte size of class instance
 * @field fields         array of public/internal struct field descriptors
 * @field fieldCount     number of entries in fields
 * @field functions      array of public method names declared on this class
 * @field functionCount  number of entries in functions
 * @field interfaces     array of adopted Owner::method interface names
 * @field interfaceCount number of entries in interfaces
 */
typedef struct VexClass {
    string                 name;
    bytes                  size;
    const VexField *const *fields;
    bytes                  fieldCount;
    const string          *functions;
    bytes                  functionCount;
    const string          *interfaces;
    bytes                  interfaceCount;
} VexClass;

/**
 * Tagged dynamic value backing vex lang `any`.
 * @field cls runtime class descriptor (nullptr for naked any)
 * @field ptr object pointer or payload address
 */
typedef struct VexAny {
    const VexClass *cls;
    void           *ptr;
    u64             id;
} VexAny;

typedef VexAny any;

/**
 * Universal runtime type identity descriptor returned by Type.of(val).
 * Covers primitives, classes, enums, slices, function pointers, and coexist unions.
 * @field id          stable 64-bit type identity hash/id
 * @field name        human-readable type name
 * @field size        byte size of values of this type
 * @field isClass     true when this type is a heap-backed class
 * @field isPrimitive true when this type is a built-in scalar/value primitive
 * @field cls         associated VexClass descriptor, or nullptr for non-class types
 */
typedef struct VexType {
    u64             id;
    string          name;
    bytes           size;
    bool            isClass;
    bool            isPrimitive;
    const VexClass *cls;
} VexType;

/**
 * Runtime field metadata descriptor returned by Class.fields(cls).
 * @field name    declared field name
 * @field type    runtime VexType descriptor of the field
 * @field offset  byte offset of the field inside the class data struct
 * @field isFinal true when the field is declared #final
 */
struct VexField {
    string         name;
    const VexType *type;
    bytes          offset;
    bool           isFinal;
};

#define VEX_SLICE_TYPEDEF(ElemType, SliceName) \
    typedef struct SliceName { \
        ElemType *ptr; \
        bytes     len; \
    } SliceName

VEX_SLICE_TYPEDEF(const VexType*, VexSlice_Type);
VEX_SLICE_TYPEDEF(const VexClass*, VexSlice_Class);
VEX_SLICE_TYPEDEF(const VexField*, VexSlice_Field);

[[maybe_unused]] static const VexType VEX_TYPE_i8      = { 1u,  VEX_STR_INIT("i8"),      sizeof(i8),            false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_i16     = { 2u,  VEX_STR_INIT("i16"),     sizeof(i16),           false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_i32     = { 3u,  VEX_STR_INIT("i32"),     sizeof(i32),           false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_i64     = { 4u,  VEX_STR_INIT("i64"),     sizeof(i64),           false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_i128    = { 5u,  VEX_STR_INIT("i128"),    sizeof(i128),          false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_u8      = { 6u,  VEX_STR_INIT("u8"),      sizeof(u8),            false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_u16     = { 7u,  VEX_STR_INIT("u16"),     sizeof(u16),           false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_u32     = { 8u,  VEX_STR_INIT("u32"),     sizeof(u32),           false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_u64     = { 9u,  VEX_STR_INIT("u64"),     sizeof(u64),           false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_u128    = { 10u, VEX_STR_INIT("u128"),    sizeof(u128),          false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_bytes   = { 11u, VEX_STR_INIT("bytes"),   sizeof(bytes),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_f16     = { 12u, VEX_STR_INIT("f16"),     sizeof(f16),           false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_b16     = { 13u, VEX_STR_INIT("b16"),     sizeof(b16),           false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_f32     = { 14u, VEX_STR_INIT("f32"),     sizeof(f32),           false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_f64     = { 15u, VEX_STR_INIT("f64"),     sizeof(f64),           false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_bool    = { 16u, VEX_STR_INIT("bool"),    sizeof(bool),          false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_utf8    = { 17u, VEX_STR_INIT("utf8"),    sizeof(utf8),          false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_string  = { 18u, VEX_STR_INIT("string"),  sizeof(string),        false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_any     = { 19u, VEX_STR_INIT("any"),     sizeof(VexAny),        false, false, nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_fn      = { 20u, VEX_STR_INIT("fn"),      sizeof(void*),         false, false, nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_void    = { 21u, VEX_STR_INIT("void"),    0u,                    false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_rgba8   = { 22u, VEX_STR_INIT("rgba8"),   sizeof(rgba8),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_color   = { 23u, VEX_STR_INIT("color"),   sizeof(VexColor),      false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_bit8    = { 24u, VEX_STR_INIT("bit8"),    sizeof(bit8),          false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_bit16   = { 25u, VEX_STR_INIT("bit16"),   sizeof(bit16),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_bit32   = { 26u, VEX_STR_INIT("bit32"),   sizeof(bit32),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_bit64   = { 27u, VEX_STR_INIT("bit64"),   sizeof(bit64),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_Class   = { 28u, VEX_STR_INIT("Class"),   sizeof(const VexClass*), false, false, nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_Type    = { 29u, VEX_STR_INIT("Type"),    sizeof(const VexType*),  false, false, nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_Range   = { 30u, VEX_STR_INIT("Range"),   sizeof(i64) * 2u,      false, false, nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_vec2f   = { 31u, VEX_STR_INIT("vec2f"),   sizeof(vec2f),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_vec3f   = { 32u, VEX_STR_INIT("vec3f"),   sizeof(vec3f),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_vec4f   = { 33u, VEX_STR_INIT("vec4f"),   sizeof(vec4f),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_vec2d   = { 34u, VEX_STR_INIT("vec2d"),   sizeof(vec2d),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_vec3d   = { 35u, VEX_STR_INIT("vec3d"),   sizeof(vec3d),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_vec4d   = { 36u, VEX_STR_INIT("vec4d"),   sizeof(vec4d),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_vec2i   = { 37u, VEX_STR_INIT("vec2i"),   sizeof(vec2i),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_vec3i   = { 38u, VEX_STR_INIT("vec3i"),   sizeof(vec3i),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_vec4i   = { 39u, VEX_STR_INIT("vec4i"),   sizeof(vec4i),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_vec2u   = { 40u, VEX_STR_INIT("vec2u"),   sizeof(vec2u),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_vec3u   = { 41u, VEX_STR_INIT("vec3u"),   sizeof(vec3u),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_vec4u   = { 42u, VEX_STR_INIT("vec4u"),   sizeof(vec4u),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_mat2f   = { 43u, VEX_STR_INIT("mat2f"),   sizeof(mat2f),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_mat3f   = { 44u, VEX_STR_INIT("mat3f"),   sizeof(mat3f),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_mat4f   = { 45u, VEX_STR_INIT("mat4f"),   sizeof(mat4f),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_mat2d   = { 46u, VEX_STR_INIT("mat2d"),   sizeof(mat2d),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_mat3d   = { 47u, VEX_STR_INIT("mat3d"),   sizeof(mat3d),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_mat4d   = { 48u, VEX_STR_INIT("mat4d"),   sizeof(mat4d),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_Field   = { 49u, VEX_STR_INIT("Field"),   sizeof(const VexField*), false, false, nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_bit1    = { 50u, VEX_STR_INIT("bit1"),    sizeof(bit1),          false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_bit4    = { 51u, VEX_STR_INIT("bit4"),    sizeof(bit4),          false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_fix64   = { 52u, VEX_STR_INIT("fix64"),   sizeof(fix64),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_fix128  = { 53u, VEX_STR_INIT("fix128"),  sizeof(fix128),        false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_bit2    = { 54u, VEX_STR_INIT("bit2"),    sizeof(bit2),          false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_vec2q   = { 55u, VEX_STR_INIT("vec2q"),   sizeof(vec2q),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_vec3q   = { 56u, VEX_STR_INIT("vec3q"),   sizeof(vec3q),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_vec4q   = { 57u, VEX_STR_INIT("vec4q"),   sizeof(vec4q),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_rectf   = { 58u, VEX_STR_INIT("rectf"),   sizeof(rectf),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_rectd   = { 59u, VEX_STR_INIT("rectd"),   sizeof(rectd),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_recti   = { 60u, VEX_STR_INIT("recti"),   sizeof(recti),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_rectu   = { 61u, VEX_STR_INIT("rectu"),   sizeof(rectu),         false, true,  nullptr };
[[maybe_unused]] static const VexType VEX_TYPE_rectq   = { 62u, VEX_STR_INIT("rectq"),   sizeof(rectq),         false, true,  nullptr };

static inline string VexType_name(const VexType *t)
{
    return t ? (*t).name : VEX_STR_EMPTY;
}

static inline bytes VexType_size(const VexType *t)
{
    return t ? (*t).size : 0u;
}

static inline bool VexType_isClass(const VexType *t)
{
    return t ? (*t).isClass : false;
}

static inline bool VexType_isPrimitive(const VexType *t)
{
    return t ? (*t).isPrimitive : false;
}

static inline const VexClass *VexType_asClass(const VexType *t)
{
    return t ? (*t).cls : nullptr;
}

static inline bool VexType_equals(const VexType *a, const VexType *b)
{
    if (a == b) {
        return true;
    }
    if (!a || !b) {
        return false;
    }
    return (*a).id == (*b).id;
}

VEX_SLICE_TYPEDEF(i8, VexSlice_i8);
VEX_SLICE_TYPEDEF(i16, VexSlice_i16);
VEX_SLICE_TYPEDEF(i32, VexSlice_i32);
VEX_SLICE_TYPEDEF(i64, VexSlice_i64);
VEX_SLICE_TYPEDEF(u8, VexSlice_u8);
VEX_SLICE_TYPEDEF(u16, VexSlice_u16);
VEX_SLICE_TYPEDEF(u32, VexSlice_u32);
VEX_SLICE_TYPEDEF(u64, VexSlice_u64);
VEX_SLICE_TYPEDEF(bytes, VexSlice_bytes);
VEX_SLICE_TYPEDEF(f32, VexSlice_f32);
VEX_SLICE_TYPEDEF(f64, VexSlice_f64);
VEX_SLICE_TYPEDEF(bool, VexSlice_bool);
VEX_SLICE_TYPEDEF(utf8, VexSlice_utf8);
VEX_SLICE_TYPEDEF(string, VexSlice_string);
VEX_SLICE_TYPEDEF(rgba8, VexSlice_rgba8);
VEX_SLICE_TYPEDEF(bit1, VexSlice_bit1);
VEX_SLICE_TYPEDEF(bit2, VexSlice_bit2);
VEX_SLICE_TYPEDEF(bit4, VexSlice_bit4);
VEX_SLICE_TYPEDEF(bit8, VexSlice_bit8);
VEX_SLICE_TYPEDEF(bit16, VexSlice_bit16);
VEX_SLICE_TYPEDEF(bit32, VexSlice_bit32);
VEX_SLICE_TYPEDEF(bit64, VexSlice_bit64);
VEX_SLICE_TYPEDEF(fix64, VexSlice_fix64);
VEX_SLICE_TYPEDEF(fix128, VexSlice_fix128);
VEX_SLICE_TYPEDEF(vec2q, VexSlice_vec2q);
VEX_SLICE_TYPEDEF(vec3q, VexSlice_vec3q);
VEX_SLICE_TYPEDEF(vec4q, VexSlice_vec4q);
VEX_SLICE_TYPEDEF(VexColor, VexSlice_color);
VEX_SLICE_TYPEDEF(VexAny, VexSlice_any);


#define VEX_MEMORY_HEADER_SIZE  32u
#define VEX_MEMORY_PAYLOAD_ALIGN 32u
#define VEX_MEMORY_ALIGN_MASK   (VEX_MEMORY_PAYLOAD_ALIGN - 1u)
#define VEX_MEMORY_SUGAR_MASK   0xFFFF000000000000ULL
#define VEX_MEMORY_SUGAR_VALUE  0xBE6C000000000000ULL
#define VEX_FREED_SENTINEL      ((void*) (uintptr_t) 0xDEAD000000000020ULL)

#if defined(__APPLE__) && defined(__aarch64__)
#define VEX_PAGE_SIZE  16384u
#define VEX_PAGE_SHIFT 14u
#else
#define VEX_PAGE_SIZE  4096u
#define VEX_PAGE_SHIFT 12u
#endif

_Static_assert(VEX_MEMORY_PAYLOAD_ALIGN == 32u, "payload floor is 32 bytes");
_Static_assert((1u << VEX_PAGE_SHIFT) == VEX_PAGE_SIZE, "page shift must match page size");

/**
 * 32-byte allocation prefix header before every arena payload.
 * @field typeId  self-describing type word with BE6C sugar and generation
 * @field hash    recomputed veto hash over (typeId, length, pointer)
 * @field length  payload byte count
 * @field pointer payload address (or FREED sentinel when poisoned)
 */
typedef struct VexMemoryHeader {
    u64 typeId;
    u64 hash;
    u64 length;
    u64 pointer;
} VexMemoryHeader;

_Static_assert(sizeof(VexMemoryHeader) == 32u, "VexMemoryHeader must stay 32 bytes");

/**
 * Policy for allocator memory-safety faults.
 */
typedef enum VexFaultPolicy {
    VEX_FAULT_ABORT = 0,
    VEX_FAULT_RETURN_FALSE = 1
} VexFaultPolicy;

typedef struct VexArenaChunk VexArenaChunk;
typedef struct VexArena VexArena;

bool      vex_str_buf_is_owned(VexString s);
bytes     vex_str_buf_size(VexString s);
VexString vex_str_buf_alloc(VexArena *arena, bytes minCap);
VexString vex_str_buf_reserve(VexArena *arena, VexString s, bytes minCap);
VexString vex_str_buf_append_bytes(VexArena *arena, VexString s, const u8 *data, bytes extra);
VexString vex_str_buf_append_i64(VexArena *arena, VexString s, i64 v);
VexString vex_str_buf_append_u64(VexArena *arena, VexString s, u64 v);
VexString vex_str_buf_clear(VexString s);
void      vex_str_buf_free(VexArena *arena, VexString s, const char *file, u32 line);
VexString vex_str_fixed_pack(VexArena *arena, VexString src, bytes cap);

/**
 * Unlinked-file mmap(MAP_SHARED) control block backing paged<T>.
 *
 * u64   magic      - VEX_PAGED_MAGIC when live
 * i32   fd         - unlinked temporary file descriptor (-1 when closed)
 * u8   *base       - mmap(PROT_NONE) reservation base with [0, mapLen) MAP_SHARED
 * bytes mapLen     - committed 16 KiB-aligned mmap length in bytes (>= 16384)
 * bytes payloadLen - logical payload length in bytes
 * bytes elemCount  - element count for slice payloads
 * bytes elemSize   - single element byte width
 * bytes reserveLen - reserved PROT_NONE virtual address window in bytes
 */
typedef struct VexPagedBox {
    u64   magic;
    i32   fd;
    u8   *base;
    bytes mapLen;
    bytes payloadLen;
    bytes elemCount;
    bytes elemSize;
    bytes reserveLen;
} VexPagedBox;

u64   vex_paged_alloc(bytes elemSize);
fn    vex_paged_write_slice(u64 handle, const void *src, bytes elemCount);
bytes vex_paged_append_slice(u64 handle, const void *src, bytes elemCount);
fn    vex_paged_read_slice(u64 handle, void **outPtr, bytes *outLen);
fn    vex_paged_evict(u64 handle);
fn    vex_paged_sync(u64 handle);
bool  vex_paged_is_alive(u64 handle);
bytes vex_paged_byte_size(u64 handle);
fn    vex_paged_free(u64 handle);
fn    vex_paged_clear_cache(void);

/**
 * Saved arena watermark restored when leaving a temporary scope.
 * @field arena  owning VexArena pointer
 * @field chunk  saved active chunk pointer
 * @field offset saved byte offset within chunk
 */
typedef struct VexArenaMark {
    VexArena      *arena;
    VexArenaChunk *chunk;
    bytes          offset;
} VexArenaMark;

/**
 * Jai-style thread-local execution context holding active allocators.
 * @field arena current primary object arena
 * @field temp  current transient scratch arena
 * @field flags reserved context flags
 */
typedef struct VexContext {
    VexArena *arena;
    VexArena *temp;
    u64       flags;
} VexContext;

fn vex_runtime_init(void);
fn vex_runtime_shutdown(void);

VexContext vex_ctx_current(void);
VexArena *vex_ctx_arena(void);
VexArena *vex_ctx_temp(void);
VexContext vex_ctx_push(VexArena *arena);
fn vex_ctx_pop(VexContext prev);

VexArena *vex_arena_create(bytes byteBudget, bytes maxPages);
fn vex_arena_destroy(VexArena *arena);
fn vex_arena_reset(VexArena *arena);
bytes vex_arena_active_bytes(const VexArena *arena);
bytes vex_arena_total_allocated(const VexArena *arena);
u64 vex_arena_exhaustions(const VexArena *arena);

void *vex_arena_alloc(VexArena *arena, u64 typeTag, bytes sz, u64 *outHandleId);
void *vex_arena_try_alloc(VexArena *arena, u64 typeTag, bytes sz, u64 *outHandleId);
bool vex_arena_free_raw(VexArena *arena, void *ptr, const char *file, u32 line);
bool vex_arena_free_handle(u64 *handleId, void **handlePtr, const char *file, u32 line);

bool vex_mem_is_freed(const void *ptr);
u64 vex_mem_type(const void *ptr);
bytes vex_mem_length(const void *ptr);
fn vex_mem_set_fault_policy(VexFaultPolicy policy);
u64 vex_mem_fault_count(void);

VexArenaMark vex_arena_enter(VexArena *arena);
fn vex_arena_leave(VexArenaMark mark);

typedef struct VexTrapFrame {
    jmp_buf              env;
    struct VexTrapFrame *prev;
    const char          *file;
    u32                  line;
    utf8                 msgBuf[256];
} VexTrapFrame;

fn vex_trap_frame_push(VexTrapFrame *f);
fn vex_trap_frame_pop(VexTrapFrame *f);
bool vex_trap_frame_active(void);

fn vex_throw_prefix(const char *file, u32 line);
_Noreturn fn vex_crash_dump(const char *kind, const char *file, u32 line, const char *msg,
                            const void *ptr, const VexArena *arena, const char *tip);
#include "vex_trap_gen.h"
_Noreturn fn vex_crash_msg(const char *file, u32 line, string msg);
_Noreturn fn vex_crash_now(const char *file, u32 line);

static inline const char *vex_str_cstr(VexArena *arena, VexString s)
{
    if (!s.ptr || s.len == 0u) {
        return "";
    }
    if (s.ptr[s.len] == '\0') {
        return s.ptr;
    }
    VexArena *target = arena ? arena : vex_ctx_temp();
    char *buf = (char*) vex_arena_alloc(target, 0x0002u, s.len + 1u, nullptr);
    memcpy(buf, s.ptr, s.len);
    buf[s.len] = '\0';
    return buf;
}

static inline bytes vex_str_len(string s)
{
    return s.ptr ? s.len : 0u;
}

static inline bool vex_str_eq(str a, str b)
{
    if (a.len != b.len) {
        return false;
    }
    if (a.ptr == b.ptr) {
        return true;
    }
    if (!a.ptr || !b.ptr) {
        return false;
    }
    return a.len == 0u || memcmp(a.ptr, b.ptr, a.len) == 0;
}

static inline bool vex_cstr_eq(const char *a, const char *b)
{
    if (a == b) {
        return true;
    }
    if (!a || !b) {
        return false;
    }
    return strcmp(a, b) == 0;
}

static inline bool vex_str_contains(str haystack, str needle)
{
    if (needle.len == 0u) {
        return haystack.ptr != nullptr;
    }
    if (!haystack.ptr || !needle.ptr || needle.len > haystack.len) {
        return false;
    }
    bytes limit = haystack.len - needle.len;
    for (bytes i = 0u; i <= limit; i = i + 1u) {
        if (haystack.ptr[i] == needle.ptr[0] &&
            memcmp(haystack.ptr + i, needle.ptr, needle.len) == 0) {
            return true;
        }
    }
    return false;
}

string vex_str_slice(VexArena *arena, string s, i64 start, i64 end, const char *file, u32 line);
VexSlice_string vex_args_from_argv(VexArena *arena, i32 argc, char **argv);
void *vex_slice_alloc_raw(VexArena *arena, bytes elemSize, bytes count);
void *vex_block_copy_raw(VexArena *arena, const void *srcPtr, bytes elemSize, bytes count);

#define VEX_SOA_MAGIC      0x534F413156455800ULL
#define VEX_SOA_HANDLE_TAG 0x8000000000000000ULL

/**
 * Column descriptor inside a contiguous recursive SoA allocation.
 *
 * u32 ownerColBase - column base index of owning struct (0 for root element)
 * u32 fieldOffset  - byte offset matching Substrate_computeClassLayout
 * u32 stride       - leaf byte stride (1..16), or 0 for nested sealed-class column
 * u32 childColBase - child ownerColBase when stride == 0
 * u64 byteOffset   - byte offset from slab base to contiguous column data
 */
typedef struct VexSoaColDesc {
    u32 ownerColBase;
    u32 fieldOffset;
    u32 stride;
    u32 childColBase;
    u64 byteOffset;
} VexSoaColDesc;

/**
 * Header at offset 0 of a contiguous recursive SoA slab.
 *
 * u64 magic      - VEX_SOA_MAGIC identifying a recursive SoA slab
 * u64 count      - logical element count N
 * u64 colCount   - number of VexSoaColDesc entries immediately following
 * u64 totalBytes - total slab allocation size in bytes
 */
typedef struct VexSoaHeader {
    u64 magic;
    u64 count;
    u64 colCount;
    u64 totalBytes;
} VexSoaHeader;

static inline bool vex_soa_is_slab(const void *ptr)
{
    if (!ptr) {
        return false;
    }
    const VexSoaHeader *hdr = (const VexSoaHeader *) ptr;
    return (*hdr).magic == VEX_SOA_MAGIC;
}

static inline bool vex_soa_is_handle(u64 id)
{
    return (id & VEX_SOA_HANDLE_TAG) != 0u &&
           (id & VEX_MEMORY_SUGAR_MASK) != VEX_MEMORY_SUGAR_VALUE;
}

static inline u64 vex_soa_make_handle_id(u32 colBase, u64 elemIndex)
{
    return VEX_SOA_HANDLE_TAG |
           (((u64) (colBase & 0x7FFFu)) << 48) |
           (elemIndex & 0x0000FFFFFFFFFFFFULL);
}

static inline u32 vex_soa_handle_col_base(u64 id)
{
    return (u32) ((id >> 48) & 0x7FFFu);
}

static inline u64 vex_soa_handle_index(u64 id)
{
    return id & 0x0000FFFFFFFFFFFFULL;
}

void *vex_soa_alloc(VexArena *arena, bytes count, const char *schema);
const VexSoaColDesc *vex_soa_find_col(const void *slab, u32 ownerColBase, u32 fieldOffset);
void *vex_soa_col_ptr(void *slab, const VexSoaColDesc *col, u64 elemIndex);
void vex_soa_copy_from_handle(void *dstSlab, u32 dstColBase, u64 dstIdx, u64 srcId, const void *srcPtr);

VexSlice_utf8 vex_os_file_separator(void);
VexSlice_utf8 vex_os_path_separator(void);
string vex_os_line_separator(void);

fn vex_console_flush(void);
fn vex_console_print_strings(VexSlice_string args);
string vex_console_read_line(VexArena *arena);
i32 vex_console_read_char(void);
bool vex_console_is_tty(void);
fn vex_console_clear(void);
fn vex_console_warn_prefix(const char *file, u32 line);
fn vex_console_color_begin_color(VexColor c);
fn vex_console_color_begin_rgba8(u32 hex);
fn vex_console_color_end(void);
#define vex_console_color_begin(c) _Generic((c), \
    VexColor: vex_console_color_begin_color, \
    default: vex_console_color_begin_rgba8 \
)(c)

string vex_sys_os_name(void);
string vex_sys_arch(void);
u32 vex_sys_cpu_count(void);
bytes vex_sys_page_size(void);
i64 vex_sys_pid(void);
string vex_sys_env(string name);
i64 vex_sys_time_millis(void);
i64 vex_sys_time_nanos(void);

static inline u64 vex_hash_mix64(u64 x)
{
    u64 z = x + 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30u)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27u)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31u);
}

static inline bool vex_probable_roll(u64 *seed, u32 weight, u32 total)
{
    if (total == 0u || weight == 0u) {
        return false;
    }
    if (weight >= total) {
        return true;
    }
    u64 x = *seed;
    if (x == 0u) {
        x = vex_hash_mix64((u64) (uintptr_t) seed ^ (u64) vex_sys_time_nanos());
        if (x == 0u) {
            x = 0x9E3779B97F4A7C15ULL;
        }
    }
    x = x ^ (x << 13u);
    x = x ^ (x >> 7u);
    x = x ^ (x << 17u);
    *seed = x;
    return ((x & 0x7FFFFFFFFFFFFFFFULL) % (u64) total) < (u64) weight;
}

static inline u64 vex_hash_str(string s)
{
    u64 h = 14695981039346656037ULL;
    if (!s.ptr) {
        return h;
    }
    for (bytes i = 0u; i < s.len; i = i + 1u) {
        h = h ^ (u64) (u8) s.ptr[i];
        h = h * 1099511628211ULL;
    }
    return h;
}

static inline fn vex_require_not_null(bool isNull, string msg, const char *file, u32 line)
{
    if (isNull) {
        const char *cmsg = (msg.ptr && msg.len > 0u) ? vex_str_cstr(vex_ctx_temp(), msg) : nullptr;
        vex_trap_emit_msg(VEX_TRAP_NULL_FAULT_NULL_REFERENCE_PASSED_OBJECT_REQUIRENOTNULL, file, (u32)(line), cmsg, nullptr, nullptr);
    }
}

static inline bytes vex_checked_alloc_len(i64 n, const char *file, u32 line)
{
    if (n < 0) {
        vex_trap_emit(VEX_TRAP_INDEX_FAULT_NEGATIVE_BLOCK_ALLOCATION_LENGTH, file, (u32)(line), nullptr, nullptr);
    }
    return (bytes) n;
}

static inline string vex_utf8_to_string(VexArena *arena, VexSlice_utf8 s)
{
    if (!s.ptr || s.len == 0u) {
        return VEX_STR_EMPTY;
    }
    if (s.len == SIZE_MAX) {
        vex_trap_emit(VEX_TRAP_ALLOC_OVERFLOW_UTF8_STRING_LENGTH_OVERFLOW, "vex_runtime.h", (u32)((u32) __LINE__), nullptr, nullptr);
    }
    VexString owned = vex_str_buf_alloc(arena, s.len);
    if (!owned.ptr) {
        return VEX_STR_EMPTY;
    }
    utf8 *buf = (utf8*) (uintptr_t) owned.ptr;
    memcpy(buf, s.ptr, s.len);
    buf[s.len] = '\0';
    return vex_str_from_parts((const char*) buf, s.len);
}

static inline VexSlice_utf8 vex_utf8_from_string(VexArena *arena, string s)
{
    bytes len = vex_str_len(s);
    if (len == 0u) {
        return (VexSlice_utf8){ nullptr, 0u };
    }
    utf8 *buf = (utf8*) vex_slice_alloc_raw(arena, 1u, len);
    memcpy(buf, s.ptr, len);
    return (VexSlice_utf8){ buf, len };
}

#define VEX_SLICE_COPY_HELPER(ElemType, SliceName) \
    static inline SliceName SliceName##_copy(VexArena *arena, SliceName s) \
    { \
        if (!s.ptr || s.len == 0u) { \
            return (SliceName){ nullptr, 0u }; \
        } \
        return (SliceName){ (ElemType*) vex_block_copy_raw(arena, s.ptr, sizeof(ElemType), s.len), s.len }; \
    } \
    static inline SliceName SliceName##_filter(VexArena *arena, SliceName s, bool (*pred)(ElemType)) \
    { \
        if (!s.ptr || s.len == 0u || !pred) { \
            return (SliceName){ nullptr, 0u }; \
        } \
        bytes matched = 0u; \
        for (bytes i = 0u; i < s.len; i++) { \
            if (pred(s.ptr[i])) { \
                matched = matched + 1u; \
            } \
        } \
        if (matched == 0u) { \
            return (SliceName){ nullptr, 0u }; \
        } \
        ElemType *out = (ElemType*) vex_slice_alloc_raw(arena, sizeof(ElemType), matched); \
        bytes pos = 0u; \
        for (bytes i = 0u; i < s.len; i++) { \
            if (pred(s.ptr[i])) { \
                out[pos] = s.ptr[i]; \
                pos = pos + 1u; \
            } \
        } \
        return (SliceName){ out, matched }; \
    } \
    static inline fn SliceName##_forEach(SliceName s, fn (*act)(ElemType)) \
    { \
        if (!s.ptr || !act) { \
            return; \
        } \
        for (bytes i = 0u; i < s.len; i++) { \
            act(s.ptr[i]); \
        } \
    } \
    static inline bool SliceName##_any(SliceName s, bool (*pred)(ElemType)) \
    { \
        if (!s.ptr || !pred) { \
            return false; \
        } \
        for (bytes i = 0u; i < s.len; i++) { \
            if (pred(s.ptr[i])) { \
                return true; \
            } \
        } \
        return false; \
    } \
    static inline bool SliceName##_all(SliceName s, bool (*pred)(ElemType)) \
    { \
        if (!s.ptr || !pred) { \
            return true; \
        } \
        for (bytes i = 0u; i < s.len; i++) { \
            if (!pred(s.ptr[i])) { \
                return false; \
            } \
        } \
        return true; \
    } \
    static inline bytes SliceName##_count(SliceName s, bool (*pred)(ElemType)) \
    { \
        if (!s.ptr || !pred) { \
            return 0u; \
        } \
        bytes matched = 0u; \
        for (bytes i = 0u; i < s.len; i++) { \
            if (pred(s.ptr[i])) { \
                matched = matched + 1u; \
            } \
        } \
        return matched; \
    }

VEX_SLICE_COPY_HELPER(i8, VexSlice_i8)
VEX_SLICE_COPY_HELPER(i16, VexSlice_i16)
VEX_SLICE_COPY_HELPER(i32, VexSlice_i32)
VEX_SLICE_COPY_HELPER(i64, VexSlice_i64)
VEX_SLICE_COPY_HELPER(u8, VexSlice_u8)
VEX_SLICE_COPY_HELPER(u16, VexSlice_u16)
VEX_SLICE_COPY_HELPER(u32, VexSlice_u32)
VEX_SLICE_COPY_HELPER(u64, VexSlice_u64)
VEX_SLICE_COPY_HELPER(bytes, VexSlice_bytes)
VEX_SLICE_COPY_HELPER(f32, VexSlice_f32)
VEX_SLICE_COPY_HELPER(f64, VexSlice_f64)
VEX_SLICE_COPY_HELPER(bool, VexSlice_bool)
VEX_SLICE_COPY_HELPER(utf8, VexSlice_utf8)
VEX_SLICE_COPY_HELPER(string, VexSlice_string)
VEX_SLICE_COPY_HELPER(rgba8, VexSlice_rgba8)
VEX_SLICE_COPY_HELPER(bit1, VexSlice_bit1)
VEX_SLICE_COPY_HELPER(bit2, VexSlice_bit2)
VEX_SLICE_COPY_HELPER(bit4, VexSlice_bit4)
VEX_SLICE_COPY_HELPER(bit8, VexSlice_bit8)
VEX_SLICE_COPY_HELPER(bit16, VexSlice_bit16)
VEX_SLICE_COPY_HELPER(bit32, VexSlice_bit32)
VEX_SLICE_COPY_HELPER(bit64, VexSlice_bit64)
VEX_SLICE_COPY_HELPER(fix64, VexSlice_fix64)
VEX_SLICE_COPY_HELPER(fix128, VexSlice_fix128)
VEX_SLICE_COPY_HELPER(vec2q, VexSlice_vec2q)
VEX_SLICE_COPY_HELPER(vec3q, VexSlice_vec3q)
VEX_SLICE_COPY_HELPER(vec4q, VexSlice_vec4q)
VEX_SLICE_COPY_HELPER(VexColor, VexSlice_color)

static inline fix64 vex_fix64_from_i64(i64 v)
{
    return (fix64)((u64) v << 32u);
}

static inline fix64 vex_fix64_from_f64(f64 v)
{
    f64 scaled = v * 4294967296.0;
    return (fix64)(scaled >= 0.0 ? (scaled + 0.5) : (scaled - 0.5));
}

static inline f32 vex_fix64_to_f32(fix64 v)
{
    return (f32)((f64) v * (1.0 / 4294967296.0));
}

static inline f64 vex_fix64_to_f64(fix64 v)
{
    return (f64) v * (1.0 / 4294967296.0);
}

static inline i32 vex_fix64_to_i32(fix64 v)
{
    return (i32)(v >> 32);
}

static inline i64 vex_fix64_to_i64(fix64 v)
{
    return (i64)(v >> 32);
}

static inline fix64 vex_fix64_mul(fix64 a, fix64 b)
{
    return (fix64)(((i128) a * (i128) b) >> 32);
}

static inline fix64 vex_fix64_div(fix64 a, fix64 b, const char *file, u32 line)
{
    if (b == 0) {
        fprintf(stderr, "[vex] %s:%u: fix64 division by zero\n", file ? file : "?", line);
        abort();
    }
    return (fix64)(((i128) a << 32) / (i128) b);
}

static inline vec2q vex_vec2q_mul(vec2q a, vec2q b)
{
    return (vec2q){ vex_fix64_mul(a.x, b.x), vex_fix64_mul(a.y, b.y) };
}

static inline vec3q vex_vec3q_mul(vec3q a, vec3q b)
{
    return (vec3q){ vex_fix64_mul(a.x, b.x), vex_fix64_mul(a.y, b.y), vex_fix64_mul(a.z, b.z) };
}

static inline vec4q vex_vec4q_mul(vec4q a, vec4q b)
{
    return (vec4q){ vex_fix64_mul(a.x, b.x), vex_fix64_mul(a.y, b.y), vex_fix64_mul(a.z, b.z), vex_fix64_mul(a.w, b.w) };
}

static inline vec2q vex_vec2q_scale(vec2q a, fix64 s)
{
    return (vec2q){ vex_fix64_mul(a.x, s), vex_fix64_mul(a.y, s) };
}

static inline vec3q vex_vec3q_scale(vec3q a, fix64 s)
{
    return (vec3q){ vex_fix64_mul(a.x, s), vex_fix64_mul(a.y, s), vex_fix64_mul(a.z, s) };
}

static inline vec4q vex_vec4q_scale(vec4q a, fix64 s)
{
    return (vec4q){ vex_fix64_mul(a.x, s), vex_fix64_mul(a.y, s), vex_fix64_mul(a.z, s), vex_fix64_mul(a.w, s) };
}

static inline vec2f vex_vec2q_to_vec2f(vec2q v)
{
    return (vec2f){ vex_fix64_to_f32(v.x), vex_fix64_to_f32(v.y) };
}

static inline vec3f vex_vec3q_to_vec3f(vec3q v)
{
    return (vec3f){ vex_fix64_to_f32(v.x), vex_fix64_to_f32(v.y), vex_fix64_to_f32(v.z) };
}

static inline vec4f vex_vec4q_to_vec4f(vec4q v)
{
    return (vec4f){ vex_fix64_to_f32(v.x), vex_fix64_to_f32(v.y), vex_fix64_to_f32(v.z), vex_fix64_to_f32(v.w) };
}

static inline vec2d vex_vec2q_to_vec2d(vec2q v)
{
    return (vec2d){ vex_fix64_to_f64(v.x), vex_fix64_to_f64(v.y) };
}

static inline vec3d vex_vec3q_to_vec3d(vec3q v)
{
    return (vec3d){ vex_fix64_to_f64(v.x), vex_fix64_to_f64(v.y), vex_fix64_to_f64(v.z) };
}

static inline vec4d vex_vec4q_to_vec4d(vec4q v)
{
    return (vec4d){ vex_fix64_to_f64(v.x), vex_fix64_to_f64(v.y), vex_fix64_to_f64(v.z), vex_fix64_to_f64(v.w) };
}

static inline vec2q vex_vec2q_from_vec2f(vec2f v)
{
    return (vec2q){ vex_fix64_from_f64((f64) v.x), vex_fix64_from_f64((f64) v.y) };
}

static inline vec3q vex_vec3q_from_vec3f(vec3f v)
{
    return (vec3q){ vex_fix64_from_f64((f64) v.x), vex_fix64_from_f64((f64) v.y), vex_fix64_from_f64((f64) v.z) };
}

static inline vec4q vex_vec4q_from_vec4f(vec4f v)
{
    return (vec4q){ vex_fix64_from_f64((f64) v.x), vex_fix64_from_f64((f64) v.y), vex_fix64_from_f64((f64) v.z), vex_fix64_from_f64((f64) v.w) };
}

static inline vec2q vex_vec2q_from_vec2d(vec2d v)
{
    return (vec2q){ vex_fix64_from_f64(v.x), vex_fix64_from_f64(v.y) };
}

static inline vec3q vex_vec3q_from_vec3d(vec3d v)
{
    return (vec3q){ vex_fix64_from_f64(v.x), vex_fix64_from_f64(v.y), vex_fix64_from_f64(v.z) };
}

static inline vec4q vex_vec4q_from_vec4d(vec4d v)
{
    return (vec4q){ vex_fix64_from_f64(v.x), vex_fix64_from_f64(v.y), vex_fix64_from_f64(v.z), vex_fix64_from_f64(v.w) };
}

static inline vec2f vex_vec2q_rebase_f32(vec2q pos, vec2q origin)
{
    vec2q d = pos - origin;
    return (vec2f){ (f32) ((f64) d.x * (1.0 / 4294967296.0)), (f32) ((f64) d.y * (1.0 / 4294967296.0)) };
}

static inline vec3f vex_vec3q_rebase_f32(vec3q pos, vec3q origin)
{
    vec3q d = pos - origin;
    return (vec3f){ (f32) ((f64) d.x * (1.0 / 4294967296.0)), (f32) ((f64) d.y * (1.0 / 4294967296.0)), (f32) ((f64) d.z * (1.0 / 4294967296.0)) };
}

static inline vec4f vex_vec4q_rebase_f32(vec4q pos, vec4q origin)
{
    vec4q d = pos - origin;
    return (vec4f){ (f32) ((f64) d.x * (1.0 / 4294967296.0)), (f32) ((f64) d.y * (1.0 / 4294967296.0)), (f32) ((f64) d.z * (1.0 / 4294967296.0)), (f32) ((f64) d.w * (1.0 / 4294967296.0)) };
}

static inline fix128 vex_fix128_from_i64(i64 v)
{
    return (fix128)((u128)(i128) v << 64u);
}

static inline fix128 vex_fix128_from_f64(f64 v)
{
    i64 whole = (i64) v;
    f64 frac = v - (f64) whole;
    if (frac < 0.0) {
        whole = whole - 1;
        frac = frac + 1.0;
    }
    u64 fracBits = (u64)(frac * 18446744073709551616.0);
    return (fix128)(((u128)(u64) whole << 64u) | (u128) fracBits);
}

static inline f64 vex_fix128_to_f64(fix128 v)
{
    i64 whole = (i64)(v >> 64);
    u64 fracBits = (u64) v;
    return (f64) whole + ((f64) fracBits * (1.0 / 18446744073709551616.0));
}

static inline f32 vex_fix128_to_f32(fix128 v)
{
    return (f32) vex_fix128_to_f64(v);
}

static inline i64 vex_fix128_to_i64(fix128 v)
{
    return (i64)(v >> 64);
}

static inline i32 vex_fix128_to_i32(fix128 v)
{
    return (i32)(v >> 64);
}

static inline fix128 vex_fix128_mul(fix128 a, fix128 b)
{
    return vex_fix128_from_f64(vex_fix128_to_f64(a) * vex_fix128_to_f64(b));
}

static inline fix128 vex_fix128_div(fix128 a, fix128 b, const char *file, u32 line)
{
    if (b == 0) {
        fprintf(stderr, "[vex] %s:%u: fix128 division by zero\n", file ? file : "?", line);
        abort();
    }
    return vex_fix128_from_f64(vex_fix128_to_f64(a) / vex_fix128_to_f64(b));
}

static inline fn vex_varutf8_copy(u8 *dst, u16 *outLen, u32 cap, string src, const char *file, u32 line)
{
    bytes slen = vex_str_len(src);
    if (slen > (bytes) cap) {
        fprintf(stderr, "[vex] %s:%u: varutf8(%u) capacity exceeded (got %zu bytes)\n",
                file ? file : "?", line, cap, slen);
        abort();
    }
    if (slen > 0u) {
        memcpy(dst, src.ptr, slen);
    }
    dst[slen] = 0u;
    *outLen = (u16) slen;
}

static inline fn vex_varutf16_copy(u16 *dst, u16 *outLen, u32 cap, string src, const char *file, u32 line)
{
    bytes slen = vex_str_len(src);
    bytes i = 0u;
    u32 out = 0u;
    while (i < slen) {
        u8 b0 = (u8) src.ptr[i];
        u32 cp = 0u;
        if (b0 < 0x80u) {
            cp = b0;
            i = i + 1u;
        } else if ((b0 & 0xE0u) == 0xC0u && i + 1u < slen) {
            cp = ((u32)(b0 & 0x1Fu) << 6u) | (u32)((u8) src.ptr[i + 1u] & 0x3Fu);
            i = i + 2u;
        } else if ((b0 & 0xF0u) == 0xE0u && i + 2u < slen) {
            cp = ((u32)(b0 & 0x0Fu) << 12u) | ((u32)((u8) src.ptr[i + 1u] & 0x3Fu) << 6u) |
                 (u32)((u8) src.ptr[i + 2u] & 0x3Fu);
            i = i + 3u;
        } else if ((b0 & 0xF8u) == 0xF0u && i + 3u < slen) {
            cp = ((u32)(b0 & 0x07u) << 18u) | ((u32)((u8) src.ptr[i + 1u] & 0x3Fu) << 12u) |
                 ((u32)((u8) src.ptr[i + 2u] & 0x3Fu) << 6u) | (u32)((u8) src.ptr[i + 3u] & 0x3Fu);
            i = i + 4u;
        } else {
            cp = 0xFFFDu;
            i = i + 1u;
        }
        if (cp <= 0xFFFFu) {
            if (out >= cap) {
                fprintf(stderr, "[vex] %s:%u: varutf16(%u) capacity exceeded\n", file ? file : "?", line, cap);
                abort();
            }
            dst[out] = (u16) cp;
            out = out + 1u;
        } else {
            if (out + 2u > cap) {
                fprintf(stderr, "[vex] %s:%u: varutf16(%u) capacity exceeded\n", file ? file : "?", line, cap);
                abort();
            }
            u32 adj = cp - 0x10000u;
            dst[out] = (u16)(0xD800u | (adj >> 10u));
            dst[out + 1u] = (u16)(0xDC00u | (adj & 0x3FFu));
            out = out + 2u;
        }
    }
    dst[out] = 0u;
    *outLen = (u16) out;
}

static inline string vex_varutf16_to_string(VexArena *arena, const u16 *src, u16 len)
{
    if (!src || len == 0u) {
        return VEX_STR_EMPTY;
    }
    bytes maxBytes = (bytes) len * 3u + 1u;
    u8 *buf = (u8*) vex_slice_alloc_raw(arena, 1u, maxBytes);
    bytes pos = 0u;
    for (u16 i = 0u; i < len; i++) {
        u32 cp = src[i];
        if (cp >= 0xD800u && cp <= 0xDBFFu && (u16)(i + 1u) < len) {
            u32 lo = src[i + 1u];
            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                cp = 0x10000u + (((cp - 0xD800u) << 10u) | (lo - 0xDC00u));
                i = (u16)(i + 1u);
            }
        }
        if (cp < 0x80u) {
            buf[pos] = (u8) cp;
            pos = pos + 1u;
        } else if (cp < 0x800u) {
            buf[pos] = (u8)(0xC0u | (cp >> 6u));
            buf[pos + 1u] = (u8)(0x80u | (cp & 0x3Fu));
            pos = pos + 2u;
        } else if (cp < 0x10000u) {
            buf[pos] = (u8)(0xE0u | (cp >> 12u));
            buf[pos + 1u] = (u8)(0x80u | ((cp >> 6u) & 0x3Fu));
            buf[pos + 2u] = (u8)(0x80u | (cp & 0x3Fu));
            pos = pos + 3u;
        } else {
            buf[pos] = (u8)(0xF0u | (cp >> 18u));
            buf[pos + 1u] = (u8)(0x80u | ((cp >> 12u) & 0x3Fu));
            buf[pos + 2u] = (u8)(0x80u | ((cp >> 6u) & 0x3Fu));
            buf[pos + 3u] = (u8)(0x80u | (cp & 0x3Fu));
            pos = pos + 4u;
        }
    }
    buf[pos] = 0u;
    return vex_str_from_parts((const char*) buf, pos);
}

static inline VexSlice_utf8 vex_str_view_slice(string s, i64 start, i64 end, const char *file, u32 line)
{
    bytes slen = vex_str_len(s);
    if (start < 0 || end < start || (bytes) end > slen) {
        fprintf(stderr, "[vex] %s:%u: utf8[] substring view [%lld, %lld] out of bounds (len=%zu)\n",
                file ? file : "?", line, (long long) start, (long long) end, slen);
        abort();
    }
    return (VexSlice_utf8){ (utf8*)(s.ptr + start), (bytes)(end - start) };
}

static inline VexSlice_utf8 vex_varutf8_view_slice(const u8 *data, u16 len, i64 start, i64 end, const char *file, u32 line)
{
    if (start < 0 || end < start || (u64) end > (u64) len) {
        fprintf(stderr, "[vex] %s:%u: varutf8 substring view [%lld, %lld] out of bounds (len=%u)\n",
                file ? file : "?", line, (long long) start, (long long) end, (u32) len);
        abort();
    }
    return (VexSlice_utf8){ (utf8*)(data + start), (bytes)(end - start) };
}
VEX_SLICE_COPY_HELPER(VexAny, VexSlice_any)

VexColor vex_color_from_rgba8(u32 hex);
u32 vex_rgba8_from_color(VexColor c);
fn vex_print_color_stream(FILE *out, VexColor c);
string vex_string_parse_color(VexArena *arena, VexColor c);

static inline const VexClass *VexClass_of(VexAny val)
{
    return val.cls;
}

static inline string VexClass_name(const VexClass *cls)
{
    return cls ? (*cls).name : VEX_STR_EMPTY;
}

static inline VexSlice_Field VexClass_fields(const VexClass *cls)
{
    VexSlice_Field out;
    if (!cls || !(*cls).fields || (*cls).fieldCount == 0u) {
        out.ptr = nullptr;
        out.len = 0u;
        return out;
    }
    out.ptr = (const VexField**) (uintptr_t) (*cls).fields;
    out.len = (*cls).fieldCount;
    return out;
}

static inline VexSlice_string VexClass_functions(const VexClass *cls)
{
    VexSlice_string out;
    if (!cls || !(*cls).functions || (*cls).functionCount == 0u) {
        out.ptr = nullptr;
        out.len = 0u;
        return out;
    }
    out.ptr = (string*) (uintptr_t) (*cls).functions;
    out.len = (*cls).functionCount;
    return out;
}

static inline VexSlice_string VexClass_interfaces(const VexClass *cls)
{
    VexSlice_string out;
    if (!cls || !(*cls).interfaces || (*cls).interfaceCount == 0u) {
        out.ptr = nullptr;
        out.len = 0u;
        return out;
    }
    out.ptr = (string*) (uintptr_t) (*cls).interfaces;
    out.len = (*cls).interfaceCount;
    return out;
}

static inline string VexField_name(const VexField *f)
{
    return f ? (*f).name : VEX_STR_EMPTY;
}

static inline const VexType *VexField_type(const VexField *f)
{
    return f ? (*f).type : nullptr;
}

static inline bytes VexField_offset(const VexField *f)
{
    return f ? (*f).offset : 0u;
}

static inline bool VexField_isFinal(const VexField *f)
{
    return f ? (*f).isFinal : false;
}

static inline VexAny vex_any_naked(void *ptr)
{
    VexAny a;
    a.cls = nullptr;
    a.ptr = ptr;
    a.id = 0u;
    return a;
}

static inline VexAny vex_any_box(const VexClass *cls, u64 id, void *ptr)
{
    VexAny a;
    a.cls = cls;
    a.ptr = ptr;
    a.id = id;
    return a;
}

static inline VexRange VexRange_of(i64 min, i64 max)
{
    VexRange r;
    r.min = min;
    r.max = max;
    return r;
}

static inline bool vex_align_up_checked(bytes n, bytes align, bytes *out)
{
    if (!out || align == 0u || (align & (align - 1u)) != 0u || n > SIZE_MAX - (align - 1u)) {
        return false;
    }
    *out = (n + (align - 1u)) & ~(align - 1u);
    return true;
}

static inline bytes vex_align_up(bytes n, bytes align)
{
    return (n + (align - 1u)) & ~(align - 1u);
}

static inline f64 vex_pow_f64(f64 base, f64 exp)
{
    return pow(base, exp);
}

static inline f32 vex_checked_f32(f32 v, const char *file, u32 line)
{
    if (isnan(v)) {
        vex_trap_emit(VEX_TRAP_FLOAT_NAN_FAULT_FLOATING_POINT_OPERATION_PRODUCED_NAN, file, (u32)(line), nullptr, nullptr);
    }
    return v;
}

static inline f64 vex_checked_f64(f64 v, const char *file, u32 line)
{
    if (isnan(v)) {
        vex_trap_emit(VEX_TRAP_FLOAT_NAN_FAULT_FLOATING_POINT_OPERATION_PRODUCED_NAN, file, (u32)(line), nullptr, nullptr);
    }
    return v;
}

static inline f64 vex_checked_pow_f64(f64 base, f64 exp, const char *file, u32 line)
{
    f64 out = pow(base, exp);
    if (isnan(out)) {
        vex_trap_emit(VEX_TRAP_FLOAT_NAN_FAULT_EXPONENTIATION_PRODUCED_NAN, file, (u32)(line), nullptr, nullptr);
    }
    return out;
}

static inline u64 vex_handle_id_from_ptr(const void *ptr)
{
    if (!ptr || ptr == VEX_FREED_SENTINEL) {
        return 0u;
    }
    const VexMemoryHeader *hdr = (const VexMemoryHeader*) ((const u8*) ptr - VEX_MEMORY_HEADER_SIZE);
    return (*hdr).typeId;
}

void vex_checked_handle_live(u64 id, const void *ptr, const char *file, u32 line);
void vex_checked_handle_field(u64 id, const void *ptr, u64 offset, u64 size, const char *file, u32 line);
bool vex_handle_truthy(u64 id, const void *ptr, const char *file, u32 line);
u64  vex_unbox_handle(VexAny val, const VexClass *expected, const char *file, u32 line);

static inline void vex_checked_handle(u64 id, const void *ptr, const char *file, u32 line)
{
    vex_checked_handle_live(id, ptr, file, line);
}

static inline bytes vex_checked_idx(i64 idx, bytes len, const char *file, u32 line)
{
    if (idx < 0 || (bytes) idx >= len) {
        vex_trap_emit(VEX_TRAP_BOUNDS_FAULT_INDEX_OUT_BOUNDS, file, (u32)(line), nullptr, nullptr);
    }
    return (bytes) idx;
}

static inline bytes vex_checked_slice_len(i64 start, i64 end, bytes len, const char *file, u32 line)
{
    if (start < 0 || end < start || (bytes) end > len) {
        vex_trap_emit(VEX_TRAP_SLICE_BOUNDS_SLICE_RANGE_OUT_BOUNDS, file, (u32)(line), nullptr, nullptr);
    }
    return (bytes) (end - start);
}

static inline u64 vex_bit_window(u64 val, i64 start, i64 end, u32 width, const char *file, u32 line)
{
    if (start < 0 || end < start || end > (i64) width) {
        vex_trap_emit(VEX_TRAP_BOUNDS_FAULT_INDEX_OUT_BOUNDS, file, (u32)(line), nullptr, nullptr);
    }
    return vex_bit_window_unchecked(val, start, end);
}

static inline i64 vex_checked_div_i64(i64 a, i64 b, const char *file, u32 line)
{
    if (b == 0) {
        vex_trap_emit(VEX_TRAP_DIV_ZERO_INTEGER_DIVISION_ZERO, file, (u32)(line), nullptr, nullptr);
    }
    if (a == INT64_MIN && b == -1) {
        vex_trap_emit(VEX_TRAP_INT_OVERFLOW_SIGNED_DIVISION_OVERFLOW_INT64_MIN, file, (u32)(line), nullptr, nullptr);
    }
    return a / b;
}

static inline i64 vex_checked_mod_i64(i64 a, i64 b, const char *file, u32 line)
{
    if (b == 0) {
        vex_trap_emit(VEX_TRAP_DIV_ZERO_INTEGER_MODULO_ZERO, file, (u32)(line), nullptr, nullptr);
    }
    if (a == INT64_MIN && b == -1) {
        return 0;
    }
    return a % b;
}

static inline u64 vex_checked_div_u64(u64 a, u64 b, const char *file, u32 line)
{
    if (b == 0u) {
        vex_trap_emit(VEX_TRAP_DIV_ZERO_UNSIGNED_DIVISION_ZERO, file, (u32)(line), nullptr, nullptr);
    }
    return a / b;
}

static inline u64 vex_checked_mod_u64(u64 a, u64 b, const char *file, u32 line)
{
    if (b == 0u) {
        vex_trap_emit(VEX_TRAP_DIV_ZERO_UNSIGNED_MODULO_ZERO, file, (u32)(line), nullptr, nullptr);
    }
    return a % b;
}

static inline f32 vex_div_f32(f32 a, f32 b, const char *file, u32 line)
{
#ifdef VEX_DEBUG
    if (b == 0.0f) {
        vex_trap_emit(VEX_TRAP_DIV_ZERO_F32_DIVISION_ZERO, file, (u32)(line), nullptr, nullptr);
    }
    f32 out = a / b;
    if (isnan(out)) {
        vex_trap_emit(VEX_TRAP_FLOAT_NAN_FAULT_F32_DIVISION_PRODUCED_NAN, file, (u32)(line), nullptr, nullptr);
    }
    return out;
#else
    (void) file;
    (void) line;
    return a / b;
#endif
}

static inline f64 vex_div_f64(f64 a, f64 b, const char *file, u32 line)
{
#ifdef VEX_DEBUG
    if (b == 0.0) {
        vex_trap_emit(VEX_TRAP_DIV_ZERO_F64_DIVISION_ZERO, file, (u32)(line), nullptr, nullptr);
    }
    f64 out = a / b;
    if (isnan(out)) {
        vex_trap_emit(VEX_TRAP_FLOAT_NAN_FAULT_F64_DIVISION_PRODUCED_NAN, file, (u32)(line), nullptr, nullptr);
    }
    return out;
#else
    (void) file;
    (void) line;
    return a / b;
#endif
}

static inline f64 vex_checked_div_f64(f64 a, f64 b, const char *file, u32 line)
{
    if (b == 0.0) {
        vex_trap_emit(VEX_TRAP_DIV_ZERO_F64_DIVISION_ZERO, file, (u32)(line), nullptr, nullptr);
    }
    return a / b;
}

static inline f32 vex_math_invsqrt_f32(f32 x)
{
    return (x <= 0.0f) ? 0.0f : (1.0f / sqrtf(x));
}

static inline f64 vex_math_invsqrt_f64(f64 x)
{
    return (x <= 0.0) ? 0.0 : (1.0 / sqrt(x));
}

static inline f32 vex_math_min_f32(f32 a, f32 b)
{
    return (a < b) ? a : b;
}

static inline f64 vex_math_min_f64(f64 a, f64 b)
{
    return (a < b) ? a : b;
}

static inline f32 vex_math_max_f32(f32 a, f32 b)
{
    return (a > b) ? a : b;
}

static inline f64 vex_math_max_f64(f64 a, f64 b)
{
    return (a > b) ? a : b;
}

static inline f32 vex_math_clamp_f32(f32 v, f32 lo, f32 hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static inline f64 vex_math_clamp_f64(f64 v, f64 lo, f64 hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static inline f32 vex_math_lerp_f32(f32 a, f32 b, f32 t)
{
    return a + (t * (b - a));
}

static inline f64 vex_math_lerp_f64(f64 a, f64 b, f64 t)
{
    return a + (t * (b - a));
}

static inline f32 vex_math_sign_f32(f32 v)
{
    return (v < 0.0f) ? -1.0f : ((v > 0.0f) ? 1.0f : 0.0f);
}

static inline f64 vex_math_sign_f64(f64 v)
{
    return (v < 0.0) ? -1.0 : ((v > 0.0) ? 1.0 : 0.0);
}

static inline f32 vex_math_smoothstep_f32(f32 edge0, f32 edge1, f32 x)
{
    f32 t = vex_math_clamp_f32((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - (2.0f * t));
}

static inline f64 vex_math_smoothstep_f64(f64 edge0, f64 edge1, f64 x)
{
    f64 t = vex_math_clamp_f64((x - edge0) / (edge1 - edge0), 0.0, 1.0);
    return t * t * (3.0 - (2.0 * t));
}

static inline f32 vex_math_torad_f32(f32 deg)
{
    return deg * 0.017453292519943295f;
}

static inline f64 vex_math_torad_f64(f64 deg)
{
    return deg * 0.01745329251994329577;
}

static inline f32 vex_math_todeg_f32(f32 rad)
{
    return rad * 57.29577951308232f;
}

static inline f64 vex_math_todeg_f64(f64 rad)
{
    return rad * 57.2957795130823208768;
}

static inline i32 vex_math_roundi_f32(f32 v)
{
    return (i32) lroundf(v);
}

static inline i64 vex_math_roundl_f64(f64 v)
{
    return (i64) llround(v);
}

static inline i64 vex_checked_shl_i64(i64 a, i64 b, u32 width, const char *file, u32 line)
{
    if (b < 0 || (u64) b >= (u64) width) {
        vex_trap_emit(VEX_TRAP_SHIFT_FAULT_SIGNED_LEFT_SHIFT_COUNT_NEGATIVE, file, (u32)(line), nullptr, nullptr);
    }
    return (i64) ((u64) a << (u32) b);
}

static inline i64 vex_checked_shr_i64(i64 a, i64 b, u32 width, const char *file, u32 line)
{
    if (b < 0 || (u64) b >= (u64) width) {
        vex_trap_emit(VEX_TRAP_SHIFT_FAULT_SIGNED_RIGHT_SHIFT_COUNT_NEGATIVE, file, (u32)(line), nullptr, nullptr);
    }
    return a >> (u32) b;
}

static inline u64 vex_checked_shl_u64(u64 a, i64 b, u32 width, const char *file, u32 line)
{
    if (b < 0 || (u64) b >= (u64) width) {
        vex_trap_emit(VEX_TRAP_SHIFT_FAULT_UNSIGNED_LEFT_SHIFT_COUNT_NEGATIVE, file, (u32)(line), nullptr, nullptr);
    }
    return a << (u32) b;
}

static inline u64 vex_checked_shr_u64(u64 a, i64 b, u32 width, const char *file, u32 line)
{
    if (b < 0 || (u64) b >= (u64) width) {
        vex_trap_emit(VEX_TRAP_SHIFT_FAULT_UNSIGNED_RIGHT_SHIFT_COUNT_NEGATIVE, file, (u32)(line), nullptr, nullptr);
    }
    return a >> (u32) b;
}

static inline i32 vex_checked_f64_to_i32(f64 v, const char *file, u32 line)
{
    if (isnan(v) || isinf(v) || v < (f64) INT32_MIN || v > (f64) INT32_MAX) {
        vex_trap_emit(VEX_TRAP_FLOAT_CAST_FAULT_FLOAT_I32_CAST_NAN_INF, file, (u32)(line), nullptr, nullptr);
    }
    return (i32) v;
}

static inline i64 vex_checked_f64_to_i64(f64 v, const char *file, u32 line)
{
    if (isnan(v) || isinf(v) || v < -9223372036854775808.0 || v >= 9223372036854775808.0) {
        vex_trap_emit(VEX_TRAP_FLOAT_CAST_FAULT_FLOAT_I64_CAST_NAN_INF, file, (u32)(line), nullptr, nullptr);
    }
    return (i64) v;
}

static inline u32 vex_checked_f64_to_u32(f64 v, const char *file, u32 line)
{
    if (isnan(v) || isinf(v) || v < 0.0 || v > (f64) UINT32_MAX) {
        vex_trap_emit(VEX_TRAP_FLOAT_CAST_FAULT_FLOAT_U32_CAST_NAN_INF, file, (u32)(line), nullptr, nullptr);
    }
    return (u32) v;
}

static inline u64 vex_checked_f64_to_u64(f64 v, const char *file, u32 line)
{
    if (isnan(v) || isinf(v) || v < 0.0 || v >= 18446744073709551616.0) {
        vex_trap_emit(VEX_TRAP_FLOAT_CAST_FAULT_FLOAT_U64_CAST_NAN_INF, file, (u32)(line), nullptr, nullptr);
    }
    return (u64) v;
}

#define VEX_DBG_SHL(a, b, file, line) _Generic((a), \
    u8:    (u8) vex_checked_shl_u64((u64)(a), (i64)(b), 32u, file, line), \
    u16:   (u16) vex_checked_shl_u64((u64)(a), (i64)(b), 32u, file, line), \
    u32:   (u32) vex_checked_shl_u64((u64)(a), (i64)(b), 32u, file, line), \
    u64:   vex_checked_shl_u64((u64)(a), (i64)(b), 64u, file, line), \
    bytes: (bytes) vex_checked_shl_u64((u64)(a), (i64)(b), 64u, file, line), \
    i8:    (i32) vex_checked_shl_i64((i64)(a), (i64)(b), 32u, file, line), \
    i16:   (i32) vex_checked_shl_i64((i64)(a), (i64)(b), 32u, file, line), \
    i32:   (i32) vex_checked_shl_i64((i64)(a), (i64)(b), 32u, file, line), \
    default: vex_checked_shl_i64((i64)(a), (i64)(b), 64u, file, line))

#define VEX_DBG_SHR(a, b, file, line) _Generic((a), \
    u8:    (u8) vex_checked_shr_u64((u64)(a), (i64)(b), 32u, file, line), \
    u16:   (u16) vex_checked_shr_u64((u64)(a), (i64)(b), 32u, file, line), \
    u32:   (u32) vex_checked_shr_u64((u64)(a), (i64)(b), 32u, file, line), \
    u64:   vex_checked_shr_u64((u64)(a), (i64)(b), 64u, file, line), \
    bytes: (bytes) vex_checked_shr_u64((u64)(a), (i64)(b), 64u, file, line), \
    i8:    (i32) vex_checked_shr_i64((i64)(a), (i64)(b), 32u, file, line), \
    i16:   (i32) vex_checked_shr_i64((i64)(a), (i64)(b), 32u, file, line), \
    i32:   (i32) vex_checked_shr_i64((i64)(a), (i64)(b), 32u, file, line), \
    default: vex_checked_shr_i64((i64)(a), (i64)(b), 64u, file, line))

#define VEX_DBG_DIV(a, b, file, line) _Generic((a) + (b), \
    f32: vex_div_f32((f32)(a), (f32)(b), file, line), \
    f64: vex_div_f64((f64)(a), (f64)(b), file, line), \
    u8:  vex_checked_div_u64((u64)(a), (u64)(b), file, line), \
    u16: vex_checked_div_u64((u64)(a), (u64)(b), file, line), \
    u32: vex_checked_div_u64((u64)(a), (u64)(b), file, line), \
    u64: vex_checked_div_u64((u64)(a), (u64)(b), file, line), \
    bytes: vex_checked_div_u64((u64)(a), (u64)(b), file, line), \
    default: vex_checked_div_i64((i64)(a), (i64)(b), file, line))

#define VEX_DBG_MOD(a, b, file, line) _Generic((a) + (b), \
    u8:  vex_checked_mod_u64((u64)(a), (u64)(b), file, line), \
    u16: vex_checked_mod_u64((u64)(a), (u64)(b), file, line), \
    u32: vex_checked_mod_u64((u64)(a), (u64)(b), file, line), \
    u64: vex_checked_mod_u64((u64)(a), (u64)(b), file, line), \
    bytes: vex_checked_mod_u64((u64)(a), (u64)(b), file, line), \
    default: vex_checked_mod_i64((i64)(a), (i64)(b), file, line))

static inline i64 vex_checked_add_i64(i64 a, i64 b, const char *file, u32 line)
{
    i64 out = 0;
    if (__builtin_add_overflow(a, b, &out)) {
        vex_trap_emit(VEX_TRAP_INT_OVERFLOW_SIGNED_INTEGER_ADDITION_OVERFLOW, file, (u32)(line), nullptr, nullptr);
    }
    return out;
}

static inline i64 vex_checked_sub_i64(i64 a, i64 b, const char *file, u32 line)
{
    i64 out = 0;
    if (__builtin_sub_overflow(a, b, &out)) {
        vex_trap_emit(VEX_TRAP_INT_OVERFLOW_SIGNED_INTEGER_SUBTRACTION_OVERFLOW, file, (u32)(line), nullptr, nullptr);
    }
    return out;
}

static inline i64 vex_checked_mul_i64(i64 a, i64 b, const char *file, u32 line)
{
    i64 out = 0;
    if (__builtin_mul_overflow(a, b, &out)) {
        vex_trap_emit(VEX_TRAP_INT_OVERFLOW_SIGNED_INTEGER_MULTIPLICATION_OVERFLOW, file, (u32)(line), nullptr, nullptr);
    }
    return out;
}

static inline fn vex_print_str_stream(FILE *out, str s)
{
    if (!s.ptr) {
        fputs("(null)", out);
        return;
    }
    if (s.len > 0u) {
        fwrite(s.ptr, 1u, s.len, out);
    }
}

static inline fn vex_print_cstr_stream(FILE *out, const char *s)
{
    fputs(s ? s : "(null)", out);
}

static inline fn vex_print_range_stream(FILE *out, VexRange r)
{
    fprintf(out, "[%lld, %lld]", (long long) r.start, (long long) r.end);
}

static inline fn vex_print_utf8_slice_stream(FILE *out, VexSlice_utf8 s)
{
    if (!s.ptr) {
        fputs("(null)", out);
        return;
    }
    fwrite(s.ptr, 1u, s.len, out);
}

static inline fn vex_print_char_stream(FILE *out, utf8 c)
{
    fputc(c, out);
}

static inline fn vex_print_i64_stream(FILE *out, i64 v)
{
    fprintf(out, "%lld", (long long) v);
}

static inline fn vex_print_u64_stream(FILE *out, u64 v)
{
    fprintf(out, "%llu", (unsigned long long) v);
}

static inline fn vex_print_i128_stream(FILE *out, i128 v)
{
    if (v == 0) {
        fputc('0', out);
        return;
    }
    u128 mag = 0;
    if (v < 0) {
        fputc('-', out);
        mag = (u128) (-(v + 1)) + 1u;
    } else {
        mag = (u128) v;
    }
    char buf[48];
    i32 idx = 47;
    buf[idx] = '\0';
    while (mag > 0u && idx > 0) {
        idx = idx - 1;
        buf[idx] = (char) ('0' + (mag % 10u));
        mag = mag / 10u;
    }
    fputs(&buf[idx], out);
}

static inline fn vex_print_u128_stream(FILE *out, u128 v)
{
    if (v == 0u) {
        fputc('0', out);
        return;
    }
    char buf[48];
    i32 idx = 47;
    buf[idx] = '\0';
    while (v > 0u && idx > 0) {
        idx = idx - 1;
        buf[idx] = (char) ('0' + (v % 10u));
        v = v / 10u;
    }
    fputs(&buf[idx], out);
}

static inline fn vex_print_f64_stream(FILE *out, f64 v)
{
    fprintf(out, "%g", v);
}

static inline fn vex_print_f16_stream(FILE *out, f16 v)
{
    fprintf(out, "%g", (f64) v);
}

static inline fn vex_print_b16_stream(FILE *out, b16 v)
{
    fprintf(out, "%g", (f64) v);
}

static inline fn vex_print_bool_stream(FILE *out, bool v)
{
    fputs(v ? "true" : "false", out);
}

static inline fn vex_print_class_stream(FILE *out, const VexClass *c)
{
    vex_print_str_stream(out, c ? (*c).name : VEX_STR_LIT("null"));
}

static inline fn vex_print_type_stream(FILE *out, const VexType *t)
{
    vex_print_str_stream(out, t ? (*t).name : VEX_STR_LIT("null"));
}

static inline fn vex_print_vec2f_stream(FILE *out, vec2f v)
{
    fprintf(out, "(%g, %g)", (f64) v.x, (f64) v.y);
}

static inline fn vex_print_vec3f_stream(FILE *out, vec3f v)
{
    fprintf(out, "(%g, %g, %g)", (f64) v.x, (f64) v.y, (f64) v.z);
}

static inline fn vex_print_vec4f_stream(FILE *out, vec4f v)
{
    fprintf(out, "(%g, %g, %g, %g)", (f64) v.x, (f64) v.y, (f64) v.z, (f64) v.w);
}

static inline fn vex_print_nl_stream(FILE *out)
{
    fputc('\n', out);
}

static inline fn vex_print_nl(void)
{
    fputc('\n', stdout);
}

#define vex_print_stream(out, x) _Generic((x), \
    VexString: vex_print_str_stream, \
    VexRange: vex_print_range_stream, \
    char *: vex_print_cstr_stream, \
    const char *: vex_print_cstr_stream, \
    VexSlice_utf8: vex_print_utf8_slice_stream, \
    const VexClass *: vex_print_class_stream, \
    const VexType *: vex_print_type_stream, \
    bool: vex_print_bool_stream, \
    char: vex_print_char_stream, \
    i8: vex_print_i64_stream, \
    i16: vex_print_i64_stream, \
    i32: vex_print_i64_stream, \
    i64: vex_print_i64_stream, \
    i128: vex_print_i128_stream, \
    u8: vex_print_u64_stream, \
    u16: vex_print_u64_stream, \
    u32: vex_print_u64_stream, \
    u64: vex_print_u64_stream, \
    u128: vex_print_u128_stream, \
    f16: vex_print_f16_stream, \
    b16: vex_print_b16_stream, \
    f32: vex_print_f64_stream, \
    f64: vex_print_f64_stream, \
    vec2f: vex_print_vec2f_stream, \
    vec3f: vex_print_vec3f_stream, \
    vec4f: vex_print_vec4f_stream, \
    VexColor: vex_print_color_stream, \
    default: vex_print_i64_stream \
)(out, x)

static inline u16 vex_f16_to_bits(f16 x)
{
    u16 bits = 0u;
    memcpy(&bits, &x, sizeof(u16));
    return bits;
}

static inline f16 vex_f16_from_bits(u16 bits)
{
    f16 x = (f16) 0.0f;
    memcpy(&x, &bits, sizeof(f16));
    return x;
}

static inline u32 vex_f32_to_bits(f32 x)
{
    u32 bits = 0u;
    memcpy(&bits, &x, sizeof(u32));
    return bits;
}

static inline f32 vex_f32_from_bits(u32 bits)
{
    f32 x = 0.0f;
    memcpy(&x, &bits, sizeof(f32));
    return x;
}

static inline u64 vex_f64_to_bits(f64 x)
{
    u64 bits = 0ull;
    memcpy(&bits, &x, sizeof(u64));
    return bits;
}

static inline f64 vex_f64_from_bits(u64 bits)
{
    f64 x = 0.0;
    memcpy(&x, &bits, sizeof(f64));
    return x;
}

static inline string vex_string_copy_cstr(VexArena *arena, const char *src, bytes len)
{
    utf8 *buf = (utf8*) vex_slice_alloc_raw(arena, 1u, len + 1u);
    if (len > 0u) {
        memcpy(buf, src, len);
    }
    buf[len] = '\0';
    return vex_str_from_parts((const char*) buf, len);
}

static inline string vex_string_parse_str(VexArena *arena, string s)
{
    if (!s.ptr) {
        return VEX_STR_LIT("null");
    }
    return vex_string_copy_cstr(arena, s.ptr, s.len);
}

static inline string vex_string_parse_cstr(VexArena *arena, const char *s)
{
    if (!s) {
        return VEX_STR_LIT("null");
    }
    return vex_string_copy_cstr(arena, s, strlen(s));
}

static inline string vex_string_parse_utf8_slice(VexArena *arena, VexSlice_utf8 s)
{
    return vex_utf8_to_string(arena, s);
}

static inline string vex_string_parse_class(VexArena *arena, const VexClass *c)
{
    return vex_string_parse_str(arena, c ? (*c).name : VEX_STR_LIT("null"));
}

static inline string vex_string_parse_type(VexArena *arena, const VexType *t)
{
    return vex_string_parse_str(arena, t ? (*t).name : VEX_STR_LIT("null"));
}

static inline string vex_string_parse_bool(VexArena *arena, bool v)
{
    const char *lit = v ? "true" : "false";
    return vex_string_copy_cstr(arena, lit, v ? 4u : 5u);
}

static inline string vex_string_parse_char(VexArena *arena, char v)
{
    char tmp[2];
    tmp[0] = v;
    tmp[1] = '\0';
    return vex_string_copy_cstr(arena, tmp, 1u);
}

static inline string vex_string_parse_i64(VexArena *arena, i64 v)
{
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%lld", (long long) v);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_u64(VexArena *arena, u64 v)
{
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%llu", (unsigned long long) v);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_u128(VexArena *arena, u128 v)
{
#if defined(__SIZEOF_INT128__)
    char tmp[48];
    bytes pos = 0u;
    if (v == 0u) {
        return vex_string_copy_cstr(arena, "0", 1u);
    }
    while (v > 0u) {
        tmp[pos] = (char) ('0' + (int) (v % 10u));
        pos = pos + 1u;
        v = v / 10u;
    }
    char out[48];
    for (bytes i = 0u; i < pos; i++) {
        out[i] = tmp[pos - 1u - i];
    }
    return vex_string_copy_cstr(arena, out, pos);
#else
    char tmp[48];
    int n = snprintf(tmp, sizeof(tmp), "0x%llx%016llx",
                     (unsigned long long) v.hi, (unsigned long long) v.lo);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
#endif
}

static inline string vex_string_parse_i128(VexArena *arena, i128 v)
{
#if defined(__SIZEOF_INT128__)
    char tmp[48];
    bytes pos = 0u;
    bool neg = v < 0;
    u128 mag = neg ? ((u128) (-(v + 1)) + (u128) 1u) : (u128) v;
    if (mag == 0u) {
        return vex_string_copy_cstr(arena, "0", 1u);
    }
    while (mag > 0u) {
        tmp[pos] = (char) ('0' + (int) (mag % 10u));
        pos = pos + 1u;
        mag = mag / 10u;
    }
    char out[48];
    bytes o = 0u;
    if (neg) {
        out[o] = '-';
        o = o + 1u;
    }
    for (bytes i = 0u; i < pos; i++) {
        out[o + i] = tmp[pos - 1u - i];
    }
    return vex_string_copy_cstr(arena, out, o + pos);
#else
    char tmp[48];
    int n = snprintf(tmp, sizeof(tmp), "0x%llx%016llx",
                     (unsigned long long) v.hi, (unsigned long long) v.lo);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
#endif
}

static inline string vex_string_parse_f64(VexArena *arena, f64 v)
{
    char tmp[64];
    int n = snprintf(tmp, sizeof(tmp), "%g", v);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_f16(VexArena *arena, f16 v)
{
    return vex_string_parse_f64(arena, (f64) v);
}

static inline string vex_string_parse_b16(VexArena *arena, b16 v)
{
    return vex_string_parse_f64(arena, (f64) v);
}

static inline string vex_string_parse_vec2f(VexArena *arena, vec2f v)
{
    char tmp[96];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g]", (f64) v.x, (f64) v.y);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec3f(VexArena *arena, vec3f v)
{
    char tmp[128];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g, %g]", (f64) v.x, (f64) v.y, (f64) v.z);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec4f(VexArena *arena, vec4f v)
{
    char tmp[160];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g, %g, %g]",
                     (f64) v.x, (f64) v.y, (f64) v.z, (f64) v.w);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec2d(VexArena *arena, vec2d v)
{
    char tmp[96];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g]", v.x, v.y);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec3d(VexArena *arena, vec3d v)
{
    char tmp[128];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g, %g]", v.x, v.y, v.z);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec4d(VexArena *arena, vec4d v)
{
    char tmp[160];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g, %g, %g]", v.x, v.y, v.z, v.w);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec2i(VexArena *arena, vec2i v)
{
    char tmp[64];
    int n = snprintf(tmp, sizeof(tmp), "[%d, %d]", v.x, v.y);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec3i(VexArena *arena, vec3i v)
{
    char tmp[96];
    int n = snprintf(tmp, sizeof(tmp), "[%d, %d, %d]", v.x, v.y, v.z);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec4i(VexArena *arena, vec4i v)
{
    char tmp[128];
    int n = snprintf(tmp, sizeof(tmp), "[%d, %d, %d, %d]", v.x, v.y, v.z, v.w);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec2u(VexArena *arena, vec2u v)
{
    char tmp[64];
    int n = snprintf(tmp, sizeof(tmp), "[%u, %u]", v.x, v.y);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec3u(VexArena *arena, vec3u v)
{
    char tmp[96];
    int n = snprintf(tmp, sizeof(tmp), "[%u, %u, %u]", v.x, v.y, v.z);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec4u(VexArena *arena, vec4u v)
{
    char tmp[128];
    int n = snprintf(tmp, sizeof(tmp), "[%u, %u, %u, %u]", v.x, v.y, v.z, v.w);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec2q(VexArena *arena, vec2q v)
{
    char tmp[128];
    int n = snprintf(tmp, sizeof(tmp), "[%.9g, %.9g]", vex_fix64_to_f64(v.x), vex_fix64_to_f64(v.y));
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec3q(VexArena *arena, vec3q v)
{
    char tmp[192];
    int n = snprintf(tmp, sizeof(tmp), "[%.9g, %.9g, %.9g]", vex_fix64_to_f64(v.x), vex_fix64_to_f64(v.y), vex_fix64_to_f64(v.z));
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec4q(VexArena *arena, vec4q v)
{
    char tmp[256];
    int n = snprintf(tmp, sizeof(tmp), "[%.9g, %.9g, %.9g, %.9g]", vex_fix64_to_f64(v.x), vex_fix64_to_f64(v.y), vex_fix64_to_f64(v.z), vex_fix64_to_f64(v.w));
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_mat2f(VexArena *arena, mat2f m)
{
    char tmp[192];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g][%g, %g]",
                     (f64) m.col[0].x, (f64) m.col[0].y,
                     (f64) m.col[1].x, (f64) m.col[1].y);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_mat3f(VexArena *arena, mat3f m)
{
    char tmp[320];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g, %g][%g, %g, %g][%g, %g, %g]",
                     (f64) m.col[0].x, (f64) m.col[0].y, (f64) m.col[0].z,
                     (f64) m.col[1].x, (f64) m.col[1].y, (f64) m.col[1].z,
                     (f64) m.col[2].x, (f64) m.col[2].y, (f64) m.col[2].z);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_mat4f(VexArena *arena, mat4f m)
{
    char tmp[512];
    int n = snprintf(tmp, sizeof(tmp),
                     "[%g, %g, %g, %g][%g, %g, %g, %g][%g, %g, %g, %g][%g, %g, %g, %g]",
                     (f64) m.col[0].x, (f64) m.col[0].y, (f64) m.col[0].z, (f64) m.col[0].w,
                     (f64) m.col[1].x, (f64) m.col[1].y, (f64) m.col[1].z, (f64) m.col[1].w,
                     (f64) m.col[2].x, (f64) m.col[2].y, (f64) m.col[2].z, (f64) m.col[2].w,
                     (f64) m.col[3].x, (f64) m.col[3].y, (f64) m.col[3].z, (f64) m.col[3].w);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_mat2d(VexArena *arena, mat2d m)
{
    char tmp[192];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g][%g, %g]",
                     m.col[0].x, m.col[0].y,
                     m.col[1].x, m.col[1].y);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_mat3d(VexArena *arena, mat3d m)
{
    char tmp[320];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g, %g][%g, %g, %g][%g, %g, %g]",
                     m.col[0].x, m.col[0].y, m.col[0].z,
                     m.col[1].x, m.col[1].y, m.col[1].z,
                     m.col[2].x, m.col[2].y, m.col[2].z);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_mat4d(VexArena *arena, mat4d m)
{
    char tmp[512];
    int n = snprintf(tmp, sizeof(tmp),
                     "[%g, %g, %g, %g][%g, %g, %g, %g][%g, %g, %g, %g][%g, %g, %g, %g]",
                     m.col[0].x, m.col[0].y, m.col[0].z, m.col[0].w,
                     m.col[1].x, m.col[1].y, m.col[1].z, m.col[1].w,
                     m.col[2].x, m.col[2].y, m.col[2].z, m.col[2].w,
                     m.col[3].x, m.col[3].y, m.col[3].z, m.col[3].w);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

#define vex_string_parse(arena, x) _Generic((x), \
    VexString: vex_string_parse_str, \
    char *: vex_string_parse_cstr, \
    const char *: vex_string_parse_cstr, \
    VexSlice_utf8: vex_string_parse_utf8_slice, \
    const VexClass *: vex_string_parse_class, \
    const VexType *: vex_string_parse_type, \
    bool: vex_string_parse_bool, \
    char: vex_string_parse_char, \
    i8: vex_string_parse_i64, \
    i16: vex_string_parse_i64, \
    i32: vex_string_parse_i64, \
    i64: vex_string_parse_i64, \
    i128: vex_string_parse_i128, \
    u8: vex_string_parse_u64, \
    u16: vex_string_parse_u64, \
    u32: vex_string_parse_u64, \
    u64: vex_string_parse_u64, \
    u128: vex_string_parse_u128, \
    f16: vex_string_parse_f16, \
    b16: vex_string_parse_b16, \
    f32: vex_string_parse_f64, \
    f64: vex_string_parse_f64, \
    vec2f: vex_string_parse_vec2f, \
    vec3f: vex_string_parse_vec3f, \
    vec4f: vex_string_parse_vec4f, \
    vec2d: vex_string_parse_vec2d, \
    vec3d: vex_string_parse_vec3d, \
    vec4d: vex_string_parse_vec4d, \
    vec2i: vex_string_parse_vec2i, \
    vec3i: vex_string_parse_vec3i, \
    vec4i: vex_string_parse_vec4i, \
    vec2u: vex_string_parse_vec2u, \
    vec3u: vex_string_parse_vec3u, \
    vec4u: vex_string_parse_vec4u, \
    vec2q: vex_string_parse_vec2q, \
    vec3q: vex_string_parse_vec3q, \
    vec4q: vex_string_parse_vec4q, \
    mat2f: vex_string_parse_mat2f, \
    mat3f: vex_string_parse_mat3f, \
    mat4f: vex_string_parse_mat4f, \
    mat2d: vex_string_parse_mat2d, \
    mat3d: vex_string_parse_mat3d, \
    mat4d: vex_string_parse_mat4d, \
    VexColor: vex_string_parse_color, \
    default: vex_string_parse_u64 \
)(arena, x)

#define vex_print_one(x) vex_print_stream(stdout, x)
#define vex_throw_one(x) vex_print_stream(stderr, x)

typedef struct VexMailBox {
    _Atomic u8  state;
    u8          readIdx;
    u8          writeIdx;
    u8          pad0;
    bytes       elemSize;
    bytes       stride;
    _Atomic u64 version;
} VexMailBox;

static inline u64 vex_mail_alloc(bytes elemSize, const void *initData)
{
    bytes hdr = (sizeof(VexMailBox) + (bytes) 63u) & ~(bytes) 63u;
    bytes stride = elemSize > 0u ? ((elemSize + (bytes) 63u) & ~(bytes) 63u) : (bytes) 64u;
    bytes total = hdr + (bytes) 3u * stride;
    VexMailBox *mb = (VexMailBox*) calloc(1u, total);
    if (!mb) {
        return (u64) 0u;
    }
    atomic_init(&(*mb).state, (u8) 1u);
    (*mb).readIdx = (u8) 0u;
    (*mb).writeIdx = (u8) 2u;
    (*mb).elemSize = elemSize;
    (*mb).stride = stride;
    atomic_init(&(*mb).version, (u64) 0u);
    if (initData != nullptr && elemSize > 0u) {
        u8 *base = ((u8*) mb) + hdr;
        memcpy(base, initData, elemSize);
        memcpy(base + stride, initData, elemSize);
        memcpy(base + (bytes) 2u * stride, initData, elemSize);
    }
    return (u64)(uintptr_t) mb;
}

static inline void vex_mail_publish(u64 handle, const void *src, bytes elemSize)
{
    if (handle == (u64) 0u || src == nullptr || elemSize == 0u) {
        return;
    }
    VexMailBox *mb = (VexMailBox*)(uintptr_t) handle;
    bytes hdr = (sizeof(VexMailBox) + (bytes) 63u) & ~(bytes) 63u;
    u8 *base = ((u8*) mb) + hdr;
    u8 w = (*mb).writeIdx;
    memcpy(base + (bytes) w * (*mb).stride, src, elemSize);
    u8 prev = atomic_exchange_explicit(&(*mb).state, (u8)(w | (u8) 4u), memory_order_acq_rel);
    (*mb).writeIdx = (u8)(prev & (u8) 3u);
    atomic_fetch_add_explicit(&(*mb).version, (u64) 1u, memory_order_release);
}

static inline void vex_mail_read(u64 handle, void *dst, bytes elemSize)
{
    if (handle == (u64) 0u || dst == nullptr || elemSize == 0u) {
        return;
    }
    VexMailBox *mb = (VexMailBox*)(uintptr_t) handle;
    bytes hdr = (sizeof(VexMailBox) + (bytes) 63u) & ~(bytes) 63u;
    u8 *base = ((u8*) mb) + hdr;
    u8 cur = atomic_load_explicit(&(*mb).state, memory_order_acquire);
    if ((cur & (u8) 4u) != (u8) 0u) {
        u8 prev = atomic_exchange_explicit(&(*mb).state, (*mb).readIdx, memory_order_acq_rel);
        (*mb).readIdx = (u8)(prev & (u8) 3u);
    }
    memcpy(dst, base + (bytes)(*mb).readIdx * (*mb).stride, elemSize);
}

static inline bool vex_mail_has_update(u64 handle)
{
    if (handle == (u64) 0u) {
        return false;
    }
    VexMailBox *mb = (VexMailBox*)(uintptr_t) handle;
    return (atomic_load_explicit(&(*mb).state, memory_order_acquire) & (u8) 4u) != (u8) 0u;
}

static inline u64 vex_mail_version(u64 handle)
{
    if (handle == (u64) 0u) {
        return (u64) 0u;
    }
    VexMailBox *mb = (VexMailBox*)(uintptr_t) handle;
    return atomic_load_explicit(&(*mb).version, memory_order_acquire);
}

static inline void vex_mail_free(u64 handle)
{
    if (handle != (u64) 0u) {
        free((void*)(uintptr_t) handle);
    }
}

/**
 * Isolated guard-paged memory box backing secure<T> and transient<T>.
 * @field mapBase     base address of mmap region including leading/trailing PROT_NONE guards
 * @field mapLen      total mapped byte length including guard pages
 * @field payload     pointer to readable/writable isolated payload bytes
 * @field elemSize    payload byte width of T
 * @field pageSize    host virtual memory page size in bytes
 * @field isolated    true when backed by guard-paged mmap isolation
 * @field locked      true when payload pages are pinned in RAM via mlock
 * @field alive       true while payload is mapped and not burned
 * @field isTransient true for transient<T> boxes
 */
typedef struct VexSecureBox {
    void  *mapBase;
    bytes  mapLen;
    u8    *payload;
    bytes  elemSize;
    bytes  pageSize;
    bool   isolated;
    bool   locked;
    bool   alive;
    bool   isTransient;
} VexSecureBox;

static inline void vex_secure_wipe_mem(void *ptr, bytes len)
{
    if (ptr == nullptr || len == 0u) {
        return;
    }
    volatile u8 *p = (volatile u8*) ptr;
    for (bytes i = 0u; i < len; i++) {
        p[i] = (u8) 0u;
    }
    atomic_signal_fence(memory_order_seq_cst);
}

static inline u64 vex_secure_alloc_impl(bytes elemSize, const void *initData, bool lockPages, bool isTransient)
{
    VexSecureBox *sb = (VexSecureBox*) calloc(1u, sizeof(VexSecureBox));
    if (!sb) {
        return (u64) 0u;
    }
    bytes sz = elemSize > 0u ? elemSize : (bytes) 1u;
    (*sb).elemSize = elemSize;
    (*sb).isTransient = isTransient;
#if defined(__APPLE__) || defined(__unix__)
    long psRaw = sysconf(_SC_PAGESIZE);
    bytes pageSize = (psRaw > 0) ? (bytes) psRaw : (bytes) VEX_PAGE_SIZE;
    bytes dataPages = (sz + pageSize - (bytes) 1u) & ~(pageSize - (bytes) 1u);
    bytes totalMap = pageSize + dataPages + pageSize;
    void *mapped = mmap(nullptr, totalMap, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, (off_t) 0);
    if (mapped != MAP_FAILED) {
        u8 *payload = ((u8*) mapped) + pageSize;
        if (mprotect(payload, dataPages, PROT_READ | PROT_WRITE) == 0) {
            (*sb).mapBase = mapped;
            (*sb).mapLen = totalMap;
            (*sb).payload = payload;
            (*sb).pageSize = pageSize;
            (*sb).isolated = true;
            if (lockPages) {
                if (mlock(payload, dataPages) == 0) {
                    (*sb).locked = true;
                }
            }
        } else {
            munmap(mapped, totalMap);
        }
    }
#else
    (void) lockPages;
#endif
    if ((*sb).payload == nullptr) {
        (*sb).payload = (u8*) calloc(1u, sz);
        if (!(*sb).payload) {
            free(sb);
            return (u64) 0u;
        }
        (*sb).isolated = false;
    }
    if (initData != nullptr && elemSize > 0u) {
        memcpy((*sb).payload, initData, elemSize);
    }
    (*sb).alive = true;
    return (u64)(uintptr_t) sb;
}

static inline void vex_secure_unmap_payload(VexSecureBox *sb)
{
    if (!sb) {
        return;
    }
    if ((*sb).payload != nullptr) {
        vex_secure_wipe_mem((*sb).payload, (*sb).elemSize > 0u ? (*sb).elemSize : (bytes) 1u);
#if defined(__APPLE__) || defined(__unix__)
        if ((*sb).isolated && (*sb).mapBase != nullptr) {
            bytes dataLen = (*sb).mapLen - ((bytes) 2u * (*sb).pageSize);
            if ((*sb).locked) {
                munlock((*sb).payload, dataLen);
                (*sb).locked = false;
            }
            munmap((*sb).mapBase, (*sb).mapLen);
            (*sb).mapBase = nullptr;
            (*sb).mapLen = 0u;
            (*sb).isolated = false;
        } else {
            free((*sb).payload);
        }
#else
        free((*sb).payload);
#endif
        (*sb).payload = nullptr;
    }
    (*sb).alive = false;
}

static inline u64 vex_secure_alloc(bytes elemSize, const void *initData)
{
    return vex_secure_alloc_impl(elemSize, initData, false, false);
}

static inline void vex_secure_read(u64 handle, void *dst, bytes elemSize)
{
    if (dst == nullptr || elemSize == 0u) {
        return;
    }
    if (handle == (u64) 0u) {
        memset(dst, 0, elemSize);
        return;
    }
    VexSecureBox *sb = (VexSecureBox*)(uintptr_t) handle;
    if (!(*sb).alive || (*sb).payload == nullptr) {
        memset(dst, 0, elemSize);
        return;
    }
    bytes n = elemSize < (*sb).elemSize ? elemSize : (*sb).elemSize;
    memcpy(dst, (*sb).payload, n);
}

static inline void vex_secure_write(u64 handle, const void *src, bytes elemSize)
{
    if (handle == (u64) 0u || src == nullptr || elemSize == 0u) {
        return;
    }
    VexSecureBox *sb = (VexSecureBox*)(uintptr_t) handle;
    if (!(*sb).alive || (*sb).payload == nullptr) {
        return;
    }
    bytes n = elemSize < (*sb).elemSize ? elemSize : (*sb).elemSize;
    memcpy((*sb).payload, src, n);
}

static inline void vex_secure_wipe(u64 handle)
{
    if (handle == (u64) 0u) {
        return;
    }
    VexSecureBox *sb = (VexSecureBox*)(uintptr_t) handle;
    if ((*sb).alive && (*sb).payload != nullptr) {
        vex_secure_wipe_mem((*sb).payload, (*sb).elemSize);
    }
}

static inline bool vex_secure_is_isolated(u64 handle)
{
    if (handle == (u64) 0u) {
        return false;
    }
    VexSecureBox *sb = (VexSecureBox*)(uintptr_t) handle;
    return (*sb).alive && (*sb).isolated;
}

static inline bool vex_secure_equals(u64 aHandle, u64 bHandle)
{
    if (aHandle == (u64) 0u || bHandle == (u64) 0u) {
        return false;
    }
    VexSecureBox *a = (VexSecureBox*)(uintptr_t) aHandle;
    VexSecureBox *b = (VexSecureBox*)(uintptr_t) bHandle;
    if (!(*a).alive || !(*b).alive || (*a).payload == nullptr || (*b).payload == nullptr) {
        return false;
    }
    if ((*a).elemSize != (*b).elemSize) {
        return false;
    }
    volatile u8 diff = (u8) 0u;
    for (bytes i = 0u; i < (*a).elemSize; i++) {
        diff = (u8)(diff | (u8)((*a).payload[i] ^ (*b).payload[i]));
    }
    return diff == (u8) 0u;
}

static inline void vex_secure_free(u64 handle)
{
    if (handle == (u64) 0u) {
        return;
    }
    VexSecureBox *sb = (VexSecureBox*)(uintptr_t) handle;
    vex_secure_unmap_payload(sb);
    free(sb);
}

static inline u64 vex_transient_alloc(bytes elemSize, const void *initData)
{
    return vex_secure_alloc_impl(elemSize, initData, true, true);
}

static inline void vex_transient_read(u64 handle, void *dst, bytes elemSize)
{
    vex_secure_read(handle, dst, elemSize);
}

static inline void vex_transient_write(u64 handle, const void *src, bytes elemSize)
{
    vex_secure_write(handle, src, elemSize);
}

static inline void vex_transient_burn(u64 handle)
{
    if (handle == (u64) 0u) {
        return;
    }
    VexSecureBox *sb = (VexSecureBox*)(uintptr_t) handle;
    vex_secure_unmap_payload(sb);
}

static inline void vex_transient_wipe(u64 handle)
{
    vex_secure_wipe(handle);
}

static inline bool vex_transient_is_alive(u64 handle)
{
    if (handle == (u64) 0u) {
        return false;
    }
    VexSecureBox *sb = (VexSecureBox*)(uintptr_t) handle;
    return (*sb).alive;
}

static inline bool vex_transient_is_locked(u64 handle)
{
    if (handle == (u64) 0u) {
        return false;
    }
    VexSecureBox *sb = (VexSecureBox*)(uintptr_t) handle;
    return (*sb).alive && (*sb).locked;
}

static inline bool vex_transient_equals(u64 aHandle, u64 bHandle)
{
    return vex_secure_equals(aHandle, bHandle);
}

static inline void vex_transient_free(u64 handle)
{
    vex_secure_free(handle);
}

/**
 * Zero-initializable hybrid spin-then-park lock backing sync<T>.
 * Zero initialization ({0}) is the unlocked state so sync<T> remains
 * a stack #primitive with no deconstruct() lifecycle.
 */
#if defined(__APPLE__)
typedef struct VexSyncLock {
    os_unfair_lock raw;
} VexSyncLock;
#elif defined(_WIN32)
typedef struct VexSyncLock {
    void *ptr;
} VexSyncLock;
#else
typedef struct VexSyncLock {
    _Atomic u32 state;
} VexSyncLock;
#endif

/**
 * Acquires a VexSyncLock using a short bounded spin followed by OS-level parking.
 * @param lock pointer to the VexSyncLock to acquire
 */
void vex_sync_lock(VexSyncLock *lock);

/**
 * Releases a VexSyncLock and wakes a parked waiter if contended.
 * @param lock pointer to the VexSyncLock to release
 */
void vex_sync_unlock(VexSyncLock *lock);

/**
 * Chunk callback invoked by vex_parallel_dispatch across CPU worker lanes.
 * @param startGid inclusive starting invocation index
 * @param endGid   exclusive ending invocation index
 * @param ud       opaque caller-owned context pointer
 */
typedef void (*VexParallelChunkFn)(u32 startGid, u32 endGid, void *ud);

/**
 * Configures the CPU worker lane count for Parallel and #discrete CPU dispatch.
 * Passing 0 restores the automatic default (min(4, host CPU cores)).
 * @param lanes requested CPU lane count (0 = auto default 4, 1 = single-threaded, 2..64 = multi-lane)
 */
void vex_parallel_set_cpu_lanes(u32 lanes);

/**
 * Returns the active CPU worker lane count used by vex_parallel_dispatch.
 * @return active CPU lane count (>= 1)
 */
u32 vex_parallel_cpu_lanes(void);

/**
 * Executes fnPtr over [0, total) using the persistent CPU worker pool with dynamic chunk stealing.
 * Blocks until all participating lanes finish their chunks.
 * @param total total invocation count
 * @param fnPtr chunk callback
 * @param ud    opaque user context
 */
void vex_parallel_dispatch(u32 total, VexParallelChunkFn fnPtr, void *ud);

/**
 * Invokes a dynamically resolved C function pointer with up to six `u64` args.
 * Returns 0 when `fnAddr` is 0.
 * @param fnAddr resolved function address
 * @param a0     argument 0
 * @param a1     argument 1
 * @param a2     argument 2
 * @param a3     argument 3
 * @param a4     argument 4
 * @param a5     argument 5
 * @return 64-bit return value, or 0 if `fnAddr == 0`
 */
static inline u64 vex_raw_abi_call_ptr(u64 fnAddr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5)
{
    if (fnAddr == 0u) {
        return 0u;
    }
    typedef u64 (*VexRawFn6)(u64, u64, u64, u64, u64, u64);
    VexRawFn6 fnPtr = (VexRawFn6) (uintptr_t) fnAddr;
    return fnPtr(a0, a1, a2, a3, a4, a5);
}

/**
 * Invokes a resolved C function pointer with up to eight u64 arguments.
 * Returns 0 when `fnAddr` is 0.
 * @param fnAddr resolved C function address
 * @param a0     argument 0
 * @param a1     argument 1
 * @param a2     argument 2
 * @param a3     argument 3
 * @param a4     argument 4
 * @param a5     argument 5
 * @param a6     argument 6
 * @param a7     argument 7
 * @return 64-bit return value, or 0 if `fnAddr == 0`
 */
static inline u64 vex_raw_abi_call_ptr8(u64 fnAddr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6, u64 a7)
{
    if (fnAddr == 0u) {
        return 0u;
    }
    typedef u64 (*VexRawFn8)(u64, u64, u64, u64, u64, u64, u64, u64);
    VexRawFn8 fnPtr = (VexRawFn8) (uintptr_t) fnAddr;
    return fnPtr(a0, a1, a2, a3, a4, a5, a6, a7);
}

/**
 * Invokes a resolved C function pointer with up to ten u64 arguments.
 * Returns 0 when `fnAddr` is 0.
 * @param fnAddr resolved C function address
 * @param a0     argument 0
 * @param a1     argument 1
 * @param a2     argument 2
 * @param a3     argument 3
 * @param a4     argument 4
 * @param a5     argument 5
 * @param a6     argument 6
 * @param a7     argument 7
 * @param a8     argument 8
 * @param a9     argument 9
 * @return 64-bit return value, or 0 if `fnAddr == 0`
 */
static inline u64 vex_raw_abi_call_ptr10(u64 fnAddr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6, u64 a7, u64 a8, u64 a9)
{
    if (fnAddr == 0u) {
        return 0u;
    }
    typedef u64 (*VexRawFn10)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64);
    VexRawFn10 fnPtr = (VexRawFn10) (uintptr_t) fnAddr;
    return fnPtr(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9);
}

/**
 * Reads one signed 32-bit integer from a raw readable address.
 * Returns 0 when `addr` is 0.
 * @param addr raw readable memory address
 * @return signed 32-bit integer value, or 0 if `addr == 0`
 */
static inline i32 vex_raw_abi_read_i32(u64 addr)
{
    if (addr == 0u) {
        return 0;
    }
    i32 val = 0;
    memcpy(&val, (const void *) (uintptr_t) addr, sizeof(val));
    return val;
}

/**
 * Resolves an exported symbol from a dynamic library by name, falling back to
 * `libc.so.6` when `libc.so` cannot be opened and `RTLD_DEFAULT` on POSIX.
 * @param libName dynamic library install name or path
 * @param symName exact C symbol name
 * @return resolved symbol address, or nullptr when unavailable
 */
static inline void *vex_dyn_resolve(const char *libName, const char *symName)
{
    if (!libName || !symName) {
        return nullptr;
    }
#if defined(_WIN32)
    HMODULE mod = LoadLibraryA(libName);
    if (!mod) {
        return nullptr;
    }
    return (void *) GetProcAddress(mod, symName);
#else
    void *h = dlopen(libName, RTLD_LAZY);
    if (!h && strcmp(libName, "libc.so") == 0) {
        h = dlopen("libc.so.6", RTLD_LAZY);
    }
    void *sym = h ? dlsym(h, symName) : nullptr;
    if (!sym) {
        sym = dlsym(RTLD_DEFAULT, symName);
    }
    return sym;
#endif
}

/**
 * Allocates a GPU-resident buffer via Metal (dlopen + objc_msgSend on Apple)
 * or CPU fallback, optionally uploading initData immediately.
 * @param outDevice receives the owning GPU device handle (0 if CPU fallback)
 * @param initData  optional source bytes to upload immediately
 * @param byteLen   number of bytes to allocate
 * @return opaque non-zero buffer handle, or 0 on failure or zero length
 */
u64 vex_virtual_alloc(u64 *outDevice, const void *initData, bytes byteLen);

/**
 * Uploads byteLen bytes from CPU srcData into a virtual<T> buffer at byteOffset.
 * @param device     owning GPU device handle (0 if CPU fallback)
 * @param gpuBuf     buffer handle returned by vex_virtual_alloc
 * @param byteOffset destination byte offset inside gpuBuf
 * @param srcData    source CPU memory pointer
 * @param byteLen    number of bytes to upload
 * @return true on success
 */
bool vex_virtual_upload(u64 device, u64 gpuBuf, bytes byteOffset, const void *srcData, bytes byteLen);

/**
 * Reads back byteLen bytes from a virtual<T> buffer at byteOffset into CPU dstData.
 * @param device     owning GPU device handle (0 if CPU fallback)
 * @param gpuBuf     buffer handle returned by vex_virtual_alloc
 * @param byteOffset source byte offset inside gpuBuf
 * @param dstData    destination CPU memory pointer
 * @param byteLen    number of bytes to read back
 * @return true on success
 */
bool vex_virtual_readback(u64 device, u64 gpuBuf, bytes byteOffset, void *dstData, bytes byteLen);

/**
 * Releases a virtual<T> buffer (GPU or CPU fallback). Idempotent for 0.
 * @param device owning GPU device handle (0 if CPU fallback)
 * @param gpuBuf buffer handle returned by vex_virtual_alloc
 */
fn vex_virtual_free(u64 device, u64 gpuBuf);

/**
 * One active call frame stored on the thread-local Vex trace stack.
 *
 * VexString file       - source file path
 * VexString className  - enclosing class name
 * VexString methodName - enclosing method name
 * u32 line             - 1-based source line
 * u32 col              - 1-based source column
 */
typedef struct VexTraceFrame {
    VexString file;
    VexString className;
    VexString methodName;
    u32       line;
    u32       col;
} VexTraceFrame;

/**
 * Pushes a structured Vex call frame onto the thread-local trace stack.
 * @param file       source file path
 * @param className  enclosing class name
 * @param methodName enclosing method name
 * @param line       1-based source line
 * @param col        1-based source column
 */
fn vex_trace_push(VexString file, VexString className, VexString methodName, u32 line, u32 col);

/**
 * Updates the active top trace frame's source line and column.
 * @param line 1-based source line
 * @param col  1-based source column
 */
fn vex_trace_set_loc(u32 line, u32 col);

/**
 * Pops the top call frame from the thread-local trace stack.
 */
fn vex_trace_pop(void);

/**
 * Returns the number of active call frames on the thread-local trace stack.
 * @return frame count (0..64)
 */
u32 vex_trace_depth(void);

/**
 * Returns the source file string for frame idx (0 = innermost/top frame).
 * @param idx 0-based frame index from top of stack
 * @return source file path string, or empty string if out of range
 */
VexString vex_trace_frame_file(u32 idx);

/**
 * Returns the class name string for frame idx (0 = innermost/top frame).
 * @param idx 0-based frame index from top of stack
 * @return class name string, or empty string if out of range
 */
VexString vex_trace_frame_class(u32 idx);

/**
 * Returns the method name string for frame idx (0 = innermost/top frame).
 * @param idx 0-based frame index from top of stack
 * @return method name string, or empty string if out of range
 */
VexString vex_trace_frame_method(u32 idx);

/**
 * Returns the 1-based source line for frame idx (0 = innermost/top frame).
 * @param idx 0-based frame index from top of stack
 * @return line number, or 0 if out of range
 */
u32 vex_trace_frame_line(u32 idx);

/**
 * Returns the 1-based source column for frame idx (0 = innermost/top frame).
 * @param idx 0-based frame index from top of stack
 * @return column number, or 0 if out of range
 */
u32 vex_trace_frame_col(u32 idx);

#include "vex_relational.h"

#endif
