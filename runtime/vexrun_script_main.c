#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "vex_front.h"
#include "vex_vexc_format.h"
#include "vex_vm_host.h"

#define VEXRUN_SCRIPT_MAX_EXTRAS 32u
#define VEXRUN_SCRIPT_MAX_KEYS   16u

static bool vexrun_compile_source_adapter(const char *src, size_t srcLen, const char *virtualName,
                                          bool allowGpuShellOut,
                                          uint8_t **outBytes, size_t *outLen,
                                          char *errBuf, size_t errCap)
{
    return vex_front_compile_source(src, srcLen, virtualName,
                                    nullptr, 0u, allowGpuShellOut,
                                    outBytes, outLen, errBuf, errCap);
}

static bool vexrun_compile_file_adapter(const char *path,
                                        bool allowGpuShellOut,
                                        uint8_t **outBytes, size_t *outLen,
                                        char *errBuf, size_t errCap)
{
    return vex_front_compile_file(path, nullptr, 0u, allowGpuShellOut,
                                  outBytes, outLen, errBuf, errCap);
}

static void vexrun_free_bytes_adapter(uint8_t *bytes)
{
    vex_front_free_bytes(bytes);
}

int main(int argc, char **argv)
{
    uint64_t enabledCaps = VEX_CAP_ALL;
    bool useJit = true;
    bool jitStats = false;
    bool untrusted = false;
    bool requireSigned = false;
    const char *vexcPath = nullptr;
    const char *trustKeys[VEXRUN_SCRIPT_MAX_KEYS];
    const char *extras[VEXRUN_SCRIPT_MAX_EXTRAS];
    const char *searchDirs[VEXRUN_SCRIPT_MAX_EXTRAS];
    uint32_t trustKeyCount = 0u;
    uint32_t extraCount = 0u;
    uint32_t searchDirCount = 0u;
    int32_t appArgc = 0;
    char **appArgv = nullptr;

    vex_vm_set_source_compiler(vexrun_compile_source_adapter,
                               vexrun_compile_file_adapter,
                               vexrun_free_bytes_adapter);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--") == 0) {
            appArgc = (int32_t) (argc - i - 1);
            appArgv = &argv[i + 1];
            break;
        }
        if (strncmp(argv[i], "--caps=", 7) == 0) {
            enabledCaps = vex_vm_parse_caps(argv[i] + 7);
            continue;
        }
        if (strncmp(argv[i], "--cap=", 6) == 0) {
            enabledCaps = vex_vm_parse_caps(argv[i] + 6);
            continue;
        }
        if (strcmp(argv[i], "--jit") == 0) {
            useJit = true;
            continue;
        }
        if (strcmp(argv[i], "--interp") == 0) {
            useJit = false;
            continue;
        }
        if (strcmp(argv[i], "--jit-stats") == 0) {
            jitStats = true;
            continue;
        }
        if (strcmp(argv[i], "--untrusted") == 0) {
            untrusted = true;
            continue;
        }
        if (strcmp(argv[i], "--require-signed") == 0) {
            requireSigned = true;
            continue;
        }
        if (strncmp(argv[i], "--trust-key=", 12) == 0) {
            if (trustKeyCount < VEXRUN_SCRIPT_MAX_KEYS) {
                trustKeys[trustKeyCount] = argv[i] + 12;
                trustKeyCount = trustKeyCount + 1u;
            }
            continue;
        }
        if (strcmp(argv[i], "--trust-key") == 0 && i + 1 < argc) {
            if (trustKeyCount < VEXRUN_SCRIPT_MAX_KEYS) {
                trustKeys[trustKeyCount] = argv[++i];
                trustKeyCount = trustKeyCount + 1u;
            }
            continue;
        }
        if (strncmp(argv[i], "--load=", 7) == 0) {
            if (extraCount < VEXRUN_SCRIPT_MAX_EXTRAS) {
                extras[extraCount] = argv[i] + 7;
                extraCount = extraCount + 1u;
            }
            continue;
        }
        if (strcmp(argv[i], "-L") == 0 && i + 1 < argc) {
            if (searchDirCount < VEXRUN_SCRIPT_MAX_EXTRAS) {
                searchDirs[searchDirCount] = argv[++i];
                searchDirCount = searchDirCount + 1u;
            }
            continue;
        }
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            fprintf(stdout, "usage: vexrun-script [--jit|--interp] [--jit-stats] [--untrusted] [--require-signed] [--trust-key=<hex|path>] [--caps=<csv>|--cap=<csv>] [--load=<dep.vexc>] [-L <dir>] <file.vexc|file.vex> [-- app_args...]\n");
            return 0;
        }
        if (!vexcPath && argv[i][0] != '-') {
            vexcPath = argv[i];
            continue;
        }
        fprintf(stderr, "error: [vexrun-script]: unexpected argument '%s'\n", argv[i]);
        return 1;
    }

    if (!vexcPath) {
        fprintf(stderr, "usage: vexrun-script [--jit|--interp] [--jit-stats] [--untrusted] [--require-signed] [--trust-key=<hex|path>] [--caps=<csv>|--cap=<csv>] [--load=<dep.vexc>] [-L <dir>] <file.vexc|file.vex> [-- app_args...]\n");
        return 1;
    }

    return (int) vex_vm_run_file_secure(vexcPath, enabledCaps, useJit, jitStats,
                                        untrusted, requireSigned, trustKeys, trustKeyCount,
                                        extras, extraCount, searchDirs, searchDirCount,
                                        appArgc, appArgv);
}
