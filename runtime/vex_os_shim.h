#ifndef VEX_OS_SHIM_H
#define VEX_OS_SHIM_H

#include "vex_runtime.h"

u64 vex_os_arena_create(bytes byteBudget, bytes maxPages);
fn vex_os_arena_destroy(u64 raw);
fn vex_os_arena_reset(u64 raw);
u64 vex_os_arena_push(u64 raw);
fn vex_os_arena_pop(u64 prevRaw);
bytes vex_os_arena_active_bytes(u64 raw);
bytes vex_os_arena_total_allocated(u64 raw);
u64 vex_os_arena_exhaustions(u64 raw);

u64 vex_os_temp_mark(void);
fn vex_os_temp_leave(u64 markRaw);
fn vex_os_temp_reset(void);

u64 vex_os_atomic_load_u64(u64 rawAddr);
fn vex_os_atomic_store_u64(u64 rawAddr, u64 val);
bool vex_os_atomic_cas_u32(u64 rawAddr, u32 expected, u32 desired);

i32 vex_os_file_open(string path, i32 mode);
i32 vex_os_file_last_error(void);
i64 vex_os_file_read(i32 fd, VexSlice_utf8 buf, bytes maxBytes);
i64 vex_os_file_read_u8(i32 fd, VexSlice_u8 buf, bytes maxBytes);
i64 vex_os_file_pread_u8(i32 fd, VexSlice_u8 buf, bytes maxBytes, i64 offset);
i64 vex_os_file_write_str(i32 fd, string data, bytes len);
i64 vex_os_file_write_utf8(i32 fd, VexSlice_utf8 data);
i64 vex_os_file_write_u8(i32 fd, VexSlice_u8 data);
i64 vex_os_file_pwrite_u8(i32 fd, VexSlice_u8 data, i64 offset);
VexSlice_u8 vex_os_file_read_all_u8(string path);
bool vex_os_file_is_binary(string path, bytes probeBytes);
string vex_os_file_read_all_text(string path);
bool vex_os_file_write_all_u8(string path, VexSlice_u8 data);
i64 vex_os_file_seek(i32 fd, i64 offset, i32 whence);
bool vex_os_file_sync(i32 fd);
bool vex_os_file_truncate(i32 fd, i64 size);
bool vex_os_file_lock(i32 fd, bool nonBlocking);
bool vex_os_file_unlock(i32 fd);
u64 vex_os_file_fd_inode(i32 fd);
i64 vex_os_file_size(string path);
bool vex_os_file_exists(string path);
bool vex_os_file_remove(string path);
bool vex_os_file_rename(string from, string to);
bool vex_os_file_copy(string from, string to);
u64 vex_os_file_inode(string path);
i64 vex_os_file_mtime_ms(string path);
fn vex_os_file_close(i32 fd);

bool vex_os_dir_exists(string path);
bool vex_os_dir_create(string path);
bool vex_os_dir_create_all(string path);
bool vex_os_dir_remove(string path);
VexSlice_string vex_os_dir_list(string path);
string vex_os_dir_cwd(void);
string vex_os_local_hms(void);

i32 vex_os_platform_id(void);
string vex_os_platform_name(void);
bytes vex_os_page_size(void);
u32 vex_os_cpu_count(void);
u64 vex_os_random_u64(void);
bool vex_os_random_bytes(VexSlice_u8 buf);

#endif
