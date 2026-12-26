#include "vex_vm.h"
#include "vex_vm_host.h"
#include "vex_jit_arm64.h"
#include "vex_crypto.h"
#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

static VexVmCompileSourceFn s_compileSourceFn = nullptr;
static VexVmDynLibEntry s_dynLibs[64];
static u32 s_dynLibCount = 0u;
static VexVmDynSymEntry s_dynSyms[256];
static u32 s_dynSymCount = 0u;
static VexVmCompileFileFn   s_compileFileFn   = nullptr;
static VexVmFreeBytesFn     s_freeBytesFn     = nullptr;

void vex_vm_set_source_compiler(VexVmCompileSourceFn srcFn,
                                VexVmCompileFileFn fileFn,
                                VexVmFreeBytesFn freeFn)
{
    s_compileSourceFn = srcFn;
    s_compileFileFn = fileFn;
    s_freeBytesFn = freeFn;
}

bool vex_vm_compile_vex_file(const char *path, u8 **outBytes, bytes *outLen)
{
    if (!s_compileFileFn || !path || !outBytes || !outLen) {
        return false;
    }
    uint8_t *raw = nullptr;
    size_t rawLen = 0u;
    char errBuf[256];
    errBuf[0] = '\0';
    if (!s_compileFileFn(path, false, &raw, &rawLen, errBuf, sizeof(errBuf)) || !raw || rawLen == 0u) {
        return false;
    }
    *outBytes = (u8 *) raw;
    *outLen = (bytes) rawLen;
    return true;
}

fn vex_vm_free_compiled_bytes(u8 *buf)
{
    if (buf && s_freeBytesFn) {
        s_freeBytesFn((uint8_t *) buf);
    }
}

static fn vex_vm_set_last_error(VexVmThread *t, const char * msg)
{
    if (!t) {
        return;
    }
    if (!msg) {
        (*t).lastError[0] = '\0';
        return;
    }
    snprintf((*t).lastError, sizeof((*t).lastError), "%s", msg);
}

static const char * vex_vm_dup_cstr(VexArena *arena, const char * s)
{
    if (!s || s[0] == '\0') {
        return "";
    }
    bytes len = strlen(s);
    u64 handleId = 0u;
    utf8 *buf = (utf8 *) vex_arena_try_alloc(arena, 0x564D0002ULL, len + 1u, &handleId);
    if (!buf) {
        return "";
    }
    memcpy(buf, s, len + 1u);
    return buf;
}

#define VEX_VM_MAX_ARGS     64u
#define VEX_VM_MAX_DEPTH    256u
#define VEX_VM_MAX_DEPS     4096u
#define VEX_VM_MAX_NAMES    65536u
#define VEX_VM_MAX_FIELDS   16384u
#define VEX_VM_MAX_MODVARS  16384u
#define VEX_VM_MAX_SHADERS  4096u
#define VEX_VM_MAX_METHODS  16384u
#define VEX_VM_MAX_INSTRS   1048576u
#define VEX_VM_MAX_LABELS   65536u
#define VEX_VM_CAP_EXIT     77
#define VEX_VM_ARENA_BYTES  ((bytes) 64u * 1024u * 1024u)
#define VEX_VM_ARENA_PAGES  ((bytes) 4096u)

static void *vex_vm_arena_zalloc(VexArena *arena, bytes count, bytes elemSize)
{
    if (count == 0u || elemSize == 0u) {
        return nullptr;
    }
    if (count > SIZE_MAX / elemSize) {
        return nullptr;
    }
    bytes total = count * elemSize;
    u64 handleId = 0u;
    void *ptr = vex_arena_try_alloc(arena, 0x564D0001ULL, total, &handleId);
    if (!ptr) {
        return nullptr;
    }
    memset(ptr, 0, total);
    return ptr;
}

bool vex_vm_register_host_fn(VexVmThread *t, const char * name, VexVmHostCallback cb, void *ud)
{
    if (!t || !name || name[0] == '\0' || !cb) {
        return false;
    }
    for (u32 i = 0u; i < (*t).hostFnCount; i++) {
        if (vex_cstr_eq((*t).hostFns[i].name, name)) {
            (*t).hostFns[i].cb = cb;
            (*t).hostFns[i].ud = ud;
            return true;
        }
    }
    if ((*t).hostFnCount >= (*t).hostFnCap) {
        u32 nextCap = (*t).hostFnCap > 0u ? (*t).hostFnCap * 2u : 16u;
        VexVmHostFnEntry *nextArr = (VexVmHostFnEntry *) vex_vm_arena_zalloc(
            (*t).arena, (bytes) nextCap, sizeof(VexVmHostFnEntry));
        if (!nextArr) {
            return false;
        }
        if ((*t).hostFns && (*t).hostFnCount > 0u) {
            memcpy(nextArr, (*t).hostFns, (bytes) (*t).hostFnCount * sizeof(VexVmHostFnEntry));
        }
        (*t).hostFns = nextArr;
        (*t).hostFnCap = nextCap;
    }
    u32 idx = (*t).hostFnCount;
    (*t).hostFns[idx].name = vex_vm_dup_cstr((*t).arena, name);
    (*t).hostFns[idx].cb = cb;
    (*t).hostFns[idx].ud = ud;
    (*t).hostFnCount = idx + 1u;
    return true;
}

static u8 vex_vm_rd_u8(VexVmReader *rd)
{
    if ((*rd).hadError || (*rd).pos >= (*rd).len) {
        (*rd).hadError = true;
        return 0u;
    }
    u8 v = (*rd).data[(*rd).pos];
    (*rd).pos = (*rd).pos + 1u;
    return v;
}

static u16 vex_vm_rd_u16(VexVmReader *rd)
{
    if ((*rd).hadError || (*rd).len - (*rd).pos < 2u) {
        (*rd).hadError = true;
        return 0u;
    }
    u16 b0 = (u16) (*rd).data[(*rd).pos];
    u16 b1 = (u16) (*rd).data[(*rd).pos + 1u];
    (*rd).pos = (*rd).pos + 2u;
    return (u16) (b0 | (u16) (b1 << 8u));
}

static u32 vex_vm_rd_u32(VexVmReader *rd)
{
    if ((*rd).hadError || (*rd).len - (*rd).pos < 4u) {
        (*rd).hadError = true;
        return 0u;
    }
    u32 v = 0u;
    for (u32 i = 0u; i < 4u; i++) {
        v = v | ((u32) (*rd).data[(*rd).pos + i] << (i * 8u));
    }
    (*rd).pos = (*rd).pos + 4u;
    return v;
}

static u64 vex_vm_rd_u64(VexVmReader *rd)
{
    if ((*rd).hadError || (*rd).len - (*rd).pos < 8u) {
        (*rd).hadError = true;
        return 0u;
    }
    u64 v = 0u;
    for (u32 i = 0u; i < 8u; i++) {
        v = v | ((u64) (*rd).data[(*rd).pos + i] << (i * 8u));
    }
    (*rd).pos = (*rd).pos + 8u;
    return v;
}

static const char * vex_vm_rd_str(VexVmReader *rd, bytes *outLen)
{
    if (outLen) {
        *outLen = 0u;
    }
    u32 n = vex_vm_rd_u32(rd);
    if ((*rd).hadError || (bytes) n > (*rd).len - (*rd).pos) {
        (*rd).hadError = true;
        return "";
    }
    char *buf = (char *) vex_vm_arena_zalloc((*rd).arena, (bytes) n + 1u, 1u);
    if (!buf) {
        (*rd).hadError = true;
        return "";
    }
    if (n > 0u) {
        memcpy(buf, (*rd).data + (*rd).pos, (bytes) n);
    }
    buf[n] = '\0';
    (*rd).pos = (*rd).pos + (bytes) n;
    if (outLen) {
        *outLen = (bytes) n;
    }
    return (const char *) buf;
}

static const char * vex_vm_name_str(const VexVmUnit *unit, u16 idx)
{
    if (!unit || (u32) idx >= (*unit).nameCount || !(*unit).names[idx].text) {
        return "";
    }
    return (*unit).names[idx].text;
}

static bool vex_vm_is_float_type(const char * t)
{
    if (!t || t[0] == '\0') {
        return false;
    }
    return vex_cstr_eq(t, "f64") || vex_cstr_eq(t, "f32") ||
           vex_cstr_eq(t, "f16") || vex_cstr_eq(t, "b16");
}

static bool vex_vm_is_unsigned_type(const char * t)
{
    if (!t || t[0] == '\0') {
        return false;
    }
    return vex_cstr_eq(t, "u8") || vex_cstr_eq(t, "u16") ||
           vex_cstr_eq(t, "u32") || vex_cstr_eq(t, "u64") ||
           vex_cstr_eq(t, "u128") || vex_cstr_eq(t, "bytes") ||
           vex_cstr_eq(t, "bit1") || vex_cstr_eq(t, "bit2") ||
           vex_cstr_eq(t, "bit4") || vex_cstr_eq(t, "bit8") ||
           vex_cstr_eq(t, "bit16") || vex_cstr_eq(t, "bit32") ||
           vex_cstr_eq(t, "bit64") || vex_cstr_eq(t, "rgba8");
}

static bool vex_vm_is_fix64_type(const char * t)
{
    return t && vex_cstr_eq(t, "fix64");
}

static bool vex_vm_is_bool_type(const char * t)
{
    if (!t || t[0] == '\0') {
        return false;
    }
    return vex_cstr_eq(t, "bool");
}

static bool vex_vm_is_string_type(const char * t)
{
    if (!t || t[0] == '\0') {
        return false;
    }
    return vex_cstr_eq(t, "string") || vex_cstr_eq(t, "str") ||
           vex_cstr_eq(t, "str256") || vex_cstr_eq(t, "str512");
}

#define VEX_VM_RK_UNSIGNED       0x01u
#define VEX_VM_RK_FLOAT          0x02u
#define VEX_VM_RK_FIX64          0x04u
#define VEX_VM_RK_STRING         0x08u
#define VEX_VM_RK_SLICE          0x10u
#define VEX_VM_RK_F32            0x20u
#define VEX_VM_RK_ANY            0x40u
#define VEX_VM_RK_UNSIGNED_FIELD 0x80u

enum {
    VEX_VM_CK_I64   = 0u,
    VEX_VM_CK_U64   = 1u,
    VEX_VM_CK_I8    = 2u,
    VEX_VM_CK_I16   = 3u,
    VEX_VM_CK_I32   = 4u,
    VEX_VM_CK_U8    = 5u,
    VEX_VM_CK_U16   = 6u,
    VEX_VM_CK_U32   = 7u,
    VEX_VM_CK_BIT1  = 8u,
    VEX_VM_CK_BIT2  = 9u,
    VEX_VM_CK_BIT4  = 10u,
    VEX_VM_CK_BOOL  = 11u,
    VEX_VM_CK_F64   = 12u,
    VEX_VM_CK_F32   = 13u,
    VEX_VM_CK_FIX64 = 14u
};

/**
 * Classifies a virtual register type name and flags into a 1-byte fast dispatch bitmask.
 * @param tn    null-terminated Vex type name
 * @param flags VEX_CREG_* flags
 * @return bitmask of VEX_VM_RK_* flags
 */
static u8 vex_vm_classify_reg_kind(const char *tn, u8 flags)
{
    u8 rk = 0u;
    if ((flags & VEX_CREG_SLICE) != 0u) {
        rk = (u8) (rk | VEX_VM_RK_SLICE);
    }
    if (!tn || tn[0] == '\0') {
        return rk;
    }
    if (vex_vm_is_unsigned_type(tn)) {
        rk = (u8) (rk | VEX_VM_RK_UNSIGNED | VEX_VM_RK_UNSIGNED_FIELD);
    } else if (vex_cstr_eq(tn, "utf8") || vex_cstr_eq(tn, "bool")) {
        rk = (u8) (rk | VEX_VM_RK_UNSIGNED_FIELD);
    }
    if (vex_vm_is_float_type(tn)) {
        rk = (u8) (rk | VEX_VM_RK_FLOAT);
        if (vex_cstr_eq(tn, "f32")) {
            rk = (u8) (rk | VEX_VM_RK_F32);
        }
    } else if (vex_cstr_eq(tn, "float")) {
        rk = (u8) (rk | VEX_VM_RK_F32);
    }
    if (vex_vm_is_fix64_type(tn)) {
        rk = (u8) (rk | VEX_VM_RK_FIX64);
    }
    if (vex_vm_is_string_type(tn)) {
        rk = (u8) (rk | VEX_VM_RK_STRING);
    }
    if (vex_cstr_eq(tn, "any")) {
        rk = (u8) (rk | VEX_VM_RK_ANY);
    }
    return rk;
}

/**
 * Classifies a Vex type name into a compact cast-kind tag for zero-strcmp casts.
 * @param tn null-terminated Vex type name
 * @return VEX_VM_CK_* tag
 */
static u8 vex_vm_classify_cast_kind(const char *tn)
{
    if (!tn || tn[0] == '\0') {
        return VEX_VM_CK_I64;
    }
    if (vex_vm_is_fix64_type(tn)) {
        return VEX_VM_CK_FIX64;
    }
    if (vex_cstr_eq(tn, "f32")) {
        return VEX_VM_CK_F32;
    }
    if (vex_vm_is_float_type(tn)) {
        return VEX_VM_CK_F64;
    }
    if (vex_vm_is_bool_type(tn)) {
        return VEX_VM_CK_BOOL;
    }
    if (vex_vm_is_unsigned_type(tn)) {
        if (vex_cstr_eq(tn, "bit1")) { return VEX_VM_CK_BIT1; }
        if (vex_cstr_eq(tn, "bit2")) { return VEX_VM_CK_BIT2; }
        if (vex_cstr_eq(tn, "bit4")) { return VEX_VM_CK_BIT4; }
        if (vex_cstr_eq(tn, "u8") || vex_cstr_eq(tn, "bit8")) { return VEX_VM_CK_U8; }
        if (vex_cstr_eq(tn, "u16") || vex_cstr_eq(tn, "bit16")) { return VEX_VM_CK_U16; }
        if (vex_cstr_eq(tn, "u32") || vex_cstr_eq(tn, "bit32") || vex_cstr_eq(tn, "rgba8")) { return VEX_VM_CK_U32; }
        return VEX_VM_CK_U64;
    }
    if (vex_cstr_eq(tn, "i8")) { return VEX_VM_CK_I8; }
    if (vex_cstr_eq(tn, "i16")) { return VEX_VM_CK_I16; }
    if (vex_cstr_eq(tn, "i32")) { return VEX_VM_CK_I32; }
    return VEX_VM_CK_I64;
}

/**
 * Converts a VM register value to f64 using its precomputed register kind mask.
 * @param rk precomputed VEX_VM_RK_* mask
 * @param v  register value
 * @return f64 numeric value
 */
static inline f64 vex_vm_val_as_f64_rk(u8 rk, VexVmVal v)
{
    if ((rk & VEX_VM_RK_FLOAT) != 0u) {
        return v.f;
    }
    if ((rk & VEX_VM_RK_UNSIGNED) != 0u) {
        return (f64) v.u;
    }
    return (f64) v.i;
}

/**
 * Executes a zero-strcmp scalar cast using precomputed register cast-kind tags.
 * @param dstCk  destination VEX_VM_CK_* tag
 * @param srcCk  source VEX_VM_CK_* tag
 * @param srcVal source register value
 * @param outDst destination register slot
 */
static inline fn vex_vm_do_cast_fast(u8 dstCk, u8 srcCk, VexVmVal srcVal, VexVmVal *outDst)
{
    if (dstCk <= VEX_VM_CK_U64 && srcCk <= VEX_VM_CK_BIT4) {
        (*outDst).u = srcVal.u;
        return;
    }
    memset(outDst, 0, sizeof(VexVmVal));
    bool dstF = (dstCk == VEX_VM_CK_F64 || dstCk == VEX_VM_CK_F32);
    bool srcF = (srcCk == VEX_VM_CK_F64 || srcCk == VEX_VM_CK_F32);
    bool dstU = (dstCk == VEX_VM_CK_U64 || (dstCk >= VEX_VM_CK_U8 && dstCk <= VEX_VM_CK_BIT4));
    bool srcU = (srcCk == VEX_VM_CK_U64 || (srcCk >= VEX_VM_CK_U8 && srcCk <= VEX_VM_CK_BIT4));
    bool dstQ = (dstCk == VEX_VM_CK_FIX64);
    bool srcQ = (srcCk == VEX_VM_CK_FIX64);
    if (dstQ && !srcQ) {
        if (srcF) {
            (*outDst).i = vex_fix64_from_f64(srcVal.f);
        } else if (srcU) {
            (*outDst).i = vex_fix64_from_i64((i64) srcVal.u);
        } else {
            (*outDst).i = vex_fix64_from_i64(srcVal.i);
        }
        return;
    }
    if (srcQ && !dstQ) {
        if (dstF) {
            f64 fv = vex_fix64_to_f64(srcVal.i);
            (*outDst).f = (dstCk == VEX_VM_CK_F32) ? (f64) ((f32) fv) : fv;
            return;
        }
        if (dstCk == VEX_VM_CK_BOOL) {
            (*outDst).b = (srcVal.i != 0);
            return;
        }
        i64 whole = vex_fix64_to_i64(srcVal.i);
        if (dstU) {
            (*outDst).u = (u64) whole;
        } else {
            (*outDst).i = whole;
        }
        return;
    }
    if (dstF) {
        f64 fv = srcF ? srcVal.f : (srcU ? (f64) srcVal.u : (f64) srcVal.i);
        (*outDst).f = (dstCk == VEX_VM_CK_F32) ? (f64) ((f32) fv) : fv;
        return;
    }
    if (dstU) {
        u64 uv = srcF ? (u64) srcVal.f : srcVal.u;
        if (dstCk == VEX_VM_CK_BIT1) { uv = uv & 1u; }
        else if (dstCk == VEX_VM_CK_BIT2) { uv = uv & 3u; }
        else if (dstCk == VEX_VM_CK_BIT4) { uv = uv & 15u; }
        else if (dstCk == VEX_VM_CK_U8) { uv = (u64) ((u8) uv); }
        else if (dstCk == VEX_VM_CK_U16) { uv = (u64) ((u16) uv); }
        else if (dstCk == VEX_VM_CK_U32) { uv = (u64) ((u32) uv); }
        (*outDst).u = uv;
        return;
    }
    if (dstCk == VEX_VM_CK_BOOL) {
        (*outDst).b = (srcF ? (srcVal.f != 0.0) : (srcVal.u != 0u));
        return;
    }
    i64 iv = srcF ? (i64) srcVal.f : (srcU ? (i64) srcVal.u : srcVal.i);
    if (dstCk == VEX_VM_CK_I8) { iv = (i64) ((i8) iv); }
    else if (dstCk == VEX_VM_CK_I16) { iv = (i64) ((i16) iv); }
    else if (dstCk == VEX_VM_CK_I32) { iv = (i64) ((i32) iv); }
    (*outDst).i = iv;
}

static const char * vex_vm_reg_type_name(const VexVmUnit *unit, const VexVmMethod *cm, u16 reg)
{
    if (!unit || !cm || reg >= (*cm).regCount || !(*cm).regTypes) {
        return "";
    }
    return vex_vm_name_str(unit, (*cm).regTypes[reg].typeIdx);
}

static bool vex_vm_reg_is_transient(const VexVmMethod *cm, u16 reg)
{
    if (!cm || reg >= (*cm).regCount || !(*cm).regTypes) {
        return false;
    }
    return ((*cm).regTypes[reg].flags & VEX_CREG_TRANSIENT) != 0u;
}

static f64 vex_vm_bits_to_f64(u64 bits)
{
    f64 out = 0.0;
    memcpy(&out, &bits, sizeof(out));
    return out;
}

static u64 vex_vm_f64_to_bits(f64 v)
{
    u64 out = 0u;
    memcpy(&out, &v, sizeof(out));
    return out;
}

static bool vex_vm_str_eq_ci(VexString a, VexString b)
{
    if (a.len != b.len) {
        return false;
    }
    if (a.len == 0u || a.ptr == b.ptr) {
        return true;
    }
    if (!a.ptr || !b.ptr) {
        return false;
    }
    for (bytes i = 0u; i < a.len; i = i + 1u) {
        u8 ca = (u8) a.ptr[i];
        u8 cb = (u8) b.ptr[i];
        if (ca >= 'A' && ca <= 'Z') {
            ca = (u8) (ca + ('a' - 'A'));
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = (u8) (cb + ('a' - 'A'));
        }
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

bool vex_vm_check_cap_gate(VexVmThread *t, u64 requiredCaps, const char * scope)
{
    if (vex_cap_allows((*t).caps, requiredCaps)) {
        return true;
    }
    u64 enabled = (*t).caps ? (*(*t).caps).enabledCaps : 0u;
    fprintf(stderr,
            "[VEX-CAP-DENIED] %s requires caps=0x%016llx, host granted=0x%016llx\n",
            scope ? scope : "unit",
            (unsigned long long) requiredCaps,
            (unsigned long long) enabled);
    (*t).denied = true;
    (*t).exitCode = VEX_VM_CAP_EXIT;
    return false;
}

static u16 vex_vm_class_tag16(const char *name)
{
    if (!name || name[0] == '\0') {
        return 1u;
    }
    u32 h = 2166136261u;
    for (bytes i = 0u; name[i] != '\0'; i++) {
        h = h ^ (u32) (u8) name[i];
        h = h * 16777619u;
    }
    u16 tag = (u16) ((h >> 16u) ^ (h & 0xFFFFu));
    return tag != 0u ? tag : 1u;
}

static VexVmUnit *vex_vm_find_unit_by_name(const VexVmThread *t, const char *clsName)
{
    if (!t || !clsName || clsName[0] == '\0') {
        return nullptr;
    }
    if ((*t).unit && (((*(*t).unit).className && vex_cstr_eq((*(*t).unit).className, clsName)) ||
                      ((*(*t).unit).symbolPrefix && vex_cstr_eq((*(*t).unit).symbolPrefix, clsName)))) {
        return (*t).unit;
    }
    if ((*t).extraUnits) {
        for (u32 ui = 0u; ui < (*t).extraUnitCount; ui++) {
            VexVmUnit *cand = (*t).extraUnits[ui];
            if (!cand) {
                continue;
            }
            if (((*cand).className && vex_cstr_eq((*cand).className, clsName)) ||
                ((*cand).symbolPrefix && vex_cstr_eq((*cand).symbolPrefix, clsName))) {
                return cand;
            }
        }
    }
    return nullptr;
}

static bool vex_vm_unit_inherits_from(const VexVmThread *t, const VexVmUnit *sub, const char *baseName)
{
    if (!t || !sub || !baseName || baseName[0] == '\0') {
        return false;
    }
    const VexVmUnit *cur = sub;
    for (u32 hop = 0u; cur && hop < 16u; hop++) {
        if (((*cur).className && vex_cstr_eq((*cur).className, baseName)) ||
            ((*cur).symbolPrefix && vex_cstr_eq((*cur).symbolPrefix, baseName))) {
            return true;
        }
        if ((*cur).parentTypeIdx == 0u) {
            break;
        }
        const char *pn = vex_vm_name_str(cur, (*cur).parentTypeIdx);
        if (!pn || pn[0] == '\0') {
            break;
        }
        cur = vex_vm_find_unit_by_name(t, pn);
    }
    return false;
}

static VexVmUnit *vex_vm_find_unit_by_tag(const VexVmThread *t, u16 tag, const char *baseName)
{
    if (!t || tag == 0u || !baseName || baseName[0] == '\0') {
        return nullptr;
    }
    if ((*t).unit && (*(*t).unit).className &&
        vex_vm_class_tag16((*(*t).unit).className) == tag &&
        vex_vm_unit_inherits_from(t, (*t).unit, baseName)) {
        return (*t).unit;
    }
    if ((*t).extraUnits) {
        for (u32 ui = 0u; ui < (*t).extraUnitCount; ui++) {
            VexVmUnit *cand = (*t).extraUnits[ui];
            if (!cand || !(*cand).className) {
                continue;
            }
            if (vex_vm_class_tag16((*cand).className) == tag &&
                vex_vm_unit_inherits_from(t, cand, baseName)) {
                return cand;
            }
        }
    }
    return nullptr;
}

const VexVmMethod *vex_vm_find_method(const VexVmUnit *unit, const char * name)
{
    if (!unit || !name) {
        return nullptr;
    }
    for (u32 i = 0u; i < (*unit).methodCount; i++) {
        const char * mn = vex_vm_name_str(unit, (*unit).methods[i].nameIdx);
        if (vex_cstr_eq(mn, name)) {
            return &(*unit).methods[i];
        }
    }
    return nullptr;
}

static bytes vex_vm_type_size_bytes(const char * t, bool isSlice)
{
    if (isSlice) {
        return sizeof(VexVmSliceVal);
    }
    if (vex_cstr_eq(t, "i8") || vex_cstr_eq(t, "u8") || vex_cstr_eq(t, "bool") ||
        vex_cstr_eq(t, "utf8") || vex_cstr_eq(t, "bit1") || vex_cstr_eq(t, "bit2") ||
        vex_cstr_eq(t, "bit4") || vex_cstr_eq(t, "bit8")) {
        return 1u;
    }
    if (vex_cstr_eq(t, "i16") || vex_cstr_eq(t, "u16") || vex_cstr_eq(t, "f16") ||
        vex_cstr_eq(t, "b16") || vex_cstr_eq(t, "bit16")) {
        return 2u;
    }
    if (vex_cstr_eq(t, "i32") || vex_cstr_eq(t, "u32") || vex_cstr_eq(t, "f32") ||
        vex_cstr_eq(t, "rgba8") || vex_cstr_eq(t, "bit32")) {
        return 4u;
    }
    if (vex_cstr_eq(t, "string") || vex_cstr_eq(t, "str")) {
        return sizeof(VexString);
    }
    if (vex_cstr_eq(t, "color") || vex_cstr_eq(t, "VexColor") ||
        vex_cstr_eq(t, "i128") || vex_cstr_eq(t, "u128")) {
        return 16u;
    }
    if (vex_cstr_eq(t, "Field") || vex_cstr_eq(t, "Class") || vex_cstr_eq(t, "Type") || vex_cstr_eq(t, "Function")) {
        return sizeof(VexVmHandleVal);
    }
    if (vex_cstr_eq(t, "any") || vex_cstr_eq(t, "VexAny")) {
        return sizeof(VexAny);
    }
    return 8u;
}

static bool vex_vm_build_labels(VexArena *arena, VexVmMethod *cm)
{
    u32 maxLbl = 0u;
    bool hasLbl = false;
    for (u32 k = 0u; k < (*cm).instrCount; k++) {
        if ((*cm).instrs[k].op == VEX_OP_LABEL_VAL) {
            u32 lid = (u32) (*cm).instrs[k].dst;
            if (lid >= VEX_VM_MAX_LABELS) {
                return false;
            }
            if (!hasLbl || lid > maxLbl) {
                maxLbl = lid;
                hasLbl = true;
            }
        }
    }
    if (!hasLbl) {
        (*cm).labelPcs = nullptr;
        (*cm).labelCount = 0u;
        return true;
    }
    u32 count = maxLbl + 1u;
    u32 *table = (u32 *) vex_vm_arena_zalloc(arena, (bytes) count, sizeof(u32));
    if (!table) {
        return false;
    }
    for (u32 i = 0u; i < count; i++) {
        table[i] = UINT32_MAX;
    }
    for (u32 k = 0u; k < (*cm).instrCount; k++) {
        if ((*cm).instrs[k].op == VEX_OP_LABEL_VAL) {
            u32 lid = (u32) (*cm).instrs[k].dst;
            table[lid] = k;
        }
    }
    (*cm).labelPcs = table;
    (*cm).labelCount = count;
    return true;
}

static u8 vex_vm_verify_kind(const VexVmUnit *unit, const VexVmMethod *cm, u16 reg)
{
    if (!cm || reg >= (*cm).regCount || !(*cm).regTypes) {
        return 0u;
    }
    u8 fl = (*cm).regTypes[reg].flags;
    if ((fl & VEX_CREG_SLICE) != 0u) {
        return 4u;
    }
    if ((fl & VEX_CREG_SECURE) != 0u || (fl & VEX_CREG_TRANSIENT) != 0u) {
        return 6u;
    }
    const char * tn = vex_vm_name_str(unit, (*cm).regTypes[reg].typeIdx);
    if (!tn || tn[0] == '\0' || vex_cstr_eq(tn, "void") || vex_cstr_eq(tn, "fn")) {
        return 0u;
    }
    if (vex_vm_is_float_type(tn)) {
        return 3u;
    }
    if (vex_vm_is_string_type(tn)) {
        return 2u;
    }
    if (vex_vm_is_unsigned_type(tn) || vex_vm_is_bool_type(tn) || vex_cstr_eq(tn, "utf8")) {
        return 1u;
    }
    if (vex_cstr_eq(tn, "i8") || vex_cstr_eq(tn, "i16") || vex_cstr_eq(tn, "i32") ||
        vex_cstr_eq(tn, "i64") || vex_cstr_eq(tn, "i128") || vex_cstr_eq(tn, "char") ||
        vex_cstr_eq(tn, "enum") || vex_cstr_eq(tn, "fix64") || vex_cstr_eq(tn, "fix128")) {
        return 0u;
    }
    if (vex_cstr_eq(tn, "range") || vex_cstr_eq(tn, "Range") || vex_cstr_eq(tn, "array")) {
        return 4u;
    }
    if (vex_cstr_eq(tn, "color") || vex_cstr_eq(tn, "rgba8") || vex_cstr_eq(tn, "any") ||
        vex_cstr_eq(tn, "atomic") || vex_cstr_eq(tn, "maybe") ||
        vex_cstr_eq(tn, "probable") || vex_cstr_eq(tn, "future") || vex_cstr_eq(tn, "sync") ||
        vex_cstr_eq(tn, "reactive") || vex_cstr_eq(tn, "lazy") || vex_cstr_eq(tn, "mail") ||
        vex_cstr_eq(tn, "secure") || vex_cstr_eq(tn, "transient") || vex_cstr_eq(tn, "paged") || vex_cstr_eq(tn, "coexist") ||
        vex_cstr_eq(tn, "virtual") ||
        vex_cstr_eq(tn, "vec2") || vex_cstr_eq(tn, "vec3") || vex_cstr_eq(tn, "vec4") ||
        vex_cstr_eq(tn, "mat2") || vex_cstr_eq(tn, "mat3") || vex_cstr_eq(tn, "mat4") ||
        vex_cstr_eq(tn, "rect") ||
        vex_cstr_eq(tn, "vec2f") || vex_cstr_eq(tn, "vec3f") || vex_cstr_eq(tn, "vec4f") ||
        vex_cstr_eq(tn, "vec2d") || vex_cstr_eq(tn, "vec3d") || vex_cstr_eq(tn, "vec4d") ||
        vex_cstr_eq(tn, "vec2i") || vex_cstr_eq(tn, "vec3i") || vex_cstr_eq(tn, "vec4i") ||
        vex_cstr_eq(tn, "vec2u") || vex_cstr_eq(tn, "vec3u") || vex_cstr_eq(tn, "vec4u") ||
        vex_cstr_eq(tn, "vec2q") || vex_cstr_eq(tn, "vec3q") || vex_cstr_eq(tn, "vec4q") ||
        vex_cstr_eq(tn, "mat2f") || vex_cstr_eq(tn, "mat3f") || vex_cstr_eq(tn, "mat4f") ||
        vex_cstr_eq(tn, "mat2d") || vex_cstr_eq(tn, "mat3d") || vex_cstr_eq(tn, "mat4d")) {
        return 7u;
    }
    return 5u;
}

static bool vex_vm_reg_ok(const VexVmMethod *cm, u16 reg)
{
    return reg < (*cm).regCount;
}

static bool vex_vm_validate_method(VexVmUnit *unit, VexVmMethod *cm, const char * source)
{
    if ((u32) (*cm).nameIdx >= (*unit).nameCount || (u32) (*cm).retTypeIdx >= (*unit).nameCount) {
        fprintf(stderr, "error: [VEX-VM]: invalid method name/type index in '%s'\n", source);
        return false;
    }
    if (((*cm).instrCount > 0u && (*cm).paramCount > (*cm).regCount) || (*cm).paramCount > VEX_VM_MAX_ARGS) {
        fprintf(stderr, "error: [VEX-VM]: invalid param count %u (regs=%u) in '%s'\n",
                (u32) (*cm).paramCount, (u32) (*cm).regCount, source);
        return false;
    }
    for (u16 p = 0u; p < (*cm).paramCount; p++) {
        if ((u32) (*cm).params[p].nameIdx >= (*unit).nameCount ||
            (u32) (*cm).params[p].typeIdx >= (*unit).nameCount) {
            fprintf(stderr, "error: [VEX-VM]: invalid param index in '%s'\n", source);
            return false;
        }
    }
    for (u16 r = 0u; r < (*cm).regCount; r++) {
        if ((u32) (*cm).regTypes[r].typeIdx >= (*unit).nameCount ||
            (u32) (*cm).regTypes[r].elemTypeIdx >= (*unit).nameCount) {
            fprintf(stderr, "error: [VEX-VM]: invalid reg type index in '%s'\n", source);
            return false;
        }
    }
    for (u32 k = 0u; k < (*cm).instrCount; k++) {
        const VexVmInstr *ins = &(*cm).instrs[k];
        u8 op = (*ins).op;
        switch (op) {
            case VEX_OP_NOP_VAL:
            case VEX_OP_LABEL_VAL:
            case VEX_OP_RET_VOID_VAL:
            case VEX_OP_TRAP_VAL:
                break;

            case VEX_OP_CONST_I64_VAL:
            case VEX_OP_CONST_F64_VAL:
            case VEX_OP_CONST_BOOL_VAL:
            case VEX_OP_CONST_NULL_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid dst reg %u at pc=%u in '%s'\n",
                            (u32) (*ins).dst, k, source);
                    return false;
                }
                break;

            case VEX_OP_CONST_STR_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || (u32) (*ins).a >= (*unit).nameCount) {
                    fprintf(stderr, "error: [VEX-VM]: invalid string constant #%u at pc=%u in '%s'\n",
                            (u32) (*ins).a, k, source);
                    return false;
                }
                break;

            case VEX_OP_MOV_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).a)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid MOV operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                {
                    u8 dk = vex_vm_verify_kind(unit, cm, (*ins).dst);
                    u8 ak = vex_vm_verify_kind(unit, cm, (*ins).a);
                    if ((dk == 2u || dk == 4u || dk == 5u || dk == 6u) &&
                        (ak == 0u || ak == 1u || ak == 3u)) {
                        fprintf(stderr, "error: [VEX-VM]: illegal scalar-to-ref MOV at pc=%u in '%s' (%s: dst=%u(%s/%u) <- a=%u(%s/%u))\n",
                                k, source, vex_vm_name_str(unit, (*cm).nameIdx),
                                (u32) (*ins).dst, vex_vm_reg_type_name(unit, cm, (*ins).dst), (u32) dk,
                                (u32) (*ins).a, vex_vm_reg_type_name(unit, cm, (*ins).a), (u32) ak);
                        return false;
                    }
                }
                break;

            case VEX_OP_CAST_VAL:
            case VEX_OP_BITCAST_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).a)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid CAST operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                {
                    u8 dk = vex_vm_verify_kind(unit, cm, (*ins).dst);
                    u8 ak = vex_vm_verify_kind(unit, cm, (*ins).a);
                    if ((dk == 2u || dk == 4u || dk == 5u || dk == 6u) &&
                        (ak == 0u || ak == 1u || ak == 3u)) {
                        fprintf(stderr, "error: [VEX-VM]: illegal CAST target kind at pc=%u in '%s'\n", k, source);
                        return false;
                    }
                }
                break;

            case VEX_OP_NEG_VAL:
            case VEX_OP_NOT_VAL:
            case VEX_OP_BNOT_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).a)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid unary operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_ADD_VAL:
            case VEX_OP_SUB_VAL:
            case VEX_OP_MUL_VAL:
            case VEX_OP_DIV_VAL:
            case VEX_OP_MOD_VAL:
            case VEX_OP_BAND_VAL:
            case VEX_OP_BOR_VAL:
            case VEX_OP_BXOR_VAL:
            case VEX_OP_SHL_VAL:
            case VEX_OP_SHR_VAL:
            case VEX_OP_CMP_EQ_VAL:
            case VEX_OP_CMP_NEQ_VAL:
            case VEX_OP_CMP_LT_VAL:
            case VEX_OP_CMP_LTE_VAL:
            case VEX_OP_CMP_GT_VAL:
            case VEX_OP_CMP_GTE_VAL:
            case VEX_OP_AND_VAL:
            case VEX_OP_OR_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).a) || !vex_vm_reg_ok(cm, (*ins).b)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid binary operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_ALLOC_OBJ_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) ||
                    (vex_vm_verify_kind(unit, cm, (*ins).dst) != 5u &&
                     vex_vm_verify_kind(unit, cm, (*ins).dst) != 6u &&
                     vex_vm_verify_kind(unit, cm, (*ins).dst) != 7u)) {
                    const char *mNm = vex_vm_name_str(unit, (*cm).nameIdx);
                    const char *tNm = ((*cm).regTypes && (*ins).dst < (*cm).regCount)
                                          ? vex_vm_name_str(unit, (*cm).regTypes[(*ins).dst].typeIdx)
                                          : "?";
                    fprintf(stderr, "error: [VEX-VM]: invalid ALLOC_OBJ target (method=%s type=%s) at pc=%u in '%s'\n",
                            mNm ? mNm : "?", tNm ? tNm : "?", k, source);
                    return false;
                }
                break;

            case VEX_OP_GET_FIELD_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).a) ||
                    (vex_vm_verify_kind(unit, cm, (*ins).a) != 5u &&
                     vex_vm_verify_kind(unit, cm, (*ins).a) != 6u &&
                     vex_vm_verify_kind(unit, cm, (*ins).a) != 7u &&
                     !vex_cstr_eq(vex_vm_reg_type_name(unit, cm, (*ins).a), "any"))) {
                    fprintf(stderr, "error: [VEX-VM]: invalid GET_FIELD operand at pc=%u in '%s' (%s: reg=%u type='%s' kind=%u)\n",
                            k, source, vex_vm_name_str(unit, (*cm).nameIdx),
                            (u32) (*ins).a, vex_vm_reg_type_name(unit, cm, (*ins).a),
                            (u32) vex_vm_verify_kind(unit, cm, (*ins).a));
                    return false;
                }
                break;

            case VEX_OP_SET_FIELD_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).b) ||
                    (vex_vm_verify_kind(unit, cm, (*ins).dst) != 5u &&
                     vex_vm_verify_kind(unit, cm, (*ins).dst) != 6u &&
                     vex_vm_verify_kind(unit, cm, (*ins).dst) != 7u)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid SET_FIELD operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_DECONSTRUCT_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).a)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid DECONSTRUCT operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_ALLOC_SLICE_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).b) ||
                    vex_vm_verify_kind(unit, cm, (*ins).dst) != 4u) {
                    fprintf(stderr, "error: [VEX-VM]: invalid ALLOC_SLICE operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_INDEX_GET_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).a) || !vex_vm_reg_ok(cm, (*ins).b)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid INDEX_GET operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                {
                    u8 ak = vex_vm_verify_kind(unit, cm, (*ins).a);
                    if (ak != 4u && ak != 2u && ak != 7u) {
                        fprintf(stderr, "error: [VEX-VM]: illegal INDEX_GET base kind at pc=%u in '%s'\n", k, source);
                        return false;
                    }
                }
                break;

            case VEX_OP_INDEX_SET_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).a) || !vex_vm_reg_ok(cm, (*ins).b) ||
                    (vex_vm_verify_kind(unit, cm, (*ins).dst) != 4u &&
                     vex_vm_verify_kind(unit, cm, (*ins).dst) != 7u)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid INDEX_SET operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_SLICE_SUB_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).a) ||
                    !vex_vm_reg_ok(cm, (*ins).b) || !vex_vm_reg_ok(cm, (*ins).c)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid SLICE_SUB operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                {
                    u8 ak = vex_vm_verify_kind(unit, cm, (*ins).a);
                    if (ak != 4u && ak != 2u) {
                        fprintf(stderr, "error: [VEX-VM]: illegal SLICE_SUB base kind at pc=%u in '%s'\n", k, source);
                        return false;
                    }
                }
                break;

            case VEX_OP_SLICE_LEN_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).a)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid SLICE_LEN operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                {
                    u8 ak = vex_vm_verify_kind(unit, cm, (*ins).a);
                    if (ak != 4u && ak != 2u && ak != 7u) {
                        fprintf(stderr, "error: [VEX-VM]: illegal SLICE_LEN base kind at pc=%u in '%s' (%s: reg=%u type='%s' kind=%u)\n",
                                k, source, vex_vm_name_str(unit, (*cm).nameIdx),
                                (u32) (*ins).a, vex_vm_reg_type_name(unit, cm, (*ins).a), (u32) ak);
                        return false;
                    }
                }
                break;

            case VEX_OP_RANGE_MAKE_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).a) ||
                    !vex_vm_reg_ok(cm, (*ins).b)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid RANGE_MAKE operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_RANGE_START_VAL:
            case VEX_OP_RANGE_END_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).a)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid RANGE_START/END operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_BIT_WINDOW_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).a) ||
                    !vex_vm_reg_ok(cm, (*ins).b) || !vex_vm_reg_ok(cm, (*ins).c)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid BIT_WINDOW operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_GET_MODVAR_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || (u32) (*ins).a >= (*unit).modVarCount) {
                    fprintf(stderr, "error: [VEX-VM]: invalid GET_MODVAR at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_SET_MODVAR_VAL:
                if ((u32) (*ins).dst >= (*unit).modVarCount || !vex_vm_reg_ok(cm, (*ins).a)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid SET_MODVAR at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_SECURE_ALLOC_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || vex_vm_verify_kind(unit, cm, (*ins).dst) != 6u) {
                    fprintf(stderr, "error: [VEX-VM]: invalid SECURE_ALLOC target at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_SECURE_READ_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).a) ||
                    vex_vm_verify_kind(unit, cm, (*ins).a) != 6u) {
                    fprintf(stderr, "error: [VEX-VM]: invalid SECURE_READ operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_SECURE_WRITE_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).a) ||
                    vex_vm_verify_kind(unit, cm, (*ins).dst) != 6u) {
                    fprintf(stderr, "error: [VEX-VM]: invalid SECURE_WRITE operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_SECURE_WIPE_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).a) || vex_vm_verify_kind(unit, cm, (*ins).a) != 6u) {
                    fprintf(stderr, "error: [VEX-VM]: invalid SECURE_WIPE operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_ARG_VAL:
                if ((*ins).dst >= VEX_VM_MAX_ARGS || !vex_vm_reg_ok(cm, (*ins).a)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid ARG operand at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_CALL_LOCAL_VAL:
            case VEX_OP_CALL_EXTERN_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || (u32) (*ins).a >= (*unit).nameCount) {
                    fprintf(stderr, "error: [VEX-VM]: invalid CALL target at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_CALL_CLASS_VAL:
            case VEX_OP_CALL_BUILTIN_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || (u32) (*ins).a >= (*unit).nameCount ||
                    (u32) (*ins).b >= (*unit).nameCount) {
                    fprintf(stderr, "error: [VEX-VM]: invalid class/builtin CALL at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_CALL_CAP_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid CALL_CAP dst at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_GPU_FROM_DISCRETE_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).a) ||
                    (u32) (*ins).b >= (*unit).shaderCount) {
                    fprintf(stderr, "error: [VEX-VM]: invalid GPU_FROM_DISCRETE at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_CALL_INDIRECT_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) || !vex_vm_reg_ok(cm, (*ins).a)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid CALL_INDIRECT at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_CONST_FN_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).dst) ||
                    ((*ins).a != 0xFFFFu && (u32) (*ins).b >= (*unit).methodCount)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid CONST_FN at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_JMP_VAL:
                if ((*ins).dst >= (*cm).labelCount || (*cm).labelPcs[(*ins).dst] == UINT32_MAX) {
                    fprintf(stderr, "error: [VEX-VM]: unresolved branch label L%u in '%s'\n",
                            (u32) (*ins).dst, source);
                    return false;
                }
                break;

            case VEX_OP_BR_IF_FALSE_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).a) ||
                    (*ins).dst >= (*cm).labelCount || (*cm).labelPcs[(*ins).dst] == UINT32_MAX) {
                    fprintf(stderr, "error: [VEX-VM]: invalid BR_IF_FALSE at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            case VEX_OP_RET_VAL:
                if (!vex_vm_reg_ok(cm, (*ins).a)) {
                    fprintf(stderr, "error: [VEX-VM]: invalid RET reg at pc=%u in '%s'\n", k, source);
                    return false;
                }
                break;

            default:
                fprintf(stderr, "error: [VEX-VM]: unknown opcode 0x%02x at pc=%u in '%s'\n",
                        (u32) op, k, source);
                return false;
        }
    }
    return true;
}

fn vex_vm_strip_proof_flags(VexVmUnit *unit)
{
    if (!unit) {
        return;
    }
    const u8 proofMask = (u8) (VEX_CIFLAG_PROVED_BOUNDS | VEX_CIFLAG_PROVED_SLICE |
                               VEX_CIFLAG_PROVED_DIV | VEX_CIFLAG_PROVED_SHIFT |
                               VEX_CIFLAG_PROVED_NULL | VEX_CIFLAG_PROVED_LIVE);
    for (u32 m = 0u; m < (*unit).methodCount; m++) {
        VexVmMethod *cm = &(*unit).methods[m];
        for (u32 k = 0u; k < (*cm).instrCount; k++) {
            VexVmInstr *ins = &(*cm).instrs[k];
            (*ins).flags = (u8) ((*ins).flags & (u8) (~proofMask));
            if ((*ins).op == VEX_OP_GET_FIELD_VAL || (*ins).op == VEX_OP_SET_FIELD_VAL) {
                (*ins).d = 1u;
            }
        }
    }
    (*unit).trustedProofs = false;
}

bool vex_vm_apply_trust_policy(VexVmUnit *unit, const char * source, bool isDynamic,
                               bool forceUntrusted, bool requireSigned,
                               const u8 trustKeys[][32], u32 trustKeyCount)
{
    if (!unit) {
        return false;
    }
    bool trusted = false;
    if (forceUntrusted) {
        trusted = false;
    } else if (trustKeyCount > 0u || isDynamic) {
        if ((*unit).hasSignature && (*unit).sigValid) {
            for (u32 i = 0u; i < trustKeyCount; i++) {
                if (memcmp((*unit).signerPubKey, trustKeys[i], 32u) == 0) {
                    trusted = true;
                    break;
                }
            }
        }
    } else {
        trusted = true;
    }

    if (requireSigned && !trusted) {
        fprintf(stderr, "error: [VEX-SIG]: unsigned or untrusted .vexc '%s' rejected (--require-signed)\n",
                source ? source : "<vexc>");
        return false;
    }

    (*unit).trustedProofs = trusted;
    if (!trusted) {
        vex_vm_strip_proof_flags(unit);
    }
    return true;
}

/**
 * Decodes raw .vexc v2 bytes into a VexVmUnit allocated inside arena.
 * @param arena  destination VexArena
 * @param data   raw .vexc v2 byte buffer
 * @param len    buffer length in bytes
 * @param source diagnostic path or label
 * @param out    receives populated VexVmUnit
 * @return true when valid and loaded cleanly
 */
static bool vex_vm_skip_docs(VexVmReader *rd, const VexVmUnit *unit)
{
    (void) unit;
    if (!rd || (*rd).len - (*rd).pos < 4u) {
        if (rd) {
            (*rd).hadError = true;
        }
        return false;
    }
    u8 d0 = vex_vm_rd_u8(rd);
    u8 d1 = vex_vm_rd_u8(rd);
    u8 d2 = vex_vm_rd_u8(rd);
    u8 d3 = vex_vm_rd_u8(rd);
    if (d0 != (u8) 'D' || d1 != (u8) 'O' || d2 != (u8) 'C' || d3 != (u8) 'S') {
        (*rd).hadError = true;
        return false;
    }
    u32 pkgLen = vex_vm_rd_u32(rd);
    if ((*rd).hadError || (bytes) pkgLen > (*rd).len - (*rd).pos) {
        (*rd).hadError = true;
        return false;
    }
    (*rd).pos = (*rd).pos + (bytes) pkgLen;
    u32 clsLen = vex_vm_rd_u32(rd);
    if ((*rd).hadError || (bytes) clsLen > (*rd).len - (*rd).pos) {
        (*rd).hadError = true;
        return false;
    }
    (*rd).pos = (*rd).pos + (bytes) clsLen;
    u32 docFieldCount = vex_vm_rd_u32(rd);
    for (u32 i = 0u; i < docFieldCount && !(*rd).hadError; i++) {
        u32 slen = vex_vm_rd_u32(rd);
        if ((*rd).hadError || (bytes) slen > (*rd).len - (*rd).pos) {
            (*rd).hadError = true;
            return false;
        }
        (*rd).pos = (*rd).pos + (bytes) slen;
    }
    u32 docMethodCount = vex_vm_rd_u32(rd);
    for (u32 m = 0u; m < docMethodCount && !(*rd).hadError; m++) {
        u32 slen = vex_vm_rd_u32(rd);
        if ((*rd).hadError || (bytes) slen > (*rd).len - (*rd).pos) {
            (*rd).hadError = true;
            return false;
        }
        (*rd).pos = (*rd).pos + (bytes) slen;
    }
    return !(*rd).hadError;
}

bool vex_vm_load_bytes(VexArena *arena, const u8 *data, bytes len, const char * source, VexVmUnit *out)
{
    if (!arena || !data || !out) {
        return false;
    }
    if (!source) {
        source = "<memory>";
    }
    memset(out, 0, sizeof(VexVmUnit));
    if (len < 36u) {
        fprintf(stderr, "error: [VEX-VM]: '%s' is too small for .vexc v2\n", source);
        return false;
    }

    u8 sigPub[32];
    u8 sigBytes[64];
    bytes payloadLen = len;
    if (vex_vexc_has_sig_trailer(data, len, sigPub, sigBytes, &payloadLen)) {
        if (!vex_ed25519_verify(data, payloadLen, sigPub, sigBytes)) {
            fprintf(stderr, "error: [VEX-SIG]: invalid Ed25519 signature in '%s'\n", source);
            return false;
        }
        (*out).hasSignature = true;
        (*out).sigValid = true;
        memcpy((*out).signerPubKey, sigPub, 32u);
    }
    (*out).trustedProofs = true;

    VexVmReader rd;
    memset(&rd, 0, sizeof(VexVmReader));
    rd.arena = arena;
    rd.data = data;
    rd.len = payloadLen;

    u8 m0 = vex_vm_rd_u8(&rd);
    u8 m1 = vex_vm_rd_u8(&rd);
    u8 m2 = vex_vm_rd_u8(&rd);
    u8 m3 = vex_vm_rd_u8(&rd);
    if (m0 != (u8) VEX_COMP_MAGIC_0 || m1 != (u8) VEX_COMP_MAGIC_1 ||
        m2 != (u8) VEX_COMP_MAGIC_2 || m3 != (u8) VEX_COMP_MAGIC_3) {
        fprintf(stderr, "error: [VEX-VM]: invalid magic in '%s'\n", source);
        return false;
    }

    (*out).versionMajor = vex_vm_rd_u16(&rd);
    (*out).versionMinor = vex_vm_rd_u16(&rd);
    if ((*out).versionMajor != VEX_COMP_VERSION_MAJOR || (*out).versionMinor != VEX_COMP_VERSION_MINOR) {
        fprintf(stderr, "error: [VEX-VM]: unsupported .vexc version %u.%u in '%s' (expected %u.%u)\n",
                (u32) (*out).versionMajor, (u32) (*out).versionMinor, source,
                (u32) VEX_COMP_VERSION_MAJOR, (u32) VEX_COMP_VERSION_MINOR);
        return false;
    }

    (*out).flags = vex_vm_rd_u32(&rd);
    (*out).abiHash = vex_vm_rd_u64(&rd);
    (*out).requiredCaps = vex_vm_rd_u64(&rd);
    (*out).structSize = vex_vm_rd_u32(&rd);
    (*out).structAlign = vex_vm_rd_u16(&rd);
    (*out).structPadding = vex_vm_rd_u16(&rd);
    (*out).parentTypeIdx = vex_vm_rd_u16(&rd);
    (*out).className = vex_vm_rd_str(&rd, nullptr);
    (*out).packageName = vex_vm_rd_str(&rd, nullptr);
    (*out).symbolPrefix = vex_vm_rd_str(&rd, nullptr);

    (*out).depCount = vex_vm_rd_u32(&rd);
    if (rd.hadError || (*out).depCount > VEX_VM_MAX_DEPS) {
        fprintf(stderr, "error: [VEX-VM]: corrupt deps table in '%s'\n", source);
        return false;
    }
    if ((*out).depCount > 0u) {
        (*out).deps = (VexVmDep *) vex_vm_arena_zalloc(arena, (bytes) (*out).depCount, sizeof(VexVmDep));
        if (!(*out).deps) {
            return false;
        }
        for (u32 i = 0u; i < (*out).depCount; i++) {
            (*out).deps[i].kind = vex_vm_rd_u8(&rd);
            (*out).deps[i].path = vex_vm_rd_str(&rd, nullptr);
            (*out).deps[i].alias = vex_vm_rd_str(&rd, nullptr);
            (*out).deps[i].targetPrefix = vex_vm_rd_str(&rd, nullptr);
        }
    }

    (*out).nameCount = vex_vm_rd_u32(&rd);
    if (rd.hadError || (*out).nameCount > VEX_VM_MAX_NAMES) {
        fprintf(stderr, "error: [VEX-VM]: corrupt names table in '%s'\n", source);
        return false;
    }
    if ((*out).nameCount > 0u) {
        (*out).names = (VexVmName *) vex_vm_arena_zalloc(arena, (bytes) (*out).nameCount, sizeof(VexVmName));
        if (!(*out).names) {
            return false;
        }
        for (u32 i = 0u; i < (*out).nameCount; i++) {
            (*out).names[i].kind = vex_vm_rd_u8(&rd);
            (*out).names[i].flags = vex_vm_rd_u8(&rd);
            (*out).names[i].auxA = vex_vm_rd_u16(&rd);
            (*out).names[i].auxB = vex_vm_rd_u16(&rd);
            (*out).names[i].text = vex_vm_rd_str(&rd, &(*out).names[i].len);
        }
    }

    (*out).fieldCount = vex_vm_rd_u32(&rd);
    if (rd.hadError || (*out).fieldCount > VEX_VM_MAX_FIELDS) {
        fprintf(stderr, "error: [VEX-VM]: corrupt fields table in '%s'\n", source);
        return false;
    }
    if ((*out).fieldCount > 0u) {
        (*out).fields = (VexVmField *) vex_vm_arena_zalloc(arena, (bytes) (*out).fieldCount, sizeof(VexVmField));
        if (!(*out).fields) {
            return false;
        }
        for (u32 i = 0u; i < (*out).fieldCount; i++) {
            (*out).fields[i].nameIdx = vex_vm_rd_u16(&rd);
            (*out).fields[i].typeIdx = vex_vm_rd_u16(&rd);
            (*out).fields[i].flags = vex_vm_rd_u16(&rd);
            (*out).fields[i].offsetBytes = vex_vm_rd_u32(&rd);
            (*out).fields[i].sizeBytes = vex_vm_rd_u32(&rd);
            (*out).fields[i].alignBytes = vex_vm_rd_u16(&rd);
            (*out).fields[i].arrayLen = vex_vm_rd_u32(&rd);
            if ((u32) (*out).fields[i].nameIdx >= (*out).nameCount ||
                (u32) (*out).fields[i].typeIdx >= (*out).nameCount) {
                fprintf(stderr, "error: [VEX-VM]: invalid field name/type index in '%s'\n", source);
                return false;
            }
        }
    }

    (*out).modVarCount = vex_vm_rd_u32(&rd);
    if (rd.hadError || (*out).modVarCount > VEX_VM_MAX_MODVARS) {
        fprintf(stderr, "error: [VEX-VM]: corrupt modvars table in '%s'\n", source);
        return false;
    }
    if ((*out).modVarCount > 0u) {
        (*out).modVars = (VexVmModVar *) vex_vm_arena_zalloc(arena, (bytes) (*out).modVarCount, sizeof(VexVmModVar));
        if (!(*out).modVars) {
            return false;
        }
        for (u32 i = 0u; i < (*out).modVarCount; i++) {
            (*out).modVars[i].nameIdx = vex_vm_rd_u16(&rd);
            (*out).modVars[i].typeIdx = vex_vm_rd_u16(&rd);
            (*out).modVars[i].flags = vex_vm_rd_u16(&rd);
            (*out).modVars[i].initImm = (i64) vex_vm_rd_u64(&rd);
            (*out).modVars[i].value.i = (*out).modVars[i].initImm;
            if ((u32) (*out).modVars[i].nameIdx >= (*out).nameCount ||
                (u32) (*out).modVars[i].typeIdx >= (*out).nameCount) {
                fprintf(stderr, "error: [VEX-VM]: invalid modvar name/type index in '%s'\n", source);
                return false;
            }
        }
    }

    (*out).shaderCount = vex_vm_rd_u32(&rd);
    if (rd.hadError || (*out).shaderCount > VEX_VM_MAX_SHADERS) {
        fprintf(stderr, "error: [VEX-VM]: corrupt shaders table in '%s'\n", source);
        return false;
    }
    if ((*out).shaderCount > 0u) {
        (*out).shaders = (VexVmShader *) vex_vm_arena_zalloc(arena, (bytes) (*out).shaderCount, sizeof(VexVmShader));
        if (!(*out).shaders) {
            return false;
        }
        for (u32 i = 0u; i < (*out).shaderCount; i++) {
            VexVmShader *sh = &(*out).shaders[i];
            (*sh).symNameIdx = vex_vm_rd_u16(&rd);
            (*sh).mslEntryIdx = vex_vm_rd_u16(&rd);
            (*sh).vkEntryIdx = vex_vm_rd_u16(&rd);
            (*sh).sliceBufCount = vex_vm_rd_u8(&rd);
            (*sh).hasUniforms = vex_vm_rd_u8(&rd);
            (*sh).uniformSizeBytes = vex_vm_rd_u16(&rd);
            (*sh).localX = vex_vm_rd_u32(&rd);
            (*sh).localY = vex_vm_rd_u32(&rd);
            (*sh).localZ = vex_vm_rd_u32(&rd);
            (*sh).mslSrc = vex_vm_rd_str(&rd, nullptr);
            (*sh).glslSrc = vex_vm_rd_str(&rd, nullptr);
            (*sh).spvByteLen = vex_vm_rd_u32(&rd);
            if (rd.hadError || (bytes) (*sh).spvByteLen > rd.len - rd.pos) {
                fprintf(stderr, "error: [VEX-VM]: corrupt shader SPIR-V payload in '%s'\n", source);
                return false;
            }
            if ((*sh).spvByteLen > 0u) {
                (*sh).spvBytes = (u8 *) vex_vm_arena_zalloc(arena, (bytes) (*sh).spvByteLen, 1u);
                if (!(*sh).spvBytes) {
                    return false;
                }
                memcpy((*sh).spvBytes, rd.data + rd.pos, (bytes) (*sh).spvByteLen);
                rd.pos = rd.pos + (bytes) (*sh).spvByteLen;
            }
        }
    }

    (*out).methodCount = vex_vm_rd_u32(&rd);
    if (rd.hadError || (*out).methodCount > VEX_VM_MAX_METHODS) {
        fprintf(stderr, "error: [VEX-VM]: corrupt methods table in '%s'\n", source);
        return false;
    }
    if ((*out).methodCount > 0u) {
        (*out).methods = (VexVmMethod *) vex_vm_arena_zalloc(arena, (bytes) (*out).methodCount, sizeof(VexVmMethod));
        if (!(*out).methods) {
            return false;
        }
        for (u32 m = 0u; m < (*out).methodCount; m++) {
            VexVmMethod *cm = &(*out).methods[m];
            (*cm).nameIdx = vex_vm_rd_u16(&rd);
            (*cm).retTypeIdx = vex_vm_rd_u16(&rd);
            (*cm).retFlags = vex_vm_rd_u8(&rd);
            (*cm).flags = vex_vm_rd_u32(&rd);
            (*cm).requiredCaps = vex_vm_rd_u64(&rd);
            (*cm).checkCount = vex_vm_rd_u16(&rd);
            (*cm).provedSafeCount = vex_vm_rd_u16(&rd);
            (*cm).externAliasIdx = vex_vm_rd_u16(&rd);

            (*cm).paramCount = vex_vm_rd_u16(&rd);
            if ((*cm).paramCount > 0u) {
                (*cm).params = (VexVmParam *) vex_vm_arena_zalloc(arena, (bytes) (*cm).paramCount, sizeof(VexVmParam));
                if (!(*cm).params) {
                    return false;
                }
                for (u16 p = 0u; p < (*cm).paramCount; p++) {
                    (*cm).params[p].nameIdx = vex_vm_rd_u16(&rd);
                    (*cm).params[p].typeIdx = vex_vm_rd_u16(&rd);
                    (*cm).params[p].flags = vex_vm_rd_u8(&rd);
                }
            }

            (*cm).regCount = vex_vm_rd_u16(&rd);
            if ((*cm).regCount > 0u) {
                bytes rcB = (bytes) (*cm).regCount;
                bytes offElem = (rcB * sizeof(VexVmRegType) + 1u) & ~(bytes) 1u;
                bytes offKinds = offElem + rcB * sizeof(u16);
                bytes offCast = offKinds + rcB;
                u8 *regBlob = (u8 *) vex_vm_arena_zalloc(arena, offCast + rcB, 1u);
                if (!regBlob) {
                    return false;
                }
                (*cm).regTypes = (VexVmRegType *) (void *) regBlob;
                (*cm).regElemSizes = (u16 *) (void *) (regBlob + offElem);
                (*cm).regKinds = regBlob + offKinds;
                (*cm).regCastKinds = regBlob + offCast;
                for (u16 r = 0u; r < (*cm).regCount; r++) {
                    (*cm).regTypes[r].typeIdx = vex_vm_rd_u16(&rd);
                    (*cm).regTypes[r].elemTypeIdx = vex_vm_rd_u16(&rd);
                    (*cm).regTypes[r].flags = vex_vm_rd_u8(&rd);
                    const char *rtn = vex_vm_name_str(out, (*cm).regTypes[r].typeIdx);
                    (*cm).regKinds[r] = vex_vm_classify_reg_kind(rtn, (*cm).regTypes[r].flags);
                    (*cm).regCastKinds[r] = vex_vm_classify_cast_kind(rtn);
                    const char *ret = vex_vm_name_str(out, (*cm).regTypes[r].elemTypeIdx);
                    if (vex_cstr_eq(ret, "Field") || vex_cstr_eq(ret, "Class") || vex_cstr_eq(ret, "Function")) {
                        (*cm).regElemSizes[r] = (u16) (0x8000u | (u16) sizeof(VexVmHandleVal));
                    } else if (ret[0] != '\0') {
                        (*cm).regElemSizes[r] = (u16) vex_vm_type_size_bytes(ret, false);
                    }
                }
            }

            (*cm).instrCount = vex_vm_rd_u32(&rd);
            if (rd.hadError || (*cm).instrCount > VEX_VM_MAX_INSTRS) {
                fprintf(stderr, "error: [VEX-VM]: corrupt instruction table in '%s'\n", source);
                return false;
            }
            if ((*cm).instrCount > 0u) {
                (*cm).instrs = (VexVmInstr *) vex_vm_arena_zalloc(arena, (bytes) (*cm).instrCount, sizeof(VexVmInstr));
                if (!(*cm).instrs) {
                    return false;
                }
                for (u32 k = 0u; k < (*cm).instrCount; k++) {
                    VexVmInstr *ins = &(*cm).instrs[k];
                    (*ins).op = vex_vm_rd_u8(&rd);
                    (*ins).flags = vex_vm_rd_u8(&rd);
                    (*ins).dst = vex_vm_rd_u16(&rd);
                    (*ins).a = vex_vm_rd_u16(&rd);
                    (*ins).b = vex_vm_rd_u16(&rd);
                    (*ins).c = vex_vm_rd_u16(&rd);
                    (*ins).d = vex_vm_rd_u16(&rd);
                    (*ins).imm = vex_vm_rd_u64(&rd);
                }
            }

            if (rd.hadError) {
                fprintf(stderr, "error: [VEX-VM]: truncated method body in '%s'\n", source);
                return false;
            }
            if (!vex_vm_build_labels(arena, cm)) {
                fprintf(stderr, "error: [VEX-VM]: failed to index labels in '%s'\n", source);
                return false;
            }
            if (!vex_vm_validate_method(out, cm, source)) {
                return false;
            }
        }
    }

    if (!rd.hadError && ((*out).flags & (VEX_CUNIT_HAS_LINES | VEX_CUNIT_HAS_ANNT)) != 0u) {
        if (((*out).flags & VEX_CUNIT_HAS_DOCS) != 0u) {
            if (!vex_vm_skip_docs(&rd, out)) {
                fprintf(stderr, "error: [VEX-VM]: corrupt DOCS section in '%s'\n", source);
                return false;
            }
        }
        if (((*out).flags & VEX_CUNIT_HAS_LINES) != 0u) {
            if (rd.len - rd.pos < 8u) {
                fprintf(stderr, "error: [VEX-VM]: truncated LINE section in '%s'\n", source);
                return false;
            }
            u8 l0 = vex_vm_rd_u8(&rd);
            u8 l1 = vex_vm_rd_u8(&rd);
            u8 l2 = vex_vm_rd_u8(&rd);
            u8 l3 = vex_vm_rd_u8(&rd);
            u32 secBytes = vex_vm_rd_u32(&rd);
            if (l0 != (u8) 'L' || l1 != (u8) 'I' || l2 != (u8) 'N' || l3 != (u8) 'E' ||
                (bytes) secBytes > rd.len - rd.pos) {
                fprintf(stderr, "error: [VEX-VM]: corrupt LINE section in '%s'\n", source);
                return false;
            }
            bytes secEnd = rd.pos + (bytes) secBytes;
            (*out).sourceFilename = vex_vm_rd_str(&rd, nullptr);
            u32 mCount = vex_vm_rd_u32(&rd);
            if (rd.hadError || rd.pos > secEnd) {
                fprintf(stderr, "error: [VEX-VM]: corrupt LINE header in '%s'\n", source);
                return false;
            }
            for (u32 m = 0u; m < mCount; m++) {
                u32 spanCount = vex_vm_rd_u32(&rd);
                if (rd.hadError || rd.pos > secEnd ||
                    (bytes) spanCount > (secEnd - rd.pos) / 10u) {
                    fprintf(stderr, "error: [VEX-VM]: corrupt LINE spans in '%s'\n", source);
                    return false;
                }
                if (m < (*out).methodCount && (*out).methods[m].instrCount > 0u && spanCount > 0u) {
                    u32 ic = (*out).methods[m].instrCount;
                    u32 *lines = (u32 *) vex_vm_arena_zalloc(arena, (bytes) ic, sizeof(u32));
                    u16 *cols = (u16 *) vex_vm_arena_zalloc(arena, (bytes) ic, sizeof(u16));
                    if (!lines || !cols) {
                        return false;
                    }
                    u32 prevPc = 0u;
                    u32 prevLine = 0u;
                    u16 prevCol = 0u;
                    bool havePrev = false;
                    for (u32 s = 0u; s < spanCount; s++) {
                        u32 startPc = vex_vm_rd_u32(&rd);
                        u32 line = vex_vm_rd_u32(&rd);
                        u16 col = vex_vm_rd_u16(&rd);
                        if (havePrev) {
                            u32 endPc = startPc < ic ? startPc : ic;
                            for (u32 k = prevPc; k < endPc; k++) {
                                lines[k] = prevLine;
                                cols[k] = prevCol;
                            }
                        }
                        prevPc = startPc < ic ? startPc : ic;
                        prevLine = line;
                        prevCol = col;
                        havePrev = true;
                    }
                    if (havePrev) {
                        for (u32 k = prevPc; k < ic; k++) {
                            lines[k] = prevLine;
                            cols[k] = prevCol;
                        }
                    }
                    (*out).methods[m].instrLines = lines;
                    (*out).methods[m].instrCols = cols;
                } else {
                    rd.pos = rd.pos + (bytes) spanCount * 10u;
                }
            }
            rd.pos = secEnd;
        }
        if (((*out).flags & VEX_CUNIT_HAS_ANNT) != 0u) {
            if (rd.len - rd.pos < 8u) {
                fprintf(stderr, "error: [VEX-VM]: truncated ANNT section in '%s'\n", source);
                return false;
            }
            u8 a0 = vex_vm_rd_u8(&rd);
            u8 a1 = vex_vm_rd_u8(&rd);
            u8 a2 = vex_vm_rd_u8(&rd);
            u8 a3 = vex_vm_rd_u8(&rd);
            u32 secBytes = vex_vm_rd_u32(&rd);
            if (a0 != (u8) 'A' || a1 != (u8) 'N' || a2 != (u8) 'N' || a3 != (u8) 'T' ||
                secBytes < 4u || (bytes) secBytes > rd.len - rd.pos) {
                fprintf(stderr, "error: [VEX-VM]: corrupt ANNT section in '%s'\n", source);
                return false;
            }
            bytes secEnd = rd.pos + (bytes) secBytes;
            u32 acount = vex_vm_rd_u32(&rd);
            if ((bytes) acount > (secEnd - rd.pos) / 10u) {
                fprintf(stderr, "error: [VEX-VM]: corrupt ANNT count in '%s'\n", source);
                return false;
            }
            (*out).annotCount = acount;
            if (acount > 0u) {
                (*out).annots = (VexVmAnnot *) vex_vm_arena_zalloc(
                    arena, (bytes) acount, sizeof(VexVmAnnot));
                if (!(*out).annots) {
                    return false;
                }
                for (u32 i = 0u; i < acount; i++) {
                    if (secEnd - rd.pos < 10u) {
                        fprintf(stderr, "error: [VEX-VM]: truncated ANNT entry in '%s'\n", source);
                        return false;
                    }
                    VexVmAnnot *ae = &(*out).annots[i];
                    (*ae).targetKind = vex_vm_rd_u8(&rd);
                    (*ae).targetIdx = vex_vm_rd_u16(&rd);
                    (*ae).retention = vex_vm_rd_u8(&rd);
                    (*ae).nameIdx = vex_vm_rd_u16(&rd);
                    (*ae).ownerNameIdx = vex_vm_rd_u16(&rd);
                    (*ae).argCount = vex_vm_rd_u16(&rd);
                    if ((bytes) (*ae).argCount * 2u > secEnd - rd.pos) {
                        fprintf(stderr, "error: [VEX-VM]: truncated ANNT args in '%s'\n", source);
                        return false;
                    }
                    if ((*ae).argCount > 0u) {
                        (*ae).argStrIdx = (u16 *) vex_vm_arena_zalloc(
                            arena, (bytes) (*ae).argCount, sizeof(u16));
                        if (!(*ae).argStrIdx) {
                            return false;
                        }
                        for (u16 k = 0u; k < (*ae).argCount; k++) {
                            (*ae).argStrIdx[k] = vex_vm_rd_u16(&rd);
                        }
                    }
                }
            }
            rd.pos = secEnd;
        }
    }

    if (rd.hadError) {
        fprintf(stderr, "error: [VEX-VM]: truncated .vexc v2 file '%s'\n", source);
        return false;
    }
    return true;
}

/**
 * Reads and decodes a .vexc v2 file from disk into a VexVmUnit allocated inside arena.
 * @param arena destination VexArena
 * @param path  filesystem path to the .vexc file
 * @param out   receives populated VexVmUnit
 * @return true when valid and loaded cleanly
 */
bool vex_vm_load_file(VexArena *arena, const char * path, VexVmUnit *out)
{
    if (!arena || !path || !out) {
        return false;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "error: [VEX-VM]: cannot open '%s'\n", path);
        return false;
    }
    (discard) fseek(fp, 0, SEEK_END);
    long szRaw = ftell(fp);
    (discard) fseek(fp, 0, SEEK_SET);
    if (szRaw <= 0) {
        fclose(fp);
        fprintf(stderr, "error: [VEX-VM]: empty or unreadable file '%s'\n", path);
        return false;
    }
    bytes sz = (bytes) szRaw;
    u8 *buf = (u8 *) vex_vm_arena_zalloc(arena, sz, 1u);
    if (!buf) {
        fclose(fp);
        fprintf(stderr, "error: [VEX-VM]: out of arena memory reading '%s'\n", path);
        return false;
    }
    bytes got = fread(buf, 1u, sz, fp);
    fclose(fp);
    if (got != sz) {
        fprintf(stderr, "error: [VEX-VM]: short read on '%s'\n", path);
        return false;
    }
    return vex_vm_load_bytes(arena, buf, sz, path, out);
}

/**
 * Initializes a VM execution thread bound to arena, caps, and unit.
 * @param t      thread state to initialize
 * @param arena  owning VexArena
 * @param caps   host capability gate context
 * @param unit   loaded VexVmUnit
 * @param source diagnostic source tag
 */
fn vex_vm_thread_init(VexVmThread *t, VexArena *arena, VexCapContext *caps, VexVmUnit *unit, const char * source)
{
    memset(t, 0, sizeof(VexVmThread));
    (*t).arena = arena;
    (*t).caps = caps;
    (*t).unit = unit;
    (*t).mainUnit = unit;
    (*t).mainArena = arena;
    (*t).sourceTag = source ? source : "<vexc>";
    (*t).maxDepth = VEX_VM_MAX_DEPTH;
}

static const char * vex_vm_cstr(VexArena *arena, VexString s)
{
    if (!s.ptr || s.len == 0u) {
        return "";
    }
    return vex_str_cstr(arena, s);
}

/**
 * Returns the fixed bit width (`1..64`) for a `bitN` primitive type name, or `0` otherwise.
 * @param tn Vex type name
 * @return bit width (`1`, `2`, `4`, `8`, `16`, `32`, `64`), or `0`
 */
static u32 vex_vm_bit_width(const char *tn)
{
    if (!tn) {
        return 0u;
    }
    if (vex_cstr_eq(tn, "bit1")) {
        return 1u;
    }
    if (vex_cstr_eq(tn, "bit2")) {
        return 2u;
    }
    if (vex_cstr_eq(tn, "bit4")) {
        return 4u;
    }
    if (vex_cstr_eq(tn, "bit8")) {
        return 8u;
    }
    if (vex_cstr_eq(tn, "bit16")) {
        return 16u;
    }
    if (vex_cstr_eq(tn, "bit32")) {
        return 32u;
    }
    if (vex_cstr_eq(tn, "bit64")) {
        return 64u;
    }
    return 0u;
}

fn vex_vm_exec_print_val(const VexVmUnit *unit, const VexVmMethod *cm, u16 reg, VexVmVal v)
{
    const char * tn = vex_vm_reg_type_name(unit, cm, reg);
    u32 bw = vex_vm_bit_width(tn);
    if (vex_vm_is_string_type(tn)) {
        if (v.str.ptr && v.str.len > 0u) {
            fwrite(v.str.ptr, 1u, v.str.len, stdout);
        }
    } else if (bw > 0u) {
        char buf[65];
        for (u32 bi = 0u; bi < bw; bi++) {
            u32 shift = (bw - 1u) - bi;
            buf[bi] = (char) ('0' + (i32) ((v.u >> shift) & 1ULL));
        }
        buf[bw] = '\0';
        fwrite(buf, 1u, (bytes) bw, stdout);
    } else if (vex_vm_is_bool_type(tn)) {
        fputs(v.b ? "true" : "false", stdout);
    } else if (vex_vm_is_fix64_type(tn)) {
        fprintf(stdout, "%.15g", vex_fix64_to_f64(v.i));
    } else if (vex_vm_is_float_type(tn)) {
        fprintf(stdout, "%.15g", v.f);
    } else if (vex_vm_is_unsigned_type(tn)) {
        fprintf(stdout, "%llu", (unsigned long long) v.u);
    } else {
        fprintf(stdout, "%lld", (long long) v.i);
    }
}

static bool vex_vm_cstr_ends_with(const char * s, const char * suffix)
{
    if (!s || !suffix) {
        return false;
    }
    bytes slen = strlen(s);
    bytes suflen = strlen(suffix);
    if (slen < suflen) {
        return false;
    }
    return memcmp(s + (slen - suflen), suffix, suflen) == 0;
}

static bool vex_vm_is_dynlib_path(const char * p)
{
    if (!p || p[0] == '\0') {
        return false;
    }
    if (vex_vm_cstr_ends_with(p, ".dylib") || vex_vm_cstr_ends_with(p, ".so") ||
        vex_vm_cstr_ends_with(p, ".dll") || vex_vm_cstr_ends_with(p, ".framework")) {
        return true;
    }
    bytes plen = strlen(p);
    for (bytes i = 0u; i + 4u <= plen; i++) {
        if (p[i] == '.' && p[i + 1u] == 's' && p[i + 2u] == 'o' && p[i + 3u] == '.') {
            bool ok = (i + 4u < plen);
            for (bytes j = i + 4u; j < plen; j++) {
                if (!((p[j] >= '0' && p[j] <= '9') || p[j] == '.')) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                return true;
            }
        }
    }
    for (bytes i = 0u; i + 11u < plen; i++) {
        if (memcmp(p + i, ".framework/", 11u) == 0) {
            return true;
        }
    }
    return false;
}

static void *vex_vm_dlopen_cached(const char * path)
{
    if (!path || path[0] == '\0') {
        return nullptr;
    }
    for (u32 i = 0u; i < s_dynLibCount; i++) {
        if (vex_cstr_eq(s_dynLibs[i].path, path)) {
            return s_dynLibs[i].handle;
        }
    }
    void *h = nullptr;
#if defined(_WIN32)
    h = (void *) LoadLibraryA(path);
#else
    h = dlopen(path, RTLD_LAZY | RTLD_LOCAL);
    if (!h && strstr(path, ".framework/") != nullptr && path[0] != '/') {
        char fwPath[512];
        snprintf(fwPath, sizeof(fwPath), "/System/Library/Frameworks/%s", path);
        h = dlopen(fwPath, RTLD_LAZY | RTLD_LOCAL);
    }
#endif
    if (h && s_dynLibCount < 64u) {
        snprintf(s_dynLibs[s_dynLibCount].path, sizeof(s_dynLibs[s_dynLibCount].path), "%s", path);
        s_dynLibs[s_dynLibCount].handle = h;
        s_dynLibCount = s_dynLibCount + 1u;
    }
    return h;
}

static u64 vex_vm_dlsym_cached(const VexVmUnit *unit, const char * fnName)
{
    if (!unit || !fnName || fnName[0] == '\0') {
        return 0u;
    }
    for (u32 i = 0u; i < s_dynSymCount; i++) {
        if (s_dynSyms[i].unit == unit && vex_cstr_eq(s_dynSyms[i].name, fnName)) {
            return s_dynSyms[i].symAddr;
        }
    }
    u64 addr = 0u;
    bool hasDynDep = false;
    for (u32 di = 0u; di < (*unit).depCount; di++) {
        const VexVmDep *dep = &(*unit).deps[di];
        if ((*dep).kind != 1u || !(*dep).path) {
            continue;
        }
        if (!vex_vm_is_dynlib_path((*dep).path)) {
            continue;
        }
        hasDynDep = true;
        void *lib = vex_vm_dlopen_cached((*dep).path);
        void *sym = nullptr;
#if defined(_WIN32)
        if (lib) {
            FARPROC fp = GetProcAddress((HMODULE) lib, fnName);
            if (fp) {
                uintptr_t pval = (uintptr_t) fp;
                addr = (u64) pval;
            }
        }
#else
        if (lib) {
            sym = dlsym(lib, fnName);
        }
        if (sym) {
            addr = (u64) (uintptr_t) sym;
        }
#endif
        if (addr != 0u) {
            break;
        }
    }
#if !defined(_WIN32)
    if (addr == 0u && hasDynDep) {
        void *sym = dlsym(RTLD_DEFAULT, fnName);
        if (sym) {
            addr = (u64) (uintptr_t) sym;
        }
    }
#else
    (void) hasDynDep;
#endif
    if (addr != 0u && s_dynSymCount < 256u) {
        s_dynSyms[s_dynSymCount].unit = unit;
        snprintf(s_dynSyms[s_dynSymCount].name, sizeof(s_dynSyms[s_dynSymCount].name), "%s", fnName);
        s_dynSyms[s_dynSymCount].symAddr = addr;
        s_dynSymCount = s_dynSymCount + 1u;
    }
    return addr;
}

bool vex_vm_exec_extern(VexVmThread *t, const VexVmMethod *cm, const VexVmInstr *ins,
                        const u16 *argRegHints, const char * fnName, u32 strMask,
                        const VexVmVal *args, u16 argc, VexVmVal *outDst)
{
    memset(outDst, 0, sizeof(VexVmVal));
    if (!t || !(*t).unit || !fnName) {
        return false;
    }
    if (vex_cstr_eq(fnName, "vex_trace_push")) {
        if (argc >= 5u) {
            vex_trace_push(args[0].str, args[1].str, args[2].str, (u32) args[3].u, (u32) args[4].u);
        }
        return true;
    }
    if (vex_cstr_eq(fnName, "vex_trace_set_loc")) {
        if (argc >= 2u) {
            vex_trace_set_loc((u32) args[0].u, (u32) args[1].u);
        }
        return true;
    }
    if (vex_cstr_eq(fnName, "vex_trace_pop")) {
        vex_trace_pop();
        return true;
    }
    if (vex_cstr_eq(fnName, "vex_trace_depth")) {
        (*outDst).u = (u64) vex_trace_depth();
        return true;
    }
    if (vex_cstr_eq(fnName, "vex_trace_frame_file")) {
        (*outDst).str = (argc >= 1u) ? vex_trace_frame_file((u32) args[0].u) : vex_str_from_parts("", 0u);
        return true;
    }
    if (vex_cstr_eq(fnName, "vex_trace_frame_class")) {
        (*outDst).str = (argc >= 1u) ? vex_trace_frame_class((u32) args[0].u) : vex_str_from_parts("", 0u);
        return true;
    }
    if (vex_cstr_eq(fnName, "vex_trace_frame_method")) {
        (*outDst).str = (argc >= 1u) ? vex_trace_frame_method((u32) args[0].u) : vex_str_from_parts("", 0u);
        return true;
    }
    if (vex_cstr_eq(fnName, "vex_trace_frame_line")) {
        (*outDst).u = (argc >= 1u) ? (u64) vex_trace_frame_line((u32) args[0].u) : 0u;
        return true;
    }
    if (vex_cstr_eq(fnName, "vex_trace_frame_col")) {
        (*outDst).u = (argc >= 1u) ? (u64) vex_trace_frame_col((u32) args[0].u) : 0u;
        return true;
    }
    u64 symAddr = vex_vm_dlsym_cached((*t).unit, fnName);
    if (symAddr == 0u) {
        return false;
    }
    u64 gpr[8];
    memset(gpr, 0, sizeof(gpr));
    f64 fpr[4];
    memset(fpr, 0, sizeof(fpr));
    f32 fpr32[4];
    memset(fpr32, 0, sizeof(fpr32));
    u32 fprCount = 0u;
    u32 gprCount = 0u;
    for (u16 i = 0u; i < argc && i < 8u; i++) {
        const char * at = nullptr;
        if (cm && argRegHints && (*cm).regTypes && argRegHints[i] < (*cm).regCount) {
            at = vex_vm_name_str((*t).unit, (*cm).regTypes[argRegHints[i]].typeIdx);
        }
        bool isStr = (at && vex_cstr_eq(at, "string")) || ((strMask & (1u << i)) != 0u);
        if (isStr) {
            const char * cs = vex_vm_cstr((*t).arena, args[i].str);
            if (gprCount < 8u) {
                gpr[gprCount++] = (u64) (uintptr_t) cs;
            }
        } else if (at && vex_cstr_eq(at, "f64")) {
            if (fprCount < 4u) {
                fpr[fprCount] = args[i].f;
                fpr32[fprCount] = (f32) args[i].f;
                fprCount++;
            }
        } else if (at && vex_cstr_eq(at, "f32")) {
            if (fprCount < 4u) {
                fpr32[fprCount] = (f32) args[i].f;
                fpr[fprCount] = args[i].f;
                fprCount++;
            }
        } else {
            if (gprCount < 8u) {
                gpr[gprCount++] = args[i].u;
            }
        }
    }
    const char * retTy = nullptr;
    if (cm && ins && (*cm).regTypes && (*ins).dst < (*cm).regCount) {
        retTy = vex_vm_name_str((*t).unit, (*cm).regTypes[(*ins).dst].typeIdx);
    }
    if (retTy && (vex_cstr_eq(retTy, "f64") || vex_cstr_eq(retTy, "f32"))) {
        if (gprCount == 0u && vex_cstr_eq(retTy, "f32")) {
            if (fprCount == 1u) {
                f32 (*fp)(f32) = nullptr;
                memcpy(&fp, &symAddr, sizeof(fp));
                (*outDst).f = (f64) fp(fpr32[0]);
                return true;
            }
            if (fprCount == 2u) {
                f32 (*fp)(f32, f32) = nullptr;
                memcpy(&fp, &symAddr, sizeof(fp));
                (*outDst).f = (f64) fp(fpr32[0], fpr32[1]);
                return true;
            }
        }
        if (gprCount == 0u && vex_cstr_eq(retTy, "f64")) {
            if (fprCount == 1u) {
                f64 (*fp)(f64) = nullptr;
                memcpy(&fp, &symAddr, sizeof(fp));
                (*outDst).f = fp(fpr[0]);
                return true;
            }
            if (fprCount == 2u) {
                f64 (*fp)(f64, f64) = nullptr;
                memcpy(&fp, &symAddr, sizeof(fp));
                (*outDst).f = fp(fpr[0], fpr[1]);
                return true;
            }
        }
        f64 (*fp)(u64, u64, u64, u64, u64, u64, u64, u64) = nullptr;
        memcpy(&fp, &symAddr, sizeof(fp));
        f64 r = fp(gpr[0], gpr[1], gpr[2], gpr[3], gpr[4], gpr[5], gpr[6], gpr[7]);
        if (vex_cstr_eq(retTy, "f32")) {
            (*outDst).f = (f64) ((f32) r);
        } else {
            (*outDst).f = r;
        }
        return true;
    }
    u64 rawRet = 0u;
#if defined(__APPLE__) && defined(__aarch64__)
    if (vex_cstr_eq(fnName, "open") || vex_cstr_eq(fnName, "fcntl") || vex_cstr_eq(fnName, "ioctl")) {
        u64 (*vfp)(u64, u64, ...) = nullptr;
        memcpy(&vfp, &symAddr, sizeof(vfp));
        rawRet = vfp(gpr[0], gpr[1], gpr[2]);
    } else if (vex_cstr_eq(fnName, "openat")) {
        u64 (*vfp)(u64, u64, u64, ...) = nullptr;
        memcpy(&vfp, &symAddr, sizeof(vfp));
        rawRet = vfp(gpr[0], gpr[1], gpr[2], gpr[3]);
    } else {
        u64 (*fp)(u64, u64, u64, u64, u64, u64, u64, u64) = nullptr;
        memcpy(&fp, &symAddr, sizeof(fp));
        rawRet = fp(gpr[0], gpr[1], gpr[2], gpr[3], gpr[4], gpr[5], gpr[6], gpr[7]);
    }
#else
    u64 (*fp)(u64, u64, u64, u64, u64, u64, u64, u64) = nullptr;
    memcpy(&fp, &symAddr, sizeof(fp));
    rawRet = fp(gpr[0], gpr[1], gpr[2], gpr[3], gpr[4], gpr[5], gpr[6], gpr[7]);
#endif
    if (retTy && vex_cstr_eq(retTy, "i32")) {
        (*outDst).i = (i64) (i32) (u32) rawRet;
    } else if (retTy && vex_cstr_eq(retTy, "i16")) {
        (*outDst).i = (i64) (i16) (u16) rawRet;
    } else if (retTy && vex_cstr_eq(retTy, "i8")) {
        (*outDst).i = (i64) (i8) (u8) rawRet;
    } else if (retTy && vex_cstr_eq(retTy, "bool")) {
        (*outDst).b = (rawRet != 0u);
    } else if (retTy && vex_cstr_eq(retTy, "string")) {
        const char * cs = (const char *) (uintptr_t) rawRet;
        if (cs) {
            (*outDst).str.ptr = cs;
            (*outDst).str.len = strlen(cs);
        } else {
            (*outDst).str.ptr = "";
            (*outDst).str.len = 0u;
        }
    } else {
        (*outDst).u = rawRet;
    }
    return true;
}

/**
 * Computes the 64-bit FNV-1a type tag matching compactor_write.c and vex_macho_arm64.c.
 * @param name type or class name
 * @return non-zero 64-bit type tag
 */
static u64 vex_vm_type_tag(const char *name)
{
    u64 h = 14695981039346656037ULL;
    if (name) {
        const char *start = name;
        for (const char *p = name; *p != '\0' && *p != '<'; p++) {
            if (*p == '.') {
                start = p + 1;
            }
        }
        for (const char *p = start; *p != '\0' && *p != '<'; p++) {
            h = (h ^ (u64) (u8) *p) * 1099511628211ULL;
        }
    }
    return (h & 0x7FFFFFFFFFFFFFFFULL) | 1ULL;
}

/**
 * Checks whether a candidate VexVmUnit pointer belongs to the active VM thread.
 * @param t        active VM thread
 * @param du       candidate unit pointer
 * @param handleId handle id associated with the Class handle
 * @return true when du is the entry unit, an extra unit, or a live dynMod unit
 */
static bool vex_vm_is_valid_unit(const VexVmThread *t, const VexVmUnit *du, u64 handleId)
{
    if (!t || !du) {
        return false;
    }
    if (du == (*t).unit) {
        return true;
    }
    for (u32 i = 0u; i < (*t).extraUnitCount; i++) {
        if ((*t).extraUnits && (*t).extraUnits[i] == du) {
            return true;
        }
    }
    if (handleId > 0u) {
        u32 slot = (u32) (handleId - 1u);
        if (slot < (*t).dynModCount && (*t).dynMods && (*t).dynMods[slot].unit == du) {
            return true;
        }
    }
    for (u32 i = 0u; i < (*t).dynModCount; i++) {
        if ((*t).dynMods && (*t).dynMods[i].unit == du) {
            return true;
        }
    }
    return false;
}

/**
 * Finds any loaded unit in the VM thread whose 16-bit class tag matches tag.
 * @param t   active VM thread
 * @param tag 16-bit FNV-1a class tag
 * @return matching unit pointer, or nullptr when none matches
 */
static const VexVmUnit *vex_vm_find_unit_by_tag_any(const VexVmThread *t, u16 tag)
{
    if (!t || tag == 0u) {
        return nullptr;
    }
    if ((*t).unit && (*(*t).unit).className &&
        vex_vm_class_tag16((*(*t).unit).className) == tag) {
        return (*t).unit;
    }
    for (u32 i = 0u; i < (*t).extraUnitCount; i++) {
        const VexVmUnit *cand = (*t).extraUnits ? (*t).extraUnits[i] : nullptr;
        if (cand && (*cand).className && vex_vm_class_tag16((*cand).className) == tag) {
            return cand;
        }
    }
    for (u32 i = 0u; i < (*t).dynModCount; i++) {
        const VexVmUnit *cand = (*t).dynMods ? (*t).dynMods[i].unit : nullptr;
        if (cand && (*cand).className && vex_vm_class_tag16((*cand).className) == tag) {
            return cand;
        }
    }
    return nullptr;
}

/**
 * Builds a Class handle for a loaded VM unit.
 * @param t  active VM thread
 * @param du target unit
 * @return Class handle carrying unit pointer and tag or dynMod slot id
 */
static VexVmHandleVal vex_vm_class_handle_for_unit(const VexVmThread *t, const VexVmUnit *du)
{
    VexVmHandleVal h;
    h.id = 0u;
    h.ptr = nullptr;
    if (!t || !du) {
        return h;
    }
    for (u32 i = 0u; i < (*t).dynModCount; i++) {
        if ((*t).dynMods && (*t).dynMods[i].unit == du) {
            h.id = (u64) (i + 1u);
            h.ptr = (void *) du;
            return h;
        }
    }
    u16 tag = (*du).className ? vex_vm_class_tag16((*du).className) : 0u;
    h.id = (tag != 0u) ? (u64) tag : 1u;
    h.ptr = (void *) du;
    return h;
}

/**
 * Resolves the runtime VexVmUnit of a value passed to Class.of or Class.isInstance.
 * @param t           active VM thread
 * @param cm          enclosing method for static register-type fallback
 * @param argRegHints register indices of call arguments
 * @param val         runtime value
 * @param argIdx      index into argRegHints
 * @return resolved unit pointer, or nullptr if not a class object
 */
static const VexVmUnit *vex_vm_resolve_value_unit(const VexVmThread *t, const VexVmMethod *cm,
                                                  const u16 *argRegHints, VexVmVal val, u32 argIdx)
{
    if (!t) {
        return nullptr;
    }
    if (val.handle.id != 0u) {
        u16 tag = (u16) (val.handle.id & 0xFFFFu);
        const VexVmUnit *byTag = vex_vm_find_unit_by_tag_any(t, tag);
        if (byTag) {
            return byTag;
        }
    }
    if (val.handle.ptr) {
        const VexVmUnit *maybeUnit = (const VexVmUnit *) val.handle.ptr;
        if (vex_vm_is_valid_unit(t, maybeUnit, val.handle.id)) {
            return maybeUnit;
        }
    }
    if (cm && argRegHints) {
        const char *tn = vex_vm_reg_type_name((*t).unit, cm, argRegHints[argIdx]);
        if (tn && tn[0] != '\0') {
            return vex_vm_find_unit_by_name(t, tn);
        }
    }
    return nullptr;
}

/**
 * Collects inherited and declared reflectable fields for a class unit into a Field[] slice.
 * @param t        active VM thread (arena owner)
 * @param du       target class unit
 * @param outSlice receives Field[] slice of 16-byte Field handles
 */
static fn vex_vm_collect_class_fields(VexVmThread *t, const VexVmUnit *du, VexVmSliceVal *outSlice)
{
    (*outSlice).ptr = nullptr;
    (*outSlice).len = 0u;
    if (!t || !du) {
        return;
    }
    const VexVmUnit *chain[16];
    u32 depth = 0u;
    const VexVmUnit *cur = du;
    while (cur && depth < 16u) {
        bool seen = false;
        for (u32 ci = 0u; ci < depth; ci++) {
            if (chain[ci] == cur) {
                seen = true;
                break;
            }
        }
        if (seen) {
            break;
        }
        chain[depth] = cur;
        depth = depth + 1u;
        if ((*cur).parentTypeIdx == 0u) {
            break;
        }
        const char *pn = vex_vm_name_str(cur, (*cur).parentTypeIdx);
        if (!pn || pn[0] == '\0') {
            break;
        }
        cur = vex_vm_find_unit_by_name(t, pn);
    }
    const char *names[128];
    const char *typeNames[128];
    u64 offsets[128];
    u64 finals[128];
    u32 count = 0u;
    for (u32 ci = depth; ci > 0u; ci--) {
        const VexVmUnit *u = chain[ci - 1u];
        for (u32 fi = 0u; fi < (*u).fieldCount && count < 128u; fi++) {
            const VexVmField *f = &(*u).fields[fi];
            if (((*f).flags & (VEX_CFLD_PRIVATE | VEX_CFLD_SLICE | VEX_CFLD_ATOMIC | VEX_CFLD_FN)) != 0u ||
                (*f).arrayLen > 1u) {
                continue;
            }
            const char *fname = vex_vm_name_str(u, (*f).nameIdx);
            if (!fname || fname[0] == '\0') {
                continue;
            }
            bool dup = false;
            for (u32 di = 0u; di < count; di++) {
                if (vex_cstr_eq(names[di], fname)) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                continue;
            }
            names[count] = fname;
            typeNames[count] = vex_vm_name_str(u, (*f).typeIdx);
            offsets[count] = (u64) (*f).offsetBytes;
            finals[count] = (((*f).flags & VEX_CFLD_FINAL) != 0u) ? 1u : 0u;
            count = count + 1u;
        }
    }
    if (count == 0u) {
        return;
    }
    VexVmReflectField *descs = (VexVmReflectField *) vex_vm_arena_zalloc(
        (*t).arena, (bytes) count, sizeof(VexVmReflectField));
    VexVmHandleVal *handles = (VexVmHandleVal *) vex_vm_arena_zalloc(
        (*t).arena, (bytes) count, sizeof(VexVmHandleVal));
    if (!descs || !handles) {
        return;
    }
    u16 fieldTag = vex_vm_class_tag16("Field");
    for (u32 i = 0u; i < count; i++) {
        descs[i].name = vex_str_from_cstr(names[i]);
        const VexVmUnit *tyUnit = (typeNames[i] && typeNames[i][0] != '\0')
            ? vex_vm_find_unit_by_name(t, typeNames[i])
            : nullptr;
        descs[i].type = vex_vm_class_handle_for_unit(t, tyUnit);
        descs[i].offset = offsets[i];
        descs[i].isFinal = finals[i];
        handles[i].id = (fieldTag != 0u) ? (u64) fieldTag : 1u;
        handles[i].ptr = (void *) &descs[i];
    }
    (*outSlice).ptr = (void *) handles;
    (*outSlice).len = (bytes) count;
}

/**
 * Collects public non-special method names for a class unit into a string[] slice.
 * @param t        active VM thread (arena owner)
 * @param du       target class unit
 * @param outSlice receives string[] slice
 */
static fn vex_vm_collect_class_functions(VexVmThread *t, const VexVmUnit *du, VexVmSliceVal *outSlice)
{
    (*outSlice).ptr = nullptr;
    (*outSlice).len = 0u;
    if (!t || !du) {
        return;
    }
    const char *names[128];
    u32 count = 0u;
    for (u32 mi = 0u; mi < (*du).methodCount && count < 128u; mi++) {
        const VexVmMethod *m = &(*du).methods[mi];
        if (((*m).flags & (VEX_CFN_PRIVATE | VEX_CFN_CONSTRUCT | VEX_CFN_DECONSTRUCT |
                           VEX_CFN_LAMBDA | VEX_CFN_REFLECT)) != 0u) {
            continue;
        }
        const char *mname = vex_vm_name_str(du, (*m).nameIdx);
        if (!mname || mname[0] == '\0' ||
            vex_cstr_eq(mname, "construct") || strncmp(mname, "construct__ov", 13u) == 0 ||
            vex_cstr_eq(mname, "deconstruct")) {
            continue;
        }
        bool dup = false;
        for (u32 di = 0u; di < count; di++) {
            if (vex_cstr_eq(names[di], mname)) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        names[count] = mname;
        count = count + 1u;
    }
    if (count == 0u) {
        return;
    }
    VexString *arr = (VexString *) vex_vm_arena_zalloc((*t).arena, (bytes) count, sizeof(VexString));
    if (!arr) {
        return;
    }
    for (u32 i = 0u; i < count; i++) {
        arr[i] = vex_str_from_cstr(names[i]);
    }
    (*outSlice).ptr = (void *) arr;
    (*outSlice).len = (bytes) count;
}

/**
 * Collects inherited and declared #implements interface tags into a string[] slice.
 * @param t        active VM thread (arena owner)
 * @param du       target class unit
 * @param outSlice receives string[] slice
 */
static fn vex_vm_collect_class_interfaces(VexVmThread *t, const VexVmUnit *du, VexVmSliceVal *outSlice)
{
    (*outSlice).ptr = nullptr;
    (*outSlice).len = 0u;
    if (!t || !du) {
        return;
    }
    const VexVmUnit *chain[16];
    u32 depth = 0u;
    const VexVmUnit *cur = du;
    while (cur && depth < 16u) {
        bool seen = false;
        for (u32 ci = 0u; ci < depth; ci++) {
            if (chain[ci] == cur) {
                seen = true;
                break;
            }
        }
        if (seen) {
            break;
        }
        chain[depth] = cur;
        depth = depth + 1u;
        if ((*cur).parentTypeIdx == 0u) {
            break;
        }
        const char *pn = vex_vm_name_str(cur, (*cur).parentTypeIdx);
        if (!pn || pn[0] == '\0') {
            break;
        }
        cur = vex_vm_find_unit_by_name(t, pn);
    }
    const char *names[128];
    u32 count = 0u;
    for (u32 ci = depth; ci > 0u; ci--) {
        const VexVmUnit *u = chain[ci - 1u];
        for (u32 ai = 0u; ai < (*u).annotCount && count < 128u; ai++) {
            const VexVmAnnot *a = &(*u).annots[ai];
            if ((*a).targetKind != 3u) {
                continue;
            }
            const char *iname = vex_vm_name_str(u, (*a).nameIdx);
            if (!iname || iname[0] == '\0') {
                continue;
            }
            bool dup = false;
            for (u32 di = 0u; di < count; di++) {
                if (vex_cstr_eq(names[di], iname)) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                continue;
            }
            names[count] = iname;
            count = count + 1u;
        }
    }
    if (count == 0u) {
        return;
    }
    VexString *arr = (VexString *) vex_vm_arena_zalloc((*t).arena, (bytes) count, sizeof(VexString));
    if (!arr) {
        return;
    }
    for (u32 i = 0u; i < count; i++) {
        arr[i] = vex_str_from_cstr(names[i]);
    }
    (*outSlice).ptr = (void *) arr;
    (*outSlice).len = (bytes) count;
}

bool vex_vm_exec_builtin(VexVmThread *t, const VexVmMethod *cm, const VexVmInstr *ins,
                         const VexVmVal *regs, const u16 *argRegHints,
                         const VexVmVal *args, u16 argc, VexVmVal *outDst)
{
    const char * objName = vex_vm_name_str((*t).unit, (*ins).a);
    const char * methName = vex_vm_name_str((*t).unit, (*ins).b);
    char unmangledMeth[128];
    if (methName) {
        const char *ovTag = strstr(methName, "__ov_");
        if (ovTag && ovTag > methName) {
            bytes baseLen = (bytes) (ovTag - methName);
            if (baseLen >= sizeof(unmangledMeth)) {
                baseLen = sizeof(unmangledMeth) - 1u;
            }
            memcpy(unmangledMeth, methName, baseLen);
            unmangledMeth[baseLen] = '\0';
            methName = unmangledMeth;
        }
    }
    memset(outDst, 0, sizeof(VexVmVal));

    if (vex_cstr_eq(objName, "RawAbi")) {
        if (vex_cstr_eq(methName, "bufferAddress") && argc >= 1u) {
            if (!args[0].slice.ptr || args[0].slice.len == 0u) {
                (*outDst).u = 0u;
            } else {
                (*outDst).u = (u64) (uintptr_t) args[0].slice.ptr;
            }
            return true;
        }
        if (vex_cstr_eq(methName, "callPtr") && argc >= 7u) {
            u64 fnAddr = args[0].u;
            if (fnAddr == 0u) {
                (*outDst).u = 0u;
                return true;
            }
            u64 (*fp)(u64, u64, u64, u64, u64, u64) = nullptr;
            memcpy(&fp, &fnAddr, sizeof(fp));
            (*outDst).u = fp(args[1].u, args[2].u, args[3].u, args[4].u, args[5].u, args[6].u);
            return true;
        }
        if (vex_cstr_eq(methName, "callPtr8") && argc >= 9u) {
            u64 fnAddr = args[0].u;
            if (fnAddr == 0u) {
                (*outDst).u = 0u;
                return true;
            }
            u64 (*fp)(u64, u64, u64, u64, u64, u64, u64, u64) = nullptr;
            memcpy(&fp, &fnAddr, sizeof(fp));
            (*outDst).u = fp(args[1].u, args[2].u, args[3].u, args[4].u, args[5].u, args[6].u, args[7].u, args[8].u);
            return true;
        }
        if (vex_cstr_eq(methName, "callPtr10") && argc >= 11u) {
            u64 fnAddr = args[0].u;
            if (fnAddr == 0u) {
                (*outDst).u = 0u;
                return true;
            }
            u64 (*fp)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64) = nullptr;
            memcpy(&fp, &fnAddr, sizeof(fp));
            (*outDst).u = fp(args[1].u, args[2].u, args[3].u, args[4].u, args[5].u, args[6].u, args[7].u, args[8].u, args[9].u, args[10].u);
            return true;
        }
        if (vex_cstr_eq(methName, "readI32") && argc >= 1u) {
            u64 addr = args[0].u;
            if (addr == 0u) {
                (*outDst).i = 0;
                return true;
            }
            i32 val = 0;
            memcpy(&val, (const void *) (uintptr_t) addr, sizeof(i32));
            (*outDst).i = (i64) val;
            return true;
        }
        return true;
    }

    if (vex_cstr_eq(objName, "Relational")) {
        if (vex_cstr_eq(methName, "define") && argc >= 2u) {
            const char * key = vex_vm_cstr((*t).arena, args[0].str);
            (*outDst).b = vex_rel_define(key, args[1].u, "");
            return true;
        }
        if (vex_cstr_eq(methName, "get") && argc >= 1u) {
            const char * key = vex_vm_cstr((*t).arena, args[0].str);
            (*outDst).u = vex_rel_get(key);
            return true;
        }
        if (vex_cstr_eq(methName, "set") && argc >= 2u) {
            const char * key = vex_vm_cstr((*t).arena, args[0].str);
            (*outDst).b = vex_rel_set(key, args[1].u);
            return true;
        }
        if (vex_cstr_eq(methName, "has") && argc >= 1u) {
            const char * key = vex_vm_cstr((*t).arena, args[0].str);
            (*outDst).b = vex_rel_has(key);
            return true;
        }
        if (vex_cstr_eq(methName, "fields") && argc >= 1u) {
            const char * tn = vex_vm_cstr((*t).arena, args[0].str);
            (*outDst).str = vex_str_from_cstr(vex_rel_fields(tn));
            return true;
        }
        return true;
    }

    if (vex_cstr_eq(objName, "Console")) {
        if (!vex_vm_check_cap_gate(t, VEX_CAP_IO, "Console")) {
            return false;
        }
        bool isPrintln = vex_cstr_eq(methName, "println") || vex_cstr_eq(methName, "print");
        if (vex_cstr_eq(methName, "write") || isPrintln) {
            for (u16 i = 0u; i < argc; i++) {
                (void) regs;
                (void) cm;
                if (args[i].str.ptr && args[i].str.len > 0u) {
                    fwrite(args[i].str.ptr, 1u, args[i].str.len, stdout);
                }
            }
            if (isPrintln) {
                fputc('\n', stdout);
            }
            fflush(stdout);
            return true;
        }
        if (vex_cstr_eq(methName, "flush")) {
            vex_console_flush();
            return true;
        }
        if (vex_cstr_eq(methName, "readLine")) {
            (*outDst).str = vex_console_read_line((*t).arena);
            return true;
        }
        if (vex_cstr_eq(methName, "isTty")) {
            (*outDst).b = vex_console_is_tty();
            return true;
        }
        return true;
    }

    if (vex_cstr_eq(objName, "System")) {
        if (!vex_vm_check_cap_gate(t, VEX_CAP_SYS, "System")) {
            return false;
        }
        if (vex_cstr_eq(methName, "osName")) {
            (*outDst).str = vex_str_from_cstr(vex_cap_sys_os_name((*t).caps));
            return true;
        }
        if (vex_cstr_eq(methName, "arch")) {
            (*outDst).str = vex_str_from_cstr(vex_cap_sys_arch((*t).caps));
            return true;
        }
        if (vex_cstr_eq(methName, "cpuCount")) {
            (*outDst).u = (u64) vex_cap_sys_cpu_count((*t).caps);
            return true;
        }
        if (vex_cstr_eq(methName, "pageSize")) {
            (*outDst).u = (u64) vex_cap_sys_page_size((*t).caps);
            return true;
        }
        if (vex_cstr_eq(methName, "nanoTime") || vex_cstr_eq(methName, "timeNanos")) {
            (*outDst).i = vex_cap_sys_nano_time((*t).caps);
            return true;
        }
        if (vex_cstr_eq(methName, "currentTimeMillis") || vex_cstr_eq(methName, "timeMillis") ||
            vex_cstr_eq(methName, "millis")) {
            (*outDst).i = vex_cap_sys_millis((*t).caps);
            return true;
        }
        if (vex_cstr_eq(methName, "env") || vex_cstr_eq(methName, "getEnv")) {
            const char * key = argc > 0u ? vex_vm_cstr((*t).arena, args[0].str) : "";
            (*outDst).str = vex_str_from_cstr(vex_cap_sys_env((*t).caps, key));
            return true;
        }
        if (vex_cstr_eq(methName, "hasGpu") || vex_cstr_eq(methName, "hasRaytracing")) {
            VexCapGpuProbe probe;
            memset(&probe, 0, sizeof(probe));
            bool ok = vex_cap_sys_probe_gpu((*t).caps, &probe);
            if (!ok) {
                (*outDst).b = false;
            } else if (vex_cstr_eq(methName, "hasRaytracing")) {
                (*outDst).b = probe.hasRayTracing;
            } else {
                (*outDst).b = probe.hasGpu;
            }
            return true;
        }
        if (vex_cstr_eq(methName, "crash")) {
            const char * msg = (argc > 0u && args[0].str.ptr)
                                   ? vex_vm_cstr((*t).arena, args[0].str)
                                   : "explicit System.crash";
            const char * locFile = (*t).sourceTag;
            u32 locLine = 1u;
            vex_vm_method_loc((*t).unit, cm, (*t).curPc, (*t).sourceTag, &locFile, &locLine, nullptr);
            vex_trap_emit_msg(VEX_TRAP_SYSTEM_CRASH_EXPLICIT_SYSTEM_CRASH_INVARIANT_FAILURE,
                              locFile, locLine, msg, nullptr, (*t).arena);
            return false;
        }
        if (vex_cstr_eq(methName, "exit")) {
            (*t).trapped = true;
            (*t).exitCode = argc > 0u ? (i32) args[0].i : 0;
            return false;
        }
        return true;
    }

    if (vex_cstr_eq(objName, "String")) {
        if (vex_cstr_eq(methName, "parse")) {
            if (argc == 0u) {
                (*outDst).str = VEX_STR_EMPTY;
                return true;
            }
            u16 hreg = argRegHints ? argRegHints[0] : 0xFFFFu;
            const char *tn = vex_vm_reg_type_name((*t).unit, cm, hreg);
            u32 bw = vex_vm_bit_width(tn);
            if (vex_vm_is_string_type(tn)) {
                (*outDst).str = args[0].str;
            } else if (bw > 0u) {
                char buf[65];
                for (u32 bi = 0u; bi < bw; bi++) {
                    u32 shift = (bw - 1u) - bi;
                    buf[bi] = (char) ('0' + (i32) ((args[0].u >> shift) & 1ULL));
                }
                buf[bw] = '\0';
                (*outDst).str = vex_str_from_parts(vex_vm_dup_cstr((*t).arena, buf), (bytes) bw);
            } else if (vex_vm_is_bool_type(tn)) {
                (*outDst).str = args[0].b ? VEX_STR_LIT("true") : VEX_STR_LIT("false");
            } else if (vex_vm_is_fix64_type(tn)) {
                char buf[64];
                i32 n = snprintf(buf, sizeof(buf), "%.15g", vex_fix64_to_f64(args[0].i));
                (*outDst).str = vex_str_from_parts(vex_vm_dup_cstr((*t).arena, buf), n > 0 ? (bytes) n : 0u);
            } else if (vex_vm_is_float_type(tn)) {
                char buf[64];
                i32 n = snprintf(buf, sizeof(buf), "%.15g", args[0].f);
                (*outDst).str = vex_str_from_parts(vex_vm_dup_cstr((*t).arena, buf), n > 0 ? (bytes) n : 0u);
            } else if (vex_vm_is_unsigned_type(tn)) {
                char buf[32];
                i32 n = snprintf(buf, sizeof(buf), "%llu", (unsigned long long) args[0].u);
                (*outDst).str = vex_str_from_parts(vex_vm_dup_cstr((*t).arena, buf), n > 0 ? (bytes) n : 0u);
            } else {
                char buf[32];
                i32 n = snprintf(buf, sizeof(buf), "%lld", (long long) args[0].i);
                (*outDst).str = vex_str_from_parts(vex_vm_dup_cstr((*t).arena, buf), n > 0 ? (bytes) n : 0u);
            }
            return true;
        }
        if (vex_cstr_eq(methName, "equals")) {
            VexString a = argc > 0u ? args[0].str : VEX_STR_EMPTY;
            VexString b = argc > 1u ? args[1].str : VEX_STR_EMPTY;
            (*outDst).b = vex_str_eq(a, b);
            return true;
        }
        if (vex_cstr_eq(methName, "equalsIgnoreCase")) {
            VexString a = argc > 0u ? args[0].str : VEX_STR_EMPTY;
            VexString b = argc > 1u ? args[1].str : VEX_STR_EMPTY;
            (*outDst).b = vex_vm_str_eq_ci(a, b);
            return true;
        }
        if (vex_cstr_eq(methName, "len") || vex_cstr_eq(methName, "length")) {
            (*outDst).u = argc > 0u ? (u64) args[0].str.len : 0u;
            return true;
        }
        if (vex_cstr_eq(methName, "hasText")) {
            VexString a = argc > 0u ? args[0].str : VEX_STR_EMPTY;
            bool found = false;
            if (a.ptr) {
                for (bytes i = 0u; i < a.len; i = i + 1u) {
                    u8 ch = (u8) a.ptr[i];
                    if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r') {
                        found = true;
                        break;
                    }
                }
            }
            (*outDst).b = found;
            return true;
        }
        if (vex_cstr_eq(methName, "startsWith")) {
            VexString s = argc > 0u ? args[0].str : VEX_STR_EMPTY;
            VexString p = argc > 1u ? args[1].str : VEX_STR_EMPTY;
            (*outDst).b = p.len == 0u || (s.len >= p.len && s.ptr && p.ptr && memcmp(s.ptr, p.ptr, p.len) == 0);
            return true;
        }
        if (vex_cstr_eq(methName, "endsWith")) {
            VexString s = argc > 0u ? args[0].str : VEX_STR_EMPTY;
            VexString p = argc > 1u ? args[1].str : VEX_STR_EMPTY;
            (*outDst).b = p.len == 0u || (s.len >= p.len && s.ptr && p.ptr && memcmp(s.ptr + (s.len - p.len), p.ptr, p.len) == 0);
            return true;
        }
        if (vex_cstr_eq(methName, "contains")) {
            VexString s = argc > 0u ? args[0].str : VEX_STR_EMPTY;
            VexString p = argc > 1u ? args[1].str : VEX_STR_EMPTY;
            (*outDst).b = vex_str_contains(s, p);
            return true;
        }
        if (vex_cstr_eq(methName, "fixed32")) {
            VexString s = argc > 0u ? args[0].str : VEX_STR_EMPTY;
            (*outDst).str = vex_str_fixed_pack((*t).arena, s, (bytes) 32u);
            return true;
        }
        if (vex_cstr_eq(methName, "fixed64")) {
            VexString s = argc > 0u ? args[0].str : VEX_STR_EMPTY;
            (*outDst).str = vex_str_fixed_pack((*t).arena, s, (bytes) 64u);
            return true;
        }
        if (vex_cstr_eq(methName, "buffer")) {
            bytes cap = argc > 0u ? (bytes) args[0].u : (bytes) 16u;
            (*outDst).str = vex_str_buf_alloc((*t).arena, cap);
            return true;
        }
        if (vex_cstr_eq(methName, "size")) {
            VexString s = argc > 0u ? args[0].str : VEX_STR_EMPTY;
            (*outDst).u = (u64) vex_str_buf_size(s);
            return true;
        }
        if (vex_cstr_eq(methName, "append")) {
            VexString dstS = argc > 0u ? args[0].str : VEX_STR_EMPTY;
            VexString addS = argc > 1u ? args[1].str : VEX_STR_EMPTY;
            (*outDst).str = vex_str_buf_append_bytes((*t).arena, dstS, (const u8 *) addS.ptr, addS.len);
            return true;
        }
        if (vex_cstr_eq(methName, "appendChar")) {
            VexString dstS = argc > 0u ? args[0].str : VEX_STR_EMPTY;
            u8 ch = argc > 1u ? (u8) args[1].u : (u8) 0u;
            (*outDst).str = vex_str_buf_append_bytes((*t).arena, dstS, &ch, (bytes) 1u);
            return true;
        }
        if (vex_cstr_eq(methName, "appendChars")) {
            VexString dstS = argc > 0u ? args[0].str : VEX_STR_EMPTY;
            const u8 *p = argc > 1u ? (const u8 *) args[1].slice.ptr : nullptr;
            bytes n = argc > 1u ? args[1].slice.len : (bytes) 0u;
            (*outDst).str = vex_str_buf_append_bytes((*t).arena, dstS, p, n);
            return true;
        }
        if (vex_cstr_eq(methName, "appendI64")) {
            VexString dstS = argc > 0u ? args[0].str : VEX_STR_EMPTY;
            i64 v = argc > 1u ? args[1].i : (i64) 0;
            (*outDst).str = vex_str_buf_append_i64((*t).arena, dstS, v);
            return true;
        }
        if (vex_cstr_eq(methName, "appendU64")) {
            VexString dstS = argc > 0u ? args[0].str : VEX_STR_EMPTY;
            u64 v = argc > 1u ? args[1].u : (u64) 0u;
            (*outDst).str = vex_str_buf_append_u64((*t).arena, dstS, v);
            return true;
        }
        if (vex_cstr_eq(methName, "clear")) {
            VexString dstS = argc > 0u ? args[0].str : VEX_STR_EMPTY;
            (*outDst).str = vex_str_buf_clear(dstS);
            return true;
        }
        if (vex_cstr_eq(methName, "reserve")) {
            VexString dstS = argc > 0u ? args[0].str : VEX_STR_EMPTY;
            bytes minCap = argc > 1u ? (bytes) args[1].u : (bytes) 16u;
            (*outDst).str = vex_str_buf_reserve((*t).arena, dstS, minCap);
            return true;
        }
        return true;
    }

    if (vex_cstr_eq(objName, "Paged")) {
        if (vex_cstr_eq(methName, "_alloc")) {
            bytes elemSz = argc > 0u ? (bytes) args[0].u : (bytes) 8u;
            (*outDst).u = vex_paged_alloc(elemSz);
            return true;
        }
        if (vex_cstr_eq(methName, "_writeSlice")) {
            u64 h = argc > 0u ? args[0].u : (u64) 0u;
            const void *p = argc > 1u ? args[1].slice.ptr : nullptr;
            bytes n = argc > 1u ? args[1].slice.len : (bytes) 0u;
            vex_paged_write_slice(h, p, n);
            return true;
        }
        if (vex_cstr_eq(methName, "_readSlice")) {
            u64 h = argc > 0u ? args[0].u : (u64) 0u;
            void *p = nullptr;
            bytes n = (bytes) 0u;
            vex_paged_read_slice(h, &p, &n);
            (*outDst).slice.ptr = p;
            (*outDst).slice.len = n;
            return true;
        }
        if (vex_cstr_eq(methName, "evict")) {
            u64 h = argc > 0u ? args[0].u : (u64) 0u;
            vex_paged_evict(h);
            return true;
        }
        if (vex_cstr_eq(methName, "sync")) {
            u64 h = argc > 0u ? args[0].u : (u64) 0u;
            vex_paged_sync(h);
            return true;
        }
        if (vex_cstr_eq(methName, "isAlive")) {
            u64 h = argc > 0u ? args[0].u : (u64) 0u;
            (*outDst).b = vex_paged_is_alive(h);
            return true;
        }
        if (vex_cstr_eq(methName, "byteSize")) {
            u64 h = argc > 0u ? args[0].u : (u64) 0u;
            (*outDst).u = (u64) vex_paged_byte_size(h);
            return true;
        }
        if (vex_cstr_eq(methName, "append")) {
            u64 h = argc > 0u ? args[0].u : (u64) 0u;
            const void *p = argc > 1u ? args[1].slice.ptr : nullptr;
            bytes n = argc > 1u ? args[1].slice.len : (bytes) 0u;
            (*outDst).u = (u64) vex_paged_append_slice(h, p, n);
            return true;
        }
        if (vex_cstr_eq(methName, "clearCache")) {
            vex_paged_clear_cache();
            return true;
        }
        return true;
    }

    if (vex_cstr_eq(objName, "Object")) {
        if (vex_cstr_eq(methName, "isNull")) {
            if (argc == 0u) {
                (*outDst).b = true;
                return true;
            }
            u16 hreg = argRegHints ? argRegHints[0] : 0u;
            bool isSl = (cm && hreg < (*cm).regCount && (*cm).regTypes &&
                         ((*cm).regTypes[hreg].flags & VEX_CREG_SLICE) != 0u);
            const char * rt = vex_vm_reg_type_name((*t).unit, cm, hreg);
            if (isSl) {
                (*outDst).b = (args[0].slice.ptr == nullptr);
            } else if (vex_cstr_eq(rt, "string")) {
                (*outDst).b = (args[0].str.ptr == nullptr);
            } else if (vex_cstr_eq(rt, "any")) {
                (*outDst).b = (args[0].anyVal.ptr == nullptr);
            } else if (rt[0] != '\0' && !vex_vm_is_float_type(rt) && !vex_vm_is_unsigned_type(rt) &&
                       !vex_vm_is_bool_type(rt) && !vex_cstr_eq(rt, "i8") && !vex_cstr_eq(rt, "i16") &&
                       !vex_cstr_eq(rt, "i32") && !vex_cstr_eq(rt, "i64") &&
                       !vex_cstr_eq(rt, "void") && !vex_cstr_eq(rt, "fn")) {
                (*outDst).b = (args[0].handle.ptr == nullptr || args[0].handle.id == 0u);
            } else {
                (*outDst).b = (args[0].u == 0u);
            }
            return true;
        }
        if (vex_cstr_eq(methName, "isAlive")) {
            if (argc == 0u) {
                (*outDst).b = false;
                return true;
            }
            u16 hreg = argRegHints ? argRegHints[0] : 0u;
            bool isSl = (cm && hreg < (*cm).regCount && (*cm).regTypes &&
                         ((*cm).regTypes[hreg].flags & VEX_CREG_SLICE) != 0u);
            const char * rt = vex_vm_reg_type_name((*t).unit, cm, hreg);
            if (isSl) {
                (*outDst).b = (args[0].slice.ptr != nullptr);
            } else if (vex_cstr_eq(rt, "string")) {
                (*outDst).b = (args[0].str.ptr != nullptr);
            } else if (vex_cstr_eq(rt, "any")) {
                (*outDst).b = (args[0].anyVal.ptr != nullptr);
            } else if (rt[0] != '\0' && !vex_vm_is_float_type(rt) && !vex_vm_is_unsigned_type(rt) &&
                       !vex_vm_is_bool_type(rt) && !vex_cstr_eq(rt, "i8") && !vex_cstr_eq(rt, "i16") &&
                       !vex_cstr_eq(rt, "i32") && !vex_cstr_eq(rt, "i64") &&
                       !vex_cstr_eq(rt, "void") && !vex_cstr_eq(rt, "fn")) {
                (*outDst).b = (args[0].handle.ptr != nullptr && args[0].handle.id != 0u);
            } else {
                (*outDst).b = (args[0].u != 0u);
            }
            return true;
        }
        if (vex_cstr_eq(methName, "id")) {
            (*outDst).u = (argc >= 1u) ? args[0].u : 0u;
            return true;
        }
        if (vex_cstr_eq(methName, "address")) {
            if (argc == 0u) {
                (*outDst).u = 0u;
                return true;
            }
            u16 hreg = argRegHints ? argRegHints[0] : 0u;
            bool isSl = (cm && hreg < (*cm).regCount && (*cm).regTypes &&
                         ((*cm).regTypes[hreg].flags & VEX_CREG_SLICE) != 0u);
            const char * rt = vex_vm_reg_type_name((*t).unit, cm, hreg);
            if (isSl) {
                (*outDst).u = (u64) (uintptr_t) args[0].slice.ptr;
            } else if (vex_cstr_eq(rt, "string")) {
                (*outDst).u = (u64) (uintptr_t) args[0].str.ptr;
            } else if (vex_cstr_eq(rt, "any")) {
                (*outDst).u = (u64) (uintptr_t) args[0].anyVal.ptr;
            } else if (rt[0] != '\0' && !vex_vm_is_float_type(rt) && !vex_vm_is_unsigned_type(rt) &&
                       !vex_vm_is_bool_type(rt) && !vex_cstr_eq(rt, "i8") && !vex_cstr_eq(rt, "i16") &&
                       !vex_cstr_eq(rt, "i32") && !vex_cstr_eq(rt, "i64") &&
                       !vex_cstr_eq(rt, "void") && !vex_cstr_eq(rt, "fn")) {
                (*outDst).u = (args[0].handle.id != 0u && args[0].handle.ptr != nullptr)
                                  ? (u64) (uintptr_t) args[0].handle.ptr
                                  : 0u;
            } else if (regs != nullptr && cm != nullptr && hreg < (*cm).regCount) {
                (*outDst).u = (u64) (uintptr_t) &regs[hreg];
            } else {
                (*outDst).u = (u64) (uintptr_t) &args[0];
            }
            return true;
        }
        if (vex_cstr_eq(methName, "size") || vex_cstr_eq(methName, "align")) {
            (*outDst).u = 8u;
            return true;
        }
        if (vex_cstr_eq(methName, "equals")) {
            if (argc < 2u) {
                (*outDst).b = false;
                return true;
            }
            u16 hreg = argRegHints ? argRegHints[0] : 0u;
            bool isSl = (cm && hreg < (*cm).regCount && (*cm).regTypes &&
                         ((*cm).regTypes[hreg].flags & VEX_CREG_SLICE) != 0u);
            const char * rt = vex_vm_reg_type_name((*t).unit, cm, hreg);
            if (!isSl && vex_cstr_eq(rt, "string")) {
                (*outDst).b = vex_str_eq(args[0].str, args[1].str);
            } else if (isSl) {
                (*outDst).b = (args[0].slice.ptr == args[1].slice.ptr &&
                               args[0].slice.len == args[1].slice.len);
            } else if (rt[0] != '\0' && !vex_vm_is_float_type(rt) && !vex_vm_is_unsigned_type(rt) &&
                       !vex_vm_is_bool_type(rt) && !vex_cstr_eq(rt, "i8") && !vex_cstr_eq(rt, "i16") &&
                       !vex_cstr_eq(rt, "i32") && !vex_cstr_eq(rt, "i64")) {
                (*outDst).b = (args[0].handle.id == args[1].handle.id &&
                               args[0].handle.ptr == args[1].handle.ptr);
            } else {
                (*outDst).b = (args[0].u == args[1].u);
            }
            return true;
        }
        if (vex_cstr_eq(methName, "hash")) {
            if (argc < 1u) {
                (*outDst).u = 0u;
                return true;
            }
            u16 hreg = argRegHints ? argRegHints[0] : 0u;
            bool isSl = (cm && hreg < (*cm).regCount && (*cm).regTypes &&
                         ((*cm).regTypes[hreg].flags & VEX_CREG_SLICE) != 0u);
            const char * rt = vex_vm_reg_type_name((*t).unit, cm, hreg);
            if (!isSl && vex_cstr_eq(rt, "string")) {
                u64 h = 14695981039346656037ULL;
                const char *sp = args[0].str.ptr;
                bytes slen = args[0].str.len;
                if (sp) {
                    for (bytes si = 0u; si < slen; si++) {
                        h = (h ^ (u64) (u8) sp[si]) * 1099511628211ULL;
                    }
                }
                (*outDst).u = h;
            } else {
                u64 h = args[0].u;
                if (isSl || (rt[0] != '\0' && !vex_vm_is_float_type(rt) &&
                             !vex_vm_is_unsigned_type(rt) && !vex_vm_is_bool_type(rt) &&
                             !vex_cstr_eq(rt, "i8") && !vex_cstr_eq(rt, "i16") &&
                             !vex_cstr_eq(rt, "i32") && !vex_cstr_eq(rt, "i64"))) {
                    u64 hi = (u64) (uintptr_t) args[0].handle.ptr;
                    h = h ^ (hi * 0x9e3779b97f4a7c15ULL);
                }
                h = (h ^ (h >> 33u)) * 0xff51afd7ed558ccdULL;
                h = (h ^ (h >> 33u)) * 0xc4ceb9fe1a85ec53ULL;
                h = h ^ (h >> 33u);
                (*outDst).u = h;
            }
            return true;
        }
        return true;
    }

    if (vex_cstr_eq(objName, "UTF8")) {
        if (vex_cstr_eq(methName, "toString") && argc > 0u) {
            VexSlice_utf8 sl;
            sl.ptr = (utf8 *) args[0].slice.ptr;
            sl.len = args[0].slice.len;
            (*outDst).str = vex_utf8_to_string((*t).arena, sl);
            return true;
        }
        if (vex_cstr_eq(methName, "fromString") && argc > 0u) {
            VexSlice_utf8 sl = vex_utf8_from_string((*t).arena, args[0].str);
            (*outDst).slice.ptr = sl.ptr;
            (*outDst).slice.len = sl.len;
            return true;
        }
        u8 ch = argc > 0u ? (u8) args[0].u : 0u;
        bool isAlpha = ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'));
        bool isDigit = (ch >= '0' && ch <= '9');
        if (vex_cstr_eq(methName, "isAlpha")) {
            (*outDst).b = isAlpha;
            return true;
        }
        if (vex_cstr_eq(methName, "isDigit")) {
            (*outDst).b = isDigit;
            return true;
        }
        if (vex_cstr_eq(methName, "isHex")) {
            (*outDst).b = isDigit || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
            return true;
        }
        if (vex_cstr_eq(methName, "isSpace")) {
            (*outDst).b = (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r');
            return true;
        }
        if (vex_cstr_eq(methName, "isIdentStart")) {
            (*outDst).b = isAlpha || ch == '_';
            return true;
        }
        if (vex_cstr_eq(methName, "isIdentPart")) {
            (*outDst).b = isAlpha || isDigit || ch == '_';
            return true;
        }
        return true;
    }

    if (vex_cstr_eq(objName, "Array")) {
        if (vex_cstr_eq(methName, "has") && argc >= 2u) {
            u16 hreg = argRegHints ? argRegHints[0] : 0u;
            const char * et = "";
            if (cm && hreg < (*cm).regCount && (*cm).regTypes) {
                et = vex_vm_name_str((*t).unit, (*cm).regTypes[hreg].elemTypeIdx);
            }
            bytes n = args[0].slice.len;
            if (!args[0].slice.ptr || n == 0u) {
                (*outDst).b = false;
                return true;
            }
            if (vex_cstr_eq(et, "string")) {
                const VexString *sp = (const VexString *) args[0].slice.ptr;
                for (bytes i = 0u; i < n; i++) {
                    if (vex_str_eq(sp[i], args[1].str)) {
                        (*outDst).b = true;
                        return true;
                    }
                }
            } else if (vex_cstr_eq(et, "i32") || vex_cstr_eq(et, "u32")) {
                const u32 *up = (const u32 *) args[0].slice.ptr;
                u32 target = (u32) args[1].u;
                for (bytes i = 0u; i < n; i++) {
                    if (up[i] == target) {
                        (*outDst).b = true;
                        return true;
                    }
                }
            } else {
                const i64 *ip = (const i64 *) args[0].slice.ptr;
                for (bytes i = 0u; i < n; i++) {
                    if (ip[i] == args[1].i) {
                        (*outDst).b = true;
                        return true;
                    }
                }
            }
            (*outDst).b = false;
            return true;
        }
        return true;
    }

    if (vex_cstr_eq(objName, "Struct")) {
        if (vex_cstr_eq(methName, "pairCount") && argc >= 1u) {
            (*outDst).u = (u64) (args[0].slice.len / 2u);
            return true;
        }
        if (vex_cstr_eq(methName, "leftAt") && argc >= 2u) {
            bytes idx = (bytes) args[1].u * 2u;
            if (!args[0].slice.ptr || idx >= args[0].slice.len) {
                (*outDst).i = -1;
            } else {
                (*outDst).i = ((const i64 *) args[0].slice.ptr)[idx];
            }
            return true;
        }
        if (vex_cstr_eq(methName, "rightAt") && argc >= 2u) {
            bytes idx = (bytes) args[1].u * 2u + 1u;
            if (!args[0].slice.ptr || idx >= args[0].slice.len) {
                (*outDst).i = -1;
            } else {
                (*outDst).i = ((const i64 *) args[0].slice.ptr)[idx];
            }
            return true;
        }
        if (vex_cstr_eq(methName, "hasLeft") && argc >= 2u) {
            bytes idx = (bytes) args[1].u * 2u;
            (*outDst).b = (args[0].slice.ptr != nullptr && idx < args[0].slice.len &&
                           ((const i64 *) args[0].slice.ptr)[idx] >= 0);
            return true;
        }
        if (vex_cstr_eq(methName, "hasRight") && argc >= 2u) {
            bytes idx = (bytes) args[1].u * 2u + 1u;
            (*outDst).b = (args[0].slice.ptr != nullptr && idx < args[0].slice.len &&
                           ((const i64 *) args[0].slice.ptr)[idx] >= 0);
            return true;
        }
        if (vex_cstr_eq(methName, "groupCount") && argc >= 2u) {
            bytes cnt = 0u;
            if (args[0].slice.ptr) {
                const i64 *kp = (const i64 *) args[0].slice.ptr;
                for (bytes i = 0u; i < args[0].slice.len; i++) {
                    if (kp[i] == args[1].i) {
                        cnt = cnt + 1u;
                    }
                }
            }
            (*outDst).u = (u64) cnt;
            return true;
        }
        if (vex_cstr_eq(methName, "distinctCount") && argc >= 1u) {
            bytes cnt = 0u;
            if (args[0].slice.ptr) {
                const i64 *kp = (const i64 *) args[0].slice.ptr;
                bytes n = args[0].slice.len;
                for (bytes i = 0u; i < n; i++) {
                    bool seen = false;
                    for (bytes j = 0u; j < i; j++) {
                        if (kp[j] == kp[i]) {
                            seen = true;
                            break;
                        }
                    }
                    if (!seen) {
                        cnt = cnt + 1u;
                    }
                }
            }
            (*outDst).u = (u64) cnt;
            return true;
        }
        if (argc >= 2u &&
            (vex_cstr_eq(methName, "join") || vex_cstr_eq(methName, "innerJoin") ||
             vex_cstr_eq(methName, "leftJoin") || vex_cstr_eq(methName, "rightJoin") ||
             vex_cstr_eq(methName, "fullJoin") || vex_cstr_eq(methName, "semiJoin") ||
             vex_cstr_eq(methName, "antiJoin"))) {
            u16 hreg = argRegHints ? argRegHints[0] : 0u;
            const char * et = "";
            if (cm && hreg < (*cm).regCount && (*cm).regTypes) {
                et = vex_vm_name_str((*t).unit, (*cm).regTypes[hreg].elemTypeIdx);
            }
            bool isStr = vex_cstr_eq(et, "string");
            bytes ln = args[0].slice.ptr ? args[0].slice.len : 0u;
            bytes rn = args[1].slice.ptr ? args[1].slice.len : 0u;
            const i64 *li = (const i64 *) args[0].slice.ptr;
            const i64 *ri = (const i64 *) args[1].slice.ptr;
            const char *const *ls = (const char *const *) args[0].slice.ptr;
            const char *const *rs = (const char *const *) args[1].slice.ptr;

            bool isSemi = vex_cstr_eq(methName, "semiJoin");
            bool isAnti = vex_cstr_eq(methName, "antiJoin");
            bool isLeft = vex_cstr_eq(methName, "leftJoin");
            bool isRight = vex_cstr_eq(methName, "rightJoin");
            bool isFull = vex_cstr_eq(methName, "fullJoin");

            bytes outLen = 0u;
            if (isSemi || isAnti) {
                for (bytes i = 0u; i < ln; i++) {
                    bool hit = false;
                    for (bytes j = 0u; j < rn; j++) {
                        bool eq = isStr ? vex_cstr_eq(ls[i], rs[j]) : (li[i] == ri[j]);
                        if (eq) {
                            hit = true;
                            break;
                        }
                    }
                    if ((isSemi && hit) || (isAnti && !hit)) {
                        outLen = outLen + 1u;
                    }
                }
                i64 *out = outLen > 0u ? (i64 *) vex_vm_arena_zalloc((*t).arena, outLen, sizeof(i64)) : nullptr;
                bytes pos = 0u;
                for (bytes i = 0u; i < ln && out && pos < outLen; i++) {
                    bool hit = false;
                    for (bytes j = 0u; j < rn; j++) {
                        bool eq = isStr ? vex_cstr_eq(ls[i], rs[j]) : (li[i] == ri[j]);
                        if (eq) {
                            hit = true;
                            break;
                        }
                    }
                    if ((isSemi && hit) || (isAnti && !hit)) {
                        out[pos] = (i64) i;
                        pos = pos + 1u;
                    }
                }
                (*outDst).slice.ptr = out;
                (*outDst).slice.len = out ? outLen : 0u;
                return true;
            }

            bytes pairs = 0u;
            if (isRight) {
                for (bytes j = 0u; j < rn; j++) {
                    bool matched = false;
                    for (bytes i = 0u; i < ln; i++) {
                        bool eq = isStr ? vex_cstr_eq(ls[i], rs[j]) : (li[i] == ri[j]);
                        if (eq) {
                            pairs = pairs + 1u;
                            matched = true;
                        }
                    }
                    if (!matched) {
                        pairs = pairs + 1u;
                    }
                }
            } else {
                for (bytes i = 0u; i < ln; i++) {
                    bool matched = false;
                    for (bytes j = 0u; j < rn; j++) {
                        bool eq = isStr ? vex_cstr_eq(ls[i], rs[j]) : (li[i] == ri[j]);
                        if (eq) {
                            pairs = pairs + 1u;
                            matched = true;
                        }
                    }
                    if (!matched && (isLeft || isFull)) {
                        pairs = pairs + 1u;
                    }
                }
                if (isFull) {
                    for (bytes j = 0u; j < rn; j++) {
                        bool matched = false;
                        for (bytes i = 0u; i < ln; i++) {
                            bool eq = isStr ? vex_cstr_eq(ls[i], rs[j]) : (li[i] == ri[j]);
                            if (eq) {
                                matched = true;
                                break;
                            }
                        }
                        if (!matched) {
                            pairs = pairs + 1u;
                        }
                    }
                }
            }
            outLen = pairs * 2u;
            i64 *out = outLen > 0u ? (i64 *) vex_vm_arena_zalloc((*t).arena, outLen, sizeof(i64)) : nullptr;
            bytes pos = 0u;
            if (isRight) {
                for (bytes j = 0u; j < rn && out; j++) {
                    bool matched = false;
                    for (bytes i = 0u; i < ln; i++) {
                        bool eq = isStr ? vex_cstr_eq(ls[i], rs[j]) : (li[i] == ri[j]);
                        if (eq && pos + 1u < outLen) {
                            out[pos] = (i64) i;
                            out[pos + 1u] = (i64) j;
                            pos = pos + 2u;
                            matched = true;
                        }
                    }
                    if (!matched && pos + 1u < outLen) {
                        out[pos] = -1;
                        out[pos + 1u] = (i64) j;
                        pos = pos + 2u;
                    }
                }
            } else {
                for (bytes i = 0u; i < ln && out; i++) {
                    bool matched = false;
                    for (bytes j = 0u; j < rn; j++) {
                        bool eq = isStr ? vex_cstr_eq(ls[i], rs[j]) : (li[i] == ri[j]);
                        if (eq && pos + 1u < outLen) {
                            out[pos] = (i64) i;
                            out[pos + 1u] = (i64) j;
                            pos = pos + 2u;
                            matched = true;
                        }
                    }
                    if (!matched && (isLeft || isFull) && pos + 1u < outLen) {
                        out[pos] = (i64) i;
                        out[pos + 1u] = -1;
                        pos = pos + 2u;
                    }
                }
                if (isFull && out) {
                    for (bytes j = 0u; j < rn; j++) {
                        bool matched = false;
                        for (bytes i = 0u; i < ln; i++) {
                            bool eq = isStr ? vex_cstr_eq(ls[i], rs[j]) : (li[i] == ri[j]);
                            if (eq) {
                                matched = true;
                                break;
                            }
                        }
                        if (!matched && pos + 1u < outLen) {
                            out[pos] = -1;
                            out[pos + 1u] = (i64) j;
                            pos = pos + 2u;
                        }
                    }
                }
            }
            (*outDst).slice.ptr = out;
            (*outDst).slice.len = out ? outLen : 0u;
            return true;
        }
        return true;
    }

    if (vex_cstr_eq(objName, "Compiler") && vex_cstr_eq(methName, "lastError")) {
        (*outDst).str = vex_str_from_cstr(vex_vm_dup_cstr((*t).arena, (*t).lastError));
        return true;
    }

    if (vex_cstr_eq(objName, "Compiler") && vex_cstr_eq(methName, "unload")) {
        (*outDst).b = false;
        if (argc < 1u || args[0].handle.id == 0u || !(*t).dynMods) {
            return true;
        }
        u32 slot = (u32) (args[0].handle.id - 1u);
        if (slot >= (*t).dynModCount) {
            return true;
        }
        VexVmDynMod *dm = &(*t).dynMods[slot];
        if (((*dm).modFlags & 1u) != 0u) {
            return true;
        }
        (*dm).modFlags = (*dm).modFlags | 1u;
        if ((*dm).jitCtx != nullptr) {
            vex_jit_destroy((VexJitContext *) (*dm).jitCtx);
        }
        if ((*dm).arena != nullptr) {
            vex_arena_destroy((*dm).arena);
        }
        (*dm).unit = nullptr;
        (*dm).jitCtx = nullptr;
        (*dm).fastEntries = nullptr;
        (*dm).arena = nullptr;
        (*dm).methodCount = 0u;
        (*outDst).b = true;
        return true;
    }

    if (vex_cstr_eq(objName, "Compiler") &&
        (vex_cstr_eq(methName, "loadSource") || vex_cstr_eq(methName, "loadFile"))) {
        bool isSource = vex_cstr_eq(methName, "loadSource");
        if (argc < 1u || !args[0].str.ptr) {
            vex_vm_set_last_error(t, isSource ? "Compiler.loadSource requires non-null source"
                                              : "Compiler.loadFile requires non-null path");
            return true;
        }
        if (isSource) {
            if (!s_compileSourceFn) {
                vex_vm_set_last_error(t, "Compiler.loadSource requires scripting runtime (vexrun-script)");
                return true;
            }
        } else {
            if (!s_compileFileFn) {
                vex_vm_set_last_error(t, "Compiler.loadFile requires scripting runtime (vexrun-script)");
                return true;
            }
        }
        const char * arg0Cstr = vex_vm_cstr((*t).arena, args[0].str);
        uint8_t *rawBytes = nullptr;
        size_t rawLen = 0u;
        char errBuf[512];
        errBuf[0] = '\0';
        bool compiled = false;
        if (isSource) {
            compiled = s_compileSourceFn(args[0].str.ptr, args[0].str.len, "Script.vex", false,
                                         &rawBytes, &rawLen, errBuf, sizeof(errBuf));
        } else {
            compiled = s_compileFileFn(arg0Cstr, false,
                                       &rawBytes, &rawLen, errBuf, sizeof(errBuf));
        }
        if (!compiled || !rawBytes || rawLen == 0u) {
            vex_vm_set_last_error(t, errBuf[0] != '\0' ? errBuf : "in-memory compilation failed");
            if (rawBytes && s_freeBytesFn) {
                s_freeBytesFn(rawBytes);
            }
            return true;
        }
        VexArena *modArena = vex_arena_create((bytes) 16u * 1024u, 1024u);
        if (!modArena) {
            if (s_freeBytesFn) {
                s_freeBytesFn(rawBytes);
            }
            vex_vm_set_last_error(t, "failed to allocate module arena");
            return true;
        }
        VexVmUnit *du = (VexVmUnit *) vex_vm_arena_zalloc(modArena, 1u, sizeof(VexVmUnit));
        const char * srcLabel = isSource ? "Script.vex" : arg0Cstr;
        bool loaded = (du != nullptr) && vex_vm_load_bytes(modArena, rawBytes, (bytes) rawLen, srcLabel, du);
        if (s_freeBytesFn) {
            s_freeBytesFn(rawBytes);
        }
        if (!loaded) {
            vex_arena_destroy(modArena);
            vex_vm_set_last_error(t, "failed to load compiled bytecode");
            return true;
        }
        (*du).trustedProofs = !(*t).forceUntrusted;
        if (!(*du).trustedProofs) {
            vex_vm_strip_proof_flags(du);
        }
        void *djPtr = nullptr;
        if ((*t).jitCtx != nullptr && vex_jit_is_supported()) {
            VexJitContext *dj = vex_jit_create(modArena);
            if (dj) {
                if (vex_jit_add_unit(dj, du) && vex_jit_compile_all(dj)) {
                    djPtr = dj;
                } else {
                    vex_jit_destroy(dj);
                }
            }
        }
        if ((*t).dynModCount >= (*t).dynModCap) {
            u32 nextCap = (*t).dynModCap > 0u ? (*t).dynModCap * 2u : 8u;
            VexVmDynMod *nextArr = (VexVmDynMod *) vex_vm_arena_zalloc((*t).arena, (bytes) nextCap, sizeof(VexVmDynMod));
            if (!nextArr) {
                if (djPtr) {
                    vex_jit_destroy((VexJitContext *) djPtr);
                }
                vex_arena_destroy(modArena);
                vex_vm_set_last_error(t, "failed to grow module table");
                return true;
            }
            if ((*t).dynMods && (*t).dynModCount > 0u) {
                memcpy(nextArr, (*t).dynMods, (bytes) (*t).dynModCount * sizeof(VexVmDynMod));
            }
            (*t).dynMods = nextArr;
            (*t).dynModCap = nextCap;
        }
        u32 slot = (*t).dynModCount;
        void **fastEntries = nullptr;
        if (djPtr && (*du).methodCount > 0u) {
            VexJitContext *dj = (VexJitContext *) djPtr;
            if ((*dj).execMem) {
                fastEntries = (void **) vex_vm_arena_zalloc(
                    modArena, (bytes) (*du).methodCount, sizeof(void *));
                if (fastEntries) {
                    u8 *base = (u8 *) (*dj).execMem;
                    for (u32 k = 0u; k < (*dj).methodCount; k++) {
                        const VexJitMethod *jm = &(*dj).methods[k];
                        if ((*jm).unit == du && (*jm).hasFastAbi && (*jm).method &&
                            (*jm).methodIdx < (*du).methodCount) {
                            fastEntries[(*jm).methodIdx] = base + (*jm).fastOff;
                        }
                    }
                }
            }
        }
        (*t).dynMods[slot].unit = du;
        (*t).dynMods[slot].jitCtx = djPtr;
        (*t).dynMods[slot].fastEntries = fastEntries;
        (*t).dynMods[slot].arena = modArena;
        (*t).dynMods[slot].methodCount = (*du).methodCount;
        (*t).dynMods[slot].modFlags = 0u;
        (*t).dynMods[slot].reserved0 = 0u;
        (*t).dynMods[slot].reserved1 = 0u;
        (*t).dynMods[slot].reserved2 = 0u;
        (*t).dynModCount = slot + 1u;
        vex_vm_set_last_error(t, "");
        (*outDst).handle.id = (u64) (slot + 1u);
        (*outDst).handle.ptr = du;
        return true;
    }

    if (vex_cstr_eq(objName, "Compiler") &&
        (vex_cstr_eq(methName, "load") || vex_cstr_eq(methName, "loadUntrusted") ||
         vex_cstr_eq(methName, "loadTrusted"))) {
        bool isForceUntrusted = vex_cstr_eq(methName, "loadUntrusted");
        bool isLoadTrusted = vex_cstr_eq(methName, "loadTrusted");
        if (argc < 1u || !args[0].str.ptr || args[0].str.len == 0u) {
            return true;
        }
        const char * modPath = vex_vm_cstr((*t).arena, args[0].str);
        u8 pinnedKey[32];
        if (isLoadTrusted) {
            if (argc < 2u || !args[1].str.ptr || !vex_crypto_load_key32(vex_vm_cstr((*t).arena, args[1].str), pinnedKey)) {
                return true;
            }
        }
        VexArena *modArena = vex_arena_create((bytes) 16u * 1024u, 1024u);
        if (!modArena) {
            return true;
        }
        VexVmUnit *du = (VexVmUnit *) vex_vm_arena_zalloc(modArena, 1u, sizeof(VexVmUnit));
        if (!du || !vex_vm_load_file(modArena, modPath, du)) {
            vex_arena_destroy(modArena);
            return true;
        }
        if (isLoadTrusted) {
            if (!(*du).hasSignature || !(*du).sigValid ||
                memcmp((*du).signerPubKey, pinnedKey, 32u) != 0) {
                fprintf(stderr, "error: [VEX-SIG]: '%s' failed pinned Ed25519 verification in Compiler.loadTrusted\n",
                        modPath);
                vex_arena_destroy(modArena);
                return true;
            }
            (*du).trustedProofs = !(*t).forceUntrusted;
            if (!(*du).trustedProofs) {
                vex_vm_strip_proof_flags(du);
            }
        } else {
            bool allowed = vex_vm_apply_trust_policy(du, modPath, true,
                                                     (*t).forceUntrusted || isForceUntrusted,
                                                     (*t).requireSigned,
                                                     (*t).trustKeys, (*t).trustKeyCount);
            if (!allowed) {
                vex_arena_destroy(modArena);
                return true;
            }
        }
        void *djPtr = nullptr;
        if ((*t).jitCtx != nullptr && vex_jit_is_supported()) {
            VexJitContext *dj = vex_jit_create(modArena);
            if (dj) {
                if (vex_jit_add_unit(dj, du) && vex_jit_compile_all(dj)) {
                    djPtr = dj;
                } else {
                    vex_jit_destroy(dj);
                }
            }
        }
        if ((*t).dynModCount >= (*t).dynModCap) {
            u32 nextCap = (*t).dynModCap > 0u ? (*t).dynModCap * 2u : 8u;
            VexVmDynMod *nextArr = (VexVmDynMod *) vex_vm_arena_zalloc((*t).arena, (bytes) nextCap, sizeof(VexVmDynMod));
            if (!nextArr) {
                if (djPtr) {
                    vex_jit_destroy((VexJitContext *) djPtr);
                }
                vex_arena_destroy(modArena);
                return true;
            }
            if ((*t).dynMods && (*t).dynModCount > 0u) {
                memcpy(nextArr, (*t).dynMods, (bytes) (*t).dynModCount * sizeof(VexVmDynMod));
            }
            (*t).dynMods = nextArr;
            (*t).dynModCap = nextCap;
        }
        u32 slot = (*t).dynModCount;
        void **fastEntries = nullptr;
        if (djPtr && (*du).methodCount > 0u) {
            VexJitContext *dj = (VexJitContext *) djPtr;
            if ((*dj).execMem) {
                fastEntries = (void **) vex_vm_arena_zalloc(
                    modArena, (bytes) (*du).methodCount, sizeof(void *));
                if (fastEntries) {
                    u8 *base = (u8 *) (*dj).execMem;
                    for (u32 k = 0u; k < (*dj).methodCount; k++) {
                        const VexJitMethod *jm = &(*dj).methods[k];
                        if ((*jm).unit == du && (*jm).hasFastAbi && (*jm).method &&
                            (*jm).methodIdx < (*du).methodCount) {
                            fastEntries[(*jm).methodIdx] = base + (*jm).fastOff;
                        }
                    }
                }
            }
        }
        (*t).dynMods[slot].unit = du;
        (*t).dynMods[slot].jitCtx = djPtr;
        (*t).dynMods[slot].fastEntries = fastEntries;
        (*t).dynMods[slot].arena = modArena;
        (*t).dynMods[slot].methodCount = (*du).methodCount;
        (*t).dynMods[slot].modFlags = 0u;
        (*t).dynMods[slot].reserved0 = 0u;
        (*t).dynMods[slot].reserved1 = 0u;
        (*t).dynMods[slot].reserved2 = 0u;
        (*t).dynModCount = slot + 1u;
        (*outDst).handle.id = (u64) (slot + 1u);
        (*outDst).handle.ptr = du;
        return true;
    }

    if (vex_cstr_eq(objName, "Class")) {
        if (vex_cstr_eq(methName, "of")) {
            if (argc >= 1u) {
                const VexVmUnit *resolved = vex_vm_resolve_value_unit(t, cm, argRegHints, args[0], 0u);
                (*outDst).handle = vex_vm_class_handle_for_unit(t, resolved);
            }
            return true;
        }
        if (vex_cstr_eq(methName, "isInstance")) {
            if (argc >= 2u && args[1].handle.ptr) {
                const VexVmUnit *targetUnit = (const VexVmUnit *) args[1].handle.ptr;
                if (vex_vm_is_valid_unit(t, targetUnit, args[1].handle.id) && (*targetUnit).className) {
                    const VexVmUnit *valUnit = vex_vm_resolve_value_unit(t, cm, argRegHints, args[0], 0u);
                    if (valUnit) {
                        (*outDst).b = vex_vm_unit_inherits_from(t, valUnit, (*targetUnit).className);
                    }
                }
            }
            return true;
        }
        if (vex_cstr_eq(methName, "equals")) {
            if (argc >= 2u) {
                (*outDst).b = (args[0].handle.ptr != nullptr && args[0].handle.ptr == args[1].handle.ptr);
            }
            return true;
        }
        if (argc < 1u || !args[0].handle.ptr) {
            return true;
        }
        const VexVmUnit *du = (const VexVmUnit *) args[0].handle.ptr;
        if (!vex_vm_is_valid_unit(t, du, args[0].handle.id)) {
            return true;
        }
        if (vex_cstr_eq(methName, "name")) {
            (*outDst).str = vex_str_from_cstr((*du).className ? (*du).className : "");
            return true;
        }
        if (vex_cstr_eq(methName, "size")) {
            (*outDst).u = (u64) (*du).structSize;
            return true;
        }
        if (vex_cstr_eq(methName, "fields")) {
            vex_vm_collect_class_fields(t, du, &(*outDst).slice);
            return true;
        }
        if (vex_cstr_eq(methName, "functions")) {
            vex_vm_collect_class_functions(t, du, &(*outDst).slice);
            return true;
        }
        if (vex_cstr_eq(methName, "interfaces")) {
            vex_vm_collect_class_interfaces(t, du, &(*outDst).slice);
            return true;
        }
        if (vex_cstr_eq(methName, "hasAnnotation")) {
            if (argc >= 2u && args[1].str.ptr) {
                for (u32 i = 0u; i < (*du).annotCount; i++) {
                    const VexVmAnnot *ae = &(*du).annots[i];
                    if ((*ae).targetKind == 0u && (*ae).retention == 2u &&
                        vex_str_eq(vex_str_from_cstr(vex_vm_name_str(du, (*ae).nameIdx)), args[1].str)) {
                        (*outDst).b = true;
                        break;
                    }
                }
            }
            return true;
        }
        if (vex_cstr_eq(methName, "annotationCount")) {
            u64 cnt = 0u;
            for (u32 i = 0u; i < (*du).annotCount; i++) {
                if ((*du).annots[i].targetKind == 0u && (*du).annots[i].retention == 2u) {
                    cnt = cnt + 1u;
                }
            }
            (*outDst).u = cnt;
            return true;
        }
        if (vex_cstr_eq(methName, "annotationName")) {
            (*outDst).str = VEX_STR_EMPTY;
            if (argc >= 2u) {
                u64 want = (u64) args[1].i;
                u64 cur = 0u;
                for (u32 i = 0u; i < (*du).annotCount; i++) {
                    const VexVmAnnot *ae = &(*du).annots[i];
                    if ((*ae).targetKind == 0u && (*ae).retention == 2u) {
                        if (cur == want) {
                            (*outDst).str = vex_str_from_cstr(vex_vm_name_str(du, (*ae).nameIdx));
                            break;
                        }
                        cur = cur + 1u;
                    }
                }
            }
            return true;
        }
        if (vex_cstr_eq(methName, "annotationArg")) {
            (*outDst).str = VEX_STR_EMPTY;
            if (argc >= 3u && args[1].str.ptr && args[2].i >= 0) {
                u64 argIdx = (u64) args[2].i;
                for (u32 i = 0u; i < (*du).annotCount; i++) {
                    const VexVmAnnot *ae = &(*du).annots[i];
                    if ((*ae).targetKind == 0u && (*ae).retention == 2u &&
                        vex_str_eq(vex_str_from_cstr(vex_vm_name_str(du, (*ae).nameIdx)), args[1].str)) {
                        if (argIdx < (u64) (*ae).argCount && (*ae).argStrIdx) {
                            (*outDst).str = vex_str_from_cstr(vex_vm_name_str(du, (*ae).argStrIdx[argIdx]));
                        }
                        break;
                    }
                }
            }
            return true;
        }
        if (vex_cstr_eq(methName, "fieldHasAnnotation")) {
            if (argc >= 3u && args[1].str.ptr && args[2].str.ptr) {
                for (u32 fi = 0u; fi < (*du).fieldCount; fi++) {
                    if (vex_str_eq(vex_str_from_cstr(vex_vm_name_str(du, (*du).fields[fi].nameIdx)), args[1].str)) {
                        for (u32 i = 0u; i < (*du).annotCount; i++) {
                            const VexVmAnnot *ae = &(*du).annots[i];
                            if ((*ae).targetKind == 1u && (*ae).targetIdx == (u16) fi &&
                                (*ae).retention == 2u &&
                                vex_str_eq(vex_str_from_cstr(vex_vm_name_str(du, (*ae).nameIdx)), args[2].str)) {
                                (*outDst).b = true;
                                break;
                            }
                        }
                        break;
                    }
                }
            }
            return true;
        }
        if (vex_cstr_eq(methName, "fieldAnnotationArg")) {
            (*outDst).str = VEX_STR_EMPTY;
            if (argc >= 4u && args[1].str.ptr && args[2].str.ptr && args[3].i >= 0) {
                u64 argIdx = (u64) args[3].i;
                for (u32 fi = 0u; fi < (*du).fieldCount; fi++) {
                    if (vex_str_eq(vex_str_from_cstr(vex_vm_name_str(du, (*du).fields[fi].nameIdx)), args[1].str)) {
                        for (u32 i = 0u; i < (*du).annotCount; i++) {
                            const VexVmAnnot *ae = &(*du).annots[i];
                            if ((*ae).targetKind == 1u && (*ae).targetIdx == (u16) fi &&
                                (*ae).retention == 2u &&
                                vex_str_eq(vex_str_from_cstr(vex_vm_name_str(du, (*ae).nameIdx)), args[2].str)) {
                                if (argIdx < (u64) (*ae).argCount && (*ae).argStrIdx) {
                                    (*outDst).str = vex_str_from_cstr(vex_vm_name_str(du, (*ae).argStrIdx[argIdx]));
                                }
                                break;
                            }
                        }
                        break;
                    }
                }
            }
            return true;
        }
        if (vex_cstr_eq(methName, "methodHasAnnotation")) {
            if (argc >= 3u && args[1].str.ptr && args[2].str.ptr) {
                for (u32 mi = 0u; mi < (*du).methodCount; mi++) {
                    if (vex_str_eq(vex_str_from_cstr(vex_vm_name_str(du, (*du).methods[mi].nameIdx)), args[1].str)) {
                        for (u32 i = 0u; i < (*du).annotCount; i++) {
                            const VexVmAnnot *ae = &(*du).annots[i];
                            if ((*ae).targetKind == 2u && (*ae).targetIdx == (u16) mi &&
                                (*ae).retention == 2u &&
                                vex_str_eq(vex_str_from_cstr(vex_vm_name_str(du, (*ae).nameIdx)), args[2].str)) {
                                (*outDst).b = true;
                                break;
                            }
                        }
                        break;
                    }
                }
            }
            return true;
        }
        if (vex_cstr_eq(methName, "methodAnnotationArg")) {
            (*outDst).str = VEX_STR_EMPTY;
            if (argc >= 4u && args[1].str.ptr && args[2].str.ptr && args[3].i >= 0) {
                u64 argIdx = (u64) args[3].i;
                for (u32 mi = 0u; mi < (*du).methodCount; mi++) {
                    if (vex_str_eq(vex_str_from_cstr(vex_vm_name_str(du, (*du).methods[mi].nameIdx)), args[1].str)) {
                        for (u32 i = 0u; i < (*du).annotCount; i++) {
                            const VexVmAnnot *ae = &(*du).annots[i];
                            if ((*ae).targetKind == 2u && (*ae).targetIdx == (u16) mi &&
                                (*ae).retention == 2u &&
                                vex_str_eq(vex_str_from_cstr(vex_vm_name_str(du, (*ae).nameIdx)), args[2].str)) {
                                if (argIdx < (u64) (*ae).argCount && (*ae).argStrIdx) {
                                    (*outDst).str = vex_str_from_cstr(vex_vm_name_str(du, (*ae).argStrIdx[argIdx]));
                                }
                                break;
                            }
                        }
                        break;
                    }
                }
            }
            return true;
        }
        return true;
    }

    if (vex_cstr_eq(objName, "Field")) {
        if (argc < 1u || !args[0].handle.ptr) {
            return true;
        }
        const VexVmReflectField *fd = (const VexVmReflectField *) args[0].handle.ptr;
        if (vex_cstr_eq(methName, "name")) {
            (*outDst).str = (*fd).name;
            return true;
        }
        if (vex_cstr_eq(methName, "type")) {
            (*outDst).handle = (*fd).type;
            return true;
        }
        if (vex_cstr_eq(methName, "offset")) {
            (*outDst).u = (*fd).offset;
            return true;
        }
        if (vex_cstr_eq(methName, "isFinal")) {
            (*outDst).b = ((*fd).isFinal != 0u);
            return true;
        }
        return true;
    }

    if (vex_cstr_eq(objName, "Type")) {
        if (vex_cstr_eq(methName, "ofTag")) {
            if (argc >= 1u) {
                (*outDst).handle.id = args[0].u;
                (*outDst).handle.ptr = nullptr;
            }
            return true;
        }
        if (vex_cstr_eq(methName, "equals")) {
            if (argc >= 2u) {
                (*outDst).b = (args[0].handle.id != 0u && args[0].handle.id == args[1].handle.id);
            }
            return true;
        }
        u64 tag = (argc >= 1u) ? args[0].handle.id : 0u;
        const VexVmUnit *matchedUnit = nullptr;
        if (tag != 0u) {
            const VexVmUnit *cand = (*t).unit;
            if (cand && (*cand).className && vex_vm_type_tag((*cand).className) == tag) {
                matchedUnit = cand;
            }
            for (u32 ui = 0u; !matchedUnit && (*t).extraUnits && ui < (*t).extraUnitCount; ui++) {
                const VexVmUnit *eu = (*t).extraUnits[ui];
                if (eu && (*eu).className && vex_vm_type_tag((*eu).className) == tag) {
                    matchedUnit = eu;
                }
            }
        }
        if (vex_cstr_eq(methName, "isClass")) {
            (*outDst).b = (matchedUnit != nullptr);
            return true;
        }
        if (vex_cstr_eq(methName, "isPrimitive")) {
            (*outDst).b = (tag != 0u && matchedUnit == nullptr);
            return true;
        }
        if (vex_cstr_eq(methName, "asClass")) {
            if (matchedUnit) {
                (*outDst).handle = vex_vm_class_handle_for_unit(t, matchedUnit);
            }
            return true;
        }
        if (vex_cstr_eq(methName, "name") || vex_cstr_eq(methName, "size")) {
            if (matchedUnit) {
                if (vex_cstr_eq(methName, "name")) {
                    (*outDst).str = vex_str_from_cstr((*matchedUnit).className ? (*matchedUnit).className : "");
                } else {
                    (*outDst).u = (u64) (*matchedUnit).structSize;
                }
                return true;
            }
            static const char *const kPrimNames[] = {
                "u8", "i8", "bool", "utf8", "u16", "i16",
                "u32", "i32", "f32", "u64", "i64", "f64",
                "bytes", "fix64", "string", "u128", "i128",
                "void", "fn", "any"
            };
            static const u64 kPrimSizes[] = {
                1u, 1u, 1u, 1u, 2u, 2u,
                4u, 4u, 4u, 8u, 8u, 8u,
                8u, 8u, 16u, 16u, 16u,
                0u, 0u, 24u
            };
            for (u32 pi = 0u; pi < 20u; pi++) {
                if (vex_vm_type_tag(kPrimNames[pi]) == tag) {
                    if (vex_cstr_eq(methName, "name")) {
                        (*outDst).str = vex_str_from_cstr(kPrimNames[pi]);
                    } else {
                        (*outDst).u = kPrimSizes[pi];
                    }
                    return true;
                }
            }
            return true;
        }
        return true;
    }

    if (vex_cstr_eq(objName, "Function") && vex_cstr_eq(methName, "get")) {
        if (argc < 2u || args[0].handle.id == 0u || !args[1].str.ptr) {
            return true;
        }
        u32 slot = (u32) (args[0].handle.id - 1u);
        if (slot >= (*t).dynModCount || !(*t).dynMods || !(*t).dynMods[slot].unit) {
            return true;
        }
        const VexVmUnit *du = (*t).dynMods[slot].unit;
        for (u32 mi = 0u; mi < (*du).methodCount; mi++) {
            const VexVmMethod *m = &(*du).methods[mi];
            if (((*m).flags & VEX_CFN_EXPORT) == 0u) {
                continue;
            }
            const char * mname = vex_vm_name_str(du, (*m).nameIdx);
            if (vex_str_eq(vex_str_from_cstr(mname), args[1].str)) {
                (*outDst).u = (((u64) (slot + 1u)) << 32u) | (u64) (mi + 1u);
                return true;
            }
        }
        return true;
    }

    if (vex_cstr_eq(objName, "Math")) {
        f64 x = (argc >= 1u) ? args[0].f : 0.0;
        f64 y = (argc >= 2u) ? args[1].f : 0.0;
        f64 z = (argc >= 3u) ? args[2].f : 0.0;
        if (vex_cstr_eq(methName, "sin")) {
            (*outDst).f = sin(x);
            return true;
        }
        if (vex_cstr_eq(methName, "cos")) {
            (*outDst).f = cos(x);
            return true;
        }
        if (vex_cstr_eq(methName, "tan")) {
            (*outDst).f = tan(x);
            return true;
        }
        if (vex_cstr_eq(methName, "tanh")) {
            (*outDst).f = tanh(x);
            return true;
        }
        if (vex_cstr_eq(methName, "asin")) {
            (*outDst).f = asin(x);
            return true;
        }
        if (vex_cstr_eq(methName, "acos")) {
            (*outDst).f = acos(x);
            return true;
        }
        if (vex_cstr_eq(methName, "atan")) {
            (*outDst).f = atan(x);
            return true;
        }
        if (vex_cstr_eq(methName, "atan2")) {
            (*outDst).f = atan2(x, y);
            return true;
        }
        if (vex_cstr_eq(methName, "sqrt")) {
            (*outDst).f = sqrt(x);
            return true;
        }
        if (vex_cstr_eq(methName, "invSqrt")) {
            f64 s = sqrt(x);
            (*outDst).f = (s != 0.0) ? (1.0 / s) : 0.0;
            return true;
        }
        if (vex_cstr_eq(methName, "pow")) {
            (*outDst).f = pow(x, y);
            return true;
        }
        if (vex_cstr_eq(methName, "exp")) {
            (*outDst).f = exp(x);
            return true;
        }
        if (vex_cstr_eq(methName, "log")) {
            (*outDst).f = log(x);
            return true;
        }
        if (vex_cstr_eq(methName, "log2")) {
            (*outDst).f = log2(x);
            return true;
        }
        if (vex_cstr_eq(methName, "log10")) {
            (*outDst).f = log10(x);
            return true;
        }
        if (vex_cstr_eq(methName, "abs")) {
            (*outDst).f = fabs(x);
            return true;
        }
        if (vex_cstr_eq(methName, "floor")) {
            (*outDst).f = floor(x);
            return true;
        }
        if (vex_cstr_eq(methName, "ceil")) {
            (*outDst).f = ceil(x);
            return true;
        }
        if (vex_cstr_eq(methName, "round")) {
            (*outDst).f = round(x);
            return true;
        }
        if (vex_cstr_eq(methName, "roundi")) {
            (*outDst).i = (i64) llround(x);
            return true;
        }
        if (vex_cstr_eq(methName, "trunc")) {
            (*outDst).f = trunc(x);
            return true;
        }
        if (vex_cstr_eq(methName, "fract")) {
            (*outDst).f = x - floor(x);
            return true;
        }
        if (vex_cstr_eq(methName, "min")) {
            (*outDst).f = (x < y) ? x : y;
            return true;
        }
        if (vex_cstr_eq(methName, "max")) {
            (*outDst).f = (x > y) ? x : y;
            return true;
        }
        if (vex_cstr_eq(methName, "clamp")) {
            (*outDst).f = vex_math_clamp_f64(x, y, z);
            return true;
        }
        if (vex_cstr_eq(methName, "lerp")) {
            (*outDst).f = x + (y - x) * z;
            return true;
        }
        if (vex_cstr_eq(methName, "sign")) {
            (*outDst).f = (x > 0.0) ? 1.0 : ((x < 0.0) ? -1.0 : 0.0);
            return true;
        }
        if (vex_cstr_eq(methName, "smoothstep")) {
            f64 denom = y - x;
            f64 tt = (denom != 0.0) ? vex_math_clamp_f64((z - x) / denom, 0.0, 1.0) : 0.0;
            (*outDst).f = tt * tt * (3.0 - 2.0 * tt);
            return true;
        }
        if (vex_cstr_eq(methName, "hypot")) {
            (*outDst).f = hypot(x, y);
            return true;
        }
        if (vex_cstr_eq(methName, "fma")) {
            (*outDst).f = fma(x, y, z);
            return true;
        }
        if (vex_cstr_eq(methName, "radians")) {
            (*outDst).f = x * (3.14159265358979323846 / 180.0);
            return true;
        }
        if (vex_cstr_eq(methName, "degrees")) {
            (*outDst).f = x * (180.0 / 3.14159265358979323846);
            return true;
        }
        return true;
    }

    (void) cm;
    (void) regs;
    (void) argRegHints;
    return true;
}

fn vex_vm_thread_destroy(VexVmThread *t)
{
    if (!t || !(*t).dynMods) {
        return;
    }
    for (u32 i = 0u; i < (*t).dynModCount; i++) {
        if ((*t).dynMods[i].jitCtx != nullptr) {
            vex_jit_destroy((VexJitContext *) (*t).dynMods[i].jitCtx);
            (*t).dynMods[i].jitCtx = nullptr;
        }
        if ((*t).dynMods[i].arena != nullptr) {
            vex_arena_destroy((*t).dynMods[i].arena);
            (*t).dynMods[i].arena = nullptr;
        }
    }
}

bool vex_vm_exec_call_indirect(VexVmThread *t, u64 fnHandle, const VexVmVal *args, u16 argc, VexVmVal *outRet)
{
    if (outRet) {
        memset(outRet, 0, sizeof(VexVmVal));
    }
    if (!t || fnHandle == 0u) {
        if (t) {
            (*t).trapped = true;
            (*t).exitCode = 1;
        }
        fprintf(stderr, "error: [VEX-VM]: null function handle call\n");
        return false;
    }
    u32 slotPlus = (u32) (fnHandle >> 32u);
    u32 miPlus = (u32) (fnHandle & 0xFFFFFFFFu);
    if (miPlus == 0u) {
        (*t).trapped = true;
        (*t).exitCode = 1;
        fprintf(stderr, "error: [VEX-VM]: invalid function handle\n");
        return false;
    }
    VexVmUnit *targetUnit = nullptr;
    void *targetJit = nullptr;
    VexArena *targetArena = nullptr;
    if (slotPlus == 0u) {
        targetUnit = (*t).mainUnit ? (*t).mainUnit : (*t).unit;
        targetJit = (*t).mainJitCtx;
        targetArena = (*t).mainArena;
        if (!targetUnit || (miPlus - 1u) >= (*targetUnit).methodCount) {
            (*t).trapped = true;
            (*t).exitCode = 1;
            fprintf(stderr, "error: [VEX-VM]: invalid function handle method\n");
            return false;
        }
    } else {
        if ((slotPlus - 1u) >= (*t).dynModCount || !(*t).dynMods) {
            (*t).trapped = true;
            (*t).exitCode = 1;
            fprintf(stderr, "error: [VEX-VM]: invalid function handle\n");
            return false;
        }
        VexVmDynMod dm = (*t).dynMods[slotPlus - 1u];
        if ((dm.modFlags & 1u) != 0u) {
            (*t).trapped = true;
            (*t).exitCode = 1;
            fprintf(stderr, "error: [VEX-VM]: called unloaded module\n");
            return false;
        }
        if (!dm.unit || (miPlus - 1u) >= (*dm.unit).methodCount) {
            (*t).trapped = true;
            (*t).exitCode = 1;
            fprintf(stderr, "error: [VEX-VM]: invalid function handle method\n");
            return false;
        }
        targetUnit = dm.unit;
        targetJit = dm.jitCtx;
        targetArena = dm.arena;
        const VexVmMethod *chkM = &(*targetUnit).methods[miPlus - 1u];
        if ((((*chkM).flags & (VEX_CFN_EXPORT | VEX_CFN_LAMBDA)) == 0u) &&
            ((*t).curDynSlotPlus != slotPlus)) {
            (*t).trapped = true;
            (*t).exitCode = 1;
            fprintf(stderr, "error: [VEX-VM]: target method is not #export\n");
            return false;
        }
    }
    const VexVmMethod *m = &(*targetUnit).methods[miPlus - 1u];
    VexVmUnit *prevUnit = (*t).unit;
    void *prevJit = (*t).jitCtx;
    VexArena *prevArena = (*t).arena;
    u32 prevSlotPlus = (*t).curDynSlotPlus;
    (*t).unit = targetUnit;
    (*t).jitCtx = targetJit;
    if (targetArena != nullptr) {
        (*t).arena = targetArena;
    }
    (*t).curDynSlotPlus = slotPlus;
    bool ok = false;
    if (targetJit != nullptr) {
        VexJitContext *dj = (VexJitContext *) targetJit;
        const VexJitMethod *jm = nullptr;
        for (u32 k = 0u; k < (*dj).methodCount; k++) {
            if ((*dj).methods[k].method == m) {
                jm = &(*dj).methods[k];
                break;
            }
        }
        if (jm) {
            ok = vex_jit_call_method(dj, t, jm, args, argc, outRet);
        } else {
            ok = vex_vm_call_method(t, m, args, argc, outRet);
        }
    } else {
        ok = vex_vm_call_method(t, m, args, argc, outRet);
    }
    (*t).unit = prevUnit;
    (*t).jitCtx = prevJit;
    (*t).arena = prevArena;
    (*t).curDynSlotPlus = prevSlotPlus;
    return ok;
}

bool vex_vm_exec_cap(VexVmThread *t, const VexVmInstr *ins,
                     const VexVmVal *args, u16 argc, VexVmVal *outDst)
{
    u16 capOp = (*ins).a;
    u16 capBit = (*ins).b;
    u64 reqMask = (capBit < 64u) ? (1ULL << capBit) : VEX_CAP_ALL;
    memset(outDst, 0, sizeof(VexVmVal));

    if (!vex_vm_check_cap_gate(t, reqMask, "CALL_CAP")) {
        return false;
    }

    switch (capOp) {
        case VEX_CAP_OP_SYS_OS_NAME:
            (*outDst).str = vex_str_from_cstr(vex_cap_sys_os_name((*t).caps));
            return true;
        case VEX_CAP_OP_SYS_ARCH:
            (*outDst).str = vex_str_from_cstr(vex_cap_sys_arch((*t).caps));
            return true;
        case VEX_CAP_OP_SYS_CPU_COUNT:
            (*outDst).u = (u64) vex_cap_sys_cpu_count((*t).caps);
            return true;
        case VEX_CAP_OP_SYS_PAGE_SIZE:
            (*outDst).u = (u64) vex_cap_sys_page_size((*t).caps);
            return true;
        case VEX_CAP_OP_SYS_NANO_TIME:
            (*outDst).i = vex_cap_sys_nano_time((*t).caps);
            return true;
        case VEX_CAP_OP_SYS_MILLIS:
            (*outDst).i = vex_cap_sys_millis((*t).caps);
            return true;
        case VEX_CAP_OP_SYS_ENV: {
            const char * name = argc > 0u ? vex_vm_cstr((*t).arena, args[0].str) : "";
            (*outDst).str = vex_str_from_cstr(vex_cap_sys_env((*t).caps, name));
            return true;
        }
        case VEX_CAP_OP_SYS_HAS_GPU: {
            VexCapGpuProbe probe;
            memset(&probe, 0, sizeof(probe));
            (*outDst).b = vex_cap_sys_probe_gpu((*t).caps, &probe) && probe.hasGpu;
            return true;
        }
        case VEX_CAP_OP_SYS_HAS_RAYTRACING: {
            VexCapGpuProbe probe;
            memset(&probe, 0, sizeof(probe));
            (*outDst).b = vex_cap_sys_probe_gpu((*t).caps, &probe) && probe.hasRayTracing;
            return true;
        }
        case VEX_CAP_OP_IO_FILE_EXISTS: {
            const char * path = argc > 0u ? vex_vm_cstr((*t).arena, args[0].str) : "";
            (*outDst).b = vex_cap_io_file_exists((*t).caps, path);
            return true;
        }
        case VEX_CAP_OP_IO_FILE_READ_ALL: {
            const char * path = argc > 0u ? vex_vm_cstr((*t).arena, args[0].str) : "";
            VexSlice_u8 sl = vex_cap_io_file_read_all((*t).caps, (*t).arena, path);
            (*outDst).slice.ptr = sl.ptr;
            (*outDst).slice.len = sl.len;
            return true;
        }
        case VEX_CAP_OP_IO_FILE_WRITE_ALL: {
            const char * path = argc > 0u ? vex_vm_cstr((*t).arena, args[0].str) : "";
            VexSlice_u8 src;
            src.ptr = argc > 1u ? (u8 *) args[1].slice.ptr : nullptr;
            src.len = argc > 1u ? args[1].slice.len : 0u;
            (*outDst).b = vex_cap_io_file_write_all((*t).caps, path, src);
            return true;
        }
        case VEX_CAP_OP_THREAD_CURRENT_ID:
            (*outDst).u = vex_cap_thread_current_id((*t).caps);
            return true;
        case VEX_CAP_OP_THREAD_SLEEP_MS:
            vex_cap_thread_sleep_ms((*t).caps, argc > 0u ? args[0].u : 0u);
            return true;
        case VEX_CAP_OP_IO_PROC_SPAWN: {
            const char * exePath = argc > 0u ? vex_vm_cstr((*t).arena, args[0].str) : "";
            const VexString *procArgs = argc > 1u ? (const VexString *) args[1].slice.ptr : nullptr;
            bytes procArgLen = argc > 1u ? args[1].slice.len : 0u;
            const char **cArgs = nullptr;
            if (procArgs && procArgLen > 0u) {
                cArgs = (const char **) vex_vm_arena_zalloc((*t).arena, procArgLen, sizeof(const char *));
                if (cArgs) {
                    for (bytes pi = 0u; pi < procArgLen; pi++) {
                        cArgs[pi] = vex_vm_cstr((*t).arena, procArgs[pi]);
                    }
                }
            }
            bool captureStdout = argc > 2u ? args[2].b : false;
            bool pipeStdin = argc > 3u ? args[3].b : false;
            (*outDst).u = vex_cap_proc_spawn((*t).caps, exePath, (const char *const *) cArgs, procArgLen, captureStdout, pipeStdin);
            return true;
        }
        case VEX_CAP_OP_IO_PROC_READ: {
            u64 procHandle = argc > 0u ? args[0].u : 0u;
            VexSlice_u8 dst;
            dst.ptr = argc > 1u ? (u8 *) args[1].slice.ptr : nullptr;
            dst.len = argc > 1u ? args[1].slice.len : 0u;
            (*outDst).i = vex_cap_proc_read((*t).caps, procHandle, dst);
            return true;
        }
        case VEX_CAP_OP_IO_PROC_WRITE: {
            u64 procHandle = argc > 0u ? args[0].u : 0u;
            VexSlice_u8 src;
            src.ptr = argc > 1u ? (u8 *) args[1].slice.ptr : nullptr;
            src.len = argc > 1u ? args[1].slice.len : 0u;
            (*outDst).i = vex_cap_proc_write((*t).caps, procHandle, src);
            return true;
        }
        case VEX_CAP_OP_IO_PROC_WAIT: {
            u64 procHandle = argc > 0u ? args[0].u : 0u;
            (*outDst).i = (i64) vex_cap_proc_wait((*t).caps, procHandle);
            return true;
        }
        case VEX_CAP_OP_IO_PROC_CLOSE: {
            u64 procHandle = argc > 0u ? args[0].u : 0u;
            vex_cap_proc_close((*t).caps, procHandle);
            return true;
        }
        case VEX_CAP_OP_GPU_IS_AVAILABLE:
            (*outDst).b = vex_cap_gpu_is_available((*t).caps);
            return true;
        case VEX_CAP_OP_GPU_DEVICE_CREATE:
            (*outDst).u = vex_cap_gpu_device_create((*t).caps);
            return true;
        case VEX_CAP_OP_GPU_DEVICE_DESTROY:
            vex_cap_gpu_device_destroy((*t).caps, argc > 0u ? args[0].u : 0u);
            return true;
        case VEX_CAP_OP_GPU_DEVICE_NAME:
            (*outDst).str = vex_str_from_cstr(vex_cap_gpu_device_name((*t).caps, argc > 0u ? args[0].u : 0u));
            return true;
        case VEX_CAP_OP_GPU_WAIT_IDLE:
            (*outDst).b = vex_cap_gpu_wait_idle((*t).caps, argc > 0u ? args[0].u : 0u);
            return true;
        case VEX_CAP_OP_GPU_BUFFER_ALLOC:
            (*outDst).u = vex_cap_gpu_buffer_alloc((*t).caps,
                                                   argc > 0u ? args[0].u : 0u,
                                                   argc > 1u ? (bytes) args[1].u : 0u);
            return true;
        case VEX_CAP_OP_GPU_BUFFER_FREE:
            vex_cap_gpu_buffer_free((*t).caps, argc > 0u ? args[0].u : 0u);
            return true;
        case VEX_CAP_OP_GPU_BUFFER_SIZE:
            (*outDst).u = (u64) vex_cap_gpu_buffer_size((*t).caps, argc > 0u ? args[0].u : 0u);
            return true;
        case VEX_CAP_OP_GPU_BUFFER_WRITE: {
            VexSlice_u8 src;
            src.ptr = argc > 2u ? (u8 *) args[2].slice.ptr : nullptr;
            src.len = argc > 2u ? args[2].slice.len : 0u;
            (*outDst).b = vex_cap_gpu_buffer_write((*t).caps,
                                                   argc > 0u ? args[0].u : 0u,
                                                   argc > 1u ? (bytes) args[1].u : 0u,
                                                   src,
                                                   argc > 3u ? (bytes) args[3].u : 0u,
                                                   argc > 4u ? (bytes) args[4].u : 0u);
            return true;
        }
        case VEX_CAP_OP_GPU_BUFFER_READ: {
            VexSlice_u8 dst;
            dst.ptr = argc > 2u ? (u8 *) args[2].slice.ptr : nullptr;
            dst.len = argc > 2u ? args[2].slice.len : 0u;
            (*outDst).b = vex_cap_gpu_buffer_read((*t).caps,
                                                  argc > 0u ? args[0].u : 0u,
                                                  argc > 1u ? (bytes) args[1].u : 0u,
                                                  dst,
                                                  argc > 3u ? (bytes) args[3].u : 0u,
                                                  argc > 4u ? (bytes) args[4].u : 0u);
            return true;
        }
        case VEX_CAP_OP_GPU_PIPELINE_DESTROY:
            vex_cap_gpu_pipeline_destroy((*t).caps, argc > 0u ? args[0].handle.id : 0u);
            return true;
        case VEX_CAP_OP_GPU_DISPATCH_1D: {
            u64 devH = argc > 0u ? (u64) (uintptr_t) args[0].handle.ptr : 0u;
            u64 pipeH = argc > 0u ? args[0].handle.id : 0u;
            u64 b0 = argc > 1u ? args[1].u : 0u;
            u64 b1 = argc > 2u ? args[2].u : 0u;
            u64 b2 = argc > 3u ? args[3].u : 0u;
            u32 threads = argc > 4u ? (u32) args[4].u : 0u;
            (*outDst).b = vex_cap_gpu_dispatch_1d((*t).caps, devH, pipeH, b0, b1, b2, threads);
            return true;
        }
        default:
            fprintf(stderr, "error: [VEX-VM]: unsupported CALL_CAP op 0x%04x\n", (u32) capOp);
            (*t).trapped = true;
            (*t).exitCode = 1;
            return false;
    }
}

static void vex_vm_read_field(const void *base, u32 offset, u32 sizeBytes, bool isSigned, VexVmVal *dst)
{
    const u8 *p = (const u8 *) base + offset;
    memset(dst, 0, sizeof(VexVmVal));
    if (sizeBytes == 1u) {
        if (isSigned) {
            i8 v = 0;
            memcpy(&v, p, 1u);
            (*dst).i = (i64) v;
        } else {
            u8 v = 0u;
            memcpy(&v, p, 1u);
            (*dst).u = (u64) v;
        }
    } else if (sizeBytes == 2u) {
        if (isSigned) {
            i16 v = 0;
            memcpy(&v, p, 2u);
            (*dst).i = (i64) v;
        } else {
            u16 v = 0u;
            memcpy(&v, p, 2u);
            (*dst).u = (u64) v;
        }
    } else if (sizeBytes == 4u) {
        if (isSigned) {
            i32 v = 0;
            memcpy(&v, p, 4u);
            (*dst).i = (i64) v;
        } else {
            u32 v = 0u;
            memcpy(&v, p, 4u);
            (*dst).u = (u64) v;
        }
    } else if (sizeBytes == 8u) {
        memcpy(&(*dst).u, p, 8u);
    } else if (sizeBytes == 16u) {
        memcpy(&(*dst).slice, p, 16u);
    } else if (sizeBytes <= sizeof(VexVmVal)) {
        memcpy(dst, p, (bytes) sizeBytes);
    }
}

static void vex_vm_write_field(void *base, u32 offset, u32 sizeBytes, const VexVmVal *src)
{
    u8 *p = (u8 *) base + offset;
    if (sizeBytes == 1u) {
        u8 v = (u8) (*src).u;
        memcpy(p, &v, 1u);
    } else if (sizeBytes == 2u) {
        u16 v = (u16) (*src).u;
        memcpy(p, &v, 2u);
    } else if (sizeBytes == 4u) {
        u32 v = (u32) (*src).u;
        memcpy(p, &v, 4u);
    } else if (sizeBytes == 8u) {
        memcpy(p, &(*src).u, 8u);
    } else if (sizeBytes == 16u) {
        memcpy(p, &(*src).slice, 16u);
    } else if (sizeBytes <= sizeof(VexVmVal)) {
        memcpy(p, src, (bytes) sizeBytes);
    }
}

static void vex_vm_read_elem(const void *base, bytes idx, bytes elemSize, bool isSigned, VexVmVal *dst)
{
    const u8 *p = (const u8 *) base + (idx * elemSize);
    memset(dst, 0, sizeof(VexVmVal));
    if (elemSize == 1u) {
        if (isSigned) {
            i8 v = 0;
            memcpy(&v, p, 1u);
            (*dst).i = (i64) v;
        } else {
            u8 v = 0u;
            memcpy(&v, p, 1u);
            (*dst).u = (u64) v;
        }
    } else if (elemSize == 2u) {
        if (isSigned) {
            i16 v = 0;
            memcpy(&v, p, 2u);
            (*dst).i = (i64) v;
        } else {
            u16 v = 0u;
            memcpy(&v, p, 2u);
            (*dst).u = (u64) v;
        }
    } else if (elemSize == 4u) {
        if (isSigned) {
            i32 v = 0;
            memcpy(&v, p, 4u);
            (*dst).i = (i64) v;
        } else {
            u32 v = 0u;
            memcpy(&v, p, 4u);
            (*dst).u = (u64) v;
        }
    } else if (elemSize == 8u) {
        memcpy(&(*dst).u, p, 8u);
    } else if (elemSize == 16u) {
        memcpy(&(*dst).slice, p, 16u);
    } else if (elemSize == 24u) {
        memcpy(&(*dst).anyVal, p, 24u);
    } else if (elemSize <= sizeof(VexVmVal)) {
        memcpy(dst, p, elemSize);
    }
}

static void vex_vm_write_elem(void *base, bytes idx, bytes elemSize, const VexVmVal *src)
{
    u8 *p = (u8 *) base + (idx * elemSize);
    if (elemSize == 1u) {
        u8 v = (u8) (*src).u;
        memcpy(p, &v, 1u);
    } else if (elemSize == 2u) {
        u16 v = (u16) (*src).u;
        memcpy(p, &v, 2u);
    } else if (elemSize == 4u) {
        u32 v = (u32) (*src).u;
        memcpy(p, &v, 4u);
    } else if (elemSize == 8u) {
        memcpy(p, &(*src).u, 8u);
    } else if (elemSize == 16u) {
        memcpy(p, &(*src).slice, 16u);
    } else if (elemSize == 24u) {
        memcpy(p, &(*src).anyVal, 24u);
    } else if (elemSize <= sizeof(VexVmVal)) {
        memcpy(p, src, elemSize);
    }
}

bytes vex_vm_elem_size_for_reg(const VexVmUnit *unit, const VexVmMethod *cm, u16 reg, u16 hint)
{
    if (cm && reg < (*cm).regCount && (*cm).regTypes) {
        u16 eti = (*cm).regTypes[reg].elemTypeIdx;
        const char * et = vex_vm_name_str(unit, eti);
        if (vex_cstr_eq(et, "Field") || vex_cstr_eq(et, "Class") || vex_cstr_eq(et, "Function")) {
            return sizeof(VexVmHandleVal);
        }
        if (hint > 0u) {
            return (bytes) hint;
        }
        if (et[0] != '\0') {
            return vex_vm_type_size_bytes(et, false);
        }
    }
    if (hint > 0u) {
        return (bytes) hint;
    }
    return 8u;
}

fn vex_vm_do_cast(const VexVmUnit *unit, const VexVmMethod *cm,
                  u16 dstReg, u16 srcReg, VexVmVal srcVal, VexVmVal *outDst)
{
    const char * dt = vex_vm_reg_type_name(unit, cm, dstReg);
    const char * st = vex_vm_reg_type_name(unit, cm, srcReg);
    memset(outDst, 0, sizeof(VexVmVal));

    bool dstF = vex_vm_is_float_type(dt);
    bool srcF = vex_vm_is_float_type(st);
    bool dstU = vex_vm_is_unsigned_type(dt);
    bool srcU = vex_vm_is_unsigned_type(st);
    bool dstQ = vex_vm_is_fix64_type(dt);
    bool srcQ = vex_vm_is_fix64_type(st);

    if (dstQ && !srcQ) {
        if (srcF) {
            (*outDst).i = vex_fix64_from_f64(srcVal.f);
        } else if (srcU) {
            (*outDst).i = vex_fix64_from_i64((i64) srcVal.u);
        } else {
            (*outDst).i = vex_fix64_from_i64(srcVal.i);
        }
        return;
    }
    if (srcQ && !dstQ) {
        if (dstF) {
            f64 fv = vex_fix64_to_f64(srcVal.i);
            (*outDst).f = vex_cstr_eq(dt, "f32") ? (f64) ((f32) fv) : fv;
            return;
        }
        if (vex_vm_is_bool_type(dt)) {
            (*outDst).b = (srcVal.i != 0);
            return;
        }
        i64 whole = vex_fix64_to_i64(srcVal.i);
        if (dstU) {
            (*outDst).u = (u64) whole;
        } else {
            (*outDst).i = whole;
        }
        return;
    }
    if (dstF) {
        f64 fv = srcF ? srcVal.f : (srcU ? (f64) srcVal.u : (f64) srcVal.i);
        (*outDst).f = vex_cstr_eq(dt, "f32") ? (f64) ((f32) fv) : fv;
        return;
    }
    if (dstU) {
        u64 uv = srcF ? (u64) srcVal.f : srcVal.u;
        if (vex_cstr_eq(dt, "bit1")) {
            uv = uv & 1u;
        } else if (vex_cstr_eq(dt, "bit2")) {
            uv = uv & 3u;
        } else if (vex_cstr_eq(dt, "bit4")) {
            uv = uv & 15u;
        } else if (vex_cstr_eq(dt, "u8") || vex_cstr_eq(dt, "bit8")) {
            uv = (u64) ((u8) uv);
        } else if (vex_cstr_eq(dt, "u16") || vex_cstr_eq(dt, "bit16")) {
            uv = (u64) ((u16) uv);
        } else if (vex_cstr_eq(dt, "u32") || vex_cstr_eq(dt, "bit32") || vex_cstr_eq(dt, "rgba8")) {
            uv = (u64) ((u32) uv);
        }
        (*outDst).u = uv;
        return;
    }
    if (vex_vm_is_bool_type(dt)) {
        (*outDst).b = (srcF ? (srcVal.f != 0.0) : (srcVal.u != 0u));
        return;
    }
    i64 iv = srcF ? (i64) srcVal.f : (srcU ? (i64) srcVal.u : srcVal.i);
    if (vex_cstr_eq(dt, "i8")) {
        iv = (i64) ((i8) iv);
    } else if (vex_cstr_eq(dt, "i16")) {
        iv = (i64) ((i16) iv);
    } else if (vex_cstr_eq(dt, "i32")) {
        iv = (i64) ((i32) iv);
    }
    (*outDst).i = iv;
}

bool vex_vm_find_field_meta(const VexVmUnit *unit, u16 nameIdx, u32 *outOffset, u32 *outSize)
{
    if (!unit || !(*unit).fields || (*unit).fieldCount == 0u) {
        return false;
    }
    const char * want = vex_vm_name_str(unit, nameIdx);
    for (u32 i = 0u; i < (*unit).fieldCount; i++) {
        if ((*unit).fields[i].nameIdx == nameIdx ||
            vex_cstr_eq(vex_vm_name_str(unit, (*unit).fields[i].nameIdx), want)) {
            *outOffset = (*unit).fields[i].offsetBytes;
            *outSize = (*unit).fields[i].sizeBytes > 0u ? (*unit).fields[i].sizeBytes : 8u;
            return true;
        }
    }
    return false;
}

/**
 * Executes a single method in the thread's unit with capability gating
 * and optional automatic frame scrubbing on return.
 * @param t      VM execution thread
 * @param method method descriptor to execute
 * @param args   incoming argument values
 * @param argc   number of incoming arguments
 * @param outRet receives return value (may be nullptr)
 * @return true on clean return, false on denial or trap
 */
fn vex_vm_method_loc(const VexVmUnit *unit, const VexVmMethod *m, u32 pc,
                     const char * fallbackFile, const char * *outFile, u32 *outLine, u16 *outCol)
{
    const char * file = (unit && (*unit).sourceFilename && (*unit).sourceFilename[0] != '\0')
                      ? (*unit).sourceFilename
                      : (fallbackFile ? fallbackFile : "?");
    u32 line = pc + 1u;
    u16 col = 0u;
    if (m && (*m).instrLines && pc < (*m).instrCount && (*m).instrLines[pc] > 0u) {
        line = (*m).instrLines[pc];
        if ((*m).instrCols) {
            col = (*m).instrCols[pc];
        }
    }
    if (outFile) {
        *outFile = file;
    }
    if (outLine) {
        *outLine = line;
    }
    if (outCol) {
        *outCol = col;
    }
}

bool vex_vm_call_guarded(VexVmThread *t, u32 methodIdx, const VexVmVal *args, u16 argc, VexVmVal *outRet)
{
    if (!t || !(*t).unit || methodIdx >= (*(*t).unit).methodCount) {
        if (t) {
            snprintf((*t).lastError, sizeof((*t).lastError), "invalid method index %u", methodIdx);
            (*t).trapped = true;
            (*t).exitCode = 1;
        }
        return false;
    }
    VexVmUnit *prevUnit = (*t).unit;
    void *prevJit = (*t).jitCtx;
    VexArena *prevArena = (*t).arena;
    u32 prevDepth = (*t).depth;
    VexArenaMark mark = vex_arena_enter(prevArena);
    (*t).lastError[0] = '\0';
    (*t).trapped = false;
    (*t).exitCode = 0;

    VexTrapFrame tf;
    vex_trap_frame_push(&tf);
    if (setjmp(tf.env) == 0) {
        const VexVmMethod *m = &(*prevUnit).methods[methodIdx];
        bool ok = false;
        if (prevJit != nullptr) {
            VexJitContext *jc = (VexJitContext *) prevJit;
            const VexJitMethod *jm = nullptr;
            for (u32 k = 0u; k < (*jc).methodCount; k++) {
                if ((*jc).methods[k].method == m) {
                    jm = &(*jc).methods[k];
                    break;
                }
            }
            if (jm) {
                ok = vex_jit_call_method(jc, t, jm, args, argc, outRet);
            } else {
                ok = vex_vm_call_method(t, m, args, argc, outRet);
            }
        } else {
            ok = vex_vm_call_method(t, m, args, argc, outRet);
        }
        vex_trap_frame_pop(&tf);
        return ok;
    } else {
        (*t).unit = prevUnit;
        (*t).jitCtx = prevJit;
        (*t).arena = prevArena;
        (*t).depth = prevDepth;
        vex_arena_leave(mark);
        snprintf((*t).lastError, sizeof((*t).lastError), "%s:%u: %s",
                 tf.file ? tf.file : "?", tf.line, tf.msgBuf);
        (*t).trapped = true;
        (*t).exitCode = 1;
        return false;
    }
}

bool vex_vm_call_method(VexVmThread *t, const VexVmMethod *method,
                        const VexVmVal *args, u16 argc, VexVmVal *outRet)
{
    if (!t || !method || !(*t).unit) {
        return false;
    }
    if (outRet) {
        memset(outRet, 0, sizeof(VexVmVal));
    }
    const char * mname = vex_vm_name_str((*t).unit, (*method).nameIdx);
    if (!vex_vm_check_cap_gate(t, (*method).requiredCaps, mname)) {
        return false;
    }
    if ((*t).depth >= (*t).maxDepth) {
        fprintf(stderr, "error: [VEX-VM]: call stack depth limit exceeded in '%s'\n", mname);
        (*t).trapped = true;
        (*t).exitCode = 1;
        return false;
    }
    if ((*t).fuelLimit > 0u) {
        (*t).fuelUsed = (*t).fuelUsed + 1u;
        if ((*t).fuelUsed > (*t).fuelLimit) {
            snprintf((*t).lastError, sizeof((*t).lastError), "execution fuel budget exceeded");
            (*t).trapped = true;
            (*t).exitCode = 1;
            return false;
        }
    }

    u16 regCount = (*method).regCount;
    VexVmVal stackRegs[64];
    VexArenaMark frameMark;
    memset(&frameMark, 0, sizeof(frameMark));
    bool usedTempArena = false;
    VexVmVal *regs = nullptr;
    if (regCount > 0u) {
        if (regCount <= 64u) {
            memset(stackRegs, 0, (bytes) regCount * sizeof(VexVmVal));
            regs = stackRegs;
        } else {
            VexArena *tmpArena = vex_ctx_temp();
            frameMark = vex_arena_enter(tmpArena);
            usedTempArena = true;
            regs = (VexVmVal *) vex_vm_arena_zalloc(tmpArena, (bytes) regCount, sizeof(VexVmVal));
            if (!regs) {
                vex_arena_leave(frameMark);
                (*t).trapped = true;
                (*t).exitCode = 1;
                return false;
            }
        }
    }
    VexVmVal callArgs[VEX_VM_MAX_ARGS];
    u16 callArgCount = 0u;
    memset(callArgs, 0, sizeof(callArgs));

    for (u16 p = 0u; p < (*method).paramCount && p < argc && p < regCount; p++) {
        regs[p] = args[p];
    }

    (*t).depth = (*t).depth + 1u;
    VexVmVal retVal;
    memset(&retVal, 0, sizeof(VexVmVal));
    bool ok = true;
    const VexVmUnit *unit = (*t).unit;
    const VexVmInstr *instrs = (*method).instrs;
    u32 instrCount = (*method).instrCount;
    const u32 *labelPcs = (*method).labelPcs;
    const u8 *rk = (*method).regKinds;
    const u8 *rck = (*method).regCastKinds;
    const u16 *resz = (*method).regElemSizes;
    u8 rkFallback[64];
    u8 rckFallback[64];
    u16 reszFallback[64];
    if (regCount > 0u && (!rk || !rck || !resz)) {
        u8 *rkBuf = rkFallback;
        u8 *rckBuf = rckFallback;
        u16 *reszBuf = reszFallback;
        if (regCount > 64u) {
            if (!usedTempArena) {
                frameMark = vex_arena_enter(vex_ctx_temp());
                usedTempArena = true;
            }
            VexArena *tmpArena = vex_ctx_temp();
            rkBuf = (u8 *) vex_vm_arena_zalloc(tmpArena, (bytes) regCount, sizeof(u8));
            rckBuf = (u8 *) vex_vm_arena_zalloc(tmpArena, (bytes) regCount, sizeof(u8));
            reszBuf = (u16 *) vex_vm_arena_zalloc(tmpArena, (bytes) regCount, sizeof(u16));
        }
        if (rkBuf && rckBuf && reszBuf) {
            for (u16 r = 0u; r < regCount; r++) {
                const char *rtn = vex_vm_reg_type_name(unit, method, r);
                u8 rfl = (*method).regTypes ? (*method).regTypes[r].flags : 0u;
                rkBuf[r] = vex_vm_classify_reg_kind(rtn, rfl);
                rckBuf[r] = vex_vm_classify_cast_kind(rtn);
                const char *ret = (*method).regTypes ? vex_vm_name_str(unit, (*method).regTypes[r].elemTypeIdx) : "";
                if (vex_cstr_eq(ret, "Field") || vex_cstr_eq(ret, "Class") || vex_cstr_eq(ret, "Function")) {
                    reszBuf[r] = (u16) (0x8000u | (u16) sizeof(VexVmHandleVal));
                } else if (ret[0] != '\0') {
                    reszBuf[r] = (u16) vex_vm_type_size_bytes(ret, false);
                } else {
                    reszBuf[r] = 0u;
                }
            }
            rk = rkBuf;
            rck = rckBuf;
            resz = reszBuf;
        }
    }
    u16 argRegHints[VEX_VM_MAX_ARGS];
    memset(argRegHints, 0, sizeof(argRegHints));

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wgnu-label-as-value"
#define VEX_VM_U &&L_VM_UNKNOWN
#define VEX_VM_U4 VEX_VM_U, VEX_VM_U, VEX_VM_U, VEX_VM_U
#define VEX_VM_U16 VEX_VM_U4, VEX_VM_U4, VEX_VM_U4, VEX_VM_U4
    static const void * const dispatch[256] = {
        &&L_VM_NOP, &&L_VM_CONST_I64, &&L_VM_CONST_F64, &&L_VM_CONST_STR,
        &&L_VM_CONST_BOOL, &&L_VM_CONST_NULL, &&L_VM_MOV, VEX_VM_U,
        VEX_VM_U4, VEX_VM_U4,
        &&L_VM_ADD, &&L_VM_SUB, &&L_VM_MUL, &&L_VM_DIV,
        &&L_VM_MOD, &&L_VM_BAND, &&L_VM_BOR, &&L_VM_BXOR,
        &&L_VM_SHL, &&L_VM_SHR, &&L_VM_NEG, &&L_VM_NOT,
        &&L_VM_BNOT, &&L_VM_BIT_WINDOW, VEX_VM_U, VEX_VM_U,
        &&L_VM_CMP_EQ, &&L_VM_CMP_NEQ, &&L_VM_CMP_LT, &&L_VM_CMP_LTE,
        &&L_VM_CMP_GT, &&L_VM_CMP_GTE, &&L_VM_AND, &&L_VM_OR,
        VEX_VM_U4, VEX_VM_U4,
        &&L_VM_CAST, &&L_VM_BITCAST, VEX_VM_U, VEX_VM_U,
        VEX_VM_U4, VEX_VM_U4, VEX_VM_U4,
        &&L_VM_GET_FIELD, &&L_VM_SET_FIELD, &&L_VM_ALLOC_OBJ, &&L_VM_DECONSTRUCT,
        &&L_VM_ALLOC_SLICE, &&L_VM_INDEX_GET, &&L_VM_INDEX_SET, &&L_VM_SLICE_SUB,
        &&L_VM_SLICE_LEN, &&L_VM_GET_MODVAR, &&L_VM_SET_MODVAR, &&L_VM_SECURE_ALLOC,
        &&L_VM_SECURE_READ, &&L_VM_SECURE_WRITE, &&L_VM_SECURE_WIPE, &&L_VM_RANGE_MAKE,
        &&L_VM_CALL_LOCAL, &&L_VM_CALL_EXTERN, &&L_VM_CALL_CLASS, &&L_VM_CALL_BUILTIN,
        &&L_VM_ARG, &&L_VM_CALL_CAP, &&L_VM_GPU_FROM_DISCRETE, &&L_VM_CALL_INDIRECT,
        &&L_VM_CONST_FN, &&L_VM_RANGE_START, &&L_VM_RANGE_END, VEX_VM_U,
        VEX_VM_U4,
        &&L_VM_LABEL, &&L_VM_JMP, &&L_VM_BR_IF_FALSE, VEX_VM_U,
        VEX_VM_U4, VEX_VM_U4, VEX_VM_U4,
        &&L_VM_RET, &&L_VM_RET_VOID, &&L_VM_TRAP, VEX_VM_U,
        VEX_VM_U4, VEX_VM_U4, VEX_VM_U4,
        VEX_VM_U16, VEX_VM_U16, VEX_VM_U16, VEX_VM_U16,
        VEX_VM_U16, VEX_VM_U16, VEX_VM_U16, VEX_VM_U16
    };
#undef VEX_VM_U16
#undef VEX_VM_U4
#undef VEX_VM_U
#define VEX_VM_LOAD_INS() \
    do { \
        if (ip >= ipEnd) { goto done; } \
        goto *dispatch[(*ip).op]; \
    } while (0)
#define VEX_VM_NEXT() do { ip = ip + 1; VEX_VM_LOAD_INS(); } while (0)
#define VEX_VM_JUMP(tgt) do { ip = instrs + (tgt); VEX_VM_LOAD_INS(); } while (0)
#define VEX_VM_CASE(opMacro, lblName) lblName:
    const VexVmInstr *ip = instrs;
    const VexVmInstr *ipEnd = instrs + instrCount;
    VEX_VM_LOAD_INS();
#else
#define VEX_VM_NEXT() break
#define VEX_VM_JUMP(tgt) do { ip = instrs + (tgt); continue; } while (0)
#define VEX_VM_CASE(opMacro, lblName) case opMacro:
    const VexVmInstr *ip = instrs;
    const VexVmInstr *ipEnd = instrs + instrCount;
    while (ip < ipEnd) {
        switch ((*ip).op) {
#endif
#define VEX_VM_CMP_FINISH(dstReg, condVal) \
    do { \
        bool vexCmpRes_ = (condVal); \
        regs[(dstReg)].b = vexCmpRes_; \
        if (ip + 1 < ipEnd && ip[1].op == VEX_OP_BR_IF_FALSE_VAL && ip[1].a == (dstReg)) { \
            if (!vexCmpRes_) { \
                u32 tgt_ = labelPcs[ip[1].dst]; \
                if (tgt_ <= (u32) ((ip + 1) - instrs) && (*t).fuelLimit > 0u) { \
                    (*t).fuelUsed = (*t).fuelUsed + 1u; \
                    if ((*t).fuelUsed > (*t).fuelLimit) { \
                        snprintf((*t).lastError, sizeof((*t).lastError), "execution fuel budget exceeded"); \
                        ok = false; \
                        (*t).trapped = true; \
                        (*t).exitCode = 1; \
                        goto done; \
                    } \
                } \
                VEX_VM_JUMP(tgt_); \
            } \
            ip = ip + 1; \
        } \
        VEX_VM_NEXT(); \
    } while (0)
            VEX_VM_CASE(VEX_OP_NOP_VAL, L_VM_NOP)
            VEX_VM_CASE(VEX_OP_LABEL_VAL, L_VM_LABEL)
                VEX_VM_NEXT();

            VEX_VM_CASE(VEX_OP_CONST_I64_VAL, L_VM_CONST_I64) {
                u16 dst = (*ip).dst;
                if (dst < regCount) {
                    regs[dst].i = (i64) (*ip).imm;
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CONST_F64_VAL, L_VM_CONST_F64) {
                u16 dst = (*ip).dst;
                if (dst < regCount) {
                    regs[dst].f = vex_vm_bits_to_f64((*ip).imm);
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CONST_STR_VAL, L_VM_CONST_STR) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                if (dst < regCount) {
                    const char * txt = vex_vm_name_str(unit, a);
                    bytes tlen = (unit && (u32) a < (*unit).nameCount && (*unit).names[a].text)
                                     ? (bytes) (*unit).names[a].len
                                     : 0u;
                    regs[dst].str = vex_str_from_parts(txt, tlen);
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CONST_BOOL_VAL, L_VM_CONST_BOOL) {
                u16 dst = (*ip).dst;
                if (dst < regCount) {
                    regs[dst].b = ((*ip).a != 0u) || ((*ip).imm != 0u);
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CONST_NULL_VAL, L_VM_CONST_NULL) {
                u16 dst = (*ip).dst;
                if (dst < regCount) {
                    memset(&regs[dst], 0, sizeof(VexVmVal));
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CONST_FN_VAL, L_VM_CONST_FN) {
                u16 dst = (*ip).dst;
                if (dst < regCount) {
                    regs[dst].u = (((u64) (*t).curDynSlotPlus) << 32u) | (u64) ((*ip).b + 1u);
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_MOV_VAL, L_VM_MOV) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                if (dst < regCount && a < regCount) {
                    regs[dst] = regs[a];
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_ADD_VAL, L_VM_ADD) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    u8 dka = rk[dst] | rk[a];
                    if ((dka & VEX_VM_RK_FLOAT) != 0u) {
                        regs[dst].f = vex_vm_val_as_f64_rk(rk[a], regs[a]) +
                                      vex_vm_val_as_f64_rk(rk[b], regs[b]);
                    } else if ((rk[dst] & VEX_VM_RK_UNSIGNED) != 0u) {
                        regs[dst].u = regs[a].u + regs[b].u;
                    } else {
                        regs[dst].i = (i64) ((u64) regs[a].i + (u64) regs[b].i);
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_SUB_VAL, L_VM_SUB) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    u8 dka = rk[dst] | rk[a];
                    if ((dka & VEX_VM_RK_FLOAT) != 0u) {
                        regs[dst].f = vex_vm_val_as_f64_rk(rk[a], regs[a]) -
                                      vex_vm_val_as_f64_rk(rk[b], regs[b]);
                    } else if ((rk[dst] & VEX_VM_RK_UNSIGNED) != 0u) {
                        regs[dst].u = regs[a].u - regs[b].u;
                    } else {
                        regs[dst].i = (i64) ((u64) regs[a].i - (u64) regs[b].i);
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_MUL_VAL, L_VM_MUL) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    u8 dka = rk[dst] | rk[a];
                    if ((dka & VEX_VM_RK_FIX64) != 0u) {
                        regs[dst].i = vex_fix64_mul(regs[a].i, regs[b].i);
                    } else if ((dka & VEX_VM_RK_FLOAT) != 0u) {
                        regs[dst].f = vex_vm_val_as_f64_rk(rk[a], regs[a]) *
                                      vex_vm_val_as_f64_rk(rk[b], regs[b]);
                    } else if ((rk[dst] & VEX_VM_RK_UNSIGNED) != 0u) {
                        regs[dst].u = regs[a].u * regs[b].u;
                    } else {
                        regs[dst].i = (i64) ((u64) regs[a].i * (u64) regs[b].i);
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_DIV_VAL, L_VM_DIV) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                u8 fl = (*ip).flags;
                if (dst < regCount && a < regCount && b < regCount) {
                    bool needCheck = ((fl & VEX_CIFLAG_PROVED_DIV) == 0u) ||
                                     ((fl & VEX_CIFLAG_ASSERT_TRAPPED) != 0u);
                    const char * locFile = (*t).sourceTag;
                    u32 curPc = (u32) (ip - instrs);
                    u32 locLine = curPc + 1u;
                    if (needCheck) {
                        vex_vm_method_loc(unit, method, curPc, (*t).sourceTag, &locFile, &locLine, nullptr);
                    }
                    u8 dka = rk[dst] | rk[a];
                    if ((dka & VEX_VM_RK_FIX64) != 0u) {
                        regs[dst].i = vex_fix64_div(regs[a].i, regs[b].i, locFile, locLine);
                    } else if ((dka & VEX_VM_RK_FLOAT) != 0u) {
                        f64 fa = vex_vm_val_as_f64_rk(rk[a], regs[a]);
                        f64 fb = vex_vm_val_as_f64_rk(rk[b], regs[b]);
                        regs[dst].f = needCheck
                                          ? vex_checked_div_f64(fa, fb, locFile, locLine)
                                          : (fa / fb);
                    } else if ((rk[dst] & VEX_VM_RK_UNSIGNED) != 0u) {
                        regs[dst].u = needCheck
                                          ? vex_checked_div_u64(regs[a].u, regs[b].u, locFile, locLine)
                                          : (regs[a].u / regs[b].u);
                    } else {
                        regs[dst].i = needCheck
                                          ? vex_checked_div_i64(regs[a].i, regs[b].i, locFile, locLine)
                                          : (regs[a].i / regs[b].i);
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_MOD_VAL, L_VM_MOD) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                u8 fl = (*ip).flags;
                if (dst < regCount && a < regCount && b < regCount) {
                    bool needCheck = ((fl & VEX_CIFLAG_PROVED_DIV) == 0u) ||
                                     ((fl & VEX_CIFLAG_ASSERT_TRAPPED) != 0u);
                    const char * locFile = (*t).sourceTag;
                    u32 curPc = (u32) (ip - instrs);
                    u32 locLine = curPc + 1u;
                    if (needCheck) {
                        vex_vm_method_loc(unit, method, curPc, (*t).sourceTag, &locFile, &locLine, nullptr);
                    }
                    if ((rk[dst] & VEX_VM_RK_UNSIGNED) != 0u) {
                        regs[dst].u = needCheck
                                          ? vex_checked_mod_u64(regs[a].u, regs[b].u, locFile, locLine)
                                          : (regs[a].u % regs[b].u);
                    } else {
                        regs[dst].i = needCheck
                                          ? vex_checked_mod_i64(regs[a].i, regs[b].i, locFile, locLine)
                                          : (regs[a].i % regs[b].i);
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_BAND_VAL, L_VM_BAND) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    regs[dst].u = regs[a].u & regs[b].u;
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_BOR_VAL, L_VM_BOR) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    regs[dst].u = regs[a].u | regs[b].u;
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_BXOR_VAL, L_VM_BXOR) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    regs[dst].u = regs[a].u ^ regs[b].u;
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_SHL_VAL, L_VM_SHL) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    u64 sh = regs[b].u & 63u;
                    regs[dst].u = regs[a].u << sh;
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_SHR_VAL, L_VM_SHR) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    u64 sh = regs[b].u & 63u;
                    if ((rk[dst] & VEX_VM_RK_UNSIGNED) != 0u) {
                        regs[dst].u = regs[a].u >> sh;
                    } else {
                        regs[dst].i = regs[a].i >> sh;
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_NEG_VAL, L_VM_NEG) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                if (dst < regCount && a < regCount) {
                    if (((rk[dst] | rk[a]) & VEX_VM_RK_FLOAT) != 0u) {
                        regs[dst].f = -vex_vm_val_as_f64_rk(rk[a], regs[a]);
                    } else {
                        regs[dst].i = (i64) (0u - regs[a].u);
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_NOT_VAL, L_VM_NOT) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                if (dst < regCount && a < regCount) {
                    regs[dst].b = !regs[a].b;
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_BNOT_VAL, L_VM_BNOT) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                if (dst < regCount && a < regCount) {
                    regs[dst].u = ~regs[a].u;
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CMP_EQ_VAL, L_VM_CMP_EQ) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    bool r;
                    if (((rk[a] | rk[b]) & VEX_VM_RK_FLOAT) != 0u) {
                        r = vex_vm_val_as_f64_rk(rk[a], regs[a]) ==
                            vex_vm_val_as_f64_rk(rk[b], regs[b]);
                    } else if ((rk[a] & VEX_VM_RK_STRING) != 0u) {
                        r = vex_str_eq(regs[a].str, regs[b].str);
                    } else {
                        r = (regs[a].u == regs[b].u);
                    }
                    VEX_VM_CMP_FINISH(dst, r);
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CMP_NEQ_VAL, L_VM_CMP_NEQ) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    bool r;
                    if (((rk[a] | rk[b]) & VEX_VM_RK_FLOAT) != 0u) {
                        r = vex_vm_val_as_f64_rk(rk[a], regs[a]) !=
                            vex_vm_val_as_f64_rk(rk[b], regs[b]);
                    } else if ((rk[a] & VEX_VM_RK_STRING) != 0u) {
                        r = !vex_str_eq(regs[a].str, regs[b].str);
                    } else {
                        r = (regs[a].u != regs[b].u);
                    }
                    VEX_VM_CMP_FINISH(dst, r);
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CMP_LT_VAL, L_VM_CMP_LT) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    u8 abk = rk[a] | rk[b];
                    bool r;
                    if ((abk & VEX_VM_RK_FLOAT) != 0u) {
                        r = vex_vm_val_as_f64_rk(rk[a], regs[a]) <
                            vex_vm_val_as_f64_rk(rk[b], regs[b]);
                    } else if ((abk & VEX_VM_RK_UNSIGNED) != 0u) {
                        r = regs[a].u < regs[b].u;
                    } else {
                        r = regs[a].i < regs[b].i;
                    }
                    VEX_VM_CMP_FINISH(dst, r);
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CMP_LTE_VAL, L_VM_CMP_LTE) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    u8 abk = rk[a] | rk[b];
                    bool r;
                    if ((abk & VEX_VM_RK_FLOAT) != 0u) {
                        r = vex_vm_val_as_f64_rk(rk[a], regs[a]) <=
                            vex_vm_val_as_f64_rk(rk[b], regs[b]);
                    } else if ((abk & VEX_VM_RK_UNSIGNED) != 0u) {
                        r = regs[a].u <= regs[b].u;
                    } else {
                        r = regs[a].i <= regs[b].i;
                    }
                    VEX_VM_CMP_FINISH(dst, r);
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CMP_GT_VAL, L_VM_CMP_GT) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    u8 abk = rk[a] | rk[b];
                    bool r;
                    if ((abk & VEX_VM_RK_FLOAT) != 0u) {
                        r = vex_vm_val_as_f64_rk(rk[a], regs[a]) >
                            vex_vm_val_as_f64_rk(rk[b], regs[b]);
                    } else if ((abk & VEX_VM_RK_UNSIGNED) != 0u) {
                        r = regs[a].u > regs[b].u;
                    } else {
                        r = regs[a].i > regs[b].i;
                    }
                    VEX_VM_CMP_FINISH(dst, r);
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CMP_GTE_VAL, L_VM_CMP_GTE) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    u8 abk = rk[a] | rk[b];
                    bool r;
                    if ((abk & VEX_VM_RK_FLOAT) != 0u) {
                        r = vex_vm_val_as_f64_rk(rk[a], regs[a]) >=
                            vex_vm_val_as_f64_rk(rk[b], regs[b]);
                    } else if ((abk & VEX_VM_RK_UNSIGNED) != 0u) {
                        r = regs[a].u >= regs[b].u;
                    } else {
                        r = regs[a].i >= regs[b].i;
                    }
                    VEX_VM_CMP_FINISH(dst, r);
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_AND_VAL, L_VM_AND) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    regs[dst].b = regs[a].b && regs[b].b;
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_OR_VAL, L_VM_OR) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    regs[dst].b = regs[a].b || regs[b].b;
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CAST_VAL, L_VM_CAST) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                if (dst < regCount && a < regCount) {
                    vex_vm_do_cast_fast(rck[dst], rck[a], regs[a], &regs[dst]);
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_BITCAST_VAL, L_VM_BITCAST) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                if (dst < regCount && a < regCount) {
                    bool dstF = (rk[dst] & VEX_VM_RK_FLOAT) != 0u;
                    bool srcF = (rk[a] & VEX_VM_RK_FLOAT) != 0u;
                    if (dstF && !srcF) {
                        regs[dst].f = vex_vm_bits_to_f64(regs[a].u);
                    } else if (!dstF && srcF) {
                        regs[dst].u = vex_vm_f64_to_bits(regs[a].f);
                    } else {
                        regs[dst] = regs[a];
                        u8 dck = rck[dst];
                        if (dck == VEX_VM_CK_BIT1) {
                            regs[dst].u = regs[dst].u & 1u;
                        } else if (dck == VEX_VM_CK_BIT2) {
                            regs[dst].u = regs[dst].u & 3u;
                        } else if (dck == VEX_VM_CK_BIT4) {
                            regs[dst].u = regs[dst].u & 15u;
                        }
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_ALLOC_OBJ_VAL, L_VM_ALLOC_OBJ) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u64 imm = (*ip).imm;
                if (dst < regCount) {
                    bytes sz = (imm > 0u) ? (bytes) imm : (bytes) (*unit).structSize;
                    if (sz == 0u) {
                        sz = 8u;
                    }
                    const char *allocTn = vex_vm_name_str(unit, a);
                    if (!allocTn || allocTn[0] == '\0') {
                        allocTn = (*unit).className ? (*unit).className : "";
                    }
                    u16 tag16 = vex_vm_class_tag16(allocTn);
                    u64 hid = 0u;
                    void *ptr = vex_arena_alloc((*t).arena, (u64) tag16, sz, &hid);
                    memset(ptr, 0, sz);
                    regs[dst].handle.id = hid;
                    regs[dst].handle.ptr = ptr;
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_GET_FIELD_VAL, L_VM_GET_FIELD) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                u16 c = (*ip).c;
                u16 d = (*ip).d;
                u8 fl = (*ip).flags;
                u64 imm = (*ip).imm;
                if (dst < regCount && a < regCount) {
                    if ((rk[a] & VEX_VM_RK_ANY) != 0u) {
                        const char * fnm = vex_vm_name_str(unit, b);
                        memset(&regs[dst], 0, sizeof(VexVmVal));
                        if (vex_cstr_eq(fnm, "cls")) {
                            regs[dst].u = (u64) (uintptr_t) regs[a].anyVal.cls;
                        } else if (vex_cstr_eq(fnm, "ptr")) {
                            regs[dst].u = (u64) (uintptr_t) regs[a].anyVal.ptr;
                        } else if (vex_cstr_eq(fnm, "id")) {
                            regs[dst].u = regs[a].anyVal.id;
                        }
                        VEX_VM_NEXT();
                    }
                    u32 offset = (u32) imm;
                    u32 fsz = c > 0u ? (u32) c : 8u;
                    u32 metaOff = 0u;
                    u32 metaSz = 0u;
                    if (imm == 0u && vex_vm_find_field_meta(unit, b, &metaOff, &metaSz)) {
                        offset = metaOff;
                        fsz = metaSz;
                    }
                    if (vex_soa_is_handle(regs[a].handle.id)) {
                        u32 colBase = vex_soa_handle_col_base(regs[a].handle.id);
                        u64 elemIdx = vex_soa_handle_index(regs[a].handle.id);
                        const VexSoaColDesc *col = vex_soa_find_col(regs[a].handle.ptr, colBase, offset);
                        if (col && (*col).stride == 0u) {
                            memset(&regs[dst], 0, sizeof(VexVmVal));
                            regs[dst].handle.id = vex_soa_make_handle_id((*col).childColBase, elemIdx);
                            regs[dst].handle.ptr = regs[a].handle.ptr;
                        } else if (col) {
                            void *cp = vex_soa_col_ptr(regs[a].handle.ptr, col, elemIdx);
                            if ((*col).stride == 4u && (rk[dst] & VEX_VM_RK_F32) != 0u) {
                                f32 fv = 0.0f;
                                memcpy(&fv, cp, 4u);
                                memset(&regs[dst], 0, sizeof(VexVmVal));
                                regs[dst].f = (f64) fv;
                            } else {
                                bool isUnsigned = (rk[dst] & VEX_VM_RK_UNSIGNED_FIELD) != 0u;
                                vex_vm_read_field(cp, 0u, (*col).stride, !isUnsigned, &regs[dst]);
                            }
                        }
                        VEX_VM_NEXT();
                    }
                    if (d == 1u && (fl & VEX_CIFLAG_PROVED_LIVE) == 0u) {
                        const char * locFile = (*t).sourceTag;
                        u32 curPc = (u32) (ip - instrs);
                        u32 locLine = curPc + 1u;
                        vex_vm_method_loc(unit, method, curPc, (*t).sourceTag, &locFile, &locLine, nullptr);
                        vex_checked_handle_field(regs[a].handle.id, regs[a].handle.ptr,
                                                 (u64) offset, (u64) fsz,
                                                 locFile, locLine);
                    }
                    if (fsz == 4u && (rk[dst] & VEX_VM_RK_F32) != 0u) {
                        f32 fv = 0.0f;
                        memcpy(&fv, (const u8 *) regs[a].handle.ptr + offset, 4u);
                        memset(&regs[dst], 0, sizeof(VexVmVal));
                        regs[dst].f = (f64) fv;
                    } else {
                        bool isUnsigned = (rk[dst] & VEX_VM_RK_UNSIGNED_FIELD) != 0u;
                        vex_vm_read_field(regs[a].handle.ptr, offset, fsz, !isUnsigned, &regs[dst]);
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_SET_FIELD_VAL, L_VM_SET_FIELD) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                u16 c = (*ip).c;
                u16 d = (*ip).d;
                u8 fl = (*ip).flags;
                u64 imm = (*ip).imm;
                if (dst < regCount && b < regCount) {
                    u32 offset = (u32) imm;
                    u32 fsz = (c > 0u && c <= 64u) ? (u32) c : 8u;
                    u32 metaOff = 0u;
                    u32 metaSz = 0u;
                    if (imm == 0u && vex_vm_find_field_meta(unit, a, &metaOff, &metaSz)) {
                        offset = metaOff;
                        fsz = metaSz;
                    }
                    if (vex_soa_is_handle(regs[dst].handle.id)) {
                        u32 colBase = vex_soa_handle_col_base(regs[dst].handle.id);
                        u64 elemIdx = vex_soa_handle_index(regs[dst].handle.id);
                        const VexSoaColDesc *col = vex_soa_find_col(regs[dst].handle.ptr, colBase, offset);
                        if (col && (*col).stride == 0u) {
                            vex_soa_copy_from_handle(regs[dst].handle.ptr, (*col).childColBase, elemIdx,
                                                     regs[b].handle.id, regs[b].handle.ptr);
                        } else if (col) {
                            void *cp = vex_soa_col_ptr(regs[dst].handle.ptr, col, elemIdx);
                            if ((*col).stride == 4u && (rk[b] & VEX_VM_RK_F32) != 0u) {
                                f32 fv = (f32) regs[b].f;
                                memcpy(cp, &fv, 4u);
                            } else {
                                vex_vm_write_field(cp, 0u, (*col).stride, &regs[b]);
                            }
                        }
                        VEX_VM_NEXT();
                    }
                    if (d == 1u && (fl & VEX_CIFLAG_PROVED_LIVE) == 0u) {
                        const char * locFile = (*t).sourceTag;
                        u32 curPc = (u32) (ip - instrs);
                        u32 locLine = curPc + 1u;
                        vex_vm_method_loc(unit, method, curPc, (*t).sourceTag, &locFile, &locLine, nullptr);
                        vex_checked_handle_field(regs[dst].handle.id, regs[dst].handle.ptr,
                                                 (u64) offset, (u64) fsz,
                                                 locFile, locLine);
                    }
                    if (fsz == 4u && (rk[b] & VEX_VM_RK_F32) != 0u) {
                        f32 fv = (f32) regs[b].f;
                        memcpy((u8 *) regs[dst].handle.ptr + offset, &fv, 4u);
                    } else {
                        vex_vm_write_field(regs[dst].handle.ptr, offset, fsz, &regs[b]);
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_DECONSTRUCT_VAL, L_VM_DECONSTRUCT) {
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (a < regCount) {
                    u16 kind = b;
                    const char * locFile = (*t).sourceTag;
                    u32 curPc = (u32) (ip - instrs);
                    u32 locLine = curPc + 1u;
                    if (kind == VEX_DECON_OBJ || kind == VEX_DECON_SLICE || kind == VEX_DECON_STRING) {
                        vex_vm_method_loc(unit, method, curPc, (*t).sourceTag, &locFile, &locLine, nullptr);
                    }
                    if (kind == VEX_DECON_OBJ) {
                        (discard) vex_arena_free_handle(&regs[a].handle.id, &regs[a].handle.ptr,
                                                        locFile, locLine);
                    } else if (kind == VEX_DECON_SLICE) {
                        (discard) vex_arena_free_raw((*t).arena, regs[a].slice.ptr,
                                                     locFile, locLine);
                        regs[a].slice.ptr = nullptr;
                        regs[a].slice.len = 0u;
                    } else if (kind == VEX_DECON_STRING) {
                        vex_str_buf_free((*t).arena, regs[a].str, locFile, locLine);
                        regs[a].str = VEX_STR_NULL;
                    } else if (kind == VEX_DECON_SECURE) {
                        vex_secure_free(regs[a].secureBox);
                        regs[a].secureBox = 0u;
                    } else if (kind == VEX_DECON_TRANSIENT) {
                        vex_transient_free(regs[a].secureBox);
                        regs[a].secureBox = 0u;
                    } else if (kind == VEX_DECON_PAGED) {
                        vex_paged_free(regs[a].u);
                        regs[a].u = 0u;
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_ALLOC_SLICE_VAL, L_VM_ALLOC_SLICE) {
                u16 dst = (*ip).dst;
                u16 b = (*ip).b;
                u16 c = (*ip).c;
                u16 d = (*ip).d;
                u64 imm = (*ip).imm;
                if (dst < regCount && b < regCount) {
                    const char * locFile = (*t).sourceTag;
                    u32 curPc = (u32) (ip - instrs);
                    u32 locLine = curPc + 1u;
                    vex_vm_method_loc(unit, method, curPc, (*t).sourceTag, &locFile, &locLine, nullptr);
                    bytes count = vex_checked_alloc_len(regs[b].i, locFile, locLine);
                    void *ptr = nullptr;
                    if (d == 1u) {
                        const char *schema = vex_vm_name_str(unit, (u32) imm);
                        ptr = vex_soa_alloc((*t).arena, count, schema);
                    } else {
                        u16 cs = resz[dst];
                        bytes elemSize = (cs & 0x8000u) != 0u
                                             ? (bytes) (cs & 0x7FFFu)
                                             : (c > 0u ? (bytes) c : (cs > 0u ? (bytes) cs : 8u));
                        ptr = vex_slice_alloc_raw((*t).arena, elemSize, count);
                    }
                    regs[dst].slice.ptr = ptr;
                    regs[dst].slice.len = count;
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_INDEX_GET_VAL, L_VM_INDEX_GET) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                u16 c = (*ip).c;
                u8 fl = (*ip).flags;
                if (dst < regCount && a < regCount && b < regCount) {
                    bool isStr = (rk[a] & (VEX_VM_RK_STRING | VEX_VM_RK_SLICE)) == VEX_VM_RK_STRING;
                    const char * locFile = (*t).sourceTag;
                    u32 curPc = (u32) (ip - instrs);
                    u32 locLine = curPc + 1u;
                    if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
                        vex_vm_method_loc(unit, method, curPc, (*t).sourceTag, &locFile, &locLine, nullptr);
                    }
                    if (isStr) {
                        const char * s = regs[a].str.ptr ? regs[a].str.ptr : "";
                        bytes slen = regs[a].str.len;
                        bytes idx = ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u)
                                        ? vex_checked_idx(regs[b].i, slen, locFile, locLine)
                                        : (bytes) regs[b].i;
                        memset(&regs[dst], 0, sizeof(VexVmVal));
                        regs[dst].u = (u64) (u8) s[idx];
                    } else if (vex_soa_is_slab(regs[a].slice.ptr)) {
                        bytes idx = ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u)
                                        ? vex_checked_idx(regs[b].i, regs[a].slice.len, locFile, locLine)
                                        : (bytes) regs[b].i;
                        memset(&regs[dst], 0, sizeof(VexVmVal));
                        regs[dst].handle.id = vex_soa_make_handle_id(0u, (u64) idx);
                        regs[dst].handle.ptr = regs[a].slice.ptr;
                    } else {
                        u16 cs = resz[a];
                        bytes elemSize = (cs & 0x8000u) != 0u
                                             ? (bytes) (cs & 0x7FFFu)
                                             : (c > 0u ? (bytes) c : (cs > 0u ? (bytes) cs : 8u));
                        bytes idx = ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u)
                                        ? vex_checked_idx(regs[b].i, regs[a].slice.len, locFile, locLine)
                                        : (bytes) regs[b].i;
                        if (elemSize == 4u && (rk[dst] & VEX_VM_RK_F32) != 0u) {
                            f32 fv = 0.0f;
                            memcpy(&fv, (const u8 *) regs[a].slice.ptr + idx * 4u, 4u);
                            memset(&regs[dst], 0, sizeof(VexVmVal));
                            regs[dst].f = (f64) fv;
                        } else {
                            bool isUnsigned = (rk[dst] & VEX_VM_RK_UNSIGNED_FIELD) != 0u;
                            vex_vm_read_elem(regs[a].slice.ptr, idx, elemSize, !isUnsigned, &regs[dst]);
                        }
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_INDEX_SET_VAL, L_VM_INDEX_SET) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                u16 c = (*ip).c;
                u8 fl = (*ip).flags;
                if (dst < regCount && a < regCount && b < regCount) {
                    const char * locFile = (*t).sourceTag;
                    u32 curPc = (u32) (ip - instrs);
                    u32 locLine = curPc + 1u;
                    if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
                        vex_vm_method_loc(unit, method, curPc, (*t).sourceTag, &locFile, &locLine, nullptr);
                    }
                    bytes idx = ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u)
                                    ? vex_checked_idx(regs[a].i, regs[dst].slice.len, locFile, locLine)
                                    : (bytes) regs[a].i;
                    if (vex_soa_is_slab(regs[dst].slice.ptr)) {
                        vex_soa_copy_from_handle(regs[dst].slice.ptr, 0u, (u64) idx,
                                                 regs[b].handle.id, regs[b].handle.ptr);
                    } else {
                        u16 cs = resz[dst];
                        bytes elemSize = (cs & 0x8000u) != 0u
                                             ? (bytes) (cs & 0x7FFFu)
                                             : (c > 0u ? (bytes) c : (cs > 0u ? (bytes) cs : 8u));
                        if (elemSize == 4u && (rk[b] & VEX_VM_RK_F32) != 0u) {
                            f32 fv = (f32) regs[b].f;
                            memcpy((u8 *) regs[dst].slice.ptr + idx * 4u, &fv, 4u);
                        } else {
                            vex_vm_write_elem(regs[dst].slice.ptr, idx, elemSize, &regs[b]);
                        }
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_SLICE_SUB_VAL, L_VM_SLICE_SUB) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                u16 c = (*ip).c;
                u16 d = (*ip).d;
                u8 fl = (*ip).flags;
                if (dst < regCount && a < regCount && b < regCount && c < regCount) {
                    bool isStr = (rk[a] & (VEX_VM_RK_STRING | VEX_VM_RK_SLICE)) == VEX_VM_RK_STRING;
                    const char * locFile = (*t).sourceTag;
                    u32 curPc = (u32) (ip - instrs);
                    u32 locLine = curPc + 1u;
                    if (isStr || (fl & VEX_CIFLAG_PROVED_SLICE) == 0u) {
                        vex_vm_method_loc(unit, method, curPc, (*t).sourceTag, &locFile, &locLine, nullptr);
                    }
                    if (isStr) {
                        bytes newLen = ((fl & VEX_CIFLAG_PROVED_SLICE) == 0u)
                                           ? vex_checked_slice_len(regs[b].i, regs[c].i,
                                                                   regs[a].str.len, locFile, locLine)
                                           : (bytes) (regs[c].i - regs[b].i);
                        const char * base = regs[a].str.ptr;
                        regs[dst].str = vex_str_from_parts(base ? (base + (bytes) regs[b].i) : nullptr, newLen);
                    } else {
                        u16 cs = resz[a];
                        bytes elemSize = (cs & 0x8000u) != 0u
                                             ? (bytes) (cs & 0x7FFFu)
                                             : (d > 0u ? (bytes) d : (cs > 0u ? (bytes) cs : 8u));
                        bytes newLen = ((fl & VEX_CIFLAG_PROVED_SLICE) == 0u)
                                           ? vex_checked_slice_len(regs[b].i, regs[c].i,
                                                                   regs[a].slice.len, locFile, locLine)
                                           : (bytes) (regs[c].i - regs[b].i);
                        u8 *base = (u8 *) regs[a].slice.ptr;
                        regs[dst].slice.ptr = base ? (base + ((bytes) regs[b].i * elemSize)) : nullptr;
                        regs[dst].slice.len = newLen;
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_SLICE_LEN_VAL, L_VM_SLICE_LEN) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                if (dst < regCount && a < regCount) {
                    bool isStr = (rk[a] & (VEX_VM_RK_STRING | VEX_VM_RK_SLICE)) == VEX_VM_RK_STRING;
                    if (isStr) {
                        regs[dst].u = (u64) regs[a].str.len;
                    } else {
                        regs[dst].u = (u64) regs[a].slice.len;
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_RANGE_MAKE_VAL, L_VM_RANGE_MAKE) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (dst < regCount && a < regCount && b < regCount) {
                    regs[dst].range.start = regs[a].i;
                    regs[dst].range.end = regs[b].i;
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_RANGE_START_VAL, L_VM_RANGE_START) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                if (dst < regCount && a < regCount) {
                    regs[dst].i = regs[a].range.start;
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_RANGE_END_VAL, L_VM_RANGE_END) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                if (dst < regCount && a < regCount) {
                    regs[dst].i = regs[a].range.end;
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_BIT_WINDOW_VAL, L_VM_BIT_WINDOW) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                u16 c = (*ip).c;
                u16 d = (*ip).d;
                u8 fl = (*ip).flags;
                if (dst < regCount && a < regCount && b < regCount && c < regCount) {
                    if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
                        const char * locFile = (*t).sourceTag;
                        u32 curPc = (u32) (ip - instrs);
                        u32 locLine = curPc + 1u;
                        vex_vm_method_loc(unit, method, curPc, (*t).sourceTag, &locFile, &locLine, nullptr);
                        regs[dst].u = vex_bit_window(regs[a].u, regs[b].i, regs[c].i, (u32) d, locFile, locLine);
                    } else {
                        regs[dst].u = vex_bit_window_unchecked(regs[a].u, regs[b].i, regs[c].i);
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_GET_MODVAR_VAL, L_VM_GET_MODVAR) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                if (dst < regCount && (u32) a < (*unit).modVarCount) {
                    regs[dst] = (*unit).modVars[a].value;
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_SET_MODVAR_VAL, L_VM_SET_MODVAR) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                if ((u32) dst < (*unit).modVarCount && a < regCount) {
                    (*unit).modVars[dst].value = regs[a];
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_SECURE_ALLOC_VAL, L_VM_SECURE_ALLOC) {
                u16 dst = (*ip).dst;
                u16 b = (*ip).b;
                u64 imm = (*ip).imm;
                if (dst < regCount) {
                    bytes esz = (imm > 0u) ? (bytes) imm : 8u;
                    if (esz > sizeof(VexVmVal)) {
                        esz = sizeof(VexVmVal);
                    }
                    VexVmVal zeroVal;
                    memset(&zeroVal, 0, sizeof(VexVmVal));
                    bool isTrans = (b != 0u) || vex_vm_reg_is_transient(method, dst);
                    regs[dst].secureBox = isTrans
                                              ? vex_transient_alloc(esz, &zeroVal)
                                              : vex_secure_alloc(esz, &zeroVal);
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_SECURE_READ_VAL, L_VM_SECURE_READ) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                u64 imm = (*ip).imm;
                if (dst < regCount && a < regCount) {
                    bytes esz = (imm > 0u) ? (bytes) imm : 8u;
                    if (esz > sizeof(VexVmVal)) {
                        esz = sizeof(VexVmVal);
                    }
                    memset(&regs[dst], 0, sizeof(VexVmVal));
                    if (b != 0u || vex_vm_reg_is_transient(method, a)) {
                        vex_transient_read(regs[a].secureBox, &regs[dst], esz);
                    } else {
                        vex_secure_read(regs[a].secureBox, &regs[dst], esz);
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_SECURE_WRITE_VAL, L_VM_SECURE_WRITE) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                u64 imm = (*ip).imm;
                if (dst < regCount && a < regCount) {
                    bytes esz = (imm > 0u) ? (bytes) imm : 8u;
                    if (esz > sizeof(VexVmVal)) {
                        esz = sizeof(VexVmVal);
                    }
                    if (b != 0u || vex_vm_reg_is_transient(method, dst)) {
                        vex_transient_write(regs[dst].secureBox, &regs[a], esz);
                    } else {
                        vex_secure_write(regs[dst].secureBox, &regs[a], esz);
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_SECURE_WIPE_VAL, L_VM_SECURE_WIPE) {
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (a < regCount) {
                    if (b != 0u || vex_vm_reg_is_transient(method, a)) {
                        vex_transient_wipe(regs[a].secureBox);
                    } else {
                        vex_secure_wipe(regs[a].secureBox);
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_ARG_VAL, L_VM_ARG) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                if (dst < VEX_VM_MAX_ARGS && a < regCount) {
                    callArgs[dst] = regs[a];
                    argRegHints[dst] = a;
                    if ((u16) (dst + 1u) > callArgCount) {
                        callArgCount = (u16) (dst + 1u);
                    }
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CALL_LOCAL_VAL, L_VM_CALL_LOCAL) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 c = (*ip).c;
                const char * calleeName = vex_vm_name_str(unit, a);
                const VexVmMethod *callee = vex_vm_find_method(unit, calleeName);
                if (!callee) {
                    fprintf(stderr, "error: [VEX-VM]: unresolved local method '%s'\n", calleeName);
                    ok = false;
                    (*t).trapped = true;
                    (*t).exitCode = 1;
                    goto done;
                }
                u16 nArgs = (c <= callArgCount) ? c : callArgCount;
                VexVmVal res;
                memset(&res, 0, sizeof(VexVmVal));
                if (!vex_vm_call_method(t, callee, callArgs, nArgs, &res)) {
                    ok = false;
                    goto done;
                }
                if (dst < regCount) {
                    regs[dst] = res;
                }
                callArgCount = 0u;
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CALL_CLASS_VAL, L_VM_CALL_CLASS) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                u16 d = (*ip).d;
                const char * objName = vex_vm_name_str(unit, a);
                const char * methName = vex_vm_name_str(unit, b);
                VexVmUnit *targetUnit = (*t).unit;
                const VexVmMethod *callee = nullptr;
                if (d >= 1u && callArgCount >= 1u && objName && objName[0] != '\0' &&
                    !vex_cstr_eq(methName, "construct") && strncmp(methName, "construct__ov", 13u) != 0 &&
                    callArgs[0].handle.ptr != nullptr && !vex_soa_is_handle(callArgs[0].handle.id)) {
                    u16 rtag = (u16) (callArgs[0].handle.id & 0xFFFFu);
                    VexVmUnit *dynUnit = vex_vm_find_unit_by_tag(t, rtag, objName);
                    for (u32 hop = 0u; dynUnit && hop < 16u && !callee; hop++) {
                        callee = vex_vm_find_method(dynUnit, methName);
                        if (callee) {
                            targetUnit = dynUnit;
                            break;
                        }
                        if ((*dynUnit).parentTypeIdx == 0u) {
                            break;
                        }
                        const char *pn = vex_vm_name_str(dynUnit, (*dynUnit).parentTypeIdx);
                        dynUnit = vex_vm_find_unit_by_name(t, pn);
                    }
                }
                bool unitMatchesObj = (objName[0] == '\0') ||
                                      ((*unit).className && vex_cstr_eq((*unit).className, objName)) ||
                                      ((*unit).symbolPrefix && vex_cstr_eq((*unit).symbolPrefix, objName));
                if (!callee && unitMatchesObj) {
                    callee = vex_vm_find_method(unit, methName);
                }
                if (!callee && (*t).extraUnits) {
                    for (u32 ui = 0u; ui < (*t).extraUnitCount; ui++) {
                        VexVmUnit *cand = (*t).extraUnits[ui];
                        if (!cand) {
                            continue;
                        }
                        if ((objName[0] == '\0') ||
                            ((*cand).className && vex_cstr_eq((*cand).className, objName)) ||
                            ((*cand).symbolPrefix && vex_cstr_eq((*cand).symbolPrefix, objName))) {
                            callee = vex_vm_find_method(cand, methName);
                            if (callee) {
                                targetUnit = cand;
                                break;
                            }
                        }
                    }
                    if (!callee) {
                        for (u32 ui = 0u; ui < (*t).extraUnitCount; ui++) {
                            VexVmUnit *cand = (*t).extraUnits[ui];
                            if (!cand) {
                                continue;
                            }
                            callee = vex_vm_find_method(cand, methName);
                            if (callee) {
                                targetUnit = cand;
                                break;
                            }
                        }
                    }
                }
                if (!callee) {
                    if (vex_cstr_eq(objName, "String") || vex_cstr_eq(objName, "UTF8") ||
                        vex_cstr_eq(objName, "Number") || vex_cstr_eq(objName, "Object") ||
                        vex_cstr_eq(objName, "Array") || vex_cstr_eq(objName, "Struct") ||
                        vex_cstr_eq(objName, "Console") || vex_cstr_eq(objName, "System") ||
                        vex_cstr_eq(objName, "Secure") || vex_cstr_eq(objName, "Paged") ||
                        vex_cstr_eq(objName, "Math") || vex_cstr_eq(objName, "FastMath") ||
                        vex_cstr_eq(objName, "StrictMath") || vex_cstr_eq(objName, "File") ||
                        vex_cstr_eq(objName, "Range") || vex_cstr_eq(objName, "GraphicsDevice") ||
                        vex_cstr_eq(objName, "GraphicsBuffer") || vex_cstr_eq(objName, "GraphicsCompute") ||
                        vex_cstr_eq(objName, "GraphicsImage") || vex_cstr_eq(objName, "GraphicsSurface") ||
                        vex_cstr_eq(objName, "GraphicsRenderer")) {
                        u16 nArgsB = (d <= callArgCount) ? d : callArgCount;
                        VexVmVal bres;
                        memset(&bres, 0, sizeof(VexVmVal));
                        if (!vex_vm_exec_builtin(t, method, ip, regs, argRegHints, callArgs, nArgsB, &bres)) {
                            ok = false;
                            goto done;
                        }
                        if (dst < regCount) {
                            regs[dst] = bres;
                        }
                        callArgCount = 0u;
                        VEX_VM_NEXT();
                    }
                    fprintf(stderr, "error: [VEX-VM]: unresolved class method '%s.%s'\n", objName, methName);
                    ok = false;
                    (*t).trapped = true;
                    (*t).exitCode = 1;
                    goto done;
                }
                u16 nArgs = (d <= callArgCount) ? d : callArgCount;
                VexVmVal res;
                memset(&res, 0, sizeof(VexVmVal));
                VexVmUnit *savedUnit = (*t).unit;
                (*t).unit = targetUnit;
                bool callOk = vex_vm_call_method(t, callee, callArgs, nArgs, &res);
                (*t).unit = savedUnit;
                if (!callOk) {
                    ok = false;
                    goto done;
                }
                if (dst < regCount) {
                    regs[dst] = res;
                }
                callArgCount = 0u;
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CALL_BUILTIN_VAL, L_VM_CALL_BUILTIN) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                u16 d = (*ip).d;
                u16 nArgs = (d <= callArgCount) ? d : callArgCount;
                const char * objName = vex_vm_name_str(unit, a);
                const char * methName = vex_vm_name_str(unit, b);
                if (vex_cstr_eq(objName, "Console") &&
                    (vex_cstr_eq(methName, "print") || vex_cstr_eq(methName, "println") ||
                     vex_cstr_eq(methName, "write"))) {
                    if (!vex_vm_check_cap_gate(t, VEX_CAP_IO, "Console")) {
                        ok = false;
                        goto done;
                    }
                    for (u16 i = 0u; i < nArgs; i++) {
                        vex_vm_exec_print_val(unit, method, argRegHints[i], callArgs[i]);
                    }
                    if (!vex_cstr_eq(methName, "write")) {
                        fputc('\n', stdout);
                    }
                    fflush(stdout);
                    callArgCount = 0u;
                    VEX_VM_NEXT();
                }
                VexVmVal res;
                (*t).curPc = (u32) (ip - instrs);
                if (!vex_vm_exec_builtin(t, method, ip, regs, argRegHints, callArgs, nArgs, &res)) {
                    ok = false;
                    goto done;
                }
                if (dst < regCount) {
                    regs[dst] = res;
                }
                callArgCount = 0u;
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CALL_INDIRECT_VAL, L_VM_CALL_INDIRECT) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 c = (*ip).c;
                u16 nArgs = (c <= callArgCount) ? c : callArgCount;
                u64 fnHandle = (a < regCount) ? regs[a].u : 0u;
                VexVmVal res;
                if (!vex_vm_exec_call_indirect(t, fnHandle, callArgs, nArgs, &res)) {
                    ok = false;
                    goto done;
                }
                if (dst < regCount) {
                    regs[dst] = res;
                }
                callArgCount = 0u;
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CALL_CAP_VAL, L_VM_CALL_CAP) {
                u16 dst = (*ip).dst;
                u16 d = (*ip).d;
                u16 nArgs = (d <= callArgCount) ? d : callArgCount;
                VexVmVal res;
                if (!vex_vm_exec_cap(t, ip, callArgs, nArgs, &res)) {
                    ok = false;
                    goto done;
                }
                if (dst < regCount) {
                    regs[dst] = res;
                }
                callArgCount = 0u;
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_CALL_EXTERN_VAL, L_VM_CALL_EXTERN) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 c = (*ip).c;
                u16 d = (*ip).d;
                const char * fnName = vex_vm_name_str(unit, a);
                u16 rawArgs = (c > 0u) ? c : d;
                u16 nArgs = (rawArgs <= callArgCount) ? rawArgs : callArgCount;
                for (u32 hi = 0u; hi < (*t).hostFnCount; hi++) {
                    if (vex_cstr_eq((*t).hostFns[hi].name, fnName)) {
                        VexVmVal res;
                        memset(&res, 0, sizeof(VexVmVal));
                        if (!(*t).hostFns[hi].cb(t, callArgs, nArgs, &res, (*t).hostFns[hi].ud)) {
                            ok = false;
                            goto done;
                        }
                        if (dst < regCount) {
                            regs[dst] = res;
                        }
                        callArgCount = 0u;
                        goto extern_done;
                    }
                }
                VexVmVal extRes;
                if (vex_vm_exec_extern(t, method, ip, argRegHints, fnName, 0u, callArgs, nArgs, &extRes)) {
                    if (dst < regCount) {
                        regs[dst] = extRes;
                    }
                    callArgCount = 0u;
                    goto extern_done;
                }
                fprintf(stderr, "error: [VEX-VM]: extern call '%s' is not available in bytecode VM\n", fnName);
                ok = false;
                (*t).trapped = true;
                (*t).exitCode = 1;
                goto done;
            extern_done:
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_GPU_FROM_DISCRETE_VAL, L_VM_GPU_FROM_DISCRETE) {
                u16 dst = (*ip).dst;
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                if (!vex_vm_check_cap_gate(t, VEX_CAP_GPU, "GraphicsCompute.fromDiscrete")) {
                    ok = false;
                    goto done;
                }
                u64 devHandle = (a < regCount) ? regs[a].u : 0u;
                u64 pipeHandle = 0u;
                if (b < (*unit).shaderCount && devHandle != 0u) {
                    const VexVmShader *sh = &(*unit).shaders[b];
                    if ((*sh).mslSrc && (*sh).mslSrc[0] != '\0') {
                        pipeHandle = vex_cap_gpu_pipeline_create_msl(
                            (*t).caps, devHandle, (*sh).mslSrc,
                            vex_vm_name_str(unit, (*sh).mslEntryIdx));
                    }
                    if (pipeHandle == 0u && (*sh).spvBytes && (*sh).spvByteLen >= 4u) {
                        pipeHandle = vex_cap_gpu_pipeline_create_spv(
                            (*t).caps, devHandle, (const u32 *) (*sh).spvBytes,
                            (bytes) (*sh).spvByteLen,
                            vex_vm_name_str(unit, (*sh).vkEntryIdx));
                    }
                }
                if (dst < regCount) {
                    regs[dst].handle.id = pipeHandle;
                    regs[dst].handle.ptr = (void *) (uintptr_t) devHandle;
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_JMP_VAL, L_VM_JMP) {
                u32 target = labelPcs[(*ip).dst];
                if (target <= (u32) (ip - instrs) && (*t).fuelLimit > 0u) {
                    (*t).fuelUsed = (*t).fuelUsed + 1u;
                    if ((*t).fuelUsed > (*t).fuelLimit) {
                        snprintf((*t).lastError, sizeof((*t).lastError), "execution fuel budget exceeded");
                        ok = false;
                        (*t).trapped = true;
                        (*t).exitCode = 1;
                        goto done;
                    }
                }
                VEX_VM_JUMP(target);
            }

            VEX_VM_CASE(VEX_OP_BR_IF_FALSE_VAL, L_VM_BR_IF_FALSE) {
                u16 a = (*ip).a;
                if (a < regCount && !regs[a].b) {
                    u32 target = labelPcs[(*ip).dst];
                    if (target <= (u32) (ip - instrs) && (*t).fuelLimit > 0u) {
                        (*t).fuelUsed = (*t).fuelUsed + 1u;
                        if ((*t).fuelUsed > (*t).fuelLimit) {
                            snprintf((*t).lastError, sizeof((*t).lastError), "execution fuel budget exceeded");
                            ok = false;
                            (*t).trapped = true;
                            (*t).exitCode = 1;
                            goto done;
                        }
                    }
                    VEX_VM_JUMP(target);
                }
                VEX_VM_NEXT();
            }

            VEX_VM_CASE(VEX_OP_RET_VAL, L_VM_RET) {
                u16 a = (*ip).a;
                if (a < regCount) {
                    retVal = regs[a];
                }
                goto done;
            }

            VEX_VM_CASE(VEX_OP_RET_VOID_VAL, L_VM_RET_VOID)
                goto done;

            VEX_VM_CASE(VEX_OP_TRAP_VAL, L_VM_TRAP) {
                u16 a = (*ip).a;
                u16 b = (*ip).b;
                VexTrapId tid = (VexTrapId) a;
                if (tid >= VEX_TRAP_COUNT) {
                    tid = VEX_TRAP_SYSTEM_CRASH_EXPLICIT_SYSTEM_CRASH;
                }
                const char * locFile = (*t).sourceTag;
                u32 curPc = (u32) (ip - instrs);
                u32 locLine = curPc + 1u;
                vex_vm_method_loc(unit, method, curPc, (*t).sourceTag, &locFile, &locLine, nullptr);
                const char * msg = (b > 0u) ? vex_vm_name_str(unit, b) : nullptr;
                if (msg && msg[0] != '\0') {
                    vex_trap_emit_msg(tid, locFile, locLine, msg, nullptr, (*t).arena);
                } else {
                    vex_trap_emit(tid, locFile, locLine, nullptr, (*t).arena);
                }
                ok = false;
                (*t).trapped = true;
                (*t).exitCode = 1;
                goto done;
            }

#if defined(__GNUC__) || defined(__clang__)
            L_VM_UNKNOWN:
#else
            default:
#endif
                fprintf(stderr, "error: [VEX-VM]: unknown opcode 0x%02x at pc=%u in '%s'\n",
                        (u32) (*ip).op, (u32) (ip - instrs), mname);
                ok = false;
                (*t).trapped = true;
                (*t).exitCode = 1;
                goto done;
#if !defined(__GNUC__) && !defined(__clang__)
        }
        ip = ip + 1;
    }
#endif
#undef VEX_VM_CMP_FINISH
#undef VEX_VM_CASE
#undef VEX_VM_JUMP
#undef VEX_VM_NEXT
#if defined(__GNUC__) || defined(__clang__)
#undef VEX_VM_LOAD_INS
#pragma GCC diagnostic pop
#endif

done:
    if (outRet) {
        *outRet = retVal;
    }
    if (((*method).flags & VEX_CFN_SCRUB_FRAME) != 0u && regs != nullptr && regCount > 0u) {
        vex_secure_wipe_mem(regs, (bytes) regCount * sizeof(VexVmVal));
    }
    vex_secure_wipe_mem(callArgs, sizeof(callArgs));
    (*t).depth = (*t).depth - 1u;
    if (usedTempArena) {
        vex_arena_leave(frameMark);
    }
    return ok;
}

/**
 * Checks unit-level capabilities, locates main, invokes it with argv if needed,
 * and returns the process exit code (77 on capability denial).
 * @param t    VM execution thread
 * @param argc application argument count
 * @param argv application argument vector
 * @return exit code for the host process
 */
i32 vex_vm_run_entry(VexVmThread *t, const char *methodName, i32 argc, char **argv)
{
    if (!t || !(*t).unit) {
        return 1;
    }
    const char * targetName = (methodName && methodName[0] != '\0') ? methodName : "main";
    const VexVmUnit *unit = (*t).unit;
    const char * unitName = (*unit).className ? (*unit).className : (*t).sourceTag;
    if (!vex_vm_check_cap_gate(t, (*unit).requiredCaps, unitName)) {
        return VEX_VM_CAP_EXIT;
    }
    const VexVmMethod *mainFn = vex_vm_find_method(unit, targetName);
    if (!mainFn) {
        fprintf(stderr, "error: [VEX-VM]: no '%s' method found in '%s'\n", targetName, (*t).sourceTag);
        return 1;
    }
    VexVmVal entryArgs[1];
    u16 entryArgc = 0u;
    memset(entryArgs, 0, sizeof(entryArgs));
    if ((*mainFn).paramCount >= 1u) {
        VexSlice_string sl = vex_args_from_argv((*t).arena, argc, argv);
        entryArgs[0].slice.ptr = sl.ptr;
        entryArgs[0].slice.len = sl.len;
        entryArgc = 1u;
    }
    VexVmVal ret;
    memset(&ret, 0, sizeof(VexVmVal));
    if (!vex_vm_call_method(t, mainFn, entryArgs, entryArgc, &ret)) {
        return (*t).denied ? VEX_VM_CAP_EXIT : ((*t).exitCode != 0 ? (*t).exitCode : 1);
    }
    const char * retType = vex_vm_name_str(unit, (*mainFn).retTypeIdx);
    if (vex_cstr_eq(retType, "fn") || vex_cstr_eq(retType, "void") || retType[0] == '\0') {
        return 0;
    }
    return (i32) ret.i;
}

i32 vex_vm_run_main(VexVmThread *t, i32 argc, char **argv)
{
    return vex_vm_run_entry(t, "main", argc, argv);
}

/**
 * Parses a comma-separated capability list (e.g. "sys,io,gpu" or "all")
 * into a VEX_CAP_* bitmask.
 * @param csv null-terminated comma-separated capability string
 * @return capability bitmask
 */
uint64_t vex_vm_parse_caps(const char *csv)
{
    return (uint64_t) vex_cap_parse_csv(csv);
}

/**
 * Loads and executes a .vexc v2 bytecode file under the given host capability mask,
 * invoking an optional setup callback to register host capability packs before execution.
 * @param vexcPath    path to the .vexc v2 file
 * @param enabledCaps host-granted VEX_CAP_* bitmask
 * @param setupFn     optional callback invoked after vex_cap_init
 * @param userData    opaque pointer forwarded to setupFn
 * @param argc        application argument count
 * @param argv        application argument vector
 * @return process exit code (77 on capability denial, 0 for void main)
 */
i32 vex_vm_run_file_ex(const char * vexcPath, u64 enabledCaps,
                       VexVmCapSetupFn setupFn, void *userData,
                       const VexVmRunOptions *opts, i32 argc, char **argv)
{
    if (!vexcPath || vexcPath[0] == '\0') {
        fprintf(stderr, "error: [VEX-VM]: missing .vexc file path\n");
        return 1;
    }
    vex_runtime_init();
    VexArena *arena = vex_arena_create(VEX_VM_ARENA_BYTES, VEX_VM_ARENA_PAGES);
    if (!arena) {
        fprintf(stderr, "error: [VEX-VM]: failed to create VM arena\n");
        vex_runtime_shutdown();
        return 1;
    }
    VexContext prevCtx = vex_ctx_push(arena);
    VexCapContext caps;
    vex_cap_init(&caps, enabledCaps, arena);
    if (setupFn) {
        setupFn(&caps, userData);
    }
    bool wantJit = opts ? (*opts).useJit : vex_jit_is_supported();
    bool wantStats = opts ? (*opts).jitStats : false;
    bool forceUntrusted = opts ? (*opts).untrusted : false;
    bool requireSigned = opts ? (*opts).requireSigned : false;
    u8 trustKeys[VEX_VM_MAX_TRUST_KEYS][32];
    u32 trustKeyCount = 0u;
    if (opts && (*opts).trustKeySpecs && (*opts).trustKeyCount > 0u) {
        u32 nKeys = (*opts).trustKeyCount;
        if (nKeys > VEX_VM_MAX_TRUST_KEYS) {
            nKeys = VEX_VM_MAX_TRUST_KEYS;
        }
        for (u32 i = 0u; i < nKeys; i++) {
            if (!vex_crypto_load_key32((*opts).trustKeySpecs[i], trustKeys[i])) {
                fprintf(stderr, "error: [VEX-SIG]: invalid --trust-key '%s'\n", (*opts).trustKeySpecs[i]);
                vex_ctx_pop(prevCtx);
                vex_arena_destroy(arena);
                vex_runtime_shutdown();
                return 1;
            }
            trustKeyCount = trustKeyCount + 1u;
        }
    }
    const char *const *extraPaths = opts ? (*opts).extraVexcPaths : nullptr;
    u32 extraCount = opts ? (*opts).extraCount : 0u;
    const char *const *searchDirs = opts ? (*opts).searchDirs : nullptr;
    u32 searchDirCount = opts ? (*opts).searchDirCount : 0u;
    i32 exitCode = 1;

    if (wantJit && vex_jit_is_supported()) {
        VexArenaMark jitLoadMark = vex_arena_enter(arena);
        VexJitContext *jit = vex_jit_create(arena);
        if (jit) {
            VexVmUnit *mainUnit = nullptr;
            bool loaded = vex_jit_load_unit_file(jit, arena, vexcPath, searchDirs, searchDirCount, &mainUnit);
            for (u32 i = 0u; loaded && i < extraCount; i++) {
                if (extraPaths && extraPaths[i]) {
                    VexVmUnit *depUnit = nullptr;
                    if (!vex_jit_load_unit_file(jit, arena, extraPaths[i], searchDirs, searchDirCount, &depUnit)) {
                        loaded = false;
                    }
                }
            }
            for (u32 ui = 0u; loaded && ui < (*jit).unitCount; ui++) {
                VexVmUnit *u = (*jit).units[ui];
                const char * srcTag = (u == mainUnit) ? vexcPath : ((*u).className ? (*u).className : "<dep>");
                if (!vex_vm_apply_trust_policy(u, srcTag, false, forceUntrusted, requireSigned,
                                               trustKeys, trustKeyCount)) {
                    loaded = false;
                }
            }
            if (loaded && mainUnit && vex_jit_compile_all(jit)) {
                if (wantStats) {
                    fprintf(stderr, "[vex-jit] units=%u methods=%u code=%u bytes compile_us=%.1f\n",
                            (*jit).unitCount, (*jit).methodCount, (*jit).codeBytes,
                            (double) (*jit).compileNanos / 1000.0);
                }
                VexVmThread thread;
                vex_vm_thread_init(&thread, arena, &caps, mainUnit, vexcPath);
                thread.extraUnits = (*jit).units;
                thread.extraUnitCount = (*jit).unitCount;
                thread.extraUnitCap = (*jit).unitCap;
                thread.jitCtx = jit;
                thread.mainUnit = mainUnit;
                thread.mainJitCtx = jit;
                thread.mainArena = arena;
                if ((*mainUnit).methodCount > 0u && (*jit).execMem) {
                    void **mfe = (void **) vex_vm_arena_zalloc(
                        arena, (bytes) (*mainUnit).methodCount, sizeof(void *));
                    if (mfe) {
                        u8 *base = (u8 *) (*jit).execMem;
                        for (u32 k = 0u; k < (*jit).methodCount; k++) {
                            const VexJitMethod *jm = &(*jit).methods[k];
                            if ((*jm).unit == mainUnit && (*jm).hasFastAbi &&
                                (*jm).methodIdx < (*mainUnit).methodCount) {
                                mfe[(*jm).methodIdx] = base + (*jm).fastOff;
                            }
                        }
                        thread.mainFastEntries = mfe;
                        thread.mainMethodCount = (*mainUnit).methodCount;
                    }
                }
                thread.forceUntrusted = forceUntrusted;
                thread.requireSigned = requireSigned;
                thread.trustKeyCount = trustKeyCount;
                if (trustKeyCount > 0u) {
                    memcpy(thread.trustKeys, trustKeys, (bytes) trustKeyCount * 32u);
                }
                const char * entryName = (opts && (*opts).entryMethod) ? (*opts).entryMethod : "main";
                exitCode = vex_jit_run_entry(jit, &thread, entryName, argc, argv);
                vex_vm_thread_destroy(&thread);
                vex_jit_destroy(jit);
                vex_ctx_pop(prevCtx);
                vex_arena_destroy(arena);
                vex_runtime_shutdown();
                return exitCode;
            }
            vex_jit_destroy(jit);
        }
        vex_arena_leave(jitLoadMark);
    }

    VexVmUnit unit;
    if (vex_vm_load_file(arena, vexcPath, &unit) &&
        vex_vm_apply_trust_policy(&unit, vexcPath, false, forceUntrusted, requireSigned,
                                  trustKeys, trustKeyCount)) {
        VexVmThread thread;
        vex_vm_thread_init(&thread, arena, &caps, &unit, vexcPath);
        thread.forceUntrusted = forceUntrusted;
        thread.requireSigned = requireSigned;
        thread.trustKeyCount = trustKeyCount;
        if (trustKeyCount > 0u) {
            memcpy(thread.trustKeys, trustKeys, (bytes) trustKeyCount * 32u);
        }
        u32 capUnits = (extraCount > 0u ? extraCount : 0u) + 32u;
        VexVmUnit **extras = (VexVmUnit **) vex_vm_arena_zalloc(arena, (bytes) capUnits, sizeof(VexVmUnit *));
        u32 loadedN = 0u;
        if (extras) {
            for (u32 i = 0u; i < extraCount && extraPaths; i++) {
                if (!extraPaths[i] || loadedN >= capUnits) {
                    continue;
                }
                VexVmUnit *eu = (VexVmUnit *) vex_vm_arena_zalloc(arena, 1u, sizeof(VexVmUnit));
                if (eu && vex_vm_load_file(arena, extraPaths[i], eu) &&
                    vex_vm_apply_trust_policy(eu, extraPaths[i], false, forceUntrusted, requireSigned,
                                              trustKeys, trustKeyCount)) {
                    extras[loadedN] = eu;
                    loadedN = loadedN + 1u;
                }
            }
            u32 scanIdx = 0u;
            while (scanIdx <= loadedN) {
                const VexVmUnit *cur = (scanIdx == 0u) ? &unit : extras[scanIdx - 1u];
                scanIdx = scanIdx + 1u;
                if (!cur) {
                    continue;
                }
                for (u32 di = 0u; di < (*cur).depCount; di++) {
                    const VexVmDep *dep = &(*cur).deps[di];
                    if ((*dep).kind != 0u || !(*dep).path || (*dep).path[0] == '\0') {
                        continue;
                    }
                    const char *dpath = (*dep).path;
                    bool already = false;
                    if ((*dep).alias && unit.className && strcmp((*dep).alias, unit.className) == 0) {
                        already = true;
                    }
                    for (u32 ei = 0u; !already && ei < loadedN; ei++) {
                        if ((*dep).alias && (*extras[ei]).className &&
                            strcmp((*dep).alias, (*extras[ei]).className) == 0) {
                            already = true;
                        }
                    }
                    if (already) {
                        continue;
                    }
                    if (loadedN >= capUnits) {
                        u32 nextCap = capUnits * 2u;
                        VexVmUnit **grown = (VexVmUnit **) vex_vm_arena_zalloc(arena, (bytes) nextCap, sizeof(VexVmUnit *));
                        if (!grown) {
                            break;
                        }
                        memcpy(grown, extras, (bytes) loadedN * sizeof(VexVmUnit *));
                        extras = grown;
                        capUnits = nextCap;
                    }
                    VexVmUnit *eu = (VexVmUnit *) vex_vm_arena_zalloc(arena, 1u, sizeof(VexVmUnit));
                    if (!eu) {
                        continue;
                    }
                    bytes dpLen = (bytes) strlen(dpath);
                    bool isVexSrc = (dpLen >= 4u && strcmp(dpath + dpLen - 4u, ".vex") == 0);
                    bool depOk = false;
                    if (isVexSrc) {
                        u8 *rawBytes = nullptr;
                        bytes rawLen = 0u;
                        if (vex_vm_compile_vex_file(dpath, &rawBytes, &rawLen)) {
                            depOk = vex_vm_load_bytes(arena, rawBytes, rawLen, dpath, eu);
                            vex_vm_free_compiled_bytes(rawBytes);
                        }
                    } else {
                        depOk = vex_vm_load_file(arena, dpath, eu);
                    }
                    if (depOk && vex_vm_apply_trust_policy(eu, dpath, false, forceUntrusted, requireSigned,
                                                           trustKeys, trustKeyCount)) {
                        extras[loadedN] = eu;
                        loadedN = loadedN + 1u;
                    }
                }
            }
            thread.extraUnits = extras;
            thread.extraUnitCount = loadedN;
            thread.extraUnitCap = capUnits;
        }
        const char * entryName = (opts && (*opts).entryMethod) ? (*opts).entryMethod : "main";
        exitCode = vex_vm_run_entry(&thread, entryName, argc, argv);
        vex_vm_thread_destroy(&thread);
    }
    vex_ctx_pop(prevCtx);
    vex_arena_destroy(arena);
    vex_runtime_shutdown();
    return exitCode;
}

i32 vex_vm_run_file_with_setup(const char * vexcPath, u64 enabledCaps,
                               VexVmCapSetupFn setupFn, void *userData,
                               i32 argc, char **argv)
{
    VexVmRunOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.useJit = vex_jit_is_supported();
    return vex_vm_run_file_ex(vexcPath, enabledCaps, setupFn, userData, &opts, argc, argv);
}

int32_t vex_vm_run_file_secure(const char *vexcPath, uint64_t enabledCaps,
                               bool useJit, bool jitStats,
                               bool untrusted, bool requireSigned,
                               const char *const *trustKeySpecs, uint32_t trustKeyCount,
                               const char *const *extraVexcPaths, uint32_t extraCount,
                               const char *const *searchDirs, uint32_t searchDirCount,
                               int32_t argc, char **argv)
{
    VexVmRunOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.useJit = useJit;
    opts.jitStats = jitStats;
    opts.untrusted = untrusted;
    opts.requireSigned = requireSigned;
    opts.trustKeySpecs = (const char *const *) trustKeySpecs;
    opts.trustKeyCount = (u32) trustKeyCount;
    opts.extraVexcPaths = (const char *const *) extraVexcPaths;
    opts.extraCount = (u32) extraCount;
    opts.searchDirs = (const char *const *) searchDirs;
    opts.searchDirCount = (u32) searchDirCount;
    return (int32_t) vex_vm_run_file_ex((const char *) vexcPath, (u64) enabledCaps, nullptr, nullptr, &opts, argc, argv);
}

int32_t vex_vm_run_method_opts(const char *vexcPath, const char *methodName,
                               uint64_t enabledCaps, bool useJit,
                               const char *const *extraVexcPaths, uint32_t extraCount,
                               const char *const *searchDirs, uint32_t searchDirCount)
{
    VexVmRunOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.useJit = useJit;
    opts.extraVexcPaths = (const char *const *) extraVexcPaths;
    opts.extraCount = (u32) extraCount;
    opts.searchDirs = (const char *const *) searchDirs;
    opts.searchDirCount = (u32) searchDirCount;
    opts.entryMethod = methodName;
    return (int32_t) vex_vm_run_file_ex((const char *) vexcPath, (u64) enabledCaps,
                                        nullptr, nullptr, &opts, 0, nullptr);
}

int32_t vex_vm_run_file_opts(const char *vexcPath, uint64_t enabledCaps,
                             bool useJit, bool jitStats,
                             const char *const *extraVexcPaths, uint32_t extraCount,
                             const char *const *searchDirs, uint32_t searchDirCount,
                             int32_t argc, char **argv)
{
    return vex_vm_run_file_secure(vexcPath, enabledCaps, useJit, jitStats,
                                  false, false, nullptr, 0u,
                                  extraVexcPaths, extraCount, searchDirs, searchDirCount,
                                  argc, argv);
}

/**
 * Loads and executes a .vexc v2 bytecode file under the given host capability mask.
 * @param vexcPath    path to the .vexc v2 file
 * @param enabledCaps host-granted VEX_CAP_* bitmask
 * @param argc        application argument count
 * @param argv        application argument vector
 * @return process exit code (77 on capability denial, 0 for void main)
 */
int32_t vex_vm_run_file(const char *vexcPath, uint64_t enabledCaps, int32_t argc, char **argv)
{
    return (int32_t) vex_vm_run_file_with_setup(vexcPath, (u64) enabledCaps, nullptr, nullptr, argc, argv);
}
