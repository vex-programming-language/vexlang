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

#endif
