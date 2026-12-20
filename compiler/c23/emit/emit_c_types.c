#include "emit/emit_c.h"
#include <sys/stat.h>

#include <sys/stat.h>

readonly VexFile *VexEmit_findClass(readonly VexEmitCtx *ctx, VexStr name)
{
    if (!ctx) {
        return nullptr;
    }
    return vex_overseer_find_class((*ctx).overseer, name);
}

bool VexEmit_isBuiltinIntrinsicClass(VexStr name)
{
    return VexStr_equalsC(name, "Class") ||
           VexStr_equalsC(name, "Type") ||
           VexStr_equalsC(name, "Field") ||
           VexStr_equalsC(name, "Console") ||
           VexStr_equalsC(name, "Range") ||
           VexStr_equalsC(name, "Annotation") ||
           VexStr_equalsC(name, "Enum") ||
           VexStr_equalsC(name, "Object") ||
           VexStr_equalsC(name, "Function") ||
           VexStr_equalsC(name, "ObjC") ||
           VexStr_equalsC(name, "Bool");
}

u64 VexEmit_classTag(VexStr name)
{
    u64 h = 2166136261u;
    for (bytes i = 0u; i < name.len; i++) {
        h = h ^ (u64) (u8) name.data[i];
        h = h * 16777619u;
    }
    u64 tag = (h ^ (h >> 16u)) & 0xFFFFULL;
    if (tag < 0x0100u) {
        tag = tag + 0x0100u;
    }
    return tag;
}

readonly VexExternFn *VexEmit_findExternFn(readonly VexFile *cls, VexStr fnName,
                                           VexStr *outHeader)
{
    if (!cls) {
        return nullptr;
    }
    for (bytes i = 0u; i < (*cls).externCount; i++) {
        for (bytes j = 0u; j < (*cls).externs[i].fnCount; j++) {
            if (VexStr_equals((*cls).externs[i].fns[j].name, fnName)) {
                if (outHeader) {
                    *outHeader = (*cls).externs[i].header;
                }
                return &(*cls).externs[i].fns[j];
            }
        }
    }
    return nullptr;
}

bool VexEmit_externHeaderIsRawC(VexStr header)
{
    if (header.len == 0u) {
        return false;
    }
    if (VexStr_equalsC(header, "vex_os_shim.h")) {
        return false;
    }
    if (header.len >= 5u && memcmp(header.data, "shim/", 5u) == 0) {
        return false;
    }
    return true;
}

bool VexEmit_classHasExternFn(readonly VexFile *cls, VexStr fnName)
{
    if (VexEmit_findExternFn(cls, fnName, nullptr)) {
        return true;
    }
    for (bytes m = 0u; m < (*cls).methodCount; m++) {
        if ((*cls).methods[m].isExtern && VexStr_equals((*cls).methods[m].name, fnName)) {
            return true;
        }
    }
    return false;
}

bool VexEmit_classHasEnum(readonly VexFile *cls, VexStr enumName)
{
    for (bytes i = 0u; i < (*cls).enumCount; i++) {
        if (VexStr_equals((*cls).enums[i].name, enumName)) {
            return true;
        }
    }
    return false;
}

static bool VexEmit_classHasOwnField(readonly VexFile *cls, VexStr fieldName)
{
    for (bytes i = 0u; i < (*cls).fieldCount; i++) {
        if (VexStr_equals((*cls).fields[i].name, fieldName)) {
            return true;
        }
    }
    return false;
}

bool VexEmit_classHasOwnFnField(readonly VexFile *cls, VexStr fieldName)
{
    if (!cls) {
        return false;
    }
    for (bytes i = 0u; i < (*cls).fieldCount; i++) {
        if ((*cls).fields[i].isFnField && VexStr_equals((*cls).fields[i].name, fieldName)) {
            return true;
        }
    }
    return false;
}

bool VexEmit_classHasMethod(readonly VexFile *cls, VexStr name)
{
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if (!(*m).isConstruct && !(*m).isDeconstruct && VexStr_equals((*m).name, name)) {
            return true;
        }
    }
    return false;
}

static bytes VexEmit_methodOverloadCount(readonly VexFile *cls, VexStr name)
{
    if (!cls) {
        return 0u;
    }
    bytes n = 0u;
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if (!(*m).isConstruct && !(*m).isDeconstruct && VexStr_equals((*m).name, name)) {
            n = n + 1u;
        }
    }
    return n;
}

bool VexEmit_isHeaderConstExpr(readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_INT:
        case VEX_EXPR_FLOAT:
        case VEX_EXPR_STRING:
        case VEX_EXPR_CHAR:
        case VEX_EXPR_BOOL:
            return true;
        case VEX_EXPR_UNARY:
            return VexEmit_isHeaderConstExpr((*e).as.unary.operand);
        case VEX_EXPR_CAST:
            return VexEmit_isHeaderConstExpr((*e).as.cast.operand);
        case VEX_EXPR_BINARY:
            return VexEmit_isHeaderConstExpr((*e).as.binary.left) &&
                   VexEmit_isHeaderConstExpr((*e).as.binary.right);
        default:
            return false;
    }
}

bool VexEmit_classHasExportedConst(readonly VexFile *cls, VexStr name)
{
    if (!cls) {
        return false;
    }
    for (bytes i = 0u; i < (*cls).modVarCount; i++) {
        readonly VexModuleVar *mv = &(*cls).modVars[i];
        if ((*mv).isFinal && !(*mv).isAtomic && !(*mv).isSlice &&
            (*mv).arrayLen.len == 0u && VexEmit_isHeaderConstExpr((*mv).init) &&
            VexStr_equals((*mv).name, name)) {
            return true;
        }
    }
    return false;
}

bool VexEmit_classHasClose(readonly VexFile *cls)
{
    if (!cls) {
        return false;
    }
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if (VexStr_equalsC((*m).name, "close") && (*m).hasSelf && (*m).paramCount == 1u) {
            return true;
        }
    }
    return false;
}

bool VexEmit_isVecType(VexStr ty)
{
    return vex_prim_is_vec(ty);
}

VexStr VexEmit_substType(readonly VexEmitCtx *ctx, VexStr ty)
{
    if (!ctx) {
        return ty;
    }
    VexStr out = ty;
    for (bytes i = 0u; i < (*ctx).substCount; i++) {
        if (VexStr_equals((*ctx).substParams[i], ty)) {
            out = (*ctx).substArgs[i];
            break;
        }
    }
    if (out.len > 0u && (*ctx).arena) {
        bytes sep = out.len;
        for (bytes i = 0u; i < out.len; i++) {
            if (out.data[i] == '_') {
                sep = i;
                break;
            }
        }
        if (sep < out.len && sep > 0u) {
            VexStr prefix;
            prefix.data = out.data;
            prefix.len = sep;
            readonly VexFile *pCls = VexEmit_findClass(ctx, prefix);
            if (pCls && !VexStr_equals(prefix, (*pCls).className)) {
                bytes restLen = out.len - sep;
                bytes newLen = (*pCls).className.len + restLen;
                char *buf = (char*) VexCompilerArena_alloc((*ctx).arena, newLen + 1u);
                memcpy(buf, (*pCls).className.data, (*pCls).className.len);
                memcpy(buf + (*pCls).className.len, out.data + sep, restLen);
                buf[newLen] = '\0';
                out.data = buf;
                out.len = newLen;
                sep = (*pCls).className.len;
            }
            if (pCls && (*ctx).substCount > 0u) {
                VexStr tail;
                tail.data = out.data + sep + 1u;
                tail.len = out.len - sep - 1u;
                for (bytes si = 0u; si < (*ctx).substCount; si++) {
                    if (VexStr_equals((*ctx).substParams[si], tail)) {
                        VexStr subArg = (*ctx).substArgs[si];
                        bytes newLen = sep + 1u + subArg.len;
                        char *buf = (char*) VexCompilerArena_alloc((*ctx).arena, newLen + 1u);
                        memcpy(buf, out.data, sep + 1u);
                        memcpy(buf + sep + 1u, subArg.data, subArg.len);
                        buf[newLen] = '\0';
                        out.data = buf;
                        out.len = newLen;
                        break;
                    }
                }
            }
        }
    }
    return out;
}

bool VexEmit_isVariadicPackType(readonly VexEmitCtx *ctx, VexStr ty, bytes *outPackIdx)
{
    if (!ctx || !(*ctx).cur || !(*(*ctx).cur).hasVariadicGeneric || (*(*ctx).cur).genericParamCount == 0u) {
        return false;
    }
    bytes packIdx = (*(*ctx).cur).genericParamCount - 1u;
    if (VexStr_equals((*(*ctx).cur).genericParams[packIdx], ty)) {
        if (outPackIdx) {
            *outPackIdx = packIdx;
        }
        return true;
    }
    return false;
}

VexStr VexEmit_mangleGeneric(VexCompilerArena *arena, VexStr cls,
                                    const VexStr *args, bytes argCount)
{
    bytes total = cls.len;
    for (bytes i = 0u; i < argCount; i++) {
        bool isSl = args[i].len >= 2u &&
                    args[i].data[args[i].len - 2u] == '[' &&
                    args[i].data[args[i].len - 1u] == ']';
        total = total + 1u + (isSl ? (args[i].len - 2u + 6u) : args[i].len);
    }
    char *buf = (char*) VexCompilerArena_alloc(arena, total + 1u);
    bytes pos = 0u;
    memcpy(buf + pos, cls.data, cls.len);
    pos = pos + cls.len;
    for (bytes i = 0u; i < argCount; i++) {
        buf[pos] = '_';
        pos = pos + 1u;
        bool isSl = args[i].len >= 2u &&
                    args[i].data[args[i].len - 2u] == '[' &&
                    args[i].data[args[i].len - 1u] == ']';
        if (isSl) {
            memcpy(buf + pos, args[i].data, args[i].len - 2u);
            pos = pos + args[i].len - 2u;
            memcpy(buf + pos, "_slice", 6u);
            pos = pos + 6u;
        } else {
            memcpy(buf + pos, args[i].data, args[i].len);
            pos = pos + args[i].len;
        }
    }
    buf[pos] = '\0';
    VexStr out;
    out.data = buf;
    out.len = pos;
    return out;
}

readonly VexEmitLocal *VexEmit_findLocal(readonly VexEmitCtx *ctx, VexStr name)
{
    for (bytes i = (*ctx).localCount; i > 0u; i--) {
        if (VexStr_equals((*ctx).locals[i - 1u].name, name)) {
            return &(*ctx).locals[i - 1u];
        }
    }
    return nullptr;
}

VexStr VexEmit_findLocalType(readonly VexEmitCtx *ctx, VexStr name)
{
    readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, name);
    if (loc) {
        return (*loc).typeName;
    }
    VexStr empty;
    empty.data = nullptr;
    empty.len = 0u;
    return empty;
}

VexStr VexEmit_findLocalMangledType(readonly VexEmitCtx *ctx, VexStr name)
{
    readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, name);
    if (loc && (*loc).mangledType.len > 0u) {
        return (*loc).mangledType;
    }
    if (loc) {
        return (*loc).typeName;
    }
    if ((*ctx).cur) {
        for (bytes mi = 0u; mi < (*(*ctx).cur).modVarCount; mi++) {
            if (VexStr_equals((*(*ctx).cur).modVars[mi].name, name)) {
                if ((*(*ctx).cur).modVars[mi].genericArgCount > 0u) {
                    VexStr base = (*(*ctx).cur).modVars[mi].typeName;
                    readonly VexFile *bc = VexEmit_findClass(ctx, base);
                    if (bc) {
                        base = (*bc).className;
                    }
                    return VexEmit_mangleGeneric((*ctx).arena, base,
                                                 (*(*ctx).cur).modVars[mi].genericArgs,
                                                 (*(*ctx).cur).modVars[mi].genericArgCount);
                }
                return (*(*ctx).cur).modVars[mi].typeName;
            }
        }
    }
    VexStr empty;
    empty.data = nullptr;
    empty.len = 0u;
    return empty;
}

bool VexEmit_isLocalAtomic(readonly VexEmitCtx *ctx, VexStr name)
{
    readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, name);
    return loc && (*loc).isAtomic;
}

fn VexEmit_pushLocal(VexEmitCtx *ctx, VexStr name, VexStr typeName,
                            VexStr mangledType, VexStr arrayLen,
                            bool isSlice, bool isAtomic)
{
    if ((*ctx).localCount == (*ctx).localCap) {
        bytes next = (*ctx).localCap > 0u ? (*ctx).localCap * 2u : 16u;
        (*ctx).locals = (VexEmitLocal*) VexCompilerArena_grow(
            (*ctx).arena,
            (*ctx).locals,
            (*ctx).localCap * sizeof(VexEmitLocal),
            next * sizeof(VexEmitLocal));
        (*ctx).localCap = next;
    }
    VexEmitLocal loc;
    memset(&loc, 0, sizeof(VexEmitLocal));
    loc.name = name;
    loc.typeName = typeName;
    loc.mangledType = mangledType;
    loc.arrayLen = arrayLen;
    loc.isSlice = isSlice;
    loc.isAtomic = isAtomic;
    (*ctx).locals[(*ctx).localCount] = loc;
    (*ctx).localCount = (*ctx).localCount + 1u;
}

bool VexEmit_classHasAbstractMethods(readonly VexFile *cls)
{
    if (!cls) {
        return false;
    }
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if ((*m).isAbstract && !(*m).isPrivate && (*m).hasSelf) {
            return true;
        }
    }
    return false;
}

bool VexEmit_isStatefulAbstract(readonly VexFile *cls)
{
    return cls && (*cls).isAbstract && (*cls).hasStruct && VexEmit_classHasAbstractMethods(cls);
}

bool VexEmit_isStatelessAbstract(readonly VexFile *cls)
{
    return cls && (*cls).isAbstract && !(*cls).hasStruct;
}

bool VexEmit_isSubclassOf(readonly VexEmitCtx *ctx, VexStr subName, VexStr baseName)
{
    if (!ctx) {
        return false;
    }
    return vex_overseer_is_subclass_of((*ctx).overseer, subName, baseName);
}

bool VexEmit_isValueClass(readonly VexFile *cls)
{
    return cls && ((*cls).isPrimitive || (*cls).isScalar);
}

bool VexEmit_isClassHandleType(readonly VexEmitCtx *ctx, VexStr ty, bool isSlice)
{
    if (isSlice || ty.len == 0u) {
        return false;
    }
    if (VexStr_equalsC(ty, "string") ||
        VexStr_equalsC(ty, "Class") || VexStr_equalsC(ty, "Type") ||
        VexStr_equalsC(ty, "Field") ||
        VexStr_equalsC(ty, "Range") || VexStr_equalsC(ty, "any")) {
        return false;
    }
    readonly VexFile *cls = VexEmit_findClass(ctx, ty);
    return cls && !VexEmit_isValueClass(cls) && ((*cls).hasStruct || (*cls).isAbstract);
}

bool VexEmit_isAggregateZeroType(readonly VexEmitCtx *ctx, VexStr ty, bool isSlice)
{
    if (isSlice || VexStr_equalsC(ty, "any") ||
        VexStr_equalsC(ty, "string") || VexStr_equalsC(ty, "str")) {
        return true;
    }
    readonly VexFile *cls = VexEmit_findClass(ctx, ty);
    if (VexEmit_isValueClass(cls)) {
        return true;
    }
    return VexEmit_isClassHandleType(ctx, ty, false);
}

readonly VexField *VexEmit_resolveMemberField(readonly VexEmitCtx *ctx, readonly VexExpr *e,
                                                    VexStr *outMangledType)
{
    if (!e || (*e).kind != VEX_EXPR_MEMBER || !(*e).as.member.object) {
        return nullptr;
    }
    readonly VexExpr *obj = (*e).as.member.object;
    VexStr fldName = (*e).as.member.field;
    readonly VexFile *ownerCls = nullptr;
    if ((*obj).kind == VEX_EXPR_SELF) {
        ownerCls = (*ctx).cur;
    } else if ((*obj).kind == VEX_EXPR_IDENT) {
        VexStr lt = VexEmit_findLocalType(ctx, (*obj).as.lit);
        if (lt.len > 0u) {
            ownerCls = VexEmit_findClass(ctx, lt);
        }
    } else {
        bool objSlice = false;
        VexStr ot = VexEmit_inferExprType(ctx, obj, &objSlice);
        if (!objSlice && ot.len > 0u) {
            ownerCls = VexEmit_findClass(ctx, ot);
        }
    }
    if (!ownerCls) {
        return nullptr;
    }
    readonly VexField *f = vex_overseer_find_field((*ctx).overseer, ownerCls, fldName, nullptr);
    if (f) {
        if (outMangledType) {
            VexStr baseTy = VexEmit_substType(ctx, (*f).typeName);
            readonly VexFile *fCls = VexEmit_findClass(ctx, baseTy);
            if (fCls) {
                baseTy = (*fCls).className;
            }
            if ((*f).genericArgCount > 0u) {
                VexStr subArgs[8];
                bytes n = (*f).genericArgCount < 8u ? (*f).genericArgCount : 8u;
                for (bytes g = 0u; g < n; g++) {
                    subArgs[g] = VexEmit_substType(ctx, (*f).genericArgs[g]);
                }
                *outMangledType = VexEmit_mangleGeneric((*ctx).arena, baseTy, subArgs, n);
            } else {
                *outMangledType = baseTy;
            }
        }
        return f;
    }
    return nullptr;
}

static bool VexEmit_isIntTypeName(VexStr ty)
{
    return vex_prim_is_int(ty);
}

bool VexEmit_isFloatTypeName(VexStr ty)
{
    return vex_prim_is_float(ty);
}

readonly VexMethod *VexEmit_findMethod(readonly VexFile *cls, VexStr name)
{
    return vex_overseer_find_method(cls, name);
}

readonly VexMethod *VexEmit_resolveMethodOverload(readonly VexEmitCtx *ctx, readonly VexFile *cls,
                                                         VexStr name, bool implicitSelf,
                                                         VexExpr *readonly *args, bytes argCount)
{
    if (!cls) {
        return nullptr;
    }
    readonly VexMethod *first = nullptr;
    bytes count = 0u;
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if (!(*m).isConstruct && !(*m).isDeconstruct && VexStr_equals((*m).name, name)) {
            if (!first) {
                first = m;
            }
            count = count + 1u;
        }
    }
    if (count <= 1u) {
        return first;
    }
    readonly VexMethod *best = first;
    i32 bestScore = -100000;
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if ((*m).isConstruct || (*m).isDeconstruct || !VexStr_equals((*m).name, name)) {
            continue;
        }
        bytes paramOff = (implicitSelf && (*m).hasSelf && (*m).paramCount > 0u) ? 1u : 0u;
        bytes effParams = (*m).paramCount >= paramOff ? ((*m).paramCount - paramOff) : 0u;
        i32 score = 0;
        if (effParams == argCount) {
            score = score + 20;
        } else if ((*m).isVariadic && effParams > 0u && argCount + 1u >= effParams &&
                   ((*m).params[(*m).paramCount - 1u].variadicMax == 0u ||
                    argCount <= (effParams - 1u) + (bytes) (*m).params[(*m).paramCount - 1u].variadicMax)) {
            score = score + 10;
        } else {
            score = score - 50;
        }
        bytes cmpN = argCount < effParams ? argCount : effParams;
        for (bytes a = 0u; a < cmpN; a++) {
            readonly VexParam *pr = &(*m).params[paramOff + a];
            if ((*pr).isVariadic) {
                break;
            }
            bool argSlice = false;
            VexStr argTy = VexEmit_inferExprType(ctx, args[a], &argSlice);
            if ((*args[a]).kind == VEX_EXPR_IDENT) {
                VexStr locMang = VexEmit_findLocalMangledType(ctx, (*args[a]).as.lit);
                if (locMang.len > 0u) {
                    argTy = locMang;
                }
            }
            if (!(*pr).isSelf && !argSlice &&
                !VexStr_equalsC(argTy, "Array") && !VexStr_equalsC(argTy, "array")) {
                VexStr slElem;
                if (VexEmit_exprIsSlice(ctx, args[a], &slElem)) {
                    argTy = slElem;
                    argSlice = true;
                }
            }
            VexStr paramTy = (*pr).isSelf ? (*cls).className : VexEmit_substType(ctx, (*pr).typeName);
            if (!(*pr).isSelf && (*pr).genericArgCount > 0u) {
                VexStr base = paramTy;
                readonly VexFile *bCls = VexEmit_findClass(ctx, base);
                if (bCls) {
                    base = (*bCls).className;
                }
                VexStr subArgs[8];
                bytes gn = (*pr).genericArgCount < 8u ? (*pr).genericArgCount : 8u;
                for (bytes g = 0u; g < gn; g++) {
                    subArgs[g] = VexEmit_substType(ctx, (*pr).genericArgs[g]);
                }
                paramTy = VexEmit_mangleGeneric((*ctx).arena, base, subArgs, gn);
            }
            if (argTy.len > 0u) {
                readonly VexFile *pCls = VexEmit_findClass(ctx, paramTy);
                readonly VexFile *aCls = VexEmit_findClass(ctx, argTy);
                bool sameType = VexStr_equals(paramTy, argTy) || (pCls != nullptr && pCls == aCls);
                if (sameType && (*pr).isSlice == argSlice) {
                    score = score + 10;
                } else if (!(*pr).isSlice && !argSlice && VexStr_equalsC(argTy, "int_lit") &&
                           (VexEmit_isIntTypeName(paramTy) || VexEmit_isFloatTypeName(paramTy))) {
                    score = score + 4;
                } else if (!(*pr).isSlice && !argSlice && VexStr_equalsC(argTy, "float_lit") &&
                           VexEmit_isFloatTypeName(paramTy)) {
                    score = score + 4;
                } else if (VexStr_equalsC(paramTy, "any")) {
                    score = score + 1;
                } else {
                    score = score - 20;
                }
            }
        }
        if (score > bestScore) {
            bestScore = score;
            best = m;
        }
    }
    return best;
}

fn VexEmit_emitMethodCName(readonly VexEmitCtx *ctx, FILE *out, VexStr clsName,
                                  readonly VexFile *declCls, readonly VexMethod *m)
{
    fprintf(out, "%.*s_%.*s",
            (i32) clsName.len, clsName.data,
            (i32) (*m).name.len, (*m).name.data);
    if (!declCls || VexEmit_methodOverloadCount(declCls, (*m).name) <= 1u) {
        return;
    }
    fputs("__", out);
    if ((*m).paramCount == 0u) {
        fputs("void", out);
        return;
    }
    for (bytes i = 0u; i < (*m).paramCount; i++) {
        if (i > 0u) {
            fputc('_', out);
        }
        if ((*m).params[i].isSelf) {
            fputs("self", out);
        } else if ((*m).params[i].isFnParam) {
            fputs("fn", out);
        } else if ((*m).params[i].isVariadic) {
            fputs("var", out);
        } else {
            if ((*m).params[i].isSlice) {
                fputs("s_", out);
            }
            VexStr pt = VexEmit_substType(ctx, (*m).params[i].typeName);
            fprintf(out, "%.*s", (i32) pt.len, pt.data);
            for (bytes g = 0u; g < (*m).params[i].genericArgCount; g++) {
                VexStr ga = VexEmit_substType(ctx, (*m).params[i].genericArgs[g]);
                fprintf(out, "_%.*s", (i32) ga.len, ga.data);
            }
            if ((*m).params[i].paramVariantName.len > 0u) {
                fprintf(out, "_%.*s", (i32) (*m).params[i].paramVariantName.len, (*m).params[i].paramVariantName.data);
            }
        }
    }
}

VexStr VexEmit_inferExprType(readonly VexEmitCtx *ctx, readonly VexExpr *e, bool *outIsSlice)
{
    VexStr empty;
    empty.data = nullptr;
    empty.len = 0u;
    if (outIsSlice) {
        *outIsSlice = false;
    }
    if (!e) {
        return empty;
    }
    switch ((*e).kind) {
        case VEX_EXPR_INT:
            return VexStr_fromC("int_lit");
        case VEX_EXPR_FLOAT: {
            if ((*e).as.lit.len > 0u) {
                char suf = (*e).as.lit.data[(*e).as.lit.len - 1u];
                if (suf == 'f' || suf == 'F') {
                    return VexStr_fromC("f32");
                }
            }
            return VexStr_fromC("f64");
        }
        case VEX_EXPR_STRING:
            return VexStr_fromC("string");
        case VEX_EXPR_CHAR:
            return VexStr_fromC("utf8");
        case VEX_EXPR_BOOL:
            return VexStr_fromC("bool");
        case VEX_EXPR_SELF:
            if ((*ctx).inInterface) {
                return VexStr_fromC("any");
            }
            return (*ctx).cur ? (*(*ctx).cur).className : empty;
        case VEX_EXPR_IDENT: {
            readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*e).as.lit);
            if (loc) {
                if (outIsSlice) {
                    *outIsSlice = (*loc).isSlice;
                }
                return VexEmit_substType(ctx, (*loc).typeName);
            }
            if ((*ctx).cur) {
                for (bytes mi = 0u; mi < (*(*ctx).cur).modVarCount; mi++) {
                    if (VexStr_equals((*(*ctx).cur).modVars[mi].name, (*e).as.lit)) {
                        if (outIsSlice) {
                            *outIsSlice = (*(*ctx).cur).modVars[mi].isSlice;
                        }
                        return (*(*ctx).cur).modVars[mi].typeName;
                    }
                }
            }
            return empty;
        }
        case VEX_EXPR_CAST:
            if (!(*e).as.cast.isDiscard && !(*e).as.cast.isAtomicCast && (*e).as.cast.typeName.len > 0u) {
                if (outIsSlice) {
                    *outIsSlice = (*e).as.cast.isSlice;
                }
                return VexEmit_substType(ctx, (*e).as.cast.typeName);
            }
            return VexEmit_inferExprType(ctx, (*e).as.cast.operand, outIsSlice);
        case VEX_EXPR_MEMBER: {
            readonly VexExpr *obj = (*e).as.member.object;
            VexStr fld = (*e).as.member.field;
            if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                if (VexStr_equalsC((*obj).as.lit, "File") &&
                    (VexStr_equalsC(fld, "separator") || VexStr_equalsC(fld, "pathSeparator"))) {
                    if (outIsSlice) {
                        *outIsSlice = true;
                    }
                    return VexStr_fromC("utf8");
                }
                if (VexStr_equalsC((*obj).as.lit, "System") && VexStr_equalsC(fld, "lineSeparator")) {
                    return VexStr_fromC("string");
                }
                readonly VexFile *eCls = VexEmit_findClass(ctx, (*obj).as.lit);
                if (eCls && (*eCls).enumCount > 0u) {
                    return (*eCls).className;
                }
                if ((*ctx).cur && VexEmit_classHasEnum((*ctx).cur, (*obj).as.lit)) {
                    return (*obj).as.lit;
                }
            }
            VexStr mt;
            mt.data = nullptr;
            mt.len = 0u;
            readonly VexField *f = VexEmit_resolveMemberField(ctx, e, &mt);
            if (f) {
                if (outIsSlice) {
                    *outIsSlice = (*f).isSlice;
                }
                VexStr ft = VexEmit_substType(ctx, (*f).typeName);
                if (VexStr_equalsC(ft, "T") && obj && (*obj).kind == VEX_EXPR_IDENT) {
                    VexStr recvMt = VexEmit_findLocalMangledType(ctx, (*obj).as.lit);
                    VexStr emptyG;
                    emptyG.data = nullptr;
                    emptyG.len = 0u;
                    char mk = 0;
                    u32 md = 0u;
                    VexStr mElem;
                    mElem.data = nullptr;
                    mElem.len = 0u;
                    if (recvMt.len > 0u && vex_prim_decode_math_type(recvMt, emptyG, &mk, &md, &mElem) &&
                        (mk == 'v' || mk == 'r') && mElem.len > 0u) {
                        return mElem;
                    }
                }
                return ft;
            }
            return empty;
        }
        case VEX_EXPR_INDEX: {
            bool idxSlice = false;
            VexStr idxTy = VexEmit_inferExprType(ctx, (*e).as.index.index, &idxSlice);
            bool idxIsRange = !idxSlice && VexStr_equalsC(idxTy, "range");
            bool objSlice = false;
            VexStr ot = VexEmit_inferExprType(ctx, (*e).as.index.object, &objSlice);
            if (!objSlice && (VexStr_equalsC(ot, "array") || VexStr_equalsC(ot, "Array"))) {
                const VexStr *arrArgs = nullptr;
                bytes arrArgCount = 0u;
                if (VexEmit_resolveExprGenericArgs(ctx, (*e).as.index.object, &arrArgs, &arrArgCount, nullptr) &&
                    arrArgCount == 1u) {
                    ot = VexEmit_substType(ctx, arrArgs[0]);
                    objSlice = true;
                }
            }
            if (idxIsRange && ot.len > 0u) {
                if (objSlice) {
                    if (outIsSlice) {
                        *outIsSlice = true;
                    }
                    return ot;
                }
                if (VexStr_equalsC(ot, "string") || vex_prim_is_varutf8(ot, nullptr)) {
                    if (outIsSlice) {
                        *outIsSlice = false;
                    }
                    return VexStr_fromC("string");
                }
                if (outIsSlice) {
                    *outIsSlice = false;
                }
                return ot;
            }
            if (ot.len > 0u) {
                if (outIsSlice) {
                    *outIsSlice = false;
                }
                return ot;
            }
            return empty;
        }
        case VEX_EXPR_UNARY:
            if ((*e).as.unary.op == VEX_TOK_BANG) {
                return VexStr_fromC("bool");
            }
            return VexEmit_inferExprType(ctx, (*e).as.unary.operand, outIsSlice);
        case VEX_EXPR_BINARY:
            if ((*e).as.binary.op == VEX_TOK_STAR_STAR) {
                return VexStr_fromC("f64");
            }
            if ((*e).as.binary.op == VEX_TOK_EQ || (*e).as.binary.op == VEX_TOK_NEQ ||
                (*e).as.binary.op == VEX_TOK_LT || (*e).as.binary.op == VEX_TOK_LTE ||
                (*e).as.binary.op == VEX_TOK_GT || (*e).as.binary.op == VEX_TOK_GTE ||
                (*e).as.binary.op == VEX_TOK_AND || (*e).as.binary.op == VEX_TOK_OR) {
                return VexStr_fromC("bool");
            }
            return VexEmit_inferExprType(ctx, (*e).as.binary.left, outIsSlice);
        case VEX_EXPR_TERNARY:
            return VexEmit_inferExprType(ctx, (*e).as.ternary.thenExpr, outIsSlice);
        case VEX_EXPR_VIEW_LIT: {
            if (outIsSlice) {
                *outIsSlice = true;
            }
            if ((*e).as.viewLit.itemCount == 0u) {
                return VexStr_fromC("any");
            }
            VexStr elemTy;
            memset(&elemTy, 0, sizeof(elemTy));
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                bool itemSl = false;
                VexStr it = VexEmit_inferExprType(ctx, (*e).as.viewLit.items[i], &itemSl);
                if (it.len == 0u || itemSl || VexStr_equalsC(it, "any")) {
                    return VexStr_fromC("any");
                }
                if (elemTy.len == 0u) {
                    elemTy = it;
                } else if (!VexStr_equals(elemTy, it)) {
                    return VexStr_fromC("any");
                }
            }
            return elemTy.len > 0u ? elemTy : VexStr_fromC("any");
        }
        case VEX_EXPR_CALL: {
            readonly VexExpr *cal = (*e).as.call.callee;
            if (!cal) {
                return empty;
            }
            if ((*cal).kind == VEX_EXPR_IDENT) {
                VexStr lit = (*cal).as.lit;
                if (VexStr_equalsC(lit, "String")) {
                    return VexStr_fromC("string");
                }
                readonly VexFile *ctorCls = VexEmit_findClass(ctx, lit);
                if (ctorCls && (*ctorCls).hasStruct) {
                    if ((*e).as.call.genericArgCount > 0u) {
                        VexStr subArgs[8];
                        bytes gn = (*e).as.call.genericArgCount < 8u ? (*e).as.call.genericArgCount : 8u;
                        for (bytes g = 0u; g < gn; g++) {
                            subArgs[g] = VexEmit_substType(ctx, (*e).as.call.genericArgs[g]);
                        }
                        return VexEmit_mangleGeneric((*ctx).arena, (*ctorCls).className, subArgs, gn);
                    }
                    return (*ctorCls).className;
                }
                if (VexEmit_isVecType(lit)) {
                    return lit;
                }
                readonly VexMethod *sm = VexEmit_resolveMethodOverload(ctx, (*ctx).cur, lit, false,
                                                                       (*e).as.call.args, (*e).as.call.argCount);
                if (sm && (*sm).returnType.len > 0u) {
                    if (outIsSlice) {
                        *outIsSlice = (*sm).returnIsSlice;
                    }
                    return VexEmit_substType(ctx, (*sm).returnType);
                }
            } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                       (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
                VexStr clsName = (*(*cal).as.member.object).as.lit;
                VexStr fnName = (*cal).as.member.field;
                if ((VexStr_equalsC(clsName, "Type") && VexStr_equalsC(fnName, "of")) ||
                    (VexStr_equalsC(clsName, "Coexist") && VexStr_equalsC(fnName, "typeOf"))) {
                    return VexStr_fromC("Type");
                }
                if ((VexStr_equalsC(clsName, "Type") && (VexStr_equalsC(fnName, "is") || VexStr_equalsC(fnName, "isClass") || VexStr_equalsC(fnName, "isPrimitive") || VexStr_equalsC(fnName, "equals"))) ||
                    (VexStr_equalsC(clsName, "Coexist") && VexStr_equalsC(fnName, "is"))) {
                    return VexStr_fromC("bool");
                }
                if (VexStr_equalsC(clsName, "Type") && VexStr_equalsC(fnName, "size")) {
                    return VexStr_fromC("bytes");
                }
                if (VexStr_equalsC(clsName, "Type") && VexStr_equalsC(fnName, "asClass")) {
                    return VexStr_fromC("Class");
                }
                if (VexStr_equalsC(clsName, "Class") && VexStr_equalsC(fnName, "fields")) {
                    if (outIsSlice) {
                        *outIsSlice = true;
                    }
                    return VexStr_fromC("Field");
                }
                if (VexStr_equalsC(clsName, "Class") &&
                    (VexStr_equalsC(fnName, "functions") || VexStr_equalsC(fnName, "interfaces"))) {
                    if (outIsSlice) {
                        *outIsSlice = true;
                    }
                    return VexStr_fromC("string");
                }
                if (VexStr_equalsC(clsName, "Field")) {
                    if (VexStr_equalsC(fnName, "name")) {
                        return VexStr_fromC("string");
                    }
                    if (VexStr_equalsC(fnName, "type")) {
                        return VexStr_fromC("Type");
                    }
                    if (VexStr_equalsC(fnName, "offset")) {
                        return VexStr_fromC("bytes");
                    }
                    if (VexStr_equalsC(fnName, "isFinal")) {
                        return VexStr_fromC("bool");
                    }
                    if (VexStr_equalsC(fnName, "get")) {
                        return VexStr_fromC("Maybe");
                    }
                }
                if ((VexStr_equalsC(clsName, "Class") && VexStr_equalsC(fnName, "name")) ||
                    (VexStr_equalsC(clsName, "Type") && VexStr_equalsC(fnName, "name")) ||
                    (VexStr_equalsC(clsName, "Function") && (VexStr_equalsC(fnName, "getName") || VexStr_equalsC(fnName, "getFullName"))) ||
                    (VexStr_equalsC(clsName, "UTF8") && VexStr_equalsC(fnName, "toString")) ||
                    (VexStr_equalsC(clsName, "String") && VexStr_equalsC(fnName, "parse")) ||
                    (VexStr_equalsC(clsName, "Console") && VexStr_equalsC(fnName, "readLine")) ||
                    (VexStr_equalsC(clsName, "System") &&
                     (VexStr_equalsC(fnName, "osName") || VexStr_equalsC(fnName, "arch") || VexStr_equalsC(fnName, "env"))) ||
                    (VexStr_equalsC(clsName, "Object") && VexStr_equalsC(fnName, "typeName"))) {
                    return VexStr_fromC("string");
                }
                if (VexStr_equalsC(clsName, "UTF8") && VexStr_equalsC(fnName, "fromString")) {
                    if (outIsSlice) {
                        *outIsSlice = true;
                    }
                    return VexStr_fromC("utf8");
                }
                if (VexStr_equalsC(clsName, "Array") && (*e).as.call.argCount >= 1u &&
                    (VexStr_equalsC(fnName, "copy") || VexStr_equalsC(fnName, "filter"))) {
                    return VexEmit_inferExprType(ctx, (*e).as.call.args[0], outIsSlice);
                }
                if (VexStr_equalsC(clsName, "Array") &&
                    (VexStr_equalsC(fnName, "any") || VexStr_equalsC(fnName, "all"))) {
                    return VexStr_fromC("bool");
                }
                if (VexStr_equalsC(clsName, "Array") && VexStr_equalsC(fnName, "count")) {
                    return VexStr_fromC("bytes");
                }
                if ((VexStr_equalsC(clsName, "Bool") &&
                     (VexStr_equalsC(fnName, "or") || VexStr_equalsC(fnName, "and") ||
                      VexStr_equalsC(fnName, "none") || VexStr_equalsC(fnName, "xor"))) ||
                    (VexStr_equalsC(clsName, "Object") &&
                     (VexStr_equalsC(fnName, "anyNull") || VexStr_equalsC(fnName, "allNull") ||
                      VexStr_equalsC(fnName, "allLive"))) ||
                    (VexStr_equalsC(clsName, "Number") &&
                     (VexStr_equalsC(fnName, "are") || VexStr_equalsC(fnName, "none") ||
                      VexStr_equalsC(fnName, "between") || VexStr_equalsC(fnName, "outside"))) ||
                    (VexStr_equalsC(clsName, "Array") &&
                     (VexStr_equalsC(fnName, "isEmpty") || VexStr_equalsC(fnName, "hasItems") ||
                      VexStr_equalsC(fnName, "has"))) ||
                    (VexStr_equalsC(clsName, "UTF8") &&
                     (VexStr_equalsC(fnName, "are") || VexStr_equalsC(fnName, "none") ||
                      VexStr_equalsC(fnName, "between") || VexStr_equalsC(fnName, "isAlpha") ||
                      VexStr_equalsC(fnName, "isDigit") || VexStr_equalsC(fnName, "isHex") ||
                      VexStr_equalsC(fnName, "isSpace") || VexStr_equalsC(fnName, "isIdentStart") ||
                      VexStr_equalsC(fnName, "isIdentPart"))) ||
                    (VexStr_equalsC(clsName, "String") &&
                     (VexStr_equalsC(fnName, "equals") || VexStr_equalsC(fnName, "equalsIgnoreCase") ||
                      VexStr_equalsC(fnName, "are") || VexStr_equalsC(fnName, "none") ||
                      VexStr_equalsC(fnName, "areIgnoreCase") || VexStr_equalsC(fnName, "hasText") ||
                      VexStr_equalsC(fnName, "startsWithAny") || VexStr_equalsC(fnName, "endsWithAny") ||
                      VexStr_equalsC(fnName, "containsAny")))) {
                    return VexStr_fromC("bool");
                }
                if (VexStr_equalsC(clsName, "Struct")) {
                    if (VexStr_equalsC(fnName, "innerJoin") || VexStr_equalsC(fnName, "join") ||
                        VexStr_equalsC(fnName, "leftJoin") || VexStr_equalsC(fnName, "rightJoin") ||
                        VexStr_equalsC(fnName, "fullJoin") || VexStr_equalsC(fnName, "semiJoin") ||
                        VexStr_equalsC(fnName, "antiJoin")) {
                        if (outIsSlice) {
                            *outIsSlice = true;
                        }
                        return VexStr_fromC("i64");
                    }
                    if (VexStr_equalsC(fnName, "pairCount") || VexStr_equalsC(fnName, "groupCount") ||
                        VexStr_equalsC(fnName, "distinctCount")) {
                        return VexStr_fromC("bytes");
                    }
                    if (VexStr_equalsC(fnName, "leftAt") || VexStr_equalsC(fnName, "rightAt")) {
                        return VexStr_fromC("i64");
                    }
                    if (VexStr_equalsC(fnName, "hasLeft") || VexStr_equalsC(fnName, "hasRight")) {
                        return VexStr_fromC("bool");
                    }
                }
                if (VexStr_equalsC(clsName, "ObjC")) {
                    if (VexStr_equalsC(fnName, "sendBool0") || VexStr_equalsC(fnName, "sendBool1")) {
                        return VexStr_fromC("bool");
                    }
                    if (VexStr_equalsC(fnName, "sendF64")) {
                        return VexStr_fromC("f64");
                    }
                    if (VexStr_equalsC(fnName, "sendRect")) {
                        return VexStr_fromC("Vec4_f64");
                    }
                    if (VexStr_equalsC(fnName, "poolPop") || VexStr_equalsC(fnName, "release") ||
                        VexStr_equalsC(fnName, "sendSetF64") || VexStr_equalsC(fnName, "sendSetSize") ||
                        VexStr_equalsC(fnName, "sendClearColor")) {
                        return VexStr_fromC("fn");
                    }
                    return VexStr_fromC("u64");
                }
                readonly VexFile *targetCls = VexEmit_findClass(ctx, clsName);
                if (targetCls) {
                    readonly VexMethod *m = VexEmit_resolveMethodOverload(ctx, targetCls, fnName, false,
                                                                          (*e).as.call.args, (*e).as.call.argCount);
                    if (!m && (*e).as.call.argCount >= 1u) {
                        m = VexEmit_resolveMethodOverload(ctx, targetCls, fnName, true,
                                                          (*e).as.call.args + 1, (*e).as.call.argCount - 1u);
                    }
                    if (!m) {
                        m = vex_overseer_find_impl_method((*ctx).overseer, targetCls, fnName, nullptr);
                    }
                    if (m && (*m).returnType.len > 0u) {
                        if (outIsSlice) {
                            *outIsSlice = (*m).returnIsSlice;
                        }
                        return (*m).returnType;
                    }
                }
            }
            if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
                bool recvSlice = false;
                VexStr recvTy = VexEmit_inferExprType(ctx, (*cal).as.member.object, &recvSlice);
                if (!recvSlice && recvTy.len > 0u) {
                    readonly VexFile *recvCls = VexEmit_findClass(ctx, recvTy);
                    if (recvCls) {
                        VexStr fnName = (*cal).as.member.field;
                        readonly VexMethod *m = VexEmit_resolveMethodOverload(ctx, recvCls, fnName, true,
                                                                              (*e).as.call.args, (*e).as.call.argCount);
                        if (!m) {
                            m = vex_overseer_find_impl_method((*ctx).overseer, recvCls, fnName, nullptr);
                        }
                        if (m && (*m).returnType.len > 0u) {
                            if (outIsSlice) {
                                *outIsSlice = (*m).returnIsSlice;
                            }
                            return VexEmit_substType(ctx, (*m).returnType);
                        }
                    }
                }
            }
            return empty;
        }
        default:
            return empty;
    }
}

bool VexEmit_exprIsString(readonly VexEmitCtx *ctx, readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_STRING) {
        return true;
    }
    if ((*e).kind == VEX_EXPR_SLICE) {
        return VexEmit_exprIsString(ctx, (*e).as.slice.object);
    }
    if ((*e).kind == VEX_EXPR_CAST) {
        return !(*e).as.cast.isSlice &&
               (VexStr_equalsC((*e).as.cast.typeName, "string") ||
                VexStr_equalsC((*e).as.cast.typeName, "str"));
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*e).as.lit);
        if (loc && !(*loc).isSlice) {
            return VexStr_equalsC((*loc).typeName, "string") || VexStr_equalsC((*loc).typeName, "str");
        }
        if ((*ctx).cur) {
            for (bytes mi = 0u; mi < (*(*ctx).cur).modVarCount; mi++) {
                if (VexStr_equals((*(*ctx).cur).modVars[mi].name, (*e).as.lit)) {
                    return !(*(*ctx).cur).modVars[mi].isSlice &&
                           (VexStr_equalsC((*(*ctx).cur).modVars[mi].typeName, "string") ||
                            VexStr_equalsC((*(*ctx).cur).modVars[mi].typeName, "str"));
                }
            }
        }
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_IDENT &&
            VexStr_equalsC((*(*e).as.member.object).as.lit, "System") &&
            VexStr_equalsC((*e).as.member.field, "lineSeparator")) {
            return true;
        }
        VexStr mt;
        readonly VexField *f = VexEmit_resolveMemberField(ctx, e, &mt);
        if (f && !(*f).isSlice) {
            return VexStr_equalsC(mt, "string") || VexStr_equalsC(mt, "str");
        }
    }
    if ((*e).kind == VEX_EXPR_INDEX && (*e).as.index.object) {
        bool idxSlice = false;
        VexStr idxTy = VexEmit_inferExprType(ctx, (*e).as.index.index, &idxSlice);
        if (!idxSlice && VexStr_equalsC(idxTy, "range")) {
            return VexEmit_exprIsString(ctx, (*e).as.index.object);
        }
        readonly VexExpr *arr = (*e).as.index.object;
        if ((*arr).kind == VEX_EXPR_IDENT) {
            readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*arr).as.lit);
            if (loc && (*loc).isSlice) {
                return VexStr_equalsC((*loc).typeName, "string") || VexStr_equalsC((*loc).typeName, "str");
            }
        } else if ((*arr).kind == VEX_EXPR_MEMBER) {
            VexStr mt;
            readonly VexField *f = VexEmit_resolveMemberField(ctx, arr, &mt);
            if (f && (*f).isSlice) {
                return VexStr_equalsC(mt, "string") || VexStr_equalsC(mt, "str");
            }
        }
    }
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee) {
        readonly VexExpr *cal = (*e).as.call.callee;
        if ((*cal).kind == VEX_EXPR_IDENT) {
            if (VexStr_equalsC((*cal).as.lit, "String") && (*e).as.call.argCount == 1u) {
                return true;
            }
            readonly VexMethod *m = VexEmit_findMethod((*ctx).cur, (*cal).as.lit);
            if (m && !(*m).returnIsSlice) {
                VexStr rt = VexEmit_substType(ctx, (*m).returnType);
                return VexStr_equalsC(rt, "string") || VexStr_equalsC(rt, "str");
            }
            readonly VexExternFn *ef = VexEmit_findExternFn((*ctx).cur, (*cal).as.lit, nullptr);
            if (ef && !(*ef).returnIsSlice) {
                return VexStr_equalsC((*ef).returnType, "string") || VexStr_equalsC((*ef).returnType, "str");
            }
        } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                   (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
            VexStr clsName = (*(*cal).as.member.object).as.lit;
            VexStr fnName = (*cal).as.member.field;
            if ((VexStr_equalsC(clsName, "Class") && VexStr_equalsC(fnName, "name")) ||
                (VexStr_equalsC(clsName, "Type") && VexStr_equalsC(fnName, "name")) ||
                (VexStr_equalsC(clsName, "Field") && VexStr_equalsC(fnName, "name")) ||
                (VexStr_equalsC(clsName, "UTF8") && VexStr_equalsC(fnName, "toString")) ||
                (VexStr_equalsC(clsName, "Console") && VexStr_equalsC(fnName, "readLine")) ||
                (VexStr_equalsC(clsName, "System") &&
                 (VexStr_equalsC(fnName, "osName") || VexStr_equalsC(fnName, "arch") || VexStr_equalsC(fnName, "env"))) ||
                (VexStr_equalsC(clsName, "Object") && VexStr_equalsC(fnName, "typeName")) ||
                (VexStr_equalsC(clsName, "Function") &&
                 (VexStr_equalsC(fnName, "getName") || VexStr_equalsC(fnName, "getFullName"))) ||
                (VexStr_equalsC(clsName, "String") && VexStr_equalsC(fnName, "parse"))) {
                return true;
            }
            readonly VexFile *targetCls = VexEmit_findClass(ctx, clsName);
            if (targetCls) {
                readonly VexMethod *m = VexEmit_findMethod(targetCls, fnName);
                if (!m) {
                    m = vex_overseer_find_impl_method((*ctx).overseer, targetCls, fnName, nullptr);
                }
                if (m && !(*m).returnIsSlice) {
                    return VexStr_equalsC((*m).returnType, "string") || VexStr_equalsC((*m).returnType, "str");
                }
                readonly VexExternFn *ef = VexEmit_findExternFn(targetCls, fnName, nullptr);
                if (ef && !(*ef).returnIsSlice) {
                    return VexStr_equalsC((*ef).returnType, "string") || VexStr_equalsC((*ef).returnType, "str");
                }
            }
        }
    }
    return false;
}

bool VexEmit_exprIsSlice(readonly VexEmitCtx *ctx, readonly VexExpr *e, VexStr *outElemTy)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*e).as.lit);
        if (loc && (*loc).isSlice) {
            if (outElemTy) {
                *outElemTy = VexEmit_substType(ctx, (*loc).typeName);
            }
            return true;
        }
        if (loc && !(*loc).isSlice) {
            readonly VexFile *lcls = VexEmit_findClass(ctx, (*loc).typeName);
            if (lcls && (*lcls).isPrimitive && VexStr_equalsC((*lcls).className, "Array") &&
                (*loc).mangledType.len > 6u && memcmp((*loc).mangledType.data, "Array_", 6u) == 0) {
                if (outElemTy) {
                    VexStr elem;
                    elem.data = (*loc).mangledType.data + 6u;
                    elem.len = (*loc).mangledType.len - 6u;
                    *outElemTy = elem;
                }
                return true;
            }
        }
        if (!loc && (*ctx).cur) {
            for (bytes mi = 0u; mi < (*(*ctx).cur).modVarCount; mi++) {
                if (VexStr_equals((*(*ctx).cur).modVars[mi].name, (*e).as.lit)) {
                    if ((*(*ctx).cur).modVars[mi].isSlice) {
                        if (outElemTy) {
                            *outElemTy = (*(*ctx).cur).modVars[mi].typeName;
                        }
                        return true;
                    }
                    readonly VexFile *mcls = VexEmit_findClass(ctx, (*(*ctx).cur).modVars[mi].typeName);
                    if (mcls && (*mcls).isPrimitive && VexStr_equalsC((*mcls).className, "Array") &&
                        (*(*ctx).cur).modVars[mi].genericArgCount == 1u) {
                        if (outElemTy) {
                            *outElemTy = (*(*ctx).cur).modVars[mi].genericArgs[0];
                        }
                        return true;
                    }
                    break;
                }
            }
        }
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_IDENT &&
            VexStr_equalsC((*(*e).as.member.object).as.lit, "File") &&
            (VexStr_equalsC((*e).as.member.field, "separator") ||
             VexStr_equalsC((*e).as.member.field, "pathSeparator"))) {
            if (outElemTy) {
                *outElemTy = VexStr_fromC("utf8");
            }
            return true;
        }
        VexStr mt;
        readonly VexField *f = VexEmit_resolveMemberField(ctx, e, &mt);
        if (f && (*f).isSlice) {
            if (outElemTy) {
                *outElemTy = mt;
            }
            return true;
        }
        if (f && !(*f).isSlice) {
            readonly VexFile *fcls = VexEmit_findClass(ctx, (*f).typeName);
            if (fcls && (*fcls).isPrimitive && VexStr_equalsC((*fcls).className, "Array") &&
                mt.len > 6u && memcmp(mt.data, "Array_", 6u) == 0) {
                if (outElemTy) {
                    VexStr elem;
                    elem.data = mt.data + 6u;
                    elem.len = mt.len - 6u;
                    *outElemTy = elem;
                }
                return true;
            }
        }
        if (false) {
            return true;
        }
    }
    if ((*e).kind == VEX_EXPR_SLICE) {
        bool objSl = false;
        VexStr objTy = VexEmit_inferExprType(ctx, (*e).as.slice.object, &objSl);
        if (!objSl && vex_prim_is_varutf8(objTy, nullptr)) {
            if (outElemTy) {
                *outElemTy = VexStr_fromC("utf8");
            }
            return true;
        }
        return VexEmit_exprIsSlice(ctx, (*e).as.slice.object, outElemTy);
    }
    if ((*e).kind == VEX_EXPR_INDEX && (*e).as.index.object && (*e).as.index.index) {
        bool idxSlice = false;
        VexStr idxTy = VexEmit_inferExprType(ctx, (*e).as.index.index, &idxSlice);
        if (!idxSlice && VexStr_equalsC(idxTy, "range")) {
            return VexEmit_exprIsSlice(ctx, (*e).as.index.object, outElemTy);
        }
    }
    if ((*e).kind == VEX_EXPR_VIEW_LIT) {
        bool dummySlice = false;
        VexStr et = VexEmit_inferExprType(ctx, e, &dummySlice);
        if (outElemTy) {
            *outElemTy = et;
        }
        return true;
    }
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee &&
        (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
        (*(*e).as.call.callee).as.member.object &&
        (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT) {
        VexStr cName = (*(*(*e).as.call.callee).as.member.object).as.lit;
        VexStr fName = (*(*e).as.call.callee).as.member.field;
        if (VexStr_equalsC(cName, "Array") && VexStr_equalsC(fName, "copy") &&
            (*e).as.call.argCount == 1u) {
            return VexEmit_exprIsSlice(ctx, (*e).as.call.args[0], outElemTy);
        }
        if (VexStr_equalsC(cName, "UTF8") && VexStr_equalsC(fName, "fromString") &&
            (*e).as.call.argCount == 1u) {
            if (outElemTy) {
                *outElemTy = VexStr_fromC("utf8");
            }
            return true;
        }
        if (VexStr_equalsC(cName, "Class") && VexStr_equalsC(fName, "fields") &&
            (*e).as.call.argCount == 1u) {
            if (outElemTy) {
                *outElemTy = VexStr_fromC("Field");
            }
            return true;
        }
        if (VexStr_equalsC(cName, "Class") &&
            (VexStr_equalsC(fName, "functions") || VexStr_equalsC(fName, "interfaces")) &&
            (*e).as.call.argCount == 1u) {
            if (outElemTy) {
                *outElemTy = VexStr_fromC("string");
            }
            return true;
        }
    }
    return false;
}

bool VexEmit_exprIsClassHandle(readonly VexEmitCtx *ctx, readonly VexExpr *e, VexStr *outMangled)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_SELF && (*ctx).inInterface) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_SELF && (*ctx).cur && (*(*ctx).cur).hasStruct && !VexEmit_isValueClass((*ctx).cur)) {
        if (outMangled) {
            *outMangled = (*ctx).activeMangledClass.len > 0u
                          ? (*ctx).activeMangledClass
                          : (*(*ctx).cur).className;
        }
        return true;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*e).as.lit);
        if (loc && VexEmit_isClassHandleType(ctx, (*loc).typeName, (*loc).isSlice)) {
            if (outMangled) {
                *outMangled = (*loc).mangledType.len > 0u ? (*loc).mangledType : (*loc).typeName;
            }
            return true;
        }
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        VexStr mt;
        readonly VexField *f = VexEmit_resolveMemberField(ctx, e, &mt);
        if (f && VexEmit_isClassHandleType(ctx, VexEmit_substType(ctx, (*f).typeName), (*f).isSlice)) {
            if (outMangled) {
                *outMangled = mt;
            }
            return true;
        }
    }
    if ((*e).kind == VEX_EXPR_INDEX && (*e).as.index.object) {
        readonly VexExpr *arr = (*e).as.index.object;
        if ((*arr).kind == VEX_EXPR_IDENT) {
            readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*arr).as.lit);
            if (loc && (*loc).isSlice && VexEmit_isClassHandleType(ctx, (*loc).typeName, false)) {
                if (outMangled) {
                    *outMangled = (*loc).mangledType.len > 0u ? (*loc).mangledType : (*loc).typeName;
                }
                return true;
            }
        } else if ((*arr).kind == VEX_EXPR_MEMBER) {
            VexStr mt;
            readonly VexField *f = VexEmit_resolveMemberField(ctx, arr, &mt);
            if (f && (*f).isSlice && VexEmit_isClassHandleType(ctx, VexEmit_substType(ctx, (*f).typeName), false)) {
                if (outMangled) {
                    *outMangled = mt;
                }
                return true;
            }
        }
    }
    return false;
}

fn VexEmit_typeSpec(readonly VexEmitCtx *ctx, FILE *out, VexStr rawTy, bool isSlice)
{
    VexStr ty = VexEmit_substType(ctx, rawTy);
    if (ty.len >= 2u && ty.data[ty.len - 2u] == '[' && ty.data[ty.len - 1u] == ']') {
        ty.len = ty.len - 2u;
        isSlice = true;
    }
    if (isSlice) {
        fprintf(out, "VexSlice_%.*s", (i32) ty.len, ty.data);
        return;
    }
    if (ty.len == 0u) {
        fputs("void", out);
        return;
    }
    if (VexStr_equalsC(ty, "int")) { fputs("i32", out); return; }
    if (VexStr_equalsC(ty, "float")) { fputs("f32", out); return; }
    if (VexStr_equalsC(ty, "double")) { fputs("f64", out); return; }
    if (VexStr_equalsC(ty, "string")) { fputs("str", out); return; }
    if (VexStr_equalsC(ty, "color")) { fputs("VexColor", out); return; }
    if (VexStr_equalsC(ty, "enum")) { fputs("u32", out); return; }
    if (VexStr_equalsC(ty, "Class")) { fputs("const VexClass*", out); return; }
    if (VexStr_equalsC(ty, "Type")) { fputs("const VexType*", out); return; }
    if (VexStr_equalsC(ty, "Field")) { fputs("const VexField*", out); return; }
    if (VexStr_equalsC(ty, "Range")) { fputs("VexRange", out); return; }
    u32 vuCap = 0u;
    if (vex_prim_is_varutf8(ty, &vuCap)) {
        fprintf(out, "VexVarUtf8_%u", vuCap);
        return;
    }
    if (vex_prim_is_varutf16(ty, &vuCap)) {
        fprintf(out, "VexVarUtf16_%u", vuCap);
        return;
    }
    if (ctx && (*ctx).overseer) {
        readonly VexFile *pOwner = nullptr;
        readonly VexParamDecl *pDecl = vex_overseer_find_param_decl((*ctx).overseer, (*ctx).cur, ty, &pOwner);
        if (!pDecl && !vex_overseer_is_known_type((*ctx).overseer, (*ctx).cur, ty)) {
            (discard) vex_overseer_find_param_variant_unqualified((*ctx).overseer, (*ctx).cur, ty, &pDecl, &pOwner, nullptr);
        }
        if (pDecl && pOwner) {
            fprintf(out, "%.*s_%.*s", (i32) (*pOwner).className.len, (*pOwner).className.data,
                    (i32) (*pDecl).name.len, (*pDecl).name.data);
            return;
        }
    }
    fprintf(out, "%.*s", (i32) ty.len, ty.data);
}

fn VexEmit_typeCtx(readonly VexEmitCtx *ctx, FILE *out, VexStr rawTy)
{
    VexEmit_typeSpec(ctx, out, rawTy, false);
}

fn VexEmit_emitColorFromIntLit(FILE *out, readonly VexExpr *e)
{
    char buf[64];
    bytes n = 0u;
    for (bytes i = 0u; i < (*e).as.lit.len && n + 1u < sizeof(buf); i++) {
        char ch = (*e).as.lit.data[i];
        if (ch != '_') {
            buf[n] = ch;
            n = n + 1u;
        }
    }
    buf[n] = '\0';
    u32 hex = (u32) strtoull(buf, nullptr, 0);
    f64 r = (f64)((hex >> 24u) & 0xFFu) / 255.0;
    f64 g = (f64)((hex >> 16u) & 0xFFu) / 255.0;
    f64 b = (f64)((hex >> 8u) & 0xFFu) / 255.0;
    f64 a = (f64)(hex & 0xFFu) / 255.0;
    fprintf(out, "((VexColor){ %.9ff, %.9ff, %.9ff, %.9ff })", r, g, b, a);
}

fn VexEmit_fnFieldDecl(readonly VexEmitCtx *ctx, FILE *out, readonly VexField *fld)
{
    if ((*fld).fnVariadic) {
        fprintf(out, "void *%.*s", (i32) (*fld).name.len, (*fld).name.data);
        return;
    }
    VexEmit_typeCtx(ctx, out, (*fld).fnReturnType);
    fprintf(out, " (*%.*s)(", (i32) (*fld).name.len, (*fld).name.data);
    if ((*fld).fnParamCount == 0u) {
        fputs("void", out);
    } else {
        bytes emitted = 0u;
        for (bytes i = 0u; i < (*fld).fnParamCount; i++) {
            bytes packIdx = 0u;
            if ((*fld).fnParamIsPack && i + 1u == (*fld).fnParamCount &&
                VexEmit_isVariadicPackType(ctx, (*fld).fnParamTypes[i], &packIdx)) {
                for (bytes k = packIdx; k < (*ctx).substArgCount; k++) {
                    if (emitted > 0u) {
                        fputs(", ", out);
                    }
                    VexEmit_typeSpec(ctx, out, (*ctx).substArgs[k], false);
                    emitted = emitted + 1u;
                }
            } else {
                if (emitted > 0u) {
                    fputs(", ", out);
                }
                VexEmit_typeSpec(ctx, out, (*fld).fnParamTypes[i],
                                 (*fld).fnParamSlices ? (*fld).fnParamSlices[i] : false);
                emitted = emitted + 1u;
            }
        }
        if (emitted == 0u) {
            fputs("void", out);
        }
    }
    fputc(')', out);
}

fn VexEmit_fnParamDecl(readonly VexEmitCtx *ctx, FILE *out, readonly VexParam *pr)
{
    VexEmit_typeCtx(ctx, out, (*pr).fnReturnType);
    fprintf(out, " (*%.*s)(", (i32) (*pr).name.len, (*pr).name.data);
    if ((*pr).fnParamCount == 0u) {
        fputs("void", out);
    } else {
        for (bytes i = 0u; i < (*pr).fnParamCount; i++) {
            if (i > 0u) {
                fputs(", ", out);
            }
            VexEmit_typeCtx(ctx, out, (*pr).fnParamTypes[i]);
        }
    }
    fputc(')', out);
}

bool VexEmit_emitSubclassUpcastIfNeeded(VexEmitCtx *ctx, readonly VexExpr *arg,
                                               VexStr targetType, bool targetIsSlice)
{
    if (!ctx || !arg || targetIsSlice || targetType.len == 0u) {
        return false;
    }
    bool argSlice = false;
    VexStr argTy = VexEmit_inferExprType(ctx, arg, &argSlice);
    if (argSlice || argTy.len == 0u || VexStr_equals(argTy, targetType)) {
        return false;
    }
    if (!VexEmit_isSubclassOf(ctx, argTy, targetType)) {
        return false;
    }
    readonly VexFile *targetCls = VexEmit_findClass(ctx, targetType);
    if (!targetCls || VexEmit_isValueClass(targetCls)) {
        return false;
    }
    FILE *out = (*ctx).out;
    if (VexEmit_isStatelessAbstract(targetCls)) {
        VexStr subMangled = argTy;
        if ((*arg).kind == VEX_EXPR_IDENT) {
            VexStr lm = VexEmit_findLocalMangledType(ctx, (*arg).as.lit);
            if (lm.len > 0u) {
                subMangled = lm;
            }
        }
        fprintf(out, "%.*s_to_%.*s(",
                (i32) subMangled.len, subMangled.data,
                (i32) targetType.len, targetType.data);
        VexEmit_expr(ctx, arg);
        fputc(')', out);
        return true;
    }
    if ((*arg).kind == VEX_EXPR_IDENT || (*arg).kind == VEX_EXPR_SELF) {
        fprintf(out, "((%.*s){ ", (i32) targetType.len, targetType.data);
        VexEmit_expr(ctx, arg);
        fprintf(out, ".id, (%.*sData*) ", (i32) targetType.len, targetType.data);
        VexEmit_expr(ctx, arg);
        fputs(".ptr })", out);
    } else {
        fprintf(out, "({ %.*s _vex_up = (", (i32) argTy.len, argTy.data);
        VexEmit_expr(ctx, arg);
        fprintf(out, "); ((%.*s){ _vex_up.id, (%.*sData*) _vex_up.ptr }); })",
                (i32) targetType.len, targetType.data,
                (i32) targetType.len, targetType.data);
    }
    return true;
}
static bool VexEmit_exprIsBlock(readonly VexEmitCtx *ctx, readonly VexExpr *e, VexStr *outType, bool *outIsSlice)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*e).as.lit);
        if (loc && (*loc).isSlice) {
            if (outType) {
                *outType = (*loc).mangledType.len > 0u ? (*loc).mangledType : (*loc).typeName;
            }
            if (outIsSlice) {
                *outIsSlice = true;
            }
            return true;
        }
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        VexStr mt;
        readonly VexField *f = VexEmit_resolveMemberField(ctx, e, &mt);
        if (f && (*f).isSlice) {
            if (outType) {
                *outType = mt;
            }
            if (outIsSlice) {
                *outIsSlice = (*f).isSlice;
            }
            return true;
        }
    }
    return false;
}

fn VexEmit_condExpr(VexEmitCtx *ctx, readonly VexExpr *e)
{
    FILE *out = (*ctx).out;
    if (!e) {
        return;
    }
    if ((*e).kind == VEX_EXPR_UNARY && (*e).as.unary.op == VEX_TOK_BANG) {
        fputs("(!", out);
        VexEmit_condExpr(ctx, (*e).as.unary.operand);
        fputc(')', out);
        return;
    }
    if ((*e).kind == VEX_EXPR_BINARY &&
        ((*e).as.binary.op == VEX_TOK_AND || (*e).as.binary.op == VEX_TOK_OR)) {
        fputc('(', out);
        VexEmit_condExpr(ctx, (*e).as.binary.left);
        fputs((*e).as.binary.op == VEX_TOK_AND ? " && " : " || ", out);
        VexEmit_condExpr(ctx, (*e).as.binary.right);
        fputc(')', out);
        return;
    }
    VexStr hty;
    if (VexEmit_exprIsClassHandle(ctx, e, &hty)) {
        if ((*e).kind == VEX_EXPR_IDENT || (*e).kind == VEX_EXPR_SELF) {
            fputs("vex_handle_truthy(", out);
            VexEmit_expr(ctx, e);
            fputs(".id, ", out);
            VexEmit_expr(ctx, e);
            fputs(".ptr, __FILE__, __LINE__)", out);
        } else {
            fputs("({ ", out);
            VexEmit_typeSpec(ctx, out, hty, false);
            fputs(" _vex_h = (", out);
            VexEmit_expr(ctx, e);
            fputs("); vex_handle_truthy(_vex_h.id, _vex_h.ptr, __FILE__, __LINE__); })", out);
        }
        return;
    }
    VexStr bty;
    bool bSlice = false;
    if (VexEmit_exprIsBlock(ctx, e, &bty, &bSlice)) {
        if ((*e).kind == VEX_EXPR_IDENT) {
            fputs("(", out);
            VexEmit_expr(ctx, e);
            fputs(".ptr != nullptr && ", out);
            VexEmit_expr(ctx, e);
            fputs(".len > 0u)", out);
        } else {
            fputs("({ ", out);
            VexEmit_typeSpec(ctx, out, bty, bSlice);
            fputs(" _vex_b = (", out);
            VexEmit_expr(ctx, e);
            fputs("); _vex_b.ptr != nullptr && _vex_b.len > 0u; })", out);
        }
        return;
    }
    if (VexEmit_exprIsString(ctx, e)) {
        if ((*e).kind == VEX_EXPR_IDENT) {
            fputs("(", out);
            VexEmit_expr(ctx, e);
            fputs(".ptr != nullptr && ", out);
            VexEmit_expr(ctx, e);
            fputs(".len > 0u)", out);
        } else {
            fputs("({ str _vex_cs = (", out);
            VexEmit_expr(ctx, e);
            fputs("); _vex_cs.ptr != nullptr && _vex_cs.len > 0u; })", out);
        }
        return;
    }
    if (VexEmit_isAnyExpr(ctx, e)) {
        if ((*e).kind == VEX_EXPR_IDENT) {
            fputs("(", out);
            VexEmit_expr(ctx, e);
            fputs(".ptr != nullptr)", out);
        } else {
            fputs("({ VexAny _vex_a = (", out);
            VexEmit_expr(ctx, e);
            fputs("); _vex_a.ptr != nullptr; })", out);
        }
        return;
    }
    VexEmit_emitExprUnwrapped(ctx, e);
}

fn VexEmit_emitBaseChain(readonly VexEmitCtx *ctx, FILE *out, readonly VexFile *cls, VexStr field)
{
    readonly VexFile *walk = cls;
    u32 guard = 0u;
    while (walk && !VexEmit_classHasOwnField(walk, field) &&
           (*walk).inheritsStruct && (*walk).parentName.len > 0u && guard < 16u) {
        fputs("base.", out);
        walk = VexEmit_findClass(ctx, (*walk).parentName);
        guard = guard + 1u;
    }
}

fn VexEmit_selfFieldAccess(VexEmitCtx *ctx, VexStr field)
{
    readonly VexFile *cur = (*ctx).cur;
    if (VexEmit_isValueClass(cur)) {
        if ((*ctx).inConstruct) {
            fprintf((*ctx).out, "self.%.*s", (i32) field.len, field.data);
        } else {
            fprintf((*ctx).out, "(*self).%.*s", (i32) field.len, field.data);
        }
        return;
    }
    string ptrExpr = "(vex_checked_handle(self.id, self.ptr, __FILE__, __LINE__), self.ptr)";
    fprintf((*ctx).out, "(*%s).", ptrExpr);
    VexEmit_emitBaseChain(ctx, (*ctx).out, cur, field);
    fprintf((*ctx).out, "%.*s", (i32) field.len, field.data);
}

bool VexEmit_isProofSafe(readonly VexEmitCtx *ctx, const void *node, VexMirCheckKind kind)
{
    return !(*ctx).isDebug && (*ctx).mir &&
           vex_mir_lookup_proof((*ctx).mir, node, kind) == VEX_PROOF_SAFE;
}

static bool VexEmit_isModVarAtomic(readonly VexEmitCtx *ctx, VexStr name)
{
    if (!(*ctx).cur) {
        return false;
    }
    for (bytes i = 0u; i < (*(*ctx).cur).modVarCount; i++) {
        if (VexStr_equals((*(*ctx).cur).modVars[i].name, name) &&
            (*(*ctx).cur).modVars[i].isAtomic) {
            return true;
        }
    }
    return false;
}

bool VexEmit_isAtomicWrapperField(readonly VexField *f)
{
    return f != nullptr && !(*f).isSlice &&
           (VexStr_equalsC((*f).typeName, "atomic") || VexStr_equalsC((*f).typeName, "Atomic"));
}

bool VexEmit_isTargetAtomic(readonly VexEmitCtx *ctx, readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        return VexEmit_isLocalAtomic(ctx, (*e).as.lit) || VexEmit_isModVarAtomic(ctx, (*e).as.lit);
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        readonly VexField *f = VexEmit_resolveMemberField(ctx, e, nullptr);
        return f && ((*f).isAtomic || VexEmit_isAtomicWrapperField(f));
    }
    return false;
}

fn VexEmit_emitAtomicLValue(VexEmitCtx *ctx, readonly VexExpr *e)
{
    FILE *out = (*ctx).out;
    if (!e) {
        return;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        fprintf(out, "%.*s", (i32) (*e).as.lit.len, (*e).as.lit.data);
        return;
    }
    if ((*e).kind == VEX_EXPR_MEMBER && (*e).as.member.object) {
        readonly VexExpr *obj = (*e).as.member.object;
        VexStr fld = (*e).as.member.field;
        readonly VexField *rf = VexEmit_resolveMemberField(ctx, e, nullptr);
        bool isWrap = VexEmit_isAtomicWrapperField(rf);
        if ((*obj).kind == VEX_EXPR_SELF) {
            VexEmit_selfFieldAccess(ctx, fld);
            if (isWrap) {
                fputs(".value", out);
            }
            return;
        }
        if ((*obj).kind == VEX_EXPR_IDENT) {
            VexStr ltype = VexEmit_findLocalType(ctx, (*obj).as.lit);
            if (ltype.len > 0u) {
                readonly VexFile *lcls = VexEmit_findClass(ctx, ltype);
                if (lcls) {
                    if (VexEmit_isValueClass(lcls)) {
                        fprintf(out, "%.*s.%.*s%s",
                                (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                (i32) fld.len, fld.data,
                                isWrap ? ".value" : "");
                    } else {
                        if (VexEmit_isProofSafe(ctx, e, VEX_CHECK_LIVE)) {
                            fprintf(out, "(*%.*s.ptr).",
                                    (i32) (*obj).as.lit.len, (*obj).as.lit.data);
                        } else {
                            fprintf(out, "(*(vex_checked_handle(%.*s.id, %.*s.ptr, __FILE__, __LINE__), %.*s.ptr)).",
                                    (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                    (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                    (i32) (*obj).as.lit.len, (*obj).as.lit.data);
                        }
                        VexEmit_emitBaseChain(ctx, out, lcls, fld);
                        fprintf(out, "%.*s%s", (i32) fld.len, fld.data, isWrap ? ".value" : "");
                    }
                    return;
                }
            }
        }
        VexEmit_expr(ctx, obj);
        fprintf(out, ".%.*s%s", (i32) fld.len, fld.data, isWrap ? ".value" : "");
        return;
    }
    VexEmit_expr(ctx, e);
}

fn VexEmit_op(FILE *out, VexTokenKind op)
{
    string s = vex_tok_op_str(op);
    fputs(s[0] != '\0' ? s : "?", out);
}

readonly VexFile *VexEmit_getPrimWrapperClass(readonly VexEmitCtx *ctx, readonly VexExpr *e)
{
    if (!e || (*e).kind != VEX_EXPR_IDENT) {
        return nullptr;
    }
    readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*e).as.lit);
    if (loc) {
        if ((*loc).isSlice) {
            return nullptr;
        }
        readonly VexFile *cls = VexEmit_findClass(ctx, (*loc).typeName);
        if (cls && (*cls).isPrimitive && (*cls).primitiveFieldCount == 1u &&
            !VexStr_equalsC((*cls).className, "Coexist")) {
            return cls;
        }
        return nullptr;
    }
    if ((*ctx).cur) {
        for (bytes mi = 0u; mi < (*(*ctx).cur).modVarCount; mi++) {
            if (VexStr_equals((*(*ctx).cur).modVars[mi].name, (*e).as.lit)) {
                if ((*(*ctx).cur).modVars[mi].isSlice) {
                    return nullptr;
                }
                readonly VexFile *cls = VexEmit_findClass(ctx, (*(*ctx).cur).modVars[mi].typeName);
                if (cls && (*cls).isPrimitive && (*cls).primitiveFieldCount == 1u &&
                    !VexStr_equalsC((*cls).className, "Coexist")) {
                    return cls;
                }
                return nullptr;
            }
        }
    }
    return nullptr;
}

static fn VexEmit_emitPrimUnwrap(VexEmitCtx *ctx, VexStr varName, readonly VexFile *cls)
{
    FILE *out = (*ctx).out;
    if (VexStr_equalsC((*cls).className, "Atomic") || VexStr_equalsC((*cls).className, "Reactive")) {
        fprintf(out, "atomic_load_explicit(&%.*s.value, memory_order_acquire)",
                (i32) varName.len, varName.data);
    } else if (VexStr_equalsC((*cls).className, "Sync")) {
        fprintf(out,
                "({ vex_sync_lock(&%.*s.locked); typeof_unqual(%.*s.value) _vex_v = %.*s.value; vex_sync_unlock(&%.*s.locked); _vex_v; })",
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
    } else if (VexStr_equalsC((*cls).className, "Probable")) {
        fprintf(out,
                "(vex_probable_roll(&%.*s.seed, %.*s.weight, %.*s.total) ? %.*s.value : (typeof_unqual(%.*s.value)){0})",
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
    } else if (VexStr_equalsC((*cls).className, "Maybe")) {
        fprintf(out,
                "(%.*s.present ? %.*s.value : (typeof_unqual(%.*s.value)){0})",
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
    } else if (VexStr_equalsC((*cls).className, "Future")) {
        fprintf(out,
                "(atomic_load_explicit(&%.*s.ready, memory_order_acquire) ? %.*s.value : (typeof_unqual(%.*s.value)){0})",
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
    } else if (VexStr_equalsC((*cls).className, "Lazy")) {
        fprintf(out,
                "({ if (!%.*s.ready) { %.*s.value = (%.*s.get != nullptr) ? %.*s.get() : (typeof_unqual(%.*s.value)){0}; %.*s.ready = true; } %.*s.value; })",
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
    } else if (VexStr_equalsC((*cls).className, "Virtual")) {
        VexStr ct = VexEmit_findLocalMangledType(ctx, varName);
        bool isVArr = ct.len >= 14u && memcmp(ct.data, "Virtual_Array_", 14u) == 0;
        bool isVStr = VexStr_equalsC(ct, "Virtual_string");
        if (isVArr) {
            fprintf(out,
                    "({ if (%.*s.gpuBuf != 0u && %.*s.dirtyOnGpu && %.*s.value.data.ptr != nullptr) { vex_virtual_readback(%.*s.device, %.*s.gpuBuf, %.*s.byteOffset, %.*s.value.data.ptr, %.*s.byteLen); %.*s.dirtyOnGpu = false; } %.*s.value; })",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data);
        } else if (isVStr) {
            fprintf(out,
                    "({ if (%.*s.gpuBuf != 0u && %.*s.dirtyOnGpu && %.*s.byteLen > 0u) { char *_vs = (char*) vex_arena_alloc(vex_ctx_arena(), 0x5653ULL, %.*s.byteLen, nullptr); if (_vs && vex_virtual_readback(%.*s.device, %.*s.gpuBuf, %.*s.byteOffset, _vs, %.*s.byteLen)) { _vs[%.*s.byteLen - 1u] = '\\0'; %.*s.value = vex_str_from_parts(_vs, %.*s.byteLen - 1u); } %.*s.dirtyOnGpu = false; } %.*s.value; })",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
        } else {
            fprintf(out,
                    "({ if (%.*s.gpuBuf != 0u && %.*s.dirtyOnGpu) { vex_virtual_readback(%.*s.device, %.*s.gpuBuf, %.*s.byteOffset, &%.*s.value, sizeof(%.*s.value)); %.*s.dirtyOnGpu = false; } %.*s.value; })",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
        }
    } else if (VexStr_equalsC((*cls).className, "Mail")) {
        fprintf(out,
                "({ typeof(%.*s.value) _mr = %.*s.value; if (%.*s.box != 0u) { vex_mail_read(%.*s.box, &_mr, sizeof(_mr)); } _mr; })",
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data);
    } else if (VexStr_equalsC((*cls).className, "Secure")) {
        fprintf(out,
                "({ typeof(%.*s.value) _sr = {0}; if (%.*s.box != 0u) { vex_secure_read(%.*s.box, &_sr, sizeof(_sr)); } _sr; })",
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data);
    } else if (VexStr_equalsC((*cls).className, "Transient")) {
        fprintf(out,
                "({ typeof(%.*s.value) _tr = {0}; if (%.*s.box != 0u) { vex_transient_read(%.*s.box, &_tr, sizeof(_tr)); } _tr; })",
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data);
    } else if ((*cls).fields[0].isFnField && (*cls).fields[0].fnParamCount == 0u) {
        VexStr pf = (*cls).fields[0].name;
        fprintf(out,
                "((%.*s.%.*s != nullptr) ? %.*s.%.*s() : (typeof(%.*s.%.*s())){0})",
                (i32) varName.len, varName.data, (i32) pf.len, pf.data,
                (i32) varName.len, varName.data, (i32) pf.len, pf.data,
                (i32) varName.len, varName.data, (i32) pf.len, pf.data);
    } else {
        VexStr pf = (*cls).fields[0].name;
        fprintf(out, "%.*s.%.*s",
                (i32) varName.len, varName.data,
                (i32) pf.len, pf.data);
    }
}

fn VexEmit_emitExprUnwrapped(VexEmitCtx *ctx, readonly VexExpr *e)
{
    readonly VexFile *pcls = VexEmit_getPrimWrapperClass(ctx, e);
    if (pcls) {
        VexEmit_emitPrimUnwrap(ctx, (*e).as.lit, pcls);
        return;
    }
    if (e && (*e).kind == VEX_EXPR_MEMBER) {
        VexStr fty;
        readonly VexField *fld = VexEmit_resolveMemberField(ctx, e, &fty);
        if (fld && !(*fld).isSlice) {
            readonly VexFile *fcls = VexEmit_findClass(ctx, (*fld).typeName);
            if (fcls && (*fcls).isPrimitive && VexStr_equalsC((*fcls).className, "Array")) {
                fputc('(', (*ctx).out);
                VexEmit_expr(ctx, e);
                fputs(").data", (*ctx).out);
                return;
            }
        }
    }
    VexEmit_expr(ctx, e);
}

static string VexEmit_compoundBinOp(VexTokenKind aop)
{
    string s = vex_tok_compound_bin_str(aop);
    return s ? s : "+";
}

fn VexEmit_emitPrimWrite(VexEmitCtx *ctx, VexStr varName, readonly VexFile *cls,
                                VexTokenKind aop, readonly VexExpr *rhs)
{
    FILE *out = (*ctx).out;
    bool isNull = rhs && (*rhs).kind == VEX_EXPR_NULL;
    if (VexStr_equalsC((*cls).className, "Reactive")) {
        if (aop == VEX_TOK_ASSIGN && isNull) {
            fprintf(out,
                    "{ typeof_unqual(%.*s.value) _vex_old = atomic_exchange_explicit(&%.*s.value, (typeof_unqual(%.*s.value)){0}, memory_order_acq_rel); if (%.*s.onRemove != nullptr) { %.*s.onRemove(_vex_old); } }\n",
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
        } else if (aop == VEX_TOK_ASSIGN) {
            fprintf(out, "{ typeof_unqual(%.*s.value) _vex_new = (",
                    (i32) varName.len, varName.data);
            VexEmit_emitExprUnwrapped(ctx, rhs);
            fprintf(out,
                    "); typeof_unqual(%.*s.value) _vex_old = atomic_exchange_explicit(&%.*s.value, _vex_new, memory_order_acq_rel); if (%.*s.onSet != nullptr) { %.*s.onSet(_vex_new); } if (_vex_old != _vex_new && %.*s.onChange != nullptr) { %.*s.onChange(_vex_new); } }\n",
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
        } else {
            string bop = VexEmit_compoundBinOp(aop);
            fprintf(out, "{ typeof_unqual(%.*s.value) _vex_rhs = (",
                    (i32) varName.len, varName.data);
            VexEmit_emitExprUnwrapped(ctx, rhs);
            fprintf(out,
                    "); typeof_unqual(%.*s.value) _vex_old = atomic_load_explicit(&%.*s.value, memory_order_relaxed); typeof_unqual(%.*s.value) _vex_new; do { _vex_new = (typeof_unqual(%.*s.value))(_vex_old %s _vex_rhs); } while (!atomic_compare_exchange_weak_explicit(&%.*s.value, &_vex_old, _vex_new, memory_order_acq_rel, memory_order_relaxed)); if (%.*s.onSet != nullptr) { %.*s.onSet(_vex_new); } if (_vex_old != _vex_new && %.*s.onChange != nullptr) { %.*s.onChange(_vex_new); } }\n",
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    bop,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
        }
        return;
    }
    if (VexStr_equalsC((*cls).className, "Atomic")) {
        if (aop == VEX_TOK_ASSIGN) {
            fprintf(out, "atomic_store_explicit(&%.*s.value, ",
                    (i32) varName.len, varName.data);
            if (isNull) {
                fprintf(out, "(typeof_unqual(%.*s.value)){0}", (i32) varName.len, varName.data);
            } else {
                VexEmit_emitExprUnwrapped(ctx, rhs);
            }
            fputs(", memory_order_release);\n", out);
        } else {
            string bop = VexEmit_compoundBinOp(aop);
            fprintf(out, "{ typeof_unqual(%.*s.value) _vex_rhs = (",
                    (i32) varName.len, varName.data);
            VexEmit_emitExprUnwrapped(ctx, rhs);
            fprintf(out,
                    "); typeof_unqual(%.*s.value) _vex_old = atomic_load_explicit(&%.*s.value, memory_order_relaxed); typeof_unqual(%.*s.value) _vex_new; do { _vex_new = (typeof_unqual(%.*s.value))(_vex_old %s _vex_rhs); } while (!atomic_compare_exchange_weak_explicit(&%.*s.value, &_vex_old, _vex_new, memory_order_acq_rel, memory_order_relaxed)); }\n",
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    bop,
                    (i32) varName.len, varName.data);
        }
        return;
    }
    if (VexStr_equalsC((*cls).className, "Maybe")) {
        if (aop == VEX_TOK_ASSIGN && isNull) {
            fprintf(out, "{ %.*s.value = (typeof_unqual(%.*s.value)){0}; %.*s.present = false; }\n",
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
        } else {
            fprintf(out, "{ %.*s.value ", (i32) varName.len, varName.data);
            VexEmit_op(out, aop);
            fputs(" (", out);
            VexEmit_emitExprUnwrapped(ctx, rhs);
            fprintf(out, "); %.*s.present = true; }\n", (i32) varName.len, varName.data);
        }
        return;
    }
    if (VexStr_equalsC((*cls).className, "Future")) {
        if (aop == VEX_TOK_ASSIGN && isNull) {
            fprintf(out, "{ %.*s.value = (typeof_unqual(%.*s.value)){0}; atomic_store_explicit(&%.*s.ready, false, memory_order_release); }\n",
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
        } else {
            fprintf(out, "{ %.*s.value ", (i32) varName.len, varName.data);
            VexEmit_op(out, aop);
            fputs(" (", out);
            VexEmit_emitExprUnwrapped(ctx, rhs);
            fprintf(out, "); atomic_store_explicit(&%.*s.ready, true, memory_order_release); }\n",
                    (i32) varName.len, varName.data);
        }
        return;
    }
    if (VexStr_equalsC((*cls).className, "Sync")) {
        fprintf(out, "{ vex_sync_lock(&%.*s.locked); %.*s.value ",
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
        VexEmit_op(out, aop);
        fputs(" (", out);
        if (aop == VEX_TOK_ASSIGN && isNull) {
            fprintf(out, "(typeof_unqual(%.*s.value)){0}", (i32) varName.len, varName.data);
        } else {
            VexEmit_emitExprUnwrapped(ctx, rhs);
        }
        fprintf(out, "); vex_sync_unlock(&%.*s.locked); }\n",
                (i32) varName.len, varName.data);
        return;
    }
    if (VexStr_equalsC((*cls).className, "Lazy") && aop == VEX_TOK_ASSIGN) {
        fprintf(out, "{ %.*s.get = ", (i32) varName.len, varName.data);
        VexEmit_emitExprUnwrapped(ctx, rhs);
        fprintf(out, "; %.*s.ready = false; }\n", (i32) varName.len, varName.data);
        return;
    }
    if (VexStr_equalsC((*cls).className, "Virtual")) {
        VexStr ct = VexEmit_findLocalMangledType(ctx, varName);
        bool isVArr = ct.len >= 14u && memcmp(ct.data, "Virtual_Array_", 14u) == 0;
        bool isVStr = VexStr_equalsC(ct, "Virtual_string");
        if (isVArr && aop == VEX_TOK_ASSIGN) {
            fprintf(out, "{ vex_virtual_free(%.*s.device, %.*s.gpuBuf); %.*s.value = (",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
            VexEmit_emitExprUnwrapped(ctx, rhs);
            fprintf(out, "); bytes _vbl = %.*s.value.data.len * sizeof(*%.*s.value.data.ptr); %.*s.gpuBuf = vex_virtual_alloc(&%.*s.device, %.*s.value.data.ptr, _vbl); %.*s.byteOffset = 0u; %.*s.byteLen = _vbl; %.*s.dirtyOnGpu = false; }\n",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data);
            return;
        }
        if (isVStr && aop == VEX_TOK_ASSIGN) {
            fprintf(out, "{ vex_virtual_free(%.*s.device, %.*s.gpuBuf); %.*s.value = (",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
            VexEmit_emitExprUnwrapped(ctx, rhs);
            fprintf(out, "); bytes _vbl = %.*s.value.ptr ? (%.*s.value.len + 1u) : 0u; %.*s.gpuBuf = vex_virtual_alloc(&%.*s.device, %.*s.value.ptr, _vbl); %.*s.byteOffset = 0u; %.*s.byteLen = _vbl; %.*s.dirtyOnGpu = false; }\n",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data);
            return;
        }
        fprintf(out, "{ if (%.*s.gpuBuf != 0u && %.*s.dirtyOnGpu) { vex_virtual_readback(%.*s.device, %.*s.gpuBuf, %.*s.byteOffset, &%.*s.value, sizeof(%.*s.value)); } %.*s.value ",
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data);
        VexEmit_op(out, aop);
        fputs(" (", out);
        VexEmit_emitExprUnwrapped(ctx, rhs);
        fprintf(out, "); if (%.*s.gpuBuf == 0u) { %.*s.gpuBuf = vex_virtual_alloc(&%.*s.device, &%.*s.value, sizeof(%.*s.value)); %.*s.byteLen = sizeof(%.*s.value); } else { vex_virtual_upload(%.*s.device, %.*s.gpuBuf, %.*s.byteOffset, &%.*s.value, sizeof(%.*s.value)); } %.*s.dirtyOnGpu = false; }\n",
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
        return;
    }
    if (VexStr_equalsC((*cls).className, "Mail")) {
        VexStr ct = VexEmit_findLocalMangledType(ctx, varName);
        bool isMArr = ct.len >= 11u && memcmp(ct.data, "Mail_Array_", 11u) == 0;
        if (aop == VEX_TOK_ASSIGN) {
            fprintf(out, "{ typeof(%.*s.value) _mw = (", (i32) varName.len, varName.data);
            if (isMArr) {
                VexEmit_expr(ctx, rhs);
            } else {
                VexEmit_emitExprUnwrapped(ctx, rhs);
            }
            fprintf(out, "); if (%.*s.box == 0u) { %.*s.elemSize = sizeof(_mw); %.*s.box = vex_mail_alloc(%.*s.elemSize, &_mw); } else { vex_mail_publish(%.*s.box, &_mw, sizeof(_mw)); } }\n",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
            return;
        }
        fprintf(out, "{ typeof(%.*s.value) _mw = %.*s.value; if (%.*s.box != 0u) { vex_mail_read(%.*s.box, &_mw, sizeof(_mw)); } _mw ",
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data);
        VexEmit_op(out, aop);
        fputs(" (", out);
        VexEmit_emitExprUnwrapped(ctx, rhs);
        fprintf(out, "); if (%.*s.box == 0u) { %.*s.elemSize = sizeof(_mw); %.*s.box = vex_mail_alloc(%.*s.elemSize, &_mw); } else { vex_mail_publish(%.*s.box, &_mw, sizeof(_mw)); } }\n",
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
        return;
    }
    if (VexStr_equalsC((*cls).className, "Secure")) {
        VexStr ct = VexEmit_findLocalMangledType(ctx, varName);
        bool isSArr = ct.len >= 13u && memcmp(ct.data, "Secure_Array_", 13u) == 0;
        if (aop == VEX_TOK_ASSIGN) {
            fprintf(out, "{ typeof(%.*s.value) _sw = (", (i32) varName.len, varName.data);
            if (isSArr) {
                VexEmit_expr(ctx, rhs);
            } else {
                VexEmit_emitExprUnwrapped(ctx, rhs);
            }
            fprintf(out, "); if (%.*s.box == 0u) { %.*s.elemSize = sizeof(_sw); %.*s.box = vex_secure_alloc(%.*s.elemSize, &_sw); } else { vex_secure_write(%.*s.box, &_sw, sizeof(_sw)); } vex_secure_wipe_mem(&_sw, sizeof(_sw)); }\n",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
            return;
        }
        fprintf(out, "{ typeof(%.*s.value) _sw = {0}; if (%.*s.box != 0u) { vex_secure_read(%.*s.box, &_sw, sizeof(_sw)); } _sw ",
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data);
        VexEmit_op(out, aop);
        fputs(" (", out);
        VexEmit_emitExprUnwrapped(ctx, rhs);
        fprintf(out, "); if (%.*s.box == 0u) { %.*s.elemSize = sizeof(_sw); %.*s.box = vex_secure_alloc(%.*s.elemSize, &_sw); } else { vex_secure_write(%.*s.box, &_sw, sizeof(_sw)); } vex_secure_wipe_mem(&_sw, sizeof(_sw)); }\n",
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
        return;
    }
    if (VexStr_equalsC((*cls).className, "Transient")) {
        VexStr ct = VexEmit_findLocalMangledType(ctx, varName);
        bool isTArr = ct.len >= 16u && memcmp(ct.data, "Transient_Array_", 16u) == 0;
        if (aop == VEX_TOK_ASSIGN) {
            fprintf(out, "{ typeof(%.*s.value) _tw = (", (i32) varName.len, varName.data);
            if (isTArr) {
                VexEmit_expr(ctx, rhs);
            } else {
                VexEmit_emitExprUnwrapped(ctx, rhs);
            }
            fprintf(out, "); if (%.*s.box == 0u) { %.*s.elemSize = sizeof(_tw); %.*s.box = vex_transient_alloc(%.*s.elemSize, &_tw); } else { vex_transient_write(%.*s.box, &_tw, sizeof(_tw)); } vex_secure_wipe_mem(&_tw, sizeof(_tw)); }\n",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
            return;
        }
        fprintf(out, "{ typeof(%.*s.value) _tw = {0}; if (%.*s.box != 0u) { vex_transient_read(%.*s.box, &_tw, sizeof(_tw)); } _tw ",
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data);
        VexEmit_op(out, aop);
        fputs(" (", out);
        VexEmit_emitExprUnwrapped(ctx, rhs);
        fprintf(out, "); if (%.*s.box == 0u) { %.*s.elemSize = sizeof(_tw); %.*s.box = vex_transient_alloc(%.*s.elemSize, &_tw); } else { vex_transient_write(%.*s.box, &_tw, sizeof(_tw)); } vex_secure_wipe_mem(&_tw, sizeof(_tw)); }\n",
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
        return;
    }
    VexStr pf = (*cls).fields[0].name;
    fprintf(out, "%.*s.%.*s ",
            (i32) varName.len, varName.data,
            (i32) pf.len, pf.data);
    VexEmit_op(out, aop);
    fputc(' ', out);
    VexEmit_emitExprUnwrapped(ctx, rhs);
    fputs(";\n", out);
}

bool VexEmit_isAnyExpr(readonly VexEmitCtx *ctx, readonly VexExpr *arg)
{
    bool isSl = false;
    VexStr ty = VexEmit_inferExprType(ctx, arg, &isSl);
    return !isSl && VexStr_equalsC(ty, "any");
}

fn VexEmit_emitAsAny(VexEmitCtx *ctx, readonly VexExpr *arg)
{
    FILE *out = (*ctx).out;
    bool argSlice = false;
    VexStr argTy = VexEmit_inferExprType(ctx, arg, &argSlice);
    if (!argSlice && VexStr_equalsC(argTy, "any")) {
        VexEmit_expr(ctx, arg);
        return;
    }
    VexStr hty;
    if (VexEmit_exprIsClassHandle(ctx, arg, &hty)) {
        if ((*arg).kind == VEX_EXPR_IDENT) {
            fprintf(out, "vex_any_box(&%.*s_CLASS, %.*s.id, %.*s.ptr)",
                    (i32) hty.len, hty.data,
                    (i32) (*arg).as.lit.len, (*arg).as.lit.data,
                    (i32) (*arg).as.lit.len, (*arg).as.lit.data);
        } else if ((*arg).kind == VEX_EXPR_SELF) {
            fprintf(out, "vex_any_box(&%.*s_CLASS, self.id, self.ptr)",
                    (i32) hty.len, hty.data);
        } else {
            fprintf(out, "({ %.*s _vex_h = (", (i32) hty.len, hty.data);
            VexEmit_expr(ctx, arg);
            fprintf(out, "); vex_any_box(&%.*s_CLASS, _vex_h.id, _vex_h.ptr); })",
                    (i32) hty.len, hty.data);
        }
        return;
    }
    VexStr sly;
    if (VexEmit_exprIsSlice(ctx, arg, &sly) || VexEmit_exprIsString(ctx, arg)) {
        fputs("vex_any_naked((void*) (", out);
        VexEmit_emitExprUnwrapped(ctx, arg);
        fputs(").ptr)", out);
        return;
    }
    if (!argSlice && (VexStr_equalsC(argTy, "f32") || VexStr_equalsC(argTy, "f64"))) {
        fputs("({ union { f64 f; uintptr_t u; } _u = { 0 }; _u.f = (f64)(", out);
        VexEmit_emitExprUnwrapped(ctx, arg);
        fputs("); vex_any_naked((void*) _u.u); })", out);
        return;
    }
    fputs("vex_any_naked((void*)(uintptr_t)(", out);
    VexEmit_emitExprUnwrapped(ctx, arg);
    fputs("))", out);
}

fn VexEmit_emitViewLit(VexEmitCtx *ctx, readonly VexExpr *e, VexStr elemTy)
{
    FILE *out = (*ctx).out;
    VexStr ty = elemTy.len > 0u ? elemTy : VexStr_fromC("any");
    if ((*e).as.viewLit.itemCount == 0u) {
        fputs("((", out);
        VexEmit_typeSpec(ctx, out, ty, true);
        fputs("){ nullptr, 0u })", out);
        return;
    }
    bool isAny = VexStr_equalsC(ty, "any");
    fputs("((", out);
    VexEmit_typeSpec(ctx, out, ty, true);
    fputs("){ (", out);
    VexEmit_typeCtx(ctx, out, ty);
    fputs("[]){ ", out);
    for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
        if (i > 0u) {
            fputs(", ", out);
        }
        if (isAny) {
            VexEmit_emitAsAny(ctx, (*e).as.viewLit.items[i]);
        } else if (!VexEmit_emitSubclassUpcastIfNeeded(ctx, (*e).as.viewLit.items[i], ty, false)) {
            VexEmit_emitExprUnwrapped(ctx, (*e).as.viewLit.items[i]);
        }
    }
    fprintf(out, " }, %zuu })", (*e).as.viewLit.itemCount);
}

bool VexEmit_isCoexistType(VexStr ty)
{
    return VexStr_equalsC(ty, "coexist") || VexStr_equalsC(ty, "Coexist");
}

u64 VexEmit_typeId64(VexStr name)
{
    u64 h = 14695981039346656037ULL;
    for (bytes i = 0u; i < name.len; i++) {
        h = h ^ (u64) (u8) name.data[i];
        h = h * 1099511628211ULL;
    }
    return h | 0x8000000000000000ULL;
}

fn VexEmit_setLastLocalGenericArgs(VexEmitCtx *ctx, const VexStr *args, bytes count)
{
    if (!ctx || (*ctx).localCount == 0u) {
        return;
    }
    (*ctx).locals[(*ctx).localCount - 1u].genericArgs = args;
    (*ctx).locals[(*ctx).localCount - 1u].genericArgCount = count;
}

static VexStr VexEmit_canonicalArmName(VexStr ty)
{
    if (VexStr_equalsC(ty, "int")) { return VexStr_fromC("i32"); }
    if (VexStr_equalsC(ty, "float")) { return VexStr_fromC("f32"); }
    if (VexStr_equalsC(ty, "double")) { return VexStr_fromC("f64"); }
    if (VexStr_equalsC(ty, "str")) { return VexStr_fromC("string"); }
    if (VexStr_equalsC(ty, "char")) { return VexStr_fromC("utf8"); }
    return ty;
}

fn VexEmit_emitTypeDescriptorRef(readonly VexEmitCtx *ctx, FILE *out, VexStr rawTy)
{
    VexStr ty = ctx ? VexEmit_substType(ctx, rawTy) : rawTy;
    if (ty.len >= 2u && ty.data[ty.len - 2u] == '[' && ty.data[ty.len - 1u] == ']') {
        ty.len = ty.len - 2u;
    }
    ty = VexEmit_canonicalArmName(ty);
    if (VexStr_equalsC(ty, "i8") || VexStr_equalsC(ty, "i16") || VexStr_equalsC(ty, "i32") ||
        VexStr_equalsC(ty, "i64") || VexStr_equalsC(ty, "i128") ||
        VexStr_equalsC(ty, "u8") || VexStr_equalsC(ty, "u16") || VexStr_equalsC(ty, "u32") ||
        VexStr_equalsC(ty, "u64") || VexStr_equalsC(ty, "u128") ||
        VexStr_equalsC(ty, "bytes") || VexStr_equalsC(ty, "f16") || VexStr_equalsC(ty, "b16") ||
        VexStr_equalsC(ty, "f32") || VexStr_equalsC(ty, "f64") || VexStr_equalsC(ty, "bool") ||
        VexStr_equalsC(ty, "utf8") || VexStr_equalsC(ty, "string") || VexStr_equalsC(ty, "any") ||
        VexStr_equalsC(ty, "fn") || VexStr_equalsC(ty, "void") || VexStr_equalsC(ty, "rgba8") ||
        VexStr_equalsC(ty, "color") || VexStr_equalsC(ty, "bit1") || VexStr_equalsC(ty, "bit2") ||
        VexStr_equalsC(ty, "bit4") || VexStr_equalsC(ty, "fix64") || VexStr_equalsC(ty, "fix128") ||
        VexStr_equalsC(ty, "bit8") || VexStr_equalsC(ty, "bit16") ||
        VexStr_equalsC(ty, "bit32") || VexStr_equalsC(ty, "bit64") ||
        VexStr_equalsC(ty, "Class") || VexStr_equalsC(ty, "Type") || VexStr_equalsC(ty, "Field") || VexStr_equalsC(ty, "Range")) {
        fprintf(out, "(&VEX_TYPE_%.*s)", (i32) ty.len, ty.data);
        return;
    }
    if (ty.len == 0u) {
        fputs("(&VEX_TYPE_void)", out);
        return;
    }
    fprintf(out, "(&%.*s_TYPE)", (i32) ty.len, ty.data);
}

bool VexEmit_resolveExprGenericArgs(readonly VexEmitCtx *ctx, readonly VexExpr *e,
                                    const VexStr **outArgs, bytes *outCount, VexStr *outMangled)
{
    if (!ctx || !e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*e).as.lit);
        if (loc && (*loc).genericArgCount > 0u) {
            if (outArgs) { *outArgs = (*loc).genericArgs; }
            if (outCount) { *outCount = (*loc).genericArgCount; }
            if (outMangled) { *outMangled = (*loc).mangledType; }
            return true;
        }
        if ((*ctx).cur) {
            for (bytes mi = 0u; mi < (*(*ctx).cur).modVarCount; mi++) {
                if (VexStr_equals((*(*ctx).cur).modVars[mi].name, (*e).as.lit) &&
                    (*(*ctx).cur).modVars[mi].genericArgCount > 0u) {
                    if (outArgs) { *outArgs = (*(*ctx).cur).modVars[mi].genericArgs; }
                    if (outCount) { *outCount = (*(*ctx).cur).modVars[mi].genericArgCount; }
                    if (outMangled) {
                        VexStr base = (*(*ctx).cur).modVars[mi].typeName;
                        readonly VexFile *bc = VexEmit_findClass(ctx, base);
                        if (bc) { base = (*bc).className; }
                        *outMangled = VexEmit_mangleGeneric((*ctx).arena, base,
                                                            (*(*ctx).cur).modVars[mi].genericArgs,
                                                            (*(*ctx).cur).modVars[mi].genericArgCount);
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
            (*e).as.call.genericArgCount == 1u) {
            if (outArgs) { *outArgs = (*e).as.call.genericArgs; }
            if (outCount) { *outCount = (*e).as.call.genericArgCount; }
            if (outMangled) {
                VexStr subArg = VexEmit_substType(ctx, (*e).as.call.genericArgs[0]);
                *outMangled = VexEmit_mangleGeneric((*ctx).arena, VexStr_fromC("Maybe"), &subArg, 1u);
            }
            return true;
        }
        readonly VexMethod *m = nullptr;
        if ((*cal).kind == VEX_EXPR_IDENT && (*ctx).cur) {
            m = VexEmit_findMethod((*ctx).cur, (*cal).as.lit);
            if (!m) {
                m = vex_overseer_find_impl_method((*ctx).overseer, (*ctx).cur, (*cal).as.lit, nullptr);
            }
        } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                   (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
            readonly VexFile *cls = VexEmit_findClass(ctx, (*(*cal).as.member.object).as.lit);
            if (cls) {
                m = VexEmit_findMethod(cls, (*cal).as.member.field);
                if (!m) {
                    m = vex_overseer_find_impl_method((*ctx).overseer, cls, (*cal).as.member.field, nullptr);
                }
            }
        }
        if (m && (*m).returnGenericArgCount > 0u) {
            if (outArgs) { *outArgs = (*m).returnGenericArgs; }
            if (outCount) { *outCount = (*m).returnGenericArgCount; }
            if (outMangled) {
                VexStr base = VexEmit_substType(ctx, (*m).returnType);
                readonly VexFile *bc = VexEmit_findClass(ctx, base);
                if (bc) { base = (*bc).className; }
                *outMangled = VexEmit_mangleGeneric((*ctx).arena, base,
                                                    (*m).returnGenericArgs,
                                                    (*m).returnGenericArgCount);
            }
            return true;
        }
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        VexStr mang;
        readonly VexField *fld = VexEmit_resolveMemberField(ctx, e, &mang);
        if (fld && (*fld).genericArgCount > 0u) {
            if (outArgs) { *outArgs = (*fld).genericArgs; }
            if (outCount) { *outCount = (*fld).genericArgCount; }
            if (outMangled) { *outMangled = mang; }
            return true;
        }
    }
    return false;
}

bool VexEmit_resolveCoexistArmIndex(readonly VexEmitCtx *ctx, const VexStr *arms, bytes armCount,
                                    VexStr valTy, bool valIsSlice, bytes *outIdx)
{
    VexStr canonVal = VexEmit_canonicalArmName(ctx ? VexEmit_substType(ctx, valTy) : valTy);
    for (bytes i = 0u; i < armCount; i++) {
        VexStr arm = ctx ? VexEmit_substType(ctx, arms[i]) : arms[i];
        bool armIsSlice = arm.len >= 2u && arm.data[arm.len - 2u] == '[' && arm.data[arm.len - 1u] == ']';
        if (armIsSlice != valIsSlice) {
            continue;
        }
        if (armIsSlice) {
            arm.len = arm.len - 2u;
        }
        VexStr canonArm = VexEmit_canonicalArmName(arm);
        if (VexStr_equals(canonArm, canonVal)) {
            if (outIdx) {
                *outIdx = i;
            }
            return true;
        }
    }
    if (!valIsSlice && (VexStr_equalsC(canonVal, "i32") || VexStr_equalsC(canonVal, "u32") ||
                        VexStr_equalsC(canonVal, "i64") || VexStr_equalsC(canonVal, "u64"))) {
        for (bytes i = 0u; i < armCount; i++) {
            VexStr arm = VexEmit_canonicalArmName(ctx ? VexEmit_substType(ctx, arms[i]) : arms[i]);
            if (vex_prim_is_int(arm)) {
                if (outIdx) {
                    *outIdx = i;
                }
                return true;
            }
        }
    }
    if (!valIsSlice && (VexStr_equalsC(canonVal, "f32") || VexStr_equalsC(canonVal, "f64"))) {
        for (bytes i = 0u; i < armCount; i++) {
            VexStr arm = VexEmit_canonicalArmName(ctx ? VexEmit_substType(ctx, arms[i]) : arms[i]);
            if (vex_prim_is_float(arm)) {
                if (outIdx) {
                    *outIdx = i;
                }
                return true;
            }
        }
    }
    return false;
}


