#include "check/check.h"
#include <ctype.h>
#include <math.h>
#include <stdarg.h>

static fn VexCheck_checkPrintfCall(VexScope *sc, readonly VexExpr *e)
{
    bytes argc = (*e).as.call.argCount;
    if (argc == 0u) {
        vex_err_fmt_console_printf_requires_format_string((*sc).filename, (u32)((*e).line), (u32)((*e).col));
        (*sc).hadError = true;
        return;
    }
    readonly VexExpr *fmt = (*e).as.call.args[0];
    if (!fmt || (*fmt).kind != VEX_EXPR_STRING || (*fmt).as.lit.len < 2u) {
        vex_err_fmt_console_printf_format_argument_must((*sc).filename, (u32)((*e).line), (u32)((*e).col));
        (*sc).hadError = true;
        return;
    }
    string s = (*fmt).as.lit.data;
    bytes len = (*fmt).as.lit.len;
    bytes expectedArgs = 0u;
    for (bytes i = 1u; i + 1u < len; i++) {
        char ch = s[i];
        if (ch == '\\') {
            if (i + 2u < len) {
                i = i + 1u;
            }
            continue;
        }
        if (ch != '%') {
            continue;
        }
        i = i + 1u;
        if (i + 1u >= len) {
            vex_err_fmt_incomplete_specifier_console_printf((*sc).filename, (u32)((*e).line), (u32)((*e).col));
            (*sc).hadError = true;
            return;
        }
        if (s[i] == '%') {
            continue;
        }
        while (i + 1u < len &&
               (s[i] == '-' || s[i] == '+' || s[i] == ' ' || s[i] == '#' || s[i] == '0')) {
            i = i + 1u;
        }
        if (i + 1u < len && s[i] == '*') {
            expectedArgs = expectedArgs + 1u;
            i = i + 1u;
        } else {
            while (i + 1u < len && s[i] >= '0' && s[i] <= '9') {
                i = i + 1u;
            }
        }
        if (i + 1u < len && s[i] == '.') {
            i = i + 1u;
            if (i + 1u < len && s[i] == '*') {
                expectedArgs = expectedArgs + 1u;
                i = i + 1u;
            } else {
                while (i + 1u < len && s[i] >= '0' && s[i] <= '9') {
                    i = i + 1u;
                }
            }
        }
        if (i + 1u < len) {
            if ((s[i] == 'h' && i + 2u < len && s[i + 1u] == 'h') ||
                (s[i] == 'l' && i + 2u < len && s[i + 1u] == 'l')) {
                i = i + 2u;
            } else if (s[i] == 'h' || s[i] == 'l' || s[i] == 'j' ||
                       s[i] == 'z' || s[i] == 't' || s[i] == 'L') {
                i = i + 1u;
            }
        }
        if (i + 1u >= len) {
            vex_err_fmt_incomplete_specifier_console_printf((*sc).filename, (u32)((*e).line), (u32)((*e).col));
            (*sc).hadError = true;
            return;
        }
        char conv = s[i];
        if (conv == 'n') {
            vex_err_fmt_format_specifier_forbidden_console_printf((*sc).filename, (u32)((*e).line), (u32)((*e).col));
            (*sc).hadError = true;
            return;
        }
        if (conv == 'd' || conv == 'i' || conv == 'u' || conv == 'o' ||
            conv == 'x' || conv == 'X' || conv == 'f' || conv == 'F' ||
            conv == 'e' || conv == 'E' || conv == 'g' || conv == 'G' ||
            conv == 'a' || conv == 'A' || conv == 'c' || conv == 's' ||
            conv == 'p' || conv == 'b' || conv == 'B') {
            expectedArgs = expectedArgs + 1u;
            if (expectedArgs < argc) {
                VexInferredType at = VexCheck_inferType(sc, (*e).as.call.args[expectedArgs]);
                if (at.isKnown && !VexStr_equalsC(at.name, "any") && !VexCheck_isPrimWrapperType(sc, at.name)) {
                    bool badFmt = false;
                    if (conv == 's') {
                        badFmt = at.isSlice || (!VexStr_equalsC(at.name, "string") && !VexStr_equalsC(at.name, "null"));
                    } else if (conv == 'f' || conv == 'F' || conv == 'e' || conv == 'E' ||
                               conv == 'g' || conv == 'G' || conv == 'a' || conv == 'A') {
                        badFmt = at.isSlice || (!VexCheck_isFloatType(at.name) && !VexStr_equalsC(at.name, "float_lit"));
                    } else if (conv == 'd' || conv == 'i' || conv == 'u' || conv == 'o' ||
                               conv == 'x' || conv == 'X' || conv == 'b' || conv == 'B') {
                        badFmt = at.isSlice || (!VexCheck_isIntType(at.name) && !VexStr_equalsC(at.name, "int_lit") &&
                                                !VexStr_equalsC(at.name, "bool") && !VexStr_equalsC(at.name, "utf8") &&
                                                !vex_prim_is_bits(at.name) &&
                                                !VexCheck_isEnumType(sc, at.name));
                    }
                    if (badFmt) {
                        vex_err_fmt_type_specifier_does_not_match_argument((*sc).filename, (u32)((*e).line), (u32)((*e).col), (char)(conv), (bytes)(expectedArgs), VexStr_fromParts(at.name.data, (bytes)((i32) at.name.len)), at.isSlice ? "[]" : "");
                        (*sc).hadError = true;
                    }
                }
            }
        } else {
            vex_err_fmt_unknown_format_specifier_console_printf((*sc).filename, (u32)((*e).line), (u32)((*e).col), (char)(conv));
            (*sc).hadError = true;
            return;
        }
    }
    if (expectedArgs != argc - 1u) {
        vex_err_fmt_console_printf_expects_argument_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), (bytes)(expectedArgs), (bytes)(argc - 1u));
        (*sc).hadError = true;
    }
}

static u32 VexCheck_editDist(VexStr a, VexStr b)
{
    if (a.len > 63u || b.len > 63u) {
        return 99u;
    }
    bytes diff = a.len > b.len ? (a.len - b.len) : (b.len - a.len);
    if (diff > 2u) {
        return 99u;
    }
    u32 prev[64];
    u32 curr[64];
    for (bytes j = 0u; j <= b.len; j++) {
        prev[j] = (u32) j;
    }
    for (bytes i = 1u; i <= a.len; i++) {
        curr[0] = (u32) i;
        for (bytes j = 1u; j <= b.len; j++) {
            u32 cost = a.data[i - 1u] == b.data[j - 1u] ? 0u : 1u;
            u32 del = prev[j] + 1u;
            u32 ins = curr[j - 1u] + 1u;
            u32 sub = prev[j - 1u] + cost;
            u32 best = del < ins ? del : ins;
            curr[j] = best < sub ? best : sub;
        }
        for (bytes j = 0u; j <= b.len; j++) {
            prev[j] = curr[j];
        }
    }
    return prev[b.len];
}

static VexStr VexCheck_closestLocal(readonly VexScope *sc, VexStr target)
{
    VexStr best;
    memset(&best, 0, sizeof(best));
    u32 bestDist = 3u;
    for (bytes i = 0u; i < (*sc).count; i++) {
        u32 d = VexCheck_editDist(target, (*sc).vars[i].name);
        if (d < bestDist && d > 0u) {
            bestDist = d;
            best = (*sc).vars[i].name;
        }
    }
    return best;
}

static VexStr VexCheck_closestField(readonly VexFile *cls, VexStr target)
{
    VexStr best;
    memset(&best, 0, sizeof(best));
    if (!cls) {
        return best;
    }
    u32 bestDist = 3u;
    for (bytes i = 0u; i < (*cls).fieldCount; i++) {
        u32 d = VexCheck_editDist(target, (*cls).fields[i].name);
        if (d < bestDist && d > 0u) {
            bestDist = d;
            best = (*cls).fields[i].name;
        }
    }
    return best;
}

bytes VexCheck_strLitByteLen(VexStr raw)
{
    if (raw.len < 2u) {
        return 0u;
    }
    bytes n = 0u;
    for (bytes i = 1u; i + 1u < raw.len; i++) {
        if (raw.data[i] == '\\' && i + 2u < raw.len) {
            i = i + 1u;
        }
        n = n + 1u;
    }
    return n;
}

fn VexCheck_exprLiveness(VexScope *sc, readonly VexExpr *e)
{
    VexCheck_exprLivenessImpl(sc, e, false);
}

fn VexCheck_exprLivenessImpl(VexScope *sc, readonly VexExpr *e, bool allowAtomicRead)
{
    if (!e) {
        return;
    }
    if ((*e).parenDepth >= 2u) {
        vex_hint_h_style_001_excessive_parentheses((*sc).filename, (u32)((*e).line), (u32)((*e).col));
    }

    switch ((*e).kind) {
        case VEX_EXPR_FLOAT: {
            VexCheck_checkFloatLitInf(sc, (VexStr){nullptr, 0u}, false, e, (*e).line, (*e).col);
            break;
        }

        case VEX_EXPR_SELF:
            if ((*sc).currentMethod && !(*(*sc).currentMethod).hasSelf && !(*(*sc).currentMethod).isConstruct) {
                vex_err_scope_self_cannot_used_inside_static((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*(*sc).currentMethod).name.data, (bytes)((i32) (*(*sc).currentMethod).name.len)));
                (*sc).hadError = true;
            } else if ((*sc).selfDeconLine > 0u) {
                vex_err_uaf_use_after_deconstruct_deconstructed_line((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromC("self"), (*sc).selfDeconLine);
                (*sc).hadError = true;
            }
            break;

        case VEX_EXPR_IDENT: {
            VexLocalVar *v = VexScope_find(sc, (*e).as.lit);
            if (v) {
                (*v).wasRead = true;
                if ((*v).state == VEX_LIVE_DECONSTRUCTED) {
                    vex_err_uaf_use_after_deconstruct_deconstructed_line((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)), (u32)((*v).deconLine));
                    (*sc).hadError = true;
                }
            } else {
                bool capturedLocal = false;
                readonly VexScope *outer = (*sc).outerScope;
                while (outer) {
                    if (VexScope_find((VexScope*) outer, (*e).as.lit) != nullptr) {
                        capturedLocal = true;
                        break;
                    }
                    outer = (*outer).outerScope;
                }
                if (capturedLocal) {
                    vex_err_capture_anonymous_function_cannot_capture_local((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.lit.data, (bytes)((i32) (*e).as.lit.len)));
                    (*sc).hadError = true;
                } else if (!VexCheck_isDeclaredIdent(sc, (*e).as.lit)) {
                    VexStr hint = VexCheck_closestLocal(sc, (*e).as.lit);
                    if (hint.len > 0u) {
                        vex_err_scope_undeclared_identifier_did_you_mean((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.lit.data, (bytes)((i32) (*e).as.lit.len)), VexStr_fromParts(hint.data, (bytes)((i32) hint.len)));
                    } else {
                        vex_err_scope_undeclared_identifier((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.lit.data, (bytes)((i32) (*e).as.lit.len)));
                    }
                    (*sc).hadError = true;
                }
            }
            (void) allowAtomicRead;
            break;
        }
        case VEX_EXPR_MEMBER:
            VexCheck_exprLivenessImpl(sc, (*e).as.member.object, false);
            if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_SELF && (*sc).currentFile) {
                u32 deconLine = VexScope_findSelfFieldDecon(sc, (*e).as.member.field);
                if (deconLine > 0u) {
                    vex_err_uaf_use_self_after_deconstruct_deconstructed((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.member.field.data, (bytes)((i32) (*e).as.member.field.len)), (u32)(deconLine));
                    (*sc).hadError = true;
                }
                if (vex_overseer_has_struct((*sc).overseer, (*sc).currentFile) &&
                    !VexCheck_findField(sc, (*sc).currentFile, (*e).as.member.field) &&
                    !VexCheck_findMethod((*sc).currentFile, (*e).as.member.field)) {
                    VexStr hint = VexCheck_closestField((*sc).currentFile, (*e).as.member.field);
                    if (hint.len > 0u) {
                        vex_err_field_unknown_field_self_class_did((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.member.field.data, (bytes)((i32) (*e).as.member.field.len)), VexStr_fromParts((*(*sc).currentFile).className.data, (bytes)((i32) (*(*sc).currentFile).className.len)), VexStr_fromParts(hint.data, (bytes)((i32) hint.len)));
                    } else {
                        vex_err_field_unknown_field_self_class((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.member.field.data, (bytes)((i32) (*e).as.member.field.len)), VexStr_fromParts((*(*sc).currentFile).className.data, (bytes)((i32) (*(*sc).currentFile).className.len)));
                    }
                    (*sc).hadError = true;
                }
            }
            if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_IDENT) {
                VexLocalVar *v = VexScope_find(sc, (*(*e).as.member.object).as.lit);
                if (v) {
                    if ((*v).isNullKnown && !VexStr_equalsC((*e).as.member.field, "len") && !VexStr_equalsC((*e).as.member.field, "size")) {
                        vex_err_null_dereference_provably_null_handle((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                        (*sc).hadError = true;
                    }
                    if (!(*v).isSlice && (*v).paramFieldCount > 0u) {
                        bool foundParamFld = false;
                        for (bytes fk = 0u; fk < (*v).paramFieldCount; fk++) {
                            if (VexStr_equals((*v).paramFieldNames[fk], (*e).as.member.field)) {
                                foundParamFld = true;
                                break;
                            }
                        }
                        if (!foundParamFld) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                              "[PARAM-FIELD]: param '%.*s' has no field '%.*s'",
                                              (i32) (*v).name.len, (*v).name.data,
                                              (i32) (*e).as.member.field.len, (*e).as.member.field.data);
                            (*sc).hadError = true;
                        }
                    } else if (!(*v).isSlice && (*v).typeName.len > 0u) {
                        readonly VexParamDecl *vpd = vex_overseer_find_param_decl((*sc).overseer, (*sc).currentFile, (*v).typeName, nullptr);
                        if (vpd) {
                            if ((*v).paramVariant.len == 0u) {
                                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                  "[PARAM-TAG]: cannot access field '%.*s' on param '%.*s' without field bindings",
                                                  (i32) (*e).as.member.field.len, (*e).as.member.field.data,
                                                  (i32) (*vpd).name.len, (*vpd).name.data);
                                (*sc).hadError = true;
                            } else {
                                readonly VexParamVariant *vpv = vex_overseer_find_param_variant(vpd, (*v).paramVariant, nullptr);
                                if (!vpv || !(*vpv).hasPayload || !VexStr_equals((*vpv).payloadField, (*e).as.member.field)) {
                                    vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                      "[PARAM-FIELD]: param '%.*s.%.*s' has no field '%.*s'",
                                                      (i32) (*vpd).name.len, (*vpd).name.data,
                                                      (i32) (*v).paramVariant.len, (*v).paramVariant.data,
                                                      (i32) (*e).as.member.field.len, (*e).as.member.field.data);
                                    (*sc).hadError = true;
                                }
                            }
                        }
                        readonly VexFile *vcls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*v).typeName);
                        if (vcls) {
                            readonly VexField *vf = VexCheck_findField(sc, vcls, (*e).as.member.field);
                            if (vf && vcls != (*sc).currentFile) {
                                if ((*vf).isPrivate) {
                                    vex_err_vis_cannot_access_private_field((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*vcls).className.data, (bytes)((i32) (*vcls).className.len)), VexStr_fromParts((*vf).name.data, (bytes)((i32) (*vf).name.len)));
                                    (*sc).hadError = true;
                                } else if ((*vf).isInternal && (*sc).currentFile &&
                                           !vex_overseer_internal_visible((*(*sc).currentFile).packageName, (*vcls).packageName)) {
                                    vex_err_vis_cannot_access_internal_field_another((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*vcls).className.data, (bytes)((i32) (*vcls).className.len)), VexStr_fromParts((*vf).name.data, (bytes)((i32) (*vf).name.len)));
                                    (*sc).hadError = true;
                                }
                            } else if (!vf && vex_overseer_has_struct((*sc).overseer, vcls) && !(*vcls).isPrimitive &&
                                       !VexCheck_findMethod(vcls, (*e).as.member.field) &&
                                       !vex_overseer_find_impl_method((*sc).overseer, vcls, (*e).as.member.field, nullptr) &&
                                       !VexStr_equalsC((*e).as.member.field, "len") && !VexStr_equalsC((*e).as.member.field, "size")) {
                                VexStr hint = VexCheck_closestField(vcls, (*e).as.member.field);
                                if (hint.len > 0u) {
                                    vex_err_field_unknown_field_class_did_you((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)), VexStr_fromParts((*e).as.member.field.data, (bytes)((i32) (*e).as.member.field.len)), VexStr_fromParts((*vcls).className.data, (bytes)((i32) (*vcls).className.len)), VexStr_fromParts(hint.data, (bytes)((i32) hint.len)));
                                } else {
                                    vex_err_field_unknown_field_class((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)), VexStr_fromParts((*e).as.member.field.data, (bytes)((i32) (*e).as.member.field.len)), VexStr_fromParts((*vcls).className.data, (bytes)((i32) (*vcls).className.len)));
                                }
                                (*sc).hadError = true;
                            }
                        }
                    }
                } else if (!(*sc).inCallCallee) {
                    VexStr objName = (*(*e).as.member.object).as.lit;
                    VexStr fldName = (*e).as.member.field;
                    readonly VexFile *mcls = VexCheck_findClass((*sc).files, (*sc).fileCount, objName);
                    bool isStaticMethodRef = false;
                    if (mcls && VexCheck_findMethod(mcls, fldName) && !VexCheck_findModVar(mcls, fldName)) {
                        isStaticMethodRef = true;
                    } else if (!mcls && VexCheck_isBuiltinIntrinsicMethod(objName, fldName)) {
                        isStaticMethodRef = true;
                    }
                    if (isStaticMethodRef) {
                        vex_err_fn_ref_static_method_reference_must_use((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(objName.data, (bytes)((i32) objName.len)), VexStr_fromParts(fldName.data, (bytes)((i32) fldName.len)), VexStr_fromParts(objName.data, (bytes)((i32) objName.len)), VexStr_fromParts(fldName.data, (bytes)((i32) fldName.len)));
                        (*sc).hadError = true;
                    }
                }
            }
            break;

        case VEX_EXPR_INDEX: {
            bool isBlockAlloc = (*e).as.index.object &&
                                (*(*e).as.index.object).kind == VEX_EXPR_IDENT &&
                                VexCheck_isTypeName(sc, (*(*e).as.index.object).as.lit);
            if (isBlockAlloc) {
                vex_err_array_raw_slice_allocation_forbidden_non((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*(*e).as.index.object).as.lit.data, (bytes)((i32) (*(*e).as.index.object).as.lit.len)), VexStr_fromParts((*(*e).as.index.object).as.lit.data, (bytes)((i32) (*(*e).as.index.object).as.lit.len)), VexStr_fromParts((*(*e).as.index.object).as.lit.data, (bytes)((i32) (*(*e).as.index.object).as.lit.len)));
                (*sc).hadError = true;
            }
            if ((*sc).inHotcode && isBlockAlloc) {
                vex_err_hot_cannot_allocate_block_inside_hotcode((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*(*e).as.index.object).as.lit.data, (bytes)((i32) (*(*e).as.index.object).as.lit.len)));
                (*sc).hadError = true;
            }
            if (isBlockAlloc && (*e).as.index.genericArgCount > 0u) {
                VexStr allocName = (*(*e).as.index.object).as.lit;
                VexCheck_checkGenericArity(sc, allocName, (*e).as.index.genericArgCount, (*e).line, (*e).col);
                VexCheck_checkGenericBounds(sc, allocName, (*e).as.index.genericArgs,
                                            (*e).as.index.genericArgCount, (*e).line, (*e).col);
            }
            bool prevIdxObjHasExp = (*sc).hasExpectedRet;
            VexStr prevIdxObjExpTy = (*sc).expectedRetType;
            bool prevIdxObjExpSl = (*sc).expectedRetIsSlice;
            (*sc).hasExpectedRet = false;
            VexCheck_exprLiveness(sc, (*e).as.index.object);
            bool prevInIdx = (*sc).inIndexExpr;
            if (!isBlockAlloc) {
                (*sc).inIndexExpr = true;
            }
            VexCheck_exprLiveness(sc, (*e).as.index.index);
            VexInferredType it = VexCheck_inferType(sc, (*e).as.index.index);
            (*sc).inIndexExpr = prevInIdx;
            (*sc).hasExpectedRet = prevIdxObjHasExp;
            (*sc).expectedRetType = prevIdxObjExpTy;
            (*sc).expectedRetIsSlice = prevIdxObjExpSl;
            if (!isBlockAlloc && (*e).as.index.index &&
                (*(*e).as.index.index).kind == VEX_EXPR_VIEW_LIT &&
                (*(*e).as.index.index).as.viewLit.itemCount == 3u) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                  "[RANGE] 3-argument '[start, end, step]' is only valid inside a 'for (... : ...)' loop; use a 2-argument 'range' '[start, end]'");
                (*sc).hadError = true;
                break;
            }
            bool idxIsRangeLit = !isBlockAlloc && (*e).as.index.index &&
                                 (*(*e).as.index.index).kind == VEX_EXPR_VIEW_LIT &&
                                 (*(*e).as.index.index).as.viewLit.itemCount == 2u &&
                                 it.isKnown && (VexCheck_isIntType(it.name) || VexStr_equalsC(it.name, "int_lit"));
            bool idxIsRange = idxIsRangeLit || (!isBlockAlloc && it.isKnown && !it.isSlice && VexStr_equalsC(it.name, "range"));
            if (!isBlockAlloc) {
                VexInferredType ot = VexCheck_inferType(sc, (*e).as.index.object);
                bool canRangeIndex = idxIsRange && ot.isKnown &&
                                     (ot.isSlice ||
                                      VexStr_equalsC(ot.name, "string") ||
                                      vex_prim_is_varutf8(ot.name, nullptr) ||
                                      VexStr_equalsC(ot.name, "Array") ||
                                      VexStr_equalsC(ot.name, "array") ||
                                      VexCheck_isIntType(ot.name) ||
                                      vex_prim_is_bits(ot.name));
                if (!canRangeIndex && ot.isKnown && !ot.isSlice &&
                    !VexStr_equalsC(ot.name, "string") && !vex_prim_is_varutf(ot.name, nullptr, nullptr) &&
                    !VexCheck_isVecType(ot.name) &&
                    !VexCheck_isPrimWrapperType(sc, ot.name) &&
                    VexCheck_scalarBitLaneBits(ot.name) == 0u) {
                    vex_err_index_cannot_index_into_non_slice((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(ot.name.data, (bytes)((i32) ot.name.len)));
                    (*sc).hadError = true;
                }
            }
            if (!idxIsRange && it.isKnown && (it.isSlice || (!VexCheck_isIntType(it.name) &&
                                                             !VexStr_equalsC(it.name, "int_lit") &&
                                                             !VexStr_equalsC(it.name, "utf8")))) {
                vex_err_index_index_expression_must_integer_type((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(it.name.data, (bytes)((i32) it.name.len)), it.isSlice ? "[]" : "");
                (*sc).hadError = true;
            }
            if (!idxIsRange) {
                i64 idxConst = 0;
                bool hasIdxConst = VexCheck_evalConstIntWithInits((*e).as.index.index, nullptr, 0u, &idxConst);
                if (hasIdxConst && idxConst < 0) {
                    vex_err_index_cannot_negative((*sc).filename, (u32)((*e).line), (u32)((*e).col), isBlockAlloc ? "block allocation length" : "index", (i64)((long long) idxConst));
                    (*sc).hadError = true;
                }
                if (!isBlockAlloc && (*e).as.index.object && (*(*e).as.index.object).kind == VEX_EXPR_STRING) {
                    bytes slen = VexCheck_strLitByteLen((*(*e).as.index.object).as.lit);
                    if (slen == 0u || (hasIdxConst && idxConst >= 0 && (bytes) idxConst >= slen)) {
                        vex_err_str_empty_index_out_bounds_string_literal((*sc).filename, (u32)((*e).line), (u32)((*e).col), (bytes)(slen));
                        (*sc).hadError = true;
                    }
                }
                if (!isBlockAlloc) {
                    bool prevBtHasExp = (*sc).hasExpectedRet;
                    (*sc).hasExpectedRet = false;
                    VexInferredType ot = VexCheck_inferType(sc, (*e).as.index.object);
                    (*sc).hasExpectedRet = prevBtHasExp;
                    if (ot.isKnown && !ot.isSlice) {
                        u32 baseBits = VexCheck_scalarBitLaneBits(ot.name);
                        if (baseBits > 0u) {
                            VexStr laneTy = VexCheck_inferredBitLaneType(sc, baseBits);
                            u32 laneW = VexCheck_bitLaneWidth(laneTy);
                            if (laneW == 0u || laneW > baseBits || (baseBits % laneW) != 0u) {
                                laneW = 1u;
                                laneTy = VexStr_fromC("bit1");
                            }
                            u32 lanes = baseBits / laneW;
                            i64 cIdx = 0;
                            if (VexCheck_evalConstIntWithLast((*e).as.index.index, (i64)(lanes - 1u), &cIdx) &&
                                (cIdx < 0 || cIdx >= (i64) lanes)) {
                                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                  "[BIT-VIEW] bit-lane index %lld out of bounds for %u-bit scalar divided into %u %.*s lanes (0..%u)",
                                                  (long long) cIdx, baseBits, lanes,
                                                  (int) laneTy.len, laneTy.data,
                                                  lanes - 1u);
                                (*sc).hadError = true;
                            } else if (lanes == 1u) {
                                vex_diag_emit_raw(VEX_DIAG_WARN, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                  "%s:%u:%u: warning [W-BIT-VIEW]: redundant single-lane index [0] on %u-bit scalar '%.*s' (%.*s already covers the full value)\n",
                                                  (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                  baseBits, (int) ot.name.len, ot.name.data,
                                                  (int) laneTy.len, laneTy.data);
                            }
                        }
                    }
                }
            }
            break;
        }

        case VEX_EXPR_SLICE: {
            bool isTypeRange = (*e).as.slice.object &&
                               (*(*e).as.slice.object).kind == VEX_EXPR_IDENT &&
                               !VexScope_find(sc, (*(*e).as.slice.object).as.lit) &&
                               VexCheck_isTypeName(sc, (*(*e).as.slice.object).as.lit);
            if (isTypeRange) {
                VexStr tn = (*(*e).as.slice.object).as.lit;
                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                  "[RANGE] scalar range '%.*s[first, last, ...]' is only valid as the iterable of a 'for (... : ...)' loop",
                                  (int) tn.len, tn.data);
                (*sc).hadError = true;
                break;
            }
            if ((*e).as.slice.step) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                  "[RANGE] 3-argument '[first, last, step]' is only valid on a scalar range inside a 'for (... : ...)' loop; use '[start, end]' for slice views");
                (*sc).hadError = true;
            }
            VexCheck_exprLiveness(sc, (*e).as.slice.object);
            VexCheck_exprLiveness(sc, (*e).as.slice.start);
            VexCheck_exprLiveness(sc, (*e).as.slice.end);
            VexCheck_exprLiveness(sc, (*e).as.slice.step);
            VexInferredType ot = VexCheck_inferType(sc, (*e).as.slice.object);
            if (ot.isKnown && !ot.isSlice && !VexStr_equalsC(ot.name, "string") &&
                !vex_prim_is_varutf8(ot.name, nullptr) &&
                !VexCheck_isPrimWrapperType(sc, ot.name) &&
                !VexCheck_isIntType(ot.name) &&
                !vex_prim_is_bits(ot.name)) {
                vex_err_index_cannot_slice_non_slice_type((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(ot.name.data, (bytes)((i32) ot.name.len)));
                (*sc).hadError = true;
            }
            if ((*sc).inHotcode && !(*sc).expectUtf8ViewSlice && ot.isKnown && !ot.isSlice && VexStr_equalsC(ot.name, "string")) {
                vex_err_hot_cannot_allocate_string_sub_slice((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                (*sc).hadError = true;
            }
            if ((*e).as.slice.start) {
                VexInferredType st = VexCheck_inferType(sc, (*e).as.slice.start);
                if (st.isKnown && (st.isSlice || (!VexCheck_isIntType(st.name) && !VexStr_equalsC(st.name, "int_lit")))) {
                    vex_err_index_slice_start_bound_must_integer((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(st.name.data, (bytes)((i32) st.name.len)), st.isSlice ? "[]" : "");
                    (*sc).hadError = true;
                }
            }
            if ((*e).as.slice.end) {
                VexInferredType et = VexCheck_inferType(sc, (*e).as.slice.end);
                if (et.isKnown && (et.isSlice || (!VexCheck_isIntType(et.name) && !VexStr_equalsC(et.name, "int_lit")))) {
                    vex_err_index_slice_end_bound_must_integer((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(et.name.data, (bytes)((i32) et.name.len)), et.isSlice ? "[]" : "");
                    (*sc).hadError = true;
                }
            }
            i64 startConst = 0;
            i64 endConst = 0;
            bool hasStartConst = (*e).as.slice.start &&
                                 VexCheck_evalConstIntWithInits((*e).as.slice.start, nullptr, 0u, &startConst);
            bool hasEndConst = (*e).as.slice.end &&
                               VexCheck_evalConstIntWithInits((*e).as.slice.end, nullptr, 0u, &endConst);
            if (hasStartConst && startConst < 0) {
                vex_err_index_slice_start_bound_cannot_negative((*sc).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) startConst));
                (*sc).hadError = true;
            }
            if (hasEndConst && endConst < 0) {
                vex_err_index_slice_end_bound_cannot_negative((*sc).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) endConst));
                (*sc).hadError = true;
            }
            if ((*e).as.slice.object && (*(*e).as.slice.object).kind == VEX_EXPR_STRING) {
                bytes slen = VexCheck_strLitByteLen((*(*e).as.slice.object).as.lit);
                if ((hasStartConst && startConst >= 0 && (bytes) startConst > slen) ||
                    (hasEndConst && endConst >= 0 && (bytes) endConst > slen)) {
                    vex_err_str_empty_slice_bounds_exceed_string_literal((*sc).filename, (u32)((*e).line), (u32)((*e).col), (bytes)(slen));
                    (*sc).hadError = true;
                }
            }
            if (hasStartConst && hasEndConst && startConst >= 0 && endConst >= 0 && startConst > endConst) {
                vex_err_index_slice_start_bound_exceeds_end((*sc).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) startConst), (i64)((long long) endConst));
                (*sc).hadError = true;
            }
            break;
        }

        case VEX_EXPR_CAST:
            if ((*e).as.cast.isDiscard &&
                (!(*e).as.cast.operand || (*(*e).as.cast.operand).kind != VEX_EXPR_CALL)) {
                vex_err_discard_fn_can_only_discard_function((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                (*sc).hadError = true;
            }
            bool castOpIsRangeIdx = false;
            if ((*e).as.cast.operand && (*(*e).as.cast.operand).kind == VEX_EXPR_INDEX) {
                readonly VexExpr *cIdxE = (*(*e).as.cast.operand).as.index.index;
                VexInferredType cIt = VexCheck_inferType(sc, cIdxE);
                castOpIsRangeIdx = (cIdxE && (*cIdxE).kind == VEX_EXPR_VIEW_LIT && (*cIdxE).as.viewLit.itemCount == 2u) ||
                                   (cIt.isKnown && !cIt.isSlice && VexStr_equalsC(cIt.name, "range"));
            }
            if (!(*e).as.cast.isDiscard && !(*e).as.cast.isAtomicCast && !(*e).as.cast.isSlice &&
                !castOpIsRangeIdx &&
                vex_prim_is_bits((*e).as.cast.typeName) &&
                (*e).as.cast.operand && (*(*e).as.cast.operand).kind == VEX_EXPR_INDEX) {
                readonly VexExpr *idxE = (*e).as.cast.operand;
                VexCheck_exprLiveness(sc, (*idxE).as.index.object);
                VexInferredType bt = VexCheck_inferType(sc, (*idxE).as.index.object);
                u32 baseBits = (bt.isKnown && !bt.isSlice) ? VexCheck_scalarBitLaneBits(bt.name) : 0u;
                if (bt.isKnown && (bt.isSlice || baseBits == 0u)) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                      "[BIT-VIEW] bit-lane view (%.*s) requires a scalar primitive (integer or float), got %.*s%s",
                                      (int)(*e).as.cast.typeName.len, (*e).as.cast.typeName.data,
                                      (int)bt.name.len, bt.name.data, bt.isSlice ? "[]" : "");
                    (*sc).hadError = true;
                }
                u32 laneW = VexCheck_bitLaneWidth((*e).as.cast.typeName);
                if (baseBits > 0u && (laneW == 0u || laneW > baseBits || (baseBits % laneW) != 0u)) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                      "[BIT-VIEW] bit-lane width %u does not divide %u-bit scalar %.*s",
                                      laneW, baseBits, (int)bt.name.len, bt.name.data);
                    (*sc).hadError = true;
                }
                bool prevInIdx = (*sc).inIndexExpr;
                (*sc).inIndexExpr = true;
                VexCheck_exprLiveness(sc, (*idxE).as.index.index);
                VexInferredType it = VexCheck_inferType(sc, (*idxE).as.index.index);
                (*sc).inIndexExpr = prevInIdx;
                if (it.isKnown && (it.isSlice || (!VexCheck_isIntType(it.name) &&
                                                  !VexStr_equalsC(it.name, "int_lit") &&
                                                  !VexStr_equalsC(it.name, "utf8")))) {
                    vex_err_index_index_expression_must_integer_type((*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                                     VexStr_fromParts(it.name.data, (bytes)((i32) it.name.len)),
                                                                     it.isSlice ? "[]" : "");
                    (*sc).hadError = true;
                }
                if (baseBits > 0u && laneW > 0u && (baseBits % laneW) == 0u) {
                    u32 lanes = baseBits / laneW;
                    i64 cIdx = 0;
                    if (VexCheck_evalConstIntWithLast((*idxE).as.index.index, (i64)(lanes - 1u), &cIdx) &&
                        (cIdx < 0 || cIdx >= (i64) lanes)) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                          "[BIT-VIEW] bit-lane index %lld out of bounds for %u-bit scalar divided into %u %.*s lanes (0..%u)",
                                          (long long) cIdx, baseBits, lanes,
                                          (int)(*e).as.cast.typeName.len, (*e).as.cast.typeName.data,
                                          lanes - 1u);
                        (*sc).hadError = true;
                    } else if (lanes == 1u) {
                        vex_diag_emit_raw(VEX_DIAG_WARN, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                          "%s:%u:%u: warning [W-BIT-VIEW]: redundant single-lane index [0] on %u-bit scalar '%.*s' (%.*s already covers the full value)\n",
                                          (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                          baseBits, (int) bt.name.len, bt.name.data,
                                          (int)(*e).as.cast.typeName.len, (*e).as.cast.typeName.data);
                    }
                }
                break;
            }
            bool prevCastHasExp = (*sc).hasExpectedRet;
            VexStr prevCastExpTy = (*sc).expectedRetType;
            bool prevCastExpSl = (*sc).expectedRetIsSlice;
            if (!(*e).as.cast.isDiscard && !(*e).as.cast.isAtomicCast && (*e).as.cast.typeName.len > 0u) {
                (*sc).expectedRetType = (*e).as.cast.typeName;
                (*sc).expectedRetIsSlice = (*e).as.cast.isSlice;
                (*sc).hasExpectedRet = true;
            } else {
                (*sc).hasExpectedRet = false;
            }
            VexCheck_exprLivenessImpl(sc, (*e).as.cast.operand, false);
            if ((*e).as.cast.isDiscard || (*e).as.cast.isAtomicCast) {
                (*sc).hasExpectedRet = prevCastHasExp;
                (*sc).expectedRetType = prevCastExpTy;
                (*sc).expectedRetIsSlice = prevCastExpSl;
            }
            if (!(*e).as.cast.isDiscard && !(*e).as.cast.isAtomicCast) {
                bool strippedAtomic = false;
                if ((*e).as.cast.operand && (*(*e).as.cast.operand).kind == VEX_EXPR_IDENT) {
                    VexLocalVar *cv = VexScope_find(sc, (*(*e).as.cast.operand).as.lit);
                    if (cv && ((*cv).isAtomic || (!(*cv).isSlice && VexStr_equalsC((*cv).typeName, "atomic")))) {
                        vex_warn_w_thread_001_explicit_cast_strips_atomicity_atomic((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cv).name.data, (bytes)((i32) (*cv).name.len)));
                        strippedAtomic = true;
                    }
                }
                if (!(*e).as.cast.isSlice && VexCheck_isFloatType((*e).as.cast.typeName)) {
                    VexCheck_checkFloatLitInf(sc, (*e).as.cast.typeName, false,
                                              (*e).as.cast.operand, (*e).line, (*e).col);
                    if ((*e).as.cast.operand && (*(*e).as.cast.operand).kind == VEX_EXPR_BINARY &&
                        (*(*e).as.cast.operand).as.binary.op == VEX_TOK_SLASH) {
                        VexInferredType dlt = VexCheck_inferType(sc, (*(*e).as.cast.operand).as.binary.left);
                        VexInferredType drt = VexCheck_inferType(sc, (*(*e).as.cast.operand).as.binary.right);
                        bool lInt = dlt.isKnown && !dlt.isSlice &&
                                    (VexCheck_isIntType(dlt.name) || VexStr_equalsC(dlt.name, "int_lit"));
                        bool rInt = drt.isKnown && !drt.isSlice &&
                                    (VexCheck_isIntType(drt.name) || VexStr_equalsC(drt.name, "int_lit"));
                        if (lInt && rInt) {
                            vex_warn_w_num_006_integer_division_cast_truncates_before((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.cast.typeName.data, (bytes)((i32) (*e).as.cast.typeName.len)));
                        }
                    }
                }
                VexInferredType src = VexCheck_inferType(sc, (*e).as.cast.operand);
                (*sc).hasExpectedRet = prevCastHasExp;
                (*sc).expectedRetType = prevCastExpTy;
                (*sc).expectedRetIsSlice = prevCastExpSl;
                if (!strippedAtomic && src.isKnown && !src.isLiteral &&
                    VexStr_equals((*e).as.cast.typeName, src.name) &&
                    (*e).as.cast.isSlice == src.isSlice) {
                    vex_hint_h_style_003_redundant_cast((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.cast.typeName.data, (bytes)((i32) (*e).as.cast.typeName.len)), (*e).as.cast.isSlice ? "[]" : "");
                }
                if (!(*e).as.cast.isSlice && src.isKnown && !src.isSlice &&
                    !VexCheck_isEnumType(sc, src.name)) {
                    bool isPtrLike = VexStr_equalsC(src.name, "any");
                    if (!isPtrLike) {
                        readonly VexFile *srcCls = VexCheck_findClass((*sc).files, (*sc).fileCount, src.name);
                        isPtrLike = srcCls && vex_overseer_has_struct((*sc).overseer, srcCls) && !(*srcCls).isPrimitive && !(*srcCls).isScalar;
                    }
                    if (isPtrLike) {
                        u32 dstW = VexCheck_intBitWidth((*e).as.cast.typeName);
                        if (dstW > 0u && dstW < 64u) {
                            vex_warn_w_num_007_casting_pointer_handle_smaller_bit((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(src.name.data, (bytes)((i32) src.name.len)), (u32)(dstW), VexStr_fromParts((*e).as.cast.typeName.data, (bytes)((i32) (*e).as.cast.typeName.len)));
                        }
                    }
                }
                VexCheck_checkCast(sc, (*e).as.cast.typeName, (*e).as.cast.isSlice, src, (*e).line, (*e).col);
            }
            break;

        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                VexCheck_exprLiveness(sc, (*e).as.viewLit.items[i]);
            }
            break;

        case VEX_EXPR_TERNARY: {
            VexCheck_exprLiveness(sc, (*e).as.ternary.cond);
            VexCheck_exprLiveness(sc, (*e).as.ternary.thenExpr);
            VexCheck_exprLiveness(sc, (*e).as.ternary.elseExpr);
            VexInferredType tt = VexCheck_inferType(sc, (*e).as.ternary.thenExpr);
            VexInferredType et = VexCheck_inferType(sc, (*e).as.ternary.elseExpr);
            if (tt.isKnown && et.isKnown &&
                !VexStr_equalsC(tt.name, "null") && !VexStr_equalsC(et.name, "null") &&
                !VexStr_equalsC(tt.name, "any") && !VexStr_equalsC(et.name, "any") &&
                !VexCheck_typesCompatible(sc, tt.name, tt.isSlice, et) &&
                !VexCheck_typesCompatible(sc, et.name, et.isSlice, tt) &&
                !(!tt.isSlice && !et.isSlice &&
                  (VexCheck_isSubclassOf(sc, tt.name, et.name) || VexCheck_isSubclassOf(sc, et.name, tt.name)))) {
                vex_err_op_incompatible_ternary_branch_types((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(tt.name.data, (bytes)((i32) tt.name.len)), tt.isSlice ? "[]" : "", VexStr_fromParts(et.name.data, (bytes)((i32) et.name.len)), et.isSlice ? "[]" : "");
                (*sc).hadError = true;
            }
            break;
        }

        case VEX_EXPR_FN_REF: {
            VexStr fnOwner = (*e).as.fnRef.owner;
            VexStr fnTarget = (*e).as.fnRef.target;
            VexLocalVar *instVar = VexScope_find(sc, fnOwner);
            if (instVar) {
                vex_err_fn_ref_cannot_use_instance_did_you((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(fnOwner.data, (bytes)((i32) fnOwner.len)), VexStr_fromParts(fnOwner.data, (bytes)((i32) fnOwner.len)), VexStr_fromParts(fnTarget.data, (bytes)((i32) fnTarget.len)));
                (*sc).hadError = true;
                break;
            }
            readonly VexFile *ownerCls = VexCheck_findClass((*sc).files, (*sc).fileCount, fnOwner);
            if (ownerCls) {
                if (!VexCheck_findMethod(ownerCls, fnTarget) &&
                    !vex_overseer_find_impl_method((*sc).overseer, ownerCls, fnTarget, nullptr) &&
                    !(ownerCls == (*sc).currentFile && VexCheck_classHasExternFn(ownerCls, fnTarget)) &&
                    !VexCheck_isBuiltinIntrinsicMethod(fnOwner, fnTarget)) {
                    vex_err_method_unknown_method((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(fnOwner.data, (bytes)((i32) fnOwner.len)), VexStr_fromParts(fnTarget.data, (bytes)((i32) fnTarget.len)));
                    (*sc).hadError = true;
                }
            } else if (VexCheck_isBuiltinIntrinsicClassName(fnOwner)) {
                if (!VexCheck_isBuiltinIntrinsicMethod(fnOwner, fnTarget)) {
                    vex_err_method_unknown_method((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(fnOwner.data, (bytes)((i32) fnOwner.len)), VexStr_fromParts(fnTarget.data, (bytes)((i32) fnTarget.len)));
                    (*sc).hadError = true;
                }
            } else {
                vex_err_scope_unknown_class_function_reference((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(fnOwner.data, (bytes)((i32) fnOwner.len)));
                (*sc).hadError = true;
            }
            break;
        }

        case VEX_EXPR_LAMBDA: {
            if ((*e).as.lambda.bodyCount == 0u) {
                vex_warn_empty_empty_lambda_body((*sc).filename, (u32)((*e).line), (u32)((*e).col));
            }

            VexMethod lamMeth;
            memset(&lamMeth, 0, sizeof(VexMethod));
            lamMeth.name = VexStr_fromC("<lambda>");
            lamMeth.returnType = (*e).as.lambda.returnType.len > 0u
                                 ? (*e).as.lambda.returnType
                                 : VexStr_fromC("fn");
            lamMeth.returnIsSlice = (*e).as.lambda.returnIsSlice;
            VexScope lamSc;
            memset(&lamSc, 0, sizeof(VexScope));
            lamSc.overseer = (*sc).overseer;
            lamSc.outerScope = sc;
            lamSc.arena = (*sc).arena;
            lamSc.files = (*sc).files;
            lamSc.fileCount = (*sc).fileCount;
            lamSc.currentFile = (*sc).currentFile;
            lamSc.currentMethod = &lamMeth;
            lamSc.inHotcode = (*sc).inHotcode;
            lamSc.inDiscrete = (*sc).inDiscrete;
            lamSc.inCallCallee = false;
            lamSc.inIndexExpr = false;
            lamSc.vars = nullptr;
            lamSc.count = 0u;
            lamSc.cap = 0u;
            lamSc.filename = (*sc).filename;
            lamSc.loopDepth = 0u;
            lamSc.switchDepth = 0u;
            lamSc.scopeDepth = 0u;
            lamSc.nextGroupId = (*sc).nextGroupId;
            lamSc.deconSelfFields = nullptr;
            lamSc.deconSelfLines = nullptr;
            lamSc.deconSelfCount = 0u;
            lamSc.selfDeconLine = 0u;
            lamSc.hadError = false;
            for (bytes p = 0u; p < (*e).as.lambda.paramCount; p++) {
                if (VexScope_findInCurrentScope(&lamSc, (*e).as.lambda.params[p].name)) {
                    vex_err_scope_duplicate_lambda_parameter((*sc).filename, (u32)((*e).as.lambda.params[p].line), VexStr_fromParts((*e).as.lambda.params[p].name.data, (bytes)((i32) (*e).as.lambda.params[p].name.len)));
                    lamSc.hadError = true;
                }
                VexScope_add(&lamSc,
                             (*e).as.lambda.params[p].name,
                             (*e).as.lambda.params[p].typeName,
                             (*e).as.lambda.params[p].isSlice,
                             (*e).as.lambda.params[p].isFinal,
                             (*e).as.lambda.params[p].isAtomic,
                             (*e).as.lambda.params[p].isNotNull,
                             false, 0u,
                             (*e).as.lambda.params[p].line);
            }
            VexCheck_stmts(&lamSc, (*e).as.lambda.body, (*e).as.lambda.bodyCount);
            (*sc).nextGroupId = lamSc.nextGroupId;
            if (lamSc.hadError) {
                (*sc).hadError = true;
            }
            break;
        }

        case VEX_EXPR_POSTFIX: {
            readonly VexExpr *op = (*e).as.postfix.operand;
            if ((*e).as.postfix.op == VEX_TOK_QUESTION) {
                VexCheck_exprLivenessImpl(sc, op, false);
                VexInferredType pot = VexCheck_inferType(sc, op);
                bool opIsTry = pot.isKnown && !pot.isSlice && VexCheck_isTryType(pot.name);
                bool retIsTry = (*sc).currentMethod && !(*(*sc).currentMethod).returnIsSlice &&
                                VexCheck_isTryType((*(*sc).currentMethod).returnType);
                if (!opIsTry || !retIsTry) {
                    vex_err_try_prop_invalid_propagation((*sc).filename, (u32) ((*e).line), (u32) ((*e).col));
                    (*sc).hadError = true;
                }
                break;
            }
            if (VexCheck_isAtomicSlot(sc, op)) {
                VexCheck_exprLivenessImpl(sc, op, true);
            } else {
                VexCheck_exprLivenessImpl(sc, op, false);
            }
            {
                VexInferredType pot = VexCheck_inferType(sc, op);
                if (pot.isKnown && !pot.isSlice && vex_prim_is_bits(pot.name)) {
                    vex_err_op_unary_requires_numeric_operand_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(pot.name.data, (bytes)((i32) pot.name.len)), "");
                    (*sc).hadError = true;
                }
            }
            if (op && (*op).kind == VEX_EXPR_IDENT) {
                VexLocalVar *v = VexScope_find(sc, (*op).as.lit);
                if (v && ((*v).isFinal || (!(*v).isSlice && VexCheck_isFinalWrapperType(sc, (*v).typeName)))) {
                    vex_err_final_cannot_mutate_final_variable((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                    (*sc).hadError = true;
                } else if (!v && (*sc).currentFile) {
                    readonly VexModuleVar *mv = VexCheck_findModVar((*sc).currentFile, (*op).as.lit);
                    if (mv && ((*mv).isFinal || (!(*mv).isSlice && VexCheck_isFinalWrapperType(sc, (*mv).typeName)))) {
                        vex_err_final_cannot_mutate_final_module_variable((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*mv).name.data, (bytes)((i32) (*mv).name.len)));
                        (*sc).hadError = true;
                    }
                }
            } else if (op && (*op).kind == VEX_EXPR_MEMBER) {
                VexCheck_checkFinalMemberMutation(sc, op, (*e).line, (*e).col);
            }
            i64 startConst = 0;
            i64 endConst = 0;
            bool hasStartConst = (*e).as.slice.start &&
                                 VexCheck_evalConstIntWithInits((*e).as.slice.start, nullptr, 0u, &startConst);
            bool hasEndConst = (*e).as.slice.end &&
                               VexCheck_evalConstIntWithInits((*e).as.slice.end, nullptr, 0u, &endConst);
            if (hasStartConst && startConst < 0) {
                vex_err_index_slice_start_bound_cannot_negative((*sc).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) startConst));
                (*sc).hadError = true;
            }
            if (hasEndConst && endConst < 0) {
                vex_err_index_slice_end_bound_cannot_negative((*sc).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) endConst));
                (*sc).hadError = true;
            }
            if (hasStartConst && hasEndConst && startConst >= 0 && endConst >= 0 && startConst > endConst) {
                vex_err_index_slice_start_bound_exceeds_end((*sc).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) startConst), (i64)((long long) endConst));
                (*sc).hadError = true;
            }
            break;
        }

        case VEX_EXPR_CALL: {
            if (((*sc).branchDepth > 0u || (*sc).loopDepth > 0u) && (*e).as.call.callee) {
                readonly VexExpr *cal = (*e).as.call.callee;
                readonly VexFile *deconOwner = nullptr;
                VexStr deconMeth;
                deconMeth.data = nullptr;
                deconMeth.len = 0u;
                if ((*cal).kind == VEX_EXPR_IDENT && (*sc).currentFile) {
                    deconOwner = (*sc).currentFile;
                    deconMeth = (*cal).as.lit;
                } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
                    readonly VexExpr *cobj = (*cal).as.member.object;
                    deconMeth = (*cal).as.member.field;
                    if ((*cobj).kind == VEX_EXPR_SELF) {
                        deconOwner = (*sc).currentFile;
                    } else if ((*cobj).kind == VEX_EXPR_IDENT) {
                        deconOwner = VexCheck_findClass((*sc).files, (*sc).fileCount, (*cobj).as.lit);
                        if (!deconOwner) {
                            VexInferredType ct = VexCheck_inferType(sc, cobj);
                            if (ct.isKnown && !ct.isSlice) {
                                deconOwner = VexCheck_findClass((*sc).files, (*sc).fileCount, ct.name);
                            }
                        }
                    }
                }
                if (deconOwner && deconMeth.len > 0u &&
                    VexCheck_methodHasStandaloneDecon((*sc).files, (*sc).fileCount, deconOwner, deconMeth, 0u)) {
                    VexCheck_emitDeconDiag(
                        sc, (u32) (*e).line, (u32) (*e).col,
                        "[LIFE-DECON]: cannot call function containing standalone deconstruct(...) inside if/switch/loops");
                }
            }
            VexCheck_checkCallAliasing(sc, e);
            if ((*e).as.call.isConstructDelegate &&
                (!(*sc).currentMethod || !(*(*sc).currentMethod).isConstruct)) {
                vex_err_scope_construct_delegation_only_valid_inside((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                (*sc).hadError = true;
            } else if ((*e).as.call.isConstructDelegate && (*e).as.call.callee &&
                       (*(*e).as.call.callee).kind == VEX_EXPR_SELF && (*sc).currentFile) {
                readonly VexFile *parentCls = (*(*sc).currentFile).parentName.len > 0u
                                                  ? VexCheck_findClass((*sc).files, (*sc).fileCount, (*(*sc).currentFile).parentName)
                                                  : nullptr;
                if (!parentCls) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                      "[CTOR] self(...) parent constructor delegation requires class '%.*s' to inherit from a parent class",
                                      (int) (*(*sc).currentFile).className.len, (*(*sc).currentFile).className.data);
                    (*sc).hadError = true;
                } else {
                    bool parentHasAnyCtor = false;
                    readonly VexMethod *pCtor = VexCheck_findConstructOverload(parentCls, (*e).as.call.argCount, &parentHasAnyCtor);
                    if (!pCtor) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                          "[CTOR] no matching parent construct(...) in '%.*s' for %zu argument(s)",
                                          (int) (*parentCls).className.len, (*parentCls).className.data,
                                          (size_t) (*e).as.call.argCount);
                        (*sc).hadError = true;
                    }
                }
            }
            if ((*sc).loopDepth > 0u && (*e).as.call.callee &&
                (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                VexStr_equalsC((*(*e).as.call.callee).as.member.field, "revalidate")) {
                readonly VexExpr *obj = (*(*e).as.call.callee).as.member.object;
                bool isLazyReval = false;
                if (obj && (*obj).kind == VEX_EXPR_IDENT && VexStr_equalsC((*obj).as.lit, "Lazy")) {
                    isLazyReval = true;
                } else if (obj) {
                    VexInferredType ot = VexCheck_inferType(sc, obj);
                    if (ot.isKnown && !ot.isSlice &&
                        (VexStr_equalsC(ot.name, "lazy") || VexStr_equalsC(ot.name, "Lazy"))) {
                        isLazyReval = true;
                    }
                }
                if (isLazyReval) {
                    vex_warn_w_mem_002_lazy_revalidate_called_inside_loop((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                }
            }
            if ((*sc).loopDepth > 0u && (*e).as.call.callee &&
                (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                VexStr_equalsC((*(*e).as.call.callee).as.member.field, "concat")) {
                readonly VexExpr *obj = (*(*e).as.call.callee).as.member.object;
                bool isStrConcat = false;
                if (obj && (*obj).kind == VEX_EXPR_IDENT && VexStr_equalsC((*obj).as.lit, "String")) {
                    isStrConcat = true;
                } else if (obj) {
                    VexInferredType ot = VexCheck_inferType(sc, obj);
                    if (ot.isKnown && !ot.isSlice && VexStr_equalsC(ot.name, "string")) {
                        isStrConcat = true;
                    }
                }
                if (isStrConcat) {
                    vex_warn_w_mem_008_string_concatenation_inside_loop_allocates((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                }
            }
            if ((*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                VexStr calName = (*(*e).as.call.callee).as.lit;
                VexLocalVar *fnVar = VexScope_find(sc, calName);
                if (fnVar && (*fnVar).isFnVar) {
                    (*fnVar).wasRead = true;

                    if ((*fnVar).isNullKnown) {
                        vex_err_null_calling_provably_null_function_variable((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*fnVar).name.data, (bytes)((i32) (*fnVar).name.len)));
                        (*sc).hadError = true;
                    }
                    if (!(*fnVar).fnVariadic && (*e).as.call.argCount != (*fnVar).fnParamCount) {
                        vex_err_arity_expects_argument_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*fnVar).name.data, (bytes)((i32) (*fnVar).name.len)), (bytes)((*fnVar).fnParamCount), (bytes)((*e).as.call.argCount));
                        (*sc).hadError = true;
                    }
                    for (bytes a = 0u; a < (*e).as.call.argCount && a < (*fnVar).fnParamCount; a++) {
                        if ((*fnVar).fnVariadic && a + 1u == (*fnVar).fnParamCount) {
                            break;
                        }
                        VexInferredType at = VexCheck_inferType(sc, (*e).as.call.args[a]);
                        bool pSl = (*fnVar).fnParamSlices ? (*fnVar).fnParamSlices[a] : false;
                        if (at.isKnown && !VexCheck_typesCompatible(sc, (*fnVar).fnParamTypes[a], pSl, at)) {
                            vex_err_arg_type_argument_expects_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), (bytes)(a + 1u), VexStr_fromParts((*fnVar).name.data, (bytes)((i32) (*fnVar).name.len)), VexStr_fromParts((*fnVar).fnParamTypes[a].data, (bytes)((i32) (*fnVar).fnParamTypes[a].len)), pSl ? "[]" : "", VexStr_fromParts(at.name.data, (bytes)((i32) at.name.len)), at.isSlice ? "[]" : "");
                            (*sc).hadError = true;
                        }
                    }
                    VexCheck_exprLiveness(sc, (*e).as.call.callee);
                    for (bytes a = 0u; a < (*e).as.call.argCount; a++) {
                        VexCheck_exprLiveness(sc, (*e).as.call.args[a]);
                    }
                    break;
                }
                if ((*e).as.call.genericArgCount > 0u) {
                    VexCheck_checkGenericArity(sc, calName, (*e).as.call.genericArgCount, (*e).line, (*e).col);
                    VexCheck_checkGenericBounds(sc, calName, (*e).as.call.genericArgs,
                                                (*e).as.call.genericArgCount, (*e).line, (*e).col);
                }
                if (VexStr_equalsC(calName, "Array") && (*e).as.call.argCount == 1u) {
                    i64 arrLen = -1;
                    if (VexCheck_evalConstIntUnwrap((*e).as.call.args[0], &arrLen) && arrLen == 0) {
                        vex_warn_w_mem_007_array_0_allocates_zero_length((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                    }
                }
                readonly VexFile *instCls = VexCheck_findClass((*sc).files, (*sc).fileCount, calName);
                bool isBuiltinStateless = !instCls &&
                    !VexScope_find(sc, calName) &&
                    !((*sc).currentFile && VexCheck_findMethod((*sc).currentFile, calName)) &&
                    (VexStr_equalsC(calName, "Object") ||
                     VexStr_equalsC(calName, "Class") ||
                     VexStr_equalsC(calName, "Type") ||
                     VexStr_equalsC(calName, "Field") ||
                     VexStr_equalsC(calName, "Function") ||
                     VexStr_equalsC(calName, "Console") ||
                     VexStr_equalsC(calName, "System") ||
                     VexStr_equalsC(calName, "Annotation") ||
                     VexStr_equalsC(calName, "Enum") ||
                     VexStr_equalsC(calName, "Array") ||
                     VexStr_equalsC(calName, "UTF8") ||
                     VexStr_equalsC(calName, "Math") ||
                     VexStr_equalsC(calName, "Memory") ||
                     VexStr_equalsC(calName, "ObjC") ||
                     VexStr_equalsC(calName, "Bool") ||
                     VexStr_equalsC(calName, "Number") ||
                     VexStr_equalsC(calName, "Struct"));
                if (VexStr_equalsC(calName, "Color")) {
                    bytes argc = (*e).as.call.argCount;
                    if (argc == 1u) {
                        VexInferredType a0 = VexCheck_inferType(sc, (*e).as.call.args[0]);
                        bool ok1 = !a0.isKnown ||
                                   (!a0.isSlice &&
                                    (VexStr_equalsC(a0.name, "u32") ||
                                     VexStr_equalsC(a0.name, "rgba8") ||
                                     VexStr_equalsC(a0.name, "color") ||
                                     VexStr_equalsC(a0.name, "int_lit") ||
                                     (a0.isLiteral &&
                                      (VexStr_equalsC(a0.name, "i32") ||
                                       VexStr_equalsC(a0.name, "i64") ||
                                       VexStr_equalsC(a0.name, "u64")))));
                        if (!ok1) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                              "%s:%u:%u: error: [COLOR-CTOR]: Color(x) expects 'u32', 'rgba8', or 'color', got '%.*s'\n",
                                              (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                              (i32) a0.name.len, a0.name.data);
                            (*sc).hadError = true;
                        }
                    } else if (argc == 3u || argc == 4u) {
                        for (bytes ci = 0u; ci < argc; ci++) {
                            VexInferredType ai = VexCheck_inferType(sc, (*e).as.call.args[ci]);
                            bool okF = !ai.isKnown ||
                                       (!ai.isSlice &&
                                        (VexStr_equalsC(ai.name, "f32") ||
                                         VexStr_equalsC(ai.name, "float_lit") ||
                                         (ai.isLiteral && VexStr_equalsC(ai.name, "f64"))));
                            if (!okF) {
                                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                  "%s:%u:%u: error: [COLOR-CTOR]: Color(...) channel argument %zu expects 'f32', got '%.*s'\n",
                                                  (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                  (size_t) (ci + 1u), (i32) ai.name.len, ai.name.data);
                                (*sc).hadError = true;
                            }
                        }
                    } else {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                          "%s:%u:%u: error: [COLOR-CTOR]: Color(...) expects 1 (u32/color), 3 (f32, f32, f32), or 4 (f32, f32, f32, f32) argument(s), got %zu\n",
                                          (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                          (size_t) argc);
                        (*sc).hadError = true;
                    }
                } else if (instCls && (*instCls).isPrimitive &&
                    (*instCls).primitiveAlias.len > 0u &&
                    VexStr_equals((*instCls).primitiveAlias, calName) &&
                    !VexStr_equals((*instCls).className, calName)) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                      "[PRIM-CTOR] cannot call lowercase primitive alias '%.*s(...)' as a constructor; use '%.*s(...)' instead",
                                      (int) calName.len, calName.data,
                                      (int) (*instCls).className.len, (*instCls).className.data);
                    (*sc).hadError = true;
                } else if (isBuiltinStateless) {
                    vex_err_ctor_class_does_not_allow_any((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(calName.data, (bytes)((i32) calName.len)));
                    (*sc).hadError = true;
                } else if (instCls && (*instCls).isAbstract) {
                    vex_err_abstract_cannot_instantiate_abstract_class((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)));
                    (*sc).hadError = true;
                } else if (instCls && !vex_overseer_has_struct((*sc).overseer, instCls) && !(*instCls).isPrimitive &&
                           !VexStr_equalsC(calName, "String") &&
                           !((*sc).currentFile && VexCheck_findMethod((*sc).currentFile, calName))) {
                    vex_err_ctor_class_does_not_allow_any((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)));
                    (*sc).hadError = true;
                } else if (instCls && (vex_overseer_has_struct((*sc).overseer, instCls) || (*instCls).isPrimitive)) {
                    bool hasAnyCtor = false;
                    readonly VexMethod *ctor = VexCheck_findConstructOverload(instCls, (*e).as.call.argCount, &hasAnyCtor);
                    if (ctor && (*instCls).methodCount > 1u) {
                        for (bytes ci = 0u; ci < (*instCls).methodCount; ci++) {
                            readonly VexMethod *cand = &(*instCls).methods[ci];
                            if (!(*cand).isConstruct) {
                                continue;
                            }
                            bool arityOk = (*cand).isVariadic
                                ? ((*e).as.call.argCount + 1u >= (*cand).paramCount)
                                : ((*cand).paramCount == (*e).as.call.argCount);
                            if (!arityOk) {
                                continue;
                            }
                            bool allCompat = true;
                            for (bytes ca = 0u; ca < (*e).as.call.argCount; ca++) {
                                bytes cpi = ca < (*cand).paramCount ? ca : ((*cand).paramCount - 1u);
                                readonly VexParam *ccp = &(*cand).params[cpi];
                                if ((*ccp).isFnParam || (*ccp).typeName.len == 0u || VexStr_equalsC((*ccp).typeName, "any")) {
                                    continue;
                                }
                                VexInferredType cat = VexCheck_inferType(sc, (*e).as.call.args[ca]);
                                if (cat.isKnown && !VexCheck_typesCompatible(sc, (*ccp).typeName, (*ccp).isSlice, cat)) {
                                    allCompat = false;
                                    break;
                                }
                            }
                            if (allCompat) {
                                ctor = cand;
                                break;
                            }
                        }
                    }
                    if (!ctor && (*instCls).isPrimitive) {
                        if (!hasAnyCtor) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                              "[PRIM-CTOR] primitive class '%.*s' declares no construct(...); initialize directly by value instead",
                                              (int) (*instCls).className.len, (*instCls).className.data);
                        } else {
                            vex_err_ctor_arity_no_matching_construct_argument((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)), (bytes)((*e).as.call.argCount));
                        }
                        (*sc).hadError = true;
                    } else if (!ctor && (hasAnyCtor || (*e).as.call.argCount > 0u)) {
                        vex_err_ctor_arity_no_matching_construct_argument((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)), (bytes)((*e).as.call.argCount));
                        (*sc).hadError = true;
                    } else if (ctor) {
                        if ((*sc).currentFile && instCls != (*sc).currentFile) {
                            if ((*ctor).isPrivate) {
                                vex_err_vis_cannot_call_private_constructor((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)));
                                (*sc).hadError = true;
                            } else if ((*ctor).isInternal &&
                                       !vex_overseer_internal_visible((*(*sc).currentFile).packageName, (*instCls).packageName)) {
                                vex_err_vis_cannot_call_internal_constructor_another((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)));
                                (*sc).hadError = true;
                            }
                        }
                        if (VexStr_equalsC((*instCls).className, "Array")) {
                            if ((*e).as.call.argCount == 0u) {
                                vex_warn_w_mem_009_array_empty_allocates_zero_length((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                            } else {
                                for (bytes ai = 0u; ai < (*e).as.call.argCount; ai++) {
                                    VexInferredType at = VexCheck_inferType(sc, (*e).as.call.args[ai]);
                                    if (at.isKnown && (at.isSlice || (!VexCheck_isIntType(at.name) && !VexStr_equalsC(at.name, "int_lit")))) {
                                        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                          "[ARRAY-DIM] Array(...) dimension argument %zu must be an integer, got '%.*s%s'",
                                                          (size_t) (ai + 1u), (int) at.name.len, at.name.data, at.isSlice ? "[]" : "");
                                        (*sc).hadError = true;
                                    }
                                }
                            }
                        }
                        if ((*ctor).isVariadic && (*ctor).paramCount > 0u) {
                            readonly VexParam *vp = &(*ctor).params[(*ctor).paramCount - 1u];
                            bytes fixedCount = (*ctor).paramCount - 1u;
                            bytes varArgCount = (*e).as.call.argCount > fixedCount ? ((*e).as.call.argCount - fixedCount) : 0u;
                            if ((*vp).variadicMax > 0u && varArgCount > (bytes) (*vp).variadicMax) {
                                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                  "%s:%u:%u: error: [VARARGS]: constructor '%.*s' accepts at most %u variadic argument(s), got %zu\n",
                                                  (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                  (i32) (*instCls).className.len, (*instCls).className.data,
                                                  (*vp).variadicMax, varArgCount);
                                (*sc).hadError = true;
                            }
                        }
                        bool ctorHadMismatch = false;
                        for (bytes a = 0u; a < (*e).as.call.argCount; a++) {
                            bytes pi = a < (*ctor).paramCount ? a : ((*ctor).isVariadic && (*ctor).paramCount > 0u ? (*ctor).paramCount - 1u : a);
                            if (pi >= (*ctor).paramCount) {
                                break;
                            }
                            readonly VexParam *cp = &(*ctor).params[pi];
                            if ((*cp).isNotNull) {
                                readonly VexExpr *arg = (*e).as.call.args[a];
                                bool argNull = arg && (*arg).kind == VEX_EXPR_NULL;
                                if (!argNull && arg && (*arg).kind == VEX_EXPR_IDENT) {
                                    VexLocalVar *av = VexScope_find(sc, (*arg).as.lit);
                                    if (av && (*av).isNullKnown) {
                                        argNull = true;
                                    }
                                }
                                if (argNull) {
                                    vex_err_null_passing_null_notnull_parameter((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cp).name.data, (bytes)((i32) (*cp).name.len)));
                                    (*sc).hadError = true;
                                }
                            }
                            if ((*cp).isHandle) {
                                readonly VexExpr *arg = (*e).as.call.args[a];
                                bool argVarIsHandle = false;
                                if (arg && (*arg).kind == VEX_EXPR_IDENT) {
                                    VexLocalVar *av = VexScope_find(sc, (*arg).as.lit);
                                    if (av && (*av).isHandle) {
                                        argVarIsHandle = true;
                                    }
                                }
                                VexInferredType hat = VexCheck_inferType(sc, arg);
                                if (hat.isKnown && !argVarIsHandle && !VexCheck_isHandleType(sc, hat.name, hat.isSlice)) {
                                    vex_err_handle_passing_non_handle_handle_parameter((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(hat.name.data, (bytes)((i32) hat.name.len)), hat.isSlice ? "[]" : "", VexStr_fromParts((*cp).name.data, (bytes)((i32) (*cp).name.len)));
                                    (*sc).hadError = true;
                                }
                            }
                            if ((*cp).isFnParam && (*cp).isDiscrete) {
                                readonly VexExpr *arg = (*e).as.call.args[a];
                                if (arg && (*arg).kind == VEX_EXPR_FN_REF) {
                                    readonly VexFile *ownerCls = (*arg).as.fnRef.owner.len > 0u
                                        ? VexCheck_findClass((*sc).files, (*sc).fileCount, (*arg).as.fnRef.owner)
                                        : (*sc).currentFile;
                                    if (ownerCls) {
                                        readonly VexMethod *tm = nullptr;
                                        for (bytes mi = 0u; mi < (*ownerCls).methodCount; mi++) {
                                            if (VexStr_equals((*ownerCls).methods[mi].name, (*arg).as.fnRef.target)) {
                                                tm = &(*ownerCls).methods[mi];
                                                break;
                                            }
                                        }
                                        if (tm && !(*tm).isDiscrete && !(*ownerCls).isDiscrete) {
                                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                              "%s:%u:%u: error: [DISCRETE]: parameter '%.*s' of '%.*s' requires a #discrete function, got '%.*s'\n",
                                                              (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                              (i32) (*cp).name.len, (*cp).name.data,
                                                              (i32) (*instCls).className.len, (*instCls).className.data,
                                                              (i32) (*arg).as.fnRef.target.len, (*arg).as.fnRef.target.data);
                                            (*sc).hadError = true;
                                        }
                                    }
                                }
                            }
                            VexStr pty = (*cp).typeName;
                            if (pty.len > 0u && !VexCheck_isClassGenericParam(instCls, pty)) {
                                VexInferredType at = VexCheck_inferType(sc, (*e).as.call.args[a]);
                                bool coexistOk = !(*cp).isSlice && VexCheck_isCoexistType(pty) &&
                                                 (*cp).genericArgCount > 0u &&
                                                 VexCheck_coexistAccepts(sc, (*cp).genericArgs, (*cp).genericArgCount, at);
                                if (at.isKnown && !coexistOk && !VexCheck_typesCompatible(sc, pty, (*cp).isSlice, at) &&
                                    !(!(*cp).isSlice && !at.isSlice && VexCheck_isSubclassOf(sc, at.name, pty))) {
                                    ctorHadMismatch = true;
                                    readonly VexFile *pCls = !(*cp).isSlice ? VexCheck_findClass((*sc).files, (*sc).fileCount, pty) : nullptr;
                                    if (VexStr_equalsC(at.name, "null") && !(*cp).isSlice &&
                                        (VexCheck_isNonNullableScalar(pty) || (pCls && (*pCls).isScalar))) {
                                        vex_err_null_prim_cannot_pass_null_non_nullable((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(pty.data, (bytes)((i32) pty.len)), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)));
                                    } else {
                                        vex_err_arg_type_constructor_argument_expects_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), (bytes)(a + 1u), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)), VexStr_fromParts(pty.data, (bytes)((i32) pty.len)), (*cp).isSlice ? "[]" : "", VexStr_fromParts(at.name.data, (bytes)((i32) at.name.len)), at.isSlice ? "[]" : "");
                                    }
                                    (*sc).hadError = true;
                                }
                            }
                        }
                        if (ctorHadMismatch && (*e).as.call.argCount >= 2u && (*e).as.call.argCount == (*ctor).paramCount &&
                            (*ctor).paramCount <= 16u) {
                            bool usedParam[16];
                            memset(usedParam, 0, sizeof(usedParam));
                            bool permOk = true;
                            for (bytes a = 0u; a < (*e).as.call.argCount; a++) {
                                VexInferredType at = VexCheck_inferType(sc, (*e).as.call.args[a]);
                                bool matched = false;
                                for (bytes p = 0u; p < (*ctor).paramCount; p++) {
                                    if (usedParam[p]) {
                                        continue;
                                    }
                                    VexStr pty = (*ctor).params[p].typeName;
                                    if (pty.len == 0u || VexCheck_isClassGenericParam(instCls, pty) ||
                                        !at.isKnown ||
                                        VexCheck_typesCompatible(sc, pty, (*ctor).params[p].isSlice, at) ||
                                        (!(*ctor).params[p].isSlice && !at.isSlice && VexCheck_isSubclassOf(sc, at.name, pty))) {
                                        usedParam[p] = true;
                                        matched = true;
                                        break;
                                    }
                                }
                                if (!matched) {
                                    permOk = false;
                                    break;
                                }
                            }
                            if (permOk) {
                                vex_err_ctor_order_arguments_out_order((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)));
                            }
                        }
                    }
                }
            }
            if ((*sc).inHotcode && (*e).as.call.callee) {
                if ((*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                    VexStr cal = (*(*e).as.call.callee).as.lit;
                    if (VexStr_equalsC(cal, "String")) {
                        vex_err_hot_cannot_allocate_string_inside_hotcode((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                        (*sc).hadError = true;
                    } else if (VexStr_equalsC(cal, "Array")) {
                        vex_err_hot_cannot_allocate_array_inside_hotcode((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                        (*sc).hadError = true;
                    }
                    readonly VexFile *targetCls = VexCheck_findClass((*sc).files, (*sc).fileCount, cal);
                    if (targetCls && vex_overseer_has_struct((*sc).overseer, targetCls) && !(*targetCls).isPrimitive && !(*targetCls).isScalar) {
                        vex_err_hot_cannot_allocate_inside_hotcode_function((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*targetCls).className.data, (bytes)((i32) (*targetCls).className.len)));
                        (*sc).hadError = true;
                    }
                } else if ((*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                           (*(*e).as.call.callee).as.member.object &&
                           (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT) {
                    VexStr objLit = (*(*(*e).as.call.callee).as.member.object).as.lit;
                    VexStr fldLit = (*(*e).as.call.callee).as.member.field;
                    if (VexStr_equalsC(objLit, "Console") &&
                        (VexStr_equalsC(fldLit, "print") || VexStr_equalsC(fldLit, "printf") ||
                         VexStr_equalsC(fldLit, "cprint") || VexStr_equalsC(fldLit, "cwrite") ||
                         VexStr_equalsC(fldLit, "throw") || VexStr_equalsC(fldLit, "readLine"))) {
                        vex_err_hot_cannot_call_console_inside_hotcode((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(fldLit.data, (bytes)((i32) fldLit.len)));
                        (*sc).hadError = true;
                    } else if (VexStr_equalsC(objLit, "Array") &&
                               (VexStr_equalsC(fldLit, "copy") || VexStr_equalsC(fldLit, "filter"))) {
                        vex_err_hot_cannot_call_allocating_array_inside((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(fldLit.data, (bytes)((i32) fldLit.len)));
                        (*sc).hadError = true;
                    } else if (VexStr_equalsC(objLit, "UTF8") &&
                               (VexStr_equalsC(fldLit, "fromString") || VexStr_equalsC(fldLit, "toString"))) {
                        vex_err_hot_cannot_call_allocating_utf8_inside((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(fldLit.data, (bytes)((i32) fldLit.len)));
                        (*sc).hadError = true;
                    } else if (VexStr_equalsC(objLit, "String") && VexStr_equalsC(fldLit, "parse")) {
                        vex_err_hot_cannot_call_allocating_string_parse((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                        (*sc).hadError = true;
                    } else if (VexStr_equalsC(objLit, "Relational")) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                          "%s:%u:%u: error: [HOT-CALLS-COLD]: cannot call #coldcode builtin 'Relational.%.*s' inside a #hotcode function\n",
                                          (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                          (i32) fldLit.len, fldLit.data);
                        (*sc).hadError = true;
                    }
                }
            }
            if ((*e).as.call.callee &&
                (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                (*(*e).as.call.callee).as.member.object &&
                (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT &&
                VexStr_equalsC((*(*(*e).as.call.callee).as.member.object).as.lit, "Console") &&
                VexStr_equalsC((*(*e).as.call.callee).as.member.field, "printf")) {
                VexCheck_checkPrintfCall(sc, e);
            }
            if ((*e).as.call.callee) {
                readonly VexFile *cls = nullptr;
                bool isInstanceCall = false;
                VexStr mname;
                memset(&mname, 0, sizeof(VexStr));
                if ((*(*e).as.call.callee).kind == VEX_EXPR_MEMBER) {
                    readonly VexExpr *obj = (*(*e).as.call.callee).as.member.object;
                    mname = (*(*e).as.call.callee).as.member.field;
                    if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                        VexStr targetName = (*obj).as.lit;
                        if ((*sc).currentFile) {
                            bytes vexcClassMatches = 0u;
                            bool matchedAlias = false;
                            for (bytes ii = 0u; ii < (*(*sc).currentFile).importCount; ii++) {
                                readonly VexImport *imp = &(*(*sc).currentFile).imports[ii];
                                if (!(*imp).isExtern || !(*imp).isVexc) {
                                    continue;
                                }
                                if ((*imp).externAlias.len > 0u && VexStr_equals((*imp).externAlias, targetName)) {
                                    matchedAlias = true;
                                    for (bytes fi = 0u; fi < (*sc).fileCount; fi++) {
                                        if ((*sc).files[fi].isFromVexc &&
                                            VexStr_equals((*sc).files[fi].vexcAlias, targetName)) {
                                            cls = &(*sc).files[fi];
                                            break;
                                        }
                                    }
                                    break;
                                }
                                if ((*imp).resolvedClassName.len > 0u &&
                                    VexStr_equals((*imp).resolvedClassName, targetName)) {
                                    vexcClassMatches = vexcClassMatches + 1u;
                                }
                            }
                            if (!matchedAlias && vexcClassMatches > 1u) {
                                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                        "%s:%u:%u: error: [AMBIGUOUS]: class '%.*s' is exported by multiple #import #extern libraries; qualify using Alias.%.*s\n",
                                        (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                        (i32) targetName.len, targetName.data,
                                        (i32) mname.len, mname.data);
                                (*sc).hadError = true;
                            }
                        }
                        if (!cls && VexScope_find(sc, targetName) == nullptr) {
                            readonly VexParamDecl *ctorPd = vex_overseer_find_param_decl((*sc).overseer, (*sc).currentFile, targetName, nullptr);
                            if (ctorPd) {
                                readonly VexParamVariant *ctorPv = vex_overseer_find_param_variant(ctorPd, mname, nullptr);
                                if (!ctorPv) {
                                    vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                      "[PARAM-TAG]: unknown variant '%.*s' on param '%.*s'",
                                                      (i32) mname.len, mname.data,
                                                      (i32) (*ctorPd).name.len, (*ctorPd).name.data);
                                    (*sc).hadError = true;
                                } else if ((*ctorPv).fieldCount > 0u) {
                                    if ((*e).as.call.argCount != (*ctorPv).fieldCount) {
                                        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                          "[PARAM-TYPE]: param '%.*s.%.*s' expects %zu argument(s), got %zu",
                                                          (i32) (*ctorPd).name.len, (*ctorPd).name.data,
                                                          (i32) (*ctorPv).name.len, (*ctorPv).name.data,
                                                          (size_t) (*ctorPv).fieldCount,
                                                          (size_t) (*e).as.call.argCount);
                                        (*sc).hadError = true;
                                    } else {
                                        for (bytes pk = 0u; pk < (*ctorPv).fieldCount; pk++) {
                                            VexCheck_exprLiveness(sc, (*e).as.call.args[pk]);
                                            VexInferredType pat = VexCheck_inferType(sc, (*e).as.call.args[pk]);
                                            bool pSl = (*ctorPv).fieldSlices ? (*ctorPv).fieldSlices[pk] : false;
                                            if (pat.isKnown && !VexCheck_typesCompatible(sc, (*ctorPv).fieldTypes[pk], pSl, pat)) {
                                                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                                  "[PARAM-TYPE]: param '%.*s.%.*s' argument %zu expects '%.*s%s', got '%.*s%s'",
                                                                  (i32) (*ctorPd).name.len, (*ctorPd).name.data,
                                                                  (i32) (*ctorPv).name.len, (*ctorPv).name.data,
                                                                  (size_t) (pk + 1u),
                                                                  (i32) (*ctorPv).fieldTypes[pk].len, (*ctorPv).fieldTypes[pk].data,
                                                                  pSl ? "[]" : "",
                                                                  (i32) pat.name.len, pat.name.data,
                                                                  pat.isSlice ? "[]" : "");
                                                (*sc).hadError = true;
                                            }
                                        }
                                    }
                                } else if ((*e).as.call.argCount != 0u) {
                                    vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                      "[PARAM-TYPE]: empty param '%.*s.%.*s' takes 0 arguments, got %zu",
                                                      (i32) (*ctorPd).name.len, (*ctorPd).name.data,
                                                      (i32) (*ctorPv).name.len, (*ctorPv).name.data,
                                                      (size_t) (*e).as.call.argCount);
                                    (*sc).hadError = true;
                                }
                                break;
                            }
                            cls = VexCheck_findClass((*sc).files, (*sc).fileCount, targetName);
                        }
                        if (VexStr_equalsC(targetName, "Field") && VexStr_equalsC(mname, "get")) {
                            if ((*e).as.call.genericArgCount != 1u) {
                                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                        "%s:%u:%u: error: [FIELD-GET]: Field.get<T>(obj, field) requires exactly 1 concrete type argument <T>\n",
                                        (*sc).filename, (u32)((*e).line), (u32)((*e).col));
                                (*sc).hadError = true;
                            } else {
                                VexStr fty = (*e).as.call.genericArgs[0];
                                if (VexStr_equalsC(fty, "any") || VexStr_equalsC(fty, "void") || VexStr_equalsC(fty, "fn")) {
                                    vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                            "%s:%u:%u: error: [FIELD-GET]: Field.get<%.*s> requires a concrete non-void type argument\n",
                                            (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                            (i32) fty.len, fty.data);
                                    (*sc).hadError = true;
                                }
                            }
                        } else if (cls && (*e).as.call.genericArgCount > 0u) {
                            VexCheck_checkGenericArity(sc, (*cls).className, (*e).as.call.genericArgCount, (*e).line, (*e).col);
                            VexCheck_checkGenericBounds(sc, (*cls).className, (*e).as.call.genericArgs,
                                                        (*e).as.call.genericArgCount, (*e).line, (*e).col);
                        }
                    }
                    if (!cls && obj) {
                        bool isBuiltinStatic = ((*obj).kind == VEX_EXPR_IDENT) &&
                                               VexCheck_isBuiltinIntrinsicClassName((*obj).as.lit);
                        if (!isBuiltinStatic) {
                            bool savedRecvExp = (*sc).hasExpectedRet;
                            (*sc).hasExpectedRet = false;
                            VexInferredType recvTy = VexCheck_inferType(sc, obj);
                            (*sc).hasExpectedRet = savedRecvExp;
                            if (recvTy.isKnown && !recvTy.isSlice && recvTy.name.len > 0u) {
                                readonly VexFile *recvCls = VexCheck_findClass((*sc).files, (*sc).fileCount, recvTy.name);
                                if (recvCls && !VexCheck_findField(sc, recvCls, mname)) {
                                    cls = recvCls;
                                    isInstanceCall = true;
                                }
                            }
                        }
                    }
                } else if ((*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                    VexStr calLit = (*(*e).as.call.callee).as.lit;
                    if (VexCheck_findMethod((*sc).currentFile, calLit) != nullptr ||
                        vex_overseer_find_impl_method((*sc).overseer, (*sc).currentFile, calLit, nullptr) != nullptr ||
                        !VexCheck_classHasExternFn((*sc).currentFile, calLit)) {
                        cls = (*sc).currentFile;
                        mname = calLit;
                    }
                }
                if (cls && mname.len > 0u) {
                    readonly VexFile *ownerCls = cls;
                    bool isAmbig = false;
                    readonly VexMethod *m = nullptr;
                    if (isInstanceCall) {
                        m = VexCheck_findInstanceMethodOverload(sc, ownerCls, mname,
                                                                (*e).as.call.args, (*e).as.call.argCount,
                                                                &isAmbig);
                        if (!m) {
                            readonly VexFile *implOwner = nullptr;
                            readonly VexMethod *imp = vex_overseer_find_impl_method((*sc).overseer, cls, mname, &implOwner);
                            if (imp && (*imp).hasSelf) {
                                m = imp;
                                if (implOwner) {
                                    ownerCls = implOwner;
                                }
                            }
                        }
                        if (!m) {
                            readonly VexFile *chk = cls;
                            bool foundNonSelf = false;
                            for (u32 hop = 0u; chk && hop < 16u; hop++) {
                                for (bytes mi = 0u; mi < (*chk).methodCount; mi++) {
                                    if (VexStr_equals((*chk).methods[mi].name, mname) && !(*chk).methods[mi].hasSelf) {
                                        foundNonSelf = true;
                                        break;
                                    }
                                }
                                if (foundNonSelf || (*chk).parentName.len == 0u) {
                                    break;
                                }
                                chk = VexCheck_findClass((*sc).files, (*sc).fileCount, (*chk).parentName);
                            }
                            if (foundNonSelf) {
                                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                  "%s:%u:%u: error: [CHAIN-SELF]: method '%.*s.%.*s' does not take (self) as parameter 0 and cannot be called or chained on an instance\n",
                                                  (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                  (i32) (*cls).className.len, (*cls).className.data,
                                                  (i32) mname.len, mname.data);
                                (*sc).hadError = true;
                                m = VexCheck_findMethod(cls, mname);
                            }
                        }
                    } else {
                        m = VexCheck_findMethodOverloadEx(sc, ownerCls, mname,
                                                          (*e).as.call.args, (*e).as.call.argCount,
                                                          &isAmbig);
                        for (u32 hop = 0u; !m && ownerCls && (*ownerCls).parentName.len > 0u && hop < 16u; hop++) {
                            ownerCls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*ownerCls).parentName);
                            if (ownerCls) {
                                m = VexCheck_findMethodOverloadEx(sc, ownerCls, mname,
                                                                  (*e).as.call.args, (*e).as.call.argCount,
                                                                  &isAmbig);
                            }
                        }
                        if (!m) {
                            readonly VexFile *implOwner = nullptr;
                            m = vex_overseer_find_impl_method((*sc).overseer, cls, mname, &implOwner);
                            if (m && implOwner) {
                                ownerCls = implOwner;
                            }
                        }
                    }
                    if (isAmbig) {
                        vex_err_overload_ambiguous_call((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts(mname.data, (bytes)((i32) mname.len)));
                        (*sc).hadError = true;
                    }
                    if (!m && (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                        !(cls == (*sc).currentFile && VexCheck_classHasExternFn(cls, mname)) &&
                        !((*cls).enumCount > 0u && VexStr_equalsC(mname, "name")) &&
                        !(VexStr_equalsC((*cls).className, "Array") && VexStr_equalsC(mname, "copy")) &&
                        !VexCheck_isBuiltinIntrinsicMethod((*cls).className, mname) &&
                        !(VexStr_equalsC((*cls).className, "Class") && VexStr_equalsC(mname, "equals"))) {
                        vex_err_method_unknown_method_file_line_col((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts(mname.data, (bytes)((i32) mname.len)));
                        (*sc).hadError = true;
                    }
                    if (m) {
                        if (!isAmbig && (*sc).overseer) {
                            VexExprMeta callMeta;
                            memset(&callMeta, 0, sizeof(callMeta));
                            callMeta.expr = e;
                            callMeta.ownerClass = ownerCls;
                            callMeta.calleeMethod = m;
                            vex_overseer_record_expr((*sc).overseer, callMeta);
                        }

                        if ((*ownerCls).hasVariadicGeneric && (*m).isVariadic && (*m).paramCount > 0u &&
                            (*m).params[(*m).paramCount - 1u].isVariadic && (*e).as.call.argCount >= 1u &&
                            (*e).as.call.args[0] && (*(*e).as.call.args[0]).kind == VEX_EXPR_IDENT) {
                            VexLocalVar *recvVar = VexScope_find(sc, (*(*e).as.call.args[0]).as.lit);
                            if (recvVar && (*recvVar).genericArgCount > 0u) {
                                bytes packPassed = (*e).as.call.argCount - 1u;
                                if (packPassed != (*recvVar).genericArgCount) {
                                    vex_err_arity_expects_pack_argument_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*ownerCls).className.data, (bytes)((i32) (*ownerCls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)), (bytes)((*recvVar).genericArgCount), (bytes)(packPassed));
                                    (*sc).hadError = true;
                                } else {
                                    for (bytes pk = 0u; pk < packPassed; pk++) {
                                        VexStr expTy = (*recvVar).genericArgs[pk];
                                        bool expSlice = false;
                                        if (expTy.len >= 2u && expTy.data[expTy.len - 2u] == '[' && expTy.data[expTy.len - 1u] == ']') {
                                            expTy.len = expTy.len - 2u;
                                            expSlice = true;
                                        }
                                        VexInferredType gotTy = VexCheck_inferType(sc, (*e).as.call.args[pk + 1u]);
                                        if (gotTy.isKnown && !VexCheck_typesCompatible(sc, expTy, expSlice, gotTy)) {
                                            vex_err_arg_type_argument_expects_got_file_line_col((*sc).filename, (u32)((*e).line), (u32)((*e).col), (bytes)(pk + 2u), VexStr_fromParts((*ownerCls).className.data, (bytes)((i32) (*ownerCls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)), VexStr_fromParts(expTy.data, (bytes)((i32) expTy.len)), expSlice ? "[]" : "", VexStr_fromParts(gotTy.name.data, (bytes)((i32) gotTy.name.len)), gotTy.isSlice ? "[]" : "");
                                            (*sc).hadError = true;
                                        }
                                    }
                                }
                            }
                        }
                        if ((*sc).inHotcode) {
                            if ((*ownerCls).isColdcode || (*m).isColdcode ||
                                (!(*m).isHotcode && !(*m).isIntrinsic && !(*m).isAbstract &&
                                 VexCheck_stmtsCallCold((*sc).files, (*sc).fileCount, ownerCls, (*m).body, (*m).bodyCount, 0u))) {
                                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                  "%s:%u:%u: error: [HOT-CALLS-COLD]: cannot call #coldcode method '%.*s.%.*s' inside a #hotcode function\n",
                                                  (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                  (i32) (*cls).className.len, (*cls).className.data,
                                                  (i32) (*m).name.len, (*m).name.data);
                                (*sc).hadError = true;
                            }
                            if (!(*m).isHotcode && !(*m).isIntrinsic && !(*m).isAbstract &&
                                VexCheck_stmtsAllocate((*sc).files, (*sc).fileCount, ownerCls, (*m).body, (*m).bodyCount, 0u)) {
                                vex_err_hot_cannot_call_allocating_method_inside((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)));
                                (*sc).hadError = true;
                            }
                        }
                        if (ownerCls != (*sc).currentFile) {
                            if ((*m).isPrivate) {
                                vex_err_vis_cannot_call_private_method((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)));
                                (*sc).hadError = true;
                            } else if ((*m).isInternal && (*sc).currentFile &&
                                       !vex_overseer_internal_visible((*(*sc).currentFile).packageName, (*ownerCls).packageName)) {
                                vex_err_vis_cannot_call_internal_method_another((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)));
                                (*sc).hadError = true;
                            }
                        }
                        bytes paramOffset = (isInstanceCall && (*m).hasSelf) ? 1u : 0u;
                        bytes effectiveArgCount = (*e).as.call.argCount + paramOffset;
                        if (!(*m).isVariadic && effectiveArgCount != (*m).paramCount) {
                            if ((*m).paramCount > 0u &&
                                (*m).params[(*m).paramCount - 1u].isSlice &&
                                effectiveArgCount > (*m).paramCount) {
                                VexStr sliceTy = (*m).params[(*m).paramCount - 1u].typeName;
                                vex_err_varargs_view_expects_view_parameter_not_unbundled((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)), VexStr_fromParts(sliceTy.data, (bytes)((i32) sliceTy.len)));
                            } else if (!(isInstanceCall && !(*m).hasSelf)) {
                                bytes expectedDisp = (paramOffset > 0u && (*m).paramCount > 0u) ? ((*m).paramCount - 1u) : (*m).paramCount;
                                vex_err_arity_expects_argument_got_file_line_col((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)), expectedDisp, (bytes)((*e).as.call.argCount));
                            }
                            (*sc).hadError = true;
                        } else if ((*m).isVariadic && (*m).paramCount > 0u &&
                                   effectiveArgCount + 1u < (*m).paramCount) {
                            bytes expectedMin = (paramOffset > 0u && (*m).paramCount >= 2u) ? ((*m).paramCount - 2u) : ((*m).paramCount - 1u);
                            vex_err_arity_expects_least_argument_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)), expectedMin, (bytes)((*e).as.call.argCount));
                            (*sc).hadError = true;
                        } else if ((*m).isVariadic && (*m).paramCount > 0u) {
                            u32 vmax = (*m).params[(*m).paramCount - 1u].variadicMax;
                            if (vmax > 0u && effectiveArgCount > ((*m).paramCount - 1u) + (bytes) vmax) {
                                bytes expectedMax = ((*m).paramCount - 1u) + (bytes) vmax;
                                if (paramOffset > 0u && expectedMax >= paramOffset) {
                                    expectedMax = expectedMax - paramOffset;
                                }
                                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)(*e).line, (u32)(*e).col,
                                        "%s:%u:%u: error: [ARITY]: '%.*s.%.*s' accepts at most %zu argument(s) (bounded variadic '...%u'), got %zu\n",
                                        (*sc).filename, (u32)(*e).line, (u32)(*e).col,
                                        (i32)(*cls).className.len, (*cls).className.data,
                                        (i32)(*m).name.len, (*m).name.data,
                                        expectedMax, vmax,
                                        (*e).as.call.argCount);
                                (*sc).hadError = true;
                            }
                        }
                        for (bytes a = 0u; a < (*e).as.call.argCount && (a + paramOffset) < (*m).paramCount; a++) {
                            bytes pIdx = a + paramOffset;
                            if ((*m).params[pIdx].isVariadic) {
                                break;
                            }
                            if ((*m).params[pIdx].isNotNull) {
                                readonly VexExpr *arg = (*e).as.call.args[a];
                                bool argNull = arg && (*arg).kind == VEX_EXPR_NULL;
                                if (!argNull && arg && (*arg).kind == VEX_EXPR_IDENT) {
                                    VexLocalVar *av = VexScope_find(sc, (*arg).as.lit);
                                    if (av && (*av).isNullKnown) {
                                        argNull = true;
                                    }
                                }
                                if (argNull) {
                                    vex_err_null_passing_null_notnull_parameter((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*m).params[pIdx].name.data, (bytes)((i32) (*m).params[pIdx].name.len)));
                                    (*sc).hadError = true;
                                }
                            }
                            if ((*m).params[pIdx].isHandle) {
                                readonly VexExpr *arg = (*e).as.call.args[a];
                                bool argVarIsHandle = false;
                                if (arg && (*arg).kind == VEX_EXPR_IDENT) {
                                    VexLocalVar *av = VexScope_find(sc, (*arg).as.lit);
                                    if (av && (*av).isHandle) {
                                        argVarIsHandle = true;
                                    }
                                }
                                VexInferredType hat = VexCheck_inferType(sc, arg);
                                if (hat.isKnown && !argVarIsHandle && !VexCheck_isHandleType(sc, hat.name, hat.isSlice)) {
                                    vex_err_handle_passing_non_handle_handle_parameter((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(hat.name.data, (bytes)((i32) hat.name.len)), hat.isSlice ? "[]" : "", VexStr_fromParts((*m).params[pIdx].name.data, (bytes)((i32) (*m).params[pIdx].name.len)));
                                    (*sc).hadError = true;
                                }
                            }
                            VexStr pty = (*m).params[pIdx].typeName;
                            if (!(*m).params[pIdx].isSlice && (*m).params[pIdx].paramVariantName.len > 0u) {
                                readonly VexParamDecl *ppd = vex_overseer_find_param_decl((*sc).overseer, ownerCls, pty, nullptr);
                                if (!ppd && VexStr_equals(pty, (*ownerCls).className)) {
                                    (discard) vex_overseer_find_param_variant_unqualified((*sc).overseer, ownerCls, (*m).params[pIdx].paramVariantName, &ppd, nullptr, nullptr);
                                }
                                if (ppd) {
                                    pty = (*ppd).name;
                                }
                            } else if (!(*m).params[pIdx].isSlice && pty.len > 0u && !vex_overseer_is_known_type((*sc).overseer, ownerCls, pty)) {
                                readonly VexParamDecl *ppd = nullptr;
                                if (vex_overseer_find_param_variant_unqualified((*sc).overseer, ownerCls, pty, &ppd, nullptr, nullptr) != nullptr && ppd) {
                                    pty = (*ppd).name;
                                }
                            }
                            if (a == 0u && pIdx == 0u && !isInstanceCall && (*m).params[0].paramVariantName.len > 0u) {
                                readonly VexParamDecl *dpd = vex_overseer_find_param_decl((*sc).overseer, ownerCls, pty, nullptr);
                                if (dpd) {
                                    for (bytes vi = 0u; vi < (*dpd).variantCount; vi++) {
                                        bool covered = false;
                                        for (bytes mi = 0u; mi < (*ownerCls).methodCount; mi++) {
                                            readonly VexMethod *om = &(*ownerCls).methods[mi];
                                            if ((*om).isConstruct || (*om).isDeconstruct || !VexStr_equals((*om).name, (*m).name) || (*om).paramCount == 0u) {
                                                continue;
                                            }
                                            if (VexStr_equals((*om).params[0].paramVariantName, (*dpd).variants[vi].name) ||
                                                ((*om).params[0].paramVariantName.len == 0u && VexStr_equals((*om).params[0].typeName, (*dpd).variants[vi].name))) {
                                                covered = true;
                                                break;
                                            }
                                        }
                                        if (!covered) {
                                            vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*e).line), (u32)((*e).col),
                                                              "[PARAM-EXHAUSTIVE]: call to '%.*s' on param '%.*s' is missing overload for variant '%.*s.%.*s'",
                                                              (i32) (*m).name.len, (*m).name.data,
                                                              (i32) (*dpd).name.len, (*dpd).name.data,
                                                              (i32) (*dpd).name.len, (*dpd).name.data,
                                                              (i32) (*dpd).variants[vi].name.len, (*dpd).variants[vi].name.data);
                                            (*sc).hadError = true;
                                        }
                                    }
                                }
                            }
                            if (pty.len > 0u && !VexCheck_isClassGenericParam(ownerCls, pty)) {
                                bool prevArgHasExp = (*sc).hasExpectedRet;
                                VexStr prevArgExpTy = (*sc).expectedRetType;
                                bool prevArgExpSl = (*sc).expectedRetIsSlice;
                                (*sc).expectedRetType = pty;
                                (*sc).expectedRetIsSlice = (*m).params[pIdx].isSlice;
                                (*sc).hasExpectedRet = true;
                                VexInferredType at = VexCheck_inferType(sc, (*e).as.call.args[a]);
                                (*sc).hasExpectedRet = prevArgHasExp;
                                (*sc).expectedRetType = prevArgExpTy;
                                (*sc).expectedRetIsSlice = prevArgExpSl;
                                bool argIsRangeLit = !(*m).params[pIdx].isSlice && VexStr_equalsC(pty, "range") &&
                                                     (*e).as.call.args[a] && (*(*e).as.call.args[a]).kind == VEX_EXPR_VIEW_LIT &&
                                                     (*(*e).as.call.args[a]).as.viewLit.itemCount == 2u &&
                                                     at.isKnown && (VexCheck_isIntType(at.name) || VexStr_equalsC(at.name, "int_lit"));
                                bool coexistOk = !(*m).params[pIdx].isSlice && VexCheck_isCoexistType(pty) &&
                                                 (*m).params[pIdx].genericArgCount > 0u &&
                                                 VexCheck_coexistAccepts(sc, (*m).params[pIdx].genericArgs, (*m).params[pIdx].genericArgCount, at);
                                if (at.isKnown && !argIsRangeLit && !coexistOk && !VexCheck_typesCompatible(sc, pty, (*m).params[pIdx].isSlice, at) &&
                                    !(!(*m).params[pIdx].isSlice && !at.isSlice && VexCheck_isSubclassOf(sc, at.name, pty))) {
                                    if ((*m).params[pIdx].isSlice && !at.isSlice &&
                                        VexCheck_typesCompatible(sc, pty, false, at)) {
                                        vex_err_varargs_view_argument_expects_view_got_single((*sc).filename, (u32)((*e).line), (u32)((*e).col), (bytes)(a + 1u), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)), VexStr_fromParts(pty.data, (bytes)((i32) pty.len)), VexStr_fromParts(at.name.data, (bytes)((i32) at.name.len)));
                                    } else {
                                        vex_err_arg_type_argument_expects_got_file_line_col((*sc).filename, (u32)((*e).line), (u32)((*e).col), (bytes)(a + 1u), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)), VexStr_fromParts(pty.data, (bytes)((i32) pty.len)), (*m).params[pIdx].isSlice ? "[]" : "", VexStr_fromParts(at.name.data, (bytes)((i32) at.name.len)), at.isSlice ? "[]" : "");
                                    }
                                    (*sc).hadError = true;
                                }
                            }
                        }
                        for (bytes a = 0u; a < (*e).as.call.argCount; a++) {
                            bytes pIdx = a + paramOffset;
                            if (pIdx >= (*m).paramCount) {
                                if ((*m).isVariadic && (*m).paramCount > 0u &&
                                    (*m).params[(*m).paramCount - 1u].isVariadic) {
                                    pIdx = (*m).paramCount - 1u;
                                } else {
                                    break;
                                }
                            }
                            VexExpr *arg = (*e).as.call.args[a];
                            if (arg && (*arg).kind == VEX_EXPR_LAMBDA && (*m).params[pIdx].isFnParam) {
                                for (bytes p = 0u; p < (*arg).as.lambda.paramCount && p < (*m).params[pIdx].fnParamCount; p++) {
                                    if ((*arg).as.lambda.params[p].typeName.len == 0u) {
                                        (*arg).as.lambda.params[p].typeName = (*m).params[pIdx].fnParamTypes[p];
                                        if ((*m).params[pIdx].fnParamSlices) {
                                            (*arg).as.lambda.params[p].isSlice = (*m).params[pIdx].fnParamSlices[p];
                                        }
                                    }
                                }
                                if ((*arg).as.lambda.returnType.len == 0u && (*m).params[pIdx].fnReturnType.len > 0u) {
                                    (*arg).as.lambda.returnType = (*m).params[pIdx].fnReturnType;
                                }
                            }
                        }
                    }
                    if (VexStr_equalsC((*cls).className, "Array") && (*e).as.call.argCount == 2u &&
                        (VexStr_equalsC(mname, "filter") || VexStr_equalsC(mname, "forEach") ||
                         VexStr_equalsC(mname, "any") || VexStr_equalsC(mname, "all") ||
                         VexStr_equalsC(mname, "count"))) {
                        VexExpr *lamArg = (*e).as.call.args[1];
                        if (lamArg && (*lamArg).kind == VEX_EXPR_LAMBDA) {
                            VexInferredType srcTy = VexCheck_inferType(sc, (*e).as.call.args[0]);
                            if (srcTy.isKnown && srcTy.isSlice) {
                                if ((*lamArg).as.lambda.paramCount == 1u &&
                                    (*lamArg).as.lambda.params[0].typeName.len == 0u) {
                                    (*lamArg).as.lambda.params[0].typeName = srcTy.name;
                                    (*lamArg).as.lambda.params[0].isSlice = false;
                                }
                                if ((*lamArg).as.lambda.returnType.len == 0u) {
                                    (*lamArg).as.lambda.returnType = VexStr_fromC(
                                        VexStr_equalsC(mname, "forEach") ? "fn" : "bool");
                                }
                            }
                        }
                    }
                }
            }
            bool prevCallee = (*sc).inCallCallee;
            bool prevCallHasExp = (*sc).hasExpectedRet;
            VexStr prevCallExpTy = (*sc).expectedRetType;
            bool prevCallExpSl = (*sc).expectedRetIsSlice;
            (*sc).hasExpectedRet = false;
            (*sc).inCallCallee = true;
            VexCheck_exprLiveness(sc, (*e).as.call.callee);
            (*sc).inCallCallee = prevCallee;
            bool isObjAddrCall = (*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                                 (*(*e).as.call.callee).as.member.object &&
                                 (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT &&
                                 VexStr_equalsC((*(*(*e).as.call.callee).as.member.object).as.lit, "Object") &&
                                 VexStr_equalsC((*(*e).as.call.callee).as.member.field, "address");
            if (isObjAddrCall && (*e).as.call.argCount == 1u && (*e).as.call.args[0]) {
                VexExprKind ak = (*(*e).as.call.args[0]).kind;
                if (ak != VEX_EXPR_IDENT && ak != VEX_EXPR_MEMBER && ak != VEX_EXPR_INDEX &&
                    ak != VEX_EXPR_STRING && ak != VEX_EXPR_SELF) {
                    vex_err_addr_object_address_requires_addressable_variable((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                    (*sc).hadError = true;
                }
            }
            bool isFnMetaCall = (*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                                (*(*e).as.call.callee).as.member.object &&
                                (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT &&
                                VexStr_equalsC((*(*(*e).as.call.callee).as.member.object).as.lit, "Function");
            readonly VexExprMeta *resolvedMeta = (*sc).overseer ? vex_overseer_lookup_expr((*sc).overseer, e) : nullptr;
            readonly VexMethod *resolvedMeth = resolvedMeta ? (*resolvedMeta).calleeMethod : nullptr;
            bytes resolvedParamOffset = (resolvedMeth && (*resolvedMeth).hasSelf &&
                                         (*resolvedMeth).paramCount > 0u &&
                                         (*e).as.call.argCount < (*resolvedMeth).paramCount)
                                            ? 1u
                                            : 0u;
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (isFnMetaCall && i == 0u && (*e).as.call.args[i]) {
                    VexExprKind ak = (*(*e).as.call.args[i]).kind;
                    if (ak == VEX_EXPR_IDENT) {
                        VexLocalVar *fv = VexScope_find(sc, (*(*e).as.call.args[i]).as.lit);
                        if (fv) {
                            (*fv).wasRead = true;
                        }
                        continue;
                    }
                }
                (*sc).hasExpectedRet = false;
                if (resolvedMeth) {
                    bytes pIdx = i + resolvedParamOffset;
                    if (pIdx >= (*resolvedMeth).paramCount && (*resolvedMeth).isVariadic && (*resolvedMeth).paramCount > 0u) {
                        pIdx = (*resolvedMeth).paramCount - 1u;
                    }
                    if (pIdx < (*resolvedMeth).paramCount && (*resolvedMeth).params[pIdx].typeName.len > 0u) {
                        (*sc).expectedRetType = (*resolvedMeth).params[pIdx].typeName;
                        (*sc).expectedRetIsSlice = (*resolvedMeth).params[pIdx].isSlice;
                        (*sc).hasExpectedRet = true;
                    }
                }
                VexCheck_exprLiveness(sc, (*e).as.call.args[i]);
            }
            (*sc).hasExpectedRet = prevCallHasExp;
            (*sc).expectedRetType = prevCallExpTy;
            (*sc).expectedRetIsSlice = prevCallExpSl;
            break;
        }

        case VEX_EXPR_UNARY:
            if ((*e).as.unary.op == VEX_TOK_AMP) {
                bool prevAmpHasExp = (*sc).hasExpectedRet;
                (*sc).hasExpectedRet = false;
                VexCheck_exprLiveness(sc, (*e).as.unary.operand);
                (*sc).hasExpectedRet = prevAmpHasExp;
                readonly VexExpr *aop = (*e).as.unary.operand;
                VexExprKind ak = aop ? (*aop).kind : VEX_EXPR_NULL;
                bool isBareType = (ak == VEX_EXPR_IDENT &&
                                   !VexScope_find(sc, (*aop).as.lit) &&
                                   (!(*sc).currentFile || !VexCheck_findModVar((*sc).currentFile, (*aop).as.lit)) &&
                                   VexCheck_isTypeName(sc, (*aop).as.lit));
                if (!aop || isBareType ||
                    (ak != VEX_EXPR_IDENT && ak != VEX_EXPR_MEMBER && ak != VEX_EXPR_INDEX &&
                     ak != VEX_EXPR_STRING && ak != VEX_EXPR_SELF)) {
                    vex_err_addr_object_address_requires_addressable_variable((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                    (*sc).hadError = true;
                }
                break;
            }
            VexCheck_exprLiveness(sc, (*e).as.unary.operand);
            if ((*e).as.unary.op == VEX_TOK_BANG) {
                readonly VexExpr *op = (*e).as.unary.operand;
                if (op && (*op).kind == VEX_EXPR_UNARY && (*op).as.unary.op == VEX_TOK_BANG && (*op).as.unary.operand) {
                    VexInferredType innerTy = VexCheck_inferType(sc, (*op).as.unary.operand);
                    if (innerTy.isKnown && !innerTy.isSlice && VexStr_equalsC(innerTy.name, "bool")) {
                        vex_hint_h_style_002_simplifiable_expression((*sc).filename, (u32)((*e).line), (u32)((*e).col), "x");
                    }
                }
            }
            if ((*e).as.unary.op == VEX_TOK_PLUS_PLUS || (*e).as.unary.op == VEX_TOK_MINUS_MINUS) {
                readonly VexExpr *op = (*e).as.unary.operand;
                if (op && (*op).kind == VEX_EXPR_IDENT) {
                    VexLocalVar *v = VexScope_find(sc, (*op).as.lit);
                    if (v && ((*v).isFinal || (!(*v).isSlice && VexCheck_isFinalWrapperType(sc, (*v).typeName)))) {
                        vex_err_final_cannot_mutate_final_variable((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                        (*sc).hadError = true;
                    } else if (!v && (*sc).currentFile) {
                        readonly VexModuleVar *mv = VexCheck_findModVar((*sc).currentFile, (*op).as.lit);
                        if (mv && ((*mv).isFinal || (!(*mv).isSlice && VexCheck_isFinalWrapperType(sc, (*mv).typeName)))) {
                            vex_err_final_cannot_mutate_final_module_variable((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*mv).name.data, (bytes)((i32) (*mv).name.len)));
                            (*sc).hadError = true;
                        }
                    }
                } else if (op && (*op).kind == VEX_EXPR_MEMBER) {
                    VexCheck_checkFinalMemberMutation(sc, op, (*e).line, (*e).col);
                }
            }
            VexCheck_checkUnaryOp(sc, e);
            break;

        case VEX_EXPR_BINARY: {
            readonly VexExpr *bl = (*e).as.binary.left;
            readonly VexExpr *br = (*e).as.binary.right;
            VexTokenKind bop = (*e).as.binary.op;
            VexCheck_exprLiveness(sc, bl);
            VexCheck_exprLiveness(sc, br);
            if ((*sc).inHotcode && bop == VEX_TOK_PLUS) {
                VexInferredType lt = VexCheck_inferType(sc, bl);
                VexInferredType rt = VexCheck_inferType(sc, br);
                if ((lt.isKnown && !lt.isSlice && VexStr_equalsC(lt.name, "string")) ||
                    (rt.isKnown && !rt.isSlice && VexStr_equalsC(rt.name, "string"))) {
                    vex_err_hot_cannot_concatenate_strings_inside_hotcode((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                    (*sc).hadError = true;
                }
            }
            if (bop == VEX_TOK_EQ || bop == VEX_TOK_NEQ) {
                bool lClass = VexCheck_isClassInstanceExpr(sc, bl);
                bool rClass = VexCheck_isClassInstanceExpr(sc, br);
                if (lClass && rClass) {
                    vex_err_eq_cannot_compare_class_instances_use((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                    (*sc).hadError = true;
                }
                if (bl && br) {
                    readonly VexExpr *nullOther = nullptr;
                    if ((*bl).kind == VEX_EXPR_NULL && (*br).kind != VEX_EXPR_NULL) {
                        nullOther = br;
                    } else if ((*br).kind == VEX_EXPR_NULL && (*bl).kind != VEX_EXPR_NULL) {
                        nullOther = bl;
                    }
                    if (nullOther) {
                        VexInferredType ot = VexCheck_inferType(sc, nullOther);
                        if (ot.isKnown && !ot.isSlice &&
                            (VexCheck_isClassTypeName(sc, ot.name) || VexStr_equalsC(ot.name, "fn") ||
                             VexStr_equalsC(ot.name, "any"))) {
                            vex_err_null_redundant_null_comparison((*sc).filename, (u32)((*e).line), (u32)((*e).col), ot.name, bop == VEX_TOK_EQ ? "==" : "!=");
                            (*sc).hadError = true;
                        }
                    }
                    if ((*br).kind == VEX_EXPR_BOOL && (*bl).kind != VEX_EXPR_BOOL) {
                        bool isPos = (bop == VEX_TOK_EQ) ? (*br).as.boolVal : !(*br).as.boolVal;
                        vex_hint_h_style_002_simplifiable_expression((*sc).filename, (u32)((*e).line), (u32)((*e).col), isPos ? "x" : "!x");
                    } else if ((*bl).kind == VEX_EXPR_BOOL && (*br).kind != VEX_EXPR_BOOL) {
                        bool isPos = (bop == VEX_TOK_EQ) ? (*bl).as.boolVal : !(*bl).as.boolVal;
                        vex_hint_h_style_002_simplifiable_expression((*sc).filename, (u32)((*e).line), (u32)((*e).col), isPos ? "x" : "!x");
                    }
                }
            } else if (bl && br) {
                bool lZero = (*bl).kind == VEX_EXPR_INT && VexStr_equalsC((*bl).as.lit, "0");
                bool rZero = (*br).kind == VEX_EXPR_INT && VexStr_equalsC((*br).as.lit, "0");
                bool lOne = (*bl).kind == VEX_EXPR_INT && VexStr_equalsC((*bl).as.lit, "1");
                bool rOne = (*br).kind == VEX_EXPR_INT && VexStr_equalsC((*br).as.lit, "1");
                bool lNonInt = (*bl).kind != VEX_EXPR_INT;
                bool rNonInt = (*br).kind != VEX_EXPR_INT;
                if (((bop == VEX_TOK_PLUS || bop == VEX_TOK_PIPE || bop == VEX_TOK_CARET) &&
                     ((rZero && lNonInt) || (lZero && rNonInt))) ||
                    (bop == VEX_TOK_MINUS && rZero && lNonInt) ||
                    (bop == VEX_TOK_STAR && ((rOne && lNonInt) || (lOne && rNonInt))) ||
                    (bop == VEX_TOK_SLASH && rOne && lNonInt)) {
                    vex_hint_h_style_002_simplifiable_expression((*sc).filename, (u32)((*e).line), (u32)((*e).col), "x");
                }
            }
            VexCheck_checkBinaryOp(sc, e);
            break;
        }



        default:
            break;
    }
}

static bool VexCheck_caseMatchesEnumVariant(readonly VexExpr *val, VexStr enumName, VexStr variantName)
{
    if (!val || (*val).kind != VEX_EXPR_MEMBER || !(*val).as.member.object) {
        return false;
    }
    if (!VexStr_equals((*val).as.member.field, variantName)) {
        return false;
    }
    readonly VexExpr *obj = (*val).as.member.object;
    if ((*obj).kind == VEX_EXPR_IDENT && VexStr_equals((*obj).as.lit, enumName)) {
        return true;
    }
    if ((*obj).kind == VEX_EXPR_MEMBER && VexStr_equals((*obj).as.member.field, enumName)) {
        return true;
    }
    return false;
}

static bool VexCheck_isConstCaseExpr(readonly VexScope *sc, readonly VexExpr *val)
{
    if (!val) {
        return false;
    }
    i64 tmp = 0;
    if (VexCheck_evalConstInt(val, &tmp)) {
        return true;
    }
    if ((*val).kind == VEX_EXPR_CHAR || (*val).kind == VEX_EXPR_BOOL || (*val).kind == VEX_EXPR_STRING) {
        return true;
    }
    if ((*val).kind == VEX_EXPR_MEMBER && (*val).as.member.object) {
        readonly VexExpr *obj = (*val).as.member.object;
        if ((*obj).kind == VEX_EXPR_IDENT) {
            if (VexCheck_findEnum((*sc).files, (*sc).fileCount, (*obj).as.lit)) {
                return true;
            }
            readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*obj).as.lit);
            if (cls) {
                readonly VexModuleVar *mv = VexCheck_findModVar(cls, (*val).as.member.field);
                if (mv && ((*mv).isFinal || VexStr_equalsC((*mv).typeName, "Enum"))) {
                    return true;
                }
            }
        } else if ((*obj).kind == VEX_EXPR_MEMBER) {
            if (VexCheck_findEnum((*sc).files, (*sc).fileCount, (*obj).as.member.field)) {
                return true;
            }
        }
    }
    return false;
}

static bool VexCheck_caseValuesEqual(readonly VexExpr *v1, readonly VexExpr *v2)
{
    if (!v1 || !v2) {
        return false;
    }
    i64 i1 = 0;
    i64 i2 = 0;
    if (VexCheck_evalConstInt(v1, &i1) && VexCheck_evalConstInt(v2, &i2) && i1 == i2) {
        return true;
    }
    if ((*v1).kind == VEX_EXPR_MEMBER && (*v2).kind == VEX_EXPR_MEMBER &&
        (*v1).as.member.object && (*v2).as.member.object &&
        (*(*v1).as.member.object).kind == VEX_EXPR_IDENT &&
        (*(*v2).as.member.object).kind == VEX_EXPR_IDENT &&
        VexStr_equals((*(*v1).as.member.object).as.lit, (*(*v2).as.member.object).as.lit) &&
        VexStr_equals((*v1).as.member.field, (*v2).as.member.field)) {
        return true;
    }
    if ((*v1).kind == VEX_EXPR_CHAR && (*v2).kind == VEX_EXPR_CHAR &&
        VexStr_equals((*v1).as.lit, (*v2).as.lit)) {
        return true;
    }
    if ((*v1).kind == VEX_EXPR_STRING && (*v2).kind == VEX_EXPR_STRING &&
        VexStr_equals((*v1).as.lit, (*v2).as.lit)) {
        return true;
    }
    return false;
}

bool VexCheck_extractCoexistCase(readonly VexSwitchCase *cs, VexStr *outType, bool *outIsSlice,
                                 const VexStr **outGenArgs, bytes *outGenCount, VexStr *outVarName)
{
    if (!cs || (*cs).isDefault) {
        return false;
    }
    if ((*cs).isTypeCase) {
        if (outType) {
            *outType = (*cs).caseTypeName;
        }
        if (outIsSlice) {
            *outIsSlice = (*cs).caseIsSlice;
        }
        if (outGenArgs) {
            *outGenArgs = (*cs).caseGenericArgs;
        }
        if (outGenCount) {
            *outGenCount = (*cs).caseGenericArgCount;
        }
        if (outVarName) {
            *outVarName = (*cs).caseVarName;
        }
        return true;
    }
    if ((*cs).valueCount == 1u && (*cs).values[0] && (*(*cs).values[0]).kind == VEX_EXPR_IDENT) {
        if (outType) {
            *outType = (*(*cs).values[0]).as.lit;
        }
        if (outIsSlice) {
            *outIsSlice = false;
        }
        if (outGenArgs) {
            *outGenArgs = nullptr;
        }
        if (outGenCount) {
            *outGenCount = 0u;
        }
        if (outVarName) {
            *outVarName = VexStr_fromC("");
        }
        return true;
    }
    return false;
}

static bool VexCheck_coexistArmMatchesCase(VexStr arm, readonly VexSwitchCase *cs)
{
    VexStr caseTy = VexStr_fromC("");
    bool caseSl = false;
    if (!VexCheck_extractCoexistCase(cs, &caseTy, &caseSl, nullptr, nullptr, nullptr)) {
        return false;
    }
    VexStr armBase = arm;
    bool armSlice = false;
    if (armBase.len >= 2u && armBase.data[armBase.len - 2u] == '[' && armBase.data[armBase.len - 1u] == ']') {
        armBase.len = armBase.len - 2u;
        armSlice = true;
    }
    for (bytes gi = 0u; gi < armBase.len; gi++) {
        if (armBase.data[gi] == '<') {
            armBase.len = gi;
            break;
        }
    }
    if (armSlice != caseSl) {
        return false;
    }
    return VexStr_equals(armBase, caseTy) ||
           Primitive_areEquivalent(armBase, caseTy);
}

fn VexCheck_switchExhaustive(VexScope *sc, readonly VexStmt *s)
{
    VexInferredType swTy = VexCheck_inferType(sc, (*s).as.switchStmt.expr);
    if (swTy.isKnown && !swTy.isSlice) {
        readonly VexParamDecl *pdecl = vex_overseer_find_param_decl((*sc).overseer, (*sc).currentFile, swTy.name, nullptr);
        if (pdecl) {
            bool hasDefault = false;
            bool seen[64];
            memset(seen, 0, sizeof(seen));
            for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                readonly VexSwitchCase *cs = &(*s).as.switchStmt.cases[c];
                if ((*cs).isDefault) {
                    hasDefault = true;
                    continue;
                }
                for (bytes vi = 0u; vi < (*cs).valueCount; vi++) {
                    readonly VexExpr *ve = (*cs).values[vi];
                    bytes tagIdx = 0u;
                    bool matched = false;
                    if (ve && (*ve).kind == VEX_EXPR_MEMBER && (*ve).as.member.object &&
                        (*(*ve).as.member.object).kind == VEX_EXPR_IDENT &&
                        VexStr_equals((*(*ve).as.member.object).as.lit, (*pdecl).name) &&
                        vex_overseer_find_param_variant(pdecl, (*ve).as.member.field, &tagIdx) != nullptr) {
                        matched = true;
                    }
                    if (!matched) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*cs).line), 1u,
                                          "[PARAM-TAG]: switch case on param '%.*s' must match a variant '%.*s.<Variant>'",
                                          (i32) (*pdecl).name.len, (*pdecl).name.data,
                                          (i32) (*pdecl).name.len, (*pdecl).name.data);
                        (*sc).hadError = true;
                    } else if (tagIdx < 64u && !(*cs).guard) {
                        seen[tagIdx] = true;
                    }
                }
            }
            if (!hasDefault) {
                for (bytes vi = 0u; vi < (*pdecl).variantCount && vi < 64u; vi++) {
                    if (!seen[vi]) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                                          "[PARAM-EXHAUSTIVE]: non-exhaustive switch on param '%.*s': missing variant '%.*s.%.*s'",
                                          (i32) (*pdecl).name.len, (*pdecl).name.data,
                                          (i32) (*pdecl).name.len, (*pdecl).name.data,
                                          (i32) (*pdecl).variants[vi].name.len, (*pdecl).variants[vi].name.data);
                        (*sc).hadError = true;
                    }
                }
            }
            return;
        }
    }
    if (swTy.isKnown && !swTy.isSlice && VexCheck_isCoexistType(swTy.name)) {
        const VexStr *arms = nullptr;
        bytes armCount = 0u;
        (void) VexCheck_resolveExprGenericArgs(sc, (*s).as.switchStmt.expr, &arms, &armCount);
        bytes defaultCount = 0u;
        for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
            readonly VexSwitchCase *cs = &(*s).as.switchStmt.cases[c];
            if ((*cs).isDefault) {
                defaultCount = defaultCount + 1u;
                if (defaultCount > 1u) {
                    vex_err_dup_case_duplicate_default_arm_switch((*sc).filename, (u32)((*cs).line));
                    (*sc).hadError = true;
                }
                continue;
            }
            VexStr caseTy = VexStr_fromC("");
            bool caseSl = false;
            if (!VexCheck_extractCoexistCase(cs, &caseTy, &caseSl, nullptr, nullptr, nullptr)) {
                vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*cs).line), 1u,
                        "%s:%u:1: error: [COEXIST-SWITCH]: switch on coexist<...> requires typed case arms (case Type: or case Type name:)\n",
                        (*sc).filename, (u32)((*cs).line));
                (*sc).hadError = true;
                continue;
            }
            if (armCount > 0u) {
                bool inArms = false;
                for (bytes ai = 0u; ai < armCount; ai++) {
                    if (VexCheck_coexistArmMatchesCase(arms[ai], cs)) {
                        inArms = true;
                        break;
                    }
                }
                if (!inArms) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*cs).line), 1u,
                            "%s:%u:1: error: [COEXIST-SWITCH]: case type '%.*s%s' is not an arm of this coexist<...>\n",
                            (*sc).filename, (u32)((*cs).line),
                            (i32) caseTy.len, caseTy.data,
                            caseSl ? "[]" : "");
                    (*sc).hadError = true;
                }
            }
            if (!(*cs).guard) {
                for (bytes k = c + 1u; k < (*s).as.switchStmt.caseCount; k++) {
                    readonly VexSwitchCase *other = &(*s).as.switchStmt.cases[k];
                    VexStr oTy = VexStr_fromC("");
                    bool oSl = false;
                    if (VexCheck_extractCoexistCase(other, &oTy, &oSl, nullptr, nullptr, nullptr) &&
                        oSl == caseSl &&
                        (VexStr_equals(oTy, caseTy) ||
                         Primitive_areEquivalent(oTy, caseTy))) {
                        vex_err_dup_case_duplicate_case_label_switch((*sc).filename, (u32)((*other).line));
                        (*sc).hadError = true;
                    }
                }
            }
        }
        if (defaultCount == 0u && armCount > 0u) {
            for (bytes ai = 0u; ai < armCount; ai++) {
                bool covered = false;
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    if (!(*s).as.switchStmt.cases[c].guard &&
                        VexCheck_coexistArmMatchesCase(arms[ai], &(*s).as.switchStmt.cases[c])) {
                        covered = true;
                        break;
                    }
                }
                if (!covered) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                            "%s:%u:%u: error: [SWITCH]: non-exhaustive switch on coexist<...> -- missing arm '%.*s'\n",
                            (*sc).filename, (u32)((*s).line), (u32)((*s).col),
                            (i32) arms[ai].len, arms[ai].data);
                    (*sc).hadError = true;
                }
            }
        }
        return;
    }
    bool isStrSw = swTy.isKnown && !swTy.isSlice && VexStr_equalsC(swTy.name, "string");
    readonly VexEnumDecl *ed = (swTy.isKnown && !swTy.isSlice && swTy.name.len > 0u)
                                   ? VexCheck_findEnum((*sc).files, (*sc).fileCount, swTy.name)
                                   : nullptr;
    bytes defaultCount = 0u;
    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
        if ((*s).as.switchStmt.cases[c].isDefault) {
            defaultCount = defaultCount + 1u;
            if (defaultCount > 1u) {
                vex_err_dup_case_duplicate_default_arm_switch((*sc).filename, (u32)((*s).as.switchStmt.cases[c].line));
                (*sc).hadError = true;
            }
            continue;
        }
        for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
            readonly VexExpr *v1 = (*s).as.switchStmt.cases[c].values[vi];
            if (v1 && !VexCheck_isConstCaseExpr(sc, v1)) {
                vex_err_switch_case_label_must_compile_time((*sc).filename, (u32)((*s).as.switchStmt.cases[c].line));
                (*sc).hadError = true;
            } else if (v1 && isStrSw && (*v1).kind != VEX_EXPR_STRING) {
                vex_err_switch_case_label_string_switch_must((*sc).filename, (u32)((*s).as.switchStmt.cases[c].line));
                (*sc).hadError = true;
            } else if (v1 && swTy.isKnown && !swTy.isSlice && !VexStr_equalsC(swTy.name, "any")) {
                VexInferredType caseTy = VexCheck_inferType(sc, v1);
                if (caseTy.isKnown && !VexCheck_typesCompatible(sc, swTy.name, false, caseTy)) {
                    bool isEnumErr = ed != nullptr || VexCheck_isEnumType(sc, caseTy.name);
                    if (isEnumErr) { vex_err_enum_case_label_type_does_not((*sc).filename, (u32)((*s).as.switchStmt.cases[c].line), VexStr_fromParts(caseTy.name.data, (bytes)((i32) caseTy.name.len)), caseTy.isSlice ? "[]" : "", VexStr_fromParts(swTy.name.data, (bytes)((i32) swTy.name.len))); } else { vex_err_switch_case_label_type_does_not((*sc).filename, (u32)((*s).as.switchStmt.cases[c].line), VexStr_fromParts(caseTy.name.data, (bytes)((i32) caseTy.name.len)), caseTy.isSlice ? "[]" : "", VexStr_fromParts(swTy.name.data, (bytes)((i32) swTy.name.len))); }
                    (*sc).hadError = true;
                }
            }
            for (bytes vj = vi + 1u; vj < (*s).as.switchStmt.cases[c].valueCount; vj++) {
                readonly VexExpr *v2 = (*s).as.switchStmt.cases[c].values[vj];
                if (VexCheck_caseValuesEqual(v1, v2)) {
                    vex_err_dup_case_duplicate_case_label_switch((*sc).filename, (u32)((*s).as.switchStmt.cases[c].line));
                    (*sc).hadError = true;
                }
            }
            if (!(*s).as.switchStmt.cases[c].guard) {
                for (bytes k = c + 1u; k < (*s).as.switchStmt.caseCount; k++) {
                    if ((*s).as.switchStmt.cases[k].isDefault) {
                        continue;
                    }
                    for (bytes vj = 0u; vj < (*s).as.switchStmt.cases[k].valueCount; vj++) {
                        readonly VexExpr *v2 = (*s).as.switchStmt.cases[k].values[vj];
                        if (VexCheck_caseValuesEqual(v1, v2)) {
                            vex_err_dup_case_duplicate_case_label_switch((*sc).filename, (u32)((*s).as.switchStmt.cases[k].line));
                            (*sc).hadError = true;
                        }
                    }
                }
            }
        }
    }

    if (!ed) {
        return;
    }
    if (defaultCount > 0u) {
        return;
    }
    for (bytes vi = 0u; vi < (*ed).variantCount; vi++) {
        VexStr vname = (*ed).variants[vi];
        bool covered = false;
        for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
            if ((*s).as.switchStmt.cases[c].guard) {
                continue;
            }
            for (bytes k = 0u; k < (*s).as.switchStmt.cases[c].valueCount; k++) {
                readonly VexExpr *val = (*s).as.switchStmt.cases[c].values[k];
                if (VexCheck_caseMatchesEnumVariant(val, (*ed).name, vname)) {
                    covered = true;
                    break;
                }
            }
            if (covered) {
                break;
            }
        }
        if (!covered) {
            vex_err_switch_non_exhaustive_switch_enum_missing((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*ed).name.data, (bytes)((i32) (*ed).name.len)), VexStr_fromParts((*ed).name.data, (bytes)((i32) (*ed).name.len)), VexStr_fromParts(vname.data, (bytes)((i32) vname.len)));
            (*sc).hadError = true;
        }
    }
}

bool VexCheck_isSystemCrashCall(readonly VexExpr *e)
{
    if (!e || (*e).kind != VEX_EXPR_CALL || !(*e).as.call.callee) {
        return false;
    }
    readonly VexExpr *cal = (*e).as.call.callee;
    if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
        (*(*cal).as.member.object).kind == VEX_EXPR_IDENT &&
        VexStr_equalsC((*(*cal).as.member.object).as.lit, "System") &&
        VexStr_equalsC((*cal).as.member.field, "crash")) {
        return true;
    }
    return false;
}

static bool VexCheck_switchCoversAll(VexScope *sc, readonly VexStmt *s)
{
    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
        if ((*s).as.switchStmt.cases[c].isDefault) {
            return true;
        }
    }
    if (!sc) {
        return false;
    }
    VexInferredType swTy = VexCheck_inferType(sc, (*s).as.switchStmt.expr);
    if (!swTy.isKnown || swTy.isSlice || swTy.name.len == 0u) {
        return false;
    }
    if (VexCheck_isCoexistType(swTy.name)) {
        const VexStr *arms = nullptr;
        bytes armCount = 0u;
        if (!VexCheck_resolveExprGenericArgs(sc, (*s).as.switchStmt.expr, &arms, &armCount) || armCount == 0u) {
            return false;
        }
        for (bytes ai = 0u; ai < armCount; ai++) {
            bool covered = false;
            for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                if (!(*s).as.switchStmt.cases[c].guard &&
                    VexCheck_coexistArmMatchesCase(arms[ai], &(*s).as.switchStmt.cases[c])) {
                    covered = true;
                    break;
                }
            }
            if (!covered) {
                return false;
            }
        }
        return true;
    }
    readonly VexParamDecl *pdecl = vex_overseer_find_param_decl((*sc).overseer, (*sc).currentFile, swTy.name, nullptr);
    if (pdecl && (*pdecl).variantCount > 0u) {
        for (bytes vi = 0u; vi < (*pdecl).variantCount; vi++) {
            bool covered = false;
            for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                if ((*s).as.switchStmt.cases[c].guard) {
                    continue;
                }
                for (bytes k = 0u; k < (*s).as.switchStmt.cases[c].valueCount; k++) {
                    readonly VexExpr *val = (*s).as.switchStmt.cases[c].values[k];
                    if (VexCheck_caseMatchesEnumVariant(val, (*pdecl).name, (*pdecl).variants[vi].name)) {
                        covered = true;
                        break;
                    }
                }
                if (covered) {
                    break;
                }
            }
            if (!covered) {
                return false;
            }
        }
        return true;
    }
    readonly VexEnumDecl *ed = VexCheck_findEnum((*sc).files, (*sc).fileCount, swTy.name);
    if (!ed || (*ed).variantCount == 0u) {
        return false;
    }
    for (bytes vi = 0u; vi < (*ed).variantCount; vi++) {
        bool covered = false;
        for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
            if ((*s).as.switchStmt.cases[c].guard) {
                continue;
            }
            for (bytes k = 0u; k < (*s).as.switchStmt.cases[c].valueCount; k++) {
                readonly VexExpr *val = (*s).as.switchStmt.cases[c].values[k];
                if (VexCheck_caseMatchesEnumVariant(val, (*ed).name, (*ed).variants[vi])) {
                    covered = true;
                    break;
                }
            }
            if (covered) {
                break;
            }
        }
        if (!covered) {
            return false;
        }
    }
    return true;
}

static bool VexCheck_stmtsHasBreak(VexStmt *readonly *stmts, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_BREAK:
                return true;
            case VEX_STMT_IF:
                if (VexCheck_stmtsHasBreak((*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount) ||
                    VexCheck_stmtsHasBreak((*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount)) {
                    return true;
                }
                break;
            case VEX_STMT_SWITCH:
                break;
            default:
                break;
        }
    }
    return false;
}

bool VexCheck_stmtsAlwaysExit(VexScope *sc, VexStmt *readonly *stmts, bytes count, bool allowLoopCtrl)
{
    bytes savedCount = sc ? (*sc).count : 0u;
    bool result = false;
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL:
                if (sc && !(*s).as.varDecl.isFnVar && (*s).as.varDecl.varName.len > 0u) {
                    VexScope_add(sc, (*s).as.varDecl.varName, (*s).as.varDecl.typeName,
                                 (*s).as.varDecl.isSlice, (*s).as.varDecl.isFinal,
                                 (*s).as.varDecl.isAtomic, false, false, 0u, (*s).line);
                    if ((*s).as.varDecl.genericArgCount > 0u) {
                        VexLocalVar *lv = &(*sc).vars[(*sc).count - 1u];
                        (*lv).genericArgs = (*s).as.varDecl.genericArgs;
                        (*lv).genericArgCount = (*s).as.varDecl.genericArgCount;
                        (*lv).wasRead = true;
                    }
                }
                break;
            case VEX_STMT_RETURN:
                result = true;
                break;
            case VEX_STMT_BREAK:
                if (allowLoopCtrl) {
                    result = true;
                }
                break;
            case VEX_STMT_CONTINUE:
                if (allowLoopCtrl) {
                    result = true;
                }
                break;
            case VEX_STMT_EXPR:
                if (VexCheck_isSystemCrashCall((*s).as.exprStmt.expr)) {
                    result = true;
                }
                break;
            case VEX_STMT_IF:
                if ((*s).as.ifStmt.elseCount > 0u &&
                    VexCheck_stmtsAlwaysExit(sc, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, allowLoopCtrl) &&
                    VexCheck_stmtsAlwaysExit(sc, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, allowLoopCtrl)) {
                    result = true;
                }
                break;
            case VEX_STMT_WHILE:
                if ((*s).as.whileStmt.cond && (*(*s).as.whileStmt.cond).kind == VEX_EXPR_BOOL &&
                    (*(*s).as.whileStmt.cond).as.boolVal &&
                    !VexCheck_stmtsHasBreak((*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount)) {
                    result = true;
                }
                break;
            case VEX_STMT_FOR_C:
                if (!(*s).as.forC.cond &&
                    !VexCheck_stmtsHasBreak((*s).as.forC.body, (*s).as.forC.bodyCount)) {
                    result = true;
                }
                break;
            case VEX_STMT_SWITCH:
                if ((*s).as.switchStmt.caseCount > 0u && VexCheck_switchCoversAll(sc, s)) {
                    bool allExit = true;
                    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                        if (!VexCheck_stmtsAlwaysExit(sc, (*s).as.switchStmt.cases[c].body,
                                                      (*s).as.switchStmt.cases[c].bodyCount, allowLoopCtrl)) {
                            allExit = false;
                            break;
                        }
                    }
                    if (allExit) {
                        result = true;
                    }
                }
                break;
            default:
                break;
        }
        if (result) {
            break;
        }
    }
    if (sc) {
        (*sc).count = savedCount;
    }
    return result;
}

static bool VexCheck_exprCallsMethod(VexScope *sc, readonly VexExpr *e, VexStr clsName, readonly VexMethod *selfMeth)
{
    if (!e || !selfMeth) {
        return false;
    }
    VexStr methName = (*selfMeth).name;
    switch ((*e).kind) {
        case VEX_EXPR_CALL:
            if ((*e).as.call.callee) {
                readonly VexExpr *cal = (*e).as.call.callee;
                bool bareMatch = (*cal).kind == VEX_EXPR_IDENT &&
                                 VexStr_equals((*cal).as.lit, methName) &&
                                 !VexCheck_classHasExternFn((*sc).currentFile, methName);
                bool qualMatch = (*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                                 (*(*cal).as.member.object).kind == VEX_EXPR_IDENT &&
                                 VexStr_equals((*(*cal).as.member.object).as.lit, clsName) &&
                                 VexStr_equals((*cal).as.member.field, methName);
                bool nameMatch = bareMatch || qualMatch;
                if (nameMatch) {
                    readonly VexMethod *target = VexCheck_findMethodOverload(
                        sc, (*sc).currentFile, methName,
                        (*e).as.call.args, (*e).as.call.argCount);
                    if (target == selfMeth) {
                        return true;
                    }
                }
            }
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (VexCheck_exprCallsMethod(sc, (*e).as.call.args[i], clsName, selfMeth)) {
                    return true;
                }
            }
            return false;
        case VEX_EXPR_BINARY:
            return VexCheck_exprCallsMethod(sc, (*e).as.binary.left, clsName, selfMeth) ||
                   VexCheck_exprCallsMethod(sc, (*e).as.binary.right, clsName, selfMeth);
        case VEX_EXPR_UNARY:
            return VexCheck_exprCallsMethod(sc, (*e).as.unary.operand, clsName, selfMeth);
        case VEX_EXPR_CAST:
            return VexCheck_exprCallsMethod(sc, (*e).as.cast.operand, clsName, selfMeth);
        case VEX_EXPR_TERNARY:
            return VexCheck_exprCallsMethod(sc, (*e).as.ternary.cond, clsName, selfMeth);
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                if (VexCheck_exprCallsMethod(sc, (*e).as.viewLit.items[i], clsName, selfMeth)) {
                    return true;
                }
            }
            return false;
        default:
            return false;
    }
}

bool VexCheck_hasUnconditionalSelfRec(VexScope *sc, VexStr clsName, readonly VexMethod *selfMeth,
                                             VexStmt *readonly *stmts, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_RETURN:
                return VexCheck_exprCallsMethod(sc, (*s).as.ret.value, clsName, selfMeth);
            case VEX_STMT_BREAK:
            case VEX_STMT_CONTINUE:
            case VEX_STMT_IF:
            case VEX_STMT_SWITCH:
            case VEX_STMT_WHILE:
            case VEX_STMT_FOR_C:
            case VEX_STMT_FOR_IN:
                return false;
            case VEX_STMT_EXPR:
                if (VexCheck_isSystemCrashCall((*s).as.exprStmt.expr)) {
                    return false;
                }
                if (VexCheck_exprCallsMethod(sc, (*s).as.exprStmt.expr, clsName, selfMeth)) {
                    return true;
                }
                break;
            case VEX_STMT_VAR_DECL:
                if (VexCheck_exprCallsMethod(sc, (*s).as.varDecl.init, clsName, selfMeth)) {
                    return true;
                }
                break;
            case VEX_STMT_ASSIGN:
                if (VexCheck_exprCallsMethod(sc, (*s).as.assign.value, clsName, selfMeth)) {
                    return true;
                }
                break;
            default:
                break;
        }
    }
    return false;
}

static bool VexCheck_isAssignOp(VexTokenKind op)
{
    return vex_tok_is_assign(op);
}

static bool VexCheck_isUnsignedIntType(VexStr ty)
{
    return vex_prim_is_unsigned(ty);
}

struct VexCheckUnsignedInitCtx {
    readonly VexForInitVar *inits;
    bytes                   initCount;
    bool                    found;
};

static bool VexCheck_onUnsignedInitExpr(readonly VexExpr *e, any ud)
{
    struct VexCheckUnsignedInitCtx *ctx = (struct VexCheckUnsignedInitCtx *) ud;
    if ((*e).kind == VEX_EXPR_IDENT) {
        for (bytes k = 0u; k < (*ctx).initCount; k++) {
            if (VexStr_equals((*ctx).inits[k].varName, (*e).as.lit)) {
                if (vex_prim_is_unsigned((*ctx).inits[k].typeName)) {
                    (*ctx).found = true;
                    return false;
                }
                return true;
            }
        }
    }
    return true;
}

static bool VexCheck_exprRefsUnsignedInit(readonly VexExpr *e, readonly VexForInitVar *inits, bytes initCount)
{
    if (!e || !inits) {
        return false;
    }
    struct VexCheckUnsignedInitCtx ctx = { inits, initCount, false };
    vex_ast_walk_expr(e, VexCheck_onUnsignedInitExpr, nullptr, &ctx);
    return ctx.found;
}

bool VexCheck_evalConstIntWithInits(readonly VexExpr *e, readonly VexForInitVar *inits,
                                           bytes initCount, i64 *outVal)
{
    if (!e || !outVal) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_INT) {
        return VexCheck_evalConstInt(e, outVal);
    }
    if ((*e).kind == VEX_EXPR_IDENT && inits) {
        for (bytes k = 0u; k < initCount; k++) {
            if (VexStr_equals(inits[k].varName, (*e).as.lit)) {
                if (!inits[k].init) {
                    return false;
                }
                i64 v = 0;
                if (!VexCheck_evalConstIntWithInits(inits[k].init, inits, k, &v)) {
                    return false;
                }
                if (VexCheck_isUnsignedIntType(inits[k].typeName) && v < 0) {
                    return false;
                }
                *outVal = v;
                return true;
            }
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_UNARY) {
        i64 inner = 0;
        if (!VexCheck_evalConstIntWithInits((*e).as.unary.operand, inits, initCount, &inner)) {
            return false;
        }
        if ((*e).as.unary.op == VEX_TOK_MINUS) {
            if (inner == INT64_MIN) {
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
            if (VexCheck_exprRefsUnsignedInit((*e).as.unary.operand, inits, initCount)) {
                return false;
            }
            *outVal = ~inner;
            return true;
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_BINARY) {
        i64 lv = 0;
        i64 rv = 0;
        if (!VexCheck_evalConstIntWithInits((*e).as.binary.left, inits, initCount, &lv) ||
            !VexCheck_evalConstIntWithInits((*e).as.binary.right, inits, initCount, &rv)) {
            return false;
        }
        VexTokenKind op = (*e).as.binary.op;
        if (op == VEX_TOK_PLUS || op == VEX_TOK_MINUS || op == VEX_TOK_STAR) {
            if (lv < (i64) INT32_MIN || lv > (i64) INT32_MAX ||
                rv < (i64) INT32_MIN || rv > (i64) INT32_MAX) {
                return false;
            }
            u64 ul = (u64) lv;
            u64 ur = (u64) rv;
            u64 ures = 0u;
            if (op == VEX_TOK_PLUS) {
                ures = ul + ur;
            } else if (op == VEX_TOK_MINUS) {
                ures = ul - ur;
            } else {
                ures = ul * ur;
            }
            i64 res = (i64) ures;
            bool hasUnsigned = VexCheck_exprRefsUnsignedInit((*e).as.binary.left, inits, initCount) ||
                               VexCheck_exprRefsUnsignedInit((*e).as.binary.right, inits, initCount);
            if (hasUnsigned) {
                if (res < 0 || res > (i64) INT32_MAX) {
                    return false;
                }
            } else if (res < (i64) INT32_MIN || res > (i64) INT32_MAX) {
                return false;
            }
            *outVal = res;
            return true;
        }
        if (op == VEX_TOK_SLASH) {
            if (rv == 0 || (lv == INT64_MIN && rv == -1)) {
                return false;
            }
            *outVal = lv / rv;
            return true;
        }
        if (op == VEX_TOK_PERCENT) {
            if (rv == 0 || (lv == INT64_MIN && rv == -1)) {
                return false;
            }
            *outVal = lv % rv;
            return true;
        }
        if (op == VEX_TOK_AMP) {
            *outVal = lv & rv;
            return true;
        }
        if (op == VEX_TOK_PIPE) {
            *outVal = lv | rv;
            return true;
        }
        if (op == VEX_TOK_CARET) {
            *outVal = lv ^ rv;
            return true;
        }
        if (op == VEX_TOK_SHL) {
            if (rv < 0 || rv >= 31 || lv < 0) {
                return false;
            }
            *outVal = (i64) ((u64) lv << (u32) rv);
            return true;
        }
        if (op == VEX_TOK_SHR) {
            if (rv < 0 || rv >= 31 || lv < 0) {
                return false;
            }
            *outVal = lv >> rv;
            return true;
        }
    }
    return false;
}

bool VexCheck_evalConstBoolWithInits(readonly VexExpr *e, readonly VexForInitVar *inits,
                                            bytes initCount, bool *outVal)
{
    if (!e || !outVal) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_BOOL) {
        *outVal = (*e).as.boolVal;
        return true;
    }
    if ((*e).kind == VEX_EXPR_UNARY && (*e).as.unary.op == VEX_TOK_BANG) {
        bool inner = false;
        if (VexCheck_evalConstBoolWithInits((*e).as.unary.operand, inits, initCount, &inner)) {
            *outVal = !inner;
            return true;
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_BINARY) {
        VexTokenKind op = (*e).as.binary.op;
        if (op == VEX_TOK_EQ || op == VEX_TOK_NEQ ||
            op == VEX_TOK_LT || op == VEX_TOK_LTE ||
            op == VEX_TOK_GT || op == VEX_TOK_GTE) {
            i64 lv = 0;
            i64 rv = 0;
            if (VexCheck_evalConstIntWithInits((*e).as.binary.left, inits, initCount, &lv) &&
                VexCheck_evalConstIntWithInits((*e).as.binary.right, inits, initCount, &rv)) {
                bool hasUnsigned = VexCheck_exprRefsUnsignedInit((*e).as.binary.left, inits, initCount) ||
                                   VexCheck_exprRefsUnsignedInit((*e).as.binary.right, inits, initCount);
                if (hasUnsigned && (lv < 0 || rv < 0)) {
                    return false;
                }
                if (op == VEX_TOK_EQ) { *outVal = (lv == rv); return true; }
                if (op == VEX_TOK_NEQ) { *outVal = (lv != rv); return true; }
                if (op == VEX_TOK_LT) { *outVal = (lv < rv); return true; }
                if (op == VEX_TOK_LTE) { *outVal = (lv <= rv); return true; }
                if (op == VEX_TOK_GT) { *outVal = (lv > rv); return true; }
                *outVal = (lv >= rv);
                return true;
            }
            if (op == VEX_TOK_EQ || op == VEX_TOK_NEQ) {
                bool lb = false;
                bool rb = false;
                if (VexCheck_evalConstBoolWithInits((*e).as.binary.left, inits, initCount, &lb) &&
                    VexCheck_evalConstBoolWithInits((*e).as.binary.right, inits, initCount, &rb)) {
                    *outVal = (op == VEX_TOK_EQ) ? (lb == rb) : (lb != rb);
                    return true;
                }
            }
            return false;
        }
        if (op == VEX_TOK_AND) {
            bool lb = false;
            if (!VexCheck_evalConstBoolWithInits((*e).as.binary.left, inits, initCount, &lb)) {
                return false;
            }
            if (!lb) {
                *outVal = false;
                return true;
            }
            bool rb = false;
            if (VexCheck_evalConstBoolWithInits((*e).as.binary.right, inits, initCount, &rb)) {
                *outVal = rb;
                return true;
            }
            return false;
        }
        if (op == VEX_TOK_OR) {
            bool lb = false;
            if (!VexCheck_evalConstBoolWithInits((*e).as.binary.left, inits, initCount, &lb)) {
                return false;
            }
            if (lb) {
                *outVal = true;
                return true;
            }
            bool rb = false;
            if (VexCheck_evalConstBoolWithInits((*e).as.binary.right, inits, initCount, &rb)) {
                *outVal = rb;
                return true;
            }
            return false;
        }
    }
    return false;
}

static bool VexCheck_onSideEffectExpr(readonly VexExpr *e, any ud)
{
    bool *found = (bool *) ud;
    if ((*e).kind == VEX_EXPR_CALL ||
        ((*e).kind == VEX_EXPR_POSTFIX &&
         ((*e).as.postfix.op == VEX_TOK_PLUS_PLUS || (*e).as.postfix.op == VEX_TOK_MINUS_MINUS)) ||
        ((*e).kind == VEX_EXPR_UNARY &&
         ((*e).as.unary.op == VEX_TOK_PLUS_PLUS || (*e).as.unary.op == VEX_TOK_MINUS_MINUS)) ||
        ((*e).kind == VEX_EXPR_BINARY && vex_tok_is_assign((*e).as.binary.op)) ||
        ((*e).kind == VEX_EXPR_CAST && (*e).as.cast.isDiscard)) {
        *found = true;
        return false;
    }
    return true;
}

bool VexCheck_exprHasSideEffect(readonly VexExpr *e)
{
    bool found = false;
    vex_ast_walk_expr(e, VexCheck_onSideEffectExpr, nullptr, &found);
    return found;
}

static bool VexCheck_isIdentityAssign(VexStr name, VexTokenKind op, readonly VexExpr *rhs)
{
    if (!rhs || VexCheck_exprHasSideEffect(rhs)) {
        return false;
    }
    i64 c = 0;
    if (op == VEX_TOK_PLUS_ASSIGN || op == VEX_TOK_MINUS_ASSIGN ||
        op == VEX_TOK_PIPE_ASSIGN || op == VEX_TOK_CARET_ASSIGN ||
        op == VEX_TOK_SHL_ASSIGN || op == VEX_TOK_SHR_ASSIGN) {
        return VexCheck_evalConstInt(rhs, &c) && c == 0;
    }
    if (op == VEX_TOK_STAR_ASSIGN || op == VEX_TOK_SLASH_ASSIGN) {
        return VexCheck_evalConstInt(rhs, &c) && c == 1;
    }
    if (op != VEX_TOK_ASSIGN) {
        return false;
    }
    if ((*rhs).kind == VEX_EXPR_IDENT && VexStr_equals((*rhs).as.lit, name)) {
        return true;
    }
    if ((*rhs).kind == VEX_EXPR_BINARY) {
        VexTokenKind bop = (*rhs).as.binary.op;
        readonly VexExpr *bl = (*rhs).as.binary.left;
        readonly VexExpr *br = (*rhs).as.binary.right;
        if (bl && (*bl).kind == VEX_EXPR_IDENT && VexStr_equals((*bl).as.lit, name)) {
            if (bop == VEX_TOK_PLUS || bop == VEX_TOK_MINUS || bop == VEX_TOK_PIPE ||
                bop == VEX_TOK_CARET || bop == VEX_TOK_SHL || bop == VEX_TOK_SHR) {
                return VexCheck_evalConstInt(br, &c) && c == 0;
            }
            if (bop == VEX_TOK_STAR || bop == VEX_TOK_SLASH) {
                return VexCheck_evalConstInt(br, &c) && c == 1;
            }
        }
        if (br && (*br).kind == VEX_EXPR_IDENT && VexStr_equals((*br).as.lit, name)) {
            if (bop == VEX_TOK_PLUS || bop == VEX_TOK_PIPE || bop == VEX_TOK_CARET) {
                return VexCheck_evalConstInt(bl, &c) && c == 0;
            }
            if (bop == VEX_TOK_STAR) {
                return VexCheck_evalConstInt(bl, &c) && c == 1;
            }
        }
    }
    return false;
}

static bool VexCheck_stmtsMutatesVar(VexStmt *readonly *stmts, bytes count, VexStr name);

static bool VexCheck_exprMutatesVar(readonly VexExpr *e, VexStr name)
{
    if (!e) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_POSTFIX:
            if (((*e).as.postfix.op == VEX_TOK_PLUS_PLUS || (*e).as.postfix.op == VEX_TOK_MINUS_MINUS) &&
                (*e).as.postfix.operand && (*(*e).as.postfix.operand).kind == VEX_EXPR_IDENT &&
                VexStr_equals((*(*e).as.postfix.operand).as.lit, name)) {
                return true;
            }
            return VexCheck_exprMutatesVar((*e).as.postfix.operand, name);
        case VEX_EXPR_UNARY:
            if (((*e).as.unary.op == VEX_TOK_PLUS_PLUS || (*e).as.unary.op == VEX_TOK_MINUS_MINUS) &&
                (*e).as.unary.operand && (*(*e).as.unary.operand).kind == VEX_EXPR_IDENT &&
                VexStr_equals((*(*e).as.unary.operand).as.lit, name)) {
                return true;
            }
            return VexCheck_exprMutatesVar((*e).as.unary.operand, name);
        case VEX_EXPR_BINARY:
            if (VexCheck_isAssignOp((*e).as.binary.op) &&
                (*e).as.binary.left && (*(*e).as.binary.left).kind == VEX_EXPR_IDENT &&
                VexStr_equals((*(*e).as.binary.left).as.lit, name)) {
                return !VexCheck_isIdentityAssign(name, (*e).as.binary.op, (*e).as.binary.right) ||
                       VexCheck_exprMutatesVar((*e).as.binary.right, name);
            }
            return VexCheck_exprMutatesVar((*e).as.binary.left, name) ||
                   VexCheck_exprMutatesVar((*e).as.binary.right, name);
        case VEX_EXPR_CAST:
            return VexCheck_exprMutatesVar((*e).as.cast.operand, name);
        case VEX_EXPR_TERNARY:
            return VexCheck_exprMutatesVar((*e).as.ternary.cond, name) ||
                   VexCheck_exprMutatesVar((*e).as.ternary.thenExpr, name) ||
                   VexCheck_exprMutatesVar((*e).as.ternary.elseExpr, name);
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                if (VexCheck_exprMutatesVar((*e).as.viewLit.items[i], name)) {
                    return true;
                }
            }
            return false;
        case VEX_EXPR_CALL:
            if (VexCheck_exprMutatesVar((*e).as.call.callee, name)) {
                return true;
            }
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (VexCheck_exprMutatesVar((*e).as.call.args[i], name)) {
                    return true;
                }
            }
            return false;
        case VEX_EXPR_MEMBER:
            return VexCheck_exprMutatesVar((*e).as.member.object, name);
        case VEX_EXPR_INDEX:
            return VexCheck_exprMutatesVar((*e).as.index.object, name) ||
                   VexCheck_exprMutatesVar((*e).as.index.index, name);
        case VEX_EXPR_SLICE:
            return VexCheck_exprMutatesVar((*e).as.slice.object, name) ||
                   VexCheck_exprMutatesVar((*e).as.slice.start, name) ||
                   VexCheck_exprMutatesVar((*e).as.slice.end, name) ||
                   VexCheck_exprMutatesVar((*e).as.slice.step, name);
        case VEX_EXPR_LAMBDA:
            for (bytes pi = 0u; pi < (*e).as.lambda.paramCount; pi++) {
                if (VexStr_equals((*e).as.lambda.params[pi].name, name)) {
                    return false;
                }
            }
            return VexCheck_stmtsMutatesVar((*e).as.lambda.body, (*e).as.lambda.bodyCount, name);
        default:
            return false;
    }
}

static bool VexCheck_stmtsMutatesVar(VexStmt *readonly *stmts, bytes count, VexStr name)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_ASSIGN:
                if ((*s).as.assign.target && (*(*s).as.assign.target).kind == VEX_EXPR_IDENT &&
                    VexStr_equals((*(*s).as.assign.target).as.lit, name)) {
                    if (!VexCheck_isIdentityAssign(name, (*s).as.assign.op, (*s).as.assign.value)) {
                        return true;
                    }
                } else if (VexCheck_exprMutatesVar((*s).as.assign.target, name)) {
                    return true;
                }
                if (VexCheck_exprMutatesVar((*s).as.assign.value, name)) {
                    return true;
                }
                break;
            case VEX_STMT_VAR_DECL:
                if (VexCheck_exprMutatesVar((*s).as.varDecl.init, name)) {
                    return true;
                }
                if (VexStr_equals((*s).as.varDecl.varName, name)) {
                    return false;
                }
                break;
            case VEX_STMT_RETURN:
                if (VexCheck_exprMutatesVar((*s).as.ret.value, name)) {
                    return true;
                }
                break;
            case VEX_STMT_DECONSTRUCT:
                if (VexCheck_exprMutatesVar((*s).as.decon.target, name)) {
                    return true;
                }
                if ((*s).as.decon.replacement && VexCheck_exprMutatesVar((*s).as.decon.replacement, name)) {
                    return true;
                }
                break;
            case VEX_STMT_EXPR:
                if (VexCheck_exprMutatesVar((*s).as.exprStmt.expr, name)) {
                    return true;
                }
                break;
            case VEX_STMT_IF:
                if (VexCheck_exprMutatesVar((*s).as.ifStmt.cond, name) ||
                    VexCheck_stmtsMutatesVar((*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, name) ||
                    VexCheck_stmtsMutatesVar((*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, name)) {
                    return true;
                }
                break;
            case VEX_STMT_WHILE:
                if (VexCheck_exprMutatesVar((*s).as.whileStmt.cond, name) ||
                    VexCheck_stmtsMutatesVar((*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, name)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_C: {
                bool shadowed = false;
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    if (VexCheck_exprMutatesVar((*s).as.forC.inits[k].init, name)) {
                        return true;
                    }
                    if (VexStr_equals((*s).as.forC.inits[k].varName, name)) {
                        shadowed = true;
                        break;
                    }
                }
                if (!shadowed &&
                    (VexCheck_exprMutatesVar((*s).as.forC.cond, name) ||
                     VexCheck_exprMutatesVar((*s).as.forC.step, name) ||
                     VexCheck_stmtsMutatesVar((*s).as.forC.body, (*s).as.forC.bodyCount, name))) {
                    return true;
                }
                break;
            }
            case VEX_STMT_FOR_IN:
                if (VexCheck_exprMutatesVar((*s).as.forIn.iterable, name)) {
                    return true;
                }
                if (!VexStr_equals((*s).as.forIn.varName, name) &&
                    VexCheck_stmtsMutatesVar((*s).as.forIn.body, (*s).as.forIn.bodyCount, name)) {
                    return true;
                }
                break;
            case VEX_STMT_SWITCH:
                if (VexCheck_exprMutatesVar((*s).as.switchStmt.expr, name)) {
                    return true;
                }
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    if (VexCheck_stmtsMutatesVar((*s).as.switchStmt.cases[c].body,
                                                 (*s).as.switchStmt.cases[c].bodyCount, name)) {
                        return true;
                    }
                }
                break;
            case VEX_STMT_BLOCK:
                if (VexCheck_stmtsMutatesVar((*s).as.block.stmts, (*s).as.block.count, name)) {
                    return true;
                }
                break;
            default:
                break;
        }
    }
    return false;
}

bool VexCheck_condDependsOnlyOnFinal(VexScope *sc, readonly VexExpr *e,
                                           readonly VexExpr *loopCond, readonly VexExpr *loopStep,
                                           VexStmt *readonly *loopBody, bytes loopBodyCount)
{
    if (!e) {
        return true;
    }
    switch ((*e).kind) {
        case VEX_EXPR_INT:
        case VEX_EXPR_FLOAT:
        case VEX_EXPR_STRING:
        case VEX_EXPR_CHAR:
        case VEX_EXPR_BOOL:
        case VEX_EXPR_NULL:
            return true;
        case VEX_EXPR_IDENT: {
            VexLocalVar *v = VexScope_find(sc, (*e).as.lit);
            if (!v) {
                return false;
            }
            if ((*v).isAtomic) {
                return false;
            }
            if ((*v).isFinal) {
                return true;
            }
            return !VexCheck_exprMutatesVar(loopCond, (*e).as.lit) &&
                   !VexCheck_exprMutatesVar(loopStep, (*e).as.lit) &&
                   !VexCheck_stmtsMutatesVar(loopBody, loopBodyCount, (*e).as.lit);
        }
        case VEX_EXPR_UNARY:
            if ((*e).as.unary.op == VEX_TOK_PLUS_PLUS || (*e).as.unary.op == VEX_TOK_MINUS_MINUS) {
                return false;
            }
            return VexCheck_condDependsOnlyOnFinal(sc, (*e).as.unary.operand, loopCond, loopStep, loopBody, loopBodyCount);
        case VEX_EXPR_BINARY:
            if (VexCheck_isAssignOp((*e).as.binary.op)) {
                return false;
            }
            return VexCheck_condDependsOnlyOnFinal(sc, (*e).as.binary.left, loopCond, loopStep, loopBody, loopBodyCount) &&
                   VexCheck_condDependsOnlyOnFinal(sc, (*e).as.binary.right, loopCond, loopStep, loopBody, loopBodyCount);
        case VEX_EXPR_CAST:
            return VexCheck_condDependsOnlyOnFinal(sc, (*e).as.cast.operand, loopCond, loopStep, loopBody, loopBodyCount);
        case VEX_EXPR_TERNARY:
            return VexCheck_condDependsOnlyOnFinal(sc, (*e).as.ternary.cond, loopCond, loopStep, loopBody, loopBodyCount) &&
                   VexCheck_condDependsOnlyOnFinal(sc, (*e).as.ternary.thenExpr, loopCond, loopStep, loopBody, loopBodyCount) &&
                   VexCheck_condDependsOnlyOnFinal(sc, (*e).as.ternary.elseExpr, loopCond, loopStep, loopBody, loopBodyCount);
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                if (!VexCheck_condDependsOnlyOnFinal(sc, (*e).as.viewLit.items[i], loopCond, loopStep, loopBody, loopBodyCount)) {
                    return false;
                }
            }
            return true;
        default:
            return false;
    }
}

bool VexCheck_loopHasReachableExit(VexScope *sc, VexStmt *readonly *stmts, bytes count,
                                          readonly VexExpr *loopCond, readonly VexExpr *loopStep,
                                          VexStmt *readonly *loopBody, bytes loopBodyCount,
                                          bool allowBreak)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_BREAK:
                if (allowBreak) {
                    return true;
                }
                break;
            case VEX_STMT_RETURN:
                return true;
            case VEX_STMT_EXPR:
                if (VexCheck_isSystemCrashCall((*s).as.exprStmt.expr)) {
                    return true;
                }
                break;
            case VEX_STMT_IF: {
                bool staticCond = VexCheck_condDependsOnlyOnFinal(
                    sc, (*s).as.ifStmt.cond, loopCond, loopStep, loopBody, loopBodyCount);
                bool constVal = false;
                bool hasConst = VexCheck_evalConstBoolWithInits((*s).as.ifStmt.cond, nullptr, 0u, &constVal);
                bool isConstTrue = hasConst && constVal;
                bool isConstFalse = hasConst && !constVal;
                if ((!staticCond || isConstTrue) &&
                    VexCheck_loopHasReachableExit(sc, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount,
                                                  loopCond, loopStep, loopBody, loopBodyCount, allowBreak)) {
                    return true;
                }
                if ((!staticCond || isConstFalse) &&
                    VexCheck_loopHasReachableExit(sc, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount,
                                                  loopCond, loopStep, loopBody, loopBodyCount, allowBreak)) {
                    return true;
                }
                break;
            }
            case VEX_STMT_SWITCH: {
                bool staticSw = VexCheck_condDependsOnlyOnFinal(
                    sc, (*s).as.switchStmt.expr, loopCond, loopStep, loopBody, loopBodyCount);
                if (!staticSw) {
                    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                        if (VexCheck_loopHasReachableExit(sc, (*s).as.switchStmt.cases[c].body,
                                                          (*s).as.switchStmt.cases[c].bodyCount,
                                                          loopCond, loopStep, loopBody, loopBodyCount, false)) {
                            return true;
                        }
                    }
                } else if ((*s).as.switchStmt.caseCount > 0u && VexCheck_switchCoversAll(sc, s)) {
                    bool allExit = true;
                    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                        if (!VexCheck_loopHasReachableExit(sc, (*s).as.switchStmt.cases[c].body,
                                                           (*s).as.switchStmt.cases[c].bodyCount,
                                                           loopCond, loopStep, loopBody, loopBodyCount, false)) {
                            allExit = false;
                            break;
                        }
                    }
                    if (allExit) {
                        return true;
                    }
                }
                break;
            }
            default:
                break;
        }
    }
    return false;
}

fn VexCheck_checkLoopBody(VexScope *sc, VexStmt *readonly *body, bytes bodyCount)
{
    bytes snapN = (*sc).count;
    VexLiveState *before = nullptr;
    if (snapN > 0u) {
        before = (VexLiveState*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(VexLiveState));
        for (bytes k = 0u; k < snapN; k++) {
            before[k] = (*sc).vars[k].state;
        }
    }
    (*sc).loopDepth = (*sc).loopDepth + 1u;
    VexCheck_stmts(sc, body, bodyCount);
    bool anyNewlyFreed = false;
    for (bytes k = 0u; k < snapN; k++) {
        if (before[k] == VEX_LIVE_ALIVE && (*sc).vars[k].state == VEX_LIVE_DECONSTRUCTED) {
            anyNewlyFreed = true;
        }
    }
    if (anyNewlyFreed && !(*sc).hadError) {
        VexCheck_stmts(sc, body, bodyCount);
    }
    (*sc).loopDepth = (*sc).loopDepth - 1u;
}

