#include "vex_os_shim.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <stdlib.h>
#elif defined(__linux__)
#include <sys/random.h>
#elif defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#endif

u64 vex_os_arena_create(bytes byteBudget, bytes maxPages)
{
    VexArena *a = vex_arena_create(byteBudget, maxPages);
    return (u64) (uintptr_t) a;
}

fn vex_os_arena_destroy(u64 raw)
{
    if (raw != 0u) {
        vex_arena_destroy((VexArena*) (uintptr_t) raw);
    }
}

fn vex_os_arena_reset(u64 raw)
{
    if (raw != 0u) {
        vex_arena_reset((VexArena*) (uintptr_t) raw);
    }
}

u64 vex_os_arena_push(u64 raw)
{
    if (raw == 0u) {
        return (u64) (uintptr_t) vex_ctx_arena();
    }
    VexContext prev = vex_ctx_push((VexArena*) (uintptr_t) raw);
    return (u64) (uintptr_t) prev.arena;
}

fn vex_os_arena_pop(u64 prevRaw)
{
    VexContext prev;
    prev.arena = (VexArena*) (uintptr_t) prevRaw;
    prev.temp = vex_ctx_temp();
    vex_ctx_pop(prev);
}

bytes vex_os_arena_active_bytes(u64 raw)
{
    if (raw == 0u) {
        return 0u;
    }
    return vex_arena_active_bytes((const VexArena*) (uintptr_t) raw);
}

bytes vex_os_arena_total_allocated(u64 raw)
{
    if (raw == 0u) {
        return 0u;
    }
    return vex_arena_total_allocated((const VexArena*) (uintptr_t) raw);
}

u64 vex_os_arena_exhaustions(u64 raw)
{
    if (raw == 0u) {
        return 0u;
    }
    return vex_arena_exhaustions((const VexArena*) (uintptr_t) raw);
}

u64 vex_os_temp_mark(void)
{
    VexArenaMark m = vex_arena_enter(vex_ctx_temp());
    return (u64) m.offset;
}

fn vex_os_temp_leave(u64 markRaw)
{
    VexArenaMark m;
    m.arena = vex_ctx_temp();
    m.chunk = nullptr;
    m.offset = (bytes) markRaw;
    if (m.arena) {
        vex_arena_reset(m.arena);
    }
    (void) m;
}

fn vex_os_temp_reset(void)
{
    vex_arena_reset(vex_ctx_temp());
}

u64 vex_os_atomic_load_u64(u64 rawAddr)
{
    if (rawAddr == 0u) {
        return 0u;
    }
    return atomic_load((atomic u64*) (uintptr_t) rawAddr);
}

fn vex_os_atomic_store_u64(u64 rawAddr, u64 val)
{
    if (rawAddr != 0u) {
        atomic_store((atomic u64*) (uintptr_t) rawAddr, val);
    }
}

bool vex_os_atomic_cas_u32(u64 rawAddr, u32 expected, u32 desired)
{
    if (rawAddr == 0u) {
        return false;
    }
    u32 exp = expected;
    return atomic_compare_exchange_strong((atomic u32*) (uintptr_t) rawAddr, &exp, desired);
}

i32 vex_os_file_open(string path, i32 mode)
{
    if (!path.ptr) {
        return -1;
    }
    int flags = O_RDONLY;
    if (mode == 1) {
        flags = O_WRONLY | O_CREAT | O_TRUNC;
    } else if (mode == 2) {
        flags = O_RDWR | O_CREAT;
    } else if (mode == 3) {
        flags = O_WRONLY | O_CREAT | O_APPEND;
    }
    return (i32) open(vex_str_cstr(vex_ctx_temp(), path), flags, 0644);
}

i32 vex_os_file_last_error(void)
{
    int e = errno;
    if (e == ENOENT) {
        return 0;
    }
    if (e == EACCES || e == EPERM || e == EROFS) {
        return 1;
    }
    if (e == EEXIST) {
        return 2;
    }
    if (e == EISDIR || e == ENOTDIR) {
        return 3;
    }
    if (e == EINVAL || e == ENAMETOOLONG) {
        return 5;
    }
    return 4;
}

i64 vex_os_file_read(i32 fd, VexSlice_utf8 buf, bytes maxBytes)
{
    if (fd < 0 || !buf.ptr || maxBytes == 0u) {
        return -1;
    }
    bytes cap = maxBytes < buf.len ? maxBytes : buf.len;
    ssize_t n = read((int) fd, buf.ptr, cap);
    if (n < 0) {
        return -1;
    }
    return (i64) n;
}

i64 vex_os_file_write_str(i32 fd, string data, bytes len)
{
    if (fd < 0 || !data.ptr) {
        return -1;
    }
    bytes total = len > 0u ? len : data.len;
    ssize_t n = write((int) fd, data.ptr, total);
    return (i64) n;
}

i64 vex_os_file_read_u8(i32 fd, VexSlice_u8 buf, bytes maxBytes)
{
    if (fd < 0 || !buf.ptr || maxBytes == 0u) {
        return -1;
    }
    bytes cap = maxBytes < buf.len ? maxBytes : buf.len;
    ssize_t n = read((int) fd, buf.ptr, cap);
    if (n < 0) {
        return -1;
    }
    return (i64) n;
}

i64 vex_os_file_pread_u8(i32 fd, VexSlice_u8 buf, bytes maxBytes, i64 offset)
{
    if (fd < 0 || !buf.ptr || maxBytes == 0u || offset < 0) {
        return -1;
    }
    bytes cap = maxBytes < buf.len ? maxBytes : buf.len;
    ssize_t n = pread((int) fd, buf.ptr, cap, (off_t) offset);
    if (n < 0) {
        return -1;
    }
    return (i64) n;
}

i64 vex_os_file_write_utf8(i32 fd, VexSlice_utf8 data)
{
    if (fd < 0 || !data.ptr) {
        return -1;
    }
    ssize_t n = write((int) fd, data.ptr, data.len);
    return (i64) n;
}

i64 vex_os_file_write_u8(i32 fd, VexSlice_u8 data)
{
    if (fd < 0 || (!data.ptr && data.len > 0u)) {
        return -1;
    }
    if (data.len == 0u) {
        return 0;
    }
    ssize_t n = write((int) fd, data.ptr, data.len);
    return (i64) n;
}

i64 vex_os_file_pwrite_u8(i32 fd, VexSlice_u8 data, i64 offset)
{
    if (fd < 0 || (!data.ptr && data.len > 0u) || offset < 0) {
        return -1;
    }
    if (data.len == 0u) {
        return 0;
    }
    ssize_t n = pwrite((int) fd, data.ptr, data.len, (off_t) offset);
    return (i64) n;
}

VexSlice_u8 vex_os_file_read_all_u8(string path)
{
    VexSlice_u8 empty = { nullptr, 0u };
    if (!path.ptr) {
        return empty;
    }
    int fd = open(vex_str_cstr(vex_ctx_temp(), path), O_RDONLY);
    if (fd < 0) {
        return empty;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 0) {
        close(fd);
        return empty;
    }
    bytes sz = (bytes) st.st_size;
    if (sz == 0u) {
        close(fd);
        return empty;
    }
    u8 *buf = (u8*) vex_arena_alloc(vex_ctx_arena(), 0x5538ULL, sz, nullptr);
    if (!buf) {
        close(fd);
        return empty;
    }
    bytes total = 0u;
    while (total < sz) {
        ssize_t n = read(fd, buf + total, sz - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            return empty;
        }
        if (n == 0) {
            break;
        }
        total = total + (bytes) n;
    }
    close(fd);
    VexSlice_u8 out = { buf, total };
    return out;
}

bool vex_os_file_is_binary(string path, bytes probeBytes)
{
    if (!path.ptr) {
        return false;
    }
    int fd = open(vex_str_cstr(vex_ctx_temp(), path), O_RDONLY);
    if (fd < 0) {
        return false;
    }
    u8 probe[4096];
    bytes want = probeBytes > 0u && probeBytes < sizeof(probe) ? probeBytes : sizeof(probe);
    ssize_t n = read(fd, probe, want);
    close(fd);
    if (n <= 0) {
        return false;
    }
    for (bytes i = 0u; i < (bytes) n; i++) {
        if (probe[i] == 0u) {
            return true;
        }
    }
    return false;
}

string vex_os_file_read_all_text(string path)
{
    if (!path.ptr) {
        return VEX_STR_EMPTY;
    }
    int fd = open(vex_str_cstr(vex_ctx_temp(), path), O_RDONLY);
    if (fd < 0) {
        return VEX_STR_EMPTY;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        close(fd);
        return VEX_STR_EMPTY;
    }
    bytes sz = (bytes) st.st_size;
    u8 *buf = (u8*) vex_slice_alloc_raw(vex_ctx_arena(), 1u, sz + 1u);
    if (!buf) {
        close(fd);
        return VEX_STR_EMPTY;
    }
    bytes total = 0u;
    while (total < sz) {
        ssize_t n = read(fd, buf + total, sz - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            vex_arena_free_raw(vex_ctx_arena(), buf, __FILE__, (u32) __LINE__);
            return VEX_STR_EMPTY;
        }
        if (n == 0) {
            break;
        }
        total = total + (bytes) n;
    }
    close(fd);
    buf[total] = 0u;
    return vex_str_from_parts((const char*) buf, total);
}

bool vex_os_file_write_all_u8(string path, VexSlice_u8 data)
{
    if (!path.ptr || (!data.ptr && data.len > 0u)) {
        return false;
    }
    int fd = open(vex_str_cstr(vex_ctx_temp(), path), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return false;
    }
    bytes total = 0u;
    while (total < data.len) {
        ssize_t n = write(fd, data.ptr + total, data.len - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            return false;
        }
        total = total + (bytes) n;
    }
    bool synced = (fsync(fd) == 0);
    close(fd);
    return synced;
}

i64 vex_os_file_seek(i32 fd, i64 offset, i32 whence)
{
    if (fd < 0) {
        return -1;
    }
    off_t r = lseek((int) fd, (off_t) offset, (int) whence);
    return (i64) r;
}

bool vex_os_file_sync(i32 fd)
{
    if (fd < 0) {
        return false;
    }
    return fsync((int) fd) == 0;
}

bool vex_os_file_truncate(i32 fd, i64 size)
{
    if (fd < 0 || size < 0) {
        return false;
    }
    return ftruncate((int) fd, (off_t) size) == 0;
}

bool vex_os_file_lock(i32 fd, bool nonBlocking)
{
    if (fd < 0) {
        return false;
    }
    int op = LOCK_EX | (nonBlocking ? LOCK_NB : 0);
    return flock((int) fd, op) == 0;
}

bool vex_os_file_unlock(i32 fd)
{
    if (fd < 0) {
        return false;
    }
    return flock((int) fd, LOCK_UN) == 0;
}

u64 vex_os_file_fd_inode(i32 fd)
{
    if (fd < 0) {
        return 0u;
    }
    struct stat st;
    if (fstat((int) fd, &st) != 0) {
        return 0u;
    }
    return (u64) st.st_ino;
}

i64 vex_os_file_size(string path)
{
    if (!path.ptr) {
        return -1;
    }
    struct stat st;
    if (stat(vex_str_cstr(vex_ctx_temp(), path), &st) != 0) {
        return -1;
    }
    return (i64) st.st_size;
}

bool vex_os_file_exists(string path)
{
    if (!path.ptr) {
        return false;
    }
    return access(vex_str_cstr(vex_ctx_temp(), path), F_OK) == 0;
}

bool vex_os_file_remove(string path)
{
    if (!path.ptr) {
        return false;
    }
    return unlink(vex_str_cstr(vex_ctx_temp(), path)) == 0;
}

bool vex_os_file_rename(string from, string to)
{
    if (!from.ptr || !to.ptr) {
        return false;
    }
    const char *cfrom = vex_str_cstr(vex_ctx_temp(), from);
    const char *cto = vex_str_cstr(vex_ctx_temp(), to);
    return rename(cfrom, cto) == 0;
}

bool vex_os_file_copy(string from, string to)
{
    if (!from.ptr || !to.ptr) {
        return false;
    }
    const char *cfrom = vex_str_cstr(vex_ctx_temp(), from);
    const char *cto = vex_str_cstr(vex_ctx_temp(), to);
    int src = open(cfrom, O_RDONLY);
    if (src < 0) {
        return false;
    }
    int dst = open(cto, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (dst < 0) {
        close(src);
        return false;
    }
    u8 chunk[8192];
    bool ok = true;
    while (ok) {
        ssize_t r = read(src, chunk, sizeof(chunk));
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            ok = false;
            break;
        }
        if (r == 0) {
            break;
        }
        bytes off = 0u;
        bytes rbytes = (bytes) r;
        while (off < rbytes) {
            ssize_t w = write(dst, chunk + off, rbytes - off);
            if (w < 0) {
                if (errno == EINTR) {
                    continue;
                }
                ok = false;
                break;
            }
            off = off + (bytes) w;
        }
    }
    if (ok) {
        ok = (fsync(dst) == 0);
    }
    close(dst);
    close(src);
    return ok;
}

u64 vex_os_file_inode(string path)
{
    if (!path.ptr) {
        return 0u;
    }
    struct stat st;
    if (stat(vex_str_cstr(vex_ctx_temp(), path), &st) != 0) {
        return 0u;
    }
    return (u64) st.st_ino;
}

i64 vex_os_file_mtime_ms(string path)
{
    if (!path.ptr || path.len == 0u) {
        return -1;
    }
    struct stat st;
    if (stat(vex_str_cstr(vex_ctx_temp(), path), &st) != 0) {
        return -1;
    }
#if defined(__APPLE__)
    return (i64) st.st_mtimespec.tv_sec * 1000LL + (i64) (st.st_mtimespec.tv_nsec / 1000000L);
#else
    return (i64) st.st_mtim.tv_sec * 1000LL + (i64) (st.st_mtim.tv_nsec / 1000000L);
#endif
}

fn vex_os_file_close(i32 fd)
{
    if (fd >= 0) {
        close((int) fd);
    }
}

bool vex_os_dir_exists(string path)
{
    if (!path.ptr || path.len == 0u) {
        return false;
    }
    struct stat st;
    if (stat(vex_str_cstr(vex_ctx_temp(), path), &st) != 0) {
        return false;
    }
    return S_ISDIR(st.st_mode);
}

bool vex_os_dir_create(string path)
{
    if (!path.ptr || path.len == 0u) {
        return false;
    }
    const char *cpath = vex_str_cstr(vex_ctx_temp(), path);
    if (mkdir(cpath, 0755) == 0) {
        return true;
    }
    return errno == EEXIST && vex_os_dir_exists(path);
}

bool vex_os_dir_create_all(string path)
{
    if (!path.ptr || path.len == 0u) {
        return false;
    }
    bytes len = path.len;
    if (len >= 4096u) {
        return false;
    }
    char buf[4096];
    memcpy(buf, path.ptr, len);
    buf[len] = '\0';
    for (bytes i = 1u; i < len; i++) {
        if (buf[i] == '/' || buf[i] == '\\') {
            char saved = buf[i];
            buf[i] = '\0';
            if (mkdir(buf, 0755) != 0 && errno != EEXIST) {
                return false;
            }
            buf[i] = saved;
        }
    }
    if (mkdir(buf, 0755) != 0 && errno != EEXIST) {
        return false;
    }
    return vex_os_dir_exists(vex_str_from_parts(buf, len));
}

bool vex_os_dir_remove(string path)
{
    if (!path.ptr || path.len == 0u) {
        return false;
    }
    return rmdir(vex_str_cstr(vex_ctx_temp(), path)) == 0;
}

VexSlice_string vex_os_dir_list(string path)
{
    VexSlice_string empty = { nullptr, 0u };
    if (!path.ptr || path.len == 0u) {
        return empty;
    }
    DIR *d = opendir(vex_str_cstr(vex_ctx_temp(), path));
    if (!d) {
        return empty;
    }
    bytes count = 0u;
    struct dirent *ent = readdir(d);
    while (ent) {
        const char *name = (*ent).d_name;
        if (!(name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0')))) {
            count = count + 1u;
        }
        ent = readdir(d);
    }
    if (count == 0u) {
        closedir(d);
        return empty;
    }
    rewinddir(d);
    VexArena *arena = vex_ctx_arena();
    string *items = (string*) vex_arena_alloc(arena, 0x5354ULL, count * sizeof(string), nullptr);
    if (!items) {
        closedir(d);
        return empty;
    }
    bytes idx = 0u;
    ent = readdir(d);
    while (ent && idx < count) {
        const char *name = (*ent).d_name;
        if (!(name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0')))) {
            bytes nlen = strlen(name);
            char *copy = (char*) vex_arena_alloc(arena, 0x5354ULL, nlen + 1u, nullptr);
            if (copy) {
                memcpy(copy, name, nlen + 1u);
                items[idx] = vex_str_from_parts(copy, nlen);
                idx = idx + 1u;
            }
        }
        ent = readdir(d);
    }
    closedir(d);
    VexSlice_string out = { items, idx };
    return out;
}

i32 vex_os_platform_id(void)
{
#if defined(__APPLE__) && defined(__aarch64__)
    return 1;
#elif defined(__APPLE__) && defined(__x86_64__)
    return 2;
#elif defined(__linux__) && defined(__x86_64__)
    return 3;
#elif defined(__linux__) && defined(__aarch64__)
    return 4;
#elif defined(_WIN32) && defined(_M_X64)
    return 5;
#elif defined(_WIN32) && defined(_M_ARM64)
    return 6;
#else
    return 0;
#endif
}

string vex_os_platform_name(void)
{
#if defined(__APPLE__) && defined(__aarch64__)
    return VEX_STR_LIT("VEX_PLATFORM_APPLE_SILICON");
#elif defined(__APPLE__) && defined(__x86_64__)
    return VEX_STR_LIT("VEX_PLATFORM_APPLE_X86_64");
#elif defined(__linux__) && defined(__x86_64__)
    return VEX_STR_LIT("VEX_PLATFORM_LINUX_X86_64");
#elif defined(__linux__) && defined(__aarch64__)
    return VEX_STR_LIT("VEX_PLATFORM_LINUX_ARM64");
#elif defined(_WIN32) && defined(_M_X64)
    return VEX_STR_LIT("VEX_PLATFORM_WINDOWS_X86_64");
#elif defined(_WIN32) && defined(_M_ARM64)
    return VEX_STR_LIT("VEX_PLATFORM_WINDOWS_ARM64");
#else
    return VEX_STR_LIT("VEX_PLATFORM_UNKNOWN");
#endif
}

bytes vex_os_page_size(void)
{
    return (bytes) VEX_PAGE_SIZE;
}

u32 vex_os_cpu_count(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (u32) n : 1u;
}

bool vex_os_random_bytes(VexSlice_u8 buf)
{
    if (buf.len == 0u) {
        return true;
    }
    if (!buf.ptr) {
        return false;
    }
#if defined(__APPLE__)
    arc4random_buf(buf.ptr, (size_t) buf.len);
    return true;
#elif defined(__linux__)
    bytes filled = 0u;
    while (filled < buf.len) {
        ssize_t n = getrandom(buf.ptr + filled, (size_t) (buf.len - filled), 0u);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        filled = filled + (bytes) n;
    }
    return true;
#elif defined(_WIN32)
    NTSTATUS st = BCryptGenRandom(NULL, (PUCHAR) buf.ptr, (ULONG) buf.len, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    return st >= 0;
#else
    return false;
#endif
}

u64 vex_os_random_u64(void)
{
    u64 val = 0u;
    VexSlice_u8 slice = { (u8*) &val, (bytes) sizeof(val) };
    if (!vex_os_random_bytes(slice)) {
        return 0u;
    }
    return val;
}

string vex_os_dir_cwd(void)
{
    char buf[4096];
    if (!getcwd(buf, sizeof(buf))) {
        return VEX_STR_LIT(".");
    }
    bytes len = (bytes) strlen(buf);
    VexArena *arena = vex_ctx_arena();
    char *copy = (char*) vex_slice_alloc_raw(arena, 1u, len + 1u);
    if (!copy) {
        return VEX_STR_LIT(".");
    }
    memcpy(copy, buf, len + 1u);
    return vex_str_from_parts(copy, len);
}

string vex_os_local_hms(void)
{
    time_t now = time(nullptr);
    struct tm lt;
    if (!localtime_r(&now, &lt)) {
        return VEX_STR_LIT("00:00:00");
    }
    VexArena *arena = vex_ctx_arena();
    char *copy = (char*) vex_slice_alloc_raw(arena, 1u, 16u);
    if (!copy) {
        return VEX_STR_LIT("00:00:00");
    }
    int n = snprintf(copy, 16u, "%02d:%02d:%02d", lt.tm_hour, lt.tm_min, lt.tm_sec);
    return vex_str_from_parts(copy, n > 0 ? (bytes) n : 0u);
}
