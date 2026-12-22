#include "compactor/compactor.h"
#include "emit/emit_gpu.h"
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

static bool VexComp_resolveParamField(readonly VexOverseer *ov, readonly VexFile *file,
                                      readonly VexParam *p,
                                      readonly VexParamDecl **outDecl,
                                      readonly VexParamVariant **outVar)
{
    if (outDecl) { *outDecl = nullptr; }
    if (outVar) { *outVar = nullptr; }
    if (!ov || !p || (*p).isSelf || (*p).isFnParam || (*p).isSlice) {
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
        if ((!eCls || !(*eCls).hasStruct) && vex_overseer_find_enum((*lo).ov, ty) != nullptr) {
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
    (*lo).locals[(*lo).localCount].name = name;
    (*lo).locals[(*lo).localCount].reg = reg;
    (*lo).locals[(*lo).localCount].typeIdx = typeIdx;
    (*lo).locals[(*lo).localCount].elemTypeIdx = elemTypeIdx;
    (*lo).locals[(*lo).localCount].regFlags = regFlags;
    (*lo).locals[(*lo).localCount].isSlice = isSlice;
    (*lo).localCount = (*lo).localCount + 1u;
}

static u64 VexComp_coexistTypeTag(VexStr name)
{
    u64 h = 14695981039346656037ULL;
    if (name.data && name.len > 0u) {
        bytes start = 0u;
        bytes end = name.len;
        for (bytes i = 0u; i < name.len; i++) {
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
    return h | 1ULL;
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
    if (VexStr_equalsC(hdr, "shim/vulkan.h")) {
        return VEX_CAP_GPU;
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
        VexStr_equalsC(objName, "FragmentCompute")) {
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
        if (cls && !(*cls).isScalar && !(*cls).isPrimitive) {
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
        VexStr_equalsC(ty, "range")) {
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
    readonly VexFile *walk = cls;
    for (u32 hop = 0u; walk && hop < 16u && !declFld; hop++) {
        for (bytes i = 0u; i < (*walk).fieldCount; i++) {
            if (VexStr_equals((*walk).fields[i].name, fieldName)) {
                declFld = &(*walk).fields[i];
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
    if (Substrate_computeClassLayout((*lo).ov, cls, (*lo).arena, &fl, &flCount, &sz, &al, &pad)) {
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
           VexStr_equalsC(name, "Class") || VexStr_equalsC(name, "UTF8") ||
           VexStr_equalsC(name, "Bool") || VexStr_equalsC(name, "ObjC") ||
           VexStr_equalsC(name, "Window") || VexStr_equalsC(name, "GraphicsCompute") ||
           VexStr_equalsC(name, "GraphicsDevice") || VexStr_equalsC(name, "GraphicsBuffer") ||
           VexStr_equalsC(name, "Number") || VexStr_equalsC(name, "Struct") ||
           VexStr_equalsC(name, "Compiler") || VexStr_equalsC(name, "Function") ||
           VexStr_equalsC(name, "Relational") || VexStr_equalsC(name, "RawAbi") ||
           VexStr_equalsC(name, "Discrete");
}

static bool VexComp_isGpuHandleType(VexStr name)
{
    return VexStr_equalsC(name, "GraphicsDevice") || VexStr_equalsC(name, "GraphicsBuffer") ||
           VexStr_equalsC(name, "GraphicsCompute");
}

static u16 VexComp_emitCapCallEx(VexCompLowerer *lo, u16 capOp, u16 capBit,
                                 const u16 *argRegs, bytes argc, u16 retTy,
                                 u16 elemTy, bool retIsSlice)
{
    for (bytes i = 0u; i < argc; i++) {
        VexCompInstr ains;
        memset(&ains, 0, sizeof(ains));
        ains.op = (u8) VEX_OP_ARG;
        ains.dst = (u16) i;
        ains.a = argRegs[i];
        VexComp_emit(lo, ains);
    }
    u16 res = retIsSlice
        ? VexComp_allocRegEx(lo, retTy, elemTy, (u8) VEX_CREG_SLICE, true)
        : VexComp_allocReg(lo, retTy, false);
    VexCompInstr ci;
    memset(&ci, 0, sizeof(ci));
    ci.op = (u8) VEX_OP_CALL_CAP;
    ci.dst = res;
    ci.a = capOp;
    ci.b = capBit;
    ci.d = (u16) argc;
    VexComp_emit(lo, ci);
    return res;
}

static u16 VexComp_emitCapCall(VexCompLowerer *lo, u16 capOp, u16 capBit,
                               const u16 *argRegs, bytes argc, u16 retTy)
{
    return VexComp_emitCapCallEx(lo, capOp, capBit, argRegs, argc, retTy, 0u, false);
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
                for (bytes j = 0u; j < (*s).as.switchStmt.cases[i].bodyCount; j++) {
                    VexComp_collectLambdasStmt(lo, (*s).as.switchStmt.cases[i].body[j], baseMethodIdx);
                }
            }
            break;
        case VEX_STMT_DECONSTRUCT:
            VexComp_collectLambdasExpr(lo, (*s).as.decon.target, baseMethodIdx);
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
        u16 argRegs[16];
        bytes maxArgs = hasSelf ? 15u : 16u;
        bytes argc = exprArgCount < maxArgs ? exprArgCount : maxArgs;
        for (bytes i = 0u; i < argc; i++) {
            u16 argHint = 0xFFFFu;
            if (callee) {
                bytes pIdx = (hasSelf && (*callee).paramCount > 0u && (*callee).params[0].isSelf)
                                 ? (i + 1u)
                                 : i;
                if (pIdx < (*callee).paramCount && !(*callee).params[pIdx].isSlice &&
                    VexStr_equalsC((*callee).params[pIdx].typeName, "range")) {
                    argHint = VexComp_internType(lo, VexStr_fromC("range"));
                }
            }
            argRegs[i] = VexComp_lowerExpr(lo, exprArgs[i], argHint);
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
    if (vty.len == 0u) {
        vty = VexStr_fromC("string");
    }
    u16 vTyIdx = VexComp_internType(lo, vty);
    u16 elemSz = (u16) VexComp_typeByteSize((*lo).ov, vty);
    u16 i64Ty = VexComp_internType(lo, VexStr_fromC("i64"));

    /* Lower all argument expressions before emitting any VEX_OP_ARG. */
    bytes maxFixed = hasSelf ? 14u : 15u;
    bytes emitFixed = fixedUserCount < exprArgCount ? fixedUserCount : exprArgCount;
    if (emitFixed > maxFixed) {
        emitFixed = maxFixed;
    }
    u16 fixedRegs[16];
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

    u16 finalRegs[16];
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

static bool VexComp_tryLowerGpuMethod(VexCompLowerer *lo, VexStr clsName, VexStr methName,
                                      bool hasSelf, u16 selfReg,
                                      VexExpr *readonly *args, bytes argCount, u16 *outReg)
{
    u16 boolTy = VexComp_internType(lo, VexStr_fromC("bool"));
    u16 strTy = VexComp_internType(lo, VexStr_fromC("string"));
    u16 bytesTy = VexComp_internType(lo, VexStr_fromC("bytes"));
    u16 voidTy = VexComp_internType(lo, VexStr_fromC("void"));

    if (!VexComp_isGpuHandleType(clsName)) {
        return false;
    }

    u16 totalRegs[8];
    bytes total = 0u;
    if (hasSelf) {
        totalRegs[total] = selfReg;
        total = total + 1u;
    }
    for (bytes i = 0u; i < argCount && total < 8u; i++) {
        totalRegs[total] = VexComp_lowerExpr(lo, args[i], 0xFFFFu);
        total = total + 1u;
    }

    if (VexStr_equalsC(clsName, "GraphicsDevice")) {
        (*lo).methodCaps = (*lo).methodCaps | VEX_CAP_GPU;
        if (VexStr_equalsC(methName, "isMetalAvailable") || VexStr_equalsC(methName, "isVulkanAvailable")) {
            *outReg = VexComp_emitCapCall(lo, (u16) VEX_CAP_OP_GPU_IS_AVAILABLE, (u16) VEX_CAP_BIT_GPU,
                                          nullptr, 0u, boolTy);
            return true;
        }
        if (VexStr_equalsC(methName, "isOpen") && total >= 1u) {
            u16 z = VexComp_allocReg(lo, VexComp_internType(lo, VexStr_fromC("u64")), false);
            VexCompInstr cz;
            memset(&cz, 0, sizeof(cz));
            cz.op = (u8) VEX_OP_CONST_I64;
            cz.dst = z;
            cz.imm = 0;
            VexComp_emit(lo, cz);
            u16 res = VexComp_allocReg(lo, boolTy, false);
            VexCompInstr cmp;
            memset(&cmp, 0, sizeof(cmp));
            cmp.op = (u8) VEX_OP_CMP_NEQ;
            cmp.dst = res;
            cmp.a = totalRegs[0];
            cmp.b = z;
            VexComp_emit(lo, cmp);
            *outReg = res;
            return true;
        }
        if (VexStr_equalsC(methName, "name") && total >= 1u) {
            *outReg = VexComp_emitCapCall(lo, (u16) VEX_CAP_OP_GPU_DEVICE_NAME, (u16) VEX_CAP_BIT_GPU,
                                          totalRegs, 1u, strTy);
            return true;
        }
        if (VexStr_equalsC(methName, "waitIdle") && total >= 1u) {
            *outReg = VexComp_emitCapCall(lo, (u16) VEX_CAP_OP_GPU_WAIT_IDLE, (u16) VEX_CAP_BIT_GPU,
                                          totalRegs, 1u, boolTy);
            return true;
        }
        if (VexStr_equalsC(methName, "close") && total >= 1u) {
            *outReg = VexComp_emitCapCall(lo, (u16) VEX_CAP_OP_GPU_DEVICE_DESTROY, (u16) VEX_CAP_BIT_GPU,
                                          totalRegs, 1u, voidTy);
            return true;
        }
        if (VexStr_equalsC(methName, "nativeHandle") && total >= 1u) {
            *outReg = totalRegs[0];
            return true;
        }
    }

    if (VexStr_equalsC(clsName, "GraphicsBuffer")) {
        (*lo).methodCaps = (*lo).methodCaps | VEX_CAP_GPU;
        if (VexStr_equalsC(methName, "isOpen") && total >= 1u) {
            u16 z = VexComp_allocReg(lo, VexComp_internType(lo, VexStr_fromC("u64")), false);
            VexCompInstr cz;
            memset(&cz, 0, sizeof(cz));
            cz.op = (u8) VEX_OP_CONST_I64;
            cz.dst = z;
            cz.imm = 0;
            VexComp_emit(lo, cz);
            u16 res = VexComp_allocReg(lo, boolTy, false);
            VexCompInstr cmp;
            memset(&cmp, 0, sizeof(cmp));
            cmp.op = (u8) VEX_OP_CMP_NEQ;
            cmp.dst = res;
            cmp.a = totalRegs[0];
            cmp.b = z;
            VexComp_emit(lo, cmp);
            *outReg = res;
            return true;
        }
        if (VexStr_equalsC(methName, "size") && total >= 1u) {
            *outReg = VexComp_emitCapCall(lo, (u16) VEX_CAP_OP_GPU_BUFFER_SIZE, (u16) VEX_CAP_BIT_GPU,
                                          totalRegs, 1u, bytesTy);
            return true;
        }
        if (VexStr_equalsC(methName, "write") && total >= 5u) {
            *outReg = VexComp_emitCapCall(lo, (u16) VEX_CAP_OP_GPU_BUFFER_WRITE, (u16) VEX_CAP_BIT_GPU,
                                          totalRegs, 5u, boolTy);
            return true;
        }
        if (VexStr_equalsC(methName, "read") && total >= 5u) {
            *outReg = VexComp_emitCapCall(lo, (u16) VEX_CAP_OP_GPU_BUFFER_READ, (u16) VEX_CAP_BIT_GPU,
                                          totalRegs, 5u, boolTy);
            return true;
        }
        if (VexStr_equalsC(methName, "close") && total >= 1u) {
            *outReg = VexComp_emitCapCall(lo, (u16) VEX_CAP_OP_GPU_BUFFER_FREE, (u16) VEX_CAP_BIT_GPU,
                                          totalRegs, 1u, voidTy);
            return true;
        }
        if (VexStr_equalsC(methName, "nativeHandle") && total >= 1u) {
            *outReg = totalRegs[0];
            return true;
        }
    }

    if (VexStr_equalsC(clsName, "GraphicsCompute")) {
        (*lo).methodCaps = (*lo).methodCaps | VEX_CAP_GPU;
        if (VexStr_equalsC(methName, "isOpen") && total >= 1u) {
            u16 z = VexComp_allocReg(lo, VexComp_internType(lo, VexStr_fromC("u64")), false);
            VexCompInstr cz;
            memset(&cz, 0, sizeof(cz));
            cz.op = (u8) VEX_OP_CONST_I64;
            cz.dst = z;
            cz.imm = 0;
            VexComp_emit(lo, cz);
            u16 res = VexComp_allocReg(lo, boolTy, false);
            VexCompInstr cmp;
            memset(&cmp, 0, sizeof(cmp));
            cmp.op = (u8) VEX_OP_CMP_NEQ;
            cmp.dst = res;
            cmp.a = totalRegs[0];
            cmp.b = z;
            VexComp_emit(lo, cmp);
            *outReg = res;
            return true;
        }
        if (VexStr_equalsC(methName, "dispatch1D") && total >= 5u) {
            *outReg = VexComp_emitCapCall(lo, (u16) VEX_CAP_OP_GPU_DISPATCH_1D, (u16) VEX_CAP_BIT_GPU,
                                          totalRegs, 5u, boolTy);
            return true;
        }
        if (VexStr_equalsC(methName, "close") && total >= 1u) {
            *outReg = VexComp_emitCapCall(lo, (u16) VEX_CAP_OP_GPU_PIPELINE_DESTROY, (u16) VEX_CAP_BIT_GPU,
                                          totalRegs, 1u, voidTy);
            return true;
        }
    }

    return false;
}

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
                    u16 r = VexComp_allocRegEx(lo, rty, rty, 0u, true);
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
                u16 rty = VexComp_internType(lo, (*(*lo).file).modVars[mvIdx].typeName);
                u16 r = VexComp_allocReg(lo, rty, (*(*lo).file).modVars[mvIdx].isSlice);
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
                    u16 rty = VexComp_internType(lo, (*(*lo).file).modVars[mvIdx].typeName);
                    u16 r = VexComp_allocReg(lo, rty, (*(*lo).file).modVars[mvIdx].isSlice);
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
            if (VexStr_equalsC(fieldName, "len") &&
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
            if (isScalarBitObj && idxHint == 0xFFFFu) {
                u32 baseBits = VexComp_scalarBitLaneBits(elemName);
                u16 lastReg = VexComp_allocReg(lo, i64Ty, false);
                VexCompInstr lc;
                memset(&lc, 0, sizeof(lc));
                lc.op = (u8) VEX_OP_CONST_I64;
                lc.dst = lastReg;
                lc.imm = (i64) (baseBits - 1u);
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
                return VexComp_emitScalarBitLaneFromRegs(lo, objReg, (*e).as.index.index, idxReg,
                                                         VexStr_fromC("bit1"));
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
            u16 r = VexComp_allocReg(lo, rty, false);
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
            u16 opReg = VexComp_lowerExpr(lo, (*e).as.cast.operand, 0xFFFFu);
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
                    u16 shIdx = 0u;
                    if (refCls && refMeth) {
                        shIdx = VexComp_appendShader(lo, refCls, refMeth, VEX_GPU_STAGE_COMPUTE);
                    }
                    u16 gpuCompTy = VexComp_internType(lo, VexStr_fromC("GraphicsCompute"));
                    u16 r = VexComp_allocReg(lo, gpuCompTy, false);
                    VexCompInstr gi;
                    memset(&gi, 0, sizeof(gi));
                    gi.op = (u8) VEX_OP_GPU_FROM_DISCRETE;
                    gi.dst = r;
                    gi.a = devReg;
                    gi.b = shIdx;
                    VexComp_emit(lo, gi);
                    return r;
                }
                if (VexStr_equalsC(objName, "VertexCompute") && VexStr_equalsC(methName, "fromDiscrete") &&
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
                    ci.b = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("fromCompiled"), 0u, 0u, 0u);
                    ci.c = 0u;
                    ci.d = 4u;
                    VexComp_emit(lo, ci);
                    return r;
                }
                if (VexStr_equalsC(objName, "FragmentCompute") && VexStr_equalsC(methName, "fromDiscrete") &&
                    (*e).as.call.argCount == 2u && (*e).as.call.args[1] &&
                    (*(*e).as.call.args[1]).kind == VEX_EXPR_FN_REF) {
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
                    u16 argRegs[5];
                    argRegs[0] = imgReg;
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
                    u16 fcTy = VexComp_internType(lo, VexStr_fromC("FragmentCompute"));
                    u16 r = VexComp_allocReg(lo, fcTy, false);
                    VexCompInstr ci;
                    memset(&ci, 0, sizeof(ci));
                    ci.op = (u8) VEX_OP_CALL_CLASS;
                    ci.dst = r;
                    ci.a = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("FragmentCompute"), 0u, 0u, 0u);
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
                if (VexComp_isGpuHandleType(objName)) {
                    u16 gpuRes = 0u;
                    if (VexComp_tryLowerGpuMethod(lo, objName, methName, false, 0u,
                                                  (*e).as.call.args, (*e).as.call.argCount, &gpuRes)) {
                        return gpuRes;
                    }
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
                        mc.op = (u8) VEX_OP_CALL_BUILTIN;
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

            if (cal && (*cal).kind == VEX_EXPR_IDENT && VexStr_equalsC((*cal).as.lit, "GraphicsDevice")) {
                (*lo).methodCaps = (*lo).methodCaps | VEX_CAP_GPU;
                u16 devTy = VexComp_internType(lo, VexStr_fromC("GraphicsDevice"));
                return VexComp_emitCapCall(lo, (u16) VEX_CAP_OP_GPU_DEVICE_CREATE, (u16) VEX_CAP_BIT_GPU,
                                           nullptr, 0u, devTy);
            }
            if (cal && (*cal).kind == VEX_EXPR_IDENT && VexStr_equalsC((*cal).as.lit, "GraphicsBuffer") &&
                (*e).as.call.argCount >= 2u) {
                (*lo).methodCaps = (*lo).methodCaps | VEX_CAP_GPU;
                u16 bArgs[2];
                bArgs[0] = VexComp_lowerExpr(lo, (*e).as.call.args[0], 0xFFFFu);
                bArgs[1] = VexComp_lowerExpr(lo, (*e).as.call.args[1], 0xFFFFu);
                u16 bufTy = VexComp_internType(lo, VexStr_fromC("GraphicsBuffer"));
                return VexComp_emitCapCall(lo, (u16) VEX_CAP_OP_GPU_BUFFER_ALLOC, (u16) VEX_CAP_BIT_GPU,
                                           bArgs, 2u, bufTy);
            }

            if (cal && (*cal).kind == VEX_EXPR_IDENT && VexStr_equalsC((*cal).as.lit, "Array") &&
                (*e).as.call.argCount >= 1u) {
                VexStr elemStr = VexStr_fromC("i64");
                if ((*e).as.call.genericArgCount > 0u) {
                    elemStr = (*e).as.call.genericArgs[0];
                } else if (hintTypeIdx != 0xFFFFu && hintTypeIdx < (*(*lo).unit).nameCount) {
                    elemStr = (*(*lo).unit).names[hintTypeIdx].text;
                }
                u16 elemTy = VexComp_internType(lo, elemStr);
                u16 countReg = VexComp_lowerExpr(lo, (*e).as.call.args[0], i64Ty);
                u16 elemSz = (u16) VexComp_typeByteSize((*lo).ov, elemStr);
                u16 r = VexComp_allocRegEx(lo, elemTy, elemTy, (u8) VEX_CREG_SLICE, true);
                VexCompInstr al;
                memset(&al, 0, sizeof(al));
                al.op = (u8) VEX_OP_ALLOC_SLICE;
                al.dst = r;
                al.a = elemTy;
                al.b = countReg;
                al.c = elemSz;
                VexComp_emit(lo, al);
                return r;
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
            if (cal && (*cal).kind == VEX_EXPR_IDENT && (*lo).ov) {
                readonly VexFile *ctorCls = vex_overseer_find_class((*lo).ov, (*cal).as.lit);
                if (ctorCls && (*ctorCls).hasStruct) {
                    u16 cTypeIdx = VexComp_internType(lo, (*ctorCls).className);
                    u32 objSize = 0u;
                    bytes szB = 0u;
                    bytes alB = 0u;
                    bytes padB = 0u;
                    if (Substrate_computeClassLayout((*lo).ov, ctorCls, (*lo).arena, nullptr, nullptr,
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

                    readonly VexMethod *ctorMeth = vex_overseer_find_method(ctorCls, VexStr_fromC("construct"));
                    u16 finalArgc = VexComp_lowerCallArgsWithVariadic(lo, ctorMeth, true, objReg,
                                                                      (*e).as.call.args, (*e).as.call.argCount);
                    u16 retVoid = VexComp_allocReg(lo, voidTy, false);
                    u16 ctorId = VexComp_internName(lo, (u8) VEX_CNAME_STR, VexStr_fromC("construct"), 0u, 0u, 0u);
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
                    if (VexComp_isGpuHandleType(clsName)) {
                        u16 gpuRes = 0u;
                        if (VexComp_tryLowerGpuMethod(lo, clsName, methName, true, selfReg,
                                                      (*e).as.call.args, (*e).as.call.argCount, &gpuRes)) {
                            return gpuRes;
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
                    readonly VexFile *ownerCls = tcls;
                    readonly VexMethod *tm = ownerCls ? vex_overseer_find_method(ownerCls, methName) : nullptr;
                    for (u32 hop = 0u; !tm && ownerCls && (*ownerCls).parentName.len > 0u && (*lo).ov && hop < 16u; hop++) {
                        ownerCls = vex_overseer_find_class((*lo).ov, (*ownerCls).parentName);
                        if (ownerCls) {
                            tm = vex_overseer_find_method(ownerCls, methName);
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
                    u16 mId = VexComp_internName(lo, (u8) VEX_CNAME_STR, methName, 0u, 0u, 0u);
                    u16 r = VexComp_allocReg(lo, rty, rSlice);
                    if (tcls == (*lo).file) {
                        VexCompInstr ins;
                        memset(&ins, 0, sizeof(ins));
                        ins.op = (u8) VEX_OP_CALL_LOCAL;
                        ins.dst = r;
                        ins.a = mId;
                        ins.b = 0u;
                        ins.c = finalArgc;
                        VexComp_emit(lo, ins);
                    } else {
                        VexStr pref = (tcls && (*tcls).vexcSymbolPrefix.len > 0u)
                                          ? (*tcls).vexcSymbolPrefix
                                          : (clsName.len > 0u ? clsName : (*(*lo).file).className);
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
                readonly VexMethod *lm = isExt ? nullptr : vex_overseer_find_method((*lo).file, fnName);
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
                    u16 argRegs[16];
                    bytes argc = (*e).as.call.argCount < 16u ? (*e).as.call.argCount : 16u;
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
                u16 fnId = VexComp_internName(lo, isExt ? (u8) VEX_CNAME_EXTERN_FN : (u8) VEX_CNAME_STR,
                                              fnName, 0u, 0u, 0u);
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
                        u16 rTy = VexComp_internType(lo, VexStr_fromC("range"));
                        u16 tagR = VexComp_allocReg(lo, i64Ty, false);
                        VexCompInstr tc;
                        memset(&tc, 0, sizeof(tc));
                        tc.op = (u8) VEX_OP_CONST_I64;
                        tc.dst = tagR;
                        tc.imm = (i64) ctorTag;
                        VexComp_emit(lo, tc);
                        u16 payU64 = 0u;
                        if ((*ctorPv).hasPayload && (*e).as.call.argCount >= 1u) {
                            u16 pHint = VexComp_internType(lo, (*ctorPv).payloadType);
                            u16 argR = VexComp_lowerExpr(lo, (*e).as.call.args[0], pHint);
                            if (VexStr_equalsC((*ctorPv).payloadType, "f64") || VexStr_equalsC((*ctorPv).payloadType, "double") ||
                                VexStr_equalsC((*ctorPv).payloadType, "f32") || VexStr_equalsC((*ctorPv).payloadType, "float")) {
                                payU64 = VexComp_allocReg(lo, VexComp_internType(lo, VexStr_fromC("u64")), false);
                                VexCompInstr bc;
                                memset(&bc, 0, sizeof(bc));
                                bc.op = (u8) VEX_OP_BITCAST;
                                bc.dst = payU64;
                                bc.a = argR;
                                VexComp_emit(lo, bc);
                            } else {
                                payU64 = argR;
                            }
                        } else {
                            payU64 = VexComp_allocReg(lo, i64Ty, false);
                            VexCompInstr zc;
                            memset(&zc, 0, sizeof(zc));
                            zc.op = (u8) VEX_OP_CONST_I64;
                            zc.dst = payU64;
                            zc.imm = 0;
                            VexComp_emit(lo, zc);
                        }
                        u16 pr = VexComp_allocReg(lo, rTy, false);
                        VexCompInstr rm;
                        memset(&rm, 0, sizeof(rm));
                        rm.op = (u8) VEX_OP_RANGE_MAKE;
                        rm.dst = pr;
                        rm.a = tagR;
                        rm.b = payU64;
                        VexComp_emit(lo, rm);
                        return pr;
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
                readonly VexMethod *tm = nullptr;
                if (!isBuiltin && (*lo).ov) {
                    readonly VexFile *tcls = vex_overseer_find_class((*lo).ov, objName);
                    if (tcls) {
                        readonly VexFile *ownerCls = tcls;
                        tm = vex_overseer_find_method(ownerCls, methName);
                        for (u32 hop = 0u; !tm && ownerCls && (*ownerCls).parentName.len > 0u && hop < 16u; hop++) {
                            ownerCls = vex_overseer_find_class((*lo).ov, (*ownerCls).parentName);
                            if (ownerCls) {
                                tm = vex_overseer_find_method(ownerCls, methName);
                            }
                        }
                        if (ownerCls) {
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
                    } else if (VexStr_equalsC(methName, "hash") || VexStr_equalsC(methName, "id")) {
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
                        VexStr_equalsC(methName, "isInstance")) {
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
                    }
                } else if (hintTypeIdx != 0xFFFFu) {
                    rty = hintTypeIdx;
                }
                u16 finalArgc = VexComp_lowerCallArgsWithVariadic(lo, isBuiltin ? nullptr : tm, false, 0u,
                                                                  (*e).as.call.args, (*e).as.call.argCount);
                u16 objId = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, targetPrefix, 0u, 0u, 0u);
                u16 mId = VexComp_internName(lo, (u8) VEX_CNAME_STR, methName, 0u, 0u, 0u);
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
            u16 r = VexComp_allocReg(lo, i32Ty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_I64;
            ins.dst = r;
            ins.imm = 0;
            VexComp_emit(lo, ins);
            return r;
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
            return VexComp_exprMentionsIdent((*s).as.decon.target, name);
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

static fn VexComp_emitSingleAutoDrop(VexCompLowerer *lo, VexCompLocal *loc)
{
    if (!loc || !(*loc).autoDrop) {
        return;
    }
    u16 tr = (*loc).reg;
    if (VexComp_isGpuHandleType(VexComp_regTypeName(lo, tr))) {
        (*loc).autoDrop = false;
        return;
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
    } else if (((*lo).regTypes[tr].regFlags & VEX_CREG_PAGED) != 0u) {
        dkind = (u16) VEX_DECON_PAGED;
    }
    VexCompInstr dc;
    memset(&dc, 0, sizeof(dc));
    dc.op = (u8) VEX_OP_DECONSTRUCT;
    dc.a = tr;
    dc.b = dkind;
    VexComp_emit(lo, dc);
    (*loc).autoDrop = false;
}

static fn VexComp_emitAutoDropsDownTo(VexCompLowerer *lo, bytes targetDepth)
{
    for (bytes i = (*lo).localCount; i > targetDepth; i--) {
        VexComp_emitSingleAutoDrop(lo, &(*lo).locals[i - 1u]);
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
                    csz.imm = (i64) VexComp_typeByteSize((*lo).ov, elemStr);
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
                    VexStr_equalsC((*(*(*s).as.varDecl.init).as.call.callee).as.lit, "Array") &&
                    (*(*s).as.varDecl.init).as.call.argCount >= 1u) {
                    VexStr elemStr = (*s).as.varDecl.isSlice
                                         ? tname
                                         : ((*s).as.varDecl.genericArgCount > 0u
                                                ? (*s).as.varDecl.genericArgs[0]
                                                : VexStr_fromC("i64"));
                    u16 elemTy = VexComp_internType(lo, elemStr);
                    u16 countReg = VexComp_lowerExpr(lo, (*(*s).as.varDecl.init).as.call.args[0], i64Ty);
                    u16 vreg = VexComp_allocRegEx(lo, elemTy, elemTy, 0u, true);
                    VexCompInstr asl;
                    memset(&asl, 0, sizeof(asl));
                    asl.op = (u8) VEX_OP_ALLOC_SLICE;
                    asl.dst = vreg;
                    asl.a = elemTy;
                    asl.b = countReg;
                    asl.c = (u16) VexComp_typeByteSize((*lo).ov, elemStr);
                    VexComp_emit(lo, asl);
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
                    } else {
                        u16 mvIdx = 0u;
                        if (VexComp_findModVarIdx((*lo).file, (*tgt).as.lit, &mvIdx)) {
                            u16 rhs = VexComp_lowerExpr(lo, (*s).as.assign.value, 0xFFFFu);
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
                    u16 objReg = VexComp_lowerExpr(lo, (*tgt).as.index.object, 0xFFFFu);
                    u16 idxReg = VexComp_lowerExpr(lo, (*tgt).as.index.index, i64Ty);
                    u16 elemHint = (*lo).regTypes[objReg].elemTypeIdx;
                    if (elemHint == 0u) {
                        elemHint = (*lo).regTypes[objReg].typeIdx;
                    }
                    u16 valReg = VexComp_lowerExpr(lo, (*s).as.assign.value, elemHint);
                    VexStr elemName = VexComp_regTypeName(lo, objReg);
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
                    u16 vr = VexComp_lowerExpr(lo, (*s).as.ret.value, retTypeIdx);
                    if (retTypeIdx < (*(*lo).unit).nameCount) {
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
                    VexComp_emitAutoDropsDownTo(lo, 0u);
                    VexCompInstr ret;
                    memset(&ret, 0, sizeof(ret));
                    ret.op = (u8) VEX_OP_RET;
                    ret.a = vr;
                    VexComp_emit(lo, ret);
                } else {
                    VexComp_emitAutoDropsDownTo(lo, 0u);
                    VexCompInstr ret;
                    memset(&ret, 0, sizeof(ret));
                    ret.op = (u8) VEX_OP_RET_VOID;
                    VexComp_emit(lo, ret);
                }
                break;
            }
            case VEX_STMT_IF: {
                u16 condReg = VexComp_lowerExpr(lo, (*s).as.ifStmt.cond, 0xFFFFu);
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
                VexComp_lowerStmts(lo, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, retTypeIdx);
                (*lo).localCount = savedLocs;

                if ((*s).as.ifStmt.elseCount > 0u) {
                    VexCompInstr jmp;
                    memset(&jmp, 0, sizeof(jmp));
                    jmp.op = (u8) VEX_OP_JMP;
                    jmp.dst = endLbl;
                    VexComp_emit(lo, jmp);

                    VexComp_emitLabel(lo, elseLbl);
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
                bool isScalarRange = itExpr && (*itExpr).kind == VEX_EXPR_SLICE &&
                                     (*itExpr).as.slice.object &&
                                     (*(*itExpr).as.slice.object).kind == VEX_EXPR_IDENT &&
                                     vex_prim_is_int((*(*itExpr).as.slice.object).as.lit) &&
                                     !VexComp_findLocal(lo, (*(*itExpr).as.slice.object).as.lit);
                bool isBareRange = !isScalarRange && itExpr &&
                                   (*itExpr).kind == VEX_EXPR_VIEW_LIT &&
                                   ((*itExpr).as.viewLit.itemCount == 2u || (*itExpr).as.viewLit.itemCount == 3u) &&
                                   !(*s).as.forIn.isSlice &&
                                   ((*s).as.forIn.typeName.len == 0u || vex_prim_is_int((*s).as.forIn.typeName));
                bool isRangeVar = false;
                u16 iterPreReg = 0xFFFFu;
                if (!isScalarRange && !isBareRange) {
                    iterPreReg = VexComp_lowerExpr(lo, (*s).as.forIn.iterable, 0xFFFFu);
                    if (iterPreReg < (*lo).regCount && !(*lo).regTypes[iterPreReg].isSlice &&
                        VexStr_equalsC(VexComp_regTypeName(lo, iterPreReg), "range")) {
                        isRangeVar = true;
                    }
                }
                if (isScalarRange || isBareRange || isRangeVar) {
                    VexStr rangeTy = isScalarRange
                                         ? (*(*itExpr).as.slice.object).as.lit
                                         : (isBareRange
                                                ? ((*s).as.forIn.typeName.len > 0u ? (*s).as.forIn.typeName : VexStr_fromC("i32"))
                                                : ((*s).as.forIn.typeName.len > 0u ? (*s).as.forIn.typeName : VexStr_fromC("i64")));
                    VexStr varTy = (*s).as.forIn.typeName.len > 0u ? (*s).as.forIn.typeName : rangeTy;
                    u16 curReg = VexComp_allocReg(lo, i64Ty, false);
                    u16 endReg = VexComp_allocReg(lo, i64Ty, false);
                    u16 stepReg = VexComp_allocReg(lo, i64Ty, false);
                    if (isRangeVar) {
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
                        }
                    }
                    u16 zeroReg = VexComp_allocReg(lo, i64Ty, false);
                    VexCompInstr cz;
                    memset(&cz, 0, sizeof(cz));
                    cz.op = (u8) VEX_OP_CONST_I64;
                    cz.dst = zeroReg;
                    cz.imm = 0;
                    VexComp_emit(lo, cz);
                    u16 vty = VexComp_internType(lo, varTy);
                    u16 vreg = VexComp_allocReg(lo, vty, false);
                    VexComp_pushLocal(lo, (*s).as.forIn.varName, vreg, vty, false);

                    u16 topLbl = (*lo).nextLabel;
                    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                    u16 negLbl = (*lo).nextLabel;
                    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                    u16 bodyLbl = (*lo).nextLabel;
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
                readonly VexParamDecl *swParamDecl = nullptr;
                VexCompLocal *swParamLoc = nullptr;
                if ((*lo).ov && (*s).as.switchStmt.expr && (*(*s).as.switchStmt.expr).kind == VEX_EXPR_IDENT) {
                    for (bytes li = (*lo).localCount; li > 0u; li--) {
                        if (VexStr_equals((*lo).locals[li - 1u].name, (*(*s).as.switchStmt.expr).as.lit)) {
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
                if (swParamDecl || hasTypeCase) {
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
                u16 defaultLbl = endLbl;
                for (bytes c = 0u; c < cc; c++) {
                    caseLbls[c] = (*lo).nextLabel;
                    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                    if ((*s).as.switchStmt.cases[c].isDefault) {
                        defaultLbl = caseLbls[c];
                    }
                }
                for (bytes c = 0u; c < cc; c++) {
                    readonly VexSwitchCase *sc = &(*s).as.switchStmt.cases[c];
                    if ((*sc).isDefault) {
                        continue;
                    }
                    if ((*sc).isTypeCase) {
                        u16 vr = VexComp_allocReg(lo, i64Ty, false);
                        VexCompInstr tc;
                        memset(&tc, 0, sizeof(tc));
                        tc.op = (u8) VEX_OP_CONST_I64;
                        tc.dst = vr;
                        tc.imm = (i64) VexComp_coexistTypeTag((*sc).caseTypeName);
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
                    if ((*sc).isTypeCase && (*sc).caseVarName.len > 0u) {
                        u16 bindTy = VexComp_internType(lo, (*sc).caseTypeName);
                        u16 bindReg = VexComp_allocReg(lo, bindTy, (*sc).caseIsSlice);
                        VexCompInstr mv;
                        memset(&mv, 0, sizeof(mv));
                        mv.op = (u8) VEX_OP_MOV;
                        mv.dst = bindReg;
                        mv.a = swReg;
                        VexComp_emit(lo, mv);
                        VexComp_pushLocal(lo, (*sc).caseVarName, bindReg, bindTy, (*sc).caseIsSlice);
                    }
                    if (swParamLoc && !(*sc).isDefault &&
                        (*sc).valueCount == 1u &&
                        (*sc).values[0] &&
                        (*(*sc).values[0]).kind == VEX_EXPR_MEMBER) {
                        prevPV = (*swParamLoc).paramVariant;
                        (*swParamLoc).paramVariant = (*(*sc).values[0]).as.member.field;
                        narrowed = true;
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
                (*lo).breakLabel = prevBrk;
                (*lo).breakLocalDepth = prevBrkDepth;
                break;
            }
            case VEX_STMT_DECONSTRUCT: {
                u16 tr = 0u;
                bool resolvedDirect = false;
                if ((*s).as.decon.target && (*(*s).as.decon.target).kind == VEX_EXPR_IDENT) {
                    readonly VexCompLocal *loc = VexComp_findLocal(lo, (*(*s).as.decon.target).as.lit);
                    if (loc) {
                        tr = (*loc).reg;
                        resolvedDirect = true;
                    }
                }
                if (!resolvedDirect) {
                    tr = VexComp_lowerExpr(lo, (*s).as.decon.target, 0xFFFFu);
                }
                if (VexComp_isGpuHandleType(VexComp_regTypeName(lo, tr))) {
                    break;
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
                VexCompInstr dc;
                memset(&dc, 0, sizeof(dc));
                dc.op = (u8) VEX_OP_DECONSTRUCT;
                dc.a = tr;
                dc.b = dkind;
                VexComp_emit(lo, dc);
                break;
            }
            case VEX_STMT_BREAK: {
                VexComp_emitAutoDropsDownTo(lo, (*lo).breakLocalDepth);
                VexCompInstr jmp;
                memset(&jmp, 0, sizeof(jmp));
                jmp.op = (u8) VEX_OP_JMP;
                jmp.dst = (*lo).breakLabel;
                VexComp_emit(lo, jmp);
                break;
            }
            case VEX_STMT_CONTINUE: {
                VexComp_emitAutoDropsDownTo(lo, (*lo).continueLocalDepth);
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
                VexComp_emitSingleAutoDrop(lo, loc);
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
        VexComp_emitAutoDropsDownTo(lo, savedEntryLocs);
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

    if ((*f).hasStruct) { (*out).flags |= VEX_CUNIT_HAS_STRUCT; }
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
    if (Substrate_computeClassLayout(ov, f, arena, &flayouts, &flCount,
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
            if (flayouts && i < flCount) {
                (*out).fields[i].offsetBytes = (u32) flayouts[i].offsetBytes;
                (*out).fields[i].sizeBytes = (u32) flayouts[i].sizeBytes;
                (*out).fields[i].alignBytes = (u16) flayouts[i].alignBytes;
                (*out).fields[i].arrayLen = flayouts[i].arrayLen;
            } else {
                (*out).fields[i].sizeBytes = VexComp_typeByteSize(ov, (*f).fields[i].typeName);
            }
        }
    }

    if ((*f).modVarCount > 0u) {
        (*out).modVars = (VexCompModVar *) VexCompilerArena_alloc(arena, (*f).modVarCount * sizeof(VexCompModVar));
        (*out).modVarCount = (u32) (*f).modVarCount;
        for (bytes i = 0u; i < (*f).modVarCount; i++) {
            readonly VexModuleVar *mv = &(*f).modVars[i];
            u16 mflags = 0u;
            if ((*mv).isSlice) { mflags = (u16) (mflags | VEX_CFLD_SLICE); }
            if ((*mv).isFinal) { mflags = (u16) (mflags | VEX_CFLD_FINAL); }
            if ((*mv).isAtomic) { mflags = (u16) (mflags | VEX_CFLD_ATOMIC); }
            (*out).modVars[i].nameIdx = VexComp_internName(&lo, (u8) VEX_CNAME_STR, (*mv).name, 0u, 0u, 0u);
            (*out).modVars[i].typeIdx = VexComp_internType(&lo, (*mv).typeName);
            (*out).modVars[i].flags = mflags;
            (*out).modVars[i].initImm = VexComp_evalConstInit((*mv).init);
        }
    }

    for (bytes m = 0u; m < (*f).methodCount; m++) {
        if ((*f).methods[m].isExtern || (*f).methods[m].isIntrinsic || (*f).methods[m].isAbstract) {
            continue;
        }
        for (bytes s = 0u; s < (*f).methods[m].bodyCount; s++) {
            VexComp_collectLambdasStmt(&lo, (*f).methods[m].body[s], (u32) (*f).methodCount);
        }
    }

    u32 totalMethods = (u32) (*f).methodCount + lo.synthCount;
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
            if (!(*meth).isExtern && (*meth).paramCount >= 1u) {
                readonly VexParamDecl *mpd = nullptr;
                readonly VexParamVariant *mpv = nullptr;
                if (VexComp_resolveParamField(ov, f, &(*meth).params[0], &mpd, &mpv) && mpv) {
                    packedMethName = VexComp_mangleVariantMethod(arena, (*meth).name, (*mpv).name);
                }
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
                    bool pIsSlice = isFnP ? false : ((*meth).params[p].isSlice || isVar);
                    if (!isFnP && !(*meth).params[p].isSelf) {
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
            if (!(*meth).isExtern && !(*meth).isIntrinsic && !(*meth).isAbstract) {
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
                            if ((*meth).params[astIdx].isFnParam) {
                                lo.locals[lo.localCount - 1u].isFnVar = true;
                                lo.locals[lo.localCount - 1u].fnRetTypeIdx =
                                    (*meth).params[astIdx].fnReturnType.len > 0u
                                        ? VexComp_internType(&lo, (*meth).params[astIdx].fnReturnType)
                                        : VexComp_internType(&lo, VexStr_fromC("void"));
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
                VexComp_lowerStmts(&lo, (*meth).body, (*meth).bodyCount, retTyIdx);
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
