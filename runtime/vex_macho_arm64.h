#ifndef VEX_MACHO_ARM64_H
#define VEX_MACHO_ARM64_H

#include "vex_vm.h"

/**
 * Emits a standalone ad-hoc signed ARM64 Mach-O executable directly to outPath
 * from a loaded entry .vexc v2 file and optional extra .vexc units, requiring
 * zero external toolchain binaries (no clang, as, ld, or codesign).
 * @param vexcPath       path to entry .vexc v2 file
 * @param outPath        output executable file path
 * @param extraVexcPaths optional array of extra .vexc unit paths
 * @param extraCount     number of entries in extraVexcPaths
 * @param searchDirs     optional directories searched for VEX_CDEP_VEXC deps
 * @param searchDirCount number of entries in searchDirs
 * @return true on success, false on unsupported opcode or I/O error
 */
bool vex_macho_emit_vexc_file(const char *vexcPath, const char *outPath,
                              const char *const *extraVexcPaths, uint32_t extraCount,
                              const char *const *searchDirs, uint32_t searchDirCount);

/**
 * Emits a relocatable ARM64 Mach-O object file (.o, MH_OBJECT) directly to
 * outPath from one or more .vexc v2 files, ready to link with /usr/bin/ld
 * against libSystem, static archives, and Apple frameworks with zero Clang.
 * @param vexcPath       path to entry .vexc v2 file
 * @param outPath        output .o object file path
 * @param untrusted      true to strip all PROVED_* flags before codegen
 * @param extraVexcPaths optional array of extra .vexc unit paths
 * @param extraCount     number of entries in extraVexcPaths
 * @param searchDirs     optional directories searched for VEX_CDEP_VEXC deps
 * @param searchDirCount number of entries in searchDirs
 * @return true on success, false on unsupported opcode or I/O error
 */
bool vex_macho_emit_obj_file_ex(const char *vexcPath, const char *outPath,
                                bool untrusted,
                                const char *const *extraVexcPaths, uint32_t extraCount,
                                const char *const *searchDirs, uint32_t searchDirCount);

/**
 * Emits a relocatable ARM64 Mach-O object file (.o, MH_OBJECT) with trusted
 * Doctor proof flags enabled.
 * @param vexcPath       path to entry .vexc v2 file
 * @param outPath        output .o object file path
 * @param extraVexcPaths optional array of extra .vexc unit paths
 * @param extraCount     number of entries in extraVexcPaths
 * @param searchDirs     optional directories searched for VEX_CDEP_VEXC deps
 * @param searchDirCount number of entries in searchDirs
 * @return true on success, false on unsupported opcode or I/O error
 */
bool vex_macho_emit_obj_file(const char *vexcPath, const char *outPath,
                             const char *const *extraVexcPaths, uint32_t extraCount,
                             const char *const *searchDirs, uint32_t searchDirCount);

/**
 * Verifies an emitted ARM64 Mach-O executable image in memory (Second Doctor)
 * before it is committed to disk.
 *
 * Checks header magic/flags, load-command bounds, 16 KiB segment alignment,
 * non-overlapping VM ranges, strict W^X permissions, LC_MAIN entry bounds,
 * ARM64 32-bit instruction and branch-target bounds inside __TEXT,__text, and
 * full LC_CODE_SIGNATURE SHA-256 4 KiB page-slot integrity.
 *
 * Scope and Limitations:
 * - Structural, W^X, branch-target, and code-signature verifier for standalone
 *   ARM64 MH_EXECUTE binaries emitted by vexc; does not verify relocatable
 *   MH_OBJECT (.o) files or external dylib symbols.
 *
 * @param img    pointer to complete Mach-O executable image buffer
 * @param len    byte length of img
 * @param errBuf optional buffer receiving a NUL-terminated failure reason
 * @param errCap byte capacity of errBuf (0 if unused)
 * @return true when all invariants pass, false on the first violation
 */
bool vex_macho_verify_exec_buffer(const uint8_t *img, uint32_t len,
                                  char *errBuf, uint32_t errCap);

#endif
