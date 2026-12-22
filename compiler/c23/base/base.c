#include "base/base.h"

VexStr VexStr_fromParts(string data, bytes len)
{
    VexStr s;
    s.data = data ? data : "";
    s.len = data ? len : 0u;
    return s;
}

VexStr VexStr_fromC(string c)
{
    VexStr s;
    s.data = c ? c : "";
    s.len = c ? strlen(c) : 0u;
    return s;
}

bool VexStr_equals(VexStr a, VexStr b)
{
    if (a.len != b.len) {
        return false;
    }
    if (a.len == 0u) {
        return true;
    }
    return memcmp(a.data, b.data, a.len) == 0;
}

bool VexStr_equalsC(VexStr a, string c)
{
    if (!c) {
        return a.len == 0u;
    }
    bytes clen = strlen(c);
    if (a.len != clen) {
        return false;
    }
    if (clen == 0u) {
        return true;
    }
    return memcmp(a.data, c, clen) == 0;
}

VexCompilerSlab *VexCompilerSlab_new(bytes cap)
{
    VexCompilerSlab *slab = (VexCompilerSlab*) calloc(1u, sizeof(VexCompilerSlab));
    if (!slab) {
        return nullptr;
    }
    u8 *mem = (u8*) calloc(1u, cap);
    if (!mem) {
        free(slab);
        return nullptr;
    }
    (*slab).base = mem;
    (*slab).offset = 0u;
    (*slab).cap = cap;
    (*slab).next = nullptr;
    return slab;
}

bool VexCompilerArena_init(VexCompilerArena *arena, bytes cap)
{
    if (!arena) {
        return false;
    }
    bytes resolved = cap > 0u ? cap : VEXC_ARENA_CAP;
    (*arena).head = VexCompilerSlab_new(resolved);
    return (*arena).head != nullptr;
}

fn VexCompilerArena_destroy(VexCompilerArena *arena)
{
    if (!arena) {
        return;
    }
    VexCompilerSlab *cur = (*arena).head;
    while (cur) {
        VexCompilerSlab *next = (*cur).next;
        if ((*cur).base) {
            free((*cur).base);
        }
        free(cur);
        cur = next;
    }
    (*arena).head = nullptr;
}

any VexCompilerArena_alloc(VexCompilerArena *arena, bytes sz)
{
    if (!arena) {
        return nullptr;
    }
    if (!(*arena).head && !VexCompilerArena_init(arena, VEXC_ARENA_CAP)) {
        return nullptr;
    }
    VexCompilerSlab *cur = (*arena).head;
    if ((*cur).offset > SIZE_MAX - 15u) {
        vex_err_internal_compiler_arena_offset_overflow();
        abort();
    }
    bytes aligned = ((*cur).offset + 15u) & ~(bytes) 15u;
    if (aligned > (*cur).cap || sz > (*cur).cap - aligned) {
        if (sz > SIZE_MAX - 64u) {
            vex_err_internal_compiler_arena_allocation_size_overflow((bytes)(sz));
            abort();
        }
        bytes nextCap = ((*cur).cap <= SIZE_MAX / 2u) ? ((*cur).cap * 2u) : SIZE_MAX;
        if (nextCap < sz + 64u) {
            nextCap = sz + 64u;
        }
        VexCompilerSlab *fresh = VexCompilerSlab_new(nextCap);
        if (!fresh) {
            vex_err_internal_compiler_arena_out_memory_need((bytes)(sz));
            abort();
        }
        (*fresh).next = cur;
        (*arena).head = fresh;
        cur = fresh;
        aligned = 0u;
    }
    any ptr = (*cur).base + aligned;
    memset(ptr, 0, sz);
    (*cur).offset = aligned + sz;
    return ptr;
}

any VexCompilerArena_grow(VexCompilerArena *arena, any oldPtr, bytes oldBytes, bytes newBytes)
{
    any next = VexCompilerArena_alloc(arena, newBytes);
    if (!next) {
        return nullptr;
    }
    if (oldPtr && oldBytes > 0u) {
        bytes copyBytes = oldBytes < newBytes ? oldBytes : newBytes;
        memcpy(next, oldPtr, copyBytes);
    }
    return next;
}

string VexStr_dupC(VexCompilerArena *arena, VexStr s)
{
    if (s.len == SIZE_MAX) {
        vex_err_internal_string_length_overflow();
        abort();
    }
    char *buf = VexCompilerArena_alloc(arena, s.len + 1u);
    if (!buf) {
        return nullptr;
    }
    if (s.len > 0u) {
        memcpy(buf, s.data, s.len);
    }
    buf[s.len] = '\0';
    return buf;
}

readonly VexPrimMeta *vex_prim_find(VexStr name)
{
    static readonly VexPrimMeta table[] = {
        { "i8",     VEX_PRIM_INT | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                      8u,   "char",   "int"    },
        { "i16",    VEX_PRIM_INT | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                      16u,  "short",  "int"    },
        { "i32",    VEX_PRIM_INT | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                      32u,  "int",    "int"    },
        { "i64",    VEX_PRIM_INT | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                      64u,  "long",   "int64_t" },
        { "i128",   VEX_PRIM_INT | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                      128u, nullptr,  nullptr  },
        { "u8",     VEX_PRIM_INT | VEX_PRIM_UNSIGNED | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,  8u,   "uchar",  "uint"   },
        { "u16",    VEX_PRIM_INT | VEX_PRIM_UNSIGNED | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,  16u,  "ushort", "uint"   },
        { "u32",    VEX_PRIM_INT | VEX_PRIM_UNSIGNED | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,  32u,  "uint",   "uint"   },
        { "u64",    VEX_PRIM_INT | VEX_PRIM_UNSIGNED | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,  64u,  "ulong",  "uint64_t" },
        { "u128",   VEX_PRIM_INT | VEX_PRIM_UNSIGNED | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,  128u, nullptr,  nullptr  },
        { "bytes",  VEX_PRIM_INT | VEX_PRIM_UNSIGNED | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,  64u,  "ulong",  "uint"   },
        { "rgba8",  VEX_PRIM_COLOR | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                    32u,  "uint",   "uint"   },
        { "color",  VEX_PRIM_COLOR | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                    0u,   "float4", "vec4"   },
        { "bit1",   VEX_PRIM_BITS | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                     1u,   "uchar",  "uint"   },
        { "bit2",   VEX_PRIM_BITS | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                     2u,   "uchar",  "uint"   },
        { "bit4",   VEX_PRIM_BITS | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                     4u,   "uchar",  "uint"   },
        { "bit8",   VEX_PRIM_BITS | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                     8u,   "uchar",  "uint"   },
        { "bit16",  VEX_PRIM_BITS | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                     16u,  "ushort", "uint"   },
        { "bit32",  VEX_PRIM_BITS | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                     32u,  "uint",   "uint"   },
        { "bit64",  VEX_PRIM_BITS | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                     64u,  "ulong",  "uint64_t" },
        { "b16",    VEX_PRIM_FLOAT | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                    16u,  nullptr,  nullptr  },
        { "f16",    VEX_PRIM_FLOAT | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                    16u,  nullptr,  nullptr  },
        { "f32",    VEX_PRIM_FLOAT | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                    32u,  "float",  "float"  },
        { "f64",    VEX_PRIM_FLOAT | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                    64u,  "float",  "double" },
        { "bool",   VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                                     0u,   "bool",   "bool"   },
        { "utf8",   VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                                     8u,   nullptr,  nullptr  },
        { "string", VEX_PRIM_RESERVED,                                                             0u,   nullptr,  nullptr  },
        { "range",  VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                                     0u,   nullptr,  nullptr  },
        { "any",    VEX_PRIM_RESERVED,                                                             0u,   nullptr,  nullptr  },
        { "enum",   VEX_PRIM_RESERVED,                                                             0u,   nullptr,  nullptr  },
        { "fix64",  VEX_PRIM_FIXED | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                    64u,  "long",     "int64_t" },
        { "fix128", VEX_PRIM_FIXED | VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                    128u, "long2",    "i64vec2" },
        { "range",  VEX_PRIM_NON_NULLABLE | VEX_PRIM_RESERVED,                                     128u, "long2",    "i64vec2" }
    };
    bytes count = sizeof(table) / sizeof(table[0]);
    for (bytes i = 0u; i < count; i++) {
        if (VexStr_equalsC(name, table[i].name)) {
            return &table[i];
        }
    }
    return nullptr;
}

bool vex_prim_has_flag(VexStr name, u32 flag)
{
    readonly VexPrimMeta *m = vex_prim_find(name);
    if (!m) {
        return false;
    }
    return ((*m).flags & flag) != 0u;
}

bool vex_prim_is_reserved(VexStr name)
{
    return vex_prim_has_flag(name, VEX_PRIM_RESERVED);
}

bool vex_prim_is_int(VexStr name)
{
    return vex_prim_has_flag(name, VEX_PRIM_INT);
}

bool vex_prim_is_unsigned(VexStr name)
{
    return vex_prim_has_flag(name, VEX_PRIM_UNSIGNED);
}

bool vex_prim_is_float(VexStr name)
{
    return vex_prim_has_flag(name, VEX_PRIM_FLOAT);
}

bool vex_prim_is_vec(VexStr name)
{
    return vex_prim_has_flag(name, VEX_PRIM_VEC);
}

bool vex_prim_is_mat(VexStr name)
{
    return vex_prim_has_flag(name, VEX_PRIM_MAT);
}

bool vex_prim_is_non_nullable_scalar(VexStr name)
{
    return vex_prim_has_flag(name, VEX_PRIM_NON_NULLABLE);
}

bool vex_prim_is_bits(VexStr name)
{
    return vex_prim_has_flag(name, VEX_PRIM_BITS);
}

bool vex_prim_is_fixed(VexStr name)
{
    return vex_prim_has_flag(name, VEX_PRIM_FIXED);
}

static bool vex_prim_parse_varutf_cap(VexStr name, string prefix, bytes prefixLen, u32 *outCap)
{
    if (name.len <= prefixLen || memcmp(name.data, prefix, prefixLen) != 0) {
        return false;
    }
    u64 cap = 0u;
    for (bytes i = prefixLen; i < name.len; i++) {
        char ch = name.data[i];
        if (ch < '0' || ch > '9') {
            return false;
        }
        cap = cap * 10u + (u64)(ch - '0');
        if (cap > 65535u) {
            return false;
        }
    }
    if (cap == 0u) {
        return false;
    }
    if (outCap) {
        *outCap = (u32) cap;
    }
    return true;
}

bool vex_prim_is_varutf8(VexStr name, u32 *outCap)
{
    if (VexStr_equalsC(name, "str256")) {
        if (outCap) {
            *outCap = 32u;
        }
        return true;
    }
    if (VexStr_equalsC(name, "str512")) {
        if (outCap) {
            *outCap = 64u;
        }
        return true;
    }
    return vex_prim_parse_varutf_cap(name, "varutf8_", 8u, outCap);
}

bool vex_prim_is_varutf16(VexStr name, u32 *outCap)
{
    return vex_prim_parse_varutf_cap(name, "varutf16_", 9u, outCap);
}

bool vex_prim_is_varutf(VexStr name, u32 *outCap, bool *outIs16)
{
    if (vex_prim_is_varutf8(name, outCap)) {
        if (outIs16) { *outIs16 = false; }
        return true;
    }
    if (vex_prim_is_varutf16(name, outCap)) {
        if (outIs16) { *outIs16 = true; }
        return true;
    }
    return false;
}

bool vex_prim_is_rect(VexStr name)
{
    return vex_prim_has_flag(name, VEX_PRIM_RECT);
}

bool vex_prim_is_numeric_scalar(VexStr name)
{
    readonly VexPrimMeta *m = vex_prim_find(name);
    if (!m) {
        return false;
    }
    u32 mask = VEX_PRIM_INT | VEX_PRIM_FLOAT | VEX_PRIM_FIXED;
    return ((*m).flags & mask) != 0u;
}

bool vex_prim_decode_math_type(VexStr name, VexStr genericArg,
                               char *outKind, u32 *outDim, VexStr *outElem)
{
    char kind = 0;
    u32 dim = 0u;
    VexStr elem;
    elem.data = nullptr;
    elem.len = 0u;
    if (VexStr_equalsC(name, "vec2") || VexStr_equalsC(name, "Vec2")) {
        kind = 'v';
        dim = 2u;
        elem = genericArg;
    } else if (VexStr_equalsC(name, "vec3") || VexStr_equalsC(name, "Vec3")) {
        kind = 'v';
        dim = 3u;
        elem = genericArg;
    } else if (VexStr_equalsC(name, "vec4") || VexStr_equalsC(name, "Vec4")) {
        kind = 'v';
        dim = 4u;
        elem = genericArg;
    } else if (VexStr_equalsC(name, "mat2") || VexStr_equalsC(name, "Mat2")) {
        kind = 'm';
        dim = 2u;
        elem = genericArg;
    } else if (VexStr_equalsC(name, "mat3") || VexStr_equalsC(name, "Mat3")) {
        kind = 'm';
        dim = 3u;
        elem = genericArg;
    } else if (VexStr_equalsC(name, "mat4") || VexStr_equalsC(name, "Mat4")) {
        kind = 'm';
        dim = 4u;
        elem = genericArg;
    } else if (VexStr_equalsC(name, "rect") || VexStr_equalsC(name, "Rect")) {
        kind = 'r';
        dim = 4u;
        elem = genericArg;
    } else if (name.len > 5u && memcmp(name.data, "Vec", 3u) == 0 &&
               (name.data[3] == '2' || name.data[3] == '3' || name.data[3] == '4') &&
               name.data[4] == '_') {
        kind = 'v';
        dim = (u32)(name.data[3] - '0');
        elem = VexStr_fromParts(name.data + 5u, name.len - 5u);
    } else if (name.len > 5u && memcmp(name.data, "Mat", 3u) == 0 &&
               (name.data[3] == '2' || name.data[3] == '3' || name.data[3] == '4') &&
               name.data[4] == '_') {
        kind = 'm';
        dim = (u32)(name.data[3] - '0');
        elem = VexStr_fromParts(name.data + 5u, name.len - 5u);
    } else if (name.len > 5u && memcmp(name.data, "Rect_", 5u) == 0) {
        kind = 'r';
        dim = 4u;
        elem = VexStr_fromParts(name.data + 5u, name.len - 5u);
    }
    if (kind == 0) {
        return false;
    }
    if (outKind) {
        *outKind = kind;
    }
    if (outDim) {
        *outDim = dim;
    }
    if (outElem) {
        *outElem = elem;
    }
    return true;
}

u32 vex_prim_int_bit_width(VexStr name)
{
    readonly VexPrimMeta *m = vex_prim_find(name);
    if (!m || ((*m).flags & VEX_PRIM_FLOAT) != 0u) {
        return 0u;
    }
    return (*m).bits;
}
