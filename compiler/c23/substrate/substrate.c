#include "substrate/substrate.h"
#include "instance/instance.h"

static bool substrate_fileIsPacked(readonly VexFile *f)
{
    if (!f) {
        return false;
    }
    for (bytes i = 0u; i < (*f).annotCount; i++) {
        if (VexStr_equalsC((*f).annots[i].name, "packed")) {
            return true;
        }
    }
    return false;
}

static bytes substrate_alignUp(bytes offset, bytes align)
{
    if (align <= 1u) {
        return offset;
    }
    bytes rem = offset % align;
    if (rem == 0u) {
        return offset;
    }
    return offset + (align - rem);
}

static u32 substrate_parseArrayLen(VexStr arrayLen)
{
    if (arrayLen.len == 0u || !arrayLen.data) {
        return 1u;
    }
    u64 val = 0u;
    for (bytes i = 0u; i < arrayLen.len; i++) {
        char ch = arrayLen.data[i];
        if (ch < '0' || ch > '9') {
            return 1u;
        }
        val = (val * 10u) + (u64) (ch - '0');
        if (val > 0xFFFFFFFFULL) {
            return 1u;
        }
    }
    return val > 0u ? (u32) val : 1u;
}

static fn substrate_typeSizeAlign(readonly VexOverseer *ov, VexStr typeName,
                                  bool isSlice, bool isFn, u32 depth,
                                  bytes *outSize, bytes *outAlign)
{
    if (isSlice) {
        *outSize = 16u;
        *outAlign = 8u;
        return;
    }
    if (isFn) {
        *outSize = 8u;
        *outAlign = 8u;
        return;
    }
    if (typeName.len == 0u || VexStr_equalsC(typeName, "fn") || VexStr_equalsC(typeName, "void")) {
        *outSize = 0u;
        *outAlign = 1u;
        return;
    }
    bytes pSize = Primitive_byteSize(typeName);
    if (pSize > 0u) {
        *outSize = pSize;
        *outAlign = Primitive_alignBytes(typeName);
        return;
    }
    if (VexStr_equalsC(typeName, "enum") || vex_overseer_find_enum(ov, typeName) != nullptr) {
        *outSize = 4u;
        *outAlign = 4u;
        return;
    }
    if (VexStr_equalsC(typeName, "Class")) {
        *outSize = 8u;
        *outAlign = 8u;
        return;
    }
    if (VexStr_equalsC(typeName, "any")) {
        *outSize = 24u;
        *outAlign = 8u;
        return;
    }
    if (VexStr_equalsC(typeName, "Range")) {
        *outSize = 16u;
        *outAlign = 8u;
        return;
    }
    readonly VexFile *cls = vex_overseer_find_class(ov, typeName);
    if (cls && (*cls).isAbstract) {
        *outSize = 24u;
        *outAlign = 8u;
        return;
    }
    if (cls && ((*cls).isScalar || (*cls).isPrimitive) && (*cls).hasStruct && depth < 16u) {
        bool packed = substrate_fileIsPacked(cls);
        bytes off = 0u;
        bytes maxA = 1u;
        if ((*cls).inheritsStruct && (*cls).parentName.len > 0u) {
            readonly VexFile *parent = vex_overseer_find_class(ov, (*cls).parentName);
            if (parent && (*parent).hasStruct) {
                bytes ps = 0u;
                bytes pa = 1u;
                substrate_typeSizeAlign(ov, (*parent).className, false, false, depth + 1u, &ps, &pa);
                bytes effPa = packed ? 1u : pa;
                if (effPa > maxA) {
                    maxA = effPa;
                }
                off = ps;
            }
        }
        for (bytes i = 0u; i < (*cls).fieldCount; i++) {
            bytes fs = 0u;
            bytes fa = 1u;
            substrate_typeSizeAlign(ov, (*cls).fields[i].typeName, (*cls).fields[i].isSlice,
                                    (*cls).fields[i].isFnField, depth + 1u, &fs, &fa);
            u32 arrLen = substrate_parseArrayLen((*cls).fields[i].arrayLen);
            fs = fs * (bytes) arrLen;
            bytes effA = packed ? 1u : fa;
            if (effA > maxA) {
                maxA = effA;
            }
            off = substrate_alignUp(off, effA) + fs;
        }
        *outSize = substrate_alignUp(off, maxA);
        *outAlign = maxA;
        return;
    }
    *outSize = 16u;
    *outAlign = 8u;
}

static bool substrate_computeClassLayoutDepth(readonly VexOverseer *ov, readonly VexFile *f,
                                            VexCompilerArena *arena, u32 depth,
                                            SubstrateFieldLayout **outFields, bytes *outFieldCount,
                                            bytes *outSizeBytes, bytes *outAlignBytes,
                                            bytes *outPaddingBytes)
{
    if (!ov || !f || depth >= 16u) {
        return false;
    }
    bool packed = substrate_fileIsPacked(f);
    bytes off = 0u;
    bytes rawFields = 0u;
    bytes maxA = 1u;

    readonly VexFile *parent = nullptr;
    bytes baseSize = 0u;
    bytes baseAlign = 1u;
    bytes basePad = 0u;
    if ((*f).inheritsStruct && (*f).parentName.len > 0u) {
        parent = vex_overseer_find_class(ov, (*f).parentName);
        if (parent && (*parent).hasStruct) {
            if (!substrate_computeClassLayoutDepth(ov, parent, nullptr, depth + 1u,
                                                   nullptr, nullptr,
                                                   &baseSize, &baseAlign, &basePad)) {
                return false;
            }
            bytes effBa = packed ? 1u : baseAlign;
            if (effBa > maxA) {
                maxA = effBa;
            }
            off = baseSize;
            rawFields = baseSize > basePad ? (baseSize - basePad) : 0u;
        } else {
            parent = nullptr;
        }
    }

    bool wantFields = (arena != nullptr && outFields != nullptr && outFieldCount != nullptr);
    bytes totalSlots = (*f).fieldCount + (parent != nullptr ? 1u : 0u);
    SubstrateFieldLayout *arr = nullptr;
    bytes slotIdx = 0u;
    if (wantFields && totalSlots > 0u) {
        arr = (SubstrateFieldLayout*) VexCompilerArena_alloc(
            arena, totalSlots * sizeof(SubstrateFieldLayout));
    }
    if (wantFields && parent != nullptr && arr != nullptr) {
        arr[slotIdx].name = (*parent).className;
        arr[slotIdx].offsetBytes = 0u;
        arr[slotIdx].sizeBytes = baseSize;
        arr[slotIdx].alignBytes = packed ? 1u : baseAlign;
        arr[slotIdx].arrayLen = 1u;
        slotIdx = slotIdx + 1u;
    }

    for (bytes i = 0u; i < (*f).fieldCount; i++) {
        bytes fs = 0u;
        bytes fa = 1u;
        substrate_typeSizeAlign(ov, (*f).fields[i].typeName, (*f).fields[i].isSlice,
                                (*f).fields[i].isFnField, depth + 1u, &fs, &fa);
        u32 arrLen = substrate_parseArrayLen((*f).fields[i].arrayLen);
        bytes fieldTotal = fs * (bytes) arrLen;
        bytes effA = packed ? 1u : fa;
        if (effA > maxA) {
            maxA = effA;
        }
        bytes fieldOff = substrate_alignUp(off, effA);
        if (wantFields && arr != nullptr) {
            arr[slotIdx].name = (*f).fields[i].name;
            arr[slotIdx].offsetBytes = fieldOff;
            arr[slotIdx].sizeBytes = fieldTotal;
            arr[slotIdx].alignBytes = effA;
            arr[slotIdx].arrayLen = arrLen;
            slotIdx = slotIdx + 1u;
        }
        off = fieldOff + fieldTotal;
        rawFields = rawFields + fieldTotal;
    }

    bytes total = substrate_alignUp(off, maxA);
    bytes pad = total > rawFields ? (total - rawFields) : 0u;
    if (outFields != nullptr) {
        *outFields = arr;
    }
    if (outFieldCount != nullptr) {
        *outFieldCount = slotIdx;
    }
    if (outSizeBytes != nullptr) {
        *outSizeBytes = total;
    }
    if (outAlignBytes != nullptr) {
        *outAlignBytes = maxA;
    }
    if (outPaddingBytes != nullptr) {
        *outPaddingBytes = pad;
    }
    return true;
}

bool Substrate_computeClassLayout(readonly VexOverseer *ov, readonly VexFile *f,
                                  VexCompilerArena *arena,
                                  SubstrateFieldLayout **outFields, bytes *outFieldCount,
                                  bytes *outSizeBytes, bytes *outAlignBytes,
                                  bytes *outPaddingBytes)
{
    return substrate_computeClassLayoutDepth(ov, f, arena, 0u, outFields, outFieldCount,
                                             outSizeBytes, outAlignBytes, outPaddingBytes);
}

static fn substrate_computeStructLayout(readonly VexOverseer *ov, bytes fileIdx,
                                        SubstrateStructLayout *out)
{
    readonly VexFile *f = &(*ov).files[fileIdx];
    bool packed = substrate_fileIsPacked(f);
    (*out).fileIdx = fileIdx;
    (*out).className = (*f).className;
    (*out).isPacked = packed;
    (*out).isScalar = (*f).isScalar;
    bytes total = 0u;
    bytes maxA = 1u;
    bytes pad = 0u;
    Substrate_computeClassLayout(ov, f, nullptr, nullptr, nullptr, &total, &maxA, &pad);
    (*out).sizeBytes = total;
    (*out).alignBytes = maxA;
    (*out).paddingBytes = pad;
}

static bytes substrate_findStructSize(readonly SubstrateReport *rep, VexStr className)
{
    for (bytes i = 0u; i < (*rep).structCount; i++) {
        if (VexStr_equals((*rep).structs[i].className, className)) {
            return substrate_alignUp((*rep).structs[i].sizeBytes, 16u);
        }
    }
    return 0u;
}

static bytes substrate_findMethodIndex(readonly SubstrateReport *rep, VexStr className, VexStr methodName)
{
    for (bytes i = 0u; i < (*rep).methodCount; i++) {
        if (VexStr_equals((*rep).methods[i].className, className) &&
            VexStr_equals((*rep).methods[i].methodName, methodName)) {
            return i;
        }
    }
    return (bytes) -1;
}

static fn substrate_collectLocalStmts(readonly VexOverseer *ov, VexStmt *readonly *stmts,
                                      bytes count, bytes *frameBytes, bytes *maxAlign)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL: {
                bytes sz = 0u;
                bytes al = 1u;
                substrate_typeSizeAlign(ov, (*s).as.varDecl.typeName, (*s).as.varDecl.isSlice,
                                        (*s).as.varDecl.isFnVar, 0u, &sz, &al);
                if (al > *maxAlign) {
                    *maxAlign = al;
                }
                *frameBytes = substrate_alignUp(*frameBytes, al) + sz;
                break;
            }
            case VEX_STMT_IF:
                substrate_collectLocalStmts(ov, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, frameBytes, maxAlign);
                substrate_collectLocalStmts(ov, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, frameBytes, maxAlign);
                break;
            case VEX_STMT_WHILE:
                substrate_collectLocalStmts(ov, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, frameBytes, maxAlign);
                break;
            case VEX_STMT_FOR_C:
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    bytes sz = 0u;
                    bytes al = 1u;
                    substrate_typeSizeAlign(ov, (*s).as.forC.inits[k].typeName, (*s).as.forC.inits[k].isSlice,
                                            false, 0u, &sz, &al);
                    if (al > *maxAlign) {
                        *maxAlign = al;
                    }
                    *frameBytes = substrate_alignUp(*frameBytes, al) + sz;
                }
                substrate_collectLocalStmts(ov, (*s).as.forC.body, (*s).as.forC.bodyCount, frameBytes, maxAlign);
                break;
            case VEX_STMT_FOR_IN: {
                bytes sz = 0u;
                bytes al = 1u;
                substrate_typeSizeAlign(ov, (*s).as.forIn.typeName, (*s).as.forIn.isSlice, false, 0u, &sz, &al);
                if (al > *maxAlign) {
                    *maxAlign = al;
                }
                *frameBytes = substrate_alignUp(*frameBytes, al) + sz;
                substrate_collectLocalStmts(ov, (*s).as.forIn.body, (*s).as.forIn.bodyCount, frameBytes, maxAlign);
                break;
            }
            case VEX_STMT_SWITCH:
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    substrate_collectLocalStmts(ov, (*s).as.switchStmt.cases[c].body,
                                                (*s).as.switchStmt.cases[c].bodyCount, frameBytes, maxAlign);
                }
                break;
            case VEX_STMT_BLOCK:
                substrate_collectLocalStmts(ov, (*s).as.block.stmts, (*s).as.block.count, frameBytes, maxAlign);
                break;
            default:
                break;
        }
    }
}

static fn substrate_analyzeMethod(SubstrateReport *rep, readonly VexOverseer *ov, bytes mIdx);

static fn substrate_mergeSeq(SubstrateBounds *acc, SubstrateBounds step)
{
    if (step.minStack > (*acc).minStack) {
        (*acc).minStack = step.minStack;
    }
    if (step.maxStack > (*acc).maxStack) {
        (*acc).maxStack = step.maxStack;
    }
    (*acc).minHeap = (*acc).minHeap + step.minHeap;
    (*acc).maxHeap = (*acc).maxHeap + step.maxHeap;
    if (step.recursive) {
        (*acc).recursive = true;
    }
    if (step.unboundedHeap) {
        (*acc).unboundedHeap = true;
    }
}

static fn substrate_evalExpr(SubstrateReport *rep, readonly VexOverseer *ov,
                             readonly VexFile *curFile, readonly VexExpr *e,
                             SubstrateBounds *out)
{
    if (!e) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_CALL: {
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                substrate_evalExpr(rep, ov, curFile, (*e).as.call.args[i], out);
            }
            readonly VexExpr *cal = (*e).as.call.callee;
            if (!cal) {
                break;
            }
            if ((*cal).kind == VEX_EXPR_IDENT) {
                VexStr cname = (*cal).as.lit;
                readonly VexFile *targetCls = vex_overseer_find_class(ov, cname);
                if (targetCls) {
                    if (!(*targetCls).isScalar && !(*targetCls).isPrimitive && (*targetCls).hasStruct) {
                        bytes allocSz = substrate_findStructSize(rep, cname);
                        if (allocSz == 0u) {
                            allocSz = 16u;
                        }
                        (*out).minHeap = (*out).minHeap + allocSz;
                        (*out).maxHeap = (*out).maxHeap + allocSz;
                    }
                    if (VexStr_equalsC(cname, "Array") || VexStr_equalsC(cname, "Virtual") ||
                        VexStr_equalsC(cname, "Secure") || VexStr_equalsC(cname, "Transient")) {
                        (*out).unboundedHeap = true;
                    }
                    bytes ctorIdx = substrate_findMethodIndex(rep, cname, VexStr_fromC("construct"));
                    if (ctorIdx != (bytes) -1) {
                        substrate_analyzeMethod(rep, ov, ctorIdx);
                        SubstrateBounds cb;
                        cb.minStack = (*rep).methods[ctorIdx].minStackBytes;
                        cb.maxStack = (*rep).methods[ctorIdx].maxStackBytes;
                        cb.minHeap = (*rep).methods[ctorIdx].minHeapBytes;
                        cb.maxHeap = (*rep).methods[ctorIdx].maxHeapBytes;
                        cb.recursive = (*rep).methods[ctorIdx].isRecursive;
                        cb.unboundedHeap = (*rep).methods[ctorIdx].hasUnboundedHeap;
                        substrate_mergeSeq(out, cb);
                    }
                } else if (curFile) {
                    bytes mi = substrate_findMethodIndex(rep, (*curFile).className, cname);
                    if (mi != (bytes) -1) {
                        substrate_analyzeMethod(rep, ov, mi);
                        SubstrateBounds cb;
                        cb.minStack = (*rep).methods[mi].minStackBytes;
                        cb.maxStack = (*rep).methods[mi].maxStackBytes;
                        cb.minHeap = (*rep).methods[mi].minHeapBytes;
                        cb.maxHeap = (*rep).methods[mi].maxHeapBytes;
                        cb.recursive = (*rep).methods[mi].isRecursive;
                        cb.unboundedHeap = (*rep).methods[mi].hasUnboundedHeap;
                        substrate_mergeSeq(out, cb);
                    }
                }
            } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
                readonly VexExpr *obj = (*cal).as.member.object;
                VexStr fld = (*cal).as.member.field;
                substrate_evalExpr(rep, ov, curFile, obj, out);
                VexStr ownerCls = VexStr_fromParts(nullptr, 0u);
                if ((*obj).kind == VEX_EXPR_SELF && curFile) {
                    ownerCls = (*curFile).className;
                } else if ((*obj).kind == VEX_EXPR_IDENT) {
                    readonly VexFile *oc = vex_overseer_find_class(ov, (*obj).as.lit);
                    if (oc) {
                        ownerCls = (*oc).className;
                    }
                }
                if (ownerCls.len > 0u) {
                    bytes mi = substrate_findMethodIndex(rep, ownerCls, fld);
                    if (mi != (bytes) -1) {
                        substrate_analyzeMethod(rep, ov, mi);
                        SubstrateBounds cb;
                        cb.minStack = (*rep).methods[mi].minStackBytes;
                        cb.maxStack = (*rep).methods[mi].maxStackBytes;
                        cb.minHeap = (*rep).methods[mi].minHeapBytes;
                        cb.maxHeap = (*rep).methods[mi].maxHeapBytes;
                        cb.recursive = (*rep).methods[mi].isRecursive;
                        cb.unboundedHeap = (*rep).methods[mi].hasUnboundedHeap;
                        substrate_mergeSeq(out, cb);
                    }
                }
            }
            break;
        }
        case VEX_EXPR_BINARY:
            substrate_evalExpr(rep, ov, curFile, (*e).as.binary.left, out);
            substrate_evalExpr(rep, ov, curFile, (*e).as.binary.right, out);
            break;
        case VEX_EXPR_UNARY:
            substrate_evalExpr(rep, ov, curFile, (*e).as.unary.operand, out);
            break;
        case VEX_EXPR_POSTFIX:
            substrate_evalExpr(rep, ov, curFile, (*e).as.postfix.operand, out);
            break;
        case VEX_EXPR_CAST:
            substrate_evalExpr(rep, ov, curFile, (*e).as.cast.operand, out);
            break;
        case VEX_EXPR_MEMBER:
            substrate_evalExpr(rep, ov, curFile, (*e).as.member.object, out);
            break;
        case VEX_EXPR_INDEX:
            substrate_evalExpr(rep, ov, curFile, (*e).as.index.object, out);
            substrate_evalExpr(rep, ov, curFile, (*e).as.index.index, out);
            break;
        case VEX_EXPR_SLICE:
            substrate_evalExpr(rep, ov, curFile, (*e).as.slice.object, out);
            substrate_evalExpr(rep, ov, curFile, (*e).as.slice.start, out);
            substrate_evalExpr(rep, ov, curFile, (*e).as.slice.end, out);
            substrate_evalExpr(rep, ov, curFile, (*e).as.slice.step, out);
            break;
        case VEX_EXPR_TERNARY: {
            substrate_evalExpr(rep, ov, curFile, (*e).as.ternary.cond, out);
            SubstrateBounds tB;
            SubstrateBounds eB;
            memset(&tB, 0, sizeof(SubstrateBounds));
            memset(&eB, 0, sizeof(SubstrateBounds));
            substrate_evalExpr(rep, ov, curFile, (*e).as.ternary.thenExpr, &tB);
            substrate_evalExpr(rep, ov, curFile, (*e).as.ternary.elseExpr, &eB);
            SubstrateBounds joined;
            joined.minStack = tB.minStack < eB.minStack ? tB.minStack : eB.minStack;
            joined.maxStack = tB.maxStack > eB.maxStack ? tB.maxStack : eB.maxStack;
            joined.minHeap = tB.minHeap < eB.minHeap ? tB.minHeap : eB.minHeap;
            joined.maxHeap = tB.maxHeap > eB.maxHeap ? tB.maxHeap : eB.maxHeap;
            joined.recursive = tB.recursive || eB.recursive;
            joined.unboundedHeap = tB.unboundedHeap || eB.unboundedHeap;
            substrate_mergeSeq(out, joined);
            break;
        }
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                substrate_evalExpr(rep, ov, curFile, (*e).as.viewLit.items[i], out);
            }
            break;
        default:
            break;
    }
}

static fn substrate_evalStmts(SubstrateReport *rep, readonly VexOverseer *ov,
                              readonly VexFile *curFile, VexStmt *readonly *stmts,
                              bytes count, SubstrateBounds *out)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL:
                substrate_evalExpr(rep, ov, curFile, (*s).as.varDecl.init, out);
                break;
            case VEX_STMT_ASSIGN:
                substrate_evalExpr(rep, ov, curFile, (*s).as.assign.target, out);
                substrate_evalExpr(rep, ov, curFile, (*s).as.assign.value, out);
                break;
            case VEX_STMT_RETURN:
                substrate_evalExpr(rep, ov, curFile, (*s).as.ret.value, out);
                break;
            case VEX_STMT_EXPR:
                substrate_evalExpr(rep, ov, curFile, (*s).as.exprStmt.expr, out);
                break;
            case VEX_STMT_IF: {
                substrate_evalExpr(rep, ov, curFile, (*s).as.ifStmt.cond, out);
                SubstrateBounds tB;
                SubstrateBounds eB;
                memset(&tB, 0, sizeof(SubstrateBounds));
                memset(&eB, 0, sizeof(SubstrateBounds));
                substrate_evalStmts(rep, ov, curFile, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, &tB);
                if ((*s).as.ifStmt.elseCount > 0u) {
                    substrate_evalStmts(rep, ov, curFile, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, &eB);
                }
                SubstrateBounds joined;
                joined.minStack = tB.minStack < eB.minStack ? tB.minStack : eB.minStack;
                joined.maxStack = tB.maxStack > eB.maxStack ? tB.maxStack : eB.maxStack;
                joined.minHeap = tB.minHeap < eB.minHeap ? tB.minHeap : eB.minHeap;
                joined.maxHeap = tB.maxHeap > eB.maxHeap ? tB.maxHeap : eB.maxHeap;
                joined.recursive = tB.recursive || eB.recursive;
                joined.unboundedHeap = tB.unboundedHeap || eB.unboundedHeap;
                substrate_mergeSeq(out, joined);
                break;
            }
            case VEX_STMT_WHILE: {
                substrate_evalExpr(rep, ov, curFile, (*s).as.whileStmt.cond, out);
                SubstrateBounds bB;
                memset(&bB, 0, sizeof(SubstrateBounds));
                substrate_evalStmts(rep, ov, curFile, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, &bB);
                if (bB.maxStack > (*out).maxStack) {
                    (*out).maxStack = bB.maxStack;
                }
                if (bB.maxHeap > 0u || bB.unboundedHeap) {
                    (*out).maxHeap = (*out).maxHeap + bB.maxHeap;
                    (*out).unboundedHeap = true;
                }
                if (bB.recursive) {
                    (*out).recursive = true;
                }
                break;
            }
            case VEX_STMT_FOR_C: {
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    substrate_evalExpr(rep, ov, curFile, (*s).as.forC.inits[k].init, out);
                }
                substrate_evalExpr(rep, ov, curFile, (*s).as.forC.cond, out);
                SubstrateBounds bB;
                memset(&bB, 0, sizeof(SubstrateBounds));
                substrate_evalStmts(rep, ov, curFile, (*s).as.forC.body, (*s).as.forC.bodyCount, &bB);
                if (bB.maxStack > (*out).maxStack) {
                    (*out).maxStack = bB.maxStack;
                }
                if (bB.maxHeap > 0u || bB.unboundedHeap) {
                    (*out).maxHeap = (*out).maxHeap + bB.maxHeap;
                    (*out).unboundedHeap = true;
                }
                if (bB.recursive) {
                    (*out).recursive = true;
                }
                break;
            }
            case VEX_STMT_FOR_IN: {
                substrate_evalExpr(rep, ov, curFile, (*s).as.forIn.iterable, out);
                SubstrateBounds bB;
                memset(&bB, 0, sizeof(SubstrateBounds));
                substrate_evalStmts(rep, ov, curFile, (*s).as.forIn.body, (*s).as.forIn.bodyCount, &bB);
                if (bB.maxStack > (*out).maxStack) {
                    (*out).maxStack = bB.maxStack;
                }
                if (bB.maxHeap > 0u || bB.unboundedHeap) {
                    (*out).maxHeap = (*out).maxHeap + bB.maxHeap;
                    (*out).unboundedHeap = true;
                }
                if (bB.recursive) {
                    (*out).recursive = true;
                }
                break;
            }
            case VEX_STMT_SWITCH: {
                substrate_evalExpr(rep, ov, curFile, (*s).as.switchStmt.expr, out);
                bool hasDefault = false;
                bool first = true;
                SubstrateBounds joined;
                memset(&joined, 0, sizeof(SubstrateBounds));
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    if ((*s).as.switchStmt.cases[c].isDefault) {
                        hasDefault = true;
                    }
                    SubstrateBounds cB;
                    memset(&cB, 0, sizeof(SubstrateBounds));
                    substrate_evalStmts(rep, ov, curFile, (*s).as.switchStmt.cases[c].body,
                                        (*s).as.switchStmt.cases[c].bodyCount, &cB);
                    if (first) {
                        joined = cB;
                        first = false;
                    } else {
                        if (cB.minStack < joined.minStack) {
                            joined.minStack = cB.minStack;
                        }
                        if (cB.maxStack > joined.maxStack) {
                            joined.maxStack = cB.maxStack;
                        }
                        if (cB.minHeap < joined.minHeap) {
                            joined.minHeap = cB.minHeap;
                        }
                        if (cB.maxHeap > joined.maxHeap) {
                            joined.maxHeap = cB.maxHeap;
                        }
                        joined.recursive = joined.recursive || cB.recursive;
                        joined.unboundedHeap = joined.unboundedHeap || cB.unboundedHeap;
                    }
                }
                if (!hasDefault) {
                    joined.minStack = 0u;
                    joined.minHeap = 0u;
                }
                substrate_mergeSeq(out, joined);
                break;
            }
            case VEX_STMT_BLOCK:
                substrate_evalStmts(rep, ov, curFile, (*s).as.block.stmts, (*s).as.block.count, out);
                break;
            default:
                break;
        }
    }
}

static fn substrate_analyzeMethod(SubstrateReport *rep, readonly VexOverseer *ov, bytes mIdx)
{
    SubstrateMethodFootprint *mf = &(*rep).methods[mIdx];
    if ((*mf).visitState == 2u) {
        return;
    }
    if ((*mf).visitState == 1u) {
        (*mf).isRecursive = true;
        return;
    }
    (*mf).visitState = 1u;

    readonly VexFile *f = &(*ov).files[(*mf).fileIdx];
    readonly VexMethod *m = &(*f).methods[(*mf).methodIdx];

    bytes frame = 16u;
    bytes maxAlign = 16u;
    for (bytes p = 0u; p < (*m).paramCount; p++) {
        bytes sz = 16u;
        bytes al = 8u;
        if (!(*m).params[p].isSelf) {
            substrate_typeSizeAlign(ov, (*m).params[p].typeName, (*m).params[p].isSlice,
                                    (*m).params[p].isFnParam, 0u, &sz, &al);
        }
        if (al > maxAlign) {
            maxAlign = al;
        }
        frame = substrate_alignUp(frame, al) + sz;
    }
    if (!(*m).isIntrinsic && !(*m).isAbstract) {
        substrate_collectLocalStmts(ov, (*m).body, (*m).bodyCount, &frame, &maxAlign);
    }
    frame = substrate_alignUp(frame, 16u);
    (*mf).localStackBytes = frame;

    SubstrateBounds body;
    memset(&body, 0, sizeof(SubstrateBounds));
    if (!(*m).isIntrinsic && !(*m).isAbstract) {
        substrate_evalStmts(rep, ov, f, (*m).body, (*m).bodyCount, &body);
    }
    (*mf).minStackBytes = frame + body.minStack;
    (*mf).maxStackBytes = frame + body.maxStack;
    (*mf).minHeapBytes = body.minHeap;
    (*mf).maxHeapBytes = body.maxHeap;
    if (body.recursive) {
        (*mf).isRecursive = true;
    }
    (*mf).hasUnboundedHeap = body.unboundedHeap;
    (*mf).visitState = 2u;
}

bool Substrate_analyze(SubstrateReport *report, VexCompilerArena *arena, readonly VexOverseer *ov)
{
    if (!report || !arena || !ov) {
        return false;
    }
    memset(report, 0, sizeof(SubstrateReport));

    bytes structCount = 0u;
    bytes methodCount = 0u;
    bytes staticGlobals = 0u;
    for (bytes fi = 0u; fi < (*ov).fileCount; fi++) {
        readonly VexFile *f = &(*ov).files[fi];
        if ((*f).hasStruct) {
            structCount = structCount + 1u;
        }
        for (bytes mi = 0u; mi < (*f).methodCount; mi++) {
            if (vex_overseer_is_method_live(ov, fi, mi)) {
                methodCount = methodCount + 1u;
            }
        }
        for (bytes mv = 0u; mv < (*f).modVarCount; mv++) {
            if ((*f).modVars[mv].isIntrinsic) {
                continue;
            }
            bytes sz = 0u;
            bytes al = 1u;
            substrate_typeSizeAlign(ov, (*f).modVars[mv].typeName, (*f).modVars[mv].isSlice,
                                    false, 0u, &sz, &al);
            staticGlobals = substrate_alignUp(staticGlobals, al) + sz;
        }
    }
    (*report).staticGlobalsBytes = staticGlobals;

    if (structCount > 0u) {
        (*report).structs = (SubstrateStructLayout*) VexCompilerArena_alloc(
            arena, structCount * sizeof(SubstrateStructLayout));
        bytes si = 0u;
        for (bytes fi = 0u; fi < (*ov).fileCount; fi++) {
            if ((*ov).files[fi].hasStruct) {
                substrate_computeStructLayout(ov, fi, &(*report).structs[si]);
                si = si + 1u;
            }
        }
        (*report).structCount = structCount;
    }

    if (methodCount > 0u) {
        (*report).methods = (SubstrateMethodFootprint*) VexCompilerArena_alloc(
            arena, methodCount * sizeof(SubstrateMethodFootprint));
        bytes idx = 0u;
        for (bytes fi = 0u; fi < (*ov).fileCount; fi++) {
            readonly VexFile *f = &(*ov).files[fi];
            for (bytes mi = 0u; mi < (*f).methodCount; mi++) {
                if (!vex_overseer_is_method_live(ov, fi, mi)) {
                    continue;
                }
                SubstrateMethodFootprint *mf = &(*report).methods[idx];
                (*mf).fileIdx = fi;
                (*mf).methodIdx = mi;
                (*mf).className = (*f).className;
                (*mf).methodName = (*f).methods[mi].isConstruct
                                       ? VexStr_fromC("construct")
                                       : (*f).methods[mi].name;
                (*mf).isHotcode = (*f).methods[mi].isHotcode;
                (*mf).isColdcode = (*f).methods[mi].isColdcode || (*f).isColdcode;
                idx = idx + 1u;
            }
        }
        (*report).methodCount = methodCount;
    }

    for (bytes i = 0u; i < (*report).methodCount; i++) {
        substrate_analyzeMethod(report, ov, i);
    }

    bytes mainIdx = (bytes) -1;
    if ((*ov).fileCount > 0u) {
        mainIdx = substrate_findMethodIndex(report, (*ov).files[0].className, VexStr_fromC("main"));
    }
    if (mainIdx != (bytes) -1) {
        readonly SubstrateMethodFootprint *em = &(*report).methods[mainIdx];
        (*report).appMinStackBytes = (*em).minStackBytes;
        (*report).appMaxStackBytes = (*em).maxStackBytes;
        (*report).appMinHeapBytes = (*em).minHeapBytes;
        (*report).appMaxHeapBytes = (*em).maxHeapBytes;
        (*report).hasUnboundedStack = (*em).isRecursive;
        (*report).hasUnboundedHeap = (*em).hasUnboundedHeap;
    } else {
        for (bytes i = 0u; i < (*report).methodCount; i++) {
            readonly SubstrateMethodFootprint *mf = &(*report).methods[i];
            if (i == 0u || (*mf).minStackBytes < (*report).appMinStackBytes) {
                (*report).appMinStackBytes = (*mf).minStackBytes;
            }
            if ((*mf).maxStackBytes > (*report).appMaxStackBytes) {
                (*report).appMaxStackBytes = (*mf).maxStackBytes;
            }
            if (i == 0u || (*mf).minHeapBytes < (*report).appMinHeapBytes) {
                (*report).appMinHeapBytes = (*mf).minHeapBytes;
            }
            if ((*mf).maxHeapBytes > (*report).appMaxHeapBytes) {
                (*report).appMaxHeapBytes = (*mf).maxHeapBytes;
            }
            if ((*mf).isRecursive) {
                (*report).hasUnboundedStack = true;
            }
            if ((*mf).hasUnboundedHeap) {
                (*report).hasUnboundedHeap = true;
            }
        }
    }

    (*report).appLowestTotalBytes = (*report).staticGlobalsBytes +
                                    (*report).appMinStackBytes +
                                    (*report).appMinHeapBytes;
    (*report).appLargestTotalBytes = (*report).staticGlobalsBytes +
                                     (*report).appMaxStackBytes +
                                     (*report).appMaxHeapBytes;
    return true;
}

fn Substrate_printReport(readonly SubstrateReport *report, FILE *out)
{
    if (!report || !out) {
        return;
    }
    fprintf(out, "=== vex substrate footprint report ===\n");
    if ((*report).structCount > 0u) {
        fprintf(out, "\n[structs]\n");
        for (bytes i = 0u; i < (*report).structCount; i++) {
            readonly SubstrateStructLayout *s = &(*report).structs[i];
            fprintf(out, "  %-24.*s size=%zu B  align=%zu B  padding=%zu B%s%s\n",
                    (i32) (*s).className.len, (*s).className.data,
                    (*s).sizeBytes, (*s).alignBytes, (*s).paddingBytes,
                    (*s).isPacked ? "  #packed" : "",
                    (*s).isScalar ? "  #scalar" : "");
        }
    }
    if ((*report).methodCount > 0u) {
        fprintf(out, "\n[functions]\n");
        for (bytes i = 0u; i < (*report).methodCount; i++) {
            readonly SubstrateMethodFootprint *m = &(*report).methods[i];
            fprintf(out, "  %.*s.%.*s: local=%zu B | stack=[%zu..%zu] B%s | heap=[%zu..%zu] B%s%s%s\n",
                    (i32) (*m).className.len, (*m).className.data,
                    (i32) (*m).methodName.len, (*m).methodName.data,
                    (*m).localStackBytes,
                    (*m).minStackBytes, (*m).maxStackBytes,
                    (*m).isRecursive ? " (recursive)" : "",
                    (*m).minHeapBytes, (*m).maxHeapBytes,
                    (*m).hasUnboundedHeap ? " (+dynamic)" : "",
                    (*m).isHotcode ? " #hotcode" : "",
                    (*m).isColdcode ? " #coldcode" : "");
        }
    }
    fprintf(out, "\n[application]\n");
    fprintf(out, "  static globals:            %zu B\n", (*report).staticGlobalsBytes);
    fprintf(out, "  stack footprint (min..max): %zu..%zu B%s\n",
            (*report).appMinStackBytes, (*report).appMaxStackBytes,
            (*report).hasUnboundedStack ? " (recursive)" : "");
    fprintf(out, "  heap footprint  (min..max): %zu..%zu B%s\n",
            (*report).appMinHeapBytes, (*report).appMaxHeapBytes,
            (*report).hasUnboundedHeap ? " (+dynamic)" : "");
    fprintf(out, "  lowest substrate footprint:  %zu B\n", (*report).appLowestTotalBytes);
    fprintf(out, "  largest substrate footprint: %zu B%s\n",
            (*report).appLargestTotalBytes,
            ((*report).hasUnboundedStack || (*report).hasUnboundedHeap) ? " (unbounded upper)" : "");
}
