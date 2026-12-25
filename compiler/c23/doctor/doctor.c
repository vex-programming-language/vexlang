#include "doctor/doctor.h"
#include "instance/instance.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static VexInterval VexDoctor_joinInterval(VexInterval a, VexInterval b, bool widen,
                                          i64 typeLo, i64 typeHi)
{
    if (!a.hasRange || !b.hasRange) {
        return VexDoctor_intervalUnknown();
    }
    i64 lo = a.lo < b.lo ? a.lo : b.lo;
    i64 hi = a.hi > b.hi ? a.hi : b.hi;
    if (widen) {
        if (b.lo < a.lo) { lo = typeLo; }
        if (b.hi > a.hi) { hi = typeHi; }
    }
    return VexDoctor_intervalRange(lo, hi);
}

fn VexDoctor_initState(VexCompilerArena *arena, VexDocState *st, bytes slotCount)
{
    bytes words = slotCount > 0u ? (slotCount + 63u) / 64u : 0u;
    (*st).aliasWords = words;
    (*st).live = slotCount > 0u
                     ? (VexLiveness*) VexCompilerArena_alloc(arena, slotCount * sizeof(VexLiveness))
                     : nullptr;
    (*st).nullSt = slotCount > 0u
                       ? (VexNullState*) VexCompilerArena_alloc(arena, slotCount * sizeof(VexNullState))
                       : nullptr;
    (*st).closeSt = slotCount > 0u
                        ? (VexCloseState*) VexCompilerArena_alloc(arena, slotCount * sizeof(VexCloseState))
                        : nullptr;
    (*st).closeLine = slotCount > 0u
                          ? (u32*) VexCompilerArena_alloc(arena, slotCount * sizeof(u32))
                          : nullptr;
    (*st).aliasBits = (slotCount > 0u && words > 0u)
                          ? (u64*) VexCompilerArena_alloc(arena, slotCount * words * sizeof(u64))
                          : nullptr;
    if ((*st).aliasBits) {
        memset((*st).aliasBits, 0, slotCount * words * sizeof(u64));
    }
    (*st).mustAliasBits = (slotCount > 0u && words > 0u)
                              ? (u64*) VexCompilerArena_alloc(arena, slotCount * words * sizeof(u64))
                              : nullptr;
    if ((*st).mustAliasBits) {
        memset((*st).mustAliasBits, 0, slotCount * words * sizeof(u64));
    }
    (*st).ownsHandle = slotCount > 0u
                           ? (u8*) VexCompilerArena_alloc(arena, slotCount * sizeof(u8))
                           : nullptr;
    (*st).borrowsLocal = slotCount > 0u
                             ? (u8*) VexCompilerArena_alloc(arena, slotCount * sizeof(u8))
                             : nullptr;
    (*st).deconLine = slotCount > 0u
                          ? (u32*) VexCompilerArena_alloc(arena, slotCount * sizeof(u32))
                          : nullptr;
    (*st).unreadStore = slotCount > 0u
                            ? (u8*) VexCompilerArena_alloc(arena, slotCount * sizeof(u8))
                            : nullptr;
    (*st).escaped = slotCount > 0u
                        ? (u8*) VexCompilerArena_alloc(arena, slotCount * sizeof(u8))
                        : nullptr;
    (*st).paramModified = slotCount > 0u
                              ? (u8*) VexCompilerArena_alloc(arena, slotCount * sizeof(u8))
                              : nullptr;
    (*st).ival = slotCount > 0u
                     ? (VexInterval*) VexCompilerArena_alloc(arena, slotCount * sizeof(VexInterval))
                     : nullptr;
    (*st).sliceLen = slotCount > 0u
                         ? (VexInterval*) VexCompilerArena_alloc(arena, slotCount * sizeof(VexInterval))
                         : nullptr;
    (*st).rangeStart = slotCount > 0u
                           ? (VexInterval*) VexCompilerArena_alloc(arena, slotCount * sizeof(VexInterval))
                           : nullptr;
    (*st).rangeEnd = slotCount > 0u
                         ? (VexInterval*) VexCompilerArena_alloc(arena, slotCount * sizeof(VexInterval))
                         : nullptr;
    (*st).nonZero = slotCount > 0u
                        ? (u8*) VexCompilerArena_alloc(arena, slotCount * sizeof(u8))
                        : nullptr;
    (*st).burned = slotCount > 0u
                       ? (u8*) VexCompilerArena_alloc(arena, slotCount * sizeof(u8))
                       : nullptr;
    (*st).relCount = 0u;
    (*st).sumRelCount = 0u;
    (*st).scaleRelCount = 0u;
    (*st).affineCount = 0u;
    (*st).divLenRelCount = 0u;
    (*st).reachable = false;
    for (bytes i = 0u; i < slotCount; i++) {
        (*st).live[i] = VEX_LIVENESS_UNINIT;
        (*st).nullSt[i] = VEX_NULL_NON_NULL;
        (*st).closeSt[i] = VEX_CLOSE_UNINIT;
        (*st).closeLine[i] = 0u;
        VexDoctor_aliasSetBit((*st).aliasBits, words, i, i);
        VexDoctor_aliasSetBit((*st).mustAliasBits, words, i, i);
        (*st).ownsHandle[i] = 0u;
        (*st).borrowsLocal[i] = 0u;
        (*st).deconLine[i] = 0u;
        (*st).unreadStore[i] = 0u;
        (*st).escaped[i] = 0u;
        (*st).paramModified[i] = 0u;
        (*st).ival[i] = VexDoctor_intervalUnknown();
        (*st).sliceLen[i] = VexDoctor_intervalUnknown();
        (*st).rangeStart[i] = VexDoctor_intervalUnknown();
        (*st).rangeEnd[i] = VexDoctor_intervalUnknown();
        (*st).nonZero[i] = 0u;
        (*st).burned[i] = 0u;
    }
}

fn VexDoctor_copyState(VexDocState *dst, readonly VexDocState *src, bytes slotCount)
{
    (*dst).reachable = (*src).reachable;
    (*dst).aliasWords = (*src).aliasWords;
    (*dst).relCount = (*src).relCount;
    if ((*src).relCount > 0u) {
        memcpy((*dst).rels, (*src).rels, (*src).relCount * sizeof(VexRelFact));
    }
    (*dst).sumRelCount = (*src).sumRelCount;
    if ((*src).sumRelCount > 0u) {
        memcpy((*dst).sumRels, (*src).sumRels, (*src).sumRelCount * sizeof(VexSumRelFact));
    }
    (*dst).scaleRelCount = (*src).scaleRelCount;
    if ((*src).scaleRelCount > 0u) {
        memcpy((*dst).scaleRels, (*src).scaleRels, (*src).scaleRelCount * sizeof(VexScaleRelFact));
    }
    (*dst).affineCount = (*src).affineCount;
    if ((*src).affineCount > 0u) {
        memcpy((*dst).affines, (*src).affines, (*src).affineCount * sizeof(VexAffineFact));
    }
    (*dst).divLenRelCount = (*src).divLenRelCount;
    if ((*src).divLenRelCount > 0u) {
        memcpy((*dst).divLenRels, (*src).divLenRels, (*src).divLenRelCount * sizeof(VexDivLenFact));
    }
    if (slotCount > 0u) {
        memcpy((*dst).live, (*src).live, slotCount * sizeof(VexLiveness));
        memcpy((*dst).nullSt, (*src).nullSt, slotCount * sizeof(VexNullState));
        memcpy((*dst).closeSt, (*src).closeSt, slotCount * sizeof(VexCloseState));
        memcpy((*dst).closeLine, (*src).closeLine, slotCount * sizeof(u32));
        memcpy((*dst).burned, (*src).burned, slotCount * sizeof(u8));
        if ((*dst).aliasBits && (*src).aliasBits && (*src).aliasWords > 0u) {
            memcpy((*dst).aliasBits, (*src).aliasBits, slotCount * (*src).aliasWords * sizeof(u64));
        }
        if ((*dst).mustAliasBits && (*src).mustAliasBits && (*src).aliasWords > 0u) {
            memcpy((*dst).mustAliasBits, (*src).mustAliasBits, slotCount * (*src).aliasWords * sizeof(u64));
        }
        memcpy((*dst).ownsHandle, (*src).ownsHandle, slotCount * sizeof(u8));
        memcpy((*dst).borrowsLocal, (*src).borrowsLocal, slotCount * sizeof(u8));
        memcpy((*dst).deconLine, (*src).deconLine, slotCount * sizeof(u32));
        memcpy((*dst).unreadStore, (*src).unreadStore, slotCount * sizeof(u8));
        memcpy((*dst).escaped, (*src).escaped, slotCount * sizeof(u8));
        memcpy((*dst).paramModified, (*src).paramModified, slotCount * sizeof(u8));
        memcpy((*dst).ival, (*src).ival, slotCount * sizeof(VexInterval));
        memcpy((*dst).sliceLen, (*src).sliceLen, slotCount * sizeof(VexInterval));
        memcpy((*dst).rangeStart, (*src).rangeStart, slotCount * sizeof(VexInterval));
        memcpy((*dst).rangeEnd, (*src).rangeEnd, slotCount * sizeof(VexInterval));
        memcpy((*dst).nonZero, (*src).nonZero, slotCount * sizeof(u8));
    }
}

static bool VexDoctor_joinInto(readonly VexDocMethodCtx *mc, VexDocState *dst,
                               readonly VexDocState *incoming, bytes slotCount, bool widen)
{
    if (!(*incoming).reachable) {
        return false;
    }
    if (!(*dst).reachable) {
        VexDoctor_copyState(dst, incoming, slotCount);
        return true;
    }
    bool changed = false;
    u32 outRel = 0u;
    for (u32 i = 0u; i < (*dst).relCount; i++) {
        bool found = false;
        VexRelKind joinedKind = (*dst).rels[i].kind;
        for (u32 j = 0u; j < (*incoming).relCount; j++) {
            if ((*dst).rels[i].lhsSlot == (*incoming).rels[j].lhsSlot &&
                (*dst).rels[i].rhsSlot == (*incoming).rels[j].rhsSlot &&
                (*dst).rels[i].offset == (*incoming).rels[j].offset) {
                VexRelKind dk = (*dst).rels[i].kind;
                VexRelKind ik = (*incoming).rels[j].kind;
                if (dk == ik) {
                    found = true;
                    joinedKind = dk;
                    break;
                }
                bool dLen = (dk == VEX_REL_EQ_LEN || dk == VEX_REL_LT_LEN || dk == VEX_REL_LE_LEN);
                bool iLen = (ik == VEX_REL_EQ_LEN || ik == VEX_REL_LT_LEN || ik == VEX_REL_LE_LEN);
                if (dLen && iLen) {
                    found = true;
                    joinedKind = VEX_REL_LE_LEN;
                    break;
                }
                bool dSlot = (dk == VEX_REL_LT_SLOT || dk == VEX_REL_LE_SLOT);
                bool iSlot = (ik == VEX_REL_LT_SLOT || ik == VEX_REL_LE_SLOT);
                if (dSlot && iSlot) {
                    found = true;
                    joinedKind = VEX_REL_LE_SLOT;
                    break;
                }
            }
        }
        if (found) {
            if (joinedKind != (*dst).rels[i].kind) {
                (*dst).rels[i].kind = joinedKind;
                changed = true;
            }
            if (outRel != i) {
                (*dst).rels[outRel] = (*dst).rels[i];
            }
            outRel = outRel + 1u;
        }
    }
    if (outRel != (*dst).relCount) {
        (*dst).relCount = outRel;
        changed = true;
    }
    u32 outSumRel = 0u;
    for (u32 i = 0u; i < (*dst).sumRelCount; i++) {
        bool found = false;
        for (u32 j = 0u; j < (*incoming).sumRelCount; j++) {
            if ((*dst).sumRels[i].slotA == (*incoming).sumRels[j].slotA &&
                (*dst).sumRels[i].slotB == (*incoming).sumRels[j].slotB &&
                (*dst).sumRels[i].arrSlot == (*incoming).sumRels[j].arrSlot &&
                (*dst).sumRels[i].offset == (*incoming).sumRels[j].offset &&
                (*dst).sumRels[i].isLe == (*incoming).sumRels[j].isLe) {
                found = true;
                break;
            }
        }
        if (found) {
            if (outSumRel != i) {
                (*dst).sumRels[outSumRel] = (*dst).sumRels[i];
            }
            outSumRel = outSumRel + 1u;
        }
    }
    if (outSumRel != (*dst).sumRelCount) {
        (*dst).sumRelCount = outSumRel;
        changed = true;
    }
    u32 outScaleRel = 0u;
    for (u32 i = 0u; i < (*dst).scaleRelCount; i++) {
        bool found = false;
        i64 minSc = (*dst).scaleRels[i].scale;
        for (u32 j = 0u; j < (*incoming).scaleRelCount; j++) {
            if ((*dst).scaleRels[i].dstArrSlot == (*incoming).scaleRels[j].dstArrSlot &&
                (*dst).scaleRels[i].srcArrSlot == (*incoming).scaleRels[j].srcArrSlot) {
                found = true;
                if ((*incoming).scaleRels[j].scale < minSc) {
                    minSc = (*incoming).scaleRels[j].scale;
                }
                break;
            }
        }
        if (found) {
            if (minSc != (*dst).scaleRels[i].scale) {
                (*dst).scaleRels[i].scale = minSc;
                changed = true;
            }
            if (outScaleRel != i) {
                (*dst).scaleRels[outScaleRel] = (*dst).scaleRels[i];
            }
            outScaleRel = outScaleRel + 1u;
        }
    }
    if (outScaleRel != (*dst).scaleRelCount) {
        (*dst).scaleRelCount = outScaleRel;
        changed = true;
    }
    u32 outAff = 0u;
    for (u32 i = 0u; i < (*dst).affineCount; i++) {
        bool found = false;
        for (u32 j = 0u; j < (*incoming).affineCount; j++) {
            if ((*dst).affines[i].slot == (*incoming).affines[j].slot &&
                (*dst).affines[i].baseSlot == (*incoming).affines[j].baseSlot &&
                (*dst).affines[i].scale == (*incoming).affines[j].scale &&
                (*dst).affines[i].offset == (*incoming).affines[j].offset) {
                found = true;
                break;
            }
        }
        if (found) {
            if (outAff != i) {
                (*dst).affines[outAff] = (*dst).affines[i];
            }
            outAff = outAff + 1u;
        }
    }
    if (outAff != (*dst).affineCount) {
        (*dst).affineCount = outAff;
        changed = true;
    }
    u32 outDiv = 0u;
    for (u32 i = 0u; i < (*dst).divLenRelCount; i++) {
        bool found = false;
        i64 minSc = (*dst).divLenRels[i].scale;
        for (u32 j = 0u; j < (*incoming).divLenRelCount; j++) {
            if ((*dst).divLenRels[i].slot == (*incoming).divLenRels[j].slot &&
                (*dst).divLenRels[i].arrSlot == (*incoming).divLenRels[j].arrSlot &&
                (*dst).divLenRels[i].strictLt == (*incoming).divLenRels[j].strictLt) {
                found = true;
                if ((*incoming).divLenRels[j].scale < minSc) {
                    minSc = (*incoming).divLenRels[j].scale;
                }
                break;
            }
        }
        if (found) {
            if (minSc != (*dst).divLenRels[i].scale) {
                (*dst).divLenRels[i].scale = minSc;
                changed = true;
            }
            if (outDiv != i) {
                (*dst).divLenRels[outDiv] = (*dst).divLenRels[i];
            }
            outDiv = outDiv + 1u;
        }
    }
    if (outDiv != (*dst).divLenRelCount) {
        (*dst).divLenRelCount = outDiv;
        changed = true;
    }
    for (bytes i = 0u; i < slotCount; i++) {
        VexLiveness jl = VexDoctor_joinLiveness((*dst).live[i], (*incoming).live[i]);
        if (jl != (*dst).live[i]) {
            (*dst).live[i] = jl;
            changed = true;
        }
        VexNullState jn = VexDoctor_joinNull((*dst).nullSt[i], (*incoming).nullSt[i]);
        if (jn != (*dst).nullSt[i]) {
            (*dst).nullSt[i] = jn;
            changed = true;
        }
        VexCloseState jc = VexDoctor_joinClose((*dst).closeSt[i], (*incoming).closeSt[i]);
        if (jc != (*dst).closeSt[i]) {
            (*dst).closeSt[i] = jc;
            changed = true;
        }
        if ((*dst).closeLine[i] == 0u && (*incoming).closeLine[i] != 0u) {
            (*dst).closeLine[i] = (*incoming).closeLine[i];
            changed = true;
        }
        bytes words = (*dst).aliasWords;
        for (bytes w = 0u; w < words; w++) {
            bytes off = i * words + w;
            if (((*incoming).aliasBits[off] & ~(*dst).aliasBits[off]) != 0ULL) {
                changed = true;
                break;
            }
        }
        VexDoctor_aliasOrRow((*dst).aliasBits, (*incoming).aliasBits, words, i);
        if ((*dst).mustAliasBits && (*incoming).mustAliasBits) {
            for (bytes w = 0u; w < words; w++) {
                bytes off = i * words + w;
                u64 joined = (*dst).mustAliasBits[off] & (*incoming).mustAliasBits[off];
                if (joined != (*dst).mustAliasBits[off]) {
                    (*dst).mustAliasBits[off] = joined;
                    changed = true;
                }
            }
            VexDoctor_aliasSetBit((*dst).mustAliasBits, words, i, i);
        }
        u8 jown = ((*dst).ownsHandle[i] != 0u || (*incoming).ownsHandle[i] != 0u) ? 1u : 0u;
        if (jown != (*dst).ownsHandle[i]) {
            (*dst).ownsHandle[i] = jown;
            changed = true;
        }
        u8 jnz = ((*dst).nonZero[i] != 0u && (*incoming).nonZero[i] != 0u) ? 1u : 0u;
        if (jnz != (*dst).nonZero[i]) {
            (*dst).nonZero[i] = jnz;
            changed = true;
        }
        u8 jburn = ((*dst).burned[i] != 0u || (*incoming).burned[i] != 0u) ? 1u : 0u;
        if (jburn != (*dst).burned[i]) {
            (*dst).burned[i] = jburn;
            changed = true;
        }
        u8 jb = ((*dst).borrowsLocal[i] != 0u || (*incoming).borrowsLocal[i] != 0u) ? 1u : 0u;
        if (jb != (*dst).borrowsLocal[i]) {
            (*dst).borrowsLocal[i] = jb;
            changed = true;
        }
        u8 ju = ((*dst).unreadStore[i] != 0u && (*incoming).unreadStore[i] != 0u) ? 1u : 0u;
        if (ju != (*dst).unreadStore[i]) {
            (*dst).unreadStore[i] = ju;
            changed = true;
        }
        u8 je = ((*dst).escaped[i] != 0u || (*incoming).escaped[i] != 0u) ? 1u : 0u;
        if (je != (*dst).escaped[i]) {
            (*dst).escaped[i] = je;
            changed = true;
        }
        u8 jpm = ((*dst).paramModified[i] != 0u || (*incoming).paramModified[i] != 0u) ? 1u : 0u;
        if (jpm != (*dst).paramModified[i]) {
            (*dst).paramModified[i] = jpm;
            changed = true;
        }
        if ((*dst).deconLine[i] == 0u && (*incoming).deconLine[i] != 0u) {
            (*dst).deconLine[i] = (*incoming).deconLine[i];
            changed = true;
        }
        VexInterval ji = VexDoctor_joinInterval((*dst).ival[i], (*incoming).ival[i], widen,
                                                (*mc).slots[i].typeLo, (*mc).slots[i].typeHi);
        if (ji.hasRange != (*dst).ival[i].hasRange || ji.lo != (*dst).ival[i].lo || ji.hi != (*dst).ival[i].hi) {
            (*dst).ival[i] = ji;
            changed = true;
        }
        VexInterval js = VexDoctor_joinInterval((*dst).sliceLen[i], (*incoming).sliceLen[i], widen, 0LL, LLONG_MAX);
        if (js.hasRange != (*dst).sliceLen[i].hasRange || js.lo != (*dst).sliceLen[i].lo || js.hi != (*dst).sliceLen[i].hi) {
            (*dst).sliceLen[i] = js;
            changed = true;
        }
        VexInterval jrs = VexDoctor_joinInterval((*dst).rangeStart[i], (*incoming).rangeStart[i], widen, LLONG_MIN, LLONG_MAX);
        if (jrs.hasRange != (*dst).rangeStart[i].hasRange || jrs.lo != (*dst).rangeStart[i].lo || jrs.hi != (*dst).rangeStart[i].hi) {
            (*dst).rangeStart[i] = jrs;
            changed = true;
        }
        VexInterval jre = VexDoctor_joinInterval((*dst).rangeEnd[i], (*incoming).rangeEnd[i], widen, LLONG_MIN, LLONG_MAX);
        if (jre.hasRange != (*dst).rangeEnd[i].hasRange || jre.lo != (*dst).rangeEnd[i].lo || jre.hi != (*dst).rangeEnd[i].hi) {
            (*dst).rangeEnd[i] = jre;
            changed = true;
        }
    }
    return changed;
}

static bool VexDoctor_analyzeMethod(readonly VexOverseer *ov, readonly VexFile *f,
                                    readonly VexMethod *meth, VexMirProgram *mir,
                                    VexDocBoundTable *boundTable,
                                    VexMethodBoundSummary *curSummary,
                                    bool inferringBounds,
                                    bool *outSummaryChanged)
{
    VexDocMethodCtx mc;
    memset(&mc, 0, sizeof(VexDocMethodCtx));
    mc.ov = ov;
    mc.arena = (*ov).arena;
    mc.file = f;
    mc.method = meth;
    mc.mir = mir;
    mc.boundTable = boundTable;
    mc.curSummary = curSummary;
    mc.inferringBounds = false;

    u16 nonSelfIdx = 0u;
    for (bytes p = 0u; p < (*meth).paramCount; p++) {
        if ((*meth).params[p].name.len > 0u) {
            VexStr pty = (*meth).params[p].typeName;
            bool psl = (*meth).params[p].isSlice;
            if ((*meth).params[p].isVariadic) {
                if ((*meth).params[p].isFnParam) {
                    pty = VexStr_fromC("u64");
                } else if (pty.len == 0u) {
                    pty = VexStr_fromC("string");
                }
                psl = true;
            }
            bytes pidx = VexDoctor_addSlot(&mc, (*meth).params[p].name, pty, psl,
                                           false, (*meth).params[p].isNotNull, false);
            mc.slots[pidx].isParam = true;
            if (!(*meth).params[p].isSelf) {
                mc.slots[pidx].nonSelfParamIdx = nonSelfIdx;
                nonSelfIdx = (u16) (nonSelfIdx + 1u);
            }
            if ((*meth).params[p].isBounded) {
                mc.slots[pidx].isBounded = true;
                if (!inferringBounds) {
                    if (!(mc.slots[pidx].isSlice || mc.slots[pidx].isString)) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (*meth).params[p].line, 1u,
                                "%s:%u:1: error: [ANNOT] #bounded is only valid on slice or string parameters (found '%.*s')\n",
                                (*f).filename, (*meth).params[p].line,
                                (i32) pty.len, pty.data ? pty.data : "");
                        mc.hadError = true;
                    } else if ((*meth).isExport) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (*meth).params[p].line, 1u,
                                "%s:%u:1: error: [ANNOT] #bounded cannot be used on #export method '%.*s' (external callers cannot be verified)\n",
                                (*f).filename, (*meth).params[p].line,
                                (i32) (*meth).name.len, (*meth).name.data);
                        mc.hadError = true;
                    }
                }
            }
            if ((*meth).params[p].isNonZero) {
                mc.slots[pidx].isNonZero = true;
                if (!inferringBounds && !mc.slots[pidx].isInt) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (*meth).params[p].line, 1u,
                            "%s:%u:1: error: [ANNOT] #nonzero is only valid on integer types (found '%.*s')\n",
                            (*f).filename, (*meth).params[p].line,
                            (i32) pty.len, pty.data ? pty.data : "");
                    mc.hadError = true;
                }
            }
            if ((*meth).params[p].isAbsolute) {
                mc.slots[pidx].isAbsolute = true;
                if (!mc.slots[pidx].isInt) {
                    if (!inferringBounds) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (*meth).params[p].line, 1u,
                                "%s:%u:1: error: [ANNOT] #absolute is only valid on integer types (found '%.*s')\n",
                                (*f).filename, (*meth).params[p].line,
                                (i32) pty.len, pty.data ? pty.data : "");
                        mc.hadError = true;
                    }
                } else if (mc.slots[pidx].isUnsigned) {
                    if (!inferringBounds) {
                        vex_diag_emit_raw(VEX_DIAG_WARN, (*f).filename, (*meth).params[p].line, 1u,
                                "%s:%u:1: warning [W-ANNOT-001]: redundant #absolute on unsigned type '%.*s' (already non-negative)\n",
                                (*f).filename, (*meth).params[p].line,
                                (i32) pty.len, pty.data ? pty.data : "");
                    }
                } else if (mc.slots[pidx].typeLo < 0LL) {
                    mc.slots[pidx].typeLo = 0LL;
                }
            }
        } else if (!(*meth).params[p].isSelf) {
            nonSelfIdx = (u16) (nonSelfIdx + 1u);
        }
    }
    mc.nonSelfParamCount = (bytes) nonSelfIdx;
    if (!inferringBounds && ((*meth).isNonZero || (*meth).isAbsolute)) {
        VexStr rty = (*meth).returnType;
        i64 retLo = 0LL;
        i64 retHi = 0LL;
        bool retIsInt = !(*meth).returnIsSlice && Primitive_intBounds(rty, &retLo, &retHi);
        if ((*meth).isNonZero && !retIsInt) {
            vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (*meth).line, 1u,
                              "%s:%u:1: error: [ANNOT] #nonzero is only valid on integer return types (found '%.*s%s')\n",
                              (*f).filename, (*meth).line,
                              (i32) rty.len, rty.data ? rty.data : "fn",
                              (*meth).returnIsSlice ? "[]" : "");
            mc.hadError = true;
        }
        if ((*meth).isAbsolute) {
            if (!retIsInt) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (*meth).line, 1u,
                                  "%s:%u:1: error: [ANNOT] #absolute is only valid on integer return types (found '%.*s%s')\n",
                                  (*f).filename, (*meth).line,
                                  (i32) rty.len, rty.data ? rty.data : "fn",
                                  (*meth).returnIsSlice ? "[]" : "");
                mc.hadError = true;
            } else if (vex_prim_is_unsigned(rty)) {
                vex_diag_emit_raw(VEX_DIAG_WARN, (*f).filename, (*meth).line, 1u,
                                  "%s:%u:1: warning [W-ANNOT-001]: redundant #absolute on unsigned return type '%.*s' (already non-negative)\n",
                                  (*f).filename, (*meth).line,
                                  (i32) rty.len, rty.data ? rty.data : "");
            }
        }
    }
    if (mc.nonSelfParamCount > 0u) {
        mc.paramUsedBounded = (u8*) VexCompilerArena_alloc((*ov).arena, mc.nonSelfParamCount * sizeof(u8));
        memset(mc.paramUsedBounded, 0, mc.nonSelfParamCount * sizeof(u8));
    }
    VexDoctor_collectSlotsStmts(&mc, (*meth).body, (*meth).bodyCount);
    mc.aliasWords = mc.slotCount > 0u ? (mc.slotCount + 63u) / 64u : 0u;
    if (mc.slotCount > 0u) {
        mc.leakedWarned = (u8*) VexCompilerArena_alloc((*ov).arena, mc.slotCount * sizeof(u8));
        memset(mc.leakedWarned, 0, mc.slotCount * sizeof(u8));
        mc.unclosedErr = (u8*) VexCompilerArena_alloc((*ov).arena, mc.slotCount * sizeof(u8));
        memset(mc.unclosedErr, 0, mc.slotCount * sizeof(u8));
    }

    VexCfg cfg = VexDoctor_buildCfg((*ov).arena, (*meth).body, (*meth).bodyCount);
    if (mir) {
        mc.mirMethod = vex_mir_add_method(mir, f, meth, cfg);
    }
    VexDocState *inStates = (VexDocState*) VexCompilerArena_alloc(
        (*ov).arena, cfg.blockCount * sizeof(VexDocState));
    for (bytes b = 0u; b < cfg.blockCount; b++) {
        VexDoctor_initState((*ov).arena, &inStates[b], mc.slotCount);
    }

    inStates[cfg.entryBlock].reachable = true;
    for (bytes s = 0u; s < mc.slotCount; s++) {
        if (mc.slots[s].isParam || mc.slots[s].isSelfField) {
            inStates[cfg.entryBlock].live[s] = VEX_LIVENESS_ALIVE;
            inStates[cfg.entryBlock].nullSt[s] =
                (mc.slots[s].isMaybe || mc.slots[s].isTry) ? VEX_NULL_MAYBE_NULL : VEX_NULL_NON_NULL;
            if (mc.slots[s].isInt) {
                if (mc.slots[s].isNonZero) {
                    inStates[cfg.entryBlock].nonZero[s] = 1u;
                }
                if (mc.slots[s].isAbsolute) {
                    i64 lo = mc.slots[s].isNonZero ? 1LL : 0LL;
                    inStates[cfg.entryBlock].ival[s] = VexDoctor_intervalRange(lo, mc.slots[s].typeHi);
                }
            }
        }
    }

    VexDocState work;
    VexDoctor_initState((*ov).arena, &work, mc.slotCount);
    VexDocState edgeWork;
    VexDoctor_initState((*ov).arena, &edgeWork, mc.slotCount);

    bool changed = true;
    u32 maxIters = (u32) (cfg.blockCount * 4u + 8u);
    for (u32 iter = 0u; changed && iter < maxIters; iter++) {
        changed = false;
        for (bytes b = 0u; b < cfg.blockCount; b++) {
            if (!inStates[b].reachable) {
                continue;
            }
            VexDoctor_copyState(&work, &inStates[b], mc.slotCount);
            readonly VexCfgBlock *blk = &cfg.blocks[b];
            for (bytes si = 0u; si < (*blk).stmtCount; si++) {
                VexDoctor_transferStmt(&mc, &work, (*blk).stmts[si], false);
            }
            if ((*blk).hasBranchCond && (*blk).branchCond) {
                VexDoctor_markExprReads(&mc, &work, (*blk).branchCond, false);
            }
            if ((*blk).stepExpr) {
                VexDoctor_markExprReads(&mc, &work, (*blk).stepExpr, false);
            }
            if ((*blk).stepExpr) {
                readonly VexExpr *stepOp = nullptr;
                VexTokenKind stepTok = VEX_TOK_EOF;
                if ((*(*blk).stepExpr).kind == VEX_EXPR_POSTFIX) {
                    stepOp = (*(*blk).stepExpr).as.postfix.operand;
                    stepTok = (*(*blk).stepExpr).as.postfix.op;
                } else if ((*(*blk).stepExpr).kind == VEX_EXPR_UNARY &&
                           ((*(*blk).stepExpr).as.unary.op == VEX_TOK_PLUS_PLUS ||
                            (*(*blk).stepExpr).as.unary.op == VEX_TOK_MINUS_MINUS)) {
                    stepOp = (*(*blk).stepExpr).as.unary.operand;
                    stepTok = (*(*blk).stepExpr).as.unary.op;
                }
                if (stepOp && (*stepOp).kind == VEX_EXPR_IDENT) {
                    bytes idx = VexDoctor_findSlot(&mc, (*stepOp).as.lit, false);
                    if (idx != (bytes) -1 && mc.slots[idx].isInt) {
                        work.paramModified[idx] = 1u;
                        VexDoctor_invalidateSlot(&work, idx);
                        if (work.ival[idx].hasRange) {
                            if (stepTok == VEX_TOK_PLUS_PLUS && work.ival[idx].hi < LLONG_MAX) {
                                work.ival[idx].lo = work.ival[idx].lo + 1LL;
                                work.ival[idx].hi = work.ival[idx].hi + 1LL;
                            } else if (stepTok == VEX_TOK_MINUS_MINUS && work.ival[idx].lo > LLONG_MIN) {
                                work.ival[idx].lo = work.ival[idx].lo - 1LL;
                                work.ival[idx].hi = work.ival[idx].hi - 1LL;
                            }
                            if (work.ival[idx].lo > 0LL || work.ival[idx].hi < 0LL) {
                                work.nonZero[idx] = 1u;
                            }
                        }
                    }
                }
            }
            for (bytes ei = 0u; ei < (*blk).edgeCount; ei++) {
                u32 tgt = (*blk).edges[ei].targetBlock;
                bool isBackEdge = (*blk).edges[ei].kind == VEX_EDGE_CONTINUE;
                VexDoctor_copyState(&edgeWork, &work, mc.slotCount);
                if ((*blk).edgeCount > 1u) {
                    for (bytes us = 0u; us < mc.slotCount; us++) {
                        edgeWork.unreadStore[us] = 0u;
                    }
                }
                if ((*blk).hasBranchCond) {
                    if (tgt == (*blk).trueTarget) {
                        VexDoctor_refineNullBranch(&mc, &edgeWork, (*blk).branchCond, true);
                    } else if (tgt == (*blk).falseTarget) {
                        VexDoctor_refineNullBranch(&mc, &edgeWork, (*blk).branchCond, false);
                    }
                }
                if (VexDoctor_joinInto(&mc, &inStates[tgt], &edgeWork, mc.slotCount, isBackEdge)) {
                    changed = true;
                }
            }
        }
    }

    mc.inferringBounds = inferringBounds;
    bool emitDiag = !inferringBounds;
    for (bytes b = 0u; b < cfg.blockCount; b++) {
        if (!inStates[b].reachable) {
            continue;
        }
        mc.curBlockId = (u32) b;
        VexDoctor_copyState(&work, &inStates[b], mc.slotCount);
        readonly VexCfgBlock *blk = &cfg.blocks[b];
        for (bytes si = 0u; si < (*blk).stmtCount; si++) {
            VexDoctor_transferStmt(&mc, &work, (*blk).stmts[si], emitDiag);
        }
        if ((*blk).hasBranchCond && (*blk).branchCond) {
            if (emitDiag) {
                VexStr secName;
                memset(&secName, 0, sizeof(secName));
                if (VexDoctor_exprHasSecureSlot(&mc, (*blk).branchCond, &secName)) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (*(*blk).branchCond).line, (*(*blk).branchCond).col,
                                      "%s:%u:%u: error: [SECURE-TIMING]: secret-dependent branch on secure<T> variable '%.*s' creates a timing side channel\n",
                                      (*f).filename, (*(*blk).branchCond).line, (*(*blk).branchCond).col,
                                      (i32) secName.len, secName.data);
                    mc.hadError = true;
                }
            }
            VexDoctor_checkExprUse(&mc, &work, (*blk).branchCond, emitDiag);
            VexDoctor_markExprReads(&mc, &work, (*blk).branchCond, false);
        }
        if ((*blk).stepExpr) {
            VexDoctor_checkExprUse(&mc, &work, (*blk).stepExpr, emitDiag);
            VexDoctor_markExprReads(&mc, &work, (*blk).stepExpr, false);
        }
        if (emitDiag && (*blk).edgeCount == 0u) {
            VexDoctor_checkLeaksAtExit(&mc, &work);
        }
        if (emitDiag) {
            for (bytes s = 0u; s < mc.slotCount; s++) {
                if (work.escaped[s] != 0u) {
                    mc.slots[s].everEscaped = true;
                }
            }
        }
    }

    if (emitDiag && !mc.hadError && mc.mir && !(*meth).isHotcode && !(*f).isHotcode) {
        for (bytes s = 0u; s < mc.slotCount; s++) {
            readonly VexDocSlot *sl = &mc.slots[s];
            bool allowReassign = VexStr_equalsC((*sl).typeName, "string") ||
                                 VexStr_equalsC((*sl).typeName, "paged") ||
                                 VexStr_equalsC((*sl).typeName, "Paged");
            if (!(*sl).isParam && !(*sl).isSelfField && (*sl).declStmt &&
                (*sl).hasOwningDecl && !(*sl).everEscaped &&
                (!(*sl).everReassigned || allowReassign) && !(*sl).everDeconstructed) {
                vex_mir_record_proof(mc.mir, mc.mirMethod, (*sl).declStmt,
                                     VEX_CHECK_AUTO_DROP, VEX_PROOF_SAFE,
                                     0u, (*sl).declLine, (*sl).declCol);
            }
        }
    }

    if (!inferringBounds && !mc.hadError && mc.paramUsedBounded) {
        for (bytes s = 0u; s < mc.slotCount; s++) {
            if (mc.slots[s].isParam && mc.slots[s].isBounded &&
                (mc.slots[s].isSlice || mc.slots[s].isString) &&
                (bytes) mc.slots[s].nonSelfParamIdx < mc.nonSelfParamCount &&
                mc.paramUsedBounded[mc.slots[s].nonSelfParamIdx] == 0u) {
                u32 pLine = (*meth).line;
                for (bytes p = 0u; p < (*meth).paramCount; p++) {
                    if (VexStr_equals((*meth).params[p].name, mc.slots[s].name)) {
                        pLine = (*meth).params[p].line;
                        break;
                    }
                }
                vex_diag_emit_raw(VEX_DIAG_WARN, (*f).filename, pLine, 1u,
                        "%s:%u:1: warning [W-BOUNDED-UNUSED]: #bounded parameter '%.*s' in '%.*s' has no unproved accesses to hoist\n",
                        (*f).filename, pLine,
                        (i32) mc.slots[s].name.len, mc.slots[s].name.data,
                        (i32) (*meth).name.len, (*meth).name.data);
            }
        }
    }
    if (outSummaryChanged && mc.summaryChanged) {
        *outSummaryChanged = true;
    }

    return !mc.hadError;
}

static bool VexDoctor_isHostOnlyPrimitive(VexStr name)
{
    return VexStr_equalsC(name, "sync") || VexStr_equalsC(name, "Sync") ||
           VexStr_equalsC(name, "future") || VexStr_equalsC(name, "Future") ||
           VexStr_equalsC(name, "lazy") || VexStr_equalsC(name, "Lazy") ||
           VexStr_equalsC(name, "probable") || VexStr_equalsC(name, "Probable") ||
           VexStr_equalsC(name, "reactive") || VexStr_equalsC(name, "Reactive") ||
           VexStr_equalsC(name, "virtual") || VexStr_equalsC(name, "Virtual") ||
           VexStr_equalsC(name, "Discrete") ||
           VexStr_equalsC(name, "mail") || VexStr_equalsC(name, "Mail") ||
           VexStr_equalsC(name, "secure") || VexStr_equalsC(name, "Secure") ||
           VexStr_equalsC(name, "transient") || VexStr_equalsC(name, "Transient") ||
           VexStr_equalsC(name, "paged") || VexStr_equalsC(name, "Paged") ||
           VexStr_equalsC(name, "Annotation") || VexStr_equalsC(name, "Object") ||
           VexStr_equalsC(name, "String");
}

static bool VexDoctor_isGpuLegalType(readonly VexOverseer *ov, readonly VexFile *curFile, VexStr name)
{
    if (name.len == 0u || VexStr_equalsC(name, "string") || VexStr_equalsC(name, "any") ||
        VexStr_equalsC(name, "fn") || VexDoctor_isHostOnlyPrimitive(name)) {
        return false;
    }
    if (curFile && (*curFile).genericParamBounds) {
        for (bytes g = 0u; g < (*curFile).genericParamCount; g++) {
            if (VexStr_equals((*curFile).genericParams[g], name) &&
                (*curFile).genericParamBounds[g] == VEX_GBOUND_SCALAR) {
                return true;
            }
        }
    }
    if (vex_overseer_is_primitive_type(ov, name)) {
        return true;
    }
    if (vex_overseer_find_enum(ov, name) != nullptr) {
        return true;
    }
    if (VexStr_equalsC(name, "GraphicsImage")) {
        return true;
    }
    readonly VexFile *cls = vex_overseer_find_class(ov, name);
    if (cls && ((*cls).isPrimitive || (*cls).isScalar)) {
        return true;
    }
    return false;
}

static bool VexDoctor_findExternHeader(readonly VexFile *cls, VexStr fnName, VexStr *outHeader)
{
    if (!cls) {
        return false;
    }
    for (bytes i = 0u; i < (*cls).externCount; i++) {
        readonly VexExternBlock *blk = &(*cls).externs[i];
        for (bytes j = 0u; j < (*blk).fnCount; j++) {
            if (VexStr_equals((*blk).fns[j].name, fnName)) {
                if (outHeader) {
                    *outHeader = (*blk).header;
                }
                return true;
            }
        }
    }
    return false;
}

static bool VexDoctor_isGpuExternMathSymbol(VexStr fnName)
{
    static readonly string mathSyms[] = {
        "sin", "sinf", "cos", "cosf", "tan", "tanf",
        "sinh", "sinhf", "cosh", "coshf", "tanh", "tanhf",
        "asin", "asinf", "acos", "acosf", "atan", "atanf",
        "atan2", "atan2f", "asinh", "asinhf", "acosh", "acoshf",
        "atanh", "atanhf", "sqrt", "sqrtf", "cbrt", "cbrtf",
        "hypot", "hypotf", "fma", "fmaf", "pow", "powf",
        "exp", "expf", "exp2", "exp2f", "expm1", "expm1f",
        "log", "logf", "log10", "log10f", "log2", "log2f",
        "log1p", "log1pf", "fabs", "fabsf", "fmod", "fmodf",
        "remainder", "remainderf", "copysign", "copysignf",
        "erf", "erff", "erfc", "erfcf", "tgamma", "tgammaf",
        "lgamma", "lgammaf", "floor", "floorf", "ceil", "ceilf",
        "round", "roundf", "trunc", "truncf", "rint", "rintf",
        "nearbyint", "nearbyintf", "llround", "llroundf"
    };
    bytes count = sizeof(mathSyms) / sizeof(mathSyms[0]);
    for (bytes i = 0u; i < count; i++) {
        if (VexStr_equalsC(fnName, mathSyms[i])) {
            return true;
        }
    }
    return false;
}

static bool VexDoctor_isGpuExternFn(VexStr header, VexStr fnName)
{
    if (VexStr_equalsC(header, "math.h")) {
        return true;
    }
    bool isMathLib = VexStr_equalsC(header, "libSystem.B.dylib") ||
                     VexStr_equalsC(header, "libm.so.6") ||
                     VexStr_equalsC(header, "libm.so") ||
                     VexStr_equalsC(header, "ucrtbase.dll") ||
                     VexStr_equalsC(header, "msvcrt.dll");
    if (!isMathLib) {
        return false;
    }
    return VexDoctor_isGpuExternMathSymbol(fnName);
}

static bool VexDoctor_isGpuIntrinsic(readonly VexFile *ownerCls, readonly VexMethod *m)
{
    if (!ownerCls || !m) {
        return false;
    }
    if ((*m).isIntrinsic &&
        VexStr_equalsC((*ownerCls).className, "Object") &&
        (VexStr_equalsC((*m).name, "size") || VexStr_equalsC((*m).name, "align"))) {
        return true;
    }
    if (VexStr_equalsC((*ownerCls).className, "Array") && VexStr_equalsC((*m).name, "length")) {
        return true;
    }
    if (VexStr_equalsC((*ownerCls).className, "GraphicsImage") &&
        (VexStr_equalsC((*m).name, "getColor") || VexStr_equalsC((*m).name, "sample"))) {
        return true;
    }
    return false;
}


static bool VexDoctor_stmtsReachMethod(readonly VexOverseer *ov,
                                       readonly VexFile *curCls,
                                       VexStmt *readonly *stmts, bytes stmtCount,
                                       readonly VexMethod *target,
                                       readonly VexMethod **visited, bytes *visitCount);

static bool VexDoctor_exprReachesMethod(readonly VexOverseer *ov,
                                        readonly VexFile *curCls,
                                        readonly VexExpr *e,
                                        readonly VexMethod *target,
                                        readonly VexMethod **visited, bytes *visitCount)
{
    if (!e) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_CALL: {
            readonly VexExpr *cal = (*e).as.call.callee;
            readonly VexFile *calleeCls = nullptr;
            VexStr mname;
            memset(&mname, 0, sizeof(VexStr));
            if (cal && (*cal).kind == VEX_EXPR_IDENT) {
                VexStr extHdr;
                memset(&extHdr, 0, sizeof(VexStr));
                if (!VexDoctor_findExternHeader(curCls, (*cal).as.lit, &extHdr)) {
                    calleeCls = curCls;
                    mname = (*cal).as.lit;
                }
            } else if (cal && (*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
                if ((*(*cal).as.member.object).kind == VEX_EXPR_SELF) {
                    calleeCls = curCls;
                    mname = (*cal).as.member.field;
                } else if ((*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
                    calleeCls = vex_overseer_find_class(ov, (*(*cal).as.member.object).as.lit);
                    mname = (*cal).as.member.field;
                }
            }
            if (calleeCls && mname.len > 0u) {
                for (bytes mi = 0u; mi < (*calleeCls).methodCount; mi++) {
                    readonly VexMethod *cm = &(*calleeCls).methods[mi];
                    if (!(*cm).isConstruct && !(*cm).isDeconstruct && VexStr_equals((*cm).name, mname)) {
                        if (cm == target) {
                            return true;
                        }
                        bool seen = false;
                        for (bytes vi = 0u; vi < *visitCount; vi++) {
                            if (visited[vi] == cm) {
                                seen = true;
                                break;
                            }
                        }
                        if (!seen && *visitCount < 64u) {
                            visited[*visitCount] = cm;
                            *visitCount = *visitCount + 1u;
                            if (VexDoctor_stmtsReachMethod(ov, calleeCls, (*cm).body, (*cm).bodyCount,
                                                           target, visited, visitCount)) {
                                return true;
                            }
                        }
                    }
                }
            }
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (VexDoctor_exprReachesMethod(ov, curCls, (*e).as.call.args[i], target, visited, visitCount)) {
                    return true;
                }
            }
            return false;
        }
        case VEX_EXPR_BINARY:
            return VexDoctor_exprReachesMethod(ov, curCls, (*e).as.binary.left, target, visited, visitCount) ||
                   VexDoctor_exprReachesMethod(ov, curCls, (*e).as.binary.right, target, visited, visitCount);
        case VEX_EXPR_UNARY:
            return VexDoctor_exprReachesMethod(ov, curCls, (*e).as.unary.operand, target, visited, visitCount);
        case VEX_EXPR_CAST:
            return VexDoctor_exprReachesMethod(ov, curCls, (*e).as.cast.operand, target, visited, visitCount);
        case VEX_EXPR_TERNARY:
            return VexDoctor_exprReachesMethod(ov, curCls, (*e).as.ternary.cond, target, visited, visitCount) ||
                   VexDoctor_exprReachesMethod(ov, curCls, (*e).as.ternary.thenExpr, target, visited, visitCount) ||
                   VexDoctor_exprReachesMethod(ov, curCls, (*e).as.ternary.elseExpr, target, visited, visitCount);
        case VEX_EXPR_INDEX:
            return VexDoctor_exprReachesMethod(ov, curCls, (*e).as.index.object, target, visited, visitCount) ||
                   VexDoctor_exprReachesMethod(ov, curCls, (*e).as.index.index, target, visited, visitCount);
        default:
            return false;
    }
}

static bool VexDoctor_stmtsReachMethod(readonly VexOverseer *ov,
                                       readonly VexFile *curCls,
                                       VexStmt *readonly *stmts, bytes stmtCount,
                                       readonly VexMethod *target,
                                       readonly VexMethod **visited, bytes *visitCount)
{
    for (bytes i = 0u; i < stmtCount; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL:
                if (VexDoctor_exprReachesMethod(ov, curCls, (*s).as.varDecl.init, target, visited, visitCount)) {
                    return true;
                }
                break;
            case VEX_STMT_ASSIGN:
                if (VexDoctor_exprReachesMethod(ov, curCls, (*s).as.assign.target, target, visited, visitCount) ||
                    VexDoctor_exprReachesMethod(ov, curCls, (*s).as.assign.value, target, visited, visitCount)) {
                    return true;
                }
                break;
            case VEX_STMT_EXPR:
                if (VexDoctor_exprReachesMethod(ov, curCls, (*s).as.exprStmt.expr, target, visited, visitCount)) {
                    return true;
                }
                break;
            case VEX_STMT_RETURN:
                if (VexDoctor_exprReachesMethod(ov, curCls, (*s).as.ret.value, target, visited, visitCount)) {
                    return true;
                }
                break;
            case VEX_STMT_IF:
                if (VexDoctor_exprReachesMethod(ov, curCls, (*s).as.ifStmt.cond, target, visited, visitCount) ||
                    VexDoctor_stmtsReachMethod(ov, curCls, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, target, visited, visitCount) ||
                    VexDoctor_stmtsReachMethod(ov, curCls, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, target, visited, visitCount)) {
                    return true;
                }
                break;
            case VEX_STMT_WHILE:
                if (VexDoctor_exprReachesMethod(ov, curCls, (*s).as.whileStmt.cond, target, visited, visitCount) ||
                    VexDoctor_stmtsReachMethod(ov, curCls, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, target, visited, visitCount)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_IN:
                if (VexDoctor_stmtsReachMethod(ov, curCls, (*s).as.forIn.body, (*s).as.forIn.bodyCount, target, visited, visitCount)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_C:
                if (VexDoctor_exprReachesMethod(ov, curCls, (*s).as.forC.cond, target, visited, visitCount) ||
                    VexDoctor_stmtsReachMethod(ov, curCls, (*s).as.forC.body, (*s).as.forC.bodyCount, target, visited, visitCount)) {
                    return true;
                }
                break;
            case VEX_STMT_BLOCK:
                if (VexDoctor_stmtsReachMethod(ov, curCls, (*s).as.block.stmts, (*s).as.block.count, target, visited, visitCount)) {
                    return true;
                }
                break;
            default:
                break;
        }
    }
    return false;
}



static fn VexDoctor_addDiscreteVar(VexDocDiscreteCtx *ctx, VexStr name, VexStr typeName, bool isFnVar, bool fnIsDiscrete)
{
    if (name.len == 0u) {
        return;
    }
    for (bytes i = 0u; i < (*ctx).varCount; i++) {
        if (VexStr_equals((*ctx).vars[i].name, name)) {
            (*ctx).vars[i].typeName = typeName;
            (*ctx).vars[i].isFnVar = isFnVar;
            (*ctx).vars[i].fnIsDiscrete = fnIsDiscrete;
            return;
        }
    }
    if ((*ctx).varCount < 256u) {
        (*ctx).vars[(*ctx).varCount].name = name;
        (*ctx).vars[(*ctx).varCount].typeName = typeName;
        (*ctx).vars[(*ctx).varCount].isFnVar = isFnVar;
        (*ctx).vars[(*ctx).varCount].fnIsDiscrete = fnIsDiscrete;
        (*ctx).varCount = (*ctx).varCount + 1u;
    }
}

static readonly VexDocDiscreteVar *VexDoctor_findDiscreteVar(readonly VexDocDiscreteCtx *ctx, VexStr name)
{
    for (bytes i = 0u; i < (*ctx).varCount; i++) {
        if (VexStr_equals((*ctx).vars[i].name, name)) {
            return &(*ctx).vars[i];
        }
    }
    return nullptr;
}

static bool VexDoctor_exprIsDiscreteFn(readonly VexDocDiscreteCtx *ctx, readonly VexExpr *fnExpr,
                                       bool *outKnown, VexStr *outOwner, VexStr *outName)
{
    if (outKnown) {
        *outKnown = false;
    }
    if (outOwner) {
        memset(outOwner, 0, sizeof(VexStr));
    }
    if (outName) {
        memset(outName, 0, sizeof(VexStr));
    }
    if (!ctx || !fnExpr) {
        return false;
    }
    if ((*fnExpr).kind == VEX_EXPR_FN_REF) {
        readonly VexFile *kCls = vex_overseer_find_class((*ctx).ov, (*fnExpr).as.fnRef.owner);
        readonly VexMethod *kMeth = kCls ? vex_overseer_find_method(kCls, (*fnExpr).as.fnRef.target) : nullptr;
        if (kCls && kMeth) {
            if (outKnown) {
                *outKnown = true;
            }
            if (outOwner) {
                *outOwner = (*fnExpr).as.fnRef.owner;
            }
            if (outName) {
                *outName = (*fnExpr).as.fnRef.target;
            }
            return (*kCls).isDiscrete || (*kMeth).isDiscrete;
        }
        return false;
    }
    if ((*fnExpr).kind == VEX_EXPR_MEMBER && (*fnExpr).as.member.object &&
        (*(*fnExpr).as.member.object).kind == VEX_EXPR_IDENT) {
        VexStr own = (*(*fnExpr).as.member.object).as.lit;
        readonly VexFile *kCls = vex_overseer_find_class((*ctx).ov, own);
        readonly VexMethod *kMeth = kCls ? vex_overseer_find_method(kCls, (*fnExpr).as.member.field) : nullptr;
        if (kCls && kMeth) {
            if (outKnown) {
                *outKnown = true;
            }
            if (outOwner) {
                *outOwner = own;
            }
            if (outName) {
                *outName = (*fnExpr).as.member.field;
            }
            return (*kCls).isDiscrete || (*kMeth).isDiscrete;
        }
        return false;
    }
    if ((*fnExpr).kind == VEX_EXPR_IDENT) {
        readonly VexDocDiscreteVar *dv = VexDoctor_findDiscreteVar(ctx, (*fnExpr).as.lit);
        if (dv && (*dv).isFnVar) {
            if (outKnown) {
                *outKnown = true;
            }
            if (outName) {
                *outName = (*fnExpr).as.lit;
            }
            return (*dv).fnIsDiscrete;
        }
        if ((*ctx).file) {
            readonly VexMethod *kMeth = vex_overseer_find_method((*ctx).file, (*fnExpr).as.lit);
            if (kMeth) {
                if (outKnown) {
                    *outKnown = true;
                }
                if (outName) {
                    *outName = (*fnExpr).as.lit;
                }
                return (*(*ctx).file).isDiscrete || (*kMeth).isDiscrete;
            }
        }
    }
    return false;
}

static VexStr VexDoctor_inferDiscreteArgType(readonly VexDocDiscreteCtx *ctx, readonly VexExpr *arg)
{
    VexStr empty;
    memset(&empty, 0, sizeof(VexStr));
    if (!ctx || !arg) {
        return empty;
    }
    readonly VexExprMeta *meta = vex_overseer_lookup_expr((*ctx).ov, arg);
    if (meta && (*meta).type.isKnown && (*meta).type.name.len > 0u) {
        return (*meta).type.name;
    }
    if ((*arg).kind == VEX_EXPR_IDENT) {
        readonly VexDocDiscreteVar *dv = VexDoctor_findDiscreteVar(ctx, (*arg).as.lit);
        if (dv && (*dv).typeName.len > 0u) {
            return (*dv).typeName;
        }
    }
    if ((*arg).kind == VEX_EXPR_CAST && (*arg).as.cast.typeName.len > 0u) {
        return (*arg).as.cast.typeName;
    }
    if ((*arg).kind == VEX_EXPR_FLOAT && (*arg).as.lit.len > 0u) {
        char last = (*arg).as.lit.data[(*arg).as.lit.len - 1u];
        if (last == 'f' || last == 'F') {
            return VexStr_fromC("f32");
        }
        if (last == 'd' || last == 'D') {
            return VexStr_fromC("f64");
        }
    }
    return empty;
}

static readonly VexMethod *VexDoctor_findMethodArity(readonly VexDocDiscreteCtx *ctx,
                                                     readonly VexFile *cls,
                                                     VexStr name,
                                                     VexExpr *readonly *args,
                                                     bytes argCount,
                                                     readonly VexFile **outOwner)
{
    readonly VexFile *cur = cls;
    readonly VexMethod *arityMatch = nullptr;
    readonly VexFile *arityOwner = nullptr;
    readonly VexMethod *fallback = nullptr;
    readonly VexFile *fallbackOwner = nullptr;
    for (u32 hop = 0u; cur && hop < 16u; hop++) {
        for (bytes mi = 0u; mi < (*cur).methodCount; mi++) {
            readonly VexMethod *m = &(*cur).methods[mi];
            if ((*m).isConstruct || (*m).isDeconstruct) {
                continue;
            }
            if (!VexStr_equals((*m).name, name)) {
                continue;
            }
            bytes effParams = 0u;
            bool hasVar = false;
            bool allTypedMatch = true;
            bool sawTypedArg = false;
            for (bytes p = 0u; p < (*m).paramCount; p++) {
                if ((*m).params[p].isSelf) {
                    continue;
                }
                if ((*m).params[p].isVariadic) {
                    hasVar = true;
                }
                if (args && effParams < argCount) {
                    VexStr argTy = VexDoctor_inferDiscreteArgType(ctx, args[effParams]);
                    if (argTy.len > 0u) {
                        sawTypedArg = true;
                        if (!VexStr_equals((*m).params[p].typeName, argTy)) {
                            allTypedMatch = false;
                        }
                    }
                }
                effParams = effParams + 1u;
            }
            if (effParams == argCount || hasVar) {
                if (sawTypedArg && allTypedMatch) {
                    if (outOwner) {
                        *outOwner = cur;
                    }
                    return m;
                }
                if (!arityMatch) {
                    arityMatch = m;
                    arityOwner = cur;
                }
            }
            if (!fallback) {
                fallback = m;
                fallbackOwner = cur;
            }
        }
        if ((*cur).parentName.len == 0u) {
            break;
        }
        cur = vex_overseer_find_class((*ctx).ov, (*cur).parentName);
    }
    if (arityMatch) {
        if (outOwner) {
            *outOwner = arityOwner;
        }
        return arityMatch;
    }
    if (outOwner) {
        *outOwner = fallbackOwner;
    }
    return fallback;
}

static fn VexDoctor_checkDiscreteStmts(VexDocDiscreteCtx *ctx, VexStmt *readonly *stmts, bytes count);

static fn VexDoctor_checkDiscreteExpr(VexDocDiscreteCtx *ctx, readonly VexExpr *e)
{
    if (!e) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_STRING:
            if ((*ctx).inDiscrete) {
                vex_err_discrete_string_literals_forbidden_inside_discrete(
                    (*(*ctx).file).filename, (u32) ((*e).line), (u32) ((*e).col));
                (*ctx).hadError = true;
            }
            break;
        case VEX_EXPR_LAMBDA:
            if ((*ctx).inDiscrete) {
                vex_err_discrete_closures_lambdas_forbidden_inside_discrete(
                    (*(*ctx).file).filename, (u32) ((*e).line), (u32) ((*e).col));
                (*ctx).hadError = true;
            }
            VexDoctor_checkDiscreteStmts(ctx, (*e).as.lambda.body, (*e).as.lambda.bodyCount);
            break;
        case VEX_EXPR_CALL: {
            readonly VexExpr *cal = (*e).as.call.callee;
            if (cal && (*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                (*(*cal).as.member.object).kind == VEX_EXPR_IDENT &&
                VexStr_equalsC((*(*cal).as.member.object).as.lit, "Discrete") &&
                VexStr_equalsC((*cal).as.member.field, "run") &&
                (*e).as.call.argCount >= 1u) {
                bool kKnown = false;
                VexStr kOwner;
                VexStr kName;
                bool kDiscrete = VexDoctor_exprIsDiscreteFn(ctx, (*e).as.call.args[0], &kKnown, &kOwner, &kName);
                if (kKnown && !kDiscrete) {
                    if (kOwner.len > 0u) {
                        vex_err_discrete_parallel_kernel_must_annotated_discrete(
                            (*(*ctx).file).filename, (u32) ((*e).line), (u32) ((*e).col),
                            VexStr_fromParts(kOwner.data, (bytes) ((i32) kOwner.len)),
                            VexStr_fromParts(kName.data, (bytes) ((i32) kName.len)));
                    } else {
                        vex_err_discrete_parallel_kernel_must_annotated_discrete_file_line_col(
                            (*(*ctx).file).filename, (u32) ((*e).line), (u32) ((*e).col),
                            VexStr_fromParts(kName.data, (bytes) ((i32) kName.len)));
                    }
                    (*ctx).hadError = true;
                }
            }
            if ((*ctx).inDiscrete && cal) {
                readonly VexFile *cls = nullptr;
                VexStr mname;
                memset(&mname, 0, sizeof(VexStr));
                bool handled = false;
                if ((*cal).kind == VEX_EXPR_IDENT) {
                    VexStr calLit = (*cal).as.lit;
                    readonly VexDocDiscreteVar *fv = VexDoctor_findDiscreteVar(ctx, calLit);
                    if (fv && (*fv).isFnVar) {
                        vex_err_discrete_cannot_call_function_pointer_inside(
                            (*(*ctx).file).filename, (u32) ((*e).line), (u32) ((*e).col),
                            VexStr_fromParts((*fv).name.data, (bytes) ((i32) (*fv).name.len)));
                        (*ctx).hadError = true;
                        handled = true;
                    } else {
                        VexStr extHdr;
                        memset(&extHdr, 0, sizeof(VexStr));
                        if (VexDoctor_findExternHeader((*ctx).file, calLit, &extHdr)) {
                            if (!VexDoctor_isGpuExternFn(extHdr, calLit)) {
                                vex_err_discrete_cannot_call_extern_host_function(
                                    (*(*ctx).file).filename, (u32) ((*e).line), (u32) ((*e).col),
                                    VexStr_fromParts(calLit.data, (bytes) ((i32) calLit.len)));
                                (*ctx).hadError = true;
                            }
                            handled = true;
                        } else {
                            cls = (*ctx).file;
                            mname = calLit;
                        }
                    }
                } else if ((*cal).kind == VEX_EXPR_MEMBER) {
                    mname = (*cal).as.member.field;
                    readonly VexExpr *obj = (*cal).as.member.object;
                    if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                        VexStr objLit = (*obj).as.lit;
                        if (VexStr_equalsC(objLit, "self")) {
                            cls = (*ctx).file;
                        } else {
                            cls = vex_overseer_find_class((*ctx).ov, objLit);
                            if (!cls) {
                                readonly VexDocDiscreteVar *ovVar = VexDoctor_findDiscreteVar(ctx, objLit);
                                if (ovVar && (*ovVar).typeName.len > 0u) {
                                    cls = vex_overseer_find_class((*ctx).ov, (*ovVar).typeName);
                                }
                            }
                        }
                    }
                    if (!cls) {
                        readonly VexExprMeta *meta = vex_overseer_lookup_expr((*ctx).ov, e);
                        if (meta && (*meta).ownerClass) {
                            cls = (*meta).ownerClass;
                        }
                    }
                    if (!cls && obj) {
                        readonly VexExprMeta *objMeta = vex_overseer_lookup_expr((*ctx).ov, obj);
                        if (objMeta && (*objMeta).type.isKnown && (*objMeta).type.name.len > 0u) {
                            cls = vex_overseer_find_class((*ctx).ov, (*objMeta).type.name);
                        }
                    }
                    if (cls && mname.len > 0u) {
                        VexStr extHdr;
                        memset(&extHdr, 0, sizeof(VexStr));
                        if (VexDoctor_findExternHeader(cls, mname, &extHdr)) {
                            if (!VexDoctor_isGpuExternFn(extHdr, mname)) {
                                vex_err_discrete_cannot_call_extern_host_function(
                                    (*(*ctx).file).filename, (u32) ((*e).line), (u32) ((*e).col),
                                    VexStr_fromParts(mname.data, (bytes) ((i32) mname.len)));
                                (*ctx).hadError = true;
                            }
                            handled = true;
                        }
                    }
                }
                if (!handled && cls && mname.len > 0u) {
                    readonly VexFile *ownerCls = nullptr;
                    readonly VexMethod *m = VexDoctor_findMethodArity(
                        ctx, cls, mname, (*e).as.call.args, (*e).as.call.argCount, &ownerCls);
                    if (m && ownerCls) {
                        bool isGpuIntr = VexDoctor_isGpuIntrinsic(ownerCls, m);
                        if (m == (*ctx).method) {
                            vex_err_discrete_recursive_call_forbidden_inside_discrete(
                                (*(*ctx).file).filename, (u32) ((*e).line), (u32) ((*e).col),
                                VexStr_fromParts((*m).name.data, (bytes) ((i32) (*m).name.len)));
                            (*ctx).hadError = true;
                        } else if (!(*m).isDiscrete && !(*ownerCls).isDiscrete && !isGpuIntr) {
                            vex_err_discrete_cannot_call_non_discrete_method(
                                (*(*ctx).file).filename, (u32) ((*e).line), (u32) ((*e).col),
                                VexStr_fromParts((*cls).className.data, (bytes) ((i32) (*cls).className.len)),
                                VexStr_fromParts((*m).name.data, (bytes) ((i32) (*m).name.len)));
                            (*ctx).hadError = true;
                        } else if ((*ctx).method && !(*m).isIntrinsic && !(*m).isAbstract) {
                            readonly VexMethod *visited[64];
                            bytes visitCount = 1u;
                            visited[0] = m;
                            if (VexDoctor_stmtsReachMethod((*ctx).ov, ownerCls,
                                                           (*m).body, (*m).bodyCount,
                                                           (*ctx).method, visited, &visitCount)) {
                                vex_err_discrete_mutual_recursion_cycle_involving_forbidden(
                                    (*(*ctx).file).filename, (u32) ((*e).line), (u32) ((*e).col),
                                    VexStr_fromParts((*m).name.data, (bytes) ((i32) (*m).name.len)));
                                (*ctx).hadError = true;
                            }
                        }
                    }
                }
            }
            if (cal && (*cal).kind == VEX_EXPR_MEMBER) {
                VexDoctor_checkDiscreteExpr(ctx, (*cal).as.member.object);
            } else if (cal && (*cal).kind != VEX_EXPR_IDENT) {
                VexDoctor_checkDiscreteExpr(ctx, cal);
            }
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                VexDoctor_checkDiscreteExpr(ctx, (*e).as.call.args[i]);
            }
            break;
        }
        case VEX_EXPR_MEMBER:
            VexDoctor_checkDiscreteExpr(ctx, (*e).as.member.object);
            break;
        case VEX_EXPR_INDEX:
            VexDoctor_checkDiscreteExpr(ctx, (*e).as.index.object);
            VexDoctor_checkDiscreteExpr(ctx, (*e).as.index.index);
            break;
        case VEX_EXPR_SLICE:
            VexDoctor_checkDiscreteExpr(ctx, (*e).as.slice.object);
            VexDoctor_checkDiscreteExpr(ctx, (*e).as.slice.start);
            VexDoctor_checkDiscreteExpr(ctx, (*e).as.slice.end);
            VexDoctor_checkDiscreteExpr(ctx, (*e).as.slice.step);
            break;
        case VEX_EXPR_CAST:
            VexDoctor_checkDiscreteExpr(ctx, (*e).as.cast.operand);
            break;
        case VEX_EXPR_UNARY:
            VexDoctor_checkDiscreteExpr(ctx, (*e).as.unary.operand);
            break;
        case VEX_EXPR_POSTFIX:
            VexDoctor_checkDiscreteExpr(ctx, (*e).as.postfix.operand);
            break;
        case VEX_EXPR_BINARY:
            VexDoctor_checkDiscreteExpr(ctx, (*e).as.binary.left);
            VexDoctor_checkDiscreteExpr(ctx, (*e).as.binary.right);
            break;
        case VEX_EXPR_TERNARY:
            VexDoctor_checkDiscreteExpr(ctx, (*e).as.ternary.cond);
            VexDoctor_checkDiscreteExpr(ctx, (*e).as.ternary.thenExpr);
            VexDoctor_checkDiscreteExpr(ctx, (*e).as.ternary.elseExpr);
            break;
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                VexDoctor_checkDiscreteExpr(ctx, (*e).as.viewLit.items[i]);
            }
            break;
        default:
            break;
    }
}

static fn VexDoctor_checkDiscreteStmt(VexDocDiscreteCtx *ctx, readonly VexStmt *s)
{
    if (!s) {
        return;
    }
    switch ((*s).kind) {
        case VEX_STMT_VAR_DECL: {
            if ((*ctx).inDiscrete && (*s).as.varDecl.typeName.len > 0u) {
                if (!VexDoctor_isGpuLegalType((*ctx).ov, (*ctx).file, (*s).as.varDecl.typeName)) {
                    vex_err_discrete_discrete_function_cannot_declare_local(
                        (*(*ctx).file).filename, (u32) ((*s).line), (u32) ((*s).col),
                        VexStr_fromParts((*s).as.varDecl.varName.data, (bytes) ((i32) (*s).as.varDecl.varName.len)),
                        VexStr_fromParts((*s).as.varDecl.typeName.data, (bytes) ((i32) (*s).as.varDecl.typeName.len)),
                        (*s).as.varDecl.isSlice ? "[]" : "");
                    (*ctx).hadError = true;
                }
                for (bytes dga = 0u; dga < (*s).as.varDecl.genericArgCount; dga++) {
                    VexStr gty = (*s).as.varDecl.genericArgs[dga];
                    if (gty.len >= 2u && gty.data[gty.len - 2u] == '[' && gty.data[gty.len - 1u] == ']') {
                        gty.len = gty.len - 2u;
                    }
                    if (!VexDoctor_isGpuLegalType((*ctx).ov, (*ctx).file, gty)) {
                        vex_err_discrete_discrete_local_cannot_use_non(
                            (*(*ctx).file).filename, (u32) ((*s).line), (u32) ((*s).col),
                            VexStr_fromParts((*s).as.varDecl.varName.data, (bytes) ((i32) (*s).as.varDecl.varName.len)),
                            VexStr_fromParts((*s).as.varDecl.genericArgs[dga].data,
                                             (bytes) ((i32) (*s).as.varDecl.genericArgs[dga].len)));
                        (*ctx).hadError = true;
                    }
                }
            }
            bool fnDisc = false;
            if ((*s).as.varDecl.isFnVar && (*s).as.varDecl.init) {
                fnDisc = VexDoctor_exprIsDiscreteFn(ctx, (*s).as.varDecl.init, nullptr, nullptr, nullptr);
            }
            VexDoctor_checkDiscreteExpr(ctx, (*s).as.varDecl.init);
            VexDoctor_addDiscreteVar(ctx, (*s).as.varDecl.varName, (*s).as.varDecl.typeName, (*s).as.varDecl.isFnVar, fnDisc);
            break;
        }
        case VEX_STMT_ASSIGN:
            if ((*s).as.assign.target && (*(*s).as.assign.target).kind == VEX_EXPR_IDENT) {
                readonly VexDocDiscreteVar *dv = VexDoctor_findDiscreteVar(ctx, (*(*s).as.assign.target).as.lit);
                if (dv && (*dv).isFnVar) {
                    bool fnDisc = VexDoctor_exprIsDiscreteFn(ctx, (*s).as.assign.value, nullptr, nullptr, nullptr);
                    VexDoctor_addDiscreteVar(ctx, (*dv).name, (*dv).typeName, true, fnDisc);
                }
            }
            VexDoctor_checkDiscreteExpr(ctx, (*s).as.assign.target);
            VexDoctor_checkDiscreteExpr(ctx, (*s).as.assign.value);
            break;
        case VEX_STMT_RETURN:
            VexDoctor_checkDiscreteExpr(ctx, (*s).as.ret.value);
            break;
        case VEX_STMT_EXPR:
            VexDoctor_checkDiscreteExpr(ctx, (*s).as.exprStmt.expr);
            break;
        case VEX_STMT_DECONSTRUCT:
            VexDoctor_checkDiscreteExpr(ctx, (*s).as.decon.target);
            if ((*s).as.decon.replacement) {
                VexDoctor_checkDiscreteExpr(ctx, (*s).as.decon.replacement);
            }
            break;
        case VEX_STMT_IF:
            VexDoctor_checkDiscreteExpr(ctx, (*s).as.ifStmt.cond);
            VexDoctor_checkDiscreteStmts(ctx, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount);
            VexDoctor_checkDiscreteStmts(ctx, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount);
            break;
        case VEX_STMT_WHILE:
            VexDoctor_checkDiscreteExpr(ctx, (*s).as.whileStmt.cond);
            VexDoctor_checkDiscreteStmts(ctx, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount);
            break;
        case VEX_STMT_FOR_C: {
            bytes saved = (*ctx).varCount;
            for (bytes i = 0u; i < (*s).as.forC.initCount; i++) {
                readonly VexForInitVar *iv = &(*s).as.forC.inits[i];
                if ((*ctx).inDiscrete && (*iv).typeName.len > 0u &&
                    !VexDoctor_isGpuLegalType((*ctx).ov, (*ctx).file, (*iv).typeName)) {
                    vex_err_discrete_discrete_function_cannot_declare_local(
                        (*(*ctx).file).filename, (u32) ((*s).line), (u32) ((*s).col),
                        VexStr_fromParts((*iv).varName.data, (bytes) ((i32) (*iv).varName.len)),
                        VexStr_fromParts((*iv).typeName.data, (bytes) ((i32) (*iv).typeName.len)),
                        (*iv).isSlice ? "[]" : "");
                    (*ctx).hadError = true;
                }
                VexDoctor_checkDiscreteExpr(ctx, (*iv).init);
                VexDoctor_addDiscreteVar(ctx, (*iv).varName, (*iv).typeName, false, false);
            }
            VexDoctor_checkDiscreteExpr(ctx, (*s).as.forC.cond);
            VexDoctor_checkDiscreteExpr(ctx, (*s).as.forC.step);
            VexDoctor_checkDiscreteStmt(ctx, (*s).as.forC.stepStmt);
            VexDoctor_checkDiscreteStmts(ctx, (*s).as.forC.body, (*s).as.forC.bodyCount);
            (*ctx).varCount = saved;
            break;
        }
        case VEX_STMT_FOR_IN: {
            bytes saved = (*ctx).varCount;
            VexDoctor_checkDiscreteExpr(ctx, (*s).as.forIn.iterable);
            VexDoctor_addDiscreteVar(ctx, (*s).as.forIn.varName, (*s).as.forIn.typeName, false, false);
            VexDoctor_checkDiscreteStmts(ctx, (*s).as.forIn.body, (*s).as.forIn.bodyCount);
            (*ctx).varCount = saved;
            break;
        }
        case VEX_STMT_SWITCH:
            VexDoctor_checkDiscreteExpr(ctx, (*s).as.switchStmt.expr);
            for (bytes ci = 0u; ci < (*s).as.switchStmt.caseCount; ci++) {
                for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[ci].valueCount; vi++) {
                    VexDoctor_checkDiscreteExpr(ctx, (*s).as.switchStmt.cases[ci].values[vi]);
                }
                if ((*s).as.switchStmt.cases[ci].guard) {
                    VexDoctor_checkDiscreteExpr(ctx, (*s).as.switchStmt.cases[ci].guard);
                }
                VexDoctor_checkDiscreteStmts(ctx, (*s).as.switchStmt.cases[ci].body,
                                             (*s).as.switchStmt.cases[ci].bodyCount);
            }
            break;
        case VEX_STMT_BLOCK:
            VexDoctor_checkDiscreteStmts(ctx, (*s).as.block.stmts, (*s).as.block.count);
            break;
        default:
            break;
    }
}

static fn VexDoctor_checkDiscreteStmts(VexDocDiscreteCtx *ctx, VexStmt *readonly *stmts, bytes count)
{
    bytes saved = (*ctx).varCount;
    for (bytes i = 0u; i < count; i++) {
        VexDoctor_checkDiscreteStmt(ctx, stmts[i]);
    }
    (*ctx).varCount = saved;
}

static bool VexDoctor_checkDiscreteMethod(readonly VexOverseer *ov,
                                          readonly VexFile *f,
                                          readonly VexMethod *m)
{
    bool isDisc = (*f).isDiscrete || (*m).isDiscrete;
    bool ok = true;

    if (isDisc) {
        if ((*m).returnType.len > 0u && !VexStr_equalsC((*m).returnType, "fn") &&
            !VexDoctor_isGpuLegalType(ov, f, (*m).returnType)) {
            vex_err_discrete_discrete_method_cannot_return_non(
                (*f).filename, (u32) ((*m).line),
                VexStr_fromParts((*m).name.data, (bytes) ((i32) (*m).name.len)),
                VexStr_fromParts((*m).returnType.data, (bytes) ((i32) (*m).returnType.len)),
                (*m).returnIsSlice ? "[]" : "");
            ok = false;
        }
        for (bytes rga = 0u; rga < (*m).returnGenericArgCount; rga++) {
            VexStr gty = (*m).returnGenericArgs[rga];
            if (gty.len >= 2u && gty.data[gty.len - 2u] == '[' && gty.data[gty.len - 1u] == ']') {
                gty.len = gty.len - 2u;
            }
            if (!VexDoctor_isGpuLegalType(ov, f, gty)) {
                vex_err_discrete_discrete_method_return_type_cannot(
                    (*f).filename, (u32) ((*m).line),
                    VexStr_fromParts((*m).name.data, (bytes) ((i32) (*m).name.len)),
                    VexStr_fromParts((*m).returnGenericArgs[rga].data,
                                     (bytes) ((i32) (*m).returnGenericArgs[rga].len)));
                ok = false;
            }
        }
        for (bytes dp = 0u; dp < (*m).paramCount; dp++) {
            if ((*m).params[dp].isVariadic) {
                vex_err_discrete_discrete_method_cannot_have_variadic(
                    (*f).filename, (u32) ((*m).params[dp].line),
                    VexStr_fromParts((*m).name.data, (bytes) ((i32) (*m).name.len)));
                ok = false;
            } else if ((*m).params[dp].isFnParam) {
                vex_err_discrete_discrete_method_cannot_accept_function(
                    (*f).filename, (u32) ((*m).params[dp].line),
                    VexStr_fromParts((*m).name.data, (bytes) ((i32) (*m).name.len)),
                    VexStr_fromParts((*m).params[dp].name.data, (bytes) ((i32) (*m).params[dp].name.len)));
                ok = false;
            } else if ((*m).params[dp].isAnonParam || (*m).params[dp].paramFieldCount > 0u) {
                for (bytes pfi = 0u; pfi < (*m).params[dp].paramFieldCount; pfi++) {
                    VexStr fty = (*m).params[dp].paramFieldTypes[pfi];
                    if (!VexDoctor_isGpuLegalType(ov, f, fty)) {
                        vex_err_discrete_discrete_method_parameter_has_non(
                            (*f).filename, (u32) ((*m).params[dp].line),
                            VexStr_fromParts((*m).name.data, (bytes) ((i32) (*m).name.len)),
                            VexStr_fromParts((*m).params[dp].paramFieldNames[pfi].data,
                                             (bytes) ((i32) (*m).params[dp].paramFieldNames[pfi].len)),
                            VexStr_fromParts(fty.data, (bytes) ((i32) fty.len)),
                            "");
                        ok = false;
                    }
                }
            } else {
                VexStr pty = (*m).params[dp].typeName.len > 0u
                             ? (*m).params[dp].typeName
                             : ((*m).params[dp].isSelf ? (*f).className : VexStr_fromC(""));
                if (!VexDoctor_isGpuLegalType(ov, f, pty)) {
                    vex_err_discrete_discrete_method_parameter_has_non(
                        (*f).filename, (u32) ((*m).params[dp].line),
                        VexStr_fromParts((*m).name.data, (bytes) ((i32) (*m).name.len)),
                        VexStr_fromParts((*m).params[dp].name.data, (bytes) ((i32) (*m).params[dp].name.len)),
                        VexStr_fromParts(pty.data, (bytes) ((i32) pty.len)),
                        (*m).params[dp].isSlice ? "[]" : "");
                    ok = false;
                }
                for (bytes pga = 0u; pga < (*m).params[dp].genericArgCount; pga++) {
                    VexStr gty = (*m).params[dp].genericArgs[pga];
                    if (gty.len >= 2u && gty.data[gty.len - 2u] == '[' && gty.data[gty.len - 1u] == ']') {
                        gty.len = gty.len - 2u;
                    }
                    if (!VexDoctor_isGpuLegalType(ov, f, gty)) {
                        vex_err_discrete_discrete_method_parameter_cannot_use(
                            (*f).filename, (u32) ((*m).params[dp].line),
                            VexStr_fromParts((*m).name.data, (bytes) ((i32) (*m).name.len)),
                            VexStr_fromParts((*m).params[dp].name.data, (bytes) ((i32) (*m).params[dp].name.len)),
                            VexStr_fromParts((*m).params[dp].genericArgs[pga].data,
                                             (bytes) ((i32) (*m).params[dp].genericArgs[pga].len)));
                        ok = false;
                    }
                }
            }
        }
    }

    if ((*m).isIntrinsic || (*m).isAbstract) {
        return ok;
    }

    VexDocDiscreteCtx ctx;
    memset(&ctx, 0, sizeof(VexDocDiscreteCtx));
    ctx.ov = ov;
    ctx.file = f;
    ctx.method = m;
    ctx.inDiscrete = isDisc;
    ctx.hadError = !ok;
    for (bytes p = 0u; p < (*m).paramCount; p++) {
        VexStr pty = (*m).params[p].typeName.len > 0u
                     ? (*m).params[p].typeName
                     : ((*m).params[p].isSelf ? (*f).className : VexStr_fromC(""));
        VexDoctor_addDiscreteVar(&ctx, (*m).params[p].name, pty, (*m).params[p].isFnParam, false);
    }
    VexDoctor_checkDiscreteStmts(&ctx, (*m).body, (*m).bodyCount);
    return !ctx.hadError;
}

bool vex_doctor_check(readonly VexOverseer *ov, VexMirProgram *outMir)
{
    if (!ov) {
        return false;
    }
    if (outMir) {
        vex_mir_init(outMir, (*ov).arena);
    }
    bool ok = true;
    bytes boundedMethodCount = 0u;
    for (bytes fi = 0u; fi < (*ov).fileCount; fi++) {
        readonly VexFile *f = &(*ov).files[fi];
        for (bytes mi = 0u; mi < (*f).methodCount; mi++) {
            readonly VexMethod *m = &(*f).methods[mi];
            if ((*m).isIntrinsic) {
                continue;
            }
            bool hasB = false;
            for (bytes p = 0u; p < (*m).paramCount; p++) {
                if ((*m).params[p].isBounded) {
                    hasB = true;
                    if ((*m).isAbstract) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*f).filename, (*m).params[p].line, 1u,
                                "%s:%u:1: error: [ANNOT] #bounded cannot be used on abstract method '%.*s'\n",
                                (*f).filename, (*m).params[p].line,
                                (i32) (*m).name.len, (*m).name.data);
                        ok = false;
                    }
                }
            }
            if (hasB && !(*m).isAbstract) {
                boundedMethodCount = boundedMethodCount + 1u;
            }
        }
    }

    VexDocBoundTable boundTable;
    memset(&boundTable, 0, sizeof(VexDocBoundTable));
    if (boundedMethodCount > 0u) {
        boundTable.entries = (VexMethodBoundSummary*) VexCompilerArena_alloc(
            (*ov).arena, boundedMethodCount * sizeof(VexMethodBoundSummary));
        memset(boundTable.entries, 0, boundedMethodCount * sizeof(VexMethodBoundSummary));
        boundTable.cap = boundedMethodCount;
        for (bytes fi = 0u; fi < (*ov).fileCount; fi++) {
            readonly VexFile *f = &(*ov).files[fi];
            for (bytes mi = 0u; mi < (*f).methodCount; mi++) {
                readonly VexMethod *m = &(*f).methods[mi];
                if ((*m).isIntrinsic || (*m).isAbstract) {
                    continue;
                }
                bool hasB = false;
                for (bytes p = 0u; p < (*m).paramCount; p++) {
                    if ((*m).params[p].isBounded) {
                        hasB = true;
                        break;
                    }
                }
                if (hasB && boundTable.count < boundTable.cap) {
                    VexMethodBoundSummary *e = &boundTable.entries[boundTable.count];
                    (*e).file = f;
                    (*e).method = m;
                    (*e).hasBoundedParam = true;
                    boundTable.count = boundTable.count + 1u;
                }
            }
        }
        for (bytes bi = 0u; bi < boundTable.count; bi++) {
            VexMethodBoundSummary *e = &boundTable.entries[bi];
            readonly VexMethod *visited[64];
            bytes visitCount = 1u;
            visited[0] = (*e).method;
            if (VexDoctor_stmtsReachMethod(ov, (*e).file,
                                           (*(*e).method).body, (*(*e).method).bodyCount,
                                           (*e).method, visited, &visitCount)) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*(*e).file).filename, (*(*e).method).line, 1u,
                        "%s:%u:1: proof error [PROOF]: recursive #bounded cycle involving '%.*s' is forbidden; hoist bounds outside recursion\n",
                        (*(*e).file).filename, (*(*e).method).line,
                        (i32) (*(*e).method).name.len, (*(*e).method).name.data);
                (*e).hasCycle = true;
                ok = false;
            }
        }
        bool anyChanged = true;
        for (u32 iter = 0u; anyChanged && iter < 16u; iter++) {
            anyChanged = false;
            for (bytes bi = 0u; bi < boundTable.count; bi++) {
                VexMethodBoundSummary *e = &boundTable.entries[bi];
                if ((*e).hasCycle) {
                    continue;
                }
                VexDoctor_analyzeMethod(ov, (*e).file, (*e).method, nullptr,
                                        &boundTable, e, true, &anyChanged);
            }
        }
    }

    for (bytes fi = 0u; fi < (*ov).fileCount; fi++) {
        readonly VexFile *f = &(*ov).files[fi];
        for (bytes mi = 0u; mi < (*f).methodCount; mi++) {
            readonly VexMethod *m = &(*f).methods[mi];
            if ((*m).isIntrinsic) {
                continue;
            }
            if (!VexDoctor_checkDiscreteMethod(ov, f, m)) {
                ok = false;
            }
            if ((*m).isAbstract) {
                continue;
            }
            VexMethodBoundSummary *sum = VexDoctor_findBoundSummary(&boundTable, m);
            if (!VexDoctor_analyzeMethod(ov, f, m, outMir, &boundTable, sum, false, nullptr)) {
                ok = false;
            }
        }
    }
    return ok;
}
