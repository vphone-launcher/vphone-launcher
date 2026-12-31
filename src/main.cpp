#include "half.h"
#include <malloc.h>
#include <cmath>
#include <dirent.h>
#include "guest.h"
#include "ipc.h"
#include <csignal>
#include <ucontext.h>
#include <filesystem>
#include <fstream>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cstdarg>
#include <elf.h>
#include <fcntl.h>
#include <mutex>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/random.h>
#include <sys/syscall.h>
#include <signal.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
using namespace Dynarmic;
int g_trace;
thread_local Thread *t_cur;
extern char **environ;

static int g_log = 2;
static thread_local char *t_join; static thread_local size_t t_joined; constexpr size_t kJoin = 16384;     // a report's lines, written at once
void logf(const char *fmt, ...) {
    char b[2048]; va_list a; va_start(a, fmt); int n = vsnprintf(b, sizeof b - 1, fmt, a); va_end(a);
    if (n > (int)sizeof b - 2) n = sizeof b - 2;
    b[n++] = '\n'; if (t_join && t_joined + n <= kJoin) { memcpy(t_join + t_joined, b, n); t_joined += n; return; } (void)!write(g_log, b, n);
}
void die(const char *fmt, ...) {
    char b[1024]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
    logf("iosrun: %s", b); if (t_cur) t_cur->dump("fatal"); _exit(70);
}
u64 mach_now() { timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 24000000ull + ts.tv_nsec * 24ull / 1000; }
u64 Callbacks::GetCNTPCT() { return mach_now(); }

// The Apple X1 forms the translator doesn't know, as the older instruction with the same effect. PAC is a no-op here
// (signing leaves the pointer as it is), so the PAuth_LR forms sign nothing and their returns are plain returns.
static u32 lower_x1(u32 i) {
    constexpr u32 NOP = 0xd503201f, RET = 0xd65f03c0;
    switch (i) {
    case 0xdac1a3fe: case 0xdac1a7fe: case 0xdac183fe: case 0xdac187fe:   // PAC{I,NBI}{A,B}SPPC
    case 0xdac18bfe: case 0xdac18ffe: case 0xdac1bbfe: case 0xdac1bffe:   // {PAC,AUT}I{A,B}171615
    case 0xd50324ff: return NOP;                                          // PACM
    }
    if ((i & 0xfffff81f) == 0xdac1901e) return NOP;                       // AUTI{A,B}SPPC Xn
    if ((i & 0xffffc000) == 0xdac10000) return NOP;                       // PAC*, AUT* with a register: right after a CSSC one the translator would hand it back
    if ((i & 0xffc0001f) == 0xf380001f) return NOP;                       // AUTI{A,B}SPPC label
    if ((i & 0xff80001f) == 0x5500001f) return RET;                       // RETA{A,B}SPPC label
    if ((i & 0xfffffbe0) == 0xd65f0be0) return RET;                       // RETA{A,B}(SPPC Xm)
    if ((i & 0xbfe0e000) == 0x9a002000) {                                 // {ADD,SUB}PT: ADD/SUB (extended, UXTX), which shifts by up to 4 only
        if (((i >> 10) & 7) > 4 && (i & 31) != 31 && ((i >> 5) & 31) != 31) return (i & 0x40000000 ? 0xcb000000 : 0x8b000000) | (i & 0x1f1fff);
        return (i & 0x40000000 ? 0xcb206000 : 0x8b206000) | (i & 0x1f1fff);
    }
    if ((i & 0xffe00000) == 0x9b600000) return (i & 0x1fffff) | 0x9b000000;  // M{ADD,SUB}PT
    // SPRR/TPRO state (S3_6_C15_C1_5): a plain register for us; TPIDR_EL0 is free, nothing in the guest reads it.
    if ((i & 0xffffffe0) == 0xd51ef1a0) return 0xd51bd040 | (i & 31);
    if ((i & 0xffffffe0) == 0xd53ef1a0) return 0xd53bd040 | (i & 31);
    return i;
}
Callbacks g_calls;
u32 oslog_code(u64 a, u32 is), debug_code(u64 a, u32 is); extern std::atomic<bool> g_debugged; bool debug_exception(Thread &t, u64 pc), debug_fault(int sig, u64 at); void thread_gate(Thread &t), debug_add(Thread *t), debug_remove(Thread *t), debug_gate(Thread &t), debug_stepped(Thread &t), debug_start(u64 exe, u64 entry), debug_ended(int code, int sig);
std::optional<u32> Callbacks::MemoryReadCode(u64 a) { return a < 0x10000 ? std::nullopt : std::optional<u32>(debug_code(a, oslog_code(a, lower_x1(*(u32 *)a)))); }

// Instructions the translator hands back: FEAT_CSSC.
void Thread::InterpreterFallback(u64 pc, size_t n) {
    for (size_t k = 0; k < n; k++, pc += 4) {
        u32 i = lower_x1(*(u32 *)pc); const bool sf = i >> 31; const int rd = i & 31, rn = (i >> 5) & 31, rm = (i >> 16) & 31;
        auto rd64 = [&](int r) { u64 v = r == 31 ? 0 : x(r); return sf ? v : (u64)(u32)v; };
        u64 a = rd64(rn), v = 0; bool ok = true;
        auto mm = [&](int kind, u64 b) {
            i64 sa = sf ? (i64)a : (i32)a, sb = sf ? (i64)b : (i32)b;
            return kind == 0 ? (sa > sb ? a : b) : kind == 1 ? (a > b ? a : b) : kind == 2 ? (sa < sb ? a : b) : (a < b ? a : b);
        };
        // fjcvtzs: a JavaScript number to a 32-bit one, wrapping round; "equal" says that nothing was lost.
        if ((i & 0xfffffc00) == 0x1e7e0000) {
            const auto w = jit->GetVector(rn); double d; memcpy(&d, &w, 8); u32 o = 0; bool same = false;
            if (std::isfinite(d)) { const double c = std::trunc(d); double m = std::fmod(c, 4294967296.0); if (m < 0) m += 4294967296.0; o = (u32)(u64)m; same = c == d && c >= -2147483648.0 && c <= 2147483647.0 && !(d == 0 && std::signbit(d)); }
            if (rd != 31) setx(rd, o); jit->SetPstate((jit->GetPstate() & 0x0fffffff) | (same ? 0x40000000u : 0)); jit->SetPC(pc + 4); continue;
        }
        if (i == 0xd503201f) { jit->SetPC(pc + 4); continue; }
        if ((i & 0x7ffffc00) == 0x5ac01800) v = a ? __builtin_ctzll(a) : (sf ? 64 : 32);
        else if ((i & 0x7ffffc00) == 0x5ac01c00) v = __builtin_popcountll(a);
        else if ((i & 0x7ffffc00) == 0x5ac02000) v = sf ? ((i64)a < 0 ? 0 - a : a) : ((i32)a < 0 ? 0u - (u32)a : a);
        else if ((i & 0x7fe0f000) == 0x1ac06000) v = mm((i >> 10) & 3, rd64(rm));
        else if ((i & 0x7ff00000) == 0x11c00000) { int kind = (i >> 18) & 3; u64 b = (i >> 10) & 255; if (!(kind & 1)) b = (u64)(i64)(int8_t)b; v = mm(kind, sf ? b : (u32)b); }
        else { struct Regs { Thread &t; u64 x(u32 n) { return t.x(n); } void setx(u32 n, u64 v) { t.setx(n, v); } half::Vec v(u32 n) { auto w = t.jit->GetVector(n); half::Vec o; memcpy(&o, &w, 16); return o; } void setv(u32 n, const half::Vec &o) { auto w = t.jit->GetVector(n); memcpy(&w, &o, 16); t.jit->SetVector(n, w); }
                u32 nzcv() { return t.jit->GetPstate() >> 28; } void setnzcv(u32 f) { t.jit->SetPstate((t.jit->GetPstate() & 0x0fffffff) | f << 28); } } r{*this}; if (half::step(i, r)) { jit->SetPC(pc + 4); continue; } ok = false; }
        if (!ok) { logf("iosrun: unknown instruction %08x at %#lx", *(u32 *)pc, pc); dump("unknown instruction"); _exit(71); }
        if (rd != 31) setx(rd, sf ? v : (u32)v);
        jit->SetPC(pc + 4);
    }
}
void Thread::ExceptionRaised(u64 pc, A64::Exception e) {
    if (e == A64::Exception::Yield || e == A64::Exception::WaitForEvent || e == A64::Exception::SendEvent || e == A64::Exception::SendEventLocal || e == A64::Exception::WaitForInterrupt) return;
    if (e == A64::Exception::UnallocatedEncoding || e == A64::Exception::ReservedValue) { InterpreterFallback(pc, 1); return; }
    if (debug_exception(*this, pc)) return;
    logf("iosrun: exception %d at %#lx (%08x)", (int)e, pc, pc > 0x10000 ? *(u32 *)pc : 0); dump("exception"); debug_ended(0, 5); _exit(72);
}
// The program wrote code and says so (JavaScript's compiler does): what was translated from there before is dropped.
void Thread::InstructionCacheOperationRaised(A64::InstructionCacheOperation op, u64 a) { if (op == A64::InstructionCacheOperation::InvalidateByVAToPoU) jit->InvalidateCacheRange(untag(a) & ~63ull, 64); else jit->ClearCache(); }
void Thread::dump(const char *why) {
    char all[kJoin]; t_joined = 0; t_join = all; struct Out { ~Out() { char *b = t_join; t_join = nullptr; (void)!write(g_log, b, t_joined); } } out;
    logf("-- %s: tid %lu pc %#lx sp %#lx lr %#lx of %s %d", why, tid, jit->GetPC(), jit->GetSP(), x(30), g_space ? g_space->name : "?", g_space ? g_space->pid : 0);
    if (!strcmp(why, "where") && i32(x(16)) == -47 && (x(1) & 1) && u32(x(3)) && g_space && os_trylock(&SH->lock)) {   // in a message call: who is asked (without waiting for the lock, this is a signal handler)
        Entry *e = entry(g_space, u32(x(3))); Port *q = e ? e->p : nullptr; char who[160]; snprintf(who, sizeof who, "   asks port %#x of %s %d, message %u, %u waiting there%s", u32(x(3)), q && q->rspace ? q->rspace->name : q ? "nobody" : "?", q && q->rspace ? q->rspace->pid : 0, u32(x(4) >> 32), q ? q->qn : 0, q && q->dead ? ", dead" : "");
        os_unlock(&SH->lock); logf("%s", who); }
    if (static const bool deep = getenv("IOSRUN_STACK"); deep) { u64 w[96]{}; iovec to{w, sizeof w}, from{(void *)jit->GetSP(), sizeof w}; if (process_vm_readv(getpid(), &to, 1, &from, 1, 0) > 0) { std::string q; char b[24]; for (u64 v : w) { snprintf(b, sizeof b, " %lx", v); q += b; } logf("   stack:%s", q.c_str()); } }
    // where in which file: the program's own code, and what else is not one of the system's libraries
    struct Map { u64 lo, hi, off; std::string name; }; std::vector<Map> maps; { std::istringstream f(os_maps()); std::string l; while (std::getline(f, l)) { u64 lo, hi, off; const char *b = l.c_str(), *n = strchr(b, '/'); if (n && sscanf(b, "%lx-%lx %*s %lx", &lo, &hi, &off) == 3 && (hi <= 0x180000000 || lo >= 0x300000000)) maps.push_back({lo, hi, off, n}); } }
    auto in = [&](u64 pc) { char b[40]; for (auto &m : maps) if (pc >= m.lo && pc < m.hi) { snprintf(b, sizeof b, " at %#lx", pc - m.lo + m.off); return " in " + m.name + b; } return std::string(); };
    if (const u64 pc = jit->GetPC(); pc < 0x180000000 || pc >= 0x300000000) { const std::string w = in(pc); logf("  %s", w.empty() ? " in memory without a file" : w.c_str()); }
    for (int i = 0; i < 30; i += 5) logf("   x%-2d %016lx %016lx %016lx %016lx %016lx", i, x(i), x(i + 1), x(i + 2), x(i + 3), x(i + 4));
    for (int i = 0; i < 3; i++) { char b[1500]; iovec l{b, sizeof b - 1}, r{(void *)untag(x(i)), sizeof b - 1}; const ssize_t n = process_vm_readv(getpid(), &l, 1, &r, 1, 0); if (n < 8) continue; b[n] = 0; const size_t k = strlen(b); bool text = k >= 8; for (size_t j = 0; j < k && text; j++) text = (u8)b[j] >= 32 || b[j] == '\n' || b[j] == '\t'; if (text) logf("   x%d says: %s", i, b); }
    u64 fp = x(29);
    for (int i = 0; i < 60 && fp > 0x100000 && !(fp & 7) && fp < (1ull << 47); i++) {
        u64 f[2]; memcpy(f, (void *)fp, 16);
        const u64 at = untag(f[1]) & 0x7fffffffff; logf("   #%d pc %#lx%s", i, at, in(at).c_str()); if (f[0] <= fp) break; fp = f[0];
    }
}

// A fault that is not the translator's own: say where the guest was, then die of it.
void proc_exit_by(int); void proc_end(int code); void deliver_signals(Thread &t); void proc_start(const char *path, bool joined); struct Boot { Space *space; u32 argc, envc; u32 len; u32 ignored; bool stopped; char text[]; }; Boot *boot_of(); std::string g_exepath; u32 new_thread_port(u32 want);
static void install_fault_handler();
static void on_where(int, siginfo_t *si, void *) {    // tools/where.sh: every thread says where it is
    if (si && si->si_code != SI_TKILL) { if (DIR *d = opendir("/proc/self/task")) { while (dirent *e = readdir(d)) {
        // the phone's programs have their own process numbers: the last one in the thread's NSpid line is ours
        char f[64], b[4096]; snprintf(f, sizeof f, "/proc/self/task/%.20s/status", e->d_name); const int h = e->d_name[0] == '.' ? -1 : open(f, O_RDONLY); if (h < 0) continue; const ssize_t k = read(h, b, sizeof b - 1); close(h); if (k <= 0) continue; b[k] = 0;
        char *l = strstr(b, "NSpid:"), *q = l ? strchr(l, '\n') : nullptr; if (!q) continue; while (q > l && q[-1] != '\t') q--; syscall(SYS_tgkill, getpid(), atoi(q), SIGRTMIN + 9); } closedir(d); } return; }
    const int e = errno; if (t_cur && t_cur->jit) t_cur->dump("where"); errno = e;
}
static void on_fault(int sig, siginfo_t *si, void *uc) {
    if (debug_fault(sig, (u64)si->si_addr)) g_debugged = false;     // looked at, and told to go on: it ends
    static thread_local bool again; if (again) { (void)!write(g_log, "fault in the fault report\n", 26); proc_exit_by(sig); } again = true; { ucontext_t *u = (ucontext_t *)uc; logf("iosrun: host pc %#llx sp %#llx (binary at %p)", u->uc_mcontext.gregs[REG_RIP], u->uc_mcontext.gregs[REG_RSP], (void *)&install_fault_handler); }
    logf("iosrun: %s: signal %d, address %p", g_space ? g_space->name : "", sig, si->si_addr); if (t_cur) t_cur->dump("fault"); proc_exit_by(sig);
}
// A .NET program does not look whether a reference is null: it uses it, and makes an exception of the fault. Its handler needs to know the instruction and the registers, which the translator remembers for such programs only.
bool catches_faults(); static struct sigaction g_translators[2];
static bool dotnet() { static const bool is = [] { DIR *d = opendir(host_path(g_exepath.substr(0, g_exepath.rfind('/')).c_str()).c_str()); bool y = false; while (dirent *e = d ? readdir(d) : nullptr) if (const size_t n = strlen(e->d_name); n > 4 && !strcmp(e->d_name + n - 4, ".dll")) { y = true; break; } if (d) closedir(d); return y; }(); return is; }
[[noreturn]] static void leave_interpreter() { deliver_signals(*t_cur); t_cur->jit->LeaveInterpreter(); }
static void on_null(int sig, siginfo_t *si, void *uc) {
    auto *g = ((ucontext_t *)uc)->uc_mcontext.gregs; Thread *t = t_cur; const u64 at = (u64)si->si_addr;
    if (t && t->jit && at < 0x100000000 && catches_faults()) {      // the first 4 GB, which no program has
        auto take = [&] { t->fault = at; t->faulted = true; t->sigs |= 1u << 11; };
        if (t->jit->InInterpreter()) { take(); g[REG_RSP] = ((g[REG_RSP] - 256) & ~15ll) - 8; g[REG_RIP] = (long long)&leave_interpreter; return; }
        if (const auto pc = t->jit->GuestAccessAtHostAddress(g[REG_RIP])) { take(); t->fault_write = false; t->jit->SetPC(*pc); g[REG_RIP] = (long long)t->jit->ForceReturnAddress(); return; }
    }
    const struct sigaction &n = g_translators[sig == SIGBUS]; if (n.sa_flags & SA_SIGINFO && n.sa_sigaction) n.sa_sigaction(sig, si, uc); else on_fault(sig, si, uc);
}
static void catch_nulls() { struct sigaction s{}; s.sa_sigaction = on_null; s.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART; sigaction(SIGSEGV, &s, &g_translators[0]); sigaction(SIGBUS, &s, &g_translators[1]); }
static void install_fault_handler() {
    static char alt[65536]; stack_t ss{}; ss.ss_sp = alt; ss.ss_size = sizeof alt; sigaltstack(&ss, nullptr);
    struct sigaction sa{}; sa.sa_sigaction = on_fault; sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP}) sigaction(s, &sa, nullptr);
    struct sigaction w{}; w.sa_sigaction = on_where; w.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART; sigaction(SIGRTMIN + 9, &w, nullptr);
    extern void debug_attach(int, siginfo_t *, void *); w.sa_sigaction = debug_attach; sigaction(SIGRTMIN + 10, &w, nullptr);
}

static A64::UserConfig base_config() {
    A64::UserConfig c{};
    static ExclusiveMonitor mon(256);
    c.global_monitor = &mon;
    c.fastmem_pointer = 0; c.fastmem_address_space_bits = 47; c.silently_mirror_fastmem = false;
    c.fastmem_exclusive_access = true; c.fastmem_unchecked = true; c.recompile_on_fastmem_failure = c.recompile_on_exclusive_fastmem_failure = false;   // guest addresses are ours: a fault is a real one. The notes for it took 16 MB in every program
    c.enable_cycle_counting = false; c.cntfrq_el0 = 24000000; c.wall_clock_cntpct = true;
    c.ptrauth_address_keys_disabled = true; c.ptrauth_address_layout = A64::PAuthAddressLayout{47, false, true};
    static std::array<u64, 2> key; static bool have = getrandom(&key, 16, 0) == 16; (void)have;
    c.ptrauth_generic_key = key;
    c.interpret_threshold = 2; c.link_import_stubs = true;
    c.pinned_regs = {32, 0, 8, -1};
    c.shared_translations = true;
    c.persist_svc_lo = 0x180000000; c.persist_svc_hi = 0x300000000;   // aot.cpp
    c.code_cache_size = 512u << 20; c.fault_pcs = dotnet();
    return c;
}
static std::shared_ptr<A64::Jit::SharedCode> shared_code() {
    static auto s = [] { auto c = base_config(); c.callbacks = &g_calls; c.tpidr_el0 = &t_cur->tpidr; c.tpidrro_el0 = &t_cur->tls; extern void aot_before(), aot_after(std::shared_ptr<A64::Jit::SharedCode>); aot_before(); auto r = A64::Jit::MakeSharedCode(c); aot_after(r); if (dotnet()) catch_nulls(); return r; }();
    return s;
}
static std::atomic<u32> g_cpu{0};
Thread::Thread() {
    { stack_t ss{}, o{}; sigaltstack(nullptr, &o); if (o.ss_flags & SS_DISABLE) { ss.ss_size = 65536; ss.ss_sp = mmap(nullptr, ss.ss_size, 3, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); sigaltstack(&ss, nullptr); } }   // for faults
    t_cur = this; tid = syscall(SYS_gettid);
    auto c = base_config(); c.callbacks = &g_calls; c.processor_id = g_cpu++ % 256; c.tpidr_el0 = &tpidr; c.tpidrro_el0 = &tls;
    jit = std::make_unique<A64::Jit>(c, shared_code()); debug_add(this);
}
Thread::~Thread() { debug_remove(this); }
void Thread::run(u64 pc, u64 sp) {
    if (g_trace) logf("[%lu] thread of %d", tid, getpid());
    jit->SetPC(pc); jit->SetSP(sp);
    while (!done) { const bool dbg = g_debugged; do { thread_gate(*this); if (dbg) debug_gate(*this); } while (held); const bool one = dbg && want == 2; if (one) { jit->ClearHalt((Dynarmic::HaltReason)~0u); jit->Step(); } else jit->Run(); jit->ClearHalt((Dynarmic::HaltReason)~0u); if (jump) { jit->SetPC(jump); jit->SetSP(jump_sp); jump = 0; } if (sigs && !done) deliver_signals(*this); if (one) debug_stepped(*this); }
    state = 1;
}

// ---- Mach-O --------------------------------------------------------------------------------------------------------
Image load_macho(const std::string &path, u64 want) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC); if (fd < 0) die("cannot open %s: %m", path.c_str());
    std::vector<u8> h(0x8000); if (pread(fd, h.data(), h.size(), 0) < 32) die("%s: too short", path.c_str());
    u32 *mh = (u32 *)h.data(); if (mh[0] != 0xfeedfacf) die("%s is not a 64-bit Mach-O file", path.c_str());
    if (32ul + mh[5] > h.size()) { if (mh[5] > 1u << 20) die("%s: load commands too large", path.c_str()); h.resize(32 + mh[5]); if (pread(fd, h.data(), h.size(), 0) != (ssize_t)h.size()) die("%s: too short", path.c_str()); mh = (u32 *)h.data(); }
    Image im; u64 lo = ~0ull, hi = 0; u8 *p = h.data() + 32;
    auto each = [&](auto fn) { u8 *q = p; for (u32 i = 0; i < mh[4]; i++) { u32 *c = (u32 *)q; fn(c[0], q); q += c[1]; } };
    each([&](u32 cmd, u8 *q) { if (cmd != 0x19) return; u64 *s = (u64 *)(q + 24); if (!strncmp((char *)q + 8, "__PAGEZERO", 16)) return; lo = std::min(lo, s[0]); hi = std::max(hi, s[0] + s[1]); });
    if (want == 0) want = lo;
    im.slide = want - lo; im.base = want; im.end = pgup(hi + im.slide);
    if (!os_map(want, im.end - want, 0)) die("cannot place %s at %#lx: %m", path.c_str(), want);
    each([&](u32 cmd, u8 *q) {
        if (cmd == 0x19) {
            u64 *s = (u64 *)(q + 24); u32 prot = *(u32 *)(q + 60); if (!strncmp((char *)q + 8, "__PAGEZERO", 16) || !s[1]) return;
            u64 at = s[0] + im.slide, fsz = (s[3] + 0xfff) & ~0xfffull;
            int pr = (prot & 1 ? PROT_READ : 0) | (prot & 2 ? PROT_WRITE : 0);
            if (s[3] && !os_map_file(at, fsz, pr | 2, fd, s[2], kOver)) die("cannot map a segment of %s: %m", path.c_str());
            if (s[3] & 0xfff) memset((void *)(at + s[3]), 0, fsz - s[3]);
            if (pgup(s[1]) > fsz) os_map(at + fsz, pgup(s[1]) - fsz, pr, kOver);
            if (s[3]) os_protect(at, fsz, pr);
        } else if (cmd == 5) im.entry = *(u64 *)(q + 16 + 32 * 8) + im.slide;   // LC_UNIXTHREAD: pc
        else if (cmd == 0x80000028) im.entry = im.base + *(u64 *)(q + 8);
    });
    close(fd); return im;
}

// ---- start ---------------------------------------------------------------------------------------------------------
int main(int argc, char **argv) {
    prctl(PR_SET_THP_DISABLE, 1, 2, 0, 0);   // 2 = except where asked for: a 2 MB page around small buffers cost 1 MB in every program
    mallopt(M_ARENA_MAX, 4); mallopt(M_MMAP_THRESHOLD, 256 << 10); mallopt(M_TRIM_THRESHOLD, 256 << 10);   // by default every thread gets a pool of its own, half of it free: 1.3 GB in a whole phone
    extern void aot_layout(char **); aot_layout(argv);
#ifdef __linux__
    { extern char __bss_start, _end; const u64 lo = (u64)&__bss_start & ~4095ull, hi = ((u64)&_end + 4095) & ~4095ull; madvise((void *)lo, hi - lo, MADV_NOHUGEPAGE); }   // 2 MB in every program for the few pages in use
#endif
    if (argc < 2) { fprintf(stderr, "usage: iosrun /iphone/path/of/program [args]\n"); return 64; }
    if (const char *t = getenv("IOSRUN_TRACE")) g_trace = atoi(t);
    if (const char *o = getenv("IOSRUN_TRACE_ONLY"); o && argc > 1) { const char *b = strrchr(argv[1], '/'); if ((std::string(",") + o + ",").find("," + std::string(b ? b + 1 : argv[1]) + ",") == std::string::npos) g_trace = 0; }   // only these programs
    { rlimit l; getrlimit(RLIMIT_NOFILE, &l); l.rlim_cur = std::min<rlim_t>(l.rlim_max, 65536); setrlimit(RLIMIT_NOFILE, &l); }
    if (const char *f = getenv("IOSRUN_LOG")) { int d = open(f, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644); g_log = fcntl(d, F_DUPFD_CLOEXEC, 5000); close(d); } else g_log = fcntl(2, F_DUPFD_CLOEXEC, 5000);
    if (g_log < 0) g_log = 2;
    if (!strcmp(argv[1], "--gpu")) { extern int gpu_main(); return gpu_main(); }
    install_fault_handler(); const char *join = getenv("IOSRUN_JOIN"); g_exepath = argv[1];
#ifdef _WIN32   // process 1 is a program of its own, and this one waits for it: when it ends, all end
    if (!join && !getenv("IOSRUN_FIRST") && (getenv("IOSRUN_INIT") || !strcmp(argv[1], "/sbin/launchd"))) {
        const std::string shm = host_path("/private/var/shm"); if (DIR *d = opendir(shm.c_str())) { while (dirent *e = readdir(d)) unlink((shm + "/" + e->d_name).c_str()); closedir(d); } (void)!chdir(host_path("/").c_str());
        setenv("IOSRUN_SHM", ("/dev/shm/iosrun-" + std::to_string(getpid())).c_str(), 1); setenv("IOSRUN_FIRST", "1", 1); if (!strcmp(argv[1], "/sbin/launchd")) if (FILE *f = fopen((device_dir() + "/boot.new").c_str(), "w")) { fprintf(f, "%s\n%lu %zu %zu %zu\n", getenv("IOSRUN_SHM"), kShared, offsetof(Shared, screen), offsetof(Shared, input), offsetof(Shared, near)); fclose(f); rename((device_dir() + "/boot.new").c_str(), (device_dir() + "/boot").c_str()); }
        signal(SIGINT, SIG_IGN); int c, st; { Plan p; p.first = true; c = p.start(argv, environ, false); } if (c < 0) die("process 1: %m"); while (waitpid(c, &st, 0) < 0 && errno == EINTR) {} return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    }
#else
    if (!join && (getenv("IOSRUN_INIT") || !strcmp(argv[1], "/sbin/launchd"))) {   // process 1 of its own process space: when it ends, all end
        { extern void net_helper(); net_helper(); } const uid_t u = getuid(); const gid_t gr = getgid(); if (unshare(CLONE_NEWUSER | CLONE_NEWPID | CLONE_NEWNET)) die("unshare: %m");
        for (auto [f, v] : {std::pair<const char *, std::string>{"/proc/self/setgroups", "deny"}, {"/proc/self/uid_map", "0 " + std::to_string(u) + " 1"}, {"/proc/self/gid_map", "0 " + std::to_string(gr) + " 1"}}) { int d = open(f, O_WRONLY); if (write(d, v.c_str(), v.size()) < 0) die("%s: %m", f); close(d); }
        { extern void net_setup(), net_connect(); net_setup(); net_connect(); }
        { std::error_code ec; std::filesystem::remove_all(host_path("/private/var/shm"), ec); (void)!chdir(host_path("/").c_str()); } setenv("IOSRUN_SHM", ("/dev/shm/iosrun-" + std::to_string(getpid())).c_str(), 1); if (!strcmp(argv[1], "/sbin/launchd")) if (FILE *f = fopen((device_dir() + "/boot.new").c_str(), "w")) { fprintf(f, "%s\n%lu %zu %zu %zu\n", getenv("IOSRUN_SHM"), kShared, offsetof(Shared, screen), offsetof(Shared, input), offsetof(Shared, near)); fclose(f); rename((device_dir() + "/boot.new").c_str(), (device_dir() + "/boot").c_str()); }   // for the window and the app: the region, the address its pointers count from, and where in it to look
        signal(SIGINT, SIG_IGN); pid_t c = fork(); if (c) { static pid_t kid; kid = c; signal(SIGTERM, [](int) { kill(kid, SIGKILL); }); int st; while (waitpid(c, &st, 0) < 0 && errno == EINTR) {} unlink(getenv("IOSRUN_SHM")); return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st); }
        prctl(PR_SET_PDEATHSIG, SIGKILL);
    }
#endif
    ipc_init(join); proc_start(argv[1], join); 
    if (const char *as = join && !boot_of() ? getenv("IOSRUN_AS") : nullptr) { Locked l; Space *of = nullptr; for (auto &[i, o] : *SH->spaces) if (!o->dead && !strcmp(o->name, as)) of = o; if (!of) die("no program %s in that boot", as);   // tools/in.sh: a program started from outside, with the services and the user of one inside
        g_space->uid = of->uid; g_space->gid = of->gid; g_space->persona = of->persona; g_space->ppid = 1; for (int i = 4; i < 16; i++) if (Port *q = of->special[i]) { q->srights++; port_ref(q); g_space->special[i] = q; } }
    std::string argline = argv[1]; if (Boot *q = boot_of()) { const char *c = q->text; c += strlen(c) + 1; for (u32 i = 0; i < q->argc; i++, c += strlen(c) + 1) if (i) argline += std::string(" ") + c; }
    if (g_trace) logf("[%d] is %s", getpid(), argv[1]);
    for (const char *p : {"/System/Library/Filesystems/apfs.fs/apfs_boot_util", "/sbin/fsck", "/sbin/mount", "/usr/libexec/keybagd --init", "/usr/libexec/usermanagerd --init"}) if (argline == p || !strcmp(argv[1], p)) { if (g_trace) logf("%s: skipped, the folders are already in place", p); proc_end(0); }
    commpage_init();
    Image exe = load_macho(host_path(argv[1]), 0);
    Image dyld = load_macho(host_path("/usr/lib/dyld"), 0x2ff000000);
    const u64 ssize = 8 << 20, stop = 0x17f000000;
    if (!os_map(stop - ssize, ssize, 3)) die("no stack: %m");
    u64 sp = stop - 64; std::vector<u64> av, ev, ap;
    auto push = [&](const std::string &s) { sp -= s.size() + 1; memcpy((void *)sp, s.c_str(), s.size() + 1); return sp; };
    char b[256]; u64 r[6]; (void)!getrandom(r, sizeof r, 0);
    ap.push_back(push(std::string("executable_path=") + argv[1]));
    snprintf(b, sizeof b, "stack_guard=0x%lx", r[0] & ~0xffull); ap.push_back(push(b));
    snprintf(b, sizeof b, "malloc_entropy=0x%lx,0x%lx", r[1], r[2]); ap.push_back(push(b));
    snprintf(b, sizeof b, "ptr_munge=0x%lx", r[3]); ap.push_back(push(b));
    snprintf(b, sizeof b, "main_stack=0x%lx,0x%lx,0x%lx,0x%lx", stop, ssize, stop - ssize, ssize); ap.push_back(push(b));
    ap.push_back(push("executable_file=0x1a01000002,0x100")); ap.push_back(push("dyld_file=0x1a01000002,0x101"));
    ap.push_back(push("arm64e_abi=os")); ap.push_back(push("executable_boothash=" + std::string(40, 'a'))); ap.push_back(push("executable_cdhash=" + std::string(40, 'b'))); ap.push_back(push("th_port=0x103"));
    if (Boot *q = boot_of()) { const char *c = q->text; c += strlen(c) + 1; for (u32 i = 0; i < q->argc + q->envc; i++, c += strlen(c) + 1) (i < q->argc ? av : ev).push_back(push(c)); }
    else {
    for (int i = 1; i < argc; i++) av.push_back(push(argv[i]));
    ev.push_back(push("PATH=/usr/bin:/bin:/usr/sbin:/sbin")); ev.push_back(push("HOME=/var/root"));
    // our helpers in the phone (its hinge, tilt sensors, camera...), which launchd passes on to the programs that need them
    if (const char *h = "/usr/lib/launchdhook-vphone.dylib"; !strcmp(argv[1], "/sbin/launchd") && !access(host_path(h).c_str(), R_OK)) { const std::string all = file_text(host_path("/sbin/launchd")); if (all.find(h) == std::string::npos) ev.push_back(push(std::string("DYLD_INSERT_LIBRARIES=") + h)); }
    for (char **e = environ; *e; e++) if (!strncmp(*e, "IOS_", 4)) ev.push_back(push(*e + 4)); }   // IOS_X=y -> X=y in the guest
    sp &= ~15ull; std::vector<u64> k{exe.base, av.size()};
    for (u64 v : av) k.push_back(v); k.push_back(0);
    for (u64 v : ev) k.push_back(v); k.push_back(0);
    for (u64 v : ap) k.push_back(v); k.push_back(0);
    if (k.size() & 1) k.push_back(0);
    sp -= k.size() * 8; memcpy((void *)sp, k.data(), k.size() * 8);
    Thread t; t.port = new_thread_port(0x103); debug_start(exe.base, exe.entry);
    if (g_trace) logf("program %#lx, dyld %#lx entry %#lx, sp %#lx", exe.base, dyld.base, dyld.entry, sp);
    t.run(dyld.entry, sp);
    sigset_t all; sigfillset(&all); pthread_sigmask(SIG_SETMASK, &all, nullptr); for (;;) pause();   // the first thread has ended; the others go on
}
