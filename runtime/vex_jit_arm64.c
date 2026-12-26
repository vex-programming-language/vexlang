#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif

#include "vex_jit_arm64_internal.h"

#if defined(__APPLE__) && defined(__aarch64__)
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <sys/mman.h>
#endif

static const u8 s_calleeGprs[VEX_JIT_CALLEE_GPRS] = { 20u, 21u, 22u, 23u, 24u, 25u, 26u, 27u, 28u };
static const u8 s_callerGprs[VEX_JIT_CALLER_GPRS] = { 11u, 12u, 13u, 14u, 15u, 8u, 5u, 4u, 3u, 2u, 1u };
static const u8 s_calleeFprs[VEX_JIT_CALLEE_FPRS] = { 8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u };
static const u8 s_callerFprs[VEX_JIT_CALLER_FPRS] = { 4u, 5u, 6u, 7u };

static const char * vex_jit_name_str(const VexVmUnit *unit, u16 idx)
{
    if (!unit || (u32) idx >= (*unit).nameCount || !(*unit).names[idx].text) {
        return "";
    }
    return (*unit).names[idx].text;
}

static u8 vex_jit_type_kind(const char * tn, bool isSlice)
{
    if (isSlice) {
        return (u8) VEX_JK_SLICE;
    }
    if (tn && vex_cstr_eq(tn, "range")) {
        return (u8) VEX_JK_SLICE;
    }
    if (!tn || tn[0] == '\0' || vex_cstr_eq(tn, "void") || vex_cstr_eq(tn, "fn")) {
        return (u8) VEX_JK_INT;
    }
    if (vex_cstr_eq(tn, "f64") || vex_cstr_eq(tn, "f32") ||
        vex_cstr_eq(tn, "f16") || vex_cstr_eq(tn, "b16")) {
        return (u8) VEX_JK_F64;
    }
    if (vex_cstr_eq(tn, "string") || vex_cstr_eq(tn, "str")) {
        return (u8) VEX_JK_STR;
    }
    if (vex_cstr_eq(tn, "u8") || vex_cstr_eq(tn, "u16") || vex_cstr_eq(tn, "u32") ||
        vex_cstr_eq(tn, "u64") || vex_cstr_eq(tn, "u128") || vex_cstr_eq(tn, "bytes") ||
        vex_cstr_eq(tn, "bool") || vex_cstr_eq(tn, "utf8") || vex_cstr_eq(tn, "rgba8") ||
        vex_cstr_eq(tn, "bit1") || vex_cstr_eq(tn, "bit2") || vex_cstr_eq(tn, "bit4") ||
        vex_cstr_eq(tn, "bit8") || vex_cstr_eq(tn, "bit16") || vex_cstr_eq(tn, "bit32") ||
        vex_cstr_eq(tn, "bit64")) {
        return (u8) VEX_JK_UINT;
    }
    if (vex_cstr_eq(tn, "i8") || vex_cstr_eq(tn, "i16") || vex_cstr_eq(tn, "i32") ||
        vex_cstr_eq(tn, "i64") || vex_cstr_eq(tn, "i128") || vex_cstr_eq(tn, "fix64") ||
        vex_cstr_eq(tn, "char") || vex_cstr_eq(tn, "enum")) {
        return (u8) VEX_JK_INT;
    }
    if (vex_cstr_eq(tn, "color") || vex_cstr_eq(tn, "any") || vex_cstr_eq(tn, "fix128") ||
        vex_cstr_eq(tn, "vec2f") || vex_cstr_eq(tn, "vec3f") || vex_cstr_eq(tn, "vec4f") ||
        vex_cstr_eq(tn, "vec2q") || vex_cstr_eq(tn, "vec3q") || vex_cstr_eq(tn, "vec4q") ||
        vex_cstr_eq(tn, "mat2f") || vex_cstr_eq(tn, "mat3f") || vex_cstr_eq(tn, "mat4f")) {
        return (u8) VEX_JK_WIDE;
    }
    return (u8) VEX_JK_HANDLE;
}

static bool vex_jit_is_pair_kind(u8 kind)
{
    return kind == (u8) VEX_JK_STR || kind == (u8) VEX_JK_SLICE ||
           kind == (u8) VEX_JK_HANDLE;
}

static bool vex_jit_is_scalar_kind(u8 kind)
{
    return kind == (u8) VEX_JK_INT || kind == (u8) VEX_JK_UINT ||
           kind == (u8) VEX_JK_F64 || kind == (u8) VEX_JK_SECURE;
}

static bool vex_jit_is_gpr_scalar(u8 kind)
{
    return kind == (u8) VEX_JK_INT || kind == (u8) VEX_JK_UINT ||
           kind == (u8) VEX_JK_SECURE;
}

static bool vex_jit_reg_is_fix64(const VexVmUnit *unit, const VexVmMethod *m, u16 reg)
{
    if (!unit || !m || !(*m).regTypes || reg >= (*m).regCount) {
        return false;
    }
    return vex_cstr_eq(vex_jit_name_str(unit, (*m).regTypes[reg].typeIdx), "fix64");
}

static u64 vex_jit_cast_const_int(u64 val, const char * dstTy, bool srcUnsigned)
{
    i64 iv = (i64) val;
    if (vex_cstr_eq(dstTy, "bit1")) {
        return val & 1u;
    }
    if (vex_cstr_eq(dstTy, "bit2")) {
        return val & 3u;
    }
    if (vex_cstr_eq(dstTy, "bit4")) {
        return val & 15u;
    }
    if (vex_cstr_eq(dstTy, "u8") || vex_cstr_eq(dstTy, "utf8") || vex_cstr_eq(dstTy, "bit8")) {
        return (u64) (u8) val;
    }
    if (vex_cstr_eq(dstTy, "u16") || vex_cstr_eq(dstTy, "bit16")) {
        return (u64) (u16) val;
    }
    if (vex_cstr_eq(dstTy, "u32") || vex_cstr_eq(dstTy, "bit32") || vex_cstr_eq(dstTy, "rgba8")) {
        return (u64) (u32) val;
    }
    if (vex_cstr_eq(dstTy, "i8")) {
        return (u64) (i64) (i8) (srcUnsigned ? (i64) val : iv);
    }
    if (vex_cstr_eq(dstTy, "i16")) {
        return (u64) (i64) (i16) (srcUnsigned ? (i64) val : iv);
    }
    if (vex_cstr_eq(dstTy, "i32")) {
        return (u64) (i64) (i32) (srcUnsigned ? (i64) val : iv);
    }
    if (vex_cstr_eq(dstTy, "bool")) {
        return val != 0u ? 1u : 0u;
    }
    return val;
}

static i64 vex_jit_rt_fix64_div(VexVmThread *t, i64 a, i64 b, u32 line)
{
    return vex_fix64_div(a, b, t ? (*t).sourceTag : "?", line);
}

static u64 vex_jit_rt_streq(const char * aPtr, u64 aLen, const char * bPtr, u64 bLen)
{
    return vex_str_eq(vex_str_from_parts(aPtr, (bytes) aLen), vex_str_from_parts(bPtr, (bytes) bLen)) ? 1u : 0u;
}

static void *vex_jit_rt_alloc_slice(VexVmThread *t, u64 elemSize, i64 count, const char * src, u32 line)
{
    bytes n = vex_checked_alloc_len(count, src, line);
    return vex_slice_alloc_raw((*t).arena, (bytes) elemSize, n);
}

static fn vex_jit_rt_free_slice(VexVmThread *t, void *ptr, u32 line)
{
    (discard) vex_arena_free_raw((*t).arena, ptr, (*t).sourceTag, line);
}

static fn vex_jit_rt_free_string(VexVmThread *t, const char *ptr, u64 len, u32 line)
{
    VexString s;
    s.ptr = ptr;
    s.len = (bytes) len;
    vex_str_buf_free((*t).arena, s, (*t).sourceTag, line);
}

static fn vex_jit_rt_free_paged(u64 handle)
{
    vex_paged_free(handle);
}

static u16 vex_jit_class_tag16(const char *name)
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

static fn vex_jit_rt_alloc_obj(VexVmThread *t, u64 typeId, u64 sizeBytes, u64 *outId, void **outPtr)
{
    bytes sz = (bytes) (sizeBytes > 0u ? sizeBytes : 8u);
    u64 hid = 0u;
    void *p = vex_arena_alloc((*t).arena, typeId > 0u ? typeId : 1u, sz, &hid);
    memset(p, 0, sz);
    *outId = hid;
    *outPtr = p;
}

static fn vex_jit_rt_free_obj(VexVmThread *t, u64 *ioId, void **ioPtr, u32 line)
{
    (discard) vex_arena_free_handle(ioId, ioPtr, (*t).sourceTag, line);
}

static u64 vex_jit_rt_checked_idx(VexVmThread *t, i64 idx, u64 len, u32 line)
{
    return (u64) vex_checked_idx(idx, (bytes) len, (*t).sourceTag, line);
}

static u64 vex_jit_rt_checked_slice_len(VexVmThread *t, i64 start, i64 end, u64 len, u32 line)
{
    return (u64) vex_checked_slice_len(start, end, (bytes) len, (*t).sourceTag, line);
}

static i64 vex_jit_rt_checked_div_i64(VexVmThread *t, i64 a, i64 b, u32 line)
{
    return vex_checked_div_i64(a, b, (*t).sourceTag, line);
}

static u64 vex_jit_rt_checked_div_u64(VexVmThread *t, u64 a, u64 b, u32 line)
{
    return vex_checked_div_u64(a, b, (*t).sourceTag, line);
}

static u64 vex_jit_rt_bit_window(VexVmThread *t, u64 val, i64 start, i64 end, u32 width, u32 line)
{
    return vex_bit_window(val, start, end, width, (*t).sourceTag, line);
}

static i64 vex_jit_rt_checked_mod_i64(VexVmThread *t, i64 a, i64 b, u32 line)
{
    return vex_checked_mod_i64(a, b, (*t).sourceTag, line);
}

static u64 vex_jit_rt_checked_mod_u64(VexVmThread *t, u64 a, u64 b, u32 line)
{
    return vex_checked_mod_u64(a, b, (*t).sourceTag, line);
}

static f64 vex_jit_rt_checked_div_f64(VexVmThread *t, f64 a, f64 b, u32 line)
{
    return vex_checked_div_f64(a, b, (*t).sourceTag, line);
}

static fn vex_jit_rt_checked_field(VexVmThread *t, u64 id, void *ptr, u64 offset, u64 size, u32 line)
{
    vex_checked_handle_field(id, ptr, offset, size, (*t).sourceTag, line);
}


static u64 vex_jit_rt_secure_alloc(u64 elemSize, u64 isTrans)
{
    bytes esz = (bytes) (elemSize > 0u ? elemSize : 8u);
    if (esz > sizeof(VexVmVal)) {
        esz = sizeof(VexVmVal);
    }
    VexVmVal z;
    memset(&z, 0, sizeof(z));
    return isTrans ? vex_transient_alloc(esz, &z) : vex_secure_alloc(esz, &z);
}

static fn vex_jit_rt_secure_read(u64 box, void *dst, u64 elemSize, u64 isTrans)
{
    bytes esz = (bytes) (elemSize > 0u ? elemSize : 8u);
    if (esz > sizeof(VexVmVal)) {
        esz = sizeof(VexVmVal);
    }
    memset(dst, 0, sizeof(VexVmVal));
    if (isTrans) {
        vex_transient_read(box, dst, esz);
    } else {
        vex_secure_read(box, dst, esz);
    }
}

static fn vex_jit_rt_secure_write(u64 box, const void *src, u64 elemSize, u64 isTrans)
{
    bytes esz = (bytes) (elemSize > 0u ? elemSize : 8u);
    if (esz > sizeof(VexVmVal)) {
        esz = sizeof(VexVmVal);
    }
    if (isTrans) {
        vex_transient_write(box, src, esz);
    } else {
        vex_secure_write(box, src, esz);
    }
}

static fn vex_jit_rt_secure_wipe(u64 box, u64 isTrans)
{
    if (isTrans) {
        vex_transient_wipe(box);
    } else {
        vex_secure_wipe(box);
    }
}

static fn vex_jit_rt_secure_free(u64 box, u64 isTrans)
{
    if (isTrans) {
        vex_transient_free(box);
    } else {
        vex_secure_free(box);
    }
}

static i64 vex_jit_rt_nano_time(VexVmThread *t)
{
    if (!vex_vm_check_cap_gate(t, VEX_CAP_SYS, "System")) {
        return 0;
    }
    return vex_cap_sys_nano_time((*t).caps);
}

static bool vex_jit_rt_builtin(VexVmThread *t, const VexVmMethod *cm, const VexVmInstr *ins,
                               const u16 *argRegHints, const VexVmVal *args, u16 argc,
                               VexVmVal *outDst)
{
    const VexVmUnit *unit = (*t).unit;
    const char * objName = vex_jit_name_str(unit, (*ins).a);
    const char * methName = vex_jit_name_str(unit, (*ins).b);
    if (vex_cstr_eq(objName, "Console") &&
        (vex_cstr_eq(methName, "print") || vex_cstr_eq(methName, "println") ||
         vex_cstr_eq(methName, "write"))) {
        if (!vex_vm_check_cap_gate(t, VEX_CAP_IO, "Console")) {
            return false;
        }
        for (u16 i = 0u; i < argc; i++) {
            vex_vm_exec_print_val(unit, cm, argRegHints[i], args[i]);
        }
        if (!vex_cstr_eq(methName, "write")) {
            fputc('\n', stdout);
        }
        fflush(stdout);
        memset(outDst, 0, sizeof(VexVmVal));
        return true;
    }
    if (cm && (*cm).instrs && ins >= (*cm).instrs &&
        (u32) (ins - (*cm).instrs) < (*cm).instrCount) {
        (*t).curPc = (u32) (ins - (*cm).instrs);
    }
    return vex_vm_exec_builtin(t, cm, ins, nullptr, argRegHints, args, argc, outDst);
}

static bool vex_jit_rt_cap(VexVmThread *t, const VexVmInstr *ins,
                           const VexVmVal *args, u16 argc, VexVmVal *outDst)
{
    return vex_vm_exec_cap(t, ins, args, argc, outDst);
}

static bool vex_jit_rt_call_indirect(VexVmThread *t, u64 fnHandle,
                                     const VexVmVal *args, u16 argc, VexVmVal *outDst)
{
    return vex_vm_exec_call_indirect(t, fnHandle, args, argc, outDst);
}

static bool vex_jit_rt_gpu_from_discrete(VexVmThread *t, u64 devHandle, u16 shaderIdx,
                                         u64 *outPipe, void **outDev)
{
    *outPipe = 0u;
    *outDev = nullptr;
    if (!vex_vm_check_cap_gate(t, VEX_CAP_GPU, "GraphicsCompute.fromDiscrete")) {
        return false;
    }
    const VexVmUnit *unit = (*t).unit;
    u64 pipeHandle = 0u;
    if (unit && (u32) shaderIdx < (*unit).shaderCount && devHandle != 0u) {
        const VexVmShader *sh = &(*unit).shaders[shaderIdx];
        if ((*sh).mslSrc && (*sh).mslSrc[0] != '\0') {
            pipeHandle = vex_cap_gpu_pipeline_create_msl(
                (*t).caps, devHandle, (*sh).mslSrc,
                vex_jit_name_str(unit, (*sh).mslEntryIdx));
        }
        if (pipeHandle == 0u && (*sh).spvBytes && (*sh).spvByteLen >= 4u) {
            pipeHandle = vex_cap_gpu_pipeline_create_spv(
                (*t).caps, devHandle, (const u32 *) (*sh).spvBytes,
                (bytes) (*sh).spvByteLen,
                vex_jit_name_str(unit, (*sh).vkEntryIdx));
        }
    }
    *outPipe = pipeHandle;
    *outDev = (void *) (uintptr_t) devHandle;
    return true;
}

static bool vex_jit_rt_extern(VexVmThread *t, const VexVmMethod *cm,
                              const VexVmInstr *ins, const u16 *argRegHints,
                              const char * fnName, const VexVmVal *args,
                              u16 argc, VexVmVal *outDst)
{
    memset(outDst, 0, sizeof(VexVmVal));
    if (t) {
        for (u32 i = 0u; i < (*t).hostFnCount; i++) {
            if (vex_cstr_eq((*t).hostFns[i].name, fnName)) {
                return (*t).hostFns[i].cb(t, args, argc, outDst, (*t).hostFns[i].ud);
            }
        }
    }
    VexJitContext *ctx = (VexJitContext *) (*t).jitCtx;
    if (ctx) {
        for (u32 i = 0u; i < (*ctx).hostFnCount; i++) {
            if (vex_cstr_eq((*ctx).hostFns[i].name, fnName)) {
                return (*ctx).hostFns[i].callback(t, args, argc, outDst);
            }
        }
        if (!ins || (*ins).op != VEX_OP_CALL_EXTERN_VAL) {
            const VexJitMethod *jm = vex_jit_find(ctx, nullptr, fnName);
            if (jm) {
                VexVmUnit *savedUnit = (*t).unit;
                (*t).unit = (VexVmUnit *) (*jm).unit;
                bool ok = vex_jit_call_method(ctx, t, jm, args, argc, outDst);
                (*t).unit = savedUnit;
                return ok;
            }
        }
    }
    if (ins && (*ins).op == VEX_OP_CALL_CLASS_VAL && (*t).unit) {
        const char *objName = vex_jit_name_str((*t).unit, (*ins).a);
        if (vex_cstr_eq(objName, "String") || vex_cstr_eq(objName, "UTF8") ||
            vex_cstr_eq(objName, "Number") || vex_cstr_eq(objName, "Object") ||
            vex_cstr_eq(objName, "Type") || vex_cstr_eq(objName, "Class") ||
            vex_cstr_eq(objName, "Field") ||
            vex_cstr_eq(objName, "Array") || vex_cstr_eq(objName, "Struct") ||
            vex_cstr_eq(objName, "Console") || vex_cstr_eq(objName, "System") ||
            vex_cstr_eq(objName, "Secure") || vex_cstr_eq(objName, "Paged") ||
            vex_cstr_eq(objName, "Math") || vex_cstr_eq(objName, "FastMath") ||
            vex_cstr_eq(objName, "StrictMath") || vex_cstr_eq(objName, "File") ||
            vex_cstr_eq(objName, "Range") || vex_cstr_eq(objName, "GraphicsDevice") ||
            vex_cstr_eq(objName, "GraphicsBuffer") || vex_cstr_eq(objName, "GraphicsCompute") ||
            vex_cstr_eq(objName, "GraphicsImage") || vex_cstr_eq(objName, "GraphicsSurface") ||
            vex_cstr_eq(objName, "GraphicsRenderer")) {
            return vex_jit_rt_builtin(t, cm, ins, argRegHints, args, argc, outDst);
        }
    }
    if (vex_vm_exec_extern(t, cm, ins, argRegHints, fnName, 0u, args, argc, outDst)) {
        return true;
    }
    fprintf(stderr, "error: [VEX-JIT]: unresolved extern call '%s'\n", fnName ? fnName : "");
    (*t).trapped = true;
    (*t).exitCode = 1;
    return false;
}

static fn vex_jit_rt_trap(VexVmThread *t, u16 trapId, u16 msgIdx, u32 line)
{
    VexTrapId tid = (VexTrapId) trapId;
    if (tid >= VEX_TRAP_COUNT) {
        tid = VEX_TRAP_SYSTEM_CRASH_EXPLICIT_SYSTEM_CRASH;
    }
    const char * msg = msgIdx > 0u ? vex_jit_name_str((*t).unit, msgIdx) : nullptr;
    if (msg && msg[0] != '\0') {
        vex_trap_emit_msg(tid, (*t).sourceTag, line, msg, nullptr, (*t).arena);
    } else {
        vex_trap_emit(tid, (*t).sourceTag, line, nullptr, (*t).arena);
    }
    (*t).trapped = true;
    (*t).exitCode = 1;
}

static bool vex_jit_rt_check_cap(VexVmThread *t, u64 reqCaps, const char * name)
{
    return vex_vm_check_cap_gate(t, reqCaps, name);
}

static fn vex_jit_rt_do_cast(VexVmThread *t, const VexVmMethod *cm, u16 dstReg, u16 srcReg,
                             const VexVmVal *srcVal, VexVmVal *outDst)
{
    vex_vm_do_cast((*t).unit, cm, dstReg, srcReg, *srcVal, outDst);
}

static bool vex_jit_rt_find_field(const VexVmUnit *unit, u16 nameIdx, u32 *outOff, u32 *outSz)
{
    return vex_vm_find_field_meta(unit, nameIdx, outOff, outSz);
}

static bool vex_jit_rt_call_uniform(VexJitContext *ctx, VexVmThread *t, u32 methodIdx,
                                    const VexVmVal *args, u16 argc, VexVmVal *outRet)
{
    if (!ctx || methodIdx >= (*ctx).methodCount) {
        return false;
    }
    const VexJitMethod *jm = &(*ctx).methods[methodIdx];
    VexVmUnit *saved = (*t).unit;
    (*t).unit = (VexVmUnit *) (*jm).unit;
    bool ok = vex_jit_call_method(ctx, t, jm, args, argc, outRet);
    (*t).unit = saved;
    return ok;
}

static fn vex_jit_emit_call_c(VexArm64Buf *b, u64 addr)
{
    vex_a64_mov_imm64(b, 16u, addr);
    vex_a64_blr(b, 16u);
}

static fn vex_jit_add_patch(VexJitMethodState *st, u32 instrIdx, u32 targetId, u8 kind, u8 cond, u8 reg)
{
    if ((*st).patchCount >= (*st).patchCap) {
        u32 nc = (*st).patchCap == 0u ? 64u : (*st).patchCap * 2u;
        VexArm64Patch *np = (VexArm64Patch *) realloc((*st).patches, (bytes) nc * sizeof(VexArm64Patch));
        if (!np) {
            return;
        }
        (*st).patches = np;
        (*st).patchCap = nc;
    }
    (*st).patches[(*st).patchCount].instrIdx = instrIdx;
    (*st).patches[(*st).patchCount].targetId = targetId;
    (*st).patches[(*st).patchCount].kind = kind;
    (*st).patches[(*st).patchCount].cond = cond;
    (*st).patches[(*st).patchCount].reg = reg;
    (*st).patchCount = (*st).patchCount + 1u;
}

static fn vex_jit_add_call_patch(VexJitUnitPlan *plan, u32 instrIdx, u32 targetMethodIdx)
{
    if ((*plan).callPatchCount >= (*plan).callPatchCap) {
        u32 nc = (*plan).callPatchCap == 0u ? 32u : (*plan).callPatchCap * 2u;
        VexJitCallPatch *np = (VexJitCallPatch *) realloc((*plan).callPatches,
                                                          (bytes) nc * sizeof(VexJitCallPatch));
        if (!np) {
            return;
        }
        (*plan).callPatches = np;
        (*plan).callPatchCap = nc;
    }
    (*plan).callPatches[(*plan).callPatchCount].instrIdx = instrIdx;
    (*plan).callPatches[(*plan).callPatchCount].targetMethodIdx = targetMethodIdx;
    (*plan).callPatchCount = (*plan).callPatchCount + 1u;
}

static u32 vex_jit_find_method_idx(const VexJitContext *ctx, const VexVmUnit *preferUnit,
                                   const char * classOrPrefix, const char * methodName)
{
    if (classOrPrefix && classOrPrefix[0] != '\0') {
        for (u32 i = 0u; i < (*ctx).methodCount; i++) {
            const VexJitMethod *jm = &(*ctx).methods[i];
            const VexVmUnit *u = (*jm).unit;
            if (((*u).className && vex_cstr_eq((*u).className, classOrPrefix)) ||
                ((*u).symbolPrefix && vex_cstr_eq((*u).symbolPrefix, classOrPrefix))) {
                if (vex_cstr_eq(vex_jit_name_str(u, (*(*jm).method).nameIdx), methodName)) {
                    return i;
                }
            }
        }
    }
    if (preferUnit) {
        for (u32 i = 0u; i < (*ctx).methodCount; i++) {
            const VexJitMethod *jm = &(*ctx).methods[i];
            if ((*jm).unit == preferUnit &&
                vex_cstr_eq(vex_jit_name_str((*jm).unit, (*(*jm).method).nameIdx), methodName)) {
                return i;
            }
        }
    }
    for (u32 i = 0u; i < (*ctx).methodCount; i++) {
        const VexJitMethod *jm = &(*ctx).methods[i];
        if (vex_cstr_eq(vex_jit_name_str((*jm).unit, (*(*jm).method).nameIdx), methodName)) {
            return i;
        }
    }
    return 0xFFFFFFFFu;
}

static const VexVmUnit *vex_jit_find_unit_by_name(const VexJitContext *ctx, const char *clsName)
{
    if (!ctx || !clsName || clsName[0] == '\0') {
        return nullptr;
    }
    for (u32 i = 0u; i < (*ctx).methodCount; i++) {
        const VexVmUnit *u = (*ctx).methods[i].unit;
        if (!u) {
            continue;
        }
        if (((*u).className && vex_cstr_eq((*u).className, clsName)) ||
            ((*u).symbolPrefix && vex_cstr_eq((*u).symbolPrefix, clsName))) {
            return u;
        }
    }
    return nullptr;
}

static bool vex_jit_unit_inherits_from(const VexJitContext *ctx, const VexVmUnit *sub, const char *baseName)
{
    if (!ctx || !sub || !baseName || baseName[0] == '\0') {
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
        const char *pn = vex_jit_name_str(cur, (*cur).parentTypeIdx);
        if (!pn || pn[0] == '\0') {
            break;
        }
        cur = vex_jit_find_unit_by_name(ctx, pn);
    }
    return false;
}

static bool vex_jit_has_subclasses(const VexJitContext *ctx, const char *baseName)
{
    if (!ctx || !baseName || baseName[0] == '\0') {
        return false;
    }
    for (u32 i = 0u; i < (*ctx).methodCount; i++) {
        const VexVmUnit *u = (*ctx).methods[i].unit;
        if (!u || !(*u).className || (*u).className[0] == '\0') {
            continue;
        }
        if (vex_cstr_eq((*u).className, baseName) ||
            ((*u).symbolPrefix && vex_cstr_eq((*u).symbolPrefix, baseName))) {
            continue;
        }
        if (vex_jit_unit_inherits_from(ctx, u, baseName)) {
            return true;
        }
    }
    return false;
}

static u32 vex_jit_find_exact_method_on_unit(const VexJitContext *ctx, const VexVmUnit *u, const char *fnName)
{
    if (!ctx || !u || !fnName) {
        return 0xFFFFFFFFu;
    }
    for (u32 i = 0u; i < (*ctx).methodCount; i++) {
        const VexJitMethod *jm = &(*ctx).methods[i];
        if ((*jm).unit == u &&
            vex_cstr_eq(vex_jit_name_str(u, (*(*jm).method).nameIdx), fnName)) {
            return i;
        }
    }
    return 0xFFFFFFFFu;
}

static bool vex_jit_rt_call_virtual(VexJitContext *ctx, VexVmThread *t,
                                    const char *baseName, const char *fnName,
                                    u32 fallbackIdx, const VexVmVal *args,
                                    u16 argc, VexVmVal *outRes)
{
    u32 resolvedIdx = fallbackIdx;
    if (argc >= 1u && args && args[0].handle.ptr != nullptr && baseName && baseName[0] != '\0') {
        u16 rtag = (u16) (args[0].handle.id & 0xFFFFu);
        const VexVmUnit *dynUnit = nullptr;
        for (u32 i = 0u; i < (*ctx).methodCount; i++) {
            const VexVmUnit *u = (*ctx).methods[i].unit;
            if (!u || !(*u).className) {
                continue;
            }
            if (vex_jit_class_tag16((*u).className) == rtag &&
                vex_jit_unit_inherits_from(ctx, u, baseName)) {
                dynUnit = u;
                break;
            }
        }
        for (u32 hop = 0u; dynUnit && hop < 16u; hop++) {
            u32 idx = vex_jit_find_exact_method_on_unit(ctx, dynUnit, fnName);
            if (idx != 0xFFFFFFFFu) {
                resolvedIdx = idx;
                break;
            }
            if ((*dynUnit).parentTypeIdx == 0u) {
                break;
            }
            const char *pn = vex_jit_name_str(dynUnit, (*dynUnit).parentTypeIdx);
            dynUnit = vex_jit_find_unit_by_name(ctx, pn);
        }
    }
    if (resolvedIdx == 0xFFFFFFFFu) {
        fprintf(stderr, "error: [VEX-JIT]: unresolved virtual call '%s.%s'\n",
                baseName ? baseName : "", fnName ? fnName : "");
        (*t).trapped = true;
        (*t).exitCode = 1;
        return false;
    }
    return vex_jit_rt_call_uniform(ctx, t, resolvedIdx, args, argc, outRes);
}

static u32 vex_jit_load_sv_gpr(VexArm64Buf *b, const VexJitMethodState *st, u32 sv, u32 scratch)
{
    const VexJitSv *s = &(*st).svs[sv];
    if ((*s).physReg >= 0) {
        return (u32) (*s).physReg;
    }
    vex_a64_ldr_x_off(b, scratch, 31u, (u32) (*s).spillOff, 17u);
    return scratch;
}

static u32 vex_jit_load_vreg_gpr(VexArm64Buf *b, const VexJitMethodState *st, u16 vreg, u32 scratch)
{
    if (vreg < (*st).regCount && (*st).isConst[vreg]) {
        vex_a64_mov_imm64(b, scratch, (*st).constVal[vreg]);
        return scratch;
    }
    u32 sv = (*st).vregToSvLo[vreg];
    if (sv == 0xFFFFFFFFu) {
        vex_a64_movz(b, scratch, 0u, 0u);
        return scratch;
    }
    return vex_jit_load_sv_gpr(b, st, sv, scratch);
}

static fn vex_jit_load_vreg_gpr_into(VexArm64Buf *b, const VexJitMethodState *st, u16 vreg, u32 dstReg)
{
    if (vreg < (*st).regCount && (*st).isConst[vreg]) {
        vex_a64_mov_imm64(b, dstReg, (*st).constVal[vreg]);
        return;
    }
    u32 sv = (*st).vregToSvLo[vreg];
    if (sv == 0xFFFFFFFFu) {
        vex_a64_movz(b, dstReg, 0u, 0u);
        return;
    }
    const VexJitSv *s = &(*st).svs[sv];
    if ((*s).physReg >= 0) {
        vex_a64_mov_reg(b, dstReg, (u32) (*s).physReg);
    } else {
        vex_a64_ldr_x_off(b, dstReg, 31u, (u32) (*s).spillOff, 17u);
    }
}

static fn vex_jit_store_sv_gpr(VexArm64Buf *b, const VexJitMethodState *st, u32 sv, u32 srcReg)
{
    const VexJitSv *s = &(*st).svs[sv];
    if ((*s).physReg >= 0) {
        vex_a64_mov_reg(b, (u32) (*s).physReg, srcReg);
    } else {
        vex_a64_str_x_off(b, srcReg, 31u, (u32) (*s).spillOff, 17u);
    }
}

static u32 vex_jit_dst_sv_gpr(const VexJitMethodState *st, u32 sv, u32 scratch)
{
    const VexJitSv *s = &(*st).svs[sv];
    if ((*s).physReg >= 0) {
        return (u32) (*s).physReg;
    }
    return scratch;
}

static u32 vex_jit_load_vreg_fpr(VexArm64Buf *b, const VexJitMethodState *st, u16 vreg, u32 dScratch)
{
    if (vreg >= (*st).regCount) {
        vex_a64_movz(b, 10u, 0u, 0u);
        vex_a64_fmov_d_x(b, dScratch, 10u);
        return dScratch;
    }
    u32 sv = (*st).vregToSvLo[vreg];
    if (sv == 0xFFFFFFFFu) {
        vex_a64_movz(b, 10u, 0u, 0u);
        vex_a64_fmov_d_x(b, dScratch, 10u);
        return dScratch;
    }
    const VexJitSv *s = &(*st).svs[sv];
    if ((*s).isFp) {
        if ((*s).physReg >= 0) {
            return (u32) (*s).physReg;
        }
        vex_a64_ldr_d_off(b, dScratch, 31u, (u32) (*s).spillOff, 17u);
        return dScratch;
    }
    u32 r = vex_jit_load_sv_gpr(b, st, sv, 10u);
    if ((*st).kinds[vreg] == (u8) VEX_JK_UINT) {
        vex_a64_ucvtf_d_x(b, dScratch, r);
    } else {
        vex_a64_scvtf_d_x(b, dScratch, r);
    }
    return dScratch;
}

static fn vex_jit_store_vreg_fpr(VexArm64Buf *b, const VexJitMethodState *st, u16 vreg, u32 dSrc)
{
    u32 sv = (*st).vregToSvLo[vreg];
    if (sv == 0xFFFFFFFFu) {
        return;
    }
    const VexJitSv *s = &(*st).svs[sv];
    if ((*s).physReg >= 0) {
        if ((u32) (*s).physReg != dSrc) {
            vex_a64_fmov_d_d(b, (u32) (*s).physReg, dSrc);
        }
    } else {
        vex_a64_str_d_off(b, dSrc, 31u, (u32) (*s).spillOff, 17u);
    }
}

static fn vex_jit_pack_vreg_to_val(VexArm64Buf *b, const VexJitMethodState *st, u16 vreg, u32 dstPtrReg)
{
    vex_a64_stp_off(b, 31u, 31u, dstPtrReg, 0);
    vex_a64_stp_off(b, 31u, 31u, dstPtrReg, 16);
    if (vreg >= (*st).regCount) {
        return;
    }
    u8 k = (*st).kinds[vreg];
    if (k == (u8) VEX_JK_WIDE) {
        u32 off = (*st).vregWideOff[vreg];
        if (off <= 4095u) {
            vex_a64_add_imm(b, 17u, 31u, off);
        } else {
            vex_a64_mov_imm64(b, 17u, (u64) off);
            vex_a64_add_reg(b, 17u, 31u, 17u);
        }
        vex_a64_ldp_off(b, 9u, 10u, 17u, 0);
        vex_a64_stp_off(b, 9u, 10u, dstPtrReg, 0);
        vex_a64_ldp_off(b, 9u, 10u, 17u, 16);
        vex_a64_stp_off(b, 9u, 10u, dstPtrReg, 16);
    } else if (vex_jit_is_pair_kind(k)) {
        u32 lo = vex_jit_load_sv_gpr(b, st, (*st).vregToSvLo[vreg], 9u);
        u32 hi = vex_jit_load_sv_gpr(b, st, (*st).vregToSvHi[vreg], 10u);
        vex_a64_stp_off(b, lo, hi, dstPtrReg, 0);
    } else if (k == (u8) VEX_JK_F64) {
        u32 dr = vex_jit_load_vreg_fpr(b, st, vreg, 16u);
        vex_a64_str_d(b, dr, dstPtrReg, 0u);
    } else {
        u32 r = vex_jit_load_vreg_gpr(b, st, vreg, 9u);
        vex_a64_str_x(b, r, dstPtrReg, 0u);
    }
}

static fn vex_jit_unpack_val_to_vreg(VexArm64Buf *b, const VexJitMethodState *st, u16 vreg, u32 srcPtrReg)
{
    if (vreg >= (*st).regCount) {
        return;
    }
    u8 k = (*st).kinds[vreg];
    if (k == (u8) VEX_JK_WIDE) {
        u32 off = (*st).vregWideOff[vreg];
        if (off <= 4095u) {
            vex_a64_add_imm(b, 17u, 31u, off);
        } else {
            vex_a64_mov_imm64(b, 17u, (u64) off);
            vex_a64_add_reg(b, 17u, 31u, 17u);
        }
        vex_a64_ldp_off(b, 9u, 10u, srcPtrReg, 0);
        vex_a64_stp_off(b, 9u, 10u, 17u, 0);
        vex_a64_ldp_off(b, 9u, 10u, srcPtrReg, 16);
        vex_a64_stp_off(b, 9u, 10u, 17u, 16);
    } else if (vex_jit_is_pair_kind(k)) {
        vex_a64_ldr_x(b, 9u, srcPtrReg, 0u);
        vex_a64_ldr_x(b, 10u, srcPtrReg, 8u);
        vex_jit_store_sv_gpr(b, st, (*st).vregToSvLo[vreg], 9u);
        vex_jit_store_sv_gpr(b, st, (*st).vregToSvHi[vreg], 10u);
    } else if (k == (u8) VEX_JK_F64) {
        vex_a64_ldr_d(b, 16u, srcPtrReg, 0u);
        vex_jit_store_vreg_fpr(b, st, vreg, 16u);
    } else {
        vex_a64_ldr_x(b, 9u, srcPtrReg, 0u);
        vex_jit_store_sv_gpr(b, st, (*st).vregToSvLo[vreg], 9u);
    }
}

static fn vex_jit_emit_check_err_to_epilogue(VexArm64Buf *b, VexJitMethodState *st)
{
    u32 dOff = (u32) offsetof(VexVmThread, denied);
    u32 tOff = (u32) offsetof(VexVmThread, trapped);
    vex_a64_ldrb(b, 9u, 19u, dOff);
    vex_a64_ldrb(b, 10u, 19u, tOff);
    vex_a64_orr_reg(b, 9u, 9u, 10u);
    u32 idx = vex_a64_pos(b);
    vex_a64_cbnz(b, 9u, 0);
    vex_jit_add_patch(st, idx, (*st).epilogueLabel, 3u, 0u, 9u);
}

static VexArm64Cond vex_jit_cmp_cond(u8 op, bool isUnsigned, bool isFloat)
{
    if (op == VEX_OP_CMP_EQ_VAL) {
        return VEX_A64_EQ;
    }
    if (op == VEX_OP_CMP_NEQ_VAL) {
        return VEX_A64_NE;
    }
    if (isFloat) {
        if (op == VEX_OP_CMP_LT_VAL) {
            return VEX_A64_MI;
        }
        if (op == VEX_OP_CMP_LTE_VAL) {
            return VEX_A64_LS;
        }
        if (op == VEX_OP_CMP_GT_VAL) {
            return VEX_A64_GT;
        }
        return VEX_A64_GE;
    }
    if (op == VEX_OP_CMP_LT_VAL) {
        return isUnsigned ? VEX_A64_LO : VEX_A64_LT;
    }
    if (op == VEX_OP_CMP_LTE_VAL) {
        return isUnsigned ? VEX_A64_LS : VEX_A64_LE;
    }
    if (op == VEX_OP_CMP_GT_VAL) {
        return isUnsigned ? VEX_A64_HI : VEX_A64_GT;
    }
    return isUnsigned ? VEX_A64_HS : VEX_A64_GE;
}

static bool vex_jit_is_cmp_op(u8 op)
{
    return op >= VEX_OP_CMP_EQ_VAL && op <= VEX_OP_CMP_GTE_VAL;
}

static bool vex_jit_instr_calls_c(const VexVmUnit *unit, const VexVmMethod *cm, const VexVmInstr *ins)
{
    u8 op = (*ins).op;
    u8 fl = (*ins).flags;
    if (op == VEX_OP_ALLOC_OBJ_VAL || op == VEX_OP_DECONSTRUCT_VAL ||
        op == VEX_OP_ALLOC_SLICE_VAL || op == VEX_OP_SECURE_ALLOC_VAL ||
        op == VEX_OP_SECURE_READ_VAL || op == VEX_OP_SECURE_WRITE_VAL ||
        op == VEX_OP_SECURE_WIPE_VAL || op == VEX_OP_CALL_LOCAL_VAL ||
        op == VEX_OP_CALL_CLASS_VAL || op == VEX_OP_CALL_BUILTIN_VAL ||
        op == VEX_OP_CALL_CAP_VAL || op == VEX_OP_CALL_EXTERN_VAL ||
        op == VEX_OP_CALL_INDIRECT_VAL || op == VEX_OP_GPU_FROM_DISCRETE_VAL ||
        op == VEX_OP_TRAP_VAL) {
        return true;
    }
    if (op == VEX_OP_INDEX_GET_VAL || op == VEX_OP_INDEX_SET_VAL) {
        return (fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u;
    }
    if (op == VEX_OP_DIV_VAL || op == VEX_OP_MOD_VAL) {
        if (op == VEX_OP_DIV_VAL &&
            (vex_jit_reg_is_fix64(unit, cm, (*ins).dst) || vex_jit_reg_is_fix64(unit, cm, (*ins).a))) {
            return true;
        }
        return ((fl & VEX_CIFLAG_PROVED_DIV) == 0u) || ((fl & VEX_CIFLAG_ASSERT_TRAPPED) != 0u);
    }
    if (op == VEX_OP_SLICE_LEN_VAL) {
        return false;
    }
    if (op == VEX_OP_SLICE_SUB_VAL) {
        return (fl & VEX_CIFLAG_PROVED_SLICE) == 0u;
    }
    if (op == VEX_OP_RANGE_MAKE_VAL || op == VEX_OP_RANGE_START_VAL || op == VEX_OP_RANGE_END_VAL) {
        return false;
    }
    if (op == VEX_OP_BIT_WINDOW_VAL) {
        return (fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u;
    }
    if (op == VEX_OP_GET_FIELD_VAL || op == VEX_OP_SET_FIELD_VAL) {
        if (op == VEX_OP_GET_FIELD_VAL && (*ins).a < (*cm).regCount && (*cm).regTypes &&
            vex_cstr_eq(vex_jit_name_str(unit, (*cm).regTypes[(*ins).a].typeIdx), "any")) {
            return false;
        }
        return (*ins).d == 1u && (fl & VEX_CIFLAG_PROVED_LIVE) == 0u;
    }
    if ((op == VEX_OP_CMP_EQ_VAL || op == VEX_OP_CMP_NEQ_VAL) &&
        (*ins).a < (*cm).regCount && (*cm).regTypes) {
        const char * tn = vex_jit_name_str(unit, (*cm).regTypes[(*ins).a].typeIdx);
        return vex_cstr_eq(tn, "string") || vex_cstr_eq(tn, "str");
    }
    return false;
}

static fn vex_jit_touch_vreg(const VexJitMethodState *st, u16 vreg, u32 pc, u64 w)
{
    if (vreg >= (*st).regCount) {
        return;
    }
    u32 lo = (*st).vregToSvLo[vreg];
    if (lo != 0xFFFFFFFFu) {
        if (pc < (*st).svs[lo].startPc) {
            (*st).svs[lo].startPc = pc;
        }
        if (pc > (*st).svs[lo].endPc) {
            (*st).svs[lo].endPc = pc;
        }
        (*st).svs[lo].weight = (*st).svs[lo].weight + w;
    }
    u32 hi = (*st).vregToSvHi[vreg];
    if (hi != 0xFFFFFFFFu) {
        if (pc < (*st).svs[hi].startPc) {
            (*st).svs[hi].startPc = pc;
        }
        if (pc > (*st).svs[hi].endPc) {
            (*st).svs[hi].endPc = pc;
        }
        (*st).svs[hi].weight = (*st).svs[hi].weight + w;
    }
}

static bool vex_jit_is_pure_val_op(u8 op)
{
    return op == VEX_OP_ADD_VAL || op == VEX_OP_SUB_VAL || op == VEX_OP_MUL_VAL ||
           op == VEX_OP_DIV_VAL || op == VEX_OP_MOD_VAL || op == VEX_OP_BAND_VAL ||
           op == VEX_OP_BOR_VAL || op == VEX_OP_BXOR_VAL || op == VEX_OP_SHL_VAL ||
           op == VEX_OP_SHR_VAL || op == VEX_OP_NEG_VAL || op == VEX_OP_NOT_VAL ||
           op == VEX_OP_BNOT_VAL || op == VEX_OP_CAST_VAL || op == VEX_OP_INDEX_GET_VAL ||
           op == VEX_OP_SLICE_LEN_VAL || op == VEX_OP_RANGE_START_VAL ||
           op == VEX_OP_RANGE_END_VAL || op == VEX_OP_BIT_WINDOW_VAL;
}

static bool vex_jit_is_def_op(u8 op)
{
    return op != VEX_OP_NOP_VAL && op != VEX_OP_LABEL_VAL && op != VEX_OP_JMP_VAL &&
           op != VEX_OP_BR_IF_FALSE_VAL && op != VEX_OP_RET_VAL && op != VEX_OP_RET_VOID_VAL &&
           op != VEX_OP_TRAP_VAL && op != VEX_OP_ARG_VAL && op != VEX_OP_DECONSTRUCT_VAL &&
           op != VEX_OP_INDEX_SET_VAL && op != VEX_OP_SET_FIELD_VAL &&
           op != VEX_OP_SET_MODVAR_VAL && op != VEX_OP_SECURE_WRITE_VAL &&
           op != VEX_OP_SECURE_WIPE_VAL;
}

static u32 vex_jit_next_non_nop(const VexVmInstr *instrs, u32 n, u32 start)
{
    u32 i = start;
    while (i < n && instrs[i].op == VEX_OP_NOP_VAL) {
        i = i + 1u;
    }
    return i;
}

/**
 * Remaps all source register operands of a bytecode instruction using a 1-based substitution map.
 * @param ins      instruction to update in place
 * @param regCount virtual register count
 * @param regMap   1-based map (0 = unmapped, v > 0 = replace with v - 1)
 */
static fn vex_jit_remap_src(VexVmInstr *ins, u16 regCount, const u16 *regMap)
{
    u8 op = (*ins).op;
    switch (op) {
        case VEX_OP_NOP_VAL:
        case VEX_OP_LABEL_VAL:
        case VEX_OP_JMP_VAL:
        case VEX_OP_RET_VOID_VAL:
        case VEX_OP_TRAP_VAL:
        case VEX_OP_CONST_I64_VAL:
        case VEX_OP_CONST_F64_VAL:
        case VEX_OP_CONST_STR_VAL:
        case VEX_OP_CONST_BOOL_VAL:
        case VEX_OP_CONST_NULL_VAL:
        case VEX_OP_CONST_FN_VAL:
        case VEX_OP_ALLOC_OBJ_VAL:
        case VEX_OP_SECURE_ALLOC_VAL:
        case VEX_OP_GET_MODVAR_VAL:
        case VEX_OP_CALL_LOCAL_VAL:
        case VEX_OP_CALL_CLASS_VAL:
        case VEX_OP_CALL_BUILTIN_VAL:
        case VEX_OP_CALL_EXTERN_VAL:
        case VEX_OP_CALL_CAP_VAL:
            break;
        case VEX_OP_BR_IF_FALSE_VAL:
        case VEX_OP_RET_VAL:
        case VEX_OP_ARG_VAL:
        case VEX_OP_DECONSTRUCT_VAL:
        case VEX_OP_SECURE_WIPE_VAL:
        case VEX_OP_SET_MODVAR_VAL:
        case VEX_OP_MOV_VAL:
        case VEX_OP_NEG_VAL:
        case VEX_OP_NOT_VAL:
        case VEX_OP_BNOT_VAL:
        case VEX_OP_CAST_VAL:
        case VEX_OP_BITCAST_VAL:
        case VEX_OP_SECURE_READ_VAL:
        case VEX_OP_SLICE_LEN_VAL:
        case VEX_OP_RANGE_START_VAL:
        case VEX_OP_RANGE_END_VAL:
        case VEX_OP_GET_FIELD_VAL:
        case VEX_OP_GPU_FROM_DISCRETE_VAL:
        case VEX_OP_CALL_INDIRECT_VAL:
            if ((*ins).a < regCount && regMap[(*ins).a] != 0u) {
                (*ins).a = regMap[(*ins).a] - 1u;
            }
            break;
        case VEX_OP_SECURE_WRITE_VAL:
            if ((*ins).dst < regCount && regMap[(*ins).dst] != 0u) {
                (*ins).dst = regMap[(*ins).dst] - 1u;
            }
            if ((*ins).a < regCount && regMap[(*ins).a] != 0u) {
                (*ins).a = regMap[(*ins).a] - 1u;
            }
            break;
        case VEX_OP_SET_FIELD_VAL:
            if ((*ins).dst < regCount && regMap[(*ins).dst] != 0u) {
                (*ins).dst = regMap[(*ins).dst] - 1u;
            }
            if ((*ins).b < regCount && regMap[(*ins).b] != 0u) {
                (*ins).b = regMap[(*ins).b] - 1u;
            }
            break;
        case VEX_OP_INDEX_SET_VAL:
            if ((*ins).dst < regCount && regMap[(*ins).dst] != 0u) {
                (*ins).dst = regMap[(*ins).dst] - 1u;
            }
            if ((*ins).a < regCount && regMap[(*ins).a] != 0u) {
                (*ins).a = regMap[(*ins).a] - 1u;
            }
            if ((*ins).b < regCount && regMap[(*ins).b] != 0u) {
                (*ins).b = regMap[(*ins).b] - 1u;
            }
            break;
        case VEX_OP_ALLOC_SLICE_VAL:
            if ((*ins).b < regCount && regMap[(*ins).b] != 0u) {
                (*ins).b = regMap[(*ins).b] - 1u;
            }
            break;
        case VEX_OP_SLICE_SUB_VAL:
        case VEX_OP_BIT_WINDOW_VAL:
            if ((*ins).a < regCount && regMap[(*ins).a] != 0u) {
                (*ins).a = regMap[(*ins).a] - 1u;
            }
            if ((*ins).b < regCount && regMap[(*ins).b] != 0u) {
                (*ins).b = regMap[(*ins).b] - 1u;
            }
            if ((*ins).c < regCount && regMap[(*ins).c] != 0u) {
                (*ins).c = regMap[(*ins).c] - 1u;
            }
            break;
        default:
            if ((*ins).a < regCount && regMap[(*ins).a] != 0u) {
                (*ins).a = regMap[(*ins).a] - 1u;
            }
            if ((*ins).b < regCount && regMap[(*ins).b] != 0u) {
                (*ins).b = regMap[(*ins).b] - 1u;
            }
            break;
    }
}

static fn vex_jit_rebuild_label_pcs(const VexVmInstr *instrs, u32 n, u32 *labelPcs, u32 labelCount)
{
    if (!labelPcs) {
        return;
    }
    for (u32 pc = 0u; pc < n; pc++) {
        if (instrs[pc].op == VEX_OP_LABEL_VAL && instrs[pc].dst < labelCount) {
            labelPcs[instrs[pc].dst] = pc;
        }
    }
}

fn vex_jit_opt_instrs(VexVmInstr *instrs, u32 n, const u8 *kinds,
                      u16 regCount, u32 *labelPcs, u32 labelCount)
{
    if (!instrs || n == 0u || !kinds || regCount == 0u) {
        return;
    }

    u32 *uses = (u32 *) calloc(regCount, sizeof(u32));
    u32 *defs = (u32 *) calloc(regCount, sizeof(u32));
    u32 *lblRefs = (u32 *) calloc(labelCount + 1u, sizeof(u32));
    if (!uses || !defs || !lblRefs) {
        free(uses);
        free(defs);
        free(lblRefs);
        return;
    }

    for (u32 pass = 0u; pass < 4u; pass++) {
        memset(uses, 0, (bytes) regCount * sizeof(u32));
        memset(lblRefs, 0, (bytes) (labelCount + 1u) * sizeof(u32));
        for (u32 pc = 0u; pc < n; pc++) {
            const VexVmInstr *ins = &instrs[pc];
            u8 op = (*ins).op;
            if ((op == VEX_OP_JMP_VAL || op == VEX_OP_BR_IF_FALSE_VAL) && (*ins).dst < labelCount) {
                lblRefs[(*ins).dst] = lblRefs[(*ins).dst] + 1u;
            }
            if (op == VEX_OP_NOP_VAL || op == VEX_OP_LABEL_VAL || op == VEX_OP_JMP_VAL ||
                op == VEX_OP_RET_VOID_VAL || op == VEX_OP_TRAP_VAL) {
                continue;
            }
            if (op == VEX_OP_BR_IF_FALSE_VAL || op == VEX_OP_RET_VAL || op == VEX_OP_ARG_VAL ||
                op == VEX_OP_DECONSTRUCT_VAL || op == VEX_OP_SET_MODVAR_VAL ||
                op == VEX_OP_MOV_VAL || op == VEX_OP_NEG_VAL || op == VEX_OP_NOT_VAL ||
                op == VEX_OP_BNOT_VAL || op == VEX_OP_CAST_VAL || op == VEX_OP_BITCAST_VAL ||
                op == VEX_OP_SLICE_LEN_VAL || op == VEX_OP_RANGE_START_VAL ||
                op == VEX_OP_RANGE_END_VAL || op == VEX_OP_GET_FIELD_VAL ||
                op == VEX_OP_SECURE_READ_VAL ||
                op == VEX_OP_SECURE_WIPE_VAL || op == VEX_OP_GPU_FROM_DISCRETE_VAL) {
                if ((*ins).a < regCount) {
                    uses[(*ins).a] = uses[(*ins).a] + 1u;
                }
            } else if (op == VEX_OP_SECURE_WRITE_VAL) {
                if ((*ins).dst < regCount) {
                    uses[(*ins).dst] = uses[(*ins).dst] + 1u;
                }
                if ((*ins).a < regCount) {
                    uses[(*ins).a] = uses[(*ins).a] + 1u;
                }
            } else if (op == VEX_OP_SET_FIELD_VAL) {
                if ((*ins).dst < regCount) {
                    uses[(*ins).dst] = uses[(*ins).dst] + 1u;
                }
                if ((*ins).b < regCount) {
                    uses[(*ins).b] = uses[(*ins).b] + 1u;
                }
            } else if (op == VEX_OP_INDEX_SET_VAL) {
                if ((*ins).dst < regCount) {
                    uses[(*ins).dst] = uses[(*ins).dst] + 1u;
                }
                if ((*ins).a < regCount) {
                    uses[(*ins).a] = uses[(*ins).a] + 1u;
                }
                if ((*ins).b < regCount) {
                    uses[(*ins).b] = uses[(*ins).b] + 1u;
                }
            } else if (op == VEX_OP_ALLOC_SLICE_VAL) {
                if ((*ins).b < regCount) {
                    uses[(*ins).b] = uses[(*ins).b] + 1u;
                }
            } else if (op == VEX_OP_SLICE_SUB_VAL || op == VEX_OP_BIT_WINDOW_VAL) {
                if ((*ins).a < regCount) {
                    uses[(*ins).a] = uses[(*ins).a] + 1u;
                }
                if ((*ins).b < regCount) {
                    uses[(*ins).b] = uses[(*ins).b] + 1u;
                }
                if ((*ins).c < regCount) {
                    uses[(*ins).c] = uses[(*ins).c] + 1u;
                }
            } else if (op == VEX_OP_CALL_INDIRECT_VAL) {
                if ((*ins).a < regCount) {
                    uses[(*ins).a] = uses[(*ins).a] + 1u;
                }
            } else if (op != VEX_OP_CONST_I64_VAL && op != VEX_OP_CONST_F64_VAL &&
                       op != VEX_OP_CONST_STR_VAL && op != VEX_OP_CONST_BOOL_VAL &&
                       op != VEX_OP_CONST_NULL_VAL && op != VEX_OP_CONST_FN_VAL && op != VEX_OP_ALLOC_OBJ_VAL &&
                       op != VEX_OP_GET_MODVAR_VAL && op != VEX_OP_SECURE_ALLOC_VAL &&
                       op != VEX_OP_CALL_LOCAL_VAL && op != VEX_OP_CALL_CLASS_VAL &&
                       op != VEX_OP_CALL_BUILTIN_VAL && op != VEX_OP_CALL_CAP_VAL &&
                       op != VEX_OP_CALL_EXTERN_VAL) {
                if ((*ins).a < regCount) {
                    uses[(*ins).a] = uses[(*ins).a] + 1u;
                }
                if ((*ins).b < regCount) {
                    uses[(*ins).b] = uses[(*ins).b] + 1u;
                }
            }
        }

        bool changed = false;
        for (u32 pc = 0u; pc < n; pc++) {
            if (instrs[pc].op != VEX_OP_MOV_VAL) {
                continue;
            }
            u32 p1 = vex_jit_next_non_nop(instrs, n, pc + 1u);
            u32 p2 = vex_jit_next_non_nop(instrs, n, p1 + 1u);
            u32 p3 = vex_jit_next_non_nop(instrs, n, p2 + 1u);
            u32 p4 = vex_jit_next_non_nop(instrs, n, p3 + 1u);
            u32 p5 = vex_jit_next_non_nop(instrs, n, p4 + 1u);
            if (p5 >= n) {
                continue;
            }
            u16 rRes = instrs[pc].dst;
            u16 rB = instrs[pc].a;
            if (rRes >= regCount || uses[rRes] != 1u) {
                continue;
            }
            if (instrs[p1].op != VEX_OP_JMP_VAL ||
                instrs[p2].op != VEX_OP_LABEL_VAL ||
                instrs[p3].op != VEX_OP_CONST_BOOL_VAL ||
                instrs[p4].op != VEX_OP_LABEL_VAL ||
                instrs[p5].op != VEX_OP_BR_IF_FALSE_VAL) {
                continue;
            }
            u16 lJoin = instrs[p1].dst;
            u16 lFalse = instrs[p2].dst;
            u16 lExit = instrs[p5].dst;
            if (instrs[p4].dst != lJoin || instrs[p3].dst != rRes) {
                continue;
            }
            if (instrs[p3].a != 0u || instrs[p3].imm != 0u) {
                continue;
            }
            if (instrs[p5].a != rRes) {
                continue;
            }
            if (lJoin >= labelCount || lFalse >= labelCount || lblRefs[lJoin] != 1u) {
                continue;
            }
            for (u32 q = 0u; q < n; q++) {
                if ((instrs[q].op == VEX_OP_BR_IF_FALSE_VAL || instrs[q].op == VEX_OP_JMP_VAL) &&
                    instrs[q].dst == lFalse) {
                    instrs[q].dst = lExit;
                }
            }
            instrs[pc].op = VEX_OP_BR_IF_FALSE_VAL;
            instrs[pc].dst = lExit;
            instrs[pc].a = rB;
            instrs[pc].b = 0u;
            instrs[p1].op = VEX_OP_NOP_VAL;
            instrs[p3].op = VEX_OP_NOP_VAL;
            instrs[p5].op = VEX_OP_NOP_VAL;
            changed = true;
        }
        if (!changed) {
            break;
        }
    }

    memset(uses, 0, (bytes) regCount * sizeof(u32));
    memset(defs, 0, (bytes) regCount * sizeof(u32));
    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &instrs[pc];
        u8 op = (*ins).op;
        if (vex_jit_is_def_op(op) && (*ins).dst < regCount) {
            defs[(*ins).dst] = defs[(*ins).dst] + 1u;
        }
        if (op == VEX_OP_NOP_VAL || op == VEX_OP_LABEL_VAL || op == VEX_OP_JMP_VAL ||
            op == VEX_OP_RET_VOID_VAL || op == VEX_OP_TRAP_VAL) {
            continue;
        }
        if (op == VEX_OP_BR_IF_FALSE_VAL || op == VEX_OP_RET_VAL || op == VEX_OP_ARG_VAL ||
            op == VEX_OP_DECONSTRUCT_VAL || op == VEX_OP_SET_MODVAR_VAL ||
            op == VEX_OP_MOV_VAL || op == VEX_OP_NEG_VAL || op == VEX_OP_NOT_VAL ||
            op == VEX_OP_BNOT_VAL || op == VEX_OP_CAST_VAL || op == VEX_OP_BITCAST_VAL ||
            op == VEX_OP_SLICE_LEN_VAL || op == VEX_OP_RANGE_START_VAL ||
            op == VEX_OP_RANGE_END_VAL || op == VEX_OP_GET_FIELD_VAL ||
            op == VEX_OP_SECURE_READ_VAL ||
            op == VEX_OP_SECURE_WIPE_VAL || op == VEX_OP_GPU_FROM_DISCRETE_VAL) {
            if ((*ins).a < regCount) {
                uses[(*ins).a] = uses[(*ins).a] + 1u;
            }
        } else if (op == VEX_OP_SECURE_WRITE_VAL) {
            if ((*ins).dst < regCount) {
                uses[(*ins).dst] = uses[(*ins).dst] + 1u;
            }
            if ((*ins).a < regCount) {
                uses[(*ins).a] = uses[(*ins).a] + 1u;
            }
        } else if (op == VEX_OP_SET_FIELD_VAL) {
            if ((*ins).dst < regCount) {
                uses[(*ins).dst] = uses[(*ins).dst] + 1u;
            }
            if ((*ins).b < regCount) {
                uses[(*ins).b] = uses[(*ins).b] + 1u;
            }
        } else if (op == VEX_OP_INDEX_SET_VAL) {
            if ((*ins).dst < regCount) {
                uses[(*ins).dst] = uses[(*ins).dst] + 1u;
            }
            if ((*ins).a < regCount) {
                uses[(*ins).a] = uses[(*ins).a] + 1u;
            }
            if ((*ins).b < regCount) {
                uses[(*ins).b] = uses[(*ins).b] + 1u;
            }
        } else if (op == VEX_OP_ALLOC_SLICE_VAL) {
            if ((*ins).b < regCount) {
                uses[(*ins).b] = uses[(*ins).b] + 1u;
            }
        } else if (op == VEX_OP_SLICE_SUB_VAL || op == VEX_OP_BIT_WINDOW_VAL) {
            if ((*ins).a < regCount) {
                uses[(*ins).a] = uses[(*ins).a] + 1u;
            }
            if ((*ins).b < regCount) {
                uses[(*ins).b] = uses[(*ins).b] + 1u;
            }
            if ((*ins).c < regCount) {
                uses[(*ins).c] = uses[(*ins).c] + 1u;
            }
        } else if (op == VEX_OP_CALL_INDIRECT_VAL) {
            if ((*ins).a < regCount) {
                uses[(*ins).a] = uses[(*ins).a] + 1u;
            }
        } else if (op != VEX_OP_CONST_I64_VAL && op != VEX_OP_CONST_F64_VAL &&
                   op != VEX_OP_CONST_STR_VAL && op != VEX_OP_CONST_BOOL_VAL &&
                   op != VEX_OP_CONST_NULL_VAL && op != VEX_OP_CONST_FN_VAL && op != VEX_OP_ALLOC_OBJ_VAL &&
                   op != VEX_OP_GET_MODVAR_VAL && op != VEX_OP_SECURE_ALLOC_VAL &&
                   op != VEX_OP_CALL_LOCAL_VAL && op != VEX_OP_CALL_CLASS_VAL &&
                   op != VEX_OP_CALL_BUILTIN_VAL && op != VEX_OP_CALL_CAP_VAL &&
                   op != VEX_OP_CALL_EXTERN_VAL) {
            if ((*ins).a < regCount) {
                uses[(*ins).a] = uses[(*ins).a] + 1u;
            }
            if ((*ins).b < regCount) {
                uses[(*ins).b] = uses[(*ins).b] + 1u;
            }
        }
    }

    for (u32 pc = 0u; pc + 1u < n; pc++) {
        u8 op = instrs[pc].op;
        if ((vex_jit_is_pure_val_op(op) || op == VEX_OP_CONST_I64_VAL || op == VEX_OP_CONST_BOOL_VAL) &&
            instrs[pc + 1u].op == VEX_OP_MOV_VAL) {
            u16 tmp = instrs[pc].dst;
            u16 dst = instrs[pc + 1u].dst;
            if (tmp < regCount && dst < regCount &&
                instrs[pc + 1u].a == tmp &&
                defs[tmp] == 1u && uses[tmp] == 1u &&
                kinds[tmp] == kinds[dst] &&
                vex_jit_is_gpr_scalar(kinds[tmp])) {
                instrs[pc].dst = dst;
                instrs[pc + 1u].op = VEX_OP_NOP_VAL;
                continue;
            }
        }
        if (op == VEX_OP_MOV_VAL) {
            u16 tmp = instrs[pc].dst;
            u16 src = instrs[pc].a;
            if (tmp < regCount && src < regCount &&
                tmp != src && defs[tmp] == 1u && uses[tmp] == 1u &&
                kinds[tmp] == kinds[src] && vex_jit_is_gpr_scalar(kinds[tmp])) {
                for (u32 q = pc + 1u; q < n; q++) {
                    u8 qop = instrs[q].op;
                    if (qop == VEX_OP_LABEL_VAL || qop == VEX_OP_JMP_VAL || qop == VEX_OP_BR_IF_FALSE_VAL) {
                        break;
                    }
                    if (vex_jit_is_def_op(qop) && instrs[q].dst == src) {
                        if (instrs[q].a == tmp && (qop == VEX_OP_ADD_VAL || qop == VEX_OP_SUB_VAL)) {
                            instrs[q].a = src;
                            instrs[pc].op = VEX_OP_NOP_VAL;
                        }
                        break;
                    }
                    if (qop == VEX_OP_ADD_VAL || qop == VEX_OP_SUB_VAL || qop == VEX_OP_MUL_VAL ||
                        qop == VEX_OP_BAND_VAL || qop == VEX_OP_BOR_VAL || qop == VEX_OP_BXOR_VAL ||
                        qop == VEX_OP_SHL_VAL || qop == VEX_OP_SHR_VAL ||
                        vex_jit_is_cmp_op(qop)) {
                        bool hit = false;
                        if (instrs[q].a == tmp) {
                            instrs[q].a = src;
                            hit = true;
                        }
                        if (instrs[q].b == tmp) {
                            instrs[q].b = src;
                            hit = true;
                        }
                        if (hit) {
                            instrs[pc].op = VEX_OP_NOP_VAL;
                            break;
                        }
                    }
                }
            }
        }
    }

    for (u32 csePass = 0u; csePass < 1u; csePass++) {
        typedef struct VexCseEnt {
            u8   op;
            u16  src;
            u64  imm;
            u16  dst;
            bool valid;
        } VexCseEnt;
        VexCseEnt cse[16];
        u16 *constRegMap = (u16 *) calloc(regCount, sizeof(u16));
        u64 *constImmVal = (u64 *) calloc(regCount, sizeof(u64));
        bool *hasConstImm = (bool *) calloc(regCount, sizeof(bool));
        if (constRegMap && constImmVal && hasConstImm) {
            memset(cse, 0, sizeof(cse));
            for (u32 pc = 0u; pc < n; pc++) {
                const VexVmInstr *ins = &instrs[pc];
                if ((*ins).op == VEX_OP_CONST_I64_VAL && (*ins).dst < regCount && defs[(*ins).dst] == 1u) {
                    hasConstImm[(*ins).dst] = true;
                    constImmVal[(*ins).dst] = (*ins).imm;
                }
            }
            for (u32 pc = 0u; pc < n; pc++) {
                VexVmInstr *ins = &instrs[pc];
                u8 op = (*ins).op;
                if (op == VEX_OP_NOP_VAL) {
                    continue;
                }
                if (op == VEX_OP_LABEL_VAL || op == VEX_OP_JMP_VAL || op == VEX_OP_BR_IF_FALSE_VAL ||
                    op == VEX_OP_CALL_LOCAL_VAL || op == VEX_OP_CALL_CLASS_VAL ||
                    op == VEX_OP_CALL_BUILTIN_VAL || op == VEX_OP_CALL_CAP_VAL ||
                    op == VEX_OP_CALL_EXTERN_VAL || op == VEX_OP_CALL_INDIRECT_VAL) {
                    vex_jit_remap_src(ins, regCount, constRegMap);
                    memset(cse, 0, sizeof(cse));
                    continue;
                }
                vex_jit_remap_src(ins, regCount, constRegMap);
                if ((op == VEX_OP_ADD_VAL || op == VEX_OP_SUB_VAL) &&
                    (*ins).dst < regCount && (*ins).a < regCount && (*ins).b < regCount &&
                    (*ins).dst != (*ins).a && hasConstImm[(*ins).b]) {
                    u16 s = (*ins).a;
                    u64 iv = constImmVal[(*ins).b];
                    u16 d = (*ins).dst;
                    bool matched = false;
                    for (u32 ci = 0u; ci < 16u; ci++) {
                        if (cse[ci].valid && cse[ci].op == op && cse[ci].src == s && cse[ci].imm == iv) {
                            if (defs[d] == 1u && defs[cse[ci].dst] == 1u && kinds[d] == kinds[cse[ci].dst]) {
                                constRegMap[d] = cse[ci].dst + 1u;
                                (*ins).op = VEX_OP_NOP_VAL;
                                matched = true;
                            }
                            break;
                        }
                    }
                    if (!matched && defs[d] == 1u) {
                        for (u32 ci = 0u; ci < 16u; ci++) {
                            if (!cse[ci].valid) {
                                cse[ci].valid = true;
                                cse[ci].op = op;
                                cse[ci].src = s;
                                cse[ci].imm = iv;
                                cse[ci].dst = d;
                                break;
                            }
                        }
                    }
                    continue;
                }
                if (vex_jit_is_def_op(op) && (*ins).dst < regCount) {
                    u16 wd = (*ins).dst;
                    for (u32 ci = 0u; ci < 16u; ci++) {
                        if (cse[ci].valid && (cse[ci].src == wd || cse[ci].dst == wd)) {
                            cse[ci].valid = false;
                        }
                    }
                }
            }
            for (u32 pc = 0u; pc < n; pc++) {
                if (instrs[pc].op != VEX_OP_NOP_VAL) {
                    vex_jit_remap_src(&instrs[pc], regCount, constRegMap);
                }
            }
        }
        free(constRegMap);
        free(constImmVal);
        free(hasConstImm);
    }

    vex_jit_rebuild_label_pcs(instrs, n, labelPcs, labelCount);
    free(uses);
    free(defs);
    free(lblRefs);
}

/**
 * Marks non-escaping fixed-size ALLOC_SLICE registers for stack allocation.
 */
fn vex_jit_analyze_stack_slices_raw(const VexVmUnit *unit, const VexVmMethod *m,
                                    u16 rc, const u32 *defCount, const bool *isConst,
                                    const u64 *constVal, bool *outStackSlice,
                                    u32 *outStackSliceBytes)
{
    u32 n = (*m).instrCount;
    if (((*m).flags & VEX_CFN_SCRUB_FRAME) != 0u || rc == 0u ||
        !defCount || !isConst || !constVal || !outStackSlice || !outStackSliceBytes) {
        return;
    }
    u32 totalStackBudget = 0u;
    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        if ((*ins).op != VEX_OP_ALLOC_SLICE_VAL) {
            continue;
        }
        u16 dst = (*ins).dst;
        u16 lenReg = (*ins).b;
        if (dst >= rc || lenReg >= rc || dst < (*m).paramCount) {
            continue;
        }
        if (defCount[dst] != 1u || !isConst[lenReg]) {
            continue;
        }
        i64 slen = (i64) constVal[lenReg];
        if (slen <= 0 || slen > 4096) {
            continue;
        }
        bytes esz = vex_vm_elem_size_for_reg(unit, m, dst, (*ins).c);
        if (esz == 0u || esz > 64u) {
            continue;
        }
        u64 rawBytes = (u64) slen * (u64) esz;
        if (rawBytes == 0u || rawBytes > 4096u) {
            continue;
        }
        u32 aligned = (u32) ((rawBytes + 31u) & ~31u);
        if (totalStackBudget + aligned > 8192u) {
            continue;
        }
        bool escapes = false;
        for (u32 k = 0u; k < n && !escapes; k++) {
            const VexVmInstr *u = &(*m).instrs[k];
            u8 uop = (*u).op;
            if (k == pc) {
                continue;
            }
            if (uop == VEX_OP_SLICE_LEN_VAL && (*u).a == dst) {
                continue;
            }
            if (uop == VEX_OP_INDEX_GET_VAL && (*u).a == dst && (*u).b != dst && (*u).dst != dst) {
                continue;
            }
            if (uop == VEX_OP_INDEX_SET_VAL && (*u).dst == dst && (*u).b != dst && (*u).c != dst) {
                continue;
            }
            if (uop == VEX_OP_DECONSTRUCT_VAL && (*u).a == dst && (*u).b == VEX_DECON_SLICE) {
                continue;
            }
            if (uop == VEX_OP_NOP_VAL || uop == VEX_OP_LABEL_VAL || uop == VEX_OP_JMP_VAL ||
                uop == VEX_OP_RET_VOID_VAL || uop == VEX_OP_TRAP_VAL) {
                continue;
            }
            if ((*u).dst == dst || (*u).a == dst || (*u).b == dst || (*u).c == dst) {
                escapes = true;
            }
        }
        if (!escapes) {
            outStackSlice[dst] = true;
            outStackSliceBytes[dst] = aligned;
            totalStackBudget = totalStackBudget + aligned;
        }
    }
}

static fn vex_jit_analyze_stack_slices(VexJitMethodState *st)
{
    vex_jit_analyze_stack_slices_raw((*st).unit, (*st).method, (*st).regCount,
                                     (*st).defCount, (*st).isConst, (*st).constVal,
                                     (*st).stackSlice, (*st).stackSliceBytes);
}

static u32 vex_jit_next_active_pc(const VexVmMethod *m, const VexJitMethodState *st, u32 pc);

static fn vex_jit_analyze_method(VexJitMethodState *st)
{
    const VexVmUnit *unit = (*st).unit;
    const VexVmMethod *m = (*st).method;
    u16 rc = (*m).regCount;
    u32 n = (*m).instrCount;

    (*st).regCount = rc;
    (*st).kinds = rc > 0u ? (u8 *) calloc(rc, sizeof(u8)) : nullptr;
    (*st).defCount = rc > 0u ? (u32 *) calloc(rc, sizeof(u32)) : nullptr;
    (*st).isConst = rc > 0u ? (bool *) calloc(rc, sizeof(bool)) : nullptr;
    (*st).constVal = rc > 0u ? (u64 *) calloc(rc, sizeof(u64)) : nullptr;
    (*st).isDeadConst = rc > 0u ? (bool *) calloc(rc, sizeof(bool)) : nullptr;
    (*st).vregToSvLo = rc > 0u ? (u32 *) malloc((bytes) rc * sizeof(u32)) : nullptr;
    (*st).vregToSvHi = rc > 0u ? (u32 *) malloc((bytes) rc * sizeof(u32)) : nullptr;
    (*st).vregWideOff = rc > 0u ? (u32 *) calloc(rc, sizeof(u32)) : nullptr;
    (*st).stackSlice = rc > 0u ? (bool *) calloc(rc, sizeof(bool)) : nullptr;
    (*st).stackSliceOff = rc > 0u ? (u32 *) calloc(rc, sizeof(u32)) : nullptr;
    (*st).stackSliceBytes = rc > 0u ? (u32 *) calloc(rc, sizeof(u32)) : nullptr;
    (*st).labelRefs = (u32 *) calloc((*m).labelCount + 2u, sizeof(u32));
    (*st).labelOffs = (u32 *) calloc((*m).labelCount + 2u, sizeof(u32));
    (*st).epilogueLabel = (*m).labelCount;

    for (u16 r = 0u; r < rc; r++) {
        (*st).vregToSvLo[r] = 0xFFFFFFFFu;
        (*st).vregToSvHi[r] = 0xFFFFFFFFu;
        bool isSl = (*m).regTypes && ((*m).regTypes[r].flags & VEX_CREG_SLICE) != 0u;
        const char * tn = (*m).regTypes ? vex_jit_name_str(unit, (*m).regTypes[r].typeIdx) : "i64";
        if ((*m).regTypes && (((*m).regTypes[r].flags & VEX_CREG_SECURE) != 0u ||
                              ((*m).regTypes[r].flags & VEX_CREG_TRANSIENT) != 0u)) {
            (*st).kinds[r] = (u8) VEX_JK_SECURE;
        } else {
            (*st).kinds[r] = vex_jit_type_kind(tn, isSl);
        }
    }

    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        if (op == VEX_OP_INDEX_GET_VAL && (*ins).a < rc && (*ins).dst < rc) {
            bool isSl = (*m).regTypes && ((*m).regTypes[(*ins).a].flags & VEX_CREG_SLICE) != 0u;
            const char * tn = (*m).regTypes ? vex_jit_name_str(unit, (*m).regTypes[(*ins).a].typeIdx) : "";
            if (!isSl && (vex_cstr_eq(tn, "string") || vex_cstr_eq(tn, "str"))) {
                (*st).kinds[(*ins).dst] = (u8) VEX_JK_UINT;
            }
        } else if (op == VEX_OP_SLICE_LEN_VAL && (*ins).dst < rc) {
            (*st).kinds[(*ins).dst] = (u8) VEX_JK_UINT;
        } else if ((vex_jit_is_cmp_op(op) || op == VEX_OP_AND_VAL || op == VEX_OP_OR_VAL ||
                    op == VEX_OP_NOT_VAL || op == VEX_OP_CONST_BOOL_VAL) && (*ins).dst < rc) {
            (*st).kinds[(*ins).dst] = (u8) VEX_JK_UINT;
        } else if (op == VEX_OP_CONST_STR_VAL && (*ins).dst < rc) {
            (*st).kinds[(*ins).dst] = (u8) VEX_JK_STR;
        } else if (op == VEX_OP_CONST_F64_VAL && (*ins).dst < rc) {
            (*st).kinds[(*ins).dst] = (u8) VEX_JK_F64;
        } else if (op == VEX_OP_SECURE_ALLOC_VAL && (*ins).dst < rc) {
            (*st).kinds[(*ins).dst] = (u8) VEX_JK_SECURE;
        } else if (op == VEX_OP_ALLOC_OBJ_VAL && (*ins).dst < rc) {
            (*st).kinds[(*ins).dst] = (u8) VEX_JK_HANDLE;
        } else if (op == VEX_OP_ALLOC_SLICE_VAL && (*ins).dst < rc) {
            (*st).kinds[(*ins).dst] = (u8) VEX_JK_SLICE;
        } else if (op == VEX_OP_RANGE_MAKE_VAL && (*ins).dst < rc) {
            (*st).kinds[(*ins).dst] = (u8) VEX_JK_SLICE;
        } else if ((op == VEX_OP_RANGE_START_VAL || op == VEX_OP_RANGE_END_VAL) && (*ins).dst < rc) {
            (*st).kinds[(*ins).dst] = (u8) VEX_JK_INT;
        } else if (op == VEX_OP_BIT_WINDOW_VAL && (*ins).dst < rc) {
            (*st).kinds[(*ins).dst] = (u8) VEX_JK_UINT;
        } else if (op == VEX_OP_GPU_FROM_DISCRETE_VAL && (*ins).dst < rc) {
            (*st).kinds[(*ins).dst] = (u8) VEX_JK_HANDLE;
        }
        if ((op == VEX_OP_JMP_VAL || op == VEX_OP_BR_IF_FALSE_VAL) && (*ins).dst < (*m).labelCount) {
            (*st).labelRefs[(*ins).dst] = (*st).labelRefs[(*ins).dst] + 1u;
        }
        if (op == VEX_OP_CALL_BUILTIN_VAL || op == VEX_OP_CALL_CAP_VAL ||
            op == VEX_OP_CALL_EXTERN_VAL || op == VEX_OP_CALL_LOCAL_VAL ||
            op == VEX_OP_CALL_CLASS_VAL || op == VEX_OP_CALL_INDIRECT_VAL) {
            (*st).hasAnyCall = true;
            if (op == VEX_OP_CALL_BUILTIN_VAL || op == VEX_OP_CALL_CAP_VAL ||
                op == VEX_OP_CALL_EXTERN_VAL || op == VEX_OP_CALL_INDIRECT_VAL) {
                (*st).hasBuiltinOrCap = true;
            }
        }
    }

    for (u16 p = 0u; p < (*m).paramCount && p < rc; p++) {
        (*st).defCount[p] = (*st).defCount[p] + 1u;
    }
    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        if (op != VEX_OP_NOP_VAL && op != VEX_OP_LABEL_VAL && op != VEX_OP_JMP_VAL &&
            op != VEX_OP_BR_IF_FALSE_VAL && op != VEX_OP_RET_VAL && op != VEX_OP_RET_VOID_VAL &&
            op != VEX_OP_TRAP_VAL && op != VEX_OP_ARG_VAL && op != VEX_OP_DECONSTRUCT_VAL &&
            op != VEX_OP_INDEX_SET_VAL && op != VEX_OP_SET_FIELD_VAL &&
            op != VEX_OP_SET_MODVAR_VAL && op != VEX_OP_SECURE_WRITE_VAL &&
            op != VEX_OP_SECURE_WIPE_VAL) {
            if ((*ins).dst < rc) {
                (*st).defCount[(*ins).dst] = (*st).defCount[(*ins).dst] + 1u;
            }
        }
    }

    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        if ((*ins).dst >= rc || (*st).defCount[(*ins).dst] != 1u) {
            continue;
        }
        if (op == VEX_OP_CONST_I64_VAL && vex_jit_is_gpr_scalar((*st).kinds[(*ins).dst])) {
            (*st).isConst[(*ins).dst] = true;
            (*st).constVal[(*ins).dst] = (*ins).imm;
        } else if (op == VEX_OP_CONST_BOOL_VAL) {
            (*st).isConst[(*ins).dst] = true;
            (*st).constVal[(*ins).dst] = ((*ins).a != 0u || (*ins).imm != 0u) ? 1u : 0u;
        } else if (op == VEX_OP_CAST_VAL && (*ins).a < rc && (*st).isConst[(*ins).a] &&
                   vex_jit_is_gpr_scalar((*st).kinds[(*ins).dst]) &&
                   vex_jit_is_gpr_scalar((*st).kinds[(*ins).a])) {
            const char * dt = (*m).regTypes ? vex_jit_name_str(unit, (*m).regTypes[(*ins).dst].typeIdx) : "i64";
            const char * srcT = (*m).regTypes ? vex_jit_name_str(unit, (*m).regTypes[(*ins).a].typeIdx) : "i64";
            if (!vex_cstr_eq(dt, "fix64") && !vex_cstr_eq(srcT, "fix64")) {
                bool srcU = ((*st).kinds[(*ins).a] == (u8) VEX_JK_UINT);
                (*st).isConst[(*ins).dst] = true;
                (*st).constVal[(*ins).dst] = vex_jit_cast_const_int((*st).constVal[(*ins).a], dt, srcU);
            }
        }
    }

    vex_jit_analyze_stack_slices(st);

    u32 maxSvs = (u32) rc * 2u + 4u;
    (*st).svs = (VexJitSv *) calloc(maxSvs, sizeof(VexJitSv));
    (*st).svCount = 0u;

    for (u16 r = 0u; r < rc; r++) {
        if ((*st).isConst[r]) {
            (*st).isDeadConst[r] = true;
            continue;
        }
        u8 k = (*st).kinds[r];
        if (k == (u8) VEX_JK_WIDE) {
            continue;
        }
        u32 lo = (*st).svCount;
        (*st).svCount = (*st).svCount + 1u;
        (*st).svs[lo].vreg = r;
        (*st).svs[lo].part = 0u;
        (*st).svs[lo].isFp = (k == (u8) VEX_JK_F64) ? 1u : 0u;
        (*st).svs[lo].startPc = n + 1u;
        (*st).svs[lo].endPc = 0u;
        (*st).svs[lo].physReg = -1;
        (*st).vregToSvLo[r] = lo;

        if (vex_jit_is_pair_kind(k)) {
            u32 hi = (*st).svCount;
            (*st).svCount = (*st).svCount + 1u;
            (*st).svs[hi].vreg = r;
            (*st).svs[hi].part = 1u;
            (*st).svs[hi].isFp = 0u;
            (*st).svs[hi].startPc = n + 1u;
            (*st).svs[hi].endPc = 0u;
            (*st).svs[hi].physReg = -1;
            (*st).vregToSvHi[r] = hi;
        }
    }

    u32 *loopDepth = (u32 *) calloc(n + 1u, sizeof(u32));
    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        if (((*ins).op == VEX_OP_JMP_VAL || (*ins).op == VEX_OP_BR_IF_FALSE_VAL) &&
            (*ins).dst < (*m).labelCount) {
            u32 target = (*m).labelPcs[(*ins).dst];
            if (target < pc) {
                for (u32 k = target; k <= pc; k++) {
                    loopDepth[k] = loopDepth[k] + 1u;
                }
            }
        }
    }

    for (u16 p = 0u; p < (*m).paramCount && p < rc; p++) {
        vex_jit_touch_vreg(st, p, 0u, 4u);
    }

    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        u32 d = loopDepth[pc] > 4u ? 4u : loopDepth[pc];
        u64 w = 1ULL << (d * 2u);
        if (op == VEX_OP_NOP_VAL || op == VEX_OP_LABEL_VAL || op == VEX_OP_JMP_VAL ||
            op == VEX_OP_RET_VOID_VAL || op == VEX_OP_TRAP_VAL) {
            continue;
        }
        if (op == VEX_OP_BR_IF_FALSE_VAL || op == VEX_OP_RET_VAL || op == VEX_OP_ARG_VAL ||
            op == VEX_OP_DECONSTRUCT_VAL || op == VEX_OP_SECURE_WIPE_VAL) {
            vex_jit_touch_vreg(st, (*ins).a, pc, w);
        } else if (op == VEX_OP_CONST_I64_VAL || op == VEX_OP_CONST_F64_VAL ||
                   op == VEX_OP_CONST_STR_VAL || op == VEX_OP_CONST_BOOL_VAL ||
                   op == VEX_OP_CONST_NULL_VAL || op == VEX_OP_CONST_FN_VAL || op == VEX_OP_ALLOC_OBJ_VAL ||
                   op == VEX_OP_GET_MODVAR_VAL || op == VEX_OP_SECURE_ALLOC_VAL) {
            vex_jit_touch_vreg(st, (*ins).dst, pc, w);
        } else if (op == VEX_OP_SET_MODVAR_VAL) {
            vex_jit_touch_vreg(st, (*ins).a, pc, w);
        } else if (op == VEX_OP_MOV_VAL || op == VEX_OP_NEG_VAL || op == VEX_OP_NOT_VAL ||
                   op == VEX_OP_BNOT_VAL || op == VEX_OP_CAST_VAL || op == VEX_OP_BITCAST_VAL ||
                   op == VEX_OP_SLICE_LEN_VAL || op == VEX_OP_RANGE_START_VAL ||
                   op == VEX_OP_RANGE_END_VAL || op == VEX_OP_GET_FIELD_VAL ||
                   op == VEX_OP_SECURE_READ_VAL || op == VEX_OP_GPU_FROM_DISCRETE_VAL) {
            vex_jit_touch_vreg(st, (*ins).dst, pc, w);
            vex_jit_touch_vreg(st, (*ins).a, pc, w);
        } else if (op == VEX_OP_SECURE_WRITE_VAL) {
            vex_jit_touch_vreg(st, (*ins).dst, pc, w);
            vex_jit_touch_vreg(st, (*ins).a, pc, w);
        } else if (op == VEX_OP_SET_FIELD_VAL) {
            vex_jit_touch_vreg(st, (*ins).dst, pc, w);
            vex_jit_touch_vreg(st, (*ins).b, pc, w);
        } else if (op == VEX_OP_INDEX_SET_VAL) {
            vex_jit_touch_vreg(st, (*ins).dst, pc, w);
            vex_jit_touch_vreg(st, (*ins).a, pc, w);
            vex_jit_touch_vreg(st, (*ins).b, pc, w);
        } else if (op == VEX_OP_ALLOC_SLICE_VAL) {
            vex_jit_touch_vreg(st, (*ins).dst, pc, w);
            vex_jit_touch_vreg(st, (*ins).b, pc, w);
        } else if (op == VEX_OP_SLICE_SUB_VAL || op == VEX_OP_BIT_WINDOW_VAL) {
            vex_jit_touch_vreg(st, (*ins).dst, pc, w);
            vex_jit_touch_vreg(st, (*ins).a, pc, w);
            vex_jit_touch_vreg(st, (*ins).b, pc, w);
            vex_jit_touch_vreg(st, (*ins).c, pc, w);
        } else if (op == VEX_OP_CALL_INDIRECT_VAL) {
            vex_jit_touch_vreg(st, (*ins).dst, pc, w);
            vex_jit_touch_vreg(st, (*ins).a, pc, w);
        } else if (op == VEX_OP_CALL_LOCAL_VAL || op == VEX_OP_CALL_CLASS_VAL ||
                   op == VEX_OP_CALL_BUILTIN_VAL || op == VEX_OP_CALL_CAP_VAL ||
                   op == VEX_OP_CALL_EXTERN_VAL) {
            vex_jit_touch_vreg(st, (*ins).dst, pc, w);
        } else {
            vex_jit_touch_vreg(st, (*ins).dst, pc, w);
            vex_jit_touch_vreg(st, (*ins).a, pc, w);
            vex_jit_touch_vreg(st, (*ins).b, pc, w);
        }
    }

    bool changed = true;
    u32 iters = 0u;
    while (changed && iters < 8u) {
        changed = false;
        iters = iters + 1u;
        for (u32 pc = 0u; pc < n; pc++) {
            const VexVmInstr *ins = &(*m).instrs[pc];
            if (((*ins).op == VEX_OP_JMP_VAL || (*ins).op == VEX_OP_BR_IF_FALSE_VAL) &&
                (*ins).dst < (*m).labelCount) {
                u32 target = (*m).labelPcs[(*ins).dst];
                if (target < pc) {
                    for (u32 s = 0u; s < (*st).svCount; s++) {
                        if ((*st).svs[s].startPc <= target && (*st).svs[s].endPc >= target &&
                            (*st).svs[s].endPc < pc) {
                            (*st).svs[s].endPc = pc;
                            changed = true;
                        }
                    }
                }
            }
        }
    }

    (*st).carryPtrSv = 0xFFFFFFFFu;
    (*st).carryBytePtrSv = 0xFFFFFFFFu;
    (*st).carryAboveGetPc = 0xFFFFFFFFu;
    (*st).carryIdxAddPc = 0xFFFFFFFFu;
    (*st).carryByteGetPc = 0xFFFFFFFFu;
    (*st).carryIncPc = 0xFFFFFFFFu;
    for (u32 jmpPc = 0u; jmpPc < n && !(*st).hasCarryLoop; jmpPc++) {
        const VexVmInstr *jins = &(*m).instrs[jmpPc];
        if ((*jins).op != VEX_OP_JMP_VAL || (*jins).dst >= (*m).labelCount) {
            continue;
        }
        u32 hdrLbl = (*jins).dst;
        if ((*st).labelRefs[hdrLbl] != 1u) {
            continue;
        }
        u32 hdrPc = (*m).labelPcs[hdrLbl];
        if (hdrPc >= jmpPc) {
            continue;
        }
        u32 cmpPc = vex_jit_next_active_pc(m, st, hdrPc);
        u32 brPc = cmpPc < jmpPc ? vex_jit_next_active_pc(m, st, cmpPc) : n;
        if (brPc >= jmpPc ||
            (*m).instrs[cmpPc].op != VEX_OP_CMP_LT_VAL ||
            (*m).instrs[brPc].op != VEX_OP_BR_IF_FALSE_VAL ||
            (*m).instrs[brPc].a != (*m).instrs[cmpPc].dst) {
            continue;
        }
        u16 cmpTmp = (*m).instrs[cmpPc].dst;
        u32 exitLbl = (*m).instrs[brPc].dst;
        u32 afterJmp = vex_jit_next_active_pc(m, st, jmpPc);
        if (cmpTmp >= rc || (*st).vregToSvLo[cmpTmp] == 0xFFFFFFFFu ||
            (*st).svs[(*st).vregToSvLo[cmpTmp]].endPc != brPc ||
            exitLbl >= (*m).labelCount || afterJmp >= n ||
            (*m).instrs[afterJmp].op != VEX_OP_LABEL_VAL ||
            (*m).instrs[afterJmp].dst != exitLbl) {
            continue;
        }
        u16 jReg = (*m).instrs[cmpPc].a;
        u16 limitReg = (*m).instrs[cmpPc].b;
        if (jReg >= rc || limitReg >= rc || !vex_jit_is_gpr_scalar((*st).kinds[jReg]) ||
            !vex_jit_is_gpr_scalar((*st).kinds[limitReg])) {
            continue;
        }
        u32 getPc = n;
        u32 setPc = n;
        u32 incPc = n;
        u16 arrReg = 0xFFFFu;
        u16 valReg = 0xFFFFu;
        bool ok = true;
        for (u32 k = brPc + 1u; k < jmpPc && ok; k++) {
            const VexVmInstr *uins = &(*m).instrs[k];
            u8 uop = (*uins).op;
            if (uop == VEX_OP_CALL_LOCAL_VAL || uop == VEX_OP_CALL_CLASS_VAL ||
                uop == VEX_OP_CALL_BUILTIN_VAL || uop == VEX_OP_CALL_CAP_VAL ||
                uop == VEX_OP_CALL_EXTERN_VAL || uop == VEX_OP_CALL_INDIRECT_VAL ||
                uop == VEX_OP_ARG_VAL) {
                ok = false;
                break;
            }
            if (uop == VEX_OP_INDEX_SET_VAL) {
                if (setPc != n || (*uins).dst >= rc || (*st).defCount[(*uins).dst] != 1u ||
                    ((*uins).flags & VEX_CIFLAG_PROVED_BOUNDS) == 0u ||
                    (*st).kinds[(*uins).dst] != (u8) VEX_JK_SLICE) {
                    ok = false;
                    break;
                }
                bytes esz = vex_vm_elem_size_for_reg(unit, m, (*uins).dst, (*uins).c);
                if (esz != 8u || (*uins).b >= rc || !vex_jit_is_gpr_scalar((*st).kinds[(*uins).b])) {
                    ok = false;
                    break;
                }
                arrReg = (*uins).dst;
                valReg = (*uins).b;
                setPc = k;
            } else if (uop == VEX_OP_ADD_VAL && (*uins).dst == jReg) {
                if (incPc != n || (*uins).a != jReg || (*uins).b >= rc ||
                    !(*st).isConst[(*uins).b] || (*st).constVal[(*uins).b] != 1u) {
                    ok = false;
                    break;
                }
                incPc = k;
            } else if (vex_jit_is_def_op(uop) && ((*uins).dst == jReg || (*uins).dst == limitReg)) {
                ok = false;
                break;
            }
        }
        if (!ok || setPc == n || incPc == n || incPc < setPc || arrReg >= rc) {
            continue;
        }
        u16 idxSetReg = (*m).instrs[setPc].a;
        bool idxIsJPlus1 = false;
        u32 idxAddPc = n;
        for (u32 k = brPc + 1u; k < setPc; k++) {
            const VexVmInstr *xins = &(*m).instrs[k];
            if ((*xins).op == VEX_OP_ADD_VAL && (*xins).dst == idxSetReg &&
                (*xins).a == jReg && (*xins).b < rc && (*st).isConst[(*xins).b] &&
                (*st).constVal[(*xins).b] == 1u) {
                idxIsJPlus1 = true;
                idxAddPc = k;
            } else if (vex_jit_is_def_op((*xins).op) && (*xins).dst == idxSetReg) {
                idxIsJPlus1 = false;
                idxAddPc = n;
            }
        }
        if (!idxIsJPlus1) {
            continue;
        }
        for (u32 k = brPc + 1u; k < jmpPc && ok; k++) {
            const VexVmInstr *uins = &(*m).instrs[k];
            if ((*uins).op == VEX_OP_INDEX_GET_VAL && (*uins).a == arrReg && (*uins).b == jReg) {
                if (k > setPc || getPc != n || ((*uins).flags & VEX_CIFLAG_PROVED_BOUNDS) == 0u ||
                    (*uins).dst >= rc || !vex_jit_is_gpr_scalar((*st).kinds[(*uins).dst])) {
                    ok = false;
                    break;
                }
                getPc = k;
            }
        }
        if (!ok || getPc == n) {
            continue;
        }
        u32 csv = (*st).svCount;
        (*st).svCount = (*st).svCount + 1u;
        (*st).svs[csv].vreg = 0xFFFFu;
        (*st).svs[csv].part = 0u;
        (*st).svs[csv].isFp = 0u;
        (*st).svs[csv].startPc = hdrPc > 0u ? hdrPc - 1u : 0u;
        (*st).svs[csv].endPc = jmpPc;
        (*st).svs[csv].physReg = -1;
        (*st).svs[csv].weight = ((u64) loopDepth[hdrPc + 1u] + 1u) * 16u;
        (*st).hasCarryLoop = true;
        (*st).carryHdrPc = hdrPc;
        (*st).carryCmpPc = cmpPc;
        (*st).carryBrPc = brPc;
        (*st).carryJmpPc = jmpPc;
        (*st).carryExitLbl = exitLbl;
        (*st).carryGetPc = getPc;
        (*st).carrySetPc = setPc;
        (*st).carrySv = csv;
        (*st).carryArrReg = arrReg;
        (*st).carryIdxReg = jReg;
        (*st).carryLimitReg = limitReg;
        (*st).carryValReg = valReg;
        (*st).carryIsUnsigned = ((*st).kinds[jReg] == (u8) VEX_JK_UINT || (*st).kinds[limitReg] == (u8) VEX_JK_UINT);
        u16 getDst = (*m).instrs[getPc].dst;
        if (getDst < rc && (*st).defCount[getDst] == 1u &&
            (*st).vregToSvLo[getDst] != 0xFFFFFFFFu &&
            (*st).svs[(*st).vregToSvLo[getDst]].endPc < setPc) {
            u32 gsv = (*st).vregToSvLo[getDst];
            (*st).svs[gsv].startPc = n + 1u;
            (*st).svs[gsv].endPc = 0u;
            (*st).vregToSvLo[getDst] = csv;
        }
        if (idxSetReg < rc && idxAddPc < n && (*st).defCount[idxSetReg] == 1u &&
            (*st).vregToSvLo[idxSetReg] != 0xFFFFFFFFu &&
            (*m).instrs[setPc].b != idxSetReg && (*m).instrs[setPc].dst != idxSetReg) {
            bool canPtr = true;
            u32 aboveGetPc = n;
            for (u32 k = 0u; k < n && canPtr; k++) {
                if (k == idxAddPc || k == setPc) {
                    continue;
                }
                const VexVmInstr *uins = &(*m).instrs[k];
                u8 uop = (*uins).op;
                if (uop == VEX_OP_NOP_VAL || uop == VEX_OP_LABEL_VAL || uop == VEX_OP_JMP_VAL) {
                    continue;
                }
                if (uop == VEX_OP_INDEX_GET_VAL && (*uins).a == arrReg && (*uins).b == idxSetReg) {
                    if (k > idxAddPc && k < setPc && aboveGetPc == n &&
                        ((*uins).flags & VEX_CIFLAG_PROVED_BOUNDS) != 0u &&
                        (*uins).dst < rc && vex_jit_is_gpr_scalar((*st).kinds[(*uins).dst]) &&
                        vex_vm_elem_size_for_reg(unit, m, arrReg, (*uins).c) == 8u) {
                        aboveGetPc = k;
                        continue;
                    }
                    canPtr = false;
                    break;
                }
                if ((*uins).a == idxSetReg || (*uins).b == idxSetReg ||
                    (*uins).c == idxSetReg || (*uins).d == idxSetReg ||
                    (!vex_jit_is_def_op(uop) && (*uins).dst == idxSetReg)) {
                    canPtr = false;
                    break;
                }
            }
            if (canPtr) {
                u32 psv = (*st).svCount;
                (*st).svCount = (*st).svCount + 1u;
                (*st).svs[psv].vreg = 0xFFFFu;
                (*st).svs[psv].part = 0u;
                (*st).svs[psv].isFp = 0u;
                (*st).svs[psv].startPc = hdrPc > 0u ? hdrPc - 1u : 0u;
                (*st).svs[psv].endPc = jmpPc;
                (*st).svs[psv].physReg = -1;
                (*st).svs[psv].weight = ((u64) loopDepth[hdrPc + 1u] + 1u) * 16u;
                (*st).carryPtrSv = psv;
                (*st).carryAboveGetPc = aboveGetPc;
                (*st).carryIdxAddPc = idxAddPc;
                u32 isv = (*st).vregToSvLo[idxSetReg];
                (*st).svs[isv].startPc = n + 1u;
                (*st).svs[isv].endPc = 0u;
            }
        }
        u32 byteGetPc = n;
        u16 byteStrReg = 0xFFFFu;
        bool byteOk = true;
        for (u32 k = brPc + 1u; k < jmpPc && byteOk; k++) {
            const VexVmInstr *uins = &(*m).instrs[k];
            if ((*uins).op == VEX_OP_INDEX_GET_VAL && (*uins).b == jReg &&
                (*uins).a < rc && (*uins).a != arrReg &&
                ((*m).regTypes == NULL || ((*m).regTypes[(*uins).a].flags & VEX_CREG_SLICE) == 0u) &&
                (*st).kinds[(*uins).a] == (u8) VEX_JK_STR &&
                (*st).defCount[(*uins).a] == 1u &&
                ((*uins).flags & VEX_CIFLAG_PROVED_BOUNDS) != 0u &&
                (*uins).dst < rc && vex_jit_is_gpr_scalar((*st).kinds[(*uins).dst])) {
                if (byteGetPc != n) {
                    byteOk = false;
                    break;
                }
                byteGetPc = k;
                byteStrReg = (*uins).a;
            }
        }
        if (byteOk && byteGetPc < n) {
            u32 bsv = (*st).svCount;
            (*st).svCount = (*st).svCount + 1u;
            (*st).svs[bsv].vreg = 0xFFFFu;
            (*st).svs[bsv].part = 0u;
            (*st).svs[bsv].isFp = 0u;
            (*st).svs[bsv].startPc = hdrPc > 0u ? hdrPc - 1u : 0u;
            (*st).svs[bsv].endPc = jmpPc;
            (*st).svs[bsv].physReg = -1;
            (*st).svs[bsv].weight = ((u64) loopDepth[hdrPc + 1u] + 1u) * 16u;
            (*st).carryBytePtrSv = bsv;
            (*st).carryByteGetPc = byteGetPc;
            (*st).carryByteStrReg = byteStrReg;
        }
        if ((*st).carryPtrSv != 0xFFFFFFFFu && (*st).vregToSvLo[jReg] != 0xFFFFFFFFu &&
            (*st).svs[(*st).vregToSvLo[jReg]].endPc <= jmpPc) {
            bool canCd = true;
            for (u32 k = brPc + 1u; k < jmpPc && canCd; k++) {
                if (k == getPc || k == idxAddPc || k == incPc ||
                    ((*st).carryBytePtrSv != 0xFFFFFFFFu && k == (*st).carryByteGetPc)) {
                    continue;
                }
                const VexVmInstr *uins = &(*m).instrs[k];
                u8 uop = (*uins).op;
                if (uop == VEX_OP_NOP_VAL || uop == VEX_OP_LABEL_VAL || uop == VEX_OP_JMP_VAL) {
                    continue;
                }
                if ((*uins).a == jReg || (*uins).b == jReg ||
                    (*uins).c == jReg || (*uins).d == jReg ||
                    (!vex_jit_is_def_op(uop) && (*uins).dst == jReg)) {
                    canCd = false;
                    break;
                }
            }
            if (canCd) {
                (*st).carryIncPc = incPc;
                (*st).carryUseCountdown = true;
            }
        }
    }

    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *cins = &(*m).instrs[pc];
        if (((*cins).op == VEX_OP_ALLOC_SLICE_VAL && (*cins).dst < rc && (*st).stackSlice[(*cins).dst]) ||
            ((*cins).op == VEX_OP_DECONSTRUCT_VAL && (*cins).b == VEX_DECON_SLICE &&
             (*cins).a < rc && (*st).stackSlice[(*cins).a])) {
            continue;
        }
        if (!vex_jit_instr_calls_c(unit, m, cins)) {
            continue;
        }
        for (u32 s = 0u; s < (*st).svCount; s++) {
            bool liveBefore = ((*st).svs[s].startPc < pc) ||
                              (pc == 0u && (*st).svs[s].vreg < (*m).paramCount);
            if (liveBefore && (*st).svs[s].endPc >= pc) {
                (*st).svs[s].crossesCall = true;
            }
        }
    }

    u32 *order = (u32 *) malloc((bytes) ((*st).svCount + 1u) * sizeof(u32));
    u32 liveCount = 0u;
    for (u32 s = 0u; s < (*st).svCount; s++) {
        if ((*st).svs[s].startPc <= (*st).svs[s].endPc) {
            order[liveCount] = s;
            liveCount = liveCount + 1u;
        }
    }
    for (u32 i = 1u; i < liveCount; i++) {
        u32 key = order[i];
        u64 kw = (*st).svs[key].weight;
        u32 j = i;
        while (j > 0u && (*st).svs[order[j - 1u]].weight < kw) {
            order[j] = order[j - 1u];
            j = j - 1u;
        }
        order[j] = key;
    }

    u32 spillBytes = 0u;
    for (u32 oi = 0u; oi < liveCount; oi++) {
        u32 s = order[oi];
        VexJitSv *sv = &(*st).svs[s];
        bool assigned = false;
        if ((*sv).isFp) {
            if (!(*sv).crossesCall) {
                for (u32 ri = 0u; ri < VEX_JIT_CALLER_FPRS; ri++) {
                    u8 pr = s_callerFprs[ri];
                    bool busy = false;
                    for (u32 pj = 0u; pj < oi; pj++) {
                        VexJitSv *other = &(*st).svs[order[pj]];
                        if ((*other).isFp && (*other).physReg == (i8) pr &&
                            !((*other).endPc < (*sv).startPc || (*sv).endPc < (*other).startPc)) {
                            busy = true;
                            break;
                        }
                    }
                    if (!busy) {
                        (*sv).physReg = (i8) pr;
                        assigned = true;
                        break;
                    }
                }
            }
            if (!assigned) {
                for (u32 ri = 0u; ri < VEX_JIT_CALLEE_FPRS; ri++) {
                    u8 pr = s_calleeFprs[ri];
                    bool busy = false;
                    for (u32 pj = 0u; pj < oi; pj++) {
                        VexJitSv *other = &(*st).svs[order[pj]];
                        if ((*other).isFp && (*other).physReg == (i8) pr &&
                            !((*other).endPc < (*sv).startPc || (*sv).endPc < (*other).startPc)) {
                            busy = true;
                            break;
                        }
                    }
                    if (!busy) {
                        (*sv).physReg = (i8) pr;
                        (*st).usedCalleeFpr[ri] = true;
                        assigned = true;
                        break;
                    }
                }
            }
        } else {
            if (!(*sv).crossesCall) {
                for (u32 ri = 0u; ri < VEX_JIT_CALLER_GPRS; ri++) {
                    u8 pr = s_callerGprs[ri];
                    if ((*sv).vreg < (*m).paramCount && pr <= 7u) {
                        continue;
                    }
                    bool busy = false;
                    for (u32 pj = 0u; pj < oi; pj++) {
                        VexJitSv *other = &(*st).svs[order[pj]];
                        if (!(*other).isFp && (*other).physReg == (i8) pr &&
                            !((*other).endPc < (*sv).startPc || (*sv).endPc < (*other).startPc)) {
                            busy = true;
                            break;
                        }
                    }
                    if (!busy) {
                        (*sv).physReg = (i8) pr;
                        assigned = true;
                        break;
                    }
                }
            }
            if (!assigned) {
                for (u32 ri = 0u; ri < VEX_JIT_CALLEE_GPRS; ri++) {
                    u8 pr = s_calleeGprs[ri];
                    bool busy = false;
                    for (u32 pj = 0u; pj < oi; pj++) {
                        VexJitSv *other = &(*st).svs[order[pj]];
                        if (!(*other).isFp && (*other).physReg == (i8) pr &&
                            !((*other).endPc < (*sv).startPc || (*sv).endPc < (*other).startPc)) {
                            busy = true;
                            break;
                        }
                    }
                    if (!busy) {
                        (*sv).physReg = (i8) pr;
                        (*st).usedCalleeGpr[ri] = true;
                        assigned = true;
                        break;
                    }
                }
            }
        }
        if (!assigned) {
            (*sv).spillOff = (i32) spillBytes;
            spillBytes = spillBytes + 8u;
        }
    }

    free(order);
    free(loopDepth);

    (*st).savedGprCount = 0u;
    for (u32 ri = 0u; ri < VEX_JIT_CALLEE_GPRS; ri++) {
        if ((*st).usedCalleeGpr[ri]) {
            (*st).savedGprList[(*st).savedGprCount] = s_calleeGprs[ri];
            (*st).savedGprCount = (*st).savedGprCount + 1u;
        }
    }
    (*st).savedFprCount = 0u;
    for (u32 ri = 0u; ri < VEX_JIT_CALLEE_FPRS; ri++) {
        if ((*st).usedCalleeFpr[ri]) {
            (*st).savedFprList[(*st).savedFprCount] = s_calleeFprs[ri];
            (*st).savedFprCount = (*st).savedFprCount + 1u;
        }
    }

    u32 saveBytes = 32u;
    saveBytes = saveBytes + ((*st).savedGprCount + 1u) / 2u * 16u;
    saveBytes = saveBytes + ((*st).savedFprCount + 1u) / 2u * 16u;
    (*st).saveAreaBytes = saveBytes;

    u32 curOff = saveBytes;
    (*st).spillBaseOff = curOff;
    for (u32 s = 0u; s < (*st).svCount; s++) {
        if ((*st).svs[s].physReg < 0) {
            (*st).svs[s].spillOff = (*st).svs[s].spillOff + (i32) curOff;
        }
    }
    curOff = curOff + ((spillBytes + 15u) & ~15u);

    (*st).wideBaseOff = curOff;
    for (u16 r = 0u; r < rc; r++) {
        if ((*st).kinds[r] == (u8) VEX_JK_WIDE) {
            (*st).vregWideOff[r] = curOff;
            curOff = curOff + (u32) sizeof(VexVmVal);
        }
    }

    (*st).tmpValOff = curOff;
    curOff = curOff + (u32) sizeof(VexVmVal) * 2u;

    (*st).inArgsOff = curOff;
    curOff = curOff + 8u;
    (*st).inArgcOff = curOff;
    curOff = curOff + 8u;
    (*st).retPtrOff = curOff;
    curOff = curOff + 8u;

    (*st).callArgsOff = curOff;
    (*st).argHintsOff = curOff;
    if ((*st).hasAnyCall) {
        curOff = curOff + (u32) sizeof(VexVmVal) * VEX_JIT_MAX_ARGS;
        (*st).argHintsOff = curOff;
        curOff = curOff + (u32) sizeof(u16) * VEX_JIT_MAX_ARGS;
    }

    for (u16 r = 0u; r < rc; r++) {
        if ((*st).stackSlice[r]) {
            curOff = (curOff + 15u) & ~15u;
            (*st).stackSliceOff[r] = curOff;
            curOff = curOff + (*st).stackSliceBytes[r];
        }
    }

    (*st).frameBytes = (curOff + 15u) & ~15u;

    const char * retTy = vex_jit_name_str(unit, (*m).retTypeIdx);
    bool retSlice = ((*m).retFlags & VEX_CPARAM_SLICE) != 0u;
    (*st).retKind = vex_jit_type_kind(retTy, retSlice);

    bool fast = ((*m).paramCount <= 7u) && ((*m).flags & VEX_CFN_SCRUB_FRAME) == 0u;
    if (retSlice || vex_jit_is_pair_kind((*st).retKind) || (*st).retKind == (u8) VEX_JK_WIDE) {
        fast = false;
    }
    for (u16 p = 0u; p < (*m).paramCount && fast; p++) {
        if (p >= rc || !vex_jit_is_scalar_kind((*st).kinds[p])) {
            fast = false;
        }
    }
    (*st).hasFastAbi = fast;
}

/**
 * Returns the next non-NOP, non-dead-const instruction index after pc.
 *
 * @param m  method bytecode
 * @param st method analysis state
 * @param pc starting instruction index (exclusive)
 * @return next active instruction index, or (*m).instrCount at end
 */
static u32 vex_jit_next_active_pc(const VexVmMethod *m, const VexJitMethodState *st, u32 pc)
{
    u32 q = pc + 1u;
    while (q < (*m).instrCount) {
        const VexVmInstr *ins = &(*m).instrs[q];
        if ((*ins).op == VEX_OP_NOP_VAL) {
            q = q + 1u;
            continue;
        }
        if (((*ins).op == VEX_OP_CONST_I64_VAL || (*ins).op == VEX_OP_CONST_BOOL_VAL) &&
            (*ins).dst < (*st).regCount && (*st).isDeadConst[(*ins).dst]) {
            q = q + 1u;
            continue;
        }
        break;
    }
    return q;
}

/**
 * Emits dstReg = srcReg +/- rhs without modifying ARM64 NZCV flags.
 *
 * @param b       ARM64 code buffer
 * @param st      method analysis state
 * @param op      VEX_OP_ADD_VAL or VEX_OP_SUB_VAL
 * @param dstReg  destination scratch register
 * @param srcReg  source register holding target value
 * @param rhsVreg right-hand operand virtual register
 * @param tmpReg  temporary scratch register for non-immediate rhs
 */
static fn vex_jit_emit_flagless_addsub(VexArm64Buf *b, const VexJitMethodState *st,
                                       u8 op, u32 dstReg, u32 srcReg, u16 rhsVreg, u32 tmpReg)
{
    if ((*st).isConst[rhsVreg] && (*st).constVal[rhsVreg] <= 4095u) {
        u32 imm12 = (u32) (*st).constVal[rhsVreg];
        if (op == VEX_OP_ADD_VAL) {
            vex_a64_add_imm(b, dstReg, srcReg, imm12);
        } else {
            vex_a64_sub_imm(b, dstReg, srcReg, imm12);
        }
    } else {
        u32 rr = vex_jit_load_vreg_gpr(b, st, rhsVreg, tmpReg);
        if (op == VEX_OP_ADD_VAL) {
            vex_a64_add_reg(b, dstReg, srcReg, rr);
        } else {
            vex_a64_sub_reg(b, dstReg, srcReg, rr);
        }
    }
}

static fn vex_jit_free_state(VexJitMethodState *st)
{
    free((*st).kinds);
    free((*st).defCount);
    free((*st).isConst);
    free((*st).constVal);
    free((*st).isDeadConst);
    free((*st).vregToSvLo);
    free((*st).vregToSvHi);
    free((*st).vregWideOff);
    free((*st).stackSlice);
    free((*st).stackSliceOff);
    free((*st).stackSliceBytes);
    free((*st).svs);
    free((*st).labelRefs);
    free((*st).labelOffs);
    free((*st).patches);
}

static fn vex_jit_emit_prologue(VexArm64Buf *b, const VexJitMethodState *st)
{
    vex_a64_sub_sp(b, (*st).frameBytes, 16u);
    vex_a64_stp_off(b, 29u, 30u, 31u, 0);
    vex_a64_mov_sp(b, 29u, 31u);
    vex_a64_str_x(b, 19u, 31u, 16u);
    u32 off = 32u;
    for (u32 i = 0u; i < (*st).savedGprCount; i = i + 2u) {
        u32 r1 = (*st).savedGprList[i];
        u32 r2 = (i + 1u < (*st).savedGprCount) ? (*st).savedGprList[i + 1u] : 31u;
        vex_a64_stp_off(b, r1, r2, 31u, (i32) off);
        off = off + 16u;
    }
    for (u32 i = 0u; i < (*st).savedFprCount; i = i + 2u) {
        u32 d1 = (*st).savedFprList[i];
        u32 d2 = (i + 1u < (*st).savedFprCount) ? (*st).savedFprList[i + 1u] : d1;
        vex_a64_str_d(b, d1, 31u, off);
        if (i + 1u < (*st).savedFprCount) {
            vex_a64_str_d(b, d2, 31u, off + 8u);
        }
        off = off + 16u;
    }
}

static fn vex_jit_emit_epilogue(VexArm64Buf *b, const VexJitMethodState *st)
{
    u32 off = 32u;
    for (u32 i = 0u; i < (*st).savedGprCount; i = i + 2u) {
        u32 r1 = (*st).savedGprList[i];
        u32 r2 = (i + 1u < (*st).savedGprCount) ? (*st).savedGprList[i + 1u] : 31u;
        vex_a64_ldp_off(b, r1, r2, 31u, (i32) off);
        off = off + 16u;
    }
    for (u32 i = 0u; i < (*st).savedFprCount; i = i + 2u) {
        u32 d1 = (*st).savedFprList[i];
        u32 d2 = (i + 1u < (*st).savedFprCount) ? (*st).savedFprList[i + 1u] : d1;
        vex_a64_ldr_d(b, d1, 31u, off);
        if (i + 1u < (*st).savedFprCount) {
            vex_a64_ldr_d(b, d2, 31u, off + 8u);
        }
        off = off + 16u;
    }
    vex_a64_ldr_x(b, 19u, 31u, 16u);
    vex_a64_ldp_off(b, 29u, 30u, 31u, 0);
    vex_a64_add_sp(b, (*st).frameBytes, 16u);
    vex_a64_ret(b);
}

static fn vex_jit_compile_method(VexJitContext *ctx, VexJitUnitPlan *plan,
                                  VexArm64Buf *b, u32 unitIdx, u32 methodIdx, u32 globalIdx)
{
    const VexVmUnit *unit = (*ctx).units[unitIdx];
    const VexVmMethod *origM = &(*unit).methods[methodIdx];
    VexVmMethod optM = *origM;
    VexVmInstr *optInstrs = nullptr;
    u32 *optLabelPcs = nullptr;
    if ((*origM).instrCount > 0u) {
        optInstrs = (VexVmInstr *) malloc((bytes) (*origM).instrCount * sizeof(VexVmInstr));
        if (optInstrs) {
            memcpy(optInstrs, (*origM).instrs, (bytes) (*origM).instrCount * sizeof(VexVmInstr));
            optM.instrs = optInstrs;
        }
    }
    if ((*origM).labelCount > 0u) {
        optLabelPcs = (u32 *) malloc((bytes) (*origM).labelCount * sizeof(u32));
        if (optLabelPcs) {
            memcpy(optLabelPcs, (*origM).labelPcs, (bytes) (*origM).labelCount * sizeof(u32));
            optM.labelPcs = optLabelPcs;
        }
    }
    if (optInstrs && optLabelPcs && (*origM).regCount > 0u) {
        u8 *tmpKinds = (u8 *) calloc((*origM).regCount, sizeof(u8));
        if (tmpKinds) {
            for (u16 r = 0u; r < (*origM).regCount; r++) {
                bool isSl = (*origM).regTypes && ((*origM).regTypes[r].flags & VEX_CREG_SLICE) != 0u;
                const char * tn = (*origM).regTypes ? vex_jit_name_str(unit, (*origM).regTypes[r].typeIdx) : "i64";
                if ((*origM).regTypes && (((*origM).regTypes[r].flags & VEX_CREG_SECURE) != 0u ||
                                          ((*origM).regTypes[r].flags & VEX_CREG_TRANSIENT) != 0u)) {
                    tmpKinds[r] = (u8) VEX_JK_SECURE;
                } else {
                    tmpKinds[r] = vex_jit_type_kind(tn, isSl);
                }
            }
            vex_jit_opt_instrs(optInstrs, (*origM).instrCount, tmpKinds, (*origM).regCount,
                               optLabelPcs, (*origM).labelCount);
            free(tmpKinds);
        }
    }
    const VexVmMethod *m = &optM;
    VexJitMethodState st;
    memset(&st, 0, sizeof(st));
    st.ctx = ctx;
    st.unit = unit;
    st.method = m;
    st.unitIdx = unitIdx;
    st.methodIdx = methodIdx;

    vex_jit_analyze_method(&st);

    VexJitMethod *jm = &(*ctx).methods[globalIdx];
    (*jm).unitIdx = unitIdx;
    (*jm).methodIdx = methodIdx;
    (*jm).unit = unit;
    (*jm).method = origM;
    (*jm).hasFastAbi = st.hasFastAbi;
    (*jm).retKind = st.retKind;
    (*jm).paramCount = (u8) ((*m).paramCount <= 8u ? (*m).paramCount : 8u);
    for (u16 p = 0u; p < (*jm).paramCount; p++) {
        (*jm).paramKinds[p] = (p < st.regCount) ? st.kinds[p] : (u8) VEX_JK_INT;
    }

    u32 startOff = vex_a64_pos(b) * 4u;
    (*jm).entryOff = startOff;
    (*jm).fastOff = startOff;

    vex_jit_emit_prologue(b, &st);
    vex_a64_mov_reg(b, 19u, 0u);

    if (st.hasFastAbi) {
        for (u16 p = 0u; p < (*m).paramCount && p < st.regCount; p++) {
            u32 argReg = (u32) (p + 1u);
            if (st.kinds[p] == (u8) VEX_JK_F64) {
                vex_a64_fmov_d_x(b, 16u, argReg);
                vex_jit_store_vreg_fpr(b, &st, p, 16u);
            } else {
                vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[p], argReg);
            }
        }
    } else {
        vex_a64_str_x_off(b, 1u, 31u, st.inArgsOff, 17u);
        vex_a64_str_x_off(b, 2u, 31u, st.inArgcOff, 17u);
        vex_a64_str_x_off(b, 3u, 31u, st.retPtrOff, 17u);
        for (u16 p = 0u; p < (*m).paramCount && p < st.regCount; p++) {
            vex_a64_ldr_x_off(b, 16u, 31u, st.inArgsOff, 17u);
            vex_a64_ldr_x_off(b, 17u, 31u, st.inArgcOff, 9u);
            vex_a64_cmp_imm(b, 17u, (u32) p);
            u32 skipIdx = vex_a64_pos(b);
            vex_a64_b_cond(b, VEX_A64_LS, 0);
            vex_a64_mov_imm64(b, 9u, (u64) p * sizeof(VexVmVal));
            vex_a64_add_reg(b, 16u, 16u, 9u);
            vex_jit_unpack_val_to_vreg(b, &st, p, 16u);
            vex_a64_patch_bcond(b, skipIdx, vex_a64_pos(b));
        }
    }

    if ((*m).requiredCaps != 0u) {
        u64 fnAddr = 0u;
        bool (*fnPtr)(VexVmThread *, u64, const char *) = vex_jit_rt_check_cap;
        memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
        const char * mname = vex_jit_name_str(unit, (*m).nameIdx);
        u64 nameAddr = 0u;
        memcpy(&nameAddr, &mname, sizeof(nameAddr));
        vex_a64_mov_reg(b, 0u, 19u);
        vex_a64_mov_imm64(b, 1u, (*m).requiredCaps);
        vex_a64_mov_imm64(b, 2u, nameAddr);
        vex_jit_emit_call_c(b, fnAddr);
        u32 okIdx = vex_a64_pos(b);
        vex_a64_cbnz(b, 0u, 0);
        if (!st.hasFastAbi) {
            vex_a64_movz(b, 0u, 0u, 0u);
        } else {
            vex_a64_movz(b, 0u, 0u, 0u);
        }
        u32 brIdx = vex_a64_pos(b);
        vex_a64_b(b, 0);
        vex_jit_add_patch(&st, brIdx, st.epilogueLabel, 0u, 0u, 0u);
        vex_a64_patch_cbz(b, okIdx, vex_a64_pos(b));
    }

    u32 callArgCount = 0u;
    u16 callArgRegs[VEX_JIT_MAX_ARGS];
    memset(callArgRegs, 0, sizeof(callArgRegs));
    u32 n = (*m).instrCount;
    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        u8 fl = (*ins).flags;
        u16 dst = (*ins).dst;
        u16 a = (*ins).a;
        u16 bOp = (*ins).b;
        u16 c = (*ins).c;
        u16 d = (*ins).d;
        u64 imm = (*ins).imm;

        if (op == VEX_OP_LABEL_VAL) {
            if (st.hasCarryLoop && pc == st.carryHdrPc) {
                u32 jr = vex_jit_load_vreg_gpr(b, &st, st.carryIdxReg, 9u);
                u32 lr = vex_jit_load_vreg_gpr(b, &st, st.carryLimitReg, 10u);
                vex_a64_cmp_reg(b, jr, lr);
                u32 skIdx = vex_a64_pos(b);
                u8 skipCc = (u8) (st.carryIsUnsigned ? VEX_A64_HS : VEX_A64_GE);
                vex_a64_b_cond(b, skipCc, 0);
                vex_jit_add_patch(&st, skIdx, st.carryExitLbl, 1u, skipCc, 0u);
                u32 ab = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[st.carryArrReg], 16u);
                u32 jr2 = vex_jit_load_vreg_gpr(b, &st, st.carryIdxReg, 10u);
                u32 cr = vex_jit_dst_sv_gpr(&st, st.carrySv, 9u);
                vex_a64_ldr_x_reg_lsl3(b, cr, ab, jr2);
                vex_jit_store_sv_gpr(b, &st, st.carrySv, cr);
                if (st.carryPtrSv != 0xFFFFFFFFu) {
                    u32 pr = vex_jit_dst_sv_gpr(&st, st.carryPtrSv, 9u);
                    vex_a64_add_imm(b, 10u, jr2, 1u);
                    vex_a64_lsl_imm(b, 10u, 10u, 3u);
                    vex_a64_add_reg(b, pr, ab, 10u);
                    vex_jit_store_sv_gpr(b, &st, st.carryPtrSv, pr);
                }
                if (st.carryBytePtrSv != 0xFFFFFFFFu) {
                    u32 sb = vex_jit_load_vreg_gpr(b, &st, st.carryByteStrReg, 16u);
                    u32 jr3 = vex_jit_load_vreg_gpr(b, &st, st.carryIdxReg, 10u);
                    u32 bpr = vex_jit_dst_sv_gpr(&st, st.carryBytePtrSv, 9u);
                    vex_a64_add_reg(b, bpr, sb, jr3);
                    vex_jit_store_sv_gpr(b, &st, st.carryBytePtrSv, bpr);
                }
                if (st.carryUseCountdown) {
                    u32 lr2 = vex_jit_load_vreg_gpr(b, &st, st.carryLimitReg, 16u);
                    u32 jr3 = vex_jit_load_vreg_gpr(b, &st, st.carryIdxReg, 10u);
                    u32 cntR = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[st.carryIdxReg], 9u);
                    vex_a64_sub_reg(b, cntR, lr2, jr3);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[st.carryIdxReg], cntR);
                }
            }
            if (dst < (*m).labelCount) {
                st.labelOffs[dst] = vex_a64_pos(b);
            }
            continue;
        }
        if (op == VEX_OP_NOP_VAL) {
            continue;
        }
        if (st.hasCarryLoop &&
            (pc == st.carryCmpPc || pc == st.carryBrPc ||
             (st.carryPtrSv != 0xFFFFFFFFu && pc == st.carryIdxAddPc) ||
             (st.carryUseCountdown && pc == st.carryIncPc))) {
            continue;
        }

        if (vex_jit_is_cmp_op(op) && pc + 1u < n &&
            (*m).instrs[pc + 1u].op == VEX_OP_BR_IF_FALSE_VAL &&
            (*m).instrs[pc + 1u].a == dst &&
            a < st.regCount && bOp < st.regCount &&
            st.kinds[a] != (u8) VEX_JK_STR &&
            st.kinds[bOp] != (u8) VEX_JK_STR) {
            u32 tmpSv = st.vregToSvLo[dst];
            bool tmpDies = (tmpSv != 0xFFFFFFFFu && st.svs[tmpSv].endPc == pc + 1u);
            u32 targetLbl = (*m).instrs[pc + 1u].dst;
            bool isF = (st.kinds[a] == (u8) VEX_JK_F64 || st.kinds[bOp] == (u8) VEX_JK_F64);
            bool isU = (st.kinds[a] == (u8) VEX_JK_UINT || st.kinds[bOp] == (u8) VEX_JK_UINT);
            VexArm64Cond cc = vex_jit_cmp_cond(op, isU, isF);

            if (!isF && tmpDies && targetLbl < (*m).labelCount && st.labelRefs[targetLbl] == 1u) {
                u32 p2 = vex_jit_next_active_pc(m, &st, pc + 1u);
                u32 p3 = p2 < n ? vex_jit_next_active_pc(m, &st, p2) : n;
                if (p3 < n &&
                    (*m).instrs[p2].op == VEX_OP_MOV_VAL &&
                    (*m).instrs[p3].op == VEX_OP_LABEL_VAL &&
                    (*m).instrs[p3].dst == targetLbl) {
                    u16 tgt = (*m).instrs[p2].dst;
                    u16 rhs = (*m).instrs[p2].a;
                    if (tgt < st.regCount && rhs < st.regCount && vex_jit_is_gpr_scalar(st.kinds[tgt])) {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                            vex_a64_cmp_imm(b, ra, (u32) st.constVal[bOp]);
                        } else {
                            u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                            vex_a64_cmp_reg(b, ra, rb);
                        }
                        u32 rt = vex_jit_load_vreg_gpr(b, &st, tgt, 9u);
                        u32 rr = vex_jit_load_vreg_gpr(b, &st, rhs, 10u);
                        u32 outR = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[tgt], 9u);
                        vex_a64_csel(b, outR, rr, rt, cc);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[tgt], outR);
                        st.labelOffs[targetLbl] = vex_a64_pos(b);
                        pc = p3;
                        continue;
                    }
                }
                if (p3 < n &&
                    (*m).instrs[p2].op == VEX_OP_CONST_I64_VAL &&
                    (*m).instrs[p3].op == VEX_OP_LABEL_VAL &&
                    (*m).instrs[p3].dst == targetLbl) {
                    u16 tgt = (*m).instrs[p2].dst;
                    u64 cval = (*m).instrs[p2].imm;
                    if (tgt < st.regCount && vex_jit_is_gpr_scalar(st.kinds[tgt])) {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                            vex_a64_cmp_imm(b, ra, (u32) st.constVal[bOp]);
                        } else {
                            u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                            vex_a64_cmp_reg(b, ra, rb);
                        }
                        u32 rt = vex_jit_load_vreg_gpr(b, &st, tgt, 9u);
                        u32 outR = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[tgt], 9u);
                        if (cval == 0u) {
                            vex_a64_csel(b, outR, 31u, rt, cc);
                        } else {
                            vex_a64_mov_imm64(b, 10u, cval);
                            vex_a64_csel(b, outR, 10u, rt, cc);
                        }
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[tgt], outR);
                        st.labelOffs[targetLbl] = vex_a64_pos(b);
                        pc = p3;
                        continue;
                    }
                }
                if (p3 < n &&
                    ((*m).instrs[p2].op == VEX_OP_ADD_VAL || (*m).instrs[p2].op == VEX_OP_SUB_VAL) &&
                    (*m).instrs[p2].a == (*m).instrs[p2].dst &&
                    (*m).instrs[p3].op == VEX_OP_LABEL_VAL &&
                    (*m).instrs[p3].dst == targetLbl) {
                    u16 tgt = (*m).instrs[p2].dst;
                    u16 rhs = (*m).instrs[p2].b;
                    if (tgt < st.regCount && rhs < st.regCount && vex_jit_is_gpr_scalar(st.kinds[tgt])) {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                            vex_a64_cmp_imm(b, ra, (u32) st.constVal[bOp]);
                        } else {
                            u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                            vex_a64_cmp_reg(b, ra, rb);
                        }
                        vex_jit_load_vreg_gpr_into(b, &st, tgt, 16u);
                        vex_jit_emit_flagless_addsub(b, &st, (*m).instrs[p2].op, 17u, 16u, rhs, 10u);
                        u32 outR = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[tgt], 9u);
                        vex_a64_csel(b, outR, 17u, 16u, cc);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[tgt], outR);
                        st.labelOffs[targetLbl] = vex_a64_pos(b);
                        pc = p3;
                        continue;
                    }
                }
                u32 p4 = p3 < n ? vex_jit_next_active_pc(m, &st, p3) : n;
                u32 p5 = p4 < n ? vex_jit_next_active_pc(m, &st, p4) : n;
                u32 p6 = p5 < n ? vex_jit_next_active_pc(m, &st, p5) : n;
                if (p6 < n &&
                    ((*m).instrs[p2].op == VEX_OP_CONST_I64_VAL || (*m).instrs[p2].op == VEX_OP_MOV_VAL) &&
                    (*m).instrs[p3].op == VEX_OP_JMP_VAL &&
                    (*m).instrs[p4].op == VEX_OP_LABEL_VAL && (*m).instrs[p4].dst == targetLbl &&
                    ((*m).instrs[p5].op == VEX_OP_CONST_I64_VAL || (*m).instrs[p5].op == VEX_OP_MOV_VAL) &&
                    (*m).instrs[p5].dst == (*m).instrs[p2].dst &&
                    (*m).instrs[p6].op == VEX_OP_LABEL_VAL && (*m).instrs[p6].dst == (*m).instrs[p3].dst) {
                    u16 tgt = (*m).instrs[p2].dst;
                    u32 endLbl = (*m).instrs[p3].dst;
                    if (tgt < st.regCount && endLbl < (*m).labelCount && st.labelRefs[endLbl] == 1u &&
                        vex_jit_is_gpr_scalar(st.kinds[tgt])) {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                            vex_a64_cmp_imm(b, ra, (u32) st.constVal[bOp]);
                        } else {
                            u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                            vex_a64_cmp_reg(b, ra, rb);
                        }
                        bool isZeroOne = ((*m).instrs[p2].op == VEX_OP_CONST_I64_VAL && (*m).instrs[p5].op == VEX_OP_CONST_I64_VAL &&
                                          (((*m).instrs[p2].imm == 0u && (*m).instrs[p5].imm == 1u) ||
                                           ((*m).instrs[p2].imm == 1u && (*m).instrs[p5].imm == 0u)));
                        u32 p7 = vex_jit_next_active_pc(m, &st, p6);
                        u32 tgtSv = st.vregToSvLo[tgt];
                        if (isZeroOne && p7 < n && (*m).instrs[p7].op == VEX_OP_ADD_VAL &&
                            tgtSv != 0xFFFFFFFFu && st.svs[tgtSv].endPc == p7 &&
                            ((*m).instrs[p7].a == tgt || (*m).instrs[p7].b == tgt) &&
                            (*m).instrs[p7].a != (*m).instrs[p7].b && (*m).instrs[p7].dst < st.regCount) {
                            u16 other = ((*m).instrs[p7].a == tgt) ? (*m).instrs[p7].b : (*m).instrs[p7].a;
                            u16 fdst = (*m).instrs[p7].dst;
                            u32 ro = vex_jit_load_vreg_gpr(b, &st, other, 9u);
                            u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[fdst], 9u);
                            VexArm64Cond keepCond = ((*m).instrs[p2].imm == 0u) ? cc : (VexArm64Cond) ((u32) cc ^ 1u);
                            vex_a64_csinc(b, dr, ro, ro, keepCond);
                            vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[fdst], dr);
                            st.labelOffs[targetLbl] = vex_a64_pos(b);
                            st.labelOffs[endLbl] = vex_a64_pos(b);
                            pc = p7;
                            continue;
                        }
                        if (isZeroOne && p7 < n && (*m).instrs[p7].op == VEX_OP_ADD_VAL &&
                            (*m).instrs[p7].dst < st.regCount && (*m).instrs[p7].a < st.regCount &&
                            (*m).instrs[p7].b < st.regCount && st.isConst[(*m).instrs[p7].b] &&
                            st.constVal[(*m).instrs[p7].b] == 1u &&
                            vex_jit_is_gpr_scalar(st.kinds[(*m).instrs[p7].dst]) &&
                            vex_jit_is_gpr_scalar(st.kinds[(*m).instrs[p7].a])) {
                            u16 bestReg = (*m).instrs[p7].dst;
                            u16 aboveReg = (*m).instrs[p7].a;
                            u32 mB = vex_jit_next_active_pc(m, &st, p7);
                            u32 mMid = mB < n ? vex_jit_next_active_pc(m, &st, mB) : n;
                            u32 mC = mMid < n ? vex_jit_next_active_pc(m, &st, mMid) : n;
                            u32 mD = mC < n ? vex_jit_next_active_pc(m, &st, mC) : n;
                            u32 mE = mD < n ? vex_jit_next_active_pc(m, &st, mD) : n;
                            u32 mF = mE < n ? vex_jit_next_active_pc(m, &st, mE) : n;
                            u32 mG = mF < n ? vex_jit_next_active_pc(m, &st, mF) : n;
                            u32 mH = mG < n ? vex_jit_next_active_pc(m, &st, mG) : n;
                            u32 mI = mH < n ? vex_jit_next_active_pc(m, &st, mH) : n;
                            u32 mJ = mI < n ? vex_jit_next_active_pc(m, &st, mI) : n;
                            if (mJ < n &&
                                (*m).instrs[mB].op == VEX_OP_ADD_VAL &&
                                (*m).instrs[mB].dst < st.regCount && (*m).instrs[mB].a < st.regCount &&
                                (*m).instrs[mB].b < st.regCount && st.isConst[(*m).instrs[mB].b] &&
                                st.constVal[(*m).instrs[mB].b] == 1u &&
                                (*m).instrs[mB].dst != bestReg && (*m).instrs[mB].a != bestReg &&
                                (*m).instrs[mMid].op == VEX_OP_ADD_VAL &&
                                tgtSv != 0xFFFFFFFFu && st.svs[tgtSv].endPc == mMid &&
                                ((*m).instrs[mMid].a == tgt || (*m).instrs[mMid].b == tgt) &&
                                (*m).instrs[mMid].a != (*m).instrs[mMid].b &&
                                (*m).instrs[mC].op == VEX_OP_CMP_LT_VAL &&
                                (*m).instrs[mC].a == (*m).instrs[mB].dst && (*m).instrs[mC].b == bestReg &&
                                (*m).instrs[mD].op == VEX_OP_BR_IF_FALSE_VAL &&
                                (*m).instrs[mD].a == (*m).instrs[mC].dst &&
                                (*m).instrs[mE].op == VEX_OP_MOV_VAL &&
                                (*m).instrs[mE].dst == bestReg && (*m).instrs[mE].a == (*m).instrs[mB].dst &&
                                (*m).instrs[mF].op == VEX_OP_LABEL_VAL &&
                                (*m).instrs[mF].dst == (*m).instrs[mD].dst &&
                                (*m).instrs[mG].op == VEX_OP_CMP_LT_VAL &&
                                (*m).instrs[mG].a == (*m).instrs[mMid].dst && (*m).instrs[mG].b == bestReg &&
                                (*m).instrs[mH].op == VEX_OP_BR_IF_FALSE_VAL &&
                                (*m).instrs[mH].a == (*m).instrs[mG].dst &&
                                (*m).instrs[mI].op == VEX_OP_MOV_VAL &&
                                (*m).instrs[mI].dst == bestReg && (*m).instrs[mI].a == (*m).instrs[mMid].dst &&
                                (*m).instrs[mJ].op == VEX_OP_LABEL_VAL &&
                                (*m).instrs[mJ].dst == (*m).instrs[mH].dst) {
                                u16 insReg = (*m).instrs[mB].dst;
                                u16 leftReg = (*m).instrs[mB].a;
                                u16 subReg = (*m).instrs[mMid].dst;
                                u16 other = ((*m).instrs[mMid].a == tgt) ? (*m).instrs[mMid].b : (*m).instrs[mMid].a;
                                u16 c1 = (*m).instrs[mC].dst;
                                u16 c2 = (*m).instrs[mG].dst;
                                u32 l1 = (*m).instrs[mD].dst;
                                u32 l2 = (*m).instrs[mH].dst;
                                bool isMinU = (st.kinds[bestReg] == (u8) VEX_JK_UINT ||
                                               st.kinds[insReg] == (u8) VEX_JK_UINT ||
                                               (subReg < st.regCount && st.kinds[subReg] == (u8) VEX_JK_UINT));
                                bool kindsOk = (st.kinds[aboveReg] == st.kinds[leftReg] &&
                                                (st.kinds[aboveReg] == (u8) VEX_JK_UINT) == isMinU);
                                if (kindsOk && l1 < (*m).labelCount && l2 < (*m).labelCount &&
                                    st.labelRefs[l1] == 1u && st.labelRefs[l2] == 1u &&
                                    c1 < st.regCount && st.vregToSvLo[c1] != 0xFFFFFFFFu &&
                                    st.svs[st.vregToSvLo[c1]].endPc == mD &&
                                    c2 < st.regCount && st.vregToSvLo[c2] != 0xFFFFFFFFu &&
                                    st.svs[st.vregToSvLo[c2]].endPc == mH &&
                                    st.vregToSvLo[insReg] != 0xFFFFFFFFu &&
                                    st.svs[st.vregToSvLo[insReg]].endPc == mE &&
                                    subReg < st.regCount && subReg != bestReg && subReg != insReg &&
                                    other < st.regCount && other != bestReg && other != insReg &&
                                    vex_jit_is_gpr_scalar(st.kinds[subReg]) &&
                                    vex_jit_is_gpr_scalar(st.kinds[other])) {
                                    VexArm64Cond keepCond = ((*m).instrs[p2].imm == 0u) ? cc : (VexArm64Cond) ((u32) cc ^ 1u);
                                    u32 ro = vex_jit_load_vreg_gpr(b, &st, other, 9u);
                                    u32 rSub = 9u;
                                    bool subDies = (st.vregToSvLo[subReg] != 0xFFFFFFFFu &&
                                                    st.svs[st.vregToSvLo[subReg]].endPc == mI);
                                    if (subDies) {
                                        vex_a64_csinc(b, 9u, ro, ro, keepCond);
                                        rSub = 9u;
                                    } else {
                                        rSub = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[subReg], 9u);
                                        vex_a64_csinc(b, rSub, ro, ro, keepCond);
                                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[subReg], rSub);
                                    }
                                    u32 rL = vex_jit_load_vreg_gpr(b, &st, leftReg, 16u);
                                    u32 rA = vex_jit_load_vreg_gpr(b, &st, aboveReg, 10u);
                                    vex_a64_cmp_reg(b, rL, rA);
                                    vex_a64_csel(b, 16u, rL, rA, isMinU ? VEX_A64_LO : VEX_A64_LT);
                                    u32 outR = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[bestReg], 10u);
                                    vex_a64_cmp_reg(b, rSub, 16u);
                                    vex_a64_csinc(b, outR, rSub, 16u, isMinU ? VEX_A64_LS : VEX_A64_LE);
                                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[bestReg], outR);
                                    st.labelOffs[targetLbl] = vex_a64_pos(b);
                                    st.labelOffs[endLbl] = vex_a64_pos(b);
                                    st.labelOffs[l1] = vex_a64_pos(b);
                                    st.labelOffs[l2] = vex_a64_pos(b);
                                    pc = mJ;
                                    continue;
                                }
                            }
                        }
                        u32 outR = vex_jit_dst_sv_gpr(&st, tgtSv, 9u);
                        if (isZeroOne) {
                            VexArm64Cond oneCond = ((*m).instrs[p2].imm == 1u) ? cc : (VexArm64Cond) ((u32) cc ^ 1u);
                            vex_a64_cset(b, outR, oneCond);
                        } else {
                            u32 rTrue = 9u;
                            if ((*m).instrs[p2].op == VEX_OP_CONST_I64_VAL) {
                                if ((*m).instrs[p2].imm == 0u) {
                                    rTrue = 31u;
                                } else {
                                    vex_a64_mov_imm64(b, 9u, (*m).instrs[p2].imm);
                                }
                            } else {
                                rTrue = vex_jit_load_vreg_gpr(b, &st, (*m).instrs[p2].a, 9u);
                            }
                            u32 rFalse = 10u;
                            if ((*m).instrs[p5].op == VEX_OP_CONST_I64_VAL) {
                                if ((*m).instrs[p5].imm == 0u) {
                                    rFalse = 31u;
                                } else {
                                    vex_a64_mov_imm64(b, 10u, (*m).instrs[p5].imm);
                                }
                            } else {
                                rFalse = vex_jit_load_vreg_gpr(b, &st, (*m).instrs[p5].a, 10u);
                            }
                            vex_a64_csel(b, outR, rTrue, rFalse, cc);
                        }
                        vex_jit_store_sv_gpr(b, &st, tgtSv, outR);
                        st.labelOffs[targetLbl] = vex_a64_pos(b);
                        st.labelOffs[endLbl] = vex_a64_pos(b);
                        pc = p6;
                        continue;
                    }
                }
                if (p5 < n &&
                    ((*m).instrs[p2].op == VEX_OP_ADD_VAL || (*m).instrs[p2].op == VEX_OP_SUB_VAL) &&
                    (*m).instrs[p2].a == (*m).instrs[p2].dst &&
                    (*m).instrs[p3].op == VEX_OP_JMP_VAL &&
                    (*m).instrs[p4].op == VEX_OP_LABEL_VAL && (*m).instrs[p4].dst == targetLbl) {
                    u16 tgt = (*m).instrs[p2].dst;
                    u32 endLbl = (*m).instrs[p3].dst;
                    u32 qBand = n;
                    u32 qCmp = p5;
                    if ((*m).instrs[p5].op == VEX_OP_BAND_VAL) {
                        qBand = p5;
                        qCmp = vex_jit_next_active_pc(m, &st, p5);
                    }
                    u32 qBr = qCmp < n ? vex_jit_next_active_pc(m, &st, qCmp) : n;
                    u32 qOp2 = qBr < n ? vex_jit_next_active_pc(m, &st, qBr) : n;
                    u32 qLbl2 = qOp2 < n ? vex_jit_next_active_pc(m, &st, qOp2) : n;
                    u32 qEnd = qLbl2 < n ? vex_jit_next_active_pc(m, &st, qLbl2) : n;
                    if (qEnd < n && endLbl < (*m).labelCount && st.labelRefs[endLbl] == 1u &&
                        vex_jit_is_cmp_op((*m).instrs[qCmp].op) &&
                        (*m).instrs[qBr].op == VEX_OP_BR_IF_FALSE_VAL &&
                        (*m).instrs[qBr].a == (*m).instrs[qCmp].dst &&
                        ((*m).instrs[qOp2].op == VEX_OP_ADD_VAL || (*m).instrs[qOp2].op == VEX_OP_SUB_VAL) &&
                        (*m).instrs[qOp2].dst == tgt && (*m).instrs[qOp2].a == tgt &&
                        (*m).instrs[qLbl2].op == VEX_OP_LABEL_VAL && (*m).instrs[qLbl2].dst == (*m).instrs[qBr].dst &&
                        (*m).instrs[qEnd].op == VEX_OP_LABEL_VAL && (*m).instrs[qEnd].dst == endLbl) {
                        u32 lbl2 = (*m).instrs[qBr].dst;
                        u16 a2 = (*m).instrs[qCmp].a;
                        u16 b2 = (*m).instrs[qCmp].b;
                        u32 cmp2Sv = (*m).instrs[qCmp].dst < st.regCount ? st.vregToSvLo[(*m).instrs[qCmp].dst] : 0xFFFFFFFFu;
                        bool cmp2Dies = (cmp2Sv != 0xFFFFFFFFu && st.svs[cmp2Sv].endPc == qBr);
                        bool bandOk = (qBand == n);
                        if (qBand != n && (*m).instrs[qBand].dst < st.regCount) {
                            u32 bSv = st.vregToSvLo[(*m).instrs[qBand].dst];
                            bandOk = (bSv != 0xFFFFFFFFu && st.svs[bSv].endPc == qCmp &&
                                      (*m).instrs[qBand].dst == a2 && (*m).instrs[qBand].dst != b2);
                        }
                        if (cmp2Dies && bandOk && lbl2 < (*m).labelCount && st.labelRefs[lbl2] == 1u &&
                            tgt < st.regCount && vex_jit_is_gpr_scalar(st.kinds[tgt]) &&
                            a2 < st.regCount && b2 < st.regCount &&
                            st.kinds[a2] != (u8) VEX_JK_F64 && st.kinds[b2] != (u8) VEX_JK_F64 &&
                            st.kinds[a2] != (u8) VEX_JK_STR && st.kinds[b2] != (u8) VEX_JK_STR) {
                            vex_jit_load_vreg_gpr_into(b, &st, tgt, 6u);
                            vex_jit_emit_flagless_addsub(b, &st, (*m).instrs[p2].op, 7u, 6u, (*m).instrs[p2].b, 9u);
                            u32 ra1 = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                            if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                                vex_a64_cmp_imm(b, ra1, (u32) st.constVal[bOp]);
                            } else {
                                u32 rb1 = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                                vex_a64_cmp_reg(b, ra1, rb1);
                            }
                            vex_a64_cset(b, 16u, cc);
                            vex_a64_csel(b, 7u, 7u, 6u, cc);
                            u32 ra2 = 17u;
                            if (qBand != n) {
                                u32 bA = vex_jit_load_vreg_gpr(b, &st, (*m).instrs[qBand].a, 9u);
                                u32 bB = vex_jit_load_vreg_gpr(b, &st, (*m).instrs[qBand].b, 10u);
                                vex_a64_and_reg(b, 17u, bA, bB);
                            } else {
                                ra2 = vex_jit_load_vreg_gpr(b, &st, a2, 17u);
                            }
                            bool isU2 = (st.kinds[a2] == (u8) VEX_JK_UINT || st.kinds[b2] == (u8) VEX_JK_UINT);
                            VexArm64Cond cc2 = vex_jit_cmp_cond((*m).instrs[qCmp].op, isU2, false);
                            if (st.isConst[b2] && st.constVal[b2] <= 4095u) {
                                vex_a64_cmp_imm(b, ra2, (u32) st.constVal[b2]);
                            } else {
                                u32 rb2 = vex_jit_load_vreg_gpr(b, &st, b2, 10u);
                                vex_a64_cmp_reg(b, ra2, rb2);
                            }
                            vex_jit_emit_flagless_addsub(b, &st, (*m).instrs[qOp2].op, 9u, 6u, (*m).instrs[qOp2].b, 10u);
                            vex_a64_csel(b, 9u, 9u, 6u, cc2);
                            vex_a64_cmp_imm(b, 16u, 0u);
                            u32 outR = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[tgt], 9u);
                            vex_a64_csel(b, outR, 7u, 9u, VEX_A64_NE);
                            vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[tgt], outR);
                            st.labelOffs[targetLbl] = vex_a64_pos(b);
                            st.labelOffs[lbl2] = vex_a64_pos(b);
                            st.labelOffs[endLbl] = vex_a64_pos(b);
                            pc = qEnd;
                            continue;
                        }
                    }
                }
            }

            if (tmpDies && targetLbl < (*m).labelCount) {
                if (isF) {
                    u32 da = vex_jit_load_vreg_fpr(b, &st, a, 16u);
                    u32 db = vex_jit_load_vreg_fpr(b, &st, bOp, 17u);
                    vex_a64_fcmp_d(b, da, db);
                } else {
                    u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                    if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                        vex_a64_cmp_imm(b, ra, (u32) st.constVal[bOp]);
                    } else {
                        u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                        vex_a64_cmp_reg(b, ra, rb);
                    }
                }
                VexArm64Cond inv = (VexArm64Cond) ((u32) cc ^ 1u);
                u32 brIdx = vex_a64_pos(b);
                vex_a64_b_cond(b, inv, 0);
                vex_jit_add_patch(&st, brIdx, targetLbl, 1u, (u8) inv, 0u);
                pc = pc + 1u;
                continue;
            }
        }

        if (op == VEX_OP_ADD_VAL && dst < st.regCount && a < st.regCount && bOp < st.regCount &&
            st.isConst[bOp] && st.constVal[bOp] == 1u &&
            vex_jit_is_gpr_scalar(st.kinds[dst]) && vex_jit_is_gpr_scalar(st.kinds[a])) {
            u16 bestReg = dst;
            u16 aboveReg = a;
            u32 pB = vex_jit_next_active_pc(m, &st, pc);
            if (pB < n && (*m).instrs[pB].op == VEX_OP_ADD_VAL &&
                (*m).instrs[pB].dst < st.regCount && (*m).instrs[pB].a < st.regCount &&
                (*m).instrs[pB].b < st.regCount && st.isConst[(*m).instrs[pB].b] &&
                st.constVal[(*m).instrs[pB].b] == 1u &&
                vex_jit_is_gpr_scalar(st.kinds[(*m).instrs[pB].dst]) &&
                vex_jit_is_gpr_scalar(st.kinds[(*m).instrs[pB].a]) &&
                (*m).instrs[pB].dst != bestReg && (*m).instrs[pB].a != bestReg) {
                u16 insReg = (*m).instrs[pB].dst;
                u16 leftReg = (*m).instrs[pB].a;
                u32 pNext = vex_jit_next_active_pc(m, &st, pB);
                bool hasMid = false;
                u32 pMid = n;
                u32 pC = pNext;
                if (pNext < n && (*m).instrs[pNext].op == VEX_OP_ADD_VAL) {
                    hasMid = true;
                    pMid = pNext;
                    pC = vex_jit_next_active_pc(m, &st, pMid);
                }
                u32 pD = pC < n ? vex_jit_next_active_pc(m, &st, pC) : n;
                u32 pE = pD < n ? vex_jit_next_active_pc(m, &st, pD) : n;
                u32 pF = pE < n ? vex_jit_next_active_pc(m, &st, pE) : n;
                u32 pG = pF < n ? vex_jit_next_active_pc(m, &st, pF) : n;
                u32 pH = pG < n ? vex_jit_next_active_pc(m, &st, pG) : n;
                u32 pI = pH < n ? vex_jit_next_active_pc(m, &st, pH) : n;
                u32 pJ = pI < n ? vex_jit_next_active_pc(m, &st, pI) : n;
                if (pJ < n &&
                    (*m).instrs[pC].op == VEX_OP_CMP_LT_VAL &&
                    (*m).instrs[pC].a == insReg && (*m).instrs[pC].b == bestReg &&
                    (*m).instrs[pD].op == VEX_OP_BR_IF_FALSE_VAL &&
                    (*m).instrs[pD].a == (*m).instrs[pC].dst &&
                    (*m).instrs[pE].op == VEX_OP_MOV_VAL &&
                    (*m).instrs[pE].dst == bestReg && (*m).instrs[pE].a == insReg &&
                    (*m).instrs[pF].op == VEX_OP_LABEL_VAL &&
                    (*m).instrs[pF].dst == (*m).instrs[pD].dst &&
                    (*m).instrs[pG].op == VEX_OP_CMP_LT_VAL &&
                    (*m).instrs[pG].b == bestReg &&
                    (*m).instrs[pH].op == VEX_OP_BR_IF_FALSE_VAL &&
                    (*m).instrs[pH].a == (*m).instrs[pG].dst &&
                    (*m).instrs[pI].op == VEX_OP_MOV_VAL &&
                    (*m).instrs[pI].dst == bestReg && (*m).instrs[pI].a == (*m).instrs[pG].a &&
                    (*m).instrs[pJ].op == VEX_OP_LABEL_VAL &&
                    (*m).instrs[pJ].dst == (*m).instrs[pH].dst) {
                    u16 c1 = (*m).instrs[pC].dst;
                    u16 c2 = (*m).instrs[pG].dst;
                    u16 subReg = (*m).instrs[pG].a;
                    u32 l1 = (*m).instrs[pD].dst;
                    u32 l2 = (*m).instrs[pH].dst;
                    bool midOk = !hasMid ||
                                 ((*m).instrs[pMid].dst == subReg &&
                                  (*m).instrs[pMid].a < st.regCount &&
                                  (*m).instrs[pMid].b < st.regCount &&
                                  vex_jit_is_gpr_scalar(st.kinds[(*m).instrs[pMid].a]) &&
                                  vex_jit_is_gpr_scalar(st.kinds[(*m).instrs[pMid].b]) &&
                                  (*m).instrs[pMid].a != bestReg && (*m).instrs[pMid].a != insReg &&
                                  (*m).instrs[pMid].b != bestReg && (*m).instrs[pMid].b != insReg);
                    bool isU = (st.kinds[bestReg] == (u8) VEX_JK_UINT ||
                                st.kinds[insReg] == (u8) VEX_JK_UINT ||
                                (subReg < st.regCount && st.kinds[subReg] == (u8) VEX_JK_UINT));
                    bool kindsOk = (st.kinds[aboveReg] == st.kinds[leftReg] &&
                                    (st.kinds[aboveReg] == (u8) VEX_JK_UINT) == isU);
                    if (midOk && kindsOk && l1 < (*m).labelCount && l2 < (*m).labelCount &&
                        st.labelRefs[l1] == 1u && st.labelRefs[l2] == 1u &&
                        c1 < st.regCount && st.vregToSvLo[c1] != 0xFFFFFFFFu &&
                        st.svs[st.vregToSvLo[c1]].endPc == pD &&
                        c2 < st.regCount && st.vregToSvLo[c2] != 0xFFFFFFFFu &&
                        st.svs[st.vregToSvLo[c2]].endPc == pH &&
                        st.vregToSvLo[insReg] != 0xFFFFFFFFu &&
                        st.svs[st.vregToSvLo[insReg]].endPc == pE &&
                        subReg < st.regCount && subReg != bestReg && subReg != insReg &&
                        vex_jit_is_gpr_scalar(st.kinds[subReg])) {
                        u32 rL = vex_jit_load_vreg_gpr(b, &st, leftReg, 9u);
                        u32 rA = vex_jit_load_vreg_gpr(b, &st, aboveReg, 10u);
                        vex_a64_cmp_reg(b, rL, rA);
                        vex_a64_csel(b, 16u, rL, rA, isU ? VEX_A64_LO : VEX_A64_LT);
                        u32 rSub = 9u;
                        if (hasMid) {
                            const VexVmInstr *mins = &(*m).instrs[pMid];
                            u32 rMx = vex_jit_load_vreg_gpr(b, &st, (*mins).a, 9u);
                            u32 rMy = vex_jit_load_vreg_gpr(b, &st, (*mins).b, 10u);
                            bool subDies = (st.vregToSvLo[subReg] != 0xFFFFFFFFu &&
                                            st.svs[st.vregToSvLo[subReg]].endPc == pI);
                            if (subDies) {
                                vex_a64_add_reg(b, 9u, rMx, rMy);
                                rSub = 9u;
                            } else {
                                rSub = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[subReg], 9u);
                                vex_a64_add_reg(b, rSub, rMx, rMy);
                                vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[subReg], rSub);
                            }
                        } else {
                            rSub = vex_jit_load_vreg_gpr(b, &st, subReg, 9u);
                        }
                        u32 outR = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[bestReg], 10u);
                        vex_a64_cmp_reg(b, rSub, 16u);
                        vex_a64_csinc(b, outR, rSub, 16u, isU ? VEX_A64_LS : VEX_A64_LE);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[bestReg], outR);
                        st.labelOffs[l1] = vex_a64_pos(b);
                        st.labelOffs[l2] = vex_a64_pos(b);
                        pc = pJ;
                        continue;
                    }
                }
            }
        }

        const char * locFile = (*unit).sourceFilename ? (*unit).sourceFilename : ((*unit).className ? (*unit).className : "<vexc>");
        u32 locLine = pc + 1u;
        vex_vm_method_loc(unit, origM, pc, locFile, &locFile, &locLine, nullptr);

        switch (op) {
            case VEX_OP_CONST_I64_VAL:
                if (dst < st.regCount && !st.isDeadConst[dst]) {
                    u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_mov_imm64(b, dr, imm);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_CONST_F64_VAL:
                if (dst < st.regCount) {
                    vex_a64_mov_imm64(b, 9u, imm);
                    vex_a64_fmov_d_x(b, 16u, 9u);
                    vex_jit_store_vreg_fpr(b, &st, dst, 16u);
                }
                break;

            case VEX_OP_CONST_STR_VAL:
                if (dst < st.regCount) {
                    const char * s = vex_jit_name_str(unit, a);
                    u64 slen = (unit && (u32) a < (*unit).nameCount && (*unit).names[a].text)
                                   ? (u64) (*unit).names[a].len
                                   : 0u;
                    u64 addr = 0u;
                    memcpy(&addr, &s, sizeof(addr));
                    u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_mov_imm64(b, dr, addr);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    if (st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                        u32 drHi = vex_jit_dst_sv_gpr(&st, st.vregToSvHi[dst], 10u);
                        vex_a64_mov_imm64(b, drHi, slen);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvHi[dst], drHi);
                    }
                }
                break;

            case VEX_OP_CONST_BOOL_VAL:
                if (dst < st.regCount && !st.isDeadConst[dst]) {
                    u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_movz(b, dr, (u16) ((a != 0u || imm != 0u) ? 1u : 0u), 0u);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_CONST_NULL_VAL:
                if (dst < st.regCount) {
                    u8 k = st.kinds[dst];
                    if (k == (u8) VEX_JK_WIDE) {
                        u32 off = st.vregWideOff[dst];
                        vex_a64_mov_imm64(b, 17u, (u64) off);
                        vex_a64_add_reg(b, 17u, 31u, 17u);
                        vex_a64_stp_off(b, 31u, 31u, 17u, 0);
                        vex_a64_stp_off(b, 31u, 31u, 17u, 16);
                    } else if (vex_jit_is_pair_kind(k)) {
                        vex_a64_movz(b, 9u, 0u, 0u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 9u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvHi[dst], 9u);
                    } else if (k == (u8) VEX_JK_F64) {
                        vex_a64_movz(b, 9u, 0u, 0u);
                        vex_a64_fmov_d_x(b, 16u, 9u);
                        vex_jit_store_vreg_fpr(b, &st, dst, 16u);
                    } else {
                        vex_a64_movz(b, 9u, 0u, 0u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 9u);
                    }
                }
                break;

            case VEX_OP_CONST_FN_VAL:
                if (dst < st.regCount) {
                    vex_a64_ldr_w(b, 9u, 19u, (u32) offsetof(VexVmThread, curDynSlotPlus));
                    vex_a64_lsl_imm(b, 9u, 9u, 32u);
                    vex_a64_mov_imm64(b, 10u, (u64) ((*ins).b + 1u));
                    vex_a64_orr_reg(b, 9u, 9u, 10u);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 9u);
                }
                break;

            case VEX_OP_MOV_VAL:
                if (dst < st.regCount && a < st.regCount) {
                    u8 k = st.kinds[dst];
                    if (k == (u8) VEX_JK_WIDE) {
                        vex_a64_mov_imm64(b, 16u, (u64) st.vregWideOff[a]);
                        vex_a64_add_reg(b, 16u, 31u, 16u);
                        vex_a64_mov_imm64(b, 17u, (u64) st.vregWideOff[dst]);
                        vex_a64_add_reg(b, 17u, 31u, 17u);
                        vex_a64_ldp_off(b, 9u, 10u, 16u, 0);
                        vex_a64_stp_off(b, 9u, 10u, 17u, 0);
                        vex_a64_ldp_off(b, 9u, 10u, 16u, 16);
                        vex_a64_stp_off(b, 9u, 10u, 17u, 16);
                    } else if (vex_jit_is_pair_kind(k)) {
                        u32 lo = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[a], 9u);
                        u32 hi = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[a], 10u);
                        vex_a64_mov_reg(b, 9u, lo);
                        vex_a64_mov_reg(b, 10u, hi);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 9u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvHi[dst], 10u);
                    } else if (k == (u8) VEX_JK_F64) {
                        u32 da = vex_jit_load_vreg_fpr(b, &st, a, 16u);
                        vex_jit_store_vreg_fpr(b, &st, dst, da);
                    } else {
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        vex_jit_load_vreg_gpr_into(b, &st, a, dr);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_ADD_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount) {
                    if (st.kinds[dst] == (u8) VEX_JK_F64 || st.kinds[a] == (u8) VEX_JK_F64) {
                        u32 da = vex_jit_load_vreg_fpr(b, &st, a, 16u);
                        u32 db = vex_jit_load_vreg_fpr(b, &st, bOp, 17u);
                        vex_a64_fadd_d(b, 18u, da, db);
                        vex_jit_store_vreg_fpr(b, &st, dst, 18u);
                    } else {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                            vex_a64_add_imm(b, dr, ra, (u32) st.constVal[bOp]);
                        } else {
                            u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                            vex_a64_add_reg(b, dr, ra, rb);
                        }
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_SUB_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount) {
                    if (st.kinds[dst] == (u8) VEX_JK_F64 || st.kinds[a] == (u8) VEX_JK_F64) {
                        u32 da = vex_jit_load_vreg_fpr(b, &st, a, 16u);
                        u32 db = vex_jit_load_vreg_fpr(b, &st, bOp, 17u);
                        vex_a64_fsub_d(b, 18u, da, db);
                        vex_jit_store_vreg_fpr(b, &st, dst, 18u);
                    } else {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                            vex_a64_sub_imm(b, dr, ra, (u32) st.constVal[bOp]);
                        } else {
                            u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                            vex_a64_sub_reg(b, dr, ra, rb);
                        }
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_MUL_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount) {
                    if (vex_jit_reg_is_fix64(unit, origM, dst) || vex_jit_reg_is_fix64(unit, origM, a)) {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_mul(b, 16u, ra, rb);
                        vex_a64_smulh(b, 17u, ra, rb);
                        vex_a64_extr(b, dr, 17u, 16u, 32u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    } else if (st.kinds[dst] == (u8) VEX_JK_F64 || st.kinds[a] == (u8) VEX_JK_F64) {
                        u32 da = vex_jit_load_vreg_fpr(b, &st, a, 16u);
                        u32 db = vex_jit_load_vreg_fpr(b, &st, bOp, 17u);
                        vex_a64_fmul_d(b, 18u, da, db);
                        vex_jit_store_vreg_fpr(b, &st, dst, 18u);
                    } else {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_mul(b, dr, ra, rb);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_DIV_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount) {
                    bool needChk = ((fl & VEX_CIFLAG_PROVED_DIV) == 0u) || ((fl & VEX_CIFLAG_ASSERT_TRAPPED) != 0u);
                    if (vex_jit_reg_is_fix64(unit, origM, dst) || vex_jit_reg_is_fix64(unit, origM, a)) {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                        u64 fnAddr = 0u;
                        i64 (*fnPtr)(VexVmThread *, i64, i64, u32) = vex_jit_rt_fix64_div;
                        memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                        vex_a64_mov_reg(b, 0u, 19u);
                        vex_a64_mov_reg(b, 1u, ra);
                        vex_a64_mov_reg(b, 2u, rb);
                        vex_a64_mov_imm64(b, 3u, (u64) locLine);
                        vex_jit_emit_call_c(b, fnAddr);
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_mov_reg(b, dr, 0u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    } else if (st.kinds[dst] == (u8) VEX_JK_F64 || st.kinds[a] == (u8) VEX_JK_F64) {
                        u32 da = vex_jit_load_vreg_fpr(b, &st, a, 16u);
                        u32 db = vex_jit_load_vreg_fpr(b, &st, bOp, 17u);
                        if (!needChk) {
                            vex_a64_fdiv_d(b, 18u, da, db);
                            vex_jit_store_vreg_fpr(b, &st, dst, 18u);
                        } else {
                            u64 fnAddr = 0u;
                            f64 (*fnPtr)(VexVmThread *, f64, f64, u32) = vex_jit_rt_checked_div_f64;
                            memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                            vex_a64_fmov_d_d(b, 0u, da);
                            vex_a64_fmov_d_d(b, 1u, db);
                            vex_a64_mov_reg(b, 0u, 19u);
                            vex_a64_mov_imm64(b, 1u, (u64) locLine);
                            vex_jit_emit_call_c(b, fnAddr);
                            vex_jit_store_vreg_fpr(b, &st, dst, 0u);
                        }
                    } else if (!needChk) {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        if (st.kinds[dst] == (u8) VEX_JK_UINT) {
                            vex_a64_udiv(b, dr, ra, rb);
                        } else {
                            vex_a64_sdiv(b, dr, ra, rb);
                        }
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    } else {
                        vex_a64_mov_reg(b, 0u, 19u);
                        vex_jit_load_vreg_gpr_into(b, &st, a, 1u);
                        vex_jit_load_vreg_gpr_into(b, &st, bOp, 2u);
                        vex_a64_mov_imm64(b, 3u, (u64) locLine);
                        u64 fnAddr = 0u;
                        if (st.kinds[dst] == (u8) VEX_JK_UINT) {
                            u64 (*fnPtr)(VexVmThread *, u64, u64, u32) = vex_jit_rt_checked_div_u64;
                            memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                        } else {
                            i64 (*fnPtr)(VexVmThread *, i64, i64, u32) = vex_jit_rt_checked_div_i64;
                            memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                        }
                        vex_jit_emit_call_c(b, fnAddr);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 0u);
                    }
                }
                break;

            case VEX_OP_MOD_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount) {
                    bool needChk = ((fl & VEX_CIFLAG_PROVED_DIV) == 0u) || ((fl & VEX_CIFLAG_ASSERT_TRAPPED) != 0u);
                    if (!needChk) {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                        if (st.kinds[dst] == (u8) VEX_JK_UINT) {
                            vex_a64_udiv(b, 16u, ra, rb);
                        } else {
                            vex_a64_sdiv(b, 16u, ra, rb);
                        }
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_msub(b, dr, 16u, rb, ra);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    } else {
                        vex_a64_mov_reg(b, 0u, 19u);
                        vex_jit_load_vreg_gpr_into(b, &st, a, 1u);
                        vex_jit_load_vreg_gpr_into(b, &st, bOp, 2u);
                        vex_a64_mov_imm64(b, 3u, (u64) locLine);
                        u64 fnAddr = 0u;
                        if (st.kinds[dst] == (u8) VEX_JK_UINT) {
                            u64 (*fnPtr)(VexVmThread *, u64, u64, u32) = vex_jit_rt_checked_mod_u64;
                            memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                        } else {
                            i64 (*fnPtr)(VexVmThread *, i64, i64, u32) = vex_jit_rt_checked_mod_i64;
                            memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                        }
                        vex_jit_emit_call_c(b, fnAddr);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 0u);
                    }
                }
                break;

            case VEX_OP_BAND_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount) {
                    u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                    u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                    u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_and_reg(b, dr, ra, rb);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_BOR_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount) {
                    u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                    u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                    u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_orr_reg(b, dr, ra, rb);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_BXOR_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount) {
                    u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                    u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                    u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_eor_reg(b, dr, ra, rb);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_SHL_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount) {
                    u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                    if (st.isConst[bOp] && st.constVal[bOp] < 64u) {
                        u32 sh = (u32) st.constVal[bOp];
                        u32 nxt = vex_jit_next_active_pc(m, &st, pc);
                        u32 dSv = st.vregToSvLo[dst];
                        if (nxt < n && (*m).instrs[nxt].op == VEX_OP_BOR_VAL &&
                            dSv != 0xFFFFFFFFu && st.svs[dSv].endPc == nxt &&
                            ((*m).instrs[nxt].a == dst || (*m).instrs[nxt].b == dst) &&
                            (*m).instrs[nxt].a != (*m).instrs[nxt].b &&
                            (*m).instrs[nxt].dst < st.regCount) {
                            u16 other = ((*m).instrs[nxt].a == dst) ? (*m).instrs[nxt].b : (*m).instrs[nxt].a;
                            u16 fdst = (*m).instrs[nxt].dst;
                            if (other < st.regCount) {
                                u32 ro = vex_jit_load_vreg_gpr(b, &st, other, 10u);
                                u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[fdst], 9u);
                                vex_a64_orr_lsl(b, dr, ro, ra, sh);
                                vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[fdst], dr);
                                pc = nxt;
                                break;
                            }
                        }
                        u32 dr = vex_jit_dst_sv_gpr(&st, dSv, 9u);
                        vex_a64_lsl_imm(b, dr, ra, sh);
                        vex_jit_store_sv_gpr(b, &st, dSv, dr);
                    } else {
                        u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_lslv(b, dr, ra, rb);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_SHR_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount) {
                    u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                    u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                    if (st.kinds[dst] == (u8) VEX_JK_UINT && st.isConst[bOp] && st.constVal[bOp] < 64u) {
                        vex_a64_lsr_imm(b, dr, ra, (u32) st.constVal[bOp]);
                    } else {
                        u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                        if (st.kinds[dst] == (u8) VEX_JK_UINT) {
                            vex_a64_lsrv(b, dr, ra, rb);
                        } else {
                            vex_a64_asrv(b, dr, ra, rb);
                        }
                    }
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_NEG_VAL:
                if (dst < st.regCount && a < st.regCount) {
                    if (st.kinds[dst] == (u8) VEX_JK_F64 || st.kinds[a] == (u8) VEX_JK_F64) {
                        u32 da = vex_jit_load_vreg_fpr(b, &st, a, 16u);
                        vex_a64_fneg_d(b, 17u, da);
                        vex_jit_store_vreg_fpr(b, &st, dst, 17u);
                    } else {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_neg(b, dr, ra);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_NOT_VAL:
                if (dst < st.regCount && a < st.regCount) {
                    u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                    u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_cmp_imm(b, ra, 0u);
                    vex_a64_cset(b, dr, VEX_A64_EQ);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_BNOT_VAL:
                if (dst < st.regCount && a < st.regCount) {
                    u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                    u32 nxt = vex_jit_next_active_pc(m, &st, pc);
                    u32 dSv = st.vregToSvLo[dst];
                    if (nxt < n && (*m).instrs[nxt].op == VEX_OP_BOR_VAL &&
                        dSv != 0xFFFFFFFFu && st.svs[dSv].endPc == nxt &&
                        ((*m).instrs[nxt].a == dst || (*m).instrs[nxt].b == dst) &&
                        (*m).instrs[nxt].a != (*m).instrs[nxt].b &&
                        (*m).instrs[nxt].dst < st.regCount) {
                        u16 other = ((*m).instrs[nxt].a == dst) ? (*m).instrs[nxt].b : (*m).instrs[nxt].a;
                        u16 fdst = (*m).instrs[nxt].dst;
                        if (other < st.regCount) {
                            u32 ro = vex_jit_load_vreg_gpr(b, &st, other, 10u);
                            u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[fdst], 9u);
                            vex_a64_orn_reg(b, dr, ro, ra);
                            vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[fdst], dr);
                            pc = nxt;
                            break;
                        }
                    }
                    u32 dr = vex_jit_dst_sv_gpr(&st, dSv, 9u);
                    vex_a64_mvn_reg(b, dr, ra);
                    vex_jit_store_sv_gpr(b, &st, dSv, dr);
                }
                break;

            case VEX_OP_CMP_EQ_VAL:
            case VEX_OP_CMP_NEQ_VAL:
            case VEX_OP_CMP_LT_VAL:
            case VEX_OP_CMP_LTE_VAL:
            case VEX_OP_CMP_GT_VAL:
            case VEX_OP_CMP_GTE_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount) {
                    if ((op == VEX_OP_CMP_EQ_VAL || op == VEX_OP_CMP_NEQ_VAL) &&
                        st.kinds[a] == (u8) VEX_JK_STR) {
                        u64 fnAddr = 0u;
                        u64 (*fnPtr)(const char *, u64, const char *, u64) = vex_jit_rt_streq;
                        memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                        u32 aLo = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[a], 9u);
                        if (aLo != 9u) {
                            vex_a64_mov_reg(b, 9u, aLo);
                        }
                        u32 aHi = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[a], 10u);
                        if (aHi != 10u) {
                            vex_a64_mov_reg(b, 10u, aHi);
                        }
                        u32 bLo = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[bOp], 16u);
                        if (bLo != 16u) {
                            vex_a64_mov_reg(b, 16u, bLo);
                        }
                        u32 bHi = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[bOp], 17u);
                        if (bHi != 17u) {
                            vex_a64_mov_reg(b, 17u, bHi);
                        }
                        vex_a64_mov_reg(b, 0u, 9u);
                        vex_a64_mov_reg(b, 1u, 10u);
                        vex_a64_mov_reg(b, 2u, 16u);
                        vex_a64_mov_reg(b, 3u, 17u);
                        vex_jit_emit_call_c(b, fnAddr);
                        if (op == VEX_OP_CMP_NEQ_VAL) {
                            vex_a64_cmp_imm(b, 0u, 0u);
                            vex_a64_cset(b, 0u, VEX_A64_EQ);
                        }
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 0u);
                    } else if (st.kinds[a] == (u8) VEX_JK_F64 || st.kinds[bOp] == (u8) VEX_JK_F64) {
                        u32 da = vex_jit_load_vreg_fpr(b, &st, a, 16u);
                        u32 db = vex_jit_load_vreg_fpr(b, &st, bOp, 17u);
                        vex_a64_fcmp_d(b, da, db);
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_cset(b, dr, vex_jit_cmp_cond(op, false, true));
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    } else {
                        bool isU = (st.kinds[a] == (u8) VEX_JK_UINT || st.kinds[bOp] == (u8) VEX_JK_UINT);
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                            vex_a64_cmp_imm(b, ra, (u32) st.constVal[bOp]);
                        } else {
                            u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                            vex_a64_cmp_reg(b, ra, rb);
                        }
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_cset(b, dr, vex_jit_cmp_cond(op, isU, false));
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_AND_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount) {
                    u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                    u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                    u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_cmp_imm(b, ra, 0u);
                    vex_a64_cset(b, 9u, VEX_A64_NE);
                    vex_a64_cmp_imm(b, rb, 0u);
                    vex_a64_cset(b, 10u, VEX_A64_NE);
                    vex_a64_and_reg(b, dr, 9u, 10u);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_OR_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount) {
                    u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                    u32 rb = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                    u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_orr_reg(b, 9u, ra, rb);
                    vex_a64_cmp_imm(b, 9u, 0u);
                    vex_a64_cset(b, dr, VEX_A64_NE);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_CAST_VAL:
                if (dst < st.regCount && a < st.regCount && !st.isDeadConst[dst]) {
                    const char * dt = (*m).regTypes ? vex_jit_name_str(unit, (*m).regTypes[dst].typeIdx) : "i64";
                    const char * srcT = (*m).regTypes ? vex_jit_name_str(unit, (*m).regTypes[a].typeIdx) : "i64";
                    bool dstQ = vex_cstr_eq(dt, "fix64");
                    bool srcQ = vex_cstr_eq(srcT, "fix64");
                    u8 dk = st.kinds[dst];
                    u8 sk = st.kinds[a];
                    if (dstQ && !srcQ && sk == (u8) VEX_JK_F64) {
                        u32 da = vex_jit_load_vreg_fpr(b, &st, a, 16u);
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_fcvtzs_x_d_fbits(b, dr, da, 32u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    } else if (dstQ && !srcQ && vex_jit_is_gpr_scalar(sk)) {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_lsl_imm64(b, dr, ra, 32u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    } else if (srcQ && !dstQ && dk == (u8) VEX_JK_F64) {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        vex_a64_scvtf_d_x_fbits(b, 16u, ra, 32u);
                        if (vex_cstr_eq(dt, "f32")) {
                            vex_a64_fcvt_s_d(b, 16u, 16u);
                            vex_a64_fcvt_d_s(b, 16u, 16u);
                        }
                        vex_jit_store_vreg_fpr(b, &st, dst, 16u);
                    } else if (srcQ && !dstQ && vex_jit_is_gpr_scalar(dk)) {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        if (vex_cstr_eq(dt, "bool")) {
                            vex_a64_cmp_imm(b, ra, 0u);
                            vex_a64_cset(b, dr, VEX_A64_NE);
                        } else {
                            vex_a64_asr_imm(b, dr, ra, 32u);
                        }
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    } else if (dk == (u8) VEX_JK_F64) {
                        u32 da = vex_jit_load_vreg_fpr(b, &st, a, 16u);
                        if (vex_cstr_eq(dt, "f32")) {
                            vex_a64_fcvt_s_d(b, 16u, da);
                            vex_a64_fcvt_d_s(b, 16u, 16u);
                            da = 16u;
                        }
                        vex_jit_store_vreg_fpr(b, &st, dst, da);
                    } else if (sk == (u8) VEX_JK_F64) {
                        u32 da = vex_jit_load_vreg_fpr(b, &st, a, 16u);
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        if (vex_cstr_eq(dt, "bool")) {
                            vex_a64_movz(b, 16u, 0u, 0u);
                            vex_a64_fmov_d_x(b, 17u, 16u);
                            vex_a64_fcmp_d(b, da, 17u);
                            vex_a64_cset(b, dr, VEX_A64_NE);
                        } else if (dk == (u8) VEX_JK_UINT) {
                            vex_a64_fcvtzu_x_d(b, dr, da);
                        } else {
                            vex_a64_fcvtzs_x_d(b, dr, da);
                        }
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    } else if (vex_jit_is_gpr_scalar(dk) && vex_jit_is_gpr_scalar(sk)) {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        if (vex_cstr_eq(dt, "i8")) {
                            vex_a64_sxtb(b, dr, ra);
                        } else if (vex_cstr_eq(dt, "i16")) {
                            vex_a64_sxth(b, dr, ra);
                        } else if (vex_cstr_eq(dt, "i32")) {
                            vex_a64_sxtw(b, dr, ra);
                        } else if (vex_cstr_eq(dt, "bit1")) {
                            vex_a64_movz(b, 16u, 1u, 0u);
                            vex_a64_and_reg(b, dr, ra, 16u);
                        } else if (vex_cstr_eq(dt, "bit2")) {
                            vex_a64_movz(b, 16u, 3u, 0u);
                            vex_a64_and_reg(b, dr, ra, 16u);
                        } else if (vex_cstr_eq(dt, "bit4")) {
                            vex_a64_movz(b, 16u, 15u, 0u);
                            vex_a64_and_reg(b, dr, ra, 16u);
                        } else if (vex_cstr_eq(dt, "u8") || vex_cstr_eq(dt, "utf8") || vex_cstr_eq(dt, "bit8")) {
                            vex_a64_uxtb(b, dr, ra);
                        } else if (vex_cstr_eq(dt, "u16") || vex_cstr_eq(dt, "bit16")) {
                            vex_a64_uxth(b, dr, ra);
                        } else if (vex_cstr_eq(dt, "u32") || vex_cstr_eq(dt, "bit32") || vex_cstr_eq(dt, "rgba8")) {
                            vex_a64_uxtw(b, dr, ra);
                        } else if (vex_cstr_eq(dt, "bool")) {
                            vex_a64_cmp_imm(b, ra, 0u);
                            vex_a64_cset(b, dr, VEX_A64_NE);
                        } else {
                            vex_a64_mov_reg(b, dr, ra);
                        }
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    } else {
                        vex_a64_mov_imm64(b, 16u, (u64) st.tmpValOff);
                        vex_a64_add_reg(b, 16u, 31u, 16u);
                        vex_jit_pack_vreg_to_val(b, &st, a, 16u);
                        vex_a64_mov_imm64(b, 17u, (u64) (st.tmpValOff + sizeof(VexVmVal)));
                        vex_a64_add_reg(b, 17u, 31u, 17u);
                        u64 fnAddr = 0u;
                        fn (*fnPtr)(VexVmThread *, const VexVmMethod *, u16, u16, const VexVmVal *, VexVmVal *) = vex_jit_rt_do_cast;
                        memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                        u64 cmAddr = 0u;
                        memcpy(&cmAddr, &origM, sizeof(cmAddr));
                        vex_a64_mov_reg(b, 0u, 19u);
                        vex_a64_mov_imm64(b, 1u, cmAddr);
                        vex_a64_movz(b, 2u, dst, 0u);
                        vex_a64_movz(b, 3u, a, 0u);
                        vex_a64_mov_reg(b, 4u, 16u);
                        vex_a64_mov_reg(b, 5u, 17u);
                        vex_jit_emit_call_c(b, fnAddr);
                        vex_a64_mov_imm64(b, 17u, (u64) (st.tmpValOff + sizeof(VexVmVal)));
                        vex_a64_add_reg(b, 17u, 31u, 17u);
                        vex_jit_unpack_val_to_vreg(b, &st, dst, 17u);
                    }
                }
                break;

            case VEX_OP_BITCAST_VAL:
                if (dst < st.regCount && a < st.regCount) {
                    if (st.kinds[dst] == (u8) VEX_JK_F64 && st.kinds[a] != (u8) VEX_JK_F64) {
                        u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                        vex_a64_fmov_d_x(b, 16u, ra);
                        vex_jit_store_vreg_fpr(b, &st, dst, 16u);
                    } else if (st.kinds[dst] != (u8) VEX_JK_F64 && st.kinds[a] == (u8) VEX_JK_F64) {
                        u32 da = vex_jit_load_vreg_fpr(b, &st, a, 16u);
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_fmov_x_d(b, dr, da);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    } else {
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        vex_jit_load_vreg_gpr_into(b, &st, a, dr);
                        const char * dt = (*m).regTypes ? vex_jit_name_str(unit, (*m).regTypes[dst].typeIdx) : "i64";
                        if (vex_cstr_eq(dt, "bit1")) {
                            vex_a64_movz(b, 16u, 1u, 0u);
                            vex_a64_and_reg(b, dr, dr, 16u);
                        } else if (vex_cstr_eq(dt, "bit2")) {
                            vex_a64_movz(b, 16u, 3u, 0u);
                            vex_a64_and_reg(b, dr, dr, 16u);
                        } else if (vex_cstr_eq(dt, "bit4")) {
                            vex_a64_movz(b, 16u, 15u, 0u);
                            vex_a64_and_reg(b, dr, dr, 16u);
                        }
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_ALLOC_OBJ_VAL:
                if (dst < st.regCount) {
                    bytes sz = imm > 0u ? (bytes) imm : (bytes) (*unit).structSize;
                    if (sz == 0u) {
                        sz = 8u;
                    }
                    u64 fnAddr = 0u;
                    fn (*fnPtr)(VexVmThread *, u64, u64, u64 *, void **) = vex_jit_rt_alloc_obj;
                    memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                    vex_a64_mov_imm64(b, 16u, (u64) st.tmpValOff);
                    vex_a64_add_reg(b, 16u, 31u, 16u);
                    const char *allocTn = vex_jit_name_str(unit, a);
                    if (!allocTn || allocTn[0] == '\0') {
                        allocTn = (*unit).className ? (*unit).className : "";
                    }
                    u16 tag16 = vex_jit_class_tag16(allocTn);
                    vex_a64_mov_reg(b, 0u, 19u);
                    vex_a64_mov_imm64(b, 1u, (u64) tag16);
                    vex_a64_mov_imm64(b, 2u, (u64) sz);
                    vex_a64_mov_reg(b, 3u, 16u);
                    vex_a64_add_imm(b, 4u, 16u, 8u);
                    vex_jit_emit_call_c(b, fnAddr);
                    vex_a64_mov_imm64(b, 16u, (u64) st.tmpValOff);
                    vex_a64_add_reg(b, 16u, 31u, 16u);
                    vex_a64_ldr_x(b, 9u, 16u, 0u);
                    vex_a64_ldr_x(b, 10u, 16u, 8u);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 9u);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvHi[dst], 10u);
                }
                break;

            case VEX_OP_ALLOC_SLICE_VAL:
                if (dst < st.regCount && bOp < st.regCount) {
                    if (st.stackSlice[dst]) {
                        u32 sOff = st.stackSliceOff[dst];
                        if (sOff <= 4095u) {
                            vex_a64_add_imm(b, 16u, 31u, sOff);
                        } else {
                            vex_a64_mov_imm64(b, 16u, (u64) sOff);
                            vex_a64_add_reg(b, 16u, 31u, 16u);
                        }
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 16u);
                        vex_jit_load_vreg_gpr_into(b, &st, bOp, 9u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvHi[dst], 9u);
                        vex_a64_mov_imm64(b, 17u, (u64) st.stackSliceBytes[dst]);
                        u32 zeroLoopPos = vex_a64_pos(b);
                        vex_a64_stp_off(b, 31u, 31u, 16u, 0);
                        vex_a64_stp_off(b, 31u, 31u, 16u, 16);
                        vex_a64_add_imm(b, 16u, 16u, 32u);
                        vex_a64_sub_imm(b, 17u, 17u, 32u);
                        i32 backOff = (i32) zeroLoopPos - (i32) vex_a64_pos(b);
                        vex_a64_cbnz(b, 17u, backOff);
                    } else {
                        bytes esz = vex_vm_elem_size_for_reg(unit, m, dst, c);
                        u64 fnAddr = 0u;
                        void *(*fnPtr)(VexVmThread *, u64, i64, const char *, u32) = vex_jit_rt_alloc_slice;
                        memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                        const char * src = locFile;
                        u64 srcAddr = 0u;
                        memcpy(&srcAddr, &src, sizeof(srcAddr));
                        vex_jit_load_vreg_gpr_into(b, &st, bOp, 2u);
                        vex_a64_mov_reg(b, 0u, 19u);
                        vex_a64_mov_imm64(b, 1u, (u64) esz);
                        vex_a64_mov_imm64(b, 3u, srcAddr);
                        vex_a64_mov_imm64(b, 4u, (u64) locLine);
                        vex_jit_emit_call_c(b, fnAddr);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 0u);
                        vex_jit_load_vreg_gpr_into(b, &st, bOp, 9u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvHi[dst], 9u);
                    }
                }
                break;

            case VEX_OP_DECONSTRUCT_VAL:
                if (a < st.regCount) {
                    u16 kind = bOp;
                    if (kind == VEX_DECON_OBJ) {
                        u64 fnAddr = 0u;
                        fn (*fnPtr)(VexVmThread *, u64 *, void **, u32) = vex_jit_rt_free_obj;
                        memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                        vex_a64_mov_imm64(b, 16u, (u64) st.tmpValOff);
                        vex_a64_add_reg(b, 16u, 31u, 16u);
                        u32 idR = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[a], 9u);
                        u32 ptrR = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[a], 10u);
                        vex_a64_stp_off(b, idR, ptrR, 16u, 0);
                        vex_a64_mov_reg(b, 0u, 19u);
                        vex_a64_mov_reg(b, 1u, 16u);
                        vex_a64_add_imm(b, 2u, 16u, 8u);
                        vex_a64_mov_imm64(b, 3u, (u64) locLine);
                        vex_jit_emit_call_c(b, fnAddr);
                        vex_a64_mov_imm64(b, 16u, (u64) st.tmpValOff);
                        vex_a64_add_reg(b, 16u, 31u, 16u);
                        vex_a64_ldr_x(b, 9u, 16u, 0u);
                        vex_a64_ldr_x(b, 10u, 16u, 8u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[a], 9u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvHi[a], 10u);
                    } else if (kind == VEX_DECON_SLICE) {
                        if (!st.stackSlice[a]) {
                            u64 fnAddr = 0u;
                            fn (*fnPtr)(VexVmThread *, void *, u32) = vex_jit_rt_free_slice;
                            memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                            vex_a64_mov_reg(b, 0u, 19u);
                            u32 ptrR = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[a], 1u);
                            vex_a64_mov_reg(b, 1u, ptrR);
                            vex_a64_mov_imm64(b, 2u, (u64) locLine);
                            vex_jit_emit_call_c(b, fnAddr);
                        }
                        vex_a64_movz(b, 9u, 0u, 0u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[a], 9u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvHi[a], 9u);
                    } else if (kind == VEX_DECON_STRING) {
                        u64 fnAddr = 0u;
                        fn (*fnPtr)(VexVmThread *, const char *, u64, u32) = vex_jit_rt_free_string;
                        memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                        u32 ptrR = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[a], 9u);
                        u32 lenR = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[a], 10u);
                        vex_a64_mov_reg(b, 0u, 19u);
                        vex_a64_mov_reg(b, 1u, ptrR);
                        vex_a64_mov_reg(b, 2u, lenR);
                        vex_a64_mov_imm64(b, 3u, (u64) locLine);
                        vex_jit_emit_call_c(b, fnAddr);
                        vex_a64_movz(b, 9u, 0u, 0u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[a], 9u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvHi[a], 9u);
                    } else if (kind == VEX_DECON_PAGED) {
                        u64 fnAddr = 0u;
                        fn (*fnPtr)(u64) = vex_jit_rt_free_paged;
                        memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                        vex_jit_load_vreg_gpr_into(b, &st, a, 0u);
                        vex_jit_emit_call_c(b, fnAddr);
                        vex_a64_movz(b, 9u, 0u, 0u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[a], 9u);
                    } else if (kind == VEX_DECON_SECURE || kind == VEX_DECON_TRANSIENT) {
                        u64 fnAddr = 0u;
                        fn (*fnPtr)(u64, u64) = vex_jit_rt_secure_free;
                        memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                        vex_jit_load_vreg_gpr_into(b, &st, a, 0u);
                        vex_a64_movz(b, 1u, (u16) (kind == VEX_DECON_TRANSIENT ? 1u : 0u), 0u);
                        vex_jit_emit_call_c(b, fnAddr);
                        vex_a64_movz(b, 9u, 0u, 0u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[a], 9u);
                    }
                }
                break;

            case VEX_OP_GET_FIELD_VAL:
                if (dst < st.regCount && a < st.regCount) {
                    if (st.kinds[a] == (u8) VEX_JK_WIDE && (*m).regTypes &&
                        vex_cstr_eq(vex_jit_name_str(unit, (*m).regTypes[a].typeIdx), "any")) {
                        const char * fnm = vex_jit_name_str(unit, bOp);
                        u32 fieldOff = 0u;
                        if (vex_cstr_eq(fnm, "ptr")) {
                            fieldOff = 8u;
                        } else if (vex_cstr_eq(fnm, "id")) {
                            fieldOff = 16u;
                        }
                        u32 off = st.vregWideOff[a] + fieldOff;
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_ldr_x_off(b, dr, 31u, off, 17u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                        break;
                    }
                    u32 offset = (u32) imm;
                    u32 fsz = c > 0u ? (u32) c : 8u;
                    u32 metaOff = 0u;
                    u32 metaSz = 0u;
                    if (imm == 0u && vex_jit_rt_find_field(unit, bOp, &metaOff, &metaSz)) {
                        offset = metaOff;
                        fsz = metaSz;
                    }
                    if (d == 1u && (fl & VEX_CIFLAG_PROVED_LIVE) == 0u) {
                        u64 fnAddr = 0u;
                        fn (*fnPtr)(VexVmThread *, u64, void *, u64, u64, u32) = vex_jit_rt_checked_field;
                        memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                        vex_a64_mov_reg(b, 0u, 19u);
                        u32 idR = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[a], 1u);
                        vex_a64_mov_reg(b, 1u, idR);
                        u32 ptrR = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[a], 2u);
                        vex_a64_mov_reg(b, 2u, ptrR);
                        vex_a64_mov_imm64(b, 3u, (u64) offset);
                        vex_a64_mov_imm64(b, 4u, (u64) fsz);
                        vex_a64_mov_imm64(b, 5u, (u64) locLine);
                        vex_jit_emit_call_c(b, fnAddr);
                    }
                    u32 base = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[a], 9u);
                    if (offset > 0u) {
                        vex_a64_mov_imm64(b, 16u, (u64) offset);
                        vex_a64_add_reg(b, 16u, base, 16u);
                        base = 16u;
                    }
                    if (vex_jit_is_pair_kind(st.kinds[dst])) {
                        vex_a64_ldp_off(b, 9u, 10u, base, 0);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 9u);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvHi[dst], 10u);
                    } else if (st.kinds[dst] == (u8) VEX_JK_F64) {
                        if (fsz == 4u) {
                            vex_a64_ldr_w(b, 17u, base, 0u);
                            vex_a64_fmov_s_w(b, 16u, 17u);
                            vex_a64_fcvt_d_s(b, 16u, 16u);
                        } else {
                            vex_a64_ldr_d(b, 16u, base, 0u);
                        }
                        vex_jit_store_vreg_fpr(b, &st, dst, 16u);
                    } else if (st.kinds[dst] == (u8) VEX_JK_WIDE) {
                        vex_a64_mov_imm64(b, 17u, (u64) st.vregWideOff[dst]);
                        vex_a64_add_reg(b, 17u, 31u, 17u);
                        vex_a64_ldp_off(b, 9u, 10u, base, 0);
                        vex_a64_stp_off(b, 9u, 10u, 17u, 0);
                    } else {
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        if (fsz == 1u) {
                            if (st.kinds[dst] == (u8) VEX_JK_INT) {
                                vex_a64_ldrsb(b, dr, base, 0u);
                            } else {
                                vex_a64_ldrb(b, dr, base, 0u);
                            }
                        } else if (fsz == 2u) {
                            if (st.kinds[dst] == (u8) VEX_JK_INT) {
                                vex_a64_ldrsh(b, dr, base, 0u);
                            } else {
                                vex_a64_ldrh(b, dr, base, 0u);
                            }
                        } else if (fsz == 4u) {
                            if (st.kinds[dst] == (u8) VEX_JK_INT) {
                                vex_a64_ldrsw(b, dr, base, 0u);
                            } else {
                                vex_a64_ldr_w(b, dr, base, 0u);
                            }
                        } else {
                            vex_a64_ldr_x(b, dr, base, 0u);
                        }
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_SET_FIELD_VAL:
                if (dst < st.regCount && bOp < st.regCount) {
                    u32 offset = (u32) imm;
                    u32 fsz = (c > 0u && c <= 64u) ? (u32) c : 8u;
                    u32 metaOff = 0u;
                    u32 metaSz = 0u;
                    if (imm == 0u && vex_jit_rt_find_field(unit, a, &metaOff, &metaSz)) {
                        offset = metaOff;
                        fsz = metaSz;
                    }
                    if (d == 1u && (fl & VEX_CIFLAG_PROVED_LIVE) == 0u) {
                        u64 fnAddr = 0u;
                        fn (*fnPtr)(VexVmThread *, u64, void *, u64, u64, u32) = vex_jit_rt_checked_field;
                        memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                        vex_a64_mov_reg(b, 0u, 19u);
                        u32 idR = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[dst], 1u);
                        vex_a64_mov_reg(b, 1u, idR);
                        u32 ptrR = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[dst], 2u);
                        vex_a64_mov_reg(b, 2u, ptrR);
                        vex_a64_mov_imm64(b, 3u, (u64) offset);
                        vex_a64_mov_imm64(b, 4u, (u64) fsz);
                        vex_a64_mov_imm64(b, 5u, (u64) locLine);
                        vex_jit_emit_call_c(b, fnAddr);
                    }
                    u32 base = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[dst], 10u);
                    if (offset > 0u) {
                        vex_a64_mov_imm64(b, 16u, (u64) offset);
                        vex_a64_add_reg(b, 16u, base, 16u);
                        base = 16u;
                    }
                    if (vex_jit_is_pair_kind(st.kinds[bOp])) {
                        u32 lo = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[bOp], 9u);
                        u32 hi = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[bOp], 17u);
                        vex_a64_stp_off(b, lo, hi, base, 0);
                    } else if (st.kinds[bOp] == (u8) VEX_JK_F64) {
                        u32 dr = vex_jit_load_vreg_fpr(b, &st, bOp, 16u);
                        if (fsz == 4u) {
                            vex_a64_fcvt_s_d(b, 17u, dr);
                            vex_a64_fmov_w_s(b, 17u, 17u);
                            vex_a64_str_w(b, 17u, base, 0u);
                        } else {
                            vex_a64_str_d(b, dr, base, 0u);
                        }
                    } else {
                        u32 valR = vex_jit_load_vreg_gpr(b, &st, bOp, 9u);
                        if (fsz == 1u) {
                            vex_a64_strb(b, valR, base, 0u);
                        } else if (fsz == 2u) {
                            vex_a64_strh(b, valR, base, 0u);
                        } else if (fsz == 4u) {
                            vex_a64_str_w(b, valR, base, 0u);
                        } else {
                            vex_a64_str_x(b, valR, base, 0u);
                        }
                    }
                }
                break;

            case VEX_OP_INDEX_GET_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount) {
                    bool isSl = (*m).regTypes && ((*m).regTypes[a].flags & VEX_CREG_SLICE) != 0u;
                    bool isStr = !isSl && (st.kinds[a] == (u8) VEX_JK_STR);
                    if (isStr) {
                        if (st.hasCarryLoop && st.carryBytePtrSv != 0xFFFFFFFFu && pc == st.carryByteGetPc) {
                            u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                            u32 bpr = vex_jit_load_sv_gpr(b, &st, st.carryBytePtrSv, 10u);
                            vex_a64_ldrb_post(b, dr, bpr, 1);
                            vex_jit_store_sv_gpr(b, &st, st.carryBytePtrSv, bpr);
                            vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                            break;
                        }
                        u32 base = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[a], 9u);
                        u32 idxR = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                        if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
                            u64 chkFn = 0u;
                            u64 (*chkPtr)(VexVmThread *, i64, u64, u32) = vex_jit_rt_checked_idx;
                            memcpy(&chkFn, &chkPtr, sizeof(chkFn));
                            vex_a64_mov_reg(b, 0u, 19u);
                            vex_jit_load_vreg_gpr_into(b, &st, bOp, 1u);
                            u32 lenR = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[a], 2u);
                            vex_a64_mov_reg(b, 2u, lenR);
                            vex_a64_mov_imm64(b, 3u, (u64) locLine);
                            vex_jit_emit_call_c(b, chkFn);
                            base = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[a], 9u);
                            idxR = 0u;
                        }
                        u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_ldrb_reg(b, dr, base, idxR);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                    } else {
                        bytes esz = vex_vm_elem_size_for_reg(unit, m, a, c);
                        if (st.hasCarryLoop && pc == st.carryGetPc && esz == 8u) {
                            if (st.vregToSvLo[dst] == st.carrySv) {
                                break;
                            }
                            u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                            u32 cr = vex_jit_load_sv_gpr(b, &st, st.carrySv, 9u);
                            if (dr != cr) {
                                vex_a64_mov_reg(b, dr, cr);
                            }
                            vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                            break;
                        }
                        if (st.hasCarryLoop && st.carryPtrSv != 0xFFFFFFFFu &&
                            pc == st.carryAboveGetPc && esz == 8u) {
                            u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                            u32 pr = vex_jit_load_sv_gpr(b, &st, st.carryPtrSv, 10u);
                            vex_a64_ldr_x(b, dr, pr, 0u);
                            vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                            break;
                        }
                        u32 base = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[a], 9u);
                        u32 idxR = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                        if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
                            u64 chkFn = 0u;
                            u64 (*chkPtr)(VexVmThread *, i64, u64, u32) = vex_jit_rt_checked_idx;
                            memcpy(&chkFn, &chkPtr, sizeof(chkFn));
                            vex_a64_mov_reg(b, 0u, 19u);
                            vex_jit_load_vreg_gpr_into(b, &st, bOp, 1u);
                            u32 lenR = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[a], 2u);
                            vex_a64_mov_reg(b, 2u, lenR);
                            vex_a64_mov_imm64(b, 3u, (u64) locLine);
                            vex_jit_emit_call_c(b, chkFn);
                            base = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[a], 9u);
                            idxR = 0u;
                        }
                        if (vex_jit_is_pair_kind(st.kinds[dst])) {
                            vex_a64_lsl_imm(b, 16u, idxR, 4u);
                            vex_a64_add_reg(b, 16u, base, 16u);
                            vex_a64_ldp_off(b, 9u, 10u, 16u, 0);
                            vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 9u);
                            vex_jit_store_sv_gpr(b, &st, st.vregToSvHi[dst], 10u);
                        } else if (st.kinds[dst] == (u8) VEX_JK_F64) {
                            vex_a64_lsl_imm(b, 16u, idxR, 3u);
                            vex_a64_add_reg(b, 16u, base, 16u);
                            vex_a64_ldr_d(b, 16u, 16u, 0u);
                            vex_jit_store_vreg_fpr(b, &st, dst, 16u);
                        } else {
                            u32 dr = vex_jit_dst_sv_gpr(&st, st.vregToSvLo[dst], 9u);
                            if (esz == 1u) {
                                vex_a64_ldrb_reg(b, dr, base, idxR);
                                if (st.kinds[dst] == (u8) VEX_JK_INT) {
                                    vex_a64_sxtb(b, dr, dr);
                                }
                            } else if (esz == 2u) {
                                vex_a64_ldrh_reg_lsl1(b, dr, base, idxR);
                                if (st.kinds[dst] == (u8) VEX_JK_INT) {
                                    vex_a64_sxth(b, dr, dr);
                                }
                            } else if (esz == 4u) {
                                if (st.kinds[dst] == (u8) VEX_JK_UINT) {
                                    vex_a64_ldr_w_reg_lsl2(b, dr, base, idxR);
                                } else {
                                    vex_a64_ldrsw_reg_lsl2(b, dr, base, idxR);
                                }
                            } else {
                                vex_a64_ldr_x_reg_lsl3(b, dr, base, idxR);
                            }
                            vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], dr);
                        }
                    }
                }
                break;

            case VEX_OP_INDEX_SET_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount) {
                    bytes esz = vex_vm_elem_size_for_reg(unit, m, dst, c);
                    if (st.hasCarryLoop && st.carryPtrSv != 0xFFFFFFFFu &&
                        pc == st.carrySetPc && esz == 8u) {
                        u32 valR = vex_jit_load_vreg_gpr(b, &st, bOp, 16u);
                        u32 pr = vex_jit_load_sv_gpr(b, &st, st.carryPtrSv, 9u);
                        vex_a64_str_x_post(b, valR, pr, 8);
                        vex_jit_store_sv_gpr(b, &st, st.carryPtrSv, pr);
                        vex_jit_store_sv_gpr(b, &st, st.carrySv, valR);
                        break;
                    }
                    u32 base = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[dst], 9u);
                    u32 idxR = vex_jit_load_vreg_gpr(b, &st, a, 10u);
                    if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
                        u64 chkFn = 0u;
                        u64 (*chkPtr)(VexVmThread *, i64, u64, u32) = vex_jit_rt_checked_idx;
                        memcpy(&chkFn, &chkPtr, sizeof(chkFn));
                        vex_a64_mov_reg(b, 0u, 19u);
                        vex_jit_load_vreg_gpr_into(b, &st, a, 1u);
                        u32 lenR = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[dst], 2u);
                        vex_a64_mov_reg(b, 2u, lenR);
                        vex_a64_mov_imm64(b, 3u, (u64) locLine);
                        vex_jit_emit_call_c(b, chkFn);
                        base = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[dst], 9u);
                        idxR = 0u;
                    }
                    if (vex_jit_is_pair_kind(st.kinds[bOp])) {
                        vex_a64_lsl_imm(b, 16u, idxR, 4u);
                        vex_a64_add_reg(b, 16u, base, 16u);
                        u32 lo = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[bOp], 9u);
                        u32 hi = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[bOp], 17u);
                        vex_a64_stp_off(b, lo, hi, 16u, 0);
                    } else if (st.kinds[bOp] == (u8) VEX_JK_F64) {
                        vex_a64_lsl_imm(b, 16u, idxR, 3u);
                        vex_a64_add_reg(b, 16u, base, 16u);
                        u32 dr = vex_jit_load_vreg_fpr(b, &st, bOp, 16u);
                        vex_a64_str_d(b, dr, 16u, 0u);
                    } else {
                        u32 valR = vex_jit_load_vreg_gpr(b, &st, bOp, 16u);
                        if (esz == 1u) {
                            vex_a64_strb_reg(b, valR, base, idxR);
                        } else if (esz == 2u) {
                            vex_a64_strh_reg_lsl1(b, valR, base, idxR);
                        } else if (esz == 4u) {
                            vex_a64_str_w_reg_lsl2(b, valR, base, idxR);
                        } else {
                            vex_a64_str_x_reg_lsl3(b, valR, base, idxR);
                            if (st.hasCarryLoop && pc == st.carrySetPc) {
                                vex_jit_store_sv_gpr(b, &st, st.carrySv, valR);
                            }
                        }
                    }
                }
                break;

            case VEX_OP_SLICE_SUB_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount && c < st.regCount) {
                    bool isSl = (*m).regTypes && ((*m).regTypes[a].flags & VEX_CREG_SLICE) != 0u;
                    bool isStr = !isSl && (st.kinds[a] == (u8) VEX_JK_STR);
                    bytes esz = isStr ? 1u : vex_vm_elem_size_for_reg(unit, m, a, d);
                    if ((fl & VEX_CIFLAG_PROVED_SLICE) == 0u) {
                        u64 chkFn = 0u;
                        u64 (*chkPtr)(VexVmThread *, i64, i64, u64, u32) = vex_jit_rt_checked_slice_len;
                        memcpy(&chkFn, &chkPtr, sizeof(chkFn));
                        vex_a64_mov_reg(b, 0u, 19u);
                        vex_jit_load_vreg_gpr_into(b, &st, bOp, 1u);
                        vex_jit_load_vreg_gpr_into(b, &st, c, 2u);
                        u32 lenR = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[a], 3u);
                        vex_a64_mov_reg(b, 3u, lenR);
                        vex_a64_mov_imm64(b, 4u, (u64) locLine);
                        vex_jit_emit_call_c(b, chkFn);
                        vex_a64_mov_reg(b, 17u, 0u);
                    } else {
                        u32 sr = vex_jit_load_vreg_gpr(b, &st, bOp, 9u);
                        u32 er = vex_jit_load_vreg_gpr(b, &st, c, 10u);
                        vex_a64_sub_reg(b, 17u, er, sr);
                    }
                    u32 base = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[a], 9u);
                    u32 sr = vex_jit_load_vreg_gpr(b, &st, bOp, 10u);
                    vex_a64_mov_imm64(b, 16u, (u64) esz);
                    vex_a64_mul(b, 16u, sr, 16u);
                    vex_a64_add_reg(b, 16u, base, 16u);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 16u);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvHi[dst], 17u);
                }
                break;

            case VEX_OP_SLICE_LEN_VAL:
                if (dst < st.regCount && a < st.regCount) {
                    u32 lenR = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[a], 9u);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], lenR);
                }
                break;

            case VEX_OP_RANGE_MAKE_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount) {
                    vex_jit_load_vreg_gpr_into(b, &st, a, 9u);
                    vex_jit_load_vreg_gpr_into(b, &st, bOp, 10u);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 9u);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvHi[dst], 10u);
                }
                break;

            case VEX_OP_RANGE_START_VAL:
                if (dst < st.regCount && a < st.regCount) {
                    u32 sr = vex_jit_load_sv_gpr(b, &st, st.vregToSvLo[a], 9u);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], sr);
                }
                break;

            case VEX_OP_RANGE_END_VAL:
                if (dst < st.regCount && a < st.regCount) {
                    u32 er = vex_jit_load_sv_gpr(b, &st, st.vregToSvHi[a], 9u);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], er);
                }
                break;

            case VEX_OP_BIT_WINDOW_VAL:
                if (dst < st.regCount && a < st.regCount && bOp < st.regCount && c < st.regCount) {
                    if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
                        u64 bwFn = 0u;
                        u64 (*bwPtr)(VexVmThread *, u64, i64, i64, u32, u32) = vex_jit_rt_bit_window;
                        memcpy(&bwFn, &bwPtr, sizeof(bwFn));
                        vex_a64_mov_reg(b, 0u, 19u);
                        vex_jit_load_vreg_gpr_into(b, &st, a, 1u);
                        vex_jit_load_vreg_gpr_into(b, &st, bOp, 2u);
                        vex_jit_load_vreg_gpr_into(b, &st, c, 3u);
                        vex_a64_mov_imm64(b, 4u, (u64) d);
                        vex_a64_mov_imm64(b, 5u, (u64) locLine);
                        vex_jit_emit_call_c(b, bwFn);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 0u);
                    } else {
                        vex_jit_load_vreg_gpr_into(b, &st, a, 9u);
                        vex_jit_load_vreg_gpr_into(b, &st, bOp, 10u);
                        vex_jit_load_vreg_gpr_into(b, &st, c, 16u);
                        vex_a64_sub_reg(b, 17u, 16u, 10u);
                        vex_a64_lsrv(b, 9u, 9u, 10u);
                        u32 nzIdx = vex_a64_pos(b);
                        vex_a64_cbnz(b, 17u, 0);
                        vex_a64_movz(b, 9u, 0u, 0u);
                        u32 done0 = vex_a64_pos(b);
                        vex_a64_b(b, 0);
                        vex_a64_patch_cbz(b, nzIdx, vex_a64_pos(b));
                        vex_a64_cmp_imm(b, 17u, 64u);
                        u32 fullIdx = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_HS, 0);
                        vex_a64_movz(b, 10u, 1u, 0u);
                        vex_a64_lslv(b, 10u, 10u, 17u);
                        vex_a64_sub_imm(b, 10u, 10u, 1u);
                        vex_a64_and_reg(b, 9u, 9u, 10u);
                        u32 donePos = vex_a64_pos(b);
                        vex_a64_patch_b(b, done0, donePos);
                        vex_a64_patch_bcond(b, fullIdx, donePos);
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 9u);
                    }
                }
                break;

            case VEX_OP_GET_MODVAR_VAL:
                if (dst < st.regCount && (u32) a < (*unit).modVarCount) {
                    VexVmVal *mvPtr = &(*unit).modVars[a].value;
                    u64 mvAddr = 0u;
                    memcpy(&mvAddr, &mvPtr, sizeof(mvAddr));
                    vex_a64_mov_imm64(b, 16u, mvAddr);
                    vex_jit_unpack_val_to_vreg(b, &st, dst, 16u);
                }
                break;

            case VEX_OP_SET_MODVAR_VAL:
                if ((u32) dst < (*unit).modVarCount && a < st.regCount) {
                    VexVmVal *mvPtr = &(*unit).modVars[dst].value;
                    u64 mvAddr = 0u;
                    memcpy(&mvAddr, &mvPtr, sizeof(mvAddr));
                    vex_a64_mov_imm64(b, 16u, mvAddr);
                    vex_jit_pack_vreg_to_val(b, &st, a, 16u);
                }
                break;

            case VEX_OP_SECURE_ALLOC_VAL:
                if (dst < st.regCount) {
                    bool isTrans = (bOp != 0u) || ((*m).regTypes && ((*m).regTypes[dst].flags & VEX_CREG_TRANSIENT) != 0u);
                    u64 fnAddr = 0u;
                    u64 (*fnPtr)(u64, u64) = vex_jit_rt_secure_alloc;
                    memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                    vex_a64_mov_imm64(b, 0u, imm > 0u ? imm : 8u);
                    vex_a64_movz(b, 1u, (u16) (isTrans ? 1u : 0u), 0u);
                    vex_jit_emit_call_c(b, fnAddr);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 0u);
                }
                break;

            case VEX_OP_SECURE_READ_VAL:
                if (dst < st.regCount && a < st.regCount) {
                    bool isTrans = (bOp != 0u) || ((*m).regTypes && ((*m).regTypes[a].flags & VEX_CREG_TRANSIENT) != 0u);
                    u64 fnAddr = 0u;
                    fn (*fnPtr)(u64, void *, u64, u64) = vex_jit_rt_secure_read;
                    memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                    vex_a64_mov_imm64(b, 16u, (u64) st.tmpValOff);
                    vex_a64_add_reg(b, 16u, 31u, 16u);
                    vex_jit_load_vreg_gpr_into(b, &st, a, 0u);
                    vex_a64_mov_reg(b, 1u, 16u);
                    vex_a64_mov_imm64(b, 2u, imm > 0u ? imm : 8u);
                    vex_a64_movz(b, 3u, (u16) (isTrans ? 1u : 0u), 0u);
                    vex_jit_emit_call_c(b, fnAddr);
                    vex_a64_mov_imm64(b, 16u, (u64) st.tmpValOff);
                    vex_a64_add_reg(b, 16u, 31u, 16u);
                    vex_jit_unpack_val_to_vreg(b, &st, dst, 16u);
                }
                break;

            case VEX_OP_SECURE_WRITE_VAL:
                if (dst < st.regCount && a < st.regCount) {
                    bool isTrans = (bOp != 0u) || ((*m).regTypes && ((*m).regTypes[dst].flags & VEX_CREG_TRANSIENT) != 0u);
                    u64 fnAddr = 0u;
                    fn (*fnPtr)(u64, const void *, u64, u64) = vex_jit_rt_secure_write;
                    memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                    vex_a64_mov_imm64(b, 16u, (u64) st.tmpValOff);
                    vex_a64_add_reg(b, 16u, 31u, 16u);
                    vex_jit_pack_vreg_to_val(b, &st, a, 16u);
                    vex_jit_load_vreg_gpr_into(b, &st, dst, 0u);
                    vex_a64_mov_reg(b, 1u, 16u);
                    vex_a64_mov_imm64(b, 2u, imm > 0u ? imm : 8u);
                    vex_a64_movz(b, 3u, (u16) (isTrans ? 1u : 0u), 0u);
                    vex_jit_emit_call_c(b, fnAddr);
                }
                break;

            case VEX_OP_SECURE_WIPE_VAL:
                if (a < st.regCount) {
                    bool isTrans = (bOp != 0u) || ((*m).regTypes && ((*m).regTypes[a].flags & VEX_CREG_TRANSIENT) != 0u);
                    u64 fnAddr = 0u;
                    fn (*fnPtr)(u64, u64) = vex_jit_rt_secure_wipe;
                    memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                    vex_jit_load_vreg_gpr_into(b, &st, a, 0u);
                    vex_a64_movz(b, 1u, (u16) (isTrans ? 1u : 0u), 0u);
                    vex_jit_emit_call_c(b, fnAddr);
                }
                break;

            case VEX_OP_ARG_VAL:
                if (dst < VEX_JIT_MAX_ARGS && a < st.regCount && st.hasAnyCall) {
                    u32 argOff = st.callArgsOff + (u32) dst * (u32) sizeof(VexVmVal);
                    vex_a64_mov_imm64(b, 16u, (u64) argOff);
                    vex_a64_add_reg(b, 16u, 31u, 16u);
                    vex_jit_pack_vreg_to_val(b, &st, a, 16u);
                    u32 hintOff = st.argHintsOff + (u32) dst * (u32) sizeof(u16);
                    vex_a64_mov_imm64(b, 16u, (u64) hintOff);
                    vex_a64_add_reg(b, 16u, 31u, 16u);
                    vex_a64_movz(b, 9u, a, 0u);
                    vex_a64_strh(b, 9u, 16u, 0u);
                    callArgRegs[dst] = a;
                    if ((u32) (dst + 1u) > callArgCount) {
                        callArgCount = (u32) (dst + 1u);
                    }
                }
                break;

            case VEX_OP_CALL_LOCAL_VAL:
            case VEX_OP_CALL_CLASS_VAL: {
                bool isClass = (op == VEX_OP_CALL_CLASS_VAL);
                const char * clsName = isClass ? vex_jit_name_str(unit, a) : nullptr;
                const char * fnName = vex_jit_name_str(unit, isClass ? bOp : a);
                u32 nArgs = isClass ? (u32) d : (u32) c;
                if (nArgs > callArgCount) {
                    nArgs = callArgCount;
                }
                u32 targetIdx = vex_jit_find_method_idx(ctx, unit, clsName, fnName);
                const char *baseCls = isClass ? clsName : (unit ? (*unit).className : nullptr);
                if (baseCls && baseCls[0] != '\0' && !vex_cstr_eq(fnName, "construct") &&
                    strncmp(fnName, "construct__ov", 13u) != 0 &&
                    nArgs >= 1u && vex_jit_has_subclasses(ctx, baseCls)) {
                    u64 fnAddr = 0u;
                    bool (*fnPtr)(VexJitContext *, VexVmThread *, const char *, const char *,
                                  u32, const VexVmVal *, u16, VexVmVal *) = vex_jit_rt_call_virtual;
                    memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                    u64 ctxAddr = 0u;
                    memcpy(&ctxAddr, &ctx, sizeof(ctxAddr));
                    u64 baseAddr = 0u;
                    memcpy(&baseAddr, &baseCls, sizeof(baseAddr));
                    u64 nameAddr = 0u;
                    memcpy(&nameAddr, &fnName, sizeof(nameAddr));
                    vex_a64_mov_imm64(b, 16u, (u64) st.callArgsOff);
                    vex_a64_add_reg(b, 16u, 31u, 16u);
                    vex_a64_mov_imm64(b, 17u, (u64) st.tmpValOff);
                    vex_a64_add_reg(b, 17u, 31u, 17u);
                    vex_a64_mov_imm64(b, 0u, ctxAddr);
                    vex_a64_mov_reg(b, 1u, 19u);
                    vex_a64_mov_imm64(b, 2u, baseAddr);
                    vex_a64_mov_imm64(b, 3u, nameAddr);
                    vex_a64_mov_imm64(b, 4u, (u64) targetIdx);
                    vex_a64_mov_reg(b, 5u, 16u);
                    vex_a64_movz(b, 6u, (u16) nArgs, 0u);
                    vex_a64_mov_reg(b, 7u, 17u);
                    vex_jit_emit_call_c(b, fnAddr);
                    vex_jit_emit_check_err_to_epilogue(b, &st);
                    if (dst < st.regCount) {
                        vex_a64_mov_imm64(b, 17u, (u64) st.tmpValOff);
                        vex_a64_add_reg(b, 17u, 31u, 17u);
                        vex_jit_unpack_val_to_vreg(b, &st, dst, 17u);
                    }
                    callArgCount = 0u;
                    break;
                }
                if (targetIdx == 0xFFFFFFFFu) {
                    const VexVmInstr *origIns = &(*origM).instrs[pc];
                    u64 cmAddr = 0u;
                    memcpy(&cmAddr, &origM, sizeof(cmAddr));
                    u64 insAddr = 0u;
                    memcpy(&insAddr, &origIns, sizeof(insAddr));
                    u64 fnAddr = 0u;
                    bool (*fnPtr)(VexVmThread *, const VexVmMethod *, const VexVmInstr *,
                                  const u16 *, const char *, const VexVmVal *, u16,
                                  VexVmVal *) = vex_jit_rt_extern;
                    memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                    u64 nameAddr = 0u;
                    memcpy(&nameAddr, &fnName, sizeof(nameAddr));
                    vex_a64_mov_reg(b, 0u, 19u);
                    vex_a64_mov_imm64(b, 1u, cmAddr);
                    vex_a64_mov_imm64(b, 2u, insAddr);
                    vex_a64_mov_imm64(b, 9u, (u64) st.argHintsOff);
                    vex_a64_add_reg(b, 3u, 31u, 9u);
                    vex_a64_mov_imm64(b, 4u, nameAddr);
                    vex_a64_mov_imm64(b, 9u, (u64) st.callArgsOff);
                    vex_a64_add_reg(b, 5u, 31u, 9u);
                    vex_a64_movz(b, 6u, (u16) nArgs, 0u);
                    vex_a64_mov_imm64(b, 9u, (u64) st.tmpValOff);
                    vex_a64_add_reg(b, 7u, 31u, 9u);
                    vex_jit_emit_call_c(b, fnAddr);
                    vex_jit_emit_check_err_to_epilogue(b, &st);
                    if (dst < st.regCount) {
                        vex_a64_mov_imm64(b, 16u, (u64) st.tmpValOff);
                        vex_a64_add_reg(b, 16u, 31u, 16u);
                        vex_jit_unpack_val_to_vreg(b, &st, dst, 16u);
                    }
                    callArgCount = 0u;
                    break;
                }
                const VexJitMethod *target = &(*ctx).methods[targetIdx];
                bool crossUnit = ((*target).unit != unit);
                if ((*target).hasFastAbi && nArgs <= 7u) {
                    if (crossUnit) {
                        u64 tUnitAddr = 0u;
                        memcpy(&tUnitAddr, &(*target).unit, sizeof(tUnitAddr));
                        vex_a64_mov_imm64(b, 9u, tUnitAddr);
                        vex_a64_str_x(b, 9u, 19u, (u32) offsetof(VexVmThread, unit));
                    }
                    vex_a64_mov_reg(b, 0u, 19u);
                    for (u32 ai = 0u; ai < nArgs; ai++) {
                        u32 argOff = st.callArgsOff + ai * (u32) sizeof(VexVmVal);
                        vex_a64_ldr_x_off(b, ai + 1u, 31u, argOff, 17u);
                    }
                    u32 blIdx = vex_a64_pos(b);
                    vex_a64_bl(b, 0);
                    vex_jit_add_call_patch(plan, blIdx, targetIdx);
                    if (crossUnit) {
                        u64 curUnitAddr = 0u;
                        memcpy(&curUnitAddr, &unit, sizeof(curUnitAddr));
                        vex_a64_mov_imm64(b, 9u, curUnitAddr);
                        vex_a64_str_x(b, 9u, 19u, (u32) offsetof(VexVmThread, unit));
                    }
                    vex_jit_emit_check_err_to_epilogue(b, &st);
                    if (dst < st.regCount) {
                        if (st.kinds[dst] == (u8) VEX_JK_F64) {
                            vex_a64_fmov_d_x(b, 16u, 0u);
                            vex_jit_store_vreg_fpr(b, &st, dst, 16u);
                        } else {
                            vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 0u);
                        }
                    }
                } else {
                    u64 fnAddr = 0u;
                    bool (*fnPtr)(VexJitContext *, VexVmThread *, u32, const VexVmVal *, u16, VexVmVal *) = vex_jit_rt_call_uniform;
                    memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                    u64 ctxAddr = 0u;
                    memcpy(&ctxAddr, &ctx, sizeof(ctxAddr));
                    vex_a64_mov_imm64(b, 16u, (u64) st.callArgsOff);
                    vex_a64_add_reg(b, 16u, 31u, 16u);
                    vex_a64_mov_imm64(b, 17u, (u64) st.tmpValOff);
                    vex_a64_add_reg(b, 17u, 31u, 17u);
                    vex_a64_mov_imm64(b, 0u, ctxAddr);
                    vex_a64_mov_reg(b, 1u, 19u);
                    vex_a64_mov_imm64(b, 2u, (u64) targetIdx);
                    vex_a64_mov_reg(b, 3u, 16u);
                    vex_a64_movz(b, 4u, (u16) nArgs, 0u);
                    vex_a64_mov_reg(b, 5u, 17u);
                    vex_jit_emit_call_c(b, fnAddr);
                    vex_jit_emit_check_err_to_epilogue(b, &st);
                    if (dst < st.regCount) {
                        vex_a64_mov_imm64(b, 17u, (u64) st.tmpValOff);
                        vex_a64_add_reg(b, 17u, 31u, 17u);
                        vex_jit_unpack_val_to_vreg(b, &st, dst, 17u);
                    }
                }
                callArgCount = 0u;
                break;
            }

            case VEX_OP_CALL_BUILTIN_VAL: {
                u32 nArgs = d <= callArgCount ? (u32) d : callArgCount;
                const char * objName = vex_jit_name_str(unit, a);
                const char * methName = vex_jit_name_str(unit, bOp);
                if (vex_cstr_eq(objName, "System") &&
                    (vex_cstr_eq(methName, "nanoTime") || vex_cstr_eq(methName, "timeNanos") ||
                     vex_cstr_eq(methName, "nanos"))) {
                    u64 fnAddr = 0u;
                    i64 (*fnPtr)(VexVmThread *) = vex_jit_rt_nano_time;
                    memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                    vex_a64_mov_reg(b, 0u, 19u);
                    vex_jit_emit_call_c(b, fnAddr);
                    vex_jit_emit_check_err_to_epilogue(b, &st);
                    if (dst < st.regCount) {
                        vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 0u);
                    }
                    callArgCount = 0u;
                    break;
                }
                u64 fnAddr = 0u;
                bool (*fnPtr)(VexVmThread *, const VexVmMethod *, const VexVmInstr *,
                              const u16 *, const VexVmVal *, u16, VexVmVal *) = vex_jit_rt_builtin;
                memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                u64 cmAddr = 0u;
                const VexVmInstr *origIns = &(*origM).instrs[pc];
                u64 insAddr = 0u;
                memcpy(&cmAddr, &origM, sizeof(cmAddr));
                memcpy(&insAddr, &origIns, sizeof(insAddr));
                vex_a64_mov_imm64(b, 9u, (u64) st.argHintsOff);
                vex_a64_add_reg(b, 3u, 31u, 9u);
                vex_a64_mov_imm64(b, 9u, (u64) st.callArgsOff);
                vex_a64_add_reg(b, 4u, 31u, 9u);
                vex_a64_mov_imm64(b, 9u, (u64) st.tmpValOff);
                vex_a64_add_reg(b, 6u, 31u, 9u);
                vex_a64_mov_reg(b, 0u, 19u);
                vex_a64_mov_imm64(b, 1u, cmAddr);
                vex_a64_mov_imm64(b, 2u, insAddr);
                vex_a64_movz(b, 5u, (u16) nArgs, 0u);
                vex_jit_emit_call_c(b, fnAddr);
                vex_jit_emit_check_err_to_epilogue(b, &st);
                if (dst < st.regCount) {
                    vex_a64_mov_imm64(b, 16u, (u64) st.tmpValOff);
                    vex_a64_add_reg(b, 16u, 31u, 16u);
                    vex_jit_unpack_val_to_vreg(b, &st, dst, 16u);
                }
                callArgCount = 0u;
                break;
            }

            case VEX_OP_CALL_CAP_VAL: {
                u32 nArgs = d <= callArgCount ? (u32) d : callArgCount;
                u64 fnAddr = 0u;
                bool (*fnPtr)(VexVmThread *, const VexVmInstr *, const VexVmVal *, u16, VexVmVal *) = vex_jit_rt_cap;
                memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                const VexVmInstr *origIns = &(*origM).instrs[pc];
                u64 insAddr = 0u;
                memcpy(&insAddr, &origIns, sizeof(insAddr));
                vex_a64_mov_imm64(b, 9u, (u64) st.callArgsOff);
                vex_a64_add_reg(b, 2u, 31u, 9u);
                vex_a64_mov_imm64(b, 9u, (u64) st.tmpValOff);
                vex_a64_add_reg(b, 4u, 31u, 9u);
                vex_a64_mov_reg(b, 0u, 19u);
                vex_a64_mov_imm64(b, 1u, insAddr);
                vex_a64_movz(b, 3u, (u16) nArgs, 0u);
                vex_jit_emit_call_c(b, fnAddr);
                vex_jit_emit_check_err_to_epilogue(b, &st);
                if (dst < st.regCount) {
                    vex_a64_mov_imm64(b, 16u, (u64) st.tmpValOff);
                    vex_a64_add_reg(b, 16u, 31u, 16u);
                    vex_jit_unpack_val_to_vreg(b, &st, dst, 16u);
                }
                callArgCount = 0u;
                break;
            }

            case VEX_OP_CALL_INDIRECT_VAL: {
                u32 nArgs = c <= callArgCount ? (u32) c : callArgCount;
                bool canFast = (nArgs <= 7u) &&
                               (dst >= st.regCount || vex_jit_is_scalar_kind(st.kinds[dst]));
                u32 slowPatches[12];
                u32 slowPatchKinds[12];
                u32 slowPatchCount = 0u;
                u32 donePatch = 0u;
                if (canFast) {
                    u32 rh = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                    if (rh != 9u) {
                        vex_a64_mov_reg(b, 9u, rh);
                    }
                    slowPatches[slowPatchCount] = vex_a64_pos(b);
                    slowPatchKinds[slowPatchCount] = 0u;
                    slowPatchCount = slowPatchCount + 1u;
                    vex_a64_cbz(b, 9u, 0);

                    vex_a64_lsr_imm(b, 10u, 9u, 32u);
                    slowPatches[slowPatchCount] = vex_a64_pos(b);
                    slowPatchKinds[slowPatchCount] = 0u;
                    slowPatchCount = slowPatchCount + 1u;
                    vex_a64_cbz(b, 10u, 0);
                    vex_a64_sub_imm(b, 10u, 10u, 1u);

                    vex_a64_lsl_imm(b, 11u, 9u, 32u);
                    vex_a64_lsr_imm(b, 11u, 11u, 32u);
                    slowPatches[slowPatchCount] = vex_a64_pos(b);
                    slowPatchKinds[slowPatchCount] = 0u;
                    slowPatchCount = slowPatchCount + 1u;
                    vex_a64_cbz(b, 11u, 0);
                    vex_a64_sub_imm(b, 11u, 11u, 1u);

                    vex_a64_ldr_w(b, 12u, 19u, (u32) offsetof(VexVmThread, dynModCount));
                    vex_a64_cmp_reg(b, 10u, 12u);
                    slowPatches[slowPatchCount] = vex_a64_pos(b);
                    slowPatchKinds[slowPatchCount] = 1u;
                    slowPatchCount = slowPatchCount + 1u;
                    vex_a64_b_cond(b, VEX_A64_HS, 0);

                    vex_a64_ldr_x(b, 12u, 19u, (u32) offsetof(VexVmThread, dynMods));
                    slowPatches[slowPatchCount] = vex_a64_pos(b);
                    slowPatchKinds[slowPatchCount] = 0u;
                    slowPatchCount = slowPatchCount + 1u;
                    vex_a64_cbz(b, 12u, 0);

                    vex_a64_lsl_imm(b, 10u, 10u, 6u);
                    vex_a64_add_reg(b, 12u, 12u, 10u);

                    vex_a64_ldr_w(b, 13u, 12u, (u32) offsetof(VexVmDynMod, modFlags));
                    vex_a64_cmp_imm(b, 13u, 0u);
                    slowPatches[slowPatchCount] = vex_a64_pos(b);
                    slowPatchKinds[slowPatchCount] = 1u;
                    slowPatchCount = slowPatchCount + 1u;
                    vex_a64_b_cond(b, VEX_A64_NE, 0);

                    vex_a64_ldr_w(b, 13u, 12u, (u32) offsetof(VexVmDynMod, methodCount));
                    vex_a64_cmp_reg(b, 11u, 13u);
                    slowPatches[slowPatchCount] = vex_a64_pos(b);
                    slowPatchKinds[slowPatchCount] = 1u;
                    slowPatchCount = slowPatchCount + 1u;
                    vex_a64_b_cond(b, VEX_A64_HS, 0);

                    vex_a64_ldr_x(b, 13u, 12u, (u32) offsetof(VexVmDynMod, fastEntries));
                    slowPatches[slowPatchCount] = vex_a64_pos(b);
                    slowPatchKinds[slowPatchCount] = 0u;
                    slowPatchCount = slowPatchCount + 1u;
                    vex_a64_cbz(b, 13u, 0);

                    vex_a64_ldr_x_reg_lsl3(b, 16u, 13u, 11u);
                    slowPatches[slowPatchCount] = vex_a64_pos(b);
                    slowPatchKinds[slowPatchCount] = 0u;
                    slowPatchCount = slowPatchCount + 1u;
                    vex_a64_cbz(b, 16u, 0);

                    vex_a64_mov_imm64(b, 14u, (u64) st.tmpValOff);
                    vex_a64_add_reg(b, 14u, 31u, 14u);
                    vex_a64_ldr_x(b, 10u, 19u, (u32) offsetof(VexVmThread, unit));
                    vex_a64_ldr_x(b, 11u, 19u, (u32) offsetof(VexVmThread, jitCtx));
                    vex_a64_stp_off(b, 10u, 11u, 14u, 0);
                    vex_a64_ldr_x(b, 10u, 19u, (u32) offsetof(VexVmThread, arena));
                    vex_a64_ldr_w(b, 11u, 19u, (u32) offsetof(VexVmThread, curDynSlotPlus));
                    vex_a64_stp_off(b, 10u, 11u, 14u, 16);

                    vex_a64_ldr_x(b, 10u, 12u, (u32) offsetof(VexVmDynMod, unit));
                    vex_a64_ldr_x(b, 11u, 12u, (u32) offsetof(VexVmDynMod, jitCtx));
                    vex_a64_str_x(b, 10u, 19u, (u32) offsetof(VexVmThread, unit));
                    vex_a64_str_x(b, 11u, 19u, (u32) offsetof(VexVmThread, jitCtx));
                    vex_a64_ldr_x(b, 10u, 12u, (u32) offsetof(VexVmDynMod, arena));
                    vex_a64_cbz(b, 10u, 2);
                    vex_a64_str_x(b, 10u, 19u, (u32) offsetof(VexVmThread, arena));
                    vex_a64_lsr_imm(b, 11u, 9u, 32u);
                    vex_a64_str_w(b, 11u, 19u, (u32) offsetof(VexVmThread, curDynSlotPlus));

                    vex_a64_mov_imm64(b, 14u, (u64) st.callArgsOff);
                    vex_a64_add_reg(b, 14u, 31u, 14u);
                    vex_a64_mov_reg(b, 0u, 19u);
                    for (u32 ai = 0u; ai < nArgs; ai++) {
                        vex_a64_ldr_x(b, ai + 1u, 14u, ai * (u32) sizeof(VexVmVal));
                    }
                    for (u32 ai = nArgs; ai < 7u; ai++) {
                        vex_a64_movz(b, ai + 1u, 0u, 0u);
                    }
                    vex_a64_blr(b, 16u);

                    vex_a64_mov_imm64(b, 14u, (u64) st.tmpValOff);
                    vex_a64_add_reg(b, 14u, 31u, 14u);
                    vex_a64_ldp_off(b, 10u, 11u, 14u, 0);
                    vex_a64_str_x(b, 10u, 19u, (u32) offsetof(VexVmThread, unit));
                    vex_a64_str_x(b, 11u, 19u, (u32) offsetof(VexVmThread, jitCtx));
                    vex_a64_ldp_off(b, 10u, 11u, 14u, 16);
                    vex_a64_str_x(b, 10u, 19u, (u32) offsetof(VexVmThread, arena));
                    vex_a64_str_w(b, 11u, 19u, (u32) offsetof(VexVmThread, curDynSlotPlus));

                    vex_jit_emit_check_err_to_epilogue(b, &st);
                    if (dst < st.regCount) {
                        if (st.kinds[dst] == (u8) VEX_JK_F64) {
                            vex_a64_fmov_d_x(b, 16u, 0u);
                            vex_jit_store_vreg_fpr(b, &st, dst, 16u);
                        } else {
                            vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 0u);
                        }
                    }
                    donePatch = vex_a64_pos(b);
                    vex_a64_b(b, 0);

                    u32 slowPos = vex_a64_pos(b);
                    for (u32 sp = 0u; sp < slowPatchCount; sp++) {
                        if (slowPatchKinds[sp] == 0u) {
                            vex_a64_patch_cbz(b, slowPatches[sp], slowPos);
                        } else {
                            vex_a64_patch_bcond(b, slowPatches[sp], slowPos);
                        }
                    }
                }
                u64 fnAddr = 0u;
                bool (*fnPtr)(VexVmThread *, u64, const VexVmVal *, u16, VexVmVal *) = vex_jit_rt_call_indirect;
                memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 1u);
                if (ra != 1u) {
                    vex_a64_mov_reg(b, 1u, ra);
                }
                vex_a64_mov_imm64(b, 9u, (u64) st.callArgsOff);
                vex_a64_add_reg(b, 2u, 31u, 9u);
                vex_a64_mov_imm64(b, 9u, (u64) st.tmpValOff);
                vex_a64_add_reg(b, 4u, 31u, 9u);
                vex_a64_mov_reg(b, 0u, 19u);
                vex_a64_movz(b, 3u, (u16) nArgs, 0u);
                vex_jit_emit_call_c(b, fnAddr);
                vex_jit_emit_check_err_to_epilogue(b, &st);
                if (dst < st.regCount) {
                    vex_a64_mov_imm64(b, 16u, (u64) st.tmpValOff);
                    vex_a64_add_reg(b, 16u, 31u, 16u);
                    vex_jit_unpack_val_to_vreg(b, &st, dst, 16u);
                }
                if (canFast) {
                    vex_a64_patch_b(b, donePatch, vex_a64_pos(b));
                }
                callArgCount = 0u;
                break;
            }

            case VEX_OP_CALL_EXTERN_VAL: {
                u32 rawArgs = c > 0u ? (u32) c : (u32) d;
                u32 nArgs = rawArgs <= callArgCount ? rawArgs : callArgCount;
                const VexVmInstr *origIns = &(*origM).instrs[pc];
                u64 cmAddr = 0u;
                memcpy(&cmAddr, &origM, sizeof(cmAddr));
                u64 insAddr = 0u;
                memcpy(&insAddr, &origIns, sizeof(insAddr));
                const char * fnName = vex_jit_name_str(unit, a);
                u64 fnAddr = 0u;
                bool (*fnPtr)(VexVmThread *, const VexVmMethod *, const VexVmInstr *,
                              const u16 *, const char *, const VexVmVal *, u16,
                              VexVmVal *) = vex_jit_rt_extern;
                memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                u64 nameAddr = 0u;
                memcpy(&nameAddr, &fnName, sizeof(nameAddr));
                vex_a64_mov_reg(b, 0u, 19u);
                vex_a64_mov_imm64(b, 1u, cmAddr);
                vex_a64_mov_imm64(b, 2u, insAddr);
                vex_a64_mov_imm64(b, 9u, (u64) st.argHintsOff);
                vex_a64_add_reg(b, 3u, 31u, 9u);
                vex_a64_mov_imm64(b, 4u, nameAddr);
                vex_a64_mov_imm64(b, 9u, (u64) st.callArgsOff);
                vex_a64_add_reg(b, 5u, 31u, 9u);
                vex_a64_movz(b, 6u, (u16) nArgs, 0u);
                vex_a64_mov_imm64(b, 9u, (u64) st.tmpValOff);
                vex_a64_add_reg(b, 7u, 31u, 9u);
                vex_jit_emit_call_c(b, fnAddr);
                vex_jit_emit_check_err_to_epilogue(b, &st);
                if (dst < st.regCount) {
                    vex_a64_mov_imm64(b, 16u, (u64) st.tmpValOff);
                    vex_a64_add_reg(b, 16u, 31u, 16u);
                    vex_jit_unpack_val_to_vreg(b, &st, dst, 16u);
                }
                callArgCount = 0u;
                break;
            }

            case VEX_OP_GPU_FROM_DISCRETE_VAL: {
                u64 fnAddr = 0u;
                bool (*fnPtr)(VexVmThread *, u64, u16, u64 *, void **) = vex_jit_rt_gpu_from_discrete;
                memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                vex_a64_mov_imm64(b, 16u, (u64) st.tmpValOff);
                vex_a64_add_reg(b, 16u, 31u, 16u);
                vex_jit_load_vreg_gpr_into(b, &st, a, 1u);
                vex_a64_mov_reg(b, 0u, 19u);
                vex_a64_movz(b, 2u, bOp, 0u);
                vex_a64_mov_reg(b, 3u, 16u);
                vex_a64_add_imm(b, 4u, 16u, 8u);
                vex_jit_emit_call_c(b, fnAddr);
                vex_jit_emit_check_err_to_epilogue(b, &st);
                if (dst < st.regCount) {
                    vex_a64_mov_imm64(b, 16u, (u64) st.tmpValOff);
                    vex_a64_add_reg(b, 16u, 31u, 16u);
                    vex_a64_ldr_x(b, 9u, 16u, 0u);
                    vex_a64_ldr_x(b, 10u, 16u, 8u);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[dst], 9u);
                    vex_jit_store_sv_gpr(b, &st, st.vregToSvHi[dst], 10u);
                }
                break;
            }

            case VEX_OP_JMP_VAL:
                if (dst < (*m).labelCount) {
                    if (st.hasCarryLoop && pc == st.carryJmpPc) {
                        if (st.carryUseCountdown) {
                            u32 jr = vex_jit_load_vreg_gpr(b, &st, st.carryIdxReg, 9u);
                            vex_a64_subs_imm(b, jr, jr, 1u);
                            vex_jit_store_sv_gpr(b, &st, st.vregToSvLo[st.carryIdxReg], jr);
                            u32 idx = vex_a64_pos(b);
                            vex_a64_b_cond(b, VEX_A64_NE, 0);
                            vex_jit_add_patch(&st, idx, dst, 1u, (u8) VEX_A64_NE, 0u);
                        } else {
                            u32 jr = vex_jit_load_vreg_gpr(b, &st, st.carryIdxReg, 9u);
                            u32 lr = vex_jit_load_vreg_gpr(b, &st, st.carryLimitReg, 10u);
                            vex_a64_cmp_reg(b, jr, lr);
                            u32 idx = vex_a64_pos(b);
                            u8 cc = (u8) (st.carryIsUnsigned ? VEX_A64_LO : VEX_A64_LT);
                            vex_a64_b_cond(b, cc, 0);
                            vex_jit_add_patch(&st, idx, dst, 1u, cc, 0u);
                        }
                    } else {
                        u32 idx = vex_a64_pos(b);
                        vex_a64_b(b, 0);
                        vex_jit_add_patch(&st, idx, dst, 0u, 0u, 0u);
                    }
                }
                break;

            case VEX_OP_BR_IF_FALSE_VAL:
                if (dst < (*m).labelCount && a < st.regCount) {
                    u32 ra = vex_jit_load_vreg_gpr(b, &st, a, 9u);
                    u32 idx = vex_a64_pos(b);
                    vex_a64_cbz(b, ra, 0);
                    vex_jit_add_patch(&st, idx, dst, 2u, 0u, (u8) ra);
                }
                break;

            case VEX_OP_RET_VAL:
                if (st.hasFastAbi) {
                    if (a < st.regCount) {
                        if (st.kinds[a] == (u8) VEX_JK_F64) {
                            u32 da = vex_jit_load_vreg_fpr(b, &st, a, 16u);
                            vex_a64_fmov_x_d(b, 0u, da);
                        } else {
                            vex_jit_load_vreg_gpr_into(b, &st, a, 0u);
                        }
                    } else {
                        vex_a64_movz(b, 0u, 0u, 0u);
                    }
                } else {
                    vex_a64_ldr_x_off(b, 16u, 31u, st.retPtrOff, 17u);
                    u32 skIdx = vex_a64_pos(b);
                    vex_a64_cbz(b, 16u, 0);
                    vex_jit_pack_vreg_to_val(b, &st, a, 16u);
                    vex_a64_patch_cbz(b, skIdx, vex_a64_pos(b));
                    vex_a64_movz(b, 0u, 1u, 0u);
                }
                {
                    u32 idx = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_jit_add_patch(&st, idx, st.epilogueLabel, 0u, 0u, 0u);
                }
                break;

            case VEX_OP_RET_VOID_VAL:
                vex_a64_movz(b, 0u, (u16) (st.hasFastAbi ? 0u : 1u), 0u);
                {
                    u32 idx = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_jit_add_patch(&st, idx, st.epilogueLabel, 0u, 0u, 0u);
                }
                break;

            case VEX_OP_TRAP_VAL: {
                u64 fnAddr = 0u;
                fn (*fnPtr)(VexVmThread *, u16, u16, u32) = vex_jit_rt_trap;
                memcpy(&fnAddr, &fnPtr, sizeof(fnAddr));
                vex_a64_mov_reg(b, 0u, 19u);
                vex_a64_movz(b, 1u, a, 0u);
                vex_a64_movz(b, 2u, bOp, 0u);
                vex_a64_mov_imm64(b, 3u, (u64) locLine);
                vex_jit_emit_call_c(b, fnAddr);
                vex_a64_movz(b, 0u, 0u, 0u);
                u32 idx = vex_a64_pos(b);
                vex_a64_b(b, 0);
                vex_jit_add_patch(&st, idx, st.epilogueLabel, 0u, 0u, 0u);
                break;
            }

            default:
                break;
        }
    }

    st.labelOffs[st.epilogueLabel] = vex_a64_pos(b);
    vex_jit_emit_epilogue(b, &st);

    for (u32 pi = 0u; pi < st.patchCount; pi++) {
        VexArm64Patch *p = &st.patches[pi];
        if ((*p).targetId > st.epilogueLabel) {
            continue;
        }
        u32 tgt = st.labelOffs[(*p).targetId];
        if ((*p).kind == 0u) {
            vex_a64_patch_b(b, (*p).instrIdx, tgt);
        } else if ((*p).kind == 1u) {
            vex_a64_patch_bcond(b, (*p).instrIdx, tgt);
        } else if ((*p).kind == 2u || (*p).kind == 3u) {
            vex_a64_patch_cbz(b, (*p).instrIdx, tgt);
        }
    }

    vex_jit_free_state(&st);
    free(optInstrs);
    free(optLabelPcs);
}

bool vex_jit_is_supported(void)
{
#if defined(__APPLE__) && defined(__aarch64__)
    return true;
#else
    return false;
#endif
}

VexJitContext *vex_jit_create(VexArena *arena)
{
    VexJitContext *ctx = (VexJitContext *) calloc(1u, sizeof(VexJitContext));
    if (!ctx) {
        return nullptr;
    }
    (*ctx).arena = arena;
    return ctx;
}

fn vex_jit_destroy(VexJitContext *ctx)
{
    if (!ctx) {
        return;
    }
#if defined(__APPLE__) && defined(__aarch64__)
    if ((*ctx).execMem && (*ctx).execSize > 0u) {
        munmap((*ctx).execMem, (*ctx).execSize);
    }
#endif
    free((*ctx).units);
    free((*ctx).methods);
    free((*ctx).hostFns);
    free(ctx);
}

bool vex_jit_register_host_fn(VexJitContext *ctx, const char * name, VexJitHostCallback fnPtr)
{
    if (!ctx || !name || !fnPtr) {
        return false;
    }
    if ((*ctx).hostFnCount >= (*ctx).hostFnCap) {
        u32 nc = (*ctx).hostFnCap == 0u ? 16u : (*ctx).hostFnCap * 2u;
        VexJitHostFn *nf = (VexJitHostFn *) realloc((*ctx).hostFns, (bytes) nc * sizeof(VexJitHostFn));
        if (!nf) {
            return false;
        }
        (*ctx).hostFns = nf;
        (*ctx).hostFnCap = nc;
    }
    (*ctx).hostFns[(*ctx).hostFnCount].name = name;
    (*ctx).hostFns[(*ctx).hostFnCount].callback = fnPtr;
    (*ctx).hostFnCount = (*ctx).hostFnCount + 1u;
    return true;
}

bool vex_jit_add_unit(VexJitContext *ctx, VexVmUnit *unit)
{
    if (!ctx || !unit) {
        return false;
    }
    for (u32 i = 0u; i < (*ctx).unitCount; i++) {
        if ((*ctx).units[i] == unit ||
            ((*unit).symbolPrefix && (*(*ctx).units[i]).symbolPrefix &&
             (*unit).symbolPrefix[0] != '\0' &&
             vex_cstr_eq((*(*ctx).units[i]).symbolPrefix, (*unit).symbolPrefix))) {
            return true;
        }
    }
    if ((*ctx).unitCount >= (*ctx).unitCap) {
        u32 nc = (*ctx).unitCap == 0u ? 8u : (*ctx).unitCap * 2u;
        VexVmUnit **nu = (VexVmUnit **) realloc((*ctx).units, (bytes) nc * sizeof(VexVmUnit *));
        if (!nu) {
            return false;
        }
        (*ctx).units = nu;
        (*ctx).unitCap = nc;
    }
    (*ctx).units[(*ctx).unitCount] = unit;
    (*ctx).unitCount = (*ctx).unitCount + 1u;
    return true;
}

static bool vex_jit_file_exists(const char * path)
{
    if (!path || path[0] == '\0') {
        return false;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    fclose(f);
    return true;
}

static bool vex_jit_resolve_dep(const char * fromPath, const char * depPath,
                                const char *const *searchDirs, u32 searchDirCount,
                                char *outBuf, bytes outCap)
{
    if (!depPath || depPath[0] == '\0') {
        return false;
    }
    if (vex_jit_file_exists(depPath)) {
        snprintf(outBuf, outCap, "%s", depPath);
        return true;
    }
    const char *slash = strrchr(fromPath ? fromPath : "", '/');
    if (slash) {
        bytes dirLen = (bytes) (slash - fromPath);
        if (dirLen < outCap - 16u) {
            snprintf(outBuf, outCap, "%.*s/%s", (int) dirLen, fromPath, depPath);
            if (vex_jit_file_exists(outBuf)) {
                return true;
            }
            snprintf(outBuf, outCap, "%.*s/extern/%s", (int) dirLen, fromPath, depPath);
            if (vex_jit_file_exists(outBuf)) {
                return true;
            }
            snprintf(outBuf, outCap, "%.*s/%s.vexc", (int) dirLen, fromPath, depPath);
            if (vex_jit_file_exists(outBuf)) {
                return true;
            }
        }
    }
    for (u32 i = 0u; i < searchDirCount; i++) {
        if (!searchDirs || !searchDirs[i]) {
            continue;
        }
        snprintf(outBuf, outCap, "%s/%s", searchDirs[i], depPath);
        if (vex_jit_file_exists(outBuf)) {
            return true;
        }
        snprintf(outBuf, outCap, "%s/%s.vexc", searchDirs[i], depPath);
        if (vex_jit_file_exists(outBuf)) {
            return true;
        }
    }
    return false;
}

bool vex_jit_load_unit_file(VexJitContext *ctx, VexArena *arena, const char * path,
                            const char *const *searchDirs, u32 searchDirCount,
                            VexVmUnit **outMain)
{
    if (!ctx || !arena || !path) {
        return false;
    }
    u64 hid = 0u;
    VexVmUnit *unit = (VexVmUnit *) vex_arena_try_alloc(arena, 0x564D0002ULL, sizeof(VexVmUnit), &hid);
    if (!unit) {
        return false;
    }
    memset(unit, 0, sizeof(VexVmUnit));
    bytes pLen = (bytes) strlen(path);
    bool isVexSrc = (pLen >= 4u && strcmp(path + pLen - 4u, ".vex") == 0);
    bool loadOk = false;
    if (isVexSrc) {
        u8 *rawBytes = nullptr;
        bytes rawLen = 0u;
        if (vex_vm_compile_vex_file(path, &rawBytes, &rawLen)) {
            loadOk = vex_vm_load_bytes(arena, rawBytes, rawLen, path, unit);
            vex_vm_free_compiled_bytes(rawBytes);
        }
    } else {
        loadOk = vex_vm_load_file(arena, path, unit);
    }
    if (!loadOk) {
        return false;
    }
    char normPath[1024];
    const char *cmpPath = realpath(path, normPath) ? normPath : path;
    bytes cpLen = (bytes) strlen(cmpPath);
    u64 pathHid = 0u;
    char *savedPath = (char *) vex_arena_try_alloc(arena, 0x564D0009ULL, cpLen + 1u, &pathHid);
    if (savedPath) {
        memcpy(savedPath, cmpPath, cpLen + 1u);
        (*unit).loadedPath = savedPath;
    }
    for (u32 ui = 0u; ui < (*ctx).unitCount; ui++) {
        VexVmUnit *eu = (*ctx).units[ui];
        if (!eu) {
            continue;
        }
        if ((*eu).loadedPath && (*unit).loadedPath &&
            strcmp((*eu).loadedPath, (*unit).loadedPath) == 0) {
            if (outMain) {
                *outMain = eu;
            }
            return true;
        }
        if (!(*eu).loadedPath && (*eu).className && (*unit).className &&
            strcmp((*eu).className, (*unit).className) == 0) {
            if (outMain) {
                *outMain = eu;
            }
            return true;
        }
    }
    if (!vex_jit_add_unit(ctx, unit)) {
        return false;
    }
    if (outMain) {
        *outMain = unit;
    }
    for (u32 di = 0u; di < (*unit).depCount; di++) {
        const VexVmDep *dep = &(*unit).deps[di];
        if ((*dep).kind != 0u || !(*dep).path || (*dep).path[0] == '\0') {
            continue;
        }
        bool dup = false;
        if ((*dep).alias && (*dep).alias[0] != '\0') {
            for (u32 ui = 0u; ui < (*ctx).unitCount; ui++) {
                if ((*ctx).units[ui] && (*(*ctx).units[ui]).symbolPrefix &&
                    strcmp((*(*ctx).units[ui]).symbolPrefix, (*dep).alias) == 0) {
                    dup = true;
                    break;
                }
            }
        }
        if (dup) {
            continue;
        }
        char resolved[1024];
        if (vex_jit_resolve_dep(path, (*dep).path, searchDirs, searchDirCount, resolved, sizeof(resolved))) {
            VexVmUnit *sub = nullptr;
            if (vex_jit_load_unit_file(ctx, arena, resolved, searchDirs, searchDirCount, &sub) &&
                sub && (*dep).alias && (*dep).alias[0] != '\0') {
                (*sub).symbolPrefix = (*dep).alias;
            }
        }
    }
    return true;
}

bool vex_jit_compile_all(VexJitContext *ctx)
{
#if defined(__APPLE__) && defined(__aarch64__)
    if (!ctx || (*ctx).unitCount == 0u) {
        return false;
    }
    for (u32 ui = 0u; ui < (*ctx).unitCount; ui++) {
        const VexVmUnit *u = (*ctx).units[ui];
        for (u32 mi = 0u; mi < (*u).methodCount; mi++) {
            const VexVmMethod *m = &(*u).methods[mi];
            for (u32 pc = 0u; pc < (*m).instrCount; pc++) {
                if ((*m).instrs[pc].op == VEX_OP_ALLOC_SLICE_VAL && (*m).instrs[pc].d == 1u) {
                    return false;
                }
            }
        }
    }
    i64 t0 = vex_sys_time_nanos();
    u32 totalMethods = 0u;
    for (u32 ui = 0u; ui < (*ctx).unitCount; ui++) {
        totalMethods = totalMethods + (*(*ctx).units[ui]).methodCount;
    }
    (*ctx).methods = totalMethods > 0u ? (VexJitMethod *) calloc(totalMethods, sizeof(VexJitMethod)) : nullptr;
    (*ctx).methodCount = totalMethods;
    (*ctx).methodCap = totalMethods;

    u32 g = 0u;
    for (u32 ui = 0u; ui < (*ctx).unitCount; ui++) {
        const VexVmUnit *u = (*ctx).units[ui];
        for (u32 mi = 0u; mi < (*u).methodCount; mi++) {
            (*ctx).methods[g].unitIdx = ui;
            (*ctx).methods[g].methodIdx = mi;
            (*ctx).methods[g].unit = u;
            (*ctx).methods[g].method = &(*u).methods[mi];
            const VexVmMethod *m = &(*u).methods[mi];
            const char * retTy = vex_jit_name_str(u, (*m).retTypeIdx);
            bool retSl = ((*m).retFlags & VEX_CPARAM_SLICE) != 0u;
            u8 rk = vex_jit_type_kind(retTy, retSl);
            bool fast = ((*m).paramCount <= 7u) && ((*m).flags & VEX_CFN_SCRUB_FRAME) == 0u &&
                        !retSl && !vex_jit_is_pair_kind(rk) && rk != (u8) VEX_JK_WIDE;
            for (u16 p = 0u; p < (*m).paramCount && fast; p++) {
                bool pSl = ((*m).params[p].flags & (VEX_CPARAM_SLICE | VEX_CPARAM_VARIADIC)) != 0u;
                const char * pt = vex_jit_name_str(u, (*m).params[p].typeIdx);
                if (!vex_jit_is_scalar_kind(vex_jit_type_kind(pt, pSl))) {
                    fast = false;
                }
            }
            (*ctx).methods[g].hasFastAbi = fast;
            g = g + 1u;
        }
    }

    VexArm64Buf buf;
    vex_a64_buf_init(&buf);
    VexJitUnitPlan plan;
    memset(&plan, 0, sizeof(plan));

    g = 0u;
    for (u32 ui = 0u; ui < (*ctx).unitCount; ui++) {
        const VexVmUnit *u = (*ctx).units[ui];
        for (u32 mi = 0u; mi < (*u).methodCount; mi++) {
            vex_jit_compile_method(ctx, &plan, &buf, ui, mi, g);
            g = g + 1u;
        }
    }

    for (u32 pi = 0u; pi < plan.callPatchCount; pi++) {
        u32 idx = plan.callPatches[pi].instrIdx;
        u32 tm = plan.callPatches[pi].targetMethodIdx;
        if (tm < (*ctx).methodCount) {
            vex_a64_patch_bl(&buf, idx, (*ctx).methods[tm].fastOff / 4u);
        }
    }
    free(plan.callPatches);

    if (buf.oom || buf.len == 0u) {
        vex_a64_buf_free(&buf);
        return false;
    }

    bytes codeBytes = (bytes) buf.len * 4u;
    bytes mapSize = (codeBytes + 16383u) & ~(bytes) 16383u;
    void *mem = mmap(nullptr, mapSize, PROT_READ | PROT_WRITE | PROT_EXEC,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT, -1, 0);
    if (mem == MAP_FAILED) {
        vex_a64_buf_free(&buf);
        return false;
    }

    pthread_jit_write_protect_np(0);
    memcpy(mem, buf.code, codeBytes);
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(mem, codeBytes);

    (*ctx).execMem = mem;
    (*ctx).execSize = mapSize;
    (*ctx).codeBytes = (u32) codeBytes;
    (*ctx).compileNanos = (u64) (vex_sys_time_nanos() - t0);
    vex_a64_buf_free(&buf);
    return true;
#else
    (void) ctx;
    return false;
#endif
}

const VexJitMethod *vex_jit_find(const VexJitContext *ctx, const char * classOrPrefix, const char * methodName)
{
    if (!ctx || !methodName) {
        return nullptr;
    }
    u32 idx = vex_jit_find_method_idx(ctx, nullptr, classOrPrefix, methodName);
    if (idx == 0xFFFFFFFFu) {
        return nullptr;
    }
    return &(*ctx).methods[idx];
}

bool vex_jit_call_method(VexJitContext *ctx, VexVmThread *t, const VexJitMethod *jm,
                         const VexVmVal *args, u16 argc, VexVmVal *outRet)
{
    if (!ctx || !t || !jm || !(*ctx).execMem) {
        return false;
    }
    if (outRet) {
        memset(outRet, 0, sizeof(VexVmVal));
    }
    u8 *base = (u8 *) (*ctx).execMem;
    if ((*jm).hasFastAbi) {
        u64 av[7];
        memset(av, 0, sizeof(av));
        for (u16 p = 0u; p < (*jm).paramCount && p < argc && p < 7u; p++) {
            av[p] = args[p].u;
        }
        void *raw = base + (*jm).fastOff;
        VexJitFastFn fnPtr = nullptr;
        memcpy(&fnPtr, &raw, sizeof(fnPtr));
        u64 res = fnPtr(t, av[0], av[1], av[2], av[3], av[4], av[5], av[6]);
        if (outRet) {
            (*outRet).u = res;
        }
        return !(*t).denied && !(*t).trapped;
    }
    void *raw = base + (*jm).entryOff;
    VexJitUniformFn fnPtr = nullptr;
    memcpy(&fnPtr, &raw, sizeof(fnPtr));
    bool ok = fnPtr(t, args, argc, outRet);
    return ok && !(*t).denied && !(*t).trapped;
}

i32 vex_jit_run_entry(VexJitContext *ctx, VexVmThread *t, const char *methodName,
                      i32 argc, char **argv)
{
    if (!ctx || !t || !(*t).unit) {
        return 1;
    }
    const char * targetName = (methodName && methodName[0] != '\0') ? methodName : "main";
    const VexVmUnit *unit = (*t).unit;
    const char * unitName = (*unit).className ? (*unit).className : (*t).sourceTag;
    if (!vex_vm_check_cap_gate(t, (*unit).requiredCaps, unitName)) {
        return 77;
    }
    u32 mainIdx = vex_jit_find_method_idx(ctx, unit, nullptr, targetName);
    if (mainIdx == 0xFFFFFFFFu) {
        fprintf(stderr, "error: [VEX-JIT]: no '%s' method found in '%s'\n", targetName, (*t).sourceTag);
        return 1;
    }
    const VexJitMethod *mainJm = &(*ctx).methods[mainIdx];
    VexVmVal entryArgs[1];
    u16 entryArgc = 0u;
    memset(entryArgs, 0, sizeof(entryArgs));
    if ((*(*mainJm).method).paramCount >= 1u) {
        VexSlice_string sl = vex_args_from_argv((*t).arena, argc, argv);
        entryArgs[0].slice.ptr = sl.ptr;
        entryArgs[0].slice.len = sl.len;
        entryArgc = 1u;
    }
    VexVmVal ret;
    memset(&ret, 0, sizeof(ret));
    if (!vex_jit_call_method(ctx, t, mainJm, entryArgs, entryArgc, &ret)) {
        return (*t).denied ? 77 : ((*t).exitCode != 0 ? (*t).exitCode : 1);
    }
    const char * retType = vex_jit_name_str(unit, (*(*mainJm).method).retTypeIdx);
    if (vex_cstr_eq(retType, "fn") || vex_cstr_eq(retType, "void") || retType[0] == '\0') {
        return 0;
    }
    return (i32) ret.i;
}

i32 vex_jit_run_main(VexJitContext *ctx, VexVmThread *t, i32 argc, char **argv)
{
    return vex_jit_run_entry(ctx, t, "main", argc, argv);
}
