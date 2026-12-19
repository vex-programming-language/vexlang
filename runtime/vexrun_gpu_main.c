#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vex_vm.h"
#include "shim/vulkan.h"

#if defined(__APPLE__)
#include "shim/metal.h"
#include "shim/system_mac.h"
#endif

enum {
    VEX_GPU_BE_AUTO     = 0,
    VEX_GPU_BE_METAL    = 1,
    VEX_GPU_BE_VULKAN   = 2,
    VEX_GPU_BE_SOFTWARE = 3
};

#if defined(__APPLE__)
static const char *vexrun_metal_device_name(u64 devHandle)
{
    string s = metal_device_name(devHandle);
    return s.ptr ? s.ptr : "none";
}

static u64 vexrun_metal_pipeline_create_msl(u64 devHandle, const char *mslSource, const char *entryName)
{
    return metal_compute_pipeline_create(devHandle, vex_str_from_cstr(mslSource), vex_str_from_cstr(entryName));
}

static const VexCapGpuOps s_vexrunMetalOps = {
    .isAvailable       = metal_is_available,
    .deviceCreate      = metal_device_create,
    .deviceDestroy     = metal_device_destroy,
    .deviceName        = vexrun_metal_device_name,
    .waitIdle          = metal_device_wait_idle,
    .bufferAlloc       = metal_buffer_alloc,
    .bufferFree        = metal_buffer_free,
    .bufferSize        = metal_buffer_size,
    .bufferWrite       = metal_buffer_write,
    .bufferRead        = metal_buffer_read,
    .pipelineCreateMsl = vexrun_metal_pipeline_create_msl,
    .pipelineCreateSpv = nullptr,
    .pipelineDestroy   = metal_compute_pipeline_destroy,
    .dispatch1D        = metal_compute_dispatch_1d,
    .userData          = nullptr
};
#endif

static const char *vexrun_vulkan_device_name(u64 devHandle)
{
    string s = vulkan_device_name(devHandle);
    return s.ptr ? s.ptr : "none";
}

static u64 vexrun_vulkan_pipeline_create_spv(u64 devHandle, const u32 *spvWords, bytes byteLen, const char *entryName)
{
    return vulkan_compute_pipeline_create_bytes(devHandle, spvWords, byteLen, vex_str_from_cstr(entryName));
}

static const VexCapGpuOps s_vexrunVulkanOps = {
    .isAvailable       = vulkan_is_available,
    .deviceCreate      = vulkan_device_create,
    .deviceDestroy     = vulkan_device_destroy,
    .deviceName        = vexrun_vulkan_device_name,
    .waitIdle          = vulkan_device_wait_idle,
    .bufferAlloc       = vulkan_buffer_alloc,
    .bufferFree        = vulkan_buffer_free,
    .bufferSize        = vulkan_buffer_size,
    .bufferWrite       = vulkan_buffer_write,
    .bufferRead        = vulkan_buffer_read,
    .pipelineCreateMsl = nullptr,
    .pipelineCreateSpv = vexrun_vulkan_pipeline_create_spv,
    .pipelineDestroy   = vulkan_compute_pipeline_destroy,
    .dispatch1D        = vulkan_compute_dispatch_1d,
    .userData          = nullptr
};

/**
 * Probes host GPU device capabilities for the VEX_CAP_SYS probe hook.
 * @return populated VexCapGpuProbe record
 */
static VexCapGpuProbe vexrun_gpu_probe(void)
{
    VexCapGpuProbe probe;
    memset(&probe, 0, sizeof(probe));
    probe.name = "none";
    probe.api = "none";
#if defined(__APPLE__)
    vex_sys_disc_bootstrap();
    string gpuName = vex_sys_disc_gpu_name();
    string gpuApi = vex_sys_disc_gpu_api();
    probe.hasGpu = gpuName.ptr != nullptr && gpuName.len > 0u;
    probe.hasCompute = vex_sys_disc_gpu_compute_shaders();
    probe.hasMeshShaders = vex_sys_disc_gpu_mesh_shaders();
    probe.hasRayTracing = vex_sys_disc_gpu_ray_tracing();
    probe.unifiedMemory = vex_sys_disc_gpu_unified_memory();
    i32 maxTex = vex_sys_disc_gpu_max_texture_size();
    probe.maxTextureSize = maxTex > 0 ? (u32) maxTex : 0u;
    probe.name = gpuName.ptr != nullptr ? gpuName.ptr : "none";
    probe.api = gpuApi.ptr != nullptr ? gpuApi.ptr : "none";
#else
    bool avail = vulkan_is_available();
    probe.hasGpu = avail;
    probe.hasCompute = avail;
    probe.api = avail ? "Vulkan" : "none";
#endif
    return probe;
}

/**
 * Registers the selected host GPU capability vtable and probe hook on caps.
 * @param caps     capability context to configure
 * @param userData pointer to integer backend selector (VEX_GPU_BE_*)
 */
static fn vexrun_gpu_setup_caps(VexCapContext *caps, void *userData)
{
    int backend = userData ? *(const int *) userData : VEX_GPU_BE_AUTO;
    if (backend == VEX_GPU_BE_SOFTWARE) {
        return;
    }
    if (backend == VEX_GPU_BE_VULKAN) {
        vex_cap_register_gpu(caps, &s_vexrunVulkanOps);
        vex_cap_register_gpu_probe(caps, vexrun_gpu_probe);
        return;
    }
#if defined(__APPLE__)
    vex_cap_register_gpu(caps, &s_vexrunMetalOps);
#else
    vex_cap_register_gpu(caps, &s_vexrunVulkanOps);
#endif
    vex_cap_register_gpu_probe(caps, vexrun_gpu_probe);
}

/**
 * Standalone GPU-enabled vexrun entrypoint executing a .vexc v2 file inside
 * the GC-free register VM with selectable Metal, Vulkan, or software-only mode.
 * @param argc CLI argument count
 * @param argv CLI argument vector
 * @return exit code returned by the guest program (77 on capability denial)
 */
int main(int argc, char **argv)
{
    uint64_t enabledCaps = VEX_CAP_ALL;
    bool useJit = true;
    bool jitStats = false;
    bool untrusted = false;
    bool requireSigned = false;
    int backend = VEX_GPU_BE_AUTO;
    const char *vexcPath = nullptr;
    const char *trustKeys[VEX_VM_MAX_TRUST_KEYS];
    const char *extras[32];
    const char *searchDirs[32];
    uint32_t trustKeyCount = 0u;
    uint32_t extraCount = 0u;
    uint32_t searchDirCount = 0u;
    int32_t appArgc = 0;
    char **appArgv = nullptr;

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
            if (trustKeyCount < VEX_VM_MAX_TRUST_KEYS) {
                trustKeys[trustKeyCount] = argv[i] + 12;
                trustKeyCount = trustKeyCount + 1u;
            }
            continue;
        }
        if (strcmp(argv[i], "--trust-key") == 0 && i + 1 < argc) {
            if (trustKeyCount < VEX_VM_MAX_TRUST_KEYS) {
                trustKeys[trustKeyCount] = argv[++i];
                trustKeyCount = trustKeyCount + 1u;
            }
            continue;
        }
        if (strncmp(argv[i], "--load=", 7) == 0) {
            if (extraCount < 32u) {
                extras[extraCount] = argv[i] + 7;
                extraCount = extraCount + 1u;
            }
            continue;
        }
        if (strcmp(argv[i], "-L") == 0 && i + 1 < argc) {
            if (searchDirCount < 32u) {
                searchDirs[searchDirCount] = argv[++i];
                searchDirCount = searchDirCount + 1u;
            }
            continue;
        }
        if (strcmp(argv[i], "--metal") == 0) {
            backend = VEX_GPU_BE_METAL;
            continue;
        }
        if (strcmp(argv[i], "--vulkan") == 0) {
            backend = VEX_GPU_BE_VULKAN;
            continue;
        }
        if (strcmp(argv[i], "--software-only") == 0) {
            backend = VEX_GPU_BE_SOFTWARE;
            continue;
        }
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            fprintf(stdout, "usage: vexrun-gpu [--jit|--interp] [--jit-stats] [--untrusted] [--require-signed] [--trust-key=<hex|path>] [--caps=<csv>] [--load=<dep.vexc>] [-L <dir>] [--metal|--vulkan|--software-only] <file.vexc> [-- app_args...]\n");
            return 0;
        }
        if (!vexcPath && argv[i][0] != '-') {
            vexcPath = argv[i];
            continue;
        }
        fprintf(stderr, "error: [vexrun-gpu]: unexpected argument '%s'\n", argv[i]);
        return 1;
    }

    if (!vexcPath) {
        fprintf(stderr, "usage: vexrun-gpu [--jit|--interp] [--jit-stats] [--untrusted] [--require-signed] [--trust-key=<hex|path>] [--caps=<csv>] [--load=<dep.vexc>] [-L <dir>] [--metal|--vulkan|--software-only] <file.vexc> [-- app_args...]\n");
        return 1;
    }

    if (backend == VEX_GPU_BE_SOFTWARE) {
        enabledCaps = enabledCaps & (~(uint64_t) VEX_CAP_GPU);
    }

    VexVmRunOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.useJit = useJit;
    opts.jitStats = jitStats;
    opts.untrusted = untrusted;
    opts.requireSigned = requireSigned;
    opts.trustKeySpecs = (const char *const *) trustKeys;
    opts.trustKeyCount = trustKeyCount;
    opts.extraVexcPaths = (const char *const *) extras;
    opts.extraCount = extraCount;
    opts.searchDirs = (const char *const *) searchDirs;
    opts.searchDirCount = searchDirCount;
    return (int) vex_vm_run_file_ex(vexcPath, enabledCaps, vexrun_gpu_setup_caps, &backend, &opts, appArgc, appArgv);
}
