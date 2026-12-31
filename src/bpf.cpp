// The phone's packet devices, /dev/bpf*: raw Ethernet packets, which its DHCP client and address checks (ARP) use. Each is a Linux packet socket in the phone's own
// private network; the filter programs have the same format on both systems. Layouts: Apple's published xnu, bsd/net/bpf.h.
#include "guest.h"
#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/filter.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <vector>
constexpr u32 kRoom = 4096; static std::atomic<u8> g_maybe[5000];                                    // descriptors that were packet devices once; checked again before use
bool net_private();
static bool is(int fd) { if (fd < 0 || fd >= 5000 || !g_maybe[fd]) return false; int d = 0; socklen_t n = 4; return !getsockopt(fd, SOL_SOCKET, SO_DOMAIN, &d, &n) && d == AF_PACKET; }
int bpf_open(bool nonblock) { if (!net_private()) { errno = ENXIO; return -1; } const int d = socket(AF_PACKET, SOCK_RAW | (nonblock ? SOCK_NONBLOCK : 0), 0); if (d >= 5000) { close(d); errno = EMFILE; return -1; } if (d >= 0) g_maybe[d] = 1; return d; }   // hears nothing until it is given an interface
// One packet a read, behind Apple's header. False: not a packet device.
bool bpf_read(int fd, u64 to, u64 room, i64 &r) {
    if (!is(fd)) return false; constexpr u32 h = 18; if (room <= h) { errno = EINVAL; r = -1; return true; } u8 *p = (u8 *)untag(to); r = recv(fd, p + h, room - h, MSG_TRUNC); if (r < 0) return true;
    timeval t; gettimeofday(&t, nullptr); const u32 got = std::min<u64>(r, room - h), w[4] = {(u32)t.tv_sec, (u32)t.tv_usec, got, (u32)r}; const u16 hl = h; memcpy(p, w, 16); memcpy(p + 16, &hl, 2); r = h + got; return true; }
// Unless the program says that its headers are complete, the device puts its own hardware address into each packet. False: not a packet device.
bool bpf_write(int fd, u64 from, u64 n, i64 &r) {
    if (!is(fd)) return false; if (n < 14 || n > 65535) { errno = EMSGSIZE; r = -1; return true; } if (g_maybe[fd] == 2) { r = send(fd, (void *)untag(from), n, 0); return true; }
    std::vector<u8> p((u8 *)untag(from), (u8 *)untag(from) + n); sockaddr_ll l{}; socklen_t k = sizeof l; if (!getsockname(fd, (sockaddr *)&l, &k) && l.sll_halen == 6) memcpy(&p[6], l.sll_addr, 6); r = send(fd, p.data(), n, 0); return true; }
int bpf_ioctl(int fd, u32 q, u64 a) {                              // an Apple errno, or -1: not a packet device
    if (((q >> 8) & 255) != 'B' || !is(fd)) return -1; u8 *p = (u8 *)untag(a); auto put = [&](u32 v) { memcpy(p, &v, 4); return 0; }; const bool get = q & 0x40000000;
    switch (q & 255) {
    case 102: return put(kRoom); case 106: return put(1); case 116: return put(g_maybe[fd] == 2); case 117: g_maybe[fd] = *(u32 *)p ? 2 : 1; return 0; case 118: return put(1); case 113: { const u16 v[2] = {1, 1}; memcpy(p, v, 4); return 0; }
    case 103: case 126: { u32 n; u64 f; memcpy(&n, p, 4); memcpy(&f, p + 8, 8); if (!n) { int z = 0; setsockopt(fd, SOL_SOCKET, SO_DETACH_FILTER, &z, 4); return 0; } if (n > 512) return 22; sock_fprog g{(u16)n, (sock_filter *)untag(f)}; return setsockopt(fd, SOL_SOCKET, SO_ATTACH_FILTER, &g, sizeof g) ? 22 : 0; }
    case 108: { char name[17]{}; memcpy(name, p, 16); if (!strcmp(name, "lo0")) strcpy(name, "lo"); sockaddr_ll l{}; l.sll_family = AF_PACKET; l.sll_protocol = __builtin_bswap16(ETH_P_ALL); l.sll_ifindex = if_nametoindex(name); if (!l.sll_ifindex) return 6; return bind(fd, (sockaddr *)&l, sizeof l) ? 6 : 0; }
    case 107: { sockaddr_ll l{}; socklen_t n = sizeof l; char name[IF_NAMESIZE]{}; if (getsockname(fd, (sockaddr *)&l, &n) || !l.sll_ifindex || !if_indextoname(l.sll_ifindex, name)) return 22; memset(p, 0, 32); strcpy((char *)p, strcmp(name, "lo") ? name : "lo0"); return 0; }
    case 119: { u32 v; memcpy(&v, p, 4); int no = !v; setsockopt(fd, SOL_PACKET, PACKET_IGNORE_OUTGOING, &no, 4); return 0; }
    case 109: { u64 s; u32 us; memcpy(&s, p, 8); memcpy(&us, p + 8, 4); timeval t{(time_t)s, (suseconds_t)us}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t); return 0; }
    case 111: memset(p, 0, 8); return 0; case 104: { char b[64]; while (recv(fd, b, sizeof b, MSG_DONTWAIT) >= 0) {} return 0; }
    case 121: { u32 v[2]; memcpy(v, p, 4); u64 l; memcpy(&l, p + 8, 8); const u32 one = 1; if (l && v[0]) memcpy((void *)untag(l), &one, 4); return put(1); }
    } if (get && !(q & 0x80000000)) { memset(p, 0, (q >> 16) & 0x1fff); return 0; } return 0; }
