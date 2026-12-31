// Sockets. Unix sockets are Linux's own, with their paths inside the phone. IP sockets are Linux's too, but a phone started by launchd
// sits in a network of its own that holds nothing but the loopback (main.cpp): it cannot reach the internet, or this PC's ports.
// Routing sockets and the kernel's event sockets exist and stay silent.
#include "guest.h"
#include "ipc.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <csignal>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <algorithm>
#include <string>
#include <vector>
enum { M_UNIX = 1, M_INET = 2, M_ROUTE = 17, M_INET6 = 30, M_SYSTEM = 32, M_VSOCK = 40 };
constexpr u32 kAgentCtl = 1;   // the one kernel control there is: programs offer "network agents" with it; none is ever called on, so the socket stays silent
constexpr int kTagVsock = 4, kTagRoute = 5, kTagSystem = 6;                      // silent sockets are unix ones marked by their priority, which costs nothing and follows the socket to other programs
#ifdef _WIN32                 // src/windows/posix/inet.cpp makes the private network
bool net_private() { return true; }
#else
bool net_private() { static const bool y = [] { char a[64]{}; (void)!readlink("/proc/self/ns/net", a, 63); return getenv("IOSRUN_NET") && !strcmp(a, getenv("IOSRUN_NET")) ? true : false; }(); return y; }
#endif
// Internet: pasta (from the passt project) carries this private network's traffic with ordinary sockets of this PC's user, so nothing needs root. It is started before the
// split, waits for the word, and ends with the boot. The PC's own services are not reachable from the phone (--no-map-gw). IOSRUN_INTERNET=0 leaves it out.
static int g_pasta = -1;
void net_helper() {
    if (const char *q = getenv("IOSRUN_INTERNET"); q && *q == '0') return; int p[2]; if (pipe2(p, O_CLOEXEC)) return; const pid_t me = getpid();
    if (fork()) { close(p[0]); g_pasta = p[1]; return; }
    close(p[1]); prctl(PR_SET_PDEATHSIG, SIGTERM); char go; if (read(p[0], &go, 1) != 1) _exit(0); const std::string pid = std::to_string(me);
    if (const int z = open("/dev/null", O_RDWR); z >= 0) { dup2(z, 0); dup2(z, 1); }
    execlp("pasta", "pasta", "-f", "-q", "-4", "--config-net", "--no-map-gw", "-I", "en0", "-a", "10.0.2.15", "-n", "24", "-g", "10.0.2.2", "--ns-mac-addr", "52:54:00:12:34:56", "-D", "10.0.2.3", "--dhcp-dns", "--dns-forward", "10.0.2.3", "--dns-host", "127.0.0.53", "-t", "none", "-u", "none", "-T", "none", "-U", "none", pid.c_str(), nullptr);
    logf("iosrun: no internet for the phone: cannot start pasta (package passt): %s", strerror(errno)); _exit(0);
}
void net_connect() {                                              // in the new network: let pasta in and wait until its interface is up
    if (g_pasta < 0) return; (void)!write(g_pasta, "g", 1); close(g_pasta); const int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0); ifreq q{}; strcpy(q.ifr_name, "en0"); bool up = false;
    for (int i = 0; i < 100 && !up; i++) { up = !ioctl(s, SIOCGIFADDR, &q); if (!up) usleep(20000); } close(s); if (!up) logf("iosrun: no internet for the phone: pasta did not bring up its interface");
}
void net_setup() {                                                // in the new network: loopback up, and its name kept for the programs
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0); ifreq q{}; strcpy(q.ifr_name, "lo"); if (s < 0 || ioctl(s, SIOCGIFFLAGS, &q)) { logf("iosrun: no loopback: %s", strerror(errno)); } else { q.ifr_flags |= IFF_UP; if (ioctl(s, SIOCSIFFLAGS, &q)) logf("iosrun: no loopback: %s", strerror(errno)); }
    if (s >= 0) close(s); if (int d = open("/proc/sys/net/unix/max_dgram_qlen", O_WRONLY); d >= 0) { (void)!write(d, "512", 3); close(d); } char a[64]{}; if (readlink("/proc/self/ns/net", a, 63) > 0) setenv("IOSRUN_NET", a, 1); }
static int family(int fd) { int d = 0, p = 0; socklen_t n = 4; if (getsockopt(fd, SOL_SOCKET, SO_DOMAIN, &d, &n)) return -1; if (d == AF_INET) return M_INET; if (d == AF_INET6) return M_INET6; n = 4; getsockopt(fd, SOL_SOCKET, SO_PRIORITY, &p, &n); return p == kTagRoute ? M_ROUTE : p == kTagSystem ? M_SYSTEM : p == kTagVsock ? M_VSOCK : M_UNIX; }
// A virtual machine's socket to its host (vphoned listens on one): port N is the unix socket vsock.N in the phone's folder
static u8 g_tell[5000];                                       // what a socket wants to hear about each packet: 1 the interface, 2 the address it was sent to, 4 both
static void tag(int fd, int p) { setsockopt(fd, SOL_SOCKET, SO_PRIORITY, &p, 4); }
static bool to_host(u64 a, u32 n, sockaddr_storage &o, socklen_t &len) {
    const u8 *p = (u8 *)untag(a); if (n < 2) return false; o = {};
    if (p[1] == M_UNIX) { std::string g((char *)p + 2, strnlen((char *)p + 2, n - 2)), h = host_path(g.c_str()); auto &u = (sockaddr_un &)o; u.sun_family = AF_UNIX; if (h.size() >= sizeof u.sun_path) return false; strcpy(u.sun_path, h.c_str()); len = 2 + h.size() + 1; if (g_trace) logf("  socket %s", u.sun_path); return true; }
    if (p[1] == M_VSOCK && n >= 12) { auto &u = (sockaddr_un &)o; u.sun_family = AF_UNIX; snprintf(u.sun_path, sizeof u.sun_path, "%s/vsock.%u", device_dir().c_str(), *(u32 *)(p + 4)); len = 2 + strlen(u.sun_path) + 1; return true; }
    if (p[1] == M_INET && n >= 8) { memcpy(&o, p, std::min<u32>(n, 16)); o.ss_family = AF_INET; len = 16; return true; }
    if (p[1] == M_INET6 && n >= 24) { memcpy(&o, p, std::min<u32>(n, 28)); o.ss_family = AF_INET6; len = 28; return true; }
    return false; }
static void to_guest(const sockaddr_storage &s, socklen_t n, u64 a, u64 l, int fd = -1) {
    if (!a || !l) return; u8 b[sizeof s]{}; if (fd >= 0 && family(fd) == M_VSOCK) { b[0] = 12; b[1] = M_VSOCK; const char *d = strrchr(((sockaddr_un &)s).sun_path, '.'); *(u32 *)(b + 4) = n > 2 && d ? atoi(d + 1) : 1; *(u32 *)(b + 8) = 2; u32 &room = *(u32 *)untag(l); memcpy((void *)untag(a), b, std::min(room, 12u)); room = 12; return; } memcpy(b, &s, sizeof s); u32 k = s.ss_family == AF_INET ? 16 : s.ss_family == AF_INET6 ? 28 : 16; b[0] = k; b[1] = s.ss_family == AF_INET ? M_INET : s.ss_family == AF_INET6 ? M_INET6 : M_UNIX; if (b[1] == M_UNIX) memset(b + 2, 0, 14); (void)n;
    u32 &room = *(u32 *)untag(l); memcpy((void *)untag(a), b, std::min(room, k)); room = k; }
static int msgflags(u64 f) { return MSG_NOSIGNAL | (f & 1 ? MSG_OOB : 0) | (f & 2 ? MSG_PEEK : 0) | (f & 0x40 ? MSG_WAITALL : 0) | (f & 0x80 ? MSG_DONTWAIT : 0); }
struct GMsg { u64 name; u32 namelen, p0; u64 iov; i32 iovlen; u32 p1; u64 control; u32 controllen; i32 flags; };
int bsd_error(int); int agent_option(int fd, bool set, u32 opt, u8 *p, u32 *len); void sock_new(int), sock_started(int); int sock_error(int);
// A message to a full unix socket fails at once on iOS (ENOBUFS); Linux would wait for the reader
static bool datagrams(int fd) { int d = 0, k = 0; socklen_t n = 4; if (getsockopt(fd, SOL_SOCKET, SO_DOMAIN, &d, &n) || d != AF_UNIX) return false; n = 4; return !getsockopt(fd, SOL_SOCKET, SO_TYPE, &k, &n) && k == SOCK_DGRAM; }
bool net_call(Thread &t, int nr, int &e, i64 &r) {
    const u64 a0 = t.x(0), a1 = t.x(1), a2 = t.x(2), a3 = t.x(3), a4 = t.x(4), a5 = t.x(5); auto sys = [&](i64 v) { if (v < 0) e = bsd_error(errno); else r = v; }; sockaddr_storage s{}; socklen_t n = sizeof s;
    switch (nr) {
    case 97: {                                                    // socket
        const int f = a0, k = a1; if (f == M_UNIX) { sys(socket(AF_UNIX, k, 0)); return true; }
        if (f == M_VSOCK && k == SOCK_STREAM) { const int d = socket(AF_UNIX, SOCK_STREAM, 0); sys(d); if (d >= 0) tag(d, kTagVsock); return true; }
        if (f == M_ROUTE || f == M_SYSTEM) { const int d = socket(AF_UNIX, SOCK_DGRAM, 0); sys(d); if (d >= 0) { const int p = f == M_ROUTE ? kTagRoute : kTagSystem; setsockopt(d, SOL_SOCKET, SO_PRIORITY, &p, 4); } return true; }
        if ((f == M_INET || f == M_INET6) && net_private() && (k == SOCK_STREAM || k == SOCK_DGRAM)) { const int p = k == SOCK_DGRAM && a2 != IPPROTO_UDP ? 0 : (int)a2; sys(socket(f == M_INET ? AF_INET : AF_INET6, k, p)); if (!e && r < 5000) g_tell[r] = 0; if (!e) sock_new(r); return true; }
        e = 47; return true; }
    case 135: { int f[2]; sys(socketpair(AF_UNIX, a1, 0, f)); if (!e) memcpy((void *)a3, f, 8); return true; }
    case 104: case 98: case 409: { if (!to_host(a1, a2, s, n)) { e = family(a0) != M_SYSTEM ? 47 : nr != 104 && a2 >= 12 && *(u32 *)(untag(a1) + 4) == kAgentCtl ? 0 : 2; return true; } if (nr == 104 && ((u8 *)untag(a1))[1] == M_VSOCK) unlink(((sockaddr_un &)s).sun_path); sys(nr == 104 ? bind(a0, (sockaddr *)&s, n) : connect(a0, (sockaddr *)&s, n)); if (nr != 104) sock_started(a0); return true; }
    case 447: {                                                   // connectx: from an address or an interface if one is given; data that comes along goes out with the first write instead
        struct Ends { u32 nic, p; u64 src; u32 srclen, p1; u64 dst; u32 dstlen, p2; }; const Ends w = *(Ends *)untag(a1); if (w.nic) { const int v = w.nic; setsockopt(a0, SOL_SOCKET, SO_BINDTOIFINDEX, &v, 4); }
        if (w.src && to_host(w.src, w.srclen, s, n) && bind(a0, (sockaddr *)&s, n) && errno != EINVAL) { e = bsd_error(errno); return true; } n = sizeof s; if (!to_host(w.dst, w.dstlen, s, n)) { e = 47; return true; }
        if (t.x(6)) *(u64 *)untag(t.x(6)) = 0; if (t.x(7)) *(u32 *)untag(t.x(7)) = 1; sys(connect(a0, (sockaddr *)&s, n)); sock_started(a0); return true; }
    case 448: sys(shutdown(a0, SHUT_RDWR)); return true;
    case 480: case 481: {                                         // many packets at once: one after the other, until the first that has to wait
        const u32 many = std::min<u64>(a2, 1024); u32 k = 0; for (; k < many; k++) { const u64 at = a1 + k * 56; t.setx(1, at); t.setx(2, a3 | (k && nr == 480 ? 0x80 : 0)); int x = 0; i64 got = 0; net_call(t, nr == 480 ? 27 : 28, x, got); if (x) { if (!k) e = x; break; } *(u64 *)(untag(at) + 48) = got; }
        t.setx(1, a1); t.setx(2, a2); if (!e) r = k; return true; }
    case 106: sys(listen(a0, a1)); return true; case 134: sys(shutdown(a0, a1)); return true;
    case 30: case 404: sys(accept(a0, (sockaddr *)&s, &n)); if (!e) { if (family(a0) == M_VSOCK) tag(r, kTagVsock); to_guest(s, n, a1, a2, a0); } return true;
    case 31: sys(getpeername(a0, (sockaddr *)&s, &n)); if (!e) to_guest(s, n, a1, a2, a0); return true;
    case 32: sys(getsockname(a0, (sockaddr *)&s, &n)); if (!e) to_guest(s, n, a1, a2, a0); return true;
    case 105: { const int v = a3 && a4 >= 4 ? *(int *)untag(a3) : 0; if (family(a0) < 0) { e = bsd_error(errno); return true; } if (a1 == 2 && family(a0) == M_SYSTEM) { u32 n = a4; e = agent_option(a0, true, a2, (u8 *)untag(a3), &n); return true; }              // setsockopt: the few that change what happens; the rest is accepted
        if (a1 == 0xffff && (a2 == 4 || a2 == 0x200 || a2 == 0x20)) setsockopt(a0, SOL_SOCKET, a2 == 4 ? SO_REUSEADDR : a2 == 0x200 ? SO_REUSEPORT : SO_BROADCAST, &v, 4); if (a1 == IPPROTO_IPV6 && a2 == 27) setsockopt(a0, IPPROTO_IPV6, IPV6_V6ONLY, &v, 4); if (a1 == IPPROTO_TCP && a2 == 1) setsockopt(a0, IPPROTO_TCP, TCP_NODELAY, &v, 4);
        if ((a1 == 0 && a2 == 25) || (a1 == IPPROTO_IPV6 && a2 == 125)) { if (v && setsockopt(a0, SOL_SOCKET, SO_BINDTOIFINDEX, &v, 4) && errno != EPERM) e = bsd_error(errno); return true; }      // only over this interface
        if (a1 == 0 && (a2 == 20 || a2 == 7 || a2 == 26) && a0 < 5000 && family(a0) == M_INET) { const u8 b = a2 == 20 ? 1 : a2 == 7 ? 2 : 4; g_tell[a0] = v ? g_tell[a0] | b : g_tell[a0] & ~b; const int on = g_tell[a0] != 0; setsockopt(a0, IPPROTO_IP, IP_PKTINFO, &on, 4); }
        if (a1 == 0xffff && (a2 == 0x1001 || a2 == 0x1002 || a2 == 8)) setsockopt(a0, SOL_SOCKET, a2 == 8 ? SO_KEEPALIVE : a2 == 0x1001 ? SO_SNDBUF : SO_RCVBUF, &v, 4);
        if (a1 == 0xffff && (a2 == 0x1005 || a2 == 0x1006) && a4 >= 12) { const u8 *q = (u8 *)untag(a3); timeval w{*(i64 *)q, *(i32 *)(q + 8)}; setsockopt(a0, SOL_SOCKET, a2 == 0x1005 ? SO_SNDTIMEO : SO_RCVTIMEO, &w, sizeof w); } return true; }
    case 118: { if (!a3 || !a4) return true; u32 &room = *(u32 *)untag(a4); if (a1 == 2 && family(a0) == M_SYSTEM) { e = agent_option(a0, false, a2, (u8 *)untag(a3), &room); return true; } if (a1 == 0xffff && (a2 == 0x1007 || a2 == 0x1008) && room >= 4) { int v = 0; socklen_t k = 4; sys(getsockopt(a0, SOL_SOCKET, a2 == 0x1007 ? SO_ERROR : SO_TYPE, &v, &k)); if (!e) { if (a2 == 0x1007) { v = v ? bsd_error(v) : 0; if (const int was = sock_error(a0); !v) v = was; } *(int *)untag(a3) = v; room = 4; } return true; }
        if (a1 == 0xffff && (a2 == 0x1001 || a2 == 0x1002 || a2 == 0x1020) && room >= 4) { int v = 0; socklen_t k = 4; if (a2 == 0x1020) { sys(ioctl(a0, FIONREAD, &v)); r = 0; } else { sys(getsockopt(a0, SOL_SOCKET, a2 == 0x1001 ? SO_SNDBUF : SO_RCVBUF, &v, &k)); v /= 2; } if (!e) { *(int *)untag(a3) = v; room = 4; } return true; }
        memset((void *)untag(a3), 0, std::min(room, 64u)); return true; }
    case 133: case 413: { const bool to = a4 && to_host(a4, a5, s, n); if (a4 && !to) { e = 47; return true; } const bool q = datagrams(a0); sys(sendto(a0, (void *)a1, a2, msgflags(a3) | (q ? MSG_DONTWAIT : 0), to ? (sockaddr *)&s : nullptr, to ? n : 0)); if (q && e == 35) e = 55; return true; }
    case 29: case 403: sys(recvfrom(a0, (void *)a1, a2, msgflags(a3) & ~MSG_NOSIGNAL, (sockaddr *)&s, &n)); if (!e && a4) to_guest(s, n, a4, a5); return true;
    case 28: case 402: case 27: case 401: {                       // sendmsg, recvmsg: with files passed along
        GMsg &g = *(GMsg *)untag(a1); const bool out = nr == 28 || nr == 402; msghdr m{}; m.msg_iov = (iovec *)untag(g.iov); m.msg_iovlen = g.iovlen; std::vector<u8> c(g.control ? 4096 : 0);
        if (out) { if (g.name) { if (!to_host(g.name, g.namelen, s, n)) { e = 47; return true; } m.msg_name = &s; m.msg_namelen = n; }
            u32 at = 0, used = 0; while (g.control && at + 12 <= g.controllen) { const u32 *q = (u32 *)(untag(g.control) + at); if (q[0] < 12) break; if (q[1] == 0xffff && q[2] == 1) { const u32 k = q[0] - 12; if (used + CMSG_SPACE(k) > c.size()) break; cmsghdr *h = (cmsghdr *)(c.data() + used); h->cmsg_len = CMSG_LEN(k); h->cmsg_level = SOL_SOCKET; h->cmsg_type = SCM_RIGHTS; memcpy(CMSG_DATA(h), q + 3, k); used += CMSG_SPACE(k); } else if (q[1] == 0 && q[2] == 26 && q[0] >= 24 && used + CMSG_SPACE(12) <= c.size()) { cmsghdr *h = (cmsghdr *)(c.data() + used); h->cmsg_len = CMSG_LEN(12); h->cmsg_level = IPPROTO_IP; h->cmsg_type = IP_PKTINFO; memcpy(CMSG_DATA(h), q + 3, 12); used += CMSG_SPACE(12); } at += (q[0] + 3) & ~3u; }
            if (used) { m.msg_control = c.data(); m.msg_controllen = used; } const bool q = datagrams(a0); sys(sendmsg(a0, &m, msgflags(a2) | (q ? MSG_DONTWAIT : 0))); if (q && e == 35) e = 55; return true; }
        m.msg_name = &s; m.msg_namelen = n; if (g.control) { m.msg_control = c.data(); m.msg_controllen = c.size(); } sys(recvmsg(a0, &m, msgflags(a2) & ~MSG_NOSIGNAL)); if (e) return true; g.flags = (m.msg_flags & MSG_TRUNC ? 0x10 : 0) | (m.msg_flags & MSG_CTRUNC ? 0x20 : 0);
        if (g.name) { u32 k = g.namelen; if (m.msg_namelen) to_guest(s, m.msg_namelen, g.name, (u64)&k); else k = 0; g.namelen = k; }
        u32 at = 0; for (cmsghdr *h = g.control && m.msg_controllen ? CMSG_FIRSTHDR(&m) : nullptr; h; h = CMSG_NXTHDR(&m, h)) if (h->cmsg_level == IPPROTO_IP && h->cmsg_type == IP_PKTINFO) {
            const u8 w = a0 < 5000 ? g_tell[a0] : 0; const in_pktinfo &i = *(in_pktinfo *)CMSG_DATA(h); auto put = [&](u32 kind, const void *d, u32 k) { if (at + 12 + k > g.controllen) { g.flags |= 0x20; return; } u32 *q = (u32 *)(untag(g.control) + at); q[0] = 12 + k; q[1] = 0; q[2] = kind; memcpy(q + 3, d, k); at += 12 + ((k + 3) & ~3u); };
            if (w & 2) put(7, &i.ipi_addr, 4); if (w & 1) { u8 d[20] = {20, 18}; const u16 x = i.ipi_ifindex; memcpy(d + 2, &x, 2); char w[IF_NAMESIZE]{}; if_indextoname(x, w); const bool lo = !strcmp(w, "lo"); const std::string name = lo ? "lo0" : w; d[4] = lo ? 24 : 6; d[5] = std::min<size_t>(name.size(), 12); memcpy(d + 8, name.data(), d[5]); put(20, d, 20); } if (w & 4) put(26, &i, 12);
        } else if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS) { const u32 k = h->cmsg_len - CMSG_LEN(0); if (at + 12 + k > g.controllen) { g.flags |= 0x20; for (u32 i = 0; i + 4 <= k; i += 4) close(*(int *)(CMSG_DATA(h) + i)); continue; } u32 *q = (u32 *)(untag(g.control) + at); q[0] = 12 + k; q[1] = 0xffff; q[2] = 1; memcpy(q + 3, CMSG_DATA(h), k); at += 12 + k; }
        g.controllen = at; return true; }
    } return false; }
// ioctls of silent sockets: event filters are accepted, kernel controls do not exist. -1: not such a socket
int net_ioctl(int fd, u32 q, u64 a) { const int f = family(fd); if (f == M_INET || f == M_INET6) { extern int nic_ioctl(u32, u64); return nic_ioctl(q, a); } if (f != M_SYSTEM && f != M_ROUTE) return -1; if (q == 0xc0644e03) { if (f != M_SYSTEM || strncmp((char *)untag(a) + 4, "com.apple.net.netagent", 96)) return 2; *(u32 *)untag(a) = kAgentCtl; return 0; } if (q == 0x800c6502) return 0; if (q == 0x40046501) { *(u32 *)a = 0; return 0; } return 45; }
