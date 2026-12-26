#include "vex_macho_x86_64.h"
#include "vex_vm.h"
#include "vex_x86_64_codegen.h"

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
#define VEX_X64_VM_PROT_WRITE      2u
#define VEX_X64_VM_PROT_EXEC       4u
#define VEX_X64_PAGE_SIZE          4096u
#define VEX_X64_TEXT_OFFSET        4096u
#define VEX_X64_IMAGE_BASE         0x100000000ULL

static u32 vex_macho_x64_align_up(u32 v, u32 align)
{
    u32 rem = v % align;
    if (rem == 0u) {
        return v;
    }
    return v + (align - rem);
}

static void vex_macho_x64_put_str(VexX64Buf *b, const char *s, u32 fieldLen)
{
    u32 slen = (u32) strlen(s);
    for (u32 i = 0u; i < fieldLen; i++) {
        vex_x64_emit_u8(b, i < slen ? (u8) s[i] : 0u);
    }
}

bool vex_macho_x86_64_emit_vexc_file_ex(const char *vexcPath, const char *outPath,
                                        const char *const *extraVexcPaths, uint32_t extraCount,
                                        const char *const *searchDirs, uint32_t searchDirCount)
{
    if (!vexcPath || !outPath) {
        return false;
    }
    VexArena *arena = vex_arena_create((bytes) 64u * 1024u * 1024u, 8192u);
    if (!arena) {
        return false;
    }
    VexVmUnit *units[VEX_X64_MAX_UNITS];
    u32 unitCount = 0u;
    if (!vex_x64_load_units(arena, vexcPath,
                            extraVexcPaths, (u32) extraCount,
                            searchDirs, (u32) searchDirCount,
                            units, VEX_X64_MAX_UNITS, &unitCount)) {
        fprintf(stderr, "error: [X86_64-MACHO]: cannot load '%s'\n", vexcPath);
        vex_arena_destroy(arena);
        return false;
    }

    VexX64CodegenOut cg;
    if (!vex_x64_codegen_units((const VexVmUnit *const *) units, unitCount,
                               VEX_X64_OS_MACOS, &cg)) {
        vex_arena_destroy(arena);
        return false;
    }

    u32 codeSize = cg.code.len;
    u32 roBaseOff = vex_macho_x64_align_up(codeSize, 8u);
    u32 roSize = cg.rodata.len > 0u ? cg.rodata.len : 8u;
    u32 textSegSize = vex_macho_x64_align_up(VEX_X64_TEXT_OFFSET + roBaseOff + roSize, VEX_X64_PAGE_SIZE);
    u32 dataFileOff = textSegSize;
    u32 dataSegSize = VEX_X64_PAGE_SIZE;
    u32 totalFileSize = dataFileOff + dataSegSize;

    for (u32 i = 0u; i < cg.fixups.len; i++) {
        VexX64Fixup fx = cg.fixups.items[i];
        i32 rel = 0;
        if (fx.kind == (u8) VEX_X64_FIX_CALL_METHOD) {
            rel = (i32) cg.methodOffs[fx.targetId] - (i32) (fx.patchOff + 4u);
        } else if (fx.kind == (u8) VEX_X64_FIX_CALL_STUB) {
            rel = (i32) cg.stubOffs[fx.targetId] - (i32) (fx.patchOff + 4u);
        } else if (fx.kind == (u8) VEX_X64_FIX_LEA_RODATA) {
            rel = (i32) (roBaseOff + fx.targetId) - (i32) (fx.patchOff + 4u);
        } else if (fx.kind == (u8) VEX_X64_FIX_LEA_DATA) {
            rel = (i32) (dataFileOff + fx.targetId) - (i32) (VEX_X64_TEXT_OFFSET + fx.patchOff + 4u);
        }
        vex_x64_patch_u32(&cg.code, fx.patchOff, (u32) rel);
    }

    const char *dylinker = "/usr/lib/dyld";
    const char *libSys = "/usr/lib/libSystem.B.dylib";
    u32 cmdDylinkSize = vex_macho_x64_align_up(12u + (u32) strlen(dylinker) + 1u, 8u);
    u32 cmdDylibSize = vex_macho_x64_align_up(24u + (u32) strlen(libSys) + 1u, 8u);
    u32 cmdPageZeroSize = 72u;
    u32 cmdTextSize = 72u + 80u + 80u;
    u32 cmdDataSize = 72u + 80u;
    u32 cmdMainSize = 24u;
    u32 ncmds = 6u;
    u32 sizeofcmds = cmdPageZeroSize + cmdTextSize + cmdDataSize
                   + cmdDylinkSize + cmdDylibSize + cmdMainSize;

    VexX64Buf img;
    vex_x64_buf_init(&img, totalFileSize);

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
    vex_macho_x64_put_str(&img, "__PAGEZERO", 16u);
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
    vex_macho_x64_put_str(&img, "__TEXT", 16u);
    vex_x64_emit_u64(&img, VEX_X64_IMAGE_BASE);
    vex_x64_emit_u64(&img, (u64) textSegSize);
    vex_x64_emit_u64(&img, 0ULL);
    vex_x64_emit_u64(&img, (u64) textSegSize);
    vex_x64_emit_u32(&img, VEX_X64_VM_PROT_READ | VEX_X64_VM_PROT_EXEC);
    vex_x64_emit_u32(&img, VEX_X64_VM_PROT_READ | VEX_X64_VM_PROT_EXEC);
    vex_x64_emit_u32(&img, 2u);
    vex_x64_emit_u32(&img, 0u);

    vex_macho_x64_put_str(&img, "__text", 16u);
    vex_macho_x64_put_str(&img, "__TEXT", 16u);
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

    vex_macho_x64_put_str(&img, "__const", 16u);
    vex_macho_x64_put_str(&img, "__TEXT", 16u);
    vex_x64_emit_u64(&img, VEX_X64_IMAGE_BASE + (u64) (VEX_X64_TEXT_OFFSET + roBaseOff));
    vex_x64_emit_u64(&img, (u64) roSize);
    vex_x64_emit_u32(&img, VEX_X64_TEXT_OFFSET + roBaseOff);
    vex_x64_emit_u32(&img, 3u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);

    vex_x64_emit_u32(&img, VEX_X64_LC_SEGMENT_64);
    vex_x64_emit_u32(&img, cmdDataSize);
    vex_macho_x64_put_str(&img, "__DATA", 16u);
    vex_x64_emit_u64(&img, VEX_X64_IMAGE_BASE + (u64) dataFileOff);
    vex_x64_emit_u64(&img, (u64) dataSegSize);
    vex_x64_emit_u64(&img, (u64) dataFileOff);
    vex_x64_emit_u64(&img, (u64) dataSegSize);
    vex_x64_emit_u32(&img, VEX_X64_VM_PROT_READ | VEX_X64_VM_PROT_WRITE);
    vex_x64_emit_u32(&img, VEX_X64_VM_PROT_READ | VEX_X64_VM_PROT_WRITE);
    vex_x64_emit_u32(&img, 1u);
    vex_x64_emit_u32(&img, 0u);

    vex_macho_x64_put_str(&img, "__data", 16u);
    vex_macho_x64_put_str(&img, "__DATA", 16u);
    vex_x64_emit_u64(&img, VEX_X64_IMAGE_BASE + (u64) dataFileOff);
    vex_x64_emit_u64(&img, (u64) dataSegSize);
    vex_x64_emit_u32(&img, dataFileOff);
    vex_x64_emit_u32(&img, 3u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);

    vex_x64_emit_u32(&img, VEX_X64_LC_LOAD_DYLINKER);
    vex_x64_emit_u32(&img, cmdDylinkSize);
    vex_x64_emit_u32(&img, 12u);
    vex_macho_x64_put_str(&img, dylinker, cmdDylinkSize - 12u);

    vex_x64_emit_u32(&img, VEX_X64_LC_LOAD_DYLIB);
    vex_x64_emit_u32(&img, cmdDylibSize);
    vex_x64_emit_u32(&img, 24u);
    vex_x64_emit_u32(&img, 2u);
    vex_x64_emit_u32(&img, 0x051E0000u);
    vex_x64_emit_u32(&img, 0x00010000u);
    vex_macho_x64_put_str(&img, libSys, cmdDylibSize - 24u);

    vex_x64_emit_u32(&img, VEX_X64_LC_MAIN);
    vex_x64_emit_u32(&img, cmdMainSize);
    vex_x64_emit_u64(&img, (u64) (VEX_X64_TEXT_OFFSET + cg.entryOff));
    vex_x64_emit_u64(&img, 0ULL);

    while (img.len < VEX_X64_TEXT_OFFSET) {
        vex_x64_emit_u8(&img, 0u);
    }
    for (u32 i = 0u; i < cg.code.len; i++) {
        vex_x64_emit_u8(&img, cg.code.data[i]);
    }
    while (img.len < VEX_X64_TEXT_OFFSET + roBaseOff) {
        vex_x64_emit_u8(&img, 0u);
    }
    for (u32 i = 0u; i < cg.rodata.len; i++) {
        vex_x64_emit_u8(&img, cg.rodata.data[i]);
    }
    while (img.len < totalFileSize) {
        vex_x64_emit_u8(&img, 0u);
    }

    FILE *fp = fopen(outPath, "wb");
    if (!fp) {
        fprintf(stderr, "error: [X86_64-MACHO]: cannot open '%s' for writing\n", outPath);
        vex_x64_buf_free(&img);
        vex_x64_codegen_free(&cg);
        vex_arena_destroy(arena);
        return false;
    }
    size_t wrote = fwrite(img.data, 1u, (size_t) img.len, fp);
    fclose(fp);
    chmod(outPath, 0755);

    bool wroteOk = (wrote == (size_t) img.len) && !img.oom;
    vex_x64_buf_free(&img);
    vex_x64_codegen_free(&cg);
    vex_arena_destroy(arena);
    return wroteOk;
}

bool vex_macho_x86_64_emit_vexc_file(const char *vexcPath, const char *outPath)
{
    return vex_macho_x86_64_emit_vexc_file_ex(vexcPath, outPath, nullptr, 0u, nullptr, 0u);
}
