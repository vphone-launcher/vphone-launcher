// Mach system calls: port operations, sending and receiving, and the messages that the kernel itself answers.
#include <sys/uio.h>
#include "ipc.h"
#include <atomic>
#include <cerrno>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <map>
#include <mutex>
#include <algorithm>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <time.h>
#include <unistd.h>
struct Hdr { u32 bits, size, remote, local, voucher; i32 id; };
extern std::atomic<int> g_handed; void files_tidy();   // proc.cpp
static u32 voucher_rpc(int id, u64 m, u32 name);
static timespec after(u64 ns) { timespec e; clock_gettime(CLOCK_MONOTONIC, &e); u64 n = e.tv_nsec + ns; e.tv_sec += n / 1000000000; e.tv_nsec = n % 1000000000; return e; }

// ---- semaphores: a count in the port ------------------------------------------------------------------------------------
static u32 sem_new(Space *s, int v) { Locked l; Port *p = port_new(K_SEM); p->seq = v; u32 n = name_make_send(s, p); port_unref(p); return n; }
static Port *sem_get(u32 n) { Locked l; Port *p = lookup(g_space, n, T_SEND); if (!p || p->kind != K_SEM) return nullptr; port_ref(p); return p; }
static void put_back(Port *p) { Locked l; port_unref(p); }
i64 sem_signal(u32 n, bool all) { Port *p = sem_get(n); if (!p) return 15; __atomic_add_fetch(&p->seq, all ? std::max(1u, __atomic_load_n(&p->waiters, 5)) : 1, 5); futex_wake(&p->seq, all ? 1 << 30 : 1); put_back(p); return 0; }
i64 sem_wait(u32 n, const timespec *rel) {
    Port *p = sem_get(n); if (!p) return 15; timespec end; if (rel) end = after(rel->tv_sec * 1000000000ull + rel->tv_nsec); i64 r = -1;
    while (r < 0) { u32 c = __atomic_load_n(&p->seq, 5); while (c) if (__atomic_compare_exchange_n(&p->seq, &c, c - 1, false, 5, 5)) { r = 0; break; } if (r == 0) break;
        if (p->dead) { r = 37; break; } __atomic_add_fetch(&p->waiters, 1, 5); long q = futex_sleep(&p->seq, 0, rel ? &end : nullptr); if (q < 0 && errno == ETIMEDOUT) r = 49; __atomic_sub_fetch(&p->waiters, 1, 5); }
    put_back(p); return r;
}

// ---- linked signals (mach_eventlink): two ports, each with a count that only grows. Signalling one counts at the other, and waiting at one ends when its own count is past the number that the
// waiter knows. iOS's sound service and the program that plays pass each piece of sound to and fro with them. Which thread belongs to a side is not checked. Answers hold the count, and the error in the top byte.
constexpr u64 kCount = (1ull << 56) - 1; void link_end(Port *p);
static Port *link_get(u32 n) { Locked l; Port *p = lookup(g_space, n, T_SEND); if (!p || p->kind != K_LINK) return nullptr; port_ref(p); return p; }
static u64 link_signal(Port *p) { Locked l; Port *q = (Port *)p->kobj2; if (!p->kobj || !q) return 37; __atomic_add_fetch(&q->seq, 1, 5); const bool heard = __atomic_load_n(&q->waiters, 5); if (heard) futex_wake(&q->seq, 1 << 30); return heard ? 0 : 48; }      // 48: nobody was waiting
u64 link_call(int nr, u64 name, u64 a, u64 b, u64 c, u64 d) {      // 496 signal(count), 497 wait(count, until, clock, option), 498 both: (count, signal's count, until, clock)
    Port *p = link_get(name); if (!p) return 15ull << 56; u64 r = 0;
    if (nr == 496) r = a ? 4 : link_signal(p); else {
        if (nr == 498) r = b ? 4 : link_signal(p); const u64 until = nr == 498 ? c : b; const bool once = (nr == 498 ? 0 : d) & 1; if (r == 48) r = 0; timespec end; if (until) { const u64 now = mach_now(); end = after(until > now ? (until - now) * 125 / 3 : 0); }
        while (!r) { const u32 v = __atomic_load_n(&p->seq, 5); if (!__atomic_load_n(&p->kobj, 5)) { r = 37; break; } if ((i32)(v - (u32)a) > 0) { a = v; break; } if (once) { r = 49; break; }
            __atomic_add_fetch(&p->waiters, 1, 5); const long q = futex_sleep(&p->seq, v, until ? &end : nullptr); if (q < 0 && errno == ETIMEDOUT) r = 49; __atomic_sub_fetch(&p->waiters, 1, 5); } }
    put_back(p); return r << 56 | (nr == 496 ? 0 : a & kCount);
}
u32 new_thread_port(u32 want) {                   // a thread's own port
    Locked l; Port *p = port_new(K_THREAD, (u64)g_space); p->kobj2 = syscall(SYS_gettid); if (!want) { u32 n = name_make_send(g_space, p); port_unref(p); return n; }
    p->srights++; g_space->names[want] = {p, T_SEND, 1}; g_space->byport[p] = want; return want;
}

// ---- memory entries: blocks of the shared region ------------------------------------------------------------------------
struct Mapped { u64 at, size, block; Port *port; bool own = false; };   // own: our private view of a snapshot, not the block itself
static void hold(Port *p) { port_ref(p); g_space->maps[p]++; } static void unhold(Port *p) { if (auto i = g_space->maps.find(p); i != g_space->maps.end()) { if (!--i->second) g_space->maps.erase(i); port_unref(p); } }   // lock held; what we still hold when we end is dropped for us
 static std::mutex g_mapmu; static std::vector<Mapped> g_mapped;   // our memory that is in the shared region; each holds its port
static void moved(u64 at, u64 size, u64 block, Port *p, bool own = false) { std::lock_guard g(g_mapmu); { Locked l; hold(p); } g_mapped.push_back({at, size, block, p, own}); }
void unmoved(u64 at, u64 size) {                                                            // that range is freed or replaced: what was there is not ours any more. Lock not held
    std::lock_guard g(g_mapmu); const u64 end = at + size; std::vector<Mapped> more; std::erase_if(g_mapped, [&](const Mapped &m) { if (m.at >= end || m.at + m.size <= at) return false;
        auto keep = [&](u64 a, u64 z) { Locked l; hold(m.port); more.push_back({a, z, m.block + (a - m.at), m.port, m.own}); }; if (m.at < at) keep(m.at, at - m.at); if (m.at + m.size > end) keep(end, m.at + m.size - end); Locked l; unhold(m.port); return true; }); g_mapped.insert(g_mapped.end(), more.begin(), more.end());
}
static bool map_block(u64 at, u64 block, u64 size, int prot) { unmoved(at, size); return os_map_region(at, size, prot, block - kShared, false); }
// A block of empty memory. For the GPU: from the part that it sees, all of which stays in memory; what programs only hand each other lies elsewhere. New memory is
// empty already, and so is what sh_free gave back; other used memory is not. Freed with its last hold (port_unref).
static Port *mem_entry(u64 size, bool gpu = false) {
    Locked l; Port *p = port_new(K_MEM); gpu = gpu && size < 128u << 20; const u64 end = SH->end, bump = SH->bump, raw = (u64)sh_alloc(size + kPage, gpu); p->kobj = pgup(raw); p->kobj2 = size; p->ctx = raw; ((u32 *)(raw - 16))[2] = g_space->pid;   // who made it
    if (gpu ? SH->end == end : SH->bump == bump) for (u64 a = p->kobj, stop = a + size, n; a < stop; a = n) { n = std::min<u64>(stop, (a | ((64ull << 20) - 1)) + 1); if (gpu || size + kPage + 16 <= 1u << 17 || sh_pinned(a)) memset((void *)a, 0, n - a); }
    return p;
}
static Port *part_of(Port *whole, u64 block, u64 size) { Port *p = port_new(K_MEM); p->kobj = block; p->kobj2 = size; p->tail = (Msg *)whole; port_ref(whole); return p; }   // lock held; keeps the whole alive
// A copy that nobody writes (homectx 1): asked for again while nothing changed, the same one is given (lsd hands its database of 11 MB to every program).
static bool same_bytes(u64 at, u64 with, u64 size) { u8 b[65536]; for (u64 o = 0; o < size;) { const u64 k = std::min<u64>(sizeof b, size - o); const ssize_t n = os_peek(b, at + o, k); if (n <= 0) return false; if (memcmp(b, (void *)(with + o), n)) return false; o += n; } return true; }
// Copies at..at+size into a new, still empty block; what is empty is not written, so that it takes no memory (Safari shares 512 MB of which it uses little).
static void fill(u64 to, u64 at, u64 size) { u8 b[65536]; for (u64 o = 0; o < size;) { const u64 k = std::min<u64>(sizeof b - ((at + o) & 65535), size - o); const ssize_t n = os_peek(b, at + o, k); if (n <= 0) break; if (b[0] || memcmp(b, b + 1, n - 1)) memcpy((void *)(to + o), b, n); o += n; } }
static Port *snapshot(u64 at, u64 size);
static Port *entry_from(u64 at, u64 size, bool copy, bool gpu = false) {
    if (!copy) { std::lock_guard g(g_mapmu); for (auto &m : g_mapped) if (!m.own && at >= m.at && at + size <= m.at + m.size) { if (at == m.at && size == m.port->kobj2) { Locked l; port_ref(m.port); return m.port; } Locked l; return part_of(m.port, m.block + (at - m.at), size); } }
    else if (size >= 1 << 20) return snapshot(at, size);
    Port *p = mem_entry(size, gpu); fill(p->kobj, at, size);   // a file's last page may be shorter than ours: the rest stays zero
   
    if (!copy && map_block(at, p->kobj, size, 3)) moved(at, size, p->kobj, p);
    return p;
}

static Port *snapshot(u64 at, u64 size) {
    struct Snap { u64 at, size; Port *p; }; static std::mutex mu; static std::vector<Snap> all; std::lock_guard g(mu);
    for (auto &i : all) if (i.size == size && i.p->homectx && same_bytes(at, i.p->kobj, size)) { Locked l; port_ref(i.p); return i.p; }   // wherever it lies: lsd copies its database before it gives it
    std::erase_if(all, [&](Snap &i) { if (i.at != at) return false; Locked l; unhold(i.p); return true; });
    Port *p = mem_entry(size); fill(p->kobj, at, size);
    Locked l; p->homectx = 1; hold(p); all.push_back({at, size, p}); if (all.size() > 4) { unhold(all[0].p); all.erase(all.begin()); } return p;
}

// Our private view of (a part of) a snapshot: pages are shared until we write them.
static bool view(u64 at, u64 block, u64 size, int prot, Port *p) { unmoved(at, size); if (!os_map_region(at, size, prot, block - kShared, true)) return false; moved(at, size, block, p, true); return true; }
static Port *own_view(u64 at, u64 size) { std::lock_guard g(g_mapmu); for (auto &m : g_mapped) if (m.own && m.port->homectx && at >= m.at && at + size <= m.at + m.size) { Locked l; port_ref(m.port); return m.port; } return nullptr; }
static u64 view_block(u64 at) { std::lock_guard g(g_mapmu); for (auto &m : g_mapped) if (m.own && at >= m.at && at < m.at + m.size) return m.block + (at - m.at); return 0; }

// The program's own memory, whole pages, moved in place into the region that the GPU sees: its address there and a hold on it.
// What programs handed each other before, or a reserve too large to come from there (Safari's 512 MB for its code, hardly used), stays where it is, and the GPU holds on to it.
Port *lend(u64 at, u64 size) { Port *p = entry_from(at, size, false, true); Locked l; Port *w = p; while (w->tail) w = (Port *)w->tail; if (w->ctx && !((u32 *)(w->ctx - 16))[1]) logf("iosrun: %s lends the GPU %lu KB of a block of %lu KB from program %u%s", g_space->name, size >> 10, w->kobj2 >> 10, ((u32 *)(w->ctx - 16))[2], w->homectx ? ", a copy" : ""), sh_pin(p->kobj, size); return p; }
int bsd_error(int host_errno);
u32 iokit_rpc(Thread &t, u64 buf, Hdr *h, Port *dest);
bool timer_port_arm(Port *p, u64 when);
static u32 g_dyldinfo[2];

// The piece of the program's memory at an address, or the next one after it: where, how big, what is allowed (1 read, 2 write) and whether it is shared.
using Piece = OsPiece; static bool piece_at(u64 a, Piece &o) { return os_piece(a, o); }
// The kernel's own messages (MIG): the request is in place, the reply goes to the same buffer. Port names in both are
// the caller's.
static u32 kernel_rpc(Thread &t, u64 buf, Hdr h, Port *dest) {
    u8 *m = (u8 *)buf; const u32 *in = (u32 *)(m + 24); auto ret = [&](i32 kr) { *(u64 *)(m + 24) = 0x0000000100000000ull; *(i32 *)(m + 32) = kr; return 36u; };
    auto info = [&](u32 cap, const void *d, u32 n) { u32 c = std::min(cap, n); ret(0); *(u32 *)(m + 36) = c; memcpy(m + 40, d, c * 4ul); return 40 + c * 4; };
    auto port = [&](u32 name, u32 disp = 17) { *(u32 *)(m + 24) = 1; *(u32 *)(m + 28) = name; *(u32 *)(m + 32) = 0; *(u32 *)(m + 36) = disp << 16; return 40u | 1u << 31; };   // top bit: complex
    auto give = [&](Port *p) { Locked l; return port(p ? name_make_send(g_space, p) : 0); };
    auto arg = [&](u32 at = 28) { Locked l; Port *p; copyin(g_space, *(u32 *)(m + at), m[at + 10], &p); return p; };   // a right in the request
    Space *T = (dest->kind == K_TASK || dest->kind == K_TASKNAME) && dest->kobj ? (Space *)dest->kobj : g_space;
    if (dest->kind == K_IOMAIN || dest->kind == K_IOOBJ || (h.id >= 2800 && h.id < 2900)) return iokit_rpc(t, buf, &h, dest);
    struct Drop { Port *p; ~Drop() { if (p) { Locked l; drop_right(p, MOVE_SEND); } } };                          // the right that a request carried
    switch (h.id) {
    case 4811: {                                                               // mach_vm_map
        Port *obj = arg(); Drop objd{obj}; u32 fl = *(u32 *)(m + 72); u64 at = *(u64 *)(m + 48), sz = pgup(*(u64 *)(m + 56)), mask = *(u64 *)(m + 64), off = *(u64 *)(m + 76); int pr = *(u32 *)(m + 88) & 3; const bool copy = *(u32 *)(m + 84);
        if (T != g_space) return ret(4);
        if (fl & 1) { at = vm_alloc(sz, std::max<u64>(mask + 1, kPage), obj ? 3 : pr); if (!at) return ret(3); }
        else if (unmoved(at, sz), !os_map(at, sz, obj ? 3 : pr, fl & 0x4000 ? kOver : 0)) return ret(3);
        if (obj) { if (obj->kind != K_MEM) return ret(4); u64 n = std::min(sz, off < obj->kobj2 ? pgup(obj->kobj2 - off) : 0); if (copy && n >= 1 << 20 && obj->homectx) { if (!view(at, obj->kobj + off, n, pr, obj)) return ret(3); }
                   else if (copy) memcpy((void *)at, (void *)(obj->kobj + off), n); else if ((obj->homectx && pr & 2 ? (void)(obj->homectx = 0, logf("iosrun: %s: a snapshot of %lu bytes is mapped to be written", g_space->name, obj->kobj2)) : (void)0), n && map_block(at, obj->kobj + off, n, pr)) moved(at, n, obj->kobj + off, obj); }
        ret(0); memcpy(m + 36, &at, 8); return 44; }
    case 4817: { u64 sz = *(u64 *)(m + 48), at = *(u64 *)(m + 56); u32 pm = *(u32 *)(m + 64); Port *par = arg(); Drop pard{par}; if (T != g_space) return ret(4); u64 lo = at & ~(kPage - 1); sz = pgup(at + sz) - lo; Port *p;
        if (pm & 0x20000) p = mem_entry(sz, true); else if (par && par->kind == K_MEM) { Locked l; p = part_of(par, par->kobj + lo, sz); } else p = entry_from(lo, sz, pm & 0x200000, pm & 2);   // shared to be only read: every program's log buffer, 256 KB, nearly empty
        u32 r = give(p); *(u64 *)(m + 40) = 1ull << 32; *(u64 *)(m + 48) = sz; return (r & 1u << 31) | 56; }
    case 4813: case 4821: {                                                    // mach_vm_remap: src@28; address@48 size@56 mask@64 flags@72 src_address@76 copy@84
        u64 at = *(u64 *)(m + 48), sz = pgup(*(u64 *)(m + 56)), mask = *(u64 *)(m + 64), src = untag(*(u64 *)(m + 76)); u32 fl = *(u32 *)(m + 72); const bool copy = *(u32 *)(m + 84) || src >= 0x180000000 && src < 0x300000000;
        if (fl & 1) at = vm_alloc(sz, std::max<u64>(mask + 1, kPage)); else unmoved(at, sz), os_map(at, sz, 3, fl & 0x4000 ? kOver : 0);
        if (Port *p; copy && sz >= 1 << 20 && (p = own_view(src, sz))) { const u64 from = view_block(src); if (!same_bytes(src, from, sz) || !view(at, from, sz, 3, p)) memcpy((void *)at, (void *)src, sz); Locked l; port_unref(p); }
        else if (copy) memcpy((void *)at, (void *)src, sz); else { Port *p = entry_from(src, sz, false); map_block(at, p->kobj, sz, 3); moved(at, sz, p->kobj, p); Locked l; port_unref(p); }
        ret(0); memcpy(m + 36, &at, 8); *(u32 *)(m + 44) = 3; *(u32 *)(m + 48) = 7; return 52; }
    case 4800: { u64 at = *(u64 *)(m + 32), sz = pgup(*(u64 *)(m + 40)); if (*(u32 *)(m + 48) & 1) at = vm_alloc(sz); else unmoved(at, sz), os_map(at, sz, 3, kOver); ret(0); memcpy(m + 36, &at, 8); return 44; }
    case 4801: unmoved(*(u64 *)(m + 32), pgup(*(u64 *)(m + 40))); os_unmap(*(u64 *)(m + 32), pgup(*(u64 *)(m + 40))); return ret(0);
    case 4802: case 4803: case 4810: case 4809: case 4818: return ret(0);
    case 4816: {                                                               // mach_vm_region: address@32 kind@40 room@44
        Piece p; const u32 kind = *(u32 *)(m + 40), cap = *(u32 *)(m + 44); if (T != g_space || !piece_at(untag(*(u64 *)(m + 32)), p)) return ret(1); u32 v[10]{}, n;
        if (kind == 9) { v[0] = p.prot; v[1] = 7; v[2] = 1; v[3] = p.shared; memcpy(v + 5, &p.off, 8); n = 9; } else if (kind == 10) { v[0] = p.prot; v[1] = 7; v[2] = 1; v[3] = p.shared; v[5] = p.off; n = 8; }
        else if (kind == 13) { v[0] = p.prot; v[2] = p.size / kPage; v[6] = 1; v[7] = (p.shared ? 4u : 2u) << 24; n = 9; } else return ret(4);
        if (cap < n) return ret(4); port(0); memset(m + 40, 0, 8); *(u32 *)(m + 44) = 1; memcpy(m + 48, &p.at, 8); memcpy(m + 56, &p.size, 8); *(u32 *)(m + 64) = n; memcpy(m + 68, v, n * 4); return (68 + n * 4) | 1u << 31; }
    case 4815: {                                                               // mach_vm_region_recurse: address@32 depth@40 room@44
        Piece p; const u32 cap = *(u32 *)(m + 44); if (T != g_space || !piece_at(untag(*(u64 *)(m + 32)), p)) return ret(1); u32 v[19]{}; v[0] = p.prot; v[1] = 7; v[2] = 1; memcpy(v + 3, &p.off, 8); v[6] = p.size / kPage; v[10] = 1; v[11] = (p.shared ? 4u : 2u) << 24; const u32 n = std::min(cap, 19u);
        ret(0); memcpy(m + 36, &p.at, 8); memcpy(m + 44, &p.size, 8); *(u32 *)(m + 52) = 0; *(u32 *)(m + 56) = n; memcpy(m + 60, v, n * 4); return 60 + n * 4; }
    case 206: { u32 w = in[2]; return give(SH->clocks[w == 1]); }              // host_get_clock_service
    case 412: { u32 w = in[3]; return give(w == 1 || w == 2 ? SH->host : w < 64 ? SH->hostspecial[w] : nullptr); }
    case 413: { Port *p = arg(); u32 w = *(u32 *)(m + 48); Locked l; if (w >= 64) return ret(4); if (SH->hostspecial[w]) drop_right(SH->hostspecial[w], MOVE_SEND); SH->hostspecial[w] = p; return ret(0); }
    case 414: case 416: case 224: case 228: return ret(0);
    case 415: case 3414: case 3614: { memset(m + 24, 0, 400); *(u32 *)(m + 24) = 32; for (int i = 0; i < 32; i++) *(u32 *)(m + 28 + 12 * i + 8) = 17 << 16; *(u64 *)(m + 412) = 1ull << 32; return 424 | 1u << 31; }   // exception ports: none
    case 225: case 226: ret(0); *(u32 *)(m + 36) = 0; return 40;
    case 205: return give(SH->iomain);                                         // host_get_io_main
    case 1000: { timespec ts; clock_gettime(dest->kobj ? CLOCK_REALTIME : CLOCK_MONOTONIC, &ts); ret(0); *(u32 *)(m + 36) = ts.tv_sec; *(u32 *)(m + 40) = ts.tv_nsec; return 44; }   // clock_get_time
    case 3418: return port(sem_new(g_space, in[3]));                           // semaphore_create
    case 4902: return ret(0);                                                  // mach_memory_entry_ownership: whose use it counts as
    case 716200: { Locked l; Port *a = port_new(K_LINK, 1), *b = port_new(K_LINK, 1); a->kobj2 = (u64)b; b->kobj2 = (u64)a; *(u32 *)(m + 24) = 2; int i = 0; for (Port *p : {a, b}) { u32 *d = (u32 *)(m + 28 + 12 * i++); d[0] = name_make_send(g_space, p); d[1] = 0; d[2] = 17 << 16; } port_unref(a); port_unref(b); return 52 | 1u << 31; }      // mach_eventlink_create
    case 716201: { Locked l; if (dest->kind != K_LINK) return ret(4); link_end(dest); return ret(0); }
    case 716202: { Port *p = arg(); Drop pd{p}; return ret(dest->kind != K_LINK ? 4 : dest->kobj ? 0 : 37); } case 716203: return ret(dest->kind != K_LINK ? 4 : dest->kobj ? 0 : 37);   // which thread waits at it: taken as said
    case 3419: { Port *p = arg(); Locked l; if (p) { port_die(p); futex_wake(&p->seq); port_unref(p); } return ret(0); }
    case 3409: { u32 w = in[2]; if (w >= 16) return ret(4); return give(w == 1 ? T->task : w == 2 ? SH->host : w == 3 ? T->taskname : T->special[w]); }   // task_get_special_port
    case 3410: { Port *p = arg(); u32 w = *(u32 *)(m + 48); if (w >= 16) return ret(4); Locked l; if (T->special[w]) drop_right(T->special[w], MOVE_SEND); T->special[w] = p; return ret(0); }
    case 3403: { Port *p[3] = {arg(28), arg(40), arg(52)}; Locked l; for (int i = 0; i < 3; i++) { if (T->registered[i]) drop_right(T->registered[i], MOVE_SEND); T->registered[i] = p[i]; } return ret(0); }
    case 3404: { Locked l; *(u32 *)(m + 24) = 3; for (int i = 0; i < 3; i++) { u32 *d = (u32 *)(m + 28 + 12 * i); d[0] = T->registered[i] ? name_make_send(g_space, T->registered[i]) : 0; d[1] = 0; d[2] = 17 << 16; } return 64 | 1u << 31; }
    case 3405: {                                                               // task_info
        u32 fl = in[2], cap = in[3], v[100]{};
        if (fl == 15) { u32 a[8] = {~0u, T->uid, T->gid, T->uid, T->gid, (u32)T->pid, 100000, T->ver}; return info(cap, a, 8); }
        if (fl == 20 || fl == 18 || fl == 5) { *(u64 *)v = 4ull << 30; *(u64 *)(v + 2) = 64 << 20; *(u64 *)(v + 4) = 64 << 20; v[10] = 1; return info(cap, v, fl == 20 ? 12 : 10); }
        if (fl == 17) { *(u64 *)v = dyld_infos((u64 *)(v + 2)); v[4] = 1; return info(cap, v, 5); }                            // where the list of libraries is: Sentry reads it, whatever we answer
        if (fl == 22) { *(u64 *)v = 4ull << 30; v[2] = 100; v[3] = kPage; *(u64 *)(v + 4) = 64 << 20; *(u64 *)(v + 36) = 32 << 20; return info(cap, v, 87); }
        if (fl == 3) return info(cap, v, 4); if (fl == 28) { v[0] = 1; return info(cap, v, 1); } if (fl == 2) return info(cap, v, 8);
        if (g_trace) logf("  task_info %d: not handled", fl); return ret(5); }
    case 3407: case 3408: case 3413: case 3420: case 3435: case 3444: case 3445: case 3447: case 3448: case 3440: case 3453: case 3456: case 3459: case 3462: case 3436: case 3437: return ret(0);
    case 3421: case 3452: return ret(5);
    case 3439: return port(0);
    case 3455: ret(0); *(u32 *)(m + 36) = T == g_space; return 40;             // is this task us?
    case 3457: { Locked l; Port *p = port_new(K_OTHER, (u64)T); u32 n = name_make_send(g_space, p); port_unref(p); return port(n); }   // identity token
    case 3458: return give(dest->kobj ? ((Space *)dest->kobj)->task : nullptr);
    case 8000: case 8001: return ret(0);                                       // task_restartable_ranges (objc)
    case 4804: { u64 a = untag(*(u64 *)&in[2]), n = *(u64 *)&in[4]; if (T != g_space) return ret(5); u64 to = vm_alloc(pgup(n)); if (os_peek((void *)to, a, n) != (ssize_t)n) { os_unmap(to, pgup(n)); return ret(1); }
        *(u32 *)(m + 24) = 1; *(u64 *)(m + 28) = to; *(u32 *)(m + 36) = 1 << 24 | 1 << 8; *(u32 *)(m + 40) = n; *(u64 *)(m + 44) = 1ull << 32; *(u32 *)(m + 52) = n; return 56 | 1u << 31; }
    case 4807: { u64 a = untag(*(u64 *)&in[2]), n = *(u64 *)&in[4], b = untag(*(u64 *)&in[6]); if (Port *p; n >= 1 << 20 && !((a | b | n) & (kPage - 1)) && (p = own_view(a, n))) { const u64 from = view_block(a); const bool ok = same_bytes(a, from, n) && view(b, from, n, 3, p); { Locked l; port_unref(p); } if (ok) return ret(0); } if (T != g_space) return ret(5); return ret(os_peek((void *)b, a, n) == (ssize_t)n ? 0 : 1); }
    case 3201: { u32 ty = 0; Locked l; Entry *e = entry(T, in[2]); if (!e) return ret(15); ty = e->type; ret(0); *(u32 *)(m + 36) = ty; return 40; }
    case 3204: { extern i64 port_allocate(Space *, u32, u32 *); u32 n = 0; i64 k = port_allocate(T, in[2], &n); ret(k); *(u32 *)(m + 36) = n; return 40; }
    case 3205: case 3206: case 3208: { extern i64 port_refs(Space *, u32, u32, i32); u32 n = in[2]; if (h.id == 3205 && n && n != ~0u) { Locked l; Entry *e = entry(T, n); if (!e) return ret(15); } return ret(h.id == 3208 ? port_refs(T, n, in[3], in[4]) : port_refs(T, n, h.id == 3206 || !n || n == ~0u ? 9 : 1, -1)); }
    case 3207: { if ((!in[2] || in[2] == ~0u) && (in[3] == 0 || in[3] == 2)) { ret(0); *(u32 *)(m + 36) = 1; return 40; }      // no port, or one that has died, counts as one: WebKit's GPU program ends itself otherwise
        Locked l; Entry *e = entry(T, in[2]); u32 w = in[3]; if (!e) return ret(15); u32 r = e->type & (1u << (w + 16)) ? (w == 1 || w == 3 || w == 2 ? 1 : e->urefs) : 0; ret(0); *(u32 *)(m + 36) = r; return 40; }
    case 3214: { Port *p = arg(); Locked l; if (p) { if (m[28 + 10] == MOVE_RECV) name_recv(T, p, *(u32 *)(m + 48)); else name_of_send(T, p); } return ret(0); }
    case 3215: { u32 d = in[3]; Port *p; Locked l; int k = copyin(T, in[2], d, &p); if (k) return ret(k); if (!p) return port(0); u32 od = d == MOVE_RECV ? 16 : d == MOVE_SONCE || d == MAKE_SONCE ? 18 : 17; return port(od == 16 ? name_recv(g_space, p) : od == 18 ? name_sonce(g_space, p) : name_of_send(g_space, p), od); }
    case 3218: case 3236: case 3210: case 3216: return ret(0);
    case 3222: { Locked l; Entry *e = entry(T, in[2]); ret(e ? 0 : 15); *(u32 *)(m + 36) = e && e->p ? e->p->srights : 0; return 40; }
    case 3228: { Locked l; Entry *e = entry(T, in[2]); ret(e && e->p ? 0 : 15); *(u64 *)(m + 36) = e && e->p ? e->p->ctx : 0; return 44; }
    case 3242: { Locked l; Entry *e = entry(T, in[2]); if (!e) return ret(15); if (!(e->type & T_RECV)) return ret(17); const u64 want = *(u64 *)(m + 44); if (in[3] == 8 && e->p->ctx != want) { logf("iosrun: %s: port %#x has the guard %lx, not %lx", g_space->name, in[2], e->p->ctx, want); return ret(4); } return ret(0); }   // assert_attributes: 8 is the guard
    case 3229: { Locked l; Entry *e = entry(T, in[2]); if (e && e->p) e->p->ctx = *(u64 *)(m + 36); return ret(e ? 0 : 15); }
    case 3240: { ret(0); *(u64 *)(m + 36) = 0; return 44; }          // is_connection_for_service: yes, policy 0 (64 bits)
    case 3241: return ret(4);
    case 3603: case 3605: case 3606: if (dest->kind == K_THREAD && dest->kobj == (u64)g_space) {          // thread_get_state, thread_suspend, thread_resume: of a thread of this program
        extern int thread_hold(u64, bool); extern u32 thread_words(u64, u32, u32 *); const u64 tid = dest->kobj2; if (h.id != 3603) return ret(thread_hold(tid, h.id == 3605));
        u32 v[130]; const u32 n = thread_words(tid, in[2], v); if (!n) return ret(4); return info(in[3], v, n); } if (h.id == 3603) return ret(5); return ret(0);
    case 3607: case 3608: case 3609: case 3613: case 3616: case 3624: case 3626: return ret(0);
    case 3610: return port(0);
    case 3617: { u32 *k = dest->sched; const u32 n = in[3]; Locked l; const bool was = k[0] == 2; struct Tell { Port *p; bool was; ~Tell() { if (p->kind == K_THREAD && p->kobj2 && (p->sched[0] == 2) != was) os_urgent(p->kobj2, !was); } } tell{dest, was}; if (in[2] == 1) k[0] = !n || in[4] ? 0 : 1; else if (in[2] == 2 && n >= 4) { k[0] = 2; memcpy(k + 1, in + 4, 16); } else if (in[2] == 3 && n) k[5] = in[4]; return ret(0); }   // thread_policy_set: kept for thread_policy_get, and a real-time thread goes first
    case 3618: { u32 v[4] = {0}, n = 1, def = in[4]; { Locked l; const u32 *k = dest->sched; if (in[2] == 1) { if (!def && k[0] == 2) def = 1; v[0] = def || !k[0]; }
            else if (in[2] == 2) { n = 4; if (!def && k[0] == 2) memcpy(v, k + 1, 16); else { def = 1; v[1] = 120000; v[2] = 240000; v[3] = 1; } } else if (in[2] == 3) v[0] = def ? 0 : k[5]; else return ret(in[2] == 4 ? 46 : 4); }
        if (in[3] < n) return ret(4); const u32 z = info(in[3], v, n); *(u32 *)(m + z) = def; return z + 4; }
    case 3612: { u32 v[12]{}; if (in[2] == 4) { *(u64 *)v = dest->kobj2; *(u64 *)(v + 2) = 0; return info(in[3], v, 6); } u32 k[6]; { Locked l; memcpy(k, dest->sched, sizeof k); } const bool fixed = k[0]; if (in[2] == 3) { v[4] = 1; v[5] = fixed ? 2 : 1; v[6] = 1; return info(in[3], v, 10); }
        if (in[2] == 10 || in[2] == 11) { if (fixed != (in[2] == 11)) return ret(46); const u32 base = std::clamp(31 + (i32)k[5], 0, 63); v[0] = 63; v[1] = base; v[2] = fixed ? 10 : base; return info(in[3], v, 5); }      // time-sharing or fixed: priorities. The software H.264 decoder starts no thread without them
        return ret(5); }
    case 3625: return port(0);
    case 3402: return ret(5);
    case 219: case 217: {   // host_statistics64 / host_statistics
        u32 fl = in[2], cap = in[3]; if (fl != 4 && fl != 2) return ret(5);
        u32 v[70]{}; struct sysinfo si; sysinfo(&si); u64 pg = kPage; v[0] = si.freeram / pg; v[1] = (si.totalram - si.freeram) / pg / 2; v[2] = v[1] / 2; v[3] = v[1] / 4;
        return info(cap, v, h.id == 219 ? 40 : 15); }
    case 202: { ret(0); *(u64 *)(m + 36) = kPage; return 44; }     // host_page_size
    case 200: { u32 fl = in[2], cap = in[3]; u32 v[16]{}; if (fl == 1) { v[0] = 8; v[1] = 8; v[2] = 0; v[3] = 0x100000c; v[4] = 2; v[6] = 8; v[7] = 8; v[8] = 8; v[9] = 8; *(u64 *)&v[10] = 4ull << 30; return info(cap, v, 12); } if (fl == 5) { v[0] = 8; return info(cap, v, 8); } return ret(5); }
    }
    if (h.id >= 5400 && h.id < 5405) return voucher_rpc(h.id, (u64)m, h.remote);
    logf("iosrun: kernel message %d to %#x not handled, lr %#lx", h.id, h.remote, t.x(30)); return ret(-303);
}

// ---- vouchers ---------------------------------------------------------------------------------------------------------------
static Party party() { Space *s = g_space; return {s->ver, s->pid, 0, s->ver, s->persona, s->uid, s->gid, {}}; }
static Voucher *voucher_of(u32 n) { Port *p = lookup(g_space, n, T_SEND); return p && p->kind == K_VOUCHER ? (Voucher *)p->kobj : nullptr; }   // lock held
static i64 voucher_create(u64 recipes, u32 size, u32 *out) {
    Locked l; Voucher v; const u8 *r = (u8 *)untag(recipes); for (u32 at = 0; at + 16 <= size;) { const u32 *q = (u32 *)(r + at); const u32 key = q[0], cmd = q[1], n = q[3]; if (n > size - at - 16) return 4; const Voucher *old = q[2] ? voucher_of(q[2]) : nullptr; const u8 *c = r + at + 16; at += 16 + n; const bool all = key == ~0u, bank = all || key == 3;
        if (cmd == 1) { if (old) { if (bank) { v.bank = old->bank; v.first = old->first; v.last = old->last; } for (u32 k = 0; k < 9; k++) if (all || k == key) v.keep[k] = old->keep[k]; } }
        else if (cmd == 2) { if (bank) v.bank = false; for (u32 k = 0; k < 9; k++) if (all || k == key) v.keep[k] = {}; }
        else if (cmd == 4 || cmd == 5 || cmd == 10) { if (old && bank) { v.bank = old->bank; v.first = old->first; } if (bank && v.bank) v.last = party(); }
        else if (key == 3 && cmd == 610) { v.bank = true; v.first = v.last = party(); }
        else if (key == 3 && cmd == 611) { if (old) { v.bank = old->bank; v.first = old->first; } if (!v.bank || n < 16) return 4; v.first.persona = *(u32 *)c; v.last = party(); }
        else if (key < 9 && n <= sizeof v.keep[0].b) { v.keep[key].cmd = cmd; v.keep[key].n = n; memcpy(v.keep[key].b, c, n); } }
    Port *p = port_new(K_VOUCHER); Voucher *s = sh_new<Voucher>(); *s = v; p->kobj = (u64)s; *out = name_make_send(g_space, p); port_unref(p); return 0;
}
static i64 voucher_recipe(u32 name, u32 key, u8 *out, u32 cap, u32 *n) {   // how to make this part again; empty when it holds nothing
    Locked l; Voucher *v = voucher_of(name); if (!v) return 4; u32 q[4] = {key, 0, 0, 0}; if (key < 9) { q[1] = v->keep[key].cmd; q[3] = v->keep[key].n; } if (cap < 16 + q[3]) return 5; memcpy(out, q, 16); if (q[3]) memcpy(out + 16, v->keep[key].b, q[3]); *n = 16 + q[3]; return 0;
}
static u32 voucher_rpc(int id, u64 m, u32 name) {   // messages 5400 to 5404
    u32 *w = (u32 *)m; auto ret = [&](u32 e) { *(u64 *)(m + 24) = 0x100000000; w[8] = e; return 36u; }; auto bytes = [&](const void *p, u32 n) { const std::string c((const char *)p, n); ret(0); w[9] = n; memcpy((void *)(m + 40), c.data(), n); return 40 + ((n + 3) & ~3u); };
    const u32 key = w[8], cmd = w[9]; if (id == 5401) { u8 b[256]; u32 n = 0; if (i64 e = voucher_recipe(name, key, b, sizeof b, &n)) return ret(e); return bytes(b, n); }
    Locked l; Voucher *v = voucher_of(name); if (!v) return ret(4); if (id == 5400) return key < 9 ? bytes(v->keep[key].b, v->keep[key].n) : ret(4); if (id != 5403) return ret(46); if (key != 3) return ret(key == 2 ? 5 : 4);
    if (cmd == 4) { const u32 any = entitled("com.apple.private.persona.adopt.any"); return bytes(&any, 4); }   // may this program act for any persona? libdispatch stops it when there is no answer
    if (!v->bank) return ret(5);
    if (cmd == 1) return bytes(&v->first.pid, 4); if (cmd == 3) return bytes(&v->first.persona, 4); if (cmd == 2) { Party t[2] = {v->first, v->last}; return bytes(t, sizeof t); } return ret(4);
}

// ---- sending ---------------------------------------------------------------------------------------------------------------
i64 mach_send(Thread &t, u64 buf, u64 opt, Hdr h, u32 size, u64 aux, u32 auxsize, u32 rcv_name, u32 timeout, bool *answered) {
    const u32 rd = h.bits & 31, ld = h.bits >> 8 & 31; const u8 *b = (u8 *)untag(buf); if (answered) *answered = false; if (size < 24) return 0x10000008;
    Port *dst, *reply = nullptr;
    { Locked l; Entry *e = entry(g_space, h.remote);
      if (e && e->p && e->p->kind != K_PORT && rd != MAKE_SEND && rd != MAKE_SONCE) { dst = e->p; port_ref(dst); }
      else { if (int k = copyin(g_space, h.remote, rd, &dst)) { if (g_trace) logf("  destination %#x: error %d", h.remote, k); return 0x10000003; } if (!dst) return 0x10000003; } }
    if (g_trace) logf("  [%d] message %d to %#x (kind %d%s of %d), reply %#x, size %u%s", g_space->pid, h.id, h.remote, dst->kind, dst->dead ? ", dead," : "", dst->rspace ? dst->rspace->pid : 0, h.local, size, h.bits >> 31 ? ", complex" : "");
    if (g_trace && dst->rspace && dst->rspace->pid == 1) { std::string q; for (u32 i = 24, run = 0; i <= size; i++) { u8 c = i < size ? b[i] : 0; if (c >= 32 && c < 127) run++; else { if (run >= 5) q += std::string((char *)b + i - run, run) + " "; run = 0; } } logf("  [%d] asks launchd: %s", g_space->pid, q.c_str()); }
    if (dst->kind != K_PORT) {
        if ((opt & 2) && rcv_name == h.local && answered) {
            u32 n = kernel_rpc(t, untag(buf), h, dst); Hdr *r = (Hdr *)untag(buf); const bool cx = n >> 31; n &= 0x7fffffff; *r = {0x1200 | (cx ? 0x80000000u : 0), n, 0, h.local, 0, h.id + 100};
            u32 tr[2] = {0, 8}; memcpy((void *)(untag(buf) + n), tr, 8); *answered = true; put_back(dst); return 0; }
        std::vector<u64> tmp(std::max<u32>(size, 8192) / 8 + 64); memcpy(tmp.data(), b, size); u32 n = kernel_rpc(t, (u64)tmp.data(), h, dst); put_back(dst); if (!h.local) return 0;
        Hdr r{(n & 1u << 31) | ld, n & 0x7fffffff, h.local, 0, 0, h.id + 100}; *(Hdr *)tmp.data() = r; return mach_send(t, (u64)tmp.data(), 1, r, r.size, 0, 0, 0, 0, nullptr);
    }
    const bool cx = h.bits >> 31; const u32 nd = cx ? *(u32 *)(b + 24) : 0; if (nd > 16384 || 28 + nd * 12ul > size + 4) return 0x10000008;
    Msg *m; { Locked l; m = sh_new<Msg>(); *m = {}; if (size > 24) m->body = (u8 *)sh_alloc(size - 24); if (nd) { m->desc = (Desc *)sh_alloc(nd * sizeof(Desc)); memset(m->desc, 0, nd * sizeof(Desc)); } if (auxsize > 8) m->aux = (u8 *)sh_alloc(auxsize);
        const u8 *p = b + 28; for (u32 i = 0; i < nd; i++) { u8 ty = p[11]; if ((ty == 1 || ty == 3) && *(u32 *)(p + 12)) m->desc[i].mem = sh_alloc(*(u32 *)(p + 12)); p += ty ? 16 : 12; } }
    if (size > 24) memcpy(m->body, b + 24, size - 24); if (auxsize > 8) { memcpy(m->aux, (void *)untag(aux), auxsize); m->auxsize = auxsize; }
    m->id = h.id; m->size = size; m->ndesc = nd; m->complex = cx; m->uid = g_space->uid; m->gid = g_space->gid; m->pid = g_space->pid; m->pidver = g_space->ver;
    std::vector<std::pair<u64, u64>> gone; const u8 *p = b + 28; i64 err = 0;
    for (u32 i = 0; i < nd; i++) { u8 ty = p[11]; Desc &d = m->desc[i]; d.type = ty; if (ty == 1 || ty == 3) { d.size = *(u32 *)(p + 12); u64 a = untag(*(u64 *)p); if (d.size) memcpy(d.mem, (void *)a, d.size); d.copy = p[9]; if (p[8] && d.size) gone.push_back({a, d.size}); } p += ty ? 16 : 12; }
    auto carried = [](u32 d) -> u8 { return d == MOVE_RECV ? 16 : d == MOVE_SONCE || d == MAKE_SONCE ? 18 : 17; };
    { Locked l; if (ld && h.local) { if (int k = copyin(g_space, h.local, ld, &reply)) { if (g_trace) logf("  reply port %#x: error %d", h.local, k); err = 0x10000009; } m->reply = reply; m->replydisp = carried(ld); }
      if (const u32 vd = h.bits >> 16 & 31; vd && h.voucher && !err) { Port *v = nullptr; if (!copyin(g_space, h.voucher, vd, &v) && v) { Voucher *o = v->kind == K_VOUCHER ? (Voucher *)v->kobj : nullptr;    // the receiver sees the sender as the one who passed it on
          if (o && o->bank && o->last.pid != g_space->pid) { Port *p = port_new(K_VOUCHER); Voucher *s = sh_new<Voucher>(); *s = *o; s->last = party(); p->kobj = (u64)s; p->srights = 1; drop_right(v, MOVE_SEND); v = p; } m->voucher = v; } }
      p = b + 28; for (u32 i = 0; i < nd && !err; i++) { u8 ty = p[11]; Desc &d = m->desc[i];
          if (ty == 0 || ty == 4) { u32 n = *(u32 *)(p + (ty ? 12 : 0)); if (int k = copyin(g_space, n, p[10], &d.port)) { if (g_trace) logf("  right %#x (%d): error %d", n, p[10], k); err = 0x1000000a; } d.disp = carried(p[10]); if (ty) { d.ctx = *(u64 *)p; d.gflags = *(u16 *)(p + 8); } }
          else if (ty == 2) { d.size = *(u32 *)(p + 12); d.disp = carried(p[10]); if (d.size) { d.ports = (Port **)sh_alloc(d.size * 8); memset(d.ports, 0, d.size * 8); u32 *n = (u32 *)untag(*(u64 *)p); for (u32 k = 0; k < d.size && !err; k++) if (copyin(g_space, n[k], p[10], &d.ports[k])) err = 0x1000000a; if (p[8]) gone.push_back({(u64)n, d.size * 4}); } }
          p += ty ? 16 : 12; }
      if (err) { drop_right(dst, rd == MOVE_SONCE || rd == MAKE_SONCE ? MOVE_SONCE : MOVE_SEND); msg_free(m, true); return err; }
      m->once = rd == MOVE_SONCE || rd == MAKE_SONCE; post(dst, m); if (m->once) { if (dst->sorights) dst->sorights--; port_unref(dst); } else drop_right(dst, MOVE_SEND); }
    for (auto &[a, n] : gone) if (a >= 0x300000000) unmoved(a & ~(kPage - 1), pgup((a & (kPage - 1)) + n)), os_unmap((a & ~(kPage - 1)), pgup((a & (kPage - 1)) + n));
    return 0;
}
i64 mach_receive(Thread &t, u64 buf, u32 cap, u64 aux, u32 auxcap, u64 opt, u32 name, u32 ms) {
    timespec end; if (opt & 0x100) end = after(ms * 1000000ull); Port *p; Msg *m; u32 big = 0; Port *from = nullptr;
    { Locked l; p = lookup(g_space, name, T_RECV | T_SET); if (!p) return 0x10004002; port_ref(p); }
    for (;;) { u32 seq;
        { Locked l; if (p->dead) { port_unref(p); return 0x10004009; }
          m = take(p, cap, opt & 4, &big, &from, opt); if (m) { port_unref(p); break; }
          if (big) { Hdr *h = (Hdr *)untag(buf); if (buf && cap >= 24) { h->size = big; if (opt & 8) h->local = from->rname; } port_unref(p); return 0x10004004; }
          if ((opt & 0x100) && !ms) { port_unref(p); return 0x10004003; }
          p->waiters++; seq = p->seq; }
        futex_wait(&p->seq, seq, opt & 0x100 ? &end : nullptr); const bool late = errno == ETIMEDOUT; Locked l; p->waiters--; if (late && opt & 0x100) { timespec n; clock_gettime(CLOCK_MONOTONIC, &n); if (n.tv_sec > end.tv_sec || (n.tv_sec == end.tv_sec && n.tv_nsec >= end.tv_nsec)) ms = 0; }
        errno = 0; }
    if (big) { Hdr *h = (Hdr *)untag(buf); if (cap >= 24) h->size = big; Locked l; msg_free(m, true); return 0x10004004; }
    i32 id = m->id, from_pid = m->pid; i64 r = msg_receive_into(t, m, buf, cap, aux, auxcap, opt, nullptr, nullptr); if (g_trace) logf("  [%d] received message %d on %#x from %d", g_space->pid, id, name, from_pid); return r;
}

// ---- operations on names ---------------------------------------------------------------------------------------------------
i64 port_allocate(Space *s, u32 right, u32 *out) {
    Locked l; if (right == 1) { *out = name_recv(s, port_new(K_PORT)); return 0; } if (right == 3) { *out = name_set(s, port_new(K_SET)); return 0; }
    if (right == 4) { Port *p = port_new(K_PORT); u32 n = name_recv(s, p); port_die(p); entry(s, n); *out = n; return 0; } return 18;
}
static void set_remove(Port *set, Port *p) { std::erase(set->members, p); std::erase(p->sets, set); port_unref(p); port_unref(set); }
i64 port_refs(Space *s, u32 n, u32 right, i32 delta) {   // right 9: whichever user reference it holds (deallocate)
    Locked l; if (n == 0 || n == ~0u) return right == 9 || right == 0 || right == 2 ? 0 : 15; Entry *e = entry(s, n); if (!e) return 15; if (!delta) return 0; Port *p = e->p;
    if (right == 9) right = e->type & T_SEND ? 0 : e->type & T_SONCE ? 2 : e->type & T_DEAD ? 4 : 9;
    if (right == 0 && e->type == T_DEAD) right = 4;
    switch (right) {
    case 0: if (!(e->type & T_SEND)) return 17; if (delta > 0) { e->urefs += delta; return 0; } if (e->urefs < (u32)-delta) return 18; if (e->urefs > (u32)-delta) { e->urefs += delta; return 0; }
        e->urefs = 1; { Port *q; copyin(s, n, MOVE_SEND, &q); if (q) drop_right(q, MOVE_SEND); } return 0;
    case 1: { if (!(e->type & T_RECV) || delta != -1) return 17; const bool also = e->type & T_SEND; if (also) { port_ref(p); e->type = T_SEND; } else { s->names.erase(n | 3); s->byport.erase(p); s->freed.push_back((n & ~0xffu) | ((n & 0xff) >= 0xff ? 3 : (n & 0xff) + 4)); } port_die(p); if (also) entry(s, n); port_unref(p); return 0; }
    case 2: { Port *q; if (int k = copyin(s, n, MOVE_SONCE, &q)) return k; drop_right(q, MOVE_SONCE); return 0; }
    case 3: { if (!(e->type & T_SET)) return 17; s->names.erase(n | 3); s->freed.push_back((n & ~0xffu) | ((n & 0xff) >= 0xff ? 3 : (n & 0xff) + 4)); port_die(p); port_unref(p); return 0; }
    case 4: if (e->type != T_DEAD) return 17; if ((i32)e->urefs + delta <= 0) { s->names.erase(n | 3); s->freed.push_back((n & ~0xffu) | ((n & 0xff) >= 0xff ? 3 : (n & 0xff) + 4)); } else e->urefs += delta; return 0; }
    return 17;
}
static i64 port_construct(Space *s, u64 opts, u64 ctx, u32 *out) {
    const u32 *o = (u32 *)opts; Locked l; Port *p = port_new(K_PORT); p->ctx = p->homectx = ctx; p->guarded = o[0] & 1; if (o[0] & 0x10) { p->mscount++; p->srights++; port_ref(p); }
    u32 n = name_recv(s, p); if (o[0] & 0x10) name_of_send(s, p); *out = n; return 0;
}
u32 port_special_reply() { static thread_local u32 n; Locked l; if (!n || !lookup(g_space, n, T_RECV)) n = name_recv(g_space, port_new(K_PORT)); return n; }

i64 mach_trap(Thread &t, int nr) {
    u64 a0 = t.x(0), a1 = t.x(1), a2 = t.x(2), a3 = t.x(3);
    auto space = [&] { Locked l; Space *s = space_of(g_space, a0); return s; };
    switch (nr) {
    case 100: { extern u32 surface_trap(u32, u64, u64, u64, u64); extern i64 gpu_trap_of(u32, u32, const u64 *); const u64 ga[6] = {a2, a3, t.x(4), t.x(5), t.x(6), t.x(7)}; if (i64 r = gpu_trap_of(a0, a1, ga); r >= 0) return r; return surface_trap(a1, a2, a3, t.x(4), t.x(5)); }        // the drivers' fast calls: only surfaces have them
    case 10: { u64 *p = (u64 *)a1, sz = pgup(a2); if (a3 & 1) { u64 al = kPage; *p = vm_alloc(sz, al); return *p ? 0 : 3; }
        *p &= ~(kPage - 1); if (unmoved(*p, sz), !os_map(*p, sz, 3, a3 & 0x4000 ? kOver : 0)) return 3; return 0; }
    case 11: return 0;
    case 12: unmoved(untag(a1), pgup(a2)); os_unmap(untag(a1), pgup(a2)); return 0;
    case 14: return os_protect(untag(a1) & ~(kPage - 1), pgup(a2 + (a1 & (kPage - 1))), host_prot(t.x(4))) ? 0 : 1;
    case 15: { u64 *p = (u64 *)a1, sz = pgup(a2), mask = a3, fl = t.x(4); int pr = t.x(5) & 3; if (fl & 1) { u64 al = std::max<u64>(mask + 1, kPage); *p = vm_alloc(sz, al, pr); return *p ? 0 : 3; }
        if (unmoved(*p, sz), !os_map(*p, sz, pr, fl & 0x4000 ? kOver : 0)) return 3; return 0; }
    case 16: { Space *s = space(); return s ? port_allocate(s, a1, (u32 *)a2) : 16; }
    case 18: { Space *s = space(); return s ? port_refs(s, a1, 9, -1) : 16; }
    case 19: { Space *s = space(); return s ? port_refs(s, a1, a2, a3) : 16; }
    case 20: case 22: case 23: { Space *s = space(); if (!s) return 16; Locked l; Port *p = lookup(s, a1, T_RECV); if (!p) return 15; Port *q = a2 ? lookup(s, a2, T_SET) : nullptr;
        if (nr == 20) while (!p->sets.empty()) set_remove(p->sets.back(), p); if (nr == 23) { if (q) set_remove(q, p); return 0; }
        if (a2 && !q) return 15; if (q && std::find(p->sets.begin(), p->sets.end(), q) == p->sets.end()) { p->sets.push_back(q); port_ref(q); q->members.push_back(p); port_ref(p); if (p->head) { extern void port_news(Port *); port_news(p); } } return 0; }
    case 21: { Space *s = space(); if (!s) return 16; Locked l; Port *p; if (int k = copyin(g_space, a2, a3, &p)) return k; if (!p) return 0; if (a3 == MOVE_RECV) name_recv(s, p, a1); else if (a3 == MOVE_SONCE || a3 == MAKE_SONCE) name_sonce(s, p);
        else { auto i = s->byport.find(p); if (i == s->byport.end()) { s->names[a1 | 3] = {p, T_SEND, 1}; s->byport[p] = a1 | 3; } else name_of_send(s, p); } return 0; }
    case 24: { Space *s = space(); return s ? port_construct(s, a1, a2, (u32 *)a3) : 16; }
    case 25: { Space *s = space(); if (!s) return 16; if ((i32)a2) port_refs(s, a1, 0, (i32)a2); return port_refs(s, a1, 1, -1); }
    case 26: { u32 n; port_allocate(g_space, 1, &n); return n; } case 50: return port_special_reply();
    case 27: { Locked l; if (Entry *e = entry(g_space, t.port)) e->urefs++; return t.port; } case 28: { Locked l; return name_make_send(g_space, g_space->task); } case 29: { Locked l; return name_make_send(g_space, SH->host); }
    case 40: { Space *s = space(); if (!s) return 16; Locked l; Port *p = lookup(s, a1, T_RECV); if (!p) return 17; u32 *o = (u32 *)a3, *c = (u32 *)t.x(4); if (a2 == 1) { o[0] = 5; *c = 1; return 0; }
        if (a2 == 2) { u32 v[10] = {p->sets.empty() ? 0 : 1u, p->seqno, p->mscount, 5, p->qn, p->sorights, p->srights > 0, 0, p->nsreq != nullptr, 0}; u32 n = std::min(*c, 10u); memcpy(o, v, n * 4); *c = n; return 0; } if (a2 == 3) { o[0] = 0; *c = 1; return 0; } return 4; }
    case 41: { Space *s = space(); Locked l; Port *p = s ? lookup(s, a1, T_RECV) : nullptr; if (!p) return 15; p->ctx = a2; p->guarded = true; return 0; }
    case 42: { Space *s = space(); Locked l; Port *p = s ? lookup(s, a1, T_RECV) : nullptr; if (!p) return 15; p->ctx = 0; p->guarded = false; return 0; }
    case 43: { static std::atomic<u64> n{1}; u64 k = n.fetch_add(a1); *(u64 *)a2 = k | (u64)getpid() << 32; return 0; }
    case 44: case 45: { Locked l; auto i = SH->spaces->find((i32)a1); if (i == SH->spaces->end() || i->second->dead) { *(u32 *)a2 = 0; return 5; } *(u32 *)a2 = name_make_send(g_space, nr == 45 ? i->second->task : i->second->taskname); return 0; }
    case 46: { Locked l; Port *p = lookup(g_space, a0, T_SEND); if (!p || (p->kind != K_TASK && p->kind != K_TASKNAME)) { *(i32 *)a1 = -1; return 5; } *(i32 *)a1 = ((Space *)p->kobj)->pid; return 0; }
    case 70: return voucher_create(a1, a2, (u32 *)a3);
    case 72: return voucher_recipe(a0, a1, (u8 *)untag(a2), *(u32 *)a3, (u32 *)a3);
    case 76: { Space *s = space(); if (!s) return 16; Locked l; Entry *e = entry(s, a1); if (!e) return 15; *(u32 *)a2 = e->type; return 0; }
    case 77: { Space *s = space(); if (!s) return 16; u32 id = a2, *prev = (u32 *)t.x(6); Locked l; Port *so = nullptr; if (t.x(4)) if (int k = copyin(g_space, t.x(4), t.x(5), &so)) return k; if (prev) *prev = 0; Entry *e = entry(s, a1);
        if (!e) { if (so) drop_right(so, MOVE_SONCE); return 15; } Port *p = e->p;
        if (id == 70) { if (!(e->type & T_RECV)) return 17; Port *old = p->nsreq; p->nsreq = nullptr; if (so) { if (!p->srights && p->mscount >= a3) { u32 b[3] = {0, 1, p->mscount}; notify(so, 70, b, 12); } else p->nsreq = so; } if (old && prev) *prev = name_sonce(g_space, old); return 0; }
        if (id == 72 || id == 66) { if (e->type == T_DEAD) { if (so) { e->urefs++; u32 b[3] = {0, 1, (u32)a1}; notify(so, 72, b, 12); } return 0; }
            for (size_t i = 0; i < p->dn.size(); i++) if (p->dn[i].sp == s && p->dn[i].name == (u32)a1) { if (prev) *prev = name_sonce(g_space, p->dn[i].notify); p->dn.erase(p->dn.begin() + i); break; }
            if (so && id == 66 && a3) { u32 b[3] = {0, 1, (u32)a1}; notify(so, 66, b, 12); return 0; }      // queues here have no limit: sending is always possible
            if (so) p->dn.push_back({s, (u32)a1, so, id}); return 0; }
        if (id == 69) { if (!(e->type & T_RECV)) { if (so) drop_right(so, MOVE_SONCE); return 17; } Port *old = p->pdreq; p->pdreq = so; if (old) { if (prev) *prev = name_sonce(g_space, old); else drop_right(old, MOVE_SONCE); } return 0; } return 4; }
    case 88: return 46;                                                        // exclaves: none
    case 89: { u32 *p = (u32 *)a0; p[0] = 125; p[1] = 3; return 0; }
    case 90: { u64 now = mach_now(); if (a0 > now) { u64 d = (a0 - now) * 125 / 3; timespec ts{(time_t)(d / 1000000000), (long)(d % 1000000000)}; nanosleep(&ts, nullptr); } return 0; }
    case 33: return sem_signal(a0, false); case 34: return sem_signal(a0, true); case 35: return sem_signal(a0, false);
    case 36: return sem_wait(a0, nullptr); case 37: sem_signal(a1, false); return sem_wait(a0, nullptr);
    case 38: { timespec ts{(time_t)(u32)a1, (long)(u32)a2}; return sem_wait(a0, &ts); } case 39: { sem_signal(a1, false); timespec ts{(time_t)(u32)a2, (long)(u32)a3}; return sem_wait(a0, &ts); }
    case 59: case 60: case 61: syscall(SYS_sched_yield); return 0;
    case 13: *(u64 *)a0 = 0; *(u32 *)a1 = 0; return 0;
    case 91: { Locked l; Port *p = port_new(K_PORT); p->kobj = 1; return name_recv(g_space, p); }
    case 92: return port_refs(g_space, a0, 1, -1);
    case 93: case 95: case 94: { Port *p; { Locked l; p = lookup(g_space, a0, T_RECV); if (!p) return 15; port_ref(p); } u64 when = nr == 94 ? 0 : nr == 93 ? a1 : a2; if (nr == 94 && a1) *(u64 *)a1 = 0; timer_port_arm(p, when); return 0; }
    case 31: case 32: { if (g_handed) files_tidy(); Hdr h = *(Hdr *)untag(a0); u32 name = t.x(4), ms = t.x(5); if (a1 & 1) { bool done = false; if (i64 r = mach_send(t, a0, a1, h, a2, 0, 0, name, ms, &done)) return r; if (done) return 0; }
        return a1 & 2 ? mach_receive(t, nr == 32 && t.x(7) ? t.x(7) : a0, a3, 0, 0, a1, name, ms) : 0; }
    case 47: { if (g_handed) files_tidy();
        const u64 opt = a1, x5 = t.x(5), x6 = t.x(6), x7 = t.x(7); Hdr h{(u32)a2, (u32)(a2 >> 32), (u32)a3, (u32)(a3 >> 32), (u32)t.x(4), (i32)(t.x(4) >> 32)}; const u32 name = x5 >> 32;
        u64 sb = a0, rb = a0, saux = 0, raux = 0; u32 ss = h.size, rs = (u32)x6, sauxn = 0, rauxn = 0;
        if (opt & 0x100000000ull) { struct V { u64 data, raddr; u32 ss, rs; } *v = (V *)untag(a0); u32 ns = a2 >> 32, nr2 = (u32)x6; sb = v[0].data; ss = v[0].ss; rb = v[0].raddr ? v[0].raddr : v[0].data; rs = v[0].rs; if (ns > 1) { saux = v[1].data; sauxn = v[1].ss; } if (nr2 > 1) { raux = v[1].raddr ? v[1].raddr : v[1].data; rauxn = v[1].rs; } }
        h.size = ss;
        if (opt & 1) { bool done = false; if (i64 r = mach_send(t, sb, opt, h, ss, saux, sauxn, rb == sb ? name : 0, x7, &done)) return r; if (done) return 0; }
        return opt & 2 ? mach_receive(t, rb, rs, raux, rauxn, opt, name, x7) : 0; }
    }
    logf("iosrun: mach trap %d not handled (%lx %lx %lx) lr %#lx", nr, a0, a1, a2, t.x(30)); return 46;
}
