#ifndef VEX_ELF_X86_64_H
#define VEX_ELF_X86_64_H

#include <stdbool.h>
#include <stdint.h>

/**
 * Emits a standalone static Linux x86-64 ELF64 executable directly to outPath
 * from a loaded entry .vexc v2 file and optional dependency .vexc units with
 * zero external toolchain binaries (no gcc, clang, as, or ld). Uses direct
 * Linux x86-64 syscalls (write=1, mmap=9, exit=60) via the shared
 * vex_x86_64_codegen multi-unit, register-allocated lowering pass.
 *
 * @param vexcPath       path to entry .vexc v2 file
 * @param outPath        output ELF64 executable file path
 * @param extraVexcPaths optional array of additional .vexc unit paths to link
 * @param extraCount     number of entries in extraVexcPaths
 * @param searchDirs     optional directories to search for transitive .vexc deps
 * @param searchDirCount number of entries in searchDirs
 * @return true on success, false on unsupported opcode or I/O error
 */
bool vex_elf_x86_64_emit_vexc_file_ex(const char *vexcPath, const char *outPath,
                                      const char *const *extraVexcPaths, uint32_t extraCount,
                                      const char *const *searchDirs, uint32_t searchDirCount);

/**
 * Convenience wrapper around vex_elf_x86_64_emit_vexc_file_ex with no extra
 * .vexc units or search directories.
 *
 * @param vexcPath path to entry .vexc v2 file
 * @param outPath  output ELF64 executable file path
 * @return true on success, false on unsupported opcode or I/O error
 */
bool vex_elf_x86_64_emit_vexc_file(const char *vexcPath, const char *outPath);

#endif
