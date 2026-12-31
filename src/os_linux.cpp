#ifdef __linux__
#include "os.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/futex.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>
using u64 = uint64_t;

long os_wait(void *w, uint32_t v, const timespec *end, bool shared) { return syscall(SYS_futex, w, FUTEX_WAIT_BITSET | (shared ? 0 : FUTEX_PRIVATE_FLAG), v, end, nullptr, ~0u); }
long os_wake(void *w, int n, bool shared) { return syscall(SYS_futex, w, FUTEX_WAKE | (shared ? 0 : FUTEX_PRIVATE_FLAG), n, 0, 0, 0); }

void os_lock_init(OsLock *l) { pthread_mutexattr_t a; pthread_mutexattr_init(&a); pthread_mutexattr_setpshared(&a, PTHREAD_PROCESS_SHARED); pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST); pthread_mutex_init(l, &a); }
// A waiter looks again by itself now and then: the one that was told of the free lock may have been suspended before it could take it.
void os_lock(OsLock *l) {
    int e = pthread_mutex_trylock(l);
    while (e == EBUSY || e == ETIMEDOUT) { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); t.tv_nsec += 20000000; if (t.tv_nsec >= 1000000000) { t.tv_nsec -= 1000000000; t.tv_sec++; } e = pthread_mutex_clocklock(l, CLOCK_MONOTONIC, &t); }
    if (e == EOWNERDEAD) pthread_mutex_consistent(l);
}
bool os_trylock(OsLock *l) { return !pthread_mutex_trylock(l); }
void os_unlock(OsLock *l) { pthread_mutex_unlock(l); }

void os_process_gone(int) {}
// The host's stack below us, touched once by a deep call (translating code) and not needed while the thread sleeps: about 150 KB each.
void os_stack_back() {
    static thread_local u64 low = 0; if (low == 1) return; if (!low) { low = 1; pthread_attr_t a; void *p; size_t z, guard; if (syscall(SYS_gettid) == getpid() || pthread_getattr_np(pthread_self(), &a)) return; if (!pthread_attr_getstack(&a, &p, &z) && !pthread_attr_getguardsize(&a, &guard) && z <= 64ul << 20) low = (((u64)p + guard) + 4095) & ~4095ul; pthread_attr_destroy(&a); if (low == 1) return; }
    const u64 at = ((u64)__builtin_frame_address(0) - 16384) & ~4095ul; if (at > low && at - low < 64ul << 20) madvise((void *)low, at - low, MADV_DONTNEED);
}

// ---- memory ------------------------------------------------------------------------------------------------------------------
static int how(int flags) { return (flags & kSharedMap ? MAP_SHARED : MAP_PRIVATE) | (flags & kOver ? MAP_FIXED : MAP_FIXED_NOREPLACE) | MAP_NORESERVE; }
bool os_map(u64 at, u64 size, int prot, int flags) { return mmap((void *)at, size, prot, how(flags) | MAP_ANONYMOUS, -1, 0) != MAP_FAILED; }
bool os_map_file(u64 at, u64 size, int prot, int fd, u64 off, int flags) { return mmap((void *)at, size, prot, how(flags), fd, off) != MAP_FAILED; }
u64 os_map_any(u64 size, u64 align, int prot) {
    u64 m = (u64)mmap(nullptr, size + align, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); if (m == (u64)MAP_FAILED) return 0;
    const u64 at = (m + align - 1) & ~(align - 1); if (at > m) munmap((void *)m, at - m); if (m + align > at) munmap((void *)(at + size), m + align - at);
    mprotect((void *)at, size, prot); return at;
}
bool os_unmap(u64 at, u64 size) { return !munmap((void *)at, size); }
bool os_protect(u64 at, u64 size, int prot) { return !mprotect((void *)at, size, prot); }
void os_unneeded(u64 at, u64 size) { madvise((void *)at, size, MADV_FREE); }
// Linux empties a program's own memory when told that it isn't needed, but shared memory and memory from a file keep their bytes: those are cleared by hand.
bool os_zero(u64 at, u64 size) {
    if (madvise((void *)at, size, MADV_DONTNEED)) return false;
    for (u64 p = at, end = at + size; p < end;) { const u64 n = std::min(4096 - (p & 4095), end - p); const char *c = (const char *)p; if (*c || memcmp(c, c + 1, n - 1)) memset((void *)p, 0, n); p += n; } return true;
}
#ifndef PROCMAP_QUERY                                                                     // headers of before Linux 6.11
struct procmap_query { __u64 size, query_flags, query_addr, vma_start, vma_end, vma_flags, vma_page_size, vma_offset, inode; __u32 dev_major, dev_minor, vma_name_size, build_id_size; __u64 vma_name_addr, build_id_addr; };
#define PROCMAP_QUERY _IOWR('f', 17, struct procmap_query)
enum { PROCMAP_QUERY_VMA_READABLE = 1, PROCMAP_QUERY_VMA_WRITABLE = 2, PROCMAP_QUERY_VMA_SHARED = 8, PROCMAP_QUERY_COVERING_OR_NEXT_VMA = 16 };
#endif
// The same out of the text, for kernels that do not know the question. No memory is asked for: the program may be in the middle of a change to it.
static bool piece_text(int f, u64 a, OsPiece &o) {
    char b[8192]; size_t n = 0; for (ssize_t r;;) { do r = read(f, b + n, sizeof b - n); while (r < 0 && errno == EINTR); if (r <= 0) return false; n += r; size_t p = 0;
        for (const char *e; (e = (const char *)memchr(b + p, '\n', n - p)); p = e - b + 1) { const char *c = b + p; auto hex = [&] { u64 v = 0; for (; *c != '-' && *c != ' ' && *c != '\n'; c++) v = v << 4 | (*c <= '9' ? *c - '0' : *c - 'a' + 10); c++; return v; };
            const u64 from = hex(), to = hex(); if (to <= a) continue; const char *w = c; c += 5; o = {from, to - from, hex(), (w[0] == 'r' ? 1u : 0u) | (w[1] == 'w' ? 2u : 0u), w[3] == 's'}; return true; }
        memmove(b, b + p, n -= p); if (n == sizeof b) return false; }
}
bool os_piece(u64 a, OsPiece &o) {
    static bool text = getenv("IOSRUN_OLDKERNEL"); const int f = open("/proc/self/maps", O_RDONLY | O_CLOEXEC); if (f < 0) return false; bool ok = false;
    if (!text) { procmap_query q{}; q.size = sizeof q; q.query_flags = PROCMAP_QUERY_COVERING_OR_NEXT_VMA; q.query_addr = a; ok = !ioctl(f, PROCMAP_QUERY, &q); if (!ok && errno == ENOTTY) text = true;
        if (ok) o = {q.vma_start, q.vma_end - q.vma_start, q.vma_offset, (q.vma_flags & PROCMAP_QUERY_VMA_READABLE ? 1u : 0u) | (q.vma_flags & PROCMAP_QUERY_VMA_WRITABLE ? 2u : 0u), !!(q.vma_flags & PROCMAP_QUERY_VMA_SHARED)}; }
    if (text) ok = piece_text(f, a, o); close(f); return ok && o.at < 1ull << 40;                                                                  // what lies above is ours, not the program's
}
std::string os_maps() { std::string o; if (FILE *f = fopen("/proc/self/maps", "r")) { char b[4096]; while (const size_t n = fread(b, 1, sizeof b, f)) o.append(b, n); fclose(f); } return o; }
long os_peek(void *to, u64 from, size_t n) { iovec l{to, n}, r{(void *)from, n}; return process_vm_readv(getpid(), &l, 1, &r, 1, 0); }
bool os_reachable(u64, u64) { return true; }                                           // a system call finds out by itself

static std::string g_region;
bool os_region_open(const char *path, u64 at, u64 size, bool join) {
    g_region = path; const int fd = open(path, O_RDWR | O_CLOEXEC | (join ? 0 : O_CREAT | O_EXCL), 0600); if (fd < 0) return false;
    const bool ok = (join || !ftruncate(fd, size)) && mmap((void *)at, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_NORESERVE | MAP_FIXED_NOREPLACE, fd, 0) == (void *)at; const int e = errno; close(fd); errno = e; return ok;
}
bool os_map_region(u64 at, u64 size, int prot, u64 off, bool own) { const int fd = open(g_region.c_str(), O_RDWR | O_CLOEXEC); void *m = mmap((void *)at, size, prot, (own ? MAP_PRIVATE : MAP_SHARED) | MAP_FIXED, fd, off); close(fd); return m != MAP_FAILED; }
void os_region_return(u64 at, u64 size) { madvise((void *)at, size, MADV_REMOVE); }
int os_region_file(const char *path) { return open(path, O_RDWR | O_CLOEXEC); }
extern const double os_budget = 4.5;
uint64_t os_used(int pid) { unsigned long all, here, shared; FILE *f = fopen(("/proc/" + std::to_string(pid) + "/statm").c_str(), "re"); if (!f) return 0; const bool ok = fscanf(f, "%lu %lu %lu", &all, &here, &shared) == 3; fclose(f); return ok && here > shared ? (here - shared) * 4096ull : 0; }
// ---- sound: ALSA's default device, which on a desktop is PipeWire or PulseAudio. The library is only read in by the program that plays
namespace { struct Alsa { void *lib = dlopen("libasound.so.2", RTLD_NOW);
#define FN(r, n, a) r(*n) a = lib ? (r(*) a)dlsym(lib, "snd_pcm_" #n) : nullptr
    FN(int, open, (void **, const char *, int, int)); FN(int, set_params, (void *, int, int, unsigned, unsigned, int, unsigned)); FN(long, writei, (void *, const void *, unsigned long)); FN(int, recover, (void *, int, int)); FN(int, close, (void *));
#undef FN
}; const Alsa &alsa() { static const Alsa a; return a; } void *g_pcm; }
// PipeWire and PulseAudio look for their socket in XDG_RUNTIME_DIR. iOS programs get only the IOSRUN_ part of the computer's environment (start() in proc.cpp), so the first process puts it there. Without it there is no device
static const bool g_runtime = [] { if (const char *d = getenv("XDG_RUNTIME_DIR")) setenv("IOSRUN_RUNTIME_DIR", d, 1); return true; }();
bool os_sound_open(int rate) { if (const char *d = getenv("IOSRUN_RUNTIME_DIR")) setenv("XDG_RUNTIME_DIR", d, 0); const Alsa &a = alsa(); if (!a.open || !a.set_params || !a.writei || !a.recover || !a.close || a.open(&g_pcm, "default", 0, 0) < 0) { g_pcm = nullptr; return false; } if (a.set_params(g_pcm, 14 /* float */, 3 /* one after the other */, 2, rate, 1, 50000) < 0) { os_sound_close(); return false; } return true; }
bool os_sound_write(const float *b, uint32_t n) { while (g_pcm && n) { const long k = alsa().writei(g_pcm, b, n); if (k < 0) { if (alsa().recover(g_pcm, (int)k, 1) < 0) return false; } else b += k * 2, n -= k; } return g_pcm; }
void os_sound_close() { if (g_pcm) alsa().close(g_pcm); g_pcm = nullptr; }
void os_urgent(int, bool) {}
void os_still(const char *) {}
bool os_no_links(const char *, bool) { return false; }                                  // looking at each folder is cheap here
bool os_fast_cores() { return false; }                                                   // gpuhost.cpp
#endif
