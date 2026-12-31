// Threads, work queues, and the wait/wake calls under Apple's locks. One Linux thread per iPhone thread.
#include <chrono>
#include <list>
#include "guest.h"
#include "ipc.h"
#include <algorithm>
#include <atomic>
#include <map>
#include <unordered_map>
#include <cerrno>
#include <climits>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <thread>
#include <time.h>
#include <unistd.h>

struct Reg { u64 start, wqstart, size; u32 tsd, self; }; Reg g_reg;
u32 new_thread_port(u32 want = 0);

i64 thread_register(u64 start, u64 wqstart, u64 size, u64 data, u64 len) {
    g_reg.start = start; g_reg.wqstart = wqstart; g_reg.size = size;
    if (data && len >= 0x34) {                       // struct _pthread_registration_data
        g_reg.tsd = *(u32 *)(data + 24); g_reg.self = *(u32 *)(data + 32);
        *(u64 *)(data + 16) = 0x8ff;                 // main_qos: the kernel never says "none" here, but at least "default"
        if (len >= 0x30) *(u32 *)(data + 44) = 0x102 | *(u32 *)(data + 44);   // mutexes and conditions use the ulock calls
    }
    return 0x400001df;                               // every feature of the kernel, kevent work queues included
}

static void spawn(u64 pc, u64 sp, u64 pth, std::array<u64, 6> x) {
    // The creator may ask for the new thread's port as soon as it has the pthread, so the port is there before the thread runs.
    const u32 port = new_thread_port(); *(u64 *)(pth + g_reg.tsd + g_reg.self) = port; *(u64 *)(pth + g_reg.tsd) = pth;
    std::thread([=] {
        Thread t; t.port = port; t.tls = pth + g_reg.tsd; { Locked l; if (Port *p = lookup(g_space, port, T_SEND)) p->kobj2 = syscall(SYS_gettid); }
        for (int i = 0; i < 6; i++) t.setx(i, x[i]); t.setx(1, port);
        t.run(pc, sp); t_cur = nullptr;
    }).detach();
}
i64 thread_create(u64 fn, u64 arg, u64 stack, u64 pth, u32 flags) {
    spawn(g_reg.start, stack, pth, {pth, 0, fn, arg, stack, (flags & ~0x20000000u) | 0x10000000u});
    return pth;
}
void thread_exit(Thread &t, u64 stack, u64 size, u64 wake) {
    if (stack && size) os_unmap(stack, size & ~(kPage - 1));
    if (wake >> 32) os_wake((void *)wake, INT_MAX, false); else if (wake) sem_signal(wake, true);
    t.done = true; t.jit->HaltExecution(Dynarmic::HaltReason::UserDefined1);
}

// ---- ulock: compare-and-wait, what every Apple lock sleeps on ----------------------------------------------------------
static timespec deadline_in(u64 ns) { timespec e; clock_gettime(CLOCK_MONOTONIC, &e); e.tv_sec += ns / 1000000000; e.tv_nsec += ns % 1000000000; if (e.tv_nsec >= 1000000000) { e.tv_nsec -= 1000000000; e.tv_sec++; } return e; }
// How many threads wait on an address: a wait's result says whether others still do.
struct Waits { std::mutex mu; std::unordered_map<u64, int> n; }; static Waits g_waits[64];
struct Waiting { u64 a; int *left; Waiting(u64 a, int *l) : a(a), left(l) { Waits &w = g_waits[a >> 4 & 63]; std::lock_guard g(w.mu); w.n[a]++; } ~Waiting() { Waits &w = g_waits[a >> 4 & 63]; std::lock_guard g(w.mu); auto i = w.n.find(a); *left = --i->second; if (!i->second) w.n.erase(i); } };
int ulock_wait(u32 op, u64 a, u64 v, u64 ns, int *left) {
    const u32 k = op & 0xff; const bool wide = k == 5 || k == 6 || k == 4, shared = k == 3 || k == 4 || k == 6; a = untag(a);
    if (op & 0x2000000 && ns) { u64 now = mach_now(); ns = ns > now ? (ns - now) * 125 / 3 : 1; }
    timespec end; if (ns) end = deadline_in(ns); Waiting mine(a, left);
    for (;;) {
        if (wide ? __atomic_load_n((u64 *)a, 5) != v : __atomic_load_n((u32 *)a, 5) != (u32)v) return 0;
        // A 64-bit value whose upper half alone changes would not end a 32-bit futex wait: look again now and then.
        timespec lim = end; bool part = false; if (wide) { timespec s = deadline_in(20000000); if (!ns || s.tv_sec < end.tv_sec || (s.tv_sec == end.tv_sec && s.tv_nsec < end.tv_nsec)) { lim = s; part = true; } }
        long q = futex_sleep((void *)a, v, ns || part ? &lim : nullptr, shared);
        if (q == 0) return 0;
        if (errno == EAGAIN) return 0; if (errno == EINTR) return 4;
        if (errno == ETIMEDOUT) { if (part) continue; return 60; }
        return 14;
    }
}
int ulock_wake(u32 op, u64 a) {
    const u32 k = op & 0xff; const bool shared = k == 3 || k == 4 || k == 6;
    return os_wake((void *)untag(a), op & 0x300 ? INT_MAX : 1, shared) > 0 ? 0 : 2;
}
int semwait_signal(u32 cond, u32 mutex, bool timeout, bool relative, i64 sec, i32 nsec) {
    if (mutex) sem_signal(mutex, false);
    timespec ts{sec, nsec}; if (timeout && !relative) { timespec n; clock_gettime(CLOCK_REALTIME, &n); i64 d = (sec - n.tv_sec) * 1000000000 + nsec - n.tv_nsec; if (d < 0) d = 0; ts = {d / 1000000000, d % 1000000000}; }
    if (!cond) { if (!timeout) { pause(); return 4; } return nanosleep(&ts, nullptr) ? 4 : 60; }
    i64 r = sem_wait(cond, timeout ? &ts : nullptr); return r == 0 ? 0 : r == 49 ? 60 : 22;
}

// ---- psynch: the kernel's part of fair mutexes. An unlock grants the next number in line; a waiter waits for its own ----------
struct Fair { std::vector<u32> granted; u32 any = 0, waiting = 0; std::condition_variable cv; }; static std::mutex g_fairmu; static std::map<u64, std::unique_ptr<Fair>> g_fair;
u32 fair_wait(u64 mutex, u32 mgen, u32 flags) {
    std::unique_lock l(g_fairmu); auto &p = g_fair[mutex]; if (!p) p = std::make_unique<Fair>(); Fair &f = *p; const u32 seq = mgen & ~0xffu; const bool first = (flags & 0x1c0) == 0x80; f.waiting++;
    f.cv.wait(l, [&] { if (first) { if (!f.any) return false; f.any--; return true; } auto i = std::find(f.granted.begin(), f.granted.end(), seq); if (i == f.granted.end()) return false; f.granted.erase(i); return true; });
    if (--f.waiting == 0 && f.granted.empty() && !f.any) g_fair.erase(mutex); return seq | 3;
}
void fair_drop(u64 mutex, u32 ugen, u32 flags) { std::lock_guard l(g_fairmu); auto &p = g_fair[mutex]; if (!p) p = std::make_unique<Fair>(); if ((flags & 0x1c0) == 0x80) p->any++; else p->granted.push_back((ugen & ~0xffu) + 0x100); p->cv.notify_all(); }

// ---- psynch: the kernel's part of read/write locks, after Apple's kern_synch.c. Numbers are 24 bits above 8 flag bits ----------
struct RwWait { u32 seq, bits; bool write, granted; };
struct Rw { std::vector<RwWait *> q; u32 next = 1, last = 1, lastunlock = 0x80; bool guard = false, initcleared = false; u32 pcount = 0, plseq = 0, psseq = 1; std::condition_variable cv; };
static std::mutex g_rwmu; static std::map<u64, std::unique_ptr<Rw>> g_rw;
static bool before(u32 a, u32 b) { return (i32)(a - b) < 0; }
static bool rw_init(Rw &r, u32 lgen) { if (!(lgen & 0x80)) return false; if (!r.initcleared) { r.next = r.last = 1; r.lastunlock = 0x80; r.guard = false; r.pcount = 0; r.plseq = 0; r.psseq = 1; r.initcleared = true; } return true; }
static u32 rw_grant(Rw &r, u32 rw_wc, RwWait *self) {    // the next writer, or all readers in front of it. self: arrives now, not in the queue yet
    std::vector<RwWait *> all = r.q; if (self) all.push_back(self); r.last = rw_wc; r.lastunlock = rw_wc & ~0xffu; r.guard = false; if (all.empty()) return 0;
    RwWait *lw = nullptr, *lr = nullptr; u32 writers = 0; for (RwWait *w : all) { RwWait *&l = w->write ? lw : lr; if (!l || before(w->seq, l->seq)) l = w; writers += w->write; }
    u32 bits; std::vector<RwWait *> go; if (lr && (!lw || before(lr->seq, lw->seq))) { for (RwWait *w : all) if (!w->write && (!lw || before(w->seq, lw->seq))) go.push_back(w); bits = (lw ? 5u : 0u) + ((u32)go.size() << 8); if (!lw) r.guard = true; }
    else { go.push_back(lw); bits = 0x100 | 3 | (writers > 1 ? 4 : 0); }
    r.next = (rw_wc & ~0xffu) + bits; for (RwWait *w : go) { w->bits = bits; w->granted = true; std::erase(r.q, w); } r.cv.notify_all(); return bits;
}
u32 rw_wait(u64 lock, u32 lgen, u32 rw_wc, bool write) {
    std::unique_lock l(g_rwmu); auto &p = g_rw[lock]; if (!p) p = std::make_unique<Rw>(); Rw &r = *p; rw_init(r, lgen); RwWait w{lgen & ~0xffu, 0, write, false};
    if (!write && r.guard && !(rw_wc & 4) && !(lgen & 4) && (!before(r.next, rw_wc) || !before(r.last, rw_wc))) { r.next += 0x100; return 0x100 | (r.next & 0xff) | 0x40; }
    if (r.pcount && !before(r.plseq, w.seq) && --r.pcount == 0) { const u32 s = r.psseq; r.plseq = 0; r.psseq = 1; r.initcleared = false; rw_grant(r, s, &w); if (w.granted) return w.bits; }
    r.q.push_back(&w); r.cv.wait(l, [&] { return w.granted; }); return w.bits;
}
u32 rw_drop(u64 lock, u32 lgen, u32 ugen, u32 rw_wc) {
    std::lock_guard l(g_rwmu); auto &p = g_rw[lock]; if (!p) p = std::make_unique<Rw>(); Rw &r = *p; const bool init = rw_init(r, lgen); if (r.lastunlock != 0x80 && before(ugen, r.lastunlock)) return 0;
    const u32 cur = lgen & ~0xffu, diff = (cur - (ugen & ~0xffu)) >> 8; u32 n = 0; for (RwWait *w : r.q) n += !before(cur, w->seq);
    if (n == 0 || n < diff) { if (r.psseq & 1 || !before(rw_wc, r.psseq)) { r.pcount = diff - n; r.plseq = cur; r.psseq = rw_wc; return lgen; } return 0; }    // some are still on their way here: the last to arrive hands out the lock
    if (init) r.initcleared = false; r.pcount = 0; r.plseq = 0; r.psseq = 1; return rw_grant(r, rw_wc, nullptr);
}

// ---- psynch: the kernel's part of condition variables, same source. Signals may arrive before their waiter does ----------------
struct CvE { u32 seq; int state, count; u32 thread, ret; bool done; };     // state 0: a waiting thread, 1: signals sent ahead, 2: a broadcast sent ahead
struct Cv { std::list<CvE *> q; u32 L = 0, U = 0, S = 0; bool zeroed = true; std::condition_variable cv; };
static std::mutex g_cvmu; static std::map<u64, std::unique_ptr<Cv>> g_cv;
static Cv &cv_at(u64 a, u32 l, u32 u, u32 s) {
    auto &p = g_cv[a]; if (!p) p = std::make_unique<Cv>(); Cv &c = *p; if (c.zeroed) { c.L = l; c.U = u; c.S = s; c.zeroed = false; return c; }
    if (before(c.L, l)) c.L = l; if (before(c.U, u)) c.U = u; if (s & 1 && before(c.S, s)) c.S = s; return c;
}
static void cv_wake(Cv &c, CvE *e, u32 ret) { c.q.remove(e); e->ret = ret; e->done = true; }
static void cv_put(Cv &c, CvE *e) { auto i = c.q.begin(); while (i != c.q.end() && !before(e->seq, (*i)->seq)) ++i; c.q.insert(i, e); }
static void cv_free(Cv &c, u32 upto, bool all) { while (!c.q.empty()) { CvE *e = c.q.front(); if (!all && before(upto | 0xff, e->seq)) break; if (e->state == 0) cv_wake(c, e, 0x100 | 0x40 | 0x20); else { c.q.pop_front(); delete e; } } }
static bool cv_fake(Cv &c) { for (CvE *e : c.q) if (e->state == 0) return false; return !c.q.empty(); }
static void cv_fix(Cv &c, u32 &bits) { if (!((c.L ^ c.S) & ~0xffu)) { cv_free(c, c.L, false); c.L = c.U = c.S = 0; c.zeroed = true; bits |= 1; } else if (cv_fake(c)) bits |= 2; }
static u32 cv_broad(Cv &c, u32 upto) {
    u32 bits = 0; for (auto i = c.q.begin(); i != c.q.end();) { CvE *e = *i++; if (before(upto, e->seq)) break; if (e->state == 0) { cv_wake(c, e, 0x20); bits += 0x100; } else { c.q.remove(e); delete e; } }
    if ((c.L ^ c.S) & ~0xffu && (i32)((c.L & ~0xffu) - (c.S & ~0xffu)) != 0) cv_put(c, new CvE{upto, 2, 1, 0, 0, false}); return bits;
}
int cv_signal(u64 a, u64 ls, u32 ugen, u32 thread, bool all, u32 &out) {
    std::lock_guard l(g_cvmu); const u32 L = (u32)ls, S = ls >> 32, upto = L & ~0xffu, from = (ugen & ~0xffu) + 0x100; if ((!thread && before(upto, from)) || before(upto, S & ~0xffu)) return 22;
    Cv &c = cv_at(a, L, ugen, S); u32 bits = 0;
    if (!all && (c.L ^ c.S) & ~0xffu) { CvE *hit = nullptr;
        if (thread) { for (CvE *e : c.q) if (e->state == 0 && e->thread == thread) hit = e; if (!hit || before(upto, hit->seq) || before(hit->seq, from)) all = true; else { cv_wake(c, hit, 0x20); bits += 0x100; } }
        else { for (CvE *e : c.q) { if (e->state != 2 && before(upto, e->seq)) break; if (e->state) { if (before(e->seq, upto)) continue; hit = e; break; } if (!before(e->seq, from)) { hit = e; break; } if (!hit) hit = e; }
            if (!hit) cv_put(c, new CvE{upto, 1, 1, 0, 0, false}); else if (hit->state == 1) hit->count++; else if (hit->state == 0) { if (before(hit->seq, from)) all = true; else { cv_wake(c, hit, 0x20); bits += 0x100; } } } }
    if (all) bits |= cv_broad(c, upto); c.S += bits & ~0xffu; cv_fix(c, bits); out = bits; c.cv.notify_all(); return 0;
}
int cv_wait(u64 a, u64 ls, u32 ugen, u64 mutex, u64 mugen, u32 flags, i64 sec, u32 nsec, u32 thread, u32 &out) {
    const u32 L = (u32)ls, S = ls >> 32, seq = L & ~0xffu; if (!before(S & ~0xffu, seq)) return 22; if (mutex) fair_drop(mutex, mugen >> 32, flags);
    std::unique_lock l(g_cvmu); Cv &c = cv_at(a, L, ugen, S); CvE *k = nullptr; for (CvE *e : c.q) if (!before(e->seq, seq)) { k = e->state == 0 ? nullptr : e; break; }
    if (k) { u32 bits = 0; if (k->state == 1) { if (k->seq == seq) { if (--k->count == 0) { c.q.remove(k); delete k; } } else bits |= cv_broad(c, k->seq); } bits += 0x100; c.S += 0x100; cv_fix(c, bits); out = bits; c.cv.notify_all(); return 0; }
    CvE me{seq, 0, 0, thread, 0, false}; cv_put(c, &me); nsec &= 0x3fffffff; auto ready = [&] { return me.done; };
    if (sec || nsec) c.cv.wait_for(l, std::chrono::nanoseconds(std::min<i64>(sec, 1000000000) * 1000000000 + nsec), ready); else sleep_on(c.cv, l, ready);
    if (me.done) { out = me.ret & 0x40 ? 0x101 : 0; return 0; }
    c.q.remove(&me); int e = 60; c.S += 0x100; if (!((c.L ^ c.S) & ~0xffu)) { e |= 0x100; cv_free(c, 0, true); c.L = c.U = c.S = 0; c.zeroed = true; c.cv.notify_all(); } else if (cv_fake(c)) e |= 0x200; return e;
}
void cv_clear(u64 a, u32 upto) { std::lock_guard l(g_cvmu); auto i = g_cv.find(a); if (i != g_cv.end()) { cv_free(*i->second, upto & ~0xffu, false); i->second->cv.notify_all(); } }
