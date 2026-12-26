#include "compactor/compactor.h"
#include "compactor/compactor_trim.h"
#include "emit/emit_gpu.h"
#include "emit/emit_air_metallib.h"
#include "diag/diag.h"

#include <stdlib.h>
#include <unistd.h>

static bool g_vexCompAllowGpuShellOut = true;

bool vex_compactor_set_allow_gpu_shell_out(bool allow)
{
    bool prev = g_vexCompAllowGpuShellOut;
    g_vexCompAllowGpuShellOut = allow;
    return prev;
}

static u64 VexComp_fnvUpdate(u64 h, const void *data, bytes len)
{
    const u8 *p = (const u8 *) data;
    for (bytes i = 0u; i < len; i++) {
        h = h ^ (u64) p[i];
        h = h * 1099511628211ULL;
    }
    return h;
}

static u64 VexComp_fnvStr(u64 h, VexStr s)
{
    u32 len32 = (u32) s.len;
    h = VexComp_fnvUpdate(h, &len32, sizeof(len32));
    if (s.len > 0u && s.data) {
        h = VexComp_fnvUpdate(h, s.data, s.len);
    }
    return h;
}

static u16 VexComp_internName(VexCompLowerer *lo, u8 kind, VexStr text, u8 flags, u16 auxA, u16 auxB)
{
    VexCompUnit *u = (*lo).unit;
    for (u32 i = 0u; i < (*u).nameCount; i++) {
        if ((*u).names[i].kind == kind &&
            (*u).names[i].flags == flags &&
            (*u).names[i].auxA == auxA &&
            (*u).names[i].auxB == auxB &&
            VexStr_equals((*u).names[i].text, text)) {
            return (u16) i;
        }
    }
    if ((*u).nameCount == (*lo).nameCap) {
        u32 next = (*lo).nameCap > 0u ? (*lo).nameCap * 2u : 32u;
        (*u).names = (VexCompNameEntry *) VexCompilerArena_grow(
            (*lo).arena, (*u).names,
            (bytes) (*lo).nameCap * sizeof(VexCompNameEntry),
            (bytes) next * sizeof(VexCompNameEntry));
        (*lo).nameCap = next;
    }
    u16 idx = (u16) (*u).nameCount;
    VexCompNameEntry ent;
    memset(&ent, 0, sizeof(VexCompNameEntry));
    ent.kind = kind;
    ent.flags = flags;
    ent.auxA = auxA;
    ent.auxB = auxB;
    ent.text = text;
    (*u).names[idx] = ent;
    (*u).nameCount = (*u).nameCount + 1u;
    return idx;
}

static u16 VexComp_appendFreshStr(VexCompLowerer *lo, VexStr text)
{
    VexCompUnit *u = (*lo).unit;
    if ((*u).nameCount == (*lo).nameCap) {
        u32 next = (*lo).nameCap > 0u ? (*lo).nameCap * 2u : 32u;
        (*u).names = (VexCompNameEntry *) VexCompilerArena_grow(
            (*lo).arena, (*u).names,
            (bytes) (*lo).nameCap * sizeof(VexCompNameEntry),
            (bytes) next * sizeof(VexCompNameEntry));
        (*lo).nameCap = next;
    }
    u16 idx = (u16) (*u).nameCount;
    VexCompNameEntry ent;
    memset(&ent, 0, sizeof(VexCompNameEntry));
    ent.kind = (u8) VEX_CNAME_STR;
    ent.text = text;
    (*u).names[idx] = ent;
    (*u).nameCount = (*u).nameCount + 1u;
    return idx;
}

static bool VexComp_resolveParamField(readonly VexOverseer *ov, readonly VexFile *file,
                                      readonly VexParam *p,
                                      readonly VexParamDecl **outDecl,
                                      readonly VexParamVariant **outVar)
{
    if (outDecl) { *outDecl = nullptr; }
    if (outVar) { *outVar = nullptr; }
    if (!ov || !p || (*p).isSelf || (*p).isFnParam || (*p).isSlice ||
        (*p).isAnonParam || (*p).paramFieldCount > 0u) {
        return false;
    }
    if ((*p).paramVariantName.len > 0u) {
        readonly VexParamDecl *pd = vex_overseer_find_param_decl(ov, file, (*p).typeName, nullptr);
        readonly VexParamVariant *pv = pd ? vex_overseer_find_param_variant(pd, (*p).paramVariantName, nullptr) : nullptr;
        if (!pd && file && VexStr_equals((*p).typeName, (*file).className)) {
            pv = vex_overseer_find_param_variant_unqualified(ov, file, (*p).paramVariantName, &pd, nullptr, nullptr);
        }
        if (pd && pv) {
            if (outDecl) { *outDecl = pd; }
            if (outVar) { *outVar = pv; }
            return true;
        }
        return false;
    }
    if ((*p).typeName.len > 0u && !vex_overseer_is_known_type(ov, file, (*p).typeName)) {
        readonly VexParamDecl *pd = nullptr;
        readonly VexParamVariant *pv = vex_overseer_find_param_variant_unqualified(ov, file, (*p).typeName, &pd, nullptr, nullptr);
        if (pd && pv) {
            if (outDecl) { *outDecl = pd; }
            if (outVar) { *outVar = pv; }
            return true;
        }
    }
    return false;
}

static VexStr VexComp_mangleVariantMethod(VexCompilerArena *arena, VexStr methName, VexStr varName)
{
    bytes total = methName.len + 2u + varName.len;
    char *buf = (char *) VexCompilerArena_alloc(arena, total + 1u);
    memcpy(buf, methName.data, methName.len);
    buf[methName.len] = '_';
    buf[methName.len + 1u] = '_';
    memcpy(buf + methName.len + 2u, varName.data, varName.len);
    buf[total] = '\0';
    return VexStr_fromParts(buf, total);
}

static bool s_compIncludeTests = false;

/**
 * Controls whether `#test` method bodies are emitted into packed `.vexc` units.
 *
 * @param include true to lower `#test` methods under `__vex_test_N`, false to omit bodies
 * @return previous setting
 */
bool vex_compactor_set_include_tests(bool include)
{
    bool prev = s_compIncludeTests;
    s_compIncludeTests = include;
    return prev;
}

static bool VexComp_methodNeedsOverloadMangle(readonly VexFile *cls, readonly VexMethod *meth)
{
    if (!cls || !meth || (*meth).isDeconstruct ||
        (*meth).isExtern || (*meth).isIntrinsic || (*meth).isTest || (*meth).name.len == 0u) {
        return false;
    }
    if ((*meth).isConstruct) {
        bytes ctorCount = 0u;
        for (bytes i = 0u; i < (*cls).methodCount; i++) {
            readonly VexMethod *other = &(*cls).methods[i];
            if ((*other).isConstruct && !(*other).isExtern && !(*other).isTest) {
                ctorCount = ctorCount + 1u;
                if (ctorCount >= 2u) {
                    return true;
                }
            }
        }
        return false;
    }
    bytes count = 0u;
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *other = &(*cls).methods[i];
        if (!(*other).isConstruct && !(*other).isDeconstruct && !(*other).isExtern &&
            !(*other).isTest && VexStr_equals((*other).name, (*meth).name)) {
            count = count + 1u;
            if (count >= 2u) {
                return true;
            }
        }
    }
    return false;
}

static VexStr VexComp_mangleOverloadMethod(VexCompilerArena *arena, readonly VexFile *cls,
                                           readonly VexMethod *meth)
{
    if (!arena || !VexComp_methodNeedsOverloadMangle(cls, meth)) {
        return meth ? (*meth).name : VexStr_fromC("");
    }
    bytes total = (*meth).name.len + 4u;
    for (bytes p = 0u; p < (*meth).paramCount; p++) {
        VexStr pty = (*meth).params[p].isSelf ? VexStr_fromC("self") : (*meth).params[p].typeName;
        if (pty.len == 0u) {
            pty = VexStr_fromC("any");
        }
        total = total + 1u + pty.len;
        if ((*meth).params[p].genericArgCount > 0u) {
            total = total + 2u;
            for (bytes g = 0u; g < (*meth).params[p].genericArgCount; g++) {
                total = total + (g > 0u ? 1u : 0u) + (*meth).params[p].genericArgs[g].len;
            }
        }
        if ((*meth).params[p].isSlice) {
            total = total + 3u;
        }
        if ((*meth).params[p].isVariadic) {
            total = total + 2u;
        }
    }
    VexStr rty = (*meth).returnType.len > 0u ? (*meth).returnType : VexStr_fromC("void");
    total = total + 4u + rty.len;
    if ((*meth).returnGenericArgCount > 0u) {
        total = total + 2u;
        for (bytes g = 0u; g < (*meth).returnGenericArgCount; g++) {
            total = total + (g > 0u ? 1u : 0u) + (*meth).returnGenericArgs[g].len;
        }
    }
    if ((*meth).returnIsSlice) {
        total = total + 3u;
    }
    char *buf = (char *) VexCompilerArena_alloc(arena, total + 1u);
    bytes pos = 0u;
    memcpy(buf + pos, (*meth).name.data, (*meth).name.len);
    pos = pos + (*meth).name.len;
    memcpy(buf + pos, "__ov", 4u);
    pos = pos + 4u;
    for (bytes p = 0u; p < (*meth).paramCount; p++) {
        VexStr pty = (*meth).params[p].isSelf ? VexStr_fromC("self") : (*meth).params[p].typeName;
        if (pty.len == 0u) {
            pty = VexStr_fromC("any");
        }
        buf[pos] = '_';
        pos = pos + 1u;
        memcpy(buf + pos, pty.data, pty.len);
        pos = pos + pty.len;
        if ((*meth).params[p].genericArgCount > 0u) {
            buf[pos] = '_';
            buf[pos + 1u] = 'g';
            pos = pos + 2u;
            for (bytes g = 0u; g < (*meth).params[p].genericArgCount; g++) {
                if (g > 0u) {
                    buf[pos] = '_';
                    pos = pos + 1u;
                }
                VexStr ga = (*meth).params[p].genericArgs[g];
                memcpy(buf + pos, ga.data, ga.len);
                pos = pos + ga.len;
            }
        }
        if ((*meth).params[p].isSlice) {
            memcpy(buf + pos, "_sl", 3u);
            pos = pos + 3u;
        }
        if ((*meth).params[p].isVariadic) {
            memcpy(buf + pos, "_v", 2u);
            pos = pos + 2u;
        }
    }
    memcpy(buf + pos, "__r_", 4u);
    pos = pos + 4u;
    memcpy(buf + pos, rty.data, rty.len);
    pos = pos + rty.len;
    if ((*meth).returnGenericArgCount > 0u) {
        buf[pos] = '_';
        buf[pos + 1u] = 'g';
        pos = pos + 2u;
        for (bytes g = 0u; g < (*meth).returnGenericArgCount; g++) {
            if (g > 0u) {
                buf[pos] = '_';
                pos = pos + 1u;
            }
            VexStr ga = (*meth).returnGenericArgs[g];
            memcpy(buf + pos, ga.data, ga.len);
            pos = pos + ga.len;
        }
    }
    if ((*meth).returnIsSlice) {
        memcpy(buf + pos, "_sl", 3u);
        pos = pos + 3u;
    }
    buf[pos] = '\0';
    return VexStr_fromParts(buf, pos);
}

static u16 VexComp_internType(VexCompLowerer *lo, VexStr ty)
{
    if (ty.len == 0u) {
        return VexComp_internName(lo, (u8) VEX_CNAME_TYPE, VexStr_fromC("void"), 0u, 0u, 0u);
    }
    if (lo && (*lo).file && VexStr_equalsC(ty, "T")) {
        VexStr cn = (*(*lo).file).className;
        if (VexStr_equalsC(cn, "Vec2") || VexStr_equalsC(cn, "Vec3") ||
            VexStr_equalsC(cn, "Vec4") || VexStr_equalsC(cn, "Mat2") ||
            VexStr_equalsC(cn, "Mat3") || VexStr_equalsC(cn, "Mat4") ||
            VexStr_equalsC(cn, "Rect")) {
            return VexComp_internName(lo, (u8) VEX_CNAME_TYPE, VexStr_fromC("f64"), 0u, 0u, 0u);
        }
    }
    if (lo && (*lo).ov) {
        readonly VexFile *eCls = vex_overseer_find_class((*lo).ov, ty);
        if ((!eCls || !vex_overseer_has_struct((*lo).ov, eCls)) && vex_overseer_find_enum((*lo).ov, ty) != nullptr) {
            return VexComp_internName(lo, (u8) VEX_CNAME_TYPE, VexStr_fromC("enum"), 0u, 0u, 0u);
        }
        readonly VexParamDecl *pd = vex_overseer_find_param_decl((*lo).ov, (*lo).file, ty, nullptr);
        if (!pd && !vex_overseer_is_known_type((*lo).ov, (*lo).file, ty)) {
            (discard) vex_overseer_find_param_variant_unqualified((*lo).ov, (*lo).file, ty, &pd, nullptr, nullptr);
        }
        if (pd && vex_overseer_param_fits_regpair((*lo).ov, pd)) {
            return VexComp_internName(lo, (u8) VEX_CNAME_TYPE, VexStr_fromC("range"), 0u, 0u, 0u);
        }
    }
    return VexComp_internName(lo, (u8) VEX_CNAME_TYPE, ty, 0u, 0u, 0u);
}

static fn VexComp_unwrapArrayType(VexStr ty, readonly VexStr *gargs, bytes gcount, bool isSlice,
                                  VexStr *outTy, bool *outIsSlice)
{
    if (!isSlice && VexStr_equalsC(ty, "array") && gargs && gcount > 0u) {
        *outTy = gargs[0];
        *outIsSlice = true;
        return;
    }
    *outTy = ty;
    *outIsSlice = isSlice;
}

static u16 VexComp_allocRegEx(VexCompLowerer *lo, u16 typeIdx, u16 elemTypeIdx, u8 regFlags, bool isSlice)
{
    if ((*lo).regCount == (*lo).regCap) {
        u16 next = (*lo).regCap > 0u ? (u16) ((*lo).regCap * 2u) : 16u;
        (*lo).regTypes = (VexCompRegType *) VexCompilerArena_grow(
            (*lo).arena, (*lo).regTypes,
            (bytes) (*lo).regCap * sizeof(VexCompRegType),
            (bytes) next * sizeof(VexCompRegType));
        (*lo).regCap = next;
    }
    u16 r = (*lo).regCount;
    u8 flags = regFlags;
    if (isSlice) {
        flags = (u8) (flags | VEX_CREG_SLICE);
    }
    (*lo).regTypes[r].typeIdx = typeIdx;
    (*lo).regTypes[r].elemTypeIdx = elemTypeIdx;
    (*lo).regTypes[r].regFlags = flags;
    (*lo).regTypes[r].isSlice = isSlice;
    (*lo).regCount = (u16) ((*lo).regCount + 1u);
    return r;
}

static u16 VexComp_allocReg(VexCompLowerer *lo, u16 typeIdx, bool isSlice)
{
    return VexComp_allocRegEx(lo, typeIdx, 0u, 0u, isSlice);
}

static fn VexComp_emit(VexCompLowerer *lo, VexCompInstr ins)
{
    if ((*lo).instrCount == (*lo).instrCap) {
        u32 next = (*lo).instrCap > 0u ? (*lo).instrCap * 2u : 32u;
        (*lo).instrs = (VexCompInstr *) VexCompilerArena_grow(
            (*lo).arena, (*lo).instrs,
            (bytes) (*lo).instrCap * sizeof(VexCompInstr),
            (bytes) next * sizeof(VexCompInstr));
        (*lo).instrLines = (u32 *) VexCompilerArena_grow(
            (*lo).arena, (*lo).instrLines,
            (bytes) (*lo).instrCap * sizeof(u32),
            (bytes) next * sizeof(u32));
        (*lo).instrCols = (u16 *) VexCompilerArena_grow(
            (*lo).arena, (*lo).instrCols,
            (bytes) (*lo).instrCap * sizeof(u16),
            (bytes) next * sizeof(u16));
        (*lo).instrCap = next;
    }
    u32 idx = (*lo).instrCount;
    (*lo).instrs[idx] = ins;
    (*lo).instrLines[idx] = (*lo).curLine;
    (*lo).instrCols[idx] = (u16) ((*lo).curCol > 0xFFFFu ? 0xFFFFu : (*lo).curCol);
    (*lo).instrCount = idx + 1u;
}

static fn VexComp_pushLocalEx(VexCompLowerer *lo, VexStr name, u16 reg,
                              u16 typeIdx, u16 elemTypeIdx, u8 regFlags, bool isSlice)
{
    if ((*lo).localCount == (*lo).localCap) {
        bytes next = (*lo).localCap > 0u ? (*lo).localCap * 2u : 16u;
        (*lo).locals = (VexCompLocal *) VexCompilerArena_grow(
            (*lo).arena, (*lo).locals,
            (*lo).localCap * sizeof(VexCompLocal),
            next * sizeof(VexCompLocal));
        (*lo).localCap = next;
    }
    memset(&(*lo).locals[(*lo).localCount], 0, sizeof(VexCompLocal));
    (*lo).locals[(*lo).localCount].coexistOuterReg = 0xFFFFu;
    (*lo).locals[(*lo).localCount].name = name;
    (*lo).locals[(*lo).localCount].reg = reg;
    (*lo).locals[(*lo).localCount].typeIdx = typeIdx;
    (*lo).locals[(*lo).localCount].elemTypeIdx = elemTypeIdx;
    (*lo).locals[(*lo).localCount].regFlags = regFlags;
    (*lo).locals[(*lo).localCount].isSlice = isSlice;
    (*lo).localCount = (*lo).localCount + 1u;
}

static u64 VexComp_coexistTypeTagEx(VexStr name, bool isSlice)
{
    u64 h = 14695981039346656037ULL;
    bool sliceTag = isSlice;
    if (name.data && name.len > 0u) {
        bytes start = 0u;
        bytes end = name.len;
        if (end >= 2u && name.data[end - 2u] == '[' && name.data[end - 1u] == ']') {
            end = end - 2u;
            sliceTag = true;
        }
        for (bytes i = 0u; i < end; i++) {
            if (name.data[i] == '<') {
                end = i;
                break;
            }
            if (name.data[i] == '.') {
                start = i + 1u;
            }
        }
        for (bytes i = start; i < end; i++) {
            h = h ^ (u64) (u8) name.data[i];
            h = h * 1099511628211ULL;
        }
    }
    if (sliceTag) {
        h = (h ^ (u64) (u8) '[') * 1099511628211ULL;
        h = (h ^ (u64) (u8) ']') * 1099511628211ULL;
    }
    return (h & 0x7FFFFFFFFFFFFFFFULL) | 1ULL;
}

static u64 VexComp_coexistTypeTag(VexStr name)
{
    return VexComp_coexistTypeTagEx(name, false);
}

static fn VexComp_pushLocal(VexCompLowerer *lo, VexStr name, u16 reg, u16 typeIdx, bool isSlice)
{
    VexComp_pushLocalEx(lo, name, reg, typeIdx, 0u, isSlice ? (u8) VEX_CREG_SLICE : 0u, isSlice);
}

static readonly VexCompLocal *VexComp_findLocal(readonly VexCompLowerer *lo, VexStr name)
{
    for (bytes i = (*lo).localCount; i > 0u; i--) {
        if (VexStr_equals((*lo).locals[i - 1u].name, name)) {
            return &(*lo).locals[i - 1u];
        }
    }
    return nullptr;
}

static u8 VexComp_proofFlags(readonly VexCompLowerer *lo, const void *node, VexMirCheckKind kind, u8 provedBit)
{
    if (!lo || !(*lo).mir || !node) {
        return 0u;
    }
    VexMirProofState st = vex_mir_lookup_proof((*lo).mir, node, kind);
    if (st == VEX_PROOF_SAFE) {
        return provedBit;
    }
    if (st == VEX_PROOF_ASSERT_TRAPPED) {
        return (u8) VEX_CIFLAG_ASSERT_TRAPPED;
    }
    return 0u;
}

static bool VexComp_isSecureType(VexStr ty)
{
    return VexStr_equalsC(ty, "secure") || VexStr_equalsC(ty, "DarkVault");
}

static bool VexComp_isTransientType(VexStr ty)
{
    return VexStr_equalsC(ty, "transient");
}

static bool VexComp_isPagedType(VexStr ty)
{
    return VexStr_equalsC(ty, "paged");
}

static VexStr VexComp_pagedInnerElem(VexStr genericArg)
{
    if (genericArg.len > 6u && (memcmp(genericArg.data, "array_", 6u) == 0 || memcmp(genericArg.data, "Array_", 6u) == 0)) {
        return VexStr_fromParts(genericArg.data + 6u, genericArg.len - 6u);
    }
    if (genericArg.len > 2u && genericArg.data[genericArg.len - 2u] == '[' && genericArg.data[genericArg.len - 1u] == ']') {
        return VexStr_fromParts(genericArg.data, genericArg.len - 2u);
    }
    return genericArg;
}

static bool VexComp_typeTouchesSecure(VexStr ty)
{
    return VexComp_isSecureType(ty) || VexComp_isTransientType(ty);
}

static u64 VexComp_capsForExternHeader(VexStr hdr)
{
    if (VexStr_equalsC(hdr, "shim/tls_apple.h")) {
        return VEX_CAP_NET;
    }
    if (VexStr_equalsC(hdr, "vex_os_shim.h")) {
        return VEX_CAP_IO;
    }
    return VEX_CAP_NONE;
}

static u64 VexComp_capsForClassCall(VexStr objName)
{
    if (VexStr_equalsC(objName, "Console") || VexStr_equalsC(objName, "File") ||
        VexStr_equalsC(objName, "Directory")) {
        return VEX_CAP_IO;
    }
    if (VexStr_equalsC(objName, "System")) {
        return VEX_CAP_SYS;
    }
    if (VexStr_equalsC(objName, "ObjC") || VexStr_equalsC(objName, "Window")) {
        return VEX_CAP_WINDOW;
    }
    if (VexStr_equalsC(objName, "Metal") || VexStr_equalsC(objName, "GraphicsDevice") ||
        VexStr_equalsC(objName, "GraphicsBuffer") || VexStr_equalsC(objName, "GraphicsCompute") ||
        VexStr_equalsC(objName, "GraphicsImage") || VexStr_equalsC(objName, "GraphicsSurface") ||
        VexStr_equalsC(objName, "GraphicsRenderer") || VexStr_equalsC(objName, "VertexCompute") ||
        VexStr_equalsC(objName, "FragmentFunction") || VexStr_equalsC(objName, "FragmentCompute")) {
        return VEX_CAP_GPU;
    }
    return VEX_CAP_NONE;
}

static bool VexComp_isHandleType(readonly VexOverseer *ov, VexStr ty)
{
    if (ty.len == 0u) {
        return false;
    }
    if (VexStr_equalsC(ty, "Object") || VexStr_equalsC(ty, "Array") ||
        VexStr_equalsC(ty, "Class") || VexStr_equalsC(ty, "any")) {
        return true;
    }
    if (ov) {
        readonly VexFile *cls = vex_overseer_find_class(ov, ty);
        if (cls && !(*cls).isPrimitive) {
            return true;
        }
    }
    return false;
}

static u32 VexComp_typeByteSize(readonly VexOverseer *ov, VexStr ty)
{
    if (ty.len == 0u || VexStr_equalsC(ty, "void")) {
        return 0u;
    }
    if (VexStr_equalsC(ty, "i8") || VexStr_equalsC(ty, "u8") ||
        VexStr_equalsC(ty, "bool") || VexStr_equalsC(ty, "char") ||
        VexStr_equalsC(ty, "byte") || VexStr_equalsC(ty, "bit1") ||
        VexStr_equalsC(ty, "bit2") || VexStr_equalsC(ty, "bit4") ||
        VexStr_equalsC(ty, "bit8") || VexStr_equalsC(ty, "utf8")) {
        return 1u;
    }
    if (VexStr_equalsC(ty, "i16") || VexStr_equalsC(ty, "u16") ||
        VexStr_equalsC(ty, "bit16")) {
        return 2u;
    }
    if (VexStr_equalsC(ty, "i32") || VexStr_equalsC(ty, "u32") ||
        VexStr_equalsC(ty, "f32") || VexStr_equalsC(ty, "int") ||
        VexStr_equalsC(ty, "float") || VexStr_equalsC(ty, "bit32") ||
        VexStr_equalsC(ty, "color") || VexStr_equalsC(ty, "enum")) {
        return 4u;
    }
    if (VexStr_equalsC(ty, "string") || VexStr_equalsC(ty, "str") ||
        VexStr_equalsC(ty, "range") || VexStr_equalsC(ty, "array") ||
        VexStr_equalsC(ty, "Array") ||
        (ty.len > 6u && memcmp(ty.data, "array_", 6u) == 0)) {
        return 16u;
    }
    if (VexStr_equalsC(ty, "str256")) {
        return 32u;
    }
    if (VexStr_equalsC(ty, "str512")) {
        return 64u;
    }
    if (VexStr_equalsC(ty, "Vec2_fix64")) {
        return 16u;
    }
    if (VexStr_equalsC(ty, "Vec3_fix64")) {
        return 24u;
    }
    if (VexStr_equalsC(ty, "Vec4_fix64")) {
        return 32u;
    }
    if (VexComp_isHandleType(ov, ty)) {
        return 16u;
    }
    return 8u;
}

static VexStr VexComp_regTypeName(readonly VexCompLowerer *lo, u16 reg)
{
    VexStr empty;
    empty.data = nullptr;
    empty.len = 0u;
    if (reg >= (*lo).regCount) {
        return empty;
    }
    u16 tid = (*lo).regTypes[reg].typeIdx;
    if (tid >= (*(*lo).unit).nameCount) {
        return empty;
    }
    return (*(*lo).unit).names[tid].text;
}

static bool VexComp_isTryType(VexStr ty)
{
    return VexStr_equalsC(ty, "try") || VexStr_equalsC(ty, "Try");
}

static bool VexComp_isSubclassOf(readonly VexOverseer *ov, VexStr subName, VexStr baseName)
{
    if (!ov || subName.len == 0u || baseName.len == 0u) {
        return false;
    }
    if (VexStr_equals(subName, baseName)) {
        return true;
    }
    VexStr cur = subName;
    for (u32 depth = 0u; depth < 32u; depth++) {
        readonly VexFile *cls = vex_overseer_find_class(ov, cur);
        if (!cls || (*cls).parentName.len == 0u) {
            return false;
        }
        if (VexStr_equals((*cls).parentName, baseName)) {
            return true;
        }
        cur = (*cls).parentName;
    }
    return false;
}

static fn VexComp_parseTryArgEx(VexCompLowerer *lo, VexStr raw, u16 *outTypeIdx,
                                bool *outIsSlice, bool *outIsPaged, u16 *outPagedElemIdx)
{
    VexStr base = raw;
    bool isSl = false;
    bool isPg = false;
    u16 pgElem = 0u;
    if (base.len > 6u && memcmp(base.data, "paged_", 6u) == 0) {
        VexStr innerRaw = VexStr_fromParts(base.data + 6u, base.len - 6u);
        VexStr elemStr = VexComp_pagedInnerElem(innerRaw);
        base = VexStr_fromC("paged");
        isSl = false;
        isPg = true;
        pgElem = VexComp_internType(lo, elemStr);
    } else if (base.len > 2u && base.data[base.len - 2u] == '[' && base.data[base.len - 1u] == ']') {
        base = VexStr_fromParts(base.data, base.len - 2u);
        isSl = true;
    }
    if (outTypeIdx) {
        *outTypeIdx = VexComp_internType(lo, base.len > 0u ? base : VexStr_fromC("i64"));
    }
    if (outIsSlice) {
        *outIsSlice = isSl;
    }
    if (outIsPaged) {
        *outIsPaged = isPg;
    }
    if (outPagedElemIdx) {
        *outPagedElemIdx = pgElem;
    }
}

static fn VexComp_parseTryArg(VexCompLowerer *lo, VexStr raw, u16 *outTypeIdx, bool *outIsSlice)
{
    VexComp_parseTryArgEx(lo, raw, outTypeIdx, outIsSlice, nullptr, nullptr);
}

static u32 VexComp_tryPayloadSize(readonly VexCompLowerer *lo, u16 tyIdx, bool isSlice)
{
    if (isSlice) {
        return 16u;
    }
    if (tyIdx >= (*(*lo).unit).nameCount) {
        return 8u;
    }
    VexStr tyStr = (*(*lo).unit).names[tyIdx].text;
    if (VexComp_isHandleType((*lo).ov, tyStr)) {
        return 16u;
    }
    u32 sz = VexComp_typeByteSize((*lo).ov, tyStr);
    if (sz == 0u) {
        return 8u;
    }
    return sz;
}

static bool VexComp_tryIsErrReg(readonly VexCompLowerer *lo, u16 valReg, u16 errTyIdx, bool errIsSlice)
{
    if (valReg >= (*lo).regCount || errTyIdx >= (*(*lo).unit).nameCount) {
        return false;
    }
    bool valSl = (*lo).regTypes[valReg].isSlice;
    if (valSl != errIsSlice) {
        return false;
    }
    VexStr valStr = VexComp_regTypeName(lo, valReg);
    VexStr errStr = (*(*lo).unit).names[errTyIdx].text;
    if (VexStr_equals(valStr, errStr)) {
        return true;
    }
    if (!errIsSlice && VexComp_isSubclassOf((*lo).ov, valStr, errStr)) {
        return true;
    }
    return false;
}

static fn VexComp_emitTracePush(VexCompLowerer *lo, string filename, VexStr clsName, VexStr methName, u32 line, u32 col)
{
    u16 strTy = VexComp_internType(lo, VexStr_fromC("string"));
    u16 i64Ty = VexComp_internType(lo, VexStr_fromC("i64"));
    u16 voidTy = VexComp_internType(lo, VexStr_fromC("void"));
    VexStr fStr = VexStr_fromC(filename ? filename : "");
    u16 rFile = VexComp_allocReg(lo, strTy, false);
    VexCompInstr sf;
    memset(&sf, 0, sizeof(sf));
    sf.op = (u8) VEX_OP_CONST_STR;
    sf.dst = rFile;
    sf.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, fStr, 0u, 0u, 0u);
    VexComp_emit(lo, sf);
    u16 rCls = VexComp_allocReg(lo, strTy, false);
    VexCompInstr sc;
    memset(&sc, 0, sizeof(sc));
    sc.op = (u8) VEX_OP_CONST_STR;
    sc.dst = rCls;
    sc.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, clsName, 0u, 0u, 0u);
    VexComp_emit(lo, sc);
    u16 rMeth = VexComp_allocReg(lo, strTy, false);
    VexCompInstr sm;
    memset(&sm, 0, sizeof(sm));
    sm.op = (u8) VEX_OP_CONST_STR;
    sm.dst = rMeth;
    sm.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, methName, 0u, 0u, 0u);
    VexComp_emit(lo, sm);
    u16 rLine = VexComp_allocReg(lo, i64Ty, false);
    VexCompInstr sl;
    memset(&sl, 0, sizeof(sl));
    sl.op = (u8) VEX_OP_CONST_I64;
    sl.dst = rLine;
    sl.imm = (i64) line;
    VexComp_emit(lo, sl);
    u16 rCol = VexComp_allocReg(lo, i64Ty, false);
    VexCompInstr scol;
    memset(&scol, 0, sizeof(scol));
    scol.op = (u8) VEX_OP_CONST_I64;
    scol.dst = rCol;
    scol.imm = (i64) col;
    VexComp_emit(lo, scol);
    u16 regs[5];
    regs[0] = rFile;
    regs[1] = rCls;
    regs[2] = rMeth;
    regs[3] = rLine;
    regs[4] = rCol;
    for (u16 i = 0u; i < 5u; i++) {
        VexCompInstr ar;
        memset(&ar, 0, sizeof(ar));
        ar.op = (u8) VEX_OP_ARG;
        ar.dst = i;
        ar.a = regs[i];
        VexComp_emit(lo, ar);
    }
    u16 fnId = VexComp_internName(lo, (u8) VEX_CNAME_EXTERN_FN, VexStr_fromC("vex_trace_push"), 0u, 0u, 0u);
    u16 rDst = VexComp_allocReg(lo, voidTy, false);
    VexCompInstr ci;
    memset(&ci, 0, sizeof(ci));
    ci.op = (u8) VEX_OP_CALL_EXTERN;
    ci.dst = rDst;
    ci.a = fnId;
    ci.c = 5u;
    VexComp_emit(lo, ci);
}

static fn VexComp_emitTraceSetLoc(VexCompLowerer *lo, u32 line, u32 col)
{
    u16 i64Ty = VexComp_internType(lo, VexStr_fromC("i64"));
    u16 voidTy = VexComp_internType(lo, VexStr_fromC("void"));
    u16 rLine = VexComp_allocReg(lo, i64Ty, false);
    VexCompInstr sl;
    memset(&sl, 0, sizeof(sl));
    sl.op = (u8) VEX_OP_CONST_I64;
    sl.dst = rLine;
    sl.imm = (i64) line;
    VexComp_emit(lo, sl);
    u16 rCol = VexComp_allocReg(lo, i64Ty, false);
    VexCompInstr scol;
    memset(&scol, 0, sizeof(scol));
    scol.op = (u8) VEX_OP_CONST_I64;
    scol.dst = rCol;
    scol.imm = (i64) col;
    VexComp_emit(lo, scol);
    VexCompInstr a0;
    memset(&a0, 0, sizeof(a0));
    a0.op = (u8) VEX_OP_ARG;
    a0.dst = 0u;
    a0.a = rLine;
    VexComp_emit(lo, a0);
    VexCompInstr a1;
    memset(&a1, 0, sizeof(a1));
    a1.op = (u8) VEX_OP_ARG;
    a1.dst = 1u;
    a1.a = rCol;
    VexComp_emit(lo, a1);
    u16 fnId = VexComp_internName(lo, (u8) VEX_CNAME_EXTERN_FN, VexStr_fromC("vex_trace_set_loc"), 0u, 0u, 0u);
    u16 rDst = VexComp_allocReg(lo, voidTy, false);
    VexCompInstr ci;
    memset(&ci, 0, sizeof(ci));
    ci.op = (u8) VEX_OP_CALL_EXTERN;
    ci.dst = rDst;
    ci.a = fnId;
    ci.c = 2u;
    VexComp_emit(lo, ci);
}

static fn VexComp_emitTracePop(VexCompLowerer *lo)
{
    u16 voidTy = VexComp_internType(lo, VexStr_fromC("void"));
    u16 fnId = VexComp_internName(lo, (u8) VEX_CNAME_EXTERN_FN, VexStr_fromC("vex_trace_pop"), 0u, 0u, 0u);
    u16 rDst = VexComp_allocReg(lo, voidTy, false);
    VexCompInstr ci;
    memset(&ci, 0, sizeof(ci));
    ci.op = (u8) VEX_OP_CALL_EXTERN;
    ci.dst = rDst;
    ci.a = fnId;
    ci.c = 0u;
    VexComp_emit(lo, ci);
}

static u16 VexComp_emitWrapTry(VexCompLowerer *lo, u16 tryTyIdx, u16 valReg, bool isOk, u32 payloadSz)
{
    u16 boolTy = VexComp_internType(lo, VexStr_fromC("bool"));
    u16 resReg = VexComp_allocReg(lo, tryTyIdx, false);
    VexCompInstr al;
    memset(&al, 0, sizeof(al));
    al.op = (u8) VEX_OP_ALLOC_OBJ;
    al.dst = resReg;
    al.a = tryTyIdx;
    al.imm = 24;
    VexComp_emit(lo, al);
    u16 okReg = VexComp_allocReg(lo, boolTy, false);
    VexCompInstr cb;
    memset(&cb, 0, sizeof(cb));
    cb.op = (u8) VEX_OP_CONST_BOOL;
    cb.dst = okReg;
    cb.a = isOk ? 1u : 0u;
    VexComp_emit(lo, cb);
    VexCompInstr sfOk;
    memset(&sfOk, 0, sizeof(sfOk));
    sfOk.op = (u8) VEX_OP_SET_FIELD;
    sfOk.dst = resReg;
    sfOk.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_try_ok"), 0u, 0u, 0u);
    sfOk.b = okReg;
    sfOk.c = 1u;
    sfOk.d = 0u;
    sfOk.imm = 0;
    VexComp_emit(lo, sfOk);
    VexCompInstr sfVal;
    memset(&sfVal, 0, sizeof(sfVal));
    sfVal.op = (u8) VEX_OP_SET_FIELD;
    sfVal.dst = resReg;
    sfVal.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_try_val"), 0u, 0u, 0u);
    sfVal.b = valReg;
    sfVal.c = (u16) payloadSz;
    sfVal.d = 0u;
    sfVal.imm = 8;
    VexComp_emit(lo, sfVal);
    return resReg;
}

static bool VexComp_isCoexistType(VexStr ty)
{
    return VexStr_equalsC(ty, "coexist");
}

static bool VexComp_extractCoexistCase(readonly VexSwitchCase *cs, VexStr *outType, bool *outIsSlice, VexStr *outVarName)
{
    if (!cs || (*cs).isDefault) {
        return false;
    }
    if ((*cs).isTypeCase) {
        if (outType) {
            *outType = (*cs).caseTypeName;
        }
        if (outIsSlice) {
            *outIsSlice = (*cs).caseIsSlice;
        }
        if (outVarName) {
            *outVarName = (*cs).caseVarName;
        }
        return true;
    }
    if ((*cs).valueCount == 1u && (*cs).values[0] && (*(*cs).values[0]).kind == VEX_EXPR_IDENT) {
        if (outType) {
            *outType = (*(*cs).values[0]).as.lit;
        }
        if (outIsSlice) {
            *outIsSlice = false;
        }
        if (outVarName) {
            *outVarName = VexStr_fromC("");
        }
        return true;
    }
    return false;
}

static u16 VexComp_coexistHintForExpr(VexCompLowerer *lo, readonly VexExpr *e, readonly VexStr *arms, bytes armCount)
{
    if (!e || !arms || armCount == 0u) {
        return 0xFFFFu;
    }
    readonly VexExpr *inner = e;
    if ((*inner).kind == VEX_EXPR_UNARY && ((*inner).as.unary.op == VEX_TOK_MINUS || (*inner).as.unary.op == VEX_TOK_PLUS)) {
        inner = (*inner).as.unary.operand;
    }
    if (!inner) {
        return 0xFFFFu;
    }
    if ((*inner).kind == VEX_EXPR_INT) {
        for (bytes i = 0u; i < armCount; i++) {
            VexStr a = arms[i];
            if (VexStr_equalsC(a, "u8") || VexStr_equalsC(a, "u16") || VexStr_equalsC(a, "u32") ||
                VexStr_equalsC(a, "u64") || VexStr_equalsC(a, "i8") || VexStr_equalsC(a, "i16") ||
                VexStr_equalsC(a, "i32") || VexStr_equalsC(a, "i64") || VexStr_equalsC(a, "bytes")) {
                return VexComp_internType(lo, a);
            }
        }
    } else if ((*inner).kind == VEX_EXPR_FLOAT) {
        for (bytes i = 0u; i < armCount; i++) {
            VexStr a = arms[i];
            if (VexStr_equalsC(a, "f64") || VexStr_equalsC(a, "f32") ||
                VexStr_equalsC(a, "f16") || VexStr_equalsC(a, "b16")) {
                return VexComp_internType(lo, a);
            }
        }
    }
    return 0xFFFFu;
}

static fn VexComp_clearIdentAutoDrop(VexCompLowerer *lo, readonly VexExpr *e)
{
    if (!e || (*e).kind != VEX_EXPR_IDENT) {
        return;
    }
    for (bytes li = (*lo).localCount; li > 0u; li--) {
        if (VexStr_equals((*lo).locals[li - 1u].name, (*e).as.lit)) {
            (*lo).locals[li - 1u].autoDrop = false;
            return;
        }
    }
}

static u16 VexComp_emitWrapCoexist(VexCompLowerer *lo, u16 coexistTyIdx, u16 valReg, VexStr armTypeName, bool armIsSlice)
{
    u16 i64Ty = VexComp_internType(lo, VexStr_fromC("i64"));
    u16 resReg = VexComp_allocReg(lo, coexistTyIdx, false);
    VexCompInstr al;
    memset(&al, 0, sizeof(al));
    al.op = (u8) VEX_OP_ALLOC_OBJ;
    al.dst = resReg;
    al.a = coexistTyIdx;
    al.imm = 24;
    VexComp_emit(lo, al);
    u16 tagReg = VexComp_allocReg(lo, i64Ty, false);
    VexCompInstr ct;
    memset(&ct, 0, sizeof(ct));
    ct.op = (u8) VEX_OP_CONST_I64;
    ct.dst = tagReg;
    ct.imm = (i64) VexComp_coexistTypeTagEx(armTypeName, armIsSlice);
    VexComp_emit(lo, ct);
    VexCompInstr sfTag;
    memset(&sfTag, 0, sizeof(sfTag));
    sfTag.op = (u8) VEX_OP_SET_FIELD;
    sfTag.dst = resReg;
    sfTag.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_coexist_tag"), 0u, 0u, 0u);
    sfTag.b = tagReg;
    sfTag.c = 8u;
    sfTag.d = 0u;
    sfTag.imm = 0;
    VexComp_emit(lo, sfTag);
    u16 valTyIdx = valReg < (*lo).regCount ? (*lo).regTypes[valReg].typeIdx : i64Ty;
    u32 psz = VexComp_tryPayloadSize(lo, valTyIdx, armIsSlice);
    VexCompInstr sfVal;
    memset(&sfVal, 0, sizeof(sfVal));
    sfVal.op = (u8) VEX_OP_SET_FIELD;
    sfVal.dst = resReg;
    sfVal.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_coexist_val"), 0u, 0u, 0u);
    sfVal.b = valReg;
    sfVal.c = (u16) psz;
    sfVal.d = 0u;
    sfVal.imm = 8;
    VexComp_emit(lo, sfVal);
    return resReg;
}

static u16 VexComp_emitUnwrapCoexist(VexCompLowerer *lo, u16 coexistReg, u16 targetTyIdx, bool targetIsSlice)
{
    u16 outReg = targetIsSlice ? VexComp_allocRegEx(lo, targetTyIdx, targetTyIdx, 0u, true)
                               : VexComp_allocReg(lo, targetTyIdx, false);
    u32 psz = VexComp_tryPayloadSize(lo, targetTyIdx, targetIsSlice);
    VexCompInstr gf;
    memset(&gf, 0, sizeof(gf));
    gf.op = (u8) VEX_OP_GET_FIELD;
    gf.dst = outReg;
    gf.a = coexistReg;
    gf.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_coexist_val"), 0u, 0u, 0u);
    gf.c = (u16) psz;
    gf.imm = 8;
    VexComp_emit(lo, gf);
    return outReg;
}

static bool VexComp_resolveCoexistExprArms(VexCompLowerer *lo, readonly VexExpr *e,
                                           readonly VexStr **outArms, bytes *outCount)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        readonly VexCompLocal *loc = VexComp_findLocal(lo, (*e).as.lit);
        if (loc && (*loc).coexistArmCount > 0u) {
            *outArms = (*loc).coexistArms;
            *outCount = (*loc).coexistArmCount;
            return true;
        }
    }
    if ((*e).kind == VEX_EXPR_CALL && (*lo).ov) {
        readonly VexExpr *cal = (*e).as.call.callee;
        readonly VexMethod *cm = nullptr;
        if (cal && (*cal).kind == VEX_EXPR_IDENT) {
            cm = vex_overseer_find_method((*lo).file, (*cal).as.lit);
        } else if (cal && (*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                   (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
            readonly VexFile *cls = vex_overseer_find_class((*lo).ov, (*(*cal).as.member.object).as.lit);
            if (cls) {
                cm = vex_overseer_find_method(cls, (*cal).as.member.field);
            }
        }
        if (cm && VexComp_isCoexistType((*cm).returnType) && (*cm).returnGenericArgCount > 0u) {
            *outArms = (*cm).returnGenericArgs;
            *outCount = (*cm).returnGenericArgCount;
            return true;
        }
    }
    return false;
}

static u16 VexComp_emitCoexistToString(VexCompLowerer *lo, u16 coexistReg, readonly VexStr *arms, bytes armCount)
{
    u16 i64Ty = VexComp_internType(lo, VexStr_fromC("i64"));
    u16 boolTy = VexComp_internType(lo, VexStr_fromC("bool"));
    u16 strTy = VexComp_internType(lo, VexStr_fromC("string"));
    u16 resReg = VexComp_allocReg(lo, strTy, false);
    VexCompInstr emp;
    memset(&emp, 0, sizeof(emp));
    emp.op = (u8) VEX_OP_CONST_STR;
    emp.dst = resReg;
    emp.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC(""), 0u, 0u, 0u);
    VexComp_emit(lo, emp);
    u16 tagReg = VexComp_allocReg(lo, i64Ty, false);
    VexCompInstr gTag;
    memset(&gTag, 0, sizeof(gTag));
    gTag.op = (u8) VEX_OP_GET_FIELD;
    gTag.dst = tagReg;
    gTag.a = coexistReg;
    gTag.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_coexist_tag"), 0u, 0u, 0u);
    gTag.c = 8u;
    gTag.imm = 0;
    VexComp_emit(lo, gTag);
    u16 endLbl = (*lo).nextLabel;
    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
    for (bytes i = 0u; i < armCount; i++) {
        u16 armTy = i64Ty;
        bool armSl = false;
        VexComp_parseTryArg(lo, arms[i], &armTy, &armSl);
        VexStr armName = armTy < (*(*lo).unit).nameCount ? (*(*lo).unit).names[armTy].text : arms[i];
        u16 cTag = VexComp_allocReg(lo, i64Ty, false);
        VexCompInstr tc;
        memset(&tc, 0, sizeof(tc));
        tc.op = (u8) VEX_OP_CONST_I64;
        tc.dst = cTag;
        tc.imm = (i64) VexComp_coexistTypeTagEx(armName, armSl);
        VexComp_emit(lo, tc);
        u16 eq = VexComp_allocReg(lo, boolTy, false);
        VexCompInstr ce;
        memset(&ce, 0, sizeof(ce));
        ce.op = (u8) VEX_OP_CMP_EQ;
        ce.dst = eq;
        ce.a = tagReg;
        ce.b = cTag;
        VexComp_emit(lo, ce);
        u16 nextLbl = (*lo).nextLabel;
        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
        VexCompInstr br;
        memset(&br, 0, sizeof(br));
        br.op = (u8) VEX_OP_BR_IF_FALSE;
        br.dst = nextLbl;
        br.a = eq;
        VexComp_emit(lo, br);
        u16 valReg = VexComp_emitUnwrapCoexist(lo, coexistReg, armTy, armSl);
        if (!armSl && VexStr_equalsC(armName, "string")) {
            VexCompInstr mv;
            memset(&mv, 0, sizeof(mv));
            mv.op = (u8) VEX_OP_MOV;
            mv.dst = resReg;
            mv.a = valReg;
            VexComp_emit(lo, mv);
        } else {
            readonly VexFile *aCls = (!armSl && (*lo).ov) ? vex_overseer_find_class((*lo).ov, armName) : nullptr;
            readonly VexMethod *toStrM = aCls ? vex_overseer_find_method(aCls, VexStr_fromC("toString")) : nullptr;
            VexCompInstr a0;
            memset(&a0, 0, sizeof(a0));
            a0.op = (u8) VEX_OP_ARG;
            a0.dst = 0u;
            a0.a = valReg;
            VexComp_emit(lo, a0);
            u16 tmpStr = VexComp_allocReg(lo, strTy, false);
            VexCompInstr fc;
            memset(&fc, 0, sizeof(fc));
            if (aCls && toStrM && !(*toStrM).isIntrinsic && (*toStrM).bodyCount > 0u) {
                VexStr symPrefix = (*aCls).vexcSymbolPrefix.len > 0u ? (*aCls).vexcSymbolPrefix : (*aCls).className;
                fc.op = (u8) VEX_OP_CALL_CLASS;
                fc.dst = tmpStr;
                fc.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, symPrefix, 0u, 0u, 0u);
                fc.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("toString"), 0u, 0u, 0u);
                fc.d = 1u;
            } else {
                fc.op = (u8) VEX_OP_CALL_BUILTIN;
                fc.dst = tmpStr;
                fc.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("String"), 0u, 0u, 0u);
                fc.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("parse"), 0u, 0u, 0u);
                fc.d = 1u;
            }
            VexComp_emit(lo, fc);
            VexCompInstr mv;
            memset(&mv, 0, sizeof(mv));
            mv.op = (u8) VEX_OP_MOV;
            mv.dst = resReg;
            mv.a = tmpStr;
            VexComp_emit(lo, mv);
        }
        VexCompInstr je;
        memset(&je, 0, sizeof(je));
        je.op = (u8) VEX_OP_JMP;
        je.dst = endLbl;
        VexComp_emit(lo, je);
        VexCompInstr nl;
        memset(&nl, 0, sizeof(nl));
        nl.op = (u8) VEX_OP_LABEL;
        nl.dst = nextLbl;
        VexComp_emit(lo, nl);
    }
    VexCompInstr el;
    memset(&el, 0, sizeof(el));
    el.op = (u8) VEX_OP_LABEL;
    el.dst = endLbl;
    VexComp_emit(lo, el);
    return resReg;
}

static fn VexComp_resolveTryExprOkType(VexCompLowerer *lo, readonly VexExpr *e, u16 hintTypeIdx,
                                       u16 *outOkTy, bool *outOkIsSlice)
{
    u16 okTy = (hintTypeIdx != 0xFFFFu) ? hintTypeIdx : VexComp_internType(lo, VexStr_fromC("i64"));
    bool okSl = false;
    if (e && (*e).kind == VEX_EXPR_IDENT) {
        readonly VexCompLocal *loc = VexComp_findLocal(lo, (*e).as.lit);
        if (loc && (*loc).elemTypeIdx != 0u) {
            okTy = (*loc).elemTypeIdx;
            okSl = (*loc).tryOkIsSlice;
        }
    } else if (e && (*e).kind == VEX_EXPR_CALL && (*e).as.call.callee) {
        readonly VexExpr *cal = (*e).as.call.callee;
        readonly VexMethod *foundM = nullptr;
        if ((*cal).kind == VEX_EXPR_IDENT && (*lo).file) {
            for (bytes m = 0u; m < (*(*lo).file).methodCount; m++) {
                if (VexStr_equals((*(*lo).file).methods[m].name, (*cal).as.lit)) {
                    foundM = &(*(*lo).file).methods[m];
                    break;
                }
            }
        } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object && (*lo).ov) {
            VexStr clsN = VexStr_fromParts(nullptr, 0u);
            if ((*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
                readonly VexCompLocal *oloc = VexComp_findLocal(lo, (*(*cal).as.member.object).as.lit);
                if (oloc && (*oloc).typeIdx < (*(*lo).unit).nameCount) {
                    clsN = (*(*lo).unit).names[(*oloc).typeIdx].text;
                } else {
                    clsN = (*(*cal).as.member.object).as.lit;
                }
            } else if ((*(*cal).as.member.object).kind == VEX_EXPR_SELF && (*lo).file) {
                clsN = (*(*lo).file).className;
            }
            if (clsN.len > 0u) {
                readonly VexFile *cf = vex_overseer_find_class((*lo).ov, clsN);
                if (cf) {
                    for (bytes m = 0u; m < (*cf).methodCount; m++) {
                        if (VexStr_equals((*cf).methods[m].name, (*cal).as.member.field)) {
                            foundM = &(*cf).methods[m];
                            break;
                        }
                    }
                }
            }
        }
        if (foundM && VexComp_isTryType((*foundM).returnType) && (*foundM).returnGenericArgCount >= 1u) {
            VexComp_parseTryArg(lo, (*foundM).returnGenericArgs[0], &okTy, &okSl);
        }
    }
    if (outOkTy) {
        *outOkTy = okTy;
    }
    if (outOkIsSlice) {
        *outOkIsSlice = okSl;
    }
}

static fn VexComp_emitAutoDropsDownTo(VexCompLowerer *lo, bytes targetDepth, bool consumeFlag);

static bool VexComp_findModVarIdx(readonly VexFile *f, VexStr name, u16 *outIdx)
{
    if (!f) {
        return false;
    }
    for (bytes i = 0u; i < (*f).modVarCount; i++) {
        if (VexStr_equals((*f).modVars[i].name, name)) {
            if (outIdx) {
                *outIdx = (u16) i;
            }
            return true;
        }
    }
    return false;
}

static bool VexComp_findEnumVariant(readonly VexOverseer *ov, readonly VexFile *cur,
                                    VexStr enumName, VexStr varName, i64 *outVal)
{
    if (cur) {
        for (bytes e = 0u; e < (*cur).enumCount; e++) {
            if (VexStr_equals((*cur).enums[e].name, enumName)) {
                for (bytes v = 0u; v < (*cur).enums[e].variantCount; v++) {
                    if (VexStr_equals((*cur).enums[e].variants[v], varName)) {
                        if (outVal) {
                            *outVal = (*cur).enums[e].hasVariantValue && (*cur).enums[e].hasVariantValue[v]
                                          ? (*cur).enums[e].variantValues[v]
                                          : (i64) v;
                        }
                        return true;
                    }
                }
            }
        }
    }
    if (ov) {
        readonly VexFile *ec = vex_overseer_find_class(ov, enumName);
        if (ec && ec != cur) {
            return VexComp_findEnumVariant(nullptr, ec, enumName, varName, outVal);
        }
    }
    return false;
}

static readonly VexEnumDecl * VexComp_findEnumDecl(readonly VexOverseer *ov, readonly VexFile *cur,
                                               VexStr enumName)
{
    if (cur) {
        for (bytes e = 0u; e < (*cur).enumCount; e++) {
            if (VexStr_equals((*cur).enums[e].name, enumName)) {
                return &(*cur).enums[e];
            }
        }
    }
    if (ov) {
        readonly VexFile *ec = vex_overseer_find_class(ov, enumName);
        if (ec && ec != cur) {
            for (bytes e = 0u; e < (*ec).enumCount; e++) {
                if (VexStr_equals((*ec).enums[e].name, enumName)) {
                    return &(*ec).enums[e];
                }
            }
        }
        for (bytes fi = 0u; fi < (*ov).fileCount; fi++) {
            readonly VexFile *of = &(*ov).files[fi];
            for (bytes e = 0u; e < (*of).enumCount; e++) {
                if (VexStr_equals((*of).enums[e].name, enumName)) {
                    return &(*of).enums[e];
                }
            }
        }
    }
    return nullptr;
}

static bytes VexComp_alignUpBytes(bytes off, bytes align)
{
    if (align <= 1u) {
        return off;
    }
    bytes rem = off % align;
    return rem == 0u ? off : off + (align - rem);
}

static bool VexComp_isScalarClassField(readonly VexOverseer *ov, readonly VexField *fld)
{
    if (!ov || !fld || (*fld).isSlice || (*fld).isFnField || (*fld).typeName.len == 0u) {
        return false;
    }
    readonly VexFile *cls = vex_overseer_find_class(ov, (*fld).typeName);
    return cls != nullptr && (*cls).isScalar && !(*cls).isPrimitive && vex_overseer_has_struct(ov, cls);
}

static bool VexComp_classNeedsVmLayoutFixup(readonly VexOverseer *ov, readonly VexFile *f, u32 depth)
{
    if (!ov || !f || depth >= 16u) {
        return false;
    }
    if ((*f).parentName.len > 0u) {
        readonly VexFile *parent = vex_overseer_find_class(ov, (*f).parentName);
        if (parent && vex_overseer_has_struct(ov, parent) &&
            VexComp_classNeedsVmLayoutFixup(ov, parent, depth + 1u)) {
            return true;
        }
    }
    for (bytes i = 0u; i < (*f).fieldCount; i++) {
        if (VexComp_isScalarClassField(ov, &(*f).fields[i])) {
            return true;
        }
    }
    return false;
}

static bool VexComp_computeVmClassLayout(readonly VexOverseer *ov, readonly VexFile *f,
                                         VexCompilerArena *arena,
                                         SubstrateFieldLayout **outFields, bytes *outFieldCount,
                                         bytes *outSizeBytes, bytes *outAlignBytes,
                                         bytes *outPaddingBytes)
{
    if (!VexComp_classNeedsVmLayoutFixup(ov, f, 0u)) {
        return Substrate_computeClassLayout(ov, f, arena, outFields, outFieldCount,
                                            outSizeBytes, outAlignBytes, outPaddingBytes);
    }
    SubstrateFieldLayout *fl = nullptr;
    bytes flCount = 0u;
    bytes sz = 0u;
    bytes al = 0u;
    bytes pad = 0u;
    if (!Substrate_computeClassLayout(ov, f, arena, &fl, &flCount, &sz, &al, &pad)) {
        return false;
    }
    bytes off = 0u;
    bytes rawFields = 0u;
    bytes maxA = 1u;
    bytes startIdx = 0u;
    if ((*f).parentName.len > 0u) {
        readonly VexFile *parent = vex_overseer_find_class(ov, (*f).parentName);
        if (parent && vex_overseer_has_struct(ov, parent) && fl && flCount > 0u &&
            VexStr_equals(fl[0].name, (*parent).className)) {
            bytes pSz = 0u;
            bytes pAl = 1u;
            bytes pPad = 0u;
            if (VexComp_computeVmClassLayout(ov, parent, arena, nullptr, nullptr, &pSz, &pAl, &pPad)) {
                fl[0].offsetBytes = 0u;
                fl[0].sizeBytes = pSz;
                fl[0].alignBytes = pAl;
                off = pSz;
                if (pAl > maxA) {
                    maxA = pAl;
                }
                rawFields = pSz > pPad ? (pSz - pPad) : 0u;
            }
            startIdx = 1u;
        }
    }
    for (bytes i = startIdx; i < flCount; i++) {
        bytes fi = i - startIdx;
        bytes fSz = fl[i].sizeBytes;
        bytes fAl = fl[i].alignBytes > 0u ? fl[i].alignBytes : 1u;
        u32 arrLen = fl[i].arrayLen > 0u ? fl[i].arrayLen : 1u;
        if (fi < (*f).fieldCount && VexComp_isScalarClassField(ov, &(*f).fields[fi])) {
            fSz = 16u * (bytes) arrLen;
            fAl = 8u;
        }
        off = VexComp_alignUpBytes(off, fAl);
        fl[i].offsetBytes = off;
        fl[i].sizeBytes = fSz;
        fl[i].alignBytes = fAl;
        off = off + fSz;
        rawFields = rawFields + fSz;
        if (fAl > maxA) {
            maxA = fAl;
        }
    }
    bytes totalSz = VexComp_alignUpBytes(off, maxA);
    if (outFields) { *outFields = fl; }
    if (outFieldCount) { *outFieldCount = flCount; }
    if (outSizeBytes) { *outSizeBytes = totalSz; }
    if (outAlignBytes) { *outAlignBytes = maxA; }
    if (outPaddingBytes) { *outPaddingBytes = totalSz > rawFields ? (totalSz - rawFields) : 0u; }
    return true;
}

static bool VexComp_findFieldInfo(VexCompLowerer *lo, VexStr clsName, VexStr fieldName,
                                  u32 *outOffset, u32 *outSize, bool *outIsHandle)
{
    if (outOffset) { *outOffset = 0u; }
    if (outSize) { *outSize = 8u; }
    if (outIsHandle) { *outIsHandle = false; }
    if (clsName.len == 0u || !(*lo).ov) {
        return false;
    }
    readonly VexFile *cls = vex_overseer_find_class((*lo).ov, clsName);
    if (!cls) {
        return false;
    }
    readonly VexField *declFld = nullptr;
    readonly VexFile *declOwner = nullptr;
    readonly VexFile *walk = cls;
    for (u32 hop = 0u; walk && hop < 16u && !declFld; hop++) {
        for (bytes i = 0u; i < (*walk).fieldCount; i++) {
            if (VexStr_equals((*walk).fields[i].name, fieldName)) {
                declFld = &(*walk).fields[i];
                declOwner = walk;
                break;
            }
        }
        if (!declFld && (*walk).parentName.len > 0u) {
            walk = vex_overseer_find_class((*lo).ov, (*walk).parentName);
        } else {
            walk = nullptr;
        }
    }
    SubstrateFieldLayout *fl = nullptr;
    bytes flCount = 0u;
    bytes sz = 0u;
    bytes al = 0u;
    bytes pad = 0u;
    readonly VexFile *layoutCls = declOwner ? declOwner : cls;
    if (VexComp_computeVmClassLayout((*lo).ov, layoutCls, (*lo).arena, &fl, &flCount, &sz, &al, &pad)) {
        for (bytes i = 0u; i < flCount; i++) {
            if (VexStr_equals(fl[i].name, fieldName)) {
                if (outOffset) { *outOffset = (u32) fl[i].offsetBytes; }
                if (outSize) { *outSize = (u32) fl[i].sizeBytes; }
                if (outIsHandle && declFld) {
                    *outIsHandle = VexComp_isHandleType((*lo).ov, (*declFld).typeName);
                }
                return true;
            }
        }
    }
    if (declFld) {
        if (outSize) { *outSize = VexComp_typeByteSize((*lo).ov, (*declFld).typeName); }
        if (outIsHandle) { *outIsHandle = VexComp_isHandleType((*lo).ov, (*declFld).typeName); }
        return true;
    }
    return false;
}

static i64 VexComp_parseIntLit(VexStr lit)
{
    char buf[128];
    bytes p = 0u;
    for (bytes i = 0u; i < lit.len && p + 1u < sizeof(buf); i++) {
        char c = lit.data[i];
        if (c != '_') {
            buf[p] = c;
            p = p + 1u;
        }
    }
    buf[p] = '\0';
    if (p > 2u && buf[0] == '0' && (buf[1] == 'b' || buf[1] == 'B')) {
        u64 acc = 0ULL;
        for (bytes i = 2u; i < p; i++) {
            acc = (acc << 1u) | (buf[i] == '1' ? 1ULL : 0ULL);
        }
        return (i64) acc;
    }
    if (buf[0] == '-') {
        return (i64) strtoll(buf, nullptr, 0);
    }
    return (i64) strtoull(buf, nullptr, 0);
}

static i64 VexComp_parseCharLit(VexStr raw)
{
    if (raw.len >= 3u && raw.data[0] == '\'') {
        if (raw.data[1] == '\\' && raw.len >= 4u) {
            char esc = raw.data[2];
            if (esc == 'n') { return '\n'; }
            if (esc == 't') { return '\t'; }
            if (esc == 'r') { return '\r'; }
            if (esc == '0') { return '\0'; }
            if (esc == '\\') { return '\\'; }
            if (esc == '\'') { return '\''; }
            return (i64) (u8) esc;
        }
        return (i64) (u8) raw.data[1];
    }
    if (raw.len > 0u) {
        return (i64) (u8) raw.data[0];
    }
    return 0;
}

static u64 VexComp_parseFloatBits(VexStr lit)
{
    char buf[128];
    bytes p = 0u;
    for (bytes i = 0u; i < lit.len && p + 1u < sizeof(buf); i++) {
        char c = lit.data[i];
        if (c != '_' && c != 'f' && c != 'F' && c != 'd' && c != 'D') {
            buf[p] = c;
            p = p + 1u;
        }
    }
    buf[p] = '\0';
    f64 val = strtod(buf, nullptr);
    u64 bits = 0u;
    memcpy(&bits, &val, sizeof(bits));
    return bits;
}

static VexStr VexComp_stripQuotes(VexStr raw)
{
    if (raw.len >= 2u && raw.data[0] == '"' && raw.data[raw.len - 1u] == '"') {
        VexStr out;
        out.data = raw.data + 1;
        out.len = raw.len - 2u;
        return out;
    }
    return raw;
}

static u8 VexComp_hexNibble(u8 c, bool *ok)
{
    if (c >= '0' && c <= '9') {
        *ok = true;
        return (u8) (c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        *ok = true;
        return (u8) (c - 'a' + 10);
    }
    if (c >= 'A' && c <= 'F') {
        *ok = true;
        return (u8) (c - 'A' + 10);
    }
    *ok = false;
    return 0u;
}

static VexStr VexComp_unescapeString(VexCompilerArena *arena, VexStr raw)
{
    VexStr inner = VexComp_stripQuotes(raw);
    bool hasEsc = false;
    for (bytes i = 0u; i < inner.len; i++) {
        if (inner.data[i] == '\\') {
            hasEsc = true;
            break;
        }
    }
    if (!hasEsc || !arena) {
        return inner;
    }
    u8 *buf = (u8 *) VexCompilerArena_alloc(arena, inner.len + 1u);
    if (!buf) {
        return inner;
    }
    bytes outLen = 0u;
    for (bytes i = 0u; i < inner.len; i++) {
        if (inner.data[i] == '\\' && i + 1u < inner.len) {
            i = i + 1u;
            u8 esc = (u8) inner.data[i];
            if (esc == 'n') {
                buf[outLen] = '\n';
            } else if (esc == 'r') {
                buf[outLen] = '\r';
            } else if (esc == 't') {
                buf[outLen] = '\t';
            } else if (esc == '0') {
                buf[outLen] = '\0';
            } else if (esc == '\\') {
                buf[outLen] = '\\';
            } else if (esc == '"') {
                buf[outLen] = '"';
            } else if (esc == '\'') {
                buf[outLen] = '\'';
            } else if (esc == 'x' && i + 2u < inner.len) {
                bool ok1 = false;
                bool ok2 = false;
                u8 hi = VexComp_hexNibble((u8) inner.data[i + 1u], &ok1);
                u8 lo = VexComp_hexNibble((u8) inner.data[i + 2u], &ok2);
                if (ok1 && ok2) {
                    buf[outLen] = (u8) ((hi << 4u) | lo);
                    i = i + 2u;
                } else {
                    buf[outLen] = esc;
                }
            } else {
                buf[outLen] = esc;
            }
            outLen = outLen + 1u;
        } else {
            buf[outLen] = (u8) inner.data[i];
            outLen = outLen + 1u;
        }
    }
    buf[outLen] = '\0';
    VexStr out;
    out.data = (readonly char *) buf;
    out.len = outLen;
    return out;
}

static i64 VexComp_evalConstInit(readonly VexExpr *e)
{
    if (!e) {
        return 0;
    }
    if ((*e).kind == VEX_EXPR_INT) {
        return VexComp_parseIntLit((*e).as.lit);
    }
    if ((*e).kind == VEX_EXPR_BOOL) {
        return (*e).as.boolVal ? 1 : 0;
    }
    if ((*e).kind == VEX_EXPR_CHAR) {
        return VexComp_parseCharLit((*e).as.lit);
    }
    if ((*e).kind == VEX_EXPR_UNARY && (*e).as.unary.op == VEX_TOK_MINUS && (*e).as.unary.operand) {
        return -VexComp_evalConstInit((*e).as.unary.operand);
    }
    return 0;
}

static u16 VexComp_appendShader(VexCompLowerer *lo, readonly VexFile *refCls, readonly VexMethod *refMeth, VexGpuStage stage)
{
    VexCompUnit *u = (*lo).unit;
    if ((*u).shaderCount == (*lo).shaderCap) {
        u32 next = (*lo).shaderCap > 0u ? (*lo).shaderCap * 2u : 4u;
        (*u).shaders = (VexCompShader *) VexCompilerArena_grow(
            (*lo).arena, (*u).shaders,
            (bytes) (*lo).shaderCap * sizeof(VexCompShader),
            (bytes) next * sizeof(VexCompShader));
        (*lo).shaderCap = next;
    }
    u16 idx = (u16) (*u).shaderCount;
    VexCompShader sh;
    memset(&sh, 0, sizeof(VexCompShader));

    bytes symLen = (*refCls).className.len + 1u + (*refMeth).name.len;
    char *symBuf = (char *) VexCompilerArena_alloc((*lo).arena, symLen + 1u);
    memcpy(symBuf, (*refCls).className.data, (*refCls).className.len);
    symBuf[(*refCls).className.len] = '_';
    memcpy(symBuf + (*refCls).className.len + 1u, (*refMeth).name.data, (*refMeth).name.len);
    symBuf[symLen] = '\0';
    VexStr symStr;
    symStr.data = symBuf;
    symStr.len = symLen;

    sh.symNameIdx = VexComp_internName(lo, (u8) VEX_CNAME_STR, symStr, 0u, 0u, 0u);
    sh.mslEntryIdx = sh.symNameIdx;
    sh.vkEntryIdx = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("main"), 0u, 0u, 0u);
    sh.localX = (*refMeth).discreteLocalX > 0u ? (*refMeth).discreteLocalX : 64u;
    sh.localY = (*refMeth).discreteLocalY > 0u ? (*refMeth).discreteLocalY : 1u;
    sh.localZ = (*refMeth).discreteLocalZ > 0u ? (*refMeth).discreteLocalZ : 1u;

    u8 slices = 0u;
    u8 uniforms = 0u;
    u16 uniBytes = 0u;
    for (bytes p = 0u; p < (*refMeth).paramCount; p++) {
        readonly VexParam *prm = &(*refMeth).params[p];
        if ((*prm).isSlice) {
            slices = (u8) (slices + 1u);
        } else if (!VexStr_equalsC((*prm).name, "gid") &&
                   !VexStr_equalsC((*prm).name, "vid") &&
                   !VexStr_equalsC((*prm).name, "iid") &&
                   !VexStr_equalsC((*prm).name, "fragPos") &&
                   !VexStr_equalsC((*prm).name, "_vex_pos")) {
            uniforms = 1u;
            uniBytes = (u16) (uniBytes + VexComp_typeByteSize((*lo).ov, (*prm).typeName));
        }
    }
    sh.sliceBufCount = slices;
    sh.hasUniforms = uniforms;
    sh.uniformSizeBytes = uniBytes;

    (discard) vex_emit_gpu_stage_shader_source((*lo).ov, refCls, refMeth, VEX_GPU_METAL, stage, (*lo).arena, &sh.mslSrc);
    (discard) vex_emit_gpu_stage_shader_source((*lo).ov, refCls, refMeth, VEX_GPU_GLSL, stage, (*lo).arena, &sh.glslSrc);

    if (g_vexCompAllowGpuShellOut && sh.glslSrc.len > 0u && sh.glslSrc.data) {
        static i32 s_hasGlslang = -1;
        if (s_hasGlslang < 0) {
            s_hasGlslang = (system("command -v glslangValidator >/dev/null 2>&1") == 0) ? 1 : 0;
        }
        if (s_hasGlslang == 1) {
            string stageExt = stage == VEX_GPU_STAGE_VERTEX ? "vert" : (stage == VEX_GPU_STAGE_FRAGMENT ? "frag" : "comp");
            char compPath[128];
            char spvPath[128];
            snprintf(compPath, sizeof(compPath), "/tmp/vex_comp_%u_%u.%s", (u32) getpid(), (u32) idx, stageExt);
            snprintf(spvPath, sizeof(spvPath), "/tmp/vex_comp_%u_%u.spv", (u32) getpid(), (u32) idx);
            FILE *cf = fopen(compPath, "wb");
            if (cf) {
                (discard) fwrite(sh.glslSrc.data, 1u, sh.glslSrc.len, cf);
                fclose(cf);
                char cmd[384];
                snprintf(cmd, sizeof(cmd), "glslangValidator -V \"%s\" -o \"%s\" >/dev/null 2>&1", compPath, spvPath);
                if (system(cmd) == 0) {
                    FILE *sf = fopen(spvPath, "rb");
                    if (sf) {
                        fseek(sf, 0, SEEK_END);
                        long sz = ftell(sf);
                        fseek(sf, 0, SEEK_SET);
                        if (sz > 0 && sz < (16L * 1024L * 1024L)) {
                            u8 *buf = (u8 *) VexCompilerArena_alloc((*lo).arena, (bytes) sz);
                            if (fread(buf, 1u, (bytes) sz, sf) == (bytes) sz) {
                                sh.spvBytes = buf;
                                sh.spvByteLen = (u32) sz;
                            }
                        }
                        fclose(sf);
                    }
                }
                unlink(compPath);
                unlink(spvPath);
            }
        }
    }

    (*u).shaders[idx] = sh;
    (*u).shaderCount = (*u).shaderCount + 1u;
    return idx;
}

static bool VexComp_isBuiltinClass(VexStr name)
{
    return VexStr_equalsC(name, "Console") || VexStr_equalsC(name, "System") ||
           VexStr_equalsC(name, "Math") || VexStr_equalsC(name, "String") ||
           VexStr_equalsC(name, "Array") || VexStr_equalsC(name, "Object") ||
           VexStr_equalsC(name, "Class") || VexStr_equalsC(name, "Field") ||
           VexStr_equalsC(name, "Type") || VexStr_equalsC(name, "UTF8") ||
           VexStr_equalsC(name, "Bool") || VexStr_equalsC(name, "ObjC") ||
           VexStr_equalsC(name, "Window") ||
           VexStr_equalsC(name, "Number") || VexStr_equalsC(name, "Struct") ||
           VexStr_equalsC(name, "Compiler") || VexStr_equalsC(name, "Function") ||
           VexStr_equalsC(name, "Relational") || VexStr_equalsC(name, "RawAbi") ||
           VexStr_equalsC(name, "Discrete");
}


static bool VexComp_findSynthMethod(readonly VexCompLowerer *lo, readonly VexExpr *e, u32 *outIdx)
{
    if (!lo || !e) {
        return false;
    }
    for (u32 i = 0u; i < (*lo).synthCount; i++) {
        if ((*lo).synthExprs[i] == e) {
            if (outIdx) {
                *outIdx = (*lo).synthMethIdx[i];
            }
            return true;
        }
    }
    return false;
}

static fn VexComp_addSynthExpr(VexCompLowerer *lo, readonly VexExpr *e, u32 baseMethodIdx)
{
    if (!lo || !e) {
        return;
    }
    for (u32 i = 0u; i < (*lo).synthCount; i++) {
        if ((*lo).synthExprs[i] == e) {
            return;
        }
    }
    if ((*lo).synthCount == (*lo).synthCap) {
        u32 nextCap = (*lo).synthCap > 0u ? (*lo).synthCap * 2u : 8u;
        (*lo).synthExprs = (readonly VexExpr **) VexCompilerArena_grow(
            (*lo).arena, (*lo).synthExprs,
            (bytes) (*lo).synthCap * sizeof(readonly VexExpr *),
            (bytes) nextCap * sizeof(readonly VexExpr *));
        (*lo).synthMethIdx = (u32 *) VexCompilerArena_grow(
            (*lo).arena, (*lo).synthMethIdx,
            (bytes) (*lo).synthCap * sizeof(u32),
            (bytes) nextCap * sizeof(u32));
        (*lo).synthCap = nextCap;
    }
    u32 idx = (*lo).synthCount;
    (*lo).synthExprs[idx] = e;
    (*lo).synthMethIdx[idx] = baseMethodIdx + idx;
    (*lo).synthCount = idx + 1u;
}

static fn VexComp_collectLambdasStmt(VexCompLowerer *lo, readonly VexStmt *s, u32 baseMethodIdx);

static fn VexComp_collectLambdasExpr(VexCompLowerer *lo, readonly VexExpr *e, u32 baseMethodIdx)
{
    if (!lo || !e) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_EMPTY_BLOCK:
            VexComp_addSynthExpr(lo, e, baseMethodIdx);
            break;
        case VEX_EXPR_LAMBDA:
            VexComp_addSynthExpr(lo, e, baseMethodIdx);
            for (bytes i = 0u; i < (*e).as.lambda.bodyCount; i++) {
                VexComp_collectLambdasStmt(lo, (*e).as.lambda.body[i], baseMethodIdx);
            }
            break;
        case VEX_EXPR_MEMBER:
            VexComp_collectLambdasExpr(lo, (*e).as.member.object, baseMethodIdx);
            break;
        case VEX_EXPR_INDEX:
            VexComp_collectLambdasExpr(lo, (*e).as.index.object, baseMethodIdx);
            VexComp_collectLambdasExpr(lo, (*e).as.index.index, baseMethodIdx);
            break;
        case VEX_EXPR_SLICE:
            VexComp_collectLambdasExpr(lo, (*e).as.slice.object, baseMethodIdx);
            VexComp_collectLambdasExpr(lo, (*e).as.slice.start, baseMethodIdx);
            VexComp_collectLambdasExpr(lo, (*e).as.slice.end, baseMethodIdx);
            VexComp_collectLambdasExpr(lo, (*e).as.slice.step, baseMethodIdx);
            break;
        case VEX_EXPR_CALL:
            VexComp_collectLambdasExpr(lo, (*e).as.call.callee, baseMethodIdx);
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                VexComp_collectLambdasExpr(lo, (*e).as.call.args[i], baseMethodIdx);
            }
            break;
        case VEX_EXPR_CAST:
            VexComp_collectLambdasExpr(lo, (*e).as.cast.operand, baseMethodIdx);
            break;
        case VEX_EXPR_UNARY:
            VexComp_collectLambdasExpr(lo, (*e).as.unary.operand, baseMethodIdx);
            break;
        case VEX_EXPR_POSTFIX:
            VexComp_collectLambdasExpr(lo, (*e).as.postfix.operand, baseMethodIdx);
            break;
        case VEX_EXPR_BINARY:
            VexComp_collectLambdasExpr(lo, (*e).as.binary.left, baseMethodIdx);
            VexComp_collectLambdasExpr(lo, (*e).as.binary.right, baseMethodIdx);
            break;
        case VEX_EXPR_TERNARY:
            VexComp_collectLambdasExpr(lo, (*e).as.ternary.cond, baseMethodIdx);
            VexComp_collectLambdasExpr(lo, (*e).as.ternary.thenExpr, baseMethodIdx);
            VexComp_collectLambdasExpr(lo, (*e).as.ternary.elseExpr, baseMethodIdx);
            break;
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                VexComp_collectLambdasExpr(lo, (*e).as.viewLit.items[i], baseMethodIdx);
            }
            break;
        default:
            break;
    }
}

static fn VexComp_collectLambdasStmt(VexCompLowerer *lo, readonly VexStmt *s, u32 baseMethodIdx)
{
    if (!lo || !s) {
        return;
    }
    switch ((*s).kind) {
        case VEX_STMT_VAR_DECL:
            VexComp_collectLambdasExpr(lo, (*s).as.varDecl.init, baseMethodIdx);
            break;
        case VEX_STMT_ASSIGN:
            VexComp_collectLambdasExpr(lo, (*s).as.assign.target, baseMethodIdx);
            VexComp_collectLambdasExpr(lo, (*s).as.assign.value, baseMethodIdx);
            break;
        case VEX_STMT_RETURN:
            VexComp_collectLambdasExpr(lo, (*s).as.ret.value, baseMethodIdx);
            break;
        case VEX_STMT_IF:
            VexComp_collectLambdasExpr(lo, (*s).as.ifStmt.cond, baseMethodIdx);
            for (bytes i = 0u; i < (*s).as.ifStmt.thenCount; i++) {
                VexComp_collectLambdasStmt(lo, (*s).as.ifStmt.thenStmts[i], baseMethodIdx);
            }
            for (bytes i = 0u; i < (*s).as.ifStmt.elseCount; i++) {
                VexComp_collectLambdasStmt(lo, (*s).as.ifStmt.elseStmts[i], baseMethodIdx);
            }
            break;
        case VEX_STMT_WHILE:
            VexComp_collectLambdasExpr(lo, (*s).as.whileStmt.cond, baseMethodIdx);
            for (bytes i = 0u; i < (*s).as.whileStmt.bodyCount; i++) {
                VexComp_collectLambdasStmt(lo, (*s).as.whileStmt.body[i], baseMethodIdx);
            }
            break;
        case VEX_STMT_FOR_C:
            for (bytes i = 0u; i < (*s).as.forC.initCount; i++) {
                VexComp_collectLambdasExpr(lo, (*s).as.forC.inits[i].init, baseMethodIdx);
            }
            VexComp_collectLambdasExpr(lo, (*s).as.forC.cond, baseMethodIdx);
            VexComp_collectLambdasExpr(lo, (*s).as.forC.step, baseMethodIdx);
            VexComp_collectLambdasStmt(lo, (*s).as.forC.stepStmt, baseMethodIdx);
            for (bytes i = 0u; i < (*s).as.forC.bodyCount; i++) {
                VexComp_collectLambdasStmt(lo, (*s).as.forC.body[i], baseMethodIdx);
            }
            break;
        case VEX_STMT_FOR_IN:
            VexComp_collectLambdasExpr(lo, (*s).as.forIn.iterable, baseMethodIdx);
            for (bytes i = 0u; i < (*s).as.forIn.bodyCount; i++) {
                VexComp_collectLambdasStmt(lo, (*s).as.forIn.body[i], baseMethodIdx);
            }
            break;
        case VEX_STMT_SWITCH:
            VexComp_collectLambdasExpr(lo, (*s).as.switchStmt.expr, baseMethodIdx);
            for (bytes i = 0u; i < (*s).as.switchStmt.caseCount; i++) {
                for (bytes j = 0u; j < (*s).as.switchStmt.cases[i].valueCount; j++) {
                    VexComp_collectLambdasExpr(lo, (*s).as.switchStmt.cases[i].values[j], baseMethodIdx);
                }
                if ((*s).as.switchStmt.cases[i].guard) {
                    VexComp_collectLambdasExpr(lo, (*s).as.switchStmt.cases[i].guard, baseMethodIdx);
                }
                for (bytes j = 0u; j < (*s).as.switchStmt.cases[i].bodyCount; j++) {
                    VexComp_collectLambdasStmt(lo, (*s).as.switchStmt.cases[i].body[j], baseMethodIdx);
                }
            }
            break;
        case VEX_STMT_DECONSTRUCT:
            VexComp_collectLambdasExpr(lo, (*s).as.decon.target, baseMethodIdx);
            if ((*s).as.decon.replacement) {
                VexComp_collectLambdasExpr(lo, (*s).as.decon.replacement, baseMethodIdx);
            }
            break;
        case VEX_STMT_EXPR:
            VexComp_collectLambdasExpr(lo, (*s).as.exprStmt.expr, baseMethodIdx);
            break;
        case VEX_STMT_BLOCK:
            for (bytes i = 0u; i < (*s).as.block.count; i++) {
                VexComp_collectLambdasStmt(lo, (*s).as.block.stmts[i], baseMethodIdx);
            }
            break;
        default:
            break;
    }
}

static u16 VexComp_lowerExprBody(VexCompLowerer *lo, readonly VexExpr *e, u16 hintTypeIdx);

static u16 VexComp_lowerExpr(VexCompLowerer *lo, readonly VexExpr *e, u16 hintTypeIdx);

static bool VexComp_isSoaEligible(readonly VexOverseer *ov, VexStr clsName)
{
    if (!ov || clsName.len == 0u) {
        return false;
    }
    readonly VexFile *cls = vex_overseer_find_class(ov, clsName);
    if (!cls || (*cls).isAbstract || (*cls).isPrimitive || (*cls).isScalar || (*cls).parentName.len > 0u) {
        return false;
    }
    if ((*cls).fieldCount == 0u) {
        return false;
    }
    for (bytes i = 0u; i < (*ov).fileCount; i++) {
        if ((*ov).files[i].parentName.len > 0u && VexStr_equals((*ov).files[i].parentName, clsName)) {
            return false;
        }
    }
    return true;
}

static readonly VexField *VexComp_findClassFieldDecl(readonly VexOverseer *ov, readonly VexFile *cls, VexStr fname)
{
    readonly VexFile *cur = cls;
    for (u32 d = 0u; d < 16u && cur; d++) {
        for (bytes fi = 0u; fi < (*cur).fieldCount; fi++) {
            if (VexStr_equals((*cur).fields[fi].name, fname)) {
                return &(*cur).fields[fi];
            }
        }
        if ((*cur).parentName.len == 0u || !ov) {
            break;
        }
        cur = vex_overseer_find_class(ov, (*cur).parentName);
    }
    return nullptr;
}

static fn VexComp_appendSoaSchema(VexCompLowerer *lo, VexStr clsName, u32 ownerColBase, u32 depth,
                                  u32 *nextColBase, char *buf, bytes bufCap, bytes *bufLen)
{
    if (!(*lo).ov || depth >= 8u) {
        return;
    }
    readonly VexFile *cls = vex_overseer_find_class((*lo).ov, clsName);
    if (!cls) {
        return;
    }
    SubstrateFieldLayout *flds = nullptr;
    bytes fcnt = 0u;
    bytes szB = 0u;
    bytes alB = 0u;
    bytes padB = 0u;
    if (!VexComp_computeVmClassLayout((*lo).ov, cls, (*lo).arena, &flds, &fcnt, &szB, &alB, &padB) || fcnt == 0u) {
        return;
    }
    for (bytes i = 0u; i < fcnt; i++) {
        readonly VexField *fd = VexComp_findClassFieldDecl((*lo).ov, cls, flds[i].name);
        bool nested = false;
        u32 childBase = 0u;
        if (fd && !(*fd).isSlice && !VexStr_equals((*fd).typeName, clsName) &&
            VexComp_isSoaEligible((*lo).ov, (*fd).typeName) && depth + 1u < 8u) {
            nested = true;
            childBase = *nextColBase;
            *nextColBase = *nextColBase + 1u;
        }
        u32 stride = nested ? 0u : (u32) flds[i].sizeBytes;
        if (!nested && stride == 0u) {
            stride = 8u;
        }
        i32 n = snprintf(buf + *bufLen, bufCap - *bufLen, "%u:%u:%u:%u;",
                         ownerColBase, (u32) flds[i].offsetBytes, stride, childBase);
        if (n > 0 && *bufLen + (bytes) n < bufCap) {
            *bufLen = *bufLen + (bytes) n;
        }
        if (nested && fd) {
            VexComp_appendSoaSchema(lo, (*fd).typeName, childBase, depth + 1u, nextColBase, buf, bufCap, bufLen);
        }
    }
}

static u16 VexComp_emitAllocArrayND(VexCompLowerer *lo, VexStr elemStr,
                                    VexExpr *readonly *dimExprs, bytes dimCount)
{
    u16 i64Ty = VexComp_internType(lo, VexStr_fromC("i64"));
    u16 boolTy = VexComp_internType(lo, VexStr_fromC("bool"));
    u16 elemTy = VexComp_internType(lo, elemStr);
    u16 countReg = 0u;
    if (dimCount == 0u) {
        countReg = VexComp_allocReg(lo, i64Ty, false);
        VexCompInstr cz;
        memset(&cz, 0, sizeof(cz));
        cz.op = (u8) VEX_OP_CONST_I64;
        cz.dst = countReg;
        cz.imm = 0;
        VexComp_emit(lo, cz);
    } else {
        countReg = VexComp_lowerExpr(lo, dimExprs[0], i64Ty);
    }
    u16 elemSz = (u16) VexComp_typeByteSize((*lo).ov, elemStr);
    u16 outerReg = VexComp_allocRegEx(lo, elemTy, elemTy, (u8) VEX_CREG_SLICE, true);
    VexCompInstr al;
    memset(&al, 0, sizeof(al));
    al.op = (u8) VEX_OP_ALLOC_SLICE;
    al.dst = outerReg;
    al.a = elemTy;
    al.b = countReg;
    al.c = elemSz;
    if (dimCount <= 1u && VexComp_isSoaEligible((*lo).ov, elemStr)) {
        char schemaBuf[2048];
        bytes schemaLen = 0u;
        u32 nextColBase = 1u;
        schemaBuf[0] = '\0';
        VexComp_appendSoaSchema(lo, elemStr, 0u, 0u, &nextColBase, schemaBuf, sizeof(schemaBuf), &schemaLen);
        if (schemaLen > 0u) {
            char *arenaSchema = (char *) VexCompilerArena_alloc((*lo).arena, schemaLen + 1u);
            memcpy(arenaSchema, schemaBuf, schemaLen + 1u);
            u16 schemaIdx = VexComp_internName(lo, (u8) VEX_CNAME_STR,
                                               VexStr_fromParts(arenaSchema, schemaLen), 0u, 0u, 0u);
            al.d = 1u;
            al.imm = (i64) schemaIdx;
        }
    }
    VexComp_emit(lo, al);
    if (dimCount > 1u && elemStr.len > 6u && memcmp(elemStr.data, "array_", 6u) == 0) {
        VexStr innerElem = VexStr_fromParts(elemStr.data + 6u, elemStr.len - 6u);
        u16 idxReg = VexComp_allocReg(lo, i64Ty, false);
        VexCompInstr c0;
        memset(&c0, 0, sizeof(c0));
        c0.op = (u8) VEX_OP_CONST_I64;
        c0.dst = idxReg;
        c0.imm = 0;
        VexComp_emit(lo, c0);
        u16 oneReg = VexComp_allocReg(lo, i64Ty, false);
        VexCompInstr c1;
        memset(&c1, 0, sizeof(c1));
        c1.op = (u8) VEX_OP_CONST_I64;
        c1.dst = oneReg;
        c1.imm = 1;
        VexComp_emit(lo, c1);
        u16 lblTop = (*lo).nextLabel;
        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
        u16 lblEnd = (*lo).nextLabel;
        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
        VexCompInstr lt;
        memset(&lt, 0, sizeof(lt));
        lt.op = (u8) VEX_OP_LABEL;
        lt.dst = lblTop;
        VexComp_emit(lo, lt);
        u16 cmpReg = VexComp_allocReg(lo, boolTy, false);
        VexCompInstr cm;
        memset(&cm, 0, sizeof(cm));
        cm.op = (u8) VEX_OP_CMP_LT;
        cm.dst = cmpReg;
        cm.a = idxReg;
        cm.b = countReg;
        VexComp_emit(lo, cm);
        VexCompInstr br;
        memset(&br, 0, sizeof(br));
        br.op = (u8) VEX_OP_BR_IF_FALSE;
        br.dst = lblEnd;
        br.a = cmpReg;
        VexComp_emit(lo, br);
        u16 childReg = VexComp_emitAllocArrayND(lo, innerElem, dimExprs + 1, dimCount - 1u);
        VexCompInstr iset;
        memset(&iset, 0, sizeof(iset));
        iset.op = (u8) VEX_OP_INDEX_SET;
        iset.dst = outerReg;
        iset.a = idxReg;
        iset.b = childReg;
        iset.c = 16u;
        VexComp_emit(lo, iset);
        VexCompInstr inc;
        memset(&inc, 0, sizeof(inc));
        inc.op = (u8) VEX_OP_ADD;
        inc.dst = idxReg;
        inc.a = idxReg;
        inc.b = oneReg;
        VexComp_emit(lo, inc);
        VexCompInstr jmp;
        memset(&jmp, 0, sizeof(jmp));
        jmp.op = (u8) VEX_OP_JMP;
        jmp.dst = lblTop;
        VexComp_emit(lo, jmp);
        VexCompInstr le;
        memset(&le, 0, sizeof(le));
        le.op = (u8) VEX_OP_LABEL;
        le.dst = lblEnd;
        VexComp_emit(lo, le);
    }
    return outerReg;
}

static fn VexComp_emitDeconSliceND(VexCompLowerer *lo, u16 sliceReg, VexStr elemName)
{
    if (elemName.len > 6u && memcmp(elemName.data, "array_", 6u) == 0) {
        VexStr innerElem = VexStr_fromParts(elemName.data + 6u, elemName.len - 6u);
        u16 i64Ty = VexComp_internType(lo, VexStr_fromC("i64"));
        u16 boolTy = VexComp_internType(lo, VexStr_fromC("bool"));
        u16 innerTy = VexComp_internType(lo, innerElem);
        u16 lenReg = VexComp_allocReg(lo, i64Ty, false);
        VexCompInstr sl;
        memset(&sl, 0, sizeof(sl));
        sl.op = (u8) VEX_OP_SLICE_LEN;
        sl.dst = lenReg;
        sl.a = sliceReg;
        VexComp_emit(lo, sl);
        u16 idxReg = VexComp_allocReg(lo, i64Ty, false);
        VexCompInstr c0;
        memset(&c0, 0, sizeof(c0));
        c0.op = (u8) VEX_OP_CONST_I64;
        c0.dst = idxReg;
        c0.imm = 0;
        VexComp_emit(lo, c0);
        u16 oneReg = VexComp_allocReg(lo, i64Ty, false);
        VexCompInstr c1;
        memset(&c1, 0, sizeof(c1));
        c1.op = (u8) VEX_OP_CONST_I64;
        c1.dst = oneReg;
        c1.imm = 1;
        VexComp_emit(lo, c1);
        u16 lblTop = (*lo).nextLabel;
        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
        u16 lblEnd = (*lo).nextLabel;
        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
        VexCompInstr lt;
        memset(&lt, 0, sizeof(lt));
        lt.op = (u8) VEX_OP_LABEL;
        lt.dst = lblTop;
        VexComp_emit(lo, lt);
        u16 cmpReg = VexComp_allocReg(lo, boolTy, false);
        VexCompInstr cm;
        memset(&cm, 0, sizeof(cm));
        cm.op = (u8) VEX_OP_CMP_LT;
        cm.dst = cmpReg;
        cm.a = idxReg;
        cm.b = lenReg;
        VexComp_emit(lo, cm);
        VexCompInstr br;
        memset(&br, 0, sizeof(br));
        br.op = (u8) VEX_OP_BR_IF_FALSE;
        br.dst = lblEnd;
        br.a = cmpReg;
        VexComp_emit(lo, br);
        u16 childReg = VexComp_allocRegEx(lo, innerTy, innerTy, (u8) VEX_CREG_SLICE, true);
        VexCompInstr ig;
        memset(&ig, 0, sizeof(ig));
        ig.op = (u8) VEX_OP_INDEX_GET;
        ig.dst = childReg;
        ig.a = sliceReg;
        ig.b = idxReg;
        ig.c = 16u;
        VexComp_emit(lo, ig);
        VexComp_emitDeconSliceND(lo, childReg, innerElem);
        VexCompInstr inc;
        memset(&inc, 0, sizeof(inc));
        inc.op = (u8) VEX_OP_ADD;
        inc.dst = idxReg;
        inc.a = idxReg;
        inc.b = oneReg;
        VexComp_emit(lo, inc);
        VexCompInstr jmp;
        memset(&jmp, 0, sizeof(jmp));
        jmp.op = (u8) VEX_OP_JMP;
        jmp.dst = lblTop;
        VexComp_emit(lo, jmp);
        VexCompInstr le;
        memset(&le, 0, sizeof(le));
        le.op = (u8) VEX_OP_LABEL;
        le.dst = lblEnd;
        VexComp_emit(lo, le);
    }
    VexCompInstr dc;
    memset(&dc, 0, sizeof(dc));
    dc.op = (u8) VEX_OP_DECONSTRUCT;
    dc.a = sliceReg;
    dc.b = (u16) VEX_DECON_SLICE;
    VexComp_emit(lo, dc);
}

static u16 VexComp_lowerExpr(VexCompLowerer *lo, readonly VexExpr *e, u16 hintTypeIdx)
{
    u32 prevLine = (*lo).curLine;
    u32 prevCol = (*lo).curCol;
    if (e && (*e).line > 0u) {
        (*lo).curLine = (*e).line;
        (*lo).curCol = (*e).col;
    }
    u16 res = VexComp_lowerExprBody(lo, e, hintTypeIdx);
    (*lo).curLine = prevLine;
    (*lo).curCol = prevCol;
    return res;
}

static u16 VexComp_lowerCallArgsWithVariadic(
    VexCompLowerer *lo,
    readonly VexMethod *callee,
    bool hasSelf,
    u16 selfReg,
    VexExpr *readonly *exprArgs,
    bytes exprArgCount)
{
    bool hasVarParam = false;
    bytes varParamIdx = 0u;
    if (callee && (*callee).paramCount > 0u) {
        bytes last = (*callee).paramCount - 1u;
        if ((*callee).params[last].isVariadic) {
            hasVarParam = true;
            varParamIdx = last;
        }
    }

    if (!hasVarParam) {
        u16 stackArgRegs[16];
        u16 *argRegs = stackArgRegs;
        bytes maxArgs = hasSelf ? 65534u : 65535u;
        bytes argc = exprArgCount < maxArgs ? exprArgCount : maxArgs;
        if (argc > 16u) {
            argRegs = (u16 *) VexCompilerArena_alloc((*lo).arena, argc * sizeof(u16));
        }
        for (bytes i = 0u; i < argc; i++) {
            u16 argHint = 0xFFFFu;
            readonly VexParam *coexistParam = nullptr;
            if (callee) {
                bytes pIdx = (hasSelf && (*callee).paramCount > 0u && (*callee).params[0].isSelf)
                                 ? (i + 1u)
                                 : i;
                if (pIdx < (*callee).paramCount && !(*callee).params[pIdx].isSlice) {
                    if (VexStr_equalsC((*callee).params[pIdx].typeName, "range")) {
                        argHint = VexComp_internType(lo, VexStr_fromC("range"));
                    } else if (VexComp_isCoexistType((*callee).params[pIdx].typeName)) {
                        coexistParam = &(*callee).params[pIdx];
                        argHint = VexComp_coexistHintForExpr(lo, exprArgs[i],
                                                             (*coexistParam).genericArgs,
                                                             (*coexistParam).genericArgCount);
                    }
                }
            }
            argRegs[i] = VexComp_lowerExpr(lo, exprArgs[i], argHint);
            if (coexistParam) {
                VexStr aTyStr = VexComp_regTypeName(lo, argRegs[i]);
                if (!VexComp_isCoexistType(aTyStr)) {
                    bool aIsSlice = argRegs[i] < (*lo).regCount && (*lo).regTypes[argRegs[i]].isSlice;
                    u16 coTy = VexComp_internType(lo, VexStr_fromC("coexist"));
                    VexComp_clearIdentAutoDrop(lo, exprArgs[i]);
                    argRegs[i] = VexComp_emitWrapCoexist(lo, coTy, argRegs[i], aTyStr, aIsSlice);
                }
            }
        }
        bytes outIdx = 0u;
        if (hasSelf) {
            VexCompInstr sa;
            memset(&sa, 0, sizeof(sa));
            sa.op = (u8) VEX_OP_ARG;
            sa.dst = 0u;
            sa.a = selfReg;
            VexComp_emit(lo, sa);
            outIdx = 1u;
        }
        for (bytes i = 0u; i < argc; i++) {
            VexCompInstr ains;
            memset(&ains, 0, sizeof(ains));
            ains.op = (u8) VEX_OP_ARG;
            ains.dst = (u16) (outIdx + i);
            ains.a = argRegs[i];
            VexComp_emit(lo, ains);
        }
        return (u16) (outIdx + argc);
    }

    /* Variadic packing: last param of callee is variadic (T... / T...N). */
    bool calleeHasSelfParam = (*callee).params[0].isSelf;
    bytes fixedUserCount = (hasSelf && calleeHasSelfParam && varParamIdx > 0u)
                               ? (varParamIdx - 1u)
                               : varParamIdx;

    VexStr vty = (*callee).params[varParamIdx].typeName;
    if ((*callee).params[varParamIdx].isFnParam) {
        vty = VexStr_fromC("u64");
    } else if (vty.len == 0u) {
        vty = VexStr_fromC("string");
    }
    u16 vTyIdx = VexComp_internType(lo, vty);
    u16 elemSz = (u16) VexComp_typeByteSize((*lo).ov, vty);
    u16 i64Ty = VexComp_internType(lo, VexStr_fromC("i64"));

    bytes maxFixed = hasSelf ? 65533u : 65534u;
    bytes emitFixed = fixedUserCount < exprArgCount ? fixedUserCount : exprArgCount;
    if (emitFixed > maxFixed) {
        emitFixed = maxFixed;
    }
    u16 stackFixedRegs[16];
    u16 *fixedRegs = stackFixedRegs;
    if (emitFixed > 16u) {
        fixedRegs = (u16 *) VexCompilerArena_alloc((*lo).arena, emitFixed * sizeof(u16));
    }
    for (bytes i = 0u; i < emitFixed; i++) {
        fixedRegs[i] = VexComp_lowerExpr(lo, exprArgs[i], 0xFFFFu);
    }

    bytes vcount = exprArgCount > fixedUserCount ? (exprArgCount - fixedUserCount) : 0u;
    u16 sliceReg = 0u;
    if (vcount == 0u) {
        sliceReg = VexComp_allocRegEx(lo, vTyIdx, vTyIdx, (u8) VEX_CREG_SLICE, true);
        VexCompInstr zn;
        memset(&zn, 0, sizeof(zn));
        zn.op = (u8) VEX_OP_CONST_NULL;
        zn.dst = sliceReg;
        VexComp_emit(lo, zn);
    } else {
        bool passThrough = false;
        u16 a0 = 0u;
        if (vcount == 1u) {
            a0 = VexComp_lowerExpr(lo, exprArgs[fixedUserCount], 0xFFFFu);
            if (a0 < (*lo).regCount && (*lo).regTypes[a0].isSlice) {
                VexStr a0Ty = VexComp_regTypeName(lo, a0);
                if (VexStr_equals(a0Ty, vty)) {
                    sliceReg = a0;
                    passThrough = true;
                }
            }
        }
        if (!passThrough) {
            u16 stackVarRegs[16];
            u16 *varRegs = stackVarRegs;
            if (vcount > 16u) {
                varRegs = (u16 *) VexCompilerArena_alloc((*lo).arena, vcount * sizeof(u16));
            }
            for (bytes k = 0u; k < vcount; k++) {
                if (vcount == 1u && k == 0u) {
                    varRegs[0] = a0;
                } else {
                    varRegs[k] = VexComp_lowerExpr(lo, exprArgs[fixedUserCount + k], 0xFFFFu);
                }
            }
            u16 lenReg = VexComp_allocReg(lo, i64Ty, false);
            VexCompInstr cl;
            memset(&cl, 0, sizeof(cl));
            cl.op = (u8) VEX_OP_CONST_I64;
            cl.dst = lenReg;
            cl.imm = (i64) vcount;
            VexComp_emit(lo, cl);

            sliceReg = VexComp_allocRegEx(lo, vTyIdx, vTyIdx, (u8) VEX_CREG_SLICE, true);
            VexCompInstr asl;
            memset(&asl, 0, sizeof(asl));
            asl.op = (u8) VEX_OP_ALLOC_SLICE;
            asl.dst = sliceReg;
            asl.a = vTyIdx;
            asl.b = lenReg;
            asl.c = elemSz;
            VexComp_emit(lo, asl);

            for (bytes k = 0u; k < vcount; k++) {
                u16 idxReg = VexComp_allocReg(lo, i64Ty, false);
                VexCompInstr ci;
                memset(&ci, 0, sizeof(ci));
                ci.op = (u8) VEX_OP_CONST_I64;
                ci.dst = idxReg;
                ci.imm = (i64) k;
                VexComp_emit(lo, ci);

                VexCompInstr iset;
                memset(&iset, 0, sizeof(iset));
                iset.op = (u8) VEX_OP_INDEX_SET;
                iset.flags = (u8) VEX_CIFLAG_PROVED_BOUNDS;
                iset.dst = sliceReg;
                iset.a = idxReg;
                iset.b = varRegs[k];
                iset.c = elemSz;
                VexComp_emit(lo, iset);
            }
        }
    }

    bytes finalCap = emitFixed + (hasSelf ? 2u : 1u);
    u16 stackFinalRegs[16];
    u16 *finalRegs = stackFinalRegs;
    if (finalCap > 16u) {
        finalRegs = (u16 *) VexCompilerArena_alloc((*lo).arena, finalCap * sizeof(u16));
    }
    u16 finalCount = 0u;
    if (hasSelf) {
        finalRegs[finalCount] = selfReg;
        finalCount = (u16) (finalCount + 1u);
    }
    for (bytes i = 0u; i < emitFixed; i++) {
        finalRegs[finalCount] = fixedRegs[i];
        finalCount = (u16) (finalCount + 1u);
    }
    finalRegs[finalCount] = sliceReg;
    finalCount = (u16) (finalCount + 1u);

    for (u16 i = 0u; i < finalCount; i++) {
        VexCompInstr ains;
        memset(&ains, 0, sizeof(ains));
        ains.op = (u8) VEX_OP_ARG;
        ains.dst = i;
        ains.a = finalRegs[i];
        VexComp_emit(lo, ains);
    }
    return finalCount;
}
static fn VexComp_emitLabel(VexCompLowerer *lo, u16 lbl);



static readonly VexExternFn *VexComp_findExternFn(readonly VexFile *f, VexStr name)
{
    for (bytes b = 0u; b < (*f).externCount; b++) {
        for (bytes k = 0u; k < (*f).externs[b].fnCount; k++) {
            if (VexStr_equals((*f).externs[b].fns[k].name, name)) {
                return &(*f).externs[b].fns[k];
            }
        }
    }
    return nullptr;
}

static bool VexComp_isFileExternFn(readonly VexFile *f, VexStr name)
{
    for (bytes m = 0u; m < (*f).methodCount; m++) {
        if ((*f).methods[m].isExtern && VexStr_equals((*f).methods[m].name, name)) {
            return true;
        }
    }
    if (VexComp_findExternFn(f, name) != nullptr) {
        return true;
    }
    return false;
}


static u16 VexComp_lowerIncDec(VexCompLowerer *lo, readonly VexExpr *operand, VexTokenKind op, bool isPostfix)
{
    bool isDec = (op == VEX_TOK_MINUS_MINUS);
    u8 bop = isDec ? (u8) VEX_OP_SUB : (u8) VEX_OP_ADD;
    u16 i64Ty = VexComp_internType(lo, VexStr_fromC("i64"));

    if (operand && (*operand).kind == VEX_EXPR_IDENT) {
        readonly VexCompLocal *loc = VexComp_findLocal(lo, (*operand).as.lit);
        if (loc) {
            bool isSec = ((*loc).regFlags & (VEX_CREG_SECURE | VEX_CREG_TRANSIENT)) != 0u;
            u16 oldReg = (*loc).reg;
            if (isSec) {
                (*lo).methodTouchesSecure = true;
                oldReg = VexComp_allocReg(lo, (*loc).typeIdx, false);
                VexCompInstr rd;
                memset(&rd, 0, sizeof(rd));
                rd.op = (u8) VEX_OP_SECURE_READ;
                rd.dst = oldReg;
                rd.a = (*loc).reg;
                VexComp_emit(lo, rd);
            } else if (isPostfix) {
                u16 copy = VexComp_allocReg(lo, (*loc).typeIdx, false);
                VexCompInstr mv;
                memset(&mv, 0, sizeof(mv));
                mv.op = (u8) VEX_OP_MOV;
                mv.dst = copy;
                mv.a = (*loc).reg;
                VexComp_emit(lo, mv);
                oldReg = copy;
            }
            u16 one = VexComp_allocReg(lo, (*loc).typeIdx, false);
            VexCompInstr co;
            memset(&co, 0, sizeof(co));
            co.op = (u8) VEX_OP_CONST_I64;
            co.dst = one;
            co.imm = 1;
            VexComp_emit(lo, co);
            u16 nextReg = isSec ? VexComp_allocReg(lo, (*loc).typeIdx, false) : (*loc).reg;
            VexCompInstr bin;
            memset(&bin, 0, sizeof(bin));
            bin.op = bop;
            bin.dst = nextReg;
            bin.a = isPostfix ? oldReg : (isSec ? oldReg : (*loc).reg);
            bin.b = one;
            VexComp_emit(lo, bin);
            if (isSec) {
                VexCompInstr wr;
                memset(&wr, 0, sizeof(wr));
                wr.op = (u8) VEX_OP_SECURE_WRITE;
                wr.dst = (*loc).reg;
                wr.a = nextReg;
                VexComp_emit(lo, wr);
            }
            return isPostfix ? oldReg : nextReg;
        }
        u16 mvIdx = 0u;
        if (VexComp_findModVarIdx((*lo).file, (*operand).as.lit, &mvIdx)) {
            u16 oldReg = VexComp_allocReg(lo, i64Ty, false);
            VexCompInstr gm;
            memset(&gm, 0, sizeof(gm));
            gm.op = (u8) VEX_OP_GET_MODVAR;
            gm.dst = oldReg;
            gm.a = mvIdx;
            VexComp_emit(lo, gm);
            u16 one = VexComp_allocReg(lo, i64Ty, false);
            VexCompInstr co;
            memset(&co, 0, sizeof(co));
            co.op = (u8) VEX_OP_CONST_I64;
            co.dst = one;
            co.imm = 1;
            VexComp_emit(lo, co);
            u16 nextReg = VexComp_allocReg(lo, i64Ty, false);
            VexCompInstr bin;
            memset(&bin, 0, sizeof(bin));
            bin.op = bop;
            bin.dst = nextReg;
            bin.a = oldReg;
            bin.b = one;
            VexComp_emit(lo, bin);
            VexCompInstr sm;
            memset(&sm, 0, sizeof(sm));
            sm.op = (u8) VEX_OP_SET_MODVAR;
            sm.dst = mvIdx;
            sm.a = nextReg;
            VexComp_emit(lo, sm);
            return isPostfix ? oldReg : nextReg;
        }
    }
    if (operand && (*operand).kind == VEX_EXPR_MEMBER) {
        u16 objReg = VexComp_lowerExpr(lo, (*operand).as.member.object, 0xFFFFu);
        u16 fldId = VexComp_internName(lo, (u8) VEX_CNAME_STR, (*operand).as.member.field, 0u, 0u, 0u);
        u32 off = 0u;
        u32 fsz = 8u;
        bool isH = false;
        (discard) VexComp_findFieldInfo(lo, VexComp_regTypeName(lo, objReg), (*operand).as.member.field, &off, &fsz, &isH);
        u8 liveFlags = VexComp_proofFlags(lo, operand, VEX_CHECK_LIVE, (u8) VEX_CIFLAG_PROVED_LIVE);
        u16 oldReg = VexComp_allocReg(lo, i64Ty, false);
        VexCompInstr gf;
        memset(&gf, 0, sizeof(gf));
        gf.op = (u8) VEX_OP_GET_FIELD;
        gf.flags = liveFlags;
        gf.dst = oldReg;
        gf.a = objReg;
        gf.b = fldId;
        gf.c = (u16) fsz;
        gf.d = isH ? 1u : 0u;
        gf.imm = (i64) off;
        VexComp_emit(lo, gf);
        u16 one = VexComp_allocReg(lo, i64Ty, false);
        VexCompInstr co;
        memset(&co, 0, sizeof(co));
        co.op = (u8) VEX_OP_CONST_I64;
        co.dst = one;
        co.imm = 1;
        VexComp_emit(lo, co);
        u16 nextReg = VexComp_allocReg(lo, i64Ty, false);
        VexCompInstr bin;
        memset(&bin, 0, sizeof(bin));
        bin.op = bop;
        bin.dst = nextReg;
        bin.a = oldReg;
        bin.b = one;
        VexComp_emit(lo, bin);
        VexCompInstr sf;
        memset(&sf, 0, sizeof(sf));
        sf.op = (u8) VEX_OP_SET_FIELD;
        sf.flags = liveFlags;
        sf.dst = objReg;
        sf.a = fldId;
        sf.b = nextReg;
        sf.c = (u16) fsz;
        sf.d = isH ? 1u : 0u;
        sf.imm = (i64) off;
        VexComp_emit(lo, sf);
        return isPostfix ? oldReg : nextReg;
    }
    return VexComp_lowerExpr(lo, operand, 0xFFFFu);
}

static u32 VexComp_bitLaneWidth(VexStr ty)
{
    if (VexStr_equalsC(ty, "bit1")) {
        return 1u;
    }
    if (VexStr_equalsC(ty, "bit2")) {
        return 2u;
    }
    if (VexStr_equalsC(ty, "bit4")) {
        return 4u;
    }
    if (VexStr_equalsC(ty, "bit8")) {
        return 8u;
    }
    if (VexStr_equalsC(ty, "bit16")) {
        return 16u;
    }
    if (VexStr_equalsC(ty, "bit32")) {
        return 32u;
    }
    if (VexStr_equalsC(ty, "bit64")) {
        return 64u;
    }
    return 0u;
}

static u32 VexComp_scalarBitLaneBits(VexStr ty)
{
    if (VexStr_equalsC(ty, "i8") || VexStr_equalsC(ty, "u8") ||
        VexStr_equalsC(ty, "utf8") || VexStr_equalsC(ty, "bit8")) {
        return 8u;
    }
    if (VexStr_equalsC(ty, "i16") || VexStr_equalsC(ty, "u16") ||
        VexStr_equalsC(ty, "f16") || VexStr_equalsC(ty, "b16") ||
        VexStr_equalsC(ty, "bit16")) {
        return 16u;
    }
    if (VexStr_equalsC(ty, "i32") || VexStr_equalsC(ty, "u32") ||
        VexStr_equalsC(ty, "f32") || VexStr_equalsC(ty, "rgba8") ||
        VexStr_equalsC(ty, "bit32")) {
        return 32u;
    }
    if (VexStr_equalsC(ty, "i64") || VexStr_equalsC(ty, "u64") ||
        VexStr_equalsC(ty, "bytes") || VexStr_equalsC(ty, "f64") ||
        VexStr_equalsC(ty, "fix64") || VexStr_equalsC(ty, "bit64")) {
        return 64u;
    }
    return 0u;
}

/**
 * Resolves the scalar bit-lane type (`bit1`..`bit64`) for a target type hint
 * when its bit width evenly divides `baseBits`; returns `bit1` otherwise.
 *
 * @param lo          active compactor lowering context
 * @param hintTypeIdx interned type index hint or `0xFFFF`
 * @param baseBits    bit width of the indexed scalar base
 * @return matching bit-lane primitive name
 */
static VexStr VexComp_inferredBitLaneType(readonly VexCompLowerer *lo, u16 hintTypeIdx, u32 baseBits)
{
    if (lo && hintTypeIdx != 0xFFFFu && hintTypeIdx < (*(*lo).unit).nameCount && baseBits > 0u) {
        VexStr hty = (*(*lo).unit).names[hintTypeIdx].text;
        u32 bw = VexComp_bitLaneWidth(hty);
        if (bw > 0u && bw <= baseBits && (baseBits % bw) == 0u) {
            return hty;
        }
        if (VexStr_equalsC(hty, "bool")) {
            return VexStr_fromC("bit1");
        }
        u32 sw = VexComp_scalarBitLaneBits(hty);
        if (sw > 0u && sw <= baseBits && (baseBits % sw) == 0u) {
            if (sw == 8u) {
                return VexStr_fromC("bit8");
            }
            if (sw == 16u) {
                return VexStr_fromC("bit16");
            }
            if (sw == 32u) {
                return VexStr_fromC("bit32");
            }
            if (sw == 64u) {
                return VexStr_fromC("bit64");
            }
        }
    }
    return VexStr_fromC("bit1");
}

/**
 * Lowers an address-of expression (`&target` or `Object.address(target)`) into
 * a `u64` register holding the backing pointer or element/field/stack address.
 *
 * @param lo         active compactor lowering context
 * @param targetExpr addressable AST expression
 * @return virtual register of type `u64`
 */
static u16 VexComp_emitAddressOf(VexCompLowerer *lo, readonly VexExpr *targetExpr)
{
    u16 u64Ty = VexComp_internType(lo, VexStr_fromC("u64"));
    u16 i64Ty = VexComp_internType(lo, VexStr_fromC("i64"));
    u16 objId = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("Object"), 0u, 0u, 0u);
    u16 addrId = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("address"), 0u, 0u, 0u);
    if (targetExpr && (*targetExpr).kind == VEX_EXPR_MEMBER && (*targetExpr).as.member.object) {
        u16 baseObjReg = VexComp_lowerExpr(lo, (*targetExpr).as.member.object, 0xFFFFu);
        VexStr baseClsName = VexComp_regTypeName(lo, baseObjReg);
        u32 off = 0u;
        u32 fsz = 0u;
        bool isH = false;
        if (baseClsName.len > 0u &&
            VexComp_findFieldInfo(lo, baseClsName, (*targetExpr).as.member.field, &off, &fsz, &isH)) {
            readonly VexFile *fcls = (*lo).ov ? vex_overseer_find_class((*lo).ov, baseClsName) : nullptr;
            if (!fcls && (*lo).file && VexStr_equals(baseClsName, (*(*lo).file).className)) {
                fcls = (*lo).file;
            }
            bool fldIsScalar = !isH;
            if (fcls) {
                for (bytes fi = 0u; fi < (*fcls).fieldCount; fi = fi + 1u) {
                    if (VexStr_equals((*fcls).fields[fi].name, (*targetExpr).as.member.field)) {
                        if ((*fcls).fields[fi].isSlice ||
                            VexStr_equalsC((*fcls).fields[fi].typeName, "string") ||
                            VexStr_equalsC((*fcls).fields[fi].typeName, "array") ||
                            VexStr_equalsC((*fcls).fields[fi].typeName, "Array") ||
                            VexStr_equalsC((*fcls).fields[fi].typeName, "any")) {
                            fldIsScalar = false;
                        }
                        break;
                    }
                }
            }
            if (fldIsScalar) {
                VexCompInstr a0;
                memset(&a0, 0, sizeof(a0));
                a0.op = (u8) VEX_OP_ARG;
                a0.dst = 0u;
                a0.a = baseObjReg;
                VexComp_emit(lo, a0);
                u16 baseAddrReg = VexComp_allocReg(lo, u64Ty, false);
                VexCompInstr cb;
                memset(&cb, 0, sizeof(cb));
                cb.op = (u8) VEX_OP_CALL_BUILTIN;
                cb.dst = baseAddrReg;
                cb.a = objId;
                cb.b = addrId;
                cb.d = 1u;
                VexComp_emit(lo, cb);
                if (off == 0u) {
                    return baseAddrReg;
                }
                u16 boolTy = VexComp_internType(lo, VexStr_fromC("bool"));
                u16 zeroLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 doneLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 resReg = VexComp_allocReg(lo, u64Ty, false);
                VexCompInstr zc;
                memset(&zc, 0, sizeof(zc));
                zc.op = (u8) VEX_OP_CONST_I64;
                zc.dst = resReg;
                zc.imm = 0;
                VexComp_emit(lo, zc);
                u16 nzReg = VexComp_allocReg(lo, boolTy, false);
                VexCompInstr cmpNz;
                memset(&cmpNz, 0, sizeof(cmpNz));
                cmpNz.op = (u8) VEX_OP_CMP_NEQ;
                cmpNz.dst = nzReg;
                cmpNz.a = baseAddrReg;
                cmpNz.b = resReg;
                VexComp_emit(lo, cmpNz);
                VexCompInstr br;
                memset(&br, 0, sizeof(br));
                br.op = (u8) VEX_OP_BR_IF_FALSE;
                br.dst = zeroLbl;
                br.a = nzReg;
                VexComp_emit(lo, br);
                u16 offReg = VexComp_allocReg(lo, u64Ty, false);
                VexCompInstr oc;
                memset(&oc, 0, sizeof(oc));
                oc.op = (u8) VEX_OP_CONST_I64;
                oc.dst = offReg;
                oc.imm = (i64) off;
                VexComp_emit(lo, oc);
                VexCompInstr add;
                memset(&add, 0, sizeof(add));
                add.op = (u8) VEX_OP_ADD;
                add.dst = resReg;
                add.a = baseAddrReg;
                add.b = offReg;
                VexComp_emit(lo, add);
                VexCompInstr jp;
                memset(&jp, 0, sizeof(jp));
                jp.op = (u8) VEX_OP_JMP;
                jp.dst = doneLbl;
                VexComp_emit(lo, jp);
                VexComp_emitLabel(lo, zeroLbl);
                VexComp_emitLabel(lo, doneLbl);
                return resReg;
            }
        }
    }
    if (targetExpr && (*targetExpr).kind == VEX_EXPR_INDEX && (*targetExpr).as.index.object) {
        u16 arrReg = VexComp_lowerExpr(lo, (*targetExpr).as.index.object, 0xFFFFu);
        VexStr elemName = VexComp_regTypeName(lo, arrReg);
        bool isSliceArr = arrReg < (*lo).regCount && (*lo).regTypes[arrReg].isSlice;
        bool isStrArr = arrReg < (*lo).regCount && !(*lo).regTypes[arrReg].isSlice &&
                        (VexStr_equalsC(elemName, "string") || VexStr_equalsC(elemName, "str"));
        if ((isSliceArr && VexComp_scalarBitLaneBits(elemName) > 0u) || isStrArr) {
            u16 idxReg = VexComp_lowerExpr(lo, (*targetExpr).as.index.index, i64Ty);
            u16 elemSz = isStrArr ? 1u : (u16) VexComp_typeByteSize((*lo).ov, elemName);
            VexCompInstr a0;
            memset(&a0, 0, sizeof(a0));
            a0.op = (u8) VEX_OP_ARG;
            a0.dst = 0u;
            a0.a = arrReg;
            VexComp_emit(lo, a0);
            u16 baseAddrReg = VexComp_allocReg(lo, u64Ty, false);
            VexCompInstr cb;
            memset(&cb, 0, sizeof(cb));
            cb.op = (u8) VEX_OP_CALL_BUILTIN;
            cb.dst = baseAddrReg;
            cb.a = objId;
            cb.b = addrId;
            cb.d = 1u;
            VexComp_emit(lo, cb);
            u16 boolTy = VexComp_internType(lo, VexStr_fromC("bool"));
            u16 zeroLbl = (*lo).nextLabel;
            (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
            u16 doneLbl = (*lo).nextLabel;
            (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
            u16 resReg = VexComp_allocReg(lo, u64Ty, false);
            VexCompInstr zc;
            memset(&zc, 0, sizeof(zc));
            zc.op = (u8) VEX_OP_CONST_I64;
            zc.dst = resReg;
            zc.imm = 0;
            VexComp_emit(lo, zc);
            u16 nzReg = VexComp_allocReg(lo, boolTy, false);
            VexCompInstr cmpNz;
            memset(&cmpNz, 0, sizeof(cmpNz));
            cmpNz.op = (u8) VEX_OP_CMP_NEQ;
            cmpNz.dst = nzReg;
            cmpNz.a = baseAddrReg;
            cmpNz.b = resReg;
            VexComp_emit(lo, cmpNz);
            VexCompInstr br;
            memset(&br, 0, sizeof(br));
            br.op = (u8) VEX_OP_BR_IF_FALSE;
            br.dst = zeroLbl;
            br.a = nzReg;
            VexComp_emit(lo, br);
            u16 szReg = VexComp_allocReg(lo, u64Ty, false);
            VexCompInstr sc;
            memset(&sc, 0, sizeof(sc));
            sc.op = (u8) VEX_OP_CONST_I64;
            sc.dst = szReg;
            sc.imm = (i64) elemSz;
            VexComp_emit(lo, sc);
            u16 byteOffReg = VexComp_allocReg(lo, u64Ty, false);
            VexCompInstr ml;
            memset(&ml, 0, sizeof(ml));
            ml.op = (u8) VEX_OP_MUL;
            ml.dst = byteOffReg;
            ml.a = idxReg;
            ml.b = szReg;
            VexComp_emit(lo, ml);
            VexCompInstr add;
            memset(&add, 0, sizeof(add));
            add.op = (u8) VEX_OP_ADD;
            add.dst = resReg;
            add.a = baseAddrReg;
            add.b = byteOffReg;
            VexComp_emit(lo, add);
            VexCompInstr jp;
            memset(&jp, 0, sizeof(jp));
            jp.op = (u8) VEX_OP_JMP;
            jp.dst = doneLbl;
            VexComp_emit(lo, jp);
            VexComp_emitLabel(lo, zeroLbl);
            VexComp_emitLabel(lo, doneLbl);
            return resReg;
        }
    }
    u16 opReg = VexComp_lowerExpr(lo, targetExpr, 0xFFFFu);
    VexCompInstr a0;
    memset(&a0, 0, sizeof(a0));
    a0.op = (u8) VEX_OP_ARG;
    a0.dst = 0u;
    a0.a = opReg;
    VexComp_emit(lo, a0);
    u16 resReg = VexComp_allocReg(lo, u64Ty, false);
    VexCompInstr cb;
    memset(&cb, 0, sizeof(cb));
    cb.op = (u8) VEX_OP_CALL_BUILTIN;
    cb.dst = resReg;
    cb.a = objId;
    cb.b = addrId;
    cb.d = 1u;
    VexComp_emit(lo, cb);
    return resReg;
}

/**
 * Emits an MSB-first contiguous bit-lane write into a mutable scalar local,
 * module variable, or object field (`x[i] = val` or `(bitN) x[i] = val`).
 *
 * @param lo         active compactor lowering context
 * @param baseExpr   mutable scalar lvalue expression
 * @param idxExpr    bit-lane index expression (supports `last`)
 * @param explicitTy explicit `bitN` lane type, or empty to infer from RHS
 * @param valExpr    value expression to write into the bit-lane
 */
static fn VexComp_emitScalarBitLaneStore(VexCompLowerer *lo, readonly VexExpr *baseExpr,
                                         readonly VexExpr *idxExpr, VexStr explicitTy,
                                         readonly VexExpr *valExpr)
{
    u16 i64Ty = VexComp_internType(lo, VexStr_fromC("i64"));
    u16 u64Ty = VexComp_internType(lo, VexStr_fromC("u64"));
    u16 curReg = VexComp_lowerExpr(lo, baseExpr, 0xFFFFu);
    VexStr baseTy = VexComp_regTypeName(lo, curReg);
    u32 baseBits = VexComp_scalarBitLaneBits(baseTy);
    if (baseBits == 0u) {
        return;
    }
    u16 valHint = explicitTy.len > 0u ? VexComp_internType(lo, explicitTy) : 0xFFFFu;
    u16 rhsReg = VexComp_lowerExpr(lo, valExpr, valHint);
    VexStr laneTy = explicitTy;
    if (laneTy.len == 0u) {
        u16 rhsTyIdx = rhsReg < (*lo).regCount ? (*lo).regTypes[rhsReg].typeIdx : 0xFFFFu;
        bool isLitInt = valExpr && (*valExpr).kind == VEX_EXPR_INT;
        laneTy = isLitInt ? VexStr_fromC("bit1") : VexComp_inferredBitLaneType(lo, rhsTyIdx, baseBits);
    }
    u32 laneW = VexComp_bitLaneWidth(laneTy);
    if (laneW == 0u || laneW > baseBits || (baseBits % laneW) != 0u) {
        return;
    }
    u32 lanes = baseBits / laneW;
    bytes savedLocals = (*lo).localCount;
    u16 lastReg = VexComp_allocReg(lo, i64Ty, false);
    VexCompInstr lc;
    memset(&lc, 0, sizeof(lc));
    lc.op = (u8) VEX_OP_CONST_I64;
    lc.dst = lastReg;
    lc.imm = (i64) (lanes - 1u);
    VexComp_emit(lo, lc);
    VexComp_pushLocalEx(lo, VexStr_fromC("last"), lastReg, i64Ty, 0u, 0u, false);
    u16 idxReg = VexComp_lowerExpr(lo, idxExpr, i64Ty);
    (*lo).localCount = savedLocals;

    bool baseIsFloat = VexStr_equalsC(baseTy, "f16") || VexStr_equalsC(baseTy, "b16") ||
                       VexStr_equalsC(baseTy, "f32") || VexStr_equalsC(baseTy, "f64");
    u16 rawBase = curReg;
    if (baseIsFloat) {
        VexStr rawN = (baseBits == 16u) ? VexStr_fromC("u16") : ((baseBits == 32u) ? VexStr_fromC("u32") : VexStr_fromC("u64"));
        u16 rawTy = VexComp_internType(lo, rawN);
        rawBase = VexComp_allocReg(lo, rawTy, false);
        VexCompInstr bc;
        memset(&bc, 0, sizeof(bc));
        bc.op = (u8) VEX_OP_BITCAST;
        bc.dst = rawBase;
        bc.a = curReg;
        bc.b = rawTy;
        VexComp_emit(lo, bc);
    }
    VexStr rhsTy = VexComp_regTypeName(lo, rhsReg);
    bool rhsIsFloat = VexStr_equalsC(rhsTy, "f16") || VexStr_equalsC(rhsTy, "b16") ||
                      VexStr_equalsC(rhsTy, "f32") || VexStr_equalsC(rhsTy, "f64");
    u16 rawRhs = rhsReg;
    if (rhsIsFloat) {
        VexStr rrawN = (laneW <= 16u) ? VexStr_fromC("u16") : ((laneW <= 32u) ? VexStr_fromC("u32") : VexStr_fromC("u64"));
        u16 rrawTy = VexComp_internType(lo, rrawN);
        rawRhs = VexComp_allocReg(lo, rrawTy, false);
        VexCompInstr bc;
        memset(&bc, 0, sizeof(bc));
        bc.op = (u8) VEX_OP_BITCAST;
        bc.dst = rawRhs;
        bc.a = rhsReg;
        bc.b = rrawTy;
        VexComp_emit(lo, bc);
    }
    u16 scaledIdx = idxReg;
    if (laneW > 1u) {
        u16 lwReg = VexComp_allocReg(lo, i64Ty, false);
        VexCompInstr lwc;
        memset(&lwc, 0, sizeof(lwc));
        lwc.op = (u8) VEX_OP_CONST_I64;
        lwc.dst = lwReg;
        lwc.imm = (i64) laneW;
        VexComp_emit(lo, lwc);
        scaledIdx = VexComp_allocReg(lo, i64Ty, false);
        VexCompInstr ml;
        memset(&ml, 0, sizeof(ml));
        ml.op = (u8) VEX_OP_MUL;
        ml.dst = scaledIdx;
        ml.a = idxReg;
        ml.b = lwReg;
        VexComp_emit(lo, ml);
    }
    u16 topReg = VexComp_allocReg(lo, i64Ty, false);
    VexCompInstr tc;
    memset(&tc, 0, sizeof(tc));
    tc.op = (u8) VEX_OP_CONST_I64;
    tc.dst = topReg;
    tc.imm = (i64) (baseBits - laneW);
    VexComp_emit(lo, tc);
    u16 shReg = VexComp_allocReg(lo, i64Ty, false);
    VexCompInstr sb;
    memset(&sb, 0, sizeof(sb));
    sb.op = (u8) VEX_OP_SUB;
    sb.dst = shReg;
    sb.a = topReg;
    sb.b = scaledIdx;
    VexComp_emit(lo, sb);
    u16 wReg = VexComp_allocReg(lo, i64Ty, false);
    VexCompInstr wc;
    memset(&wc, 0, sizeof(wc));
    wc.op = (u8) VEX_OP_CONST_I64;
    wc.dst = wReg;
    wc.imm = (i64) laneW;
    VexComp_emit(lo, wc);
    u16 endReg = VexComp_allocReg(lo, i64Ty, false);
    VexCompInstr ad;
    memset(&ad, 0, sizeof(ad));
    ad.op = (u8) VEX_OP_ADD;
    ad.dst = endReg;
    ad.a = shReg;
    ad.b = wReg;
    VexComp_emit(lo, ad);
    u16 chkReg = VexComp_allocReg(lo, u64Ty, false);
    VexCompInstr chk;
    memset(&chk, 0, sizeof(chk));
    chk.op = (u8) VEX_OP_BIT_WINDOW;
    chk.dst = chkReg;
    chk.a = rawBase;
    chk.b = shReg;
    chk.c = endReg;
    chk.d = (u16) baseBits;
    VexComp_emit(lo, chk);

    u64 laneMaskVal = (laneW == 64u) ? ~(u64)0u : ((1ULL << laneW) - 1ULL);
    u16 maskReg = VexComp_allocReg(lo, u64Ty, false);
    VexCompInstr mc;
    memset(&mc, 0, sizeof(mc));
    mc.op = (u8) VEX_OP_CONST_I64;
    mc.dst = maskReg;
    mc.imm = (i64) laneMaskVal;
    VexComp_emit(lo, mc);
    u16 maskedRhs = VexComp_allocReg(lo, u64Ty, false);
    VexCompInstr mr;
    memset(&mr, 0, sizeof(mr));
    mr.op = (u8) VEX_OP_BAND;
    mr.dst = maskedRhs;
    mr.a = rawRhs;
    mr.b = maskReg;
    VexComp_emit(lo, mr);
    u16 shiftedRhs = VexComp_allocReg(lo, u64Ty, false);
    VexCompInstr sr;
    memset(&sr, 0, sizeof(sr));
    sr.op = (u8) VEX_OP_SHL;
    sr.dst = shiftedRhs;
    sr.a = maskedRhs;
    sr.b = shReg;
    VexComp_emit(lo, sr);
    u16 shiftedMask = VexComp_allocReg(lo, u64Ty, false);
    VexCompInstr sm;
    memset(&sm, 0, sizeof(sm));
    sm.op = (u8) VEX_OP_SHL;
    sm.dst = shiftedMask;
    sm.a = maskReg;
    sm.b = shReg;
    VexComp_emit(lo, sm);
    u16 invMask = VexComp_allocReg(lo, u64Ty, false);
    VexCompInstr im;
    memset(&im, 0, sizeof(im));
    im.op = (u8) VEX_OP_BNOT;
    im.dst = invMask;
    im.a = shiftedMask;
    VexComp_emit(lo, im);
    u16 cleared = VexComp_allocReg(lo, u64Ty, false);
    VexCompInstr cl;
    memset(&cl, 0, sizeof(cl));
    cl.op = (u8) VEX_OP_BAND;
    cl.dst = cleared;
    cl.a = rawBase;
    cl.b = invMask;
    VexComp_emit(lo, cl);
    u16 newRaw = VexComp_allocReg(lo, u64Ty, false);
    VexCompInstr orI;
    memset(&orI, 0, sizeof(orI));
    orI.op = (u8) VEX_OP_BOR;
    orI.dst = newRaw;
    orI.a = cleared;
    orI.b = shiftedRhs;
    VexComp_emit(lo, orI);

    u16 finalVal = newRaw;
    if (baseIsFloat) {
        u16 fTy = VexComp_internType(lo, baseTy);
        finalVal = VexComp_allocReg(lo, fTy, false);
        VexCompInstr bc;
        memset(&bc, 0, sizeof(bc));
        bc.op = (u8) VEX_OP_BITCAST;
        bc.dst = finalVal;
        bc.a = newRaw;
        bc.b = fTy;
        VexComp_emit(lo, bc);
    }
    if (baseExpr && (*baseExpr).kind == VEX_EXPR_IDENT) {
        readonly VexCompLocal *loc = VexComp_findLocal(lo, (*baseExpr).as.lit);
        if (loc) {
            VexCompInstr mv;
            memset(&mv, 0, sizeof(mv));
            mv.op = (u8) VEX_OP_MOV;
            mv.dst = (*loc).reg;
            mv.a = finalVal;
            VexComp_emit(lo, mv);
        } else {
            u16 mvIdx = 0u;
            if (VexComp_findModVarIdx((*lo).file, (*baseExpr).as.lit, &mvIdx)) {
                VexCompInstr smv;
                memset(&smv, 0, sizeof(smv));
                smv.op = (u8) VEX_OP_SET_MODVAR;
                smv.dst = mvIdx;
                smv.a = finalVal;
                VexComp_emit(lo, smv);
            }
        }
    } else if (baseExpr && (*baseExpr).kind == VEX_EXPR_MEMBER) {
        u16 objReg = VexComp_lowerExpr(lo, (*baseExpr).as.member.object, 0xFFFFu);
        u16 fldId = VexComp_internName(lo, (u8) VEX_CNAME_STR, (*baseExpr).as.member.field, 0u, 0u, 0u);
        u32 off = 0u;
        u32 fsz = 8u;
        bool isH = false;
        (discard) VexComp_findFieldInfo(lo, VexComp_regTypeName(lo, objReg), (*baseExpr).as.member.field, &off, &fsz, &isH);
        VexCompInstr sf;
        memset(&sf, 0, sizeof(sf));
        sf.op = (u8) VEX_OP_SET_FIELD;
        sf.dst = objReg;
        sf.a = fldId;
        sf.b = finalVal;
        sf.c = (u16) fsz;
        sf.d = isH ? 1u : 0u;
        sf.imm = (i64) off;
        VexComp_emit(lo, sf);
    }
}

static u16 VexComp_emitScalarBitLaneFromRegs(VexCompLowerer *lo, u16 objReg,
                                             readonly VexExpr *idxNode, u16 preLoweredIdxReg,
                                             VexStr laneTy)
{
    u16 i64Ty = VexComp_internType(lo, VexStr_fromC("i64"));
    VexStr baseTy = VexComp_regTypeName(lo, objReg);
    u32 baseBits = VexComp_scalarBitLaneBits(baseTy);
    u32 laneW = VexComp_bitLaneWidth(laneTy);
    u16 dstTyIdx = VexComp_internType(lo, laneTy);
    if (baseBits == 0u || laneW == 0u || laneW > baseBits || (baseBits % laneW) != 0u) {
        u16 z = VexComp_allocReg(lo, dstTyIdx, false);
        VexCompInstr zi;
        memset(&zi, 0, sizeof(zi));
        zi.op = (u8) VEX_OP_CONST_I64;
        zi.dst = z;
        zi.imm = 0;
        VexComp_emit(lo, zi);
        return z;
    }
    u16 rawReg = objReg;
    if (VexStr_equalsC(baseTy, "f16") || VexStr_equalsC(baseTy, "b16") ||
        VexStr_equalsC(baseTy, "f32") || VexStr_equalsC(baseTy, "f64")) {
        VexStr rawName = (baseBits == 16u)
                             ? VexStr_fromC("u16")
                             : ((baseBits == 32u) ? VexStr_fromC("u32") : VexStr_fromC("u64"));
        u16 rawTyIdx = VexComp_internType(lo, rawName);
        rawReg = VexComp_allocReg(lo, rawTyIdx, false);
        VexCompInstr bc;
        memset(&bc, 0, sizeof(bc));
        bc.op = (u8) VEX_OP_BITCAST;
        bc.dst = rawReg;
        bc.a = objReg;
        bc.b = rawTyIdx;
        VexComp_emit(lo, bc);
    }
    u32 lanes = baseBits / laneW;
    u16 idxReg = preLoweredIdxReg;
    if (idxReg == 0xFFFFu) {
        bytes savedLocals = (*lo).localCount;
        u16 lastReg = VexComp_allocReg(lo, i64Ty, false);
        VexCompInstr lc;
        memset(&lc, 0, sizeof(lc));
        lc.op = (u8) VEX_OP_CONST_I64;
        lc.dst = lastReg;
        lc.imm = (i64) (lanes - 1u);
        VexComp_emit(lo, lc);
        VexComp_pushLocalEx(lo, VexStr_fromC("last"), lastReg, i64Ty, 0u, 0u, false);
        idxReg = VexComp_lowerExpr(lo, idxNode, i64Ty);
        (*lo).localCount = savedLocals;
    }
    u16 scaledIdx = idxReg;
    if (laneW > 1u) {
        u16 lwReg = VexComp_allocReg(lo, i64Ty, false);
        VexCompInstr lwc;
        memset(&lwc, 0, sizeof(lwc));
        lwc.op = (u8) VEX_OP_CONST_I64;
        lwc.dst = lwReg;
        lwc.imm = (i64) laneW;
        VexComp_emit(lo, lwc);
        scaledIdx = VexComp_allocReg(lo, i64Ty, false);
        VexCompInstr mul;
        memset(&mul, 0, sizeof(mul));
        mul.op = (u8) VEX_OP_MUL;
        mul.dst = scaledIdx;
        mul.a = idxReg;
        mul.b = lwReg;
        VexComp_emit(lo, mul);
    }
    u16 topReg = VexComp_allocReg(lo, i64Ty, false);
    VexCompInstr tc;
    memset(&tc, 0, sizeof(tc));
    tc.op = (u8) VEX_OP_CONST_I64;
    tc.dst = topReg;
    tc.imm = (i64) (baseBits - laneW);
    VexComp_emit(lo, tc);
    u16 shReg = VexComp_allocReg(lo, i64Ty, false);
    VexCompInstr sub;
    memset(&sub, 0, sizeof(sub));
    sub.op = (u8) VEX_OP_SUB;
    sub.dst = shReg;
    sub.a = topReg;
    sub.b = scaledIdx;
    VexComp_emit(lo, sub);
    u16 wReg = VexComp_allocReg(lo, i64Ty, false);
    VexCompInstr wc;
    memset(&wc, 0, sizeof(wc));
    wc.op = (u8) VEX_OP_CONST_I64;
    wc.dst = wReg;
    wc.imm = (i64) laneW;
    VexComp_emit(lo, wc);
    u16 endReg = VexComp_allocReg(lo, i64Ty, false);
    VexCompInstr add;
    memset(&add, 0, sizeof(add));
    add.op = (u8) VEX_OP_ADD;
    add.dst = endReg;
    add.a = shReg;
    add.b = wReg;
    VexComp_emit(lo, add);
    u16 r = VexComp_allocReg(lo, dstTyIdx, false);
    VexCompInstr bw;
    memset(&bw, 0, sizeof(bw));
    bw.op = (u8) VEX_OP_BIT_WINDOW;
    bw.dst = r;
    bw.a = rawReg;
    bw.b = shReg;
    bw.c = endReg;
    bw.d = (u16) baseBits;
    VexComp_emit(lo, bw);
    return r;
}

static u16 VexComp_lowerExprBody(VexCompLowerer *lo, readonly VexExpr *e, u16 hintTypeIdx)
{
    u16 i64Ty = VexComp_internType(lo, VexStr_fromC("i64"));
    u16 i32Ty = VexComp_internType(lo, VexStr_fromC("i32"));
    u16 u32Ty = VexComp_internType(lo, VexStr_fromC("u32"));
    u16 f64Ty = VexComp_internType(lo, VexStr_fromC("f64"));
    u16 strTy = VexComp_internType(lo, VexStr_fromC("string"));
    u16 boolTy = VexComp_internType(lo, VexStr_fromC("bool"));
    u16 charTy = VexComp_internType(lo, VexStr_fromC("char"));
    u16 voidTy = VexComp_internType(lo, VexStr_fromC("void"));

    if (!e) {
        u16 r = VexComp_allocReg(lo, i32Ty, false);
        VexCompInstr ins;
        memset(&ins, 0, sizeof(ins));
        ins.op = (u8) VEX_OP_CONST_I64;
        ins.dst = r;
        ins.imm = 0;
        VexComp_emit(lo, ins);
        return r;
    }

    switch ((*e).kind) {
        case VEX_EXPR_INT: {
            u16 rty = (hintTypeIdx != 0xFFFFu && hintTypeIdx != voidTy) ? hintTypeIdx : i64Ty;
            u16 r = VexComp_allocReg(lo, rty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_I64;
            ins.dst = r;
            i64 rawVal = VexComp_parseIntLit((*e).as.lit);
            if (rty < (*(*lo).unit).nameCount && VexStr_equalsC((*(*lo).unit).names[rty].text, "fix64")) {
                ins.imm = (i64) ((u64) rawVal << 32u);
            } else if (rty < (*(*lo).unit).nameCount && VexComp_bitLaneWidth((*(*lo).unit).names[rty].text) > 0u &&
                       VexComp_bitLaneWidth((*(*lo).unit).names[rty].text) < 8u) {
                u32 lw = VexComp_bitLaneWidth((*(*lo).unit).names[rty].text);
                u64 mask = (1ULL << lw) - 1ULL;
                ins.imm = (i64) (((u64) rawVal) & mask);
            } else {
                ins.imm = rawVal;
            }
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_FLOAT: {
            u16 rty = (hintTypeIdx != 0xFFFFu && hintTypeIdx != voidTy) ? hintTypeIdx : f64Ty;
            u16 r = VexComp_allocReg(lo, rty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.dst = r;
            u64 bits = VexComp_parseFloatBits((*e).as.lit);
            if (rty < (*(*lo).unit).nameCount && VexStr_equalsC((*(*lo).unit).names[rty].text, "fix64")) {
                f64 dv = 0.0;
                memcpy(&dv, &bits, sizeof(f64));
                f64 scaled = dv * 4294967296.0;
                ins.op = (u8) VEX_OP_CONST_I64;
                ins.imm = (i64) (scaled >= 0.0 ? (scaled + 0.5) : (scaled - 0.5));
            } else {
                ins.op = (u8) VEX_OP_CONST_F64;
                ins.imm = (i64) bits;
            }
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_CHAR: {
            u16 rty = (hintTypeIdx != 0xFFFFu && hintTypeIdx != voidTy) ? hintTypeIdx : charTy;
            u16 r = VexComp_allocReg(lo, rty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_I64;
            ins.dst = r;
            ins.imm = VexComp_parseCharLit((*e).as.lit);
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_STRING: {
            VexStr inner = VexComp_unescapeString((*lo).arena, (*e).as.lit);
            u16 sid = VexComp_internName(lo, (u8) VEX_CNAME_STR, inner, 0u, 0u, 0u);
            u16 r = VexComp_allocReg(lo, strTy, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_STR;
            ins.dst = r;
            ins.a = sid;
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_BOOL: {
            u16 r = VexComp_allocReg(lo, boolTy, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_BOOL;
            ins.dst = r;
            ins.a = (*e).as.boolVal ? 1u : 0u;
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_NULL: {
            u16 rty = (hintTypeIdx != 0xFFFFu) ? hintTypeIdx : VexComp_internType(lo, VexStr_fromC("any"));
            u16 r = VexComp_allocReg(lo, rty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_NULL;
            ins.dst = r;
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_EMPTY_BLOCK:
        case VEX_EXPR_LAMBDA: {
            u32 synthIdx = 0u;
            if (VexComp_findSynthMethod(lo, e, &synthIdx)) {
                u16 u64Ty = VexComp_internType(lo, VexStr_fromC("u64"));
                u16 r = VexComp_allocReg(lo, u64Ty, false);
                VexCompInstr ins;
                memset(&ins, 0, sizeof(ins));
                ins.op = (u8) VEX_OP_CONST_FN;
                ins.dst = r;
                ins.a = 0u;
                ins.b = (u16) synthIdx;
                VexComp_emit(lo, ins);
                return r;
            }
            u16 r = VexComp_allocReg(lo, i32Ty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_I64;
            ins.dst = r;
            ins.imm = 0;
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_FN_REF: {
            VexStr owner = (*e).as.fnRef.owner;
            VexStr target = (*e).as.fnRef.target;
            if ((*lo).file && (owner.len == 0u || VexStr_equals(owner, (*(*lo).file).className))) {
                for (bytes mi = 0u; mi < (*(*lo).file).methodCount; mi++) {
                    if (VexStr_equals((*(*lo).file).methods[mi].name, target)) {
                        u16 u64Ty = VexComp_internType(lo, VexStr_fromC("u64"));
                        u16 r = VexComp_allocReg(lo, u64Ty, false);
                        VexCompInstr ins;
                        memset(&ins, 0, sizeof(ins));
                        ins.op = (u8) VEX_OP_CONST_FN;
                        ins.dst = r;
                        ins.a = 0u;
                        ins.b = (u16) mi;
                        VexComp_emit(lo, ins);
                        return r;
                    }
                }
            }
            if (VexStr_equalsC(owner, "Console") &&
                (VexStr_equalsC(target, "print") || VexStr_equalsC(target, "println"))) {
                u16 u64Ty = VexComp_internType(lo, VexStr_fromC("u64"));
                u16 r = VexComp_allocReg(lo, u64Ty, false);
                VexCompInstr ins;
                memset(&ins, 0, sizeof(ins));
                ins.op = (u8) VEX_OP_CONST_FN;
                ins.dst = r;
                ins.a = 0xFFFFu;
                ins.b = 1u;
                VexComp_emit(lo, ins);
                return r;
            }
            u16 r = VexComp_allocReg(lo, i64Ty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_I64;
            ins.dst = r;
            ins.imm = 0;
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_SELF: {
            readonly VexCompLocal *sl = VexComp_findLocal(lo, VexStr_fromC("self"));
            if (sl) {
                return (*sl).reg;
            }
            return 0u;
        }
        case VEX_EXPR_IDENT: {
            readonly VexCompLocal *loc = VexComp_findLocal(lo, (*e).as.lit);
            if (loc) {
                if (((*loc).regFlags & (VEX_CREG_SECURE | VEX_CREG_TRANSIENT)) != 0u) {
                    (*lo).methodTouchesSecure = true;
                    u16 rty = (*loc).elemTypeIdx != 0u ? (*loc).elemTypeIdx : i64Ty;
                    u16 r = VexComp_allocReg(lo, rty, false);
                    VexCompInstr rd;
                    memset(&rd, 0, sizeof(rd));
                    rd.op = (u8) VEX_OP_SECURE_READ;
                    rd.dst = r;
                    rd.a = (*loc).reg;
                    VexComp_emit(lo, rd);
                    return r;
                }
                if (((*loc).regFlags & VEX_CREG_PAGED) != 0u) {
                    if (hintTypeIdx != 0xFFFFu && hintTypeIdx < (*(*lo).unit).nameCount &&
                        VexComp_isPagedType((*(*lo).unit).names[hintTypeIdx].text)) {
                        return (*loc).reg;
                    }
                    u16 rty = (*loc).elemTypeIdx != 0u ? (*loc).elemTypeIdx : i64Ty;
                    bool outSlice = true;
                    if (rty < (*(*lo).unit).nameCount &&
                        VexStr_equalsC((*(*lo).unit).names[rty].text, "string")) {
                        outSlice = false;
                    }
                    u16 r = VexComp_allocRegEx(lo, rty, rty, 0u, outSlice);
                    VexCompInstr a0;
                    memset(&a0, 0, sizeof(a0));
                    a0.op = (u8) VEX_OP_ARG;
                    a0.dst = 0u;
                    a0.a = (*loc).reg;
                    VexComp_emit(lo, a0);
                    VexCompInstr cb;
                    memset(&cb, 0, sizeof(cb));
                    cb.op = (u8) VEX_OP_CALL_BUILTIN;
                    cb.dst = r;
                    cb.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("Paged"), 0u, 0u, 0u);
                    cb.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_readSlice"), 0u, 0u, 0u);
                    cb.d = 1u;
                    VexComp_emit(lo, cb);
                    return r;
                }
                return (*loc).reg;
            }
            u16 mvIdx = 0u;
            if (VexComp_findModVarIdx((*lo).file, (*e).as.lit, &mvIdx)) {
                readonly VexModuleVar *mv = &(*(*lo).file).modVars[mvIdx];
                VexStr mvTy;
                bool mvIsSlice = false;
                VexComp_unwrapArrayType((*mv).typeName, (*mv).genericArgs, (*mv).genericArgCount,
                                        (*mv).isSlice, &mvTy, &mvIsSlice);
                u16 rty = VexComp_internType(lo, mvTy);
                u16 r = VexComp_allocRegEx(lo, rty, mvIsSlice ? rty : 0u, 0u, mvIsSlice);
                VexCompInstr gm;
                memset(&gm, 0, sizeof(gm));
                gm.op = (u8) VEX_OP_GET_MODVAR;
                gm.dst = r;
                gm.a = mvIdx;
                VexComp_emit(lo, gm);
                return r;
            }
            if ((*lo).file) {
                for (bytes mi = 0u; mi < (*(*lo).file).methodCount; mi++) {
                    if (VexStr_equals((*(*lo).file).methods[mi].name, (*e).as.lit)) {
                        u16 u64Ty = VexComp_internType(lo, VexStr_fromC("u64"));
                        u16 r = VexComp_allocReg(lo, u64Ty, false);
                        VexCompInstr fni;
                        memset(&fni, 0, sizeof(fni));
                        fni.op = (u8) VEX_OP_CONST_FN;
                        fni.dst = r;
                        fni.a = 0u;
                        fni.b = (u16) mi;
                        VexComp_emit(lo, fni);
                        return r;
                    }
                }
            }
            u16 r = VexComp_allocReg(lo, i32Ty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_I64;
            ins.dst = r;
            ins.imm = 0;
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_MEMBER: {
            readonly VexExpr *obj = (*e).as.member.object;
            VexStr fieldName = (*e).as.member.field;
            if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                if ((*lo).ov) {
                    readonly VexParamDecl *pdecl = vex_overseer_find_param_decl((*lo).ov, (*lo).file, (*obj).as.lit, nullptr);
                    bytes pTag = 0u;
                    if (pdecl && vex_overseer_find_param_variant(pdecl, fieldName, &pTag) != nullptr) {
                        u16 rTy = VexComp_internType(lo, VexStr_fromC("range"));
                        u16 tagR = VexComp_allocReg(lo, i64Ty, false);
                        VexCompInstr tc;
                        memset(&tc, 0, sizeof(tc));
                        tc.op = (u8) VEX_OP_CONST_I64;
                        tc.dst = tagR;
                        tc.imm = (i64) pTag;
                        VexComp_emit(lo, tc);
                        u16 zeroR = VexComp_allocReg(lo, i64Ty, false);
                        VexCompInstr zc;
                        memset(&zc, 0, sizeof(zc));
                        zc.op = (u8) VEX_OP_CONST_I64;
                        zc.dst = zeroR;
                        zc.imm = 0;
                        VexComp_emit(lo, zc);
                        u16 pr = VexComp_allocReg(lo, rTy, false);
                        VexCompInstr rm;
                        memset(&rm, 0, sizeof(rm));
                        rm.op = (u8) VEX_OP_RANGE_MAKE;
                        rm.dst = pr;
                        rm.a = tagR;
                        rm.b = zeroR;
                        VexComp_emit(lo, rm);
                        return pr;
                    }
                    readonly VexCompLocal *pLoc = VexComp_findLocal(lo, (*obj).as.lit);
                    if (pLoc && (*pLoc).paramPackAst) {
                        readonly VexParam *ppAst = (*pLoc).paramPackAst;
                        u32 byteOff = 0u;
                        for (bytes pfi = 0u; pfi < (*ppAst).paramFieldCount; pfi++) {
                            VexStr fty = (*ppAst).paramFieldTypes[pfi];
                            u32 fsz = 4u;
                            if (VexStr_equalsC(fty, "bool") || VexStr_equalsC(fty, "u8") || VexStr_equalsC(fty, "i8") || VexStr_equalsC(fty, "utf8")) {
                                fsz = 1u;
                            } else if (VexStr_equalsC(fty, "u16") || VexStr_equalsC(fty, "i16") || VexStr_equalsC(fty, "b16")) {
                                fsz = 2u;
                            } else if (VexStr_equalsC(fty, "u64") || VexStr_equalsC(fty, "i64") || VexStr_equalsC(fty, "f64") || VexStr_equalsC(fty, "d64") || VexStr_equalsC(fty, "bytes")) {
                                fsz = 8u;
                            }
                            u32 rem = byteOff % fsz;
                            if (rem != 0u) {
                                byteOff = byteOff + (fsz - rem);
                            }
                            if (VexStr_equals((*ppAst).paramFieldNames[pfi], fieldName)) {
                                u16 u64Ty = VexComp_internType(lo, VexStr_fromC("u64"));
                                u16 u8Ty = VexComp_internType(lo, VexStr_fromC("u8"));
                                u16 accR = VexComp_allocReg(lo, u64Ty, false);
                                VexCompInstr zins;
                                memset(&zins, 0, sizeof(zins));
                                zins.op = (u8) VEX_OP_CONST_I64;
                                zins.dst = accR;
                                zins.imm = 0;
                                VexComp_emit(lo, zins);
                                for (u32 bi = 0u; bi < fsz; bi++) {
                                    u16 idxR = VexComp_allocReg(lo, i64Ty, false);
                                    VexCompInstr ci;
                                    memset(&ci, 0, sizeof(ci));
                                    ci.op = (u8) VEX_OP_CONST_I64;
                                    ci.dst = idxR;
                                    ci.imm = (i64) (byteOff + bi);
                                    VexComp_emit(lo, ci);
                                    u16 bR = VexComp_allocReg(lo, u8Ty, false);
                                    VexCompInstr ig;
                                    memset(&ig, 0, sizeof(ig));
                                    ig.op = (u8) VEX_OP_INDEX_GET;
                                    ig.dst = bR;
                                    ig.a = (*pLoc).reg;
                                    ig.b = idxR;
                                    VexComp_emit(lo, ig);
                                    u16 wideR = VexComp_allocReg(lo, u64Ty, false);
                                    VexCompInstr wc;
                                    memset(&wc, 0, sizeof(wc));
                                    wc.op = (u8) VEX_OP_CAST;
                                    wc.dst = wideR;
                                    wc.a = bR;
                                    wc.b = u64Ty;
                                    VexComp_emit(lo, wc);
                                    if (bi > 0u) {
                                        u16 shAmt = VexComp_allocReg(lo, u64Ty, false);
                                        VexCompInstr cs;
                                        memset(&cs, 0, sizeof(cs));
                                        cs.op = (u8) VEX_OP_CONST_I64;
                                        cs.dst = shAmt;
                                        cs.imm = (i64) (bi * 8u);
                                        VexComp_emit(lo, cs);
                                        u16 shR = VexComp_allocReg(lo, u64Ty, false);
                                        VexCompInstr sh;
                                        memset(&sh, 0, sizeof(sh));
                                        sh.op = (u8) VEX_OP_SHL;
                                        sh.dst = shR;
                                        sh.a = wideR;
                                        sh.b = shAmt;
                                        VexComp_emit(lo, sh);
                                        wideR = shR;
                                    }
                                    u16 nextAcc = VexComp_allocReg(lo, u64Ty, false);
                                    VexCompInstr orIns;
                                    memset(&orIns, 0, sizeof(orIns));
                                    orIns.op = (u8) VEX_OP_BOR;
                                    orIns.dst = nextAcc;
                                    orIns.a = accR;
                                    orIns.b = wideR;
                                    VexComp_emit(lo, orIns);
                                    accR = nextAcc;
                                }
                                u16 dstTy = VexComp_internType(lo, fty);
                                if (VexStr_equalsC(fty, "f32") || VexStr_equalsC(fty, "float")) {
                                    u16 u32Ty = VexComp_internType(lo, VexStr_fromC("u32"));
                                    u16 r32 = VexComp_allocReg(lo, u32Ty, false);
                                    VexCompInstr c32;
                                    memset(&c32, 0, sizeof(c32));
                                    c32.op = (u8) VEX_OP_CAST;
                                    c32.dst = r32;
                                    c32.a = accR;
                                    c32.b = u32Ty;
                                    VexComp_emit(lo, c32);
                                    u16 fr = VexComp_allocReg(lo, dstTy, false);
                                    VexCompInstr bc;
                                    memset(&bc, 0, sizeof(bc));
                                    bc.op = (u8) VEX_OP_BITCAST;
                                    bc.dst = fr;
                                    bc.a = r32;
                                    bc.b = dstTy;
                                    VexComp_emit(lo, bc);
                                    return fr;
                                }
                                if (VexStr_equalsC(fty, "f64") || VexStr_equalsC(fty, "d64") || VexStr_equalsC(fty, "double")) {
                                    u16 fr = VexComp_allocReg(lo, dstTy, false);
                                    VexCompInstr bc;
                                    memset(&bc, 0, sizeof(bc));
                                    bc.op = (u8) VEX_OP_BITCAST;
                                    bc.dst = fr;
                                    bc.a = accR;
                                    bc.b = dstTy;
                                    VexComp_emit(lo, bc);
                                    return fr;
                                }
                                u16 resR = VexComp_allocReg(lo, dstTy, false);
                                VexCompInstr fc;
                                memset(&fc, 0, sizeof(fc));
                                fc.op = (u8) VEX_OP_CAST;
                                fc.dst = resR;
                                fc.a = accR;
                                fc.b = dstTy;
                                VexComp_emit(lo, fc);
                                return resR;
                            }
                            byteOff = byteOff + fsz;
                        }
                    }
                    if (pLoc && (*pLoc).paramDeclName.len > 0u && (*pLoc).paramVariant.len > 0u) {
                        readonly VexParamDecl *vpd = vex_overseer_find_param_decl((*lo).ov, (*lo).file, (*pLoc).paramDeclName, nullptr);
                        readonly VexParamVariant *vpv = vpd ? vex_overseer_find_param_variant(vpd, (*pLoc).paramVariant, nullptr) : nullptr;
                        if (vpv && (*vpv).hasPayload && VexStr_equals((*vpv).payloadField, fieldName)) {
                            u16 rawR = VexComp_allocReg(lo, VexComp_internType(lo, VexStr_fromC("u64")), false);
                            VexCompInstr re;
                            memset(&re, 0, sizeof(re));
                            re.op = (u8) VEX_OP_RANGE_END;
                            re.dst = rawR;
                            re.a = (*pLoc).reg;
                            VexComp_emit(lo, re);
                            u16 dstTy = VexComp_internType(lo, (*vpv).payloadType);
                            if (VexStr_equalsC((*vpv).payloadType, "f64") || VexStr_equalsC((*vpv).payloadType, "double") ||
                                VexStr_equalsC((*vpv).payloadType, "f32") || VexStr_equalsC((*vpv).payloadType, "float")) {
                                u16 fr = VexComp_allocReg(lo, dstTy, false);
                                VexCompInstr bc;
                                memset(&bc, 0, sizeof(bc));
                                bc.op = (u8) VEX_OP_BITCAST;
                                bc.dst = fr;
                                bc.a = rawR;
                                VexComp_emit(lo, bc);
                                return fr;
                            }
                            u16 cr = VexComp_allocReg(lo, dstTy, false);
                            VexCompInstr cv;
                            memset(&cv, 0, sizeof(cv));
                            cv.op = (u8) VEX_OP_CAST;
                            cv.dst = cr;
                            cv.a = rawR;
                            VexComp_emit(lo, cv);
                            return cr;
                        }
                    }
                }
                i64 enumVal = 0;
                if (VexComp_findEnumVariant((*lo).ov, (*lo).file, (*obj).as.lit, fieldName, &enumVal)) {
                    u16 r = VexComp_allocReg(lo, i64Ty, false);
                    VexCompInstr ci;
                    memset(&ci, 0, sizeof(ci));
                    ci.op = (u8) VEX_OP_CONST_I64;
                    ci.dst = r;
                    ci.imm = enumVal;
                    VexComp_emit(lo, ci);
                    return r;
                }
                u16 mvIdx = 0u;
                if (VexStr_equals((*obj).as.lit, (*(*lo).file).className) &&
                    VexComp_findModVarIdx((*lo).file, fieldName, &mvIdx)) {
                    readonly VexModuleVar *mv = &(*(*lo).file).modVars[mvIdx];
                    VexStr mvTy;
                    bool mvIsSlice = false;
                    VexComp_unwrapArrayType((*mv).typeName, (*mv).genericArgs, (*mv).genericArgCount,
                                            (*mv).isSlice, &mvTy, &mvIsSlice);
                    u16 rty = VexComp_internType(lo, mvTy);
                    u16 r = VexComp_allocRegEx(lo, rty, mvIsSlice ? rty : 0u, 0u, mvIsSlice);
                    VexCompInstr gm;
                    memset(&gm, 0, sizeof(gm));
                    gm.op = (u8) VEX_OP_GET_MODVAR;
                    gm.dst = r;
                    gm.a = mvIdx;
                    VexComp_emit(lo, gm);
                    return r;
                }
                if ((*lo).ov) {
                    readonly VexFile *tcls = vex_overseer_find_class((*lo).ov, (*obj).as.lit);
                    u16 extMvIdx = 0u;
                    if (tcls && VexComp_findModVarIdx(tcls, fieldName, &extMvIdx)) {
                        readonly VexModuleVar *emv = &(*tcls).modVars[extMvIdx];
                        u16 rty = VexComp_internType(lo, (*emv).typeName);
                        if (VexStr_equalsC((*tcls).className, "System") &&
                            VexStr_equalsC(fieldName, "lineSeparator")) {
                            u16 r = VexComp_allocReg(lo, rty, false);
                            VexCompInstr cs;
                            memset(&cs, 0, sizeof(cs));
                            cs.op = (u8) VEX_OP_CONST_STR;
                            cs.dst = r;
                            cs.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("\n"), 0u, 0u, 0u);
                            VexComp_emit(lo, cs);
                            return r;
                        }
                        if (VexStr_equalsC((*tcls).className, "File") &&
                            (VexStr_equalsC(fieldName, "separator") ||
                             VexStr_equalsC(fieldName, "pathSeparator"))) {
                            u8 chByte = VexStr_equalsC(fieldName, "separator") ? (u8) '/' : (u8) ':';
                            u16 oneR = VexComp_allocReg(lo, i64Ty, false);
                            VexCompInstr c1;
                            memset(&c1, 0, sizeof(c1));
                            c1.op = (u8) VEX_OP_CONST_I64;
                            c1.dst = oneR;
                            c1.imm = 1;
                            VexComp_emit(lo, c1);
                            u16 slR = VexComp_allocRegEx(lo, rty, rty, (u8) VEX_CREG_SLICE, true);
                            VexCompInstr as;
                            memset(&as, 0, sizeof(as));
                            as.op = (u8) VEX_OP_ALLOC_SLICE;
                            as.dst = slR;
                            as.a = rty;
                            as.b = oneR;
                            as.c = 1u;
                            VexComp_emit(lo, as);
                            u16 idxR = VexComp_allocReg(lo, i64Ty, false);
                            VexCompInstr c0;
                            memset(&c0, 0, sizeof(c0));
                            c0.op = (u8) VEX_OP_CONST_I64;
                            c0.dst = idxR;
                            c0.imm = 0;
                            VexComp_emit(lo, c0);
                            u16 valR = VexComp_allocReg(lo, rty, false);
                            VexCompInstr cv;
                            memset(&cv, 0, sizeof(cv));
                            cv.op = (u8) VEX_OP_CONST_I64;
                            cv.dst = valR;
                            cv.imm = (i64) chByte;
                            VexComp_emit(lo, cv);
                            VexCompInstr iset;
                            memset(&iset, 0, sizeof(iset));
                            iset.op = (u8) VEX_OP_INDEX_SET;
                            iset.flags = (u8) VEX_CIFLAG_PROVED_BOUNDS;
                            iset.dst = slR;
                            iset.a = idxR;
                            iset.b = valR;
                            iset.c = 1u;
                            VexComp_emit(lo, iset);
                            return slR;
                        }
                        if ((*emv).init && ((*emv).isSlice || VexStr_equalsC((*emv).typeName, "string"))) {
                            return VexComp_lowerExpr(lo, (*emv).init, rty);
                        }
                        u16 r = VexComp_allocReg(lo, rty, (*emv).isSlice);
                        VexCompInstr ci;
                        memset(&ci, 0, sizeof(ci));
                        ci.op = (u8) VEX_OP_CONST_I64;
                        ci.dst = r;
                        ci.imm = VexComp_evalConstInit((*emv).init);
                        VexComp_emit(lo, ci);
                        return r;
                    }
                }
            } else if (obj && (*obj).kind == VEX_EXPR_MEMBER &&
                       (*obj).as.member.object &&
                       (*(*obj).as.member.object).kind == VEX_EXPR_IDENT &&
                       (*lo).ov) {
                VexStr outerName = (*(*obj).as.member.object).as.lit;
                VexStr enumName = (*obj).as.member.field;
                readonly VexFile *outerCls = vex_overseer_find_class((*lo).ov, outerName);
                i64 enumVal = 0;
                bool foundNested = false;
                if (outerCls &&
                    VexComp_findEnumVariant(nullptr, outerCls, enumName, fieldName, &enumVal)) {
                    foundNested = true;
                } else {
                    readonly VexFile *innerCls = vex_overseer_find_class((*lo).ov, enumName);
                    if (innerCls &&
                        (*innerCls).outerClassName.len > 0u &&
                        VexStr_equals((*innerCls).outerClassName, outerName) &&
                        VexComp_findEnumVariant(nullptr, innerCls, enumName, fieldName, &enumVal)) {
                        foundNested = true;
                    }
                }
                if (foundNested) {
                    u16 r = VexComp_allocReg(lo, i64Ty, false);
                    VexCompInstr ci;
                    memset(&ci, 0, sizeof(ci));
                    ci.op = (u8) VEX_OP_CONST_I64;
                    ci.dst = r;
                    ci.imm = enumVal;
                    VexComp_emit(lo, ci);
                    return r;
                }
            }
            u16 objReg = VexComp_lowerExpr(lo, obj, 0xFFFFu);
            VexStr objTyName = (*(*lo).unit).names[(*lo).regTypes[objReg].typeIdx].text;
            if (!(*lo).regTypes[objReg].isSlice && VexStr_equalsC(objTyName, "range")) {
                if (VexStr_equalsC(fieldName, "start")) {
                    u16 r = VexComp_allocReg(lo, i64Ty, false);
                    VexCompInstr rs;
                    memset(&rs, 0, sizeof(rs));
                    rs.op = (u8) VEX_OP_RANGE_START;
                    rs.dst = r;
                    rs.a = objReg;
                    VexComp_emit(lo, rs);
                    return r;
                }
                if (VexStr_equalsC(fieldName, "end")) {
                    u16 r = VexComp_allocReg(lo, i64Ty, false);
                    VexCompInstr re;
                    memset(&re, 0, sizeof(re));
                    re.op = (u8) VEX_OP_RANGE_END;
                    re.dst = r;
                    re.a = objReg;
                    VexComp_emit(lo, re);
                    return r;
                }
                if (VexStr_equalsC(fieldName, "len")) {
                    u16 sReg = VexComp_allocReg(lo, i64Ty, false);
                    VexCompInstr rs;
                    memset(&rs, 0, sizeof(rs));
                    rs.op = (u8) VEX_OP_RANGE_START;
                    rs.dst = sReg;
                    rs.a = objReg;
                    VexComp_emit(lo, rs);
                    u16 eReg = VexComp_allocReg(lo, i64Ty, false);
                    VexCompInstr re;
                    memset(&re, 0, sizeof(re));
                    re.op = (u8) VEX_OP_RANGE_END;
                    re.dst = eReg;
                    re.a = objReg;
                    VexComp_emit(lo, re);
                    u16 r = VexComp_allocReg(lo, VexComp_internType(lo, VexStr_fromC("bytes")), false);
                    VexCompInstr sb;
                    memset(&sb, 0, sizeof(sb));
                    sb.op = (u8) VEX_OP_SUB;
                    sb.dst = r;
                    sb.a = eReg;
                    sb.b = sReg;
                    VexComp_emit(lo, sb);
                    return r;
                }
            }
            if ((VexStr_equalsC(fieldName, "len") || VexStr_equalsC(fieldName, "length")) &&
                ((*lo).regTypes[objReg].isSlice || VexStr_equalsC(objTyName, "string") ||
                 vex_prim_is_varutf8(objTyName, nullptr) ||
                 VexStr_equalsC(objTyName, "array"))) {
                u16 r = VexComp_allocReg(lo, i64Ty, false);
                VexCompInstr sl;
                memset(&sl, 0, sizeof(sl));
                sl.op = (u8) VEX_OP_SLICE_LEN;
                sl.dst = r;
                sl.a = objReg;
                VexComp_emit(lo, sl);
                return r;
            }
            if (VexStr_equalsC(fieldName, "range") &&
                ((*lo).regTypes[objReg].isSlice || VexStr_equalsC(objTyName, "string") ||
                 vex_prim_is_varutf8(objTyName, nullptr) ||
                 VexStr_equalsC(objTyName, "array"))) {
                u16 zeroReg = VexComp_allocReg(lo, i64Ty, false);
                VexCompInstr cz;
                memset(&cz, 0, sizeof(cz));
                cz.op = (u8) VEX_OP_CONST_I64;
                cz.dst = zeroReg;
                cz.imm = 0;
                VexComp_emit(lo, cz);
                u16 lenReg = VexComp_allocReg(lo, i64Ty, false);
                VexCompInstr sl;
                memset(&sl, 0, sizeof(sl));
                sl.op = (u8) VEX_OP_SLICE_LEN;
                sl.dst = lenReg;
                sl.a = objReg;
                VexComp_emit(lo, sl);
                u16 rTy = VexComp_internType(lo, VexStr_fromC("range"));
                u16 r = VexComp_allocReg(lo, rTy, false);
                VexCompInstr rm;
                memset(&rm, 0, sizeof(rm));
                rm.op = (u8) VEX_OP_RANGE_MAKE;
                rm.dst = r;
                rm.a = zeroReg;
                rm.b = lenReg;
                VexComp_emit(lo, rm);
                return r;
            }
            u32 varUtfCap = 0u;
            if (VexStr_equalsC(fieldName, "size") &&
                !(*lo).regTypes[objReg].isSlice && vex_prim_is_varutf8(objTyName, &varUtfCap)) {
                u16 bytesTy = VexComp_internType(lo, VexStr_fromC("bytes"));
                u16 r = VexComp_allocReg(lo, bytesTy, false);
                VexCompInstr ci;
                memset(&ci, 0, sizeof(ci));
                ci.op = (u8) VEX_OP_CONST_I64;
                ci.dst = r;
                ci.imm = (i64) varUtfCap;
                VexComp_emit(lo, ci);
                return r;
            }
            if (!(*lo).regTypes[objReg].isSlice && VexStr_equalsC(objTyName, "rgba8") &&
                (VexStr_equalsC(fieldName, "r") || VexStr_equalsC(fieldName, "g") ||
                 VexStr_equalsC(fieldName, "b") || VexStr_equalsC(fieldName, "a"))) {
                u32 sh = 0u;
                if (VexStr_equalsC(fieldName, "r")) {
                    sh = 24u;
                } else if (VexStr_equalsC(fieldName, "g")) {
                    sh = 16u;
                } else if (VexStr_equalsC(fieldName, "b")) {
                    sh = 8u;
                }
                u16 u32Ty = VexComp_internType(lo, VexStr_fromC("u32"));
                u16 u8Ty = VexComp_internType(lo, VexStr_fromC("u8"));
                u16 cur = objReg;
                if (sh > 0u) {
                    u16 shAmt = VexComp_allocReg(lo, u32Ty, false);
                    VexCompInstr cSh;
                    memset(&cSh, 0, sizeof(cSh));
                    cSh.op = (u8) VEX_OP_CONST_I64;
                    cSh.dst = shAmt;
                    cSh.imm = (i64) sh;
                    VexComp_emit(lo, cSh);
                    u16 shifted = VexComp_allocReg(lo, u32Ty, false);
                    VexCompInstr sIns;
                    memset(&sIns, 0, sizeof(sIns));
                    sIns.op = (u8) VEX_OP_SHR;
                    sIns.flags = (u8) VEX_CIFLAG_PROVED_SHIFT;
                    sIns.dst = shifted;
                    sIns.a = objReg;
                    sIns.b = shAmt;
                    VexComp_emit(lo, sIns);
                    cur = shifted;
                }
                u16 maskR = VexComp_allocReg(lo, u32Ty, false);
                VexCompInstr cMask;
                memset(&cMask, 0, sizeof(cMask));
                cMask.op = (u8) VEX_OP_CONST_I64;
                cMask.dst = maskR;
                cMask.imm = 255;
                VexComp_emit(lo, cMask);
                u16 resR = VexComp_allocReg(lo, u8Ty, false);
                VexCompInstr bIns;
                memset(&bIns, 0, sizeof(bIns));
                bIns.op = (u8) VEX_OP_BAND;
                bIns.dst = resR;
                bIns.a = cur;
                bIns.b = maskR;
                VexComp_emit(lo, bIns);
                return resR;
            }
            if (VexStr_equalsC(fieldName, "size") &&
                !(*lo).regTypes[objReg].isSlice && VexStr_equalsC(objTyName, "string")) {
                VexCompInstr a0;
                memset(&a0, 0, sizeof(a0));
                a0.op = (u8) VEX_OP_ARG;
                a0.dst = 0u;
                a0.a = objReg;
                VexComp_emit(lo, a0);
                u16 bytesTy = VexComp_internType(lo, VexStr_fromC("bytes"));
                u16 r = VexComp_allocReg(lo, bytesTy, false);
                VexCompInstr sc;
                memset(&sc, 0, sizeof(sc));
                sc.op = (u8) VEX_OP_CALL_BUILTIN;
                sc.dst = r;
                sc.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("String"), 0u, 0u, 0u);
                sc.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("size"), 0u, 0u, 0u);
                sc.d = 1u;
                VexComp_emit(lo, sc);
                return r;
            }
            u16 fldIdx = VexComp_internName(lo, (u8) VEX_CNAME_STR, fieldName, 0u, 0u, 0u);
            u32 off = 0u;
            u32 fsz = 8u;
            bool isH = false;
            VexStr clsName = VexComp_regTypeName(lo, objReg);
            VexStr lookupCls = clsName;
            if (VexStr_equalsC(clsName, "vec2")) {
                lookupCls = VexStr_fromC("Vec2");
            } else if (VexStr_equalsC(clsName, "vec3")) {
                lookupCls = VexStr_fromC("Vec3");
            } else if (VexStr_equalsC(clsName, "vec4")) {
                lookupCls = VexStr_fromC("Vec4");
            } else if (VexStr_equalsC(clsName, "mat2")) {
                lookupCls = VexStr_fromC("Mat2");
            } else if (VexStr_equalsC(clsName, "mat3")) {
                lookupCls = VexStr_fromC("Mat3");
            } else if (VexStr_equalsC(clsName, "mat4")) {
                lookupCls = VexStr_fromC("Mat4");
            } else if (VexStr_equalsC(clsName, "rect")) {
                lookupCls = VexStr_fromC("Rect");
            }
            (discard) VexComp_findFieldInfo(lo, lookupCls, fieldName, &off, &fsz, &isH);
            u16 rty = (hintTypeIdx != 0xFFFFu && hintTypeIdx != voidTy) ? hintTypeIdx : i64Ty;
            bool rSlice = false;
            readonly VexFile *fcls = (lookupCls.len > 0u && (*lo).ov)
                                         ? vex_overseer_find_class((*lo).ov, lookupCls)
                                         : nullptr;
            if (!fcls && (*lo).file && VexStr_equals(lookupCls, (*(*lo).file).className)) {
                fcls = (*lo).file;
            }
            readonly VexFile *fwalk = fcls;
            bool ffound = false;
            for (u32 hop = 0u; fwalk && hop < 16u && !ffound; hop = hop + 1u) {
                for (bytes fi = 0u; fi < (*fwalk).fieldCount; fi = fi + 1u) {
                    if (VexStr_equals((*fwalk).fields[fi].name, fieldName)) {
                        VexStr fty;
                        VexComp_unwrapArrayType((*fwalk).fields[fi].typeName, (*fwalk).fields[fi].genericArgs,
                                                (*fwalk).fields[fi].genericArgCount, (*fwalk).fields[fi].isSlice,
                                                &fty, &rSlice);
                        if (VexStr_equalsC(fty, "T") && !rSlice) {
                            u16 ety = (*lo).regTypes[objReg].elemTypeIdx;
                            if (ety != 0u && ety != 0xFFFFu && ety != voidTy) {
                                rty = ety;
                            } else if (VexStr_equalsC((*fwalk).className, "Vec2") ||
                                       VexStr_equalsC((*fwalk).className, "Vec3") ||
                                       VexStr_equalsC((*fwalk).className, "Vec4") ||
                                       VexStr_equalsC((*fwalk).className, "Mat2") ||
                                       VexStr_equalsC((*fwalk).className, "Mat3") ||
                                       VexStr_equalsC((*fwalk).className, "Mat4") ||
                                       VexStr_equalsC((*fwalk).className, "Rect")) {
                                rty = VexComp_internType(lo, VexStr_fromC("f64"));
                            } else {
                                rty = VexComp_internType(lo, fty);
                            }
                        } else {
                            rty = VexComp_internType(lo, fty);
                        }
                        ffound = true;
                        break;
                    }
                }
                if (!ffound && (*fwalk).parentName.len > 0u && (*lo).ov) {
                    fwalk = vex_overseer_find_class((*lo).ov, (*fwalk).parentName);
                } else {
                    fwalk = nullptr;
                }
            }
            if (!ffound &&
                (VexStr_equalsC(lookupCls, "Vec2") || VexStr_equalsC(lookupCls, "Vec3") ||
                 VexStr_equalsC(lookupCls, "Vec4") || VexStr_equalsC(lookupCls, "Rect")) &&
                (VexStr_equalsC(fieldName, "x") || VexStr_equalsC(fieldName, "y") ||
                 VexStr_equalsC(fieldName, "z") || VexStr_equalsC(fieldName, "w") ||
                 VexStr_equalsC(fieldName, "h"))) {
                u16 ety = (*lo).regTypes[objReg].elemTypeIdx;
                if (ety != 0u && ety != 0xFFFFu && ety != voidTy) {
                    rty = ety;
                } else {
                    rty = VexComp_internType(lo, VexStr_fromC("f64"));
                }
            }
            u16 r = rSlice
                        ? VexComp_allocRegEx(lo, rty, rty, (u8) VEX_CREG_SLICE, true)
                        : VexComp_allocReg(lo, rty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_GET_FIELD;
            ins.flags = VexComp_proofFlags(lo, e, VEX_CHECK_LIVE, (u8) VEX_CIFLAG_PROVED_LIVE);
            ins.dst = r;
            ins.a = objReg;
            ins.b = fldIdx;
            ins.c = (u16) fsz;
            ins.d = isH ? 1u : 0u;
            ins.imm = (i64) off;
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_INDEX: {
            readonly VexExpr *obj = (*e).as.index.object;
            u16 objReg = VexComp_lowerExpr(lo, obj, 0xFFFFu);
            VexStr elemName = VexComp_regTypeName(lo, objReg);
            bool isStrObj = objReg < (*lo).regCount && !(*lo).regTypes[objReg].isSlice &&
                            (VexStr_equalsC(elemName, "string") || VexStr_equalsC(elemName, "str"));
            bool isScalarBitObj = objReg < (*lo).regCount && !(*lo).regTypes[objReg].isSlice &&
                                  !isStrObj && VexComp_scalarBitLaneBits(elemName) > 0u;
            u16 idxHint = 0xFFFFu;
            if ((*e).as.index.index && (*(*e).as.index.index).kind == VEX_EXPR_VIEW_LIT &&
                (*(*e).as.index.index).as.viewLit.itemCount == 2u) {
                idxHint = VexComp_internType(lo, VexStr_fromC("range"));
            }
            bytes savedLocals = (*lo).localCount;
            VexStr inferredLaneTy = VexStr_fromC("bit1");
            if (isScalarBitObj && idxHint == 0xFFFFu) {
                u32 baseBits = VexComp_scalarBitLaneBits(elemName);
                inferredLaneTy = VexComp_inferredBitLaneType(lo, hintTypeIdx, baseBits);
                u32 laneW = VexComp_bitLaneWidth(inferredLaneTy);
                if (laneW == 0u || laneW > baseBits || (baseBits % laneW) != 0u) {
                    laneW = 1u;
                    inferredLaneTy = VexStr_fromC("bit1");
                }
                u32 lanes = baseBits / laneW;
                u16 lastReg = VexComp_allocReg(lo, i64Ty, false);
                VexCompInstr lc;
                memset(&lc, 0, sizeof(lc));
                lc.op = (u8) VEX_OP_CONST_I64;
                lc.dst = lastReg;
                lc.imm = (i64) (lanes - 1u);
                VexComp_emit(lo, lc);
                VexComp_pushLocalEx(lo, VexStr_fromC("last"), lastReg, i64Ty, 0u, 0u, false);
            }
            u16 idxReg = VexComp_lowerExpr(lo, (*e).as.index.index, idxHint);
            (*lo).localCount = savedLocals;
            VexStr idxName = VexComp_regTypeName(lo, idxReg);
            bool idxIsRange = idxReg < (*lo).regCount && !(*lo).regTypes[idxReg].isSlice &&
                              VexStr_equalsC(idxName, "range");
            if (idxIsRange) {
                u16 sReg = VexComp_allocReg(lo, i64Ty, false);
                VexCompInstr rs;
                memset(&rs, 0, sizeof(rs));
                rs.op = (u8) VEX_OP_RANGE_START;
                rs.dst = sReg;
                rs.a = idxReg;
                VexComp_emit(lo, rs);
                u16 eReg = VexComp_allocReg(lo, i64Ty, false);
                VexCompInstr re;
                memset(&re, 0, sizeof(re));
                re.op = (u8) VEX_OP_RANGE_END;
                re.dst = eReg;
                re.a = idxReg;
                VexComp_emit(lo, re);
                if (isStrObj || (objReg < (*lo).regCount && (*lo).regTypes[objReg].isSlice)) {
                    u16 elemSz = isStrObj ? 1u : (u16) VexComp_typeByteSize((*lo).ov, elemName);
                    u16 rty = (*lo).regTypes[objReg].typeIdx;
                    u16 r = isStrObj
                                ? VexComp_allocReg(lo, rty, false)
                                : VexComp_allocRegEx(lo, rty, rty, (u8) VEX_CREG_SLICE, true);
                    VexCompInstr ss;
                    memset(&ss, 0, sizeof(ss));
                    ss.op = (u8) VEX_OP_SLICE_SUB;
                    ss.flags = VexComp_proofFlags(lo, e, VEX_CHECK_SLICE, (u8) VEX_CIFLAG_PROVED_SLICE);
                    ss.dst = r;
                    ss.a = objReg;
                    ss.b = sReg;
                    ss.c = eReg;
                    ss.d = elemSz;
                    VexComp_emit(lo, ss);
                    return r;
                }
                u32 bw = vex_prim_int_bit_width(elemName);
                if (bw == 0u) {
                    bw = 64u;
                }
                u16 rty = (*lo).regTypes[objReg].typeIdx;
                u16 r = VexComp_allocReg(lo, rty, false);
                VexCompInstr bwIns;
                memset(&bwIns, 0, sizeof(bwIns));
                bwIns.op = (u8) VEX_OP_BIT_WINDOW;
                bwIns.flags = VexComp_proofFlags(lo, e, VEX_CHECK_BOUNDS, (u8) VEX_CIFLAG_PROVED_BOUNDS);
                bwIns.dst = r;
                bwIns.a = objReg;
                bwIns.b = sReg;
                bwIns.c = eReg;
                bwIns.d = (u16) bw;
                VexComp_emit(lo, bwIns);
                return r;
            }
            if (isScalarBitObj) {
                u16 laneReg = VexComp_emitScalarBitLaneFromRegs(lo, objReg, (*e).as.index.index, idxReg,
                                                                inferredLaneTy);
                if (hintTypeIdx != 0xFFFFu && hintTypeIdx < (*(*lo).unit).nameCount) {
                    VexStr hty = (*(*lo).unit).names[hintTypeIdx].text;
                    if (VexStr_equalsC(hty, "f16") || VexStr_equalsC(hty, "b16") ||
                        VexStr_equalsC(hty, "f32") || VexStr_equalsC(hty, "f64") ||
                        VexStr_equalsC(hty, "i8") || VexStr_equalsC(hty, "i16") ||
                        VexStr_equalsC(hty, "i32") || VexStr_equalsC(hty, "i64")) {
                        u16 bcReg = VexComp_allocReg(lo, hintTypeIdx, false);
                        VexCompInstr bc;
                        memset(&bc, 0, sizeof(bc));
                        bc.op = (u8) VEX_OP_BITCAST;
                        bc.dst = bcReg;
                        bc.a = laneReg;
                        bc.b = hintTypeIdx;
                        VexComp_emit(lo, bc);
                        return bcReg;
                    }
                }
                return laneReg;
            }
            bool isVecObj = VexStr_equalsC(elemName, "vec2") || VexStr_equalsC(elemName, "vec3") ||
                            VexStr_equalsC(elemName, "vec4") || VexStr_equalsC(elemName, "Vec2") ||
                            VexStr_equalsC(elemName, "Vec3") || VexStr_equalsC(elemName, "Vec4");
            u16 elemSz = isStrObj ? 1u : (isVecObj ? 8u : (u16) VexComp_typeByteSize((*lo).ov, elemName));
            u16 rty = (*lo).regTypes[objReg].typeIdx;
            if (isStrObj) {
                rty = VexComp_internType(lo, VexStr_fromC("utf8"));
            } else if (isVecObj) {
                rty = (*lo).regTypes[objReg].elemTypeIdx != 0u
                          ? (*lo).regTypes[objReg].elemTypeIdx
                          : VexComp_internType(lo, VexStr_fromC("f32"));
            }
            u16 r = 0u;
            if (elemName.len > 6u && memcmp(elemName.data, "array_", 6u) == 0) {
                VexStr innerElem = VexStr_fromParts(elemName.data + 6u, elemName.len - 6u);
                u16 innerTy = VexComp_internType(lo, innerElem);
                r = VexComp_allocRegEx(lo, innerTy, innerTy, (u8) VEX_CREG_SLICE, true);
            } else {
                r = VexComp_allocReg(lo, rty, false);
            }
            VexCompInstr ig;
            memset(&ig, 0, sizeof(ig));
            ig.op = (u8) VEX_OP_INDEX_GET;
            ig.flags = VexComp_proofFlags(lo, e, VEX_CHECK_BOUNDS, (u8) VEX_CIFLAG_PROVED_BOUNDS);
            ig.dst = r;
            ig.a = objReg;
            ig.b = idxReg;
            ig.c = elemSz;
            VexComp_emit(lo, ig);
            return r;
        }
        case VEX_EXPR_SLICE: {
            u16 objReg = VexComp_lowerExpr(lo, (*e).as.slice.object, 0xFFFFu);
            u16 startReg = VexComp_lowerExpr(lo, (*e).as.slice.start, i64Ty);
            u16 endReg = VexComp_lowerExpr(lo, (*e).as.slice.end, i64Ty);
            VexStr elemName = VexComp_regTypeName(lo, objReg);
            bool isStrObj = objReg < (*lo).regCount && !(*lo).regTypes[objReg].isSlice &&
                            (VexStr_equalsC(elemName, "string") || VexStr_equalsC(elemName, "str"));
            if (!isStrObj && !(objReg < (*lo).regCount && (*lo).regTypes[objReg].isSlice)) {
                u32 bw = vex_prim_int_bit_width(elemName);
                if (bw == 0u) {
                    bw = 64u;
                }
                u16 r = VexComp_allocReg(lo, (*lo).regTypes[objReg].typeIdx, false);
                VexCompInstr bwIn;
                memset(&bwIn, 0, sizeof(bwIn));
                bwIn.op = (u8) VEX_OP_BIT_WINDOW;
                bwIn.flags = VexComp_proofFlags(lo, e, VEX_CHECK_BOUNDS, (u8) VEX_CIFLAG_PROVED_BOUNDS);
                bwIn.dst = r;
                bwIn.a = objReg;
                bwIn.b = startReg;
                bwIn.c = endReg;
                bwIn.d = (u16) bw;
                VexComp_emit(lo, bwIn);
                return r;
            }
            u16 elemSz = isStrObj ? 1u : (u16) VexComp_typeByteSize((*lo).ov, elemName);
            u16 rty = (*lo).regTypes[objReg].typeIdx;
            u16 r = isStrObj
                        ? VexComp_allocReg(lo, rty, false)
                        : VexComp_allocRegEx(lo, rty, rty, (u8) VEX_CREG_SLICE, true);
            VexCompInstr ss;
            memset(&ss, 0, sizeof(ss));
            ss.op = (u8) VEX_OP_SLICE_SUB;
            ss.flags = VexComp_proofFlags(lo, e, VEX_CHECK_SLICE, (u8) VEX_CIFLAG_PROVED_SLICE);
            ss.dst = r;
            ss.a = objReg;
            ss.b = startReg;
            ss.c = endReg;
            ss.d = elemSz;
            VexComp_emit(lo, ss);
            return r;
        }
        case VEX_EXPR_UNARY: {
            if ((*e).as.unary.op == VEX_TOK_AMP) {
                return VexComp_emitAddressOf(lo, (*e).as.unary.operand);
            }
            if ((*e).as.unary.op == VEX_TOK_PLUS_PLUS || (*e).as.unary.op == VEX_TOK_MINUS_MINUS) {
                return VexComp_lowerIncDec(lo, (*e).as.unary.operand, (*e).as.unary.op, false);
            }
            u16 opReg = VexComp_lowerExpr(lo, (*e).as.unary.operand, hintTypeIdx);
            u16 rty = (*e).as.unary.op == VEX_TOK_BANG ? boolTy : (*lo).regTypes[opReg].typeIdx;
            u16 r = VexComp_allocReg(lo, rty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.dst = r;
            ins.a = opReg;
            if ((*e).as.unary.op == VEX_TOK_MINUS) {
                ins.op = (u8) VEX_OP_NEG;
            } else if ((*e).as.unary.op == VEX_TOK_BANG) {
                ins.op = (u8) VEX_OP_NOT;
            } else if ((*e).as.unary.op == VEX_TOK_TILDE) {
                ins.op = (u8) VEX_OP_BNOT;
            } else {
                ins.op = (u8) VEX_OP_MOV;
            }
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_POSTFIX: {
            if ((*e).as.postfix.op == VEX_TOK_PLUS_PLUS || (*e).as.postfix.op == VEX_TOK_MINUS_MINUS) {
                return VexComp_lowerIncDec(lo, (*e).as.postfix.operand, (*e).as.postfix.op, true);
            }
            if ((*e).as.postfix.op == VEX_TOK_QUESTION) {
                u16 okTy = i64Ty;
                bool okSl = false;
                VexComp_resolveTryExprOkType(lo, (*e).as.postfix.operand, hintTypeIdx, &okTy, &okSl);
                u16 tryReg = VexComp_lowerExpr(lo, (*e).as.postfix.operand, 0xFFFFu);
                u16 okReg = VexComp_allocReg(lo, boolTy, false);
                VexCompInstr gfOk;
                memset(&gfOk, 0, sizeof(gfOk));
                gfOk.op = (u8) VEX_OP_GET_FIELD;
                gfOk.dst = okReg;
                gfOk.a = tryReg;
                gfOk.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_try_ok"), 0u, 0u, 0u);
                gfOk.c = 1u;
                gfOk.d = 0u;
                gfOk.imm = 0;
                VexComp_emit(lo, gfOk);
                u16 errLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 okLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                VexCompInstr br;
                memset(&br, 0, sizeof(br));
                br.op = (u8) VEX_OP_BR_IF_FALSE;
                br.dst = errLbl;
                br.a = okReg;
                VexComp_emit(lo, br);
                VexCompInstr jmp;
                memset(&jmp, 0, sizeof(jmp));
                jmp.op = (u8) VEX_OP_JMP;
                jmp.dst = okLbl;
                VexComp_emit(lo, jmp);
                VexComp_emitLabel(lo, errLbl);
                VexComp_emitAutoDropsDownTo(lo, 0u, false);
                VexCompInstr ret;
                memset(&ret, 0, sizeof(ret));
                ret.op = (u8) VEX_OP_RET;
                ret.a = tryReg;
                VexComp_emit(lo, ret);
                VexComp_emitLabel(lo, okLbl);
                u32 okSz = VexComp_tryPayloadSize(lo, okTy, okSl);
                u16 valReg = VexComp_allocReg(lo, okTy, okSl);
                VexCompInstr gfVal;
                memset(&gfVal, 0, sizeof(gfVal));
                gfVal.op = (u8) VEX_OP_GET_FIELD;
                gfVal.dst = valReg;
                gfVal.a = tryReg;
                gfVal.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_try_val"), 0u, 0u, 0u);
                gfVal.c = (u16) okSz;
                gfVal.d = 0u;
                gfVal.imm = 8;
                VexComp_emit(lo, gfVal);
                return valReg;
            }
            return VexComp_lowerExpr(lo, (*e).as.postfix.operand, hintTypeIdx);
        }
        case VEX_EXPR_TERNARY: {
            u16 condReg = VexComp_lowerExpr(lo, (*e).as.ternary.cond, boolTy);
            u16 elseLbl = (*lo).nextLabel;
            (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
            u16 endLbl = (*lo).nextLabel;
            (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
            u16 rty = (hintTypeIdx != 0xFFFFu && hintTypeIdx != voidTy) ? hintTypeIdx : i64Ty;
            u16 res = VexComp_allocReg(lo, rty, false);
            VexCompInstr br;
            memset(&br, 0, sizeof(br));
            br.op = (u8) VEX_OP_BR_IF_FALSE;
            br.dst = elseLbl;
            br.a = condReg;
            VexComp_emit(lo, br);
            u16 tr = VexComp_lowerExpr(lo, (*e).as.ternary.thenExpr, hintTypeIdx);
            if ((hintTypeIdx == 0xFFFFu || hintTypeIdx == voidTy) && tr < (*lo).regCount && res < (*lo).regCount) {
                (*lo).regTypes[res] = (*lo).regTypes[tr];
            }
            VexCompInstr mt;
            memset(&mt, 0, sizeof(mt));
            mt.op = (u8) VEX_OP_MOV;
            mt.dst = res;
            mt.a = tr;
            VexComp_emit(lo, mt);
            VexCompInstr jmp;
            memset(&jmp, 0, sizeof(jmp));
            jmp.op = (u8) VEX_OP_JMP;
            jmp.dst = endLbl;
            VexComp_emit(lo, jmp);
            VexComp_emitLabel(lo, elseLbl);
            u16 er = VexComp_lowerExpr(lo, (*e).as.ternary.elseExpr, (*lo).regTypes[res].typeIdx);
            if ((hintTypeIdx == 0xFFFFu || hintTypeIdx == voidTy) && er < (*lo).regCount && res < (*lo).regCount &&
                ((*lo).regTypes[res].typeIdx == voidTy || (*lo).regTypes[res].typeIdx == i64Ty)) {
                if ((*lo).regTypes[er].isSlice || (*lo).regTypes[er].typeIdx != voidTy) {
                    (*lo).regTypes[res] = (*lo).regTypes[er];
                }
            }
            VexCompInstr me;
            memset(&me, 0, sizeof(me));
            me.op = (u8) VEX_OP_MOV;
            me.dst = res;
            me.a = er;
            VexComp_emit(lo, me);
            VexComp_emitLabel(lo, endLbl);
            return res;
        }
        case VEX_EXPR_CAST: {
            if (!(*e).as.cast.isDiscard && !(*e).as.cast.isSlice &&
                vex_prim_is_bits((*e).as.cast.typeName) &&
                (*e).as.cast.operand && (*(*e).as.cast.operand).kind == VEX_EXPR_INDEX) {
                readonly VexExpr *cIdxE = (*(*e).as.cast.operand).as.index.index;
                bool cIdxIsViewRange = cIdxE && (*cIdxE).kind == VEX_EXPR_VIEW_LIT &&
                                       (*cIdxE).as.viewLit.itemCount == 2u;
                bool cIdxIsRangeVar = false;
                if (!cIdxIsViewRange && cIdxE && (*cIdxE).kind == VEX_EXPR_IDENT) {
                    readonly VexCompLocal *rloc = VexComp_findLocal(lo, (*cIdxE).as.lit);
                    if (rloc && !(*rloc).isSlice && (*rloc).typeIdx < (*(*lo).unit).nameCount &&
                        VexStr_equalsC((*(*lo).unit).names[(*rloc).typeIdx].text, "range")) {
                        cIdxIsRangeVar = true;
                    }
                }
                if (!cIdxIsViewRange && !cIdxIsRangeVar) {
                    u16 baseReg = VexComp_lowerExpr(lo, (*(*e).as.cast.operand).as.index.object, 0xFFFFu);
                    VexStr baseTy = VexComp_regTypeName(lo, baseReg);
                    if (baseReg < (*lo).regCount && !(*lo).regTypes[baseReg].isSlice &&
                        VexComp_scalarBitLaneBits(baseTy) > 0u) {
                        return VexComp_emitScalarBitLaneFromRegs(lo, baseReg, cIdxE, 0xFFFFu,
                                                                 (*e).as.cast.typeName);
                    }
                }
            }
            u16 castHint = 0xFFFFu;
            if (!(*e).as.cast.isDiscard && !(*e).as.cast.isSlice && (*e).as.cast.typeName.len > 0u &&
                (*e).as.cast.operand && (*(*e).as.cast.operand).kind == VEX_EXPR_INDEX &&
                VexComp_scalarBitLaneBits((*e).as.cast.typeName) > 0u) {
                castHint = VexComp_internType(lo, (*e).as.cast.typeName);
            }
            u16 opReg = VexComp_lowerExpr(lo, (*e).as.cast.operand, castHint);
            if ((*e).as.cast.isDiscard || (*e).as.cast.typeName.len == 0u) {
                return opReg;
            }
            u16 dstTy = VexComp_internType(lo, (*e).as.cast.typeName);
            u16 r = VexComp_allocReg(lo, dstTy, (*e).as.cast.isSlice);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            VexStr srcTyName = (*(*lo).unit).names[(*lo).regTypes[opReg].typeIdx].text;
            ins.op = (vex_prim_is_bits((*e).as.cast.typeName) || vex_prim_is_bits(srcTyName))
                         ? (u8) VEX_OP_BITCAST
                         : (u8) VEX_OP_CAST;
            ins.dst = r;
            ins.a = opReg;
            ins.b = dstTy;
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_BINARY: {
            if ((*e).as.binary.op == VEX_TOK_STAR_STAR) {
                u16 lhs = VexComp_lowerExpr(lo, (*e).as.binary.left, 0xFFFFu);
                u16 rhs = VexComp_lowerExpr(lo, (*e).as.binary.right, 0xFFFFu);
                if (lhs < (*lo).regCount && (*lo).regTypes[lhs].typeIdx != f64Ty) {
                    u16 fl = VexComp_allocReg(lo, f64Ty, false);
                    VexCompInstr cl;
                    memset(&cl, 0, sizeof(cl));
                    cl.op = (u8) VEX_OP_CAST;
                    cl.dst = fl;
                    cl.a = lhs;
                    cl.b = f64Ty;
                    VexComp_emit(lo, cl);
                    lhs = fl;
                }
                if (rhs < (*lo).regCount && (*lo).regTypes[rhs].typeIdx != f64Ty) {
                    u16 fr = VexComp_allocReg(lo, f64Ty, false);
                    VexCompInstr cr;
                    memset(&cr, 0, sizeof(cr));
                    cr.op = (u8) VEX_OP_CAST;
                    cr.dst = fr;
                    cr.a = rhs;
                    cr.b = f64Ty;
                    VexComp_emit(lo, cr);
                    rhs = fr;
                }
                VexCompInstr a0;
                memset(&a0, 0, sizeof(a0));
                a0.op = (u8) VEX_OP_ARG;
                a0.dst = 0u;
                a0.a = lhs;
                VexComp_emit(lo, a0);
                VexCompInstr a1;
                memset(&a1, 0, sizeof(a1));
                a1.op = (u8) VEX_OP_ARG;
                a1.dst = 1u;
                a1.a = rhs;
                VexComp_emit(lo, a1);
                u16 res = VexComp_allocReg(lo, f64Ty, false);
                VexCompInstr pc;
                memset(&pc, 0, sizeof(pc));
                pc.op = (u8) VEX_OP_CALL_BUILTIN;
                pc.dst = res;
                pc.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("Math"), 0u, 0u, 0u);
                pc.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("pow"), 0u, 0u, 0u);
                pc.d = 2u;
                VexComp_emit(lo, pc);
                return res;
            }
            if ((*e).as.binary.op == VEX_TOK_AND) {
                u16 res = VexComp_allocReg(lo, boolTy, false);
                u16 falseLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 endLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 lr = VexComp_lowerExpr(lo, (*e).as.binary.left, boolTy);
                VexCompInstr br;
                memset(&br, 0, sizeof(br));
                br.op = (u8) VEX_OP_BR_IF_FALSE;
                br.dst = falseLbl;
                br.a = lr;
                VexComp_emit(lo, br);
                u16 rr = VexComp_lowerExpr(lo, (*e).as.binary.right, boolTy);
                VexCompInstr mv;
                memset(&mv, 0, sizeof(mv));
                mv.op = (u8) VEX_OP_MOV;
                mv.dst = res;
                mv.a = rr;
                VexComp_emit(lo, mv);
                VexCompInstr jmp;
                memset(&jmp, 0, sizeof(jmp));
                jmp.op = (u8) VEX_OP_JMP;
                jmp.dst = endLbl;
                VexComp_emit(lo, jmp);
                VexComp_emitLabel(lo, falseLbl);
                VexCompInstr cf;
                memset(&cf, 0, sizeof(cf));
                cf.op = (u8) VEX_OP_CONST_BOOL;
                cf.dst = res;
                cf.a = 0u;
                VexComp_emit(lo, cf);
                VexComp_emitLabel(lo, endLbl);
                return res;
            }
            if ((*e).as.binary.op == VEX_TOK_OR) {
                u16 res = VexComp_allocReg(lo, boolTy, false);
                u16 rhsLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 endLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 lr = VexComp_lowerExpr(lo, (*e).as.binary.left, boolTy);
                VexCompInstr br;
                memset(&br, 0, sizeof(br));
                br.op = (u8) VEX_OP_BR_IF_FALSE;
                br.dst = rhsLbl;
                br.a = lr;
                VexComp_emit(lo, br);
                VexCompInstr ct;
                memset(&ct, 0, sizeof(ct));
                ct.op = (u8) VEX_OP_CONST_BOOL;
                ct.dst = res;
                ct.a = 1u;
                VexComp_emit(lo, ct);
                VexCompInstr jmp;
                memset(&jmp, 0, sizeof(jmp));
                jmp.op = (u8) VEX_OP_JMP;
                jmp.dst = endLbl;
                VexComp_emit(lo, jmp);
                VexComp_emitLabel(lo, rhsLbl);
                u16 rr = VexComp_lowerExpr(lo, (*e).as.binary.right, boolTy);
                VexCompInstr mv;
                memset(&mv, 0, sizeof(mv));
                mv.op = (u8) VEX_OP_MOV;
                mv.dst = res;
                mv.a = rr;
                VexComp_emit(lo, mv);
                VexComp_emitLabel(lo, endLbl);
                return res;
            }
            u16 lr = VexComp_lowerExpr(lo, (*e).as.binary.left, hintTypeIdx);
            u16 rr = VexComp_lowerExpr(lo, (*e).as.binary.right, (*lo).regTypes[lr].typeIdx);
            u8 op = (u8) VEX_OP_ADD;
            u8 iflags = 0u;
            bool isCmp = false;
            switch ((*e).as.binary.op) {
                case VEX_TOK_PLUS:    op = (u8) VEX_OP_ADD; break;
                case VEX_TOK_MINUS:   op = (u8) VEX_OP_SUB; break;
                case VEX_TOK_STAR:    op = (u8) VEX_OP_MUL; break;
                case VEX_TOK_SLASH:
                    op = (u8) VEX_OP_DIV;
                    iflags = VexComp_proofFlags(lo, e, VEX_CHECK_DIV, (u8) VEX_CIFLAG_PROVED_DIV);
                    break;
                case VEX_TOK_PERCENT:
                    op = (u8) VEX_OP_MOD;
                    iflags = VexComp_proofFlags(lo, e, VEX_CHECK_DIV, (u8) VEX_CIFLAG_PROVED_DIV);
                    break;
                case VEX_TOK_AMP:     op = (u8) VEX_OP_BAND; break;
                case VEX_TOK_PIPE:    op = (u8) VEX_OP_BOR; break;
                case VEX_TOK_CARET:   op = (u8) VEX_OP_BXOR; break;
                case VEX_TOK_SHL:
                    op = (u8) VEX_OP_SHL;
                    iflags = VexComp_proofFlags(lo, e, VEX_CHECK_SHIFT, (u8) VEX_CIFLAG_PROVED_SHIFT);
                    break;
                case VEX_TOK_SHR:
                    op = (u8) VEX_OP_SHR;
                    iflags = VexComp_proofFlags(lo, e, VEX_CHECK_SHIFT, (u8) VEX_CIFLAG_PROVED_SHIFT);
                    break;
                case VEX_TOK_EQ:      op = (u8) VEX_OP_CMP_EQ; isCmp = true; break;
                case VEX_TOK_NEQ:     op = (u8) VEX_OP_CMP_NEQ; isCmp = true; break;
                case VEX_TOK_LT:      op = (u8) VEX_OP_CMP_LT; isCmp = true; break;
                case VEX_TOK_LTE:     op = (u8) VEX_OP_CMP_LTE; isCmp = true; break;
                case VEX_TOK_GT:      op = (u8) VEX_OP_CMP_GT; isCmp = true; break;
                case VEX_TOK_GTE:     op = (u8) VEX_OP_CMP_GTE; isCmp = true; break;
                default: break;
            }
            u16 rty = isCmp ? boolTy : (*lo).regTypes[lr].typeIdx;
            u16 rElem = 0u;
            if (!isCmp) {
                rElem = (*lo).regTypes[lr].elemTypeIdx != 0u
                            ? (*lo).regTypes[lr].elemTypeIdx
                            : (*lo).regTypes[rr].elemTypeIdx;
            }
            u16 r = VexComp_allocRegEx(lo, rty, rElem, 0u, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = op;
            ins.flags = iflags;
            ins.dst = r;
            ins.a = lr;
            ins.b = rr;
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_CALL: {
            readonly VexExpr *cal = (*e).as.call.callee;
            if (cal && (*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
                VexStr objName = (*(*cal).as.member.object).as.lit;
                VexStr methName = (*cal).as.member.field;
                if (VexStr_equalsC(objName, "StackFrame")) {
                    const char *traceExt = nullptr;
                    u16 traceRetTy = u32Ty;
                    if (VexStr_equalsC(methName, "traceDepth") && (*e).as.call.argCount == 0u) {
                        traceExt = "vex_trace_depth";
                        traceRetTy = u32Ty;
                    } else if (VexStr_equalsC(methName, "traceFile") && (*e).as.call.argCount == 1u) {
                        traceExt = "vex_trace_frame_file";
                        traceRetTy = strTy;
                    } else if (VexStr_equalsC(methName, "traceClass") && (*e).as.call.argCount == 1u) {
                        traceExt = "vex_trace_frame_class";
                        traceRetTy = strTy;
                    } else if (VexStr_equalsC(methName, "traceMethod") && (*e).as.call.argCount == 1u) {
                        traceExt = "vex_trace_frame_method";
                        traceRetTy = strTy;
                    } else if (VexStr_equalsC(methName, "traceLine") && (*e).as.call.argCount == 1u) {
                        traceExt = "vex_trace_frame_line";
                        traceRetTy = u32Ty;
                    } else if (VexStr_equalsC(methName, "traceCol") && (*e).as.call.argCount == 1u) {
                        traceExt = "vex_trace_frame_col";
                        traceRetTy = u32Ty;
                    }
                    if (traceExt) {
                        if ((*e).as.call.argCount == 1u) {
                            u16 idxR = VexComp_lowerExpr(lo, (*e).as.call.args[0], u32Ty);
                            VexCompInstr ar;
                            memset(&ar, 0, sizeof(ar));
                            ar.op = (u8) VEX_OP_ARG;
                            ar.a = idxR;
                            VexComp_emit(lo, ar);
                        }
                        u16 fnId = VexComp_internName(lo, (u8) VEX_CNAME_EXTERN_FN, VexStr_fromC(traceExt), 0u, 0u, 0u);
                        u16 rDst = VexComp_allocReg(lo, traceRetTy, false);
                        VexCompInstr ci;
                        memset(&ci, 0, sizeof(ci));
                        ci.op = (u8) VEX_OP_CALL_EXTERN;
                        ci.dst = rDst;
                        ci.a = fnId;
                        ci.c = (u16) (*e).as.call.argCount;
                        VexComp_emit(lo, ci);
                        return rDst;
                    }
                }
                readonly VexCompLocal *tryLoc = VexComp_findLocal(lo, objName);
                if (tryLoc && !(*tryLoc).isSlice && (*tryLoc).typeIdx < (*(*lo).unit).nameCount &&
                    VexComp_isTryType((*(*lo).unit).names[(*tryLoc).typeIdx].text) &&
                    (*e).as.call.argCount == 0u) {
                    if (VexStr_equalsC(methName, "isOk") || VexStr_equalsC(methName, "isErr")) {
                        u16 okR = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr gf;
                        memset(&gf, 0, sizeof(gf));
                        gf.op = (u8) VEX_OP_GET_FIELD;
                        gf.dst = okR;
                        gf.a = (*tryLoc).reg;
                        gf.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_try_ok"), 0u, 0u, 0u);
                        gf.c = 1u;
                        gf.d = 0u;
                        gf.imm = 0;
                        VexComp_emit(lo, gf);
                        if (VexStr_equalsC(methName, "isErr")) {
                            u16 negR = VexComp_allocReg(lo, boolTy, false);
                            VexCompInstr nt;
                            memset(&nt, 0, sizeof(nt));
                            nt.op = (u8) VEX_OP_NOT;
                            nt.dst = negR;
                            nt.a = okR;
                            VexComp_emit(lo, nt);
                            return negR;
                        }
                        return okR;
                    }
                    if (VexStr_equalsC(methName, "value") || VexStr_equalsC(methName, "get") ||
                        VexStr_equalsC(methName, "unwrap") || VexStr_equalsC(methName, "read")) {
                        u16 okTy = (*tryLoc).elemTypeIdx != 0u ? (*tryLoc).elemTypeIdx : i64Ty;
                        bool okSl = (*tryLoc).tryOkIsSlice;
                        u32 okSz = VexComp_tryPayloadSize(lo, okTy, okSl);
                        u8 okFlags = (*tryLoc).tryOkIsPaged ? (u8) VEX_CREG_PAGED : 0u;
                        u16 okElem = (*tryLoc).tryOkIsPaged ? (*tryLoc).tryOkPagedElemIdx : (okSl ? okTy : 0u);
                        u16 valR = VexComp_allocRegEx(lo, okTy, okElem, okFlags, okSl);
                        VexCompInstr gf;
                        memset(&gf, 0, sizeof(gf));
                        gf.op = (u8) VEX_OP_GET_FIELD;
                        gf.dst = valR;
                        gf.a = (*tryLoc).reg;
                        gf.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_try_val"), 0u, 0u, 0u);
                        gf.c = (u16) okSz;
                        gf.d = 0u;
                        gf.imm = 8;
                        VexComp_emit(lo, gf);
                        return valR;
                    }
                    if (VexStr_equalsC(methName, "error")) {
                        u16 errTy = VexComp_internType(lo, VexStr_fromC("Error"));
                        u16 errR = VexComp_allocReg(lo, errTy, false);
                        VexCompInstr gf;
                        memset(&gf, 0, sizeof(gf));
                        gf.op = (u8) VEX_OP_GET_FIELD;
                        gf.dst = errR;
                        gf.a = (*tryLoc).reg;
                        gf.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_try_val"), 0u, 0u, 0u);
                        gf.c = 16u;
                        gf.d = 0u;
                        gf.imm = 8;
                        VexComp_emit(lo, gf);
                        return errR;
                    }
                    const char *errTargetMeth = nullptr;
                    bool errRetIsI32 = false;
                    if (VexStr_equalsC(methName, "getMessage")) {
                        errTargetMeth = "message";
                    } else if (VexStr_equalsC(methName, "getStackTrace")) {
                        errTargetMeth = "getStackTrace";
                    } else if (VexStr_equalsC(methName, "getCode")) {
                        errTargetMeth = "code";
                        errRetIsI32 = true;
                    } else if (VexStr_equalsC(methName, "getOsCode")) {
                        errTargetMeth = "osCode";
                        errRetIsI32 = true;
                    } else if (VexStr_equalsC(methName, "getContext")) {
                        errTargetMeth = "context";
                    } else if (VexStr_equalsC(methName, "getDomain")) {
                        errTargetMeth = "domain";
                    } else if (VexStr_equalsC(methName, "getName")) {
                        errTargetMeth = "name";
                    } else if (VexStr_equalsC(methName, "format")) {
                        errTargetMeth = "format";
                    }
                    if (errTargetMeth) {
                        u16 strTy = VexComp_internType(lo, VexStr_fromC("string"));
                        u16 i32Ty = VexComp_internType(lo, VexStr_fromC("i32"));
                        u16 resTy = errRetIsI32 ? i32Ty : strTy;
                        u16 resR = VexComp_allocReg(lo, resTy, false);
                        u16 okR = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr gfOk;
                        memset(&gfOk, 0, sizeof(gfOk));
                        gfOk.op = (u8) VEX_OP_GET_FIELD;
                        gfOk.dst = okR;
                        gfOk.a = (*tryLoc).reg;
                        gfOk.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_try_ok"), 0u, 0u, 0u);
                        gfOk.c = 1u;
                        gfOk.imm = 0;
                        VexComp_emit(lo, gfOk);
                        u16 lblErr = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        u16 lblDone = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        VexCompInstr br;
                        memset(&br, 0, sizeof(br));
                        br.op = (u8) VEX_OP_BR_IF_FALSE;
                        br.dst = lblErr;
                        br.a = okR;
                        VexComp_emit(lo, br);
                        if (errRetIsI32) {
                            VexCompInstr z;
                            memset(&z, 0, sizeof(z));
                            z.op = (u8) VEX_OP_CONST_I64;
                            z.dst = resR;
                            z.imm = 0;
                            VexComp_emit(lo, z);
                        } else {
                            u16 emptyIdx = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC(""), 0u, 0u, 0u);
                            VexCompInstr cs;
                            memset(&cs, 0, sizeof(cs));
                            cs.op = (u8) VEX_OP_CONST_STR;
                            cs.dst = resR;
                            cs.a = emptyIdx;
                            VexComp_emit(lo, cs);
                        }
                        VexCompInstr jmp;
                        memset(&jmp, 0, sizeof(jmp));
                        jmp.op = (u8) VEX_OP_JMP;
                        jmp.dst = lblDone;
                        VexComp_emit(lo, jmp);
                        VexCompInstr lErr;
                        memset(&lErr, 0, sizeof(lErr));
                        lErr.op = (u8) VEX_OP_LABEL;
                        lErr.dst = lblErr;
                        VexComp_emit(lo, lErr);
                        u16 errTy = VexComp_internType(lo, VexStr_fromC("Error"));
                        u16 errR = VexComp_allocReg(lo, errTy, false);
                        VexCompInstr gfErr;
                        memset(&gfErr, 0, sizeof(gfErr));
                        gfErr.op = (u8) VEX_OP_GET_FIELD;
                        gfErr.dst = errR;
                        gfErr.a = (*tryLoc).reg;
                        gfErr.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_try_val"), 0u, 0u, 0u);
                        gfErr.c = 16u;
                        gfErr.imm = 8;
                        VexComp_emit(lo, gfErr);
                        VexCompInstr arg0;
                        memset(&arg0, 0, sizeof(arg0));
                        arg0.op = (u8) VEX_OP_ARG;
                        arg0.dst = 0u;
                        arg0.a = errR;
                        VexComp_emit(lo, arg0);
                        readonly VexFile *errCls = vex_overseer_find_class((*lo).ov, VexStr_fromC("Error"));
                        VexStr errPref = (errCls && (*errCls).vexcSymbolPrefix.len > 0u)
                                             ? (*errCls).vexcSymbolPrefix
                                             : VexStr_fromC("Error");
                        u16 errObjId = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, errPref, 0u, 0u, 0u);
                        u16 errMethId = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC(errTargetMeth), 0u, 0u, 0u);
                        VexCompInstr cc;
                        memset(&cc, 0, sizeof(cc));
                        cc.op = (u8) VEX_OP_CALL_CLASS;
                        cc.dst = resR;
                        cc.a = errObjId;
                        cc.b = errMethId;
                        cc.c = 0u;
                        cc.d = 1u;
                        VexComp_emit(lo, cc);
                        VexCompInstr lDone;
                        memset(&lDone, 0, sizeof(lDone));
                        lDone.op = (u8) VEX_OP_LABEL;
                        lDone.dst = lblDone;
                        VexComp_emit(lo, lDone);
                        return resR;
                    }
                }
                if (VexStr_equalsC(objName, "Paged") && (*e).as.call.argCount == 1u &&
                    (VexStr_equalsC(methName, "isAlive") || VexStr_equalsC(methName, "byteSize") ||
                     VexStr_equalsC(methName, "evict") || VexStr_equalsC(methName, "sync"))) {
                    u16 targetReg = 0u;
                    readonly VexExpr *arg0 = (*e).as.call.args[0];
                    if (arg0 && (*arg0).kind == VEX_EXPR_IDENT) {
                        readonly VexCompLocal *loc = VexComp_findLocal(lo, (*arg0).as.lit);
                        if (loc) {
                            targetReg = (*loc).reg;
                        } else {
                            targetReg = VexComp_lowerExpr(lo, arg0, 0xFFFFu);
                        }
                    } else {
                        targetReg = VexComp_lowerExpr(lo, arg0, 0xFFFFu);
                    }
                    VexCompInstr a0;
                    memset(&a0, 0, sizeof(a0));
                    a0.op = (u8) VEX_OP_ARG;
                    a0.dst = 0u;
                    a0.a = targetReg;
                    VexComp_emit(lo, a0);
                    u16 rty = voidTy;
                    if (VexStr_equalsC(methName, "isAlive")) {
                        rty = VexComp_internType(lo, VexStr_fromC("bool"));
                    } else if (VexStr_equalsC(methName, "byteSize")) {
                        rty = VexComp_internType(lo, VexStr_fromC("bytes"));
                    }
                    u16 r = VexComp_allocReg(lo, rty, false);
                    VexCompInstr cb;
                    memset(&cb, 0, sizeof(cb));
                    cb.op = (u8) VEX_OP_CALL_BUILTIN;
                    cb.dst = r;
                    cb.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("Paged"), 0u, 0u, 0u);
                    cb.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, methName, 0u, 0u, 0u);
                    cb.d = 1u;
                    VexComp_emit(lo, cb);
                    return r;
                }
                if (VexStr_equalsC(objName, "Paged") && VexStr_equalsC(methName, "append") &&
                    (*e).as.call.argCount == 2u) {
                    u16 targetReg = 0u;
                    readonly VexExpr *arg0 = (*e).as.call.args[0];
                    if (arg0 && (*arg0).kind == VEX_EXPR_IDENT) {
                        readonly VexCompLocal *loc = VexComp_findLocal(lo, (*arg0).as.lit);
                        if (loc) {
                            targetReg = (*loc).reg;
                        } else {
                            targetReg = VexComp_lowerExpr(lo, arg0, 0xFFFFu);
                        }
                    } else {
                        targetReg = VexComp_lowerExpr(lo, arg0, 0xFFFFu);
                    }
                    u16 sliceReg = VexComp_lowerExpr(lo, (*e).as.call.args[1], 0xFFFFu);
                    VexCompInstr a0;
                    memset(&a0, 0, sizeof(a0));
                    a0.op = (u8) VEX_OP_ARG;
                    a0.dst = 0u;
                    a0.a = targetReg;
                    VexComp_emit(lo, a0);
                    VexCompInstr a1;
                    memset(&a1, 0, sizeof(a1));
                    a1.op = (u8) VEX_OP_ARG;
                    a1.dst = 1u;
                    a1.a = sliceReg;
                    VexComp_emit(lo, a1);
                    u16 r = VexComp_allocReg(lo, VexComp_internType(lo, VexStr_fromC("bytes")), false);
                    VexCompInstr cb;
                    memset(&cb, 0, sizeof(cb));
                    cb.op = (u8) VEX_OP_CALL_BUILTIN;
                    cb.dst = r;
                    cb.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("Paged"), 0u, 0u, 0u);
                    cb.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, methName, 0u, 0u, 0u);
                    cb.d = 2u;
                    VexComp_emit(lo, cb);
                    return r;
                }
                if (VexStr_equalsC(objName, "Paged") && VexStr_equalsC(methName, "clearCache") &&
                    (*e).as.call.argCount == 0u) {
                    u16 r = VexComp_allocReg(lo, voidTy, false);
                    VexCompInstr cb;
                    memset(&cb, 0, sizeof(cb));
                    cb.op = (u8) VEX_OP_CALL_BUILTIN;
                    cb.dst = r;
                    cb.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("Paged"), 0u, 0u, 0u);
                    cb.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, methName, 0u, 0u, 0u);
                    cb.d = 0u;
                    VexComp_emit(lo, cb);
                    return r;
                }
                if ((VexStr_equalsC(objName, "Secure") || VexStr_equalsC(objName, "Transient")) &&
                    VexStr_equalsC(methName, "wipe") && (*e).as.call.argCount == 1u) {
                    (*lo).methodTouchesSecure = true;
                    u16 targetReg = 0u;
                    readonly VexExpr *arg0 = (*e).as.call.args[0];
                    if (arg0 && (*arg0).kind == VEX_EXPR_IDENT) {
                        readonly VexCompLocal *loc = VexComp_findLocal(lo, (*arg0).as.lit);
                        if (loc) {
                            targetReg = (*loc).reg;
                        } else {
                            targetReg = VexComp_lowerExpr(lo, arg0, 0xFFFFu);
                        }
                    } else {
                        targetReg = VexComp_lowerExpr(lo, arg0, 0xFFFFu);
                    }
                    VexCompInstr wp;
                    memset(&wp, 0, sizeof(wp));
                    wp.op = (u8) VEX_OP_SECURE_WIPE;
                    wp.a = targetReg;
                    VexComp_emit(lo, wp);
                    return VexComp_allocReg(lo, voidTy, false);
                }
                if (VexStr_equalsC(objName, "GraphicsCompute") && VexStr_equalsC(methName, "fromDiscrete") &&
                    (*e).as.call.argCount == 2u && (*e).as.call.args[1] &&
                    (*(*e).as.call.args[1]).kind == VEX_EXPR_FN_REF) {
                    (*lo).methodCaps = (*lo).methodCaps | VEX_CAP_GPU;
                    u16 devReg = VexComp_lowerExpr(lo, (*e).as.call.args[0], 0xFFFFu);
                    VexStr owner = (*(*e).as.call.args[1]).as.fnRef.owner;
                    VexStr target = (*(*e).as.call.args[1]).as.fnRef.target;
                    readonly VexFile *refCls = (owner.len > 0u && (*lo).ov)
                                                   ? vex_overseer_find_class((*lo).ov, owner)
                                                   : (*lo).file;
                    readonly VexMethod *refMeth = refCls ? vex_overseer_find_method(refCls, target) : nullptr;
                    VexStr mslSrc = VexStr_fromC("");
                    VexStr mslEntry = VexStr_fromC("compute_main");
                    if (refCls && refMeth) {
                        u16 shIdx = VexComp_appendShader(lo, refCls, refMeth, VEX_GPU_STAGE_COMPUTE);
                        mslSrc = (*(*lo).unit).shaders[shIdx].mslSrc;
                        mslEntry = (*(*lo).unit).names[(*(*lo).unit).shaders[shIdx].mslEntryIdx].text;
                    }
                    u16 rMsl = VexComp_allocReg(lo, strTy, false);
                    VexCompInstr cMsl;
                    memset(&cMsl, 0, sizeof(cMsl));
                    cMsl.op = (u8) VEX_OP_CONST_STR;
                    cMsl.dst = rMsl;
                    cMsl.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, mslSrc, 0u, 0u, 0u);
                    VexComp_emit(lo, cMsl);
                    u16 rEntry = VexComp_allocReg(lo, strTy, false);
                    VexCompInstr cEntry;
                    memset(&cEntry, 0, sizeof(cEntry));
                    cEntry.op = (u8) VEX_OP_CONST_STR;
                    cEntry.dst = rEntry;
                    cEntry.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, mslEntry, 0u, 0u, 0u);
                    VexComp_emit(lo, cEntry);
                    u16 rSpv = VexComp_allocReg(lo, strTy, false);
                    VexCompInstr cSpv;
                    memset(&cSpv, 0, sizeof(cSpv));
                    cSpv.op = (u8) VEX_OP_CONST_STR;
                    cSpv.dst = rSpv;
                    cSpv.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC(""), 0u, 0u, 0u);
                    VexComp_emit(lo, cSpv);
                    u16 rVkEntry = VexComp_allocReg(lo, strTy, false);
                    VexCompInstr cVk;
                    memset(&cVk, 0, sizeof(cVk));
                    cVk.op = (u8) VEX_OP_CONST_STR;
                    cVk.dst = rVkEntry;
                    cVk.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("main"), 0u, 0u, 0u);
                    VexComp_emit(lo, cVk);
                    u16 argRegs[5];
                    argRegs[0] = devReg;
                    argRegs[1] = rMsl;
                    argRegs[2] = rEntry;
                    argRegs[3] = rSpv;
                    argRegs[4] = rVkEntry;
                    for (u16 ai = 0u; ai < 5u; ai++) {
                        VexCompInstr ains;
                        memset(&ains, 0, sizeof(ains));
                        ains.op = (u8) VEX_OP_ARG;
                        ains.dst = ai;
                        ains.a = argRegs[ai];
                        VexComp_emit(lo, ains);
                    }
                    u16 gpuCompTy = VexComp_internType(lo, VexStr_fromC("GraphicsCompute"));
                    u16 r = VexComp_allocReg(lo, gpuCompTy, false);
                    VexCompInstr ci;
                    memset(&ci, 0, sizeof(ci));
                    ci.op = (u8) VEX_OP_CALL_CLASS;
                    ci.dst = r;
                    ci.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("GraphicsCompute"), 0u, 0u, 0u);
                    ci.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("fromCompiled"), 0u, 0u, 0u);
                    ci.c = 0u;
                    ci.d = 5u;
                    VexComp_emit(lo, ci);
                    return r;
                }
                if (VexStr_equalsC(objName, "Bool")) {
                    if (VexStr_equalsC(methName, "or") || VexStr_equalsC(methName, "none")) {
                        bool isNone = VexStr_equalsC(methName, "none");
                        u16 res = VexComp_allocReg(lo, boolTy, false);
                        if ((*e).as.call.argCount == 0u) {
                            VexCompInstr ci;
                            memset(&ci, 0, sizeof(ci));
                            ci.op = (u8) VEX_OP_CONST_BOOL;
                            ci.dst = res;
                            ci.a = isNone ? 1u : 0u;
                            VexComp_emit(lo, ci);
                            return res;
                        }
                        u16 endLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            u16 ar = VexComp_lowerExpr(lo, (*e).as.call.args[i], boolTy);
                            u16 nextLbl = (*lo).nextLabel;
                            (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                            VexCompInstr br;
                            memset(&br, 0, sizeof(br));
                            br.op = (u8) VEX_OP_BR_IF_FALSE;
                            br.dst = nextLbl;
                            br.a = ar;
                            VexComp_emit(lo, br);
                            VexCompInstr setHit;
                            memset(&setHit, 0, sizeof(setHit));
                            setHit.op = (u8) VEX_OP_CONST_BOOL;
                            setHit.dst = res;
                            setHit.a = isNone ? 0u : 1u;
                            VexComp_emit(lo, setHit);
                            VexCompInstr jmp;
                            memset(&jmp, 0, sizeof(jmp));
                            jmp.op = (u8) VEX_OP_JMP;
                            jmp.dst = endLbl;
                            VexComp_emit(lo, jmp);
                            VexComp_emitLabel(lo, nextLbl);
                        }
                        VexCompInstr setMiss;
                        memset(&setMiss, 0, sizeof(setMiss));
                        setMiss.op = (u8) VEX_OP_CONST_BOOL;
                        setMiss.dst = res;
                        setMiss.a = isNone ? 1u : 0u;
                        VexComp_emit(lo, setMiss);
                        VexComp_emitLabel(lo, endLbl);
                        return res;
                    }
                    if (VexStr_equalsC(methName, "and")) {
                        u16 res = VexComp_allocReg(lo, boolTy, false);
                        if ((*e).as.call.argCount == 0u) {
                            VexCompInstr ci;
                            memset(&ci, 0, sizeof(ci));
                            ci.op = (u8) VEX_OP_CONST_BOOL;
                            ci.dst = res;
                            ci.a = 1u;
                            VexComp_emit(lo, ci);
                            return res;
                        }
                        u16 falseLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        u16 endLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            u16 ar = VexComp_lowerExpr(lo, (*e).as.call.args[i], boolTy);
                            VexCompInstr br;
                            memset(&br, 0, sizeof(br));
                            br.op = (u8) VEX_OP_BR_IF_FALSE;
                            br.dst = falseLbl;
                            br.a = ar;
                            VexComp_emit(lo, br);
                        }
                        VexCompInstr setT;
                        memset(&setT, 0, sizeof(setT));
                        setT.op = (u8) VEX_OP_CONST_BOOL;
                        setT.dst = res;
                        setT.a = 1u;
                        VexComp_emit(lo, setT);
                        VexCompInstr jmp;
                        memset(&jmp, 0, sizeof(jmp));
                        jmp.op = (u8) VEX_OP_JMP;
                        jmp.dst = endLbl;
                        VexComp_emit(lo, jmp);
                        VexComp_emitLabel(lo, falseLbl);
                        VexCompInstr setF;
                        memset(&setF, 0, sizeof(setF));
                        setF.op = (u8) VEX_OP_CONST_BOOL;
                        setF.dst = res;
                        setF.a = 0u;
                        VexComp_emit(lo, setF);
                        VexComp_emitLabel(lo, endLbl);
                        return res;
                    }
                    if (VexStr_equalsC(methName, "xor") && (*e).as.call.argCount == 2u) {
                        u16 ra = VexComp_lowerExpr(lo, (*e).as.call.args[0], boolTy);
                        u16 rb = VexComp_lowerExpr(lo, (*e).as.call.args[1], boolTy);
                        u16 z = VexComp_allocReg(lo, i64Ty, false);
                        VexCompInstr cz;
                        memset(&cz, 0, sizeof(cz));
                        cz.op = (u8) VEX_OP_CONST_I64;
                        cz.dst = z;
                        cz.imm = 0;
                        VexComp_emit(lo, cz);
                        u16 ba = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr ca;
                        memset(&ca, 0, sizeof(ca));
                        ca.op = (u8) VEX_OP_CMP_NEQ;
                        ca.dst = ba;
                        ca.a = ra;
                        ca.b = z;
                        VexComp_emit(lo, ca);
                        u16 bb = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr cb;
                        memset(&cb, 0, sizeof(cb));
                        cb.op = (u8) VEX_OP_CMP_NEQ;
                        cb.dst = bb;
                        cb.a = rb;
                        cb.b = z;
                        VexComp_emit(lo, cb);
                        u16 res = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr cx;
                        memset(&cx, 0, sizeof(cx));
                        cx.op = (u8) VEX_OP_CMP_NEQ;
                        cx.dst = res;
                        cx.a = ba;
                        cx.b = bb;
                        VexComp_emit(lo, cx);
                        return res;
                    }
                }
                if (VexStr_equalsC(objName, "String") &&
                    (VexStr_equalsC(methName, "are") || VexStr_equalsC(methName, "none") ||
                     VexStr_equalsC(methName, "areIgnoreCase"))) {
                    bool isNone = VexStr_equalsC(methName, "none");
                    bool isIcase = VexStr_equalsC(methName, "areIgnoreCase");
                    u16 res = VexComp_allocReg(lo, boolTy, false);
                    if ((*e).as.call.argCount <= 1u) {
                        VexCompInstr ci;
                        memset(&ci, 0, sizeof(ci));
                        ci.op = (u8) VEX_OP_CONST_BOOL;
                        ci.dst = res;
                        ci.a = isNone ? 1u : 0u;
                        VexComp_emit(lo, ci);
                        return res;
                    }
                    u16 sReg = VexComp_lowerExpr(lo, (*e).as.call.args[0], strTy);
                    u16 strObjId = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("String"), 0u, 0u, 0u);
                    u16 eqMethId = VexComp_internName(lo, (u8) VEX_CNAME_STR,
                                                      VexStr_fromC(isIcase ? "equalsIgnoreCase" : "equals"),
                                                      0u, 0u, 0u);
                    u16 endLbl = (*lo).nextLabel;
                    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                    for (bytes i = 1u; i < (*e).as.call.argCount; i++) {
                        u16 cReg = VexComp_lowerExpr(lo, (*e).as.call.args[i], strTy);
                        VexCompInstr a0;
                        memset(&a0, 0, sizeof(a0));
                        a0.op = (u8) VEX_OP_ARG;
                        a0.dst = 0u;
                        a0.a = sReg;
                        VexComp_emit(lo, a0);
                        VexCompInstr a1;
                        memset(&a1, 0, sizeof(a1));
                        a1.op = (u8) VEX_OP_ARG;
                        a1.dst = 1u;
                        a1.a = cReg;
                        VexComp_emit(lo, a1);
                        u16 eqReg = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr eqCall;
                        memset(&eqCall, 0, sizeof(eqCall));
                        eqCall.op = (u8) VEX_OP_CALL_BUILTIN;
                        eqCall.dst = eqReg;
                        eqCall.a = strObjId;
                        eqCall.b = eqMethId;
                        eqCall.c = 0u;
                        eqCall.d = 2u;
                        VexComp_emit(lo, eqCall);
                        u16 nextLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        VexCompInstr br;
                        memset(&br, 0, sizeof(br));
                        br.op = (u8) VEX_OP_BR_IF_FALSE;
                        br.dst = nextLbl;
                        br.a = eqReg;
                        VexComp_emit(lo, br);
                        VexCompInstr setHit;
                        memset(&setHit, 0, sizeof(setHit));
                        setHit.op = (u8) VEX_OP_CONST_BOOL;
                        setHit.dst = res;
                        setHit.a = isNone ? 0u : 1u;
                        VexComp_emit(lo, setHit);
                        VexCompInstr jmp;
                        memset(&jmp, 0, sizeof(jmp));
                        jmp.op = (u8) VEX_OP_JMP;
                        jmp.dst = endLbl;
                        VexComp_emit(lo, jmp);
                        VexComp_emitLabel(lo, nextLbl);
                    }
                    VexCompInstr setMiss;
                    memset(&setMiss, 0, sizeof(setMiss));
                    setMiss.op = (u8) VEX_OP_CONST_BOOL;
                    setMiss.dst = res;
                    setMiss.a = isNone ? 1u : 0u;
                    VexComp_emit(lo, setMiss);
                    VexComp_emitLabel(lo, endLbl);
                    return res;
                }

                if ((VexStr_equalsC(objName, "Number") || VexStr_equalsC(objName, "UTF8")) &&
                    (VexStr_equalsC(methName, "are") || VexStr_equalsC(methName, "none"))) {
                    bool isNone = VexStr_equalsC(methName, "none");
                    u16 res = VexComp_allocReg(lo, boolTy, false);
                    if ((*e).as.call.argCount <= 1u) {
                        VexCompInstr ci;
                        memset(&ci, 0, sizeof(ci));
                        ci.op = (u8) VEX_OP_CONST_BOOL;
                        ci.dst = res;
                        ci.a = isNone ? 1u : 0u;
                        VexComp_emit(lo, ci);
                        return res;
                    }
                    u16 valReg = VexComp_lowerExpr(lo, (*e).as.call.args[0], 0xFFFFu);
                    u16 endLbl = (*lo).nextLabel;
                    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                    for (bytes i = 1u; i < (*e).as.call.argCount; i++) {
                        u16 cReg = VexComp_lowerExpr(lo, (*e).as.call.args[i], 0xFFFFu);
                        u16 eqReg = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr eq;
                        memset(&eq, 0, sizeof(eq));
                        eq.op = (u8) VEX_OP_CMP_EQ;
                        eq.dst = eqReg;
                        eq.a = valReg;
                        eq.b = cReg;
                        VexComp_emit(lo, eq);
                        u16 nextLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        VexCompInstr br;
                        memset(&br, 0, sizeof(br));
                        br.op = (u8) VEX_OP_BR_IF_FALSE;
                        br.dst = nextLbl;
                        br.a = eqReg;
                        VexComp_emit(lo, br);
                        VexCompInstr setHit;
                        memset(&setHit, 0, sizeof(setHit));
                        setHit.op = (u8) VEX_OP_CONST_BOOL;
                        setHit.dst = res;
                        setHit.a = isNone ? 0u : 1u;
                        VexComp_emit(lo, setHit);
                        VexCompInstr jmp;
                        memset(&jmp, 0, sizeof(jmp));
                        jmp.op = (u8) VEX_OP_JMP;
                        jmp.dst = endLbl;
                        VexComp_emit(lo, jmp);
                        VexComp_emitLabel(lo, nextLbl);
                    }
                    VexCompInstr setMiss;
                    memset(&setMiss, 0, sizeof(setMiss));
                    setMiss.op = (u8) VEX_OP_CONST_BOOL;
                    setMiss.dst = res;
                    setMiss.a = isNone ? 1u : 0u;
                    VexComp_emit(lo, setMiss);
                    VexComp_emitLabel(lo, endLbl);
                    return res;
                }
                if ((VexStr_equalsC(objName, "Number") || VexStr_equalsC(objName, "UTF8")) &&
                    (VexStr_equalsC(methName, "between") || VexStr_equalsC(methName, "outside")) &&
                    (*e).as.call.argCount == 3u) {
                    bool isOut = VexStr_equalsC(methName, "outside");
                    u16 valReg = VexComp_lowerExpr(lo, (*e).as.call.args[0], 0xFFFFu);
                    u16 loReg = VexComp_lowerExpr(lo, (*e).as.call.args[1], 0xFFFFu);
                    u16 hiReg = VexComp_lowerExpr(lo, (*e).as.call.args[2], 0xFFFFu);
                    u16 res = VexComp_allocReg(lo, boolTy, false);
                    u16 endLbl = (*lo).nextLabel;
                    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                    u16 secondLbl = (*lo).nextLabel;
                    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                    u16 c1 = VexComp_allocReg(lo, boolTy, false);
                    VexCompInstr cmp1;
                    memset(&cmp1, 0, sizeof(cmp1));
                    cmp1.op = isOut ? (u8) VEX_OP_CMP_LT : (u8) VEX_OP_CMP_GTE;
                    cmp1.dst = c1;
                    cmp1.a = valReg;
                    cmp1.b = loReg;
                    VexComp_emit(lo, cmp1);
                    VexCompInstr br1;
                    memset(&br1, 0, sizeof(br1));
                    br1.op = (u8) VEX_OP_BR_IF_FALSE;
                    br1.dst = secondLbl;
                    br1.a = c1;
                    VexComp_emit(lo, br1);
                    if (isOut) {
                        VexCompInstr hit;
                        memset(&hit, 0, sizeof(hit));
                        hit.op = (u8) VEX_OP_CONST_BOOL;
                        hit.dst = res;
                        hit.a = 1u;
                        VexComp_emit(lo, hit);
                        VexCompInstr jmp;
                        memset(&jmp, 0, sizeof(jmp));
                        jmp.op = (u8) VEX_OP_JMP;
                        jmp.dst = endLbl;
                        VexComp_emit(lo, jmp);
                        VexComp_emitLabel(lo, secondLbl);
                        VexCompInstr cmp2;
                        memset(&cmp2, 0, sizeof(cmp2));
                        cmp2.op = (u8) VEX_OP_CMP_GT;
                        cmp2.dst = res;
                        cmp2.a = valReg;
                        cmp2.b = hiReg;
                        VexComp_emit(lo, cmp2);
                        VexComp_emitLabel(lo, endLbl);
                    } else {
                        VexCompInstr cmp2;
                        memset(&cmp2, 0, sizeof(cmp2));
                        cmp2.op = (u8) VEX_OP_CMP_LTE;
                        cmp2.dst = res;
                        cmp2.a = valReg;
                        cmp2.b = hiReg;
                        VexComp_emit(lo, cmp2);
                        VexCompInstr jmp;
                        memset(&jmp, 0, sizeof(jmp));
                        jmp.op = (u8) VEX_OP_JMP;
                        jmp.dst = endLbl;
                        VexComp_emit(lo, jmp);
                        VexComp_emitLabel(lo, secondLbl);
                        VexCompInstr miss;
                        memset(&miss, 0, sizeof(miss));
                        miss.op = (u8) VEX_OP_CONST_BOOL;
                        miss.dst = res;
                        miss.a = 0u;
                        VexComp_emit(lo, miss);
                        VexComp_emitLabel(lo, endLbl);
                    }
                    return res;
                }
                if (VexStr_equalsC(objName, "Object") && VexStr_equalsC(methName, "address") &&
                    (*e).as.call.argCount == 1u) {
                    return VexComp_emitAddressOf(lo, (*e).as.call.args[0]);
                }
                if (VexStr_equalsC(objName, "Object") && VexStr_equalsC(methName, "typeName") &&
                    (*e).as.call.argCount == 1u) {
                    u16 argR = VexComp_lowerExpr(lo, (*e).as.call.args[0], 0xFFFFu);
                    VexStr tnStr = VexStr_fromC("Object");
                    if (argR < (*lo).regCount && (*lo).regTypes[argR].typeIdx < (*(*lo).unit).nameCount) {
                        tnStr = (*(*lo).unit).names[(*lo).regTypes[argR].typeIdx].text;
                    }
                    u16 res = VexComp_allocReg(lo, strTy, false);
                    VexCompInstr cs;
                    memset(&cs, 0, sizeof(cs));
                    cs.op = (u8) VEX_OP_CONST_STR;
                    cs.dst = res;
                    cs.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, tnStr, 0u, 0u, 0u);
                    VexComp_emit(lo, cs);
                    return res;
                }
                if (VexStr_equalsC(objName, "Object") && VexStr_equalsC(methName, "align") &&
                    (*e).as.call.argCount == 1u) {
                    VexStr tyN = VexStr_fromC("u64");
                    if ((*(*e).as.call.args[0]).kind == VEX_EXPR_IDENT) {
                        tyN = (*(*e).as.call.args[0]).as.lit;
                    }
                    bytes szA = VexComp_typeByteSize((*lo).ov, tyN);
                    if (szA > 8u) {
                        szA = 8u;
                    }
                    if (szA == 0u) {
                        szA = 1u;
                    }
                    u16 res = VexComp_allocReg(lo, VexComp_internType(lo, VexStr_fromC("bytes")), false);
                    VexCompInstr ci;
                    memset(&ci, 0, sizeof(ci));
                    ci.op = (u8) VEX_OP_CONST_I64;
                    ci.dst = res;
                    ci.imm = (i64) szA;
                    VexComp_emit(lo, ci);
                    return res;
                }
                if (VexStr_equalsC(objName, "Object") &&
                    (VexStr_equalsC(methName, "anyNull") || VexStr_equalsC(methName, "allNull") ||
                     VexStr_equalsC(methName, "allLive"))) {
                    bool isAny = VexStr_equalsC(methName, "anyNull");
                    bool isAllLive = VexStr_equalsC(methName, "allLive");
                    u16 res = VexComp_allocReg(lo, boolTy, false);
                    if ((*e).as.call.argCount == 0u) {
                        VexCompInstr ci;
                        memset(&ci, 0, sizeof(ci));
                        ci.op = (u8) VEX_OP_CONST_BOOL;
                        ci.dst = res;
                        ci.a = isAny ? 0u : 1u;
                        VexComp_emit(lo, ci);
                        return res;
                    }
                    u16 objId = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("Object"), 0u, 0u, 0u);
                    u16 isNullId = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("isNull"), 0u, 0u, 0u);
                    u16 endLbl = (*lo).nextLabel;
                    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        u16 ar = VexComp_lowerExpr(lo, (*e).as.call.args[i], 0xFFFFu);
                        VexCompInstr a0;
                        memset(&a0, 0, sizeof(a0));
                        a0.op = (u8) VEX_OP_ARG;
                        a0.dst = 0u;
                        a0.a = ar;
                        VexComp_emit(lo, a0);
                        u16 nr = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr nc;
                        memset(&nc, 0, sizeof(nc));
                        nc.op = (u8) VEX_OP_CALL_BUILTIN;
                        nc.dst = nr;
                        nc.a = objId;
                        nc.b = isNullId;
                        nc.c = 0u;
                        nc.d = 1u;
                        VexComp_emit(lo, nc);
                        u16 testReg = nr;
                        if (!isAllLive) {
                            testReg = nr;
                        } else {
                            testReg = VexComp_allocReg(lo, boolTy, false);
                            VexCompInstr nt;
                            memset(&nt, 0, sizeof(nt));
                            nt.op = (u8) VEX_OP_NOT;
                            nt.dst = testReg;
                            nt.a = nr;
                            VexComp_emit(lo, nt);
                        }
                        u16 nextLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        if (isAny) {
                            VexCompInstr br;
                            memset(&br, 0, sizeof(br));
                            br.op = (u8) VEX_OP_BR_IF_FALSE;
                            br.dst = nextLbl;
                            br.a = testReg;
                            VexComp_emit(lo, br);
                            VexCompInstr setH;
                            memset(&setH, 0, sizeof(setH));
                            setH.op = (u8) VEX_OP_CONST_BOOL;
                            setH.dst = res;
                            setH.a = 1u;
                            VexComp_emit(lo, setH);
                            VexCompInstr jmp;
                            memset(&jmp, 0, sizeof(jmp));
                            jmp.op = (u8) VEX_OP_JMP;
                            jmp.dst = endLbl;
                            VexComp_emit(lo, jmp);
                            VexComp_emitLabel(lo, nextLbl);
                        } else {
                            VexCompInstr br;
                            memset(&br, 0, sizeof(br));
                            br.op = (u8) VEX_OP_BR_IF_FALSE;
                            br.dst = nextLbl;
                            br.a = testReg;
                            VexComp_emit(lo, br);
                            u16 contLbl = (*lo).nextLabel;
                            (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                            VexCompInstr jc;
                            memset(&jc, 0, sizeof(jc));
                            jc.op = (u8) VEX_OP_JMP;
                            jc.dst = contLbl;
                            VexComp_emit(lo, jc);
                            VexComp_emitLabel(lo, nextLbl);
                            VexCompInstr setF;
                            memset(&setF, 0, sizeof(setF));
                            setF.op = (u8) VEX_OP_CONST_BOOL;
                            setF.dst = res;
                            setF.a = 0u;
                            VexComp_emit(lo, setF);
                            VexCompInstr je;
                            memset(&je, 0, sizeof(je));
                            je.op = (u8) VEX_OP_JMP;
                            je.dst = endLbl;
                            VexComp_emit(lo, je);
                            VexComp_emitLabel(lo, contLbl);
                        }
                    }
                    VexCompInstr setDef;
                    memset(&setDef, 0, sizeof(setDef));
                    setDef.op = (u8) VEX_OP_CONST_BOOL;
                    setDef.dst = res;
                    setDef.a = isAny ? 0u : 1u;
                    VexComp_emit(lo, setDef);
                    VexComp_emitLabel(lo, endLbl);
                    return res;
                }
                if (VexStr_equalsC(objName, "String") &&
                    (VexStr_equalsC(methName, "startsWithAny") || VexStr_equalsC(methName, "endsWithAny") ||
                     VexStr_equalsC(methName, "containsAny"))) {
                    VexStr innerName = VexStr_equalsC(methName, "startsWithAny")
                                           ? VexStr_fromC("startsWith")
                                           : (VexStr_equalsC(methName, "endsWithAny")
                                                  ? VexStr_fromC("endsWith")
                                                  : VexStr_fromC("contains"));
                    u16 res = VexComp_allocReg(lo, boolTy, false);
                    if ((*e).as.call.argCount <= 1u) {
                        VexCompInstr ci;
                        memset(&ci, 0, sizeof(ci));
                        ci.op = (u8) VEX_OP_CONST_BOOL;
                        ci.dst = res;
                        ci.a = 0u;
                        VexComp_emit(lo, ci);
                        return res;
                    }
                    u16 sReg = VexComp_lowerExpr(lo, (*e).as.call.args[0], strTy);
                    u16 strObjId = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("String"), 0u, 0u, 0u);
                    u16 innerId = VexComp_internName(lo, (u8) VEX_CNAME_STR, innerName, 0u, 0u, 0u);
                    u16 endLbl = (*lo).nextLabel;
                    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                    for (bytes i = 1u; i < (*e).as.call.argCount; i++) {
                        u16 cReg = VexComp_lowerExpr(lo, (*e).as.call.args[i], strTy);
                        VexCompInstr a0;
                        memset(&a0, 0, sizeof(a0));
                        a0.op = (u8) VEX_OP_ARG;
                        a0.dst = 0u;
                        a0.a = sReg;
                        VexComp_emit(lo, a0);
                        VexCompInstr a1;
                        memset(&a1, 0, sizeof(a1));
                        a1.op = (u8) VEX_OP_ARG;
                        a1.dst = 1u;
                        a1.a = cReg;
                        VexComp_emit(lo, a1);
                        u16 mr = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr mc;
                        memset(&mc, 0, sizeof(mc));
                        mc.op = (u8) VEX_OP_CALL_CLASS;
                        mc.dst = mr;
                        mc.a = strObjId;
                        mc.b = innerId;
                        mc.c = 0u;
                        mc.d = 2u;
                        VexComp_emit(lo, mc);
                        u16 nextLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        VexCompInstr br;
                        memset(&br, 0, sizeof(br));
                        br.op = (u8) VEX_OP_BR_IF_FALSE;
                        br.dst = nextLbl;
                        br.a = mr;
                        VexComp_emit(lo, br);
                        VexCompInstr setH;
                        memset(&setH, 0, sizeof(setH));
                        setH.op = (u8) VEX_OP_CONST_BOOL;
                        setH.dst = res;
                        setH.a = 1u;
                        VexComp_emit(lo, setH);
                        VexCompInstr jmp;
                        memset(&jmp, 0, sizeof(jmp));
                        jmp.op = (u8) VEX_OP_JMP;
                        jmp.dst = endLbl;
                        VexComp_emit(lo, jmp);
                        VexComp_emitLabel(lo, nextLbl);
                    }
                    VexCompInstr setF;
                    memset(&setF, 0, sizeof(setF));
                    setF.op = (u8) VEX_OP_CONST_BOOL;
                    setF.dst = res;
                    setF.a = 0u;
                    VexComp_emit(lo, setF);
                    VexComp_emitLabel(lo, endLbl);
                    return res;
                }
                if (VexStr_equalsC(objName, "Range") && VexStr_equalsC(methName, "of") &&
                    (*e).as.call.argCount == 2u) {
                    u16 sReg = VexComp_lowerExpr(lo, (*e).as.call.args[0], i64Ty);
                    u16 eReg = VexComp_lowerExpr(lo, (*e).as.call.args[1], i64Ty);
                    u16 r = VexComp_allocReg(lo, VexComp_internType(lo, VexStr_fromC("range")), false);
                    VexCompInstr rm;
                    memset(&rm, 0, sizeof(rm));
                    rm.op = (u8) VEX_OP_RANGE_MAKE;
                    rm.dst = r;
                    rm.a = sReg;
                    rm.b = eReg;
                    VexComp_emit(lo, rm);
                    return r;
                }
                if (VexStr_equalsC(objName, "Array") && (*e).as.call.argCount == 1u) {
                    if (VexStr_equalsC(methName, "view")) {
                        return VexComp_lowerExpr(lo, (*e).as.call.args[0], hintTypeIdx);
                    }
                    if (VexStr_equalsC(methName, "length")) {
                        u16 sr = VexComp_lowerExpr(lo, (*e).as.call.args[0], 0xFFFFu);
                        u16 lr = VexComp_allocReg(lo, VexComp_internType(lo, VexStr_fromC("bytes")), false);
                        VexCompInstr sl;
                        memset(&sl, 0, sizeof(sl));
                        sl.op = (u8) VEX_OP_SLICE_LEN;
                        sl.dst = lr;
                        sl.a = sr;
                        VexComp_emit(lo, sl);
                        return lr;
                    }
                    if (VexStr_equalsC(methName, "isEmpty") || VexStr_equalsC(methName, "hasItems")) {
                        bool isEmpty = VexStr_equalsC(methName, "isEmpty");
                        u16 sr = VexComp_lowerExpr(lo, (*e).as.call.args[0], 0xFFFFu);
                        u16 lr = VexComp_allocReg(lo, VexComp_internType(lo, VexStr_fromC("bytes")), false);
                        VexCompInstr sl;
                        memset(&sl, 0, sizeof(sl));
                        sl.op = (u8) VEX_OP_SLICE_LEN;
                        sl.dst = lr;
                        sl.a = sr;
                        VexComp_emit(lo, sl);
                        u16 zr = VexComp_allocReg(lo, i64Ty, false);
                        VexCompInstr cz;
                        memset(&cz, 0, sizeof(cz));
                        cz.op = (u8) VEX_OP_CONST_I64;
                        cz.dst = zr;
                        cz.imm = 0;
                        VexComp_emit(lo, cz);
                        u16 res = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr cmp;
                        memset(&cmp, 0, sizeof(cmp));
                        cmp.op = isEmpty ? (u8) VEX_OP_CMP_EQ : (u8) VEX_OP_CMP_GT;
                        cmp.dst = res;
                        cmp.a = lr;
                        cmp.b = zr;
                        VexComp_emit(lo, cmp);
                        return res;
                    }
                }
            }



            if (cal && (*cal).kind == VEX_EXPR_IDENT && VexStr_equalsC((*cal).as.lit, "Array")) {
                VexStr elemStr = VexStr_fromC("i64");
                if ((*e).as.call.genericArgCount > 0u) {
                    elemStr = (*e).as.call.genericArgs[0];
                } else if (hintTypeIdx != 0xFFFFu && hintTypeIdx < (*(*lo).unit).nameCount) {
                    elemStr = (*(*lo).unit).names[hintTypeIdx].text;
                }
                return VexComp_emitAllocArrayND(lo, elemStr, (*e).as.call.args, (*e).as.call.argCount);
            }

            if (cal && (*cal).kind == VEX_EXPR_IDENT &&
                VexStr_equalsC((*cal).as.lit, "String") &&
                (*e).as.call.argCount == 1u) {
                u16 argR = VexComp_lowerExpr(lo, (*e).as.call.args[0], 0xFFFFu);
                VexCompInstr a0;
                memset(&a0, 0, sizeof(a0));
                a0.op = (u8) VEX_OP_ARG;
                a0.dst = 0u;
                a0.a = argR;
                VexComp_emit(lo, a0);
                u16 res = VexComp_allocReg(lo, strTy, false);
                VexCompInstr cb;
                memset(&cb, 0, sizeof(cb));
                cb.op = (u8) VEX_OP_CALL_BUILTIN;
                cb.dst = res;
                cb.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("UTF8"), 0u, 0u, 0u);
                cb.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("toString"), 0u, 0u, 0u);
                cb.d = 1u;
                VexComp_emit(lo, cb);
                return res;
            }
            if (cal && (*cal).kind == VEX_EXPR_IDENT &&
                VexStr_equalsC((*cal).as.lit, "Color") &&
                ((*e).as.call.argCount == 1u || (*e).as.call.argCount == 3u || (*e).as.call.argCount == 4u)) {
                u16 colorTy = VexComp_internType(lo, VexStr_fromC("color"));
                u16 f32Ty = VexComp_internType(lo, VexStr_fromC("f32"));
                if ((*e).as.call.argCount == 1u) {
                    u16 r0 = VexComp_lowerExpr(lo, (*e).as.call.args[0], 0xFFFFu);
                    VexStr a0Ty = VexComp_regTypeName(lo, r0);
                    if (VexStr_equalsC(a0Ty, "color")) {
                        return r0;
                    }
                    u16 res = VexComp_allocReg(lo, colorTy, false);
                    VexCompInstr ci;
                    memset(&ci, 0, sizeof(ci));
                    ci.op = (u8) VEX_OP_CAST;
                    ci.dst = res;
                    ci.a = r0;
                    ci.b = colorTy;
                    VexComp_emit(lo, ci);
                    return res;
                }
                u16 rReg = VexComp_lowerExpr(lo, (*e).as.call.args[0], f32Ty);
                u16 gReg = VexComp_lowerExpr(lo, (*e).as.call.args[1], f32Ty);
                u16 bReg = VexComp_lowerExpr(lo, (*e).as.call.args[2], f32Ty);
                u16 aReg = 0u;
                if ((*e).as.call.argCount == 4u) {
                    aReg = VexComp_lowerExpr(lo, (*e).as.call.args[3], f32Ty);
                } else {
                    aReg = VexComp_allocReg(lo, f32Ty, false);
                    VexCompInstr ca;
                    memset(&ca, 0, sizeof(ca));
                    ca.op = (u8) VEX_OP_CONST_F64;
                    ca.dst = aReg;
                    double oneVal = 1.0;
                    u64 oneBits = 0u;
                    memcpy(&oneBits, &oneVal, 8u);
                    ca.imm = (i64) oneBits;
                    VexComp_emit(lo, ca);
                }
                u16 objReg = VexComp_allocReg(lo, colorTy, false);
                VexCompInstr ao;
                memset(&ao, 0, sizeof(ao));
                ao.op = (u8) VEX_OP_ALLOC_OBJ;
                ao.dst = objReg;
                ao.a = colorTy;
                ao.b = 16u;
                VexComp_emit(lo, ao);
                u16 chRegs[4] = { rReg, gReg, bReg, aReg };
                for (u16 ci = 0u; ci < 4u; ci++) {
                    VexCompInstr sf;
                    memset(&sf, 0, sizeof(sf));
                    sf.op = (u8) VEX_OP_SET_FIELD;
                    sf.dst = objReg;
                    sf.a = chRegs[ci];
                    sf.b = (u16) (ci * 4u);
                    sf.c = 4u;
                    VexComp_emit(lo, sf);
                }
                return objReg;
            }
            if (cal && (*cal).kind == VEX_EXPR_IDENT && (*lo).ov) {
                if (VexStr_equalsC((*cal).as.lit, "VertexCompute") &&
                    (*e).as.call.argCount == 1u && (*e).as.call.args[0] &&
                    (*(*e).as.call.args[0]).kind == VEX_EXPR_FN_REF) {
                    (*lo).methodCaps = (*lo).methodCaps | VEX_CAP_GPU;
                    VexStr owner = (*(*e).as.call.args[0]).as.fnRef.owner;
                    VexStr target = (*(*e).as.call.args[0]).as.fnRef.target;
                    readonly VexFile *refCls = (owner.len > 0u && (*lo).ov)
                                                   ? vex_overseer_find_class((*lo).ov, owner)
                                                   : (*lo).file;
                    readonly VexMethod *refMeth = refCls ? vex_overseer_find_method(refCls, target) : nullptr;
                    VexStr mslSrc = VexStr_fromC("");
                    VexStr mslEntry = VexStr_fromC("vertex_main");
                    if (refCls && refMeth) {
                        u16 shIdx = VexComp_appendShader(lo, refCls, refMeth, VEX_GPU_STAGE_VERTEX);
                        mslSrc = (*(*lo).unit).shaders[shIdx].mslSrc;
                        mslEntry = (*(*lo).unit).names[(*(*lo).unit).shaders[shIdx].mslEntryIdx].text;
                    }
                    u16 rMsl = VexComp_allocReg(lo, strTy, false);
                    VexCompInstr cMsl;
                    memset(&cMsl, 0, sizeof(cMsl));
                    cMsl.op = (u8) VEX_OP_CONST_STR;
                    cMsl.dst = rMsl;
                    cMsl.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, mslSrc, 0u, 0u, 0u);
                    VexComp_emit(lo, cMsl);
                    u16 rEntry = VexComp_allocReg(lo, strTy, false);
                    VexCompInstr cEntry;
                    memset(&cEntry, 0, sizeof(cEntry));
                    cEntry.op = (u8) VEX_OP_CONST_STR;
                    cEntry.dst = rEntry;
                    cEntry.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, mslEntry, 0u, 0u, 0u);
                    VexComp_emit(lo, cEntry);
                    u16 rSpv = VexComp_allocReg(lo, strTy, false);
                    VexCompInstr cSpv;
                    memset(&cSpv, 0, sizeof(cSpv));
                    cSpv.op = (u8) VEX_OP_CONST_STR;
                    cSpv.dst = rSpv;
                    cSpv.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC(""), 0u, 0u, 0u);
                    VexComp_emit(lo, cSpv);
                    u16 rVkEntry = VexComp_allocReg(lo, strTy, false);
                    VexCompInstr cVk;
                    memset(&cVk, 0, sizeof(cVk));
                    cVk.op = (u8) VEX_OP_CONST_STR;
                    cVk.dst = rVkEntry;
                    cVk.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("main"), 0u, 0u, 0u);
                    VexComp_emit(lo, cVk);
                    u16 argRegs[4];
                    argRegs[0] = rMsl;
                    argRegs[1] = rEntry;
                    argRegs[2] = rSpv;
                    argRegs[3] = rVkEntry;
                    for (u16 ai = 0u; ai < 4u; ai++) {
                        VexCompInstr ains;
                        memset(&ains, 0, sizeof(ains));
                        ains.op = (u8) VEX_OP_ARG;
                        ains.dst = ai;
                        ains.a = argRegs[ai];
                        VexComp_emit(lo, ains);
                    }
                    u16 vcTy = VexComp_internType(lo, VexStr_fromC("VertexCompute"));
                    u16 r = VexComp_allocReg(lo, vcTy, false);
                    VexCompInstr ci;
                    memset(&ci, 0, sizeof(ci));
                    ci.op = (u8) VEX_OP_CALL_CLASS;
                    ci.dst = r;
                    ci.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("VertexCompute"), 0u, 0u, 0u);
                    ci.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_fromCompiled"), 0u, 0u, 0u);
                    ci.c = 0u;
                    ci.d = 4u;
                    VexComp_emit(lo, ci);
                    return r;
                }
                if (VexStr_equalsC((*cal).as.lit, "FragmentFunction") &&
                    ((*e).as.call.argCount >= 2u && (*e).as.call.argCount <= 4u) &&
                    (*e).as.call.args[1] && (*(*e).as.call.args[1]).kind == VEX_EXPR_FN_REF) {
                    (*lo).methodCaps = (*lo).methodCaps | VEX_CAP_GPU;
                    u16 imgReg = VexComp_lowerExpr(lo, (*e).as.call.args[0], 0xFFFFu);
                    VexStr owner = (*(*e).as.call.args[1]).as.fnRef.owner;
                    VexStr target = (*(*e).as.call.args[1]).as.fnRef.target;
                    readonly VexFile *refCls = (owner.len > 0u && (*lo).ov)
                                                   ? vex_overseer_find_class((*lo).ov, owner)
                                                   : (*lo).file;
                    readonly VexMethod *refMeth = refCls ? vex_overseer_find_method(refCls, target) : nullptr;
                    VexStr mslSrc = VexStr_fromC("");
                    VexStr mslEntry = VexStr_fromC("fragment_main");
                    if (refCls && refMeth) {
                        u16 shIdx = VexComp_appendShader(lo, refCls, refMeth, VEX_GPU_STAGE_FRAGMENT);
                        mslSrc = (*(*lo).unit).shaders[shIdx].mslSrc;
                        mslEntry = (*(*lo).unit).names[(*(*lo).unit).shaders[shIdx].mslEntryIdx].text;
                    }
                    u16 rMsl = VexComp_allocReg(lo, strTy, false);
                    VexCompInstr cMsl;
                    memset(&cMsl, 0, sizeof(cMsl));
                    cMsl.op = (u8) VEX_OP_CONST_STR;
                    cMsl.dst = rMsl;
                    cMsl.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, mslSrc, 0u, 0u, 0u);
                    VexComp_emit(lo, cMsl);
                    u16 rEntry = VexComp_allocReg(lo, strTy, false);
                    VexCompInstr cEntry;
                    memset(&cEntry, 0, sizeof(cEntry));
                    cEntry.op = (u8) VEX_OP_CONST_STR;
                    cEntry.dst = rEntry;
                    cEntry.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, mslEntry, 0u, 0u, 0u);
                    VexComp_emit(lo, cEntry);
                    u16 rSpv = VexComp_allocReg(lo, strTy, false);
                    VexCompInstr cSpv;
                    memset(&cSpv, 0, sizeof(cSpv));
                    cSpv.op = (u8) VEX_OP_CONST_STR;
                    cSpv.dst = rSpv;
                    cSpv.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC(""), 0u, 0u, 0u);
                    VexComp_emit(lo, cSpv);
                    u16 rVkEntry = VexComp_allocReg(lo, strTy, false);
                    VexCompInstr cVk;
                    memset(&cVk, 0, sizeof(cVk));
                    cVk.op = (u8) VEX_OP_CONST_STR;
                    cVk.dst = rVkEntry;
                    cVk.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("main"), 0u, 0u, 0u);
                    VexComp_emit(lo, cVk);
                    u16 u32Ty = VexComp_internType(lo, VexStr_fromC("u32"));
                    u16 u8Ty = VexComp_internType(lo, VexStr_fromC("u8"));
                    u16 rBlend = 0u;
                    u16 rParams = 0u;
                    bool hasBlendArg = false;
                    bool hasParamsArg = false;
                    readonly VexExpr *blendExpr = nullptr;
                    readonly VexExpr *paramsExpr = nullptr;
                    if ((*e).as.call.argCount == 4u) {
                        hasParamsArg = true;
                        paramsExpr = (*e).as.call.args[2];
                        hasBlendArg = true;
                        blendExpr = (*e).as.call.args[3];
                    } else if ((*e).as.call.argCount == 3u) {
                        readonly VexExpr *a2 = (*e).as.call.args[2];
                        bool looksLikeParam = a2 && (*a2).kind == VEX_EXPR_CALL &&
                                              (*a2).as.call.callee && (*(*a2).as.call.callee).kind == VEX_EXPR_MEMBER &&
                                              (*(*a2).as.call.callee).as.member.object &&
                                              (*(*(*a2).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT &&
                                              (*lo).ov &&
                                              vex_overseer_find_param_decl((*lo).ov, (*lo).file, (*(*(*a2).as.call.callee).as.member.object).as.lit, nullptr) != nullptr;
                        if (looksLikeParam) {
                            hasParamsArg = true;
                            paramsExpr = a2;
                        } else {
                            hasBlendArg = true;
                            blendExpr = a2;
                        }
                    }
                    if (hasBlendArg && blendExpr) {
                        rBlend = VexComp_lowerExpr(lo, blendExpr, u32Ty);
                    } else {
                        rBlend = VexComp_allocReg(lo, u32Ty, false);
                        VexCompInstr cBlend;
                        memset(&cBlend, 0, sizeof(cBlend));
                        cBlend.op = (u8) VEX_OP_CONST_I64;
                        cBlend.dst = rBlend;
                        cBlend.imm = 0;
                        VexComp_emit(lo, cBlend);
                    }
                    if (hasParamsArg && paramsExpr) {
                        rParams = VexComp_lowerExpr(lo, paramsExpr, 0xFFFFu);
                    } else {
                        u16 zLen = VexComp_allocReg(lo, i64Ty, false);
                        VexCompInstr cz;
                        memset(&cz, 0, sizeof(cz));
                        cz.op = (u8) VEX_OP_CONST_I64;
                        cz.dst = zLen;
                        cz.imm = 0;
                        VexComp_emit(lo, cz);
                        rParams = VexComp_allocRegEx(lo, u8Ty, u8Ty, (u8) VEX_CREG_SLICE, true);
                        VexCompInstr asl;
                        memset(&asl, 0, sizeof(asl));
                        asl.op = (u8) VEX_OP_ALLOC_SLICE;
                        asl.dst = rParams;
                        asl.a = u8Ty;
                        asl.b = zLen;
                        asl.c = 1u;
                        VexComp_emit(lo, asl);
                    }
                    u16 airNameIdx = VexComp_appendFreshStr(lo, VexStr_fromC(""));
                    if (refCls == (*lo).file && refMeth && (*lo).airSlotCount < 16u) {
                        u32 sIdx = (*lo).airSlotCount;
                        (*lo).airSlotNameIdx[sIdx] = airNameIdx;
                        (*lo).airSlotMethName[sIdx] = (*refMeth).name;
                        (*lo).airSlotEntryName[sIdx] = mslEntry;
                        (*lo).airSlotCount = sIdx + 1u;
                    }
                    u16 rAir = VexComp_allocReg(lo, strTy, false);
                    VexCompInstr cAir;
                    memset(&cAir, 0, sizeof(cAir));
                    cAir.op = (u8) VEX_OP_CONST_STR;
                    cAir.dst = rAir;
                    cAir.a = airNameIdx;
                    VexComp_emit(lo, cAir);
                    u16 argRegs[8];
                    argRegs[0] = imgReg;
                    argRegs[1] = rMsl;
                    argRegs[2] = rEntry;
                    argRegs[3] = rSpv;
                    argRegs[4] = rVkEntry;
                    argRegs[5] = rBlend;
                    argRegs[6] = rParams;
                    argRegs[7] = rAir;
                    for (u16 ai = 0u; ai < 8u; ai++) {
                        VexCompInstr ains;
                        memset(&ains, 0, sizeof(ains));
                        ains.op = (u8) VEX_OP_ARG;
                        ains.dst = ai;
                        ains.a = argRegs[ai];
                        VexComp_emit(lo, ains);
                    }
                    u16 ffTy = VexComp_internType(lo, VexStr_fromC("FragmentFunction"));
                    u16 r = VexComp_allocReg(lo, ffTy, false);
                    VexCompInstr ci;
                    memset(&ci, 0, sizeof(ci));
                    ci.op = (u8) VEX_OP_CALL_CLASS;
                    ci.dst = r;
                    ci.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("FragmentFunction"), 0u, 0u, 0u);
                    ci.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_fromCompiled"), 0u, 0u, 0u);
                    ci.c = 0u;
                    ci.d = 8u;
                    VexComp_emit(lo, ci);
                    return r;
                }
                readonly VexFile *ctorCls = vex_overseer_find_class((*lo).ov, (*cal).as.lit);
                if (ctorCls && vex_overseer_has_struct((*lo).ov, ctorCls)) {
                    u16 cTypeIdx = VexComp_internType(lo, (*ctorCls).className);
                    u32 objSize = 0u;
                    bytes szB = 0u;
                    bytes alB = 0u;
                    bytes padB = 0u;
                    if (VexComp_computeVmClassLayout((*lo).ov, ctorCls, (*lo).arena, nullptr, nullptr,
                                                     &szB, &alB, &padB)) {
                        objSize = (u32) szB;
                    }
                    u16 objReg = VexComp_allocReg(lo, cTypeIdx, false);
                    VexCompInstr al;
                    memset(&al, 0, sizeof(al));
                    al.op = (u8) VEX_OP_ALLOC_OBJ;
                    al.dst = objReg;
                    al.a = cTypeIdx;
                    al.imm = (i64) objSize;
                    VexComp_emit(lo, al);

                    readonly VexMethod *ctorMeth = nullptr;
                    readonly VexMethod *varCtorMeth = nullptr;
                    for (bytes ci = 0u; ci < (*ctorCls).methodCount; ci++) {
                        readonly VexMethod *cm = &(*ctorCls).methods[ci];
                        if ((*cm).isConstruct) {
                            if (!(*cm).isVariadic && (*cm).paramCount == (*e).as.call.argCount) {
                                ctorMeth = cm;
                                break;
                            }
                            if ((*cm).isVariadic && (*cm).paramCount > 0u &&
                                (*e).as.call.argCount + 1u >= (*cm).paramCount && !varCtorMeth) {
                                varCtorMeth = cm;
                            }
                        }
                    }
                    if (!ctorMeth) {
                        ctorMeth = varCtorMeth;
                    }
                    u16 finalArgc = VexComp_lowerCallArgsWithVariadic(lo, ctorMeth, true, objReg,
                                                                      (*e).as.call.args, (*e).as.call.argCount);
                    u16 retVoid = VexComp_allocReg(lo, voidTy, false);
                    VexStr ctorCallName = ctorMeth
                                              ? VexComp_mangleOverloadMethod((*lo).arena, ctorCls, ctorMeth)
                                              : VexStr_fromC("construct");
                    u16 ctorId = VexComp_internName(lo, (u8) VEX_CNAME_STR, ctorCallName, 0u, 0u, 0u);
                    if (ctorCls == (*lo).file) {
                        VexCompInstr ci;
                        memset(&ci, 0, sizeof(ci));
                        ci.op = (u8) VEX_OP_CALL_LOCAL;
                        ci.dst = retVoid;
                        ci.a = ctorId;
                        ci.b = 0u;
                        ci.c = finalArgc;
                        VexComp_emit(lo, ci);
                    } else {
                        VexStr pref = (*ctorCls).vexcSymbolPrefix.len > 0u
                                          ? (*ctorCls).vexcSymbolPrefix
                                          : (*ctorCls).className;
                        u16 objId = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, pref, 0u, 0u, 0u);
                        VexCompInstr ci;
                        memset(&ci, 0, sizeof(ci));
                        ci.op = (u8) VEX_OP_CALL_CLASS;
                        ci.dst = retVoid;
                        ci.a = objId;
                        ci.b = ctorId;
                        ci.c = 0u;
                        ci.d = finalArgc;
                        VexComp_emit(lo, ci);
                    }
                    return objReg;
                }
            }

            if (cal && (*cal).kind == VEX_EXPR_SELF && (*lo).ov && (*lo).file &&
                (*(*lo).file).parentName.len > 0u) {
                readonly VexFile *parentCls = vex_overseer_find_class((*lo).ov, (*(*lo).file).parentName);
                readonly VexCompLocal *selfLoc = VexComp_findLocal(lo, VexStr_fromC("self"));
                if (parentCls && selfLoc) {
                    readonly VexMethod *ctorMeth = nullptr;
                    readonly VexMethod *varCtorMeth = nullptr;
                    for (bytes ci = 0u; ci < (*parentCls).methodCount; ci++) {
                        readonly VexMethod *cm = &(*parentCls).methods[ci];
                        if ((*cm).isConstruct) {
                            if (!(*cm).isVariadic && (*cm).paramCount == (*e).as.call.argCount) {
                                ctorMeth = cm;
                                break;
                            }
                            if ((*cm).isVariadic && (*cm).paramCount > 0u &&
                                (*e).as.call.argCount + 1u >= (*cm).paramCount && !varCtorMeth) {
                                varCtorMeth = cm;
                            }
                        }
                    }
                    if (!ctorMeth) {
                        ctorMeth = varCtorMeth;
                    }
                    u16 finalArgc = VexComp_lowerCallArgsWithVariadic(lo, ctorMeth, true, (*selfLoc).reg,
                                                                      (*e).as.call.args, (*e).as.call.argCount);
                    u16 retVoid = VexComp_allocReg(lo, voidTy, false);
                    VexStr ctorCallName = ctorMeth
                                              ? VexComp_mangleOverloadMethod((*lo).arena, parentCls, ctorMeth)
                                              : VexStr_fromC("construct");
                    u16 ctorId = VexComp_internName(lo, (u8) VEX_CNAME_STR, ctorCallName, 0u, 0u, 0u);
                    VexStr pref = (*parentCls).vexcSymbolPrefix.len > 0u
                                      ? (*parentCls).vexcSymbolPrefix
                                      : (*parentCls).className;
                    u16 objId = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, pref, 0u, 0u, 0u);
                    VexCompInstr ci;
                    memset(&ci, 0, sizeof(ci));
                    ci.op = (u8) VEX_OP_CALL_CLASS;
                    ci.dst = retVoid;
                    ci.a = objId;
                    ci.b = ctorId;
                    ci.c = 0u;
                    ci.d = finalArgc;
                    VexComp_emit(lo, ci);
                    return retVoid;
                }
            }

            if (cal && (*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
                readonly VexExpr *mobj = (*cal).as.member.object;
                bool isStaticIdent = ((*mobj).kind == VEX_EXPR_IDENT) &&
                                     (VexComp_isBuiltinClass((*mobj).as.lit) ||
                                      (VexComp_findLocal(lo, (*mobj).as.lit) == nullptr &&
                                       (*lo).ov &&
                                       (vex_overseer_find_class((*lo).ov, (*mobj).as.lit) != nullptr ||
                                        vex_overseer_find_param_decl((*lo).ov, (*lo).file, (*mobj).as.lit, nullptr) != nullptr)));
                if (!isStaticIdent) {
                    u16 selfReg = VexComp_lowerExpr(lo, mobj, 0xFFFFu);
                    VexStr clsName = VexComp_regTypeName(lo, selfReg);
                    VexStr methName = (*cal).as.member.field;
                    if (selfReg < (*lo).regCount &&
                        ((*lo).regTypes[selfReg].isSlice || VexStr_equalsC(clsName, "array")) &&
                        (*e).as.call.argCount == 0u) {
                        if (VexStr_equalsC(methName, "view")) {
                            return selfReg;
                        }
                        if (VexStr_equalsC(methName, "length")) {
                            u16 lr = VexComp_allocReg(lo, VexComp_internType(lo, VexStr_fromC("bytes")), false);
                            VexCompInstr sl;
                            memset(&sl, 0, sizeof(sl));
                            sl.op = (u8) VEX_OP_SLICE_LEN;
                            sl.dst = lr;
                            sl.a = selfReg;
                            VexComp_emit(lo, sl);
                            return lr;
                        }
                        if (VexStr_equalsC(methName, "isEmpty") || VexStr_equalsC(methName, "hasItems")) {
                            bool isEmpty = VexStr_equalsC(methName, "isEmpty");
                            u16 lr = VexComp_allocReg(lo, VexComp_internType(lo, VexStr_fromC("bytes")), false);
                            VexCompInstr sl;
                            memset(&sl, 0, sizeof(sl));
                            sl.op = (u8) VEX_OP_SLICE_LEN;
                            sl.dst = lr;
                            sl.a = selfReg;
                            VexComp_emit(lo, sl);
                            u16 zr = VexComp_allocReg(lo, i64Ty, false);
                            VexCompInstr cz;
                            memset(&cz, 0, sizeof(cz));
                            cz.op = (u8) VEX_OP_CONST_I64;
                            cz.dst = zr;
                            cz.imm = 0;
                            VexComp_emit(lo, cz);
                            u16 res = VexComp_allocReg(lo, boolTy, false);
                            VexCompInstr cmp;
                            memset(&cmp, 0, sizeof(cmp));
                            cmp.op = isEmpty ? (u8) VEX_OP_CMP_EQ : (u8) VEX_OP_CMP_GT;
                            cmp.dst = res;
                            cmp.a = lr;
                            cmp.b = zr;
                            VexComp_emit(lo, cmp);
                            return res;
                        }
                    }

                    u16 rty = voidTy;
                    bool rSlice = false;
                    readonly VexFile *tcls = (clsName.len > 0u && (*lo).ov)
                                                 ? vex_overseer_find_class((*lo).ov, clsName)
                                                 : nullptr;
                    if (tcls) {
                        for (bytes fi = 0u; fi < (*tcls).fieldCount; fi++) {
                            if ((*tcls).fields[fi].isFnField && VexStr_equals((*tcls).fields[fi].name, methName)) {
                                u16 u64Ty = VexComp_internType(lo, VexStr_fromC("u64"));
                                u16 fNameId = VexComp_internName(lo, (u8) VEX_CNAME_FIELD, methName, 0u, 0u, 0u);
                                u16 fnReg = VexComp_allocReg(lo, u64Ty, false);
                                VexCompInstr gf;
                                memset(&gf, 0, sizeof(gf));
                                gf.op = (u8) VEX_OP_GET_FIELD;
                                gf.dst = fnReg;
                                gf.a = selfReg;
                                gf.b = fNameId;
                                VexComp_emit(lo, gf);
                                u16 finalArgc = VexComp_lowerCallArgsWithVariadic(lo, nullptr, false, 0u,
                                                                                  (*e).as.call.args, (*e).as.call.argCount);
                                u16 fnRty = (*tcls).fields[fi].fnReturnType.len > 0u
                                                ? VexComp_internType(lo, (*tcls).fields[fi].fnReturnType)
                                                : voidTy;
                                u16 fr = VexComp_allocReg(lo, fnRty, false);
                                VexCompInstr fci;
                                memset(&fci, 0, sizeof(fci));
                                fci.op = (u8) VEX_OP_CALL_INDIRECT;
                                fci.dst = fr;
                                fci.a = fnReg;
                                fci.b = 0u;
                                fci.c = finalArgc;
                                VexComp_emit(lo, fci);
                                return fr;
                            }
                        }
                    }
                    readonly VexExprMeta *instMeta = (*lo).ov ? vex_overseer_lookup_expr((*lo).ov, e) : nullptr;
                    readonly VexFile *ownerCls = (instMeta && (*instMeta).ownerClass) ? (*instMeta).ownerClass : tcls;
                    readonly VexMethod *tm = (instMeta && (*instMeta).calleeMethod)
                                                 ? (*instMeta).calleeMethod
                                                 : (ownerCls ? vex_overseer_find_method(ownerCls, methName) : nullptr);
                    for (u32 hop = 0u; !tm && ownerCls && (*ownerCls).parentName.len > 0u && (*lo).ov && hop < 16u; hop++) {
                        ownerCls = vex_overseer_find_class((*lo).ov, (*ownerCls).parentName);
                        if (ownerCls) {
                            tm = vex_overseer_find_method(ownerCls, methName);
                        }
                    }
                    bool isImplTarget = false;
                    if (!tm && tcls && (*lo).ov) {
                        readonly VexFile *implOwner = nullptr;
                        tm = vex_overseer_find_impl_method((*lo).ov, tcls, methName, &implOwner);
                        if (tm && implOwner) {
                            ownerCls = implOwner;
                            isImplTarget = true;
                        }
                    }
                    if (tm && (*tm).returnType.len > 0u) {
                        VexStr retTyStr = (VexStr_equalsC((*tm).returnType, "Self") && tcls)
                                              ? (*tcls).className
                                              : (*tm).returnType;
                        VexComp_unwrapArrayType(retTyStr, (*tm).returnGenericArgs, (*tm).returnGenericArgCount,
                                                (*tm).returnIsSlice, &retTyStr, &rSlice);
                        rty = VexComp_internType(lo, retTyStr);
                    } else if (!tcls && hintTypeIdx != 0xFFFFu) {
                        rty = hintTypeIdx;
                    }
                    u16 finalArgc = VexComp_lowerCallArgsWithVariadic(lo, tm, true, selfReg,
                                                                      (*e).as.call.args, (*e).as.call.argCount);
                    VexStr callMethName = (ownerCls && tm)
                                              ? VexComp_mangleOverloadMethod((*lo).arena, ownerCls, tm)
                                              : methName;
                    u16 mId = VexComp_internName(lo, (u8) VEX_CNAME_STR, callMethName, 0u, 0u, 0u);
                    u16 r = VexComp_allocReg(lo, rty, rSlice);
                    readonly VexFile *callTarget = isImplTarget ? ownerCls : tcls;
                    if (!isImplTarget && ownerCls && ownerCls != tcls &&
                        VexComp_methodNeedsOverloadMangle(ownerCls, tm)) {
                        callTarget = ownerCls;
                    }
                    if (callTarget == (*lo).file) {
                        VexCompInstr ins;
                        memset(&ins, 0, sizeof(ins));
                        ins.op = (u8) VEX_OP_CALL_LOCAL;
                        ins.dst = r;
                        ins.a = mId;
                        ins.b = 0u;
                        ins.c = finalArgc;
                        VexComp_emit(lo, ins);
                    } else {
                        VexStr pref = (callTarget && (*callTarget).vexcSymbolPrefix.len > 0u)
                                          ? (*callTarget).vexcSymbolPrefix
                                          : (callTarget ? (*callTarget).className
                                                        : (clsName.len > 0u ? clsName : (*(*lo).file).className));
                        u16 objId = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, pref, 0u, 0u, 0u);
                        VexCompInstr ins;
                        memset(&ins, 0, sizeof(ins));
                        ins.op = (u8) VEX_OP_CALL_CLASS;
                        ins.dst = r;
                        ins.a = objId;
                        ins.b = mId;
                        ins.c = 0u;
                        ins.d = finalArgc;
                        VexComp_emit(lo, ins);
                    }
                    return r;
                }
            }

            if (cal && (*cal).kind == VEX_EXPR_INDEX) {
                u16 fnReg = VexComp_lowerExpr(lo, cal, VexComp_internType(lo, VexStr_fromC("u64")));
                u16 finalArgc = VexComp_lowerCallArgsWithVariadic(lo, nullptr, false, 0u,
                                                                  (*e).as.call.args, (*e).as.call.argCount);
                u16 rty = voidTy;
                readonly VexExpr *idxObj = (*cal).as.index.object;
                if (idxObj && (*idxObj).kind == VEX_EXPR_IDENT) {
                    readonly VexCompLocal *fnLoc = VexComp_findLocal(lo, (*idxObj).as.lit);
                    if (fnLoc && (*fnLoc).fnRetTypeIdx != 0u) {
                        rty = (*fnLoc).fnRetTypeIdx;
                    }
                }
                if (rty == voidTy && hintTypeIdx != 0xFFFFu) {
                    rty = hintTypeIdx;
                }
                u16 r = VexComp_allocReg(lo, rty, false);
                VexCompInstr ins;
                memset(&ins, 0, sizeof(ins));
                ins.op = (u8) VEX_OP_CALL_INDIRECT;
                ins.dst = r;
                ins.a = fnReg;
                ins.b = 0u;
                ins.c = finalArgc;
                VexComp_emit(lo, ins);
                return r;
            }

            if (cal && (*cal).kind == VEX_EXPR_IDENT) {
                VexStr fnName = (*cal).as.lit;
                readonly VexCompLocal *fnLoc = VexComp_findLocal(lo, fnName);
                if (fnLoc && (*fnLoc).isFnVar) {
                    u16 finalArgc = VexComp_lowerCallArgsWithVariadic(lo, nullptr, false, 0u,
                                                                      (*e).as.call.args, (*e).as.call.argCount);
                    u16 rty = (*fnLoc).fnRetTypeIdx;
                    u16 r = VexComp_allocReg(lo, rty, false);
                    VexCompInstr ins;
                    memset(&ins, 0, sizeof(ins));
                    ins.op = (u8) VEX_OP_CALL_INDIRECT;
                    ins.dst = r;
                    ins.a = (*fnLoc).reg;
                    ins.b = 0u;
                    ins.c = finalArgc;
                    VexComp_emit(lo, ins);
                    return r;
                }
                bool isExt = VexComp_isFileExternFn((*lo).file, fnName);
                u16 rty = voidTy;
                bool rSlice = false;
                readonly VexExprMeta *locMeta = (!isExt && (*lo).ov) ? vex_overseer_lookup_expr((*lo).ov, e) : nullptr;
                readonly VexMethod *lm = nullptr;
                if (!isExt) {
                    if (locMeta && (*locMeta).calleeMethod) {
                        lm = (*locMeta).calleeMethod;
                    } else if (VexStr_equalsC(fnName, "construct") && (*lo).file) {
                        readonly VexMethod *varCtor = nullptr;
                        for (bytes ci = 0u; ci < (*(*lo).file).methodCount; ci++) {
                            readonly VexMethod *cm = &(*(*lo).file).methods[ci];
                            if ((*cm).isConstruct) {
                                if (!(*cm).isVariadic && (*cm).paramCount == (*e).as.call.argCount) {
                                    lm = cm;
                                    break;
                                }
                                if ((*cm).isVariadic && (*cm).paramCount > 0u &&
                                    (*e).as.call.argCount + 1u >= (*cm).paramCount && !varCtor) {
                                    varCtor = cm;
                                }
                            }
                        }
                        if (!lm) {
                            lm = varCtor;
                        }
                    }
                    if (!lm) {
                        lm = vex_overseer_find_method((*lo).file, fnName);
                    }
                }
                if (lm && (*lm).returnType.len > 0u) {
                    VexStr lret;
                    VexComp_unwrapArrayType((*lm).returnType, (*lm).returnGenericArgs, (*lm).returnGenericArgCount,
                                            (*lm).returnIsSlice, &lret, &rSlice);
                    rty = VexComp_internType(lo, lret);
                } else {
                    readonly VexExternFn *ef = VexComp_findExternFn((*lo).file, fnName);
                    if (ef && (*ef).returnType.len > 0u) {
                        rty = VexComp_internType(lo, (*ef).returnType);
                        rSlice = (*ef).returnIsSlice;
                    } else if (hintTypeIdx != 0xFFFFu) {
                        rty = hintTypeIdx;
                    }
                }
                readonly VexParamDecl *dispPd = nullptr;
                readonly VexParamVariant *dispPv = nullptr;
                if (!isExt && lm && (*lm).paramCount >= 1u && (*e).as.call.argCount >= 1u &&
                    VexComp_resolveParamField((*lo).ov, (*lo).file, &(*lm).params[0], &dispPd, &dispPv) && dispPd) {
                    u16 stackArgRegs[16];
                    u16 *argRegs = stackArgRegs;
                    bytes argc = (*e).as.call.argCount < 65535u ? (*e).as.call.argCount : 65535u;
                    if (argc > 16u) {
                        argRegs = (u16 *) VexCompilerArena_alloc((*lo).arena, argc * sizeof(u16));
                    }
                    for (bytes ai = 0u; ai < argc; ai++) {
                        argRegs[ai] = VexComp_lowerExpr(lo, (*e).as.call.args[ai], 0xFFFFu);
                    }
                    u16 tagReg = VexComp_allocReg(lo, i64Ty, false);
                    VexCompInstr rs;
                    memset(&rs, 0, sizeof(rs));
                    rs.op = (u8) VEX_OP_RANGE_START;
                    rs.dst = tagReg;
                    rs.a = argRegs[0];
                    VexComp_emit(lo, rs);
                    u16 resReg = VexComp_allocReg(lo, rty, rSlice);
                    u16 endLbl = (*lo).nextLabel;
                    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                    for (bytes vi = 0u; vi < (*dispPd).variantCount; vi++) {
                        u16 nextLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        u16 cTag = VexComp_allocReg(lo, i64Ty, false);
                        VexCompInstr tc;
                        memset(&tc, 0, sizeof(tc));
                        tc.op = (u8) VEX_OP_CONST_I64;
                        tc.dst = cTag;
                        tc.imm = (i64) vi;
                        VexComp_emit(lo, tc);
                        u16 eqR = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr ce;
                        memset(&ce, 0, sizeof(ce));
                        ce.op = (u8) VEX_OP_CMP_EQ;
                        ce.dst = eqR;
                        ce.a = tagReg;
                        ce.b = cTag;
                        VexComp_emit(lo, ce);
                        VexCompInstr br;
                        memset(&br, 0, sizeof(br));
                        br.op = (u8) VEX_OP_BR_IF_FALSE;
                        br.dst = nextLbl;
                        br.a = eqR;
                        VexComp_emit(lo, br);
                        for (bytes ai = 0u; ai < argc; ai++) {
                            VexCompInstr pa;
                            memset(&pa, 0, sizeof(pa));
                            pa.op = (u8) VEX_OP_ARG;
                            pa.dst = (u16) ai;
                            pa.a = argRegs[ai];
                            VexComp_emit(lo, pa);
                        }
                        VexStr mang = VexComp_mangleVariantMethod((*lo).arena, fnName, (*dispPd).variants[vi].name);
                        u16 vFnId = VexComp_internName(lo, (u8) VEX_CNAME_STR, mang, 0u, 0u, 0u);
                        u16 callR = VexComp_allocReg(lo, rty, rSlice);
                        VexCompInstr ci;
                        memset(&ci, 0, sizeof(ci));
                        ci.op = (u8) VEX_OP_CALL_LOCAL;
                        ci.dst = callR;
                        ci.a = vFnId;
                        ci.b = 0u;
                        ci.c = (u16) argc;
                        VexComp_emit(lo, ci);
                        if (rty != voidTy) {
                            VexCompInstr mv;
                            memset(&mv, 0, sizeof(mv));
                            mv.op = (u8) VEX_OP_MOV;
                            mv.dst = resReg;
                            mv.a = callR;
                            VexComp_emit(lo, mv);
                        }
                        VexCompInstr je;
                        memset(&je, 0, sizeof(je));
                        je.op = (u8) VEX_OP_JMP;
                        je.dst = endLbl;
                        VexComp_emit(lo, je);
                        VexComp_emitLabel(lo, nextLbl);
                    }
                    VexComp_emitLabel(lo, endLbl);
                    return resReg;
                }
                bool passSelf = false;
                u16 selfReg = 0u;
                if (!isExt && VexStr_equalsC(fnName, "construct")) {
                    readonly VexCompLocal *selfLoc = VexComp_findLocal(lo, VexStr_fromC("self"));
                    if (selfLoc) {
                        passSelf = true;
                        selfReg = (*selfLoc).reg;
                    }
                }
                u16 finalArgc = VexComp_lowerCallArgsWithVariadic(lo, isExt ? nullptr : lm, passSelf, selfReg,
                                                                  (*e).as.call.args, (*e).as.call.argCount);
                VexStr callFnName = (!isExt && lm)
                                        ? VexComp_mangleOverloadMethod((*lo).arena, (*lo).file, lm)
                                        : fnName;
                u16 fnId = VexComp_internName(lo, isExt ? (u8) VEX_CNAME_EXTERN_FN : (u8) VEX_CNAME_STR,
                                              callFnName, 0u, 0u, 0u);
                u16 r = VexComp_allocReg(lo, rty, rSlice);
                VexCompInstr ins;
                memset(&ins, 0, sizeof(ins));
                ins.op = isExt ? (u8) VEX_OP_CALL_EXTERN : (u8) VEX_OP_CALL_LOCAL;
                ins.dst = r;
                ins.a = fnId;
                ins.b = 0u;
                ins.c = finalArgc;
                VexComp_emit(lo, ins);
                return r;
            }
            if (cal && (*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
                VexStr objName = (*(*cal).as.member.object).as.lit;
                VexStr methName = (*cal).as.member.field;
                if ((*lo).ov) {
                    readonly VexParamDecl *ctorPd = vex_overseer_find_param_decl((*lo).ov, (*lo).file, objName, nullptr);
                    bytes ctorTag = 0u;
                    readonly VexParamVariant *ctorPv = ctorPd ? vex_overseer_find_param_variant(ctorPd, methName, &ctorTag) : nullptr;
                    if (ctorPd && ctorPv) {
                        bytes totalBytes = 0u;
                        bytes maxAlign = 1u;
                        bytes fCount = (*ctorPv).fieldCount;
                        bytes offsets[32];
                        bytes sizes[32];
                        if (fCount > 32u) {
                            fCount = 32u;
                        }
                        for (bytes fk = 0u; fk < fCount; fk++) {
                            bytes fsz = VexComp_typeByteSize((*lo).ov, (*ctorPv).fieldTypes[fk]);
                            if (fsz == 0u) {
                                fsz = 4u;
                            }
                            bytes fal = fsz > 8u ? 8u : fsz;
                            if (fal > maxAlign) {
                                maxAlign = fal;
                            }
                            totalBytes = (totalBytes + fal - 1u) & ~(fal - 1u);
                            offsets[fk] = totalBytes;
                            sizes[fk] = fsz;
                            totalBytes = totalBytes + fsz;
                        }
                        totalBytes = (totalBytes + maxAlign - 1u) & ~(maxAlign - 1u);
                        if (totalBytes == 0u) {
                            totalBytes = 4u;
                        }
                        u16 u8Ty = VexComp_internType(lo, VexStr_fromC("u8"));
                        u16 u64Ty = VexComp_internType(lo, VexStr_fromC("u64"));
                        u16 lenR = VexComp_allocReg(lo, i64Ty, false);
                        VexCompInstr clen;
                        memset(&clen, 0, sizeof(clen));
                        clen.op = (u8) VEX_OP_CONST_I64;
                        clen.dst = lenR;
                        clen.imm = (i64) totalBytes;
                        VexComp_emit(lo, clen);
                        u16 bufR = VexComp_allocRegEx(lo, u8Ty, u8Ty, (u8) VEX_CREG_SLICE, true);
                        VexCompInstr asl;
                        memset(&asl, 0, sizeof(asl));
                        asl.op = (u8) VEX_OP_ALLOC_SLICE;
                        asl.dst = bufR;
                        asl.a = u8Ty;
                        asl.b = lenR;
                        asl.c = 1u;
                        VexComp_emit(lo, asl);
                        u16 maskR = VexComp_allocReg(lo, u64Ty, false);
                        VexCompInstr cmask;
                        memset(&cmask, 0, sizeof(cmask));
                        cmask.op = (u8) VEX_OP_CONST_I64;
                        cmask.dst = maskR;
                        cmask.imm = 255;
                        VexComp_emit(lo, cmask);
                        for (bytes fk = 0u; fk < fCount && fk < (*e).as.call.argCount; fk++) {
                            VexStr fty = (*ctorPv).fieldTypes[fk];
                            u16 fHint = VexComp_internType(lo, fty);
                            u16 valR = VexComp_lowerExpr(lo, (*e).as.call.args[fk], fHint);
                            u16 bitsR = valR;
                            if (VexStr_equalsC(fty, "f32") || VexStr_equalsC(fty, "float")) {
                                u16 f32R = VexComp_allocReg(lo, fHint, false);
                                VexCompInstr cf;
                                memset(&cf, 0, sizeof(cf));
                                cf.op = (u8) VEX_OP_CAST;
                                cf.dst = f32R;
                                cf.a = valR;
                                cf.b = fHint;
                                VexComp_emit(lo, cf);
                                u16 u32TyLocal = VexComp_internType(lo, VexStr_fromC("u32"));
                                bitsR = VexComp_allocReg(lo, u32TyLocal, false);
                                VexCompInstr bc;
                                memset(&bc, 0, sizeof(bc));
                                bc.op = (u8) VEX_OP_BITCAST;
                                bc.dst = bitsR;
                                bc.a = f32R;
                                VexComp_emit(lo, bc);
                            } else if (VexStr_equalsC(fty, "f64") || VexStr_equalsC(fty, "double")) {
                                bitsR = VexComp_allocReg(lo, u64Ty, false);
                                VexCompInstr bc;
                                memset(&bc, 0, sizeof(bc));
                                bc.op = (u8) VEX_OP_BITCAST;
                                bc.dst = bitsR;
                                bc.a = valR;
                                VexComp_emit(lo, bc);
                            }
                            for (bytes b = 0u; b < sizes[fk]; b++) {
                                u16 curR = bitsR;
                                if (b > 0u) {
                                    u16 shAmt = VexComp_allocReg(lo, u64Ty, false);
                                    VexCompInstr csh;
                                    memset(&csh, 0, sizeof(csh));
                                    csh.op = (u8) VEX_OP_CONST_I64;
                                    csh.dst = shAmt;
                                    csh.imm = (i64) (b * 8u);
                                    VexComp_emit(lo, csh);
                                    curR = VexComp_allocReg(lo, u64Ty, false);
                                    VexCompInstr shr;
                                    memset(&shr, 0, sizeof(shr));
                                    shr.op = (u8) VEX_OP_SHR;
                                    shr.dst = curR;
                                    shr.a = bitsR;
                                    shr.b = shAmt;
                                    VexComp_emit(lo, shr);
                                }
                                u16 byteR = VexComp_allocReg(lo, u8Ty, false);
                                VexCompInstr band;
                                memset(&band, 0, sizeof(band));
                                band.op = (u8) VEX_OP_BAND;
                                band.dst = byteR;
                                band.a = curR;
                                band.b = maskR;
                                VexComp_emit(lo, band);
                                u16 idxR = VexComp_allocReg(lo, i64Ty, false);
                                VexCompInstr cidx;
                                memset(&cidx, 0, sizeof(cidx));
                                cidx.op = (u8) VEX_OP_CONST_I64;
                                cidx.dst = idxR;
                                cidx.imm = (i64) (offsets[fk] + b);
                                VexComp_emit(lo, cidx);
                                VexCompInstr iset;
                                memset(&iset, 0, sizeof(iset));
                                iset.op = (u8) VEX_OP_INDEX_SET;
                                iset.flags = (u8) VEX_CIFLAG_PROVED_BOUNDS;
                                iset.dst = bufR;
                                iset.a = idxR;
                                iset.b = byteR;
                                iset.c = 1u;
                                VexComp_emit(lo, iset);
                            }
                        }
                        return bufR;
                    }
                }
                if (VexStr_equalsC(methName, "name") && (*e).as.call.argCount == 1u) {
                    readonly VexEnumDecl *en = VexComp_findEnumDecl((*lo).ov, (*lo).file, objName);
                    if (en) {
                        u16 valReg = VexComp_lowerExpr(lo, (*e).as.call.args[0], i64Ty);
                        u16 strTy = VexComp_internType(lo, VexStr_fromC("string"));
                        u16 resReg = VexComp_allocReg(lo, strTy, false);
                        u16 unkIdx = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("unknown"), 0u, 0u, 0u);
                        VexCompInstr defIns;
                        memset(&defIns, 0, sizeof(defIns));
                        defIns.op = (u8) VEX_OP_CONST_STR;
                        defIns.dst = resReg;
                        defIns.a = unkIdx;
                        VexComp_emit(lo, defIns);
                        u16 endLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        for (bytes vi = 0u; vi < (*en).variantCount; vi++) {
                            i64 vVal = ((*en).hasVariantValue && (*en).hasVariantValue[vi])
                                           ? (*en).variantValues[vi]
                                           : (i64) vi;
                            u16 cReg = VexComp_allocReg(lo, i64Ty, false);
                            VexCompInstr ci;
                            memset(&ci, 0, sizeof(ci));
                            ci.op = (u8) VEX_OP_CONST_I64;
                            ci.dst = cReg;
                            ci.imm = vVal;
                            VexComp_emit(lo, ci);
                            u16 eqReg = VexComp_allocReg(lo, boolTy, false);
                            VexCompInstr cmp;
                            memset(&cmp, 0, sizeof(cmp));
                            cmp.op = (u8) VEX_OP_CMP_EQ;
                            cmp.dst = eqReg;
                            cmp.a = valReg;
                            cmp.b = cReg;
                            VexComp_emit(lo, cmp);
                            u16 nextLbl = (*lo).nextLabel;
                            (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                            VexCompInstr br;
                            memset(&br, 0, sizeof(br));
                            br.op = (u8) VEX_OP_BR_IF_FALSE;
                            br.dst = nextLbl;
                            br.a = eqReg;
                            VexComp_emit(lo, br);
                            u16 sIdx = VexComp_internName(lo, (u8) VEX_CNAME_STR, (*en).variants[vi], 0u, 0u, 0u);
                            VexCompInstr si;
                            memset(&si, 0, sizeof(si));
                            si.op = (u8) VEX_OP_CONST_STR;
                            si.dst = resReg;
                            si.a = sIdx;
                            VexComp_emit(lo, si);
                            VexCompInstr jEnd;
                            memset(&jEnd, 0, sizeof(jEnd));
                            jEnd.op = (u8) VEX_OP_JMP;
                            jEnd.dst = endLbl;
                            VexComp_emit(lo, jEnd);
                            VexCompInstr nL;
                            memset(&nL, 0, sizeof(nL));
                            nL.op = (u8) VEX_OP_LABEL;
                            nL.dst = nextLbl;
                            VexComp_emit(lo, nL);
                        }
                        VexCompInstr eL;
                        memset(&eL, 0, sizeof(eL));
                        eL.op = (u8) VEX_OP_LABEL;
                        eL.dst = endLbl;
                        VexComp_emit(lo, eL);
                        return resReg;
                    }
                }
                if (VexStr_equalsC(objName, "Coexist") && VexStr_equalsC(methName, "is") &&
                    (*e).as.call.argCount >= 2u && (*e).as.call.args[1] &&
                    (*(*e).as.call.args[1]).kind == VEX_EXPR_IDENT) {
                    u16 valReg = VexComp_lowerExpr(lo, (*e).as.call.args[0], 0xFFFFu);
                    u16 tagReg = VexComp_allocReg(lo, i64Ty, false);
                    VexCompInstr gTag;
                    memset(&gTag, 0, sizeof(gTag));
                    gTag.op = (u8) VEX_OP_GET_FIELD;
                    gTag.dst = tagReg;
                    gTag.a = valReg;
                    gTag.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_coexist_tag"), 0u, 0u, 0u);
                    gTag.c = 8u;
                    gTag.imm = 0;
                    VexComp_emit(lo, gTag);
                    u16 expTag = VexComp_allocReg(lo, i64Ty, false);
                    VexCompInstr ct;
                    memset(&ct, 0, sizeof(ct));
                    ct.op = (u8) VEX_OP_CONST_I64;
                    ct.dst = expTag;
                    ct.imm = (i64) VexComp_coexistTypeTag((*(*e).as.call.args[1]).as.lit);
                    VexComp_emit(lo, ct);
                    u16 resB = VexComp_allocReg(lo, boolTy, false);
                    VexCompInstr eq;
                    memset(&eq, 0, sizeof(eq));
                    eq.op = (u8) VEX_OP_CMP_EQ;
                    eq.dst = resB;
                    eq.a = tagReg;
                    eq.b = expTag;
                    VexComp_emit(lo, eq);
                    return resB;
                }
                if (((VexStr_equalsC(objName, "Console") && (VexStr_equalsC(methName, "print") || VexStr_equalsC(methName, "println"))) ||
                     (VexStr_equalsC(objName, "String") && VexStr_equalsC(methName, "parse"))) &&
                    (*e).as.call.argCount == 1u) {
                    readonly VexStr *coArms = nullptr;
                    bytes coArmCount = 0u;
                    if (VexComp_resolveCoexistExprArms(lo, (*e).as.call.args[0], &coArms, &coArmCount)) {
                        u16 coReg = VexComp_lowerExpr(lo, (*e).as.call.args[0], 0xFFFFu);
                        u16 strReg = VexComp_emitCoexistToString(lo, coReg, coArms, coArmCount);
                        if (VexStr_equalsC(objName, "String")) {
                            return strReg;
                        }
                        VexCompInstr a0;
                        memset(&a0, 0, sizeof(a0));
                        a0.op = (u8) VEX_OP_ARG;
                        a0.dst = 0u;
                        a0.a = strReg;
                        VexComp_emit(lo, a0);
                        u16 pr = VexComp_allocReg(lo, voidTy, false);
                        VexCompInstr pin;
                        memset(&pin, 0, sizeof(pin));
                        pin.op = (u8) VEX_OP_CALL_BUILTIN;
                        pin.dst = pr;
                        pin.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, objName, 0u, 0u, 0u);
                        pin.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, methName, 0u, 0u, 0u);
                        pin.d = 1u;
                        VexComp_emit(lo, pin);
                        return pr;
                    }
                }
                if (VexStr_equalsC(objName, "Type") &&
                    (VexStr_equalsC(methName, "of") || VexStr_equalsC(methName, "is")) &&
                    (*e).as.call.argCount >= 1u) {
                    u16 u64Ty = VexComp_internType(lo, VexStr_fromC("u64"));
                    u16 typeTy = VexComp_internType(lo, VexStr_fromC("Type"));
                    readonly VexExpr *a0 = (*e).as.call.args[0];
                    u16 tagReg = VexComp_allocReg(lo, u64Ty, false);
                    bool a0IsTypeIdent = false;
                    if (a0 && (*a0).kind == VEX_EXPR_IDENT) {
                        u16 mvTmp = 0u;
                        if (!VexComp_findLocal(lo, (*a0).as.lit) &&
                            !VexComp_findModVarIdx((*lo).file, (*a0).as.lit, &mvTmp)) {
                            a0IsTypeIdent = true;
                        }
                    }
                    if (a0IsTypeIdent) {
                        VexCompInstr ct;
                        memset(&ct, 0, sizeof(ct));
                        ct.op = (u8) VEX_OP_CONST_I64;
                        ct.dst = tagReg;
                        ct.imm = (i64) VexComp_coexistTypeTag((*a0).as.lit);
                        VexComp_emit(lo, ct);
                    } else {
                        u16 vReg = VexComp_lowerExpr(lo, a0, 0xFFFFu);
                        VexStr vTy = VexComp_regTypeName(lo, vReg);
                        if (VexStr_equalsC(vTy, "coexist")) {
                            VexCompInstr gf;
                            memset(&gf, 0, sizeof(gf));
                            gf.op = (u8) VEX_OP_GET_FIELD;
                            gf.dst = tagReg;
                            gf.a = vReg;
                            gf.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_coexist_tag"), 0u, 0u, 0u);
                            gf.c = 8u;
                            gf.d = 0u;
                            gf.imm = 0;
                            VexComp_emit(lo, gf);
                        } else {
                            bool vSlice = vReg < (*lo).regCount && (*lo).regTypes[vReg].isSlice;
                            VexCompInstr ct;
                            memset(&ct, 0, sizeof(ct));
                            ct.op = (u8) VEX_OP_CONST_I64;
                            ct.dst = tagReg;
                            ct.imm = (i64) VexComp_coexistTypeTagEx(vTy, vSlice);
                            VexComp_emit(lo, ct);
                        }
                    }
                    if (VexStr_equalsC(methName, "of")) {
                        VexCompInstr pa;
                        memset(&pa, 0, sizeof(pa));
                        pa.op = (u8) VEX_OP_ARG;
                        pa.dst = 0u;
                        pa.a = tagReg;
                        VexComp_emit(lo, pa);
                        u16 tr = VexComp_allocReg(lo, typeTy, false);
                        VexCompInstr bi;
                        memset(&bi, 0, sizeof(bi));
                        bi.op = (u8) VEX_OP_CALL_BUILTIN;
                        bi.dst = tr;
                        bi.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("Type"), 0u, 0u, 0u);
                        bi.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("ofTag"), 0u, 0u, 0u);
                        bi.d = 1u;
                        VexComp_emit(lo, bi);
                        return tr;
                    }
                    if ((*e).as.call.argCount >= 2u) {
                        readonly VexExpr *a1 = (*e).as.call.args[1];
                        bool a1IsTypeIdent = false;
                        if (a1 && (*a1).kind == VEX_EXPR_IDENT) {
                            u16 mvTmp = 0u;
                            if (!VexComp_findLocal(lo, (*a1).as.lit) &&
                                !VexComp_findModVarIdx((*lo).file, (*a1).as.lit, &mvTmp)) {
                                a1IsTypeIdent = true;
                            }
                        }
                        if (a1IsTypeIdent) {
                            u16 tgtTag = VexComp_allocReg(lo, u64Ty, false);
                            VexCompInstr ct;
                            memset(&ct, 0, sizeof(ct));
                            ct.op = (u8) VEX_OP_CONST_I64;
                            ct.dst = tgtTag;
                            ct.imm = (i64) VexComp_coexistTypeTag((*a1).as.lit);
                            VexComp_emit(lo, ct);
                            u16 eqR = VexComp_allocReg(lo, boolTy, false);
                            VexCompInstr ce;
                            memset(&ce, 0, sizeof(ce));
                            ce.op = (u8) VEX_OP_CMP_EQ;
                            ce.dst = eqR;
                            ce.a = tagReg;
                            ce.b = tgtTag;
                            VexComp_emit(lo, ce);
                            return eqR;
                        }
                        VexCompInstr pa0;
                        memset(&pa0, 0, sizeof(pa0));
                        pa0.op = (u8) VEX_OP_ARG;
                        pa0.dst = 0u;
                        pa0.a = tagReg;
                        VexComp_emit(lo, pa0);
                        u16 tr0 = VexComp_allocReg(lo, typeTy, false);
                        VexCompInstr bi0;
                        memset(&bi0, 0, sizeof(bi0));
                        bi0.op = (u8) VEX_OP_CALL_BUILTIN;
                        bi0.dst = tr0;
                        bi0.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("Type"), 0u, 0u, 0u);
                        bi0.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("ofTag"), 0u, 0u, 0u);
                        bi0.d = 1u;
                        VexComp_emit(lo, bi0);
                        u16 tr1 = VexComp_lowerExpr(lo, a1, typeTy);
                        VexCompInstr p0;
                        memset(&p0, 0, sizeof(p0));
                        p0.op = (u8) VEX_OP_ARG;
                        p0.dst = 0u;
                        p0.a = tr0;
                        VexComp_emit(lo, p0);
                        VexCompInstr p1;
                        memset(&p1, 0, sizeof(p1));
                        p1.op = (u8) VEX_OP_ARG;
                        p1.dst = 1u;
                        p1.a = tr1;
                        VexComp_emit(lo, p1);
                        u16 eqR = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr bi1;
                        memset(&bi1, 0, sizeof(bi1));
                        bi1.op = (u8) VEX_OP_CALL_BUILTIN;
                        bi1.dst = eqR;
                        bi1.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("Type"), 0u, 0u, 0u);
                        bi1.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("equals"), 0u, 0u, 0u);
                        bi1.d = 2u;
                        VexComp_emit(lo, bi1);
                        return eqR;
                    }
                }
                bool isBuiltin = VexComp_isBuiltinClass(objName);
                if (isBuiltin && (*lo).ov) {
                    readonly VexFile *scls = vex_overseer_find_class((*lo).ov, objName);
                    readonly VexMethod *sm = nullptr;
                    if (scls) {
                        for (bytes mi = 0u; mi < (*scls).methodCount; mi = mi + 1u) {
                            readonly VexMethod *cand = &(*scls).methods[mi];
                            if (VexStr_equals((*cand).name, methName) &&
                                (*cand).paramCount == (*e).as.call.argCount) {
                                sm = cand;
                                break;
                            }
                        }
                        if (!sm) {
                            sm = vex_overseer_find_method(scls, methName);
                        }
                    }
                    if (sm && !(*sm).isIntrinsic && !(*sm).isExtern && (*sm).bodyCount > 0u) {
                        isBuiltin = false;
                    }
                }
                (*lo).methodCaps = (*lo).methodCaps | VexComp_capsForClassCall(objName);
                VexStr targetPrefix = objName;
                u16 rty = voidTy;
                bool rSlice = false;
                readonly VexFile *staticOwnerCls = nullptr;
                readonly VexMethod *tm = nullptr;
                if (!isBuiltin && (*lo).ov) {
                    readonly VexExprMeta *stMeta = vex_overseer_lookup_expr((*lo).ov, e);
                    readonly VexFile *tcls = vex_overseer_find_class((*lo).ov, objName);
                    if (tcls) {
                        readonly VexFile *ownerCls = (stMeta && (*stMeta).ownerClass) ? (*stMeta).ownerClass : tcls;
                        tm = (stMeta && (*stMeta).calleeMethod)
                                 ? (*stMeta).calleeMethod
                                 : vex_overseer_find_method(ownerCls, methName);
                        for (u32 hop = 0u; !tm && ownerCls && (*ownerCls).parentName.len > 0u && hop < 16u; hop++) {
                            ownerCls = vex_overseer_find_class((*lo).ov, (*ownerCls).parentName);
                            if (ownerCls) {
                                tm = vex_overseer_find_method(ownerCls, methName);
                            }
                        }
                        staticOwnerCls = ownerCls ? ownerCls : tcls;
                        bool isAliasedVexc = false;
                        if ((*lo).file) {
                            for (bytes ii = 0u; ii < (*(*lo).file).importCount; ii++) {
                                readonly VexImport *imp = &(*(*lo).file).imports[ii];
                                if ((*imp).isVexc && (*imp).externAlias.len > 0u &&
                                    VexStr_equals((*imp).externAlias, objName)) {
                                    isAliasedVexc = true;
                                    break;
                                }
                            }
                        }
                        if (isAliasedVexc) {
                            targetPrefix = objName;
                        } else if (ownerCls) {
                            targetPrefix = (*ownerCls).vexcSymbolPrefix.len > 0u
                                               ? (*ownerCls).vexcSymbolPrefix
                                               : (*ownerCls).className;
                        } else {
                            targetPrefix = (*tcls).vexcSymbolPrefix.len > 0u
                                               ? (*tcls).vexcSymbolPrefix
                                               : (*tcls).className;
                        }
                        if (tm && (*tm).returnType.len > 0u) {
                            VexStr retTyStr = (VexStr_equalsC((*tm).returnType, "Self") && tcls)
                                                  ? (*tcls).className
                                                  : (*tm).returnType;
                            VexStr tret;
                            VexComp_unwrapArrayType(retTyStr, (*tm).returnGenericArgs,
                                                    (*tm).returnGenericArgCount, (*tm).returnIsSlice,
                                                    &tret, &rSlice);
                            rty = VexComp_internType(lo, tret);
                        }
                    }
                } else if (VexStr_equalsC(objName, "String")) {
                    if (VexStr_equalsC(methName, "equals") || VexStr_equalsC(methName, "equalsIgnoreCase") ||
                        VexStr_equalsC(methName, "hasText") || VexStr_equalsC(methName, "startsWith") ||
                        VexStr_equalsC(methName, "endsWith") || VexStr_equalsC(methName, "contains")) {
                        rty = boolTy;
                    } else if (VexStr_equalsC(methName, "splitLine") || VexStr_equalsC(methName, "split")) {
                        rty = VexComp_internType(lo, VexStr_fromC("string"));
                        rSlice = true;
                    } else if (VexStr_equalsC(methName, "concatenate") || VexStr_equalsC(methName, "join") ||
                               VexStr_equalsC(methName, "trim") || VexStr_equalsC(methName, "toUpper") ||
                               VexStr_equalsC(methName, "toLower") || VexStr_equalsC(methName, "repeat") ||
                               VexStr_equalsC(methName, "parse") || VexStr_equalsC(methName, "buffer") ||
                               VexStr_equalsC(methName, "append") || VexStr_equalsC(methName, "appendChar") ||
                               VexStr_equalsC(methName, "appendChars") || VexStr_equalsC(methName, "appendI64") ||
                               VexStr_equalsC(methName, "appendU64") || VexStr_equalsC(methName, "clear") ||
                               VexStr_equalsC(methName, "reserve")) {
                        rty = VexComp_internType(lo, VexStr_fromC("string"));
                    } else if (VexStr_equalsC(methName, "len") || VexStr_equalsC(methName, "length") ||
                               VexStr_equalsC(methName, "size")) {
                        rty = VexComp_internType(lo, VexStr_fromC("bytes"));
                    }
                } else if (VexStr_equalsC(objName, "Console") && VexStr_equalsC(methName, "arguments")) {
                    rty = VexComp_internType(lo, VexStr_fromC("string"));
                    rSlice = true;
                } else if (VexStr_equalsC(objName, "UTF8")) {
                    if (VexStr_equalsC(methName, "fromString")) {
                        rty = VexComp_internType(lo, VexStr_fromC("u8"));
                        rSlice = true;
                    } else if (VexStr_equalsC(methName, "toString")) {
                        rty = VexComp_internType(lo, VexStr_fromC("string"));
                    } else if (VexStr_equalsC(methName, "isAlpha") || VexStr_equalsC(methName, "isDigit") ||
                               VexStr_equalsC(methName, "isHex") || VexStr_equalsC(methName, "isSpace") ||
                               VexStr_equalsC(methName, "isIdentStart") || VexStr_equalsC(methName, "isIdentPart")) {
                        rty = boolTy;
                    }
                } else if (VexStr_equalsC(objName, "Discrete")) {
                    if (VexStr_equalsC(methName, "cpuLanes")) {
                        rty = VexComp_internType(lo, VexStr_fromC("u32"));
                    } else if (VexStr_equalsC(methName, "setCPULanes")) {
                        rty = voidTy;
                    } else if (VexStr_equalsC(methName, "run")) {
                        rty = voidTy;
                        if ((*e).as.call.argCount >= 1u && (*e).as.call.args[0] &&
                            (*(*e).as.call.args[0]).kind == VEX_EXPR_IDENT) {
                            readonly VexMethod *km = vex_overseer_find_method((*lo).file, (*(*e).as.call.args[0]).as.lit);
                            if (km && (*km).returnType.len > 0u &&
                                !VexStr_equalsC((*km).returnType, "void") &&
                                !VexStr_equalsC((*km).returnType, "fn")) {
                                rty = VexComp_internType(lo, (*km).returnType);
                                rSlice = true;
                            }
                        }
                        if (!rSlice && hintTypeIdx != 0xFFFFu && hintTypeIdx != voidTy) {
                            rty = hintTypeIdx;
                            rSlice = true;
                        }
                    }
                } else if (VexStr_equalsC(objName, "Array") && VexStr_equalsC(methName, "has")) {
                    rty = boolTy;
                } else if (VexStr_equalsC(objName, "Array") && VexStr_equalsC(methName, "copy")) {
                    rty = (hintTypeIdx != 0xFFFFu && hintTypeIdx != voidTy) ? hintTypeIdx : i64Ty;
                    rSlice = true;
                } else if (VexStr_equalsC(objName, "Struct")) {
                    if (VexStr_equalsC(methName, "join") || VexStr_equalsC(methName, "innerJoin") ||
                        VexStr_equalsC(methName, "leftJoin") || VexStr_equalsC(methName, "rightJoin") ||
                        VexStr_equalsC(methName, "fullJoin") || VexStr_equalsC(methName, "semiJoin") ||
                        VexStr_equalsC(methName, "antiJoin")) {
                        rty = i64Ty;
                        rSlice = true;
                    } else if (VexStr_equalsC(methName, "pairCount") || VexStr_equalsC(methName, "groupCount") ||
                               VexStr_equalsC(methName, "distinctCount")) {
                        rty = VexComp_internType(lo, VexStr_fromC("bytes"));
                    } else if (VexStr_equalsC(methName, "leftAt") || VexStr_equalsC(methName, "rightAt")) {
                        rty = i64Ty;
                    } else if (VexStr_equalsC(methName, "hasLeft") || VexStr_equalsC(methName, "hasRight")) {
                        rty = boolTy;
                    }
                } else if (VexStr_equalsC(objName, "Object")) {
                    if (VexStr_equalsC(methName, "isNull") || VexStr_equalsC(methName, "isAlive") ||
                        VexStr_equalsC(methName, "equals")) {
                        rty = boolTy;
                    } else if (VexStr_equalsC(methName, "hash") || VexStr_equalsC(methName, "id") ||
                               VexStr_equalsC(methName, "address")) {
                        rty = VexComp_internType(lo, VexStr_fromC("u64"));
                    } else if (VexStr_equalsC(methName, "size") || VexStr_equalsC(methName, "align")) {
                        rty = VexComp_internType(lo, VexStr_fromC("bytes"));
                    } else if (VexStr_equalsC(methName, "typeName")) {
                        rty = strTy;
                    }
                } else if (VexStr_equalsC(objName, "Class") && VexStr_equalsC(methName, "of")) {
                    rty = VexComp_internType(lo, VexStr_fromC("Class"));
                } else if (VexStr_equalsC(objName, "Compiler")) {
                    if (VexStr_equalsC(methName, "load") ||
                        VexStr_equalsC(methName, "loadUntrusted") ||
                        VexStr_equalsC(methName, "loadTrusted") ||
                        VexStr_equalsC(methName, "loadSource") ||
                        VexStr_equalsC(methName, "loadFile")) {
                        rty = VexComp_internType(lo, VexStr_fromC("Class"));
                    } else if (VexStr_equalsC(methName, "lastError")) {
                        rty = VexComp_internType(lo, VexStr_fromC("string"));
                    } else if (VexStr_equalsC(methName, "unload")) {
                        rty = boolTy;
                    }
                } else if (VexStr_equalsC(objName, "RawAbi")) {
                    if (VexStr_equalsC(methName, "readI32")) {
                        rty = VexComp_internType(lo, VexStr_fromC("i32"));
                    } else {
                        rty = VexComp_internType(lo, VexStr_fromC("u64"));
                    }
                } else if (VexStr_equalsC(objName, "Function") && VexStr_equalsC(methName, "get")) {
                    rty = VexComp_internType(lo, VexStr_fromC("u64"));
                } else if (VexStr_equalsC(objName, "Class")) {
                    if (VexStr_equalsC(methName, "hasAnnotation") ||
                        VexStr_equalsC(methName, "fieldHasAnnotation") ||
                        VexStr_equalsC(methName, "methodHasAnnotation") ||
                        VexStr_equalsC(methName, "isInstance") ||
                        VexStr_equalsC(methName, "equals")) {
                        rty = boolTy;
                    } else if (VexStr_equalsC(methName, "annotationCount") ||
                               VexStr_equalsC(methName, "size")) {
                        rty = VexComp_internType(lo, VexStr_fromC("bytes"));
                    } else if (VexStr_equalsC(methName, "name") ||
                               VexStr_equalsC(methName, "annotationName") ||
                               VexStr_equalsC(methName, "annotationArg") ||
                               VexStr_equalsC(methName, "fieldAnnotationArg") ||
                               VexStr_equalsC(methName, "methodAnnotationArg")) {
                        rty = VexComp_internType(lo, VexStr_fromC("string"));
                    } else if (VexStr_equalsC(methName, "fields")) {
                        rty = VexComp_internType(lo, VexStr_fromC("Field"));
                        rSlice = true;
                    } else if (VexStr_equalsC(methName, "functions") ||
                               VexStr_equalsC(methName, "interfaces")) {
                        rty = VexComp_internType(lo, VexStr_fromC("string"));
                        rSlice = true;
                    }
                } else if (VexStr_equalsC(objName, "Field")) {
                    if (VexStr_equalsC(methName, "name")) {
                        rty = VexComp_internType(lo, VexStr_fromC("string"));
                    } else if (VexStr_equalsC(methName, "offset")) {
                        rty = VexComp_internType(lo, VexStr_fromC("bytes"));
                    } else if (VexStr_equalsC(methName, "isFinal")) {
                        rty = boolTy;
                    } else if (VexStr_equalsC(methName, "type")) {
                        rty = VexComp_internType(lo, VexStr_fromC("Type"));
                    }
                } else if (VexStr_equalsC(objName, "Type")) {
                    if (VexStr_equalsC(methName, "name")) {
                        rty = VexComp_internType(lo, VexStr_fromC("string"));
                    } else if (VexStr_equalsC(methName, "size")) {
                        rty = VexComp_internType(lo, VexStr_fromC("bytes"));
                    } else if (VexStr_equalsC(methName, "isClass") ||
                               VexStr_equalsC(methName, "isPrimitive") ||
                               VexStr_equalsC(methName, "equals") ||
                               VexStr_equalsC(methName, "is")) {
                        rty = boolTy;
                    } else if (VexStr_equalsC(methName, "asClass")) {
                        rty = VexComp_internType(lo, VexStr_fromC("Class"));
                    } else if (VexStr_equalsC(methName, "of") ||
                               VexStr_equalsC(methName, "ofTag")) {
                        rty = VexComp_internType(lo, VexStr_fromC("Type"));
                    }
                } else if (VexStr_equalsC(objName, "System")) {
                    if (VexStr_equalsC(methName, "osName") ||
                        VexStr_equalsC(methName, "arch") ||
                        VexStr_equalsC(methName, "env")) {
                        rty = VexComp_internType(lo, VexStr_fromC("string"));
                    } else if (VexStr_equalsC(methName, "cpuCount")) {
                        rty = VexComp_internType(lo, VexStr_fromC("u32"));
                    } else if (VexStr_equalsC(methName, "pageSize")) {
                        rty = VexComp_internType(lo, VexStr_fromC("bytes"));
                    } else if (VexStr_equalsC(methName, "pid") ||
                               VexStr_equalsC(methName, "currentTimeMillis") ||
                               VexStr_equalsC(methName, "nanoTime")) {
                        rty = VexComp_internType(lo, VexStr_fromC("i64"));
                    }
                } else if (hintTypeIdx != 0xFFFFu) {
                    rty = hintTypeIdx;
                }
                u16 finalArgc = VexComp_lowerCallArgsWithVariadic(lo, isBuiltin ? nullptr : tm, false, 0u,
                                                                  (*e).as.call.args, (*e).as.call.argCount);
                VexStr callStaticName = (!isBuiltin && staticOwnerCls && tm)
                                            ? VexComp_mangleOverloadMethod((*lo).arena, staticOwnerCls, tm)
                                            : methName;
                u16 objId = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, targetPrefix, 0u, 0u, 0u);
                u16 mId = VexComp_internName(lo, (u8) VEX_CNAME_STR, callStaticName, 0u, 0u, 0u);
                u16 r = rSlice ? VexComp_allocRegEx(lo, rty, rty, 0u, true)
                               : VexComp_allocReg(lo, rty, false);
                VexCompInstr ins;
                memset(&ins, 0, sizeof(ins));
                ins.op = isBuiltin ? (u8) VEX_OP_CALL_BUILTIN : (u8) VEX_OP_CALL_CLASS;
                ins.dst = r;
                ins.a = objId;
                ins.b = mId;
                ins.c = 0u;
                ins.d = finalArgc;
                VexComp_emit(lo, ins);
                if (isBuiltin && VexStr_equalsC(objName, "String") && (*e).as.call.argCount >= 1u &&
                    (VexStr_equalsC(methName, "append") || VexStr_equalsC(methName, "appendChar") ||
                     VexStr_equalsC(methName, "appendChars") || VexStr_equalsC(methName, "appendI64") ||
                     VexStr_equalsC(methName, "appendU64") || VexStr_equalsC(methName, "clear") ||
                     VexStr_equalsC(methName, "reserve"))) {
                    readonly VexExpr *a0e = (*e).as.call.args[0];
                    if (a0e && (*a0e).kind == VEX_EXPR_IDENT) {
                        readonly VexCompLocal *loc = VexComp_findLocal(lo, (*a0e).as.lit);
                        if (loc) {
                            VexCompInstr wb;
                            memset(&wb, 0, sizeof(wb));
                            wb.op = (u8) VEX_OP_MOV;
                            wb.dst = (*loc).reg;
                            wb.a = r;
                            VexComp_emit(lo, wb);
                        } else {
                            u16 mvIdx = 0u;
                            if (VexComp_findModVarIdx((*lo).file, (*a0e).as.lit, &mvIdx)) {
                                VexCompInstr sm;
                                memset(&sm, 0, sizeof(sm));
                                sm.op = (u8) VEX_OP_SET_MODVAR;
                                sm.dst = mvIdx;
                                sm.a = r;
                                VexComp_emit(lo, sm);
                            }
                        }
                    } else if (a0e && (*a0e).kind == VEX_EXPR_MEMBER) {
                        u16 oReg = VexComp_lowerExpr(lo, (*a0e).as.member.object, 0xFFFFu);
                        u16 fId = VexComp_internName(lo, (u8) VEX_CNAME_STR, (*a0e).as.member.field, 0u, 0u, 0u);
                        u32 fOff = 0u;
                        u32 fSz = 16u;
                        bool fIsH = false;
                        (discard) VexComp_findFieldInfo(lo, VexComp_regTypeName(lo, oReg), (*a0e).as.member.field, &fOff, &fSz, &fIsH);
                        VexCompInstr sf;
                        memset(&sf, 0, sizeof(sf));
                        sf.op = (u8) VEX_OP_SET_FIELD;
                        sf.dst = oReg;
                        sf.a = fId;
                        sf.b = r;
                        sf.c = (u16) fSz;
                        sf.d = fIsH ? 1u : 0u;
                        sf.imm = (i64) fOff;
                        VexComp_emit(lo, sf);
                    }
                }
                return r;
            }
            return VexComp_allocReg(lo, voidTy, false);
        }
        case VEX_EXPR_VIEW_LIT: {
            if (hintTypeIdx != 0xFFFFu && hintTypeIdx < (*(*lo).unit).nameCount &&
                VexStr_equalsC((*(*lo).unit).names[hintTypeIdx].text, "range") &&
                (*e).as.viewLit.itemCount == 2u) {
                u16 sReg = VexComp_lowerExpr(lo, (*e).as.viewLit.items[0], i64Ty);
                u16 eReg = VexComp_lowerExpr(lo, (*e).as.viewLit.items[1], i64Ty);
                u16 r = VexComp_allocReg(lo, hintTypeIdx, false);
                VexCompInstr rm;
                memset(&rm, 0, sizeof(rm));
                rm.op = (u8) VEX_OP_RANGE_MAKE;
                rm.dst = r;
                rm.a = sReg;
                rm.b = eReg;
                VexComp_emit(lo, rm);
                return r;
            }
            u16 elemTy = (hintTypeIdx != 0xFFFFu && hintTypeIdx < (*(*lo).unit).nameCount)
                             ? hintTypeIdx
                             : i64Ty;
            bytes nItems = (*e).as.viewLit.itemCount;
            u16 firstValReg = 0xFFFFu;
            if (hintTypeIdx == 0xFFFFu && nItems > 0u) {
                firstValReg = VexComp_lowerExpr(lo, (*e).as.viewLit.items[0], 0xFFFFu);
                if (firstValReg < (*lo).regCount) {
                    elemTy = (*lo).regTypes[firstValReg].typeIdx;
                }
            }
            VexStr elemTyStr = elemTy < (*(*lo).unit).nameCount
                                   ? (*(*lo).unit).names[elemTy].text
                                   : VexStr_fromC("i64");
            u32 elemSz = VexComp_typeByteSize((*lo).ov, elemTyStr);
            if (elemSz == 0u) {
                elemSz = 8u;
            }
            u16 lenReg = VexComp_allocReg(lo, i64Ty, false);
            VexCompInstr cl;
            memset(&cl, 0, sizeof(cl));
            cl.op = (u8) VEX_OP_CONST_I64;
            cl.dst = lenReg;
            cl.imm = (i64) nItems;
            VexComp_emit(lo, cl);
            u16 arrReg = VexComp_allocReg(lo, elemTy, true);
            VexCompInstr al;
            memset(&al, 0, sizeof(al));
            al.op = (u8) VEX_OP_ALLOC_SLICE;
            al.dst = arrReg;
            al.a = elemTy;
            al.b = lenReg;
            al.c = (u16) elemSz;
            VexComp_emit(lo, al);
            for (bytes vi = 0u; vi < nItems; vi++) {
                u16 vReg = (vi == 0u && firstValReg != 0xFFFFu)
                               ? firstValReg
                               : VexComp_lowerExpr(lo, (*e).as.viewLit.items[vi], elemTy);
                u16 idxReg = VexComp_allocReg(lo, i64Ty, false);
                VexCompInstr ci;
                memset(&ci, 0, sizeof(ci));
                ci.op = (u8) VEX_OP_CONST_I64;
                ci.dst = idxReg;
                ci.imm = (i64) vi;
                VexComp_emit(lo, ci);
                VexCompInstr iset;
                memset(&iset, 0, sizeof(iset));
                iset.op = (u8) VEX_OP_INDEX_SET;
                iset.flags = (u8) VEX_CIFLAG_PROVED_BOUNDS;
                iset.dst = arrReg;
                iset.a = idxReg;
                iset.b = vReg;
                iset.c = (u16) elemSz;
                VexComp_emit(lo, iset);
            }
            return arrReg;
        }
        default: {
            u16 r = VexComp_allocReg(lo, i32Ty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_I64;
            ins.dst = r;
            ins.imm = 0;
            VexComp_emit(lo, ins);
            return r;
        }
    }
}

static fn VexComp_emitLabel(VexCompLowerer *lo, u16 lbl)
{
    VexCompInstr ins;
    memset(&ins, 0, sizeof(ins));
    ins.op = (u8) VEX_OP_LABEL;
    ins.dst = lbl;
    VexComp_emit(lo, ins);
}

static u8 VexComp_assignBinOp(VexTokenKind tok)
{
    switch (tok) {
        case VEX_TOK_MINUS_ASSIGN:   return (u8) VEX_OP_SUB;
        case VEX_TOK_STAR_ASSIGN:    return (u8) VEX_OP_MUL;
        case VEX_TOK_SLASH_ASSIGN:   return (u8) VEX_OP_DIV;
        case VEX_TOK_PERCENT_ASSIGN: return (u8) VEX_OP_MOD;
        case VEX_TOK_AMP_ASSIGN:     return (u8) VEX_OP_BAND;
        case VEX_TOK_PIPE_ASSIGN:    return (u8) VEX_OP_BOR;
        case VEX_TOK_CARET_ASSIGN:   return (u8) VEX_OP_BXOR;
        case VEX_TOK_SHL_ASSIGN:     return (u8) VEX_OP_SHL;
        case VEX_TOK_SHR_ASSIGN:     return (u8) VEX_OP_SHR;
        default:                     return (u8) VEX_OP_ADD;
    }
}

static bool VexComp_stmtMentionsIdent(readonly VexStmt *s, VexStr name);

static bool VexComp_exprMentionsIdent(readonly VexExpr *e, VexStr name)
{
    if (!e) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_IDENT:
            return VexStr_equals((*e).as.lit, name);
        case VEX_EXPR_UNARY:
            return VexComp_exprMentionsIdent((*e).as.unary.operand, name);
        case VEX_EXPR_BINARY:
            return VexComp_exprMentionsIdent((*e).as.binary.left, name) ||
                   VexComp_exprMentionsIdent((*e).as.binary.right, name);
        case VEX_EXPR_TERNARY:
            return VexComp_exprMentionsIdent((*e).as.ternary.cond, name) ||
                   VexComp_exprMentionsIdent((*e).as.ternary.thenExpr, name) ||
                   VexComp_exprMentionsIdent((*e).as.ternary.elseExpr, name);
        case VEX_EXPR_CAST:
            return VexComp_exprMentionsIdent((*e).as.cast.operand, name);
        case VEX_EXPR_MEMBER:
            return VexComp_exprMentionsIdent((*e).as.member.object, name);
        case VEX_EXPR_INDEX:
            return VexComp_exprMentionsIdent((*e).as.index.object, name) ||
                   VexComp_exprMentionsIdent((*e).as.index.index, name);
        case VEX_EXPR_SLICE:
            return VexComp_exprMentionsIdent((*e).as.slice.object, name) ||
                   VexComp_exprMentionsIdent((*e).as.slice.start, name) ||
                   VexComp_exprMentionsIdent((*e).as.slice.end, name);
        case VEX_EXPR_CALL: {
            if (VexComp_exprMentionsIdent((*e).as.call.callee, name)) {
                return true;
            }
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (VexComp_exprMentionsIdent((*e).as.call.args[i], name)) {
                    return true;
                }
            }
            return false;
        }
        case VEX_EXPR_VIEW_LIT: {
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                if (VexComp_exprMentionsIdent((*e).as.viewLit.items[i], name)) {
                    return true;
                }
            }
            return false;
        }
        case VEX_EXPR_LAMBDA: {
            for (bytes i = 0u; i < (*e).as.lambda.bodyCount; i++) {
                if (VexComp_stmtMentionsIdent((*e).as.lambda.body[i], name)) {
                    return true;
                }
            }
            return false;
        }
        default:
            return false;
    }
}

static bool VexComp_stmtsMentionIdent(VexStmt *readonly *stmts, bytes startIdx, bytes count, VexStr name)
{
    for (bytes i = startIdx; i < count; i++) {
        if (VexComp_stmtMentionsIdent(stmts[i], name)) {
            return true;
        }
    }
    return false;
}

static bool VexComp_stmtMentionsIdent(readonly VexStmt *s, VexStr name)
{
    if (!s) {
        return false;
    }
    switch ((*s).kind) {
        case VEX_STMT_VAR_DECL:
            return VexComp_exprMentionsIdent((*s).as.varDecl.init, name);
        case VEX_STMT_ASSIGN:
            return VexComp_exprMentionsIdent((*s).as.assign.target, name) ||
                   VexComp_exprMentionsIdent((*s).as.assign.value, name);
        case VEX_STMT_EXPR:
            return VexComp_exprMentionsIdent((*s).as.exprStmt.expr, name);
        case VEX_STMT_RETURN:
            return VexComp_exprMentionsIdent((*s).as.ret.value, name);
        case VEX_STMT_DECONSTRUCT:
            return VexComp_exprMentionsIdent((*s).as.decon.target, name) ||
                   ((*s).as.decon.replacement && VexComp_exprMentionsIdent((*s).as.decon.replacement, name));
        case VEX_STMT_IF:
            return VexComp_exprMentionsIdent((*s).as.ifStmt.cond, name) ||
                   VexComp_stmtsMentionIdent((*s).as.ifStmt.thenStmts, 0u, (*s).as.ifStmt.thenCount, name) ||
                   VexComp_stmtsMentionIdent((*s).as.ifStmt.elseStmts, 0u, (*s).as.ifStmt.elseCount, name);
        case VEX_STMT_WHILE:
            return VexComp_exprMentionsIdent((*s).as.whileStmt.cond, name) ||
                   VexComp_stmtsMentionIdent((*s).as.whileStmt.body, 0u, (*s).as.whileStmt.bodyCount, name);
        case VEX_STMT_FOR_IN:
            return VexComp_exprMentionsIdent((*s).as.forIn.iterable, name) ||
                   VexComp_stmtsMentionIdent((*s).as.forIn.body, 0u, (*s).as.forIn.bodyCount, name);
        case VEX_STMT_FOR_C: {
            for (bytes i = 0u; i < (*s).as.forC.initCount; i++) {
                if (VexComp_exprMentionsIdent((*s).as.forC.inits[i].init, name)) {
                    return true;
                }
            }
            return VexComp_exprMentionsIdent((*s).as.forC.cond, name) ||
                   VexComp_exprMentionsIdent((*s).as.forC.step, name) ||
                   VexComp_stmtMentionsIdent((*s).as.forC.stepStmt, name) ||
                   VexComp_stmtsMentionIdent((*s).as.forC.body, 0u, (*s).as.forC.bodyCount, name);
        }
        case VEX_STMT_SWITCH: {
            if (VexComp_exprMentionsIdent((*s).as.switchStmt.expr, name)) {
                return true;
            }
            for (bytes i = 0u; i < (*s).as.switchStmt.caseCount; i++) {
                readonly VexSwitchCase *arm = &(*s).as.switchStmt.cases[i];
                for (bytes v = 0u; v < (*arm).valueCount; v++) {
                    if (VexComp_exprMentionsIdent((*arm).values[v], name)) {
                        return true;
                    }
                }
                if ((*arm).guard && VexComp_exprMentionsIdent((*arm).guard, name)) {
                    return true;
                }
                if (VexComp_stmtsMentionIdent((*arm).body, 0u, (*arm).bodyCount, name)) {
                    return true;
                }
            }
            return false;
        }
        case VEX_STMT_BLOCK:
            return VexComp_stmtsMentionIdent((*s).as.block.stmts, 0u, (*s).as.block.count, name);
        default:
            return true;
    }
}

static fn VexComp_emitSingleAutoDrop(VexCompLowerer *lo, VexCompLocal *loc, bool consumeFlag)
{
    if (!loc || !(*loc).autoDrop) {
        return;
    }
    u16 tr = (*loc).reg;

    u16 dkind = (u16) VEX_DECON_OBJ;
    if ((*lo).regTypes[tr].isSlice) {
        dkind = (u16) VEX_DECON_SLICE;
    } else if (VexStr_equalsC(VexComp_regTypeName(lo, tr), "string")) {
        dkind = (u16) VEX_DECON_STRING;
    } else if (((*lo).regTypes[tr].regFlags & VEX_CREG_SECURE) != 0u) {
        dkind = (u16) VEX_DECON_SECURE;
    } else if (((*lo).regTypes[tr].regFlags & VEX_CREG_TRANSIENT) != 0u) {
        dkind = (u16) VEX_DECON_TRANSIENT;
    } else if (((*lo).regTypes[tr].regFlags & VEX_CREG_PAGED) != 0u) {
        dkind = (u16) VEX_DECON_PAGED;
    }
    VexCompInstr dc;
    memset(&dc, 0, sizeof(dc));
    dc.op = (u8) VEX_OP_DECONSTRUCT;
    dc.a = tr;
    dc.b = dkind;
    VexComp_emit(lo, dc);
    if (consumeFlag) {
        (*loc).autoDrop = false;
    }
}

static fn VexComp_emitAutoDropsDownTo(VexCompLowerer *lo, bytes targetDepth, bool consumeFlag)
{
    for (bytes i = (*lo).localCount; i > targetDepth; i--) {
        VexComp_emitSingleAutoDrop(lo, &(*lo).locals[i - 1u], consumeFlag);
    }
}

static fn VexComp_lowerStmts(VexCompLowerer *lo, VexStmt *readonly *stmts, bytes count, u16 retTypeIdx)
{
    u16 i64Ty = VexComp_internType(lo, VexStr_fromC("i64"));
    u16 boolTy = VexComp_internType(lo, VexStr_fromC("bool"));
    bytes savedEntryLocs = (*lo).localCount;

    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        u32 prevLine = (*lo).curLine;
        u32 prevCol = (*lo).curCol;
        if ((*s).line > 0u) {
            (*lo).curLine = (*s).line;
            (*lo).curCol = (*s).col;
            if ((*lo).emitTrace) {
                VexComp_emitTraceSetLoc(lo, (*s).line, (*s).col);
            }
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL: {
                if ((*s).as.varDecl.isFnVar) {
                    u16 u64Ty = VexComp_internType(lo, VexStr_fromC("u64"));
                    u16 fnRetTy = (*s).as.varDecl.fnReturnType.len > 0u
                                      ? VexComp_internType(lo, (*s).as.varDecl.fnReturnType)
                                      : VexComp_internType(lo, VexStr_fromC("void"));
                    u16 vreg = VexComp_allocReg(lo, u64Ty, false);
                    if ((*s).as.varDecl.init) {
                        u16 rhs = VexComp_lowerExpr(lo, (*s).as.varDecl.init, u64Ty);
                        VexCompInstr mov;
                        memset(&mov, 0, sizeof(mov));
                        mov.op = (u8) VEX_OP_MOV;
                        mov.dst = vreg;
                        mov.a = rhs;
                        VexComp_emit(lo, mov);
                    }
                    VexComp_pushLocalEx(lo, (*s).as.varDecl.varName, vreg, u64Ty, 0u, 0u, false);
                    if ((*lo).localCount > 0u) {
                        (*lo).locals[(*lo).localCount - 1u].isFnVar = true;
                        (*lo).locals[(*lo).localCount - 1u].fnRetTypeIdx = fnRetTy;
                    }
                    break;
                }
                VexStr tname = (*s).as.varDecl.typeName;
                u16 vty = VexComp_internType(lo, tname);
                if (VexComp_isPagedType(tname)) {
                    VexStr rawArg = (*s).as.varDecl.genericArgCount > 0u
                                        ? (*s).as.varDecl.genericArgs[0]
                                        : VexStr_fromC("u64");
                    VexStr elemStr = VexComp_pagedInnerElem(rawArg);
                    u16 elemTy = VexComp_internType(lo, elemStr);
                    u16 vreg = VexComp_allocRegEx(lo, vty, elemTy, (u8) VEX_CREG_PAGED, false);
                    bool hasInit = (*s).as.varDecl.init != nullptr;
                    u16 rhs = 0u;
                    if (hasInit) {
                        u16 initHint = elemTy;
                        if ((*(*s).as.varDecl.init).kind == VEX_EXPR_IDENT) {
                            readonly VexCompLocal *initLoc =
                                VexComp_findLocal(lo, (*(*s).as.varDecl.init).as.lit);
                            if (initLoc && ((*initLoc).regFlags & VEX_CREG_PAGED) != 0u) {
                                initHint = vty;
                            }
                        }
                        rhs = VexComp_lowerExpr(lo, (*s).as.varDecl.init, initHint);
                        if (VexComp_isPagedType(VexComp_regTypeName(lo, rhs))) {
                            VexCompInstr mv;
                            memset(&mv, 0, sizeof(mv));
                            mv.op = (u8) VEX_OP_MOV;
                            mv.dst = vreg;
                            mv.a = rhs;
                            VexComp_emit(lo, mv);
                            VexComp_pushLocalEx(lo, (*s).as.varDecl.varName, vreg, vty, elemTy,
                                                (u8) VEX_CREG_PAGED, false);
                            break;
                        }
                    }
                    u16 szReg = VexComp_allocReg(lo, i64Ty, false);
                    VexCompInstr csz;
                    memset(&csz, 0, sizeof(csz));
                    csz.op = (u8) VEX_OP_CONST_I64;
                    csz.dst = szReg;
                    csz.imm = VexStr_equalsC(elemStr, "string")
                                  ? 1
                                  : (i64) VexComp_typeByteSize((*lo).ov, elemStr);
                    VexComp_emit(lo, csz);
                    VexCompInstr pa0;
                    memset(&pa0, 0, sizeof(pa0));
                    pa0.op = (u8) VEX_OP_ARG;
                    pa0.dst = 0u;
                    pa0.a = szReg;
                    VexComp_emit(lo, pa0);
                    VexCompInstr ac;
                    memset(&ac, 0, sizeof(ac));
                    ac.op = (u8) VEX_OP_CALL_BUILTIN;
                    ac.dst = vreg;
                    ac.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("Paged"), 0u, 0u, 0u);
                    ac.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_alloc"), 0u, 0u, 0u);
                    ac.d = 1u;
                    VexComp_emit(lo, ac);
                    if (hasInit) {
                        VexCompInstr wa0;
                        memset(&wa0, 0, sizeof(wa0));
                        wa0.op = (u8) VEX_OP_ARG;
                        wa0.dst = 0u;
                        wa0.a = vreg;
                        VexComp_emit(lo, wa0);
                        VexCompInstr wa1;
                        memset(&wa1, 0, sizeof(wa1));
                        wa1.op = (u8) VEX_OP_ARG;
                        wa1.dst = 1u;
                        wa1.a = rhs;
                        VexComp_emit(lo, wa1);
                        VexCompInstr wc;
                        memset(&wc, 0, sizeof(wc));
                        wc.op = (u8) VEX_OP_CALL_BUILTIN;
                        wc.dst = VexComp_allocReg(lo, VexComp_internType(lo, VexStr_fromC("void")), false);
                        wc.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("Paged"), 0u, 0u, 0u);
                        wc.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_writeSlice"), 0u, 0u, 0u);
                        wc.d = 2u;
                        VexComp_emit(lo, wc);
                    }
                    VexComp_pushLocalEx(lo, (*s).as.varDecl.varName, vreg, vty, elemTy, (u8) VEX_CREG_PAGED, false);
                    if ((*lo).localCount > 0u && (*lo).mir &&
                        vex_mir_lookup_proof((*lo).mir, s, VEX_CHECK_AUTO_DROP) == VEX_PROOF_SAFE) {
                        (*lo).locals[(*lo).localCount - 1u].autoDrop = true;
                    }
                    break;
                }
                bool isSec = VexComp_isSecureType(tname);
                bool isTr = VexComp_isTransientType(tname);
                if (isSec || isTr) {
                    (*lo).methodTouchesSecure = true;
                    VexStr elemStr = (*s).as.varDecl.genericArgCount > 0u
                                         ? (*s).as.varDecl.genericArgs[0]
                                         : VexStr_fromC("i64");
                    u16 elemTy = VexComp_internType(lo, elemStr);
                    u8 rflags = isTr ? (u8) VEX_CREG_TRANSIENT : (u8) VEX_CREG_SECURE;
                    u16 vreg = VexComp_allocRegEx(lo, vty, elemTy, rflags, (*s).as.varDecl.isSlice);
                    VexCompInstr sa;
                    memset(&sa, 0, sizeof(sa));
                    sa.op = (u8) VEX_OP_SECURE_ALLOC;
                    sa.dst = vreg;
                    sa.a = elemTy;
                    sa.b = isTr ? 1u : 0u;
                    sa.imm = (i64) VexComp_typeByteSize((*lo).ov, elemStr);
                    VexComp_emit(lo, sa);
                    if ((*s).as.varDecl.init) {
                        u16 rhs = VexComp_lowerExpr(lo, (*s).as.varDecl.init, elemTy);
                        VexCompInstr sw;
                        memset(&sw, 0, sizeof(sw));
                        sw.op = (u8) VEX_OP_SECURE_WRITE;
                        sw.dst = vreg;
                        sw.a = rhs;
                        VexComp_emit(lo, sw);
                    }
                    VexComp_pushLocalEx(lo, (*s).as.varDecl.varName, vreg, vty, elemTy, rflags,
                                        (*s).as.varDecl.isSlice);
                    if ((*lo).localCount > 0u && (*lo).mir &&
                        vex_mir_lookup_proof((*lo).mir, s, VEX_CHECK_AUTO_DROP) == VEX_PROOF_SAFE) {
                        (*lo).locals[(*lo).localCount - 1u].autoDrop = true;
                    }
                    break;
                }
                if (!(*s).as.varDecl.isSlice && VexComp_isTryType(tname)) {
                    u16 okTy = i64Ty;
                    bool okSl = false;
                    bool okPg = false;
                    u16 okPgElem = 0u;
                    u16 errTy = VexComp_internType(lo, VexStr_fromC("Error"));
                    bool errSl = false;
                    if ((*s).as.varDecl.genericArgCount >= 1u) {
                        VexComp_parseTryArgEx(lo, (*s).as.varDecl.genericArgs[0], &okTy, &okSl, &okPg, &okPgElem);
                    }
                    if ((*s).as.varDecl.genericArgCount >= 2u) {
                        VexComp_parseTryArg(lo, (*s).as.varDecl.genericArgs[1], &errTy, &errSl);
                    }
                    u16 vreg = 0u;
                    if ((*s).as.varDecl.init) {
                        u16 initHint = 0xFFFFu;
                        if (okPg && (*(*s).as.varDecl.init).kind == VEX_EXPR_IDENT) {
                            readonly VexCompLocal *il = VexComp_findLocal(lo, (*(*s).as.varDecl.init).as.lit);
                            if (il && ((*il).regFlags & VEX_CREG_PAGED) != 0u) {
                                initHint = okTy;
                            }
                        }
                        u16 rhs = VexComp_lowerExpr(lo, (*s).as.varDecl.init, initHint);
                        VexStr rhsTyStr = VexComp_regTypeName(lo, rhs);
                        if (VexComp_isTryType(rhsTyStr)) {
                            vreg = rhs;
                        } else {
                            bool isErr = VexComp_tryIsErrReg(lo, rhs, errTy, errSl);
                            u32 psz = VexComp_tryPayloadSize(lo, isErr ? errTy : okTy, isErr ? errSl : okSl);
                            if (!isErr && okPg) {
                                VexComp_clearIdentAutoDrop(lo, (*s).as.varDecl.init);
                            }
                            vreg = VexComp_emitWrapTry(lo, vty, rhs, !isErr, psz);
                        }
                    } else {
                        u16 zReg = VexComp_allocReg(lo, i64Ty, false);
                        VexCompInstr cz;
                        memset(&cz, 0, sizeof(cz));
                        cz.op = (u8) VEX_OP_CONST_I64;
                        cz.dst = zReg;
                        cz.imm = 0;
                        VexComp_emit(lo, cz);
                        vreg = VexComp_emitWrapTry(lo, vty, zReg, false, 8u);
                    }
                    VexComp_pushLocalEx(lo, (*s).as.varDecl.varName, vreg, vty, okTy, 0u, false);
                    if ((*lo).localCount > 0u) {
                        (*lo).locals[(*lo).localCount - 1u].tryErrTypeIdx = errTy;
                        (*lo).locals[(*lo).localCount - 1u].tryOkIsSlice = okSl;
                        (*lo).locals[(*lo).localCount - 1u].tryOkIsPaged = okPg;
                        (*lo).locals[(*lo).localCount - 1u].tryOkPagedElemIdx = okPgElem;
                        (*lo).locals[(*lo).localCount - 1u].tryErrIsSlice = errSl;
                    }
                    break;
                }
                if (!(*s).as.varDecl.isSlice && VexComp_isCoexistType(tname)) {
                    u16 vreg = 0u;
                    if ((*s).as.varDecl.init) {
                        u16 armHint = VexComp_coexistHintForExpr(lo, (*s).as.varDecl.init,
                                                                 (*s).as.varDecl.genericArgs,
                                                                 (*s).as.varDecl.genericArgCount);
                        u16 rhs = VexComp_lowerExpr(lo, (*s).as.varDecl.init, armHint);
                        VexStr rhsTyStr = VexComp_regTypeName(lo, rhs);
                        if (VexComp_isCoexistType(rhsTyStr)) {
                            vreg = rhs;
                        } else {
                            bool rhsSl = rhs < (*lo).regCount && (*lo).regTypes[rhs].isSlice;
                            VexComp_clearIdentAutoDrop(lo, (*s).as.varDecl.init);
                            vreg = VexComp_emitWrapCoexist(lo, vty, rhs, rhsTyStr, rhsSl);
                        }
                    } else {
                        u16 zReg = VexComp_allocReg(lo, i64Ty, false);
                        VexCompInstr cz;
                        memset(&cz, 0, sizeof(cz));
                        cz.op = (u8) VEX_OP_CONST_I64;
                        cz.dst = zReg;
                        cz.imm = 0;
                        VexComp_emit(lo, cz);
                        VexStr firstArm = (*s).as.varDecl.genericArgCount > 0u
                                              ? (*s).as.varDecl.genericArgs[0]
                                              : VexStr_fromC("i64");
                        vreg = VexComp_emitWrapCoexist(lo, vty, zReg, firstArm, false);
                    }
                    VexComp_pushLocalEx(lo, (*s).as.varDecl.varName, vreg, vty, 0u, 0u, false);
                    if ((*lo).localCount > 0u) {
                        (*lo).locals[(*lo).localCount - 1u].coexistArms = (*s).as.varDecl.genericArgs;
                        (*lo).locals[(*lo).localCount - 1u].coexistArmCount = (*s).as.varDecl.genericArgCount;
                    }
                    break;
                }
                if (VexStr_equalsC(tname, "reactive")) {
                    VexStr elemStr = (*s).as.varDecl.genericArgCount > 0u
                                         ? (*s).as.varDecl.genericArgs[0]
                                         : VexStr_fromC("i64");
                    u16 elemTy = VexComp_internType(lo, elemStr);
                    u32 baseSz = 24u;
                    if ((*lo).ov) {
                        readonly VexFile *rCls = vex_overseer_find_class((*lo).ov, VexStr_fromC("Reactive"));
                        if (rCls) {
                            bytes szB = 0u;
                            bytes alB = 0u;
                            bytes padB = 0u;
                            if (Substrate_computeClassLayout((*lo).ov, rCls, (*lo).arena, nullptr, nullptr,
                                                             &szB, &alB, &padB) && szB > baseSz) {
                                baseSz = (u32) szB;
                            }
                        }
                    }
                    u16 vreg = VexComp_allocRegEx(lo, vty, elemTy, 0u, false);
                    VexCompInstr al;
                    memset(&al, 0, sizeof(al));
                    al.op = (u8) VEX_OP_ALLOC_OBJ;
                    al.dst = vreg;
                    al.a = vty;
                    al.imm = (i64) (baseSz + 8u);
                    VexComp_emit(lo, al);
                    if ((*s).as.varDecl.init) {
                        u16 rhs = VexComp_lowerExpr(lo, (*s).as.varDecl.init, elemTy);
                        VexCompInstr sf;
                        memset(&sf, 0, sizeof(sf));
                        sf.op = (u8) VEX_OP_SET_FIELD;
                        sf.dst = vreg;
                        sf.a = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("value"), 0u, 0u, 0u);
                        sf.b = rhs;
                        sf.c = 8u;
                        sf.imm = (i64) baseSz;
                        VexComp_emit(lo, sf);
                    }
                    VexComp_pushLocalEx(lo, (*s).as.varDecl.varName, vreg, vty, elemTy, 0u, false);
                    break;
                }
                if ((VexStr_equalsC(tname, "array") || (*s).as.varDecl.isSlice) &&
                    (*s).as.varDecl.init &&
                    (*(*s).as.varDecl.init).kind == VEX_EXPR_CALL &&
                    (*(*s).as.varDecl.init).as.call.callee &&
                    (*(*(*s).as.varDecl.init).as.call.callee).kind == VEX_EXPR_IDENT &&
                    VexStr_equalsC((*(*(*s).as.varDecl.init).as.call.callee).as.lit, "Array")) {
                    VexStr elemStr = (*s).as.varDecl.isSlice
                                         ? tname
                                         : ((*s).as.varDecl.genericArgCount > 0u
                                                ? (*s).as.varDecl.genericArgs[0]
                                                : VexStr_fromC("i64"));
                    u16 elemTy = VexComp_internType(lo, elemStr);
                    u16 vreg = VexComp_emitAllocArrayND(lo, elemStr,
                                                        (*(*s).as.varDecl.init).as.call.args,
                                                        (*(*s).as.varDecl.init).as.call.argCount);
                    VexComp_pushLocalEx(lo, (*s).as.varDecl.varName, vreg, elemTy, elemTy, 0u, true);
                    if ((*lo).localCount > 0u && (*lo).mir &&
                        vex_mir_lookup_proof((*lo).mir, s, VEX_CHECK_AUTO_DROP) == VEX_PROOF_SAFE) {
                        (*lo).locals[(*lo).localCount - 1u].autoDrop = true;
                    }
                    break;
                }
                VexStr unwrappedVty;
                bool vIsSlice = false;
                VexComp_unwrapArrayType(tname, (*s).as.varDecl.genericArgs, (*s).as.varDecl.genericArgCount,
                                        (*s).as.varDecl.isSlice, &unwrappedVty, &vIsSlice);
                if (vIsSlice && !(*s).as.varDecl.isSlice) {
                    vty = VexComp_internType(lo, unwrappedVty);
                }
                u16 vElemTy = 0u;
                if (!vIsSlice && (*s).as.varDecl.genericArgCount > 0u) {
                    vElemTy = VexComp_internType(lo, (*s).as.varDecl.genericArgs[0]);
                }
                u16 vreg = vIsSlice
                               ? VexComp_allocRegEx(lo, vty, vty, 0u, true)
                               : VexComp_allocRegEx(lo, vty, vElemTy, 0u, false);
                if ((*s).as.varDecl.init && vIsSlice &&
                    (*(*s).as.varDecl.init).kind == VEX_EXPR_EMPTY_BLOCK) {
                    VexCompInstr z;
                    memset(&z, 0, sizeof(z));
                    z.op = (u8) VEX_OP_CONST_NULL;
                    z.dst = vreg;
                    VexComp_emit(lo, z);
                } else if ((*s).as.varDecl.init) {
                    u16 rhs = VexComp_lowerExpr(lo, (*s).as.varDecl.init, vty);
                    u32 declFixedCap = 0u;
                    if (!vIsSlice && vex_prim_is_varutf8(tname, &declFixedCap) && (declFixedCap == 32u || declFixedCap == 64u)) {
                        VexCompInstr a0;
                        memset(&a0, 0, sizeof(a0));
                        a0.op = (u8) VEX_OP_ARG;
                        a0.dst = 0u;
                        a0.a = rhs;
                        VexComp_emit(lo, a0);
                        VexCompInstr fc;
                        memset(&fc, 0, sizeof(fc));
                        fc.op = (u8) VEX_OP_CALL_BUILTIN;
                        fc.dst = vreg;
                        fc.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("String"), 0u, 0u, 0u);
                        fc.b = VexComp_internName(lo, (u8) VEX_CNAME_STR,
                                                  VexStr_fromC(declFixedCap == 32u ? "fixed32" : "fixed64"), 0u, 0u, 0u);
                        fc.d = 1u;
                        VexComp_emit(lo, fc);
                    } else {
                        VexCompInstr mov;
                        memset(&mov, 0, sizeof(mov));
                        u32 subLaneW = !vIsSlice ? VexComp_bitLaneWidth(tname) : 0u;
                        if (subLaneW > 0u && subLaneW < 8u) {
                            mov.op = (u8) VEX_OP_BITCAST;
                            mov.dst = vreg;
                            mov.a = rhs;
                            mov.b = vty;
                        } else {
                            mov.op = (u8) VEX_OP_MOV;
                            mov.dst = vreg;
                            mov.a = rhs;
                        }
                        VexComp_emit(lo, mov);
                    }
                    if (vIsSlice && rhs < (*lo).regCount && (*lo).regTypes[rhs].elemTypeIdx != 0u) {
                        (*lo).regTypes[vreg].elemTypeIdx = (*lo).regTypes[rhs].elemTypeIdx;
                    }
                } else {
                    VexCompInstr z;
                    memset(&z, 0, sizeof(z));
                    z.op = (u8) VEX_OP_CONST_NULL;
                    z.dst = vreg;
                    VexComp_emit(lo, z);
                }
                VexComp_pushLocalEx(lo, (*s).as.varDecl.varName, vreg, vty,
                                    (*lo).regTypes[vreg].elemTypeIdx, 0u, vIsSlice);
                if ((*lo).localCount > 0u && (*lo).mir &&
                    vex_mir_lookup_proof((*lo).mir, s, VEX_CHECK_AUTO_DROP) == VEX_PROOF_SAFE) {
                    (*lo).locals[(*lo).localCount - 1u].autoDrop = true;
                }
                if ((*lo).ov && (*lo).localCount > 0u && !(*s).as.varDecl.isSlice &&
                    vex_overseer_find_param_decl((*lo).ov, (*lo).file, (*s).as.varDecl.typeName, nullptr) != nullptr) {
                    (*lo).locals[(*lo).localCount - 1u].paramDeclName = (*s).as.varDecl.typeName;
                }
                break;
            }
            case VEX_STMT_ASSIGN: {
                readonly VexExpr *tgt = (*s).as.assign.target;
                if (tgt && (*tgt).kind == VEX_EXPR_CAST && !(*tgt).as.cast.isDiscard &&
                    !(*tgt).as.cast.isAtomicCast && !(*tgt).as.cast.isSlice &&
                    vex_prim_is_bits((*tgt).as.cast.typeName) &&
                    (*tgt).as.cast.operand && (*(*tgt).as.cast.operand).kind == VEX_EXPR_INDEX) {
                    VexComp_emitScalarBitLaneStore(lo, (*(*tgt).as.cast.operand).as.index.object,
                                                   (*(*tgt).as.cast.operand).as.index.index,
                                                   (*tgt).as.cast.typeName, (*s).as.assign.value);
                    break;
                }
                if (tgt && (*tgt).kind == VEX_EXPR_IDENT) {
                    readonly VexCompLocal *loc = VexComp_findLocal(lo, (*tgt).as.lit);
                    if (loc) {
                        VexStr locTyN = ((*loc).typeIdx < (*(*lo).unit).nameCount)
                                            ? (*(*lo).unit).names[(*loc).typeIdx].text
                                            : VexStr_fromC("");
                        if (VexStr_equalsC(locTyN, "reactive")) {
                            u16 elemTy = (*loc).elemTypeIdx != 0u ? (*loc).elemTypeIdx : i64Ty;
                            u16 u64Ty = VexComp_internType(lo, VexStr_fromC("u64"));
                            u16 voidTy = VexComp_internType(lo, VexStr_fromC("void"));
                            u32 baseSz = 24u;
                            u32 offChg = 0u;
                            u32 offRem = 8u;
                            u32 offSet = 16u;
                            if ((*lo).ov) {
                                readonly VexFile *rCls = vex_overseer_find_class((*lo).ov, VexStr_fromC("Reactive"));
                                if (rCls) {
                                    bytes szB = 0u;
                                    bytes alB = 0u;
                                    bytes padB = 0u;
                                    if (Substrate_computeClassLayout((*lo).ov, rCls, (*lo).arena, nullptr, nullptr,
                                                                     &szB, &alB, &padB) && szB > baseSz) {
                                        baseSz = (u32) szB;
                                    }
                                    u32 fszTmp = 0u;
                                    bool isHTmp = false;
                                    VexComp_findFieldInfo(lo, VexStr_fromC("Reactive"), VexStr_fromC("onChange"), &offChg, &fszTmp, &isHTmp);
                                    VexComp_findFieldInfo(lo, VexStr_fromC("Reactive"), VexStr_fromC("onRemove"), &offRem, &fszTmp, &isHTmp);
                                    VexComp_findFieldInfo(lo, VexStr_fromC("Reactive"), VexStr_fromC("onSet"), &offSet, &fszTmp, &isHTmp);
                                }
                            }
                            u16 fldVal = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("value"), 0u, 0u, 0u);
                            u16 oldR = VexComp_allocReg(lo, elemTy, false);
                            VexCompInstr gf;
                            memset(&gf, 0, sizeof(gf));
                            gf.op = (u8) VEX_OP_GET_FIELD;
                            gf.dst = oldR;
                            gf.a = (*loc).reg;
                            gf.b = fldVal;
                            gf.c = 8u;
                            gf.imm = (i64) baseSz;
                            VexComp_emit(lo, gf);
                            if ((*s).as.assign.value && (*(*s).as.assign.value).kind == VEX_EXPR_NULL) {
                                u16 zR = VexComp_allocReg(lo, elemTy, false);
                                VexCompInstr cz;
                                memset(&cz, 0, sizeof(cz));
                                cz.op = (u8) VEX_OP_CONST_I64;
                                cz.dst = zR;
                                cz.imm = 0;
                                VexComp_emit(lo, cz);
                                VexCompInstr sf;
                                memset(&sf, 0, sizeof(sf));
                                sf.op = (u8) VEX_OP_SET_FIELD;
                                sf.dst = (*loc).reg;
                                sf.a = fldVal;
                                sf.b = zR;
                                sf.c = 8u;
                                sf.imm = (i64) baseSz;
                                VexComp_emit(lo, sf);
                                u16 cbR = VexComp_allocReg(lo, u64Ty, false);
                                VexCompInstr gcb;
                                memset(&gcb, 0, sizeof(gcb));
                                gcb.op = (u8) VEX_OP_GET_FIELD;
                                gcb.dst = cbR;
                                gcb.a = (*loc).reg;
                                gcb.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("onRemove"), 0u, 0u, 0u);
                                gcb.c = 8u;
                                gcb.imm = (i64) offRem;
                                VexComp_emit(lo, gcb);
                                VexCompInstr arg0;
                                memset(&arg0, 0, sizeof(arg0));
                                arg0.op = (u8) VEX_OP_ARG;
                                arg0.a = oldR;
                                arg0.b = 0u;
                                VexComp_emit(lo, arg0);
                                u16 vr = VexComp_allocReg(lo, voidTy, false);
                                VexCompInstr ci;
                                memset(&ci, 0, sizeof(ci));
                                ci.op = (u8) VEX_OP_CALL_INDIRECT;
                                ci.dst = vr;
                                ci.a = cbR;
                                ci.c = 1u;
                                VexComp_emit(lo, ci);
                            } else {
                                u16 rhs = VexComp_lowerExpr(lo, (*s).as.assign.value, elemTy);
                                u16 nextR = rhs;
                                if ((*s).as.assign.op != VEX_TOK_ASSIGN) {
                                    nextR = VexComp_allocReg(lo, elemTy, false);
                                    VexCompInstr bin;
                                    memset(&bin, 0, sizeof(bin));
                                    bin.op = VexComp_assignBinOp((*s).as.assign.op);
                                    bin.dst = nextR;
                                    bin.a = oldR;
                                    bin.b = rhs;
                                    VexComp_emit(lo, bin);
                                }
                                VexCompInstr sf;
                                memset(&sf, 0, sizeof(sf));
                                sf.op = (u8) VEX_OP_SET_FIELD;
                                sf.dst = (*loc).reg;
                                sf.a = fldVal;
                                sf.b = nextR;
                                sf.c = 8u;
                                sf.imm = (i64) baseSz;
                                VexComp_emit(lo, sf);
                                u16 setCb = VexComp_allocReg(lo, u64Ty, false);
                                VexCompInstr gset;
                                memset(&gset, 0, sizeof(gset));
                                gset.op = (u8) VEX_OP_GET_FIELD;
                                gset.dst = setCb;
                                gset.a = (*loc).reg;
                                gset.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("onSet"), 0u, 0u, 0u);
                                gset.c = 8u;
                                gset.imm = (i64) offSet;
                                VexComp_emit(lo, gset);
                                VexCompInstr argS;
                                memset(&argS, 0, sizeof(argS));
                                argS.op = (u8) VEX_OP_ARG;
                                argS.a = nextR;
                                argS.b = 0u;
                                VexComp_emit(lo, argS);
                                u16 vr1 = VexComp_allocReg(lo, voidTy, false);
                                VexCompInstr ci1;
                                memset(&ci1, 0, sizeof(ci1));
                                ci1.op = (u8) VEX_OP_CALL_INDIRECT;
                                ci1.dst = vr1;
                                ci1.a = setCb;
                                ci1.c = 1u;
                                VexComp_emit(lo, ci1);
                                u16 neqR = VexComp_allocReg(lo, boolTy, false);
                                VexCompInstr neq;
                                memset(&neq, 0, sizeof(neq));
                                neq.op = (u8) VEX_OP_CMP_NEQ;
                                neq.dst = neqR;
                                neq.a = oldR;
                                neq.b = nextR;
                                VexComp_emit(lo, neq);
                                u16 skipLbl = (*lo).nextLabel;
                                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                                VexCompInstr br;
                                memset(&br, 0, sizeof(br));
                                br.op = (u8) VEX_OP_BR_IF_FALSE;
                                br.dst = skipLbl;
                                br.a = neqR;
                                VexComp_emit(lo, br);
                                u16 chgCb = VexComp_allocReg(lo, u64Ty, false);
                                VexCompInstr gchg;
                                memset(&gchg, 0, sizeof(gchg));
                                gchg.op = (u8) VEX_OP_GET_FIELD;
                                gchg.dst = chgCb;
                                gchg.a = (*loc).reg;
                                gchg.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("onChange"), 0u, 0u, 0u);
                                gchg.c = 8u;
                                gchg.imm = (i64) offChg;
                                VexComp_emit(lo, gchg);
                                VexCompInstr argC;
                                memset(&argC, 0, sizeof(argC));
                                argC.op = (u8) VEX_OP_ARG;
                                argC.a = nextR;
                                argC.b = 0u;
                                VexComp_emit(lo, argC);
                                u16 vr2 = VexComp_allocReg(lo, voidTy, false);
                                VexCompInstr ci2;
                                memset(&ci2, 0, sizeof(ci2));
                                ci2.op = (u8) VEX_OP_CALL_INDIRECT;
                                ci2.dst = vr2;
                                ci2.a = chgCb;
                                ci2.c = 1u;
                                VexComp_emit(lo, ci2);
                                VexCompInstr lb;
                                memset(&lb, 0, sizeof(lb));
                                lb.op = (u8) VEX_OP_LABEL;
                                lb.dst = skipLbl;
                                VexComp_emit(lo, lb);
                            }
                            break;
                        }
                        if (((*loc).regFlags & VEX_CREG_PAGED) != 0u) {
                            u16 rhs = VexComp_lowerExpr(lo, (*s).as.assign.value, (*loc).elemTypeIdx);
                            VexCompInstr wa0;
                            memset(&wa0, 0, sizeof(wa0));
                            wa0.op = (u8) VEX_OP_ARG;
                            wa0.dst = 0u;
                            wa0.a = (*loc).reg;
                            VexComp_emit(lo, wa0);
                            VexCompInstr wa1;
                            memset(&wa1, 0, sizeof(wa1));
                            wa1.op = (u8) VEX_OP_ARG;
                            wa1.dst = 1u;
                            wa1.a = rhs;
                            VexComp_emit(lo, wa1);
                            VexCompInstr wc;
                            memset(&wc, 0, sizeof(wc));
                            wc.op = (u8) VEX_OP_CALL_BUILTIN;
                            wc.dst = VexComp_allocReg(lo, VexComp_internType(lo, VexStr_fromC("void")), false);
                            wc.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("Paged"), 0u, 0u, 0u);
                            wc.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_writeSlice"), 0u, 0u, 0u);
                            wc.d = 2u;
                            VexComp_emit(lo, wc);
                            break;
                        }
                        if (!(*loc).isSlice && VexComp_isCoexistType(locTyN) && (*s).as.assign.op == VEX_TOK_ASSIGN) {
                            u16 armHint = VexComp_coexistHintForExpr(lo, (*s).as.assign.value,
                                                                     (*loc).coexistArms, (*loc).coexistArmCount);
                            u16 rhs = VexComp_lowerExpr(lo, (*s).as.assign.value, armHint);
                            VexStr rhsTyStr = VexComp_regTypeName(lo, rhs);
                            u16 packed = rhs;
                            if (!VexComp_isCoexistType(rhsTyStr)) {
                                bool rhsSl = rhs < (*lo).regCount && (*lo).regTypes[rhs].isSlice;
                                VexComp_clearIdentAutoDrop(lo, (*s).as.assign.value);
                                packed = VexComp_emitWrapCoexist(lo, (*loc).typeIdx, rhs, rhsTyStr, rhsSl);
                            }
                            VexCompInstr mov;
                            memset(&mov, 0, sizeof(mov));
                            mov.op = (u8) VEX_OP_MOV;
                            mov.dst = (*loc).reg;
                            mov.a = packed;
                            VexComp_emit(lo, mov);
                            break;
                        }
                        if ((*loc).coexistOuterReg != 0xFFFFu && (*s).as.assign.op == VEX_TOK_ASSIGN) {
                            u16 rhs = VexComp_lowerExpr(lo, (*s).as.assign.value, (*loc).typeIdx);
                            VexStr rhsTyStr = VexComp_regTypeName(lo, rhs);
                            bool rhsSl = rhs < (*lo).regCount && (*lo).regTypes[rhs].isSlice;
                            VexCompInstr mov;
                            memset(&mov, 0, sizeof(mov));
                            mov.op = (u8) VEX_OP_MOV;
                            mov.dst = (*loc).reg;
                            mov.a = rhs;
                            VexComp_emit(lo, mov);
                            u16 coTy = VexComp_internType(lo, VexStr_fromC("coexist"));
                            u16 packed = VexComp_emitWrapCoexist(lo, coTy, rhs, rhsTyStr, rhsSl);
                            VexCompInstr movOuter;
                            memset(&movOuter, 0, sizeof(movOuter));
                            movOuter.op = (u8) VEX_OP_MOV;
                            movOuter.dst = (*loc).coexistOuterReg;
                            movOuter.a = packed;
                            VexComp_emit(lo, movOuter);
                            break;
                        }
                        bool isSec = ((*loc).regFlags & (VEX_CREG_SECURE | VEX_CREG_TRANSIENT)) != 0u;
                        if (!isSec && (*loc).isSlice && (*s).as.assign.op == VEX_TOK_ASSIGN &&
                            (*s).as.assign.value && (*(*s).as.assign.value).kind == VEX_EXPR_EMPTY_BLOCK) {
                            VexCompInstr z;
                            memset(&z, 0, sizeof(z));
                            z.op = (u8) VEX_OP_CONST_NULL;
                            z.dst = (*loc).reg;
                            VexComp_emit(lo, z);
                            break;
                        }
                        u16 rhs = VexComp_lowerExpr(lo, (*s).as.assign.value,
                                                    isSec && (*loc).elemTypeIdx != 0u
                                                        ? (*loc).elemTypeIdx
                                                        : (*loc).typeIdx);
                        if (isSec) {
                            (*lo).methodTouchesSecure = true;
                            u16 wval = rhs;
                            if ((*s).as.assign.op != VEX_TOK_ASSIGN) {
                                u16 cur = VexComp_allocReg(lo, (*loc).elemTypeIdx != 0u ? (*loc).elemTypeIdx : i64Ty, false);
                                VexCompInstr rd;
                                memset(&rd, 0, sizeof(rd));
                                rd.op = (u8) VEX_OP_SECURE_READ;
                                rd.dst = cur;
                                rd.a = (*loc).reg;
                                VexComp_emit(lo, rd);
                                u16 tmp = VexComp_allocReg(lo, (*lo).regTypes[cur].typeIdx, false);
                                VexCompInstr bin;
                                memset(&bin, 0, sizeof(bin));
                                bin.op = VexComp_assignBinOp((*s).as.assign.op);
                                bin.dst = tmp;
                                bin.a = cur;
                                bin.b = rhs;
                                VexComp_emit(lo, bin);
                                wval = tmp;
                            }
                            VexCompInstr sw;
                            memset(&sw, 0, sizeof(sw));
                            sw.op = (u8) VEX_OP_SECURE_WRITE;
                            sw.dst = (*loc).reg;
                            sw.a = wval;
                            VexComp_emit(lo, sw);
                        } else if ((*s).as.assign.op == VEX_TOK_ASSIGN) {
                            VexStr locTyName = ((*loc).typeIdx < (*(*lo).unit).nameCount)
                                                   ? (*(*lo).unit).names[(*loc).typeIdx].text
                                                   : VexStr_fromC("");
                            u32 assignFixedCap = 0u;
                            if (!(*loc).isSlice && vex_prim_is_varutf8(locTyName, &assignFixedCap) &&
                                (assignFixedCap == 32u || assignFixedCap == 64u)) {
                                VexCompInstr a0;
                                memset(&a0, 0, sizeof(a0));
                                a0.op = (u8) VEX_OP_ARG;
                                a0.dst = 0u;
                                a0.a = rhs;
                                VexComp_emit(lo, a0);
                                VexCompInstr fc;
                                memset(&fc, 0, sizeof(fc));
                                fc.op = (u8) VEX_OP_CALL_BUILTIN;
                                fc.dst = (*loc).reg;
                                fc.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("String"), 0u, 0u, 0u);
                                fc.b = VexComp_internName(lo, (u8) VEX_CNAME_STR,
                                                          VexStr_fromC(assignFixedCap == 32u ? "fixed32" : "fixed64"), 0u, 0u, 0u);
                                fc.d = 1u;
                                VexComp_emit(lo, fc);
                            } else {
                                VexCompInstr mov;
                                memset(&mov, 0, sizeof(mov));
                                u32 subLaneW = !(*loc).isSlice ? VexComp_bitLaneWidth(locTyName) : 0u;
                                if (subLaneW > 0u && subLaneW < 8u) {
                                    mov.op = (u8) VEX_OP_BITCAST;
                                    mov.dst = (*loc).reg;
                                    mov.a = rhs;
                                    mov.b = (*loc).typeIdx;
                                } else {
                                    mov.op = (u8) VEX_OP_MOV;
                                    mov.dst = (*loc).reg;
                                    mov.a = rhs;
                                }
                                VexComp_emit(lo, mov);
                            }
                        } else if ((*s).as.assign.op == VEX_TOK_PLUS_ASSIGN &&
                                   !(*loc).isSlice && VexStr_equalsC(locTyN, "string")) {
                            VexCompInstr a0;
                            memset(&a0, 0, sizeof(a0));
                            a0.op = (u8) VEX_OP_ARG;
                            a0.dst = 0u;
                            a0.a = (*loc).reg;
                            VexComp_emit(lo, a0);
                            VexCompInstr a1;
                            memset(&a1, 0, sizeof(a1));
                            a1.op = (u8) VEX_OP_ARG;
                            a1.dst = 1u;
                            a1.a = rhs;
                            VexComp_emit(lo, a1);
                            VexCompInstr sc;
                            memset(&sc, 0, sizeof(sc));
                            sc.op = (u8) VEX_OP_CALL_BUILTIN;
                            sc.dst = (*loc).reg;
                            sc.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("String"), 0u, 0u, 0u);
                            sc.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("append"), 0u, 0u, 0u);
                            sc.d = 2u;
                            VexComp_emit(lo, sc);
                        } else {
                            VexCompInstr bin;
                            memset(&bin, 0, sizeof(bin));
                            bin.op = VexComp_assignBinOp((*s).as.assign.op);
                            bin.dst = (*loc).reg;
                            bin.a = (*loc).reg;
                            bin.b = rhs;
                            VexComp_emit(lo, bin);
                        }
                        if ((*loc).coexistOuterReg != 0xFFFFu) {
                            u16 coTy = VexComp_internType(lo, VexStr_fromC("coexist"));
                            u16 packed = VexComp_emitWrapCoexist(lo, coTy, (*loc).reg, locTyN, (*loc).isSlice);
                            VexCompInstr movOuter;
                            memset(&movOuter, 0, sizeof(movOuter));
                            movOuter.op = (u8) VEX_OP_MOV;
                            movOuter.dst = (*loc).coexistOuterReg;
                            movOuter.a = packed;
                            VexComp_emit(lo, movOuter);
                        }
                    } else {
                        u16 mvIdx = 0u;
                        if (VexComp_findModVarIdx((*lo).file, (*tgt).as.lit, &mvIdx)) {
                            readonly VexModuleVar *mv = &(*(*lo).file).modVars[mvIdx];
                            VexStr mvTy;
                            bool mvIsSlice = false;
                            VexComp_unwrapArrayType((*mv).typeName, (*mv).genericArgs, (*mv).genericArgCount,
                                                    (*mv).isSlice, &mvTy, &mvIsSlice);
                            u16 mvHint = VexComp_internType(lo, mvTy);
                            u16 rhs = VexComp_lowerExpr(lo, (*s).as.assign.value, mvHint);
                            u16 wval = rhs;
                            if ((*s).as.assign.op != VEX_TOK_ASSIGN) {
                                u16 cur = VexComp_allocReg(lo, i64Ty, false);
                                VexCompInstr gm;
                                memset(&gm, 0, sizeof(gm));
                                gm.op = (u8) VEX_OP_GET_MODVAR;
                                gm.dst = cur;
                                gm.a = mvIdx;
                                VexComp_emit(lo, gm);
                                u16 tmp = VexComp_allocReg(lo, i64Ty, false);
                                VexCompInstr bin;
                                memset(&bin, 0, sizeof(bin));
                                bin.op = VexComp_assignBinOp((*s).as.assign.op);
                                bin.dst = tmp;
                                bin.a = cur;
                                bin.b = rhs;
                                VexComp_emit(lo, bin);
                                wval = tmp;
                            }
                            VexCompInstr sm;
                            memset(&sm, 0, sizeof(sm));
                            sm.op = (u8) VEX_OP_SET_MODVAR;
                            sm.dst = mvIdx;
                            sm.a = wval;
                            VexComp_emit(lo, sm);
                        }
                    }
                } else if (tgt && (*tgt).kind == VEX_EXPR_INDEX) {
                    u16 probeObj = VexComp_lowerExpr(lo, (*tgt).as.index.object, 0xFFFFu);
                    VexStr probeTy = VexComp_regTypeName(lo, probeObj);
                    bool isScalarBitStore = probeObj < (*lo).regCount && !(*lo).regTypes[probeObj].isSlice &&
                                            VexComp_scalarBitLaneBits(probeTy) > 0u;
                    if (isScalarBitStore) {
                        VexComp_emitScalarBitLaneStore(lo, (*tgt).as.index.object, (*tgt).as.index.index,
                                                       VexStr_fromC(""), (*s).as.assign.value);
                        break;
                    }
                    u16 objReg = probeObj;
                    u16 idxReg = VexComp_lowerExpr(lo, (*tgt).as.index.index, i64Ty);
                    VexStr elemName = VexComp_regTypeName(lo, objReg);
                    readonly VexExpr *rhsE = (*s).as.assign.value;
                    bool constructedInPlace = false;
                    if (rhsE && (*rhsE).kind == VEX_EXPR_CALL && (*rhsE).as.call.callee &&
                        (*(*rhsE).as.call.callee).kind == VEX_EXPR_IDENT &&
                        VexStr_equals((*(*rhsE).as.call.callee).as.lit, elemName) &&
                        VexComp_isSoaEligible((*lo).ov, elemName)) {
                        readonly VexFile *ctorCls = vex_overseer_find_class((*lo).ov, elemName);
                        if (ctorCls) {
                            u16 cTypeIdx = VexComp_internType(lo, elemName);
                            u16 slotReg = VexComp_allocReg(lo, cTypeIdx, false);
                            VexCompInstr iget;
                            memset(&iget, 0, sizeof(iget));
                            iget.op = (u8) VEX_OP_INDEX_GET;
                            iget.flags = VexComp_proofFlags(lo, tgt, VEX_CHECK_BOUNDS, (u8) VEX_CIFLAG_PROVED_BOUNDS);
                            iget.dst = slotReg;
                            iget.a = objReg;
                            iget.b = idxReg;
                            iget.c = 16u;
                            VexComp_emit(lo, iget);
                            readonly VexMethod *ctorMeth = nullptr;
                            readonly VexMethod *varCtorMeth = nullptr;
                            for (bytes ci = 0u; ci < (*ctorCls).methodCount; ci++) {
                                readonly VexMethod *cm = &(*ctorCls).methods[ci];
                                if ((*cm).isConstruct) {
                                    if (!(*cm).isVariadic && (*cm).paramCount == (*rhsE).as.call.argCount) {
                                        ctorMeth = cm;
                                        break;
                                    }
                                    if ((*cm).isVariadic && (*cm).paramCount > 0u &&
                                        (*rhsE).as.call.argCount + 1u >= (*cm).paramCount && !varCtorMeth) {
                                        varCtorMeth = cm;
                                    }
                                }
                            }
                            if (!ctorMeth) {
                                ctorMeth = varCtorMeth;
                            }
                            u16 finalArgc = VexComp_lowerCallArgsWithVariadic(lo, ctorMeth, true, slotReg,
                                                                              (*rhsE).as.call.args, (*rhsE).as.call.argCount);
                            u16 voidTy = VexComp_internType(lo, VexStr_fromC("void"));
                            u16 retVoid = VexComp_allocReg(lo, voidTy, false);
                            VexStr ctorCallName = ctorMeth
                                                      ? VexComp_mangleOverloadMethod((*lo).arena, ctorCls, ctorMeth)
                                                      : VexStr_fromC("construct");
                            u16 ctorId = VexComp_internName(lo, (u8) VEX_CNAME_STR, ctorCallName, 0u, 0u, 0u);
                            if (ctorCls == (*lo).file) {
                                VexCompInstr ci;
                                memset(&ci, 0, sizeof(ci));
                                ci.op = (u8) VEX_OP_CALL_LOCAL;
                                ci.dst = retVoid;
                                ci.a = ctorId;
                                ci.b = 0u;
                                ci.c = finalArgc;
                                VexComp_emit(lo, ci);
                            } else {
                                VexStr pref = (*ctorCls).vexcSymbolPrefix.len > 0u
                                                  ? (*ctorCls).vexcSymbolPrefix
                                                  : (*ctorCls).className;
                                u16 objId = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, pref, 0u, 0u, 0u);
                                VexCompInstr ci;
                                memset(&ci, 0, sizeof(ci));
                                ci.op = (u8) VEX_OP_CALL_CLASS;
                                ci.dst = retVoid;
                                ci.a = objId;
                                ci.b = ctorId;
                                ci.c = 0u;
                                ci.d = finalArgc;
                                VexComp_emit(lo, ci);
                            }
                            constructedInPlace = true;
                        }
                    }
                    if (!constructedInPlace) {
                        u16 elemHint = (*lo).regTypes[objReg].elemTypeIdx;
                        if (elemHint == 0u) {
                            VexStr objTyName = VexComp_regTypeName(lo, objReg);
                            if (VexStr_equalsC(objTyName, "array")) {
                                elemHint = 0xFFFFu;
                            } else {
                                elemHint = (*lo).regTypes[objReg].typeIdx;
                            }
                        }
                        u16 valReg = VexComp_lowerExpr(lo, (*s).as.assign.value, elemHint);
                        u16 elemSz = (u16) VexComp_typeByteSize((*lo).ov, elemName);
                        VexCompInstr iset;
                        memset(&iset, 0, sizeof(iset));
                        iset.op = (u8) VEX_OP_INDEX_SET;
                        iset.flags = VexComp_proofFlags(lo, tgt, VEX_CHECK_BOUNDS, (u8) VEX_CIFLAG_PROVED_BOUNDS);
                        iset.dst = objReg;
                        iset.a = idxReg;
                        iset.b = valReg;
                        iset.c = elemSz;
                        VexComp_emit(lo, iset);
                    }
                } else if (tgt && (*tgt).kind == VEX_EXPR_MEMBER) {
                    u16 objReg = VexComp_lowerExpr(lo, (*tgt).as.member.object, 0xFFFFu);
                    u16 fldHint = 0xFFFFu;
                    VexStr objClsName = VexComp_regTypeName(lo, objReg);
                    readonly VexFile *fcls = (objClsName.len > 0u && (*lo).ov)
                                                 ? vex_overseer_find_class((*lo).ov, objClsName)
                                                 : nullptr;
                    if (!fcls && (*lo).file && VexStr_equals(objClsName, (*(*lo).file).className)) {
                        fcls = (*lo).file;
                    }
                    if (fcls) {
                        for (bytes fi = 0u; fi < (*fcls).fieldCount; fi = fi + 1u) {
                            if (VexStr_equals((*fcls).fields[fi].name, (*tgt).as.member.field)) {
                                VexStr fty;
                                bool fIsSl = false;
                                VexComp_unwrapArrayType((*fcls).fields[fi].typeName, (*fcls).fields[fi].genericArgs,
                                                        (*fcls).fields[fi].genericArgCount, (*fcls).fields[fi].isSlice,
                                                        &fty, &fIsSl);
                                fldHint = VexComp_internType(lo, fty);
                                break;
                            }
                        }
                    }
                    u16 valReg = VexComp_lowerExpr(lo, (*s).as.assign.value, fldHint);
                    u16 fldId = VexComp_internName(lo, (u8) VEX_CNAME_STR, (*tgt).as.member.field, 0u, 0u, 0u);
                    u32 off = 0u;
                    u32 fsz = 8u;
                    bool isH = false;
                    (discard) VexComp_findFieldInfo(lo, VexComp_regTypeName(lo, objReg), (*tgt).as.member.field, &off, &fsz, &isH);
                    u8 liveFlags = VexComp_proofFlags(lo, tgt, VEX_CHECK_LIVE, (u8) VEX_CIFLAG_PROVED_LIVE);
                    u16 wval = valReg;
                    if ((*s).as.assign.op != VEX_TOK_ASSIGN) {
                        bool isStrFld = (fldHint != 0xFFFFu && fldHint < (*(*lo).unit).nameCount &&
                                         VexStr_equalsC((*(*lo).unit).names[fldHint].text, "string"));
                        u16 opTy = isStrFld ? fldHint : i64Ty;
                        u16 cur = VexComp_allocReg(lo, opTy, false);
                        VexCompInstr gf;
                        memset(&gf, 0, sizeof(gf));
                        gf.op = (u8) VEX_OP_GET_FIELD;
                        gf.flags = liveFlags;
                        gf.dst = cur;
                        gf.a = objReg;
                        gf.b = fldId;
                        gf.c = (u16) fsz;
                        gf.d = isH ? 1u : 0u;
                        gf.imm = (i64) off;
                        VexComp_emit(lo, gf);
                        u16 tmp = VexComp_allocReg(lo, opTy, false);
                        if (isStrFld && (*s).as.assign.op == VEX_TOK_PLUS_ASSIGN) {
                            VexCompInstr a0;
                            memset(&a0, 0, sizeof(a0));
                            a0.op = (u8) VEX_OP_ARG;
                            a0.dst = 0u;
                            a0.a = cur;
                            VexComp_emit(lo, a0);
                            VexCompInstr a1;
                            memset(&a1, 0, sizeof(a1));
                            a1.op = (u8) VEX_OP_ARG;
                            a1.dst = 1u;
                            a1.a = valReg;
                            VexComp_emit(lo, a1);
                            VexCompInstr sc;
                            memset(&sc, 0, sizeof(sc));
                            sc.op = (u8) VEX_OP_CALL_BUILTIN;
                            sc.dst = tmp;
                            sc.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("String"), 0u, 0u, 0u);
                            sc.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("append"), 0u, 0u, 0u);
                            sc.d = 2u;
                            VexComp_emit(lo, sc);
                        } else {
                            VexCompInstr bin;
                            memset(&bin, 0, sizeof(bin));
                            bin.op = VexComp_assignBinOp((*s).as.assign.op);
                            bin.dst = tmp;
                            bin.a = cur;
                            bin.b = valReg;
                            VexComp_emit(lo, bin);
                        }
                        wval = tmp;
                    }
                    VexCompInstr sf;
                    memset(&sf, 0, sizeof(sf));
                    sf.op = (u8) VEX_OP_SET_FIELD;
                    sf.flags = liveFlags;
                    sf.dst = objReg;
                    sf.a = fldId;
                    sf.b = wval;
                    sf.c = (u16) fsz;
                    sf.d = isH ? 1u : 0u;
                    sf.imm = (i64) off;
                    VexComp_emit(lo, sf);
                }
                break;
            }
            case VEX_STMT_RETURN: {
                if ((*s).as.ret.value) {
                    bool isTryRet = (*lo).curMethod && !(*(*lo).curMethod).returnIsSlice &&
                                    VexComp_isTryType((*(*lo).curMethod).returnType) &&
                                    (*(*lo).curMethod).returnGenericArgCount >= 1u;
                    bool isCoexistRet = (*lo).curMethod && !(*(*lo).curMethod).returnIsSlice &&
                                        VexComp_isCoexistType((*(*lo).curMethod).returnType) &&
                                        (*(*lo).curMethod).returnGenericArgCount >= 2u;
                    u16 tryRetOkTy = i64Ty;
                    bool tryRetOkSl = false;
                    bool tryRetOkPg = false;
                    if (isTryRet) {
                        VexComp_parseTryArgEx(lo, (*(*lo).curMethod).returnGenericArgs[0],
                                              &tryRetOkTy, &tryRetOkSl, &tryRetOkPg, nullptr);
                    }
                    u16 retHint = 0xFFFFu;
                    if (isTryRet) {
                        if (tryRetOkPg && (*(*s).as.ret.value).kind == VEX_EXPR_IDENT) {
                            readonly VexCompLocal *rl = VexComp_findLocal(lo, (*(*s).as.ret.value).as.lit);
                            if (rl && ((*rl).regFlags & VEX_CREG_PAGED) != 0u) {
                                retHint = tryRetOkTy;
                            }
                        }
                    } else if (isCoexistRet) {
                        retHint = VexComp_coexistHintForExpr(lo, (*s).as.ret.value,
                                                             (*(*lo).curMethod).returnGenericArgs,
                                                             (*(*lo).curMethod).returnGenericArgCount);
                    } else {
                        retHint = retTypeIdx;
                    }
                    u16 vr = VexComp_lowerExpr(lo, (*s).as.ret.value, retHint);
                    if (isTryRet) {
                        VexStr vrTyStr = VexComp_regTypeName(lo, vr);
                        if (!VexComp_isTryType(vrTyStr)) {
                            u16 errTy = VexComp_internType(lo, VexStr_fromC("Error"));
                            bool errSl = false;
                            if ((*(*lo).curMethod).returnGenericArgCount >= 2u) {
                                VexComp_parseTryArg(lo, (*(*lo).curMethod).returnGenericArgs[1], &errTy, &errSl);
                            }
                            bool isErr = VexComp_tryIsErrReg(lo, vr, errTy, errSl);
                            u32 psz = VexComp_tryPayloadSize(lo, isErr ? errTy : tryRetOkTy,
                                                             isErr ? errSl : tryRetOkSl);
                            if (!isErr && tryRetOkPg) {
                                VexComp_clearIdentAutoDrop(lo, (*s).as.ret.value);
                            }
                            vr = VexComp_emitWrapTry(lo, retTypeIdx, vr, !isErr, psz);
                        }
                    } else if (isCoexistRet) {
                        VexStr vrTyStr = VexComp_regTypeName(lo, vr);
                        if (!VexComp_isCoexistType(vrTyStr)) {
                            bool vrSl = vr < (*lo).regCount && (*lo).regTypes[vr].isSlice;
                            VexComp_clearIdentAutoDrop(lo, (*s).as.ret.value);
                            vr = VexComp_emitWrapCoexist(lo, retTypeIdx, vr, vrTyStr, vrSl);
                        }
                    } else if (retTypeIdx < (*(*lo).unit).nameCount) {
                        u32 subLaneW = VexComp_bitLaneWidth((*(*lo).unit).names[retTypeIdx].text);
                        if (subLaneW > 0u && subLaneW < 8u) {
                            u16 mr = VexComp_allocReg(lo, retTypeIdx, false);
                            VexCompInstr bc;
                            memset(&bc, 0, sizeof(bc));
                            bc.op = (u8) VEX_OP_BITCAST;
                            bc.dst = mr;
                            bc.a = vr;
                            bc.b = retTypeIdx;
                            VexComp_emit(lo, bc);
                            vr = mr;
                        }
                    }
                    VexComp_emitAutoDropsDownTo(lo, 0u, false);
                    if ((*lo).emitTrace) {
                        VexComp_emitTracePop(lo);
                    }
                    VexCompInstr ret;
                    memset(&ret, 0, sizeof(ret));
                    ret.op = (u8) VEX_OP_RET;
                    ret.a = vr;
                    VexComp_emit(lo, ret);
                } else {
                    VexComp_emitAutoDropsDownTo(lo, 0u, false);
                    if ((*lo).emitTrace) {
                        VexComp_emitTracePop(lo);
                    }
                    VexCompInstr ret;
                    memset(&ret, 0, sizeof(ret));
                    ret.op = (u8) VEX_OP_RET_VOID;
                    VexComp_emit(lo, ret);
                }
                break;
            }
            case VEX_STMT_IF: {
                readonly VexExpr *ifC = (*s).as.ifStmt.cond;
                readonly VexCompLocal *tryIfLoc = nullptr;
                bool tryIfNeg = false;
                if (ifC && (*ifC).kind == VEX_EXPR_IDENT) {
                    readonly VexCompLocal *cand = VexComp_findLocal(lo, (*ifC).as.lit);
                    if (cand && !(*cand).isSlice && (*cand).typeIdx < (*(*lo).unit).nameCount &&
                        VexComp_isTryType((*(*lo).unit).names[(*cand).typeIdx].text)) {
                        tryIfLoc = cand;
                        tryIfNeg = false;
                    }
                } else if (ifC && (*ifC).kind == VEX_EXPR_UNARY && (*ifC).as.unary.op == VEX_TOK_BANG &&
                           (*ifC).as.unary.operand && (*(*ifC).as.unary.operand).kind == VEX_EXPR_IDENT) {
                    readonly VexCompLocal *cand = VexComp_findLocal(lo, (*(*ifC).as.unary.operand).as.lit);
                    if (cand && !(*cand).isSlice && (*cand).typeIdx < (*(*lo).unit).nameCount &&
                        VexComp_isTryType((*(*lo).unit).names[(*cand).typeIdx].text)) {
                        tryIfLoc = cand;
                        tryIfNeg = true;
                    }
                }
                u16 condReg = 0u;
                if (tryIfLoc) {
                    u16 boolTy = VexComp_internType(lo, VexStr_fromC("bool"));
                    u16 okR = VexComp_allocReg(lo, boolTy, false);
                    VexCompInstr gfOk;
                    memset(&gfOk, 0, sizeof(gfOk));
                    gfOk.op = (u8) VEX_OP_GET_FIELD;
                    gfOk.dst = okR;
                    gfOk.a = (*tryIfLoc).reg;
                    gfOk.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_try_ok"), 0u, 0u, 0u);
                    gfOk.c = 1u;
                    gfOk.d = 0u;
                    gfOk.imm = 0;
                    VexComp_emit(lo, gfOk);
                    if (tryIfNeg) {
                        u16 negR = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr nt;
                        memset(&nt, 0, sizeof(nt));
                        nt.op = (u8) VEX_OP_NOT;
                        nt.dst = negR;
                        nt.a = okR;
                        VexComp_emit(lo, nt);
                        condReg = negR;
                    } else {
                        condReg = okR;
                    }
                } else {
                    condReg = VexComp_lowerExpr(lo, ifC, 0xFFFFu);
                }
                u16 elseLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 endLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);

                VexCompInstr br;
                memset(&br, 0, sizeof(br));
                br.op = (u8) VEX_OP_BR_IF_FALSE;
                br.dst = (*s).as.ifStmt.elseCount > 0u ? elseLbl : endLbl;
                br.a = condReg;
                VexComp_emit(lo, br);

                bytes savedLocs = (*lo).localCount;
                if (tryIfLoc) {
                    VexCompLocal snapLoc = *tryIfLoc;
                    u16 okTy = snapLoc.elemTypeIdx != 0u ? snapLoc.elemTypeIdx : i64Ty;
                    u16 errTy = snapLoc.tryErrTypeIdx != 0u ? snapLoc.tryErrTypeIdx
                                                            : VexComp_internType(lo, VexStr_fromC("Error"));
                    u16 tTy = tryIfNeg ? errTy : okTy;
                    bool tSl = tryIfNeg ? snapLoc.tryErrIsSlice : snapLoc.tryOkIsSlice;
                    bool tPg = !tryIfNeg && snapLoc.tryOkIsPaged;
                    u8 tFlags = tPg ? (u8) VEX_CREG_PAGED : 0u;
                    u16 tElem = tPg ? snapLoc.tryOkPagedElemIdx : (tSl ? tTy : 0u);
                    u32 tSz = VexComp_tryPayloadSize(lo, tTy, tSl);
                    u16 tReg = VexComp_allocRegEx(lo, tTy, tElem, tFlags, tSl);
                    VexCompInstr gfT;
                    memset(&gfT, 0, sizeof(gfT));
                    gfT.op = (u8) VEX_OP_GET_FIELD;
                    gfT.dst = tReg;
                    gfT.a = snapLoc.reg;
                    gfT.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_try_val"), 0u, 0u, 0u);
                    gfT.c = (u16) tSz;
                    gfT.d = 0u;
                    gfT.imm = 8;
                    VexComp_emit(lo, gfT);
                    VexComp_pushLocalEx(lo, snapLoc.name, tReg, tTy, tElem, tFlags, tSl);
                }
                VexComp_lowerStmts(lo, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, retTypeIdx);
                (*lo).localCount = savedLocs;

                if ((*s).as.ifStmt.elseCount > 0u) {
                    VexCompInstr jmp;
                    memset(&jmp, 0, sizeof(jmp));
                    jmp.op = (u8) VEX_OP_JMP;
                    jmp.dst = endLbl;
                    VexComp_emit(lo, jmp);

                    VexComp_emitLabel(lo, elseLbl);
                    if (tryIfLoc) {
                        VexCompLocal snapLoc = *tryIfLoc;
                        u16 okTy = snapLoc.elemTypeIdx != 0u ? snapLoc.elemTypeIdx : i64Ty;
                        u16 errTy = snapLoc.tryErrTypeIdx != 0u ? snapLoc.tryErrTypeIdx
                                                                : VexComp_internType(lo, VexStr_fromC("Error"));
                        u16 eTy = tryIfNeg ? okTy : errTy;
                        bool eSl = tryIfNeg ? snapLoc.tryOkIsSlice : snapLoc.tryErrIsSlice;
                        bool ePg = tryIfNeg && snapLoc.tryOkIsPaged;
                        u8 eFlags = ePg ? (u8) VEX_CREG_PAGED : 0u;
                        u16 eElem = ePg ? snapLoc.tryOkPagedElemIdx : (eSl ? eTy : 0u);
                        u32 eSz = VexComp_tryPayloadSize(lo, eTy, eSl);
                        u16 eReg = VexComp_allocRegEx(lo, eTy, eElem, eFlags, eSl);
                        VexCompInstr gfE;
                        memset(&gfE, 0, sizeof(gfE));
                        gfE.op = (u8) VEX_OP_GET_FIELD;
                        gfE.dst = eReg;
                        gfE.a = snapLoc.reg;
                        gfE.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_try_val"), 0u, 0u, 0u);
                        gfE.c = (u16) eSz;
                        gfE.d = 0u;
                        gfE.imm = 8;
                        VexComp_emit(lo, gfE);
                        VexComp_pushLocalEx(lo, snapLoc.name, eReg, eTy, eElem, eFlags, eSl);
                    }
                    VexComp_lowerStmts(lo, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, retTypeIdx);
                    (*lo).localCount = savedLocs;
                }
                VexComp_emitLabel(lo, endLbl);
                break;
            }
            case VEX_STMT_WHILE: {
                u16 topLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 endLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 prevBrk = (*lo).breakLabel;
                u16 prevCont = (*lo).continueLabel;
                bytes prevBrkDepth = (*lo).breakLocalDepth;
                bytes prevContDepth = (*lo).continueLocalDepth;
                (*lo).breakLabel = endLbl;
                (*lo).continueLabel = topLbl;
                (*lo).breakLocalDepth = (*lo).localCount;
                (*lo).continueLocalDepth = (*lo).localCount;

                VexComp_emitLabel(lo, topLbl);
                u16 condReg = VexComp_lowerExpr(lo, (*s).as.whileStmt.cond, 0xFFFFu);
                VexCompInstr br;
                memset(&br, 0, sizeof(br));
                br.op = (u8) VEX_OP_BR_IF_FALSE;
                br.dst = endLbl;
                br.a = condReg;
                VexComp_emit(lo, br);

                bytes savedLocs = (*lo).localCount;
                VexComp_lowerStmts(lo, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, retTypeIdx);
                (*lo).localCount = savedLocs;

                VexCompInstr jmp;
                memset(&jmp, 0, sizeof(jmp));
                jmp.op = (u8) VEX_OP_JMP;
                jmp.dst = topLbl;
                VexComp_emit(lo, jmp);
                VexComp_emitLabel(lo, endLbl);

                (*lo).breakLabel = prevBrk;
                (*lo).continueLabel = prevCont;
                (*lo).breakLocalDepth = prevBrkDepth;
                (*lo).continueLocalDepth = prevContDepth;
                break;
            }
            case VEX_STMT_FOR_C: {
                bytes savedLocs = (*lo).localCount;
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    u16 ity = VexComp_internType(lo, (*s).as.forC.inits[k].typeName);
                    u16 ireg = VexComp_allocReg(lo, ity, (*s).as.forC.inits[k].isSlice);
                    if ((*s).as.forC.inits[k].init) {
                        u16 rhs = VexComp_lowerExpr(lo, (*s).as.forC.inits[k].init, ity);
                        VexCompInstr mov;
                        memset(&mov, 0, sizeof(mov));
                        mov.op = (u8) VEX_OP_MOV;
                        mov.dst = ireg;
                        mov.a = rhs;
                        VexComp_emit(lo, mov);
                    }
                    VexComp_pushLocal(lo, (*s).as.forC.inits[k].varName, ireg, ity, (*s).as.forC.inits[k].isSlice);
                }

                u16 topLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 contLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 endLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 prevBrk = (*lo).breakLabel;
                u16 prevCont = (*lo).continueLabel;
                bytes prevBrkDepth = (*lo).breakLocalDepth;
                bytes prevContDepth = (*lo).continueLocalDepth;
                (*lo).breakLabel = endLbl;
                (*lo).continueLabel = contLbl;
                (*lo).breakLocalDepth = (*lo).localCount;
                (*lo).continueLocalDepth = (*lo).localCount;

                VexComp_emitLabel(lo, topLbl);
                if ((*s).as.forC.cond) {
                    u16 condReg = VexComp_lowerExpr(lo, (*s).as.forC.cond, boolTy);
                    VexCompInstr br;
                    memset(&br, 0, sizeof(br));
                    br.op = (u8) VEX_OP_BR_IF_FALSE;
                    br.dst = endLbl;
                    br.a = condReg;
                    VexComp_emit(lo, br);
                }
                bytes bodyLocs = (*lo).localCount;
                VexComp_lowerStmts(lo, (*s).as.forC.body, (*s).as.forC.bodyCount, retTypeIdx);
                (*lo).localCount = bodyLocs;

                VexComp_emitLabel(lo, contLbl);
                if ((*s).as.forC.step) {
                    (discard) VexComp_lowerExpr(lo, (*s).as.forC.step, 0xFFFFu);
                } else if ((*s).as.forC.stepStmt) {
                    VexStmt *stepArr[1];
                    stepArr[0] = (*s).as.forC.stepStmt;
                    VexComp_lowerStmts(lo, stepArr, 1u, retTypeIdx);
                }
                VexCompInstr jmp;
                memset(&jmp, 0, sizeof(jmp));
                jmp.op = (u8) VEX_OP_JMP;
                jmp.dst = topLbl;
                VexComp_emit(lo, jmp);
                VexComp_emitLabel(lo, endLbl);

                (*lo).localCount = savedLocs;
                (*lo).breakLabel = prevBrk;
                (*lo).continueLabel = prevCont;
                (*lo).breakLocalDepth = prevBrkDepth;
                (*lo).continueLocalDepth = prevContDepth;
                break;
            }
            case VEX_STMT_FOR_IN: {
                bytes savedLocs = (*lo).localCount;
                readonly VexExpr *itExpr = (*s).as.forIn.iterable;
                bool isArrRangeDirect = itExpr && (*itExpr).kind == VEX_EXPR_MEMBER &&
                                        VexStr_equalsC((*itExpr).as.member.field, "range");
                bool isScalarRange = !isArrRangeDirect && itExpr && (*itExpr).kind == VEX_EXPR_SLICE &&
                                     (*itExpr).as.slice.object &&
                                     (*(*itExpr).as.slice.object).kind == VEX_EXPR_IDENT &&
                                     vex_prim_is_int((*(*itExpr).as.slice.object).as.lit) &&
                                     !VexComp_findLocal(lo, (*(*itExpr).as.slice.object).as.lit);
                bool isSteppedRange = false;
                u16 steppedBaseReg = 0xFFFFu;
                bool steppedBaseIsArrRange = false;
                if (!isArrRangeDirect && !isScalarRange && itExpr &&
                    (*itExpr).kind == VEX_EXPR_VIEW_LIT &&
                    (*itExpr).as.viewLit.itemCount == 2u &&
                    !(*s).as.forIn.isSlice &&
                    ((*s).as.forIn.typeName.len == 0u || vex_prim_is_int((*s).as.forIn.typeName))) {
                    readonly VexExpr *i0 = (*itExpr).as.viewLit.items[0];
                    if (i0 && (*i0).kind == VEX_EXPR_MEMBER && VexStr_equalsC((*i0).as.member.field, "range")) {
                        isSteppedRange = true;
                        steppedBaseIsArrRange = true;
                    } else if (i0 && (*i0).kind == VEX_EXPR_IDENT) {
                        readonly VexCompLocal *rl = VexComp_findLocal(lo, (*i0).as.lit);
                        if (rl && (*rl).reg < (*lo).regCount && !(*lo).regTypes[(*rl).reg].isSlice &&
                            VexStr_equalsC(VexComp_regTypeName(lo, (*rl).reg), "range")) {
                            isSteppedRange = true;
                            steppedBaseReg = (*rl).reg;
                        }
                    } else if (i0) {
                        u16 probe = VexComp_lowerExpr(lo, i0, 0xFFFFu);
                        if (probe < (*lo).regCount && !(*lo).regTypes[probe].isSlice &&
                            VexStr_equalsC(VexComp_regTypeName(lo, probe), "range")) {
                            isSteppedRange = true;
                            steppedBaseReg = probe;
                        }
                    }
                }
                bool isBareRange = !isArrRangeDirect && !isScalarRange && !isSteppedRange && itExpr &&
                                   (*itExpr).kind == VEX_EXPR_VIEW_LIT &&
                                   ((*itExpr).as.viewLit.itemCount == 2u || (*itExpr).as.viewLit.itemCount == 3u) &&
                                   !(*s).as.forIn.isSlice &&
                                   ((*s).as.forIn.typeName.len == 0u || vex_prim_is_int((*s).as.forIn.typeName));
                bool isRangeVar = false;
                u16 iterPreReg = 0xFFFFu;
                if (!isArrRangeDirect && !isScalarRange && !isSteppedRange && !isBareRange) {
                    iterPreReg = VexComp_lowerExpr(lo, (*s).as.forIn.iterable, 0xFFFFu);
                    if (iterPreReg < (*lo).regCount && !(*lo).regTypes[iterPreReg].isSlice &&
                        VexStr_equalsC(VexComp_regTypeName(lo, iterPreReg), "range")) {
                        isRangeVar = true;
                    }
                }
                if (isArrRangeDirect || isScalarRange || isSteppedRange || isBareRange || isRangeVar) {
                    VexStr rangeTy = isScalarRange
                                         ? (*(*itExpr).as.slice.object).as.lit
                                         : (isBareRange
                                                ? ((*s).as.forIn.typeName.len > 0u ? (*s).as.forIn.typeName : VexStr_fromC("i32"))
                                                : ((*s).as.forIn.typeName.len > 0u ? (*s).as.forIn.typeName : VexStr_fromC("u64")));
                    VexStr varTy = (*s).as.forIn.typeName.len > 0u ? (*s).as.forIn.typeName : rangeTy;
                    u16 curReg = VexComp_allocReg(lo, i64Ty, false);
                    u16 endReg = VexComp_allocReg(lo, i64Ty, false);
                    u16 stepReg = VexComp_allocReg(lo, i64Ty, false);
                    bool hasConstStep = false;
                    i64 constStepVal = 1;
                    readonly VexExpr *stepExprForConst = nullptr;
                    if (isArrRangeDirect) {
                        u16 arrObj = VexComp_lowerExpr(lo, (*itExpr).as.member.object, 0xFFFFu);
                        VexCompInstr cz0;
                        memset(&cz0, 0, sizeof(cz0));
                        cz0.op = (u8) VEX_OP_CONST_I64;
                        cz0.dst = curReg;
                        cz0.imm = 0;
                        VexComp_emit(lo, cz0);
                        VexCompInstr sl;
                        memset(&sl, 0, sizeof(sl));
                        sl.op = (u8) VEX_OP_SLICE_LEN;
                        sl.dst = endReg;
                        sl.a = arrObj;
                        VexComp_emit(lo, sl);
                        VexCompInstr cs;
                        memset(&cs, 0, sizeof(cs));
                        cs.op = (u8) VEX_OP_CONST_I64;
                        cs.dst = stepReg;
                        cs.imm = 1;
                        VexComp_emit(lo, cs);
                        hasConstStep = true;
                        constStepVal = 1;
                    } else if (isSteppedRange) {
                        if (steppedBaseIsArrRange) {
                            u16 arrObj = VexComp_lowerExpr(lo, (*(*itExpr).as.viewLit.items[0]).as.member.object, 0xFFFFu);
                            VexCompInstr cz0;
                            memset(&cz0, 0, sizeof(cz0));
                            cz0.op = (u8) VEX_OP_CONST_I64;
                            cz0.dst = curReg;
                            cz0.imm = 0;
                            VexComp_emit(lo, cz0);
                            VexCompInstr sl;
                            memset(&sl, 0, sizeof(sl));
                            sl.op = (u8) VEX_OP_SLICE_LEN;
                            sl.dst = endReg;
                            sl.a = arrObj;
                            VexComp_emit(lo, sl);
                        } else {
                            VexCompInstr rs;
                            memset(&rs, 0, sizeof(rs));
                            rs.op = (u8) VEX_OP_RANGE_START;
                            rs.dst = curReg;
                            rs.a = steppedBaseReg;
                            VexComp_emit(lo, rs);
                            VexCompInstr re;
                            memset(&re, 0, sizeof(re));
                            re.op = (u8) VEX_OP_RANGE_END;
                            re.dst = endReg;
                            re.a = steppedBaseReg;
                            VexComp_emit(lo, re);
                        }
                        stepExprForConst = (*itExpr).as.viewLit.items[1];
                        u16 stepSrc = VexComp_lowerExpr(lo, stepExprForConst, i64Ty);
                        VexCompInstr mvStep;
                        memset(&mvStep, 0, sizeof(mvStep));
                        mvStep.op = (u8) VEX_OP_MOV;
                        mvStep.dst = stepReg;
                        mvStep.a = stepSrc;
                        VexComp_emit(lo, mvStep);
                    } else if (isRangeVar) {
                        VexCompInstr rs;
                        memset(&rs, 0, sizeof(rs));
                        rs.op = (u8) VEX_OP_RANGE_START;
                        rs.dst = curReg;
                        rs.a = iterPreReg;
                        VexComp_emit(lo, rs);
                        VexCompInstr re;
                        memset(&re, 0, sizeof(re));
                        re.op = (u8) VEX_OP_RANGE_END;
                        re.dst = endReg;
                        re.a = iterPreReg;
                        VexComp_emit(lo, re);
                        VexCompInstr cs;
                        memset(&cs, 0, sizeof(cs));
                        cs.op = (u8) VEX_OP_CONST_I64;
                        cs.dst = stepReg;
                        cs.imm = 1;
                        VexComp_emit(lo, cs);
                        hasConstStep = true;
                        constStepVal = 1;
                    } else {
                        readonly VexExpr *rStartE = isScalarRange ? (*itExpr).as.slice.start : (*itExpr).as.viewLit.items[0];
                        readonly VexExpr *rEndE = isScalarRange ? (*itExpr).as.slice.end : (*itExpr).as.viewLit.items[1];
                        readonly VexExpr *rStepE = isScalarRange
                                                       ? (*itExpr).as.slice.step
                                                       : ((*itExpr).as.viewLit.itemCount == 3u ? (*itExpr).as.viewLit.items[2] : nullptr);
                        u16 curSrc = VexComp_lowerExpr(lo, rStartE, i64Ty);
                        VexCompInstr mvCur;
                        memset(&mvCur, 0, sizeof(mvCur));
                        mvCur.op = (u8) VEX_OP_MOV;
                        mvCur.dst = curReg;
                        mvCur.a = curSrc;
                        VexComp_emit(lo, mvCur);
                        u16 endSrc = VexComp_lowerExpr(lo, rEndE, i64Ty);
                        VexCompInstr mvEnd;
                        memset(&mvEnd, 0, sizeof(mvEnd));
                        mvEnd.op = (u8) VEX_OP_MOV;
                        mvEnd.dst = endReg;
                        mvEnd.a = endSrc;
                        VexComp_emit(lo, mvEnd);
                        if (rStepE) {
                            stepExprForConst = rStepE;
                            u16 stepSrc = VexComp_lowerExpr(lo, rStepE, i64Ty);
                            VexCompInstr mvStep;
                            memset(&mvStep, 0, sizeof(mvStep));
                            mvStep.op = (u8) VEX_OP_MOV;
                            mvStep.dst = stepReg;
                            mvStep.a = stepSrc;
                            VexComp_emit(lo, mvStep);
                        } else {
                            VexCompInstr cs;
                            memset(&cs, 0, sizeof(cs));
                            cs.op = (u8) VEX_OP_CONST_I64;
                            cs.dst = stepReg;
                            cs.imm = 1;
                            VexComp_emit(lo, cs);
                            hasConstStep = true;
                            constStepVal = 1;
                        }
                    }
                    if (!hasConstStep && stepExprForConst) {
                        if ((*stepExprForConst).kind == VEX_EXPR_INT) {
                            hasConstStep = true;
                            constStepVal = VexComp_evalConstInit(stepExprForConst);
                        } else if ((*stepExprForConst).kind == VEX_EXPR_UNARY &&
                                   (*stepExprForConst).as.unary.op == VEX_TOK_MINUS &&
                                   (*stepExprForConst).as.unary.operand &&
                                   (*(*stepExprForConst).as.unary.operand).kind == VEX_EXPR_INT) {
                            hasConstStep = true;
                            constStepVal = -VexComp_evalConstInit((*stepExprForConst).as.unary.operand);
                        }
                    }
                    u16 vty = VexComp_internType(lo, varTy);
                    u16 vreg = VexComp_allocReg(lo, vty, false);
                    VexComp_pushLocal(lo, (*s).as.forIn.varName, vreg, vty, false);

                    u16 topLbl = (*lo).nextLabel;
                    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                    u16 contLbl = (*lo).nextLabel;
                    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                    u16 endLbl = (*lo).nextLabel;
                    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                    u16 prevBrk = (*lo).breakLabel;
                    u16 prevCont = (*lo).continueLabel;
                    bytes prevBrkDepth = (*lo).breakLocalDepth;
                    bytes prevContDepth = (*lo).continueLocalDepth;
                    (*lo).breakLabel = endLbl;
                    (*lo).continueLabel = contLbl;
                    (*lo).breakLocalDepth = (*lo).localCount;
                    (*lo).continueLocalDepth = (*lo).localCount;

                    VexComp_emitLabel(lo, topLbl);
                    if (hasConstStep && constStepVal > 0) {
                        u16 cmpLt = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr clt;
                        memset(&clt, 0, sizeof(clt));
                        clt.op = (u8) VEX_OP_CMP_LT;
                        clt.dst = cmpLt;
                        clt.a = curReg;
                        clt.b = endReg;
                        VexComp_emit(lo, clt);
                        VexCompInstr brLt;
                        memset(&brLt, 0, sizeof(brLt));
                        brLt.op = (u8) VEX_OP_BR_IF_FALSE;
                        brLt.dst = endLbl;
                        brLt.a = cmpLt;
                        VexComp_emit(lo, brLt);
                    } else if (hasConstStep && constStepVal < 0) {
                        u16 cmpGt = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr cgt;
                        memset(&cgt, 0, sizeof(cgt));
                        cgt.op = (u8) VEX_OP_CMP_GT;
                        cgt.dst = cmpGt;
                        cgt.a = curReg;
                        cgt.b = endReg;
                        VexComp_emit(lo, cgt);
                        VexCompInstr brGt;
                        memset(&brGt, 0, sizeof(brGt));
                        brGt.op = (u8) VEX_OP_BR_IF_FALSE;
                        brGt.dst = endLbl;
                        brGt.a = cmpGt;
                        VexComp_emit(lo, brGt);
                    } else {
                        u16 zeroReg = VexComp_allocReg(lo, i64Ty, false);
                        VexCompInstr cz;
                        memset(&cz, 0, sizeof(cz));
                        cz.op = (u8) VEX_OP_CONST_I64;
                        cz.dst = zeroReg;
                        cz.imm = 0;
                        VexComp_emit(lo, cz);
                        u16 negLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        u16 bodyLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        u16 isPos = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr cpos;
                        memset(&cpos, 0, sizeof(cpos));
                        cpos.op = (u8) VEX_OP_CMP_GT;
                        cpos.dst = isPos;
                        cpos.a = stepReg;
                        cpos.b = zeroReg;
                        VexComp_emit(lo, cpos);
                        VexCompInstr brPos;
                        memset(&brPos, 0, sizeof(brPos));
                        brPos.op = (u8) VEX_OP_BR_IF_FALSE;
                        brPos.dst = negLbl;
                        brPos.a = isPos;
                        VexComp_emit(lo, brPos);

                        u16 cmpLt = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr clt;
                        memset(&clt, 0, sizeof(clt));
                        clt.op = (u8) VEX_OP_CMP_LT;
                        clt.dst = cmpLt;
                        clt.a = curReg;
                        clt.b = endReg;
                        VexComp_emit(lo, clt);
                        VexCompInstr brLt;
                        memset(&brLt, 0, sizeof(brLt));
                        brLt.op = (u8) VEX_OP_BR_IF_FALSE;
                        brLt.dst = endLbl;
                        brLt.a = cmpLt;
                        VexComp_emit(lo, brLt);
                        VexCompInstr jBody;
                        memset(&jBody, 0, sizeof(jBody));
                        jBody.op = (u8) VEX_OP_JMP;
                        jBody.dst = bodyLbl;
                        VexComp_emit(lo, jBody);

                        VexComp_emitLabel(lo, negLbl);
                        u16 isNeg = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr cneg;
                        memset(&cneg, 0, sizeof(cneg));
                        cneg.op = (u8) VEX_OP_CMP_LT;
                        cneg.dst = isNeg;
                        cneg.a = stepReg;
                        cneg.b = zeroReg;
                        VexComp_emit(lo, cneg);
                        VexCompInstr brNeg;
                        memset(&brNeg, 0, sizeof(brNeg));
                        brNeg.op = (u8) VEX_OP_BR_IF_FALSE;
                        brNeg.dst = endLbl;
                        brNeg.a = isNeg;
                        VexComp_emit(lo, brNeg);
                        u16 cmpGt = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr cgt;
                        memset(&cgt, 0, sizeof(cgt));
                        cgt.op = (u8) VEX_OP_CMP_GT;
                        cgt.dst = cmpGt;
                        cgt.a = curReg;
                        cgt.b = endReg;
                        VexComp_emit(lo, cgt);
                        VexCompInstr brGt;
                        memset(&brGt, 0, sizeof(brGt));
                        brGt.op = (u8) VEX_OP_BR_IF_FALSE;
                        brGt.dst = endLbl;
                        brGt.a = cmpGt;
                        VexComp_emit(lo, brGt);
                        VexComp_emitLabel(lo, bodyLbl);
                    }

                    VexCompInstr mv;
                    memset(&mv, 0, sizeof(mv));
                    mv.op = (u8) VEX_OP_MOV;
                    mv.dst = vreg;
                    mv.a = curReg;
                    VexComp_emit(lo, mv);
                    bytes bodyLocs = (*lo).localCount;
                    VexComp_lowerStmts(lo, (*s).as.forIn.body, (*s).as.forIn.bodyCount, retTypeIdx);
                    (*lo).localCount = bodyLocs;

                    VexComp_emitLabel(lo, contLbl);
                    VexCompInstr inc;
                    memset(&inc, 0, sizeof(inc));
                    inc.op = (u8) VEX_OP_ADD;
                    inc.dst = curReg;
                    inc.a = curReg;
                    inc.b = stepReg;
                    VexComp_emit(lo, inc);
                    VexCompInstr jmpTop;
                    memset(&jmpTop, 0, sizeof(jmpTop));
                    jmpTop.op = (u8) VEX_OP_JMP;
                    jmpTop.dst = topLbl;
                    VexComp_emit(lo, jmpTop);
                    VexComp_emitLabel(lo, endLbl);

                    (*lo).localCount = savedLocs;
                    (*lo).breakLabel = prevBrk;
                    (*lo).continueLabel = prevCont;
                    (*lo).breakLocalDepth = prevBrkDepth;
                    (*lo).continueLocalDepth = prevContDepth;
                    break;
                }
                u16 iterReg = iterPreReg;
                u16 lenReg = VexComp_allocReg(lo, i64Ty, false);
                VexCompInstr sl;
                memset(&sl, 0, sizeof(sl));
                sl.op = (u8) VEX_OP_SLICE_LEN;
                sl.dst = lenReg;
                sl.a = iterReg;
                VexComp_emit(lo, sl);

                u16 idxReg = VexComp_allocReg(lo, i64Ty, false);
                VexCompInstr z;
                memset(&z, 0, sizeof(z));
                z.op = (u8) VEX_OP_CONST_I64;
                z.dst = idxReg;
                z.imm = 0;
                VexComp_emit(lo, z);

                u16 vty = VexComp_internType(lo, (*s).as.forIn.typeName);
                u16 vreg = VexComp_allocReg(lo, vty, (*s).as.forIn.isSlice);
                u16 elemSz = (u16) VexComp_typeByteSize((*lo).ov, (*s).as.forIn.typeName);
                VexComp_pushLocal(lo, (*s).as.forIn.varName, vreg, vty, (*s).as.forIn.isSlice);

                u16 topLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 contLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 endLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 prevBrk = (*lo).breakLabel;
                u16 prevCont = (*lo).continueLabel;
                bytes prevBrkDepth = (*lo).breakLocalDepth;
                bytes prevContDepth = (*lo).continueLocalDepth;
                (*lo).breakLabel = endLbl;
                (*lo).continueLabel = contLbl;
                (*lo).breakLocalDepth = (*lo).localCount;
                (*lo).continueLocalDepth = (*lo).localCount;

                VexComp_emitLabel(lo, topLbl);
                u16 cmp = VexComp_allocReg(lo, boolTy, false);
                VexCompInstr clt;
                memset(&clt, 0, sizeof(clt));
                clt.op = (u8) VEX_OP_CMP_LT;
                clt.dst = cmp;
                clt.a = idxReg;
                clt.b = lenReg;
                VexComp_emit(lo, clt);
                VexCompInstr br;
                memset(&br, 0, sizeof(br));
                br.op = (u8) VEX_OP_BR_IF_FALSE;
                br.dst = endLbl;
                br.a = cmp;
                VexComp_emit(lo, br);

                VexCompInstr ig;
                memset(&ig, 0, sizeof(ig));
                ig.op = (u8) VEX_OP_INDEX_GET;
                ig.flags = (u8) VEX_CIFLAG_PROVED_BOUNDS;
                ig.dst = vreg;
                ig.a = iterReg;
                ig.b = idxReg;
                ig.c = elemSz;
                VexComp_emit(lo, ig);

                bytes bodyLocs = (*lo).localCount;
                VexComp_lowerStmts(lo, (*s).as.forIn.body, (*s).as.forIn.bodyCount, retTypeIdx);
                (*lo).localCount = bodyLocs;

                VexComp_emitLabel(lo, contLbl);
                u16 one = VexComp_allocReg(lo, i64Ty, false);
                VexCompInstr co;
                memset(&co, 0, sizeof(co));
                co.op = (u8) VEX_OP_CONST_I64;
                co.dst = one;
                co.imm = 1;
                VexComp_emit(lo, co);
                VexCompInstr inc;
                memset(&inc, 0, sizeof(inc));
                inc.op = (u8) VEX_OP_ADD;
                inc.dst = idxReg;
                inc.a = idxReg;
                inc.b = one;
                VexComp_emit(lo, inc);

                VexCompInstr jmp;
                memset(&jmp, 0, sizeof(jmp));
                jmp.op = (u8) VEX_OP_JMP;
                jmp.dst = topLbl;
                VexComp_emit(lo, jmp);
                VexComp_emitLabel(lo, endLbl);

                (*lo).localCount = savedLocs;
                (*lo).breakLabel = prevBrk;
                (*lo).continueLabel = prevCont;
                (*lo).breakLocalDepth = prevBrkDepth;
                (*lo).continueLocalDepth = prevContDepth;
                break;
            }
            case VEX_STMT_SWITCH: {
                u16 swReg = VexComp_lowerExpr(lo, (*s).as.switchStmt.expr, 0xFFFFu);
                bytes swBindSavedLocs = (*lo).localCount;
                bool hasSwBind = (*s).as.switchStmt.bindName.len > 0u;
                VexStr swTyName = VexComp_regTypeName(lo, swReg);
                bool isCoexistSw = VexComp_isCoexistType(swTyName);
                if (hasSwBind) {
                    u16 swTyIdx = swReg < (*lo).regCount ? (*lo).regTypes[swReg].typeIdx : i64Ty;
                    bool swSl = swReg < (*lo).regCount && (*lo).regTypes[swReg].isSlice;
                    VexComp_pushLocalEx(lo, (*s).as.switchStmt.bindName, swReg, swTyIdx, swSl ? swTyIdx : 0u, 0u, swSl);
                    if (isCoexistSw && (*lo).localCount > 0u) {
                        readonly VexStr *coArms = nullptr;
                        bytes coArmCount = 0u;
                        if (VexComp_resolveCoexistExprArms(lo, (*s).as.switchStmt.expr, &coArms, &coArmCount)) {
                            (*lo).locals[(*lo).localCount - 1u].coexistArms = coArms;
                            (*lo).locals[(*lo).localCount - 1u].coexistArmCount = coArmCount;
                        }
                    }
                }
                readonly VexParamDecl *swParamDecl = nullptr;
                VexCompLocal *swParamLoc = nullptr;
                VexStr swSubjName = hasSwBind ? (*s).as.switchStmt.bindName
                                              : (((*s).as.switchStmt.expr && (*(*s).as.switchStmt.expr).kind == VEX_EXPR_IDENT)
                                                     ? (*(*s).as.switchStmt.expr).as.lit
                                                     : VexStr_fromC(""));
                if ((*lo).ov && swSubjName.len > 0u) {
                    for (bytes li = (*lo).localCount; li > 0u; li--) {
                        if (VexStr_equals((*lo).locals[li - 1u].name, swSubjName)) {
                            if ((*lo).locals[li - 1u].paramDeclName.len > 0u) {
                                swParamLoc = &(*lo).locals[li - 1u];
                                swParamDecl = vex_overseer_find_param_decl((*lo).ov, (*lo).file, (*swParamLoc).paramDeclName, nullptr);
                            }
                            break;
                        }
                    }
                }
                bytes cc = (*s).as.switchStmt.caseCount;
                bool hasTypeCase = false;
                for (bytes c = 0u; c < cc; c++) {
                    if ((*s).as.switchStmt.cases[c].isTypeCase) {
                        hasTypeCase = true;
                    }
                }
                u16 cmpReg = swReg;
                if (isCoexistSw) {
                    cmpReg = VexComp_allocReg(lo, i64Ty, false);
                    VexCompInstr gf;
                    memset(&gf, 0, sizeof(gf));
                    gf.op = (u8) VEX_OP_GET_FIELD;
                    gf.dst = cmpReg;
                    gf.a = swReg;
                    gf.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("_coexist_tag"), 0u, 0u, 0u);
                    gf.c = 8u;
                    gf.imm = 0;
                    VexComp_emit(lo, gf);
                } else if (swParamDecl || hasTypeCase) {
                    cmpReg = VexComp_allocReg(lo, i64Ty, false);
                    VexCompInstr rs;
                    memset(&rs, 0, sizeof(rs));
                    rs.op = (u8) VEX_OP_RANGE_START;
                    rs.dst = cmpReg;
                    rs.a = swReg;
                    VexComp_emit(lo, rs);
                }
                u16 endLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 prevBrk = (*lo).breakLabel;
                bytes prevBrkDepth = (*lo).breakLocalDepth;
                (*lo).breakLabel = endLbl;
                (*lo).breakLocalDepth = (*lo).localCount;

                u16 *caseLbls = cc > 0u ? (u16 *) VexCompilerArena_alloc((*lo).arena, cc * sizeof(u16)) : nullptr;
                u16 *nextTestLbls = cc > 0u ? (u16 *) VexCompilerArena_alloc((*lo).arena, cc * sizeof(u16)) : nullptr;
                u16 defaultLbl = endLbl;
                for (bytes c = 0u; c < cc; c++) {
                    caseLbls[c] = (*lo).nextLabel;
                    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                    nextTestLbls[c] = (*lo).nextLabel;
                    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                    if ((*s).as.switchStmt.cases[c].isDefault) {
                        defaultLbl = caseLbls[c];
                    }
                }
                for (bytes c = 0u; c < cc; c++) {
                    readonly VexSwitchCase *sc = &(*s).as.switchStmt.cases[c];
                    if ((*sc).isDefault) {
                        VexComp_emitLabel(lo, nextTestLbls[c]);
                        continue;
                    }
                    VexStr cTyName = VexStr_fromC("");
                    bool cIsSlice = false;
                    VexStr cVarName = VexStr_fromC("");
                    bool isCoexistArm = (isCoexistSw || (*sc).isTypeCase) &&
                                        VexComp_extractCoexistCase(sc, &cTyName, &cIsSlice, &cVarName);
                    if (isCoexistArm) {
                        u16 vr = VexComp_allocReg(lo, i64Ty, false);
                        VexCompInstr tc;
                        memset(&tc, 0, sizeof(tc));
                        tc.op = (u8) VEX_OP_CONST_I64;
                        tc.dst = vr;
                        tc.imm = (i64) VexComp_coexistTypeTagEx(cTyName, cIsSlice);
                        VexComp_emit(lo, tc);
                        u16 eq = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr ce;
                        memset(&ce, 0, sizeof(ce));
                        ce.op = (u8) VEX_OP_CMP_EQ;
                        ce.dst = eq;
                        ce.a = cmpReg;
                        ce.b = vr;
                        VexComp_emit(lo, ce);
                        u16 nextLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        VexCompInstr br;
                        memset(&br, 0, sizeof(br));
                        br.op = (u8) VEX_OP_BR_IF_FALSE;
                        br.dst = nextLbl;
                        br.a = eq;
                        VexComp_emit(lo, br);
                        VexCompInstr jt;
                        memset(&jt, 0, sizeof(jt));
                        jt.op = (u8) VEX_OP_JMP;
                        jt.dst = caseLbls[c];
                        VexComp_emit(lo, jt);
                        VexComp_emitLabel(lo, nextLbl);
                        VexComp_emitLabel(lo, nextTestLbls[c]);
                        continue;
                    }
                    for (bytes v = 0u; v < (*sc).valueCount; v++) {
                        u16 vr = 0u;
                        if (swParamDecl && (*sc).values[v] && (*(*sc).values[v]).kind == VEX_EXPR_MEMBER) {
                            bytes tagIdx = 0u;
                            (discard) vex_overseer_find_param_variant(swParamDecl, (*(*sc).values[v]).as.member.field, &tagIdx);
                            vr = VexComp_allocReg(lo, i64Ty, false);
                            VexCompInstr tc;
                            memset(&tc, 0, sizeof(tc));
                            tc.op = (u8) VEX_OP_CONST_I64;
                            tc.dst = vr;
                            tc.imm = (i64) tagIdx;
                            VexComp_emit(lo, tc);
                        } else {
                            vr = VexComp_lowerExpr(lo, (*sc).values[v], (*lo).regTypes[swReg].typeIdx);
                        }
                        u16 eq = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr ce;
                        memset(&ce, 0, sizeof(ce));
                        ce.op = (u8) VEX_OP_CMP_EQ;
                        ce.dst = eq;
                        ce.a = cmpReg;
                        ce.b = vr;
                        VexComp_emit(lo, ce);
                        u16 nextLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        VexCompInstr br;
                        memset(&br, 0, sizeof(br));
                        br.op = (u8) VEX_OP_BR_IF_FALSE;
                        br.dst = nextLbl;
                        br.a = eq;
                        VexComp_emit(lo, br);
                        VexCompInstr jt;
                        memset(&jt, 0, sizeof(jt));
                        jt.op = (u8) VEX_OP_JMP;
                        jt.dst = caseLbls[c];
                        VexComp_emit(lo, jt);
                        VexComp_emitLabel(lo, nextLbl);
                    }
                    VexComp_emitLabel(lo, nextTestLbls[c]);
                }
                VexCompInstr jd;
                memset(&jd, 0, sizeof(jd));
                jd.op = (u8) VEX_OP_JMP;
                jd.dst = defaultLbl;
                VexComp_emit(lo, jd);

                for (bytes c = 0u; c < cc; c++) {
                    readonly VexSwitchCase *sc = &(*s).as.switchStmt.cases[c];
                    VexComp_emitLabel(lo, caseLbls[c]);
                    bytes savedLocs = (*lo).localCount;
                    VexStr prevPV;
                    memset(&prevPV, 0, sizeof(VexStr));
                    bool narrowed = false;
                    VexStr cTyName = VexStr_fromC("");
                    bool cIsSlice = false;
                    VexStr cVarName = VexStr_fromC("");
                    bool isCoexistArm = (isCoexistSw || (*sc).isTypeCase) &&
                                        VexComp_extractCoexistCase(sc, &cTyName, &cIsSlice, &cVarName);
                    VexStr bindTargetName = cVarName.len > 0u ? cVarName : (isCoexistArm ? swSubjName : VexStr_fromC(""));
                    if (isCoexistArm && bindTargetName.len > 0u) {
                        u16 bindTy = VexComp_internType(lo, cTyName);
                        u16 bindReg = isCoexistSw
                                          ? VexComp_emitUnwrapCoexist(lo, swReg, bindTy, cIsSlice)
                                          : VexComp_allocReg(lo, bindTy, cIsSlice);
                        if (!isCoexistSw) {
                            VexCompInstr mv;
                            memset(&mv, 0, sizeof(mv));
                            mv.op = (u8) VEX_OP_MOV;
                            mv.dst = bindReg;
                            mv.a = swReg;
                            VexComp_emit(lo, mv);
                        }
                        VexComp_pushLocal(lo, bindTargetName, bindReg, bindTy, cIsSlice);
                        if (isCoexistSw && cVarName.len == 0u && (*lo).localCount > 0u) {
                            (*lo).locals[(*lo).localCount - 1u].coexistOuterReg = swReg;
                        }
                    }
                    if (swParamLoc && !(*sc).isDefault &&
                        (*sc).valueCount == 1u &&
                        (*sc).values[0] &&
                        (*(*sc).values[0]).kind == VEX_EXPR_MEMBER) {
                        prevPV = (*swParamLoc).paramVariant;
                        (*swParamLoc).paramVariant = (*(*sc).values[0]).as.member.field;
                        narrowed = true;
                    }
                    if ((*sc).guard) {
                        u16 gReg = VexComp_lowerExpr(lo, (*sc).guard, boolTy);
                        if (!VexStr_equalsC(VexComp_regTypeName(lo, gReg), "bool")) {
                            u16 zReg = VexComp_allocReg(lo, i64Ty, false);
                            VexCompInstr zi;
                            memset(&zi, 0, sizeof(zi));
                            zi.op = (u8) VEX_OP_CONST_I64;
                            zi.dst = zReg;
                            zi.imm = 0LL;
                            VexComp_emit(lo, zi);
                            u16 bReg = VexComp_allocReg(lo, boolTy, false);
                            VexCompInstr cn;
                            memset(&cn, 0, sizeof(cn));
                            cn.op = (u8) VEX_OP_CMP_NEQ;
                            cn.dst = bReg;
                            cn.a = gReg;
                            cn.b = zReg;
                            VexComp_emit(lo, cn);
                            gReg = bReg;
                        }
                        VexCompInstr gbr;
                        memset(&gbr, 0, sizeof(gbr));
                        gbr.op = (u8) VEX_OP_BR_IF_FALSE;
                        gbr.dst = nextTestLbls[c];
                        gbr.a = gReg;
                        VexComp_emit(lo, gbr);
                    }
                    VexComp_lowerStmts(lo, (*sc).body, (*sc).bodyCount, retTypeIdx);
                    if (!(*sc).isDefault) {
                        VexCompInstr je;
                        memset(&je, 0, sizeof(je));
                        je.op = (u8) VEX_OP_JMP;
                        je.dst = endLbl;
                        VexComp_emit(lo, je);
                    }
                    if (narrowed && swParamLoc) {
                        (*swParamLoc).paramVariant = prevPV;
                    }
                    (*lo).localCount = savedLocs;
                }
                VexComp_emitLabel(lo, endLbl);
                (*lo).localCount = swBindSavedLocs;
                (*lo).breakLabel = prevBrk;
                (*lo).breakLocalDepth = prevBrkDepth;
                break;
            }
            case VEX_STMT_DECONSTRUCT: {
                readonly VexExpr *dtgt = (*s).as.decon.target;
                readonly VexExpr *drepl = (*s).as.decon.replacement;
                u16 replReg = 0xFFFFu;
                if (drepl) {
                    replReg = VexComp_lowerExpr(lo, drepl, 0xFFFFu);
                    if ((*drepl).kind == VEX_EXPR_IDENT) {
                        for (bytes li = (*lo).localCount; li > 0u; li--) {
                            if (VexStr_equals((*lo).locals[li - 1u].name, (*drepl).as.lit)) {
                                (*lo).locals[li - 1u].autoDrop = false;
                                break;
                            }
                        }
                    }
                }
                u16 tr = 0u;
                bool resolvedDirect = false;
                readonly VexCompLocal *directLoc = nullptr;
                if (dtgt && (*dtgt).kind == VEX_EXPR_IDENT) {
                    directLoc = VexComp_findLocal(lo, (*dtgt).as.lit);
                    if (directLoc) {
                        tr = (*directLoc).reg;
                        resolvedDirect = true;
                    }
                }
                if (!resolvedDirect) {
                    tr = VexComp_lowerExpr(lo, dtgt, 0xFFFFu);
                }

                u16 dkind = (u16) VEX_DECON_OBJ;
                if ((*lo).regTypes[tr].isSlice) {
                    dkind = (u16) VEX_DECON_SLICE;
                } else if (VexStr_equalsC(VexComp_regTypeName(lo, tr), "string")) {
                    dkind = (u16) VEX_DECON_STRING;
                } else if (((*lo).regTypes[tr].regFlags & VEX_CREG_SECURE) != 0u) {
                    dkind = (u16) VEX_DECON_SECURE;
                } else if (((*lo).regTypes[tr].regFlags & VEX_CREG_TRANSIENT) != 0u) {
                    dkind = (u16) VEX_DECON_TRANSIENT;
                } else if (((*lo).regTypes[tr].regFlags & VEX_CREG_PAGED) != 0u ||
                           VexComp_isPagedType(VexComp_regTypeName(lo, tr))) {
                    dkind = (u16) VEX_DECON_PAGED;
                }
                if (dkind == (u16) VEX_DECON_SLICE) {
                    VexComp_emitDeconSliceND(lo, tr, VexComp_regTypeName(lo, tr));
                } else {
                    VexCompInstr dc;
                    memset(&dc, 0, sizeof(dc));
                    dc.op = (u8) VEX_OP_DECONSTRUCT;
                    dc.a = tr;
                    dc.b = dkind;
                    VexComp_emit(lo, dc);
                }
                if (!drepl && (*s).as.decon.isNullSafe && dtgt) {
                    u16 anyTy = VexComp_internType(lo, VexStr_fromC("any"));
                    replReg = VexComp_allocReg(lo, anyTy, false);
                    VexCompInstr z;
                    memset(&z, 0, sizeof(z));
                    z.op = (u8) VEX_OP_CONST_NULL;
                    z.dst = replReg;
                    VexComp_emit(lo, z);
                }
                if (replReg != 0xFFFFu && dtgt) {
                    if ((*dtgt).kind == VEX_EXPR_IDENT && directLoc) {
                        VexCompInstr mv;
                        memset(&mv, 0, sizeof(mv));
                        mv.op = (u8) VEX_OP_MOV;
                        mv.dst = (*directLoc).reg;
                        mv.a = replReg;
                        VexComp_emit(lo, mv);
                    } else if ((*dtgt).kind == VEX_EXPR_MEMBER) {
                        u16 objReg = VexComp_lowerExpr(lo, (*dtgt).as.member.object, 0xFFFFu);
                        u16 fldId = VexComp_internName(lo, (u8) VEX_CNAME_STR, (*dtgt).as.member.field, 0u, 0u, 0u);
                        u32 off = 0u;
                        u32 fsz = 8u;
                        bool isH = false;
                        (discard) VexComp_findFieldInfo(lo, VexComp_regTypeName(lo, objReg), (*dtgt).as.member.field, &off, &fsz, &isH);
                        VexCompInstr sf;
                        memset(&sf, 0, sizeof(sf));
                        sf.op = (u8) VEX_OP_SET_FIELD;
                        sf.dst = objReg;
                        sf.a = fldId;
                        sf.b = replReg;
                        sf.c = (u16) fsz;
                        sf.d = isH ? 1u : 0u;
                        sf.imm = (i64) off;
                        VexComp_emit(lo, sf);
                    } else if ((*dtgt).kind == VEX_EXPR_INDEX) {
                        u16 objReg = VexComp_lowerExpr(lo, (*dtgt).as.index.object, 0xFFFFu);
                        u16 idxReg = VexComp_lowerExpr(lo, (*dtgt).as.index.index, i64Ty);
                        VexStr elemName = VexComp_regTypeName(lo, objReg);
                        u16 elemSz = (u16) VexComp_typeByteSize((*lo).ov, elemName);
                        VexCompInstr iset;
                        memset(&iset, 0, sizeof(iset));
                        iset.op = (u8) VEX_OP_INDEX_SET;
                        iset.flags = VexComp_proofFlags(lo, dtgt, VEX_CHECK_BOUNDS, (u8) VEX_CIFLAG_PROVED_BOUNDS);
                        iset.dst = objReg;
                        iset.a = idxReg;
                        iset.b = replReg;
                        iset.c = elemSz;
                        VexComp_emit(lo, iset);
                    }
                }
                break;
            }
            case VEX_STMT_BREAK: {
                VexComp_emitAutoDropsDownTo(lo, (*lo).breakLocalDepth, false);
                VexCompInstr jmp;
                memset(&jmp, 0, sizeof(jmp));
                jmp.op = (u8) VEX_OP_JMP;
                jmp.dst = (*lo).breakLabel;
                VexComp_emit(lo, jmp);
                break;
            }
            case VEX_STMT_CONTINUE: {
                VexComp_emitAutoDropsDownTo(lo, (*lo).continueLocalDepth, false);
                VexCompInstr jmp;
                memset(&jmp, 0, sizeof(jmp));
                jmp.op = (u8) VEX_OP_JMP;
                jmp.dst = (*lo).continueLabel;
                VexComp_emit(lo, jmp);
                break;
            }
            case VEX_STMT_EXPR:
                (discard) VexComp_lowerExpr(lo, (*s).as.exprStmt.expr, 0xFFFFu);
                break;
            case VEX_STMT_BLOCK: {
                bytes savedLocs = (*lo).localCount;
                VexComp_lowerStmts(lo, (*s).as.block.stmts, (*s).as.block.count, retTypeIdx);
                (*lo).localCount = savedLocs;
                break;
            }
            default:
                break;
        }
        if ((*s).kind != VEX_STMT_RETURN && (*s).kind != VEX_STMT_BREAK && (*s).kind != VEX_STMT_CONTINUE) {
            for (bytes j = (*lo).localCount; j > savedEntryLocs; j--) {
                VexCompLocal *loc = &(*lo).locals[j - 1u];
                if (!(*loc).autoDrop) {
                    continue;
                }
                if (VexComp_stmtsMentionIdent(stmts, i + 1u, count, (*loc).name)) {
                    continue;
                }
                if (((*loc).regFlags & VEX_CREG_PAGED) != 0u) {
                    bool sliceViewAlive = false;
                    for (bytes k = savedEntryLocs; k < (*lo).localCount; k++) {
                        if ((*lo).locals[k].isSlice &&
                            VexComp_stmtsMentionIdent(stmts, i + 1u, count, (*lo).locals[k].name)) {
                            sliceViewAlive = true;
                            break;
                        }
                    }
                    if (sliceViewAlive) {
                        continue;
                    }
                }
                VexComp_emitSingleAutoDrop(lo, loc, true);
            }
        }
        (*lo).curLine = prevLine;
        (*lo).curCol = prevCol;
    }
    bool endedWithJump = false;
    if (count > 0u && stmts[count - 1u]) {
        VexStmtKind lk = (*stmts[count - 1u]).kind;
        if (lk == VEX_STMT_RETURN || lk == VEX_STMT_BREAK || lk == VEX_STMT_CONTINUE) {
            endedWithJump = true;
        }
    }
    if (!endedWithJump) {
        VexComp_emitAutoDropsDownTo(lo, savedEntryLocs, true);
    }
}

static VexStr VexComp_buildSymbolPrefix(VexCompilerArena *arena, VexStr pkg, VexStr clsName)
{
    if (pkg.len == 0u) {
        return clsName;
    }
    bytes total = pkg.len + 1u + clsName.len;
    char *buf = (char *) VexCompilerArena_alloc(arena, total + 1u);
    for (bytes i = 0u; i < pkg.len; i++) {
        buf[i] = pkg.data[i] == '.' ? '_' : pkg.data[i];
    }
    buf[pkg.len] = '_';
    memcpy(buf + pkg.len + 1u, clsName.data, clsName.len);
    buf[total] = '\0';
    VexStr out;
    out.data = buf;
    out.len = total;
    return out;
}

static fn VexComp_computeMethodProofs(readonly VexMirProgram *mir, readonly VexFile *f,
                                      readonly VexMethod *meth,
                                      u16 *outCheckCount, u16 *outProvedSafe, bool *outAllSafe)
{
    *outCheckCount = 0u;
    *outProvedSafe = 0u;
    *outAllSafe = false;
    if (!mir) {
        return;
    }
    for (bytes i = 0u; i < (*mir).methodCount; i++) {
        readonly VexMirMethod *mm = &(*mir).methods[i];
        if ((*mm).file == f && (*mm).method == meth) {
            u16 total = (u16) (*mm).checkCount;
            u16 safe = 0u;
            for (bytes c = 0u; c < (*mm).checkCount; c++) {
                if ((*mm).checks[c].proof == VEX_PROOF_SAFE) {
                    safe = (u16) (safe + 1u);
                }
            }
            *outCheckCount = total;
            *outProvedSafe = safe;
            *outAllSafe = (safe == total);
            return;
        }
    }
}

/**
 * Packs a checked VexFile into a VexCompUnit (header, deps, names, layout, modvars, shaders, opcodes).
 * @param arena compiler arena
 * @param ov    populated overseer state
 * @param mir   doctor MIR program (optional)
 * @param f     parsed and checked VexFile
 * @param out   receives populated VexCompUnit
 * @return true on success
 */
static VexStr VexComp_stringifyAnnotArg(readonly VexExpr *arg)
{
    if (!arg) {
        return VexStr_fromC("");
    }
    switch ((*arg).kind) {
        case VEX_EXPR_STRING:
            return VexComp_stripQuotes((*arg).as.lit);
        case VEX_EXPR_BOOL:
            return (*arg).as.boolVal ? VexStr_fromC("true") : VexStr_fromC("false");
        case VEX_EXPR_NULL:
            return VexStr_fromC("null");
        case VEX_EXPR_INT:
        case VEX_EXPR_FLOAT:
        case VEX_EXPR_CHAR:
        case VEX_EXPR_IDENT:
        default:
            return (*arg).as.lit.len > 0u ? (*arg).as.lit : VexStr_fromC("");
    }
}

static bool VexComp_hasClassAnnot(readonly VexCompUnit *unit, VexStr name, VexStr ownerName)
{
    for (u32 i = 0u; i < (*unit).annotCount; i++) {
        readonly VexCompAnnotEntry *ae = &(*unit).annots[i];
        if ((*ae).targetKind != 0u || (*ae).targetIdx != 0u) {
            continue;
        }
        if ((*ae).nameIdx >= (*unit).nameCount) {
            continue;
        }
        if (!VexStr_equals((*unit).names[(*ae).nameIdx].text, name)) {
            continue;
        }
        if (ownerName.len == 0u || (*ae).ownerNameIdx == 0xFFFFu) {
            return true;
        }
        if ((*ae).ownerNameIdx < (*unit).nameCount &&
            VexStr_equals((*unit).names[(*ae).ownerNameIdx].text, ownerName)) {
            return true;
        }
    }
    return false;
}

static fn VexComp_collectAnnotUse(VexCompLowerer *lo,
                                  u32 *annotCap,
                                  u8 targetKind,
                                  u16 targetIdx,
                                  readonly VexFile *ctxFile,
                                  readonly VexAnnotUse *use,
                                  bool onlyInherited)
{
    if (!lo || !(*lo).ov || !ctxFile || !use) {
        return;
    }
    readonly VexFile *declOwner = nullptr;
    bool isAmbig = false;
    readonly VexAnnotationItem *item = vex_overseer_find_annotation(
        (*lo).ov, ctxFile, (*use).owner, (*use).name, &declOwner, &isAmbig);
    if (!item || isAmbig) {
        return;
    }
    VexAnnotPolicy pol;
    if (!vex_overseer_get_annot_policy((*lo).ov, item, &pol)) {
        return;
    }
    if (pol.retention < (u8) VEX_ANNOT_RET_VEXC) {
        return;
    }
    if (onlyInherited && !pol.inherited) {
        return;
    }
    VexStr effOwner = (*use).owner.len > 0u
                          ? (*use).owner
                          : (declOwner ? (*declOwner).className : VexStr_fromC(""));
    if (onlyInherited && VexComp_hasClassAnnot((*lo).unit, (*use).name, effOwner)) {
        return;
    }
    VexCompUnit *unit = (*lo).unit;
    if ((*unit).annotCount == *annotCap) {
        u32 next = *annotCap > 0u ? (*annotCap) * 2u : 8u;
        (*unit).annots = (VexCompAnnotEntry *) VexCompilerArena_grow(
            (*lo).arena, (*unit).annots,
            (bytes) (*annotCap) * sizeof(VexCompAnnotEntry),
            (bytes) next * sizeof(VexCompAnnotEntry));
        *annotCap = next;
    }
    VexCompAnnotEntry ae;
    memset(&ae, 0, sizeof(VexCompAnnotEntry));
    ae.targetKind = targetKind;
    ae.targetIdx = targetIdx;
    ae.retention = pol.retention;
    ae.nameIdx = VexComp_internName(lo, (u8) VEX_CNAME_STR, (*use).name, 0u, 0u, 0u);
    ae.ownerNameIdx = effOwner.len > 0u
                          ? VexComp_internName(lo, (u8) VEX_CNAME_STR, effOwner, 0u, 0u, 0u)
                          : 0xFFFFu;
    ae.argCount = (u16) (*use).argCount;
    if (ae.argCount > 0u) {
        ae.argStrIdx = (u16 *) VexCompilerArena_alloc(
            (*lo).arena, (bytes) ae.argCount * sizeof(u16));
        for (u16 k = 0u; k < ae.argCount; k++) {
            VexStr s = VexComp_stringifyAnnotArg((*use).args[k]);
            ae.argStrIdx[k] = VexComp_internName(lo, (u8) VEX_CNAME_STR, s, 0u, 0u, 0u);
        }
    }
    (*unit).annots[(*unit).annotCount] = ae;
    (*unit).annotCount = (*unit).annotCount + 1u;
}

/**
 * Records an adopted #implements Owner::method entry in the unit ANNT table (targetKind 3).
 * @param lo       compactor lowerer state
 * @param annotCap current capacity of (*unit).annots
 * @param ie       parsed #implements entry
 */
static fn VexComp_collectImplEntry(VexCompLowerer *lo,
                                   u32 *annotCap,
                                   readonly VexImplEntry *ie)
{
    if (!lo || !ie || (*ie).ownerClass.len == 0u || (*ie).methodName.len == 0u) {
        return;
    }
    VexCompUnit *unit = (*lo).unit;
    bytes totalLen = (*ie).ownerClass.len + 2u + (*ie).methodName.len;
    char *buf = (char *) VexCompilerArena_alloc((*lo).arena, totalLen + 1u);
    if (!buf) {
        return;
    }
    memcpy(buf, (*ie).ownerClass.data, (*ie).ownerClass.len);
    buf[(*ie).ownerClass.len] = ':';
    buf[(*ie).ownerClass.len + 1u] = ':';
    memcpy(buf + (*ie).ownerClass.len + 2u, (*ie).methodName.data, (*ie).methodName.len);
    buf[totalLen] = '\0';
    VexStr fullName = VexStr_fromParts(buf, totalLen);
    for (u32 i = 0u; i < (*unit).annotCount; i++) {
        if ((*unit).annots[i].targetKind == 3u &&
            (*unit).annots[i].nameIdx < (*unit).nameCount &&
            VexStr_equals((*unit).names[(*unit).annots[i].nameIdx].text, fullName)) {
            return;
        }
    }
    if ((*unit).annotCount == *annotCap) {
        u32 next = *annotCap > 0u ? (*annotCap) * 2u : 8u;
        (*unit).annots = (VexCompAnnotEntry *) VexCompilerArena_grow(
            (*lo).arena, (*unit).annots,
            (bytes) (*annotCap) * sizeof(VexCompAnnotEntry),
            (bytes) next * sizeof(VexCompAnnotEntry));
        *annotCap = next;
    }
    VexCompAnnotEntry ae;
    memset(&ae, 0, sizeof(VexCompAnnotEntry));
    ae.targetKind = 3u;
    ae.targetIdx = 0u;
    ae.retention = (u8) VEX_ANNOT_RET_RUNTIME;
    ae.nameIdx = VexComp_internName(lo, (u8) VEX_CNAME_STR, fullName, 0u, 0u, 0u);
    ae.ownerNameIdx = VexComp_internName(lo, (u8) VEX_CNAME_STR, (*ie).ownerClass, 0u, 0u, 0u);
    ae.argCount = 0u;
    (*unit).annots[(*unit).annotCount] = ae;
    (*unit).annotCount = (*unit).annotCount + 1u;
}

bool vex_compactor_pack_file(VexCompilerArena *arena,
                             readonly VexOverseer *ov,
                             readonly VexMirProgram *mir,
                             readonly VexFile *f,
                             VexCompUnit *out)
{
    memset(out, 0, sizeof(VexCompUnit));
    (*out).versionMajor = VEX_COMP_VERSION_MAJOR;
    (*out).versionMinor = VEX_COMP_VERSION_MINOR;
    (*out).className = (*f).className;
    (*out).packageName = (*f).packageName;
    (*out).symbolPrefix = VexComp_buildSymbolPrefix(arena, (*f).packageName, (*f).className);
    (*out).sourceFilename = VexStr_fromC((*f).filename ? (*f).filename : "");

    if (vex_overseer_has_struct(ov, f)) { (*out).flags |= VEX_CUNIT_HAS_STRUCT; }
    if ((*f).isScalar) { (*out).flags |= VEX_CUNIT_IS_SCALAR; }
    if ((*f).isFinal) { (*out).flags |= VEX_CUNIT_IS_FINAL; }
    if ((*f).isAbstract) { (*out).flags |= VEX_CUNIT_IS_ABSTRACT; }
    if ((*f).isPrimitive) { (*out).flags |= VEX_CUNIT_IS_PRIMITIVE; }
    if ((*f).inheritsStruct) { (*out).flags |= VEX_CUNIT_INHERITS_STRUCT; }
    if ((*f).isCloseable) { (*out).flags |= VEX_CUNIT_IS_CLOSEABLE; }
    if ((*f).isDocument) { (*out).flags |= VEX_CUNIT_IS_DOCUMENT; }
    (*out).packageDoc = (*f).packageDoc;
    (*out).classDoc = (*f).docComment;
    bool hasAnyDoc = ((*f).packageDoc.len > 0u || (*f).docComment.len > 0u);

    VexCompLowerer lo;
    memset(&lo, 0, sizeof(VexCompLowerer));
    lo.arena = arena;
    lo.ov = ov;
    lo.mir = mir;
    lo.file = f;
    lo.unit = out;

    (discard) VexComp_internName(&lo, (u8) VEX_CNAME_STR, VexStr_fromC(""), 0u, 0u, 0u);

    if ((*f).parentName.len > 0u) {
        (*out).parentTypeIdx = VexComp_internType(&lo, (*f).parentName);
    }

    u64 unitCaps = VEX_CAP_NONE;
    if ((*f).isDiscrete) {
        unitCaps = unitCaps | VEX_CAP_GPU;
    }

    u32 depCap = 0u;
    for (bytes i = 0u; i < (*f).importCount; i++) {
        readonly VexImport *imp = &(*f).imports[i];
        if (!(*imp).isExtern) {
            if (!ov || (*imp).className.len == 0u) {
                continue;
            }
            VexStr icn = (*imp).className;
            if (VexStr_equalsC(icn, "Console") || VexStr_equalsC(icn, "String") ||
                VexStr_equalsC(icn, "Array") || VexStr_equalsC(icn, "Object") ||
                VexStr_equalsC(icn, "Class") || VexStr_equalsC(icn, "System") ||
                VexStr_equalsC(icn, "Math") || VexStr_equalsC(icn, "Discrete") ||
                VexStr_equalsC(icn, "UTF8") || VexStr_equalsC(icn, "Number") ||
                VexStr_equalsC(icn, "Range")) {
                continue;
            }
            readonly VexFile *ic = vex_overseer_find_class(ov, icn);
            if (!ic || !(*ic).filename || (*ic).filename[0] == '\0' || ic == f) {
                continue;
            }
            if ((*out).depCount == depCap) {
                u32 next = depCap > 0u ? depCap * 2u : 8u;
                (*out).deps = (VexCompDep *) VexCompilerArena_grow(
                    arena, (*out).deps,
                    (bytes) depCap * sizeof(VexCompDep),
                    (bytes) next * sizeof(VexCompDep));
                depCap = next;
            }
            VexCompDep d;
            memset(&d, 0, sizeof(VexCompDep));
            d.kind = (u8) VEX_CDEP_VEXC;
            d.path = VexStr_fromC((*ic).filename);
            d.alias = icn;
            d.targetPrefix = icn;
            (*out).deps[(*out).depCount] = d;
            (*out).depCount = (*out).depCount + 1u;
            continue;
        }
        if ((*out).depCount == depCap) {
            u32 next = depCap > 0u ? depCap * 2u : 8u;
            (*out).deps = (VexCompDep *) VexCompilerArena_grow(
                arena, (*out).deps,
                (bytes) depCap * sizeof(VexCompDep),
                (bytes) next * sizeof(VexCompDep));
            depCap = next;
        }
        VexCompDep d;
        memset(&d, 0, sizeof(VexCompDep));
        d.kind = (*imp).isVexc ? (u8) VEX_CDEP_VEXC : (u8) VEX_CDEP_FOREIGN;
        d.path = (*imp).path;
        d.alias = (*imp).externAlias;
        if ((*imp).isVexc && ov) {
            readonly VexFile *ic = vex_overseer_find_class(ov, (*imp).externAlias);
            if (ic) {
                d.targetPrefix = (*ic).vexcSymbolPrefix.len > 0u ? (*ic).vexcSymbolPrefix : (*ic).className;
            }
        }
        (*out).deps[(*out).depCount] = d;
        (*out).depCount = (*out).depCount + 1u;
    }
    if (ov && (*f).parentName.len > 0u) {
        readonly VexFile *pf = vex_overseer_find_class(ov, (*f).parentName);
        if (pf && (*pf).filename && (*pf).filename[0] != '\0' && pf != f) {
            bool dupParent = false;
            for (u32 di = 0u; di < (*out).depCount; di++) {
                if (VexStr_equals((*out).deps[di].alias, (*f).parentName)) {
                    dupParent = true;
                    break;
                }
            }
            if (!dupParent) {
                if ((*out).depCount == depCap) {
                    u32 next = depCap > 0u ? depCap * 2u : 8u;
                    (*out).deps = (VexCompDep *) VexCompilerArena_grow(
                        arena, (*out).deps,
                        (bytes) depCap * sizeof(VexCompDep),
                        (bytes) next * sizeof(VexCompDep));
                    depCap = next;
                }
                VexCompDep pd;
                memset(&pd, 0, sizeof(VexCompDep));
                pd.kind = (u8) VEX_CDEP_VEXC;
                pd.path = VexStr_fromC((*pf).filename);
                pd.alias = (*f).parentName;
                pd.targetPrefix = (*f).parentName;
                (*out).deps[(*out).depCount] = pd;
                (*out).depCount = (*out).depCount + 1u;
            }
        }
    }
    for (bytes i = 0u; i < (*f).externCount; i++) {
        if ((*f).externs[i].header.len == 0u) {
            continue;
        }
        unitCaps = unitCaps | VexComp_capsForExternHeader((*f).externs[i].header);
        if ((*out).depCount == depCap) {
            u32 next = depCap > 0u ? depCap * 2u : 8u;
            (*out).deps = (VexCompDep *) VexCompilerArena_grow(
                arena, (*out).deps,
                (bytes) depCap * sizeof(VexCompDep),
                (bytes) next * sizeof(VexCompDep));
            depCap = next;
        }
        VexCompDep d;
        memset(&d, 0, sizeof(VexCompDep));
        d.kind = (u8) VEX_CDEP_FOREIGN;
        d.path = (*f).externs[i].header;
        (*out).deps[(*out).depCount] = d;
        (*out).depCount = (*out).depCount + 1u;
    }

    SubstrateFieldLayout *flayouts = nullptr;
    bytes flCount = 0u;
    bytes structSizeB = 0u;
    bytes structAlignB = 0u;
    bytes structPadB = 0u;
    if (VexComp_computeVmClassLayout(ov, f, arena, &flayouts, &flCount,
                                     &structSizeB, &structAlignB, &structPadB)) {
        (*out).structSize = (u32) structSizeB;
        (*out).structAlign = (u16) structAlignB;
        (*out).structPadding = (u16) structPadB;
    }

    if ((*f).fieldCount > 0u) {
        (*out).fields = (VexCompField *) VexCompilerArena_alloc(arena, (*f).fieldCount * sizeof(VexCompField));
        (*out).fieldCount = (u32) (*f).fieldCount;
        for (bytes i = 0u; i < (*f).fieldCount; i++) {
            u16 tyIdx = VexComp_internType(&lo, (*f).fields[i].typeName);
            u16 nmIdx = VexComp_internName(&lo, (u8) VEX_CNAME_FIELD, (*f).fields[i].name,
                                           (*f).fields[i].isSlice ? 1u : 0u, tyIdx, 0u);
            u16 ff = 0u;
            if ((*f).fields[i].isSlice) { ff = (u16) (ff | VEX_CFLD_SLICE); }
            if ((*f).fields[i].isPrivate) { ff = (u16) (ff | VEX_CFLD_PRIVATE); }
            if ((*f).fields[i].isFinal) { ff = (u16) (ff | VEX_CFLD_FINAL); }
            if ((*f).fields[i].isInternal) { ff = (u16) (ff | VEX_CFLD_INTERNAL); }
            if ((*f).fields[i].isAtomic) { ff = (u16) (ff | VEX_CFLD_ATOMIC); }
            if ((*f).fields[i].isFnField) { ff = (u16) (ff | VEX_CFLD_FN); }
            (*out).fields[i].nameIdx = nmIdx;
            (*out).fields[i].typeIdx = tyIdx;
            (*out).fields[i].flags = ff;
            (*out).fields[i].isSlice = (*f).fields[i].isSlice;
            (*out).fields[i].isPrivate = (*f).fields[i].isPrivate;
            (*out).fields[i].isFinal = (*f).fields[i].isFinal;
            (*out).fields[i].docComment = (*f).fields[i].docComment;
            if ((*f).fields[i].docComment.len > 0u) {
                hasAnyDoc = true;
            }
            bool matchedLayout = false;
            if (flayouts) {
                for (bytes fi = 0u; fi < flCount; fi++) {
                    if (VexStr_equals(flayouts[fi].name, (*f).fields[i].name)) {
                        (*out).fields[i].offsetBytes = (u32) flayouts[fi].offsetBytes;
                        (*out).fields[i].sizeBytes = (u32) flayouts[fi].sizeBytes;
                        (*out).fields[i].alignBytes = (u16) flayouts[fi].alignBytes;
                        (*out).fields[i].arrayLen = flayouts[fi].arrayLen;
                        matchedLayout = true;
                        break;
                    }
                }
            }
            if (!matchedLayout) {
                (*out).fields[i].sizeBytes = VexComp_typeByteSize(ov, (*f).fields[i].typeName);
            }
        }
    }

    if ((*f).modVarCount > 0u) {
        (*out).modVars = (VexCompModVar *) VexCompilerArena_alloc(arena, (*f).modVarCount * sizeof(VexCompModVar));
        (*out).modVarCount = (u32) (*f).modVarCount;
        for (bytes i = 0u; i < (*f).modVarCount; i++) {
            readonly VexModuleVar *mv = &(*f).modVars[i];
            VexStr mvTy;
            bool mvIsSlice = false;
            VexComp_unwrapArrayType((*mv).typeName, (*mv).genericArgs, (*mv).genericArgCount,
                                    (*mv).isSlice, &mvTy, &mvIsSlice);
            u16 mflags = 0u;
            if (mvIsSlice) {
                mflags = (u16) (mflags | VEX_CFLD_SLICE);
            }
            if ((*mv).isFinal) {
                mflags = (u16) (mflags | VEX_CFLD_FINAL);
            }
            if ((*mv).isAtomic) {
                mflags = (u16) (mflags | VEX_CFLD_ATOMIC);
            }
            (*out).modVars[i].nameIdx = VexComp_internName(&lo, (u8) VEX_CNAME_STR, (*mv).name, 0u, 0u, 0u);
            (*out).modVars[i].typeIdx = VexComp_internType(&lo, mvTy);
            (*out).modVars[i].flags = mflags;
            (*out).modVars[i].initImm = VexComp_evalConstInit((*mv).init);
        }
    }

    for (bytes m = 0u; m < (*f).methodCount; m++) {
        if ((*f).methods[m].isExtern || (*f).methods[m].isIntrinsic || (*f).methods[m].isAbstract ||
            ((*f).methods[m].isTest && !s_compIncludeTests)) {
            continue;
        }
        for (bytes s = 0u; s < (*f).methods[m].bodyCount; s++) {
            VexComp_collectLambdasStmt(&lo, (*f).methods[m].body[s], (u32) (*f).methodCount);
        }
    }

    u32 totalMethods = (u32) (*f).methodCount + lo.synthCount;
    u32 testSeq = 0u;
    if (totalMethods > 0u) {
        (*out).methods = (VexCompMethod *) VexCompilerArena_alloc(arena, (bytes) totalMethods * sizeof(VexCompMethod));
        (*out).methodCount = totalMethods;
        for (bytes m = 0u; m < (*f).methodCount; m++) {
            readonly VexMethod *meth = &(*f).methods[m];
            VexCompMethod *cm = &(*out).methods[m];
            memset(cm, 0, sizeof(VexCompMethod));
            VexStr retTyStr;
            bool retIsSlice = false;
            VexComp_unwrapArrayType((*meth).returnType, (*meth).returnGenericArgs, (*meth).returnGenericArgCount,
                                    (*meth).returnIsSlice, &retTyStr, &retIsSlice);
            u16 retTyIdx = VexComp_internType(&lo, retTyStr);
            VexStr packedMethName = (*meth).name;
            bool wasVariantMangled = false;
            if ((*meth).isTest) {
                char tbuf[48];
                snprintf(tbuf, sizeof(tbuf), "__vex_test_%u", testSeq);
                testSeq = testSeq + 1u;
                bytes tlen = strlen(tbuf);
                char *tcopy = (char *) VexCompilerArena_alloc(arena, tlen + 1u);
                memcpy(tcopy, tbuf, tlen + 1u);
                packedMethName = VexStr_fromParts(tcopy, tlen);
                wasVariantMangled = true;
            } else if (!(*meth).isExtern && (*meth).paramCount >= 1u) {
                readonly VexParamDecl *mpd = nullptr;
                readonly VexParamVariant *mpv = nullptr;
                if (VexComp_resolveParamField(ov, f, &(*meth).params[0], &mpd, &mpv) && mpv) {
                    packedMethName = VexComp_mangleVariantMethod(arena, (*meth).name, (*mpv).name);
                    wasVariantMangled = true;
                }
            }
            if (!wasVariantMangled) {
                packedMethName = VexComp_mangleOverloadMethod(arena, f, meth);
            }
            u16 nmIdx = VexComp_internName(&lo, (*meth).isExtern ? (u8) VEX_CNAME_EXTERN_FN : (u8) VEX_CNAME_FN,
                                           packedMethName, retIsSlice ? 1u : 0u,
                                           retTyIdx, (u16) (*meth).paramCount);
            (*cm).nameIdx = nmIdx;
            (*cm).docComment = (*meth).docComment;
            if ((*meth).docComment.len > 0u) {
                hasAnyDoc = true;
            }
            (*cm).retTypeIdx = retTyIdx;
            (*cm).retIsSlice = retIsSlice;
            (*cm).retFlags = retIsSlice ? (u8) VEX_CREG_SLICE : 0u;
            if ((*meth).isPrivate) { (*cm).flags |= VEX_CFN_PRIVATE; }
            if ((*meth).isInternal) { (*cm).flags |= VEX_CFN_INTERNAL; }
            if ((*meth).isExtern) { (*cm).flags |= VEX_CFN_EXTERN; }
            if ((*meth).isConstruct) { (*cm).flags |= VEX_CFN_CONSTRUCT; }
            if ((*meth).isDeconstruct) { (*cm).flags |= VEX_CFN_DECONSTRUCT; }
            if ((*meth).isAbstract) { (*cm).flags |= VEX_CFN_ABSTRACT; }
            if ((*meth).isVariadic) { (*cm).flags |= VEX_CFN_VARIADIC; }
            if ((*meth).hasSelf) { (*cm).flags |= VEX_CFN_HAS_SELF; }
            if ((*meth).isHotcode || (*meth).isDiscrete) { (*cm).flags |= VEX_CFN_NO_ALLOC; }
            if ((*meth).isDiscrete) { (*cm).flags |= VEX_CFN_DISCRETE; }
            if ((*meth).isIntrinsic) { (*cm).flags |= VEX_CFN_INTRINSIC; }
            if ((*meth).isInterface) { (*cm).flags |= VEX_CFN_REFLECT; }
            if ((*meth).isExport) {
                (*cm).flags |= VEX_CFN_EXPORT;
            }

            u16 chkTotal = 0u;
            u16 chkSafe = 0u;
            bool allSafe = false;
            VexComp_computeMethodProofs(mir, f, meth, &chkTotal, &chkSafe, &allSafe);
            (*cm).checkCount = chkTotal;
            (*cm).provedSafeCount = chkSafe;
            if (allSafe) {
                (*cm).flags |= VEX_CFN_PROVED_SAFE;
            }

            if ((*meth).externAlias.len > 0u) {
                (*cm).externAliasIdx = VexComp_internName(&lo, (u8) VEX_CNAME_STR, (*meth).externAlias, 0u, 0u, 0u);
            }

            bool touchesSec = VexComp_typeTouchesSecure((*meth).returnType);
            bool needImplicitSelf = (*meth).isConstruct &&
                                    ((*meth).paramCount == 0u || !(*meth).params[0].isSelf);
            bytes totalParams = (*meth).paramCount + (needImplicitSelf ? 1u : 0u);
            if (totalParams > 0u) {
                (*cm).params = (VexCompParam *) VexCompilerArena_alloc(arena, totalParams * sizeof(VexCompParam));
                (*cm).paramCount = (u16) totalParams;
                bytes outIdx = 0u;
                if (needImplicitSelf) {
                    (*cm).params[0].nameIdx = VexComp_internName(&lo, (u8) VEX_CNAME_STR, VexStr_fromC("self"), 0u, 0u, 0u);
                    (*cm).params[0].typeIdx = VexComp_internType(&lo, (*f).className);
                    (*cm).params[0].flags = (u8) VEX_CPARAM_SELF;
                    (*cm).params[0].isSlice = false;
                    (*cm).params[0].isSelf = true;
                    outIdx = 1u;
                }
                for (bytes p = 0u; p < (*meth).paramCount; p++) {
                    bool isVar = (*meth).params[p].isVariadic;
                    bool isFnP = (*meth).params[p].isFnParam;
                    VexStr pty = isFnP
                                     ? VexStr_fromC("u64")
                                     : ((*meth).params[p].isSelf
                                            ? (*f).className
                                            : ((isVar && (*meth).params[p].typeName.len == 0u)
                                                   ? VexStr_fromC("string")
                                                   : (*meth).params[p].typeName));
                    bool pIsSlice = (*meth).params[p].isSlice || isVar;
                    if ((*meth).params[p].isAnonParam || (*meth).params[p].paramFieldCount > 0u) {
                        pty = VexStr_fromC("u8");
                        pIsSlice = true;
                    } else if (!isFnP && !(*meth).params[p].isSelf) {
                        VexComp_unwrapArrayType(pty, (*meth).params[p].genericArgs, (*meth).params[p].genericArgCount,
                                                pIsSlice, &pty, &pIsSlice);
                    }
                    u8 pflags = 0u;
                    if (pIsSlice) { pflags = (u8) (pflags | VEX_CPARAM_SLICE); }
                    if ((*meth).params[p].isSelf) { pflags = (u8) (pflags | VEX_CPARAM_SELF); }
                    if (isVar) { pflags = (u8) (pflags | VEX_CPARAM_VARIADIC); }
                    if ((*meth).params[p].isBounded) { pflags = (u8) (pflags | VEX_CPARAM_BOUNDED); }
                    if (VexComp_isSecureType(pty)) {
                        pflags = (u8) (pflags | VEX_CPARAM_SECURE);
                        touchesSec = true;
                    }
                    if (VexComp_isTransientType(pty)) {
                        pflags = (u8) (pflags | VEX_CPARAM_TRANSIENT);
                        touchesSec = true;
                    }
                    (*cm).params[outIdx + p].nameIdx = VexComp_internName(&lo, (u8) VEX_CNAME_STR, (*meth).params[p].name, 0u, 0u, 0u);
                    (*cm).params[outIdx + p].typeIdx = VexComp_internType(&lo, pty);
                    (*cm).params[outIdx + p].flags = pflags;
                    (*cm).params[outIdx + p].isSlice = pIsSlice;
                    (*cm).params[outIdx + p].isSelf = (*meth).params[p].isSelf;
                }
            }

            u64 mCaps = (*meth).isDiscrete ? VEX_CAP_GPU : VEX_CAP_NONE;
            if (!(*meth).isExtern && !(*meth).isIntrinsic && !(*meth).isAbstract &&
                (!(*meth).isTest || s_compIncludeTests)) {
                lo.regTypes = nullptr;
                lo.regCount = 0u;
                lo.regCap = 0u;
                lo.instrs = nullptr;
                lo.instrCount = 0u;
                lo.instrCap = 0u;
                lo.instrLines = nullptr;
                lo.instrCols = nullptr;
                lo.curLine = 0u;
                lo.curCol = 0u;
                lo.locals = nullptr;
                lo.localCount = 0u;
                lo.localCap = 0u;
                lo.nextLabel = 1u;
                lo.breakLabel = 0u;
                lo.continueLabel = 0u;
                lo.curMethod = meth;
                lo.methodTouchesSecure = touchesSec;
                lo.methodCaps = mCaps;

                for (u16 p = 0u; p < (*cm).paramCount; p++) {
                    u8 rfl = 0u;
                    if (((*cm).params[p].flags & VEX_CPARAM_SECURE) != 0u) { rfl = (u8) (rfl | VEX_CREG_SECURE); }
                    if (((*cm).params[p].flags & VEX_CPARAM_TRANSIENT) != 0u) { rfl = (u8) (rfl | VEX_CREG_TRANSIENT); }
                    bool pSl = (*cm).params[p].isSlice || (((*cm).params[p].flags & VEX_CPARAM_VARIADIC) != 0u);
                    u16 elemTy = pSl ? (*cm).params[p].typeIdx : 0u;
                    u16 preg = VexComp_allocRegEx(&lo, (*cm).params[p].typeIdx, elemTy, rfl, pSl);
                    VexStr pname = (*out).names[(*cm).params[p].nameIdx].text;
                    VexComp_pushLocalEx(&lo, pname, preg, (*cm).params[p].typeIdx, elemTy, rfl, pSl);
                    if (lo.localCount > 0u) {
                        bool isImpSelf = needImplicitSelf && p == 0u;
                        bytes astIdx = needImplicitSelf ? (p > 0u ? (bytes) (p - 1u) : (*meth).paramCount) : (bytes) p;
                        if (!isImpSelf && astIdx < (*meth).paramCount) {
                            if (!pSl && VexComp_isTryType((*meth).params[astIdx].typeName)) {
                                u16 pOkTy = 0u;
                                bool pOkSl = false;
                                u16 pErrTy = VexComp_internType(&lo, VexStr_fromC("Error"));
                                bool pErrSl = false;
                                if ((*meth).params[astIdx].genericArgCount >= 1u) {
                                    VexComp_parseTryArg(&lo, (*meth).params[astIdx].genericArgs[0], &pOkTy, &pOkSl);
                                }
                                if ((*meth).params[astIdx].genericArgCount >= 2u) {
                                    VexComp_parseTryArg(&lo, (*meth).params[astIdx].genericArgs[1], &pErrTy, &pErrSl);
                                }
                                lo.locals[lo.localCount - 1u].elemTypeIdx = pOkTy;
                                lo.locals[lo.localCount - 1u].tryErrTypeIdx = pErrTy;
                                lo.locals[lo.localCount - 1u].tryOkIsSlice = pOkSl;
                                lo.locals[lo.localCount - 1u].tryErrIsSlice = pErrSl;
                            } else if (!pSl && VexComp_isCoexistType((*meth).params[astIdx].typeName)) {
                                lo.locals[lo.localCount - 1u].coexistArms = (*meth).params[astIdx].genericArgs;
                                lo.locals[lo.localCount - 1u].coexistArmCount = (*meth).params[astIdx].genericArgCount;
                            } else if ((*meth).params[astIdx].isFnParam) {
                                lo.locals[lo.localCount - 1u].isFnVar = !pSl;
                                lo.locals[lo.localCount - 1u].fnRetTypeIdx =
                                    (*meth).params[astIdx].fnReturnType.len > 0u
                                        ? VexComp_internType(&lo, (*meth).params[astIdx].fnReturnType)
                                        : VexComp_internType(&lo, VexStr_fromC("void"));
                            } else if ((*meth).params[astIdx].isAnonParam || (*meth).params[astIdx].paramFieldCount > 0u) {
                                lo.locals[lo.localCount - 1u].paramPackAst = &(*meth).params[astIdx];
                            } else {
                                readonly VexParamDecl *ppd = nullptr;
                                readonly VexParamVariant *ppv = nullptr;
                                if (VexComp_resolveParamField(ov, f, &(*meth).params[astIdx], &ppd, &ppv) && ppd && ppv) {
                                    lo.locals[lo.localCount - 1u].paramDeclName = (*ppd).name;
                                    lo.locals[lo.localCount - 1u].paramVariant = (*ppv).name;
                                } else if (!(*meth).params[astIdx].isSlice &&
                                           vex_overseer_find_param_decl(ov, f, (*meth).params[astIdx].typeName, nullptr) != nullptr) {
                                    lo.locals[lo.localCount - 1u].paramDeclName = (*meth).params[astIdx].typeName;
                                }
                            }
                        }
                    }
                }
                bool isErrCls = VexStr_equalsC((*f).className, "Error") ||
                                VexStr_equalsC((*f).className, "StackFrame") ||
                                VexStr_equalsC((*f).className, "String") ||
                                (ov && VexComp_isSubclassOf(ov, (*f).className, VexStr_fromC("Error")));
                lo.emitTrace = !(*meth).isHotcode && !(*meth).isDiscrete && !isErrCls;
                if (lo.emitTrace) {
                    VexComp_emitTracePush(&lo, (*f).filename ? (*f).filename : "",
                                          (*f).className, (*meth).name,
                                          (u32) (*meth).line, 1u);
                }
                VexComp_lowerStmts(&lo, (*meth).body, (*meth).bodyCount, retTyIdx);
                if (lo.instrCount == 0u ||
                    (lo.instrs[lo.instrCount - 1u].op != (u8) VEX_OP_RET &&
                     lo.instrs[lo.instrCount - 1u].op != (u8) VEX_OP_RET_VOID &&
                     lo.instrs[lo.instrCount - 1u].op != (u8) VEX_OP_TRAP)) {
                    if (lo.emitTrace) {
                        VexComp_emitTracePop(&lo);
                    }
                    VexCompInstr rv;
                    memset(&rv, 0, sizeof(rv));
                    rv.op = (u8) VEX_OP_RET_VOID;
                    VexComp_emit(&lo, rv);
                }
                (*cm).regTypes = lo.regTypes;
                (*cm).regCount = lo.regCount;
                (*cm).instrs = lo.instrs;
                (*cm).instrCount = lo.instrCount;
                (*cm).instrLines = lo.instrLines;
                (*cm).instrCols = lo.instrCols;
                if (lo.instrCount > 0u) {
                    (*out).flags |= VEX_CUNIT_HAS_LINES;
                }
                touchesSec = lo.methodTouchesSecure;
                mCaps = lo.methodCaps;
            }
            if (touchesSec) {
                (*cm).flags |= VEX_CFN_SCRUB_FRAME;
            }
            (*cm).requiredCaps = mCaps;
            unitCaps = unitCaps | mCaps;
        }
        for (u32 si = 0u; si < lo.synthCount; si++) {
            readonly VexExpr *se = lo.synthExprs[si];
            u32 smIdx = lo.synthMethIdx[si];
            VexCompMethod *cm = &(*out).methods[smIdx];
            memset(cm, 0, sizeof(VexCompMethod));
            char nameBuf[64];
            if ((*se).kind == VEX_EXPR_EMPTY_BLOCK) {
                snprintf(nameBuf, sizeof(nameBuf), "__empty_%u", si);
            } else {
                snprintf(nameBuf, sizeof(nameBuf), "__lambda_%u", (*se).as.lambda.lambdaId);
            }
            bytes nlen = strlen(nameBuf);
            char *ncopy = (char *) VexCompilerArena_alloc(arena, nlen + 1u);
            memcpy(ncopy, nameBuf, nlen + 1u);
            VexStr sName = VexStr_fromParts(ncopy, nlen);
            VexStr sRet = ((*se).kind == VEX_EXPR_LAMBDA && (*se).as.lambda.returnType.len > 0u)
                              ? (*se).as.lambda.returnType
                              : VexStr_fromC("void");
            bool sRetSlice = ((*se).kind == VEX_EXPR_LAMBDA) ? (*se).as.lambda.returnIsSlice : false;
            u16 sRetTyIdx = VexComp_internType(&lo, sRet);
            u16 sParamCount = ((*se).kind == VEX_EXPR_LAMBDA) ? (u16) (*se).as.lambda.paramCount : 0u;
            (*cm).nameIdx = VexComp_internName(&lo, (u8) VEX_CNAME_FN, sName, sRetSlice ? 1u : 0u, sRetTyIdx, sParamCount);
            (*cm).retTypeIdx = sRetTyIdx;
            (*cm).retIsSlice = sRetSlice;
            (*cm).retFlags = sRetSlice ? (u8) VEX_CREG_SLICE : 0u;
            (*cm).flags = VEX_CFN_LAMBDA;

            lo.regTypes = nullptr;
            lo.regCount = 0u;
            lo.regCap = 0u;
            lo.instrs = nullptr;
            lo.instrCount = 0u;
            lo.instrCap = 0u;
            lo.instrLines = nullptr;
            lo.instrCols = nullptr;
            lo.curLine = 0u;
            lo.curCol = 0u;
            lo.locals = nullptr;
            lo.localCount = 0u;
            lo.localCap = 0u;
            lo.nextLabel = 1u;
            lo.breakLabel = 0u;
            lo.continueLabel = 0u;
            lo.methodTouchesSecure = false;
            lo.methodCaps = VEX_CAP_NONE;

            if ((*se).kind == VEX_EXPR_LAMBDA && (*se).as.lambda.paramCount > 0u) {
                (*cm).params = (VexCompParam *) VexCompilerArena_alloc(arena, (*se).as.lambda.paramCount * sizeof(VexCompParam));
                (*cm).paramCount = (u16) (*se).as.lambda.paramCount;
                for (bytes p = 0u; p < (*se).as.lambda.paramCount; p++) {
                    readonly VexParam *lp = &(*se).as.lambda.params[p];
                    bool isFnP = (*lp).isFnParam;
                    VexStr pty = isFnP ? VexStr_fromC("u64") : (*lp).typeName;
                    bool pIsSlice = isFnP ? false : (*lp).isSlice;
                    if (!isFnP) {
                        VexComp_unwrapArrayType(pty, (*lp).genericArgs, (*lp).genericArgCount,
                                                pIsSlice, &pty, &pIsSlice);
                    }
                    u8 pflags = pIsSlice ? (u8) VEX_CPARAM_SLICE : 0u;
                    (*cm).params[p].nameIdx = VexComp_internName(&lo, (u8) VEX_CNAME_STR, (*lp).name, 0u, 0u, 0u);
                    (*cm).params[p].typeIdx = VexComp_internType(&lo, pty);
                    (*cm).params[p].flags = pflags;
                    (*cm).params[p].isSlice = pIsSlice;
                    (*cm).params[p].isSelf = false;
                    u16 elemTy = pIsSlice ? (*cm).params[p].typeIdx : 0u;
                    u16 preg = VexComp_allocRegEx(&lo, (*cm).params[p].typeIdx, elemTy, 0u, pIsSlice);
                    VexComp_pushLocalEx(&lo, (*lp).name, preg, (*cm).params[p].typeIdx, elemTy, 0u, pIsSlice);
                    if (isFnP && lo.localCount > 0u) {
                        lo.locals[lo.localCount - 1u].isFnVar = true;
                        lo.locals[lo.localCount - 1u].fnRetTypeIdx =
                            (*lp).fnReturnType.len > 0u
                                ? VexComp_internType(&lo, (*lp).fnReturnType)
                                : VexComp_internType(&lo, VexStr_fromC("void"));
                    }
                }
            }
            if ((*se).kind == VEX_EXPR_LAMBDA) {
                VexComp_lowerStmts(&lo, (*se).as.lambda.body, (*se).as.lambda.bodyCount, sRetTyIdx);
            }
            if (lo.instrCount == 0u ||
                (lo.instrs[lo.instrCount - 1u].op != (u8) VEX_OP_RET &&
                 lo.instrs[lo.instrCount - 1u].op != (u8) VEX_OP_RET_VOID &&
                 lo.instrs[lo.instrCount - 1u].op != (u8) VEX_OP_TRAP)) {
                VexCompInstr rv;
                memset(&rv, 0, sizeof(rv));
                rv.op = (u8) VEX_OP_RET_VOID;
                VexComp_emit(&lo, rv);
            }
            (*cm).regTypes = lo.regTypes;
            (*cm).regCount = lo.regCount;
            (*cm).instrs = lo.instrs;
            (*cm).instrCount = lo.instrCount;
            (*cm).instrLines = lo.instrLines;
            (*cm).instrCols = lo.instrCols;
            if (lo.instrCount > 0u) {
                (*out).flags |= VEX_CUNIT_HAS_LINES;
            }
            (*cm).requiredCaps = lo.methodCaps;
            unitCaps = unitCaps | lo.methodCaps;
        }
    }
    vex_compactor_trim_unit(arena, out, nullptr);
    for (u32 si = 0u; si < lo.airSlotCount; si++) {
        readonly VexCompMethod *matchM = nullptr;
        for (u32 mi = 0u; mi < (*out).methodCount; mi++) {
            readonly VexCompMethod *cand = &(*out).methods[mi];
            if (((*cand).flags & VEX_CFN_DISCRETE) == 0u) {
                continue;
            }
            if ((*cand).nameIdx < (*out).nameCount &&
                VexStr_equals((*out).names[(*cand).nameIdx].text, lo.airSlotMethName[si])) {
                matchM = cand;
                break;
            }
        }
        if (!matchM) {
            continue;
        }
        u8 *bcData = nullptr;
        bytes bcLen = 0u;
        if (vex_air_emit_discrete_method_bc(arena, out, matchM,
                                            lo.airSlotEntryName[si],
                                            VEX_AIR_STAGE_FRAGMENT,
                                            &bcData, &bcLen)) {
            VexAirFuncDesc fd;
            memset(&fd, 0, sizeof(fd));
            fd.name = lo.airSlotEntryName[si];
            fd.stage = VEX_AIR_STAGE_FRAGMENT;
            fd.bitcode = bcData;
            fd.bitcodeLen = bcLen;
            VexAirMetallib lib;
            memset(&lib, 0, sizeof(lib));
            if (vex_air_pack_metallib(arena, &fd, 1u, &lib) && lib.data && lib.len > 0u) {
                (*out).names[lo.airSlotNameIdx[si]].text = VexStr_fromParts((string) lib.data, lib.len);
            }
        }
    }
    (*out).requiredCaps = unitCaps;
    if (hasAnyDoc) {
        (*out).flags |= VEX_CUNIT_HAS_DOCS;
    }

    u32 annotCap = 0u;
    for (bytes a = 0u; a < (*f).annotCount; a++) {
        VexComp_collectAnnotUse(&lo, &annotCap, 0u, 0u, f, &(*f).annots[a], false);
    }
    if (ov && (*f).parentName.len > 0u) {
        VexStr pName = (*f).parentName;
        u32 pDepth = 0u;
        while (pName.len > 0u && pDepth < 64u) {
            readonly VexFile *pf = vex_overseer_find_class(ov, pName);
            if (!pf) {
                break;
            }
            for (bytes a = 0u; a < (*pf).annotCount; a++) {
                VexComp_collectAnnotUse(&lo, &annotCap, 0u, 0u, pf, &(*pf).annots[a], true);
            }
            pName = (*pf).parentName;
            pDepth = pDepth + 1u;
        }
    }
    for (bytes i = 0u; i < (*f).fieldCount; i++) {
        for (bytes a = 0u; a < (*f).fields[i].annotCount; a++) {
            VexComp_collectAnnotUse(&lo, &annotCap, 1u, (u16) i, f, &(*f).fields[i].annots[a], false);
        }
    }
    for (bytes m = 0u; m < (*f).methodCount; m++) {
        for (bytes a = 0u; a < (*f).methods[m].annotCount; a++) {
            VexComp_collectAnnotUse(&lo, &annotCap, 2u, (u16) m, f, &(*f).methods[m].annots[a], false);
        }
    }
    for (bytes ie = 0u; ie < (*f).implEntryCount; ie++) {
        VexComp_collectImplEntry(&lo, &annotCap, &(*f).implEntries[ie]);
    }
    if ((*out).annotCount > 0u) {
        (*out).flags |= VEX_CUNIT_HAS_ANNT;
    }

    u64 h = 14695981039346656037ULL;
    h = VexComp_fnvStr(h, (*out).className);
    h = VexComp_fnvStr(h, (*out).packageName);
    h = VexComp_fnvUpdate(h, &(*out).requiredCaps, sizeof((*out).requiredCaps));
    h = VexComp_fnvUpdate(h, &(*out).structSize, sizeof((*out).structSize));
    h = VexComp_fnvUpdate(h, &(*out).structAlign, sizeof((*out).structAlign));
    for (u32 i = 0u; i < (*out).fieldCount; i++) {
        h = VexComp_fnvStr(h, (*out).names[(*out).fields[i].nameIdx].text);
        h = VexComp_fnvStr(h, (*out).names[(*out).fields[i].typeIdx].text);
        h = VexComp_fnvUpdate(h, &(*out).fields[i].offsetBytes, sizeof((*out).fields[i].offsetBytes));
        h = VexComp_fnvUpdate(h, &(*out).fields[i].sizeBytes, sizeof((*out).fields[i].sizeBytes));
    }
    for (u32 m = 0u; m < (*out).methodCount; m++) {
        if (((*out).methods[m].flags & VEX_CFN_PRIVATE) != 0u) {
            continue;
        }
        h = VexComp_fnvStr(h, (*out).names[(*out).methods[m].nameIdx].text);
        h = VexComp_fnvStr(h, (*out).names[(*out).methods[m].retTypeIdx].text);
        for (u16 p = 0u; p < (*out).methods[m].paramCount; p++) {
            h = VexComp_fnvStr(h, (*out).names[(*out).methods[m].params[p].typeIdx].text);
        }
    }
    (*out).abiHash = h;
    return true;
}

static fn VexCompBuf_reserve(VexCompBuf *b, bytes need)
{
    if ((*b).len + need <= (*b).cap) {
        return;
    }
    bytes next = (*b).cap > 0u ? (*b).cap * 2u : 1024u;
    while (next < (*b).len + need) {
        next = next * 2u;
    }
    (*b).data = (u8 *) VexCompilerArena_grow((*b).arena, (*b).data, (*b).cap, next);
    (*b).cap = next;
}

static fn VexCompBuf_putU8(VexCompBuf *b, u8 v)
{
    VexCompBuf_reserve(b, 1u);
    (*b).data[(*b).len] = v;
    (*b).len = (*b).len + 1u;
}

static fn VexCompBuf_putU16(VexCompBuf *b, u16 v)
{
    VexCompBuf_reserve(b, 2u);
    (*b).data[(*b).len] = (u8) (v & 0xFFu);
    (*b).data[(*b).len + 1u] = (u8) ((v >> 8u) & 0xFFu);
    (*b).len = (*b).len + 2u;
}

static fn VexCompBuf_putU32(VexCompBuf *b, u32 v)
{
    VexCompBuf_reserve(b, 4u);
    for (u32 i = 0u; i < 4u; i++) {
        (*b).data[(*b).len + i] = (u8) ((v >> (i * 8u)) & 0xFFu);
    }
    (*b).len = (*b).len + 4u;
}

static fn VexCompBuf_putU64(VexCompBuf *b, u64 v)
{
    VexCompBuf_reserve(b, 8u);
    for (u32 i = 0u; i < 8u; i++) {
        (*b).data[(*b).len + i] = (u8) ((v >> (i * 8u)) & 0xFFu);
    }
    (*b).len = (*b).len + 8u;
}

static fn VexCompBuf_putStr(VexCompBuf *b, VexStr s)
{
    VexCompBuf_putU32(b, (u32) s.len);
    if (s.len > 0u && s.data) {
        VexCompBuf_reserve(b, s.len);
        memcpy((*b).data + (*b).len, s.data, s.len);
        (*b).len = (*b).len + s.len;
    }
}

/**
 * Serializes a VexCompUnit to a binary .vexc v2 file on disk.
 * @param arena   compiler arena for temporary buffer allocation
 * @param unit    compacted unit to serialize
 * @param outPath destination .vexc file path
 * @return true on success
 */
bool vex_compactor_write_bytes(VexCompilerArena *arena,
                               readonly VexCompUnit *unit,
                               u8 **outData,
                               bytes *outLen)
{
    if (!arena || !unit || !outData || !outLen) {
        return false;
    }
    VexCompBuf b;
    memset(&b, 0, sizeof(VexCompBuf));
    b.arena = arena;

    VexCompBuf_putU8(&b, (u8) VEX_COMP_MAGIC_0);
    VexCompBuf_putU8(&b, (u8) VEX_COMP_MAGIC_1);
    VexCompBuf_putU8(&b, (u8) VEX_COMP_MAGIC_2);
    VexCompBuf_putU8(&b, (u8) VEX_COMP_MAGIC_3);
    VexCompBuf_putU16(&b, (*unit).versionMajor);
    VexCompBuf_putU16(&b, (*unit).versionMinor);
    VexCompBuf_putU32(&b, (*unit).flags);
    VexCompBuf_putU64(&b, (*unit).abiHash);
    VexCompBuf_putU64(&b, (*unit).requiredCaps);
    VexCompBuf_putU32(&b, (*unit).structSize);
    VexCompBuf_putU16(&b, (*unit).structAlign);
    VexCompBuf_putU16(&b, (*unit).structPadding);
    VexCompBuf_putU16(&b, (*unit).parentTypeIdx);
    VexCompBuf_putStr(&b, (*unit).className);
    VexCompBuf_putStr(&b, (*unit).packageName);
    VexCompBuf_putStr(&b, (*unit).symbolPrefix);

    VexCompBuf_putU32(&b, (*unit).depCount);
    for (u32 i = 0u; i < (*unit).depCount; i++) {
        VexCompBuf_putU8(&b, (*unit).deps[i].kind);
        VexCompBuf_putStr(&b, (*unit).deps[i].path);
        VexCompBuf_putStr(&b, (*unit).deps[i].alias);
        VexCompBuf_putStr(&b, (*unit).deps[i].targetPrefix);
    }

    VexCompBuf_putU32(&b, (*unit).nameCount);
    for (u32 i = 0u; i < (*unit).nameCount; i++) {
        VexCompBuf_putU8(&b, (*unit).names[i].kind);
        VexCompBuf_putU8(&b, (*unit).names[i].flags);
        VexCompBuf_putU16(&b, (*unit).names[i].auxA);
        VexCompBuf_putU16(&b, (*unit).names[i].auxB);
        VexCompBuf_putStr(&b, (*unit).names[i].text);
    }

    VexCompBuf_putU32(&b, (*unit).fieldCount);
    for (u32 i = 0u; i < (*unit).fieldCount; i++) {
        u16 ff = (*unit).fields[i].flags;
        if ((*unit).fields[i].isSlice) { ff = (u16) (ff | VEX_CFLD_SLICE); }
        if ((*unit).fields[i].isPrivate) { ff = (u16) (ff | VEX_CFLD_PRIVATE); }
        if ((*unit).fields[i].isFinal) { ff = (u16) (ff | VEX_CFLD_FINAL); }
        VexCompBuf_putU16(&b, (*unit).fields[i].nameIdx);
        VexCompBuf_putU16(&b, (*unit).fields[i].typeIdx);
        VexCompBuf_putU16(&b, ff);
        VexCompBuf_putU32(&b, (*unit).fields[i].offsetBytes);
        VexCompBuf_putU32(&b, (*unit).fields[i].sizeBytes);
        VexCompBuf_putU16(&b, (*unit).fields[i].alignBytes);
        VexCompBuf_putU32(&b, (*unit).fields[i].arrayLen);
    }

    VexCompBuf_putU32(&b, (*unit).modVarCount);
    for (u32 i = 0u; i < (*unit).modVarCount; i++) {
        VexCompBuf_putU16(&b, (*unit).modVars[i].nameIdx);
        VexCompBuf_putU16(&b, (*unit).modVars[i].typeIdx);
        VexCompBuf_putU16(&b, (*unit).modVars[i].flags);
        VexCompBuf_putU64(&b, (u64) (*unit).modVars[i].initImm);
    }

    VexCompBuf_putU32(&b, (*unit).shaderCount);
    for (u32 i = 0u; i < (*unit).shaderCount; i++) {
        readonly VexCompShader *sh = &(*unit).shaders[i];
        VexCompBuf_putU16(&b, (*sh).symNameIdx);
        VexCompBuf_putU16(&b, (*sh).mslEntryIdx);
        VexCompBuf_putU16(&b, (*sh).vkEntryIdx);
        VexCompBuf_putU8(&b, (*sh).sliceBufCount);
        VexCompBuf_putU8(&b, (*sh).hasUniforms);
        VexCompBuf_putU16(&b, (*sh).uniformSizeBytes);
        VexCompBuf_putU32(&b, (*sh).localX);
        VexCompBuf_putU32(&b, (*sh).localY);
        VexCompBuf_putU32(&b, (*sh).localZ);
        VexCompBuf_putStr(&b, (*sh).mslSrc);
        VexCompBuf_putStr(&b, (*sh).glslSrc);
        VexCompBuf_putU32(&b, (*sh).spvByteLen);
        if ((*sh).spvByteLen > 0u && (*sh).spvBytes) {
            VexCompBuf_reserve(&b, (bytes) (*sh).spvByteLen);
            memcpy(b.data + b.len, (*sh).spvBytes, (bytes) (*sh).spvByteLen);
            b.len = b.len + (bytes) (*sh).spvByteLen;
        }
    }

    VexCompBuf_putU32(&b, (*unit).methodCount);
    for (u32 m = 0u; m < (*unit).methodCount; m++) {
        readonly VexCompMethod *cm = &(*unit).methods[m];
        u8 rf = (*cm).retFlags;
        if ((*cm).retIsSlice) { rf = (u8) (rf | VEX_CREG_SLICE); }
        VexCompBuf_putU16(&b, (*cm).nameIdx);
        VexCompBuf_putU16(&b, (*cm).retTypeIdx);
        VexCompBuf_putU8(&b, rf);
        VexCompBuf_putU32(&b, (*cm).flags);
        VexCompBuf_putU64(&b, (*cm).requiredCaps);
        VexCompBuf_putU16(&b, (*cm).checkCount);
        VexCompBuf_putU16(&b, (*cm).provedSafeCount);
        VexCompBuf_putU16(&b, (*cm).externAliasIdx);

        VexCompBuf_putU16(&b, (*cm).paramCount);
        for (u16 p = 0u; p < (*cm).paramCount; p++) {
            u8 pflags = (*cm).params[p].flags;
            if ((*cm).params[p].isSlice) { pflags = (u8) (pflags | VEX_CPARAM_SLICE); }
            if ((*cm).params[p].isSelf) { pflags = (u8) (pflags | VEX_CPARAM_SELF); }
            VexCompBuf_putU16(&b, (*cm).params[p].nameIdx);
            VexCompBuf_putU16(&b, (*cm).params[p].typeIdx);
            VexCompBuf_putU8(&b, pflags);
        }

        VexCompBuf_putU16(&b, (*cm).regCount);
        for (u16 r = 0u; r < (*cm).regCount; r++) {
            u8 rflags = (*cm).regTypes[r].regFlags;
            if ((*cm).regTypes[r].isSlice) { rflags = (u8) (rflags | VEX_CREG_SLICE); }
            VexCompBuf_putU16(&b, (*cm).regTypes[r].typeIdx);
            VexCompBuf_putU16(&b, (*cm).regTypes[r].elemTypeIdx);
            VexCompBuf_putU8(&b, rflags);
        }

        VexCompBuf_putU32(&b, (*cm).instrCount);
        for (u32 k = 0u; k < (*cm).instrCount; k++) {
            readonly VexCompInstr *ins = &(*cm).instrs[k];
            VexCompBuf_putU8(&b, (*ins).op);
            VexCompBuf_putU8(&b, (*ins).flags);
            VexCompBuf_putU16(&b, (*ins).dst);
            VexCompBuf_putU16(&b, (*ins).a);
            VexCompBuf_putU16(&b, (*ins).b);
            VexCompBuf_putU16(&b, (*ins).c);
            VexCompBuf_putU16(&b, (*ins).d);
            VexCompBuf_putU64(&b, (u64) (*ins).imm);
        }
    }

    if (((*unit).flags & VEX_CUNIT_HAS_DOCS) != 0u) {
        VexCompBuf_putU8(&b, (u8) 'D');
        VexCompBuf_putU8(&b, (u8) 'O');
        VexCompBuf_putU8(&b, (u8) 'C');
        VexCompBuf_putU8(&b, (u8) 'S');
        VexCompBuf_putStr(&b, (*unit).packageDoc);
        VexCompBuf_putStr(&b, (*unit).classDoc);
        VexCompBuf_putU32(&b, (*unit).fieldCount);
        for (u32 i = 0u; i < (*unit).fieldCount; i++) {
            VexCompBuf_putStr(&b, (*unit).fields[i].docComment);
        }
        VexCompBuf_putU32(&b, (*unit).methodCount);
        for (u32 m = 0u; m < (*unit).methodCount; m++) {
            VexCompBuf_putStr(&b, (*unit).methods[m].docComment);
        }
    }

    if (((*unit).flags & VEX_CUNIT_HAS_LINES) != 0u) {
        VexCompBuf_putU8(&b, (u8) 'L');
        VexCompBuf_putU8(&b, (u8) 'I');
        VexCompBuf_putU8(&b, (u8) 'N');
        VexCompBuf_putU8(&b, (u8) 'E');
        bytes secBytes = 4u + (*unit).sourceFilename.len + 4u;
        for (u32 m = 0u; m < (*unit).methodCount; m++) {
            readonly VexCompMethod *cm = &(*unit).methods[m];
            secBytes = secBytes + 4u;
            u32 spanCount = 0u;
            if ((*cm).instrCount > 0u && (*cm).instrLines && (*cm).instrCols) {
                u32 prevL = (*cm).instrLines[0];
                u16 prevC = (*cm).instrCols[0];
                spanCount = 1u;
                for (u32 pc = 1u; pc < (*cm).instrCount; pc++) {
                    if ((*cm).instrLines[pc] != prevL || (*cm).instrCols[pc] != prevC) {
                        prevL = (*cm).instrLines[pc];
                        prevC = (*cm).instrCols[pc];
                        spanCount = spanCount + 1u;
                    }
                }
            }
            secBytes = secBytes + (bytes) spanCount * 10u;
        }
        VexCompBuf_putU32(&b, (u32) secBytes);
        VexCompBuf_putStr(&b, (*unit).sourceFilename);
        VexCompBuf_putU32(&b, (*unit).methodCount);
        for (u32 m = 0u; m < (*unit).methodCount; m++) {
            readonly VexCompMethod *cm = &(*unit).methods[m];
            u32 spanCount = 0u;
            if ((*cm).instrCount > 0u && (*cm).instrLines && (*cm).instrCols) {
                u32 prevL = (*cm).instrLines[0];
                u16 prevC = (*cm).instrCols[0];
                spanCount = 1u;
                for (u32 pc = 1u; pc < (*cm).instrCount; pc++) {
                    if ((*cm).instrLines[pc] != prevL || (*cm).instrCols[pc] != prevC) {
                        prevL = (*cm).instrLines[pc];
                        prevC = (*cm).instrCols[pc];
                        spanCount = spanCount + 1u;
                    }
                }
            }
            VexCompBuf_putU32(&b, spanCount);
            if (spanCount > 0u) {
                u32 prevL = (*cm).instrLines[0];
                u16 prevC = (*cm).instrCols[0];
                VexCompBuf_putU32(&b, 0u);
                VexCompBuf_putU32(&b, prevL);
                VexCompBuf_putU16(&b, prevC);
                for (u32 pc = 1u; pc < (*cm).instrCount; pc++) {
                    if ((*cm).instrLines[pc] != prevL || (*cm).instrCols[pc] != prevC) {
                        prevL = (*cm).instrLines[pc];
                        prevC = (*cm).instrCols[pc];
                        VexCompBuf_putU32(&b, pc);
                        VexCompBuf_putU32(&b, prevL);
                        VexCompBuf_putU16(&b, prevC);
                    }
                }
            }
        }
    }

    if (((*unit).flags & VEX_CUNIT_HAS_ANNT) != 0u) {
        VexCompBuf_putU8(&b, (u8) 'A');
        VexCompBuf_putU8(&b, (u8) 'N');
        VexCompBuf_putU8(&b, (u8) 'N');
        VexCompBuf_putU8(&b, (u8) 'T');
        bytes secBytes = 4u;
        for (u32 i = 0u; i < (*unit).annotCount; i++) {
            secBytes = secBytes + 10u + (bytes) (*unit).annots[i].argCount * 2u;
        }
        VexCompBuf_putU32(&b, (u32) secBytes);
        VexCompBuf_putU32(&b, (*unit).annotCount);
        for (u32 i = 0u; i < (*unit).annotCount; i++) {
            readonly VexCompAnnotEntry *ae = &(*unit).annots[i];
            VexCompBuf_putU8(&b, (*ae).targetKind);
            VexCompBuf_putU16(&b, (*ae).targetIdx);
            VexCompBuf_putU8(&b, (*ae).retention);
            VexCompBuf_putU16(&b, (*ae).nameIdx);
            VexCompBuf_putU16(&b, (*ae).ownerNameIdx);
            VexCompBuf_putU16(&b, (*ae).argCount);
            for (u16 k = 0u; k < (*ae).argCount; k++) {
                VexCompBuf_putU16(&b, (*ae).argStrIdx[k]);
            }
        }
    }

    *outData = b.data;
    *outLen = b.len;
    return true;
}

/**
 * Serializes a VexCompUnit to a binary .vexc file on disk.
 * @param arena   compiler arena for temporary buffer allocation
 * @param unit    compacted unit to serialize
 * @param outPath destination .vexc file path
 * @return true on success
 */
bool vex_compactor_write_file(VexCompilerArena *arena,
                              readonly VexCompUnit *unit,
                              string outPath)
{
    u8 *data = nullptr;
    bytes len = 0u;
    if (!vex_compactor_write_bytes(arena, unit, &data, &len)) {
        return false;
    }
    FILE *fp = fopen(outPath, "wb");
    if (!fp) {
        vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "error: [COMPACTOR]: cannot open '%s' for writing\n", outPath);
        return false;
    }
    bytes written = fwrite(data, 1u, len, fp);
    fclose(fp);
    if (written != len) {
        vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "error: [COMPACTOR]: short write to '%s'\n", outPath);
        return false;
    }
    return true;
}
