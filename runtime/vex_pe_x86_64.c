#include "vex_pe_x86_64.h"
#include "vex_vm.h"
#include "vex_x86_64_codegen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VEX_PE_IMAGE_BASE          0x0000000140000000ULL
#define VEX_PE_SECT_ALIGN          0x1000u
#define VEX_PE_FILE_ALIGN          0x0200u
#define VEX_PE_HEADERS_SIZE        0x0400u
#define VEX_PE_LFANEW              0x0080u
#define VEX_PE_MACHINE_AMD64       0x8664u
#define VEX_PE_MAGIC_PE32PLUS      0x020Bu
#define VEX_PE_SUBSYS_CUI          3u
#define VEX_PE_FILE_CHARS          0x0022u
#define VEX_PE_DLL_CHARS           0x8160u
#define VEX_PE_SCN_TEXT            0x60000020u
#define VEX_PE_SCN_RDATA           0x40000040u
#define VEX_PE_SCN_DATA            0xC0000040u

static u32 vex_pe_align_up(u32 v, u32 align)
{
    u32 rem = v % align;
    if (rem == 0u) {
        return v;
    }
    return v + (align - rem);
}

static void vex_pe_emit_u16(VexX64Buf *b, u16 v)
{
    vex_x64_emit_u8(b, (u8) (v & 0xFFu));
    vex_x64_emit_u8(b, (u8) ((v >> 8) & 0xFFu));
}

static void vex_pe_patch_u64(VexX64Buf *b, u32 off, u64 v)
{
    vex_x64_patch_u32(b, off, (u32) (v & 0xFFFFFFFFULL));
    vex_x64_patch_u32(b, off + 4u, (u32) ((v >> 32) & 0xFFFFFFFFULL));
}

static void vex_pe_put_name8(VexX64Buf *b, const char *s)
{
    u32 slen = (u32) strlen(s);
    for (u32 i = 0u; i < 8u; i++) {
        vex_x64_emit_u8(b, i < slen ? (u8) s[i] : 0u);
    }
}

static void vex_pe_emit_cstr(VexX64Buf *b, const char *s)
{
    u32 slen = (u32) strlen(s);
    for (u32 i = 0u; i <= slen; i++) {
        vex_x64_emit_u8(b, (u8) s[i]);
    }
}

static u32 vex_pe_emit_hint_name(VexX64Buf *b, const char *sym)
{
    if (((*b).len & 1u) != 0u) {
        vex_x64_emit_u8(b, 0u);
    }
    u32 off = (*b).len;
    vex_pe_emit_u16(b, 0u);
    vex_pe_emit_cstr(b, sym);
    if (((*b).len & 1u) != 0u) {
        vex_x64_emit_u8(b, 0u);
    }
    return off;
}

static void vex_pe_emit_section_hdr(VexX64Buf *b, const char *name,
                                    u32 virtSize, u32 virtAddr,
                                    u32 rawSize, u32 rawPtr, u32 chars)
{
    vex_pe_put_name8(b, name);
    vex_x64_emit_u32(b, virtSize);
    vex_x64_emit_u32(b, virtAddr);
    vex_x64_emit_u32(b, rawSize);
    vex_x64_emit_u32(b, rawPtr);
    vex_x64_emit_u32(b, 0u);
    vex_x64_emit_u32(b, 0u);
    vex_pe_emit_u16(b, 0u);
    vex_pe_emit_u16(b, 0u);
    vex_x64_emit_u32(b, chars);
}

bool vex_pe_x86_64_emit_vexc_file_ex(const char *vexcPath, const char *outPath,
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
        fprintf(stderr, "error: [X86_64-PE]: cannot load '%s'\n", vexcPath);
        vex_arena_destroy(arena);
        return false;
    }

    VexX64CodegenOut cg;
    if (!vex_x64_codegen_units((const VexVmUnit *const *) units, unitCount,
                               VEX_X64_OS_WINDOWS, &cg)) {
        vex_arena_destroy(arena);
        return false;
    }

    u32 codeSize = cg.code.len > 0u ? cg.code.len : 1u;
    u32 textRva = VEX_PE_SECT_ALIGN;
    u32 textRawSize = vex_pe_align_up(codeSize, VEX_PE_FILE_ALIGN);
    u32 textFileOff = VEX_PE_HEADERS_SIZE;
    u32 rdataRva = textRva + vex_pe_align_up(codeSize, VEX_PE_SECT_ALIGN);

    VexX64Buf rdata;
    vex_x64_buf_init(&rdata, cg.rodata.len + 512u);
    for (u32 i = 0u; i < cg.rodata.len; i++) {
        vex_x64_emit_u8(&rdata, cg.rodata.data[i]);
    }
    while ((rdata.len & 7u) != 0u) {
        vex_x64_emit_u8(&rdata, 0u);
    }

    u32 iatOff = rdata.len;
    for (u32 i = 0u; i < 5u; i++) {
        vex_x64_emit_u64(&rdata, 0ULL);
    }
    u32 iatSize = 40u;

    u32 idtOff = rdata.len;
    for (u32 i = 0u; i < 40u; i++) {
        vex_x64_emit_u8(&rdata, 0u);
    }
    u32 idtSize = 40u;

    while ((rdata.len & 7u) != 0u) {
        vex_x64_emit_u8(&rdata, 0u);
    }
    u32 iltOff = rdata.len;
    for (u32 i = 0u; i < 5u; i++) {
        vex_x64_emit_u64(&rdata, 0ULL);
    }

    u32 dllNameOff = rdata.len;
    vex_pe_emit_cstr(&rdata, "kernel32.dll");
    u32 hnGetStd = vex_pe_emit_hint_name(&rdata, "GetStdHandle");
    u32 hnWriteFile = vex_pe_emit_hint_name(&rdata, "WriteFile");
    u32 hnVAlloc = vex_pe_emit_hint_name(&rdata, "VirtualAlloc");
    u32 hnExitProc = vex_pe_emit_hint_name(&rdata, "ExitProcess");

    u64 thunkRvas[4];
    thunkRvas[0] = (u64) (rdataRva + hnGetStd);
    thunkRvas[1] = (u64) (rdataRva + hnWriteFile);
    thunkRvas[2] = (u64) (rdataRva + hnVAlloc);
    thunkRvas[3] = (u64) (rdataRva + hnExitProc);
    for (u32 i = 0u; i < 4u; i++) {
        vex_pe_patch_u64(&rdata, iatOff + i * 8u, thunkRvas[i]);
        vex_pe_patch_u64(&rdata, iltOff + i * 8u, thunkRvas[i]);
    }
    vex_x64_patch_u32(&rdata, idtOff + 0u, rdataRva + iltOff);
    vex_x64_patch_u32(&rdata, idtOff + 4u, 0u);
    vex_x64_patch_u32(&rdata, idtOff + 8u, 0u);
    vex_x64_patch_u32(&rdata, idtOff + 12u, rdataRva + dllNameOff);
    vex_x64_patch_u32(&rdata, idtOff + 16u, rdataRva + iatOff);

    u32 rdataVirtSize = rdata.len;
    u32 rdataRawSize = vex_pe_align_up(rdataVirtSize, VEX_PE_FILE_ALIGN);
    u32 rdataFileOff = textFileOff + textRawSize;

    u32 dataRva = rdataRva + vex_pe_align_up(rdataVirtSize, VEX_PE_SECT_ALIGN);
    u32 dataVirtSize = VEX_PE_SECT_ALIGN;
    u32 dataRawSize = VEX_PE_FILE_ALIGN;
    u32 dataFileOff = rdataFileOff + rdataRawSize;
    u32 sizeOfImage = dataRva + vex_pe_align_up(dataVirtSize, VEX_PE_SECT_ALIGN);
    u32 totalFileSize = dataFileOff + dataRawSize;

    for (u32 i = 0u; i < cg.fixups.len; i++) {
        VexX64Fixup fx = cg.fixups.items[i];
        i32 rel = 0;
        u32 nextRva = textRva + fx.patchOff + 4u;
        if (fx.kind == (u8) VEX_X64_FIX_CALL_METHOD) {
            rel = (i32) cg.methodOffs[fx.targetId] - (i32) (fx.patchOff + 4u);
        } else if (fx.kind == (u8) VEX_X64_FIX_CALL_STUB) {
            rel = (i32) cg.stubOffs[fx.targetId] - (i32) (fx.patchOff + 4u);
        } else if (fx.kind == (u8) VEX_X64_FIX_LEA_RODATA) {
            rel = (i32) (rdataRva + fx.targetId) - (i32) nextRva;
        } else if (fx.kind == (u8) VEX_X64_FIX_LEA_DATA) {
            rel = (i32) (dataRva + fx.targetId) - (i32) nextRva;
        } else if (fx.kind == (u8) VEX_X64_FIX_WIN_IAT_GETSTDHANDLE) {
            rel = (i32) (rdataRva + iatOff + 0u) - (i32) nextRva;
        } else if (fx.kind == (u8) VEX_X64_FIX_WIN_IAT_WRITEFILE) {
            rel = (i32) (rdataRva + iatOff + 8u) - (i32) nextRva;
        } else if (fx.kind == (u8) VEX_X64_FIX_WIN_IAT_VIRTUALALLOC) {
            rel = (i32) (rdataRva + iatOff + 16u) - (i32) nextRva;
        } else if (fx.kind == (u8) VEX_X64_FIX_WIN_IAT_EXITPROCESS) {
            rel = (i32) (rdataRva + iatOff + 24u) - (i32) nextRva;
        }
        vex_x64_patch_u32(&cg.code, fx.patchOff, (u32) rel);
    }

    VexX64Buf img;
    vex_x64_buf_init(&img, totalFileSize);

    vex_x64_emit_u8(&img, 'M');
    vex_x64_emit_u8(&img, 'Z');
    while (img.len < 0x3Cu) {
        vex_x64_emit_u8(&img, 0u);
    }
    vex_x64_emit_u32(&img, VEX_PE_LFANEW);
    while (img.len < VEX_PE_LFANEW) {
        vex_x64_emit_u8(&img, 0u);
    }

    vex_x64_emit_u8(&img, 'P');
    vex_x64_emit_u8(&img, 'E');
    vex_x64_emit_u8(&img, 0u);
    vex_x64_emit_u8(&img, 0u);

    vex_pe_emit_u16(&img, VEX_PE_MACHINE_AMD64);
    vex_pe_emit_u16(&img, 3u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 0u);
    vex_pe_emit_u16(&img, 240u);
    vex_pe_emit_u16(&img, VEX_PE_FILE_CHARS);

    vex_pe_emit_u16(&img, VEX_PE_MAGIC_PE32PLUS);
    vex_x64_emit_u8(&img, 14u);
    vex_x64_emit_u8(&img, 0u);
    vex_x64_emit_u32(&img, textRawSize);
    vex_x64_emit_u32(&img, rdataRawSize + dataRawSize);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, textRva + cg.entryOff);
    vex_x64_emit_u32(&img, textRva);
    vex_x64_emit_u64(&img, VEX_PE_IMAGE_BASE);
    vex_x64_emit_u32(&img, VEX_PE_SECT_ALIGN);
    vex_x64_emit_u32(&img, VEX_PE_FILE_ALIGN);
    vex_pe_emit_u16(&img, 6u);
    vex_pe_emit_u16(&img, 0u);
    vex_pe_emit_u16(&img, 0u);
    vex_pe_emit_u16(&img, 0u);
    vex_pe_emit_u16(&img, 6u);
    vex_pe_emit_u16(&img, 0u);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, sizeOfImage);
    vex_x64_emit_u32(&img, VEX_PE_HEADERS_SIZE);
    vex_x64_emit_u32(&img, 0u);
    vex_pe_emit_u16(&img, VEX_PE_SUBSYS_CUI);
    vex_pe_emit_u16(&img, VEX_PE_DLL_CHARS);
    vex_x64_emit_u64(&img, 0x100000ULL);
    vex_x64_emit_u64(&img, 0x1000ULL);
    vex_x64_emit_u64(&img, 0x100000ULL);
    vex_x64_emit_u64(&img, 0x1000ULL);
    vex_x64_emit_u32(&img, 0u);
    vex_x64_emit_u32(&img, 16u);

    for (u32 d = 0u; d < 16u; d++) {
        if (d == 1u) {
            vex_x64_emit_u32(&img, rdataRva + idtOff);
            vex_x64_emit_u32(&img, idtSize);
        } else if (d == 12u) {
            vex_x64_emit_u32(&img, rdataRva + iatOff);
            vex_x64_emit_u32(&img, iatSize);
        } else {
            vex_x64_emit_u32(&img, 0u);
            vex_x64_emit_u32(&img, 0u);
        }
    }

    vex_pe_emit_section_hdr(&img, ".text", codeSize, textRva,
                            textRawSize, textFileOff, VEX_PE_SCN_TEXT);
    vex_pe_emit_section_hdr(&img, ".rdata", rdataVirtSize, rdataRva,
                            rdataRawSize, rdataFileOff, VEX_PE_SCN_RDATA);
    vex_pe_emit_section_hdr(&img, ".data", dataVirtSize, dataRva,
                            dataRawSize, dataFileOff, VEX_PE_SCN_DATA);

    while (img.len < textFileOff) {
        vex_x64_emit_u8(&img, 0u);
    }
    for (u32 i = 0u; i < cg.code.len; i++) {
        vex_x64_emit_u8(&img, cg.code.data[i]);
    }
    while (img.len < rdataFileOff) {
        vex_x64_emit_u8(&img, 0u);
    }
    for (u32 i = 0u; i < rdata.len; i++) {
        vex_x64_emit_u8(&img, rdata.data[i]);
    }
    while (img.len < totalFileSize) {
        vex_x64_emit_u8(&img, 0u);
    }

    FILE *fp = fopen(outPath, "wb");
    if (!fp) {
        fprintf(stderr, "error: [X86_64-PE]: cannot open '%s' for writing\n", outPath);
        vex_x64_buf_free(&img);
        vex_x64_buf_free(&rdata);
        vex_x64_codegen_free(&cg);
        vex_arena_destroy(arena);
        return false;
    }
    size_t wrote = fwrite(img.data, 1u, (size_t) img.len, fp);
    fclose(fp);

    bool wroteOk = (wrote == (size_t) img.len) && !img.oom && !rdata.oom;
    vex_x64_buf_free(&img);
    vex_x64_buf_free(&rdata);
    vex_x64_codegen_free(&cg);
    vex_arena_destroy(arena);
    return wroteOk;
}

bool vex_pe_x86_64_emit_vexc_file(const char *vexcPath, const char *outPath)
{
    return vex_pe_x86_64_emit_vexc_file_ex(vexcPath, outPath, nullptr, 0u, nullptr, 0u);
}
