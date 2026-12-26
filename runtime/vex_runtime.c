#include "vex_runtime.h"
#include <time.h>

#if defined(_WIN32)
#include <windows.h>
#include <io.h>
#include <process.h>
#define VEX_STDERR_FD 2
#else
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <unistd.h>
#include <signal.h>
#if defined(__linux__)
#include <linux/futex.h>
#include <sys/syscall.h>
#endif
#if defined(__APPLE__) || defined(__linux__)
#include <execinfo.h>
#endif
#define VEX_STDERR_FD STDERR_FILENO
#endif

#define VEX_DEFAULT_CHUNK_BYTES (16u * 1024u)
#define VEX_LARGE_ALLOC_THRESHOLD 8192u
#define VEX_FREE_BINS 9u

/**
 * Intrusive node stored inside a freed small-block payload for O(1) recycling.
 * @field next       next freed block in the same exact power-of-two bin
 * @field capPayload exact power-of-two slot capacity in bytes
 * @field chunk      owning VexArenaChunk for live-block accounting
 */
typedef struct VexFreeNode {
    struct VexFreeNode *next;
    bytes               capPayload;
    VexArenaChunk      *chunk;
} VexFreeNode;

/**
 * Single OS-page-backed chunk inside a VexArena.
 * @field base       OS-mapped base pointer
 * @field capBytes   total mapped bytes
 * @field offset     current bump offset
 * @field liveBlocks count of currently live allocations in this chunk
 * @field prev       previous chunk in arena chain
 * @field next       next chunk in arena chain
 * @field dedicated  true for standalone >8 KiB chunks unmapped immediately on free
 */
struct VexArenaChunk {
    u8            *base;
    bytes          capBytes;
    bytes          offset;
    bytes          liveBlocks;
    VexArenaChunk *prev;
    VexArenaChunk *next;
    bool           dedicated;
};

/**
 * Growable OS-page-backed arena owning VexMemoryHeader blocks.
 * @field head            first chunk in chronological chain
 * @field tail            last chunk in chronological chain
 * @field activeSmall     current 16 KiB small-object bump chunk (never dedicated)
 * @field freeBins        exact power-of-two free lists (32 B to 8192 B)
 * @field byteBudget      optional byte ceiling (0 = unbounded)
 * @field maxPages        optional OS page ceiling (0 = unbounded)
 * @field totalAllocated  cumulative mapped bytes across chunks
 * @field activeBytes     live allocated payload bytes
 * @field exhaustionCount count of refused allocations
 * @field owned           true when heap-allocated via vex_arena_create
 */
struct VexArena {
    VexArenaChunk  *head;
    VexArenaChunk  *tail;
    VexArenaChunk  *activeSmall;
    VexFreeNode    *freeBins[VEX_FREE_BINS];
    bytes           byteBudget;
    bytes           maxPages;
    atomic bytes    totalAllocated;
    atomic bytes    activeBytes;
    atomic u64      exhaustionCount;
    atomic_flag     lock;
    bool            owned;
};

static atomic u32 s_vex_gen_counter = 1u;
static atomic i32 s_vex_fault_policy = VEX_FAULT_ABORT;
static atomic u64 s_vex_fault_count = 0u;

#define VEX_INIT_CHUNK_SPANS 64u

typedef struct VexChunkSpan {
    u8       *base;
    bytes     capBytes;
    VexArena *owner;
} VexChunkSpan;

static atomic_flag s_chunk_lock = ATOMIC_FLAG_INIT;
static atomic_flag s_free_lock = ATOMIC_FLAG_INIT;
static VexChunkSpan *s_chunk_spans = nullptr;
static bytes s_chunk_span_cap = 0u;
static bytes s_chunk_span_count = 0u;

static void *vex_os_map_pages(bytes byteCount);
static fn vex_os_unmap_pages(void *ptr, bytes byteCount);

static fn vex_arena_lock_acquire(VexArena *arena)
{
    while (atomic_flag_test_and_set_explicit(&(*arena).lock, memory_order_acquire)) {
    }
}

static fn vex_arena_lock_release(VexArena *arena)
{
    atomic_flag_clear_explicit(&(*arena).lock, memory_order_release);
}

static fn vex_arena_sub_active_bytes(VexArena *owner, bytes len)
{
    if (!owner || len == 0u) {
        return;
    }
    bytes cur = atomic_load_explicit(&(*owner).activeBytes, memory_order_relaxed);
    while (cur >= len) {
        if (atomic_compare_exchange_weak_explicit(&(*owner).activeBytes, &cur, cur - len,
                                                  memory_order_relaxed, memory_order_relaxed)) {
            break;
        }
    }
}

static fn vex_chunk_lock_acquire(void)
{
    while (atomic_flag_test_and_set_explicit(&s_chunk_lock, memory_order_acquire)) {
    }
}

static fn vex_chunk_lock_release(void)
{
    atomic_flag_clear_explicit(&s_chunk_lock, memory_order_release);
}

static fn vex_chunk_register(u8 *base, bytes capBytes, VexArena *owner)
{
    VexChunkSpan *oldSpans = nullptr;
    bytes oldCap = 0u;
    vex_chunk_lock_acquire();
    if (s_chunk_span_count == s_chunk_span_cap) {
        bytes newCap = s_chunk_span_cap == 0u ? VEX_INIT_CHUNK_SPANS : s_chunk_span_cap * 2u;
        if (newCap < s_chunk_span_cap || newCap > SIZE_MAX / sizeof(VexChunkSpan)) {
            vex_chunk_lock_release();
            vex_trap_emit(VEX_TRAP_SPAN_TABLE_OOM_CHUNK_SPAN_TABLE_CAPACITY_OVERFLOW, __FILE__, (u32)(__LINE__), base, owner);
        }
        VexChunkSpan *newSpans = (VexChunkSpan*) vex_os_map_pages(newCap * sizeof(VexChunkSpan));
        if (!newSpans) {
            vex_chunk_lock_release();
            vex_trap_emit(VEX_TRAP_SPAN_TABLE_OOM_FAILED_GROW_CHUNK_SPAN_TABLE, __FILE__, (u32)(__LINE__), base, owner);
        }
        if (s_chunk_spans && s_chunk_span_count > 0u) {
            memcpy(newSpans, s_chunk_spans, s_chunk_span_count * sizeof(VexChunkSpan));
        }
        oldSpans = s_chunk_spans;
        oldCap = s_chunk_span_cap;
        s_chunk_spans = newSpans;
        s_chunk_span_cap = newCap;
    }
    s_chunk_spans[s_chunk_span_count].base = base;
    s_chunk_spans[s_chunk_span_count].capBytes = capBytes;
    s_chunk_spans[s_chunk_span_count].owner = owner;
    s_chunk_span_count = s_chunk_span_count + 1u;
    vex_chunk_lock_release();
    if (oldSpans) {
        vex_os_unmap_pages(oldSpans, oldCap * sizeof(VexChunkSpan));
    }
}

static fn vex_chunk_unregister(const u8 *base)
{
    vex_chunk_lock_acquire();
    for (bytes i = 0u; i < s_chunk_span_count; i++) {
        if (s_chunk_spans[i].base == base) {
            s_chunk_spans[i] = s_chunk_spans[s_chunk_span_count - 1u];
            s_chunk_span_count = s_chunk_span_count - 1u;
            break;
        }
    }
    vex_chunk_lock_release();
}

static _Thread_local VexArena s_default_arena = {0};

static VexArena *vex_find_owner_arena(const void *ptr)
{
    if (!ptr || ptr == VEX_FREED_SENTINEL) {
        return nullptr;
    }
    if ((((uintptr_t) ptr) & VEX_MEMORY_ALIGN_MASK) != 0u) {
        return nullptr;
    }
    uintptr_t addr = (uintptr_t) ptr;
    VexArenaChunk *dc = s_default_arena.tail;
    if (dc) {
        uintptr_t lo = (uintptr_t) (*dc).base + VEX_MEMORY_HEADER_SIZE;
        uintptr_t hi = (uintptr_t) (*dc).base + (*dc).capBytes;
        if (addr >= lo && addr < hi) {
            return &s_default_arena;
        }
    }
    VexArena *found = nullptr;
    vex_chunk_lock_acquire();
    for (bytes i = 0u; i < s_chunk_span_count; i++) {
        uintptr_t lo = (uintptr_t) s_chunk_spans[i].base + VEX_MEMORY_HEADER_SIZE;
        uintptr_t hi = (uintptr_t) s_chunk_spans[i].base + s_chunk_spans[i].capBytes;
        if (addr >= lo && addr < hi) {
            found = s_chunk_spans[i].owner;
            break;
        }
    }
    vex_chunk_lock_release();
    return found;
}

static _Thread_local VexArena s_default_temp = {0};
static _Thread_local VexContext s_vex_ctx = {nullptr, nullptr, 0u};

static fn vex_write_raw(const char *s)
{
    if (!s) {
        return;
    }
    bytes len = strlen(s);
#if defined(_WIN32)
    (discard) _write(VEX_STDERR_FD, s, (unsigned int) len);
#else
    bytes written = 0u;
    while (written < len) {
        ssize_t n = write(VEX_STDERR_FD, s + written, len - written);
        if (n <= 0) {
            break;
        }
        written = written + (bytes) n;
    }
#endif
}

static fn vex_write_hex(u64 val)
{
    static const char hex[] = "0123456789abcdef";
    char buf[19];
    buf[0] = '0';
    buf[1] = 'x';
    for (i32 i = 0; i < 16; i++) {
        u32 shift = (u32) ((15 - i) * 4);
        buf[2 + i] = hex[(val >> shift) & 0xFu];
    }
    buf[18] = '\0';
    vex_write_raw(buf);
}

static fn vex_write_u64_dec(u64 val)
{
    char buf[24];
    i32 idx = 23;
    buf[idx] = '\0';
    if (val == 0u) {
        idx = idx - 1;
        buf[idx] = '0';
    } else {
        while (val > 0u && idx > 0) {
            idx = idx - 1;
            buf[idx] = (char) ('0' + (val % 10u));
            val = val / 10u;
        }
    }
    vex_write_raw(&buf[idx]);
}

static u64 vex_hash_header(u64 typeId, u64 length, u64 pointer)
{
    u64 h = typeId ^ (length * 0x9E3779B97F4A7C15ULL) ^ (pointer * 0xBF58476D1CE4E5B9ULL);
    h = (h ^ (h >> 30u)) * 0xBF58476D1CE4E5B9ULL;
    h = (h ^ (h >> 27u)) * 0x94D049BB133111EBULL;
    h = h ^ (h >> 31u);
    return h;
}

static void *vex_os_map_pages(bytes byteCount)
{
    bytes aligned = vex_align_up(byteCount, VEX_PAGE_SIZE);
#if defined(_WIN32)
    return VirtualAlloc(nullptr, aligned, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
#else
    void *p = mmap(nullptr, aligned, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) {
        return nullptr;
    }
    return p;
#endif
}

static fn vex_os_unmap_pages(void *ptr, bytes byteCount)
{
    if (!ptr || byteCount == 0u) {
        return;
    }
    bytes aligned = vex_align_up(byteCount, VEX_PAGE_SIZE);
#if defined(_WIN32)
    (discard) VirtualFree(ptr, 0u, MEM_RELEASE);
#else
    (discard) munmap(ptr, aligned);
#endif
}

static atomic bytes s_vex_os_page_size = 0u;

static bytes vex_os_page_size_cached(void)
{
    bytes ps = atomic_load_explicit(&s_vex_os_page_size, memory_order_relaxed);
    if (ps != 0u) {
        return ps;
    }
    ps = (bytes) VEX_PAGE_SIZE;
#if !defined(_WIN32)
    long raw = sysconf(_SC_PAGESIZE);
    if (raw > 0) {
        ps = (bytes) raw;
    }
#endif
    atomic_store_explicit(&s_vex_os_page_size, ps, memory_order_relaxed);
    return ps;
}

static fn vex_os_advise_free(void *ptr, bytes byteCount)
{
    if (!ptr || byteCount == 0u) {
        return;
    }
#if defined(__APPLE__) || defined(__linux__)
    bytes pageSz = vex_os_page_size_cached();
    if (pageSz == 0u || (pageSz & (pageSz - 1u)) != 0u) {
        pageSz = (bytes) VEX_PAGE_SIZE;
    }
    uintptr_t lo = (uintptr_t) ptr;
    uintptr_t hi = lo + byteCount;
    if (hi <= lo) {
        return;
    }
    uintptr_t start = (lo + pageSz - 1u) & ~(pageSz - 1u);
    uintptr_t end = hi & ~(pageSz - 1u);
    if (end > start) {
#if defined(__APPLE__)
#if defined(MADV_FREE_REUSABLE)
        (discard) madvise((void*) start, (size_t) (end - start), MADV_FREE_REUSABLE);
#else
        (discard) madvise((void*) start, (size_t) (end - start), MADV_FREE);
#endif
#else
        (discard) madvise((void*) start, (size_t) (end - start), MADV_DONTNEED);
#endif
    }
#else
    (void) ptr;
    (void) byteCount;
#endif
}

/**
 * Maps a new page-aligned OS chunk for either small 16 KiB slabs or dedicated large blocks.
 * @param minTotalBytes minimum total chunk bytes including VexArenaChunk header
 * @param dedicated     true when this chunk owns a single >8 KiB allocation
 * @return newly mapped chunk, or nullptr on OS mapping failure
 */
static VexArenaChunk *vex_chunk_new(bytes minTotalBytes, bool dedicated)
{
    bytes target = minTotalBytes > VEX_DEFAULT_CHUNK_BYTES ? minTotalBytes : VEX_DEFAULT_CHUNK_BYTES;
    bytes total = 0u;
    if (!vex_align_up_checked(target, VEX_PAGE_SIZE, &total)) {
        return nullptr;
    }
    u8 *mem = (u8*) vex_os_map_pages(total);
    if (!mem) {
        return nullptr;
    }
    VexArenaChunk *chunk = (VexArenaChunk*) mem;
    (*chunk).base = mem;
    (*chunk).capBytes = total;
    (*chunk).offset = vex_align_up(sizeof(VexArenaChunk), VEX_MEMORY_PAYLOAD_ALIGN);
    (*chunk).liveBlocks = 0u;
    (*chunk).prev = nullptr;
    (*chunk).next = nullptr;
    (*chunk).dedicated = dedicated;
    return chunk;
}

static bool vex_arena_can_grow(const VexArena *arena, bytes needTotal)
{
    bytes totalAlloc = atomic_load_explicit(&(*arena).totalAllocated, memory_order_relaxed);
    if ((*arena).byteBudget > 0u) {
        if (totalAlloc > (*arena).byteBudget ||
            needTotal > (*arena).byteBudget - totalAlloc) {
            return false;
        }
    }
    if ((*arena).maxPages > 0u) {
        if ((*arena).maxPages > (SIZE_MAX >> VEX_PAGE_SHIFT)) {
            return false;
        }
        bytes maxBytes = (*arena).maxPages << VEX_PAGE_SHIFT;
        if (totalAlloc > maxBytes ||
            needTotal > maxBytes - totalAlloc) {
            return false;
        }
    }
    return true;
}

static VexArena *vex_ensure_default_arena(void)
{
    if (!s_vex_ctx.arena) {
        s_vex_ctx.arena = &s_default_arena;
    }
    if (!s_vex_ctx.temp) {
        s_vex_ctx.temp = &s_default_temp;
    }
    return s_vex_ctx.arena;
}

#if !defined(_WIN32)
#define VEX_ALTSTACK_BYTES (64u * 1024u)
static u8 s_vex_altstack[VEX_ALTSTACK_BYTES];

static fn vex_sig_handler(i32 sig)
{
    vex_write_raw("\n[VEX FATAL SIGNAL] signal=");
    vex_write_u64_dec((u64) sig);
    vex_write_raw("\ntip: run under --debug or --sanitize for bounds/handle diagnostics\n");
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, nullptr);
    raise(sig);
}
#endif

fn vex_runtime_init(void)
{
    (discard) vex_ensure_default_arena();
#if !defined(_WIN32)
    stack_t ss;
    ss.ss_sp = s_vex_altstack;
    ss.ss_size = sizeof(s_vex_altstack);
    ss.ss_flags = 0;
    (discard) sigaltstack(&ss, nullptr);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = vex_sig_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESETHAND | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
    sigaction(SIGILL, &sa, nullptr);
#endif
}

fn vex_runtime_shutdown(void)
{
    vex_arena_destroy(&s_default_temp);
    vex_arena_destroy(&s_default_arena);
    s_vex_ctx.arena = nullptr;
    s_vex_ctx.temp = nullptr;
}

VexContext vex_ctx_current(void)
{
    (discard) vex_ensure_default_arena();
    return s_vex_ctx;
}

VexArena *vex_ctx_arena(void)
{
    return vex_ensure_default_arena();
}

VexArena *vex_ctx_temp(void)
{
    (discard) vex_ensure_default_arena();
    return s_vex_ctx.temp;
}

VexContext vex_ctx_push(VexArena *arena)
{
    VexContext prev = vex_ctx_current();
    if (arena) {
        s_vex_ctx.arena = arena;
    }
    return prev;
}

fn vex_ctx_pop(VexContext prev)
{
    s_vex_ctx = prev;
}

VexArena *vex_arena_create(bytes byteBudget, bytes maxPages)
{
    bytes metaBytes = vex_align_up(sizeof(VexArena), VEX_PAGE_SIZE);
    VexArena *arena = (VexArena*) vex_os_map_pages(metaBytes);
    if (!arena) {
        return nullptr;
    }
    (*arena).head = nullptr;
    (*arena).tail = nullptr;
    (*arena).activeSmall = nullptr;
    for (bytes b = 0u; b < VEX_FREE_BINS; b++) {
        (*arena).freeBins[b] = nullptr;
    }
    (*arena).byteBudget = byteBudget;
    (*arena).maxPages = maxPages;
    atomic_store_explicit(&(*arena).totalAllocated, 0u, memory_order_relaxed);
    atomic_store_explicit(&(*arena).activeBytes, 0u, memory_order_relaxed);
    atomic_store_explicit(&(*arena).exhaustionCount, 0u, memory_order_relaxed);
    atomic_flag_clear_explicit(&(*arena).lock, memory_order_relaxed);
    (*arena).owned = true;
    return arena;
}

/**
 * Rounds a small payload request (<= VEX_LARGE_ALLOC_THRESHOLD) up to its
 * exact power-of-two slot class (32..8192 B) and returns its free-list bin.
 * @param requested requested payload size in bytes
 * @param outBin    optional output pointer receiving bin index 0..VEX_FREE_BINS-1
 * @return exact power-of-two slot size in bytes
 */
static bytes vex_small_slot_class(bytes requested, bytes *outBin)
{
    bytes slot = VEX_MEMORY_PAYLOAD_ALIGN;
    bytes bin = 0u;
    while (slot < requested && bin + 1u < VEX_FREE_BINS) {
        slot = slot << 1u;
        bin = bin + 1u;
    }
    if (outBin) {
        *outBin = bin;
    }
    return slot;
}

/**
 * Walks backward from a chunk to find the nearest non-dedicated small chunk.
 * @param start starting chunk pointer (may be nullptr)
 * @return nearest non-dedicated chunk, or nullptr if none exists
 */
static VexArenaChunk *vex_arena_find_prev_small_locked(VexArenaChunk *start)
{
    VexArenaChunk *it = start;
    while (it) {
        if (!(*it).dedicated) {
            return it;
        }
        it = (*it).prev;
    }
    return nullptr;
}

/**
 * Clears all segregated free-list heads inside an already-locked arena.
 * @param arena locked arena pointer
 */
static fn vex_arena_clear_free_bins_locked(VexArena *arena)
{
    for (bytes b = 0u; b < VEX_FREE_BINS; b++) {
        (*arena).freeBins[b] = nullptr;
    }
}

/**
 * Locates the owning chunk for an interior pointer inside a locked arena.
 * @param arena locked arena pointer
 * @param ptr   interior byte pointer
 * @return owning VexArenaChunk, or nullptr if not found
 */
static VexArenaChunk *vex_arena_find_chunk_locked(VexArena *arena, const u8 *ptr)
{
    VexArenaChunk *small = (*arena).activeSmall;
    if (small && ptr >= (*small).base && ptr < (*small).base + (*small).capBytes) {
        return small;
    }
    VexArenaChunk *tail = (*arena).tail;
    if (tail && ptr >= (*tail).base && ptr < (*tail).base + (*tail).capBytes) {
        return tail;
    }
    VexArenaChunk *c = (*arena).head;
    while (c) {
        if (ptr >= (*c).base && ptr < (*c).base + (*c).capBytes) {
            return c;
        }
        c = (*c).next;
    }
    return nullptr;
}

/**
 * Removes all segregated free-list entries belonging to a single chunk.
 * @param arena locked arena pointer
 * @param chunk chunk being unmapped or reset
 */
static fn vex_arena_purge_chunk_free_bins_locked(VexArena *arena, const VexArenaChunk *chunk)
{
    const u8 *lo = (*chunk).base;
    const u8 *hi = lo + (*chunk).capBytes;
    for (bytes b = 0u; b < VEX_FREE_BINS; b++) {
        VexFreeNode **prev = &(*arena).freeBins[b];
        VexFreeNode *cur = *prev;
        while (cur) {
            const u8 *p = (const u8*) cur;
            if ((*cur).chunk == chunk || (p >= lo && p < hi)) {
                *prev = (*cur).next;
                cur = *prev;
            } else {
                prev = &(*cur).next;
                cur = (*cur).next;
            }
        }
    }
}

/**
 * Pops a reusable freed block from the exact power-of-two free-list bin in O(1).
 * @param arena    locked arena pointer
 * @param bin      exact power-of-two bin index in 0..VEX_FREE_BINS-1
 * @param outChunk optional output pointer receiving the owning chunk
 * @return reusable payload pointer, or nullptr when the bin is empty
 */
static u8 *vex_arena_pop_free_locked(VexArena *arena, bytes bin, VexArenaChunk **outChunk)
{
    if (bin >= VEX_FREE_BINS) {
        return nullptr;
    }
    VexFreeNode *node = (*arena).freeBins[bin];
    if (!node) {
        return nullptr;
    }
    (*arena).freeBins[bin] = (*node).next;
    if (outChunk) {
        *outChunk = (*node).chunk;
    }
    return (u8*) node;
}

/**
 * Reclaims a freed block via immediate chunk unmap (dedicated >8 KiB chunks or
 * drained non-head small chunks), LIFO tail rewind, or O(1) exact-bin push.
 * @param owner owning arena
 * @param hdr   32-byte block header immediately preceding the payload
 * @param len   original requested payload byte length
 */
static fn vex_arena_reclaim_block(VexArena *owner, VexMemoryHeader *hdr, bytes len)
{
    bool isLarge = len > VEX_LARGE_ALLOC_THRESHOLD;
    bytes slotSize = 0u;
    bytes bin = 0u;
    if (isLarge) {
        if (!vex_align_up_checked(len, VEX_MEMORY_PAYLOAD_ALIGN, &slotSize) ||
            slotSize > SIZE_MAX - VEX_MEMORY_HEADER_SIZE) {
            return;
        }
    } else {
        slotSize = vex_small_slot_class(len > 0u ? len : 1u, &bin);
    }
    bytes totalNeed = VEX_MEMORY_HEADER_SIZE + slotSize;
    vex_arena_lock_acquire(owner);
    VexArenaChunk *chunk = vex_arena_find_chunk_locked(owner, (u8*) hdr);
    if (chunk && (*chunk).liveBlocks > 0u) {
        (*chunk).liveBlocks = (*chunk).liveBlocks - 1u;
    }
    if (chunk && (*chunk).liveBlocks == 0u) {
        if ((*chunk).dedicated || chunk != (*owner).head) {
            if (!(*chunk).dedicated) {
                vex_arena_purge_chunk_free_bins_locked(owner, chunk);
            }
            VexArenaChunk *prev = (*chunk).prev;
            VexArenaChunk *next = (*chunk).next;
            if (prev) {
                (*prev).next = next;
            } else {
                (*owner).head = next;
            }
            if (next) {
                (*next).prev = prev;
            } else {
                (*owner).tail = prev;
            }
            if ((*owner).activeSmall == chunk) {
                (*owner).activeSmall = vex_arena_find_prev_small_locked(prev);
            }
            u8 *unmapBase = (*chunk).base;
            bytes unmapCap = (*chunk).capBytes;
            bytes curTotal = atomic_load_explicit(&(*owner).totalAllocated, memory_order_relaxed);
            bytes nextTotal = curTotal >= unmapCap ? curTotal - unmapCap : 0u;
            atomic_store_explicit(&(*owner).totalAllocated, nextTotal, memory_order_relaxed);
            vex_arena_lock_release(owner);
            vex_chunk_unregister(unmapBase);
            vex_os_unmap_pages(unmapBase, unmapCap);
            return;
        }
        vex_arena_purge_chunk_free_bins_locked(owner, chunk);
        bytes resetOff = vex_align_up(sizeof(VexArenaChunk), VEX_MEMORY_PAYLOAD_ALIGN);
        (*chunk).offset = resetOff;
        u8 *advPtr = (*chunk).base + resetOff;
        bytes advLen = (*chunk).capBytes > resetOff ? (*chunk).capBytes - resetOff : 0u;
        vex_arena_lock_release(owner);
        vex_os_advise_free(advPtr, advLen);
        return;
    }
    VexArenaChunk *smallTail = (*owner).activeSmall;
    if (!isLarge && smallTail && (u8*) hdr >= (*smallTail).base &&
        (u8*) hdr + totalNeed == (*smallTail).base + (*smallTail).offset) {
        (*smallTail).offset = (bytes) ((u8*) hdr - (*smallTail).base);
        vex_arena_lock_release(owner);
        vex_os_advise_free((u8*) hdr, totalNeed);
        return;
    }
    u8 *advPtr = nullptr;
    bytes advLen = 0u;
    if (!isLarge && slotSize >= sizeof(VexFreeNode)) {
        u8 *payload = (u8*) hdr + VEX_MEMORY_HEADER_SIZE;
        VexFreeNode *node = (VexFreeNode*) payload;
        (*node).capPayload = slotSize;
        (*node).chunk = chunk;
        (*node).next = (*owner).freeBins[bin];
        (*owner).freeBins[bin] = node;
        advPtr = payload + sizeof(VexFreeNode);
        advLen = slotSize - sizeof(VexFreeNode);
    }
    vex_arena_lock_release(owner);
    if (advPtr && advLen > 0u) {
        vex_os_advise_free(advPtr, advLen);
    }
}

fn vex_arena_destroy(VexArena *arena)
{
    if (!arena) {
        return;
    }
    vex_arena_lock_acquire(arena);
    VexArenaChunk *c = (*arena).head;
    (*arena).head = nullptr;
    (*arena).tail = nullptr;
    (*arena).activeSmall = nullptr;
    vex_arena_clear_free_bins_locked(arena);
    atomic_store_explicit(&(*arena).totalAllocated, 0u, memory_order_relaxed);
    atomic_store_explicit(&(*arena).activeBytes, 0u, memory_order_relaxed);
    bool owned = (*arena).owned;
    vex_arena_lock_release(arena);
    while (c) {
        VexArenaChunk *next = (*c).next;
        vex_chunk_unregister((*c).base);
        vex_os_unmap_pages((*c).base, (*c).capBytes);
        c = next;
    }
    if (owned) {
        vex_os_unmap_pages(arena, sizeof(VexArena));
    }
}

fn vex_arena_reset(VexArena *arena)
{
    if (!arena) {
        return;
    }
    vex_arena_lock_acquire(arena);
    VexArenaChunk *first = (*arena).head;
    if (!first) {
        vex_arena_clear_free_bins_locked(arena);
        vex_arena_lock_release(arena);
        return;
    }
    if ((*first).dedicated) {
        (*arena).head = nullptr;
        (*arena).tail = nullptr;
        (*arena).activeSmall = nullptr;
        vex_arena_clear_free_bins_locked(arena);
        atomic_store_explicit(&(*arena).totalAllocated, 0u, memory_order_relaxed);
        atomic_store_explicit(&(*arena).activeBytes, 0u, memory_order_relaxed);
        vex_arena_lock_release(arena);
        while (first) {
            VexArenaChunk *next = (*first).next;
            vex_chunk_unregister((*first).base);
            vex_os_unmap_pages((*first).base, (*first).capBytes);
            first = next;
        }
        return;
    }
    VexArenaChunk *extra = (*first).next;
    bytes reclaimed = 0u;
    VexArenaChunk *it = extra;
    while (it) {
        reclaimed = reclaimed + (*it).capBytes;
        it = (*it).next;
    }
    bytes curTotal = atomic_load_explicit(&(*arena).totalAllocated, memory_order_relaxed);
    bytes nextTotal = curTotal >= reclaimed ? curTotal - reclaimed : 0u;
    atomic_store_explicit(&(*arena).totalAllocated, nextTotal, memory_order_relaxed);
    bytes resetOff = vex_align_up(sizeof(VexArenaChunk), VEX_MEMORY_PAYLOAD_ALIGN);
    (*first).prev = nullptr;
    (*first).next = nullptr;
    (*first).offset = resetOff;
    (*first).liveBlocks = 0u;
    (*arena).tail = first;
    (*arena).activeSmall = first;
    vex_arena_clear_free_bins_locked(arena);
    atomic_store_explicit(&(*arena).activeBytes, 0u, memory_order_relaxed);
    u8 *advPtr = (*first).base + resetOff;
    bytes advLen = (*first).capBytes > resetOff ? (*first).capBytes - resetOff : 0u;
    vex_arena_lock_release(arena);
    vex_os_advise_free(advPtr, advLen);
    while (extra) {
        VexArenaChunk *next = (*extra).next;
        vex_chunk_unregister((*extra).base);
        vex_os_unmap_pages((*extra).base, (*extra).capBytes);
        extra = next;
    }
}

bytes vex_arena_active_bytes(const VexArena *arena)
{
    if (!arena) {
        return 0u;
    }
    return atomic_load_explicit(&(*arena).activeBytes, memory_order_acquire);
}

bytes vex_arena_total_allocated(const VexArena *arena)
{
    if (!arena) {
        return 0u;
    }
    return atomic_load_explicit(&(*arena).totalAllocated, memory_order_acquire);
}

u64 vex_arena_exhaustions(const VexArena *arena)
{
    if (!arena) {
        return 0u;
    }
    return atomic_load(&(*arena).exhaustionCount);
}

void *vex_arena_try_alloc(VexArena *arena, u64 typeTag, bytes sz, u64 *outHandleId)
{
    if (!arena) {
        arena = vex_ensure_default_arena();
    }
    bool isLarge = sz > VEX_LARGE_ALLOC_THRESHOLD;
    bytes slotSize = 0u;
    bytes bin = 0u;
    if (isLarge) {
        if (!vex_align_up_checked(sz, VEX_MEMORY_PAYLOAD_ALIGN, &slotSize) ||
            slotSize > SIZE_MAX - VEX_MEMORY_HEADER_SIZE) {
            atomic_fetch_add(&(*arena).exhaustionCount, 1u);
            return nullptr;
        }
    } else {
        slotSize = vex_small_slot_class(sz > 0u ? sz : 1u, &bin);
    }
    bytes totalNeed = VEX_MEMORY_HEADER_SIZE + slotSize;
    bytes chunkHeaderBytes = vex_align_up(sizeof(VexArenaChunk), VEX_MEMORY_PAYLOAD_ALIGN);

    vex_arena_lock_acquire(arena);
    if (!isLarge) {
        VexArenaChunk *reusedChunk = nullptr;
        u8 *reused = vex_arena_pop_free_locked(arena, bin, &reusedChunk);
        if (reused) {
            u8 *hdrPtr = reused - VEX_MEMORY_HEADER_SIZE;
            memset(reused, 0, sz);
            u32 gen = atomic_fetch_add_explicit(&s_vex_gen_counter, 1u, memory_order_relaxed);
            if (gen == 0u) {
                gen = atomic_fetch_add_explicit(&s_vex_gen_counter, 1u, memory_order_relaxed);
            }
            u64 fullId = VEX_MEMORY_SUGAR_VALUE | (((u64) gen) << 16u) | (typeTag & 0xFFFFULL);
            VexMemoryHeader *hdr = (VexMemoryHeader*) hdrPtr;
            (*hdr).typeId = fullId;
            (*hdr).length = (u64) sz;
            (*hdr).pointer = (u64) (uintptr_t) reused;
            (*hdr).hash = vex_hash_header(fullId, (u64) sz, (*hdr).pointer);
            if (reusedChunk) {
                (*reusedChunk).liveBlocks = (*reusedChunk).liveBlocks + 1u;
            }
            atomic_fetch_add_explicit(&(*arena).activeBytes, sz, memory_order_relaxed);
            vex_arena_lock_release(arena);
            if (outHandleId) {
                *outHandleId = fullId;
            }
            return reused;
        }
    }

    VexArenaChunk *c = nullptr;
    if (isLarge) {
        bytes predicted = 0u;
        if (totalNeed > SIZE_MAX - chunkHeaderBytes ||
            !vex_align_up_checked(chunkHeaderBytes + totalNeed, VEX_PAGE_SIZE, &predicted)) {
            vex_arena_lock_release(arena);
            atomic_fetch_add(&(*arena).exhaustionCount, 1u);
            return nullptr;
        }
        if (!vex_arena_can_grow(arena, predicted)) {
            vex_arena_lock_release(arena);
            atomic_fetch_add(&(*arena).exhaustionCount, 1u);
            return nullptr;
        }
        VexArenaChunk *large = vex_chunk_new(chunkHeaderBytes + totalNeed, true);
        if (!large) {
            vex_arena_lock_release(arena);
            atomic_fetch_add(&(*arena).exhaustionCount, 1u);
            return nullptr;
        }
        vex_chunk_register((*large).base, (*large).capBytes, arena);
        atomic_fetch_add_explicit(&(*arena).totalAllocated, (*large).capBytes, memory_order_relaxed);
        if (!(*arena).head) {
            (*arena).head = large;
        } else {
            (*large).prev = (*arena).tail;
            (*(*arena).tail).next = large;
        }
        (*arena).tail = large;
        c = large;
    } else {
        c = (*arena).activeSmall;
        bytes curOff = 0u;
        bool fitsCur = c &&
                       vex_align_up_checked((*c).offset, VEX_MEMORY_PAYLOAD_ALIGN, &curOff) &&
                       curOff <= (*c).capBytes &&
                       totalNeed <= (*c).capBytes - curOff;
        if (!fitsCur) {
            bytes minTotal = chunkHeaderBytes + totalNeed;
            bytes targetChunk = minTotal > VEX_DEFAULT_CHUNK_BYTES ? minTotal : VEX_DEFAULT_CHUNK_BYTES;
            bytes predicted = 0u;
            if (!vex_align_up_checked(targetChunk, VEX_PAGE_SIZE, &predicted)) {
                vex_arena_lock_release(arena);
                atomic_fetch_add(&(*arena).exhaustionCount, 1u);
                return nullptr;
            }
            if (!vex_arena_can_grow(arena, predicted)) {
                vex_arena_lock_release(arena);
                atomic_fetch_add(&(*arena).exhaustionCount, 1u);
                return nullptr;
            }
            VexArenaChunk *next = vex_chunk_new(targetChunk, false);
            if (!next) {
                vex_arena_lock_release(arena);
                atomic_fetch_add(&(*arena).exhaustionCount, 1u);
                return nullptr;
            }
            vex_chunk_register((*next).base, (*next).capBytes, arena);
            atomic_fetch_add_explicit(&(*arena).totalAllocated, (*next).capBytes, memory_order_relaxed);
            if (!(*arena).head) {
                (*arena).head = next;
            } else {
                (*next).prev = (*arena).tail;
                (*(*arena).tail).next = next;
            }
            (*arena).tail = next;
            (*arena).activeSmall = next;
            c = next;
        }
    }

    bytes hdrOff = 0u;
    if (!vex_align_up_checked((*c).offset, VEX_MEMORY_PAYLOAD_ALIGN, &hdrOff) ||
        hdrOff > (*c).capBytes || totalNeed > (*c).capBytes - hdrOff) {
        vex_arena_lock_release(arena);
        atomic_fetch_add(&(*arena).exhaustionCount, 1u);
        return nullptr;
    }
    u8 *hdrPtr = (*c).base + hdrOff;
    u8 *payload = hdrPtr + VEX_MEMORY_HEADER_SIZE;
    memset(payload, 0, sz);

    u32 gen = atomic_fetch_add_explicit(&s_vex_gen_counter, 1u, memory_order_relaxed);
    if (gen == 0u) {
        gen = atomic_fetch_add_explicit(&s_vex_gen_counter, 1u, memory_order_relaxed);
    }
    u64 fullId = VEX_MEMORY_SUGAR_VALUE | (((u64) gen) << 16u) | (typeTag & 0xFFFFULL);
    VexMemoryHeader *hdr = (VexMemoryHeader*) hdrPtr;
    (*hdr).typeId = fullId;
    (*hdr).length = (u64) sz;
    (*hdr).pointer = (u64) (uintptr_t) payload;
    (*hdr).hash = vex_hash_header(fullId, (u64) sz, (*hdr).pointer);

    (*c).offset = hdrOff + totalNeed;
    (*c).liveBlocks = (*c).liveBlocks + 1u;
    atomic_fetch_add_explicit(&(*arena).activeBytes, sz, memory_order_relaxed);
    vex_arena_lock_release(arena);
    if (outHandleId) {
        *outHandleId = fullId;
    }
    return payload;
}

void *vex_arena_alloc(VexArena *arena, u64 typeTag, bytes sz, u64 *outHandleId)
{
    void *ptr = vex_arena_try_alloc(arena, typeTag, sz, outHandleId);
    if (!ptr) {
        vex_trap_emit(VEX_TRAP_ARENA_EXHAUSTED_ARENA_EXHAUSTED_BYTE_PAGE_BUDGET, __FILE__, (u32)(__LINE__), nullptr, arena);
    }
    return ptr;
}

static bool vex_handle_memory_fault(const char *kind, const char *file, u32 line, const char *msg,
                                    const void *ptr, const VexArena *arena, const char *tip)
{
    atomic_fetch_add(&s_vex_fault_count, 1u);
    if (atomic_load(&s_vex_fault_policy) == VEX_FAULT_RETURN_FALSE) {
        return false;
    }
    vex_crash_dump(kind, file, line, msg, ptr, arena, tip);
}

static bool vex_validate_header(const void *ptr, VexMemoryHeader **outHdr, VexArena **outOwner)
{
    VexArena *owner = vex_find_owner_arena(ptr);
    if (!owner) {
        return false;
    }
    VexMemoryHeader *hdr = (VexMemoryHeader*) ((u8*) (uintptr_t) ptr - VEX_MEMORY_HEADER_SIZE);
    if (((*hdr).typeId & VEX_MEMORY_SUGAR_MASK) != VEX_MEMORY_SUGAR_VALUE) {
        return false;
    }
    if ((*hdr).pointer != (u64) (uintptr_t) ptr) {
        return false;
    }
    if ((*hdr).hash != vex_hash_header((*hdr).typeId, (*hdr).length, (*hdr).pointer)) {
        return false;
    }
    if (outHdr) {
        *outHdr = hdr;
    }
    if (outOwner) {
        *outOwner = owner;
    }
    return true;
}

bool vex_arena_free_raw(VexArena *arena, void *ptr, const char *file, u32 line)
{
    if (!ptr) {
        return true;
    }
    if (ptr == VEX_FREED_SENTINEL) {
        return vex_handle_memory_fault("DOUBLE_FREE", file, line,
                                       "attempted to free FREED sentinel",
                                       ptr, arena,
                                       "clear or reconstruct object after deconstruct(obj)");
    }
    if ((((uintptr_t) ptr) & VEX_MEMORY_ALIGN_MASK) != 0u) {
        return vex_handle_memory_fault("MISALIGNED_FREE", file, line,
                                       "pointer violates 32-byte alignment floor",
                                       ptr, arena,
                                       "only free arena-allocated pointers, never stack or interior pointers");
    }
    while (atomic_flag_test_and_set_explicit(&s_free_lock, memory_order_acquire)) {
    }
    VexMemoryHeader *hdr = nullptr;
    VexArena *owner = nullptr;
    if (!vex_validate_header(ptr, &hdr, &owner)) {
        atomic_flag_clear_explicit(&s_free_lock, memory_order_release);
        return vex_handle_memory_fault("INVALID_FREE", file, line,
                                       "double-free, foreign pointer, or tampered 32-byte header",
                                       ptr, arena,
                                       "fix the duplicate owner or clear the pointer on release");
    }
    if (arena && owner != arena) {
        atomic_flag_clear_explicit(&s_free_lock, memory_order_release);
        return vex_handle_memory_fault("WRONG_ARENA_FREE", file, line,
                                       "attempted to free block into a non-owning arena",
                                       ptr, arena,
                                       "free blocks using their owning arena");
    }
    bytes len = (bytes) (*hdr).length;
    (*hdr).typeId = 0u;
    (*hdr).hash = 0u;
    (*hdr).length = 0u;
    (*hdr).pointer = (u64) (uintptr_t) VEX_FREED_SENTINEL;
    vex_arena_sub_active_bytes(owner, len);
    vex_arena_reclaim_block(owner, hdr, len);
    atomic_flag_clear_explicit(&s_free_lock, memory_order_release);
    return true;
}

bool vex_arena_free_handle(u64 *handleId, void **handlePtr, const char *file, u32 line)
{
    if (!handlePtr || !*handlePtr) {
        return true;
    }
    void *ptr = *handlePtr;
    if (handleId && vex_soa_is_handle(*handleId)) {
        return vex_handle_memory_fault("SOA_BORROW_FREE", file, line,
                                       "cannot deconstruct borrowed SoA element handle directly",
                                       ptr, nullptr,
                                       "deconstruct the owning array<T> instead of an indexed element handle");
    }
    if (ptr == VEX_FREED_SENTINEL || (handleId && *handleId == 0u)) {
        return vex_handle_memory_fault("DOUBLE_FREE", file, line,
                                       "double deconstruct on already-freed handle",
                                       ptr, nullptr,
                                       "do not call deconstruct(obj) twice without reconstructing");
    }
    while (atomic_flag_test_and_set_explicit(&s_free_lock, memory_order_acquire)) {
    }
    VexMemoryHeader *hdr = nullptr;
    VexArena *owner = nullptr;
    if (!vex_validate_header(ptr, &hdr, &owner)) {
        atomic_flag_clear_explicit(&s_free_lock, memory_order_release);
        return vex_handle_memory_fault("INVALID_FREE", file, line,
                                       "handle points to invalid, foreign, or already-freed block",
                                       ptr, nullptr,
                                       "ensure aliases are not deconstructed twice");
    }
    if (handleId && (*hdr).typeId != *handleId) {
        atomic_flag_clear_explicit(&s_free_lock, memory_order_release);
        return vex_handle_memory_fault("STALE_HANDLE_FREE", file, line,
                                       "handle generation mismatch on deconstruct",
                                       ptr, nullptr,
                                       "do not deconstruct stale alias handles");
    }
    bytes len = (bytes) (*hdr).length;
    (*hdr).typeId = 0u;
    (*hdr).hash = 0u;
    (*hdr).length = 0u;
    (*hdr).pointer = (u64) (uintptr_t) VEX_FREED_SENTINEL;
    vex_arena_sub_active_bytes(owner, len);
    vex_arena_reclaim_block(owner, hdr, len);
    atomic_flag_clear_explicit(&s_free_lock, memory_order_release);
    if (handleId) {
        *handleId = 0u;
    }
    *handlePtr = VEX_FREED_SENTINEL;
    return true;
}

bool vex_mem_is_freed(const void *ptr)
{
    if (!ptr) {
        return false;
    }
    if (ptr == VEX_FREED_SENTINEL) {
        return true;
    }
    VexMemoryHeader *hdr = nullptr;
    return !vex_validate_header(ptr, &hdr, nullptr);
}

u64 vex_mem_type(const void *ptr)
{
    VexMemoryHeader *hdr = nullptr;
    if (!vex_validate_header(ptr, &hdr, nullptr)) {
        return 0u;
    }
    return (*hdr).typeId;
}

bytes vex_mem_length(const void *ptr)
{
    VexMemoryHeader *hdr = nullptr;
    if (!vex_validate_header(ptr, &hdr, nullptr)) {
        return 0u;
    }
    return (bytes) (*hdr).length;
}

fn vex_mem_set_fault_policy(VexFaultPolicy policy)
{
    atomic_store(&s_vex_fault_policy, (i32) policy);
}

u64 vex_mem_fault_count(void)
{
    return atomic_load(&s_vex_fault_count);
}

VexArenaMark vex_arena_enter(VexArena *arena)
{
    VexArenaMark m;
    m.arena = arena ? arena : vex_ctx_temp();
    vex_arena_lock_acquire(m.arena);
    m.chunk = (*m.arena).tail;
    m.offset = m.chunk ? (*m.chunk).offset : 0u;
    vex_arena_lock_release(m.arena);
    return m;
}

fn vex_arena_leave(VexArenaMark mark)
{
    if (!mark.arena) {
        return;
    }
    if (!mark.chunk) {
        vex_arena_reset(mark.arena);
        return;
    }
    vex_arena_lock_acquire(mark.arena);
    VexArenaChunk *extra = (*mark.chunk).next;
    bytes reclaimed = 0u;
    VexArenaChunk *it = extra;
    while (it) {
        reclaimed = reclaimed + (*it).capBytes;
        it = (*it).next;
    }
    bytes curTotal = atomic_load_explicit(&(*mark.arena).totalAllocated, memory_order_relaxed);
    bytes nextTotal = curTotal >= reclaimed ? curTotal - reclaimed : 0u;
    atomic_store_explicit(&(*mark.arena).totalAllocated, nextTotal, memory_order_relaxed);
    (*mark.chunk).next = nullptr;
    (*mark.chunk).offset = mark.offset;
    bytes baseOff = vex_align_up(sizeof(VexArenaChunk), VEX_MEMORY_PAYLOAD_ALIGN);
    if (mark.offset <= baseOff) {
        (*mark.chunk).liveBlocks = 0u;
    }
    (*mark.arena).tail = mark.chunk;
    (*mark.arena).activeSmall = vex_arena_find_prev_small_locked(mark.chunk);
    for (bytes b = 0u; b < VEX_FREE_BINS; b++) {
        VexFreeNode **prev = &(*mark.arena).freeBins[b];
        VexFreeNode *cur = *prev;
        while (cur) {
            u8 *p = (u8*) cur;
            bool keep = false;
            VexArenaChunk *kc = (*mark.arena).head;
            while (kc) {
                bytes limit = (kc == mark.chunk) ? mark.offset : (*kc).offset;
                if (p >= (*kc).base && p < (*kc).base + limit) {
                    keep = true;
                    break;
                }
                kc = (*kc).next;
            }
            if (!keep) {
                *prev = (*cur).next;
                cur = *prev;
            } else {
                prev = &(*cur).next;
                cur = (*cur).next;
            }
        }
    }
    u8 *advPtr = (*mark.chunk).base + mark.offset;
    bytes advLen = (*mark.chunk).capBytes > mark.offset ? (*mark.chunk).capBytes - mark.offset : 0u;
    vex_arena_lock_release(mark.arena);
    vex_os_advise_free(advPtr, advLen);
    while (extra) {
        VexArenaChunk *next = (*extra).next;
        vex_chunk_unregister((*extra).base);
        vex_os_unmap_pages((*extra).base, (*extra).capBytes);
        extra = next;
    }
}

static _Thread_local VexTrapFrame *s_vex_trap_frame = nullptr;

fn vex_trap_frame_push(VexTrapFrame *f)
{
    if (!f) {
        return;
    }
    (*f).prev = s_vex_trap_frame;
    (*f).file = nullptr;
    (*f).line = 0u;
    (*f).msgBuf[0] = '\0';
    s_vex_trap_frame = f;
}

fn vex_trap_frame_pop(VexTrapFrame *f)
{
    if (f && s_vex_trap_frame == f) {
        s_vex_trap_frame = (*f).prev;
    }
}

bool vex_trap_frame_active(void)
{
    return s_vex_trap_frame != nullptr;
}

fn vex_throw_prefix(const char *file, u32 line)
{
    fprintf(stderr, "\x1b[1;31m[VEX THROW %s:%u]\x1b[0m ", file ? file : "?", line);
}

_Noreturn fn vex_crash_dump(const char *kind, const char *file, u32 line, const char *msg,
                            const void *ptr, const VexArena *arena, const char *tip)
{
    if (s_vex_trap_frame != nullptr) {
        VexTrapFrame *f = s_vex_trap_frame;
        (*f).file = file ? file : "?";
        (*f).line = line;
        const char *src = msg ? msg : (kind ? kind : "trap");
        bytes len = strlen(src);
        if (len > 255u) {
            len = 255u;
        }
        memcpy((*f).msgBuf, src, len);
        (*f).msgBuf[len] = '\0';
        s_vex_trap_frame = (*f).prev;
        longjmp((*f).env, 1);
    }
    vex_write_raw("\nFATAL MEMORY FAULT [");
    vex_write_raw(kind ? kind : "CRASH");
    vex_write_raw("] at ");
    vex_write_raw(file ? file : "?");
    vex_write_raw(":");
    vex_write_u64_dec((u64) line);
    vex_write_raw("\n  reason: ");
    vex_write_raw(msg ? msg : "fault");
    if (ptr) {
        vex_write_raw("\n  ptr:    ");
        vex_write_hex((u64) (uintptr_t) ptr);
    }
    if (arena) {
        vex_write_raw("\n  arena:  ");
        vex_write_hex((u64) (uintptr_t) arena);
    }
    vex_write_raw("\n  tip:    ");
    vex_write_raw(tip ? tip : "do not silence faults; fix ownership or bounds");
    vex_write_raw("\n");
#if defined(__APPLE__) || defined(__linux__)
    void *frames[32];
    int n = backtrace(frames, 32);
    if (n > 0) {
        backtrace_symbols_fd(frames, n, VEX_STDERR_FD);
    }
#endif
    abort();
}

_Noreturn fn vex_crash_msg(const char *file, u32 line, string msg)
{
    const char *cmsg = (msg.ptr && msg.len > 0u) ? vex_str_cstr(vex_ctx_temp(), msg) : nullptr;
    vex_trap_emit_msg(VEX_TRAP_SYSTEM_CRASH_EXPLICIT_SYSTEM_CRASH_INVARIANT_FAILURE, file, (u32)(line), cmsg, nullptr, nullptr);
}

_Noreturn fn vex_crash_now(const char *file, u32 line)
{
    vex_trap_emit(VEX_TRAP_SYSTEM_CRASH_EXPLICIT_SYSTEM_CRASH, file, (u32)(line), nullptr, nullptr);
}

string vex_str_slice(VexArena *arena, string s, i64 start, i64 end, const char *file, u32 line)
{
    (void) arena;
    bytes total = s.ptr ? s.len : 0u;
    if (start < 0 || end < start || (bytes) end > total) {
        vex_trap_emit(VEX_TRAP_SLICE_BOUNDS_STRING_SUB_SLICE_RANGE_OUT, file, (u32)(line), s.ptr, nullptr);
    }
    if ((start < (i64) total && (((u8) s.ptr[start]) & 0xC0u) == 0x80u) ||
        (end < (i64) total && (((u8) s.ptr[end]) & 0xC0u) == 0x80u)) {
        vex_trap_emit(VEX_TRAP_UTF8_BOUND_CODEPOINT_SPLIT, file, (u32)(line), s.ptr, nullptr);
    }
    bytes len = (bytes) (end - start);
    if (len == 0u) {
        return VEX_STR_EMPTY;
    }
    return vex_str_from_parts(s.ptr + start, len);
}

VexSlice_string vex_args_from_argv(VexArena *arena, i32 argc, char **argv)
{
    VexSlice_string out;
    out.ptr = nullptr;
    out.len = 0u;
    if (argc <= 0 || !argv) {
        return out;
    }
    string *arr = (string*) vex_arena_alloc(arena, 0x0003u, (bytes) argc * sizeof(string), nullptr);
    for (i32 i = 0; i < argc; i++) {
        arr[i] = argv[i] ? vex_str_from_cstr(argv[i]) : VEX_STR_EMPTY;
    }
    out.ptr = arr;
    out.len = (bytes) argc;
    return out;
}

static bytes vex_soa_align32(bytes n)
{
    return (n + 31u) & ~(bytes) 31u;
}

void *vex_soa_alloc(VexArena *arena, bytes count, const char *schema)
{
    if (!schema || count == 0u) {
        return nullptr;
    }
    VexSoaColDesc cols[256];
    u64 colCount = 0u;
    const char *p = schema;
    while (*p != '\0' && colCount < 256u) {
        u32 owner = 0u;
        u32 off = 0u;
        u32 stride = 0u;
        u32 child = 0u;
        while (*p >= '0' && *p <= '9') {
            owner = owner * 10u + (u32) (*p - '0');
            p = p + 1;
        }
        if (*p == ':') {
            p = p + 1;
        }
        while (*p >= '0' && *p <= '9') {
            off = off * 10u + (u32) (*p - '0');
            p = p + 1;
        }
        if (*p == ':') {
            p = p + 1;
        }
        while (*p >= '0' && *p <= '9') {
            stride = stride * 10u + (u32) (*p - '0');
            p = p + 1;
        }
        if (*p == ':') {
            p = p + 1;
        }
        while (*p >= '0' && *p <= '9') {
            child = child * 10u + (u32) (*p - '0');
            p = p + 1;
        }
        if (*p == ';') {
            p = p + 1;
        }
        cols[colCount].ownerColBase = owner;
        cols[colCount].fieldOffset = off;
        cols[colCount].stride = stride;
        cols[colCount].childColBase = child;
        cols[colCount].byteOffset = 0u;
        colCount = colCount + 1u;
    }
    if (colCount == 0u) {
        return nullptr;
    }
    bytes curOff = vex_soa_align32(sizeof(VexSoaHeader) + (bytes) colCount * sizeof(VexSoaColDesc));
    for (u64 i = 0u; i < colCount; i++) {
        if (cols[i].stride > 0u) {
            cols[i].byteOffset = (u64) curOff;
            curOff = vex_soa_align32(curOff + count * (bytes) cols[i].stride);
        }
    }
    void *slab = vex_slice_alloc_raw(arena, 1u, curOff);
    if (!slab) {
        return nullptr;
    }
    VexSoaHeader *hdr = (VexSoaHeader *) slab;
    (*hdr).magic = VEX_SOA_MAGIC;
    (*hdr).count = (u64) count;
    (*hdr).colCount = colCount;
    (*hdr).totalBytes = (u64) curOff;
    VexSoaColDesc *dstCols = (VexSoaColDesc *) ((u8 *) slab + sizeof(VexSoaHeader));
    memcpy(dstCols, cols, (bytes) colCount * sizeof(VexSoaColDesc));
    return slab;
}

const VexSoaColDesc *vex_soa_find_col(const void *slab, u32 ownerColBase, u32 fieldOffset)
{
    if (!vex_soa_is_slab(slab)) {
        return nullptr;
    }
    const VexSoaHeader *hdr = (const VexSoaHeader *) slab;
    const VexSoaColDesc *cols = (const VexSoaColDesc *) ((const u8 *) slab + sizeof(VexSoaHeader));
    for (u64 i = 0u; i < (*hdr).colCount; i++) {
        if (cols[i].ownerColBase == ownerColBase && cols[i].fieldOffset == fieldOffset) {
            return &cols[i];
        }
    }
    return nullptr;
}

void *vex_soa_col_ptr(void *slab, const VexSoaColDesc *col, u64 elemIndex)
{
    if (!slab || !col || (*col).stride == 0u) {
        return nullptr;
    }
    return (u8 *) slab + (*col).byteOffset + elemIndex * (u64) (*col).stride;
}

void vex_soa_copy_from_handle(void *dstSlab, u32 dstColBase, u64 dstIdx, u64 srcId, const void *srcPtr)
{
    if (!vex_soa_is_slab(dstSlab) || !srcPtr) {
        return;
    }
    const VexSoaHeader *hdr = (const VexSoaHeader *) dstSlab;
    const VexSoaColDesc *cols = (const VexSoaColDesc *) ((const u8 *) dstSlab + sizeof(VexSoaHeader));
    bool srcIsSoa = vex_soa_is_handle(srcId);
    u32 srcColBase = srcIsSoa ? vex_soa_handle_col_base(srcId) : 0u;
    u64 srcIdx = srcIsSoa ? vex_soa_handle_index(srcId) : 0u;
    for (u64 i = 0u; i < (*hdr).colCount; i++) {
        if (cols[i].ownerColBase != dstColBase) {
            continue;
        }
        if (cols[i].stride == 0u) {
            if (srcIsSoa) {
                const VexSoaColDesc *sc = vex_soa_find_col(srcPtr, srcColBase, cols[i].fieldOffset);
                if (sc && (*sc).stride == 0u) {
                    u64 subSrcId = vex_soa_make_handle_id((*sc).childColBase, srcIdx);
                    vex_soa_copy_from_handle(dstSlab, cols[i].childColBase, dstIdx, subSrcId, srcPtr);
                }
            } else {
                const u8 *sp = (const u8 *) srcPtr + cols[i].fieldOffset;
                u64 subId = 0u;
                void *subPtr = nullptr;
                memcpy(&subId, sp, 8u);
                memcpy(&subPtr, sp + 8u, 8u);
                if (subPtr) {
                    vex_soa_copy_from_handle(dstSlab, cols[i].childColBase, dstIdx, subId, subPtr);
                }
            }
        } else {
            void *dp = vex_soa_col_ptr(dstSlab, &cols[i], dstIdx);
            if (!dp) {
                continue;
            }
            if (srcIsSoa) {
                const VexSoaColDesc *sc = vex_soa_find_col(srcPtr, srcColBase, cols[i].fieldOffset);
                if (sc && (*sc).stride == cols[i].stride) {
                    const void *sp = (const u8 *) srcPtr + (*sc).byteOffset + srcIdx * (u64) (*sc).stride;
                    memcpy(dp, sp, (bytes) cols[i].stride);
                }
            } else {
                memcpy(dp, (const u8 *) srcPtr + cols[i].fieldOffset, (bytes) cols[i].stride);
            }
        }
    }
}

void *vex_slice_alloc_raw(VexArena *arena, bytes elemSize, bytes count)
{
    if (count == 0u || elemSize == 0u) {
        return nullptr;
    }
    if (count > SIZE_MAX / elemSize) {
        vex_trap_emit(VEX_TRAP_ALLOC_OVERFLOW_SLICE_ALLOCATION_BYTE_COUNT_OVERFLOW, "vex_runtime.c", (u32)((u32) __LINE__), nullptr, nullptr);
    }
    bytes total = elemSize * count;
    return vex_arena_alloc(arena, 0x0004u, total, nullptr);
}

void *vex_block_copy_raw(VexArena *arena, const void *srcPtr, bytes elemSize, bytes count)
{
    if (!srcPtr || count == 0u || elemSize == 0u) {
        return nullptr;
    }
    if (count > SIZE_MAX / elemSize) {
        vex_trap_emit(VEX_TRAP_ALLOC_OVERFLOW_BLOCK_COPY_BYTE_COUNT_OVERFLOW, "vex_runtime.c", (u32)((u32) __LINE__), nullptr, nullptr);
    }
    bytes total = elemSize * count;
    void *dst = vex_arena_alloc(arena, 0x0004u, total, nullptr);
    memcpy(dst, srcPtr, total);
    return dst;
}

void vex_checked_handle_live(u64 id, const void *ptr, const char *file, u32 line)
{
    if (!ptr || ptr == VEX_FREED_SENTINEL || id == 0u) {
        vex_trap_emit(VEX_TRAP_HANDLE_FAULT_DEREFERENCE_NULL_FREED_CLASS_HANDLE, file, (u32)(line), ptr, nullptr);
    }
    VexMemoryHeader *hdr = nullptr;
    if (!vex_validate_header(ptr, &hdr, nullptr) || (*hdr).typeId != id) {
        vex_trap_emit(VEX_TRAP_STALE_HANDLE_HANDLE_GENERATION_MISMATCH_CORRUPTED_BLOCK, file, (u32)(line), ptr, nullptr);
    }
}

void vex_checked_handle_field(u64 id, const void *ptr, u64 offset, u64 size, const char *file, u32 line)
{
    if (!ptr || ptr == VEX_FREED_SENTINEL || id == 0u) {
        vex_trap_emit(VEX_TRAP_HANDLE_FAULT_DEREFERENCE_NULL_FREED_CLASS_HANDLE, file, (u32)(line), ptr, nullptr);
    }
    VexMemoryHeader *hdr = nullptr;
    if (!vex_validate_header(ptr, &hdr, nullptr) || (*hdr).typeId != id) {
        vex_trap_emit(VEX_TRAP_STALE_HANDLE_HANDLE_GENERATION_MISMATCH_CORRUPTED_BLOCK, file, (u32)(line), ptr, nullptr);
    }
    if (offset > (*hdr).length || size > (*hdr).length - offset) {
        vex_trap_emit(VEX_TRAP_BOUNDS_FAULT_INDEX_OUT_BOUNDS, file, (u32)(line), ptr, nullptr);
    }
}

bool vex_handle_truthy(u64 id, const void *ptr, const char *file, u32 line)
{
    if (!ptr && id == 0u) {
        return false;
    }
    if (!ptr || ptr == VEX_FREED_SENTINEL || id == 0u) {
        vex_trap_emit(VEX_TRAP_USE_AFTER_FREE_TRUTHY_CHECK_FREED_CORRUPTED_CLASS, file, (u32)(line), ptr, nullptr);
    }
    VexMemoryHeader *hdr = nullptr;
    if (!vex_validate_header(ptr, &hdr, nullptr) || (*hdr).typeId != id) {
        vex_trap_emit(VEX_TRAP_USE_AFTER_FREE_TRUTHY_CHECK_STALE_ALIAS_AFTER, file, (u32)(line), ptr, nullptr);
    }
    return true;
}

u64 vex_unbox_handle(VexAny val, const VexClass *expected, const char *file, u32 line)
{
    if (!val.ptr) {
        return 0u;
    }
    if (!val.cls || !expected || !(*val.cls).name.ptr || !(*expected).name.ptr ||
        (val.cls != expected && !vex_str_eq((*val.cls).name, (*expected).name))) {
        vex_trap_emit(VEX_TRAP_TYPE_FAULT_CANNOT_UNBOX_ANY_INCOMPATIBLE_CLASS, file, (u32)(line), val.ptr, nullptr);
    }
    vex_checked_handle_live(val.id, val.ptr, file, line);
    return val.id;
}

VexSlice_utf8 vex_os_file_separator(void)
{
#if defined(_WIN32)
    static utf8 sep[2] = { '\\', '\0' };
#else
    static utf8 sep[2] = { '/', '\0' };
#endif
    return (VexSlice_utf8){ sep, 1u };
}

VexSlice_utf8 vex_os_path_separator(void)
{
#if defined(_WIN32)
    static utf8 sep[2] = { ';', '\0' };
#else
    static utf8 sep[2] = { ':', '\0' };
#endif
    return (VexSlice_utf8){ sep, 1u };
}

string vex_os_line_separator(void)
{
#if defined(_WIN32)
    return VEX_STR_LIT("\r\n");
#else
    return VEX_STR_LIT("\n");
#endif
}

fn vex_console_flush(void)
{
    fflush(stdout);
    fflush(stderr);
}

fn vex_console_print_strings(VexSlice_string args)
{
    for (bytes i = 0u; i < args.len; i++) {
        if (i > 0u) {
            putchar(' ');
        }
        if (args.ptr[i].ptr) {
            if (args.ptr[i].len > 0u) {
                fwrite(args.ptr[i].ptr, 1u, args.ptr[i].len, stdout);
            }
        } else {
            fputs("null", stdout);
        }
    }
    putchar('\n');
}

string vex_console_read_line(VexArena *arena)
{
    char buf[4096];
    if (!fgets(buf, (int) sizeof(buf), stdin)) {
        return VEX_STR_EMPTY;
    }
    bytes len = strlen(buf);
    while (len > 0u && (buf[len - 1u] == '\n' || buf[len - 1u] == '\r')) {
        len = len - 1u;
    }
    utf8 *out = (utf8*) vex_arena_alloc(arena, 0x0002u, len + 1u, nullptr);
    if (len > 0u) {
        memcpy(out, buf, len);
    }
    out[len] = '\0';
    return vex_str_from_parts((const char*) out, len);
}

i32 vex_console_read_char(void)
{
    int c = fgetc(stdin);
    return c == EOF ? -1 : (i32) c;
}

bool vex_console_is_tty(void)
{
#if defined(_WIN32)
    return _isatty(_fileno(stdout)) != 0;
#else
    return isatty(STDOUT_FILENO) != 0;
#endif
}

fn vex_console_clear(void)
{
    fputs("\x1b[2J\x1b[H", stdout);
    fflush(stdout);
}

fn vex_console_warn_prefix(const char *file, u32 line)
{
    fprintf(stderr, "\x1b[1;33m[VEX WARN %s:%u]\x1b[0m ", file ? file : "?", line);
}

VexColor vex_color_from_rgba8(u32 hex)
{
    VexColor c;
    c.r = (f32)((hex >> 24u) & 0xFFu) / 255.0f;
    c.g = (f32)((hex >> 16u) & 0xFFu) / 255.0f;
    c.b = (f32)((hex >> 8u) & 0xFFu) / 255.0f;
    c.a = (f32)(hex & 0xFFu) / 255.0f;
    return c;
}

static u8 vex_color_clamp_u8(f32 ch)
{
    if (ch <= 0.0f) {
        return (u8) 0u;
    }
    if (ch >= 1.0f) {
        return (u8) 255u;
    }
    return (u8)(ch * 255.0f + 0.5f);
}

u32 vex_rgba8_from_color(VexColor c)
{
    u32 r = (u32) vex_color_clamp_u8(c.r);
    u32 g = (u32) vex_color_clamp_u8(c.g);
    u32 b = (u32) vex_color_clamp_u8(c.b);
    u32 a = (u32) vex_color_clamp_u8(c.a);
    return (r << 24u) | (g << 16u) | (b << 8u) | a;
}

static bool vex_console_use_color(void)
{
    if (getenv("NO_COLOR") != nullptr) {
        return false;
    }
    if (getenv("VEX_FORCE_COLOR") != nullptr) {
        return true;
    }
#if defined(_WIN32)
    return _isatty(1) != 0;
#else
    return isatty(1) != 0;
#endif
}

fn vex_console_color_begin_rgba8(u32 rgba)
{
    if (!vex_console_use_color()) {
        return;
    }
    u32 r = (rgba >> 24u) & 0xFFu;
    u32 g = (rgba >> 16u) & 0xFFu;
    u32 b = (rgba >> 8u) & 0xFFu;
    fprintf(stdout, "\x1b[38;2;%u;%u;%um", (unsigned int) r, (unsigned int) g, (unsigned int) b);
}

fn vex_console_color_begin_color(VexColor c)
{
    vex_console_color_begin_rgba8(vex_rgba8_from_color(c));
}

fn vex_console_color_end(void)
{
    if (!vex_console_use_color()) {
        return;
    }
    fputs("\x1b[0m", stdout);
}

fn vex_print_color_stream(FILE *out, VexColor c)
{
    fprintf(out, "color(%g, %g, %g, %g)", (f64) c.r, (f64) c.g, (f64) c.b, (f64) c.a);
}

string vex_string_parse_color(VexArena *arena, VexColor c)
{
    char tmp[160];
    int n = snprintf(tmp, sizeof(tmp), "color(%g, %g, %g, %g)",
                     (f64) c.r, (f64) c.g, (f64) c.b, (f64) c.a);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

string vex_sys_os_name(void)
{
#if defined(__APPLE__)
    return VEX_STR_LIT("macos");
#elif defined(_WIN32)
    return VEX_STR_LIT("windows");
#elif defined(__linux__)
    return VEX_STR_LIT("linux");
#elif defined(__FreeBSD__)
    return VEX_STR_LIT("freebsd");
#else
    return VEX_STR_LIT("unknown");
#endif
}

string vex_sys_arch(void)
{
#if defined(__aarch64__) || defined(_M_ARM64)
    return VEX_STR_LIT("arm64");
#elif defined(__x86_64__) || defined(_M_X64)
    return VEX_STR_LIT("x86_64");
#elif defined(__riscv)
    return VEX_STR_LIT("riscv64");
#else
    return VEX_STR_LIT("unknown");
#endif
}

u32 vex_sys_cpu_count(void)
{
#if defined(_WIN32)
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors > 0u ? (u32) si.dwNumberOfProcessors : 1u;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (u32) n : 1u;
#endif
}

bytes vex_sys_page_size(void)
{
#if defined(_WIN32)
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwPageSize > 0u ? (bytes) si.dwPageSize : (bytes) VEX_PAGE_SIZE;
#else
    long ps = sysconf(_SC_PAGESIZE);
    return ps > 0 ? (bytes) ps : (bytes) VEX_PAGE_SIZE;
#endif
}

i64 vex_sys_pid(void)
{
#if defined(_WIN32)
    return (i64) _getpid();
#else
    return (i64) getpid();
#endif
}

string vex_sys_env(string name)
{
    if (!name.ptr || name.len == 0u) {
        return VEX_STR_EMPTY;
    }
    const char *v = getenv(vex_str_cstr(vex_ctx_temp(), name));
    return v ? vex_str_from_cstr(v) : VEX_STR_EMPTY;
}

i64 vex_sys_time_millis(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (i64) ts.tv_sec * 1000LL + (i64) (ts.tv_nsec / 1000000L);
}

i64 vex_sys_time_nanos(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (i64) ts.tv_sec * 1000000000LL + (i64) ts.tv_nsec;
}

#define VEX_SYNC_SPIN_LIMIT 40u

static inline void vex_cpu_pause(void)
{
#if defined(__aarch64__) || defined(__arm64__) || defined(_M_ARM64)
    __asm__ __volatile__("yield" ::: "memory");
#elif defined(__x86_64__) || defined(__i386__) || defined(_M_X64) || defined(_M_IX86)
    __asm__ __volatile__("pause" ::: "memory");
#else
    atomic_signal_fence(memory_order_seq_cst);
#endif
}

#if defined(__APPLE__)

void vex_sync_lock(VexSyncLock *lock)
{
    if (!lock) {
        return;
    }
    if (os_unfair_lock_trylock(&(*lock).raw)) {
        return;
    }
    for (u32 i = 0u; i < VEX_SYNC_SPIN_LIMIT; i = i + 1u) {
        vex_cpu_pause();
        if (os_unfair_lock_trylock(&(*lock).raw)) {
            return;
        }
    }
    os_unfair_lock_lock(&(*lock).raw);
}

void vex_sync_unlock(VexSyncLock *lock)
{
    if (!lock) {
        return;
    }
    os_unfair_lock_unlock(&(*lock).raw);
}

#elif defined(_WIN32)

void vex_sync_lock(VexSyncLock *lock)
{
    if (!lock) {
        return;
    }
    SRWLOCK *srw = (SRWLOCK*) &(*lock).ptr;
    if (TryAcquireSRWLockExclusive(srw)) {
        return;
    }
    for (u32 i = 0u; i < VEX_SYNC_SPIN_LIMIT; i = i + 1u) {
        vex_cpu_pause();
        if (TryAcquireSRWLockExclusive(srw)) {
            return;
        }
    }
    AcquireSRWLockExclusive(srw);
}

void vex_sync_unlock(VexSyncLock *lock)
{
    if (!lock) {
        return;
    }
    ReleaseSRWLockExclusive((SRWLOCK*) &(*lock).ptr);
}

#elif defined(__linux__)

void vex_sync_lock(VexSyncLock *lock)
{
    if (!lock) {
        return;
    }
    u32 expected = 0u;
    if (atomic_compare_exchange_weak_explicit(&(*lock).state, &expected, 1u,
                                              memory_order_acquire, memory_order_relaxed)) {
        return;
    }
    for (u32 i = 0u; i < VEX_SYNC_SPIN_LIMIT; i = i + 1u) {
        vex_cpu_pause();
        u32 cur = atomic_load_explicit(&(*lock).state, memory_order_relaxed);
        if (cur == 2u) {
            break;
        }
        if (cur == 0u) {
            expected = 0u;
            if (atomic_compare_exchange_weak_explicit(&(*lock).state, &expected, 1u,
                                                      memory_order_acquire, memory_order_relaxed)) {
                return;
            }
        }
    }
    while (atomic_exchange_explicit(&(*lock).state, 2u, memory_order_acquire) != 0u) {
        (void) syscall(SYS_futex, &(*lock).state, FUTEX_WAIT_PRIVATE, 2u, nullptr, nullptr, 0u);
    }
}

void vex_sync_unlock(VexSyncLock *lock)
{
    if (!lock) {
        return;
    }
    if (atomic_exchange_explicit(&(*lock).state, 0u, memory_order_release) == 2u) {
        (void) syscall(SYS_futex, &(*lock).state, FUTEX_WAKE_PRIVATE, 1u, nullptr, nullptr, 0u);
    }
}

#else

void vex_sync_lock(VexSyncLock *lock)
{
    if (!lock) {
        return;
    }
    u32 expected = 0u;
    if (atomic_compare_exchange_weak_explicit(&(*lock).state, &expected, 1u,
                                              memory_order_acquire, memory_order_relaxed)) {
        return;
    }
    for (u32 i = 0u; i < VEX_SYNC_SPIN_LIMIT; i = i + 1u) {
        vex_cpu_pause();
        expected = 0u;
        if (atomic_compare_exchange_weak_explicit(&(*lock).state, &expected, 1u,
                                                  memory_order_acquire, memory_order_relaxed)) {
            return;
        }
    }
    for (;;) {
        expected = 0u;
        if (atomic_compare_exchange_weak_explicit(&(*lock).state, &expected, 1u,
                                                  memory_order_acquire, memory_order_relaxed)) {
            return;
        }
        sched_yield();
    }
}

void vex_sync_unlock(VexSyncLock *lock)
{
    if (!lock) {
        return;
    }
    atomic_store_explicit(&(*lock).state, 0u, memory_order_release);
}

#endif

#define VEX_PAR_MAX_LANES 64u
#define VEX_PAR_DEFAULT_LANES 4u
#define VEX_PAR_INLINE_THRESHOLD 1024u

static _Atomic u32 g_vexParConfiguredLanes = 0u;

static u32 VexPar_resolveLanes(void)
{
    u32 cfg = atomic_load_explicit(&g_vexParConfiguredLanes, memory_order_relaxed);
    if (cfg > 0u) {
        return cfg > VEX_PAR_MAX_LANES ? VEX_PAR_MAX_LANES : cfg;
    }
    u32 cores = vex_sys_cpu_count();
    if (cores == 0u) {
        return 1u;
    }
    return cores < VEX_PAR_DEFAULT_LANES ? cores : VEX_PAR_DEFAULT_LANES;
}

void vex_parallel_set_cpu_lanes(u32 lanes)
{
    if (lanes > VEX_PAR_MAX_LANES) {
        lanes = VEX_PAR_MAX_LANES;
    }
    atomic_store_explicit(&g_vexParConfiguredLanes, lanes, memory_order_release);
}

u32 vex_parallel_cpu_lanes(void)
{
    return VexPar_resolveLanes();
}

#if defined(_WIN32)

void vex_parallel_dispatch(u32 total, VexParallelChunkFn fnPtr, void *ud)
{
    if (!fnPtr || total == 0u) {
        return;
    }
    fnPtr(0u, total, ud);
}

#else

struct VexParPool {
    pthread_mutex_t    dispatchMu;
    pthread_mutex_t    mu;
    pthread_cond_t     workCond;
    pthread_cond_t     doneCond;
    pthread_t          workers[VEX_PAR_MAX_LANES];
    u32                spawnedWorkers;
    u32                activeWorkers;
    u32                activeLanes;
    u64                generation;
    VexParallelChunkFn jobFn;
    void              *jobUd;
    u32                jobTotal;
    u32                jobChunk;
    _Atomic u32        nextGid;
};

static struct VexParPool g_vexParPool = {
    .dispatchMu = PTHREAD_MUTEX_INITIALIZER,
    .mu = PTHREAD_MUTEX_INITIALIZER,
    .workCond = PTHREAD_COND_INITIALIZER,
    .doneCond = PTHREAD_COND_INITIALIZER,
    .spawnedWorkers = 0u,
    .activeWorkers = 0u,
    .activeLanes = 0u,
    .generation = 0u,
    .jobFn = nullptr,
    .jobUd = nullptr,
    .jobTotal = 0u,
    .jobChunk = 256u,
    .nextGid = 0u
};

static _Thread_local bool g_vexInParallelWorker = false;

static void VexPar_drainChunks(VexParallelChunkFn fnPtr, void *ud, u32 total, u32 chunk)
{
    for (;;) {
        u32 start = atomic_fetch_add_explicit(&g_vexParPool.nextGid, chunk, memory_order_relaxed);
        if (start >= total) {
            break;
        }
        u32 rem = total - start;
        u32 end = rem > chunk ? (start + chunk) : total;
        fnPtr(start, end, ud);
    }
}

static void *VexPar_workerMain(void *arg)
{
    u32 workerId = (u32)(uintptr_t) arg;
    g_vexInParallelWorker = true;
    u64 seenGen = 0u;
    for (;;) {
        pthread_mutex_lock(&g_vexParPool.mu);
        while (g_vexParPool.generation == seenGen || workerId >= g_vexParPool.activeLanes) {
            if (g_vexParPool.generation != seenGen && workerId >= g_vexParPool.activeLanes) {
                seenGen = g_vexParPool.generation;
            }
            pthread_cond_wait(&g_vexParPool.workCond, &g_vexParPool.mu);
        }
        seenGen = g_vexParPool.generation;
        VexParallelChunkFn fnPtr = g_vexParPool.jobFn;
        void *ud = g_vexParPool.jobUd;
        u32 total = g_vexParPool.jobTotal;
        u32 chunk = g_vexParPool.jobChunk;
        pthread_mutex_unlock(&g_vexParPool.mu);

        VexPar_drainChunks(fnPtr, ud, total, chunk);

        pthread_mutex_lock(&g_vexParPool.mu);
        g_vexParPool.activeWorkers = g_vexParPool.activeWorkers - 1u;
        if (g_vexParPool.activeWorkers == 0u) {
            pthread_cond_signal(&g_vexParPool.doneCond);
        }
        pthread_mutex_unlock(&g_vexParPool.mu);
    }
    return nullptr;
}

void vex_parallel_dispatch(u32 total, VexParallelChunkFn fnPtr, void *ud)
{
    if (!fnPtr || total == 0u) {
        return;
    }
    u32 lanes = VexPar_resolveLanes();
    if (lanes <= 1u || total < VEX_PAR_INLINE_THRESHOLD || g_vexInParallelWorker) {
        fnPtr(0u, total, ud);
        return;
    }

    pthread_mutex_lock(&g_vexParPool.dispatchMu);

    u32 neededWorkers = lanes - 1u;
    while (g_vexParPool.spawnedWorkers < neededWorkers) {
        u32 id = g_vexParPool.spawnedWorkers + 1u;
        if (pthread_create(&g_vexParPool.workers[g_vexParPool.spawnedWorkers], nullptr,
                           VexPar_workerMain, (void*)(uintptr_t) id) != 0) {
            break;
        }
        g_vexParPool.spawnedWorkers = g_vexParPool.spawnedWorkers + 1u;
    }

    u32 usableWorkers = g_vexParPool.spawnedWorkers < neededWorkers
        ? g_vexParPool.spawnedWorkers : neededWorkers;
    if (usableWorkers == 0u) {
        pthread_mutex_unlock(&g_vexParPool.dispatchMu);
        fnPtr(0u, total, ud);
        return;
    }

    u32 activeLanes = usableWorkers + 1u;
    u32 chunk = total / (activeLanes * 16u);
    if (chunk < 64u) {
        chunk = 64u;
    } else if (chunk > 2048u) {
        chunk = 2048u;
    }

    pthread_mutex_lock(&g_vexParPool.mu);
    g_vexParPool.jobFn = fnPtr;
    g_vexParPool.jobUd = ud;
    g_vexParPool.jobTotal = total;
    g_vexParPool.jobChunk = chunk;
    g_vexParPool.activeLanes = activeLanes;
    g_vexParPool.activeWorkers = usableWorkers;
    atomic_store_explicit(&g_vexParPool.nextGid, 0u, memory_order_relaxed);
    g_vexParPool.generation = g_vexParPool.generation + 1u;
    pthread_cond_broadcast(&g_vexParPool.workCond);
    pthread_mutex_unlock(&g_vexParPool.mu);

    g_vexInParallelWorker = true;
    VexPar_drainChunks(fnPtr, ud, total, chunk);
    g_vexInParallelWorker = false;

    pthread_mutex_lock(&g_vexParPool.mu);
    while (g_vexParPool.activeWorkers > 0u) {
        pthread_cond_wait(&g_vexParPool.doneCond, &g_vexParPool.mu);
    }
    pthread_mutex_unlock(&g_vexParPool.mu);

    pthread_mutex_unlock(&g_vexParPool.dispatchMu);
}

#endif

#if defined(__APPLE__) && !defined(VEX_SOFTWARE_ONLY) && !defined(VEX_FORCE_VULKAN)

typedef void *(*VexVirtMtlDefaultFn)(void);
typedef void *(*VexVirtSelRegFn)(const char *);
typedef void  (*VexVirtReleaseFn)(void *);
typedef void *(*VexVirtMsgNewBufFn)(void *, void *, u64, u64);
typedef u64   (*VexVirtMsgLenFn)(void *, void *);
typedef void *(*VexVirtMsgPtrFn)(void *, void *);

static bool               s_vexVirtInit = false;
static void              *s_vexVirtDev = nullptr;
static void              *s_vexVirtMsgSend = nullptr;
static VexVirtReleaseFn   s_vexVirtRelease = nullptr;
static void              *s_vexVirtSelNewBuf = nullptr;
static void              *s_vexVirtSelLength = nullptr;
static void              *s_vexVirtSelContents = nullptr;

/**
 * Lazily opens Metal.framework and libobjc.A.dylib via dlopen for virtual<T> VRAM buffers.
 * @return non-zero opaque MTLDevice pointer, or nullptr when unavailable
 */
static void *vex_virtual_ensure_metal(void)
{
    if (s_vexVirtInit) {
        return s_vexVirtDev;
    }
    s_vexVirtInit = true;
    void *mtlLib = dlopen("/System/Library/Frameworks/Metal.framework/Metal", RTLD_LAZY);
    void *objcLib = dlopen("/usr/lib/libobjc.A.dylib", RTLD_LAZY);
    if (!mtlLib || !objcLib) {
        return nullptr;
    }
    VexVirtMtlDefaultFn createDev = (VexVirtMtlDefaultFn) dlsym(mtlLib, "MTLCreateSystemDefaultDevice");
    VexVirtSelRegFn selReg = (VexVirtSelRegFn) dlsym(objcLib, "sel_registerName");
    s_vexVirtMsgSend = dlsym(objcLib, "objc_msgSend");
    s_vexVirtRelease = (VexVirtReleaseFn) dlsym(objcLib, "objc_release");
    if (!createDev || !selReg || !s_vexVirtMsgSend || !s_vexVirtRelease) {
        return nullptr;
    }
    s_vexVirtSelNewBuf = selReg("newBufferWithLength:options:");
    s_vexVirtSelLength = selReg("length");
    s_vexVirtSelContents = selReg("contents");
    if (!s_vexVirtSelNewBuf || !s_vexVirtSelLength || !s_vexVirtSelContents) {
        return nullptr;
    }
    s_vexVirtDev = createDev();
    return s_vexVirtDev;
}

#endif

u64 vex_virtual_alloc(u64 *outDevice, const void *initData, bytes byteLen)
{
    if (outDevice) {
        *outDevice = (u64) 0u;
    }
    if (byteLen == (bytes) 0u) {
        return (u64) 0u;
    }
#if defined(__APPLE__) && !defined(VEX_SOFTWARE_ONLY) && !defined(VEX_FORCE_VULKAN)
    void *dev = vex_virtual_ensure_metal();
    if (dev) {
        VexVirtMsgNewBufFn fnNewBuf = (VexVirtMsgNewBufFn) s_vexVirtMsgSend;
        void *buf = fnNewBuf(dev, s_vexVirtSelNewBuf, (u64) byteLen, (u64) 0u);
        if (buf) {
            if (initData) {
                VexVirtMsgPtrFn fnContents = (VexVirtMsgPtrFn) s_vexVirtMsgSend;
                void *dst = fnContents(buf, s_vexVirtSelContents);
                if (dst) {
                    memcpy(dst, initData, byteLen);
                }
            }
            if (outDevice) {
                *outDevice = (u64) (uintptr_t) dev;
            }
            return (u64) (uintptr_t) buf;
        }
    }
#endif
    void *cpuBuf = calloc(1u, byteLen);
    if (!cpuBuf) {
        return (u64) 0u;
    }
    if (initData) {
        memcpy(cpuBuf, initData, byteLen);
    }
    return (u64) (uintptr_t) cpuBuf;
}

bool vex_virtual_upload(u64 device, u64 gpuBuf, bytes byteOffset, const void *srcData, bytes byteLen)
{
    if (gpuBuf == (u64) 0u || !srcData || byteLen == (bytes) 0u) {
        return false;
    }
#if defined(__APPLE__) && !defined(VEX_SOFTWARE_ONLY) && !defined(VEX_FORCE_VULKAN)
    if (device != (u64) 0u && s_vexVirtMsgSend) {
        void *buf = (void *) (uintptr_t) gpuBuf;
        VexVirtMsgLenFn fnLen = (VexVirtMsgLenFn) s_vexVirtMsgSend;
        VexVirtMsgPtrFn fnContents = (VexVirtMsgPtrFn) s_vexVirtMsgSend;
        bytes cap = (bytes) fnLen(buf, s_vexVirtSelLength);
        void *dst = fnContents(buf, s_vexVirtSelContents);
        if (!dst || byteOffset > cap || byteLen > cap - byteOffset) {
            return false;
        }
        memcpy((u8 *) dst + byteOffset, srcData, byteLen);
        return true;
    }
#else
    (void) device;
#endif
    memcpy((u8 *) (uintptr_t) gpuBuf + byteOffset, srcData, byteLen);
    return true;
}

bool vex_virtual_readback(u64 device, u64 gpuBuf, bytes byteOffset, void *dstData, bytes byteLen)
{
    if (gpuBuf == (u64) 0u || !dstData || byteLen == (bytes) 0u) {
        return false;
    }
#if defined(__APPLE__) && !defined(VEX_SOFTWARE_ONLY) && !defined(VEX_FORCE_VULKAN)
    if (device != (u64) 0u && s_vexVirtMsgSend) {
        void *buf = (void *) (uintptr_t) gpuBuf;
        VexVirtMsgLenFn fnLen = (VexVirtMsgLenFn) s_vexVirtMsgSend;
        VexVirtMsgPtrFn fnContents = (VexVirtMsgPtrFn) s_vexVirtMsgSend;
        bytes cap = (bytes) fnLen(buf, s_vexVirtSelLength);
        void *src = fnContents(buf, s_vexVirtSelContents);
        if (!src || byteOffset > cap || byteLen > cap - byteOffset) {
            return false;
        }
        memcpy(dstData, (const u8 *) src + byteOffset, byteLen);
        return true;
    }
#else
    (void) device;
#endif
    memcpy(dstData, (const u8 *) (uintptr_t) gpuBuf + byteOffset, byteLen);
    return true;
}

fn vex_virtual_free(u64 device, u64 gpuBuf)
{
    if (gpuBuf == (u64) 0u) {
        return;
    }
#if defined(__APPLE__) && !defined(VEX_SOFTWARE_ONLY) && !defined(VEX_FORCE_VULKAN)
    if (device != (u64) 0u && s_vexVirtRelease) {
        s_vexVirtRelease((void *) (uintptr_t) gpuBuf);
        return;
    }
#else
    (void) device;
#endif
    free((void *) (uintptr_t) gpuBuf);
}

#ifndef VEX_STR_BUF_MAGIC
#define VEX_STR_BUF_MAGIC 0x56585354524200FFULL
#endif

static bytes vex_str_next_cap(bytes needed)
{
    bytes cap = (bytes) 16u;
    while (cap < needed) {
        if (cap > (((bytes) 1u) << 62u)) {
            return needed;
        }
        cap = cap * (bytes) 2u;
    }
    return cap;
}

bool vex_str_buf_is_owned(VexString s)
{
    if (!s.ptr) {
        return false;
    }
    if ((((uintptr_t) s.ptr) & (uintptr_t) 15u) != (uintptr_t) 0u) {
        return false;
    }
    if (!vex_find_owner_arena(s.ptr)) {
        return false;
    }
    const u64 *hdr = (const u64 *) ((const u8 *) s.ptr - (bytes) 16u);
    return hdr[0] == VEX_STR_BUF_MAGIC;
}

bytes vex_str_buf_size(VexString s)
{
    if (vex_str_buf_is_owned(s)) {
        const u64 *hdr = (const u64 *) ((const u8 *) s.ptr - (bytes) 16u);
        return (bytes) hdr[1];
    }
    return s.len;
}

VexString vex_str_buf_alloc(VexArena *arena, bytes minCap)
{
    bytes cap = vex_str_next_cap(minCap);
    u8 *raw = (u8 *) vex_arena_alloc(arena, (u64) 0x0002u, (bytes) 16u + cap + (bytes) 1u, nullptr);
    if (!raw) {
        return VEX_STR_EMPTY;
    }
    u64 *hdr = (u64 *) raw;
    hdr[0] = VEX_STR_BUF_MAGIC;
    hdr[1] = (u64) cap;
    u8 *data = raw + (bytes) 16u;
    data[0] = (u8) 0u;
    return vex_str_from_parts((const char *) data, (bytes) 0u);
}

VexString vex_str_buf_reserve(VexArena *arena, VexString s, bytes minCap)
{
    bool owned = vex_str_buf_is_owned(s);
    bytes curCap = owned ? (bytes) ((const u64 *) ((const u8 *) s.ptr - (bytes) 16u))[1] : (bytes) 0u;
    bytes target = minCap > s.len ? minCap : s.len;
    if (owned && curCap >= target) {
        return s;
    }
    bytes newCap = vex_str_next_cap(target);
    u8 *raw = (u8 *) vex_arena_alloc(arena, (u64) 0x0002u, (bytes) 16u + newCap + (bytes) 1u, nullptr);
    if (!raw) {
        return s;
    }
    u64 *hdr = (u64 *) raw;
    hdr[0] = VEX_STR_BUF_MAGIC;
    hdr[1] = (u64) newCap;
    u8 *data = raw + (bytes) 16u;
    if (s.ptr && s.len > (bytes) 0u) {
        memcpy(data, s.ptr, s.len);
    }
    data[s.len] = (u8) 0u;
    if (owned) {
        u8 *oldRaw = (u8 *) s.ptr - (bytes) 16u;
        ((u64 *) oldRaw)[0] = (u64) 0u;
        (discard) vex_arena_free_raw(arena, oldRaw, "String.reserve", 0u);
    }
    return vex_str_from_parts((const char *) data, s.len);
}

VexString vex_str_buf_append_bytes(VexArena *arena, VexString s, const u8 *addData, bytes extra)
{
    if (!addData || extra == (bytes) 0u) {
        return s;
    }
    bool owned = vex_str_buf_is_owned(s);
    bytes curCap = owned ? (bytes) ((const u64 *) ((const u8 *) s.ptr - (bytes) 16u))[1] : (bytes) 0u;
    bytes need = s.len + extra;
    if (owned && need <= curCap) {
        u8 *dst = (u8 *) s.ptr;
        memmove(dst + s.len, addData, extra);
        dst[need] = (u8) 0u;
        return vex_str_from_parts((const char *) dst, need);
    }
    bytes growCap = curCap > (bytes) 0u ? curCap : (bytes) 16u;
    while (growCap < need) {
        growCap = growCap * (bytes) 2u;
    }
    u8 *raw = (u8 *) vex_arena_alloc(arena, (u64) 0x0002u, (bytes) 16u + growCap + (bytes) 1u, nullptr);
    if (!raw) {
        return s;
    }
    u64 *hdr = (u64 *) raw;
    hdr[0] = VEX_STR_BUF_MAGIC;
    hdr[1] = (u64) growCap;
    u8 *data = raw + (bytes) 16u;
    if (s.ptr && s.len > (bytes) 0u) {
        memcpy(data, s.ptr, s.len);
    }
    memcpy(data + s.len, addData, extra);
    data[need] = (u8) 0u;
    if (owned) {
        u8 *oldRaw = (u8 *) s.ptr - (bytes) 16u;
        ((u64 *) oldRaw)[0] = (u64) 0u;
        (discard) vex_arena_free_raw(arena, oldRaw, "String.append", 0u);
    }
    return vex_str_from_parts((const char *) data, need);
}

VexString vex_str_buf_append_u64(VexArena *arena, VexString s, u64 v)
{
    u8 digits[24];
    bytes pos = (bytes) 24u;
    if (v == (u64) 0u) {
        pos = pos - (bytes) 1u;
        digits[pos] = (u8) '0';
    } else {
        u64 cur = v;
        while (cur > (u64) 0u && pos > (bytes) 0u) {
            pos = pos - (bytes) 1u;
            digits[pos] = (u8) ((u8) '0' + (u8) (cur % (u64) 10u));
            cur = cur / (u64) 10u;
        }
    }
    return vex_str_buf_append_bytes(arena, s, digits + pos, (bytes) 24u - pos);
}

VexString vex_str_buf_append_i64(VexArena *arena, VexString s, i64 v)
{
    u8 digits[25];
    bytes pos = (bytes) 25u;
    bool neg = v < (i64) 0;
    u64 cur = neg ? ((u64) 0u - (u64) v) : (u64) v;
    if (cur == (u64) 0u) {
        pos = pos - (bytes) 1u;
        digits[pos] = (u8) '0';
    } else {
        while (cur > (u64) 0u && pos > (bytes) 0u) {
            pos = pos - (bytes) 1u;
            digits[pos] = (u8) ((u8) '0' + (u8) (cur % (u64) 10u));
            cur = cur / (u64) 10u;
        }
    }
    if (neg && pos > (bytes) 0u) {
        pos = pos - (bytes) 1u;
        digits[pos] = (u8) '-';
    }
    return vex_str_buf_append_bytes(arena, s, digits + pos, (bytes) 25u - pos);
}

VexString vex_str_buf_clear(VexString s)
{
    if (vex_str_buf_is_owned(s)) {
        u8 *dst = (u8 *) s.ptr;
        dst[0] = (u8) 0u;
        return vex_str_from_parts((const char *) dst, (bytes) 0u);
    }
    return VEX_STR_EMPTY;
}

fn vex_str_buf_free(VexArena *arena, VexString s, const char *file, u32 line)
{
    if (!vex_str_buf_is_owned(s)) {
        return;
    }
    u8 *raw = (u8 *) s.ptr - (bytes) 16u;
    ((u64 *) raw)[0] = (u64) 0u;
    (discard) vex_arena_free_raw(arena, raw, file, line);
}

/**
 * Packs a string into a fixed-width str256 (32 B) or str512 (64 B) buffer.
 * Short values are NUL-padded; full values use all capacity bytes with no NUL.
 * @param arena owning arena
 * @param src   source string bytes
 * @param cap   fixed byte width (32 or 64)
 * @return packed VexString view whose len is bounded strnlen(dst, cap)
 */
VexString vex_str_fixed_pack(VexArena *arena, VexString src, bytes cap)
{
    if (!arena || cap == (bytes) 0u) {
        return VEX_STR_EMPTY;
    }
    u8 *dst = (u8 *) vex_arena_alloc(arena, (u64) 0u, cap, nullptr);
    if (!dst) {
        return VEX_STR_EMPTY;
    }
    memset(dst, 0, cap);
    bytes copyLen = src.len < cap ? src.len : cap;
    if (copyLen > (bytes) 0u && src.ptr) {
        memcpy(dst, src.ptr, copyLen);
    }
    bytes effLen = (bytes) 0u;
    while (effLen < cap && dst[effLen] != (u8) 0u) {
        effLen = effLen + (bytes) 1u;
    }
    return vex_str_from_parts((const char *) dst, effLen);
}

#define VEX_PAGED_MAGIC       0x5658504147454431ULL
#define VEX_PAGED_PAGE_MIN    ((bytes) 16384u)
#define VEX_PAGED_RESERVE_DEF ((bytes) 268435456u)
#define VEX_PAGED_POOL_CAP    8u

static VexPagedBox *s_pagedPool[VEX_PAGED_POOL_CAP];
static u32 s_pagedPoolCount = 0u;
static atomic_flag s_pagedPoolLock = ATOMIC_FLAG_INIT;

/**
 * Acquires the process-wide paged pool spinlock.
 */
static fn vex_paged_pool_lock(void)
{
    while (atomic_flag_test_and_set_explicit(&s_pagedPoolLock, memory_order_acquire)) {
    }
}

/**
 * Releases the process-wide paged pool spinlock.
 */
static fn vex_paged_pool_unlock(void)
{
    atomic_flag_clear_explicit(&s_pagedPoolLock, memory_order_release);
}

static bytes vex_paged_align_page(bytes n)
{
    bytes minBytes = n < VEX_PAGED_PAGE_MIN ? VEX_PAGED_PAGE_MIN : n;
    bytes rem = minBytes % VEX_PAGED_PAGE_MIN;
    if (rem == (bytes) 0u) {
        return minBytes;
    }
    return minBytes + (VEX_PAGED_PAGE_MIN - rem);
}

static VexPagedBox *vex_paged_from_handle(u64 handle)
{
    if (handle == (u64) 0u) {
        return nullptr;
    }
    VexPagedBox *box = (VexPagedBox *) (uintptr_t) handle;
    if ((*box).magic != VEX_PAGED_MAGIC) {
        return nullptr;
    }
    return box;
}

static fn vex_paged_destroy_box(VexPagedBox *box)
{
    if (!box) {
        return;
    }
#if !defined(_WIN32)
    bytes unmapLen = (*box).reserveLen > (*box).mapLen ? (*box).reserveLen : (*box).mapLen;
    if ((*box).base && unmapLen > (bytes) 0u) {
        (discard) munmap((*box).base, unmapLen);
    }
    if ((*box).fd >= 0) {
        (discard) close((*box).fd);
    }
#endif
    (*box).magic = (u64) 0u;
    (*box).fd = -1;
    (*box).base = nullptr;
    (*box).mapLen = (bytes) 0u;
    (*box).payloadLen = (bytes) 0u;
    (*box).elemCount = (bytes) 0u;
    (*box).reserveLen = (bytes) 0u;
    free(box);
}

static bool vex_paged_ensure_committed(VexPagedBox *box, bytes totalBytes)
{
    if (!box || (*box).fd < 0) {
        return false;
    }
    bytes needed = vex_paged_align_page(totalBytes);
    if (needed <= (*box).mapLen && (*box).base) {
        return true;
    }
#if !defined(_WIN32)
    if (ftruncate((*box).fd, (off_t) needed) != 0) {
        return false;
    }
    if ((*box).base && needed <= (*box).reserveLen) {
        void *p = mmap((*box).base, needed, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, (*box).fd, (off_t) 0);
        if (p == MAP_FAILED) {
            return false;
        }
        (*box).base = (u8 *) p;
        (*box).mapLen = needed;
        return true;
    }
    bytes newRes = (*box).reserveLen > (bytes) 0u ? (*box).reserveLen : VEX_PAGED_RESERVE_DEF;
    while (newRes < needed) {
        newRes = newRes * (bytes) 2u;
    }
    void *res = mmap(nullptr, newRes, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, (off_t) 0);
    if (res == MAP_FAILED) {
        return false;
    }
    void *mapped = mmap(res, needed, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, (*box).fd, (off_t) 0);
    if (mapped == MAP_FAILED) {
        (discard) munmap(res, newRes);
        return false;
    }
    if ((*box).base) {
        bytes oldUnmap = (*box).reserveLen > (*box).mapLen ? (*box).reserveLen : (*box).mapLen;
        if (oldUnmap > (bytes) 0u) {
            (discard) munmap((*box).base, oldUnmap);
        }
    }
    (*box).base = (u8 *) mapped;
    (*box).mapLen = needed;
    (*box).reserveLen = newRes;
    return true;
#else
    return false;
#endif
}

/**
 * Allocates a paged<T> control handle backed by an unlinked temporary mmap file,
 * reusing a warm handle from the bounded 8-slot recycle pool when available.
 * @param elemSize single element byte width
 * @return opaque u64 handle (0 on allocation failure)
 */
u64 vex_paged_alloc(bytes elemSize)
{
    bytes effElem = elemSize > (bytes) 0u ? elemSize : (bytes) 8u;
    VexPagedBox *reused = nullptr;
    vex_paged_pool_lock();
    if (s_pagedPoolCount > 0u) {
        s_pagedPoolCount = s_pagedPoolCount - 1u;
        reused = s_pagedPool[s_pagedPoolCount];
        s_pagedPool[s_pagedPoolCount] = nullptr;
    }
    vex_paged_pool_unlock();
    if (reused) {
        if ((*reused).base && (*reused).fd >= 0) {
            (*reused).magic = VEX_PAGED_MAGIC;
            (*reused).payloadLen = (bytes) 0u;
            (*reused).elemCount = (bytes) 0u;
            (*reused).elemSize = effElem;
            return (u64) (uintptr_t) reused;
        }
        vex_paged_destroy_box(reused);
    }
    VexPagedBox *box = (VexPagedBox *) calloc(1u, sizeof(VexPagedBox));
    if (!box) {
        return (u64) 0u;
    }
    (*box).magic = VEX_PAGED_MAGIC;
    (*box).fd = -1;
    (*box).base = nullptr;
    (*box).mapLen = (bytes) 0u;
    (*box).payloadLen = (bytes) 0u;
    (*box).elemCount = (bytes) 0u;
    (*box).elemSize = effElem;
    (*box).reserveLen = (bytes) 0u;
#if !defined(_WIN32)
    char tmpl[32];
    memcpy(tmpl, "/tmp/vex_paged_XXXXXX", 22u);
    i32 fd = (i32) mkstemp(tmpl);
    if (fd >= 0) {
        (discard) unlink(tmpl);
        bytes mapLen = VEX_PAGED_PAGE_MIN;
        bytes resLen = VEX_PAGED_RESERVE_DEF;
        if (ftruncate(fd, (off_t) mapLen) == 0) {
            void *res = mmap(nullptr, resLen, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, (off_t) 0);
            if (res != MAP_FAILED) {
                void *p = mmap(res, mapLen, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, (off_t) 0);
                if (p != MAP_FAILED) {
                    (*box).fd = fd;
                    (*box).base = (u8 *) p;
                    (*box).mapLen = mapLen;
                    (*box).reserveLen = resLen;
                    return (u64) (uintptr_t) box;
                }
                (discard) munmap(res, resLen);
            }
        }
        (discard) close(fd);
    }
#endif
    (*box).magic = (u64) 0u;
    free(box);
    return (u64) 0u;
}

/**
 * Copies a slice payload into the unlinked mmap(MAP_SHARED) backing file,
 * automatically committing additional 16 KiB pages when needed.
 * @param handle    paged<T> handle
 * @param src       source element buffer pointer
 * @param elemCount number of elements in source slice
 */
fn vex_paged_write_slice(u64 handle, const void *src, bytes elemCount)
{
    VexPagedBox *box = vex_paged_from_handle(handle);
    if (!box) {
        return;
    }
    bytes totalBytes = elemCount * (*box).elemSize;
    if (!vex_paged_ensure_committed(box, totalBytes)) {
        return;
    }
    if ((*box).base && src && totalBytes > (bytes) 0u && totalBytes <= (*box).mapLen) {
        memcpy((*box).base, src, totalBytes);
    }
    (*box).payloadLen = totalBytes;
    (*box).elemCount = elemCount;
}

/**
 * Appends a slice payload to the end of the paged<T> mapping, automatically
 * growing the committed mapping in 16 KiB increments over the reserved window.
 * @param handle    paged<T> handle
 * @param src       source element buffer pointer
 * @param elemCount number of elements to append
 * @return starting element offset where the slice was appended
 */
bytes vex_paged_append_slice(u64 handle, const void *src, bytes elemCount)
{
    VexPagedBox *box = vex_paged_from_handle(handle);
    if (!box) {
        return (bytes) 0u;
    }
    bytes startElem = (*box).elemCount;
    if (elemCount == (bytes) 0u) {
        return startElem;
    }
    bytes addBytes = elemCount * (*box).elemSize;
    bytes newTotal = (*box).payloadLen + addBytes;
    if (!vex_paged_ensure_committed(box, newTotal)) {
        return startElem;
    }
    if ((*box).base && src && addBytes > (bytes) 0u && newTotal <= (*box).mapLen) {
        memcpy((*box).base + (*box).payloadLen, src, addBytes);
    }
    (*box).payloadLen = newTotal;
    (*box).elemCount = startElem + elemCount;
    return startElem;
}

/**
 * Returns a zero-copy slice view directly over the mmap(MAP_SHARED) pages.
 * @param handle paged<T> handle
 * @param outPtr receives mapped base pointer
 * @param outLen receives element count
 */
fn vex_paged_read_slice(u64 handle, void **outPtr, bytes *outLen)
{
    if (outPtr) {
        *outPtr = nullptr;
    }
    if (outLen) {
        *outLen = (bytes) 0u;
    }
    VexPagedBox *box = vex_paged_from_handle(handle);
    if (!box || !(*box).base) {
        return;
    }
    if (outPtr) {
        *outPtr = (*box).base;
    }
    if (outLen) {
        *outLen = (*box).elemCount;
    }
}

/**
 * Flushes dirty pages synchronously and evicts resident RAM via madvise(MADV_DONTNEED).
 * @param handle paged<T> handle
 */
fn vex_paged_evict(u64 handle)
{
    VexPagedBox *box = vex_paged_from_handle(handle);
    if (!box || !(*box).base || (*box).mapLen == (bytes) 0u) {
        return;
    }
#if !defined(_WIN32)
    (discard) msync((*box).base, (*box).mapLen, MS_SYNC | MS_INVALIDATE);
    (discard) madvise((*box).base, (*box).mapLen, MADV_DONTNEED);
#endif
}

/**
 * Synchronously flushes dirty pages to the unlinked backing file.
 * @param handle paged<T> handle
 */
fn vex_paged_sync(u64 handle)
{
    VexPagedBox *box = vex_paged_from_handle(handle);
    if (!box || !(*box).base || (*box).mapLen == (bytes) 0u) {
        return;
    }
#if !defined(_WIN32)
    (discard) msync((*box).base, (*box).mapLen, MS_SYNC);
#endif
}

/**
 * Reports whether the paged<T> mapping is live.
 * @param handle paged<T> handle
 * @return true when mapped and alive
 */
bool vex_paged_is_alive(u64 handle)
{
    VexPagedBox *box = vex_paged_from_handle(handle);
    return box != nullptr && (*box).base != nullptr;
}

/**
 * Returns logical payload byte size stored in the paged<T> mapping.
 * @param handle paged<T> handle
 * @return payload size in bytes (0 when unallocated/released)
 */
bytes vex_paged_byte_size(u64 handle)
{
    VexPagedBox *box = vex_paged_from_handle(handle);
    if (!box) {
        return (bytes) 0u;
    }
    return (*box).payloadLen;
}

/**
 * Resets, evicts, shrinks back to 16 KiB, and recycles a paged<T> handle into
 * the bounded 8-slot warm pool, or unmaps and closes it when the pool is full.
 * @param handle paged<T> handle
 */
fn vex_paged_free(u64 handle)
{
    VexPagedBox *box = vex_paged_from_handle(handle);
    if (!box) {
        return;
    }
    (*box).payloadLen = (bytes) 0u;
    (*box).elemCount = (bytes) 0u;
#if !defined(_WIN32)
    if ((*box).base && (*box).fd >= 0) {
        if ((*box).mapLen > (bytes) 0u) {
            (discard) msync((*box).base, (*box).mapLen, MS_SYNC | MS_INVALIDATE);
            (discard) madvise((*box).base, (*box).mapLen, MADV_DONTNEED);
        }
        if ((*box).mapLen > VEX_PAGED_PAGE_MIN) {
            bytes tailLen = (*box).mapLen - VEX_PAGED_PAGE_MIN;
            (discard) mmap((*box).base + VEX_PAGED_PAGE_MIN, tailLen, PROT_NONE,
                           MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, (off_t) 0);
            (discard) ftruncate((*box).fd, (off_t) VEX_PAGED_PAGE_MIN);
            (*box).mapLen = VEX_PAGED_PAGE_MIN;
        }
        (*box).magic = (u64) 0u;
        bool pooled = false;
        vex_paged_pool_lock();
        if (s_pagedPoolCount < VEX_PAGED_POOL_CAP) {
            s_pagedPool[s_pagedPoolCount] = box;
            s_pagedPoolCount = s_pagedPoolCount + 1u;
            pooled = true;
        }
        vex_paged_pool_unlock();
        if (pooled) {
            return;
        }
    }
#endif
    vex_paged_destroy_box(box);
}

/**
 * Releases all warm recycled paged<T> handles currently held in the recycle pool.
 */
fn vex_paged_clear_cache(void)
{
    while (true) {
        VexPagedBox *box = nullptr;
        vex_paged_pool_lock();
        if (s_pagedPoolCount > 0u) {
            s_pagedPoolCount = s_pagedPoolCount - 1u;
            box = s_pagedPool[s_pagedPoolCount];
            s_pagedPool[s_pagedPoolCount] = nullptr;
        }
        vex_paged_pool_unlock();
        if (!box) {
            break;
        }
        vex_paged_destroy_box(box);
    }
}

#define VEX_TRACE_STACK_MAX 64u

static _Thread_local VexTraceFrame s_traceStack[VEX_TRACE_STACK_MAX];
static _Thread_local u32 s_traceDepth = 0u;

/**
 * Pushes a structured call frame onto the thread-local trace stack.
 * @param file       source file path
 * @param className  enclosing class name
 * @param methodName enclosing method name
 * @param line       1-based source line
 * @param col        1-based source column
 */
fn vex_trace_push(VexString file, VexString className, VexString methodName, u32 line, u32 col)
{
    if (s_traceDepth < VEX_TRACE_STACK_MAX) {
        s_traceStack[s_traceDepth].file = file;
        s_traceStack[s_traceDepth].className = className;
        s_traceStack[s_traceDepth].methodName = methodName;
        s_traceStack[s_traceDepth].line = line;
        s_traceStack[s_traceDepth].col = col;
    }
    s_traceDepth = s_traceDepth + 1u;
}

/**
 * Updates the active top trace frame's source line and column.
 * @param line 1-based source line
 * @param col  1-based source column
 */
fn vex_trace_set_loc(u32 line, u32 col)
{
    if (s_traceDepth > 0u && s_traceDepth <= VEX_TRACE_STACK_MAX) {
        u32 top = s_traceDepth - 1u;
        s_traceStack[top].line = line;
        s_traceStack[top].col = col;
    }
}

/**
 * Pops the top call frame from the thread-local trace stack.
 */
fn vex_trace_pop(void)
{
    if (s_traceDepth > 0u) {
        s_traceDepth = s_traceDepth - 1u;
    }
}

/**
 * Returns the number of captured frames currently available on the trace stack.
 * @return frame count clamped to VEX_TRACE_STACK_MAX
 */
u32 vex_trace_depth(void)
{
    if (s_traceDepth > VEX_TRACE_STACK_MAX) {
        return VEX_TRACE_STACK_MAX;
    }
    return s_traceDepth;
}

static const VexTraceFrame *vex_trace_get_top_down(u32 idx)
{
    u32 avail = vex_trace_depth();
    if (idx >= avail) {
        return nullptr;
    }
    u32 pos = avail - 1u - idx;
    return &s_traceStack[pos];
}

/**
 * Returns the source file string for frame idx (0 = innermost/top frame).
 * @param idx 0-based frame index from top of stack
 * @return source file string, or empty string if out of range
 */
VexString vex_trace_frame_file(u32 idx)
{
    const VexTraceFrame *f = vex_trace_get_top_down(idx);
    if (!f) {
        return vex_str_from_parts("", 0u);
    }
    return (*f).file;
}

/**
 * Returns the class name string for frame idx (0 = innermost/top frame).
 * @param idx 0-based frame index from top of stack
 * @return class name string, or empty string if out of range
 */
VexString vex_trace_frame_class(u32 idx)
{
    const VexTraceFrame *f = vex_trace_get_top_down(idx);
    if (!f) {
        return vex_str_from_parts("", 0u);
    }
    return (*f).className;
}

/**
 * Returns the method name string for frame idx (0 = innermost/top frame).
 * @param idx 0-based frame index from top of stack
 * @return method name string, or empty string if out of range
 */
VexString vex_trace_frame_method(u32 idx)
{
    const VexTraceFrame *f = vex_trace_get_top_down(idx);
    if (!f) {
        return vex_str_from_parts("", 0u);
    }
    return (*f).methodName;
}

/**
 * Returns the 1-based source line for frame idx (0 = innermost/top frame).
 * @param idx 0-based frame index from top of stack
 * @return line number, or 0 if out of range
 */
u32 vex_trace_frame_line(u32 idx)
{
    const VexTraceFrame *f = vex_trace_get_top_down(idx);
    if (!f) {
        return 0u;
    }
    return (*f).line;
}

/**
 * Returns the 1-based source column for frame idx (0 = innermost/top frame).
 * @param idx 0-based frame index from top of stack
 * @return column number, or 0 if out of range
 */
u32 vex_trace_frame_col(u32 idx)
{
    const VexTraceFrame *f = vex_trace_get_top_down(idx);
    if (!f) {
        return 0u;
    }
    return (*f).col;
}
