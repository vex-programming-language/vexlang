#include "check/check.h"
#include <ctype.h>
#include <math.h>
#include <stdarg.h>

#include <ctype.h>
#include <math.h>
#include <stdarg.h>

bool g_vexCheckStrict = false;
bool g_vexCheckHadWarning = false;

fn vex_check_set_strict(bool strict)
{
    g_vexCheckStrict = strict;
}

fn VexCheck_onWarn(void)
{
    g_vexCheckHadWarning = true;
}

bool VexCheck_isReservedPrimitive(VexStr name)
{
    return vex_prim_is_reserved(name);
}

bool VexCheck_isReservedIdent(VexStr name)
{
    return vex_prim_is_reserved(name) ||
           VexStr_equalsC(name, "true") ||
           VexStr_equalsC(name, "false") ||
           VexStr_equalsC(name, "null") ||
           VexStr_equalsC(name, "deconstruct");
}

bool VexCheck_isIntType(VexStr ty)
{
    return vex_prim_is_int(ty);
}

bool VexCheck_isFloatType(VexStr ty)
{
    return vex_prim_is_float(ty);
}

VexLocalVar *VexScope_find(VexScope *sc, VexStr name)
{
    for (bytes i = (*sc).count; i > 0u; i--) {
        if (VexStr_equals((*sc).vars[i - 1u].name, name)) {
            return &(*sc).vars[i - 1u];
        }
    }
    return nullptr;
}

u32 VexScope_nextGroup(VexScope *sc)
{
    (*sc).nextGroupId = (*sc).nextGroupId + 1u;
    if ((*sc).nextGroupId == 0u) {
        (*sc).nextGroupId = 1u;
    }
    return (*sc).nextGroupId;
}

VexLocalVar *VexScope_findInCurrentScope(VexScope *sc, VexStr name)
{
    for (bytes i = (*sc).count; i > 0u; i--) {
        if ((*sc).vars[i - 1u].scopeDepth < (*sc).scopeDepth) {
            break;
        }
        if (VexStr_equals((*sc).vars[i - 1u].name, name)) {
            return &(*sc).vars[i - 1u];
        }
    }
    return nullptr;
}

fn VexScope_add(VexScope *sc, VexStr name, VexStr typeName, bool isSlice,
                       bool isFinal, bool isAtomic, bool isNotNull, bool isNullKnown,
                       u32 groupId, u32 line)
{
    if ((*sc).count == (*sc).cap) {
        bytes next = (*sc).cap > 0u ? (*sc).cap * 2u : 16u;
        (*sc).vars = (VexLocalVar*) VexCompilerArena_grow(
            (*sc).arena,
            (*sc).vars,
            (*sc).cap * sizeof(VexLocalVar),
            next * sizeof(VexLocalVar));
        (*sc).cap = next;
    }

    VexLocalVar entry;
    memset(&entry, 0, sizeof(VexLocalVar));
    entry.name = name;
    entry.typeName = typeName;
    entry.isSlice = isSlice;
    entry.state = VEX_LIVE_ALIVE;
    entry.isFinal = isFinal;
    entry.isAtomic = isAtomic;
    entry.isNullKnown = isNullKnown;
    entry.isNotNull = isNotNull;
    entry.liveGroupId = groupId > 0u ? groupId : VexScope_nextGroup(sc);
    entry.scopeDepth = (*sc).scopeDepth;
    entry.declLine = line;
    entry.deconLine = 0u;
    (*sc).vars[(*sc).count] = entry;
    (*sc).count = (*sc).count + 1u;
}

fn VexScope_markGroupDeconstructed(VexScope *sc, u32 groupId, u32 line)
{
    for (bytes i = 0u; i < (*sc).count; i++) {
        if ((*sc).vars[i].liveGroupId == groupId) {
            (*sc).vars[i].state = VEX_LIVE_DECONSTRUCTED;
            (*sc).vars[i].deconLine = line;
        }
    }
}

u32 VexScope_findSelfFieldDecon(readonly VexScope *sc, VexStr field)
{
    for (bytes i = 0u; i < (*sc).deconSelfCount; i++) {
        if (VexStr_equals((*sc).deconSelfFields[i], field)) {
            return (*sc).deconSelfLines[i];
        }
    }
    return 0u;
}

fn VexScope_markSelfFieldDecon(VexScope *sc, VexStr field, u32 line)
{
    for (bytes i = 0u; i < (*sc).deconSelfCount; i++) {
        if (VexStr_equals((*sc).deconSelfFields[i], field)) {
            (*sc).deconSelfLines[i] = line;
            return;
        }
    }
    bytes n = (*sc).deconSelfCount;
    (*sc).deconSelfFields = (VexStr*) VexCompilerArena_grow(
        (*sc).arena, (*sc).deconSelfFields,
        n * sizeof(VexStr), (n + 1u) * sizeof(VexStr));
    (*sc).deconSelfLines = (u32*) VexCompilerArena_grow(
        (*sc).arena, (*sc).deconSelfLines,
        n * sizeof(u32), (n + 1u) * sizeof(u32));
    (*sc).deconSelfFields[n] = field;
    (*sc).deconSelfLines[n] = line;
    (*sc).deconSelfCount = n + 1u;
}

fn VexScope_clearSelfFieldDecon(VexScope *sc, VexStr field)
{
    for (bytes i = 0u; i < (*sc).deconSelfCount; i++) {
        if (VexStr_equals((*sc).deconSelfFields[i], field)) {
            (*sc).deconSelfFields[i] = (*sc).deconSelfFields[(*sc).deconSelfCount - 1u];
            (*sc).deconSelfLines[i] = (*sc).deconSelfLines[(*sc).deconSelfCount - 1u];
            (*sc).deconSelfCount = (*sc).deconSelfCount - 1u;
            return;
        }
    }
}

readonly VexFile *VexCheck_findClass(readonly VexFile *files, bytes count, VexStr name)
{
    for (bytes i = 0u; i < count; i++) {
        if (VexStr_equals(files[i].className, name) ||
            (files[i].primitiveAlias.len > 0u &&
             VexStr_equals(files[i].primitiveAlias, name)) ||
            (files[i].isFromVexc && files[i].vexcAlias.len > 0u &&
             VexStr_equals(files[i].vexcAlias, name))) {
            return &files[i];
        }
    }
    return nullptr;
}

readonly VexEnumDecl *VexCheck_findEnum(readonly VexFile *files, bytes count, VexStr name)
{
    for (bytes i = 0u; i < count; i++) {
        for (bytes e = 0u; e < files[i].enumCount; e++) {
            if (VexStr_equals(files[i].enums[e].name, name)) {
                return &files[i].enums[e];
            }
        }
    }
    return nullptr;
}

readonly VexMethod *VexCheck_findMethod(readonly VexFile *cls, VexStr name)
{
    return vex_overseer_find_method(cls, name);
}

bool VexCheck_isVecType(VexStr name)
{
    char kind = 0;
    if (vex_prim_decode_math_type(name, VexStr_fromParts(nullptr, 0u), &kind, nullptr, nullptr) && kind == 'v') {
        return true;
    }
    return vex_prim_is_vec(name);
}

static bool VexCheck_isBuiltinTypeName(readonly VexFile *files, bytes fileCount, VexStr name)
{
    if (name.len == 0u) {
        return false;
    }
    if (Primitive_find(name) != nullptr || vex_prim_is_varutf(name, nullptr, nullptr)) {
        return true;
    }
    readonly VexFile *primCls = VexCheck_findClass(files, fileCount, VexStr_fromC("Primitive"));
    if (!primCls) {
        return false;
    }
    for (bytes i = 0u; i < (*primCls).primitiveDeclCount; i++) {
        if (VexStr_equals((*primCls).primitiveDecls[i], name)) {
            return true;
        }
    }
    return false;
}



static bool VexCheck_isScalarType(readonly VexScope *sc, VexStr typeName, bool isSlice)
{
    if (isSlice || typeName.len == 0u) {
        return false;
    }
    if (typeName.len >= 2u && typeName.data[typeName.len - 2u] == '[' && typeName.data[typeName.len - 1u] == ']') {
        return false;
    }
    if (VexStr_equalsC(typeName, "any") || VexStr_equalsC(typeName, "string") ||
        VexStr_equalsC(typeName, "void") || VexStr_equalsC(typeName, "fn")) {
        return false;
    }
    if (VexCheck_isBuiltinTypeName((*sc).files, (*sc).fileCount, typeName)) {
        return true;
    }
    if (VexCheck_findEnum((*sc).files, (*sc).fileCount, typeName) != nullptr) {
        return true;
    }
    if ((*sc).currentFile) {
        for (bytes g = 0u; g < (*(*sc).currentFile).genericParamCount; g++) {
            if (VexStr_equals((*(*sc).currentFile).genericParams[g], typeName)) {
                return (*(*sc).currentFile).genericParamBounds != nullptr &&
                       (*(*sc).currentFile).genericParamBounds[g] == VEX_GBOUND_SCALAR;
            }
        }
    }
    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, typeName);
    if (cls && (*cls).isScalar) {
        return true;
    }
    return false;
}

static bool VexCheck_isPrimitiveType(readonly VexScope *sc, VexStr typeName, bool isSlice)
{
    if (isSlice || typeName.len == 0u) {
        return false;
    }
    if (typeName.len >= 2u && typeName.data[typeName.len - 2u] == '[' && typeName.data[typeName.len - 1u] == ']') {
        return false;
    }
    if (VexStr_equalsC(typeName, "any") || VexStr_equalsC(typeName, "void") || VexStr_equalsC(typeName, "fn")) {
        return false;
    }
    if (VexStr_equalsC(typeName, "string") || VexCheck_isBuiltinTypeName((*sc).files, (*sc).fileCount, typeName)) {
        return true;
    }
    if (VexCheck_findEnum((*sc).files, (*sc).fileCount, typeName) != nullptr) {
        return true;
    }
    if ((*sc).currentFile) {
        for (bytes g = 0u; g < (*(*sc).currentFile).genericParamCount; g++) {
            if (VexStr_equals((*(*sc).currentFile).genericParams[g], typeName)) {
                return (*(*sc).currentFile).genericParamBounds != nullptr &&
                       ((*(*sc).currentFile).genericParamBounds[g] == VEX_GBOUND_SCALAR ||
                        (*(*sc).currentFile).genericParamBounds[g] == VEX_GBOUND_PRIMITIVE);
            }
        }
    }
    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, typeName);
    if (cls && (*cls).isScalar) {
        return true;
    }
    return false;
}

bool VexCheck_isHandleType(readonly VexScope *sc, VexStr typeName, bool isSlice)
{
    if (isSlice || typeName.len == 0u) {
        return false;
    }
    if (typeName.len >= 2u && typeName.data[typeName.len - 2u] == '[' && typeName.data[typeName.len - 1u] == ']') {
        return false;
    }
    if (VexStr_equalsC(typeName, "null")) {
        return true;
    }
    if (VexStr_equalsC(typeName, "array") || VexStr_equalsC(typeName, "Array") ||
        VexStr_equalsC(typeName, "any") || VexStr_equalsC(typeName, "string") ||
        VexCheck_isBuiltinTypeName((*sc).files, (*sc).fileCount, typeName)) {
        return false;
    }
    if (VexCheck_findEnum((*sc).files, (*sc).fileCount, typeName) != nullptr) {
        return false;
    }
    if ((*sc).currentFile) {
        for (bytes g = 0u; g < (*(*sc).currentFile).genericParamCount; g++) {
            if (VexStr_equals((*(*sc).currentFile).genericParams[g], typeName)) {
                return (*(*sc).currentFile).genericParamBounds != nullptr &&
                       (*(*sc).currentFile).genericParamBounds[g] == VEX_GBOUND_HANDLE;
            }
        }
    }
    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, typeName);
    if (cls) {
        return !(*cls).isPrimitive && !(*cls).isScalar;
    }
    return false;
}

bool VexCheck_isBuiltinIntrinsicMethod(VexStr clsName, VexStr methName)
{
    if (VexStr_equalsC(clsName, "Console")) {
        return VexStr_equalsC(methName, "print") || VexStr_equalsC(methName, "printf") ||
               VexStr_equalsC(methName, "write") || VexStr_equalsC(methName, "cprint") ||
               VexStr_equalsC(methName, "cwrite") || VexStr_equalsC(methName, "error") ||
               VexStr_equalsC(methName, "warn") || VexStr_equalsC(methName, "throw") ||
               VexStr_equalsC(methName, "flush") || VexStr_equalsC(methName, "readLine");
    }
    if (VexStr_equalsC(clsName, "Object")) {
        return VexStr_equalsC(methName, "size") || VexStr_equalsC(methName, "align") ||
               VexStr_equalsC(methName, "typeName") || VexStr_equalsC(methName, "address") ||
               VexStr_equalsC(methName, "anyNull") || VexStr_equalsC(methName, "allNull") ||
               VexStr_equalsC(methName, "allLive");
    }
    if (VexStr_equalsC(clsName, "Function")) {
        return VexStr_equalsC(methName, "getName") || VexStr_equalsC(methName, "getFullName") ||
               VexStr_equalsC(methName, "isDiscrete") || VexStr_equalsC(methName, "isHotcode") ||
               VexStr_equalsC(methName, "isColdcode") ||
               VexStr_equalsC(methName, "isIntrinsic") || VexStr_equalsC(methName, "address") ||
               VexStr_equalsC(methName, "get");
    }
    if (VexStr_equalsC(clsName, "Relational")) {
        return VexStr_equalsC(methName, "define") || VexStr_equalsC(methName, "get") ||
               VexStr_equalsC(methName, "set") || VexStr_equalsC(methName, "has") ||
               VexStr_equalsC(methName, "fields");
    }
    if (VexStr_equalsC(clsName, "Compiler")) {
        return VexStr_equalsC(methName, "load") ||
               VexStr_equalsC(methName, "loadUntrusted") ||
               VexStr_equalsC(methName, "loadTrusted") ||
               VexStr_equalsC(methName, "loadSource") ||
               VexStr_equalsC(methName, "loadFile") ||
               VexStr_equalsC(methName, "lastError") ||
               VexStr_equalsC(methName, "unload");
    }
    if (VexStr_equalsC(clsName, "System")) {
        return VexStr_equalsC(methName, "exit") || VexStr_equalsC(methName, "args") ||
               VexStr_equalsC(methName, "env") || VexStr_equalsC(methName, "osName") ||
               VexStr_equalsC(methName, "arch") || VexStr_equalsC(methName, "timeMillis") ||
               VexStr_equalsC(methName, "timeNanos") || VexStr_equalsC(methName, "sleepMillis");
    }
    if (VexStr_equalsC(clsName, "Class")) {
        return VexStr_equalsC(methName, "of") || VexStr_equalsC(methName, "equals") ||
               VexStr_equalsC(methName, "name") || VexStr_equalsC(methName, "fullName") ||
               VexStr_equalsC(methName, "size") || VexStr_equalsC(methName, "isInstance") ||
               VexStr_equalsC(methName, "fields") || VexStr_equalsC(methName, "functions") ||
               VexStr_equalsC(methName, "interfaces") ||
               VexStr_equalsC(methName, "hasAnnotation") ||
               VexStr_equalsC(methName, "annotationCount") ||
               VexStr_equalsC(methName, "annotationName") ||
               VexStr_equalsC(methName, "annotationArg") ||
               VexStr_equalsC(methName, "fieldHasAnnotation") ||
               VexStr_equalsC(methName, "fieldAnnotationArg") ||
               VexStr_equalsC(methName, "methodHasAnnotation") ||
               VexStr_equalsC(methName, "methodAnnotationArg");
    }
    if (VexStr_equalsC(clsName, "Field")) {
        return VexStr_equalsC(methName, "name") || VexStr_equalsC(methName, "type") ||
               VexStr_equalsC(methName, "offset") || VexStr_equalsC(methName, "isFinal") ||
               VexStr_equalsC(methName, "get");
    }
    if (VexStr_equalsC(clsName, "Type")) {
        return VexStr_equalsC(methName, "of") || VexStr_equalsC(methName, "is") ||
               VexStr_equalsC(methName, "name") || VexStr_equalsC(methName, "size") ||
               VexStr_equalsC(methName, "isClass") || VexStr_equalsC(methName, "isPrimitive") ||
               VexStr_equalsC(methName, "asClass") || VexStr_equalsC(methName, "equals");
    }
    if (VexStr_equalsC(clsName, "Coexist")) {
        return VexStr_equalsC(methName, "is") || VexStr_equalsC(methName, "typeOf");
    }
    if (VexStr_equalsC(clsName, "Array")) {
        return VexStr_equalsC(methName, "length") || VexStr_equalsC(methName, "copy") ||
               VexStr_equalsC(methName, "filter") || VexStr_equalsC(methName, "forEach") ||
               VexStr_equalsC(methName, "any") || VexStr_equalsC(methName, "all") ||
               VexStr_equalsC(methName, "count") || VexStr_equalsC(methName, "isEmpty") ||
               VexStr_equalsC(methName, "hasItems") || VexStr_equalsC(methName, "has") ||
               VexStr_equalsC(methName, "get") || VexStr_equalsC(methName, "set");
    }
    if (VexStr_equalsC(clsName, "String")) {
        return VexStr_equalsC(methName, "length") || VexStr_equalsC(methName, "parse") ||
               VexStr_equalsC(methName, "equals") || VexStr_equalsC(methName, "equalsIgnoreCase") ||
               VexStr_equalsC(methName, "are") || VexStr_equalsC(methName, "none") ||
               VexStr_equalsC(methName, "areIgnoreCase") || VexStr_equalsC(methName, "concat") ||
               VexStr_equalsC(methName, "contains") || VexStr_equalsC(methName, "hasText") ||
               VexStr_equalsC(methName, "startsWith") || VexStr_equalsC(methName, "startsWithAny") ||
               VexStr_equalsC(methName, "endsWith") || VexStr_equalsC(methName, "endsWithAny") ||
               VexStr_equalsC(methName, "containsAny") || VexStr_equalsC(methName, "slice");
    }
    if (VexStr_equalsC(clsName, "UTF8")) {
        return VexStr_equalsC(methName, "fromString") || VexStr_equalsC(methName, "toString") ||
               VexStr_equalsC(methName, "length") || VexStr_equalsC(methName, "are") ||
               VexStr_equalsC(methName, "none") || VexStr_equalsC(methName, "between") ||
               VexStr_equalsC(methName, "isAlpha") || VexStr_equalsC(methName, "isDigit") ||
               VexStr_equalsC(methName, "isHex") || VexStr_equalsC(methName, "isSpace") ||
               VexStr_equalsC(methName, "isIdentStart") || VexStr_equalsC(methName, "isIdentPart");
    }
    if (VexStr_equalsC(clsName, "Range")) {
        return VexStr_equalsC(methName, "of");
    }
    if (VexStr_equalsC(clsName, "F16") || VexStr_equalsC(clsName, "F32") || VexStr_equalsC(clsName, "F64")) {
        return VexStr_equalsC(methName, "toBits") || VexStr_equalsC(methName, "fromBits");
    }
    if (VexStr_equalsC(clsName, "ObjC")) {
        return VexStr_equalsC(methName, "getClass") || VexStr_equalsC(methName, "sel") ||
               VexStr_equalsC(methName, "nsString") || VexStr_equalsC(methName, "poolPush") ||
               VexStr_equalsC(methName, "poolPop") || VexStr_equalsC(methName, "retain") ||
               VexStr_equalsC(methName, "release") || VexStr_equalsC(methName, "defaultMetalDevice") ||
               VexStr_equalsC(methName, "send0") || VexStr_equalsC(methName, "send1") ||
               VexStr_equalsC(methName, "send2") || VexStr_equalsC(methName, "send3") ||
               VexStr_equalsC(methName, "send4") || VexStr_equalsC(methName, "sendBool0") ||
               VexStr_equalsC(methName, "sendBool1") || VexStr_equalsC(methName, "sendF64") ||
               VexStr_equalsC(methName, "sendSetF64") || VexStr_equalsC(methName, "sendRect") ||
               VexStr_equalsC(methName, "sendSetSize") || VexStr_equalsC(methName, "sendInitRect") ||
               VexStr_equalsC(methName, "sendClearColor") || VexStr_equalsC(methName, "sendCString") ||
               VexStr_equalsC(methName, "sendReplaceRegion") || VexStr_equalsC(methName, "sendGetBytes") ||
               VexStr_equalsC(methName, "sendDispatchThreads") || VexStr_equalsC(methName, "sendNewLibrary") ||
               VexStr_equalsC(methName, "sendNewLibraryData") ||
               VexStr_equalsC(methName, "sendNewComputePipeline");
    }
    if (VexStr_equalsC(clsName, "Bool")) {
        return VexStr_equalsC(methName, "or") || VexStr_equalsC(methName, "and") ||
               VexStr_equalsC(methName, "none") || VexStr_equalsC(methName, "xor");
    }
    if (VexStr_equalsC(clsName, "Number")) {
        return VexStr_equalsC(methName, "are") || VexStr_equalsC(methName, "none") ||
               VexStr_equalsC(methName, "between") || VexStr_equalsC(methName, "outside");
    }
    if (VexStr_equalsC(clsName, "Struct")) {
        return VexStr_equalsC(methName, "innerJoin") || VexStr_equalsC(methName, "join") ||
               VexStr_equalsC(methName, "leftJoin") || VexStr_equalsC(methName, "rightJoin") ||
               VexStr_equalsC(methName, "fullJoin") || VexStr_equalsC(methName, "semiJoin") ||
               VexStr_equalsC(methName, "antiJoin") || VexStr_equalsC(methName, "pairCount") ||
               VexStr_equalsC(methName, "leftAt") || VexStr_equalsC(methName, "rightAt") ||
               VexStr_equalsC(methName, "hasLeft") || VexStr_equalsC(methName, "hasRight") ||
               VexStr_equalsC(methName, "groupCount") || VexStr_equalsC(methName, "distinctCount");
    }
    if (VexStr_equalsC(clsName, "Discrete")) {
        return VexStr_equalsC(methName, "run") ||
               VexStr_equalsC(methName, "setCPULanes") ||
               VexStr_equalsC(methName, "cpuLanes");
    }
    return false;
}

bool VexCheck_isBuiltinIntrinsicClassName(VexStr name)
{
    return VexStr_equalsC(name, "Console") || VexStr_equalsC(name, "Object") ||
           VexStr_equalsC(name, "Function") || VexStr_equalsC(name, "System") ||
           VexStr_equalsC(name, "Class") || VexStr_equalsC(name, "Type") ||
           VexStr_equalsC(name, "Field") || VexStr_equalsC(name, "Array") ||
           VexStr_equalsC(name, "String") || VexStr_equalsC(name, "UTF8") ||
           VexStr_equalsC(name, "Range") || VexStr_equalsC(name, "Enum") ||
           VexStr_equalsC(name, "Annotation") || VexStr_equalsC(name, "Math") ||
           VexStr_equalsC(name, "Memory") || VexStr_equalsC(name, "F16") ||
           VexStr_equalsC(name, "F32") || VexStr_equalsC(name, "F64") ||
           VexStr_equalsC(name, "ObjC") || VexStr_equalsC(name, "Bool") ||
           VexStr_equalsC(name, "Number") || VexStr_equalsC(name, "Struct") ||
           VexStr_equalsC(name, "Compiler") || VexStr_equalsC(name, "Relational") ||
           VexStr_equalsC(name, "Discrete");
}



bool VexCheck_isClassGenericParam(readonly VexFile *cls, VexStr name)
{
    if (!cls || name.len == 0u) {
        return false;
    }
    for (bytes g = 0u; g < (*cls).genericParamCount; g++) {
        if (VexStr_equals((*cls).genericParams[g], name)) {
            return true;
        }
    }
    return false;
}

bool VexCheck_isSubclassOf(readonly VexScope *sc, VexStr subName, VexStr baseName)
{
    if (!sc) {
        return false;
    }
    return vex_overseer_is_subclass_of((*sc).overseer, subName, baseName);
}

bool VexCheck_classHasExternFn(readonly VexFile *cls, VexStr name)
{
    if (!cls) {
        return false;
    }
    for (bytes b = 0u; b < (*cls).externCount; b++) {
        for (bytes f = 0u; f < (*cls).externs[b].fnCount; f++) {
            if (VexStr_equals((*cls).externs[b].fns[f].name, name)) {
                return true;
            }
        }
    }
    for (bytes m = 0u; m < (*cls).methodCount; m++) {
        if ((*cls).methods[m].isExtern && VexStr_equals((*cls).methods[m].name, name)) {
            return true;
        }
    }
    return false;
}

bool VexCheck_isTypeName(VexScope *sc, VexStr name)
{
    if (name.len == 0u || VexScope_find(sc, name) != nullptr) {
        return false;
    }
    if (VexCheck_isBuiltinTypeName((*sc).files, (*sc).fileCount, name)) {
        return true;
    }
    if (VexCheck_findClass((*sc).files, (*sc).fileCount, name) != nullptr) {
        return true;
    }
    if ((*sc).currentFile) {
        for (bytes g = 0u; g < (*(*sc).currentFile).genericParamCount; g++) {
            if (VexStr_equals((*(*sc).currentFile).genericParams[g], name)) {
                return true;
            }
        }
    }
    return false;
}

readonly VexField *VexCheck_findField(readonly VexScope *sc, readonly VexFile *cls, VexStr name)
{
    if (!sc) {
        return nullptr;
    }
    return vex_overseer_find_field((*sc).overseer, cls, name, nullptr);
}

bool VexCheck_isClassTypeName(VexScope *sc, VexStr typeName)
{
    if (typeName.len == 0u ||
        VexStr_equalsC(typeName, "string") ||
        VexStr_equalsC(typeName, "Class") ||
        VexStr_equalsC(typeName, "Type") ||
        VexStr_equalsC(typeName, "Field")) {
        return false;
    }
    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, typeName);
    return cls && !(*cls).isPrimitive && !(*cls).isScalar && (vex_overseer_has_struct((*sc).overseer, cls) || (*cls).isAbstract);
}

bool VexCheck_isClassInstanceExpr(VexScope *sc, readonly VexExpr *e)
{
    if (!e || (*e).kind != VEX_EXPR_IDENT) {
        return false;
    }
    VexLocalVar *v = VexScope_find(sc, (*e).as.lit);
    if (!v || (*v).isSlice) {
        return false;
    }
    return VexCheck_isClassTypeName(sc, (*v).typeName);
}


bool VexCheck_isAtomicSlot(VexScope *sc, readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        VexLocalVar *v = VexScope_find(sc, (*e).as.lit);
        if (v && (*v).isAtomic) {
            return true;
        }
        if ((*sc).currentFile) {
            for (bytes i = 0u; i < (*(*sc).currentFile).modVarCount; i++) {
                readonly VexModuleVar *mv = &(*(*sc).currentFile).modVars[i];
                if (VexStr_equals((*mv).name, (*e).as.lit) && (*mv).isAtomic) {
                    return true;
                }
            }
        }
    }
    if ((*e).kind == VEX_EXPR_MEMBER && (*e).as.member.object) {
        readonly VexExpr *obj = (*e).as.member.object;
        readonly VexFile *cls = nullptr;
        if ((*obj).kind == VEX_EXPR_SELF) {
            cls = (*sc).currentFile;
        } else {
            VexInferredType ot = VexCheck_inferType(sc, obj);
            if (ot.isKnown && !ot.isSlice && ot.name.len > 0u) {
                cls = VexCheck_findClass((*sc).files, (*sc).fileCount, ot.name);
            }
        }
        if (cls) {
            readonly VexField *fld = VexCheck_findField(sc, cls, (*e).as.member.field);
            if (fld && (*fld).isAtomic) {
                return true;
            }
        }
    }
    return false;
}

fn VexCheck_checkFinalMemberMutation(VexScope *sc, readonly VexExpr *e, u32 line, u32 col)
{
    if (!e || (*e).kind != VEX_EXPR_MEMBER || !(*e).as.member.object) {
        return;
    }
    readonly VexExpr *obj = (*e).as.member.object;
    VexStr fName = (*e).as.member.field;
    if ((*obj).kind == VEX_EXPR_SELF) {
        if ((*sc).currentFile && (!(*sc).currentMethod || !(*(*sc).currentMethod).isConstruct)) {
            readonly VexField *fld = VexCheck_findField(sc, (*sc).currentFile, fName);
            if (fld && (*fld).isFinal) {
                vex_err_final_cannot_mutate_final_field_outside((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(fName.data, (bytes)((i32) fName.len)));
                (*sc).hadError = true;
            }
        }
        return;
    }
    VexInferredType ot = VexCheck_inferType(sc, obj);
    if (ot.isKnown && !ot.isSlice && ot.name.len > 0u) {
        readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, ot.name);
        if (cls) {
            readonly VexField *fld = VexCheck_findField(sc, cls, fName);
            if (fld && (*fld).isFinal) {
                vex_err_final_cannot_mutate_final_field((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(fName.data, (bytes)((i32) fName.len)));
                (*sc).hadError = true;
            }
        }
    }
}

bool VexCheck_exprIsAtomic(readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_CAST && (*e).as.cast.isAtomicCast) {
        return true;
    }
    return false;
}

static bool VexCheck_isNumericType(VexStr ty)
{
    return VexCheck_isIntType(ty) || VexCheck_isFloatType(ty) ||
           vex_prim_is_fixed(ty) ||
           VexStr_equalsC(ty, "int_lit") || VexStr_equalsC(ty, "float_lit") ||
           VexStr_equalsC(ty, "utf8");
}

bool VexCheck_isScalarAtomicType(VexStr ty, bool isSlice)
{
    if (isSlice || ty.len == 0u) {
        return false;
    }
    return VexCheck_isIntType(ty) || VexCheck_isFloatType(ty) ||
           VexStr_equalsC(ty, "bool") || VexStr_equalsC(ty, "utf8");
}

u32 VexCheck_intBitWidth(VexStr ty)
{
    return vex_prim_int_bit_width(ty);
}

bool VexCheck_evalConstInt(readonly VexExpr *e, i64 *outVal)
{
    if (!e || !outVal) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_INT) {
        char buf[128];
        bytes p = 0u;
        for (bytes i = 0u; i < (*e).as.lit.len && p + 1u < sizeof(buf); i++) {
            char c = (*e).as.lit.data[i];
            if (c != '_') {
                buf[p] = c;
                p = p + 1u;
            }
        }
        buf[p] = '\0';
        if (p == 0u) {
            return false;
        }
        if (p > 2u && buf[0] == '0' && (buf[1] == 'b' || buf[1] == 'B')) {
            i64 acc = 0;
            for (bytes i = 2u; i < p; i++) {
                acc = (acc << 1) | (buf[i] == '1' ? 1 : 0);
            }
            *outVal = acc;
            return true;
        }
        char *endp = nullptr;
        long long v = strtoll(buf, &endp, 0);
        if (endp == buf) {
            return false;
        }
        *outVal = (i64) v;
        return true;
    }
    if ((*e).kind == VEX_EXPR_UNARY) {
        i64 inner = 0;
        if (VexCheck_evalConstInt((*e).as.unary.operand, &inner)) {
            if ((*e).as.unary.op == VEX_TOK_MINUS) {
                if (inner == (-9223372036854775807LL - 1LL)) {
                    return false;
                }
                *outVal = -inner;
                return true;
            }
            if ((*e).as.unary.op == VEX_TOK_PLUS) {
                *outVal = inner;
                return true;
            }
            if ((*e).as.unary.op == VEX_TOK_TILDE) {
                *outVal = (i64) (~(u64) inner);
                return true;
            }
        }
    }
    if ((*e).kind == VEX_EXPR_BINARY) {
        i64 lv = 0;
        i64 rv = 0;
        if (VexCheck_evalConstInt((*e).as.binary.left, &lv) &&
            VexCheck_evalConstInt((*e).as.binary.right, &rv)) {
            switch ((*e).as.binary.op) {
                case VEX_TOK_PLUS:
                    *outVal = (i64) ((u64) lv + (u64) rv);
                    return true;
                case VEX_TOK_MINUS:
                    *outVal = (i64) ((u64) lv - (u64) rv);
                    return true;
                case VEX_TOK_STAR:
                    *outVal = (i64) ((u64) lv * (u64) rv);
                    return true;
                case VEX_TOK_SLASH:
                    if (rv == 0 || (lv == (-9223372036854775807LL - 1LL) && rv == -1)) {
                        return false;
                    }
                    *outVal = lv / rv;
                    return true;
                case VEX_TOK_PERCENT:
                    if (rv == 0 || (lv == (-9223372036854775807LL - 1LL) && rv == -1)) {
                        return false;
                    }
                    *outVal = lv % rv;
                    return true;
                case VEX_TOK_AMP:
                    *outVal = (i64) ((u64) lv & (u64) rv);
                    return true;
                case VEX_TOK_PIPE:
                    *outVal = (i64) ((u64) lv | (u64) rv);
                    return true;
                case VEX_TOK_CARET:
                    *outVal = (i64) ((u64) lv ^ (u64) rv);
                    return true;
                case VEX_TOK_SHL:
                    if (rv < 0 || rv >= 64) {
                        return false;
                    }
                    *outVal = (i64) ((u64) lv << (u64) rv);
                    return true;
                case VEX_TOK_SHR:
                    if (rv < 0 || rv >= 64) {
                        return false;
                    }
                    *outVal = lv >> rv;
                    return true;
                default:
                    break;
            }
        }
    }
    return false;
}

bool VexCheck_evalConstIntUnwrap(readonly VexExpr *e, i64 *outVal)
{
    while (e && (*e).kind == VEX_EXPR_CAST &&
           !(*e).as.cast.isDiscard && !(*e).as.cast.isSlice && !(*e).as.cast.isAtomicCast) {
        e = (*e).as.cast.operand;
    }
    return VexCheck_evalConstInt(e, outVal);
}

u32 VexCheck_scalarBitLaneBits(VexStr ty)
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
    if (VexStr_equalsC(ty, "fix128")) {
        return 128u;
    }
    return 0u;
}

u32 VexCheck_bitLaneWidth(VexStr ty)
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

/**
 * Maps a concrete target primitive type (`u8`..`u64`, `i8`..`i64`, `f16`..`f64`,
 * `bool`, or `bit1`..`bit64`) to its matching bit-lane type when its width
 * evenly divides `baseBits`. Returns an empty string when incompatible.
 *
 * @param expTy    target primitive type name
 * @param baseBits bit width of the indexed scalar operand
 * @return matching bit-lane primitive name or empty string
 */
VexStr VexCheck_bitLaneTypeForTarget(VexStr expTy, u32 baseBits)
{
    if (expTy.len == 0u || baseBits == 0u) {
        return VexStr_fromC("");
    }
    if (vex_prim_is_bits(expTy)) {
        u32 bw = VexCheck_bitLaneWidth(expTy);
        if (bw > 0u && bw <= baseBits && (baseBits % bw) == 0u) {
            return expTy;
        }
        return VexStr_fromC("");
    }
    if (VexStr_equalsC(expTy, "bool")) {
        return VexStr_fromC("bit1");
    }
    u32 sw = VexCheck_scalarBitLaneBits(expTy);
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
    return VexStr_fromC("");
}

/**
 * Infers the scalar bit-lane type (`bit1`..`bit64`) for indexing a `baseBits`
 * scalar primitive from the enclosing target/expected type when it divides
 * `baseBits` evenly; otherwise defaults to `bit1`.
 *
 * @param sc       active type-check scope carrying expected target type
 * @param baseBits bit width of the indexed scalar operand
 * @return inferred bit-lane primitive name
 */
VexStr VexCheck_inferredBitLaneType(readonly VexScope *sc, u32 baseBits)
{
    if (sc && (*sc).hasExpectedRet && !(*sc).expectedRetIsSlice &&
        (*sc).expectedRetType.len > 0u && baseBits > 0u) {
        VexStr mapped = VexCheck_bitLaneTypeForTarget((*sc).expectedRetType, baseBits);
        if (mapped.len > 0u) {
            return mapped;
        }
    }
    return VexStr_fromC("bit1");
}

bool VexCheck_evalConstIntWithLast(readonly VexExpr *e, i64 lastVal, i64 *outVal)
{
    if (!e || !outVal) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_INT) {
        return VexCheck_evalConstInt(e, outVal);
    }
    if ((*e).kind == VEX_EXPR_IDENT && VexStr_equalsC((*e).as.lit, "last")) {
        *outVal = lastVal;
        return true;
    }
    if ((*e).kind == VEX_EXPR_UNARY) {
        i64 v = 0;
        if (!VexCheck_evalConstIntWithLast((*e).as.unary.operand, lastVal, &v)) {
            return false;
        }
        if ((*e).as.unary.op == VEX_TOK_MINUS) {
            *outVal = -v;
            return true;
        }
        if ((*e).as.unary.op == VEX_TOK_PLUS) {
            *outVal = v;
            return true;
        }
        if ((*e).as.unary.op == VEX_TOK_TILDE) {
            *outVal = ~v;
            return true;
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_BINARY) {
        i64 lv = 0;
        i64 rv = 0;
        if (!VexCheck_evalConstIntWithLast((*e).as.binary.left, lastVal, &lv) ||
            !VexCheck_evalConstIntWithLast((*e).as.binary.right, lastVal, &rv)) {
            return false;
        }
        switch ((*e).as.binary.op) {
            case VEX_TOK_PLUS:    *outVal = lv + rv; return true;
            case VEX_TOK_MINUS:   *outVal = lv - rv; return true;
            case VEX_TOK_STAR:    *outVal = lv * rv; return true;
            case VEX_TOK_SLASH:   if (rv == 0) { return false; } *outVal = lv / rv; return true;
            case VEX_TOK_PERCENT: if (rv == 0) { return false; } *outVal = lv % rv; return true;
            case VEX_TOK_AMP:     *outVal = lv & rv; return true;
            case VEX_TOK_PIPE:    *outVal = lv | rv; return true;
            case VEX_TOK_CARET:   *outVal = lv ^ rv; return true;
            case VEX_TOK_SHL:     if (rv < 0 || rv >= 64) { return false; } *outVal = (i64)((u64) lv << (u32) rv); return true;
            case VEX_TOK_SHR:     if (rv < 0 || rv >= 64) { return false; } *outVal = lv >> rv; return true;
            default: return false;
        }
    }
    return false;
}

static bool VexCheck_evalConstFloatZero(readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_UNARY && (*e).as.unary.op == VEX_TOK_MINUS) {
        return VexCheck_evalConstFloatZero((*e).as.unary.operand);
    }
    if ((*e).kind != VEX_EXPR_FLOAT) {
        return false;
    }
    char buf[128];
    bytes p = 0u;
    for (bytes i = 0u; i < (*e).as.lit.len && p + 1u < sizeof(buf); i++) {
        char c = (*e).as.lit.data[i];
        if (c != '_' && c != 'f' && c != 'F' && c != 'd' && c != 'D') {
            buf[p] = c;
            p = p + 1u;
        }
    }
    buf[p] = '\0';
    if (p == 0u) {
        return false;
    }
    char *endp = nullptr;
    f64 v = strtod(buf, &endp);
    return endp != buf && v == 0.0;
}

fn VexCheck_checkFloatLitInf(VexScope *sc, VexStr dstTy, bool dstSlice,
                                    readonly VexExpr *e, u32 line, u32 col)
{
    if (dstSlice) {
        return;
    }
    if (dstTy.len > 0u && VexCheck_isFloatType(dstTy)) {
        i64 intVal = 0;
        if (VexCheck_evalConstInt(e, &intVal)) {
            if (VexStr_equalsC(dstTy, "f32") && (intVal > 16777216LL || intVal < -16777216LL)) {
                vex_warn_w_num_003_integer_literal_cannot_represented_exactly((*sc).filename, (u32)(line), (u32)(col), (i64)((long long) intVal));
            } else if (VexStr_equalsC(dstTy, "f64") && (intVal > 9007199254740992LL || intVal < -9007199254740992LL)) {
                vex_warn_w_num_003_integer_literal_cannot_represented_exactly_file_line_col((*sc).filename, (u32)(line), (u32)(col), (i64)((long long) intVal));
            } else if (VexStr_equalsC(dstTy, "f16") && (intVal > 2048LL || intVal < -2048LL)) {
                vex_warn_w_num_003_integer_literal_cannot_represented_exactly_2((*sc).filename, (u32)(line), (u32)(col), (i64)((long long) intVal));
            }
            return;
        }
    }
    while (e && (*e).kind == VEX_EXPR_UNARY &&
           ((*e).as.unary.op == VEX_TOK_MINUS || (*e).as.unary.op == VEX_TOK_PLUS)) {
        e = (*e).as.unary.operand;
    }
    if (!e || (*e).kind != VEX_EXPR_FLOAT) {
        return;
    }
    char buf[128];
    bytes p = 0u;
    bool hasFSuffix = false;
    bool hasDSuffix = false;
    for (bytes i = 0u; i < (*e).as.lit.len && p + 1u < sizeof(buf); i++) {
        char c = (*e).as.lit.data[i];
        if (c == '_') {
            continue;
        }
        if (c == 'f' || c == 'F') {
            hasFSuffix = true;
            continue;
        }
        if (c == 'd' || c == 'D') {
            hasDSuffix = true;
            continue;
        }
        buf[p] = c;
        p = p + 1u;
    }
    buf[p] = '\0';
    if (p == 0u) {
        return;
    }
    char *endp = nullptr;
    f64 v = strtod(buf, &endp);
    if (endp == buf) {
        return;
    }
    if (dstTy.len == 0u) {
        if (isinf(v)) {
            vex_err_float_inf_floating_point_literal_overflows_f64((*sc).filename, (u32)(line), (u32)(col));
            (*sc).hadError = true;
        } else if (hasFSuffix && fabs(v) > 3.4028234663852886e+38) {
            vex_err_float_inf_floating_point_literal_overflows_f32((*sc).filename, (u32)(line), (u32)(col));
            (*sc).hadError = true;
        }
        return;
    }
    if (!isinf(v)) {
        if (VexStr_equalsC(dstTy, "f32") && !hasFSuffix && fabs(v) > 3.4028234663852886e+38) {
            vex_err_float_inf_floating_point_literal_overflows_f32((*sc).filename, (u32)(line), (u32)(col));
            (*sc).hadError = true;
        } else if (VexStr_equalsC(dstTy, "f32") && !hasFSuffix && !hasDSuffix) {
            bytes sigDigits = 0u;
            bool seenNonZero = false;
            for (bytes i = 0u; i < p; i++) {
                char c = buf[i];
                if (c == 'e' || c == 'E') {
                    break;
                }
                if (c == '.') {
                    continue;
                }
                if (c >= '0' && c <= '9') {
                    if (c != '0') {
                        seenNonZero = true;
                    }
                    if (seenNonZero) {
                        sigDigits = sigDigits + 1u;
                    }
                }
            }
            if (sigDigits > 7u && (f64) ((f32) v) != v) {
                vex_warn_float_lit_unsuffixed_float_literal((*sc).filename, (u32)(line), (u32)(col), (*e).as.lit);
            }
        } else if (VexStr_equalsC(dstTy, "f16") && fabs(v) > 65504.0) {
            vex_err_float_inf_floating_point_literal_overflows_f16((*sc).filename, (u32)(line), (u32)(col));
            (*sc).hadError = true;
        }
    }
}

bool VexCheck_isEnumType(readonly VexScope *sc, VexStr ty)
{
    if (ty.len == 0u) {
        return false;
    }
    if (VexStr_equalsC(ty, "enum")) {
        return true;
    }
    return sc && VexCheck_findEnum((*sc).files, (*sc).fileCount, ty) != nullptr;
}

readonly VexModuleVar *VexCheck_findModVar(readonly VexFile *cls, VexStr name)
{
    return vex_overseer_find_mod_var(cls, name);
}

static readonly VexMethod *VexCheck_findMethodAncestors(readonly VexFile *files, bytes fileCount,
                                                        readonly VexFile *cls, VexStr name)
{
    readonly VexFile *cur = cls;
    for (u32 depth = 0u; cur && depth < 16u; depth++) {
        readonly VexMethod *m = VexCheck_findMethod(cur, name);
        if (m) {
            return m;
        }
        if ((*cur).parentName.len == 0u) {
            break;
        }
        cur = VexCheck_findClass(files, fileCount, (*cur).parentName);
    }
    return nullptr;
}

bool VexCheck_isDeclaredIdent(VexScope *sc, VexStr name)
{
    if (name.len == 0u) {
        return true;
    }
    if ((*sc).inIndexExpr && VexStr_equalsC(name, "last")) {
        return true;
    }
    if (VexScope_find(sc, name) != nullptr) {
        return true;
    }
    if (VexCheck_isBuiltinTypeName((*sc).files, (*sc).fileCount, name)) {
        return true;
    }
    if (VexStr_equalsC(name, "context") || VexStr_equalsC(name, "construct") ||
        VexStr_equalsC(name, "String") || VexStr_equalsC(name, "Array") ||
        VexStr_equalsC(name, "Color") ||
        VexStr_equalsC(name, "Console") || VexStr_equalsC(name, "System") ||
        VexStr_equalsC(name, "Object") || VexStr_equalsC(name, "Class") ||
        VexStr_equalsC(name, "Type") || VexStr_equalsC(name, "Field") ||
        VexStr_equalsC(name, "Coexist") ||
        VexStr_equalsC(name, "Function") || VexStr_equalsC(name, "Range") ||
        VexStr_equalsC(name, "UTF8") || VexStr_equalsC(name, "File") ||
        VexStr_equalsC(name, "Annotation") || VexStr_equalsC(name, "Enum") ||
        VexStr_equalsC(name, "Math") || VexStr_equalsC(name, "Arena") ||
        VexStr_equalsC(name, "Memory") || VexStr_equalsC(name, "ObjC") ||
        VexStr_equalsC(name, "Bool") || VexStr_equalsC(name, "Number") ||
        VexStr_equalsC(name, "Struct") || VexStr_equalsC(name, "Compiler") ||
        VexStr_equalsC(name, "Relational") || VexStr_equalsC(name, "Discrete")) {
        return true;
    }
    if (VexCheck_findClass((*sc).files, (*sc).fileCount, name) != nullptr) {
        return true;
    }
    if (VexCheck_findEnum((*sc).files, (*sc).fileCount, name) != nullptr) {
        return true;
    }
    if (vex_overseer_find_param_decl((*sc).overseer, (*sc).currentFile, name, nullptr) != nullptr) {
        return true;
    }
    if ((*sc).currentFile) {
        if (VexCheck_findModVar((*sc).currentFile, name) != nullptr) {
            return true;
        }
        if (VexCheck_isClassGenericParam((*sc).currentFile, name)) {
            return true;
        }
        if (VexCheck_classHasExternFn((*sc).currentFile, name)) {
            return true;
        }
        if (VexCheck_findMethodAncestors((*sc).files, (*sc).fileCount, (*sc).currentFile, name) != nullptr) {
            return true;
        }
        if (vex_overseer_find_impl_method((*sc).overseer, (*sc).currentFile, name, nullptr) != nullptr) {
            return true;
        }
        for (bytes imp = 0u; imp < (*(*sc).currentFile).importCount; imp++) {
            if (VexStr_equals((*(*sc).currentFile).imports[imp].className, name)) {
                return true;
            }
        }
        if ((*(*sc).currentFile).externCount > 0u) {
            return true;
        }
    }
    return false;
}

static i32 VexCheck_scoreReturnType(VexScope *sc, readonly VexFile *cls, readonly VexMethod *m)
{
    if (!sc || !m || !(*sc).hasExpectedRet || (*sc).expectedRetType.len == 0u ||
        VexStr_equalsC((*sc).expectedRetType, "any")) {
        return 0;
    }
    VexStr retName = (*m).returnType;
    if (VexStr_equalsC(retName, "Self") && cls) {
        retName = (*cls).className;
    }
    if (retName.len == 0u) {
        return 0;
    }
    bool retSlice = (*m).returnIsSlice;
    if (VexStr_equals(retName, (*sc).expectedRetType) && retSlice == (*sc).expectedRetIsSlice) {
        return 30;
    }
    VexInferredType retInf;
    memset(&retInf, 0, sizeof(retInf));
    retInf.name = retName;
    retInf.isSlice = retSlice;
    retInf.isKnown = true;
    if (VexCheck_typesCompatible(sc, (*sc).expectedRetType, (*sc).expectedRetIsSlice, retInf) ||
        (!(*sc).expectedRetIsSlice && !retSlice && VexCheck_isSubclassOf(sc, retName, (*sc).expectedRetType))) {
        return 8;
    }
    return -30;
}

readonly VexMethod *VexCheck_findMethodOverloadEx(VexScope *sc, readonly VexFile *cls, VexStr name,
                                                         VexExpr *readonly *args, bytes argCount,
                                                         bool *outAmbiguous)
{
    if (outAmbiguous) {
        *outAmbiguous = false;
    }
    if (!cls) {
        return nullptr;
    }
    readonly VexMethod *first = nullptr;
    bytes matchCount = 0u;
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if (!(*m).isConstruct && !(*m).isDeconstruct && VexStr_equals((*m).name, name)) {
            if (!first) {
                first = m;
            }
            matchCount = matchCount + 1u;
        }
    }
    if (matchCount <= 1u) {
        return first;
    }
    bool savedHasExp = (*sc).hasExpectedRet;
    VexStr savedExpTy = (*sc).expectedRetType;
    bool savedExpSl = (*sc).expectedRetIsSlice;
    readonly VexMethod *best = first;
    i32 bestScore = -100000;
    bytes bestCount = 0u;
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if ((*m).isConstruct || (*m).isDeconstruct || !VexStr_equals((*m).name, name)) {
            continue;
        }
        i32 score = 0;
        if ((*m).paramCount == argCount) {
            score = score + 20;
        } else if ((*m).isVariadic && (*m).paramCount > 0u && argCount + 1u >= (*m).paramCount &&
                   ((*m).params[(*m).paramCount - 1u].variadicMax == 0u ||
                    argCount <= ((*m).paramCount - 1u) + (bytes) (*m).params[(*m).paramCount - 1u].variadicMax)) {
            score = score + 10;
        } else {
            score = score - 50;
        }
        bytes cmpN = argCount < (*m).paramCount ? argCount : (*m).paramCount;
        for (bytes a = 0u; a < cmpN; a++) {
            if ((*m).params[a].isVariadic) {
                break;
            }
            (*sc).hasExpectedRet = false;
            VexInferredType at = VexCheck_inferType(sc, args[a]);
            (*sc).hasExpectedRet = savedHasExp;
            (*sc).expectedRetType = savedExpTy;
            (*sc).expectedRetIsSlice = savedExpSl;
            if (at.isKnown) {
                VexStr pTy = (*m).params[a].typeName;
                if (!(*m).params[a].isSlice && (*m).params[a].paramVariantName.len > 0u) {
                    readonly VexParamDecl *pd = vex_overseer_find_param_decl((*sc).overseer, cls, pTy, nullptr);
                    if (!pd && VexStr_equals(pTy, (*cls).className)) {
                        (discard) vex_overseer_find_param_variant_unqualified((*sc).overseer, cls, (*m).params[a].paramVariantName, &pd, nullptr, nullptr);
                    }
                    if (pd) {
                        pTy = (*pd).name;
                    }
                } else if (!(*m).params[a].isSlice && pTy.len > 0u && !vex_overseer_is_known_type((*sc).overseer, cls, pTy)) {
                    readonly VexParamDecl *pd = nullptr;
                    if (vex_overseer_find_param_variant_unqualified((*sc).overseer, cls, pTy, &pd, nullptr, nullptr) != nullptr && pd) {
                        pTy = (*pd).name;
                    }
                }
                if (VexStr_equals(pTy, at.name) && (*m).params[a].isSlice == at.isSlice) {
                    if ((*m).params[a].genericArgCount > 0u) {
                        const VexStr *argG = nullptr;
                        bytes argGC = 0u;
                        VexStr argElem = at.genericArg;
                        if (VexCheck_resolveExprGenericArgs(sc, args[a], &argG, &argGC) && argGC > 0u) {
                            argElem = argG[0];
                        }
                        if (argElem.len > 0u) {
                            if (VexStr_equals((*m).params[a].genericArgs[0], argElem)) {
                                score = score + 14;
                            } else if (VexCheck_isClassGenericParam(cls, (*m).params[a].genericArgs[0])) {
                                score = score + 10;
                            } else {
                                score = score - 20;
                            }
                        } else {
                            score = score + 10;
                        }
                    } else {
                        score = score + 10;
                    }
                } else if (VexCheck_typesCompatible(sc, pTy, (*m).params[a].isSlice, at)) {
                    score = score + 4;
                } else {
                    score = score - 20;
                }
            }
        }
        score = score + VexCheck_scoreReturnType(sc, cls, m);
        if (score > bestScore) {
            bestScore = score;
            best = m;
            bestCount = 1u;
        } else if (score == bestScore) {
            bestCount = bestCount + 1u;
        }
    }
    if (outAmbiguous && bestCount > 1u && bestScore >= 0) {
        bool isParamDispatch = false;
        if (argCount >= 1u) {
            (*sc).hasExpectedRet = false;
            VexInferredType a0 = VexCheck_inferType(sc, args[0]);
            (*sc).hasExpectedRet = savedHasExp;
            (*sc).expectedRetType = savedExpTy;
            (*sc).expectedRetIsSlice = savedExpSl;
            if (a0.isKnown && !a0.isSlice &&
                vex_overseer_find_param_decl((*sc).overseer, cls, a0.name, nullptr) != nullptr) {
                isParamDispatch = true;
            }
        }
        if (!isParamDispatch) {
            *outAmbiguous = true;
        }
    }
    return best;
}

readonly VexMethod *VexCheck_findMethodOverload(VexScope *sc, readonly VexFile *cls, VexStr name,
                                                       VexExpr *readonly *args, bytes argCount)
{
    return VexCheck_findMethodOverloadEx(sc, cls, name, args, argCount, nullptr);
}

readonly VexMethod *VexCheck_findInstanceMethodOverload(VexScope *sc, readonly VexFile *cls, VexStr name,
                                                               VexExpr *readonly *args, bytes argCount,
                                                               bool *outAmbiguous)
{
    if (outAmbiguous) {
        *outAmbiguous = false;
    }
    if (!cls) {
        return nullptr;
    }
    bool savedHasExp = (*sc).hasExpectedRet;
    VexStr savedExpTy = (*sc).expectedRetType;
    bool savedExpSl = (*sc).expectedRetIsSlice;
    readonly VexFile *cur = cls;
    for (u32 hop = 0u; cur && hop < 16u; hop++) {
        readonly VexMethod *best = nullptr;
        i32 bestScore = -100000;
        bool tied = false;
        bytes totalArgs = argCount + 1u;
        for (bytes i = 0u; i < (*cur).methodCount; i++) {
            readonly VexMethod *m = &(*cur).methods[i];
            if (!(*m).hasSelf || !VexStr_equals((*m).name, name)) {
                continue;
            }
            if (!(*m).isVariadic) {
                if ((*m).paramCount != totalArgs) {
                    continue;
                }
            } else {
                if ((*m).paramCount > 0u && totalArgs + 1u < (*m).paramCount) {
                    continue;
                }
            }
            i32 score = 1;
            bool ok = true;
            bytes fixed = ((*m).isVariadic && (*m).paramCount > 0u) ? ((*m).paramCount - 1u) : (*m).paramCount;
            for (bytes a = 0u; a < argCount && (a + 1u) < fixed; a++) {
                (*sc).hasExpectedRet = false;
                VexInferredType at = VexCheck_inferType(sc, args[a]);
                (*sc).hasExpectedRet = savedHasExp;
                (*sc).expectedRetType = savedExpTy;
                (*sc).expectedRetIsSlice = savedExpSl;
                if (!at.isKnown) {
                    continue;
                }
                VexStr pty = (*m).params[a + 1u].typeName;
                bool pSlice = (*m).params[a + 1u].isSlice;
                if (VexStr_equals(pty, at.name) && pSlice == at.isSlice) {
                    if ((*m).params[a + 1u].genericArgCount > 0u) {
                        const VexStr *argG = nullptr;
                        bytes argGC = 0u;
                        VexStr argElem = at.genericArg;
                        if (VexCheck_resolveExprGenericArgs(sc, args[a], &argG, &argGC) && argGC > 0u) {
                            argElem = argG[0];
                        }
                        if (argElem.len > 0u) {
                            if (VexStr_equals((*m).params[a + 1u].genericArgs[0], argElem)) {
                                score = score + 14;
                            } else if (VexCheck_isClassGenericParam(cur, (*m).params[a + 1u].genericArgs[0])) {
                                score = score + 10;
                            } else {
                                ok = false;
                                break;
                            }
                        } else {
                            score = score + 10;
                        }
                    } else {
                        score = score + 10;
                    }
                } else if (VexCheck_typesCompatible(sc, pty, pSlice, at)) {
                    score = score + 2;
                } else if (VexCheck_isClassGenericParam(cur, pty) && pSlice == at.isSlice) {
                    score = score + 1;
                } else {
                    ok = false;
                    break;
                }
            }
            if (!ok) {
                continue;
            }
            score = score + VexCheck_scoreReturnType(sc, cur, m);
            if (score > bestScore) {
                best = m;
                bestScore = score;
                tied = false;
            } else if (score == bestScore && best) {
                tied = true;
            }
        }
        if (best) {
            if (tied && outAmbiguous) {
                *outAmbiguous = true;
            }
            return best;
        }
        if ((*cur).parentName.len == 0u) {
            break;
        }
        cur = VexCheck_findClass((*sc).files, (*sc).fileCount, (*cur).parentName);
    }
    return nullptr;
}

static u8 VexCheck_unsignedBits(VexStr name)
{
    if (VexStr_equalsC(name, "u8") || VexStr_equalsC(name, "utf8")) {
        return 8u;
    }
    if (VexStr_equalsC(name, "u16")) {
        return 16u;
    }
    if (VexStr_equalsC(name, "u32")) {
        return 32u;
    }
    if (VexStr_equalsC(name, "u64") || VexStr_equalsC(name, "bytes")) {
        return 64u;
    }
    if (VexStr_equalsC(name, "u128")) {
        return 128u;
    }
    return 0u;
}

static u8 VexCheck_signedBits(VexStr name)
{
    if (VexStr_equalsC(name, "i8")) {
        return 8u;
    }
    if (VexStr_equalsC(name, "i16")) {
        return 16u;
    }
    if (VexStr_equalsC(name, "i32")) {
        return 32u;
    }
    if (VexStr_equalsC(name, "i64")) {
        return 64u;
    }
    if (VexStr_equalsC(name, "i128")) {
        return 128u;
    }
    return 0u;
}

static u8 VexCheck_floatBits(VexStr name)
{
    if (VexStr_equalsC(name, "f16") || VexStr_equalsC(name, "b16")) {
        return 16u;
    }
    if (VexStr_equalsC(name, "f32")) {
        return 32u;
    }
    if (VexStr_equalsC(name, "f64")) {
        return 64u;
    }
    return 0u;
}

static bool VexCheck_canWidenNumeric(VexStr src, VexStr dst)
{
    u8 su = VexCheck_unsignedBits(src);
    if (su != 0u) {
        u8 du = VexCheck_unsignedBits(dst);
        if (du != 0u && su < du) {
            return true;
        }
        u8 ds = VexCheck_signedBits(dst);
        if (ds != 0u && su < ds) {
            return true;
        }
        return false;
    }
    u8 ss = VexCheck_signedBits(src);
    if (ss != 0u) {
        u8 ds = VexCheck_signedBits(dst);
        return ds != 0u && ss < ds;
    }
    u8 sf = VexCheck_floatBits(src);
    if (sf != 0u) {
        u8 df = VexCheck_floatBits(dst);
        return df != 0u && sf < df;
    }
    return false;
}

VexInferredType VexCheck_inferType(VexScope *sc, readonly VexExpr *e)
{
    VexInferredType t;
    memset(&t, 0, sizeof(VexInferredType));
    if (!e) {
        return t;
    }
    switch ((*e).kind) {
        case VEX_EXPR_INT:
            t.name = VexStr_fromC("int_lit");
            t.isLiteral = true;
            t.isKnown = true;
            return t;
        case VEX_EXPR_FLOAT: {
            if ((*e).as.lit.len > 0u) {
                char suf = (*e).as.lit.data[(*e).as.lit.len - 1u];
                if (suf == 'f' || suf == 'F') {
                    t.name = VexStr_fromC("f32");
                } else if (suf == 'd' || suf == 'D') {
                    t.name = VexStr_fromC("f64");
                } else {
                    t.name = VexStr_fromC("float_lit");
                }
            } else {
                t.name = VexStr_fromC("float_lit");
            }
            t.isLiteral = true;
            t.isKnown = true;
            return t;
        }
        case VEX_EXPR_STRING:
            t.name = VexStr_fromC("string");
            t.isLiteral = true;
            t.isKnown = true;
            return t;
        case VEX_EXPR_CHAR:
            t.name = VexStr_fromC("utf8");
            t.isLiteral = true;
            t.isKnown = true;
            return t;
        case VEX_EXPR_BOOL:
            t.name = VexStr_fromC("bool");
            t.isKnown = true;
            return t;
        case VEX_EXPR_NULL:
            t.name = VexStr_fromC("null");
            t.isKnown = true;
            return t;
        case VEX_EXPR_EMPTY_BLOCK:
            t.name = VexStr_fromC("empty_block");
            t.isKnown = true;
            return t;
        case VEX_EXPR_SELF:
            if ((*sc).currentMethod && (*(*sc).currentMethod).isInterface) {
                t.name = VexStr_fromC("any");
                t.isKnown = true;
                return t;
            }
            if ((*sc).currentFile && (*(*sc).currentFile).className.len > 0u) {
                t.name = (*(*sc).currentFile).className;
                t.isKnown = true;
            }
            return t;
        case VEX_EXPR_INDEX:
            if ((*e).as.index.object && (*(*e).as.index.object).kind == VEX_EXPR_IDENT &&
                VexCheck_isTypeName(sc, (*(*e).as.index.object).as.lit)) {
                t.name = (*(*e).as.index.object).as.lit;
                t.isSlice = true;
                t.isKnown = true;
                return t;
            }
            if ((*e).as.index.object && (*(*e).as.index.object).kind == VEX_EXPR_MEMBER &&
                VexStr_equalsC((*(*e).as.index.object).as.member.field, "col")) {
                VexInferredType ot = VexCheck_inferType(sc, (*e).as.index.object);
                if (ot.isKnown) {
                    t.name = ot.name;
                    t.isSlice = false;
                    t.isKnown = true;
                }
                return t;
            }
            {
                bool prevIdxHasExp = (*sc).hasExpectedRet;
                VexStr prevIdxExpTy = (*sc).expectedRetType;
                bool prevIdxExpSl = (*sc).expectedRetIsSlice;
                (*sc).hasExpectedRet = false;
                VexInferredType ot = VexCheck_inferType(sc, (*e).as.index.object);
                VexInferredType it = VexCheck_inferType(sc, (*e).as.index.index);
                (*sc).hasExpectedRet = prevIdxHasExp;
                (*sc).expectedRetType = prevIdxExpTy;
                (*sc).expectedRetIsSlice = prevIdxExpSl;
                bool idxIsRangeLit = (*e).as.index.index &&
                                     (*(*e).as.index.index).kind == VEX_EXPR_VIEW_LIT &&
                                     (*(*e).as.index.index).as.viewLit.itemCount == 2u &&
                                     it.isKnown && (VexCheck_isIntType(it.name) || VexStr_equalsC(it.name, "int_lit"));
                bool idxIsRange = idxIsRangeLit || (it.isKnown && !it.isSlice && VexStr_equalsC(it.name, "range"));
                if (idxIsRange) {
                    if (ot.isKnown && ot.isSlice) {
                        t.name = ot.name;
                        t.isSlice = true;
                        t.isKnown = true;
                    } else if (ot.isKnown && !ot.isSlice && (VexStr_equalsC(ot.name, "string") || vex_prim_is_varutf8(ot.name, nullptr))) {
                        t.name = VexStr_fromC("string");
                        t.isSlice = false;
                        t.isKnown = true;
                    } else if (ot.isKnown && !ot.isSlice &&
                               (VexStr_equalsC(ot.name, "Array") || VexStr_equalsC(ot.name, "array"))) {
                        const VexStr *gArgs = nullptr;
                        bytes gCount = 0u;
                        VexStr elemTy;
                        elemTy.data = nullptr;
                        elemTy.len = 0u;
                        if (VexCheck_resolveExprGenericArgs(sc, (*e).as.index.object, &gArgs, &gCount) && gCount == 1u) {
                            elemTy = gArgs[0];
                        } else if (ot.genericArg.len > 0u) {
                            elemTy = ot.genericArg;
                        }
                        if (elemTy.len > 0u) {
                            t.name = elemTy;
                            t.isSlice = true;
                            t.isKnown = true;
                        }
                    } else if (ot.isKnown && !ot.isSlice && (VexCheck_isIntType(ot.name) || vex_prim_is_bits(ot.name))) {
                        t.name = ot.name;
                        t.isSlice = false;
                        t.isKnown = true;
                    }
                } else if (ot.isKnown && ot.isSlice) {
                    t.name = ot.name;
                    t.isSlice = false;
                    t.isKnown = true;
                } else if (ot.isKnown && !ot.isSlice && (VexStr_equalsC(ot.name, "string") || vex_prim_is_varutf8(ot.name, nullptr))) {
                    t.name = VexStr_fromC("utf8");
                    t.isSlice = false;
                    t.isKnown = true;
                } else if (ot.isKnown && !ot.isSlice && vex_prim_is_varutf16(ot.name, nullptr)) {
                    t.name = VexStr_fromC("u16");
                    t.isSlice = false;
                    t.isKnown = true;
                } else if (ot.isKnown && !ot.isSlice &&
                           (VexStr_equalsC(ot.name, "Array") || VexStr_equalsC(ot.name, "array"))) {
                    const VexStr *gArgs = nullptr;
                    bytes gCount = 0u;
                    VexStr elemTy;
                    elemTy.data = nullptr;
                    elemTy.len = 0u;
                    if (VexCheck_resolveExprGenericArgs(sc, (*e).as.index.object, &gArgs, &gCount) && gCount == 1u) {
                        elemTy = gArgs[0];
                    } else if (ot.genericArg.len > 0u) {
                        elemTy = ot.genericArg;
                    }
                    if (elemTy.len > 0u) {
                        if (elemTy.len > 6u && memcmp(elemTy.data, "array_", 6u) == 0) {
                            t.name = VexStr_fromC("array");
                            t.genericArg = VexStr_fromParts(elemTy.data + 6u, elemTy.len - 6u);
                        } else {
                            t.name = elemTy;
                        }
                        t.isSlice = false;
                        t.isKnown = true;
                    }
                } else if (ot.isKnown && !ot.isSlice && VexCheck_scalarBitLaneBits(ot.name) > 0u) {
                    u32 baseBits = VexCheck_scalarBitLaneBits(ot.name);
                    t.name = VexCheck_inferredBitLaneType(sc, baseBits);
                    t.isSlice = false;
                    t.isKnown = true;
                }
            }
            return t;
        case VEX_EXPR_IDENT: {
            if ((*sc).inIndexExpr && VexStr_equalsC((*e).as.lit, "last")) {
                t.name = VexStr_fromC("i64");
                t.isKnown = true;
                return t;
            }
            VexLocalVar *v = VexScope_find(sc, (*e).as.lit);
            if (v) {
                t.name = (*v).typeName;
                if ((*v).genericArgCount > 0u && (*v).genericArgs) {
                    t.genericArg = (*v).genericArgs[0];
                }
                t.isSlice = (*v).isSlice;
                t.isKnown = (*v).typeName.len > 0u;
                return t;
            }
            if ((*sc).currentFile) {
                readonly VexModuleVar *mv = VexCheck_findModVar((*sc).currentFile, (*e).as.lit);
                if (mv && (*mv).typeName.len > 0u) {
                    t.name = (*mv).typeName;
                    if ((*mv).genericArgCount > 0u && (*mv).genericArgs) {
                        t.genericArg = (*mv).genericArgs[0];
                    }
                    t.isSlice = (*mv).isSlice;
                    t.isKnown = true;
                }
            }
            return t;
        }
        case VEX_EXPR_MEMBER: {
            readonly VexExpr *obj = (*e).as.member.object;
            VexStr fld = (*e).as.member.field;
            if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                if (VexStr_equalsC((*obj).as.lit, "File") &&
                    (VexStr_equalsC(fld, "separator") || VexStr_equalsC(fld, "pathSeparator"))) {
                    t.name = VexStr_fromC("utf8");
                    t.isSlice = true;
                    t.isKnown = true;
                    return t;
                }
                if (VexStr_equalsC((*obj).as.lit, "System") && VexStr_equalsC(fld, "lineSeparator")) {
                    t.name = VexStr_fromC("string");
                    t.isKnown = true;
                    return t;
                }
                readonly VexEnumDecl *ed = VexCheck_findEnum((*sc).files, (*sc).fileCount, (*obj).as.lit);
                if (ed) {
                    for (bytes vi = 0u; vi < (*ed).variantCount; vi++) {
                        if (VexStr_equals((*ed).variants[vi], fld)) {
                            t.name = (*ed).name;
                            t.isKnown = true;
                            return t;
                        }
                    }
                }
                readonly VexParamDecl *pdecl = vex_overseer_find_param_decl((*sc).overseer, (*sc).currentFile, (*obj).as.lit, nullptr);
                if (pdecl && vex_overseer_find_param_variant(pdecl, fld, nullptr) != nullptr) {
                    t.name = (*pdecl).name;
                    t.isKnown = true;
                    return t;
                }
                readonly VexFile *mcls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*obj).as.lit);
                if (mcls) {
                    readonly VexModuleVar *mv = VexCheck_findModVar(mcls, fld);
                    if (mv && (*mv).typeName.len > 0u) {
                        t.name = (*mv).typeName;
                        t.isSlice = (*mv).isSlice;
                        t.isKnown = true;
                        return t;
                    }
                }
                VexLocalVar *v = VexScope_find(sc, (*obj).as.lit);
                if (v) {
                    if (!(*v).isSlice && (*v).paramFieldCount > 0u) {
                        for (bytes fk = 0u; fk < (*v).paramFieldCount; fk++) {
                            if (VexStr_equals((*v).paramFieldNames[fk], fld)) {
                                t.name = (*v).paramFieldTypes[fk];
                                t.isSlice = false;
                                t.isKnown = true;
                                return t;
                            }
                        }
                    }
                    if (!(*v).isSlice && (*v).paramVariant.len > 0u) {
                        readonly VexParamDecl *vpd = vex_overseer_find_param_decl((*sc).overseer, (*sc).currentFile, (*v).typeName, nullptr);
                        readonly VexParamVariant *vpv = vpd ? vex_overseer_find_param_variant(vpd, (*v).paramVariant, nullptr) : nullptr;
                        if (vpv && (*vpv).hasPayload && VexStr_equals((*vpv).payloadField, fld)) {
                            t.name = (*vpv).payloadType;
                            t.isSlice = (*vpv).payloadIsSlice;
                            t.isKnown = true;
                            return t;
                        }
                    }
                    if (VexStr_equalsC(fld, "len") &&
                        ((*v).isSlice || VexStr_equalsC((*v).typeName, "string") ||
                         vex_prim_is_varutf8((*v).typeName, nullptr) ||
                         VexStr_equalsC((*v).typeName, "range") ||
                         VexStr_equalsC((*v).typeName, "Array") || VexStr_equalsC((*v).typeName, "array"))) {
                        t.name = VexStr_fromC("bytes");
                        t.isKnown = true;
                        return t;
                    }
                    if (VexStr_equalsC(fld, "range") &&
                        ((*v).isSlice || VexStr_equalsC((*v).typeName, "string") ||
                         vex_prim_is_varutf8((*v).typeName, nullptr) ||
                         VexStr_equalsC((*v).typeName, "Array") || VexStr_equalsC((*v).typeName, "array"))) {
                        t.name = VexStr_fromC("range");
                        t.isKnown = true;
                        return t;
                    }
                    if (!(*v).isSlice && VexStr_equalsC((*v).typeName, "range") &&
                        (VexStr_equalsC(fld, "start") || VexStr_equalsC(fld, "end"))) {
                        t.name = VexStr_fromC("i64");
                        t.isKnown = true;
                        return t;
                    }
                    if (!(*v).isSlice && (*v).typeName.len > 0u) {
                        readonly VexFile *vcls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*v).typeName);
                        if (vcls) {
                            readonly VexField *vf = VexCheck_findField(sc, vcls, fld);
                            if (vf && (*vf).typeName.len > 0u && !VexCheck_isClassGenericParam(vcls, (*vf).typeName)) {
                                t.name = (*vf).typeName;
                                t.isSlice = (*vf).isSlice;
                                t.isKnown = true;
                                return t;
                            }
                        }
                    }
                }
            }
            if (VexStr_equalsC(fld, "len")) {
                VexInferredType ot = VexCheck_inferType(sc, obj);
                if (ot.isKnown && (ot.isSlice || VexStr_equalsC(ot.name, "string") ||
                                   vex_prim_is_varutf8(ot.name, nullptr) ||
                                   VexStr_equalsC(ot.name, "range") ||
                                   VexStr_equalsC(ot.name, "Array") || VexStr_equalsC(ot.name, "array"))) {
                    t.name = VexStr_fromC("bytes");
                    t.isKnown = true;
                    return t;
                }
            }
            if (VexStr_equalsC(fld, "range")) {
                VexInferredType ot = VexCheck_inferType(sc, obj);
                if (ot.isKnown && (ot.isSlice || VexStr_equalsC(ot.name, "string") ||
                                   vex_prim_is_varutf8(ot.name, nullptr) ||
                                   VexStr_equalsC(ot.name, "Array") || VexStr_equalsC(ot.name, "array"))) {
                    t.name = VexStr_fromC("range");
                    t.isKnown = true;
                    return t;
                }
            }
            if (VexStr_equalsC(fld, "size")) {
                VexInferredType ot = VexCheck_inferType(sc, obj);
                if (ot.isKnown && !ot.isSlice &&
                    (VexStr_equalsC(ot.name, "string") || vex_prim_is_varutf8(ot.name, nullptr))) {
                    t.name = VexStr_fromC("bytes");
                    t.isKnown = true;
                    return t;
                }
            }
            if (VexStr_equalsC(fld, "start") || VexStr_equalsC(fld, "end")) {
                VexInferredType ot = VexCheck_inferType(sc, obj);
                if (ot.isKnown && !ot.isSlice && VexStr_equalsC(ot.name, "range")) {
                    t.name = VexStr_fromC("i64");
                    t.isKnown = true;
                    return t;
                }
            }
            if (VexStr_equalsC(fld, "r") || VexStr_equalsC(fld, "g") ||
                VexStr_equalsC(fld, "b") || VexStr_equalsC(fld, "a")) {
                VexInferredType ot = VexCheck_inferType(sc, obj);
                if (ot.isKnown && !ot.isSlice) {
                    if (VexStr_equalsC(ot.name, "rgba8")) {
                        t.name = VexStr_fromC("u8");
                        t.isKnown = true;
                        return t;
                    }
                    if (VexStr_equalsC(ot.name, "color")) {
                        t.name = VexStr_fromC("f32");
                        t.isKnown = true;
                        return t;
                    }
                }
            }
            if (obj && (*obj).kind == VEX_EXPR_SELF && (*sc).currentFile) {
                readonly VexField *f = VexCheck_findField(sc, (*sc).currentFile, fld);
                if (f && (*f).typeName.len > 0u && !VexCheck_isClassGenericParam((*sc).currentFile, (*f).typeName)) {
                    t.name = (*f).typeName;
                    t.isSlice = (*f).isSlice;
                    t.isKnown = true;
                    return t;
                }
            }
            if (obj && (*obj).kind != VEX_EXPR_SELF && (*obj).kind != VEX_EXPR_IDENT) {
                VexInferredType ot = VexCheck_inferType(sc, obj);
                if (ot.isKnown && !ot.isSlice && ot.name.len > 0u) {
                    readonly VexFile *vcls = VexCheck_findClass((*sc).files, (*sc).fileCount, ot.name);
                    if (vcls) {
                        readonly VexField *vf = VexCheck_findField(sc, vcls, fld);
                        if (vf && (*vf).typeName.len > 0u && !VexCheck_isClassGenericParam(vcls, (*vf).typeName)) {
                            t.name = (*vf).typeName;
                            t.isSlice = (*vf).isSlice;
                            t.isKnown = true;
                            return t;
                        }
                    }
                }
            }
            return t;
        }
        case VEX_EXPR_SLICE: {
            VexInferredType ot = VexCheck_inferType(sc, (*e).as.slice.object);
            if (ot.isKnown && !ot.isSlice && vex_prim_is_varutf8(ot.name, nullptr)) {
                t.name = VexStr_fromC("utf8");
                t.isSlice = true;
                t.isKnown = true;
                return t;
            }
            if (ot.isKnown && !ot.isSlice && VexStr_equalsC(ot.name, "array") && ot.genericArg.len > 0u) {
                t.name = ot.genericArg;
                t.isSlice = true;
                t.isKnown = true;
                return t;
            }
            return ot;
        }
        case VEX_EXPR_CAST:
            if (!(*e).as.cast.isAtomicCast && !(*e).as.cast.isDiscard && (*e).as.cast.typeName.len > 0u) {
                t.name = (*e).as.cast.typeName;
                t.isSlice = (*e).as.cast.isSlice;
                t.isKnown = true;
            } else if ((*e).as.cast.isAtomicCast) {
                return VexCheck_inferType(sc, (*e).as.cast.operand);
            }
            return t;
        case VEX_EXPR_UNARY:
            if ((*e).as.unary.op == VEX_TOK_BANG) {
                t.name = VexStr_fromC("bool");
                t.isKnown = true;
                return t;
            }
            if ((*e).as.unary.op == VEX_TOK_AMP) {
                t.name = VexStr_fromC("u64");
                t.isSlice = false;
                t.isKnown = true;
                return t;
            }
            return VexCheck_inferType(sc, (*e).as.unary.operand);
        case VEX_EXPR_POSTFIX: {
            if ((*e).as.postfix.op == VEX_TOK_QUESTION) {
                const VexStr *gargs = nullptr;
                bytes gcount = 0u;
                if (VexCheck_resolveExprGenericArgs(sc, (*e).as.postfix.operand, &gargs, &gcount) &&
                    gargs && gcount >= 1u) {
                    VexStr inner = gargs[0];
                    bool innerSlice = false;
                    if (inner.len >= 2u && inner.data[inner.len - 2u] == '[' && inner.data[inner.len - 1u] == ']') {
                        inner.len = inner.len - 2u;
                        innerSlice = true;
                    }
                    t.name = inner;
                    t.isSlice = innerSlice;
                    t.isKnown = true;
                    return t;
                }
                return t;
            }
            return VexCheck_inferType(sc, (*e).as.postfix.operand);
        }
        case VEX_EXPR_TERNARY: {
            VexInferredType tt = VexCheck_inferType(sc, (*e).as.ternary.thenExpr);
            if (tt.isKnown && !VexStr_equalsC(tt.name, "null")) {
                return tt;
            }
            return VexCheck_inferType(sc, (*e).as.ternary.elseExpr);
        }
        case VEX_EXPR_VIEW_LIT: {
            t.isSlice = true;
            t.isKnown = true;
            if ((*e).as.viewLit.itemCount == 0u) {
                t.name = VexStr_fromC("any");
                return t;
            }
            VexStr elemTy;
            memset(&elemTy, 0, sizeof(elemTy));
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                VexInferredType it = VexCheck_inferType(sc, (*e).as.viewLit.items[i]);
                if (!it.isKnown || it.isSlice || VexStr_equalsC(it.name, "any")) {
                    elemTy = VexStr_fromC("any");
                    break;
                }
                if (elemTy.len == 0u) {
                    elemTy = it.name;
                } else if (!VexStr_equals(elemTy, it.name)) {
                    if (VexStr_equalsC(elemTy, "int_lit") && VexCheck_isIntType(it.name)) {
                        elemTy = it.name;
                    } else if (VexStr_equalsC(it.name, "int_lit") && VexCheck_isIntType(elemTy)) {
                    } else if (VexStr_equalsC(elemTy, "float_lit") && VexCheck_isFloatType(it.name)) {
                        elemTy = it.name;
                    } else if (VexStr_equalsC(it.name, "float_lit") && VexCheck_isFloatType(elemTy)) {
                    } else {
                        elemTy = VexStr_fromC("any");
                        break;
                    }
                }
            }
            t.name = elemTy.len > 0u ? elemTy : VexStr_fromC("any");
            return t;
        }
        case VEX_EXPR_BINARY: {
            if ((*e).as.binary.op == VEX_TOK_STAR_STAR) {
                t.name = VexStr_fromC("f64");
                t.isKnown = true;
                return t;
            }
            if ((*e).as.binary.op == VEX_TOK_EQ || (*e).as.binary.op == VEX_TOK_NEQ ||
                (*e).as.binary.op == VEX_TOK_LT || (*e).as.binary.op == VEX_TOK_LTE ||
                (*e).as.binary.op == VEX_TOK_GT || (*e).as.binary.op == VEX_TOK_GTE ||
                (*e).as.binary.op == VEX_TOK_AND || (*e).as.binary.op == VEX_TOK_OR) {
                t.name = VexStr_fromC("bool");
                t.isKnown = true;
                return t;
            }
            VexInferredType lt = VexCheck_inferType(sc, (*e).as.binary.left);
            VexInferredType rt = VexCheck_inferType(sc, (*e).as.binary.right);
            char lKind = 0;
            char rKind = 0;
            bool lMath = !lt.isSlice && vex_prim_decode_math_type(lt.name, lt.genericArg, &lKind, nullptr, nullptr);
            bool rMath = !rt.isSlice && vex_prim_decode_math_type(rt.name, rt.genericArg, &rKind, nullptr, nullptr);
            if (lMath && rMath && lKind == 'm' && rKind == 'v' && (*e).as.binary.op == VEX_TOK_STAR) {
                return rt;
            }
            if (lMath && !rMath) {
                return lt;
            }
            if (rMath && !lMath) {
                return rt;
            }
            if (lt.isLiteral && rt.isKnown && !rt.isLiteral) {
                return rt;
            }
            if (lt.isKnown && rt.isKnown && !lt.isSlice && !rt.isSlice && !lt.isLiteral && !rt.isLiteral) {
                if (VexCheck_canWidenNumeric(lt.name, rt.name)) {
                    return rt;
                }
                if (VexCheck_canWidenNumeric(rt.name, lt.name)) {
                    return lt;
                }
            }
            return lt;
        }
        case VEX_EXPR_CALL:
            if ((*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_INDEX) {
                readonly VexExpr *idxObj = (*(*e).as.call.callee).as.index.object;
                if (idxObj && (*idxObj).kind == VEX_EXPR_IDENT) {
                    VexLocalVar *fnSlice = VexScope_find(sc, (*idxObj).as.lit);
                    if (fnSlice && (*fnSlice).isSlice && (*fnSlice).fnReturnType.len > 0u) {
                        t.name = (*fnSlice).fnReturnType;
                        t.isKnown = true;
                        return t;
                    }
                }
            }
            if ((*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                VexStr cal = (*(*e).as.call.callee).as.lit;
                VexLocalVar *fnVar = VexScope_find(sc, cal);
                if (fnVar && (*fnVar).isFnVar && !(*fnVar).isSlice) {
                    if ((*fnVar).fnReturnType.len > 0u) {
                        t.name = (*fnVar).fnReturnType;
                        t.isKnown = true;
                    }
                    return t;
                }
                if (VexStr_equalsC(cal, "String") && (*e).as.call.argCount == 1u) {
                    t.name = VexStr_fromC("string");
                    t.isKnown = true;
                    return t;
                }
                if (VexStr_equalsC(cal, "Color") &&
                    ((*e).as.call.argCount == 1u || (*e).as.call.argCount == 3u || (*e).as.call.argCount == 4u)) {
                    t.name = VexStr_fromC("color");
                    t.isKnown = true;
                    return t;
                }
                readonly VexFile *ctorCls = VexCheck_findClass((*sc).files, (*sc).fileCount, cal);
                if (ctorCls && (vex_overseer_has_struct((*sc).overseer, ctorCls) || (*ctorCls).isPrimitive)) {
                    t.name = (*ctorCls).className;
                    if ((*e).as.call.genericArgCount > 0u && (*e).as.call.genericArgs) {
                        t.genericArg = (*e).as.call.genericArgs[0];
                    }
                    t.isKnown = true;
                    return t;
                }
                if ((*sc).currentFile) {
                    readonly VexMethod *sm = VexCheck_findMethodOverload(sc, (*sc).currentFile, cal,
                                                                         (*e).as.call.args, (*e).as.call.argCount);
                    if (!sm) {
                        sm = vex_overseer_find_impl_method((*sc).overseer, (*sc).currentFile, cal, nullptr);
                    }
                    if (sm && (*sm).returnType.len > 0u &&
                        !VexCheck_isClassGenericParam((*sc).currentFile, (*sm).returnType)) {
                        t.name = (*sm).returnType;
                        t.isSlice = (*sm).returnIsSlice;
                        t.isKnown = true;
                        return t;
                    }
                }
            }
            if ((*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER) {
                readonly VexExpr *obj = (*(*e).as.call.callee).as.member.object;
                VexStr mname = (*(*e).as.call.callee).as.member.field;
                if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                    readonly VexParamDecl *pdecl = vex_overseer_find_param_decl((*sc).overseer, (*sc).currentFile, (*obj).as.lit, nullptr);
                    if (pdecl && vex_overseer_find_param_variant(pdecl, mname, nullptr) != nullptr) {
                        t.name = (*pdecl).name;
                        t.isKnown = true;
                        return t;
                    }
                    if (VexStr_equalsC((*obj).as.lit, "Array") &&
                        VexStr_equalsC(mname, "copy") &&
                        (*e).as.call.argCount == 1u) {
                        return VexCheck_inferType(sc, (*e).as.call.args[0]);
                    }
                    if ((VexStr_equalsC((*obj).as.lit, "Console") && VexStr_equalsC(mname, "readLine")) ||
                        (VexStr_equalsC((*obj).as.lit, "System") &&
                         (VexStr_equalsC(mname, "osName") || VexStr_equalsC(mname, "arch") || VexStr_equalsC(mname, "env"))) ||
                        (VexStr_equalsC((*obj).as.lit, "Object") && VexStr_equalsC(mname, "typeName")) ||
                        (VexStr_equalsC((*obj).as.lit, "Class") &&
                         (VexStr_equalsC(mname, "name") || VexStr_equalsC(mname, "fullName") ||
                          VexStr_equalsC(mname, "annotationName") || VexStr_equalsC(mname, "annotationArg") ||
                          VexStr_equalsC(mname, "fieldAnnotationArg") || VexStr_equalsC(mname, "methodAnnotationArg"))) ||
                        (VexStr_equalsC((*obj).as.lit, "UTF8") && VexStr_equalsC(mname, "toString"))) {
                        t.name = VexStr_fromC("string");
                        t.isKnown = true;
                        return t;
                    }
                    if (VexStr_equalsC((*obj).as.lit, "Class")) {
                        if (VexStr_equalsC(mname, "hasAnnotation") ||
                            VexStr_equalsC(mname, "fieldHasAnnotation") ||
                            VexStr_equalsC(mname, "methodHasAnnotation") ||
                            VexStr_equalsC(mname, "isInstance")) {
                            t.name = VexStr_fromC("bool");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "annotationCount") ||
                            VexStr_equalsC(mname, "size")) {
                            t.name = VexStr_fromC("bytes");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "fields")) {
                            t.name = VexStr_fromC("Field");
                            t.isSlice = true;
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "functions") || VexStr_equalsC(mname, "interfaces")) {
                            t.name = VexStr_fromC("string");
                            t.isSlice = true;
                            t.isKnown = true;
                            return t;
                        }
                    }
                    if (VexStr_equalsC((*obj).as.lit, "Field")) {
                        if (VexStr_equalsC(mname, "name")) {
                            t.name = VexStr_fromC("string");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "type")) {
                            t.name = VexStr_fromC("Type");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "offset")) {
                            t.name = VexStr_fromC("bytes");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "isFinal")) {
                            t.name = VexStr_fromC("bool");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "get")) {
                            t.name = VexStr_fromC("Maybe");
                            t.isKnown = true;
                            return t;
                        }
                    }
                    if (VexStr_equalsC((*obj).as.lit, "Type")) {
                        if (VexStr_equalsC(mname, "of")) {
                            t.name = VexStr_fromC("Type");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "is") || VexStr_equalsC(mname, "isClass") ||
                            VexStr_equalsC(mname, "isPrimitive") || VexStr_equalsC(mname, "equals")) {
                            t.name = VexStr_fromC("bool");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "name")) {
                            t.name = VexStr_fromC("string");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "size")) {
                            t.name = VexStr_fromC("bytes");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "asClass")) {
                            t.name = VexStr_fromC("Class");
                            t.isKnown = true;
                            return t;
                        }
                    }
                    if (VexStr_equalsC((*obj).as.lit, "Coexist")) {
                        if (VexStr_equalsC(mname, "is")) {
                            t.name = VexStr_fromC("bool");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "typeOf")) {
                            t.name = VexStr_fromC("Type");
                            t.isKnown = true;
                            return t;
                        }
                    }
                    if (VexStr_equalsC((*obj).as.lit, "UTF8") && VexStr_equalsC(mname, "fromString")) {
                        t.name = VexStr_fromC("utf8");
                        t.isSlice = true;
                        t.isKnown = true;
                        return t;
                    }
                    if (VexStr_equalsC((*obj).as.lit, "Array") && (*e).as.call.argCount >= 1u &&
                        (VexStr_equalsC(mname, "copy") || VexStr_equalsC(mname, "filter"))) {
                        return VexCheck_inferType(sc, (*e).as.call.args[0]);
                    }
                    if (VexStr_equalsC((*obj).as.lit, "Array") &&
                        (VexStr_equalsC(mname, "any") || VexStr_equalsC(mname, "all"))) {
                        t.name = VexStr_fromC("bool");
                        t.isKnown = true;
                        return t;
                    }
                    if (VexStr_equalsC((*obj).as.lit, "Array") && VexStr_equalsC(mname, "count")) {
                        t.name = VexStr_fromC("bytes");
                        t.isKnown = true;
                        return t;
                    }
                    if ((VexStr_equalsC((*obj).as.lit, "Bool") &&
                         (VexStr_equalsC(mname, "or") || VexStr_equalsC(mname, "and") ||
                          VexStr_equalsC(mname, "none") || VexStr_equalsC(mname, "xor"))) ||
                        (VexStr_equalsC((*obj).as.lit, "Object") &&
                         (VexStr_equalsC(mname, "anyNull") || VexStr_equalsC(mname, "allNull") ||
                          VexStr_equalsC(mname, "allLive"))) ||
                        (VexStr_equalsC((*obj).as.lit, "Number") &&
                         (VexStr_equalsC(mname, "are") || VexStr_equalsC(mname, "none") ||
                          VexStr_equalsC(mname, "between") || VexStr_equalsC(mname, "outside"))) ||
                        (VexStr_equalsC((*obj).as.lit, "Array") &&
                         (VexStr_equalsC(mname, "isEmpty") || VexStr_equalsC(mname, "hasItems") ||
                          VexStr_equalsC(mname, "has"))) ||
                        (VexStr_equalsC((*obj).as.lit, "UTF8") &&
                         (VexStr_equalsC(mname, "are") || VexStr_equalsC(mname, "none") ||
                          VexStr_equalsC(mname, "between") || VexStr_equalsC(mname, "isAlpha") ||
                          VexStr_equalsC(mname, "isDigit") || VexStr_equalsC(mname, "isHex") ||
                          VexStr_equalsC(mname, "isSpace") || VexStr_equalsC(mname, "isIdentStart") ||
                          VexStr_equalsC(mname, "isIdentPart"))) ||
                        (VexStr_equalsC((*obj).as.lit, "String") &&
                         (VexStr_equalsC(mname, "equals") || VexStr_equalsC(mname, "equalsIgnoreCase") ||
                          VexStr_equalsC(mname, "are") || VexStr_equalsC(mname, "none") ||
                          VexStr_equalsC(mname, "areIgnoreCase") || VexStr_equalsC(mname, "hasText") ||
                          VexStr_equalsC(mname, "startsWithAny") || VexStr_equalsC(mname, "endsWithAny") ||
                          VexStr_equalsC(mname, "containsAny")))) {
                        t.name = VexStr_fromC("bool");
                        t.isKnown = true;
                        return t;
                    }
                    if (VexStr_equalsC((*obj).as.lit, "Struct")) {
                        if (VexStr_equalsC(mname, "innerJoin") || VexStr_equalsC(mname, "join") ||
                            VexStr_equalsC(mname, "leftJoin") || VexStr_equalsC(mname, "rightJoin") ||
                            VexStr_equalsC(mname, "fullJoin") || VexStr_equalsC(mname, "semiJoin") ||
                            VexStr_equalsC(mname, "antiJoin")) {
                            t.name = VexStr_fromC("i64");
                            t.isSlice = true;
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "pairCount") || VexStr_equalsC(mname, "groupCount") ||
                            VexStr_equalsC(mname, "distinctCount")) {
                            t.name = VexStr_fromC("bytes");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "leftAt") || VexStr_equalsC(mname, "rightAt")) {
                            t.name = VexStr_fromC("i64");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "hasLeft") || VexStr_equalsC(mname, "hasRight")) {
                            t.name = VexStr_fromC("bool");
                            t.isKnown = true;
                            return t;
                        }
                    }
                    if (VexStr_equalsC((*obj).as.lit, "Compiler")) {
                        if (VexStr_equalsC(mname, "load") ||
                            VexStr_equalsC(mname, "loadUntrusted") ||
                            VexStr_equalsC(mname, "loadTrusted") ||
                            VexStr_equalsC(mname, "loadSource") ||
                            VexStr_equalsC(mname, "loadFile")) {
                            t.name = VexStr_fromC("Class");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "lastError")) {
                            t.name = VexStr_fromC("string");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "unload")) {
                            t.name = VexStr_fromC("bool");
                            t.isKnown = true;
                            return t;
                        }
                    }
                    if (VexStr_equalsC((*obj).as.lit, "Function") && VexStr_equalsC(mname, "get")) {
                        t.name = VexStr_fromC("any");
                        t.isKnown = true;
                        return t;
                    }

                    if (VexStr_equalsC((*obj).as.lit, "ObjC")) {
                        if (VexStr_equalsC(mname, "sendBool0") || VexStr_equalsC(mname, "sendBool1")) {
                            t.name = VexStr_fromC("bool");
                        } else if (VexStr_equalsC(mname, "sendF64")) {
                            t.name = VexStr_fromC("f64");
                        } else if (VexStr_equalsC(mname, "sendCString")) {
                            t.name = VexStr_fromC("string");
                        } else if (VexStr_equalsC(mname, "sendRect")) {
                            t.name = VexStr_fromC("vec4");
                            t.genericArg = VexStr_fromC("f64");
                        } else if (VexStr_equalsC(mname, "poolPop") || VexStr_equalsC(mname, "release") ||
                                   VexStr_equalsC(mname, "sendSetF64") || VexStr_equalsC(mname, "sendSetSize") ||
                                   VexStr_equalsC(mname, "sendClearColor") || VexStr_equalsC(mname, "sendReplaceRegion") ||
                                   VexStr_equalsC(mname, "sendGetBytes") || VexStr_equalsC(mname, "sendDispatchThreads")) {
                            t.name = VexStr_fromC("fn");
                        } else {
                            t.name = VexStr_fromC("u64");
                        }
                        t.isKnown = true;
                        return t;
                    }
                    if (VexStr_equalsC((*obj).as.lit, "Relational")) {
                        if (VexStr_equalsC(mname, "define") || VexStr_equalsC(mname, "set") ||
                            VexStr_equalsC(mname, "has")) {
                            t.name = VexStr_fromC("bool");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "fields")) {
                            t.name = VexStr_fromC("string");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "get")) {
                            t.name = VexStr_fromC("i64");
                            t.isKnown = true;
                            return t;
                        }
                    }
                    if (VexStr_equalsC((*obj).as.lit, "Discrete")) {
                        if (VexStr_equalsC(mname, "cpuLanes")) {
                            t.name = VexStr_fromC("u32");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "setCPULanes")) {
                            t.name = VexStr_fromC("fn");
                            t.isKnown = true;
                            return t;
                        }
                        if (VexStr_equalsC(mname, "run") && (*e).as.call.argCount >= 1u) {
                            readonly VexExpr *kArg = (*e).as.call.args[0];
                            VexStr retTy;
                            memset(&retTy, 0, sizeof(VexStr));
                            if (kArg && (*kArg).kind == VEX_EXPR_IDENT) {
                                VexLocalVar *fv = VexScope_find(sc, (*kArg).as.lit);
                                if (fv && (*fv).isFnVar) {
                                    retTy = (*fv).fnReturnType;
                                } else if ((*sc).currentFile) {
                                    readonly VexMethod *km = VexCheck_findMethod((*sc).currentFile, (*kArg).as.lit);
                                    if (km) {
                                        retTy = (*km).returnType;
                                    }
                                }
                            } else if (kArg && (*kArg).kind == VEX_EXPR_FN_REF) {
                                readonly VexFile *kCls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*kArg).as.fnRef.owner);
                                readonly VexMethod *km = kCls ? VexCheck_findMethod(kCls, (*kArg).as.fnRef.target) : nullptr;
                                if (km) {
                                    retTy = (*km).returnType;
                                }
                            } else if (kArg && (*kArg).kind == VEX_EXPR_MEMBER && (*kArg).as.member.object &&
                                       (*(*kArg).as.member.object).kind == VEX_EXPR_IDENT) {
                                readonly VexFile *kCls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*(*kArg).as.member.object).as.lit);
                                readonly VexMethod *km = kCls ? VexCheck_findMethod(kCls, (*kArg).as.member.field) : nullptr;
                                if (km) {
                                    retTy = (*km).returnType;
                                }
                            }
                            if (retTy.len > 0u && !VexStr_equalsC(retTy, "fn") && !VexStr_equalsC(retTy, "void")) {
                                t.name = retTy;
                                t.isSlice = true;
                                t.isKnown = true;
                            } else {
                                t.name = VexStr_fromC("fn");
                                t.isKnown = true;
                            }
                            return t;
                        }
                    }
                    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*obj).as.lit);
                    if (cls) {
                        readonly VexMethod *m = VexCheck_findMethodOverload(sc, cls, mname,
                                                                            (*e).as.call.args, (*e).as.call.argCount);
                        if (!m) {
                            m = vex_overseer_find_impl_method((*sc).overseer, cls, mname, nullptr);
                        }
                        if (m && (*m).returnType.len > 0u) {
                            bool isGenParam = false;
                            for (bytes gp = 0u; gp < (*cls).genericParamCount; gp++) {
                                if (VexStr_equals((*cls).genericParams[gp], (*m).returnType)) {
                                    isGenParam = true;
                                    break;
                                }
                            }
                            if (!isGenParam) {
                                t.name = VexStr_equalsC((*m).returnType, "Self") ? (*cls).className : (*m).returnType;
                                t.isSlice = (*m).returnIsSlice;
                                t.isKnown = true;
                            }
                            return t;
                        }
                    }
                }
                if (obj) {
                    bool savedObjExp = (*sc).hasExpectedRet;
                    (*sc).hasExpectedRet = false;
                    VexInferredType ot = VexCheck_inferType(sc, obj);
                    (*sc).hasExpectedRet = savedObjExp;
                    if (ot.isKnown && !ot.isSlice && ot.name.len > 0u) {
                        readonly VexFile *recvCls = VexCheck_findClass((*sc).files, (*sc).fileCount, ot.name);
                        if (recvCls) {
                            readonly VexMethod *im = VexCheck_findInstanceMethodOverload(sc, recvCls, mname,
                                                                                         (*e).as.call.args,
                                                                                         (*e).as.call.argCount,
                                                                                         nullptr);
                            if (!im) {
                                readonly VexMethod *imp = vex_overseer_find_impl_method((*sc).overseer, recvCls, mname, nullptr);
                                if (imp && (*imp).hasSelf) {
                                    im = imp;
                                }
                            }
                            if (im && (*im).returnType.len > 0u) {
                                bool retIsGenParam = false;
                                for (bytes gp = 0u; gp < (*recvCls).genericParamCount; gp++) {
                                    if (VexStr_equals((*recvCls).genericParams[gp], (*im).returnType)) {
                                        retIsGenParam = true;
                                        const VexStr *gArgs = nullptr;
                                        bytes gCount = 0u;
                                        if (VexCheck_resolveExprGenericArgs(sc, obj, &gArgs, &gCount) && gp < gCount) {
                                            VexStr sub = gArgs[gp];
                                            bool subSlice = (*im).returnIsSlice;
                                            if (sub.len > 2u && sub.data[sub.len - 2u] == '[' && sub.data[sub.len - 1u] == ']') {
                                                sub.len -= 2u;
                                                subSlice = true;
                                            }
                                            if (!VexCheck_findClass((*sc).files, (*sc).fileCount, sub)) {
                                                for (bytes ui = 1u; ui < sub.len; ui++) {
                                                    if (sub.data[ui] == '_') {
                                                        VexStr base = VexStr_fromParts(sub.data, ui);
                                                        if (VexCheck_findClass((*sc).files, (*sc).fileCount, base)) {
                                                            sub = base;
                                                            break;
                                                        }
                                                    }
                                                }
                                            }
                                            t.name = sub;
                                            t.isSlice = subSlice;
                                            t.isKnown = true;
                                        }
                                        break;
                                    }
                                }
                                if (!retIsGenParam) {
                                    t.name = VexStr_equalsC((*im).returnType, "Self") ? (*recvCls).className : (*im).returnType;
                                    t.isSlice = (*im).returnIsSlice;
                                    t.isKnown = true;
                                }
                                return t;
                            }
                        }
                    }
                }
            }
            return t;
        default:
            return t;
    }
}

bool VexCheck_isNonNullableScalar(VexStr ty)
{
    return vex_prim_is_non_nullable_scalar(ty);
}

static bool VexCheck_bitCastLayout(readonly VexScope *sc, VexStr typeName, bytes *outSize, bytes *outAlign, u32 depth)
{
    if (!sc || !outSize || !outAlign || depth > 16u || typeName.len == 0u) {
        return false;
    }
    if (VexStr_equalsC(typeName, "string") || VexStr_equalsC(typeName, "any") ||
        VexStr_equalsC(typeName, "void") || VexStr_equalsC(typeName, "fn") ||
        VexStr_equalsC(typeName, "null") || VexStr_equalsC(typeName, "empty_block") ||
        VexStr_equalsC(typeName, "int_lit") || VexStr_equalsC(typeName, "float_lit")) {
        return false;
    }
    readonly PrimitiveRule *rule = Primitive_find(typeName);
    if (rule) {
        if (((*rule).flags & VEX_PRIM_NON_NULLABLE) == 0u || (*rule).byteSize == 0u) {
            return false;
        }
        *outSize = (bytes) (*rule).byteSize;
        *outAlign = (*rule).alignBytes > 0u ? (bytes) (*rule).alignBytes : 1u;
        return true;
    }
    if (VexCheck_findEnum((*sc).files, (*sc).fileCount, typeName) != nullptr) {
        *outSize = 4u;
        *outAlign = 4u;
        return true;
    }
    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, typeName);
    if (cls && (*cls).isScalar && (*cls).fieldCount > 0u) {
        bytes offset = 0u;
        bytes maxAlign = 1u;
        for (bytes i = 0u; i < (*cls).fieldCount; i++) {
            readonly VexField *fld = &(*cls).fields[i];
            if ((*fld).isSlice || (*fld).isFnField || (*fld).arrayLen.len > 0u) {
                return false;
            }
            bytes fs = 0u;
            bytes fa = 1u;
            if (!VexCheck_bitCastLayout(sc, (*fld).typeName, &fs, &fa, depth + 1u)) {
                return false;
            }
            if (fa > maxAlign) {
                maxAlign = fa;
            }
            offset = (offset + fa - 1u) & ~(fa - 1u);
            offset = offset + fs;
        }
        offset = (offset + maxAlign - 1u) & ~(maxAlign - 1u);
        if (offset == 0u) {
            return false;
        }
        *outSize = offset;
        *outAlign = maxAlign;
        return true;
    }
    return false;
}

static bytes VexCheck_bitCastByteSize(readonly VexScope *sc, VexStr typeName)
{
    bytes sz = 0u;
    bytes al = 1u;
    if (!VexCheck_bitCastLayout(sc, typeName, &sz, &al, 0u)) {
        return 0u;
    }
    return sz;
}

/**
 * Validates a bracket literal `[start, end]` used where a `range` value is expected.
 * Rejects 3-argument `[start, end, step]` literals outside `for`-in loops with [RANGE].
 * @param sc active type-check scope
 * @param e  expression to validate
 * @return true when e is a VEX_EXPR_VIEW_LIT (diagnostics emitted if invalid)
 */
bool VexCheck_validateRangeLit(VexScope *sc, readonly VexExpr *e)
{
    if (!sc || !e || (*e).kind != VEX_EXPR_VIEW_LIT) {
        return false;
    }
    if ((*e).as.viewLit.itemCount == 3u) {
        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                          "[RANGE] 3-argument '[start, end, step]' is only valid inside a 'for (... : ...)' loop; 'range' holds '[start, end]'");
        (*sc).hadError = true;
        return true;
    }
    if ((*e).as.viewLit.itemCount != 2u) {
        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                          "[RANGE] 'range' literal requires exactly 2 integer bounds '[start, end]', got %zu",
                          (size_t) (*e).as.viewLit.itemCount);
        (*sc).hadError = true;
        return true;
    }
    VexInferredType st = VexCheck_inferType(sc, (*e).as.viewLit.items[0]);
    if (st.isKnown && (st.isSlice || (!VexCheck_isIntType(st.name) && !VexStr_equalsC(st.name, "int_lit")))) {
        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                          "[RANGE] range start bound must be an integer, got '%.*s%s'",
                          (int) st.name.len, st.name.data, st.isSlice ? "[]" : "");
        (*sc).hadError = true;
    }
    VexInferredType et = VexCheck_inferType(sc, (*e).as.viewLit.items[1]);
    if (et.isKnown && (et.isSlice || (!VexCheck_isIntType(et.name) && !VexStr_equalsC(et.name, "int_lit")))) {
        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                          "[RANGE] range end bound must be an integer, got '%.*s%s'",
                          (int) et.name.len, et.name.data, et.isSlice ? "[]" : "");
        (*sc).hadError = true;
    }
    i64 startConst = 0;
    i64 endConst = 0;
    if (VexCheck_evalConstIntWithInits((*e).as.viewLit.items[0], nullptr, 0u, &startConst) &&
        VexCheck_evalConstIntWithInits((*e).as.viewLit.items[1], nullptr, 0u, &endConst) &&
        startConst > endConst) {
        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                          "[RANGE] range literal '[%lld, %lld]' has start > end",
                          (long long) startConst, (long long) endConst);
        (*sc).hadError = true;
    }
    return true;
}

static bool VexCheck_isFnSigType(VexStr ty)
{
    if (ty.len < 3u || ty.data[ty.len - 1u] != ')') {
        return false;
    }
    for (bytes i = 1u; i + 1u < ty.len; i++) {
        if (ty.data[i] == '(') {
            return true;
        }
    }
    return false;
}

bool VexCheck_typesCompatible(readonly VexScope *sc, VexStr dstTy, bool dstSlice, VexInferredType src)
{
    if (!src.isKnown || dstTy.len == 0u) {
        return true;
    }
    if (VexStr_equalsC(dstTy, "any") || VexStr_equalsC(src.name, "any")) {
        return true;
    }
    if (!dstSlice && !src.isSlice) {
        bool dstFnSig = VexCheck_isFnSigType(dstTy);
        bool srcFnSig = VexCheck_isFnSigType(src.name);
        if ((dstFnSig && (VexStr_equalsC(src.name, "fn") || srcFnSig)) ||
            (VexStr_equalsC(dstTy, "fn") && srcFnSig)) {
            return true;
        }
    }
    if (VexStr_equalsC(src.name, "null")) {
        if (!dstSlice && VexCheck_isNonNullableScalar(dstTy)) {
            return false;
        }
        if (!dstSlice) {
            readonly VexFile *dstCls = VexCheck_findClass((*sc).files, (*sc).fileCount, dstTy);
            if (dstCls && (*dstCls).isScalar) {
                return false;
            }
        }
        return true;
    }
    if (VexStr_equalsC(src.name, "empty_block")) {
        return dstSlice;
    }
    if (dstSlice || src.isSlice) {
        if (dstSlice != src.isSlice) {
            if (dstSlice && (*sc).expectUtf8ViewSlice && VexStr_equalsC(dstTy, "utf8") &&
                !src.isSlice && VexStr_equalsC(src.name, "string")) {
                return true;
            }
            if (dstSlice && VexCheck_isPrimWrapperType(sc, src.name) &&
                !VexStr_equalsC(src.name, "Array") && !VexStr_equalsC(src.name, "array")) {
                return true;
            }
            if (src.isSlice && VexCheck_isPrimWrapperType(sc, dstTy) &&
                !VexStr_equalsC(dstTy, "Array") && !VexStr_equalsC(dstTy, "array")) {
                return true;
            }
            return false;
        }
        if (VexStr_equals(dstTy, src.name) || Primitive_areEquivalent(dstTy, src.name)) {
            return true;
        }
        if (VexStr_equalsC(src.name, "int_lit")) {
            return VexCheck_isIntType(dstTy) || VexCheck_isFloatType(dstTy) ||
                   vex_prim_is_fixed(dstTy) ||
                   VexStr_equalsC(dstTy, "bool") ||
                   VexStr_equalsC(dstTy, "rgba8") || VexStr_equalsC(dstTy, "color") ||
                   vex_prim_is_bits(dstTy);
        }
        if (VexStr_equalsC(src.name, "float_lit")) {
            return VexCheck_isFloatType(dstTy) || vex_prim_is_fixed(dstTy) ||
                   VexStr_equalsC(dstTy, "bit16") || VexStr_equalsC(dstTy, "bit32") ||
                   VexStr_equalsC(dstTy, "bit64");
        }
        readonly VexFile *dc = VexCheck_findClass((*sc).files, (*sc).fileCount, dstTy);
        readonly VexFile *scCls = VexCheck_findClass((*sc).files, (*sc).fileCount, src.name);
        return dc && dc == scCls;
    }
    if (VexStr_equalsC(dstTy, "string")) {
        return VexStr_equalsC(src.name, "string") || vex_prim_is_varutf8(src.name, nullptr) ||
               VexCheck_isPrimWrapperType(sc, src.name);
    }
    if (vex_prim_is_varutf8(dstTy, nullptr)) {
        return VexStr_equalsC(src.name, "string") || vex_prim_is_varutf8(src.name, nullptr);
    }
    if (vex_prim_is_varutf16(dstTy, nullptr)) {
        return VexStr_equalsC(src.name, "string") || vex_prim_is_varutf16(src.name, nullptr);
    }
    {
        char dKind = 0;
        char sKind = 0;
        u32 dDim = 0u;
        u32 sDim = 0u;
        VexStr dElem;
        VexStr sElem;
        dElem.data = nullptr; dElem.len = 0u;
        sElem.data = nullptr; sElem.len = 0u;
        bool dMath = vex_prim_decode_math_type(dstTy, VexStr_fromParts(nullptr, 0u), &dKind, &dDim, &dElem);
        bool sMath = vex_prim_decode_math_type(src.name, src.genericArg, &sKind, &sDim, &sElem);
        if (dMath && sMath) {
            if (dKind != sKind || dDim != sDim) {
                return false;
            }
            if (dElem.len > 0u && sElem.len > 0u) {
                return VexStr_equals(dElem, sElem) || Primitive_areEquivalent(dElem, sElem);
            }
            return true;
        }
        readonly VexFile *dc = VexCheck_findClass((*sc).files, (*sc).fileCount, dstTy);
        readonly VexFile *scCls = VexCheck_findClass((*sc).files, (*sc).fileCount, src.name);
        if (dc && dc == scCls) {
            return true;
        }
        if (dc && (*dc).isPrimitive && (*dc).primitiveFieldCount == 1u && !VexCheck_isCoexistType(dstTy)) {
            return true;
        }
        if (scCls && (*scCls).isPrimitive && (*scCls).primitiveFieldCount == 1u && !VexCheck_isCoexistType(src.name)) {
            return true;
        }
    }
    bool dstEnum = VexCheck_isEnumType(sc, dstTy);
    bool srcEnum = VexCheck_isEnumType(sc, src.name);
    if (dstEnum || srcEnum) {
        if (vex_prim_is_bits(src.name) && dstEnum) {
            return Primitive_byteSize(src.name) == 4u;
        }
        if (!dstEnum || !srcEnum) {
            return false;
        }
        if (VexStr_equalsC(dstTy, "enum") || VexStr_equalsC(src.name, "enum")) {
            return true;
        }
        return VexStr_equals(dstTy, src.name);
    }
    if (VexStr_equalsC(src.name, "int_lit")) {
        return VexCheck_isIntType(dstTy) || VexCheck_isFloatType(dstTy) ||
               vex_prim_is_fixed(dstTy) ||
               VexStr_equalsC(dstTy, "bool") ||
               VexStr_equalsC(dstTy, "rgba8") || VexStr_equalsC(dstTy, "color") ||
               vex_prim_is_bits(dstTy);
    }
    if (VexStr_equalsC(src.name, "float_lit")) {
        return VexCheck_isFloatType(dstTy) || vex_prim_is_fixed(dstTy) ||
               VexStr_equalsC(dstTy, "bit16") || VexStr_equalsC(dstTy, "bit32") ||
               VexStr_equalsC(dstTy, "bit64");
    }
    if (vex_prim_is_bits(src.name)) {
        bytes sw = Primitive_byteSize(src.name);
        if (sw > 0u && VexCheck_bitCastByteSize(sc, dstTy) == sw) {
            return true;
        }
        u32 dlw = VexCheck_bitLaneWidth(dstTy);
        if (dlw > 0u && dlw < 8u) {
            return true;
        }
        u32 lw = VexCheck_bitLaneWidth(src.name);
        if (lw > 0u && lw < 8u) {
            if (VexCheck_isIntType(dstTy) && VexCheck_intBitWidth(dstTy) >= lw) {
                return true;
            }
            if (lw == 1u && VexStr_equalsC(dstTy, "bool")) {
                return true;
            }
            if (lw <= 8u && VexStr_equalsC(dstTy, "utf8")) {
                return true;
            }
        }
        return false;
    }
    if (vex_prim_is_bits(dstTy)) {
        u32 dlw = VexCheck_bitLaneWidth(dstTy);
        if (dlw > 0u && dlw < 8u) {
            if (VexCheck_isIntType(src.name) ||
                VexStr_equalsC(src.name, "int_lit") ||
                VexStr_equalsC(src.name, "bool") ||
                VexStr_equalsC(src.name, "utf8") ||
                vex_prim_is_bits(src.name)) {
                return true;
            }
        }
        return false;
    }
    if (VexStr_equals(dstTy, src.name) || Primitive_areEquivalent(dstTy, src.name)) {
        return true;
    }
    if (VexCheck_canWidenNumeric(src.name, dstTy)) {
        return true;
    }
    if (VexStr_equalsC(dstTy, "bool") && VexCheck_isIntType(src.name)) {
        return true;
    }
    return VexCheck_isSubclassOf(sc, src.name, dstTy);
}

fn VexCheck_checkIntLitRange(VexScope *sc, VexStr dstTy, bool dstSlice,
                                     readonly VexExpr *rhs, u32 line, u32 col)
{
    bool isBool = VexStr_equalsC(dstTy, "bool");
    if (dstSlice || !rhs || (!VexCheck_isIntType(dstTy) && !isBool)) {
        return;
    }
    i64 val = 0;
    if (!VexCheck_evalConstInt(rhs, &val)) {
        return;
    }
    if (isBool) {
        if (val < 0) {
            vex_err_cast_negative_integer_literal_cannot_assigned((*sc).filename, (u32)(line), (u32)(col), (i64)((long long) val), VexStr_fromParts(dstTy.data, (bytes)((i32) dstTy.len)));
            (*sc).hadError = true;
        }
        return;
    }
    if (VexStr_equalsC(dstTy, "u8") || VexStr_equalsC(dstTy, "u16") ||
        VexStr_equalsC(dstTy, "u32") || VexStr_equalsC(dstTy, "u64") ||
        VexStr_equalsC(dstTy, "u128") || VexStr_equalsC(dstTy, "bytes")) {
        if (val < 0) {
            vex_err_cast_negative_integer_literal_cannot_assigned((*sc).filename, (u32)(line), (u32)(col), (i64)((long long) val), VexStr_fromParts(dstTy.data, (bytes)((i32) dstTy.len)));
            (*sc).hadError = true;
            return;
        }
    }
    bool oob = false;
    if (VexStr_equalsC(dstTy, "u8")) { oob = val > 255; }
    else if (VexStr_equalsC(dstTy, "u16")) { oob = val > 65535; }
    else if (VexStr_equalsC(dstTy, "u32")) { oob = val > 4294967295LL; }
    else if (VexStr_equalsC(dstTy, "i8")) { oob = (val < -128 || val > 127); }
    else if (VexStr_equalsC(dstTy, "i16")) { oob = (val < -32768 || val > 32767); }
    else if (VexStr_equalsC(dstTy, "i32")) { oob = (val < -2147483648LL || val > 2147483647LL); }
    if (oob) {
        vex_err_cast_integer_literal_out_range((*sc).filename, (u32)(line), (u32)(col), (i64)((long long) val), VexStr_fromParts(dstTy.data, (bytes)((i32) dstTy.len)));
        (*sc).hadError = true;
    }
}

bool VexCheck_isCoexistType(VexStr ty)
{
    return VexStr_equalsC(ty, "coexist");
}

bool VexCheck_coexistAccepts(readonly VexScope *sc, const VexStr *arms, bytes armCount, VexInferredType src)
{
    if (!src.isKnown) {
        return true;
    }
    if (!src.isSlice && VexCheck_isCoexistType(src.name)) {
        return true;
    }
    for (bytes i = 0u; i < armCount; i++) {
        VexStr armBase = arms[i];
        bool armSlice = false;
        if (armBase.len >= 2u && armBase.data[armBase.len - 2u] == '[' && armBase.data[armBase.len - 1u] == ']') {
            armBase.len = armBase.len - 2u;
            armSlice = true;
        }
        if (VexCheck_typesCompatible(sc, armBase, armSlice, src)) {
            return true;
        }
    }
    return false;
}

bool VexCheck_isTryType(VexStr ty)
{
    return VexStr_equalsC(ty, "try") || VexStr_equalsC(ty, "Try");
}

bool VexCheck_tryAccepts(readonly VexScope *sc, const VexStr *gargs, bytes gcount, VexInferredType src)
{
    if (!src.isKnown) {
        return true;
    }
    if (!src.isSlice && VexCheck_isTryType(src.name)) {
        return true;
    }
    if (gargs && gcount >= 1u) {
        VexStr okBase = gargs[0];
        bool okSlice = false;
        if (okBase.len >= 2u && okBase.data[okBase.len - 2u] == '[' && okBase.data[okBase.len - 1u] == ']') {
            okBase.len = okBase.len - 2u;
            okSlice = true;
        }
        if (okBase.len > 6u && memcmp(okBase.data, "paged_", 6u) == 0 &&
            !src.isSlice && VexStr_equalsC(src.name, "paged")) {
            return true;
        }
        if (VexCheck_typesCompatible(sc, okBase, okSlice, src) ||
            (!okSlice && !src.isSlice && VexCheck_isSubclassOf(sc, src.name, okBase))) {
            return true;
        }
    }
    VexStr errBase = VexStr_fromC("Error");
    if (VexCheck_typesCompatible(sc, errBase, false, src) ||
        (!src.isSlice && VexCheck_isSubclassOf(sc, src.name, errBase))) {
        return true;
    }
    return false;
}

bool VexCheck_resolveExprGenericArgs(VexScope *sc, readonly VexExpr *e, const VexStr **outArgs, bytes *outCount)
{
    if (outArgs) {
        *outArgs = nullptr;
    }
    if (outCount) {
        *outCount = 0u;
    }
    if (!sc || !e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        VexLocalVar *v = VexScope_find(sc, (*e).as.lit);
        if (v && (*v).genericArgCount > 0u) {
            if (outArgs) {
                *outArgs = (*v).genericArgs;
            }
            if (outCount) {
                *outCount = (*v).genericArgCount;
            }
            return true;
        }
        if ((*sc).currentFile) {
            readonly VexModuleVar *mv = VexCheck_findModVar((*sc).currentFile, (*e).as.lit);
            if (mv && (*mv).genericArgCount > 0u) {
                if (outArgs) {
                    *outArgs = (*mv).genericArgs;
                }
                if (outCount) {
                    *outCount = (*mv).genericArgCount;
                }
                return true;
            }
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_MEMBER && (*e).as.member.object) {
        readonly VexExpr *obj = (*e).as.member.object;
        VexStr fld = (*e).as.member.field;
        if ((*obj).kind == VEX_EXPR_SELF && (*sc).currentFile) {
            readonly VexField *f = VexCheck_findField(sc, (*sc).currentFile, fld);
            if (f && (*f).genericArgCount > 0u) {
                if (outArgs) {
                    *outArgs = (*f).genericArgs;
                }
                if (outCount) {
                    *outCount = (*f).genericArgCount;
                }
                return true;
            }
        } else if ((*obj).kind == VEX_EXPR_IDENT) {
            VexLocalVar *v = VexScope_find(sc, (*obj).as.lit);
            if (v) {
                readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*v).typeName);
                readonly VexField *f = cls ? VexCheck_findField(sc, cls, fld) : nullptr;
                if (f && (*f).genericArgCount > 0u) {
                    if (outArgs) {
                        *outArgs = (*f).genericArgs;
                    }
                    if (outCount) {
                        *outCount = (*f).genericArgCount;
                    }
                    return true;
                }
            } else {
                readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*obj).as.lit);
                readonly VexModuleVar *mv = cls ? VexCheck_findModVar(cls, fld) : nullptr;
                if (mv && (*mv).genericArgCount > 0u) {
                    if (outArgs) {
                        *outArgs = (*mv).genericArgs;
                    }
                    if (outCount) {
                        *outCount = (*mv).genericArgCount;
                    }
                    return true;
                }
            }
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee) {
        readonly VexExpr *cal = (*e).as.call.callee;
        if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
            (*(*cal).as.member.object).kind == VEX_EXPR_IDENT &&
            VexStr_equalsC((*(*cal).as.member.object).as.lit, "Field") &&
            VexStr_equalsC((*cal).as.member.field, "get") &&
            (*e).as.call.genericArgCount > 0u) {
            if (outArgs) {
                *outArgs = (*e).as.call.genericArgs;
            }
            if (outCount) {
                *outCount = (*e).as.call.genericArgCount;
            }
            return true;
        }
        readonly VexFile *targetCls = nullptr;
        VexStr mname = VexStr_fromC("");
        if ((*cal).kind == VEX_EXPR_IDENT && (*sc).currentFile) {
            targetCls = (*sc).currentFile;
            mname = (*cal).as.lit;
        } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
            mname = (*cal).as.member.field;
            readonly VexExpr *obj = (*cal).as.member.object;
            if ((*obj).kind == VEX_EXPR_SELF) {
                targetCls = (*sc).currentFile;
            } else if ((*obj).kind == VEX_EXPR_IDENT) {
                VexLocalVar *v = VexScope_find(sc, (*obj).as.lit);
                targetCls = v ? VexCheck_findClass((*sc).files, (*sc).fileCount, (*v).typeName)
                              : VexCheck_findClass((*sc).files, (*sc).fileCount, (*obj).as.lit);
            }
        }
        if (targetCls && mname.len > 0u) {
            readonly VexMethod *m = VexCheck_findMethodOverload(
                sc, targetCls, mname, (*e).as.call.args, (*e).as.call.argCount);
            if (!m) {
                m = VexCheck_findMethod(targetCls, mname);
            }
            if (m && (*m).returnGenericArgCount > 0u) {
                if (outArgs) {
                    *outArgs = (*m).returnGenericArgs;
                }
                if (outCount) {
                    *outCount = (*m).returnGenericArgCount;
                }
                return true;
            }
        }
    }
    return false;
}

bool VexCheck_isPrimWrapperType(readonly VexScope *sc, VexStr ty)
{
    if (VexCheck_isCoexistType(ty)) {
        return false;
    }
    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, ty);
    return cls && (*cls).isPrimitive && (*cls).primitiveFieldCount == 1u;
}

bool VexCheck_isFinalWrapperType(readonly VexScope *sc, VexStr ty)
{
    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, ty);
    return cls && (*cls).isPrimitive && VexStr_equalsC((*cls).className, "Final");
}

fn VexCheck_checkCondExpr(VexScope *sc, readonly VexExpr *cond, string stmtName, u32 line, u32 col)
{
    if (!cond) {
        return;
    }
    VexInferredType ct = VexCheck_inferType(sc, cond);
    if (!ct.isKnown) {
        return;
    }
    if (ct.isSlice) {
        return;
    }
    if (VexStr_equalsC(ct.name, "bool") || VexStr_equalsC(ct.name, "string") || VexStr_equalsC(ct.name, "fn")) {
        return;
    }
    if (VexCheck_isClassTypeName(sc, ct.name) || VexStr_equalsC(ct.name, "any") ||
        VexStr_equalsC(ct.name, "null") || VexCheck_isPrimWrapperType(sc, ct.name)) {
        return;
    }
    vex_err_cond_condition_must_bool_class_handle((*sc).filename, (u32)(line), (u32)(col), stmtName, VexStr_fromParts(ct.name.data, (bytes)((i32) ct.name.len)), ct.isSlice ? "[]" : "");
    (*sc).hadError = true;
}

fn VexCheck_checkGenericArity(VexScope *sc, VexStr typeName, bytes genericArgCount, u32 line, u32 col)
{
    if (genericArgCount == 0u || typeName.len == 0u) {
        return;
    }
    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, typeName);
    if (!cls) {
        return;
    }
    bool arityBad = (*cls).hasVariadicGeneric
                        ? (genericArgCount + 1u < (*cls).genericParamCount)
                        : ((*cls).genericParamCount != genericArgCount);
    if (arityBad) {
        vex_err_generic_class_expects_generic_type_argument((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), (*cls).hasVariadicGeneric ? "at least " : "", (bytes)((*cls).hasVariadicGeneric ? ((*cls).genericParamCount - 1u) : (*cls).genericParamCount), (bytes)(genericArgCount));
        (*sc).hadError = true;
    }
}

/**
 * Classifies one of the 14 semantic/storage #primitive wrappers into its
 * canonical wrapper ID (0 if not a wrapper).
 * @param name bare type name (no mangled generic suffix)
 * @return wrapper ID in 1..14, or 0 for non-wrappers
 */
static u32 VexCheck_wrapperKind(VexStr name)
{
    if (VexStr_equalsC(name, "secure")) {
        return 1u;
    }
    if (VexStr_equalsC(name, "transient")) {
        return 2u;
    }
    if (VexStr_equalsC(name, "virtual")) {
        return 3u;
    }
    if (VexStr_equalsC(name, "paged")) {
        return 4u;
    }
    if (VexStr_equalsC(name, "sync")) {
        return 5u;
    }
    if (VexStr_equalsC(name, "mail")) {
        return 6u;
    }
    if (VexStr_equalsC(name, "lazy")) {
        return 7u;
    }
    if (VexStr_equalsC(name, "atomic")) {
        return 8u;
    }
    if (VexStr_equalsC(name, "reactive")) {
        return 9u;
    }
    if (VexStr_equalsC(name, "future")) {
        return 10u;
    }
    if (VexStr_equalsC(name, "maybe")) {
        return 11u;
    }
    if (VexStr_equalsC(name, "probable")) {
        return 12u;
    }
    if (VexStr_equalsC(name, "coexist")) {
        return 13u;
    }
    if (VexStr_equalsC(name, "array") || VexStr_equalsC(name, "Array")) {
        return 14u;
    }
    if (VexStr_equalsC(name, "try") || VexStr_equalsC(name, "Try")) {
        return 15u;
    }
    return 0u;
}

/**
 * Splits a mangled generic type string (such as "maybe_array_u8" or "array_f32")
 * into its leading wrapper name and remaining payload suffix.
 * @param sc      active checker scope (used to avoid colliding with real class names)
 * @param raw     type string to inspect
 * @param outHead receives the bare wrapper name when matched
 * @param outTail receives the remaining mangled payload after '_' (empty if bare)
 * @return wrapper ID in 1..14 when matched, or 0 if not a wrapper
 */
static u32 VexCheck_splitMangledWrapper(VexScope *sc, VexStr raw, VexStr *outHead, VexStr *outTail)
{
    u32 direct = VexCheck_wrapperKind(raw);
    if (direct != 0u) {
        *outHead = raw;
        (*outTail).data = nullptr;
        (*outTail).len = 0u;
        return direct;
    }
    if (VexCheck_findClass((*sc).files, (*sc).fileCount, raw) != nullptr) {
        return 0u;
    }
    bytes sep = 0u;
    bool foundSep = false;
    for (bytes i = 0u; i < raw.len; i++) {
        if (raw.data[i] == '_') {
            sep = i;
            foundSep = true;
            break;
        }
    }
    if (!foundSep || sep == 0u) {
        return 0u;
    }
    VexStr head = VexStr_fromParts(raw.data, sep);
    u32 kind = VexCheck_wrapperKind(head);
    if (kind == 0u) {
        return 0u;
    }
    *outHead = head;
    if (sep + 1u < raw.len) {
        *outTail = VexStr_fromParts(raw.data + sep + 1u, raw.len - sep - 1u);
    } else {
        (*outTail).data = nullptr;
        (*outTail).len = 0u;
    }
    return kind;
}

/**
 * Evaluates the 4-tier wrapper nesting matrix for outerKind<innerKind<...>>.
 * @param outerKind outer wrapper ID (1..14)
 * @param innerKind inner wrapper ID (1..14)
 * @return nullptr when whitelisted, or a short plain-English rejection reason
 */
static string VexCheck_wrapperPairReason(u32 outerKind, u32 innerKind)
{
    if (innerKind == 1u || innerKind == 2u) {
        return "secure<T> and transient<T> are sealed outermost domains and cannot be nested inside another wrapper";
    }
    if (outerKind == 1u) {
        if (innerKind == 3u || innerKind == 4u) {
            return "secure<T> cannot wrap GPU/disk storage domains";
        }
        return nullptr;
    }
    if (outerKind == 2u) {
        if (innerKind == 11u || innerKind == 12u || innerKind == 13u || innerKind == 14u || innerKind == 15u) {
            return nullptr;
        }
        return "transient<T> is scope-bound scratch memory and cannot own locks, async handles, or GPU/disk resources";
    }
    if (outerKind == 3u) {
        if (innerKind == 14u) {
            return nullptr;
        }
        return "virtual<T> lives in GPU VRAM and can only wrap scalars, string, or array<POD>";
    }
    if (outerKind == 4u) {
        if (innerKind == 14u) {
            return nullptr;
        }
        return "paged<T> is disk mmap storage and requires array<POD>";
    }
    if (outerKind == 8u) {
        if (innerKind == 14u) {
            return nullptr;
        }
        return "atomic<T> only supports lock-free scalars or array<T>";
    }
    if (outerKind == 5u) {
        if (innerKind == 7u || innerKind == 11u || innerKind == 12u || innerKind == 13u ||
            innerKind == 15u || innerKind == 3u || innerKind == 4u || innerKind == 14u) {
            return nullptr;
        }
        return "sync<T> cannot wrap lock-free, reactive, or async wrappers";
    }
    if (outerKind == 6u) {
        if (innerKind == 11u || innerKind == 12u || innerKind == 13u || innerKind == 14u || innerKind == 15u) {
            return nullptr;
        }
        return "mail<T> triple-buffers value snapshots and cannot wrap locks, async handles, or GPU/disk resources";
    }
    if (outerKind == 9u) {
        if (innerKind == 11u || innerKind == 12u || innerKind == 13u || innerKind == 14u || innerKind == 15u) {
            return nullptr;
        }
        return "reactive<T> is already atomic with callbacks and cannot wrap other concurrent, async, or GPU/disk wrappers";
    }
    if (outerKind == 7u) {
        if (innerKind == 11u || innerKind == 12u || innerKind == 13u || innerKind == 15u ||
            innerKind == 3u || innerKind == 4u || innerKind == 14u) {
            return nullptr;
        }
        return "lazy<T> cannot wrap concurrent or async wrappers (use sync<lazy<T>> for thread-safe lazy init)";
    }
    if (outerKind == 10u) {
        if (innerKind == 11u || innerKind == 12u || innerKind == 13u || innerKind == 15u ||
            innerKind == 3u || innerKind == 4u || innerKind == 14u) {
            return nullptr;
        }
        return "future<T> cannot wrap concurrent wrappers; place concurrency outside or return a value";
    }
    if (outerKind == 11u) {
        if (innerKind == 12u || innerKind == 13u || innerKind == 15u || innerKind == 3u || innerKind == 4u || innerKind == 14u) {
            return nullptr;
        }
        return "maybe<T> cannot wrap concurrent or future wrappers (prefer future<maybe<T>> or sync<maybe<T>>)";
    }
    if (outerKind == 12u) {
        if (innerKind == 13u || innerKind == 14u || innerKind == 15u) {
            return nullptr;
        }
        return "probable<T> carries confidence on values only (prefer maybe<probable<T>> or future<probable<T>>)";
    }
    if (outerKind == 13u) {
        if (innerKind == 11u || innerKind == 12u || innerKind == 15u || innerKind == 3u || innerKind == 4u || innerKind == 14u) {
            return nullptr;
        }
        return "coexist<T...> arms cannot be concurrent or future wrappers (prefer future<coexist<...>>)";
    }
    if (outerKind == 14u) {
        if (innerKind == 14u || innerKind == 8u || innerKind == 11u || innerKind == 12u || innerKind == 13u || innerKind == 15u) {
            return nullptr;
        }
        return "array<T> cannot hold OS, GPU, disk, lock, or async wrappers directly";
    }
    if (outerKind == 15u) {
        if (innerKind == 11u || innerKind == 12u || innerKind == 13u || innerKind == 3u || innerKind == 4u || innerKind == 14u) {
            return nullptr;
        }
        return "try<T> cannot wrap concurrent, async, or nested try<T> wrappers (prefer future<try<T>> or sync<try<T>>)";
    }
    return nullptr;
}

/**
 * Recursively validates wrapper payload and nesting laws for outerName<innerRaw>.
 * @param sc           active checker scope
 * @param outerName    outer wrapper name
 * @param outerKind    outer wrapper ID (1..14)
 * @param innerRaw     inner generic argument string (may be mangled nested wrapper)
 * @param inHardware   true when inside virtual<...> or paged<...> (forbids non-POD leaves)
 * @param line         source line
 * @param col          source column
 */
static fn VexCheck_validateWrapperPayload(VexScope *sc, VexStr outerName, u32 outerKind,
                                          VexStr innerRaw, bool inHardware, u32 line, u32 col)
{
    if (innerRaw.len == 0u) {
        return;
    }
    if (VexStr_equalsC(innerRaw, "fn") || VexStr_equalsC(innerRaw, "void")) {
        if (outerKind == 14u) {
            vex_err_generic_bound_array_cannot_hold_elements(
                (*sc).filename, (u32)(line), (u32)(col),
                VexStr_fromParts(innerRaw.data, (bytes)((i32) innerRaw.len)),
                VexStr_fromParts(innerRaw.data, (bytes)((i32) innerRaw.len)));
        } else if (outerKind == 3u) {
            vex_err_generic_bound_virtual_cannot_store_gpu_vram(
                (*sc).filename, (u32)(line), (u32)(col),
                VexStr_fromParts(innerRaw.data, (bytes)((i32) innerRaw.len)),
                VexStr_fromParts(innerRaw.data, (bytes)((i32) innerRaw.len)));
        } else if (outerKind == 6u) {
            vex_err_generic_bound_mail_cannot_store_triple_buffered(
                (*sc).filename, (u32)(line), (u32)(col),
                VexStr_fromParts(innerRaw.data, (bytes)((i32) innerRaw.len)),
                VexStr_fromParts(innerRaw.data, (bytes)((i32) innerRaw.len)));
        } else {
            vex_err_generic_bound_wrapper_void_payload(
                (*sc).filename, (u32)(line), (u32)(col),
                VexStr_fromParts(outerName.data, (bytes)((i32) outerName.len)),
                VexStr_fromParts(innerRaw.data, (bytes)((i32) innerRaw.len)));
        }
        (*sc).hadError = true;
        return;
    }

    VexStr innerHead;
    VexStr innerTail;
    memset(&innerHead, 0, sizeof(VexStr));
    memset(&innerTail, 0, sizeof(VexStr));
    u32 innerKind = VexCheck_splitMangledWrapper(sc, innerRaw, &innerHead, &innerTail);

    if (outerKind == 8u) {
        bool isAtomicArray = (innerKind == 14u);
        bool okScalar = VexCheck_isScalarAtomicType(innerRaw, false) ||
                        ((*sc).currentFile && VexCheck_isClassGenericParam((*sc).currentFile, innerRaw));
        if (!okScalar && !isAtomicArray) {
            vex_err_generic_bound_atomic_requires_lock_free_scalar(
                (*sc).filename, (u32)(line), (u32)(col),
                VexStr_fromParts(innerRaw.data, (bytes)((i32) innerRaw.len)));
            (*sc).hadError = true;
            return;
        }
        if (isAtomicArray && innerTail.len > 0u) {
            VexCheck_validateWrapperPayload(sc, innerHead, innerKind, innerTail, false, line, col);
        }
        return;
    }

    if (outerKind == 4u) {
        bool isGenericParam = (*sc).currentFile && VexCheck_isClassGenericParam((*sc).currentFile, innerRaw);
        bool isSlicePayload = innerRaw.len >= 2u &&
                              innerRaw.data[innerRaw.len - 2u] == '[' &&
                              innerRaw.data[innerRaw.len - 1u] == ']';
        bool isStringPayload = VexStr_equalsC(innerRaw, "string");
        if (!isGenericParam && innerKind != 14u && !isSlicePayload && !isStringPayload) {
            vex_err_generic_bound_paged_requires_array_payload(
                (*sc).filename, (u32)(line), (u32)(col),
                VexStr_fromParts(innerRaw.data, (bytes)((i32) innerRaw.len)));
            (*sc).hadError = true;
            return;
        }
    }

    if (innerKind != 0u) {
        if (outerKind == innerKind && outerKind != 14u) {
            vex_err_generic_bound_wrapper_self_nesting(
                (*sc).filename, (u32)(line), (u32)(col),
                VexStr_fromParts(outerName.data, (bytes)((i32) outerName.len)),
                VexStr_fromParts(innerRaw.data, (bytes)((i32) innerRaw.len)));
            (*sc).hadError = true;
            return;
        }
        if (inHardware && innerKind != 14u) {
            vex_err_generic_bound_wrapper_nesting_forbidden(
                (*sc).filename, (u32)(line), (u32)(col),
                VexStr_fromParts(outerName.data, (bytes)((i32) outerName.len)),
                VexStr_fromParts(innerRaw.data, (bytes)((i32) innerRaw.len)),
                "GPU virtual<T> and disk paged<T> payloads can only hold POD elements");
            (*sc).hadError = true;
            return;
        }
        string reason = VexCheck_wrapperPairReason(outerKind, innerKind);
        if (reason) {
            vex_err_generic_bound_wrapper_nesting_forbidden(
                (*sc).filename, (u32)(line), (u32)(col),
                VexStr_fromParts(outerName.data, (bytes)((i32) outerName.len)),
                VexStr_fromParts(innerRaw.data, (bytes)((i32) innerRaw.len)),
                reason);
            (*sc).hadError = true;
            return;
        }
        if (innerTail.len > 0u) {
            bool nextHw = inHardware || outerKind == 3u || outerKind == 4u;
            VexCheck_validateWrapperPayload(sc, innerHead, innerKind, innerTail, nextHw, line, col);
        }
        return;
    }

    if (outerKind == 3u || inHardware) {
        readonly VexFile *innerCls = VexCheck_findClass((*sc).files, (*sc).fileCount, innerRaw);
        if (innerCls && !(*innerCls).isPrimitive && !(*innerCls).isScalar) {
            vex_err_generic_bound_virtual_cannot_store_cpu_heap(
                (*sc).filename, (u32)(line), (u32)(col),
                VexStr_fromParts(innerRaw.data, (bytes)((i32) innerRaw.len)));
            (*sc).hadError = true;
        }
    }
}

fn VexCheck_checkGenericBounds(VexScope *sc, VexStr typeName, const VexStr *genericArgs,
                                      bytes genericArgCount, u32 line, u32 col)
{
    if (genericArgCount == 0u || !genericArgs || typeName.len == 0u) {
        return;
    }
    for (bytes g = 0u; g < genericArgCount; g++) {
        if (VexStr_equalsC(genericArgs[g], "any") || VexStr_equalsC(genericArgs[g], "any[]")) {
            vex_err_generic_any_opaque_pointer_not_concrete((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(typeName.data, (bytes)((i32) typeName.len)));
            (*sc).hadError = true;
            return;
        }
    }
    if (VexCheck_isTryType(typeName)) {
        if (genericArgCount != 1u) {
            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)(line), (u32)(col),
                    "%s:%u:%u: error: [WRAPPER-INVALID]: try<T> requires exactly 1 type argument (got %zu)\n",
                    (*sc).filename, (u32)(line), (u32)(col), genericArgCount);
            (*sc).hadError = true;
        }
    }
    if (VexCheck_isCoexistType(typeName)) {
        if (genericArgCount < 2u) {
            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)(line), (u32)(col),
                    "%s:%u:%u: error: [COEXIST-ARITY]: coexist<T...> requires at least 2 distinct type arms (got %zu)\n",
                    (*sc).filename, (u32)(line), (u32)(col), genericArgCount);
            (*sc).hadError = true;
        }
        for (bytes i = 0u; i < genericArgCount; i++) {
            for (bytes j = i + 1u; j < genericArgCount; j++) {
                if (VexStr_equals(genericArgs[i], genericArgs[j]) ||
                    Primitive_areEquivalent(genericArgs[i], genericArgs[j])) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)(line), (u32)(col),
                            "%s:%u:%u: error: [COEXIST-DUP]: duplicate type '%.*s' in coexist<...>\n",
                            (*sc).filename, (u32)(line), (u32)(col),
                            (i32) genericArgs[j].len, genericArgs[j].data);
                    (*sc).hadError = true;
                }
            }
        }
    }
    readonly VexFile *targetCls = VexCheck_findClass((*sc).files, (*sc).fileCount, typeName);
    if (targetCls && (*targetCls).genericParamBounds) {
        for (bytes g = 0u; g < genericArgCount; g++) {
            bytes pidx = g < (*targetCls).genericParamCount
                             ? g
                             : ((*targetCls).hasVariadicGeneric && (*targetCls).genericParamCount > 0u
                                    ? (*targetCls).genericParamCount - 1u
                                    : (*targetCls).genericParamCount);
            if (pidx < (*targetCls).genericParamCount) {
                VexGenericBound bound = (*targetCls).genericParamBounds[pidx];
                if (bound != VEX_GBOUND_NONE) {
                    VexStr argBase = genericArgs[g];
                    bool argIsSlice = false;
                    if (argBase.len >= 2u && argBase.data[argBase.len - 2u] == '[' && argBase.data[argBase.len - 1u] == ']') {
                        argBase.len = argBase.len - 2u;
                        argIsSlice = true;
                    }
                    if (bound == VEX_GBOUND_HANDLE) {
                        if (!VexCheck_isHandleType(sc, argBase, argIsSlice)) {
                            vex_err_handle_generic_parameter_requires_owned_handle((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts((*targetCls).genericParams[pidx].data, (bytes)((i32) (*targetCls).genericParams[pidx].len)), VexStr_fromParts((*targetCls).className.data, (bytes)((i32) (*targetCls).className.len)), VexStr_fromParts(genericArgs[g].data, (bytes)((i32) genericArgs[g].len)));
                            (*sc).hadError = true;
                        }
                    } else if (bound == VEX_GBOUND_PRIMITIVE) {
                        if (!VexCheck_isPrimitiveType(sc, argBase, argIsSlice)) {
                            vex_err_primitive_generic_parameter_requires_primitive((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts((*targetCls).genericParams[pidx].data, (bytes)((i32) (*targetCls).genericParams[pidx].len)), VexStr_fromParts((*targetCls).className.data, (bytes)((i32) (*targetCls).className.len)), VexStr_fromParts(genericArgs[g].data, (bytes)((i32) genericArgs[g].len)));
                            (*sc).hadError = true;
                        }
                    } else if (bound == VEX_GBOUND_SCALAR) {
                        bool isMathGeneric = VexStr_equalsC((*targetCls).className, "Vec2") ||
                                             VexStr_equalsC((*targetCls).className, "Vec3") ||
                                             VexStr_equalsC((*targetCls).className, "Vec4") ||
                                             VexStr_equalsC((*targetCls).className, "Mat2") ||
                                             VexStr_equalsC((*targetCls).className, "Mat3") ||
                                             VexStr_equalsC((*targetCls).className, "Mat4") ||
                                             VexStr_equalsC((*targetCls).className, "Rect");
                        if (isMathGeneric) {
                            bool okNum = !argIsSlice && vex_prim_is_numeric_scalar(argBase);
                            if (!okNum && !argIsSlice && (*sc).currentFile) {
                                for (bytes cg = 0u; cg < (*(*sc).currentFile).genericParamCount; cg++) {
                                    if (VexStr_equals((*(*sc).currentFile).genericParams[cg], argBase) &&
                                        (*(*sc).currentFile).genericParamBounds &&
                                        (*(*sc).currentFile).genericParamBounds[cg] == VEX_GBOUND_SCALAR) {
                                        okNum = true;
                                        break;
                                    }
                                }
                            }
                            if (!okNum) {
                                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)(line), (u32)(col),
                                        "%s:%u:%u: error: [GENERIC-BOUND]: numeric #scalar generic parameter '%.*s' of '%.*s' requires a numeric scalar type (int, float, or fix), not '%.*s'\n",
                                        (*sc).filename, (u32)(line), (u32)(col),
                                        (i32) (*targetCls).genericParams[pidx].len, (*targetCls).genericParams[pidx].data,
                                        (i32) (*targetCls).className.len, (*targetCls).className.data,
                                        (i32) genericArgs[g].len, genericArgs[g].data);
                                (*sc).hadError = true;
                            }
                        } else if (!VexCheck_isScalarType(sc, argBase, argIsSlice)) {
                            vex_err_scalar_generic_parameter_requires_scalar((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts((*targetCls).genericParams[pidx].data, (bytes)((i32) (*targetCls).genericParams[pidx].len)), VexStr_fromParts((*targetCls).className.data, (bytes)((i32) (*targetCls).className.len)), VexStr_fromParts(genericArgs[g].data, (bytes)((i32) genericArgs[g].len)));
                            (*sc).hadError = true;
                        }
                    }
                }
            }
        }
    }
    u32 outerWrapperKind = VexCheck_wrapperKind(typeName);
    if (outerWrapperKind != 0u) {
        for (bytes g = 0u; g < genericArgCount; g++) {
            VexCheck_validateWrapperPayload(sc, typeName, outerWrapperKind, genericArgs[g],
                                            outerWrapperKind == 3u || outerWrapperKind == 4u,
                                            line, col);
        }
    }
}

fn VexCheck_checkCast(VexScope *sc, VexStr dstTy, bool dstSlice, VexInferredType src, u32 line, u32 col)
{
    if (!src.isKnown || dstTy.len == 0u) {
        return;
    }
    if (VexStr_equalsC(dstTy, "any") || VexStr_equalsC(src.name, "any") ||
        VexStr_equalsC(src.name, "null") || VexStr_equalsC(src.name, "empty_block")) {
        return;
    }
    if (dstSlice != src.isSlice) {
        vex_err_cast_cannot_cast((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(src.name.data, (bytes)((i32) src.name.len)), src.isSlice ? "[]" : "", VexStr_fromParts(dstTy.data, (bytes)((i32) dstTy.len)), dstSlice ? "[]" : "");
        (*sc).hadError = true;
        return;
    }
    if (dstSlice && src.isSlice) {
        return;
    }
    bool dstStr = VexStr_equalsC(dstTy, "string");
    bool srcStr = VexStr_equalsC(src.name, "string");
    bool dstVarUtf = vex_prim_is_varutf(dstTy, nullptr, nullptr);
    bool srcVarUtf = vex_prim_is_varutf(src.name, nullptr, nullptr);
    if (dstStr && srcVarUtf) {
        if ((*sc).inHotcode && vex_prim_is_varutf16(src.name, nullptr)) {
            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)(line), (u32)(col),
                              "[HOTCODE] cannot transcode varutf16 to string inside #hotcode (cold allocation)");
            (*sc).hadError = true;
        }
        return;
    }
    if (srcStr && dstVarUtf) {
        return;
    }
    if (dstStr != srcStr) {
        vex_err_cast_cannot_cast_file_line_col((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(src.name.data, (bytes)((i32) src.name.len)), VexStr_fromParts(dstTy.data, (bytes)((i32) dstTy.len)));
        (*sc).hadError = true;
        return;
    }
    if (vex_prim_is_bits(dstTy) || vex_prim_is_bits(src.name)) {
        if (vex_prim_is_bits(dstTy)) {
            if (VexStr_equalsC(src.name, "int_lit")) {
                return;
            }
            if (VexStr_equalsC(src.name, "float_lit")) {
                if (VexStr_equalsC(dstTy, "bit16") || VexStr_equalsC(dstTy, "bit32") ||
                    VexStr_equalsC(dstTy, "bit64")) {
                    return;
                }
                vex_err_cast_cannot_cast_file_line_col((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(src.name.data, (bytes)((i32) src.name.len)), VexStr_fromParts(dstTy.data, (bytes)((i32) dstTy.len)));
                (*sc).hadError = true;
                return;
            }
            u32 dlw = VexCheck_bitLaneWidth(dstTy);
            if (dlw > 0u && dlw < 8u) {
                if (VexCheck_isIntType(src.name) || VexStr_equalsC(src.name, "bool") ||
                    VexStr_equalsC(src.name, "utf8") || vex_prim_is_bits(src.name)) {
                    return;
                }
            }
            bytes dw = Primitive_byteSize(dstTy);
            bytes sw = VexCheck_bitCastByteSize(sc, src.name);
            if (dw == 0u || sw != dw) {
                vex_err_cast_cannot_cast_file_line_col((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(src.name.data, (bytes)((i32) src.name.len)), VexStr_fromParts(dstTy.data, (bytes)((i32) dstTy.len)));
                (*sc).hadError = true;
            }
            return;
        }
        u32 slw = VexCheck_bitLaneWidth(src.name);
        if (slw > 0u && slw < 8u) {
            if (VexCheck_isIntType(dstTy) || VexStr_equalsC(dstTy, "bool") ||
                VexStr_equalsC(dstTy, "utf8") || vex_prim_is_bits(dstTy)) {
                return;
            }
        }
        bytes sw = Primitive_byteSize(src.name);
        bytes dw = VexCheck_bitCastByteSize(sc, dstTy);
        if (sw == 0u || dw != sw) {
            vex_err_cast_cannot_cast_file_line_col((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(src.name.data, (bytes)((i32) src.name.len)), VexStr_fromParts(dstTy.data, (bytes)((i32) dstTy.len)));
            (*sc).hadError = true;
        }
        return;
    }
    bool dstCls = VexCheck_isClassTypeName(sc, dstTy);
    bool srcCls = VexCheck_isClassTypeName(sc, src.name);
    if (dstCls || srcCls) {
        if (!dstCls || !srcCls ||
            (!VexCheck_isSubclassOf(sc, src.name, dstTy) && !VexCheck_isSubclassOf(sc, dstTy, src.name))) {
            vex_err_cast_cannot_cast_unrelated_type((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(src.name.data, (bytes)((i32) src.name.len)), VexStr_fromParts(dstTy.data, (bytes)((i32) dstTy.len)));
            (*sc).hadError = true;
        }
        return;
    }
}

fn VexCheck_checkUnaryOp(VexScope *sc, readonly VexExpr *e)
{
    VexInferredType ot = VexCheck_inferType(sc, (*e).as.unary.operand);
    if (!ot.isKnown) {
        return;
    }
    VexTokenKind op = (*e).as.unary.op;
    if (op == VEX_TOK_TILDE) {
        bool ok = !ot.isSlice && (VexCheck_isIntType(ot.name) || vex_prim_is_fixed(ot.name) ||
                                  VexStr_equalsC(ot.name, "int_lit") ||
                                  VexCheck_isPrimWrapperType(sc, ot.name));
        if (!ok) {
            vex_err_op_bitwise_requires_integer_operand_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(ot.name.data, (bytes)((i32) ot.name.len)), ot.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
    } else if (op == VEX_TOK_MINUS || op == VEX_TOK_PLUS ||
               op == VEX_TOK_PLUS_PLUS || op == VEX_TOK_MINUS_MINUS) {
        bool ok = !ot.isSlice && (VexCheck_isNumericType(ot.name) || VexCheck_isVecType(ot.name) ||
                                  VexCheck_isPrimWrapperType(sc, ot.name));
        if (!ok) {
            vex_err_op_unary_requires_numeric_operand_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(ot.name.data, (bytes)((i32) ot.name.len)), ot.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
    }
}

fn VexCheck_checkBinaryOp(VexScope *sc, readonly VexExpr *e)
{
    VexTokenKind op = (*e).as.binary.op;
    VexInferredType lt = VexCheck_inferType(sc, (*e).as.binary.left);
    VexInferredType rt = VexCheck_inferType(sc, (*e).as.binary.right);

    if (op == VEX_TOK_SLASH || op == VEX_TOK_PERCENT) {
        i64 rhsInt = 0;
        if (VexCheck_evalConstInt((*e).as.binary.right, &rhsInt) && rhsInt == 0) {
            vex_err_div_zero_division_modulo_constant_zero((*sc).filename, (u32)((*e).line), (u32)((*e).col));
            (*sc).hadError = true;
        } else if (op == VEX_TOK_SLASH && VexCheck_evalConstFloatZero((*e).as.binary.right)) {
            if (VexCheck_evalConstFloatZero((*e).as.binary.left) ||
                (VexCheck_evalConstInt((*e).as.binary.left, &rhsInt) && rhsInt == 0)) {
                vex_err_float_nan_n_0_0_0_0_produces((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                (*sc).hadError = true;
            } else {
                vex_err_div_zero_floating_point_division_constant_0((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                (*sc).hadError = true;
            }
        }
    }
    if (op == VEX_TOK_STAR_STAR) {
        i64 baseInt = 0;
        i64 expInt = 0;
        if (VexCheck_evalConstInt((*e).as.binary.left, &baseInt)) {
            if (baseInt < 0 && (*e).as.binary.right && (*(*e).as.binary.right).kind == VEX_EXPR_FLOAT) {
                vex_err_float_nan_negative_base_fractional_exponent_produces((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                (*sc).hadError = true;
            } else if (VexCheck_evalConstInt((*e).as.binary.right, &expInt) && expInt >= 0) {
                bool powOvf = false;
                if (expInt > 63 && (baseInt > 1 || baseInt < -1)) {
                    powOvf = true;
                } else if (baseInt != 0 && baseInt != 1 && baseInt != -1) {
                    i64 acc = 1;
                    for (i64 k = 0; k < expInt; k++) {
                        if (__builtin_mul_overflow(acc, baseInt, &acc)) {
                            powOvf = true;
                            break;
                        }
                    }
                }
                if (powOvf) {
                    vex_err_op_pow_constant_exponentiation_overflows_64_bit((*sc).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) baseInt), (i64)((long long) expInt));
                    (*sc).hadError = true;
                }
            }
        }
    }

    if (op == VEX_TOK_SHL || op == VEX_TOK_SHR) {
        i64 shAmt = 0;
        if (VexCheck_evalConstInt((*e).as.binary.right, &shAmt)) {
            u32 width = (lt.isKnown && !lt.isSlice) ? VexCheck_intBitWidth(lt.name) : 64u;
            if (width == 0u) {
                width = 64u;
            }
            if (shAmt < 0 || (u64) shAmt >= (u64) width) {
                vex_err_shift_shift_count_out_range_bit((*sc).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) shAmt), (u32)(width));
                (*sc).hadError = true;
            }
        }
    }

    if (op == VEX_TOK_PLUS || op == VEX_TOK_MINUS || op == VEX_TOK_STAR) {
        i64 lval = 0;
        i64 rval = 0;
        if (VexCheck_evalConstInt((*e).as.binary.left, &lval) &&
            VexCheck_evalConstInt((*e).as.binary.right, &rval)) {
            i64 out = 0;
            bool ovf = false;
            if (op == VEX_TOK_PLUS) {
                ovf = __builtin_add_overflow(lval, rval, &out);
            } else if (op == VEX_TOK_MINUS) {
                ovf = __builtin_sub_overflow(lval, rval, &out);
            } else {
                ovf = __builtin_mul_overflow(lval, rval, &out);
            }
            if (ovf) {
                vex_err_overflow_constant_integer_arithmetic_overflows_64((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                (*sc).hadError = true;
            }
        }
    }
    bool warnedSelfCmp = false;
    if ((op == VEX_TOK_EQ || op == VEX_TOK_NEQ) &&
        (*e).as.binary.left && (*e).as.binary.right &&
        (*(*e).as.binary.left).kind == VEX_EXPR_IDENT &&
        (*(*e).as.binary.right).kind == VEX_EXPR_IDENT &&
        VexStr_equals((*(*e).as.binary.left).as.lit, (*(*e).as.binary.right).as.lit)) {
        vex_warn_w_num_004_tautological_self_comparison_nan_forbidden((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*(*e).as.binary.left).as.lit.data, (bytes)((i32) (*(*e).as.binary.left).as.lit.len)), op == VEX_TOK_EQ ? "==" : "!=", VexStr_fromParts((*(*e).as.binary.right).as.lit.data, (bytes)((i32) (*(*e).as.binary.right).as.lit.len)));
        warnedSelfCmp = true;
    }
    if (!warnedSelfCmp && (op == VEX_TOK_EQ || op == VEX_TOK_NEQ) &&
        ((lt.isKnown && !lt.isSlice && VexCheck_isFloatType(lt.name)) ||
         (rt.isKnown && !rt.isSlice && VexCheck_isFloatType(rt.name))) &&
        !VexCheck_evalConstFloatZero((*e).as.binary.left) &&
        !VexCheck_evalConstFloatZero((*e).as.binary.right)) {
        vex_warn_w_num_001_direct_comparison_floating_point_values((*sc).filename, (u32)((*e).line), (u32)((*e).col), op == VEX_TOK_EQ ? "==" : "!=");
    }
    if ((op == VEX_TOK_LT || op == VEX_TOK_GTE) && lt.isKnown && !lt.isSlice &&
        (VexStr_equalsC(lt.name, "u8") || VexStr_equalsC(lt.name, "u16") ||
         VexStr_equalsC(lt.name, "u32") || VexStr_equalsC(lt.name, "u64") ||
         VexStr_equalsC(lt.name, "u128") || VexStr_equalsC(lt.name, "bytes"))) {
        i64 rv = 0;
        if (VexCheck_evalConstInt((*e).as.binary.right, &rv) && rv == 0) {
            vex_warn_w_num_005_unsigned_comparison_0_always((*sc).filename, (u32)((*e).line), (u32)((*e).col), op == VEX_TOK_GTE ? "true" : "false");
        }
    }

    if (!lt.isKnown || !rt.isKnown) {
        return;
    }

    if (op == VEX_TOK_AMP || op == VEX_TOK_PIPE || op == VEX_TOK_CARET ||
        op == VEX_TOK_SHL || op == VEX_TOK_SHR) {
        bool lInt = !lt.isSlice && (VexCheck_isIntType(lt.name) || vex_prim_is_fixed(lt.name) || VexStr_equalsC(lt.name, "int_lit") || VexStr_equalsC(lt.name, "utf8") || VexStr_equalsC(lt.name, "rgba8") || VexCheck_isPrimWrapperType(sc, lt.name));
        bool rInt = !rt.isSlice && (VexCheck_isIntType(rt.name) || vex_prim_is_fixed(rt.name) || VexStr_equalsC(rt.name, "int_lit") || VexStr_equalsC(rt.name, "utf8") || VexStr_equalsC(rt.name, "rgba8") || VexCheck_isPrimWrapperType(sc, rt.name));
        if (!lInt || !rInt) {
            vex_err_op_bitwise_shift_operator_requires_integer((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
        return;
    }

    if (op == VEX_TOK_PERCENT) {
        bool lInt = !lt.isSlice && (VexCheck_isIntType(lt.name) || VexStr_equalsC(lt.name, "int_lit") || VexStr_equalsC(lt.name, "utf8") || VexCheck_isPrimWrapperType(sc, lt.name));
        bool rInt = !rt.isSlice && (VexCheck_isIntType(rt.name) || VexStr_equalsC(rt.name, "int_lit") || VexStr_equalsC(rt.name, "utf8") || VexCheck_isPrimWrapperType(sc, rt.name));
        if (!lInt || !rInt) {
            vex_err_op_modulo_requires_integer_operands_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
        return;
    }

    if (op == VEX_TOK_STAR_STAR) {
        bool lNum = !lt.isSlice && (VexCheck_isNumericType(lt.name) || VexCheck_isPrimWrapperType(sc, lt.name));
        bool rNum = !rt.isSlice && (VexCheck_isNumericType(rt.name) || VexCheck_isPrimWrapperType(sc, rt.name));
        if (!lNum || !rNum) {
            vex_err_op_pow_exponentiation_requires_numeric_operands_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
        return;
    }

    if (op == VEX_TOK_PLUS || op == VEX_TOK_MINUS || op == VEX_TOK_STAR ||
        op == VEX_TOK_SLASH) {
        char lKind = 0;
        char rKind = 0;
        u32 lDim = 0u;
        u32 rDim = 0u;
        VexStr lElem;
        VexStr rElem;
        lElem.data = nullptr; lElem.len = 0u;
        rElem.data = nullptr; rElem.len = 0u;
        bool lMath = !lt.isSlice && vex_prim_decode_math_type(lt.name, lt.genericArg, &lKind, &lDim, &lElem);
        bool rMath = !rt.isSlice && vex_prim_decode_math_type(rt.name, rt.genericArg, &rKind, &rDim, &rElem);
        if ((lMath && lKind == 'r') || (rMath && rKind == 'r')) {
            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                    "%s:%u:%u: error: [OP-RECT]: arithmetic operators are not supported on 'rect<T>'; use explicit methods (translate, scale, inset, expand, intersect, unite)\n",
                    (*sc).filename, (u32)((*e).line), (u32)((*e).col));
            (*sc).hadError = true;
            return;
        }
        bool lScalarParam = !lt.isSlice && (*sc).currentFile && VexCheck_isClassGenericParam((*sc).currentFile, lt.name) && VexCheck_isScalarType(sc, lt.name, false);
        bool rScalarParam = !rt.isSlice && (*sc).currentFile && VexCheck_isClassGenericParam((*sc).currentFile, rt.name) && VexCheck_isScalarType(sc, rt.name, false);
        if (lMath || rMath) {
            bool okMath = false;
            if (lMath && rMath) {
                bool sameElem = (lElem.len == 0u || rElem.len == 0u ||
                                 VexStr_equals(lElem, rElem) || Primitive_areEquivalent(lElem, rElem));
                if (lKind == 'v' && rKind == 'v') {
                    okMath = (lDim == rDim) && sameElem;
                } else if (lKind == 'm' && rKind == 'm') {
                    okMath = (lDim == rDim) && sameElem && (op != VEX_TOK_SLASH);
                } else if (lKind == 'm' && rKind == 'v') {
                    okMath = (lDim == rDim) && sameElem && (op == VEX_TOK_STAR);
                }
            } else if (lMath && !rt.isSlice && (VexCheck_isNumericType(rt.name) || VexCheck_isPrimWrapperType(sc, rt.name) || rScalarParam)) {
                bool elemMatch = rt.isLiteral || lElem.len == 0u ||
                                 VexStr_equals(lElem, rt.name) || Primitive_areEquivalent(lElem, rt.name) ||
                                 (vex_prim_is_fixed(lElem) && (vex_prim_is_int(rt.name) || vex_prim_is_float(rt.name)));
                if (lKind == 'v') {
                    okMath = elemMatch;
                } else if (lKind == 'm') {
                    okMath = elemMatch && (op == VEX_TOK_STAR || op == VEX_TOK_SLASH);
                }
            } else if (rMath && !lt.isSlice && (VexCheck_isNumericType(lt.name) || VexCheck_isPrimWrapperType(sc, lt.name) || lScalarParam)) {
                bool elemMatch = lt.isLiteral || rElem.len == 0u ||
                                 VexStr_equals(rElem, lt.name) || Primitive_areEquivalent(rElem, lt.name) ||
                                 (vex_prim_is_fixed(rElem) && (vex_prim_is_int(lt.name) || vex_prim_is_float(lt.name)));
                if (rKind == 'v') {
                    okMath = elemMatch;
                } else if (rKind == 'm') {
                    okMath = elemMatch && (op == VEX_TOK_STAR);
                }
            }
            if (!okMath) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                        "%s:%u:%u: error: [OP-MATH]: incompatible vector/matrix operands '%.*s%s%.*s%s' and '%.*s%s%.*s%s' (requires matching dimensions and scalar type; cast explicitly)\n",
                        (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                        (i32) lt.name.len, lt.name.data,
                        lt.genericArg.len > 0u ? "<" : "", (i32) lt.genericArg.len, lt.genericArg.len > 0u ? lt.genericArg.data : "", lt.genericArg.len > 0u ? ">" : "",
                        (i32) rt.name.len, rt.name.data,
                        rt.genericArg.len > 0u ? "<" : "", (i32) rt.genericArg.len, rt.genericArg.len > 0u ? rt.genericArg.data : "", rt.genericArg.len > 0u ? ">" : "");
                (*sc).hadError = true;
            }
            return;
        }
        bool lNum = !lt.isSlice && (VexCheck_isNumericType(lt.name) || VexCheck_isPrimWrapperType(sc, lt.name) || lScalarParam);
        bool rNum = !rt.isSlice && (VexCheck_isNumericType(rt.name) || VexCheck_isPrimWrapperType(sc, rt.name) || rScalarParam);
        if (!lNum || !rNum) {
            vex_err_op_arithmetic_operator_requires_numeric_operands((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
        return;
    }

    if (op == VEX_TOK_LT || op == VEX_TOK_LTE || op == VEX_TOK_GT || op == VEX_TOK_GTE) {
        bool lScalarParam = !lt.isSlice && (*sc).currentFile && VexCheck_isClassGenericParam((*sc).currentFile, lt.name) && VexCheck_isScalarType(sc, lt.name, false);
        bool rScalarParam = !rt.isSlice && (*sc).currentFile && VexCheck_isClassGenericParam((*sc).currentFile, rt.name) && VexCheck_isScalarType(sc, rt.name, false);
        bool lNum = !lt.isSlice && (VexCheck_isNumericType(lt.name) || VexCheck_isPrimWrapperType(sc, lt.name) || lScalarParam);
        bool rNum = !rt.isSlice && (VexCheck_isNumericType(rt.name) || VexCheck_isPrimWrapperType(sc, rt.name) || rScalarParam);
        if (!lNum || !rNum) {
            vex_err_op_relational_operator_requires_numeric_operands((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
        return;
    }

    if (op == VEX_TOK_EQ || op == VEX_TOK_NEQ) {
        if (VexStr_equalsC(lt.name, "null") || VexStr_equalsC(rt.name, "null") ||
            VexStr_equalsC(lt.name, "any") || VexStr_equalsC(rt.name, "any") ||
            (!lt.isSlice && VexCheck_isPrimWrapperType(sc, lt.name)) ||
            (!rt.isSlice && VexCheck_isPrimWrapperType(sc, rt.name))) {
            return;
        }
        if ((!lt.isSlice && vex_prim_is_bits(lt.name)) || (!rt.isSlice && vex_prim_is_bits(rt.name))) {
            bool sameBits = !lt.isSlice && !rt.isSlice && VexStr_equals(lt.name, rt.name);
            bool bitsAndIntLit = (!lt.isSlice && vex_prim_is_bits(lt.name) && VexStr_equalsC(rt.name, "int_lit")) ||
                                 (!rt.isSlice && vex_prim_is_bits(rt.name) && VexStr_equalsC(lt.name, "int_lit"));
            if (!sameBits && !bitsAndIntLit) {
                vex_err_op_cannot_compare((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
                (*sc).hadError = true;
            }
            return;
        }
        bool lEnum = !lt.isSlice && VexCheck_isEnumType(sc, lt.name);
        bool rEnum = !rt.isSlice && VexCheck_isEnumType(sc, rt.name);
        if (lEnum || rEnum) {
            if (!lEnum || !rEnum ||
                (!VexStr_equalsC(lt.name, "enum") && !VexStr_equalsC(rt.name, "enum") &&
                 !VexStr_equals(lt.name, rt.name))) {
                vex_err_enum_cannot_compare((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
                (*sc).hadError = true;
            }
            return;
        }
        bool lStrLike = !lt.isSlice && (VexStr_equalsC(lt.name, "string") || vex_prim_is_varutf8(lt.name, nullptr));
        bool rStrLike = !rt.isSlice && (VexStr_equalsC(rt.name, "string") || vex_prim_is_varutf8(rt.name, nullptr));
        if (lStrLike != rStrLike) {
            vex_err_op_cannot_compare((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
            return;
        }
        if ((VexStr_equalsC(lt.name, "bool") && !lt.isSlice) != (VexStr_equalsC(rt.name, "bool") && !rt.isSlice)) {
            vex_err_op_cannot_compare((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
            return;
        }
    }
}

struct VexCheckMutateCtx {
    readonly VexFile *cls;
    bool              mutated;
};

static bool VexCheck_isStateTarget(readonly VexFile *cls, readonly VexExpr *tgt)
{
    if (!tgt) {
        return false;
    }
    if ((*tgt).kind == VEX_EXPR_MEMBER && (*tgt).as.member.object &&
        (*(*tgt).as.member.object).kind == VEX_EXPR_SELF) {
        return true;
    }
    return (*tgt).kind == VEX_EXPR_IDENT && VexCheck_findModVar(cls, (*tgt).as.lit) != nullptr;
}

static bool VexCheck_onMutateExpr(readonly VexExpr *e, any ud)
{
    struct VexCheckMutateCtx *ctx = (struct VexCheckMutateCtx *) ud;
    if ((*e).kind == VEX_EXPR_POSTFIX && VexCheck_isStateTarget((*ctx).cls, (*e).as.postfix.operand)) {
        (*ctx).mutated = true;
        return false;
    }
    if ((*e).kind == VEX_EXPR_UNARY &&
        ((*e).as.unary.op == VEX_TOK_PLUS_PLUS || (*e).as.unary.op == VEX_TOK_MINUS_MINUS) &&
        VexCheck_isStateTarget((*ctx).cls, (*e).as.unary.operand)) {
        (*ctx).mutated = true;
        return false;
    }
    return true;
}

static bool VexCheck_onMutateStmt(readonly VexStmt *s, any ud)
{
    struct VexCheckMutateCtx *ctx = (struct VexCheckMutateCtx *) ud;
    if ((*s).kind == VEX_STMT_DECONSTRUCT) {
        (*ctx).mutated = true;
        return false;
    }
    if ((*s).kind == VEX_STMT_ASSIGN && VexCheck_isStateTarget((*ctx).cls, (*s).as.assign.target)) {
        (*ctx).mutated = true;
        return false;
    }
    return true;
}

bool VexCheck_stmtsMutatesState(readonly VexFile *cls, VexStmt *readonly *stmts, bytes count)
{
    struct VexCheckMutateCtx ctx = { cls, false };
    vex_ast_walk_stmts(stmts, count, VexCheck_onMutateExpr, VexCheck_onMutateStmt, &ctx);
    return ctx.mutated;
}

static bool VexCheck_exprAllocates(readonly VexFile *files, bytes fileCount,
                                   readonly VexFile *cls, readonly VexExpr *e, u32 depth)
{
    if (!e || depth > 8u) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_INDEX:
            if ((*e).as.index.object && (*(*e).as.index.object).kind == VEX_EXPR_IDENT &&
                (VexCheck_isBuiltinTypeName(files, fileCount, (*(*e).as.index.object).as.lit) ||
                 VexCheck_findClass(files, fileCount, (*(*e).as.index.object).as.lit) != nullptr)) {
                return true;
            }
            return VexCheck_exprAllocates(files, fileCount, cls, (*e).as.index.object, depth) ||
                   VexCheck_exprAllocates(files, fileCount, cls, (*e).as.index.index, depth);
        case VEX_EXPR_CALL:
            if ((*e).as.call.callee) {
                readonly VexExpr *cal = (*e).as.call.callee;
                if ((*cal).kind == VEX_EXPR_IDENT) {
                    if (VexStr_equalsC((*cal).as.lit, "String")) {
                        return true;
                    }
                    readonly VexFile *tc = VexCheck_findClass(files, fileCount, (*cal).as.lit);
                    if (tc && !(*tc).isPrimitive && !(*tc).isScalar) {
                        readonly VexFile *hc = tc;
                        for (u32 hd = 0u; hc && hd < 16u; hd++) {
                            if ((*hc).hasStruct) {
                                return true;
                            }
                            hc = (*hc).parentName.len > 0u ? VexCheck_findClass(files, fileCount, (*hc).parentName) : nullptr;
                        }
                    }
                    if (cls) {
                        readonly VexMethod *sm = VexCheck_findMethod(cls, (*cal).as.lit);
                        if (sm && !(*sm).isIntrinsic && !(*sm).isAbstract &&
                            VexCheck_stmtsAllocate(files, fileCount, cls, (*sm).body, (*sm).bodyCount, depth + 1u)) {
                            return true;
                        }
                    }
                } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                           (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
                    VexStr cn = (*(*cal).as.member.object).as.lit;
                    VexStr mn = (*cal).as.member.field;
                    if ((VexStr_equalsC(cn, "Console") &&
                         (VexStr_equalsC(mn, "print") || VexStr_equalsC(mn, "cprint") ||
                          VexStr_equalsC(mn, "cwrite") || VexStr_equalsC(mn, "throw") ||
                          VexStr_equalsC(mn, "readLine"))) ||
                        (VexStr_equalsC(cn, "Array") && (VexStr_equalsC(mn, "copy") || VexStr_equalsC(mn, "filter"))) ||
                        (VexStr_equalsC(cn, "String") && VexStr_equalsC(mn, "parse")) ||
                        (VexStr_equalsC(cn, "UTF8") && (VexStr_equalsC(mn, "fromString") || VexStr_equalsC(mn, "toString")))) {
                        return true;
                    }
                    readonly VexFile *tc = VexCheck_findClass(files, fileCount, cn);
                    if (tc) {
                        readonly VexMethod *tm = VexCheck_findMethod(tc, mn);
                        if (tm && !(*tm).isIntrinsic && !(*tm).isAbstract &&
                            VexCheck_stmtsAllocate(files, fileCount, tc, (*tm).body, (*tm).bodyCount, depth + 1u)) {
                            return true;
                        }
                    }
                }
            }
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (VexCheck_exprAllocates(files, fileCount, cls, (*e).as.call.args[i], depth)) {
                    return true;
                }
            }
            return false;
        case VEX_EXPR_BINARY:
            return VexCheck_exprAllocates(files, fileCount, cls, (*e).as.binary.left, depth) ||
                   VexCheck_exprAllocates(files, fileCount, cls, (*e).as.binary.right, depth);
        case VEX_EXPR_UNARY:
            return VexCheck_exprAllocates(files, fileCount, cls, (*e).as.unary.operand, depth);
        case VEX_EXPR_CAST:
            return VexCheck_exprAllocates(files, fileCount, cls, (*e).as.cast.operand, depth);
        case VEX_EXPR_TERNARY:
            return VexCheck_exprAllocates(files, fileCount, cls, (*e).as.ternary.cond, depth) ||
                   VexCheck_exprAllocates(files, fileCount, cls, (*e).as.ternary.thenExpr, depth) ||
                   VexCheck_exprAllocates(files, fileCount, cls, (*e).as.ternary.elseExpr, depth);
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                if (VexCheck_exprAllocates(files, fileCount, cls, (*e).as.viewLit.items[i], depth)) {
                    return true;
                }
            }
            return false;
        default:
            return false;
    }
}

bool VexCheck_stmtsAllocate(readonly VexFile *files, bytes fileCount,
                                   readonly VexFile *cls, VexStmt *readonly *stmts, bytes count, u32 depth)
{
    if (depth > 8u) {
        return false;
    }
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL:
                if (VexCheck_exprAllocates(files, fileCount, cls, (*s).as.varDecl.init, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_ASSIGN:
                if (VexCheck_exprAllocates(files, fileCount, cls, (*s).as.assign.value, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_RETURN:
                if (VexCheck_exprAllocates(files, fileCount, cls, (*s).as.ret.value, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_EXPR:
                if (VexCheck_exprAllocates(files, fileCount, cls, (*s).as.exprStmt.expr, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_IF:
                if (VexCheck_stmtsAllocate(files, fileCount, cls, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, depth) ||
                    VexCheck_stmtsAllocate(files, fileCount, cls, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_WHILE:
                if (VexCheck_stmtsAllocate(files, fileCount, cls, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_C:
                if (VexCheck_stmtsAllocate(files, fileCount, cls, (*s).as.forC.body, (*s).as.forC.bodyCount, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_IN:
                if (VexCheck_stmtsAllocate(files, fileCount, cls, (*s).as.forIn.body, (*s).as.forIn.bodyCount, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_SWITCH:
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    if ((*s).as.switchStmt.cases[c].guard &&
                        VexCheck_exprAllocates(files, fileCount, cls, (*s).as.switchStmt.cases[c].guard, depth)) {
                        return true;
                    }
                    if (VexCheck_stmtsAllocate(files, fileCount, cls, (*s).as.switchStmt.cases[c].body,
                                               (*s).as.switchStmt.cases[c].bodyCount, depth)) {
                        return true;
                    }
                }
                break;
            default:
                break;
        }
    }
    return false;
}

static bool VexCheck_exprCallsCold(readonly VexFile *files, bytes fileCount,
                                   readonly VexFile *cls, readonly VexExpr *e, u32 depth)
{
    if (!e || depth > 8u) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_CALL: {
            if ((*e).as.call.callee) {
                readonly VexExpr *cal = (*e).as.call.callee;
                if ((*cal).kind == VEX_EXPR_IDENT) {
                    VexStr name = (*cal).as.lit;
                    readonly VexMethod *sm = VexCheck_findMethod(cls, name);
                    if (sm) {
                        if ((*cls).isColdcode || (*sm).isColdcode) {
                            return true;
                        }
                        if (!(*sm).isHotcode && !(*sm).isIntrinsic && !(*sm).isAbstract &&
                            VexCheck_stmtsCallCold(files, fileCount, cls, (*sm).body, (*sm).bodyCount, depth + 1u)) {
                            return true;
                        }
                    }
                } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
                    readonly VexExpr *obj = (*cal).as.member.object;
                    VexStr mn = (*cal).as.member.field;
                    if ((*obj).kind == VEX_EXPR_IDENT) {
                        VexStr cn = (*obj).as.lit;
                        if (VexStr_equalsC(cn, "Relational")) {
                            return true;
                        }
                        readonly VexFile *tc = VexCheck_findClass(files, fileCount, cn);
                        if (tc) {
                            if ((*tc).isColdcode) {
                                return true;
                            }
                            readonly VexMethod *tm = VexCheck_findMethod(tc, mn);
                            if (tm) {
                                if ((*tm).isColdcode) {
                                    return true;
                                }
                                if (!(*tm).isHotcode && !(*tm).isIntrinsic && !(*tm).isAbstract &&
                                    VexCheck_stmtsCallCold(files, fileCount, tc, (*tm).body, (*tm).bodyCount, depth + 1u)) {
                                    return true;
                                }
                            }
                        }
                    }
                    if (VexCheck_exprCallsCold(files, fileCount, cls, obj, depth)) {
                        return true;
                    }
                }
            }
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (VexCheck_exprCallsCold(files, fileCount, cls, (*e).as.call.args[i], depth)) {
                    return true;
                }
            }
            return false;
        }
        case VEX_EXPR_BINARY:
            return VexCheck_exprCallsCold(files, fileCount, cls, (*e).as.binary.left, depth) ||
                   VexCheck_exprCallsCold(files, fileCount, cls, (*e).as.binary.right, depth);
        case VEX_EXPR_UNARY:
            return VexCheck_exprCallsCold(files, fileCount, cls, (*e).as.unary.operand, depth);
        case VEX_EXPR_CAST:
            return VexCheck_exprCallsCold(files, fileCount, cls, (*e).as.cast.operand, depth);
        case VEX_EXPR_TERNARY:
            return VexCheck_exprCallsCold(files, fileCount, cls, (*e).as.ternary.cond, depth) ||
                   VexCheck_exprCallsCold(files, fileCount, cls, (*e).as.ternary.thenExpr, depth) ||
                   VexCheck_exprCallsCold(files, fileCount, cls, (*e).as.ternary.elseExpr, depth);
        case VEX_EXPR_INDEX:
            return VexCheck_exprCallsCold(files, fileCount, cls, (*e).as.index.object, depth) ||
                   VexCheck_exprCallsCold(files, fileCount, cls, (*e).as.index.index, depth);
        case VEX_EXPR_MEMBER:
            return VexCheck_exprCallsCold(files, fileCount, cls, (*e).as.member.object, depth);
        default:
            return false;
    }
}

bool VexCheck_stmtsCallCold(readonly VexFile *files, bytes fileCount,
                                   readonly VexFile *cls, VexStmt *readonly *stmts, bytes count, u32 depth)
{
    if (depth > 8u) {
        return false;
    }
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL:
                if (VexCheck_exprCallsCold(files, fileCount, cls, (*s).as.varDecl.init, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_ASSIGN:
                if (VexCheck_exprCallsCold(files, fileCount, cls, (*s).as.assign.value, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_RETURN:
                if (VexCheck_exprCallsCold(files, fileCount, cls, (*s).as.ret.value, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_EXPR:
                if (VexCheck_exprCallsCold(files, fileCount, cls, (*s).as.exprStmt.expr, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_IF:
                if (VexCheck_stmtsCallCold(files, fileCount, cls, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, depth) ||
                    VexCheck_stmtsCallCold(files, fileCount, cls, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_WHILE:
                if (VexCheck_stmtsCallCold(files, fileCount, cls, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_C:
                if (VexCheck_stmtsCallCold(files, fileCount, cls, (*s).as.forC.body, (*s).as.forC.bodyCount, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_IN:
                if (VexCheck_stmtsCallCold(files, fileCount, cls, (*s).as.forIn.body, (*s).as.forIn.bodyCount, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_SWITCH:
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    if ((*s).as.switchStmt.cases[c].guard &&
                        VexCheck_exprCallsCold(files, fileCount, cls, (*s).as.switchStmt.cases[c].guard, depth)) {
                        return true;
                    }
                    if (VexCheck_stmtsCallCold(files, fileCount, cls, (*s).as.switchStmt.cases[c].body,
                                               (*s).as.switchStmt.cases[c].bodyCount, depth)) {
                        return true;
                    }
                }
                break;
            default:
                break;
        }
    }
    return false;
}



readonly VexMethod *VexCheck_findConstructOverload(readonly VexFile *cls, bytes argCount, bool *hasAnyCtor)
{
    if (hasAnyCtor) {
        *hasAnyCtor = false;
    }
    if (!cls) {
        return nullptr;
    }
    readonly VexMethod *variadicMatch = nullptr;
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if ((*m).isConstruct) {
            if (hasAnyCtor) {
                *hasAnyCtor = true;
            }
            if (!(*m).isVariadic && (*m).paramCount == argCount) {
                return m;
            }
            if ((*m).isVariadic && (*m).paramCount > 0u && argCount + 1u >= (*m).paramCount && !variadicMatch) {
                variadicMatch = m;
            }
        }
    }
    return variadicMatch;
}

