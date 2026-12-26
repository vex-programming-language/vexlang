#ifndef VEX_MACHO_X86_64_H
#define VEX_MACHO_X86_64_H

#include <stdbool.h>
#include <stdint.h>

/**
 * Emits a standalone PIE x86-64 Mach-O executable directly to outPath from a
 * loaded entry .vexc v2 file and optional dependency .vexc units with zero
 * external toolchain binaries (no clang, as, or ld). Suitable for execution on
 * Intel macOS and Apple Silicon Rosetta 2.
 *
 * Scope and Limitations:
 * - Lowers integer arithmetic, SSE2 f32/f64 floats, bitwise/logical ops,
 *   BIT_WINDOW bit-slice extraction, signed/unsigned comparisons, labels and
 *   branches, register-allocated local/cross-unit calls (up to 6 System V AMD64
 *   args, allocating hot vregs to RBX/R12/R13/R14/R15), rodata strings via
 *   RIP-relative LEA, Console.print/println/write via macOS write syscall
 *   (0x2000004), String.len/String.parse, Object.address, and bump-allocated
 *   objects/slices (including coexist<T...> tagged boxes and cross-unit field
 *   access) backed by __DATA + macOS mmap syscall (0x20000C5).
 * - External dynamic libraries and GPU dispatch are not yet lowered on x86-64.
 *
 * @param vexcPath       path to entry .vexc v2 file
 * @param outPath        output executable file path
 * @param extraVexcPaths optional array of additional .vexc unit paths to link
 * @param extraCount     number of entries in extraVexcPaths
 * @param searchDirs     optional directories to search for transitive .vexc deps
 * @param searchDirCount number of entries in searchDirs
 * @return true on success, false on unsupported opcode or I/O error
 */
bool vex_macho_x86_64_emit_vexc_file_ex(const char *vexcPath, const char *outPath,
                                        const char *const *extraVexcPaths, uint32_t extraCount,
                                        const char *const *searchDirs, uint32_t searchDirCount);

/**
 * Convenience wrapper around vex_macho_x86_64_emit_vexc_file_ex with no extra
 * .vexc units or search directories (transitive deps next to vexcPath still load).
 *
 * @param vexcPath path to entry .vexc v2 file
 * @param outPath  output executable file path
 * @return true on success, false on unsupported opcode or I/O error
 */
bool vex_macho_x86_64_emit_vexc_file(const char *vexcPath, const char *outPath);

#endif
