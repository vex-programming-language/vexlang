#ifndef VEX_FRONT_H
#define VEX_FRONT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * Compiles Vex source text directly into an in-memory .vexc byte buffer.
 * @param src              UTF-8 / ASCII Vex source buffer
 * @param srcLen           byte length of src
 * @param virtualName      virtual filename used for diagnostics and import origin
 * @param stdlibDirs       optional array of stdlib root directories
 * @param stdlibDirCount   number of entries in stdlibDirs
 * @param allowGpuShellOut true to allow external GPU shader tools (glslangValidator)
 * @param outBytes         receives malloc-allocated .vexc bytes (free via vex_front_free_bytes)
 * @param outLen           receives serialized byte length
 * @param errBuf           optional output buffer receiving diagnostic error messages
 * @param errCap           byte capacity of errBuf
 * @return true on success, false on lex/parse/check/compaction error
 */
bool vex_front_compile_source(const char *src, size_t srcLen, const char *virtualName,
                              const char *const *stdlibDirs, size_t stdlibDirCount,
                              bool allowGpuShellOut,
                              uint8_t **outBytes, size_t *outLen,
                              char *errBuf, size_t errCap);

/**
 * Reads a Vex source file from disk and compiles it into an in-memory .vexc byte buffer.
 * @param path             filesystem path to the .vex source file
 * @param stdlibDirs       optional array of stdlib root directories
 * @param stdlibDirCount   number of entries in stdlibDirs
 * @param allowGpuShellOut true to allow external GPU shader tools (glslangValidator)
 * @param outBytes         receives malloc-allocated .vexc bytes (free via vex_front_free_bytes)
 * @param outLen           receives serialized byte length
 * @param errBuf           optional output buffer receiving diagnostic error messages
 * @param errCap           byte capacity of errBuf
 * @return true on success, false on I/O or compiler error
 */
bool vex_front_compile_file(const char *path,
                            const char *const *stdlibDirs, size_t stdlibDirCount,
                            bool allowGpuShellOut,
                            uint8_t **outBytes, size_t *outLen,
                            char *errBuf, size_t errCap);

/**
 * Frees a byte buffer previously returned by vex_front_compile_source or vex_front_compile_file.
 * @param bytes buffer pointer (may be nullptr)
 */
void vex_front_free_bytes(uint8_t *bytes);

#endif
