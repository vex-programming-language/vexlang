#include "vex_macho_arm64_internal.h"

#if defined(__APPLE__) || defined(__unix__)
#include <sys/stat.h>
#include <unistd.h>
#endif

static const u8 s_mCalleeGprs[10] = { 19u, 20u, 21u, 22u, 23u, 24u, 25u, 26u, 27u, 28u };
static const u8 s_mCallerGprs[11] = { 11u, 12u, 13u, 14u, 15u, 8u, 5u, 4u, 3u, 2u, 1u };
static const u8 s_mCalleeFprs[8]  = { 8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u };
static const u8 s_mCallerFprs[20] = { 4u, 5u, 6u, 7u, 16u, 17u, 18u, 19u, 20u, 21u,
                                      22u, 23u, 24u, 25u, 26u, 27u, 28u, 29u, 30u, 31u };

static fn vex_wr_u32_le(u8 *dst, u32 v)
{
    dst[0] = (u8) (v & 0xFFu);
    dst[1] = (u8) ((v >> 8u) & 0xFFu);
    dst[2] = (u8) ((v >> 16u) & 0xFFu);
    dst[3] = (u8) ((v >> 24u) & 0xFFu);
}

static fn vex_wr_u64_le(u8 *dst, u64 v)
{
    for (u32 i = 0u; i < 8u; i++) {
        dst[i] = (u8) ((v >> (i * 8u)) & 0xFFu);
    }
}

static fn vex_wr_u32_be(u8 *dst, u32 v)
{
    dst[0] = (u8) ((v >> 24u) & 0xFFu);
    dst[1] = (u8) ((v >> 16u) & 0xFFu);
    dst[2] = (u8) ((v >> 8u) & 0xFFu);
    dst[3] = (u8) (v & 0xFFu);
}

static fn vex_wr_u64_be(u8 *dst, u64 v)
{
    for (u32 i = 0u; i < 8u; i++) {
        dst[i] = (u8) ((v >> ((7u - i) * 8u)) & 0xFFu);
    }
}

static u32 vex_rd_u32_le(const u8 *src)
{
    return ((u32) src[0]) |
           (((u32) src[1]) << 8u) |
           (((u32) src[2]) << 16u) |
           (((u32) src[3]) << 24u);
}

static u64 vex_rd_u64_le(const u8 *src)
{
    u64 lo = (u64) vex_rd_u32_le(src);
    u64 hi = (u64) vex_rd_u32_le(src + 4u);
    return lo | (hi << 32u);
}

static u32 vex_rd_u32_be(const u8 *src)
{
    return (((u32) src[0]) << 24u) |
           (((u32) src[1]) << 16u) |
           (((u32) src[2]) << 8u) |
           ((u32) src[3]);
}

static fn vex_m_set_err(char *errBuf, u32 errCap, const char *msg)
{
    if (!errBuf || errCap == 0u || !msg) {
        return;
    }
    u32 n = (u32) strlen(msg);
    if (n >= errCap) {
        n = errCap - 1u;
    }
    memcpy(errBuf, msg, n);
    errBuf[n] = '\0';
}

static i64 vex_m_sign_extend(u32 val, u32 bits)
{
    u32 signBit = 1u << (bits - 1u);
    if ((val & signBit) != 0u) {
        u64 mask = ~(((u64) 1u << bits) - 1u);
        return (i64) ((u64) val | mask);
    }
    return (i64) val;
}

/**
 * Writes a binary image to a sibling temp file, sets 0755 when executable, and
 * atomically renames it onto outPath so macOS assigns a fresh inode and never
 * reuses a stale kernel vnode code-signature cache.
 * @param outPath        destination path
 * @param img            buffer to write
 * @param totalFileSize  byte length of img
 * @param makeExecutable true to chmod 0755 before rename
 * @return true on success, false on I/O or rename failure
 */
static bool vex_m_write_atomic(const char *outPath, const u8 *img, u32 totalFileSize,
                               bool makeExecutable)
{
    if (!outPath || !img || totalFileSize == 0u) {
        return false;
    }
#if defined(__APPLE__) || defined(__unix__)
    u32 outLen = (u32) strlen(outPath);
    u32 tmpCap = outLen + 48u;
    char *tmpPath = (char *) malloc(tmpCap);
    if (!tmpPath) {
        return false;
    }
    int written = snprintf(tmpPath, tmpCap, "%s.tmp.%lu", outPath, (unsigned long) getpid());
    if (written <= 0 || (u32) written >= tmpCap) {
        free(tmpPath);
        return false;
    }
    FILE *out = fopen(tmpPath, "wb");
    if (!out) {
        free(tmpPath);
        return false;
    }
    bool ok = (fwrite(img, 1u, totalFileSize, out) == (bytes) totalFileSize);
    if (fclose(out) != 0) {
        ok = false;
    }
    if (ok && makeExecutable) {
        if (chmod(tmpPath, 0755) != 0) {
            ok = false;
        }
    }
    if (ok) {
        if (rename(tmpPath, outPath) != 0) {
            ok = false;
        }
    }
    if (!ok) {
        unlink(tmpPath);
    }
    free(tmpPath);
    return ok;
#else
    (void) makeExecutable;
    FILE *out = fopen(outPath, "wb");
    if (!out) {
        return false;
    }
    bool ok = (fwrite(img, 1u, totalFileSize, out) == (bytes) totalFileSize);
    if (fclose(out) != 0) {
        ok = false;
    }
    return ok;
#endif
}

bool vex_macho_verify_exec_buffer(const uint8_t *img, uint32_t len,
                                  char *errBuf, uint32_t errCap)
{
    if (!img || len < 32u) {
        vex_m_set_err(errBuf, errCap, "image too small for Mach-O 64 header");
        return false;
    }
    if (vex_rd_u32_le(img + 0u) != 0xFEEDFACFu) {
        vex_m_set_err(errBuf, errCap, "invalid Mach-O 64 magic");
        return false;
    }
    if (vex_rd_u32_le(img + 4u) != 0x0100000Cu) {
        vex_m_set_err(errBuf, errCap, "cputype is not ARM64");
        return false;
    }
    if (vex_rd_u32_le(img + 12u) != 2u) {
        vex_m_set_err(errBuf, errCap, "filetype is not MH_EXECUTE");
        return false;
    }
    u32 nCmds = vex_rd_u32_le(img + 16u);
    u32 sizeOfCmds = vex_rd_u32_le(img + 20u);
    u32 flags = vex_rd_u32_le(img + 24u);
    if ((flags & 0x00200000u) == 0u) {
        vex_m_set_err(errBuf, errCap, "MH_PIE flag missing");
        return false;
    }
    if (sizeOfCmds > len - 32u) {
        vex_m_set_err(errBuf, errCap, "load commands exceed image length");
        return false;
    }

    u64 segStart[16];
    u64 segEnd[16];
    u32 segCount = 0u;
    bool hasText = false;
    u32 textFileOff = 0u;
    u32 textSize = 0u;
    bool hasMain = false;
    u64 entryOff = 0u;
    bool hasSig = false;
    u32 sigOff = 0u;
    u32 sigSize = 0u;

    u32 cur = 32u;
    u32 cmdsEnd = 32u + sizeOfCmds;
    for (u32 ci = 0u; ci < nCmds; ci++) {
        if (cur + 8u > cmdsEnd) {
            vex_m_set_err(errBuf, errCap, "load command header truncated");
            return false;
        }
        u32 cmd = vex_rd_u32_le(img + cur + 0u);
        u32 cmdSize = vex_rd_u32_le(img + cur + 4u);
        if (cmdSize < 8u || (cmdSize & 7u) != 0u || cur + cmdSize > cmdsEnd) {
            vex_m_set_err(errBuf, errCap, "invalid load command size or alignment");
            return false;
        }
        if (cmd == 0x19u) {
            if (cmdSize < 72u) {
                vex_m_set_err(errBuf, errCap, "LC_SEGMENT_64 truncated");
                return false;
            }
            u64 vmAddr = vex_rd_u64_le(img + cur + 24u);
            u64 vmSize = vex_rd_u64_le(img + cur + 32u);
            u64 fileOff = vex_rd_u64_le(img + cur + 40u);
            u64 fileSize = vex_rd_u64_le(img + cur + 48u);
            u32 maxProt = vex_rd_u32_le(img + cur + 56u);
            u32 initProt = vex_rd_u32_le(img + cur + 60u);
            u32 nSects = vex_rd_u32_le(img + cur + 64u);
            if ((maxProt & 6u) == 6u || (initProt & 6u) == 6u) {
                vex_m_set_err(errBuf, errCap, "W^X violation: segment is both writable and executable");
                return false;
            }
            if ((vmAddr & (VEX_MACHO_PAGE_SIZE - 1u)) != 0u ||
                (vmSize & (VEX_MACHO_PAGE_SIZE - 1u)) != 0u) {
                vex_m_set_err(errBuf, errCap, "segment vmaddr or vmsize not 16 KiB aligned");
                return false;
            }
            if (fileOff > (u64) len || fileSize > (u64) len - fileOff) {
                vex_m_set_err(errBuf, errCap, "segment file range out of bounds");
                return false;
            }
            if (vmSize > 0u) {
                u64 endAddr = vmAddr + vmSize;
                if (endAddr < vmAddr) {
                    vex_m_set_err(errBuf, errCap, "segment vm range overflow");
                    return false;
                }
                for (u32 si = 0u; si < segCount; si++) {
                    if (vmAddr < segEnd[si] && endAddr > segStart[si]) {
                        vex_m_set_err(errBuf, errCap, "overlapping segment VM ranges");
                        return false;
                    }
                }
                if (segCount < 16u) {
                    segStart[segCount] = vmAddr;
                    segEnd[segCount] = endAddr;
                    segCount++;
                }
            }
            if (72u + nSects * 80u > cmdSize) {
                vex_m_set_err(errBuf, errCap, "section headers exceed LC_SEGMENT_64");
                return false;
            }
            for (u32 si = 0u; si < nSects; si++) {
                const u8 *sp = img + cur + 72u + si * 80u;
                if (memcmp(sp, "__text\0", 7u) == 0 && memcmp(sp + 16u, "__TEXT\0", 7u) == 0) {
                    u64 sSize = vex_rd_u64_le(sp + 40u);
                    u32 sOff = vex_rd_u32_le(sp + 48u);
                    if (sSize == 0u || (sSize & 3u) != 0u || (sOff & 3u) != 0u) {
                        vex_m_set_err(errBuf, errCap, "__TEXT,__text size or offset not 4-byte aligned");
                        return false;
                    }
                    if ((u64) sOff > (u64) len || sSize > (u64) len - (u64) sOff) {
                        vex_m_set_err(errBuf, errCap, "__TEXT,__text out of image bounds");
                        return false;
                    }
                    hasText = true;
                    textFileOff = sOff;
                    textSize = (u32) sSize;
                }
            }
        } else if (cmd == 0x80000028u) {
            if (cmdSize < 24u) {
                vex_m_set_err(errBuf, errCap, "LC_MAIN truncated");
                return false;
            }
            hasMain = true;
            entryOff = vex_rd_u64_le(img + cur + 8u);
        } else if (cmd == 0x1Du) {
            if (cmdSize < 16u) {
                vex_m_set_err(errBuf, errCap, "LC_CODE_SIGNATURE truncated");
                return false;
            }
            hasSig = true;
            sigOff = vex_rd_u32_le(img + cur + 8u);
            sigSize = vex_rd_u32_le(img + cur + 12u);
        }
        cur = cur + cmdSize;
    }
    if (cur != cmdsEnd) {
        vex_m_set_err(errBuf, errCap, "load command total does not match sizeofcmds");
        return false;
    }
    if (!hasText) {
        vex_m_set_err(errBuf, errCap, "missing __TEXT,__text section");
        return false;
    }
    if (!hasMain || (entryOff & 3u) != 0u ||
        entryOff < (u64) textFileOff || entryOff >= (u64) textFileOff + (u64) textSize) {
        vex_m_set_err(errBuf, errCap, "LC_MAIN entryoff outside __TEXT,__text");
        return false;
    }
    if (textFileOff < cmdsEnd) {
        vex_m_set_err(errBuf, errCap, "__TEXT,__text overlaps load commands");
        return false;
    }

    u32 wordCount = textSize / 4u;
    for (u32 wi = 0u; wi < wordCount; wi++) {
        u32 pcOff = textFileOff + wi * 4u;
        u32 w = vex_rd_u32_le(img + pcOff);
        if (w == 0u) {
            vex_m_set_err(errBuf, errCap, "zero instruction word (UDF #0 / unpatched slot) in __text");
            return false;
        }
        bool hasBranch = false;
        i64 deltaWords = 0;
        if ((w & 0x7C000000u) == 0x14000000u) {
            hasBranch = true;
            deltaWords = vex_m_sign_extend(w & 0x03FFFFFFu, 26u);
        } else if ((w & 0xFF000010u) == 0x54000000u || (w & 0x7E000000u) == 0x34000000u) {
            hasBranch = true;
            deltaWords = vex_m_sign_extend((w >> 5u) & 0x7FFFFu, 19u);
        } else if ((w & 0x7E000000u) == 0x36000000u) {
            hasBranch = true;
            deltaWords = vex_m_sign_extend((w >> 5u) & 0x3FFFu, 14u);
        }
        if (hasBranch) {
            i64 target = (i64) pcOff + deltaWords * 4;
            if (target < (i64) textFileOff || target >= (i64) textFileOff + (i64) textSize) {
                vex_m_set_err(errBuf, errCap, "ARM64 branch target escapes __TEXT,__text");
                return false;
            }
        }
    }

    if (!hasSig || sigOff > len || sigSize > len - sigOff || sigOff + sigSize != len) {
        vex_m_set_err(errBuf, errCap, "LC_CODE_SIGNATURE missing or not at end of image");
        return false;
    }
    if (sigSize < 20u) {
        vex_m_set_err(errBuf, errCap, "CS_SuperBlob truncated");
        return false;
    }
    const u8 *sig = img + sigOff;
    if (vex_rd_u32_be(sig + 0u) != 0xFADE0CC0u || vex_rd_u32_be(sig + 4u) != sigSize) {
        vex_m_set_err(errBuf, errCap, "invalid CS_SuperBlob header");
        return false;
    }
    u32 cdOff = vex_rd_u32_be(sig + 16u);
    if (cdOff > sigSize || sigSize - cdOff < 88u) {
        vex_m_set_err(errBuf, errCap, "CS_CodeDirectory offset out of bounds");
        return false;
    }
    const u8 *cd = sig + cdOff;
    u32 cdLen = vex_rd_u32_be(cd + 4u);
    if (vex_rd_u32_be(cd + 0u) != 0xFADE0C02u || cdLen > sigSize - cdOff) {
        vex_m_set_err(errBuf, errCap, "invalid CS_CodeDirectory magic or length");
        return false;
    }
    u32 hashOff = vex_rd_u32_be(cd + 16u);
    u32 nCodeSlots = vex_rd_u32_be(cd + 28u);
    u32 codeLimit = vex_rd_u32_be(cd + 32u);
    if (codeLimit != sigOff || cd[36] != 32u || cd[37] != 2u || cd[39] != 12u) {
        vex_m_set_err(errBuf, errCap, "CS_CodeDirectory parameters mismatch");
        return false;
    }
    u32 expectedSlots = (sigOff + 4095u) / 4096u;
    if (nCodeSlots != expectedSlots || hashOff > cdLen || (u64) nCodeSlots * 32u > (u64) (cdLen - hashOff)) {
        vex_m_set_err(errBuf, errCap, "CS_CodeDirectory slot table out of bounds");
        return false;
    }
    for (u32 slot = 0u; slot < nCodeSlots; slot++) {
        u32 start = slot * 4096u;
        u32 chunk = sigOff - start;
        if (chunk > 4096u) {
            chunk = 4096u;
        }
        u8 expected[32];
        vex_sha256(img + start, chunk, expected);
        if (memcmp(expected, cd + hashOff + slot * 32u, 32u) != 0) {
            vex_m_set_err(errBuf, errCap, "CS_CodeDirectory SHA-256 page hash mismatch");
            return false;
        }
    }
    return true;
}

static bool vex_m_decode_branch(u32 w, i64 *outDeltaWords, u32 *outKind)
{
    if ((w & 0x7C000000u) == 0x14000000u) {
        *outDeltaWords = vex_m_sign_extend(w & 0x03FFFFFFu, 26u);
        *outKind = 1u;
        return true;
    }
    if ((w & 0xFF000010u) == 0x54000000u || (w & 0x7E000000u) == 0x34000000u) {
        *outDeltaWords = vex_m_sign_extend((w >> 5u) & 0x7FFFFu, 19u);
        *outKind = 2u;
        return true;
    }
    if ((w & 0x7E000000u) == 0x36000000u) {
        *outDeltaWords = vex_m_sign_extend((w >> 5u) & 0x3FFFu, 14u);
        *outKind = 3u;
        return true;
    }
    return false;
}

static u32 vex_m_reencode_branch(u32 w, u32 kind, i32 deltaWords)
{
    if (kind == 1u) {
        return (w & 0xFC000000u) | ((u32) deltaWords & 0x03FFFFFFu);
    }
    if (kind == 2u) {
        return (w & 0xFF00001Fu) | (((u32) deltaWords & 0x7FFFFu) << 5u);
    }
    return (w & 0xFFF8001Fu) | (((u32) deltaWords & 0x3FFFu) << 5u);
}

/**
 * Runs one ARM64 peephole compaction pass over compiled methods in buf, keeping
 * micro-runtime stubs untouched and remapping all internal branches, method
 * entry offsets, ADRP fixups, and BL fixups.
 * @param mc Mach-O compilation context owning relocations and method offsets
 * @param b  ARM64 instruction buffer to trim in place
 * @return number of 32-bit instructions removed across all iterations
 */
/**
 * Returns true conservatively if ARM64 instruction word `w` may read scratch register `x16`.
 * @param w 32-bit ARM64 instruction encoding
 * @return true if `w` might read `x16`, false if `x16` is provably not read by `w`
 */
static bool vex_m_next_reads_x16(u32 w)
{
    if (w == 0xD65F03C0u) {
        return false;
    }
    if ((w & 0x7C000000u) == 0x14000000u) {
        return false;
    }
    if ((w & 0x9F000000u) == 0x90000000u) {
        return false;
    }
    if ((w & 0xFF800000u) == 0xD2800000u) {
        return false;
    }
    if ((w & 0xFFE0FFE0u) == 0xAA0003E0u) {
        u32 rm = (w >> 16u) & 31u;
        return rm == 16u;
    }
    if ((w & 0x7F800000u) == 0x11000000u) {
        u32 rn = (w >> 5u) & 31u;
        return rn == 16u;
    }
    if ((w & 0xFFC00000u) == 0xF9400000u) {
        u32 rn = (w >> 5u) & 31u;
        return rn == 16u;
    }
    if ((w & 0xFFC00000u) == 0xF9000000u) {
        u32 rt = w & 31u;
        u32 rn = (w >> 5u) & 31u;
        return rt == 16u || rn == 16u;
    }
    if ((w & 0xFFC00000u) == 0xA9400000u) {
        u32 rn = (w >> 5u) & 31u;
        return rn == 16u;
    }
    if ((w & 0xFFC00000u) == 0xA9000000u) {
        u32 rt = w & 31u;
        u32 rt2 = (w >> 10u) & 31u;
        u32 rn = (w >> 5u) & 31u;
        return rt == 16u || rt2 == 16u || rn == 16u;
    }
    return true;
}

/**
 * Returns true conservatively if ARM64 instruction word `w` reads NZCV condition flags.
 * @param w 32-bit ARM64 instruction encoding
 * @return true if `w` reads NZCV flags (b.<cc>, csel/csinc/csinv/csneg, adc/sbc, ccmp)
 */
static bool vex_m_is_flag_reader(u32 w)
{
    if ((w & 0xFF000010u) == 0x54000000u) {
        return true;
    }
    if ((w & 0x1FE00000u) == 0x1A800000u) {
        return true;
    }
    if ((w & 0x1FE00000u) == 0x1A000000u) {
        return true;
    }
    if ((w & 0x1FE00800u) == 0x1A400000u) {
        return true;
    }
    return false;
}

/**
 * Checks conservatively whether register `reg` is provably overwritten before any read
 * (or dead at function return for caller-saved scratch registers x9..x15) starting at `startIdx`.
 * @param b        ARM64 instruction buffer
 * @param n        total instruction count
 * @param startIdx first instruction index after the candidate rewrite
 * @param reg      general-purpose register number (0..30)
 * @param isTarget branch-target reference count array
 * @return true only when `reg` is provably dead at `startIdx`
 */
static bool vex_m_reg_dead_after(const VexArm64Buf *b, u32 n, u32 startIdx, u32 reg, const u8 *isTarget)
{
    if (reg >= 31u) {
        return false;
    }
    bool isCallerScratch = (reg >= 1u && reg <= 15u);
    u32 cur = startIdx;
    for (u32 step = 0u; step < 16u && cur < n; step++) {
        if (step > 0u && isTarget[cur] != 0u) {
            return false;
        }
        u32 w = (*b).code[cur];
        if (w == 0xD65F03C0u) {
            return isCallerScratch;
        }
        if ((w & 0xFC000000u) == 0x14000000u) {
            i64 delta = vex_m_sign_extend(w & 0x03FFFFFFu, 26u);
            i64 tgt = (i64) cur + delta;
            if (tgt >= 0 && tgt < (i64) n && isCallerScratch) {
                u32 ep = (u32) tgt;
                for (u32 es = 0u; es < 12u && ep < n; es++) {
                    u32 ew = (*b).code[ep];
                    if (ew == 0xD65F03C0u) {
                        return true;
                    }
                    if ((ew & 0xFFC003E0u) == 0xA94003E0u || (ew & 0xFF8003FFu) == 0x910003FFu) {
                        ep++;
                        continue;
                    }
                    break;
                }
            }
            return false;
        }
        if ((w & 0xFFE0FFE0u) == 0xAA0003E0u) {
            u32 rd = w & 31u;
            u32 rm = (w >> 16u) & 31u;
            if (rm == reg) {
                return false;
            }
            if (rd == reg) {
                return true;
            }
            cur++;
            continue;
        }
        if ((w & 0xFF800000u) == 0xD2800000u) {
            u32 rd = w & 31u;
            if (rd == reg) {
                return true;
            }
            cur++;
            continue;
        }
        if ((w & 0xFFE0FC00u) == 0x8A000000u || (w & 0xFFE0FC00u) == 0xAA000000u ||
            (w & 0xFFE0FC00u) == 0xCA000000u || (w & 0xFFE0FC00u) == 0x8A200000u ||
            (w & 0xFFE0FC00u) == 0xAA200000u || (w & 0xFFE0FC00u) == 0x8B000000u ||
            (w & 0xFFE0FC00u) == 0xCB000000u || (w & 0xFFE0FC00u) == 0xEA000000u) {
            u32 rd = w & 31u;
            u32 rn = (w >> 5u) & 31u;
            u32 rm = (w >> 16u) & 31u;
            if (rn == reg || rm == reg) {
                return false;
            }
            if (rd == reg) {
                return true;
            }
            cur++;
            continue;
        }
        if ((w & 0xFF800000u) == 0x91000000u || (w & 0xFF800000u) == 0xD1000000u) {
            u32 rd = w & 31u;
            u32 rn = (w >> 5u) & 31u;
            if (rn == reg) {
                return false;
            }
            if (rd == reg) {
                return true;
            }
            cur++;
            continue;
        }
        if ((w & 0xFF80001Fu) == 0xF100001Fu) {
            u32 rn = (w >> 5u) & 31u;
            if (rn == reg) {
                return false;
            }
            cur++;
            continue;
        }
        if ((w & 0xFFE0FC1Fu) == 0xEB00001Fu) {
            u32 rn = (w >> 5u) & 31u;
            u32 rm = (w >> 16u) & 31u;
            if (rn == reg || rm == reg) {
                return false;
            }
            cur++;
            continue;
        }
        if ((w & 0xFFE00C00u) == 0x9A800400u) {
            u32 rd = w & 31u;
            u32 rn = (w >> 5u) & 31u;
            u32 rm = (w >> 16u) & 31u;
            if (rn == reg || rm == reg) {
                return false;
            }
            if (rd == reg) {
                return true;
            }
            cur++;
            continue;
        }
        if ((w & 0xFFC00000u) == 0xF9400000u || (w & 0xFFC00000u) == 0x39400000u) {
            u32 rt = w & 31u;
            u32 rn = (w >> 5u) & 31u;
            if (rn == reg) {
                return false;
            }
            if (rt == reg) {
                return true;
            }
            cur++;
            continue;
        }
        if ((w & 0xFFE00C00u) == 0xF8600800u || (w & 0xFFE00C00u) == 0x38600800u) {
            u32 rt = w & 31u;
            u32 rn = (w >> 5u) & 31u;
            u32 rm = (w >> 16u) & 31u;
            if (rn == reg || rm == reg) {
                return false;
            }
            if (rt == reg) {
                return true;
            }
            cur++;
            continue;
        }
        if ((w & 0xFFC00000u) == 0xF9000000u) {
            u32 rt = w & 31u;
            u32 rn = (w >> 5u) & 31u;
            if (rt == reg || rn == reg) {
                return false;
            }
            cur++;
            continue;
        }
        if ((w & 0xFFE00C00u) == 0xF8200800u) {
            u32 rt = w & 31u;
            u32 rn = (w >> 5u) & 31u;
            u32 rm = (w >> 16u) & 31u;
            if (rt == reg || rn == reg || rm == reg) {
                return false;
            }
            cur++;
            continue;
        }
        return false;
    }
    return false;
}

static u32 vex_macho_trim_code(VexMachoCtx *mc, VexArm64Buf *b)
{
    if (!mc || !b || (*b).len == 0u || (*mc).methodCount == 0u) {
        return 0u;
    }
    u32 totalRemoved = 0u;
    for (u32 iter = 0u; iter < 32u; iter++) {
        u32 n = (*b).len;
        u32 trimStart = n;
        for (u32 mi = 0u; mi < (*mc).methodCount; mi++) {
            if ((*mc).methodOffs[mi] > 0u && (*mc).methodOffs[mi] < trimStart) {
                trimStart = (*mc).methodOffs[mi];
            }
        }
        if (trimStart >= n) {
            break;
        }
        u8 *isTarget = (u8 *) calloc((bytes) n + 1u, 1u);
        u8 *isPinned = (u8 *) calloc((bytes) n + 1u, 1u);
        u32 *oldToNew = (u32 *) malloc(((bytes) n + 1u) * sizeof(u32));
        u32 *newToOld = (u32 *) malloc(((bytes) n + 1u) * sizeof(u32));
        u32 *newCode = (u32 *) malloc(((bytes) n + 1u) * sizeof(u32));
        if (!isTarget || !isPinned || !oldToNew || !newToOld || !newCode) {
            free(isTarget);
            free(isPinned);
            free(oldToNew);
            free(newToOld);
            free(newCode);
            break;
        }
        for (u32 mi = 0u; mi < (*mc).methodCount; mi++) {
            if ((*mc).methodOffs[mi] > 0u && (*mc).methodOffs[mi] <= n) {
                if (isTarget[(*mc).methodOffs[mi]] < 255u) {
                    isTarget[(*mc).methodOffs[mi]]++;
                }
            }
        }
        for (u32 bi = 0u; bi < (*mc).blCount; bi++) {
            if ((*mc).bls[bi].instrIdx < n) {
                isPinned[(*mc).bls[bi].instrIdx] = 1u;
            }
        }
        for (u32 ai = 0u; ai < (*mc).adrpCount; ai++) {
            u32 idx = (*mc).adrps[ai].instrIdx;
            if (idx < n) {
                isPinned[idx] = 1u;
            }
            if (idx + 1u < n) {
                isPinned[idx + 1u] = 1u;
            }
        }
        for (u32 i = 0u; i < n; i++) {
            if (isPinned[i] != 0u) {
                continue;
            }
            i64 delta = 0;
            u32 kind = 0u;
            if (vex_m_decode_branch((*b).code[i], &delta, &kind)) {
                i64 tgt = (i64) i + delta;
                if (tgt >= 0 && tgt <= (i64) n) {
                    if (isTarget[(u32) tgt] < 255u) {
                        isTarget[(u32) tgt]++;
                    }
                }
            }
        }
        for (u32 ji = 0u; ji < (*mc).jtCount; ji++) {
            if ((*mc).jts[ji].adrIdx < n) {
                isPinned[(*mc).jts[ji].adrIdx] = 1u;
            }
        }
        for (u32 ti = 0u; ti < (*mc).jtEntryCount; ti++) {
            if ((*mc).jtTargets[ti] <= n) {
                if (isTarget[(*mc).jtTargets[ti]] < 255u) {
                    isTarget[(*mc).jtTargets[ti]]++;
                }
            }
        }

        u32 newLen = 0u;
        bool changed = false;
        u32 i = 0u;
        while (i < n) {
            oldToNew[i] = newLen;
            if (i < trimStart || isPinned[i] != 0u) {
                newCode[newLen] = (*b).code[i];
                newToOld[newLen] = i;
                newLen++;
                i++;
                continue;
            }
            u32 w0 = (*b).code[i];

            if ((w0 & 0xFFE0FFE0u) == 0xAA0003E0u) {
                u32 rd = w0 & 31u;
                u32 rm = (w0 >> 16u) & 31u;
                if (rd == rm && rd < 31u) {
                    changed = true;
                    i++;
                    continue;
                }
            }

            if (w0 == 0x14000001u) {
                changed = true;
                i++;
                continue;
            }

            if (i + 3u < n && w0 == 0xF9400209u && (*b).code[i + 1u] == 0xF940060Au &&
                isPinned[i + 1u] == 0u && isPinned[i + 2u] == 0u && isPinned[i + 3u] == 0u &&
                isTarget[i + 1u] == 0u && isTarget[i + 2u] == 0u && isTarget[i + 3u] == 0u) {
                u32 w2 = (*b).code[i + 2u];
                u32 w3 = (*b).code[i + 3u];
                if ((w2 & 0xFFFFFFE0u) == 0xAA0903E0u && (w3 & 0xFFFFFFE0u) == 0xAA0A03E0u) {
                    u32 xa = w2 & 31u;
                    u32 xb = w3 & 31u;
                    if (xa < 31u && xb < 31u && xa != xb &&
                        xa != 16u && xb != 16u && xa != 9u && xa != 10u && xb != 9u && xb != 10u) {
                        oldToNew[i + 1u] = newLen;
                        oldToNew[i + 2u] = newLen;
                        oldToNew[i + 3u] = newLen;
                        newCode[newLen] = 0xA9400200u | (xb << 10u) | xa;
                        newToOld[newLen] = i;
                        newLen++;
                        changed = true;
                        i = i + 4u;
                        continue;
                    }
                }
            }

            if (i + 1u < n && isPinned[i + 1u] == 0u && isTarget[i + 1u] == 0u) {
                u32 w1 = (*b).code[i + 1u];
                if ((w0 & 0xFFE0001Fu) == 0xD2800011u) {
                    u32 imm = (w0 >> 5u) & 0xFFFFu;
                    if (imm <= 4095u) {
                        if ((w1 & 0xFFFFFC00u) == 0x8B110000u) {
                            u32 rd = w1 & 31u;
                            u32 rn = (w1 >> 5u) & 31u;
                            if (rd < 31u && rn < 31u) {
                                oldToNew[i + 1u] = newLen;
                                newCode[newLen] = 0x91000000u | (imm << 10u) | (rn << 5u) | rd;
                                newToOld[newLen] = i;
                                newLen++;
                                changed = true;
                                i = i + 2u;
                                continue;
                            }
                        } else if ((w1 & 0xFFFFFC00u) == 0xCB110000u) {
                            u32 rd = w1 & 31u;
                            u32 rn = (w1 >> 5u) & 31u;
                            if (rd < 31u && rn < 31u) {
                                oldToNew[i + 1u] = newLen;
                                newCode[newLen] = 0xD1000000u | (imm << 10u) | (rn << 5u) | rd;
                                newToOld[newLen] = i;
                                newLen++;
                                changed = true;
                                i = i + 2u;
                                continue;
                            }
                        }
                    }
                }

                if ((w0 & 0xFFC003E0u) == 0xF90003E0u && (w1 & 0xFFC003E0u) == 0xF94003E0u) {
                    u32 rt0 = w0 & 31u;
                    u32 rt1 = w1 & 31u;
                    u32 imm0 = (w0 >> 10u) & 0xFFFu;
                    u32 imm1 = (w1 >> 10u) & 0xFFFu;
                    if (imm0 == imm1 && rt0 < 31u && rt1 < 31u) {
                        newCode[newLen] = w0;
                        newToOld[newLen] = i;
                        newLen++;
                        oldToNew[i + 1u] = newLen;
                        if (rt0 != rt1) {
                            newCode[newLen] = 0xAA0003E0u | (rt0 << 16u) | rt1;
                            newToOld[newLen] = i + 1u;
                            newLen++;
                        }
                        changed = true;
                        i = i + 2u;
                        continue;
                    }
                }

                if ((w0 & 0xFFC0001Fu) == 0x91000010u && (w1 & 0xFFFF83E0u) == 0xA9400200u) {
                    u32 rn = (w0 >> 5u) & 31u;
                    u32 imm = (w0 >> 10u) & 0xFFFu;
                    u32 xa = w1 & 31u;
                    u32 xb = (w1 >> 10u) & 31u;
                    bool x16Dead = (i + 2u >= n) || !vex_m_next_reads_x16((*b).code[i + 2u]);
                    if (rn != 16u && xa != 16u && xb != 16u &&
                        imm <= 504u && (imm & 7u) == 0u && x16Dead) {
                        u32 imm7 = (imm >> 3u) & 0x7Fu;
                        oldToNew[i + 1u] = newLen;
                        newCode[newLen] = 0xA9400000u | (imm7 << 15u) | (xb << 10u) | (rn << 5u) | xa;
                        newToOld[newLen] = i;
                        newLen++;
                        changed = true;
                        i = i + 2u;
                        continue;
                    }
                }

                if ((w0 & 0xFFE0FFE0u) == 0xAA2003E0u &&
                    ((w1 & 0xFFE0FC00u) == 0xAA000000u || (w1 & 0xFFE0FC00u) == 0x8A000000u)) {
                    u32 rtmp = w0 & 31u;
                    u32 rsrc = (w0 >> 16u) & 31u;
                    u32 rd = w1 & 31u;
                    u32 rn = (w1 >> 5u) & 31u;
                    u32 rm = (w1 >> 16u) & 31u;
                    bool isOrr = ((w1 & 0xFFE0FC00u) == 0xAA000000u);
                    if (rtmp < 31u && rsrc < 31u && rd < 31u && (rm == rtmp || rn == rtmp) && rn != rm &&
                        (rd == rtmp || vex_m_reg_dead_after(b, n, i + 2u, rtmp, isTarget))) {
                        u32 other = (rm == rtmp) ? rn : rm;
                        u32 baseOp = isOrr ? 0xAA200000u : 0x8A200000u;
                        oldToNew[i + 1u] = newLen;
                        newCode[newLen] = baseOp | (rsrc << 16u) | (other << 5u) | rd;
                        newToOld[newLen] = i;
                        newLen++;
                        changed = true;
                        i = i + 2u;
                        continue;
                    }
                }

                if ((w0 & 0xFFE0FC00u) == 0x8A000000u && (w1 & 0xFFFFFC1Fu) == 0xF100001Fu &&
                    i + 2u < n && isPinned[i + 2u] == 0u && isTarget[i + 2u] == 0u) {
                    u32 rd = w0 & 31u;
                    u32 rn = (w0 >> 5u) & 31u;
                    u32 rm = (w0 >> 16u) & 31u;
                    u32 cmpRn = (w1 >> 5u) & 31u;
                    u32 w2 = (*b).code[i + 2u];
                    bool isEqNe = ((w2 & 0xFF00001Eu) == 0x54000000u);
                    if (rd < 31u && cmpRn == rd && isEqNe) {
                        oldToNew[i + 1u] = newLen;
                        newCode[newLen] = 0xEA000000u | (rm << 16u) | (rn << 5u) | rd;
                        newToOld[newLen] = i;
                        newLen++;
                        changed = true;
                        i = i + 2u;
                        continue;
                    }
                }

                if ((w0 & 0xFFFFFC1Fu) == 0xF100001Fu && (w1 & 0xFF00001Eu) == 0x54000000u) {
                    u32 rn = (w0 >> 5u) & 31u;
                    u32 cc = w1 & 0xFu;
                    i64 brDelta = vex_m_sign_extend((w1 >> 5u) & 0x7FFFFu, 19u);
                    i64 brTgt = (i64) (i + 1u) + brDelta;
                    bool nextReadsFlags = (i + 2u < n) && vex_m_is_flag_reader((*b).code[i + 2u]);
                    bool tgtReadsFlags = (brTgt >= 0 && brTgt < (i64) n) && vex_m_is_flag_reader((*b).code[(u32) brTgt]);
                    if (rn < 31u && !nextReadsFlags && !tgtReadsFlags) {
                        u32 op = (cc == 0u) ? 0xB4000000u : 0xB5000000u;
                        oldToNew[i + 1u] = newLen;
                        newCode[newLen] = op | (((u32) brDelta & 0x7FFFFu) << 5u) | rn;
                        newToOld[newLen] = i + 1u;
                        newLen++;
                        changed = true;
                        i = i + 2u;
                        continue;
                    }
                }

                if ((w0 & 0xFFE0FFE0u) == 0xAA0003E0u && (w1 & 0xFFE0FFE0u) == 0xAA0003E0u) {
                    u32 rtmp = w0 & 31u;
                    u32 rsrc = (w0 >> 16u) & 31u;
                    u32 rdst = w1 & 31u;
                    u32 r1src = (w1 >> 16u) & 31u;
                    if (rtmp < 31u && rsrc < 31u && rdst < 31u && r1src == rtmp && rtmp != rdst &&
                        vex_m_reg_dead_after(b, n, i + 2u, rtmp, isTarget)) {
                        oldToNew[i + 1u] = newLen;
                        newCode[newLen] = 0xAA0003E0u | (rsrc << 16u) | rdst;
                        newToOld[newLen] = i;
                        newLen++;
                        changed = true;
                        i = i + 2u;
                        continue;
                    }
                }
            }

            if (i + 3u < n && (w0 & 0xFFFFFFF0u) == 0x54000060u &&
                isPinned[i + 1u] == 0u && isPinned[i + 2u] == 0u && isPinned[i + 3u] == 0u &&
                isTarget[i + 1u] == 0u && isTarget[i + 2u] == 0u && isTarget[i + 3u] == 1u) {
                u32 cc = w0 & 0xFu;
                u32 w1 = (*b).code[i + 1u];
                u32 w2 = (*b).code[i + 2u];
                u32 w3 = (*b).code[i + 3u];
                if (cc < 14u && w2 == 0x14000002u) {
                    bool zeroThenOne = ((w1 & 0xFFFFFFE0u) == 0xD2800000u && (w3 & 0xFFFFFFE0u) == 0xD2800020u);
                    bool oneThenZero = ((w1 & 0xFFFFFFE0u) == 0xD2800020u && (w3 & 0xFFFFFFE0u) == 0xD2800000u);
                    u32 rd1 = w1 & 31u;
                    u32 rd3 = w3 & 31u;
                    if ((zeroThenOne || oneThenZero) && rd1 == rd3 && rd1 < 31u) {
                        u32 csincCc = zeroThenOne ? (cc ^ 1u) : cc;
                        oldToNew[i + 1u] = newLen;
                        oldToNew[i + 2u] = newLen;
                        oldToNew[i + 3u] = newLen;
                        newCode[newLen] = 0x9A9F07E0u | (csincCc << 12u) | rd1;
                        newToOld[newLen] = i;
                        newLen++;
                        changed = true;
                        i = i + 4u;
                        continue;
                    }
                }
            }

            newCode[newLen] = w0;
            newToOld[newLen] = i;
            newLen++;
            i++;
        }
        oldToNew[n] = newLen;

        if (changed) {
            for (u32 ni = 0u; ni < newLen; ni++) {
                u32 oi = newToOld[ni];
                if (isPinned[oi] != 0u) {
                    continue;
                }
                i64 oldDelta = 0;
                u32 kind = 0u;
                if (vex_m_decode_branch(newCode[ni], &oldDelta, &kind)) {
                    i64 oldTgt = (i64) oi + oldDelta;
                    if (oldTgt >= 0 && oldTgt <= (i64) n) {
                        u32 newTgt = oldToNew[(u32) oldTgt];
                        i32 newDelta = (i32) newTgt - (i32) ni;
                        newCode[ni] = vex_m_reencode_branch(newCode[ni], kind, newDelta);
                    }
                }
            }
            for (u32 mi = 0u; mi < (*mc).methodCount; mi++) {
                if ((*mc).methodOffs[mi] > 0u && (*mc).methodOffs[mi] <= n) {
                    (*mc).methodOffs[mi] = oldToNew[(*mc).methodOffs[mi]];
                }
            }
            for (u32 bi = 0u; bi < (*mc).blCount; bi++) {
                if ((*mc).bls[bi].instrIdx < n) {
                    (*mc).bls[bi].instrIdx = oldToNew[(*mc).bls[bi].instrIdx];
                }
            }
            for (u32 ai = 0u; ai < (*mc).adrpCount; ai++) {
                if ((*mc).adrps[ai].instrIdx < n) {
                    (*mc).adrps[ai].instrIdx = oldToNew[(*mc).adrps[ai].instrIdx];
                }
            }
            for (u32 ji = 0u; ji < (*mc).jtCount; ji++) {
                if ((*mc).jts[ji].adrIdx < n) {
                    (*mc).jts[ji].adrIdx = oldToNew[(*mc).jts[ji].adrIdx];
                }
            }
            for (u32 ti = 0u; ti < (*mc).jtEntryCount; ti++) {
                if ((*mc).jtTargets[ti] <= n) {
                    (*mc).jtTargets[ti] = oldToNew[(*mc).jtTargets[ti]];
                }
            }
            memcpy((*b).code, newCode, (bytes) newLen * sizeof(u32));
            (*b).len = newLen;
            totalRemoved = totalRemoved + (n - newLen);
        }

        free(isTarget);
        free(isPinned);
        free(oldToNew);
        free(newToOld);
        free(newCode);
        if (!changed) {
            break;
        }
    }
    return totalRemoved;
}

static u64 vex_m_align_up(u64 v, u64 a)
{
    return (v + (a - 1u)) & ~(a - 1u);
}

static const char * vex_m_name(const VexVmUnit *u, u16 idx)
{
    if (!u || (u32) idx >= (*u).nameCount || !(*u).names[idx].text) {
        return "";
    }
    return (*u).names[idx].text;
}

static u64 vex_m_coexist_type_tag(const char *name)
{
    u64 h = 14695981039346656037ULL;
    if (name) {
        const char *start = name;
        for (const char *p = name; *p != '\0' && *p != '<'; p++) {
            if (*p == '.') {
                start = p + 1;
            }
        }
        for (const char *p = start; *p != '\0' && *p != '<'; p++) {
            h = h ^ (u64) (u8) *p;
            h = h * 1099511628211ULL;
        }
    }
    return (h & 0x7FFFFFFFFFFFFFFFULL) | 1ULL;
}

static u32 vex_m_intern_bytes(VexMachoCtx *mc, const char * s, u32 slen)
{
    if (!s) {
        s = "";
        slen = 0u;
    }
    for (u32 i = 0u; i < (*mc).strCount; i++) {
        if ((*mc).strs[i].len == slen &&
            (slen == 0u || memcmp((*mc).strs[i].text, s, slen) == 0)) {
            return i;
        }
    }
    if ((*mc).strCount >= (*mc).strCap) {
        u32 nc = (*mc).strCap == 0u ? 32u : (*mc).strCap * 2u;
        VexMachoStr *ns = (VexMachoStr *) realloc((*mc).strs, (bytes) nc * sizeof(VexMachoStr));
        if (!ns) {
            (*mc).failed = true;
            return 0u;
        }
        (*mc).strs = ns;
        (*mc).strCap = nc;
    }
    u32 idx = (*mc).strCount;
    (*mc).strs[idx].text = s;
    (*mc).strs[idx].off = (*mc).strBytes;
    (*mc).strs[idx].len = slen;
    (*mc).strBytes = (*mc).strBytes + slen + 1u;
    (*mc).strCount = (*mc).strCount + 1u;
    return idx;
}

static u32 vex_m_intern_str(VexMachoCtx *mc, const char * s)
{
    if (!s) {
        s = "";
    }
    return vex_m_intern_bytes(mc, s, (u32) strlen(s));
}

static fn vex_m_add_adrp(VexMachoCtx *mc, u32 instrIdx, u32 rd, u32 kind, u32 targetOff)
{
    if ((*mc).adrpCount >= (*mc).adrpCap) {
        u32 nc = (*mc).adrpCap == 0u ? 32u : (*mc).adrpCap * 2u;
        VexMachoAdrpFix *na = (VexMachoAdrpFix *) realloc((*mc).adrps, (bytes) nc * sizeof(VexMachoAdrpFix));
        if (!na) {
            (*mc).failed = true;
            return;
        }
        (*mc).adrps = na;
        (*mc).adrpCap = nc;
    }
    (*mc).adrps[(*mc).adrpCount].instrIdx = instrIdx;
    (*mc).adrps[(*mc).adrpCount].rd = rd;
    (*mc).adrps[(*mc).adrpCount].targetKind = kind;
    (*mc).adrps[(*mc).adrpCount].targetOff = targetOff;
    (*mc).adrpCount = (*mc).adrpCount + 1u;
}

static fn vex_m_add_bl(VexMachoCtx *mc, u32 instrIdx, u32 kind, u32 targetIdx)
{
    if ((*mc).blCount >= (*mc).blCap) {
        u32 nc = (*mc).blCap == 0u ? 64u : (*mc).blCap * 2u;
        VexMachoBlFix *nb = (VexMachoBlFix *) realloc((*mc).bls, (bytes) nc * sizeof(VexMachoBlFix));
        if (!nb) {
            (*mc).failed = true;
            return;
        }
        (*mc).bls = nb;
        (*mc).blCap = nc;
    }
    (*mc).bls[(*mc).blCount].instrIdx = instrIdx;
    (*mc).bls[(*mc).blCount].targetKind = kind;
    (*mc).bls[(*mc).blCount].targetIdx = targetIdx;
    (*mc).blCount = (*mc).blCount + 1u;
}

static fn vex_m_emit_adrp_str(VexMachoCtx *mc, VexArm64Buf *b, u32 rd, u32 strIdx)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_adrp(b, rd, 0);
    vex_a64_add_imm(b, rd, rd, 0u);
    vex_m_add_adrp(mc, idx, rd, 0u, (*mc).strs[strIdx].off);
}

/**
 * Emits an ARM64 LL/SC acquire spinlock on the 32-bit word at [addrReg].
 * @param b       destination code buffer
 * @param addrReg register holding lock word address (preserved)
 * @param tmpA    scratch register for loaded value and stlxr status
 * @param tmpB    scratch register for constant 1
 */
static fn vex_m_emit_spin_lock(VexArm64Buf *b, u32 addrReg, u32 tmpA, u32 tmpB)
{
    u32 loopPos = vex_a64_pos(b);
    vex_a64_emit(b, 0x885FFC00u | ((addrReg & 31u) << 5u) | (tmpA & 31u));
    vex_a64_cbnz(b, tmpA, (i32) loopPos - (i32) vex_a64_pos(b));
    vex_a64_movz(b, tmpB, 1u, 0u);
    vex_a64_emit(b, 0x8800FC00u | ((tmpA & 31u) << 16u) | ((addrReg & 31u) << 5u) | (tmpB & 31u));
    vex_a64_cbnz(b, tmpA, (i32) loopPos - (i32) vex_a64_pos(b));
}

/**
 * Emits an ARM64 release store clearing the 32-bit spinlock word at [addrReg].
 * @param b       destination code buffer
 * @param addrReg register holding lock word address
 */
static fn vex_m_emit_spin_unlock(VexArm64Buf *b, u32 addrReg)
{
    vex_a64_emit(b, 0x889FFC00u | ((addrReg & 31u) << 5u) | 31u);
}

static fn vex_m_emit_adrp_data(VexMachoCtx *mc, VexArm64Buf *b, u32 rd, u32 dataOff)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_adrp(b, rd, 0);
    vex_a64_add_imm(b, rd, rd, 0u);
    vex_m_add_adrp(mc, idx, rd, 1u, dataOff);
}

static fn vex_m_emit_adrp_bss(VexMachoCtx *mc, VexArm64Buf *b, u32 rd, u32 bssOff)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_adrp(b, rd, 0);
    vex_a64_add_imm(b, rd, rd, 0u);
    vex_m_add_adrp(mc, idx, rd, 2u, bssOff);
}

static fn vex_m_emit_adrp_method(VexMachoCtx *mc, VexArm64Buf *b, u32 rd, u32 globalMethodIdx)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_adrp(b, rd, 0);
    vex_a64_add_imm(b, rd, rd, 0u);
    vex_m_add_adrp(mc, idx, rd, 3u, globalMethodIdx);
}

static fn vex_m_emit_adrp_jtab(VexMachoCtx *mc, VexArm64Buf *b, u32 rd, u32 jtabByteOff)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_adrp(b, rd, 0);
    vex_a64_add_imm(b, rd, rd, 0u);
    vex_m_add_adrp(mc, idx, rd, 4u, jtabByteOff);
}

/**
 * Emits an ADRP+ADD pair targeting an offset inside the static reflection table.
 * @param mc         whole-image Mach-O context
 * @param b          ARM64 instruction buffer
 * @param rd         destination general-purpose register
 * @param reflectOff byte offset inside VexReflectBlob
 */
static fn vex_m_emit_adrp_reflect(VexMachoCtx *mc, VexArm64Buf *b, u32 rd, u32 reflectOff)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_adrp(b, rd, 0);
    vex_a64_add_imm(b, rd, rd, 0u);
    vex_m_add_adrp(mc, idx, rd, 5u, reflectOff);
}

static bool vex_m_add_jt(VexMachoCtx *mc, u32 adrIdx, u32 span, u32 *outEntryBase)
{
    if ((*mc).jtCount >= (*mc).jtCap) {
        u32 nc = (*mc).jtCap ? (*mc).jtCap * 2u : 16u;
        VexMachoJt *p = (VexMachoJt *) realloc((*mc).jts, (bytes) nc * sizeof(VexMachoJt));
        if (!p) {
            (*mc).failed = true;
            return false;
        }
        (*mc).jts = p;
        (*mc).jtCap = nc;
    }
    if ((*mc).jtEntryCount + span > (*mc).jtEntryCap) {
        u32 nc = (*mc).jtEntryCap ? (*mc).jtEntryCap * 2u : 64u;
        while (nc < (*mc).jtEntryCount + span) {
            nc = nc * 2u;
        }
        u32 *tp = (u32 *) realloc((*mc).jtTargets, (bytes) nc * sizeof(u32));
        if (!tp) {
            (*mc).failed = true;
            return false;
        }
        (*mc).jtTargets = tp;
        (*mc).jtEntryCap = nc;
    }
    u32 base = (*mc).jtEntryCount;
    for (u32 k = 0u; k < span; k++) {
        (*mc).jtTargets[base + k] = 0u;
    }
    (*mc).jtEntryCount = base + span;
    (*mc).jts[(*mc).jtCount].adrIdx = adrIdx;
    (*mc).jts[(*mc).jtCount].entryBase = base;
    (*mc).jts[(*mc).jtCount].entryCount = span;
    (*mc).jtCount = (*mc).jtCount + 1u;
    *outEntryBase = base;
    return true;
}

static fn vex_m_emit_bl_stub(VexMachoCtx *mc, VexArm64Buf *b, u32 stubId)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_bl(b, 0);
    vex_m_add_bl(mc, idx, 0u, stubId);
}

static u32 vex_m_intern_ext_sym(VexMachoCtx *mc, const char * name)
{
    if (!name) {
        name = "";
    }
    for (u32 i = 0u; i < (*mc).extSymCount; i++) {
        if (vex_cstr_eq((*mc).extSyms[i], name)) {
            return i;
        }
    }
    if ((*mc).extSymCount >= (*mc).extSymCap) {
        u32 nc = (*mc).extSymCap == 0u ? 16u : (*mc).extSymCap * 2u;
        const char * *ns = (const char * *) realloc((*mc).extSyms, (bytes) nc * sizeof(const char *));
        if (!ns) {
            (*mc).failed = true;
            return 0u;
        }
        (*mc).extSyms = ns;
        (*mc).extSymCap = nc;
    }
    u32 idx = (*mc).extSymCount;
    (*mc).extSyms[idx] = name;
    (*mc).extSymCount = (*mc).extSymCount + 1u;
    return idx;
}

static fn vex_m_emit_bl_method(VexMachoCtx *mc, VexArm64Buf *b, u32 mIdx)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_bl(b, 0);
    vex_m_add_bl(mc, idx, 1u, mIdx);
}

static fn vex_m_emit_bl_extern(VexMachoCtx *mc, VexArm64Buf *b, u32 extSymIdx)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_bl(b, 0);
    vex_m_add_bl(mc, idx, 2u, extSymIdx);
}

/**
 * Emits a tail-call unconditional branch `b _sym` to an external C symbol.
 * @param mc        Mach-O emission context
 * @param b         ARM64 instruction buffer
 * @param extSymIdx interned external symbol index
 */
static fn vex_m_emit_b_extern(VexMachoCtx *mc, VexArm64Buf *b, u32 extSymIdx)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_b(b, 0);
    vex_m_add_bl(mc, idx, 2u, extSymIdx);
}

static fn vex_m_emit_stubs(VexMachoCtx *mc, VexArm64Buf *b)
{
    (*mc).stubs.strlenOff = vex_a64_pos(b);
    {
        vex_a64_mov_reg(b, 9u, 0u);
        u32 doneBr = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        u32 loopTop = vex_a64_pos(b);
        vex_a64_ldrb(b, 10u, 9u, 0u);
        u32 endBr = vex_a64_pos(b);
        vex_a64_cbz(b, 10u, 0);
        vex_a64_add_imm(b, 9u, 9u, 1u);
        vex_a64_b(b, (i32) loopTop - (i32) vex_a64_pos(b));
        u32 endLbl = vex_a64_pos(b);
        vex_a64_sub_reg(b, 0u, 9u, 0u);
        vex_a64_ret(b);
        vex_a64_patch_cbz(b, doneBr, vex_a64_pos(b));
        vex_a64_movz(b, 0u, 0u, 0u);
        vex_a64_ret(b);
        vex_a64_patch_cbz(b, endBr, endLbl);
    }

    (*mc).stubs.streqOff = vex_a64_pos(b);
    {
        vex_a64_cmp_reg(b, 1u, 3u);
        u32 lenNeqBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_cmp_reg(b, 0u, 2u);
        u32 samePtrBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_EQ, 0);
        u32 nullABr = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        u32 nullBBr = vex_a64_pos(b);
        vex_a64_cbz(b, 2u, 0);
        u32 emptyBr = vex_a64_pos(b);
        vex_a64_cbz(b, 1u, 0);
        u32 loopTop = vex_a64_pos(b);
        vex_a64_ldrb(b, 9u, 0u, 0u);
        vex_a64_ldrb(b, 10u, 2u, 0u);
        vex_a64_cmp_reg(b, 9u, 10u);
        u32 neqBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_add_imm(b, 0u, 0u, 1u);
        vex_a64_add_imm(b, 2u, 2u, 1u);
        vex_a64_sub_imm(b, 1u, 1u, 1u);
        vex_a64_cbnz(b, 1u, (i32) loopTop - (i32) vex_a64_pos(b));
        u32 trueLbl = vex_a64_pos(b);
        vex_a64_patch_cbz(b, emptyBr, trueLbl);
        vex_a64_patch_bcond(b, samePtrBr, trueLbl);
        vex_a64_movz(b, 0u, 1u, 0u);
        vex_a64_ret(b);
        u32 falseLbl = vex_a64_pos(b);
        vex_a64_patch_bcond(b, lenNeqBr, falseLbl);
        vex_a64_patch_cbz(b, nullABr, falseLbl);
        vex_a64_patch_cbz(b, nullBBr, falseLbl);
        vex_a64_patch_bcond(b, neqBr, falseLbl);
        vex_a64_movz(b, 0u, 0u, 0u);
        vex_a64_ret(b);
    }

    (*mc).stubs.allocOff = vex_a64_pos(b);
    {
        vex_a64_movz(b, 9u, 8192u, 0u);
        vex_a64_cmp_reg(b, 0u, 9u);
        u32 largeBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HI, 0);
        vex_a64_movz(b, 9u, 16u, 0u);
        vex_a64_movz(b, 10u, 32u, 0u);
        u32 scLoop = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 9u, 0u);
        u32 scDone = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_add_reg(b, 9u, 9u, 9u);
        vex_a64_add_imm(b, 10u, 10u, 8u);
        vex_a64_b(b, (i32) scLoop - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, scDone, vex_a64_pos(b));
        vex_m_emit_adrp_data(mc, b, 11u, 0u);
        vex_a64_add_imm(b, 17u, 11u, 16u);
        vex_m_emit_spin_lock(b, 17u, 15u, 16u);
        vex_a64_add_reg(b, 12u, 11u, 10u);
        vex_a64_ldr_x(b, 13u, 12u, 0u);
        u32 binMiss = vex_a64_pos(b);
        vex_a64_cbz(b, 13u, 0);
        vex_a64_ldr_x(b, 14u, 13u, 0u);
        vex_a64_str_x(b, 14u, 12u, 0u);
        vex_a64_mov_reg(b, 0u, 13u);
        vex_m_emit_spin_unlock(b, 17u);
        u32 toZeroBr = vex_a64_pos(b);
        vex_a64_b(b, 0);
        vex_a64_patch_cbz(b, binMiss, vex_a64_pos(b));
        vex_a64_ldr_x(b, 12u, 11u, 0u);
        vex_a64_ldr_x(b, 13u, 11u, 8u);
        vex_a64_add_imm(b, 14u, 9u, 16u);
        vex_a64_add_reg(b, 15u, 12u, 14u);
        vex_a64_cmp_reg(b, 15u, 13u);
        u32 oomBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HI, 0);
        vex_a64_str_x(b, 9u, 12u, 0u);
        vex_a64_str_x(b, 10u, 12u, 8u);
        vex_a64_add_imm(b, 0u, 12u, 16u);
        vex_a64_str_x(b, 15u, 11u, 0u);
        vex_m_emit_spin_unlock(b, 17u);
        vex_a64_patch_b(b, toZeroBr, vex_a64_pos(b));
        vex_a64_mov_reg(b, 12u, 0u);
        u32 zLoop = vex_a64_pos(b);
        vex_a64_stp_off(b, 31u, 31u, 12u, 0);
        vex_a64_add_imm(b, 12u, 12u, 16u);
        vex_a64_sub_imm(b, 9u, 9u, 16u);
        vex_a64_cbnz(b, 9u, (i32) zLoop - (i32) vex_a64_pos(b));
        vex_a64_ret(b);
        vex_a64_patch_bcond(b, oomBr, vex_a64_pos(b));
        vex_a64_sub_sp(b, 80u, 16u);
        vex_a64_stp_off(b, 1u, 2u, 31u, 0);
        vex_a64_stp_off(b, 3u, 4u, 31u, 16);
        vex_a64_stp_off(b, 5u, 9u, 31u, 32);
        vex_a64_stp_off(b, 10u, 11u, 31u, 48);
        vex_a64_str_x(b, 14u, 31u, 64u);
        vex_a64_movz(b, 0u, 0u, 0u);
        vex_a64_mov_imm64(b, 1u, 16ULL * 1024ULL);
        vex_a64_movz(b, 2u, 3u, 0u);
        vex_a64_movz(b, 3u, 0x1002u, 0u);
        vex_a64_mov_imm64(b, 4u, ~0ULL);
        vex_a64_movz(b, 5u, 0u, 0u);
        vex_a64_movz(b, 16u, 197u, 0u);
        vex_a64_svc(b, 0x80u);
        u32 slabMmapFailBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_ldr_x(b, 14u, 31u, 64u);
        vex_a64_ldp_off(b, 10u, 11u, 31u, 48);
        vex_a64_ldp_off(b, 5u, 9u, 31u, 32);
        vex_a64_ldp_off(b, 3u, 4u, 31u, 16);
        vex_a64_ldp_off(b, 1u, 2u, 31u, 0);
        vex_a64_add_sp(b, 80u, 16u);
        vex_a64_mov_imm64(b, 12u, 16ULL * 1024ULL);
        vex_a64_add_reg(b, 13u, 0u, 12u);
        vex_a64_str_x(b, 13u, 11u, 8u);
        vex_a64_mov_reg(b, 12u, 0u);
        vex_a64_add_reg(b, 15u, 12u, 14u);
        vex_a64_str_x(b, 9u, 12u, 0u);
        vex_a64_str_x(b, 10u, 12u, 8u);
        vex_a64_add_imm(b, 0u, 12u, 16u);
        vex_a64_str_x(b, 15u, 11u, 0u);
        vex_a64_add_imm(b, 17u, 11u, 16u);
        vex_m_emit_spin_unlock(b, 17u);
        vex_a64_ret(b);
        vex_a64_patch_bcond(b, largeBr, vex_a64_pos(b));
        vex_a64_sub_sp(b, 64u, 16u);
        vex_a64_stp_off(b, 1u, 2u, 31u, 0);
        vex_a64_stp_off(b, 3u, 4u, 31u, 16);
        vex_a64_str_x(b, 5u, 31u, 32u);
        vex_a64_mov_imm64(b, 10u, 16399ULL);
        vex_a64_add_reg(b, 1u, 0u, 10u);
        vex_a64_mov_imm64(b, 10u, ~16383ULL);
        vex_a64_and_reg(b, 1u, 1u, 10u);
        vex_a64_str_x(b, 1u, 31u, 48u);
        vex_a64_movz(b, 0u, 0u, 0u);
        vex_a64_movz(b, 2u, 3u, 0u);
        vex_a64_movz(b, 3u, 0x1002u, 0u);
        vex_a64_mov_imm64(b, 4u, ~0ULL);
        vex_a64_movz(b, 5u, 0u, 0u);
        vex_a64_movz(b, 16u, 197u, 0u);
        vex_a64_svc(b, 0x80u);
        u32 largeMmapFailBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_ldr_x(b, 12u, 31u, 48u);
        vex_a64_ldr_x(b, 5u, 31u, 32u);
        vex_a64_ldp_off(b, 3u, 4u, 31u, 16);
        vex_a64_ldp_off(b, 1u, 2u, 31u, 0);
        vex_a64_add_sp(b, 64u, 16u);
        vex_a64_sub_imm(b, 12u, 12u, 16u);
        vex_a64_str_x(b, 12u, 0u, 0u);
        vex_a64_str_x(b, 31u, 0u, 8u);
        vex_a64_add_imm(b, 0u, 0u, 16u);
        vex_a64_ret(b);
        vex_a64_patch_bcond(b, slabMmapFailBr, vex_a64_pos(b));
        vex_a64_ldr_x(b, 11u, 31u, 56u);
        vex_a64_add_imm(b, 17u, 11u, 16u);
        vex_m_emit_spin_unlock(b, 17u);
        vex_a64_add_sp(b, 80u, 16u);
        vex_m_emit_bl_stub(mc, b, 10u);
        vex_a64_patch_bcond(b, largeMmapFailBr, vex_a64_pos(b));
        vex_a64_add_sp(b, 64u, 16u);
        vex_m_emit_bl_stub(mc, b, 10u);
    }

    (*mc).stubs.freeOff = vex_a64_pos(b);
    {
        u32 nullBr = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        vex_a64_sub_imm(b, 9u, 0u, 16u);
        vex_a64_ldr_x(b, 10u, 9u, 0u);
        vex_a64_ldr_x(b, 14u, 9u, 8u);
        u32 directMunmapBr = vex_a64_pos(b);
        vex_a64_cbz(b, 14u, 0);
        vex_a64_add_reg(b, 11u, 0u, 10u);
        vex_m_emit_adrp_data(mc, b, 12u, 0u);
        vex_a64_add_imm(b, 17u, 12u, 16u);
        vex_m_emit_spin_lock(b, 17u, 15u, 16u);
        vex_a64_ldr_x(b, 13u, 12u, 0u);
        vex_a64_cmp_reg(b, 11u, 13u);
        u32 nonLifoBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_str_x(b, 9u, 12u, 0u);
        vex_m_emit_spin_unlock(b, 17u);
        vex_a64_ret(b);
        vex_a64_patch_bcond(b, nonLifoBr, vex_a64_pos(b));
        vex_a64_add_reg(b, 15u, 12u, 14u);
        vex_a64_ldr_x(b, 13u, 15u, 0u);
        vex_a64_str_x(b, 13u, 0u, 0u);
        vex_a64_str_x(b, 0u, 15u, 0u);
        vex_m_emit_spin_unlock(b, 17u);
        vex_a64_ret(b);
        vex_a64_patch_cbz(b, directMunmapBr, vex_a64_pos(b));
        vex_a64_sub_sp(b, 16u, 16u);
        vex_a64_str_x(b, 1u, 31u, 0u);
        vex_a64_mov_reg(b, 0u, 9u);
        vex_a64_add_imm(b, 1u, 10u, 16u);
        vex_a64_movz(b, 16u, 73u, 0u);
        vex_a64_svc(b, 0x80u);
        vex_a64_ldr_x(b, 1u, 31u, 0u);
        vex_a64_add_sp(b, 16u, 16u);
        vex_a64_patch_cbz(b, nullBr, vex_a64_pos(b));
        vex_a64_ret(b);
    }

    (*mc).stubs.nanosOff = vex_a64_pos(b);
    {
        vex_a64_mrs_cntvct(b, 9u);
        vex_a64_mrs_cntfrq(b, 10u);
        vex_a64_mov_imm64(b, 11u, 1000000000ULL);
        vex_a64_udiv(b, 12u, 9u, 10u);
        vex_a64_msub(b, 13u, 12u, 10u, 9u);
        vex_a64_mul(b, 12u, 12u, 11u);
        vex_a64_mul(b, 13u, 13u, 11u);
        vex_a64_udiv(b, 13u, 13u, 10u);
        vex_a64_add_reg(b, 0u, 12u, 13u);
        vex_a64_ret(b);
    }

    (*mc).stubs.writeCstrOff = vex_a64_pos(b);
    {
        u32 emptyLenBr = vex_a64_pos(b);
        vex_a64_cbz(b, 1u, 0);
        u32 nullPtrBr = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        vex_a64_mov_reg(b, 2u, 1u);
        vex_a64_mov_reg(b, 1u, 0u);
        vex_a64_movz(b, 0u, 1u, 0u);
        vex_a64_movz(b, 16u, 4u, 0u);
        vex_a64_svc(b, 0x80u);
        u32 doneLbl = vex_a64_pos(b);
        vex_a64_patch_cbz(b, emptyLenBr, doneLbl);
        vex_a64_patch_cbz(b, nullPtrBr, doneLbl);
        vex_a64_ret(b);
    }

    (*mc).stubs.writeU64Off = vex_a64_pos(b);
    {
        vex_a64_stp_pre(b, 29u, 30u, 31u, -48);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_add_imm(b, 9u, 31u, 47u);
        vex_a64_mov_reg(b, 10u, 9u);
        vex_a64_movz(b, 11u, 10u, 0u);
        u32 nzBr = vex_a64_pos(b);
        vex_a64_cbnz(b, 0u, 0);
        vex_a64_sub_imm(b, 9u, 9u, 1u);
        vex_a64_movz(b, 12u, (u16) '0', 0u);
        vex_a64_strb(b, 12u, 9u, 0u);
        u32 wrBr = vex_a64_pos(b);
        vex_a64_b(b, 0);
        u32 loopLbl = vex_a64_pos(b);
        vex_a64_patch_cbz(b, nzBr, loopLbl);
        vex_a64_udiv(b, 12u, 0u, 11u);
        vex_a64_msub(b, 13u, 12u, 11u, 0u);
        vex_a64_add_imm(b, 13u, 13u, (u32) '0');
        vex_a64_sub_imm(b, 9u, 9u, 1u);
        vex_a64_strb(b, 13u, 9u, 0u);
        vex_a64_mov_reg(b, 0u, 12u);
        vex_a64_cbnz(b, 0u, (i32) loopLbl - (i32) vex_a64_pos(b));
        vex_a64_patch_b(b, wrBr, vex_a64_pos(b));
        vex_a64_mov_reg(b, 1u, 9u);
        vex_a64_sub_reg(b, 2u, 10u, 9u);
        vex_a64_movz(b, 0u, 1u, 0u);
        vex_a64_movz(b, 16u, 4u, 0u);
        vex_a64_svc(b, 0x80u);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 48);
        vex_a64_ret(b);
    }

    (*mc).stubs.writeI64Off = vex_a64_pos(b);
    {
        vex_a64_stp_pre(b, 29u, 30u, 31u, -32);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_cmp_imm(b, 0u, 0u);
        u32 posBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_GE, 0);
        vex_a64_neg(b, 9u, 0u);
        vex_a64_str_x(b, 9u, 31u, 16u);
        vex_a64_movz(b, 10u, (u16) '-', 0u);
        vex_a64_strb(b, 10u, 31u, 24u);
        vex_a64_add_imm(b, 1u, 31u, 24u);
        vex_a64_movz(b, 2u, 1u, 0u);
        vex_a64_movz(b, 0u, 1u, 0u);
        vex_a64_movz(b, 16u, 4u, 0u);
        vex_a64_svc(b, 0x80u);
        vex_a64_ldr_x(b, 0u, 31u, 16u);
        vex_a64_patch_bcond(b, posBr, vex_a64_pos(b));
        vex_m_emit_bl_stub(mc, b, 6u);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 32);
        vex_a64_ret(b);
    }

    (*mc).stubs.writeBoolOff = vex_a64_pos(b);
    {
        vex_a64_stp_pre(b, 29u, 30u, 31u, -16);
        vex_a64_mov_sp(b, 29u, 31u);
        u32 fBr = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        vex_m_emit_adrp_str(mc, b, 0u, (*mc).trueStrIdx);
        vex_a64_movz(b, 1u, 4u, 0u);
        u32 goBr = vex_a64_pos(b);
        vex_a64_b(b, 0);
        vex_a64_patch_cbz(b, fBr, vex_a64_pos(b));
        vex_m_emit_adrp_str(mc, b, 0u, (*mc).falseStrIdx);
        vex_a64_movz(b, 1u, 5u, 0u);
        vex_a64_patch_b(b, goBr, vex_a64_pos(b));
        vex_m_emit_bl_stub(mc, b, 5u);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 16);
        vex_a64_ret(b);
    }

    (*mc).stubs.writeNlOff = vex_a64_pos(b);
    {
        vex_m_emit_adrp_str(mc, b, 1u, (*mc).nlStrIdx);
        vex_a64_movz(b, 0u, 1u, 0u);
        vex_a64_movz(b, 2u, 1u, 0u);
        vex_a64_movz(b, 16u, 4u, 0u);
        vex_a64_svc(b, 0x80u);
        vex_a64_ret(b);
    }

    (*mc).stubs.trapOff = vex_a64_pos(b);
    {
        vex_m_emit_adrp_str(mc, b, 1u, (*mc).trapStrIdx);
        vex_a64_movz(b, 0u, 2u, 0u);
        vex_a64_movz(b, 2u, (*mc).strs[(*mc).trapStrIdx].len, 0u);
        vex_a64_movz(b, 16u, 4u, 0u);
        vex_a64_svc(b, 0x80u);
        vex_a64_movz(b, 0u, 1u, 0u);
        vex_a64_movz(b, 16u, 1u, 0u);
        vex_a64_svc(b, 0x80u);
    }

    (*mc).stubs.writeF64Off = vex_a64_pos(b);
    {
        vex_a64_stp_pre(b, 29u, 30u, 31u, -48);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_fmov_d_x(b, 0u, 0u);
        vex_a64_cmp_imm(b, 0u, 0u);
        u32 posBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_GE, 0);
        vex_a64_fneg_d(b, 0u, 0u);
        vex_a64_str_d(b, 0u, 31u, 24u);
        vex_a64_movz(b, 10u, (u16) '-', 0u);
        vex_a64_strb(b, 10u, 31u, 32u);
        vex_a64_add_imm(b, 1u, 31u, 32u);
        vex_a64_movz(b, 2u, 1u, 0u);
        vex_a64_movz(b, 0u, 1u, 0u);
        vex_a64_movz(b, 16u, 4u, 0u);
        vex_a64_svc(b, 0x80u);
        vex_a64_ldr_d(b, 0u, 31u, 24u);
        vex_a64_patch_bcond(b, posBr, vex_a64_pos(b));
        vex_a64_str_d(b, 0u, 31u, 24u);
        vex_a64_fcvtzu_x_d(b, 0u, 0u);
        vex_a64_str_x(b, 0u, 31u, 16u);
        vex_m_emit_bl_stub(mc, b, 6u);
        vex_m_emit_adrp_str(mc, b, 1u, (*mc).dotStrIdx);
        vex_a64_movz(b, 0u, 1u, 0u);
        vex_a64_movz(b, 2u, 1u, 0u);
        vex_a64_movz(b, 16u, 4u, 0u);
        vex_a64_svc(b, 0x80u);
        vex_a64_ldr_d(b, 0u, 31u, 24u);
        vex_a64_ldr_x(b, 9u, 31u, 16u);
        vex_a64_ucvtf_d_x(b, 1u, 9u);
        vex_a64_fsub_d(b, 0u, 0u, 1u);
        vex_a64_mov_imm64(b, 10u, 0x412E848000000000ULL);
        vex_a64_fmov_d_x(b, 1u, 10u);
        vex_a64_fmul_d(b, 0u, 0u, 1u);
        vex_a64_mov_imm64(b, 10u, 0x3FE0000000000000ULL);
        vex_a64_fmov_d_x(b, 1u, 10u);
        vex_a64_fadd_d(b, 0u, 0u, 1u);
        vex_a64_fcvtzu_x_d(b, 0u, 0u);
        vex_a64_mov_imm64(b, 10u, 999999ULL);
        vex_a64_cmp_reg(b, 0u, 10u);
        u32 clampBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_LS, 0);
        vex_a64_mov_reg(b, 0u, 10u);
        vex_a64_patch_bcond(b, clampBr, vex_a64_pos(b));
        vex_a64_add_imm(b, 9u, 31u, 38u);
        vex_a64_movz(b, 11u, 10u, 0u);
        vex_a64_movz(b, 14u, 6u, 0u);
        u32 fracLoop = vex_a64_pos(b);
        vex_a64_udiv(b, 12u, 0u, 11u);
        vex_a64_msub(b, 13u, 12u, 11u, 0u);
        vex_a64_add_imm(b, 13u, 13u, (u32) '0');
        vex_a64_sub_imm(b, 9u, 9u, 1u);
        vex_a64_strb(b, 13u, 9u, 0u);
        vex_a64_mov_reg(b, 0u, 12u);
        vex_a64_sub_imm(b, 14u, 14u, 1u);
        vex_a64_cbnz(b, 14u, (i32) fracLoop - (i32) vex_a64_pos(b));
        vex_a64_movz(b, 2u, 6u, 0u);
        u32 trimLoop = vex_a64_pos(b);
        vex_a64_cmp_imm(b, 2u, 1u);
        u32 trimDone1 = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_LS, 0);
        vex_a64_sub_imm(b, 12u, 2u, 1u);
        vex_a64_ldrb_reg(b, 13u, 9u, 12u);
        vex_a64_cmp_imm(b, 13u, (u32) '0');
        u32 trimDone2 = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_sub_imm(b, 2u, 2u, 1u);
        vex_a64_b(b, (i32) trimLoop - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, trimDone1, vex_a64_pos(b));
        vex_a64_patch_bcond(b, trimDone2, vex_a64_pos(b));
        vex_a64_mov_reg(b, 1u, 9u);
        vex_a64_movz(b, 0u, 1u, 0u);
        vex_a64_movz(b, 16u, 4u, 0u);
        vex_a64_svc(b, 0x80u);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 48);
        vex_a64_ret(b);
    }

    (*mc).stubs.fix64DivOff = vex_a64_pos(b);
    {
        u32 okDiv = vex_a64_pos(b);
        vex_a64_cbnz(b, 1u, 0);
        vex_m_emit_bl_stub(mc, b, 10u);
        vex_a64_patch_cbz(b, okDiv, vex_a64_pos(b));
        vex_a64_eor_reg(b, 2u, 0u, 1u);
        vex_a64_cmp_imm(b, 0u, 0u);
        u32 posA = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_GE, 0);
        vex_a64_neg(b, 0u, 0u);
        vex_a64_patch_bcond(b, posA, vex_a64_pos(b));
        vex_a64_cmp_imm(b, 1u, 0u);
        u32 posB = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_GE, 0);
        vex_a64_neg(b, 1u, 1u);
        vex_a64_patch_bcond(b, posB, vex_a64_pos(b));
        vex_a64_lsr_imm(b, 3u, 0u, 32u);
        vex_a64_lsl_imm64(b, 4u, 0u, 32u);
        vex_a64_movz(b, 5u, 0u, 0u);
        vex_a64_movz(b, 6u, 64u, 0u);
        u32 divLoop = vex_a64_pos(b);
        vex_a64_lsr_imm(b, 7u, 4u, 63u);
        vex_a64_lsl_imm64(b, 3u, 3u, 1u);
        vex_a64_orr_reg(b, 3u, 3u, 7u);
        vex_a64_lsl_imm64(b, 4u, 4u, 1u);
        vex_a64_lsl_imm64(b, 5u, 5u, 1u);
        vex_a64_cmp_reg(b, 3u, 1u);
        u32 skipSub = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_LO, 0);
        vex_a64_sub_reg(b, 3u, 3u, 1u);
        vex_a64_add_imm(b, 5u, 5u, 1u);
        vex_a64_patch_bcond(b, skipSub, vex_a64_pos(b));
        vex_a64_sub_imm(b, 6u, 6u, 1u);
        vex_a64_cbnz(b, 6u, (i32) divLoop - (i32) vex_a64_pos(b));
        vex_a64_mov_reg(b, 0u, 5u);
        vex_a64_cmp_imm(b, 2u, 0u);
        u32 divRet = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_GE, 0);
        vex_a64_neg(b, 0u, 0u);
        vex_a64_patch_bcond(b, divRet, vex_a64_pos(b));
        vex_a64_ret(b);
    }

    (*mc).stubs.splitLineOff = vex_a64_pos(b);
    {
        vex_a64_stp_pre(b, 29u, 30u, 31u, -64);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_stp_off(b, 19u, 20u, 31u, 16);
        vex_a64_stp_off(b, 21u, 22u, 31u, 32);
        vex_a64_stp_off(b, 23u, 24u, 31u, 48);
        vex_a64_mov_reg(b, 19u, 0u);
        vex_a64_mov_reg(b, 20u, 1u);
        u32 emptyBr = vex_a64_pos(b);
        vex_a64_cbz(b, 20u, 0);
        vex_a64_movz(b, 21u, 1u, 0u);
        vex_a64_movz(b, 22u, 0u, 0u);
        u32 cntLoop = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 22u, 20u);
        u32 cntDone = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_ldrb_reg(b, 10u, 19u, 22u);
        vex_a64_cmp_imm(b, 10u, 10u);
        u32 cntNotNl = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_add_imm(b, 21u, 21u, 1u);
        vex_a64_patch_bcond(b, cntNotNl, vex_a64_pos(b));
        vex_a64_add_imm(b, 22u, 22u, 1u);
        vex_a64_b(b, (i32) cntLoop - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, cntDone, vex_a64_pos(b));
        vex_a64_lsl_imm64(b, 0u, 21u, 4u);
        vex_m_emit_bl_stub(mc, b, 2u);
        vex_a64_mov_reg(b, 23u, 0u);
        vex_a64_movz(b, 22u, 0u, 0u);
        vex_a64_movz(b, 24u, 0u, 0u);
        vex_a64_movz(b, 9u, 0u, 0u);
        u32 fillLoop = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 22u, 20u);
        u32 fillDone = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_ldrb_reg(b, 10u, 19u, 22u);
        vex_a64_cmp_imm(b, 10u, 10u);
        u32 fillNotNl = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_sub_reg(b, 11u, 22u, 24u);
        u32 noCr1 = vex_a64_pos(b);
        vex_a64_cbz(b, 11u, 0);
        vex_a64_sub_imm(b, 14u, 22u, 1u);
        vex_a64_ldrb_reg(b, 15u, 19u, 14u);
        vex_a64_cmp_imm(b, 15u, 13u);
        u32 noCr2 = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_sub_imm(b, 11u, 11u, 1u);
        vex_a64_patch_cbz(b, noCr1, vex_a64_pos(b));
        vex_a64_patch_bcond(b, noCr2, vex_a64_pos(b));
        vex_a64_add_reg(b, 12u, 19u, 24u);
        vex_a64_lsl_imm64(b, 13u, 9u, 4u);
        vex_a64_add_reg(b, 13u, 23u, 13u);
        vex_a64_stp_off(b, 12u, 11u, 13u, 0);
        vex_a64_add_imm(b, 9u, 9u, 1u);
        vex_a64_add_imm(b, 24u, 22u, 1u);
        vex_a64_patch_bcond(b, fillNotNl, vex_a64_pos(b));
        vex_a64_add_imm(b, 22u, 22u, 1u);
        vex_a64_b(b, (i32) fillLoop - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, fillDone, vex_a64_pos(b));
        vex_a64_sub_reg(b, 11u, 20u, 24u);
        u32 noCr3 = vex_a64_pos(b);
        vex_a64_cbz(b, 11u, 0);
        vex_a64_sub_imm(b, 14u, 20u, 1u);
        vex_a64_ldrb_reg(b, 15u, 19u, 14u);
        vex_a64_cmp_imm(b, 15u, 13u);
        u32 noCr4 = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_sub_imm(b, 11u, 11u, 1u);
        vex_a64_patch_cbz(b, noCr3, vex_a64_pos(b));
        vex_a64_patch_bcond(b, noCr4, vex_a64_pos(b));
        vex_a64_add_reg(b, 12u, 19u, 24u);
        vex_a64_lsl_imm64(b, 13u, 9u, 4u);
        vex_a64_add_reg(b, 13u, 23u, 13u);
        vex_a64_stp_off(b, 12u, 11u, 13u, 0);
        vex_a64_add_imm(b, 9u, 9u, 1u);
        vex_a64_mov_reg(b, 0u, 23u);
        vex_a64_mov_reg(b, 1u, 9u);
        u32 doneBr = vex_a64_pos(b);
        vex_a64_b(b, 0);
        vex_a64_patch_cbz(b, emptyBr, vex_a64_pos(b));
        vex_a64_movz(b, 0u, 0u, 0u);
        vex_a64_movz(b, 1u, 0u, 0u);
        vex_a64_patch_b(b, doneBr, vex_a64_pos(b));
        vex_a64_ldp_off(b, 19u, 20u, 31u, 16);
        vex_a64_ldp_off(b, 21u, 22u, 31u, 32);
        vex_a64_ldp_off(b, 23u, 24u, 31u, 48);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 64);
        vex_a64_ret(b);
    }

    (*mc).stubs.bitsToStrOff = vex_a64_pos(b);
    {
        vex_a64_stp_pre(b, 29u, 30u, 31u, -32);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_stp_off(b, 0u, 1u, 31u, 16);
        vex_a64_add_imm(b, 0u, 1u, 1u);
        vex_m_emit_bl_stub(mc, b, 2u);
        vex_a64_ldp_off(b, 9u, 1u, 31u, 16);
        vex_a64_movz(b, 10u, 0u, 0u);
        u32 bLoop = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 10u, 1u);
        u32 bDone = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_sub_reg(b, 11u, 1u, 10u);
        vex_a64_sub_imm(b, 11u, 11u, 1u);
        vex_a64_lsrv(b, 12u, 9u, 11u);
        vex_a64_movz(b, 13u, 1u, 0u);
        vex_a64_and_reg(b, 12u, 12u, 13u);
        vex_a64_add_imm(b, 12u, 12u, (u32) '0');
        vex_a64_strb_reg(b, 12u, 0u, 10u);
        vex_a64_add_imm(b, 10u, 10u, 1u);
        vex_a64_b(b, (i32) bLoop - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, bDone, vex_a64_pos(b));
        vex_a64_strb_reg(b, 31u, 0u, 1u);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 32);
        vex_a64_ret(b);
    }

    (*mc).stubs.u64ToStrOff = vex_a64_pos(b);
    {
        vex_a64_stp_pre(b, 29u, 30u, 31u, -64);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_add_imm(b, 9u, 31u, 47u);
        vex_a64_mov_reg(b, 10u, 9u);
        vex_a64_movz(b, 11u, 10u, 0u);
        u32 nzBr = vex_a64_pos(b);
        vex_a64_cbnz(b, 0u, 0);
        vex_a64_sub_imm(b, 9u, 9u, 1u);
        vex_a64_movz(b, 12u, (u16) '0', 0u);
        vex_a64_strb(b, 12u, 9u, 0u);
        u32 doneDigits = vex_a64_pos(b);
        vex_a64_b(b, 0);
        u32 loopLbl = vex_a64_pos(b);
        vex_a64_patch_cbz(b, nzBr, loopLbl);
        vex_a64_udiv(b, 12u, 0u, 11u);
        vex_a64_msub(b, 13u, 12u, 11u, 0u);
        vex_a64_add_imm(b, 13u, 13u, (u32) '0');
        vex_a64_sub_imm(b, 9u, 9u, 1u);
        vex_a64_strb(b, 13u, 9u, 0u);
        vex_a64_mov_reg(b, 0u, 12u);
        vex_a64_cbnz(b, 0u, (i32) loopLbl - (i32) vex_a64_pos(b));
        vex_a64_patch_b(b, doneDigits, vex_a64_pos(b));
        vex_a64_sub_reg(b, 11u, 10u, 9u);
        vex_a64_stp_off(b, 9u, 11u, 31u, 48);
        vex_a64_add_imm(b, 0u, 11u, 1u);
        vex_m_emit_bl_stub(mc, b, 2u);
        vex_a64_ldp_off(b, 9u, 1u, 31u, 48);
        vex_a64_movz(b, 12u, 0u, 0u);
        u32 cpLoop = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 12u, 1u);
        u32 cpDone = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_ldrb_reg(b, 13u, 9u, 12u);
        vex_a64_strb_reg(b, 13u, 0u, 12u);
        vex_a64_add_imm(b, 12u, 12u, 1u);
        vex_a64_b(b, (i32) cpLoop - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, cpDone, vex_a64_pos(b));
        vex_a64_strb_reg(b, 31u, 0u, 1u);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 64);
        vex_a64_ret(b);
    }

    (*mc).stubs.i64ToStrOff = vex_a64_pos(b);
    {
        vex_a64_stp_pre(b, 29u, 30u, 31u, -64);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_movz(b, 14u, 0u, 0u);
        vex_a64_cmp_imm(b, 0u, 0u);
        u32 posBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_GE, 0);
        vex_a64_neg(b, 0u, 0u);
        vex_a64_movz(b, 14u, 1u, 0u);
        vex_a64_patch_bcond(b, posBr, vex_a64_pos(b));
        vex_a64_add_imm(b, 9u, 31u, 47u);
        vex_a64_mov_reg(b, 10u, 9u);
        vex_a64_movz(b, 11u, 10u, 0u);
        u32 nzBr = vex_a64_pos(b);
        vex_a64_cbnz(b, 0u, 0);
        vex_a64_sub_imm(b, 9u, 9u, 1u);
        vex_a64_movz(b, 12u, (u16) '0', 0u);
        vex_a64_strb(b, 12u, 9u, 0u);
        u32 doneDigits = vex_a64_pos(b);
        vex_a64_b(b, 0);
        u32 loopLbl = vex_a64_pos(b);
        vex_a64_patch_cbz(b, nzBr, loopLbl);
        vex_a64_udiv(b, 12u, 0u, 11u);
        vex_a64_msub(b, 13u, 12u, 11u, 0u);
        vex_a64_add_imm(b, 13u, 13u, (u32) '0');
        vex_a64_sub_imm(b, 9u, 9u, 1u);
        vex_a64_strb(b, 13u, 9u, 0u);
        vex_a64_mov_reg(b, 0u, 12u);
        vex_a64_cbnz(b, 0u, (i32) loopLbl - (i32) vex_a64_pos(b));
        vex_a64_patch_b(b, doneDigits, vex_a64_pos(b));
        u32 noMinus = vex_a64_pos(b);
        vex_a64_cbz(b, 14u, 0);
        vex_a64_sub_imm(b, 9u, 9u, 1u);
        vex_a64_movz(b, 12u, (u16) '-', 0u);
        vex_a64_strb(b, 12u, 9u, 0u);
        vex_a64_patch_cbz(b, noMinus, vex_a64_pos(b));
        vex_a64_sub_reg(b, 11u, 10u, 9u);
        vex_a64_stp_off(b, 9u, 11u, 31u, 48);
        vex_a64_add_imm(b, 0u, 11u, 1u);
        vex_m_emit_bl_stub(mc, b, 2u);
        vex_a64_ldp_off(b, 9u, 1u, 31u, 48);
        vex_a64_movz(b, 12u, 0u, 0u);
        u32 cpLoop = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 12u, 1u);
        u32 cpDone = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_ldrb_reg(b, 13u, 9u, 12u);
        vex_a64_strb_reg(b, 13u, 0u, 12u);
        vex_a64_add_imm(b, 12u, 12u, 1u);
        vex_a64_b(b, (i32) cpLoop - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, cpDone, vex_a64_pos(b));
        vex_a64_strb_reg(b, 31u, 0u, 1u);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 64);
        vex_a64_ret(b);
    }

    (*mc).stubs.strAppendOff = vex_a64_pos(b);
    {
        u32 emptyPtrBr = vex_a64_pos(b);
        vex_a64_cbz(b, 2u, 0);
        u32 emptyLenBr = vex_a64_pos(b);
        vex_a64_cbz(b, 3u, 0);
        vex_a64_movz(b, 14u, 0u, 0u);
        u32 nullDstBr = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        vex_a64_movz(b, 9u, 15u, 0u);
        vex_a64_and_reg(b, 9u, 0u, 9u);
        u32 unalignedBr = vex_a64_pos(b);
        vex_a64_cbnz(b, 9u, 0);
        vex_a64_sub_imm(b, 9u, 0u, 16u);
        vex_a64_ldr_x(b, 10u, 9u, 0u);
        vex_a64_mov_imm64(b, 11u, VEX_STR_BUF_MAGIC);
        vex_a64_cmp_reg(b, 10u, 11u);
        u32 notOwnedBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_ldr_x(b, 14u, 9u, 8u);
        vex_a64_patch_cbz(b, nullDstBr, vex_a64_pos(b));
        vex_a64_patch_cbz(b, unalignedBr, vex_a64_pos(b));
        vex_a64_patch_bcond(b, notOwnedBr, vex_a64_pos(b));
        vex_a64_add_reg(b, 15u, 1u, 3u);
        vex_a64_cmp_reg(b, 14u, 15u);
        u32 needGrowBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_LO, 0);
        vex_a64_cmp_reg(b, 2u, 0u);
        u32 aliasGrowBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_EQ, 0);
        vex_a64_add_reg(b, 9u, 0u, 1u);
        vex_a64_movz(b, 10u, 0u, 0u);
        u32 fastCpLoop = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 10u, 3u);
        u32 fastCpDone = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_ldrb_reg(b, 11u, 2u, 10u);
        vex_a64_strb_reg(b, 11u, 9u, 10u);
        vex_a64_add_imm(b, 10u, 10u, 1u);
        vex_a64_b(b, (i32) fastCpLoop - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, fastCpDone, vex_a64_pos(b));
        vex_a64_strb_reg(b, 31u, 0u, 15u);
        vex_a64_mov_reg(b, 1u, 15u);
        vex_a64_patch_cbz(b, emptyPtrBr, vex_a64_pos(b));
        vex_a64_patch_cbz(b, emptyLenBr, vex_a64_pos(b));
        vex_a64_ret(b);
        vex_a64_patch_bcond(b, needGrowBr, vex_a64_pos(b));
        vex_a64_patch_bcond(b, aliasGrowBr, vex_a64_pos(b));
        vex_a64_mov_reg(b, 12u, 14u);
        u32 hasCapBr = vex_a64_pos(b);
        vex_a64_cbnz(b, 12u, 0);
        vex_a64_movz(b, 12u, 16u, 0u);
        vex_a64_patch_cbz(b, hasCapBr, vex_a64_pos(b));
        u32 capLoop = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 12u, 15u);
        u32 capDone = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_add_reg(b, 12u, 12u, 12u);
        vex_a64_b(b, (i32) capLoop - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, capDone, vex_a64_pos(b));
        vex_a64_stp_pre(b, 29u, 30u, 31u, -80);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_stp_off(b, 0u, 1u, 31u, 16);
        vex_a64_stp_off(b, 2u, 3u, 31u, 32);
        vex_a64_stp_off(b, 14u, 15u, 31u, 48);
        vex_a64_str_x(b, 12u, 31u, 64u);
        vex_a64_add_imm(b, 0u, 12u, 17u);
        vex_m_emit_bl_stub(mc, b, 2u);
        vex_a64_ldr_x(b, 12u, 31u, 64u);
        vex_a64_ldp_off(b, 14u, 15u, 31u, 48);
        vex_a64_ldp_off(b, 2u, 3u, 31u, 32);
        vex_a64_ldp_off(b, 9u, 10u, 31u, 16);
        vex_a64_mov_imm64(b, 11u, VEX_STR_BUF_MAGIC);
        vex_a64_str_x(b, 11u, 0u, 0u);
        vex_a64_str_x(b, 12u, 0u, 8u);
        vex_a64_add_imm(b, 0u, 0u, 16u);
        u32 skipOldPtr = vex_a64_pos(b);
        vex_a64_cbz(b, 9u, 0);
        vex_a64_movz(b, 11u, 0u, 0u);
        u32 oldCpLoop = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 11u, 10u);
        u32 oldCpDone = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_ldrb_reg(b, 13u, 9u, 11u);
        vex_a64_strb_reg(b, 13u, 0u, 11u);
        vex_a64_add_imm(b, 11u, 11u, 1u);
        vex_a64_b(b, (i32) oldCpLoop - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, oldCpDone, vex_a64_pos(b));
        vex_a64_patch_cbz(b, skipOldPtr, vex_a64_pos(b));
        vex_a64_add_reg(b, 12u, 0u, 10u);
        vex_a64_movz(b, 11u, 0u, 0u);
        u32 addCpLoop = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 11u, 3u);
        u32 addCpDone = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_ldrb_reg(b, 13u, 2u, 11u);
        vex_a64_strb_reg(b, 13u, 12u, 11u);
        vex_a64_add_imm(b, 11u, 11u, 1u);
        vex_a64_b(b, (i32) addCpLoop - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, addCpDone, vex_a64_pos(b));
        vex_a64_strb_reg(b, 31u, 0u, 15u);
        u32 noOldFree = vex_a64_pos(b);
        vex_a64_cbz(b, 14u, 0);
        vex_a64_sub_imm(b, 9u, 9u, 16u);
        vex_a64_str_x(b, 31u, 9u, 0u);
        vex_a64_stp_off(b, 0u, 15u, 31u, 16);
        vex_a64_mov_reg(b, 0u, 9u);
        vex_m_emit_bl_stub(mc, b, 3u);
        vex_a64_ldp_off(b, 0u, 15u, 31u, 16);
        vex_a64_patch_cbz(b, noOldFree, vex_a64_pos(b));
        vex_a64_mov_reg(b, 1u, 15u);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 80);
        vex_a64_ret(b);
    }

    (*mc).stubs.strReserveOff = vex_a64_pos(b);
    {
        vex_a64_movz(b, 14u, 0u, 0u);
        u32 nullDstBr = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        vex_a64_movz(b, 9u, 15u, 0u);
        vex_a64_and_reg(b, 9u, 0u, 9u);
        u32 unalignedBr = vex_a64_pos(b);
        vex_a64_cbnz(b, 9u, 0);
        vex_a64_sub_imm(b, 9u, 0u, 16u);
        vex_a64_ldr_x(b, 10u, 9u, 0u);
        vex_a64_mov_imm64(b, 11u, VEX_STR_BUF_MAGIC);
        vex_a64_cmp_reg(b, 10u, 11u);
        u32 notOwnedBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_ldr_x(b, 14u, 9u, 8u);
        vex_a64_patch_cbz(b, nullDstBr, vex_a64_pos(b));
        vex_a64_patch_cbz(b, unalignedBr, vex_a64_pos(b));
        vex_a64_patch_bcond(b, notOwnedBr, vex_a64_pos(b));
        vex_a64_mov_reg(b, 15u, 2u);
        vex_a64_cmp_reg(b, 15u, 1u);
        u32 tgtGeLen = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_mov_reg(b, 15u, 1u);
        vex_a64_patch_bcond(b, tgtGeLen, vex_a64_pos(b));
        u32 mustAllocBr = vex_a64_pos(b);
        vex_a64_cbz(b, 14u, 0);
        vex_a64_cmp_reg(b, 14u, 15u);
        u32 tooSmallBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_LO, 0);
        vex_a64_ret(b);
        vex_a64_patch_cbz(b, mustAllocBr, vex_a64_pos(b));
        vex_a64_patch_bcond(b, tooSmallBr, vex_a64_pos(b));
        vex_a64_movz(b, 12u, 16u, 0u);
        u32 rCapLoop = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 12u, 15u);
        u32 rCapDone = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_add_reg(b, 12u, 12u, 12u);
        vex_a64_b(b, (i32) rCapLoop - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, rCapDone, vex_a64_pos(b));
        vex_a64_stp_pre(b, 29u, 30u, 31u, -64);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_stp_off(b, 0u, 1u, 31u, 16);
        vex_a64_stp_off(b, 14u, 12u, 31u, 32);
        vex_a64_add_imm(b, 0u, 12u, 17u);
        vex_m_emit_bl_stub(mc, b, 2u);
        vex_a64_ldp_off(b, 14u, 12u, 31u, 32);
        vex_a64_ldp_off(b, 9u, 10u, 31u, 16);
        vex_a64_mov_imm64(b, 11u, VEX_STR_BUF_MAGIC);
        vex_a64_str_x(b, 11u, 0u, 0u);
        vex_a64_str_x(b, 12u, 0u, 8u);
        vex_a64_add_imm(b, 0u, 0u, 16u);
        u32 rSkipOld = vex_a64_pos(b);
        vex_a64_cbz(b, 9u, 0);
        vex_a64_movz(b, 11u, 0u, 0u);
        u32 rOldLoop = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 11u, 10u);
        u32 rOldDone = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_ldrb_reg(b, 13u, 9u, 11u);
        vex_a64_strb_reg(b, 13u, 0u, 11u);
        vex_a64_add_imm(b, 11u, 11u, 1u);
        vex_a64_b(b, (i32) rOldLoop - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, rOldDone, vex_a64_pos(b));
        vex_a64_patch_cbz(b, rSkipOld, vex_a64_pos(b));
        vex_a64_strb_reg(b, 31u, 0u, 10u);
        u32 rNoFree = vex_a64_pos(b);
        vex_a64_cbz(b, 14u, 0);
        vex_a64_sub_imm(b, 9u, 9u, 16u);
        vex_a64_str_x(b, 31u, 9u, 0u);
        vex_a64_stp_off(b, 0u, 10u, 31u, 16);
        vex_a64_mov_reg(b, 0u, 9u);
        vex_m_emit_bl_stub(mc, b, 3u);
        vex_a64_ldp_off(b, 0u, 10u, 31u, 16);
        vex_a64_patch_cbz(b, rNoFree, vex_a64_pos(b));
        vex_a64_mov_reg(b, 1u, 10u);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 64);
        vex_a64_ret(b);
    }

    (*mc).stubs.strDeconOff = vex_a64_pos(b);
    {
        u32 nullBr = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        vex_a64_movz(b, 9u, 15u, 0u);
        vex_a64_and_reg(b, 9u, 0u, 9u);
        u32 unalignedBr = vex_a64_pos(b);
        vex_a64_cbnz(b, 9u, 0);
        vex_a64_sub_imm(b, 9u, 0u, 16u);
        vex_a64_ldr_x(b, 10u, 9u, 0u);
        vex_a64_mov_imm64(b, 11u, VEX_STR_BUF_MAGIC);
        vex_a64_cmp_reg(b, 10u, 11u);
        u32 notOwnedBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_str_x(b, 31u, 9u, 0u);
        vex_a64_stp_pre(b, 29u, 30u, 31u, -16);
        vex_a64_mov_reg(b, 0u, 9u);
        vex_m_emit_bl_stub(mc, b, 3u);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 16);
        vex_a64_patch_cbz(b, nullBr, vex_a64_pos(b));
        vex_a64_patch_cbz(b, unalignedBr, vex_a64_pos(b));
        vex_a64_patch_bcond(b, notOwnedBr, vex_a64_pos(b));
        vex_a64_ret(b);
    }

    {
        (*mc).stubs.classFindOff = vex_a64_pos(b);
        u32 zeroBr = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        vex_m_emit_adrp_reflect(mc, b, 9u, 0u);
        vex_a64_ldr_w(b, 10u, 9u, 0u);
        vex_a64_add_imm(b, 11u, 9u, 16u);
        u32 loopPos = vex_a64_pos(b);
        u32 endBr = vex_a64_pos(b);
        vex_a64_cbz(b, 10u, 0);
        vex_a64_ldr_x(b, 12u, 11u, 0u);
        vex_a64_cmp_reg(b, 12u, 0u);
        u32 hitBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_EQ, 0);
        vex_a64_add_imm(b, 11u, 11u, 64u);
        vex_a64_sub_imm(b, 10u, 10u, 1u);
        vex_a64_b(b, (i32) loopPos - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, hitBr, vex_a64_pos(b));
        vex_a64_mov_reg(b, 0u, 11u);
        vex_a64_ret(b);
        vex_a64_patch_cbz(b, zeroBr, vex_a64_pos(b));
        vex_a64_patch_cbz(b, endBr, vex_a64_pos(b));
        vex_a64_movz(b, 0u, 0u, 0u);
        vex_a64_ret(b);
    }

    {
        (*mc).stubs.classIsInstOff = vex_a64_pos(b);
        vex_a64_stp_pre(b, 29u, 30u, 31u, -48);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_stp_off(b, 19u, 20u, 31u, 16);
        vex_a64_stp_off(b, 21u, 22u, 31u, 32);
        u32 z0Br = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        u32 z1Br = vex_a64_pos(b);
        vex_a64_cbz(b, 1u, 0);
        vex_a64_mov_reg(b, 19u, 0u);
        vex_a64_mov_reg(b, 20u, 1u);
        vex_a64_movz(b, 21u, 16u, 0u);
        u32 walkPos = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 19u, 20u);
        u32 hitBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_EQ, 0);
        u32 limBr = vex_a64_pos(b);
        vex_a64_cbz(b, 21u, 0);
        vex_a64_sub_imm(b, 21u, 21u, 1u);
        vex_a64_mov_reg(b, 0u, 19u);
        vex_m_emit_bl_stub(mc, b, 20u);
        u32 missBr = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        vex_a64_ldr_x(b, 19u, 0u, 16u);
        u32 rootBr = vex_a64_pos(b);
        vex_a64_cbz(b, 19u, 0);
        vex_a64_b(b, (i32) walkPos - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, hitBr, vex_a64_pos(b));
        vex_a64_movz(b, 0u, 1u, 0u);
        u32 doneBr = vex_a64_pos(b);
        vex_a64_b(b, 0);
        vex_a64_patch_cbz(b, z0Br, vex_a64_pos(b));
        vex_a64_patch_cbz(b, z1Br, vex_a64_pos(b));
        vex_a64_patch_cbz(b, limBr, vex_a64_pos(b));
        vex_a64_patch_cbz(b, missBr, vex_a64_pos(b));
        vex_a64_patch_cbz(b, rootBr, vex_a64_pos(b));
        vex_a64_movz(b, 0u, 0u, 0u);
        vex_a64_patch_b(b, doneBr, vex_a64_pos(b));
        vex_a64_ldp_off(b, 19u, 20u, 31u, 16);
        vex_a64_ldp_off(b, 21u, 22u, 31u, 32);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 48);
        vex_a64_ret(b);
    }

    {
        (*mc).stubs.classFieldsOff = vex_a64_pos(b);
        vex_a64_stp_pre(b, 29u, 30u, 31u, -64);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_stp_off(b, 19u, 20u, 31u, 16);
        vex_a64_stp_off(b, 21u, 22u, 31u, 32);
        vex_a64_stp_off(b, 23u, 24u, 31u, 48);
        u32 nullBr = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        vex_a64_mov_reg(b, 19u, 0u);
        vex_a64_ldr_w(b, 20u, 19u, 36u);
        u32 emptyBr = vex_a64_pos(b);
        vex_a64_cbz(b, 20u, 0);
        vex_a64_ldr_w(b, 21u, 19u, 32u);
        vex_a64_lsl_imm64(b, 0u, 20u, 6u);
        vex_m_emit_bl_stub(mc, b, 2u);
        vex_a64_mov_reg(b, 22u, 0u);
        vex_m_emit_adrp_reflect(mc, b, 9u, 0u);
        vex_a64_ldr_w(b, 10u, 9u, 4u);
        vex_a64_add_reg(b, 23u, 9u, 10u);
        vex_a64_lsl_imm64(b, 11u, 21u, 5u);
        vex_a64_add_reg(b, 23u, 23u, 11u);
        vex_m_emit_adrp_str(mc, b, 24u, 0u);
        vex_a64_movz(b, 12u, 0u, 0u);
        vex_a64_lsl_imm64(b, 13u, 20u, 4u);
        vex_a64_mov_imm64(b, 14u, vex_m_coexist_type_tag("Field"));
        u32 loopPos = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 12u, 20u);
        u32 doneBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_GE, 0);
        vex_a64_lsl_imm64(b, 15u, 12u, 4u);
        vex_a64_add_reg(b, 15u, 22u, 15u);
        vex_a64_lsl_imm64(b, 9u, 12u, 5u);
        vex_a64_lsl_imm64(b, 10u, 12u, 4u);
        vex_a64_add_reg(b, 9u, 9u, 10u);
        vex_a64_add_reg(b, 16u, 22u, 13u);
        vex_a64_add_reg(b, 16u, 16u, 9u);
        vex_a64_str_x(b, 14u, 15u, 0u);
        vex_a64_str_x(b, 16u, 15u, 8u);
        vex_a64_ldr_w(b, 9u, 23u, 0u);
        vex_a64_add_reg(b, 9u, 24u, 9u);
        vex_a64_ldr_w(b, 10u, 23u, 4u);
        vex_a64_str_x(b, 9u, 16u, 0u);
        vex_a64_str_x(b, 10u, 16u, 8u);
        vex_a64_ldr_x(b, 9u, 23u, 8u);
        vex_a64_ldr_w(b, 10u, 23u, 16u);
        vex_a64_add_reg(b, 10u, 24u, 10u);
        vex_a64_str_x(b, 9u, 16u, 16u);
        vex_a64_str_x(b, 10u, 16u, 24u);
        vex_a64_ldr_w(b, 9u, 23u, 24u);
        vex_a64_str_x(b, 9u, 16u, 32u);
        vex_a64_ldr_w(b, 9u, 23u, 28u);
        vex_a64_str_x(b, 9u, 16u, 40u);
        vex_a64_add_imm(b, 23u, 23u, 32u);
        vex_a64_add_imm(b, 12u, 12u, 1u);
        vex_a64_b(b, (i32) loopPos - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, doneBr, vex_a64_pos(b));
        vex_a64_mov_reg(b, 0u, 22u);
        vex_a64_mov_reg(b, 1u, 20u);
        u32 exitBr = vex_a64_pos(b);
        vex_a64_b(b, 0);
        vex_a64_patch_cbz(b, nullBr, vex_a64_pos(b));
        vex_a64_patch_cbz(b, emptyBr, vex_a64_pos(b));
        vex_a64_movz(b, 0u, 0u, 0u);
        vex_a64_movz(b, 1u, 0u, 0u);
        vex_a64_patch_b(b, exitBr, vex_a64_pos(b));
        vex_a64_ldp_off(b, 19u, 20u, 31u, 16);
        vex_a64_ldp_off(b, 21u, 22u, 31u, 32);
        vex_a64_ldp_off(b, 23u, 24u, 31u, 48);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 64);
        vex_a64_ret(b);
    }

    {
        (*mc).stubs.classStrSliceOff = vex_a64_pos(b);
        vex_a64_stp_pre(b, 29u, 30u, 31u, -64);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_stp_off(b, 19u, 20u, 31u, 16);
        vex_a64_stp_off(b, 21u, 22u, 31u, 32);
        vex_a64_stp_off(b, 23u, 24u, 31u, 48);
        u32 nullBr = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        vex_a64_add_reg(b, 19u, 0u, 1u);
        vex_a64_ldr_w(b, 21u, 19u, 0u);
        vex_a64_ldr_w(b, 20u, 19u, 4u);
        u32 emptyBr = vex_a64_pos(b);
        vex_a64_cbz(b, 20u, 0);
        vex_a64_lsl_imm64(b, 0u, 20u, 4u);
        vex_m_emit_bl_stub(mc, b, 2u);
        vex_a64_mov_reg(b, 22u, 0u);
        vex_m_emit_adrp_reflect(mc, b, 9u, 0u);
        vex_a64_ldr_w(b, 10u, 9u, 8u);
        vex_a64_add_reg(b, 23u, 9u, 10u);
        vex_a64_lsl_imm64(b, 11u, 21u, 3u);
        vex_a64_add_reg(b, 23u, 23u, 11u);
        vex_m_emit_adrp_str(mc, b, 24u, 0u);
        vex_a64_movz(b, 12u, 0u, 0u);
        u32 loopPos = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 12u, 20u);
        u32 doneBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_GE, 0);
        vex_a64_ldr_w(b, 9u, 23u, 0u);
        vex_a64_add_reg(b, 9u, 24u, 9u);
        vex_a64_ldr_w(b, 10u, 23u, 4u);
        vex_a64_lsl_imm64(b, 11u, 12u, 4u);
        vex_a64_add_reg(b, 13u, 22u, 11u);
        vex_a64_str_x(b, 9u, 13u, 0u);
        vex_a64_str_x(b, 10u, 13u, 8u);
        vex_a64_add_imm(b, 23u, 23u, 8u);
        vex_a64_add_imm(b, 12u, 12u, 1u);
        vex_a64_b(b, (i32) loopPos - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, doneBr, vex_a64_pos(b));
        vex_a64_mov_reg(b, 0u, 22u);
        vex_a64_mov_reg(b, 1u, 20u);
        u32 exitBr = vex_a64_pos(b);
        vex_a64_b(b, 0);
        vex_a64_patch_cbz(b, nullBr, vex_a64_pos(b));
        vex_a64_patch_cbz(b, emptyBr, vex_a64_pos(b));
        vex_a64_movz(b, 0u, 0u, 0u);
        vex_a64_movz(b, 1u, 0u, 0u);
        vex_a64_patch_b(b, exitBr, vex_a64_pos(b));
        vex_a64_ldp_off(b, 19u, 20u, 31u, 16);
        vex_a64_ldp_off(b, 21u, 22u, 31u, 32);
        vex_a64_ldp_off(b, 23u, 24u, 31u, 48);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 64);
        vex_a64_ret(b);
    }

    if ((*mc).usesSoa) {
    (*mc).stubs.soaAllocOff = vex_a64_pos(b);
    {
        vex_a64_stp_pre(b, 29u, 30u, 31u, -64);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_stp_off(b, 19u, 20u, 31u, 16);
        vex_a64_stp_off(b, 21u, 22u, 31u, 32);
        vex_a64_stp_off(b, 23u, 24u, 31u, 48);
        vex_a64_mov_reg(b, 19u, 0u);
        vex_a64_mov_reg(b, 20u, 1u);
        u32 zCountBr = vex_a64_pos(b);
        vex_a64_cbz(b, 19u, 0);
        vex_a64_ldr_x(b, 21u, 20u, 0u);
        u32 zColBr = vex_a64_pos(b);
        vex_a64_cbz(b, 21u, 0);
        vex_a64_movz(b, 9u, 24u, 0u);
        vex_a64_mul(b, 22u, 21u, 9u);
        vex_a64_add_imm(b, 22u, 22u, 63u);
        vex_a64_mov_imm64(b, 10u, ~(u64) 31u);
        vex_a64_and_reg(b, 22u, 22u, 10u);
        vex_a64_mov_reg(b, 24u, 22u);
        vex_a64_movz(b, 9u, 0u, 0u);
        vex_a64_add_imm(b, 11u, 20u, 8u);
        u32 p1Loop = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 9u, 21u);
        u32 p1Done = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_ldr_w(b, 12u, 11u, 8u);
        u32 p1Skip = vex_a64_pos(b);
        vex_a64_cbz(b, 12u, 0);
        vex_a64_mul(b, 13u, 19u, 12u);
        vex_a64_add_reg(b, 22u, 22u, 13u);
        vex_a64_add_imm(b, 22u, 22u, 31u);
        vex_a64_and_reg(b, 22u, 22u, 10u);
        vex_a64_patch_cbz(b, p1Skip, vex_a64_pos(b));
        vex_a64_add_imm(b, 11u, 11u, 24u);
        vex_a64_add_imm(b, 9u, 9u, 1u);
        vex_a64_b(b, (i32) p1Loop - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, p1Done, vex_a64_pos(b));
        vex_a64_mov_reg(b, 0u, 22u);
        vex_m_emit_bl_stub(mc, b, 2u);
        vex_a64_mov_reg(b, 23u, 0u);
        u32 nullSlabBr = vex_a64_pos(b);
        vex_a64_cbz(b, 23u, 0);
        vex_a64_mov_imm64(b, 9u, VEX_SOA_MAGIC);
        vex_a64_str_x(b, 9u, 23u, 0u);
        vex_a64_str_x(b, 19u, 23u, 8u);
        vex_a64_str_x(b, 21u, 23u, 16u);
        vex_a64_str_x(b, 22u, 23u, 24u);
        vex_a64_mov_imm64(b, 10u, ~(u64) 31u);
        vex_a64_movz(b, 9u, 0u, 0u);
        vex_a64_add_imm(b, 11u, 20u, 8u);
        vex_a64_add_imm(b, 12u, 23u, 32u);
        u32 p2Loop = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 9u, 21u);
        u32 p2Done = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_ldr_x(b, 13u, 11u, 0u);
        vex_a64_str_x(b, 13u, 12u, 0u);
        vex_a64_ldr_x(b, 13u, 11u, 8u);
        vex_a64_str_x(b, 13u, 12u, 8u);
        vex_a64_ldr_w(b, 14u, 11u, 8u);
        u32 p2Zero = vex_a64_pos(b);
        vex_a64_cbz(b, 14u, 0);
        vex_a64_str_x(b, 24u, 12u, 16u);
        vex_a64_mul(b, 15u, 19u, 14u);
        vex_a64_add_reg(b, 24u, 24u, 15u);
        vex_a64_add_imm(b, 24u, 24u, 31u);
        vex_a64_and_reg(b, 24u, 24u, 10u);
        u32 p2NextBr = vex_a64_pos(b);
        vex_a64_b(b, 0);
        vex_a64_patch_cbz(b, p2Zero, vex_a64_pos(b));
        vex_a64_str_x(b, 31u, 12u, 16u);
        vex_a64_patch_b(b, p2NextBr, vex_a64_pos(b));
        vex_a64_add_imm(b, 11u, 11u, 24u);
        vex_a64_add_imm(b, 12u, 12u, 24u);
        vex_a64_add_imm(b, 9u, 9u, 1u);
        vex_a64_b(b, (i32) p2Loop - (i32) vex_a64_pos(b));
        vex_a64_patch_bcond(b, p2Done, vex_a64_pos(b));
        vex_a64_mov_reg(b, 0u, 23u);
        u32 allocExitBr = vex_a64_pos(b);
        vex_a64_b(b, 0);
        vex_a64_patch_cbz(b, zCountBr, vex_a64_pos(b));
        vex_a64_patch_cbz(b, zColBr, vex_a64_pos(b));
        vex_a64_patch_cbz(b, nullSlabBr, vex_a64_pos(b));
        vex_a64_movz(b, 0u, 0u, 0u);
        vex_a64_patch_b(b, allocExitBr, vex_a64_pos(b));
        vex_a64_ldp_off(b, 19u, 20u, 31u, 16);
        vex_a64_ldp_off(b, 21u, 22u, 31u, 32);
        vex_a64_ldp_off(b, 23u, 24u, 31u, 48);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 64);
        vex_a64_ret(b);
    }

    (*mc).stubs.soaFindColOff = vex_a64_pos(b);
    {
        u32 nullBr = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        vex_a64_ldr_x(b, 9u, 0u, 0u);
        vex_a64_mov_imm64(b, 10u, VEX_SOA_MAGIC);
        vex_a64_cmp_reg(b, 9u, 10u);
        u32 badMagicBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_lsr_imm(b, 9u, 1u, 48u);
        vex_a64_movz(b, 10u, 0x7FFFu, 0u);
        vex_a64_and_reg(b, 9u, 9u, 10u);
        vex_a64_mov_imm64(b, 10u, 0x0000FFFFFFFFFFFFULL);
        vex_a64_and_reg(b, 10u, 1u, 10u);
        vex_a64_ldr_x(b, 11u, 0u, 16u);
        vex_a64_add_imm(b, 12u, 0u, 32u);
        vex_a64_movz(b, 13u, 0u, 0u);
        u32 fLoop = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 13u, 11u);
        u32 fMiss = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_ldr_w(b, 14u, 12u, 0u);
        vex_a64_cmp_reg(b, 14u, 9u);
        u32 fNext1 = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_ldr_w(b, 14u, 12u, 4u);
        vex_a64_cmp_reg(b, 14u, 2u);
        u32 fNext2 = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_ldr_w(b, 1u, 12u, 8u);
        u32 leafBr = vex_a64_pos(b);
        vex_a64_cbnz(b, 1u, 0);
        vex_a64_ldr_w(b, 2u, 12u, 12u);
        vex_a64_mov_imm64(b, 14u, VEX_SOA_HANDLE_TAG);
        vex_a64_lsl_imm(b, 15u, 2u, 48u);
        vex_a64_orr_reg(b, 0u, 14u, 15u);
        vex_a64_orr_reg(b, 0u, 0u, 10u);
        vex_a64_ret(b);
        vex_a64_patch_cbz(b, leafBr, vex_a64_pos(b));
        vex_a64_ldr_x(b, 14u, 12u, 16u);
        vex_a64_mul(b, 15u, 10u, 1u);
        vex_a64_add_reg(b, 14u, 14u, 15u);
        vex_a64_add_reg(b, 0u, 0u, 14u);
        vex_a64_movz(b, 2u, 0u, 0u);
        vex_a64_ret(b);
        u32 fNextLbl = vex_a64_pos(b);
        vex_a64_patch_bcond(b, fNext1, fNextLbl);
        vex_a64_patch_bcond(b, fNext2, fNextLbl);
        vex_a64_add_imm(b, 12u, 12u, 24u);
        vex_a64_add_imm(b, 13u, 13u, 1u);
        vex_a64_b(b, (i32) fLoop - (i32) vex_a64_pos(b));
        u32 missLbl = vex_a64_pos(b);
        vex_a64_patch_cbz(b, nullBr, missLbl);
        vex_a64_patch_bcond(b, badMagicBr, missLbl);
        vex_a64_patch_bcond(b, fMiss, missLbl);
        vex_a64_movz(b, 0u, 0u, 0u);
        vex_a64_movz(b, 1u, 0u, 0u);
        vex_a64_movz(b, 2u, 0u, 0u);
        vex_a64_ret(b);
    }

    (*mc).stubs.soaCopyOff = vex_a64_pos(b);
    {
        vex_a64_stp_pre(b, 29u, 30u, 31u, -80);
        vex_a64_mov_sp(b, 29u, 31u);
        vex_a64_stp_off(b, 19u, 20u, 31u, 16);
        vex_a64_stp_off(b, 21u, 22u, 31u, 32);
        vex_a64_stp_off(b, 23u, 24u, 31u, 48);
        vex_a64_stp_off(b, 25u, 26u, 31u, 64);
        vex_a64_mov_reg(b, 19u, 0u);
        vex_a64_mov_reg(b, 20u, 1u);
        vex_a64_mov_reg(b, 21u, 2u);
        vex_a64_mov_reg(b, 22u, 3u);
        vex_a64_mov_reg(b, 23u, 4u);
        u32 nDstBr = vex_a64_pos(b);
        vex_a64_cbz(b, 19u, 0);
        u32 nSrcBr = vex_a64_pos(b);
        vex_a64_cbz(b, 23u, 0);
        vex_a64_ldr_x(b, 9u, 19u, 0u);
        vex_a64_mov_imm64(b, 10u, VEX_SOA_MAGIC);
        vex_a64_cmp_reg(b, 9u, 10u);
        u32 badMagicBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_ldr_x(b, 24u, 19u, 16u);
        vex_a64_movz(b, 25u, 0u, 0u);
        vex_a64_add_imm(b, 26u, 19u, 32u);
        u32 cLoop = vex_a64_pos(b);
        vex_a64_cmp_reg(b, 25u, 24u);
        u32 cDone = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HS, 0);
        vex_a64_ldr_w(b, 9u, 26u, 0u);
        vex_a64_cmp_reg(b, 9u, 20u);
        u32 cSkipOwner = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_NE, 0);
        vex_a64_ldr_w(b, 10u, 26u, 8u);
        u32 cLeafBr = vex_a64_pos(b);
        vex_a64_cbnz(b, 10u, 0);
        vex_a64_cmp_imm(b, 22u, 0u);
        u32 nestedBoxedBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_GE, 0);
        vex_a64_mov_reg(b, 0u, 23u);
        vex_a64_mov_reg(b, 1u, 22u);
        vex_a64_ldr_w(b, 2u, 26u, 4u);
        vex_m_emit_bl_stub(mc, b, 25u);
        u32 nestedSoaMiss1 = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        u32 nestedSoaMiss2 = vex_a64_pos(b);
        vex_a64_cbnz(b, 1u, 0);
        vex_a64_mov_reg(b, 3u, 0u);
        vex_a64_mov_reg(b, 0u, 19u);
        vex_a64_ldr_w(b, 1u, 26u, 12u);
        vex_a64_mov_reg(b, 2u, 21u);
        vex_a64_mov_reg(b, 4u, 23u);
        vex_m_emit_bl_stub(mc, b, 26u);
        u32 nestedSoaDone = vex_a64_pos(b);
        vex_a64_b(b, 0);
        vex_a64_patch_bcond(b, nestedBoxedBr, vex_a64_pos(b));
        vex_a64_ldr_w(b, 11u, 26u, 4u);
        vex_a64_add_reg(b, 12u, 23u, 11u);
        vex_a64_ldr_x(b, 3u, 12u, 0u);
        vex_a64_ldr_x(b, 4u, 12u, 8u);
        u32 nestedBoxNull = vex_a64_pos(b);
        vex_a64_cbz(b, 4u, 0);
        vex_a64_mov_reg(b, 0u, 19u);
        vex_a64_ldr_w(b, 1u, 26u, 12u);
        vex_a64_mov_reg(b, 2u, 21u);
        vex_m_emit_bl_stub(mc, b, 26u);
        u32 nestedBoxDone = vex_a64_pos(b);
        vex_a64_b(b, 0);
        vex_a64_patch_cbz(b, cLeafBr, vex_a64_pos(b));
        vex_a64_cmp_imm(b, 22u, 0u);
        u32 leafBoxedBr = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_GE, 0);
        vex_a64_mov_reg(b, 0u, 23u);
        vex_a64_mov_reg(b, 1u, 22u);
        vex_a64_ldr_w(b, 2u, 26u, 4u);
        vex_m_emit_bl_stub(mc, b, 25u);
        u32 leafSoaMiss1 = vex_a64_pos(b);
        vex_a64_cbz(b, 0u, 0);
        u32 leafSoaMiss2 = vex_a64_pos(b);
        vex_a64_cbz(b, 1u, 0);
        vex_a64_mov_reg(b, 14u, 0u);
        vex_a64_ldr_w(b, 10u, 26u, 8u);
        u32 leafHaveSrc = vex_a64_pos(b);
        vex_a64_b(b, 0);
        vex_a64_patch_bcond(b, leafBoxedBr, vex_a64_pos(b));
        vex_a64_ldr_w(b, 11u, 26u, 4u);
        vex_a64_add_reg(b, 14u, 23u, 11u);
        vex_a64_patch_b(b, leafHaveSrc, vex_a64_pos(b));
        vex_a64_ldr_x(b, 12u, 26u, 16u);
        vex_a64_mul(b, 13u, 21u, 10u);
        vex_a64_add_reg(b, 12u, 12u, 13u);
        vex_a64_add_reg(b, 13u, 19u, 12u);
        vex_a64_mov_reg(b, 15u, 10u);
        u32 cpLoop = vex_a64_pos(b);
        vex_a64_ldrb(b, 9u, 14u, 0u);
        vex_a64_strb(b, 9u, 13u, 0u);
        vex_a64_add_imm(b, 14u, 14u, 1u);
        vex_a64_add_imm(b, 13u, 13u, 1u);
        vex_a64_sub_imm(b, 15u, 15u, 1u);
        vex_a64_cbnz(b, 15u, (i32) cpLoop - (i32) vex_a64_pos(b));
        u32 cNextLbl = vex_a64_pos(b);
        vex_a64_patch_bcond(b, cSkipOwner, cNextLbl);
        vex_a64_patch_cbz(b, nestedSoaMiss1, cNextLbl);
        vex_a64_patch_cbz(b, nestedSoaMiss2, cNextLbl);
        vex_a64_patch_b(b, nestedSoaDone, cNextLbl);
        vex_a64_patch_cbz(b, nestedBoxNull, cNextLbl);
        vex_a64_patch_b(b, nestedBoxDone, cNextLbl);
        vex_a64_patch_cbz(b, leafSoaMiss1, cNextLbl);
        vex_a64_patch_cbz(b, leafSoaMiss2, cNextLbl);
        vex_a64_add_imm(b, 26u, 26u, 24u);
        vex_a64_add_imm(b, 25u, 25u, 1u);
        vex_a64_b(b, (i32) cLoop - (i32) vex_a64_pos(b));
        u32 cDoneLbl = vex_a64_pos(b);
        vex_a64_patch_cbz(b, nDstBr, cDoneLbl);
        vex_a64_patch_cbz(b, nSrcBr, cDoneLbl);
        vex_a64_patch_bcond(b, badMagicBr, cDoneLbl);
        vex_a64_patch_bcond(b, cDone, cDoneLbl);
        vex_a64_ldp_off(b, 19u, 20u, 31u, 16);
        vex_a64_ldp_off(b, 21u, 22u, 31u, 32);
        vex_a64_ldp_off(b, 23u, 24u, 31u, 48);
        vex_a64_ldp_off(b, 25u, 26u, 31u, 64);
        vex_a64_ldp_post(b, 29u, 30u, 31u, 80);
        vex_a64_ret(b);
    }
    }
}

static fn vex_m_emit_paged_ensure(VexMachoCtx *mc, VexArm64Buf *b)
{
    u32 munmapSym = vex_m_intern_ext_sym(mc, "munmap");
    u32 ftruncSym = vex_m_intern_ext_sym(mc, "ftruncate");
    u32 mmapSym = vex_m_intern_ext_sym(mc, "mmap");
    vex_a64_ldr_x(b, 14u, 9u, 24u);
    vex_a64_cmp_reg(b, 13u, 14u);
    u32 peFits = vex_a64_pos(b);
    vex_a64_b_cond(b, VEX_A64_LS, 0);
    vex_a64_mov_imm64(b, 15u, 16383ULL);
    vex_a64_add_reg(b, 14u, 13u, 15u);
    vex_a64_mov_imm64(b, 15u, ~16383ULL);
    vex_a64_and_reg(b, 14u, 14u, 15u);
    vex_a64_str_x(b, 14u, 31u, 32u);
    vex_a64_ldr_x(b, 0u, 9u, 8u);
    vex_a64_mov_reg(b, 1u, 14u);
    vex_m_emit_bl_extern(mc, b, ftruncSym);
    vex_a64_ldr_x(b, 9u, 31u, 0u);
    vex_a64_ldr_x(b, 14u, 31u, 32u);
    vex_a64_ldr_x(b, 15u, 9u, 56u);
    vex_a64_cmp_reg(b, 14u, 15u);
    u32 peGrowRes = vex_a64_pos(b);
    vex_a64_b_cond(b, VEX_A64_HI, 0);
    vex_a64_ldr_x(b, 0u, 9u, 16u);
    vex_a64_mov_reg(b, 1u, 14u);
    vex_a64_movz(b, 2u, 3u, 0u);
    vex_a64_movz(b, 3u, 0x11u, 0u);
    vex_a64_ldr_x(b, 4u, 9u, 8u);
    vex_a64_movz(b, 5u, 0u, 0u);
    vex_m_emit_bl_extern(mc, b, mmapSym);
    vex_a64_ldr_x(b, 9u, 31u, 0u);
    vex_a64_str_x(b, 0u, 9u, 16u);
    vex_a64_ldr_x(b, 14u, 31u, 32u);
    vex_a64_str_x(b, 14u, 9u, 24u);
    u32 peDoneBr = vex_a64_pos(b);
    vex_a64_b(b, 0);
    vex_a64_patch_bcond(b, peGrowRes, vex_a64_pos(b));
    u32 peResLoop = vex_a64_pos(b);
    vex_a64_cmp_reg(b, 15u, 14u);
    u32 peResOk = vex_a64_pos(b);
    vex_a64_b_cond(b, VEX_A64_HS, 0);
    vex_a64_add_reg(b, 15u, 15u, 15u);
    vex_a64_b(b, (i32) peResLoop - (i32) vex_a64_pos(b));
    vex_a64_patch_bcond(b, peResOk, vex_a64_pos(b));
    vex_a64_str_x(b, 15u, 31u, 40u);
    vex_a64_ldr_x(b, 0u, 9u, 16u);
    vex_a64_ldr_x(b, 1u, 9u, 56u);
    vex_m_emit_bl_extern(mc, b, munmapSym);
    vex_a64_movz(b, 0u, 0u, 0u);
    vex_a64_ldr_x(b, 1u, 31u, 40u);
    vex_a64_movz(b, 2u, 0u, 0u);
    vex_a64_movz(b, 3u, 0x1002u, 0u);
    vex_a64_mov_imm64(b, 4u, ~0ULL);
    vex_a64_movz(b, 5u, 0u, 0u);
    vex_m_emit_bl_extern(mc, b, mmapSym);
    vex_a64_ldr_x(b, 9u, 31u, 0u);
    vex_a64_str_x(b, 0u, 9u, 16u);
    vex_a64_ldr_x(b, 1u, 31u, 32u);
    vex_a64_movz(b, 2u, 3u, 0u);
    vex_a64_movz(b, 3u, 0x11u, 0u);
    vex_a64_ldr_x(b, 4u, 9u, 8u);
    vex_a64_movz(b, 5u, 0u, 0u);
    vex_m_emit_bl_extern(mc, b, mmapSym);
    vex_a64_ldr_x(b, 9u, 31u, 0u);
    vex_a64_str_x(b, 0u, 9u, 16u);
    vex_a64_ldr_x(b, 14u, 31u, 32u);
    vex_a64_str_x(b, 14u, 9u, 24u);
    vex_a64_ldr_x(b, 15u, 31u, 40u);
    vex_a64_str_x(b, 15u, 9u, 56u);
    vex_a64_patch_b(b, peDoneBr, vex_a64_pos(b));
    vex_a64_patch_bcond(b, peFits, vex_a64_pos(b));
}

static bool vex_m_reg_is_fix64(const VexVmUnit *unit, const VexVmMethod *m, u16 reg)
{
    if (!unit || !m || !(*m).regTypes || reg >= (*m).regCount) {
        return false;
    }
    return vex_cstr_eq(vex_m_name(unit, (*m).regTypes[reg].typeIdx), "fix64");
}

static u8 vex_m_type_kind(const char * tn, bool isSlice)
{
    if (isSlice) {
        return 4u;
    }
    if (tn && (vex_cstr_eq(tn, "range") || vex_cstr_eq(tn, "Range"))) {
        return 4u;
    }
    if (!tn || tn[0] == '\0' || vex_cstr_eq(tn, "void") || vex_cstr_eq(tn, "fn")) {
        return 0u;
    }
    if (vex_cstr_eq(tn, "string") || vex_cstr_eq(tn, "str") ||
        vex_cstr_eq(tn, "str256") || vex_cstr_eq(tn, "str512")) {
        return 2u;
    }
    if (vex_cstr_eq(tn, "u8") || vex_cstr_eq(tn, "u16") || vex_cstr_eq(tn, "u32") || vex_cstr_eq(tn, "paged") ||
        vex_cstr_eq(tn, "u64") || vex_cstr_eq(tn, "bytes") || vex_cstr_eq(tn, "bool") ||
        vex_cstr_eq(tn, "utf8") || vex_cstr_eq(tn, "rgba8") ||
        vex_cstr_eq(tn, "bit1") || vex_cstr_eq(tn, "bit2") || vex_cstr_eq(tn, "bit4") ||
        vex_cstr_eq(tn, "bit8") || vex_cstr_eq(tn, "bit16") || vex_cstr_eq(tn, "bit32") ||
        vex_cstr_eq(tn, "bit64")) {
        return 1u;
    }
    if (vex_cstr_eq(tn, "i8") || vex_cstr_eq(tn, "i16") || vex_cstr_eq(tn, "i32") ||
        vex_cstr_eq(tn, "i64") || vex_cstr_eq(tn, "fix64") || vex_cstr_eq(tn, "char") ||
        vex_cstr_eq(tn, "enum")) {
        return 0u;
    }
    if (vex_cstr_eq(tn, "f64") || vex_cstr_eq(tn, "f32")) {
        return 3u;
    }
    return 5u;
}

static bool vex_m_is_pair_kind(u8 kind)
{
    return kind == 2u || kind == 4u || kind == 5u;
}

/**
 * Returns the lane count (2, 3, or 4) when a register holds a vec2/vec3/vec4 primitive.
 * @param unit owning bytecode unit
 * @param m    method descriptor
 * @param reg  virtual register index
 * @return 2, 3, 4 for vector primitives, or 0 otherwise
 */
static u32 vex_m_vec_lanes(const VexVmUnit *unit, const VexVmMethod *m, u16 reg)
{
    if (!m || !(*m).regTypes || reg >= (*m).regCount) {
        return 0u;
    }
    const char *tn = vex_m_name(unit, (*m).regTypes[reg].typeIdx);
    if (!tn || tn[0] == '\0') {
        return 0u;
    }
    if (vex_cstr_eq(tn, "vec2") || vex_cstr_eq(tn, "Vec2")) {
        return 2u;
    }
    if (vex_cstr_eq(tn, "vec3") || vex_cstr_eq(tn, "Vec3")) {
        return 3u;
    }
    if (vex_cstr_eq(tn, "vec4") || vex_cstr_eq(tn, "Vec4")) {
        return 4u;
    }
    return 0u;
}

/**
 * Resolves the scalar element storage kind for a vec2/vec3/vec4 register.
 * @param unit     owning bytecode unit
 * @param m        method descriptor
 * @param reg      virtual register index
 * @param outFix64 optional output set true when element type is fix64
 * @return storage kind (0=signed, 1=unsigned, 3=float)
 */
static u8 vex_m_vec_elem_kind(const VexVmUnit *unit, const VexVmMethod *m, u16 reg, bool *outFix64)
{
    if (outFix64) {
        *outFix64 = false;
    }
    if (!m || !(*m).regTypes || reg >= (*m).regCount) {
        return 3u;
    }
    u16 eti = (*m).regTypes[reg].elemTypeIdx;
    if (eti == 0u) {
        return 3u;
    }
    const char *en = vex_m_name(unit, eti);
    if (!en || en[0] == '\0') {
        return 3u;
    }
    if (vex_cstr_eq(en, "fix64")) {
        if (outFix64) {
            *outFix64 = true;
        }
        return 0u;
    }
    if (vex_cstr_eq(en, "b16") || vex_cstr_eq(en, "f16") ||
        vex_cstr_eq(en, "f32") || vex_cstr_eq(en, "f64")) {
        return 3u;
    }
    return vex_m_type_kind(en, false);
}

static bytes vex_m_elem_size_for_reg(const VexVmUnit *unit, const VexVmMethod *m, u16 reg, u16 hint)
{
    if (m && reg < (*m).regCount && (*m).regTypes) {
        u16 eti = (*m).regTypes[reg].elemTypeIdx;
        const char * et = vex_m_name(unit, eti);
        if (et[0] != '\0' && vex_m_is_pair_kind(vex_m_type_kind(et, false))) {
            return 16u;
        }
    }
    return vex_vm_elem_size_for_reg(unit, m, reg, hint);
}

static u64 vex_m_cast_const_int(u64 val, const char * dt)
{
    if (vex_cstr_eq(dt, "bit1")) {
        return val & 1u;
    }
    if (vex_cstr_eq(dt, "bit2")) {
        return val & 3u;
    }
    if (vex_cstr_eq(dt, "bit4")) {
        return val & 15u;
    }
    if (vex_cstr_eq(dt, "u8") || vex_cstr_eq(dt, "utf8") || vex_cstr_eq(dt, "bit8")) {
        return (u64) (u8) val;
    }
    if (vex_cstr_eq(dt, "u16")) {
        return (u64) (u16) val;
    }
    if (vex_cstr_eq(dt, "u32")) {
        return (u64) (u32) val;
    }
    if (vex_cstr_eq(dt, "i8")) {
        return (u64) (i64) (i8) val;
    }
    if (vex_cstr_eq(dt, "i16")) {
        return (u64) (i64) (i16) val;
    }
    if (vex_cstr_eq(dt, "i32")) {
        return (u64) (i64) (i32) val;
    }
    if (vex_cstr_eq(dt, "bool")) {
        return val != 0u ? 1u : 0u;
    }
    return val;
}

/**
 * Finds a loaded VM unit matching a class name or symbol prefix.
 * @param mc      whole-image Mach-O context
 * @param clsName class or symbol prefix name
 * @return matching unit pointer, or nullptr when not found
 */
/**
 * Normalizes lowercase math primitive aliases (vec2..vec4, mat2..mat4, rect) to their owning class names.
 * @param clsName raw type or class name
 * @return canonical class name for unit and method lookup
 */
static const char *vex_m_canonical_class(const char *clsName)
{
    if (!clsName || clsName[0] == '\0') {
        return clsName;
    }
    if (vex_cstr_eq(clsName, "vec2")) {
        return "Vec2";
    }
    if (vex_cstr_eq(clsName, "vec3")) {
        return "Vec3";
    }
    if (vex_cstr_eq(clsName, "vec4")) {
        return "Vec4";
    }
    if (vex_cstr_eq(clsName, "mat2")) {
        return "Mat2";
    }
    if (vex_cstr_eq(clsName, "mat3")) {
        return "Mat3";
    }
    if (vex_cstr_eq(clsName, "mat4")) {
        return "Mat4";
    }
    if (vex_cstr_eq(clsName, "rect")) {
        return "Rect";
    }
    return clsName;
}

static const VexVmUnit *vex_m_find_unit_by_class(const VexMachoCtx *mc, const char * clsName)
{
    if (!mc || !clsName || clsName[0] == '\0') {
        return nullptr;
    }
    clsName = vex_m_canonical_class(clsName);
    for (u32 ui = 0u; ui < (*mc).unitCount; ui++) {
        const VexVmUnit *u = (*mc).units[ui];
        if (!u) {
            continue;
        }
        if (((*u).className && vex_cstr_eq((*u).className, clsName)) ||
            ((*u).symbolPrefix && vex_cstr_eq((*u).symbolPrefix, clsName))) {
            return u;
        }
    }
    return nullptr;
}

/**
 * Resolves the byte size of an object allocation across loaded class units.
 * @param mc     whole-image Mach-O context
 * @param unit   current owning unit
 * @param m      current method descriptor
 * @param dstReg destination virtual register for the allocated handle
 * @param imm    explicit byte size immediate, or 0 to resolve from metadata
 * @return non-zero allocation size in bytes
 */
static u64 vex_m_find_class_struct_size(const VexMachoCtx *mc, const VexVmUnit *unit,
                                        const VexVmMethod *m, u16 dstReg, u64 imm)
{
    if (imm > 0u) {
        return imm;
    }
    if ((*m).regTypes && dstReg < (*m).regCount) {
        const char * clsN = vex_m_name(unit, (*m).regTypes[dstReg].typeIdx);
        const VexVmUnit *owner = vex_m_find_unit_by_class(mc, clsN);
        if (owner && (*owner).structSize > 0u) {
            return (u64) (*owner).structSize;
        }
    }
    if (unit && (*unit).structSize > 0u) {
        return (u64) (*unit).structSize;
    }
    return 8u;
}

/**
 * Classifies a struct field descriptor into a Mach-O storage kind tag.
 * @param owner unit declaring the field
 * @param f     field metadata descriptor
 * @return storage kind (0=signed, 1=unsigned, 2=string, 3=f64, 4=slice, 5=object)
 */
static u8 vex_m_field_kind(const VexVmUnit *owner, const VexVmField *f)
{
    const char * tn = vex_m_name(owner, (*f).typeIdx);
    bool isSl = false;
    if (!isSl && tn) {
        bytes n = strlen(tn);
        if (n >= 2u && tn[n - 2u] == '[' && tn[n - 1u] == ']') {
            isSl = true;
        }
    }
    u8 k = vex_m_type_kind(tn, isSl);
    if (!isSl && (*f).sizeBytes == 16u && (k == 0u || k == 1u || k == 3u)) {
        return 4u;
    }
    return k;
}

/**
 * Resolves field byte offset, width, and kind across the receiver class and all loaded units.
 * @param mc           whole-image Mach-O context
 * @param unit         current owning unit
 * @param m            current method descriptor
 * @param objReg       receiver object virtual register
 * @param fieldNameIdx field name pool index in current unit
 * @param outOff       receives field byte offset
 * @param outSz        receives field byte size
 * @param outKind      optional pointer receiving field storage kind
 * @return true when field metadata was located
 */
static bool vex_m_find_field_meta_any(const VexMachoCtx *mc, const VexVmUnit *unit,
                                      const VexVmMethod *m, u16 objReg, u16 fieldNameIdx,
                                      u32 *outOff, u32 *outSz, u8 *outKind)
{
    const char * want = vex_m_name(unit, fieldNameIdx);
    if (!want || want[0] == '\0') {
        return false;
    }
    if ((*m).regTypes && objReg < (*m).regCount) {
        const char * clsN = vex_m_name(unit, (*m).regTypes[objReg].typeIdx);
        const VexVmUnit *owner = vex_m_find_unit_by_class(mc, clsN);
        for (u32 depth = 0u; owner && depth < 16u; depth++) {
            if ((*owner).fields) {
                for (u32 fi = 0u; fi < (*owner).fieldCount; fi++) {
                    if (vex_cstr_eq(vex_m_name(owner, (*owner).fields[fi].nameIdx), want)) {
                        *outOff = (*owner).fields[fi].offsetBytes;
                        *outSz = (*owner).fields[fi].sizeBytes > 0u ? (*owner).fields[fi].sizeBytes : 8u;
                        if (outKind) {
                            *outKind = vex_m_field_kind(owner, &(*owner).fields[fi]);
                        }
                        return true;
                    }
                }
            }
            if ((*owner).parentTypeIdx == 0u) {
                break;
            }
            const char * pn = vex_m_name(owner, (*owner).parentTypeIdx);
            if (!pn || pn[0] == '\0') {
                break;
            }
            owner = vex_m_find_unit_by_class(mc, pn);
        }
    }
    if (unit && (*unit).fields) {
        for (u32 fi = 0u; fi < (*unit).fieldCount; fi++) {
            if ((*unit).fields[fi].nameIdx == fieldNameIdx ||
                vex_cstr_eq(vex_m_name(unit, (*unit).fields[fi].nameIdx), want)) {
                *outOff = (*unit).fields[fi].offsetBytes;
                *outSz = (*unit).fields[fi].sizeBytes > 0u ? (*unit).fields[fi].sizeBytes : 8u;
                if (outKind) {
                    *outKind = vex_m_field_kind(unit, &(*unit).fields[fi]);
                }
                return true;
            }
        }
    }
    for (u32 ui = 0u; ui < (*mc).unitCount; ui++) {
        const VexVmUnit *u = (*mc).units[ui];
        if (!u || !(*u).fields) {
            continue;
        }
        for (u32 fi = 0u; fi < (*u).fieldCount; fi++) {
            if (vex_cstr_eq(vex_m_name(u, (*u).fields[fi].nameIdx), want)) {
                *outOff = (*u).fields[fi].offsetBytes;
                *outSz = (*u).fields[fi].sizeBytes > 0u ? (*u).fields[fi].sizeBytes : 8u;
                if (outKind) {
                    *outKind = vex_m_field_kind(u, &(*u).fields[fi]);
                }
                return true;
            }
        }
    }
    return false;
}

/**
 * Collects reflectable non-private struct fields for a class and its ancestors in base-to-derived order.
 * @param mc           whole-image Mach-O context
 * @param tu           target class unit
 * @param outUnits     receives owning unit for each collected field
 * @param outFieldIdxs receives field index within each owning unit
 * @param maxFields    capacity of outUnits and outFieldIdxs
 * @return number of collected reflectable fields
 */
static u32 vex_m_collect_class_fields(const VexMachoCtx *mc, const VexVmUnit *tu,
                                      const VexVmUnit **outUnits, u32 *outFieldIdxs,
                                      u32 maxFields)
{
    if (!mc || !tu || !outUnits || !outFieldIdxs || maxFields == 0u) {
        return 0u;
    }
    const VexVmUnit *chain[16];
    u32 chainLen = 0u;
    const VexVmUnit *cur = tu;
    while (cur && chainLen < 16u) {
        bool seen = false;
        for (u32 ci = 0u; ci < chainLen; ci++) {
            if (chain[ci] == cur) {
                seen = true;
                break;
            }
        }
        if (seen) {
            break;
        }
        chain[chainLen] = cur;
        chainLen = chainLen + 1u;
        if ((*cur).parentTypeIdx == 0u) {
            break;
        }
        const char *pn = vex_m_name(cur, (*cur).parentTypeIdx);
        if (!pn || pn[0] == '\0') {
            break;
        }
        cur = vex_m_find_unit_by_class(mc, pn);
    }
    u32 count = 0u;
    u32 skipMask = VEX_CFLD_PRIVATE | VEX_CFLD_SLICE | VEX_CFLD_ATOMIC | VEX_CFLD_FN;
    for (u32 rev = chainLen; rev > 0u; rev--) {
        const VexVmUnit *u = chain[rev - 1u];
        if (!(*u).fields || (*u).fieldCount == 0u) {
            continue;
        }
        for (u32 fi = 0u; fi < (*u).fieldCount && count < maxFields; fi++) {
            const VexVmField *f = &(*u).fields[fi];
            if (((*f).flags & skipMask) != 0u || (*f).arrayLen > 1u) {
                continue;
            }
            const char *fname = vex_m_name(u, (*f).nameIdx);
            if (!fname || fname[0] == '\0') {
                continue;
            }
            bool dup = false;
            for (u32 ei = 0u; ei < count; ei++) {
                const char *prev = vex_m_name(outUnits[ei], (*outUnits[ei]).fields[outFieldIdxs[ei]].nameIdx);
                if (vex_cstr_eq(prev, fname)) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                continue;
            }
            outUnits[count] = u;
            outFieldIdxs[count] = fi;
            count = count + 1u;
        }
    }
    return count;
}

/**
 * Collects non-private callable function indices declared on a class unit.
 * @param tu            target class unit
 * @param outMethodIdxs output array of method indices into tu
 * @param maxFuncs      capacity of outMethodIdxs
 * @return number of collected public functions
 */
static u32 vex_m_collect_class_functions(const VexVmUnit *tu, u32 *outMethodIdxs,
                                         u32 maxFuncs)
{
    if (!tu || !(*tu).methods || (*tu).methodCount == 0u || !outMethodIdxs || maxFuncs == 0u) {
        return 0u;
    }
    u32 skipMask = VEX_CFN_PRIVATE | VEX_CFN_CONSTRUCT | VEX_CFN_DECONSTRUCT
                   | VEX_CFN_LAMBDA | VEX_CFN_REFLECT;
    u32 count = 0u;
    for (u32 mi = 0u; mi < (*tu).methodCount && count < maxFuncs; mi++) {
        const VexVmMethod *m = &(*tu).methods[mi];
        if (((*m).flags & skipMask) != 0u) {
            continue;
        }
        const char *mname = vex_m_name(tu, (*m).nameIdx);
        if (!mname || mname[0] == '\0') {
            continue;
        }
        if (vex_cstr_eq(mname, "construct") || strncmp(mname, "construct__ov", 13u) == 0 ||
            vex_cstr_eq(mname, "deconstruct")) {
            continue;
        }
        bool dup = false;
        for (u32 ei = 0u; ei < count; ei++) {
            const char *prev = vex_m_name(tu, (*tu).methods[outMethodIdxs[ei]].nameIdx);
            if (vex_cstr_eq(prev, mname)) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        outMethodIdxs[count] = mi;
        count = count + 1u;
    }
    return count;
}

/**
 * Collects implemented reflect interface names along a class inheritance chain.
 * @param mc        whole-image Mach-O context
 * @param tu        target class unit
 * @param outNames  output array of "Owner::method" C strings
 * @param maxIfaces capacity of outNames
 * @return number of collected interface names
 */
static u32 vex_m_collect_class_interfaces(const VexMachoCtx *mc, const VexVmUnit *tu,
                                          const char **outNames, u32 maxIfaces)
{
    if (!mc || !tu || !outNames || maxIfaces == 0u) {
        return 0u;
    }
    const VexVmUnit *chain[16];
    u32 chainLen = 0u;
    const VexVmUnit *cur = tu;
    while (cur && chainLen < 16u) {
        bool seen = false;
        for (u32 ci = 0u; ci < chainLen; ci++) {
            if (chain[ci] == cur) {
                seen = true;
                break;
            }
        }
        if (seen) {
            break;
        }
        chain[chainLen] = cur;
        chainLen = chainLen + 1u;
        if ((*cur).parentTypeIdx == 0u) {
            break;
        }
        const char *pn = vex_m_name(cur, (*cur).parentTypeIdx);
        if (!pn || pn[0] == '\0') {
            break;
        }
        cur = vex_m_find_unit_by_class(mc, pn);
    }
    u32 count = 0u;
    for (u32 rev = chainLen; rev > 0u; rev--) {
        const VexVmUnit *u = chain[rev - 1u];
        if (!(*u).annots || (*u).annotCount == 0u) {
            continue;
        }
        for (u32 ai = 0u; ai < (*u).annotCount && count < maxIfaces; ai++) {
            const VexVmAnnot *a = &(*u).annots[ai];
            if ((*a).targetKind != 3u) {
                continue;
            }
            const char *iname = vex_m_name(u, (*a).nameIdx);
            if (!iname || iname[0] == '\0') {
                continue;
            }
            bool dup = false;
            for (u32 ei = 0u; ei < count; ei++) {
                if (vex_cstr_eq(outNames[ei], iname)) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                continue;
            }
            outNames[count] = iname;
            count = count + 1u;
        }
    }
    return count;
}

/**
 * Builds the static read-only reflection metadata blob for all loaded classes.
 * @param mc whole-image Mach-O context
 */
static fn vex_m_build_reflect_blob(VexMachoCtx *mc)
{
    if (!mc) {
        return;
    }
    u32 classCount = 0u;
    u32 totalFields = 0u;
    u32 totalStrs = 0u;
    for (u32 ui = 0u; ui < (*mc).unitCount; ui++) {
        const VexVmUnit *tu = (*mc).units[ui];
        if (!tu || !(*tu).className || (*tu).className[0] == '\0') {
            continue;
        }
        classCount = classCount + 1u;
        const VexVmUnit *fUnits[128];
        u32 fIdxs[128];
        totalFields = totalFields + vex_m_collect_class_fields(mc, tu, fUnits, fIdxs, 128u);
        u32 mIdxs[128];
        totalStrs = totalStrs + vex_m_collect_class_functions(tu, mIdxs, 128u);
        const char *ifaces[128];
        totalStrs = totalStrs + vex_m_collect_class_interfaces(mc, tu, ifaces, 128u);
        for (u32 ai = 0u; ai < (*tu).annotCount; ai++) {
            const VexVmAnnot *ae = &(*tu).annots[ai];
            if ((*ae).targetKind == 0u && (*ae).retention == 2u) {
                totalStrs = totalStrs + 1u;
            }
        }
    }
    u32 fieldsTableOff = 16u + classCount * 64u;
    u32 strsTableOff = fieldsTableOff + totalFields * 32u;
    u32 totalBytes = strsTableOff + totalStrs * 8u;
    u8 *blob = (u8 *) calloc(totalBytes, 1u);
    if (!blob) {
        (*mc).failed = true;
        return;
    }
    vex_wr_u32_le(blob + 0u, classCount);
    vex_wr_u32_le(blob + 4u, fieldsTableOff);
    vex_wr_u32_le(blob + 8u, strsTableOff);
    vex_wr_u32_le(blob + 12u, 0u);
    u32 cIdx = 0u;
    u32 fCur = 0u;
    u32 sCur = 0u;
    for (u32 ui = 0u; ui < (*mc).unitCount; ui++) {
        const VexVmUnit *tu = (*mc).units[ui];
        if (!tu || !(*tu).className || (*tu).className[0] == '\0') {
            continue;
        }
        u8 *cd = blob + 16u + cIdx * 64u;
        u64 tag = vex_m_coexist_type_tag((*tu).className);
        u64 parentTag = 0ULL;
        if ((*tu).parentTypeIdx != 0u) {
            const char *pn = vex_m_name(tu, (*tu).parentTypeIdx);
            if (pn && pn[0] != '\0') {
                parentTag = vex_m_coexist_type_tag(pn);
            }
        }
        u32 nameIdx = vex_m_intern_str(mc, (*tu).className);
        vex_wr_u64_le(cd + 0u, tag);
        vex_wr_u64_le(cd + 8u, (u64) (*tu).structSize);
        vex_wr_u64_le(cd + 16u, parentTag);
        vex_wr_u32_le(cd + 24u, (*mc).strs[nameIdx].off);
        vex_wr_u32_le(cd + 28u, (*mc).strs[nameIdx].len);

        const VexVmUnit *fUnits[128];
        u32 fIdxs[128];
        u32 fc = vex_m_collect_class_fields(mc, tu, fUnits, fIdxs, 128u);
        vex_wr_u32_le(cd + 32u, fCur);
        vex_wr_u32_le(cd + 36u, fc);
        for (u32 fi = 0u; fi < fc; fi++) {
            const VexVmUnit *fu = fUnits[fi];
            const VexVmField *fld = &(*fu).fields[fIdxs[fi]];
            const char *fname = vex_m_name(fu, (*fld).nameIdx);
            const char *ftype = vex_m_name(fu, (*fld).typeIdx);
            u32 fnIdx = vex_m_intern_str(mc, fname);
            u32 ftIdx = vex_m_intern_str(mc, ftype);
            u8 *fd = blob + fieldsTableOff + fCur * 32u;
            vex_wr_u32_le(fd + 0u, (*mc).strs[fnIdx].off);
            vex_wr_u32_le(fd + 4u, (*mc).strs[fnIdx].len);
            vex_wr_u64_le(fd + 8u, vex_m_coexist_type_tag(ftype));
            vex_wr_u32_le(fd + 16u, (*mc).strs[ftIdx].off);
            vex_wr_u32_le(fd + 20u, (*mc).strs[ftIdx].len);
            vex_wr_u32_le(fd + 24u, (*fld).offsetBytes);
            vex_wr_u32_le(fd + 28u, ((*fld).flags & VEX_CFLD_FINAL) != 0u ? 1u : 0u);
            fCur = fCur + 1u;
        }

        u32 mIdxs[128];
        u32 mcCnt = vex_m_collect_class_functions(tu, mIdxs, 128u);
        vex_wr_u32_le(cd + 40u, sCur);
        vex_wr_u32_le(cd + 44u, mcCnt);
        for (u32 mi = 0u; mi < mcCnt; mi++) {
            const char *mname = vex_m_name(tu, (*tu).methods[mIdxs[mi]].nameIdx);
            u32 sIdx = vex_m_intern_str(mc, mname);
            u8 *sd = blob + strsTableOff + sCur * 8u;
            vex_wr_u32_le(sd + 0u, (*mc).strs[sIdx].off);
            vex_wr_u32_le(sd + 4u, (*mc).strs[sIdx].len);
            sCur = sCur + 1u;
        }

        const char *ifaces[128];
        u32 ic = vex_m_collect_class_interfaces(mc, tu, ifaces, 128u);
        vex_wr_u32_le(cd + 48u, sCur);
        vex_wr_u32_le(cd + 52u, ic);
        for (u32 ii = 0u; ii < ic; ii++) {
            u32 sIdx = vex_m_intern_str(mc, ifaces[ii]);
            u8 *sd = blob + strsTableOff + sCur * 8u;
            vex_wr_u32_le(sd + 0u, (*mc).strs[sIdx].off);
            vex_wr_u32_le(sd + 4u, (*mc).strs[sIdx].len);
            sCur = sCur + 1u;
        }

        u32 annotStart = sCur;
        u32 annotCnt = 0u;
        for (u32 ai = 0u; ai < (*tu).annotCount; ai++) {
            const VexVmAnnot *ae = &(*tu).annots[ai];
            if ((*ae).targetKind != 0u || (*ae).retention != 2u) {
                continue;
            }
            const char *aname = vex_m_name(tu, (*ae).nameIdx);
            u32 sIdx = vex_m_intern_str(mc, aname);
            u8 *sd = blob + strsTableOff + sCur * 8u;
            vex_wr_u32_le(sd + 0u, (*mc).strs[sIdx].off);
            vex_wr_u32_le(sd + 4u, (*mc).strs[sIdx].len);
            sCur = sCur + 1u;
            annotCnt = annotCnt + 1u;
        }
        vex_wr_u32_le(cd + 56u, annotStart);
        vex_wr_u32_le(cd + 60u, annotCnt);
        cIdx = cIdx + 1u;
    }
    (*mc).reflectBlob = blob;
    (*mc).reflectBytes = totalBytes;
}

/**
 * Checks whether a callee parameter uses the 16-byte register pair ABI.
 * @param mc           whole-image Mach-O context
 * @param tgtMethodIdx global method table index of callee
 * @param paramIdx     zero-based parameter index
 * @return true when parameter is a slice or object handle
 */
static bool vex_m_callee_param_is_pair(const VexMachoCtx *mc, u32 tgtMethodIdx, u32 paramIdx)
{
    if (!mc || tgtMethodIdx >= (*mc).methodCount) {
        return false;
    }
    const VexVmUnit *tu = (*mc).mUnits[tgtMethodIdx];
    const VexVmMethod *tm = (*mc).methods[tgtMethodIdx];
    if (!tu || !tm || !(*tm).regTypes || paramIdx >= (*tm).regCount) {
        return false;
    }
    bool isSl = ((*tm).regTypes[paramIdx].flags & VEX_CREG_SLICE) != 0u;
    const char * tn = vex_m_name(tu, (*tm).regTypes[paramIdx].typeIdx);
    u8 kind = vex_m_type_kind(tn, isSl);
    return vex_m_is_pair_kind(kind);
}

static u32 vex_m_find_method(const VexMachoCtx *mc, const VexVmUnit *prefer,
                             const char * clsName, const char * fnName, u32 nArgs)
{
    u32 fallback = 0xFFFFFFFFu;
    if (clsName && clsName[0] != '\0') {
        clsName = vex_m_canonical_class(clsName);
        for (u32 i = 0u; i < (*mc).methodCount; i++) {
            const VexVmUnit *u = (*mc).mUnits[i];
            if (((*u).className && vex_cstr_eq((*u).className, clsName)) ||
                ((*u).symbolPrefix && vex_cstr_eq((*u).symbolPrefix, clsName))) {
                if (vex_cstr_eq(vex_m_name(u, (*(*mc).methods[i]).nameIdx), fnName)) {
                    if ((u32) (*(*mc).methods[i]).paramCount == nArgs) {
                        return i;
                    }
                    if (fallback == 0xFFFFFFFFu) {
                        fallback = i;
                    }
                }
            }
        }
        if (fallback != 0xFFFFFFFFu) {
            return fallback;
        }
    }
    if (prefer) {
        for (u32 i = 0u; i < (*mc).methodCount; i++) {
            if ((*mc).mUnits[i] == prefer &&
                vex_cstr_eq(vex_m_name((*mc).mUnits[i], (*(*mc).methods[i]).nameIdx), fnName)) {
                if ((u32) (*(*mc).methods[i]).paramCount == nArgs) {
                    return i;
                }
                if (fallback == 0xFFFFFFFFu) {
                    fallback = i;
                }
            }
        }
        if (fallback != 0xFFFFFFFFu) {
            return fallback;
        }
    }
    for (u32 i = 0u; i < (*mc).methodCount; i++) {
        if (vex_cstr_eq(vex_m_name((*mc).mUnits[i], (*(*mc).methods[i]).nameIdx), fnName)) {
            if ((u32) (*(*mc).methods[i]).paramCount == nArgs) {
                return i;
            }
            if (fallback == 0xFFFFFFFFu) {
                fallback = i;
            }
        }
    }
    return fallback;
}

/**
 * Returns true when unit inherits from baseName via its parentTypeIdx chain.
 * @param mc       whole-image Mach-O context
 * @param u        candidate subclass unit
 * @param baseName target ancestor class name
 * @return true when u is a strict subclass of baseName
 */
static bool vex_m_unit_inherits_from(const VexMachoCtx *mc, const VexVmUnit *u, const char * baseName)
{
    if (!mc || !u || !baseName || baseName[0] == '\0') {
        return false;
    }
    const VexVmUnit *cur = u;
    for (u32 depth = 0u; depth < 16u && cur; depth++) {
        if ((*cur).parentTypeIdx == 0u) {
            return false;
        }
        const char * pn = vex_m_name(cur, (*cur).parentTypeIdx);
        if (!pn || pn[0] == '\0') {
            return false;
        }
        if (vex_cstr_eq(pn, baseName)) {
            return true;
        }
        cur = vex_m_find_unit_by_class(mc, pn);
    }
    return false;
}

/**
 * Resolves the most-specific method implementation along u's inheritance chain.
 * @param mc     whole-image Mach-O context
 * @param u      concrete starting unit
 * @param fnName method name
 * @param nArgs  call arity
 * @return method table index or 0xFFFFFFFFu when not found
 */
static u32 vex_m_find_method_in_chain(const VexMachoCtx *mc, const VexVmUnit *u,
                                      const char * fnName, u32 nArgs)
{
    const VexVmUnit *cur = u;
    for (u32 depth = 0u; depth < 16u && cur; depth++) {
        u32 fallback = 0xFFFFFFFFu;
        for (u32 i = 0u; i < (*mc).methodCount; i++) {
            if ((*mc).mUnits[i] == cur &&
                vex_cstr_eq(vex_m_name(cur, (*(*mc).methods[i]).nameIdx), fnName)) {
                if ((u32) (*(*mc).methods[i]).paramCount == nArgs) {
                    return i;
                }
                if (fallback == 0xFFFFFFFFu) {
                    fallback = i;
                }
            }
        }
        if (fallback != 0xFFFFFFFFu) {
            return fallback;
        }
        if ((*cur).parentTypeIdx == 0u) {
            break;
        }
        const char * pn = vex_m_name(cur, (*cur).parentTypeIdx);
        if (!pn || pn[0] == '\0') {
            break;
        }
        cur = vex_m_find_unit_by_class(mc, pn);
    }
    return 0xFFFFFFFFu;
}

static u32 vex_m_load_sv(VexArm64Buf *b, const VexMachoMState *st, u32 sv, u32 scratch)
{
    if (sv >= (*st).svCount) {
        vex_a64_movz(b, scratch, 0u, 0u);
        return scratch;
    }
    const VexMachoSv *s = &(*st).svs[sv];
    if ((*s).isFp != 0u) {
        if ((*s).physReg >= 0) {
            vex_a64_fmov_x_d(b, scratch, (u32) (*s).physReg);
            return scratch;
        }
        vex_a64_ldr_x_off(b, scratch, 31u, (u32) (*s).spillOff, 17u);
        return scratch;
    }
    if ((*s).physReg >= 0) {
        return (u32) (*s).physReg;
    }
    vex_a64_ldr_x_off(b, scratch, 31u, (u32) (*s).spillOff, 17u);
    return scratch;
}

static u32 vex_m_load_vreg(VexArm64Buf *b, const VexMachoMState *st, u16 vreg, u32 scratch)
{
    if (vreg < (*st).regCount && (*st).isConst[vreg]) {
        vex_a64_mov_imm64(b, scratch, (*st).constVal[vreg]);
        return scratch;
    }
    u32 sv = (*st).vregToSvLo[vreg];
    if (sv == 0xFFFFFFFFu) {
        vex_a64_movz(b, scratch, 0u, 0u);
        return scratch;
    }
    return vex_m_load_sv(b, st, sv, scratch);
}

static u32 vex_m_load_truthy(VexArm64Buf *b, const VexMachoMState *st, u16 vreg, u32 scratch)
{
    if (vreg < (*st).regCount) {
        u8 k = (*st).kinds[vreg];
        if ((k == 2u || k == 4u || k == 5u) && (*st).vregToSvHi[vreg] != 0xFFFFFFFFu) {
            return vex_m_load_sv(b, st, (*st).vregToSvHi[vreg], scratch);
        }
    }
    return vex_m_load_vreg(b, st, vreg, scratch);
}

static fn vex_m_load_vreg_into(VexArm64Buf *b, const VexMachoMState *st, u16 vreg, u32 dst)
{
    if (vreg < (*st).regCount && (*st).isConst[vreg]) {
        vex_a64_mov_imm64(b, dst, (*st).constVal[vreg]);
        return;
    }
    u32 sv = (*st).vregToSvLo[vreg];
    if (sv == 0xFFFFFFFFu) {
        vex_a64_movz(b, dst, 0u, 0u);
        return;
    }
    const VexMachoSv *s = &(*st).svs[sv];
    if ((*s).isFp != 0u) {
        if ((*s).physReg >= 0) {
            vex_a64_fmov_x_d(b, dst, (u32) (*s).physReg);
        } else {
            vex_a64_ldr_x_off(b, dst, 31u, (u32) (*s).spillOff, 17u);
        }
        return;
    }
    if ((*s).physReg >= 0) {
        vex_a64_mov_reg(b, dst, (u32) (*s).physReg);
    } else {
        vex_a64_ldr_x_off(b, dst, 31u, (u32) (*s).spillOff, 17u);
    }
}

static fn vex_m_store_sv(VexArm64Buf *b, const VexMachoMState *st, u32 sv, u32 src)
{
    if (sv >= (*st).svCount) {
        return;
    }
    const VexMachoSv *s = &(*st).svs[sv];
    if ((*s).isFp != 0u) {
        if ((*s).physReg >= 0) {
            vex_a64_fmov_d_x(b, (u32) (*s).physReg, src);
        } else {
            vex_a64_str_x_off(b, src, 31u, (u32) (*s).spillOff, 17u);
        }
        return;
    }
    if ((*s).physReg >= 0) {
        vex_a64_mov_reg(b, (u32) (*s).physReg, src);
    } else {
        vex_a64_str_x_off(b, src, 31u, (u32) (*s).spillOff, 17u);
    }
}

static fn vex_m_store_pair_x0_x1(VexArm64Buf *b, const VexMachoMState *st, u32 dst)
{
    vex_a64_mov_reg(b, 9u, 0u);
    vex_a64_mov_reg(b, 10u, 1u);
    vex_m_store_sv(b, st, (*st).vregToSvLo[dst], 9u);
    if ((*st).vregToSvHi[dst] != 0xFFFFFFFFu) {
        vex_m_store_sv(b, st, (*st).vregToSvHi[dst], 10u);
    }
}

static u32 vex_m_dst_sv(const VexMachoMState *st, u32 sv, u32 scratch)
{
    if (sv >= (*st).svCount) {
        return scratch;
    }
    const VexMachoSv *s = &(*st).svs[sv];
    if ((*s).isFp != 0u) {
        return scratch;
    }
    return (*s).physReg >= 0 ? (u32) (*s).physReg : scratch;
}

/**
 * Loads a floating-point virtual register into a D register, returning its physical FP register directly when resident.
 * @param b         ARM64 code buffer
 * @param st        per-method compilation state
 * @param vreg      virtual register index
 * @param fpScratch scratch D register (0..3) used if spilled or bridged from GPR
 * @return D register number holding the f64 value
 */
static u32 vex_m_load_fp(VexArm64Buf *b, const VexMachoMState *st, u16 vreg, u32 fpScratch)
{
    if (vreg < (*st).regCount) {
        u32 sv = (*st).vregToSvLo[vreg];
        if (sv < (*st).svCount && (*st).svs[sv].isFp != 0u) {
            const VexMachoSv *s = &(*st).svs[sv];
            if ((*s).physReg >= 0) {
                return (u32) (*s).physReg;
            }
            vex_a64_ldr_d_off(b, fpScratch, 31u, (u32) (*s).spillOff, 17u);
            return fpScratch;
        }
    }
    u32 xr = vex_m_load_vreg(b, st, vreg, 16u);
    vex_a64_fmov_d_x(b, fpScratch, xr);
    return fpScratch;
}

/**
 * Returns the destination D register for a floating-point virtual register.
 * @param st        per-method compilation state
 * @param vreg      virtual register index
 * @param fpScratch scratch D register returned when spilled or non-FP
 * @return target D register number
 */
static u32 vex_m_dst_fp(const VexMachoMState *st, u16 vreg, u32 fpScratch)
{
    if (vreg < (*st).regCount) {
        u32 sv = (*st).vregToSvLo[vreg];
        if (sv < (*st).svCount && (*st).svs[sv].isFp != 0u && (*st).svs[sv].physReg >= 0) {
            return (u32) (*st).svs[sv].physReg;
        }
    }
    return fpScratch;
}

/**
 * Stores a D register value into a virtual register (FP register, stack spill, or GPR bridge).
 * @param b     ARM64 code buffer
 * @param st    per-method compilation state
 * @param vreg  destination virtual register index
 * @param fpSrc source D register number
 */
static fn vex_m_store_fp(VexArm64Buf *b, const VexMachoMState *st, u16 vreg, u32 fpSrc)
{
    if (vreg >= (*st).regCount) {
        return;
    }
    u32 sv = (*st).vregToSvLo[vreg];
    if (sv >= (*st).svCount) {
        return;
    }
    const VexMachoSv *s = &(*st).svs[sv];
    if ((*s).isFp != 0u) {
        if ((*s).physReg >= 0) {
            if ((u32) (*s).physReg != fpSrc) {
                vex_a64_fmov_d_d(b, (u32) (*s).physReg, fpSrc);
            }
        } else {
            vex_a64_str_d_off(b, fpSrc, 31u, (u32) (*s).spillOff, 17u);
        }
        return;
    }
    vex_a64_fmov_x_d(b, 16u, fpSrc);
    vex_m_store_sv(b, st, sv, 16u);
}

static fn vex_m_add_patch(VexMachoMState *st, u32 instrIdx, u32 targetId, u8 kind, u8 cond, u8 reg)
{
    if ((*st).patchCount >= (*st).patchCap) {
        u32 nc = (*st).patchCap == 0u ? 64u : (*st).patchCap * 2u;
        VexArm64Patch *np = (VexArm64Patch *) realloc((*st).patches, (bytes) nc * sizeof(VexArm64Patch));
        if (!np) {
            return;
        }
        (*st).patches = np;
        (*st).patchCap = nc;
    }
    (*st).patches[(*st).patchCount].instrIdx = instrIdx;
    (*st).patches[(*st).patchCount].targetId = targetId;
    (*st).patches[(*st).patchCount].kind = kind;
    (*st).patches[(*st).patchCount].cond = cond;
    (*st).patches[(*st).patchCount].reg = reg;
    (*st).patchCount = (*st).patchCount + 1u;
}

/**
 * Emits a forward conditional branch to the method's shared cold trap tail.
 * @param b        ARM64 code buffer
 * @param st       per-method compilation state
 * @param trapCond condition under which execution traps
 */
static fn vex_m_emit_trap_if_cond(VexArm64Buf *b, VexMachoMState *st, VexArm64Cond trapCond)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_b_cond(b, trapCond, 0);
    vex_m_add_patch(st, idx, (*st).coldTrapLabel, 1u, 0u, 0u);
    (*st).hasColdTrap = true;
}

/**
 * Emits a forward CBZ branch to the method's shared cold trap tail.
 * @param b   ARM64 code buffer
 * @param st  per-method compilation state
 * @param reg GPR tested against zero
 */
static fn vex_m_emit_trap_if_zero(VexArm64Buf *b, VexMachoMState *st, u32 reg)
{
    u32 idx = vex_a64_pos(b);
    vex_a64_cbz(b, reg, 0);
    vex_m_add_patch(st, idx, (*st).coldTrapLabel, 2u, 0u, 0u);
    (*st).hasColdTrap = true;
}

static VexArm64Cond vex_m_cmp_cond(u8 op, bool isU, bool isFloat)
{
    if (op == VEX_OP_CMP_EQ_VAL) {
        return VEX_A64_EQ;
    }
    if (op == VEX_OP_CMP_NEQ_VAL) {
        return VEX_A64_NE;
    }
    if (isFloat) {
        if (op == VEX_OP_CMP_LT_VAL) {
            return VEX_A64_MI;
        }
        if (op == VEX_OP_CMP_LTE_VAL) {
            return VEX_A64_LS;
        }
        if (op == VEX_OP_CMP_GT_VAL) {
            return VEX_A64_GT;
        }
        return VEX_A64_GE;
    }
    if (op == VEX_OP_CMP_LT_VAL) {
        return isU ? VEX_A64_LO : VEX_A64_LT;
    }
    if (op == VEX_OP_CMP_LTE_VAL) {
        return isU ? VEX_A64_LS : VEX_A64_LE;
    }
    if (op == VEX_OP_CMP_GT_VAL) {
        return isU ? VEX_A64_HI : VEX_A64_GT;
    }
    return isU ? VEX_A64_HS : VEX_A64_GE;
}

static bool vex_m_is_cmp(u8 op)
{
    return op >= VEX_OP_CMP_EQ_VAL && op <= VEX_OP_CMP_GTE_VAL;
}

static fn vex_m_touch(const VexMachoMState *st, u16 vreg, u32 pc, u64 w)
{
    if (vreg >= (*st).regCount) {
        return;
    }
    u32 lo = (*st).vregToSvLo[vreg];
    if (lo != 0xFFFFFFFFu) {
        if (pc < (*st).svs[lo].startPc) {
            (*st).svs[lo].startPc = pc;
        }
        if (pc > (*st).svs[lo].endPc) {
            (*st).svs[lo].endPc = pc;
        }
        (*st).svs[lo].weight = (*st).svs[lo].weight + w;
    }
    u32 hi = (*st).vregToSvHi[vreg];
    if (hi != 0xFFFFFFFFu) {
        if (pc < (*st).svs[hi].startPc) {
            (*st).svs[hi].startPc = pc;
        }
        if (pc > (*st).svs[hi].endPc) {
            (*st).svs[hi].endPc = pc;
        }
        (*st).svs[hi].weight = (*st).svs[hi].weight + w;
    }
}

/**
 * Returns the fixed bit width (`1..64`) for a `bitN` primitive type name, or `0` otherwise.
 * @param tn Vex type name
 * @return bit width (`1`, `2`, `4`, `8`, `16`, `32`, `64`), or `0`
 */
static u32 vex_m_bit_width(const char *tn)
{
    if (!tn) {
        return 0u;
    }
    if (vex_cstr_eq(tn, "bit1")) {
        return 1u;
    }
    if (vex_cstr_eq(tn, "bit2")) {
        return 2u;
    }
    if (vex_cstr_eq(tn, "bit4")) {
        return 4u;
    }
    if (vex_cstr_eq(tn, "bit8")) {
        return 8u;
    }
    if (vex_cstr_eq(tn, "bit16")) {
        return 16u;
    }
    if (vex_cstr_eq(tn, "bit32")) {
        return 32u;
    }
    if (vex_cstr_eq(tn, "bit64")) {
        return 64u;
    }
    return 0u;
}

/**
 * Maps a GPU capability opcode to its pure-Vex `Metal` driver method name and arity.
 * @param capOp    VEX_CAP_OP_GPU_* opcode
 * @param outArity output parameter count (nullable)
 * @return method name on `Metal`, or nullptr if not a GPU capability op
 */
static const char *vex_m_gpu_cap_method_name(u16 capOp, u32 *outArity)
{
    u32 arity = 0u;
    const char *name = nullptr;
    switch (capOp) {
        case VEX_CAP_OP_GPU_IS_AVAILABLE:     name = "isAvailable";            arity = 0u; break;
        case VEX_CAP_OP_GPU_DEVICE_CREATE:    name = "deviceCreate";           arity = 0u; break;
        case VEX_CAP_OP_GPU_DEVICE_DESTROY:   name = "deviceDestroy";          arity = 1u; break;
        case VEX_CAP_OP_GPU_DEVICE_NAME:      name = "deviceName";             arity = 1u; break;
        case VEX_CAP_OP_GPU_WAIT_IDLE:        name = "deviceWaitIdle";         arity = 1u; break;
        case VEX_CAP_OP_GPU_BUFFER_ALLOC:     name = "bufferAlloc";            arity = 2u; break;
        case VEX_CAP_OP_GPU_BUFFER_FREE:      name = "bufferFree";             arity = 1u; break;
        case VEX_CAP_OP_GPU_BUFFER_SIZE:      name = "bufferSize";             arity = 1u; break;
        case VEX_CAP_OP_GPU_BUFFER_WRITE:     name = "bufferWrite";            arity = 5u; break;
        case VEX_CAP_OP_GPU_BUFFER_READ:      name = "bufferRead";             arity = 5u; break;
        case VEX_CAP_OP_GPU_DISPATCH_1D:      name = "computeDispatch1DAuto";  arity = 5u; break;
        case VEX_CAP_OP_GPU_PIPELINE_DESTROY: name = "computePipelineDestroy"; arity = 1u; break;
        default: break;
    }
    if (outArity) {
        *outArity = arity;
    }
    return name;
}

static bool vex_m_instr_calls(const VexMachoCtx *mc, const VexVmUnit *u, const VexVmMethod *m, const VexVmInstr *ins)
{
    u8 op = (*ins).op;
    u8 fl = (*ins).flags;
    if (op == VEX_OP_ALLOC_OBJ_VAL || op == VEX_OP_ALLOC_SLICE_VAL ||
        op == VEX_OP_DECONSTRUCT_VAL || op == VEX_OP_CALL_LOCAL_VAL ||
        op == VEX_OP_CALL_CLASS_VAL || op == VEX_OP_CALL_BUILTIN_VAL ||
        op == VEX_OP_CALL_EXTERN_VAL || op == VEX_OP_CALL_INDIRECT_VAL ||
        op == VEX_OP_CALL_CAP_VAL || op == VEX_OP_GPU_FROM_DISCRETE_VAL ||
        op == VEX_OP_TRAP_VAL) {
        return true;
    }
    if (op == VEX_OP_GET_FIELD_VAL || op == VEX_OP_SET_FIELD_VAL) {
        return mc && (*mc).usesSoa;
    }
    if (op == VEX_OP_DIV_VAL &&
        (vex_m_reg_is_fix64(u, m, (*ins).dst) || vex_m_reg_is_fix64(u, m, (*ins).a))) {
        return true;
    }
    if ((op == VEX_OP_DIV_VAL || op == VEX_OP_MOD_VAL) &&
        (fl & VEX_CIFLAG_PROVED_DIV) == 0u) {
        return true;
    }
    if ((op == VEX_OP_ADD_VAL || op == VEX_OP_SUB_VAL ||
         op == VEX_OP_MUL_VAL || op == VEX_OP_DIV_VAL) &&
        (vex_m_vec_lanes(u, m, (*ins).dst) >= 2u || vex_m_vec_lanes(u, m, (*ins).a) >= 2u)) {
        return true;
    }
    if (op == VEX_OP_INDEX_GET_VAL) {
        return (fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u;
    }
    if (op == VEX_OP_INDEX_SET_VAL) {
        if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
            return true;
        }
        if (mc && (*mc).usesSoa && vex_m_elem_size_for_reg(u, m, (*ins).dst, (*ins).c) == 16u) {
            return true;
        }
        return false;
    }
    if (op == VEX_OP_SLICE_SUB_VAL) {
        return (fl & VEX_CIFLAG_PROVED_SLICE) == 0u;
    }
    if (op == VEX_OP_BIT_WINDOW_VAL) {
        return (fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u;
    }
    if ((op == VEX_OP_CMP_EQ_VAL || op == VEX_OP_CMP_NEQ_VAL) &&
        (*ins).a < (*m).regCount && (*m).regTypes) {
        const char * tn = vex_m_name(u, (*m).regTypes[(*ins).a].typeIdx);
        return vex_cstr_eq(tn, "string") || vex_cstr_eq(tn, "str");
    }
    return false;
}

/**
 * Loads a sub-value into dst while reading x11..x15 from the saved NEON scratch area.
 * @param b   ARM64 code buffer
 * @param st  per-method compilation state
 * @param sv  sub-value index
 * @param dst destination GPR
 */
static fn vex_m_vec_load_sv_into(VexArm64Buf *b, const VexMachoMState *st, u32 sv, u32 dst)
{
    const VexMachoSv *s = &(*st).svs[sv];
    if ((*s).isFp != 0u) {
        if ((*s).physReg >= 0) {
            vex_a64_fmov_x_d(b, dst, (u32) (*s).physReg);
            return;
        }
        vex_a64_ldr_x_off(b, dst, 31u, (u32) (*s).spillOff, 17u);
        return;
    }
    if ((*s).physReg >= 11 && (*s).physReg <= 15) {
        u32 slotOff = (*st).vecScratchOff + (u32) ((*s).physReg - 11) * 8u;
        vex_a64_ldr_x_off(b, dst, 31u, slotOff, 17u);
        return;
    }
    if ((*s).physReg >= 0) {
        if ((u32) (*s).physReg != dst) {
            vex_a64_mov_reg(b, dst, (u32) (*s).physReg);
        }
        return;
    }
    vex_a64_ldr_x_off(b, dst, 31u, (u32) (*s).spillOff, 17u);
}

/**
 * Loads a virtual register low half into dst safely during NEON prologue setup.
 * @param b    ARM64 code buffer
 * @param st   per-method compilation state
 * @param vreg virtual register index
 * @param dst  destination GPR
 */
static fn vex_m_vec_load_vreg_into(VexArm64Buf *b, const VexMachoMState *st, u16 vreg, u32 dst)
{
    if (vreg < (*st).regCount && (*st).isConst[vreg]) {
        vex_a64_mov_imm64(b, dst, (*st).constVal[vreg]);
        return;
    }
    u32 sv = (*st).vregToSvLo[vreg];
    if (sv == 0xFFFFFFFFu) {
        vex_a64_movz(b, dst, 0u, 0u);
        return;
    }
    vex_m_vec_load_sv_into(b, st, sv, dst);
}

/**
 * Checks whether an arithmetic opcode is supported by 128-bit ARM64 NEON for the given element type.
 * @param op       bytecode arithmetic opcode
 * @param elemSize element byte width (4 or 8)
 * @param elemKind element storage kind (0=signed int, 1=unsigned int, 3=f64)
 * @return true when NEON supports this operation
 */
static bool vex_m_vec_op_supported(u8 op, u8 elemSize, u8 elemKind)
{
    if (elemKind == 3u && (elemSize == 8u || elemSize == 4u)) {
        return op == VEX_OP_ADD_VAL || op == VEX_OP_SUB_VAL ||
               op == VEX_OP_MUL_VAL || op == VEX_OP_DIV_VAL;
    }
    if ((elemKind == 0u || elemKind == 1u) && elemSize == 8u) {
        return op == VEX_OP_ADD_VAL || op == VEX_OP_SUB_VAL;
    }
    if ((elemKind == 0u || elemKind == 1u) && elemSize == 4u) {
        return op == VEX_OP_ADD_VAL || op == VEX_OP_SUB_VAL || op == VEX_OP_MUL_VAL;
    }
    return false;
}

/**
 * Looks up a virtual register in the single-block symbolic value table.
 * @param vals  symbolic value array
 * @param count active entry count
 * @param vreg  virtual register to locate
 * @return index into vals, or -1 when absent
 */
static i32 vex_m_vec_find_val(const VexMachoVecVal *vals, u32 count, u16 vreg)
{
    for (u32 i = count; i > 0u; i--) {
        if (vals[i - 1u].vreg == vreg) {
            return (i32) (i - 1u);
        }
    }
    return -1;
}

/**
 * Checks whether a virtual register is never used after endPc.
 * @param st    per-method compilation state
 * @param vreg  virtual register index
 * @param endPc bytecode PC of loop back-edge
 * @return true when vreg is dead after the loop
 */
static bool vex_m_vec_dead_after(const VexMachoMState *st, u16 vreg, u32 endPc)
{
    if (vreg >= (*st).regCount) {
        return false;
    }
    if ((*st).isConst[vreg]) {
        return true;
    }
    u32 lo = (*st).vregToSvLo[vreg];
    if (lo != 0xFFFFFFFFu && (*st).svs[lo].endPc > endPc) {
        return false;
    }
    u32 hi = (*st).vregToSvHi[vreg];
    if (hi != 0xFFFFFFFFu && (*st).svs[hi].endPc > endPc) {
        return false;
    }
    return true;
}

/**
 * Checks whether a virtual register is never written anywhere in [hdrPc, endPc].
 * @param st    per-method compilation state
 * @param vreg  virtual register index
 * @param hdrPc loop header PC
 * @param endPc loop back-edge PC
 * @return true when vreg is loop-invariant
 */
static bool vex_m_vec_is_invariant(const VexMachoMState *st, u16 vreg, u32 hdrPc, u32 endPc)
{
    if (vreg >= (*st).regCount) {
        return false;
    }
    const VexVmMethod *m = (*st).method;
    for (u32 pc = hdrPc; pc <= endPc; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        if (op == VEX_OP_NOP_VAL || op == VEX_OP_LABEL_VAL || op == VEX_OP_JMP_VAL ||
            op == VEX_OP_BR_IF_FALSE_VAL || op == VEX_OP_RET_VAL || op == VEX_OP_RET_VOID_VAL ||
            op == VEX_OP_TRAP_VAL || op == VEX_OP_ARG_VAL || op == VEX_OP_DECONSTRUCT_VAL ||
            op == VEX_OP_SECURE_WIPE_VAL ||
            op == VEX_OP_INDEX_SET_VAL || op == VEX_OP_SET_FIELD_VAL || op == VEX_OP_SET_MODVAR_VAL) {
            continue;
        }
        if ((*ins).dst == vreg) {
            return false;
        }
    }
    return true;
}

/**
 * Checks whether a virtual register represents a compile-time integer constant equal to 1.
 * @param st      per-method compilation state
 * @param vreg    virtual register index
 * @param hdrPc   loop header PC
 * @param endPc   loop back-edge PC
 * @param oneDefPc optional output PC if defined by a body CONST_I64 1
 * @return true when vreg holds constant 1
 */
static bool vex_m_vec_is_const_one(const VexMachoMState *st, u16 vreg, u32 hdrPc, u32 endPc, u32 *oneDefPc)
{
    if (oneDefPc) {
        *oneDefPc = 0xFFFFFFFFu;
    }
    if (vreg >= (*st).regCount) {
        return false;
    }
    if ((*st).isConst[vreg] && (*st).constVal[vreg] == 1u) {
        return true;
    }
    const VexVmMethod *m = (*st).method;
    u32 foundPc = 0xFFFFFFFFu;
    u32 defs = 0u;
    for (u32 pc = hdrPc; pc <= endPc; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        if ((*ins).op == VEX_OP_CONST_I64_VAL && (*ins).dst == vreg) {
            if ((*ins).imm != 1u) {
                return false;
            }
            foundPc = pc;
            defs = defs + 1u;
        }
    }
    if (defs == 1u && foundPc != 0xFFFFFFFFu && vex_m_vec_dead_after(st, vreg, endPc)) {
        if (oneDefPc) {
            *oneDefPc = foundPc;
        }
        return true;
    }
    return false;
}

/**
 * Recognizes single-block counted slice loops eligible for ARM64 NEON 128-bit auto-vectorization.
 * @param st    per-method compilation state
 * @param hdrPc bytecode PC of loop header LABEL instruction
 * @param out   receives populated loop descriptor on match
 * @return true when the loop matches a supported NEON vectorization kernel
 */
static bool vex_m_match_vec_loop(const VexMachoMState *st, u32 hdrPc, VexMachoVecLoop *out)
{
    const VexVmMethod *m = (*st).method;
    const VexVmUnit *unit = (*st).unit;
    u32 n = (*m).instrCount;
    u16 rc = (*st).regCount;
    if (!out || hdrPc >= n || (*m).instrs[hdrPc].op != VEX_OP_LABEL_VAL) {
        return false;
    }
    u16 hdrLbl = (*m).instrs[hdrPc].dst;
    if (hdrLbl >= (*m).labelCount) {
        return false;
    }

    u32 endPc = 0u;
    u32 backCount = 0u;
    for (u32 pc = hdrPc + 1u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        if (((*ins).op == VEX_OP_JMP_VAL || (*ins).op == VEX_OP_BR_IF_FALSE_VAL) &&
            (*ins).dst == hdrLbl) {
            if ((*ins).op == VEX_OP_JMP_VAL) {
                endPc = pc;
                backCount = backCount + 1u;
            } else {
                return false;
            }
        }
    }
    if (backCount != 1u || endPc <= hdrPc + 3u || endPc - hdrPc > 40u) {
        return false;
    }

    u32 cur = hdrPc + 1u;
    while (cur < endPc && (*m).instrs[cur].op == VEX_OP_NOP_VAL) {
        cur = cur + 1u;
    }
    bool limitIsSliceLen = false;
    u16 limitSliceReg = 0u;
    u16 limitTmpReg = 0xFFFFu;
    if (cur < endPc && (*m).instrs[cur].op == VEX_OP_SLICE_LEN_VAL) {
        u16 sl = (*m).instrs[cur].a;
        u16 ld = (*m).instrs[cur].dst;
        if (sl >= rc || ld >= rc || (*st).kinds[sl] != 4u ||
            !vex_m_vec_is_invariant(st, sl, hdrPc, endPc)) {
            return false;
        }
        limitIsSliceLen = true;
        limitSliceReg = sl;
        limitTmpReg = ld;
        cur = cur + 1u;
        while (cur < endPc && (*m).instrs[cur].op == VEX_OP_NOP_VAL) {
            cur = cur + 1u;
        }
    }
    if (cur + 1u >= endPc || (*m).instrs[cur].op != VEX_OP_CMP_LT_VAL) {
        return false;
    }
    u16 cmpDst = (*m).instrs[cur].dst;
    u16 idxReg = (*m).instrs[cur].a;
    u16 limitReg = (*m).instrs[cur].b;
    if (idxReg >= rc || limitReg >= rc || (*st).kinds[idxReg] > 1u || (*st).isConst[idxReg]) {
        return false;
    }
    if (limitIsSliceLen) {
        if (limitReg != limitTmpReg || !vex_m_vec_dead_after(st, limitTmpReg, endPc)) {
            return false;
        }
    } else {
        if ((*st).kinds[limitReg] > 1u || !vex_m_vec_is_invariant(st, limitReg, hdrPc, endPc)) {
            return false;
        }
    }

    cur = cur + 1u;
    while (cur < endPc && (*m).instrs[cur].op == VEX_OP_NOP_VAL) {
        cur = cur + 1u;
    }
    if (cur >= endPc || (*m).instrs[cur].op != VEX_OP_BR_IF_FALSE_VAL ||
        (*m).instrs[cur].a != cmpDst) {
        return false;
    }
    u16 exitLbl = (*m).instrs[cur].dst;
    if (exitLbl >= (*m).labelCount || (*m).labelPcs[exitLbl] <= endPc) {
        return false;
    }
    if (!vex_m_vec_dead_after(st, cmpDst, endPc)) {
        return false;
    }
    u32 bodyStart = cur + 1u;

    u32 stepEnd = endPc - 1u;
    while (stepEnd > bodyStart &&
           ((*m).instrs[stepEnd].op == VEX_OP_NOP_VAL ||
            ((*m).instrs[stepEnd].op == VEX_OP_LABEL_VAL &&
             (*m).instrs[stepEnd].dst < (*m).labelCount &&
             (*st).labelRefs[(*m).instrs[stepEnd].dst] == 0u))) {
        stepEnd = stepEnd - 1u;
    }
    u32 stepStart = stepEnd;
    u32 oneDefPc = 0xFFFFFFFFu;
    if ((*m).instrs[stepEnd].op == VEX_OP_ADD_VAL &&
        (*m).instrs[stepEnd].dst == idxReg &&
        (*m).instrs[stepEnd].a == idxReg &&
        vex_m_vec_is_const_one(st, (*m).instrs[stepEnd].b, hdrPc, endPc, &oneDefPc)) {
        stepStart = stepEnd;
    } else if ((*m).instrs[stepEnd].op == VEX_OP_MOV_VAL &&
               (*m).instrs[stepEnd].dst == idxReg &&
               stepEnd > bodyStart) {
        u16 incTmp = (*m).instrs[stepEnd].a;
        u32 prev = stepEnd - 1u;
        while (prev > bodyStart &&
               ((*m).instrs[prev].op == VEX_OP_NOP_VAL ||
                ((*m).instrs[prev].op == VEX_OP_LABEL_VAL &&
                 (*m).instrs[prev].dst < (*m).labelCount &&
                 (*st).labelRefs[(*m).instrs[prev].dst] == 0u))) {
            prev = prev - 1u;
        }
        if ((*m).instrs[prev].op == VEX_OP_ADD_VAL &&
            (*m).instrs[prev].dst == incTmp &&
            (*m).instrs[prev].a == idxReg &&
            vex_m_vec_is_const_one(st, (*m).instrs[prev].b, hdrPc, endPc, &oneDefPc) &&
            vex_m_vec_dead_after(st, incTmp, endPc)) {
            stepStart = prev;
        } else {
            return false;
        }
    } else {
        return false;
    }
    if (oneDefPc != 0xFFFFFFFFu && oneDefPc < stepStart && oneDefPc >= bodyStart) {
        u32 prev = stepStart - 1u;
        while (prev > bodyStart &&
               ((*m).instrs[prev].op == VEX_OP_NOP_VAL ||
                ((*m).instrs[prev].op == VEX_OP_LABEL_VAL &&
                 (*m).instrs[prev].dst < (*m).labelCount &&
                 (*st).labelRefs[(*m).instrs[prev].dst] == 0u))) {
            prev = prev - 1u;
        }
        if (prev == oneDefPc) {
            stepStart = prev;
        }
    }
    if (stepStart <= bodyStart) {
        return false;
    }

    VexMachoVecVal vals[16];
    u32 valCount = 0u;
    bool hasStore = false;
    bool hasRed = false;
    u16 pendingRedTmp = 0xFFFFu;
    u16 pendingRedAcc = 0xFFFFu;
    u16 idxAlias = 0xFFFFu;
    VexMachoVecLoop cand;
    memset(&cand, 0, sizeof(cand));
    cand.limitIsSliceLen = limitIsSliceLen;
    cand.idxReg = idxReg;
    cand.limitReg = limitReg;
    cand.limitSliceReg = limitSliceReg;
    cand.hdrPc = hdrPc;
    cand.endPc = endPc;

    for (u32 pc = bodyStart; pc < stepStart; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        if (op == VEX_OP_NOP_VAL) {
            continue;
        }
        if (op == VEX_OP_LABEL_VAL && (*ins).dst < (*m).labelCount && (*st).labelRefs[(*ins).dst] == 0u) {
            continue;
        }
        if (pc == oneDefPc) {
            continue;
        }
        if (op == VEX_OP_CONST_I64_VAL || op == VEX_OP_CONST_F64_VAL) {
            u16 cd = (*ins).dst;
            if (cd >= rc || cd == idxReg || cd == idxAlias || !vex_m_vec_dead_after(st, cd, endPc) || valCount >= 16u) {
                return false;
            }
            VexMachoVecVal *v = &vals[valCount++];
            memset(v, 0, sizeof(*v));
            (*v).tag = 5u;
            (*v).vreg = cd;
            (*v).elemKind = (op == VEX_OP_CONST_F64_VAL) ? 3u : (*st).kinds[cd];
            (*v).scalarIsImm = true;
            (*v).scalarImm = (*ins).imm;
            continue;
        }
        if (op == VEX_OP_INDEX_GET_VAL) {
            u16 dst = (*ins).dst;
            u16 sl = (*ins).a;
            u16 ix = (*ins).b;
            bool ixOk = (ix == idxReg) || (idxAlias != 0xFFFFu && ix == idxAlias);
            if (dst >= rc || sl >= rc || dst == idxReg || dst == idxAlias || !ixOk ||
                (*st).kinds[sl] != 4u || !vex_m_vec_is_invariant(st, sl, hdrPc, endPc) ||
                !vex_m_vec_dead_after(st, dst, endPc) || valCount >= 16u) {
                return false;
            }
            bytes esz = vex_m_elem_size_for_reg(unit, m, sl, (*ins).c);
            u8 ek = (*st).kinds[dst];
            if ((esz != 4u && esz != 8u) || (ek == 3u && esz != 4u && esz != 8u) || (ek != 0u && ek != 1u && ek != 3u)) {
                return false;
            }
            VexMachoVecVal *v = &vals[valCount++];
            memset(v, 0, sizeof(*v));
            (*v).tag = 1u;
            (*v).vreg = dst;
            (*v).sliceA = sl;
            (*v).elemSize = (u8) esz;
            (*v).elemKind = ek;
            continue;
        }
        if (op == VEX_OP_ADD_VAL || op == VEX_OP_SUB_VAL ||
            op == VEX_OP_MUL_VAL || op == VEX_OP_DIV_VAL) {
            u16 dst = (*ins).dst;
            u16 la = (*ins).a;
            u16 lb = (*ins).b;
            if (dst >= rc || la >= rc || lb >= rc || dst == idxReg || dst == idxAlias) {
                return false;
            }
            i32 ia = vex_m_vec_find_val(vals, valCount, la);
            i32 ib = vex_m_vec_find_val(vals, valCount, lb);

            bool aIsLoadOrProd = (ia >= 0 && (vals[ia].tag == 1u || (vals[ia].tag == 2u && vals[ia].op == VEX_OP_MUL_VAL)));
            bool bIsLoadOrProd = (ib >= 0 && (vals[ib].tag == 1u || (vals[ib].tag == 2u && vals[ib].op == VEX_OP_MUL_VAL)));

            if (op == VEX_OP_ADD_VAL && !hasStore && !hasRed && pendingRedTmp == 0xFFFFu &&
                ((ia < 0 && bIsLoadOrProd) || (ib < 0 && aIsLoadOrProd))) {
                u16 accCand = (ia < 0) ? la : lb;
                const VexMachoVecVal *term = (ia < 0) ? &vals[ib] : &vals[ia];
                if (accCand != idxReg && !(*st).isConst[accCand] &&
                    (*st).kinds[accCand] == (*term).elemKind &&
                    ((*term).tag == 1u || ((*term).elemKind == 3u || (*term).elemSize == 4u))) {
                    bool directAcc = (dst == accCand);
                    bool movAcc = (!directAcc && pc + 1u < stepStart &&
                                   (*m).instrs[pc + 1u].op == VEX_OP_MOV_VAL &&
                                   (*m).instrs[pc + 1u].a == dst &&
                                   (*m).instrs[pc + 1u].dst == accCand &&
                                   vex_m_vec_dead_after(st, dst, endPc));
                    if (directAcc || movAcc) {
                        cand.kind = ((*term).tag == 1u) ? 4u : 5u;
                        cand.op = VEX_OP_ADD_VAL;
                        cand.elemSize = (*term).elemSize;
                        cand.elemKind = (*term).elemKind;
                        cand.lanes = (u8) (16u / (*term).elemSize);
                        cand.srcASlice = (*term).sliceA;
                        cand.srcBSlice = (*term).sliceB;
                        cand.accReg = accCand;
                        if (directAcc) {
                            hasRed = true;
                        } else {
                            pendingRedTmp = dst;
                            pendingRedAcc = accCand;
                        }
                        continue;
                    }
                }
            }

            if (!vex_m_vec_dead_after(st, dst, endPc) || valCount >= 16u) {
                return false;
            }
            if (ia >= 0 && ib >= 0 && vals[ia].tag == 1u && vals[ib].tag == 1u) {
                if (vals[ia].elemSize != vals[ib].elemSize || vals[ia].elemKind != vals[ib].elemKind ||
                    !vex_m_vec_op_supported(op, vals[ia].elemSize, vals[ia].elemKind)) {
                    return false;
                }
                VexMachoVecVal *v = &vals[valCount++];
                memset(v, 0, sizeof(*v));
                (*v).tag = 2u;
                (*v).op = op;
                (*v).vreg = dst;
                (*v).sliceA = vals[ia].sliceA;
                (*v).sliceB = vals[ib].sliceA;
                (*v).elemSize = vals[ia].elemSize;
                (*v).elemKind = vals[ia].elemKind;
                continue;
            }
            if (op == VEX_OP_ADD_VAL && ia >= 0 && ib >= 0 &&
                ((vals[ia].tag == 1u && vals[ib].tag == 3u && vals[ib].op == VEX_OP_MUL_VAL) ||
                 (vals[ib].tag == 1u && vals[ia].tag == 3u && vals[ia].op == VEX_OP_MUL_VAL))) {
                const VexMachoVecVal *yVal = (vals[ia].tag == 1u) ? &vals[ia] : &vals[ib];
                const VexMachoVecVal *mulVal = (vals[ia].tag == 1u) ? &vals[ib] : &vals[ia];
                if ((*yVal).elemSize == (*mulVal).elemSize && (*yVal).elemKind == (*mulVal).elemKind &&
                    ((*yVal).elemKind == 3u || (*yVal).elemSize == 4u)) {
                    VexMachoVecVal *v = &vals[valCount++];
                    memset(v, 0, sizeof(*v));
                    (*v).tag = 4u;
                    (*v).op = VEX_OP_ADD_VAL;
                    (*v).vreg = dst;
                    (*v).sliceA = (*mulVal).sliceA;
                    (*v).sliceB = (*yVal).sliceA;
                    (*v).scalarReg = (*mulVal).scalarReg;
                    (*v).scalarIsImm = (*mulVal).scalarIsImm;
                    (*v).scalarImm = (*mulVal).scalarImm;
                    (*v).elemSize = (*yVal).elemSize;
                    (*v).elemKind = (*yVal).elemKind;
                    continue;
                }
                return false;
            }

            bool leftLoad = (ia >= 0 && vals[ia].tag == 1u);
            bool rightLoad = (ib >= 0 && vals[ib].tag == 1u);
            if (leftLoad != rightLoad) {
                const VexMachoVecVal *ldv = leftLoad ? &vals[ia] : &vals[ib];
                u16 scReg = leftLoad ? lb : la;
                i32 scIdx = leftLoad ? ib : ia;
                bool scOk = false;
                bool scIsImm = false;
                u64 scImm = 0u;
                if (scIdx >= 0 && vals[scIdx].tag == 5u && vals[scIdx].elemKind == (*ldv).elemKind) {
                    scOk = true;
                    scIsImm = true;
                    scImm = vals[scIdx].scalarImm;
                } else if (scIdx < 0 && scReg != idxReg &&
                           (*st).kinds[scReg] == (*ldv).elemKind &&
                           vex_m_vec_is_invariant(st, scReg, hdrPc, endPc)) {
                    scOk = true;
                }
                if (!scOk || !vex_m_vec_op_supported(op, (*ldv).elemSize, (*ldv).elemKind)) {
                    return false;
                }
                VexMachoVecVal *v = &vals[valCount++];
                memset(v, 0, sizeof(*v));
                (*v).tag = 3u;
                (*v).op = op;
                (*v).vreg = dst;
                (*v).sliceA = (*ldv).sliceA;
                (*v).scalarReg = scReg;
                (*v).scalarFirst = !leftLoad;
                (*v).scalarIsImm = scIsImm;
                (*v).scalarImm = scImm;
                (*v).elemSize = (*ldv).elemSize;
                (*v).elemKind = (*ldv).elemKind;
                continue;
            }
            return false;
        }
        if (op == VEX_OP_MOV_VAL) {
            u16 dst = (*ins).dst;
            u16 src = (*ins).a;
            if (pendingRedTmp != 0xFFFFu && src == pendingRedTmp && dst == pendingRedAcc) {
                pendingRedTmp = 0xFFFFu;
                hasRed = true;
                continue;
            }
            if (src == idxReg && idxAlias == 0xFFFFu && dst < rc && dst != idxReg &&
                (*st).kinds[dst] <= 1u && vex_m_vec_dead_after(st, dst, endPc)) {
                idxAlias = dst;
                continue;
            }
            i32 isrc = vex_m_vec_find_val(vals, valCount, src);
            if (isrc >= 0 && dst < rc && dst != idxReg && dst != idxAlias &&
                vex_m_vec_dead_after(st, dst, endPc) && valCount < 16u) {
                vals[valCount] = vals[isrc];
                vals[valCount].vreg = dst;
                valCount = valCount + 1u;
                continue;
            }
            return false;
        }
        if (op == VEX_OP_INDEX_SET_VAL) {
            u16 dsl = (*ins).dst;
            u16 ix = (*ins).a;
            u16 vr = (*ins).b;
            bool ixOk = (ix == idxReg) || (idxAlias != 0xFFFFu && ix == idxAlias);
            if (hasStore || hasRed || pendingRedTmp != 0xFFFFu ||
                dsl >= rc || !ixOk || (*st).kinds[dsl] != 4u ||
                !vex_m_vec_is_invariant(st, dsl, hdrPc, endPc)) {
                return false;
            }
            i32 iv = vex_m_vec_find_val(vals, valCount, vr);
            if (iv < 0) {
                return false;
            }
            const VexMachoVecVal *v = &vals[iv];
            bytes dsz = vex_m_elem_size_for_reg(unit, m, dsl, (*ins).c);
            if (dsz != (bytes) (*v).elemSize) {
                return false;
            }
            if ((*v).tag == 2u) {
                cand.kind = 1u;
                cand.op = (*v).op;
                cand.elemSize = (*v).elemSize;
                cand.elemKind = (*v).elemKind;
                cand.lanes = (u8) (16u / (*v).elemSize);
                cand.dstSlice = dsl;
                cand.srcASlice = (*v).sliceA;
                cand.srcBSlice = (*v).sliceB;
                hasStore = true;
                continue;
            }
            if ((*v).tag == 3u) {
                cand.kind = 2u;
                cand.op = (*v).op;
                cand.elemSize = (*v).elemSize;
                cand.elemKind = (*v).elemKind;
                cand.lanes = (u8) (16u / (*v).elemSize);
                cand.scalarFirst = (*v).scalarFirst;
                cand.scalarIsImm = (*v).scalarIsImm;
                cand.scalarImm = (*v).scalarImm;
                cand.dstSlice = dsl;
                cand.srcASlice = (*v).sliceA;
                cand.scalarReg = (*v).scalarReg;
                hasStore = true;
                continue;
            }
            if ((*v).tag == 4u && (*v).sliceB == dsl) {
                cand.kind = 3u;
                cand.op = VEX_OP_ADD_VAL;
                cand.elemSize = (*v).elemSize;
                cand.elemKind = (*v).elemKind;
                cand.lanes = (u8) (16u / (*v).elemSize);
                cand.scalarIsImm = (*v).scalarIsImm;
                cand.scalarImm = (*v).scalarImm;
                cand.dstSlice = dsl;
                cand.srcASlice = (*v).sliceA;
                cand.scalarReg = (*v).scalarReg;
                hasStore = true;
                continue;
            }
            return false;
        }
        return false;
    }

    if (pendingRedTmp != 0xFFFFu) {
        return false;
    }
    if (!hasStore && !hasRed) {
        return false;
    }
    *out = cand;
    return true;
}

/**
 * Emits a 128-bit ARM64 NEON elementwise arithmetic instruction.
 * @param b        ARM64 code buffer
 * @param op       bytecode arithmetic opcode
 * @param elemSize element byte width (4 or 8)
 * @param elemKind element storage kind (0=signed int, 1=unsigned int, 3=f64)
 * @param vd       destination vector register
 * @param vn       first source vector register
 * @param vm       second source vector register
 */
static fn vex_m_vec_emit_arith(VexArm64Buf *b, u8 op, u8 elemSize, u8 elemKind,
                               u32 vd, u32 vn, u32 vm)
{
    if (elemKind == 3u) {
        if (elemSize == 4u) {
            if (op == VEX_OP_ADD_VAL) {
                vex_a64_fadd_4s(b, vd, vn, vm);
            } else if (op == VEX_OP_SUB_VAL) {
                vex_a64_fsub_4s(b, vd, vn, vm);
            } else if (op == VEX_OP_MUL_VAL) {
                vex_a64_fmul_4s(b, vd, vn, vm);
            } else if (op == VEX_OP_DIV_VAL) {
                vex_a64_fdiv_4s(b, vd, vn, vm);
            }
            return;
        }
        if (op == VEX_OP_ADD_VAL) {
            vex_a64_fadd_2d(b, vd, vn, vm);
        } else if (op == VEX_OP_SUB_VAL) {
            vex_a64_fsub_2d(b, vd, vn, vm);
        } else if (op == VEX_OP_MUL_VAL) {
            vex_a64_fmul_2d(b, vd, vn, vm);
        } else if (op == VEX_OP_DIV_VAL) {
            vex_a64_fdiv_2d(b, vd, vn, vm);
        }
        return;
    }
    if (elemSize == 8u) {
        if (op == VEX_OP_ADD_VAL) {
            vex_a64_add_2d(b, vd, vn, vm);
        } else if (op == VEX_OP_SUB_VAL) {
            vex_a64_sub_2d(b, vd, vn, vm);
        }
        return;
    }
    if (op == VEX_OP_ADD_VAL) {
        vex_a64_add_4s(b, vd, vn, vm);
    } else if (op == VEX_OP_SUB_VAL) {
        vex_a64_sub_4s(b, vd, vn, vm);
    } else if (op == VEX_OP_MUL_VAL) {
        vex_a64_mul_4s(b, vd, vn, vm);
    }
}

/**
 * Emits a 128-bit ARM64 NEON fused multiply-accumulate (FMLA.2D, FMLA.4S, or MLA.4S).
 * @param b        ARM64 code buffer
 * @param elemSize element byte width (4 or 8)
 * @param elemKind element storage kind (0=signed int, 1=unsigned int, 3=float)
 * @param vd       accumulator and destination vector register
 * @param vn       first multiplicand vector register
 * @param vm       second multiplicand vector register
 */
static fn vex_m_vec_emit_fmla(VexArm64Buf *b, u8 elemSize, u8 elemKind,
                              u32 vd, u32 vn, u32 vm)
{
    if (elemKind == 3u) {
        if (elemSize == 4u) {
            vex_a64_fmla_4s(b, vd, vn, vm);
        } else {
            vex_a64_fmla_2d(b, vd, vn, vm);
        }
        return;
    }
    vex_a64_mla_4s(b, vd, vn, vm);
}

/**
 * Emits a 128-bit ARM64 NEON vector add for reduction accumulation and accumulator merging.
 * @param b        ARM64 code buffer
 * @param elemSize element byte width (4 or 8)
 * @param elemKind element storage kind (0=signed int, 1=unsigned int, 3=float)
 * @param vd       destination vector register
 * @param vn       first source vector register
 * @param vm       second source vector register
 */
static fn vex_m_vec_emit_red_add(VexArm64Buf *b, u8 elemSize, u8 elemKind,
                                 u32 vd, u32 vn, u32 vm)
{
    if (elemKind == 3u) {
        if (elemSize == 4u) {
            vex_a64_fadd_4s(b, vd, vn, vm);
        } else {
            vex_a64_fadd_2d(b, vd, vn, vm);
        }
        return;
    }
    if (elemSize == 8u) {
        vex_a64_add_2d(b, vd, vn, vm);
    } else {
        vex_a64_add_4s(b, vd, vn, vm);
    }
}

/**
 * Saves Q4..Q7 and Q16..Q19 into the 16-byte aligned NEON scratch save area before 4x unrolled loops.
 * @param b       ARM64 code buffer
 * @param baseOff frame offset of vecScratchOff
 */
static fn vex_m_vec_save_q8(VexArm64Buf *b, u32 baseOff)
{
    static const u32 qRegs[8] = {4u, 5u, 6u, 7u, 16u, 17u, 18u, 19u};
    u32 qOff = baseOff + 48u;
    if (qOff + 128u <= 65520u) {
        for (u32 i = 0u; i < 8u; i++) {
            vex_a64_str_q(b, qRegs[i], 31u, qOff + i * 16u);
        }
    } else {
        vex_a64_mov_imm64(b, 16u, (u64) qOff);
        vex_a64_add_reg(b, 16u, 31u, 16u);
        for (u32 i = 0u; i < 8u; i++) {
            vex_a64_str_q(b, qRegs[i], 16u, i * 16u);
        }
    }
}

/**
 * Restores Q4..Q7 and Q16..Q19 from the NEON scratch save area after 4x unrolled loops.
 * @param b       ARM64 code buffer
 * @param baseOff frame offset of vecScratchOff
 */
static fn vex_m_vec_restore_q8(VexArm64Buf *b, u32 baseOff)
{
    static const u32 qRegs[8] = {4u, 5u, 6u, 7u, 16u, 17u, 18u, 19u};
    u32 qOff = baseOff + 48u;
    if (qOff + 128u <= 65520u) {
        for (u32 i = 0u; i < 8u; i++) {
            vex_a64_ldr_q(b, qRegs[i], 31u, qOff + i * 16u);
        }
    } else {
        vex_a64_mov_imm64(b, 16u, (u64) qOff);
        vex_a64_add_reg(b, 16u, 31u, 16u);
        for (u32 i = 0u; i < 8u; i++) {
            vex_a64_ldr_q(b, qRegs[i], 16u, i * 16u);
        }
    }
}

/**
 * Emits a guarded ARM64 NEON 128-bit vectorized loop prefix that falls through to the scalar loop.
 * @param b  ARM64 code buffer
 * @param st per-method compilation state
 * @param vl matched loop descriptor
 */
static fn vex_m_emit_vec_loop(VexArm64Buf *b, const VexMachoMState *st, const VexMachoVecLoop *vl)
{
    u32 fbBranches[16];
    u32 fbCount = 0u;

    for (u32 k = 0u; k < 5u; k++) {
        vex_a64_str_x_off(b, 11u + k, 31u, (*st).vecScratchOff + k * 8u, 17u);
    }

    vex_m_vec_load_vreg_into(b, st, (*vl).idxReg, 9u);
    if ((*vl).limitIsSliceLen) {
        vex_m_vec_load_sv_into(b, st, (*st).vregToSvHi[(*vl).limitSliceReg], 10u);
    } else {
        vex_m_vec_load_vreg_into(b, st, (*vl).limitReg, 10u);
    }

    if ((*st).kinds[(*vl).idxReg] == 0u) {
        vex_a64_cmp_imm(b, 9u, 0u);
        fbBranches[fbCount++] = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_LT, 0);
    }
    vex_a64_cmp_reg(b, 9u, 10u);
    fbBranches[fbCount++] = vex_a64_pos(b);
    vex_a64_b_cond(b, VEX_A64_HS, 0);

    vex_a64_sub_reg(b, 14u, 10u, 9u);
    vex_a64_cmp_imm(b, 14u, (u32) (*vl).lanes);
    fbBranches[fbCount++] = vex_a64_pos(b);
    vex_a64_b_cond(b, VEX_A64_LO, 0);

    vex_a64_mov_imm64(b, 16u, ~((u64) (*vl).lanes - 1u));
    vex_a64_and_reg(b, 14u, 14u, 16u);
    vex_a64_add_reg(b, 16u, 9u, 14u);

    vex_m_vec_load_sv_into(b, st, (*st).vregToSvHi[(*vl).srcASlice], 17u);
    vex_a64_cmp_reg(b, 16u, 17u);
    fbBranches[fbCount++] = vex_a64_pos(b);
    vex_a64_b_cond(b, VEX_A64_HI, 0);

    if ((*vl).kind == 1u || (*vl).kind == 5u) {
        vex_m_vec_load_sv_into(b, st, (*st).vregToSvHi[(*vl).srcBSlice], 17u);
        vex_a64_cmp_reg(b, 16u, 17u);
        fbBranches[fbCount++] = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HI, 0);
    }
    if ((*vl).kind <= 3u) {
        vex_m_vec_load_sv_into(b, st, (*st).vregToSvHi[(*vl).dstSlice], 17u);
        vex_a64_cmp_reg(b, 16u, 17u);
        fbBranches[fbCount++] = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HI, 0);
    }

    u32 shift = ((*vl).elemSize == 8u) ? 3u : 2u;
    vex_a64_lsl_imm(b, 17u, 9u, shift);
    vex_a64_lsl_imm(b, 15u, 14u, shift);

    vex_m_vec_load_sv_into(b, st, (*st).vregToSvLo[(*vl).srcASlice], 12u);
    vex_a64_add_reg(b, 12u, 12u, 17u);
    if ((*vl).kind == 1u || (*vl).kind == 5u) {
        vex_m_vec_load_sv_into(b, st, (*st).vregToSvLo[(*vl).srcBSlice], 13u);
        vex_a64_add_reg(b, 13u, 13u, 17u);
    }
    if ((*vl).kind <= 3u) {
        vex_m_vec_load_sv_into(b, st, (*st).vregToSvLo[(*vl).dstSlice], 11u);
        vex_a64_add_reg(b, 11u, 11u, 17u);

        vex_a64_cmp_reg(b, 11u, 12u);
        u32 okSameA = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_EQ, 0);
        vex_a64_add_reg(b, 16u, 11u, 15u);
        vex_a64_cmp_reg(b, 16u, 12u);
        u32 okBeforeA = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_LS, 0);
        vex_a64_add_reg(b, 16u, 12u, 15u);
        vex_a64_cmp_reg(b, 16u, 11u);
        fbBranches[fbCount++] = vex_a64_pos(b);
        vex_a64_b_cond(b, VEX_A64_HI, 0);
        u32 afterAliasA = vex_a64_pos(b);
        vex_a64_patch_bcond(b, okSameA, afterAliasA);
        vex_a64_patch_bcond(b, okBeforeA, afterAliasA);

        if ((*vl).kind == 1u) {
            vex_a64_cmp_reg(b, 11u, 13u);
            u32 okSameB = vex_a64_pos(b);
            vex_a64_b_cond(b, VEX_A64_EQ, 0);
            vex_a64_add_reg(b, 16u, 11u, 15u);
            vex_a64_cmp_reg(b, 16u, 13u);
            u32 okBeforeB = vex_a64_pos(b);
            vex_a64_b_cond(b, VEX_A64_LS, 0);
            vex_a64_add_reg(b, 16u, 13u, 15u);
            vex_a64_cmp_reg(b, 16u, 11u);
            fbBranches[fbCount++] = vex_a64_pos(b);
            vex_a64_b_cond(b, VEX_A64_HI, 0);
            u32 afterAliasB = vex_a64_pos(b);
            vex_a64_patch_bcond(b, okSameB, afterAliasB);
            vex_a64_patch_bcond(b, okBeforeB, afterAliasB);
        }
    }

    vex_a64_add_reg(b, 9u, 9u, 14u);

    if ((*vl).kind == 2u || (*vl).kind == 3u) {
        if ((*vl).scalarIsImm) {
            vex_a64_mov_imm64(b, 16u, (*vl).scalarImm);
        } else {
            vex_m_vec_load_vreg_into(b, st, (*vl).scalarReg, 16u);
        }
        if ((*vl).elemKind == 3u && (*vl).elemSize == 4u) {
            vex_a64_fmov_d_x(b, 3u, 16u);
            vex_a64_fcvt_s_d(b, 3u, 3u);
            vex_a64_dup_4s_s0(b, 3u, 3u);
        } else if ((*vl).elemSize == 8u) {
            vex_a64_dup_2d_x(b, 3u, 16u);
        } else {
            vex_a64_dup_4s_w(b, 3u, 16u);
        }
    }
    if ((*vl).kind == 4u || (*vl).kind == 5u) {
        vex_a64_eor_16b(b, 2u, 2u, 2u);
        vex_m_vec_load_vreg_into(b, st, (*vl).accReg, 10u);
    }

    u32 lanes4 = (u32) (*vl).lanes * 4u;
    vex_a64_cmp_imm(b, 14u, lanes4);
    u32 skip4x = vex_a64_pos(b);
    vex_a64_b_cond(b, VEX_A64_LO, 0);

    vex_m_vec_save_q8(b, (*st).vecScratchOff);
    if ((*vl).kind == 4u || (*vl).kind == 5u) {
        vex_a64_eor_16b(b, 4u, 4u, 4u);
        vex_a64_eor_16b(b, 5u, 5u, 5u);
        vex_a64_eor_16b(b, 6u, 6u, 6u);
    }

    u32 vec4Top = vex_a64_pos(b);
    if ((*vl).kind == 1u) {
        vex_a64_ldp_q_post(b, 0u, 1u, 12u, 32);
        vex_a64_ldp_q_post(b, 16u, 17u, 13u, 32);
        vex_m_vec_emit_arith(b, (*vl).op, (*vl).elemSize, (*vl).elemKind, 4u, 0u, 16u);
        vex_m_vec_emit_arith(b, (*vl).op, (*vl).elemSize, (*vl).elemKind, 5u, 1u, 17u);
        vex_a64_ldp_q_post(b, 18u, 19u, 12u, 32);
        vex_a64_ldp_q_post(b, 0u, 1u, 13u, 32);
        vex_m_vec_emit_arith(b, (*vl).op, (*vl).elemSize, (*vl).elemKind, 6u, 18u, 0u);
        vex_m_vec_emit_arith(b, (*vl).op, (*vl).elemSize, (*vl).elemKind, 7u, 19u, 1u);
        vex_a64_stp_q_post(b, 4u, 5u, 11u, 32);
        vex_a64_stp_q_post(b, 6u, 7u, 11u, 32);
    } else if ((*vl).kind == 2u) {
        vex_a64_ldp_q_post(b, 0u, 1u, 12u, 32);
        vex_a64_ldp_q_post(b, 16u, 17u, 12u, 32);
        if ((*vl).scalarFirst) {
            vex_m_vec_emit_arith(b, (*vl).op, (*vl).elemSize, (*vl).elemKind, 4u, 3u, 0u);
            vex_m_vec_emit_arith(b, (*vl).op, (*vl).elemSize, (*vl).elemKind, 5u, 3u, 1u);
            vex_m_vec_emit_arith(b, (*vl).op, (*vl).elemSize, (*vl).elemKind, 6u, 3u, 16u);
            vex_m_vec_emit_arith(b, (*vl).op, (*vl).elemSize, (*vl).elemKind, 7u, 3u, 17u);
        } else {
            vex_m_vec_emit_arith(b, (*vl).op, (*vl).elemSize, (*vl).elemKind, 4u, 0u, 3u);
            vex_m_vec_emit_arith(b, (*vl).op, (*vl).elemSize, (*vl).elemKind, 5u, 1u, 3u);
            vex_m_vec_emit_arith(b, (*vl).op, (*vl).elemSize, (*vl).elemKind, 6u, 16u, 3u);
            vex_m_vec_emit_arith(b, (*vl).op, (*vl).elemSize, (*vl).elemKind, 7u, 17u, 3u);
        }
        vex_a64_stp_q_post(b, 4u, 5u, 11u, 32);
        vex_a64_stp_q_post(b, 6u, 7u, 11u, 32);
    } else if ((*vl).kind == 3u) {
        vex_a64_ldp_q_post(b, 0u, 1u, 12u, 32);
        vex_a64_ldp_q_post(b, 16u, 17u, 12u, 32);
        vex_a64_ldr_q(b, 4u, 11u, 0u);
        vex_a64_ldr_q(b, 5u, 11u, 16u);
        vex_a64_ldr_q(b, 6u, 11u, 32u);
        vex_a64_ldr_q(b, 7u, 11u, 48u);
        vex_m_vec_emit_fmla(b, (*vl).elemSize, (*vl).elemKind, 4u, 0u, 3u);
        vex_m_vec_emit_fmla(b, (*vl).elemSize, (*vl).elemKind, 5u, 1u, 3u);
        vex_m_vec_emit_fmla(b, (*vl).elemSize, (*vl).elemKind, 6u, 16u, 3u);
        vex_m_vec_emit_fmla(b, (*vl).elemSize, (*vl).elemKind, 7u, 17u, 3u);
        vex_a64_stp_q_post(b, 4u, 5u, 11u, 32);
        vex_a64_stp_q_post(b, 6u, 7u, 11u, 32);
    } else if ((*vl).kind == 4u) {
        vex_a64_ldp_q_post(b, 0u, 1u, 12u, 32);
        vex_a64_ldp_q_post(b, 16u, 17u, 12u, 32);
        vex_m_vec_emit_red_add(b, (*vl).elemSize, (*vl).elemKind, 2u, 2u, 0u);
        vex_m_vec_emit_red_add(b, (*vl).elemSize, (*vl).elemKind, 4u, 4u, 1u);
        vex_m_vec_emit_red_add(b, (*vl).elemSize, (*vl).elemKind, 5u, 5u, 16u);
        vex_m_vec_emit_red_add(b, (*vl).elemSize, (*vl).elemKind, 6u, 6u, 17u);
    } else if ((*vl).kind == 5u) {
        vex_a64_ldp_q_post(b, 0u, 1u, 12u, 32);
        vex_a64_ldp_q_post(b, 16u, 17u, 13u, 32);
        vex_m_vec_emit_fmla(b, (*vl).elemSize, (*vl).elemKind, 2u, 0u, 16u);
        vex_m_vec_emit_fmla(b, (*vl).elemSize, (*vl).elemKind, 4u, 1u, 17u);
        vex_a64_ldp_q_post(b, 18u, 19u, 12u, 32);
        vex_a64_ldp_q_post(b, 0u, 1u, 13u, 32);
        vex_m_vec_emit_fmla(b, (*vl).elemSize, (*vl).elemKind, 5u, 18u, 0u);
        vex_m_vec_emit_fmla(b, (*vl).elemSize, (*vl).elemKind, 6u, 19u, 1u);
    }
    vex_a64_sub_imm(b, 14u, 14u, lanes4);
    vex_a64_cmp_imm(b, 14u, lanes4);
    vex_a64_b_cond(b, VEX_A64_HS, (i32) vec4Top - (i32) vex_a64_pos(b));

    if ((*vl).kind == 4u || (*vl).kind == 5u) {
        vex_m_vec_emit_red_add(b, (*vl).elemSize, (*vl).elemKind, 2u, 2u, 4u);
        vex_m_vec_emit_red_add(b, (*vl).elemSize, (*vl).elemKind, 5u, 5u, 6u);
        vex_m_vec_emit_red_add(b, (*vl).elemSize, (*vl).elemKind, 2u, 2u, 5u);
    }
    vex_m_vec_restore_q8(b, (*st).vecScratchOff);
    vex_a64_patch_bcond(b, skip4x, vex_a64_pos(b));

    u32 skip1x = vex_a64_pos(b);
    vex_a64_cbz(b, 14u, 0);
    u32 vecTop = vex_a64_pos(b);
    if ((*vl).kind == 1u) {
        vex_a64_ldr_q_post(b, 0u, 12u, 16);
        vex_a64_ldr_q_post(b, 1u, 13u, 16);
        vex_m_vec_emit_arith(b, (*vl).op, (*vl).elemSize, (*vl).elemKind, 0u, 0u, 1u);
        vex_a64_str_q_post(b, 0u, 11u, 16);
    } else if ((*vl).kind == 2u) {
        vex_a64_ldr_q_post(b, 0u, 12u, 16);
        if ((*vl).scalarFirst) {
            vex_m_vec_emit_arith(b, (*vl).op, (*vl).elemSize, (*vl).elemKind, 0u, 3u, 0u);
        } else {
            vex_m_vec_emit_arith(b, (*vl).op, (*vl).elemSize, (*vl).elemKind, 0u, 0u, 3u);
        }
        vex_a64_str_q_post(b, 0u, 11u, 16);
    } else if ((*vl).kind == 3u) {
        vex_a64_ldr_q_post(b, 0u, 12u, 16);
        vex_a64_ldr_q(b, 1u, 11u, 0u);
        vex_m_vec_emit_fmla(b, (*vl).elemSize, (*vl).elemKind, 1u, 0u, 3u);
        vex_a64_str_q_post(b, 1u, 11u, 16);
    } else if ((*vl).kind == 4u) {
        vex_a64_ldr_q_post(b, 0u, 12u, 16);
        vex_m_vec_emit_red_add(b, (*vl).elemSize, (*vl).elemKind, 2u, 2u, 0u);
    } else if ((*vl).kind == 5u) {
        vex_a64_ldr_q_post(b, 0u, 12u, 16);
        vex_a64_ldr_q_post(b, 1u, 13u, 16);
        vex_m_vec_emit_fmla(b, (*vl).elemSize, (*vl).elemKind, 2u, 0u, 1u);
    }

    vex_a64_subs_imm(b, 14u, 14u, (u32) (*vl).lanes);
    vex_a64_b_cond(b, VEX_A64_NE, (i32) vecTop - (i32) vex_a64_pos(b));
    vex_a64_patch_cbz(b, skip1x, vex_a64_pos(b));

    if ((*vl).kind == 4u || (*vl).kind == 5u) {
        if ((*vl).elemKind == 3u && (*vl).elemSize == 4u) {
            vex_a64_faddp_4s(b, 2u, 2u, 2u);
            vex_a64_faddp_2s(b, 2u, 2u);
            vex_a64_fcvt_d_s(b, 2u, 2u);
            vex_a64_fmov_d_x(b, 0u, 10u);
            vex_a64_fadd_d(b, 0u, 0u, 2u);
            vex_a64_fmov_x_d(b, 10u, 0u);
        } else if ((*vl).elemKind == 3u) {
            vex_a64_faddp_2d(b, 2u, 2u);
            vex_a64_fmov_d_x(b, 0u, 10u);
            vex_a64_fadd_d(b, 0u, 0u, 2u);
            vex_a64_fmov_x_d(b, 10u, 0u);
        } else if ((*vl).elemSize == 8u) {
            vex_a64_addp_2d(b, 2u, 2u);
            vex_a64_fmov_x_d(b, 16u, 2u);
            vex_a64_add_reg(b, 10u, 10u, 16u);
        } else {
            vex_a64_addv_4s(b, 2u, 2u);
            vex_a64_fmov_w_s(b, 16u, 2u);
            vex_a64_add_reg(b, 10u, 10u, 16u);
            if ((*(*st).method).regTypes && (*vl).accReg < (*st).regCount) {
                const char * atn = vex_m_name((*st).unit, (*(*st).method).regTypes[(*vl).accReg].typeIdx);
                if (vex_cstr_eq(atn, "i32")) {
                    vex_a64_sxtw(b, 10u, 10u);
                } else if (vex_cstr_eq(atn, "u32")) {
                    vex_a64_uxtw(b, 10u, 10u);
                }
            }
        }
    }

    for (u32 k = 0u; k < 5u; k++) {
        vex_a64_ldr_x_off(b, 11u + k, 31u, (*st).vecScratchOff + k * 8u, 17u);
    }
    vex_m_store_sv(b, st, (*st).vregToSvLo[(*vl).idxReg], 9u);
    if ((*vl).kind == 4u || (*vl).kind == 5u) {
        vex_m_store_sv(b, st, (*st).vregToSvLo[(*vl).accReg], 10u);
    }
    u32 doneBr = vex_a64_pos(b);
    vex_a64_b(b, 0);

    u32 fbPos = vex_a64_pos(b);
    for (u32 fi = 0u; fi < fbCount; fi++) {
        vex_a64_patch_bcond(b, fbBranches[fi], fbPos);
    }
    for (u32 k = 0u; k < 5u; k++) {
        vex_a64_ldr_x_off(b, 11u + k, 31u, (*st).vecScratchOff + k * 8u, 17u);
    }
    vex_a64_patch_b(b, doneBr, vex_a64_pos(b));
}

/**
 * Emits elementwise arithmetic (+, -, *, /) for vec2/vec3/vec4 registers (and scalar broadcast).
 * @param mc     Mach-O image context
 * @param b      ARM64 instruction buffer
 * @param st     method compilation state
 * @param unit   owning bytecode unit
 * @param m      method descriptor
 * @param op     arithmetic opcode (ADD, SUB, MUL, DIV)
 * @param dst    destination vector register
 * @param a      left operand register
 * @param bOp    right operand register (vector or scalar broadcast)
 * @param vLanes vector lane count (2, 3, or 4)
 */
static fn vex_m_emit_vec_binop(VexMachoCtx *mc, VexArm64Buf *b, VexMachoMState *st,
                               const VexVmUnit *unit, const VexVmMethod *m,
                               u8 op, u16 dst, u16 a, u16 bOp, u32 vLanes)
{
    bool isFix64 = false;
    u32 aLanes = vex_m_vec_lanes(unit, m, a);
    u32 bLanes = vex_m_vec_lanes(unit, m, bOp);
    u16 typeSrc = aLanes >= 2u ? a : (bLanes >= 2u ? bOp : dst);
    u8 elemKind = vex_m_vec_elem_kind(unit, m, typeSrc, &isFix64);
    u64 tag = 1ULL;
    if ((*m).regTypes && dst < (*m).regCount) {
        const char *tn = vex_m_name(unit, (*m).regTypes[dst].typeIdx);
        if (tn && tn[0] != '\0') {
            tag = vex_m_coexist_type_tag(tn);
        }
    }
    vex_a64_mov_imm64(b, 0u, (u64) (vLanes * 8u));
    vex_m_emit_bl_stub(mc, b, 2u);
    vex_a64_mov_reg(b, 15u, 0u);
    for (u32 lane = 0u; lane < vLanes; lane++) {
        u32 byteOff = lane * 8u;
        if (aLanes >= 2u) {
            u32 baseA = vex_m_load_sv(b, st, (*st).vregToSvHi[a], 16u);
            vex_a64_ldr_x(b, 9u, baseA, byteOff);
        } else {
            u32 ra = vex_m_load_vreg(b, st, a, 9u);
            if (ra != 9u) {
                vex_a64_mov_reg(b, 9u, ra);
            }
        }
        if (bLanes >= 2u) {
            u32 baseB = vex_m_load_sv(b, st, (*st).vregToSvHi[bOp], 17u);
            vex_a64_ldr_x(b, 10u, baseB, byteOff);
        } else {
            u32 rb = vex_m_load_vreg(b, st, bOp, 10u);
            if (rb != 10u) {
                vex_a64_mov_reg(b, 10u, rb);
            }
        }
        if (elemKind == 3u) {
            vex_a64_fmov_d_x(b, 0u, 9u);
            vex_a64_fmov_d_x(b, 1u, 10u);
            if (op == VEX_OP_ADD_VAL) {
                vex_a64_fadd_d(b, 0u, 0u, 1u);
            } else if (op == VEX_OP_SUB_VAL) {
                vex_a64_fsub_d(b, 0u, 0u, 1u);
            } else if (op == VEX_OP_MUL_VAL) {
                vex_a64_fmul_d(b, 0u, 0u, 1u);
            } else {
                vex_a64_fdiv_d(b, 0u, 0u, 1u);
            }
            vex_a64_fmov_x_d(b, 9u, 0u);
        } else if (isFix64 && op == VEX_OP_MUL_VAL) {
            vex_a64_mul(b, 16u, 9u, 10u);
            vex_a64_smulh(b, 17u, 9u, 10u);
            vex_a64_extr(b, 9u, 17u, 16u, 32u);
        } else if (isFix64 && op == VEX_OP_DIV_VAL) {
            vex_a64_stp_pre(b, 15u, 31u, 31u, -16);
            vex_a64_mov_reg(b, 0u, 9u);
            vex_a64_mov_reg(b, 1u, 10u);
            vex_m_emit_bl_stub(mc, b, 12u);
            vex_a64_mov_reg(b, 9u, 0u);
            vex_a64_ldp_post(b, 15u, 17u, 31u, 16);
        } else if (op == VEX_OP_ADD_VAL) {
            vex_a64_add_reg(b, 9u, 9u, 10u);
        } else if (op == VEX_OP_SUB_VAL) {
            vex_a64_sub_reg(b, 9u, 9u, 10u);
        } else if (op == VEX_OP_MUL_VAL) {
            vex_a64_mul(b, 9u, 9u, 10u);
        } else if (elemKind == 1u) {
            vex_a64_udiv(b, 9u, 9u, 10u);
        } else {
            vex_a64_sdiv(b, 9u, 9u, 10u);
        }
        vex_a64_str_x(b, 9u, 15u, byteOff);
    }
    vex_m_store_sv(b, st, (*st).vregToSvHi[dst], 15u);
    vex_a64_mov_imm64(b, 9u, tag);
    vex_m_store_sv(b, st, (*st).vregToSvLo[dst], 9u);
}

/**
 * Finds the index of a name string in a bytecode unit's name pool.
 * @param u    bytecode unit to search
 * @param text NUL-terminated string to match
 * @return name index in 0..nameCount-1, or 0xFFFFu if absent
 */
static u16 vex_m_find_name_idx(const VexVmUnit *u, const char *text)
{
    if (!u || !text) {
        return 0xFFFFu;
    }
    for (u32 i = 0u; i < (*u).nameCount; i++) {
        if ((*u).names[i].text && vex_cstr_eq((*u).names[i].text, text)) {
            return (u16) i;
        }
    }
    return 0xFFFFu;
}

/**
 * Strips unobservable vex_trace_push/set_loc/pop calls when no trace reader is reachable.
 * @param unit   owning bytecode unit
 * @param instrs mutable instruction array
 * @param n      instruction count
 */
static fn vex_m_strip_dead_trace(const VexVmUnit *unit, VexVmInstr *instrs, u32 n)
{
    if (!unit || !instrs || n == 0u) {
        return;
    }
    u32 argPcs[16];
    u16 argRegs[16];
    u32 argCount = 0u;
    for (u32 pc = 0u; pc < n; pc++) {
        u8 op = instrs[pc].op;
        if (op == VEX_OP_LABEL_VAL || op == VEX_OP_JMP_VAL || op == VEX_OP_BR_IF_FALSE_VAL) {
            argCount = 0u;
            continue;
        }
        if (op == VEX_OP_ARG_VAL) {
            if (argCount < 16u) {
                argPcs[argCount] = pc;
                argRegs[argCount] = instrs[pc].a;
                argCount = argCount + 1u;
            }
            continue;
        }
        if (op == VEX_OP_CALL_EXTERN_VAL) {
            const char *extN = vex_m_name(unit, instrs[pc].a);
            if (extN && (vex_cstr_eq(extN, "vex_trace_push") ||
                         vex_cstr_eq(extN, "vex_trace_set_loc") ||
                         vex_cstr_eq(extN, "vex_trace_pop"))) {
                u32 scanStart = (argCount > 0u && argPcs[0] >= 16u) ? (argPcs[0] - 16u) : 0u;
                for (u32 ai = 0u; ai < argCount; ai++) {
                    memset(&instrs[argPcs[ai]], 0, sizeof(VexVmInstr));
                    instrs[argPcs[ai]].op = VEX_OP_NOP_VAL;
                    u16 ar = argRegs[ai];
                    for (u32 kp = argPcs[ai]; kp > scanStart; kp--) {
                        u32 p = kp - 1u;
                        u8 kop = instrs[p].op;
                        if (kop == VEX_OP_LABEL_VAL || kop == VEX_OP_JMP_VAL || kop == VEX_OP_BR_IF_FALSE_VAL) {
                            break;
                        }
                        if ((kop == VEX_OP_CONST_STR_VAL || kop == VEX_OP_CONST_I64_VAL) &&
                            instrs[p].dst == ar) {
                            memset(&instrs[p], 0, sizeof(VexVmInstr));
                            instrs[p].op = VEX_OP_NOP_VAL;
                            break;
                        }
                    }
                }
                memset(&instrs[pc], 0, sizeof(VexVmInstr));
                instrs[pc].op = VEX_OP_NOP_VAL;
            }
            argCount = 0u;
            continue;
        }
        if (op == VEX_OP_CALL_LOCAL_VAL || op == VEX_OP_CALL_CLASS_VAL ||
            op == VEX_OP_CALL_BUILTIN_VAL || op == VEX_OP_CALL_INDIRECT_VAL ||
            op == VEX_OP_CALL_CAP_VAL || op == VEX_OP_GPU_FROM_DISCRETE_VAL) {
            argCount = 0u;
        }
    }
}

/**
 * Remaps register and label operands of a single inlined bytecode instruction.
 * @param ins     instruction to remap in place
 * @param regBase virtual register offset added to register operands
 * @param lblBase label offset added to label operands
 */
static fn vex_m_remap_inlined_instr(VexVmInstr *ins, u16 regBase, u32 lblBase)
{
    u8 op = (*ins).op;
    switch (op) {
        case VEX_OP_NOP_VAL:
        case VEX_OP_RET_VOID_VAL:
        case VEX_OP_TRAP_VAL:
            break;
        case VEX_OP_LABEL_VAL:
        case VEX_OP_JMP_VAL:
            (*ins).dst = (u16) ((u32) (*ins).dst + lblBase);
            break;
        case VEX_OP_BR_IF_FALSE_VAL:
            (*ins).dst = (u16) ((u32) (*ins).dst + lblBase);
            (*ins).a = (u16) ((*ins).a + regBase);
            break;
        case VEX_OP_RET_VAL:
        case VEX_OP_DECONSTRUCT_VAL:
        case VEX_OP_SECURE_WIPE_VAL:
        case VEX_OP_SET_MODVAR_VAL:
            (*ins).a = (u16) ((*ins).a + regBase);
            break;
        case VEX_OP_ARG_VAL:
            (*ins).a = (u16) ((*ins).a + regBase);
            break;
        case VEX_OP_CONST_I64_VAL:
        case VEX_OP_CONST_F64_VAL:
        case VEX_OP_CONST_STR_VAL:
        case VEX_OP_CONST_BOOL_VAL:
        case VEX_OP_CONST_NULL_VAL:
        case VEX_OP_CONST_FN_VAL:
        case VEX_OP_ALLOC_OBJ_VAL:
        case VEX_OP_SECURE_ALLOC_VAL:
        case VEX_OP_GET_MODVAR_VAL:
        case VEX_OP_CALL_LOCAL_VAL:
        case VEX_OP_CALL_CLASS_VAL:
        case VEX_OP_CALL_BUILTIN_VAL:
        case VEX_OP_CALL_EXTERN_VAL:
        case VEX_OP_CALL_CAP_VAL:
            (*ins).dst = (u16) ((*ins).dst + regBase);
            break;
        case VEX_OP_MOV_VAL:
        case VEX_OP_NEG_VAL:
        case VEX_OP_NOT_VAL:
        case VEX_OP_BNOT_VAL:
        case VEX_OP_CAST_VAL:
        case VEX_OP_BITCAST_VAL:
        case VEX_OP_SECURE_READ_VAL:
        case VEX_OP_SECURE_WRITE_VAL:
        case VEX_OP_SLICE_LEN_VAL:
        case VEX_OP_RANGE_START_VAL:
        case VEX_OP_RANGE_END_VAL:
        case VEX_OP_GET_FIELD_VAL:
        case VEX_OP_GPU_FROM_DISCRETE_VAL:
        case VEX_OP_CALL_INDIRECT_VAL:
            (*ins).dst = (u16) ((*ins).dst + regBase);
            (*ins).a = (u16) ((*ins).a + regBase);
            break;
        case VEX_OP_SET_FIELD_VAL:
        case VEX_OP_ALLOC_SLICE_VAL:
            (*ins).dst = (u16) ((*ins).dst + regBase);
            (*ins).b = (u16) ((*ins).b + regBase);
            break;
        case VEX_OP_SLICE_SUB_VAL:
        case VEX_OP_BIT_WINDOW_VAL:
            (*ins).dst = (u16) ((*ins).dst + regBase);
            (*ins).a = (u16) ((*ins).a + regBase);
            (*ins).b = (u16) ((*ins).b + regBase);
            (*ins).c = (u16) ((*ins).c + regBase);
            break;
        default:
            (*ins).dst = (u16) ((*ins).dst + regBase);
            (*ins).a = (u16) ((*ins).a + regBase);
            (*ins).b = (u16) ((*ins).b + regBase);
            break;
    }
}

/**
 * Checks whether a callee method is profitable and safe to auto-inline at the given call site.
 * Uses cost heuristics boosted by loop depth and #hotcode without requiring any #inline annotation.
 * @param mc        Mach-O context
 * @param callerU   caller bytecode unit
 * @param callerM   caller method
 * @param callerIdx global index of caller method
 * @param tgtIdx    global index of callee method
 * @param inLoop    true when the call site is inside a loop
 * @return true when the callee should be inlined
 */
static bool vex_m_can_auto_inline(const VexMachoCtx *mc, const VexVmUnit *callerU,
                                  const VexVmMethod *callerM, u32 callerIdx,
                                  u32 tgtIdx, bool inLoop)
{
    if (!mc || !callerU || !callerM || tgtIdx >= (*mc).methodCount || tgtIdx == callerIdx) {
        return false;
    }
    const VexVmUnit *calleeU = (*mc).mUnits[tgtIdx];
    const VexVmMethod *calleeM = (*mc).methods[tgtIdx];
    if (!calleeU || !calleeM || !(*calleeM).instrs || (*calleeM).instrCount == 0u) {
        return false;
    }
    if (((*calleeM).flags & (VEX_CFN_SCRUB_FRAME | VEX_CFN_VARIADIC |
                             VEX_CFN_EXTERN | VEX_CFN_INTRINSIC | VEX_CFN_ABSTRACT)) != 0u) {
        return false;
    }
    bool sameUnit = (calleeU == callerU);
    bool hotBoost = inLoop ||
                    (((*callerM).flags & VEX_CFN_NO_ALLOC) != 0u) ||
                    (((*calleeM).flags & VEX_CFN_NO_ALLOC) != 0u);
    u32 budget = hotBoost ? 48u : 24u;
    u32 bodyOps = 0u;
    const char *calleeName = vex_m_name(calleeU, (*calleeM).nameIdx);
    VexVmInstr stackBuf[128];
    const VexVmInstr *scanInstrs = (*calleeM).instrs;
    u32 scanCount = (*calleeM).instrCount;
    if (!(*mc).usesTrace && scanCount <= 128u) {
        memcpy(stackBuf, (*calleeM).instrs, (bytes) scanCount * sizeof(VexVmInstr));
        vex_m_strip_dead_trace(calleeU, stackBuf, scanCount);
        scanInstrs = stackBuf;
    }

    for (u32 i = 0u; i < scanCount; i++) {
        const VexVmInstr *ci = &scanInstrs[i];
        u8 op = (*ci).op;
        if (op == VEX_OP_NOP_VAL || op == VEX_OP_LABEL_VAL) {
            continue;
        }
        if (op == VEX_OP_CALL_EXTERN_VAL) {
            return false;
        }
        if (op == VEX_OP_CALL_CAP_VAL || op == VEX_OP_CALL_BUILTIN_VAL ||
            op == VEX_OP_CALL_INDIRECT_VAL || op == VEX_OP_GPU_FROM_DISCRETE_VAL ||
            op == VEX_OP_SECURE_ALLOC_VAL || op == VEX_OP_SECURE_READ_VAL ||
            op == VEX_OP_SECURE_WRITE_VAL || op == VEX_OP_SECURE_WIPE_VAL) {
            return false;
        }
        if (op == VEX_OP_CALL_LOCAL_VAL || op == VEX_OP_CALL_CLASS_VAL) {
            const char *subFn = vex_m_name(calleeU, op == VEX_OP_CALL_CLASS_VAL ? (*ci).b : (*ci).a);
            if (!sameUnit || (calleeName && subFn && vex_cstr_eq(calleeName, subFn))) {
                return false;
            }
        }
        if (!sameUnit) {
            if (op == VEX_OP_CONST_STR_VAL || op == VEX_OP_CONST_FN_VAL ||
                op == VEX_OP_GET_MODVAR_VAL || op == VEX_OP_SET_MODVAR_VAL ||
                op == VEX_OP_ALLOC_OBJ_VAL || op == VEX_OP_ALLOC_SLICE_VAL) {
                return false;
            }
            if ((op == VEX_OP_GET_FIELD_VAL || op == VEX_OP_SET_FIELD_VAL) && (*ci).c == 0u) {
                return false;
            }
        }
        bodyOps = bodyOps + 1u;
        if (bodyOps > budget) {
            return false;
        }
    }
    if (bodyOps == 0u) {
        return false;
    }
    if (!sameUnit && (*calleeM).regTypes) {
        for (u16 r = 0u; r < (*calleeM).regCount; r++) {
            const char *tn = vex_m_name(calleeU, (*calleeM).regTypes[r].typeIdx);
            if (tn && tn[0] != '\0' && vex_m_find_name_idx(callerU, tn) == 0xFFFFu) {
                return false;
            }
        }
    }
    return true;
}

/**
 * Performs heuristic multi-round IR auto-inlining on a method's mutable instruction stream.
 * @param mc          Mach-O context
 * @param unit        caller bytecode unit
 * @param mIdx        global method index of caller
 * @param optM        mutable method view updated in place
 * @param pInstrs     in/out heap-owned instruction array
 * @param pRegTypes   in/out heap-owned register type table
 * @param pLabelPcs   in/out heap-owned label PC map
 */
static fn vex_m_auto_inline_method(const VexMachoCtx *mc, const VexVmUnit *unit, u32 mIdx,
                                   VexVmMethod *optM, VexVmInstr **pInstrs,
                                   VexVmRegType **pRegTypes, u32 **pLabelPcs)
{
    if (!mc || !unit || !optM || !pInstrs || !*pInstrs || !pRegTypes || !pLabelPcs) {
        return;
    }
    for (u32 round = 0u; round < 24u; round++) {
        VexVmInstr *curInstrs = *pInstrs;
        u32 n = (*optM).instrCount;
        u16 rc = (*optM).regCount;
        u32 lc = (*optM).labelCount;
        if (n == 0u || n > 2048u || rc > 2048u || lc > 1024u) {
            break;
        }
        u8 *inLoop = (u8 *) calloc(n + 1u, 1u);
        if (!inLoop) {
            break;
        }
        for (u32 pc = 0u; pc < n; pc++) {
            u8 op = curInstrs[pc].op;
            if ((op == VEX_OP_JMP_VAL || op == VEX_OP_BR_IF_FALSE_VAL) &&
                curInstrs[pc].dst < lc && *pLabelPcs) {
                u32 t = (*pLabelPcs)[curInstrs[pc].dst];
                if (t < pc) {
                    for (u32 k = t; k <= pc; k++) {
                        inLoop[k] = 1u;
                    }
                }
            }
        }

        u32 argPcs[16];
        u16 argRegs[16];
        bool argSeen[16];
        u32 argCount = 0u;
        memset(argSeen, 0, sizeof(argSeen));
        bool didInline = false;

        for (u32 pc = 0u; pc < n; pc++) {
            const VexVmInstr *ins = &curInstrs[pc];
            u8 op = (*ins).op;
            if (op == VEX_OP_LABEL_VAL || op == VEX_OP_JMP_VAL || op == VEX_OP_BR_IF_FALSE_VAL) {
                argCount = 0u;
                memset(argSeen, 0, sizeof(argSeen));
                continue;
            }
            if (op == VEX_OP_ARG_VAL) {
                if ((*ins).dst < 16u) {
                    argPcs[(*ins).dst] = pc;
                    argRegs[(*ins).dst] = (*ins).a;
                    argSeen[(*ins).dst] = true;
                    if ((u32) ((*ins).dst + 1u) > argCount) {
                        argCount = (u32) ((*ins).dst + 1u);
                    }
                }
                continue;
            }
            if (op != VEX_OP_CALL_LOCAL_VAL && op != VEX_OP_CALL_CLASS_VAL) {
                if (op == VEX_OP_CALL_BUILTIN_VAL || op == VEX_OP_CALL_EXTERN_VAL ||
                    op == VEX_OP_CALL_INDIRECT_VAL || op == VEX_OP_CALL_CAP_VAL ||
                    op == VEX_OP_GPU_FROM_DISCRETE_VAL) {
                    argCount = 0u;
                    memset(argSeen, 0, sizeof(argSeen));
                }
                continue;
            }

            bool isCls = (op == VEX_OP_CALL_CLASS_VAL);
            const char *clsN = isCls ? vex_m_name(unit, (*ins).a) : nullptr;
            const char *fnN = vex_m_name(unit, isCls ? (*ins).b : (*ins).a);
            u32 nArgs = isCls ? (u32) (*ins).d : (u32) (*ins).c;
            if (isCls && clsN && fnN &&
                (((vex_cstr_eq(fnN, "construct") || strncmp(fnN, "construct__ov", 13u) == 0) &&
                  (vex_cstr_eq(clsN, "Vec2") || vex_cstr_eq(clsN, "vec2") ||
                   vex_cstr_eq(clsN, "Vec3") || vex_cstr_eq(clsN, "vec3") ||
                   vex_cstr_eq(clsN, "Vec4") || vex_cstr_eq(clsN, "vec4"))) ||
                 vex_cstr_eq(clsN, "F64") || vex_cstr_eq(clsN, "F32"))) {
                argCount = 0u;
                memset(argSeen, 0, sizeof(argSeen));
                continue;
            }
            bool argsOk = (nArgs <= 16u && nArgs == argCount);
            for (u32 ai = 0u; ai < nArgs && argsOk; ai++) {
                if (!argSeen[ai]) {
                    argsOk = false;
                }
            }
            u32 tgt = argsOk ? vex_m_find_method(mc, unit, clsN, fnN, nArgs) : 0xFFFFFFFFu;
            bool hasVirtualOverride = false;
            if (tgt != 0xFFFFFFFFu && fnN && !vex_cstr_eq(fnN, "construct") &&
                strncmp(fnN, "construct__ov", 13u) != 0 && nArgs >= 1u) {
                const char *baseCls = isCls ? clsN : (*unit).className;
                if (baseCls && baseCls[0] != '\0') {
                    for (u32 ui = 0u; ui < (*mc).unitCount; ui++) {
                        const VexVmUnit *su = (*mc).units[ui];
                        if (!su || !(*su).className || (*su).className[0] == '\0') {
                            continue;
                        }
                        if (vex_m_unit_inherits_from(mc, su, baseCls)) {
                            u32 subTgt = vex_m_find_method_in_chain(mc, su, fnN, nArgs);
                            if (subTgt != 0xFFFFFFFFu && subTgt != tgt) {
                                hasVirtualOverride = true;
                                break;
                            }
                        }
                    }
                }
            }
            if (!argsOk || tgt == 0xFFFFFFFFu || hasVirtualOverride ||
                !vex_m_can_auto_inline(mc, unit, optM, mIdx, tgt, inLoop[pc] != 0u)) {
                argCount = 0u;
                memset(argSeen, 0, sizeof(argSeen));
                continue;
            }

            const VexVmUnit *calleeU = (*mc).mUnits[tgt];
            const VexVmMethod *calleeM = (*mc).methods[tgt];
            if ((u32) (*calleeM).paramCount != nArgs ||
                (u32) rc + (u32) (*calleeM).regCount > 2048u ||
                lc + (*calleeM).labelCount + 1u > 1024u) {
                argCount = 0u;
                memset(argSeen, 0, sizeof(argSeen));
                continue;
            }

            VexVmInstr *calleeCopy = (VexVmInstr *) malloc((bytes) (*calleeM).instrCount * sizeof(VexVmInstr));
            if (!calleeCopy) {
                break;
            }
            memcpy(calleeCopy, (*calleeM).instrs, (bytes) (*calleeM).instrCount * sizeof(VexVmInstr));
            if (!(*mc).usesTrace) {
                vex_m_strip_dead_trace(calleeU, calleeCopy, (*calleeM).instrCount);
            }

            u16 regBase = rc;
            u16 newRc = (u16) (rc + (*calleeM).regCount);
            u32 lblBase = lc;
            u32 retLbl = lblBase + (*calleeM).labelCount;
            u32 newLc = retLbl + 1u;

            u32 extraEst = nArgs + (*calleeM).instrCount * 2u + 2u;
            VexVmInstr *nextInstrs = (VexVmInstr *) calloc((bytes) (n + extraEst), sizeof(VexVmInstr));
            VexVmRegType *nextRegTypes = (VexVmRegType *) calloc((bytes) newRc + 1u, sizeof(VexVmRegType));
            u32 *nextLabelPcs = (u32 *) calloc((bytes) newLc + 1u, sizeof(u32));
            if (!nextInstrs || !nextRegTypes || !nextLabelPcs) {
                free(calleeCopy);
                free(nextInstrs);
                free(nextRegTypes);
                free(nextLabelPcs);
                break;
            }

            if (*pRegTypes && rc > 0u) {
                memcpy(nextRegTypes, *pRegTypes, (bytes) rc * sizeof(VexVmRegType));
            }
            for (u16 cr = 0u; cr < (*calleeM).regCount; cr++) {
                VexVmRegType rt;
                memset(&rt, 0, sizeof(rt));
                if ((*calleeM).regTypes) {
                    rt = (*calleeM).regTypes[cr];
                    if (calleeU != unit) {
                        const char *tn = vex_m_name(calleeU, rt.typeIdx);
                        u16 mapped = vex_m_find_name_idx(unit, tn);
                        if (mapped != 0xFFFFu) {
                            rt.typeIdx = mapped;
                        }
                        if (rt.elemTypeIdx != 0u) {
                            const char *en = vex_m_name(calleeU, rt.elemTypeIdx);
                            u16 em = vex_m_find_name_idx(unit, en);
                            if (em != 0xFFFFu) {
                                rt.elemTypeIdx = em;
                            }
                        }
                    }
                }
                nextRegTypes[regBase + cr] = rt;
            }

            u16 callDst = (*ins).dst;
            for (u32 ai = 0u; ai < nArgs; ai++) {
                curInstrs[argPcs[ai]].op = VEX_OP_NOP_VAL;
            }

            u32 outN = 0u;
            for (u32 k = 0u; k < pc; k++) {
                nextInstrs[outN++] = curInstrs[k];
            }
            for (u32 ai = 0u; ai < nArgs; ai++) {
                VexVmInstr mv;
                memset(&mv, 0, sizeof(mv));
                mv.op = VEX_OP_MOV_VAL;
                mv.dst = (u16) (regBase + (u16) ai);
                mv.a = argRegs[ai];
                nextInstrs[outN++] = mv;
            }
            bool needRetLbl = false;
            u32 lastNonNop = (*calleeM).instrCount;
            while (lastNonNop > 0u && calleeCopy[lastNonNop - 1u].op == VEX_OP_NOP_VAL) {
                lastNonNop--;
            }
            for (u32 k = 0u; k < (*calleeM).instrCount; k++) {
                VexVmInstr ci = calleeCopy[k];
                if (ci.op == VEX_OP_NOP_VAL) {
                    continue;
                }
                if (ci.op == VEX_OP_RET_VAL) {
                    if (callDst < rc) {
                        VexVmInstr mv;
                        memset(&mv, 0, sizeof(mv));
                        mv.op = VEX_OP_MOV_VAL;
                        mv.dst = callDst;
                        mv.a = (u16) (ci.a + regBase);
                        nextInstrs[outN++] = mv;
                    }
                    if (k + 1u < lastNonNop) {
                        VexVmInstr jp;
                        memset(&jp, 0, sizeof(jp));
                        jp.op = VEX_OP_JMP_VAL;
                        jp.dst = (u16) retLbl;
                        nextInstrs[outN++] = jp;
                        needRetLbl = true;
                    }
                    continue;
                }
                if (ci.op == VEX_OP_RET_VOID_VAL) {
                    if (k + 1u < lastNonNop) {
                        VexVmInstr jp;
                        memset(&jp, 0, sizeof(jp));
                        jp.op = VEX_OP_JMP_VAL;
                        jp.dst = (u16) retLbl;
                        nextInstrs[outN++] = jp;
                        needRetLbl = true;
                    }
                    continue;
                }
                vex_m_remap_inlined_instr(&ci, regBase, lblBase);
                nextInstrs[outN++] = ci;
            }
            if (needRetLbl) {
                VexVmInstr rl;
                memset(&rl, 0, sizeof(rl));
                rl.op = VEX_OP_LABEL_VAL;
                rl.dst = (u16) retLbl;
                nextInstrs[outN++] = rl;
            }
            for (u32 k = pc + 1u; k < n; k++) {
                nextInstrs[outN++] = curInstrs[k];
            }
            for (u32 k = 0u; k < outN; k++) {
                if (nextInstrs[k].op == VEX_OP_LABEL_VAL && nextInstrs[k].dst < newLc) {
                    nextLabelPcs[nextInstrs[k].dst] = k;
                }
            }

            free(calleeCopy);
            free(*pInstrs);
            free(*pRegTypes);
            free(*pLabelPcs);
            *pInstrs = nextInstrs;
            *pRegTypes = nextRegTypes;
            *pLabelPcs = nextLabelPcs;
            (*optM).instrs = nextInstrs;
            (*optM).instrCount = outN;
            (*optM).regTypes = nextRegTypes;
            (*optM).regCount = newRc;
            (*optM).labelPcs = nextLabelPcs;
            (*optM).labelCount = newLc;
            didInline = true;
            break;
        }

        free(inLoop);
        if (!didInline) {
            break;
        }
    }
}

/**
 * Computes Hacker's Delight 64-bit unsigned magic multiplier (M, shift, addFlag) for division by d >= 3.
 * @param d        non-power-of-two unsigned divisor (>= 3)
 * @param outM     receives 64-bit magic multiplier (low 64 bits when outAdd is true)
 * @param outShift receives right shift count
 * @param outAdd   receives true when M >= 2^64 (requires overflow-safe add-and-halve)
 */
static fn vex_m_magic_u64(u64 d, u64 *outM, u32 *outShift, bool *outAdd)
{
    u64 nc = 0xFFFFFFFFFFFFFFFFULL - ((0ULL - d) % d);
    u32 p = 63u;
    u64 q1 = 0x8000000000000000ULL / nc;
    u64 r1 = 0x8000000000000000ULL - q1 * nc;
    u64 q2 = 0x7FFFFFFFFFFFFFFFULL / d;
    u64 r2 = 0x7FFFFFFFFFFFFFFFULL - q2 * d;
    u64 delta = 0ULL;
    bool addFlag = false;
    do {
        p = p + 1u;
        if (r1 >= nc - r1) {
            q1 = 2ULL * q1 + 1ULL;
            r1 = 2ULL * r1 - nc;
        } else {
            q1 = 2ULL * q1;
            r1 = 2ULL * r1;
        }
        if (r2 + 1ULL >= d - r2) {
            if (q2 >= 0x7FFFFFFFFFFFFFFFULL) {
                addFlag = true;
            }
            q2 = 2ULL * q2 + 1ULL;
            r2 = 2ULL * r2 + 1ULL - d;
        } else {
            if (q2 >= 0x8000000000000000ULL) {
                addFlag = true;
            }
            q2 = 2ULL * q2;
            r2 = 2ULL * r2 + 1ULL;
        }
        delta = d - 1ULL - r2;
    } while (p < 128u && (q1 < delta || (q1 == delta && r1 == 0ULL)));
    *outM = q2 + 1ULL;
    *outShift = p - 64u;
    *outAdd = addFlag;
}

/**
 * Checks whether a bytecode instruction writes its dst virtual register.
 * @param op bytecode opcode
 * @return true when ins.dst is a written virtual register
 */
static bool vex_m_op_writes_dst(u8 op)
{
    return op != VEX_OP_NOP_VAL && op != VEX_OP_LABEL_VAL && op != VEX_OP_JMP_VAL &&
           op != VEX_OP_BR_IF_FALSE_VAL && op != VEX_OP_RET_VAL && op != VEX_OP_RET_VOID_VAL &&
           op != VEX_OP_TRAP_VAL && op != VEX_OP_ARG_VAL && op != VEX_OP_DECONSTRUCT_VAL &&
           op != VEX_OP_SECURE_WIPE_VAL && op != VEX_OP_INDEX_SET_VAL &&
           op != VEX_OP_SET_FIELD_VAL && op != VEX_OP_SET_MODVAR_VAL;
}

/**
 * Checks whether an instruction is pure and safe to hoist out of a natural loop.
 * @param op bytecode opcode
 * @return true when hoisting before loop entry is always trap-free and side-effect-free
 */
static bool vex_m_op_is_hoistable_pure(u8 op)
{
    return op == VEX_OP_CONST_I64_VAL || op == VEX_OP_CONST_F64_VAL ||
           op == VEX_OP_CONST_BOOL_VAL || op == VEX_OP_CONST_NULL_VAL ||
           op == VEX_OP_SLICE_LEN_VAL || op == VEX_OP_RANGE_START_VAL ||
           op == VEX_OP_RANGE_END_VAL || op == VEX_OP_NEG_VAL ||
           op == VEX_OP_NOT_VAL || op == VEX_OP_BNOT_VAL ||
           op == VEX_OP_ADD_VAL || op == VEX_OP_SUB_VAL ||
           op == VEX_OP_MUL_VAL || op == VEX_OP_BAND_VAL ||
           op == VEX_OP_BOR_VAL || op == VEX_OP_BXOR_VAL ||
           op == VEX_OP_CAST_VAL;
}

/**
 * Rewrites every source-register read of oldReg to newReg inside a single instruction.
 * @param ins    instruction to update
 * @param oldReg source register to replace
 * @param newReg replacement register
 */
static fn vex_m_replace_src_reg(VexVmInstr *ins, u16 oldReg, u16 newReg)
{
    u8 op = (*ins).op;
    switch (op) {
        case VEX_OP_NOP_VAL:
        case VEX_OP_LABEL_VAL:
        case VEX_OP_JMP_VAL:
        case VEX_OP_RET_VOID_VAL:
        case VEX_OP_TRAP_VAL:
        case VEX_OP_CONST_I64_VAL:
        case VEX_OP_CONST_F64_VAL:
        case VEX_OP_CONST_STR_VAL:
        case VEX_OP_CONST_BOOL_VAL:
        case VEX_OP_CONST_NULL_VAL:
        case VEX_OP_CONST_FN_VAL:
        case VEX_OP_ALLOC_OBJ_VAL:
        case VEX_OP_SECURE_ALLOC_VAL:
        case VEX_OP_GET_MODVAR_VAL:
        case VEX_OP_CALL_LOCAL_VAL:
        case VEX_OP_CALL_CLASS_VAL:
        case VEX_OP_CALL_BUILTIN_VAL:
        case VEX_OP_CALL_EXTERN_VAL:
        case VEX_OP_CALL_CAP_VAL:
            break;
        case VEX_OP_BR_IF_FALSE_VAL:
        case VEX_OP_RET_VAL:
        case VEX_OP_ARG_VAL:
        case VEX_OP_DECONSTRUCT_VAL:
        case VEX_OP_SECURE_WIPE_VAL:
        case VEX_OP_SET_MODVAR_VAL:
        case VEX_OP_MOV_VAL:
        case VEX_OP_NEG_VAL:
        case VEX_OP_NOT_VAL:
        case VEX_OP_BNOT_VAL:
        case VEX_OP_CAST_VAL:
        case VEX_OP_BITCAST_VAL:
        case VEX_OP_SECURE_READ_VAL:
        case VEX_OP_SECURE_WRITE_VAL:
        case VEX_OP_SLICE_LEN_VAL:
        case VEX_OP_RANGE_START_VAL:
        case VEX_OP_RANGE_END_VAL:
        case VEX_OP_GET_FIELD_VAL:
        case VEX_OP_GPU_FROM_DISCRETE_VAL:
        case VEX_OP_CALL_INDIRECT_VAL:
            if ((*ins).a == oldReg) { (*ins).a = newReg; }
            break;
        case VEX_OP_SET_FIELD_VAL:
            if ((*ins).dst == oldReg) { (*ins).dst = newReg; }
            if ((*ins).b == oldReg) { (*ins).b = newReg; }
            break;
        case VEX_OP_INDEX_SET_VAL:
            if ((*ins).dst == oldReg) { (*ins).dst = newReg; }
            if ((*ins).a == oldReg) { (*ins).a = newReg; }
            if ((*ins).b == oldReg) { (*ins).b = newReg; }
            break;
        case VEX_OP_ALLOC_SLICE_VAL:
            if ((*ins).b == oldReg) { (*ins).b = newReg; }
            break;
        case VEX_OP_SLICE_SUB_VAL:
        case VEX_OP_BIT_WINDOW_VAL:
            if ((*ins).a == oldReg) { (*ins).a = newReg; }
            if ((*ins).b == oldReg) { (*ins).b = newReg; }
            if ((*ins).c == oldReg) { (*ins).c = newReg; }
            break;
        default:
            if ((*ins).a == oldReg) { (*ins).a = newReg; }
            if ((*ins).b == oldReg) { (*ins).b = newReg; }
            break;
    }
}

/**
 * Counts reads of each virtual register across an instruction array.
 * @param instrs instruction array
 * @param n      instruction count
 * @param rc     register count
 * @param uses   caller-zeroed output array of length rc
 * @param defs   caller-zeroed output array of length rc
 * @param paramCount method parameter count (pre-seeded as 1 def each)
 */
static fn vex_m_count_uses_defs(const VexVmInstr *instrs, u32 n, u16 rc,
                                u32 *uses, u32 *defs, u16 paramCount)
{
    memset(uses, 0, (bytes) rc * sizeof(u32));
    memset(defs, 0, (bytes) rc * sizeof(u32));
    for (u16 p = 0u; p < paramCount && p < rc; p++) {
        defs[p] = 1u;
    }
    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &instrs[pc];
        u8 op = (*ins).op;
        if (vex_m_op_writes_dst(op) && (*ins).dst < rc) {
            defs[(*ins).dst] = defs[(*ins).dst] + 1u;
        }
        switch (op) {
            case VEX_OP_NOP_VAL:
            case VEX_OP_LABEL_VAL:
            case VEX_OP_JMP_VAL:
            case VEX_OP_RET_VOID_VAL:
            case VEX_OP_TRAP_VAL:
            case VEX_OP_CONST_I64_VAL:
            case VEX_OP_CONST_F64_VAL:
            case VEX_OP_CONST_STR_VAL:
            case VEX_OP_CONST_BOOL_VAL:
            case VEX_OP_CONST_NULL_VAL:
            case VEX_OP_CONST_FN_VAL:
            case VEX_OP_ALLOC_OBJ_VAL:
            case VEX_OP_SECURE_ALLOC_VAL:
            case VEX_OP_GET_MODVAR_VAL:
            case VEX_OP_CALL_LOCAL_VAL:
            case VEX_OP_CALL_CLASS_VAL:
            case VEX_OP_CALL_BUILTIN_VAL:
            case VEX_OP_CALL_EXTERN_VAL:
            case VEX_OP_CALL_CAP_VAL:
                break;
            case VEX_OP_BR_IF_FALSE_VAL:
            case VEX_OP_RET_VAL:
            case VEX_OP_ARG_VAL:
            case VEX_OP_DECONSTRUCT_VAL:
            case VEX_OP_SECURE_WIPE_VAL:
            case VEX_OP_SET_MODVAR_VAL:
            case VEX_OP_MOV_VAL:
            case VEX_OP_NEG_VAL:
            case VEX_OP_NOT_VAL:
            case VEX_OP_BNOT_VAL:
            case VEX_OP_CAST_VAL:
            case VEX_OP_BITCAST_VAL:
            case VEX_OP_SECURE_READ_VAL:
            case VEX_OP_SECURE_WRITE_VAL:
            case VEX_OP_SLICE_LEN_VAL:
            case VEX_OP_RANGE_START_VAL:
            case VEX_OP_RANGE_END_VAL:
            case VEX_OP_GET_FIELD_VAL:
            case VEX_OP_GPU_FROM_DISCRETE_VAL:
            case VEX_OP_CALL_INDIRECT_VAL:
                if ((*ins).a < rc) { uses[(*ins).a] = uses[(*ins).a] + 1u; }
                break;
            case VEX_OP_SET_FIELD_VAL:
                if ((*ins).dst < rc) { uses[(*ins).dst] = uses[(*ins).dst] + 1u; }
                if ((*ins).b < rc) { uses[(*ins).b] = uses[(*ins).b] + 1u; }
                break;
            case VEX_OP_INDEX_SET_VAL:
                if ((*ins).dst < rc) { uses[(*ins).dst] = uses[(*ins).dst] + 1u; }
                if ((*ins).a < rc) { uses[(*ins).a] = uses[(*ins).a] + 1u; }
                if ((*ins).b < rc) { uses[(*ins).b] = uses[(*ins).b] + 1u; }
                break;
            case VEX_OP_ALLOC_SLICE_VAL:
                if ((*ins).b < rc) { uses[(*ins).b] = uses[(*ins).b] + 1u; }
                break;
            case VEX_OP_SLICE_SUB_VAL:
            case VEX_OP_BIT_WINDOW_VAL:
                if ((*ins).a < rc) { uses[(*ins).a] = uses[(*ins).a] + 1u; }
                if ((*ins).b < rc) { uses[(*ins).b] = uses[(*ins).b] + 1u; }
                if ((*ins).c < rc) { uses[(*ins).c] = uses[(*ins).c] + 1u; }
                break;
            default:
                if ((*ins).a < rc) { uses[(*ins).a] = uses[(*ins).a] + 1u; }
                if ((*ins).b < rc) { uses[(*ins).b] = uses[(*ins).b] + 1u; }
                break;
        }
    }
}

/**
 * Runs destination temp coalescing (OP tmp; MOV dst, tmp to OP dst), loop-invariant
 * code motion (LICM), floating-point constant deduplication, and loop bounds-check
 * propagation on a method's mutable instruction array.
 * @param unit      owning bytecode unit
 * @param m         mutable method view
 * @param instrs    mutable instruction array
 * @param labelPcs  mutable label PC table
 */
static fn vex_m_opt_loops_and_coalesce(const VexVmUnit *unit, VexVmMethod *m,
                                       VexVmInstr *instrs, u32 *labelPcs)
{
    if (!unit || !m || !instrs || !labelPcs || (*m).instrCount == 0u || (*m).regCount == 0u) {
        return;
    }
    u32 n = (*m).instrCount;
    u16 rc = (*m).regCount;
    u32 lc = (*m).labelCount;

    u8 *kinds = (u8 *) calloc(rc, 1u);
    u32 *uses = (u32 *) calloc(rc, sizeof(u32));
    u32 *defs = (u32 *) calloc(rc, sizeof(u32));
    u32 *loopDefs = (u32 *) calloc(rc, sizeof(u32));
    VexVmInstr *scratch = (VexVmInstr *) malloc((bytes) n * sizeof(VexVmInstr));
    u8 *hoistMark = (u8 *) calloc(n, 1u);
    if (!kinds || !uses || !defs || !loopDefs || !scratch || !hoistMark) {
        free(kinds); free(uses); free(defs); free(loopDefs); free(scratch); free(hoistMark);
        return;
    }
    for (u16 r = 0u; r < rc; r++) {
        bool isSl = (*m).regTypes && ((*m).regTypes[r].flags & VEX_CREG_SLICE) != 0u;
        const char *tn = (*m).regTypes ? vex_m_name(unit, (*m).regTypes[r].typeIdx) : "i64";
        kinds[r] = vex_m_type_kind(tn, isSl);
    }

    for (u32 pc = 0u; pc < n; pc++) {
        if (instrs[pc].op == VEX_OP_LABEL_VAL && instrs[pc].dst < lc) {
            labelPcs[instrs[pc].dst] = pc;
        }
    }

    for (u32 pass = 0u; pass < 3u; pass++) {
        vex_m_count_uses_defs(instrs, n, rc, uses, defs, (*m).paramCount);
        bool changed = false;

        for (u32 pc = 0u; pc + 1u < n; pc++) {
            u8 op = instrs[pc].op;
            if (!vex_m_op_writes_dst(op) || op == VEX_OP_MOV_VAL || op == VEX_OP_CONST_I64_VAL ||
                op == VEX_OP_CONST_BOOL_VAL || op == VEX_OP_CONST_STR_VAL ||
                op == VEX_OP_ALLOC_OBJ_VAL || op == VEX_OP_ALLOC_SLICE_VAL ||
                op == VEX_OP_SECURE_ALLOC_VAL) {
                continue;
            }
            u32 nxt = pc + 1u;
            while (nxt < n && instrs[nxt].op == VEX_OP_NOP_VAL) {
                nxt++;
            }
            if (nxt >= n || instrs[nxt].op != VEX_OP_MOV_VAL) {
                continue;
            }
            u16 tmp = instrs[pc].dst;
            u16 dst = instrs[nxt].dst;
            if (instrs[nxt].a != tmp || tmp == dst || tmp >= rc || dst >= rc) {
                continue;
            }
            if (defs[tmp] != 1u || uses[tmp] != 1u || kinds[tmp] != kinds[dst]) {
                continue;
            }
            if (vex_m_is_pair_kind(kinds[dst]) || vex_m_vec_lanes(unit, m, dst) >= 2u ||
                vex_m_vec_lanes(unit, m, tmp) >= 2u) {
                continue;
            }
            if ((*m).regTypes &&
                ((*m).regTypes[dst].typeIdx != (*m).regTypes[tmp].typeIdx ||
                 (*m).regTypes[dst].flags != (*m).regTypes[tmp].flags)) {
                continue;
            }
            instrs[pc].dst = dst;
            instrs[nxt].op = VEX_OP_NOP_VAL;
            changed = true;
        }
        if (!changed) {
            break;
        }
    }

    vex_m_count_uses_defs(instrs, n, rc, uses, defs, (*m).paramCount);
    for (u32 backPc = 0u; backPc < n; backPc++) {
        if (instrs[backPc].op != VEX_OP_JMP_VAL || instrs[backPc].dst >= lc) {
            continue;
        }
        u32 hdrLbl = instrs[backPc].dst;
        u32 hdrPc = labelPcs[hdrLbl];
        if (hdrPc >= backPc || instrs[hdrPc].op != VEX_OP_LABEL_VAL) {
            continue;
        }
        bool singleEntry = true;
        for (u32 k = 0u; k < n && singleEntry; k++) {
            if (k >= hdrPc && k <= backPc) {
                continue;
            }
            u8 kop = instrs[k].op;
            if ((kop == VEX_OP_JMP_VAL || kop == VEX_OP_BR_IF_FALSE_VAL) && instrs[k].dst < lc) {
                u32 t = labelPcs[instrs[k].dst];
                if (t > hdrPc && t <= backPc) {
                    singleEntry = false;
                }
            }
        }
        if (!singleEntry) {
            continue;
        }
        memset(loopDefs, 0, (bytes) rc * sizeof(u32));
        for (u32 k = hdrPc; k <= backPc; k++) {
            if (vex_m_op_writes_dst(instrs[k].op) && instrs[k].dst < rc) {
                loopDefs[instrs[k].dst] = loopDefs[instrs[k].dst] + 1u;
            }
        }
        memset(hoistMark, 0, n);
        u32 hoistCount = 0u;
        bool hoistChg = true;
        while (hoistChg) {
            hoistChg = false;
            for (u32 k = hdrPc + 1u; k < backPc; k++) {
                if (hoistMark[k] != 0u) {
                    continue;
                }
                const VexVmInstr *ins = &instrs[k];
                u8 op = (*ins).op;
                if (!vex_m_op_is_hoistable_pure(op) || (*ins).dst >= rc) {
                    continue;
                }
                if (op == VEX_OP_CONST_I64_VAL || op == VEX_OP_CONST_BOOL_VAL) {
                    continue;
                }
                u16 d = (*ins).dst;
                if (defs[d] != 1u || loopDefs[d] != 1u) {
                    continue;
                }
                if (vex_m_vec_lanes(unit, m, d) >= 2u) {
                    continue;
                }
                bool srcsInv = true;
                if (op == VEX_OP_SLICE_LEN_VAL || op == VEX_OP_RANGE_START_VAL ||
                    op == VEX_OP_RANGE_END_VAL || op == VEX_OP_NEG_VAL ||
                    op == VEX_OP_NOT_VAL || op == VEX_OP_BNOT_VAL || op == VEX_OP_CAST_VAL) {
                    if ((*ins).a >= rc || loopDefs[(*ins).a] != 0u) {
                        srcsInv = false;
                    }
                } else if (op == VEX_OP_ADD_VAL || op == VEX_OP_SUB_VAL || op == VEX_OP_MUL_VAL ||
                           op == VEX_OP_BAND_VAL || op == VEX_OP_BOR_VAL || op == VEX_OP_BXOR_VAL) {
                    if ((*ins).a >= rc || (*ins).b >= rc ||
                        loopDefs[(*ins).a] != 0u || loopDefs[(*ins).b] != 0u) {
                        srcsInv = false;
                    }
                }
                if (srcsInv) {
                    hoistMark[k] = 1u;
                    loopDefs[d] = 0u;
                    hoistCount = hoistCount + 1u;
                    hoistChg = true;
                }
            }
        }
        if (hoistCount > 0u) {
            u32 w = 0u;
            for (u32 k = 0u; k < hdrPc; k++) {
                scratch[w++] = instrs[k];
            }
            for (u32 k = hdrPc + 1u; k < backPc; k++) {
                if (hoistMark[k] != 0u) {
                    scratch[w++] = instrs[k];
                }
            }
            for (u32 k = hdrPc; k < n; k++) {
                if (k <= hdrPc || k >= backPc || hoistMark[k] == 0u) {
                    scratch[w++] = instrs[k];
                }
            }
            memcpy(instrs, scratch, (bytes) n * sizeof(VexVmInstr));
            for (u32 pc = 0u; pc < n; pc++) {
                if (instrs[pc].op == VEX_OP_LABEL_VAL && instrs[pc].dst < lc) {
                    labelPcs[instrs[pc].dst] = pc;
                }
            }
        }
    }

    vex_m_count_uses_defs(instrs, n, rc, uses, defs, (*m).paramCount);
    for (u32 pc = 0u; pc < n; pc++) {
        if (instrs[pc].op != VEX_OP_CONST_F64_VAL || instrs[pc].dst >= rc) {
            continue;
        }
        u16 d0 = instrs[pc].dst;
        if (defs[d0] != 1u || kinds[d0] != 3u) {
            continue;
        }
        u64 bits = instrs[pc].imm;
        for (u32 k = pc + 1u; k < n; k++) {
            u8 kop = instrs[k].op;
            if (kop == VEX_OP_LABEL_VAL) {
                break;
            }
            if (kop == VEX_OP_CONST_F64_VAL && instrs[k].dst < rc &&
                instrs[k].dst != d0 && instrs[k].imm == bits &&
                defs[instrs[k].dst] == 1u && kinds[instrs[k].dst] == 3u) {
                u16 dup = instrs[k].dst;
                for (u32 u = 0u; u < n; u++) {
                    vex_m_replace_src_reg(&instrs[u], dup, d0);
                }
                instrs[k].op = VEX_OP_NOP_VAL;
            }
        }
    }

    free(kinds);
    free(uses);
    free(defs);
    free(loopDefs);
    free(scratch);
    free(hoistMark);
}

/**
 * Checks whether a bytecode instruction references any register marked in a boolean alias mask.
 * @param ins  instruction to inspect
 * @param mask byte array of length rc where non-zero indicates membership in the alias group
 * @param rc   register count
 * @return true when any operand of ins belongs to mask
 */
static bool vex_m_instr_touches_mask(const VexVmInstr *ins, const u8 *mask, u16 rc)
{
    u8 op = (*ins).op;
    switch (op) {
        case VEX_OP_NOP_VAL:
        case VEX_OP_LABEL_VAL:
        case VEX_OP_JMP_VAL:
        case VEX_OP_RET_VOID_VAL:
        case VEX_OP_TRAP_VAL:
            return false;
        case VEX_OP_BR_IF_FALSE_VAL:
        case VEX_OP_RET_VAL:
        case VEX_OP_ARG_VAL:
        case VEX_OP_DECONSTRUCT_VAL:
        case VEX_OP_SECURE_WIPE_VAL:
        case VEX_OP_SET_MODVAR_VAL:
            return (*ins).a < rc && mask[(*ins).a] != 0u;
        case VEX_OP_CONST_I64_VAL:
        case VEX_OP_CONST_F64_VAL:
        case VEX_OP_CONST_STR_VAL:
        case VEX_OP_CONST_BOOL_VAL:
        case VEX_OP_CONST_NULL_VAL:
        case VEX_OP_CONST_FN_VAL:
        case VEX_OP_ALLOC_OBJ_VAL:
        case VEX_OP_SECURE_ALLOC_VAL:
        case VEX_OP_GET_MODVAR_VAL:
        case VEX_OP_CALL_LOCAL_VAL:
        case VEX_OP_CALL_CLASS_VAL:
        case VEX_OP_CALL_BUILTIN_VAL:
        case VEX_OP_CALL_EXTERN_VAL:
        case VEX_OP_CALL_CAP_VAL:
            return (*ins).dst < rc && mask[(*ins).dst] != 0u;
        case VEX_OP_MOV_VAL:
        case VEX_OP_NEG_VAL:
        case VEX_OP_NOT_VAL:
        case VEX_OP_BNOT_VAL:
        case VEX_OP_CAST_VAL:
        case VEX_OP_BITCAST_VAL:
        case VEX_OP_SECURE_READ_VAL:
        case VEX_OP_SECURE_WRITE_VAL:
        case VEX_OP_SLICE_LEN_VAL:
        case VEX_OP_RANGE_START_VAL:
        case VEX_OP_RANGE_END_VAL:
        case VEX_OP_GET_FIELD_VAL:
        case VEX_OP_GPU_FROM_DISCRETE_VAL:
        case VEX_OP_CALL_INDIRECT_VAL:
            return ((*ins).dst < rc && mask[(*ins).dst] != 0u) ||
                   ((*ins).a < rc && mask[(*ins).a] != 0u);
        case VEX_OP_SET_FIELD_VAL:
        case VEX_OP_ALLOC_SLICE_VAL:
            return ((*ins).dst < rc && mask[(*ins).dst] != 0u) ||
                   ((*ins).b < rc && mask[(*ins).b] != 0u);
        case VEX_OP_SLICE_SUB_VAL:
        case VEX_OP_BIT_WINDOW_VAL:
            return ((*ins).dst < rc && mask[(*ins).dst] != 0u) ||
                   ((*ins).a < rc && mask[(*ins).a] != 0u) ||
                   ((*ins).b < rc && mask[(*ins).b] != 0u) ||
                   ((*ins).c < rc && mask[(*ins).c] != 0u);
        default:
            return ((*ins).dst < rc && mask[(*ins).dst] != 0u) ||
                   ((*ins).a < rc && mask[(*ins).a] != 0u) ||
                   ((*ins).b < rc && mask[(*ins).b] != 0u);
    }
}

/**
 * Scalar Replacement of Aggregates (SROA) for non-escaping ALLOC_OBJ instances.
 * Promotes non-overlapping scalar fields of non-escaping objects directly into virtual registers,
 * eliminating heap allocation, deconstruction, and memory loads/stores.
 * @param mc        Mach-O context
 * @param unit      owning bytecode unit
 * @param optM      mutable method view
 * @param pInstrs   in/out heap-owned instruction array
 * @param pRegTypes in/out heap-owned register type table
 * @param pLabelPcs in/out heap-owned label PC table
 * @return true when at least one object was scalar-replaced
 */
static bool vex_m_sroa_objects(const VexMachoCtx *mc, const VexVmUnit *unit,
                               VexVmMethod *optM, VexVmInstr **pInstrs,
                               VexVmRegType **pRegTypes, u32 **pLabelPcs)
{
    if (!mc || !unit || !optM || !pInstrs || !*pInstrs || !pRegTypes || !*pRegTypes || !pLabelPcs) {
        return false;
    }
    bool anyReplaced = false;
    for (u32 iter = 0u; iter < 16u; iter++) {
        VexVmInstr *instrs = *pInstrs;
        u32 n = (*optM).instrCount;
        u16 rc = (*optM).regCount;
        u32 lc = (*optM).labelCount;
        if (n == 0u || rc == 0u || rc + 8u > 2048u) {
            break;
        }
        u32 *uses = (u32 *) calloc(rc, sizeof(u32));
        u32 *defs = (u32 *) calloc(rc, sizeof(u32));
        u8 *mask = (u8 *) calloc(rc, 1u);
        if (!uses || !defs || !mask) {
            free(uses); free(defs); free(mask);
            break;
        }
        vex_m_count_uses_defs(instrs, n, rc, uses, defs, (*optM).paramCount);

        bool didOne = false;
        for (u32 allocPc = 0u; allocPc < n && !didOne; allocPc++) {
            if (instrs[allocPc].op != VEX_OP_ALLOC_OBJ_VAL) {
                continue;
            }
            u16 root = instrs[allocPc].dst;
            if (root >= rc || defs[root] != 1u || vex_m_vec_lanes(unit, optM, root) >= 2u) {
                continue;
            }
            memset(mask, 0, rc);
            mask[root] = 1u;
            bool grew = true;
            while (grew) {
                grew = false;
                for (u32 k = 0u; k < n; k++) {
                    if (instrs[k].op == VEX_OP_MOV_VAL &&
                        instrs[k].a < rc && instrs[k].dst < rc &&
                        mask[instrs[k].a] != 0u && mask[instrs[k].dst] == 0u &&
                        defs[instrs[k].dst] == 1u) {
                        mask[instrs[k].dst] = 1u;
                        grew = true;
                    }
                }
            }

            typedef struct VexSroaFld {
                u32          off;
                u32          sz;
                VexVmRegType rtype;
                u8           kind;
            } VexSroaFld;
            VexSroaFld flds[8];
            u32 fldCount = 0u;
            bool escaped = false;

            for (u32 k = 0u; k < n && !escaped; k++) {
                if (k == allocPc) {
                    continue;
                }
                const VexVmInstr *ci = &instrs[k];
                if (!vex_m_instr_touches_mask(ci, mask, rc)) {
                    continue;
                }
                u8 op = (*ci).op;
                if (op == VEX_OP_MOV_VAL && (*ci).dst < rc && (*ci).a < rc &&
                    mask[(*ci).dst] != 0u && mask[(*ci).a] != 0u) {
                    continue;
                }
                if (op == VEX_OP_DECONSTRUCT_VAL && (*ci).b == VEX_DECON_OBJ &&
                    (*ci).a < rc && mask[(*ci).a] != 0u) {
                    continue;
                }
                if (op == VEX_OP_GET_FIELD_VAL && (*ci).a < rc && mask[(*ci).a] != 0u &&
                    (*ci).dst < rc && mask[(*ci).dst] == 0u) {
                    u32 off = (u32) (*ci).imm;
                    u32 fsz = (*ci).c > 0u ? (u32) (*ci).c : 8u;
                    u32 mo = 0u;
                    u32 ms = 0u;
                    if (off == 0u && vex_m_find_field_meta_any(mc, unit, optM, (*ci).a, (*ci).b, &mo, &ms, nullptr)) {
                        off = mo;
                        fsz = ms;
                    }
                    VexVmRegType rt = (*pRegTypes)[(*ci).dst];
                    bool isSl = (rt.flags & VEX_CREG_SLICE) != 0u;
                    u8 fk = vex_m_type_kind(vex_m_name(unit, rt.typeIdx), isSl);
                    if (fsz != 8u || vex_m_is_pair_kind(fk) || isSl ||
                        vex_m_vec_lanes(unit, optM, (*ci).dst) >= 2u) {
                        escaped = true;
                        break;
                    }
                    i32 found = -1;
                    for (u32 fi = 0u; fi < fldCount; fi++) {
                        if (flds[fi].off == off && flds[fi].sz == fsz) {
                            found = (i32) fi;
                            break;
                        }
                        if (off < flds[fi].off + flds[fi].sz && flds[fi].off < off + fsz) {
                            escaped = true;
                            break;
                        }
                    }
                    if (escaped) {
                        break;
                    }
                    if (found >= 0) {
                        if (flds[found].kind != fk) {
                            escaped = true;
                            break;
                        }
                    } else {
                        if (fldCount >= 8u) {
                            escaped = true;
                            break;
                        }
                        flds[fldCount].off = off;
                        flds[fldCount].sz = fsz;
                        flds[fldCount].rtype = rt;
                        flds[fldCount].kind = fk;
                        fldCount++;
                    }
                    continue;
                }
                if (op == VEX_OP_SET_FIELD_VAL && (*ci).dst < rc && mask[(*ci).dst] != 0u &&
                    (*ci).b < rc && mask[(*ci).b] == 0u) {
                    u32 off = (u32) (*ci).imm;
                    u32 fsz = ((*ci).c > 0u && (*ci).c <= 64u) ? (u32) (*ci).c : 8u;
                    u32 mo = 0u;
                    u32 ms = 0u;
                    if (off == 0u && vex_m_find_field_meta_any(mc, unit, optM, (*ci).dst, (*ci).a, &mo, &ms, nullptr)) {
                        off = mo;
                        fsz = ms;
                    }
                    VexVmRegType rt = (*pRegTypes)[(*ci).b];
                    bool isSl = (rt.flags & VEX_CREG_SLICE) != 0u;
                    u8 fk = vex_m_type_kind(vex_m_name(unit, rt.typeIdx), isSl);
                    if (fsz != 8u || vex_m_is_pair_kind(fk) || isSl ||
                        vex_m_vec_lanes(unit, optM, (*ci).b) >= 2u) {
                        escaped = true;
                        break;
                    }
                    i32 found = -1;
                    for (u32 fi = 0u; fi < fldCount; fi++) {
                        if (flds[fi].off == off && flds[fi].sz == fsz) {
                            found = (i32) fi;
                            break;
                        }
                        if (off < flds[fi].off + flds[fi].sz && flds[fi].off < off + fsz) {
                            escaped = true;
                            break;
                        }
                    }
                    if (escaped) {
                        break;
                    }
                    if (found >= 0) {
                        if (flds[found].kind != fk) {
                            escaped = true;
                            break;
                        }
                    } else {
                        if (fldCount >= 8u) {
                            escaped = true;
                            break;
                        }
                        flds[fldCount].off = off;
                        flds[fldCount].sz = fsz;
                        flds[fldCount].rtype = rt;
                        flds[fldCount].kind = fk;
                        fldCount++;
                    }
                    continue;
                }
                escaped = true;
            }

            if (escaped || fldCount == 0u) {
                continue;
            }

            u16 newRc = (u16) (rc + (u16) fldCount);
            u32 newN = n - 1u + fldCount;
            VexVmInstr *nextInstrs = (VexVmInstr *) calloc((bytes) newN + 1u, sizeof(VexVmInstr));
            VexVmRegType *nextRegTypes = (VexVmRegType *) calloc((bytes) newRc + 1u, sizeof(VexVmRegType));
            if (!nextInstrs || !nextRegTypes) {
                free(nextInstrs);
                free(nextRegTypes);
                break;
            }
            memcpy(nextRegTypes, *pRegTypes, (bytes) rc * sizeof(VexVmRegType));
            for (u32 fi = 0u; fi < fldCount; fi++) {
                nextRegTypes[rc + fi] = flds[fi].rtype;
            }

            u32 outN = 0u;
            for (u32 k = 0u; k < n; k++) {
                if (k == allocPc) {
                    for (u32 fi = 0u; fi < fldCount; fi++) {
                        VexVmInstr zi;
                        memset(&zi, 0, sizeof(zi));
                        zi.op = (flds[fi].kind == 3u) ? VEX_OP_CONST_F64_VAL : VEX_OP_CONST_I64_VAL;
                        zi.dst = (u16) (rc + (u16) fi);
                        zi.imm = 0ULL;
                        nextInstrs[outN++] = zi;
                    }
                    continue;
                }
                VexVmInstr ci = instrs[k];
                if (ci.op == VEX_OP_MOV_VAL && ci.dst < rc && ci.a < rc &&
                    mask[ci.dst] != 0u && mask[ci.a] != 0u) {
                    memset(&ci, 0, sizeof(ci));
                    ci.op = VEX_OP_NOP_VAL;
                } else if (ci.op == VEX_OP_DECONSTRUCT_VAL && ci.b == VEX_DECON_OBJ &&
                           ci.a < rc && mask[ci.a] != 0u) {
                    memset(&ci, 0, sizeof(ci));
                    ci.op = VEX_OP_NOP_VAL;
                } else if (ci.op == VEX_OP_GET_FIELD_VAL && ci.a < rc && mask[ci.a] != 0u) {
                    u32 off = (u32) ci.imm;
                    u32 fsz = ci.c > 0u ? (u32) ci.c : 8u;
                    u32 mo = 0u;
                    u32 ms = 0u;
                    if (off == 0u && vex_m_find_field_meta_any(mc, unit, optM, ci.a, ci.b, &mo, &ms, nullptr)) {
                        off = mo;
                        fsz = ms;
                    }
                    u16 fReg = rc;
                    for (u32 fi = 0u; fi < fldCount; fi++) {
                        if (flds[fi].off == off && flds[fi].sz == fsz) {
                            fReg = (u16) (rc + (u16) fi);
                            break;
                        }
                    }
                    u16 origDst = ci.dst;
                    memset(&ci, 0, sizeof(ci));
                    ci.op = VEX_OP_MOV_VAL;
                    ci.dst = origDst;
                    ci.a = fReg;
                } else if (ci.op == VEX_OP_SET_FIELD_VAL && ci.dst < rc && mask[ci.dst] != 0u) {
                    u32 off = (u32) ci.imm;
                    u32 fsz = (ci.c > 0u && ci.c <= 64u) ? (u32) ci.c : 8u;
                    u32 mo = 0u;
                    u32 ms = 0u;
                    if (off == 0u && vex_m_find_field_meta_any(mc, unit, optM, ci.dst, ci.a, &mo, &ms, nullptr)) {
                        off = mo;
                        fsz = ms;
                    }
                    u16 fReg = rc;
                    for (u32 fi = 0u; fi < fldCount; fi++) {
                        if (flds[fi].off == off && flds[fi].sz == fsz) {
                            fReg = (u16) (rc + (u16) fi);
                            break;
                        }
                    }
                    u16 origVal = ci.b;
                    memset(&ci, 0, sizeof(ci));
                    ci.op = VEX_OP_MOV_VAL;
                    ci.dst = fReg;
                    ci.a = origVal;
                }
                nextInstrs[outN++] = ci;
            }
            for (u32 k = 0u; k < outN; k++) {
                if (nextInstrs[k].op == VEX_OP_LABEL_VAL && nextInstrs[k].dst < lc) {
                    (*pLabelPcs)[nextInstrs[k].dst] = k;
                }
            }
            free(*pInstrs);
            free(*pRegTypes);
            *pInstrs = nextInstrs;
            *pRegTypes = nextRegTypes;
            (*optM).instrs = nextInstrs;
            (*optM).instrCount = outN;
            (*optM).regTypes = nextRegTypes;
            (*optM).regCount = newRc;
            didOne = true;
            anyReplaced = true;
        }
        free(uses);
        free(defs);
        free(mask);
        if (!didOne) {
            break;
        }
    }
    return anyReplaced;
}

/**
 * Marks non-escaping ALLOC_OBJ registers (that were not scalar-replaced) for stack allocation.
 * @param mc            Mach-O context
 * @param unit          owning bytecode unit
 * @param m             method view
 * @param defCount      per-register static definition count
 * @param outStackObj   output flag array of length regCount
 * @param outStackBytes output aligned byte size array of length regCount
 */
static fn vex_m_analyze_stack_objs(const VexMachoCtx *mc, const VexVmUnit *unit,
                                   const VexVmMethod *m, const u32 *defCount,
                                   bool *outStackObj, u32 *outStackBytes)
{
    if (!mc || !unit || !m || !defCount || !outStackObj || !outStackBytes) {
        return;
    }
    if (((*m).flags & VEX_CFN_SCRUB_FRAME) != 0u || (*m).regCount == 0u) {
        return;
    }
    u16 rc = (*m).regCount;
    u32 n = (*m).instrCount;
    u32 totalBudget = 0u;
    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        if ((*ins).op != VEX_OP_ALLOC_OBJ_VAL) {
            continue;
        }
        u16 dst = (*ins).dst;
        if (dst >= rc || defCount[dst] != 1u || outStackObj[dst]) {
            continue;
        }
        u64 sz = vex_m_find_class_struct_size(mc, unit, m, dst, (*ins).imm);
        u32 vLanes = vex_m_vec_lanes(unit, m, dst);
        if (vLanes >= 2u) {
            sz = (u64) (vLanes * 8u);
        }
        if (sz == 0ULL || sz > 512ULL) {
            continue;
        }
        u32 aligned = (u32) ((sz + 31ULL) & ~31ULL);
        if (totalBudget + aligned > 4096u) {
            continue;
        }
        bool escapes = false;
        for (u32 k = 0u; k < n && !escapes; k++) {
            if (k == pc) {
                continue;
            }
            const VexVmInstr *ci = &(*m).instrs[k];
            u8 op = (*ci).op;
            if (op == VEX_OP_GET_FIELD_VAL && (*ci).a == dst && (*ci).dst != dst) {
                continue;
            }
            if (op == VEX_OP_SET_FIELD_VAL && (*ci).dst == dst && (*ci).b != dst) {
                continue;
            }
            if (op == VEX_OP_DECONSTRUCT_VAL && (*ci).b == VEX_DECON_OBJ && (*ci).a == dst) {
                continue;
            }
            if (vLanes >= 2u && op == VEX_OP_INDEX_GET_VAL && (*ci).a == dst && (*ci).dst != dst && (*ci).b != dst) {
                continue;
            }
            if (vLanes >= 2u && op == VEX_OP_INDEX_SET_VAL && (*ci).dst == dst && (*ci).a != dst && (*ci).b != dst) {
                continue;
            }
            u8 tmpMask[1];
            (void) tmpMask;
            if ((op == VEX_OP_BR_IF_FALSE_VAL || op == VEX_OP_RET_VAL || op == VEX_OP_ARG_VAL ||
                 op == VEX_OP_DECONSTRUCT_VAL || op == VEX_OP_SECURE_WIPE_VAL ||
                 op == VEX_OP_SET_MODVAR_VAL || op == VEX_OP_MOV_VAL || op == VEX_OP_CAST_VAL ||
                 op == VEX_OP_BITCAST_VAL || op == VEX_OP_CALL_INDIRECT_VAL) &&
                (*ci).a == dst) {
                escapes = true;
            } else if ((op == VEX_OP_SET_FIELD_VAL || op == VEX_OP_ALLOC_SLICE_VAL) && (*ci).b == dst) {
                escapes = true;
            } else if (op == VEX_OP_INDEX_SET_VAL && ((*ci).dst == dst || (*ci).a == dst || (*ci).b == dst)) {
                escapes = true;
            } else if ((op == VEX_OP_ADD_VAL || op == VEX_OP_SUB_VAL || op == VEX_OP_MUL_VAL ||
                        op == VEX_OP_DIV_VAL || op == VEX_OP_CMP_EQ_VAL || op == VEX_OP_CMP_NEQ_VAL) &&
                       ((*ci).a == dst || (*ci).b == dst)) {
                escapes = true;
            }
        }
        if (!escapes) {
            outStackObj[dst] = true;
            outStackBytes[dst] = aligned;
            totalBudget = totalBudget + aligned;
        }
    }
}

static bool vex_m_compile_method(VexMachoCtx *mc, VexArm64Buf *b, u32 mIdx)
{
    const VexVmUnit *unit = (*mc).mUnits[mIdx];
    const VexVmMethod *origM = (*mc).methods[mIdx];
    VexVmMethod optM = *origM;
    VexVmInstr *optInstrs = nullptr;
    VexVmRegType *optRegTypes = nullptr;
    u32 *optLabelPcs = nullptr;
    if ((*origM).instrCount > 0u) {
        optInstrs = (VexVmInstr *) malloc((bytes) (*origM).instrCount * sizeof(VexVmInstr));
        if (optInstrs) {
            memcpy(optInstrs, (*origM).instrs, (bytes) (*origM).instrCount * sizeof(VexVmInstr));
            optM.instrs = optInstrs;
        }
    }
    if ((*origM).regCount > 0u && (*origM).regTypes) {
        optRegTypes = (VexVmRegType *) malloc((bytes) (*origM).regCount * sizeof(VexVmRegType));
        if (optRegTypes) {
            memcpy(optRegTypes, (*origM).regTypes, (bytes) (*origM).regCount * sizeof(VexVmRegType));
            optM.regTypes = optRegTypes;
        }
    }
    if ((*origM).labelCount > 0u) {
        optLabelPcs = (u32 *) malloc((bytes) (*origM).labelCount * sizeof(u32));
        if (optLabelPcs) {
            memcpy(optLabelPcs, (*origM).labelPcs, (bytes) (*origM).labelCount * sizeof(u32));
            optM.labelPcs = optLabelPcs;
        }
    }
    if (optInstrs && !(*mc).usesTrace) {
        vex_m_strip_dead_trace(unit, optInstrs, optM.instrCount);
    }
    if (optInstrs && optRegTypes && optLabelPcs) {
        vex_m_auto_inline_method(mc, unit, mIdx, &optM, &optInstrs, &optRegTypes, &optLabelPcs);
    }
    if (optInstrs && optLabelPcs && optM.regCount > 0u) {
        u8 *tmpKinds = (u8 *) calloc(optM.regCount, 1u);
        if (tmpKinds) {
            for (u16 r = 0u; r < optM.regCount; r++) {
                bool isSl = optM.regTypes && (optM.regTypes[r].flags & VEX_CREG_SLICE) != 0u;
                const char * tn = optM.regTypes ? vex_m_name(unit, optM.regTypes[r].typeIdx) : "i64";
                tmpKinds[r] = vex_m_type_kind(tn, isSl);
            }
            vex_jit_opt_instrs(optInstrs, optM.instrCount, tmpKinds, optM.regCount,
                               optLabelPcs, optM.labelCount);
            free(tmpKinds);
        }
        if (vex_m_sroa_objects(mc, unit, &optM, &optInstrs, &optRegTypes, &optLabelPcs)) {
            u8 *tmpKinds2 = (u8 *) calloc(optM.regCount, 1u);
            if (tmpKinds2) {
                for (u16 r = 0u; r < optM.regCount; r++) {
                    bool isSl = optM.regTypes && (optM.regTypes[r].flags & VEX_CREG_SLICE) != 0u;
                    const char * tn = optM.regTypes ? vex_m_name(unit, optM.regTypes[r].typeIdx) : "i64";
                    tmpKinds2[r] = vex_m_type_kind(tn, isSl);
                }
                vex_jit_opt_instrs(optInstrs, optM.instrCount, tmpKinds2, optM.regCount,
                                   optLabelPcs, optM.labelCount);
                free(tmpKinds2);
            }
        }
        vex_m_opt_loops_and_coalesce(unit, &optM, optInstrs, optLabelPcs);
    }
    const VexVmMethod *m = &optM;
    u32 unitIdx = 0u;
    for (u32 ui = 0u; ui < (*mc).unitCount; ui++) {
        if ((*mc).units[ui] == unit) {
            unitIdx = ui;
            break;
        }
    }
    u16 rc = (*m).regCount;
    u32 n = (*m).instrCount;

    VexMachoMState st;
    memset(&st, 0, sizeof(st));
    st.mc = mc;
    st.unit = unit;
    st.method = m;
    st.unitIdx = unitIdx;
    st.regCount = rc;
    st.kinds = rc > 0u ? (u8 *) calloc(rc, 1u) : nullptr;
    st.defCount = rc > 0u ? (u32 *) calloc(rc, sizeof(u32)) : nullptr;
    st.isConst = rc > 0u ? (bool *) calloc(rc, sizeof(bool)) : nullptr;
    st.constVal = rc > 0u ? (u64 *) calloc(rc, sizeof(u64)) : nullptr;
    st.isDeadConst = rc > 0u ? (bool *) calloc(rc, sizeof(bool)) : nullptr;
    st.vregToSvLo = rc > 0u ? (u32 *) malloc((bytes) rc * sizeof(u32)) : nullptr;
    st.vregToSvHi = rc > 0u ? (u32 *) malloc((bytes) rc * sizeof(u32)) : nullptr;
    st.stackSlice = rc > 0u ? (bool *) calloc(rc, sizeof(bool)) : nullptr;
    st.stackSliceOff = rc > 0u ? (u32 *) calloc(rc, sizeof(u32)) : nullptr;
    st.stackSliceBytes = rc > 0u ? (u32 *) calloc(rc, sizeof(u32)) : nullptr;
    st.stackObj = rc > 0u ? (bool *) calloc(rc, sizeof(bool)) : nullptr;
    st.stackObjOff = rc > 0u ? (u32 *) calloc(rc, sizeof(u32)) : nullptr;
    st.stackObjBytes = rc > 0u ? (u32 *) calloc(rc, sizeof(u32)) : nullptr;
    st.labelRefs = (u32 *) calloc((*m).labelCount + 3u, sizeof(u32));
    st.labelOffs = (u32 *) calloc((*m).labelCount + 3u, sizeof(u32));
    st.epilogueLabel = (*m).labelCount;
    st.coldTrapLabel = (*m).labelCount + 1u;
    st.hasColdTrap = false;

    for (u16 r = 0u; r < rc; r++) {
        st.vregToSvLo[r] = 0xFFFFFFFFu;
        st.vregToSvHi[r] = 0xFFFFFFFFu;
        bool isSl = (*m).regTypes && ((*m).regTypes[r].flags & VEX_CREG_SLICE) != 0u;
        const char * tn = (*m).regTypes ? vex_m_name(unit, (*m).regTypes[r].typeIdx) : "i64";
        st.kinds[r] = vex_m_type_kind(tn, isSl);
    }

    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        if (op == VEX_OP_CALL_CAP_VAL && !vex_m_gpu_cap_method_name((*ins).a, nullptr)) {
            fprintf(stderr, "error: [vex-macho]: capability op 0x%04x requires full runtime; run with vexrun/vexrun-gpu\n", (u32) (*ins).a);
            (*mc).failed = true;
            return false;
        }
        if (op == VEX_OP_INDEX_GET_VAL && (*ins).a < rc && (*ins).dst < rc) {
            bool isSl = (*m).regTypes && ((*m).regTypes[(*ins).a].flags & VEX_CREG_SLICE) != 0u;
            const char * tn = (*m).regTypes ? vex_m_name(unit, (*m).regTypes[(*ins).a].typeIdx) : "";
            if (!isSl && (vex_cstr_eq(tn, "string") || vex_cstr_eq(tn, "str") ||
                          vex_cstr_eq(tn, "str256") || vex_cstr_eq(tn, "str512"))) {
                st.kinds[(*ins).dst] = 1u;
            }
        } else if (op == VEX_OP_SLICE_LEN_VAL && (*ins).dst < rc) {
            st.kinds[(*ins).dst] = 1u;
        } else if ((vex_m_is_cmp(op) || op == VEX_OP_AND_VAL || op == VEX_OP_OR_VAL ||
                    op == VEX_OP_NOT_VAL || op == VEX_OP_CONST_BOOL_VAL) && (*ins).dst < rc) {
            st.kinds[(*ins).dst] = 1u;
        } else if (op == VEX_OP_CONST_STR_VAL && (*ins).dst < rc) {
            st.kinds[(*ins).dst] = 2u;
        } else if (op == VEX_OP_CONST_F64_VAL && (*ins).dst < rc) {
            st.kinds[(*ins).dst] = 3u;
        } else if (op == VEX_OP_ALLOC_SLICE_VAL && (*ins).dst < rc) {
            st.kinds[(*ins).dst] = 4u;
        } else if (op == VEX_OP_RANGE_MAKE_VAL && (*ins).dst < rc) {
            st.kinds[(*ins).dst] = 4u;
        } else if ((op == VEX_OP_RANGE_START_VAL || op == VEX_OP_RANGE_END_VAL) && (*ins).dst < rc) {
            st.kinds[(*ins).dst] = 0u;
        } else if (op == VEX_OP_BIT_WINDOW_VAL && (*ins).dst < rc) {
            st.kinds[(*ins).dst] = 1u;
        } else if (op == VEX_OP_SLICE_SUB_VAL && (*ins).dst < rc) {
            bool isSrcStr = (*ins).a < rc &&
                            (!(*m).regTypes || ((*m).regTypes[(*ins).a].flags & VEX_CREG_SLICE) == 0u) &&
                            st.kinds[(*ins).a] == 2u;
            st.kinds[(*ins).dst] = isSrcStr ? 2u : 4u;
        } else if (op == VEX_OP_ALLOC_OBJ_VAL && (*ins).dst < rc) {
            st.kinds[(*ins).dst] = 5u;
        } else if (op == VEX_OP_GPU_FROM_DISCRETE_VAL && (*ins).dst < rc) {
            st.kinds[(*ins).dst] = 1u;
        } else if (op == VEX_OP_CALL_CAP_VAL && (*ins).dst < rc) {
            st.kinds[(*ins).dst] = ((*ins).a == VEX_CAP_OP_GPU_DEVICE_NAME) ? 2u : 1u;
        } else if (op == VEX_OP_GET_FIELD_VAL && (*ins).a < rc && (*ins).dst < rc) {
            bool dstSl = (*m).regTypes && ((*m).regTypes[(*ins).dst].flags & VEX_CREG_SLICE) != 0u;
            if (dstSl) {
                st.kinds[(*ins).dst] = 4u;
            } else if (vex_m_vec_lanes(unit, m, (*ins).a) >= 2u) {
                st.kinds[(*ins).dst] = vex_m_vec_elem_kind(unit, m, (*ins).a, nullptr);
            } else {
                u32 fOff = 0u;
                u32 fSz = 0u;
                u8 fKind = 0u;
                bool matched = vex_m_find_field_meta_any(mc, unit, m, (*ins).a, (*ins).b, &fOff, &fSz, &fKind);
                if (matched &&
                    ((*ins).c == 0u || (u32) (*ins).c == fSz) &&
                    ((*ins).imm == 0 || (u32) (*ins).imm == fOff)) {
                    st.kinds[(*ins).dst] = fKind;
                } else if ((*ins).c == 16u && !vex_m_is_pair_kind(st.kinds[(*ins).dst])) {
                    st.kinds[(*ins).dst] = (*ins).d != 0u ? 5u : 4u;
                }
            }
        }
        if ((op == VEX_OP_JMP_VAL || op == VEX_OP_BR_IF_FALSE_VAL) && (*ins).dst < (*m).labelCount) {
            st.labelRefs[(*ins).dst] = st.labelRefs[(*ins).dst] + 1u;
        }
        if (op == VEX_OP_ARG_VAL) {
            u32 needArgs = (u32) (*ins).dst + 1u;
            if (needArgs > st.maxCallArgs) {
                st.maxCallArgs = needArgs;
            }
        }
        if (op == VEX_OP_CALL_LOCAL_VAL || op == VEX_OP_CALL_CLASS_VAL ||
            op == VEX_OP_CALL_BUILTIN_VAL || op == VEX_OP_CALL_EXTERN_VAL ||
            op == VEX_OP_CALL_INDIRECT_VAL || op == VEX_OP_CALL_CAP_VAL ||
            op == VEX_OP_GPU_FROM_DISCRETE_VAL) {
            st.hasAnyCall = true;
            if (op == VEX_OP_CALL_CAP_VAL && st.maxCallArgs < 6u) {
                st.maxCallArgs = 6u;
            }
        }
    }

    for (u16 p = 0u; p < (*m).paramCount && p < rc; p++) {
        st.defCount[p] = st.defCount[p] + 1u;
    }
    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        if (op != VEX_OP_NOP_VAL && op != VEX_OP_LABEL_VAL && op != VEX_OP_JMP_VAL &&
            op != VEX_OP_BR_IF_FALSE_VAL && op != VEX_OP_RET_VAL && op != VEX_OP_RET_VOID_VAL &&
            op != VEX_OP_TRAP_VAL && op != VEX_OP_ARG_VAL && op != VEX_OP_DECONSTRUCT_VAL &&
            op != VEX_OP_SECURE_WIPE_VAL &&
            op != VEX_OP_INDEX_SET_VAL && op != VEX_OP_SET_FIELD_VAL && op != VEX_OP_SET_MODVAR_VAL) {
            if ((*ins).dst < rc) {
                st.defCount[(*ins).dst] = st.defCount[(*ins).dst] + 1u;
            }
        }
    }
    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        if ((*ins).dst >= rc || st.defCount[(*ins).dst] != 1u) {
            continue;
        }
        if (op == VEX_OP_CONST_I64_VAL && st.kinds[(*ins).dst] <= 1u) {
            st.isConst[(*ins).dst] = true;
            st.constVal[(*ins).dst] = (*ins).imm;
        } else if (op == VEX_OP_CONST_BOOL_VAL) {
            st.isConst[(*ins).dst] = true;
            st.constVal[(*ins).dst] = ((*ins).a != 0u || (*ins).imm != 0u) ? 1u : 0u;
        } else if (op == VEX_OP_CAST_VAL && (*ins).a < rc && st.isConst[(*ins).a] &&
                   st.kinds[(*ins).dst] <= 1u && st.kinds[(*ins).a] <= 1u) {
            const char * dt = (*m).regTypes ? vex_m_name(unit, (*m).regTypes[(*ins).dst].typeIdx) : "i64";
            const char * srcT = (*m).regTypes ? vex_m_name(unit, (*m).regTypes[(*ins).a].typeIdx) : "i64";
            if (!vex_cstr_eq(dt, "fix64") && !vex_cstr_eq(srcT, "fix64")) {
                st.isConst[(*ins).dst] = true;
                st.constVal[(*ins).dst] = vex_m_cast_const_int(st.constVal[(*ins).a], dt);
            }
        }
    }

    vex_jit_analyze_stack_slices_raw(unit, m, rc, st.defCount, st.isConst, st.constVal,
                                     st.stackSlice, st.stackSliceBytes);
    vex_m_analyze_stack_objs(mc, unit, m, st.defCount, st.stackObj, st.stackObjBytes);

    st.svs = (VexMachoSv *) calloc((bytes) rc * 2u + 1u, sizeof(VexMachoSv));
    st.svCount = 0u;
    for (u16 r = 0u; r < rc; r++) {
        if (st.isConst[r]) {
            st.isDeadConst[r] = true;
            continue;
        }
        u32 lo = st.svCount++;
        st.svs[lo].vreg = r;
        st.svs[lo].part = 0u;
        st.svs[lo].isFp = (st.kinds[r] == 3u) ? 1u : 0u;
        st.svs[lo].startPc = n + 1u;
        st.svs[lo].physReg = -1;
        st.vregToSvLo[r] = lo;
        if (vex_m_is_pair_kind(st.kinds[r])) {
            u32 hi = st.svCount++;
            st.svs[hi].vreg = r;
            st.svs[hi].part = 1u;
            st.svs[hi].startPc = n + 1u;
            st.svs[hi].physReg = -1;
            st.vregToSvHi[r] = hi;
        }
    }

    u32 *ld = (u32 *) calloc(n + 1u, sizeof(u32));
    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        if (((*ins).op == VEX_OP_JMP_VAL || (*ins).op == VEX_OP_BR_IF_FALSE_VAL) &&
            (*ins).dst < (*m).labelCount) {
            u32 t = (*m).labelPcs[(*ins).dst];
            if (t < pc) {
                for (u32 k = t; k <= pc; k++) {
                    ld[k] = ld[k] + 1u;
                }
            }
        }
    }
    for (u16 p = 0u; p < (*m).paramCount && p < rc; p++) {
        vex_m_touch(&st, p, 0u, 4u);
    }
    u16 lastArg0Reg = 0xFFFFu;
    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        if (op == VEX_OP_ARG_VAL && (*ins).dst == 0u) {
            lastArg0Reg = (*ins).a;
        }
        if (op == VEX_OP_CALL_BUILTIN_VAL && lastArg0Reg < rc) {
            const char *bo = vex_m_name(unit, (*ins).a);
            const char *bm = vex_m_name(unit, (*ins).b);
            if (vex_cstr_eq(bo, "Object") && vex_cstr_eq(bm, "address")) {
                u8 lk = st.kinds[lastArg0Reg];
                if (lk == 0u || lk == 1u || lk == 3u) {
                    u32 asv = st.vregToSvLo[lastArg0Reg];
                    if (asv != 0xFFFFFFFFu) {
                        st.svs[asv].addrTaken = true;
                    }
                    st.isDeadConst[lastArg0Reg] = false;
                }
            }
            lastArg0Reg = 0xFFFFu;
        } else if (op == VEX_OP_CALL_LOCAL_VAL || op == VEX_OP_CALL_CLASS_VAL ||
                   op == VEX_OP_CALL_EXTERN_VAL || op == VEX_OP_CALL_CAP_VAL ||
                   op == VEX_OP_CALL_INDIRECT_VAL) {
            lastArg0Reg = 0xFFFFu;
        }
        u32 d = ld[pc] > 4u ? 4u : ld[pc];
        u64 w = 1ULL << (d * 2u);
        if (op == VEX_OP_NOP_VAL || op == VEX_OP_LABEL_VAL || op == VEX_OP_JMP_VAL ||
            op == VEX_OP_RET_VOID_VAL || op == VEX_OP_TRAP_VAL) {
            continue;
        }
        if (op == VEX_OP_BR_IF_FALSE_VAL || op == VEX_OP_RET_VAL || op == VEX_OP_ARG_VAL ||
            op == VEX_OP_DECONSTRUCT_VAL || op == VEX_OP_SECURE_WIPE_VAL || op == VEX_OP_SET_MODVAR_VAL) {
            vex_m_touch(&st, (*ins).a, pc, w);
        } else if (op == VEX_OP_CONST_I64_VAL || op == VEX_OP_CONST_F64_VAL ||
                   op == VEX_OP_CONST_STR_VAL || op == VEX_OP_CONST_BOOL_VAL ||
                   op == VEX_OP_CONST_NULL_VAL || op == VEX_OP_ALLOC_OBJ_VAL ||
                   op == VEX_OP_SECURE_ALLOC_VAL || op == VEX_OP_GET_MODVAR_VAL) {
            vex_m_touch(&st, (*ins).dst, pc, w);
        } else if (op == VEX_OP_MOV_VAL || op == VEX_OP_NEG_VAL || op == VEX_OP_NOT_VAL ||
                   op == VEX_OP_BNOT_VAL || op == VEX_OP_CAST_VAL || op == VEX_OP_BITCAST_VAL ||
                   op == VEX_OP_SECURE_READ_VAL || op == VEX_OP_SECURE_WRITE_VAL ||
                   op == VEX_OP_SLICE_LEN_VAL || op == VEX_OP_RANGE_START_VAL ||
                   op == VEX_OP_RANGE_END_VAL || op == VEX_OP_GET_FIELD_VAL ||
                   op == VEX_OP_GPU_FROM_DISCRETE_VAL) {
            vex_m_touch(&st, (*ins).dst, pc, w);
            vex_m_touch(&st, (*ins).a, pc, w);
        } else if (op == VEX_OP_SET_FIELD_VAL) {
            vex_m_touch(&st, (*ins).dst, pc, w);
            vex_m_touch(&st, (*ins).b, pc, w);
        } else if (op == VEX_OP_INDEX_SET_VAL) {
            vex_m_touch(&st, (*ins).dst, pc, w);
            vex_m_touch(&st, (*ins).a, pc, w);
            vex_m_touch(&st, (*ins).b, pc, w);
        } else if (op == VEX_OP_SLICE_SUB_VAL || op == VEX_OP_BIT_WINDOW_VAL) {
            vex_m_touch(&st, (*ins).dst, pc, w);
            vex_m_touch(&st, (*ins).a, pc, w);
            vex_m_touch(&st, (*ins).b, pc, w);
            vex_m_touch(&st, (*ins).c, pc, w);
        } else if (op == VEX_OP_ALLOC_SLICE_VAL) {
            vex_m_touch(&st, (*ins).dst, pc, w);
            vex_m_touch(&st, (*ins).b, pc, w);
        } else if (op == VEX_OP_CALL_LOCAL_VAL || op == VEX_OP_CALL_CLASS_VAL ||
                   op == VEX_OP_CALL_BUILTIN_VAL || op == VEX_OP_CALL_EXTERN_VAL ||
                   op == VEX_OP_CALL_CAP_VAL) {
            vex_m_touch(&st, (*ins).dst, pc, w);
        } else if (op == VEX_OP_CALL_INDIRECT_VAL) {
            vex_m_touch(&st, (*ins).dst, pc, w);
            vex_m_touch(&st, (*ins).a, pc, w);
        } else {
            vex_m_touch(&st, (*ins).dst, pc, w);
            vex_m_touch(&st, (*ins).a, pc, w);
            vex_m_touch(&st, (*ins).b, pc, w);
        }
    }

    bool chg = true;
    for (u32 it = 0u; chg && it < 8u; it++) {
        chg = false;
        for (u32 pc = 0u; pc < n; pc++) {
            const VexVmInstr *ins = &(*m).instrs[pc];
            if (((*ins).op == VEX_OP_JMP_VAL || (*ins).op == VEX_OP_BR_IF_FALSE_VAL) &&
                (*ins).dst < (*m).labelCount) {
                u32 t = (*m).labelPcs[(*ins).dst];
                if (t < pc) {
                    for (u32 s = 0u; s < st.svCount; s++) {
                        if (st.svs[s].startPc <= t && st.svs[s].endPc >= t && st.svs[s].endPc < pc) {
                            st.svs[s].endPc = pc;
                            chg = true;
                        }
                    }
                }
            }
        }
    }

    bool hasAnyStubCall = st.hasAnyCall;
    for (u32 pc = 0u; pc < n; pc++) {
        const VexVmInstr *cins = &(*m).instrs[pc];
        if (((*cins).op == VEX_OP_ALLOC_SLICE_VAL && (*cins).dst < rc && st.stackSlice[(*cins).dst]) ||
            ((*cins).op == VEX_OP_DECONSTRUCT_VAL && (*cins).b == VEX_DECON_SLICE &&
             (*cins).a < rc && st.stackSlice[(*cins).a]) ||
            ((*cins).op == VEX_OP_ALLOC_OBJ_VAL && (*cins).dst < rc && st.stackObj[(*cins).dst]) ||
            ((*cins).op == VEX_OP_DECONSTRUCT_VAL && (*cins).b == VEX_DECON_OBJ &&
             (*cins).a < rc && st.stackObj[(*cins).a])) {
            continue;
        }
        if (!vex_m_instr_calls(mc, unit, m, cins)) {
            continue;
        }
        hasAnyStubCall = true;
        for (u32 s = 0u; s < st.svCount; s++) {
            bool liveBefore = (st.svs[s].startPc < pc) ||
                              (pc == 0u && st.svs[s].vreg < (*m).paramCount) ||
                              ((*cins).op == VEX_OP_GPU_FROM_DISCRETE_VAL && st.svs[s].vreg == (*cins).dst);
            if (liveBefore && st.svs[s].endPc >= pc) {
                st.svs[s].crossesCall = true;
            }
        }
    }

    u32 *ord = (u32 *) malloc((bytes) (st.svCount + 1u) * sizeof(u32));
    u32 liveN = 0u;
    for (u32 s = 0u; s < st.svCount; s++) {
        if (st.svs[s].startPc <= st.svs[s].endPc) {
            ord[liveN++] = s;
        }
    }
    for (u32 i = 1u; i < liveN; i++) {
        u32 key = ord[i];
        u64 kw = st.svs[key].weight;
        u32 j = i;
        while (j > 0u && st.svs[ord[j - 1u]].weight < kw) {
            ord[j] = ord[j - 1u];
            j--;
        }
        ord[j] = key;
    }

    u32 spillBytes = 0u;
    for (u32 oi = 0u; oi < liveN; oi++) {
        VexMachoSv *sv = &st.svs[ord[oi]];
        if ((*sv).addrTaken) {
            (*sv).spillOff = (i32) spillBytes;
            spillBytes = spillBytes + 8u;
            continue;
        }
        bool ok = false;
        if ((*sv).isFp != 0u) {
            if (!(*sv).crossesCall) {
                for (u32 ri = 0u; ri < 20u; ri++) {
                    u8 pr = s_mCallerFprs[ri];
                    bool busy = false;
                    for (u32 pj = 0u; pj < oi; pj++) {
                        VexMachoSv *o = &st.svs[ord[pj]];
                        if ((*o).isFp != 0u && (*o).physReg == (i8) pr &&
                            !((*o).endPc < (*sv).startPc || (*sv).endPc < (*o).startPc)) {
                            busy = true;
                            break;
                        }
                    }
                    if (!busy) {
                        (*sv).physReg = (i8) pr;
                        ok = true;
                        break;
                    }
                }
            }
            if (!ok) {
                for (u32 ri = 0u; ri < 8u; ri++) {
                    u8 pr = s_mCalleeFprs[ri];
                    bool busy = false;
                    for (u32 pj = 0u; pj < oi; pj++) {
                        VexMachoSv *o = &st.svs[ord[pj]];
                        if ((*o).isFp != 0u && (*o).physReg == (i8) pr &&
                            !((*o).endPc < (*sv).startPc || (*sv).endPc < (*o).startPc)) {
                            busy = true;
                            break;
                        }
                    }
                    if (!busy) {
                        (*sv).physReg = (i8) pr;
                        st.usedCalleeFpr[ri] = true;
                        ok = true;
                        break;
                    }
                }
            }
            if (!ok) {
                (*sv).spillOff = (i32) spillBytes;
                spillBytes = spillBytes + 8u;
            }
            continue;
        }
        if (!(*sv).crossesCall) {
            for (u32 ri = 0u; ri < 11u; ri++) {
                u8 pr = s_mCallerGprs[ri];
                if ((*sv).vreg < (*m).paramCount && pr <= 7u) {
                    continue;
                }
                bool busy = false;
                for (u32 pj = 0u; pj < oi; pj++) {
                    VexMachoSv *o = &st.svs[ord[pj]];
                    if ((*o).isFp == 0u && (*o).physReg == (i8) pr && !((*o).endPc < (*sv).startPc || (*sv).endPc < (*o).startPc)) {
                        busy = true;
                        break;
                    }
                }
                if (!busy) {
                    (*sv).physReg = (i8) pr;
                    ok = true;
                    break;
                }
            }
        }
        if (!ok) {
            for (u32 ri = 0u; ri < 10u; ri++) {
                u8 pr = s_mCalleeGprs[ri];
                bool busy = false;
                for (u32 pj = 0u; pj < oi; pj++) {
                    VexMachoSv *o = &st.svs[ord[pj]];
                    if ((*o).isFp == 0u && (*o).physReg == (i8) pr && !((*o).endPc < (*sv).startPc || (*sv).endPc < (*o).startPc)) {
                        busy = true;
                        break;
                    }
                }
                if (!busy) {
                    (*sv).physReg = (i8) pr;
                    st.usedCalleeGpr[ri] = true;
                    ok = true;
                    break;
                }
            }
        }
        if (!ok) {
            (*sv).spillOff = (i32) spillBytes;
            spillBytes = spillBytes + 8u;
        }
    }
    free(ord);
    free(ld);

    for (u32 ri = 0u; ri < 10u; ri++) {
        if (st.usedCalleeGpr[ri]) {
            st.savedGprList[st.savedGprCount++] = s_mCalleeGprs[ri];
        }
    }
    for (u32 ri = 0u; ri < 8u; ri++) {
        if (st.usedCalleeFpr[ri]) {
            st.savedFprList[st.savedFprCount++] = s_mCalleeFprs[ri];
        }
    }
    u32 saveBytes = 16u + (st.savedGprCount + 1u) / 2u * 16u + (st.savedFprCount + 1u) / 2u * 16u;
    for (u32 s = 0u; s < st.svCount; s++) {
        if (st.svs[s].physReg < 0) {
            st.svs[s].spillOff = st.svs[s].spillOff + (i32) saveBytes;
        }
    }
    u32 curOff = saveBytes + ((spillBytes + 15u) & ~15u);
    st.argSlotsOff = curOff;
    st.argHintsOff = curOff;
    if (st.hasAnyCall && st.maxCallArgs > 0u) {
        curOff = curOff + st.maxCallArgs * 16u;
        st.argHintsOff = curOff;
        curOff = curOff + st.maxCallArgs * 2u;
    }
    bool hasAnyStackSlice = false;
    for (u16 r = 0u; r < rc; r++) {
        if (st.stackSlice[r]) {
            hasAnyStackSlice = true;
            curOff = (curOff + 15u) & ~15u;
            st.stackSliceOff[r] = curOff;
            curOff = curOff + st.stackSliceBytes[r];
        }
    }
    bool hasAnyStackObj = false;
    for (u16 r = 0u; r < rc; r++) {
        if (st.stackObj[r]) {
            hasAnyStackObj = true;
            curOff = (curOff + 15u) & ~15u;
            st.stackObjOff[r] = curOff;
            curOff = curOff + st.stackObjBytes[r];
        }
    }
    bool hasAnyVecLoop = false;
    for (u32 pc = 0u; pc < n && !hasAnyVecLoop; pc++) {
        if ((*m).instrs[pc].op == VEX_OP_LABEL_VAL && (*m).instrs[pc].dst < (*m).labelCount) {
            VexMachoVecLoop probeVl;
            if (vex_m_match_vec_loop(&st, pc, &probeVl)) {
                hasAnyVecLoop = true;
            }
        }
    }
    u32 paramGprCnt = 0u;
    bool hasStackParams = false;
    for (u16 p = 0u; p < (*m).paramCount && p < rc; p++) {
        if (vex_m_is_pair_kind(st.kinds[p]) && st.vregToSvHi[p] != 0xFFFFFFFFu) {
            if (paramGprCnt + 1u < 8u) {
                paramGprCnt = paramGprCnt + 2u;
            } else {
                paramGprCnt = 8u;
                hasStackParams = true;
            }
        } else if (paramGprCnt < 8u) {
            paramGprCnt = paramGprCnt + 1u;
        } else {
            hasStackParams = true;
        }
    }
    if (hasAnyVecLoop) {
        curOff = (curOff + 15u) & ~15u;
        st.vecScratchOff = curOff;
        curOff = curOff + 176u;
    }
    st.framelessLeaf = !hasAnyStubCall && !hasAnyVecLoop && !hasAnyStackSlice && !hasAnyStackObj &&
                       !hasStackParams && spillBytes == 0u &&
                       st.savedGprCount == 0u && st.savedFprCount == 0u &&
                       ((*m).flags & VEX_CFN_SCRUB_FRAME) == 0u;
    st.frameBytes = st.framelessLeaf ? 0u : ((curOff + 15u) & ~15u);

    (*mc).methodOffs[mIdx] = vex_a64_pos(b);
    u8 *skipPc = nullptr;
    VexMachoJtPending *jtPend = nullptr;
    u32 stackCallArgRegs[VEX_MACHO_STACK_ARG_FAST];
    u32 *callArgRegs = stackCallArgRegs;
    memset(stackCallArgRegs, 0, sizeof(stackCallArgRegs));
    u32 jtPendCount = 0u;
    u32 jtPendCap = 0u;

    if (((*m).flags & VEX_CFN_SCRUB_FRAME) == 0u && (*m).paramCount <= 8u) {
        bool paramsOk = true;
        for (u16 p = 0u; p < (*m).paramCount && p < rc; p++) {
            if (st.kinds[p] > 2u) {
                paramsOk = false;
                break;
            }
        }
        if (paramsOk) {
            bool canTail = true;
            bool seenCall = false;
            bool seenRet = false;
            u32 tcArgs = 0u;
            u32 tcSymIdx = 0u;
            u16 tcCallDst = 0u;
            bool tcArgIsConst[8];
            u64 tcArgConstVal[8];
            bool tcArgSeen[8];
            memset(tcArgIsConst, 0, sizeof(tcArgIsConst));
            memset(tcArgConstVal, 0, sizeof(tcArgConstVal));
            memset(tcArgSeen, 0, sizeof(tcArgSeen));
            for (u32 pc = 0u; pc < (*m).instrCount && canTail; pc++) {
                const VexVmInstr *ins = &(*m).instrs[pc];
                u8 op = (*ins).op;
                if (op == VEX_OP_NOP_VAL || op == VEX_OP_LABEL_VAL) {
                    continue;
                }
                if (seenRet) {
                    canTail = false;
                    break;
                }
                if (!seenCall) {
                    if (op == VEX_OP_CONST_I64_VAL || op == VEX_OP_CONST_BOOL_VAL) {
                        if ((*ins).dst < (*m).paramCount || (*ins).dst >= rc) {
                            canTail = false;
                        }
                    } else if (op == VEX_OP_ARG_VAL) {
                        u16 slot = (*ins).dst;
                        u16 src = (*ins).a;
                        if (slot >= 8u || src >= rc || st.kinds[src] > 2u) {
                            canTail = false;
                        } else if (src == slot && slot < (*m).paramCount) {
                            tcArgIsConst[slot] = false;
                            tcArgSeen[slot] = true;
                        } else if (src >= (*m).paramCount && st.isConst[src]) {
                            tcArgIsConst[slot] = true;
                            tcArgConstVal[slot] = (u64) st.constVal[src];
                            tcArgSeen[slot] = true;
                        } else {
                            canTail = false;
                        }
                        if ((u32) (slot + 1u) > tcArgs) {
                            tcArgs = (u32) (slot + 1u);
                        }
                    } else if (op == VEX_OP_CALL_EXTERN_VAL) {
                        u32 rawArgs = (*ins).c > 0u ? (u32) (*ins).c : (u32) (*ins).d;
                        if (rawArgs != tcArgs || tcArgs > 8u) {
                            canTail = false;
                        } else {
                            for (u32 ai = 0u; ai < tcArgs; ai++) {
                                if (!tcArgSeen[ai]) {
                                    canTail = false;
                                    break;
                                }
                            }
                        }
                        if (canTail) {
                            seenCall = true;
                            tcCallDst = (*ins).dst;
                            tcSymIdx = vex_m_intern_ext_sym(mc, vex_m_name(unit, (*ins).a));
                        }
                    } else {
                        canTail = false;
                    }
                } else {
                    if (op == VEX_OP_RET_VOID_VAL) {
                        seenRet = true;
                    } else if (op == VEX_OP_RET_VAL && (*ins).a == tcCallDst && tcCallDst < rc) {
                        if (st.kinds[tcCallDst] == 3u || vex_m_is_pair_kind(st.kinds[tcCallDst])) {
                            canTail = false;
                        } else if ((*m).regTypes) {
                            const char * rt = vex_m_name(unit, (*m).regTypes[tcCallDst].typeIdx);
                            if (vex_cstr_eq(rt, "i32") || vex_cstr_eq(rt, "i16") || vex_cstr_eq(rt, "i8") ||
                                vex_cstr_eq(rt, "u32") || vex_cstr_eq(rt, "u16") || vex_cstr_eq(rt, "u8")) {
                                canTail = false;
                            }
                        }
                        seenRet = true;
                    } else {
                        canTail = false;
                    }
                }
            }
            if (canTail && seenCall && seenRet) {
                for (u32 ai = 0u; ai < tcArgs; ai++) {
                    if (tcArgIsConst[ai]) {
                        vex_a64_mov_imm64(b, ai, tcArgConstVal[ai]);
                    }
                }
                vex_m_emit_b_extern(mc, b, tcSymIdx);
                goto method_cleanup;
            }
        }
    }

    if (!st.framelessLeaf) {
        vex_a64_sub_sp(b, st.frameBytes, 16u);
        vex_a64_stp_off(b, 29u, 30u, 31u, 0);
        vex_a64_mov_sp(b, 29u, 31u);
        u32 off = 16u;
        for (u32 i = 0u; i < st.savedGprCount; i = i + 2u) {
            u32 r1 = st.savedGprList[i];
            u32 r2 = (i + 1u < st.savedGprCount) ? st.savedGprList[i + 1u] : 31u;
            vex_a64_stp_off(b, r1, r2, 31u, (i32) off);
            off = off + 16u;
        }
        for (u32 i = 0u; i < st.savedFprCount; i = i + 2u) {
            u32 f1 = st.savedFprList[i];
            if (i + 1u < st.savedFprCount) {
                vex_a64_stp_d_off(b, f1, st.savedFprList[i + 1u], 31u, (i32) off);
            } else {
                vex_a64_str_d_off(b, f1, 31u, off, 16u);
            }
            off = off + 16u;
        }
    }

    u32 paramGpr = 0u;
    u32 paramStackOff = 0u;
    for (u16 p = 0u; p < (*m).paramCount && p < rc; p++) {
        if (vex_m_is_pair_kind(st.kinds[p]) && st.vregToSvHi[p] != 0xFFFFFFFFu) {
            if (paramGpr + 1u < 8u) {
                vex_m_store_sv(b, &st, st.vregToSvLo[p], paramGpr);
                vex_m_store_sv(b, &st, st.vregToSvHi[p], paramGpr + 1u);
                paramGpr = paramGpr + 2u;
            } else {
                paramGpr = 8u;
                vex_a64_ldr_x_off(b, 16u, 29u, st.frameBytes + paramStackOff, 17u);
                vex_m_store_sv(b, &st, st.vregToSvLo[p], 16u);
                vex_a64_ldr_x_off(b, 16u, 29u, st.frameBytes + paramStackOff + 8u, 17u);
                vex_m_store_sv(b, &st, st.vregToSvHi[p], 16u);
                paramStackOff = paramStackOff + 16u;
            }
        } else if (paramGpr < 8u) {
            vex_m_store_sv(b, &st, st.vregToSvLo[p], paramGpr);
            paramGpr = paramGpr + 1u;
        } else {
            vex_a64_ldr_x_off(b, 16u, 29u, st.frameBytes + paramStackOff, 17u);
            vex_m_store_sv(b, &st, st.vregToSvLo[p], 16u);
            paramStackOff = paramStackOff + 8u;
        }
    }

    if (st.maxCallArgs > VEX_MACHO_STACK_ARG_FAST) {
        callArgRegs = (u32 *) calloc((bytes) st.maxCallArgs, sizeof(u32));
        if (!callArgRegs) {
            callArgRegs = stackCallArgRegs;
            (*mc).failed = true;
            goto method_cleanup;
        }
    }
    u32 callArgCount = 0u;
    skipPc = (u8 *) calloc((bytes) n + 1u, 1u);

    for (u32 pc = 0u; pc < n; pc++) {
        for (u32 jp = 0u; jp < jtPendCount; jp++) {
            if (jtPend[jp].byPc && jtPend[jp].targetId == pc) {
                (*mc).jtTargets[jtPend[jp].jtEntryIdx] = vex_a64_pos(b);
            }
        }
        if (skipPc && skipPc[pc] != 0u) {
            continue;
        }
        const VexVmInstr *ins = &(*m).instrs[pc];
        u8 op = (*ins).op;
        u8 fl = (*ins).flags;
        u16 dst = (*ins).dst;
        u16 a = (*ins).a;
        u16 bOp = (*ins).b;
        u16 c = (*ins).c;
        u16 d = (*ins).d;
        u64 imm = (*ins).imm;

        if (op == VEX_OP_LABEL_VAL) {
            if (dst < (*m).labelCount) {
                VexMachoVecLoop vl;
                if (vex_m_match_vec_loop(&st, pc, &vl)) {
                    vex_m_emit_vec_loop(b, &st, &vl);
                }
                st.labelOffs[dst] = vex_a64_pos(b);
            }
            continue;
        }
        if (op == VEX_OP_NOP_VAL) {
            continue;
        }

        if (op == VEX_OP_CONST_I64_VAL && skipPc && (*m).labelPcs) {
            i64 jtVals[256];
            u32 jtTgt[256];
            u32 jtArmPc[256];
            u32 jtN = 0u;
            u16 jtVar = 0xFFFFu;
            u32 jtDefLbl = 0xFFFFFFFFu;
            bool jtIsSwitch = false;
            u32 jtEndPc = pc;

            u32 curPc = pc;
            while (curPc + 4u < n && jtN < 256u) {
                const VexVmInstr *k0 = &(*m).instrs[curPc];
                const VexVmInstr *k1 = &(*m).instrs[curPc + 1u];
                const VexVmInstr *k2 = &(*m).instrs[curPc + 2u];
                const VexVmInstr *k3 = &(*m).instrs[curPc + 3u];
                const VexVmInstr *k4 = &(*m).instrs[curPc + 4u];
                if ((*k0).op != VEX_OP_CONST_I64_VAL || (*k1).op != VEX_OP_CMP_EQ_VAL ||
                    (*k2).op != VEX_OP_BR_IF_FALSE_VAL || (*k3).op != VEX_OP_JMP_VAL ||
                    (*k4).op != VEX_OP_LABEL_VAL) {
                    break;
                }
                u16 scrut = 0xFFFFu;
                if ((*k1).b == (*k0).dst) {
                    scrut = (*k1).a;
                } else if ((*k1).a == (*k0).dst) {
                    scrut = (*k1).b;
                } else {
                    break;
                }
                if (scrut >= rc || st.kinds[scrut] > 1u || (*k2).a != (*k1).dst ||
                    (*k2).dst != (*k4).dst || (*k4).dst >= (*m).labelCount ||
                    st.labelRefs[(*k4).dst] != 1u || (*k3).dst >= (*m).labelCount) {
                    break;
                }
                if (jtN == 0u) {
                    jtVar = scrut;
                } else if (scrut != jtVar) {
                    break;
                }
                jtVals[jtN] = (i64) (*k0).imm;
                jtTgt[jtN] = (*k3).dst;
                jtArmPc[jtN] = curPc;
                jtN++;
                curPc = curPc + 5u;
            }
            if (jtN >= 4u && curPc < n && (*m).instrs[curPc].op == VEX_OP_JMP_VAL &&
                (*m).instrs[curPc].dst < (*m).labelCount) {
                jtDefLbl = (*m).instrs[curPc].dst;
                jtIsSwitch = true;
                jtEndPc = curPc;
            } else {
                jtN = 0u;
                jtVar = 0xFFFFu;
                jtDefLbl = 0xFFFFFFFFu;
                curPc = pc;
                while (curPc + 3u < n && jtN < 256u) {
                    const VexVmInstr *k0 = &(*m).instrs[curPc];
                    const VexVmInstr *k1 = &(*m).instrs[curPc + 1u];
                    const VexVmInstr *k2 = &(*m).instrs[curPc + 2u];
                    if ((*k0).op != VEX_OP_CONST_I64_VAL || (*k1).op != VEX_OP_CMP_EQ_VAL ||
                        (*k2).op != VEX_OP_BR_IF_FALSE_VAL) {
                        break;
                    }
                    u16 scrut = 0xFFFFu;
                    if ((*k1).b == (*k0).dst) {
                        scrut = (*k1).a;
                    } else if ((*k1).a == (*k0).dst) {
                        scrut = (*k1).b;
                    } else {
                        break;
                    }
                    if (scrut >= rc || st.kinds[scrut] > 1u || (*k2).a != (*k1).dst ||
                        (*k2).dst >= (*m).labelCount || st.labelRefs[(*k2).dst] != 1u) {
                        break;
                    }
                    u32 nextLbl = (*k2).dst;
                    u32 nextLblPc = (*m).labelPcs[nextLbl];
                    if (nextLblPc <= curPc + 3u || nextLblPc >= n) {
                        break;
                    }
                    u32 lastPc = nextLblPc - 1u;
                    while (lastPc > curPc + 2u && (*m).instrs[lastPc].op == VEX_OP_NOP_VAL) {
                        lastPc = lastPc - 1u;
                    }
                    u8 endOp = (*m).instrs[lastPc].op;
                    if (endOp != VEX_OP_RET_VAL && endOp != VEX_OP_RET_VOID_VAL && endOp != VEX_OP_JMP_VAL) {
                        break;
                    }
                    if (jtN == 0u) {
                        jtVar = scrut;
                    } else if (scrut != jtVar) {
                        break;
                    }
                    jtVals[jtN] = (i64) (*k0).imm;
                    jtTgt[jtN] = curPc + 3u;
                    jtArmPc[jtN] = curPc;
                    jtN++;
                    jtDefLbl = nextLbl;
                    curPc = nextLblPc + 1u;
                    while (curPc < n && (*m).instrs[curPc].op == VEX_OP_NOP_VAL) {
                        curPc = curPc + 1u;
                    }
                }
            }

            if (jtN >= 4u && jtDefLbl != 0xFFFFFFFFu) {
                i64 minV = jtVals[0];
                i64 maxV = jtVals[0];
                bool dup = false;
                for (u32 ki = 1u; ki < jtN; ki++) {
                    if (jtVals[ki] < minV) {
                        minV = jtVals[ki];
                    }
                    if (jtVals[ki] > maxV) {
                        maxV = jtVals[ki];
                    }
                    for (u32 kj = 0u; kj < ki; kj++) {
                        if (jtVals[kj] == jtVals[ki]) {
                            dup = true;
                        }
                    }
                }
                if (!dup && maxV >= minV && (u64) (maxV - minV) < 256u) {
                    u32 span = (u32) (maxV - minV) + 1u;
                    if (jtN * 2u >= span) {
                        u32 entryBase = 0u;
                        u32 ra = vex_m_load_vreg(b, &st, jtVar, 9u);
                        if (minV == 0) {
                            if (ra != 9u) {
                                vex_a64_mov_reg(b, 9u, ra);
                            }
                        } else if (minV > 0 && minV <= 4095) {
                            vex_a64_sub_imm(b, 9u, ra, (u32) minV);
                        } else {
                            vex_a64_mov_imm64(b, 10u, (u64) minV);
                            vex_a64_sub_reg(b, 9u, ra, 10u);
                        }
                        vex_a64_cmp_imm(b, 9u, span);
                        u32 oobBr = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_HS, 0);
                        vex_m_add_patch(&st, oobBr, jtDefLbl, 1u, (u8) VEX_A64_HS, 0u);
                        u32 futureBase = (*mc).jtEntryCount;
                        vex_m_emit_adrp_jtab(mc, b, 16u, futureBase * 4u);
                        vex_a64_ldrsw_reg_lsl2(b, 17u, 16u, 9u);
                        u32 adrIdx = vex_a64_pos(b);
                        vex_a64_adr(b, 16u, 0);
                        vex_a64_add_reg(b, 16u, 16u, 17u);
                        vex_a64_br(b, 16u);
                        if (vex_m_add_jt(mc, adrIdx, span, &entryBase)) {
                            if (jtPendCount + span > jtPendCap) {
                                u32 nc = jtPendCap ? jtPendCap * 2u : 64u;
                                while (nc < jtPendCount + span) {
                                    nc = nc * 2u;
                                }
                                VexMachoJtPending *np = (VexMachoJtPending *) realloc(jtPend, (bytes) nc * sizeof(VexMachoJtPending));
                                if (np) {
                                    jtPend = np;
                                    jtPendCap = nc;
                                }
                            }
                            if (jtPend && jtPendCount + span <= jtPendCap) {
                                for (u32 si = 0u; si < span; si++) {
                                    jtPend[jtPendCount + si].jtEntryIdx = entryBase + si;
                                    jtPend[jtPendCount + si].targetId = jtDefLbl;
                                    jtPend[jtPendCount + si].byPc = false;
                                }
                                for (u32 ki = 0u; ki < jtN; ki++) {
                                    u32 slot = (u32) (jtVals[ki] - minV);
                                    jtPend[jtPendCount + slot].targetId = jtTgt[ki];
                                    jtPend[jtPendCount + slot].byPc = !jtIsSwitch;
                                }
                                jtPendCount = jtPendCount + span;
                            }
                            if (jtIsSwitch) {
                                pc = jtEndPc;
                                continue;
                            } else {
                                for (u32 ki = 1u; ki < jtN; ki++) {
                                    skipPc[jtArmPc[ki]] = 1u;
                                    skipPc[jtArmPc[ki] + 1u] = 1u;
                                    skipPc[jtArmPc[ki] + 2u] = 1u;
                                }
                                pc = pc + 2u;
                                continue;
                            }
                        }
                    }
                }
            }
        }

        if (vex_m_is_cmp(op) && pc + 1u < n &&
            (*m).instrs[pc + 1u].op == VEX_OP_BR_IF_FALSE_VAL &&
            (*m).instrs[pc + 1u].a == dst &&
            a < rc && bOp < rc &&
            st.kinds[a] != 2u && st.kinds[bOp] != 2u &&
            st.kinds[a] != 3u && st.kinds[bOp] != 3u) {
            u32 tmpSv = st.vregToSvLo[dst];
            bool tmpDies = (tmpSv != 0xFFFFFFFFu && st.svs[tmpSv].endPc == pc + 1u);
            u32 targetLbl = (*m).instrs[pc + 1u].dst;
            bool isU = (st.kinds[a] == 1u || st.kinds[bOp] == 1u);
            VexArm64Cond cc = vex_m_cmp_cond(op, isU, false);

            if (tmpDies && targetLbl < (*m).labelCount && st.labelRefs[targetLbl] == 1u) {
                if (pc + 3u < n &&
                    (*m).instrs[pc + 2u].op == VEX_OP_MOV_VAL &&
                    (*m).instrs[pc + 3u].op == VEX_OP_LABEL_VAL &&
                    (*m).instrs[pc + 3u].dst == targetLbl) {
                    u16 tgt = (*m).instrs[pc + 2u].dst;
                    u16 rhs = (*m).instrs[pc + 2u].a;
                    if (tgt < rc && st.kinds[tgt] <= 2u) {
                        u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                        if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                            vex_a64_cmp_imm(b, ra, (u32) st.constVal[bOp]);
                        } else {
                            u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                            vex_a64_cmp_reg(b, ra, rb);
                        }
                        u32 rt = vex_m_load_vreg(b, &st, tgt, 9u);
                        u32 rr = vex_m_load_vreg(b, &st, rhs, 10u);
                        u32 outR = vex_m_dst_sv(&st, st.vregToSvLo[tgt], 9u);
                        vex_a64_csel(b, outR, rr, rt, cc);
                        vex_m_store_sv(b, &st, st.vregToSvLo[tgt], outR);
                        st.labelOffs[targetLbl] = vex_a64_pos(b);
                        pc = pc + 3u;
                        continue;
                    }
                }
                if (pc + 4u < n &&
                    (*m).instrs[pc + 2u].op == VEX_OP_CONST_I64_VAL &&
                    (*m).instrs[pc + 3u].op == VEX_OP_MOV_VAL &&
                    (*m).instrs[pc + 3u].a == (*m).instrs[pc + 2u].dst &&
                    (*m).instrs[pc + 4u].op == VEX_OP_LABEL_VAL &&
                    (*m).instrs[pc + 4u].dst == targetLbl) {
                    u16 tgt = (*m).instrs[pc + 3u].dst;
                    u64 cval = (*m).instrs[pc + 2u].imm;
                    if (tgt < rc && st.kinds[tgt] <= 2u) {
                        u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                        if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                            vex_a64_cmp_imm(b, ra, (u32) st.constVal[bOp]);
                        } else {
                            u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                            vex_a64_cmp_reg(b, ra, rb);
                        }
                        u32 rt = vex_m_load_vreg(b, &st, tgt, 9u);
                        u32 outR = vex_m_dst_sv(&st, st.vregToSvLo[tgt], 9u);
                        if (cval == 0u) {
                            vex_a64_csel(b, outR, 31u, rt, cc);
                        } else {
                            vex_a64_mov_imm64(b, 10u, cval);
                            vex_a64_csel(b, outR, 10u, rt, cc);
                        }
                        vex_m_store_sv(b, &st, st.vregToSvLo[tgt], outR);
                        st.labelOffs[targetLbl] = vex_a64_pos(b);
                        pc = pc + 4u;
                        continue;
                    }
                }
            }

            if (tmpDies && targetLbl < (*m).labelCount) {
                u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                    vex_a64_cmp_imm(b, ra, (u32) st.constVal[bOp]);
                } else {
                    u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                    vex_a64_cmp_reg(b, ra, rb);
                }
                VexArm64Cond inv = (VexArm64Cond) ((u32) cc ^ 1u);
                u32 brIdx = vex_a64_pos(b);
                vex_a64_b_cond(b, inv, 0);
                vex_m_add_patch(&st, brIdx, targetLbl, 1u, (u8) inv, 0u);
                pc = pc + 1u;
                continue;
            }
        }

        if (vex_m_is_cmp(op) && pc + 1u < n &&
            (*m).instrs[pc + 1u].op == VEX_OP_BR_IF_FALSE_VAL &&
            (*m).instrs[pc + 1u].a == dst &&
            a < rc && bOp < rc &&
            (st.kinds[a] == 3u || st.kinds[bOp] == 3u)) {
            u32 tmpSv = st.vregToSvLo[dst];
            bool tmpDies = (tmpSv != 0xFFFFFFFFu && st.svs[tmpSv].endPc == pc + 1u);
            u32 targetLbl = (*m).instrs[pc + 1u].dst;
            VexArm64Cond cc = vex_m_cmp_cond(op, false, true);
            if (tmpDies && targetLbl < (*m).labelCount && st.labelRefs[targetLbl] == 1u) {
                u32 kpc = pc + 2u;
                bool hasConst = false;
                u16 constReg = 0xFFFFu;
                u64 constBits = 0u;
                if (kpc < n && (*m).instrs[kpc].op == VEX_OP_CONST_F64_VAL) {
                    u16 cd = (*m).instrs[kpc].dst;
                    u32 csv = (cd < rc) ? st.vregToSvLo[cd] : 0xFFFFFFFFu;
                    if (csv < st.svCount && st.svs[csv].endPc <= pc + 5u) {
                        hasConst = true;
                        constReg = cd;
                        constBits = (*m).instrs[kpc].imm;
                        kpc = kpc + 1u;
                    }
                }
                if (kpc < n) {
                    const VexVmInstr *bi = &(*m).instrs[kpc];
                    u8 bop = (*bi).op;
                    if (bop == VEX_OP_MOV_VAL && kpc + 1u < n &&
                        (*m).instrs[kpc + 1u].op == VEX_OP_LABEL_VAL &&
                        (*m).instrs[kpc + 1u].dst == targetLbl &&
                        (*bi).dst < rc && (*bi).a < rc && st.kinds[(*bi).dst] == 3u) {
                        u32 fa = vex_m_load_fp(b, &st, a, 0u);
                        u32 fb = vex_m_load_fp(b, &st, bOp, 1u);
                        vex_a64_fcmp_d(b, fa, fb);
                        u32 fRhs = (hasConst && (*bi).a == constReg)
                                       ? (vex_a64_mov_f64_imm(b, 2u, constBits, 16u), 2u)
                                       : vex_m_load_fp(b, &st, (*bi).a, 2u);
                        u32 fTgt = vex_m_load_fp(b, &st, (*bi).dst, 0u);
                        u32 fd = vex_m_dst_fp(&st, (*bi).dst, 0u);
                        vex_a64_fcsel_d(b, fd, fRhs, fTgt, cc);
                        vex_m_store_fp(b, &st, (*bi).dst, fd);
                        st.labelOffs[targetLbl] = vex_a64_pos(b);
                        pc = kpc + 1u;
                        continue;
                    }
                    if ((bop == VEX_OP_ADD_VAL || bop == VEX_OP_SUB_VAL || bop == VEX_OP_MUL_VAL) &&
                        (*bi).dst < rc && (*bi).a < rc && (*bi).b < rc &&
                        st.kinds[(*bi).dst] == 3u &&
                        vex_m_vec_lanes(unit, m, (*bi).dst) == 0u) {
                        u32 nextPc = kpc + 1u;
                        u16 finalTgt = (*bi).dst;
                        bool matchedBody = false;
                        if (nextPc < n && (*m).instrs[nextPc].op == VEX_OP_LABEL_VAL &&
                            (*m).instrs[nextPc].dst == targetLbl) {
                            matchedBody = true;
                        } else if (nextPc + 1u < n &&
                                   (*m).instrs[nextPc].op == VEX_OP_MOV_VAL &&
                                   (*m).instrs[nextPc].a == (*bi).dst &&
                                   (*m).instrs[nextPc].dst < rc &&
                                   st.kinds[(*m).instrs[nextPc].dst] == 3u &&
                                   (*m).instrs[nextPc + 1u].op == VEX_OP_LABEL_VAL &&
                                   (*m).instrs[nextPc + 1u].dst == targetLbl) {
                            u32 bsv = st.vregToSvLo[(*bi).dst];
                            if (bsv < st.svCount && st.svs[bsv].endPc == nextPc) {
                                finalTgt = (*m).instrs[nextPc].dst;
                                nextPc = nextPc + 1u;
                                matchedBody = true;
                            }
                        }
                        if (matchedBody) {
                            u32 oa = (hasConst && (*bi).a == constReg)
                                         ? (vex_a64_mov_f64_imm(b, 3u, constBits, 16u), 3u)
                                         : vex_m_load_fp(b, &st, (*bi).a, 0u);
                            u32 ob = (hasConst && (*bi).b == constReg)
                                         ? (vex_a64_mov_f64_imm(b, 3u, constBits, 16u), 3u)
                                         : vex_m_load_fp(b, &st, (*bi).b, 1u);
                            if (bop == VEX_OP_ADD_VAL) {
                                vex_a64_fadd_d(b, 2u, oa, ob);
                            } else if (bop == VEX_OP_SUB_VAL) {
                                vex_a64_fsub_d(b, 2u, oa, ob);
                            } else {
                                vex_a64_fmul_d(b, 2u, oa, ob);
                            }
                            u32 fa = vex_m_load_fp(b, &st, a, 0u);
                            u32 fb = vex_m_load_fp(b, &st, bOp, 1u);
                            vex_a64_fcmp_d(b, fa, fb);
                            u32 fTgt = vex_m_load_fp(b, &st, finalTgt, 0u);
                            u32 fd = vex_m_dst_fp(&st, finalTgt, 0u);
                            vex_a64_fcsel_d(b, fd, 2u, fTgt, cc);
                            vex_m_store_fp(b, &st, finalTgt, fd);
                            st.labelOffs[targetLbl] = vex_a64_pos(b);
                            pc = nextPc;
                            continue;
                        }
                    }
                }
            }
            if (tmpDies && targetLbl < (*m).labelCount) {
                u32 fa = vex_m_load_fp(b, &st, a, 0u);
                u32 fb = vex_m_load_fp(b, &st, bOp, 1u);
                vex_a64_fcmp_d(b, fa, fb);
                VexArm64Cond inv = (VexArm64Cond) ((u32) cc ^ 1u);
                u32 brIdx = vex_a64_pos(b);
                vex_a64_b_cond(b, inv, 0);
                vex_m_add_patch(&st, brIdx, targetLbl, 1u, (u8) inv, 0u);
                pc = pc + 1u;
                continue;
            }
        }

        if (op == VEX_OP_MUL_VAL && pc + 1u < n &&
            dst < rc && a < rc && bOp < rc &&
            vex_m_vec_lanes(unit, m, dst) == 0u &&
            vex_m_vec_lanes(unit, m, a) == 0u &&
            !vex_m_reg_is_fix64(unit, m, dst) &&
            !vex_m_reg_is_fix64(unit, m, a)) {
            const VexVmInstr *ni = &(*m).instrs[pc + 1u];
            u8 nop = (*ni).op;
            if ((nop == VEX_OP_ADD_VAL || nop == VEX_OP_SUB_VAL) &&
                (*ni).dst < rc && (*ni).a < rc && (*ni).b < rc &&
                vex_m_vec_lanes(unit, m, (*ni).dst) == 0u) {
                bool lhsIsProd = ((*ni).a == dst);
                bool rhsIsProd = ((*ni).b == dst);
                u32 mulSv = st.vregToSvLo[dst];
                bool prodDies = (mulSv < st.svCount && st.svs[mulSv].endPc == pc + 1u);
                if ((lhsIsProd != rhsIsProd) && prodDies) {
                    u16 other = lhsIsProd ? (*ni).b : (*ni).a;
                    bool isFpFma = (st.kinds[dst] == 3u || st.kinds[a] == 3u || st.kinds[bOp] == 3u) &&
                                   st.kinds[(*ni).dst] == 3u && st.kinds[other] == 3u;
                    bool isIntFma = (st.kinds[dst] <= 1u && st.kinds[a] <= 1u && st.kinds[bOp] <= 1u &&
                                     st.kinds[(*ni).dst] <= 1u && st.kinds[other] <= 1u &&
                                     (nop == VEX_OP_ADD_VAL || rhsIsProd));
                    if (isFpFma) {
                        u32 fa = vex_m_load_fp(b, &st, a, 0u);
                        u32 fb = vex_m_load_fp(b, &st, bOp, 1u);
                        u32 fc = vex_m_load_fp(b, &st, other, 2u);
                        u32 fd = vex_m_dst_fp(&st, (*ni).dst, 0u);
                        if (nop == VEX_OP_ADD_VAL) {
                            vex_a64_fmadd_d(b, fd, fa, fb, fc);
                        } else if (rhsIsProd) {
                            vex_a64_fmsub_d(b, fd, fa, fb, fc);
                        } else {
                            vex_a64_fnmsub_d(b, fd, fa, fb, fc);
                        }
                        vex_m_store_fp(b, &st, (*ni).dst, fd);
                        pc = pc + 1u;
                        continue;
                    }
                    if (isIntFma) {
                        u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                        u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                        u32 rcR = vex_m_load_vreg(b, &st, other, 16u);
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[(*ni).dst], 9u);
                        if (nop == VEX_OP_ADD_VAL) {
                            vex_a64_madd(b, dr, ra, rb, rcR);
                        } else {
                            vex_a64_msub(b, dr, ra, rb, rcR);
                        }
                        vex_m_store_sv(b, &st, st.vregToSvLo[(*ni).dst], dr);
                        pc = pc + 1u;
                        continue;
                    }
                }
            }
        }

        switch (op) {
            case VEX_OP_CONST_I64_VAL:
                if (dst < rc && !st.isDeadConst[dst]) {
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_mov_imm64(b, dr, imm);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    if (vex_m_is_pair_kind(st.kinds[dst]) && st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                        u32 dh = vex_m_dst_sv(&st, st.vregToSvHi[dst], 10u);
                        vex_a64_movz(b, dh, 0u, 0u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], dh);
                    }
                }
                break;

            case VEX_OP_CONST_F64_VAL:
                if (dst < rc) {
                    u32 fd = vex_m_dst_fp(&st, dst, 0u);
                    vex_a64_mov_f64_imm(b, fd, imm, 16u);
                    vex_m_store_fp(b, &st, dst, fd);
                }
                break;

            case VEX_OP_BITCAST_VAL:
                if (dst < rc && a < rc) {
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_m_load_vreg_into(b, &st, a, dr);
                    const char * dt = (*m).regTypes ? vex_m_name(unit, (*m).regTypes[dst].typeIdx) : "i64";
                    const char * stTy = (*m).regTypes ? vex_m_name(unit, (*m).regTypes[a].typeIdx) : "i64";
                    bool srcF32 = vex_cstr_eq(stTy, "f32") || vex_cstr_eq(stTy, "float");
                    bool dstF32 = vex_cstr_eq(dt, "f32") || vex_cstr_eq(dt, "float");
                    if (srcF32 && !dstF32) {
                        vex_a64_fmov_d_x(b, 0u, dr);
                        vex_a64_fcvt_s_d(b, 0u, 0u);
                        vex_a64_fmov_w_s(b, dr, 0u);
                    } else if (!srcF32 && dstF32) {
                        vex_a64_fmov_s_w(b, 0u, dr);
                        vex_a64_fcvt_d_s(b, 0u, 0u);
                        vex_a64_fmov_x_d(b, dr, 0u);
                    } else if (vex_cstr_eq(dt, "bit1")) {
                        vex_a64_movz(b, 16u, 1u, 0u);
                        vex_a64_and_reg(b, dr, dr, 16u);
                    } else if (vex_cstr_eq(dt, "bit2")) {
                        vex_a64_movz(b, 16u, 3u, 0u);
                        vex_a64_and_reg(b, dr, dr, 16u);
                    } else if (vex_cstr_eq(dt, "bit4")) {
                        vex_a64_movz(b, 16u, 15u, 0u);
                        vex_a64_and_reg(b, dr, dr, 16u);
                    }
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_CONST_STR_VAL:
                if (dst < rc) {
                    u32 sidx = 0u;
                    if ((u32) a < (*unit).nameCount && (*unit).names[a].text) {
                        sidx = vex_m_intern_bytes(mc, (*unit).names[a].text, (u32) (*unit).names[a].len);
                    } else {
                        sidx = vex_m_intern_str(mc, "");
                    }
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_m_emit_adrp_str(mc, b, dr, sidx);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    if (st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                        u32 drHi = vex_m_dst_sv(&st, st.vregToSvHi[dst], 10u);
                        vex_a64_mov_imm64(b, drHi, (u64) (*mc).strs[sidx].len);
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], drHi);
                    }
                }
                break;

            case VEX_OP_CONST_FN_VAL:
                if (dst < rc) {
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    if (a == 0xFFFFu) {
                        vex_a64_movz(b, dr, (u16) bOp, 0u);
                    } else {
                        u32 tgtGlobal = 0xFFFFFFFFu;
                        if ((u32) bOp < (*unit).methodCount) {
                            const VexVmMethod *targetM = &(*unit).methods[bOp];
                            for (u32 gi = 0u; gi < (*mc).methodCount; gi++) {
                                if ((*mc).mUnits[gi] == unit && (*mc).methods[gi] == targetM) {
                                    tgtGlobal = gi;
                                    break;
                                }
                            }
                        }
                        if (tgtGlobal != 0xFFFFFFFFu) {
                            vex_m_emit_adrp_method(mc, b, dr, tgtGlobal);
                        } else {
                            vex_a64_movz(b, dr, 0u, 0u);
                        }
                    }
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_CONST_BOOL_VAL:
                if (dst < rc && !st.isDeadConst[dst]) {
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_movz(b, dr, (u16) ((a != 0u || imm != 0u) ? 1u : 0u), 0u);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_CONST_NULL_VAL:
                if (dst < rc) {
                    vex_a64_movz(b, 9u, 0u, 0u);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], 9u);
                    if (st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], 9u);
                    }
                }
                break;

            case VEX_OP_MOV_VAL:
                if (dst < rc && a < rc) {
                    if (vex_m_is_pair_kind(st.kinds[dst]) &&
                        st.vregToSvHi[dst] != 0xFFFFFFFFu &&
                        st.vregToSvHi[a] != 0xFFFFFFFFu) {
                        u32 lo = vex_m_load_sv(b, &st, st.vregToSvLo[a], 9u);
                        if (lo != 9u) {
                            vex_a64_mov_reg(b, 9u, lo);
                        }
                        u32 hi = vex_m_load_sv(b, &st, st.vregToSvHi[a], 10u);
                        if (hi != 10u) {
                            vex_a64_mov_reg(b, 10u, hi);
                        }
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 9u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], 10u);
                    } else if (st.kinds[dst] == 3u && st.kinds[a] == 3u) {
                        u32 fa = vex_m_load_fp(b, &st, a, 0u);
                        vex_m_store_fp(b, &st, dst, fa);
                    } else {
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                        vex_m_load_vreg_into(b, &st, a, dr);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_ADD_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    u32 vLanes = vex_m_vec_lanes(unit, m, dst);
                    if (vLanes == 0u) {
                        vLanes = vex_m_vec_lanes(unit, m, a);
                    }
                    if (vLanes >= 2u && st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                        vex_m_emit_vec_binop(mc, b, &st, unit, m, op, dst, a, bOp, vLanes);
                        break;
                    }
                    if (st.kinds[dst] == 3u || st.kinds[a] == 3u || st.kinds[bOp] == 3u) {
                        u32 fa = vex_m_load_fp(b, &st, a, 0u);
                        u32 fb = vex_m_load_fp(b, &st, bOp, 1u);
                        u32 fd = vex_m_dst_fp(&st, dst, 0u);
                        vex_a64_fadd_d(b, fd, fa, fb);
                        vex_m_store_fp(b, &st, dst, fd);
                        break;
                    }
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                        vex_a64_add_imm(b, dr, ra, (u32) st.constVal[bOp]);
                    } else {
                        u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                        vex_a64_add_reg(b, dr, ra, rb);
                    }
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_SUB_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    u32 vLanes = vex_m_vec_lanes(unit, m, dst);
                    if (vLanes == 0u) {
                        vLanes = vex_m_vec_lanes(unit, m, a);
                    }
                    if (vLanes >= 2u && st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                        vex_m_emit_vec_binop(mc, b, &st, unit, m, op, dst, a, bOp, vLanes);
                        break;
                    }
                    if (st.kinds[dst] == 3u || st.kinds[a] == 3u || st.kinds[bOp] == 3u) {
                        u32 fa = vex_m_load_fp(b, &st, a, 0u);
                        u32 fb = vex_m_load_fp(b, &st, bOp, 1u);
                        u32 fd = vex_m_dst_fp(&st, dst, 0u);
                        vex_a64_fsub_d(b, fd, fa, fb);
                        vex_m_store_fp(b, &st, dst, fd);
                        break;
                    }
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                        vex_a64_sub_imm(b, dr, ra, (u32) st.constVal[bOp]);
                    } else {
                        u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                        vex_a64_sub_reg(b, dr, ra, rb);
                    }
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_MUL_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    u32 vLanes = vex_m_vec_lanes(unit, m, dst);
                    if (vLanes == 0u) {
                        vLanes = vex_m_vec_lanes(unit, m, a);
                    }
                    if (vLanes >= 2u && st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                        vex_m_emit_vec_binop(mc, b, &st, unit, m, op, dst, a, bOp, vLanes);
                        break;
                    }
                    if (vex_m_reg_is_fix64(unit, m, dst) || vex_m_reg_is_fix64(unit, m, a)) {
                        u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                        u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_mul(b, 16u, ra, rb);
                        vex_a64_smulh(b, 17u, ra, rb);
                        vex_a64_extr(b, dr, 17u, 16u, 32u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    } else if (st.kinds[dst] == 3u || st.kinds[a] == 3u || st.kinds[bOp] == 3u) {
                        u32 fa = vex_m_load_fp(b, &st, a, 0u);
                        u32 fb = vex_m_load_fp(b, &st, bOp, 1u);
                        u32 fd = vex_m_dst_fp(&st, dst, 0u);
                        vex_a64_fmul_d(b, fd, fa, fb);
                        vex_m_store_fp(b, &st, dst, fd);
                    } else {
                        u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                        bool mulFolded = false;
                        if (st.isConst[bOp]) {
                            u64 cv = st.constVal[bOp];
                            if (cv == 0ULL) {
                                vex_a64_movz(b, dr, 0u, 0u);
                                mulFolded = true;
                            } else if (cv == 1ULL) {
                                if (dr != ra) {
                                    vex_a64_mov_reg(b, dr, ra);
                                }
                                mulFolded = true;
                            } else if ((cv & (cv - 1ULL)) == 0ULL) {
                                u32 sh = 0u;
                                while ((1ULL << sh) < cv) { sh++; }
                                vex_a64_lsl_imm(b, dr, ra, sh);
                                mulFolded = true;
                            } else if (cv > 2ULL && ((cv - 1ULL) & (cv - 2ULL)) == 0ULL) {
                                u32 sh = 0u;
                                while ((1ULL << sh) < (cv - 1ULL)) { sh++; }
                                vex_a64_add_lsl(b, dr, ra, ra, sh);
                                mulFolded = true;
                            } else if (cv > 2ULL && ((cv + 1ULL) & cv) == 0ULL) {
                                u32 sh = 0u;
                                while ((1ULL << sh) < (cv + 1ULL)) { sh++; }
                                vex_a64_lsl_imm(b, 16u, ra, sh);
                                vex_a64_sub_reg(b, dr, 16u, ra);
                                mulFolded = true;
                            }
                        }
                        if (!mulFolded) {
                            u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                            vex_a64_mul(b, dr, ra, rb);
                        }
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_DIV_VAL:
            case VEX_OP_MOD_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    if (op == VEX_OP_DIV_VAL) {
                        u32 vLanes = vex_m_vec_lanes(unit, m, dst);
                        if (vLanes == 0u) {
                            vLanes = vex_m_vec_lanes(unit, m, a);
                        }
                        if (vLanes >= 2u && st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                            vex_m_emit_vec_binop(mc, b, &st, unit, m, op, dst, a, bOp, vLanes);
                            break;
                        }
                    }
                    if (op == VEX_OP_DIV_VAL &&
                        (st.kinds[dst] == 3u || st.kinds[a] == 3u || st.kinds[bOp] == 3u)) {
                        u32 fa = vex_m_load_fp(b, &st, a, 0u);
                        u32 fb = vex_m_load_fp(b, &st, bOp, 1u);
                        if ((fl & VEX_CIFLAG_PROVED_DIV) == 0u) {
                            vex_a64_movi_d_zero(b, 2u);
                            vex_a64_fcmp_d(b, fb, 2u);
                            vex_m_emit_trap_if_cond(b, &st, VEX_A64_EQ);
                        }
                        u32 fd = vex_m_dst_fp(&st, dst, 0u);
                        vex_a64_fdiv_d(b, fd, fa, fb);
                        vex_m_store_fp(b, &st, dst, fd);
                        break;
                    }
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    if (op == VEX_OP_DIV_VAL &&
                        (vex_m_reg_is_fix64(unit, m, dst) || vex_m_reg_is_fix64(unit, m, a))) {
                        u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                        vex_a64_mov_reg(b, 0u, ra);
                        vex_a64_mov_reg(b, 1u, rb);
                        vex_m_emit_bl_stub(mc, b, 12u);
                        vex_a64_mov_reg(b, dr, 0u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                        break;
                    }
                    if (st.kinds[dst] == 1u && st.isConst[bOp] && st.constVal[bOp] >= 1ULL) {
                        u64 dv = st.constVal[bOp];
                        if (dv == 1ULL) {
                            if (op == VEX_OP_DIV_VAL) {
                                if (dr != ra) {
                                    vex_a64_mov_reg(b, dr, ra);
                                }
                            } else {
                                vex_a64_movz(b, dr, 0u, 0u);
                            }
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                            break;
                        }
                        if ((dv & (dv - 1ULL)) == 0ULL) {
                            u32 sh = 0u;
                            while ((1ULL << sh) < dv) { sh++; }
                            if (op == VEX_OP_DIV_VAL) {
                                vex_a64_lsr_imm(b, dr, ra, sh);
                            } else {
                                vex_a64_ubfx_low(b, dr, ra, sh);
                            }
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                            break;
                        }
                        const char *srcTyN = (*m).regTypes ? vex_m_name(unit, (*m).regTypes[a].typeIdx) : "";
                        bool srcFits32 = (vex_cstr_eq(srcTyN, "u32") || vex_cstr_eq(srcTyN, "u16") ||
                                          vex_cstr_eq(srcTyN, "u8") || vex_cstr_eq(srcTyN, "utf8")) &&
                                         dv <= 0xFFFFFFFFULL;
                        if (srcFits32) {
                            u64 magic = (0xFFFFFFFFFFFFFFFFULL / dv) + 1ULL;
                            u32 qReg = (op == VEX_OP_DIV_VAL) ? dr : 16u;
                            vex_a64_mov_imm64(b, 17u, magic);
                            vex_a64_umulh(b, qReg, ra, 17u);
                            if (op == VEX_OP_MOD_VAL) {
                                vex_a64_mov_imm64(b, 17u, dv);
                                vex_a64_msub(b, dr, qReg, 17u, ra);
                            }
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                            break;
                        }
                        u64 magic = 0ULL;
                        u32 shift = 0u;
                        bool addFlag = false;
                        vex_m_magic_u64(dv, &magic, &shift, &addFlag);
                        u32 qReg = (op == VEX_OP_DIV_VAL && !addFlag && shift == 0u) ? dr : 16u;
                        vex_a64_mov_imm64(b, 17u, magic);
                        vex_a64_umulh(b, qReg, ra, 17u);
                        if (addFlag) {
                            vex_a64_sub_reg(b, 17u, ra, qReg);
                            vex_a64_lsr_imm(b, 17u, 17u, 1u);
                            vex_a64_add_reg(b, qReg, qReg, 17u);
                            if (shift > 1u) {
                                vex_a64_lsr_imm(b, qReg, qReg, shift - 1u);
                            }
                        } else if (shift > 0u) {
                            vex_a64_lsr_imm(b, qReg, qReg, shift);
                        }
                        if (op == VEX_OP_DIV_VAL) {
                            if (dr != qReg) {
                                vex_a64_mov_reg(b, dr, qReg);
                            }
                        } else {
                            vex_a64_mov_imm64(b, 17u, dv);
                            vex_a64_msub(b, dr, qReg, 17u, ra);
                        }
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                        break;
                    }
                    u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                    if ((fl & VEX_CIFLAG_PROVED_DIV) == 0u) {
                        vex_m_emit_trap_if_zero(b, &st, rb);
                        if (st.kinds[dst] != 1u) {
                            vex_a64_mov_imm64(b, 16u, 0xFFFFFFFFFFFFFFFFULL);
                            vex_a64_cmp_reg(b, rb, 16u);
                            u32 notNeg1 = vex_a64_pos(b);
                            vex_a64_b_cond(b, VEX_A64_NE, 0);
                            vex_a64_mov_imm64(b, 16u, 0x8000000000000000ULL);
                            vex_a64_cmp_reg(b, ra, 16u);
                            vex_m_emit_trap_if_cond(b, &st, VEX_A64_EQ);
                            vex_a64_patch_bcond(b, notNeg1, vex_a64_pos(b));
                        }
                    }
                    if (op == VEX_OP_DIV_VAL) {
                        if (st.kinds[dst] == 1u) {
                            vex_a64_udiv(b, dr, ra, rb);
                        } else {
                            vex_a64_sdiv(b, dr, ra, rb);
                        }
                    } else {
                        if (st.kinds[dst] == 1u) {
                            vex_a64_udiv(b, 16u, ra, rb);
                        } else {
                            vex_a64_sdiv(b, 16u, ra, rb);
                        }
                        vex_a64_msub(b, dr, 16u, rb, ra);
                    }
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_BAND_VAL:
            case VEX_OP_BOR_VAL:
            case VEX_OP_BXOR_VAL:
            case VEX_OP_SHL_VAL:
            case VEX_OP_SHR_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    if (op == VEX_OP_SHL_VAL && st.isConst[bOp] && st.constVal[bOp] < 64u) {
                        vex_a64_lsl_imm(b, dr, ra, (u32) st.constVal[bOp]);
                    } else if (op == VEX_OP_SHR_VAL && st.kinds[dst] == 1u &&
                               st.isConst[bOp] && st.constVal[bOp] < 64u) {
                        vex_a64_lsr_imm(b, dr, ra, (u32) st.constVal[bOp]);
                    } else if (op == VEX_OP_BAND_VAL && st.isConst[bOp] &&
                               st.constVal[bOp] >= 1ULL &&
                               st.constVal[bOp] < 0xFFFFFFFFFFFFFFFFULL &&
                               ((st.constVal[bOp] + 1ULL) & st.constVal[bOp]) == 0ULL) {
                        u32 width = 0u;
                        u64 m1 = st.constVal[bOp];
                        while (m1 > 0ULL) { width++; m1 >>= 1u; }
                        vex_a64_ubfx_low(b, dr, ra, width);
                    } else {
                        u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                        if (op == VEX_OP_BAND_VAL) {
                            vex_a64_and_reg(b, dr, ra, rb);
                        } else if (op == VEX_OP_BOR_VAL) {
                            vex_a64_orr_reg(b, dr, ra, rb);
                        } else if (op == VEX_OP_BXOR_VAL) {
                            vex_a64_eor_reg(b, dr, ra, rb);
                        } else if (op == VEX_OP_SHL_VAL) {
                            vex_a64_lslv(b, dr, ra, rb);
                        } else if (st.kinds[dst] == 1u) {
                            vex_a64_lsrv(b, dr, ra, rb);
                        } else {
                            vex_a64_asrv(b, dr, ra, rb);
                        }
                    }
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_NEG_VAL:
                if (dst < rc && a < rc) {
                    if (st.kinds[dst] == 3u || st.kinds[a] == 3u) {
                        u32 fa = vex_m_load_fp(b, &st, a, 0u);
                        u32 fd = vex_m_dst_fp(&st, dst, 0u);
                        vex_a64_fneg_d(b, fd, fa);
                        vex_m_store_fp(b, &st, dst, fd);
                    } else {
                        u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_neg(b, dr, ra);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_NOT_VAL:
                if (dst < rc && a < rc) {
                    u32 ra = vex_m_load_truthy(b, &st, a, 9u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_cmp_imm(b, ra, 0u);
                    vex_a64_cset(b, dr, VEX_A64_EQ);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_BNOT_VAL:
                if (dst < rc && a < rc) {
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_mvn_reg(b, dr, ra);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_CMP_EQ_VAL:
            case VEX_OP_CMP_NEQ_VAL:
            case VEX_OP_CMP_LT_VAL:
            case VEX_OP_CMP_LTE_VAL:
            case VEX_OP_CMP_GT_VAL:
            case VEX_OP_CMP_GTE_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    if ((op == VEX_OP_CMP_EQ_VAL || op == VEX_OP_CMP_NEQ_VAL) && st.kinds[a] == 2u) {
                        u32 aLo = vex_m_load_sv(b, &st, st.vregToSvLo[a], 9u);
                        if (aLo != 9u) {
                            vex_a64_mov_reg(b, 9u, aLo);
                        }
                        u32 aHi = vex_m_load_sv(b, &st, st.vregToSvHi[a], 10u);
                        if (aHi != 10u) {
                            vex_a64_mov_reg(b, 10u, aHi);
                        }
                        u32 bLo = vex_m_load_sv(b, &st, st.vregToSvLo[bOp], 16u);
                        if (bLo != 16u) {
                            vex_a64_mov_reg(b, 16u, bLo);
                        }
                        u32 bHi = vex_m_load_sv(b, &st, st.vregToSvHi[bOp], 17u);
                        if (bHi != 17u) {
                            vex_a64_mov_reg(b, 17u, bHi);
                        }
                        vex_a64_mov_reg(b, 0u, 9u);
                        vex_a64_mov_reg(b, 1u, 10u);
                        vex_a64_mov_reg(b, 2u, 16u);
                        vex_a64_mov_reg(b, 3u, 17u);
                        vex_m_emit_bl_stub(mc, b, 1u);
                        if (op == VEX_OP_CMP_NEQ_VAL) {
                            vex_a64_cmp_imm(b, 0u, 0u);
                            vex_a64_cset(b, 0u, VEX_A64_EQ);
                        }
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    } else if (st.kinds[a] == 3u || st.kinds[bOp] == 3u) {
                        u32 fa = vex_m_load_fp(b, &st, a, 0u);
                        u32 fb = vex_m_load_fp(b, &st, bOp, 1u);
                        vex_a64_fcmp_d(b, fa, fb);
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_cset(b, dr, vex_m_cmp_cond(op, false, true));
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    } else {
                        bool isU = (st.kinds[a] == 1u || st.kinds[bOp] == 1u);
                        u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                        if (st.isConst[bOp] && st.constVal[bOp] <= 4095u) {
                            vex_a64_cmp_imm(b, ra, (u32) st.constVal[bOp]);
                        } else {
                            u32 rb = vex_m_load_vreg(b, &st, bOp, 10u);
                            vex_a64_cmp_reg(b, ra, rb);
                        }
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_cset(b, dr, vex_m_cmp_cond(op, isU, false));
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_AND_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    u32 ra = vex_m_load_truthy(b, &st, a, 9u);
                    u32 rb = vex_m_load_truthy(b, &st, bOp, 10u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_cmp_imm(b, ra, 0u);
                    vex_a64_cset(b, 9u, VEX_A64_NE);
                    vex_a64_cmp_imm(b, rb, 0u);
                    vex_a64_cset(b, 10u, VEX_A64_NE);
                    vex_a64_and_reg(b, dr, 9u, 10u);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_OR_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    u32 ra = vex_m_load_truthy(b, &st, a, 9u);
                    u32 rb = vex_m_load_truthy(b, &st, bOp, 10u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    vex_a64_orr_reg(b, 9u, ra, rb);
                    vex_a64_cmp_imm(b, 9u, 0u);
                    vex_a64_cset(b, dr, VEX_A64_NE);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                }
                break;

            case VEX_OP_CAST_VAL:
                if (dst < rc && a < rc && !st.isDeadConst[dst]) {
                    const char * dt = (*m).regTypes ? vex_m_name(unit, (*m).regTypes[dst].typeIdx) : "i64";
                    const char * srcT = (*m).regTypes ? vex_m_name(unit, (*m).regTypes[a].typeIdx) : "i64";
                    bool dstQ = vex_cstr_eq(dt, "fix64");
                    bool srcQ = vex_cstr_eq(srcT, "fix64");
                    bool dstFp = (st.kinds[dst] == 3u);
                    bool srcFp = (st.kinds[a] == 3u);
                    if (dstQ && !srcQ && srcFp) {
                        u32 fa = vex_m_load_fp(b, &st, a, 0u);
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_fcvtzs_x_d_fbits(b, dr, fa, 32u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                        break;
                    } else if (srcQ && !dstQ && dstFp) {
                        u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                        u32 fd = vex_m_dst_fp(&st, dst, 0u);
                        vex_a64_scvtf_d_x_fbits(b, fd, ra, 32u);
                        if (vex_cstr_eq(dt, "f32")) {
                            vex_a64_fcvt_s_d(b, fd, fd);
                            vex_a64_fcvt_d_s(b, fd, fd);
                        }
                        vex_m_store_fp(b, &st, dst, fd);
                        break;
                    } else if (dstFp && srcFp) {
                        u32 fa = vex_m_load_fp(b, &st, a, 0u);
                        u32 fd = vex_m_dst_fp(&st, dst, 0u);
                        if (vex_cstr_eq(dt, "f32")) {
                            vex_a64_fcvt_s_d(b, fd, fa);
                            vex_a64_fcvt_d_s(b, fd, fd);
                            vex_m_store_fp(b, &st, dst, fd);
                        } else {
                            vex_m_store_fp(b, &st, dst, fa);
                        }
                        break;
                    } else if (dstFp && !srcFp) {
                        u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                        u32 fd = vex_m_dst_fp(&st, dst, 0u);
                        if (st.kinds[a] == 1u) {
                            vex_a64_ucvtf_d_x(b, fd, ra);
                        } else {
                            vex_a64_scvtf_d_x(b, fd, ra);
                        }
                        if (vex_cstr_eq(dt, "f32")) {
                            vex_a64_fcvt_s_d(b, fd, fd);
                            vex_a64_fcvt_d_s(b, fd, fd);
                        }
                        vex_m_store_fp(b, &st, dst, fd);
                        break;
                    } else if (!dstFp && srcFp) {
                        u32 fa = vex_m_load_fp(b, &st, a, 0u);
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                        if (vex_cstr_eq(dt, "bool")) {
                            vex_a64_movi_d_zero(b, 1u);
                            vex_a64_fcmp_d(b, fa, 1u);
                            vex_a64_cset(b, dr, VEX_A64_NE);
                        } else if (st.kinds[dst] == 1u) {
                            vex_a64_fcvtzu_x_d(b, dr, fa);
                        } else {
                            vex_a64_fcvtzs_x_d(b, dr, fa);
                        }
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                        break;
                    }
                    u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                    u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                    if (dstQ && !srcQ) {
                        vex_a64_lsl_imm64(b, dr, ra, 32u);
                    } else if (srcQ && !dstQ) {
                        if (vex_cstr_eq(dt, "bool")) {
                            vex_a64_cmp_imm(b, ra, 0u);
                            vex_a64_cset(b, dr, VEX_A64_NE);
                        } else {
                            vex_a64_asr_imm(b, dr, ra, 32u);
                        }
                    } else if (vex_cstr_eq(dt, "i8")) {
                        vex_a64_sxtb(b, dr, ra);
                    } else if (vex_cstr_eq(dt, "i16")) {
                        vex_a64_sxth(b, dr, ra);
                    } else if (vex_cstr_eq(dt, "i32")) {
                        vex_a64_sxtw(b, dr, ra);
                    } else if (vex_cstr_eq(dt, "bit1")) {
                        vex_a64_movz(b, 16u, 1u, 0u);
                        vex_a64_and_reg(b, dr, ra, 16u);
                    } else if (vex_cstr_eq(dt, "bit2")) {
                        vex_a64_movz(b, 16u, 3u, 0u);
                        vex_a64_and_reg(b, dr, ra, 16u);
                    } else if (vex_cstr_eq(dt, "bit4")) {
                        vex_a64_movz(b, 16u, 15u, 0u);
                        vex_a64_and_reg(b, dr, ra, 16u);
                    } else if (vex_cstr_eq(dt, "u8") || vex_cstr_eq(dt, "utf8") || vex_cstr_eq(dt, "bit8")) {
                        vex_a64_uxtb(b, dr, ra);
                    } else if (vex_cstr_eq(dt, "u16") || vex_cstr_eq(dt, "bit16")) {
                        vex_a64_uxth(b, dr, ra);
                    } else if (vex_cstr_eq(dt, "u32") || vex_cstr_eq(dt, "bit32") || vex_cstr_eq(dt, "rgba8")) {
                        vex_a64_uxtw(b, dr, ra);
                    } else if (vex_cstr_eq(dt, "bool")) {
                        u32 rt = vex_m_load_truthy(b, &st, a, 9u);
                        vex_a64_cmp_imm(b, rt, 0u);
                        vex_a64_cset(b, dr, VEX_A64_NE);
                    } else {
                        vex_a64_mov_reg(b, dr, ra);
                    }
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    if (vex_m_is_pair_kind(st.kinds[dst]) && vex_m_is_pair_kind(st.kinds[a]) &&
                        st.vregToSvHi[dst] != 0xFFFFFFFFu && st.vregToSvHi[a] != 0xFFFFFFFFu) {
                        u32 rah = vex_m_load_sv(b, &st, st.vregToSvHi[a], 10u);
                        u32 drh = vex_m_dst_sv(&st, st.vregToSvHi[dst], 10u);
                        if (drh != rah) {
                            vex_a64_mov_reg(b, drh, rah);
                        }
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], drh);
                    }
                }
                break;

            case VEX_OP_ALLOC_SLICE_VAL:
                if (dst < rc && bOp < rc) {
                    if (d == 1u) {
                        const char *schema = vex_m_name(unit, (u32) imm);
                        VexSoaColDesc cols[256];
                        u64 colCount = 0u;
                        const char *sp = schema ? schema : "";
                        while (*sp != '\0' && colCount < 256u) {
                            u32 owner = 0u;
                            u32 off = 0u;
                            u32 stride = 0u;
                            u32 child = 0u;
                            while (*sp >= '0' && *sp <= '9') {
                                owner = owner * 10u + (u32) (*sp - '0');
                                sp = sp + 1;
                            }
                            if (*sp == ':') {
                                sp = sp + 1;
                            }
                            while (*sp >= '0' && *sp <= '9') {
                                off = off * 10u + (u32) (*sp - '0');
                                sp = sp + 1;
                            }
                            if (*sp == ':') {
                                sp = sp + 1;
                            }
                            while (*sp >= '0' && *sp <= '9') {
                                stride = stride * 10u + (u32) (*sp - '0');
                                sp = sp + 1;
                            }
                            if (*sp == ':') {
                                sp = sp + 1;
                            }
                            while (*sp >= '0' && *sp <= '9') {
                                child = child * 10u + (u32) (*sp - '0');
                                sp = sp + 1;
                            }
                            if (*sp == ';') {
                                sp = sp + 1;
                            }
                            cols[colCount].ownerColBase = owner;
                            cols[colCount].fieldOffset = off;
                            cols[colCount].stride = stride;
                            cols[colCount].childColBase = child;
                            cols[colCount].byteOffset = 0u;
                            colCount = colCount + 1u;
                        }
                        u32 blobBytes = (u32) (8u + (bytes) colCount * sizeof(VexSoaColDesc));
                        u8 *blob = (u8 *) malloc(blobBytes);
                        if (blob) {
                            memcpy(blob, &colCount, 8u);
                            memcpy(blob + 8u, cols, (bytes) colCount * sizeof(VexSoaColDesc));
                        }
                        u32 blobStrIdx = vex_m_intern_bytes(mc, (const char *) (blob ? blob : (const u8 *) ""), blob ? blobBytes : 0u);
                        vex_m_load_vreg_into(b, &st, bOp, 0u);
                        vex_a64_cmp_imm(b, 0u, 0u);
                        vex_m_emit_trap_if_cond(b, &st, VEX_A64_LT);
                        vex_m_emit_adrp_str(mc, b, 1u, blobStrIdx);
                        vex_m_emit_bl_stub(mc, b, 24u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                        vex_m_load_vreg_into(b, &st, bOp, 9u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], 9u);
                    } else if (st.stackSlice[dst]) {
                        u32 sOff = st.stackSliceOff[dst];
                        if (sOff <= 4095u) {
                            vex_a64_add_imm(b, 16u, 31u, sOff);
                        } else {
                            vex_a64_mov_imm64(b, 16u, (u64) sOff);
                            vex_a64_add_reg(b, 16u, 31u, 16u);
                        }
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 16u);
                        vex_m_load_vreg_into(b, &st, bOp, 9u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], 9u);
                        vex_a64_mov_imm64(b, 17u, (u64) st.stackSliceBytes[dst]);
                        u32 zeroLoopPos = vex_a64_pos(b);
                        vex_a64_stp_off(b, 31u, 31u, 16u, 0);
                        vex_a64_stp_off(b, 31u, 31u, 16u, 16);
                        vex_a64_add_imm(b, 16u, 16u, 32u);
                        vex_a64_sub_imm(b, 17u, 17u, 32u);
                        i32 backOff = (i32) zeroLoopPos - (i32) vex_a64_pos(b);
                        vex_a64_cbnz(b, 17u, backOff);
                    } else {
                        bytes esz = vex_m_elem_size_for_reg(unit, m, dst, c);
                        vex_m_load_vreg_into(b, &st, bOp, 0u);
                        vex_a64_cmp_imm(b, 0u, 0u);
                        vex_m_emit_trap_if_cond(b, &st, VEX_A64_LT);
                        vex_a64_mov_imm64(b, 1u, (u64) esz);
                        vex_a64_mul(b, 0u, 0u, 1u);
                        vex_m_emit_bl_stub(mc, b, 2u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                        vex_m_load_vreg_into(b, &st, bOp, 9u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], 9u);
                    }
                }
                break;

            case VEX_OP_ALLOC_OBJ_VAL:
                if (dst < rc) {
                    u64 tag = 1ULL;
                    if ((*m).regTypes) {
                        const char *tn = vex_m_name(unit, (*m).regTypes[dst].typeIdx);
                        if (tn && tn[0] != '\0') {
                            tag = vex_m_coexist_type_tag(tn);
                        }
                    }
                    if (st.stackObj[dst]) {
                        u32 oOff = st.stackObjOff[dst];
                        if (oOff <= 4095u) {
                            vex_a64_add_imm(b, 16u, 31u, oOff);
                        } else {
                            vex_a64_mov_imm64(b, 16u, (u64) oOff);
                            vex_a64_add_reg(b, 16u, 31u, 16u);
                        }
                        vex_a64_mov_imm64(b, 9u, tag);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 9u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], 16u);
                        u32 zBytes = st.stackObjBytes[dst];
                        if (zBytes <= 64u) {
                            for (u32 z = 0u; z < zBytes; z = z + 16u) {
                                vex_a64_stp_off(b, 31u, 31u, 16u, (i32) z);
                            }
                        } else {
                            vex_a64_mov_imm64(b, 17u, (u64) zBytes);
                            u32 zLoop = vex_a64_pos(b);
                            vex_a64_stp_off(b, 31u, 31u, 16u, 0);
                            vex_a64_stp_off(b, 31u, 31u, 16u, 16);
                            vex_a64_add_imm(b, 16u, 16u, 32u);
                            vex_a64_sub_imm(b, 17u, 17u, 32u);
                            vex_a64_cbnz(b, 17u, (i32) zLoop - (i32) vex_a64_pos(b));
                        }
                    } else {
                        u64 sz = vex_m_find_class_struct_size(mc, unit, m, dst, imm);
                        u32 vLanes = vex_m_vec_lanes(unit, m, dst);
                        if (vLanes >= 2u) {
                            sz = (u64) (vLanes * 8u);
                        }
                        vex_a64_mov_imm64(b, 0u, sz);
                        vex_m_emit_bl_stub(mc, b, 2u);
                        vex_a64_mov_imm64(b, 9u, tag);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 9u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], 0u);
                    }
                }
                break;

            case VEX_OP_GPU_FROM_DISCRETE_VAL:
                if (dst < rc && a < rc) {
                    if (!(*unit).shaders || (u32) bOp >= (*unit).shaderCount || !(*unit).shaders[bOp].mslSrc) {
                        fprintf(stderr, "error: [vex-macho]: missing embedded MSL shader for #discrete index %u\n", (u32) bOp);
                        (*mc).failed = true;
                        return false;
                    }
                    u32 pipeFnIdx = vex_m_find_method(mc, unit, "Metal", "computePipelineCreate", 3u);
                    if (pipeFnIdx >= (*mc).methodCount) {
                        fprintf(stderr, "error: [vex-macho]: Metal.computePipelineCreate(3) not loaded for #discrete shader\n");
                        (*mc).failed = true;
                        return false;
                    }
                    const VexVmShader *sh = &(*unit).shaders[bOp];
                    const char *mslEntry = vex_m_name(unit, (*sh).mslEntryIdx);
                    u32 srcIdx = vex_m_intern_str(mc, (*sh).mslSrc);
                    u32 entIdx = vex_m_intern_str(mc, mslEntry);
                    u32 devReg = vex_m_load_sv(b, &st, st.vregToSvLo[a], 9u);
                    if (devReg != 0u) {
                        vex_a64_mov_reg(b, 0u, devReg);
                    }
                    vex_m_emit_adrp_str(mc, b, 1u, srcIdx);
                    vex_a64_mov_imm64(b, 2u, (u64) (*mc).strs[srcIdx].len);
                    vex_m_emit_adrp_str(mc, b, 3u, entIdx);
                    vex_a64_mov_imm64(b, 4u, (u64) (*mc).strs[entIdx].len);
                    vex_m_emit_bl_method(mc, b, pipeFnIdx);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                }
                break;

            case VEX_OP_CALL_CAP_VAL:
                {
                    u32 capArity = 0u;
                    const char *mName = vex_m_gpu_cap_method_name(a, &capArity);
                    u32 tgt = mName ? vex_m_find_method(mc, unit, "Metal", mName, capArity) : 0xFFFFFFFFu;
                    if (tgt >= (*mc).methodCount) {
                        fprintf(stderr, "error: [vex-macho]: Metal.%s(%u) not loaded for GPU cap 0x%04x\n",
                                mName ? mName : "?", capArity, (u32) a);
                        (*mc).failed = true;
                        return false;
                    }
                    if (a == VEX_CAP_OP_GPU_BUFFER_WRITE || a == VEX_CAP_OP_GPU_BUFFER_READ) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + 0u, 17u);
                        vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 16u, 17u);
                        vex_a64_ldr_x_off(b, 2u, 31u, st.argSlotsOff + 32u, 17u);
                        vex_a64_ldr_x_off(b, 3u, 31u, st.argSlotsOff + 40u, 17u);
                        vex_a64_ldr_x_off(b, 4u, 31u, st.argSlotsOff + 48u, 17u);
                        vex_a64_ldr_x_off(b, 5u, 31u, st.argSlotsOff + 64u, 17u);
                    } else {
                        for (u32 ai = 0u; ai < capArity && ai < 8u; ai++) {
                            vex_a64_ldr_x_off(b, ai, 31u, st.argSlotsOff + ai * 16u, 17u);
                        }
                    }
                    vex_m_emit_bl_method(mc, b, tgt);
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                        if (a == VEX_CAP_OP_GPU_DEVICE_NAME && st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                            vex_m_store_sv(b, &st, st.vregToSvHi[dst], 1u);
                        }
                    }
                    callArgCount = 0u;
                }
                break;

            case VEX_OP_DECONSTRUCT_VAL:
                if (a < rc) {
                    if (bOp == VEX_DECON_SLICE) {
                        if (!st.stackSlice[a]) {
                            u32 ptrR = vex_m_load_sv(b, &st, st.vregToSvLo[a], 0u);
                            vex_a64_mov_reg(b, 0u, ptrR);
                            vex_m_emit_bl_stub(mc, b, 3u);
                        }
                        vex_a64_movz(b, 9u, 0u, 0u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[a], 9u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[a], 9u);
                    } else if (bOp == VEX_DECON_OBJ) {
                        if (!st.stackObj[a]) {
                            u32 skipSoaBr = 0u;
                            bool checkSoa = (*mc).usesSoa && st.vregToSvLo[a] != 0xFFFFFFFFu;
                            if (checkSoa) {
                                u32 idR = vex_m_load_sv(b, &st, st.vregToSvLo[a], 9u);
                                vex_a64_cmp_imm(b, idR, 0u);
                                skipSoaBr = vex_a64_pos(b);
                                vex_a64_b_cond(b, VEX_A64_LT, 0);
                            }
                            u32 ptrR = vex_m_load_sv(b, &st, st.vregToSvHi[a], 0u);
                            vex_a64_mov_reg(b, 0u, ptrR);
                            vex_m_emit_bl_stub(mc, b, 3u);
                            if (checkSoa) {
                                vex_a64_patch_bcond(b, skipSoaBr, vex_a64_pos(b));
                            }
                        }
                        vex_a64_movz(b, 9u, 0u, 0u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[a], 9u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[a], 9u);
                    } else if (bOp == VEX_DECON_STRING) {
                        u32 ptrR = vex_m_load_sv(b, &st, st.vregToSvLo[a], 0u);
                        vex_a64_mov_reg(b, 0u, ptrR);
                        vex_m_emit_bl_stub(mc, b, 18u);
                        vex_a64_movz(b, 9u, 0u, 0u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[a], 9u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[a], 9u);
                    } else if (bOp == VEX_DECON_PAGED) {
                        u32 msyncSym = vex_m_intern_ext_sym(mc, "msync");
                        u32 madvSym = vex_m_intern_ext_sym(mc, "madvise");
                        u32 mmapSym = vex_m_intern_ext_sym(mc, "mmap");
                        u32 ftruncSym = vex_m_intern_ext_sym(mc, "ftruncate");
                        u32 munmapSym = vex_m_intern_ext_sym(mc, "munmap");
                        u32 closeSym = vex_m_intern_ext_sym(mc, "close");
                        u32 hR = vex_m_load_sv(b, &st, st.vregToSvLo[a], 0u);
                        vex_a64_mov_reg(b, 9u, hR);
                        u32 pgNull = vex_a64_pos(b);
                        vex_a64_cbz(b, 9u, 0);
                        vex_a64_sub_sp(b, 32u, 16u);
                        vex_a64_str_x(b, 9u, 31u, 0u);
                        vex_a64_str_x(b, 31u, 9u, 32u);
                        vex_a64_str_x(b, 31u, 9u, 40u);
                        vex_m_emit_adrp_data(mc, b, 10u, 112u);
                        vex_a64_ldr_x(b, 11u, 10u, 0u);
                        vex_a64_cmp_imm(b, 11u, 8u);
                        u32 pgPoolFull = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_HS, 0);
                        vex_a64_ldr_x(b, 0u, 9u, 16u);
                        vex_a64_ldr_x(b, 1u, 9u, 24u);
                        vex_a64_movz(b, 2u, 18u, 0u);
                        vex_m_emit_bl_extern(mc, b, msyncSym);
                        vex_a64_ldr_x(b, 9u, 31u, 0u);
                        vex_a64_ldr_x(b, 0u, 9u, 16u);
                        vex_a64_ldr_x(b, 1u, 9u, 24u);
                        vex_a64_movz(b, 2u, 4u, 0u);
                        vex_m_emit_bl_extern(mc, b, madvSym);
                        vex_a64_ldr_x(b, 9u, 31u, 0u);
                        vex_a64_ldr_x(b, 12u, 9u, 24u);
                        vex_a64_movz(b, 13u, 16384u, 0u);
                        vex_a64_cmp_reg(b, 12u, 13u);
                        u32 pgNoShrink = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_LS, 0);
                        vex_a64_ldr_x(b, 0u, 9u, 16u);
                        vex_a64_add_reg(b, 0u, 0u, 13u);
                        vex_a64_sub_reg(b, 1u, 12u, 13u);
                        vex_a64_movz(b, 2u, 0u, 0u);
                        vex_a64_movz(b, 3u, 0x1012u, 0u);
                        vex_a64_mov_imm64(b, 4u, ~0ULL);
                        vex_a64_movz(b, 5u, 0u, 0u);
                        vex_m_emit_bl_extern(mc, b, mmapSym);
                        vex_a64_ldr_x(b, 9u, 31u, 0u);
                        vex_a64_ldr_x(b, 0u, 9u, 8u);
                        vex_a64_movz(b, 1u, 16384u, 0u);
                        vex_m_emit_bl_extern(mc, b, ftruncSym);
                        vex_a64_ldr_x(b, 9u, 31u, 0u);
                        vex_a64_movz(b, 13u, 16384u, 0u);
                        vex_a64_str_x(b, 13u, 9u, 24u);
                        vex_a64_patch_bcond(b, pgNoShrink, vex_a64_pos(b));
                        vex_a64_ldr_x(b, 9u, 31u, 0u);
                        vex_a64_str_x(b, 31u, 9u, 0u);
                        vex_m_emit_adrp_data(mc, b, 10u, 112u);
                        vex_a64_add_imm(b, 17u, 10u, 72u);
                        vex_m_emit_spin_lock(b, 17u, 15u, 16u);
                        vex_a64_ldr_x(b, 11u, 10u, 0u);
                        vex_a64_cmp_imm(b, 11u, 8u);
                        u32 pgPoolFullRace = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_LO, 0);
                        vex_m_emit_spin_unlock(b, 17u);
                        u32 pgRaceToFull = vex_a64_pos(b);
                        vex_a64_b(b, 0);
                        vex_a64_patch_bcond(b, pgPoolFullRace, vex_a64_pos(b));
                        vex_a64_lsl_imm(b, 12u, 11u, 3u);
                        vex_a64_add_imm(b, 13u, 10u, 8u);
                        vex_a64_add_reg(b, 13u, 13u, 12u);
                        vex_a64_str_x(b, 9u, 13u, 0u);
                        vex_a64_add_imm(b, 11u, 11u, 1u);
                        vex_a64_str_x(b, 11u, 10u, 0u);
                        vex_m_emit_spin_unlock(b, 17u);
                        u32 pgRecycled = vex_a64_pos(b);
                        vex_a64_b(b, 0);
                        vex_a64_patch_bcond(b, pgPoolFull, vex_a64_pos(b));
                        vex_a64_patch_b(b, pgRaceToFull, vex_a64_pos(b));
                        vex_a64_ldr_x(b, 9u, 31u, 0u);
                        vex_a64_ldr_x(b, 0u, 9u, 16u);
                        vex_a64_ldr_x(b, 1u, 9u, 56u);
                        u32 pgNoMap = vex_a64_pos(b);
                        vex_a64_cbz(b, 0u, 0);
                        vex_m_emit_bl_extern(mc, b, munmapSym);
                        vex_a64_patch_cbz(b, pgNoMap, vex_a64_pos(b));
                        vex_a64_ldr_x(b, 9u, 31u, 0u);
                        vex_a64_ldr_x(b, 0u, 9u, 8u);
                        vex_a64_cmp_imm(b, 0u, 0u);
                        u32 pgNoFd = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_LT, 0);
                        vex_m_emit_bl_extern(mc, b, closeSym);
                        vex_a64_patch_bcond(b, pgNoFd, vex_a64_pos(b));
                        vex_a64_ldr_x(b, 0u, 31u, 0u);
                        vex_a64_str_x(b, 31u, 0u, 0u);
                        vex_a64_str_x(b, 31u, 0u, 16u);
                        vex_m_emit_bl_stub(mc, b, 3u);
                        vex_a64_patch_b(b, pgRecycled, vex_a64_pos(b));
                        vex_a64_add_sp(b, 32u, 16u);
                        vex_a64_patch_cbz(b, pgNull, vex_a64_pos(b));
                        vex_a64_movz(b, 9u, 0u, 0u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[a], 9u);
                    } else if (bOp == VEX_DECON_SECURE || bOp == VEX_DECON_TRANSIENT) {
                        vex_a64_movz(b, 9u, 0u, 0u);
                        if (st.vregToSvLo[a] != 0xFFFFFFFFu) {
                            vex_m_store_sv(b, &st, st.vregToSvLo[a], 9u);
                        }
                        if (st.vregToSvHi[a] != 0xFFFFFFFFu) {
                            vex_m_store_sv(b, &st, st.vregToSvHi[a], 9u);
                        }
                    }
                }
                break;

            case VEX_OP_SECURE_ALLOC_VAL:
                if (dst < rc) {
                    vex_a64_movz(b, 9u, 0u, 0u);
                    if (st.vregToSvLo[dst] != 0xFFFFFFFFu) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 9u);
                    }
                    if (st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], 9u);
                    }
                }
                break;

            case VEX_OP_SECURE_READ_VAL:
            case VEX_OP_SECURE_WRITE_VAL:
                if (dst < rc && a < rc) {
                    if (st.vregToSvLo[dst] != 0xFFFFFFFFu) {
                        u32 ra = vex_m_load_vreg(b, &st, a, 9u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], ra);
                    }
                    if (st.vregToSvHi[dst] != 0xFFFFFFFFu && st.vregToSvHi[a] != 0xFFFFFFFFu) {
                        u32 rh = vex_m_load_sv(b, &st, st.vregToSvHi[a], 10u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], rh);
                    }
                }
                break;

            case VEX_OP_SECURE_WIPE_VAL:
                if (a < rc) {
                    vex_a64_movz(b, 9u, 0u, 0u);
                    if (st.vregToSvLo[a] != 0xFFFFFFFFu) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[a], 9u);
                    }
                    if (st.vregToSvHi[a] != 0xFFFFFFFFu) {
                        vex_m_store_sv(b, &st, st.vregToSvHi[a], 9u);
                    }
                }
                break;

            case VEX_OP_INDEX_GET_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    bool isSl = (*m).regTypes && ((*m).regTypes[a].flags & VEX_CREG_SLICE) != 0u;
                    bool isStr = !isSl && st.kinds[a] == 2u;
                    u32 vLanes = !isSl ? vex_m_vec_lanes(unit, m, a) : 0u;
                    if (vLanes >= 2u && st.vregToSvHi[a] != 0xFFFFFFFFu) {
                        u32 base = vex_m_load_sv(b, &st, st.vregToSvHi[a], 9u);
                        u32 idxR = vex_m_load_vreg(b, &st, bOp, 10u);
                        if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
                            vex_a64_cmp_imm(b, idxR, vLanes);
                            vex_m_emit_trap_if_cond(b, &st, VEX_A64_HS);
                        }
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_ldr_x_reg_lsl3(b, dr, base, idxR);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    } else if (isStr) {
                        u32 base = vex_m_load_sv(b, &st, st.vregToSvLo[a], 9u);
                        u32 idxR = vex_m_load_vreg(b, &st, bOp, 10u);
                        if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
                            u32 lenR = vex_m_load_sv(b, &st, st.vregToSvHi[a], 16u);
                            vex_a64_cmp_reg(b, idxR, lenR);
                            vex_m_emit_trap_if_cond(b, &st, VEX_A64_HS);
                        }
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_ldrb_reg(b, dr, base, idxR);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    } else {
                        bytes esz = vex_m_elem_size_for_reg(unit, m, a, c);
                        u32 base = vex_m_load_sv(b, &st, st.vregToSvLo[a], 9u);
                        u32 idxR = vex_m_load_vreg(b, &st, bOp, 10u);
                        if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
                            u32 lenR = vex_m_load_sv(b, &st, st.vregToSvHi[a], 16u);
                            vex_a64_cmp_reg(b, idxR, lenR);
                            vex_m_emit_trap_if_cond(b, &st, VEX_A64_HS);
                        }
                        if (esz == 16u) {
                            if ((*mc).usesSoa) {
                                vex_a64_ldr_x(b, 16u, base, 0u);
                                vex_a64_mov_imm64(b, 17u, VEX_SOA_MAGIC);
                                vex_a64_cmp_reg(b, 16u, 17u);
                                u32 notSoaBr = vex_a64_pos(b);
                                vex_a64_b_cond(b, VEX_A64_NE, 0);
                                vex_a64_mov_imm64(b, 16u, VEX_SOA_HANDLE_TAG);
                                vex_a64_orr_reg(b, 16u, 16u, idxR);
                                if (st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                                    vex_m_store_sv(b, &st, st.vregToSvHi[dst], base);
                                }
                                vex_m_store_sv(b, &st, st.vregToSvLo[dst], 16u);
                                u32 soaDoneBr = vex_a64_pos(b);
                                vex_a64_b(b, 0);
                                vex_a64_patch_bcond(b, notSoaBr, vex_a64_pos(b));
                                vex_a64_lsl_imm(b, 16u, idxR, 4u);
                                vex_a64_add_reg(b, 16u, base, 16u);
                                vex_a64_ldr_x(b, 9u, 16u, 0u);
                                vex_a64_ldr_x(b, 10u, 16u, 8u);
                                vex_m_store_sv(b, &st, st.vregToSvLo[dst], 9u);
                                if (st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                                    vex_m_store_sv(b, &st, st.vregToSvHi[dst], 10u);
                                }
                                vex_a64_patch_b(b, soaDoneBr, vex_a64_pos(b));
                            } else {
                                vex_a64_lsl_imm(b, 16u, idxR, 4u);
                                vex_a64_add_reg(b, 16u, base, 16u);
                                vex_a64_ldr_x(b, 9u, 16u, 0u);
                                vex_a64_ldr_x(b, 10u, 16u, 8u);
                                vex_m_store_sv(b, &st, st.vregToSvLo[dst], 9u);
                                if (st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                                    vex_m_store_sv(b, &st, st.vregToSvHi[dst], 10u);
                                }
                            }
                        } else if (st.kinds[dst] == 3u && (esz == 4u || esz == 8u)) {
                            u32 fd = vex_m_dst_fp(&st, dst, 0u);
                            if (esz == 4u) {
                                vex_a64_ldr_s_reg_lsl2(b, 0u, base, idxR);
                                vex_a64_fcvt_d_s(b, fd, 0u);
                            } else {
                                vex_a64_ldr_d_reg_lsl3(b, fd, base, idxR);
                            }
                            vex_m_store_fp(b, &st, dst, fd);
                        } else {
                            u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                            if (esz == 1u) {
                                vex_a64_ldrb_reg(b, dr, base, idxR);
                                if (st.kinds[dst] == 0u) {
                                    vex_a64_sxtb(b, dr, dr);
                                }
                            } else if (esz == 2u) {
                                vex_a64_ldrh_reg_lsl1(b, dr, base, idxR);
                                if (st.kinds[dst] == 0u) {
                                    vex_a64_sxth(b, dr, dr);
                                }
                            } else if (esz == 4u) {
                                if (st.kinds[dst] == 1u) {
                                    vex_a64_ldr_w_reg_lsl2(b, dr, base, idxR);
                                } else {
                                    vex_a64_ldrsw_reg_lsl2(b, dr, base, idxR);
                                }
                            } else {
                                vex_a64_ldr_x_reg_lsl3(b, dr, base, idxR);
                            }
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                        }
                    }
                }
                break;

            case VEX_OP_INDEX_SET_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    u32 vLanes = vex_m_vec_lanes(unit, m, dst);
                    if (vLanes >= 2u && st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                        u32 base = vex_m_load_sv(b, &st, st.vregToSvHi[dst], 9u);
                        u32 idxR = vex_m_load_vreg(b, &st, a, 10u);
                        if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
                            vex_a64_cmp_imm(b, idxR, vLanes);
                            vex_m_emit_trap_if_cond(b, &st, VEX_A64_HS);
                        }
                        u32 valR = vex_m_load_vreg(b, &st, bOp, 16u);
                        vex_a64_str_x_reg_lsl3(b, valR, base, idxR);
                        break;
                    }
                    bytes esz = vex_m_elem_size_for_reg(unit, m, dst, c);
                    u32 base = vex_m_load_sv(b, &st, st.vregToSvLo[dst], 9u);
                    u32 idxR = vex_m_load_vreg(b, &st, a, 10u);
                    if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
                        u32 lenR = vex_m_load_sv(b, &st, st.vregToSvHi[dst], 16u);
                        vex_a64_cmp_reg(b, idxR, lenR);
                        vex_m_emit_trap_if_cond(b, &st, VEX_A64_HS);
                    }
                    if (esz == 16u) {
                        if ((*mc).usesSoa) {
                            vex_a64_ldr_x(b, 16u, base, 0u);
                            vex_a64_mov_imm64(b, 17u, VEX_SOA_MAGIC);
                            vex_a64_cmp_reg(b, 16u, 17u);
                            u32 notSoaBr = vex_a64_pos(b);
                            vex_a64_b_cond(b, VEX_A64_NE, 0);
                            vex_a64_mov_reg(b, 0u, base);
                            vex_a64_movz(b, 1u, 0u, 0u);
                            vex_a64_mov_reg(b, 2u, idxR);
                            u32 srcLo = vex_m_load_sv(b, &st, st.vregToSvLo[bOp], 3u);
                            if (srcLo != 3u) {
                                vex_a64_mov_reg(b, 3u, srcLo);
                            }
                            if (st.vregToSvHi[bOp] != 0xFFFFFFFFu) {
                                u32 srcHi = vex_m_load_sv(b, &st, st.vregToSvHi[bOp], 4u);
                                if (srcHi != 4u) {
                                    vex_a64_mov_reg(b, 4u, srcHi);
                                }
                            } else {
                                vex_a64_movz(b, 4u, 0u, 0u);
                            }
                            vex_m_emit_bl_stub(mc, b, 26u);
                            u32 soaDoneBr = vex_a64_pos(b);
                            vex_a64_b(b, 0);
                            vex_a64_patch_bcond(b, notSoaBr, vex_a64_pos(b));
                            vex_a64_lsl_imm(b, 16u, idxR, 4u);
                            vex_a64_add_reg(b, 16u, base, 16u);
                            u32 loR = vex_m_load_sv(b, &st, st.vregToSvLo[bOp], 9u);
                            vex_a64_str_x(b, loR, 16u, 0u);
                            if (st.vregToSvHi[bOp] != 0xFFFFFFFFu) {
                                u32 hiR = vex_m_load_sv(b, &st, st.vregToSvHi[bOp], 10u);
                                vex_a64_str_x(b, hiR, 16u, 8u);
                            } else {
                                vex_a64_str_x(b, 31u, 16u, 8u);
                            }
                            vex_a64_patch_b(b, soaDoneBr, vex_a64_pos(b));
                        } else {
                            vex_a64_lsl_imm(b, 16u, idxR, 4u);
                            vex_a64_add_reg(b, 16u, base, 16u);
                            u32 loR = vex_m_load_sv(b, &st, st.vregToSvLo[bOp], 9u);
                            vex_a64_str_x(b, loR, 16u, 0u);
                            if (st.vregToSvHi[bOp] != 0xFFFFFFFFu) {
                                u32 hiR = vex_m_load_sv(b, &st, st.vregToSvHi[bOp], 10u);
                                vex_a64_str_x(b, hiR, 16u, 8u);
                            } else {
                                vex_a64_str_x(b, 31u, 16u, 8u);
                            }
                        }
                    } else if (st.kinds[bOp] == 3u && (esz == 4u || esz == 8u)) {
                        u32 fv = vex_m_load_fp(b, &st, bOp, 0u);
                        if (esz == 4u) {
                            vex_a64_fcvt_s_d(b, 0u, fv);
                            vex_a64_str_s_reg_lsl2(b, 0u, base, idxR);
                        } else {
                            vex_a64_str_d_reg_lsl3(b, fv, base, idxR);
                        }
                    } else {
                        u32 valR = vex_m_load_vreg(b, &st, bOp, 16u);
                        if (esz == 1u) {
                            vex_a64_strb_reg(b, valR, base, idxR);
                        } else if (esz == 2u) {
                            vex_a64_strh_reg_lsl1(b, valR, base, idxR);
                        } else if (esz == 4u) {
                            vex_a64_str_w_reg_lsl2(b, valR, base, idxR);
                        } else {
                            vex_a64_str_x_reg_lsl3(b, valR, base, idxR);
                        }
                    }
                }
                break;

            case VEX_OP_SLICE_LEN_VAL:
                if (dst < rc && a < rc) {
                    u32 lenR = vex_m_load_sv(b, &st, st.vregToSvHi[a], 9u);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], lenR);
                }
                break;

            case VEX_OP_RANGE_MAKE_VAL:
                if (dst < rc && a < rc && bOp < rc) {
                    u32 sr = vex_m_load_vreg(b, &st, a, 9u);
                    u32 er = vex_m_load_vreg(b, &st, bOp, 10u);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], sr);
                    vex_m_store_sv(b, &st, st.vregToSvHi[dst], er);
                }
                break;

            case VEX_OP_RANGE_START_VAL:
                if (dst < rc && a < rc) {
                    u32 sr = vex_m_load_sv(b, &st, st.vregToSvLo[a], 9u);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], sr);
                }
                break;

            case VEX_OP_RANGE_END_VAL:
                if (dst < rc && a < rc) {
                    u32 er = vex_m_load_sv(b, &st, st.vregToSvHi[a], 9u);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], er);
                }
                break;

            case VEX_OP_BIT_WINDOW_VAL:
                if (dst < rc && a < rc && bOp < rc && c < rc) {
                    u32 startR = vex_m_load_vreg(b, &st, bOp, 9u);
                    u32 endR = vex_m_load_vreg(b, &st, c, 10u);
                    if ((fl & VEX_CIFLAG_PROVED_BOUNDS) == 0u) {
                        vex_a64_cmp_imm(b, startR, 0u);
                        vex_m_emit_trap_if_cond(b, &st, VEX_A64_LT);
                        vex_a64_cmp_reg(b, endR, startR);
                        vex_m_emit_trap_if_cond(b, &st, VEX_A64_LT);
                        vex_a64_cmp_imm(b, endR, d);
                        vex_m_emit_trap_if_cond(b, &st, VEX_A64_HI);
                    }
                    u32 valR = vex_m_load_vreg(b, &st, a, 16u);
                    vex_a64_sub_reg(b, 17u, endR, startR);
                    vex_a64_lsrv(b, 16u, valR, startR);
                    u32 nzIdx = vex_a64_pos(b);
                    vex_a64_cbnz(b, 17u, 0);
                    vex_a64_movz(b, 16u, 0u, 0u);
                    u32 done0 = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_a64_patch_cbz(b, nzIdx, vex_a64_pos(b));
                    vex_a64_cmp_imm(b, 17u, 64u);
                    u32 fullIdx = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_HS, 0);
                    vex_a64_movz(b, 10u, 1u, 0u);
                    vex_a64_lslv(b, 10u, 10u, 17u);
                    vex_a64_sub_imm(b, 10u, 10u, 1u);
                    vex_a64_and_reg(b, 16u, 16u, 10u);
                    u32 donePos = vex_a64_pos(b);
                    vex_a64_patch_b(b, done0, donePos);
                    vex_a64_patch_bcond(b, fullIdx, donePos);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], 16u);
                }
                break;

            case VEX_OP_SLICE_SUB_VAL:
                if (dst < rc && a < rc && bOp < rc && c < rc) {
                    bytes esz = (st.kinds[a] == 2u) ? 1u : vex_m_elem_size_for_reg(unit, m, a, d);
                    u32 startR = vex_m_load_vreg(b, &st, bOp, 9u);
                    u32 endR = vex_m_load_vreg(b, &st, c, 10u);
                    u32 srcLenR = vex_m_load_sv(b, &st, st.vregToSvHi[a], 16u);
                    if ((fl & VEX_CIFLAG_PROVED_SLICE) == 0u) {
                        vex_a64_cmp_reg(b, startR, endR);
                        vex_m_emit_trap_if_cond(b, &st, VEX_A64_HI);
                        vex_a64_cmp_reg(b, endR, srcLenR);
                        vex_m_emit_trap_if_cond(b, &st, VEX_A64_HI);
                    }
                    u32 baseR = vex_m_load_sv(b, &st, st.vregToSvLo[a], 16u);
                    vex_a64_mov_imm64(b, 17u, (u64) esz);
                    vex_a64_mul(b, 17u, startR, 17u);
                    vex_a64_add_reg(b, 16u, baseR, 17u);
                    vex_a64_sub_reg(b, 10u, endR, startR);
                    vex_m_store_sv(b, &st, st.vregToSvLo[dst], 16u);
                    vex_m_store_sv(b, &st, st.vregToSvHi[dst], 10u);
                }
                break;

            case VEX_OP_GET_FIELD_VAL:
                if (dst < rc && a < rc) {
                    if ((*m).regTypes &&
                        vex_cstr_eq(vex_m_name(unit, (*m).regTypes[a].typeIdx), "any")) {
                        const char * fnm = vex_m_name(unit, bOp);
                        if (vex_cstr_eq(fnm, "ptr")) {
                            u32 r = vex_m_load_sv(b, &st, st.vregToSvHi[a], 9u);
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], r);
                        } else if (vex_cstr_eq(fnm, "id")) {
                            u32 r = vex_m_load_sv(b, &st, st.vregToSvLo[a], 9u);
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], r);
                        } else {
                            vex_a64_movz(b, 9u, 0u, 0u);
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], 9u);
                        }
                        break;
                    }
                    u32 offset = (u32) imm;
                    u32 fsz = c > 0u ? (u32) c : 8u;
                    u32 mo = 0u;
                    u32 ms = 0u;
                    u32 vLanes = vex_m_vec_lanes(unit, m, a);
                    if (vLanes >= 2u) {
                        const char *vfn = vex_m_name(unit, bOp);
                        if (vex_cstr_eq(vfn, "x") || vex_cstr_eq(vfn, "r")) {
                            offset = 0u;
                        } else if (vex_cstr_eq(vfn, "y") || vex_cstr_eq(vfn, "g")) {
                            offset = 8u;
                        } else if (vex_cstr_eq(vfn, "z") || vex_cstr_eq(vfn, "b")) {
                            offset = 16u;
                        } else if (vex_cstr_eq(vfn, "w") || vex_cstr_eq(vfn, "a")) {
                            offset = 24u;
                        }
                        fsz = 8u;
                    } else if (imm == 0u && vex_m_find_field_meta_any(mc, unit, m, a, bOp, &mo, &ms, nullptr)) {
                        offset = mo;
                        fsz = ms;
                    }
                    u32 soaNestedDoneBr = 0u;
                    bool hasSoaCheck = ((*mc).usesSoa && vLanes < 2u && st.vregToSvHi[a] != 0xFFFFFFFFu);
                    u32 base = 16u;
                    u32 immOff = 0u;
                    if (hasSoaCheck) {
                        u32 hidR = vex_m_load_sv(b, &st, st.vregToSvLo[a], 9u);
                        vex_a64_cmp_imm(b, hidR, 0u);
                        u32 notSoaGetBr = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_GE, 0);
                        u32 slabR = vex_m_load_sv(b, &st, st.vregToSvHi[a], 0u);
                        if (slabR != 0u) {
                            vex_a64_mov_reg(b, 0u, slabR);
                        }
                        if (hidR != 1u) {
                            vex_a64_mov_reg(b, 1u, hidR);
                        }
                        vex_a64_mov_imm64(b, 2u, (u64) offset);
                        vex_m_emit_bl_stub(mc, b, 25u);
                        u32 soaLeafGetBr = vex_a64_pos(b);
                        vex_a64_cbnz(b, 1u, 0);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                        if (st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                            u32 sPtrR = vex_m_load_sv(b, &st, st.vregToSvHi[a], 10u);
                            vex_m_store_sv(b, &st, st.vregToSvHi[dst], sPtrR);
                        }
                        soaNestedDoneBr = vex_a64_pos(b);
                        vex_a64_b(b, 0);
                        vex_a64_patch_cbz(b, soaLeafGetBr, vex_a64_pos(b));
                        vex_a64_mov_reg(b, 16u, 0u);
                        u32 soaHaveBaseBr = vex_a64_pos(b);
                        vex_a64_b(b, 0);
                        vex_a64_patch_bcond(b, notSoaGetBr, vex_a64_pos(b));
                        u32 normBase = vex_m_load_sv(b, &st, st.vregToSvHi[a], 16u);
                        if (normBase != 16u) {
                            vex_a64_mov_reg(b, 16u, normBase);
                        }
                        if (offset > 0u) {
                            if (offset <= 4095u) {
                                vex_a64_add_imm(b, 16u, 16u, offset);
                            } else {
                                vex_a64_mov_imm64(b, 17u, (u64) offset);
                                vex_a64_add_reg(b, 16u, 16u, 17u);
                            }
                        }
                        vex_a64_patch_b(b, soaHaveBaseBr, vex_a64_pos(b));
                    } else {
                        u32 normBase = vex_m_load_sv(b, &st, st.vregToSvHi[a], 16u);
                        bool directOk = ((vex_m_is_pair_kind(st.kinds[dst]) || fsz == 16u) && st.vregToSvHi[dst] != 0xFFFFFFFFu)
                                            ? ((offset & 7u) == 0u && offset + 8u <= 32760u)
                                            : ((fsz == 1u && offset <= 4095u) ||
                                               (fsz == 2u && (offset & 1u) == 0u && offset <= 8190u) ||
                                               (fsz == 4u && (offset & 3u) == 0u && offset <= 16380u) ||
                                               (fsz >= 8u && (offset & 7u) == 0u && offset <= 32760u));
                        if (directOk) {
                            base = normBase;
                            immOff = offset;
                        } else {
                            if (normBase != 16u) {
                                vex_a64_mov_reg(b, 16u, normBase);
                            }
                            if (offset > 0u) {
                                if (offset <= 4095u) {
                                    vex_a64_add_imm(b, 16u, 16u, offset);
                                } else {
                                    vex_a64_mov_imm64(b, 17u, (u64) offset);
                                    vex_a64_add_reg(b, 16u, 16u, 17u);
                                }
                            }
                        }
                    }
                    if ((vex_m_is_pair_kind(st.kinds[dst]) || fsz == 16u) &&
                        st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                        vex_a64_ldr_x(b, 9u, base, immOff);
                        vex_a64_ldr_x(b, 10u, base, immOff + 8u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 9u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], 10u);
                    } else if (st.kinds[dst] == 3u && (fsz == 4u || fsz == 8u)) {
                        u32 fd = vex_m_dst_fp(&st, dst, 0u);
                        if (fsz == 4u) {
                            vex_a64_ldr_s(b, 0u, base, immOff);
                            vex_a64_fcvt_d_s(b, fd, 0u);
                        } else {
                            vex_a64_ldr_d(b, fd, base, immOff);
                        }
                        vex_m_store_fp(b, &st, dst, fd);
                    } else {
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                        if (fsz == 1u) {
                            vex_a64_ldrb(b, dr, base, immOff);
                            if (st.kinds[dst] == 0u) {
                                vex_a64_sxtb(b, dr, dr);
                            }
                        } else if (fsz == 2u) {
                            vex_a64_ldrh(b, dr, base, immOff);
                            if (st.kinds[dst] == 0u) {
                                vex_a64_sxth(b, dr, dr);
                            }
                        } else if (fsz == 4u) {
                            vex_a64_ldr_w(b, dr, base, immOff);
                            if (st.kinds[dst] == 0u) {
                                vex_a64_sxtw(b, dr, dr);
                            }
                        } else {
                            vex_a64_ldr_x(b, dr, base, immOff);
                        }
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    }
                    if (hasSoaCheck) {
                        vex_a64_patch_b(b, soaNestedDoneBr, vex_a64_pos(b));
                    }
                }
                break;

            case VEX_OP_SET_FIELD_VAL:
                if (dst < rc && bOp < rc) {
                    u32 offset = (u32) imm;
                    u32 fsz = (c > 0u && c <= 64u) ? (u32) c : 8u;
                    u32 mo = 0u;
                    u32 ms = 0u;
                    u32 vLanes = vex_m_vec_lanes(unit, m, dst);
                    if (vLanes >= 2u) {
                        const char *vfn = vex_m_name(unit, a);
                        if (vex_cstr_eq(vfn, "x") || vex_cstr_eq(vfn, "r")) {
                            offset = 0u;
                        } else if (vex_cstr_eq(vfn, "y") || vex_cstr_eq(vfn, "g")) {
                            offset = 8u;
                        } else if (vex_cstr_eq(vfn, "z") || vex_cstr_eq(vfn, "b")) {
                            offset = 16u;
                        } else if (vex_cstr_eq(vfn, "w") || vex_cstr_eq(vfn, "a")) {
                            offset = 24u;
                        }
                        fsz = 8u;
                    } else if (imm == 0u && vex_m_find_field_meta_any(mc, unit, m, dst, a, &mo, &ms, nullptr)) {
                        offset = mo;
                        fsz = ms;
                    }
                    u32 soaNestedSetDoneBr = 0u;
                    bool hasSoaSetCheck = ((*mc).usesSoa && vLanes < 2u && st.vregToSvHi[dst] != 0xFFFFFFFFu);
                    u32 base = 16u;
                    u32 immOff = 0u;
                    if (hasSoaSetCheck) {
                        u32 hidR = vex_m_load_sv(b, &st, st.vregToSvLo[dst], 9u);
                        vex_a64_cmp_imm(b, hidR, 0u);
                        u32 notSoaSetBr = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_GE, 0);
                        u32 slabR = vex_m_load_sv(b, &st, st.vregToSvHi[dst], 0u);
                        if (slabR != 0u) {
                            vex_a64_mov_reg(b, 0u, slabR);
                        }
                        if (hidR != 1u) {
                            vex_a64_mov_reg(b, 1u, hidR);
                        }
                        vex_a64_mov_imm64(b, 2u, (u64) offset);
                        vex_m_emit_bl_stub(mc, b, 25u);
                        u32 soaLeafSetBr = vex_a64_pos(b);
                        vex_a64_cbnz(b, 1u, 0);
                        vex_a64_mov_reg(b, 1u, 2u);
                        u32 sPtrR = vex_m_load_sv(b, &st, st.vregToSvHi[dst], 0u);
                        if (sPtrR != 0u) {
                            vex_a64_mov_reg(b, 0u, sPtrR);
                        }
                        u32 sIdR = vex_m_load_sv(b, &st, st.vregToSvLo[dst], 2u);
                        vex_a64_mov_imm64(b, 16u, 0x0000FFFFFFFFFFFFULL);
                        vex_a64_and_reg(b, 2u, sIdR, 16u);
                        u32 srcLoR = vex_m_load_sv(b, &st, st.vregToSvLo[bOp], 3u);
                        if (srcLoR != 3u) {
                            vex_a64_mov_reg(b, 3u, srcLoR);
                        }
                        if (st.vregToSvHi[bOp] != 0xFFFFFFFFu) {
                            u32 srcHiR = vex_m_load_sv(b, &st, st.vregToSvHi[bOp], 4u);
                            if (srcHiR != 4u) {
                                vex_a64_mov_reg(b, 4u, srcHiR);
                            }
                        } else {
                            vex_a64_movz(b, 4u, 0u, 0u);
                        }
                        vex_m_emit_bl_stub(mc, b, 26u);
                        soaNestedSetDoneBr = vex_a64_pos(b);
                        vex_a64_b(b, 0);
                        vex_a64_patch_cbz(b, soaLeafSetBr, vex_a64_pos(b));
                        vex_a64_mov_reg(b, 16u, 0u);
                        u32 soaSetHaveBaseBr = vex_a64_pos(b);
                        vex_a64_b(b, 0);
                        vex_a64_patch_bcond(b, notSoaSetBr, vex_a64_pos(b));
                        u32 normBase = vex_m_load_sv(b, &st, st.vregToSvHi[dst], 16u);
                        if (normBase != 16u) {
                            vex_a64_mov_reg(b, 16u, normBase);
                        }
                        if (offset > 0u) {
                            if (offset <= 4095u) {
                                vex_a64_add_imm(b, 16u, 16u, offset);
                            } else {
                                vex_a64_mov_imm64(b, 17u, (u64) offset);
                                vex_a64_add_reg(b, 16u, 16u, 17u);
                            }
                        }
                        vex_a64_patch_b(b, soaSetHaveBaseBr, vex_a64_pos(b));
                    } else {
                        u32 normBase = vex_m_load_sv(b, &st, st.vregToSvHi[dst], 16u);
                        bool directOk = ((vex_m_is_pair_kind(st.kinds[bOp]) || fsz == 16u) && st.vregToSvHi[bOp] != 0xFFFFFFFFu)
                                            ? ((offset & 7u) == 0u && offset + 8u <= 32760u)
                                            : ((fsz == 1u && offset <= 4095u) ||
                                               (fsz == 2u && (offset & 1u) == 0u && offset <= 8190u) ||
                                               (fsz == 4u && (offset & 3u) == 0u && offset <= 16380u) ||
                                               (fsz >= 8u && (offset & 7u) == 0u && offset <= 32760u));
                        if (directOk) {
                            base = normBase;
                            immOff = offset;
                        } else {
                            if (normBase != 16u) {
                                vex_a64_mov_reg(b, 16u, normBase);
                            }
                            if (offset > 0u) {
                                if (offset <= 4095u) {
                                    vex_a64_add_imm(b, 16u, 16u, offset);
                                } else {
                                    vex_a64_mov_imm64(b, 17u, (u64) offset);
                                    vex_a64_add_reg(b, 16u, 16u, 17u);
                                }
                            }
                        }
                    }
                    if ((vex_m_is_pair_kind(st.kinds[bOp]) || fsz == 16u) &&
                        st.vregToSvHi[bOp] != 0xFFFFFFFFu) {
                        u32 loR = vex_m_load_sv(b, &st, st.vregToSvLo[bOp], 9u);
                        vex_a64_str_x(b, loR, base, immOff);
                        u32 hiR = vex_m_load_sv(b, &st, st.vregToSvHi[bOp], 9u);
                        vex_a64_str_x(b, hiR, base, immOff + 8u);
                    } else if (st.kinds[bOp] == 3u && (fsz == 4u || fsz == 8u)) {
                        u32 fv = vex_m_load_fp(b, &st, bOp, 0u);
                        if (fsz == 4u) {
                            vex_a64_fcvt_s_d(b, 0u, fv);
                            vex_a64_str_s(b, 0u, base, immOff);
                        } else {
                            vex_a64_str_d(b, fv, base, immOff);
                        }
                    } else {
                        u32 valR = vex_m_load_vreg(b, &st, bOp, 9u);
                        if (fsz == 1u) {
                            vex_a64_strb(b, valR, base, immOff);
                        } else if (fsz == 2u) {
                            vex_a64_strh(b, valR, base, immOff);
                        } else if (fsz == 4u) {
                            vex_a64_str_w(b, valR, base, immOff);
                        } else {
                            vex_a64_str_x(b, valR, base, immOff);
                        }
                    }
                    if (hasSoaSetCheck) {
                        vex_a64_patch_b(b, soaNestedSetDoneBr, vex_a64_pos(b));
                    }
                }
                break;

            case VEX_OP_GET_MODVAR_VAL:
                if (dst < rc && (u32) a < (*unit).modVarCount) {
                    u32 dataOff = VEX_MACHO_DATA_HEADER_BYTES + ((*mc).unitModVarBase[unitIdx] + (u32) a) * 16u;
                    vex_m_emit_adrp_data(mc, b, 16u, dataOff);
                    if (vex_m_is_pair_kind(st.kinds[dst]) && st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                        vex_a64_ldr_x(b, 9u, 16u, 0u);
                        vex_a64_ldr_x(b, 10u, 16u, 8u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 9u);
                        vex_m_store_sv(b, &st, st.vregToSvHi[dst], 10u);
                    } else {
                        u32 dr = vex_m_dst_sv(&st, st.vregToSvLo[dst], 9u);
                        vex_a64_ldr_x(b, dr, 16u, 0u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], dr);
                    }
                }
                break;

            case VEX_OP_SET_MODVAR_VAL:
                if ((u32) dst < (*unit).modVarCount && a < rc) {
                    u32 dataOff = VEX_MACHO_DATA_HEADER_BYTES + ((*mc).unitModVarBase[unitIdx] + (u32) dst) * 16u;
                    vex_m_emit_adrp_data(mc, b, 16u, dataOff);
                    if (vex_m_is_pair_kind(st.kinds[a]) && st.vregToSvHi[a] != 0xFFFFFFFFu) {
                        u32 loR = vex_m_load_sv(b, &st, st.vregToSvLo[a], 9u);
                        vex_a64_str_x(b, loR, 16u, 0u);
                        u32 hiR = vex_m_load_sv(b, &st, st.vregToSvHi[a], 10u);
                        vex_a64_str_x(b, hiR, 16u, 8u);
                    } else {
                        u32 valR = vex_m_load_vreg(b, &st, a, 9u);
                        vex_a64_str_x(b, valR, 16u, 0u);
                    }
                }
                break;

            case VEX_OP_ARG_VAL:
                if ((u32) dst < st.maxCallArgs && a < rc && st.hasAnyCall) {
                    u32 slotOff = st.argSlotsOff + (u32) dst * 16u;
                    if (vex_m_is_pair_kind(st.kinds[a]) &&
                        st.vregToSvHi[a] != 0xFFFFFFFFu) {
                        u32 loR = vex_m_load_sv(b, &st, st.vregToSvLo[a], 9u);
                        vex_a64_str_x_off(b, loR, 31u, slotOff, 17u);
                        u32 hiR = vex_m_load_sv(b, &st, st.vregToSvHi[a], 10u);
                        vex_a64_str_x_off(b, hiR, 31u, slotOff + 8u, 17u);
                    } else if (st.kinds[a] == 3u) {
                        u32 fv = vex_m_load_fp(b, &st, a, 0u);
                        vex_a64_str_d_off(b, fv, 31u, slotOff, 17u);
                        vex_a64_str_x_off(b, 31u, 31u, slotOff + 8u, 17u);
                    } else {
                        u32 valR = vex_m_load_vreg(b, &st, a, 9u);
                        vex_a64_str_x_off(b, valR, 31u, slotOff, 17u);
                        vex_a64_str_x_off(b, 31u, 31u, slotOff + 8u, 17u);
                    }
                    callArgRegs[dst] = a;
                    if ((u32) (dst + 1u) > callArgCount) {
                        callArgCount = (u32) (dst + 1u);
                    }
                }
                break;

            case VEX_OP_CALL_LOCAL_VAL:
            case VEX_OP_CALL_CLASS_VAL: {
                bool isCls = (op == VEX_OP_CALL_CLASS_VAL);
                const char * clsN = isCls ? vex_m_name(unit, a) : nullptr;
                const char * fnN = vex_m_name(unit, isCls ? bOp : a);
                u32 nArgs = isCls ? (u32) d : (u32) c;
                if (nArgs > callArgCount) {
                    nArgs = callArgCount;
                }
                if (isCls && clsN && fnN &&
                    (vex_cstr_eq(fnN, "construct") || strncmp(fnN, "construct__ov", 13u) == 0) && nArgs >= 2u) {
                    u32 vLanes = 0u;
                    if (vex_cstr_eq(clsN, "Vec2") || vex_cstr_eq(clsN, "vec2")) {
                        vLanes = 2u;
                    } else if (vex_cstr_eq(clsN, "Vec3") || vex_cstr_eq(clsN, "vec3")) {
                        vLanes = 3u;
                    } else if (vex_cstr_eq(clsN, "Vec4") || vex_cstr_eq(clsN, "vec4")) {
                        vLanes = 4u;
                    }
                    if (vLanes >= 2u) {
                        vex_a64_ldr_x_off(b, 16u, 31u, st.argSlotsOff + 8u, 17u);
                        if (nArgs == 2u) {
                            vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + 16u, 17u);
                            for (u32 vl = 0u; vl < vLanes; vl++) {
                                vex_a64_str_x(b, 9u, 16u, vl * 8u);
                            }
                        } else {
                            for (u32 vl = 0u; vl < vLanes && (vl + 1u) < nArgs; vl++) {
                                vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + (vl + 1u) * 16u, 17u);
                                vex_a64_str_x(b, 9u, 16u, vl * 8u);
                            }
                        }
                        callArgCount = 0u;
                        break;
                    }
                }
                if (isCls && clsN && fnN && vex_cstr_eq(clsN, "F64") && (vex_cstr_eq(fnN, "toBits") || vex_cstr_eq(fnN, "fromBits"))) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                    callArgCount = 0u;
                    break;
                }
                if (isCls && clsN && fnN && vex_cstr_eq(clsN, "F32") && vex_cstr_eq(fnN, "toBits")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        vex_a64_fmov_d_x(b, 0u, 0u);
                        vex_a64_fcvt_s_d(b, 0u, 0u);
                        vex_a64_fmov_w_s(b, 0u, 0u);
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                    callArgCount = 0u;
                    break;
                }
                if (isCls && clsN && fnN && vex_cstr_eq(clsN, "F32") && vex_cstr_eq(fnN, "fromBits")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        vex_a64_fmov_s_w(b, 0u, 0u);
                        vex_a64_fcvt_d_s(b, 0u, 0u);
                        vex_a64_fmov_x_d(b, 0u, 0u);
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                    callArgCount = 0u;
                    break;
                }
                u32 tgt = vex_m_find_method(mc, unit, clsN, fnN, nArgs);
                const char * baseCls = isCls ? clsN : (unit ? (*unit).className : nullptr);
                bool canVirt = baseCls && baseCls[0] != '\0' && !vex_cstr_eq(fnN, "construct") &&
                               strncmp(fnN, "construct__ov", 13u) != 0 && nArgs >= 1u &&
                               ((callArgRegs[0] < rc && vex_m_is_pair_kind(st.kinds[callArgRegs[0]])) ||
                                (tgt != 0xFFFFFFFFu && vex_m_callee_param_is_pair(mc, tgt, 0u)));
                u64 ovTags[64];
                u32 ovTgts[64];
                u32 ovCount = 0u;
                if (canVirt) {
                    for (u32 ui = 0u; ui < (*mc).unitCount && ovCount < 64u; ui++) {
                        const VexVmUnit *su = (*mc).units[ui];
                        if (!su || !(*su).className || (*su).className[0] == '\0') {
                            continue;
                        }
                        if (!vex_m_unit_inherits_from(mc, su, baseCls)) {
                            continue;
                        }
                        u32 subTgt = vex_m_find_method_in_chain(mc, su, fnN, nArgs);
                        if (subTgt != 0xFFFFFFFFu && subTgt != tgt) {
                            ovTags[ovCount] = vex_m_coexist_type_tag((*su).className);
                            ovTgts[ovCount] = subTgt;
                            ovCount = ovCount + 1u;
                        }
                    }
                }
                if (tgt == 0xFFFFFFFFu && ovCount == 0u) {
                    fprintf(stderr, "error: [vex-macho]: unresolved call '%s'\n", fnN);
                    (*mc).failed = true;
                    return false;
                }
                u32 abiTgt = (tgt != 0xFFFFFFFFu) ? tgt : ovTgts[0];
                u32 countGpr = 0u;
                u32 stackBytes = 0u;
                for (u32 ai = 0u; ai < nArgs; ai++) {
                    u32 ar = callArgRegs[ai];
                    bool isPair = (ar < rc && vex_m_is_pair_kind(st.kinds[ar])) ||
                                  vex_m_callee_param_is_pair(mc, abiTgt, ai);
                    if (isPair) {
                        if (countGpr + 1u < 8u) {
                            countGpr = countGpr + 2u;
                        } else {
                            countGpr = 8u;
                            stackBytes = stackBytes + 16u;
                        }
                    } else if (countGpr < 8u) {
                        countGpr = countGpr + 1u;
                    } else {
                        stackBytes = stackBytes + 8u;
                    }
                }
                stackBytes = (stackBytes + 15u) & ~15u;
                if (stackBytes > 0u) {
                    vex_a64_sub_sp(b, stackBytes, 16u);
                }
                u32 argGpr = 0u;
                u32 stackOff = 0u;
                for (u32 ai = 0u; ai < nArgs; ai++) {
                    u32 ar = callArgRegs[ai];
                    bool isPair = (ar < rc && vex_m_is_pair_kind(st.kinds[ar])) ||
                                  vex_m_callee_param_is_pair(mc, abiTgt, ai);
                    if (isPair) {
                        if (argGpr + 1u < 8u) {
                            vex_a64_ldr_x_off(b, argGpr, 29u, st.argSlotsOff + ai * 16u, 17u);
                            vex_a64_ldr_x_off(b, argGpr + 1u, 29u, st.argSlotsOff + ai * 16u + 8u, 17u);
                            argGpr = argGpr + 2u;
                        } else {
                            argGpr = 8u;
                            vex_a64_ldr_x_off(b, 16u, 29u, st.argSlotsOff + ai * 16u, 17u);
                            vex_a64_str_x_off(b, 16u, 31u, stackOff, 17u);
                            vex_a64_ldr_x_off(b, 16u, 29u, st.argSlotsOff + ai * 16u + 8u, 17u);
                            vex_a64_str_x_off(b, 16u, 31u, stackOff + 8u, 17u);
                            stackOff = stackOff + 16u;
                        }
                    } else if (argGpr < 8u) {
                        vex_a64_ldr_x_off(b, argGpr, 29u, st.argSlotsOff + ai * 16u, 17u);
                        argGpr = argGpr + 1u;
                    } else {
                        vex_a64_ldr_x_off(b, 16u, 29u, st.argSlotsOff + ai * 16u, 17u);
                        vex_a64_str_x_off(b, 16u, 31u, stackOff, 17u);
                        stackOff = stackOff + 8u;
                    }
                }
                if (ovCount == 0u) {
                    vex_m_emit_bl_method(mc, b, tgt);
                } else {
                    u32 doneBrs[64];
                    for (u32 oi = 0u; oi < ovCount; oi++) {
                        vex_a64_mov_imm64(b, 16u, ovTags[oi]);
                        vex_a64_cmp_reg(b, 0u, 16u);
                        u32 nePos = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_NE, 0);
                        vex_m_emit_bl_method(mc, b, ovTgts[oi]);
                        doneBrs[oi] = vex_a64_pos(b);
                        vex_a64_b(b, 0);
                        vex_a64_patch_bcond(b, nePos, vex_a64_pos(b));
                    }
                    vex_m_emit_bl_method(mc, b, abiTgt);
                    u32 afterCall = vex_a64_pos(b);
                    for (u32 oi = 0u; oi < ovCount; oi++) {
                        vex_a64_patch_b(b, doneBrs[oi], afterCall);
                    }
                }
                if (stackBytes > 0u) {
                    vex_a64_add_sp(b, stackBytes, 16u);
                }
                if (dst < rc) {
                    if (vex_m_is_pair_kind(st.kinds[dst]) &&
                        st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    } else {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                }
                callArgCount = 0u;
                break;
            }

            case VEX_OP_CALL_INDIRECT_VAL: {
                u32 nArgs = c <= callArgCount ? (u32) c : callArgCount;
                u32 fnReg = (a < rc) ? vex_m_load_sv(b, &st, st.vregToSvLo[a], 9u) : 9u;
                if (a >= rc) {
                    vex_a64_movz(b, 9u, 0u, 0u);
                } else if (fnReg != 9u) {
                    vex_a64_mov_reg(b, 9u, fnReg);
                }
                vex_a64_movz(b, 0u, 0u, 0u);
                vex_a64_movz(b, 1u, 0u, 0u);
                u32 nullFnBr = vex_a64_pos(b);
                vex_a64_cbz(b, 9u, 0);
                vex_a64_cmp_imm(b, 9u, 1u);
                u32 notPrintBr = vex_a64_pos(b);
                vex_a64_b_cond(b, VEX_A64_NE, 0);
                for (u32 ai = 0u; ai < nArgs; ai++) {
                    u32 ar = callArgRegs[ai];
                    vex_a64_ldr_x_off(b, 0u, 29u, st.argSlotsOff + ai * 16u, 17u);
                    u8 ak = (ar < rc) ? st.kinds[ar] : 0u;
                    const char * at = (ar < rc && (*m).regTypes) ? vex_m_name(unit, (*m).regTypes[ar].typeIdx) : "";
                    if (ak == 2u) {
                        vex_a64_ldr_x_off(b, 1u, 29u, st.argSlotsOff + ai * 16u + 8u, 17u);
                        vex_m_emit_bl_stub(mc, b, 5u);
                    } else if (ak == 3u) {
                        vex_m_emit_bl_stub(mc, b, 11u);
                    } else if (vex_cstr_eq(at, "bool")) {
                        vex_m_emit_bl_stub(mc, b, 8u);
                    } else if (ak == 1u) {
                        vex_m_emit_bl_stub(mc, b, 6u);
                    } else {
                        vex_m_emit_bl_stub(mc, b, 7u);
                    }
                }
                vex_m_emit_bl_stub(mc, b, 9u);
                vex_a64_movz(b, 0u, 0u, 0u);
                vex_a64_movz(b, 1u, 0u, 0u);
                u32 printDoneBr = vex_a64_pos(b);
                vex_a64_b(b, 0);
                vex_a64_patch_bcond(b, notPrintBr, vex_a64_pos(b));
                u32 argGpr = 0u;
                for (u32 ai = 0u; ai < nArgs; ai++) {
                    u32 ar = callArgRegs[ai];
                    bool isPair = (ar < rc && vex_m_is_pair_kind(st.kinds[ar]));
                    if (isPair) {
                        if (argGpr + 1u < 8u) {
                            vex_a64_ldr_x_off(b, argGpr, 29u, st.argSlotsOff + ai * 16u, 17u);
                            vex_a64_ldr_x_off(b, argGpr + 1u, 29u, st.argSlotsOff + ai * 16u + 8u, 17u);
                            argGpr = argGpr + 2u;
                        }
                    } else if (argGpr < 8u) {
                        vex_a64_ldr_x_off(b, argGpr, 29u, st.argSlotsOff + ai * 16u, 17u);
                        argGpr = argGpr + 1u;
                    }
                }
                vex_a64_blr(b, 9u);
                vex_a64_patch_cbz(b, nullFnBr, vex_a64_pos(b));
                vex_a64_patch_b(b, printDoneBr, vex_a64_pos(b));
                if (dst < rc) {
                    if (vex_m_is_pair_kind(st.kinds[dst]) &&
                        st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    } else {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                }
                callArgCount = 0u;
                break;
            }

            case VEX_OP_CALL_BUILTIN_VAL: {
                u32 nArgs = d <= callArgCount ? (u32) d : callArgCount;
                const char * objN = vex_m_name(unit, a);
                const char * mN = vex_m_name(unit, bOp);
                if (vex_cstr_eq(objN, "System") &&
                    (vex_cstr_eq(mN, "nanoTime") || vex_cstr_eq(mN, "timeNanos") || vex_cstr_eq(mN, "nanos"))) {
                    vex_m_emit_bl_stub(mc, b, 4u);
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "System") && vex_cstr_eq(mN, "currentTimeMillis")) {
                    vex_a64_sub_sp(b, 16u, 16u);
                    vex_a64_mov_sp(b, 0u, 31u);
                    vex_a64_movz(b, 1u, 0u, 0u);
                    vex_a64_movz(b, 2u, 0u, 0u);
                    vex_a64_movz(b, 16u, 116u, 0u);
                    vex_a64_svc(b, 0x80u);
                    vex_a64_ldr_x(b, 9u, 31u, 0u);
                    vex_a64_ldr_w(b, 10u, 31u, 8u);
                    vex_a64_add_sp(b, 16u, 16u);
                    vex_a64_movz(b, 11u, 1000u, 0u);
                    vex_a64_mul(b, 9u, 9u, 11u);
                    vex_a64_udiv(b, 10u, 10u, 11u);
                    vex_a64_add_reg(b, 0u, 9u, 10u);
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "System") &&
                           (vex_cstr_eq(mN, "pid") || vex_cstr_eq(mN, "processId"))) {
                    vex_a64_movz(b, 16u, 20u, 0u);
                    vex_a64_svc(b, 0x80u);
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "System") && vex_cstr_eq(mN, "pageSize")) {
                    if (dst < rc) {
                        vex_a64_movz(b, 0u, 16384u, 0u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "System") && vex_cstr_eq(mN, "cpuCount")) {
                    if (dst < rc) {
                        vex_a64_movz(b, 0u, 8u, 0u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "System") && vex_cstr_eq(mN, "osName")) {
                    if (dst < rc) {
                        u32 sidx = vex_m_intern_str(mc, "macos");
                        vex_m_emit_adrp_str(mc, b, 0u, sidx);
                        vex_a64_movz(b, 1u, 5u, 0u);
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "System") && vex_cstr_eq(mN, "arch")) {
                    if (dst < rc) {
                        u32 sidx = vex_m_intern_str(mc, "arm64");
                        vex_m_emit_adrp_str(mc, b, 0u, sidx);
                        vex_a64_movz(b, 1u, 5u, 0u);
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "System") && vex_cstr_eq(mN, "lineSeparator")) {
                    if (dst < rc) {
                        vex_m_emit_adrp_str(mc, b, 0u, (*mc).nlStrIdx);
                        vex_a64_movz(b, 1u, 1u, 0u);
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "System") && vex_cstr_eq(mN, "env")) {
                    u32 emptyIdx = vex_m_intern_str(mc, "");
                    if (nArgs == 0u) {
                        vex_m_emit_adrp_str(mc, b, 0u, emptyIdx);
                        vex_a64_movz(b, 1u, 0u, 0u);
                    } else {
                        u32 getenvSym = vex_m_intern_ext_sym(mc, "getenv");
                        vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                        vex_a64_ldr_x_off(b, 10u, 31u, st.argSlotsOff + 8u, 17u);
                        vex_a64_stp_pre(b, 19u, 20u, 31u, -16);
                        vex_a64_mov_reg(b, 19u, 9u);
                        vex_a64_mov_reg(b, 20u, 10u);
                        u32 emptyBr1 = vex_a64_pos(b);
                        vex_a64_cbz(b, 19u, 0);
                        u32 emptyBr2 = vex_a64_pos(b);
                        vex_a64_cbz(b, 20u, 0);
                        vex_a64_add_imm(b, 0u, 20u, 1u);
                        vex_m_emit_bl_stub(mc, b, 2u);
                        vex_a64_movz(b, 11u, 0u, 0u);
                        u32 cpLoop = vex_a64_pos(b);
                        vex_a64_cmp_reg(b, 11u, 20u);
                        u32 cpDone = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_HS, 0);
                        vex_a64_ldrb_reg(b, 12u, 19u, 11u);
                        vex_a64_strb_reg(b, 12u, 0u, 11u);
                        vex_a64_add_imm(b, 11u, 11u, 1u);
                        vex_a64_b(b, (i32) cpLoop - (i32) vex_a64_pos(b));
                        vex_a64_patch_bcond(b, cpDone, vex_a64_pos(b));
                        vex_a64_strb_reg(b, 31u, 0u, 20u);
                        vex_m_emit_bl_extern(mc, b, getenvSym);
                        u32 emptyBr3 = vex_a64_pos(b);
                        vex_a64_cbz(b, 0u, 0);
                        vex_a64_mov_reg(b, 19u, 0u);
                        vex_m_emit_bl_stub(mc, b, 0u);
                        vex_a64_mov_reg(b, 1u, 0u);
                        vex_a64_mov_reg(b, 0u, 19u);
                        u32 doneBr = vex_a64_pos(b);
                        vex_a64_b(b, 0);
                        u32 emptyLbl = vex_a64_pos(b);
                        vex_a64_patch_cbz(b, emptyBr1, emptyLbl);
                        vex_a64_patch_cbz(b, emptyBr2, emptyLbl);
                        vex_a64_patch_cbz(b, emptyBr3, emptyLbl);
                        vex_m_emit_adrp_str(mc, b, 0u, emptyIdx);
                        vex_a64_movz(b, 1u, 0u, 0u);
                        vex_a64_patch_b(b, doneBr, vex_a64_pos(b));
                        vex_a64_ldp_post(b, 19u, 20u, 31u, 16);
                    }
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "System") && vex_cstr_eq(mN, "exit")) {
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                    } else {
                        vex_a64_movz(b, 0u, 0u, 0u);
                    }
                    vex_a64_movz(b, 16u, 1u, 0u);
                    vex_a64_svc(b, 0x80u);
                } else if (vex_cstr_eq(objN, "System") && vex_cstr_eq(mN, "crash")) {
                    if (nArgs >= 1u) {
                        u32 ar0 = callArgRegs[0];
                        u8 ak0 = (ar0 < rc) ? st.kinds[ar0] : 0u;
                        if (ak0 == 2u) {
                            vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff, 17u);
                            vex_a64_ldr_x_off(b, 2u, 31u, st.argSlotsOff + 8u, 17u);
                        } else {
                            vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                            vex_m_emit_bl_stub(mc, b, 0u);
                            vex_a64_mov_reg(b, 2u, 0u);
                            vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff, 17u);
                        }
                        vex_a64_movz(b, 0u, 2u, 0u);
                        vex_a64_movz(b, 16u, 4u, 0u);
                        vex_a64_svc(b, 0x80u);
                        vex_m_emit_adrp_str(mc, b, 1u, (*mc).nlStrIdx);
                        vex_a64_movz(b, 0u, 2u, 0u);
                        vex_a64_movz(b, 2u, 1u, 0u);
                        vex_a64_movz(b, 16u, 4u, 0u);
                        vex_a64_svc(b, 0x80u);
                    }
                    vex_a64_movz(b, 0u, 1u, 0u);
                    vex_a64_movz(b, 16u, 1u, 0u);
                    vex_a64_svc(b, 0x80u);
                } else if (vex_cstr_eq(objN, "Console") &&
                           (vex_cstr_eq(mN, "print") || vex_cstr_eq(mN, "println") || vex_cstr_eq(mN, "write"))) {
                    for (u32 ai = 0u; ai < nArgs; ai++) {
                        u32 ar = callArgRegs[ai];
                        u32 vLanes = (ar < rc) ? vex_m_vec_lanes(unit, m, (u16) ar) : 0u;
                        if (vLanes >= 2u) {
                            bool vFix64 = false;
                            u8 vElemK = vex_m_vec_elem_kind(unit, m, (u16) ar, &vFix64);
                            u32 lpIdx = vex_m_intern_str(mc, "(");
                            u32 sepIdx = vex_m_intern_str(mc, ", ");
                            u32 rpIdx = vex_m_intern_str(mc, ")");
                            vex_m_emit_adrp_str(mc, b, 0u, lpIdx);
                            vex_a64_movz(b, 1u, 1u, 0u);
                            vex_m_emit_bl_stub(mc, b, 5u);
                            for (u32 vl = 0u; vl < vLanes; vl++) {
                                if (vl > 0u) {
                                    vex_m_emit_adrp_str(mc, b, 0u, sepIdx);
                                    vex_a64_movz(b, 1u, 2u, 0u);
                                    vex_m_emit_bl_stub(mc, b, 5u);
                                }
                                vex_a64_ldr_x_off(b, 16u, 31u, st.argSlotsOff + ai * 16u + 8u, 17u);
                                vex_a64_ldr_x(b, 0u, 16u, vl * 8u);
                                if (vElemK == 3u) {
                                    vex_m_emit_bl_stub(mc, b, 11u);
                                } else if (vFix64) {
                                    vex_a64_scvtf_d_x_fbits(b, 0u, 0u, 32u);
                                    vex_a64_fmov_x_d(b, 0u, 0u);
                                    vex_m_emit_bl_stub(mc, b, 11u);
                                } else if (vElemK == 1u) {
                                    vex_m_emit_bl_stub(mc, b, 6u);
                                } else {
                                    vex_m_emit_bl_stub(mc, b, 7u);
                                }
                            }
                            vex_m_emit_adrp_str(mc, b, 0u, rpIdx);
                            vex_a64_movz(b, 1u, 1u, 0u);
                            vex_m_emit_bl_stub(mc, b, 5u);
                            continue;
                        }
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + ai * 16u, 17u);
                        u8 ak = (ar < rc) ? st.kinds[ar] : 0u;
                        const char * at = (ar < rc && (*m).regTypes) ? vex_m_name(unit, (*m).regTypes[ar].typeIdx) : "";
                        if (ak == 2u || (ak == 4u && (vex_cstr_eq(at, "utf8") || vex_cstr_eq(at, "char")))) {
                            vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + ai * 16u + 8u, 17u);
                            vex_m_emit_bl_stub(mc, b, 5u);
                        } else if (ak == 3u) {
                            vex_m_emit_bl_stub(mc, b, 11u);
                        } else if (vex_m_bit_width(at) > 0u) {
                            vex_a64_movz(b, 1u, (u16) vex_m_bit_width(at), 0u);
                            vex_m_emit_bl_stub(mc, b, 19u);
                            vex_m_emit_bl_stub(mc, b, 5u);
                        } else if (vex_cstr_eq(at, "fix64")) {
                            vex_a64_scvtf_d_x_fbits(b, 0u, 0u, 32u);
                            vex_a64_fmov_x_d(b, 0u, 0u);
                            vex_m_emit_bl_stub(mc, b, 11u);
                        } else if (vex_cstr_eq(at, "bool")) {
                            vex_m_emit_bl_stub(mc, b, 8u);
                        } else if (ak == 1u) {
                            vex_m_emit_bl_stub(mc, b, 6u);
                        } else {
                            vex_m_emit_bl_stub(mc, b, 7u);
                        }
                    }
                    if (!vex_cstr_eq(mN, "write")) {
                        vex_m_emit_bl_stub(mc, b, 9u);
                    }
                } else if (vex_cstr_eq(objN, "Console") && vex_cstr_eq(mN, "printf") && nArgs >= 1u) {
                    vex_a64_stp_pre(b, 19u, 20u, 31u, -48);
                    vex_a64_stp_off(b, 21u, 22u, 31u, 16);
                    vex_a64_stp_off(b, 23u, 24u, 31u, 32);
                    vex_a64_ldr_x_off(b, 19u, 31u, st.argSlotsOff + 48u, 17u);
                    vex_a64_ldr_x_off(b, 20u, 31u, st.argSlotsOff + 48u + 8u, 17u);
                    vex_a64_movz(b, 21u, 0u, 0u);
                    vex_a64_movz(b, 22u, 0u, 0u);
                    vex_a64_movz(b, 23u, 1u, 0u);
                    u32 pfLoop = vex_a64_pos(b);
                    vex_a64_cmp_reg(b, 21u, 20u);
                    u32 pfDone = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_HS, 0);
                    vex_a64_ldrb_reg(b, 9u, 19u, 21u);
                    vex_a64_cmp_imm(b, 9u, 37u);
                    u32 pfNotPct = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_NE, 0);
                    vex_a64_sub_reg(b, 1u, 21u, 22u);
                    u32 pfNoFlush = vex_a64_pos(b);
                    vex_a64_cbz(b, 1u, 0);
                    vex_a64_add_reg(b, 0u, 19u, 22u);
                    vex_m_emit_bl_stub(mc, b, 5u);
                    vex_a64_patch_cbz(b, pfNoFlush, vex_a64_pos(b));
                    vex_a64_add_imm(b, 21u, 21u, 1u);
                    vex_a64_cmp_reg(b, 21u, 20u);
                    u32 pfEndPct = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_HS, 0);
                    vex_a64_ldrb_reg(b, 24u, 19u, 21u);
                    vex_a64_cmp_imm(b, 24u, 108u);
                    u32 pfNotL = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_NE, 0);
                    vex_a64_add_imm(b, 21u, 21u, 1u);
                    vex_a64_cmp_reg(b, 21u, 20u);
                    u32 pfEndL = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_HS, 0);
                    vex_a64_ldrb_reg(b, 24u, 19u, 21u);
                    vex_a64_patch_bcond(b, pfNotL, vex_a64_pos(b));
                    vex_a64_cmp_imm(b, 24u, 37u);
                    u32 pfNotLitPct = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_NE, 0);
                    vex_a64_add_reg(b, 0u, 19u, 21u);
                    vex_a64_movz(b, 1u, 1u, 0u);
                    vex_m_emit_bl_stub(mc, b, 5u);
                    u32 pfLitDone = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_a64_patch_bcond(b, pfNotLitPct, vex_a64_pos(b));
                    u32 pfArgDones[32];
                    u32 pfArgDoneCnt = 0u;
                    for (u32 ai = 1u; ai < nArgs && pfArgDoneCnt < 32u; ai++) {
                        vex_a64_cmp_imm(b, 23u, ai);
                        u32 pfSkipAi = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_NE, 0);
                        u32 ar = callArgRegs[ai];
                        u8 ak = (ar < rc) ? st.kinds[ar] : 0u;
                        const char * at = (ar < rc && (*m).regTypes) ? vex_m_name(unit, (*m).regTypes[ar].typeIdx) : "";
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + 48u + ai * 16u, 17u);
                        if (ak == 2u) {
                            vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 48u + ai * 16u + 8u, 17u);
                            vex_m_emit_bl_stub(mc, b, 5u);
                        } else if (ak == 3u) {
                            vex_m_emit_bl_stub(mc, b, 11u);
                        } else if (vex_cstr_eq(at, "bool")) {
                            vex_m_emit_bl_stub(mc, b, 8u);
                        } else if (ak == 1u) {
                            vex_m_emit_bl_stub(mc, b, 6u);
                        } else {
                            vex_m_emit_bl_stub(mc, b, 7u);
                        }
                        pfArgDones[pfArgDoneCnt++] = vex_a64_pos(b);
                        vex_a64_b(b, 0);
                        vex_a64_patch_bcond(b, pfSkipAi, vex_a64_pos(b));
                    }
                    for (u32 di = 0u; di < pfArgDoneCnt; di++) {
                        vex_a64_patch_b(b, pfArgDones[di], vex_a64_pos(b));
                    }
                    vex_a64_add_imm(b, 23u, 23u, 1u);
                    vex_a64_patch_b(b, pfLitDone, vex_a64_pos(b));
                    vex_a64_add_imm(b, 21u, 21u, 1u);
                    vex_a64_mov_reg(b, 22u, 21u);
                    vex_a64_b(b, (i32) pfLoop - (i32) vex_a64_pos(b));
                    vex_a64_patch_bcond(b, pfNotPct, vex_a64_pos(b));
                    vex_a64_add_imm(b, 21u, 21u, 1u);
                    vex_a64_b(b, (i32) pfLoop - (i32) vex_a64_pos(b));
                    vex_a64_patch_bcond(b, pfDone, vex_a64_pos(b));
                    vex_a64_patch_bcond(b, pfEndPct, vex_a64_pos(b));
                    vex_a64_patch_bcond(b, pfEndL, vex_a64_pos(b));
                    vex_a64_sub_reg(b, 1u, 21u, 22u);
                    u32 pfNoTail = vex_a64_pos(b);
                    vex_a64_cbz(b, 1u, 0);
                    vex_a64_add_reg(b, 0u, 19u, 22u);
                    vex_m_emit_bl_stub(mc, b, 5u);
                    vex_a64_patch_cbz(b, pfNoTail, vex_a64_pos(b));
                    vex_a64_ldp_off(b, 21u, 22u, 31u, 16);
                    vex_a64_ldp_off(b, 23u, 24u, 31u, 32);
                    vex_a64_ldp_post(b, 19u, 20u, 31u, 48);
                } else if (vex_cstr_eq(objN, "Console") &&
                           (vex_cstr_eq(mN, "eprint") || vex_cstr_eq(mN, "eprintln") ||
                            vex_cstr_eq(mN, "throw"))) {
                    for (u32 ai = 0u; ai < nArgs; ai++) {
                        u32 ar = callArgRegs[ai];
                        u8 ak = (ar < rc) ? st.kinds[ar] : 0u;
                        const char * at = (ar < rc && (*m).regTypes) ? vex_m_name(unit, (*m).regTypes[ar].typeIdx) : "";
                        if (ak == 2u) {
                            vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + ai * 16u, 17u);
                            vex_a64_ldr_x_off(b, 2u, 31u, st.argSlotsOff + ai * 16u + 8u, 17u);
                        } else if (vex_m_bit_width(at) > 0u) {
                            vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + ai * 16u, 17u);
                            vex_a64_movz(b, 1u, (u16) vex_m_bit_width(at), 0u);
                            vex_m_emit_bl_stub(mc, b, 19u);
                            vex_a64_mov_reg(b, 2u, 1u);
                            vex_a64_mov_reg(b, 1u, 0u);
                        } else {
                            vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + ai * 16u, 17u);
                            vex_m_emit_bl_stub(mc, b, 0u);
                            vex_a64_mov_reg(b, 2u, 0u);
                            vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + ai * 16u, 17u);
                        }
                        vex_a64_movz(b, 0u, 2u, 0u);
                        vex_a64_movz(b, 16u, 4u, 0u);
                        vex_a64_svc(b, 0x80u);
                    }
                    if (vex_cstr_eq(mN, "eprintln")) {
                        vex_m_emit_adrp_str(mc, b, 1u, (*mc).nlStrIdx);
                        vex_a64_movz(b, 0u, 2u, 0u);
                        vex_a64_movz(b, 2u, 1u, 0u);
                        vex_a64_movz(b, 16u, 4u, 0u);
                        vex_a64_svc(b, 0x80u);
                    }
                } else if (vex_cstr_eq(objN, "String") && vex_cstr_eq(mN, "equals") && nArgs >= 2u) {
                    vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                    vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 8u, 17u);
                    vex_a64_ldr_x_off(b, 2u, 31u, st.argSlotsOff + 16u, 17u);
                    vex_a64_ldr_x_off(b, 3u, 31u, st.argSlotsOff + 24u, 17u);
                    vex_m_emit_bl_stub(mc, b, 1u);
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "String") && (vex_cstr_eq(mN, "len") || vex_cstr_eq(mN, "length")) && nArgs >= 1u) {
                    if (dst < rc) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + 8u, 17u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "String") && vex_cstr_eq(mN, "size") && nArgs >= 1u) {
                    if (dst < rc) {
                        vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + 8u, 17u);
                        u32 szNullBr = vex_a64_pos(b);
                        vex_a64_cbz(b, 9u, 0);
                        vex_a64_movz(b, 10u, 15u, 0u);
                        vex_a64_and_reg(b, 10u, 9u, 10u);
                        u32 szUnalBr = vex_a64_pos(b);
                        vex_a64_cbnz(b, 10u, 0);
                        vex_a64_sub_imm(b, 10u, 9u, 16u);
                        vex_a64_ldr_x(b, 11u, 10u, 0u);
                        vex_a64_mov_imm64(b, 12u, VEX_STR_BUF_MAGIC);
                        vex_a64_cmp_reg(b, 11u, 12u);
                        u32 szNotOwn = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_NE, 0);
                        vex_a64_ldr_x(b, 0u, 10u, 8u);
                        vex_a64_patch_cbz(b, szNullBr, vex_a64_pos(b));
                        vex_a64_patch_cbz(b, szUnalBr, vex_a64_pos(b));
                        vex_a64_patch_bcond(b, szNotOwn, vex_a64_pos(b));
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "String") && (vex_cstr_eq(mN, "fixed32") || vex_cstr_eq(mN, "fixed64")) && nArgs >= 1u) {
                    u16 fixCap = vex_cstr_eq(mN, "fixed32") ? (u16) 32u : (u16) 64u;
                    vex_a64_movz(b, 0u, fixCap, 0u);
                    vex_m_emit_bl_stub(mc, b, 2u);
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                    vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 8u, 17u);
                    vex_a64_movz(b, 12u, fixCap, 0u);
                    vex_a64_cmp_reg(b, 1u, 12u);
                    u32 noClamp = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_LS, 0);
                    vex_a64_mov_reg(b, 1u, 12u);
                    vex_a64_patch_bcond(b, noClamp, vex_a64_pos(b));
                    u32 srcNull = vex_a64_pos(b);
                    vex_a64_cbz(b, 9u, 0);
                    vex_a64_movz(b, 10u, 0u, 0u);
                    u32 cpLoop = vex_a64_pos(b);
                    vex_a64_cmp_reg(b, 10u, 1u);
                    u32 cpDone = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_HS, 0);
                    vex_a64_ldrb_reg(b, 11u, 9u, 10u);
                    vex_a64_strb_reg(b, 11u, 0u, 10u);
                    vex_a64_add_imm(b, 10u, 10u, 1u);
                    vex_a64_b(b, (i32) cpLoop - (i32) vex_a64_pos(b));
                    vex_a64_patch_cbz(b, srcNull, vex_a64_pos(b));
                    vex_a64_patch_bcond(b, cpDone, vex_a64_pos(b));
                    vex_a64_movz(b, 1u, 0u, 0u);
                    u32 lenLoop = vex_a64_pos(b);
                    vex_a64_cmp_reg(b, 1u, 12u);
                    u32 lenMax = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_HS, 0);
                    vex_a64_ldrb_reg(b, 11u, 0u, 1u);
                    u32 lenNul = vex_a64_pos(b);
                    vex_a64_cbz(b, 11u, 0);
                    vex_a64_add_imm(b, 1u, 1u, 1u);
                    vex_a64_b(b, (i32) lenLoop - (i32) vex_a64_pos(b));
                    vex_a64_patch_bcond(b, lenMax, vex_a64_pos(b));
                    vex_a64_patch_cbz(b, lenNul, vex_a64_pos(b));
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "Paged") && vex_cstr_eq(mN, "_alloc") && nArgs >= 1u) {
                    u32 mkstempSym = vex_m_intern_ext_sym(mc, "mkstemp");
                    u32 unlinkSym = vex_m_intern_ext_sym(mc, "unlink");
                    u32 ftruncSym = vex_m_intern_ext_sym(mc, "ftruncate");
                    u32 mmapSym = vex_m_intern_ext_sym(mc, "mmap");
                    vex_a64_ldr_x_off(b, 10u, 31u, st.argSlotsOff, 17u);
                    vex_m_emit_adrp_data(mc, b, 11u, 112u);
                    vex_a64_add_imm(b, 17u, 11u, 72u);
                    vex_m_emit_spin_lock(b, 17u, 15u, 16u);
                    vex_a64_ldr_x(b, 12u, 11u, 0u);
                    u32 paHasSlot = vex_a64_pos(b);
                    vex_a64_cbnz(b, 12u, 0);
                    vex_m_emit_spin_unlock(b, 17u);
                    u32 paCold = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_a64_patch_cbz(b, paHasSlot, vex_a64_pos(b));
                    vex_a64_sub_imm(b, 12u, 12u, 1u);
                    vex_a64_str_x(b, 12u, 11u, 0u);
                    vex_a64_lsl_imm(b, 13u, 12u, 3u);
                    vex_a64_add_imm(b, 14u, 11u, 8u);
                    vex_a64_add_reg(b, 14u, 14u, 13u);
                    vex_a64_ldr_x(b, 0u, 14u, 0u);
                    vex_a64_str_x(b, 31u, 14u, 0u);
                    vex_m_emit_spin_unlock(b, 17u);
                    vex_a64_mov_imm64(b, 15u, 0x5658504147454431ULL);
                    vex_a64_str_x(b, 15u, 0u, 0u);
                    vex_a64_str_x(b, 31u, 0u, 32u);
                    vex_a64_str_x(b, 31u, 0u, 40u);
                    vex_a64_str_x(b, 10u, 0u, 48u);
                    u32 paDone = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_a64_patch_b(b, paCold, vex_a64_pos(b));
                    vex_a64_sub_sp(b, 64u, 16u);
                    vex_a64_str_x(b, 10u, 31u, 48u);
                    vex_a64_movz(b, 0u, 64u, 0u);
                    vex_m_emit_bl_stub(mc, b, 2u);
                    vex_a64_str_x(b, 0u, 31u, 32u);
                    vex_a64_mov_imm64(b, 9u, 0x7865762f706d742fULL);
                    vex_a64_str_x(b, 9u, 31u, 0u);
                    vex_a64_mov_imm64(b, 9u, 0x585f64656761705fULL);
                    vex_a64_str_x(b, 9u, 31u, 8u);
                    vex_a64_mov_imm64(b, 9u, 0x0000005858585858ULL);
                    vex_a64_str_x(b, 9u, 31u, 16u);
                    vex_a64_mov_sp(b, 0u, 31u);
                    vex_m_emit_bl_extern(mc, b, mkstempSym);
                    vex_a64_str_x(b, 0u, 31u, 40u);
                    vex_a64_mov_sp(b, 0u, 31u);
                    vex_m_emit_bl_extern(mc, b, unlinkSym);
                    vex_a64_ldr_x(b, 0u, 31u, 40u);
                    vex_a64_movz(b, 1u, 16384u, 0u);
                    vex_m_emit_bl_extern(mc, b, ftruncSym);
                    vex_a64_movz(b, 0u, 0u, 0u);
                    vex_a64_mov_imm64(b, 1u, 268435456ULL);
                    vex_a64_movz(b, 2u, 0u, 0u);
                    vex_a64_movz(b, 3u, 0x1002u, 0u);
                    vex_a64_mov_imm64(b, 4u, ~0ULL);
                    vex_a64_movz(b, 5u, 0u, 0u);
                    vex_m_emit_bl_extern(mc, b, mmapSym);
                    vex_a64_str_x(b, 0u, 31u, 56u);
                    vex_a64_movz(b, 1u, 16384u, 0u);
                    vex_a64_movz(b, 2u, 3u, 0u);
                    vex_a64_movz(b, 3u, 0x11u, 0u);
                    vex_a64_ldr_x(b, 4u, 31u, 40u);
                    vex_a64_movz(b, 5u, 0u, 0u);
                    vex_m_emit_bl_extern(mc, b, mmapSym);
                    vex_a64_ldr_x(b, 9u, 31u, 32u);
                    vex_a64_mov_imm64(b, 10u, 0x5658504147454431ULL);
                    vex_a64_str_x(b, 10u, 9u, 0u);
                    vex_a64_ldr_x(b, 10u, 31u, 40u);
                    vex_a64_str_x(b, 10u, 9u, 8u);
                    vex_a64_str_x(b, 0u, 9u, 16u);
                    vex_a64_movz(b, 10u, 16384u, 0u);
                    vex_a64_str_x(b, 10u, 9u, 24u);
                    vex_a64_str_x(b, 31u, 9u, 32u);
                    vex_a64_str_x(b, 31u, 9u, 40u);
                    vex_a64_ldr_x(b, 10u, 31u, 48u);
                    vex_a64_str_x(b, 10u, 9u, 48u);
                    vex_a64_mov_imm64(b, 10u, 268435456ULL);
                    vex_a64_str_x(b, 10u, 9u, 56u);
                    vex_a64_mov_reg(b, 0u, 9u);
                    vex_a64_add_sp(b, 64u, 16u);
                    vex_a64_patch_b(b, paDone, vex_a64_pos(b));
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Paged") && vex_cstr_eq(mN, "_writeSlice") && nArgs >= 2u) {
                    u32 memcpySym = vex_m_intern_ext_sym(mc, "memcpy");
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                    u32 wsNull = vex_a64_pos(b);
                    vex_a64_cbz(b, 9u, 0);
                    vex_a64_ldr_x_off(b, 10u, 31u, st.argSlotsOff + 16u, 17u);
                    vex_a64_ldr_x_off(b, 11u, 31u, st.argSlotsOff + 24u, 17u);
                    vex_a64_ldr_x(b, 12u, 9u, 48u);
                    vex_a64_mul(b, 13u, 11u, 12u);
                    vex_a64_sub_sp(b, 48u, 16u);
                    vex_a64_str_x(b, 9u, 31u, 0u);
                    vex_a64_str_x(b, 10u, 31u, 8u);
                    vex_a64_str_x(b, 11u, 31u, 16u);
                    vex_a64_str_x(b, 13u, 31u, 24u);
                    vex_m_emit_paged_ensure(mc, b);
                    vex_a64_ldr_x(b, 9u, 31u, 0u);
                    vex_a64_ldr_x(b, 0u, 9u, 16u);
                    vex_a64_ldr_x(b, 1u, 31u, 8u);
                    vex_a64_ldr_x(b, 2u, 31u, 24u);
                    u32 wsZero = vex_a64_pos(b);
                    vex_a64_cbz(b, 2u, 0);
                    vex_m_emit_bl_extern(mc, b, memcpySym);
                    vex_a64_patch_cbz(b, wsZero, vex_a64_pos(b));
                    vex_a64_ldr_x(b, 9u, 31u, 0u);
                    vex_a64_ldr_x(b, 11u, 31u, 16u);
                    vex_a64_ldr_x(b, 13u, 31u, 24u);
                    vex_a64_str_x(b, 13u, 9u, 32u);
                    vex_a64_str_x(b, 11u, 9u, 40u);
                    vex_a64_add_sp(b, 48u, 16u);
                    vex_a64_patch_cbz(b, wsNull, vex_a64_pos(b));
                } else if (vex_cstr_eq(objN, "Paged") && vex_cstr_eq(mN, "append") && nArgs >= 2u) {
                    u32 memcpySym = vex_m_intern_ext_sym(mc, "memcpy");
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                    vex_a64_movz(b, 0u, 0u, 0u);
                    u32 apNull = vex_a64_pos(b);
                    vex_a64_cbz(b, 9u, 0);
                    vex_a64_ldr_x(b, 0u, 9u, 40u);
                    vex_a64_ldr_x_off(b, 10u, 31u, st.argSlotsOff + 16u, 17u);
                    vex_a64_ldr_x_off(b, 11u, 31u, st.argSlotsOff + 24u, 17u);
                    u32 apZero = vex_a64_pos(b);
                    vex_a64_cbz(b, 11u, 0);
                    vex_a64_ldr_x(b, 12u, 9u, 48u);
                    vex_a64_mul(b, 14u, 11u, 12u);
                    vex_a64_ldr_x(b, 15u, 9u, 32u);
                    vex_a64_add_reg(b, 13u, 15u, 14u);
                    vex_a64_sub_sp(b, 64u, 16u);
                    vex_a64_str_x(b, 9u, 31u, 0u);
                    vex_a64_str_x(b, 10u, 31u, 8u);
                    vex_a64_str_x(b, 11u, 31u, 16u);
                    vex_a64_str_x(b, 14u, 31u, 24u);
                    vex_a64_str_x(b, 15u, 31u, 48u);
                    vex_a64_str_x(b, 0u, 31u, 56u);
                    vex_m_emit_paged_ensure(mc, b);
                    vex_a64_ldr_x(b, 9u, 31u, 0u);
                    vex_a64_ldr_x(b, 0u, 9u, 16u);
                    vex_a64_ldr_x(b, 15u, 31u, 48u);
                    vex_a64_add_reg(b, 0u, 0u, 15u);
                    vex_a64_ldr_x(b, 1u, 31u, 8u);
                    vex_a64_ldr_x(b, 2u, 31u, 24u);
                    vex_m_emit_bl_extern(mc, b, memcpySym);
                    vex_a64_ldr_x(b, 9u, 31u, 0u);
                    vex_a64_ldr_x(b, 15u, 31u, 48u);
                    vex_a64_ldr_x(b, 14u, 31u, 24u);
                    vex_a64_add_reg(b, 15u, 15u, 14u);
                    vex_a64_str_x(b, 15u, 9u, 32u);
                    vex_a64_ldr_x(b, 0u, 31u, 56u);
                    vex_a64_ldr_x(b, 11u, 31u, 16u);
                    vex_a64_add_reg(b, 11u, 0u, 11u);
                    vex_a64_str_x(b, 11u, 9u, 40u);
                    vex_a64_add_sp(b, 64u, 16u);
                    vex_a64_patch_cbz(b, apNull, vex_a64_pos(b));
                    vex_a64_patch_cbz(b, apZero, vex_a64_pos(b));
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Paged") && vex_cstr_eq(mN, "_readSlice") && nArgs >= 1u) {
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                    vex_a64_movz(b, 0u, 0u, 0u);
                    vex_a64_movz(b, 1u, 0u, 0u);
                    u32 rsNull = vex_a64_pos(b);
                    vex_a64_cbz(b, 9u, 0);
                    vex_a64_ldr_x(b, 0u, 9u, 16u);
                    vex_a64_ldr_x(b, 1u, 9u, 40u);
                    vex_a64_patch_cbz(b, rsNull, vex_a64_pos(b));
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "Paged") && vex_cstr_eq(mN, "evict") && nArgs >= 1u) {
                    u32 msyncSym = vex_m_intern_ext_sym(mc, "msync");
                    u32 madvSym = vex_m_intern_ext_sym(mc, "madvise");
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                    u32 evNull = vex_a64_pos(b);
                    vex_a64_cbz(b, 9u, 0);
                    vex_a64_sub_sp(b, 16u, 16u);
                    vex_a64_str_x(b, 9u, 31u, 0u);
                    vex_a64_ldr_x(b, 0u, 9u, 16u);
                    vex_a64_ldr_x(b, 1u, 9u, 24u);
                    vex_a64_movz(b, 2u, 18u, 0u);
                    vex_m_emit_bl_extern(mc, b, msyncSym);
                    vex_a64_ldr_x(b, 9u, 31u, 0u);
                    vex_a64_ldr_x(b, 0u, 9u, 16u);
                    vex_a64_ldr_x(b, 1u, 9u, 24u);
                    vex_a64_movz(b, 2u, 4u, 0u);
                    vex_m_emit_bl_extern(mc, b, madvSym);
                    vex_a64_add_sp(b, 16u, 16u);
                    vex_a64_patch_cbz(b, evNull, vex_a64_pos(b));
                } else if (vex_cstr_eq(objN, "Paged") && vex_cstr_eq(mN, "sync") && nArgs >= 1u) {
                    u32 msyncSym = vex_m_intern_ext_sym(mc, "msync");
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                    u32 syNull = vex_a64_pos(b);
                    vex_a64_cbz(b, 9u, 0);
                    vex_a64_ldr_x(b, 0u, 9u, 16u);
                    vex_a64_ldr_x(b, 1u, 9u, 24u);
                    vex_a64_movz(b, 2u, 16u, 0u);
                    vex_m_emit_bl_extern(mc, b, msyncSym);
                    vex_a64_patch_cbz(b, syNull, vex_a64_pos(b));
                } else if (vex_cstr_eq(objN, "Paged") && vex_cstr_eq(mN, "isAlive") && nArgs >= 1u) {
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                    vex_a64_movz(b, 0u, 0u, 0u);
                    u32 alNull = vex_a64_pos(b);
                    vex_a64_cbz(b, 9u, 0);
                    vex_a64_ldr_x(b, 10u, 9u, 0u);
                    u32 alNoMagic = vex_a64_pos(b);
                    vex_a64_cbz(b, 10u, 0);
                    vex_a64_ldr_x(b, 10u, 9u, 16u);
                    u32 alNoMap = vex_a64_pos(b);
                    vex_a64_cbz(b, 10u, 0);
                    vex_a64_movz(b, 0u, 1u, 0u);
                    vex_a64_patch_cbz(b, alNull, vex_a64_pos(b));
                    vex_a64_patch_cbz(b, alNoMagic, vex_a64_pos(b));
                    vex_a64_patch_cbz(b, alNoMap, vex_a64_pos(b));
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Paged") && vex_cstr_eq(mN, "byteSize") && nArgs >= 1u) {
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                    vex_a64_movz(b, 0u, 0u, 0u);
                    u32 bsNull = vex_a64_pos(b);
                    vex_a64_cbz(b, 9u, 0);
                    vex_a64_ldr_x(b, 0u, 9u, 32u);
                    vex_a64_patch_cbz(b, bsNull, vex_a64_pos(b));
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Paged") && vex_cstr_eq(mN, "clearCache")) {
                    u32 munmapSym = vex_m_intern_ext_sym(mc, "munmap");
                    u32 closeSym = vex_m_intern_ext_sym(mc, "close");
                    vex_a64_sub_sp(b, 16u, 16u);
                    u32 ccLoop = vex_a64_pos(b);
                    vex_m_emit_adrp_data(mc, b, 10u, 112u);
                    vex_a64_add_imm(b, 17u, 10u, 72u);
                    vex_m_emit_spin_lock(b, 17u, 15u, 16u);
                    vex_a64_ldr_x(b, 11u, 10u, 0u);
                    u32 ccHasSlot = vex_a64_pos(b);
                    vex_a64_cbnz(b, 11u, 0);
                    vex_m_emit_spin_unlock(b, 17u);
                    u32 ccDone = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_a64_patch_cbz(b, ccHasSlot, vex_a64_pos(b));
                    vex_a64_sub_imm(b, 11u, 11u, 1u);
                    vex_a64_str_x(b, 11u, 10u, 0u);
                    vex_a64_lsl_imm(b, 12u, 11u, 3u);
                    vex_a64_add_imm(b, 13u, 10u, 8u);
                    vex_a64_add_reg(b, 13u, 13u, 12u);
                    vex_a64_ldr_x(b, 9u, 13u, 0u);
                    vex_a64_str_x(b, 31u, 13u, 0u);
                    vex_m_emit_spin_unlock(b, 17u);
                    vex_a64_cbz(b, 9u, (i32) ccLoop - (i32) vex_a64_pos(b));
                    vex_a64_str_x(b, 9u, 31u, 0u);
                    vex_a64_ldr_x(b, 0u, 9u, 16u);
                    vex_a64_ldr_x(b, 1u, 9u, 56u);
                    u32 ccNoMap = vex_a64_pos(b);
                    vex_a64_cbz(b, 0u, 0);
                    vex_m_emit_bl_extern(mc, b, munmapSym);
                    vex_a64_patch_cbz(b, ccNoMap, vex_a64_pos(b));
                    vex_a64_ldr_x(b, 9u, 31u, 0u);
                    vex_a64_ldr_x(b, 0u, 9u, 8u);
                    vex_a64_cmp_imm(b, 0u, 0u);
                    u32 ccNoFd = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_LT, 0);
                    vex_m_emit_bl_extern(mc, b, closeSym);
                    vex_a64_patch_bcond(b, ccNoFd, vex_a64_pos(b));
                    vex_a64_ldr_x(b, 0u, 31u, 0u);
                    vex_a64_str_x(b, 31u, 0u, 0u);
                    vex_a64_str_x(b, 31u, 0u, 16u);
                    vex_m_emit_bl_stub(mc, b, 3u);
                    vex_a64_b(b, (i32) ccLoop - (i32) vex_a64_pos(b));
                    vex_a64_patch_b(b, ccDone, vex_a64_pos(b));
                    vex_a64_add_sp(b, 16u, 16u);
                } else if (vex_cstr_eq(objN, "String") && vex_cstr_eq(mN, "buffer") && nArgs >= 1u) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    vex_a64_movz(b, 1u, 0u, 0u);
                    vex_a64_ldr_x_off(b, 2u, 31u, st.argSlotsOff, 17u);
                    vex_m_emit_bl_stub(mc, b, 17u);
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "String") && vex_cstr_eq(mN, "reserve") && nArgs >= 2u) {
                    vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                    vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 8u, 17u);
                    vex_a64_ldr_x_off(b, 2u, 31u, st.argSlotsOff + 16u, 17u);
                    vex_m_emit_bl_stub(mc, b, 17u);
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "String") && (vex_cstr_eq(mN, "append") || vex_cstr_eq(mN, "appendChars")) && nArgs >= 2u) {
                    vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                    vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 8u, 17u);
                    vex_a64_ldr_x_off(b, 2u, 31u, st.argSlotsOff + 16u, 17u);
                    vex_a64_ldr_x_off(b, 3u, 31u, st.argSlotsOff + 24u, 17u);
                    vex_m_emit_bl_stub(mc, b, 16u);
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "String") && vex_cstr_eq(mN, "appendChar") && nArgs >= 2u) {
                    vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                    vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 8u, 17u);
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + 16u, 17u);
                    vex_a64_sub_sp(b, 16u, 16u);
                    vex_a64_strb(b, 9u, 31u, 0u);
                    vex_a64_mov_sp(b, 2u, 31u);
                    vex_a64_movz(b, 3u, 1u, 0u);
                    vex_m_emit_bl_stub(mc, b, 16u);
                    vex_a64_add_sp(b, 16u, 16u);
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "String") && (vex_cstr_eq(mN, "appendI64") || vex_cstr_eq(mN, "appendU64")) && nArgs >= 2u) {
                    u32 fmtStub = vex_cstr_eq(mN, "appendI64") ? 15u : 14u;
                    vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + 16u, 17u);
                    vex_m_emit_bl_stub(mc, b, fmtStub);
                    vex_a64_mov_reg(b, 2u, 0u);
                    vex_a64_mov_reg(b, 3u, 1u);
                    vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                    vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 8u, 17u);
                    vex_a64_sub_sp(b, 32u, 16u);
                    vex_a64_str_x(b, 2u, 31u, 0u);
                    vex_m_emit_bl_stub(mc, b, 16u);
                    vex_a64_stp_off(b, 0u, 1u, 31u, 16);
                    vex_a64_ldr_x(b, 0u, 31u, 0u);
                    vex_m_emit_bl_stub(mc, b, 3u);
                    vex_a64_ldp_off(b, 0u, 1u, 31u, 16);
                    vex_a64_add_sp(b, 32u, 16u);
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "String") && vex_cstr_eq(mN, "clear") && nArgs >= 1u) {
                    vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                    vex_a64_movz(b, 1u, 0u, 0u);
                    u32 clNullBr = vex_a64_pos(b);
                    vex_a64_cbz(b, 0u, 0);
                    vex_a64_movz(b, 9u, 15u, 0u);
                    vex_a64_and_reg(b, 9u, 0u, 9u);
                    u32 clUnalBr = vex_a64_pos(b);
                    vex_a64_cbnz(b, 9u, 0);
                    vex_a64_sub_imm(b, 9u, 0u, 16u);
                    vex_a64_ldr_x(b, 10u, 9u, 0u);
                    vex_a64_mov_imm64(b, 11u, VEX_STR_BUF_MAGIC);
                    vex_a64_cmp_reg(b, 10u, 11u);
                    u32 clNotOwn = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_NE, 0);
                    vex_a64_strb(b, 31u, 0u, 0u);
                    u32 clDoneBr = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_a64_patch_cbz(b, clNullBr, vex_a64_pos(b));
                    vex_a64_patch_cbz(b, clUnalBr, vex_a64_pos(b));
                    vex_a64_patch_bcond(b, clNotOwn, vex_a64_pos(b));
                    vex_a64_movz(b, 0u, 0u, 0u);
                    vex_a64_patch_b(b, clDoneBr, vex_a64_pos(b));
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "String") && vex_cstr_eq(mN, "splitLine") && nArgs >= 1u) {
                    vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                    vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 8u, 17u);
                    vex_m_emit_bl_stub(mc, b, 13u);
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "UTF8") && vex_cstr_eq(mN, "toString") && nArgs >= 1u) {
                    if (dst < rc) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + 8u, 17u);
                        vex_a64_add_imm(b, 0u, 0u, 17u);
                        vex_m_emit_bl_stub(mc, b, 2u);
                        vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                        vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 8u, 17u);
                        vex_a64_mov_imm64(b, 11u, VEX_STR_BUF_MAGIC);
                        vex_a64_str_x(b, 11u, 0u, 0u);
                        vex_a64_str_x(b, 1u, 0u, 8u);
                        vex_a64_add_imm(b, 0u, 0u, 16u);
                        vex_a64_movz(b, 10u, 0u, 0u);
                        u32 cpLoop = vex_a64_pos(b);
                        vex_a64_cmp_reg(b, 10u, 1u);
                        u32 cpDone = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_HS, 0);
                        vex_a64_ldrb_reg(b, 11u, 9u, 10u);
                        vex_a64_strb_reg(b, 11u, 0u, 10u);
                        vex_a64_add_imm(b, 10u, 10u, 1u);
                        vex_a64_b(b, (i32) cpLoop - (i32) vex_a64_pos(b));
                        vex_a64_patch_bcond(b, cpDone, vex_a64_pos(b));
                        vex_a64_strb_reg(b, 31u, 0u, 1u);
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "UTF8") && vex_cstr_eq(mN, "fromString") && nArgs >= 1u) {
                    if (dst < rc) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + 8u, 17u);
                        vex_a64_add_imm(b, 0u, 0u, 1u);
                        vex_m_emit_bl_stub(mc, b, 2u);
                        vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                        vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 8u, 17u);
                        vex_a64_movz(b, 10u, 0u, 0u);
                        u32 cpLoop = vex_a64_pos(b);
                        vex_a64_cmp_reg(b, 10u, 1u);
                        u32 cpDone = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_HS, 0);
                        vex_a64_ldrb_reg(b, 11u, 9u, 10u);
                        vex_a64_strb_reg(b, 11u, 0u, 10u);
                        vex_a64_add_imm(b, 10u, 10u, 1u);
                        vex_a64_b(b, (i32) cpLoop - (i32) vex_a64_pos(b));
                        vex_a64_patch_bcond(b, cpDone, vex_a64_pos(b));
                        vex_a64_strb_reg(b, 31u, 0u, 1u);
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "Console") && vex_cstr_eq(mN, "arguments")) {
                    if (nArgs == 1u && callArgRegs[0] < rc && st.kinds[callArgRegs[0]] == 4u) {
                        if (dst < rc) {
                            vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                            vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 8u, 17u);
                            vex_m_store_pair_x0_x1(b, &st, dst);
                        }
                    } else if (nArgs > 0u) {
                        vex_a64_mov_imm64(b, 0u, (u64) nArgs * 16u);
                        vex_m_emit_bl_stub(mc, b, 2u);
                        vex_a64_mov_reg(b, 9u, 0u);
                        for (u32 ai = 0u; ai < nArgs; ai++) {
                            vex_a64_ldr_x_off(b, 10u, 31u, st.argSlotsOff + ai * 16u, 17u);
                            vex_a64_ldr_x_off(b, 11u, 31u, st.argSlotsOff + ai * 16u + 8u, 17u);
                            vex_a64_stp_off(b, 10u, 11u, 9u, (i32) (ai * 16u));
                        }
                        if (dst < rc) {
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], 9u);
                            vex_a64_mov_imm64(b, 10u, (u64) nArgs);
                            if (st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                                vex_m_store_sv(b, &st, st.vregToSvHi[dst], 10u);
                            }
                        }
                    } else if (dst < rc) {
                        vex_a64_movz(b, 0u, 0u, 0u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                        if (st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                            vex_m_store_sv(b, &st, st.vregToSvHi[dst], 0u);
                        }
                    }
                } else if (vex_cstr_eq(objN, "Console") && vex_cstr_eq(mN, "flush")) {
                } else if (vex_cstr_eq(objN, "Console") && vex_cstr_eq(mN, "isTty")) {
                    vex_a64_sub_sp(b, 80u, 16u);
                    vex_a64_movz(b, 0u, 1u, 0u);
                    vex_a64_mov_imm64(b, 1u, 0x40487413ULL);
                    vex_a64_mov_sp(b, 2u, 31u);
                    vex_a64_movz(b, 16u, 54u, 0u);
                    vex_a64_svc(b, 0x80u);
                    vex_a64_cset(b, 0u, VEX_A64_LO);
                    vex_a64_add_sp(b, 80u, 16u);
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "String") && vex_cstr_eq(mN, "parse")) {
                    if (nArgs == 0u) {
                        u32 sidx = vex_m_intern_str(mc, "");
                        vex_m_emit_adrp_str(mc, b, 0u, sidx);
                        vex_a64_movz(b, 1u, 0u, 0u);
                    } else {
                        u32 a0 = callArgRegs[0];
                        u8 k0 = (a0 < rc) ? st.kinds[a0] : 1u;
                        const char * t0 = (a0 < rc && (*m).regTypes) ? vex_m_name(unit, (*m).regTypes[a0].typeIdx) : "";
                        if (k0 == 2u) {
                            vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                            vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 8u, 17u);
                        } else if (vex_m_bit_width(t0) > 0u) {
                            vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                            vex_a64_movz(b, 1u, (u16) vex_m_bit_width(t0), 0u);
                            vex_m_emit_bl_stub(mc, b, 19u);
                        } else if (vex_cstr_eq(t0, "bool")) {
                            vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                            u32 fBr = vex_a64_pos(b);
                            vex_a64_cbz(b, 9u, 0);
                            vex_m_emit_adrp_str(mc, b, 0u, (*mc).trueStrIdx);
                            vex_a64_movz(b, 1u, 4u, 0u);
                            u32 doneBr = vex_a64_pos(b);
                            vex_a64_b(b, 0);
                            vex_a64_patch_cbz(b, fBr, vex_a64_pos(b));
                            vex_m_emit_adrp_str(mc, b, 0u, (*mc).falseStrIdx);
                            vex_a64_movz(b, 1u, 5u, 0u);
                            vex_a64_patch_b(b, doneBr, vex_a64_pos(b));
                        } else if (k0 == 3u) {
                            vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                            vex_a64_fmov_d_x(b, 0u, 0u);
                            vex_a64_fcvtzs_x_d(b, 0u, 0u);
                            vex_m_emit_bl_stub(mc, b, 15u);
                        } else if (k0 == 0u) {
                            vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                            vex_m_emit_bl_stub(mc, b, 15u);
                        } else {
                            vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                            vex_m_emit_bl_stub(mc, b, 14u);
                        }
                    }
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "Object") && vex_cstr_eq(mN, "isNull")) {
                    if (nArgs == 0u) {
                        vex_a64_movz(b, 0u, 1u, 0u);
                    } else {
                        u32 a0 = callArgRegs[0];
                        u8 k0 = (a0 < rc) ? st.kinds[a0] : 0u;
                        vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                        vex_a64_cmp_imm(b, 9u, 0u);
                        vex_a64_cset(b, 0u, VEX_A64_EQ);
                        if (k0 == 5u) {
                            vex_a64_ldr_x_off(b, 10u, 31u, st.argSlotsOff + 8u, 17u);
                            vex_a64_cmp_imm(b, 10u, 0u);
                            vex_a64_cset(b, 11u, VEX_A64_EQ);
                            vex_a64_orr_reg(b, 0u, 0u, 11u);
                        }
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "F64") && (vex_cstr_eq(mN, "toBits") || vex_cstr_eq(mN, "fromBits"))) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "F32") && vex_cstr_eq(mN, "toBits")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        vex_a64_fmov_d_x(b, 0u, 0u);
                        vex_a64_fcvt_s_d(b, 0u, 0u);
                        vex_a64_fmov_w_s(b, 0u, 0u);
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "F32") && vex_cstr_eq(mN, "fromBits")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        vex_a64_fmov_s_w(b, 0u, 0u);
                        vex_a64_fcvt_d_s(b, 0u, 0u);
                        vex_a64_fmov_x_d(b, 0u, 0u);
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Array") && vex_cstr_eq(mN, "copy")) {
                    if (nArgs >= 1u) {
                        u32 a0 = callArgRegs[0];
                        bytes esz = vex_m_elem_size_for_reg(unit, m, a0, 0u);
                        vex_a64_ldr_x_off(b, 10u, 31u, st.argSlotsOff + 8u, 17u);
                        vex_a64_mov_imm64(b, 11u, (u64) esz);
                        vex_a64_mul(b, 0u, 10u, 11u);
                        vex_m_emit_bl_stub(mc, b, 2u);
                        vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                        vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 8u, 17u);
                        vex_a64_mov_imm64(b, 11u, (u64) esz);
                        vex_a64_mul(b, 11u, 1u, 11u);
                        vex_a64_movz(b, 12u, 0u, 0u);
                        u32 cpLoop = vex_a64_pos(b);
                        vex_a64_cmp_reg(b, 12u, 11u);
                        u32 cpDone = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_HS, 0);
                        vex_a64_ldrb_reg(b, 13u, 9u, 12u);
                        vex_a64_strb_reg(b, 13u, 0u, 12u);
                        vex_a64_add_imm(b, 12u, 12u, 1u);
                        vex_a64_b(b, (i32) cpLoop - (i32) vex_a64_pos(b));
                        vex_a64_patch_bcond(b, cpDone, vex_a64_pos(b));
                    } else {
                        vex_a64_movz(b, 0u, 0u, 0u);
                        vex_a64_movz(b, 1u, 0u, 0u);
                    }
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "Object") && vex_cstr_eq(mN, "requireNotNull")) {
                    if (nArgs >= 1u) {
                        u32 a0 = callArgRegs[0];
                        u8 k0 = (a0 < rc) ? st.kinds[a0] : 0u;
                        if (k0 == 5u) {
                            vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + 8u, 17u);
                        } else {
                            vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                        }
                        vex_m_emit_trap_if_zero(b, &st, 9u);
                    }
                } else if (vex_cstr_eq(objN, "Object") && vex_cstr_eq(mN, "isAlive")) {
                    if (nArgs == 0u) {
                        vex_a64_movz(b, 0u, 0u, 0u);
                    } else {
                        u32 a0 = callArgRegs[0];
                        u8 k0 = (a0 < rc) ? st.kinds[a0] : 0u;
                        vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                        vex_a64_cmp_imm(b, 9u, 0u);
                        vex_a64_cset(b, 0u, VEX_A64_NE);
                        if (k0 == 5u) {
                            vex_a64_ldr_x_off(b, 10u, 31u, st.argSlotsOff + 8u, 17u);
                            vex_a64_cmp_imm(b, 10u, 0u);
                            vex_a64_cset(b, 11u, VEX_A64_NE);
                            vex_a64_and_reg(b, 0u, 0u, 11u);
                        }
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Object") && vex_cstr_eq(mN, "id")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Object") && vex_cstr_eq(mN, "address")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 1u) {
                        u32 a0 = callArgRegs[0];
                        u8 k0 = (a0 < rc) ? st.kinds[a0] : 0u;
                        if (k0 == 5u) {
                            vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                            vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + 8u, 17u);
                            u32 liveBr = vex_a64_pos(b);
                            vex_a64_cbnz(b, 9u, 0);
                            vex_a64_movz(b, 0u, 0u, 0u);
                            vex_a64_patch_cbz(b, liveBr, vex_a64_pos(b));
                        } else if (k0 == 2u || k0 == 4u) {
                            vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        } else {
                            u32 slotOff = st.argSlotsOff;
                            if (a0 < rc && st.vregToSvLo[a0] != 0xFFFFFFFFu &&
                                st.svs[st.vregToSvLo[a0]].physReg < 0) {
                                slotOff = (u32) st.svs[st.vregToSvLo[a0]].spillOff;
                            }
                            vex_a64_add_imm(b, 0u, 31u, 0u);
                            vex_a64_mov_imm64(b, 17u, (u64) slotOff);
                            vex_a64_add_reg(b, 0u, 0u, 17u);
                        }
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Object") && vex_cstr_eq(mN, "size")) {
                    vex_a64_movz(b, 0u, 8u, 0u);
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Object") && vex_cstr_eq(mN, "equals")) {
                    if (nArgs < 2u) {
                        vex_a64_movz(b, 0u, 0u, 0u);
                    } else {
                        u32 a0 = callArgRegs[0];
                        u8 k0 = (a0 < rc) ? st.kinds[a0] : 0u;
                        if (k0 == 2u) {
                            vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                            vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 8u, 17u);
                            vex_a64_ldr_x_off(b, 2u, 31u, st.argSlotsOff + 16u, 17u);
                            vex_a64_ldr_x_off(b, 3u, 31u, st.argSlotsOff + 24u, 17u);
                            vex_m_emit_bl_stub(mc, b, 1u);
                        } else if (vex_m_is_pair_kind(k0)) {
                            vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                            vex_a64_ldr_x_off(b, 10u, 31u, st.argSlotsOff + 16u, 17u);
                            vex_a64_cmp_reg(b, 9u, 10u);
                            vex_a64_cset(b, 0u, VEX_A64_EQ);
                            vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + 8u, 17u);
                            vex_a64_ldr_x_off(b, 10u, 31u, st.argSlotsOff + 24u, 17u);
                            vex_a64_cmp_reg(b, 9u, 10u);
                            vex_a64_cset(b, 11u, VEX_A64_EQ);
                            vex_a64_and_reg(b, 0u, 0u, 11u);
                        } else {
                            vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                            vex_a64_ldr_x_off(b, 10u, 31u, st.argSlotsOff + 16u, 17u);
                            vex_a64_cmp_reg(b, 9u, 10u);
                            vex_a64_cset(b, 0u, VEX_A64_EQ);
                        }
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Object") && vex_cstr_eq(mN, "hash")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 1u) {
                        u32 a0 = callArgRegs[0];
                        u8 k0 = (a0 < rc) ? st.kinds[a0] : 0u;
                        if (k0 == 2u) {
                            vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                            vex_a64_ldr_x_off(b, 10u, 31u, st.argSlotsOff + 8u, 17u);
                            vex_a64_mov_imm64(b, 0u, 14695981039346656037ULL);
                            vex_a64_mov_imm64(b, 13u, 1099511628211ULL);
                            u32 nullStrBr = vex_a64_pos(b);
                            vex_a64_cbz(b, 9u, 0);
                            vex_a64_movz(b, 11u, 0u, 0u);
                            u32 hLoop = vex_a64_pos(b);
                            vex_a64_cmp_reg(b, 11u, 10u);
                            u32 hDone = vex_a64_pos(b);
                            vex_a64_b_cond(b, VEX_A64_HS, 0);
                            vex_a64_ldrb_reg(b, 12u, 9u, 11u);
                            vex_a64_eor_reg(b, 0u, 0u, 12u);
                            vex_a64_mul(b, 0u, 0u, 13u);
                            vex_a64_add_imm(b, 11u, 11u, 1u);
                            vex_a64_b(b, (i32) hLoop - (i32) vex_a64_pos(b));
                            u32 hEnd = vex_a64_pos(b);
                            vex_a64_patch_cbz(b, nullStrBr, hEnd);
                            vex_a64_patch_bcond(b, hDone, hEnd);
                        } else {
                            vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                            if (vex_m_is_pair_kind(k0)) {
                                vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + 8u, 17u);
                                vex_a64_mov_imm64(b, 10u, 0x9e3779b97f4a7c15ULL);
                                vex_a64_mul(b, 9u, 9u, 10u);
                                vex_a64_eor_reg(b, 0u, 0u, 9u);
                            }
                            vex_a64_lsr_imm(b, 9u, 0u, 33u);
                            vex_a64_eor_reg(b, 0u, 0u, 9u);
                            vex_a64_mov_imm64(b, 10u, 0xff51afd7ed558ccdULL);
                            vex_a64_mul(b, 0u, 0u, 10u);
                            vex_a64_lsr_imm(b, 9u, 0u, 33u);
                            vex_a64_eor_reg(b, 0u, 0u, 9u);
                        }
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Class") && vex_cstr_eq(mN, "of")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    vex_a64_movz(b, 1u, 0u, 0u);
                    if (nArgs >= 1u) {
                        u32 a0 = callArgRegs[0];
                        if (a0 < rc && vex_m_is_pair_kind(st.kinds[a0])) {
                            vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        } else if (a0 < rc && (*m).regTypes) {
                            const char *tn = vex_m_name(unit, (*m).regTypes[a0].typeIdx);
                            if (tn && tn[0] != '\0') {
                                vex_a64_mov_imm64(b, 0u, vex_m_coexist_type_tag(tn));
                            } else {
                                vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                            }
                        } else {
                            vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        }
                        vex_a64_stp_pre(b, 19u, 20u, 31u, -16);
                        vex_a64_mov_reg(b, 19u, 0u);
                        vex_m_emit_bl_stub(mc, b, 20u);
                        vex_a64_mov_reg(b, 1u, 0u);
                        vex_a64_mov_reg(b, 0u, 19u);
                        vex_a64_ldp_post(b, 19u, 20u, 31u, 16);
                    }
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "Class") && vex_cstr_eq(mN, "name")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    vex_a64_movz(b, 1u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + 8u, 17u);
                        u32 nullBr = vex_a64_pos(b);
                        vex_a64_cbz(b, 9u, 0);
                        vex_a64_ldr_w(b, 10u, 9u, 24u);
                        vex_a64_ldr_w(b, 1u, 9u, 28u);
                        vex_m_emit_adrp_str(mc, b, 11u, 0u);
                        vex_a64_add_reg(b, 0u, 11u, 10u);
                        vex_a64_patch_cbz(b, nullBr, vex_a64_pos(b));
                    }
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "Class") && vex_cstr_eq(mN, "size")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + 8u, 17u);
                        u32 nullBr = vex_a64_pos(b);
                        vex_a64_cbz(b, 9u, 0);
                        vex_a64_ldr_x(b, 0u, 9u, 8u);
                        vex_a64_patch_cbz(b, nullBr, vex_a64_pos(b));
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Class") && vex_cstr_eq(mN, "isInstance")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 2u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 16u, 17u);
                        vex_m_emit_bl_stub(mc, b, 21u);
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Class") && vex_cstr_eq(mN, "equals")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 2u) {
                        vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                        vex_a64_ldr_x_off(b, 10u, 31u, st.argSlotsOff + 8u, 17u);
                        vex_a64_ldr_x_off(b, 11u, 31u, st.argSlotsOff + 16u, 17u);
                        vex_a64_ldr_x_off(b, 12u, 31u, st.argSlotsOff + 24u, 17u);
                        vex_a64_cmp_reg(b, 9u, 11u);
                        u32 neLoBr = vex_a64_pos(b);
                        vex_a64_b_cond(b, VEX_A64_NE, 0);
                        vex_a64_cmp_reg(b, 10u, 12u);
                        vex_a64_cset(b, 0u, VEX_A64_EQ);
                        vex_a64_patch_bcond(b, neLoBr, vex_a64_pos(b));
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Class") && vex_cstr_eq(mN, "fields")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    vex_a64_movz(b, 1u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + 8u, 17u);
                        vex_m_emit_bl_stub(mc, b, 22u);
                    }
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "Class") && vex_cstr_eq(mN, "functions")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    vex_a64_movz(b, 1u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + 8u, 17u);
                        vex_a64_movz(b, 1u, 40u, 0u);
                        vex_m_emit_bl_stub(mc, b, 23u);
                    }
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "Class") && vex_cstr_eq(mN, "interfaces")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    vex_a64_movz(b, 1u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + 8u, 17u);
                        vex_a64_movz(b, 1u, 48u, 0u);
                        vex_m_emit_bl_stub(mc, b, 23u);
                    }
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "Field") && vex_cstr_eq(mN, "name")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    vex_a64_movz(b, 1u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + 8u, 17u);
                        u32 nullBr = vex_a64_pos(b);
                        vex_a64_cbz(b, 9u, 0);
                        vex_a64_ldr_x(b, 0u, 9u, 0u);
                        vex_a64_ldr_x(b, 1u, 9u, 8u);
                        vex_a64_patch_cbz(b, nullBr, vex_a64_pos(b));
                    }
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "Field") && vex_cstr_eq(mN, "type")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    vex_a64_movz(b, 1u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + 8u, 17u);
                        u32 nullBr = vex_a64_pos(b);
                        vex_a64_cbz(b, 9u, 0);
                        vex_a64_ldr_x(b, 0u, 9u, 16u);
                        vex_a64_ldr_x(b, 1u, 9u, 24u);
                        vex_a64_patch_cbz(b, nullBr, vex_a64_pos(b));
                    }
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "Field") &&
                           (vex_cstr_eq(mN, "offset") || vex_cstr_eq(mN, "isFinal"))) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 1u) {
                        u32 off = vex_cstr_eq(mN, "offset") ? 32u : 40u;
                        vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + 8u, 17u);
                        u32 nullBr = vex_a64_pos(b);
                        vex_a64_cbz(b, 9u, 0);
                        vex_a64_ldr_x(b, 0u, 9u, off);
                        vex_a64_patch_cbz(b, nullBr, vex_a64_pos(b));
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Type") && vex_cstr_eq(mN, "ofTag")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    vex_a64_movz(b, 1u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                    }
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "Type") && vex_cstr_eq(mN, "equals")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 2u) {
                        vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                        vex_a64_ldr_x_off(b, 10u, 31u, st.argSlotsOff + 16u, 17u);
                        u32 zeroBr = vex_a64_pos(b);
                        vex_a64_cbz(b, 9u, 0);
                        vex_a64_cmp_reg(b, 9u, 10u);
                        vex_a64_cset(b, 0u, VEX_A64_EQ);
                        vex_a64_patch_cbz(b, zeroBr, vex_a64_pos(b));
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Type") && vex_cstr_eq(mN, "isClass")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        vex_m_emit_bl_stub(mc, b, 20u);
                        vex_a64_cmp_imm(b, 0u, 0u);
                        vex_a64_cset(b, 0u, VEX_A64_NE);
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Type") && vex_cstr_eq(mN, "isPrimitive")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        u32 zBr = vex_a64_pos(b);
                        vex_a64_cbz(b, 0u, 0);
                        vex_m_emit_bl_stub(mc, b, 20u);
                        vex_a64_cmp_imm(b, 0u, 0u);
                        vex_a64_cset(b, 0u, VEX_A64_EQ);
                        vex_a64_patch_cbz(b, zBr, vex_a64_pos(b));
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Type") && vex_cstr_eq(mN, "asClass")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    vex_a64_movz(b, 1u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        vex_a64_stp_pre(b, 19u, 20u, 31u, -16);
                        vex_a64_mov_reg(b, 19u, 0u);
                        vex_m_emit_bl_stub(mc, b, 20u);
                        vex_a64_mov_reg(b, 1u, 0u);
                        vex_a64_mov_reg(b, 0u, 19u);
                        vex_a64_ldp_post(b, 19u, 20u, 31u, 16);
                    }
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "Type") && vex_cstr_eq(mN, "size")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        vex_a64_stp_pre(b, 19u, 20u, 31u, -16);
                        vex_a64_mov_reg(b, 19u, 0u);
                        vex_m_emit_bl_stub(mc, b, 20u);
                        u32 primBr = vex_a64_pos(b);
                        vex_a64_cbz(b, 0u, 0);
                        vex_a64_ldr_x(b, 0u, 0u, 8u);
                        u32 clsDone = vex_a64_pos(b);
                        vex_a64_b(b, 0);
                        vex_a64_patch_cbz(b, primBr, vex_a64_pos(b));
                        static const char *const kPNames[20] = {
                            "u8", "i8", "bool", "utf8", "u16", "i16",
                            "u32", "i32", "f32", "u64", "i64", "f64",
                            "bytes", "fix64", "string", "u128", "i128",
                            "void", "fn", "any"
                        };
                        static const u64 kPSizes[20] = {
                            1u, 1u, 1u, 1u, 2u, 2u,
                            4u, 4u, 4u, 8u, 8u, 8u,
                            8u, 8u, 16u, 16u, 16u,
                            0u, 0u, 24u
                        };
                        u32 doneBr[20];
                        for (u32 pi = 0u; pi < 20u; pi++) {
                            vex_a64_mov_imm64(b, 9u, vex_m_coexist_type_tag(kPNames[pi]));
                            vex_a64_cmp_reg(b, 19u, 9u);
                            u32 nextBr = vex_a64_pos(b);
                            vex_a64_b_cond(b, VEX_A64_NE, 0);
                            vex_a64_movz(b, 0u, (u16) kPSizes[pi], 0u);
                            doneBr[pi] = vex_a64_pos(b);
                            vex_a64_b(b, 0);
                            vex_a64_patch_bcond(b, nextBr, vex_a64_pos(b));
                        }
                        u32 endPos = vex_a64_pos(b);
                        vex_a64_patch_b(b, clsDone, endPos);
                        for (u32 pi = 0u; pi < 20u; pi++) {
                            vex_a64_patch_b(b, doneBr[pi], endPos);
                        }
                        vex_a64_ldp_post(b, 19u, 20u, 31u, 16);
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Type") && vex_cstr_eq(mN, "name")) {
                    vex_a64_movz(b, 0u, 0u, 0u);
                    vex_a64_movz(b, 1u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        vex_a64_stp_pre(b, 19u, 20u, 31u, -16);
                        vex_a64_mov_reg(b, 19u, 0u);
                        vex_m_emit_bl_stub(mc, b, 20u);
                        u32 primBr = vex_a64_pos(b);
                        vex_a64_cbz(b, 0u, 0);
                        vex_a64_ldr_w(b, 10u, 0u, 24u);
                        vex_a64_ldr_w(b, 1u, 0u, 28u);
                        vex_m_emit_adrp_str(mc, b, 11u, 0u);
                        vex_a64_add_reg(b, 0u, 11u, 10u);
                        u32 clsDone = vex_a64_pos(b);
                        vex_a64_b(b, 0);
                        vex_a64_patch_cbz(b, primBr, vex_a64_pos(b));
                        static const char *const kPNames[20] = {
                            "u8", "i8", "bool", "utf8", "u16", "i16",
                            "u32", "i32", "f32", "u64", "i64", "f64",
                            "bytes", "fix64", "string", "u128", "i128",
                            "void", "fn", "any"
                        };
                        u32 doneBr[20];
                        for (u32 pi = 0u; pi < 20u; pi++) {
                            u32 sIdx = vex_m_intern_str(mc, kPNames[pi]);
                            vex_a64_mov_imm64(b, 9u, vex_m_coexist_type_tag(kPNames[pi]));
                            vex_a64_cmp_reg(b, 19u, 9u);
                            u32 nextBr = vex_a64_pos(b);
                            vex_a64_b_cond(b, VEX_A64_NE, 0);
                            vex_m_emit_adrp_str(mc, b, 0u, sIdx);
                            vex_a64_movz(b, 1u, (u16) (*mc).strs[sIdx].len, 0u);
                            doneBr[pi] = vex_a64_pos(b);
                            vex_a64_b(b, 0);
                            vex_a64_patch_bcond(b, nextBr, vex_a64_pos(b));
                        }
                        u32 endPos = vex_a64_pos(b);
                        vex_a64_patch_b(b, clsDone, endPos);
                        for (u32 pi = 0u; pi < 20u; pi++) {
                            vex_a64_patch_b(b, doneBr[pi], endPos);
                        }
                        vex_a64_ldp_post(b, 19u, 20u, 31u, 16);
                    }
                    if (dst < rc) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else if (vex_cstr_eq(objN, "Math") &&
                           (vex_cstr_eq(mN, "sin") || vex_cstr_eq(mN, "cos") || vex_cstr_eq(mN, "tan") ||
                            vex_cstr_eq(mN, "tanh") || vex_cstr_eq(mN, "asin") || vex_cstr_eq(mN, "acos") ||
                            vex_cstr_eq(mN, "atan") || vex_cstr_eq(mN, "sqrt") || vex_cstr_eq(mN, "exp") ||
                            vex_cstr_eq(mN, "log") || vex_cstr_eq(mN, "log2") || vex_cstr_eq(mN, "log10") ||
                            vex_cstr_eq(mN, "abs") || vex_cstr_eq(mN, "floor") || vex_cstr_eq(mN, "ceil") ||
                            vex_cstr_eq(mN, "round") || vex_cstr_eq(mN, "trunc") || vex_cstr_eq(mN, "cbrt") ||
                            vex_cstr_eq(mN, "pow") || vex_cstr_eq(mN, "atan2") || vex_cstr_eq(mN, "fmod") ||
                            vex_cstr_eq(mN, "hypot") || vex_cstr_eq(mN, "min") || vex_cstr_eq(mN, "max"))) {
                    const char * libmName = mN;
                    if (vex_cstr_eq(mN, "abs")) {
                        libmName = "fabs";
                    } else if (vex_cstr_eq(mN, "min")) {
                        libmName = "fmin";
                    } else if (vex_cstr_eq(mN, "max")) {
                        libmName = "fmax";
                    }
                    bool isBinary = vex_cstr_eq(mN, "pow") || vex_cstr_eq(mN, "atan2") ||
                                    vex_cstr_eq(mN, "fmod") || vex_cstr_eq(mN, "hypot") ||
                                    vex_cstr_eq(mN, "min") || vex_cstr_eq(mN, "max");
                    u32 symIdx = vex_m_intern_ext_sym(mc, libmName);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                        vex_a64_fmov_d_x(b, 0u, 9u);
                    } else {
                        vex_a64_movz(b, 9u, 0u, 0u);
                        vex_a64_fmov_d_x(b, 0u, 9u);
                    }
                    if (isBinary) {
                        if (nArgs >= 2u) {
                            vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + 16u, 17u);
                            vex_a64_fmov_d_x(b, 1u, 9u);
                        } else {
                            vex_a64_movz(b, 9u, 0u, 0u);
                            vex_a64_fmov_d_x(b, 1u, 9u);
                        }
                    }
                    vex_m_emit_bl_extern(mc, b, symIdx);
                    vex_a64_fmov_x_d(b, 0u, 0u);
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Math") && vex_cstr_eq(mN, "clamp") && nArgs >= 3u) {
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                    vex_a64_fmov_d_x(b, 0u, 9u);
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + 16u, 17u);
                    vex_a64_fmov_d_x(b, 1u, 9u);
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + 32u, 17u);
                    vex_a64_fmov_d_x(b, 2u, 9u);
                    vex_a64_fcmp_d(b, 0u, 1u);
                    u32 geLo = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_GE, 0);
                    vex_a64_fmov_d_d(b, 0u, 1u);
                    vex_a64_patch_bcond(b, geLo, vex_a64_pos(b));
                    vex_a64_fcmp_d(b, 0u, 2u);
                    u32 leHi = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_LE, 0);
                    vex_a64_fmov_d_d(b, 0u, 2u);
                    vex_a64_patch_bcond(b, leHi, vex_a64_pos(b));
                    vex_a64_fmov_x_d(b, 0u, 0u);
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Math") && vex_cstr_eq(mN, "lerp") && nArgs >= 3u) {
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                    vex_a64_fmov_d_x(b, 0u, 9u);
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + 16u, 17u);
                    vex_a64_fmov_d_x(b, 1u, 9u);
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + 32u, 17u);
                    vex_a64_fmov_d_x(b, 2u, 9u);
                    vex_a64_fsub_d(b, 1u, 1u, 0u);
                    vex_a64_fmul_d(b, 1u, 1u, 2u);
                    vex_a64_fadd_d(b, 0u, 0u, 1u);
                    vex_a64_fmov_x_d(b, 0u, 0u);
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Math") && vex_cstr_eq(mN, "roundi") && nArgs >= 1u) {
                    u32 symIdx = vex_m_intern_ext_sym(mc, "llround");
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                    vex_a64_fmov_d_x(b, 0u, 9u);
                    vex_m_emit_bl_extern(mc, b, symIdx);
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Math") && vex_cstr_eq(mN, "sign") && nArgs >= 1u) {
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                    vex_a64_fmov_d_x(b, 0u, 9u);
                    vex_a64_movz(b, 10u, 0u, 0u);
                    vex_a64_fmov_d_x(b, 1u, 10u);
                    vex_a64_fcmp_d(b, 0u, 1u);
                    u32 notPos = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_LE, 0);
                    vex_a64_mov_imm64(b, 0u, 0x3FF0000000000000ULL);
                    u32 donePos = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_a64_patch_bcond(b, notPos, vex_a64_pos(b));
                    u32 notNeg = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_GE, 0);
                    vex_a64_mov_imm64(b, 0u, 0xBFF0000000000000ULL);
                    u32 doneNeg = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_a64_patch_bcond(b, notNeg, vex_a64_pos(b));
                    vex_a64_movz(b, 0u, 0u, 0u);
                    u32 signEnd = vex_a64_pos(b);
                    vex_a64_patch_b(b, donePos, signEnd);
                    vex_a64_patch_b(b, doneNeg, signEnd);
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "UTF8") &&
                           (vex_cstr_eq(mN, "isAlpha") || vex_cstr_eq(mN, "isDigit") ||
                            vex_cstr_eq(mN, "isHex") || vex_cstr_eq(mN, "isSpace") ||
                            vex_cstr_eq(mN, "isIdentStart") || vex_cstr_eq(mN, "isIdentPart"))) {
                    vex_a64_movz(b, 9u, 0u, 0u);
                    if (nArgs >= 1u) {
                        vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                        vex_a64_movz(b, 10u, 0xFFu, 0u);
                        vex_a64_and_reg(b, 9u, 9u, 10u);
                    }
                    vex_a64_movz(b, 0u, 0u, 0u);
                    if (vex_cstr_eq(mN, "isAlpha") || vex_cstr_eq(mN, "isIdentStart") ||
                        vex_cstr_eq(mN, "isIdentPart")) {
                        vex_a64_sub_imm(b, 10u, 9u, (u32) 'a');
                        vex_a64_cmp_imm(b, 10u, 25u);
                        vex_a64_cset(b, 11u, VEX_A64_LS);
                        vex_a64_orr_reg(b, 0u, 0u, 11u);
                        vex_a64_sub_imm(b, 10u, 9u, (u32) 'A');
                        vex_a64_cmp_imm(b, 10u, 25u);
                        vex_a64_cset(b, 11u, VEX_A64_LS);
                        vex_a64_orr_reg(b, 0u, 0u, 11u);
                    }
                    if (vex_cstr_eq(mN, "isDigit") || vex_cstr_eq(mN, "isHex") ||
                        vex_cstr_eq(mN, "isIdentPart")) {
                        vex_a64_sub_imm(b, 10u, 9u, (u32) '0');
                        vex_a64_cmp_imm(b, 10u, 9u);
                        vex_a64_cset(b, 11u, VEX_A64_LS);
                        vex_a64_orr_reg(b, 0u, 0u, 11u);
                    }
                    if (vex_cstr_eq(mN, "isHex")) {
                        vex_a64_sub_imm(b, 10u, 9u, (u32) 'a');
                        vex_a64_cmp_imm(b, 10u, 5u);
                        vex_a64_cset(b, 11u, VEX_A64_LS);
                        vex_a64_orr_reg(b, 0u, 0u, 11u);
                        vex_a64_sub_imm(b, 10u, 9u, (u32) 'A');
                        vex_a64_cmp_imm(b, 10u, 5u);
                        vex_a64_cset(b, 11u, VEX_A64_LS);
                        vex_a64_orr_reg(b, 0u, 0u, 11u);
                    }
                    if (vex_cstr_eq(mN, "isIdentStart") || vex_cstr_eq(mN, "isIdentPart")) {
                        vex_a64_cmp_imm(b, 9u, (u32) '_');
                        vex_a64_cset(b, 11u, VEX_A64_EQ);
                        vex_a64_orr_reg(b, 0u, 0u, 11u);
                    }
                    if (vex_cstr_eq(mN, "isSpace")) {
                        vex_a64_cmp_imm(b, 9u, (u32) ' ');
                        vex_a64_cset(b, 11u, VEX_A64_EQ);
                        vex_a64_orr_reg(b, 0u, 0u, 11u);
                        vex_a64_cmp_imm(b, 9u, (u32) '\t');
                        vex_a64_cset(b, 11u, VEX_A64_EQ);
                        vex_a64_orr_reg(b, 0u, 0u, 11u);
                        vex_a64_cmp_imm(b, 9u, (u32) '\n');
                        vex_a64_cset(b, 11u, VEX_A64_EQ);
                        vex_a64_orr_reg(b, 0u, 0u, 11u);
                        vex_a64_cmp_imm(b, 9u, (u32) '\r');
                        vex_a64_cset(b, 11u, VEX_A64_EQ);
                        vex_a64_orr_reg(b, 0u, 0u, 11u);
                    }
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "RawAbi") && vex_cstr_eq(mN, "bufferAddress") && nArgs >= 1u) {
                    vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                    vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 8u, 17u);
                    u32 zeroBr = vex_a64_pos(b);
                    vex_a64_cbz(b, 1u, 0);
                    u32 doneBr = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_a64_patch_cbz(b, zeroBr, vex_a64_pos(b));
                    vex_a64_movz(b, 0u, 0u, 0u);
                    vex_a64_patch_b(b, doneBr, vex_a64_pos(b));
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "RawAbi") && vex_cstr_eq(mN, "callPtr") && nArgs >= 1u) {
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                    vex_a64_movz(b, 0u, 0u, 0u);
                    u32 nullFnBr = vex_a64_pos(b);
                    vex_a64_cbz(b, 9u, 0);
                    for (u32 ai = 0u; ai < 6u; ai++) {
                        if (ai + 1u < nArgs) {
                            vex_a64_ldr_x_off(b, ai, 31u, st.argSlotsOff + (ai + 1u) * 16u, 17u);
                        } else {
                            vex_a64_movz(b, ai, 0u, 0u);
                        }
                    }
                    vex_a64_blr(b, 9u);
                    vex_a64_patch_cbz(b, nullFnBr, vex_a64_pos(b));
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "RawAbi") && vex_cstr_eq(mN, "callPtr8") && nArgs >= 1u) {
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                    vex_a64_movz(b, 0u, 0u, 0u);
                    u32 nullFnBr = vex_a64_pos(b);
                    vex_a64_cbz(b, 9u, 0);
                    for (u32 ai = 0u; ai < 8u; ai++) {
                        if (ai + 1u < nArgs) {
                            vex_a64_ldr_x_off(b, ai, 31u, st.argSlotsOff + (ai + 1u) * 16u, 17u);
                        } else {
                            vex_a64_movz(b, ai, 0u, 0u);
                        }
                    }
                    vex_a64_blr(b, 9u);
                    vex_a64_patch_cbz(b, nullFnBr, vex_a64_pos(b));
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "RawAbi") && vex_cstr_eq(mN, "callPtr10") && nArgs >= 1u) {
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                    vex_a64_movz(b, 0u, 0u, 0u);
                    u32 nullFnBr = vex_a64_pos(b);
                    vex_a64_cbz(b, 9u, 0);
                    vex_a64_movz(b, 10u, 0u, 0u);
                    vex_a64_movz(b, 11u, 0u, 0u);
                    if (9u < nArgs) {
                        vex_a64_ldr_x_off(b, 10u, 31u, st.argSlotsOff + 9u * 16u, 17u);
                    }
                    if (10u < nArgs) {
                        vex_a64_ldr_x_off(b, 11u, 31u, st.argSlotsOff + 10u * 16u, 17u);
                    }
                    for (u32 ai = 0u; ai < 8u; ai++) {
                        if (ai + 1u < nArgs) {
                            vex_a64_ldr_x_off(b, ai, 31u, st.argSlotsOff + (ai + 1u) * 16u, 17u);
                        } else {
                            vex_a64_movz(b, ai, 0u, 0u);
                        }
                    }
                    vex_a64_sub_sp(b, 16u, 16u);
                    vex_a64_str_x(b, 10u, 31u, 0u);
                    vex_a64_str_x(b, 11u, 31u, 8u);
                    vex_a64_blr(b, 9u);
                    vex_a64_add_sp(b, 16u, 16u);
                    vex_a64_patch_cbz(b, nullFnBr, vex_a64_pos(b));
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "RawAbi") && vex_cstr_eq(mN, "readI32") && nArgs >= 1u) {
                    vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff, 17u);
                    vex_a64_movz(b, 0u, 0u, 0u);
                    u32 nullPtrBr = vex_a64_pos(b);
                    vex_a64_cbz(b, 9u, 0);
                    vex_a64_ldrsw(b, 0u, 9u, 0u);
                    vex_a64_patch_cbz(b, nullPtrBr, vex_a64_pos(b));
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "ObjC")) {
                    if (vex_cstr_eq(mN, "defaultMetalDevice")) {
                        u32 mtlSym = vex_m_intern_ext_sym(mc, "MTLCreateSystemDefaultDevice");
                        vex_m_emit_bl_extern(mc, b, mtlSym);
                        if (dst < rc) {
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                        }
                    } else if (vex_cstr_eq(mN, "getClass") && nArgs >= 1u) {
                        u32 sym = vex_m_intern_ext_sym(mc, "objc_getClass");
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        vex_m_emit_bl_extern(mc, b, sym);
                        if (dst < rc) {
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                        }
                    } else if (vex_cstr_eq(mN, "sel") && nArgs >= 1u) {
                        u32 sym = vex_m_intern_ext_sym(mc, "sel_registerName");
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        vex_m_emit_bl_extern(mc, b, sym);
                        if (dst < rc) {
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                        }
                    } else if (vex_cstr_eq(mN, "poolPush")) {
                        u32 sym = vex_m_intern_ext_sym(mc, "objc_autoreleasePoolPush");
                        vex_m_emit_bl_extern(mc, b, sym);
                        if (dst < rc) {
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                        }
                    } else if (vex_cstr_eq(mN, "poolPop") && nArgs >= 1u) {
                        u32 sym = vex_m_intern_ext_sym(mc, "objc_autoreleasePoolPop");
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        vex_m_emit_bl_extern(mc, b, sym);
                    } else if (vex_cstr_eq(mN, "retain") && nArgs >= 1u) {
                        u32 sym = vex_m_intern_ext_sym(mc, "objc_retain");
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        u32 skipBr = vex_a64_pos(b);
                        vex_a64_cbz(b, 0u, 0);
                        vex_m_emit_bl_extern(mc, b, sym);
                        vex_a64_patch_cbz(b, skipBr, vex_a64_pos(b));
                        if (dst < rc) {
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                        }
                    } else if (vex_cstr_eq(mN, "release") && nArgs >= 1u) {
                        u32 sym = vex_m_intern_ext_sym(mc, "objc_release");
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        u32 skipBr = vex_a64_pos(b);
                        vex_a64_cbz(b, 0u, 0);
                        vex_m_emit_bl_extern(mc, b, sym);
                        vex_a64_patch_cbz(b, skipBr, vex_a64_pos(b));
                    } else if (vex_cstr_eq(mN, "nsString") && nArgs >= 1u) {
                        u32 clsSym = vex_m_intern_ext_sym(mc, "objc_getClass");
                        u32 selSym = vex_m_intern_ext_sym(mc, "sel_registerName");
                        u32 msgSym = vex_m_intern_ext_sym(mc, "objc_msgSend");
                        u32 nsIdx = vex_m_intern_str(mc, "NSString");
                        u32 selIdx = vex_m_intern_str(mc, "stringWithUTF8String:");
                        vex_a64_sub_sp(b, 16u, 16u);
                        vex_m_emit_adrp_str(mc, b, 0u, nsIdx);
                        vex_m_emit_bl_extern(mc, b, clsSym);
                        vex_a64_str_x(b, 0u, 31u, 0u);
                        vex_m_emit_adrp_str(mc, b, 0u, selIdx);
                        vex_m_emit_bl_extern(mc, b, selSym);
                        vex_a64_mov_reg(b, 1u, 0u);
                        vex_a64_ldr_x(b, 0u, 31u, 0u);
                        vex_a64_ldr_x_off(b, 2u, 31u, st.argSlotsOff + 16u, 17u);
                        vex_m_emit_bl_extern(mc, b, msgSym);
                        vex_a64_add_sp(b, 16u, 16u);
                        if (dst < rc) {
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                        }
                    } else if ((vex_cstr_eq(mN, "send0") || vex_cstr_eq(mN, "send1") ||
                                vex_cstr_eq(mN, "send2") || vex_cstr_eq(mN, "send3") ||
                                vex_cstr_eq(mN, "send4") || vex_cstr_eq(mN, "sendBool0") ||
                                vex_cstr_eq(mN, "sendBool1")) && nArgs >= 2u) {
                        u32 msgSym = vex_m_intern_ext_sym(mc, "objc_msgSend");
                        u32 lim = nArgs < 6u ? nArgs : 6u;
                        for (u32 ai = 0u; ai < lim; ai++) {
                            vex_a64_ldr_x_off(b, ai, 31u, st.argSlotsOff + ai * 16u, 17u);
                        }
                        u32 nullBr = vex_a64_pos(b);
                        vex_a64_cbz(b, 0u, 0);
                        vex_m_emit_bl_extern(mc, b, msgSym);
                        if (vex_cstr_eq(mN, "sendBool0") || vex_cstr_eq(mN, "sendBool1")) {
                            vex_a64_cmp_imm(b, 0u, 0u);
                            vex_a64_cset(b, 0u, VEX_A64_NE);
                        }
                        vex_a64_patch_cbz(b, nullBr, vex_a64_pos(b));
                        if (dst < rc) {
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                        }
                    } else if (vex_cstr_eq(mN, "sendCString") && nArgs >= 2u) {
                        u32 msgSym = vex_m_intern_ext_sym(mc, "objc_msgSend");
                        u32 lenSym = vex_m_intern_ext_sym(mc, "strlen");
                        u32 emptyIdx = vex_m_intern_str(mc, "");
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff, 17u);
                        vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 16u, 17u);
                        vex_m_emit_bl_extern(mc, b, msgSym);
                        u32 nullBr = vex_a64_pos(b);
                        vex_a64_cbz(b, 0u, 0);
                        vex_a64_sub_sp(b, 16u, 16u);
                        vex_a64_str_x(b, 0u, 31u, 0u);
                        vex_m_emit_bl_extern(mc, b, lenSym);
                        vex_a64_mov_reg(b, 1u, 0u);
                        vex_a64_ldr_x(b, 0u, 31u, 0u);
                        vex_a64_add_sp(b, 16u, 16u);
                        u32 doneBr = vex_a64_pos(b);
                        vex_a64_b(b, 0);
                        vex_a64_patch_cbz(b, nullBr, vex_a64_pos(b));
                        vex_m_emit_adrp_str(mc, b, 0u, emptyIdx);
                        vex_a64_movz(b, 1u, 0u, 0u);
                        vex_a64_patch_b(b, doneBr, vex_a64_pos(b));
                        if (dst < rc) {
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                            if (st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                                vex_m_store_sv(b, &st, st.vregToSvHi[dst], 1u);
                            }
                        }
                    } else if (vex_cstr_eq(mN, "sendNewLibrary") && nArgs >= 4u) {
                        u32 msgSym = vex_m_intern_ext_sym(mc, "objc_msgSend");
                        vex_a64_sub_sp(b, 16u, 16u);
                        vex_a64_str_x(b, 31u, 31u, 0u);
                        for (u32 ai = 0u; ai < 4u; ai++) {
                            vex_a64_ldr_x_off(b, ai, 31u, st.argSlotsOff + 16u + ai * 16u, 17u);
                        }
                        vex_a64_mov_sp(b, 4u, 31u);
                        vex_m_emit_bl_extern(mc, b, msgSym);
                        vex_a64_add_sp(b, 16u, 16u);
                        if (dst < rc) {
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                        }
                    } else if (vex_cstr_eq(mN, "sendNewLibraryData") && nArgs >= 3u) {
                        u32 ddSym = vex_m_intern_ext_sym(mc, "dispatch_data_create");
                        u32 msgSym = vex_m_intern_ext_sym(mc, "objc_msgSend");
                        u32 relSym = vex_m_intern_ext_sym(mc, "objc_release");
                        vex_a64_sub_sp(b, 32u, 16u);
                        vex_a64_str_x(b, 31u, 31u, 0u);
                        vex_a64_str_x(b, 31u, 31u, 8u);
                        vex_a64_str_x(b, 31u, 31u, 16u);
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + 32u + 32u, 17u);
                        vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 32u + 40u, 17u);
                        vex_a64_movz(b, 2u, 0u, 0u);
                        vex_a64_movz(b, 3u, 0u, 0u);
                        vex_m_emit_bl_extern(mc, b, ddSym);
                        u32 ddNullBr = vex_a64_pos(b);
                        vex_a64_cbz(b, 0u, 0);
                        vex_a64_str_x(b, 0u, 31u, 8u);
                        vex_a64_mov_reg(b, 2u, 0u);
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + 32u + 0u, 17u);
                        vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 32u + 16u, 17u);
                        vex_a64_mov_sp(b, 3u, 31u);
                        vex_m_emit_bl_extern(mc, b, msgSym);
                        vex_a64_str_x(b, 0u, 31u, 16u);
                        vex_a64_ldr_x(b, 0u, 31u, 8u);
                        vex_m_emit_bl_extern(mc, b, relSym);
                        vex_a64_ldr_x(b, 0u, 31u, 16u);
                        vex_a64_patch_cbz(b, ddNullBr, vex_a64_pos(b));
                        vex_a64_add_sp(b, 32u, 16u);
                        if (dst < rc) {
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                        }
                    } else if (vex_cstr_eq(mN, "sendNewComputePipeline") && nArgs >= 3u) {
                        u32 msgSym = vex_m_intern_ext_sym(mc, "objc_msgSend");
                        vex_a64_sub_sp(b, 16u, 16u);
                        vex_a64_str_x(b, 31u, 31u, 0u);
                        for (u32 ai = 0u; ai < 3u; ai++) {
                            vex_a64_ldr_x_off(b, ai, 31u, st.argSlotsOff + 16u + ai * 16u, 17u);
                        }
                        vex_a64_mov_sp(b, 3u, 31u);
                        vex_m_emit_bl_extern(mc, b, msgSym);
                        vex_a64_add_sp(b, 16u, 16u);
                        if (dst < rc) {
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                        }
                    } else if (vex_cstr_eq(mN, "sendDispatchThreads") && nArgs >= 8u) {
                        u32 msgSym = vex_m_intern_ext_sym(mc, "objc_msgSend");
                        vex_a64_sub_sp(b, 48u, 16u);
                        for (u32 gi = 0u; gi < 6u; gi++) {
                            vex_a64_ldr_x_off(b, 9u, 31u, st.argSlotsOff + 48u + (gi + 2u) * 16u, 17u);
                            vex_a64_str_x(b, 9u, 31u, gi * 8u);
                        }
                        vex_a64_ldr_x_off(b, 0u, 31u, st.argSlotsOff + 48u, 17u);
                        vex_a64_ldr_x_off(b, 1u, 31u, st.argSlotsOff + 64u, 17u);
                        vex_a64_mov_sp(b, 2u, 31u);
                        vex_a64_mov_sp(b, 3u, 31u);
                        vex_a64_add_imm(b, 3u, 3u, 24u);
                        vex_m_emit_bl_extern(mc, b, msgSym);
                        vex_a64_add_sp(b, 48u, 16u);
                    } else if (dst < rc) {
                        vex_a64_movz(b, 0u, 0u, 0u);
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Discrete") && vex_cstr_eq(mN, "cpuLanes")) {
                    vex_m_emit_adrp_data(mc, b, 9u, 24u);
                    vex_a64_ldr_x(b, 0u, 9u, 0u);
                    if (dst < rc) {
                        vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                    }
                } else if (vex_cstr_eq(objN, "Discrete") && vex_cstr_eq(mN, "setCPULanes") && nArgs >= 1u) {
                    vex_a64_ldr_x_off(b, 10u, 29u, st.argSlotsOff, 17u);
                    u32 nzBr = vex_a64_pos(b);
                    vex_a64_cbnz(b, 10u, 0);
                    vex_a64_movz(b, 10u, 1u, 0u);
                    vex_a64_patch_cbz(b, nzBr, vex_a64_pos(b));
                    vex_m_emit_adrp_data(mc, b, 9u, 24u);
                    vex_a64_str_x(b, 10u, 9u, 0u);
                } else if (vex_cstr_eq(objN, "Discrete") && vex_cstr_eq(mN, "run") && nArgs >= 2u) {
                    bool hasRetSlice = (dst < rc && st.kinds[dst] == 4u && st.vregToSvHi[dst] != 0xFFFFFFFFu);
                    bytes esz = hasRetSlice ? vex_m_elem_size_for_reg(unit, m, dst, 0u) : 8u;
                    vex_a64_stp_pre(b, 19u, 20u, 31u, -48);
                    vex_a64_stp_off(b, 21u, 22u, 31u, 16);
                    vex_a64_stp_off(b, 23u, 24u, 31u, 32);
                    vex_a64_ldr_x_off(b, 19u, 29u, st.argSlotsOff, 17u);
                    vex_a64_ldr_x_off(b, 20u, 29u, st.argSlotsOff + 16u, 17u);
                    vex_a64_movz(b, 21u, 0u, 0u);
                    if (hasRetSlice) {
                        vex_a64_mov_imm64(b, 1u, (u64) esz);
                        vex_a64_mul(b, 0u, 20u, 1u);
                        vex_m_emit_bl_stub(mc, b, 2u);
                        vex_a64_mov_reg(b, 21u, 0u);
                    }
                    vex_a64_movz(b, 22u, 0u, 0u);
                    u32 dLoopTop = vex_a64_pos(b);
                    vex_a64_cmp_reg(b, 22u, 20u);
                    u32 dLoopDone = vex_a64_pos(b);
                    vex_a64_b_cond(b, VEX_A64_HS, 0);
                    vex_a64_mov_reg(b, 0u, 22u);
                    u32 dArgGpr = 1u;
                    for (u32 ai = 2u; ai < nArgs; ai++) {
                        u32 ar = callArgRegs[ai];
                        bool isPair = (ar < rc && vex_m_is_pair_kind(st.kinds[ar]));
                        if (isPair) {
                            if (dArgGpr + 1u < 8u) {
                                vex_a64_ldr_x_off(b, dArgGpr, 29u, st.argSlotsOff + ai * 16u, 17u);
                                vex_a64_ldr_x_off(b, dArgGpr + 1u, 29u, st.argSlotsOff + ai * 16u + 8u, 17u);
                                dArgGpr = dArgGpr + 2u;
                            }
                        } else if (dArgGpr < 8u) {
                            vex_a64_ldr_x_off(b, dArgGpr, 29u, st.argSlotsOff + ai * 16u, 17u);
                            dArgGpr = dArgGpr + 1u;
                        }
                    }
                    u32 dNullFn = vex_a64_pos(b);
                    vex_a64_cbz(b, 19u, 0);
                    vex_a64_blr(b, 19u);
                    vex_a64_patch_cbz(b, dNullFn, vex_a64_pos(b));
                    if (hasRetSlice) {
                        if (esz == 16u) {
                            vex_a64_lsl_imm(b, 16u, 22u, 4u);
                            vex_a64_add_reg(b, 16u, 21u, 16u);
                            vex_a64_stp_off(b, 0u, 1u, 16u, 0);
                        } else if (esz == 1u) {
                            vex_a64_strb_reg(b, 0u, 21u, 22u);
                        } else if (esz == 2u) {
                            vex_a64_strh_reg_lsl1(b, 0u, 21u, 22u);
                        } else if (esz == 4u) {
                            const char * et = (*m).regTypes ? vex_m_name(unit, (*m).regTypes[dst].elemTypeIdx) : "";
                            if (vex_cstr_eq(et, "f32")) {
                                vex_a64_fmov_d_x(b, 0u, 0u);
                                vex_a64_fcvt_s_d(b, 0u, 0u);
                                vex_a64_fmov_w_s(b, 16u, 0u);
                                vex_a64_str_w_reg_lsl2(b, 16u, 21u, 22u);
                            } else {
                                vex_a64_str_w_reg_lsl2(b, 0u, 21u, 22u);
                            }
                        } else {
                            vex_a64_str_x_reg_lsl3(b, 0u, 21u, 22u);
                        }
                    }
                    vex_a64_add_imm(b, 22u, 22u, 1u);
                    vex_a64_b(b, (i32) dLoopTop - (i32) vex_a64_pos(b));
                    vex_a64_patch_bcond(b, dLoopDone, vex_a64_pos(b));
                    vex_a64_mov_reg(b, 0u, 21u);
                    vex_a64_mov_reg(b, 1u, 20u);
                    vex_a64_ldp_off(b, 21u, 22u, 31u, 16);
                    vex_a64_ldp_off(b, 23u, 24u, 31u, 32);
                    vex_a64_ldp_post(b, 19u, 20u, 31u, 48);
                    if (hasRetSlice) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    }
                } else {
                    fprintf(stderr, "error: [vex-macho]: builtin '%s.%s' requires full runtime; run with vexrun\n", objN, mN);
                    (*mc).failed = true;
                    return false;
                }
                callArgCount = 0u;
                break;
            }

            case VEX_OP_CALL_EXTERN_VAL: {
                u32 rawArgs = c > 0u ? (u32) c : (u32) d;
                u32 nArgs = rawArgs <= callArgCount ? rawArgs : callArgCount;
                const char * extN = vex_m_name(unit, a);
                bool isVexAbi = (extN[0] == 'v' && extN[1] == 'e' && extN[2] == 'x' && extN[3] == '_');
                u32 fixedVariadic = 0xFFFFFFFFu;
                if (!isVexAbi) {
                    if (vex_cstr_eq(extN, "open") || vex_cstr_eq(extN, "fcntl") || vex_cstr_eq(extN, "ioctl")) {
                        fixedVariadic = 2u;
                    } else if (vex_cstr_eq(extN, "openat")) {
                        fixedVariadic = 3u;
                    }
                }
                u32 symIdx = vex_m_intern_ext_sym(mc, extN);
                u32 cntGpr = 0u;
                u32 cntFpr = 0u;
                u32 extStackBytes = 0u;
                for (u32 ai = 0u; ai < nArgs; ai++) {
                    u32 ar = callArgRegs[ai];
                    if (ai >= fixedVariadic) {
                        extStackBytes = extStackBytes + 8u;
                    } else if (ar < rc && st.kinds[ar] == 3u) {
                        if (cntFpr < 8u) {
                            cntFpr = cntFpr + 1u;
                        } else {
                            extStackBytes = extStackBytes + 8u;
                        }
                    } else if (isVexAbi && ar < rc && (st.kinds[ar] == 2u || st.kinds[ar] == 4u)) {
                        if (cntGpr + 1u < 8u) {
                            cntGpr = cntGpr + 2u;
                        } else {
                            cntGpr = 8u;
                            extStackBytes = extStackBytes + 16u;
                        }
                    } else {
                        if (cntGpr < 8u) {
                            cntGpr = cntGpr + 1u;
                        } else {
                            extStackBytes = extStackBytes + 8u;
                        }
                    }
                }
                extStackBytes = (extStackBytes + 15u) & ~15u;
                if (extStackBytes > 0u) {
                    vex_a64_sub_sp(b, extStackBytes, 16u);
                }
                u32 gprIdx = 0u;
                u32 fprIdx = 0u;
                u32 extStackOff = 0u;
                for (u32 ai = 0u; ai < nArgs; ai++) {
                    u32 ar = callArgRegs[ai];
                    if (ai >= fixedVariadic) {
                        if (ar < rc && st.kinds[ar] == 5u) {
                            vex_a64_ldr_x_off(b, 16u, 29u, st.argSlotsOff + ai * 16u + 8u, 17u);
                        } else {
                            vex_a64_ldr_x_off(b, 16u, 29u, st.argSlotsOff + ai * 16u, 17u);
                        }
                        vex_a64_str_x_off(b, 16u, 31u, extStackOff, 17u);
                        extStackOff = extStackOff + 8u;
                    } else if (ar < rc && st.kinds[ar] == 3u) {
                        if (fprIdx < 8u) {
                            vex_a64_ldr_d_off(b, fprIdx, 29u, st.argSlotsOff + ai * 16u, 17u);
                            if ((*m).regTypes &&
                                vex_cstr_eq(vex_m_name(unit, (*m).regTypes[ar].typeIdx), "f32")) {
                                vex_a64_fcvt_s_d(b, fprIdx, fprIdx);
                            }
                            fprIdx = fprIdx + 1u;
                        } else {
                            vex_a64_ldr_x_off(b, 16u, 29u, st.argSlotsOff + ai * 16u, 17u);
                            vex_a64_str_x_off(b, 16u, 31u, extStackOff, 17u);
                            extStackOff = extStackOff + 8u;
                        }
                    } else if (isVexAbi && ar < rc && (st.kinds[ar] == 2u || st.kinds[ar] == 4u)) {
                        if (gprIdx + 1u < 8u) {
                            vex_a64_ldr_x_off(b, gprIdx, 29u, st.argSlotsOff + ai * 16u, 17u);
                            vex_a64_ldr_x_off(b, gprIdx + 1u, 29u, st.argSlotsOff + ai * 16u + 8u, 17u);
                            gprIdx = gprIdx + 2u;
                        } else {
                            gprIdx = 8u;
                            vex_a64_ldr_x_off(b, 16u, 29u, st.argSlotsOff + ai * 16u, 17u);
                            vex_a64_str_x_off(b, 16u, 31u, extStackOff, 17u);
                            vex_a64_ldr_x_off(b, 16u, 29u, st.argSlotsOff + ai * 16u + 8u, 17u);
                            vex_a64_str_x_off(b, 16u, 31u, extStackOff + 8u, 17u);
                            extStackOff = extStackOff + 16u;
                        }
                    } else if (ar < rc && st.kinds[ar] == 5u) {
                        if (gprIdx < 8u) {
                            vex_a64_ldr_x_off(b, gprIdx, 29u, st.argSlotsOff + ai * 16u + 8u, 17u);
                            gprIdx = gprIdx + 1u;
                        } else {
                            vex_a64_ldr_x_off(b, 16u, 29u, st.argSlotsOff + ai * 16u + 8u, 17u);
                            vex_a64_str_x_off(b, 16u, 31u, extStackOff, 17u);
                            extStackOff = extStackOff + 8u;
                        }
                    } else {
                        if (gprIdx < 8u) {
                            vex_a64_ldr_x_off(b, gprIdx, 29u, st.argSlotsOff + ai * 16u, 17u);
                            gprIdx = gprIdx + 1u;
                        } else {
                            vex_a64_ldr_x_off(b, 16u, 29u, st.argSlotsOff + ai * 16u, 17u);
                            vex_a64_str_x_off(b, 16u, 31u, extStackOff, 17u);
                            extStackOff = extStackOff + 8u;
                        }
                    }
                }
                vex_m_emit_bl_extern(mc, b, symIdx);
                if (extStackBytes > 0u) {
                    vex_a64_add_sp(b, extStackBytes, 16u);
                }
                if (dst < rc) {
                    if (isVexAbi && (st.kinds[dst] == 2u || st.kinds[dst] == 4u)) {
                        vex_m_store_pair_x0_x1(b, &st, dst);
                    } else {
                        if (st.kinds[dst] == 3u) {
                            if ((*m).regTypes &&
                                vex_cstr_eq(vex_m_name(unit, (*m).regTypes[dst].typeIdx), "f32")) {
                                vex_a64_fcvt_d_s(b, 0u, 0u);
                            }
                            vex_m_store_fp(b, &st, dst, 0u);
                        } else {
                            if ((*m).regTypes) {
                                const char * rt = vex_m_name(unit, (*m).regTypes[dst].typeIdx);
                                if (vex_cstr_eq(rt, "i32")) {
                                    vex_a64_sxtw(b, 0u, 0u);
                                } else if (vex_cstr_eq(rt, "i16")) {
                                    vex_a64_sxth(b, 0u, 0u);
                                } else if (vex_cstr_eq(rt, "i8")) {
                                    vex_a64_sxtb(b, 0u, 0u);
                                } else if (vex_cstr_eq(rt, "u32")) {
                                    vex_a64_uxtw(b, 0u, 0u);
                                } else if (vex_cstr_eq(rt, "u16")) {
                                    vex_a64_uxth(b, 0u, 0u);
                                } else if (vex_cstr_eq(rt, "u8") || vex_cstr_eq(rt, "utf8")) {
                                    vex_a64_uxtb(b, 0u, 0u);
                                }
                            }
                            vex_m_store_sv(b, &st, st.vregToSvLo[dst], 0u);
                            if (st.kinds[dst] == 2u && st.vregToSvHi[dst] != 0xFFFFFFFFu) {
                                vex_m_emit_bl_stub(mc, b, 0u);
                                vex_m_store_sv(b, &st, st.vregToSvHi[dst], 0u);
                            }
                        }
                    }
                }
                callArgCount = 0u;
                break;
            }

            case VEX_OP_JMP_VAL:
                if (dst < (*m).labelCount) {
                    u32 idx = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_m_add_patch(&st, idx, dst, 0u, 0u, 0u);
                }
                break;

            case VEX_OP_BR_IF_FALSE_VAL:
                if (dst < (*m).labelCount && a < rc) {
                    u32 ra = vex_m_load_truthy(b, &st, a, 9u);
                    u32 idx = vex_a64_pos(b);
                    vex_a64_cbz(b, ra, 0);
                    vex_m_add_patch(&st, idx, dst, 2u, 0u, (u8) ra);
                }
                break;

            case VEX_OP_RET_VAL:
                if (a < rc) {
                    if (vex_m_is_pair_kind(st.kinds[a]) &&
                        st.vregToSvLo[a] != 0xFFFFFFFFu &&
                        st.vregToSvHi[a] != 0xFFFFFFFFu) {
                        u32 loR = vex_m_load_sv(b, &st, st.vregToSvLo[a], 9u);
                        if (loR != 9u) {
                            vex_a64_mov_reg(b, 9u, loR);
                        }
                        u32 hiR = vex_m_load_sv(b, &st, st.vregToSvHi[a], 10u);
                        if (hiR != 10u) {
                            vex_a64_mov_reg(b, 10u, hiR);
                        }
                        vex_a64_mov_reg(b, 0u, 9u);
                        vex_a64_mov_reg(b, 1u, 10u);
                    } else {
                        vex_m_load_vreg_into(b, &st, a, 0u);
                    }
                } else {
                    vex_a64_movz(b, 0u, 0u, 0u);
                }
                {
                    u32 idx = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_m_add_patch(&st, idx, st.epilogueLabel, 0u, 0u, 0u);
                }
                break;

            case VEX_OP_RET_VOID_VAL:
                vex_a64_movz(b, 0u, 0u, 0u);
                {
                    u32 idx = vex_a64_pos(b);
                    vex_a64_b(b, 0);
                    vex_m_add_patch(&st, idx, st.epilogueLabel, 0u, 0u, 0u);
                }
                break;

            case VEX_OP_TRAP_VAL:
                vex_m_emit_bl_stub(mc, b, 10u);
                break;

            default:
                fprintf(stderr, "error: [vex-macho]: unsupported opcode 0x%02x in standalone Mach-O emitter\n", (u32) op);
                (*mc).failed = true;
                return false;
        }
    }

    st.labelOffs[st.epilogueLabel] = vex_a64_pos(b);
    if (((*m).flags & VEX_CFN_SCRUB_FRAME) != 0u) {
        u32 scrubBytes = (st.frameBytes > saveBytes) ? ((st.frameBytes - saveBytes) & ~15u) : 0u;
        if (scrubBytes > 0u) {
            if (saveBytes <= 4095u) {
                vex_a64_add_imm(b, 16u, 31u, saveBytes);
            } else {
                vex_a64_mov_imm64(b, 16u, (u64) saveBytes);
                vex_a64_add_reg(b, 16u, 31u, 16u);
            }
            vex_a64_mov_imm64(b, 17u, (u64) scrubBytes);
            u32 scrubLoop = vex_a64_pos(b);
            vex_a64_stp_off(b, 31u, 31u, 16u, 0);
            vex_a64_add_imm(b, 16u, 16u, 16u);
            vex_a64_sub_imm(b, 17u, 17u, 16u);
            vex_a64_cbnz(b, 17u, (i32) scrubLoop - (i32) vex_a64_pos(b));
        }
        vex_a64_movz(b, 9u, 0u, 0u);
        vex_a64_movz(b, 10u, 0u, 0u);
        vex_a64_movz(b, 11u, 0u, 0u);
        vex_a64_movz(b, 12u, 0u, 0u);
        vex_a64_movz(b, 13u, 0u, 0u);
        vex_a64_movz(b, 14u, 0u, 0u);
        vex_a64_movz(b, 15u, 0u, 0u);
        vex_a64_movz(b, 16u, 0u, 0u);
        vex_a64_movz(b, 17u, 0u, 0u);
    }
    if (!st.framelessLeaf) {
        u32 off = 16u;
        for (u32 i = 0u; i < st.savedGprCount; i = i + 2u) {
            u32 r1 = st.savedGprList[i];
            u32 r2 = (i + 1u < st.savedGprCount) ? st.savedGprList[i + 1u] : 31u;
            vex_a64_ldp_off(b, r1, r2, 31u, (i32) off);
            off = off + 16u;
        }
        for (u32 i = 0u; i < st.savedFprCount; i = i + 2u) {
            u32 f1 = st.savedFprList[i];
            if (i + 1u < st.savedFprCount) {
                vex_a64_ldp_d_off(b, f1, st.savedFprList[i + 1u], 31u, (i32) off);
            } else {
                vex_a64_ldr_d_off(b, f1, 31u, off, 16u);
            }
            off = off + 16u;
        }
        vex_a64_ldp_off(b, 29u, 30u, 31u, 0);
        vex_a64_add_sp(b, st.frameBytes, 16u);
    }
    vex_a64_ret(b);
    if (st.hasColdTrap) {
        st.labelOffs[st.coldTrapLabel] = vex_a64_pos(b);
        vex_m_emit_bl_stub(mc, b, 10u);
    }

    for (u32 pi = 0u; pi < st.patchCount; pi++) {
        VexArm64Patch *p = &st.patches[pi];
        u32 tgt = st.labelOffs[(*p).targetId];
        if ((*p).kind == 0u) {
            vex_a64_patch_b(b, (*p).instrIdx, tgt);
        } else if ((*p).kind == 1u) {
            vex_a64_patch_bcond(b, (*p).instrIdx, tgt);
        } else if ((*p).kind == 2u) {
            vex_a64_patch_cbz(b, (*p).instrIdx, tgt);
        }
    }
    for (u32 jp = 0u; jp < jtPendCount; jp++) {
        if (!jtPend[jp].byPc && jtPend[jp].targetId < (*m).labelCount) {
            (*mc).jtTargets[jtPend[jp].jtEntryIdx] = st.labelOffs[jtPend[jp].targetId];
        }
    }

method_cleanup:
    if (callArgRegs != stackCallArgRegs) {
        free(callArgRegs);
    }
    free(skipPc);
    free(jtPend);
    free(st.kinds);
    free(st.defCount);
    free(st.isConst);
    free(st.constVal);
    free(st.isDeadConst);
    free(st.vregToSvLo);
    free(st.vregToSvHi);
    free(st.stackSlice);
    free(st.stackSliceOff);
    free(st.stackSliceBytes);
    free(st.stackObj);
    free(st.stackObjOff);
    free(st.stackObjBytes);
    free(st.svs);
    free(st.labelRefs);
    free(st.labelOffs);
    free(st.patches);
    free(optInstrs);
    free(optRegTypes);
    free(optLabelPcs);
    return true;
}

static u32 vex_m_stub_off(const VexMachoStubs *s, u32 id)
{
    switch (id) {
        case 0u: return (*s).strlenOff;
        case 1u: return (*s).streqOff;
        case 2u: return (*s).allocOff;
        case 3u: return (*s).freeOff;
        case 4u: return (*s).nanosOff;
        case 5u: return (*s).writeCstrOff;
        case 6u: return (*s).writeU64Off;
        case 7u: return (*s).writeI64Off;
        case 8u: return (*s).writeBoolOff;
        case 9u: return (*s).writeNlOff;
        case 11u: return (*s).writeF64Off;
        case 12u: return (*s).fix64DivOff;
        case 13u: return (*s).splitLineOff;
        case 14u: return (*s).u64ToStrOff;
        case 15u: return (*s).i64ToStrOff;
        case 16u: return (*s).strAppendOff;
        case 17u: return (*s).strReserveOff;
        case 18u: return (*s).strDeconOff;
        case 19u: return (*s).bitsToStrOff;
        case 20u: return (*s).classFindOff;
        case 21u: return (*s).classIsInstOff;
        case 22u: return (*s).classFieldsOff;
        case 23u: return (*s).classStrSliceOff;
        case 24u: return (*s).soaAllocOff;
        case 25u: return (*s).soaFindColOff;
        case 26u: return (*s).soaCopyOff;
        default: return (*s).trapOff;
    }
}

static fn vex_m_write_seg64(u8 *p, const char * name, u64 vmaddr, u64 vmsize, u64 fileoff, u64 filesize,
                            u32 maxprot, u32 initprot, u32 nsects, u32 cmdsize)
{
    memset(p, 0, cmdsize);
    vex_wr_u32_le(p + 0, 0x19u);
    vex_wr_u32_le(p + 4, cmdsize);
    memcpy(p + 8, name, strlen(name));
    vex_wr_u64_le(p + 24, vmaddr);
    vex_wr_u64_le(p + 32, vmsize);
    vex_wr_u64_le(p + 40, fileoff);
    vex_wr_u64_le(p + 48, filesize);
    vex_wr_u32_le(p + 56, maxprot);
    vex_wr_u32_le(p + 60, initprot);
    vex_wr_u32_le(p + 64, nsects);
}

static fn vex_m_write_sect64(u8 *p, const char * sect, const char * seg, u64 addr, u64 size, u32 offset,
                             u32 align, u32 flags)
{
    memset(p, 0, 80);
    memcpy(p + 0, sect, strlen(sect));
    memcpy(p + 16, seg, strlen(seg));
    vex_wr_u64_le(p + 32, addr);
    vex_wr_u64_le(p + 40, size);
    vex_wr_u32_le(p + 48, offset);
    vex_wr_u32_le(p + 52, align);
    vex_wr_u32_le(p + 64, flags);
}

/**
 * Computes the set of methods transitively reachable from `rootIdx` via direct calls,
 * virtual/subclass overrides, and `CONST_FN` function-pointer references.
 * @param mc      populated Mach-O context with loaded units and method table
 * @param rootIdx global method index of the entry point (`main`)
 * @return heap-allocated reachability byte array (`1u` = reachable), or `nullptr` on OOM
 */
static u8 *vex_m_mark_reachable_methods(const VexMachoCtx *mc, u32 rootIdx)
{
    if (!mc || (*mc).methodCount == 0u || rootIdx >= (*mc).methodCount) {
        return nullptr;
    }
    u8 *reach = (u8 *) calloc((*mc).methodCount, 1u);
    u32 *queue = (u32 *) malloc((bytes) (*mc).methodCount * sizeof(u32));
    if (!reach || !queue) {
        free(reach);
        free(queue);
        return nullptr;
    }
    u32 qHead = 0u;
    u32 qTail = 0u;
    reach[rootIdx] = 1u;
    queue[qTail++] = rootIdx;
    while (qHead < qTail) {
        u32 cur = queue[qHead++];
        const VexVmUnit *unit = (*mc).mUnits[cur];
        const VexVmMethod *m = (*mc).methods[cur];
        if (!unit || !m || !(*m).instrs) {
            continue;
        }
        u32 callArgCount = 0u;
        for (u32 pc = 0u; pc < (*m).instrCount; pc++) {
            const VexVmInstr *ins = &(*m).instrs[pc];
            u8 op = (*ins).op;
            if (op == VEX_OP_ARG_VAL) {
                if ((u32) ((*ins).dst + 1u) > callArgCount) {
                    callArgCount = (u32) ((*ins).dst + 1u);
                }
            } else if (op == VEX_OP_CALL_LOCAL_VAL || op == VEX_OP_CALL_CLASS_VAL) {
                bool isCls = (op == VEX_OP_CALL_CLASS_VAL);
                const char * clsN = isCls ? vex_m_name(unit, (*ins).a) : nullptr;
                const char * fnN = vex_m_name(unit, isCls ? (*ins).b : (*ins).a);
                u32 nArgs = isCls ? (u32) (*ins).d : (u32) (*ins).c;
                if (nArgs > callArgCount) {
                    nArgs = callArgCount;
                }
                u32 tgt = vex_m_find_method(mc, unit, clsN, fnN, nArgs);
                if (tgt < (*mc).methodCount && reach[tgt] == 0u) {
                    reach[tgt] = 1u;
                    queue[qTail++] = tgt;
                }
                const char * baseCls = isCls ? clsN : ((*unit).className);
                if (baseCls && baseCls[0] != '\0' && fnN && !vex_cstr_eq(fnN, "construct") &&
                    strncmp(fnN, "construct__ov", 13u) != 0 && nArgs >= 1u) {
                    for (u32 ui = 0u; ui < (*mc).unitCount; ui++) {
                        const VexVmUnit *su = (*mc).units[ui];
                        if (!su || !(*su).className || (*su).className[0] == '\0') {
                            continue;
                        }
                        if (!vex_m_unit_inherits_from(mc, su, baseCls)) {
                            continue;
                        }
                        u32 subTgt = vex_m_find_method_in_chain(mc, su, fnN, nArgs);
                        if (subTgt < (*mc).methodCount && reach[subTgt] == 0u) {
                            reach[subTgt] = 1u;
                            queue[qTail++] = subTgt;
                        }
                    }
                }
                callArgCount = 0u;
            } else if (op == VEX_OP_CALL_BUILTIN_VAL ||
                       op == VEX_OP_CALL_EXTERN_VAL || op == VEX_OP_CALL_INDIRECT_VAL) {
                callArgCount = 0u;
            } else if (op == VEX_OP_CALL_CAP_VAL) {
                u32 capArity = 0u;
                const char *mName = vex_m_gpu_cap_method_name((*ins).a, &capArity);
                if (mName) {
                    u32 tgt = vex_m_find_method(mc, unit, "Metal", mName, capArity);
                    if (tgt < (*mc).methodCount && reach[tgt] == 0u) {
                        reach[tgt] = 1u;
                        queue[qTail++] = tgt;
                    }
                }
                callArgCount = 0u;
            } else if (op == VEX_OP_GPU_FROM_DISCRETE_VAL) {
                u32 pipeIdx = vex_m_find_method(mc, unit, "Metal", "computePipelineCreate", 3u);
                if (pipeIdx < (*mc).methodCount && reach[pipeIdx] == 0u) {
                    reach[pipeIdx] = 1u;
                    queue[qTail++] = pipeIdx;
                }
                callArgCount = 0u;
            } else if (op == VEX_OP_CONST_FN_VAL && (*ins).a != 0xFFFFu && (u32) (*ins).b < (*unit).methodCount) {
                const VexVmMethod *targetM = &(*unit).methods[(*ins).b];
                for (u32 gi = 0u; gi < (*mc).methodCount; gi++) {
                    if ((*mc).mUnits[gi] == unit && (*mc).methods[gi] == targetM) {
                        if (reach[gi] == 0u) {
                            reach[gi] = 1u;
                            queue[qTail++] = gi;
                        }
                        break;
                    }
                }
            }
        }
    }
    free(queue);
    return reach;
}

bool vex_macho_emit_vexc_file_ex(const char *vexcPath, const char *outPath,
                                 bool untrusted,
                                 const char *const *extraVexcPaths, uint32_t extraCount,
                                 const char *const *searchDirs, uint32_t searchDirCount)
{
    if (!vexcPath || !outPath) {
        return false;
    }
    vex_runtime_init();
    VexArena *arena = vex_arena_create((bytes) 32u * 1024u * 1024u, 4096u);
    if (!arena) {
        vex_runtime_shutdown();
        return false;
    }
    VexJitContext *loader = vex_jit_create(arena);
    VexVmUnit *mainUnit = nullptr;
    bool loaded = loader && vex_jit_load_unit_file(loader, arena, vexcPath,
                                                   (const char *const *) searchDirs, (u32) searchDirCount, &mainUnit);
    for (u32 i = 0u; loaded && i < (u32) extraCount; i++) {
        if (extraVexcPaths && extraVexcPaths[i]) {
            VexVmUnit *eu = nullptr;
            if (!vex_jit_load_unit_file(loader, arena, extraVexcPaths[i],
                                        (const char *const *) searchDirs, (u32) searchDirCount, &eu)) {
                loaded = false;
            }
        }
    }
    if (!loaded || !mainUnit) {
        fprintf(stderr, "error: [vex-macho]: failed to load '%s'\n", vexcPath);
        vex_jit_destroy(loader);
        vex_arena_destroy(arena);
        vex_runtime_shutdown();
        return false;
    }
    if (untrusted) {
        for (u32 ui = 0u; ui < (*loader).unitCount; ui++) {
            vex_vm_strip_proof_flags((*loader).units[ui]);
        }
    }
    for (u32 di = 0u; di < (*mainUnit).depCount; di++) {
        const VexVmDep *dep = &(*mainUnit).deps[di];
        if ((*dep).kind != 0u || !(*dep).path || !(*dep).alias || (*dep).alias[0] == '\0') {
            continue;
        }
        const char *depBase = strrchr((*dep).path, '/');
        depBase = depBase ? depBase + 1 : (*dep).path;
        for (u32 ui = 0u; ui < (*loader).unitCount; ui++) {
            VexVmUnit *eu = (*loader).units[ui];
            if (!eu || eu == mainUnit || !(*eu).loadedPath) {
                continue;
            }
            const char *euBase = strrchr((*eu).loadedPath, '/');
            euBase = euBase ? euBase + 1 : (*eu).loadedPath;
            if (strcmp(euBase, depBase) == 0) {
                (*eu).symbolPrefix = (*dep).alias;
                break;
            }
        }
    }

    VexMachoCtx mc;
    memset(&mc, 0, sizeof(mc));
    mc.units = (*loader).units;
    mc.unitCount = (*loader).unitCount;
    mc.unitModVarBase = (u32 *) calloc(mc.unitCount + 1u, sizeof(u32));
    u32 totalMv = 0u;
    u32 totalM = 0u;
    for (u32 ui = 0u; ui < mc.unitCount; ui++) {
        mc.unitModVarBase[ui] = totalMv;
        totalMv = totalMv + (*mc.units[ui]).modVarCount;
        totalM = totalM + (*mc.units[ui]).methodCount;
    }
    mc.mUnits = (const VexVmUnit **) calloc(totalM + 1u, sizeof(VexVmUnit *));
    mc.methods = (const VexVmMethod **) calloc(totalM + 1u, sizeof(VexVmMethod *));
    mc.methodOffs = (u32 *) calloc(totalM + 1u, sizeof(u32));
    mc.methodCount = totalM;

    u32 g = 0u;
    for (u32 ui = 0u; ui < mc.unitCount; ui++) {
        const VexVmUnit *u = mc.units[ui];
        for (u32 mi = 0u; mi < (*u).methodCount; mi++) {
            mc.mUnits[g] = u;
            mc.methods[g] = &(*u).methods[mi];
            g = g + 1u;
        }
    }

    u32 mainIdx = vex_m_find_method(&mc, mainUnit, nullptr, "main", 0xFFFFFFFFu);
    if (mainIdx == 0xFFFFFFFFu) {
        fprintf(stderr, "error: [vex-macho]: no 'main' method found in '%s'\n", vexcPath);
        free(mc.unitModVarBase);
        free(mc.mUnits);
        free(mc.methods);
        free(mc.methodOffs);
        vex_jit_destroy(loader);
        vex_arena_destroy(arena);
        vex_runtime_shutdown();
        return false;
    }

    mc.trapStrIdx = vex_m_intern_str(&mc, "vex trap\n");
    mc.trueStrIdx = vex_m_intern_str(&mc, "true");
    mc.falseStrIdx = vex_m_intern_str(&mc, "false");
    mc.nlStrIdx = vex_m_intern_str(&mc, "\n");
    mc.dotStrIdx = vex_m_intern_str(&mc, ".");
    vex_m_build_reflect_blob(&mc);

    VexArm64Buf buf;
    vex_a64_buf_init(&buf);

    mc.stubs.entryOff = vex_a64_pos(&buf);
    vex_a64_stp_pre(&buf, 29u, 30u, 31u, -48);
    vex_a64_mov_sp(&buf, 29u, 31u);
    vex_a64_stp_off(&buf, 19u, 20u, 31u, 16);
    vex_a64_stp_off(&buf, 21u, 22u, 31u, 32);
    vex_a64_mov_reg(&buf, 19u, 0u);
    vex_a64_mov_reg(&buf, 20u, 1u);
    vex_m_emit_adrp_data(&mc, &buf, 9u, 0u);
    vex_m_emit_adrp_bss(&mc, &buf, 10u, 0u);
    vex_a64_mov_imm64(&buf, 11u, VEX_MACHO_ARENA_BSS_SIZE);
    vex_a64_add_reg(&buf, 11u, 10u, 11u);
    vex_a64_stp_off(&buf, 10u, 11u, 9u, 0);
    vex_a64_movz(&buf, 12u, 4u, 0u);
    vex_a64_str_x(&buf, 12u, 9u, 24u);
    if ((*mc.methods[mainIdx]).paramCount >= 1u) {
        vex_a64_cmp_imm(&buf, 19u, 0u);
        u32 noArgsBr = vex_a64_pos(&buf);
        vex_a64_b_cond(&buf, VEX_A64_LE, 0);
        vex_a64_lsl_imm64(&buf, 0u, 19u, 4u);
        vex_m_emit_bl_stub(&mc, &buf, 2u);
        vex_a64_mov_reg(&buf, 21u, 0u);
        vex_a64_movz(&buf, 22u, 0u, 0u);
        u32 argLoop = vex_a64_pos(&buf);
        vex_a64_cmp_reg(&buf, 22u, 19u);
        u32 argDone = vex_a64_pos(&buf);
        vex_a64_b_cond(&buf, VEX_A64_HS, 0);
        vex_a64_ldr_x_reg_lsl3(&buf, 0u, 20u, 22u);
        vex_m_emit_bl_stub(&mc, &buf, 0u);
        vex_a64_ldr_x_reg_lsl3(&buf, 9u, 20u, 22u);
        vex_a64_lsl_imm64(&buf, 10u, 22u, 4u);
        vex_a64_add_reg(&buf, 10u, 21u, 10u);
        vex_a64_stp_off(&buf, 9u, 0u, 10u, 0);
        vex_a64_add_imm(&buf, 22u, 22u, 1u);
        vex_a64_b(&buf, (i32) argLoop - (i32) vex_a64_pos(&buf));
        vex_a64_patch_bcond(&buf, argDone, vex_a64_pos(&buf));
        vex_a64_mov_reg(&buf, 0u, 21u);
        vex_a64_mov_reg(&buf, 1u, 19u);
        u32 argsReady = vex_a64_pos(&buf);
        vex_a64_b(&buf, 0);
        vex_a64_patch_bcond(&buf, noArgsBr, vex_a64_pos(&buf));
        vex_a64_movz(&buf, 0u, 0u, 0u);
        vex_a64_movz(&buf, 1u, 0u, 0u);
        vex_a64_patch_b(&buf, argsReady, vex_a64_pos(&buf));
    }
    vex_m_emit_bl_method(&mc, &buf, mainIdx);
    vex_a64_ldp_off(&buf, 19u, 20u, 31u, 16);
    vex_a64_ldp_off(&buf, 21u, 22u, 31u, 32);
    vex_a64_ldp_post(&buf, 29u, 30u, 31u, 48);
    vex_a64_ret(&buf);

    u8 *reach = vex_m_mark_reachable_methods(&mc, mainIdx);
    mc.usesSoa = false;
    mc.usesTrace = false;
    for (u32 mi = 0u; mi < mc.methodCount; mi++) {
        if (reach && reach[mi] == 0u) {
            continue;
        }
        const VexVmUnit *mu = mc.mUnits[mi];
        const VexVmMethod *mm = mc.methods[mi];
        for (u32 pc = 0u; mm && pc < (*mm).instrCount; pc++) {
            u8 op = (*mm).instrs[pc].op;
            if (op == VEX_OP_ALLOC_SLICE_VAL && (*mm).instrs[pc].d == 1u) {
                mc.usesSoa = true;
            } else if (op == VEX_OP_CALL_EXTERN_VAL) {
                const char *en = vex_m_name(mu, (*mm).instrs[pc].a);
                if (en && (vex_cstr_eq(en, "vex_trace_depth") ||
                           vex_cstr_eq(en, "vex_trace_frame_file") ||
                           vex_cstr_eq(en, "vex_trace_frame_class") ||
                           vex_cstr_eq(en, "vex_trace_frame_method") ||
                           vex_cstr_eq(en, "vex_trace_frame_line") ||
                           vex_cstr_eq(en, "vex_trace_frame_col"))) {
                    mc.usesTrace = true;
                }
            }
        }
    }
    vex_m_emit_stubs(&mc, &buf);

    bool ok = true;
    for (u32 mi = 0u; ok && mi < mc.methodCount; mi++) {
        if (reach && reach[mi] == 0u) {
            continue;
        }
        if (!vex_m_compile_method(&mc, &buf, mi)) {
            ok = false;
        }
    }
    free(reach);

    if (ok && mc.extSymCount > 0u) {
        fprintf(stderr, "error: [vex-macho]: external C symbol '%s' requires relocatable object output (use 'vexc obj' or 'vexc build --native')\n",
                mc.extSyms[0]);
        ok = false;
    }

    if (!ok || mc.failed || buf.oom) {
        vex_a64_buf_free(&buf);
        free(mc.reflectBlob);
        free(mc.strs);
        free(mc.adrps);
        free(mc.bls);
        free(mc.jts);
        free(mc.jtTargets);
        free(mc.extSyms);
        free(mc.unitModVarBase);
        free(mc.mUnits);
        free(mc.methods);
        free(mc.methodOffs);
        vex_jit_destroy(loader);
        vex_arena_destroy(arena);
        vex_runtime_shutdown();
        return false;
    }

    (void) vex_macho_trim_code(&mc, &buf);

    for (u32 pi = 0u; pi < mc.blCount; pi++) {
        u32 idx = mc.bls[pi].instrIdx;
        u32 tgt = (mc.bls[pi].targetKind == 0u)
                      ? vex_m_stub_off(&mc.stubs, mc.bls[pi].targetIdx)
                      : mc.methodOffs[mc.bls[pi].targetIdx];
        vex_a64_patch_bl(&buf, idx, tgt);
    }

    u32 nCmds = 15u;
    u32 cmdPageZero = 72u;
    u32 cmdText = 72u + 80u * 2u;
    u32 cmdData = 72u + 80u * 2u;
    u32 cmdLinkedit = 72u;
    u32 cmdFixups = 16u;
    u32 cmdExports = 16u;
    u32 cmdSymtab = 24u;
    u32 cmdDysymtab = 80u;
    u32 cmdDylinker = 32u;
    u32 cmdUuid = 24u;
    u32 cmdBuild = 24u;
    u32 cmdSrcVer = 16u;
    u32 cmdMain = 24u;
    u32 cmdDylib = 56u;
    u32 cmdSig = 16u;
    u32 sizeOfCmds = cmdPageZero + cmdText + cmdData + cmdLinkedit + cmdFixups + cmdExports +
                     cmdSymtab + cmdDysymtab + cmdDylinker + cmdUuid + cmdBuild + cmdSrcVer +
                     cmdMain + cmdDylib + cmdSig;

    u32 codeStartOff = (u32) vex_m_align_up(32u + sizeOfCmds, 16u);
    u32 codeBytes = buf.len * 4u;
    u32 jtabStartOff = codeStartOff + codeBytes;
    u32 jtabBytes = mc.jtEntryCount * 4u;
    u32 cstrStartOff = jtabStartOff + jtabBytes;
    u32 reflectStartOff = (u32) vex_m_align_up((u64) cstrStartOff + (u64) mc.strBytes, 8u);
    u32 textEndOff = reflectStartOff + mc.reflectBytes;
    u32 textFileSize = (u32) vex_m_align_up(textEndOff, VEX_MACHO_PAGE_SIZE);

    u64 dataVmAddr = VEX_MACHO_TEXT_VMADDR + textFileSize;
    u32 dataFileOff = textFileSize;
    u32 dataFileSize = (u32) vex_m_align_up(VEX_MACHO_DATA_HEADER_BYTES + (u64) totalMv * 16u, VEX_MACHO_PAGE_SIZE);
    u64 bssVmAddr = dataVmAddr + dataFileSize;
    u64 dataVmSize = (u64) dataFileSize + VEX_MACHO_ARENA_BSS_SIZE;

    for (u32 ai = 0u; ai < mc.adrpCount; ai++) {
        VexMachoAdrpFix *af = &mc.adrps[ai];
        u64 instrVm = VEX_MACHO_TEXT_VMADDR + codeStartOff + (u64) (*af).instrIdx * 4u;
        u64 targetVm = 0u;
        if ((*af).targetKind == 0u) {
            targetVm = VEX_MACHO_TEXT_VMADDR + cstrStartOff + (*af).targetOff;
        } else if ((*af).targetKind == 1u) {
            targetVm = dataVmAddr + (*af).targetOff;
        } else if ((*af).targetKind == 2u) {
            targetVm = bssVmAddr + (*af).targetOff;
        } else if ((*af).targetKind == 4u) {
            targetVm = VEX_MACHO_TEXT_VMADDR + jtabStartOff + (*af).targetOff;
        } else if ((*af).targetKind == 5u) {
            targetVm = VEX_MACHO_TEXT_VMADDR + reflectStartOff + (*af).targetOff;
        } else {
            targetVm = VEX_MACHO_TEXT_VMADDR + codeStartOff + (u64) mc.methodOffs[(*af).targetOff] * 4u;
        }
        vex_a64_patch_adrp_add(&buf, (*af).instrIdx, (*af).rd, instrVm, targetVm);
    }

    const char *slash = strrchr(outPath, '/');
    const char * ident = slash ? (slash + 1) : outPath;
    u32 identLen = (u32) strlen(ident);

    u32 linkeditFileOff = dataFileOff + dataFileSize;
    u32 fixupsSize = 32u;
    u32 strtabOff = linkeditFileOff + fixupsSize;
    u32 strtabSize = 8u;
    u32 sigFileOff = (u32) vex_m_align_up(strtabOff + strtabSize, 16u);
    u32 nCodeSlots = (sigFileOff + 4095u) / 4096u;
    u32 cdHdrLen = 88u;
    u32 cdHashOff = cdHdrLen + identLen + 1u;
    u32 cdLen = cdHashOff + nCodeSlots * 32u;
    u32 sigSize = 20u + cdLen;
    u32 linkeditFileSize = (sigFileOff - linkeditFileOff) + sigSize;
    u64 linkeditVmSize = vex_m_align_up(linkeditFileSize, VEX_MACHO_PAGE_SIZE);
    u32 totalFileSize = sigFileOff + sigSize;

    u8 *img = (u8 *) calloc(totalFileSize, 1u);
    if (!img) {
        vex_a64_buf_free(&buf);
        free(mc.reflectBlob);
        free(mc.strs);
        free(mc.adrps);
        free(mc.bls);
        free(mc.jts);
        free(mc.jtTargets);
        free(mc.unitModVarBase);
        free(mc.mUnits);
        free(mc.methods);
        free(mc.methodOffs);
        vex_jit_destroy(loader);
        vex_arena_destroy(arena);
        vex_runtime_shutdown();
        return false;
    }

    vex_wr_u32_le(img + 0, 0xFEEDFACFu);
    vex_wr_u32_le(img + 4, 0x0100000Cu);
    vex_wr_u32_le(img + 8, 0u);
    vex_wr_u32_le(img + 12, 2u);
    vex_wr_u32_le(img + 16, nCmds);
    vex_wr_u32_le(img + 20, sizeOfCmds);
    vex_wr_u32_le(img + 24, 0x00200085u);
    vex_wr_u32_le(img + 28, 0u);

    u32 cur = 32u;
    vex_m_write_seg64(img + cur, "__PAGEZERO", 0u, VEX_MACHO_TEXT_VMADDR, 0u, 0u, 0u, 0u, 0u, cmdPageZero);
    cur = cur + cmdPageZero;

    vex_m_write_seg64(img + cur, "__TEXT", VEX_MACHO_TEXT_VMADDR, textFileSize, 0u, textFileSize, 5u, 5u, 2u, cmdText);
    vex_m_write_sect64(img + cur + 72u, "__text", "__TEXT", VEX_MACHO_TEXT_VMADDR + codeStartOff,
                       codeBytes, codeStartOff, 2u, 0x80000400u);
    vex_m_write_sect64(img + cur + 152u, "__cstring", "__TEXT", VEX_MACHO_TEXT_VMADDR + cstrStartOff,
                       mc.strBytes, cstrStartOff, 0u, 0x00000002u);
    cur = cur + cmdText;

    vex_m_write_seg64(img + cur, "__DATA", dataVmAddr, dataVmSize, dataFileOff, dataFileSize, 3u, 3u, 2u, cmdData);
    vex_m_write_sect64(img + cur + 72u, "__data", "__DATA", dataVmAddr, dataFileSize, dataFileOff, 3u, 0u);
    vex_m_write_sect64(img + cur + 152u, "__bss", "__DATA", bssVmAddr, VEX_MACHO_ARENA_BSS_SIZE, 0u, 4u, 1u);
    cur = cur + cmdData;

    vex_m_write_seg64(img + cur, "__LINKEDIT", bssVmAddr + VEX_MACHO_ARENA_BSS_SIZE, linkeditVmSize,
                      linkeditFileOff, linkeditFileSize, 1u, 1u, 0u, cmdLinkedit);
    cur = cur + cmdLinkedit;

    vex_wr_u32_le(img + cur + 0, 0x80000034u);
    vex_wr_u32_le(img + cur + 4, cmdFixups);
    vex_wr_u32_le(img + cur + 8, linkeditFileOff);
    vex_wr_u32_le(img + cur + 12, fixupsSize);
    cur = cur + cmdFixups;

    vex_wr_u32_le(img + cur + 0, 0x80000033u);
    vex_wr_u32_le(img + cur + 4, cmdExports);
    vex_wr_u32_le(img + cur + 8, strtabOff);
    vex_wr_u32_le(img + cur + 12, 0u);
    cur = cur + cmdExports;

    vex_wr_u32_le(img + cur + 0, 0x2u);
    vex_wr_u32_le(img + cur + 4, cmdSymtab);
    vex_wr_u32_le(img + cur + 8, strtabOff);
    vex_wr_u32_le(img + cur + 12, 0u);
    vex_wr_u32_le(img + cur + 16, strtabOff);
    vex_wr_u32_le(img + cur + 20, strtabSize);
    cur = cur + cmdSymtab;

    vex_wr_u32_le(img + cur + 0, 0xBu);
    vex_wr_u32_le(img + cur + 4, cmdDysymtab);
    cur = cur + cmdDysymtab;

    vex_wr_u32_le(img + cur + 0, 0xEu);
    vex_wr_u32_le(img + cur + 4, cmdDylinker);
    vex_wr_u32_le(img + cur + 8, 12u);
    memcpy(img + cur + 12u, "/usr/lib/dyld", 14u);
    cur = cur + cmdDylinker;

    u32 uuidCmdOff = cur;
    vex_wr_u32_le(img + cur + 0, 0x1Bu);
    vex_wr_u32_le(img + cur + 4, cmdUuid);
    cur = cur + cmdUuid;

    vex_wr_u32_le(img + cur + 0, 0x32u);
    vex_wr_u32_le(img + cur + 4, cmdBuild);
    vex_wr_u32_le(img + cur + 8, 1u);
    vex_wr_u32_le(img + cur + 12, 0x000E0000u);
    vex_wr_u32_le(img + cur + 16, 0x000E0000u);
    vex_wr_u32_le(img + cur + 20, 0u);
    cur = cur + cmdBuild;

    vex_wr_u32_le(img + cur + 0, 0x2Au);
    vex_wr_u32_le(img + cur + 4, cmdSrcVer);
    cur = cur + cmdSrcVer;

    vex_wr_u32_le(img + cur + 0, 0x80000028u);
    vex_wr_u32_le(img + cur + 4, cmdMain);
    vex_wr_u64_le(img + cur + 8, (u64) codeStartOff + (u64) mc.stubs.entryOff * 4u);
    vex_wr_u64_le(img + cur + 16, 0u);
    cur = cur + cmdMain;

    vex_wr_u32_le(img + cur + 0, 0xCu);
    vex_wr_u32_le(img + cur + 4, cmdDylib);
    vex_wr_u32_le(img + cur + 8, 24u);
    vex_wr_u32_le(img + cur + 12, 2u);
    vex_wr_u32_le(img + cur + 16, 0x054F2803u);
    vex_wr_u32_le(img + cur + 20, 0x00010000u);
    memcpy(img + cur + 24u, "/usr/lib/libSystem.B.dylib", 27u);
    cur = cur + cmdDylib;

    vex_wr_u32_le(img + cur + 0, 0x1Du);
    vex_wr_u32_le(img + cur + 4, cmdSig);
    vex_wr_u32_le(img + cur + 8, sigFileOff);
    vex_wr_u32_le(img + cur + 12, sigSize);

    memcpy(img + codeStartOff, buf.code, codeBytes);
    bool jtBoundsOk = true;
    for (u32 ji = 0u; ji < mc.jtCount; ji++) {
        u32 adrIdx = mc.jts[ji].adrIdx;
        u32 base = mc.jts[ji].entryBase;
        u32 cnt = mc.jts[ji].entryCount;
        if (adrIdx >= buf.len) {
            jtBoundsOk = false;
        }
        for (u32 k = 0u; k < cnt; k++) {
            u32 tgtIdx = mc.jtTargets[base + k];
            if (tgtIdx >= buf.len) {
                jtBoundsOk = false;
            }
            i32 byteDelta = ((i32) tgtIdx - (i32) adrIdx) * 4;
            vex_wr_u32_le(img + jtabStartOff + (base + k) * 4u, (u32) byteDelta);
        }
    }
    for (u32 si = 0u; si < mc.strCount; si++) {
        memcpy(img + cstrStartOff + mc.strs[si].off, mc.strs[si].text, mc.strs[si].len + 1u);
    }
    if (mc.reflectBlob && mc.reflectBytes > 0u) {
        memcpy(img + reflectStartOff, mc.reflectBlob, mc.reflectBytes);
    }
    for (u32 ui = 0u; ui < mc.unitCount; ui++) {
        const VexVmUnit *u = mc.units[ui];
        for (u32 mi = 0u; mi < (*u).modVarCount; mi++) {
            u32 mvOff = VEX_MACHO_DATA_HEADER_BYTES + (mc.unitModVarBase[ui] + mi) * 16u;
            vex_wr_u64_le(img + dataFileOff + mvOff, (*u).modVars[mi].initImm);
        }
    }

    u8 textHash[32];
    vex_sha256(img + codeStartOff, textEndOff - codeStartOff, textHash);
    memcpy(img + uuidCmdOff + 8u, textHash, 16u);

    u8 *fx = img + linkeditFileOff;
    vex_wr_u32_le(fx + 0, 0u);
    vex_wr_u32_le(fx + 4, 28u);
    vex_wr_u32_le(fx + 8, 32u);
    vex_wr_u32_le(fx + 12, 32u);
    vex_wr_u32_le(fx + 16, 0u);
    vex_wr_u32_le(fx + 20, 1u);
    vex_wr_u32_le(fx + 24, 0u);
    vex_wr_u32_le(fx + 28, 0u);

    u8 *sig = img + sigFileOff;
    vex_wr_u32_be(sig + 0, 0xFADE0CC0u);
    vex_wr_u32_be(sig + 4, sigSize);
    vex_wr_u32_be(sig + 8, 1u);
    vex_wr_u32_be(sig + 12, 0u);
    vex_wr_u32_be(sig + 16, 20u);

    u8 *cd = sig + 20u;
    vex_wr_u32_be(cd + 0, 0xFADE0C02u);
    vex_wr_u32_be(cd + 4, cdLen);
    vex_wr_u32_be(cd + 8, 0x00020400u);
    vex_wr_u32_be(cd + 12, 0x00020002u);
    vex_wr_u32_be(cd + 16, cdHashOff);
    vex_wr_u32_be(cd + 20, cdHdrLen);
    vex_wr_u32_be(cd + 24, 0u);
    vex_wr_u32_be(cd + 28, nCodeSlots);
    vex_wr_u32_be(cd + 32, sigFileOff);
    cd[36] = 32u;
    cd[37] = 2u;
    cd[38] = 0u;
    cd[39] = 12u;
    vex_wr_u64_be(cd + 64, 0u);
    vex_wr_u64_be(cd + 72, textFileSize);
    vex_wr_u64_be(cd + 80, 1u);
    memcpy(cd + cdHdrLen, ident, identLen + 1u);

    for (u32 slot = 0u; slot < nCodeSlots; slot++) {
        u32 start = slot * 4096u;
        u32 chunk = sigFileOff - start;
        if (chunk > 4096u) {
            chunk = 4096u;
        }
        vex_sha256(img + start, chunk, cd + cdHashOff + slot * 32u);
    }

    char verifyErr[160];
    verifyErr[0] = '\0';
    bool wrote = false;
    if (!jtBoundsOk) {
        fprintf(stderr, "[vex-verifier] Mach-O verification failed: jump table target outside __TEXT,__text\n");
    } else if (!vex_macho_verify_exec_buffer(img, totalFileSize, verifyErr, (u32) sizeof(verifyErr))) {
        fprintf(stderr, "[vex-verifier] Mach-O verification failed: %s\n", verifyErr);
    } else {
        wrote = vex_m_write_atomic(outPath, img, totalFileSize, true);
    }

    free(img);
    vex_a64_buf_free(&buf);
    free(mc.reflectBlob);
    free(mc.strs);
    free(mc.adrps);
    free(mc.bls);
    free(mc.jts);
    free(mc.jtTargets);
    free(mc.extSyms);
    free(mc.unitModVarBase);
    free(mc.mUnits);
    free(mc.methods);
    free(mc.methodOffs);
    vex_jit_destroy(loader);
    vex_arena_destroy(arena);
    vex_runtime_shutdown();
    return wrote;
}

bool vex_macho_emit_vexc_file(const char *vexcPath, const char *outPath,
                              const char *const *extraVexcPaths, uint32_t extraCount,
                              const char *const *searchDirs, uint32_t searchDirCount)
{
    return vex_macho_emit_vexc_file_ex(vexcPath, outPath, false,
                                       extraVexcPaths, extraCount,
                                       searchDirs, searchDirCount);
}

static fn vex_m_write_sect64_reloc(u8 *p, const char * sect, const char * seg, u64 addr, u64 size, u32 offset,
                                   u32 align, u32 reloff, u32 nreloc, u32 flags)
{
    vex_m_write_sect64(p, sect, seg, addr, size, offset, align, flags);
    vex_wr_u32_le(p + 56, reloff);
    vex_wr_u32_le(p + 60, nreloc);
}

static u32 vex_m_pack_reloc(u32 symnum, u32 pcrel, u32 length, u32 isExtern, u32 type)
{
    return (symnum & 0x00FFFFFFu) |
           ((pcrel & 1u) << 24u) |
           ((length & 3u) << 25u) |
           ((isExtern & 1u) << 27u) |
           ((type & 0xFu) << 28u);
}

static fn vex_m_write_nlist64(u8 *p, u32 strx, u8 ntype, u8 nsect, u16 ndesc, u64 nvalue)
{
    vex_wr_u32_le(p + 0, strx);
    p[4] = ntype;
    p[5] = nsect;
    p[6] = (u8) (ndesc & 0xFFu);
    p[7] = (u8) ((ndesc >> 8u) & 0xFFu);
    vex_wr_u64_le(p + 8, nvalue);
}

bool vex_macho_emit_obj_file_ex(const char *vexcPath, const char *outPath,
                                bool untrusted,
                                const char *const *extraVexcPaths, uint32_t extraCount,
                                const char *const *searchDirs, uint32_t searchDirCount)
{
    if (!vexcPath || !outPath) {
        return false;
    }
    vex_runtime_init();
    VexArena *arena = vex_arena_create((bytes) 32u * 1024u * 1024u, 4096u);
    if (!arena) {
        vex_runtime_shutdown();
        return false;
    }
    VexJitContext *loader = vex_jit_create(arena);
    VexVmUnit *mainUnit = nullptr;
    bool loaded = loader && vex_jit_load_unit_file(loader, arena, vexcPath,
                                                   (const char *const *) searchDirs, (u32) searchDirCount, &mainUnit);
    for (u32 i = 0u; loaded && i < (u32) extraCount; i++) {
        if (extraVexcPaths && extraVexcPaths[i]) {
            VexVmUnit *eu = nullptr;
            if (!vex_jit_load_unit_file(loader, arena, extraVexcPaths[i],
                                        (const char *const *) searchDirs, (u32) searchDirCount, &eu)) {
                loaded = false;
            }
        }
    }
    if (!loaded || !mainUnit) {
        fprintf(stderr, "error: [vex-obj]: failed to load '%s'\n", vexcPath);
        vex_jit_destroy(loader);
        vex_arena_destroy(arena);
        vex_runtime_shutdown();
        return false;
    }
    if (untrusted) {
        for (u32 ui = 0u; ui < (*loader).unitCount; ui++) {
            vex_vm_strip_proof_flags((*loader).units[ui]);
        }
    }
    for (u32 di = 0u; di < (*mainUnit).depCount; di++) {
        const VexVmDep *dep = &(*mainUnit).deps[di];
        if ((*dep).kind != 0u || !(*dep).path || !(*dep).alias || (*dep).alias[0] == '\0') {
            continue;
        }
        const char *depBase = strrchr((*dep).path, '/');
        depBase = depBase ? depBase + 1 : (*dep).path;
        for (u32 ui = 0u; ui < (*loader).unitCount; ui++) {
            VexVmUnit *eu = (*loader).units[ui];
            if (!eu || eu == mainUnit || !(*eu).loadedPath) {
                continue;
            }
            const char *euBase = strrchr((*eu).loadedPath, '/');
            euBase = euBase ? euBase + 1 : (*eu).loadedPath;
            if (strcmp(euBase, depBase) == 0) {
                (*eu).symbolPrefix = (*dep).alias;
                break;
            }
        }
    }

    VexMachoCtx mc;
    memset(&mc, 0, sizeof(mc));
    mc.units = (*loader).units;
    mc.unitCount = (*loader).unitCount;
    mc.unitModVarBase = (u32 *) calloc(mc.unitCount + 1u, sizeof(u32));
    u32 totalMv = 0u;
    u32 totalM = 0u;
    for (u32 ui = 0u; ui < mc.unitCount; ui++) {
        mc.unitModVarBase[ui] = totalMv;
        totalMv = totalMv + (*mc.units[ui]).modVarCount;
        totalM = totalM + (*mc.units[ui]).methodCount;
    }
    mc.mUnits = (const VexVmUnit **) calloc(totalM + 1u, sizeof(VexVmUnit *));
    mc.methods = (const VexVmMethod **) calloc(totalM + 1u, sizeof(VexVmMethod *));
    mc.methodOffs = (u32 *) calloc(totalM + 1u, sizeof(u32));
    mc.methodCount = totalM;

    u32 g = 0u;
    for (u32 ui = 0u; ui < mc.unitCount; ui++) {
        const VexVmUnit *u = mc.units[ui];
        for (u32 mi = 0u; mi < (*u).methodCount; mi++) {
            mc.mUnits[g] = u;
            mc.methods[g] = &(*u).methods[mi];
            g = g + 1u;
        }
    }

    u32 mainIdx = vex_m_find_method(&mc, mainUnit, nullptr, "main", 0xFFFFFFFFu);
    if (mainIdx == 0xFFFFFFFFu) {
        fprintf(stderr, "error: [vex-obj]: no 'main' method found in '%s'\n", vexcPath);
        free(mc.unitModVarBase);
        free(mc.mUnits);
        free(mc.methods);
        free(mc.methodOffs);
        vex_jit_destroy(loader);
        vex_arena_destroy(arena);
        vex_runtime_shutdown();
        return false;
    }

    mc.trapStrIdx = vex_m_intern_str(&mc, "vex trap\n");
    mc.trueStrIdx = vex_m_intern_str(&mc, "true");
    mc.falseStrIdx = vex_m_intern_str(&mc, "false");
    mc.nlStrIdx = vex_m_intern_str(&mc, "\n");
    mc.dotStrIdx = vex_m_intern_str(&mc, ".");
    vex_m_build_reflect_blob(&mc);

    VexArm64Buf buf;
    vex_a64_buf_init(&buf);

    mc.stubs.entryOff = vex_a64_pos(&buf);
    vex_a64_stp_pre(&buf, 29u, 30u, 31u, -48);
    vex_a64_mov_sp(&buf, 29u, 31u);
    vex_a64_stp_off(&buf, 19u, 20u, 31u, 16);
    vex_a64_stp_off(&buf, 21u, 22u, 31u, 32);
    vex_a64_mov_reg(&buf, 19u, 0u);
    vex_a64_mov_reg(&buf, 20u, 1u);
    vex_m_emit_adrp_data(&mc, &buf, 9u, 0u);
    vex_m_emit_adrp_bss(&mc, &buf, 10u, 0u);
    vex_a64_mov_imm64(&buf, 11u, VEX_MACHO_ARENA_BSS_SIZE);
    vex_a64_add_reg(&buf, 11u, 10u, 11u);
    vex_a64_stp_off(&buf, 10u, 11u, 9u, 0);
    vex_a64_movz(&buf, 12u, 4u, 0u);
    vex_a64_str_x(&buf, 12u, 9u, 24u);
    if ((*mc.methods[mainIdx]).paramCount >= 1u) {
        vex_a64_cmp_imm(&buf, 19u, 0u);
        u32 noArgsBr = vex_a64_pos(&buf);
        vex_a64_b_cond(&buf, VEX_A64_LE, 0);
        vex_a64_lsl_imm64(&buf, 0u, 19u, 4u);
        vex_m_emit_bl_stub(&mc, &buf, 2u);
        vex_a64_mov_reg(&buf, 21u, 0u);
        vex_a64_movz(&buf, 22u, 0u, 0u);
        u32 argLoop = vex_a64_pos(&buf);
        vex_a64_cmp_reg(&buf, 22u, 19u);
        u32 argDone = vex_a64_pos(&buf);
        vex_a64_b_cond(&buf, VEX_A64_HS, 0);
        vex_a64_ldr_x_reg_lsl3(&buf, 0u, 20u, 22u);
        vex_m_emit_bl_stub(&mc, &buf, 0u);
        vex_a64_ldr_x_reg_lsl3(&buf, 9u, 20u, 22u);
        vex_a64_lsl_imm64(&buf, 10u, 22u, 4u);
        vex_a64_add_reg(&buf, 10u, 21u, 10u);
        vex_a64_stp_off(&buf, 9u, 0u, 10u, 0);
        vex_a64_add_imm(&buf, 22u, 22u, 1u);
        vex_a64_b(&buf, (i32) argLoop - (i32) vex_a64_pos(&buf));
        vex_a64_patch_bcond(&buf, argDone, vex_a64_pos(&buf));
        vex_a64_mov_reg(&buf, 0u, 21u);
        vex_a64_mov_reg(&buf, 1u, 19u);
        u32 argsReady = vex_a64_pos(&buf);
        vex_a64_b(&buf, 0);
        vex_a64_patch_bcond(&buf, noArgsBr, vex_a64_pos(&buf));
        vex_a64_movz(&buf, 0u, 0u, 0u);
        vex_a64_movz(&buf, 1u, 0u, 0u);
        vex_a64_patch_b(&buf, argsReady, vex_a64_pos(&buf));
    }
    vex_m_emit_bl_method(&mc, &buf, mainIdx);
    vex_a64_ldp_off(&buf, 19u, 20u, 31u, 16);
    vex_a64_ldp_off(&buf, 21u, 22u, 31u, 32);
    vex_a64_ldp_post(&buf, 29u, 30u, 31u, 48);
    vex_a64_ret(&buf);

    u8 *reach = vex_m_mark_reachable_methods(&mc, mainIdx);
    mc.usesSoa = false;
    mc.usesTrace = false;
    for (u32 mi = 0u; mi < mc.methodCount; mi++) {
        if (reach && reach[mi] == 0u) {
            continue;
        }
        const VexVmUnit *mu = mc.mUnits[mi];
        const VexVmMethod *mm = mc.methods[mi];
        for (u32 pc = 0u; mm && pc < (*mm).instrCount; pc++) {
            u8 op = (*mm).instrs[pc].op;
            if (op == VEX_OP_ALLOC_SLICE_VAL && (*mm).instrs[pc].d == 1u) {
                mc.usesSoa = true;
            } else if (op == VEX_OP_CALL_EXTERN_VAL) {
                const char *en = vex_m_name(mu, (*mm).instrs[pc].a);
                if (en && (vex_cstr_eq(en, "vex_trace_depth") ||
                           vex_cstr_eq(en, "vex_trace_frame_file") ||
                           vex_cstr_eq(en, "vex_trace_frame_class") ||
                           vex_cstr_eq(en, "vex_trace_frame_method") ||
                           vex_cstr_eq(en, "vex_trace_frame_line") ||
                           vex_cstr_eq(en, "vex_trace_frame_col"))) {
                    mc.usesTrace = true;
                }
            }
        }
    }
    vex_m_emit_stubs(&mc, &buf);

    bool ok = true;
    for (u32 mi = 0u; ok && mi < mc.methodCount; mi++) {
        if (reach && reach[mi] == 0u) {
            continue;
        }
        if (!vex_m_compile_method(&mc, &buf, mi)) {
            ok = false;
        }
    }
    free(reach);

    if (!ok || mc.failed || buf.oom) {
        vex_a64_buf_free(&buf);
        free(mc.reflectBlob);
        free(mc.strs);
        free(mc.adrps);
        free(mc.bls);
        free(mc.jts);
        free(mc.jtTargets);
        free(mc.extSyms);
        free(mc.unitModVarBase);
        free(mc.mUnits);
        free(mc.methods);
        free(mc.methodOffs);
        vex_jit_destroy(loader);
        vex_arena_destroy(arena);
        vex_runtime_shutdown();
        return false;
    }

    (void) vex_macho_trim_code(&mc, &buf);

    u32 maxRelocs = mc.adrpCount * 4u + mc.blCount + 1u;
    VexMachoObjReloc *relocs = (VexMachoObjReloc *) calloc(maxRelocs, sizeof(VexMachoObjReloc));
    u32 relocCount = 0u;
    if (!relocs) {
        ok = false;
    }

    for (u32 pi = 0u; ok && pi < mc.blCount; pi++) {
        u32 idx = mc.bls[pi].instrIdx;
        if (mc.bls[pi].targetKind == 2u) {
            u32 extSymNum = 5u + mc.bls[pi].targetIdx;
            relocs[relocCount].address = idx * 4u;
            relocs[relocCount].word = vex_m_pack_reloc(extSymNum, 1u, 2u, 1u, 2u);
            relocCount = relocCount + 1u;
        } else {
            u32 tgt = (mc.bls[pi].targetKind == 0u)
                          ? vex_m_stub_off(&mc.stubs, mc.bls[pi].targetIdx)
                          : mc.methodOffs[mc.bls[pi].targetIdx];
            vex_a64_patch_bl(&buf, idx, tgt);
        }
    }

    u32 jtabOffInRo = (u32) vex_m_align_up(mc.strBytes, 4u);
    u32 jtabBytes = mc.jtEntryCount * 4u;
    u32 reflectOffInRo = (u32) vex_m_align_up((u64) jtabOffInRo + (u64) jtabBytes, 8u);
    for (u32 ai = 0u; ok && ai < mc.adrpCount; ai++) {
        VexMachoAdrpFix *af = &mc.adrps[ai];
        u32 symNum = (*af).targetKind;
        u32 targetOff = (*af).targetOff;
        if ((*af).targetKind == 3u) {
            targetOff = mc.methodOffs[(*af).targetOff] * 4u;
        } else if ((*af).targetKind == 4u) {
            symNum = 0u;
            targetOff = jtabOffInRo + (*af).targetOff;
        } else if ((*af).targetKind == 5u) {
            symNum = 0u;
            targetOff = reflectOffInRo + (*af).targetOff;
        }
        u32 adrpOff = (*af).instrIdx * 4u;
        u32 addOff = ((*af).instrIdx + 1u) * 4u;
        if (targetOff != 0u) {
            relocs[relocCount].address = adrpOff;
            relocs[relocCount].word = vex_m_pack_reloc(targetOff, 0u, 2u, 0u, 10u);
            relocCount = relocCount + 1u;
        }
        relocs[relocCount].address = adrpOff;
        relocs[relocCount].word = vex_m_pack_reloc(symNum, 1u, 2u, 1u, 3u);
        relocCount = relocCount + 1u;
        if (targetOff != 0u) {
            relocs[relocCount].address = addOff;
            relocs[relocCount].word = vex_m_pack_reloc(targetOff, 0u, 2u, 0u, 10u);
            relocCount = relocCount + 1u;
        }
        relocs[relocCount].address = addOff;
        relocs[relocCount].word = vex_m_pack_reloc(symNum, 0u, 2u, 1u, 4u);
        relocCount = relocCount + 1u;
    }

    u32 nCmds = 3u;
    u32 cmdSeg = 72u + 80u * 4u;
    u32 cmdBuild = 24u;
    u32 cmdSymtab = 24u;
    u32 sizeOfCmds = cmdSeg + cmdBuild + cmdSymtab;

    u32 codeFileOff = (u32) vex_m_align_up(32u + sizeOfCmds, 16u);
    u32 codeBytes = buf.len * 4u;
    u32 rodataAddr = (u32) vex_m_align_up(codeBytes, 8u);
    u32 rodataSize = (reflectOffInRo + mc.reflectBytes) > 0u ? (reflectOffInRo + mc.reflectBytes) : 1u;
    u32 rodataFileOff = codeFileOff + rodataAddr;
    u32 dataAddr = (u32) vex_m_align_up((u64) rodataAddr + (u64) rodataSize, 8u);
    u32 dataBytes = (u32) vex_m_align_up(VEX_MACHO_DATA_HEADER_BYTES + (u64) totalMv * 16u, 16u);
    if (dataBytes < VEX_MACHO_DATA_HEADER_BYTES) {
        dataBytes = VEX_MACHO_DATA_HEADER_BYTES;
    }
    u32 dataFileOff = codeFileOff + dataAddr;
    u32 bssAddr = (u32) vex_m_align_up((u64) dataAddr + (u64) dataBytes, 16u);
    u64 segFileSize = (u64) dataAddr + (u64) dataBytes;
    u64 segVmSize = (u64) bssAddr + (u64) VEX_MACHO_ARENA_BSS_SIZE;

    u32 relocFileOff = (u32) vex_m_align_up((u64) dataFileOff + (u64) dataBytes, 8u);
    u32 relocBytes = relocCount * 8u;
    u32 symtabFileOff = (u32) vex_m_align_up((u64) relocFileOff + (u64) relocBytes, 8u);
    u32 nSyms = 5u + mc.extSymCount;
    u32 symtabBytes = nSyms * 16u;
    u32 strtabFileOff = symtabFileOff + symtabBytes;

    u32 strtabSize = 1u;
    u32 offRoSym = strtabSize;
    strtabSize = strtabSize + (u32) strlen("l_vex_rodata") + 1u;
    u32 offDataSym = strtabSize;
    strtabSize = strtabSize + (u32) strlen("l_vex_data") + 1u;
    u32 offBssSym = strtabSize;
    strtabSize = strtabSize + (u32) strlen("l_vex_bss") + 1u;
    u32 offTextSym = strtabSize;
    strtabSize = strtabSize + (u32) strlen("l_vex_text") + 1u;
    u32 offMainSym = strtabSize;
    strtabSize = strtabSize + (u32) strlen("_main") + 1u;

    u32 *extStrOffs = (u32 *) calloc(mc.extSymCount + 1u, sizeof(u32));
    for (u32 ei = 0u; ei < mc.extSymCount; ei++) {
        extStrOffs[ei] = strtabSize;
        strtabSize = strtabSize + 1u + (u32) strlen(mc.extSyms[ei]) + 1u;
    }
    u32 alignedStrtabSize = (u32) vex_m_align_up(strtabSize, 8u);
    u32 totalFileSize = strtabFileOff + alignedStrtabSize;

    u8 *img = ok ? (u8 *) calloc(totalFileSize, 1u) : nullptr;
    bool wrote = false;
    if (img) {
        vex_wr_u32_le(img + 0, 0xFEEDFACFu);
        vex_wr_u32_le(img + 4, 0x0100000Cu);
        vex_wr_u32_le(img + 8, 0u);
        vex_wr_u32_le(img + 12, 1u);
        vex_wr_u32_le(img + 16, nCmds);
        vex_wr_u32_le(img + 20, sizeOfCmds);
        vex_wr_u32_le(img + 24, 0u);
        vex_wr_u32_le(img + 28, 0u);

        u32 cur = 32u;
        vex_m_write_seg64(img + cur, "", 0u, segVmSize, codeFileOff, segFileSize, 7u, 7u, 4u, cmdSeg);
        vex_m_write_sect64_reloc(img + cur + 72u, "__text", "__TEXT", 0u, codeBytes,
                                 codeFileOff, 2u, relocCount > 0u ? relocFileOff : 0u, relocCount, 0x80000400u);
        vex_m_write_sect64(img + cur + 152u, "__const", "__TEXT", rodataAddr, rodataSize,
                           rodataFileOff, 3u, 0u);
        vex_m_write_sect64(img + cur + 232u, "__data", "__DATA", dataAddr, dataBytes,
                           dataFileOff, 3u, 0u);
        vex_m_write_sect64(img + cur + 312u, "__bss", "__DATA", bssAddr, VEX_MACHO_ARENA_BSS_SIZE,
                           0u, 4u, 1u);
        cur = cur + cmdSeg;

        vex_wr_u32_le(img + cur + 0, 0x32u);
        vex_wr_u32_le(img + cur + 4, cmdBuild);
        vex_wr_u32_le(img + cur + 8, 1u);
        vex_wr_u32_le(img + cur + 12, 0x000E0000u);
        vex_wr_u32_le(img + cur + 16, 0x000E0000u);
        vex_wr_u32_le(img + cur + 20, 0u);
        cur = cur + cmdBuild;

        vex_wr_u32_le(img + cur + 0, 0x2u);
        vex_wr_u32_le(img + cur + 4, cmdSymtab);
        vex_wr_u32_le(img + cur + 8, symtabFileOff);
        vex_wr_u32_le(img + cur + 12, nSyms);
        vex_wr_u32_le(img + cur + 16, strtabFileOff);
        vex_wr_u32_le(img + cur + 20, alignedStrtabSize);

        memcpy(img + codeFileOff, buf.code, codeBytes);
        for (u32 si = 0u; si < mc.strCount; si++) {
            memcpy(img + rodataFileOff + mc.strs[si].off, mc.strs[si].text, mc.strs[si].len + 1u);
        }
        if (mc.reflectBlob && mc.reflectBytes > 0u) {
            memcpy(img + rodataFileOff + reflectOffInRo, mc.reflectBlob, mc.reflectBytes);
        }
        bool jtBoundsOk = true;
        for (u32 ji = 0u; ji < mc.jtCount; ji++) {
            u32 adrIdx = mc.jts[ji].adrIdx;
            u32 base = mc.jts[ji].entryBase;
            u32 cnt = mc.jts[ji].entryCount;
            if (adrIdx >= buf.len) {
                jtBoundsOk = false;
                break;
            }
            for (u32 ei = 0u; ei < cnt; ei++) {
                u32 tgtIdx = mc.jtTargets[base + ei];
                if (tgtIdx >= buf.len) {
                    jtBoundsOk = false;
                    break;
                }
                i32 deltaBytes = ((i32) tgtIdx - (i32) adrIdx) * 4;
                vex_wr_u32_le(img + rodataFileOff + jtabOffInRo + (base + ei) * 4u, (u32) deltaBytes);
            }
        }
        if (!jtBoundsOk) {
            fprintf(stderr, "error: [vex-doctor]: jump-table target out of __text bounds\n");
            ok = false;
        }
        for (u32 ui = 0u; ui < mc.unitCount; ui++) {
            const VexVmUnit *u = mc.units[ui];
            for (u32 mi = 0u; mi < (*u).modVarCount; mi++) {
                u32 mvOff = VEX_MACHO_DATA_HEADER_BYTES + (mc.unitModVarBase[ui] + mi) * 16u;
                vex_wr_u64_le(img + dataFileOff + mvOff, (*u).modVars[mi].initImm);
            }
        }

        for (u32 ri = 0u; ri < relocCount; ri++) {
            u8 *rp = img + relocFileOff + ri * 8u;
            vex_wr_u32_le(rp + 0, relocs[ri].address);
            vex_wr_u32_le(rp + 4, relocs[ri].word);
        }

        u8 *sp = img + symtabFileOff;
        vex_m_write_nlist64(sp + 0u * 16u, offRoSym, 0x0Eu, 2u, 0u, (u64) rodataAddr);
        vex_m_write_nlist64(sp + 1u * 16u, offDataSym, 0x0Eu, 3u, 0u, (u64) dataAddr);
        vex_m_write_nlist64(sp + 2u * 16u, offBssSym, 0x0Eu, 4u, 0u, (u64) bssAddr);
        vex_m_write_nlist64(sp + 3u * 16u, offTextSym, 0x0Eu, 1u, 0u, 0u);
        vex_m_write_nlist64(sp + 4u * 16u, offMainSym, 0x0Fu, 1u, 0u, (u64) mc.stubs.entryOff * 4u);
        for (u32 ei = 0u; ei < mc.extSymCount; ei++) {
            vex_m_write_nlist64(sp + (5u + ei) * 16u, extStrOffs[ei], 0x01u, 0u, 0u, 0u);
        }

        u8 *stBuf = img + strtabFileOff;
        stBuf[0] = '\0';
        memcpy(stBuf + offRoSym, "l_vex_rodata", strlen("l_vex_rodata") + 1u);
        memcpy(stBuf + offDataSym, "l_vex_data", strlen("l_vex_data") + 1u);
        memcpy(stBuf + offBssSym, "l_vex_bss", strlen("l_vex_bss") + 1u);
        memcpy(stBuf + offTextSym, "l_vex_text", strlen("l_vex_text") + 1u);
        memcpy(stBuf + offMainSym, "_main", strlen("_main") + 1u);
        for (u32 ei = 0u; ei < mc.extSymCount; ei++) {
            u32 len = (u32) strlen(mc.extSyms[ei]);
            stBuf[extStrOffs[ei]] = '_';
            memcpy(stBuf + extStrOffs[ei] + 1u, mc.extSyms[ei], len + 1u);
        }

        if (ok) {
            wrote = vex_m_write_atomic(outPath, img, totalFileSize, false);
        }
        free(img);
    }

    free(extStrOffs);
    free(relocs);
    vex_a64_buf_free(&buf);
    free(mc.reflectBlob);
    free(mc.strs);
    free(mc.adrps);
    free(mc.bls);
    free(mc.jts);
    free(mc.jtTargets);
    free(mc.extSyms);
    free(mc.unitModVarBase);
    free(mc.mUnits);
    free(mc.methods);
    free(mc.methodOffs);
    vex_jit_destroy(loader);
    vex_arena_destroy(arena);
    vex_runtime_shutdown();
    return wrote;
}

bool vex_macho_emit_obj_file(const char *vexcPath, const char *outPath,
                             const char *const *extraVexcPaths, uint32_t extraCount,
                             const char *const *searchDirs, uint32_t searchDirCount)
{
    return vex_macho_emit_obj_file_ex(vexcPath, outPath, false,
                                      extraVexcPaths, extraCount,
                                      searchDirs, searchDirCount);
}
