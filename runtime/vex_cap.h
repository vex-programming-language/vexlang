#ifndef VEX_CAP_H
#define VEX_CAP_H

#include "vex_runtime.h"
#include "vex_os_shim.h"
#include "vex_vexc_format.h"

#define VEX_CAP_MAX_PROCS 64u
#define VEX_CAP_MAX_ARGV  128u

/**
 * Result of probing the host GPU capabilities via the registered probe hook.
 */
typedef struct VexCapGpuProbe {
    bool   hasGpu;
    bool   hasCompute;
    bool   hasMeshShaders;
    bool   hasRayTracing;
    bool   unifiedMemory;
    u32    maxTextureSize;
    const char * name;
    const char * api;
} VexCapGpuProbe;

/**
 * Fixed-pool slot tracking a spawned child process and optional pipes.
 */
typedef struct VexCapProcSlot {
    i32  pid;
    i32  stdoutFd;
    i32  stdinFd;
    u32  gen;
    bool active;
} VexCapProcSlot;

/**
 * Optional vtable for thread pack capabilities.
 */
typedef struct VexCapThreadOps {
    u64 (*currentId)(void);
    fn  (*sleepMs)(u64 ms);
} VexCapThreadOps;

/**
 * Optional vtable for network pack capabilities.
 */
typedef struct VexCapNetOps {
    void *userData;
} VexCapNetOps;

/**
 * Optional vtable for GPU pack capabilities.
 */
typedef struct VexCapGpuOps {
    bool   (*isAvailable)(void);
    u64    (*deviceCreate)(void);
    fn     (*deviceDestroy)(u64 devHandle);
    const char * (*deviceName)(u64 devHandle);
    bool   (*waitIdle)(u64 devHandle);
    u64    (*bufferAlloc)(u64 devHandle, bytes sizeBytes);
    fn     (*bufferFree)(u64 bufHandle);
    bytes  (*bufferSize)(u64 bufHandle);
    bool   (*bufferWrite)(u64 bufHandle, bytes dstOffset, VexSlice_u8 src, bytes srcOffset, bytes len);
    bool   (*bufferRead)(u64 bufHandle, bytes srcOffset, VexSlice_u8 dst, bytes dstOffset, bytes len);
    u64    (*pipelineCreateMsl)(u64 devHandle, const char * mslSource, const char * entryName);
    u64    (*pipelineCreateSpv)(u64 devHandle, const u32 *spvWords, bytes byteLen, const char * entryName);
    fn     (*pipelineDestroy)(u64 pipeHandle);
    bool   (*dispatch1D)(u64 devHandle, u64 pipeHandle, u64 buf0, u64 buf1, u64 buf2, u32 threads);
    void  *userData;
} VexCapGpuOps;

/**
 * Optional vtable for window pack capabilities.
 */
typedef struct VexCapWindowOps {
    void *userData;
} VexCapWindowOps;

/**
 * Optional vtable for control pack capabilities.
 */
typedef struct VexCapControlOps {
    void *userData;
} VexCapControlOps;

/**
 * Runtime capability table holding enabled masks, optional pack vtables,
 * GPU probe hook, and a fixed 64-slot child process pool.
 */
typedef struct VexCapContext {
    u64                      enabledCaps;
    VexArena                *arena;
    const VexCapThreadOps   *threadOps;
    const VexCapNetOps      *netOps;
    const VexCapGpuOps      *gpuOps;
    const VexCapWindowOps   *windowOps;
    const VexCapControlOps  *controlOps;
    VexCapGpuProbe         (*gpuProbeFn)(void);
    VexCapProcSlot           procs[VEX_CAP_MAX_PROCS];
    u32                      nextProcGen;
} VexCapContext;

/**
 * Initializes a capability context with the given enabled mask and arena.
 * @param ctx         context to initialize
 * @param enabledCaps bitmask of VEX_CAP_* flags
 * @param arena       optional arena associated with this context
 */
fn vex_cap_init(VexCapContext *ctx, u64 enabledCaps, VexArena *arena);

/**
 * Checks whether all bits in requiredMask are enabled in ctx.
 * @param ctx          capability context
 * @param requiredMask bitmask of required VEX_CAP_* flags
 * @return true when all required capabilities are granted
 */
bool vex_cap_allows(const VexCapContext *ctx, u64 requiredMask);

/**
 * Parses a comma-separated capability list into a VEX_CAP_* bitmask.
 * Recognizes "all", "none", and tokens: sys, io, thread, net, gpu, window, control.
 * @param csv NUL-terminated comma-separated capability string
 * @return parsed capability bitmask
 */
u64 vex_cap_parse_csv(const char * csv);

/**
 * Registers an optional host GPU probe callback.
 * @param ctx   capability context
 * @param fnPtr probe callback returning VexCapGpuProbe
 */
fn vex_cap_register_gpu_probe(VexCapContext *ctx, VexCapGpuProbe (*fnPtr)(void));

/**
 * Registers optional thread pack operations.
 * @param ctx capability context
 * @param ops thread vtable pointer
 */
fn vex_cap_register_thread(VexCapContext *ctx, const VexCapThreadOps *ops);

/**
 * Registers optional network pack operations.
 * @param ctx capability context
 * @param ops network vtable pointer
 */
fn vex_cap_register_net(VexCapContext *ctx, const VexCapNetOps *ops);

/**
 * Registers optional GPU pack operations.
 * @param ctx capability context
 * @param ops GPU vtable pointer
 */
fn vex_cap_register_gpu(VexCapContext *ctx, const VexCapGpuOps *ops);

/**
 * Registers optional window pack operations.
 * @param ctx capability context
 * @param ops window vtable pointer
 */
fn vex_cap_register_window(VexCapContext *ctx, const VexCapWindowOps *ops);

/**
 * Registers optional control pack operations.
 * @param ctx capability context
 * @param ops control vtable pointer
 */
fn vex_cap_register_control(VexCapContext *ctx, const VexCapControlOps *ops);

/**
 * Returns the host OS name when VEX_CAP_SYS is enabled.
 * @param ctx capability context
 * @return OS name string or NULL if denied
 */
const char * vex_cap_sys_os_name(const VexCapContext *ctx);

/**
 * Returns the host CPU architecture name when VEX_CAP_SYS is enabled.
 * @param ctx capability context
 * @return architecture string or NULL if denied
 */
const char * vex_cap_sys_arch(const VexCapContext *ctx);

/**
 * Returns the online logical CPU count when VEX_CAP_SYS is enabled.
 * @param ctx capability context
 * @return CPU count or 0 if denied
 */
u32 vex_cap_sys_cpu_count(const VexCapContext *ctx);

/**
 * Returns the host memory page size in bytes when VEX_CAP_SYS is enabled.
 * @param ctx capability context
 * @return page size in bytes or 0 if denied
 */
bytes vex_cap_sys_page_size(const VexCapContext *ctx);

/**
 * Returns monotonic time in nanoseconds when VEX_CAP_SYS is enabled.
 * @param ctx capability context
 * @return monotonic nanoseconds or 0 if denied
 */
u64 vex_cap_sys_nano_time(const VexCapContext *ctx);

/**
 * Returns monotonic time in milliseconds when VEX_CAP_SYS is enabled.
 * @param ctx capability context
 * @return monotonic milliseconds or 0 if denied
 */
u64 vex_cap_sys_millis(const VexCapContext *ctx);

/**
 * Reads an environment variable when VEX_CAP_SYS is enabled.
 * @param ctx  capability context
 * @param name variable name
 * @return value string or NULL if denied or unset
 */
const char * vex_cap_sys_env(const VexCapContext *ctx, const char * name);

/**
 * Probes host GPU capabilities via the registered hook when VEX_CAP_SYS is enabled.
 * @param ctx      capability context
 * @param outProbe output probe record
 * @return true when a probe hook was invoked and populated outProbe
 */
bool vex_cap_sys_probe_gpu(const VexCapContext *ctx, VexCapGpuProbe *outProbe);

/**
 * Spawns a child process using the fixed 64-slot pool when VEX_CAP_IO is enabled.
 * @param ctx           capability context
 * @param exePath       executable path (used as argv[0])
 * @param args          argument slice passed as argv[1..]
 * @param captureStdout true to pipe child stdout for reading
 * @param pipeStdin     true to pipe child stdin for writing
 * @return nonzero generation-tagged handle on success, or 0 on failure/denial
 */
u64 vex_cap_proc_spawn(VexCapContext *ctx, const char * exePath, const char *const *args, bytes argCount,
                       bool captureStdout, bool pipeStdin);

/**
 * Reads available bytes from a spawned child's captured stdout pipe.
 * @param ctx        capability context
 * @param procHandle generation-tagged process handle
 * @param dst        destination byte slice
 * @return bytes read, 0 on EOF, or -1 on error/denial
 */
i64 vex_cap_proc_read(VexCapContext *ctx, u64 procHandle, VexSlice_u8 dst);

/**
 * Writes bytes to a spawned child's stdin pipe.
 * @param ctx        capability context
 * @param procHandle generation-tagged process handle
 * @param src        source byte slice
 * @return bytes written, or -1 on error/denial
 */
i64 vex_cap_proc_write(VexCapContext *ctx, u64 procHandle, VexSlice_u8 src);

/**
 * Waits for a spawned child process to terminate and returns its exit code.
 * @param ctx        capability context
 * @param procHandle generation-tagged process handle
 * @return exit code on normal exit, or -1 on error/denial
 */
i32 vex_cap_proc_wait(VexCapContext *ctx, u64 procHandle);

/**
 * Sends a termination signal to a spawned child process.
 * @param ctx        capability context
 * @param procHandle generation-tagged process handle
 * @return true if the signal was delivered
 */
bool vex_cap_proc_kill(VexCapContext *ctx, u64 procHandle);

/**
 * Closes any open pipe descriptors and releases the fixed pool slot.
 * @param ctx        capability context
 * @param procHandle generation-tagged process handle
 */
fn vex_cap_proc_close(VexCapContext *ctx, u64 procHandle);

/**
 * Returns true when VEX_CAP_GPU is enabled and the host GPU backend reports availability.
 * @param ctx capability context
 * @return true if a GPU backend is available
 */
bool vex_cap_gpu_is_available(const VexCapContext *ctx);

/**
 * Creates a host GPU device handle when VEX_CAP_GPU is enabled.
 * @param ctx capability context
 * @return opaque device handle, or 0 if denied or unavailable
 */
u64 vex_cap_gpu_device_create(const VexCapContext *ctx);

/**
 * Destroys a host GPU device handle when VEX_CAP_GPU is enabled.
 * @param ctx       capability context
 * @param devHandle GPU device handle
 */
fn vex_cap_gpu_device_destroy(const VexCapContext *ctx, u64 devHandle);

/**
 * Returns the host GPU device name when VEX_CAP_GPU is enabled.
 * @param ctx       capability context
 * @param devHandle GPU device handle
 * @return device name string or "none" if denied or unavailable
 */
const char * vex_cap_gpu_device_name(const VexCapContext *ctx, u64 devHandle);

/**
 * Waits for all pending work on a host GPU device when VEX_CAP_GPU is enabled.
 * @param ctx       capability context
 * @param devHandle GPU device handle
 * @return true on success, false if denied or unavailable
 */
bool vex_cap_gpu_wait_idle(const VexCapContext *ctx, u64 devHandle);

/**
 * Allocates a GPU buffer of sizeBytes when VEX_CAP_GPU is enabled.
 * @param ctx       capability context
 * @param devHandle GPU device handle
 * @param sizeBytes byte capacity to allocate
 * @return opaque buffer handle, or 0 if denied or unavailable
 */
u64 vex_cap_gpu_buffer_alloc(const VexCapContext *ctx, u64 devHandle, bytes sizeBytes);

/**
 * Releases a GPU buffer handle when VEX_CAP_GPU is enabled.
 * @param ctx       capability context
 * @param bufHandle GPU buffer handle
 */
fn vex_cap_gpu_buffer_free(const VexCapContext *ctx, u64 bufHandle);

/**
 * Returns the byte capacity of a GPU buffer when VEX_CAP_GPU is enabled.
 * @param ctx       capability context
 * @param bufHandle GPU buffer handle
 * @return byte size, or 0 if denied or unavailable
 */
bytes vex_cap_gpu_buffer_size(const VexCapContext *ctx, u64 bufHandle);

/**
 * Copies len bytes from CPU src slice into a GPU buffer when VEX_CAP_GPU is enabled.
 * @param ctx       capability context
 * @param bufHandle destination GPU buffer handle
 * @param dstOffset byte offset in destination buffer
 * @param src       source CPU byte slice
 * @param srcOffset byte offset in source slice
 * @param len       number of bytes to copy
 * @return true on success, false if denied or unavailable
 */
bool vex_cap_gpu_buffer_write(const VexCapContext *ctx, u64 bufHandle, bytes dstOffset,
                              VexSlice_u8 src, bytes srcOffset, bytes len);

/**
 * Copies len bytes from a GPU buffer into CPU dst slice when VEX_CAP_GPU is enabled.
 * @param ctx       capability context
 * @param bufHandle source GPU buffer handle
 * @param srcOffset byte offset in source buffer
 * @param dst       destination CPU byte slice
 * @param dstOffset byte offset in destination slice
 * @param len       number of bytes to copy
 * @return true on success, false if denied or unavailable
 */
bool vex_cap_gpu_buffer_read(const VexCapContext *ctx, u64 bufHandle, bytes srcOffset,
                             VexSlice_u8 dst, bytes dstOffset, bytes len);

/**
 * Creates a compute pipeline from Metal Shading Language source when VEX_CAP_GPU is enabled.
 * @param ctx       capability context
 * @param devHandle GPU device handle
 * @param mslSource NUL-terminated MSL source string
 * @param entryName compute kernel entry point name
 * @return opaque pipeline handle, or 0 if denied or unavailable
 */
u64 vex_cap_gpu_pipeline_create_msl(const VexCapContext *ctx, u64 devHandle,
                                    const char * mslSource, const char * entryName);

/**
 * Creates a compute pipeline from in-memory SPIR-V words when VEX_CAP_GPU is enabled.
 * @param ctx       capability context
 * @param devHandle GPU device handle
 * @param spvWords  pointer to SPIR-V binary word array
 * @param byteLen   byte length of SPIR-V payload
 * @param entryName compute kernel entry point name
 * @return opaque pipeline handle, or 0 if denied or unavailable
 */
u64 vex_cap_gpu_pipeline_create_spv(const VexCapContext *ctx, u64 devHandle,
                                    const u32 *spvWords, bytes byteLen, const char * entryName);

/**
 * Destroys a GPU compute pipeline handle when VEX_CAP_GPU is enabled.
 * @param ctx        capability context
 * @param pipeHandle GPU pipeline handle
 */
fn vex_cap_gpu_pipeline_destroy(const VexCapContext *ctx, u64 pipeHandle);

/**
 * Dispatches a 1D compute shader binding up to 3 buffers when VEX_CAP_GPU is enabled.
 * @param ctx        capability context
 * @param devHandle  GPU device handle
 * @param pipeHandle GPU pipeline handle
 * @param buf0       buffer bound at slot 0 (0 to skip)
 * @param buf1       buffer bound at slot 1 (0 to skip)
 * @param buf2       buffer bound at slot 2 (0 to skip)
 * @param threads    number of 1D threads to dispatch
 * @return true on success, false if denied or unavailable
 */
bool vex_cap_gpu_dispatch_1d(const VexCapContext *ctx, u64 devHandle, u64 pipeHandle,
                             u64 buf0, u64 buf1, u64 buf2, u32 threads);

/**
 * Returns true when VEX_CAP_IO is enabled and path exists on disk.
 * @param ctx  capability context
 * @param path filesystem path
 * @return true if path exists and is accessible
 */
bool vex_cap_io_file_exists(const VexCapContext *ctx, const char * path);

/**
 * Reads an entire file into arena memory when VEX_CAP_IO is enabled.
 * @param ctx   capability context
 * @param arena destination arena for file bytes
 * @param path  filesystem path
 * @return byte slice containing file contents (empty on error or denial)
 */
VexSlice_u8 vex_cap_io_file_read_all(const VexCapContext *ctx, VexArena *arena, const char * path);

/**
 * Writes all bytes of data to path when VEX_CAP_IO is enabled.
 * @param ctx  capability context
 * @param path destination filesystem path
 * @param data byte slice to write
 * @return true on success, false on error or denial
 */
bool vex_cap_io_file_write_all(const VexCapContext *ctx, const char * path, VexSlice_u8 data);

/**
 * Returns an opaque identifier for the calling OS thread when VEX_CAP_THREAD is enabled.
 * @param ctx capability context
 * @return thread identifier, or 0 if denied
 */
u64 vex_cap_thread_current_id(const VexCapContext *ctx);

/**
 * Sleeps the calling thread for ms milliseconds when VEX_CAP_THREAD is enabled.
 * @param ctx capability context
 * @param ms  sleep duration in milliseconds
 */
fn vex_cap_thread_sleep_ms(const VexCapContext *ctx, u64 ms);

#endif
