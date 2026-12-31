// What programs say to Apple's system log goes to ours, for those that are listed in the shared region: "NAME" gives what the program itself says, at every
// level, "NAME+" also what Apple's libraries say in it. `build/view logs NAME,NAME+` changes the list while they run; IOSRUN_OSLOG=NAME,NAME (or all) starts
// a boot with these, libraries included. The translator puts a call of ours in place of the
// first instruction of libsystem_trace's common log function (it signs the return address, which does nothing here).
// The addresses differ in every iOS (kAt); IOSRUN_OSLOG_AT=ADDR for another system.
#include "guest.h"
#include "ipc.h"
#include <string.h>
#include <string>
#include <sys/uio.h>
#include <unistd.h>
#include <atomic>
static bool peek(u64 a, void *to, size_t n) { a &= 0xffffffffffff; if (a < 0x10000) return false; iovec l{to, n}, r{(void *)a, n}; return process_vm_readv(getpid(), &l, 1, &r, 1, 0) == (ssize_t)n; }
static u64 word(u64 a) { u64 v = 0; peek(a, &v, 8); return v; }
static std::string text(u64 a, size_t cap) { std::string s; char c; while (s.size() < cap && peek(a + s.size(), &c, 1) && c) s += c; return s; }
static bool clean(const std::string &s) { for (u8 c : s) if (c < 32 && c != '\n' && c != '\t') return false; return !s.empty(); }
static std::string object(u64 o) {                                           // a string's text, else the class and the address
    if (!o) return "(nil)"; char b[64]; snprintf(b, sizeof b, "%#lx", o); if (o >> 63) return b;
    const u64 cls = word(o) & 0x7ffffffffff8, rw = word(cls + 32) & 0x7ffffffffff8, e = word(rw + 8), ro = e & 1 ? word((e & ~1ull) & 0x7fffffffffff) : e; std::string n = text(word((ro & 0x7fffffffffff) + 24), 100); if (!clean(n)) n = "?";
    if (n.find("String") != n.npos) {   // CFString: 0x60 elsewhere or behind the header, 4 a length byte before the text, 0x10 two bytes for each character
        const u32 f = word(o + 8); const bool far = f & 0x60, lb = f & 4, wide = f & 0x10; u64 at = far ? word(o + 16) : o + 16, len = 0; if (lb) { len = word(at) & 0xff; at++; } else if (far) len = word(o + 24); else { len = word(at); at += 8; }
        len = std::min<u64>(len, 600); std::string s; if (wide) for (u64 i = 0; i < len; i++) { u16 c = 0; peek(at + 2 * i, &c, 2); if (c < 0x80) s += (char)c; else s += '?'; } else { s.resize(len); if (len && !peek(at, s.data(), len)) s.clear(); } if (clean(s)) return s; }
    return "<" + n + " " + b + ">";
}
void oslog(const u64 *x) {                                                    // dso, log, type, format, buffer, its size
    const std::string f = text(x[3], 1500); u8 b[2048]; const u32 n = std::min<u32>(x[5], sizeof b); if (!peek(x[4], b, n) || n < 2) return; std::string o; u32 at = 2;
    auto next = [&](u32 want) -> std::string { while (at + 2 <= n) { const u8 ty = b[at] >> 4, z = b[at + 1]; const u8 *d = b + at + 2; at += 2 + z; if (at > n) break; if (ty == 1 && want != 1) continue; u64 v = 0; memcpy(&v, d, std::min<u32>(z, 8)); if (ty == 2) return v ? text(v, 600) : "(null)"; if (ty == 4) return object(v); if (ty == 3) return "<data>"; if (ty == 6) return "errno";
            char c[64]; const char k = want; if (strchr("fFgGeEaA", k)) { double q; memcpy(&q, &v, 8); snprintf(c, sizeof c, "%g", q); } else if (strchr("di", k)) snprintf(c, sizeof c, "%ld", z == 4 ? (i64)(i32)v : (i64)v); else if (k == 'u') snprintf(c, sizeof c, "%lu", v); else snprintf(c, sizeof c, "%#lx", v); return c; } return "?"; };
    for (size_t i = 0; i < f.size(); i++) { if (f[i] != '%') { o += f[i]; continue; } if (f[i + 1] == '%') { o += '%'; i++; continue; } size_t j = i + 1; if (f[j] == '{') { j = f.find('}', j); if (j == f.npos) break; j++; } while (j < f.size() && !strchr("diuxXopsScCfFgGeEaA@mPD", f[j])) j++; if (j >= f.size()) break; if (f[j] == 'm') o += "errno"; else o += next(f[j]); i = j; }
    logf("{%d %s} [%lu] %s", g_space->pid, g_space->name, x[2] & 0xff, o.substr(0, 1200).c_str());
}
// 0 not listed, 1 the program's own messages, 2 all
static int listed() {
    if (!g_space) return 0; static std::atomic<u32> seen{~0u}; static std::atomic<int> is{0}; const u32 v = __atomic_load_n(&SH->logsv, __ATOMIC_ACQUIRE); if (seen.load(std::memory_order_relaxed) == v) return is.load(std::memory_order_relaxed);
    char l[sizeof SH->logs]; memcpy(l, SH->logs, sizeof l); l[sizeof l - 1] = 0; const std::string s = "," + std::string(l) + ",", n = "," + std::string(g_space->name); const int r = s.find(n + "+,") != s.npos || s == ",all," ? 2 : s.find(n + ",") != s.npos; is = r; seen = v; return r;
}
static bool apple(u64 a) { a &= 0x7fffffffffff; return a >= 0x180000000 && a < 0x300000000; }
bool oslog_app() { return listed(); }
// os_log_type_enabled was asked: say yes, whatever the level? (otherwise its own code goes on)
bool oslog_ask(u64 caller) { const int l = listed(); if (!l) return false; static const char *dbg = getenv("IOSRUN_OSDEBUG"); return !apple(caller) || (l == 2 && dbg && !strcmp(dbg, g_space->name)); }
bool oslog_wants(u64 dso) { const int l = listed(); return l == 2 || (l && !apple(dso)); }
static const struct At { const char *build; u64 log, ask; } kAt[] = {{"24A94425", 0x18e638600, 0x18e639264}, {"23G90", 0x1a953680c, 0x1a9533420}};    // what __os_log_impl calls, and os_log_type_enabled
u32 oslog_code(u64 a, u32 is) {                                               // only in place of an instruction that signs the return address
    static const At at = [] { At r{}; for (const At &x : kAt) if (ios_version().second == x.build) r = x; if (const char *p = getenv("IOSRUN_OSLOG_AT")) r.log = strtoull(p, nullptr, 0); return r; }();
    return is != 0xd503237f && is != 0xd503201f ? is : a == at.log ? 0xd4000001 | 0x7a11 << 5 : a == at.ask ? 0xd4000001 | 0x7a12 << 5 : is; }
