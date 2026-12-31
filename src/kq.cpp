// Event queues (kqueue) and the kernel's side of work queues. A queue is an ordinary one behind a descriptor, the
// process's work queue one, or a "workloop" (one per serial queue of libdispatch, named by a 64-bit id).
#include "ipc.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <deque>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <set>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
int bsd_error(int host_errno); int mac_signal(int host); int host_signal(int mac);
struct Kev { u64 ident; i16 filter; u16 flags; i32 qos; u64 udata; u32 fflags, xflags; i64 data; u64 ext[4]; };
static_assert(sizeof(Kev) == 72);
enum : u16 { ADD = 1, DEL = 2, ENABLE = 4, DISABLE = 8, ONESHOT = 16, CLEAR = 32, RECEIPT = 64, DISPATCH = 128, SPECIFIC = 256, VANISHED = 512, EVERR = 0x4000, EVEOF = 0x8000 };
enum : u32 { F_IMMEDIATE = 1, F_ERRORS = 2, F_STACK = 8, F_WORKQ = 0x20, F_WORKLOOP = 0x400, F_MUST = 0x20000, F_MUSTNOT = 0x40000 };
enum : u32 { WL_REQUEST = 1, WL_WAIT = 4, WL_WAKE = 8, WL_IPC = 0x80000000u, WL_END = 0x20, WL_DISCOVER = 0x80, WL_IGNORE = 0x100 };
struct Kq; struct Knote { Kev k; Kq *kq; u64 serial; bool enabled = true, active = false, gone = false, defer = false, woken = false; u32 waiters = 0; u32 off = 0, told = 0; i64 odata = 0; u16 oflags = 0; Port *port = nullptr; int fd = -1; u64 when = 0; };
struct Kq { int type = 0, fd = -1; u64 id = 0; std::list<Knote *> notes; std::condition_variable_any cv; std::set<u32> asked; bool manager = false; u32 owner = 0, server = 0; };
static std::recursive_mutex g_mu; static std::map<int, Kq *> g_files; static std::map<u64, Kq *> g_loops; static Kq g_wq{.type = 1};
static std::map<u64, Knote *> g_live; static u64 g_serial;
static void schedule(Kq *q);

// ---- helper threads: Linux descriptors and timers in one, news about ports in the other ------------------------------------
static int g_ep = -1, g_kick = -1; static std::multimap<u64, std::pair<u64, Port *>> g_timers;   // when -> (event note, or a timer port)
static std::atomic<u32> g_sig[65]; static std::atomic<bool> g_sigany;
static void fire(Knote *n) { n->active = true; schedule(n->kq); }
static u64 now_ns() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ull + t.tv_nsec; }
static void kick() { u64 one = 1; if (g_kick >= 0) (void)!write(g_kick, &one, 8); }
static u64 timer_step(Knote *n) { const u32 f = n->k.fflags; u64 v = n->k.data; return f & 0x100 ? v * 125 / 3 : f & 1 ? v * 1000000000 : f & 2 ? v * 1000 : f & 4 ? v : v * 1000000; }
static void timer_arm(Knote *n) {
    for (auto i = g_timers.begin(); i != g_timers.end();) if (i->second.first == n->serial) i = g_timers.erase(i); else ++i;
    u64 d = timer_step(n), at; if (n->k.fflags & 8) { if (n->k.fflags & 0x100) { u64 m = mach_now(), v = n->k.data; at = now_ns() + (v > m ? (v - m) * 125 / 3 : 0); } else { timespec r; clock_gettime(CLOCK_REALTIME, &r); u64 w = r.tv_sec * 1000000000ull + r.tv_nsec; at = now_ns() + (d > w ? d - w : 0); } } else at = now_ns() + d;
    n->when = at; g_timers.insert({at, {n->serial, nullptr}}); kick();
}
// Linux calls a TCP socket that was never connected "hung up"; to iOS it is only not ready yet. Such a watch rests until sock_started, which the connect call sends.
static std::atomic<bool> g_started[5000];
static bool resting(Knote *n) { if (n->k.filter > -1 || n->k.filter < -2 || n->k.ident >= 5000 || g_started[n->k.ident]) return false; tcp_info i{}; socklen_t k = sizeof i; return !getsockopt(n->fd, IPPROTO_TCP, TCP_INFO, &i, &k) && i.tcpi_state == TCP_CLOSE; }
static void rearm(Knote *n);
// The socket filter (-13): connected, closed for reading or writing, reset. Each state is told once; an error is kept for the program's own SO_ERROR question.
int bsd_error(int); static std::atomic<int> g_error[5000];
int sock_error(int fd) { return fd >= 0 && fd < 5000 ? g_error[fd].exchange(0) : 0; }
static u32 sock_state(Knote *n) {
    enum { RESET = 1, READ = 2, WRITE = 4, TIME = 8, RESUME = 0x80, UP = 0x800, DOWN = 0x1000 }; const u64 fd = n->k.ident; if (fd >= 5000) return 0; tcp_info i{}; socklen_t k = sizeof i; u32 s = RESUME;
    if (getsockopt(n->fd, IPPROTO_TCP, TCP_INFO, &i, &k)) { sockaddr_storage a; k = sizeof a; return s | (!getpeername(n->fd, (sockaddr *)&a, &k) ? UP : 0u); }
    switch (i.tcpi_state) { case TCP_ESTABLISHED: s |= UP; break; case TCP_CLOSE_WAIT: s |= UP | READ; break; case TCP_FIN_WAIT1: case TCP_FIN_WAIT2: s |= UP | WRITE; break; case TCP_CLOSING: case TCP_LAST_ACK: case TCP_TIME_WAIT: s |= UP | READ | WRITE; break;
    case TCP_CLOSE: if (g_started[fd]) { s |= DOWN | READ | WRITE; int x = 0; k = 4; if (!getsockopt(n->fd, SOL_SOCKET, SO_ERROR, &x, &k) && x) g_error[fd] = bsd_error(x); x = g_error[fd]; if (x == 54) s |= RESET; if (x == 60) s |= TIME; } }
    return s; }
static bool sock_news(Knote *n) { return sock_state(n) & n->k.fflags & ~n->told; }
void sock_new(int fd) { if (fd >= 0 && fd < 5000) { g_started[fd] = false; g_error[fd] = 0; } }
void sock_started(int fd) { if (fd < 0 || fd >= 5000) return; std::lock_guard l(g_mu); g_started[fd] = true; for (auto &[s, n] : g_live) if ((int)n->k.ident == fd && (n->k.filter == -1 || n->k.filter == -2 || n->k.filter == -13) && n->fd >= 0 && !n->active) rearm(n); }
static void events_thread() {
    for (;;) {
        int ms = -1; { std::lock_guard l(g_mu); if (!g_timers.empty()) { u64 n = now_ns(), w = g_timers.begin()->first; ms = w <= n ? 0 : (int)std::min<u64>((w - n + 999999) / 1000000, 1 << 30); } }
        epoll_event ev[32]; int c = epoll_wait(g_ep, ev, 32, ms); std::vector<Port *> ports;
        { std::lock_guard l(g_mu);
        for (int i = 0; i < c; i++) { if (!ev[i].data.u64) { u64 x; (void)!read(g_kick, &x, 8); continue; } auto f = g_live.find(ev[i].data.u64); if (f == g_live.end()) continue; Knote *n = f->second; n->oflags = 0;
            if (n->k.filter == -5) { siginfo_t si{}; waitid(P_PID, n->k.ident, &si, WEXITED | WNOWAIT | WNOHANG); n->off |= 0x80000000u | (n->k.fflags & 0x04000000); n->odata = si.si_code == CLD_EXITED ? (si.si_status & 255) << 8 : mac_signal(si.si_status); n->oflags = EVEOF; Locked k; auto s = SH->spaces->find(n->k.ident); if (s != SH->spaces->end()) space_destroy(s->second); }
            else if (n->k.filter == -13) { if (!sock_news(n)) { if (g_started[n->k.ident] && !(ev[i].events & (EPOLLHUP | EPOLLERR))) rearm(n); continue; } }
            else if (ev[i].events & (EPOLLHUP | EPOLLRDHUP | EPOLLERR)) { if ((ev[i].events & EPOLLHUP) && resting(n)) continue; pollfd p{n->fd, short(n->k.filter == -2 ? POLLOUT : POLLIN | POLLRDHUP), 0}; if (n->k.filter >= -2 && !poll(&p, 1, 0)) { rearm(n); continue; } n->oflags = EVEOF; } fire(n); }
        if (g_sigany.exchange(false)) for (int s = 1; s < 65; s++) if (u32 k = g_sig[s].exchange(0)) for (auto &[ser, n] : g_live) if (n->k.filter == -6 && (int)n->k.ident == mac_signal(s)) { n->odata += k; fire(n); }
        for (u64 t = now_ns(); !g_timers.empty() && g_timers.begin()->first <= t;) { auto [ser, p] = g_timers.begin()->second; g_timers.erase(g_timers.begin()); if (p) { ports.push_back(p); continue; }
            auto f = g_live.find(ser); if (f == g_live.end()) continue; Knote *n = f->second; n->odata++; if (!(n->k.flags & ONESHOT) && !(n->k.fflags & 8)) { u64 d = std::max<u64>(timer_step(n), 100000); n->when += d; if (n->when < t) n->when = t + d; g_timers.insert({n->when, {ser, nullptr}}); } fire(n); } }
        for (Port *p : ports) { Locked l; Msg *m = sh_new<Msg>(); *m = {}; m->size = 48; m->body = (u8 *)sh_alloc(24); memset(m->body, 0, 24); post(p, m); port_unref(p); }
    }
}
// Memory is short (-14): 1 no longer, 2 a warning, 4 critical. Sent by whoever changes SH->memlevel and then memseq and every program's evseq.
static void news_thread() {
    u32 told = __atomic_load_n(&SH->memseq, 5); u32 execs = 0; bool first = true;
    for (;;) { u32 seq = __atomic_load_n(&g_space->evseq, 5); std::vector<Port *> ps;
        if (const u32 m = __atomic_load_n(&SH->memseq, 5); m != told) { told = m; const u32 v = SH->memlevel; std::lock_guard l(g_mu); std::set<Kq *> qs; for (auto &[s, n] : g_live) if (n->k.filter == -14 && (n->k.fflags & v)) { n->off = n->k.fflags & v; n->active = true; qs.insert(n->kq); } for (Kq *q : qs) schedule(q); }
        std::vector<i32> ex; u32 at = 0; { Locked l; const u32 e = SH->execseq; if (first) { first = false; execs = e - std::min(e, 256u); } if (e - execs > 256) execs = e - 256; at = execs; while (execs != e) ex.push_back(SH->execs[execs++ % 256]); }   // processes that became another program (-5, NOTE_EXEC)
        if (!ex.empty()) { std::lock_guard l(g_mu); std::set<Kq *> qs; for (auto &[s, n] : g_live) if (n->k.filter == -5 && (n->k.fflags & 0x20000000)) for (u32 i = 0; i < ex.size(); i++) if (ex[i] == (i32)n->k.ident && (i32)(at + i - n->told) >= 0) { n->off |= 0x20000000; n->active = true; qs.insert(n->kq); } for (Kq *q : qs) schedule(q); }
        { Locked l; ps.assign(g_space->events.begin(), g_space->events.end()); g_space->events.clear(); }
        if (!ps.empty()) { std::lock_guard l(g_mu); std::set<Kq *> qs; for (auto &[s, n] : g_live) if (n->port && std::find(ps.begin(), ps.end(), n->port) != ps.end()) { n->active = true; qs.insert(n->kq); } for (Kq *q : qs) schedule(q); }
        if (!ps.empty()) { Locked l; for (Port *p : ps) port_unref(p); continue; }
        futex_wait(&g_space->evseq, seq, nullptr); }
}
static void quiet_thread(void (*f)()) { sigset_t a, o; sigfillset(&a); for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigdelset(&a, s); pthread_sigmask(SIG_SETMASK, &a, &o); std::thread(f).detach(); pthread_sigmask(SIG_SETMASK, &o, nullptr); }
static void need_events() { static bool on; if (on) return; on = true; g_ep = fcntl(epoll_create1(EPOLL_CLOEXEC), F_DUPFD_CLOEXEC, 5000); g_kick = fcntl(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), F_DUPFD_CLOEXEC, 5000); epoll_event e{EPOLLIN, {.u64 = 0}}; epoll_ctl(g_ep, EPOLL_CTL_ADD, g_kick, &e); quiet_thread(events_thread); }
static void need_news() { static bool on; if (!on) { on = true; quiet_thread(news_thread); } }
bool timer_port_arm(Port *p, u64 when) {          // takes over the reference
    std::lock_guard l(g_mu); need_events(); for (auto i = g_timers.begin(); i != g_timers.end();) if (i->second.second == p) { i = g_timers.erase(i); Locked k; port_unref(p); } else ++i;
    if (!when) { Locked k; port_unref(p); return false; } u64 m = mach_now(); g_timers.insert({now_ns() + (when > m ? (when - m) * 125 / 3 : 0), {0, p}}); kick(); return true;
}
void port_news(Port *s) { if (s->watched && s->rspace == g_space) { port_ref(s); s->rspace->events.push_back(s); s->rspace->evseq++; futex_wake(&s->rspace->evseq); } s->seq++; futex_wake(&s->seq); }
void signal_seen(int host) { g_sig[host]++; g_sigany = true; u64 one = 1; if (g_kick >= 0) (void)!write(g_kick, &one, 8); }
bool signal_watched(int mac) { std::lock_guard l(g_mu); for (auto &[s, n] : g_live) if (n->k.filter == -6 && (int)n->k.ident == mac) return true; return false; }

// ---- notes -----------------------------------------------------------------------------------------------------------------
static Knote *find(Kq *q, const Kev &k) { for (Knote *n : q->notes) if (n->k.ident == k.ident && n->k.filter == k.filter && ((n->k.flags & SPECIFIC) == (k.flags & SPECIFIC)) && (!(k.flags & SPECIFIC) || n->k.udata == k.udata)) return n; return nullptr; }
static void drop(Knote *n) {
    n->gone = true; g_live.erase(n->serial); n->kq->notes.remove(n); if (n->fd >= 0) { epoll_ctl(g_ep, EPOLL_CTL_DEL, n->fd, nullptr); close(n->fd); n->fd = -1; }
    if (n->port) { Locked l; Port *p = n->port; n->port = nullptr; bool more = false; for (auto &[s, m] : g_live) more |= m->port == p; if (!more) p->watched = false; port_unref(p); }
    if (n->waiters) { n->woken = true; n->kq->cv.notify_all(); } else delete n;
}
static int watch_fd(Knote *n, u32 events, int src) {
    need_events(); n->fd = src >= 0 ? src : fcntl((int)n->k.ident, F_DUPFD_CLOEXEC, 5000); if (n->fd < 0) return EBADF; epoll_event e{events | EPOLLONESHOT, {.u64 = n->serial}};
    if (epoll_ctl(g_ep, EPOLL_CTL_ADD, n->fd, &e)) { if (errno == EPERM) { n->active = true; return 0; } return errno; } return 0;
}
static void rearm(Knote *n) { if (n->fd >= 0) { epoll_event e{(n->k.filter == -13 ? (n->k.fflags & ~n->told & 0x800 ? (u32)EPOLLOUT : 0u) | (n->k.fflags & ~n->told & 2 ? (u32)EPOLLRDHUP : 0u) : n->k.filter == -2 ? EPOLLOUT : EPOLLIN | (n->k.filter == -5 ? 0u : (u32)EPOLLRDHUP)) | (u32)EPOLLONESHOT, {.u64 = n->serial}}; if (epoll_ctl(g_ep, EPOLL_CTL_MOD, n->fd, &e)) n->active = true; } }
extern std::atomic<bool> g_noted[5000];
static int attach(Knote *n) {                     // a Linux errno, or 0
    if ((n->k.filter >= -2 || n->k.filter == -4 || n->k.filter == -13) && n->k.ident < 5000) g_noted[n->k.ident] = true;
    switch (n->k.filter) {
    case -1: return watch_fd(n, EPOLLIN | EPOLLRDHUP, -1); case -2: return watch_fd(n, EPOLLOUT, -1);
    case -13: { if (n->k.ident >= 5000) return EBADF; const int e = watch_fd(n, EPOLLOUT | EPOLLRDHUP, -1); if (!e && sock_news(n)) n->active = true; return e; }
    case -5: { if (n->k.fflags & 0x20000000) { need_news(); Locked l; g_space->execwatch = true; n->told = SH->execseq; } int p = syscall(SYS_pidfd_open, (pid_t)n->k.ident, 0); if (p < 0) return ESRCH; int h = fcntl(p, F_DUPFD_CLOEXEC, 5000); close(p); return watch_fd(n, EPOLLIN, h); }
    case -6: need_events(); { extern void signal_listen(int); signal_listen(n->k.ident); } return 0;
    case -7: need_events(); timer_arm(n); return 0;
    case -8: { need_news(); Locked l; Port *p = lookup(g_space, n->k.ident, T_RECV | T_SET); if (!p) return ENOENT; port_ref(p); n->port = p; p->watched = true; if (p->kind == K_SET) { for (Port *m : p->members) n->active |= m->head != nullptr; } else n->active = p->head; return 0; }
    case -14: need_news(); return 0;
    case -10: n->off = n->k.fflags & 0xffffff; if (n->k.fflags & 0x01000000) n->active = true; n->odata = n->k.data; return 0;
    }
    if (g_trace) logf("  event filter %d: accepted, never fires", n->k.filter); return 0;
}
static int workloop_update(Kq *q, Knote *n, Kev &k, Thread &t) {   // ext: lane, address, mask, value. Apple's rules for a workloop's state word: ESTALE and EOWNERDEAD as Apple numbers
    if (k.fflags & WL_IPC) { if (k.ext[1]) { u64 v = __atomic_load_n((u64 *)k.ext[1], 5); u64 want = k.ext[3]; k.ext[3] = v; if ((v & k.ext[2]) != (want & k.ext[2])) return 70; } return 0; }
    u32 owner = q->owner; int err = 0;
    if (k.ext[1]) { u64 v = __atomic_load_n((u64 *)k.ext[1], 5), want = k.ext[3]; k.ext[3] = v; if ((v & k.ext[2]) != (want & k.ext[2])) err = 70; else if (k.fflags & WL_DISCOVER) { u32 o = (u32)v & ~3u; if (o) { Locked l; if (lookup(g_space, o | 3, T_SEND)) owner = o | 3; else err = 105; } } }
    if ((k.fflags & WL_END) && owner == t.port) owner = 0;
    if (!err && (k.fflags & WL_WAKE) && n) { n->woken = true; q->cv.notify_all(); }
    if (owner == q->server) owner = 0; if (owner != q->owner) { q->owner = owner; }
    return err;
}
static int change(Kq *q, Kev &k, Thread &t, Knote **waiton) {      // one change; returns an Apple errno
    Knote *n = find(q, k); if (g_trace > 1) logf("  change ident %lx filter %d flags %x fflags %x qos %x udata %lx data %lx ext %lx %lx %lx", k.ident, k.filter, k.flags, k.fflags, k.qos, k.udata, k.data, k.ext[0], k.ext[1], k.ext[2]);
    if (!n) {
        if (!(k.flags & ADD)) return 2; if (k.flags & DEL) return 0;
        n = new Knote{}; n->k = k; n->k.flags &= ~(ADD | ENABLE | DISABLE | RECEIPT); n->kq = q; n->serial = ++g_serial; n->enabled = !(k.flags & DISABLE);
        if (k.filter == -17) { int e = workloop_update(q, n, k, t); if (e) { delete n; schedule(q); return e == 70 && (k.fflags & WL_IGNORE) ? 0 : e; } q->notes.push_back(n); g_live[n->serial] = n; if (k.fflags & WL_REQUEST) { n->k.flags |= CLEAR; n->active = true; } else if ((k.fflags & WL_WAIT) && !n->woken) *waiton = n; schedule(q); return 0; }
        q->notes.push_back(n); g_live[n->serial] = n; int e = attach(n); if (e) { if (g_trace) logf("  event on %#lx, filter %d: %s", k.ident, k.filter, strerror(e)); drop(n); return bsd_error(e); }
        if (n->active) schedule(q); return 0;
    }
    if (k.filter == -17) {
        int e = workloop_update(q, n, k, t); if (e) { schedule(q); return e == 70 && (k.fflags & WL_IGNORE) ? 0 : e; }
        n->k.fflags = (n->k.fflags & ~0x1f0u) | k.fflags; if (k.qos) n->k.qos = k.qos; memcpy(n->k.ext, k.ext, 32); n->k.udata = k.udata;
        if (k.flags & DEL) { drop(n); schedule(q); return 0; } if (k.fflags & WL_REQUEST) n->active = true; else if ((k.fflags & WL_WAIT) && !(n->k.fflags & WL_WAKE) && !n->woken) *waiton = n; schedule(q); return 0;
    }
    if (k.flags & DEL) { if ((n->k.flags & (DISPATCH | SPECIFIC)) == (DISPATCH | SPECIFIC) && !n->enabled && !(k.flags & ENABLE)) { n->defer = true; return 36; } drop(n); return 0; }
    if (n->defer) { if (k.flags & ENABLE) { n->enabled = true; n->active = true; schedule(q); } return 0; }
    if (k.filter == -10) { u32 op = k.fflags & 0xc0000000, f = k.fflags & 0xffffff; n->off = op == 0x40000000 ? n->off & f : op == 0x80000000 ? n->off | f : op == 0xc0000000 ? f : n->off; if (k.flags & ADD || k.fflags & 0x01000000) n->odata = k.data; if (k.fflags & 0x01000000) n->active = true; if (k.udata) n->k.udata = k.udata; }
    else if (k.flags & ADD) { n->k.udata = k.udata; n->k.fflags = k.fflags; n->k.data = k.data; n->k.qos = k.qos; memcpy(n->k.ext, k.ext, 32); if (k.filter == -7) { n->active = false; n->odata = 0; timer_arm(n); } }
    else if (k.filter == -8 && k.fflags) n->k.fflags = k.fflags;
    if (k.flags & DISABLE) n->enabled = false; if (k.flags & ENABLE) { n->enabled = true; if (n->fd >= 0 && !n->active) rearm(n); }
    schedule(q); return 0;
}
// Takes what is ready into out. For the work queue one, only notes of the class `only`.
static u32 note_class(const Knote *n) { return n->k.qos & 0x02000000 ? 0x100000 : 0x4000 | std::max(1, __builtin_ffs((n->k.qos >> 8) & 0x3fff)) | (n->k.qos < 0 ? 0x10000 : 0); }
static int collect(Kq *q, Kev *out, int max, u32 only, u64 data, u64 *resid, bool down, Thread &t) {
    int c = 0; std::vector<Knote *> v(q->notes.begin(), q->notes.end());
    for (Knote *n : v) { if (c >= max) break; if (!n->active || !n->enabled || (only && note_class(n) != only)) continue; if (n->k.filter == -17 && q->owner) continue;
        Kev &o = out[c];
        if (n->defer) { o = {n->k.ident, n->k.filter, (u16)(DISPATCH | SPECIFIC | ONESHOT | DEL), n->k.qos, n->k.udata}; c++; drop(n); continue; }   // the last event: "gone now"
        // Ready for as long as nobody has read it: a program may ask twice, and count on the second answer only (mDNSResponder does)
        const bool level = q->type == 0 && n->fd >= 0 && (n->k.filter == -1 || n->k.filter == -2) && !(n->k.flags & (CLEAR | DISPATCH | ONESHOT));
        Kev e = n->k; e.fflags = n->k.filter == -17 ? n->k.fflags : n->off; e.data = n->odata; e.flags = (e.flags & ~VANISHED) | n->oflags; bool still = false;
        if (n->k.filter == -8) { Msg *m = nullptr; u32 big = 0; Port *from = nullptr; e.ext[3] = 0; e.fflags = 0; e.data = 0; const u64 opt = n->k.fflags; bool dead;
            u64 buf = e.ext[0]; u64 cap = e.ext[1]; const bool own = !cap; if (own) cap = resid ? *resid : 0;
            { Locked l; dead = n->port->dead; if (!dead) { m = take(n->port, opt & 2 ? (cap > 112 ? cap - 112 : 0) : 0, own || (opt & 4) || !(opt & 2), &big, &from, opt); if (m && !(opt & 2)) abort(); if (big && !m) e.data = from->rname; still = from && (from->head || n->port->kind == K_SET); } }
            if (dead) { if (n->k.flags & VANISHED) e = {n->k.ident, n->k.filter, (u16)(DISPATCH | SPECIFIC | ONESHOT | VANISHED), n->k.qos, n->k.udata}; else e.flags |= EVEOF | ONESHOT; }
            else if (m) { u32 tot = 0, au = 0; const u64 need = msg_wire_size(m, opt) + m->auxsize; const i32 mid = m->id;
                if (own) { *resid -= need; buf = down ? data + *resid : data; if (!down) data += need; e.ext[0] = buf; }
                const u32 body = msg_wire_size(m, opt); msg_receive_into(t, m, buf, body, buf + body, need - body, opt, &tot, &au); e.ext[1] = tot; e.ext[3] = au; e.ext[2] = 0; if (g_trace) logf("  event: message %d on %#lx", mid, n->k.ident); }
            else if (big) { if (opt & 2) { e.fflags = 0x10004004; e.ext[1] = big; } still = true; }
            else { n->active = false; continue; } }
        else if (n->k.filter == -1) { int k = 0; if (ioctl(n->fd, FIONREAD, &k)) k = 1; e.data = k; pollfd p{n->fd, short(level ? POLLIN | POLLRDHUP : POLLIN), 0}; poll(&p, 1, 0); if (p.revents & POLLRDHUP) { n->oflags |= EVEOF; e.flags |= EVEOF; } if (!p.revents && !n->oflags) { n->active = false; rearm(n); continue; } if (e.data == 0 && !(n->oflags & EVEOF)) e.data = 1; }
        else if (n->k.filter == -2) { e.data = 65536; pollfd p{n->fd, POLLOUT, 0}; if (level) { poll(&p, 1, 0); if (!p.revents && !n->oflags) { n->active = false; rearm(n); continue; } } }
        else if (n->k.filter == -13) { const u32 s = sock_state(n); if (!(s & n->k.fflags & ~n->told)) { n->active = false; rearm(n); continue; } e.fflags = s & n->k.fflags; n->told |= e.fflags; e.data = g_error[n->k.ident] ? g_error[n->k.ident].load() : (s & 0x800 ? 1 : 0) | (s & 0x1000 ? 2 : 0); if (g_error[n->k.ident]) e.flags |= EVEOF; }
        o = e; c++; if (level) { auto i = std::find(q->notes.begin(), q->notes.end(), n); std::rotate(i, std::next(i), q->notes.end()); continue; } n->oflags = 0;   // to the back, so that the others get their turn
        if (n->k.filter == -6 || n->k.filter == -7 || (n->k.flags & CLEAR)) n->odata = 0;
        if (n->k.filter != -17 && (n->k.filter != -10 || (n->k.flags & CLEAR))) n->active = still; if (n->k.filter == -10 && (n->k.flags & CLEAR)) n->off = 0; if (n->k.filter == -17) n->active = false;
        if (n->k.filter == -5) { if (o.fflags & 0x80000000u) o.flags |= ONESHOT; else n->off = 0; }
        if (o.flags & ONESHOT) { if ((n->k.flags & (DISPATCH | SPECIFIC)) == (DISPATCH | SPECIFIC)) { n->defer = true; n->enabled = n->active = false; } else drop(n); } else { if (n->k.flags & DISPATCH) n->enabled = false; else if (n->fd >= 0) rearm(n); }
    }
    return c;
}

// ---- work queues -------------------------------------------------------------------------------------------------------------
struct Req { u32 flags; Kq *kq; };
static std::mutex g_wqmu; static std::deque<Req> g_pending; static int g_idle, g_running; static std::condition_variable g_wqcv;
static const int kNcpu = std::max(2u, std::thread::hardware_concurrency()); constexpr u64 kStack = 512 << 10;
struct Reg { u64 start, wqstart, size; u32 tsd, self; }; extern Reg g_reg; u32 new_thread_port(u32 want = 0);
static void wq_go(Thread &t, bool reuse);
static void push(Req r, bool more) {
    std::lock_guard l(g_wqmu); g_pending.push_back(r);
    if (g_idle >= (int)g_pending.size()) { g_wqcv.notify_one(); return; }
    if (g_running + g_idle < (more ? 512 : kNcpu) || (r.kq && g_running + g_idle < 512)) { g_idle++;
        u64 sz = kPage + kStack + pgup(g_reg.size), a = vm_alloc(sz); os_protect(a, kPage, 0);
        std::thread([a] { Thread t; t.wq = a; t.port = new_thread_port(); u64 pth = a + kPage + kStack; t.tls = pth + g_reg.tsd; *(u64 *)(t.tls + g_reg.self) = t.port; *(u64 *)t.tls = pth; wq_go(t, false); u64 pc = t.jump; t.jump = 0; t.run(pc, t.jump_sp); t_cur = nullptr; }).detach(); }
}
static void schedule(Kq *q) {
    if (q->type == 0) { bool any = false; for (Knote *n : q->notes) any |= n->active && n->enabled; if (any) { u64 one = 1; (void)!write(q->fd, &one, 8); q->cv.notify_all(); } return; }
    if (q->type == 1) { for (Knote *n : q->notes) if (n->active && n->enabled) { u32 c = note_class(n); if (c == 0x100000 && q->manager) continue; if (q->asked.insert(c).second) push({c | 0x80000 | 0x40000, q}, true); } return; }
    if (q->server || q->owner || !q->asked.empty()) return; u32 c = 0; for (Knote *n : q->notes) if (n->active && n->enabled) c = std::max(c, note_class(n) & 0x4fff); if (c) { q->asked.insert(1); push({c | 0x400000 | 0x40000 | 0x10000, q}, true); }
}
static void loop_gone(Kq *q) { if (q->type == 2 && q->notes.empty() && !q->server && q->asked.empty()) { g_loops.erase(q->id); delete q; } }
static bool deliver(Thread &t, Req r, bool reuse) {
    const u64 pth = t.wq + kPage + kStack; u64 list = pth - 256 - 16 * 72 - 16, data = list - 32768 - 64, resid = 32768; int n; list &= ~15ull; data &= ~15ull;
    { std::lock_guard l(g_mu); Kq *q = r.kq;
      if (q->type == 1) { u32 c = r.flags & ~0xc0000u; q->asked.erase(c); if (c == 0x100000) { if (q->manager) return false; } n = collect(q, (Kev *)list, 16, c, data, &resid, true, t); if (!n) return false; if (c == 0x100000) { q->manager = true; t.kqmanager = true; } schedule(q); t.kq = q; }
      else { q->asked.clear(); if (q->server || q->owner) return false; n = collect(q, (Kev *)list, 16, 0, data, &resid, true, t); if (!n) { loop_gone(q); return false; } q->server = t.port; t.kq = q; *(u64 *)(list - 8) = q->id; } }
    { static thread_local u64 last; static thread_local int same; const Kev &e = *(Kev *)list; const u64 key = e.ident ^ (u64)(u16)e.filter << 48 ^ (r.kq->type == 2 ? r.kq->id : 0); same = key == last ? same + 1 : 0; last = key;
      if (same == 3000 && e.filter != -8) logf("iosrun: %s spins: %d events, first filter %d ident %#lx flags %#x fflags %#x data %#lx udata %#lx ext %#lx %#lx %#lx %#lx, queue type %d", g_space->name, n, e.filter, e.ident, e.flags, e.fflags, (u64)e.data, e.udata, (u64)e.ext[0], (u64)e.ext[1], (u64)e.ext[2], (u64)e.ext[3], r.kq->type); }
    if (g_trace) logf("[%lu] work queue thread: %d events%s", t.tid, n, r.kq->type == 2 ? " for a workloop" : "");
    t.setx(0, pth); t.setx(1, t.port); t.setx(2, t.wq + kPage); t.setx(3, list); t.setx(4, r.flags | 0x200000 | (reuse ? 0x20000 : 0)); t.setx(5, n); t.jump = g_reg.wqstart; t.jump_sp = (data + resid) & ~15ull; return true;
}
static void wq_go(Thread &t, bool reuse) {
    { std::lock_guard l(g_wqmu); if (reuse) { g_running--; g_idle++; } }
    for (;;) { Req r; { std::unique_lock l(g_wqmu); sleep_on(g_wqcv, l, [] { return !g_pending.empty(); }); r = g_pending.front(); g_pending.pop_front(); g_idle--; g_running++; }
        if (r.kq) { if (deliver(t, r, reuse)) return; std::lock_guard l(g_wqmu); g_running--; g_idle++; continue; }
        const u64 pth = t.wq + kPage + kStack; t.setx(0, pth); t.setx(1, t.port); t.setx(2, t.wq + kPage); t.setx(3, 0); t.setx(4, r.flags | 0x200000 | (reuse ? 0x20000 : 0)); t.setx(5, 0); t.jump = g_reg.wqstart; t.jump_sp = pth - 256; return; }
}
int workq_kernreturn(Thread &t, u32 op, u64 item, i32 a, u32 pri, i64 &r) {
    switch (op) {
    case 0x10: case 0x80: case 0x400: return 0;
    case 0x20: case 0x30: { u32 q = __builtin_ffs((pri >> 8) & 0x3fff); if (!q) q = 4; for (int i = 0; i < a; i++) push({0x40000 | 0x4000 | q | (pri >> 31 ? 0x10000 : 0) | (op == 0x30 ? 0x1000000 : 0), nullptr}, pri >> 31); return 0; }
    case 0x200: { std::lock_guard l(g_wqmu); r = g_running > kNcpu; return 0; }
    case 4: case 0x40: case 0x100: {
        if (op != 4) { std::lock_guard l(g_mu); Kq *q = (Kq *)t.kq; t.kq = nullptr; std::vector<Kev> ch((Kev *)item, (Kev *)item + std::max(a, 0));
            if (g_trace) for (Kev &k : ch) logf("  gives back filter %d ident %#lx flags %#x fflags %#x", k.filter, k.ident, k.flags, k.fflags);
            for (Kev &k : ch) { Knote *w = nullptr; int e = change(q, k, t, &w); if (e && g_trace) logf("  change at the thread's return (filter %d): error %d", k.filter, e); }
            if (t.kqmanager) { q->manager = false; t.kqmanager = false; } if (q->type == 2) q->server = 0; schedule(q); loop_gone(q); }
        wq_go(t, true); t.jit->HaltExecution(Dynarmic::HaltReason::UserDefined1); return -1; }
    }
    logf("iosrun: work queue call %#x not handled", op); return 22;
}

// ---- the calls -----------------------------------------------------------------------------------------------------------------
int kqueue_new() { std::lock_guard l(g_mu); int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK); if (fd < 0) return -1; Kq *q = new Kq; q->fd = fd; g_files[fd] = q; return fd; }
// A file is closed: what was to be told about it goes too, unless its owner wants to hear of that (VANISHED: libdispatch, whose notes stay as they are).
std::atomic<bool> g_noted[5000];
void kqueue_forget(int fd) {
    if (fd < 0 || fd >= 5000 || !g_noted[fd].exchange(false)) return; std::lock_guard l(g_mu); std::vector<Knote *> v;
    for (auto &[s, n] : g_live) if ((int)n->k.ident == fd && (n->k.filter == -1 || n->k.filter == -2 || n->k.filter == -4 || n->k.filter == -13)) { if (n->k.flags & VANISHED) g_noted[fd] = true; else v.push_back(n); } for (Knote *n : v) drop(n);
}
bool kqueue_close(int fd) { std::lock_guard l(g_mu); auto i = g_files.find(fd); if (i == g_files.end()) return false; Kq *q = i->second; g_files.erase(i); while (!q->notes.empty()) drop(q->notes.front()); q->fd = -1; return true; }
// form 0: struct kevent, 1: kevent64, 2: kevent_qos. Returns the count, or minus an Apple errno.
i64 kevent_call(Thread &t, int form, u64 id, u64 chg, int nch, u64 out, int nout, u64 data, u64 availp, u32 flags, const timespec *ts) {
    static const int size[3] = {32, 48, 72}; auto in = [&](u64 a) { Kev k{}; u8 *p = (u8 *)a; if (form == 2) { memcpy(&k, p, 72); return k; } memcpy(&k.ident, p, 8); memcpy(&k.filter, p + 8, 2); memcpy(&k.flags, p + 10, 2); memcpy(&k.fflags, p + 12, 4); memcpy(&k.data, p + 16, 8); memcpy(&k.udata, p + 24, 8); if (form == 1) memcpy(k.ext, p + 32, 16); return k; };
    auto put = [&](int i, const Kev &k) { u8 *p = (u8 *)out + i * size[form]; if (form == 2) { memcpy(p, &k, 72); return; } memcpy(p, &k.ident, 8); memcpy(p + 8, &k.filter, 2); memcpy(p + 10, &k.flags, 2); memcpy(p + 12, &k.fflags, 4); memcpy(p + 16, &k.data, 8); memcpy(p + 24, &k.udata, 8); if (form == 1) memcpy(p + 32, k.ext, 16); };
    std::unique_lock<std::recursive_mutex> l(g_mu); Kq *q;
    if (flags & F_WORKLOOP) { auto i = g_loops.find(id); if (i == g_loops.end()) { if (flags & F_MUST) return -2; q = new Kq; q->type = 2; q->id = id; g_loops[id] = q; } else { if (flags & F_MUSTNOT) return -17; q = i->second; } }
    else if (flags & F_WORKQ) q = &g_wq; else { auto i = g_files.find((int)id); if (i == g_files.end()) return -9; q = i->second; }
    int c = 0; Knote *w = nullptr;
    for (int i = 0; i < nch; i++) { Kev k = in(chg + i * size[form]); const u16 f = k.flags; int e = change(q, k, t, &w); if (e || (f & RECEIPT)) { if (g_trace && e) logf("  kevent change %d (ident %#lx filter %d flags %#x): error %d", i, k.ident, k.filter, f, e); if (c < nout) { k.flags = f | EVERR; k.data = e; put(c++, k); } else if (e) return -e; } }
    if (w) { w->waiters++; q->cv.wait(l, [&] { return w->woken || w->gone; }); if (--w->waiters == 0 && w->gone) delete w; return c; }
    if (c || !nout || (flags & F_ERRORS)) { if (q->type == 2) loop_gone(q); return c; }
    std::vector<Kev> ev(std::min(nout, 64)); u64 resid = availp ? *(u64 *)availp : 0; const u64 end = ts ? now_ns() + ts->tv_sec * 1000000000ull + ts->tv_nsec : 0;
    u32 only = q->type == 1 ? (t.kqmanager ? 0x100000 : 0) : 0;
    for (;;) {
        c = collect(q, ev.data(), ev.size(), only, data, &resid, flags & F_STACK, t); if (c || (flags & F_IMMEDIATE) || (ts && now_ns() >= end)) break;
        if (q->type == 0) { u64 x; (void)!read(q->fd, &x, 8); } if (ts) q->cv.wait_for(l, std::chrono::nanoseconds(end - now_ns())); else q->cv.wait(l); if (q->fd < 0 && q->type == 0) return -9; }
    if (availp) *(u64 *)availp = resid; if (q->type == 0) { u64 x; (void)!read(q->fd, &x, 8); schedule(q); }
    for (int i = 0; i < c; i++) { put(i, ev[i]); if (g_trace) logf("  event: filter %d ident %#lx flags %#x fflags %#x data %ld", ev[i].filter, ev[i].ident, ev[i].flags, ev[i].fflags, (long)ev[i].data); } return c;
}
