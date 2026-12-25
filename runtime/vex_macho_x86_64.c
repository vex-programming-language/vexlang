#include "vex_macho_x86_64.h"
#include "vex_vm.h"
#include "vex_x86_64_enc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define VEX_X64_MH_MAGIC_64        0xFEEDFACFu
#define VEX_X64_CPU_TYPE_X86_64    0x01000007u
#define VEX_X64_CPU_SUBTYPE_ALL    0x00000003u
#define VEX_X64_MH_EXECUTE         2u
#define VEX_X64_MH_NOUNDEFS        0x00000001u
#define VEX_X64_MH_PIE             0x00200000u

#define VEX_X64_LC_SEGMENT_64      0x19u
#define VEX_X64_LC_LOAD_DYLIB      0x0Cu
#define VEX_X64_LC_LOAD_DYLINKER   0x0Eu
#define VEX_X64_LC_MAIN            0x80000028u

#define VEX_X64_VM_PROT_READ       1u
#define VEX_X64_VM_PROT_EXEC       4u
#define VEX_X64_PAGE_SIZE          4096u
#define VEX_X64_TEXT_OFFSET        4096u
#define VEX_X64_IMAGE_BASE         0x100000000ULL

/**
 * Pending rel32 patch entry inside the emitted x86-64 __text buffer.
 *
 * u32 patchOff  - byte offset of the rel32 displacement field
 * u32 targetId  - label id (within method) or method index (for calls)
 * bool isCall   - true for CALL_LOCAL fixup, false for intra-method label
 */
typedef struct VexX64Fixup {
    u32 patchOff;
    u32 targetId;
    bool isCall;
} VexX64Fixup;

/**
 * Maps a bytecode label id to a byte offset inside __text.
 *
 * u16 labelId - .vexc label id
 * u32 off     - byte offset inside __text
 */
typedef struct VexX64Label {
    u16 labelId;
    u32 off;
} VexX64Label;

static i32 vex_x64_reg_disp(u16 reg)
{
    return -((i32) (reg + 1u) * 8);
}

static u32 vex_x64_align_up(u32 v, u32 align)
{
    u32 rem = v % align;
    if (rem == 0u) {
        return v;
    }
    return v + (align - rem);
}

static const char *vex_x64_name_str(const VexVmUnit *u, u16 idx)
{
    if (!u || !(*u).names || idx >= (*u).nameCount) {
        return nullptr;
    }
    return (*u).names[idx].text;
}

static u32 vex_x64_find_method_by_name(const VexVmUnit *u, const char *name)
{
    for (u32 i = 0u; i < (*u).methodCount; i++) {
        const char *mn = vex_x64_name_str(u, (*u).methods[i].nameIdx);
        if (mn && strcmp(mn, name) == 0) {
            return i;
        }
    }
    return 0xFFFFFFFFu;
}

static u32 vex_x64_find_method_by_name_idx(const VexVmUnit *u, u16 nameIdx)
{
    const char *want = vex_x64_name_str(u, nameIdx);
    for (u32 i = 0u; i < (*u).methodCount; i++) {
        if ((*u).methods[i].nameIdx == nameIdx) {
            return i;
        }
        const char *have = vex_x64_name_str(u, (*u).methods[i].nameIdx);
        if (want && have && strcmp(want, have) == 0) {
            return i;
        }
    }
    return 0xFFFFFFFFu;
}

static bool vex_x64_emit_method(VexX64Buf *code, const VexVmUnit *u, u32 mIdx,
                                bool isEntryMain,
                                VexX64Fixup *callFixups, u32 *callFixupCount, u32 callFixupCap,
                                u32 *outMethodOff)
{
    static const u8 sysvArgs[6] = {
        VEX_X64_RDI, VEX_X64_RSI, VEX_X64_RDX,
        VEX_X64_RCX, VEX_X64_R8,  VEX_X64_R9
    };
    const VexVmMethod *m = &(*u).methods[mIdx];
    u32 regCount = (*m).regCount > 0u ? (*m).regCount : 1u;
    u32 frameBytes = vex_x64_align_up(regCount * 8u + 16u, 16u);
    *outMethodOff = (*code).len;

    vex_x64_push_reg(code, VEX_X64_RBP);
    vex_x64_mov_rr(code, VEX_X64_RBP, VEX_X64_RSP);
    vex_x64_sub_rsp_imm32(code, frameBytes);

    u32 paramLimit = (*m).paramCount < 6u ? (*m).paramCount : 6u;
    for (u32 p = 0u; p < paramLimit; p++) {
        vex_x64_store_rbp(code, vex_x64_reg_disp((u16) p), sysvArgs[p]);
    }

    u32 lblCap = (*m).instrCount + 4u;
    VexX64Label *labels = (VexX64Label *) calloc((size_t) lblCap, sizeof(VexX64Label));
    u32 lblCount = 0u;
    u32 fixCap = (*m).instrCount + 4u;
    VexX64Fixup *fixes = (VexX64Fixup *) calloc((size_t) fixCap, sizeof(VexX64Fixup));
    u32 fixCount = 0u;
    if (!labels || !fixes) {
        free(labels);
        free(fixes);
        return false;
    }

    u16 pendingArgs[6];
    bool hasPendingArg[6];
    memset(pendingArgs, 0, sizeof(pendingArgs));
    memset(hasPendingArg, 0, sizeof(hasPendingArg));

    bool ok = true;
    for (u32 k = 0u; k < (*m).instrCount && ok; k++) {
        const VexVmInstr *ins = &(*m).instrs[k];
        switch ((*ins).op) {
            case VEX_OP_NOP_VAL:
            case VEX_OP_CAST_VAL:
            case VEX_OP_BITCAST_VAL:
                if ((*ins).op != VEX_OP_NOP_VAL) {
                    vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                    vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                }
                break;

            case VEX_OP_CONST_I64_VAL:
                vex_x64_mov_imm64(code, VEX_X64_RAX, (u64) (*ins).imm);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;

            case VEX_OP_CONST_BOOL_VAL:
                vex_x64_mov_imm64(code, VEX_X64_RAX, (*ins).a ? 1ULL : 0ULL);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;

            case VEX_OP_CONST_NULL_VAL:
            case VEX_OP_CONST_STR_VAL:
                vex_x64_mov_imm64(code, VEX_X64_RAX, 0ULL);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;

            case VEX_OP_CALL_EXTERN_VAL: {
                const char *extName = vex_x64_name_str(u, (*ins).a);
                if (extName && strncmp(extName, "vex_trace_", 10) == 0) {
                    break;
                }
                fprintf(stderr, "error: [X86_64-MACHO]: unsupported extern call '%s'\n",
                        extName ? extName : "<unknown>");
                ok = false;
                break;
            }

            case VEX_OP_MOV_VAL:
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;

            case VEX_OP_ADD_VAL:
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                vex_x64_load_rbp(code, VEX_X64_RCX, vex_x64_reg_disp((*ins).b));
                vex_x64_add_rr(code, VEX_X64_RAX, VEX_X64_RCX);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;

            case VEX_OP_SUB_VAL:
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                vex_x64_load_rbp(code, VEX_X64_RCX, vex_x64_reg_disp((*ins).b));
                vex_x64_sub_rr(code, VEX_X64_RAX, VEX_X64_RCX);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;

            case VEX_OP_MUL_VAL:
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                vex_x64_load_rbp(code, VEX_X64_RCX, vex_x64_reg_disp((*ins).b));
                vex_x64_imul_rr(code, VEX_X64_RAX, VEX_X64_RCX);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;

            case VEX_OP_DIV_VAL:
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                vex_x64_load_rbp(code, VEX_X64_RCX, vex_x64_reg_disp((*ins).b));
                vex_x64_cqo(code);
                vex_x64_idiv_r(code, VEX_X64_RCX);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;

            case VEX_OP_MOD_VAL:
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                vex_x64_load_rbp(code, VEX_X64_RCX, vex_x64_reg_disp((*ins).b));
                vex_x64_cqo(code);
                vex_x64_idiv_r(code, VEX_X64_RCX);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RDX);
                break;

            case VEX_OP_BAND_VAL:
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                vex_x64_load_rbp(code, VEX_X64_RCX, vex_x64_reg_disp((*ins).b));
                vex_x64_and_rr(code, VEX_X64_RAX, VEX_X64_RCX);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;

            case VEX_OP_BOR_VAL:
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                vex_x64_load_rbp(code, VEX_X64_RCX, vex_x64_reg_disp((*ins).b));
                vex_x64_or_rr(code, VEX_X64_RAX, VEX_X64_RCX);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;

            case VEX_OP_BXOR_VAL:
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                vex_x64_load_rbp(code, VEX_X64_RCX, vex_x64_reg_disp((*ins).b));
                vex_x64_xor_rr(code, VEX_X64_RAX, VEX_X64_RCX);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;

            case VEX_OP_SHL_VAL:
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                vex_x64_load_rbp(code, VEX_X64_RCX, vex_x64_reg_disp((*ins).b));
                vex_x64_shl_cl(code, VEX_X64_RAX);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;

            case VEX_OP_SHR_VAL:
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                vex_x64_load_rbp(code, VEX_X64_RCX, vex_x64_reg_disp((*ins).b));
                vex_x64_sar_cl(code, VEX_X64_RAX);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;

            case VEX_OP_NEG_VAL:
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                vex_x64_neg_r(code, VEX_X64_RAX);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;

            case VEX_OP_BNOT_VAL:
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                vex_x64_not_r(code, VEX_X64_RAX);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;

            case VEX_OP_NOT_VAL:
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                vex_x64_test_rr(code, VEX_X64_RAX, VEX_X64_RAX);
                vex_x64_setcc_al(code, 0x04u);
                vex_x64_movzx_rax_al(code);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;

            case VEX_OP_CMP_EQ_VAL:
            case VEX_OP_CMP_NEQ_VAL:
            case VEX_OP_CMP_LT_VAL:
            case VEX_OP_CMP_LTE_VAL:
            case VEX_OP_CMP_GT_VAL:
            case VEX_OP_CMP_GTE_VAL: {
                u8 cc = 0x04u;
                if ((*ins).op == VEX_OP_CMP_NEQ_VAL) { cc = 0x05u; }
                else if ((*ins).op == VEX_OP_CMP_LT_VAL) { cc = 0x0Cu; }
                else if ((*ins).op == VEX_OP_CMP_LTE_VAL) { cc = 0x0Eu; }
                else if ((*ins).op == VEX_OP_CMP_GT_VAL) { cc = 0x0Fu; }
                else if ((*ins).op == VEX_OP_CMP_GTE_VAL) { cc = 0x0Du; }
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                vex_x64_load_rbp(code, VEX_X64_RCX, vex_x64_reg_disp((*ins).b));
                vex_x64_cmp_rr(code, VEX_X64_RAX, VEX_X64_RCX);
                vex_x64_setcc_al(code, cc);
                vex_x64_movzx_rax_al(code);
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;
            }

            case VEX_OP_LABEL_VAL:
                labels[lblCount].labelId = (*ins).dst;
                labels[lblCount].off = (*code).len;
                lblCount = lblCount + 1u;
                break;

            case VEX_OP_JMP_VAL:
                fixes[fixCount].patchOff = vex_x64_jmp_rel32(code);
                fixes[fixCount].targetId = (*ins).dst;
                fixes[fixCount].isCall = false;
                fixCount = fixCount + 1u;
                break;

            case VEX_OP_BR_IF_FALSE_VAL:
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                vex_x64_test_rr(code, VEX_X64_RAX, VEX_X64_RAX);
                fixes[fixCount].patchOff = vex_x64_je_rel32(code);
                fixes[fixCount].targetId = (*ins).dst;
                fixes[fixCount].isCall = false;
                fixCount = fixCount + 1u;
                break;

            case VEX_OP_ARG_VAL:
                if ((*ins).dst < 6u) {
                    pendingArgs[(*ins).dst] = (*ins).a;
                    hasPendingArg[(*ins).dst] = true;
                }
                break;

            case VEX_OP_CALL_LOCAL_VAL: {
                u32 targetIdx = vex_x64_find_method_by_name_idx(u, (*ins).a);
                if (targetIdx == 0xFFFFFFFFu || *callFixupCount >= callFixupCap) {
                    fprintf(stderr, "error: [X86_64-MACHO]: unresolved CALL_LOCAL target\n");
                    ok = false;
                    break;
                }
                u32 argc = (*ins).c < 6u ? (*ins).c : 6u;
                for (u32 a = 0u; a < argc; a++) {
                    if (hasPendingArg[a]) {
                        vex_x64_load_rbp(code, sysvArgs[a], vex_x64_reg_disp(pendingArgs[a]));
                    }
                    hasPendingArg[a] = false;
                }
                u32 patchOff = vex_x64_call_rel32(code);
                callFixups[*callFixupCount].patchOff = patchOff;
                callFixups[*callFixupCount].targetId = targetIdx;
                callFixups[*callFixupCount].isCall = true;
                *callFixupCount = *callFixupCount + 1u;
                vex_x64_store_rbp(code, vex_x64_reg_disp((*ins).dst), VEX_X64_RAX);
                break;
            }

            case VEX_OP_RET_VAL:
                vex_x64_load_rbp(code, VEX_X64_RAX, vex_x64_reg_disp((*ins).a));
                if (isEntryMain) {
                    vex_x64_mov_rr(code, VEX_X64_RDI, VEX_X64_RAX);
                    vex_x64_mov_imm32(code, VEX_X64_RAX, 0x02000001u);
                    vex_x64_syscall(code);
                } else {
                    vex_x64_leave(code);
                    vex_x64_ret(code);
                }
                break;

            case VEX_OP_RET_VOID_VAL:
                if (isEntryMain) {
                    vex_x64_mov_imm32(code, VEX_X64_RDI, 0u);
                    vex_x64_mov_imm32(code, VEX_X64_RAX, 0x02000001u);
                    vex_x64_syscall(code);
                } else {
                    vex_x64_leave(code);
                    vex_x64_ret(code);
                }
                break;

            default:
                fprintf(stderr, "error: [X86_64-MACHO]: unsupported opcode 0x%02x in x86-64 Mach-O bootstrap\n",
                        (unsigned int) (*ins).op);
                ok = false;
                break;
        }
    }

    if (ok) {
        if (isEntryMain) {
            vex_x64_mov_imm32(code, VEX_X64_RDI, 0u);
            vex_x64_mov_imm32(code, VEX_X64_RAX, 0x02000001u);
            vex_x64_syscall(code);
        } else {
            vex_x64_leave(code);
            vex_x64_ret(code);
        }
    }

    for (u32 f = 0u; f < fixCount && ok; f++) {
        bool found = false;
        for (u32 li = 0u; li < lblCount; li++) {
            if (labels[li].labelId == fixes[f].targetId) {
                i32 rel = (i32) labels[li].off - (i32) (fixes[f].patchOff + 4u);
                vex_x64_patch_u32(code, fixes[f].patchOff, (u32) rel);
                found = true;
                break;
            }
        }
        if (!found) {
            fprintf(stderr, "error: [X86_64-MACHO]: unresolved label %u\n", (unsigned int) fixes[f].targetId);
            ok = false;
        }
    }

    free(labels);
    free(fixes);
    return ok && !(*code).oom;
}

static void vex_x64_put_str(VexX64Buf *b, const char *s, u32 fixedLen)
{
    u32 slen = s ? (u32) strlen(s) : 0u;
    for (u32 i = 0u; i < fixedLen; i++) {
        vex_x64_emit_u8(b, i < slen ? (u8) s[i] : 0u);
    }
}

bool vex_macho_x86_64_emit_vexc_file(const char *vexcPath, const char *outPath)
{
    if (!vexcPath || !outPath) {
        return false;
    }
    VexArena *arena = vex_arena_create((bytes) 4u * 1024u * 1024u, 4096u);
    if (!arena) {
        return false;
    }
    VexVmUnit unit;
    memset(&unit, 0, sizeof(unit));
    if (!vex_vm_load_file(arena, vexcPath, &unit)) {
        vex_arena_destroy(arena);
        return false;
    }
    u32 mainIdx = vex_x64_find_method_by_name(&unit, "main");
    if (mainIdx == 0xFFFFFFFFu) {
        fprintf(stderr, "error: [X86_64-MACHO]: entry method 'main' not found\n");
        vex_arena_destroy(arena);
        return false;
    }

    VexX64Buf code;
    vex_x64_buf_init(&code, 4096u);
    u32 *methodOffs = (u32 *) calloc((size_t) unit.methodCount, sizeof(u32));
    u32 callFixCap = 256u;
    VexX64Fixup *callFixups = (VexX64Fixup *) calloc((size_t) callFixCap, sizeof(VexX64Fixup));
    u32 callFixCount = 0u;
    if (!methodOffs || !callFixups) {
        free(methodOffs);
        free(callFixups);
        vex_x64_buf_free(&code);
        vex_arena_destroy(arena);
        return false;
    }

    bool ok = true;
    for (u32 i = 0u; i < unit.methodCount && ok; i++) {
        const char *mn = vex_x64_name_str(&unit, unit.methods[i].nameIdx);
        if (mn && strncmp(mn, "__vex_test_", 11) == 0) {
            continue;
        }
        ok = vex_x64_emit_method(&code, &unit, i, i == mainIdx,
                                 callFixups, &callFixCount, callFixCap,
                                 &methodOffs[i]);
    }

    for (u32 f = 0u; f < callFixCount && ok; f++) {
        u32 tOff = methodOffs[callFixups[f].targetId];
        i32 rel = (i32) tOff - (i32) (callFixups[f].patchOff + 4u);
        vex_x64_patch_u32(&code, callFixups[f].patchOff, (u32) rel);
    }

    u32 entryOff = methodOffs[mainIdx];
    free(methodOffs);
    free(callFixups);
    if (!ok) {
        vex_x64_buf_free(&code);
        vex_arena_destroy(arena);
        return false;
    }

    const char *dylinker = "/usr/lib/dyld";
    const char *libSys = "/usr/lib/libSystem.B.dylib";
    u32 cmdDylinkSize = vex_x64_align_up(12u + (u32) strlen(dylinker) + 1u, 8u);
    u32 cmdDylibSize = vex_x64_align_up(24u + (u32) strlen(libSys) + 1u, 8u);
    u32 cmdPageZeroSize = 72u;
    u32 cmdTextSize = 72u + 80u;
    u32 cmdMainSize = 24u;
    u32 ncmds = 5u;
    u32 sizeofcmds = cmdPageZeroSize + cmdTextSize + cmdDylinkSize + cmdDylibSize + cmdMainSize;

    u32 codeSize = code.len;
    u32 textEnd = VEX_X64_TEXT_OFFSET + codeSize;
    u32 fileSize = vex_x64_align_up(textEnd, VEX_X64_PAGE_SIZE);

    VexX64Buf img;
    vex_x64_buf_init(&img, fileSize);

    vex_x64_emit_u32(&img, VEX_X64_MH_MAGIC_64);
    vex_x64_emit_u32(&img, VEX_X64_CPU_TYPE_X86_64);
    vex_x64_emit_u32(&img, VEX_X64_CPU_SUBTYPE_ALL);
    vex_x64_emit_u32(&img, VEX_X64_MH_EXECUTE);
    vex_x64_emit_u32(&img, ncmds);
    vex_x64_emit_u32(&img, sizeofcmds);
    vex_x64_emit_u32(&img, VEX_X64_MH_NOUNDEFS | VEX_X64_MH_PIE);
    vex_x64_emit_u32(&img, 0u);

    vex_x64_emit_u32(&img, VEX_X64_LC_SEGMENT_64);
    vex_x64_emit_u32(&img, cmdPageZeroSize);
    vex_x64_put_str(&img, "__PAGEZERO", 16u);
    vex_x64_emit_u64(&img, 0ULL);
    vex_x64_emit_u64(&img, VEX_X64_IMAGE_BASE);
    vex_x64_emit_u64(&img, 0ULL);
    vex_x64_emit_u64(&img, 0ULL);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);

    vex_x64_emit_u32(&img, VEX_X64_LC_SEGMENT_64);
    vex_x64_emit_u32(&img, cmdTextSize);
    vex_x64_put_str(&img, "__TEXT", 16u);
    vex_x64_emit_u64(&img, VEX_X64_IMAGE_BASE);
    vex_x64_emit_u64(&img, (u64) fileSize);
    vex_x64_emit_u64(&img, 0ULL);
    vex_x64_emit_u64(&img, (u64) fileSize);
    vex_x64_emit_u32(&img, VEX_X64_VM_PROT_READ | VEX_X64_VM_PROT_EXEC);
    vex_x64_emit_u32(&img, VEX_X64_VM_PROT_READ | VEX_X64_VM_PROT_EXEC);
    vex_x64_emit_u32(&img, 1u);
    vex_x64_emit_u32(&img, 0u);

    vex_x64_put_str(&img, "__text", 16u);
    vex_x64_put_str(&img, "__TEXT", 16u);
    vex_x64_emit_u64(&img, VEX_X64_IMAGE_BASE + (u64) VEX_X64_TEXT_OFFSET);
    vex_x64_emit_u64(&img, (u64) codeSize);
    vex_x64_emit_u32(&img, VEX_X64_TEXT_OFFSET);
    vex_x64_emit_u32(&img, 4u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0x80000400u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);

    vex_x64_emit_u32(&img, VEX_X64_LC_LOAD_DYLINKER);
    vex_x64_emit_u32(&img, cmdDylinkSize);
    vex_x64_emit_u32(&img, 12u);
    vex_x64_put_str(&img, dylinker, cmdDylinkSize - 12u);

    vex_x64_emit_u32(&img, VEX_X64_LC_LOAD_DYLIB);
    vex_x64_emit_u32(&img, cmdDylibSize);
    vex_x64_emit_u32(&img, 24u);
    vex_x64_emit_u32(&img, 2u);
    vex_x64_emit_u32(&img, 0x051E0000u);
    vex_x64_emit_u32(&img, 0x00010000u);
    vex_x64_put_str(&img, libSys, cmdDylibSize - 24u);

    vex_x64_emit_u32(&img, VEX_X64_LC_MAIN);
    vex_x64_emit_u32(&img, cmdMainSize);
    vex_x64_emit_u64(&img, (u64) (VEX_X64_TEXT_OFFSET + entryOff));
    vex_x64_emit_u64(&img, 0ULL);

    while (img.len < VEX_X64_TEXT_OFFSET) {
        vex_x64_emit_u8(&img, 0u);
    }
    for (u32 i = 0u; i < code.len; i++) {
        vex_x64_emit_u8(&img, code.data[i]);
    }
    while (img.len < fileSize) {
        vex_x64_emit_u8(&img, 0u);
    }

    FILE *fp = fopen(outPath, "wb");
    if (!fp) {
        fprintf(stderr, "error: [X86_64-MACHO]: cannot open '%s' for writing\n", outPath);
        vex_x64_buf_free(&img);
        vex_x64_buf_free(&code);
        vex_arena_destroy(arena);
        return false;
    }
    size_t wrote = fwrite(img.data, 1u, (size_t) img.len, fp);
    fclose(fp);
    chmod(outPath, 0755);

    bool wroteOk = (wrote == (size_t) img.len) && !img.oom;
    vex_x64_buf_free(&img);
    vex_x64_buf_free(&code);
    vex_arena_destroy(arena);
    return wroteOk;
}
