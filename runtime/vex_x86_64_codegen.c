#include "vex_x86_64_codegen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void vex_x64_fixlist_init(VexX64FixList *fl)
{
    (*fl).items = nullptr;
    (*fl).len = 0u;
    (*fl).cap = 0u;
    (*fl).oom = false;
}

static void vex_x64_fixlist_free(VexX64FixList *fl)
{
    if ((*fl).items) {
        free((*fl).items);
    }
    (*fl).items = nullptr;
    (*fl).len = 0u;
    (*fl).cap = 0u;
    (*fl).oom = false;
}

static void vex_x64_fixlist_push(VexX64FixList *fl, u32 patchOff, u32 targetId, u8 kind)
{
    if ((*fl).oom) {
        return;
    }
    if ((*fl).len >= (*fl).cap) {
        u32 ncap = (*fl).cap > 0u ? (*fl).cap * 2u : 128u;
        VexX64Fixup *ni = (VexX64Fixup *) realloc((*fl).items, (size_t) ncap * sizeof(VexX64Fixup));
        if (!ni) {
            (*fl).oom = true;
            return;
        }
        (*fl).items = ni;
        (*fl).cap = ncap;
    }
    (*fl).items[(*fl).len].patchOff = patchOff;
    (*fl).items[(*fl).len].targetId = targetId;
    (*fl).items[(*fl).len].kind = kind;
    (*fl).len = (*fl).len + 1u;
}

static u32 vex_x64_align_up_u32(u32 v, u32 align)
{
    return (v + align - 1u) & ~(align - 1u);
}

static const char *vex_x64_name_str(const VexVmUnit *u, u16 idx)
{
    if (!u || !(*u).names || idx >= (*u).nameCount) {
        return nullptr;
    }
    return (*u).names[idx].text;
}

static u32 vex_x64_name_len(const VexVmUnit *u, u16 idx)
{
    if (!u || !(*u).names || idx >= (*u).nameCount) {
        return 0u;
    }
    return (u32) (*u).names[idx].len;
}

static bool vex_x64_file_readable(const char *path)
{
    return path && path[0] != '\0' && access(path, R_OK) == 0;
}

static bool vex_x64_resolve_dep_path(const char *fromPath, const char *depPath,
                                     const char *const *searchDirs, u32 searchDirCount,
                                     char *outBuf, size_t outCap)
{
    if (!depPath || depPath[0] == '\0') {
        return false;
    }
    if (vex_x64_file_readable(depPath)) {
        snprintf(outBuf, outCap, "%s", depPath);
        return true;
    }
    if (fromPath) {
        const char *slash = strrchr(fromPath, '/');
        if (slash && slash > fromPath) {
            int dirLen = (int) (slash - fromPath);
            snprintf(outBuf, outCap, "%.*s/%s", dirLen, fromPath, depPath);
            if (vex_x64_file_readable(outBuf)) {
                return true;
            }
            snprintf(outBuf, outCap, "%.*s/extern/%s", dirLen, fromPath, depPath);
            if (vex_x64_file_readable(outBuf)) {
                return true;
            }
            snprintf(outBuf, outCap, "%.*s/../extern/%s", dirLen, fromPath, depPath);
            if (vex_x64_file_readable(outBuf)) {
                return true;
            }
        }
    }
    snprintf(outBuf, outCap, "extern/%s", depPath);
    if (vex_x64_file_readable(outBuf)) {
        return true;
    }
    for (u32 s = 0u; s < searchDirCount; s++) {
        if (!searchDirs || !searchDirs[s]) {
            continue;
        }
        snprintf(outBuf, outCap, "%s/%s", searchDirs[s], depPath);
        if (vex_x64_file_readable(outBuf)) {
            return true;
        }
        snprintf(outBuf, outCap, "%s/extern/%s", searchDirs[s], depPath);
        if (vex_x64_file_readable(outBuf)) {
            return true;
        }
    }
    return false;
}

static bool vex_x64_units_has_path(VexVmUnit *const *units, u32 unitCount, const char *path)
{
    if (!path) {
        return false;
    }
    for (u32 i = 0u; i < unitCount; i++) {
        if (units[i] && (*units[i]).loadedPath && strcmp((*units[i]).loadedPath, path) == 0) {
            return true;
        }
    }
    return false;
}

static bool vex_x64_units_has_class(VexVmUnit *const *units, u32 unitCount, const char *className)
{
    if (!className || className[0] == '\0') {
        return false;
    }
    for (u32 i = 0u; i < unitCount; i++) {
        if (units[i] && (*units[i]).className && strcmp((*units[i]).className, className) == 0) {
            return true;
        }
    }
    return false;
}

bool vex_x64_load_units(VexArena *arena, const char *vexcPath,
                        const char *const *extraVexcPaths, u32 extraCount,
                        const char *const *searchDirs, u32 searchDirCount,
                        VexVmUnit **outUnits, u32 maxUnits, u32 *outUnitCount)
{
    if (!arena || !vexcPath || !outUnits || maxUnits == 0u || !outUnitCount) {
        return false;
    }
    *outUnitCount = 0u;

    VexVmUnit *entry = (VexVmUnit *) vex_arena_alloc(arena, 0ULL, sizeof(VexVmUnit), nullptr);
    if (!entry) {
        return false;
    }
    memset(entry, 0, sizeof(VexVmUnit));
    if (!vex_vm_load_file(arena, vexcPath, entry)) {
        return false;
    }
    outUnits[0] = entry;
    u32 count = 1u;

    for (u32 e = 0u; e < extraCount && count < maxUnits; e++) {
        const char *ep = extraVexcPaths ? extraVexcPaths[e] : nullptr;
        if (!ep || ep[0] == '\0' || vex_x64_units_has_path(outUnits, count, ep)) {
            continue;
        }
        VexVmUnit *eu = (VexVmUnit *) vex_arena_alloc(arena, 0ULL, sizeof(VexVmUnit), nullptr);
        if (!eu) {
            return false;
        }
        memset(eu, 0, sizeof(VexVmUnit));
        if (!vex_vm_load_file(arena, ep, eu)) {
            fprintf(stderr, "error: [X86_64]: cannot load extra unit '%s'\n", ep);
            return false;
        }
        if ((*eu).className && vex_x64_units_has_class(outUnits, count, (*eu).className)) {
            continue;
        }
        outUnits[count] = eu;
        count = count + 1u;
    }

    for (u32 ui = 0u; ui < count; ui++) {
        const VexVmUnit *cur = outUnits[ui];
        for (u32 d = 0u; d < (*cur).depCount && count < maxUnits; d++) {
            if ((*cur).deps[d].kind != 0u) {
                continue;
            }
            const char *depPath = (*cur).deps[d].path;
            size_t dlen = depPath ? strlen(depPath) : 0u;
            if (dlen < 5u || strcmp(depPath + dlen - 5u, ".vexc") != 0) {
                continue;
            }
            char resolved[1024];
            if (!vex_x64_resolve_dep_path((*cur).loadedPath, depPath, searchDirs, searchDirCount,
                                          resolved, sizeof(resolved))) {
                continue;
            }
            if (vex_x64_units_has_path(outUnits, count, resolved)) {
                continue;
            }
            VexVmUnit *du = (VexVmUnit *) vex_arena_alloc(arena, 0ULL, sizeof(VexVmUnit), nullptr);
            if (!du) {
                return false;
            }
            memset(du, 0, sizeof(VexVmUnit));
            if (!vex_vm_load_file(arena, resolved, du)) {
                continue;
            }
            if ((*du).className && vex_x64_units_has_class(outUnits, count, (*du).className)) {
                continue;
            }
            outUnits[count] = du;
            count = count + 1u;
        }
    }

    *outUnitCount = count;
    return true;
}

static const char *vex_x64_simple_name(const char *s)
{
    if (!s) {
        return nullptr;
    }
    const char *dot = strrchr(s, '.');
    return dot ? (dot + 1) : s;
}

static u32 vex_x64_find_unit_by_class(const VexX64ModuleCtx *mod, const char *className)
{
    if (!mod || !className || className[0] == '\0') {
        return 0xFFFFFFFFu;
    }
    const char *wantSimple = vex_x64_simple_name(className);
    for (u32 i = 0u; i < (*mod).unitCount; i++) {
        const VexVmUnit *u = (*mod).units[i];
        if (!u || !(*u).className) {
            continue;
        }
        if (strcmp((*u).className, className) == 0) {
            return i;
        }
    }
    for (u32 i = 0u; i < (*mod).unitCount; i++) {
        const VexVmUnit *u = (*mod).units[i];
        if (!u || !(*u).className) {
            continue;
        }
        const char *uSimple = vex_x64_simple_name((*u).className);
        if (uSimple && wantSimple && strcmp(uSimple, wantSimple) == 0) {
            return i;
        }
    }
    return 0xFFFFFFFFu;
}

static u32 vex_x64_find_method_in_unit(const VexX64ModuleCtx *mod, u32 unitIdx,
                                       const char *methodName, u32 argCount, bool matchArity)
{
    if (!mod || unitIdx >= (*mod).unitCount || !methodName) {
        return 0xFFFFFFFFu;
    }
    const VexVmUnit *u = (*mod).units[unitIdx];
    u32 base = (*mod).unitMethodBase[unitIdx];
    for (u32 i = 0u; i < (*u).methodCount; i++) {
        const char *mn = vex_x64_name_str(u, (*u).methods[i].nameIdx);
        if (mn && strcmp(mn, methodName) == 0) {
            if (!matchArity || (*u).methods[i].paramCount == argCount) {
                return base + i;
            }
        }
    }
    return 0xFFFFFFFFu;
}

static u32 vex_x64_find_method_chain(const VexX64ModuleCtx *mod, u32 startUnitIdx,
                                     const char *methodName, u32 argCount)
{
    u32 cur = startUnitIdx;
    for (u32 hop = 0u; hop < 16u && cur < (*mod).unitCount; hop++) {
        u32 hit = vex_x64_find_method_in_unit(mod, cur, methodName, argCount, true);
        if (hit != 0xFFFFFFFFu) {
            return hit;
        }
        const VexVmUnit *u = (*mod).units[cur];
        const char *parentName = vex_x64_name_str(u, (*u).parentTypeIdx);
        if (!parentName || parentName[0] == '\0') {
            break;
        }
        cur = vex_x64_find_unit_by_class(mod, parentName);
    }
    cur = startUnitIdx;
    for (u32 hop = 0u; hop < 16u && cur < (*mod).unitCount; hop++) {
        u32 hit = vex_x64_find_method_in_unit(mod, cur, methodName, argCount, false);
        if (hit != 0xFFFFFFFFu) {
            return hit;
        }
        const VexVmUnit *u = (*mod).units[cur];
        const char *parentName = vex_x64_name_str(u, (*u).parentTypeIdx);
        if (!parentName || parentName[0] == '\0') {
            break;
        }
        cur = vex_x64_find_unit_by_class(mod, parentName);
    }
    return 0xFFFFFFFFu;
}

static u32 vex_x64_resolve_method(const VexX64ModuleCtx *mod, u32 curUnitIdx,
                                  const char *classNameOpt, const char *methodName, u32 argCount)
{
    if (!mod || !methodName) {
        return 0xFFFFFFFFu;
    }
    if (classNameOpt && classNameOpt[0] != '\0') {
        u32 targetUnit = vex_x64_find_unit_by_class(mod, classNameOpt);
        if (targetUnit != 0xFFFFFFFFu) {
            u32 hit = vex_x64_find_method_chain(mod, targetUnit, methodName, argCount);
            if (hit != 0xFFFFFFFFu) {
                return hit;
            }
        }
    }
    if (!classNameOpt) {
        u32 hit = vex_x64_find_method_chain(mod, curUnitIdx, methodName, argCount);
        if (hit != 0xFFFFFFFFu) {
            return hit;
        }
    }
    for (u32 u = 0u; u < (*mod).unitCount; u++) {
        u32 hit = vex_x64_find_method_in_unit(mod, u, methodName, argCount, true);
        if (hit != 0xFFFFFFFFu) {
            return hit;
        }
    }
    for (u32 u = 0u; u < (*mod).unitCount; u++) {
        u32 hit = vex_x64_find_method_in_unit(mod, u, methodName, argCount, false);
        if (hit != 0xFFFFFFFFu) {
            return hit;
        }
    }
    return 0xFFFFFFFFu;
}

static bool vex_x64_find_field_by_name_in_unit(const VexVmUnit *u, const char *fieldName,
                                               u32 *outOff, u32 *outSize)
{
    if (!u || !fieldName) {
        return false;
    }
    for (u32 f = 0u; f < (*u).fieldCount; f++) {
        const char *fname = vex_x64_name_str(u, (*u).fields[f].nameIdx);
        if (fname && strcmp(fname, fieldName) == 0) {
            *outOff = (*u).fields[f].offsetBytes;
            *outSize = (*u).fields[f].sizeBytes;
            return true;
        }
    }
    return false;
}

static bool vex_x64_resolve_field(const VexX64ModuleCtx *mod, const VexVmUnit *curUnit,
                                  const VexVmMethod *m, u16 objReg, u16 fieldNameIdx,
                                  u32 *outOff, u32 *outSize)
{
    const char *fnm = vex_x64_name_str(curUnit, fieldNameIdx);
    if (!fnm) {
        return false;
    }
    if (strcmp(fnm, "_coexist_tag") == 0) {
        *outOff = 0u;
        *outSize = 8u;
        return true;
    }
    if (strcmp(fnm, "_coexist_val") == 0) {
        *outOff = 8u;
        *outSize = 8u;
        return true;
    }
    if (m && (*m).regTypes && objReg < (*m).regCount) {
        const char *objType = vex_x64_name_str(curUnit, (*m).regTypes[objReg].typeIdx);
        if (objType && objType[0] != '\0') {
            u32 cur = vex_x64_find_unit_by_class(mod, objType);
            for (u32 hop = 0u; hop < 16u && cur < (*mod).unitCount; hop++) {
                const VexVmUnit *tu = (*mod).units[cur];
                if (vex_x64_find_field_by_name_in_unit(tu, fnm, outOff, outSize)) {
                    return true;
                }
                const char *parentName = vex_x64_name_str(tu, (*tu).parentTypeIdx);
                if (!parentName || parentName[0] == '\0') {
                    break;
                }
                cur = vex_x64_find_unit_by_class(mod, parentName);
            }
        }
    }
    if (vex_vm_find_field_meta(curUnit, fieldNameIdx, outOff, outSize)) {
        return true;
    }
    for (u32 u = 0u; u < (*mod).unitCount; u++) {
        if (vex_x64_find_field_by_name_in_unit((*mod).units[u], fnm, outOff, outSize)) {
            return true;
        }
    }
    return false;
}

static u32 vex_x64_resolve_alloc_size(const VexX64ModuleCtx *mod, const VexVmUnit *curUnit,
                                      const VexVmMethod *m, const VexVmInstr *ins)
{
    u32 objBytes = (u32) (*ins).imm;
    const char *tn = vex_x64_name_str(curUnit, (*ins).a);
    if (tn && strcmp(tn, "coexist") == 0 && objBytes < 16u) {
        objBytes = 16u;
    }
    if (objBytes == 0u) {
        const char *wantType = tn;
        if ((!wantType || wantType[0] == '\0') && m && (*m).regTypes && (*ins).dst < (*m).regCount) {
            wantType = vex_x64_name_str(curUnit, (*m).regTypes[(*ins).dst].typeIdx);
        }
        if (wantType && wantType[0] != '\0') {
            u32 tuIdx = vex_x64_find_unit_by_class(mod, wantType);
            if (tuIdx != 0xFFFFFFFFu && (*(*mod).units[tuIdx]).structSize > 0u) {
                objBytes = (*(*mod).units[tuIdx]).structSize;
            }
        }
    }
    if (objBytes == 0u) {
        objBytes = (*curUnit).structSize > 0u ? (*curUnit).structSize : 8u;
    }
    if (objBytes < 8u) {
        objBytes = 8u;
    }
    return objBytes;
}

static u32 vex_x64_intern_ro_str(VexX64Buf *rodata, const char *s, u32 slen)
{
    while (((*rodata).len & 7u) != 0u) {
        vex_x64_emit_u8(rodata, 0u);
    }
    u32 off = (*rodata).len;
    vex_x64_emit_u64(rodata, (u64) slen);
    for (u32 i = 0u; i < slen; i++) {
        vex_x64_emit_u8(rodata, (u8) s[i]);
    }
    vex_x64_emit_u8(rodata, 0u);
    return off;
}

static void vex_x64_emit_stub_call(VexX64Buf *code, VexX64FixList *gfix, u32 stubId)
{
    u32 off = vex_x64_call_rel32(code);
    vex_x64_fixlist_push(gfix, off, stubId, (u8) VEX_X64_FIX_CALL_STUB);
}

static void vex_x64_emit_exit(VexX64Buf *code, VexX64FixList *gfix, VexX64TargetOs targetOs)
{
    if (targetOs == VEX_X64_OS_MACOS) {
        vex_x64_mov_rr(code, VEX_X64_RDI, VEX_X64_RAX);
        vex_x64_mov_imm32(code, VEX_X64_RAX, 0x02000001u);
        vex_x64_syscall(code);
    } else if (targetOs == VEX_X64_OS_LINUX) {
        vex_x64_mov_rr(code, VEX_X64_RDI, VEX_X64_RAX);
        vex_x64_mov_imm32(code, VEX_X64_RAX, 60u);
        vex_x64_syscall(code);
    } else {
        vex_x64_mov_rr(code, VEX_X64_RCX, VEX_X64_RAX);
        vex_x64_sub_rsp_imm32(code, 32u);
        u32 iatOff = vex_x64_call_mem_rip_rel32(code);
        vex_x64_fixlist_push(gfix, iatOff, 0u, (u8) VEX_X64_FIX_WIN_IAT_EXITPROCESS);
    }
}

static void vex_x64_emit_runtime_stubs(VexX64Buf *code, VexX64FixList *gfix,
                                       VexX64TargetOs targetOs,
                                       u32 stubOffs[VEX_X64_STUB_COUNT])
{
    stubOffs[VEX_X64_STUB_WRITE_RAW] = (*code).len;
    if (targetOs == VEX_X64_OS_WINDOWS) {
        vex_x64_push_reg(code, VEX_X64_RBP);
        vex_x64_mov_rr(code, VEX_X64_RBP, VEX_X64_RSP);
        vex_x64_sub_rsp_imm32(code, 64u);
        vex_x64_store_rbp(code, -16, VEX_X64_RDI);
        vex_x64_store_rbp(code, -24, VEX_X64_RSI);
        vex_x64_mov_imm32(code, VEX_X64_RCX, 0xFFFFFFF5u);
        u32 iatGetStd = vex_x64_call_mem_rip_rel32(code);
        vex_x64_fixlist_push(gfix, iatGetStd, 0u, (u8) VEX_X64_FIX_WIN_IAT_GETSTDHANDLE);
        vex_x64_mov_rr(code, VEX_X64_RCX, VEX_X64_RAX);
        vex_x64_load_rbp(code, VEX_X64_RDX, -16);
        vex_x64_load_rbp(code, VEX_X64_R8, -24);
        vex_x64_lea_rbp(code, VEX_X64_R9, -8);
        vex_x64_xor_rr(code, VEX_X64_RAX, VEX_X64_RAX);
        vex_x64_store_rbp(code, -32, VEX_X64_RAX);
        u32 iatWrite = vex_x64_call_mem_rip_rel32(code);
        vex_x64_fixlist_push(gfix, iatWrite, 0u, (u8) VEX_X64_FIX_WIN_IAT_WRITEFILE);
        vex_x64_leave(code);
        vex_x64_ret(code);
    } else {
        vex_x64_mov_rr(code, VEX_X64_RDX, VEX_X64_RSI);
        vex_x64_mov_rr(code, VEX_X64_RSI, VEX_X64_RDI);
        vex_x64_mov_imm32(code, VEX_X64_RDI, 1u);
        vex_x64_mov_imm32(code, VEX_X64_RAX,
                          targetOs == VEX_X64_OS_MACOS ? 0x02000004u : 1u);
        vex_x64_syscall(code);
        vex_x64_ret(code);
    }

    stubOffs[VEX_X64_STUB_ALLOC] = (*code).len;
    vex_x64_push_reg(code, VEX_X64_RBP);
    vex_x64_mov_rr(code, VEX_X64_RBP, VEX_X64_RSP);
    vex_x64_sub_rsp_imm32(code, 32u);
    vex_x64_cmp_ri32(code, VEX_X64_RDI, 8);
    u32 jMinOk = vex_x64_jcc_rel32(code, 0x03u);
    vex_x64_mov_imm32(code, VEX_X64_RDI, 8u);
    vex_x64_patch_u32(code, jMinOk, (u32) ((i32) (*code).len - (i32) (jMinOk + 4u)));
    vex_x64_add_ri32(code, VEX_X64_RDI, 7);
    vex_x64_mov_imm64(code, VEX_X64_RAX, ~7ULL);
    vex_x64_and_rr(code, VEX_X64_RDI, VEX_X64_RAX);
    vex_x64_store_rbp(code, -8, VEX_X64_RDI);
    u32 leaData1 = vex_x64_lea_rip_rel32(code, VEX_X64_R8);
    vex_x64_fixlist_push(gfix, leaData1, 0u, (u8) VEX_X64_FIX_LEA_DATA);
    vex_x64_load_mem64(code, VEX_X64_RAX, VEX_X64_R8, 0);
    vex_x64_mov_rr(code, VEX_X64_RCX, VEX_X64_RAX);
    vex_x64_load_rbp(code, VEX_X64_RDX, -8);
    vex_x64_add_rr(code, VEX_X64_RCX, VEX_X64_RDX);
    vex_x64_load_mem64(code, VEX_X64_RDX, VEX_X64_R8, 8);
    vex_x64_cmp_rr(code, VEX_X64_RCX, VEX_X64_RDX);
    u32 jHaveSpace = vex_x64_jcc_rel32(code, 0x06u);
    vex_x64_mov_imm32(code, VEX_X64_RSI, 65536u);
    vex_x64_load_rbp(code, VEX_X64_RAX, -8);
    vex_x64_cmp_rr(code, VEX_X64_RAX, VEX_X64_RSI);
    u32 jChunkOk = vex_x64_jcc_rel32(code, 0x06u);
    vex_x64_mov_rr(code, VEX_X64_RSI, VEX_X64_RAX);
    vex_x64_add_ri32(code, VEX_X64_RSI, 4095);
    vex_x64_mov_imm64(code, VEX_X64_RDX, ~4095ULL);
    vex_x64_and_rr(code, VEX_X64_RSI, VEX_X64_RDX);
    vex_x64_patch_u32(code, jChunkOk, (u32) ((i32) (*code).len - (i32) (jChunkOk + 4u)));
    vex_x64_store_rbp(code, -16, VEX_X64_RSI);
    if (targetOs == VEX_X64_OS_WINDOWS) {
        vex_x64_xor_rr(code, VEX_X64_RCX, VEX_X64_RCX);
        vex_x64_mov_rr(code, VEX_X64_RDX, VEX_X64_RSI);
        vex_x64_mov_imm32(code, VEX_X64_R8, 0x3000u);
        vex_x64_mov_imm32(code, VEX_X64_R9, 0x04u);
        vex_x64_sub_rsp_imm32(code, 32u);
        u32 iatVAlloc = vex_x64_call_mem_rip_rel32(code);
        vex_x64_fixlist_push(gfix, iatVAlloc, 0u, (u8) VEX_X64_FIX_WIN_IAT_VIRTUALALLOC);
        vex_x64_add_rsp_imm32(code, 32u);
    } else {
        vex_x64_xor_rr(code, VEX_X64_RDI, VEX_X64_RDI);
        vex_x64_mov_imm32(code, VEX_X64_RDX, 3u);
        vex_x64_mov_imm32(code, VEX_X64_R10, targetOs == VEX_X64_OS_MACOS ? 0x1002u : 0x22u);
        vex_x64_mov_imm64(code, VEX_X64_R8, ~0ULL);
        vex_x64_xor_rr(code, VEX_X64_R9, VEX_X64_R9);
        vex_x64_mov_imm32(code, VEX_X64_RAX, targetOs == VEX_X64_OS_MACOS ? 0x020000C5u : 9u);
        vex_x64_syscall(code);
    }
    u32 leaData2 = vex_x64_lea_rip_rel32(code, VEX_X64_R8);
    vex_x64_fixlist_push(gfix, leaData2, 0u, (u8) VEX_X64_FIX_LEA_DATA);
    vex_x64_mov_rr(code, VEX_X64_RDX, VEX_X64_RAX);
    vex_x64_load_rbp(code, VEX_X64_RCX, -16);
    vex_x64_add_rr(code, VEX_X64_RDX, VEX_X64_RCX);
    vex_x64_store_mem64(code, VEX_X64_R8, 8, VEX_X64_RDX);
    vex_x64_mov_rr(code, VEX_X64_RCX, VEX_X64_RAX);
    vex_x64_load_rbp(code, VEX_X64_RDX, -8);
    vex_x64_add_rr(code, VEX_X64_RCX, VEX_X64_RDX);
    vex_x64_patch_u32(code, jHaveSpace, (u32) ((i32) (*code).len - (i32) (jHaveSpace + 4u)));
    u32 leaData3 = vex_x64_lea_rip_rel32(code, VEX_X64_R8);
    vex_x64_fixlist_push(gfix, leaData3, 0u, (u8) VEX_X64_FIX_LEA_DATA);
    vex_x64_store_mem64(code, VEX_X64_R8, 0, VEX_X64_RCX);
    vex_x64_leave(code);
    vex_x64_ret(code);

    stubOffs[VEX_X64_STUB_PRINT_STR] = (*code).len;
    vex_x64_push_reg(code, VEX_X64_RBP);
    vex_x64_mov_rr(code, VEX_X64_RBP, VEX_X64_RSP);
    vex_x64_test_rr(code, VEX_X64_RDI, VEX_X64_RDI);
    u32 jNullStr = vex_x64_je_rel32(code);
    vex_x64_load_mem64(code, VEX_X64_RSI, VEX_X64_RDI, 0);
    vex_x64_add_ri32(code, VEX_X64_RDI, 8);
    vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_WRITE_RAW);
    vex_x64_patch_u32(code, jNullStr, (u32) ((i32) (*code).len - (i32) (jNullStr + 4u)));
    vex_x64_leave(code);
    vex_x64_ret(code);

    stubOffs[VEX_X64_STUB_PRINT_NL] = (*code).len;
    vex_x64_push_reg(code, VEX_X64_RBP);
    vex_x64_mov_rr(code, VEX_X64_RBP, VEX_X64_RSP);
    vex_x64_sub_rsp_imm32(code, 16u);
    vex_x64_mov_imm32(code, VEX_X64_RAX, 10u);
    vex_x64_store_rbp(code, -8, VEX_X64_RAX);
    vex_x64_lea_rbp(code, VEX_X64_RDI, -8);
    vex_x64_mov_imm32(code, VEX_X64_RSI, 1u);
    vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_WRITE_RAW);
    vex_x64_leave(code);
    vex_x64_ret(code);

    stubOffs[VEX_X64_STUB_PRINT_I64] = (*code).len;
    vex_x64_push_reg(code, VEX_X64_RBP);
    vex_x64_mov_rr(code, VEX_X64_RBP, VEX_X64_RSP);
    vex_x64_sub_rsp_imm32(code, 48u);
    vex_x64_xor_rr(code, VEX_X64_R8, VEX_X64_R8);
    vex_x64_mov_rr(code, VEX_X64_RAX, VEX_X64_RDI);
    vex_x64_cmp_ri32(code, VEX_X64_RAX, 0);
    u32 jNonNeg = vex_x64_jcc_rel32(code, 0x0Du);
    vex_x64_mov_imm32(code, VEX_X64_R8, 1u);
    vex_x64_neg_r(code, VEX_X64_RAX);
    vex_x64_patch_u32(code, jNonNeg, (u32) ((i32) (*code).len - (i32) (jNonNeg + 4u)));
    vex_x64_lea_rbp(code, VEX_X64_RSI, -1);
    vex_x64_xor_rr(code, VEX_X64_R9, VEX_X64_R9);
    vex_x64_mov_imm32(code, VEX_X64_R10, 10u);
    u32 digitLoop = (*code).len;
    vex_x64_xor_rr(code, VEX_X64_RDX, VEX_X64_RDX);
    vex_x64_div_r(code, VEX_X64_R10);
    vex_x64_add_ri32(code, VEX_X64_RDX, 48);
    vex_x64_store_mem8(code, VEX_X64_RSI, 0, VEX_X64_RDX);
    vex_x64_sub_ri32(code, VEX_X64_RSI, 1);
    vex_x64_add_ri32(code, VEX_X64_R9, 1);
    vex_x64_test_rr(code, VEX_X64_RAX, VEX_X64_RAX);
    u32 jMore = vex_x64_jcc_rel32(code, 0x05u);
    vex_x64_patch_u32(code, jMore, (u32) ((i32) digitLoop - (i32) (jMore + 4u)));
    vex_x64_test_rr(code, VEX_X64_R8, VEX_X64_R8);
    u32 jNoSign = vex_x64_je_rel32(code);
    vex_x64_mov_imm32(code, VEX_X64_RAX, 45u);
    vex_x64_store_mem8(code, VEX_X64_RSI, 0, VEX_X64_RAX);
    vex_x64_sub_ri32(code, VEX_X64_RSI, 1);
    vex_x64_add_ri32(code, VEX_X64_R9, 1);
    vex_x64_patch_u32(code, jNoSign, (u32) ((i32) (*code).len - (i32) (jNoSign + 4u)));
    vex_x64_add_ri32(code, VEX_X64_RSI, 1);
    vex_x64_mov_rr(code, VEX_X64_RDI, VEX_X64_RSI);
    vex_x64_mov_rr(code, VEX_X64_RSI, VEX_X64_R9);
    vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_WRITE_RAW);
    vex_x64_leave(code);
    vex_x64_ret(code);

    stubOffs[VEX_X64_STUB_PRINT_U64] = (*code).len;
    vex_x64_push_reg(code, VEX_X64_RBP);
    vex_x64_mov_rr(code, VEX_X64_RBP, VEX_X64_RSP);
    vex_x64_sub_rsp_imm32(code, 48u);
    vex_x64_mov_rr(code, VEX_X64_RAX, VEX_X64_RDI);
    vex_x64_lea_rbp(code, VEX_X64_RSI, -1);
    vex_x64_xor_rr(code, VEX_X64_R9, VEX_X64_R9);
    vex_x64_mov_imm32(code, VEX_X64_R10, 10u);
    u32 uDigitLoop = (*code).len;
    vex_x64_xor_rr(code, VEX_X64_RDX, VEX_X64_RDX);
    vex_x64_div_r(code, VEX_X64_R10);
    vex_x64_add_ri32(code, VEX_X64_RDX, 48);
    vex_x64_store_mem8(code, VEX_X64_RSI, 0, VEX_X64_RDX);
    vex_x64_sub_ri32(code, VEX_X64_RSI, 1);
    vex_x64_add_ri32(code, VEX_X64_R9, 1);
    vex_x64_test_rr(code, VEX_X64_RAX, VEX_X64_RAX);
    u32 jUMore = vex_x64_jcc_rel32(code, 0x05u);
    vex_x64_patch_u32(code, jUMore, (u32) ((i32) uDigitLoop - (i32) (jUMore + 4u)));
    vex_x64_add_ri32(code, VEX_X64_RSI, 1);
    vex_x64_mov_rr(code, VEX_X64_RDI, VEX_X64_RSI);
    vex_x64_mov_rr(code, VEX_X64_RSI, VEX_X64_R9);
    vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_WRITE_RAW);
    vex_x64_leave(code);
    vex_x64_ret(code);

    stubOffs[VEX_X64_STUB_PRINT_BOOL] = (*code).len;
    vex_x64_push_reg(code, VEX_X64_RBP);
    vex_x64_mov_rr(code, VEX_X64_RBP, VEX_X64_RSP);
    vex_x64_sub_rsp_imm32(code, 16u);
    vex_x64_test_rr(code, VEX_X64_RDI, VEX_X64_RDI);
    u32 jFalse = vex_x64_je_rel32(code);
    vex_x64_mov_imm64(code, VEX_X64_RAX, 0x0000000065757274ULL);
    vex_x64_store_rbp(code, -8, VEX_X64_RAX);
    vex_x64_mov_imm32(code, VEX_X64_RSI, 4u);
    u32 jWriteBool = vex_x64_jmp_rel32(code);
    vex_x64_patch_u32(code, jFalse, (u32) ((i32) (*code).len - (i32) (jFalse + 4u)));
    vex_x64_mov_imm64(code, VEX_X64_RAX, 0x00000065736C6166ULL);
    vex_x64_store_rbp(code, -8, VEX_X64_RAX);
    vex_x64_mov_imm32(code, VEX_X64_RSI, 5u);
    vex_x64_patch_u32(code, jWriteBool, (u32) ((i32) (*code).len - (i32) (jWriteBool + 4u)));
    vex_x64_lea_rbp(code, VEX_X64_RDI, -8);
    vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_WRITE_RAW);
    vex_x64_leave(code);
    vex_x64_ret(code);

    stubOffs[VEX_X64_STUB_PRINT_F64] = (*code).len;
    vex_x64_push_reg(code, VEX_X64_RBP);
    vex_x64_mov_rr(code, VEX_X64_RBP, VEX_X64_RSP);
    vex_x64_sub_rsp_imm32(code, 64u);
    vex_x64_mov_imm64(code, VEX_X64_RAX, 0x8000000000000000ULL);
    vex_x64_test_rr(code, VEX_X64_RDI, VEX_X64_RAX);
    u32 jFPos = vex_x64_je_rel32(code);
    vex_x64_mov_imm64(code, VEX_X64_RCX, 0x7FFFFFFFFFFFFFFFULL);
    vex_x64_and_rr(code, VEX_X64_RDI, VEX_X64_RCX);
    vex_x64_store_rbp(code, -8, VEX_X64_RDI);
    vex_x64_mov_imm32(code, VEX_X64_RAX, 45u);
    vex_x64_store_rbp(code, -16, VEX_X64_RAX);
    vex_x64_lea_rbp(code, VEX_X64_RDI, -16);
    vex_x64_mov_imm32(code, VEX_X64_RSI, 1u);
    vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_WRITE_RAW);
    vex_x64_load_rbp(code, VEX_X64_RDI, -8);
    vex_x64_patch_u32(code, jFPos, (u32) ((i32) (*code).len - (i32) (jFPos + 4u)));
    vex_x64_store_rbp(code, -8, VEX_X64_RDI);
    vex_x64_movq_xmm_gpr(code, 0u, VEX_X64_RDI);
    vex_x64_cvttsd2si(code, VEX_X64_R8, 0u);
    vex_x64_store_rbp(code, -24, VEX_X64_R8);
    vex_x64_mov_rr(code, VEX_X64_RDI, VEX_X64_R8);
    vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_PRINT_U64);
    vex_x64_load_rbp(code, VEX_X64_RDI, -8);
    vex_x64_movq_xmm_gpr(code, 0u, VEX_X64_RDI);
    vex_x64_load_rbp(code, VEX_X64_R8, -24);
    vex_x64_cvtsi2sd(code, 1u, VEX_X64_R8);
    vex_x64_subsd(code, 0u, 1u);
    vex_x64_mov_imm64(code, VEX_X64_RAX, 0x412E848000000000ULL);
    vex_x64_movq_xmm_gpr(code, 1u, VEX_X64_RAX);
    vex_x64_mulsd(code, 0u, 1u);
    vex_x64_mov_imm64(code, VEX_X64_RAX, 0x3FE0000000000000ULL);
    vex_x64_movq_xmm_gpr(code, 1u, VEX_X64_RAX);
    vex_x64_addsd(code, 0u, 1u);
    vex_x64_cvttsd2si(code, VEX_X64_RAX, 0u);
    vex_x64_test_rr(code, VEX_X64_RAX, VEX_X64_RAX);
    u32 jFracZero = vex_x64_je_rel32(code);
    vex_x64_lea_rbp(code, VEX_X64_R8, -40);
    vex_x64_mov_imm32(code, VEX_X64_RCX, 46u);
    vex_x64_store_mem8(code, VEX_X64_R8, 0, VEX_X64_RCX);
    vex_x64_mov_imm32(code, VEX_X64_R9, 6u);
    vex_x64_mov_imm32(code, VEX_X64_R10, 10u);
    u32 fracLoop = (*code).len;
    vex_x64_xor_rr(code, VEX_X64_RDX, VEX_X64_RDX);
    vex_x64_div_r(code, VEX_X64_R10);
    vex_x64_add_ri32(code, VEX_X64_RDX, 48);
    vex_x64_mov_rr(code, VEX_X64_RCX, VEX_X64_R8);
    vex_x64_add_rr(code, VEX_X64_RCX, VEX_X64_R9);
    vex_x64_store_mem8(code, VEX_X64_RCX, 0, VEX_X64_RDX);
    vex_x64_sub_ri32(code, VEX_X64_R9, 1);
    vex_x64_test_rr(code, VEX_X64_R9, VEX_X64_R9);
    u32 jFracMore = vex_x64_jcc_rel32(code, 0x05u);
    vex_x64_patch_u32(code, jFracMore, (u32) ((i32) fracLoop - (i32) (jFracMore + 4u)));
    vex_x64_mov_imm32(code, VEX_X64_R9, 7u);
    u32 trimLoop = (*code).len;
    vex_x64_cmp_ri32(code, VEX_X64_R9, 2);
    u32 jTrimDone = vex_x64_jcc_rel32(code, 0x06u);
    vex_x64_mov_rr(code, VEX_X64_RCX, VEX_X64_R8);
    vex_x64_add_rr(code, VEX_X64_RCX, VEX_X64_R9);
    vex_x64_sub_ri32(code, VEX_X64_RCX, 1);
    vex_x64_load_mem8(code, VEX_X64_RAX, VEX_X64_RCX, 0);
    vex_x64_cmp_ri32(code, VEX_X64_RAX, 48);
    u32 jNotZeroChar = vex_x64_jcc_rel32(code, 0x05u);
    vex_x64_sub_ri32(code, VEX_X64_R9, 1);
    u32 jTrimBack = vex_x64_jmp_rel32(code);
    vex_x64_patch_u32(code, jTrimBack, (u32) ((i32) trimLoop - (i32) (jTrimBack + 4u)));
    u32 writeFracOff = (*code).len;
    vex_x64_patch_u32(code, jTrimDone, (u32) ((i32) writeFracOff - (i32) (jTrimDone + 4u)));
    vex_x64_patch_u32(code, jNotZeroChar, (u32) ((i32) writeFracOff - (i32) (jNotZeroChar + 4u)));
    vex_x64_mov_rr(code, VEX_X64_RDI, VEX_X64_R8);
    vex_x64_mov_rr(code, VEX_X64_RSI, VEX_X64_R9);
    vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_WRITE_RAW);
    vex_x64_patch_u32(code, jFracZero, (u32) ((i32) (*code).len - (i32) (jFracZero + 4u)));
    vex_x64_leave(code);
    vex_x64_ret(code);

    stubOffs[VEX_X64_STUB_I64_TO_STR] = (*code).len;
    vex_x64_push_reg(code, VEX_X64_RBP);
    vex_x64_mov_rr(code, VEX_X64_RBP, VEX_X64_RSP);
    vex_x64_sub_rsp_imm32(code, 64u);
    vex_x64_xor_rr(code, VEX_X64_R8, VEX_X64_R8);
    vex_x64_mov_rr(code, VEX_X64_RAX, VEX_X64_RDI);
    vex_x64_cmp_ri32(code, VEX_X64_RAX, 0);
    u32 jNonNeg2 = vex_x64_jcc_rel32(code, 0x0Du);
    vex_x64_mov_imm32(code, VEX_X64_R8, 1u);
    vex_x64_neg_r(code, VEX_X64_RAX);
    vex_x64_patch_u32(code, jNonNeg2, (u32) ((i32) (*code).len - (i32) (jNonNeg2 + 4u)));
    vex_x64_lea_rbp(code, VEX_X64_RSI, -1);
    vex_x64_xor_rr(code, VEX_X64_R9, VEX_X64_R9);
    vex_x64_mov_imm32(code, VEX_X64_R10, 10u);
    u32 digitLoop2 = (*code).len;
    vex_x64_xor_rr(code, VEX_X64_RDX, VEX_X64_RDX);
    vex_x64_div_r(code, VEX_X64_R10);
    vex_x64_add_ri32(code, VEX_X64_RDX, 48);
    vex_x64_store_mem8(code, VEX_X64_RSI, 0, VEX_X64_RDX);
    vex_x64_sub_ri32(code, VEX_X64_RSI, 1);
    vex_x64_add_ri32(code, VEX_X64_R9, 1);
    vex_x64_test_rr(code, VEX_X64_RAX, VEX_X64_RAX);
    u32 jMore2 = vex_x64_jcc_rel32(code, 0x05u);
    vex_x64_patch_u32(code, jMore2, (u32) ((i32) digitLoop2 - (i32) (jMore2 + 4u)));
    vex_x64_test_rr(code, VEX_X64_R8, VEX_X64_R8);
    u32 jNoSign2 = vex_x64_je_rel32(code);
    vex_x64_mov_imm32(code, VEX_X64_RAX, 45u);
    vex_x64_store_mem8(code, VEX_X64_RSI, 0, VEX_X64_RAX);
    vex_x64_sub_ri32(code, VEX_X64_RSI, 1);
    vex_x64_add_ri32(code, VEX_X64_R9, 1);
    vex_x64_patch_u32(code, jNoSign2, (u32) ((i32) (*code).len - (i32) (jNoSign2 + 4u)));
    vex_x64_add_ri32(code, VEX_X64_RSI, 1);
    vex_x64_store_rbp(code, -40, VEX_X64_RSI);
    vex_x64_store_rbp(code, -48, VEX_X64_R9);
    vex_x64_mov_rr(code, VEX_X64_RDI, VEX_X64_R9);
    vex_x64_add_ri32(code, VEX_X64_RDI, 9);
    vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_ALLOC);
    vex_x64_load_rbp(code, VEX_X64_R9, -48);
    vex_x64_store_mem64(code, VEX_X64_RAX, 0, VEX_X64_R9);
    vex_x64_load_rbp(code, VEX_X64_RSI, -40);
    vex_x64_mov_rr(code, VEX_X64_RDI, VEX_X64_RAX);
    vex_x64_add_ri32(code, VEX_X64_RDI, 8);
    vex_x64_xor_rr(code, VEX_X64_RCX, VEX_X64_RCX);
    u32 copyLoop = (*code).len;
    vex_x64_cmp_rr(code, VEX_X64_RCX, VEX_X64_R9);
    u32 jCopyDone = vex_x64_jcc_rel32(code, 0x03u);
    vex_x64_mov_rr(code, VEX_X64_R8, VEX_X64_RSI);
    vex_x64_add_rr(code, VEX_X64_R8, VEX_X64_RCX);
    vex_x64_load_mem8(code, VEX_X64_RDX, VEX_X64_R8, 0);
    vex_x64_mov_rr(code, VEX_X64_R8, VEX_X64_RDI);
    vex_x64_add_rr(code, VEX_X64_R8, VEX_X64_RCX);
    vex_x64_store_mem8(code, VEX_X64_R8, 0, VEX_X64_RDX);
    vex_x64_add_ri32(code, VEX_X64_RCX, 1);
    u32 jCopyBack = vex_x64_jmp_rel32(code);
    vex_x64_patch_u32(code, jCopyBack, (u32) ((i32) copyLoop - (i32) (jCopyBack + 4u)));
    vex_x64_patch_u32(code, jCopyDone, (u32) ((i32) (*code).len - (i32) (jCopyDone + 4u)));
    vex_x64_leave(code);
    vex_x64_ret(code);

    stubOffs[VEX_X64_STUB_STR_EQ] = (*code).len;
    vex_x64_cmp_rr(code, VEX_X64_RDI, VEX_X64_RSI);
    u32 jEqSame = vex_x64_je_rel32(code);
    vex_x64_test_rr(code, VEX_X64_RDI, VEX_X64_RDI);
    u32 jEqNullA = vex_x64_je_rel32(code);
    vex_x64_test_rr(code, VEX_X64_RSI, VEX_X64_RSI);
    u32 jEqNullB = vex_x64_je_rel32(code);
    vex_x64_load_mem64(code, VEX_X64_RCX, VEX_X64_RDI, 0);
    vex_x64_load_mem64(code, VEX_X64_RDX, VEX_X64_RSI, 0);
    vex_x64_cmp_rr(code, VEX_X64_RCX, VEX_X64_RDX);
    u32 jEqLenNe = vex_x64_jcc_rel32(code, 0x05u);
    vex_x64_xor_rr(code, VEX_X64_R8, VEX_X64_R8);
    u32 strEqLoop = (*code).len;
    vex_x64_cmp_rr(code, VEX_X64_R8, VEX_X64_RCX);
    u32 jEqDone = vex_x64_jcc_rel32(code, 0x03u);
    vex_x64_mov_rr(code, VEX_X64_R9, VEX_X64_RDI);
    vex_x64_add_rr(code, VEX_X64_R9, VEX_X64_R8);
    vex_x64_load_mem8(code, VEX_X64_RAX, VEX_X64_R9, 8);
    vex_x64_mov_rr(code, VEX_X64_R10, VEX_X64_RSI);
    vex_x64_add_rr(code, VEX_X64_R10, VEX_X64_R8);
    vex_x64_load_mem8(code, VEX_X64_RDX, VEX_X64_R10, 8);
    vex_x64_cmp_rr(code, VEX_X64_RAX, VEX_X64_RDX);
    u32 jEqByteNe = vex_x64_jcc_rel32(code, 0x05u);
    vex_x64_add_ri32(code, VEX_X64_R8, 1);
    u32 jEqNext = vex_x64_jmp_rel32(code);
    vex_x64_patch_u32(code, jEqNext, (u32) ((i32) strEqLoop - (i32) (jEqNext + 4u)));
    u32 retTrueOff = (*code).len;
    vex_x64_patch_u32(code, jEqSame, (u32) ((i32) retTrueOff - (i32) (jEqSame + 4u)));
    vex_x64_patch_u32(code, jEqDone, (u32) ((i32) retTrueOff - (i32) (jEqDone + 4u)));
    vex_x64_mov_imm32(code, VEX_X64_RAX, 1u);
    vex_x64_ret(code);
    u32 retFalseOff = (*code).len;
    vex_x64_patch_u32(code, jEqNullA, (u32) ((i32) retFalseOff - (i32) (jEqNullA + 4u)));
    vex_x64_patch_u32(code, jEqNullB, (u32) ((i32) retFalseOff - (i32) (jEqNullB + 4u)));
    vex_x64_patch_u32(code, jEqLenNe, (u32) ((i32) retFalseOff - (i32) (jEqLenNe + 4u)));
    vex_x64_patch_u32(code, jEqByteNe, (u32) ((i32) retFalseOff - (i32) (jEqByteNe + 4u)));
    vex_x64_xor_rr(code, VEX_X64_RAX, VEX_X64_RAX);
    vex_x64_ret(code);
}

static bool vex_x64_reg_is_string(const VexVmUnit *u, const VexVmMethod *m, u16 reg)
{
    if (!m || !(*m).regTypes || reg >= (*m).regCount) {
        return false;
    }
    const char *tn = vex_x64_name_str(u, (*m).regTypes[reg].typeIdx);
    return tn && strcmp(tn, "string") == 0;
}

static bool vex_x64_reg_is_bool(const VexVmUnit *u, const VexVmMethod *m, u16 reg)
{
    if (!m || !(*m).regTypes || reg >= (*m).regCount) {
        return false;
    }
    const char *tn = vex_x64_name_str(u, (*m).regTypes[reg].typeIdx);
    return tn && strcmp(tn, "bool") == 0;
}

static bool vex_x64_reg_is_float(const VexVmUnit *u, const VexVmMethod *m, u16 reg)
{
    if (!m || !(*m).regTypes || reg >= (*m).regCount) {
        return false;
    }
    const char *tn = vex_x64_name_str(u, (*m).regTypes[reg].typeIdx);
    if (!tn) {
        return false;
    }
    return strcmp(tn, "f64") == 0 || strcmp(tn, "f32") == 0 ||
           strcmp(tn, "f16") == 0 || strcmp(tn, "b16") == 0 ||
           strcmp(tn, "float") == 0 || strcmp(tn, "double") == 0;
}

static bool vex_x64_reg_is_unsigned(const VexVmUnit *u, const VexVmMethod *m, u16 reg)
{
    if (!m || !(*m).regTypes || reg >= (*m).regCount) {
        return false;
    }
    const char *tn = vex_x64_name_str(u, (*m).regTypes[reg].typeIdx);
    if (!tn) {
        return false;
    }
    return strcmp(tn, "u8") == 0 || strcmp(tn, "u16") == 0 ||
           strcmp(tn, "u32") == 0 || strcmp(tn, "u64") == 0 ||
           strcmp(tn, "bytes") == 0 || strcmp(tn, "utf8") == 0 ||
           strcmp(tn, "bool") == 0 || strncmp(tn, "bit", 3) == 0;
}

static bool vex_x64_reg_is_signed_int(const VexVmUnit *u, const VexVmMethod *m, u16 reg)
{
    if (!m || !(*m).regTypes || reg >= (*m).regCount) {
        return false;
    }
    const char *tn = vex_x64_name_str(u, (*m).regTypes[reg].typeIdx);
    if (!tn) {
        return false;
    }
    return strcmp(tn, "i8") == 0 || strcmp(tn, "i16") == 0 ||
           strcmp(tn, "i32") == 0 || strcmp(tn, "i64") == 0 ||
           strcmp(tn, "int") == 0;
}

static bool vex_x64_reg_is_ref(const VexVmUnit *u, const VexVmMethod *m, u16 reg)
{
    const char *tn = (m && (*m).regTypes && reg < (*m).regCount)
                         ? vex_x64_name_str(u, (*m).regTypes[reg].typeIdx)
                         : nullptr;
    if (vex_x64_reg_is_string(u, m, reg)) {
        return true;
    }
    if (m && (*m).regTypes && reg < (*m).regCount &&
        ((*m).regTypes[reg].flags & VEX_CREG_SLICE) != 0u) {
        return true;
    }
    return tn && !vex_x64_reg_is_signed_int(u, m, reg) &&
           !vex_x64_reg_is_unsigned(u, m, reg) &&
           !vex_x64_reg_is_float(u, m, reg);
}

static void vex_x64_touch_vreg(u32 regCount, u32 pc, u32 w, u16 r,
                               u32 *startPc, u32 *endPc, u32 *weights, bool *used)
{
    if (r >= regCount) {
        return;
    }
    if (!used[r]) {
        used[r] = true;
        startPc[r] = pc;
        endPc[r] = pc;
    } else {
        if (pc < startPc[r]) {
            startPc[r] = pc;
        }
        if (pc > endPc[r]) {
            endPc[r] = pc;
        }
    }
    weights[r] = weights[r] + w;
}

static bool vex_x64_alloc_regs(const VexVmUnit *u, const VexVmMethod *m, VexX64RegAlloc *ra)
{
    static const u8 kCalleePool[VEX_X64_CALLEE_POOL_COUNT] = {
        VEX_X64_RBX, VEX_X64_R12, VEX_X64_R13, VEX_X64_R14, VEX_X64_R15
    };
    memset(ra, 0, sizeof(VexX64RegAlloc));
    u32 regCount = (*m).regCount > 0u ? (u32) (*m).regCount : 1u;
    u32 instrCount = (*m).instrCount;
    (*ra).regCount = regCount;
    (*ra).physReg = (u8 *) malloc((size_t) regCount * sizeof(u8));
    (*ra).spillDisp = (i32 *) calloc((size_t) regCount, sizeof(i32));
    if (!(*ra).physReg || !(*ra).spillDisp) {
        free((*ra).physReg);
        free((*ra).spillDisp);
        (*ra).physReg = nullptr;
        (*ra).spillDisp = nullptr;
        return false;
    }
    memset((*ra).physReg, 0xFF, (size_t) regCount);

    u32 *startPc = (u32 *) calloc((size_t) regCount, sizeof(u32));
    u32 *endPc = (u32 *) calloc((size_t) regCount, sizeof(u32));
    u32 *weights = (u32 *) calloc((size_t) regCount, sizeof(u32));
    bool *used = (bool *) calloc((size_t) regCount, sizeof(bool));
    bool *pinned = (bool *) calloc((size_t) regCount, sizeof(bool));
    u32 *order = (u32 *) calloc((size_t) regCount, sizeof(u32));
    bool *inLoop = (bool *) calloc((size_t) (instrCount + 1u), sizeof(bool));
    u32 *loopStarts = (u32 *) calloc((size_t) (instrCount + 1u), sizeof(u32));
    u32 *loopEnds = (u32 *) calloc((size_t) (instrCount + 1u), sizeof(u32));
    if (!startPc || !endPc || !weights || !used || !pinned || !order || !inLoop || !loopStarts || !loopEnds) {
        free(startPc);
        free(endPc);
        free(weights);
        free(used);
        free(pinned);
        free(order);
        free(inLoop);
        free(loopStarts);
        free(loopEnds);
        free((*ra).physReg);
        free((*ra).spillDisp);
        (*ra).physReg = nullptr;
        (*ra).spillDisp = nullptr;
        return false;
    }

    u32 loopCount = 0u;
    for (u32 k = 0u; k < instrCount; k++) {
        const VexVmInstr *ins = &(*m).instrs[k];
        if ((*ins).op == VEX_OP_JMP_VAL || (*ins).op == VEX_OP_BR_IF_FALSE_VAL) {
            u16 targetLbl = (*ins).dst;
            for (u32 t = 0u; t < k; t++) {
                if ((*m).instrs[t].op == VEX_OP_LABEL_VAL && (*m).instrs[t].dst == targetLbl) {
                    loopStarts[loopCount] = t;
                    loopEnds[loopCount] = k;
                    loopCount = loopCount + 1u;
                    for (u32 p = t; p <= k; p++) {
                        inLoop[p] = true;
                    }
                    break;
                }
            }
        }
    }

    u32 paramLimit = (*m).paramCount < 6u ? (u32) (*m).paramCount : 6u;
    for (u32 p = 0u; p < paramLimit; p++) {
        vex_x64_touch_vreg(regCount, 0u, 1u, (u16) p, startPc, endPc, weights, used);
    }

    u16 pendingArgs[16];
    bool hasPendingArg[16];
    memset(pendingArgs, 0, sizeof(pendingArgs));
    memset(hasPendingArg, 0, sizeof(hasPendingArg));

    for (u32 k = 0u; k < instrCount; k++) {
        const VexVmInstr *ins = &(*m).instrs[k];
        u32 w = inLoop[k] ? 10u : 1u;
        switch ((*ins).op) {
            case VEX_OP_NOP_VAL:
            case VEX_OP_DECONSTRUCT_VAL:
            case VEX_OP_LABEL_VAL:
            case VEX_OP_JMP_VAL:
            case VEX_OP_RET_VOID_VAL:
                break;

            case VEX_OP_CONST_I64_VAL:
            case VEX_OP_CONST_F64_VAL:
            case VEX_OP_CONST_BOOL_VAL:
            case VEX_OP_CONST_NULL_VAL:
            case VEX_OP_CONST_STR_VAL:
            case VEX_OP_ALLOC_OBJ_VAL:
                vex_x64_touch_vreg(regCount, k, w, (*ins).dst, startPc, endPc, weights, used);
                break;

            case VEX_OP_MOV_VAL:
            case VEX_OP_CAST_VAL:
            case VEX_OP_BITCAST_VAL:
            case VEX_OP_NEG_VAL:
            case VEX_OP_BNOT_VAL:
            case VEX_OP_NOT_VAL:
            case VEX_OP_SLICE_LEN_VAL:
            case VEX_OP_RANGE_START_VAL:
            case VEX_OP_RANGE_END_VAL:
            case VEX_OP_GET_FIELD_VAL:
                vex_x64_touch_vreg(regCount, k, w, (*ins).a, startPc, endPc, weights, used);
                vex_x64_touch_vreg(regCount, k, w, (*ins).dst, startPc, endPc, weights, used);
                break;

            case VEX_OP_ALLOC_SLICE_VAL:
                vex_x64_touch_vreg(regCount, k, w, (*ins).b, startPc, endPc, weights, used);
                vex_x64_touch_vreg(regCount, k, w, (*ins).dst, startPc, endPc, weights, used);
                break;

            case VEX_OP_SET_FIELD_VAL:
                vex_x64_touch_vreg(regCount, k, w, (*ins).dst, startPc, endPc, weights, used);
                vex_x64_touch_vreg(regCount, k, w, (*ins).b, startPc, endPc, weights, used);
                break;

            case VEX_OP_ADD_VAL:
            case VEX_OP_SUB_VAL:
            case VEX_OP_MUL_VAL:
            case VEX_OP_DIV_VAL:
            case VEX_OP_MOD_VAL:
            case VEX_OP_BAND_VAL:
            case VEX_OP_BOR_VAL:
            case VEX_OP_BXOR_VAL:
            case VEX_OP_AND_VAL:
            case VEX_OP_OR_VAL:
            case VEX_OP_SHL_VAL:
            case VEX_OP_SHR_VAL:
            case VEX_OP_CMP_EQ_VAL:
            case VEX_OP_CMP_NEQ_VAL:
            case VEX_OP_CMP_LT_VAL:
            case VEX_OP_CMP_LTE_VAL:
            case VEX_OP_CMP_GT_VAL:
            case VEX_OP_CMP_GTE_VAL:
            case VEX_OP_INDEX_GET_VAL:
            case VEX_OP_INDEX_SET_VAL:
            case VEX_OP_RANGE_MAKE_VAL:
                vex_x64_touch_vreg(regCount, k, w, (*ins).a, startPc, endPc, weights, used);
                vex_x64_touch_vreg(regCount, k, w, (*ins).b, startPc, endPc, weights, used);
                vex_x64_touch_vreg(regCount, k, w, (*ins).dst, startPc, endPc, weights, used);
                break;

            case VEX_OP_BIT_WINDOW_VAL:
                vex_x64_touch_vreg(regCount, k, w, (*ins).a, startPc, endPc, weights, used);
                vex_x64_touch_vreg(regCount, k, w, (*ins).b, startPc, endPc, weights, used);
                vex_x64_touch_vreg(regCount, k, w, (*ins).c, startPc, endPc, weights, used);
                vex_x64_touch_vreg(regCount, k, w, (*ins).dst, startPc, endPc, weights, used);
                break;

            case VEX_OP_BR_IF_FALSE_VAL:
            case VEX_OP_RET_VAL:
                vex_x64_touch_vreg(regCount, k, w, (*ins).a, startPc, endPc, weights, used);
                break;

            case VEX_OP_ARG_VAL:
                if ((*ins).dst < 16u) {
                    pendingArgs[(*ins).dst] = (*ins).a;
                    hasPendingArg[(*ins).dst] = true;
                }
                break;

            case VEX_OP_CALL_LOCAL_VAL:
            case VEX_OP_CALL_CLASS_VAL:
                for (u32 a = 0u; a < 16u; a++) {
                    if (hasPendingArg[a]) {
                        vex_x64_touch_vreg(regCount, k, w, pendingArgs[a], startPc, endPc, weights, used);
                        hasPendingArg[a] = false;
                    }
                }
                vex_x64_touch_vreg(regCount, k, w, (*ins).dst, startPc, endPc, weights, used);
                break;

            case VEX_OP_CALL_EXTERN_VAL: {
                const char *extName = vex_x64_name_str(u, (*ins).a);
                bool isTrace = extName && strncmp(extName, "vex_trace_", 10) == 0;
                for (u32 a = 0u; a < 16u; a++) {
                    if (hasPendingArg[a]) {
                        if (!isTrace) {
                            vex_x64_touch_vreg(regCount, k, w, pendingArgs[a], startPc, endPc, weights, used);
                        }
                        hasPendingArg[a] = false;
                    }
                }
                if (!isTrace) {
                    vex_x64_touch_vreg(regCount, k, w, (*ins).dst, startPc, endPc, weights, used);
                }
                break;
            }

            case VEX_OP_CALL_BUILTIN_VAL: {
                const char *bn = vex_x64_name_str(u, (*ins).a);
                const char *mn = vex_x64_name_str(u, (*ins).b);
                if (bn && mn && strcmp(bn, "Object") == 0 && strcmp(mn, "address") == 0 && hasPendingArg[0]) {
                    u16 ar = pendingArgs[0];
                    if (ar < regCount && !vex_x64_reg_is_ref(u, m, ar)) {
                        pinned[ar] = true;
                    }
                }
                for (u32 a = 0u; a < 16u; a++) {
                    if (hasPendingArg[a]) {
                        vex_x64_touch_vreg(regCount, k, w, pendingArgs[a], startPc, endPc, weights, used);
                        hasPendingArg[a] = false;
                    }
                }
                vex_x64_touch_vreg(regCount, k, w, (*ins).dst, startPc, endPc, weights, used);
                break;
            }

            default:
                break;
        }
    }

    for (u32 li = 0u; li < loopCount; li++) {
        u32 ls = loopStarts[li];
        u32 le = loopEnds[li];
        for (u32 r = 0u; r < regCount; r++) {
            if (!used[r]) {
                continue;
            }
            if (startPc[r] <= le && endPc[r] >= ls) {
                if (startPc[r] < ls && endPc[r] < le) {
                    endPc[r] = le;
                } else if (startPc[r] >= ls && endPc[r] <= le) {
                    startPc[r] = ls;
                    endPc[r] = le;
                }
            }
        }
    }

    u32 candCount = 0u;
    for (u32 r = 0u; r < regCount; r++) {
        if (used[r] && !pinned[r]) {
            order[candCount] = r;
            candCount = candCount + 1u;
        }
    }
    for (u32 i = 1u; i < candCount; i++) {
        u32 key = order[i];
        u32 j = i;
        while (j > 0u && weights[order[j - 1u]] < weights[key]) {
            order[j] = order[j - 1u];
            j = j - 1u;
        }
        order[j] = key;
    }

    bool usedPhys[VEX_X64_CALLEE_POOL_COUNT];
    memset(usedPhys, 0, sizeof(usedPhys));

    for (u32 ci = 0u; ci < candCount; ci++) {
        u32 r = order[ci];
        for (u32 p = 0u; p < VEX_X64_CALLEE_POOL_COUNT; p++) {
            if (!usedPhys[p] && weights[r] < 2u) {
                continue;
            }
            u8 gpr = kCalleePool[p];
            bool conflict = false;
            for (u32 q = 0u; q < regCount; q++) {
                if ((*ra).physReg[q] == gpr) {
                    if (!(endPc[r] < startPc[q] || endPc[q] < startPc[r])) {
                        conflict = true;
                        break;
                    }
                }
            }
            if (!conflict) {
                (*ra).physReg[r] = gpr;
                usedPhys[p] = true;
                break;
            }
        }
    }

    u32 savedCount = 0u;
    for (u32 p = 0u; p < VEX_X64_CALLEE_POOL_COUNT; p++) {
        if (usedPhys[p]) {
            (*ra).savedRegs[savedCount] = kCalleePool[p];
            savedCount = savedCount + 1u;
        }
    }
    (*ra).savedCount = savedCount;

    u32 spillCount = 0u;
    for (u32 r = 0u; r < regCount; r++) {
        if ((*ra).physReg[r] == 0xFFu) {
            (*ra).spillDisp[r] = -((i32) (savedCount + spillCount + 1u) * 8);
            spillCount = spillCount + 1u;
        }
    }
    (*ra).spillCount = spillCount;
    (*ra).frameBytes = vex_x64_align_up_u32((savedCount + spillCount) * 8u + 16u, 16u);

    free(startPc);
    free(endPc);
    free(weights);
    free(used);
    free(pinned);
    free(order);
    free(inLoop);
    free(loopStarts);
    free(loopEnds);
    return true;
}

static void vex_x64_regalloc_free(VexX64RegAlloc *ra)
{
    if (!ra) {
        return;
    }
    free((*ra).physReg);
    free((*ra).spillDisp);
    (*ra).physReg = nullptr;
    (*ra).spillDisp = nullptr;
}

static u8 vex_x64_vreg_phys(const VexX64RegAlloc *ra, u16 vreg)
{
    if (!ra || !(*ra).physReg || vreg >= (*ra).regCount) {
        return 0xFFu;
    }
    return (*ra).physReg[vreg];
}

static i32 vex_x64_vreg_disp(const VexX64RegAlloc *ra, u16 vreg)
{
    if (!ra || !(*ra).spillDisp || vreg >= (*ra).regCount) {
        return -8;
    }
    return (*ra).spillDisp[vreg];
}

static void vex_x64_vreg_load(VexX64Buf *code, const VexX64RegAlloc *ra, u8 dstGpr, u16 vreg)
{
    u8 phys = vex_x64_vreg_phys(ra, vreg);
    if (phys != 0xFFu) {
        if (dstGpr != phys) {
            vex_x64_mov_rr(code, dstGpr, phys);
        }
    } else {
        vex_x64_load_rbp(code, dstGpr, vex_x64_vreg_disp(ra, vreg));
    }
}

static void vex_x64_vreg_store(VexX64Buf *code, const VexX64RegAlloc *ra, u16 vreg, u8 srcGpr)
{
    u8 phys = vex_x64_vreg_phys(ra, vreg);
    if (phys != 0xFFu) {
        if (phys != srcGpr) {
            vex_x64_mov_rr(code, phys, srcGpr);
        }
    } else {
        vex_x64_store_rbp(code, vex_x64_vreg_disp(ra, vreg), srcGpr);
    }
}

static u8 vex_x64_vreg_or_load(VexX64Buf *code, const VexX64RegAlloc *ra, u16 vreg, u8 scratchGpr)
{
    u8 phys = vex_x64_vreg_phys(ra, vreg);
    if (phys != 0xFFu) {
        return phys;
    }
    vex_x64_load_rbp(code, scratchGpr, vex_x64_vreg_disp(ra, vreg));
    return scratchGpr;
}

static void vex_x64_emit_epilogue(VexX64Buf *code, const VexX64RegAlloc *ra)
{
    for (u32 s = 0u; s < (*ra).savedCount; s++) {
        vex_x64_load_rbp(code, (*ra).savedRegs[s], -((i32) (s + 1u) * 8));
    }
    vex_x64_leave(code);
    vex_x64_ret(code);
}

static void vex_x64_emit_sized_load(VexX64Buf *code, u8 dst, u8 base, i32 disp, u32 sz, bool isSigned)
{
    if (sz == 1u) {
        if (isSigned) {
            vex_x64_load_mem8_sx(code, dst, base, disp);
        } else {
            vex_x64_load_mem8(code, dst, base, disp);
        }
    } else if (sz == 2u) {
        if (isSigned) {
            vex_x64_load_mem16_sx(code, dst, base, disp);
        } else {
            vex_x64_load_mem16(code, dst, base, disp);
        }
    } else if (sz == 4u) {
        if (isSigned) {
            vex_x64_load_mem32_sx(code, dst, base, disp);
        } else {
            vex_x64_load_mem32(code, dst, base, disp);
        }
    } else {
        vex_x64_load_mem64(code, dst, base, disp);
    }
}

static void vex_x64_emit_sized_store(VexX64Buf *code, u8 base, i32 disp, u8 src, u32 sz)
{
    if (sz == 1u) {
        vex_x64_store_mem8(code, base, disp, src);
    } else if (sz == 2u) {
        vex_x64_store_mem16(code, base, disp, src);
    } else if (sz == 4u) {
        vex_x64_store_mem32(code, base, disp, src);
    } else {
        vex_x64_store_mem64(code, base, disp, src);
    }
}

static bool vex_x64_emit_method(VexX64Buf *code, VexX64Buf *rodata,
                                const VexX64ModuleCtx *mod, u32 unitIdx, u32 mIdx,
                                bool isEntryMain, VexX64TargetOs targetOs,
                                VexX64FixList *gfix,
                                u32 *outMethodOff)
{
    static const u8 sysvArgs[6] = {
        VEX_X64_RDI, VEX_X64_RSI, VEX_X64_RDX,
        VEX_X64_RCX, VEX_X64_R8,  VEX_X64_R9
    };
    const VexVmUnit *u = (*mod).units[unitIdx];
    const VexVmMethod *m = &(*u).methods[mIdx];

    VexX64RegAlloc ra;
    if (!vex_x64_alloc_regs(u, m, &ra)) {
        return false;
    }

    *outMethodOff = (*code).len;

    vex_x64_push_reg(code, VEX_X64_RBP);
    vex_x64_mov_rr(code, VEX_X64_RBP, VEX_X64_RSP);
    vex_x64_sub_rsp_imm32(code, ra.frameBytes);

    if (!isEntryMain) {
        for (u32 s = 0u; s < ra.savedCount; s++) {
            vex_x64_store_rbp(code, -((i32) (s + 1u) * 8), ra.savedRegs[s]);
        }
    }

    u32 paramLimit = (*m).paramCount < 6u ? (u32) (*m).paramCount : 6u;
    for (u32 p = 0u; p < paramLimit; p++) {
        vex_x64_vreg_store(code, &ra, (u16) p, sysvArgs[p]);
    }

    u32 lblCap = (*m).instrCount + 4u;
    VexX64Label *labels = (VexX64Label *) calloc((size_t) lblCap, sizeof(VexX64Label));
    u32 lblCount = 0u;
    u32 fixCap = (*m).instrCount + 4u;
    VexX64Fixup *fixes = (VexX64Fixup *) calloc((size_t) fixCap, sizeof(VexX64Fixup));
    u32 fixCount = 0u;
    if (!labels || !fixes) {
        free(labels);
        free(fixes);
        vex_x64_regalloc_free(&ra);
        return false;
    }

    u16 pendingArgs[16];
    bool hasPendingArg[16];
    memset(pendingArgs, 0, sizeof(pendingArgs));
    memset(hasPendingArg, 0, sizeof(hasPendingArg));

    bool ok = true;
    for (u32 k = 0u; k < (*m).instrCount && ok; k++) {
        const VexVmInstr *ins = &(*m).instrs[k];
        switch ((*ins).op) {
            case VEX_OP_NOP_VAL:
            case VEX_OP_DECONSTRUCT_VAL:
                break;

            case VEX_OP_BITCAST_VAL:
            case VEX_OP_MOV_VAL: {
                u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                if (physDst != 0xFFu) {
                    vex_x64_vreg_load(code, &ra, physDst, (*ins).a);
                } else {
                    u8 srcGpr = vex_x64_vreg_or_load(code, &ra, (*ins).a, VEX_X64_RAX);
                    vex_x64_vreg_store(code, &ra, (*ins).dst, srcGpr);
                }
                break;
            }

            case VEX_OP_CAST_VAL: {
                bool srcF = vex_x64_reg_is_float(u, m, (*ins).a);
                bool dstF = vex_x64_reg_is_float(u, m, (*ins).dst);
                u8 srcGpr = vex_x64_vreg_or_load(code, &ra, (*ins).a, VEX_X64_RAX);
                u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                u8 outGpr = physDst != 0xFFu ? physDst : VEX_X64_RAX;
                if (!srcF && dstF) {
                    vex_x64_cvtsi2sd(code, 0u, srcGpr);
                    vex_x64_movq_gpr_xmm(code, outGpr, 0u);
                } else if (srcF && !dstF) {
                    vex_x64_movq_xmm_gpr(code, 0u, srcGpr);
                    vex_x64_cvttsd2si(code, outGpr, 0u);
                } else if (outGpr != srcGpr) {
                    vex_x64_mov_rr(code, outGpr, srcGpr);
                }
                if (physDst == 0xFFu) {
                    vex_x64_vreg_store(code, &ra, (*ins).dst, outGpr);
                }
                break;
            }

            case VEX_OP_CONST_I64_VAL:
            case VEX_OP_CONST_F64_VAL: {
                u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                if (physDst != 0xFFu) {
                    vex_x64_mov_imm64(code, physDst, (*ins).imm);
                } else {
                    vex_x64_mov_imm64(code, VEX_X64_RAX, (*ins).imm);
                    vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                }
                break;
            }

            case VEX_OP_CONST_BOOL_VAL: {
                u64 bv = ((*ins).a != 0u || (*ins).imm != 0u) ? 1ULL : 0ULL;
                u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                if (physDst != 0xFFu) {
                    vex_x64_mov_imm64(code, physDst, bv);
                } else {
                    vex_x64_mov_imm64(code, VEX_X64_RAX, bv);
                    vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                }
                break;
            }

            case VEX_OP_CONST_NULL_VAL: {
                u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                if (physDst != 0xFFu) {
                    vex_x64_xor_rr(code, physDst, physDst);
                } else {
                    vex_x64_xor_rr(code, VEX_X64_RAX, VEX_X64_RAX);
                    vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                }
                break;
            }

            case VEX_OP_CONST_STR_VAL: {
                const char *st = vex_x64_name_str(u, (*ins).a);
                u32 slen = vex_x64_name_len(u, (*ins).a);
                u32 roOff = vex_x64_intern_ro_str(rodata, st ? st : "", st ? slen : 0u);
                u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                u8 outGpr = physDst != 0xFFu ? physDst : VEX_X64_RAX;
                u32 leaOff = vex_x64_lea_rip_rel32(code, outGpr);
                vex_x64_fixlist_push(gfix, leaOff, roOff, (u8) VEX_X64_FIX_LEA_RODATA);
                if (physDst == 0xFFu) {
                    vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                }
                break;
            }

            case VEX_OP_CALL_EXTERN_VAL: {
                const char *extName = vex_x64_name_str(u, (*ins).a);
                if (extName && strncmp(extName, "vex_trace_", 10) == 0) {
                    for (u32 a = 0u; a < 6u; a++) {
                        hasPendingArg[a] = false;
                    }
                    break;
                }
                fprintf(stderr, "error: [X86_64]: unsupported extern call '%s'\n",
                        extName ? extName : "<unknown>");
                ok = false;
                break;
            }

            case VEX_OP_ADD_VAL:
            case VEX_OP_SUB_VAL:
            case VEX_OP_MUL_VAL:
            case VEX_OP_DIV_VAL: {
                bool isF = vex_x64_reg_is_float(u, m, (*ins).dst) ||
                           vex_x64_reg_is_float(u, m, (*ins).a) ||
                           vex_x64_reg_is_float(u, m, (*ins).b);
                if (isF) {
                    u8 lhs = vex_x64_vreg_or_load(code, &ra, (*ins).a, VEX_X64_RAX);
                    u8 rhs = vex_x64_vreg_or_load(code, &ra, (*ins).b, VEX_X64_RCX);
                    if (vex_x64_reg_is_float(u, m, (*ins).a)) {
                        vex_x64_movq_xmm_gpr(code, 0u, lhs);
                    } else {
                        vex_x64_cvtsi2sd(code, 0u, lhs);
                    }
                    if (vex_x64_reg_is_float(u, m, (*ins).b)) {
                        vex_x64_movq_xmm_gpr(code, 1u, rhs);
                    } else {
                        vex_x64_cvtsi2sd(code, 1u, rhs);
                    }
                    if ((*ins).op == VEX_OP_ADD_VAL) {
                        vex_x64_addsd(code, 0u, 1u);
                    } else if ((*ins).op == VEX_OP_SUB_VAL) {
                        vex_x64_subsd(code, 0u, 1u);
                    } else if ((*ins).op == VEX_OP_MUL_VAL) {
                        vex_x64_mulsd(code, 0u, 1u);
                    } else {
                        vex_x64_divsd(code, 0u, 1u);
                    }
                    u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                    u8 outGpr = physDst != 0xFFu ? physDst : VEX_X64_RAX;
                    vex_x64_movq_gpr_xmm(code, outGpr, 0u);
                    if (physDst == 0xFFu) {
                        vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                    }
                } else if ((*ins).op == VEX_OP_DIV_VAL) {
                    vex_x64_vreg_load(code, &ra, VEX_X64_RAX, (*ins).a);
                    u8 rhs = vex_x64_vreg_or_load(code, &ra, (*ins).b, VEX_X64_RCX);
                    if (vex_x64_reg_is_unsigned(u, m, (*ins).a) || vex_x64_reg_is_unsigned(u, m, (*ins).dst)) {
                        vex_x64_xor_rr(code, VEX_X64_RDX, VEX_X64_RDX);
                        vex_x64_div_r(code, rhs);
                    } else {
                        vex_x64_cqo(code);
                        vex_x64_idiv_r(code, rhs);
                    }
                    vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                } else {
                    u8 rhs = vex_x64_vreg_or_load(code, &ra, (*ins).b, VEX_X64_RCX);
                    u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                    u8 acc = (physDst != 0xFFu && physDst != rhs) ? physDst : VEX_X64_RAX;
                    vex_x64_vreg_load(code, &ra, acc, (*ins).a);
                    if ((*ins).op == VEX_OP_ADD_VAL) {
                        vex_x64_add_rr(code, acc, rhs);
                    } else if ((*ins).op == VEX_OP_SUB_VAL) {
                        vex_x64_sub_rr(code, acc, rhs);
                    } else {
                        vex_x64_imul_rr(code, acc, rhs);
                    }
                    if (acc != physDst) {
                        vex_x64_vreg_store(code, &ra, (*ins).dst, acc);
                    }
                }
                break;
            }

            case VEX_OP_MOD_VAL: {
                vex_x64_vreg_load(code, &ra, VEX_X64_RAX, (*ins).a);
                u8 rhs = vex_x64_vreg_or_load(code, &ra, (*ins).b, VEX_X64_RCX);
                if (vex_x64_reg_is_unsigned(u, m, (*ins).a) || vex_x64_reg_is_unsigned(u, m, (*ins).dst)) {
                    vex_x64_xor_rr(code, VEX_X64_RDX, VEX_X64_RDX);
                    vex_x64_div_r(code, rhs);
                } else {
                    vex_x64_cqo(code);
                    vex_x64_idiv_r(code, rhs);
                }
                vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RDX);
                break;
            }

            case VEX_OP_BAND_VAL:
            case VEX_OP_BOR_VAL:
            case VEX_OP_BXOR_VAL: {
                u8 rhs = vex_x64_vreg_or_load(code, &ra, (*ins).b, VEX_X64_RCX);
                u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                u8 acc = (physDst != 0xFFu && physDst != rhs) ? physDst : VEX_X64_RAX;
                vex_x64_vreg_load(code, &ra, acc, (*ins).a);
                if ((*ins).op == VEX_OP_BAND_VAL) {
                    vex_x64_and_rr(code, acc, rhs);
                } else if ((*ins).op == VEX_OP_BOR_VAL) {
                    vex_x64_or_rr(code, acc, rhs);
                } else {
                    vex_x64_xor_rr(code, acc, rhs);
                }
                if (acc != physDst) {
                    vex_x64_vreg_store(code, &ra, (*ins).dst, acc);
                }
                break;
            }

            case VEX_OP_AND_VAL: {
                u8 lhs = vex_x64_vreg_or_load(code, &ra, (*ins).a, VEX_X64_RAX);
                vex_x64_test_rr(code, lhs, lhs);
                vex_x64_setcc_al(code, 0x05u);
                vex_x64_movzx_rax_al(code);
                vex_x64_mov_rr(code, VEX_X64_R8, VEX_X64_RAX);
                u8 rhs = vex_x64_vreg_or_load(code, &ra, (*ins).b, VEX_X64_RAX);
                vex_x64_test_rr(code, rhs, rhs);
                vex_x64_setcc_al(code, 0x05u);
                vex_x64_movzx_rax_al(code);
                vex_x64_and_rr(code, VEX_X64_RAX, VEX_X64_R8);
                vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                break;
            }

            case VEX_OP_OR_VAL: {
                u8 lhs = vex_x64_vreg_or_load(code, &ra, (*ins).a, VEX_X64_RAX);
                vex_x64_test_rr(code, lhs, lhs);
                vex_x64_setcc_al(code, 0x05u);
                vex_x64_movzx_rax_al(code);
                vex_x64_mov_rr(code, VEX_X64_R8, VEX_X64_RAX);
                u8 rhs = vex_x64_vreg_or_load(code, &ra, (*ins).b, VEX_X64_RAX);
                vex_x64_test_rr(code, rhs, rhs);
                vex_x64_setcc_al(code, 0x05u);
                vex_x64_movzx_rax_al(code);
                vex_x64_or_rr(code, VEX_X64_RAX, VEX_X64_R8);
                vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                break;
            }

            case VEX_OP_SHL_VAL: {
                vex_x64_vreg_load(code, &ra, VEX_X64_RCX, (*ins).b);
                u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                u8 acc = physDst != 0xFFu ? physDst : VEX_X64_RAX;
                vex_x64_vreg_load(code, &ra, acc, (*ins).a);
                vex_x64_shl_cl(code, acc);
                if (physDst == 0xFFu) {
                    vex_x64_vreg_store(code, &ra, (*ins).dst, acc);
                }
                break;
            }

            case VEX_OP_SHR_VAL: {
                vex_x64_vreg_load(code, &ra, VEX_X64_RCX, (*ins).b);
                u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                u8 acc = physDst != 0xFFu ? physDst : VEX_X64_RAX;
                vex_x64_vreg_load(code, &ra, acc, (*ins).a);
                if (vex_x64_reg_is_unsigned(u, m, (*ins).a) || vex_x64_reg_is_unsigned(u, m, (*ins).dst)) {
                    vex_x64_shr_cl(code, acc);
                } else {
                    vex_x64_sar_cl(code, acc);
                }
                if (physDst == 0xFFu) {
                    vex_x64_vreg_store(code, &ra, (*ins).dst, acc);
                }
                break;
            }

            case VEX_OP_NEG_VAL: {
                u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                u8 acc = physDst != 0xFFu ? physDst : VEX_X64_RAX;
                vex_x64_vreg_load(code, &ra, acc, (*ins).a);
                if (vex_x64_reg_is_float(u, m, (*ins).dst) || vex_x64_reg_is_float(u, m, (*ins).a)) {
                    vex_x64_mov_imm64(code, VEX_X64_RCX, 0x8000000000000000ULL);
                    vex_x64_xor_rr(code, acc, VEX_X64_RCX);
                } else {
                    vex_x64_neg_r(code, acc);
                }
                if (physDst == 0xFFu) {
                    vex_x64_vreg_store(code, &ra, (*ins).dst, acc);
                }
                break;
            }

            case VEX_OP_BNOT_VAL: {
                u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                u8 acc = physDst != 0xFFu ? physDst : VEX_X64_RAX;
                vex_x64_vreg_load(code, &ra, acc, (*ins).a);
                vex_x64_not_r(code, acc);
                if (physDst == 0xFFu) {
                    vex_x64_vreg_store(code, &ra, (*ins).dst, acc);
                }
                break;
            }

            case VEX_OP_NOT_VAL: {
                u8 srcGpr = vex_x64_vreg_or_load(code, &ra, (*ins).a, VEX_X64_RAX);
                vex_x64_test_rr(code, srcGpr, srcGpr);
                vex_x64_setcc_al(code, 0x04u);
                vex_x64_movzx_rax_al(code);
                vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                break;
            }

            case VEX_OP_BIT_WINDOW_VAL: {
                vex_x64_vreg_load(code, &ra, VEX_X64_RAX, (*ins).a);
                vex_x64_vreg_load(code, &ra, VEX_X64_RCX, (*ins).b);
                vex_x64_vreg_load(code, &ra, VEX_X64_R8, (*ins).c);
                vex_x64_sub_rr(code, VEX_X64_R8, VEX_X64_RCX);
                vex_x64_shr_cl(code, VEX_X64_RAX);
                vex_x64_cmp_ri32(code, VEX_X64_R8, 64);
                u32 jFullW = vex_x64_jcc_rel32(code, 0x0Du);
                vex_x64_mov_imm64(code, VEX_X64_RDX, 1ULL);
                vex_x64_mov_rr(code, VEX_X64_RCX, VEX_X64_R8);
                vex_x64_shl_cl(code, VEX_X64_RDX);
                vex_x64_sub_ri32(code, VEX_X64_RDX, 1);
                vex_x64_and_rr(code, VEX_X64_RAX, VEX_X64_RDX);
                vex_x64_patch_u32(code, jFullW, (u32) ((i32) (*code).len - (i32) (jFullW + 4u)));
                vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                break;
            }

            case VEX_OP_CMP_EQ_VAL:
            case VEX_OP_CMP_NEQ_VAL:
            case VEX_OP_CMP_LT_VAL:
            case VEX_OP_CMP_LTE_VAL:
            case VEX_OP_CMP_GT_VAL:
            case VEX_OP_CMP_GTE_VAL: {
                if (((*ins).op == VEX_OP_CMP_EQ_VAL || (*ins).op == VEX_OP_CMP_NEQ_VAL) &&
                    (vex_x64_reg_is_string(u, m, (*ins).a) || vex_x64_reg_is_string(u, m, (*ins).b))) {
                    vex_x64_vreg_load(code, &ra, VEX_X64_RDI, (*ins).a);
                    vex_x64_vreg_load(code, &ra, VEX_X64_RSI, (*ins).b);
                    vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_STR_EQ);
                    if ((*ins).op == VEX_OP_CMP_NEQ_VAL) {
                        vex_x64_mov_imm32(code, VEX_X64_RCX, 1u);
                        vex_x64_xor_rr(code, VEX_X64_RAX, VEX_X64_RCX);
                    }
                    vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                    break;
                }
                if (vex_x64_reg_is_float(u, m, (*ins).a) || vex_x64_reg_is_float(u, m, (*ins).b)) {
                    u8 lhs = vex_x64_vreg_or_load(code, &ra, (*ins).a, VEX_X64_RAX);
                    u8 rhs = vex_x64_vreg_or_load(code, &ra, (*ins).b, VEX_X64_RCX);
                    if (vex_x64_reg_is_float(u, m, (*ins).a)) {
                        vex_x64_movq_xmm_gpr(code, 0u, lhs);
                    } else {
                        vex_x64_cvtsi2sd(code, 0u, lhs);
                    }
                    if (vex_x64_reg_is_float(u, m, (*ins).b)) {
                        vex_x64_movq_xmm_gpr(code, 1u, rhs);
                    } else {
                        vex_x64_cvtsi2sd(code, 1u, rhs);
                    }
                    vex_x64_ucomisd(code, 0u, 1u);
                    u8 fcc = 0x04u;
                    if ((*ins).op == VEX_OP_CMP_NEQ_VAL) {
                        fcc = 0x05u;
                    } else if ((*ins).op == VEX_OP_CMP_LT_VAL) {
                        fcc = 0x02u;
                    } else if ((*ins).op == VEX_OP_CMP_LTE_VAL) {
                        fcc = 0x06u;
                    } else if ((*ins).op == VEX_OP_CMP_GT_VAL) {
                        fcc = 0x07u;
                    } else if ((*ins).op == VEX_OP_CMP_GTE_VAL) {
                        fcc = 0x03u;
                    }
                    vex_x64_setcc_al(code, fcc);
                    vex_x64_movzx_rax_al(code);
                    vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                    break;
                }
                bool isUns = vex_x64_reg_is_unsigned(u, m, (*ins).a) || vex_x64_reg_is_unsigned(u, m, (*ins).b);
                u8 cc = 0x04u;
                if ((*ins).op == VEX_OP_CMP_NEQ_VAL) {
                    cc = 0x05u;
                } else if ((*ins).op == VEX_OP_CMP_LT_VAL) {
                    cc = isUns ? 0x02u : 0x0Cu;
                } else if ((*ins).op == VEX_OP_CMP_LTE_VAL) {
                    cc = isUns ? 0x06u : 0x0Eu;
                } else if ((*ins).op == VEX_OP_CMP_GT_VAL) {
                    cc = isUns ? 0x07u : 0x0Fu;
                } else if ((*ins).op == VEX_OP_CMP_GTE_VAL) {
                    cc = isUns ? 0x03u : 0x0Du;
                }
                u8 lhs = vex_x64_vreg_or_load(code, &ra, (*ins).a, VEX_X64_RAX);
                u8 rhs = vex_x64_vreg_or_load(code, &ra, (*ins).b, VEX_X64_RCX);
                vex_x64_cmp_rr(code, lhs, rhs);
                vex_x64_setcc_al(code, cc);
                vex_x64_movzx_rax_al(code);
                vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                break;
            }

            case VEX_OP_ALLOC_OBJ_VAL: {
                u32 objBytes = vex_x64_resolve_alloc_size(mod, u, m, ins);
                vex_x64_mov_imm32(code, VEX_X64_RDI, objBytes);
                vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_ALLOC);
                vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                break;
            }

            case VEX_OP_GET_FIELD_VAL: {
                u32 off = (u32) (*ins).imm;
                u32 fsz = (u32) (*ins).c;
                if (off == 0u && fsz == 0u) {
                    (void) vex_x64_resolve_field(mod, u, m, (*ins).a, (*ins).b, &off, &fsz);
                }
                if (fsz == 0u) {
                    fsz = 8u;
                }
                u8 baseGpr = vex_x64_vreg_or_load(code, &ra, (*ins).a, VEX_X64_RCX);
                u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                u8 outGpr = physDst != 0xFFu ? physDst : VEX_X64_RAX;
                if (fsz == 4u && vex_x64_reg_is_float(u, m, (*ins).dst)) {
                    vex_x64_load_mem32(code, VEX_X64_RAX, baseGpr, (i32) off);
                    vex_x64_movq_xmm_gpr(code, 0u, VEX_X64_RAX);
                    vex_x64_cvtss2sd(code, 0u, 0u);
                    vex_x64_movq_gpr_xmm(code, outGpr, 0u);
                } else {
                    vex_x64_emit_sized_load(code, outGpr, baseGpr, (i32) off, fsz,
                                            vex_x64_reg_is_signed_int(u, m, (*ins).dst));
                }
                if (physDst == 0xFFu) {
                    vex_x64_vreg_store(code, &ra, (*ins).dst, outGpr);
                }
                break;
            }

            case VEX_OP_SET_FIELD_VAL: {
                u32 off = (u32) (*ins).imm;
                u32 fsz = (u32) (*ins).c;
                if (off == 0u && fsz == 0u) {
                    (void) vex_x64_resolve_field(mod, u, m, (*ins).dst, (*ins).a, &off, &fsz);
                }
                if (fsz == 0u) {
                    fsz = 8u;
                }
                u8 baseGpr = vex_x64_vreg_or_load(code, &ra, (*ins).dst, VEX_X64_RCX);
                u8 valGpr = vex_x64_vreg_or_load(code, &ra, (*ins).b, VEX_X64_RAX);
                if (fsz == 4u && vex_x64_reg_is_float(u, m, (*ins).b)) {
                    vex_x64_movq_xmm_gpr(code, 0u, valGpr);
                    vex_x64_cvtsd2ss(code, 0u, 0u);
                    vex_x64_movq_gpr_xmm(code, VEX_X64_RAX, 0u);
                    valGpr = VEX_X64_RAX;
                }
                vex_x64_emit_sized_store(code, baseGpr, (i32) off, valGpr, fsz);
                break;
            }

            case VEX_OP_ALLOC_SLICE_VAL: {
                u32 elemSize = (u32) vex_vm_elem_size_for_reg(u, m, (*ins).dst, (*ins).c);
                vex_x64_vreg_load(code, &ra, VEX_X64_RDI, (*ins).b);
                vex_x64_mov_imm32(code, VEX_X64_RCX, elemSize);
                vex_x64_imul_rr(code, VEX_X64_RDI, VEX_X64_RCX);
                vex_x64_add_ri32(code, VEX_X64_RDI, 8);
                vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_ALLOC);
                u8 lenGpr = vex_x64_vreg_or_load(code, &ra, (*ins).b, VEX_X64_RCX);
                vex_x64_store_mem64(code, VEX_X64_RAX, 0, lenGpr);
                vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                break;
            }

            case VEX_OP_SLICE_LEN_VAL: {
                u8 baseGpr = vex_x64_vreg_or_load(code, &ra, (*ins).a, VEX_X64_RCX);
                u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                u8 outGpr = physDst != 0xFFu ? physDst : VEX_X64_RAX;
                vex_x64_load_mem64(code, outGpr, baseGpr, 0);
                if (physDst == 0xFFu) {
                    vex_x64_vreg_store(code, &ra, (*ins).dst, outGpr);
                }
                break;
            }

            case VEX_OP_INDEX_GET_VAL: {
                u32 elemSize = vex_x64_reg_is_string(u, m, (*ins).a)
                                   ? 1u
                                   : (u32) vex_vm_elem_size_for_reg(u, m, (*ins).a, (*ins).c);
                vex_x64_vreg_load(code, &ra, VEX_X64_RCX, (*ins).a);
                vex_x64_vreg_load(code, &ra, VEX_X64_RDX, (*ins).b);
                if (elemSize != 1u) {
                    vex_x64_mov_imm32(code, VEX_X64_R8, elemSize);
                    vex_x64_imul_rr(code, VEX_X64_RDX, VEX_X64_R8);
                }
                vex_x64_add_rr(code, VEX_X64_RCX, VEX_X64_RDX);
                u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                u8 outGpr = physDst != 0xFFu ? physDst : VEX_X64_RAX;
                if (elemSize == 4u && vex_x64_reg_is_float(u, m, (*ins).dst)) {
                    vex_x64_load_mem32(code, VEX_X64_RAX, VEX_X64_RCX, 8);
                    vex_x64_movq_xmm_gpr(code, 0u, VEX_X64_RAX);
                    vex_x64_cvtss2sd(code, 0u, 0u);
                    vex_x64_movq_gpr_xmm(code, outGpr, 0u);
                } else {
                    vex_x64_emit_sized_load(code, outGpr, VEX_X64_RCX, 8, elemSize,
                                            vex_x64_reg_is_signed_int(u, m, (*ins).dst));
                }
                if (physDst == 0xFFu) {
                    vex_x64_vreg_store(code, &ra, (*ins).dst, outGpr);
                }
                break;
            }

            case VEX_OP_RANGE_MAKE_VAL: {
                vex_x64_mov_imm32(code, VEX_X64_RDI, 16u);
                vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_ALLOC);
                u8 startGpr = vex_x64_vreg_or_load(code, &ra, (*ins).a, VEX_X64_RCX);
                vex_x64_store_mem64(code, VEX_X64_RAX, 0, startGpr);
                u8 endGpr = vex_x64_vreg_or_load(code, &ra, (*ins).b, VEX_X64_RCX);
                vex_x64_store_mem64(code, VEX_X64_RAX, 8, endGpr);
                vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                break;
            }

            case VEX_OP_RANGE_START_VAL: {
                u8 baseGpr = vex_x64_vreg_or_load(code, &ra, (*ins).a, VEX_X64_RCX);
                u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                u8 outGpr = physDst != 0xFFu ? physDst : VEX_X64_RAX;
                vex_x64_load_mem64(code, outGpr, baseGpr, 0);
                if (physDst == 0xFFu) {
                    vex_x64_vreg_store(code, &ra, (*ins).dst, outGpr);
                }
                break;
            }

            case VEX_OP_RANGE_END_VAL: {
                u8 baseGpr = vex_x64_vreg_or_load(code, &ra, (*ins).a, VEX_X64_RCX);
                u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                u8 outGpr = physDst != 0xFFu ? physDst : VEX_X64_RAX;
                vex_x64_load_mem64(code, outGpr, baseGpr, 8);
                if (physDst == 0xFFu) {
                    vex_x64_vreg_store(code, &ra, (*ins).dst, outGpr);
                }
                break;
            }

            case VEX_OP_INDEX_SET_VAL: {
                u32 elemSize = (u32) vex_vm_elem_size_for_reg(u, m, (*ins).dst, (*ins).c);
                vex_x64_vreg_load(code, &ra, VEX_X64_RCX, (*ins).dst);
                vex_x64_vreg_load(code, &ra, VEX_X64_RDX, (*ins).a);
                if (elemSize != 1u) {
                    vex_x64_mov_imm32(code, VEX_X64_R8, elemSize);
                    vex_x64_imul_rr(code, VEX_X64_RDX, VEX_X64_R8);
                }
                vex_x64_add_rr(code, VEX_X64_RCX, VEX_X64_RDX);
                u8 valGpr = vex_x64_vreg_or_load(code, &ra, (*ins).b, VEX_X64_RAX);
                if (elemSize == 4u && vex_x64_reg_is_float(u, m, (*ins).b)) {
                    vex_x64_movq_xmm_gpr(code, 0u, valGpr);
                    vex_x64_cvtsd2ss(code, 0u, 0u);
                    vex_x64_movq_gpr_xmm(code, VEX_X64_RAX, 0u);
                    valGpr = VEX_X64_RAX;
                }
                vex_x64_emit_sized_store(code, VEX_X64_RCX, 8, valGpr, elemSize);
                break;
            }

            case VEX_OP_LABEL_VAL:
                labels[lblCount].labelId = (*ins).dst;
                labels[lblCount].off = (*code).len;
                lblCount = lblCount + 1u;
                break;

            case VEX_OP_JMP_VAL:
                fixes[fixCount].patchOff = vex_x64_jmp_rel32(code);
                fixes[fixCount].targetId = (*ins).dst;
                fixes[fixCount].kind = (u8) VEX_X64_FIX_LABEL;
                fixCount = fixCount + 1u;
                break;

            case VEX_OP_BR_IF_FALSE_VAL: {
                u8 condGpr = vex_x64_vreg_or_load(code, &ra, (*ins).a, VEX_X64_RAX);
                vex_x64_test_rr(code, condGpr, condGpr);
                fixes[fixCount].patchOff = vex_x64_je_rel32(code);
                fixes[fixCount].targetId = (*ins).dst;
                fixes[fixCount].kind = (u8) VEX_X64_FIX_LABEL;
                fixCount = fixCount + 1u;
                break;
            }

            case VEX_OP_ARG_VAL:
                if ((*ins).dst < 16u) {
                    pendingArgs[(*ins).dst] = (*ins).a;
                    hasPendingArg[(*ins).dst] = true;
                }
                break;

            case VEX_OP_CALL_LOCAL_VAL: {
                const char *mn = vex_x64_name_str(u, (*ins).a);
                u32 rawArgs = (*ins).c > 0u ? (u32) (*ins).c : (u32) (*ins).d;
                u32 targetIdx = vex_x64_resolve_method(mod, unitIdx, nullptr, mn, rawArgs);
                if (targetIdx == 0xFFFFFFFFu) {
                    fprintf(stderr, "error: [X86_64]: unresolved CALL_LOCAL '%s'\n", mn ? mn : "?");
                    ok = false;
                    break;
                }
                u32 argc = rawArgs < 6u ? rawArgs : 6u;
                for (u32 a = 0u; a < argc; a++) {
                    if (hasPendingArg[a]) {
                        vex_x64_vreg_load(code, &ra, sysvArgs[a], pendingArgs[a]);
                    }
                }
                for (u32 a = 0u; a < 16u; a++) {
                    hasPendingArg[a] = false;
                }
                u32 patchOff = vex_x64_call_rel32(code);
                vex_x64_fixlist_push(gfix, patchOff, targetIdx, (u8) VEX_X64_FIX_CALL_METHOD);
                vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                break;
            }

            case VEX_OP_CALL_CLASS_VAL: {
                const char *cn = vex_x64_name_str(u, (*ins).a);
                const char *mn = vex_x64_name_str(u, (*ins).b);
                u32 rawArgs = (*ins).d > 0u ? (u32) (*ins).d : (u32) (*ins).c;
                u32 targetIdx = vex_x64_resolve_method(mod, unitIdx, cn, mn, rawArgs);
                if (targetIdx == 0xFFFFFFFFu) {
                    fprintf(stderr, "error: [X86_64]: unresolved CALL_CLASS '%s.%s'\n",
                            cn ? cn : "?", mn ? mn : "?");
                    ok = false;
                    break;
                }
                u32 argc = rawArgs < 6u ? rawArgs : 6u;
                for (u32 a = 0u; a < argc; a++) {
                    if (hasPendingArg[a]) {
                        vex_x64_vreg_load(code, &ra, sysvArgs[a], pendingArgs[a]);
                    }
                }
                for (u32 a = 0u; a < 16u; a++) {
                    hasPendingArg[a] = false;
                }
                u32 patchOff = vex_x64_call_rel32(code);
                vex_x64_fixlist_push(gfix, patchOff, targetIdx, (u8) VEX_X64_FIX_CALL_METHOD);
                vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                break;
            }

            case VEX_OP_CALL_BUILTIN_VAL: {
                const char *bn = vex_x64_name_str(u, (*ins).a);
                const char *mn = vex_x64_name_str(u, (*ins).b);
                u32 argc = (*ins).d < 16u ? (u32) (*ins).d : 16u;
                if (bn && mn && strcmp(bn, "Console") == 0
                    && (strcmp(mn, "print") == 0 || strcmp(mn, "println") == 0 || strcmp(mn, "write") == 0)) {
                    for (u32 a = 0u; a < argc; a++) {
                        if (hasPendingArg[a]) {
                            u16 ar = pendingArgs[a];
                            vex_x64_vreg_load(code, &ra, VEX_X64_RDI, ar);
                            if (vex_x64_reg_is_string(u, m, ar)) {
                                vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_PRINT_STR);
                            } else if (vex_x64_reg_is_bool(u, m, ar)) {
                                vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_PRINT_BOOL);
                            } else if (vex_x64_reg_is_float(u, m, ar)) {
                                vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_PRINT_F64);
                            } else if (vex_x64_reg_is_unsigned(u, m, ar)) {
                                vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_PRINT_U64);
                            } else {
                                vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_PRINT_I64);
                            }
                        }
                        hasPendingArg[a] = false;
                    }
                    if (strcmp(mn, "write") != 0) {
                        vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_PRINT_NL);
                    }
                    break;
                }
                if (bn && mn && strcmp(bn, "String") == 0
                    && (strcmp(mn, "len") == 0 || strcmp(mn, "length") == 0)) {
                    if (argc >= 1u && hasPendingArg[0]) {
                        u8 baseGpr = vex_x64_vreg_or_load(code, &ra, pendingArgs[0], VEX_X64_RCX);
                        u8 physDst = vex_x64_vreg_phys(&ra, (*ins).dst);
                        u8 outGpr = physDst != 0xFFu ? physDst : VEX_X64_RAX;
                        vex_x64_load_mem64(code, outGpr, baseGpr, 0);
                        if (physDst == 0xFFu) {
                            vex_x64_vreg_store(code, &ra, (*ins).dst, outGpr);
                        }
                    }
                    for (u32 a = 0u; a < argc; a++) {
                        hasPendingArg[a] = false;
                    }
                    break;
                }
                if (bn && mn && strcmp(bn, "String") == 0 && strcmp(mn, "parse") == 0) {
                    if (argc >= 1u && hasPendingArg[0]) {
                        u16 ar = pendingArgs[0];
                        if (vex_x64_reg_is_string(u, m, ar)) {
                            vex_x64_vreg_load(code, &ra, VEX_X64_RAX, ar);
                            vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                        } else {
                            vex_x64_vreg_load(code, &ra, VEX_X64_RDI, ar);
                            vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_I64_TO_STR);
                            vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                        }
                    }
                    for (u32 a = 0u; a < argc; a++) {
                        hasPendingArg[a] = false;
                    }
                    break;
                }
                if (bn && mn && strcmp(bn, "Object") == 0 && strcmp(mn, "address") == 0) {
                    if (argc >= 1u && hasPendingArg[0]) {
                        u16 ar = pendingArgs[0];
                        if (vex_x64_reg_is_ref(u, m, ar)) {
                            vex_x64_vreg_load(code, &ra, VEX_X64_RAX, ar);
                        } else {
                            vex_x64_lea_rbp(code, VEX_X64_RAX, vex_x64_vreg_disp(&ra, ar));
                        }
                        vex_x64_vreg_store(code, &ra, (*ins).dst, VEX_X64_RAX);
                    }
                    for (u32 a = 0u; a < argc; a++) {
                        hasPendingArg[a] = false;
                    }
                    break;
                }
                if (bn && mn && strcmp(bn, "System") == 0 && strcmp(mn, "crash") == 0) {
                    if (argc >= 1u && hasPendingArg[0]) {
                        vex_x64_vreg_load(code, &ra, VEX_X64_RDI, pendingArgs[0]);
                        vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_PRINT_STR);
                        vex_x64_emit_stub_call(code, gfix, VEX_X64_STUB_PRINT_NL);
                    }
                    vex_x64_mov_imm64(code, VEX_X64_RAX, 1ULL);
                    vex_x64_emit_exit(code, gfix, targetOs);
                    for (u32 a = 0u; a < argc; a++) {
                        hasPendingArg[a] = false;
                    }
                    break;
                }
                if (bn && mn && strcmp(bn, "System") == 0 && strcmp(mn, "exit") == 0) {
                    if (argc >= 1u && hasPendingArg[0]) {
                        vex_x64_vreg_load(code, &ra, VEX_X64_RAX, pendingArgs[0]);
                    } else {
                        vex_x64_xor_rr(code, VEX_X64_RAX, VEX_X64_RAX);
                    }
                    vex_x64_emit_exit(code, gfix, targetOs);
                    for (u32 a = 0u; a < argc; a++) {
                        hasPendingArg[a] = false;
                    }
                    break;
                }
                fprintf(stderr, "error: [X86_64]: unsupported builtin '%s.%s'\n",
                        bn ? bn : "?", mn ? mn : "?");
                ok = false;
                break;
            }

            case VEX_OP_RET_VAL:
                vex_x64_vreg_load(code, &ra, VEX_X64_RAX, (*ins).a);
                if (isEntryMain) {
                    vex_x64_emit_exit(code, gfix, targetOs);
                } else {
                    vex_x64_emit_epilogue(code, &ra);
                }
                break;

            case VEX_OP_RET_VOID_VAL:
                vex_x64_xor_rr(code, VEX_X64_RAX, VEX_X64_RAX);
                if (isEntryMain) {
                    vex_x64_emit_exit(code, gfix, targetOs);
                } else {
                    vex_x64_emit_epilogue(code, &ra);
                }
                break;

            default:
                fprintf(stderr, "error: [X86_64]: unsupported opcode 0x%02x\n",
                        (unsigned int) (*ins).op);
                ok = false;
                break;
        }
    }

    if (isEntryMain) {
        vex_x64_xor_rr(code, VEX_X64_RAX, VEX_X64_RAX);
        vex_x64_emit_exit(code, gfix, targetOs);
    } else {
        vex_x64_xor_rr(code, VEX_X64_RAX, VEX_X64_RAX);
        vex_x64_emit_epilogue(code, &ra);
    }

    for (u32 f = 0u; f < fixCount && ok; f++) {
        u32 targetOff = 0xFFFFFFFFu;
        for (u32 l = 0u; l < lblCount; l++) {
            if (labels[l].labelId == (u16) fixes[f].targetId) {
                targetOff = labels[l].off;
                break;
            }
        }
        if (targetOff == 0xFFFFFFFFu) {
            fprintf(stderr, "error: [X86_64]: unresolved label %u\n", fixes[f].targetId);
            ok = false;
            break;
        }
        i32 rel = (i32) targetOff - (i32) (fixes[f].patchOff + 4u);
        vex_x64_patch_u32(code, fixes[f].patchOff, (u32) rel);
    }

    free(labels);
    free(fixes);
    vex_x64_regalloc_free(&ra);
    return ok && !(*code).oom && !(*rodata).oom && !(*gfix).oom;
}

bool vex_x64_codegen_units(const VexVmUnit *const *units, u32 unitCount,
                           VexX64TargetOs targetOs, VexX64CodegenOut *out)
{
    if (!units || unitCount == 0u || !units[0] || !out) {
        return false;
    }
    memset(out, 0, sizeof(VexX64CodegenOut));

    u32 *unitMethodBase = (u32 *) calloc((size_t) unitCount, sizeof(u32));
    if (!unitMethodBase) {
        return false;
    }
    u32 totalMethods = 0u;
    for (u32 ui = 0u; ui < unitCount; ui++) {
        unitMethodBase[ui] = totalMethods;
        if (units[ui]) {
            totalMethods = totalMethods + (*units[ui]).methodCount;
        }
    }

    VexX64MethodSlot *slots = (VexX64MethodSlot *) calloc((size_t) (totalMethods > 0u ? totalMethods : 1u),
                                                          sizeof(VexX64MethodSlot));
    if (!slots) {
        free(unitMethodBase);
        return false;
    }
    u32 cursor = 0u;
    for (u32 ui = 0u; ui < unitCount; ui++) {
        if (!units[ui]) {
            continue;
        }
        for (u32 mi = 0u; mi < (*units[ui]).methodCount; mi++) {
            slots[cursor].unitIdx = ui;
            slots[cursor].localIdx = mi;
            slots[cursor].globalIdx = cursor;
            cursor = cursor + 1u;
        }
    }

    VexX64ModuleCtx mod;
    mod.units = units;
    mod.unitCount = unitCount;
    mod.slots = slots;
    mod.slotCount = totalMethods;
    mod.unitMethodBase = unitMethodBase;

    u32 mainGlobalIdx = vex_x64_find_method_in_unit(&mod, 0u, "main", 0u, false);
    if (mainGlobalIdx == 0xFFFFFFFFu) {
        fprintf(stderr, "error: [X86_64]: no 'main' method found in entry unit\n");
        free(slots);
        free(unitMethodBase);
        return false;
    }

    vex_x64_buf_init(&(*out).code, 4096u);
    vex_x64_buf_init(&(*out).rodata, 1024u);
    vex_x64_fixlist_init(&(*out).fixups);
    (*out).methodCount = totalMethods;
    (*out).methodOffs = (u32 *) calloc((size_t) (totalMethods > 0u ? totalMethods : 1u), sizeof(u32));
    if (!(*out).methodOffs) {
        free(slots);
        free(unitMethodBase);
        vex_x64_codegen_free(out);
        return false;
    }

    bool *reachable = (bool *) calloc((size_t) (totalMethods > 0u ? totalMethods : 1u), sizeof(bool));
    u32 *workQ = (u32 *) calloc((size_t) (totalMethods > 0u ? totalMethods : 1u), sizeof(u32));
    if (!reachable || !workQ) {
        free(reachable);
        free(workQ);
        free(slots);
        free(unitMethodBase);
        vex_x64_codegen_free(out);
        return false;
    }
    reachable[mainGlobalIdx] = true;
    workQ[0] = mainGlobalIdx;
    u32 qHead = 0u;
    u32 qTail = 1u;
    while (qHead < qTail) {
        u32 curGi = workQ[qHead];
        qHead = qHead + 1u;
        u32 ui = slots[curGi].unitIdx;
        u32 mi = slots[curGi].localIdx;
        const VexVmUnit *u = units[ui];
        const VexVmMethod *m = &(*u).methods[mi];
        for (u32 k = 0u; k < (*m).instrCount; k++) {
            const VexVmInstr *ins = &(*m).instrs[k];
            u32 targetIdx = 0xFFFFFFFFu;
            if ((*ins).op == VEX_OP_CALL_LOCAL_VAL) {
                const char *mn = vex_x64_name_str(u, (*ins).a);
                u32 rawArgs = (*ins).c > 0u ? (u32) (*ins).c : (u32) (*ins).d;
                targetIdx = vex_x64_resolve_method(&mod, ui, nullptr, mn, rawArgs);
            } else if ((*ins).op == VEX_OP_CALL_CLASS_VAL) {
                const char *cn = vex_x64_name_str(u, (*ins).a);
                const char *mn = vex_x64_name_str(u, (*ins).b);
                u32 rawArgs = (*ins).d > 0u ? (u32) (*ins).d : (u32) (*ins).c;
                targetIdx = vex_x64_resolve_method(&mod, ui, cn, mn, rawArgs);
            }
            if (targetIdx < totalMethods && !reachable[targetIdx]) {
                reachable[targetIdx] = true;
                workQ[qTail] = targetIdx;
                qTail = qTail + 1u;
            }
        }
    }
    free(workQ);

    vex_x64_emit_runtime_stubs(&(*out).code, &(*out).fixups, targetOs, (*out).stubOffs);

    bool ok = true;
    for (u32 gi = 0u; gi < totalMethods && ok; gi++) {
        if (!reachable[gi]) {
            continue;
        }
        u32 ui = slots[gi].unitIdx;
        u32 mi = slots[gi].localIdx;
        ok = vex_x64_emit_method(&(*out).code, &(*out).rodata, &mod, ui, mi,
                                 gi == mainGlobalIdx, targetOs, &(*out).fixups,
                                 &(*out).methodOffs[gi]);
    }

    free(reachable);
    free(slots);
    free(unitMethodBase);
    if (!ok) {
        vex_x64_codegen_free(out);
        return false;
    }
    (*out).entryOff = (*out).methodOffs[mainGlobalIdx];
    return true;
}

bool vex_x64_codegen_unit(const VexVmUnit *unit, VexX64TargetOs targetOs, VexX64CodegenOut *out)
{
    if (!unit || !out) {
        return false;
    }
    const VexVmUnit *units[1];
    units[0] = unit;
    return vex_x64_codegen_units(units, 1u, targetOs, out);
}

void vex_x64_codegen_free(VexX64CodegenOut *out)
{
    if (!out) {
        return;
    }
    if ((*out).methodOffs) {
        free((*out).methodOffs);
        (*out).methodOffs = nullptr;
    }
    vex_x64_fixlist_free(&(*out).fixups);
    vex_x64_buf_free(&(*out).rodata);
    vex_x64_buf_free(&(*out).code);
    (*out).methodCount = 0u;
    (*out).entryOff = 0u;
}
