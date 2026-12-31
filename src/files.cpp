// getattrlist and folder reading: calls whose answers have a layout of Apple's own.
#include "guest.h"
#include <algorithm>
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <mutex>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/xattr.h>
#include "ipc.h"
#include <unistd.h>

// Who owns a file: the attribute user.ios ("uid gid", and its flags if it has any), root without one. Linux keeps such attributes on files and folders only.
Owner owner_of(const char *path, int fd) { Owner o; char b[32]; ssize_t n = fd >= 0 ? fgetxattr(fd, "user.ios", b, 31) : lgetxattr(path, "user.ios", b, 31); if (n > 0) { b[n] = 0; sscanf(b, "%u %u %x", &o.uid, &o.gid, &o.flags); } return o; }
static void put_owner(const char *path, int fd, const Owner &o) { char b[32]; int n = snprintf(b, sizeof b, o.flags ? "%u %u %x" : "%u %u", o.uid, o.gid, o.flags); if (fd >= 0) fsetxattr(fd, "user.ios", b, n, 0); else lsetxattr(path, "user.ios", b, n, 0); }
// The protection class (1 to 7, as Apple numbers them): nothing is encrypted here, but programs check that a file has the class they gave it. Not told: 4, always readable.
u32 class_of(const char *path, int fd) { char c = 0; const ssize_t n = fd >= 0 ? fgetxattr(fd, "user.class", &c, 1) : lgetxattr(path, "user.class", &c, 1); return n == 1 && c >= '1' && c <= '7' ? c - '0' : 4; }
void set_class(int fd, u32 k) { if (!k) { fremovexattr(fd, "user.class"); return; } if (k > 7 || class_of(nullptr, fd) == k) return; const char c = '0' + k; fsetxattr(fd, "user.class", &c, 1, 0); }
void set_owner(const char *path, int fd, u32 uid, u32 gid) { Owner o = owner_of(path, fd); if (uid != ~0u) o.uid = uid; if (gid != ~0u) o.gid = gid; put_owner(path, fd, o); }
void set_flags(const char *path, int fd, u32 flags) { Owner o = owner_of(path, fd); flags &= ~0x20u; if (o.flags != flags) { o.flags = flags; put_owner(path, fd, o); } }   // not "compressed" (0x20): its contents would have to be
// A file just made: its maker's, in the folder's group.
void own_new(const std::string &path) { size_t k = path.find_last_not_of('/'); k = path.rfind('/', k); const u32 g = k == std::string::npos ? 0 : owner_of(path.substr(0, k ? k : 1).c_str()).gid; if (g_space->uid || g) set_owner(path.c_str(), -1, g_space->uid, g); }

// The number of the folder a file is in. A program turns such a number back into a path with fsgetpath, so the folders given out are remembered (by each program for itself).
static std::mutex g_folder_lock; static std::unordered_map<u64, std::string> g_folders;
static u64 parent_number(const std::string &path) {
    size_t k = path.find_last_not_of('/'); k = path.rfind('/', k); if (k == std::string::npos || !k) return 2;
    const std::string self = guest_path(path.substr(0, path.find_last_not_of('/') + 1)), up = path.substr(0, k), g = guest_path(up); if (self == "/" || self == "/private/var") return 1; if (g == "/" || g == "/private/var") return 2;
    struct stat s; if (stat(up.c_str(), &s)) return 2; place_volume(s, up.c_str(), -1); const u64 n = s.st_ino + ino_base(s.st_dev);
    std::lock_guard l(g_folder_lock); if (g_folders.size() > 8192) g_folders.clear(); g_folders[n] = up; return n;
}
std::string folder_by_number(u32 vol, u64 n) {
    if (n == 2) return vol == kSysVol ? "/" : vol == kDataVol ? "/private/var" : vol == kHomeVol ? "/private/var/mobile" : "";
    struct stat s; static const std::string cache = host_path("/System/Cryptexes/OS/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e");       // iOS' loader asks for the file of the library cache so, and programs (cloudd, Reminders) ask the loader
    if (!stat(cache.c_str(), &s)) { place_volume(s, cache.c_str(), -1); if (s.st_ino + ino_base(s.st_dev) == n && volume_of(s.st_dev) == vol) return "/System/Cryptexes/OS/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e"; }
    std::lock_guard l(g_folder_lock); auto i = g_folders.find(n);
    if (i == g_folders.end() || stat(i->second.c_str(), &s)) return ""; place_volume(s, i->second.c_str(), -1); if (s.st_ino + ino_base(s.st_dev) != n || volume_of(s.st_dev) != vol) return ""; return guest_path(i->second);
}

// getattrlist: `path` is the Linux file, `guest` its iPhone path. Returns a Linux errno.
int get_attributes(const std::string &path, const std::string &guest, u64 list, u64 buf, u64 cap, u64 opt) {
    const u32 *al = (u32 *)list; u32 com = al[1], vol = al[2], dir = al[3], file = al[4];
    if (cap < 4) return ERANGE;
    struct stat s; if (fstatat(AT_FDCWD, path.c_str(), &s, opt & 1 ? AT_SYMLINK_NOFOLLOW : 0)) return errno; place_volume(s, path.c_str(), -1);
    std::string o(4, 0); std::vector<std::pair<size_t, std::string>> tail;     // variable parts follow the fixed ones
    auto put = [&](const void *p, size_t n) { o.append((const char *)p, n); while (o.size() & 3) o.push_back(0); };
    auto u4 = [&](u32 v) { put(&v, 4); }; auto u8_ = [&](u64 v) { put(&v, 8); };
    auto str = [&](const std::string &v) { tail.push_back({o.size(), v + '\0'}); u8_(0); };
    auto when = [&](const timespec &t) { u8_(t.tv_sec); u8_(t.tv_nsec); };
    const bool d = S_ISDIR(s.st_mode); u32 left = 0;
    size_t ret = 0; if (com >> 31) { ret = o.size(); o.append(20, 0); }
    if (ret && !(opt & 8) && !vol) com &= ~0x20000000u;                          // an entry that lists what it returns carries an error only if it has one
    if (com & 0x20000000) u4(0);                                                // the entry's error comes before everything else
    const std::string base = guest == "/" ? "/" : guest.substr(guest.rfind('/') + 1);
    for (u32 b = 1; b && b != 0x80000000u; b <<= 1) if (com & b) switch (b) {
        case 1: str(base); break; case 2: u4(volume_of(s.st_dev)); break; case 4: u4(volume_of(s.st_dev)); u4(26); break;
        case 8: u4(S_ISREG(s.st_mode) ? 1 : d ? 2 : S_ISBLK(s.st_mode) ? 3 : S_ISCHR(s.st_mode) ? 4 : S_ISLNK(s.st_mode) ? 5 : S_ISSOCK(s.st_mode) ? 6 : 7); break;
        case 0x10: u4(26); break; case 0x20: case 0x40: u8_(s.st_ino + ino_base(s.st_dev)); break; case 0x80: u8_(0); break; case 0x100: u4(0); break;
        case 0x200: case 0x800: when(s.st_ctim); break; case 0x400: case 0x10000000: when(s.st_mtim); break; case 0x1000: when(s.st_atim); break; case 0x2000: u8_(0); u8_(0); break;
        case 0x4000: o.append(32, 0); break; case 0x8000: u4(owner_of(path.c_str()).uid); break; case 0x10000: u4(owner_of(path.c_str()).gid); break; case 0x20000: u4(s.st_mode); break; case 0x40000: u4(owner_of(path.c_str()).flags); break;
        case 0x80000: case 0x100000: u4(0); break; case 0x200000: u4(7); break; case 0x2000000: u8_(s.st_ino + ino_base(s.st_dev)); break; case 0x4000000: u8_(parent_number(path)); break;
        case 0x8000000: str(guest.compare(0, 5, "/var/") && guest != "/var" ? guest : "/private" + guest); break; case 0x20000000: break; case 0x40000000: u4(class_of(path.c_str(), -1)); break; default: left |= b; }
    const bool sys = volume_of(s.st_dev) == kSysVol; const size_t at_var = guest.compare(0, 8, "/private") ? 0 : 8; const bool home = !guest.compare(at_var, 11, "/var/mobile") && (guest.size() == at_var + 11 || guest[at_var + 11] == '/');   // the same answers as statfs_of in kern.cpp
    struct statvfs v{}; if (vol) statvfs(path.c_str(), &v); const u64 fr = v.f_frsize; vol &= ~0x80000000u; u32 vleft = 0;
    for (u32 b = 1; b && b != 0x80000000u; b <<= 1) if (vol & b) switch (b) {
        case 1: u4(26); break; case 2: u4(0x482b); break; case 4: u8_(v.f_blocks * fr); break; case 8: u8_(v.f_bfree * fr); break; case 0x10: u8_(v.f_bavail * fr); break;
        case 0x20: case 0x40: u8_(4096); break; case 0x80: u4(1 << 20); break; case 0x100: case 0x200: case 0x400: u4(v.f_files - v.f_ffree); break; case 0x800: u4(~0u); break;
        case 0x1000: str(sys ? "/" : home ? "/private/var/mobile" : "/private/var"); break; case 0x2000: str(sys ? "System" : home ? "User" : "Data"); break; case 0x4000: u4(sys ? 0x4480d009 : 0x14809098); break; case 0x8000: str(sys ? "/dev/disk1s1" : home ? "/dev/disk1s7" : "/dev/disk1s2"); break; case 0x10000: u8_(0); break;
        case 0x20000: { u32 c[8] = {0x3ff3f, 0x3fff, 0, 0, 0x3ffff, 0x3fff, 0, 0}; put(c, 32); break; } case 0x40000: { u8 u[16] = {(u8)(sys ? 1 : home ? 3 : 2)}; put(u, 16); break; }
        case 0x80000: u4(0); break; case 0x100000: str("apfs"); break; case 0x200000: u4(0); break; case 0x400000: u4(0); break; case 0x800000: u8_((v.f_blocks - v.f_bfree) * fr); break;
        case 0x10000000: case 0x20000000: u8_(0); break; case 0x40000000: { u32 a[10] = {0xffffffff, 0xf0ffffff, 0x3f, 0x37ff, 3}; memcpy(a + 5, a, 20); put(a, 40); break; } default: vleft |= b; }
    u32 dleft = 0, fleft = 0;
    if (d) { u32 n = 0; if (dir & 2) if (DIR *q = opendir(path.c_str())) { while (readdir(q)) n++; closedir(q); n -= std::min(n, 2u); }
        for (u32 b = 1; b < 0x40; b <<= 1) if (dir & b) switch (b) { case 1: u4(s.st_nlink); break; case 2: u4(n); break; case 4: u4(guest == "/" || guest == "/var" || guest == "/private/var" || guest == "/var/mobile" || guest == "/private/var/mobile"); break; case 8: case 0x20: u8_(s.st_size); break; case 0x10: u4(4096); break; } }
    else dir = 0;
    if (!d) { for (u32 b = 1; b && b < 0x4000; b <<= 1) if (file & b) switch (b) { case 1: u4(s.st_nlink); break; case 2: case 0x200: u8_(s.st_size); break; case 4: case 0x400: u8_(s.st_blocks * 512); break;
        case 8: u4(4096); break; case 0x10: u4(4096); break; case 0x20: u4(0); break; case 0x1000: case 0x2000: u8_(0); break; default: fleft |= b; } }
    else file = 0;
    if (g_trace && (left || vleft || fleft)) logf("  getattrlist %s: attributes %x/%x/%x left out", guest.c_str(), left, vleft, fleft);
    if ((left || vleft || fleft) && !ret) return EINVAL;
    if (ret) { u32 a[5] = {com & ~left, vol & ~vleft, dir & ~dleft, file & ~fleft, 0}; memcpy(&o[ret], a, 20); }
    for (auto &[at, v] : tail) { i32 ref[2] = {(i32)(o.size() - at), (i32)v.size()}; memcpy(&o[at], ref, 8); put(v.data(), v.size()); }
    u32 full = o.size(); u32 say = opt & 4 ? full : (u32)std::min<u64>(full, cap); memcpy(&o[0], &say, 4);
    memcpy((void *)untag(buf), o.data(), std::min<u64>(full, cap)); return 0;
}

// getdirentries64: from Linux's records to Apple's. Seek offsets are Linux's, so a program may go back to one.
i64 read_folder(int fd, u64 buf, u64 cap, u64 basep) {
    std::vector<char> in(std::min<u64>(cap, 1 << 16) / 2 + 300); u64 out = 0; struct stat fs{}; fstat(fd, &fs); place_volume(fs, nullptr, fd); const u64 base = ino_base(fs.st_dev); u8 *b = (u8 *)untag(buf);
    if (cap >= 1024) memset(b + cap - 4, 0, 4);                                 // the end-of-folder flag of newer systems
    if (basep) *(i64 *)basep = lseek(fd, 0, SEEK_CUR);
    for (;;) {
        i64 before = lseek(fd, 0, SEEK_CUR); long n = syscall(SYS_getdents64, fd, in.data(), in.size()); if (n < 0) return out ? (i64)out : -1;
        if (!n) { if (cap >= 1024) *(u32 *)(b + cap - 4) = 1; return out; }
        const u64 room = cap >= 1024 ? cap - 4 : cap;
        for (long k = 0; k < n;) {
            struct L { u64 ino; i64 off; u16 len; u8 type; char name[]; } *l = (L *)&in[k]; const u16 nl = strlen(l->name); const u16 rl = (21 + nl + 1 + 7) & ~7;
            if (out + rl > room) { lseek(fd, before, SEEK_SET); if (!out) errno = EINVAL; return out ? (i64)out : -1; }
            u8 *d = b + out; memset(d, 0, rl); const u64 ino = l->ino + base; memcpy(d, &ino, 8); memcpy(d + 8, &l->off, 8); memcpy(d + 16, &rl, 2); memcpy(d + 18, &nl, 2); d[20] = l->type; memcpy(d + 21, l->name, nl);
            out += rl; before = l->off; k += l->len;
        }
        if (out + 1100 > room) return out;
    }
}

// getattrlistbulk: one attribute block per entry of a folder, as many as fit; the folder's position moves past them.
int host_fd_path(int fd, std::string &out) { char l[64], b[4096]; snprintf(l, sizeof l, "/proc/self/fd/%d", fd); ssize_t n = readlink(l, b, sizeof b); if (n < 0) return -1; out.assign(b, n); return 0; }
i64 read_folder_attributes(int fd, u64 list, u64 buf, u64 cap, u64 opt) {
    std::string dir; if (host_fd_path(fd, dir)) return -1; alignas(8) char b[2048]; i64 n = 0; u64 at = buf, end = buf + cap;
    for (;;) { off_t pos = lseek(fd, 0, SEEK_CUR); long k = syscall(SYS_getdents64, fd, b, sizeof b); if (k < 0) return n ? n : -1; if (!k) return n;
        for (char *p = b; p < b + k; p += *(u16 *)(p + 16)) { const char *nm = p + 19; i64 next = *(i64 *)(p + 8); if (!strcmp(nm, ".") || !strcmp(nm, "..")) { pos = next; continue; } const std::string h = dir + "/" + nm; std::vector<u64> tmp(1024);
            if (int e = get_attributes(h, guest_path(h), list, (u64)tmp.data(), 8192, opt | 1)) { if (g_trace) logf("  attributes of %s: %d", nm, e); pos = next; continue; }
            u32 sz = (*(u32 *)tmp.data() + 7) & ~7u; if (at + sz > end) { lseek(fd, pos, SEEK_SET); if (!n) { errno = ERANGE; return -1; } return n; } memcpy((void *)at, tmp.data(), sz); *(u32 *)at = sz; at += sz; n++; pos = next; } }
}
