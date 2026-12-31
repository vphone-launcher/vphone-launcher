#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <psapi.h>
#include "os.h"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>
#ifdef IOSNATIVE                                                                                  // with the engine: its own table of open files (src/windows/posix)
extern "C" void *posix_handle(int fd); extern bool (*posix_reachable)(uint64_t, uint64_t); extern void (*posix_gone)(int); extern bool (*posix_halted)(int); static bool halted(int); static const bool g_joined = (posix_reachable = os_reachable, posix_gone = os_process_gone, posix_halted = halted, true);
#else
#include <io.h>
static void *posix_handle(int fd) { return (void *)_get_osfhandle(fd); }
#endif
using u8 = uint8_t; using u32 = uint32_t; using u64 = uint64_t; using a32 = std::atomic<u32>;

// ---- waiting -------------------------------------------------------------------------------------------------------------
// Windows' own compare-and-wait works inside one process only. Here is a list of waiters in memory that all programs of a phone share, and one event for each waiting thread. The first program makes them; the others inherit
// the handles, so a handle's number means the same event in all of them: every program has to be started by CreateProcess with inherited handles and this one's environment. Measured: docs/WINDOWS.md.
// Whether a thread was woken stands in its slot; the event only makes it look. So a wake is not lost with a program that is killed before it sets the event, and an event that comes late does no harm.
enum : u32 { IDLE, QUEUED, WOKEN };
struct Slot { a32 pid; u32 next, prev, space; u64 key; a32 state, waker; };                // pid: whose it is, 0: nobody's. space: 0, or the process inside which the address has its meaning
struct alignas(64) Bucket { a32 lock, waiters; u32 head, tail; };                         // lock: the process that holds it
constexpr u32 kSlots = 8192, kBuckets = 1024;
struct Table { u32 magic; a32 turn; HANDLE ev[kSlots]; Slot s[kSlots]; Bucket b[kBuckets]; };   // slot 0 is nobody's: 0 ends a list
constexpr u64 kTable = 0x4ff000000000; static_assert(sizeof(HANDLE) == 8);
#define T ((Table *)kTable)
[[noreturn]] static void stop(const char *what) { fprintf(stderr, "iosrun: %s (Windows error %lu)\n", what, GetLastError()); fflush(stderr); TerminateProcess(GetCurrentProcess(), 70); __builtin_unreachable(); }
static const u32 g_pid = [] {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE}; char b[32]; const DWORD n = GetEnvironmentVariableA("IOSRUN_WAITERS", b, sizeof b); HANDLE h = n && n < sizeof b ? (HANDLE)strtoull(b, nullptr, 16) : nullptr;
    if (!h && !(h = CreateFileMappingA(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(Table), nullptr))) stop("no memory for the list of waiters");
    if (MapViewOfFileEx(h, FILE_MAP_WRITE, 0, 0, 0, (void *)kTable) != (void *)kTable) stop("cannot place the list of waiters");
    if (!n) { for (u32 i = 1; i < kSlots; i++) if (!(T->ev[i] = CreateEventA(&sa, FALSE, FALSE, nullptr))) stop("no events"); T->magic = 0x73746977; snprintf(b, sizeof b, "%llx", (unsigned long long)h); SetEnvironmentVariableA("IOSRUN_WAITERS", b); }
    if (T->magic != 0x73746977) stop("the list of waiters was not handed down"); return (u32)GetCurrentProcessId(); }();

static bool alive(u32 pid) { HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid); if (!h) return GetLastError() != ERROR_INVALID_PARAMETER; const bool r = WaitForSingleObject(h, 0) != WAIT_OBJECT_0; CloseHandle(h); return r; }
static u32 number(u64 key, u32 space) { return ((key >> 2 ^ (u64)space << 40) * 0x9E3779B97F4A7C15ull) >> 54; } static_assert(kBuckets == 1 << 10);
static void unlink(Bucket &b, u32 i) { Slot &s = T->s[i]; (s.prev ? T->s[s.prev].next : b.head) = s.next; (s.next ? T->s[s.next].prev : b.tail) = s.prev; b.waiters--; }
static void append(Bucket &b, u32 i) { Slot &s = T->s[i]; s.next = 0; s.prev = b.tail; (b.tail ? T->s[b.tail].next : b.head) = i; b.tail = i; }
// A program ended while it changed this list: made anew out of the slots.
static void rebuild(Bucket &b) { b.head = b.tail = 0; u32 n = 0; for (u32 i = 1; i < kSlots; i++) { Slot &s = T->s[i]; if (s.state == QUEUED && &T->b[number(s.key, s.space)] == &b) { append(b, i); n++; } } b.waiters = n; }
static void enter(Bucket &b) {
    for (u32 i = 1;; i++) { u32 was = 0; if (b.lock.compare_exchange_weak(was, g_pid)) return; if (i < 100) { YieldProcessor(); continue; } SwitchToThread();
        if (i % 4096 == 0 && was && was != g_pid && !alive(was) && b.lock.compare_exchange_strong(was, g_pid)) { rebuild(b); return; } }
}
static void leave(Bucket &b) { b.lock.store(0, std::memory_order_release); }

static struct Mine {                                                                       // this thread's slot, and a clock that is finer than the 15 ms of Windows' own limits
    u32 i = 0; HANDLE timer = nullptr;
    u32 get() { if (i) return i; for (u32 k = 0; k < kSlots * 2; k++) { const u32 n = T->turn++ % (kSlots - 1) + 1; u32 z = 0; if (T->s[n].pid.compare_exchange_strong(z, g_pid)) { T->s[n].state = IDLE; ResetEvent(T->ev[n]); return i = n; } } stop("more threads wait than there are events"); }
    ~Mine() { if (i) T->s[i].pid = 0; if (timer) CloseHandle(timer); i = 0; timer = nullptr; }
} thread_local t_me;

static long long left_ns(const timespec *end) { timespec n; clock_gettime(CLOCK_MONOTONIC, &n); return (end->tv_sec - n.tv_sec) * 1000000000ll + (end->tv_nsec - n.tv_nsec); }
static bool sleep_until(HANDLE ev, const timespec *end) {                                 // or for less. False: a signal came (src/windows/posix/process.cpp)
    if (!end) return WaitForSingleObjectEx(ev, INFINITE, TRUE) != WAIT_IO_COMPLETION; const long long ns = left_ns(end); if (ns <= 0) return true;
    if (ns >= 100000000) { const long long ms = ns / 1000000; return WaitForSingleObjectEx(ev, ms > 1000000000 ? 1000000000 : (DWORD)ms, TRUE) != WAIT_IO_COMPLETION; }   // what is left of it: the fine clock, next time round
    if (!t_me.timer && !(t_me.timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS))) stop("no timer");
    LARGE_INTEGER d; d.QuadPart = -((ns + 99) / 100); SetWaitableTimer(t_me.timer, &d, 0, nullptr, nullptr, FALSE); HANDLE h[2] = {ev, t_me.timer}; return WaitForMultipleObjectsEx(2, h, FALSE, INFINITE, TRUE) != WAIT_IO_COMPLETION;
}
long os_wait(void *w, u32 v, const timespec *end, bool shared) {
    auto &word = *(a32 *)w; for (int i = 0; i < 100; i++) { if (word.load(std::memory_order_acquire) != v) { errno = EAGAIN; return -1; } YieldProcessor(); }   // some 4 us: as long as falling asleep and being woken takes
    const u32 me = t_me.get(), space = shared ? 0 : g_pid; Slot &s = T->s[me]; Bucket &b = T->b[number((u64)w, space)];
    enter(b); b.waiters++; if (word.load() != v) { b.waiters--; leave(b); errno = EAGAIN; return -1; }     // counted before the value is read; who wakes writes the value before it looks at the count
    s.key = (u64)w; s.space = space; append(b, me); s.state = QUEUED; leave(b);
    for (;;) { if (s.state == WOKEN) break; const bool quiet = sleep_until(T->ev[me], end); if (s.state == WOKEN) break; if (quiet && (!end || left_ns(end) > 0)) continue;
        enter(b); if (s.state == WOKEN) { leave(b); break; } unlink(b, me); s.state = IDLE; leave(b); errno = quiet ? ETIMEDOUT : EINTR; return -1; }
    s.state = IDLE; return 0;
}
long os_wake(void *w, int n, bool shared) {
    const u32 space = shared ? 0 : g_pid; Bucket &b = T->b[number((u64)w, space)]; std::atomic_thread_fence(std::memory_order_seq_cst); if (!b.waiters.load()) return 0;
    long all = 0; for (u32 to[64], k;;) { k = 0; enter(b); for (u32 i = b.head, next; i && k < 64 && all + (long)k < n; i = next) { Slot &s = T->s[i]; next = s.next; if (s.key != (u64)w || s.space != space) continue; unlink(b, i); s.waker = g_pid; s.state = WOKEN; to[k++] = i; }
        leave(b); for (u32 i = 0; i < k; i++) SetEvent(T->ev[to[i]]); all += k; if (k < 64) return all; }
}
void os_process_gone(int p) {
    const u32 pid = p; for (u32 i = 0; i < kBuckets; i++) { Bucket &b = T->b[i]; u32 was = pid; if (b.lock.compare_exchange_strong(was, g_pid)) { rebuild(b); leave(b); } }
    for (u32 i = 1; i < kSlots; i++) { Slot &s = T->s[i]; if (s.waker == pid && s.state == WOKEN) SetEvent(T->ev[i]);                        // perhaps it could not say so itself any more
        if (s.pid != pid) continue; if (s.state == QUEUED) { Bucket &b = T->b[number(s.key, s.space)]; enter(b); if (s.state == QUEUED) { unlink(b, i); s.state = IDLE; } leave(b); } s.pid = 0; }
}

// A program has just been halted, wherever it was. False: it holds a part of this list, so it has to go on a little. Whom it was about to wake is woken here.
static bool halted(int p) {
    const u32 pid = p; for (u32 i = 0; i < kBuckets; i++) if (T->b[i].lock == pid) return false;
    for (u32 i = 1; i < kSlots; i++) if (Slot &s = T->s[i]; s.waker == pid && s.state == WOKEN) SetEvent(T->ev[i]); return true;
}

// ---- the lock --------------------------------------------------------------------------------------------------------------
static_assert(sizeof(a32) == 4);
static a32 &word(OsLock *l) { return *(a32 *)&l->v; }                                     // process numbers are multiples of 4, so 1 is free to say that others wait
void os_lock_init(OsLock *l) { word(l) = 0; }
bool os_trylock(OsLock *l) { u32 z = 0; return word(l).compare_exchange_strong(z, g_pid); }
void os_lock(OsLock *l) {
    if (os_trylock(l)) return; auto &w = word(l);
    for (;;) { u32 c = w.load(); if (!c) { if (w.compare_exchange_strong(c, g_pid | 1)) return; continue; } if (!(c & 1)) { if (!w.compare_exchange_strong(c, c | 1)) continue; c |= 1; }
        timespec t; clock_gettime(CLOCK_MONOTONIC, &t); t.tv_nsec += 20000000; if (t.tv_nsec >= 1000000000) { t.tv_nsec -= 1000000000; t.tv_sec++; }
        if (os_wait(&w, c, &t) && errno == ETIMEDOUT && (c & ~1u) != g_pid && !alive(c & ~1u) && w.compare_exchange_strong(c, g_pid | 1)) return; }
}
void os_unlock(OsLock *l) { if (word(l).exchange(0) & 1) os_wake(l, 1); }

void os_stack_back() {}                                                                    // Windows keeps what a stack has used

// ---- memory --------------------------------------------------------------------------------------------------------------------
// All addresses of the iPhone's programs are held from the start as a "placeholder", which Windows lets us cut and fill in pieces of 4K. What lies where stands in g_ents: a stretch with one protection. A stretch belongs to a
// piece of ordinary memory or to a view of a file or of the shared region. Ordinary memory can be cut; a view cannot: around a hole it is placed again. Between taking away and placing again there is nothing at the
// address for a moment: who looks there meanwhile lands in on_fault, which waits for the lock and lets it look again. Windows counts memory when it is promised, so ordinary memory is promised at the first touch, in chunks.
constexpr u64 K4 = 4096, kChunk = 65536, kLow = 0x100000000, kHigh = 0x1000000000;
enum Kind : u8 { EMPTY, PRIVATE, SHARED };
struct Section { HANDLE h; ~Section() { CloseHandle(h); } };
struct View { u64 at, len, off; std::shared_ptr<Section> sec; bool copy; };                  // len: as far as the file goes. copy: writes stay ours (Windows copies the page), else they go to the section
struct Ent { u64 end; u8 prot; Kind kind; bool wrote; u64 off; std::shared_ptr<View> v; };   // wrote: it could be written at some time. v: null for ordinary memory
using Ents = std::map<u64, Ent>; static Ents &g_ents = *new Ents; static SRWLOCK g_mem = SRWLOCK_INIT; static thread_local bool t_busy;
static struct { u64 at = 0, size = 0; HANDLE h = nullptr; } g_region;
struct Change { Change() { AcquireSRWLockExclusive(&g_mem); t_busy = true; } ~Change() { t_busy = false; ReleaseSRWLockExclusive(&g_mem); } };
struct Look { Look() { AcquireSRWLockShared(&g_mem); t_busy = true; } ~Look() { t_busy = false; ReleaseSRWLockShared(&g_mem); } };
static decltype(&VirtualAlloc2) VA2; static decltype(&MapViewOfFile3) MV3; static decltype(&UnmapViewOfFile2) UV2;
static u64 up(u64 v) { return (v + K4 - 1) & ~(K4 - 1); }
static bool fail(int e) { errno = e; return false; }
static DWORD page(const Ent &e) { return !e.prot ? PAGE_NOACCESS : !(e.prot & 2) ? PAGE_READONLY : e.v && e.v->copy ? PAGE_WRITECOPY : PAGE_READWRITE; }
static Ents::iterator at_or_after(u64 a) { auto i = g_ents.upper_bound(a); if (i != g_ents.begin()) if (auto j = std::prev(i); j->second.end > a) return j; return i; }
// Windows would count all of a copied view as promised (250 MB of the library cache in each program). So its pages are only to be read at first, and a chunk that somebody writes to becomes his own
static bool copied(const Ent &e) { return e.v && e.v->copy && e.prot & 2; }
static bool may_write(u64 a, u64 end) { for (u64 p = a; p < end;) { MEMORY_BASIC_INFORMATION m; if (!VirtualQuery((void *)p, &m, sizeof m) || m.State != MEM_COMMIT) return false; const u64 to = std::min(p + m.RegionSize, end); DWORD old; if (!(m.Protect & (PAGE_READWRITE | PAGE_WRITECOPY)) && !VirtualProtect((void *)p, to - p, PAGE_WRITECOPY, &old)) return false; p = to; } return true; }
static bool promise(u64 a, u64 end, DWORD p) {
    if (VirtualAlloc((void *)a, end - a, MEM_COMMIT, p)) return true; const DWORD e = GetLastError(); static std::atomic<int> said; if (said++ < 3) { char b[160]; const int n = snprintf(b, sizeof b, "iosrun: process %lu: Windows gives no memory at %llx (%llu KB): error %lu\n", GetCurrentProcessId(), (unsigned long long)a, (unsigned long long)(end - a) >> 10, e); DWORD k; WriteFile(GetStdHandle(STD_ERROR_HANDLE), b, n, &k, nullptr); } SetLastError(e); return false;
}

// The region is mapped in pieces, each when it is first needed: Windows charges a program 2 MB for every GB of a view, whether it is used or not
static constexpr u64 kPiece = 64 << 20; static std::atomic<bool> g_have[1024]; static SRWLOCK g_piecing = SRWLOCK_INIT;
static bool in_region(u64 a) { return g_region.at && a - g_region.at < g_region.size; }
static bool pieces(u64 a, u64 end) {
    for (u64 i = (a - g_region.at) / kPiece; g_region.at + i * kPiece < end; i++) { if (g_have[i].load(std::memory_order_acquire)) continue; AcquireSRWLockExclusive(&g_piecing); bool ok = g_have[i]; if (!ok) { const u64 at = g_region.at + i * kPiece; VirtualFree((void *)at, kPiece, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);      // cuts it off, unless it stands alone already
            ok = MV3(g_region.h, GetCurrentProcess(), (void *)at, i * kPiece, kPiece, MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0); if (ok) g_have[i].store(true, std::memory_order_release); } ReleaseSRWLockExclusive(&g_piecing); if (!ok) return false; } return true;
}
static bool region_promise(u64 a, u64 end) { if (!pieces(a, end)) return false; while (a < end) { const u64 to = std::min(end, (a / kPiece + 1) * kPiece); if (!promise(a, to, PAGE_READWRITE)) return false; a = to; } return true; }
static bool other_view(u64 a);
static LONG CALLBACK on_fault(EXCEPTION_POINTERS *x) {
    const auto &r = *x->ExceptionRecord; if (r.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r.NumberParameters < 2 || t_busy) return EXCEPTION_CONTINUE_SEARCH;
    const u64 a = r.ExceptionInformation[1]; const bool write = r.ExceptionInformation[0] == 1;
    if (in_region(a)) { const DWORD e = GetLastError(); const u64 c = a & ~(kChunk - 1); const bool ok = region_promise(c, c + kChunk); SetLastError(e); return ok ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH; }
    const DWORD e = GetLastError(); bool again = other_view(a);
    { Look l; auto i = at_or_after(a); if (i != g_ents.end() && i->first <= a && (write ? i->second.prot & 2 : i->second.prot)) {
        if (!i->second.v) again = promise(std::max(i->first, a & ~(kChunk - 1)), std::min(i->second.end, (a & ~(kChunk - 1)) + kChunk), page(i->second));
        else if (write && copied(i->second)) again = may_write(std::max(i->first, a & ~(kChunk - 1)), std::min(i->second.end, (a & ~(kChunk - 1)) + kChunk));
        else { MEMORY_BASIC_INFORMATION m; const u64 c = a & ~(kChunk - 1); const bool seen = VirtualQuery((void *)a, &m, sizeof m); if (seen && m.State == MEM_RESERVE) again = promise(std::max(i->first, c), std::min(i->second.end, c + kChunk), page(i->second)); else again = seen && m.State == MEM_COMMIT && m.Protect & (write ? PAGE_READWRITE | PAGE_WRITECOPY : PAGE_READWRITE | PAGE_WRITECOPY | PAGE_READONLY); } } }   // it was being changed just now
    SetLastError(e); return again ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}
static const bool g_held = [] {
    HMODULE k = GetModuleHandleA("kernelbase.dll"); VA2 = (decltype(VA2))(void *)GetProcAddress(k, "VirtualAlloc2"); MV3 = (decltype(MV3))(void *)GetProcAddress(k, "MapViewOfFile3"); UV2 = (decltype(UV2))(void *)GetProcAddress(k, "UnmapViewOfFile2");
    if (!VA2 || !MV3 || !UV2) stop("this Windows is too old"); if (!VA2(nullptr, (void *)kLow, kHigh - kLow, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0)) stop("the addresses of the iPhone's programs are not free");
    AddVectoredExceptionHandler(1, on_fault); return true; }();

// Two stretches where one was, so that a change can begin or end at a
static void split(u64 a) { auto i = at_or_after(a); if (i == g_ents.end() || i->first >= a) return; Ent n = i->second; n.off += a - i->first; i->second.end = a; g_ents.emplace(a, std::move(n)); }
// The held, empty range a..end becomes one placeholder of just that size, whatever pieces it was in
static bool one_hole(u64 a, u64 end) {
    int n = 0; for (u64 p = a; p < end; n++) { MEMORY_BASIC_INFORMATION m; if (!VirtualQuery((void *)p, &m, sizeof m) || m.State != MEM_RESERVE) return false; const u64 lo = (u64)m.AllocationBase, hi = p + m.RegionSize, to = std::min(hi, end);
        if ((lo < p || hi > to) && !VirtualFree((void *)p, to - p, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) return false; p = to; }
    return n < 2 || VirtualFree((void *)a, end - a, MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS);
}
static bool put_view(const std::shared_ptr<View> &v) {                                          // with all rights; the stretches' own follow
    if (!one_hole(v->at, up(v->at + v->len))) return false; for (DWORD p : {v->copy ? PAGE_READONLY : PAGE_READWRITE, PAGE_READONLY}) if (MV3(v->sec->h, GetCurrentProcess(), (void *)v->at, v->off, v->len, MEM_REPLACE_PLACEHOLDER, p, nullptr, 0)) return true; return false;
}
static bool guard(u64 a, const Ent &e) {                                                       // the stretch's protection; memory that is not promised yet gets it when it is
    for (u64 p = a; p < e.end;) { MEMORY_BASIC_INFORMATION m; if (!VirtualQuery((void *)p, &m, sizeof m)) return false; const u64 to = std::min(p + m.RegionSize, e.end); DWORD old; if (m.State == MEM_COMMIT && !(copied(e) && m.Protect & (PAGE_READWRITE | PAGE_WRITECOPY)) && !VirtualProtect((void *)p, to - p, copied(e) ? PAGE_READONLY : page(e), &old)) return false; p = to; } return true;
}
// Places v's part a..end again, as it is now. Pages of ours that were written go into a section of their own first: so everything is there from the first moment.
struct Again { std::shared_ptr<View> v; };
static bool written(const View &v, u64 a, u64 end, std::vector<Again> &out) {
    auto part = [&](u64 lo, u64 hi, bool own) { const u64 len = std::min(hi, v.at + v.len) - lo;
        if (!own) { out.push_back({std::make_shared<View>(View{lo, len, v.off + (lo - v.at), v.sec, v.copy})}); return true; }
        HANDLE h = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, (hi - lo) >> 32, (DWORD)(hi - lo), nullptr); void *to = h ? MapViewOfFile(h, FILE_MAP_WRITE, 0, 0, 0) : nullptr; if (!to) { if (h) CloseHandle(h); return false; }
        memcpy(to, (void *)lo, hi - lo); UnmapViewOfFile(to); out.push_back({std::make_shared<View>(View{lo, hi - lo, 0, std::make_shared<Section>(h), false})}); return true; };
    if (!v.copy) return part(a, end, false); bool any = false; for (auto i = at_or_after(a); i != g_ents.end() && i->first < end; ++i) any |= i->second.wrote; if (!any) return part(a, end, false);
    const u64 lo64 = (v.off + (a - v.at)) & ~(kChunk - 1), skip = v.off + (a - v.at) - lo64; const u64 bytes = std::min(end, v.at + v.len) - a; auto *was = (const char *)MapViewOfFile(v.sec->h, FILE_MAP_READ, lo64 >> 32, (DWORD)lo64, skip + bytes); if (!was) return part(a, end, true);
    bool ok = true, own = false; u64 from = a; for (u64 p = a; ok && p < end;) { const u64 to = std::min(end, (p & ~(kChunk - 1)) + kChunk); const bool w = memcmp((void *)p, was + skip + (p - a), up(std::min(to, a + bytes)) - p); if (p == a) own = w; else if (w != own) { ok = part(from, p, own); from = p; own = w; } p = to; }
    if (ok) ok = part(from, end, own); UnmapViewOfFile(was); return ok;
}
// Takes away what lies in a..end; its place stays held
static bool clear(u64 a, u64 end) {
    split(a); split(end); for (auto i = at_or_after(a); i != g_ents.end() && i->first < end;) {
        if (!i->second.v) { if (!VirtualFree((void *)i->first, i->second.end - i->first, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) return fail(EINVAL); i = g_ents.erase(i); continue; }
        const std::shared_ptr<View> v = i->second.v; const u64 vend = up(v->at + v->len), lo = std::max(a, v->at), hi = std::min(end, vend); std::vector<Again> back;
        for (auto [p, q] : {std::pair{v->at, lo}, {hi, vend}}) if (p < q) { DWORD old; if (v->copy) for (auto j = at_or_after(p); j != g_ents.end() && j->first < q; ++j) VirtualProtect((void *)j->first, j->second.end - j->first, PAGE_READONLY, &old);   // nobody writes any more: who does, waits
            if (!written(*v, p, q, back)) { for (auto j = at_or_after(v->at); j != g_ents.end() && j->first < vend; ++j) guard(j->first, j->second); return fail(ENOMEM); } }
        if (!UV2(GetCurrentProcess(), (void *)v->at, MEM_PRESERVE_PLACEHOLDER)) return fail(EINVAL);
        for (i = at_or_after(lo); i != g_ents.end() && i->first < hi;) i = g_ents.erase(i);
        for (auto &b : back) { const u64 p = b.v->at, q = up(p + b.v->len); split(p); split(q); if (!put_view(b.v)) stop("cannot place a piece of memory again"); for (auto j = at_or_after(p); j != g_ents.end() && j->first < q; ++j) { j->second.v = b.v; if (!guard(j->first, j->second)) stop("cannot protect a piece of memory again"); } }
        i = at_or_after(hi); }
    return true;
}
static bool ready(u64 at, u64 size, int flags) {                                              // at..at+size is an empty hole of that size
    if (!size || at % K4 || at + size < at) return fail(EINVAL); const u64 end = at + size; if (!(flags & kOver)) { auto i = at_or_after(at); if (i != g_ents.end() && i->first < end) return fail(EEXIST); }
    if (!clear(at, end)) return false; return one_hole(at, end) || fail(at < kLow || end > kHigh ? EEXIST : ENOMEM);
}
static bool empty(u64 at, u64 end, int prot, Kind k) {                                        // into a hole of that size
    if (!VA2(nullptr, (void *)at, end - at, MEM_RESERVE | MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0)) return fail(ENOMEM); g_ents[at] = {end, (u8)prot, k, true, 0, nullptr}; if (prot && end - at <= kChunk) promise(at, end, page(g_ents[at])); return true;
}
static bool view(u64 at, u64 end, int prot, HANDLE sec, u64 off, u64 len, bool own) {
    auto v = std::make_shared<View>(View{at, len, off, std::make_shared<Section>(sec), own}); const u64 to = up(at + len); if (!put_view(v)) return fail(ENOMEM);
    Ent &e = g_ents[at] = {to, (u8)prot, own ? PRIVATE : SHARED, (prot & 2) != 0, off, v}; if (!guard(at, e)) { UV2(GetCurrentProcess(), (void *)at, MEM_PRESERVE_PLACEHOLDER); g_ents.erase(at); return fail(EACCES); }
    return to >= end || empty(to, end, prot, own ? PRIVATE : SHARED);                         // past the file's end
}
bool os_map(u64 at, u64 size, int prot, int flags) { Change c; size = up(size); return ready(at, size, flags) && empty(at, at + size, prot, flags & kSharedMap ? SHARED : EMPTY); }
bool os_map_file(u64 at, u64 size, int prot, int fd, u64 off, int flags) {
    const HANDLE f = posix_handle(fd); LARGE_INTEGER z; if (f == INVALID_HANDLE_VALUE) return fail(EBADF); if (off % K4) return fail(EINVAL); if (!GetFileSizeEx(f, &z)) return fail(ENODEV); size = up(size); const bool own = !(flags & kSharedMap); HANDLE s = nullptr;
    const u64 len = off < (u64)z.QuadPart ? std::min<u64>(size, z.QuadPart - off) : 0;
    if (len) { if (own) s = CreateFileMappingA(f, nullptr, PAGE_WRITECOPY, 0, 0, nullptr); else { s = CreateFileMappingA(f, nullptr, PAGE_READWRITE, 0, 0, nullptr); if (!s && !(prot & 2)) s = CreateFileMappingA(f, nullptr, PAGE_READONLY, 0, 0, nullptr); } if (!s) return fail(EACCES); }
    Change c; if (!ready(at, size, flags)) { const int e = errno; if (s) CloseHandle(s); return fail(e); } return len ? view(at, at + size, prot, s, off, len, own) : empty(at, at + size, prot, own ? PRIVATE : SHARED);
}
bool os_map_region(u64 at, u64 size, int prot, u64 off, bool own) {
    size = up(size); if (off % K4 || off + size > g_region.size) return fail(EINVAL); if ((own || size < 4 << 20) && !region_promise(g_region.at + off, g_region.at + off + size)) return fail(ENOMEM);   // a page has to be there before it is copied
    // The pages of a large block come when they are touched (on_fault): Safari shares 512 MB for the code of each web page, of which it uses little. One that somebody else brings may be written here even where `prot` forbids it.
    HANDLE s; if (!DuplicateHandle(GetCurrentProcess(), g_region.h, GetCurrentProcess(), &s, 0, FALSE, DUPLICATE_SAME_ACCESS)) return fail(EMFILE); Change c; if (!ready(at, size, kOver)) { const int e = errno; CloseHandle(s); return fail(e); } return view(at, at + size, prot, s, off, size, own);
}
u64 os_map_any(u64 size, u64 align, int prot) {
    size = up(size); MEM_ADDRESS_REQUIREMENTS r{(void *)0x10000000000, nullptr, align > kChunk ? align : 0}; MEM_EXTENDED_PARAMETER x{}; x.Type = MemExtendedParameterAddressRequirements; x.Pointer = &r; const u64 held = (size + kChunk - 1) & ~(kChunk - 1);
    Change c; const u64 at = (u64)VA2(nullptr, nullptr, held, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, &x, 1); if (!at) { errno = ENOMEM; return 0; } return one_hole(at, at + size) && empty(at, at + size, prot, EMPTY) ? at : 0;
}
bool os_unmap(u64 at, u64 size) { if (at % K4 || !size) return fail(EINVAL); Change c; return clear(at, at + up(size)); }
bool os_protect(u64 at, u64 size, int prot) {
    if (at % K4) return fail(EINVAL); if (!size) return true; const u64 end = at + up(size); Change c; split(at); split(end); u64 p = at;
    for (auto i = at_or_after(at); i != g_ents.end() && i->first == p && p < end; ++i) { Ent n = i->second; n.prot = prot; n.wrote |= (prot & 2) != 0; if (!guard(i->first, n)) { guard(i->first, i->second); return fail(EACCES); } i->second = n; p = n.end; }
    return p >= end || fail(ENOMEM);
}
void os_unneeded(u64, u64) {}                                                                     // it may be lost, it need not
bool os_zero(u64 at, u64 size) {
    const u64 end = at + up(size); u64 p = at; std::vector<std::pair<u64, u64>> hand; { Change c; for (auto i = at_or_after(at); i != g_ents.end() && p < end && i->first <= p; ++i) { const u64 to = std::min(end, i->second.end); if (i->second.v) for (u64 q = p, n; q < to; q = n) { MEMORY_BASIC_INFORMATION m; n = VirtualQuery((void *)q, &m, sizeof m) ? std::min(to, q + m.RegionSize) : to; if (m.State != MEM_RESERVE) hand.push_back({q, n}); } else VirtualFree((void *)p, to - p, MEM_DECOMMIT); p = to; } }
    for (auto [a, b] : hand) for (u64 q = a; q < b; q += K4) { const char *c = (const char *)q; if (*c || memcmp(c, c + 1, K4 - 1)) memset((void *)q, 0, K4); } return p >= end || fail(ENOMEM);
}
std::string os_maps() {
    if (t_busy) return {};                                                       // this thread ended in the middle of changing them
    std::vector<std::pair<std::wstring, char>> disks; for (wchar_t d[3] = L"A:"; d[0] <= 'Z'; d[0]++) { wchar_t to[512]; if (QueryDosDeviceW(d, to, 512)) disks.push_back({std::wstring(to) + L'\\', (char)(d[0] | 32)}); }
    std::string o; Look l; for (auto &[at, e] : g_ents) {
        char b[80]; snprintf(b, sizeof b, "%llx-%llx %c%cxp %llx 00:00 0", (unsigned long long)at, (unsigned long long)e.end, e.prot ? 'r' : '-', e.prot & 2 ? 'w' : '-', (unsigned long long)e.off); o += b;
        if (wchar_t w[1024]; const DWORD n = e.v ? GetMappedFileNameW(GetCurrentProcess(), (void *)at, w, 1024) : 0) for (auto &[from, to] : disks) if (!wcsncmp(w, from.c_str(), from.size())) { char u[4096]; const int k = WideCharToMultiByte(CP_UTF8, 0, w + from.size(), n - (DWORD)from.size(), u, sizeof u, nullptr, nullptr); for (int i = 0; i < k; i++) if (u[i] == '\\') u[i] = '/'; o += std::string(" /") + to + "/" + std::string(u, k); break; }
        o += '\n'; } return o; }
bool os_piece(u64 a, OsPiece &o) {
    Look l; auto i = at_or_after(a); if (i == g_ents.end() || i->first >= 1ull << 40) return false; const Ent &e = i->second; auto joins = [&](const Ent &x, u64 xat, const Ent &y, u64 yat) { return x.end == yat && x.prot == y.prot && x.kind == y.kind && (x.kind == EMPTY || y.off == x.off + (yat - xat)); };
    auto lo = i, hi = i; while (lo != g_ents.begin() && joins(std::prev(lo)->second, std::prev(lo)->first, lo->second, lo->first)) --lo; for (auto n = std::next(hi); n != g_ents.end() && joins(hi->second, hi->first, n->second, n->first); ++n) hi = n;
    o = {lo->first, hi->second.end - lo->first, e.kind == EMPTY ? 0 : lo->second.off, e.prot & 2 ? 3u : e.prot, e.kind == SHARED}; return true;
}
long os_peek(void *to, u64 from, size_t n) {
    if (from + n < from || !os_reachable((u64)to, n)) { errno = EFAULT; return -1; } size_t k = 0; auto read = [&](u64 z) { SIZE_T got = 0; ReadProcessMemory(GetCurrentProcess(), (void *)(from + k), (char *)to + k, z, &got); k += got; return got == z; };
    auto some = [&](u64 z) { for (const u64 stop = k + z; k < stop;) { MEMORY_BASIC_INFORMATION m; if (!VirtualQuery((void *)(from + k), &m, sizeof m)) return false; const u64 c = std::min<u64>(stop - k, (u64)m.BaseAddress + m.RegionSize - (from + k)); if (m.State == MEM_RESERVE) memset((char *)to + k, 0, c), k += c; else if (!read(c)) return false; } return true; };   // not promised yet: empty
    if (in_region(from)) { if (pieces(from, std::min(from + n, g_region.at + g_region.size))) some(n); } else { Look l; auto i = at_or_after(from); if ((from < kLow || from >= kHigh) && (i == g_ents.end() || i->first > from)) read(n); else for (; k < n && i != g_ents.end() && i->first <= from + k && i->second.prot; ++i) if (!some(std::min<u64>(n - k, i->second.end - (from + k)))) break; }
    if (!k && n) { errno = EFAULT; return -1; } return k;
}
bool os_reachable(u64 at, u64 size) {
    if (!size) return true; if (at + size < at) return false; auto fill = [](u64 p, u64 end, DWORD prot) { while (p < end) { MEMORY_BASIC_INFORMATION m; if (!VirtualQuery((void *)p, &m, sizeof m)) return false; const u64 to = std::min(end, p + m.RegionSize); if (m.State == MEM_RESERVE && !promise(p, to, prot)) return false; p = to; } return true; };
    if (in_region(at)) { const u64 a = at & ~(K4 - 1), end = std::min(up(at + size), g_region.at + g_region.size); return pieces(a, end) && fill(a, end, PAGE_READWRITE); }
    Look l; u64 p = at & ~(K4 - 1); const u64 end = up(at + size); auto i = at_or_after(p); if ((p < kLow || p >= kHigh) && (i == g_ents.end() || i->first > p)) return true;   // our own
    for (; p < end && i != g_ents.end() && i->first <= p && i->second.prot; ++i) { const u64 to = std::min(end, i->second.end); if (copied(i->second) ? !may_write(p, to) : !fill(p, to, page(i->second))) return false; p = to; } return p >= end;
}

static std::string region_name(const char *path) { std::string n = "Local\\iosrun"; for (const char *c = path; *c; c++) n += *c == '/' || *c == '\\' || *c == ':' ? '-' : *c; return n; }
bool os_region_open(const char *path, u64 at, u64 size, bool join) {
    const std::string n = region_name(path); HANDLE h = join ? OpenFileMappingA(FILE_MAP_WRITE | FILE_MAP_READ | SECTION_QUERY, FALSE, n.c_str()) : CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_RESERVE, size >> 32, (DWORD)size, n.c_str());
    if (!h) return fail(join ? ENOENT : ENOMEM); if (!join && GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(h); return fail(EEXIST); }
    if (at % kPiece || size % kPiece || size / kPiece > std::size(g_have)) { CloseHandle(h); return fail(EINVAL); } if (!VA2(GetCurrentProcess(), (void *)at, size, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0)) { CloseHandle(h); return fail(EEXIST); } g_region = {at, size, h}; return true;
}
// Windows cannot take back pages of a section that is in use: emptied, they stay with the region, which uses them again.
void os_region_return(u64 at, u64 size) { if (!pieces(at, at + size)) return; for (u64 p = at, end = at + size; p < end;) { MEMORY_BASIC_INFORMATION m; if (!VirtualQuery((void *)p, &m, sizeof m)) return; const u64 to = std::min(end, p + m.RegionSize); if (m.State == MEM_COMMIT) memset((void *)p, 0, to - p); p = to; } }
static bool g_views;                                                                              // the GPU library maps parts of the region at places of its own
int os_region_file(const char *) { g_views = true; pieces(g_region.at, g_region.at + g_region.size); return (int)(intptr_t)g_region.h; }
static bool other_view(u64 a) { MEMORY_BASIC_INFORMATION m; const u64 c = a & ~(K4 - 1); return g_views && VirtualQuery((void *)c, &m, sizeof m) && m.State == MEM_RESERVE && m.Type == MEM_MAPPED && promise(c, c + K4, m.AllocationProtect); }
extern const double os_budget = 3;                 // each program costs Windows several MB more, which os_used does not see
uint64_t os_used(int pid) {   // Windows before 11 does not tell what is a program's own in RAM: then half of what it was promised
    extern u32 posix_win(int); const HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, posix_win(pid)); if (!h) return 0;
    struct { PROCESS_MEMORY_COUNTERS_EX x; SIZE_T own; ULONG64 shared; } m{}; u64 r = 0; if (GetProcessMemoryInfo(h, (PROCESS_MEMORY_COUNTERS *)&m, sizeof m)) r = m.own; else if (GetProcessMemoryInfo(h, (PROCESS_MEMORY_COUNTERS *)&m, sizeof m.x)) r = m.x.PrivateUsage / 2;
    CloseHandle(h); return r; }
bool os_fast_cores() {
    ULONG n = 0; GetSystemCpuSetInformation(nullptr, 0, &n, GetCurrentProcess(), 0); std::vector<char> b(n); if (!n || !GetSystemCpuSetInformation((SYSTEM_CPU_SET_INFORMATION *)b.data(), n, &n, GetCurrentProcess(), 0)) return true;
    BYTE best = 0, least = 255; std::vector<ULONG> ids; auto each = [&](auto f) { for (ULONG at = 0; at < n;) { auto *i = (SYSTEM_CPU_SET_INFORMATION *)&b[at]; if (i->Type == CpuSetInformation) f(i->CpuSet); at += i->Size; } }; each([&](auto &c) { best = std::max(best, c.EfficiencyClass); least = std::min(least, c.EfficiencyClass); }); each([&](auto &c) { if (c.EfficiencyClass == best) ids.push_back(c.Id); });
    if (best != least && ids.size() >= 4) SetProcessDefaultCpuSets(GetCurrentProcess(), ids.data(), ids.size()); return true;
}

// ---- sound: the old wave functions, whose default device follows the user's choice while it plays. The library is only read in by the program that plays
namespace { struct Fmt { WORD tag, channels; DWORD rate, bytes; WORD block, bits, more; }; struct Hdr { char *p; DWORD size, done; DWORD_PTR user; DWORD flags, loops; Hdr *next; DWORD_PTR own; };
struct Wave { HMODULE lib = LoadLibraryW(L"winmm.dll");
#define FN(n, a) UINT(WINAPI *n) a = (UINT(WINAPI *) a)(void *)GetProcAddress(lib, "waveOut" #n)
    FN(Open, (void **, UINT, const Fmt *, DWORD_PTR, DWORD_PTR, DWORD)); FN(PrepareHeader, (void *, Hdr *, UINT)); FN(UnprepareHeader, (void *, Hdr *, UINT)); FN(Write, (void *, Hdr *, UINT)); FN(Reset, (void *)); FN(Close, (void *));
#undef FN
}; const Wave &wave() { static const Wave w; return w; }
void *g_wave; HANDLE g_waveev; constexpr UINT kPieces = 5, kRoom = 4096; Hdr g_piece[kPieces]; short g_wavebuf[kPieces][kRoom]; UINT g_next; }
void os_urgent(int tid, bool on) { if (const HANDLE h = OpenThread(THREAD_SET_LIMITED_INFORMATION, FALSE, tid)) { SetThreadPriority(h, on ? THREAD_PRIORITY_HIGHEST : THREAD_PRIORITY_NORMAL); CloseHandle(h); } }
bool os_sound_open(int rate) {
    const Fmt f{1, 2, (DWORD)rate, (DWORD)rate * 4, 4, 16, 0}; if (!wave().lib) return false; if (!g_waveev) g_waveev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (wave().Open(&g_wave, (UINT)-1, &f, (DWORD_PTR)g_waveev, 0, 0x50000)) { g_wave = nullptr; return false; } g_next = 0;
    for (UINT i = 0; i < kPieces; i++) { g_piece[i] = {}; g_piece[i].p = (char *)g_wavebuf[i]; g_piece[i].size = sizeof g_wavebuf[i]; if (wave().PrepareHeader(g_wave, &g_piece[i], sizeof(Hdr))) { os_sound_close(); return false; } g_piece[i].flags |= 1; }
    return true; }
bool os_sound_write(const float *b, uint32_t n) {
    if (!g_wave || n * 2 > kRoom) return false; Hdr &h = g_piece[g_next]; for (int i = 0; !(h.flags & 1); i++) if (i == 10) return false; else WaitForSingleObject(g_waveev, 100);      // a second without a free piece: the device is gone
    short *o = g_wavebuf[g_next]; for (uint32_t i = 0; i < n * 2; i++) o[i] = (short)(std::clamp(b[i], -1.f, 1.f) * 32767); h.size = n * 4; h.flags &= ~1u; g_next = (g_next + 1) % kPieces; return !wave().Write(g_wave, &h, sizeof h); }
void os_sound_close() { if (!g_wave) return; wave().Reset(g_wave); for (auto &h : g_piece) wave().UnprepareHeader(g_wave, &h, sizeof h); wave().Close(g_wave); g_wave = nullptr; }
#endif
