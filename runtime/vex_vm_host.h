#ifndef VEX_VM_HOST_H
#define VEX_VM_HOST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * Parses a comma-separated capability list (e.g. "sys,io,gpu" or "all")
 * into a VEX_CAP_* bitmask.
 * @param csv null-terminated comma-separated capability string
 * @return capability bitmask
 */
uint64_t vex_vm_parse_caps(const char *csv);

/**
 * Loads and executes a .vexc v2 bytecode file under the given host capability mask.
 * @param vexcPath    path to the .vexc v2 file
 * @param enabledCaps host-granted VEX_CAP_* bitmask
 * @param argc        application argument count
 * @param argv        application argument vector
 * @return process exit code (77 on capability denial, 0 for void main)
 */
int32_t vex_vm_run_file(const char *vexcPath, uint64_t enabledCaps, int32_t argc, char **argv);

/**
 * Loads and executes a .vexc v2 file with explicit JIT/interpreter and multi-unit options.
 * @param vexcPath       path to the entry .vexc v2 file
 * @param enabledCaps    host-granted VEX_CAP_* bitmask
 * @param useJit         true to compile via embedded ARM64 JIT when supported
 * @param jitStats       true to print JIT compile time and code size to stderr
 * @param extraVexcPaths optional array of extra .vexc files to pre-load
 * @param extraCount     number of entries in extraVexcPaths
 * @param searchDirs     optional array of directories searched for .vexc deps
 * @param searchDirCount number of entries in searchDirs
 * @param argc           application argument count
 * @param argv           application argument vector
 * @return process exit code (77 on capability denial, 0 for void main)
 */
int32_t vex_vm_run_file_opts(const char *vexcPath, uint64_t enabledCaps,
                             bool useJit, bool jitStats,
                             const char *const *extraVexcPaths, uint32_t extraCount,
                             const char *const *searchDirs, uint32_t searchDirCount,
                             int32_t argc, char **argv);

/**
 * Loads and executes a specific named static method from a .vexc file (used by `vexc test`).
 * @param vexcPath       path to the entry .vexc file
 * @param methodName     exact method symbol name to execute (e.g. "__vex_test_0")
 * @param enabledCaps    host-granted VEX_CAP_* bitmask
 * @param useJit         true to run under ARM64 JIT when supported
 * @param extraVexcPaths optional array of extra .vexc files to pre-load
 * @param extraCount     number of entries in extraVexcPaths
 * @param searchDirs     optional array of directories searched for .vexc deps
 * @param searchDirCount number of entries in searchDirs
 * @return exit code returned by the method
 */
int32_t vex_vm_run_method_opts(const char *vexcPath, const char *methodName,
                               uint64_t enabledCaps, bool useJit,
                               const char *const *extraVexcPaths, uint32_t extraCount,
                               const char *const *searchDirs, uint32_t searchDirCount);

/**
 * Loads and executes a .vexc file with explicit Ed25519 signing and trust policy options.
 * @param vexcPath       path to the entry .vexc file
 * @param enabledCaps    host-granted VEX_CAP_* bitmask
 * @param useJit         true to compile via embedded ARM64 JIT when supported
 * @param jitStats       true to print JIT compile time and code size to stderr
 * @param untrusted      true to strip all PROVED_* flags and run full checks
 * @param requireSigned  true to reject unsigned or untrusted modules
 * @param trustKeySpecs  optional array of pinned Ed25519 pubkey hex strings or paths
 * @param trustKeyCount  number of entries in trustKeySpecs
 * @param extraVexcPaths optional array of extra .vexc files to pre-load
 * @param extraCount     number of entries in extraVexcPaths
 * @param searchDirs     optional array of directories searched for .vexc deps
 * @param searchDirCount number of entries in searchDirs
 * @param argc           application argument count
 * @param argv           application argument vector
 * @return process exit code (77 on capability denial, 0 for void main)
 */
int32_t vex_vm_run_file_secure(const char *vexcPath, uint64_t enabledCaps,
                               bool useJit, bool jitStats,
                               bool untrusted, bool requireSigned,
                               const char *const *trustKeySpecs, uint32_t trustKeyCount,
                               const char *const *extraVexcPaths, uint32_t extraCount,
                               const char *const *searchDirs, uint32_t searchDirCount,
                               int32_t argc, char **argv);

/**
 * Compiles one or more .vexc v2 files directly into a standalone ad-hoc signed
 * ARM64 Mach-O executable on disk with zero external toolchain dependencies.
 * @param vexcPath       path to the entry .vexc v2 file
 * @param outPath        output Mach-O executable path
 * @param extraVexcPaths optional array of extra .vexc files to link in
 * @param extraCount     number of entries in extraVexcPaths
 * @param searchDirs     optional array of directories searched for .vexc deps
 * @param searchDirCount number of entries in searchDirs
 * @return true on success, false on unsupported opcode or I/O error
 */
bool vex_macho_emit_vexc_file(const char *vexcPath, const char *outPath,
                              const char *const *extraVexcPaths, uint32_t extraCount,
                              const char *const *searchDirs, uint32_t searchDirCount);

/**
 * Compiles one or more .vexc files directly into an ad-hoc signed ARM64 Mach-O
 * executable with optional untrusted proof-flag stripping.
 * @param vexcPath       path to the entry .vexc file
 * @param outPath        output Mach-O executable path
 * @param untrusted      true to strip all PROVED_* flags before emitting machine code
 * @param extraVexcPaths optional array of extra .vexc files to link in
 * @param extraCount     number of entries in extraVexcPaths
 * @param searchDirs     optional array of directories searched for .vexc deps
 * @param searchDirCount number of entries in searchDirs
 * @return true on success, false on unsupported opcode or I/O error
 */
bool vex_macho_emit_vexc_file_ex(const char *vexcPath, const char *outPath,
                                 bool untrusted,
                                 const char *const *extraVexcPaths, uint32_t extraCount,
                                 const char *const *searchDirs, uint32_t searchDirCount);

/**
 * Compiles one or more .vexc files directly into a relocatable ARM64 Mach-O
 * object file (.o, MH_OBJECT) for linking via /usr/bin/ld with zero Clang.
 * @param vexcPath       path to entry .vexc file
 * @param outPath        output .o object file path
 * @param untrusted      true to strip all PROVED_* flags before codegen
 * @param extraVexcPaths optional array of extra .vexc files to include
 * @param extraCount     number of entries in extraVexcPaths
 * @param searchDirs     optional directories searched for .vexc deps
 * @param searchDirCount number of entries in searchDirs
 * @return true on success, false on unsupported opcode or I/O error
 */
bool vex_macho_emit_obj_file_ex(const char *vexcPath, const char *outPath,
                                bool untrusted,
                                const char *const *extraVexcPaths, uint32_t extraCount,
                                const char *const *searchDirs, uint32_t searchDirCount);

/**
 * Compiles one or more .vexc files directly into a relocatable ARM64 Mach-O
 * object file (.o, MH_OBJECT) with trusted Doctor proof flags enabled.
 * @param vexcPath       path to entry .vexc file
 * @param outPath        output .o object file path
 * @param extraVexcPaths optional array of extra .vexc files to include
 * @param extraCount     number of entries in extraVexcPaths
 * @param searchDirs     optional directories searched for .vexc deps
 * @param searchDirCount number of entries in searchDirs
 * @return true on success, false on unsupported opcode or I/O error
 */
bool vex_macho_emit_obj_file(const char *vexcPath, const char *outPath,
                             const char *const *extraVexcPaths, uint32_t extraCount,
                             const char *const *searchDirs, uint32_t searchDirCount);

typedef bool (*VexVmCompileSourceFn)(const char *src, size_t srcLen, const char *virtualName,
                                     bool allowGpuShellOut,
                                     uint8_t **outBytes, size_t *outLen,
                                     char *errBuf, size_t errCap);
typedef bool (*VexVmCompileFileFn)(const char *path,
                                   bool allowGpuShellOut,
                                   uint8_t **outBytes, size_t *outLen,
                                   char *errBuf, size_t errCap);
typedef void (*VexVmFreeBytesFn)(uint8_t *bytes);

void vex_vm_set_source_compiler(VexVmCompileSourceFn srcFn,
                                VexVmCompileFileFn fileFn,
                                VexVmFreeBytesFn freeFn);

#endif
