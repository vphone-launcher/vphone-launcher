// Processes: starting programs, waiting, signals, process lists, sockets between processes.
#include <thread>
#include <filesystem>
#include <cmath>
#include <array>
#include "ipc.h"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <dirent.h>
#include <climits>
#include <csignal>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
int bsd_error(int host_errno); int open_flags(int f);
static bool g_guest;
static const char *gs(u64 a) { return a ? (const char *)untag(a) : ""; }

// ---- signals: Apple's numbers and Linux's -------------------------------------------------------------------------------
static const u8 kToHost[32] = {0, 1, 2, 3, 4, 5, 6, 0, 8, 9, SIGBUS, 11, SIGSYS, 13, 14, 15, SIGURG, SIGSTOP, SIGTSTP, SIGCONT, SIGCHLD, 21, 22, SIGIO, 24, 25, 26, 27, 28, SIGPWR, SIGUSR1, SIGUSR2};
int host_signal(int m) { return m > 0 && m < 32 ? kToHost[m] : 0; }
int mac_signal(int h) { for (int i = 1; i < 32; i++) if (kToHost[i] == h) return i; return h ? 6 : 0; }
static sigset_t host_mask(u32 m) { sigset_t s; sigemptyset(&s); for (int i = 1; i < 32; i++) if (m >> (i - 1) & 1 && kToHost[i] && i != 4 && i != 5 && i != 8 && i != 10 && i != 11) sigaddset(&s, kToHost[i]); return s; }
static u32 mac_mask(const sigset_t &s) { u32 m = 0; for (int i = 1; i < 32; i++) if (kToHost[i] && sigismember(&s, kToHost[i])) m |= 1u << (i - 1); return m; }
struct Act { u64 fn = 0, tramp = 0; u32 mask = 0, flags = 0; }; static Act g_act[32]; static std::atomic<u32> g_listen; static int g_maintid;
void signal_seen(int host); struct Boot; extern Boot *g_boot;
u32 g_listened() { return g_listen; }
static bool fault_signal(int m) { return m == 4 || m == 5 || m == 8 || m == 10 || m == 11; }
static void on_signal(int h, siginfo_t *si, void *) {
    int e = errno, m = mac_signal(h); const bool sent_on = si->si_code == SI_TKILL && si->si_pid == getpid(); if ((g_listen >> m & 1) && !(sent_on && si->si_value.sival_int == 0x105)) signal_seen(h);
    if (g_act[m].fn > 1) { if (t_cur && t_cur->jit) { t_cur->sigpid = si->si_pid; t_cur->sigs |= 1u << m; t_cur->jit->HaltExecution(Dynarmic::HaltReason::UserDefined2); } else if (gettid() != g_maintid) { siginfo_t f{}; f.si_code = SI_TKILL; f.si_pid = getpid(); f.si_value.sival_int = 0x105; syscall(SYS_rt_tgsigqueueinfo, getpid(), g_maintid, h, &f); } }
    else if (g_act[m].fn == 0 && m != 20 && m != 16 && m != 19 && m != 23 && m != 28 && m != 29) { signal(h, SIG_DFL); sigset_t s; sigemptyset(&s); sigaddset(&s, h); raise(h); pthread_sigmask(SIG_UNBLOCK, &s, nullptr); }
    errno = e;
}
static void install(int m) {
    int h = host_signal(m); if (!h || fault_signal(m) || m == 9 || m == 17) return; struct sigaction s{}; sigfillset(&s.sa_mask); sigdelset(&s.sa_mask, SIGSEGV); sigdelset(&s.sa_mask, SIGBUS); const u64 f = g_act[m].fn;
    if (f > 1 || (g_listen >> m & 1) || (m == 20 && f == 1)) { s.sa_sigaction = on_signal; s.sa_flags = SA_SIGINFO | SA_ONSTACK | (f > 1 && !(g_act[m].flags & 2) ? 0 : SA_RESTART); } else s.sa_handler = f == 1 ? SIG_IGN : SIG_DFL;
    sigaction(h, &s, nullptr);
}
void signal_listen(int m) { if (m < 1 || m > 31) return; g_listen |= 1u << m; install(m); }
void proc_exit_by(int host) {                      // die of a signal, without leaving a core file
    { void debug_ended(int code, int sig); debug_ended(0, host); } struct sigaction s{}; s.sa_handler = SIG_DFL; sigaction(host, &s, nullptr); sigset_t u; sigemptyset(&u); sigaddset(&u, host); pthread_sigmask(SIG_UNBLOCK, &u, nullptr); if (!g_boot && !g_guest) unlink(g_shpath.c_str()); raise(host); _exit(128 + host);
}
struct Saved { u64 mc; u64 x[31], sp, pc; u32 ps, fpcr, fpsr; std::array<Dynarmic::A64::Vector, 32> v; sigset_t mask; };
bool catches_faults() { return g_act[11].fn > 1; }
void deliver_signals(Thread &t) {
    while (u32 s = t.sigs) { const bool fault = t.faulted && s >> 11 & 1; const int m = fault ? 11 : __builtin_ctz(s); if (fault) t.faulted = false; t.sigs &= ~(1u << m); Act a = g_act[m]; if (a.fn < 2) continue;
        auto *k = new Saved; for (int i = 0; i < 31; i++) k->x[i] = t.x(i); k->sp = t.jit->GetSP(); k->pc = t.jit->GetPC(); k->ps = t.jit->GetPstate(); k->fpcr = t.jit->GetFpcr(); k->fpsr = t.jit->GetFpsr(); k->v = t.jit->GetVectors();
        sigset_t b = host_mask(a.mask | (a.flags & 0x10 ? 0 : 1u << (m - 1))); pthread_sigmask(SIG_BLOCK, &b, &k->mask); t.saved.push_back(k);
        u64 sp = (a.flags & 1) && t.altsp && !(k->sp > t.altsp && k->sp <= t.altsp + t.altsize) ? t.altsp + t.altsize : k->sp - 128; sp = (sp - 1024) & ~15ull; memset((void *)sp, 0, 1024);
        u32 *si = (u32 *)sp; si[0] = m; si[3] = t.sigpid; u64 uc = sp + 104, mc = sp + 176; *(u32 *)(uc + 4) = mac_mask(k->mask); *(u64 *)(uc + 40) = 816; *(u64 *)(uc + 48) = mc; k->mc = mc; if (fault) { si[2] = 1; si[3] = 0; *(u64 *)(sp + 24) = *(u64 *)mc = t.fault; *(u32 *)(mc + 8) = 0x92000006 | (t.fault_write ? 0x40 : 0); }
        u64 *ss = (u64 *)(mc + 16); memcpy(ss, k->x, 31 * 8); ss[31] = k->sp; ss[32] = k->pc; *(u32 *)(ss + 33) = k->ps; memcpy((void *)(mc + 16 + 272), &k->v, 512);
        t.setx(0, a.fn); t.setx(1, 30); t.setx(2, m); t.setx(3, sp); t.setx(4, uc); t.setx(5, 0); t.jit->SetSP(sp); t.jit->SetPC(untag(a.tramp) & 0x7fffffffffff); if (g_trace) logf("[%lu] signal %d delivered", t.tid, m); }
}
static void sig_return(Thread &t) {
    if (t.saved.empty()) { t.dump("sigreturn without a signal"); _exit(134); } Saved *k = t.saved.back(); t.saved.pop_back();
    const u64 *ss = (u64 *)(k->mc + 16); memcpy(k->x, ss, 31 * 8); k->sp = ss[31]; k->pc = untag(ss[32]) & 0x7fffffffffff; k->ps = *(u32 *)(ss + 33); memcpy(&k->v, (void *)(k->mc + 16 + 272), 512);       // as the handler left it: .NET goes on elsewhere, with an exception
    for (int i = 0; i < 31; i++) t.setx(i, k->x[i]); t.jit->SetPstate(k->ps); t.jit->SetFpcr(k->fpcr); t.jit->SetFpsr(k->fpsr); t.jit->SetVectors(k->v); t.jump = k->pc; t.jump_sp = k->sp; pthread_sigmask(SIG_SETMASK, &k->mask, nullptr); delete k; t.jit->HaltExecution(Dynarmic::HaltReason::UserDefined1);
}

// ---- starting programs ----------------------------------------------------------------------------------------------------
struct Boot { Space *space; u32 argc, envc; u32 len; u32 ignored; bool stopped; char text[]; };       // path, arguments, environment: strings in a row
Boot *g_boot;
Boot *boot_of() { return g_boot; }
void proc_start(const char *path, bool joined) {   // the start of a process: its space, its name
    g_maintid = gettid(); rlimit nc{1, 1}; setrlimit(RLIMIT_CORE, &nc);
    g_guest = joined && !getenv("IOSRUN_BOOT");   // started from outside by tools/in.sh
    if (!joined || g_guest) { Locked l; g_space = space_new(getpid()); g_space->ppid = getppid(); if (g_guest) {} else if (!strcmp(path, "/sbin/launchd")) g_space->persona = 0; else { Port *p = port_new(K_OTHER); p->srights = 1; g_space->special[4] = p; } }
    else { Boot *b = (Boot *)strtoull(getenv("IOSRUN_BOOT"), nullptr, 16); g_boot = b; g_space = b->space; Locked l; g_space->pid = getpid(); (*SH->spaces)[getpid()] = g_space; for (int m = 1; m < 32; m++) if (b->ignored >> m & 1) { g_act[m].fn = 1; install(m); } }
    { char me[32]{}; if (readlink("/proc/self", me, sizeof me - 1) > 0) g_space->linuxpid = atoi(me); g_space->waking = 0; }   // /proc is Linux's own, which numbers programs differently
    snprintf(g_space->path, sizeof g_space->path, "%s", path);
    if (const char *s = strrchr(path, '/')) path = s + 1; snprintf(g_space->name, sizeof g_space->name, "%s", path); prctl(PR_SET_NAME, path); if (extern void fast_cores(); !strcmp(path, "backboardd")) fast_cores();
    if (!joined && !strcmp(path, "launchd")) { extern void keep_small_start(); keep_small_start(); }
    if (g_boot && g_boot->stopped) raise(SIGSTOP);
}
void debug_ended(int code, int sig);
void proc_end(int code) { debug_ended(code, 0); { extern void aot_end(Dynarmic::A64::Jit *); aot_end(t_cur ? t_cur->jit.get() : nullptr); } { Locked l; g_space->exitcode = code; space_destroy(g_space); } if (!g_boot && !g_guest) unlink(g_shpath.c_str()); _exit(code); }
struct Step { u32 type; int fd, fd2, flags, mode; char path[PATH_MAX]; };
// The files this program has handed out as ports. Each is open a second time here until nobody but this list holds its port; only the program itself can close it, so it looks
// when it next closes a file, hands one out or takes a message. Without that every file handed over stayed open: pipes never ended, and at 2048 no more could be handed over on Windows
std::atomic<int> g_handed; static std::mutex g_handedmu; static std::vector<std::pair<Port *, int>> g_handedout;
void files_tidy() {
    std::vector<int> shut; { std::lock_guard g(g_handedmu); bool any = false; for (auto &x : g_handedout) any |= *(volatile u32 *)&x.first->refs == 1; if (!any) return;
        Locked l; std::erase_if(g_handedout, [&](auto &x) { if (x.first->refs != 1) return false; port_unref(x.first); shut.push_back(x.second); return true; }); g_handed = g_handedout.size(); }
    for (int f : shut) close(f);
}
static Port *fileport(u32 name) { Locked l; Port *p = lookup(g_space, name, T_SEND); return p && p->kind == K_OTHER ? p : nullptr; }
static int fileport_fd(u32 name) {
    Port *p = fileport(name); if (!p || !p->ctx) { errno = EINVAL; return -1; } if ((int)p->kobj == getpid()) return fcntl(p->kobj2, F_DUPFD_CLOEXEC, 3);
    int h = syscall(SYS_pidfd_open, (pid_t)p->kobj, 0); if (h < 0) return -1; int r = syscall(SYS_pidfd_getfd, h, (int)p->kobj2, 0); int e = errno; close(h); errno = e; return r;
}
static int start(Thread &t, u64 pidp, const char *path, u64 desc, u64 argv, u64 envp, i64 &r) {
    std::string h = host_path(path); struct stat st; if (stat(h.c_str(), &st)) { if (g_trace) logf("  spawn %s: %s", path, strerror(errno)); return bsd_error(errno); } if (S_ISDIR(st.st_mode)) return 13;
    { int f = open(h.c_str(), O_RDONLY | O_CLOEXEC); u32 mg = 0; if (f < 0 || read(f, &mg, 4) != 4 || mg != 0xfeedfacf) { if (f >= 0) close(f); logf("iosrun: spawn %s: not a program for this phone", path); return 8; } close(f); }
    const u64 *d = (u64 *)desc; const u8 *at = d && d[0] ? (u8 *)d[1] : nullptr; const u8 *fa = d && d[2] ? (u8 *)d[3] : nullptr, *pa = d && d[4] ? (u8 *)d[5] : nullptr;
    const u16 fl = at ? *(u16 *)at : 0; u32 sigdef = at ? *(u32 *)(at + 4) : 0, sigmask = at ? *(u32 *)(at + 8) : 0; int pgrp = at ? *(int *)(at + 12) : 0; const bool exec = (fl & 0x40) || t.x(16) == 59 || (t.x(16) == 0 && !desc);
    // an app that launchd starts by itself, not told of a data folder: see own_folder
    extern std::string own_folder(const std::string &); std::string mine; if (strstr(path, ".app/") && !strncmp(g_space->name, "launchd", 8)) { bool told = false; for (u64 *a = (u64 *)envp; a && *a; a++) told |= !strncmp(gs(*a), "CFFIXED_USER_HOME=", 18); if (!told) mine = own_folder(path); }
    std::string text = std::string(path) + '\0'; u32 ac = 0, ec = 0; for (u64 *a = (u64 *)argv; a && *a; a++, ac++) text += std::string(gs(*a)) + '\0'; for (u64 *a = (u64 *)envp; a && *a; a++) { if (!mine.empty() && (!strncmp(gs(*a), "HOME=", 5) || !strncmp(gs(*a), "TMPDIR=", 7))) continue; text += std::string(gs(*a)) + '\0'; ec++; }
    if (!mine.empty()) for (auto &x : {"CFFIXED_USER_HOME=" + mine, "HOME=" + mine, "TMPDIR=" + mine + "/tmp"}) { text += x + '\0'; ec++; }
    if (getenv("IOSRUN_SYSLOG")) { text += std::string("OS_ACTIVITY_DT_MODE=YES") + char(0); ec++; }
    if (g_trace) { std::string s; for (u64 *a = (u64 *)argv; a && *a; a++) s += std::string(" ") + gs(*a); logf("  spawn %s:%s (flags %x)", path, s.c_str(), fl); }
    std::vector<Step> steps; std::vector<int> temp;
    if (fa) { int n = *(int *)(fa + 4); constexpr size_t kAct = 8 + 8 + PATH_MAX; const size_t stride = (4 + 4 + 4 + 4 + 1024 + 3) & ~3ul; (void)kAct;   // Apple's PATH_MAX is 1024
        for (int i = 0; i < n; i++) { const u8 *p = fa + 8 + i * stride; Step s{}; s.type = *(u32 *)p; s.fd = *(int *)(p + 4); if (s.type == 0) { s.flags = *(int *)(p + 8); s.mode = *(u16 *)(p + 12); snprintf(s.path, sizeof s.path, "%s", host_path((char *)p + 14).c_str()); s.flags = open_flags(s.flags); }
            else if (s.type == 2) s.fd2 = *(int *)(p + 8); else if (s.type == 4) { s.fd2 = *(int *)(p + 8); s.fd = fileport_fd(s.fd); if (s.fd < 0) return 9; temp.push_back(s.fd); s.type = 2; } else if (s.type == 5) snprintf(s.path, sizeof s.path, "%s", host_path((char *)p + 8).c_str()); steps.push_back(s); } }
    Boot *b; Space *ns; { Locked l; b = (Boot *)sh_alloc(sizeof(Boot) + text.size()); ns = space_new(0); *b = {ns, ac, ec, (u32)text.size(), 0, (fl & 0x80) != 0}; memcpy(b->text, text.data(), text.size()); snprintf(ns->path, sizeof ns->path, "%s", path); { const char *q = strrchr(path, '/'); snprintf(ns->name, sizeof ns->name, "%s", q ? q + 1 : path); } ns->ppid = exec ? g_space->ppid : getpid(); ns->persona = d && d[10] >= 4 ? *(u32 *)d[11] : g_space->persona; ns->uid = g_space->uid; ns->gid = g_space->gid;
        if (d && d[12] >= 12) { const u32 *q = (u32 *)d[13]; if (q[0] & 0x10000) ns->uid = q[1]; if (q[0] & 0x20000) ns->gid = q[2]; }          // posix_cred_info
        // The program's own data folder: launchd names it in the note for the sandbox policy (after four numbers and a 64-byte profile name).
        if (exec) memcpy(ns->container, g_space->container, sizeof ns->container);
        if (d && d[6] >= 8) { const u8 *q = (u8 *)d[7]; for (u32 i = 0, n = *(u32 *)q; i < n && 8 + (i + 1) * 144 <= d[6]; i++) { const u8 *x = q + 8 + i * 144; if (strcmp((char *)x, "Sandbox") || *(u64 *)(x + 136) < 1104) continue; snprintf(ns->container, sizeof ns->container, "%.*s", 511, (char *)*(u64 *)(x + 128) + 80); } }
        for (int i = 4; i < 16; i++) if (Port *p = g_space->special[i]) { p->srights++; port_ref(p); ns->special[i] = p; }
        for (int i = 0; i < 3; i++) if (Port *p = g_space->registered[i]) { p->srights++; port_ref(p); ns->registered[i] = p; }
        if (pa) { int n = *(int *)(pa + 4), reg = 0; for (int i = 0; i < n; i++) { const u32 *q = (u32 *)(pa + 8 + 24 * i); Port *p = nullptr; if (q[0] == 0 && q[5] < 16) { if (copyin(g_space, q[2], COPY_SEND, &p)) return 22; if (ns->special[q[5]]) drop_right(ns->special[q[5]], MOVE_SEND); ns->special[q[5]] = p; } else if (q[0] == 4 && reg < 3) { copyin(g_space, q[2], COPY_SEND, &p); if (ns->registered[reg]) drop_right(ns->registered[reg], MOVE_SEND); ns->registered[reg++] = p; } } } }
    if (!ns->container[0]) snprintf(ns->container, sizeof ns->container, "%s", mine.c_str());
    for (int m = 1; m < 32; m++) if (g_act[m].fn == 1 && !((fl & 4) && sigdef >> (m - 1) & 1)) b->ignored |= 1u << m;
    char be[40]; snprintf(be, sizeof be, "IOSRUN_BOOT=%lx", (u64)b); std::string je = "IOSRUN_JOIN=" + g_shpath; std::vector<std::string> keep{be, je}; for (char **e = environ; *e; e++) if (!strncmp(*e, "IOSRUN_", 7) && strncmp(*e, "IOSRUN_BOOT", 11) && strncmp(*e, "IOSRUN_JOIN", 11)) keep.push_back(*e); else if (!strncmp(*e, "HOME=", 5) || !strncmp(*e, "REIMS_", 6) || !strncmp(*e, "METAL2VULKAN_", 13)) keep.push_back(*e);
    std::vector<char *> ev; for (auto &s : keep) ev.push_back(s.data()); ev.push_back(nullptr); char *av[] = {(char *)"iosrun", (char *)path, nullptr}; sigset_t all, old, want = fl & 8 ? host_mask(sigmask) : sigset_t{}; sigfillset(&all); pthread_sigmask(SIG_SETMASK, &all, &old); if (!(fl & 8)) want = old;
#ifdef _WIN32   // no fork: what the child would do to itself is planned here
    int e = 0; pid_t c = -1; { Plan p; if (fl & 0x4000) p.close_on_exec(); p.session = fl & 0x400; p.group = fl & 2 ? pgrp : 0; p.group_new = fl & 2 && !pgrp;
        for (Step &s : steps) { const int q = s.type == 0 ? p.open(s.fd, s.path, s.flags & ~O_CLOEXEC, s.mode) : s.type == 1 ? (p.close(s.fd), 0) : s.type == 2 ? p.dup2(s.fd, s.fd2) : s.type == 3 ? p.dup2(s.fd, s.fd) : s.type == 5 ? p.chdir(s.path) : s.type == 6 ? p.fchdir(s.fd) : 0; if (q < 0) { e = errno; break; } }
        if (!e && exec) { Locked l; Space *o = g_space; (*SH->spaces)[getpid()] = ns; ns->pid = getpid(); space_destroy(o); SH->execs[SH->execseq++ % 256] = getpid(); for (auto &[p, s] : *SH->spaces) if (s->execwatch && !s->dead) { s->evseq++; futex_wake(&s->evseq); } }
        if (!e && (c = p.start(av, ev.data(), exec)) < 0) e = errno; if (exec && c < 0 && g_space->dead) _exit(127); }
    pthread_sigmask(SIG_SETMASK, &old, nullptr); if (!e) { Locked l; ns->pid = c; (*SH->spaces)[c] = ns; } else { Locked l; space_destroy(ns); } for (int f : temp) close(f);
    if (!e && (fl & 0x80)) { siginfo_t si; while (waitid(P_PID, c, &si, WSTOPPED | WEXITED | WNOWAIT) < 0 && errno == EINTR) {} if (si.si_code == CLD_STOPPED) waitid(P_PID, c, &si, WSTOPPED); }
#else
    int err[2]; (void)!pipe2(err, O_CLOEXEC); int ew = fcntl(err[1], F_DUPFD_CLOEXEC, 5000); close(err[1]);
    pid_t c = exec ? 0 : syscall(SYS_clone, SIGCHLD, 0, 0, 0, 0);
    if (c == 0) {
        int e = 0; if (fl & 0x4000) syscall(SYS_close_range, 0u, ~0u, 4u); if (fl & 0x400) setsid(); if (fl & 2) setpgid(0, pgrp);
        for (Step &s : steps) { long q = 0; if (s.type == 0) { q = open(s.path, s.flags & ~O_CLOEXEC, s.mode); if (q >= 0 && q != s.fd) { dup2(q, s.fd); close(q); } } else if (s.type == 1) close(s.fd); else if (s.type == 2) q = s.fd == s.fd2 ? fcntl(s.fd, F_SETFD, 0) : dup2(s.fd, s.fd2); else if (s.type == 3) q = fcntl(s.fd, F_SETFD, 0); else if (s.type == 5) q = chdir(s.path); else if (s.type == 6) q = fchdir(s.fd); if (q < 0) { e = errno; break; } }
        if (!e) { if (exec) { Locked l; Space *o = g_space; (*SH->spaces)[getpid()] = ns; ns->pid = getpid(); for (int i = 4; i < 16; i++) if (o->special[i]) {} space_destroy(o);
                SH->execs[SH->execseq++ % 256] = getpid(); for (auto &[p, s] : *SH->spaces) if (s->execwatch && !s->dead) { s->evseq++; futex_wake(&s->evseq); } }
            for (int i = 1; i < 32; i++) if (kToHost[i] && !(b->ignored >> i & 1) && i != 9 && i != 17) { struct sigaction s{}; s.sa_handler = SIG_DFL; sigaction(kToHost[i], &s, nullptr); }
            pthread_sigmask(SIG_SETMASK, &want, nullptr); execve("/proc/self/exe", av, ev.data()); e = errno; }
        (void)!write(ew, &e, 4); _exit(127);
    }
    int e = c < 0 ? errno : 0; close(ew); pthread_sigmask(SIG_SETMASK, &old, nullptr); if (!e) { Locked l; ns->pid = c; (*SH->spaces)[c] = ns; }
    int ce = 0; if (!e && read(err[0], &ce, 4) == 4) { e = ce; waitpid(c, nullptr, 0); Locked l; space_destroy(ns); } close(err[0]); for (int f : temp) close(f); if (!e && (fl & 0x80)) { siginfo_t si; while (waitid(P_PID, c, &si, WSTOPPED | WEXITED | WNOWAIT) < 0 && errno == EINTR) {} if (si.si_code == CLD_STOPPED) waitid(P_PID, c, &si, WSTOPPED); }
#endif
    if (e) { if (g_trace) logf("  spawn %s: %s", path, strerror(e)); return bsd_error(e); } if (pidp) *(i32 *)pidp = c; r = 0; return 0;
}

// ---- personas: whose account a process works for. The five of the real phone (tools/persona); launchd puts programs into one when it starts them.
int persona_call(u32 op, u64 info, u64 idp, u64 lenp, u64 path) {
    struct Persona { u32 id, type; const char *name; u32 uid; }; static const Persona all[] = {{100, 4, "FEEDEEEE-DDDD-CCCC-BBBB-3333000001F5", 501}, {99, 4, "FEEDEEEE-DDDD-CCCC-BBBB-330000000000", ~0u}, {1000, 5, "FEEDEEEE-DDDD-CCCC-BBBB-0000000001F5", 501}, {200, 6, "FEEDEEEE-DDDD-CCCC-BBBB-5555000001F5", 501}, {199, 6, "FEEDEEEE-DDDD-CCCC-BBBB-550000000000", ~0u}};
    auto fill = [&](u32 id) { for (auto &p : all) if (p.id == id) { u8 *b = (u8 *)untag(info); const u32 v = *(u32 *)b; if (v != 1 && v != 2) return 22; const size_t n = v == 1 ? 344 : 348; memset(b + 4, 0, n - 4); u32 *w = (u32 *)b; w[1] = p.id; w[2] = p.type; snprintf((char *)b + 88, 256, "%s", p.name); if (v == 2) w[86] = p.uid; return 0; } return 3; };
    u32 *id = (u32 *)untag(idp); switch (op) {
    case 4: if (!g_space->persona) return 3; *id = g_space->persona; return 0;
    case 5: return fill(*id ? *id : g_space->persona);
    case 6: { u32 of = 0; { Locked l; auto i = SH->spaces->find((i32)*id); if (i == SH->spaces->end() || i->second->dead) return 3; of = i->second->persona; } if (g_space->uid && (i32)*id != g_space->pid) return 1; return fill(of); }
    case 7: case 9: { const u8 *b = (u8 *)untag(info); const u32 *w = (u32 *)b; if (op == 9 && (!w[2] || w[2] > 8)) return 22; u64 *n = (u64 *)untag(lenp), k = 0; const u64 room = *n; for (auto &p : all) if (op == 9 ? p.type == w[2] : b[88] && !strncmp((char *)b + 88, p.name, 255)) { if (id && k < room) id[k] = p.id; k++; } *n = k; return k ? 0 : 3; }
    case 8: for (auto &p : all) if (p.id == *id) { *(char *)untag(path) = 0; return 0; } return 3;
    case 10: return 78; } return op < 4 ? 1 : 78; }
static u32 mac_status(int s) { return WIFEXITED(s) ? s : WIFSTOPPED(s) ? mac_signal(WSTOPSIG(s)) << 8 | 0x7f : (s & 0x80) | mac_signal(s & 0x7f); }

// ---- process lists -----------------------------------------------------------------------------------------------------------
static std::vector<Space *> all_spaces() { std::vector<Space *> v; for (auto &[p, s] : *SH->spaces) if (!s->dead) v.push_back(s); std::sort(v.begin(), v.end(), [](auto a, auto b) { return a->pid < b->pid; }); return v; }
// iOS ends a widget that takes more than about 30 s to draw, unless it is being debugged (Xcode's debugger relies on that). Ours are translated and may
// need longer (Stocks: 27 pictures in one request), and iOS would start them over for ever. So chronod is told "debugged" about one that has worked
// for 10 s; one that waits for something has not and is ended as usual.
static u32 traced(const Space *s) {
    if (s->debugged) return 0x800; if (strcmp(g_space->name, "chronod") || !strstr(s->path, ".appex/")) return 0; u64 u = 0, k = 0;
    if (FILE *f = fopen(("/proc/" + std::to_string(s->linuxpid) + "/stat").c_str(), "r")) { if (fscanf(f, "%*d (%*[^)]) %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &u, &k) != 2) u = k = 0; fclose(f); }
    const bool b = u + k >= 10ul * sysconf(_SC_CLK_TCK); if (b) logf("iosrun: %s (%d) may take its time: %lu s of work so far", s->name, s->pid, (u + k) / sysconf(_SC_CLK_TCK)); return b ? 0x800 : 0;
}
int proc_table(int *mib, u32 n, u64 out, u64 lenp) {     // sysctl kern.proc: struct kinfo_proc, 648 bytes each
    const int what = mib[2], arg = n > 3 ? mib[3] : 0; Locked l; std::vector<u8> o; for (Space *s : all_spaces()) { if (what == 1 && s->pid != arg) continue; u8 k[648]{}; *(u64 *)k = s->started; k[36] = 2; *(u32 *)(k + 32) = 0x4004 | traced(s); *(i32 *)(k + 40) = s->pid; snprintf((char *)k + 243, 17, "%s", s->name); *(u32 *)(k + 392) = *(u32 *)(k + 420) = s->uid; *(i32 *)(k + 560) = s->ppid; *(i32 *)(k + 564) = s->pid; *(i32 *)(k + 572) = -1; o.insert(o.end(), k, k + 648); }
    u64 &len = *(u64 *)lenp; if (!out) { len = o.size() + 648 * 4; return 0; } if (len < o.size()) return 12; memcpy((void *)out, o.data(), o.size()); len = o.size(); return 0;
}
static u64 now_ms();
static int proc_info(int call, int pid, u32 fl, u64 arg, u64 buf, u32 cap, i64 &r) {
    if (call == 1) { Locked l; auto v = all_spaces(); if (!buf) { r = (v.size() + 20) * 4; return 0; } u32 n = std::min<u32>(cap / 4, v.size()); for (u32 i = 0; i < n; i++) ((i32 *)buf)[i] = v[i]->pid; r = n * 4; return 0; }
    Locked l; Space *s = pid == getpid() ? g_space : nullptr; if (!s) { auto i = SH->spaces->find(pid); if (i == SH->spaces->end() || i->second->dead) return 3; s = i->second; }
    if (call == 2) { u8 k[256]{}; u32 n = 0;
        auto uniq = [&](u8 *q) { memcpy(q, &s->started, 8); q[15] = s->pid; *(u64 *)(q + 16) = s->ver; auto pp = SH->spaces->find(s->ppid); *(u64 *)(q + 24) = pp != SH->spaces->end() ? pp->second->ver : 0; *(u32 *)(q + 32) = s->ver; };
        auto bsd = [&](u8 *q) { u32 *w = (u32 *)q; w[0] = 0x4004; w[1] = 2; w[3] = s->pid; w[4] = s->ppid; w[5] = w[7] = w[9] = s->uid; w[6] = w[8] = w[10] = s->gid; snprintf((char *)q + 48, 16, "%s", s->name); snprintf((char *)q + 64, 32, "%s", s->name); w[24] = 10; w[25] = s->pid; *(u64 *)(q + 120) = s->started; };
        if (fl == 17) { n = 56; uniq(k); } else if (fl == 3) { n = 136; bsd(k); } else if (fl == 18) { n = 192; bsd(k); uniq(k + 136); }
        else if (fl == 25) n = 24;
        else if (fl == 20) { n = 40; *(u64 *)k = 1; *(u64 *)(k + 8) = 1; }      // coalition ids
        else if (fl == 13) { n = 64; u32 *w = (u32 *)k; w[0] = s->pid; w[1] = s->ppid; w[2] = s->pid; w[3] = 2; snprintf((char *)k + 16, 16, "%s", s->name); w[8] = 0x4004 | (traced(s) ? 2 : 0);   // PROC_FLAG_TRACED, not the P_TRACED of kinfo_proc
            w[9] = w[11] = w[13] = s->uid; }
        else if (fl == 11) { std::string p = s->path; if (cap < p.size() + 1) return 12; strcpy((char *)buf, p.c_str()); r = 0; return 0; }
        if (n) { if (cap < n) return 12; memcpy((void *)buf, k, n); r = n; return 0; } }
    if (static const bool say = getenv("IOSRUN_NAMES"); say && call == 5 && fl == 2 && buf && !strcmp(g_space->name, "launchd")) logf("iosrun: launchd names a thread %.*s", (int)std::min(cap, 64u), (char *)buf);
    if (call == 7) {                                                            // proc_terminate: ask it to end, or end it at once if it is paused; says which
        if (s->pid <= 0) return 22; char st = 0; if (FILE *f = fopen(("/proc/" + std::to_string(s->linuxpid) + "/stat").c_str(), "r")) { if (fscanf(f, "%*d (%*[^)]) %c", &st) != 1) st = 0; fclose(f); }
        const int sig = st == 'T' ? 9 : 15; logf("iosrun: %s ends %s (%d) with signal %d", g_space->name, s->name, s->pid, sig); if (kill(s->pid, sig)) return bsd_error(errno); r = sig; return 0; }
    if (call == 8) {                                                            // proc_dirtycontrol: 1 follow it, 2 busy or not, 3 ask, 4 forget
        const u32 was = s->idle; if (fl == 1) s->idle = (was & 4) | (arg & 1) | (arg & 2); else if (fl == 2) s->idle = (was & 3) | (arg ? 4 : 0); else if (fl == 4) s->idle = 0;
        if (s->idle != was) s->since = now_ms(); r = fl == 3 ? s->idle : 0; return 0; }
    if (call == 5 || call == 9 || call == 0xa || call == 0xd || call == 0xe) { r = 0; return 0; }
    if (g_trace) logf("  proc_info call %d flavour %d: not handled", call, fl); return 22;
}

static u64 now_ms() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000ull + t.tv_nsec / 1000000; }
// ---- memory. A real iPhone ends programs that have nothing to do when memory is short; launchd starts them again when somebody asks for them. iOS says which: those that
// launchd follows and that are not busy, and those (apps, widgets) that runningboardd puts in the lowest band. Without this all that ever ran stays, 15 GB after ten minutes.
void memory_priority(int pid, u64 p) { Locked l; Space *s = pid == getpid() ? g_space : nullptr; if (!s) { auto i = SH->spaces->find(pid); if (i == SH->spaces->end()) return; s = i->second; } const i32 b = *(i32 *)p; if (b != s->band) { s->band = b; s->since = now_ms(); } }
std::string sh_report(), surface_report();
static void keep_small() {                                                      // a thread of launchd's
    const char *e = getenv("IOSRUN_BUDGET"); const u64 most = (u64)((e ? atof(e) : os_budget) * (1ull << 30)); if (!most) return; const bool say = getenv("IOSRUN_IDLE");
    struct Was { u64 at; u32 n; }; std::map<std::string, Was> ended;            // who comes back at once is left alone, longer each time
    for (;; sleep(5)) {
        struct One { u64 since, used; i32 pid; std::string name; bool idle, app; }; std::vector<One> v; u64 sum = 0; const u64 now = now_ms(); std::vector<std::pair<int, size_t>> ask;
        { Locked l; for (auto &[pid, s] : *SH->spaces) if (!s->dead && s->linuxpid && pid != 1) { const bool idle = !s->debugged && !(s->idle & 4) && (s->band >= 0 ? !s->band : (s->idle & 3) == 3) && now - s->since > 20000; ask.push_back({s->linuxpid, v.size()}); v.push_back({s->since, 0, pid, s->name, idle, s->band >= 0}); } }
        for (auto &[n, i] : ask) sum += v[i].used = os_used(n);
        if (say) logf("idle: %zu programs, %llu MB, %zu idle", v.size(), (unsigned long long)(sum >> 20), (size_t)std::count_if(v.begin(), v.end(), [](const One &o) { return o.idle; }));
        if (say) { std::string a, b; { Locked l; a = sh_report(); b = surface_report(); } logf("%s", a.c_str()); logf("%s", b.c_str()); }
        if (sum <= most) continue; std::sort(v.begin(), v.end(), [](const One &a, const One &b) { return std::pair(a.app, a.since) < std::pair(b.app, b.since); });
        for (const One &o : v) { if (sum <= most / 10 * 9) break; if (!o.idle) continue; Was &w = ended[o.name]; if (w.n && now - w.at < 30000ull << std::min(w.n, 6u)) continue;
            Locked l; auto i = SH->spaces->find(o.pid); if (i == SH->spaces->end()) continue; Space *s = i->second; if (s->dead || s->since != o.since || __atomic_load_n(&s->waking, __ATOMIC_SEQ_CST)) continue;   // busy again, or others wait for it to wake them: see suspend_program
            if (kill(o.pid, SIGKILL)) continue; sum -= std::min(sum, o.used); w = {now, w.n + 1}; if (say) logf("idle: ended %s, %llu MB", o.name.c_str(), (unsigned long long)(o.used >> 20)); }
    }
}
void keep_small_start() { sigset_t all, was; sigfillset(&all); pthread_sigmask(SIG_SETMASK, &all, &was); std::thread(keep_small).detach(); pthread_sigmask(SIG_SETMASK, &was, nullptr); }

// ---- code signatures: read from the program's own file ------------------------------------------------------------------------
struct Sig { std::string ident, xml, der; u8 hash[20]{}; };
static u32 be(const u8 *p) { return p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void sha256(const u8 *p, u64 n, u8 out[32]) {
    static const auto K = [] { std::array<u32, 72> k{}; u32 c = 0; for (u32 q = 2; c < 64; q++) { bool prime = true; for (u32 i = 2; i * i <= q; i++) if (q % i == 0) prime = false; if (!prime) continue; auto frac = [](long double v) { return (u32)((v - floorl(v)) * 4294967296.0L); }; k[c++] = frac(cbrtl(q)); if (c <= 8) k[63 + c] = frac(sqrtl(q)); } return k; }();   // from the first 64 primes, as the standard defines them
    u32 h[8]; memcpy(h, &K[64], 32); std::vector<u8> m(p, p + n); m.push_back(0x80); while (m.size() % 64 != 56) m.push_back(0); for (int i = 7; i >= 0; i--) m.push_back((n * 8) >> i * 8);
    for (u64 at = 0; at < m.size(); at += 64) { u32 w[64], v[8]; for (int i = 0; i < 16; i++) w[i] = be(&m[at + i * 4]); auto rr = [](u32 x, int k) { return x >> k | x << (32 - k); };
        for (int i = 16; i < 64; i++) w[i] = w[i - 16] + w[i - 7] + (rr(w[i - 15], 7) ^ rr(w[i - 15], 18) ^ w[i - 15] >> 3) + (rr(w[i - 2], 17) ^ rr(w[i - 2], 19) ^ w[i - 2] >> 10); memcpy(v, h, 32);
        for (int i = 0; i < 64; i++) { const u32 a = v[7] + (rr(v[4], 6) ^ rr(v[4], 11) ^ rr(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K[i] + w[i], b = (rr(v[0], 2) ^ rr(v[0], 13) ^ rr(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2])); memmove(v + 1, v, 28); v[4] += a; v[0] = a + b; }
        for (int i = 0; i < 8; i++) h[i] += v[i]; }
    for (int i = 0; i < 32; i++) out[i] = h[i / 4] >> (24 - i % 4 * 8);
}
static const Sig &signature(const std::string &guest) {
    static std::mutex mu; static std::map<std::string, Sig> all; std::lock_guard g(mu); auto i = all.find(guest); if (i != all.end()) return i->second; Sig &s = all[guest]; s.ident = guest.substr(guest.rfind('/') + 1);
    int f = open(host_path(guest.c_str()).c_str(), O_RDONLY | O_CLOEXEC); if (f < 0) return s; std::vector<u8> h(0x8000), c; ssize_t n = pread(f, h.data(), h.size(), 0); u32 off = 0, len = 0;
    if (n > 32 && 32ul + *(u32 *)&h[20] > h.size() && *(u32 *)&h[20] < 1u << 20) { h.resize(32 + *(u32 *)&h[20]); n = pread(f, h.data(), h.size(), 0); }
    if (n > 32 && *(u32 *)h.data() == 0xfeedfacf) { u8 *q = h.data() + 32; for (u32 k = 0; k < *(u32 *)&h[16] && q + 16 <= h.data() + n; k++, q += *(u32 *)(q + 4)) if (*(u32 *)q == 0x1d) { off = *(u32 *)(q + 8); len = *(u32 *)(q + 12); } }
    if (len > 12 && len < 1 << 24) { c.resize(len); if (pread(f, c.data(), len, off) == (ssize_t)len && be(&c[0]) == 0xfade0cc0) for (u32 k = 0, m = be(&c[8]); k < m && 20 + 8 * k <= len; k++) { u32 ty = be(&c[12 + 8 * k]), at = be(&c[16 + 8 * k]); if (at + 24 > len) continue; u32 bl = be(&c[at + 4]); if (at + bl > len) continue;
        if (ty == 0) { u32 io = be(&c[at + 20]); if (io < bl) s.ident = std::string((char *)&c[at + io], strnlen((char *)&c[at + io], bl - io)); } if ((ty == 0 || (ty >= 0x1000 && ty < 0x1006)) && bl > 40 && (c[at + 37] == 2 || c[at + 37] == 3)) { u8 h[32]; sha256(&c[at], bl, h); memcpy(s.hash, h, 20); } if (ty == 5) s.xml.assign((char *)&c[at], bl); if (ty == 7) s.der.assign((char *)&c[at], bl); } }
    close(f); return s;
}
bool entitled(const char *key) { const Sig &g = signature(g_space->path); return g.xml.find(std::string("<key>") + key + "</key>") != std::string::npos; }
// Suspend a program, but never while it holds the lock that all programs share, nor between its letting go of it and its waking others: the whole phone would wait
// until it goes on. So this program holds the lock meanwhile, and gives it back when every thread over there has stopped.
static int suspend_program(i32 pid) {
    if (pid <= 0 || pid == getpid()) return kill(pid, SIGSTOP);
    for (int tries = 0;; tries++) {
        { Locked l; auto i = SH->spaces->find(pid); Space *s = i == SH->spaces->end() ? nullptr : i->second; if (!s || s->dead || !s->linuxpid) return kill(pid, SIGSTOP);
            if (!__atomic_load_n(&s->waking, __ATOMIC_SEQ_CST) || tries > 200) {
                if (kill(pid, SIGSTOP)) return -1; const std::string dir = "/proc/" + std::to_string(s->linuxpid) + "/task";
                for (int k = 0; k < 100; k++) { bool all = true; if (DIR *d = opendir(dir.c_str())) { while (dirent *e = readdir(d)) { if (e->d_name[0] == '.') continue; char st = 'X'; if (FILE *f = fopen((dir + "/" + e->d_name + "/stat").c_str(), "r")) { if (fscanf(f, "%*d (%*[^)]) %c", &st) != 1) st = 'X'; fclose(f); } if (!strchr("TtZX", st)) { all = false; break; } } closedir(d); } if (all) break; usleep(50); }
                return 0; } }
        usleep(50);
    }
}
// Does a program meet a requirement on its signature? Requirements and entitlements are both DER: 0x70 {version, 0xb0 {0x30 {name,
// value} ...}}. What we do not know is never met.
struct Der { const u8 *p = nullptr, *e = nullptr; u8 tag = 0;
    static Der read(const u8 *&at, const u8 *end) {
        Der d; if (end - at < 2) { at = end; return d; } const u8 t = *at++; u64 n = *at++; if (n & 0x80) { u32 k = n & 127; n = 0; if (k > 4 || end - at < k) { at = end; return d; } while (k--) n = n << 8 | *at++; } if (n > (u64)(end - at)) { at = end; return d; } d.tag = t; d.p = at; d.e = at += n; return d; }
    std::string str() const { return tag == 0x0c ? std::string((const char *)p, e - p) : ""; }
    bool num(i64 &v) const { if (tag != 2 && tag != 1 || p == e || e - p > 8) return false; v = tag == 2 ? (signed char)*p : *p != 0; for (const u8 *q = p + 1; q < e; q++) v = v << 8 | *q; return true; }
    std::vector<Der> list() const { std::vector<Der> v; if (tag == 0x30 || tag == 0xb0 || tag == 0x70) for (const u8 *q = p; q < e;) { v.push_back(read(q, e)); if (!v.back().tag) return {}; } return v; }
    Der get(const std::string &name) const { if (tag == 0xb0) for (auto &x : list()) if (auto kv = x.list(); kv.size() == 2 && kv[0].str() == name) return kv[1]; return {}; } };
static Der der_top(const u8 *b, u64 n) { const u8 *q = b; const Der d = Der::read(q, b + n); if (d.tag != 0x70) return {}; auto v = d.list(); return v.size() == 2 ? v[1] : Der{}; }
static bool query(Der at, const Der &ops) {                                                 // entitlements: a walk to a value and tests of it
    for (auto &o : ops.list()) {
        auto a = o.list(); i64 op, n = 0, m = 0; if (a.size() != 2 || !a[0].num(op)) return false; const std::string w = a[1].str(); const bool isnum = a[1].num(n);
        auto any = [&](auto &&f) { if (at.tag == 0x30) { for (auto &x : at.list()) if (f(x)) return true; return false; } return (bool)f(at); };
        auto same = [&](const Der &x) { return x.tag == 0x0c && x.str() == w; }; auto begins = [&](const Der &x) { return x.tag == 0x0c && x.str().starts_with(w); };
        bool ok = false; switch (op) {
            case 1: at = at.get(w); ok = at.tag; break;
            case 2: if (auto l = at.list(); isnum && at.tag == 0x30 && n >= 0 && n < (i64)l.size()) { at = l[n]; ok = true; } break;
            case 3: ok = same(at); break; case 4: ok = begins(at); break; case 6: ok = any(same); break; case 8: ok = any(begins); break;
            case 5: ok = at.tag == 1 && isnum && at.num(m) && m == n; break; case 7: ok = at.tag == 2 && isnum && at.num(m) && m == n; break;
            case 10: ok = any([&](const Der &x) { return x.tag == 2 && isnum && x.num(m) && m == n; }); break; }
        if (!ok) return false; }
    return true;
}
static bool meets(const Sig &g, bool system, const Der &reqs, bool all, std::string &why) {
    for (auto &x : reqs.list()) {
        auto kv = x.list(); if (kv.size() != 2) return false; const std::string k = kv[0].str(); const Der &v = kv[1]; bool ok = false;
        auto is = [&](auto &&eq) { if (v.tag != 0xb0) return (bool)eq(v); if (Der in = v.get("$in"); in.tag) { for (auto &y : in.list()) if (eq(y)) return true; } return false; };
        auto number = [&](i64 mine) { return is([&](const Der &y) { i64 n; return y.num(n) && n == mine; }); };
        if (k.ends_with("-array")) { const bool every = k == "$and-array"; ok = every; if (!every && k != "$or-array") return false; for (auto &y : v.list()) if (Der one = y; meets(g, system, one, true, why) != every) { ok = !every; break; } }
        else if (k == "$and") ok = meets(g, system, v, true, why); else if (k == "$or") ok = meets(g, system, v, false, why);
        else if (k == "validation-category") ok = number(system ? 1 : 3);                   // 1: part of the system, 3: signed for development
        else if (k == "apple-internal") ok = number(0);
        else if (k == "signing-identifier") ok = is([&](const Der &y) { return y.tag == 0x0c && y.str() == g.ident; });
        else if (k == "entitlements") ok = query(der_top((const u8 *)g.der.data() + std::min<u64>(8, g.der.size()), g.der.size() < 8 ? 0 : g.der.size() - 8), v.get("$query"));
        else logf("iosrun: %s: a requirement on %s: not known", g_space->name, k.c_str());
        if (!ok && why.empty()) why = k; if (ok != all) return ok; }
    return all;
}
bool requirement_met(int pid, const u8 *b, u64 n, std::string &why) {
    std::string path; { Locked l; auto i = SH->spaces->find(pid); if (i == SH->spaces->end() || i->second->dead) { why = "no such process"; return false; } path = i->second->path; }
    const Der q = der_top(b, n), r = q.get("reqs"); if (r.tag != 0xb0) { why = "not a requirement"; return false; }
    const Sig &g = signature(path); return meets(g, in_trust_cache(g.hash, 20), r, true, why);
}
// An app that launchd starts by itself, as it does the wallpaper's, is told no data folder. The kernel's sandbox finds it then, if the app's rights ask for one:
// the folder whose metadata, a binary property list, has the app's identifier. Its home variables name it as well.
std::string own_folder(const std::string &path) {
    const Sig &g = signature(path); auto has = [&](const char *k) { const u64 i = g.xml.find("<key>" + std::string(k) + "</key>"); if (i == std::string::npos) return false; const u64 v = g.xml.find('<', i + 11 + strlen(k)); return v != std::string::npos && !g.xml.compare(v, 5, "<true"); };
    if (g.ident.empty() || g.xml.find("<key>seatbelt-profiles</key>") != std::string::npos || (path.find("/containers/Bundle/") == std::string::npos && !has("com.apple.security.app-sandbox") && !has("com.apple.private.security.container-required"))) return "";
    const bool plugin = path.find(".appex/") != std::string::npos; const std::string all = std::string("/private/var/mobile/Containers/Data/") + (plugin ? "PluginKitPlugin" : "Application"), dir = host_path(all.c_str()), id = g.ident; std::string mark, r; const u8 n = id.size(); mark = n < 15 ? std::string(1, char(0x50 | n)) : std::string("\x5f\x10") + char(n); mark += id;
    if (DIR *d = opendir(dir.c_str())) { char b[8192]; while (dirent *e = readdir(d)) { if (e->d_name[0] == '.') continue; const int f = open((dir + "/" + e->d_name + "/.com.apple.mobile_container_manager.metadata.plist").c_str(), O_RDONLY | O_CLOEXEC); if (f < 0) continue; const ssize_t k = read(f, b, sizeof b); close(f); if (k > 0 && memmem(b, k, mark.data(), mark.size())) { r = all + "/" + e->d_name; break; } } closedir(d); }
    // iOS makes none for some of its own extensions until the kernel asks, and PlugInKit ends an extension without one.
    if (r.empty() && plugin) { r = "/private/var/mobile/Library/Extensions/" + id; const std::string to = host_path(r.c_str()); std::error_code no; for (const char *d : {"/Documents", "/Library/Caches", "/Library/Preferences", "/tmp"}) std::filesystem::create_directories(to + d, no); if (no) r.clear(); }
    return r;
}
static int csops(int pid, u32 op, u64 at, u64 size) {
    std::string path; { Locked l; Space *s = pid == 0 || pid == getpid() ? g_space : nullptr; if (!s) { auto i = SH->spaces->find(pid); if (i == SH->spaces->end() || i->second->dead) return 3; s = i->second; } path = s->path;
        if (op == 0) { *(u32 *)at = s->csflags; return 0; } if (op == 9) { return 0; } }
    const Sig &g = signature(path); auto blob = [&](const std::string &b, bool raw) { u8 h[8]{}; std::string o = b; if (!raw) { u32 n = b.size() + 9; h[4] = n >> 24; h[5] = n >> 16; h[6] = n >> 8; h[7] = n; o = std::string((char *)h, 8) + b + '\0'; }
        if (raw && b.empty()) { memset((void *)at, 0, std::min<u64>(size, 8)); return 0; } if (size < o.size()) { memcpy((void *)at, o.data(), std::min<u64>(size, 8)); return 34; } memcpy((void *)at, o.data(), o.size()); return 0; };
    switch (op) { case 5: if (size != 20) return 22; memcpy((void *)at, g.hash, 20); return 0; case 7: return blob(g.xml, true); case 16: return blob(g.der, true); case 11: return blob(g.ident, false); case 14: return 2; case 1: case 2: case 3: case 8: case 9: case 12: case 13: return 0; case 17: *(u32 *)at = 1; return 0; }
    if (g_trace) logf("  csops %d: not handled", op); return 22;
}

// ---- sockets: local ones ------------------------------------------------------------------------------------------------------

// The calls answered here; false: not one of ours.
bool net_call(Thread &t, int nr, int &e, i64 &r);
bool proc_call(Thread &t, int nr, int &e, i64 &r) {
    u64 a0 = t.x(0), a1 = t.x(1), a2 = t.x(2), a3 = t.x(3), a4 = t.x(4), a5 = t.x(5); auto sys = [&](i64 v) { if (v < 0) e = bsd_error(errno); else r = v; };
    if (net_call(t, nr, e, r)) return true;
    switch (nr) {
    case 1: if (g_trace) logf("[%lu] exit(%ld)", t.tid, a0); fflush(nullptr); proc_end((int)a0);
    case 2: case 66: e = 35; if (g_trace) logf("  fork: not yet"); return true;
    case 7: case 400: { int st = 0; rusage u{}; int o = (a2 & 1 ? WNOHANG : 0) | (a2 & 2 ? WUNTRACED : 0); pid_t p = wait4((i32)a0, &st, o, &u); if (p < 0) { e = bsd_error(errno); return true; } r = p; if (p > 0) { if (a1) *(u32 *)a1 = mac_status(st); if (a3) memcpy((void *)a3, &u, 144); if (!WIFSTOPPED(st)) { Locked l; auto i = SH->spaces->find(p); if (i != SH->spaces->end()) { space_destroy(i->second); SH->spaces->erase(i); } } if (g_trace) logf("  process %d ended, status %x", p, mac_status(st)); } return true; }
    case 173: case 416: { siginfo_t si{}; idtype_t k = a0 == 0 ? P_ALL : a0 == 1 ? P_PID : P_PGID; int o = (a3 & 1 ? WNOHANG : 0) | (a3 & 4 ? WEXITED : 0) | (a3 & 8 ? WSTOPPED : 0) | (a3 & 16 ? WCONTINUED : 0) | (a3 & 32 ? WNOWAIT : 0); if (waitid(k, a1, &si, o)) { e = bsd_error(errno); return true; }
        if (a2) { u32 *w = (u32 *)a2; memset(w, 0, 104); if (si.si_pid) { w[0] = 20; w[2] = si.si_code; w[3] = si.si_pid; w[4] = si.si_uid; w[5] = si.si_code == CLD_EXITED ? si.si_status : mac_signal(si.si_status); } } if (si.si_pid && !(a3 & 32) && (si.si_code == CLD_EXITED || si.si_code == CLD_KILLED)) { Locked l; auto i = SH->spaces->find(si.si_pid); if (i != SH->spaces->end()) { space_destroy(i->second); SH->spaces->erase(i); } } return true; }
    case 59: e = start(t, 0, gs(a0), 0, a1, a2, r); return true;
    case 244: e = start(t, a0, gs(a1), a2, a3, a4, r); return true;
    case 20: r = getpid(); if (r == 1 && t.x(30) >= 0x2ff000000 && t.x(30) < 0x2ff200000) r = 2; return true; case 39: r = g_space->ppid; return true;
    case 24: case 25: r = g_space->uid; return true; case 43: case 47: r = g_space->gid; return true;
    case 23: case 183: g_space->uid = a0; return true; case 181: case 182: g_space->gid = a0; return true;
    case 126: g_space->uid = a1; return true; case 127: g_space->gid = a1; return true; case 243: case 80: return true; case 79: r = 1; if ((i32)a0 > 0) *(u32 *)a1 = g_space->gid; return true;
    case 147: if (setsid() < 0 && getsid(0) != getpid()) e = 1; else r = getpid(); return true; case 82: sys(setpgid(a0, a1)); return true; case 151: sys(getpgid(a0)); return true; case 81: sys(getpgrp()); return true; case 310: sys(getsid(a0)); return true;
    case 49: { snprintf((char *)a0, a1, "root"); return true; } case 50: return true; case 96: case 100: return true;
    case 433: case 434: sys(nr == 433 ? suspend_program((i32)a0) : kill((i32)a0, SIGCONT)); return true;                    // pid_suspend, pid_resume
    case 37: { if (a1 == 9 || a1 == 15) logf("iosrun: %s ends process %d with signal %ld", g_space->name, (i32)a0, a1); if (g_trace) logf("  kill %d with %ld", (i32)a0, a1); sys(a1 == 17 ? suspend_program((i32)a0) : kill((i32)a0, a1 ? host_signal(a1) : 0)); return true; }
    case 328: { if (a1 == 6 && g_act[6].fn < 2) { logf("iosrun: %s called abort()", g_space->name); t.dump("abort"); proc_exit_by(SIGABRT); } Port *p; { Locked l; p = lookup(g_space, a0, T_SEND); } if (!p) { e = 3; return true; } sys(syscall(SYS_tgkill, getpid(), (int)p->kobj2, a1 ? host_signal(a1) : 0)); return true; }
    case 46: { int m = a0; if (m < 1 || m > 31 || (a1 && (m == 9 || m == 17))) { e = 22; return true; } if (a2) { *(u64 *)a2 = g_act[m].fn; *(u32 *)(a2 + 8) = g_act[m].mask; *(u32 *)(a2 + 12) = g_act[m].flags; } if (a1) { g_act[m] = {*(u64 *)a1, *(u64 *)(a1 + 8), *(u32 *)(a1 + 16), *(u32 *)(a1 + 20)}; install(m); } return true; }
    case 48: case 329: { sigset_t o, n; if (a1) n = host_mask(*(u32 *)a1); pthread_sigmask(a0 == 1 ? SIG_BLOCK : a0 == 2 ? SIG_UNBLOCK : SIG_SETMASK, a1 ? &n : nullptr, &o); if (a2) *(u32 *)a2 = mac_mask(o); return true; }
    case 53: { if (a1) { *(u64 *)a1 = t.altsp; *(u64 *)(a1 + 8) = t.altsize; *(u32 *)(a1 + 16) = t.altsp ? 0 : 4; } if (a0) { if (*(u32 *)(a0 + 16) & 4) t.altsp = 0; else { t.altsp = *(u64 *)a0; t.altsize = *(u64 *)(a0 + 8); } } return true; }
    case 111: case 410: { sigset_t m = host_mask(a0); sigsuspend(&m); e = 4; return true; }
    case 330: { sigset_t s = host_mask(*(u32 *)a0); int h = 0; int q = sigwait(&s, &h); if (q) e = bsd_error(q); else *(i32 *)a1 = mac_signal(h); return true; }
    case 52: { sigset_t s; sigpending(&s); *(u32 *)a0 = mac_mask(s); return true; }
    case 184: sig_return(t); return true;
    case 336: { u32 n = t.x(5); e = proc_info(a0, a1, a2, a3, a4, n, r); return true; } case 545: e = proc_info(a0, a1, a2, a5, t.x(6), t.x(7), r); return true;
    case 169: case 170: e = csops(a0, a1, a2, a3); return true;
    case 430: { int f = fcntl(a0, F_DUPFD_CLOEXEC, 6000); if (f < 0) { e = 9; return true; } if (g_handed) files_tidy(); Port *p; { Locked l; p = port_new(K_OTHER, getpid()); p->kobj2 = f; p->ctx = 1; *(u32 *)a1 = name_make_send(g_space, p); } std::lock_guard g(g_handedmu); g_handedout.push_back({p, f}); g_handed = g_handedout.size(); return true; }
    case 431: sys(fileport_fd(a0)); return true;
    }
    return false;
}

// Named semaphores: one list for the whole phone. A program holds the address of one in the shared region; one that was unlinked stays for
// those who have it open. iOS also uses them as plain marks: "purplebuddy.sentinel" tells every program that Setup need not run.
struct NamedSem { NamedSem *next; char name[32]; u32 value; bool gone; u64 magic; };
constexpr u64 kSemMagic = 0x6d65732d64656d61;
int named_sem(int nr, u64 a0, u32 flags, u32 value, i64 *r) {
    if (nr == 268 || nr == 270) {
        const std::string n = gs(a0); if (n.empty()) return 22; if (n.size() > 31) return 63; Locked l; NamedSem *s = SH->sems; while (s && (s->gone || n != s->name)) s = s->next;
        if (nr == 270) { if (!s) return 2; s->gone = true; return 0; }
        if (s) { if ((flags & 0xa00) == 0xa00) return 17; *r = (i64)s; return 0; } if (!(flags & 0x200)) return 2; if (value > 0x7fffffff) return 22;
        s = (NamedSem *)sh_alloc(sizeof *s); memset(s, 0, sizeof *s); strcpy(s->name, n.c_str()); s->value = value; s->magic = kSemMagic; s->next = SH->sems; SH->sems = s; *r = (i64)s; return 0; }
    NamedSem *s = (NamedSem *)a0; if (a0 < kShared || a0 >= kShared + kSharedSize - sizeof *s || a0 & 7 || s->magic != kSemMagic) return 22;
    if (nr == 269) return 0; if (nr == 273) { __atomic_add_fetch(&s->value, 1, 5); futex_wake(&s->value, 1); return 0; }
    for (;;) { u32 v = __atomic_load_n(&s->value, 5); while (v) if (__atomic_compare_exchange_n(&s->value, &v, v - 1, false, 5, 5)) return 0; if (nr == 272) return 35; errno = 0; futex_wait(&s->value, 0, nullptr); if (errno == EINTR) return 4; }
}
