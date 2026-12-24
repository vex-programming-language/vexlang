#include "compactor/compactor_trim.h"

#include <limits.h>
#include <string.h>

/**
 * ============================================================================
 * DEFINITION: VexCompactorTrim
 * ============================================================================
 * Target-agnostic multi-pass register-IR trimmer for .vexc VexCompMethod
 * streams. Runs after AST-to-bytecode lowering so every downstream backend
 * (VM, ARM64 JIT/Mach-O, AIR/.metallib, SPIR-V) receives folded constants,
 * propagated copies, pruned branches, and dead-code-stripped bytecode from
 * one canonical pass.
 * ============================================================================
 */

/**
 * Returns true when tyName is a pure signed integer scalar type (i8..i64).
 *
 * @param tyName interned type name from unit names table
 * @return true for signed integer scalars
 */
static bool trimIsSignedIntType(VexStr tyName)
{
    return VexStr_equalsC(tyName, "i8") ||
           VexStr_equalsC(tyName, "i16") ||
           VexStr_equalsC(tyName, "i32") ||
           VexStr_equalsC(tyName, "i64") ||
           VexStr_equalsC(tyName, "int");
}

/**
 * Returns true when tyName is a pure unsigned integer scalar type (u8..u64, bytes).
 *
 * @param tyName interned type name from unit names table
 * @return true for unsigned integer scalars
 */
static bool trimIsUnsignedIntType(VexStr tyName)
{
    return VexStr_equalsC(tyName, "u8") ||
           VexStr_equalsC(tyName, "u16") ||
           VexStr_equalsC(tyName, "u32") ||
           VexStr_equalsC(tyName, "u64") ||
           VexStr_equalsC(tyName, "bytes");
}

/**
 * Returns true when register r holds a plain non-slice, non-guarded integer scalar.
 *
 * @param unit       owning unit
 * @param meth       owning method
 * @param r          register index
 * @param outIsUnsig optional flag set true if unsigned integer scalar
 * @return true if safe for integer constant folding and identities
 */
static bool trimRegIsPlainInt(readonly VexCompUnit *unit,
                              readonly VexCompMethod *meth,
                              u16 r,
                              bool *outIsUnsig)
{
    if (outIsUnsig)
        *outIsUnsig = false;

    if (!unit || !meth || r >= (*meth).regCount)
        return false;

    readonly VexCompRegType *rt = &(*meth).regTypes[r];
    if ((*rt).isSlice || ((*rt).regFlags & (VEX_CREG_SLICE | VEX_CREG_SECURE | VEX_CREG_TRANSIENT | VEX_CREG_PAGED)) != 0u)
        return false;

    if ((*rt).typeIdx >= (*unit).nameCount)
        return false;

    VexStr tn = (*unit).names[(*rt).typeIdx].text;
    if (trimIsUnsignedIntType(tn)) {
        if (outIsUnsig)
            *outIsUnsig = true;

        return true;
    }

    return trimIsSignedIntType(tn);
}

/**
 * Returns true when two registers have identical type metadata and neither is guarded.
 *
 * @param meth owning method
 * @param r1   first register index
 * @param r2   second register index
 * @return true when copy propagation between r1 and r2 is type-safe
 */
static bool trimRegsCompatibleForCopy(readonly VexCompMethod *meth, u16 r1, u16 r2)
{
    if (!meth || r1 >= (*meth).regCount || r2 >= (*meth).regCount)
        return false;

    readonly VexCompRegType *t1 = &(*meth).regTypes[r1];
    readonly VexCompRegType *t2 = &(*meth).regTypes[r2];
    u8 guarded = (u8) (VEX_CREG_SECURE | VEX_CREG_TRANSIENT | VEX_CREG_PAGED);
    if (((*t1).regFlags & guarded) != 0u || ((*t2).regFlags & guarded) != 0u)
        return false;

    return (*t1).typeIdx == (*t2).typeIdx &&
           (*t1).elemTypeIdx == (*t2).elemTypeIdx &&
           (*t1).regFlags == (*t2).regFlags &&
           (*t1).isSlice == (*t2).isSlice;
}

/**
 * Clears all block-local constant and copy state entries.
 *
 * @param st       register state table
 * @param regCount number of entries in st
 */
static fn trimResetStates(VexTrimRegState *st, u16 regCount)
{
    if (!st || regCount == 0u)
        return;

    memset(st, 0, (bytes) regCount * sizeof(VexTrimRegState));
}

/**
 * Invalidates state for register dst and any copy entries referencing dst as source.
 *
 * @param st       register state table
 * @param regCount number of entries in st
 * @param dst      register being written
 */
static fn trimKillReg(VexTrimRegState *st, u16 regCount, u16 dst)
{
    if (!st || dst >= regCount)
        return;

    st[dst].hasConstI64 = false;
    st[dst].hasConstBool = false;
    st[dst].hasCopy = false;

    for (u16 i = 0u; i < regCount; i++) {
        if (st[i].hasCopy && st[i].copySrc == dst)
            st[i].hasCopy = false;
    }
}

/**
 * Resolves a register through active copy mappings up to 8 hops.
 *
 * @param st       register state table
 * @param regCount number of entries in st
 * @param r        register index to resolve
 * @return canonical source register index
 */
static u16 trimResolveCopy(readonly VexTrimRegState *st, u16 regCount, u16 r)
{
    u16 cur = r;
    for (u32 hop = 0u; hop < 8u; hop++) {
        if (cur >= regCount || !st[cur].hasCopy)
            break;

        u16 next = st[cur].copySrc;
        if (next == cur || next >= regCount)
            break;

        cur = next;
    }
    return cur;
}

/**
 * Rewrites a single register operand in place when a valid copy alias exists.
 *
 * @param st       register state table
 * @param regCount number of entries in st
 * @param slot     pointer to instruction operand field
 * @return true if slot was rewritten
 */
static bool trimPropSlot(readonly VexTrimRegState *st, u16 regCount, u16 *slot)
{
    if (!slot)
        return false;

    u16 orig = *slot;
    u16 resolved = trimResolveCopy(st, regCount, orig);
    if (resolved != orig) {
        *slot = resolved;
        return true;
    }

    return false;
}

/**
 * Returns true if opcode writes a value into (*ins).dst.
 *
 * @param op VexCompOp byte value
 * @return true when dst is a written register (not a base object or label)
 */
static bool trimOpWritesDst(u8 op)
{
    switch (op) {
        case VEX_OP_NOP:
        case VEX_OP_SET_FIELD:
        case VEX_OP_DECONSTRUCT:
        case VEX_OP_INDEX_SET:
        case VEX_OP_SET_MODVAR:
        case VEX_OP_SECURE_WRITE:
        case VEX_OP_SECURE_WIPE:
        case VEX_OP_ARG:
        case VEX_OP_LABEL:
        case VEX_OP_JMP:
        case VEX_OP_BR_IF_FALSE:
        case VEX_OP_RET:
        case VEX_OP_RET_VOID:
        case VEX_OP_TRAP:
            return false;
        default:
            return true;
    }
}

/**
 * Returns true if instruction has no observable side effects and may be removed when dead.
 *
 * @param meth owning method
 * @param ins  instruction to inspect
 * @return true when safe to replace with NOP if dst is unread
 */
static bool trimInstrIsPure(readonly VexCompMethod *meth, readonly VexCompInstr *ins)
{
    if (!meth || !ins)
        return false;

    if (!trimOpWritesDst((*ins).op))
        return false;

    if ((*ins).dst < (*meth).regCount) {
        u8 guarded = (u8) (VEX_CREG_SECURE | VEX_CREG_TRANSIENT | VEX_CREG_PAGED);
        if (((*meth).regTypes[(*ins).dst].regFlags & guarded) != 0u)
            return false;
    }

    switch ((*ins).op) {
        case VEX_OP_CONST_I64:
        case VEX_OP_CONST_F64:
        case VEX_OP_CONST_STR:
        case VEX_OP_CONST_BOOL:
        case VEX_OP_CONST_NULL:
        case VEX_OP_CONST_FN:
        case VEX_OP_MOV:
        case VEX_OP_ADD:
        case VEX_OP_SUB:
        case VEX_OP_MUL:
        case VEX_OP_BAND:
        case VEX_OP_BOR:
        case VEX_OP_BXOR:
        case VEX_OP_NEG:
        case VEX_OP_NOT:
        case VEX_OP_BNOT:
        case VEX_OP_CMP_EQ:
        case VEX_OP_CMP_NEQ:
        case VEX_OP_CMP_LT:
        case VEX_OP_CMP_LTE:
        case VEX_OP_CMP_GT:
        case VEX_OP_CMP_GTE:
        case VEX_OP_AND:
        case VEX_OP_OR:
        case VEX_OP_CAST:
        case VEX_OP_BITCAST:
        case VEX_OP_SLICE_LEN:
        case VEX_OP_RANGE_MAKE:
        case VEX_OP_RANGE_START:
        case VEX_OP_RANGE_END:
            return true;
        case VEX_OP_DIV:
        case VEX_OP_MOD:
            return ((*ins).flags & VEX_CIFLAG_PROVED_DIV) != 0u;
        case VEX_OP_SHL:
        case VEX_OP_SHR:
            return ((*ins).flags & VEX_CIFLAG_PROVED_SHIFT) != 0u;
        default:
            return false;
    }
}

/**
 * Increments read counts for every register read by ins.
 *
 * @param ins      instruction to inspect
 * @param reads    per-register read counter array
 * @param regCount length of reads
 */
static fn trimCountReads(readonly VexCompInstr *ins, u32 *reads, u16 regCount)
{
    if (!ins || !reads)
        return;

    u8 op = (*ins).op;
    switch (op) {
        case VEX_OP_NOP:
        case VEX_OP_CONST_I64:
        case VEX_OP_CONST_F64:
        case VEX_OP_CONST_STR:
        case VEX_OP_CONST_BOOL:
        case VEX_OP_CONST_NULL:
        case VEX_OP_CONST_FN:
        case VEX_OP_ALLOC_OBJ:
        case VEX_OP_GET_MODVAR:
        case VEX_OP_SECURE_ALLOC:
        case VEX_OP_CALL_LOCAL:
        case VEX_OP_CALL_EXTERN:
        case VEX_OP_CALL_CLASS:
        case VEX_OP_CALL_BUILTIN:
        case VEX_OP_CALL_CAP:
        case VEX_OP_GPU_FROM_DISCRETE:
        case VEX_OP_LABEL:
        case VEX_OP_JMP:
        case VEX_OP_RET_VOID:
        case VEX_OP_TRAP:
            break;

        case VEX_OP_MOV:
        case VEX_OP_NEG:
        case VEX_OP_NOT:
        case VEX_OP_BNOT:
        case VEX_OP_CAST:
        case VEX_OP_BITCAST:
        case VEX_OP_GET_FIELD:
        case VEX_OP_DECONSTRUCT:
        case VEX_OP_SLICE_LEN:
        case VEX_OP_SET_MODVAR:
        case VEX_OP_SECURE_READ:
        case VEX_OP_SECURE_WIPE:
        case VEX_OP_ARG:
        case VEX_OP_CALL_INDIRECT:
        case VEX_OP_RANGE_START:
        case VEX_OP_RANGE_END:
        case VEX_OP_BR_IF_FALSE:
        case VEX_OP_RET:
            if ((*ins).a < regCount)
                reads[(*ins).a] = reads[(*ins).a] + 1u;
            break;

        case VEX_OP_ALLOC_SLICE:
            if ((*ins).b < regCount)
                reads[(*ins).b] = reads[(*ins).b] + 1u;
            break;

        case VEX_OP_ADD:
        case VEX_OP_SUB:
        case VEX_OP_MUL:
        case VEX_OP_DIV:
        case VEX_OP_MOD:
        case VEX_OP_BAND:
        case VEX_OP_BOR:
        case VEX_OP_BXOR:
        case VEX_OP_SHL:
        case VEX_OP_SHR:
        case VEX_OP_CMP_EQ:
        case VEX_OP_CMP_NEQ:
        case VEX_OP_CMP_LT:
        case VEX_OP_CMP_LTE:
        case VEX_OP_CMP_GT:
        case VEX_OP_CMP_GTE:
        case VEX_OP_AND:
        case VEX_OP_OR:
        case VEX_OP_INDEX_GET:
        case VEX_OP_RANGE_MAKE:
            if ((*ins).a < regCount)
                reads[(*ins).a] = reads[(*ins).a] + 1u;
            if ((*ins).b < regCount)
                reads[(*ins).b] = reads[(*ins).b] + 1u;
            break;

        case VEX_OP_BIT_WINDOW:
        case VEX_OP_SLICE_SUB:
            if ((*ins).a < regCount)
                reads[(*ins).a] = reads[(*ins).a] + 1u;
            if ((*ins).b < regCount)
                reads[(*ins).b] = reads[(*ins).b] + 1u;
            if ((*ins).c < regCount)
                reads[(*ins).c] = reads[(*ins).c] + 1u;
            break;

        case VEX_OP_SET_FIELD:
            if ((*ins).dst < regCount)
                reads[(*ins).dst] = reads[(*ins).dst] + 1u;
            if ((*ins).b < regCount)
                reads[(*ins).b] = reads[(*ins).b] + 1u;
            if ((*ins).a < regCount)
                reads[(*ins).a] = reads[(*ins).a] + 1u;
            break;

        case VEX_OP_INDEX_SET:
            if ((*ins).dst < regCount)
                reads[(*ins).dst] = reads[(*ins).dst] + 1u;
            if ((*ins).a < regCount)
                reads[(*ins).a] = reads[(*ins).a] + 1u;
            if ((*ins).b < regCount)
                reads[(*ins).b] = reads[(*ins).b] + 1u;
            break;

        case VEX_OP_SECURE_WRITE:
            if ((*ins).dst < regCount)
                reads[(*ins).dst] = reads[(*ins).dst] + 1u;
            if ((*ins).a < regCount)
                reads[(*ins).a] = reads[(*ins).a] + 1u;
            break;

        default:
            break;
    }
}

/**
 * Applies copy propagation to all register-reading operand slots of ins.
 *
 * @param st       register state table
 * @param regCount length of st
 * @param ins      instruction to rewrite in place
 * @return true if any operand changed
 */
static bool trimPropagateCopies(readonly VexTrimRegState *st, u16 regCount, VexCompInstr *ins)
{
    bool changed = false;
    u8 op = (*ins).op;
    switch (op) {
        case VEX_OP_MOV:
        case VEX_OP_NEG:
        case VEX_OP_NOT:
        case VEX_OP_BNOT:
        case VEX_OP_CAST:
        case VEX_OP_BITCAST:
        case VEX_OP_GET_FIELD:
        case VEX_OP_SLICE_LEN:
        case VEX_OP_SET_MODVAR:
        case VEX_OP_ARG:
        case VEX_OP_CALL_INDIRECT:
        case VEX_OP_RANGE_START:
        case VEX_OP_RANGE_END:
        case VEX_OP_BR_IF_FALSE:
        case VEX_OP_RET:
            if (trimPropSlot(st, regCount, &(*ins).a))
                changed = true;
            break;

        case VEX_OP_ALLOC_SLICE:
            if (trimPropSlot(st, regCount, &(*ins).b))
                changed = true;
            break;

        case VEX_OP_ADD:
        case VEX_OP_SUB:
        case VEX_OP_MUL:
        case VEX_OP_DIV:
        case VEX_OP_MOD:
        case VEX_OP_BAND:
        case VEX_OP_BOR:
        case VEX_OP_BXOR:
        case VEX_OP_SHL:
        case VEX_OP_SHR:
        case VEX_OP_CMP_EQ:
        case VEX_OP_CMP_NEQ:
        case VEX_OP_CMP_LT:
        case VEX_OP_CMP_LTE:
        case VEX_OP_CMP_GT:
        case VEX_OP_CMP_GTE:
        case VEX_OP_AND:
        case VEX_OP_OR:
        case VEX_OP_INDEX_GET:
        case VEX_OP_RANGE_MAKE:
            if (trimPropSlot(st, regCount, &(*ins).a))
                changed = true;
            if (trimPropSlot(st, regCount, &(*ins).b))
                changed = true;
            break;

        case VEX_OP_BIT_WINDOW:
        case VEX_OP_SLICE_SUB:
            if (trimPropSlot(st, regCount, &(*ins).a))
                changed = true;
            if (trimPropSlot(st, regCount, &(*ins).b))
                changed = true;
            if (trimPropSlot(st, regCount, &(*ins).c))
                changed = true;
            break;

        case VEX_OP_INDEX_SET:
            if (trimPropSlot(st, regCount, &(*ins).dst))
                changed = true;
            if (trimPropSlot(st, regCount, &(*ins).a))
                changed = true;
            if (trimPropSlot(st, regCount, &(*ins).b))
                changed = true;
            break;

        default:
            break;
    }
    return changed;
}

/**
 * Evaluates a constant integer binary op when both operands are known i64 constants.
 *
 * @param op       VexCompOp binary opcode
 * @param lv       left constant value
 * @param rv       right constant value
 * @param isUnsig  true when operating on unsigned integer type
 * @param outVal   receives folded integer result
 * @return true if folded safely
 */
static bool trimFoldIntBin(u8 op, i64 lv, i64 rv, bool isUnsig, i64 *outVal)
{
    u64 ul = (u64) lv;
    u64 ur = (u64) rv;
    switch (op) {
        case VEX_OP_ADD:
            *outVal = (i64) (ul + ur);
            return true;
        case VEX_OP_SUB:
            *outVal = (i64) (ul - ur);
            return true;
        case VEX_OP_MUL:
            *outVal = (i64) (ul * ur);
            return true;
        case VEX_OP_DIV:
            if (rv == 0)
                return false;
            if (isUnsig) {
                *outVal = (i64) (ul / ur);
                return true;
            }
            if (lv == INT64_MIN && rv == -1)
                return false;
            *outVal = lv / rv;
            return true;
        case VEX_OP_MOD:
            if (rv == 0)
                return false;
            if (isUnsig) {
                *outVal = (i64) (ul % ur);
                return true;
            }
            if (lv == INT64_MIN && rv == -1)
                return false;
            *outVal = lv % rv;
            return true;
        case VEX_OP_BAND:
            *outVal = (i64) (ul & ur);
            return true;
        case VEX_OP_BOR:
            *outVal = (i64) (ul | ur);
            return true;
        case VEX_OP_BXOR:
            *outVal = (i64) (ul ^ ur);
            return true;
        case VEX_OP_SHL:
            if (rv < 0 || rv >= 64)
                return false;
            *outVal = (i64) (ul << (u64) rv);
            return true;
        case VEX_OP_SHR:
            if (rv < 0 || rv >= 64)
                return false;
            if (isUnsig) {
                *outVal = (i64) (ul >> (u64) rv);
                return true;
            }
            *outVal = lv >> rv;
            return true;
        default:
            return false;
    }
}

/**
 * Evaluates a constant integer comparison when both operands are known i64 constants.
 *
 * @param op       VexCompOp comparison opcode
 * @param lv       left constant value
 * @param rv       right constant value
 * @param isUnsig  true when comparing unsigned integer types
 * @param outBool  receives 0 or 1
 * @return true if folded safely
 */
static bool trimFoldIntCmp(u8 op, i64 lv, i64 rv, bool isUnsig, u16 *outBool)
{
    u64 ul = (u64) lv;
    u64 ur = (u64) rv;
    bool res = false;
    switch (op) {
        case VEX_OP_CMP_EQ:  res = (ul == ur); break;
        case VEX_OP_CMP_NEQ: res = (ul != ur); break;
        case VEX_OP_CMP_LT:  res = isUnsig ? (ul < ur) : (lv < rv); break;
        case VEX_OP_CMP_LTE: res = isUnsig ? (ul <= ur) : (lv <= rv); break;
        case VEX_OP_CMP_GT:  res = isUnsig ? (ul > ur) : (lv > rv); break;
        case VEX_OP_CMP_GTE: res = isUnsig ? (ul >= ur) : (lv >= rv); break;
        default:
            return false;
    }
    *outBool = res ? 1u : 0u;
    return true;
}

/**
 * Rewrites ins into CONST_I64 dst, val.
 *
 * @param ins instruction to overwrite
 * @param dst destination register
 * @param val 64-bit integer immediate
 */
static fn trimSetConstI64(VexCompInstr *ins, u16 dst, i64 val)
{
    memset(ins, 0, sizeof(VexCompInstr));
    (*ins).op = (u8) VEX_OP_CONST_I64;
    (*ins).dst = dst;
    (*ins).imm = val;
}

/**
 * Rewrites ins into CONST_BOOL dst, val.
 *
 * @param ins instruction to overwrite
 * @param dst destination register
 * @param val boolean immediate (0 or 1)
 */
static fn trimSetConstBool(VexCompInstr *ins, u16 dst, u16 val)
{
    memset(ins, 0, sizeof(VexCompInstr));
    (*ins).op = (u8) VEX_OP_CONST_BOOL;
    (*ins).dst = dst;
    (*ins).a = val ? 1u : 0u;
}

/**
 * Rewrites ins into MOV dst, src (or NOP when dst == src).
 *
 * @param ins instruction to overwrite
 * @param dst destination register
 * @param src source register
 */
static fn trimSetMovOrNop(VexCompInstr *ins, u16 dst, u16 src)
{
    memset(ins, 0, sizeof(VexCompInstr));
    if (dst == src) {
        (*ins).op = (u8) VEX_OP_NOP;
        return;
    }
    (*ins).op = (u8) VEX_OP_MOV;
    (*ins).dst = dst;
    (*ins).a = src;
}

/**
 * Runs one block-local pass of copy propagation, constant folding, algebraic identities,
 * and constant branch folding across meth.
 *
 * @param unit  owning unit
 * @param meth  method to rewrite in place
 * @param st    per-register state scratch buffer of length regCount
 * @param stats optional stats accumulator
 * @return true if at least one instruction changed
 */
static bool trimPassFoldAndProp(readonly VexCompUnit *unit,
                                VexCompMethod *meth,
                                VexTrimRegState *st,
                                VexCompTrimStats *stats)
{
    bool changed = false;
    u16 regCount = (*meth).regCount;
    trimResetStates(st, regCount);

    for (u32 k = 0u; k < (*meth).instrCount; k++) {
        VexCompInstr *ins = &(*meth).instrs[k];
        u8 op = (*ins).op;
        if (op == (u8) VEX_OP_NOP)
            continue;

        if (op == (u8) VEX_OP_LABEL) {
            trimResetStates(st, regCount);
            continue;
        }

        if (trimPropagateCopies(st, regCount, ins))
            changed = true;

        op = (*ins).op;
        if (op == (u8) VEX_OP_MOV && (*ins).dst == (*ins).a) {
            memset(ins, 0, sizeof(VexCompInstr));
            (*ins).op = (u8) VEX_OP_NOP;
            changed = true;
            if (stats)
                (*stats).deadRemoved = (*stats).deadRemoved + 1u;
            continue;
        }

        if (op == (u8) VEX_OP_CAST && (*ins).a < regCount && (*ins).dst < regCount) {
            readonly VexCompRegType *srcT = &(*meth).regTypes[(*ins).a];
            readonly VexCompRegType *dstT = &(*meth).regTypes[(*ins).dst];
            if ((*srcT).typeIdx == (*ins).b && (*dstT).typeIdx == (*ins).b &&
                !(*srcT).isSlice && !(*dstT).isSlice) {
                trimSetMovOrNop(ins, (*ins).dst, (*ins).a);
                changed = true;
                if (stats)
                    (*stats).foldedOps = (*stats).foldedOps + 1u;
                op = (*ins).op;
            }
        }

        if (op == (u8) VEX_OP_BR_IF_FALSE && (*ins).a < regCount && st[(*ins).a].hasConstBool) {
            u16 targetLbl = (*ins).dst;
            if (st[(*ins).a].constBool == 0u) {
                memset(ins, 0, sizeof(VexCompInstr));
                (*ins).op = (u8) VEX_OP_JMP;
                (*ins).dst = targetLbl;
            } else {
                memset(ins, 0, sizeof(VexCompInstr));
                (*ins).op = (u8) VEX_OP_NOP;
            }
            changed = true;
            if (stats)
                (*stats).foldedOps = (*stats).foldedOps + 1u;
            trimResetStates(st, regCount);
            continue;
        }

        if (op == (u8) VEX_OP_NEG || op == (u8) VEX_OP_BNOT) {
            bool isUnsig = false;
            if ((*ins).a < regCount && st[(*ins).a].hasConstI64 &&
                trimRegIsPlainInt(unit, meth, (*ins).dst, &isUnsig)) {
                i64 v = st[(*ins).a].constI64;
                i64 res = (op == (u8) VEX_OP_NEG) ? (i64) (0ULL - (u64) v) : ~v;
                trimSetConstI64(ins, (*ins).dst, res);
                changed = true;
                if (stats)
                    (*stats).foldedOps = (*stats).foldedOps + 1u;
                op = (*ins).op;
            }
        } else if (op == (u8) VEX_OP_NOT) {
            if ((*ins).a < regCount && st[(*ins).a].hasConstBool) {
                u16 res = st[(*ins).a].constBool == 0u ? 1u : 0u;
                trimSetConstBool(ins, (*ins).dst, res);
                changed = true;
                if (stats)
                    (*stats).foldedOps = (*stats).foldedOps + 1u;
                op = (*ins).op;
            }
        } else if (op >= (u8) VEX_OP_ADD && op <= (u8) VEX_OP_SHR) {
            bool isUnsig = false;
            if ((*ins).a < regCount && (*ins).b < regCount &&
                trimRegIsPlainInt(unit, meth, (*ins).dst, &isUnsig) &&
                trimRegIsPlainInt(unit, meth, (*ins).a, nullptr) &&
                trimRegIsPlainInt(unit, meth, (*ins).b, nullptr)) {
                bool aC = st[(*ins).a].hasConstI64;
                bool bC = st[(*ins).b].hasConstI64;
                i64 av = st[(*ins).a].constI64;
                i64 bv = st[(*ins).b].constI64;
                if (aC && bC) {
                    i64 folded = 0;
                    if (trimFoldIntBin(op, av, bv, isUnsig, &folded)) {
                        trimSetConstI64(ins, (*ins).dst, folded);
                        changed = true;
                        if (stats)
                            (*stats).foldedOps = (*stats).foldedOps + 1u;
                        op = (*ins).op;
                    }
                } else if ((*ins).a == (*ins).b && (op == (u8) VEX_OP_SUB || op == (u8) VEX_OP_BXOR)) {
                    trimSetConstI64(ins, (*ins).dst, 0);
                    changed = true;
                    if (stats)
                        (*stats).foldedOps = (*stats).foldedOps + 1u;
                    op = (*ins).op;
                } else if ((*ins).a == (*ins).b && (op == (u8) VEX_OP_BAND || op == (u8) VEX_OP_BOR)) {
                    trimSetMovOrNop(ins, (*ins).dst, (*ins).a);
                    changed = true;
                    if (stats)
                        (*stats).foldedOps = (*stats).foldedOps + 1u;
                    op = (*ins).op;
                } else if (bC) {
                    if ((op == (u8) VEX_OP_ADD || op == (u8) VEX_OP_SUB ||
                         op == (u8) VEX_OP_BOR || op == (u8) VEX_OP_BXOR ||
                         op == (u8) VEX_OP_SHL || op == (u8) VEX_OP_SHR) && bv == 0) {
                        trimSetMovOrNop(ins, (*ins).dst, (*ins).a);
                        changed = true;
                        if (stats)
                            (*stats).foldedOps = (*stats).foldedOps + 1u;
                        op = (*ins).op;
                    } else if ((op == (u8) VEX_OP_MUL || op == (u8) VEX_OP_DIV) && bv == 1) {
                        trimSetMovOrNop(ins, (*ins).dst, (*ins).a);
                        changed = true;
                        if (stats)
                            (*stats).foldedOps = (*stats).foldedOps + 1u;
                        op = (*ins).op;
                    } else if ((op == (u8) VEX_OP_MUL || op == (u8) VEX_OP_BAND) && bv == 0) {
                        trimSetConstI64(ins, (*ins).dst, 0);
                        changed = true;
                        if (stats)
                            (*stats).foldedOps = (*stats).foldedOps + 1u;
                        op = (*ins).op;
                    } else if (op == (u8) VEX_OP_BAND && bv == -1) {
                        trimSetMovOrNop(ins, (*ins).dst, (*ins).a);
                        changed = true;
                        if (stats)
                            (*stats).foldedOps = (*stats).foldedOps + 1u;
                        op = (*ins).op;
                    }
                } else if (aC) {
                    if ((op == (u8) VEX_OP_ADD || op == (u8) VEX_OP_BOR || op == (u8) VEX_OP_BXOR) && av == 0) {
                        trimSetMovOrNop(ins, (*ins).dst, (*ins).b);
                        changed = true;
                        if (stats)
                            (*stats).foldedOps = (*stats).foldedOps + 1u;
                        op = (*ins).op;
                    } else if (op == (u8) VEX_OP_MUL && av == 1) {
                        trimSetMovOrNop(ins, (*ins).dst, (*ins).b);
                        changed = true;
                        if (stats)
                            (*stats).foldedOps = (*stats).foldedOps + 1u;
                        op = (*ins).op;
                    } else if ((op == (u8) VEX_OP_MUL || op == (u8) VEX_OP_BAND) && av == 0) {
                        trimSetConstI64(ins, (*ins).dst, 0);
                        changed = true;
                        if (stats)
                            (*stats).foldedOps = (*stats).foldedOps + 1u;
                        op = (*ins).op;
                    }
                }
            }
        } else if (op >= (u8) VEX_OP_CMP_EQ && op <= (u8) VEX_OP_CMP_GTE) {
            bool isUnsig = false;
            if ((*ins).a < regCount && (*ins).b < regCount &&
                st[(*ins).a].hasConstI64 && st[(*ins).b].hasConstI64 &&
                trimRegIsPlainInt(unit, meth, (*ins).a, &isUnsig) &&
                trimRegIsPlainInt(unit, meth, (*ins).b, nullptr)) {
                u16 bres = 0u;
                if (trimFoldIntCmp(op, st[(*ins).a].constI64, st[(*ins).b].constI64, isUnsig, &bres)) {
                    trimSetConstBool(ins, (*ins).dst, bres);
                    changed = true;
                    if (stats)
                        (*stats).foldedOps = (*stats).foldedOps + 1u;
                    op = (*ins).op;
                }
            }
        }

        if (op == (u8) VEX_OP_JMP || op == (u8) VEX_OP_BR_IF_FALSE ||
            op == (u8) VEX_OP_RET || op == (u8) VEX_OP_RET_VOID ||
            op == (u8) VEX_OP_TRAP || op == (u8) VEX_OP_CALL_LOCAL ||
            op == (u8) VEX_OP_CALL_EXTERN || op == (u8) VEX_OP_CALL_CLASS ||
            op == (u8) VEX_OP_CALL_BUILTIN || op == (u8) VEX_OP_CALL_CAP ||
            op == (u8) VEX_OP_CALL_INDIRECT) {
            trimResetStates(st, regCount);
            continue;
        }

        if (trimOpWritesDst(op) && (*ins).dst < regCount) {
            u16 dst = (*ins).dst;
            bool srcHasI64 = false;
            i64 srcI64 = 0;
            bool srcHasBool = false;
            u16 srcBool = 0u;
            bool makeCopy = false;
            u16 copyFrom = 0u;

            if (op == (u8) VEX_OP_CONST_I64) {
                srcHasI64 = true;
                srcI64 = (*ins).imm;
            } else if (op == (u8) VEX_OP_CONST_BOOL) {
                srcHasBool = true;
                srcBool = (*ins).a ? 1u : 0u;
            } else if (op == (u8) VEX_OP_MOV && (*ins).a < regCount) {
                if (st[(*ins).a].hasConstI64) {
                    srcHasI64 = true;
                    srcI64 = st[(*ins).a].constI64;
                }
                if (st[(*ins).a].hasConstBool) {
                    srcHasBool = true;
                    srcBool = st[(*ins).a].constBool;
                }
                if (trimRegsCompatibleForCopy(meth, dst, (*ins).a)) {
                    makeCopy = true;
                    copyFrom = trimResolveCopy(st, regCount, (*ins).a);
                }
            }

            trimKillReg(st, regCount, dst);
            st[dst].hasConstI64 = srcHasI64;
            st[dst].constI64 = srcI64;
            st[dst].hasConstBool = srcHasBool;
            st[dst].constBool = srcBool;
            if (makeCopy && copyFrom != dst) {
                st[dst].hasCopy = true;
                st[dst].copySrc = copyFrom;
            }
        }
    }

    return changed;
}

/**
 * Eliminates jump-to-next-label, unreachable instructions after terminators, and unused labels.
 *
 * @param arena compiler arena for temporary label use bitmap
 * @param meth  method to rewrite in place
 * @param stats optional stats accumulator
 * @return true if at least one instruction changed
 */
static bool trimPassCfg(VexCompilerArena *arena, VexCompMethod *meth, VexCompTrimStats *stats)
{
    bool changed = false;
    u32 n = (*meth).instrCount;
    bool unreachable = false;
    u32 maxLbl = 0u;

    for (u32 k = 0u; k < n; k++) {
        VexCompInstr *ins = &(*meth).instrs[k];
        u8 op = (*ins).op;
        if (op == (u8) VEX_OP_NOP)
            continue;

        if (op == (u8) VEX_OP_LABEL) {
            unreachable = false;
            if ((u32) (*ins).dst >= maxLbl)
                maxLbl = (u32) (*ins).dst + 1u;
            continue;
        }

        if (unreachable) {
            memset(ins, 0, sizeof(VexCompInstr));
            (*ins).op = (u8) VEX_OP_NOP;
            changed = true;
            if (stats)
                (*stats).deadRemoved = (*stats).deadRemoved + 1u;
            continue;
        }

        if (op == (u8) VEX_OP_JMP) {
            u32 nextNonNop = k + 1u;
            while (nextNonNop < n && (*meth).instrs[nextNonNop].op == (u8) VEX_OP_NOP)
                nextNonNop = nextNonNop + 1u;

            if (nextNonNop < n &&
                (*meth).instrs[nextNonNop].op == (u8) VEX_OP_LABEL &&
                (*meth).instrs[nextNonNop].dst == (*ins).dst) {
                memset(ins, 0, sizeof(VexCompInstr));
                (*ins).op = (u8) VEX_OP_NOP;
                changed = true;
                if (stats)
                    (*stats).deadRemoved = (*stats).deadRemoved + 1u;
                continue;
            }

            if ((u32) (*ins).dst >= maxLbl)
                maxLbl = (u32) (*ins).dst + 1u;

            unreachable = true;
        } else if (op == (u8) VEX_OP_BR_IF_FALSE) {
            if ((u32) (*ins).dst >= maxLbl)
                maxLbl = (u32) (*ins).dst + 1u;
        } else if (op == (u8) VEX_OP_RET || op == (u8) VEX_OP_RET_VOID || op == (u8) VEX_OP_TRAP) {
            unreachable = true;
        }
    }

    if (maxLbl > 0u && maxLbl <= 65536u) {
        u8 *lblUsed = (u8 *) VexCompilerArena_alloc(arena, (bytes) maxLbl);
        if (lblUsed) {
            memset(lblUsed, 0, (bytes) maxLbl);
            for (u32 k = 0u; k < n; k++) {
                u8 op = (*meth).instrs[k].op;
                if ((op == (u8) VEX_OP_JMP || op == (u8) VEX_OP_BR_IF_FALSE) &&
                    (u32) (*meth).instrs[k].dst < maxLbl) {
                    lblUsed[(*meth).instrs[k].dst] = 1u;
                }
            }
            for (u32 k = 0u; k < n; k++) {
                if ((*meth).instrs[k].op == (u8) VEX_OP_LABEL &&
                    (u32) (*meth).instrs[k].dst < maxLbl &&
                    lblUsed[(*meth).instrs[k].dst] == 0u) {
                    memset(&(*meth).instrs[k], 0, sizeof(VexCompInstr));
                    (*meth).instrs[k].op = (u8) VEX_OP_NOP;
                    changed = true;
                    if (stats)
                        (*stats).deadRemoved = (*stats).deadRemoved + 1u;
                }
            }
        }
    }

    return changed;
}

/**
 * Eliminates pure instructions whose destination register has zero reads in the method.
 *
 * @param meth  method to rewrite in place
 * @param reads scratch array of length regCount
 * @param stats optional stats accumulator
 * @return true if at least one dead instruction was removed
 */
static bool trimPassDce(VexCompMethod *meth, u32 *reads, VexCompTrimStats *stats)
{
    u16 regCount = (*meth).regCount;
    if (!reads || regCount == 0u)
        return false;

    memset(reads, 0, (bytes) regCount * sizeof(u32));
    for (u32 k = 0u; k < (*meth).instrCount; k++)
        trimCountReads(&(*meth).instrs[k], reads, regCount);

    bool changed = false;
    for (u32 k = 0u; k < (*meth).instrCount; k++) {
        VexCompInstr *ins = &(*meth).instrs[k];
        if (!trimInstrIsPure(meth, ins))
            continue;

        if ((*ins).dst < regCount && reads[(*ins).dst] == 0u) {
            memset(ins, 0, sizeof(VexCompInstr));
            (*ins).op = (u8) VEX_OP_NOP;
            changed = true;
            if (stats)
                (*stats).deadRemoved = (*stats).deadRemoved + 1u;
        }
    }

    return changed;
}

/**
 * Compacts all NOP slots out of (*meth).instrs while keeping instrLines and instrCols aligned.
 *
 * @param meth method to compact in place
 */
static fn trimCompactNops(VexCompMethod *meth)
{
    u32 out = 0u;
    for (u32 k = 0u; k < (*meth).instrCount; k++) {
        if ((*meth).instrs[k].op == (u8) VEX_OP_NOP)
            continue;

        if (out != k) {
            (*meth).instrs[out] = (*meth).instrs[k];
            if ((*meth).instrLines)
                (*meth).instrLines[out] = (*meth).instrLines[k];
            if ((*meth).instrCols)
                (*meth).instrCols[out] = (*meth).instrCols[k];
        }
        out = out + 1u;
    }

    (*meth).instrCount = out;
}

/**
 * Runs multi-pass target-agnostic IR trimming on a single compacted method in place.
 *
 * @param arena compiler arena for temporary pass tables
 * @param unit  owning VexCompUnit (used for type-name lookup)
 * @param meth  compacted method to trim in place
 * @param stats optional statistics accumulator (may be nullptr)
 */
fn vex_compactor_trim_method(VexCompilerArena *arena,
                             readonly VexCompUnit *unit,
                             VexCompMethod *meth,
                             VexCompTrimStats *stats)
{
    if (!arena || !unit || !meth || (*meth).instrCount == 0u || (*meth).regCount == 0u)
        return;

    if (stats)
        (*stats).instrsBefore = (*stats).instrsBefore + (*meth).instrCount;

    VexTrimRegState *st = (VexTrimRegState *) VexCompilerArena_alloc(
        arena, (bytes) (*meth).regCount * sizeof(VexTrimRegState));
    u32 *reads = (u32 *) VexCompilerArena_alloc(
        arena, (bytes) (*meth).regCount * sizeof(u32));
    if (!st || !reads) {
        if (stats)
            (*stats).instrsAfter = (*stats).instrsAfter + (*meth).instrCount;
        return;
    }

    for (u32 iter = 0u; iter < 4u; iter++) {
        bool c1 = trimPassFoldAndProp(unit, meth, st, stats);
        bool c2 = trimPassCfg(arena, meth, stats);
        bool c3 = trimPassDce(meth, reads, stats);
        if (!c1 && !c2 && !c3)
            break;
    }

    trimCompactNops(meth);

    if (stats)
        (*stats).instrsAfter = (*stats).instrsAfter + (*meth).instrCount;
}

/**
 * Runs multi-pass target-agnostic IR trimming across every method in a VexCompUnit.
 *
 * @param arena compiler arena for temporary pass tables
 * @param unit  compacted unit whose methods will be trimmed in place
 * @param stats optional statistics accumulator (may be nullptr)
 */
fn vex_compactor_trim_unit(VexCompilerArena *arena,
                           VexCompUnit *unit,
                           VexCompTrimStats *stats)
{
    if (!arena || !unit)
        return;

    for (u32 m = 0u; m < (*unit).methodCount; m++)
        vex_compactor_trim_method(arena, unit, &(*unit).methods[m], stats);
}
