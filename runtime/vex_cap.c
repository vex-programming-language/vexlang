#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "vex_cap.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if !defined(_WIN32)
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

static bool vex_cap_token_eq(const char * start, bytes len, const char * lit)
{
    bytes litLen = strlen(lit);
    if (len != litLen) {
        return false;
    }
    for (bytes i = 0u; i < len; i++) {
        utf8 a = start[i];
        utf8 b = lit[i];
        if (a >= 'A' && a <= 'Z') {
            a = (utf8) (a + ('a' - 'A'));
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

static VexCapProcSlot *vex_cap_resolve_slot(VexCapContext *ctx, u64 procHandle)
{
    if (!ctx || procHandle == 0u) {
        return NULL;
    }
    u32 rawIdx = (u32) (procHandle & 0xFFFFFFFFULL);
    u32 gen = (u32) (procHandle >> 32u);
    if (rawIdx == 0u || rawIdx > VEX_CAP_MAX_PROCS || gen == 0u) {
        return NULL;
    }
    VexCapProcSlot *slot = &(*ctx).procs[rawIdx - 1u];
    if (!(*slot).active || (*slot).gen != gen) {
        return NULL;
    }
    return slot;
}

fn vex_cap_init(VexCapContext *ctx, u64 enabledCaps, VexArena *arena)
{
    if (!ctx) {
        return;
    }
    memset(ctx, 0, sizeof(VexCapContext));
    (*ctx).enabledCaps = enabledCaps;
    (*ctx).arena = arena;
    (*ctx).nextProcGen = 1u;
    for (u32 i = 0u; i < VEX_CAP_MAX_PROCS; i++) {
        (*ctx).procs[i].pid = -1;
        (*ctx).procs[i].stdoutFd = -1;
        (*ctx).procs[i].stdinFd = -1;
    }
}

bool vex_cap_allows(const VexCapContext *ctx, u64 requiredMask)
{
    if (!ctx) {
        return false;
    }
    return ((*ctx).enabledCaps & requiredMask) == requiredMask;
}

u64 vex_cap_parse_csv(const char * csv)
{
    if (!csv || (*csv) == '\0') {
        return VEX_CAP_NONE;
    }
    u64 mask = VEX_CAP_NONE;
    const char * cur = csv;
    while ((*cur) != '\0') {
        while ((*cur) == ' ' || (*cur) == '\t' || (*cur) == ',') {
            cur = cur + 1;
        }
        if ((*cur) == '\0') {
            break;
        }
        const char * start = cur;
        while ((*cur) != '\0' && (*cur) != ',') {
            cur = cur + 1;
        }
        bytes len = (bytes) (cur - start);
        while (len > 0u && (start[len - 1u] == ' ' || start[len - 1u] == '\t')) {
            len = len - 1u;
        }
        if (vex_cap_token_eq(start, len, "all")) {
            mask = VEX_CAP_ALL;
        } else if (vex_cap_token_eq(start, len, "none")) {
            mask = VEX_CAP_NONE;
        } else if (vex_cap_token_eq(start, len, "sys")) {
            mask = mask | VEX_CAP_SYS;
        } else if (vex_cap_token_eq(start, len, "io")) {
            mask = mask | VEX_CAP_IO;
        } else if (vex_cap_token_eq(start, len, "thread")) {
            mask = mask | VEX_CAP_THREAD;
        } else if (vex_cap_token_eq(start, len, "net")) {
            mask = mask | VEX_CAP_NET;
        } else if (vex_cap_token_eq(start, len, "gpu")) {
            mask = mask | VEX_CAP_GPU;
        } else if (vex_cap_token_eq(start, len, "window")) {
            mask = mask | VEX_CAP_WINDOW;
        } else if (vex_cap_token_eq(start, len, "control")) {
            mask = mask | VEX_CAP_CONTROL;
        }
    }
    return mask;
}

fn vex_cap_register_gpu_probe(VexCapContext *ctx, VexCapGpuProbe (*fnPtr)(void))
{
    if (!ctx) {
        return;
    }
    (*ctx).gpuProbeFn = fnPtr;
}

fn vex_cap_register_thread(VexCapContext *ctx, const VexCapThreadOps *ops)
{
    if (!ctx) {
        return;
    }
    (*ctx).threadOps = ops;
}

fn vex_cap_register_net(VexCapContext *ctx, const VexCapNetOps *ops)
{
    if (!ctx) {
        return;
    }
    (*ctx).netOps = ops;
}

fn vex_cap_register_gpu(VexCapContext *ctx, const VexCapGpuOps *ops)
{
    if (!ctx) {
        return;
    }
    (*ctx).gpuOps = ops;
}

fn vex_cap_register_window(VexCapContext *ctx, const VexCapWindowOps *ops)
{
    if (!ctx) {
        return;
    }
    (*ctx).windowOps = ops;
}

fn vex_cap_register_control(VexCapContext *ctx, const VexCapControlOps *ops)
{
    if (!ctx) {
        return;
    }
    (*ctx).controlOps = ops;
}

const char * vex_cap_sys_os_name(const VexCapContext *ctx)
{
    if (!vex_cap_allows(ctx, VEX_CAP_SYS)) {
        return NULL;
    }
#if defined(__APPLE__)
    return "macOS";
#elif defined(__linux__)
    return "Linux";
#elif defined(_WIN32)
    return "Windows";
#else
    return "unknown";
#endif
}

const char * vex_cap_sys_arch(const VexCapContext *ctx)
{
    if (!vex_cap_allows(ctx, VEX_CAP_SYS)) {
        return NULL;
    }
#if defined(__aarch64__) || defined(_M_ARM64)
    return "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
    return "x86_64";
#else
    return "unknown";
#endif
}

u32 vex_cap_sys_cpu_count(const VexCapContext *ctx)
{
    if (!vex_cap_allows(ctx, VEX_CAP_SYS)) {
        return 0u;
    }
    return vex_os_cpu_count();
}

bytes vex_cap_sys_page_size(const VexCapContext *ctx)
{
    if (!vex_cap_allows(ctx, VEX_CAP_SYS)) {
        return 0u;
    }
    return vex_os_page_size();
}

u64 vex_cap_sys_nano_time(const VexCapContext *ctx)
{
    if (!vex_cap_allows(ctx, VEX_CAP_SYS)) {
        return 0u;
    }
#if !defined(_WIN32)
    struct timespec ts;
    memset(&ts, 0, sizeof(ts));
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0u;
    }
    return ((u64) ts.tv_sec * 1000000000ULL) + (u64) ts.tv_nsec;
#else
    return 0u;
#endif
}

u64 vex_cap_sys_millis(const VexCapContext *ctx)
{
    if (!vex_cap_allows(ctx, VEX_CAP_SYS)) {
        return 0u;
    }
    return vex_cap_sys_nano_time(ctx) / 1000000ULL;
}

const char * vex_cap_sys_env(const VexCapContext *ctx, const char * name)
{
    if (!vex_cap_allows(ctx, VEX_CAP_SYS)) {
        return NULL;
    }
    if (!name || (*name) == '\0') {
        return NULL;
    }
    return getenv(name);
}

bool vex_cap_sys_probe_gpu(const VexCapContext *ctx, VexCapGpuProbe *outProbe)
{
    if (!outProbe) {
        return false;
    }
    memset(outProbe, 0, sizeof(VexCapGpuProbe));
    (*outProbe).name = "none";
    (*outProbe).api = "none";
    if (!vex_cap_allows(ctx, VEX_CAP_SYS)) {
        return false;
    }
    if ((*ctx).gpuProbeFn == NULL) {
        return false;
    }
    *outProbe = (*ctx).gpuProbeFn();
    return true;
}

u64 vex_cap_proc_spawn(VexCapContext *ctx, const char * exePath, const char *const *args, bytes argCount,
                       bool captureStdout, bool pipeStdin)
{
    if (!vex_cap_allows(ctx, VEX_CAP_IO)) {
        return 0u;
    }
    if (!exePath || (*exePath) == '\0') {
        return 0u;
    }
#if !defined(_WIN32)
    if (argCount + 2u > VEX_CAP_MAX_ARGV) {
        return 0u;
    }
    if (argCount > 0u && !args) {
        return 0u;
    }

    u32 slotIdx = VEX_CAP_MAX_PROCS;
    for (u32 i = 0u; i < VEX_CAP_MAX_PROCS; i++) {
        if (!(*ctx).procs[i].active) {
            slotIdx = i;
            break;
        }
    }
    if (slotIdx == VEX_CAP_MAX_PROCS) {
        return 0u;
    }

    utf8 *argv[VEX_CAP_MAX_ARGV];
    argv[0] = (utf8 *) (uintptr_t) exePath;
    for (bytes i = 0u; i < argCount; i++) {
        argv[i + 1u] = (utf8 *) (uintptr_t) args[i];
    }
    argv[argCount + 1u] = NULL;

    i32 stdoutPipe[2] = { -1, -1 };
    i32 stdinPipe[2] = { -1, -1 };
    if (captureStdout) {
        if (pipe(stdoutPipe) != 0) {
            return 0u;
        }
        fcntl(stdoutPipe[0], F_SETFD, FD_CLOEXEC);
        fcntl(stdoutPipe[1], F_SETFD, FD_CLOEXEC);
    }
    if (pipeStdin) {
        if (pipe(stdinPipe) != 0) {
            if (stdoutPipe[0] >= 0) {
                close(stdoutPipe[0]);
            }
            if (stdoutPipe[1] >= 0) {
                close(stdoutPipe[1]);
            }
            return 0u;
        }
        fcntl(stdinPipe[0], F_SETFD, FD_CLOEXEC);
        fcntl(stdinPipe[1], F_SETFD, FD_CLOEXEC);
    }

    posix_spawn_file_actions_t actions;
    i32 rc = posix_spawn_file_actions_init(&actions);
    if (rc != 0) {
        if (stdoutPipe[0] >= 0) {
            close(stdoutPipe[0]);
        }
        if (stdoutPipe[1] >= 0) {
            close(stdoutPipe[1]);
        }
        if (stdinPipe[0] >= 0) {
            close(stdinPipe[0]);
        }
        if (stdinPipe[1] >= 0) {
            close(stdinPipe[1]);
        }
        return 0u;
    }

    if (captureStdout) {
        posix_spawn_file_actions_adddup2(&actions, stdoutPipe[1], STDOUT_FILENO);
        posix_spawn_file_actions_addclose(&actions, stdoutPipe[0]);
        posix_spawn_file_actions_addclose(&actions, stdoutPipe[1]);
    }
    if (pipeStdin) {
        posix_spawn_file_actions_adddup2(&actions, stdinPipe[0], STDIN_FILENO);
        posix_spawn_file_actions_addclose(&actions, stdinPipe[0]);
        posix_spawn_file_actions_addclose(&actions, stdinPipe[1]);
    }

    pid_t pid = -1;
    rc = posix_spawn(&pid, exePath, &actions, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&actions);

    if (stdoutPipe[1] >= 0) {
        close(stdoutPipe[1]);
    }
    if (stdinPipe[0] >= 0) {
        close(stdinPipe[0]);
    }

    if (rc != 0 || pid <= 0) {
        if (stdoutPipe[0] >= 0) {
            close(stdoutPipe[0]);
        }
        if (stdinPipe[1] >= 0) {
            close(stdinPipe[1]);
        }
        return 0u;
    }

    u32 gen = (*ctx).nextProcGen;
    if (gen == 0u) {
        gen = 1u;
    }
    (*ctx).nextProcGen = gen + 1u;
    if ((*ctx).nextProcGen == 0u) {
        (*ctx).nextProcGen = 1u;
    }

    VexCapProcSlot *slot = &(*ctx).procs[slotIdx];
    (*slot).pid = (i32) pid;
    (*slot).stdoutFd = stdoutPipe[0];
    (*slot).stdinFd = stdinPipe[1];
    (*slot).gen = gen;
    (*slot).active = true;

    return ((u64) gen << 32u) | (u64) (slotIdx + 1u);
#else
    (void) args;
    (void) captureStdout;
    (void) pipeStdin;
    return 0u;
#endif
}

i64 vex_cap_proc_read(VexCapContext *ctx, u64 procHandle, VexSlice_u8 dst)
{
    if (!vex_cap_allows(ctx, VEX_CAP_IO)) {
        return -1;
    }
    VexCapProcSlot *slot = vex_cap_resolve_slot(ctx, procHandle);
    if (!slot || (*slot).stdoutFd < 0) {
        return -1;
    }
    if (dst.len == 0u) {
        return 0;
    }
    if (!dst.ptr) {
        return -1;
    }
#if !defined(_WIN32)
    ssize_t n = -1;
    do {
        n = read((*slot).stdoutFd, dst.ptr, (size_t) dst.len);
    } while (n < 0 && errno == EINTR);
    return (i64) n;
#else
    return -1;
#endif
}

i64 vex_cap_proc_write(VexCapContext *ctx, u64 procHandle, VexSlice_u8 src)
{
    if (!vex_cap_allows(ctx, VEX_CAP_IO)) {
        return -1;
    }
    VexCapProcSlot *slot = vex_cap_resolve_slot(ctx, procHandle);
    if (!slot || (*slot).stdinFd < 0) {
        return -1;
    }
    if (src.len == 0u) {
        return 0;
    }
    if (!src.ptr) {
        return -1;
    }
#if !defined(_WIN32)
    ssize_t n = -1;
    do {
        n = write((*slot).stdinFd, src.ptr, (size_t) src.len);
    } while (n < 0 && errno == EINTR);
    return (i64) n;
#else
    return -1;
#endif
}

i32 vex_cap_proc_wait(VexCapContext *ctx, u64 procHandle)
{
    if (!vex_cap_allows(ctx, VEX_CAP_IO)) {
        return -1;
    }
    VexCapProcSlot *slot = vex_cap_resolve_slot(ctx, procHandle);
    if (!slot || (*slot).pid <= 0) {
        return -1;
    }
#if !defined(_WIN32)
    i32 status = 0;
    pid_t res = -1;
    do {
        res = waitpid((pid_t) (*slot).pid, &status, 0);
    } while (res < 0 && errno == EINTR);
    if (res < 0) {
        return -1;
    }
    (*slot).pid = -1;
    if (WIFEXITED(status)) {
        return (i32) WEXITSTATUS(status);
    }
    return -1;
#else
    return -1;
#endif
}

bool vex_cap_proc_kill(VexCapContext *ctx, u64 procHandle)
{
    if (!vex_cap_allows(ctx, VEX_CAP_IO)) {
        return false;
    }
    VexCapProcSlot *slot = vex_cap_resolve_slot(ctx, procHandle);
    if (!slot || (*slot).pid <= 0) {
        return false;
    }
#if !defined(_WIN32)
    return kill((pid_t) (*slot).pid, SIGTERM) == 0;
#else
    return false;
#endif
}

fn vex_cap_proc_close(VexCapContext *ctx, u64 procHandle)
{
    VexCapProcSlot *slot = vex_cap_resolve_slot(ctx, procHandle);
    if (!slot) {
        return;
    }
#if !defined(_WIN32)
    if ((*slot).stdoutFd >= 0) {
        close((*slot).stdoutFd);
        (*slot).stdoutFd = -1;
    }
    if ((*slot).stdinFd >= 0) {
        close((*slot).stdinFd);
        (*slot).stdinFd = -1;
    }
#endif
    (*slot).pid = -1;
    (*slot).gen = 0u;
    (*slot).active = false;
}

bool vex_cap_gpu_is_available(const VexCapContext *ctx)
{
    if (!vex_cap_allows(ctx, VEX_CAP_GPU)) {
        return false;
    }
    if ((*ctx).gpuOps == nullptr || (*(*ctx).gpuOps).isAvailable == nullptr) {
        return false;
    }
    return (*(*ctx).gpuOps).isAvailable();
}

u64 vex_cap_gpu_device_create(const VexCapContext *ctx)
{
    if (!vex_cap_allows(ctx, VEX_CAP_GPU)) {
        return 0u;
    }
    if ((*ctx).gpuOps == nullptr || (*(*ctx).gpuOps).deviceCreate == nullptr) {
        return 0u;
    }
    return (*(*ctx).gpuOps).deviceCreate();
}

fn vex_cap_gpu_device_destroy(const VexCapContext *ctx, u64 devHandle)
{
    if (!vex_cap_allows(ctx, VEX_CAP_GPU)) {
        return;
    }
    if ((*ctx).gpuOps == nullptr || (*(*ctx).gpuOps).deviceDestroy == nullptr) {
        return;
    }
    (*(*ctx).gpuOps).deviceDestroy(devHandle);
}

const char * vex_cap_gpu_device_name(const VexCapContext *ctx, u64 devHandle)
{
    if (!vex_cap_allows(ctx, VEX_CAP_GPU)) {
        return "none";
    }
    if ((*ctx).gpuOps == nullptr || (*(*ctx).gpuOps).deviceName == nullptr) {
        return "none";
    }
    return (*(*ctx).gpuOps).deviceName(devHandle);
}

bool vex_cap_gpu_wait_idle(const VexCapContext *ctx, u64 devHandle)
{
    if (!vex_cap_allows(ctx, VEX_CAP_GPU)) {
        return false;
    }
    if ((*ctx).gpuOps == nullptr || (*(*ctx).gpuOps).waitIdle == nullptr) {
        return false;
    }
    return (*(*ctx).gpuOps).waitIdle(devHandle);
}

u64 vex_cap_gpu_buffer_alloc(const VexCapContext *ctx, u64 devHandle, bytes sizeBytes)
{
    if (!vex_cap_allows(ctx, VEX_CAP_GPU)) {
        return 0u;
    }
    if ((*ctx).gpuOps == nullptr || (*(*ctx).gpuOps).bufferAlloc == nullptr) {
        return 0u;
    }
    return (*(*ctx).gpuOps).bufferAlloc(devHandle, sizeBytes);
}

fn vex_cap_gpu_buffer_free(const VexCapContext *ctx, u64 bufHandle)
{
    if (!vex_cap_allows(ctx, VEX_CAP_GPU)) {
        return;
    }
    if ((*ctx).gpuOps == nullptr || (*(*ctx).gpuOps).bufferFree == nullptr) {
        return;
    }
    (*(*ctx).gpuOps).bufferFree(bufHandle);
}

bytes vex_cap_gpu_buffer_size(const VexCapContext *ctx, u64 bufHandle)
{
    if (!vex_cap_allows(ctx, VEX_CAP_GPU)) {
        return 0u;
    }
    if ((*ctx).gpuOps == nullptr || (*(*ctx).gpuOps).bufferSize == nullptr) {
        return 0u;
    }
    return (*(*ctx).gpuOps).bufferSize(bufHandle);
}

bool vex_cap_gpu_buffer_write(const VexCapContext *ctx, u64 bufHandle, bytes dstOffset,
                              VexSlice_u8 src, bytes srcOffset, bytes len)
{
    if (!vex_cap_allows(ctx, VEX_CAP_GPU)) {
        return false;
    }
    if ((*ctx).gpuOps == nullptr || (*(*ctx).gpuOps).bufferWrite == nullptr) {
        return false;
    }
    return (*(*ctx).gpuOps).bufferWrite(bufHandle, dstOffset, src, srcOffset, len);
}

bool vex_cap_gpu_buffer_read(const VexCapContext *ctx, u64 bufHandle, bytes srcOffset,
                             VexSlice_u8 dst, bytes dstOffset, bytes len)
{
    if (!vex_cap_allows(ctx, VEX_CAP_GPU)) {
        return false;
    }
    if ((*ctx).gpuOps == nullptr || (*(*ctx).gpuOps).bufferRead == nullptr) {
        return false;
    }
    return (*(*ctx).gpuOps).bufferRead(bufHandle, srcOffset, dst, dstOffset, len);
}

u64 vex_cap_gpu_pipeline_create_msl(const VexCapContext *ctx, u64 devHandle,
                                    const char * mslSource, const char * entryName)
{
    if (!vex_cap_allows(ctx, VEX_CAP_GPU)) {
        return 0u;
    }
    if ((*ctx).gpuOps == nullptr || (*(*ctx).gpuOps).pipelineCreateMsl == nullptr) {
        return 0u;
    }
    return (*(*ctx).gpuOps).pipelineCreateMsl(devHandle, mslSource, entryName);
}

u64 vex_cap_gpu_pipeline_create_spv(const VexCapContext *ctx, u64 devHandle,
                                    const u32 *spvWords, bytes byteLen, const char * entryName)
{
    if (!vex_cap_allows(ctx, VEX_CAP_GPU)) {
        return 0u;
    }
    if ((*ctx).gpuOps == nullptr || (*(*ctx).gpuOps).pipelineCreateSpv == nullptr) {
        return 0u;
    }
    return (*(*ctx).gpuOps).pipelineCreateSpv(devHandle, spvWords, byteLen, entryName);
}

fn vex_cap_gpu_pipeline_destroy(const VexCapContext *ctx, u64 pipeHandle)
{
    if (!vex_cap_allows(ctx, VEX_CAP_GPU)) {
        return;
    }
    if ((*ctx).gpuOps == nullptr || (*(*ctx).gpuOps).pipelineDestroy == nullptr) {
        return;
    }
    (*(*ctx).gpuOps).pipelineDestroy(pipeHandle);
}

bool vex_cap_gpu_dispatch_1d(const VexCapContext *ctx, u64 devHandle, u64 pipeHandle,
                             u64 buf0, u64 buf1, u64 buf2, u32 threads)
{
    if (!vex_cap_allows(ctx, VEX_CAP_GPU)) {
        return false;
    }
    if ((*ctx).gpuOps == nullptr || (*(*ctx).gpuOps).dispatch1D == nullptr) {
        return false;
    }
    return (*(*ctx).gpuOps).dispatch1D(devHandle, pipeHandle, buf0, buf1, buf2, threads);
}

bool vex_cap_io_file_exists(const VexCapContext *ctx, const char * path)
{
    if (!vex_cap_allows(ctx, VEX_CAP_IO) || !path || path[0] == '\0') {
        return false;
    }
#if !defined(_WIN32)
    struct stat st;
    return stat(path, &st) == 0;
#else
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    fclose(fp);
    return true;
#endif
}

VexSlice_u8 vex_cap_io_file_read_all(const VexCapContext *ctx, VexArena *arena, const char * path)
{
    VexSlice_u8 empty;
    empty.ptr = nullptr;
    empty.len = 0u;
    if (!vex_cap_allows(ctx, VEX_CAP_IO) || !arena || !path || path[0] == '\0') {
        return empty;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return empty;
    }
    (discard) fseek(fp, 0, SEEK_END);
    long szRaw = ftell(fp);
    (discard) fseek(fp, 0, SEEK_SET);
    if (szRaw < 0) {
        fclose(fp);
        return empty;
    }
    bytes sz = (bytes) szRaw;
    if (sz == 0u) {
        fclose(fp);
        return empty;
    }
    u64 hid = 0u;
    u8 *buf = (u8 *) vex_arena_try_alloc(arena, 0x43415001ULL, sz, &hid);
    if (!buf) {
        fclose(fp);
        return empty;
    }
    bytes got = fread(buf, 1u, sz, fp);
    fclose(fp);
    if (got != sz) {
        return empty;
    }
    VexSlice_u8 out;
    out.ptr = buf;
    out.len = sz;
    return out;
}

bool vex_cap_io_file_write_all(const VexCapContext *ctx, const char * path, VexSlice_u8 data)
{
    if (!vex_cap_allows(ctx, VEX_CAP_IO) || !path || path[0] == '\0') {
        return false;
    }
    if (data.len > 0u && !data.ptr) {
        return false;
    }
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        return false;
    }
    bool ok = (data.len == 0u) || (fwrite(data.ptr, 1u, data.len, fp) == data.len);
    if (fclose(fp) != 0) {
        ok = false;
    }
    return ok;
}

u64 vex_cap_thread_current_id(const VexCapContext *ctx)
{
    if (!vex_cap_allows(ctx, VEX_CAP_THREAD)) {
        return 0u;
    }
    if ((*ctx).threadOps != nullptr && (*(*ctx).threadOps).currentId != nullptr) {
        return (*(*ctx).threadOps).currentId();
    }
#if defined(__APPLE__)
    uint64_t tid = 0u;
    (discard) pthread_threadid_np(nullptr, &tid);
    return (u64) tid;
#elif !defined(_WIN32)
    return (u64) (uintptr_t) pthread_self();
#else
    return 0u;
#endif
}

fn vex_cap_thread_sleep_ms(const VexCapContext *ctx, u64 ms)
{
    if (!vex_cap_allows(ctx, VEX_CAP_THREAD)) {
        return;
    }
    if ((*ctx).threadOps != nullptr && (*(*ctx).threadOps).sleepMs != nullptr) {
        (*(*ctx).threadOps).sleepMs(ms);
        return;
    }
#if !defined(_WIN32)
    struct timespec req;
    req.tv_sec = (time_t) (ms / 1000ULL);
    req.tv_nsec = (long) ((ms % 1000ULL) * 1000000ULL);
    while (nanosleep(&req, &req) != 0 && errno == EINTR) {
    }
#else
    (void) ms;
#endif
}
