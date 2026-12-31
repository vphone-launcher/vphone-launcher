// A debugger's view of one program: it speaks the GDB remote protocol, as Apple's debugserver does, so `lldb` works with it.
// The program whose name is in SH->debug stops where its own code begins (its libraries are loaded then) and waits at SH->debugsock. A program that runs
// already joins in when it gets the signal SIGRTMIN+10 (`ios debug APP --attach`).
// It translates everything for itself, so a breakpoint may be anywhere; one is a BRK that only the translator sees, the program's memory stays as it is.
// Threads: `want` says what the debugger wants of one (0 go on, 1 stay, 2 one instruction), `state` where it is (0 runs its code, 1 in a system call, 2 stays).
// One in a system call counts as stopped: it cannot leave the call while it is to stay.
#include "guest.h"
#include "ipc.h"
#include <atomic>
#include <algorithm>
#include <climits>
#include <cerrno>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <poll.h>
#include <signal.h>
#include <sstream>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <thread>
#include <ucontext.h>
#include <unistd.h>
std::atomic<bool> g_debugged{false}; extern thread_local Thread *t_cur; extern std::string g_exepath;
static std::mutex g_tm; static std::vector<Thread *> g_all; static int g_default; static std::map<u64, int> g_breaks; static std::mutex g_bm; static u64 g_entry, g_exe; static int g_event = -1, g_sock = -1; static std::atomic<bool> g_going{false};
enum { NONE, TRAP, STEP, FAULT, STOPPED };

void debug_add(Thread *t) { std::lock_guard g(g_tm); t->want = g_default; g_all.push_back(t); }
void debug_remove(Thread *t) { std::lock_guard g(g_tm); g_all.erase(std::remove(g_all.begin(), g_all.end(), t), g_all.end()); }
static void tell() { u64 one = 1; (void)!write(g_event, &one, 8); }
static void wait_here(Thread &t) { t.state = 2; while (t.want == 1) os_wait(&t.want, 1, nullptr, false); }
void debug_gate(Thread &t) { for (;;) { t.state = 0; if (t.want != 1) return; wait_here(t); } }              // before its code runs
void debug_stepped(Thread &t) { int two = 2; if (t.want.compare_exchange_strong(two, 1)) { t.why = STEP; t.state = 2; tell(); } }
// thread_suspend and what goes with it, which a garbage collector (Unity's, for one) stops a program's threads with. A thread runs none of its code from when this returns until as many
// thread_resume have come. One in a system call may finish that, and stays before its next instruction. Who stops one sets `held` and then looks at `state`; the thread sets `state` and then looks at `held`: so one of them sees the other.
void thread_gate(Thread &t) { for (;;) { t.state = 0; if (!t.held) return; t.state = 2; for (int n; (n = t.held);) os_wait(&t.held, n, nullptr, false); } }
static Thread *thread_of(u64 id);
int thread_hold(u64 tid, bool stop) {
    { std::lock_guard g(g_tm); Thread *t = thread_of(tid); if (!t) return 37; if (!stop) { int n = t->held; do if (!n) return 5; while (!t->held.compare_exchange_weak(n, n - 1)); if (n == 1) os_wake(&t->held, 1, false); return 0; } t->held++; t->jit->HaltExecution(); if (t == t_cur) return 0; }
    for (int i = 0; i < 40000; i++) { { std::lock_guard g(g_tm); Thread *t = thread_of(tid); if (!t || t->state) return 0; } if (i < 200) sched_yield(); else usleep(50); }
    logf("iosrun: a thread of %s does not stop", g_space->name); return 0;
}
// Its registers as thread_get_state gives them; how many words there are, 0 if there is no such thread or kind
u32 thread_words(u64 tid, u32 kind, u32 *o) {
    std::lock_guard g(g_tm); Thread *t = thread_of(tid); if (!t) return 0; auto &j = *t->jit; u32 n = 0; if (kind == 1) { o[0] = 6; o[1] = 68; n = 2; kind = 6; }              // 1: with a head that says which it is
    if (kind == 6) { u64 r[34]; for (int i = 0; i < 31; i++) r[i] = j.GetRegister(i); r[31] = j.GetSP(); r[32] = j.GetPC(); r[33] = j.GetPstate(); memcpy(o + n, r, sizeof r); return n + 68; }
    if (kind == 17) { for (int i = 0; i < 32; i++) { const auto v = j.GetVector(i); memcpy(o + 4 * i, &v, 16); } o[128] = j.GetFpsr(); o[129] = j.GetFpcr(); return 130; }
    if (kind == 7) { memset(o, 0, 16); return 4; } return 0;
}
static void server();
// A BRK or an instruction that stops the program: true if a debugger takes care of it
bool debug_exception(Thread &t, u64 pc) {
    if (!g_debugged) return false; bool ours; { std::lock_guard g(g_bm); ours = g_breaks.count(pc); } const bool start = pc && pc == g_entry; if (!ours && (g_sock < 0 || t.passed == pc)) return false;   // nobody looks, or shown already and told to go on: it ends as without a debugger
    if (start) { { std::lock_guard g(g_bm); g_breaks.erase(pc); } g_entry = 0; t.jit->InvalidateCacheRange(pc, 4); server(); }
    t.jit->SetPC(pc); t.why = start ? STOPPED : TRAP; t.whyat = pc; t.want = 1; t.jit->HaltExecution(); tell(); return true; }
bool debug_fault(int sig, u64 at) { if (!g_debugged || !t_cur || !g_all.size() || g_sock < 0) return false; Thread &t = *t_cur; t.why = FAULT; t.whyat = at; t.sigpid = sig; t.want = 1; t.state = 2; tell(); wait_here(t); return true; }
u32 debug_code(u64 a, u32 is) { if (!g_debugged) return is; std::lock_guard g(g_bm); return g_breaks.count(a) ? 0xd4200000 : is; }

static void changed(u64 a, u64 n) { std::lock_guard g(g_tm); if (g_all.size()) g_all[0]->jit->InvalidateCacheRange(a & ~3ull, n + 3); }   // translations are shared by the threads
static void stop_all() {
    { std::lock_guard g(g_tm); g_default = 1; for (Thread *t : g_all) { t->want = 1; t->jit->HaltExecution(); } }
    for (int i = 0; i < 40000; i++) { { std::lock_guard g(g_tm); if (std::all_of(g_all.begin(), g_all.end(), [](Thread *t) { return t->state != 0; })) return; } usleep(50); }
    logf("iosrun: debugger: a thread of %s does not stop", g_space->name);
}
static void go(const std::map<u64, int> &how, int rest) {      // what each thread does next: 0 go on, 1 stay, 2 one instruction
    std::lock_guard g(g_tm); g_default = rest == 1; for (Thread *t : g_all) { auto i = how.find(t->tid); const int w = i == how.end() ? rest : i->second; if (w == 1) continue; t->passed = t->why == TRAP && !g_breaks.count(t->whyat) ? t->whyat : 0; t->why = NONE; t->want = w; os_wake(&t->want, 1, false); } }
static Thread *thread_of(u64 id) { for (Thread *t : g_all) if (t->tid == id) return t; return nullptr; }

// ---- registers -----------------------------------------------------------------------------------------------------------------
// 0-28 x, 29 fp, 30 lr, 31 sp, 32 pc, 33 cpsr, 34-65 v, 66 fpsr, 67 fpcr
static u32 reg_size(int n) { return n < 33 ? 8 : n == 33 || n > 65 ? 4 : 16; }
static std::string reg_read(Thread &t, int n) { u64 v[2]{}; auto &j = *t.jit; if (n < 31) v[0] = j.GetRegister(n); else if (n == 31) v[0] = j.GetSP(); else if (n == 32) v[0] = j.GetPC(); else if (n == 33) v[0] = j.GetPstate(); else if (n < 66) { auto q = j.GetVector(n - 34); v[0] = q[0]; v[1] = q[1]; } else v[0] = n == 66 ? j.GetFpsr() : j.GetFpcr(); return std::string((char *)v, reg_size(n)); }
static void reg_write(Thread &t, int n, const std::string &b) { u64 v[2]{}; memcpy(v, b.data(), std::min<size_t>(b.size(), 16)); auto &j = *t.jit; if (n < 31) j.SetRegister(n, v[0]); else if (n == 31) j.SetSP(v[0]); else if (n == 32) j.SetPC(v[0]); else if (n == 33) j.SetPstate(v[0]); else if (n < 66) j.SetVector(n - 34, {v[0], v[1]}); else if (n == 66) j.SetFpsr(v[0]); else if (n == 67) j.SetFpcr(v[0]); }
static std::string reg_info(u32 n) {
    if (n > 67) return "E45"; char b[400]; u32 off = 0; for (u32 i = 0; i < n; i++) off += reg_size(i); std::string name = n < 29 ? "x" + std::to_string(n) : n == 29 ? "fp" : n == 30 ? "lr" : n == 31 ? "sp" : n == 32 ? "pc" : n == 33 ? "cpsr" : n < 66 ? "v" + std::to_string(n - 34) : n == 66 ? "fpsr" : "fpcr";
    const bool v = n > 33 && n < 66; snprintf(b, sizeof b, "name:%s;bitsize:%u;offset:%u;encoding:%s;format:%s;set:%s;", name.c_str(), reg_size(n) * 8, off, v ? "vector" : "uint", v ? "vector-uint8" : "hex", n > 33 ? "Floating Point Registers" : "General Purpose Registers"); std::string s = b;
    if (n < 32 || v) { const int d = v ? 64 + n - 34 : n; s += "ehframe:" + std::to_string(d) + ";dwarf:" + std::to_string(d) + ";"; } if (n == 32) s += "dwarf:32;"; if (n < 8) s += "generic:arg" + std::to_string(n + 1) + ";"; if (n == 29) s += "alt-name:x29;generic:fp;"; if (n == 30) s += "alt-name:x30;generic:ra;"; if (n == 31) s += "generic:sp;"; if (n == 32) s += "generic:pc;"; if (n == 33) s += "generic:flags;"; return s; }

// ---- memory --------------------------------------------------------------------------------------------------------------------
static std::string mem_read(u64 a, size_t n) { std::string o(n, 0); size_t k = 0; a = untag(a); while (k < n) { const size_t z = std::min(n - k, 4096 - ((a + k) & 4095)); iovec l{&o[k], z}, r{(void *)(a + k), z}; const ssize_t g = process_vm_readv(getpid(), &l, 1, &r, 1, 0); if (g <= 0) break; k += g; } o.resize(k); return o; }
struct Region { u64 lo, hi; int prot; std::string name; };
static Region region(u64 a) { Region o{0, 1ull << 47, 0, ""}; { std::istringstream f(os_maps()); std::string line; char p[8]; u64 lo, hi, end = 0; while (std::getline(f, line)) if (const char *b = line.c_str(); sscanf(b, "%lx-%lx %7s", &lo, &hi, p) == 3) { if (a < lo) { o = {end, lo, 0, ""}; break; } if (a < hi) { const char *n = strchr(b, '/'); o = {lo, hi, (p[0] == 'r') | (p[1] == 'w') << 1 | (p[0] == 'r') << 2, n ? std::string(n, strcspn(n, "\n")) : ""}; break; } end = hi; o.lo = end; } } return o; }
static bool mem_write(u64 a, const std::string &d) {
    a = untag(a); for (size_t k = 0; k < d.size();) { const size_t z = std::min(d.size() - k, 4096 - ((a + k) & 4095)); iovec l{(void *)&d[k], z}, r{(void *)(a + k), z}; if (process_vm_writev(getpid(), &l, 1, &r, 1, 0) != (ssize_t)z) { const Region g = region(a + k); void *pg = (void *)((a + k) & ~4095ull); if (g.name.empty() && !g.prot) return false; if (!os_protect((u64)pg, 4096, PROT_READ | PROT_WRITE)) return false; memcpy((void *)(a + k), &d[k], z); os_protect((u64)pg, 4096, g.prot & 3); } k += z; }
    changed(a, d.size()); return true; }

// ---- the libraries ---------------------------------------------------------------------------------------------------------------
u64 dyld_infos(u64 *size) {                                                 // struct dyld_all_image_infos of the shared cache's dyld
    static std::atomic<u64> at{0}, z{0}; if (at) { if (size) *size = z; return at; } const u64 h = 0x180000000; const u32 io = *(u32 *)(h + 0x1c0), n = *(u32 *)(h + 0x1c4);
    for (u32 i = 0; i < n; i++) { const u64 e = h + io + 32 * i; if (strcmp((char *)(h + *(u32 *)(e + 24)), "/usr/lib/dyld")) continue; const u64 m = *(u64 *)e; const u8 *q = (u8 *)m + 32; for (u32 k = 0; k < *(u32 *)(m + 16); k++, q += *(u32 *)(q + 4)) if (*(u32 *)q == 0x19) for (u32 s = 0; s < *(u32 *)(q + 64); s++) if (!strncmp((char *)q + 72 + 80 * s, "__all_image_info", 16)) { z = *(u64 *)(q + 72 + 80 * s + 40); if (size) *size = z; return at = *(u64 *)(q + 72 + 80 * s + 32); } } return 0; }
static std::string json(const std::string &s) { std::string o; for (char c : s) { if (c == '"' || c == '\\') o += '\\'; o += c; } return o; }
static std::string image(u64 m, const std::string &path) {
    const std::string h = mem_read(m, 32); if (h.size() < 32 || *(u32 *)&h[0] != 0xfeedfacf) return ""; const u32 *w = (u32 *)h.data(); const std::string c = mem_read(m + 32, w[5]); if (c.size() < w[5]) return ""; char b[400]; std::string segs, id; u64 text = 0;
    for (u32 k = 0, i = 0; i < w[4] && k + 8 <= c.size(); i++, k += *(u32 *)&c[k + 4]) { const u32 t = *(u32 *)&c[k]; if (t == 0x1b) { const u8 *u = (u8 *)&c[k + 8]; for (int j = 0; j < 16; j++) { snprintf(b, sizeof b, "%02X%s", u[j], j == 3 || j == 5 || j == 7 || j == 9 ? "-" : ""); id += b; } }
        if (t == 0x19) { const u64 *s = (u64 *)&c[k + 24]; char n[17]{}; memcpy(n, &c[k + 8], 16); if (!strcmp(n, "__TEXT")) text = s[0]; snprintf(b, sizeof b, "%s{\"name\":\"%s\",\"vmaddr\":%lu,\"vmsize\":%lu,\"fileoff\":%lu,\"filesize\":%lu,\"maxprot\":%u}", segs.empty() ? "" : ",", n, s[0], s[1], s[2], s[3], *(u32 *)&c[k + 56]); segs += b; } } (void)text;
    snprintf(b, sizeof b, "{\"load_address\":%lu,\"mod_date\":0,\"uuid\":\"%s\",\"min_version_os_name\":\"ios\",\"min_version_os_sdk\":\"%s\",\"mach_header\":{\"magic\":%u,\"cputype\":%u,\"cpusubtype\":%u,\"filetype\":%u,\"flags\":%u},\"segments\":[", m, id.c_str(), ios_version().first.c_str(), w[0], w[1], (w[2] & 0xffffff) == 12 ? 2 : w[2] & 0xffffff, w[3], w[6]); return b + segs + "],\"pathname\":\"" + json(path) + "\"}"; }
// dyld's own list stays empty on iOS 27. The system's libraries lie in the shared cache, always at the same places; the others are files mapped from their start.
static std::vector<std::pair<u64, std::string>> images() {
    std::vector<std::pair<u64, std::string>> o{{g_exe, host_path(g_exepath.c_str())}}; { std::istringstream f(os_maps()); std::string line; u64 lo, hi, off; while (std::getline(f, line)) if (const char *b = line.c_str(), *n = strchr(b, '/'); n && sscanf(b, "%lx-%lx %*s %lx", &lo, &hi, &off) == 3 && !off && lo != g_exe && lo < 0x700000000000 && (hi <= 0x180000000 || (lo >= 0x300000000 && lo < kShared))) { const std::string h = mem_read(lo, 16); if (h.size() == 16 && *(u32 *)&h[0] == 0xfeedfacf && *(u32 *)&h[4] == 0x100000c && (h[12] == 6 || h[12] == 8)) o.push_back({lo, std::string(n, strcspn(n, "\n"))}); } }
    const u64 h = 0x180000000; const u32 io = *(u32 *)(h + 0x1c0), n = *(u32 *)(h + 0x1c4); for (u32 i = 0; i < n; i++) { const u64 e = h + io + 32 * i; o.push_back({*(u64 *)e, (char *)(h + *(u32 *)(e + 24))}); } return o; }
// The libraries that make a debugger's own work possible, and the app's. The other several hundred come only when asked for (IOSRUN_DEBUGALL, or by address).
static bool useful(u64 m, const std::string &p) { if (m < 0x180000000 || m >= 0x300000000 || getenv("IOSRUN_DEBUGALL")) return true; if (p.starts_with("/usr/lib/swift/lib") || p.starts_with("/usr/lib/system/") || p == "/usr/lib/libSystem.B.dylib" || p == "/usr/lib/libc++.1.dylib") return true; for (const char *n : {"/usr/lib/dyld", "/libswiftCore.dylib", "/libswift_Concurrency.dylib", "/libobjc.A.dylib", "/Foundation", "/CoreFoundation", "/libsystem_kernel.dylib", "/libsystem_pthread.dylib", "/libsystem_c.dylib", "/libsystem_malloc.dylib", "/libdispatch.dylib", "/SwiftUI", "/SwiftUICore", "/UIKitCore", "/libdyld.dylib", "/CoreGraphics"}) if (p.ends_with(n)) return !strstr(p.c_str(), ".axbundle/"); return false; }
static std::string libraries(const std::string &q) {
    std::string o; std::vector<u64> want; if (const size_t i = q.find("solib_addresses"); i != q.npos) for (const char *c = q.c_str() + q.find('[', i) + 1; *c && *c != ']';) { char *e; const u64 v = strtoull(c, &e, 10); if (e == c) { c++; continue; } want.push_back(v); c = e; }
    for (auto &[m, p] : images()) { if (want.empty() ? !useful(m, p) : std::find(want.begin(), want.end(), m) == want.end()) continue; const std::string i = image(m, p); if (!i.empty()) o += (o.empty() ? "" : ",") + i; } return "{\"images\":[" + o + "]}"; }

// ---- the conversation --------------------------------------------------------------------------------------------------------------
static std::string hex(const std::string &s) { std::string o; char b[3]; for (u8 c : s) { snprintf(b, 3, "%02x", c); o += b; } return o; }
static std::string unhex(const std::string &s) { std::string o; for (size_t i = 0; i + 1 < s.size(); i += 2) o += (char)strtoul(s.substr(i, 2).c_str(), nullptr, 16); return o; }
static std::string num(u64 v) { char b[20]; snprintf(b, sizeof b, "%lx", v); return b; }
static bool g_ack = true; static std::mutex g_wm;
static void send_packet(const std::string &s) { std::string o = "$"; u8 sum = 0; for (char c : s) if (c == '$' || c == '#' || c == '}' || c == '*') { o += '}'; o += c ^ 0x20; } else o += c; for (size_t i = 1; i < o.size(); i++) sum += o[i]; char b[4]; snprintf(b, 4, "#%02x", sum); o += b; std::lock_guard g(g_wm); for (size_t k = 0; k < o.size();) { const ssize_t n = send(g_sock, &o[k], o.size() - k, MSG_NOSIGNAL); if (n <= 0) return; k += n; } }
static const char *reason(Thread &t) { return t.why == TRAP ? g_breaks.count(t.whyat) ? "breakpoint" : "exception" : t.why == STEP ? "trace" : t.why == FAULT ? "exception" : t.why == STOPPED ? "signal" : ""; }
static int signo(Thread &t) { return t.why == FAULT ? 11 : t.why == STOPPED ? 17 : t.why == NONE ? 0 : 5; }
static std::string about(Thread &t) {                                       // a stop reply
    std::string ids, pcs; for (Thread *q : g_all) { ids += (ids.empty() ? "" : ",") + num(q->tid); pcs += (pcs.empty() ? "" : ",") + num(q->jit->GetPC()); }
    char b[64]; snprintf(b, sizeof b, "T%02xthread:%lx;", signo(t), t.tid); std::string o = std::string(b) + "threads:" + ids + ";thread-pcs:" + pcs + ";"; for (int r : {29, 30, 31, 32}) { snprintf(b, sizeof b, "%02x:", r); o += b + hex(reg_read(t, r)) + ";"; }
    if (*reason(t)) o += std::string("reason:") + reason(t) + ";"; if (!strcmp(reason(t), "exception")) { char d[160]; if (t.why == FAULT) snprintf(d, sizeof d, "bad access to %#lx", t.whyat); else snprintf(d, sizeof d, "the program stopped itself (BRK)"); o += "description:" + hex(d) + ";"; } return o; }
static std::string stop_reply() { std::lock_guard g(g_tm); Thread *b = nullptr; for (Thread *t : g_all) if (t->why && (!b || t->why == FAULT || (t->why == TRAP && b->why != FAULT))) b = t; if (!b && g_all.size()) { b = g_all[0]; b->why = STOPPED; } return b ? about(*b) : "W00"; }
static void hello_stop() { u64 v; (void)!read(g_event, &v, 8); }
void debug_ended(int code, int sig) { if (!g_debugged || g_sock < 0 || !g_going) return; char b[8]; snprintf(b, sizeof b, sig ? "X%02x" : "W%02x", (sig ? sig : code) & 255); send_packet(b); }

static u64 g_thread; static std::map<u64, u64> g_blocks;
static u64 suffix(std::string &p) { const size_t i = p.find(";thread:"); if (i == p.npos) return g_thread; const u64 id = strtoull(p.c_str() + i + 8, nullptr, 16); p.resize(i); return id; }
static std::string answer(std::string p) {
    auto is = [&](const char *s) { return p.starts_with(s); }; char b[600];
    if (is("qSupported")) return "PacketSize=40000;QStartNoAckMode+;QThreadSuffixSupported+;QListThreadsInStopReply+;vContSupported+;qEcho+"; if (is("QThreadSuffixSupported") || is("QListThreadsInStopReply") || is("QEnableErrorStrings")) return "OK"; if (is("qEcho:")) return p;
    if (is("qHostInfo")) return "cputype:16777228;cpusubtype:2;ostype:ios;vendor:apple;os_version:" + ios_version().first + ";endian:little;ptrsize:8;addressing_bits:47;vm-page-size:16384;watchpoint_exceptions_received:before;default_packet_timeout:30;";
    if (is("qProcessInfo")) { snprintf(b, sizeof b, "pid:%x;parent-pid:%x;real-uid:%x;real-gid:%x;effective-uid:%x;effective-gid:%x;cputype:100000c;cpusubtype:2;ptrsize:8;ostype:ios;vendor:apple;endian:little;", g_space->pid, g_space->ppid, g_space->uid, g_space->gid, g_space->uid, g_space->gid); return b; }
    if (is("qRegisterInfo")) return reg_info(strtoul(p.c_str() + 13, nullptr, 16)); if (is("vCont?")) return "vCont;c;C;s;S"; if (p == "?") return stop_reply(); if (is("qShlibInfoAddr")) return num(dyld_infos(nullptr)); if (is("qAttached")) return "1";
    if (p == "jGetLoadedDynamicLibrariesInfos:" || p == "jGetSharedCacheInfo:") return "OK";                                          // "do you know this?"
    if (is("jGetLoadedDynamicLibrariesInfos")) return libraries(p); if (is("jGetSharedCacheInfo")) { const u8 *u = (u8 *)0x180000058; snprintf(b, sizeof b, "{\"shared_cache_uuid\":\"%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X\",\"shared_cache_base_address\":%lu,\"no_shared_cache\":false,\"shared_cache_private_cache\":false}", u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15], 0x180000000ul); return b; }
    if (is("qMemoryRegionInfo:")) { const Region r = region(untag(strtoull(p.c_str() + 18, nullptr, 16))); snprintf(b, sizeof b, "start:%lx;size:%lx;", r.lo, r.hi - r.lo); std::string o = b; if (r.prot) o += std::string("permissions:") + (r.prot & 1 ? "r" : "") + (r.prot & 2 ? "w" : "") + (r.prot & 4 ? "x" : "") + ";"; if (!r.name.empty()) o += "name:" + hex(r.name) + ";"; return o; }
    if (is("_M")) { const u64 n = pgup(strtoull(p.c_str() + 2, nullptr, 16)); void *m = mmap(nullptr, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (m == MAP_FAILED) return "E53"; g_blocks[(u64)m] = n; return num((u64)m); } if (is("_m")) { const u64 a = strtoull(p.c_str() + 2, nullptr, 16); auto i = g_blocks.find(a); if (i == g_blocks.end()) return "E54"; changed(a, i->second); munmap((void *)a, i->second); g_blocks.erase(i); return "OK"; }
    if (p[0] == 'm' || p[0] == 'x') { char *e; const u64 a = strtoull(p.c_str() + 1, &e, 16); const u64 n = *e == ',' ? strtoull(e + 1, nullptr, 16) : 0; if (p[0] == 'x' && !n) return "OK"; std::string d = mem_read(a, std::min<u64>(n, 0x20000)); if (d.empty()) return "E08"; if (d.size() >= 12 && !(a & 4095) && *(u32 *)&d[0] == 0xfeedfacf && (*(u32 *)&d[8] & 0xffffff) == 12) d[8] = 2; /* arm64e_x1 is news to lldb: plain arm64e */ return p[0] == 'x' ? d : hex(d); }
    if (p[0] == 'M' || p[0] == 'X') { char *e; const u64 a = strtoull(p.c_str() + 1, &e, 16); const size_t c = p.find(':'); if (c == p.npos) return "E01"; return mem_write(a, p[0] == 'M' ? unhex(p.substr(c + 1)) : p.substr(c + 1)) ? "OK" : "E09"; }
    if ((p[0] == 'Z' || p[0] == 'z') && p.size() > 3) { if (p[1] > '1') return ""; const u64 a = untag(strtoull(p.c_str() + 3, nullptr, 16)); { std::lock_guard g(g_bm); if (p[0] == 'Z') g_breaks[a]++; else if (auto i = g_breaks.find(a); i != g_breaks.end() && --i->second <= 0) g_breaks.erase(i); } changed(a, 4); return "OK"; }
    std::lock_guard g(g_tm);
    if (is("qC")) return "QC" + num(g_all.empty() ? 0 : g_all[0]->tid); if (is("qfThreadInfo")) { std::string o = "m"; for (Thread *t : g_all) o += (o.size() > 1 ? "," : "") + num(t->tid); return o; } if (is("qsThreadInfo")) return "l"; if (p[0] == 'H') { const i64 v = strtoll(p.c_str() + 2, nullptr, 16); if (v > 0) g_thread = v; else if (g_all.size()) g_thread = g_all[0]->tid; return "OK"; }
    if (p[0] == 'T') return thread_of(strtoull(p.c_str() + 1, nullptr, 16)) ? "OK" : "E16"; if (is("qThreadStopInfo")) { Thread *t = thread_of(strtoull(p.c_str() + 15, nullptr, 16)); return t ? about(*t) : "E16"; }
    if (is("jThreadsInfo")) { std::string o; for (Thread *t : g_all) { snprintf(b, sizeof b, "%s{\"tid\":%lu,\"signal\":%d,\"reason\":\"%s\",\"registers\":{\"29\":\"%s\",\"30\":\"%s\",\"31\":\"%s\",\"32\":\"%s\"}%s}", o.empty() ? "" : ",", t->tid, signo(*t), reason(*t), hex(reg_read(*t, 29)).c_str(), hex(reg_read(*t, 30)).c_str(), hex(reg_read(*t, 31)).c_str(), hex(reg_read(*t, 32)).c_str(), t == g_all[0] ? ",\"name\":\"main\",\"associated_with_dispatch_queue\":true,\"queue\":\"com.apple.main-thread\"" : ""); o += b; } return "[" + o + "]"; }
    if (p[0] == 'p' || p[0] == 'P' || p[0] == 'g' || p[0] == 'G') { const u64 id = suffix(p); Thread *t = thread_of(id); if (!t) return "E16"; if (p[0] == 'p') { const u32 n = strtoul(p.c_str() + 1, nullptr, 16); return n > 67 ? "E45" : hex(reg_read(*t, n)); } if (p[0] == 'g') { std::string o; for (int n = 0; n < 68; n++) o += hex(reg_read(*t, n)); return o; }
        if (p[0] == 'P') { char *e; const u32 n = strtoul(p.c_str() + 1, &e, 16); if (n > 67 || *e != '=') return "E45"; reg_write(*t, n, unhex(e + 1)); return "OK"; } const std::string d = unhex(p.substr(1)); size_t at = 0; for (int n = 0; n < 68 && at + reg_size(n) <= d.size(); at += reg_size(n), n++) reg_write(*t, n, d.substr(at, reg_size(n))); return "OK"; }
    static std::map<u64, std::vector<std::string>> kept; static u64 keep; if (is("QSaveRegisterState")) { const u64 id = suffix(p); if (Thread *t = thread_of(id)) { auto &v = kept[++keep]; for (int n = 0; n < 68; n++) v.push_back(reg_read(*t, n)); return std::to_string(keep); } return "E75"; } if (is("QRestoreRegisterState:")) { const u64 id = suffix(p), k = strtoull(p.c_str() + 22, nullptr, 10); Thread *t = thread_of(id); auto i = kept.find(k); if (!t || i == kept.end()) return "E77"; for (int n = 0; n < 68; n++) reg_write(*t, n, i->second[n]); kept.erase(i); return "OK"; }
    return ""; }
static bool resume(const std::string &p) {                                   // vCont;ACTION[:THREAD];…, c, s: false if it is something else
    std::map<u64, int> how; int rest = 1; if (p.starts_with("vCont;")) { for (size_t i = 6; i < p.size();) { size_t e = p.find(';', i); if (e == p.npos) e = p.size(); const std::string a = p.substr(i, e - i); const int w = a[0] == 's' || a[0] == 'S' ? 2 : 0; const size_t c = a.find(':'); if (c == a.npos) rest = w; else how[strtoull(a.c_str() + c + 1, nullptr, 16)] = w; i = e + 1; } }
    else if (p[0] == 'c' || p[0] == 'C') rest = 0; else if (p[0] == 's' || p[0] == 'S') how[g_thread] = 2; else return false;
    { u64 v; pollfd f{g_event, POLLIN, 0}; if (poll(&f, 1, 0) > 0) (void)!read(g_event, &v, 8); } g_going = true; go(how, rest); return true; }
static void serve(int c) {
    g_sock = c; g_ack = true; g_going = false; std::string in; char b[65536]; bool over = false;
    while (!over) {
        pollfd f[2] = {{c, POLLIN, 0}, {g_event, POLLIN, 0}}; if (poll(f, 2, -1) < 0) continue;
        if (g_going && f[1].revents) { hello_stop(); stop_all(); g_going = false; send_packet(stop_reply()); continue; }
        if (f[1].revents) hello_stop(); if (!f[0].revents) continue; const ssize_t n = recv(c, b, sizeof b, 0); if (n <= 0) break; in.append(b, n);
        while (!in.empty()) {
            if (in[0] == 3) { in.erase(0, 1); if (g_going) { stop_all(); g_going = false; { std::lock_guard g(g_tm); for (Thread *t : g_all) t->why = NONE; if (g_all.size()) g_all[0]->why = STOPPED; } send_packet(stop_reply()); } continue; } if (in[0] != '$') { in.erase(0, 1); continue; }
            const size_t e = in.find('#'); if (e == in.npos || e + 2 >= in.size()) break; std::string p; for (size_t i = 1; i < e; i++) if (in[i] == '}' && i + 1 < e) p += in[++i] ^ 0x20; else p += in[i]; in.erase(0, e + 3); if (g_ack) (void)!send(c, "+", 1, MSG_NOSIGNAL);
            if (static const bool say = getenv("IOSRUN_DEBUGLOG"); say) logf("debugger: %s", p.substr(0, 300).c_str());
            if (p == "QStartNoAckMode") { send_packet("OK"); g_ack = false; continue; } if (p == "k") { send_packet("X09"); _exit(137); } if (p[0] == 'D') { send_packet("OK"); over = true; break; } if (resume(p)) continue; send_packet(answer(p)); }
    }
    g_sock = -1; close(c); std::map<u64, int> were; { std::lock_guard g(g_bm); were.swap(g_breaks); } for (auto &[a, n] : were) changed(a, 4); if (!g_going) go({}, 0);   // the debugger has left: go on without it
}
static int g_listen = -1;
static void server() {
    if (g_event < 0) { g_event = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK); if (const int h = fcntl(g_event, F_DUPFD_CLOEXEC, 5000); h >= 0) { close(g_event); g_event = h; } }
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0); if (const int h = fcntl(s, F_DUPFD_CLOEXEC, 5000); h >= 0) { close(s); s = h; } sockaddr_un a{AF_UNIX, {}}; snprintf(a.sun_path, sizeof a.sun_path, "%s", SH->debugsock); unlink(a.sun_path); if (bind(s, (sockaddr *)&a, sizeof a) || listen(s, 1)) { logf("iosrun: debugger: %s: %m", a.sun_path); close(s); return; } g_listen = s;
    logf("iosrun: %s (%d) waits for a debugger at %s", g_space->name, g_space->pid, a.sun_path);
    std::thread([s] { sigset_t q; sigfillset(&q); pthread_sigmask(SIG_BLOCK, &q, nullptr); for (;;) { int c = accept4(s, nullptr, nullptr, SOCK_CLOEXEC); if (c < 0) { close(s); return; } if (const int h = fcntl(c, F_DUPFD_CLOEXEC, 5000); h >= 0) { close(c); c = h; } bool stands = false; { std::lock_guard g(g_tm); for (Thread *t : g_all) stands |= t->why != NONE; } if (!stands) stop_all(); serve(c); } }).detach();
}
// A program that already runs lets a debugger in: `ios debug --attach` sends this signal until the socket is there. The server is started right here, so only
// where this thread holds nothing: it was waiting in the kernel, or in translated code.
void debug_attach(int, siginfo_t *, void *uc) {
    static std::atomic<bool> busy{false};
#ifdef _WIN32
    (void)uc; if (g_sock >= 0 || !access(SH->debugsock, F_OK) || busy.exchange(true)) return; const int e = errno;               // signals from outside have a thread of their own here, which holds nothing
#else
    if (!t_cur || g_sock >= 0 || !access(SH->debugsock, F_OK)) return; auto &r = ((ucontext_t *)uc)->uc_mcontext.gregs; const u64 pc = r[REG_RIP]; const bool code = pc >= 0x7e0000000000 && pc < 0x7f0000000000;
    if (!code && !(*(u16 *)pc == 0x050f || (*(u16 *)(pc - 2) == 0x050f && r[REG_RAX] == -EINTR))) return; if (busy.exchange(true)) return; const int e = errno;
#endif
    if (g_listen >= 0) shutdown(g_listen, SHUT_RDWR); g_space->debugged = true; g_debugged = true; server(); busy = false; errno = e; }
bool debug_wanted() { static const bool b = g_space && SH->debug[0] && !strcmp(SH->debug, g_space->name); return b; }
void debug_start(u64 exe, u64 entry) { g_exe = exe; g_entry = entry; if (!debug_wanted()) return; SH->debug[0] = 0; g_space->debugged = true; std::lock_guard g(g_bm); g_breaks[entry]++; g_debugged = true; }
