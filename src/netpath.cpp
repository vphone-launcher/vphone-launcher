// What the phone sees of its network: the interface list (routing sysctls), the questions about one interface (ioctls), and the kernel's answers to Apple's network
// libraries about which way a connection would go (necp_open 501, necp_client_action 502). It describes the real network the phone sits in (net.cpp): lo0 and, with
// internet, en0. Layouts: Apple's published xnu, bsd/net/{if_var,if_private,necp}.h and necp_client.c.
#include "guest.h"
#include <arpa/inet.h>
#include <cstring>
#include <ifaddrs.h>
#include <map>
#include <mutex>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <vector>
namespace {
struct Nic { std::string name; u32 index, addr, mask, bcast, mtu, flags; u8 mac[6]; bool lo; };
std::vector<Nic> nics() {
    std::vector<Nic> v; ifaddrs *l = nullptr; if (getifaddrs(&l)) return v; const int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    for (ifaddrs *i = l; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP)) continue; Nic n{}; n.lo = i->ifa_flags & IFF_LOOPBACK; n.name = n.lo ? "lo0" : i->ifa_name; n.index = if_nametoindex(i->ifa_name);
        n.addr = ((sockaddr_in *)i->ifa_addr)->sin_addr.s_addr; n.mask = i->ifa_netmask ? ((sockaddr_in *)i->ifa_netmask)->sin_addr.s_addr : 0; n.bcast = n.lo ? 0 : n.addr | ~n.mask; n.flags = n.lo ? 0x8049 : 0x8863; ifreq q{}; strcpy(q.ifr_name, i->ifa_name); n.mtu = ioctl(s, SIOCGIFMTU, &q) ? 1500 : q.ifr_mtu;
        if (n.lo) n.mtu = 16384; else if (!ioctl(s, SIOCGIFHWADDR, &q)) memcpy(n.mac, q.ifr_hwaddr.sa_data, 6); v.push_back(n); }
    close(s); freeifaddrs(l); return v; }
struct Out { std::vector<u8> b; void u1(u8 v) { b.push_back(v); } void u2(u16 v) { add(&v, 2); } void u4(u32 v) { add(&v, 4); } void u8_(u64 v) { add(&v, 8); } void add(const void *p, size_t n) { b.insert(b.end(), (const u8 *)p, (const u8 *)p + n); }
    void sin(u32 a) { u1(16); u1(2); u2(0); u4(a); u8_(0); }
    void sdl(const Nic &n) { const size_t at = b.size(); const u8 nl = n.name.size(), al = n.lo ? 0 : 6; u1(0); u1(18); u2(n.index); u1(n.lo ? 24 : 6); u1(nl); u1(al); u1(0); add(n.name.data(), nl); add(n.mac, al); while (b.size() - at < 20) u1(0); b[at] = b.size() - at; while ((b.size() - at) & 3) u1(0); }
    void tlv(u8 t, const void *p, u32 n) { u1(t); u4(n); add(p, n); } void tlv4(u8 t, u32 v) { tlv(t, &v, 4); } };
void sin_at(u8 *p, u32 a) { memset(p, 0, 16); p[0] = 16; p[1] = 2; memcpy(p + 4, &a, 4); }
struct Client { std::vector<u8> asked; bool read = false; }; std::mutex g_mu; std::map<std::string, Client> g_clients; std::map<std::string, std::string> g_flows;       // a flow belongs to a client; the ninth byte of its number says that it is one

std::vector<u8> path_of(const std::string &id, const std::vector<u8> &q) {
    const auto all = nics(); const Nic *lo = nullptr, *net = nullptr; for (auto &n : all) if (n.lo) lo = &n; else net = &n;
    const Nic *use = net; bool listener = false; u32 to = 0; bool has4 = false, no = false; std::vector<std::string> not_these;
    for (size_t i = 0; i + 5 <= q.size();) { const u8 t = q[i]; u32 n; memcpy(&n, &q[i + 1], 4); if (n > q.size() - i - 5) break; const u8 *p = q.data() + i + 5; i += 5 + n;
        const u8 *sa = nullptr; if (t == 200 || t == 201) sa = n >= 16 ? p : nullptr; else if (t == 17) sa = n >= 20 ? p + 4 : nullptr;                  // remote endpoint, remote address
        if (t == 201 || t == 17) if (sa && sa[1] == 2) { memcpy(&to, sa + 4, 4); has4 = to != 0; if ((ntohl(to) >> 24) == 127) use = lo; } else if (sa && sa[1] == 30 && n >= 24) { static const u8 one[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}, map[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff}; if (!memcmp(sa + 8, one, 16)) use = lo; else if (memcmp(sa + 8, map, 12)) no = true; }   // there is no IPv6 beyond this phone
        if (t == 9 && n) { const std::string w((const char *)p, strnlen((const char *)p, n)); if (!w.empty()) { use = nullptr; for (auto &c : all) if (c.name == w) use = &c; if (!use) no = true; } }      // bound to an interface
        if (t == 100 && n) not_these.push_back(std::string((const char *)p, strnlen((const char *)p, n))); if (t == 101 && n && use && *p == (use->lo ? 1 : 2)) no = true; if (t == 111 && n && *p && *p != (use && use->lo ? 1 : 2)) no = true; if (t == 112 || t == 113) no = true;   // by kind; no network agents here
        if (t == 250 && n >= 4) { u32 f; memcpy(&f, p, 4); listener = f & 8; } }
    for (auto &w : not_these) if (use && use->name == w) no = true; if (no) use = nullptr;
    u32 fl = 0; if (listener || use) fl |= 0x20; if (use) fl |= 4; if (use && (use->lo || to == use->addr) && has4) fl |= 1 | 2; else if (use && has4 && !((to ^ use->addr) & use->mask)) fl |= 2;
    Out o; o.tlv4(7, fl); o.tlv(1, id.data(), 16); o.tlv4(2, 0); if (use) { o.tlv4(5, use->index); o.tlv4(10, use->mtu); if (has4 && !use->lo && !(fl & 2)) { u8 g[28]{}; sin_at(g, use->addr & use->mask | htonl(2)); o.tlv(212, g, 28); } const u32 w[2] = {1, use->index}; o.tlv(8, w, 8); }
    if (listener) for (auto &n : all) { u32 w[6] = {n.index, 1, 0, 0, 0, 0}; o.tlv(9, w, 24); }
    return o.b; }
}

// The routing sysctl {4, 17, 0, family, what, index}. Returns an Apple errno, or -1 when it is something else.
int route_sysctl(const int *m, u32 n, u64 old, u64 oldlen) {
    if (n < 6 || m[0] != 4 || m[1] != 17) return -1; const int what = m[4]; Out o; if (!oldlen) return 14;
    if (what == 3 || what == 6) for (auto &c : nics()) {
        if (m[5] && (u32)m[5] != c.index) continue; const size_t at = o.b.size(); const u8 type = c.lo ? 24 : 6; u32 zero[40]{};
        o.u2(0); o.u1(5); o.u1(what == 6 ? 0x12 : 0xe); o.u4(0x10); o.u4(c.flags); o.u2(c.index); o.u2(0); if (what == 6) { o.u4(0); o.u4(128); o.u4(0); o.u4(0); }
        o.u1(type); o.u1(0); o.u1(0); o.u1(c.lo ? 0 : 6); o.u1(c.lo ? 0 : 14); o.u1(0); o.u1(0); o.u1(0); o.u4(c.mtu); o.u4(0); if (what == 6) { o.u8_(c.lo ? 0 : 1000000000); o.add(zero, 11 * 8 + 16); } else { o.u4(c.lo ? 0 : 1000000000); o.add(zero, 13 * 4 + 24); }
        o.sdl(c); u16 len = o.b.size() - at; memcpy(&o.b[at], &len, 2);
        if (!m[3] || m[3] == 2) { const size_t a = o.b.size(); o.u2(0); o.u1(5); o.u1(0xc); o.u4(0xa4); o.u4(1); o.u2(c.index); o.u2(0); o.u4(0); o.sin(c.mask); o.sin(c.addr); o.sin(c.lo ? c.addr : c.bcast); len = o.b.size() - a; memcpy(&o.b[a], &len, 2); } }
    else if (g_trace) logf("  routing sysctl %d: answered with an empty list", what);
    u64 &room = *(u64 *)untag(oldlen); if (!old) { room = o.b.size() + (o.b.empty() ? 0 : 256); return 0; } if (room < o.b.size()) return 12; memcpy((void *)untag(old), o.b.data(), o.b.size()); room = o.b.size(); return 0; }

// Questions about interfaces on IP sockets. -1: not one of them.
int nic_ioctl(u32 q, u64 a) {
    if (((q >> 8) & 255) != 'i') return -1; const auto all = nics(); u8 *p = (u8 *)untag(a); const u32 k = q & 255;
    if (q == 0xc00c6924) { u32 &room = *(u32 *)p; u64 to; memcpy(&to, p + 4, 8); u32 at = 0; for (auto &n : all) { if (at + 32 > room) break; u8 *w = (u8 *)untag(to) + at; memset(w, 0, 32); strcpy((char *)w, n.name.c_str()); sin_at(w + 16, n.addr); at += 32; } room = at; return 0; }
    const std::string name((char *)p, strnlen((char *)p, 16)); const Nic *n = nullptr; for (auto &c : all) if (c.name == name) n = &c; if (!n) return 6; u32 *v = (u32 *)(p + 16);
    switch (k) {
    case 17: *(u16 *)v = n->flags; return 0; case 33: sin_at(p + 16, n->addr); return 0; case 35: if (n->lo) return 22; sin_at(p + 16, n->bcast); return 0; case 37: sin_at(p + 16, n->mask); return 0; case 51: v[0] = n->mtu; return 0; case 68: v[0] = v[1] = v[2] = n->mtu; return 0;
    case 23: case 53: case 91: case 142: case 157: case 160: case 170: case 172: case 137: case 192: memset(v, 0, 16); return 0; case 138: v[0] = n->lo ? -1 : 100; return 0;
    case 56: case 72: if (n->lo) return 102; else { u32 *w = v; const u32 room = w[4]; u64 l; memcpy(&l, w + 5, 8); w[0] = 0x20; w[1] = 0; w[2] = 3; w[3] = 0x100030; w[4] = 1; if (room && l) *(u32 *)untag(l) = 0x20; return 0; }                     // a wire that is plugged in
    case 158: memset(v, 0, 16); p[16] = 6; p[17] = 18; memcpy(p + 18, n->mac, 6); return 0; case 159: v[0] = n->lo ? 24 : 6; v[1] = n->lo ? 1 : 2; v[2] = 0; return 0; case 173: v[0] = n->lo ? 1 : 2; return 0;
    case 80: case 81: case 16: case 26: case 178: case 171: case 38: case 39: case 40: return 0;                // attach a protocol, up, address: all in place already
    } if (g_trace) logf("  interface question %u about %s: not answered", k, name.c_str()); return 102; }

bool necp_call(Thread &t, int nr, int &e, i64 &r) {
    if (nr == 501) { r = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK); if (r < 0) e = 24; return true; } if (nr != 502) return false;
    const u32 act = t.x(1), idlen = t.x(3); u8 *id = (u8 *)untag(t.x(2)), *buf = (u8 *)untag(t.x(4)); const u64 size = t.x(5);
    if (g_trace) logf("  network path request %u", act);
    switch (act) {
    case 1: { if (!id || idlen < 16 || !buf || size > 65536) { e = 22; return true; } std::string k(16, 0); (void)!getentropy(k.data(), 16); k[6] = (k[6] & 15) | 0x40; k[8] = (k[8] & 63) | 0x80; k[9] &= ~1; memcpy(id, k.data(), 16); std::lock_guard l(g_mu); g_clients[k] = {{buf, buf + size}}; return true; }
    case 2: case 19: case 17: case 18: case 3: case 4: case 16: case 26: { if (!id || idlen < 16) { e = 22; return true; } std::string k((char *)id, 16); std::lock_guard l(g_mu);
        if (act == 18) { if (!g_flows.erase(k)) e = 2; return true; } if (auto w = g_flows.find(k); w != g_flows.end()) k = w->second; auto i = g_clients.find(k); if (i == g_clients.end()) { e = 2; return true; }
        if (act == 17) { if (!buf || size < 36) { e = 22; return true; } u16 how; memcpy(&how, buf + 32, 2); if (how & 0x0d) { e = 2; return true; }                 // through a network agent or a channel in memory: there are none, sockets do the work
            std::string w(16, 0); (void)!getentropy(w.data(), 16); w[6] = (w[6] & 15) | 0x40; w[8] = (w[8] & 63) | 0x80; w[9] |= 1; g_flows[w] = k; memcpy(buf + 16, w.data(), 16); return true; }
        if (act == 2) { g_clients.erase(i); for (auto w = g_flows.begin(); w != g_flows.end();) w = w->second == k ? g_flows.erase(w) : std::next(w); } else if (act == 3) { if (size < i->second.asked.size()) e = 22; else { memcpy(buf, i->second.asked.data(), i->second.asked.size()); r = i->second.asked.size(); } }
        else if (act != 19) { if (act != 4 && i->second.read) return true; const auto o = path_of(k, i->second.asked); if (size < o.size()) { e = 22; return true; } memcpy(buf, o.data(), o.size()); r = o.size(); i->second.read = true; } return true; }
    case 9: { u32 want; if (!id || idlen != 4 || size < 116) { e = 22; return true; } memcpy(&want, id, 4); for (auto &n : nics()) if (n.index == want) { u8 d[116]{}; auto put = [&](int at, u32 v) { memcpy(d + at, &v, 4); }; strcpy((char *)d, n.name.c_str()); put(24, n.index); put(28, 1); put(32, n.lo ? 1 : 2); put(40, 0x80 | 0x200 | (n.lo ? 0 : 0x100 | 0x400 | 0x1000)); put(44, n.mtu); put(92, n.mask); put(96, n.bcast); memcpy(buf, d, 116); return true; } e = 2; return true; }
    case 11: if (buf && size <= 4096) memset(buf, 0, size); return true;                                   // nothing counted yet on this route
    case 10: case 14: return true; case 5: { std::lock_guard l(g_mu); if (size < 4 + 16 * g_clients.size()) { e = 22; return true; } u32 c = g_clients.size(); memcpy(buf, &c, 4); buf += 4; for (auto &[k, v] : g_clients) { memcpy(buf, k.data(), 16); buf += 16; } return true; }
    case 21: { u32 want; if (!id || idlen < 4 || !buf || size < 16) { e = 22; return true; } memcpy(&want, id, 4); for (auto &n : nics()) if (n.index == want) { sin_at(buf, n.addr); return true; } e = 2; return true; }
    } if (g_trace) logf("  network path request %u: not supported", act); e = act == 8 || act == 12 ? 2 : 45; return true; }
