#include "overseer/overseer.h"
#include "instance/instance.h"

#include <ctype.h>

static bool VexOverseer_isReservedPrimitive(VexStr name)
{
    return Primitive_find(name) != nullptr || VexStr_equalsC(name, "enum");
}

static bool VexOverseer_isReservedIdent(VexStr name)
{
    return VexOverseer_isReservedPrimitive(name) ||
           VexStr_equalsC(name, "true") ||
           VexStr_equalsC(name, "false") ||
           VexStr_equalsC(name, "null") ||
           VexStr_equalsC(name, "deconstruct");
}

static bool VexOverseer_isIntType(VexStr ty)
{
    return vex_prim_is_int(ty);
}

static bool VexOverseer_isFloatType(VexStr ty)
{
    return vex_prim_is_float(ty);
}

static bool VexOverseer_isScalarAtomicType(VexStr ty, bool isSlice)
{
    if (isSlice || ty.len == 0u) {
        return false;
    }
    return VexOverseer_isIntType(ty) || VexOverseer_isFloatType(ty) ||
           VexStr_equalsC(ty, "bool") || VexStr_equalsC(ty, "utf8");
}

/**
 * Checks whether `callerPkg` may access an `internal` symbol in `targetPkg`.
 *
 * @param callerPkg package name of the caller
 * @param targetPkg package name of the target symbol
 * @return true when same package or `targetPkg` is a child subpackage of `callerPkg`
 */
bool vex_overseer_internal_visible(VexStr callerPkg, VexStr targetPkg)
{
    if (VexStr_equals(callerPkg, targetPkg))
        return true;

    if (callerPkg.len == 0)
        return false;

    if (targetPkg.len <= callerPkg.len + 1)
        return false;

    if (targetPkg.data[callerPkg.len] != '.')
        return false;

    return memcmp(targetPkg.data, callerPkg.data, callerPkg.len) == 0;
}

bool vex_overseer_is_primitive_type(readonly VexOverseer *ov, VexStr name)
{
    if (!ov || name.len == 0u) {
        return false;
    }
    if (Primitive_find(name) != nullptr) {
        return true;
    }
    readonly VexFile *primCls = vex_overseer_find_class(ov, VexStr_fromC("Primitive"));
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

bool vex_overseer_is_known_type(readonly VexOverseer *ov, readonly VexFile *ctxFile, VexStr name)
{
    if (!ov || name.len == 0u) {
        return false;
    }
    if (name.len >= 2u && name.data[name.len - 2u] == '[' && name.data[name.len - 1u] == ']') {
        name.len = name.len - 2u;
    }
    if (vex_overseer_is_primitive_type(ov, name)) {
        return true;
    }
    if (vex_prim_is_varutf(name, nullptr, nullptr)) {
        return true;
    }
    if (vex_overseer_find_class(ov, name) != nullptr ||
        vex_overseer_find_enum(ov, name) != nullptr ||
        vex_overseer_find_param_decl(ov, ctxFile, name, nullptr) != nullptr) {
        return true;
    }
    for (bytes i = 0u; i < (*ov).fileCount; i++) {
        if ((*ov).files[i].isPrimitive && (*ov).files[i].primitiveAlias.len > 0u &&
            VexStr_equals((*ov).files[i].primitiveAlias, name)) {
            return true;
        }
    }
    if (VexStr_equalsC(name, "Class") || VexStr_equalsC(name, "Type") ||
        VexStr_equalsC(name, "Field") || VexStr_equalsC(name, "Console") ||
        VexStr_equalsC(name, "System") || VexStr_equalsC(name, "Range") ||
        VexStr_equalsC(name, "Object") || VexStr_equalsC(name, "Enum") ||
        VexStr_equalsC(name, "ObjC") || VexStr_equalsC(name, "String") ||
        VexStr_equalsC(name, "Bool") || VexStr_equalsC(name, "Number") ||
        VexStr_equalsC(name, "Struct") || VexStr_equalsC(name, "param") ||
        VexStr_equalsC(name, "Iterable") || VexStr_equalsC(name, "Annotation")) {
        return true;
    }
    if (ctxFile) {
        for (bytes g = 0u; g < (*ctxFile).genericParamCount; g++) {
            if (VexStr_equals((*ctxFile).genericParams[g], name)) {
                return true;
            }
        }
        if ((*ctxFile).outerClassName.len > 0u) {
            readonly VexFile *outer = vex_overseer_find_class(ov, (*ctxFile).outerClassName);
            if (outer) {
                for (bytes g = 0u; g < (*outer).genericParamCount; g++) {
                    if (VexStr_equals((*outer).genericParams[g], name)) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

readonly VexAnnotationItem *vex_overseer_find_annotation(readonly VexOverseer *ov,
                                                         readonly VexFile *ctxFile,
                                                         VexStr ownerName,
                                                         VexStr annotName,
                                                         readonly VexFile **outOwner,
                                                         bool *outAmbiguous)
{
    if (outOwner) {
        *outOwner = nullptr;
    }
    if (outAmbiguous) {
        *outAmbiguous = false;
    }
    if (!ov || annotName.len == 0u) {
        return nullptr;
    }
    if (ownerName.len > 0u) {
        readonly VexFile *owner = vex_overseer_find_class(ov, ownerName);
        if (!owner) {
            return nullptr;
        }
        for (bytes k = 0u; k < (*owner).annotationCount; k++) {
            if (VexStr_equals((*owner).annotations[k].name, annotName)) {
                if (outOwner) {
                    *outOwner = owner;
                }
                return &(*owner).annotations[k];
            }
        }
        return nullptr;
    }

    u32 matches = 0u;
    readonly VexAnnotationItem *found = nullptr;
    readonly VexFile *foundOwner = nullptr;

    if (ctxFile) {
        for (bytes k = 0u; k < (*ctxFile).annotationCount; k++) {
            if (VexStr_equals((*ctxFile).annotations[k].name, annotName)) {
                matches = matches + 1u;
                found = &(*ctxFile).annotations[k];
                foundOwner = ctxFile;
            }
        }
        for (bytes imp = 0u; imp < (*ctxFile).importCount; imp++) {
            readonly VexFile *ic = vex_overseer_find_class(ov, (*ctxFile).imports[imp].className);
            if (!ic || ic == ctxFile) {
                continue;
            }
            for (bytes k = 0u; k < (*ic).annotationCount; k++) {
                if (VexStr_equals((*ic).annotations[k].name, annotName)) {
                    matches = matches + 1u;
                    found = &(*ic).annotations[k];
                    foundOwner = ic;
                }
            }
        }
    }

    if (matches == 0u) {
        readonly VexFile *annotCls = vex_overseer_find_class(ov, VexStr_fromC("Annotation"));
        if (annotCls) {
            for (bytes k = 0u; k < (*annotCls).annotationCount; k++) {
                if (VexStr_equals((*annotCls).annotations[k].name, annotName)) {
                    found = &(*annotCls).annotations[k];
                    foundOwner = annotCls;
                    matches = 1u;
                    break;
                }
            }
        }
    }

    if (matches > 1u) {
        if (outAmbiguous) {
            *outAmbiguous = true;
        }
        return nullptr;
    }
    if (outOwner) {
        *outOwner = foundOwner;
    }
    return found;
}


static bool VexOverseer_isEnumType(readonly VexOverseer *ov, VexStr name)
{
    if (!ov || name.len == 0u) {
        return false;
    }
    for (bytes i = 0u; i < (*ov).fileCount; i++) {
        readonly VexFile *f = &(*ov).files[i];
        for (bytes e = 0u; e < (*f).enumCount; e++) {
            if (VexStr_equals((*f).enums[e].name, name)) {
                return true;
            }
        }
    }
    return false;
}

static bool VexOverseer_isScalarGenericArg(readonly VexOverseer *ov, readonly VexFile *ownerFile, VexStr arg)
{
    if (arg.len == 0u) {
        return false;
    }
    if (arg.len >= 2u && arg.data[arg.len - 2u] == '[' && arg.data[arg.len - 1u] == ']') {
        return false;
    }
    if (VexStr_equalsC(arg, "any") || VexStr_equalsC(arg, "string") ||
        VexStr_equalsC(arg, "void") || VexStr_equalsC(arg, "fn")) {
        return false;
    }
    if (VexOverseer_isReservedPrimitive(arg) || VexOverseer_isEnumType(ov, arg)) {
        return true;
    }
    if (ownerFile) {
        for (bytes g = 0u; g < (*ownerFile).genericParamCount; g++) {
            if (VexStr_equals((*ownerFile).genericParams[g], arg)) {
                return (*ownerFile).genericParamBounds != nullptr &&
                       (*ownerFile).genericParamBounds[g] == VEX_GBOUND_SCALAR;
            }
        }
    }
    readonly VexFile *ac = vex_overseer_find_class(ov, arg);
    if (ac && (*ac).isScalar) {
        return true;
    }
    return false;
}

static bool VexOverseer_scalarHasCycle(readonly VexOverseer *ov, readonly VexFile *target,
                                       readonly VexFile *cur, bytes depth)
{
    if (!cur || !(*cur).isScalar || depth > 64u) {
        return false;
    }
    if (cur == target) {
        return true;
    }
    for (bytes i = 0u; i < (*cur).fieldCount; i++) {
        if ((*cur).fields[i].isSlice || (*cur).fields[i].isFnField) {
            continue;
        }
        readonly VexFile *fcls = vex_overseer_find_class(ov, (*cur).fields[i].typeName);
        if (fcls && (*fcls).isScalar) {
            if (VexOverseer_scalarHasCycle(ov, target, fcls, depth + 1u)) {
                return true;
            }
        }
    }
    return false;
}

static bool VexOverseer_isPrimitiveGenericArg(readonly VexOverseer *ov, readonly VexFile *ownerFile, VexStr arg)
{
    if (arg.len == 0u) {
        return false;
    }
    if (arg.len >= 2u && arg.data[arg.len - 2u] == '[' && arg.data[arg.len - 1u] == ']') {
        return false;
    }
    if (VexStr_equalsC(arg, "any") || VexStr_equalsC(arg, "void") || VexStr_equalsC(arg, "fn")) {
        return false;
    }
    if (VexStr_equalsC(arg, "string") || VexOverseer_isReservedPrimitive(arg) || VexOverseer_isEnumType(ov, arg)) {
        return true;
    }
    if (ownerFile) {
        for (bytes g = 0u; g < (*ownerFile).genericParamCount; g++) {
            if (VexStr_equals((*ownerFile).genericParams[g], arg)) {
                return (*ownerFile).genericParamBounds != nullptr &&
                       ((*ownerFile).genericParamBounds[g] == VEX_GBOUND_SCALAR ||
                        (*ownerFile).genericParamBounds[g] == VEX_GBOUND_PRIMITIVE);
            }
        }
    }
    readonly VexFile *ac = vex_overseer_find_class(ov, arg);
    if (ac && (*ac).isScalar) {
        return true;
    }
    return false;
}

static bool VexOverseer_isHandleGenericArg(readonly VexOverseer *ov, readonly VexFile *ownerFile, VexStr arg)
{
    if (arg.len == 0u) {
        return false;
    }
    if (arg.len >= 2u && arg.data[arg.len - 2u] == '[' && arg.data[arg.len - 1u] == ']') {
        return false;
    }
    if (VexStr_equalsC(arg, "array") || VexStr_equalsC(arg, "Array") ||
        VexStr_equalsC(arg, "any") || VexStr_equalsC(arg, "string") ||
        VexStr_equalsC(arg, "void") || VexStr_equalsC(arg, "fn") ||
        VexOverseer_isReservedPrimitive(arg) || VexOverseer_isEnumType(ov, arg)) {
        return false;
    }
    if (ownerFile) {
        for (bytes g = 0u; g < (*ownerFile).genericParamCount; g++) {
            if (VexStr_equals((*ownerFile).genericParams[g], arg)) {
                return (*ownerFile).genericParamBounds != nullptr &&
                       (*ownerFile).genericParamBounds[g] == VEX_GBOUND_HANDLE;
            }
        }
    }
    readonly VexFile *ac = vex_overseer_find_class(ov, arg);
    if (ac) {
        return !(*ac).isPrimitive && !(*ac).isScalar;
    }
    return false;
}

static fn VexOverseer_checkGenericHandleBounds(readonly VexOverseer *ov, readonly VexFile *ownerFile,
                                               VexStr typeName, const VexStr *genericArgs,
                                               bytes genericArgCount, u32 line, bool *ok)
{
    if (genericArgCount == 0u || !genericArgs || typeName.len == 0u) {
        return;
    }
    readonly VexFile *gc = vex_overseer_find_class(ov, typeName);
    if (!gc || !(*gc).genericParamBounds) {
        return;
    }
    for (bytes ga = 0u; ga < genericArgCount; ga++) {
        if (VexStr_equalsC(genericArgs[ga], "any") || VexStr_equalsC(genericArgs[ga], "any[]")) {
            continue;
        }
        bytes pidx = ga < (*gc).genericParamCount
                         ? ga
                         : ((*gc).hasVariadicGeneric && (*gc).genericParamCount > 0u
                                ? (*gc).genericParamCount - 1u
                                : (*gc).genericParamCount);
        if (pidx < (*gc).genericParamCount) {
            VexGenericBound bound = (*gc).genericParamBounds[pidx];
            if (bound == VEX_GBOUND_HANDLE) {
                if (!VexOverseer_isHandleGenericArg(ov, ownerFile, genericArgs[ga])) {
                    vex_err_handle_generic_parameter_requires_owned_handle_file_line((*ownerFile).filename, (u32)(line), VexStr_fromParts((*gc).genericParams[pidx].data, (bytes)((i32) (*gc).genericParams[pidx].len)), VexStr_fromParts((*gc).className.data, (bytes)((i32) (*gc).className.len)), VexStr_fromParts(genericArgs[ga].data, (bytes)((i32) genericArgs[ga].len)));
                    *ok = false;
                }
            } else if (bound == VEX_GBOUND_PRIMITIVE) {
                if (!VexOverseer_isPrimitiveGenericArg(ov, ownerFile, genericArgs[ga])) {
                    vex_err_primitive_generic_parameter_requires_primitive_file_line((*ownerFile).filename, (u32)(line), VexStr_fromParts((*gc).genericParams[pidx].data, (bytes)((i32) (*gc).genericParams[pidx].len)), VexStr_fromParts((*gc).className.data, (bytes)((i32) (*gc).className.len)), VexStr_fromParts(genericArgs[ga].data, (bytes)((i32) genericArgs[ga].len)));
                    *ok = false;
                }
            } else if (bound == VEX_GBOUND_SCALAR) {
                bool isMathGeneric = VexStr_equalsC((*gc).className, "Vec2") ||
                                     VexStr_equalsC((*gc).className, "Vec3") ||
                                     VexStr_equalsC((*gc).className, "Vec4") ||
                                     VexStr_equalsC((*gc).className, "Mat2") ||
                                     VexStr_equalsC((*gc).className, "Mat3") ||
                                     VexStr_equalsC((*gc).className, "Mat4") ||
                                     VexStr_equalsC((*gc).className, "Rect");
                if (isMathGeneric) {
                    VexStr arg = genericArgs[ga];
                    bool argIsSl = arg.len >= 2u && arg.data[arg.len - 2u] == '[' && arg.data[arg.len - 1u] == ']';
                    bool okNum = !argIsSl && vex_prim_is_numeric_scalar(arg);
                    if (!okNum && !argIsSl && ownerFile) {
                        for (bytes og = 0u; og < (*ownerFile).genericParamCount; og++) {
                            if (VexStr_equals((*ownerFile).genericParams[og], arg) &&
                                (*ownerFile).genericParamBounds &&
                                (*ownerFile).genericParamBounds[og] == VEX_GBOUND_SCALAR) {
                                okNum = true;
                                break;
                            }
                        }
                    }
                    if (!okNum) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*ownerFile).filename, (u32)(line), 1u,
                                "%s:%u:1: error: [GENERIC-BOUND]: numeric #scalar generic parameter '%.*s' of '%.*s' requires a numeric scalar type (int, float, or fix), not '%.*s'\n",
                                (*ownerFile).filename, (u32)(line),
                                (i32) (*gc).genericParams[pidx].len, (*gc).genericParams[pidx].data,
                                (i32) (*gc).className.len, (*gc).className.data,
                                (i32) arg.len, arg.data);
                        *ok = false;
                    }
                } else if (!VexOverseer_isScalarGenericArg(ov, ownerFile, genericArgs[ga])) {
                    vex_err_scalar_generic_parameter_requires_scalar_file_line((*ownerFile).filename, (u32)(line), VexStr_fromParts((*gc).genericParams[pidx].data, (bytes)((i32) (*gc).genericParams[pidx].len)), VexStr_fromParts((*gc).className.data, (bytes)((i32) (*gc).className.len)), VexStr_fromParts(genericArgs[ga].data, (bytes)((i32) genericArgs[ga].len)));
                    *ok = false;
                }
            }
        }
    }
}

/**
 * Finds a class AST unit by exact class name.
 * @param ov   populated overseer state
 * @param name class name to look up
 * @return matching VexFile pointer or nullptr
 */
readonly VexFile *vex_overseer_find_class(readonly VexOverseer *ov, VexStr name)
{
    if (!ov || name.len == 0u) {
        return nullptr;
    }
    for (bytes i = 0u; i < (*ov).fileCount; i++) {
        if (VexStr_equals((*ov).files[i].className, name) ||
            ((*ov).files[i].primitiveAlias.len > 0u &&
             VexStr_equals((*ov).files[i].primitiveAlias, name)) ||
            ((*ov).files[i].isFromVexc && (*ov).files[i].vexcAlias.len > 0u &&
             VexStr_equals((*ov).files[i].vexcAlias, name))) {
            return &(*ov).files[i];
        }
    }
    return nullptr;
}

/**
 * Finds an enum declaration by exact enum/class name.
 * @param ov   populated overseer state
 * @param name enum name to look up
 * @return matching VexEnumDecl pointer or nullptr
 */
readonly VexEnumDecl *vex_overseer_find_enum(readonly VexOverseer *ov, VexStr name)
{
    if (!ov) {
        return nullptr;
    }
    for (bytes i = 0u; i < (*ov).fileCount; i++) {
        for (bytes e = 0u; e < (*ov).files[i].enumCount; e++) {
            if (VexStr_equals((*ov).files[i].enums[e].name, name)) {
                return &(*ov).files[i].enums[e];
            }
        }
    }
    return nullptr;
}

/**
 * Finds a struct field on a class or its ancestor chain.
 * @param ov       populated overseer state
 * @param cls      starting class
 * @param name     field name
 * @param outOwner optional output receiving the declaring class
 * @return matching VexField pointer or nullptr
 */
bool vex_overseer_has_struct(readonly VexOverseer *ov, readonly VexFile *cls)
{
    if (!cls) {
        return false;
    }
    readonly VexFile *cur = cls;
    for (u32 depth = 0u; cur && depth < 16u; depth++) {
        if ((*cur).hasStruct) {
            return true;
        }
        if (!ov || (*cur).parentName.len == 0u) {
            break;
        }
        cur = vex_overseer_find_class(ov, (*cur).parentName);
    }
    return false;
}

readonly VexField *vex_overseer_find_field(readonly VexOverseer *ov,
                                           readonly VexFile *cls,
                                           VexStr name,
                                           readonly VexFile **outOwner)
{
    if (outOwner) {
        *outOwner = nullptr;
    }
    readonly VexFile *cur = cls;
    for (u32 depth = 0u; cur && depth < 16u; depth++) {
        for (bytes i = 0u; i < (*cur).fieldCount; i++) {
            if (VexStr_equals((*cur).fields[i].name, name)) {
                if (outOwner) {
                    *outOwner = cur;
                }
                return &(*cur).fields[i];
            }
        }
        if ((*cur).parentName.len == 0u) {
            break;
        }
        cur = vex_overseer_find_class(ov, (*cur).parentName);
    }
    return nullptr;
}

/**
 * Finds a non-constructor method on a single class.
 * @param cls  class to search
 * @param name method name
 * @return matching VexMethod pointer or nullptr
 */
readonly VexMethod *vex_overseer_find_method(readonly VexFile *cls, VexStr name)
{
    if (!cls) {
        return nullptr;
    }
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if (!(*m).isConstruct && !(*m).isDeconstruct && VexStr_equals((*m).name, name)) {
            return m;
        }
    }
    return nullptr;
}

/**
 * Finds a non-constructor method along a class and its ancestor chain.
 * @param ov       populated overseer state
 * @param cls      starting class
 * @param name     method name
 * @param outOwner optional output receiving the declaring class
 * @return matching VexMethod pointer or nullptr
 */
readonly VexMethod *vex_overseer_find_method_ancestors(readonly VexOverseer *ov,
                                                       readonly VexFile *cls,
                                                       VexStr name,
                                                       readonly VexFile **outOwner)
{
    if (outOwner) {
        *outOwner = nullptr;
    }
    readonly VexFile *cur = cls;
    for (u32 depth = 0u; cur && depth < 16u; depth++) {
        readonly VexMethod *m = vex_overseer_find_method(cur, name);
        if (m) {
            if (outOwner) {
                *outOwner = cur;
            }
            return m;
        }
        if ((*cur).parentName.len == 0u) {
            break;
        }
        cur = vex_overseer_find_class(ov, (*cur).parentName);
    }
    return nullptr;
}

readonly VexMethod *vex_overseer_find_impl_method(readonly VexOverseer *ov,
                                                  readonly VexFile *cls,
                                                  VexStr name,
                                                  readonly VexFile **outOwner)
{
    if (outOwner) {
        *outOwner = nullptr;
    }
    readonly VexFile *cur = cls;
    for (u32 depth = 0u; cur && depth < 16u; depth++) {
        for (bytes k = 0u; k < (*cur).implEntryCount; k++) {
            if (VexStr_equals((*cur).implEntries[k].methodName, name)) {
                readonly VexFile *owner = vex_overseer_find_class(ov, (*cur).implEntries[k].ownerClass);
                if (owner) {
                    readonly VexMethod *m = vex_overseer_find_method(owner, name);
                    if (m && (*m).isInterface) {
                        if (outOwner) {
                            *outOwner = owner;
                        }
                        return m;
                    }
                }
            }
        }
        if ((*cur).parentName.len == 0u) {
            break;
        }
        cur = vex_overseer_find_class(ov, (*cur).parentName);
    }
    return nullptr;
}

/**
 * Finds a module-level variable declared inside a class outside struct {}.
 * @param cls  class to search
 * @param name module variable name
 * @return matching VexModuleVar pointer or nullptr
 */
readonly VexModuleVar *vex_overseer_find_mod_var(readonly VexFile *cls, VexStr name)
{
    if (!cls) {
        return nullptr;
    }
    for (bytes i = 0u; i < (*cls).modVarCount; i++) {
        if (VexStr_equals((*cls).modVars[i].name, name)) {
            return &(*cls).modVars[i];
        }
    }
    return nullptr;
}

/**
 * Checks whether subName equals or inherits from baseName.
 * @param ov       populated overseer state
 * @param subName  candidate subclass name
 * @param baseName candidate base class name
 * @return true when subName is a subclass of baseName
 */
bool vex_overseer_is_subclass_of(readonly VexOverseer *ov, VexStr subName, VexStr baseName)
{
    if (!ov || subName.len == 0u || baseName.len == 0u) {
        return false;
    }
    if (VexStr_equals(subName, baseName)) {
        return true;
    }
    readonly VexFile *cur = vex_overseer_find_class(ov, subName);
    for (u32 depth = 0u; cur && depth < 16u; depth++) {
        if ((*cur).parentName.len == 0u) {
            break;
        }
        if (VexStr_equals((*cur).parentName, baseName)) {
            return true;
        }
        cur = vex_overseer_find_class(ov, (*cur).parentName);
    }
    return false;
}

/**
 * Records resolved metadata for an expression node.
 * @param ov   overseer state
 * @param meta metadata entry to store
 */
fn vex_overseer_record_expr(VexOverseer *ov, VexExprMeta meta)
{
    if (!ov || !(*ov).arena || !meta.expr) {
        return;
    }
    if ((*ov).exprMetaCount == (*ov).exprMetaCap) {
        bytes next = (*ov).exprMetaCap > 0u ? (*ov).exprMetaCap * 2u : 64u;
        (*ov).exprMeta = (VexExprMeta*) VexCompilerArena_grow(
            (*ov).arena,
            (*ov).exprMeta,
            (*ov).exprMetaCap * sizeof(VexExprMeta),
            next * sizeof(VexExprMeta));
        (*ov).exprMetaCap = next;
    }
    (*ov).exprMeta[(*ov).exprMetaCount] = meta;
    (*ov).exprMetaCount = (*ov).exprMetaCount + 1u;
}

/**
 * Looks up previously recorded metadata for an AST expression pointer.
 * @param ov   populated overseer state
 * @param expr AST expression pointer
 * @return matching VexExprMeta pointer or nullptr
 */
readonly VexExprMeta *vex_overseer_lookup_expr(readonly VexOverseer *ov, readonly VexExpr *expr)
{
    if (!ov || !expr) {
        return nullptr;
    }
    for (bytes i = (*ov).exprMetaCount; i > 0u; i--) {
        if ((*ov).exprMeta[i - 1u].expr == expr) {
            return &(*ov).exprMeta[i - 1u];
        }
    }
    return nullptr;
}

/**
 * Returns whether a method is reachable from program entrypoints.
 * @param ov      populated overseer state
 * @param fileIdx index into (*ov).files
 * @param methIdx index into (*ov).files[fileIdx].methods
 * @return true if the method is live
 */
bool vex_overseer_is_method_live(readonly VexOverseer *ov, bytes fileIdx, bytes methIdx)
{
    if (!ov || !(*ov).liveMethods || fileIdx >= (*ov).fileCount) {
        return true;
    }
    if (methIdx >= (*ov).files[fileIdx].methodCount || !(*ov).liveMethods[fileIdx]) {
        return true;
    }
    return (*ov).liveMethods[fileIdx][methIdx];
}

static bool VexOverseer_filenameMatchesClass(string path, VexStr className)
{
    string slash = strrchr(path, '/');
    string base = slash ? slash + 1 : path;
    string dot = strrchr(base, '.');
    bytes stemLen = dot ? (bytes) (dot - base) : strlen(base);
    if (stemLen >= 4u && memcmp(base, "err_", 4u) == 0) {
        return true;
    }
    if (stemLen != className.len) {
        return false;
    }
    return memcmp(base, className.data, stemLen) == 0;
}

static bool VexOverseer_samePathCaseInsensitive(string a, string b)
{
    bytes la = strlen(a);
    bytes lb = strlen(b);
    if (la != lb) {
        return false;
    }
    for (bytes i = 0u; i < la; i++) {
        if (tolower((unsigned char) a[i]) != tolower((unsigned char) b[i])) {
            return false;
        }
    }
    return true;
}

static bool VexOverseer_packageValidFormat(VexStr pkg)
{
    if (pkg.len == 0u) {
        return true;
    }
    bool segStart = true;
    for (bytes i = 0u; i < pkg.len; i++) {
        char c = pkg.data[i];
        if (c == '.') {
            if (segStart || i + 1u == pkg.len) {
                return false;
            }
            segStart = true;
            continue;
        }
        if (segStart) {
            if (c < 'a' || c > 'z') {
                return false;
            }
            segStart = false;
        } else {
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
                return false;
            }
        }
    }
    return true;
}

static bool VexOverseer_packageMatchesPath(string path, VexStr pkg)
{
    if (pkg.len == 0u) {
        return true;
    }
    string slash = strrchr(path, '/');
    if (!slash) {
        return true;
    }
    bytes dirLen = (bytes) (slash - path);
    if (dirLen >= 6u && memcmp(path + dirLen - 6u, "corpus", 6u) == 0) {
        return true;
    }
    if (dirLen >= 10u && memcmp(path + dirLen - 10u, "corpus/err", 10u) == 0) {
        return true;
    }
    if (dirLen >= 14u && memcmp(path + dirLen - 14u, "corpus/feature", 14u) == 0) {
        return true;
    }
    if (dirLen >= 14u && memcmp(path + dirLen - 14u, "corpus/example", 14u) == 0) {
        return true;
    }
    if (dirLen >= 4u && memcmp(path + dirLen - 4u, "test", 4u) == 0) {
        return true;
    }
    if (pkg.len > 4u && memcmp(pkg.data, "vex.", 4u) == 0) {
        return true;
    }
    if (dirLen < pkg.len) {
        return false;
    }
    bytes start = dirLen - pkg.len;
    if (start > 0u && path[start - 1u] != '/') {
        return false;
    }
    for (bytes i = 0u; i < pkg.len; i++) {
        char expected = pkg.data[i] == '.' ? '/' : pkg.data[i];
        if (path[start + i] != expected) {
            return false;
        }
    }
    return true;
}

static fn VexOverseer_importDfs(readonly VexOverseer *ov, bytes idx, u8 *color, bool *ok)
{
    color[idx] = 1u;
    readonly VexFile *f = &(*ov).files[idx];
    for (bytes imp = 0u; imp < (*f).importCount; imp++) {
        VexStr target = (*f).imports[imp].className;
        for (bytes j = 0u; j < (*ov).fileCount; j++) {
            if (VexStr_equals((*ov).files[j].className, target)) {
                if (color[j] == 1u) {
                    vex_err_import_cycle_circular_import_involving((*f).filename, (u32)((*f).imports[imp].line), VexStr_fromParts(target.data, (bytes)((i32) target.len)));
                    *ok = false;
                } else if (color[j] == 0u) {
                    VexOverseer_importDfs(ov, j, color, ok);
                }
                break;
            }
        }
    }
    color[idx] = 2u;
}

static bool VexOverseer_parseU64Lit(VexStr s, u64 *out)
{
    if (!s.data || s.len == 0u || !out) {
        return false;
    }
    u64 base = 10u;
    bytes idx = 0u;
    if (s.len >= 2u && s.data[0] == '0') {
        if (s.data[1] == 'x' || s.data[1] == 'X') {
            base = 16u;
            idx = 2u;
        } else if (s.data[1] == 'b' || s.data[1] == 'B') {
            base = 2u;
            idx = 2u;
        }
    }
    u64 acc = 0u;
    bool sawDigit = false;
    for (bytes i = idx; i < s.len; i++) {
        char c = s.data[i];
        if (c == '_') {
            continue;
        }
        u64 d = 0u;
        if (c >= '0' && c <= '9') {
            d = (u64) (c - '0');
        } else if (base == 16u && c >= 'a' && c <= 'f') {
            d = 10u + (u64) (c - 'a');
        } else if (base == 16u && c >= 'A' && c <= 'F') {
            d = 10u + (u64) (c - 'A');
        } else {
            return false;
        }
        if (d >= base) {
            return false;
        }
        acc = acc * base + d;
        sawDigit = true;
    }
    if (!sawDigit) {
        return false;
    }
    *out = acc;
    return true;
}

static bool VexOverseer_evalAnnotConstU64(readonly VexOverseer *ov, readonly VexExpr *e, u64 *out)
{
    if (!e || !out) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_INT) {
        return VexOverseer_parseU64Lit((*e).as.lit, out);
    }
    if ((*e).kind == VEX_EXPR_CAST) {
        return VexOverseer_evalAnnotConstU64(ov, (*e).as.cast.operand, out);
    }
    if ((*e).kind == VEX_EXPR_BINARY && (*e).as.binary.op == VEX_TOK_PIPE) {
        u64 lhs = 0u;
        u64 rhs = 0u;
        if (!VexOverseer_evalAnnotConstU64(ov, (*e).as.binary.left, &lhs) ||
            !VexOverseer_evalAnnotConstU64(ov, (*e).as.binary.right, &rhs)) {
            return false;
        }
        *out = lhs | rhs;
        return true;
    }
    if ((*e).kind == VEX_EXPR_MEMBER && (*e).as.member.object &&
        (*(*e).as.member.object).kind == VEX_EXPR_IDENT) {
        VexStr clsName = (*(*e).as.member.object).as.lit;
        VexStr fldName = (*e).as.member.field;
        readonly VexFile *cls = vex_overseer_find_class(ov, clsName);
        if (!cls) {
            return false;
        }
        readonly VexModuleVar *mv = vex_overseer_find_mod_var(cls, fldName);
        if (mv && (*mv).isFinal && (*mv).init) {
            return VexOverseer_evalAnnotConstU64(ov, (*mv).init, out);
        }
    }
    return false;
}

static fn VexOverseer_pushAnnotPolicy(VexOverseer *ov, VexAnnotPolicy pol)
{
    if ((*ov).annotPolicyCount == (*ov).annotPolicyCap) {
        bytes next = (*ov).annotPolicyCap > 0u ? (*ov).annotPolicyCap * 2u : 32u;
        (*ov).annotPolicies = (VexAnnotPolicy*) VexCompilerArena_grow(
            (*ov).arena,
            (*ov).annotPolicies,
            (*ov).annotPolicyCap * sizeof(VexAnnotPolicy),
            next * sizeof(VexAnnotPolicy));
        (*ov).annotPolicyCap = next;
    }
    (*ov).annotPolicies[(*ov).annotPolicyCount] = pol;
    (*ov).annotPolicyCount = (*ov).annotPolicyCount + 1u;
}

bool vex_overseer_get_annot_policy(readonly VexOverseer *ov,
                                   readonly VexAnnotationItem *item,
                                   VexAnnotPolicy *out)
{
    if (!ov || !item || !out) {
        return false;
    }
    for (bytes i = 0u; i < (*ov).annotPolicyCount; i++) {
        if ((*ov).annotPolicies[i].item == item) {
            *out = (*ov).annotPolicies[i];
            return true;
        }
    }
    return false;
}

static fn VexOverseer_resolveAnnotDecls(VexOverseer *ov, bool *ok)
{
    for (bytes i = 0u; i < (*ov).fileCount; i++) {
        readonly VexFile *f = &(*ov).files[i];
        for (bytes a = 0u; a < (*f).annotationCount; a++) {
            readonly VexAnnotationItem *item = &(*f).annotations[a];
            for (bytes b = a + 1u; b < (*f).annotationCount; b++) {
                if (VexStr_equals((*item).name, (*f).annotations[b].name)) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32) (*f).annotations[b].line, 1u,
                            "%s:%u:1: error: [ANNOT-DUP]: duplicate Annotation '#%.*s' declared in class '%.*s'\n",
                            (*f).filename, (u32) (*f).annotations[b].line,
                            (i32) (*item).name.len, (*item).name.data,
                            (i32) (*f).className.len, (*f).className.data);
                    *ok = false;
                }
            }

            VexAnnotPolicy pol;
            memset(&pol, 0, sizeof(VexAnnotPolicy));
            pol.item = item;
            pol.allowedTargets = ANNOT_TARGET_ANY;
            pol.retention = (u8) VEX_ANNOT_RET_SOURCE;
            pol.category = 0u;
            pol.repeatable = false;
            pol.inherited = false;
            pol.hasExplicitPolicy = false;

            if ((*item).init) {
                readonly VexExpr *init = (*item).init;
                bool validCall = (*init).kind == VEX_EXPR_CALL &&
                                 (*init).as.call.callee != nullptr &&
                                 (*(*init).as.call.callee).kind == VEX_EXPR_IDENT &&
                                 VexStr_equalsC((*(*init).as.call.callee).as.lit, "Annotation") &&
                                 ((*init).as.call.argCount == 4u || (*init).as.call.argCount == 5u);
                if (!validCall) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32) (*item).line, 1u,
                            "%s:%u:1: error: [ANNOT-POLICY]: Annotation '#%.*s' descriptor must be Annotation(targets, retention, repeatable, inherited[, category])\n",
                            (*f).filename, (u32) (*item).line,
                            (i32) (*item).name.len, (*item).name.data);
                    *ok = false;
                } else {
                    u64 tval = 0u;
                    u64 rval = 0u;
                    u64 cval = 0u;
                    readonly VexExpr *eRep = (*init).as.call.args[2];
                    readonly VexExpr *eInh = (*init).as.call.args[3];
                    bool tOk = VexOverseer_evalAnnotConstU64(ov, (*init).as.call.args[0], &tval);
                    bool rOk = VexOverseer_evalAnnotConstU64(ov, (*init).as.call.args[1], &rval) && rval <= 2u;
                    bool repOk = eRep != nullptr && (*eRep).kind == VEX_EXPR_BOOL;
                    bool inhOk = eInh != nullptr && (*eInh).kind == VEX_EXPR_BOOL;
                    bool catOk = true;
                    if ((*init).as.call.argCount == 5u) {
                        catOk = VexOverseer_evalAnnotConstU64(ov, (*init).as.call.args[4], &cval) && cval <= 6u;
                    }
                    if (!tOk || !rOk || !repOk || !inhOk || !catOk) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32) (*item).line, 1u,
                                "%s:%u:1: error: [ANNOT-POLICY]: Annotation '#%.*s' descriptor arguments must be compile-time constants\n",
                                (*f).filename, (u32) (*item).line,
                                (i32) (*item).name.len, (*item).name.data);
                        *ok = false;
                    } else {
                        pol.allowedTargets = (u32) tval;
                        pol.retention = (u8) rval;
                        pol.category = (u8) cval;
                        pol.repeatable = (*eRep).as.boolVal;
                        pol.inherited = (*eInh).as.boolVal;
                        pol.hasExplicitPolicy = true;
                    }
                }
            }
            VexOverseer_pushAnnotPolicy(ov, pol);
        }
    }
}

static fn VexOverseer_checkAnnotUses(readonly VexOverseer *ov, readonly VexFile *f,
                                     readonly VexAnnotUse *annots, bytes annotCount, bool *ok)
{
    for (bytes a = 0u; a < annotCount; a++) {
        VexAnnotUse use = annots[a];
        readonly VexFile *declOwner = nullptr;
        bool isAmbig = false;
        readonly VexAnnotationItem *matchedItem = vex_overseer_find_annotation(
            ov, f, use.owner, use.name, &declOwner, &isAmbig);
        if (isAmbig) {
            vex_err_annot_ambiguous_across_imports_qualify_classname(
                (*f).filename, (u32)(use.line),
                VexStr_fromParts(use.name.data, (bytes)((i32) use.name.len)),
                VexStr_fromParts(use.name.data, (bytes)((i32) use.name.len)));
            *ok = false;
            continue;
        }
        if (!matchedItem) {
            VexStr errOwner = use.owner.len > 0u ? use.owner : VexStr_fromC("Annotation");
            vex_err_annot_unknown_annotation(
                (*f).filename, (u32)(use.line),
                VexStr_fromParts(errOwner.data, (bytes)((i32) errOwner.len)),
                VexStr_fromParts(use.name.data, (bytes)((i32) use.name.len)));
            *ok = false;
            continue;
        }
        if ((*matchedItem).isPrivate && f != declOwner) {
            vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32)(use.line), 1u,
                    "%s:%u:1: error: [ANNOT-VIS]: private annotation '#%.*s' is only accessible inside class '%.*s'\n",
                    (*f).filename, (u32)(use.line),
                    (i32) use.name.len, use.name.data,
                    (i32) (declOwner ? (*declOwner).className.len : 0u),
                    (declOwner && (*declOwner).className.data) ? (*declOwner).className.data : "");
            *ok = false;
        } else if ((*matchedItem).isInternal) {
            bool samePkg = declOwner && vex_overseer_internal_visible((*f).packageName, (*declOwner).packageName);
            bool isCoreBuiltin = declOwner &&
                                 VexStr_equalsC((*declOwner).className, "Annotation") &&
                                 (VexStr_equalsC((*declOwner).packageName, "core.primitive") ||
                                  VexStr_equalsC((*declOwner).packageName, "vex.primitive")) &&
                                 (((*f).packageName.len >= 5u &&
                                   memcmp((*f).packageName.data, "core.", 5u) == 0) ||
                                  ((*f).packageName.len >= 4u &&
                                   memcmp((*f).packageName.data, "vex.", 4u) == 0));
            if (!samePkg && !isCoreBuiltin) {
                vex_err_annot_vis_internal_annotation_only_permitted_inside(
                    (*f).filename, (u32)(use.line),
                    VexStr_fromParts(use.name.data, (bytes)((i32) use.name.len)));
                *ok = false;
            }
        }
        bool hasVar = (*matchedItem).paramCount > 0u &&
                      (*matchedItem).params[(*matchedItem).paramCount - 1u].isVariadic;
        u32 vmax = hasVar ? (*matchedItem).params[(*matchedItem).paramCount - 1u].variadicMax : 0u;
        bool badArity = false;
        if (hasVar && vmax > 0u) {
            bytes minArgs = (*matchedItem).paramCount - 1u;
            bytes maxArgs = minArgs + (bytes) vmax;
            badArity = (use.argCount < minArgs || use.argCount > maxArgs);
        } else if (hasVar) {
            badArity = (use.argCount < (*matchedItem).paramCount);
        } else {
            badArity = (use.argCount != (*matchedItem).paramCount);
        }
        if (badArity) {
            vex_err_annot_arg_invalid_argument((*f).filename, (u32)(use.line), 1u);
            *ok = false;
        } else if (use.args && (*matchedItem).paramCount > 0u) {
            for (bytes ai = 0u; ai < use.argCount; ai++) {
                readonly VexExpr *ae = use.args[ai];
                if (!ae) {
                    continue;
                }
                bytes pi = ai < (*matchedItem).paramCount
                               ? ai
                               : (*matchedItem).paramCount - 1u;
                VexStr pty = (*matchedItem).params[pi].typeName;
                VexExprKind ek = (*ae).kind;
                bool typeOk = true;
                if (VexStr_equalsC(pty, "string")) {
                    typeOk = (ek == VEX_EXPR_STRING || ek == VEX_EXPR_IDENT);
                } else if (VexStr_equalsC(pty, "bool")) {
                    typeOk = (ek == VEX_EXPR_BOOL);
                } else if (VexOverseer_isIntType(pty)) {
                    typeOk = (ek == VEX_EXPR_INT) ||
                             (ek == VEX_EXPR_UNARY && (*ae).as.unary.op == VEX_TOK_MINUS &&
                              (*ae).as.unary.operand && (*(*ae).as.unary.operand).kind == VEX_EXPR_INT);
                } else if (VexOverseer_isFloatType(pty)) {
                    typeOk = (ek == VEX_EXPR_FLOAT || ek == VEX_EXPR_INT) ||
                             (ek == VEX_EXPR_UNARY && (*ae).as.unary.op == VEX_TOK_MINUS &&
                              (*ae).as.unary.operand &&
                              ((*(*ae).as.unary.operand).kind == VEX_EXPR_FLOAT ||
                               (*(*ae).as.unary.operand).kind == VEX_EXPR_INT));
                }
                if (!typeOk) {
                    vex_err_annot_arg_invalid_argument((*f).filename, (u32)(use.line), (u32)(ai + 1u));
                    *ok = false;
                }
            }
        }
    }
}

static bool VexOverseer_methodSigsMatch(readonly VexMethod *sub, readonly VexMethod *base)
{
    if (!sub || !base) {
        return false;
    }
    if (!VexStr_equals((*sub).returnType, (*base).returnType) ||
        (*sub).returnIsSlice != (*base).returnIsSlice ||
        (*sub).paramCount != (*base).paramCount ||
        (*sub).isVariadic != (*base).isVariadic) {
        return false;
    }
    for (bytes p = 0u; p < (*sub).paramCount; p++) {
        if ((*sub).params[p].isSelf != (*base).params[p].isSelf) {
            return false;
        }
        if ((*sub).params[p].isSelf) {
            continue;
        }
        if (!VexStr_equals((*sub).params[p].typeName, (*base).params[p].typeName) ||
            (*sub).params[p].isSlice != (*base).params[p].isSlice) {
            return false;
        }
    }
    return true;
}


static bool VexOverseerReach_findFile(readonly VexOverseerReach *rt, VexStr name, bytes *outIdx)
{
    for (bytes i = 0u; i < (*rt).fileCount; i++) {
        if (VexStr_equals((*rt).files[i].className, name)) {
            *outIdx = i;
            return true;
        }
    }
    return false;
}

static fn VexOverseerReach_mark(VexOverseerReach *rt, bytes fi, bytes mi)
{
    if (fi < (*rt).fileCount && mi < (*rt).files[fi].methodCount && !(*rt).marked[fi][mi]) {
        (*rt).marked[fi][mi] = true;
        (*rt).changed = true;
    }
}

static fn VexOverseerReach_markByName(VexOverseerReach *rt, bytes fi, VexStr name)
{
    if (fi >= (*rt).fileCount) {
        return;
    }
    for (bytes m = 0u; m < (*rt).files[fi].methodCount; m++) {
        if (!(*rt).files[fi].methods[m].isConstruct &&
            !(*rt).files[fi].methods[m].isDeconstruct &&
            VexStr_equals((*rt).files[fi].methods[m].name, name)) {
            VexOverseerReach_mark(rt, fi, m);
        }
    }
    for (bytes k = 0u; k < (*rt).files[fi].implEntryCount; k++) {
        if (VexStr_equals((*rt).files[fi].implEntries[k].methodName, name)) {
            bytes ofi = 0u;
            if (VexOverseerReach_findFile(rt, (*rt).files[fi].implEntries[k].ownerClass, &ofi)) {
                VexOverseerReach_markByName(rt, ofi, name);
            }
        }
    }
    if ((*rt).files[fi].parentName.len > 0u) {
        bytes pfi = 0u;
        if (VexOverseerReach_findFile(rt, (*rt).files[fi].parentName, &pfi)) {
            VexOverseerReach_markByName(rt, pfi, name);
        }
    }
}

static fn VexOverseerReach_markConstructors(VexOverseerReach *rt, bytes fi)
{
    if (fi >= (*rt).fileCount) {
        return;
    }
    for (bytes m = 0u; m < (*rt).files[fi].methodCount; m++) {
        if ((*rt).files[fi].methods[m].isConstruct ||
            VexStr_equalsC((*rt).files[fi].methods[m].name, "close")) {
            VexOverseerReach_mark(rt, fi, m);
        }
    }
    if ((*rt).files[fi].parentName.len > 0u) {
        bytes pfi = 0u;
        if (VexOverseerReach_findFile(rt, (*rt).files[fi].parentName, &pfi)) {
            VexOverseerReach_markConstructors(rt, pfi);
        }
    }
}

static fn VexOverseerReach_markNameEverywhere(VexOverseerReach *rt, VexStr methName)
{
    for (bytes fi = 0u; fi < (*rt).fileCount; fi++) {
        readonly VexFile *f = &(*rt).files[fi];
        for (bytes m = 0u; m < (*f).methodCount; m++) {
            if (!(*f).methods[m].isConstruct &&
                !(*f).methods[m].isDeconstruct &&
                VexStr_equals((*f).methods[m].name, methName)) {
                VexOverseerReach_mark(rt, fi, m);
            }
        }
    }
}

static fn VexOverseerReach_scanStmts(VexOverseerReach *rt, bytes curFi,
                                     VexStmt *readonly *stmts, bytes count);

static fn VexOverseerReach_scanExpr(VexOverseerReach *rt, bytes curFi, readonly VexExpr *e)
{
    if (!e) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_FN_REF: {
            bytes tfi = 0u;
            if ((*e).as.fnRef.owner.len > 0u &&
                VexOverseerReach_findFile(rt, (*e).as.fnRef.owner, &tfi)) {
                VexOverseerReach_markByName(rt, tfi, (*e).as.fnRef.target);
            } else {
                VexOverseerReach_markNameEverywhere(rt, (*e).as.fnRef.target);
            }
            break;
        }
        case VEX_EXPR_LAMBDA:
            VexOverseerReach_scanStmts(rt, curFi, (*e).as.lambda.body, (*e).as.lambda.bodyCount);
            break;
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                VexOverseerReach_scanExpr(rt, curFi, (*e).as.viewLit.items[i]);
            }
            break;
        case VEX_EXPR_IDENT:
            VexOverseerReach_markByName(rt, curFi, (*e).as.lit);
            break;
        case VEX_EXPR_CALL:
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                VexOverseerReach_scanExpr(rt, curFi, (*e).as.call.args[i]);
            }
            if ((*e).as.call.isConstructDelegate) {
                VexOverseerReach_markConstructors(rt, curFi);
                break;
            }
            if ((*e).as.call.callee) {
                readonly VexExpr *cal = (*e).as.call.callee;
                if ((*cal).kind == VEX_EXPR_IDENT) {
                    bytes tfi = 0u;
                    if (VexOverseerReach_findFile(rt, (*cal).as.lit, &tfi)) {
                        VexOverseerReach_markConstructors(rt, tfi);
                        if (VexStr_equalsC((*cal).as.lit, "VertexCompute") ||
                            VexStr_equalsC((*cal).as.lit, "FragmentFunction")) {
                            VexOverseerReach_markByName(rt, tfi, VexStr_fromC("_fromCompiled"));
                        }
                    }
                    VexOverseerReach_markByName(rt, curFi, (*cal).as.lit);
                } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
                    readonly VexExpr *obj = (*cal).as.member.object;
                    VexStr fld = (*cal).as.member.field;
                    VexOverseerReach_scanExpr(rt, curFi, obj);
                    if ((*obj).kind == VEX_EXPR_SELF) {
                        VexOverseerReach_markByName(rt, curFi, fld);
                    } else if ((*obj).kind == VEX_EXPR_IDENT) {
                        if (VexStr_equalsC((*obj).as.lit, "Class") ||
                            VexStr_equalsC((*obj).as.lit, "Object")) {
                            if (VexStr_equalsC(fld, "equals") ||
                                VexStr_equalsC(fld, "hash") ||
                                VexStr_equalsC(fld, "toString")) {
                                VexOverseerReach_markNameEverywhere(rt, fld);
                            }
                        } else {
                            bytes tfi = 0u;
                            if (VexOverseerReach_findFile(rt, (*obj).as.lit, &tfi)) {
                                VexOverseerReach_markByName(rt, tfi, fld);
                                if ((VexStr_equalsC((*obj).as.lit, "GraphicsCompute") ||
                                     VexStr_equalsC((*obj).as.lit, "VertexCompute") ||
                                     VexStr_equalsC((*obj).as.lit, "FragmentCompute")) &&
                                    VexStr_equalsC(fld, "fromDiscrete")) {
                                    VexOverseerReach_markByName(rt, tfi, VexStr_fromC("fromCompiled"));
                                }
                            } else {
                                VexOverseerReach_markNameEverywhere(rt, fld);
                            }
                        }
                    } else {
                        VexOverseerReach_markNameEverywhere(rt, fld);
                    }
                } else {
                    VexOverseerReach_scanExpr(rt, curFi, cal);
                }
            }
            break;
        case VEX_EXPR_MEMBER: {
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.member.object);
            readonly VexExpr *obj = (*e).as.member.object;
            bytes tfi = 0u;
            if (obj && (*obj).kind == VEX_EXPR_IDENT &&
                VexOverseerReach_findFile(rt, (*obj).as.lit, &tfi)) {
                VexOverseerReach_markByName(rt, tfi, (*e).as.member.field);
            }
            break;
        }
        case VEX_EXPR_INDEX:
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.index.object);
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.index.index);
            break;
        case VEX_EXPR_SLICE:
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.slice.object);
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.slice.start);
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.slice.end);
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.slice.step);
            break;
        case VEX_EXPR_CAST:
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.cast.operand);
            break;
        case VEX_EXPR_UNARY:
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.unary.operand);
            break;
        case VEX_EXPR_POSTFIX:
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.postfix.operand);
            break;
        case VEX_EXPR_BINARY:
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.binary.left);
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.binary.right);
            break;
        case VEX_EXPR_TERNARY:
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.ternary.cond);
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.ternary.thenExpr);
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.ternary.elseExpr);
            break;
        default:
            break;
    }
}

static fn VexOverseerReach_scanStmts(VexOverseerReach *rt, bytes curFi,
                                     VexStmt *readonly *stmts, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.varDecl.init);
                break;
            case VEX_STMT_ASSIGN:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.assign.target);
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.assign.value);
                break;
            case VEX_STMT_RETURN:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.ret.value);
                break;
            case VEX_STMT_IF:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.ifStmt.cond);
                VexOverseerReach_scanStmts(rt, curFi, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount);
                VexOverseerReach_scanStmts(rt, curFi, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount);
                break;
            case VEX_STMT_WHILE:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.whileStmt.cond);
                VexOverseerReach_scanStmts(rt, curFi, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount);
                break;
            case VEX_STMT_FOR_C:
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    VexOverseerReach_scanExpr(rt, curFi, (*s).as.forC.inits[k].init);
                }
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.forC.cond);
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.forC.step);
                if ((*s).as.forC.stepStmt) {
                    VexStmt *stArr[1];
                    stArr[0] = (*s).as.forC.stepStmt;
                    VexOverseerReach_scanStmts(rt, curFi, stArr, 1u);
                }
                VexOverseerReach_scanStmts(rt, curFi, (*s).as.forC.body, (*s).as.forC.bodyCount);
                break;
            case VEX_STMT_FOR_IN:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.forIn.iterable);
                VexOverseerReach_scanStmts(rt, curFi, (*s).as.forIn.body, (*s).as.forIn.bodyCount);
                break;
            case VEX_STMT_SWITCH:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.switchStmt.expr);
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
                        VexOverseerReach_scanExpr(rt, curFi, (*s).as.switchStmt.cases[c].values[vi]);
                    }
                    if ((*s).as.switchStmt.cases[c].guard) {
                        VexOverseerReach_scanExpr(rt, curFi, (*s).as.switchStmt.cases[c].guard);
                    }
                    VexOverseerReach_scanStmts(rt, curFi, (*s).as.switchStmt.cases[c].body,
                                               (*s).as.switchStmt.cases[c].bodyCount);
                }
                break;
            case VEX_STMT_DECONSTRUCT:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.decon.target);
                if ((*s).as.decon.replacement) {
                    VexOverseerReach_scanExpr(rt, curFi, (*s).as.decon.replacement);
                }
                VexOverseerReach_markNameEverywhere(rt, VexStr_fromC("close"));
                break;
            case VEX_STMT_EXPR:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.exprStmt.expr);
                break;
            case VEX_STMT_BLOCK:
                VexOverseerReach_scanStmts(rt, curFi, (*s).as.block.stmts, (*s).as.block.count);
                break;
            default:
                break;
        }
    }
}

static fn VexOverseer_computeReachability(VexOverseer *ov)
{
    bytes fileCount = (*ov).fileCount;
    if (fileCount == 0u) {
        return;
    }
    VexOverseerReach rt;
    rt.files = (*ov).files;
    rt.fileCount = fileCount;
    rt.changed = true;
    rt.marked = (bool**) VexCompilerArena_alloc((*ov).arena, fileCount * sizeof(bool*));
    rt.scanned = (bool**) VexCompilerArena_alloc((*ov).arena, fileCount * sizeof(bool*));
    for (bytes fi = 0u; fi < fileCount; fi++) {
        bytes mc = (*ov).files[fi].methodCount;
        if (mc > 0u) {
            rt.marked[fi] = (bool*) VexCompilerArena_alloc((*ov).arena, mc * sizeof(bool));
            rt.scanned[fi] = (bool*) VexCompilerArena_alloc((*ov).arena, mc * sizeof(bool));
            memset(rt.marked[fi], 0, mc * sizeof(bool));
            memset(rt.scanned[fi], 0, mc * sizeof(bool));
        } else {
            rt.marked[fi] = nullptr;
            rt.scanned[fi] = nullptr;
        }
    }

    bool hasEntryMain = false;
    if (!(*ov).isLib) {
        for (bytes m = 0u; m < (*ov).files[0].methodCount; m++) {
            if (!(*ov).files[0].methods[m].hasSelf &&
                VexStr_equalsC((*ov).files[0].methods[m].name, "main")) {
                hasEntryMain = true;
                break;
            }
        }
    }

    for (bytes fi = 0u; fi < fileCount; fi++) {
        for (bytes k = 0u; k < (*ov).files[fi].modVarCount; k++) {
            if (!(*ov).files[fi].modVars[k].isIntrinsic) {
                VexOverseerReach_scanExpr(&rt, fi, (*ov).files[fi].modVars[k].init);
            }
        }
    }

    if (hasEntryMain) {
        for (bytes m = 0u; m < (*ov).files[0].methodCount; m++) {
            if (!(*ov).files[0].methods[m].hasSelf &&
                (VexStr_equalsC((*ov).files[0].methods[m].name, "main") ||
                 (*ov).files[0].methods[m].isTest)) {
                VexOverseerReach_mark(&rt, 0u, m);
            }
        }
    } else {
        for (bytes fi = 0u; fi < fileCount; fi++) {
            for (bytes m = 0u; m < (*ov).files[fi].methodCount; m++) {
                if (!(*ov).files[fi].methods[m].isPrivate &&
                    !(*ov).files[fi].methods[m].isIntrinsic &&
                    !(*ov).files[fi].methods[m].isAbstract) {
                    VexOverseerReach_mark(&rt, fi, m);
                }
            }
        }
    }

    for (bytes fi = 0u; fi < fileCount; fi++) {
        for (bytes k = 0u; k < (*ov).files[fi].implEntryCount; k++) {
            bytes ofi = 0u;
            if (VexOverseerReach_findFile(&rt, (*ov).files[fi].implEntries[k].ownerClass, &ofi)) {
                VexOverseerReach_markByName(&rt, ofi, (*ov).files[fi].implEntries[k].methodName);
            }
        }
        if ((*ov).files[fi].genericParamCount > 0u) {
            for (bytes m = 0u; m < (*ov).files[fi].methodCount; m++) {
                if (!(*ov).files[fi].methods[m].isPrivate &&
                    !(*ov).files[fi].methods[m].isIntrinsic &&
                    !(*ov).files[fi].methods[m].isAbstract) {
                    VexOverseerReach_mark(&rt, fi, m);
                }
            }
        }
        if ((*ov).files[fi].parentName.len == 0u) {
            continue;
        }
        bytes pfi = 0u;
        if (!VexOverseerReach_findFile(&rt, (*ov).files[fi].parentName, &pfi)) {
            continue;
        }
        for (bytes m = 0u; m < (*ov).files[fi].methodCount; m++) {
            readonly VexMethod *cm = &(*ov).files[fi].methods[m];
            if ((*cm).isPrivate || (*cm).isConstruct || !(*cm).hasSelf) {
                continue;
            }
            for (bytes pm = 0u; pm < (*ov).files[pfi].methodCount; pm++) {
                if ((*ov).files[pfi].methods[pm].isAbstract &&
                    VexStr_equals((*ov).files[pfi].methods[pm].name, (*cm).name)) {
                    VexOverseerReach_mark(&rt, fi, m);
                    break;
                }
            }
        }
    }

    while (rt.changed) {
        rt.changed = false;
        for (bytes fi = 0u; fi < fileCount; fi++) {
            for (bytes m = 0u; m < (*ov).files[fi].methodCount; m++) {
                if (rt.marked[fi][m] && !rt.scanned[fi][m]) {
                    rt.scanned[fi][m] = true;
                    if (!(*ov).files[fi].methods[m].isIntrinsic &&
                        !(*ov).files[fi].methods[m].isExtern &&
                        !(*ov).files[fi].methods[m].isAbstract) {
                        VexOverseerReach_scanStmts(
                            &rt, fi,
                            (*ov).files[fi].methods[m].body,
                            (*ov).files[fi].methods[m].bodyCount);
                    }
                }
            }
        }
    }

    (*ov).liveMethods = rt.marked;
}

/**
 * Runs the Overseer metadata, structural validation, and reachability pass.
 * @param ov        overseer state to initialize and populate
 * @param arena     compiler arena for metadata allocations
 * @param files     parsed VexFile units
 * @param fileCount number of parsed units
 * @param isLib     true when building a static library (all non-private methods live)
 * @return true when structural metadata checks pass with zero errors
 */
bool vex_overseer_run(VexOverseer *ov, VexCompilerArena *arena,
                      readonly VexFile *files, bytes fileCount, bool isLib)
{
    memset(ov, 0, sizeof(VexOverseer));
    (*ov).arena = arena;
    (*ov).files = files;
    (*ov).fileCount = fileCount;
    (*ov).isLib = isLib;

    bool ok = true;

    if (fileCount > 0u) {
        u8 *impColor = (u8*) VexCompilerArena_alloc(arena, fileCount * sizeof(u8));
        memset(impColor, 0, fileCount * sizeof(u8));
        for (bytes i = 0u; i < fileCount; i++) {
            if (impColor[i] == 0u) {
                VexOverseer_importDfs(ov, i, impColor, &ok);
            }
        }
    }

    for (bytes i = 0u; i < fileCount; i++) {
        if (files[i].outerClassName.len > 0u) {
            continue;
        }
        for (bytes j = i + 1u; j < fileCount; j++) {
            if (files[j].outerClassName.len > 0u) {
                continue;
            }
            if (VexOverseer_samePathCaseInsensitive(files[i].filename, files[j].filename)) {
                vex_err_name_case_insensitive_duplicate_file_collision(files[j].filename, files[i].filename);
                ok = false;
            }
        }
    }

    for (bytes i = 0u; i < fileCount; i++) {
        if (files[i].outerClassName.len > 0u || !files[i].isDocument) {
            continue;
        }
        for (bytes j = i + 1u; j < fileCount; j++) {
            if (files[j].outerClassName.len > 0u || !files[j].isDocument) {
                continue;
            }
            if (VexStr_equals(files[i].packageName, files[j].packageName)) {
                vex_diag_emit_raw(VEX_DIAG_ERR, files[j].filename, 1u, 1u,
                        "%s:1:1: error: [DOC]: duplicate #document file in package '%.*s' (already declared in '%s')\n",
                        files[j].filename,
                        (i32) files[j].packageName.len,
                        files[j].packageName.data ? files[j].packageName.data : "",
                        files[i].filename);
                ok = false;
            }
        }
    }

    VexOverseer_resolveAnnotDecls(ov, &ok);

    for (bytes i = 0u; i < fileCount; i++) {
        readonly VexFile *f = &files[i];
        readonly VexFile *parent = nullptr;


        if (!(*f).isFromVexc && (*f).outerClassName.len == 0u && (*f).className.len > 0u &&
            !VexOverseer_filenameMatchesClass((*f).filename, (*f).className) &&
            !((*f).primitiveAlias.len > 0u &&
              VexOverseer_filenameMatchesClass((*f).filename, (*f).primitiveAlias))) {
            vex_err_name_filename_must_match_class_case((*f).filename, VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
            ok = false;
        } else if (!(*f).isFromVexc && (*f).isDocument && (*f).className.len == 0u && (*f).packageName.len > 0u) {
            VexStr lastSeg = (*f).packageName;
            for (bytes k = (*f).packageName.len; k > 0u; k--) {
                if ((*f).packageName.data[k - 1u] == '.') {
                    lastSeg.data = (*f).packageName.data + k;
                    lastSeg.len = (*f).packageName.len - k;
                    break;
                }
            }
            if (!VexOverseer_filenameMatchesClass((*f).filename, lastSeg)) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, 1u, 1u,
                        "%s:1:1: error: [DOC]: pure #document filename must match package name '%.*s'\n",
                        (*f).filename, (i32) lastSeg.len, lastSeg.data);
                ok = false;
            }
        }

        if ((*f).className.len > 0u && VexOverseer_isReservedIdent((*f).className)) {
            vex_err_lex_004_class_shadows_reserved_primitive_type((*f).filename, VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
            ok = false;
        }


        if (!VexOverseer_packageValidFormat((*f).packageName)) {
            vex_err_pkg_invalid_package_format((*f).filename, VexStr_fromParts((*f).packageName.data, (bytes)((i32) (*f).packageName.len)));
            ok = false;
        } else if (!(*f).isFromVexc && !VexOverseer_packageMatchesPath((*f).filename, (*f).packageName)) {
            vex_err_pkg_package_does_not_match_directory((*f).filename, VexStr_fromParts((*f).packageName.data, (bytes)((i32) (*f).packageName.len)));
            ok = false;
        }

        for (bytes imp = 0u; imp < (*f).importCount; imp++) {
            if ((*f).imports[imp].isExtern && !(*f).imports[imp].isVexc) {
                continue;
            }
            readonly VexFile *ic = vex_overseer_find_class(ov, (*f).imports[imp].className);
            if (ic && ic != f) {
                if ((*ic).isPrivate) {
                    vex_err_vis_cannot_import_private_class((*f).filename, (u32)((*f).imports[imp].line), VexStr_fromParts((*ic).className.data, (bytes)((i32) (*ic).className.len)));
                    ok = false;
                } else if ((*ic).isInternal && !vex_overseer_internal_visible((*f).packageName, (*ic).packageName)) {
                    vex_err_vis_cannot_import_internal_class_another((*f).filename, (u32)((*f).imports[imp].line), VexStr_fromParts((*ic).className.data, (bytes)((i32) (*ic).className.len)));
                    ok = false;
                }
            }
            for (bytes j = imp + 1u; j < (*f).importCount; j++) {
                if (VexStr_equals((*f).imports[imp].path, (*f).imports[j].path)) {
                    vex_err_pkg_duplicate_import((*f).filename, (u32)((*f).imports[j].line), VexStr_fromParts((*f).imports[j].path.data, (bytes)((i32) (*f).imports[j].path.len)));
                    ok = false;
                }
            }
        }

        VexOverseer_checkAnnotUses(ov, f, (*f).annots, (*f).annotCount, &ok);

        if ((*f).isAbstract && (*f).isFinal) {
            vex_err_abstract_class_cannot_both_abstract_final((*f).filename, VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
            ok = false;
        }
        if ((*f).isPrimitive && (*f).isAbstract) {
            vex_err_primitive_primitive_class_cannot_abstract((*f).filename, VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
            ok = false;
        }
        if ((*f).isPrimitive && (*f).parentName.len > 0u) {
            vex_err_primitive_primitive_class_cannot_inherit((*f).filename, VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)), VexStr_fromParts((*f).parentName.data, (bytes)((i32) (*f).parentName.len)));
            ok = false;
        }
        if ((*f).isScalar && (*f).isAbstract) {
            vex_err_scalar_scalar_class_cannot_abstract((*f).filename, VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
            ok = false;
        }
        if ((*f).isScalar && (*f).parentName.len > 0u) {
            vex_err_scalar_scalar_class_cannot_inherit((*f).filename, VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)), VexStr_fromParts((*f).parentName.data, (bytes)((i32) (*f).parentName.len)));
            ok = false;
        }
        if ((*f).isScalar && !(*f).hasStruct) {
            vex_err_scalar_scalar_class_requires_struct((*f).filename, VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
            ok = false;
        }

        if ((*f).parentName.len > 0u) {
            parent = vex_overseer_find_class(ov, (*f).parentName);
            if (!parent) {
                vex_err_inherit_parent_parent_class_not_found_build((*f).filename, VexStr_fromParts((*f).parentName.data, (bytes)((i32) (*f).parentName.len)));
                ok = false;
            } else if ((*parent).isPrimitive) {
                vex_err_primitive_cannot_inherit_primitive_class((*f).filename, VexStr_fromParts((*parent).className.data, (bytes)((i32) (*parent).className.len)));
                ok = false;
            } else if ((*parent).isScalar) {
                vex_err_scalar_cannot_inherit_scalar_class((*f).filename, VexStr_fromParts((*parent).className.data, (bytes)((i32) (*parent).className.len)));
                ok = false;
            } else if ((*parent).isFinal) {
                vex_err_final_cannot_inherit_final_class((*f).filename, VexStr_fromParts((*parent).className.data, (bytes)((i32) (*parent).className.len)));
                ok = false;
            } else if (!(*parent).isAbstract) {
                vex_err_inherit_cannot_inherit_non_abstract_class((*f).filename, VexStr_fromParts((*parent).className.data, (bytes)((i32) (*parent).className.len)));
                ok = false;
            } else {
                readonly VexFile *walk = parent;
                for (bytes hop = 0u; walk && hop <= fileCount; hop++) {
                    if (walk == f) {
                        vex_err_cycle_circular_inheritance_cycle_involving((*f).filename, VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
                        ok = false;
                        break;
                    }
                    if ((*walk).parentName.len == 0u) {
                        break;
                    }
                    walk = vex_overseer_find_class(ov, (*walk).parentName);
                }
                if (!(*f).isAbstract) {
                    readonly VexFile *anc = parent;
                    for (bytes hop = 0u; anc && hop <= fileCount; hop++) {
                        for (bytes am = 0u; am < (*anc).methodCount; am++) {
                            if ((*anc).methods[am].isAbstract &&
                                !vex_overseer_find_method(f, (*anc).methods[am].name)) {
                                vex_err_abstract_concrete_class_must_implement_abstract((*f).filename, VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)), VexStr_fromParts((*anc).methods[am].name.data, (bytes)((i32) (*anc).methods[am].name.len)), VexStr_fromParts((*anc).className.data, (bytes)((i32) (*anc).className.len)));
                                ok = false;
                            }
                        }
                        if ((*anc).parentName.len == 0u || anc == f) {
                            break;
                        }
                        anc = vex_overseer_find_class(ov, (*anc).parentName);
                    }
                }
            }
        }

        if ((*f).inheritsStruct && (*f).parentName.len == 0u) {
            vex_err_inherit_parent_inherits_inside_struct_requires_parent((*f).filename);
            ok = false;
        }

        for (bytes gp = 0u; gp < (*f).genericParamCount; gp++) {
            VexStr gpName = (*f).genericParams[gp];
            for (bytes gp2 = gp + 1u; gp2 < (*f).genericParamCount; gp2++) {
                if (VexStr_equals(gpName, (*f).genericParams[gp2])) {
                    vex_err_generic_duplicate_generic_type_parameter((*f).filename, VexStr_fromParts(gpName.data, (bytes)((i32) gpName.len)), VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
                    ok = false;
                }
            }
            if ((*f).outerClassName.len > 0u) {
                readonly VexFile *outerCls = vex_overseer_find_class(ov, (*f).outerClassName);
                if (outerCls) {
                    for (bytes og = 0u; og < (*outerCls).genericParamCount; og++) {
                        if (VexStr_equals(gpName, (*outerCls).genericParams[og])) {
                            vex_err_generic_nested_class_generic_parameter_shadows((*f).filename, VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)), VexStr_fromParts(gpName.data, (bytes)((i32) gpName.len)), VexStr_fromParts((*outerCls).className.data, (bytes)((i32) (*outerCls).className.len)));
                            ok = false;
                        }
                    }
                }
            }
        }

        for (bytes ei = 0u; ei < (*f).enumCount; ei++) {
            readonly VexEnumDecl *ed = &(*f).enums[ei];
            for (bytes v1 = 0u; v1 < (*ed).variantCount; v1++) {
                for (bytes v2 = v1 + 1u; v2 < (*ed).variantCount; v2++) {
                    if (VexStr_equals((*ed).variants[v1], (*ed).variants[v2])) {
                        vex_err_enum_duplicate_enum_variant((*f).filename, (u32)((*ed).line), VexStr_fromParts((*ed).variants[v2].data, (bytes)((i32) (*ed).variants[v2].len)), VexStr_fromParts((*ed).name.data, (bytes)((i32) (*ed).name.len)));
                        ok = false;
                    }
                }
            }
        }

        for (bytes mi = 0u; mi < (*f).modVarCount; mi++) {
            readonly VexModuleVar *mv = &(*f).modVars[mi];
            if (VexOverseer_isReservedIdent((*mv).name) &&
                !(VexStr_equalsC((*f).className, "Primitive") &&
                  (VexStr_equalsC((*mv).name, "true") || VexStr_equalsC((*mv).name, "false") ||
                   VexStr_equalsC((*mv).name, "null")))) {
                vex_err_lex_004_field_shadows_reserved_primitive((*f).filename, (u32)((*mv).line), VexStr_fromParts((*mv).name.data, (bytes)((i32) (*mv).name.len)));
                ok = false;
            }
            if ((*mv).isAtomic && !VexOverseer_isScalarAtomicType((*mv).typeName, (*mv).isSlice)) {
                vex_err_atomic_atomic_only_valid_scalar_numeric_file_line((*f).filename, (u32)((*mv).line), VexStr_fromParts((*mv).typeName.data, (bytes)((i32) (*mv).typeName.len)), (*mv).isSlice ? "[]" : "");
                ok = false;
            }
            if ((*mv).genericArgCount > 0u) {
                for (bytes ga = 0u; ga < (*mv).genericArgCount; ga++) {
                    if (VexStr_equalsC((*mv).genericArgs[ga], "any") || VexStr_equalsC((*mv).genericArgs[ga], "any[]")) {
                        vex_err_generic_any_opaque_pointer_not_concrete_file_line((*f).filename, (u32)((*mv).line), VexStr_fromParts((*mv).typeName.data, (bytes)((i32) (*mv).typeName.len)));
                        ok = false;
                    }
                }
                readonly VexFile *gc = vex_overseer_find_class(ov, (*mv).typeName);
                bool arityBad = gc && ((*gc).hasVariadicGeneric
                                           ? ((*mv).genericArgCount + 1u < (*gc).genericParamCount)
                                           : ((*gc).genericParamCount != (*mv).genericArgCount));
                if (arityBad) {
                    vex_err_generic_class_expects_generic_type_argument_file_line((*f).filename, (u32)((*mv).line), VexStr_fromParts((*gc).className.data, (bytes)((i32) (*gc).className.len)), (bytes)((*gc).genericParamCount), (bytes)((*mv).genericArgCount));
                    ok = false;
                }
                VexOverseer_checkGenericHandleBounds(ov, f, (*mv).typeName, (*mv).genericArgs,
                                                     (*mv).genericArgCount, (*mv).line, &ok);
            }
        }

        for (bytes fi = 0u; fi < (*f).fieldCount; fi++) {
            if ((*f).isPrimitive && !(*f).fields[fi].isSlice &&
                VexStr_equals((*f).fields[fi].typeName, (*f).className)) {
                vex_err_primitive_primitive_class_cannot_contain_direct((*f).filename, (u32)((*f).fields[fi].line), VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)), VexStr_fromParts((*f).fields[fi].name.data, (bytes)((i32) (*f).fields[fi].name.len)));
                ok = false;
            }
            if ((*f).isScalar) {
                if ((*f).fields[fi].isFnField) {
                    vex_err_scalar_scalar_class_field_fn_forbidden((*f).filename, (u32)((*f).fields[fi].line), VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)), VexStr_fromParts((*f).fields[fi].name.data, (bytes)((i32) (*f).fields[fi].name.len)));
                    ok = false;
                } else if ((*f).fields[fi].isSlice) {
                    vex_err_scalar_scalar_class_field_slice_forbidden((*f).filename, (u32)((*f).fields[fi].line), VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)), VexStr_fromParts((*f).fields[fi].name.data, (bytes)((i32) (*f).fields[fi].name.len)), VexStr_fromParts((*f).fields[fi].typeName.data, (bytes)((i32) (*f).fields[fi].typeName.len)));
                    ok = false;
                } else if (!VexOverseer_isScalarGenericArg(ov, f, (*f).fields[fi].typeName)) {
                    vex_err_scalar_scalar_class_field_non_scalar((*f).filename, (u32)((*f).fields[fi].line), VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)), VexStr_fromParts((*f).fields[fi].name.data, (bytes)((i32) (*f).fields[fi].name.len)), VexStr_fromParts((*f).fields[fi].typeName.data, (bytes)((i32) (*f).fields[fi].typeName.len)));
                    ok = false;
                } else {
                    readonly VexFile *fcls = vex_overseer_find_class(ov, (*f).fields[fi].typeName);
                    if (fcls && (*fcls).isScalar && VexOverseer_scalarHasCycle(ov, f, fcls, 0u)) {
                        vex_err_scalar_scalar_class_cyclic_field((*f).filename, (u32)((*f).fields[fi].line), VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)), VexStr_fromParts((*f).fields[fi].name.data, (bytes)((i32) (*f).fields[fi].name.len)));
                        ok = false;
                    }
                }
            }
            if (VexOverseer_isReservedIdent((*f).fields[fi].name)) {
                vex_err_lex_004_field_shadows_reserved_primitive((*f).filename, (u32)((*f).fields[fi].line), VexStr_fromParts((*f).fields[fi].name.data, (bytes)((i32) (*f).fields[fi].name.len)));
                ok = false;
            }
            VexOverseer_checkAnnotUses(ov, f, (*f).fields[fi].annots, (*f).fields[fi].annotCount, &ok);
            if ((*f).fields[fi].typeName.len > 0u &&
                !vex_overseer_is_known_type(ov, f, (*f).fields[fi].typeName)) {
                vex_err_type_unknown_type((*f).filename, (u32)((*f).fields[fi].line),
                                          VexStr_fromParts((*f).fields[fi].typeName.data, (bytes)((i32) (*f).fields[fi].typeName.len)));
                ok = false;
            }
            if ((*f).fields[fi].isAtomic &&
                !VexOverseer_isScalarAtomicType((*f).fields[fi].typeName, (*f).fields[fi].isSlice)) {
                vex_err_atomic_atomic_field_requires_scalar_numeric((*f).filename, (u32)((*f).fields[fi].line), VexStr_fromParts((*f).fields[fi].name.data, (bytes)((i32) (*f).fields[fi].name.len)), VexStr_fromParts((*f).fields[fi].typeName.data, (bytes)((i32) (*f).fields[fi].typeName.len)), (*f).fields[fi].isSlice ? "[]" : "");
                ok = false;
            }
            if ((*f).fields[fi].genericArgCount > 0u) {
                for (bytes ga = 0u; ga < (*f).fields[fi].genericArgCount; ga++) {
                    if (VexStr_equalsC((*f).fields[fi].genericArgs[ga], "any") || VexStr_equalsC((*f).fields[fi].genericArgs[ga], "any[]")) {
                        vex_err_generic_any_opaque_pointer_not_concrete_file_line((*f).filename, (u32)((*f).fields[fi].line), VexStr_fromParts((*f).fields[fi].typeName.data, (bytes)((i32) (*f).fields[fi].typeName.len)));
                        ok = false;
                    }
                }
                readonly VexFile *gc = vex_overseer_find_class(ov, (*f).fields[fi].typeName);
                bool arityBad = gc && ((*gc).hasVariadicGeneric
                                           ? ((*f).fields[fi].genericArgCount + 1u < (*gc).genericParamCount)
                                           : ((*gc).genericParamCount != (*f).fields[fi].genericArgCount));
                if (arityBad) {
                    vex_err_generic_class_expects_generic_type_argument_file_line((*f).filename, (u32)((*f).fields[fi].line), VexStr_fromParts((*gc).className.data, (bytes)((i32) (*gc).className.len)), (bytes)((*gc).genericParamCount), (bytes)((*f).fields[fi].genericArgCount));
                    ok = false;
                }
                VexOverseer_checkGenericHandleBounds(ov, f, (*f).fields[fi].typeName,
                                                     (*f).fields[fi].genericArgs,
                                                     (*f).fields[fi].genericArgCount,
                                                     (*f).fields[fi].line, &ok);
            }
            if (parent && vex_overseer_find_field(ov, parent, (*f).fields[fi].name, nullptr) != nullptr) {
                vex_err_scope_duplicate_struct_field((*f).filename, (u32)((*f).fields[fi].line), VexStr_fromParts((*f).fields[fi].name.data, (bytes)((i32) (*f).fields[fi].name.len)), VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
                ok = false;
            }
            for (bytes fj = fi + 1u; fj < (*f).fieldCount; fj++) {
                if (VexStr_equals((*f).fields[fi].name, (*f).fields[fj].name)) {
                    vex_err_scope_duplicate_struct_field((*f).filename, (u32)((*f).fields[fj].line), VexStr_fromParts((*f).fields[fj].name.data, (bytes)((i32) (*f).fields[fj].name.len)), VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
                    ok = false;
                }
            }
        }

        for (bytes mv = 0u; mv < (*f).modVarCount; mv++) {
            if ((*f).modVars[mv].typeName.len > 0u &&
                !vex_overseer_is_known_type(ov, f, (*f).modVars[mv].typeName)) {
                vex_err_type_unknown_type((*f).filename, (u32)((*f).modVars[mv].line),
                                          VexStr_fromParts((*f).modVars[mv].typeName.data, (bytes)((i32) (*f).modVars[mv].typeName.len)));
                ok = false;
            }
        }

        for (bytes m = 0u; m < (*f).methodCount; m++) {
            readonly VexMethod *meth = &(*f).methods[m];
            VexOverseer_checkAnnotUses(ov, f, (*meth).annots, (*meth).annotCount, &ok);
            if (!(*meth).isConstruct && !(*meth).isDeconstruct &&
                (*meth).returnType.len > 0u &&
                !vex_overseer_is_known_type(ov, f, (*meth).returnType)) {
                vex_err_type_unknown_type((*f).filename, (u32)((*meth).line),
                                          VexStr_fromParts((*meth).returnType.data, (bytes)((i32) (*meth).returnType.len)));
                ok = false;
            }
            for (bytes mp = 0u; mp < (*meth).paramCount; mp++) {
                if (!(*meth).params[mp].isSelf && !(*meth).params[mp].isFnParam &&
                    (*meth).params[mp].typeName.len > 0u &&
                    !vex_overseer_is_known_type(ov, f, (*meth).params[mp].typeName)) {
                    readonly VexParamDecl *pDecl = nullptr;
                    readonly VexParamVariant *pVar = vex_overseer_find_param_variant_unqualified(
                        ov, f, (*meth).params[mp].typeName, &pDecl, nullptr, nullptr);
                    if (pDecl && pVar && (*meth).params[mp].paramVariantName.len == 0u) {
                        if (VexStr_equals((*meth).name, (*meth).params[mp].typeName)) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32)((*meth).params[mp].line), 1u,
                                              "[PARAM-QUAL]: function '%.*s' collides with param variant '%.*s'; qualify the parameter type as '%.*s.%.*s'",
                                              (i32) (*meth).name.len, (*meth).name.data,
                                              (i32) (*meth).params[mp].typeName.len, (*meth).params[mp].typeName.data,
                                              (i32) (*pDecl).name.len, (*pDecl).name.data,
                                              (i32) (*pVar).name.len, (*pVar).name.data);
                            ok = false;
                        }
                        continue;
                    }
                    vex_err_type_unknown_type((*f).filename, (u32)((*meth).params[mp].line),
                                              VexStr_fromParts((*meth).params[mp].typeName.data, (bytes)((i32) (*meth).params[mp].typeName.len)));
                    ok = false;
                }
            }
            if ((*meth).isIntrinsic && ((*meth).isAbstract || (*meth).isGetter || (*meth).isSetter)) {
                vex_err_intrinsic_intrinsic_cannot_combined_abstract_getter((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                ok = false;
            }
            if ((*meth).isInterface) {
                if (!(*f).isAbstract) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32)((*meth).line), 1u,
                            "%s:%u:1: error: [REFLECT]: #reflect method '%.*s' must be declared inside an abstract class\n",
                            (*f).filename, (u32)((*meth).line),
                            (i32) (*meth).name.len, (*meth).name.data);
                    ok = false;
                }
                if (!(*meth).hasSelf || (*meth).paramCount == 0u || !(*meth).params[0].isSelf) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32)((*meth).line), 1u,
                            "%s:%u:1: error: [REFLECT]: #reflect method '%.*s' must take 'self' as parameter 0\n",
                            (*f).filename, (u32)((*meth).line),
                            (i32) (*meth).name.len, (*meth).name.data);
                    ok = false;
                }
                if ((*meth).isPrivate || (*meth).isAbstract || (*meth).isIntrinsic || (*meth).isExtern) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32)((*meth).line), 1u,
                            "%s:%u:1: error: [REFLECT]: #reflect method '%.*s' cannot be private, abstract, #intrinsic, or #extern\n",
                            (*f).filename, (u32)((*meth).line),
                            (i32) (*meth).name.len, (*meth).name.data);
                    ok = false;
                }
            }
            if ((*meth).isPrimitive && (!(*meth).isIntrinsic || (!(*meth).isPrivate && !VexStr_equalsC((*f).className, "Primitive")))) {
                vex_err_primitive_primitive_method_must_also_intrinsic((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                ok = false;
            }
            if ((*meth).isGetter && (*meth).isSetter) {
                vex_err_getter_method_cannot_both_getter_setter((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                ok = false;
            }
            if ((*meth).isGetter) {
                if ((*meth).isAbstract || !(*meth).hasSelf || (*meth).returnType.len == 0u ||
                    VexStr_equalsC((*meth).returnType, "fn")) {
                    vex_err_getter_getter_must_non_abstract_instance((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                    ok = false;
                }
            }
            if ((*meth).isSetter) {
                if ((*meth).isAbstract || !(*meth).hasSelf || (*meth).paramCount < 2u) {
                    vex_err_setter_setter_must_non_abstract_instance((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                    ok = false;
                }
            }
            for (bytes vp = 0u; vp < (*meth).paramCount; vp++) {
                if ((*meth).params[vp].isVariadic && vp + 1u < (*meth).paramCount) {
                    vex_err_varargs_variadic_parameter_must_last_parameter((*f).filename, (u32)((*meth).params[vp].line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                    ok = false;
                }
                if ((*meth).params[vp].genericArgCount > 0u) {
                    for (bytes ga = 0u; ga < (*meth).params[vp].genericArgCount; ga++) {
                        if (VexStr_equalsC((*meth).params[vp].genericArgs[ga], "any") || VexStr_equalsC((*meth).params[vp].genericArgs[ga], "any[]")) {
                            vex_err_generic_any_opaque_pointer_not_concrete_file_line((*f).filename, (u32)((*meth).params[vp].line), VexStr_fromParts((*meth).params[vp].typeName.data, (bytes)((i32) (*meth).params[vp].typeName.len)));
                            ok = false;
                        }
                    }
                    readonly VexFile *gc = vex_overseer_find_class(ov, (*meth).params[vp].typeName);
                    bool arityBad = gc && ((*gc).hasVariadicGeneric
                                               ? ((*meth).params[vp].genericArgCount + 1u < (*gc).genericParamCount)
                                               : ((*gc).genericParamCount != (*meth).params[vp].genericArgCount));
                    if (arityBad) {
                        vex_err_generic_class_expects_generic_type_argument_file_line((*f).filename, (u32)((*meth).params[vp].line), VexStr_fromParts((*gc).className.data, (bytes)((i32) (*gc).className.len)), (bytes)((*gc).genericParamCount), (bytes)((*meth).params[vp].genericArgCount));
                        ok = false;
                    }
                    VexOverseer_checkGenericHandleBounds(ov, f, (*meth).params[vp].typeName,
                                                         (*meth).params[vp].genericArgs,
                                                         (*meth).params[vp].genericArgCount,
                                                         (*meth).params[vp].line, &ok);
                }
                if ((*meth).params[vp].isAtomic &&
                    !VexOverseer_isScalarAtomicType((*meth).params[vp].typeName, (*meth).params[vp].isSlice)) {
                    vex_err_atomic_atomic_parameter_requires_scalar_numeric((*f).filename, (u32)((*meth).params[vp].line), VexStr_fromParts((*meth).params[vp].name.data, (bytes)((i32) (*meth).params[vp].name.len)));
                    ok = false;
                }
            }
            for (bytes ga = 0u; ga < (*meth).returnGenericArgCount; ga++) {
                if (VexStr_equalsC((*meth).returnGenericArgs[ga], "any") || VexStr_equalsC((*meth).returnGenericArgs[ga], "any[]")) {
                    vex_err_generic_any_opaque_pointer_not_concrete_file_line((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).returnType.data, (bytes)((i32) (*meth).returnType.len)));
                    ok = false;
                }
            }
            if ((*meth).returnGenericArgCount > 0u) {
                VexOverseer_checkGenericHandleBounds(ov, f, (*meth).returnType,
                                                     (*meth).returnGenericArgs,
                                                     (*meth).returnGenericArgCount,
                                                     (*meth).line, &ok);
            }
            if ((*meth).isTest) {
                bool validTestSig = !(*meth).hasSelf && !(*meth).isAbstract && !(*meth).isIntrinsic &&
                                    !(*meth).isExtern && VexStr_equalsC((*meth).name, "main") &&
                                    VexStr_equalsC((*meth).returnType, "i32") && !(*meth).returnIsSlice &&
                                    (*meth).paramCount == 0u;
                if (!validTestSig) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32) (*meth).line, 1u,
                                      "%s:%u:1: error [TEST]: #test method must be declared as 'i32 main()' with zero parameters\n",
                                      (*f).filename, (u32) (*meth).line);
                    ok = false;
                }
            } else if (!(*meth).hasSelf && !(*meth).isExtern && !(*meth).isIntrinsic &&
                       !(*meth).isAbstract && VexStr_equalsC((*meth).name, "main")) {
                bool validRet = VexStr_equalsC((*meth).returnType, "i32") && !(*meth).returnIsSlice;
                bool validNoArgs = ((*meth).paramCount == 0u);
                bool validVarArgs = ((*meth).paramCount == 1u &&
                                     !(*meth).params[0].isSelf &&
                                     VexStr_equalsC((*meth).params[0].typeName, "string") &&
                                     (*meth).params[0].isVariadic &&
                                     !(*meth).params[0].isSlice);
                if (!validRet || (!validNoArgs && !validVarArgs)) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32) (*meth).line, 1u,
                                      "%s:%u:1: error [MAIN]: entry point 'main' must be 'i32 main()' or 'i32 main(string... args)' (use 'string... args', not 'string[]')\n",
                                      (*f).filename, (u32) (*meth).line);
                    ok = false;
                }
            }
            if (!(*meth).isConstruct && !(*meth).isDeconstruct && !(*meth).isExtern && !(*meth).isTest && (*meth).name.len > 0u) {
                bytes sameNameCount = 0u;
                for (bytes k = 0u; k < (*f).methodCount; k++) {
                    readonly VexMethod *other = &(*f).methods[k];
                    if (!(*other).isConstruct && !(*other).isDeconstruct && !(*other).isExtern &&
                        !(*other).isTest && VexStr_equals((*other).name, (*meth).name)) {
                        sameNameCount = sameNameCount + 1u;
                    }
                }
                if (sameNameCount >= 2u) {
                    bool hasOverloadAnnot = false;
                    for (bytes ai = 0u; ai < (*meth).annotCount; ai++) {
                        if (VexStr_equalsC((*meth).annots[ai].name, "overload")) {
                            hasOverloadAnnot = true;
                            break;
                        }
                    }
                    if (!hasOverloadAnnot) {
                        vex_diag_emit_raw(VEX_DIAG_WARN, (*f).filename, (u32) (*meth).line, 0u,
                                          "%s:%u: warning [W-OVERLOAD]: method '%.*s.%.*s' is overloaded; add #overload for readability\n",
                                          (*f).filename, (u32) (*meth).line,
                                          (i32) (*f).className.len, (*f).className.data,
                                          (i32) (*meth).name.len, (*meth).name.data);
                    }
                }
                for (bytes k = m + 1u; k < (*f).methodCount; k++) {
                    readonly VexMethod *other = &(*f).methods[k];
                    if (!(*other).isConstruct && !(*other).isDeconstruct && !(*other).isExtern &&
                        !(*other).isTest && VexStr_equals((*other).name, (*meth).name) &&
                        (*other).paramCount == (*meth).paramCount &&
                        (*other).isVariadic == (*meth).isVariadic) {
                        bool sameSig = true;
                        for (bytes p = 0u; p < (*meth).paramCount; p++) {
                            if (!VexStr_equals((*meth).params[p].typeName, (*other).params[p].typeName) ||
                                !VexStr_equals((*meth).params[p].paramVariantName, (*other).params[p].paramVariantName) ||
                                (*meth).params[p].isSlice != (*other).params[p].isSlice ||
                                (*meth).params[p].genericArgCount != (*other).params[p].genericArgCount) {
                                sameSig = false;
                                break;
                            }
                            for (bytes g = 0u; g < (*meth).params[p].genericArgCount; g++) {
                                if (!VexStr_equals((*meth).params[p].genericArgs[g], (*other).params[p].genericArgs[g])) {
                                    sameSig = false;
                                    break;
                                }
                            }
                            if (!sameSig) {
                                break;
                            }
                        }
                        bool sameRet = VexStr_equals((*meth).returnType, (*other).returnType) &&
                                       (*meth).returnIsSlice == (*other).returnIsSlice &&
                                       (*meth).returnGenericArgCount == (*other).returnGenericArgCount;
                        if (sameRet) {
                            for (bytes g = 0u; g < (*meth).returnGenericArgCount; g++) {
                                if (!VexStr_equals((*meth).returnGenericArgs[g], (*other).returnGenericArgs[g])) {
                                    sameRet = false;
                                    break;
                                }
                            }
                        }
                        if (sameSig && sameRet) {
                            vex_err_overload_duplicate_method_identical_parameter_signature((*f).filename, (u32)((*other).line), VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)), VexStr_fromParts((*other).name.data, (bytes)((i32) (*other).name.len)));
                            ok = false;
                        }
                    }
                }
            }
            if (!(*meth).isIntrinsic && !(*meth).isAbstract && (*meth).isOverride) {
                bool isCloseableContract = (*f).isCloseable && VexStr_equalsC((*meth).name, "close");
                if (!parent && !isCloseableContract) {
                    vex_err_override_override_without_parent_class((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                    ok = false;
                } else if (parent) {
                    readonly VexMethod *pm = vex_overseer_find_method_ancestors(ov, parent, (*meth).name, nullptr);
                    if (!pm) {
                        vex_err_override_override_not_found_parent_class((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)), VexStr_fromParts((*parent).className.data, (bytes)((i32) (*parent).className.len)));
                        ok = false;
                    } else if ((*pm).isFinal) {
                        vex_err_final_cannot_override_final_method((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)), VexStr_fromParts((*parent).className.data, (bytes)((i32) (*parent).className.len)));
                        ok = false;
                    } else if (!VexOverseer_methodSigsMatch(meth, pm)) {
                        vex_err_override_override_signature_does_not_match((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                        ok = false;
                    }
                }
            }
            if ((*meth).isConstruct) {
                if (!vex_overseer_has_struct(ov, f)) {
                    vex_err_ctor_construct_requires_struct_block((*f).filename, (u32)((*meth).line), VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
                    ok = false;
                }
                for (bytes k = m + 1u; k < (*f).methodCount; k++) {
                    readonly VexMethod *other = &(*f).methods[k];
                    if ((*other).isConstruct &&
                        (*other).paramCount == (*meth).paramCount &&
                        (*other).isVariadic == (*meth).isVariadic) {
                        bool sameCtorSig = true;
                        for (bytes p = 0u; p < (*meth).paramCount; p++) {
                            readonly VexParam *pa = &(*meth).params[p];
                            readonly VexParam *pb = &(*other).params[p];
                            if ((*pa).isFnParam != (*pb).isFnParam) {
                                sameCtorSig = false;
                                break;
                            }
                            if ((*pa).isFnParam) {
                                if (!VexStr_equals((*pa).fnReturnType, (*pb).fnReturnType) ||
                                    (*pa).fnParamCount != (*pb).fnParamCount ||
                                    (*pa).fnParamHasPack != (*pb).fnParamHasPack) {
                                    sameCtorSig = false;
                                    break;
                                }
                                for (bytes fp = 0u; fp < (*pa).fnParamCount; fp++) {
                                    if (!VexStr_equals((*pa).fnParamTypes[fp], (*pb).fnParamTypes[fp])) {
                                        sameCtorSig = false;
                                        break;
                                    }
                                }
                                if (!sameCtorSig) {
                                    break;
                                }
                            } else if (!VexStr_equals((*pa).typeName, (*pb).typeName) ||
                                       (*pa).isSlice != (*pb).isSlice) {
                                sameCtorSig = false;
                                break;
                            }
                        }
                        if (sameCtorSig) {
                            vex_err_ctor_duplicate_construct_parameter((*f).filename, (u32)((*other).line), (bytes)((*meth).paramCount));
                            ok = false;
                        }
                    }
                }
            }
        }

        for (bytes k = 0u; k < (*f).implEntryCount; k++) {
            readonly VexImplEntry *ie = &(*f).implEntries[k];
            readonly VexFile *owner = vex_overseer_find_class(ov, (*ie).ownerClass);
            if (!owner) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32)((*ie).line), 1u,
                        "%s:%u:1: error: [IMPLEMENTS]: class '%.*s' referenced in #implements not found\n",
                        (*f).filename, (u32)((*ie).line),
                        (i32) (*ie).ownerClass.len, (*ie).ownerClass.data);
                ok = false;
                continue;
            }
            if (!(*owner).isAbstract) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32)((*ie).line), 1u,
                        "%s:%u:1: error: [IMPLEMENTS]: '%.*s' must be an abstract class to provide #reflect methods\n",
                        (*f).filename, (u32)((*ie).line),
                        (i32) (*ie).ownerClass.len, (*ie).ownerClass.data);
                ok = false;
            }
            readonly VexMethod *im = vex_overseer_find_method(owner, (*ie).methodName);
            if (!im || !(*im).isInterface) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32)((*ie).line), 1u,
                        "%s:%u:1: error: [IMPLEMENTS]: '%.*s::%.*s' is not a #reflect method\n",
                        (*f).filename, (u32)((*ie).line),
                        (i32) (*ie).ownerClass.len, (*ie).ownerClass.data,
                        (i32) (*ie).methodName.len, (*ie).methodName.data);
                ok = false;
            }
            for (bytes j = k + 1u; j < (*f).implEntryCount; j++) {
                if (VexStr_equals((*ie).methodName, (*f).implEntries[j].methodName)) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (u32)((*f).implEntries[j].line), 1u,
                            "%s:%u:1: error: [IMPLEMENTS]: duplicate #implements method '%.*s' in class '%.*s'\n",
                            (*f).filename, (u32)((*f).implEntries[j].line),
                            (i32) (*ie).methodName.len, (*ie).methodName.data,
                            (i32) (*f).className.len, (*f).className.data);
                    ok = false;
                }
            }
        }

        if ((*f).primitiveDeclCount == 1u && (*f).primitiveFieldCount > 0u) {
            bool hasClassPrimAnnot = false;
            for (bytes a = 0u; a < (*f).annotCount; a++) {
                if (VexStr_equalsC((*f).annots[a].name, "primitive")) {
                    hasClassPrimAnnot = true;
                    break;
                }
            }
            if (!hasClassPrimAnnot) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, 1u, 1u,
                        "%s:1:1: error: [PRIMITIVE]: class '%.*s' declares a '#primitive %.*s { ... }' layout and must be declared as '#primitive class %.*s'\n",
                        (*f).filename,
                        (i32) (*f).className.len, (*f).className.data,
                        (i32) (*f).primitiveAlias.len, (*f).primitiveAlias.data,
                        (i32) (*f).className.len, (*f).className.data);
                ok = false;
            }
        }

        bool isSingleValuePrim = (*f).isPrimitive && (*f).primitiveFieldCount == 1u &&
                                 (*f).fieldCount > 0u && !(*f).fields[0].isSlice &&
                                 !(*f).hasVariadicGeneric;
        if (isSingleValuePrim) {
            bool hasPrimCall = false;
            for (bytes m = 0u; m < (*f).methodCount; m++) {
                readonly VexMethod *meth = &(*f).methods[m];
                if (VexStr_equalsC((*meth).name, "call") &&
                    (*meth).isPrimitive && (*meth).isIntrinsic && (*meth).isPrivate &&
                    (*meth).hasSelf && (*meth).paramCount == 1u) {
                    hasPrimCall = true;
                    break;
                }
            }
            if (!hasPrimCall) {
                vex_err_primitive_single_value_primitive_class_must((*f).filename, VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
                ok = false;
            }
        }
    }

    VexOverseer_computeReachability(ov);
    (*ov).hadError = !ok;
    return ok;
}

readonly VexParamDecl *vex_overseer_find_param_decl(readonly VexOverseer *ov,
                                                    readonly VexFile *ctxFile,
                                                    VexStr name,
                                                    readonly VexFile **outOwner)
{
    if (outOwner) {
        *outOwner = nullptr;
    }
    if (name.len == 0u) {
        return nullptr;
    }
    if (ctxFile) {
        for (bytes i = 0u; i < (*ctxFile).paramDeclCount; i++) {
            if (VexStr_equals((*ctxFile).paramDecls[i].name, name)) {
                if (outOwner) {
                    *outOwner = ctxFile;
                }
                return &(*ctxFile).paramDecls[i];
            }
        }
    }
    if (!ov) {
        return nullptr;
    }
    for (bytes fi = 0u; fi < (*ov).fileCount; fi++) {
        readonly VexFile *f = &(*ov).files[fi];
        if (f == ctxFile) {
            continue;
        }
        for (bytes i = 0u; i < (*f).paramDeclCount; i++) {
            if (VexStr_equals((*f).paramDecls[i].name, name)) {
                if (outOwner) {
                    *outOwner = f;
                }
                return &(*f).paramDecls[i];
            }
        }
    }
    return nullptr;
}

readonly VexParamVariant *vex_overseer_find_param_variant(readonly VexParamDecl *decl,
                                                          VexStr vname,
                                                          bytes *outIdx)
{
    if (!decl || vname.len == 0u) {
        return nullptr;
    }
    for (bytes i = 0u; i < (*decl).variantCount; i++) {
        if (VexStr_equals((*decl).variants[i].name, vname)) {
            if (outIdx) {
                *outIdx = i;
            }
            return &(*decl).variants[i];
        }
    }
    return nullptr;
}

readonly VexParamVariant *vex_overseer_find_param_variant_unqualified(readonly VexOverseer *ov,
                                                                      readonly VexFile *ctxFile,
                                                                      VexStr vname,
                                                                      readonly VexParamDecl **outDecl,
                                                                      readonly VexFile **outOwner,
                                                                      bytes *outIdx)
{
    if (outDecl) {
        *outDecl = nullptr;
    }
    if (outOwner) {
        *outOwner = nullptr;
    }
    if (vname.len == 0u) {
        return nullptr;
    }
    if (ctxFile) {
        for (bytes i = 0u; i < (*ctxFile).paramDeclCount; i++) {
            bytes idx = 0u;
            readonly VexParamVariant *v = vex_overseer_find_param_variant(&(*ctxFile).paramDecls[i], vname, &idx);
            if (v) {
                if (outDecl) {
                    *outDecl = &(*ctxFile).paramDecls[i];
                }
                if (outOwner) {
                    *outOwner = ctxFile;
                }
                if (outIdx) {
                    *outIdx = idx;
                }
                return v;
            }
        }
    }
    if (!ov) {
        return nullptr;
    }
    for (bytes fi = 0u; fi < (*ov).fileCount; fi++) {
        readonly VexFile *f = &(*ov).files[fi];
        if (f == ctxFile) {
            continue;
        }
        for (bytes i = 0u; i < (*f).paramDeclCount; i++) {
            bytes idx = 0u;
            readonly VexParamVariant *v = vex_overseer_find_param_variant(&(*f).paramDecls[i], vname, &idx);
            if (v) {
                if (outDecl) {
                    *outDecl = &(*f).paramDecls[i];
                }
                if (outOwner) {
                    *outOwner = f;
                }
                if (outIdx) {
                    *outIdx = idx;
                }
                return v;
            }
        }
    }
    return nullptr;
}

bool vex_overseer_param_fits_regpair(readonly VexOverseer *ov, readonly VexParamDecl *decl)
{
    if (!decl) {
        return false;
    }
    for (bytes i = 0u; i < (*decl).variantCount; i++) {
        readonly VexParamVariant *v = &(*decl).variants[i];
        if (!(*v).hasPayload) {
            continue;
        }
        if ((*v).payloadIsSlice) {
            return false;
        }
        readonly PrimitiveRule *pi = Primitive_find((*v).payloadType);
        if (pi && (*pi).byteSize <= 8u) {
            continue;
        }
        if (vex_overseer_find_enum(ov, (*v).payloadType) != nullptr) {
            continue;
        }
        return false;
    }
    return true;
}
