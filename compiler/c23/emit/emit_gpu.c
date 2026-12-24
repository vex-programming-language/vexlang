#include "emit/emit_gpu.h"
#include "diag/diag.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>









static void VexGpuBuf_appendN(VexGpuBuf *b, readonly char *s, bytes n)
{
    if (!b || !s || n == 0u) {
        return;
    }
    if ((*b).len + n + 1u > (*b).cap) {
        bytes next = (*b).cap > 0u ? (*b).cap * 2u : 4096u;
        while (next < (*b).len + n + 1u) {
            next = next * 2u;
        }
        char *p = (char *) realloc((*b).data, next);
        if (!p) {
            return;
        }
        (*b).data = p;
        (*b).cap = next;
    }
    memcpy((*b).data + (*b).len, s, n);
    (*b).len = (*b).len + n;
    (*b).data[(*b).len] = '\0';
}

static void VexGpuBuf_puts(VexGpuBuf *b, string s)
{
    if (!s) {
        return;
    }
    VexGpuBuf_appendN(b, s, strlen(s));
}

static void VexGpuBuf_putStr(VexGpuBuf *b, VexStr s)
{
    if (s.len == 0u || !s.data) {
        return;
    }
    VexGpuBuf_appendN(b, s.data, s.len);
}

static void VexGpuBuf_putc(VexGpuBuf *b, char c)
{
    VexGpuBuf_appendN(b, &c, 1u);
}

static void VexGpuBuf_indent(VexGpuBuf *b, u32 level)
{
    for (u32 i = 0u; i < level; i++) {
        VexGpuBuf_puts(b, "    ");
    }
}

static void VexGpu_mkdirIfNeeded(string path)
{
    struct stat st;
    if (stat(path, &st) == 0) {
        return;
    }
    (void) mkdir(path, 0755);
}

static bool VexGpu_listContains(readonly VexGpuKernelList *list,
                                readonly VexFile *cls,
                                readonly VexMethod *meth,
                                VexGpuStage stage)
{
    for (bytes i = 0u; i < (*list).count; i++) {
        if ((*list).items[i].cls == cls && (*list).items[i].meth == meth &&
            (*list).items[i].stage == stage) {
            return true;
        }
    }
    return false;
}

static void VexGpu_listPush(VexCompilerArena *arena,
                            VexGpuKernelList *list,
                            readonly VexFile *cls,
                            readonly VexMethod *meth,
                            VexGpuStage stage)
{
    if (VexGpu_listContains(list, cls, meth, stage)) {
        return;
    }
    if ((*list).count == (*list).cap) {
        bytes next = (*list).cap > 0u ? (*list).cap * 2u : 16u;
        (*list).items = (VexGpuKernelRef *) VexCompilerArena_grow(
            arena, (*list).items, (*list).cap * sizeof(VexGpuKernelRef),
            next * sizeof(VexGpuKernelRef));
        (*list).cap = next;
    }
    (*list).items[(*list).count].cls = cls;
    (*list).items[(*list).count].meth = meth;
    (*list).items[(*list).count].stage = stage;
    (*list).count = (*list).count + 1u;
}

static void VexGpu_modVarPush(VexCompilerArena *arena,
                              VexGpuModVarList *list,
                              readonly VexFile *cls,
                              readonly VexModuleVar *mv)
{
    for (bytes i = 0u; i < (*list).count; i++) {
        if ((*list).items[i].cls == cls && (*list).items[i].mv == mv) {
            return;
        }
    }
    if ((*list).count == (*list).cap) {
        bytes next = (*list).cap > 0u ? (*list).cap * 2u : 16u;
        (*list).items = (VexGpuModVarRef *) VexCompilerArena_grow(
            arena, (*list).items, (*list).cap * sizeof(VexGpuModVarRef),
            next * sizeof(VexGpuModVarRef));
        (*list).cap = next;
    }
    (*list).items[(*list).count].cls = cls;
    (*list).items[(*list).count].mv = mv;
    (*list).count = (*list).count + 1u;
}

static void VexGpu_collectScalarType(readonly VexOverseer *ov,
                                     VexCompilerArena *arena,
                                     VexStr typeName,
                                     VexGpuStructList *structs,
                                     u32 depth)
{
    if (!ov || !structs || typeName.len == 0u || depth > 32u) {
        return;
    }
    readonly VexFile *cls = vex_overseer_find_class(ov, typeName);
    if (!cls || !(*cls).isScalar) {
        return;
    }
    for (bytes i = 0u; i < (*structs).count; i++) {
        if ((*structs).items[i] == cls) {
            return;
        }
    }
    for (bytes f = 0u; f < (*cls).fieldCount; f++) {
        VexGpu_collectScalarType(ov, arena, (*cls).fields[f].typeName, structs, depth + 1u);
    }
    if ((*structs).count == (*structs).cap) {
        bytes next = (*structs).cap > 0u ? (*structs).cap * 2u : 16u;
        (*structs).items = (readonly VexFile **) VexCompilerArena_grow(
            arena, (*structs).items, (*structs).cap * sizeof(readonly VexFile *),
            next * sizeof(readonly VexFile *));
        (*structs).cap = next;
    }
    (*structs).items[(*structs).count] = cls;
    (*structs).count = (*structs).count + 1u;
}

static readonly VexMethod *VexGpu_findMethod(readonly VexFile *cls, VexStr name)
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

static bool VexGpu_classHasExtern(readonly VexFile *cls, VexStr name)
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
    return false;
}

static readonly VexModuleVar *VexGpu_findModVar(readonly VexFile *cls, VexStr name)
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

struct VexGpuEntryScanCtx {
    readonly VexOverseer *ov;
    VexCompilerArena     *arena;
    readonly VexFile     *curCls;
    VexGpuKernelList     *entries;
};

static bool VexGpu_onEntryExpr(readonly VexExpr *e, any ud)
{
    struct VexGpuEntryScanCtx *ctx = (struct VexGpuEntryScanCtx *) ud;
    if ((*e).kind == VEX_EXPR_CALL) {
        readonly VexExpr *cal = (*e).as.call.callee;
        readonly VexExpr *fnArg = nullptr;
        VexGpuStage stage = VEX_GPU_STAGE_COMPUTE;
        if (cal && (*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
            (*(*cal).as.member.object).kind == VEX_EXPR_IDENT &&
            VexStr_equalsC((*cal).as.member.field, "fromDiscrete")) {
            VexStr clsLit = (*(*cal).as.member.object).as.lit;
            if (VexStr_equalsC(clsLit, "GraphicsCompute") && (*e).as.call.argCount == 2u) {
                fnArg = (*e).as.call.args[1];
                stage = VEX_GPU_STAGE_COMPUTE;
            }
        } else if (cal && (*cal).kind == VEX_EXPR_IDENT) {
            VexStr clsLit = (*cal).as.lit;
            if (VexStr_equalsC(clsLit, "VertexCompute") && (*e).as.call.argCount == 1u) {
                fnArg = (*e).as.call.args[0];
                stage = VEX_GPU_STAGE_VERTEX;
            } else if (VexStr_equalsC(clsLit, "FragmentFunction") &&
                       ((*e).as.call.argCount >= 2u && (*e).as.call.argCount <= 4u)) {
                fnArg = (*e).as.call.args[1];
                stage = VEX_GPU_STAGE_FRAGMENT;
            }
        }
        if (fnArg && (*fnArg).kind == VEX_EXPR_FN_REF) {
            VexStr owner = (*fnArg).as.fnRef.owner;
            VexStr target = (*fnArg).as.fnRef.target;
            readonly VexFile *refCls = owner.len > 0u ? vex_overseer_find_class((*ctx).ov, owner) : (*ctx).curCls;
            readonly VexMethod *refMeth = VexGpu_findMethod(refCls, target);
            if (refCls && refMeth && ((*refCls).isDiscrete || (*refMeth).isDiscrete)) {
                VexGpu_listPush((*ctx).arena, (*ctx).entries, refCls, refMeth, stage);
            }
        }
    }
    return true;
}

static void VexGpu_scanStmtsForEntries(readonly VexOverseer *ov,
                                       VexCompilerArena *arena,
                                       readonly VexFile *curCls,
                                       VexStmt *readonly *stmts,
                                       bytes count,
                                       VexGpuKernelList *entries)
{
    struct VexGpuEntryScanCtx ctx = { ov, arena, curCls, entries };
    vex_ast_walk_stmts(stmts, count, VexGpu_onEntryExpr, nullptr, &ctx);
}

static void VexGpu_collectDepsFromMethod(readonly VexOverseer *ov,
                                         VexCompilerArena *arena,
                                         readonly VexFile *cls,
                                         readonly VexMethod *meth,
                                         VexGpuKernelList *visited,
                                         VexGpuKernelList *helpers,
                                         VexGpuModVarList *modVars,
                                         VexGpuStructList *structs);

struct VexGpuDepScanCtx {
    readonly VexOverseer *ov;
    VexCompilerArena     *arena;
    readonly VexFile     *curCls;
    VexGpuKernelList     *visited;
    VexGpuKernelList     *helpers;
    VexGpuModVarList     *modVars;
    VexGpuStructList     *structs;
};

static string VexGpu_mapMathIntrinsic(VexGpuTarget target, VexStr fnName);

static bool VexGpu_onDepExpr(readonly VexExpr *e, any ud)
{
    struct VexGpuDepScanCtx *ctx = (struct VexGpuDepScanCtx *) ud;
    switch ((*e).kind) {
        case VEX_EXPR_IDENT: {
            readonly VexModuleVar *mv = VexGpu_findModVar((*ctx).curCls, (*e).as.lit);
            if (mv && (*mv).isFinal && (*mv).init) {
                VexGpu_modVarPush((*ctx).arena, (*ctx).modVars, (*ctx).curCls, mv);
                VexGpu_collectScalarType((*ctx).ov, (*ctx).arena, (*mv).typeName, (*ctx).structs, 0u);
            }
            break;
        }
        case VEX_EXPR_MEMBER: {
            readonly VexExpr *obj = (*e).as.member.object;
            if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                readonly VexFile *tcls = vex_overseer_find_class((*ctx).ov, (*obj).as.lit);
                if (tcls) {
                    readonly VexModuleVar *mv = VexGpu_findModVar(tcls, (*e).as.member.field);
                    if (mv && (*mv).isFinal && (*mv).init) {
                        VexGpu_modVarPush((*ctx).arena, (*ctx).modVars, tcls, mv);
                        VexGpu_collectScalarType((*ctx).ov, (*ctx).arena, (*mv).typeName, (*ctx).structs, 0u);
                    }
                }
            }
            break;
        }
        case VEX_EXPR_CALL: {
            readonly VexExpr *cal = (*e).as.call.callee;
            readonly VexFile *targetCls = nullptr;
            VexStr mname;
            memset(&mname, 0, sizeof(VexStr));
            if (cal && (*cal).kind == VEX_EXPR_IDENT) {
                readonly VexFile *scCls = vex_overseer_find_class((*ctx).ov, (*cal).as.lit);
                if (scCls && (*scCls).isScalar) {
                    VexGpu_collectScalarType((*ctx).ov, (*ctx).arena, (*cal).as.lit, (*ctx).structs, 0u);
                } else if (!VexGpu_classHasExtern((*ctx).curCls, (*cal).as.lit)) {
                    targetCls = (*ctx).curCls;
                    mname = (*cal).as.lit;
                }
            } else if (cal && (*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                       (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
                VexStr objName = (*(*cal).as.member.object).as.lit;
                VexStr fnName = (*cal).as.member.field;
                bool isMathBuiltin = VexStr_equalsC(objName, "Math") &&
                                     ((VexStr_equalsC(fnName, "roundi") && (*e).as.call.argCount == 1u) ||
                                      VexGpu_mapMathIntrinsic(VEX_GPU_GLSL, fnName) != nullptr);
                if (!VexStr_equalsC(objName, "F32") && !VexStr_equalsC(objName, "F64") && !isMathBuiltin) {
                    targetCls = vex_overseer_find_class((*ctx).ov, objName);
                    mname = fnName;
                }
            }
            if (targetCls && mname.len > 0u) {
                for (bytes mi = 0u; mi < (*targetCls).methodCount; mi++) {
                    readonly VexMethod *tm = &(*targetCls).methods[mi];
                    if (!(*tm).isConstruct && !(*tm).isDeconstruct && !(*tm).isIntrinsic &&
                        (*tm).paramCount == (*e).as.call.argCount &&
                        VexStr_equals((*tm).name, mname)) {
                        VexGpu_collectDepsFromMethod((*ctx).ov, (*ctx).arena, targetCls, tm,
                                                     (*ctx).visited, (*ctx).helpers, (*ctx).modVars, (*ctx).structs);
                    }
                }
            }
            break;
        }
        case VEX_EXPR_CAST:
            VexGpu_collectScalarType((*ctx).ov, (*ctx).arena, (*e).as.cast.typeName, (*ctx).structs, 0u);
            break;
        default:
            break;
    }
    return true;
}

static bool VexGpu_onDepStmt(readonly VexStmt *s, any ud)
{
    struct VexGpuDepScanCtx *ctx = (struct VexGpuDepScanCtx *) ud;
    if ((*s).kind == VEX_STMT_VAR_DECL) {
        VexGpu_collectScalarType((*ctx).ov, (*ctx).arena, (*s).as.varDecl.typeName, (*ctx).structs, 0u);
    } else if ((*s).kind == VEX_STMT_FOR_C) {
        for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
            VexGpu_collectScalarType((*ctx).ov, (*ctx).arena, (*s).as.forC.inits[k].typeName, (*ctx).structs, 0u);
        }
    } else if ((*s).kind == VEX_STMT_FOR_IN) {
        VexGpu_collectScalarType((*ctx).ov, (*ctx).arena, (*s).as.forIn.typeName, (*ctx).structs, 0u);
    }
    return true;
}

static void VexGpu_collectDepsFromStmts(readonly VexOverseer *ov,
                                        VexCompilerArena *arena,
                                        readonly VexFile *curCls,
                                        VexStmt *readonly *stmts,
                                        bytes count,
                                        VexGpuKernelList *visited,
                                        VexGpuKernelList *helpers,
                                        VexGpuModVarList *modVars,
                                        VexGpuStructList *structs)
{
    struct VexGpuDepScanCtx ctx = { ov, arena, curCls, visited, helpers, modVars, structs };
    vex_ast_walk_stmts(stmts, count, VexGpu_onDepExpr, VexGpu_onDepStmt, &ctx);
}

static void VexGpu_collectDepsFromMethod(readonly VexOverseer *ov,
                                         VexCompilerArena *arena,
                                         readonly VexFile *cls,
                                         readonly VexMethod *meth,
                                         VexGpuKernelList *visited,
                                         VexGpuKernelList *helpers,
                                         VexGpuModVarList *modVars,
                                         VexGpuStructList *structs)
{
    if (!cls || !meth || VexGpu_listContains(visited, cls, meth, VEX_GPU_STAGE_COMPUTE)) {
        return;
    }
    VexGpu_listPush(arena, visited, cls, meth, VEX_GPU_STAGE_COMPUTE);
    VexGpu_collectScalarType(ov, arena, (*meth).returnType, structs, 0u);
    for (bytes p = 0u; p < (*meth).paramCount; p++) {
        VexGpu_collectScalarType(ov, arena, (*meth).params[p].typeName, structs, 0u);
    }
    VexGpu_collectDepsFromStmts(ov, arena, cls, (*meth).body, (*meth).bodyCount, visited, helpers, modVars, structs);
    VexGpu_listPush(arena, helpers, cls, meth, VEX_GPU_STAGE_COMPUTE);
}

static string VexGpu_mapType(VexGpuTarget target, VexStr t)
{
    if (VexStr_equalsC(t, "fn") || VexStr_equalsC(t, "void") || t.len == 0u) {
        return "void";
    }
    readonly VexPrimMeta *m = vex_prim_find(t);
    if (m) {
        string mapped = target == VEX_GPU_METAL ? (*m).msl : (*m).glsl;
        if (mapped) {
            return mapped;
        }
    }
    char mKind = 0;
    u32 mDim = 0u;
    VexStr mElem;
    mElem.data = nullptr;
    mElem.len = 0u;
    if (vex_prim_decode_math_type(t, VexStr_fromC("f32"), &mKind, &mDim, &mElem) && mElem.len > 0u) {
        if (mKind == 'v') {
            if (VexStr_equalsC(mElem, "f32")) {
                if (target == VEX_GPU_METAL) {
                    return mDim == 2u ? "float2" : (mDim == 3u ? "float3" : "float4");
                }
                return mDim == 2u ? "vec2" : (mDim == 3u ? "vec3" : "vec4");
            }
            if (VexStr_equalsC(mElem, "i32")) {
                if (target == VEX_GPU_METAL) {
                    return mDim == 2u ? "int2" : (mDim == 3u ? "int3" : "int4");
                }
                return mDim == 2u ? "ivec2" : (mDim == 3u ? "ivec3" : "ivec4");
            }
            if (VexStr_equalsC(mElem, "u32")) {
                if (target == VEX_GPU_METAL) {
                    return mDim == 2u ? "uint2" : (mDim == 3u ? "uint3" : "uint4");
                }
                return mDim == 2u ? "uvec2" : (mDim == 3u ? "uvec3" : "uvec4");
            }
            if (VexStr_equalsC(mElem, "f16") && target == VEX_GPU_METAL) {
                return mDim == 2u ? "half2" : (mDim == 3u ? "half3" : "half4");
            }
            if (VexStr_equalsC(mElem, "f64") && target != VEX_GPU_METAL) {
                return mDim == 2u ? "dvec2" : (mDim == 3u ? "dvec3" : "dvec4");
            }
        } else if (mKind == 'm') {
            if (VexStr_equalsC(mElem, "f32")) {
                if (target == VEX_GPU_METAL) {
                    return mDim == 2u ? "float2x2" : (mDim == 3u ? "float3x3" : "float4x4");
                }
                return mDim == 2u ? "mat2" : (mDim == 3u ? "mat3" : "mat4");
            }
            if (VexStr_equalsC(mElem, "f64") && target != VEX_GPU_METAL) {
                return mDim == 2u ? "dmat2" : (mDim == 3u ? "dmat3" : "dmat4");
            }
        }
    }
    return "float";
}

static void VexGpu_emitType(readonly VexOverseer *ov, VexGpuTarget target, VexGpuBuf *out, VexStr t)
{
    if (ov && t.len > 0u) {
        readonly VexFile *cls = vex_overseer_find_class(ov, t);
        if (cls && (*cls).isScalar) {
            VexGpuBuf_putStr(out, (*cls).className);
            return;
        }
    }
    VexGpuBuf_puts(out, VexGpu_mapType(target, t));
}

struct VexGpuMathEntry {
    string a;
    string b;
    string c;
    string msl;
    string glsl;
};

static string VexGpu_lookupMath(VexGpuTarget target, VexStr fnName,
                                readonly struct VexGpuMathEntry *table, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        if (VexStr_equalsC(fnName, table[i].a) ||
            (table[i].b && VexStr_equalsC(fnName, table[i].b)) ||
            (table[i].c && VexStr_equalsC(fnName, table[i].c))) {
            return target == VEX_GPU_METAL ? table[i].msl : table[i].glsl;
        }
    }
    return nullptr;
}

static string VexGpu_mapExternMath(VexGpuTarget target, VexStr fnName)
{
    static readonly struct VexGpuMathEntry table[] = {
        { "sinf",       "sin",       nullptr,     "sin",       "sin"       },
        { "cosf",       "cos",       nullptr,     "cos",       "cos"       },
        { "tanf",       "tan",       nullptr,     "tan",       "tan"       },
        { "tanhf",      "tanh",      nullptr,     "tanh",      "tanh"      },
        { "asinf",      "asin",      nullptr,     "asin",      "asin"      },
        { "acosf",      "acos",      nullptr,     "acos",      "acos"      },
        { "atanf",      "atan",      nullptr,     "atan",      "atan"      },
        { "atan2f",     "atan2",     nullptr,     "atan2",     "atan"      },
        { "sqrtf",      "sqrt",      nullptr,     "sqrt",      "sqrt"      },
        { "powf",       "pow",       nullptr,     "pow",       "pow"       },
        { "expf",       "exp",       nullptr,     "exp",       "exp"       },
        { "logf",       "log",       nullptr,     "log",       "log"       },
        { "fabsf",      "fabs",      nullptr,     "fabs",      "abs"       },
        { "floorf",     "floor",     nullptr,     "floor",     "floor"     },
        { "ceilf",      "ceil",      nullptr,     "ceil",      "ceil"      },
        { "roundf",     "round",     nullptr,     "round",     "round"     },
        { "truncf",     "trunc",     nullptr,     "trunc",     "trunc"     },
        { "rintf",      "rint",      nullptr,     "rint",      "roundEven" },
        { "nearbyintf", "nearbyint", nullptr,     "rint",      "roundEven" }
    };
    return VexGpu_lookupMath(target, fnName, table, sizeof(table) / sizeof(table[0]));
}

static string VexGpu_mapMathIntrinsic(VexGpuTarget target, VexStr fnName)
{
    static readonly struct VexGpuMathEntry table[] = {
        { "sin",        nullptr, nullptr, "sin",        "sin"         },
        { "cos",        nullptr, nullptr, "cos",        "cos"         },
        { "tan",        nullptr, nullptr, "tan",        "tan"         },
        { "tanh",       nullptr, nullptr, "tanh",       "tanh"        },
        { "asin",       nullptr, nullptr, "asin",       "asin"        },
        { "acos",       nullptr, nullptr, "acos",       "acos"        },
        { "atan",       nullptr, nullptr, "atan",       "atan"        },
        { "atan2",      nullptr, nullptr, "atan2",      "atan"        },
        { "sqrt",       nullptr, nullptr, "sqrt",       "sqrt"        },
        { "invSqrt",    nullptr, nullptr, "rsqrt",      "inversesqrt" },
        { "pow",        nullptr, nullptr, "pow",        "pow"         },
        { "exp",        nullptr, nullptr, "exp",        "exp"         },
        { "log",        nullptr, nullptr, "log",        "log"         },
        { "abs",        nullptr, nullptr, "fabs",       "abs"         },
        { "floor",      nullptr, nullptr, "floor",      "floor"       },
        { "ceil",       nullptr, nullptr, "ceil",       "ceil"        },
        { "round",      nullptr, nullptr, "round",      "round"       },
        { "trunc",      nullptr, nullptr, "trunc",      "trunc"       },
        { "min",        nullptr, nullptr, "min",        "min"         },
        { "max",        nullptr, nullptr, "max",        "max"         },
        { "clamp",      nullptr, nullptr, "clamp",      "clamp"       },
        { "lerp",       nullptr, nullptr, "mix",        "mix"         },
        { "sign",       nullptr, nullptr, "sign",       "sign"        },
        { "smoothstep", nullptr, nullptr, "smoothstep", "smoothstep"  }
    };
    return VexGpu_lookupMath(target, fnName, table, sizeof(table) / sizeof(table[0]));
}

static bool VexGpu_isVec3Type(VexStr t)
{
    char k = 0;
    u32 d = 0u;
    VexStr elem;
    elem.data = nullptr;
    elem.len = 0u;
    return vex_prim_decode_math_type(t, VexStr_fromParts(nullptr, 0u), &k, &d, &elem) && k == 'v' && d == 3u;
}

static bool VexGpu_isVec4Type(VexStr t)
{
    char k = 0;
    u32 d = 0u;
    VexStr elem;
    elem.data = nullptr;
    elem.len = 0u;
    return vex_prim_decode_math_type(t, VexStr_fromParts(nullptr, 0u), &k, &d, &elem) && k == 'v' && d == 4u;
}

static bool VexGpu_isFlatFieldType(readonly VexOverseer *ov, VexStr t)
{
    if (VexStr_equalsC(t, "i8") || VexStr_equalsC(t, "i16") || VexStr_equalsC(t, "i32") || VexStr_equalsC(t, "i64") ||
        VexStr_equalsC(t, "u8") || VexStr_equalsC(t, "u16") || VexStr_equalsC(t, "u32") || VexStr_equalsC(t, "u64") ||
        VexStr_equalsC(t, "bytes") || VexStr_equalsC(t, "bool") || VexStr_equalsC(t, "enum")) {
        return true;
    }
    if (ov && vex_overseer_find_enum(ov, t) != nullptr) {
        return true;
    }
    return false;
}

static bool VexGpu_isBuiltinStageParam(VexGpuStage stage, readonly VexParam *p)
{
    if (stage == VEX_GPU_STAGE_COMPUTE) {
        return VexStr_equalsC((*p).name, "gid");
    }
    if (stage == VEX_GPU_STAGE_VERTEX) {
        return VexStr_equalsC((*p).name, "vid") || VexStr_equalsC((*p).name, "iid") || VexStr_equalsC((*p).name, "gid");
    }
    return VexStr_equalsC((*p).name, "fragPos") || VexStr_equalsC((*p).name, "_vex_pos") || VexGpu_isVec4Type((*p).typeName);
}

static bool VexGpu_isParamPackParam(readonly VexGpuEmitCtx *ctx, VexStr name)
{
    if (!(*ctx).inEntry || !(*ctx).entryMeth) {
        return false;
    }
    for (bytes i = 0u; i < (*(*ctx).entryMeth).paramCount; i++) {
        readonly VexParam *p = &(*(*ctx).entryMeth).params[i];
        if (!(*p).isSlice && ((*p).paramFieldCount > 0u || (*p).isAnonParam || (*p).paramVariantName.len > 0u) &&
            VexStr_equals((*p).name, name)) {
            return true;
        }
    }
    return false;
}

static bool VexGpu_isUniformParam(readonly VexGpuEmitCtx *ctx, VexStr name)
{
    if (!(*ctx).inEntry || !(*ctx).entryMeth) {
        return false;
    }
    for (bytes i = 0u; i < (*(*ctx).entryMeth).paramCount; i++) {
        readonly VexParam *p = &(*(*ctx).entryMeth).params[i];
        if (!(*p).isSlice && !VexGpu_isBuiltinStageParam((*ctx).stage, p) &&
            (*p).paramFieldCount == 0u && !(*p).isAnonParam && (*p).paramVariantName.len == 0u &&
            VexStr_equals((*p).name, name)) {
            return true;
        }
    }
    return false;
}

static bool VexGpu_findSliceParam(readonly VexGpuEmitCtx *ctx, VexStr name, u32 *outBindIdx, VexStr *outType)
{
    if (!(*ctx).inEntry || !(*ctx).entryMeth) {
        return false;
    }
    u32 bindIdx = 0u;
    for (bytes i = 0u; i < (*(*ctx).entryMeth).paramCount; i++) {
        readonly VexParam *p = &(*(*ctx).entryMeth).params[i];
        if ((*p).isSlice) {
            if (VexStr_equals((*p).name, name)) {
                if (outBindIdx) {
                    *outBindIdx = bindIdx;
                }
                if (outType) {
                    *outType = (*p).typeName;
                }
                return true;
            }
            bindIdx = bindIdx + 1u;
        }
    }
    return false;
}

static bool VexGpu_isSliceParam(readonly VexGpuEmitCtx *ctx, VexStr name)
{
    return VexGpu_findSliceParam(ctx, name, nullptr, nullptr);
}

static string VexGpu_tokOp(VexTokenKind op)
{
    return vex_tok_op_str(op);
}

static void VexGpu_emitFloatLit(VexGpuEmitCtx *ctx, VexStr lit)
{
    bytes n = lit.len;
    if (n > 0u && (lit.data[n - 1u] == 'f' || lit.data[n - 1u] == 'F' ||
                   lit.data[n - 1u] == 'd' || lit.data[n - 1u] == 'D')) {
        n = n - 1u;
    }
    VexGpuBuf_appendN((*ctx).out, lit.data, n);
    if ((*ctx).target == VEX_GPU_METAL) {
        VexGpuBuf_putc((*ctx).out, 'f');
    }
}

static void VexGpu_emitIntLit(VexGpuEmitCtx *ctx, VexStr lit)
{
    VexGpuBuf_putStr((*ctx).out, lit);
    if (lit.len > 2u && lit.data[0] == '0' && (lit.data[1] == 'x' || lit.data[1] == 'X')) {
        VexGpuBuf_putc((*ctx).out, 'u');
    }
}

static bool VexGpu_isFix64Type(VexStr ty)
{
    return VexStr_equalsC(ty, "fix64") || VexStr_equalsC(ty, "Vec2_fix64") ||
           VexStr_equalsC(ty, "Vec3_fix64") || VexStr_equalsC(ty, "Vec4_fix64");
}

static VexStr VexGpu_inferExprType(readonly VexGpuEmitCtx *ctx, readonly VexExpr *e)
{
    if (!ctx || !e) {
        return VexStr_fromC("");
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        VexStr nm = (*e).as.lit;
        for (bytes i = (*ctx).localCount; i > 0u; i--) {
            if (VexStr_equals((*ctx).localNames[i - 1u], nm)) {
                return (*ctx).localTypes[i - 1u];
            }
        }
        if ((*ctx).curMeth) {
            for (bytes p = 0u; p < (*(*ctx).curMeth).paramCount; p++) {
                if (VexStr_equals((*(*ctx).curMeth).params[p].name, nm)) {
                    return (*(*ctx).curMeth).params[p].typeName;
                }
            }
        }
        if ((*ctx).entryMeth) {
            for (bytes p = 0u; p < (*(*ctx).entryMeth).paramCount; p++) {
                if (VexStr_equals((*(*ctx).entryMeth).params[p].name, nm)) {
                    return (*(*ctx).entryMeth).params[p].typeName;
                }
            }
        }
        return VexStr_fromC("");
    }
    if ((*e).kind == VEX_EXPR_INDEX && (*e).as.index.object && (*(*e).as.index.object).kind == VEX_EXPR_IDENT) {
        VexStr elemTy = VexStr_fromC("");
        if (VexGpu_findSliceParam(ctx, (*(*e).as.index.object).as.lit, nullptr, &elemTy)) {
            return elemTy;
        }
        return VexGpu_inferExprType(ctx, (*e).as.index.object);
    }
    if ((*e).kind == VEX_EXPR_CAST) {
        return (*e).as.cast.typeName;
    }
    if ((*e).kind == VEX_EXPR_UNARY) {
        return VexGpu_inferExprType(ctx, (*e).as.unary.operand);
    }
    if ((*e).kind == VEX_EXPR_BINARY) {
        VexStr lt = VexGpu_inferExprType(ctx, (*e).as.binary.left);
        if (lt.len > 0u) {
            return lt;
        }
        return VexGpu_inferExprType(ctx, (*e).as.binary.right);
    }
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
        VexStr cn = (*(*e).as.call.callee).as.lit;
        if (VexStr_equalsC(cn, "Color")) {
            return VexStr_fromC("color");
        }
        if (vex_prim_is_vec(cn)) {
            return cn;
        }
    }
    return VexStr_fromC("");
}

static void VexGpu_emitExpr(VexGpuEmitCtx *ctx, readonly VexExpr *e)
{
    if (!e) {
        return;
    }
    VexGpuBuf *out = (*ctx).out;
    switch ((*e).kind) {
        case VEX_EXPR_INT:
            VexGpu_emitIntLit(ctx, (*e).as.lit);
            break;
        case VEX_EXPR_FLOAT:
            VexGpu_emitFloatLit(ctx, (*e).as.lit);
            break;
        case VEX_EXPR_BOOL:
            VexGpuBuf_puts(out, (*e).as.boolVal ? "true" : "false");
            break;
        case VEX_EXPR_IDENT: {
            VexStr name = (*e).as.lit;
            if (VexGpu_isUniformParam(ctx, name)) {
                VexGpuBuf_puts(out, "_vp.");
                VexGpuBuf_putStr(out, name);
            } else if ((*ctx).target == VEX_GPU_GLSL && VexGpu_isSliceParam(ctx, name)) {
                VexGpuBuf_puts(out, "_buf_");
                VexGpuBuf_putStr(out, name);
                VexGpuBuf_puts(out, ".data");
            } else {
                readonly VexModuleVar *mv = VexGpu_findModVar((*ctx).curCls, name);
                if (mv && (*mv).isFinal && (*mv).init) {
                    VexGpuBuf_putStr(out, (*(*ctx).curCls).className);
                    VexGpuBuf_putc(out, '_');
                    VexGpuBuf_putStr(out, name);
                } else {
                    VexGpuBuf_putStr(out, name);
                }
            }
            break;
        }
        case VEX_EXPR_MEMBER: {
            readonly VexExpr *obj = (*e).as.member.object;
            if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                if (VexGpu_isParamPackParam(ctx, (*obj).as.lit)) {
                    VexGpuBuf_puts(out, "_vp.");
                    VexGpuBuf_putStr(out, (*e).as.member.field);
                    break;
                }
                u32 sliceBind = 0u;
                VexStr sliceElemTy;
                memset(&sliceElemTy, 0, sizeof(VexStr));
                if (VexStr_equalsC((*e).as.member.field, "len") &&
                    VexGpu_findSliceParam(ctx, (*obj).as.lit, &sliceBind, &sliceElemTy)) {
                    if ((*ctx).target == VEX_GPU_GLSL) {
                        VexGpuBuf_puts(out, "uint(_buf_");
                        VexGpuBuf_putStr(out, (*obj).as.lit);
                        VexGpuBuf_puts(out, ".data.length())");
                    } else {
                        char lenBuf[64];
                        snprintf(lenBuf, sizeof(lenBuf), "(_vex_buf_bytes[%u] / sizeof(", sliceBind);
                        VexGpuBuf_puts(out, lenBuf);
                        VexGpu_emitType((*ctx).ov, (*ctx).target, out, sliceElemTy);
                        VexGpuBuf_puts(out, "))");
                    }
                    break;
                }
                readonly VexFile *tcls = vex_overseer_find_class((*ctx).ov, (*obj).as.lit);
                if (tcls && VexGpu_findModVar(tcls, (*e).as.member.field)) {
                    VexGpuBuf_putStr(out, (*tcls).className);
                    VexGpuBuf_putc(out, '_');
                    VexGpuBuf_putStr(out, (*e).as.member.field);
                    break;
                }
            }
            VexGpu_emitExpr(ctx, obj);
            VexGpuBuf_putc(out, '.');
            VexGpuBuf_putStr(out, (*e).as.member.field);
            break;
        }
        case VEX_EXPR_INDEX:
            VexGpu_emitExpr(ctx, (*e).as.index.object);
            VexGpuBuf_putc(out, '[');
            VexGpu_emitExpr(ctx, (*e).as.index.index);
            VexGpuBuf_putc(out, ']');
            break;
        case VEX_EXPR_CAST: {
            VexStr dstTy = (*e).as.cast.typeName;
            readonly VexExpr *op = (*e).as.cast.operand;
            readonly VexExpr *inner = op;
            while (inner && (*inner).kind == VEX_EXPR_UNARY &&
                   ((*inner).as.unary.op == VEX_TOK_MINUS || (*inner).as.unary.op == VEX_TOK_PLUS)) {
                inner = (*inner).as.unary.operand;
            }
            if (vex_prim_is_bits(dstTy)) {
                if ((*ctx).target == VEX_GPU_METAL) {
                    if (inner && (*inner).kind == VEX_EXPR_INT) {
                        VexGpuBuf_puts(out, "((");
                        VexGpu_emitType((*ctx).ov, (*ctx).target, out, dstTy);
                        VexGpuBuf_puts(out, ")(");
                        VexGpu_emitExpr(ctx, op);
                        VexGpuBuf_puts(out, "))");
                    } else {
                        VexGpuBuf_puts(out, "as_type<");
                        VexGpu_emitType((*ctx).ov, (*ctx).target, out, dstTy);
                        VexGpuBuf_puts(out, ">(");
                        if (inner && (*inner).kind == VEX_EXPR_FLOAT && VexStr_equalsC(dstTy, "bit32")) {
                            VexGpuBuf_puts(out, "float(");
                            VexGpu_emitExpr(ctx, op);
                            VexGpuBuf_putc(out, ')');
                        } else {
                            VexGpu_emitExpr(ctx, op);
                        }
                        VexGpuBuf_putc(out, ')');
                    }
                } else {
                    if (VexStr_equalsC(dstTy, "bit32") && inner && (*inner).kind != VEX_EXPR_INT) {
                        VexGpuBuf_puts(out, "floatBitsToUint(");
                        VexGpu_emitExpr(ctx, op);
                        VexGpuBuf_putc(out, ')');
                    } else {
                        VexGpu_emitType((*ctx).ov, (*ctx).target, out, dstTy);
                        VexGpuBuf_putc(out, '(');
                        VexGpu_emitExpr(ctx, op);
                        VexGpuBuf_putc(out, ')');
                    }
                }
                break;
            }
            if (VexStr_equalsC(dstTy, "f32") && op && (*op).kind == VEX_EXPR_CAST &&
                vex_prim_is_bits((*op).as.cast.typeName)) {
                VexGpuBuf_puts(out, (*ctx).target == VEX_GPU_METAL ? "as_type<float>(" : "uintBitsToFloat(");
                VexGpu_emitExpr(ctx, op);
                VexGpuBuf_putc(out, ')');
                break;
            }
            VexStr srcTy = VexGpu_inferExprType(ctx, op);
            if (VexStr_equalsC(srcTy, "fix64") && VexStr_equalsC(dstTy, "f32")) {
                VexGpuBuf_puts(out, "_vex_fix64_to_f32(");
                VexGpu_emitExpr(ctx, op);
                VexGpuBuf_putc(out, ')');
                break;
            }
            if (VexStr_equalsC(srcTy, "Vec2_fix64") && VexStr_equalsC(dstTy, "Vec2_f32")) {
                VexGpuBuf_puts(out, "_vex_vec2q_to_f32(");
                VexGpu_emitExpr(ctx, op);
                VexGpuBuf_putc(out, ')');
                break;
            }
            if (VexStr_equalsC(srcTy, "Vec3_fix64") && VexStr_equalsC(dstTy, "Vec3_f32")) {
                VexGpuBuf_puts(out, "_vex_vec3q_to_f32(");
                VexGpu_emitExpr(ctx, op);
                VexGpuBuf_putc(out, ')');
                break;
            }
            if (VexStr_equalsC(srcTy, "Vec4_fix64") && VexStr_equalsC(dstTy, "Vec4_f32")) {
                VexGpuBuf_puts(out, "_vex_vec4q_to_f32(");
                VexGpu_emitExpr(ctx, op);
                VexGpuBuf_putc(out, ')');
                break;
            }
            if ((*ctx).target == VEX_GPU_METAL) {
                VexGpuBuf_puts(out, "((");
                VexGpu_emitType((*ctx).ov, (*ctx).target, out, dstTy);
                VexGpuBuf_puts(out, ")(");
                VexGpu_emitExpr(ctx, op);
                VexGpuBuf_puts(out, "))");
            } else {
                VexGpu_emitType((*ctx).ov, (*ctx).target, out, dstTy);
                VexGpuBuf_putc(out, '(');
                VexGpu_emitExpr(ctx, op);
                VexGpuBuf_putc(out, ')');
            }
            break;
        }
        case VEX_EXPR_UNARY:
            VexGpuBuf_putc(out, '(');
            VexGpuBuf_puts(out, VexGpu_tokOp((*e).as.unary.op));
            VexGpu_emitExpr(ctx, (*e).as.unary.operand);
            VexGpuBuf_putc(out, ')');
            break;
        case VEX_EXPR_POSTFIX:
            VexGpuBuf_putc(out, '(');
            VexGpu_emitExpr(ctx, (*e).as.postfix.operand);
            VexGpuBuf_puts(out, VexGpu_tokOp((*e).as.postfix.op));
            VexGpuBuf_putc(out, ')');
            break;
        case VEX_EXPR_BINARY: {
            VexStr lTy = VexGpu_inferExprType(ctx, (*e).as.binary.left);
            VexStr rTy = VexGpu_inferExprType(ctx, (*e).as.binary.right);
            bool isFix64Op = VexStr_equalsC(lTy, "fix64") || VexStr_equalsC(rTy, "fix64");
            if (isFix64Op && (*e).as.binary.op == VEX_TOK_STAR) {
                VexGpuBuf_puts(out, "_vex_fix64_mul(");
                VexGpu_emitExpr(ctx, (*e).as.binary.left);
                VexGpuBuf_puts(out, ", ");
                VexGpu_emitExpr(ctx, (*e).as.binary.right);
                VexGpuBuf_putc(out, ')');
                break;
            }
            if (isFix64Op && (*e).as.binary.op == VEX_TOK_SLASH) {
                VexGpuBuf_puts(out, "_vex_fix64_div(");
                VexGpu_emitExpr(ctx, (*e).as.binary.left);
                VexGpuBuf_puts(out, ", ");
                VexGpu_emitExpr(ctx, (*e).as.binary.right);
                VexGpuBuf_putc(out, ')');
                break;
            }
            VexGpuBuf_putc(out, '(');
            VexGpu_emitExpr(ctx, (*e).as.binary.left);
            VexGpuBuf_putc(out, ' ');
            VexGpuBuf_puts(out, VexGpu_tokOp((*e).as.binary.op));
            VexGpuBuf_putc(out, ' ');
            VexGpu_emitExpr(ctx, (*e).as.binary.right);
            VexGpuBuf_putc(out, ')');
            break;
        }
        case VEX_EXPR_TERNARY:
            VexGpuBuf_putc(out, '(');
            VexGpu_emitExpr(ctx, (*e).as.ternary.cond);
            VexGpuBuf_puts(out, " ? ");
            VexGpu_emitExpr(ctx, (*e).as.ternary.thenExpr);
            VexGpuBuf_puts(out, " : ");
            VexGpu_emitExpr(ctx, (*e).as.ternary.elseExpr);
            VexGpuBuf_putc(out, ')');
            break;
        case VEX_EXPR_CALL: {
            readonly VexExpr *cal = (*e).as.call.callee;
            bool isScalarCtor = false;
            if (cal && (*cal).kind == VEX_EXPR_IDENT && VexStr_equalsC((*cal).as.lit, "Color")) {
                string v4 = (*ctx).target == VEX_GPU_METAL ? "float4" : "vec4";
                string fOne = (*ctx).target == VEX_GPU_METAL ? "1.0f" : "1.0";
                string f255 = (*ctx).target == VEX_GPU_METAL ? "255.0f" : "255.0";
                bytes argc = (*e).as.call.argCount;
                if (argc == 4u) {
                    VexGpuBuf_puts(out, v4);
                    VexGpuBuf_putc(out, '(');
                    for (bytes ci = 0u; ci < 4u; ci++) {
                        if (ci > 0u) {
                            VexGpuBuf_puts(out, ", ");
                        }
                        VexGpu_emitExpr(ctx, (*e).as.call.args[ci]);
                    }
                    VexGpuBuf_putc(out, ')');
                    break;
                }
                if (argc == 3u) {
                    VexGpuBuf_puts(out, v4);
                    VexGpuBuf_putc(out, '(');
                    for (bytes ci = 0u; ci < 3u; ci++) {
                        if (ci > 0u) {
                            VexGpuBuf_puts(out, ", ");
                        }
                        VexGpu_emitExpr(ctx, (*e).as.call.args[ci]);
                    }
                    VexGpuBuf_puts(out, ", ");
                    VexGpuBuf_puts(out, fOne);
                    VexGpuBuf_putc(out, ')');
                    break;
                }
                if (argc == 1u) {
                    VexStr a0Ty = VexGpu_inferExprType(ctx, (*e).as.call.args[0]);
                    if (VexStr_equalsC(a0Ty, "color") || VexGpu_isVec4Type(a0Ty)) {
                        VexGpuBuf_puts(out, v4);
                        VexGpuBuf_putc(out, '(');
                        VexGpu_emitExpr(ctx, (*e).as.call.args[0]);
                        VexGpuBuf_putc(out, ')');
                        break;
                    }
                    VexGpuBuf_puts(out, v4);
                    VexGpuBuf_puts(out, "(float(((uint(");
                    VexGpu_emitExpr(ctx, (*e).as.call.args[0]);
                    VexGpuBuf_puts(out, ") >> 24u) & 255u)) / ");
                    VexGpuBuf_puts(out, f255);
                    VexGpuBuf_puts(out, ", float(((uint(");
                    VexGpu_emitExpr(ctx, (*e).as.call.args[0]);
                    VexGpuBuf_puts(out, ") >> 16u) & 255u)) / ");
                    VexGpuBuf_puts(out, f255);
                    VexGpuBuf_puts(out, ", float(((uint(");
                    VexGpu_emitExpr(ctx, (*e).as.call.args[0]);
                    VexGpuBuf_puts(out, ") >> 8u) & 255u)) / ");
                    VexGpuBuf_puts(out, f255);
                    VexGpuBuf_puts(out, ", float((uint(");
                    VexGpu_emitExpr(ctx, (*e).as.call.args[0]);
                    VexGpuBuf_puts(out, ") & 255u)) / ");
                    VexGpuBuf_puts(out, f255);
                    VexGpuBuf_putc(out, ')');
                    break;
                }
            }
            if (cal && (*cal).kind == VEX_EXPR_IDENT) {
                VexStr fnName = (*cal).as.lit;
                readonly VexFile *scCls = vex_overseer_find_class((*ctx).ov, fnName);
                char cKind = 0;
                u32 cDim = 0u;
                VexStr cElem;
                cElem.data = nullptr;
                cElem.len = 0u;
                VexStr cGarg = (*e).as.call.genericArgCount > 0u ? (*e).as.call.genericArgs[0] : VexStr_fromC("f32");
                if (scCls && (*scCls).isScalar) {
                    VexGpuBuf_putStr(out, (*scCls).className);
                    isScalarCtor = true;
                } else if (vex_prim_is_vec(fnName) || vex_prim_decode_math_type(fnName, cGarg, &cKind, &cDim, &cElem)) {
                    VexGpuBuf_puts(out, VexGpu_mapType((*ctx).target, fnName));
                } else if (VexGpu_classHasExtern((*ctx).curCls, fnName)) {
                    string mapped = VexGpu_mapExternMath((*ctx).target, fnName);
                    if (mapped) {
                        VexGpuBuf_puts(out, mapped);
                    } else {
                        VexGpuBuf_putStr(out, fnName);
                    }
                } else {
                    VexGpuBuf_putStr(out, (*(*ctx).curCls).className);
                    VexGpuBuf_putc(out, '_');
                    VexGpuBuf_putStr(out, fnName);
                }
            } else if (cal && (*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                       (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
                VexStr objName = (*(*cal).as.member.object).as.lit;
                VexStr fnName = (*cal).as.member.field;
                if (VexStr_equalsC(objName, "F32") && VexStr_equalsC(fnName, "toBits")) {
                    VexGpuBuf_puts(out, (*ctx).target == VEX_GPU_METAL ? "as_type<uint>" : "floatBitsToUint");
                } else if (VexStr_equalsC(objName, "F32") && VexStr_equalsC(fnName, "fromBits")) {
                    VexGpuBuf_puts(out, (*ctx).target == VEX_GPU_METAL ? "as_type<float>" : "uintBitsToFloat");
                } else if (VexStr_equalsC(objName, "Math") &&
                           VexStr_equalsC(fnName, "roundi") && (*e).as.call.argCount == 1u) {
                    VexGpuBuf_puts(out, "int(round(");
                    VexGpu_emitExpr(ctx, (*e).as.call.args[0]);
                    VexGpuBuf_puts(out, "))");
                    break;
                } else if (VexStr_equalsC(objName, "Math")) {
                    string mi = VexGpu_mapMathIntrinsic((*ctx).target, fnName);
                    if (mi) {
                        VexGpuBuf_puts(out, mi);
                    } else {
                        VexGpuBuf_putStr(out, objName);
                        VexGpuBuf_putc(out, '_');
                        VexGpuBuf_putStr(out, fnName);
                    }
                } else {
                    VexGpuBuf_putStr(out, objName);
                    VexGpuBuf_putc(out, '_');
                    VexGpuBuf_putStr(out, fnName);
                }
            } else {
                VexGpu_emitExpr(ctx, cal);
            }
            VexGpuBuf_putc(out, (isScalarCtor && (*ctx).target == VEX_GPU_METAL) ? '{' : '(');
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (i > 0u) {
                    VexGpuBuf_puts(out, ", ");
                }
                VexGpu_emitExpr(ctx, (*e).as.call.args[i]);
            }
            VexGpuBuf_putc(out, (isScalarCtor && (*ctx).target == VEX_GPU_METAL) ? '}' : ')');
            break;
        }
        default:
            VexGpuBuf_puts(out, "0");
            break;
    }
}

static void VexGpu_emitStmts(VexGpuEmitCtx *ctx, VexStmt *readonly *stmts, bytes count);

static void VexGpu_emitStmt(VexGpuEmitCtx *ctx, readonly VexStmt *s)
{
    if (!s) {
        return;
    }
    VexGpuBuf *out = (*ctx).out;
    switch ((*s).kind) {
        case VEX_STMT_VAR_DECL:
            if ((*ctx).localCount < 64u) {
                (*ctx).localNames[(*ctx).localCount] = (*s).as.varDecl.varName;
                (*ctx).localTypes[(*ctx).localCount] = (*s).as.varDecl.typeName;
                (*ctx).localCount = (*ctx).localCount + 1u;
            }
            VexGpuBuf_indent(out, (*ctx).indent);
            VexGpu_emitType((*ctx).ov, (*ctx).target, out, (*s).as.varDecl.typeName);
            VexGpuBuf_putc(out, ' ');
            VexGpuBuf_putStr(out, (*s).as.varDecl.varName);
            if ((*s).as.varDecl.init) {
                VexGpuBuf_puts(out, " = ");
                VexGpu_emitExpr(ctx, (*s).as.varDecl.init);
            }
            VexGpuBuf_puts(out, ";\n");
            break;
        case VEX_STMT_ASSIGN:
            VexGpuBuf_indent(out, (*ctx).indent);
            VexGpu_emitExpr(ctx, (*s).as.assign.target);
            VexGpuBuf_putc(out, ' ');
            VexGpuBuf_puts(out, VexGpu_tokOp((*s).as.assign.op));
            VexGpuBuf_putc(out, ' ');
            VexGpu_emitExpr(ctx, (*s).as.assign.value);
            VexGpuBuf_puts(out, ";\n");
            break;
        case VEX_STMT_RETURN:
            VexGpuBuf_indent(out, (*ctx).indent);
            if ((*s).as.ret.value) {
                if ((*ctx).target == VEX_GPU_GLSL && (*ctx).curCls && (*ctx).curMeth &&
                    VexStr_equalsC((*(*ctx).curCls).className, "StrictMath")) {
                    VexGpuBuf_puts(out, "precise ");
                    VexGpuBuf_puts(out, VexGpu_mapType((*ctx).target, (*(*ctx).curMeth).returnType));
                    VexGpuBuf_puts(out, " _vex_strict = ");
                    VexGpu_emitExpr(ctx, (*s).as.ret.value);
                    VexGpuBuf_puts(out, ";\n");
                    VexGpuBuf_indent(out, (*ctx).indent);
                    VexGpuBuf_puts(out, "return _vex_strict;\n");
                } else {
                    VexGpuBuf_puts(out, "return ");
                    VexGpu_emitExpr(ctx, (*s).as.ret.value);
                    VexGpuBuf_puts(out, ";\n");
                }
            } else {
                VexGpuBuf_puts(out, "return;\n");
            }
            break;
        case VEX_STMT_IF:
            VexGpuBuf_indent(out, (*ctx).indent);
            VexGpuBuf_puts(out, "if (");
            VexGpu_emitExpr(ctx, (*s).as.ifStmt.cond);
            VexGpuBuf_puts(out, ") {\n");
            (*ctx).indent = (*ctx).indent + 1u;
            VexGpu_emitStmts(ctx, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount);
            (*ctx).indent = (*ctx).indent - 1u;
            if ((*s).as.ifStmt.elseCount > 0u) {
                VexGpuBuf_indent(out, (*ctx).indent);
                VexGpuBuf_puts(out, "} else {\n");
                (*ctx).indent = (*ctx).indent + 1u;
                VexGpu_emitStmts(ctx, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount);
                (*ctx).indent = (*ctx).indent - 1u;
            }
            VexGpuBuf_indent(out, (*ctx).indent);
            VexGpuBuf_puts(out, "}\n");
            break;
        case VEX_STMT_WHILE:
            VexGpuBuf_indent(out, (*ctx).indent);
            VexGpuBuf_puts(out, "while (");
            VexGpu_emitExpr(ctx, (*s).as.whileStmt.cond);
            VexGpuBuf_puts(out, ") {\n");
            (*ctx).indent = (*ctx).indent + 1u;
            VexGpu_emitStmts(ctx, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount);
            (*ctx).indent = (*ctx).indent - 1u;
            VexGpuBuf_indent(out, (*ctx).indent);
            VexGpuBuf_puts(out, "}\n");
            break;
        case VEX_STMT_FOR_C:
            VexGpuBuf_indent(out, (*ctx).indent);
            VexGpuBuf_puts(out, "for (");
            if ((*s).as.forC.initCount > 0u) {
                VexGpu_emitType((*ctx).ov, (*ctx).target, out, (*s).as.forC.inits[0].typeName);
                VexGpuBuf_putc(out, ' ');
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    if (k > 0u) {
                        VexGpuBuf_puts(out, ", ");
                    }
                    VexGpuBuf_putStr(out, (*s).as.forC.inits[k].varName);
                    if ((*s).as.forC.inits[k].init) {
                        VexGpuBuf_puts(out, " = ");
                        VexGpu_emitExpr(ctx, (*s).as.forC.inits[k].init);
                    }
                }
            }
            VexGpuBuf_puts(out, "; ");
            if ((*s).as.forC.cond) {
                VexGpu_emitExpr(ctx, (*s).as.forC.cond);
            }
            VexGpuBuf_puts(out, "; ");
            if ((*s).as.forC.step) {
                VexGpu_emitExpr(ctx, (*s).as.forC.step);
            } else if ((*s).as.forC.stepStmt && (*(*s).as.forC.stepStmt).kind == VEX_STMT_ASSIGN) {
                VexGpu_emitExpr(ctx, (*(*s).as.forC.stepStmt).as.assign.target);
                VexGpuBuf_putc(out, ' ');
                VexGpuBuf_puts(out, VexGpu_tokOp((*(*s).as.forC.stepStmt).as.assign.op));
                VexGpuBuf_putc(out, ' ');
                VexGpu_emitExpr(ctx, (*(*s).as.forC.stepStmt).as.assign.value);
            }
            VexGpuBuf_puts(out, ") {\n");
            (*ctx).indent = (*ctx).indent + 1u;
            VexGpu_emitStmts(ctx, (*s).as.forC.body, (*s).as.forC.bodyCount);
            (*ctx).indent = (*ctx).indent - 1u;
            VexGpuBuf_indent(out, (*ctx).indent);
            VexGpuBuf_puts(out, "}\n");
            break;
        case VEX_STMT_FOR_IN: {
            readonly VexExpr *it = (*s).as.forIn.iterable;
            readonly VexExpr *startE = nullptr;
            readonly VexExpr *endE = nullptr;
            readonly VexExpr *stepE = nullptr;
            if (it && (*it).kind == VEX_EXPR_VIEW_LIT && (*it).as.viewLit.itemCount >= 2u) {
                startE = (*it).as.viewLit.items[0];
                endE = (*it).as.viewLit.items[1];
                if ((*it).as.viewLit.itemCount >= 3u) {
                    stepE = (*it).as.viewLit.items[2];
                }
            } else if (it && (*it).kind == VEX_EXPR_SLICE) {
                startE = (*it).as.slice.start;
                endE = (*it).as.slice.end;
            }
            if (startE && endE) {
                VexStr loopTy = (*s).as.forIn.typeName.len > 0u ? (*s).as.forIn.typeName : VexStr_fromC("i32");
                VexGpuBuf_indent(out, (*ctx).indent);
                VexGpuBuf_puts(out, "for (");
                VexGpu_emitType((*ctx).ov, (*ctx).target, out, loopTy);
                VexGpuBuf_putc(out, ' ');
                VexGpuBuf_putStr(out, (*s).as.forIn.varName);
                VexGpuBuf_puts(out, " = ");
                VexGpu_emitExpr(ctx, startE);
                VexGpuBuf_puts(out, "; ");
                VexGpuBuf_putStr(out, (*s).as.forIn.varName);
                VexGpuBuf_puts(out, " < ");
                VexGpu_emitExpr(ctx, endE);
                VexGpuBuf_puts(out, "; ");
                VexGpuBuf_putStr(out, (*s).as.forIn.varName);
                if (stepE) {
                    VexGpuBuf_puts(out, " += ");
                    VexGpu_emitExpr(ctx, stepE);
                } else {
                    VexGpuBuf_puts(out, " += 1");
                }
                VexGpuBuf_puts(out, ") {\n");
                (*ctx).indent = (*ctx).indent + 1u;
                VexGpu_emitStmts(ctx, (*s).as.forIn.body, (*s).as.forIn.bodyCount);
                (*ctx).indent = (*ctx).indent - 1u;
                VexGpuBuf_indent(out, (*ctx).indent);
                VexGpuBuf_puts(out, "}\n");
            }
            break;
        }
        case VEX_STMT_BREAK:
            VexGpuBuf_indent(out, (*ctx).indent);
            VexGpuBuf_puts(out, "break;\n");
            break;
        case VEX_STMT_CONTINUE:
            VexGpuBuf_indent(out, (*ctx).indent);
            VexGpuBuf_puts(out, "continue;\n");
            break;
        case VEX_STMT_EXPR:
            VexGpuBuf_indent(out, (*ctx).indent);
            VexGpu_emitExpr(ctx, (*s).as.exprStmt.expr);
            VexGpuBuf_puts(out, ";\n");
            break;
        case VEX_STMT_BLOCK:
            VexGpuBuf_indent(out, (*ctx).indent);
            VexGpuBuf_puts(out, "{\n");
            (*ctx).indent = (*ctx).indent + 1u;
            VexGpu_emitStmts(ctx, (*s).as.block.stmts, (*s).as.block.count);
            (*ctx).indent = (*ctx).indent - 1u;
            VexGpuBuf_indent(out, (*ctx).indent);
            VexGpuBuf_puts(out, "}\n");
            break;
        default:
            break;
    }
}

static void VexGpu_emitStmts(VexGpuEmitCtx *ctx, VexStmt *readonly *stmts, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        VexGpu_emitStmt(ctx, stmts[i]);
    }
}

static VexStr VexGpu_resolvedTypeStr(readonly VexOverseer *ov, VexGpuTarget target, VexStr typeName)
{
    readonly VexFile *cls = vex_overseer_find_class(ov, typeName);
    if (cls && (*cls).isScalar) {
        return (*cls).className;
    }
    return VexStr_fromC(VexGpu_mapType(target, typeName));
}

static void VexGpu_emitShader(readonly VexOverseer *ov,
                              VexCompilerArena *arena,
                              readonly VexFile *entryCls,
                              readonly VexMethod *entryMeth,
                              VexGpuTarget target,
                              VexGpuStage stage,
                              VexGpuBuf *out)
{
    VexGpuKernelList visited;
    VexGpuKernelList helpers;
    VexGpuModVarList modVars;
    VexGpuStructList structs;
    memset(&visited, 0, sizeof(VexGpuKernelList));
    memset(&helpers, 0, sizeof(VexGpuKernelList));
    memset(&modVars, 0, sizeof(VexGpuModVarList));
    memset(&structs, 0, sizeof(VexGpuStructList));

    VexGpu_listPush(arena, &visited, entryCls, entryMeth, stage);
    VexGpu_collectScalarType(ov, arena, (*entryMeth).returnType, &structs, 0u);
    for (bytes p = 0u; p < (*entryMeth).paramCount; p++) {
        VexGpu_collectScalarType(ov, arena, (*entryMeth).params[p].typeName, &structs, 0u);
    }
    VexGpu_collectDepsFromStmts(ov, arena, entryCls, (*entryMeth).body, (*entryMeth).bodyCount,
                                &visited, &helpers, &modVars, &structs);

    bool usesFix64 = VexGpu_isFix64Type((*entryMeth).returnType);
    for (bytes p = 0u; p < (*entryMeth).paramCount && !usesFix64; p++) {
        if (VexGpu_isFix64Type((*entryMeth).params[p].typeName)) {
            usesFix64 = true;
        }
    }
    for (bytes h = 0u; h < helpers.count && !usesFix64; h++) {
        readonly VexMethod *hm = helpers.items[h].meth;
        if (VexGpu_isFix64Type((*hm).returnType)) {
            usesFix64 = true;
        }
        for (bytes p = 0u; p < (*hm).paramCount && !usesFix64; p++) {
            if (VexGpu_isFix64Type((*hm).params[p].typeName)) {
                usesFix64 = true;
            }
        }
    }
    for (bytes si = 0u; si < (*entryMeth).bodyCount && !usesFix64; si++) {
        readonly VexStmt *st = (*entryMeth).body[si];
        if (st && (*st).kind == VEX_STMT_VAR_DECL && VexGpu_isFix64Type((*st).as.varDecl.typeName)) {
            usesFix64 = true;
        }
    }

    if (target == VEX_GPU_METAL) {
        VexGpuBuf_puts(out, "#include <metal_stdlib>\nusing namespace metal;\n\n");
        if (usesFix64) {
            VexGpuBuf_puts(out,
                "static inline long _vex_fix64_mul(long a, long b) {\n"
                "    long hi = mulhi(a, b);\n"
                "    ulong lo = ulong(a) * ulong(b);\n"
                "    return (hi << 32) | long(lo >> 32);\n"
                "}\n"
                "static inline long _vex_fix64_div(long a, long b) {\n"
                "    if (b == 0L) { return 0L; }\n"
                "    bool neg = (a < 0L) != (b < 0L);\n"
                "    ulong ua = a < 0L ? ulong(-a) : ulong(a);\n"
                "    ulong ub = b < 0L ? ulong(-b) : ulong(b);\n"
                "    ulong rem = ua >> 32;\n"
                "    ulong lo = ua << 32;\n"
                "    ulong q = 0UL;\n"
                "    for (int i = 0; i < 64; i++) {\n"
                "        rem = (rem << 1) | ((lo >> 63) & 1UL);\n"
                "        lo <<= 1;\n"
                "        q <<= 1;\n"
                "        if (rem >= ub) { rem -= ub; q |= 1UL; }\n"
                "    }\n"
                "    return neg ? -long(q) : long(q);\n"
                "}\n"
                "static inline float _vex_fix64_to_f32(long v) { return float(v) * (1.0f / 4294967296.0f); }\n"
                "static inline float2 _vex_vec2q_to_f32(long2 v) { return float2(v) * (1.0f / 4294967296.0f); }\n"
                "static inline float3 _vex_vec3q_to_f32(long3 v) { return float3(v) * (1.0f / 4294967296.0f); }\n"
                "static inline float4 _vex_vec4q_to_f32(long4 v) { return float4(v) * (1.0f / 4294967296.0f); }\n\n");
        }
    } else {
        VexGpuBuf_puts(out, "#version 450\n");
        if (usesFix64) {
            VexGpuBuf_puts(out, "#extension GL_ARB_gpu_shader_int64 : require\n");
        }
        if (stage == VEX_GPU_STAGE_COMPUTE) {
            u32 lx = (*entryMeth).discreteLocalX > 0u ? (*entryMeth).discreteLocalX : 64u;
            u32 ly = (*entryMeth).discreteLocalY > 0u ? (*entryMeth).discreteLocalY : 1u;
            u32 lz = (*entryMeth).discreteLocalZ > 0u ? (*entryMeth).discreteLocalZ : 1u;
            char layoutBuf[128];
            snprintf(layoutBuf, sizeof(layoutBuf),
                     "layout(local_size_x = %u, local_size_y = %u, local_size_z = %u) in;\n", lx, ly, lz);
            VexGpuBuf_puts(out, layoutBuf);
        }
        VexGpuBuf_putc(out, '\n');
        if (usesFix64) {
            VexGpuBuf_puts(out,
                "int64_t _vex_fix64_mul(int64_t a, int64_t b) {\n"
                "    bool neg = (a < 0L) != (b < 0L);\n"
                "    uint64_t ua = a < 0L ? uint64_t(-a) : uint64_t(a);\n"
                "    uint64_t ub = b < 0L ? uint64_t(-b) : uint64_t(b);\n"
                "    uint64_t aLo = ua & 0xFFFFFFFFUL; uint64_t aHi = ua >> 32;\n"
                "    uint64_t bLo = ub & 0xFFFFFFFFUL; uint64_t bHi = ub >> 32;\n"
                "    uint64_t res = ((aLo * bLo) >> 32) + (aLo * bHi) + (aHi * bLo) + ((aHi * bHi) << 32);\n"
                "    return neg ? -int64_t(res) : int64_t(res);\n"
                "}\n"
                "int64_t _vex_fix64_div(int64_t a, int64_t b) {\n"
                "    if (b == 0L) { return 0L; }\n"
                "    bool neg = (a < 0L) != (b < 0L);\n"
                "    uint64_t ua = a < 0L ? uint64_t(-a) : uint64_t(a);\n"
                "    uint64_t ub = b < 0L ? uint64_t(-b) : uint64_t(b);\n"
                "    uint64_t rem = ua >> 32; uint64_t lo = ua << 32; uint64_t q = 0UL;\n"
                "    for (int i = 0; i < 64; i++) {\n"
                "        rem = (rem << 1) | ((lo >> 63) & 1UL); lo <<= 1; q <<= 1;\n"
                "        if (rem >= ub) { rem -= ub; q |= 1UL; }\n"
                "    }\n"
                "    return neg ? -int64_t(q) : int64_t(q);\n"
                "}\n"
                "float _vex_fix64_to_f32(int64_t v) { return float(v) * (1.0 / 4294967296.0); }\n"
                "vec2 _vex_vec2q_to_f32(i64vec2 v) { return vec2(v) * (1.0 / 4294967296.0); }\n"
                "vec3 _vex_vec3q_to_f32(i64vec3 v) { return vec3(v) * (1.0 / 4294967296.0); }\n"
                "vec4 _vex_vec4q_to_f32(i64vec4 v) { return vec4(v) * (1.0 / 4294967296.0); }\n\n");
        }
    }

    for (bytes i = 0u; i < structs.count; i++) {
        readonly VexFile *sc = structs.items[i];
        VexGpuBuf_puts(out, "struct ");
        VexGpuBuf_putStr(out, (*sc).className);
        VexGpuBuf_puts(out, " {\n");
        for (bytes f = 0u; f < (*sc).fieldCount; f++) {
            VexGpuBuf_puts(out, "    ");
            VexGpu_emitType(ov, target, out, (*sc).fields[f].typeName);
            VexGpuBuf_putc(out, ' ');
            VexGpuBuf_putStr(out, (*sc).fields[f].name);
            VexGpuBuf_puts(out, ";\n");
        }
        VexGpuBuf_puts(out, "};\n\n");
    }

    VexGpuEmitCtx ctx;
    memset(&ctx, 0, sizeof(VexGpuEmitCtx));
    ctx.ov = ov;
    ctx.target = target;
    ctx.stage = stage;
    ctx.entryMeth = entryMeth;
    ctx.out = out;

    for (bytes i = 0u; i < modVars.count; i++) {
        readonly VexFile *mc = modVars.items[i].cls;
        readonly VexModuleVar *mv = modVars.items[i].mv;
        ctx.curCls = mc;
        ctx.curMeth = nullptr;
        ctx.inEntry = false;
        VexGpuBuf_puts(out, target == VEX_GPU_METAL ? "constant " : "const ");
        VexGpu_emitType(ov, target, out, (*mv).typeName);
        VexGpuBuf_putc(out, ' ');
        VexGpuBuf_putStr(out, (*mc).className);
        VexGpuBuf_putc(out, '_');
        VexGpuBuf_putStr(out, (*mv).name);
        VexGpuBuf_puts(out, " = ");
        VexGpu_emitExpr(&ctx, (*mv).init);
        VexGpuBuf_puts(out, ";\n");
    }
    if (modVars.count > 0u) {
        VexGpuBuf_putc(out, '\n');
    }

    for (bytes i = 0u; i < helpers.count; i++) {
        readonly VexFile *hc = helpers.items[i].cls;
        readonly VexMethod *hm = helpers.items[i].meth;
        bool dupSig = false;
        for (bytes j = 0u; j < i; j++) {
            readonly VexFile *pc = helpers.items[j].cls;
            readonly VexMethod *pm = helpers.items[j].meth;
            if (pc != hc || !VexStr_equals((*pm).name, (*hm).name) || (*pm).paramCount != (*hm).paramCount) {
                continue;
            }
            bool sameParams = true;
            for (bytes p = 0u; p < (*hm).paramCount; p++) {
                VexStr pt = VexGpu_resolvedTypeStr(ov, target, (*pm).params[p].typeName);
                VexStr ht = VexGpu_resolvedTypeStr(ov, target, (*hm).params[p].typeName);
                if (!VexStr_equals(pt, ht)) {
                    sameParams = false;
                    break;
                }
            }
            if (sameParams) {
                dupSig = true;
                break;
            }
        }
        if (dupSig) {
            continue;
        }
        ctx.curCls = hc;
        ctx.curMeth = hm;
        ctx.inEntry = false;
        ctx.indent = 1u;
        if (target == VEX_GPU_METAL) {
            VexGpuBuf_puts(out, "static inline ");
        }
        VexGpu_emitType(ov, target, out, (*hm).returnType);
        VexGpuBuf_putc(out, ' ');
        VexGpuBuf_putStr(out, (*hc).className);
        VexGpuBuf_putc(out, '_');
        VexGpuBuf_putStr(out, (*hm).name);
        VexGpuBuf_putc(out, '(');
        for (bytes p = 0u; p < (*hm).paramCount; p++) {
            if (p > 0u) {
                VexGpuBuf_puts(out, ", ");
            }
            VexGpu_emitType(ov, target, out, (*hm).params[p].typeName);
            VexGpuBuf_putc(out, ' ');
            VexGpuBuf_putStr(out, (*hm).params[p].name);
        }
        VexGpuBuf_puts(out, ") {\n");
        VexGpu_emitStmts(&ctx, (*hm).body, (*hm).bodyCount);
        VexGpuBuf_puts(out, "}\n\n");
    }

    bool hasUniforms = false;
    for (bytes p = 0u; p < (*entryMeth).paramCount; p++) {
        readonly VexParam *prm = &(*entryMeth).params[p];
        if (!(*prm).isSlice && !VexGpu_isBuiltinStageParam(stage, prm)) {
            hasUniforms = true;
            break;
        }
    }

    if (stage == VEX_GPU_STAGE_VERTEX) {
        VexStr retTy = (*entryMeth).returnType;
        readonly VexFile *retCls = vex_overseer_find_class(ov, retTy);
        bool retScalar = retCls && (*retCls).isScalar;
        bool retVec3 = VexGpu_isVec3Type(retTy);
        if (target == VEX_GPU_METAL) {
            VexGpuBuf_puts(out, "struct _VexVertOut_");
            VexGpuBuf_putStr(out, (*entryCls).className);
            VexGpuBuf_putc(out, '_');
            VexGpuBuf_putStr(out, (*entryMeth).name);
            VexGpuBuf_puts(out, " {\n");
            if (retScalar) {
                bool posPlaced = false;
                for (bytes f = 0u; f < (*retCls).fieldCount; f++) {
                    VexStr fnm = (*retCls).fields[f].name;
                    VexStr fty = (*retCls).fields[f].typeName;
                    bool isPos = !posPlaced && (VexStr_equalsC(fnm, "position") || VexGpu_isVec4Type(fty));
                    VexGpuBuf_puts(out, "    ");
                    if (isPos) {
                        VexGpuBuf_puts(out, "float4 ");
                        VexGpuBuf_putStr(out, fnm);
                        VexGpuBuf_puts(out, " [[position]];\n");
                        posPlaced = true;
                    } else {
                        VexGpu_emitType(ov, target, out, fty);
                        VexGpuBuf_putc(out, ' ');
                        VexGpuBuf_putStr(out, fnm);
                        if (VexGpu_isFlatFieldType(ov, fty)) {
                            VexGpuBuf_puts(out, " [[flat]]");
                        }
                        VexGpuBuf_puts(out, ";\n");
                    }
                }
                if (!posPlaced) {
                    VexGpuBuf_puts(out, "    float4 position [[position]];\n");
                }
            } else {
                VexGpuBuf_puts(out, "    float4 position [[position]];\n");
            }
            VexGpuBuf_puts(out, "};\n\n");
            if (hasUniforms) {
                VexGpuBuf_puts(out, "struct _VexParams {\n");
                for (bytes p = 0u; p < (*entryMeth).paramCount; p++) {
                    readonly VexParam *prm = &(*entryMeth).params[p];
                    if (!(*prm).isSlice && !VexGpu_isBuiltinStageParam(stage, prm)) {
                        VexGpuBuf_puts(out, "    ");
                        VexGpu_emitType(ov, target, out, (*prm).typeName);
                        VexGpuBuf_putc(out, ' ');
                        VexGpuBuf_putStr(out, (*prm).name);
                        VexGpuBuf_puts(out, ";\n");
                    }
                }
                VexGpuBuf_puts(out, "};\n\n");
            }
            VexGpuBuf_puts(out, "static inline ");
            VexGpu_emitType(ov, target, out, retTy);
            VexGpuBuf_putc(out, ' ');
            VexGpuBuf_putStr(out, (*entryCls).className);
            VexGpuBuf_putc(out, '_');
            VexGpuBuf_putStr(out, (*entryMeth).name);
            if (hasUniforms) {
                VexGpuBuf_puts(out, "_body(uint vid, uint iid, constant _VexParams &_vp) {\n");
            } else {
                VexGpuBuf_puts(out, "_body(uint vid, uint iid) {\n");
            }
            VexGpuBuf_puts(out, "    uint gid = vid; (void)gid; (void)iid;\n");
            if (hasUniforms) {
                for (bytes p = 0u; p < (*entryMeth).paramCount; p++) {
                    readonly VexParam *prm = &(*entryMeth).params[p];
                    if (!(*prm).isSlice && !VexGpu_isBuiltinStageParam(stage, prm)) {
                        VexGpuBuf_puts(out, "    ");
                        VexGpu_emitType(ov, target, out, (*prm).typeName);
                        VexGpuBuf_putc(out, ' ');
                        VexGpuBuf_putStr(out, (*prm).name);
                        VexGpuBuf_puts(out, " = _vp.");
                        VexGpuBuf_putStr(out, (*prm).name);
                        VexGpuBuf_puts(out, ";\n");
                    }
                }
            }
            ctx.curCls = entryCls;
            ctx.curMeth = entryMeth;
            ctx.inEntry = true;
            ctx.indent = 1u;
            VexGpu_emitStmts(&ctx, (*entryMeth).body, (*entryMeth).bodyCount);
            VexGpuBuf_puts(out, "}\n\n");
            VexGpuBuf_puts(out, "vertex _VexVertOut_");
            VexGpuBuf_putStr(out, (*entryCls).className);
            VexGpuBuf_putc(out, '_');
            VexGpuBuf_putStr(out, (*entryMeth).name);
            VexGpuBuf_putc(out, ' ');
            VexGpuBuf_putStr(out, (*entryCls).className);
            VexGpuBuf_putc(out, '_');
            VexGpuBuf_putStr(out, (*entryMeth).name);
            if (hasUniforms) {
                VexGpuBuf_puts(out, "(uint vid [[vertex_id]], uint iid [[instance_id]], constant _VexParams &_vp [[buffer(0)]]) {\n");
            } else {
                VexGpuBuf_puts(out, "(uint vid [[vertex_id]], uint iid [[instance_id]]) {\n");
            }
            VexGpuBuf_puts(out, "    ");
            VexGpu_emitType(ov, target, out, retTy);
            VexGpuBuf_puts(out, " _r = ");
            VexGpuBuf_putStr(out, (*entryCls).className);
            VexGpuBuf_putc(out, '_');
            VexGpuBuf_putStr(out, (*entryMeth).name);
            if (hasUniforms) {
                VexGpuBuf_puts(out, "_body(vid, iid, _vp);\n");
            } else {
                VexGpuBuf_puts(out, "_body(vid, iid);\n");
            }
            VexGpuBuf_puts(out, "    _VexVertOut_");
            VexGpuBuf_putStr(out, (*entryCls).className);
            VexGpuBuf_putc(out, '_');
            VexGpuBuf_putStr(out, (*entryMeth).name);
            VexGpuBuf_puts(out, " _o;\n");
            if (retScalar) {
                bool posPlaced = false;
                for (bytes f = 0u; f < (*retCls).fieldCount; f++) {
                    VexStr fnm = (*retCls).fields[f].name;
                    VexStr fty = (*retCls).fields[f].typeName;
                    bool isPos = !posPlaced && (VexStr_equalsC(fnm, "position") || VexGpu_isVec4Type(fty));
                    VexGpuBuf_puts(out, "    _o.");
                    VexGpuBuf_putStr(out, fnm);
                    if (isPos && VexGpu_isVec3Type(fty)) {
                        VexGpuBuf_puts(out, " = float4(_r.");
                        VexGpuBuf_putStr(out, fnm);
                        VexGpuBuf_puts(out, ", 1.0f);\n");
                        posPlaced = true;
                    } else {
                        VexGpuBuf_puts(out, " = _r.");
                        VexGpuBuf_putStr(out, fnm);
                        VexGpuBuf_puts(out, ";\n");
                        if (isPos) {
                            posPlaced = true;
                        }
                    }
                }
                if (!posPlaced) {
                    VexGpuBuf_puts(out, "    _o.position = float4(0.0f, 0.0f, 0.0f, 1.0f);\n");
                }
            } else if (retVec3) {
                VexGpuBuf_puts(out, "    _o.position = float4(_r, 1.0f);\n");
            } else {
                VexGpuBuf_puts(out, "    _o.position = _r;\n");
            }
            VexGpuBuf_puts(out, "    return _o;\n}\n");
        } else {
            if (hasUniforms) {
                VexGpuBuf_puts(out, "layout(std140, binding = 0) uniform _VexParams {\n");
                for (bytes p = 0u; p < (*entryMeth).paramCount; p++) {
                    readonly VexParam *prm = &(*entryMeth).params[p];
                    if (!(*prm).isSlice && !VexGpu_isBuiltinStageParam(stage, prm)) {
                        VexGpuBuf_puts(out, "    ");
                        VexGpu_emitType(ov, target, out, (*prm).typeName);
                        VexGpuBuf_putc(out, ' ');
                        VexGpuBuf_putStr(out, (*prm).name);
                        VexGpuBuf_puts(out, ";\n");
                    }
                }
                VexGpuBuf_puts(out, "} _vp;\n\n");
            }
            VexGpu_emitType(ov, target, out, retTy);
            VexGpuBuf_putc(out, ' ');
            VexGpuBuf_putStr(out, (*entryCls).className);
            VexGpuBuf_putc(out, '_');
            VexGpuBuf_putStr(out, (*entryMeth).name);
            VexGpuBuf_puts(out, "_body(uint vid, uint iid) {\n    uint gid = vid;\n");
            if (hasUniforms) {
                for (bytes p = 0u; p < (*entryMeth).paramCount; p++) {
                    readonly VexParam *prm = &(*entryMeth).params[p];
                    if (!(*prm).isSlice && !VexGpu_isBuiltinStageParam(stage, prm)) {
                        VexGpuBuf_puts(out, "    ");
                        VexGpu_emitType(ov, target, out, (*prm).typeName);
                        VexGpuBuf_putc(out, ' ');
                        VexGpuBuf_putStr(out, (*prm).name);
                        VexGpuBuf_puts(out, " = _vp.");
                        VexGpuBuf_putStr(out, (*prm).name);
                        VexGpuBuf_puts(out, ";\n");
                    }
                }
            }
            ctx.curCls = entryCls;
            ctx.curMeth = entryMeth;
            ctx.inEntry = true;
            ctx.indent = 1u;
            VexGpu_emitStmts(&ctx, (*entryMeth).body, (*entryMeth).bodyCount);
            VexGpuBuf_puts(out, "}\n\nvoid main() {\n    ");
            VexGpu_emitType(ov, target, out, retTy);
            VexGpuBuf_puts(out, " _r = ");
            VexGpuBuf_putStr(out, (*entryCls).className);
            VexGpuBuf_putc(out, '_');
            VexGpuBuf_putStr(out, (*entryMeth).name);
            VexGpuBuf_puts(out, "_body(uint(gl_VertexIndex), uint(gl_InstanceIndex));\n");
            if (retScalar) {
                bool posPlaced = false;
                for (bytes f = 0u; f < (*retCls).fieldCount; f++) {
                    VexStr fnm = (*retCls).fields[f].name;
                    VexStr fty = (*retCls).fields[f].typeName;
                    if (!posPlaced && (VexStr_equalsC(fnm, "position") || VexGpu_isVec4Type(fty))) {
                        if (VexGpu_isVec3Type(fty)) {
                            VexGpuBuf_puts(out, "    gl_Position = vec4(_r.");
                            VexGpuBuf_putStr(out, fnm);
                            VexGpuBuf_puts(out, ", 1.0);\n");
                        } else {
                            VexGpuBuf_puts(out, "    gl_Position = _r.");
                            VexGpuBuf_putStr(out, fnm);
                            VexGpuBuf_puts(out, ";\n");
                        }
                        posPlaced = true;
                    }
                }
                if (!posPlaced) {
                    VexGpuBuf_puts(out, "    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);\n");
                }
            } else if (retVec3) {
                VexGpuBuf_puts(out, "    gl_Position = vec4(_r, 1.0);\n");
            } else {
                VexGpuBuf_puts(out, "    gl_Position = _r;\n");
            }
            VexGpuBuf_puts(out, "}\n");
        }
        return;
    }

    if (stage == VEX_GPU_STAGE_FRAGMENT) {
        bool hasFragParams = false;
        for (bytes p = 0u; p < (*entryMeth).paramCount; p++) {
            readonly VexParam *prm = &(*entryMeth).params[p];
            if (!(*prm).isSlice && !VexGpu_isBuiltinStageParam(stage, prm)) {
                hasFragParams = true;
                break;
            }
        }
        if (target == VEX_GPU_METAL) {
            if (hasFragParams) {
                VexGpuBuf_puts(out, "struct _VexParams_");
                VexGpuBuf_putStr(out, (*entryCls).className);
                VexGpuBuf_putc(out, '_');
                VexGpuBuf_putStr(out, (*entryMeth).name);
                VexGpuBuf_puts(out, " {\n");
                for (bytes p = 0u; p < (*entryMeth).paramCount; p++) {
                    readonly VexParam *prm = &(*entryMeth).params[p];
                    if ((*prm).isSlice || VexGpu_isBuiltinStageParam(stage, prm)) {
                        continue;
                    }
                    if ((*prm).paramFieldCount > 0u) {
                        for (bytes fk = 0u; fk < (*prm).paramFieldCount; fk++) {
                            VexGpuBuf_puts(out, "    ");
                            VexGpu_emitType(ov, target, out, (*prm).paramFieldTypes[fk]);
                            VexGpuBuf_putc(out, ' ');
                            VexGpuBuf_putStr(out, (*prm).paramFieldNames[fk]);
                            VexGpuBuf_puts(out, ";\n");
                        }
                    } else {
                        VexGpuBuf_puts(out, "    ");
                        VexGpu_emitType(ov, target, out, (*prm).typeName);
                        VexGpuBuf_putc(out, ' ');
                        VexGpuBuf_putStr(out, (*prm).name);
                        VexGpuBuf_puts(out, ";\n");
                    }
                }
                VexGpuBuf_puts(out, "};\n\n");
            }
            VexGpuBuf_puts(out, "static inline float4 ");
            VexGpuBuf_putStr(out, (*entryCls).className);
            VexGpuBuf_putc(out, '_');
            VexGpuBuf_putStr(out, (*entryMeth).name);
            VexGpuBuf_puts(out, "_eval(float4 _vex_pos");
            if (hasFragParams) {
                VexGpuBuf_puts(out, ", constant _VexParams_");
                VexGpuBuf_putStr(out, (*entryCls).className);
                VexGpuBuf_putc(out, '_');
                VexGpuBuf_putStr(out, (*entryMeth).name);
                VexGpuBuf_puts(out, "& _vp");
            }
            VexGpuBuf_puts(out, ") {\n");
            for (bytes p = 0u; p < (*entryMeth).paramCount; p++) {
                readonly VexParam *prm = &(*entryMeth).params[p];
                if (!(*prm).isSlice && VexGpu_isBuiltinStageParam(stage, prm) && !VexStr_equalsC((*prm).name, "_vex_pos")) {
                    VexGpuBuf_puts(out, "    float4 ");
                    VexGpuBuf_putStr(out, (*prm).name);
                    VexGpuBuf_puts(out, " = _vex_pos;\n");
                }
            }
            ctx.curCls = entryCls;
            ctx.curMeth = entryMeth;
            ctx.inEntry = true;
            ctx.indent = 1u;
            VexGpu_emitStmts(&ctx, (*entryMeth).body, (*entryMeth).bodyCount);
            VexGpuBuf_puts(out, "}\n\nfragment float4 ");
            VexGpuBuf_putStr(out, (*entryCls).className);
            VexGpuBuf_putc(out, '_');
            VexGpuBuf_putStr(out, (*entryMeth).name);
            VexGpuBuf_puts(out, "(float4 _vex_pos [[position]]");
            if (hasFragParams) {
                VexGpuBuf_puts(out, ", constant _VexParams_");
                VexGpuBuf_putStr(out, (*entryCls).className);
                VexGpuBuf_putc(out, '_');
                VexGpuBuf_putStr(out, (*entryMeth).name);
                VexGpuBuf_puts(out, "& _vp [[buffer(0)]]");
            }
            VexGpuBuf_puts(out, ") {\n    return ");
            VexGpuBuf_putStr(out, (*entryCls).className);
            VexGpuBuf_putc(out, '_');
            VexGpuBuf_putStr(out, (*entryMeth).name);
            VexGpuBuf_puts(out, hasFragParams ? "_eval(_vex_pos, _vp);\n}\n" : "_eval(_vex_pos);\n}\n");
        } else {
            if (hasFragParams) {
                VexGpuBuf_puts(out, "layout(std140, binding = 0) uniform _VexParams_");
                VexGpuBuf_putStr(out, (*entryCls).className);
                VexGpuBuf_putc(out, '_');
                VexGpuBuf_putStr(out, (*entryMeth).name);
                VexGpuBuf_puts(out, " {\n");
                for (bytes p = 0u; p < (*entryMeth).paramCount; p++) {
                    readonly VexParam *prm = &(*entryMeth).params[p];
                    if ((*prm).isSlice || VexGpu_isBuiltinStageParam(stage, prm)) {
                        continue;
                    }
                    if ((*prm).paramFieldCount > 0u) {
                        for (bytes fk = 0u; fk < (*prm).paramFieldCount; fk++) {
                            VexGpuBuf_puts(out, "    ");
                            VexGpu_emitType(ov, target, out, (*prm).paramFieldTypes[fk]);
                            VexGpuBuf_putc(out, ' ');
                            VexGpuBuf_putStr(out, (*prm).paramFieldNames[fk]);
                            VexGpuBuf_puts(out, ";\n");
                        }
                    } else {
                        VexGpuBuf_puts(out, "    ");
                        VexGpu_emitType(ov, target, out, (*prm).typeName);
                        VexGpuBuf_putc(out, ' ');
                        VexGpuBuf_putStr(out, (*prm).name);
                        VexGpuBuf_puts(out, ";\n");
                    }
                }
                VexGpuBuf_puts(out, "} _vp;\n\n");
            }
            VexGpuBuf_puts(out, "layout(location = 0) out vec4 _vex_frag_out;\n\nvec4 ");
            VexGpuBuf_putStr(out, (*entryCls).className);
            VexGpuBuf_putc(out, '_');
            VexGpuBuf_putStr(out, (*entryMeth).name);
            VexGpuBuf_puts(out, "_eval(vec4 _vex_pos) {\n");
            for (bytes p = 0u; p < (*entryMeth).paramCount; p++) {
                readonly VexParam *prm = &(*entryMeth).params[p];
                if (!(*prm).isSlice && VexGpu_isBuiltinStageParam(stage, prm) && !VexStr_equalsC((*prm).name, "_vex_pos")) {
                    VexGpuBuf_puts(out, "    vec4 ");
                    VexGpuBuf_putStr(out, (*prm).name);
                    VexGpuBuf_puts(out, " = _vex_pos;\n");
                }
            }
            ctx.curCls = entryCls;
            ctx.curMeth = entryMeth;
            ctx.inEntry = true;
            ctx.indent = 1u;
            VexGpu_emitStmts(&ctx, (*entryMeth).body, (*entryMeth).bodyCount);
            VexGpuBuf_puts(out, "}\n\nvoid main() {\n    _vex_frag_out = ");
            VexGpuBuf_putStr(out, (*entryCls).className);
            VexGpuBuf_putc(out, '_');
            VexGpuBuf_putStr(out, (*entryMeth).name);
            VexGpuBuf_puts(out, "_eval(gl_FragCoord);\n}\n");
        }
        return;
    }

    if (target == VEX_GPU_METAL) {
        if (hasUniforms) {
            VexGpuBuf_puts(out, "struct _VexParams {\n");
            for (bytes p = 0u; p < (*entryMeth).paramCount; p++) {
                readonly VexParam *prm = &(*entryMeth).params[p];
                if (!(*prm).isSlice && !VexStr_equalsC((*prm).name, "gid")) {
                    VexGpuBuf_puts(out, "    ");
                    VexGpu_emitType(ov, target, out, (*prm).typeName);
                    VexGpuBuf_putc(out, ' ');
                    VexGpuBuf_putStr(out, (*prm).name);
                    VexGpuBuf_puts(out, ";\n");
                }
            }
            VexGpuBuf_puts(out, "};\n\n");
        }
        VexGpuBuf_puts(out, "kernel void ");
        VexGpuBuf_putStr(out, (*entryCls).className);
        VexGpuBuf_putc(out, '_');
        VexGpuBuf_putStr(out, (*entryMeth).name);
        VexGpuBuf_putc(out, '(');
        u32 bindIdx = 0u;
        bool firstArg = true;
        for (bytes p = 0u; p < (*entryMeth).paramCount; p++) {
            readonly VexParam *prm = &(*entryMeth).params[p];
            if ((*prm).isSlice) {
                if (!firstArg) {
                    VexGpuBuf_puts(out, ", ");
                }
                firstArg = false;
                char bindBuf[32];
                snprintf(bindBuf, sizeof(bindBuf), " [[buffer(%u)]]", bindIdx);
                VexGpuBuf_puts(out, "device ");
                VexGpu_emitType(ov, target, out, (*prm).typeName);
                VexGpuBuf_puts(out, " *");
                VexGpuBuf_putStr(out, (*prm).name);
                VexGpuBuf_puts(out, bindBuf);
                bindIdx = bindIdx + 1u;
            }
        }
        if (hasUniforms) {
            if (!firstArg) {
                VexGpuBuf_puts(out, ", ");
            }
            firstArg = false;
            char bindBuf[48];
            snprintf(bindBuf, sizeof(bindBuf), "constant _VexParams &_vp [[buffer(%u)]]", bindIdx);
            VexGpuBuf_puts(out, bindBuf);
        }
        if (!firstArg) {
            VexGpuBuf_puts(out, ", ");
        }
        VexGpuBuf_puts(out, "constant ulong *_vex_buf_bytes [[buffer(30)]], uint gid [[thread_position_in_grid]]) {\n");
    } else {
        u32 bindIdx = 0u;
        for (bytes p = 0u; p < (*entryMeth).paramCount; p++) {
            readonly VexParam *prm = &(*entryMeth).params[p];
            if ((*prm).isSlice) {
                char hdr[96];
                snprintf(hdr, sizeof(hdr), "layout(std430, set = 0, binding = %u) buffer _VexBuf_%u {\n    ",
                         bindIdx, bindIdx);
                VexGpuBuf_puts(out, hdr);
                VexGpu_emitType(ov, target, out, (*prm).typeName);
                VexGpuBuf_puts(out, " data[];\n} _buf_");
                VexGpuBuf_putStr(out, (*prm).name);
                VexGpuBuf_puts(out, ";\n\n");
                bindIdx = bindIdx + 1u;
            }
        }
        if (hasUniforms) {
            char hdr[96];
            snprintf(hdr, sizeof(hdr), "layout(std430, set = 0, binding = %u) readonly buffer _VexParams {\n", bindIdx);
            VexGpuBuf_puts(out, hdr);
            for (bytes p = 0u; p < (*entryMeth).paramCount; p++) {
                readonly VexParam *prm = &(*entryMeth).params[p];
                if (!(*prm).isSlice && !VexStr_equalsC((*prm).name, "gid")) {
                    VexGpuBuf_puts(out, "    ");
                    VexGpu_emitType(ov, target, out, (*prm).typeName);
                    VexGpuBuf_putc(out, ' ');
                    VexGpuBuf_putStr(out, (*prm).name);
                    VexGpuBuf_puts(out, ";\n");
                }
            }
            VexGpuBuf_puts(out, "} _vp;\n\n");
        }
        VexGpuBuf_puts(out, "void main() {\n    uint gid = gl_GlobalInvocationID.x;\n");
    }

    ctx.curCls = entryCls;
    ctx.curMeth = entryMeth;
    ctx.inEntry = true;
    ctx.indent = 1u;
    VexGpu_emitStmts(&ctx, (*entryMeth).body, (*entryMeth).bodyCount);
    VexGpuBuf_puts(out, "}\n");
}

static bool VexGpu_writeFile(string path, readonly char *data, bytes len)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: cannot write GPU shader '%s': %s\n", path, strerror(errno));
        return false;
    }
    if (len > 0u && fwrite(data, 1u, len, fp) != len) {
        fclose(fp);
        return false;
    }
    fclose(fp);
    return true;
}

static void VexGpu_writeCStringLiteral(FILE *fp, readonly char *data, bytes len)
{
    fputc('"', fp);
    for (bytes i = 0u; i < len; i++) {
        char c = data[i];
        if (c == '\\') {
            fputs("\\\\", fp);
        } else if (c == '"') {
            fputs("\\\"", fp);
        } else if (c == '\n') {
            fputs("\\n\"\n    \"", fp);
        } else if (c == '\r') {
            fputs("\\r", fp);
        } else {
            fputc(c, fp);
        }
    }
    fputc('"', fp);
}

static bool VexGpu_compileSpirv(string compPath, string spvPath)
{
    static readonly string candidates[] = {
        "/opt/homebrew/bin/glslangValidator",
        "/usr/local/bin/glslangValidator",
        "glslangValidator"
    };
    string tool = nullptr;
    for (bytes i = 0u; i < 3u; i++) {
        struct stat st;
        if (i < 2u) {
            if (stat(candidates[i], &st) == 0) {
                tool = candidates[i];
                break;
            }
        } else {
            tool = candidates[i];
        }
    }
    char cmd[2048];
    snprintf(cmd, sizeof(cmd), "%s -V \"%s\" -o \"%s\" >/dev/null", tool, compPath, spvPath);
    int rc = system(cmd);
    if (rc != 0) {
        vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: SPIR-V compilation failed for '%s' (exit %d)\n", compPath, rc);
        return false;
    }
    return true;
}

bool vex_emit_gpu_stage_shader_source(readonly VexOverseer *ov,
                                      readonly VexFile *cls,
                                      readonly VexMethod *meth,
                                      VexGpuTarget target,
                                      VexGpuStage stage,
                                      VexCompilerArena *arena,
                                      VexStr *outSrc)
{
    if (!ov || !cls || !meth || !arena || !outSrc) {
        return false;
    }
    VexGpuBuf buf;
    memset(&buf, 0, sizeof(VexGpuBuf));
    VexGpu_emitShader(ov, arena, cls, meth, target, stage, &buf);
    char *copy = (char *) VexCompilerArena_alloc(arena, buf.len + 1u);
    if (buf.len > 0u && buf.data) {
        memcpy(copy, buf.data, buf.len);
    }
    copy[buf.len] = '\0';
    free(buf.data);
    (*outSrc).data = copy;
    (*outSrc).len = buf.len;
    return true;
}

bool vex_emit_gpu_shader_source(readonly VexOverseer *ov,
                                readonly VexFile *cls,
                                readonly VexMethod *meth,
                                VexGpuTarget target,
                                VexCompilerArena *arena,
                                VexStr *outSrc)
{
    return vex_emit_gpu_stage_shader_source(ov, cls, meth, target, VEX_GPU_STAGE_COMPUTE, arena, outSrc);
}

bool vex_emit_gpu_program(readonly VexOverseer *ov,
                          VexCompilerArena *arena,
                          readonly VexFile *files,
                          bytes fileCount,
                          string outDir,
                          bool isSoftwareOnly)
{
    VexGpuKernelList entries;
    memset(&entries, 0, sizeof(VexGpuKernelList));

    for (bytes i = 0u; i < fileCount; i++) {
        for (bytes m = 0u; m < files[i].methodCount; m++) {
            VexGpu_scanStmtsForEntries(ov, arena, &files[i],
                                       files[i].methods[m].body,
                                       files[i].methods[m].bodyCount,
                                       &entries);
        }
    }

    char hdrPath[1024];
    snprintf(hdrPath, sizeof(hdrPath), "%s/vex_gpu_shaders.h", outDir);
    FILE *hdr = fopen(hdrPath, "wb");
    if (!hdr) {
        vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: cannot create '%s': %s\n", hdrPath, strerror(errno));
        return false;
    }
    fputs("#ifndef VEX_GPU_SHADERS_H\n#define VEX_GPU_SHADERS_H\n\n", hdr);

    if (entries.count > 0u) {
        char shaderDir[1024];
        snprintf(shaderDir, sizeof(shaderDir), "%s/shaders", outDir);
        if (!isSoftwareOnly) {
            VexGpu_mkdirIfNeeded(shaderDir);
        }
        for (bytes i = 0u; i < entries.count; i++) {
            readonly VexFile *cls = entries.items[i].cls;
            readonly VexMethod *meth = entries.items[i].meth;
            VexGpuStage stage = entries.items[i].stage;
            char sym[256];
            snprintf(sym, sizeof(sym), "%.*s_%.*s",
                     (i32) (*cls).className.len, (*cls).className.data,
                     (i32) (*meth).name.len, (*meth).name.data);

            string glslExt = "comp";
            if (stage == VEX_GPU_STAGE_VERTEX) {
                glslExt = "vert";
            } else if (stage == VEX_GPU_STAGE_FRAGMENT) {
                glslExt = "frag";
            }
            char metalPath[1024];
            char compPath[1024];
            char spvPath[1024];
            snprintf(metalPath, sizeof(metalPath), "%s/%s.metal", shaderDir, sym);
            snprintf(compPath, sizeof(compPath), "%s/%s.%s", shaderDir, sym, glslExt);
            snprintf(spvPath, sizeof(spvPath), "%s/%s.spv", shaderDir, sym);

            u32 lx = (*meth).discreteLocalX > 0u ? (*meth).discreteLocalX : 64u;
            u32 ly = (*meth).discreteLocalY > 0u ? (*meth).discreteLocalY : 1u;
            u32 lz = (*meth).discreteLocalZ > 0u ? (*meth).discreteLocalZ : 1u;

            if (isSoftwareOnly) {
                fprintf(hdr, "static const uint32_t vex_gpu_local_%s[3] = { %uu, %uu, %uu };\n", sym, lx, ly, lz);
                fprintf(hdr, "static const char vex_gpu_msl_%s[] = \"\";\n", sym);
                fprintf(hdr, "static const char vex_gpu_spv_%s[] = \"\";\n\n", sym);
                continue;
            }

            VexGpuBuf mslBuf;
            VexGpuBuf glslBuf;
            memset(&mslBuf, 0, sizeof(VexGpuBuf));
            memset(&glslBuf, 0, sizeof(VexGpuBuf));

            VexGpu_emitShader(ov, arena, cls, meth, VEX_GPU_METAL, stage, &mslBuf);
            VexGpu_emitShader(ov, arena, cls, meth, VEX_GPU_GLSL, stage, &glslBuf);

            bool ok = VexGpu_writeFile(metalPath, mslBuf.data, mslBuf.len) &&
                      VexGpu_writeFile(compPath, glslBuf.data, glslBuf.len) &&
                      VexGpu_compileSpirv(compPath, spvPath);

            fprintf(hdr, "static const uint32_t vex_gpu_local_%s[3] = { %uu, %uu, %uu };\n", sym, lx, ly, lz);
            fprintf(hdr, "static const char vex_gpu_msl_%s[] = ", sym);
            VexGpu_writeCStringLiteral(hdr, mslBuf.data ? mslBuf.data : "", mslBuf.len);
            fputs(";\n", hdr);
            fprintf(hdr, "static const char vex_gpu_spv_%s[] = \"%s\";\n\n", sym, spvPath);

            free(mslBuf.data);
            free(glslBuf.data);
            if (!ok) {
                fclose(hdr);
                return false;
            }
        }
    }

    fputs("#endif\n", hdr);
    fclose(hdr);
    return true;
}
