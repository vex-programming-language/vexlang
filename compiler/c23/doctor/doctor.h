#ifndef VEX_DOCTOR_H
#define VEX_DOCTOR_H

#include "mir/mir.h"

/**
 * Four-state handle liveness lattice matching VexDoctor/Lattice.lean.
 */
typedef enum VexLiveness {
    VEX_LIVENESS_UNINIT = 0,
    VEX_LIVENESS_ALIVE = 1,
    VEX_LIVENESS_DECONSTRUCTED = 2,
    VEX_LIVENESS_MAYBE_DEAD = 3
} VexLiveness;

/**
 * Three-state nullability lattice for #notnull and null-handle checks.
 */
typedef enum VexNullState {
    VEX_NULL_NON_NULL = 0,
    VEX_NULL_MAYBE_NULL = 1,
    VEX_NULL_DEFINITELY_NULL = 2
} VexNullState;

/**
 * Closed integer interval [lo, hi] used by Doctor's abstract interpreter.
 */
typedef struct VexInterval {
    bool hasRange;
    i64  lo;
    i64  hi;
} VexInterval;

/**
 * Runs Doctor CFG-based lifetime, may-alias, self.field, nullability, and
 * proof-obligation checks across all non-abstract, non-intrinsic methods using
 * Overseer metadata, populating outMir with per-check proof verdicts.
 * @param ov     populated Overseer state
 * @param outMir optional MIR program to receive per-check proof verdicts
 * @return true when all Doctor safety and proof checks pass with zero errors
 */
bool vex_doctor_check(readonly VexOverseer *ov, VexMirProgram *outMir);


typedef struct VexDocLoopCtx {
    u32  continueTarget;
    u32  breakTarget;
    bool isSwitch;
} VexDocLoopCtx;

typedef struct VexDocCfgBuilder {
    VexCompilerArena *arena;
    VexCfg            cfg;
    VexDocLoopCtx     targets[64];
    bytes             targetDepth;
} VexDocCfgBuilder;

#define VEX_DOC_MAX_RELS 32u
typedef enum VexRelKind {
    VEX_REL_LT_LEN = 0,
    VEX_REL_LE_LEN = 1,
    VEX_REL_LT_SLOT = 2,
    VEX_REL_LE_SLOT = 3,
    VEX_REL_EQ_LEN = 4
} VexRelKind;

typedef struct VexRelFact {
    u16        lhsSlot;
    u16        rhsSlot;
    i64        offset;
    VexRelKind kind;
} VexRelFact;

#define VEX_DOC_MAX_SUM_RELS 16u
typedef struct VexSumRelFact {
    u16  slotA;
    u16  slotB;
    u16  arrSlot;
    i64  offset;
    bool isLe;
} VexSumRelFact;

#define VEX_DOC_MAX_SCALE_RELS 16u
typedef struct VexScaleRelFact {
    u16 dstArrSlot;
    u16 srcArrSlot;
    i64 scale;
} VexScaleRelFact;

#define VEX_DOC_MAX_AFFINES 16u
typedef struct VexAffineFact {
    u16 slot;
    u16 baseSlot;
    i64 scale;
    i64 offset;
} VexAffineFact;

#define VEX_DOC_MAX_DIV_LEN 16u
typedef struct VexDivLenFact {
    u16  slot;
    u16  arrSlot;
    i64  scale;
    bool strictLt;
} VexDivLenFact;

#define VEX_DOC_MAX_BOUND_REQS 16u
#define VEX_DOC_BOUND_CONST_IDX 0xFFFFu

typedef struct VexBoundReq {
    u16  arrParamIdx;
    u16  idxParamIdx;
    i64  maxOffset;
    bool isConstIdx;
} VexBoundReq;

typedef struct VexMethodBoundSummary {
    readonly VexFile   *file;
    readonly VexMethod *method;
    VexBoundReq         reqs[VEX_DOC_MAX_BOUND_REQS];
    u32                 reqCount;
    bool                hasBoundedParam;
    bool                hasCycle;
    bool                overflowed;
} VexMethodBoundSummary;

typedef struct VexDocBoundTable {
    VexMethodBoundSummary *entries;
    bytes                  count;
    bytes                  cap;
} VexDocBoundTable;

typedef struct VexDocSlot {
    VexStr name;
    VexStr typeName;
    bool   isSlice;
    bool   isString;
    bool   isFloat;
    bool   isSelfField;
    bool   isHandle;
    bool   isNotNull;
    bool   isNonZero;
    bool   isAbsolute;
    bool   isBounded;
    bool   isFnVar;
    bool   isInt;
    bool   isUnsigned;
    bool   isLocalArray;
    bool   isMaybe;
    bool   isTry;
    bool   isSync;
    bool   isOwnedAlloc;
    bool   isCloseable;
    bool   isSecure;
    bool   isTransient;
    bool   isParam;
    u16    nonSelfParamIdx;
    u32    declLine;
    u32    declCol;
    i64    typeLo;
    i64    typeHi;
    readonly VexStmt *declStmt;
    bool   hasOwningDecl;
    bool   everEscaped;
    bool   everReassigned;
    bool   everDeconstructed;
} VexDocSlot;

typedef enum VexCloseState {
    VEX_CLOSE_UNINIT = 0,
    VEX_CLOSE_OPEN = 1,
    VEX_CLOSE_CLOSED = 2,
    VEX_CLOSE_MAYBE_CLOSED = 3
} VexCloseState;

typedef struct VexDocState {
    VexLiveness   *live;
    VexNullState  *nullSt;
    VexCloseState *closeSt;
    u32           *closeLine;
    u64           *aliasBits;
    u64           *mustAliasBits;
    u8            *ownsHandle;
    u8            *borrowsLocal;
    bytes          aliasWords;
    u32           *deconLine;
    u8            *unreadStore;
    u8            *escaped;
    u8            *paramModified;
    VexInterval   *ival;
    VexInterval   *sliceLen;
    VexInterval   *rangeStart;
    VexInterval   *rangeEnd;
    u8            *nonZero;
    u8            *burned;
    VexRelFact     rels[VEX_DOC_MAX_RELS];
    u32            relCount;
    VexSumRelFact   sumRels[VEX_DOC_MAX_SUM_RELS];
    u32             sumRelCount;
    VexScaleRelFact scaleRels[VEX_DOC_MAX_SCALE_RELS];
    u32             scaleRelCount;
    VexAffineFact   affines[VEX_DOC_MAX_AFFINES];
    u32             affineCount;
    VexDivLenFact   divLenRels[VEX_DOC_MAX_DIV_LEN];
    u32             divLenRelCount;
    bool            reachable;
} VexDocState;

typedef struct VexDocMethodCtx {
    readonly VexOverseer  *ov;
    VexCompilerArena      *arena;
    readonly VexFile      *file;
    readonly VexMethod    *method;
    VexMirProgram         *mir;
    VexMirMethod          *mirMethod;
    VexDocBoundTable      *boundTable;
    VexMethodBoundSummary *curSummary;
    u8                    *paramUsedBounded;
    bytes                  nonSelfParamCount;
    bool                   inferringBounds;
    bool                   summaryChanged;
    VexDocSlot            *slots;
    bytes                  slotCount;
    bytes                  slotCap;
    u8                    *leakedWarned;
    u8                    *unclosedErr;
    bytes                  aliasWords;
    u32                    curBlockId;
    bool                   hadError;
} VexDocMethodCtx;

typedef struct VexDocDiscreteVar {
    VexStr name;
    VexStr typeName;
    bool   isFnVar;
    bool   fnIsDiscrete;
} VexDocDiscreteVar;

typedef struct VexDocDiscreteCtx {
    readonly VexOverseer *ov;
    readonly VexFile     *file;
    readonly VexMethod   *method;
    bool                  inDiscrete;
    bool                  hadError;
    VexDocDiscreteVar     vars[256];
    bytes                 varCount;
} VexDocDiscreteCtx;



fn VexDoctor_addAffine(VexDocState *st, u16 slot, u16 baseSlot, i64 scale, i64 offset);
fn VexDoctor_addDivLen(VexDocState *st, u16 slot, u16 arrSlot, i64 scale, bool strictLt);
fn VexDoctor_addRel(VexDocState *st, u16 lhs, u16 rhs, i64 offset, VexRelKind kind);
fn VexDoctor_addScaleRel(VexDocState *st, u16 dstArrSlot, u16 srcArrSlot, i64 scale);
fn VexDoctor_addSumRel(VexDocState *st, u16 slotA, u16 slotB, u16 arrSlot, i64 offset, bool isLe);
bytes VexDoctor_addSlot(VexDocMethodCtx *mc, VexStr name, VexStr typeName,
                               bool isSlice, bool isSelfField, bool isNotNull, bool isFnVar);
fn VexDoctor_aliasClearRow(u64 *bits, bytes words, bytes row);
fn VexDoctor_aliasCopyRow(u64 *bits, bytes words, bytes dstRow, bytes srcRow);
bool VexDoctor_aliasIntersects(readonly u64 *bits, bytes words, bytes rowA, readonly u64 *mask);
bool VexDoctor_aliasIsSubset(readonly u64 *bits, bytes words, bytes row, readonly u64 *mask);
fn VexDoctor_aliasOrRow(u64 *dstBits, readonly u64 *srcBits, bytes words, bytes row);
fn VexDoctor_aliasSetBit(u64 *bits, bytes words, bytes row, bytes bit);
bool VexDoctor_aliasTestBit(readonly u64 *bits, bytes words, bytes row, bytes bit);
fn VexDoctor_mustAliasDetach(u64 *bits, bytes words, bytes slotCount, bytes idx);
fn VexDoctor_mustAliasJoinEq(u64 *bits, bytes words, bytes slotCount, bytes dst, bytes src);
bool VexDoctor_hasOtherLiveMustAlias(readonly VexDocMethodCtx *mc, readonly VexDocState *st, bytes idx);
VexCfg VexDoctor_buildCfg(VexCompilerArena *arena, VexStmt *readonly *stmts, bytes count);
fn VexDoctor_checkExprUse(VexDocMethodCtx *mc, readonly VexDocState *st,
                                 readonly VexExpr *e, bool emitDiag);
fn VexDoctor_checkLeaksAtExit(VexDocMethodCtx *mc, readonly VexDocState *st);
fn VexDoctor_collectSlotsStmts(VexDocMethodCtx *mc, VexStmt *readonly *stmts, bytes count);
fn VexDoctor_copyState(VexDocState *dst, readonly VexDocState *src, bytes slotCount);
bool VexDoctor_evalExprNonZero(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                      readonly VexExpr *e);
VexInterval VexDoctor_evalInterval(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                          readonly VexExpr *e);
bool VexDoctor_extractLinear(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                    readonly VexExpr *e, bytes *outSlot, i64 *outOffset);
bool VexDoctor_extractScaledLinear(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                          readonly VexExpr *e, bytes *outBase, i64 *outScale, i64 *outOffset);
bool VexDoctor_extractSumLinear(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                       readonly VexExpr *e, bytes *outA, bytes *outB, i64 *outOffset);
VexMethodBoundSummary *VexDoctor_findBoundSummary(readonly VexDocBoundTable *tbl,
                                                  readonly VexMethod *meth);
bool VexDoctor_addBoundReq(VexMethodBoundSummary *sum, u16 arrParamIdx, u16 idxParamIdx,
                           i64 maxOffset, bool isConstIdx);
bytes VexDoctor_findSlot(readonly VexDocMethodCtx *mc, VexStr name, bool isSelfField);
bool VexDoctor_hasRelLeLen(readonly VexDocState *st, bytes lhsIdx, bytes arrIdx, i64 offset);
bool VexDoctor_hasRelLeSlot(readonly VexDocState *st, bytes lhsIdx, bytes rhsIdx, i64 offset);
bool VexDoctor_hasRelLtSlot(readonly VexDocState *st, bytes lhsIdx, bytes rhsIdx, i64 offset);
bool VexDoctor_hasRelLtLen(readonly VexDocState *st, bytes lhsIdx, bytes arrIdx, i64 offset);
bool VexDoctor_hasScaleRel(readonly VexDocState *st, bytes dstArrSlot, bytes srcArrSlot, i64 minScale);
bool VexDoctor_hasSumRelLtLen(readonly VexDocState *st, bytes slotA, bytes slotB, bytes arrIdx, i64 offset);
fn VexDoctor_initState(VexCompilerArena *arena, VexDocState *st, bytes slotCount);
u32 VexDoctor_intExprBitWidth(readonly VexDocMethodCtx *mc, readonly VexExpr *e);
VexInterval VexDoctor_intervalExact(i64 v);
VexInterval VexDoctor_intervalRange(i64 lo, i64 hi);
VexInterval VexDoctor_intervalUnknown(void);
fn VexDoctor_invalidateSlot(VexDocState *st, bytes slotIdx);
fn VexDoctor_markExprReads(readonly VexDocMethodCtx *mc, VexDocState *st,
                                  readonly VexExpr *e, bool markEscape);
bool VexDoctor_isFloatOrVecExpr(readonly VexDocMethodCtx *mc, readonly VexExpr *e);
VexCloseState VexDoctor_joinClose(VexCloseState a, VexCloseState b);
VexLiveness VexDoctor_joinLiveness(VexLiveness a, VexLiveness b);
VexNullState VexDoctor_joinNull(VexNullState a, VexNullState b);
fn VexDoctor_refineNullBranch(readonly VexDocMethodCtx *mc, VexDocState *st,
                                     readonly VexExpr *cond, bool isTrueBranch);
readonly VexMethod *VexDoctor_resolveCallMethod(readonly VexOverseer *ov,
                                                readonly VexFile *curFile,
                                                readonly VexDocMethodCtx *mc,
                                                readonly VexExpr *callExpr,
                                                readonly VexFile **outCls);
bytes VexDoctor_resolveLenTarget(readonly VexDocMethodCtx *mc, readonly VexExpr *e);
bytes VexDoctor_resolveSliceSlot(readonly VexDocMethodCtx *mc, readonly VexExpr *e);
bytes VexDoctor_strLitByteLen(VexStr raw);
bool VexDoctor_exprHasSecureSlot(readonly VexDocMethodCtx *mc, readonly VexExpr *e, VexStr *outName);
fn VexDoctor_transferStmt(VexDocMethodCtx *mc, VexDocState *st,
                                 readonly VexStmt *s, bool emitDiag);

#endif
