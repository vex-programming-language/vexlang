#ifndef VEX_EMIT_C_H
#define VEX_EMIT_C_H

#include "mir/mir.h"
#include "overseer/overseer.h"

/**
 * Local variable type entry tracked during C23 emission.
 */
typedef struct VexEmitLocal {
    VexStr        name;
    VexStr        typeName;
    VexStr        mangledType;
    VexStr        arrayLen;
    const VexStr *genericArgs;
    bytes         genericArgCount;
    bool          isSlice;
    bool          isAtomic;
    bool          isFnVar;
    bool          fnVariadic;
    bool          autoDrop;
    VexStr        fnVarParam0;
    VexStr        paramVariant;
} VexEmitLocal;

/**
 * Concrete monomorphized instantiation of a generic class (e.g. Reactive<u32>).
 */
typedef struct VexGenericInst {
    VexStr  className;
    VexStr *typeArgs;
    bytes   typeArgCount;
    VexStr  mangledName;
} VexGenericInst;

/**
 * Hoisted CPU parallel dispatch thunk for a canonical #discrete for-loop.
 */
typedef struct VexParLoopThunk {
    readonly VexStmt   *stmt;
    u32                 thunkId;
    readonly VexFile   *targetCls;
    readonly VexMethod *targetMeth;
    readonly VexExpr   *callExpr;
    readonly VexExpr   *limitExpr;
    bytes               gidArgIdx;
} VexParLoopThunk;

/**
 * Per-file C23 code emitter state.
 */
typedef struct VexEmitCtx {
    readonly VexOverseer   *overseer;
    readonly VexMirProgram *mir;
    VexCompilerArena     *arena;
    readonly VexFile     *files;
    bytes                 fileCount;
    readonly VexFile     *cur;
    FILE                 *out;
    VexEmitLocal         *locals;
    bytes                 localCount;
    bytes                 localCap;
    const VexGenericInst *insts;
    bytes                 instCount;
    const VexStr         *substParams;
    const VexStr         *substArgs;
    bytes                 substCount;
    bytes                 substArgCount;
    VexStr                activePackParamName;
    bytes                 activePackStartIdx;
    VexStr                activeMangledClass;
    VexStr                activeReturnType;
    VexStr                activeReturnMangled;
    const VexStr         *activeReturnGenericArgs;
    bytes                 activeReturnGenericArgCount;
    bool                  activeReturnIsSlice;
    u32                   ctxDepth;
    u32                   ctxIds[32];
    u32                   loopCtxDepths[32];
    bytes                 loopLocalDepths[32];
    u32                   loopDepth;
    bytes                 breakLocalDepths[32];
    u32                   breakDepth;
    u32                   nextCtxId;
    VexParLoopThunk      *parThunks;
    bytes                 parThunkCount;
    bytes                 parThunkCap;
    u32                   nextParThunkId;
    bool                  inConstruct;
    bool                  inInterface;
    bool                  inConstInit;
    bool                  isDebug;
    bool                  hadError;
} VexEmitCtx;

bool vex_emit_c_program(readonly VexOverseer *ov, readonly VexMirProgram *mir,
                        VexCompilerArena *arena,
                        readonly VexFile *files, bytes fileCount,
                        string outDir, bool isDebug, bool isLib);


bool VexEmit_classHasClose(readonly VexFile *cls);
bool VexEmit_classHasEnum(readonly VexFile *cls, VexStr enumName);
bool VexEmit_classHasExportedConst(readonly VexFile *cls, VexStr name);
bool VexEmit_classHasExternFn(readonly VexFile *cls, VexStr fnName);
readonly VexExternFn *VexEmit_findExternFn(readonly VexFile *cls, VexStr fnName,
                                           VexStr *outHeader);
bool VexEmit_externHeaderIsRawC(VexStr header);
bool VexEmit_classHasMethod(readonly VexFile *cls, VexStr name);
bool VexEmit_classHasOwnFnField(readonly VexFile *cls, VexStr fieldName);
u64 VexEmit_classTag(VexStr name);
fn VexEmit_condExpr(VexEmitCtx *ctx, readonly VexExpr *e);
fn VexEmit_emitAsAny(VexEmitCtx *ctx, readonly VexExpr *arg);
fn VexEmit_emitAtomicLValue(VexEmitCtx *ctx, readonly VexExpr *e);
fn VexEmit_emitBaseChain(readonly VexEmitCtx *ctx, FILE *out, readonly VexFile *cls, VexStr field);
fn VexEmit_emitBitCastExpr(VexEmitCtx *ctx, VexStr dstTy, readonly VexExpr *srcExpr);
fn VexEmit_emitColorFromIntLit(FILE *out, readonly VexExpr *e);
fn VexEmit_emitExprUnwrapped(VexEmitCtx *ctx, readonly VexExpr *e);
fn VexEmit_emitMethodCName(readonly VexEmitCtx *ctx, FILE *out, VexStr clsName,
                                  readonly VexFile *declCls, readonly VexMethod *m);
fn VexEmit_emitPrimWrite(VexEmitCtx *ctx, VexStr varName, readonly VexFile *cls,
                                VexTokenKind aop, readonly VexExpr *rhs);
bool VexEmit_emitSubclassUpcastIfNeeded(VexEmitCtx *ctx, readonly VexExpr *arg,
                                               VexStr targetType, bool targetIsSlice);
fn VexEmit_emitViewLit(VexEmitCtx *ctx, readonly VexExpr *e, VexStr elemTy);
fn VexEmit_expr(VexEmitCtx *ctx, readonly VexExpr *e);
bool VexEmit_exprIsClassHandle(readonly VexEmitCtx *ctx, readonly VexExpr *e, VexStr *outMangled);
bool VexEmit_exprIsSlice(readonly VexEmitCtx *ctx, readonly VexExpr *e, VexStr *outElemTy);
bool VexEmit_exprIsString(readonly VexEmitCtx *ctx, readonly VexExpr *e);
readonly VexFile *VexEmit_findClass(readonly VexEmitCtx *ctx, VexStr name);
readonly VexEmitLocal *VexEmit_findLocal(readonly VexEmitCtx *ctx, VexStr name);
VexStr VexEmit_findLocalMangledType(readonly VexEmitCtx *ctx, VexStr name);
VexStr VexEmit_findLocalType(readonly VexEmitCtx *ctx, VexStr name);
readonly VexMethod *VexEmit_findMethod(readonly VexFile *cls, VexStr name);
fn VexEmit_fnFieldDecl(readonly VexEmitCtx *ctx, FILE *out, readonly VexField *fld);
fn VexEmit_fnParamDecl(readonly VexEmitCtx *ctx, FILE *out, readonly VexParam *pr);
readonly VexFile *VexEmit_getPrimWrapperClass(readonly VexEmitCtx *ctx, readonly VexExpr *e);
VexStr VexEmit_inferExprType(readonly VexEmitCtx *ctx, readonly VexExpr *e, bool *outIsSlice);
bool VexEmit_isAggregateZeroType(readonly VexEmitCtx *ctx, VexStr ty, bool isSlice);
bool VexEmit_isAnyExpr(readonly VexEmitCtx *ctx, readonly VexExpr *arg);
bool VexEmit_isBuiltinIntrinsicClass(VexStr name);
bool VexEmit_isClassHandleType(readonly VexEmitCtx *ctx, VexStr ty, bool isSlice);
bool VexEmit_isDynamicLibHeader(VexStr h);
bool VexEmit_isFloatTypeName(VexStr ty);
bool VexEmit_isHeaderConstExpr(readonly VexExpr *e);
bool VexEmit_isLocalAtomic(readonly VexEmitCtx *ctx, VexStr name);
bool VexEmit_isProofSafe(readonly VexEmitCtx *ctx, const void *node, VexMirCheckKind kind);
bool VexEmit_classHasAbstractMethods(readonly VexFile *cls);
bool VexEmit_isStatefulAbstract(readonly VexFile *cls);
bool VexEmit_isStatelessAbstract(readonly VexFile *cls);
bool VexEmit_isSubclassOf(readonly VexEmitCtx *ctx, VexStr subName, VexStr baseName);
bool VexEmit_isAtomicWrapperField(readonly VexField *f);
bool VexEmit_isTargetAtomic(readonly VexEmitCtx *ctx, readonly VexExpr *e);
bool VexEmit_isValueClass(readonly VexFile *cls);
bool VexEmit_isVariadicPackType(readonly VexEmitCtx *ctx, VexStr ty, bytes *outPackIdx);
bool VexEmit_isVecType(VexStr ty);
VexStr VexEmit_mangleGeneric(VexCompilerArena *arena, VexStr cls,
                                    const VexStr *args, bytes argCount);
fn VexEmit_op(FILE *out, VexTokenKind op);
fn VexEmit_pushLocal(VexEmitCtx *ctx, VexStr name, VexStr typeName,
                            VexStr mangledType, VexStr arrayLen,
                            bool isSlice, bool isAtomic);
readonly VexField *VexEmit_resolveMemberField(readonly VexEmitCtx *ctx, readonly VexExpr *e,
                                                    VexStr *outMangledType);
readonly VexMethod *VexEmit_resolveMethodOverload(readonly VexEmitCtx *ctx, readonly VexFile *cls,
                                                         VexStr name, bool implicitSelf,
                                                         VexExpr *readonly *args, bytes argCount);
fn VexEmit_selfFieldAccess(VexEmitCtx *ctx, VexStr field);
fn VexEmit_stmts(VexEmitCtx *ctx, VexStmt *readonly *stmts, bytes count, i32 depth);
VexStr VexEmit_substType(readonly VexEmitCtx *ctx, VexStr ty);
fn VexEmit_typeCtx(readonly VexEmitCtx *ctx, FILE *out, VexStr rawTy);
fn VexEmit_typeSpec(readonly VexEmitCtx *ctx, FILE *out, VexStr rawTy, bool isSlice);
bool VexEmit_isCoexistType(VexStr ty);
u64 VexEmit_typeId64(VexStr name);
fn VexEmit_emitTypeDescriptorRef(readonly VexEmitCtx *ctx, FILE *out, VexStr rawTy);
bool VexEmit_resolveExprGenericArgs(readonly VexEmitCtx *ctx, readonly VexExpr *e,
                                    const VexStr **outArgs, bytes *outCount, VexStr *outMangled);
bool VexEmit_resolveCoexistArmIndex(readonly VexEmitCtx *ctx, const VexStr *arms, bytes armCount,
                                    VexStr valTy, bool valIsSlice, bytes *outIdx);
bool VexEmit_methodUsesGenericParam(readonly VexFile *f, readonly VexMethod *m);
fn VexEmit_setLastLocalGenericArgs(VexEmitCtx *ctx, const VexStr *args, bytes count);

#endif
