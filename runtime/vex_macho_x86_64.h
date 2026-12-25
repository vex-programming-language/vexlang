#ifndef VEX_MACHO_X86_64_H
#define VEX_MACHO_X86_64_H

#include <stdbool.h>

/**
 * Emits a standalone x86-64 Mach-O executable directly to outPath from a
 * loaded entry .vexc v2 file with zero external toolchain binaries (no clang,
 * as, or ld). Suitable for execution on Intel macOS and Apple Silicon Rosetta 2.
 *
 * Scope and Limitations:
 * - Bootstrap scalar/control-flow backend supporting arithmetic, bitwise,
 *   comparisons, labels/branches, local calls (up to 6 System V AMD64 args),
 *   and exit status via macOS x86-64 syscall 0x2000001.
 *
 * @param vexcPath path to entry .vexc v2 file
 * @param outPath  output executable file path
 * @return true on success, false on unsupported opcode or I/O error
 */
bool vex_macho_x86_64_emit_vexc_file(const char *vexcPath, const char *outPath);

#endif
