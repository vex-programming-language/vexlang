#include "vex_elf_x86_64.h"
#include "vex_vm.h"
#include "vex_x86_64_codegen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define VEX_ELF_IMAGE_BASE    0x400000ULL
#define VEX_ELF_PAGE_SIZE     0x1000u
#define VEX_ELF_TEXT_OFFSET   0x1000u
#define VEX_ELF_ET_EXEC       2u
#define VEX_ELF_EM_X86_64     62u
#define VEX_ELF_PT_LOAD       1u
#define VEX_ELF_PF_X          1u
#define VEX_ELF_PF_W          2u
#define VEX_ELF_PF_R          4u
#define VEX_ELF_SHT_NULL      0u
#define VEX_ELF_SHT_PROGBITS  1u
#define VEX_ELF_SHT_STRTAB    3u
#define VEX_ELF_SHF_WRITE     1ULL
#define VEX_ELF_SHF_ALLOC     2ULL
#define VEX_ELF_SHF_EXECINSTR 4ULL

static u32 vex_elf_align_up(u32 v, u32 align)
{
    u32 rem = v % align;
    if (rem == 0u) {
        return v;
    }
    return v + (align - rem);
}

static void vex_elf_emit_u16(VexX64Buf *b, u16 v)
{
    vex_x64_emit_u8(b, (u8) (v & 0xFFu));
    vex_x64_emit_u8(b, (u8) ((v >> 8) & 0xFFu));
}

static void vex_elf_emit_phdr(VexX64Buf *b, u32 pType, u32 pFlags,
                              u64 pOffset, u64 pVaddr, u64 pFilesz, u64 pMemsz, u64 pAlign)
{
    vex_x64_emit_u32(b, pType);
    vex_x64_emit_u32(b, pFlags);
    vex_x64_emit_u64(b, pOffset);
    vex_x64_emit_u64(b, pVaddr);
    vex_x64_emit_u64(b, pVaddr);
    vex_x64_emit_u64(b, pFilesz);
    vex_x64_emit_u64(b, pMemsz);
    vex_x64_emit_u64(b, pAlign);
}

static void vex_elf_emit_shdr(VexX64Buf *b, u32 shName, u32 shType, u64 shFlags,
                              u64 shAddr, u64 shOffset, u64 shSize, u64 shAlign)
{
    vex_x64_emit_u32(b, shName);
    vex_x64_emit_u32(b, shType);
    vex_x64_emit_u64(b, shFlags);
    vex_x64_emit_u64(b, shAddr);
    vex_x64_emit_u64(b, shOffset);
    vex_x64_emit_u64(b, shSize);
    vex_x64_emit_u32(b, 0u);
    vex_x64_emit_u32(b, 0u);
    vex_x64_emit_u64(b, shAlign);
    vex_x64_emit_u64(b, 0ULL);
}

bool vex_elf_x86_64_emit_vexc_file_ex(const char *vexcPath, const char *outPath,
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
        fprintf(stderr, "error: [X86_64-ELF]: cannot load '%s'\n", vexcPath);
        vex_arena_destroy(arena);
        return false;
    }

    VexX64CodegenOut cg;
    if (!vex_x64_codegen_units((const VexVmUnit *const *) units, unitCount,
                               VEX_X64_OS_LINUX, &cg)) {
        vex_arena_destroy(arena);
        return false;
    }

    u32 codeSize = cg.code.len;
    u32 roBaseOff = vex_elf_align_up(codeSize, 8u);
    u32 roSize = cg.rodata.len > 0u ? cg.rodata.len : 8u;
    u32 textSegSize = vex_elf_align_up(VEX_ELF_TEXT_OFFSET + roBaseOff + roSize, VEX_ELF_PAGE_SIZE);
    u32 dataFileOff = textSegSize;
    u32 dataSegSize = VEX_ELF_PAGE_SIZE;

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
            rel = (i32) (dataFileOff + fx.targetId) - (i32) (VEX_ELF_TEXT_OFFSET + fx.patchOff + 4u);
        }
        vex_x64_patch_u32(&cg.code, fx.patchOff, (u32) rel);
    }

    static const char shstrtab[] = "\0.text\0.rodata\0.data\0.shstrtab";
    u32 shstrSize = (u32) sizeof(shstrtab);
    u32 shstrOff = dataFileOff + dataSegSize;
    u32 shdrOff = vex_elf_align_up(shstrOff + shstrSize, 8u);
    u32 totalFileSize = shdrOff + 5u * 64u;

    VexX64Buf img;
    vex_x64_buf_init(&img, totalFileSize);

    vex_x64_emit_u8(&img, 0x7Fu);
    vex_x64_emit_u8(&img, 'E');
    vex_x64_emit_u8(&img, 'L');
    vex_x64_emit_u8(&img, 'F');
    vex_x64_emit_u8(&img, 2u);
    vex_x64_emit_u8(&img, 1u);
    vex_x64_emit_u8(&img, 1u);
    vex_x64_emit_u8(&img, 0u);
    for (u32 i = 0u; i < 8u; i++) {
        vex_x64_emit_u8(&img, 0u);
    }
    vex_elf_emit_u16(&img, VEX_ELF_ET_EXEC);
    vex_elf_emit_u16(&img, VEX_ELF_EM_X86_64);
    vex_x64_emit_u32(&img, 1u);
    vex_x64_emit_u64(&img, VEX_ELF_IMAGE_BASE + (u64) VEX_ELF_TEXT_OFFSET + (u64) cg.entryOff);
    vex_x64_emit_u64(&img, 64ULL);
    vex_x64_emit_u64(&img, (u64) shdrOff);
    vex_x64_emit_u32(&img, 0u);
    vex_elf_emit_u16(&img, 64u);
    vex_elf_emit_u16(&img, 56u);
    vex_elf_emit_u16(&img, 2u);
    vex_elf_emit_u16(&img, 64u);
    vex_elf_emit_u16(&img, 5u);
    vex_elf_emit_u16(&img, 4u);

    vex_elf_emit_phdr(&img, VEX_ELF_PT_LOAD, VEX_ELF_PF_R | VEX_ELF_PF_X,
                      0ULL, VEX_ELF_IMAGE_BASE,
                      (u64) textSegSize, (u64) textSegSize, (u64) VEX_ELF_PAGE_SIZE);
    vex_elf_emit_phdr(&img, VEX_ELF_PT_LOAD, VEX_ELF_PF_R | VEX_ELF_PF_W,
                      (u64) dataFileOff, VEX_ELF_IMAGE_BASE + (u64) dataFileOff,
                      (u64) dataSegSize, (u64) dataSegSize, (u64) VEX_ELF_PAGE_SIZE);

    while (img.len < VEX_ELF_TEXT_OFFSET) {
        vex_x64_emit_u8(&img, 0u);
    }
    for (u32 i = 0u; i < cg.code.len; i++) {
        vex_x64_emit_u8(&img, cg.code.data[i]);
    }
    while (img.len < VEX_ELF_TEXT_OFFSET + roBaseOff) {
        vex_x64_emit_u8(&img, 0u);
    }
    for (u32 i = 0u; i < cg.rodata.len; i++) {
        vex_x64_emit_u8(&img, cg.rodata.data[i]);
    }
    while (img.len < shstrOff) {
        vex_x64_emit_u8(&img, 0u);
    }
    for (u32 i = 0u; i < shstrSize; i++) {
        vex_x64_emit_u8(&img, (u8) shstrtab[i]);
    }
    while (img.len < shdrOff) {
        vex_x64_emit_u8(&img, 0u);
    }

    vex_elf_emit_shdr(&img, 0u, VEX_ELF_SHT_NULL, 0ULL, 0ULL, 0ULL, 0ULL, 0ULL);
    vex_elf_emit_shdr(&img, 1u, VEX_ELF_SHT_PROGBITS, VEX_ELF_SHF_ALLOC | VEX_ELF_SHF_EXECINSTR,
                      VEX_ELF_IMAGE_BASE + (u64) VEX_ELF_TEXT_OFFSET,
                      (u64) VEX_ELF_TEXT_OFFSET, (u64) codeSize, 16ULL);
    vex_elf_emit_shdr(&img, 7u, VEX_ELF_SHT_PROGBITS, VEX_ELF_SHF_ALLOC,
                      VEX_ELF_IMAGE_BASE + (u64) (VEX_ELF_TEXT_OFFSET + roBaseOff),
                      (u64) (VEX_ELF_TEXT_OFFSET + roBaseOff), (u64) roSize, 8ULL);
    vex_elf_emit_shdr(&img, 15u, VEX_ELF_SHT_PROGBITS, VEX_ELF_SHF_ALLOC | VEX_ELF_SHF_WRITE,
                      VEX_ELF_IMAGE_BASE + (u64) dataFileOff,
                      (u64) dataFileOff, (u64) dataSegSize, 8ULL);
    vex_elf_emit_shdr(&img, 21u, VEX_ELF_SHT_STRTAB, 0ULL,
                      0ULL, (u64) shstrOff, (u64) shstrSize, 1ULL);

    FILE *fp = fopen(outPath, "wb");
    if (!fp) {
        fprintf(stderr, "error: [X86_64-ELF]: cannot open '%s' for writing\n", outPath);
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

bool vex_elf_x86_64_emit_vexc_file(const char *vexcPath, const char *outPath)
{
    return vex_elf_x86_64_emit_vexc_file_ex(vexcPath, outPath, nullptr, 0u, nullptr, 0u);
}
