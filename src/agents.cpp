// The kernel's "network agent" control: a program offers agents (a relay, a VPN) and leaves access tokens with each. Follows bsd/net/network_agent.c.
// No connection here ever goes through an agent, so tokens are only counted; none is used up and no event is sent.
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <sys/socket.h>
using u8 = uint8_t; using u32 = uint32_t; using u64 = uint64_t;
struct Offer { std::string head; u32 tokens = 0, low = 0; u64 uses = 0; };
struct Session { bool many = false; std::map<std::string, Offer> offers; };
static std::mutex g_mu; static std::map<u64, Session> g_sessions;                   // by the socket's cookie, which it keeps in every program
constexpr u32 kHead = 216, kMaxData = 4096, kMaxTokens = 256;                       // struct netagent: uuid, domain, type, description, flags, size of its data
int agent_option(int fd, bool set, u32 opt, u8 *p, u32 *len) {                      // answers a Darwin error number
    u64 id = 0; socklen_t k = sizeof id; if (getsockopt(fd, SOL_SOCKET, SO_COOKIE, &id, &k)) return 22;
    std::lock_guard g(g_mu); Session &s = g_sessions[id]; const u32 n = *len, at = s.many ? 16 : 0;
    auto find = [&]() -> Offer * { if (!s.many) return s.offers.empty() ? nullptr : &s.offers.begin()->second; auto i = s.offers.find(std::string((char *)p, 16)); return i == s.offers.end() ? nullptr : &i->second; };
    auto number = [&](auto &v) { if (!p || n != at + sizeof v) return 22; Offer *o = find(); if (!o) return 2; return 0; };
    if (set) switch (opt) {
        case 1: case 3: { u32 data; if (!p || n < kHead) return 22; memcpy(&data, p + 212, 4); if (data > kMaxData || n != kHead + data) return 22; const std::string uuid((char *)p, 16), head((char *)p, 80);
            if (opt == 1) { if (!s.many && !s.offers.empty()) return 22; if (s.offers.count(uuid)) return 17; s.offers[uuid].head = head; return 0; }
            auto i = s.many ? s.offers.find(uuid) : s.offers.begin(); if (i == s.offers.end()) return 2; return i->second.head == head ? 0 : 22; }
        case 2: if (s.many) { if (!p || n < 16) return 22; s.offers.erase(std::string((char *)p, 16)); } else s.offers.clear(); return 0;
        case 29: s.offers.clear(); return 0;
        case 28: if (!s.offers.empty()) return 17; s.many = true; return 0;
        case 21: { if (!p || n < at || n > at + kMaxData) return 22; Offer *o = find(); if (!o) return 2; if (o->tokens >= kMaxTokens) return 22; o->tokens++; return 0; }
        case 22: { if (s.many && (!p || n != 16)) return 22; Offer *o = find(); if (!o) return 2; o->tokens = 0; return 0; }
        case 24: { u32 v; if (const int e = number(v)) return e; memcpy(&find()->low, p + at, 4); return 0; }
        case 16: { u64 v; if (const int e = number(v)) return e; memcpy(&find()->uses, p + at, 8); return 0; }
        case 27: { if (s.many && (!p || n != 16)) return 22; return find() ? 0 : 2; }
        default: return 42; }
    switch (opt) {
        case 23: case 24: { u32 v; if (const int e = number(v)) return e; v = opt == 23 ? find()->tokens : find()->low; memcpy(p + at, &v, 4); return 0; }
        case 16: { u64 v; if (const int e = number(v)) return e; v = find()->uses; memcpy(p + at, &v, 8); return 0; }
        default: return 42; }
}
