#ifndef VEX_PE_X86_64_H
#define VEX_PE_X86_64_H

#include <stdbool.h>
#include <stdint.h>

/**
 * Emits a standalone Windows x86-64 PE32+ console executable (.exe) directly
 * to outPath from a loaded entry .vexc v2 file and optional dependency .vexc
 * units with zero external toolchain binaries (no MSVC, clang, mingw, or
 * link.exe). Imports GetStdHandle, WriteFile, VirtualAlloc, and ExitProcess
 * from kernel32.dll via an emitted .rdata Import Directory Table and IAT.
 *
 * @param vexcPath       path to entry .vexc v2 file
 * @param outPath        output PE32+ .exe file path
 * @param extraVexcPaths optional array of additional .vexc unit paths to link
 * @param extraCount     number of entries in extraVexcPaths
 * @param searchDirs     optional directories to search for transitive .vexc deps
 * @param searchDirCount number of entries in searchDirs
 * @return true on success, false on unsupported opcode or I/O error
 */
bool vex_pe_x86_64_emit_vexc_file_ex(const char *vexcPath, const char *outPath,
                                     const char *const *extraVexcPaths, uint32_t extraCount,
                                     const char *const *searchDirs, uint32_t searchDirCount);

/**
 * Convenience wrapper around vex_pe_x86_64_emit_vexc_file_ex with no extra
 * .vexc units or search directories.
 *
 * @param vexcPath path to entry .vexc v2 file
 * @param outPath  output PE32+ .exe file path
 * @return true on success, false on unsupported opcode or I/O error
 */
bool vex_pe_x86_64_emit_vexc_file(const char *vexcPath, const char *outPath);

#endif
