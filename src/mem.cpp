#include "guest.h"
#include "os.h"
#include <unordered_map>
#include <atomic>
#include <climits>
#include <fcntl.h>
#include <mutex>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// Windows has no HOME: only a terminal like Git Bash sets it.
static std::string env_or(const char *n, const char *d) { const char *v = getenv(n); const char *h = getenv("HOME"); return v ? v : std::string(h ? h : "") + d; }
// One iOS version's own folder: sys (the system disk as a phone sees it), dsc (the library cache), launchd.plist, trust.bin, devices.txt (firmware/system.py makes it).
std::string file_text(const std::string &path) { std::string o; char b[65536]; const int f = open(path.c_str(), O_RDONLY | O_CLOEXEC); if (f < 0) return o; for (ssize_t n; (n = read(f, b, sizeof b)) > 0;) o.append(b, n); close(f); return o; }
const std::string &system_dir() { static std::string r = env_or("IOSRUN_SYSTEM", "/ios-native/root"); return r; }
static const std::string &root() { static const std::string r = [] { std::string d = getenv("IOSRUN_ROOT") ? getenv("IOSRUN_ROOT") : system_dir() + "/sys"; os_still(d.c_str()); return d; }(); return r; }
static const std::string &dsc_dir() { static std::string r = getenv("IOSRUN_DSC") ? getenv("IOSRUN_DSC") : system_dir() + "/dsc"; return r; }
// One phone's own folder: data (its disk), run.log, vsock.N, debug.sock, boot (the running boot's shared region), device.json. The `ios` command names it.
const std::string &device_dir() { static std::string r = env_or("IOSRUN_DEVICE", "/ios-native/devices/duo"); return r; }
static const std::string &data_dir() { static std::string r = getenv("IOSRUN_DATA") ? getenv("IOSRUN_DATA") : device_dir() + "/data"; return r; }
// To the phone its system, its data and the user's home are three volumes. On btrfs they are for Linux too (subvolumes). Elsewhere two or all of them lie on one disk, and a file's
// path tells: place_volume puts one of the numbers kPlace + 1..3 in the place of the disk's. A file's number says which file it is, over all volumes: each has a range of its own.
static constexpr u64 kPlace = 1ull << 62; struct Disks { u64 sys, data, home; bool shared; };
static const Disks &disks() { static const Disks d = [] { auto of = [](const std::string &p) { struct stat s{}; return stat(p.c_str(), &s) ? 0 : (u64)s.st_dev; }; Disks d{of(root()), of(data_dir() + "/var"), of(data_dir() + "/var/mobile"), false}; if (!d.home) d.home = d.data; d.shared = d.sys == d.data || d.data == d.home || d.sys == d.home; return d; }(); return d; }
static bool within(const std::string &p, const std::string &d) { return !p.compare(0, d.size(), d) && (p.size() == d.size() || p[d.size()] == '/'); }
bool one_disk() { return disks().shared; }
void place_volume(struct stat &s, const char *path, int fd) {                               // path "" or null: what fd is
    const Disks &d = disks(); if (!d.shared || (s.st_dev != d.sys && s.st_dev != d.data && s.st_dev != d.home)) return;
    std::string p = path && *path ? path : ""; if (p.empty() || p[0] != '/') { char b[PATH_MAX], l[64]; snprintf(l, sizeof l, "/proc/self/fd/%d", fd); const ssize_t n = p.empty() ? readlink(l, b, sizeof b) : -1; if (n <= 0) return; p.assign(b, n); }
    static const std::string home = data_dir() + "/var/mobile"; s.st_dev = kPlace + (within(p, home) ? 3 : within(p, data_dir()) ? 2 : within(p, system_dir()) || within(p, root()) ? 1 : 2);
}
u32 volume_of(u64 dev) { const Disks &d = disks(); if (dev > kPlace) return dev == kPlace + 1 ? kSysVol : dev == kPlace + 3 ? kHomeVol : kDataVol; return dev == d.sys ? kSysVol : dev == d.home && d.home != d.data ? kHomeVol : kDataVol; }
u64 ino_base(u64 dev) { const u32 v = volume_of(dev); return v == kSysVol ? 1ull << 61 : v == kHomeVol ? 1ull << 60 : 0; }
// The registry of the phone's model: its own (firmware/model.py), or that of the iOS version, which is an iPhone Duo's.
std::string g_devices = getenv("IOSRUN_DEVICES") ? getenv("IOSRUN_DEVICES") : !access((device_dir() + "/devices.txt").c_str(), R_OK) ? device_dir() + "/devices.txt" : system_dir() + "/devices.txt";
static bool starts(const std::string &s, const char *p) { return s.compare(0, strlen(p), p) == 0; }

// Where one iPhone path without links in it lives on Linux.
static std::string place(const std::string &q) {
    std::string p = starts(q, "/private/") ? q.substr(8) : q;
    if (p == "/dev/console") return data_dir() + "/console.log";
    if (p == "/dev" || starts(p, "/dev/")) return p;
    if (p == "/var" || starts(p, "/var/") || p == "/tmp" || starts(p, "/tmp/")) return data_dir() + p;
    for (u8 c : p) if (c >= 0x80 || c < 0x20) return "/nonexistent";          // the disk reader crashes on such names
    if (p == "/System/Library/xpc/launchd.plist") { static const std::string own = [] { std::string f = system_dir() + "/launchd.plist"; return access(f.c_str(), R_OK) ? std::string() : f; }(); if (!own.empty()) return own; }   // tools/services.py
    return root() + p;
}
// Follows the links of the iPhone's own tree (an absolute one starts at its root, not at Linux's). last: also the last part's.
std::string host_path(const char *g, bool last) {
    std::string rest = g; if (rest.empty()) return rest;
    if (starts(rest, "/.nofollow/")) rest = rest.substr(10);                                                       // the same path, for callers that refuse links in it
    else if (starts(rest, "/.resolve/")) { const size_t q = rest.find('/', 10); rest = q == std::string::npos ? "/" : rest.substr(q); }
    if (rest[0] != '/') { char w[PATH_MAX]; if (!getcwd(w, sizeof w)) return rest; std::string q = guest_path(w); if (q == w) return rest; rest = q + "/" + rest; }   // relative
    if (starts(rest, data_dir().c_str()) || starts(rest, root().c_str())) return rest;
    static std::mutex mu; static std::unordered_map<std::string, std::string> links;                              // of the system disk, which does not change
    std::string out; int hops = 0;
    if ((starts(rest, "/private/var/") || !(starts(rest, "/private") || starts(rest, "/dev"))) && rest.find("/..") == std::string::npos && rest.find("com.apple.dyld") == std::string::npos) {      // one question for the whole path, where that is enough
        std::string q; for (size_t b = 0; (b = rest.find_first_not_of('/', b)) != std::string::npos;) { const size_t e = std::min(rest.find('/', b), rest.size()); if (rest.compare(b, e - b, ".")) q += "/" + rest.substr(b, e - b); b = e; }
        const std::string h = place(q); if (os_no_links(h.c_str(), last)) return h;
    }
    while (!rest.empty()) {
        size_t b = rest.find_first_not_of('/'); if (b == std::string::npos) break; size_t e = rest.find('/', b); std::string c = rest.substr(b, e == std::string::npos ? e : e - b); rest = e == std::string::npos ? "" : rest.substr(e);
        if (c == ".") continue; if (c == "..") { size_t s = out.rfind('/'); out = s == std::string::npos ? "" : out.substr(0, s); continue; }
        const std::string at = out + "/" + c; const bool end = rest.find_first_not_of('/') == std::string::npos;
        if ((end && !last) || at == "/var" || at == "/tmp" || at == "/private" || at == "/private/var" || at == "/private/tmp") { out = at; continue; }
        if (c == "com.apple.dyld" && at.find("Library/Caches") != std::string::npos) return dsc_dir() + rest;
        std::string h = place(at), l; const bool sys = starts(h, root().c_str()); bool known = false;
        if (sys) { std::lock_guard k(mu); auto i = links.find(h); if (i != links.end()) { l = i->second; known = true; } }
        if (!known) { char t[PATH_MAX]; ssize_t n = readlink(h.c_str(), t, sizeof t); if (n > 0) l.assign(t, n); if (sys) { std::lock_guard k(mu); links[h] = l; } }
        if (l.empty() || ++hops > 32) { out = at; continue; }
        rest = l + rest; if (l[0] == '/') out.clear();
    }
    if (out.empty()) out = "/"; return place(out);
}
std::string guest_path(const std::string &h) {
    if (starts(h, root().c_str())) { auto r = h.substr(root().size()); return r.empty() ? "/" : r; }
    if (starts(h, dsc_dir().c_str())) return "/System/Cryptexes/OS/System/Library/Caches/com.apple.dyld" + h.substr(dsc_dir().size());
    if (starts(h, data_dir().c_str())) return "/private" + h.substr(data_dir().size());
    return h;
}

u64 vm_alloc(u64 size, u64 align, int prot) {
    static std::atomic<u64> next{0x300000000};
    size = pgup(size); if (!size) return 0; if (align < kPage) align = kPage;
    for (int i = 0; i < 64; i++) {
        u64 a = next.load(), at; do at = (a + align - 1) & ~(align - 1); while (!next.compare_exchange_weak(a, at + size));
        if (at + size > 0xf00000000) { // the low window is used up: let the system choose
            return os_map_any(size, align, host_prot(prot));
        }
        if (os_map(at, size, host_prot(prot))) return at;
    }
    return 0;
}

void commpage_init() {
    const u64 cp = 0xfffffc000, ro = 0xfffff4000;
    for (u64 a : {cp, ro}) if (!os_map(a, kPage, 3)) die("cannot map the commpage: %m");
    int n = std::min(8l, sysconf(_SC_NPROCESSORS_ONLN)); auto *c = (u8 *)cp;
    const u64 caps = 0x8 | 0x20 | 0x80 | 0x100 | 0x200 | 0x400 | 0x1000 | 0x2000 | 0x01000000 | 0x02000000 | 0x04000000 | (u64)n << 16
        | 0x20000000000ull * 0 | 0x10000000000ull | 0x40000000000ull | 0x80000000000ull | 0x1000000000000ull | 0x4000000000000ull | 0x8000000000000ull;
    strcpy((char *)c, "commpage 64-bit"); *(u64 *)(c + 0x10) = caps; *(u16 *)(c + 0x1e) = 3; *(u32 *)(c + 0x20) = (u32)caps;
    c[0x22] = n; c[0x24] = c[0x25] = 14; *(u16 *)(c + 0x26) = 64; c[0x2f] = 1; c[0x34] = c[0x35] = c[0x36] = n; c[0x37] = 14;
    *(u64 *)(c + 0x38) = 4ull << 30; *(u32 *)(c + 0x80) = 0x07d34b9f; c[0x90] = 1; c[0x91] = 1;
    timespec rt; clock_gettime(CLOCK_REALTIME, &rt); *(u64 *)(c + 0xa0) = rt.tv_sec * 1000000ull + rt.tv_nsec / 1000 - mach_now() / 24;
    auto *r = (u8 *)ro; r[0x24] = r[0x25] = 14; r[0x37] = 14;
    os_protect(cp, kPage, 1); os_protect(ro, kPage, 1);
}

// ---- the shared cache ----------------------------------------------------------------------------------------------
// The kernel maps the cache and rebases its data pages as they fault in. Here the rebased pages are written once to a
// file next to the cache and mapped from there: every process shares them, and a start costs a few mmap calls.
struct FileNp { i32 fd; u32 nmaps, slide; };
struct MapNp { u64 addr, size, off, slide_size, slide_start; u32 max_prot, init_prot; };
u64 g_cache_base;

static std::string fd_path(int fd) { char b[PATH_MAX], l[64]; snprintf(l, sizeof l, "/proc/self/fd/%d", fd); ssize_t n = readlink(l, b, sizeof b - 1); return n > 0 ? std::string(b, n) : ""; }
static int rebased_file(int fd, const MapNp &m) {
    char tail[64]; snprintf(tail, sizeof tail, ".rebased-%lx", m.off);
    std::string path = fd_path(fd) + tail; struct stat st;
    int out = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (out >= 0 && fstat(out, &st) == 0 && (u64)st.st_size == m.size) return out;
    if (out >= 0) close(out);
    std::vector<u8> d(m.size); for (u64 o = 0; o < m.size;) { ssize_t n = pread(fd, d.data() + o, m.size - o, m.off + o); if (n <= 0) { logf("shared cache: read %s at %#lx: %m", path.c_str(), m.off + o); return -1; } o += n; }
    const u8 *si = (const u8 *)m.slide_start; u32 ver, psz, cnt; u64 add; memcpy(&ver, si, 4); memcpy(&psz, si + 4, 4); memcpy(&cnt, si + 8, 4); memcpy(&add, si + 16, 8);
    if (ver != 5) die("shared cache slide info v%u is not supported", ver);
    const u16 *ps = (const u16 *)(si + 24);
    for (u32 p = 0; p < cnt; p++) {
        if (ps[p] == 0xffff) continue;
        u64 at = (u64)p * psz + ps[p];
        for (;;) {
            u64 v; memcpy(&v, &d[at], 8); const u64 next = (v >> 52) & 0x7ff, off = v & 0x3ffffffff;
            u64 nv = add + off; if (!(v >> 63)) nv |= (v >> 34 & 0xff) << 56;
            memcpy(&d[at], &nv, 8); if (!next) break; at += next * 8;
        }
    }
    std::string tmp = path + "." + std::to_string(getpid()); int w = open(tmp.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0644); if (w < 0) { logf("shared cache: cannot create %s: %m", tmp.c_str()); return -1; }
    for (u64 o = 0; o < m.size;) { ssize_t n = write(w, d.data() + o, m.size - o); if (n <= 0) { close(w); unlink(tmp.c_str()); return -1; } o += n; }
    close(w); rename(tmp.c_str(), path.c_str());
    return open(path.c_str(), O_RDONLY | O_CLOEXEC);
}
int map_shared_cache(u32 nfiles, u64 files, u32 nmaps, u64 maps) {
    auto *f = (FileNp *)files; auto *m = (MapNp *)maps;
    // The slide info lies in the region itself (a read-only mapping), so those are mapped first.
    for (int pass = 0; pass < 2; pass++) { u32 k = 0;
    for (u32 i = 0; i < nfiles; i++) for (u32 j = 0; j < f[i].nmaps && k < nmaps; j++, k++) {
        const MapNp &e = m[k]; const int pr = host_prot(e.init_prot);
        if (!e.size || (e.slide_size != 0) != (pass == 1)) continue;
        if (f[i].fd < 0) {
            u64 sz = pgup(e.size);
            if (!os_map(e.addr, sz, 3)) return ENOMEM;
            memcpy((void *)e.addr, (void *)e.off, e.size); os_protect(e.addr, sz, pr); continue;
        }
        int fd = f[i].fd; u64 off = e.off; bool own = false;
        if (e.slide_size) { fd = rebased_file(f[i].fd, e); if (fd < 0) return EIO; off = 0; own = true; }
        const bool ok = os_map_file(e.addr, e.size, pr, fd, off); const int er = errno;
        if (own) close(fd);
        if (!ok) { errno = er; logf("shared cache: cannot map %#lx+%#lx: %m", e.addr, e.size); return ENOMEM; }
        if (k == 0) g_cache_base = e.addr;
    } }
    return 0;
}
