#include <signal.h>
#include <sys/sendfile.h>
#include <linux/fs.h>
#include "ipc.h"
#include <sys/xattr.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/select.h>
#include <atomic>
#include <cerrno>
#include <climits>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <map>
#include <mutex>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/time.h>
#include <sys/eventfd.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
static thread_local u32 t_uid = ~100u, t_gid = ~100u;                                  // the user this thread acts as, if it took one (settid)
extern u64 g_cache_base;

static int derr(int e);
int bsd_error(int e) { return derr(e); }
int host_signal(int mac);
static int derr(int e) {  // Linux errno -> Darwin errno (1..34 are the same but EAGAIN)
    switch (e) {
    case EAGAIN: return 35; case EDEADLK: return 11; case ENAMETOOLONG: return 63; case ELOOP: return 62; case ENOTEMPTY: return 66;
    case ENOSYS: return 78; case EOVERFLOW: return 84; case EILSEQ: return 92; case ENOTSOCK: return 38; case EDESTADDRREQ: return 39;
    case EMSGSIZE: return 40; case EPROTOTYPE: return 41; case ENOPROTOOPT: return 42; case EPROTONOSUPPORT: return 43; case EOPNOTSUPP: return 102;
    case EAFNOSUPPORT: return 47; case EADDRINUSE: return 48; case EADDRNOTAVAIL: return 49; case ENETDOWN: return 50; case ENETUNREACH: return 51;
    case ECONNABORTED: return 53; case ECONNRESET: return 54; case ENOBUFS: return 55; case EISCONN: return 56; case ENOTCONN: return 57;
    case ETIMEDOUT: return 60; case ECONNREFUSED: return 61; case EHOSTUNREACH: return 65; case EALREADY: return 37; case EINPROGRESS: return 36;
    case ENODATA: return 93; case ESTALE: return 70; case EDQUOT: return 69; case ENOLCK: return 77; case ECANCELED: return 89;
    }
    return e <= 34 ? e : 5;
}
// Reading and writing "in the background" (aio_read and the like, xnu's sys/aio.h): done at once, and the result kept until the program asks for it by the address of its request.
static i64 aio(int nr, u64 a0, u64 a1, u64 a2, int &e) {
    struct Request { int fd, pad; i64 at; u64 buf, size; int prio, notify, sig, pad2; u64 value, fn, attr; int op, pad3; }; static_assert(sizeof(Request) == 80); static std::mutex mu; static std::map<u64, std::pair<i64, int>> done;
    auto run = [&](u64 q, int op) { q = untag(q); const Request c = *(Request *)q; if (op == 1 || op == 2) { if (c.at < 0 || (i64)c.size < 0) return 22; } if (c.notify) { static std::atomic<int> told; if (told++ < 4) logf("iosrun: %s: a request in the background wants to be told by way %d, signal %d", g_space->name, c.notify, c.sig); if (c.notify != 1) return 22; }
        const i64 n = op == 1 ? pread(c.fd, (void *)untag(c.buf), c.size, c.at) : op == 2 ? pwrite(c.fd, (void *)untag(c.buf), c.size, c.at) : op == 3 ? fsync(c.fd) : 0; const int bad = n < 0 ? derr(errno) : 0; if (bad == 9) return 9; { std::lock_guard l(mu); done[q] = {n, bad}; } if (c.notify == 1 && c.sig) ::kill(getpid(), host_signal(c.sig)); return 0; };
    switch (nr) {
    case 318: e = run(a0, 1); return 0; case 319: e = run(a0, 2); return 0; case 313: e = run(a1, 3); return 0;
    case 317: { std::lock_guard l(mu); const auto i = done.find(untag(a0)); if (i == done.end()) { e = 22; return 0; } return i->second.second; }
    case 314: { std::lock_guard l(mu); const auto i = done.find(untag(a0)); if (i == done.end()) { e = 22; return 0; } const auto x = i->second; done.erase(i); e = x.second; return x.second ? 0 : x.first; }
    case 315: return 0; case 316: return 1;                                    // suspend: nothing is ever under way; cancel: all are done
    case 320: { const u64 *l = (u64 *)untag(a1); for (int i = 0; i < (int)a2; i++) if (l[i]) if (const int op = ((Request *)untag(l[i]))->op) if (const int x = run(l[i], op)) e = x == 9 ? 5 : x; return 0; }
    } e = 78; return 0; }
struct dstat { i32 dev; u16 mode, nlink; u64 ino; u32 uid, gid; i32 rdev; i32 pad; i64 at[2], mt[2], ct[2], bt[2]; i64 size, blocks; i32 blksize; u32 flags, gen; i32 spare; i64 q[2]; };
static_assert(sizeof(dstat) == 144);
static void to_dstat(const struct stat &s, u64 out, Owner own) {
    dstat d{}; d.dev = volume_of(s.st_dev); d.mode = s.st_mode; d.nlink = s.st_nlink; d.ino = s.st_ino + ino_base(s.st_dev); d.uid = own.uid; d.gid = own.gid; d.flags = own.flags;
    d.rdev = s.st_rdev; d.at[0] = s.st_atim.tv_sec; d.at[1] = s.st_atim.tv_nsec; d.mt[0] = s.st_mtim.tv_sec; d.mt[1] = s.st_mtim.tv_nsec; d.ct[0] = s.st_ctim.tv_sec; d.ct[1] = s.st_ctim.tv_nsec;
    d.bt[0] = d.mt[0]; d.bt[1] = d.mt[1]; d.size = s.st_size; d.blocks = s.st_blocks; d.blksize = s.st_blksize; memcpy((void *)out, &d, sizeof d);
}
struct dstatfs { u32 bsize; i32 iosize; u64 blocks, bfree, bavail, files, ffree; i32 fsid[2]; u32 owner, type, flags, subtype; char fstype[16], on[1024], from[1024]; u32 ext, res[7]; };
static_assert(sizeof(dstatfs) == 2168);
// The hashes of all programs on the system disk (tools/trust.py), 20 bytes each and sorted.
bool in_trust_cache(const u8 *hash, u32 size) {
    static const auto list = [] { std::pair<const u8 *, size_t> r{nullptr, 0}; int f = open((system_dir() + "/trust.bin").c_str(), O_RDONLY | O_CLOEXEC); struct stat s; if (f < 0) { logf("iosrun: no trust.bin: Apple's apps will not open (l.sh makes it)"); return r; }
        if (!fstat(f, &s) && s.st_size) { void *p = mmap(nullptr, s.st_size, PROT_READ, MAP_SHARED, f, 0); if (p != MAP_FAILED) r = {(const u8 *)p, (size_t)s.st_size / 20}; } close(f); return r; }();
    if (size < 20) return false; size_t lo = 0, hi = list.second; while (lo < hi) { const size_t m = (lo + hi) / 2; const int c = memcmp(list.first + 20 * m, hash, 20); if (!c) return true; if (c < 0) lo = m + 1; else hi = m; } return false;
}
static void fill_statfs(dstatfs &d, const char *on, const char *from, const char *host, u32 flags) {
    struct statfs s{}; statfs(host, &s); memset(&d, 0, sizeof d); d.bsize = s.f_bsize ? s.f_bsize : 4096; d.iosize = 1 << 20; d.blocks = s.f_blocks; d.bfree = s.f_bfree; d.bavail = s.f_bavail;
    d.files = s.f_files; d.ffree = s.f_ffree; d.fsid[0] = !strcmp(on, "/") ? kSysVol : !strcmp(on, "/private/var") ? kDataVol : kHomeVol; d.fsid[1] = 0x1a; d.type = 0x1a; d.flags = flags; strcpy(d.fstype, "apfs"); strncpy(d.on, on, 1023); strncpy(d.from, from, 1023);
}
// Which of the phone's volumes a file is on: the system (read-only), its data, or the user's home.
static void statfs_of(dstatfs &d, const std::string &h) {
    static const std::string var = [] { char b[4096]; const std::string v = host_path("/private/var"); return std::string(realpath(v.c_str(), b) ? b : v.c_str()); }(); char b[4096]; const std::string r = realpath(h.c_str(), b) ? b : h;
    if (r.compare(0, var.size(), var)) return fill_statfs(d, "/", "/dev/disk1s1", h.c_str(), 0x4480d009); const bool home = !r.compare(var.size(), 7, "/mobile"); fill_statfs(d, home ? "/private/var/mobile" : "/private/var", home ? "/dev/disk1s7" : "/dev/disk1s2", h.c_str(), 0x14809098);
}
// On a disk that cannot share blocks between files, phones share the files they only read (apps, assets) under several names, see `ios create`. Who writes to one gets a file of its own first.
static void own_file(const std::string &p) {
    if (!one_disk()) return; struct stat s; if (stat(p.c_str(), &s) || s.st_nlink < 2 || !S_ISREG(s.st_mode) || (p.find("/data/var/containers/Bundle/") == p.npos && p.find("/data/var/MobileAsset/") == p.npos)) return;
    const std::string t = p + ".own" + std::to_string(getpid()); const int in = open(p.c_str(), O_RDONLY | O_CLOEXEC), out = open(t.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, s.st_mode & 07777); bool ok = in >= 0 && out >= 0;
    for (off_t at = 0; ok && at < s.st_size;) if (sendfile(out, in, &at, s.st_size - at) <= 0) ok = false;
    char names[4096], v[4096]; const ssize_t n = ok ? flistxattr(in, names, sizeof names) : 0; for (ssize_t i = 0; i < n; i += strlen(names + i) + 1) if (const ssize_t k = fgetxattr(in, names + i, v, sizeof v); k >= 0) fsetxattr(out, names + i, v, k, 0);
    if (ok) { fchmod(out, s.st_mode & 07777); const timespec ts[2] = {s.st_atim, s.st_mtim}; futimens(out, ts); } if (in >= 0) close(in); if (out >= 0) close(out); if (!ok || rename(t.c_str(), p.c_str())) unlink(t.c_str());
}
int open_flags(int f) {
    int r = f & 3; if (f & 4) r |= O_NONBLOCK; if (f & 8) r |= O_APPEND; if (f & 0x100) r |= O_NOFOLLOW; if (f & 0x200) r |= O_CREAT; if (f & 0x400) r |= O_TRUNC; if (f & 0x800) r |= O_EXCL;
    if (f & 0x100000) r |= O_DIRECTORY; if (f & 0x1000000) r |= O_CLOEXEC; if (f & 0x20000) r |= O_NOCTTY; return r;
}
static std::string fdp(int fd) { char b[PATH_MAX], l[64]; snprintf(l, sizeof l, "/proc/self/fd/%d", fd); ssize_t n = readlink(l, b, sizeof b - 1); return n > 0 ? std::string(b, n) : ""; }

static std::string at_path(i32 fd, const char *p, bool last = true) {   // an *at() call's file
    if (p[0] == '/' || fd == -2) return host_path(p, last);
    return host_path((guest_path(fdp(fd)) + "/" + p).c_str(), last);
}

// ---- sysctl ---------------------------------------------------------------------------------------------------------
const std::pair<std::string, std::string> &ios_version() {
    static const std::pair<std::string, std::string> v = [] {   // its version and build, as the system itself has them
        const std::string t = file_text(host_path("/System/Library/CoreServices/SystemVersion.plist")); auto of = [&](const char *k, const char *d) { size_t a = t.find(k); a = a == t.npos ? a : t.find("<string>", a); return a == t.npos ? std::string(d) : t.substr(a + 8, t.find('<', a + 8) - a - 8); };
        return std::pair{of(">ProductVersion<", "27.1"), of(">ProductBuildVersion<", "24A94425")}; }(); return v; }
static bool sysctl_named(const std::string &n, std::string &out) {
    auto i4 = [&](u32 v) { out.assign((char *)&v, 4); return true; }; auto i8v = [&](u64 v) { out.assign((char *)&v, 8); return true; }; auto str = [&](const char *s) { out = std::string(s) + '\0'; return true; };
    const auto &ios = ios_version(); static const std::string darwin = [&] { int a = 0, b = 0; sscanf(ios.first.c_str(), "%d.%d", &a, &b); return std::to_string(a < 27 ? a - 1 : a) + '.' + std::to_string(b) + ".0"; }();   // its number follows iOS since 27
    if (n == "kern.osversion") return str(ios.second.c_str()); if (n == "kern.osrelease") return str(darwin.c_str()); if (n == "kern.ostype") return str("Darwin");
    if (n == "kern.osproductversion") return str(ios.first.c_str()); if (n == "hw.machine" || n == "hw.product") return str(model().machine.c_str()); if (n == "hw.model" || n == "hw.target") return str(model().board.c_str());
    // launchd_cache_loader takes a service list that Apple did not sign (tools/services.py makes ours) only with this boot argument.
    if (n == "kern.bootargs") { static const bool loader = [] { char p[4096]; FILE *f = fopen("/proc/self/cmdline", "r"); const size_t k = f ? fread(p, 1, sizeof p - 1, f) : 0; if (f) fclose(f); return std::string(p, k).find("/launchd_cache_loader") != std::string::npos; }(); return str(loader ? "launchd_unsecure_cache=1" : ""); }
    if (n == "kern.version") return str(("Darwin Kernel Version " + ios.first + ".0: ios-native; RELEASE_ARM64").c_str()); if (n == "kern.hostname") return str("iPhone");
    if (n == "hw.pagesize" || n == "vm.pagesize") return i8v(kPage); if (n == "hw.memsize") return i8v(4ull << 30); if (n == "hw.ncpu" || n == "hw.logicalcpu" || n == "hw.logicalcpu_max" || n == "hw.physicalcpu" || n == "hw.physicalcpu_max" || n == "hw.activecpu") return i4(8);
    if (n == "hw.cputype") return i4(0x100000c); if (n == "hw.cpusubtype") return i4(2); if (n == "hw.cpufamily") return i4(0x07d34b9f); if (n == "hw.cachelinesize") return i8v(64); if (n == "hw.tbfrequency") return i8v(24000000);
    if (n == "kern.osvariant_status") return i8v(0); if (n == "kern.secure_kernel") return i4(1); if (n == "kern.proc_translated") return i4(0); if (n == "security.mac.lockdown_mode_state") return i4(0);
    if (n == "kern.maxfilesperproc") return i4(10240); if (n == "kern.usrstack64") return i8v(0x17f000000); if (n == "kern.boottime") { u64 tv[2] = {*(u64 *)(0xfffffc000 + 0xa0) / 1000000, 0}; out.assign((char *)tv, 16); return true; }
    if (n == "kern.argmax") return i4(1 << 20);
    static const std::map<std::string, u32> kNum = {{"kern.maxproc", 2000}, {"kern.maxprocperuid", 1000}, {"kern.maxfiles", 65536}, {"kern.minimalboot", 0}, {"kern.initproc_spawned", 1}, {"hw.features.allows_security_research", 0}, {"hw.ephemeral_storage", 0},
        {"kern.hv_vmm_present", 1}, {"kern.singleuser", 0}, {"kern.osreleasetype", 0}, {"kern.exclaves_status", 0}, {"kern.exclaves_relaxed_requirements", 0}, {"kern.safeboot", 0}, {"kern.netboot", 0}, {"vm.pressure_level", 0}, {"kern.memorystatus_vm_pressure_level", 1}, {"kern.memorystatus_level", 80}, {"kern.wq_max_threads", 512}, {"kern.wq_max_constrained_threads", 64},
        {"vm.footprint_suspend", 0}, {"kern.development", 0}, {"kern.bootsessionuuid_set", 0}, {"kern.ipc.maxsockbuf", 8388608}, {"kern.ipc.somaxconn", 128}, {"hw.perflevel0.logicalcpu", 6}, {"hw.nperflevels", 1}, {"hw.cputhreadtype", 0}, {"hw.packages", 1}, {"hw.cpu64bit_capable", 1}};
    if (auto i = kNum.find(n); i != kNum.end()) return i4(i->second);
    if (n == "hw.jetsam_properties_product_type" || n == "hw.targettype") return str(model().board.substr(0, model().board.find("AP")).c_str()); if (n == "hw.mempath" || n == "kern.bootobjectspath") return str(""); if (n == "security.mac.amfi.developer_mode_status") return i4(1); if (n == "security.mac.lockdown_mode_state_public") return i4(0); if (n == "kern.osbuildconfig") return str("release"); if (n == "hw.osenvironment") return str(""); if (n == "kern.bootsessionuuid" || n == "kern.bootuuid") return str("105E1F0E-0000-4001-8001-000000000002"); if (n == "kern.osrevision") return i4(199506); if (n == "kern.osproductversioncompat") return str("27.1");
    if (n == "kern.secure_kernel" ) return i4(1); if (n == "kern.waketime" || n == "kern.sleeptime") { u64 tv[2]{}; out.assign((char *)tv, 16); return true; }
    return false;
}
static const std::pair<const char *, std::pair<int, int>> kMib[] = {
    {"kern.ostype", {1, 1}}, {"kern.osrelease", {1, 2}}, {"kern.version", {1, 4}}, {"kern.argmax", {1, 8}}, {"kern.hostname", {1, 10}}, {"kern.boottime", {1, 21}}, {"kern.usrstack64", {1, 59}}, {"kern.osversion", {1, 65}},
    {"hw.machine", {6, 1}}, {"hw.model", {6, 2}}, {"hw.ncpu", {6, 3}}, {"hw.pagesize", {6, 7}}, {"hw.memsize", {6, 24}}, {"hw.activecpu", {6, 25}}, {"hw.product", {6, 27}}, {"hw.cpufamily", {6, 104}},
};
static int do_sysctl(const std::string &name, u64 old, u64 oldlen, u64 set, u64 setlen) {
    if (name == "kern.grade_cputype") {                                         // {processor type, subtype} in, how well this phone runs it out: 0 = not at all, higher is better
        if (!set || setlen < 8 || !old || !oldlen || *(u64 *)untag(oldlen) < 4) return EINVAL;
        const u32 *q = (u32 *)untag(set), sub = q[1] & 0xffffff; *(u32 *)untag(old) = q[0] != 0x100000c ? 0 : sub == 12 ? 13 : sub == 2 ? 12 : sub == 1 ? 11 : sub == 0 ? 10 : 0; *(u64 *)untag(oldlen) = 4; return 0;
    }
    std::string v; if (!sysctl_named(name, v)) { if (g_trace) logf("  sysctl %s: unknown", name.c_str()); return ENOENT; }
    if (set && !old) return 0;
    if (!oldlen) return 0;
    u64 &cap = *(u64 *)oldlen;
    if (old) { if (cap == 4 && v.size() == 8) v.resize(4); else if (cap == 8 && v.size() == 4) v.resize(8, 0); if (cap < v.size()) { memcpy((void *)old, v.data(), cap); return ENOMEM; } memcpy((void *)old, v.data(), v.size()); }
    cap = v.size(); return 0;
}

// ---- BSD ------------------------------------------------------------------------------------------------------------
static const char *gs(u64 a) { return a ? (const char *)untag(a) : ""; }
int kqueue_new(); bool kqueue_close(int fd); void kqueue_forget(int fd); i64 kevent_call(Thread &t, int form, u64 id, u64 chg, int nch, u64 out, int nout, u64 data, u64 availp, u32 flags, const timespec *ts);
extern std::atomic<int> g_handed; void files_tidy(); bool proc_call(Thread &t, int nr, int &e, i64 &r); int proc_table(int *mib, u32 n, u64 out, u64 lenp);
// IOSRUN_SYSLOG=1: what programs write to stderr also goes to our log, their system log messages included (see start in proc.cpp).
// A program whose log is followed (build/view logs) has both its outputs here, line by line: its standard output says it is a terminal (case 54).
bool oslog_app();
static void mirror(int fd, const char *b, size_t n) { static const bool on = getenv("IOSRUN_SYSLOG"); if (fd == 2 ? !on && !oslog_app() : fd != 1 || !oslog_app()) return; while (n && (b[n - 1] == '\n' || !b[n - 1])) n--; logf("{%d %s} %.*s", g_space->pid, g_space->name, (int)std::min<size_t>(n, 900), b); }
void bsd_call(Thread &t, int nr) {
    if (nr == 0) { nr = (int)t.x(0); for (int i = 0; i < 7; i++) t.setx(i, t.x(i + 1)); }
    u64 a0 = t.x(0), a1 = t.x(1), a2 = t.x(2), a3 = t.x(3), a4 = t.x(4), a5 = t.x(5); i64 r = 0; int e = 0; u64 r1 = 0; bool has1 = false;
    auto sys = [&](i64 v) { if (v < 0) e = derr(errno); else r = v; };
    auto dostat = [&](int dir, const char *p, u64 out, int fl) { struct stat s; if (fstatat(dir, p, &s, fl) < 0) e = derr(errno); else place_volume(s, p, dir), to_dstat(s, out, S_ISREG(s.st_mode) || S_ISDIR(s.st_mode) ? *p ? owner_of(p) : owner_of("", dir) : Owner{}); };
    auto make = [&](const std::string &p, bool creat, auto &&open_it, bool write = false) { const bool fresh = creat && access(p.c_str(), F_OK); if (write) own_file(p); i64 q = open_it(); if (fresh && q >= 0) own_new(p); return q; };
    if (proc_call(t, nr, e, r)) { if (nr == 184) return; goto finish; }
    switch (nr) {
    case 362: sys(kqueue_new()); break;
    case 363: case 369: case 374: case 375: {
        i64 q; timespec ts; const timespec *tp = nullptr; auto when = [&](u64 a) { if (a) { ts = {*(i64 *)a, *(i64 *)(a + 8)}; tp = &ts; } };
        if (nr == 363) { when(a5); q = kevent_call(t, 0, (i32)a0, a1, a2, a3, a4, 0, 0, 0, tp); }
        else if (nr == 369) { when(t.x(6)); q = kevent_call(t, 1, (i32)a0, a1, a2, a3, a4, 0, 0, (u32)a5 & 3, tp); }
        else q = kevent_call(t, 2, nr == 375 ? a0 : (u64)(i32)a0, a1, (i32)a2, a3, (i32)a4, a5, t.x(6), (u32)t.x(7) | (nr == 375 ? 0x400 : 0), nullptr);
        if (q < 0) e = -q; else r = q; break; }
    case 306: case 307: { extern u32 rw_wait(u64, u32, u32, bool); r = rw_wait(a0, a1, a3, nr == 307); break; } case 308: { extern u32 rw_drop(u64, u32, u32, u32); r = rw_drop(a0, a1, a2, a3); break; }
    case 303: { extern int cv_signal(u64, u64, u32, u32, bool, u32 &); u32 o = 0; e = cv_signal(a0, a1, a2 >> 32, 0, true, o); r = o; break; } case 304: { extern int cv_signal(u64, u64, u32, u32, bool, u32 &); u32 o = 0; e = cv_signal(a0, a1, a2, a3, false, o); r = o; break; }
    case 305: { extern int cv_wait(u64, u64, u32, u64, u64, u32, i64, u32, u32, u32 &); u32 o = 0; e = cv_wait(a0, a1, a2, a3, a4, a5, t.x(6), t.x(7), t.port, o); r = o; break; } case 312: { extern void cv_clear(u64, u32); cv_clear(a0, a5); r = 0; break; }
    case 301: { extern u32 fair_wait(u64, u32, u32); r = fair_wait(a0, a1, a4); break; } case 302: { extern void fair_drop(u64, u32, u32); fair_drop(a0, a2, a4); break; }
    case 34: { const std::string h = host_path(gs(a0)); if (access(h.c_str(), F_OK)) e = 2; else set_flags(h.c_str(), -1, a1); break; } case 35: if (fcntl(a0, F_GETFD) < 0) e = 9; else set_flags(nullptr, a0, a1); break;   // flags: a data vault is a folder with 0x80
    case 282: case 283: {      // chmod with owner and access list: (file, uid, gid, mode, list); -1 leaves a part alone, lists are not kept
        const std::string p = nr == 282 ? host_path(gs(a0)) : ""; if (nr == 282 ? access(p.c_str(), F_OK) : fcntl(a0, F_GETFD) < 0) { e = nr == 282 ? 2 : 9; break; }
        if ((i32)a3 != -1) sys(nr == 282 ? chmod(p.c_str(), a3 & 07777) : fchmod(a0, a3 & 07777)); if (!e && ((i32)a1 != -1 && (i32)a1 != -101 || (i32)a2 != -1 && (i32)a2 != -101)) set_owner(p.c_str(), nr == 282 ? -1 : (int)a0, (i32)a1 == -101 ? ~0u : a1, (i32)a2 == -101 ? ~0u : a2); break; }
    case 292: { std::string p = host_path(gs(a0)); sys(make(p, true, [&] { return mkdir(p.c_str(), ((i32)a3 == -1 ? 0777 : a3) | 0700); })); break; }
    case 131: sys(flock(a0, (a1 & 1) | (a1 & 2) | (a1 & 4) | (a1 & 8))); break;
    case 466: sys(faccessat(AT_FDCWD, at_path(a0, gs(a1)).c_str(), a2, 0)); break;
    case 93: case 407: { timeval tv, *tp = nullptr; if (a4) { tv = {*(i64 *)a4, *(i32 *)(a4 + 8)}; tp = &tv; } sys(select(a0, (fd_set *)a1, (fd_set *)a2, (fd_set *)a3, tp)); break; }
    case 394: case 395: { timespec *tp = (timespec *)a4; sys(pselect(a0, (fd_set *)a1, (fd_set *)a2, (fd_set *)a3, tp, nullptr)); break; }
    case 26: e = a0 == 31 || a0 == 0 ? 0 : 45; break;   // ptrace: "deny attach" is granted
    case 230: case 417: { for (u32 i = 0; i < a1; i++) { } sys(poll((pollfd *)a0, a1, (i32)a2)); break; }
    case 186: { if (a0 != 1 || a2 < 16) { e = 45; break; } timespec c; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &c); const u64 n = (c.tv_sec * 1000000000ull + c.tv_nsec) * 3; ((u64 *)a1)[0] = n; ((u64 *)a1)[1] = n; break; }   // this thread's instructions and cycles, estimated from its time
    case 499: {                                                  // work intervals tell the phone's scheduler about each frame's deadline; here they only have to exist
        static std::atomic<u64> id{0}; if (a0 == 4) { if (!a2 || a3 != 16) { e = 22; break; } Locked l; Port *p = port_new(K_OTHER); const u32 n = name_make_send(g_space, p); port_unref(p); ((u64 *)a2)[0] = (u64)getpid() << 32 | ++id; ((u32 *)a2)[2] = n; }
        else { static std::atomic<u32> told{0}; if (a0 < 32 && !(told.fetch_or(1u << a0) >> a0 & 1) && g_trace) logf("  work interval operation %lu, %lu bytes", a0, a3); } break; }
    case 501: case 502: { extern bool necp_call(Thread &, int, int &, i64 &); necp_call(t, nr, e, r); break; } case 522: e = 1; break;
    case 268: case 269: case 270: case 271: case 272: case 273: { extern int named_sem(int, u64, u32, u32, i64 *); e = named_sem(nr, a0, a1, a3, &r); break; }
    case 446: case 459: case 556: case 557: case 323: case 65: case 229: case 221: case 524: case 159: case 167: case 526: case 36: case 487: case 122: case 482: break;
    case 458: if (a0 == 1) { static u64 *next = nullptr; Locked l; if (!next) next = &SH->coalition; *(u64 *)a1 = ++*next + 1; } break;   // process groupings: numbers only
    case 242: case 245: if ((u32)a1 == 0xc0084a44) break;                      // "may be thrown away when space runs out": noted by nobody
        if (g_trace) logf("  fsctl %lx: not supported", a1); e = 45; break;
    case 234: case 235: { std::string h = nr == 235 ? fdp(a0) : host_path(gs(a0)); auto n = lgetxattr(h.c_str(), ("user.apple." + std::string(gs(a1))).c_str(), (void *)a2, a3); if (n < 0) e = errno == ERANGE ? 34 : errno == ENOENT ? 2 : 93; else r = n; break; }
    case 236: case 237: { std::string h = nr == 237 ? fdp(a0) : host_path(gs(a0)); sys(lsetxattr(h.c_str(), ("user.apple." + std::string(gs(a1))).c_str(), (void *)a2, a3, 0)); break; }
    case 238: case 239: { std::string h = nr == 239 ? fdp(a0) : host_path(gs(a0)); if (lremovexattr(h.c_str(), ("user.apple." + std::string(gs(a1))).c_str())) e = 93; break; }
    case 240: case 241: { std::string h = nr == 241 ? fdp(a0) : host_path(gs(a0)); char b[4096]; ssize_t n = llistxattr(h.c_str(), b, sizeof b); std::string o; for (ssize_t i = 0; i < n; i += strlen(b + i) + 1) if (!strncmp(b + i, "user.apple.", 11)) o += std::string(b + i + 11) + '\0'; r = o.size(); if (a1) { if (a2 < o.size()) e = 34; else memcpy((void *)a1, o.data(), o.size()); } break; }
    case 488: sys(syscall(SYS_renameat2, AT_FDCWD, at_path(a0, gs(a1), false).c_str(), AT_FDCWD, at_path(a2, gs(a3), false).c_str(), (a4 & 2 ? 2 : 0) | (a4 & 4 ? 1 : 0))); break;
    case 441: case 484: { std::string p = host_path(gs(a0)); sys(make(p, a3 & 0x200, [&] { return open(p.c_str(), open_flags(a3), (nr == 441 ? a4 : t.x(6)) & 07777); }, a3 & 0x403)); if (g_trace) logf("  guarded open %s -> %ld", gs(a0), e ? -(i64)e : r); break; }
    case 442: kqueue_forget(a0); sys(close(a0)); break; case 443: sys(kqueue_new()); break; case 444: break; case 485: sys(write(a0, (void *)a2, a3)); break; case 486: sys(pwrite(a0, (void *)a2, a3, a4)); break;
    case 467: sys(fchmodat(AT_FDCWD, at_path(a0, gs(a1)).c_str(), a2, 0)); break; case 468: set_owner(at_path(a0, gs(a1), false).c_str(), -1, a2, a3); break;
    case 440: { extern void memory_priority(int, u64); if (a0 == 2 && a3 && a4 >= 4) memory_priority(a1, a3); break; }     // memorystatus_control: which programs may end when memory is short
    case 535: case 331: case 552: break;                                                  // objc breakpoints
    case 530: break;                                                            // kqueue_workloop_ctl
    case 38: e = 78; break;                                                     // crossarch_trap
    case 3: case 396: { extern bool bpf_read(int, u64, u64, i64 &); i64 got; if (bpf_read(a0, a1, a2, got)) { sys(got); break; } } sys(read(a0, (void *)untag(a1), a2)); break;
    case 4: case 397: { extern bool bpf_write(int, u64, u64, i64 &); i64 put; if (bpf_write(a0, a1, a2, put)) { sys(put); break; } } if (a0 - 1 < 2) mirror(a0, (char *)untag(a1), a2); sys(write(a0, (void *)untag(a1), a2)); break;
    case 5: case 398: case 216: { if (nr == 216) a2 = a4; if (!strcmp(gs(a0), "/dev/fsevents")) { sys(eventfd(0, 0)); break; }   // the list of file changes: opens and waits, but nothing is ever on it (fseventsd needs it to start)
        if (!strncmp(gs(a0), "/dev/bpf", 8)) { extern int bpf_open(bool); sys(bpf_open(a1 & 4)); break; } std::string p = host_path(gs(a0), !(a1 & 0x200100)); sys(make(p, a1 & 0x200, [&] { return open(p.c_str(), open_flags(a1) | (p.ends_with("/console.log") ? O_APPEND : 0), a2 & 07777); }, a1 & 0x403)); if (nr == 216 && !e && (a1 & 0x200)) { extern void set_class(int, u32); set_class(r, a3); } if (g_trace) logf("  open %s -> %ld (%s)", gs(a0), e ? -(i64)e : r, p.c_str()); break; }
    case 218: { std::string h = at_path(a0, gs(a1), !(a2 & 0x200100)); sys(make(h, a2 & 0x200, [&] { return openat(AT_FDCWD, h.c_str(), open_flags(a2), a5 & 07777); }, a2 & 0x403)); if (!e && (a2 & 0x200)) { extern void set_class(int, u32); set_class(r, a3); } if (g_trace) logf("  openat %d %s, class %ld -> %ld", (i32)a0, gs(a1), a3, e ? -(i64)e : r); break; }
    case 348: case 349: {                                                       // a thread's own current folder; -1: the program's again
        static thread_local int home = -1; if (nr == 349 && (i32)a0 == -1) { if (home < 0) e = 2; else { sys(fchdir(home)); close(home); home = -1; } break; }
        if (home < 0) { const int f = open(".", O_PATH | O_CLOEXEC); home = fcntl(f, F_DUPFD_CLOEXEC, 5000); close(f); unshare(CLONE_FS); } sys(nr == 349 ? fchdir(a0) : chdir(host_path(gs(a0)).c_str())); break; }
    case 191: case 192: switch (a1) { case 1: r = 32767; break; case 4: case 10: r = 255; break; case 5: r = 1024; break; case 6: r = 512; break; case 7: r = 200112; break; case 8: case 11: case 12: r = 1; break; case 18: case 26: r = 64; break; case 27: r = 4096; break; default: e = 22; } break;   // pathconf
    case 463: case 464: { const char *p = gs(a1); std::string h = at_path(a0, p, !(a2 & 0x200100)); sys(make(h, a2 & 0x200, [&] { return openat(AT_FDCWD, h.c_str(), open_flags(a2), a3 & 07777); }, a2 & 0x403)); if (g_trace) logf("  openat %d %s -> %ld", (i32)a0, p, e ? -(i64)e : r); break; }
    case 6: case 399: if ((u32)a0 >= 5000) { e = 9; break; } kqueue_close(a0); kqueue_forget(a0); sys(close(a0)); if (g_handed) files_tidy(); break;
    case 322: {      // file policies, kept as set: scope 0 the process, 1 the thread
        static std::mutex mu; static std::map<std::pair<i32, u64>, i32> g; struct P { i32 scope, type, policy; } *p = (P *)a1; std::lock_guard l(mu); const std::pair<i32, u64> k{p->type, p->scope == 1 ? t.tid : 0}; if (a0 == 2) { g[k] = p->policy; break; } if (a0 != 1) { e = 22; break; } auto i = g.find(k); p->policy = i == g.end() ? 0 : i->second; break; }
    case 78: memset((void *)a2, 1, pgup(a1) / kPage); break;
    case 462: case 517: {   // copies that share their blocks
        const bool byfd = nr == 517; const std::string to = byfd ? at_path(a1, gs(a2)) : at_path(a2, gs(a3)); int in = byfd ? dup(a0) : open(at_path(a0, gs(a1)).c_str(), O_RDONLY | O_CLOEXEC); struct stat st; if (in < 0 || fstat(in, &st)) { e = bsd_error(errno); if (in >= 0) close(in); break; } if (!S_ISREG(st.st_mode)) { close(in); e = 45; break; }
        int out = open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & 07777); if (out < 0) { e = bsd_error(errno); close(in); break; } if (ioctl(out, FICLONE, in)) { off_t at = 0; while (at < st.st_size && sendfile(out, in, &at, st.st_size - at) > 0); if (at < st.st_size) { e = bsd_error(errno); unlink(to.c_str()); } } close(in); close(out); break; }
    case 284: {      // many permission questions at once: entries of name offset (0: the previous name) and mode, then the names
        struct Q { u32 name; i32 mode, pad[2]; } *q = (Q *)a0; if (a1 < sizeof(Q) || !q[0].name) { e = 22; break; } const u32 n = q[0].name / sizeof(Q); u32 name = 0; for (u32 i = 0; i < n; i++) { if (q[i].name) name = q[i].name; if (name >= a1) { e = 22; break; } ((i32 *)a2)[i] = access(host_path(gs(a0 + name)).c_str(), q[i].mode & 7) ? bsd_error(errno) : 0; } r = 0; break; }
    case 33: { sys(access(host_path(gs(a0)).c_str(), a1)); break; }
    case 41: sys(dup(a0)); break; case 90: if (a0 != a1) kqueue_forget(a1); sys(dup2(a0, a1)); break;
    case 42: { int p[2]; sys(pipe(p)); if (!e) { r = p[0]; r1 = p[1]; has1 = true; } break; }
    case 54: { u32 q = a1;
        if (q == 0x8004667e) { int v = *(int *)untag(a2); sys(ioctl(a0, FIONBIO, &v)); break; } if (q == 0x4004667f) { int v = 0; sys(ioctl(a0, FIONREAD, &v)); if (!e) *(int *)untag(a2) = v; break; }
        if (q == 0x20006601 || q == 0x20006602) { sys(fcntl(a0, F_SETFD, q == 0x20006601 ? FD_CLOEXEC : 0)); break; } if (q == 0x80187301) { const int f = eventfd(0, 0); if (f < 0) e = bsd_error(errno); else { *(i32 *)untag(*(u64 *)(untag(a2) + 16)) = f; r = 0; } break; } if (q == 0x40087302) { *(u64 *)untag(a2) = 1; r = 0; break; }   // FSEVENTS_CLONE, FSEVENTS_GET_CURRENT_ID
        { extern int net_ioctl(int, u32, u64), bpf_ioctl(int, u32, u64); int n = bpf_ioctl(a0, q, a2); if (n < 0) n = net_ioctl(a0, q, a2); if (n >= 0) { e = n; break; } } if (q == 0x40087468) { struct winsize w{}; sys(ioctl(a0, TIOCGWINSZ, &w)); if (!e) memcpy((void *)a2, &w, 8); } else if (q == 0x402c7413 || q == 0x40487413) { if (!isatty(a0) && !(a0 == 1 && oslog_app())) e = 25; else memset((void *)a2, 0, (q >> 16) & 0x1fff); } else e = 25; break; }
    case 58: { char b[PATH_MAX]; ssize_t n = readlink(host_path(gs(a0), false).c_str(), b, sizeof b); if (n < 0) e = derr(errno); else { r = std::min<u64>(n, a2); memcpy((void *)a1, b, r); } break; }
    case 73: unmoved(untag(a0), pgup(a1)); sys(os_unmap(untag(a0), pgup(a1)) ? 0 : -1); break;
    case 74: sys(os_protect(untag(a0), pgup(a1), host_prot(a2)) ? 0 : -1); break;
    case 75: if (a2 == 5 || a2 == 7) os_unneeded(untag(a0), a1); else if (a2 == 11) { if (!os_zero(untag(a0), a1)) e = derr(errno); } else if (a2 > 11) e = 22; break;   // 11: zero the pages
    case 89: r = 10240; break;
    case 92: case 406: if ((u32)a0 >= 5000) { e = 9; break; } switch (a1) {
        case 0: sys(fcntl(a0, F_DUPFD, a2)); break; case 67: sys(fcntl(a0, F_DUPFD_CLOEXEC, a2)); break; case 1: sys(fcntl(a0, F_GETFD)); break; case 2: sys(fcntl(a0, F_SETFD, a2)); break;
        case 3: { int f = fcntl(a0, F_GETFL); if (f < 0) { e = derr(errno); break; } r = (f & 3) | (f & O_NONBLOCK ? 4 : 0) | (f & O_APPEND ? 8 : 0); break; } case 4: sys(fcntl(a0, F_SETFL, open_flags(a2) & ~3)); break;
        case 51: sys(fdatasync(a0)); break;                                          // F_FULLFSYNC: safe on the disk, and worth the wait
        case 85: if (fcntl(a0, F_GETFD) < 0) e = 9; else sync_file_range(a0, 0, 0, SYNC_FILE_RANGE_WRITE); break;   // F_BARRIERFSYNC: in order, not yet safe
        case 50: case 102: { std::string p = fdp(a0); if (p.empty()) { e = 9; break; } strcpy((char *)a2, guest_path(p).c_str()); break; }
        case 95: break; case 96: r = 0; break;                                      // a descriptor no other program may get
        case 97: *(u64 *)a2 = 0x7fffffffffffffff; break; case 61: case 59: break;   // code signatures: accepted
        case 7: case 8: case 9: case 10: case 66: case 90: case 91: case 92: case 93: {   // locks. Apple's struct flock: start, length, pid, type (1 read, 2 unlock, 3 write), whence
            struct Fl { i64 start, len; i32 pid; i16 type, whence; } *q = (Fl *)untag(a2); struct flock l{}; l.l_type = q->type == 1 ? F_RDLCK : q->type == 3 ? F_WRLCK : F_UNLCK; l.l_whence = q->whence; l.l_start = q->start; l.l_len = q->len; const bool get = a1 == 7 || a1 == 92 || a1 == 66;
            sys(fcntl(a0, a1 == 7 || a1 == 66 ? F_GETLK : a1 == 8 ? F_SETLK : a1 == 9 || a1 == 10 ? F_SETLKW : a1 == 90 ? F_OFD_SETLK : a1 == 92 ? F_OFD_GETLK : F_OFD_SETLKW, &l)); if (!e && get) { q->type = l.l_type == F_RDLCK ? 1 : l.l_type == F_WRLCK ? 3 : 2; if (q->type != 2) *q = {l.l_start, l.l_len, l.l_pid, q->type, (i16)l.l_whence}; } break; }
        case 63: { extern u32 class_of(const char *, int); r = class_of(nullptr, a0); break; } case 64: { extern void set_class(int, u32); if (a2 > 7) e = 22; else set_class(a0, a2); break; }
        case 98: r = 0; break; case 44: case 45: case 48: case 73: break; default: if (g_trace) logf("  fcntl %ld: not handled", a1); e = 45; } break;
    case 116: { timeval tv; gettimeofday(&tv, nullptr); if (a0) { *(i64 *)a0 = tv.tv_sec; *(i32 *)(a0 + 8) = tv.tv_usec; } if (a2) *(u64 *)a2 = mach_now(); break; }
    case 117: { struct rusage u; getrusage(RUSAGE_SELF, &u); u.ru_maxrss *= 1024; memcpy((void *)a1, &u, 144); break; }
    case 120: case 411: sys(readv(a0, (iovec *)a1, a2)); break; case 121: case 412: if (a0 - 1 < 2) { std::string x; for (u64 i = 0; i < a2; i++) x.append((char *)((iovec *)a1)[i].iov_base, ((iovec *)a1)[i].iov_len); mirror(a0, x.data(), x.size()); } sys(writev(a0, (iovec *)a1, a2)); break;
    case 313: case 314: case 315: case 316: case 317: case 318: case 319: case 320: r = aio(nr, a0, a1, a2, e); break;
    case 153: case 414: sys(pread(a0, (void *)untag(a1), a2, a3)); break; case 154: case 415: sys(pwrite(a0, (void *)untag(a1), a2, a3)); break;
    case 157: case 345: { const std::string h = host_path(gs(a0)); struct stat st; if (stat(h.c_str(), &st)) { e = bsd_error(errno); break; } statfs_of(*(dstatfs *)a1, h); break; }
    case 158: case 346: { char l[4096]; ssize_t n = readlink(("/proc/self/fd/" + std::to_string((i32)a0)).c_str(), l, sizeof l); if (n < 0) { e = 9; break; } statfs_of(*(dstatfs *)a1, std::string(l, n)); break; }
    case 18: case 347: { r = 3; if (a0) { r = std::min<u64>(3, (u32)a1 / sizeof(dstatfs)); if (r > 2) fill_statfs(((dstatfs *)a0)[2], "/private/var/mobile", "/dev/disk1s7", host_path("/var/mobile").c_str(), 0x14809098); if (r > 0) fill_statfs(((dstatfs *)a0)[0], "/", "/dev/disk1s1", host_path("/").c_str(), 0x5001); if (r > 1) fill_statfs(((dstatfs *)a0)[1], "/private/var", "/dev/disk1s2", host_path("/var").c_str(), 0x1000); } break; }
    case 177: case 178: case 179: case 180: break;
    case 194: { struct rlimit l; int w = a0 & 0xfff; static const int m[] = {0, 1, 2, 3, 4, 9, 8, 6, 7}; if (w > 8) { e = 22; break; } getrlimit((__rlimit_resource)m[w], &l); u64 *o = (u64 *)a1; o[0] = std::min<u64>(l.rlim_cur, 0x7fffffffffffffff); o[1] = std::min<u64>(l.rlim_max, 0x7fffffffffffffff); break; }
    case 195: break;
    case 197: {
        const int pr = host_prot(a2), fl = kOver | (a3 & 1 ? kSharedMap : 0); const u64 len = pgup(a1);
        u64 at = untag(a0);
        if (!(a3 & 0x10)) { at = vm_alloc(len, kPage, 0); if (!at) { e = 12; break; } }
        unmoved(at, len); if (!(a3 & 0x1000 ? os_map(at, len, pr, fl) : os_map_file(at, a1, pr, (i32)a4, a5, fl))) e = derr(errno); else r = at; break; }
    case 199: sys(lseek(a0, a1, a2)); break;
    case 202: {
        int *mib = (int *)a0; u32 n = a1; std::string name; if (n >= 6 && mib[0] == 4) { extern int route_sysctl(const int *, u32, u64, u64); const int q = route_sysctl(mib, n, a2, a3); if (q >= 0) { e = q; break; } } if (n >= 3 && mib[0] == 1 && mib[1] == 14) { e = proc_table(mib, n, a2, a3); break; }
        if (n >= 2 && mib[0] == 0 && mib[1] == 3) { name.assign((char *)a4, a5); while (!name.empty() && !name.back()) name.pop_back();   // name -> mib: our own number per name
            int k = -1; for (auto &q : kMib) if (name == q.first) { ((int *)a2)[0] = q.second.first; ((int *)a2)[1] = q.second.second; *(u64 *)a3 = 8; k = 1; }
            if (k < 0) { std::string v; if (name != "kern.grade_cputype" && !sysctl_named(name, v)) { if (g_trace) logf("  sysctl name %s: unknown", name.c_str()); e = 2; break; } static std::mutex mu; std::lock_guard l(mu); extern std::vector<std::string> g_names; g_names.push_back(name); ((int *)a2)[0] = 0x7000; ((int *)a2)[1] = g_names.size() - 1; *(u64 *)a3 = 8; } break; }
        extern std::vector<std::string> g_names;
        if (n == 2 && mib[0] == 0x7000) name = g_names[mib[1]]; else { for (auto &q : kMib) if (n == 2 && mib[0] == q.second.first && mib[1] == q.second.second) name = q.first; if (name.empty()) { if (g_trace) logf("  sysctl %d.%d (%u): unknown", mib[0], n > 1 ? mib[1] : -1, n); e = 2; break; } }
        e = do_sysctl(name, a2, a3, a4, a5); break; }
    case 274: { std::string n((char *)a0, a1); while (!n.empty() && !n.back()) n.pop_back(); e = do_sysctl(n, a2, a3, a4, a5); break; }
    case 294: if (a0 == ~0ull) break;                                           // dyld is done with map_with_linking
        if (g_cache_base) { if (a0) *(u64 *)a0 = g_cache_base; } else e = 22; break;
    case 532: break;                                                            // coalition_ledger_set: no limits here
    case 266: case 267: { std::string n = gs(a0); for (char &c : n) if (c == '/') c = '_'; mkdir(host_path("/private/var/shm").c_str(), 0755); std::string p = host_path("/private/var/shm/") + "/" + n; sys(nr == 266 ? open(p.c_str(), open_flags(a1) | O_CLOEXEC, a2 & 0777) : unlink(p.c_str())); if (g_trace) logf("  shared memory %s: %ld", gs(a0), e ? -(i64)e : r); break; }
    case 461: { extern i64 read_folder_attributes(int, u64, u64, u64, u64); sys(read_folder_attributes(a0, a1, a2, a3, a4)); break; }
    case 478: r = 0; break;                                                     // bsdthread_ctl: QoS
    case 536: e = map_shared_cache(a0, a1, a2, a3); break;
    case 550: e = 1; break;                                                     // map_with_linking_np: dyld then applies the fixups itself
    case 327: r = 0; break;
    case 366: r = thread_register(a0, a1, a2, a3, a4); break;
    case 360: r = thread_create(a0, a1, a2, a3, a4); break;
    case 361: thread_exit(t, a0, a1, a3); return;
    case 367: break;
    case 368: { e = workq_kernreturn(t, a0, a1, a2, a3, r); if (e < 0) { if (g_trace) logf("[%lu] work queue thread goes on", t.tid); return; } break; }
    case 515: case 544: { int left = 0; static const bool stuck = getenv("IOSRUN_STUCK"); if (stuck) { char w[96]; snprintf(w, sizeof w, "waits: op %#lx at %#lx for %#lx", a0, a1, a2); t.dump(w); } e = ulock_wait(a0, a1, a2, nr == 515 ? (u64)(u32)a3 * 1000 : a3, &left); const u32 k = a0 & 0xff; r = k == 3 || k == 4 || k == 6 ? 1 : left; if (e && a0 & 0x1000000) { r = -e; e = 0; } break; }   // 1: "others may wait too"
    case 516: e = ulock_wake(a0, a1); if (e && a0 & 0x1000000) { r = -e; e = 0; } break;
    case 334: case 423: e = semwait_signal(a0, a1, a2, a3, a4, a5); break;
    case 220: case 476: { const char *p = gs(nr == 476 ? a1 : a0); const bool at = nr == 476; std::string h = at ? at_path(a0, p, !(a5 & 1)) : host_path(p, !(a4 & 1));
        e = get_attributes(h, guest_path(h), at ? a2 : a1, at ? a3 : a2, at ? a4 : a3, at ? a5 : a4); if (g_trace) logf("  getattrlist %s -> %d", p, e); if (e) e = derr(e); break; }
    case 228: { std::string h = fdp(a0); if (h.empty()) { e = 9; break; } e = get_attributes(h, guest_path(h), a1, a2, a3, a4); if (e) e = derr(e); break; }
    case 344: sys(read_folder(a0, a1, a2, a3)); break;
    // settid, gettid: a user a single thread acts as. None unless it took one, and then the answer is ESRCH, not root.
    case 285: if ((u32)a0 == ~100u) t_uid = t_gid = ~100u; else { t_uid = a0; t_gid = a1; } break;
    case 286: if (t_uid == ~100u) { e = 3; break; } *(u32 *)a0 = t_uid; *(u32 *)a1 = t_gid; break;
    case 142: { u8 *u = (u8 *)a0; static const u8 id[16] = {0x10, 0x5e, 0x1f, 0x0e, 0, 0, 0x40, 1, 0x80, 1, 0, 0, 0, 0, 0, 1}; memcpy(u, id, 16); break; }   // gethostuuid
    case 494: { extern int persona_call(u32, u64, u64, u64, u64); e = persona_call(a0, a2, a3, a4, a5); break; }
    case 9: sys(link(host_path(gs(a0), false).c_str(), host_path(gs(a1), false).c_str())); break; case 10: sys(unlink(host_path(gs(a0), false).c_str())); break;
    case 472: sys(unlinkat(AT_FDCWD, at_path(a0, gs(a1), false).c_str(), a2 & 0x80 ? AT_REMOVEDIR : 0)); break;
    case 12: sys(chdir(host_path(gs(a0)).c_str())); break; case 13: sys(fchdir(a0)); break;
    case 138: case 139: { timespec ts[2]; if (a1) { const i64 *v = (i64 *)a1; for (int i = 0; i < 2; i++) ts[i] = {v[2 * i], (i64)(i32)v[2 * i + 1] * 1000}; } sys(nr == 138 ? utimensat(AT_FDCWD, host_path(gs(a0)).c_str(), a1 ? ts : nullptr, 0) : futimens(a0, a1 ? ts : nullptr)); break; }   // utimes, futimes
    case 15: sys(chmod(host_path(gs(a0)).c_str(), a1)); break; case 124: sys(fchmod(a0, a1)); break; case 16: case 364: { std::string p = host_path(gs(a0), nr == 16); if (access(p.c_str(), F_OK)) e = 2; else set_owner(p.c_str(), -1, a1, a2); break; } case 123: set_owner("", a0, a1, a2); break;
    case 57: sys(symlink(gs(a0), host_path(gs(a1), false).c_str())); break; case 60: r = umask(a0); break;
    // Apple's fsync hands the data to the drive and does not wait until it is safe there (F_FULLFSYNC does); Linux's waits, and logd calls it
    // while every program that logs waits for logd. So: start the writing. A file that is no plain one gives an error of its own here, and that is no failure.
    case 95: case 408: case 187: if (fcntl(a0, F_GETFD) < 0) e = 9; else { sync_file_range(a0, 0, 0, SYNC_FILE_RANGE_WRITE); r = 0; } break;
    case 128: sys(rename(host_path(gs(a0), false).c_str(), host_path(gs(a1), false).c_str())); break; case 465: sys(rename(at_path(a0, gs(a1), false).c_str(), at_path(a2, gs(a3), false).c_str())); break;
    case 132: { std::string p = host_path(gs(a0)); sys(make(p, true, [&] { return mkfifo(p.c_str(), a1 | 0600); })); break; } case 553: { std::string p = at_path(a0, gs(a1)); sys(make(p, true, [&] { return mkfifo(p.c_str(), a2 | 0600); })); break; }       // pipes with a name: Realm, the database of many apps, needs them
    case 136: { std::string p = host_path(gs(a0)); sys(make(p, true, [&] { return mkdir(p.c_str(), a1 | 0700); })); break; } case 137: sys(rmdir(host_path(gs(a0), false).c_str())); break; case 475: { std::string p = at_path(a0, gs(a1)); sys(make(p, true, [&] { return mkdir(p.c_str(), a2 | 0700); })); break; }
    case 200: own_file(host_path(gs(a0))); sys(truncate(host_path(gs(a0)).c_str(), a1)); break; case 201: sys(ftruncate(a0, a1)); break;
    case 338: case 188: dostat(AT_FDCWD, host_path(gs(a0)).c_str(), a1, 0); if (g_trace) logf("  stat %s -> %d", gs(a0), e); break;
    case 340: case 190: dostat(AT_FDCWD, host_path(gs(a0), false).c_str(), a1, AT_SYMLINK_NOFOLLOW); break;
    case 339: case 189: dostat((i32)a0, "", a1, AT_EMPTY_PATH); break;
    // The same with the file's access list, which no file here has: its size is 0.
    case 279: case 341: dostat(AT_FDCWD, host_path(gs(a0)).c_str(), a1, 0); if (!e && a3) *(u64 *)a3 = 0; break;
    case 280: case 342: dostat(AT_FDCWD, host_path(gs(a0), false).c_str(), a1, AT_SYMLINK_NOFOLLOW); if (!e && a3) *(u64 *)a3 = 0; break;
    case 281: case 343: dostat((i32)a0, "", a1, AT_EMPTY_PATH); if (!e && a3) *(u64 *)a3 = 0; break;
    case 469: case 470: { const char *p = gs(a1); dostat(AT_FDCWD, at_path(a0, p, !(a3 & 0x20)).c_str(), a2, a3 & 0x20 ? AT_SYMLINK_NOFOLLOW : 0); break; }
    case 372: r = t.tid; break;
    case 381: {                                                                 // __mac_syscall(policy, call, arg)
        std::string pol = gs(a0);
        if (pol == "Sandbox" && a1 == 4) {                                      // the data folder of a process: {number, version, buffer, its size, ...}
            u64 *q = (u64 *)untag(a2); extern std::string own_folder(const std::string &); std::string own; if ((i32)q[0] == getpid() && !g_space->container[0] && strstr(g_space->path, ".appex/")) own = own_folder(g_space->path);   // an extension of Apple's
            Locked l; auto i = SH->spaces->find((i32)q[0]); if (!own.empty()) snprintf(g_space->container, sizeof g_space->container, "%s", own.c_str()); if (i == SH->spaces->end()) e = 3; else if (!i->second->container[0]) e = 2; else if (strlen(i->second->container) >= q[3]) e = 34; else strcpy((char *)untag(q[2]), i->second->container); }
        else if (pol == "Sandbox") r = 0;                                       // nothing is sandboxed
        else if (pol == "AMFI" && a1 == 0x5a) { u64 *p = (u64 *)a2; if (p && p[1]) *(u64 *)p[1] = 0x5f; r = 0; }   // dyld policy: everything allowed
        else if (pol == "AMFI" && a1 == 0x66) {                                 // does a program meet a requirement? {audit token, requirement, size, answer {0 yes, 1 no; why}, size}. A service that makes a requirement first asks about itself, to see that it is well formed
            struct Q { u32 token[8]; u64 req; u32 size, p; u64 out; u32 room; } *q = (Q *)untag(a2); extern bool requirement_met(int, const u8 *, u64, std::string &); std::string why; const bool ok = requirement_met(q->token[5], (const u8 *)untag(q->req), q->size, why);
            if (u32 *o = (u32 *)untag(q->out); o && q->room > 4) { *o = !ok; snprintf((char *)(o + 1), q->room - 4, "%s", ok ? "" : why.c_str()); } r = 0;
            if (!ok && q->token[5] != (u32)getpid()) { Locked l; auto i = SH->spaces->find(q->token[5]); logf("iosrun: %s refuses %s: %s", g_space->name, i == SH->spaces->end() ? "?" : i->second->name, why.c_str()); } }
        else if (pol == "AMFI" && a1 == 0x60) { *(u64 *)untag(a2) = 4; r = 0; }  // the signing mode: signatures are not enforced here, which is what lets lsd take its extension list
        else if (pol == "AMFI" && a1 == 0x5f) {                                 // is this signature hash one of the system's own? {hash, its size, 0, answer: launch category}
            if (atoi(ios_version().first.c_str()) < 27) { struct Q { u8 hash[20]; u32 pad; u64 category; } *q = (Q *)untag(a2); if (!in_trust_cache(q->hash, 20)) e = 2; else q->category = 0; break; }     // iOS 26 sends the hash itself
            struct Q { u64 hash; u32 size, zero; u64 category; } *q = (Q *)untag(a2); if (!in_trust_cache((const u8 *)untag(q->hash), q->size)) e = 2; else q->category = 0; }
        else { if (g_trace) logf("  mac policy %s call %ld", pol.c_str(), a1); e = 78; } break; }
    case 454: break;                                                            // system_override: launchd's hint to hurry while services restart; without an answer it stops the phone
    case 427: {      // fsgetpath(buffer, size, volume, file number)
        const std::string at = folder_by_number(a2 ? *(u32 *)untag(a2) : 0, a3);
        if (at.empty()) { e = 2; if (g_trace) logf("  file number %lu: not known", a3); } else if (a1 < at.size() + 1) e = 28; else { strcpy((char *)untag(a0), at.c_str()); r = at.size() + 1; } break; }
    case 483: e = 1; break;
    case 203: case 204: case 324: case 325: r = 0; break;                       // mlock, munlock, all of it: a sound buffer should not leave the memory. Only speed depends on it
    case 548: r = 0; break;                                                     // a filter for a thread's system calls: not kept
    case 496: case 497: case 498: { extern u64 link_call(int, u64, u64, u64, u64, u64); r = link_call(nr, a0, a1, a2, a3, a4); break; }
    case 500: sys(getrandom((void *)a0, a1, 0)); r = 0; break;
    case 520: {                                                                 // terminate_with_payload: end another program, or itself
        const char *who = "?"; { Locked l; auto i = SH->spaces->find((i32)a0); if (i != SH->spaces->end()) who = i->second->name; } logf("iosrun: %s ends %s (%d), reason %u/%lu: %s", g_space->name, who, (i32)a0, (u32)a1, a2, a5 ? gs(a5) : "");
        if ((i32)a0 <= 0) { e = 22; break; } if (::kill((i32)a0, 9)) e = bsd_error(errno); break; }
    case 9001: { extern u64 sound_call(u64, u64, u64); if (a0 != 2 && a0 != 1 && !os_reachable(untag(a1), a0 == 3 ? a2 * 8 : a2)) { e = 14; break; } e = sound_call(a0, untag(a1), a2); break; }      // the phone's sound driver, firmware/sound
    case 521: { logf("iosrun: the program gave up: %s", a4 ? gs(a4) : "(no reason)"); t.dump("abort_with_payload"); _exit(134); }
    default: { static std::atomic<u32> told[600]; const bool again = nr >= 0 && nr < 600 && told[nr] >= 8; if (!again && nr >= 0 && nr < 600) told[nr]++;      // some programs try without end
        if (g_trace || (nr != 0 && !again)) logf("iosrun: system call %d not handled (%lx %lx %lx %lx) lr %#lx", nr, a0, a1, a2, a3, t.x(30)); e = 78; }
    }
finish:
    if (g_trace) logf("[%lu] bsd %d(%lx, %lx, %lx, %lx, %lx, %lx) = %s%lx", t.tid, nr, a0, a1, a2, a3, a4, a5, e ? "error " : "", e ? (u64)e : (u64)r);
    u32 ps = t.jit->GetPstate();
    if (e) { t.setx(0, e); t.jit->SetPstate(ps | 1u << 29); } else { t.setx(0, r); t.setx(1, has1 ? r1 : 0); t.jit->SetPstate(ps & ~(1u << 29)); }
}
std::vector<std::string> g_names;

void oslog(const u64 *x); bool oslog_wants(u64 dso), oslog_ask(u64 caller);
extern std::atomic<bool> g_debugged;
void Thread::CallSVC(u32 swi) {
    struct In { Thread &t; In(Thread &t) : t(t) { t.state.store(1, std::memory_order_relaxed); } ~In() { t.state = 0; if (t.held || (g_debugged && t.want == 1)) t.jit->HaltExecution(); } } in(*this);     // src/debug.cpp
    if (swi == 0x7a12) { if (oslog_ask(x(30))) { setx(0, 1); jump = x(30); jump_sp = jit->GetSP(); jit->HaltExecution(); } return; }
    if (swi == 0x7a11) { if (!oslog_wants(jit->GetRegister(0))) return; u64 x[6]; for (int i = 0; i < 6; i++) x[i] = jit->GetRegister(i); const int e = errno; oslog(x); errno = e; return; }   // src/oslog.cpp
    if (swi != 0x80) { logf("svc #%#x at %#lx", swi, jit->GetPC()); dump("unexpected svc"); _exit(73); }
    const i64 nr = (i64)(i32)x(16);
    if ((u32)nr == 0x80000000u) {   // machine-dependent calls
        if (x(3) == 2) { tls = x(0); setx(0, 0); } else if (x(3) == 3) setx(0, tls); else if (x(3) == 0) { if (x(1)) jit->InvalidateCacheRange(untag(x(0)), x(1)); } else if (x(3) > 3) logf("machdep call %ld", x(3));
        return;
    }
    if (nr < 0) { u64 a[6] = {x(0), x(1), x(2), x(3), x(4), x(5)}; i64 r = mach_trap(*this, -nr); if (g_trace) logf("[%lu] mach %ld(%lx, %lx, %lx, %lx, %lx, %lx) = %lx", tid, -nr, a[0], a[1], a[2], a[3], a[4], a[5], r); setx(0, r); return; }
    bsd_call(*this, nr);
}
