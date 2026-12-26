#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vex_vm.h"
#include "vex_gpu_vulkan.h"

#if defined(__APPLE__)
#include "vex_objc.h"
#endif

enum {
    VEX_GPU_BE_AUTO     = 0,
    VEX_GPU_BE_METAL    = 1,
    VEX_GPU_BE_VULKAN   = 2,
    VEX_GPU_BE_SOFTWARE = 3
};

#if defined(__APPLE__)

struct VexRunMetalDevice {
    u64 device;
    u64 queue;
};

static bool vexrun_metal_is_available(void)
{
    u64 pool = vex_objc_pool_push();
    u64 dev = vex_objc_default_metal_device();
    bool ok = (dev != 0u);
    if (dev != 0u) {
        vex_objc_release(dev);
    }
    vex_objc_pool_pop(pool);
    return ok;
}

static u64 vexrun_metal_device_create(void)
{
    u64 pool = vex_objc_pool_push();
    u64 dev = vex_objc_default_metal_device();
    if (dev == 0u) {
        vex_objc_pool_pop(pool);
        return 0u;
    }
    u64 queue = vex_objc_send0(dev, vex_objc_sel(VEX_STR_LIT("newCommandQueue")));
    if (queue == 0u) {
        vex_objc_release(dev);
        vex_objc_pool_pop(pool);
        return 0u;
    }
    struct VexRunMetalDevice *d = (struct VexRunMetalDevice *) calloc(1u, sizeof(struct VexRunMetalDevice));
    if (!d) {
        vex_objc_release(queue);
        vex_objc_release(dev);
        vex_objc_pool_pop(pool);
        return 0u;
    }
    (*d).device = dev;
    (*d).queue = queue;
    vex_objc_pool_pop(pool);
    return (u64) (uintptr_t) d;
}

static fn vexrun_metal_device_destroy(u64 devHandle)
{
    if (devHandle == 0u) {
        return;
    }
    struct VexRunMetalDevice *d = (struct VexRunMetalDevice *) (uintptr_t) devHandle;
    vex_objc_release((*d).queue);
    vex_objc_release((*d).device);
    free(d);
}

static const char *vexrun_metal_device_name(u64 devHandle)
{
    if (devHandle == 0u) {
        return "none";
    }
    struct VexRunMetalDevice *d = (struct VexRunMetalDevice *) (uintptr_t) devHandle;
    u64 pool = vex_objc_pool_push();
    u64 nsName = vex_objc_send0((*d).device, vex_objc_sel(VEX_STR_LIT("name")));
    string s = vex_objc_send_cstr(nsName, vex_objc_sel(VEX_STR_LIT("UTF8String")));
    vex_objc_pool_pop(pool);
    return s.ptr ? s.ptr : "Apple GPU";
}

static bool vexrun_metal_device_has_unified_memory(u64 devHandle)
{
    if (devHandle == 0u) {
        return false;
    }
    struct VexRunMetalDevice *d = (struct VexRunMetalDevice *) (uintptr_t) devHandle;
    return vex_objc_send_bool0((*d).device, vex_objc_sel(VEX_STR_LIT("hasUnifiedMemory")));
}

static bool vexrun_metal_wait_idle(u64 devHandle)
{
    if (devHandle == 0u) {
        return false;
    }
    struct VexRunMetalDevice *d = (struct VexRunMetalDevice *) (uintptr_t) devHandle;
    u64 pool = vex_objc_pool_push();
    u64 cmd = vex_objc_send0((*d).queue, vex_objc_sel(VEX_STR_LIT("commandBuffer")));
    bool ok = false;
    if (cmd != 0u) {
        vex_objc_send0(cmd, vex_objc_sel(VEX_STR_LIT("commit")));
        vex_objc_send0(cmd, vex_objc_sel(VEX_STR_LIT("waitUntilCompleted")));
        ok = vex_objc_send0(cmd, vex_objc_sel(VEX_STR_LIT("status"))) == (u64) 4u;
    }
    vex_objc_pool_pop(pool);
    return ok;
}

static u64 vexrun_metal_buffer_alloc(u64 devHandle, bytes byteSize)
{
    if (devHandle == 0u || byteSize == 0u) {
        return 0u;
    }
    struct VexRunMetalDevice *d = (struct VexRunMetalDevice *) (uintptr_t) devHandle;
    u64 pool = vex_objc_pool_push();
    u64 buf = vex_objc_send2((*d).device, vex_objc_sel(VEX_STR_LIT("newBufferWithLength:options:")),
                             (u64) byteSize, (u64) 0u);
    vex_objc_pool_pop(pool);
    return buf;
}

static fn vexrun_metal_buffer_free(u64 bufHandle)
{
    vex_objc_release(bufHandle);
}

static bytes vexrun_metal_buffer_size(u64 bufHandle)
{
    if (bufHandle == 0u) {
        return 0u;
    }
    return (bytes) vex_objc_send0(bufHandle, vex_objc_sel(VEX_STR_LIT("length")));
}

static bool vexrun_metal_buffer_write(u64 bufHandle, bytes dstOffset,
                                      VexSlice_u8 src, bytes srcOffset, bytes byteLen)
{
    if (bufHandle == 0u || !src.ptr || byteLen == 0u) {
        return false;
    }
    if (srcOffset > src.len || byteLen > src.len - srcOffset) {
        return false;
    }
    bytes cap = vexrun_metal_buffer_size(bufHandle);
    if (dstOffset > cap || byteLen > cap - dstOffset) {
        return false;
    }
    u64 contents = vex_objc_send0(bufHandle, vex_objc_sel(VEX_STR_LIT("contents")));
    if (contents == 0u) {
        return false;
    }
    memcpy((u8 *) (uintptr_t) contents + dstOffset, src.ptr + srcOffset, byteLen);
    return true;
}

static bool vexrun_metal_buffer_read(u64 bufHandle, bytes srcOffset,
                                     VexSlice_u8 dst, bytes dstOffset, bytes byteLen)
{
    if (bufHandle == 0u || !dst.ptr || byteLen == 0u) {
        return false;
    }
    if (dstOffset > dst.len || byteLen > dst.len - dstOffset) {
        return false;
    }
    bytes cap = vexrun_metal_buffer_size(bufHandle);
    if (srcOffset > cap || byteLen > cap - srcOffset) {
        return false;
    }
    u64 contents = vex_objc_send0(bufHandle, vex_objc_sel(VEX_STR_LIT("contents")));
    if (contents == 0u) {
        return false;
    }
    memcpy(dst.ptr + dstOffset, (const u8 *) (uintptr_t) contents + srcOffset, byteLen);
    return true;
}

static u64 vexrun_metal_pipeline_create_msl(u64 devHandle, const char *mslSource, const char *entryName)
{
    if (devHandle == 0u || !mslSource || !entryName) {
        return 0u;
    }
    struct VexRunMetalDevice *d = (struct VexRunMetalDevice *) (uintptr_t) devHandle;
    u64 pool = vex_objc_pool_push();
    u64 nsSrc = vex_objc_ns_string(vex_str_from_cstr(mslSource));
    u64 lib = vex_objc_send_new_library((*d).device,
                                        vex_objc_sel(VEX_STR_LIT("newLibraryWithSource:options:error:")),
                                        nsSrc, (u64) 0u);
    if (lib == 0u) {
        vex_objc_pool_pop(pool);
        return 0u;
    }
    u64 nsEntry = vex_objc_ns_string(vex_str_from_cstr(entryName));
    u64 fnObj = vex_objc_send1(lib, vex_objc_sel(VEX_STR_LIT("newFunctionWithName:")), nsEntry);
    vex_objc_release(lib);
    if (fnObj == 0u) {
        vex_objc_pool_pop(pool);
        return 0u;
    }
    u64 pipe = vex_objc_send_new_compute_pipeline(
        (*d).device,
        vex_objc_sel(VEX_STR_LIT("newComputePipelineStateWithFunction:error:")),
        fnObj);
    vex_objc_release(fnObj);
    vex_objc_pool_pop(pool);
    return pipe;
}

static fn vexrun_metal_pipeline_destroy(u64 pipeHandle)
{
    vex_objc_release(pipeHandle);
}

static bool vexrun_metal_dispatch_1d(u64 devHandle, u64 pipeHandle,
                                     u64 buf0, u64 buf1, u64 buf2, u32 threadCount)
{
    if (devHandle == 0u || pipeHandle == 0u || threadCount == 0u) {
        return false;
    }
    struct VexRunMetalDevice *d = (struct VexRunMetalDevice *) (uintptr_t) devHandle;
    u64 pool = vex_objc_pool_push();
    u64 cmd = vex_objc_send0((*d).queue, vex_objc_sel(VEX_STR_LIT("commandBuffer")));
    if (cmd == 0u) {
        vex_objc_pool_pop(pool);
        return false;
    }
    u64 enc = vex_objc_send0(cmd, vex_objc_sel(VEX_STR_LIT("computeCommandEncoder")));
    if (enc == 0u) {
        vex_objc_pool_pop(pool);
        return false;
    }
    vex_objc_send1(enc, vex_objc_sel(VEX_STR_LIT("setComputePipelineState:")), pipeHandle);
    u64 selSetBuf = vex_objc_sel(VEX_STR_LIT("setBuffer:offset:atIndex:"));
    if (buf0 != 0u) {
        vex_objc_send3(enc, selSetBuf, buf0, (u64) 0u, (u64) 0u);
    }
    if (buf1 != 0u) {
        vex_objc_send3(enc, selSetBuf, buf1, (u64) 0u, (u64) 1u);
    }
    if (buf2 != 0u) {
        vex_objc_send3(enc, selSetBuf, buf2, (u64) 0u, (u64) 2u);
    }
    u64 maxTg = vex_objc_send0(pipeHandle, vex_objc_sel(VEX_STR_LIT("maxTotalThreadsPerThreadgroup")));
    if (maxTg == 0u) {
        maxTg = 1u;
    }
    u64 tg = (u64) threadCount < maxTg ? (u64) threadCount : maxTg;
    vex_objc_send_dispatch_threads(enc, vex_objc_sel(VEX_STR_LIT("dispatchThreads:threadsPerThreadgroup:")),
                                   (u64) threadCount, (u64) 1u, (u64) 1u, tg, (u64) 1u, (u64) 1u);
    vex_objc_send0(enc, vex_objc_sel(VEX_STR_LIT("endEncoding")));
    vex_objc_send0(cmd, vex_objc_sel(VEX_STR_LIT("commit")));
    vex_objc_send0(cmd, vex_objc_sel(VEX_STR_LIT("waitUntilCompleted")));
    u64 status = vex_objc_send0(cmd, vex_objc_sel(VEX_STR_LIT("status")));
    vex_objc_pool_pop(pool);
    return status == (u64) 4u;
}

static const VexCapGpuOps s_vexrunMetalOps = {
    .isAvailable       = vexrun_metal_is_available,
    .deviceCreate      = vexrun_metal_device_create,
    .deviceDestroy     = vexrun_metal_device_destroy,
    .deviceName        = vexrun_metal_device_name,
    .waitIdle          = vexrun_metal_wait_idle,
    .bufferAlloc       = vexrun_metal_buffer_alloc,
    .bufferFree        = vexrun_metal_buffer_free,
    .bufferSize        = vexrun_metal_buffer_size,
    .bufferWrite       = vexrun_metal_buffer_write,
    .bufferRead        = vexrun_metal_buffer_read,
    .pipelineCreateMsl = vexrun_metal_pipeline_create_msl,
    .pipelineCreateSpv = nullptr,
    .pipelineDestroy   = vexrun_metal_pipeline_destroy,
    .dispatch1D        = vexrun_metal_dispatch_1d,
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
    if (vexrun_metal_is_available()) {
        u64 dev = vexrun_metal_device_create();
        if (dev != 0u) {
            const char *gpuName = vexrun_metal_device_name(dev);
            probe.hasGpu = true;
            probe.hasCompute = true;
            probe.unifiedMemory = vexrun_metal_device_has_unified_memory(dev);
            probe.maxTextureSize = 16384u;
            probe.name = gpuName != nullptr ? gpuName : "Apple GPU";
            probe.api = "Metal";
            vexrun_metal_device_destroy(dev);
        }
    }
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
