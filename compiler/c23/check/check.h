#ifndef VEX_CHECK_H
#define VEX_CHECK_H

#include "overseer/overseer.h"

/**
 * Compile-time liveness state for a local variable binding.
 */
typedef enum VexLiveState {
    VEX_LIVE_ALIVE = 0,
    VEX_LIVE_DECONSTRUCTED = 1
} VexLiveState;

/**
 * Tracked local binding inside a method lifetime scope.
 */
typedef struct VexLocalVar {
    VexStr       name;
    VexStr       typeName;
    const VexStr *genericArgs;
    bytes        genericArgCount;
    bool         isSlice;
    VexLiveState state;
    bool         isFinal;
    bool         isAtomic;
    bool         isNullKnown;
    bool         isNotNull;
    bool         isHandle;
    bool         isFnVar;
    bool         fnVariadic;
    bool         isParam;
    bool         wasRead;
    VexStr       fnReturnType;
    VexStr      *fnParamTypes;
    bool        *fnParamSlices;
    bytes        fnParamCount;
    VexStr       paramVariant;
    bool         isAnonParam;
    const VexStr *paramFieldTypes;
    const VexStr *paramFieldNames;
    bytes        paramFieldCount;
    u32          liveGroupId;
    u32          scopeDepth;
    u32          declLine;
    u32          deconLine;
} VexLocalVar;

/**
 * Lexical scope stack used by the compile-time lifetime, qualifier, and control-flow checker.
 */
typedef struct VexScope {
    VexOverseer              *overseer;
    readonly struct VexScope *outerScope;
    VexCompilerArena         *arena;
    readonly VexFile     *files;
    bytes                 fileCount;
    readonly VexFile     *currentFile;
    readonly VexMethod    *currentMethod;
    bool                  inHotcode;
    bool                  inDiscrete;
    bool                  inCallCallee;
    bool                  inIndexExpr;
    bool                  expectUtf8ViewSlice;
    VexStr                expectedRetType;
    bool                  expectedRetIsSlice;
    bool                  hasExpectedRet;
    VexLocalVar          *vars;
    bytes                 count;
    bytes                 cap;
    string                filename;
    u32                   loopDepth;
    u32                   branchDepth;
    u32                   switchDepth;
    u32                   scopeDepth;
    u32                   nextGroupId;
    VexStr               *deconSelfFields;
    u32                  *deconSelfLines;
    bytes                 deconSelfCount;
    u32                   selfDeconLine;
    bool                  hadError;
} VexScope;

extern bool g_vexCheckStrict;
extern bool g_vexCheckHadWarning;

fn vex_check_set_strict(bool strict);

bool vex_check_program(VexOverseer *ov, VexCompilerArena *arena,
                       readonly VexFile *files, bytes fileCount);

fn VexCheck_emitDeconDiag(VexScope *sc, u32 line, u32 col, string msg);

fn VexCheck_checkCallAliasing(VexScope *sc, readonly VexExpr *callExpr);

bool VexCheck_methodHasStandaloneDecon(readonly VexFile *files, bytes fileCount,
                                       readonly VexFile *ownerCls, VexStr methName, u32 depth);


typedef struct VexInferredType {
    VexStr name;
    VexStr genericArg;
    bool   isSlice;
    bool   isLiteral;
    bool   isKnown;
} VexInferredType;

typedef struct VexPlannedLocal {
    VexStr           name;
    VexStr           typeName;
    readonly VexExpr *boundInit;
    u32              line;
    u32              col;
    bool             isReactive;
    bool             reactiveMutated;
    bool             reactiveHooked;
    bool             isFuture;
    bool             futureChecked;
    bool             isVirtual;
    bool             isSync;
} VexPlannedLocal;

typedef struct VexPlannedCtx {
    readonly VexOverseer *ov;
    readonly VexFile     *file;
    bool                 *ok;
    bool                  inHotcode;
    bool                  inTaskLambda;
    u32                   taskWalkDepth;
    u32                   loopDepth;
    VexPlannedLocal       locals[128];
    bytes                 localCount;
    bool                  usedField[256];
    bool                  usedMethod[256];
    bool                  usedImport[256];
} VexPlannedCtx;



fn VexCheck_checkBinaryOp(VexScope *sc, readonly VexExpr *e);
fn VexCheck_checkCast(VexScope *sc, VexStr dstTy, bool dstSlice, VexInferredType src, u32 line, u32 col);
fn VexCheck_checkCondExpr(VexScope *sc, readonly VexExpr *cond, string stmtName, u32 line, u32 col);
fn VexCheck_checkFinalMemberMutation(VexScope *sc, readonly VexExpr *e, u32 line, u32 col);
fn VexCheck_checkFloatLitInf(VexScope *sc, VexStr dstTy, bool dstSlice,
                                    readonly VexExpr *e, u32 line, u32 col);
fn VexCheck_checkGenericArity(VexScope *sc, VexStr typeName, bytes genericArgCount, u32 line, u32 col);
fn VexCheck_checkGenericBounds(VexScope *sc, VexStr typeName, const VexStr *genericArgs,
                                      bytes genericArgCount, u32 line, u32 col);
fn VexCheck_checkIntLitRange(VexScope *sc, VexStr dstTy, bool dstSlice,
                                     readonly VexExpr *rhs, u32 line, u32 col);
fn VexCheck_checkLoopBody(VexScope *sc, VexStmt *readonly *body, bytes bodyCount);
fn VexCheck_checkUnaryOp(VexScope *sc, readonly VexExpr *e);
bool VexCheck_classHasExternFn(readonly VexFile *cls, VexStr name);
bool VexCheck_condDependsOnlyOnFinal(VexScope *sc, readonly VexExpr *e,
                                           readonly VexExpr *loopCond, readonly VexExpr *loopStep,
                                           VexStmt *readonly *loopBody, bytes loopBodyCount);
bool VexCheck_evalConstBoolWithInits(readonly VexExpr *e, readonly VexForInitVar *inits,
                                            bytes initCount, bool *outVal);
bool VexCheck_evalConstInt(readonly VexExpr *e, i64 *outVal);
bool VexCheck_evalConstIntUnwrap(readonly VexExpr *e, i64 *outVal);
bool VexCheck_evalConstIntWithInits(readonly VexExpr *e, readonly VexForInitVar *inits,
                                           bytes initCount, i64 *outVal);
bool VexCheck_evalConstIntWithLast(readonly VexExpr *e, i64 lastVal, i64 *outVal);
u32 VexCheck_scalarBitLaneBits(VexStr ty);
u32 VexCheck_bitLaneWidth(VexStr ty);
VexStr VexCheck_bitLaneTypeForTarget(VexStr expTy, u32 baseBits);
VexStr VexCheck_inferredBitLaneType(readonly VexScope *sc, u32 baseBits);
bool VexCheck_exprHasSideEffect(readonly VexExpr *e);
bool VexCheck_exprIsAtomic(readonly VexExpr *e);
fn VexCheck_exprLiveness(VexScope *sc, readonly VexExpr *e);
fn VexCheck_exprLivenessImpl(VexScope *sc, readonly VexExpr *e, bool allowAtomicRead);
readonly VexFile *VexCheck_findClass(readonly VexFile *files, bytes count, VexStr name);
readonly VexMethod *VexCheck_findConstructOverload(readonly VexFile *cls, bytes argCount, bool *hasAnyCtor);
readonly VexEnumDecl *VexCheck_findEnum(readonly VexFile *files, bytes count, VexStr name);
readonly VexField *VexCheck_findField(readonly VexScope *sc, readonly VexFile *cls, VexStr name);
readonly VexMethod *VexCheck_findMethod(readonly VexFile *cls, VexStr name);
readonly VexMethod *VexCheck_findMethodOverload(VexScope *sc, readonly VexFile *cls, VexStr name,
                                                       VexExpr *readonly *args, bytes argCount);
readonly VexMethod *VexCheck_findMethodOverloadEx(VexScope *sc, readonly VexFile *cls, VexStr name,
                                                         VexExpr *readonly *args, bytes argCount,
                                                         bool *outAmbiguous);
readonly VexMethod *VexCheck_findInstanceMethodOverload(VexScope *sc, readonly VexFile *cls, VexStr name,
                                                               VexExpr *readonly *args, bytes argCount,
                                                               bool *outAmbiguous);
readonly VexModuleVar *VexCheck_findModVar(readonly VexFile *cls, VexStr name);
bool VexCheck_hasUnconditionalSelfRec(VexScope *sc, VexStr clsName, readonly VexMethod *selfMeth,
                                             VexStmt *readonly *stmts, bytes count);
VexInferredType VexCheck_inferType(VexScope *sc, readonly VexExpr *e);
u32 VexCheck_intBitWidth(VexStr ty);
bool VexCheck_isAtomicSlot(VexScope *sc, readonly VexExpr *e);
bool VexCheck_isBuiltinIntrinsicClassName(VexStr name);
bool VexCheck_isBuiltinIntrinsicMethod(VexStr clsName, VexStr methName);
bool VexCheck_isClassGenericParam(readonly VexFile *cls, VexStr name);
bool VexCheck_isClassInstanceExpr(VexScope *sc, readonly VexExpr *e);
bool VexCheck_isClassTypeName(VexScope *sc, VexStr typeName);
bool VexCheck_isDeclaredIdent(VexScope *sc, VexStr name);
bool VexCheck_isEnumType(readonly VexScope *sc, VexStr ty);
bool VexCheck_isFinalWrapperType(readonly VexScope *sc, VexStr ty);
bool VexCheck_isFloatType(VexStr ty);
bool VexCheck_isHandleType(readonly VexScope *sc, VexStr typeName, bool isSlice);
bool VexCheck_isIntType(VexStr ty);
bool VexCheck_isNonNullableScalar(VexStr ty);
bool VexCheck_isPrimWrapperType(readonly VexScope *sc, VexStr ty);
bool VexCheck_isReservedIdent(VexStr name);
bool VexCheck_isReservedPrimitive(VexStr name);
bool VexCheck_isScalarAtomicType(VexStr ty, bool isSlice);
bool VexCheck_isSubclassOf(readonly VexScope *sc, VexStr subName, VexStr baseName);
bool VexCheck_isSystemCrashCall(readonly VexExpr *e);
bool VexCheck_isTypeName(VexScope *sc, VexStr name);
bool VexCheck_isVecType(VexStr name);
bool VexCheck_loopHasReachableExit(VexScope *sc, VexStmt *readonly *stmts, bytes count,
                                          readonly VexExpr *loopCond, readonly VexExpr *loopStep,
                                          VexStmt *readonly *loopBody, bytes loopBodyCount,
                                          bool allowBreak);
fn VexCheck_onWarn(void);
fn VexCheck_stmts(VexScope *sc, VexStmt *readonly *stmts, bytes count);
bool VexCheck_stmtsAllocate(readonly VexFile *files, bytes fileCount,
                                   readonly VexFile *cls, VexStmt *readonly *stmts, bytes count, u32 depth);
bool VexCheck_stmtsCallCold(readonly VexFile *files, bytes fileCount,
                                   readonly VexFile *cls, VexStmt *readonly *stmts, bytes count, u32 depth);
bool VexCheck_stmtsAlwaysExit(VexScope *sc, VexStmt *readonly *stmts, bytes count, bool allowLoopCtrl);
bool VexCheck_stmtsMutatesState(readonly VexFile *cls, VexStmt *readonly *stmts, bytes count);
fn VexCheck_switchExhaustive(VexScope *sc, readonly VexStmt *s);
bool VexCheck_isCoexistType(VexStr ty);
bool VexCheck_coexistAccepts(readonly VexScope *sc, const VexStr *arms, bytes armCount, VexInferredType src);
bool VexCheck_extractCoexistCase(readonly VexSwitchCase *cs, VexStr *outType, bool *outIsSlice,
                                 const VexStr **outGenArgs, bytes *outGenCount, VexStr *outVarName);
bool VexCheck_isTryType(VexStr ty);
bool VexCheck_tryAccepts(readonly VexScope *sc, const VexStr *gargs, bytes gcount, VexInferredType src);
bool VexCheck_resolveExprGenericArgs(VexScope *sc, readonly VexExpr *e, const VexStr **outArgs, bytes *outCount);
bool VexCheck_typesCompatible(readonly VexScope *sc, VexStr dstTy, bool dstSlice, VexInferredType src);
bool VexCheck_validateRangeLit(VexScope *sc, readonly VexExpr *e);
bytes VexCheck_strLitByteLen(VexStr raw);
fn VexScope_add(VexScope *sc, VexStr name, VexStr typeName, bool isSlice,
                       bool isFinal, bool isAtomic, bool isNotNull, bool isNullKnown,
                       u32 groupId, u32 line);
fn VexScope_clearSelfFieldDecon(VexScope *sc, VexStr field);
VexLocalVar *VexScope_find(VexScope *sc, VexStr name);
VexLocalVar *VexScope_findInCurrentScope(VexScope *sc, VexStr name);
u32 VexScope_findSelfFieldDecon(readonly VexScope *sc, VexStr field);
fn VexScope_markGroupDeconstructed(VexScope *sc, u32 groupId, u32 line);
fn VexScope_markSelfFieldDecon(VexScope *sc, VexStr field, u32 line);
u32 VexScope_nextGroup(VexScope *sc);

#endif
