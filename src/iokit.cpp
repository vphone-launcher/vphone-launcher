// IOKit: the registry of devices, answered from our own list (firmware/devices.txt) and the device tree of Apple's firmware (firmware/model.py), as one file per iOS version: devices.txt.
// The entries never change, so each process reads the file itself; only the handles (ports) are shared.
#include "iokit.h"
#include <algorithm>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <set>
#include <string_view>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
struct Hdr { u32 bits, size, remote, local, voucher; i32 id; };
using std::string; using std::string_view;

Val::Val() = default; Val::Val(const Val &) = default; Val::Val(Val &&) noexcept = default; Val::~Val() = default; Val &Val::operator=(const Val &) = default; Val &Val::operator=(Val &&) noexcept = default;
const Val *Val::get(string_view k) const { for (auto &[a, b] : v) if (a == k) return &b; return nullptr; }
bool same(const Val &a, const Val &b) {
    if (a.t != b.t) return false; if (a.t == 'N' || a.t == 'B') return a.n == b.n; if (a.t == 'S' || a.t == 'D') return a.s == b.s; if (a.v.size() != b.v.size()) return false;
    for (size_t i = 0; i < a.v.size(); i++) if (a.t == 'd') { const Val *o = b.get(a.v[i].first); if (!o || !same(a.v[i].second, *o)) return false; } else if (!same(a.v[i].second, b.v[i].second)) return false;
    return true;
}
struct Xml { string_view s; size_t p = 0; std::map<string, Val, std::less<>> ids; int depth = 0;
    static string text(string_view x) { string o; for (size_t i = 0; i < x.size(); i++) { if (x[i] == '&') { size_t e = x.find(';', i); string_view n = x.substr(i + 1, e == x.npos ? 0 : e - i - 1); if (n == "lt") o += '<'; else if (n == "gt") o += '>'; else if (n == "amp") o += '&'; else if (n == "quot") o += '"'; else if (n == "apos") o += '\''; else { o += '&'; continue; } i = e; } else o += x[i]; } return o; }
    static string bytes(string_view x, bool hex) { string o; u32 a = 0; int n = 0; for (char c : x) { int d; if (hex) { d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; if (d < 0) continue; a = a << 4 | d; if (++n == 2) { o += (char)a; a = 0; n = 0; } }
            else { d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1; if (d < 0) continue; a = a << 6 | d; n += 6; if (n >= 8) { n -= 8; o += (char)(a >> n); a &= (1u << n) - 1; } } } return o; }
    static string attr(string_view tag, string_view k) { size_t i = tag.find(string(" ") + string(k) + "=\""); if (i == tag.npos) return {}; i += k.size() + 3; return string(tag.substr(i, tag.find('"', i) - i)); }
    bool tag(string_view &name, string_view &all, bool &end, bool &empty) { for (;;) { size_t a = s.find('<', p); if (a == s.npos) return false; size_t b = s.find('>', a); if (b == s.npos) return false; p = b + 1; if (s[a + 1] == '!' || s[a + 1] == '?') continue; end = s[a + 1] == '/'; empty = s[b - 1] == '/'; all = s.substr(a, b - a); size_t c = a + 1 + end; name = s.substr(c, std::min(s.find_first_of(" />", c), b) - c); return true; } }
    string_view upto(string_view name) { size_t a = s.find(string("</") + string(name), p); if (a == s.npos) a = s.size(); string_view r = s.substr(p, a - p); p = std::min(s.size(), s.find('>', a)); if (p < s.size()) p++; return r; }
    bool value(Val &o) { string_view n, all; bool end, empty; return tag(n, all, end, empty) && !end && body(o, n, all, empty); }
    bool body(Val &o, string_view n, string_view all, bool empty) {
        if (++depth > 40) return false; struct D { int &d; ~D() { d--; } } leave{depth}; string ref = attr(all, "IDREF"); if (!ref.empty()) { auto i = ids.find(ref); if (i == ids.end()) return false; o = i->second; return true; }
        if (n == "plist") return value(o);
        if (n == "true" || n == "false") { o.t = 'B'; o.n = n == "true"; if (!empty) upto(n); }
        else if (n == "string") { o.t = 'S'; if (!empty) o.s = text(upto(n)); } else if (n == "data") { o.t = 'D'; if (!empty) o.s = bytes(upto(n), attr(all, "format") == "hex"); }
        else if (n == "integer") { o.t = 'N'; string z = attr(all, "size"); o.bits = z.empty() ? 64 : atoi(z.c_str()); if (!empty) o.n = strtoull(string(upto(n)).c_str(), nullptr, 0); if (o.bits < 64) o.n &= (1ull << o.bits) - 1; }
        else if (n == "dict" || n == "array" || n == "set") { o.t = n == "dict" ? 'd' : n == "array" ? 'a' : 's';
            for (; !empty;) { string_view m, al; bool e, em; if (!tag(m, al, e, em)) return false; if (e) break; string k; if (o.t == 'd') { string r = attr(al, "IDREF"); if (!r.empty()) k = ids[r].s; else { k = text(upto(m)); string id = attr(al, "ID"); if (!id.empty()) { Val q; q.t = 'S'; q.s = k; ids[id] = q; } } if (!tag(m, al, e, em) || e) return false; } o.v.emplace_back(std::move(k), Val{}); if (!body(o.v.back().second, m, al, em)) return false; } }
        else return false;
        string id = attr(all, "ID"); if (!id.empty()) ids[id] = o; return true; } };
static bool parse_bin(const u8 *b, size_t n, Val &out) {
    std::vector<Val> objs; size_t p = 4; bool bad = false; auto rd = [&]() -> u32 { if (p + 4 > n) { bad = true; return 0; } u32 v; memcpy(&v, b + p, 4); p += 4; return v; };
    auto go = [&](auto &self, Val &o, int depth) -> bool { const u32 k = rd(), c = k & 0xffffff; const bool last = k >> 31; if (bad || depth > 40) { bad = true; return true; } const u32 ty = k >> 24 & 0x7f; size_t slot = objs.size(); if (ty != 12) objs.emplace_back();
        auto take = [&](u32 len) { string s; if (p + len > n) bad = true; else s.assign((char *)b + p, len); p += (len + 3) & ~3u; return s; };
        switch (ty) { case 1: case 2: case 3: { o.t = ty == 1 ? 'd' : ty == 2 ? 'a' : 's'; if (c) for (;;) { string key; if (ty == 1) { Val q; self(self, q, depth + 1); key = q.s; } o.v.emplace_back(std::move(key), Val{}); if (self(self, o.v.back().second, depth + 1) || bad) break; } break; }
            case 4: { o.t = 'N'; o.bits = c; u64 lo = rd(), hi = rd(); o.n = lo | hi << 32; break; } case 8: case 9: o.t = 'S'; o.s = take(c); while (!o.s.empty() && !o.s.back()) o.s.pop_back(); break;
            case 10: o.t = 'D'; o.s = take(c); break; case 11: o.t = 'B'; o.n = c & 1; break; case 12: if (c < objs.size()) o = objs[c]; else bad = true; return last; default: bad = true; return true; }
        objs[slot] = o; return last; };
    go(go, out, 0); return !bad;
}
bool parse(const void *b, size_t n, Val &o) { if (n >= 4 && *(const u8 *)b == 0xd3 && !((const u8 *)b)[1]) return parse_bin((const u8 *)b, n, o); Xml x{string_view((const char *)b, strnlen((const char *)b, n))}; return x.value(o); }
static void put_bin(string &o, const Val &v, bool last) {
    auto w = [&](u32 x) { o.append((char *)&x, 4); }; auto raw = [&](u32 k, const string &s, bool nul) { u32 n = s.size() + nul; w(k | n | (last ? 1u << 31 : 0)); o += s; o.append(((n + 3) & ~3u) - s.size(), '\0'); }; const u32 e = last ? 1u << 31 : 0;
    switch (v.t) { case 'S': raw(9u << 24, v.s, false); break; case 'D': raw(10u << 24, v.s, false); break; case 'B': w(11u << 24 | v.n | e); break; case 'N': w(4u << 24 | v.bits | e); w(v.n); w(v.n >> 32); break;
        default: w((v.t == 'd' ? 1u : v.t == 'a' ? 2u : 3u) << 24 | v.v.size() | e); for (size_t i = 0; i < v.v.size(); i++) { if (v.t == 'd') { u32 n = v.v[i].first.size() + 1; w(8u << 24 | n); o += v.v[i].first; o.append(((n + 3) & ~3u) - n + 1, '\0'); } put_bin(o, v.v[i].second, i + 1 == v.v.size()); } }
}
string to_bin(const Val &v) { string o("\xd3\0\0\0", 4); put_bin(o, v, true); return o; }
static void put_xml(string &o, const Val &v) {
    auto esc = [&](const string &s) { for (char c : s) if (c == '<') o += "&lt;"; else if (c == '>') o += "&gt;"; else if (c == '&') o += "&amp;"; else o += c; }; char t[64];
    switch (v.t) { case 'S': o += "<string>"; esc(v.s); o += "</string>"; break; case 'B': o += v.n ? "<true/>" : "<false/>"; break; case 'N': snprintf(t, sizeof t, "<integer size=\"%u\">0x%lx</integer>", v.bits, v.n); o += t; break;
        case 'D': { static const char *A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"; o += "<data>"; for (size_t i = 0; i < v.s.size(); i += 3) { u32 x = 0, n = std::min<size_t>(3, v.s.size() - i); for (u32 k = 0; k < 3; k++) x = x << 8 | (k < n ? (u8)v.s[i + k] : 0); for (u32 k = 0; k < 4; k++) o += k <= n ? A[x >> (18 - 6 * k) & 63] : '='; } o += "</data>"; break; }
        default: { const char *n = v.t == 'd' ? "dict" : v.t == 'a' ? "array" : "set"; o += '<'; o += n; o += '>'; for (auto &[k, x] : v.v) { if (v.t == 'd') { o += "<key>"; esc(k); o += "</key>"; } put_xml(o, x); } o += "</"; o += n; o += '>'; } }
}

// ---- the registry --------------------------------------------------------------------------------------------------------
// One copy in the shared region for all programs; the texts point into its copy of the list. A node's unpacked properties are each program's own.
template <class V> struct Few { ShVec<std::pair<string_view, V>> v; const V *get(string_view k) const { for (auto &e : v) if (e.first == k) return &e.second; return nullptr; } V &at(string_view k) { for (auto &e : v) if (e.first == k) return e.second; return v.emplace_back(k, V()).second; } };
struct Node { u64 id = 0; string_view cls, name, loc; u64 state = 0; Few<ShVec<int>> up, down; Few<std::pair<string_view, string_view>> names; string_view raw;
    string_view nm(string_view pl) const { auto i = names.get(pl); return i ? i->first : name; } string_view lc(string_view pl) const { auto i = names.get(pl); return i ? i->second : loc; } };
struct Cls { string_view super, bundle; };
struct Devices { ShVec<Node> nodes; ShMap<string_view, Cls> cls; };
#define g_nodes (SH->devices->nodes)
#define g_cls (SH->devices->cls)
static std::unordered_map<int, Val> g_props; static std::recursive_mutex g_mu;
constexpr u32 kMaxNodes = 4096; static const char *const kPlanes[] = {"IOService", "IODeviceTree", "IOPower", "IOUSB", "IOAccessory", "IOPort"};
static void load() {
    if (__atomic_load_n(&SH->devices, __ATOMIC_ACQUIRE)) return; Locked lk; if (SH->devices) return; Devices *dv = sh_new<Devices>(); ShVec<Node> &nodes = dv->nodes; std::map<u64, int> byid;
    extern string g_devices; int d = open(g_devices.c_str(), O_RDONLY | O_CLOEXEC); struct stat st; char *m; if (d < 0 || fstat(d, &st) || !(m = (char *)sh_alloc(st.st_size + 1)) || pread(d, m, st.st_size, 0) != st.st_size) { logf("iosrun: no device list (%s)", g_devices.c_str()); if (d >= 0) close(d); nodes.emplace_back(); __atomic_store_n(&SH->devices, dv, __ATOMIC_RELEASE); return; }
    close(d); m[st.st_size] = 0; string_view s(m, st.st_size); size_t p = 0; std::vector<std::vector<std::pair<string_view, u64>>> ups; std::vector<string_view> c;
    auto cut = [&](string_view l) { c.clear(); size_t i = 0; for (;;) { size_t e = l.find('\t', i); c.push_back(l.substr(i, e == l.npos ? e : e - i)); if (e == l.npos) break; i = e + 1; } while (c.size() < 6) c.push_back({}); };
    while (p < s.size()) { size_t e = s.find('\n', p); if (e == s.npos) e = s.size(); string_view l = s.substr(p, e - p); if (l.size() < 2 || l[1] != '\t') { p = e + 1; continue; }
        if (l[0] == 'V') { size_t a = l.find('\t', 2), b = l.find('\t', a + 1); u64 n = strtoull(string(l.substr(a + 1, b - a - 1)).c_str(), nullptr, 10); size_t at = p + b + 1; if (!nodes.empty()) { string_view &r = nodes.back().raw; if (r.empty()) r = s.substr(p, 0); r = string_view(r.data(), s.data() + at + n - r.data()); } p = at + n + 1; continue; }
        cut(l); if (l[0] == 'E') { Node n; n.id = strtoull(string(c[1]).c_str(), nullptr, 10); n.cls = c[2]; n.name = c[3]; n.loc = c[4]; n.state = strtoull(string(c[5]).c_str(), nullptr, 10); byid[n.id] = nodes.size(); nodes.push_back(std::move(n)); ups.emplace_back(); }
        else if (l[0] == 'P') ups.back().emplace_back(c[1], strtoull(string(c[2]).c_str(), nullptr, 10)); else if (l[0] == 'N') nodes.back().names.at(c[1]) = {c[2], c[3]}; else if (l[0] == 'C') dv->cls[c[1]] = {c[2], c[3]}; p = e + 1; }
    for (size_t i = 0; i < ups.size(); i++) for (auto &[pl, id] : ups[i]) if (auto k = byid.find(id); k != byid.end()) { nodes[i].up.at(pl).push_back(k->second); nodes[k->second].down.at(pl).push_back(i); }
    // OpenGL asks the GPU for its driver: iOS's own that draws with Metal. Here and not in firmware's list, for the systems that are set up already
    for (Node &n : nodes) if (n.cls == "AppleParavirtGPU" && n.raw.find("IOGLESBundleName") == n.raw.npos) { string t(n.raw); if (!t.empty() && t.back() != '\n') t += '\n'; for (const char *k : {"IOGLESBundleName", "IOGLESMetalBundleName"}) t += string("V\t") + k + "\t37\t<string>AppleMetalGLRenderer</string>\n"; char *q = (char *)sh_alloc(t.size()); if (!q) break; memcpy(q, t.data(), t.size()); n.raw = string_view(q, t.size()); }
    __atomic_store_n(&SH->devices, dv, __ATOMIC_RELEASE);
}
// A node's properties stay text in the mapped file until they are asked for: all of them (props) or one (prop), so that a search does not unpack the whole list in every program.
template <class F> static void each_raw(string_view r, F f) { for (size_t p = 0; p < r.size();) { if (r[p] != 'V') { p = r.find('\n', p); if (p == r.npos) return; p++; continue; } const size_t a = r.find('\t', p + 2), b = r.find('\t', a + 1); const u64 n = strtoull(r.data() + a + 1, nullptr, 10); if (f(r.substr(p + 2, a - p - 2), r.substr(b + 1, n))) return; p = b + 1 + n + 1; } }
// IOSRUN_DEVLOG=FILE: what is really asked for, one line each (program, entry, property; * for all of them, @ for the entry itself), to keep firmware's list short.
static void asked(int i, string_view k) {
    static const int fd = getenv("IOSRUN_DEVLOG") ? open(getenv("IOSRUN_DEVLOG"), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644) : -1; if (fd < 0) return;
    static std::set<std::pair<int, string>> seen; if (!seen.emplace(i, string(k)).second) return; const string l = string(g_space->name) + "\t" + std::to_string(g_nodes[i].id) + "\t" + string(k) + "\n"; if (write(fd, l.data(), l.size()) < 0) {}
}
// The number by which iOS finds the settings of a model's own speakers: they are the only ones on its system disk. Without them its sound service does not finish starting.
static u32 acoustic() { static const u32 id = [] { const string d = system_dir() + "/sys/Library/Audio/Tunings"; u32 a = 0; if (DIR *l = opendir(d.c_str())) { while (const dirent *e = readdir(l)) if (!strncmp(e->d_name, "AID", 3)) a = atoi(e->d_name + 3); closedir(l); } return a; }(); return id; }
static bool unpack(const Node &n, string_view k, string_view r, Val &v) { Xml x{r}; if (x.value(v)) { if (k == "acoustic-id" && v.t == 'D' && acoustic()) { const u32 a = acoustic(); v.s.assign((const char *)&a, 4); } return true; } logf("iosrun: device property %.*s of %s not understood", (int)k.size(), k.data(), string(n.name).c_str()); return false; }
static Val &props(int i) { const Node &n = g_nodes[i]; auto [at, fresh] = g_props.try_emplace(i); Val &o = at->second; if (fresh) { o.t = 'd'; each_raw(n.raw, [&](string_view k, string_view r) { Val v; if (unpack(n, k, r, v)) o.v.emplace_back(string(k), std::move(v)); return false; }); } return o; }
static const Val *prop(int i, string_view k) {
    const Node &n = g_nodes[i]; if (auto a = g_props.find(i); a != g_props.end() && k != "IORegistryEntryPropertyKeys") { const Val *v = a->second.get(k); if (v) asked(i, k); return v; } static std::map<std::pair<int, string>, Val> found; auto f = found.find({i, string(k)}); if (f != found.end()) return &f->second;
    if (k == "IORegistryEntryPropertyKeys") { Val l; l.t = 'a'; each_raw(n.raw, [&](string_view name, string_view) { Val v; v.t = 'S'; v.s = string(name); l.v.emplace_back(string(), std::move(v)); return false; }); return &found.emplace(std::pair{i, string(k)}, std::move(l)).first->second; }      // the names of all, from the kernel itself: libMobileGestalt compares them with scrambled ones
    const Val *o = nullptr; each_raw(n.raw, [&](string_view name, string_view r) { if (name != k) return false; Val v; if (!unpack(n, name, r, v)) return false; asked(i, k); o = &found.emplace(std::pair{i, string(k)}, std::move(v)).first->second; return true; }); return o;
}
// What the phone is, from the registry: "iPhone19,4", "V68AP", and its screen.
const Model &model() {
    static const Model m = [] { load(); Locked l; Model m{"iPhone19,4", "V68AP", 1398, 2034}; for (int i = 0; i < (int)g_nodes.size(); i++) { const Node &n = g_nodes[i];
        if (n.cls == "IOPlatformExpertDevice") { m.board = string(n.name); if (const Val *v = prop(i, "model")) m.machine = v->s.c_str(); }
        else if (n.cls == "AppleParavirtDisplay") { if (const Val *v = prop(i, "DisplayWidth")) m.w = v->n; if (const Val *v = prop(i, "DisplayHeight")) m.h = v->n; } } return m; }(); return m;
}
static bool is_a(string_view c, string_view want) { for (int i = 0; i < 40; i++) { if (c == want) return true; auto k = g_cls.find(c); if (k == g_cls.end() || k->second.super == "-") return c != "OSObject" && want == "OSObject"; c = k->second.super; } return false; }
static const ShVec<int> &rel(const Few<ShVec<int>> &m, string_view pl) { static const ShVec<int> none; auto i = m.get(pl); return i ? *i : none; }
static void walk(int i, string_view pl, bool up, std::vector<int> &out, std::set<int> &seen) { for (int c : rel(up ? g_nodes[i].up : g_nodes[i].down, pl)) if (seen.insert(c).second) { out.push_back(c); walk(c, pl, up, out, seen); } }
static int from_path(string path) {
    size_t c = path.find(':'); if (c == path.npos) return -1; string pl = path.substr(0, c); path = path.substr(c + 1); int at = -1; if (!rel(g_nodes[0].down, pl).empty()) at = rel(g_nodes[0].down, pl)[0]; if (at < 0) return -1;
    if (path.empty() || path[0] != '/') { size_t e = path.find('/'); if (pl != "IODeviceTree") return -1; const string a = path.substr(0, e); for (int i : rel(g_nodes[at].down, pl)) if (g_nodes[i].nm(pl) == "aliases") if (const Val *v = prop(i, a)) { string t = v->s; while (!t.empty() && !t.back()) t.pop_back(); return from_path(pl + ":" + t + (e == path.npos ? "" : path.substr(e))); } return -1; }
    for (size_t p = 0; p < path.size();) { size_t b = path.find_first_not_of('/', p); if (b == path.npos) break; size_t e = path.find('/', b); if (e == path.npos) e = path.size(); int nx = -1; string k;
        for (;; e = path.find('/', e + 1)) { if (e == path.npos) e = path.size(); k = path.substr(b, e - b); for (int i : rel(g_nodes[at].down, pl)) { const Node &n = g_nodes[i]; const string_view l = n.lc(pl); if (k == n.nm(pl) || (!l.empty() && k == string(n.nm(pl)) + "@" + string(l))) { nx = i; break; } } if (nx >= 0 || e == path.size()) break; }   // names may hold a slash
        if (nx < 0) return -1; at = nx; p = e; }
    return at;
}
static string path_of(int i, const string &pl) { string o; std::vector<int> ch; for (int k = i, n = 0; k > 0 && n < 200; n++) { ch.push_back(k); auto &u = rel(g_nodes[k].up, pl); if (u.empty()) break; k = u[0]; } if (ch.empty() || rel(g_nodes[ch.back()].up, pl).empty()) return {}; for (size_t k = ch.size() - 1; k-- > 0;) { (o += "/") += g_nodes[ch[k]].nm(pl); const string_view l = g_nodes[ch[k]].lc(pl); if (!l.empty()) (o += "@") += l; } return pl + ":" + (o.empty() ? "/" : o); }
static bool names_match(int i, const Val &want) {   // a nub answers to its name, its model and what it is compatible with
    auto one = [&](const string &s) { const Node &n = g_nodes[i]; if (s == n.name || s == n.nm("IODeviceTree")) return true; for (const char *k : {"compatible", "device_type", "model", "name", "IOName"}) if (const Val *v = prop(i, k)) { string_view d(v->s); while (!d.empty()) { size_t e = d.find('\0'); if (d.substr(0, e) == s) return true; if (e == d.npos) break; d.remove_prefix(e + 1); } } return false; };
    if (want.t == 'S') return one(want.s); for (auto &[k, v] : want.v) if (v.t == 'S' && one(v.s)) return true; return false;
}
static bool matches(int i, const Val &t) {
    if (!is_a(g_nodes[i].cls, "IOService")) return false; auto has = [&](const Val &d) { for (auto &[k, v] : d.v) { const Val *p = prop(i, k); if (!p || !same(*p, v)) return false; } return true; };
    for (auto &[k, v] : t.v) {
        if (k == "IOProviderClass") { if (!is_a(g_nodes[i].cls, v.s)) return false; } else if (k == "IONameMatch") { if (!names_match(i, v)) return false; } else if (k == "IOLocationMatch") { if (g_nodes[i].loc != v.s) return false; }
        else if (k == "IOPropertyMatch") { bool ok = false; if (v.t == 'd') ok = has(v); else for (auto &[_, d] : v.v) ok = ok || has(d); if (!ok) return false; }
        else if (k == "IOPropertyExistsMatch") { bool ok = false; if (v.t == 'S') ok = prop(i, v.s); else for (auto &[_, d] : v.v) ok = ok || prop(i, d.s); if (!ok) return false; }
        else if (k == "IOPathMatch") { if (from_path(v.s) != i) return false; } else if (k == "IORegistryEntryID") { if (g_nodes[i].id != v.n) return false; }
        else if (k == "IOResourceMatch") { bool ok = false; if (v.t == 'S') ok = prop(i, v.s); else { ok = true; for (auto &[_, d] : v.v) ok = ok && prop(i, d.s); } if (!ok) return false; }
        else if (k == "IOParentMatch") { bool ok = false; std::vector<int> up; std::set<int> seen; walk(i, "IOService", true, up, seen); for (int u : up) if (matches(u, v)) { ok = true; break; } if (!ok) return false; }
        else if (k == "BSD Name" || k == "BSD Major" || k == "BSD Minor" || k == "BSD Unit") { const Val *p = prop(i, k); if (!p || !same(*p, v)) return false; }
        else if (k == "IOServiceNotificationUser" || k == "IOExclaveProxy" || k == "IOCompatibilityMatch") {}
        else if (k == "DeviceUsagePairs" || k == "DeviceUsagePage" || k == "DeviceUsage") {
            const Val *p = prop(i, "DeviceUsagePairs"); bool ok = false; auto pair = [&](const Val &w) { if (!p) return false; for (auto &[_, d] : p->v) { bool all = true; for (auto &[a, b] : w.v) if (a == "DeviceUsagePage" || a == "DeviceUsage") { const Val *q = d.get(a); all = all && q && same(*q, b); } if (all) return true; } return false; };
            if (k == "DeviceUsagePairs") { for (auto &[_, w] : v.v) ok = ok || pair(w); } else ok = pair(t); if (!ok) return false; }
        else { const Val *p = prop(i, k); const string_view c = g_nodes[i].cls; if (p ? !same(*p, v) : is_a(c, "IOHIDDevice") || is_a(c, "IOHIDEventService") || is_a(c, "IOMedia") || is_a(c, "IONetworkInterface")) return false; }
    } return true;
}
// Drivers that programs would talk to and that do not answer yet: found by nobody, as on hardware without them.
static bool absent(int i) { static const char *const L[] = {"AppleSEPManager", "AppleCredentialManager", "AppleSSE", "AppleEffaceableStorage", "AppleEffaceableNOR"}; for (const char *c : L) if (is_a(g_nodes[i].cls, c)) return true; return g_nodes[i].name == "sep"; }
static std::vector<int> find(const Val &t, bool one) { std::vector<int> o; if (t.t != 'd') return o; for (size_t i = 1; i < g_nodes.size(); i++) if ((g_nodes[i].state & 5) == 4 && matches(i, t) && !absent(i)) { o.push_back(i); if (one) break; } return o; }

// ---- handles -------------------------------------------------------------------------------------------------------------
// A handle's port: kobj = 1 + node for an entry (one port for all time), or kobj2 = an Obj.
void iokit_free(Port *p) { if (Obj *o = (Obj *)p->kobj2) { if (o->wake) drop_right(o->wake, MOVE_SEND); if (o->what == 4) surface_drop(o->id); if (o->what == 3 && !strcmp(o->cls, "HID")) hid_close(o); else if (o->what == 3 && o->v[7]) gpu_close(o); sh_delete(o); } }   // lock held
static Port *entry_port(int i) { if (i < 0 || i >= (int)kMaxNodes) return nullptr; asked(i, "@"); if (!SH->ioentries) { SH->ioentries = (Port **)sh_alloc(kMaxNodes * 8); memset(SH->ioentries, 0, kMaxNodes * 8); } Port *&p = SH->ioentries[i]; if (!p) p = port_new(K_IOOBJ, i + 1); return p; }
static u32 iterator(const std::vector<int> &l, u32 what, string_view pl, Port *wake) { Locked k; Obj *o = sh_new<Obj>(what); o->list.assign(l.begin(), l.end()); o->wake = wake; memcpy(o->plane, pl.data(), std::min<size_t>(31, pl.size())); Port *p = port_new(K_IOOBJ); p->kobj2 = (u64)o; u32 n = name_make_send(g_space, p); port_unref(p); return n; }

u32 iokit_rpc(Thread &t, u64 buf, Hdr *h, Port *dest) {
    std::lock_guard g(g_mu); load(); u8 *m = (u8 *)buf; const std::vector<u8> in(m, m + std::max<u32>(h->size, 40)); const bool cx = h->bits >> 31; u32 nd = cx ? *(u32 *)&in[24] : 0, at = 24;
    struct D { u32 type, size, name, disp; u64 addr; }; std::vector<D> ds; if (cx) { at = 28; for (u32 i = 0; i < nd && at + 12 <= in.size(); i++) { u8 ty = in[at + 11]; if (ty == 0) { ds.push_back({0, 0, *(u32 *)&in[at], in[at + 10], 0}); at += 12; } else { ds.push_back({ty, *(u32 *)&in[at + 12], 0, 0, *(u64 *)&in[at]}); at += 16; } } } at += 8;
    auto u = [&]() -> u32 { u32 v = 0; if (at + 4 <= in.size()) memcpy(&v, &in[at], 4); at += 4; return v; }; auto uu = [&]() -> u64 { u64 a = u(); return a | (u64)u() << 32; };
    auto blob = [&](u32 n) { string s; if (at + n <= in.size()) s.assign((char *)&in[at], n); at += (n + 3) & ~3u; return s; }; auto str = [&] { u(); string s = blob(u()); s.resize(strnlen(s.data(), s.size())); return s; };
    // replies
    u32 w = 24; auto p4 = [&](u32 v) { memcpy(m + w, &v, 4); w += 4; }; auto p8 = [&](u64 v) { memcpy(m + w, &v, 8); w += 8; }; auto ndr = [&] { p8(0x0000000100000000ull); };
    auto ret = [&](u32 kr) { w = 24; ndr(); p4(kr); return w; }; auto pblob = [&](const string &s) { p4(s.size()); memcpy(m + w, s.data(), s.size()); for (w += s.size(); w & 3;) m[w++] = 0; }; auto pstr = [&](string s) { p4(0); s += '\0'; pblob(s); };
    auto rstr = [&](const string &s, u32 cap = 127) { ret(0); pstr(s.substr(0, cap)); return w; };
    auto rport = [&](u32 name) { w = 24; p4(1); p4(name); p4(0); p4(17 << 16); return w | 1u << 31; }; auto rport2 = [&](u32 name, u32 kr) { rport(name); ndr(); p4(kr); return w | 1u << 31; };
    auto node_name = [&](int i) { Locked l; return name_make_send(g_space, entry_port(i)); };
    auto pool = [&](const string &s) { u64 a = 0; if (!s.empty()) { a = vm_alloc((s.size() + kPage - 1) & ~(kPage - 1)); memcpy((void *)a, s.data(), s.size()); } p8(a); p4(0x01000101); p4(s.size()); };   // an out-of-line descriptor the receiver frees
    auto rool = [&](const string &s) { w = 24; p4(1); pool(s); ndr(); p4(s.size()); return w | 1u << 31; };
    auto rbuf = [&](const string &s, u64 to, u64 cap) { w = 24; p4(1); const bool fits = to && s.size() <= cap; if (fits) memcpy((void *)untag(to), s.data(), s.size()); pool(fits ? string() : s); ndr(); p8(fits ? s.size() : 0); p4(fits ? 0 : s.size()); return w | 1u << 31; };
    auto wake = [&](u32 i) -> Port * { Locked l; Port *p = nullptr; if (i < ds.size() && ds[i].name) copyin(g_space, ds[i].name, ds[i].disp, &p); return p; }; auto ool = [&]() -> string { for (D &d : ds) if (d.type == 1 && d.addr) return string((char *)untag(d.addr), d.size); return {}; };
    const int N = dest->kind == K_IOOBJ && dest->kobj ? (int)dest->kobj - 1 : -1; Obj *O = dest->kind == K_IOOBJ ? (Obj *)dest->kobj2 : nullptr; const i32 id = h->id;
    auto say = [&](const string &q, const string &a) { if (g_trace) logf("  [%d] iokit %d %s(%s): %s", g_space->pid, id, N >= 0 ? (string(g_nodes[N].name) + " ").c_str() : "", q.substr(0, 500).c_str(), a.c_str()); };
    auto table = [&](const string &s) { Val v; if (!parse(s.data(), s.size(), v)) logf("iosrun: device match not understood: %s", s.substr(0, 200).c_str()); return v; };
    auto told = [&](const Val &v, const std::vector<int> &l) { if (g_trace) { string q; put_xml(q, v); say(q, l.empty() ? "none" : std::to_string(l.size()) + " x " + string(g_nodes[l[0]].name) + " <" + string(g_nodes[l[0]].cls) + ">"); } };
    auto search = [&](int i, const string &pl, const string &k, u32 opt) -> const Val * { if (const Val *v = prop(i, k)) return v; if (!(opt & 1) || pl.empty()) return nullptr; std::vector<int> l; std::set<int> seen; walk(i, pl, opt & 2, l, seen); for (int c : l) if (const Val *v = prop(c, k)) return v; return nullptr; };
    if (N >= (int)g_nodes.size()) return ret(kBadArg);
    if (N >= 0 || O || dest->kind == K_IOOBJ) {
        const string cls = N >= 0 ? string(g_nodes[N].cls) : O && O->what == 2 ? "IOServiceUserNotification" : "IOUserIterator";
        switch (id) { case 2800: return rstr(cls); case 2801: { string c = str(); bool y = is_a(cls, c); ret(0); p4(y); return w; } case 2830: ret(0); p4(8); return w; }
    }
    if (O && O->what == 3) { switch (id) {
        case 2865: case 2866: { Call c; if (id == 2866) { c.wake = wake(0); for (u32 k = u(); k && c.ref.size() < 8; k--) c.ref.push_back(uu()); } c.sel = u(); for (u32 k = u(); k && c.in.size() < 16; k--) c.in.push_back(uu()); c.sin = blob(u()); u64 oa = uu(), oz = uu(); if (oa) c.sin.assign((char *)untag(oa), oz); u32 ic = u(), sc = u(); u64 ro = uu(), rz = uu(); c.out.resize(std::min(sc, 16u)); c.cap = ro ? rz : ic;
            const size_t want = c.out.size(); u32 kr = !strcmp(O->cls, "IOSurfaceRoot") ? surface_call(O, c) : !strcmp(O->cls, "IOPMrootDomain") ? c.sel < 2 || c.sel == 3 || c.sel == 4 ? 0 : (u32)kUnsupported : !strcmp(O->cls, "AppleKeyStore") ? keystore_call(O, c) : !strcmp(O->cls, "AppleMobileFileIntegrity") ? c.sel != 6 ? (u32)kUnsupported : in_trust_cache((const u8 *)c.sin.data(), c.sin.size()) ? 0 : (u32)kNotFound : !strcmp(O->cls, "IONetworkStack") ? (logf("iosrun: %s: network stack call %#x not handled", g_space->name, c.sel), (u32)kUnsupported) : !strcmp(O->cls, "AppleParavirtGPU") ? gpu_call(O, c) : !strcmp(O->cls, "HID") ? hid_call(O, c) : display_call(O, c);   // power: nothing here ever sleeps, so there is nothing to allow or refuse
             if (c.out.size() > want) c.out.resize(want); if (c.sout.size() > c.cap && !kr) kr = kNoSpace; if (g_trace) { string q; for (u64 x : c.in) q += " " + std::to_string(x); string a; for (u64 x : c.out) a += " " + std::to_string(x); logf("  [%d] %s call %#x(%s; %zu bytes) = %#x,%s; %zu of %lu bytes", g_space->pid, O->cls, c.sel, q.c_str(), c.sin.size(), kr, a.c_str(), c.sout.size(), c.cap); }
            if (c.wake) { Locked l; drop_right(c.wake, MOVE_SEND); }
            if (kr) return ret(kr); ret(0); u64 big = 0; if (ro) { memcpy((void *)untag(ro), c.sout.data(), c.sout.size()); big = c.sout.size(); p4(0); } else pblob(c.sout); p4(c.out.size()); for (u64 x : c.out) p8(x); p8(big); return w; }
        case 2816: return ret(0); case 2817: return rport(node_name(O->node)); case 2818: case 2867: { Port *p = wake(0); u32 ty = u(); if (!strcmp(O->cls, "AppleParavirtGPU")) { gpu_port(O, id == 2867 ? uu() : u(), p); return ret(0); } Locked l; if (O->wake) drop_right(O->wake, MOVE_SEND); O->wake = p; O->v[0] = id == 2867 ? uu() : u(); O->v[1] = ty; if (g_trace) logf("  [%d] %s notification port, type %u", g_space->pid, O->cls, ty); return ret(0); }
        case 2863: { if (strcmp(O->cls, "HID") || u()) return ret(kUnsupported); Locked l; const u64 q = hid_queue(O); ret(0); p8(q); p8(kPage); return w; } case 2864: if (!strcmp(O->cls, "HID")) return ret(0); return ret(kUnsupported);
        case 2821: ret(0); p4(!strcmp(O->cls, "HID") || !strcmp(O->cls, "IONetworkStack") ? 0 : (u32)kUnsupported); if (!strcmp(O->cls, "IONetworkStack")) { Val v; string q = ool(); parse(q.data(), q.size(), v); q.clear(); put_xml(q, v); logf("iosrun: %s sets on the network stack: %s", g_space->name, q.substr(0, 300).c_str()); } return w; } /* configd names the network interfaces; ours have their names already */ if (g_trace) logf("  [%d] %s connection message %d: not handled", g_space->pid, O->cls, id); return ret(kUnsupported); }
    if (O) { switch (id) {
        case 2802: { Locked l; if (O->pos >= O->list.size()) { O->cur = -1; return ret(kNoDevice); } O->cur = O->list[O->pos++]; return rport(name_make_send(g_space, entry_port(O->cur))); }
        case 2803: { Locked l; if (!O->stack.empty()) { O->list = O->stack[0].first; O->stack.clear(); } O->pos = 0; return ret(0); } case 2834: ret(0); p4(1); return w;
        case 2807: { if (O->cur < 0) return ret(0); auto &d = rel(g_nodes[O->cur].down, O->plane); Locked l; O->stack.emplace_back(O->list, O->pos); O->list.assign(d.begin(), d.end()); O->pos = 0; return ret(0); }
        case 2808: { Locked l; if (O->stack.empty()) return ret(kNoDevice); O->list = O->stack.back().first; O->pos = O->stack.back().second; O->stack.pop_back(); return ret(0); } } return ret(kBadArg); }
    switch (id) {
    case 2877: ret(0); p8(20190926); return w;
    case 2827: return rport(node_name(0));
    case 2804: case 2881: case 2857: { Val v = table(id == 2804 ? str() : id == 2881 ? blob(u()) : ool()); auto l = find(v, false); told(v, l); u32 n = iterator(l, 1, "IOService", nullptr); return id == 2857 ? rport2(n, 0) : rport(n); }
    case 2873: case 2880: case 2874: { Val v = table(id == 2873 ? str() : id == 2880 ? blob(u()) : ool()); auto l = find(v, true); told(v, l); if (l.empty()) return id == 2874 ? rport2(0, kNotFound) : ret(kNotFound); return id == 2874 ? rport2(node_name(l[0]), 0) : rport(node_name(l[0])); }
    case 2849: case 2868: case 2883: case 2884: case 2859: case 2870: { string ty = str(); Val v = table(id == 2849 || id == 2868 ? str() : id >= 2883 ? blob(u()) : ool()); auto l = ty == "IOServiceTerminate" ? std::vector<int>() : find(v, false); told(v, l); u32 n = iterator(l, 2, "IOService", wake(id == 2859 || id == 2870 ? 1 : 0)); return id == 2859 || id == 2870 ? rport2(n, 0) : rport(n); }
    case 2850: case 2869: { string ty = str(); say(ty, "interest"); return rport(iterator({}, 2, "IOService", wake(0))); }
    case 2806: case 2833: { string pl = str(); u32 opt = u(); int r = id == 2806 ? 0 : N; if (r < 0) return ret(kBadArg); std::vector<int> l; if (opt & 1) { std::set<int> s; walk(r, pl, opt & 2, l, s); } else { auto &q = rel(opt & 2 ? g_nodes[r].up : g_nodes[r].down, pl); l.assign(q.begin(), q.end()); } return rport(iterator(l, 1, pl, nullptr)); }
    case 2809: case 2886: { string p; if (id == 2809) p = str(); else { p = str(); string o = ool(); if (!o.empty()) p = o.c_str(); } int i = from_path(p); if (i >= 0 && absent(i)) i = -1; say(p, i < 0 ? "none" : string(g_nodes[i].cls)); if (i < 0) return id == 2886 ? rport2(0, kNotFound) : rport(0); return id == 2886 ? rport2(node_name(i), 0) : rport(node_name(i)); }
    case 2887: { string n = str(); bool y = false; for (Node &x : g_nodes) if (auto i = x.names.get("IODeviceTree"); i && i->first == n) y = true; say(n, y ? "yes" : "no"); ret(0); p4(y); return w; }
    case 2860: case 2861: { auto i = g_cls.find(str()); if (i == g_cls.end()) return ret(kNotFound); const string s(id == 2860 ? i->second.super : i->second.bundle); if (s == "-") return ret(kNotFound); return rstr(s); }
    case 2839: ret(0); p4(1); return w; case 2836: case 2837: case 2840: case 2841: return ret(kUnsupported);
    }
    if (N >= 0) { Node &n = g_nodes[N]; switch (id) {
        case 2810: return rstr(string(n.name)); case 2843: { string pl = str(); return rstr(string(pl.empty() ? n.name : n.nm(pl))); } case 2854: { string pl = str(); const string l(pl.empty() ? n.loc : n.lc(pl)); return l.empty() ? ret(kNotFound) : rstr(l); }
        case 2871: ret(0); p8(n.id); return w; case 2829: { string pl = str(); ret(0); p4(n.up.get(pl) != nullptr); return w; } case 2831: ret(0); p4(0); return w; case 2832: case 2890: return ret(0); case 2856: ret(0); p8(n.state); p4(0); p8(0); return w;
        case 2813: case 2814: { string pl = str(); auto &q = rel(id == 2813 ? n.down : n.up, pl); return rport(iterator(std::vector<int>(q.begin(), q.end()), 1, pl, nullptr)); }
        case 2826: { string pl = str(), p = path_of(N, pl); return p.empty() ? ret(kBadArg) : rstr(p, 511); } case 2885: { string pl = str(), p = path_of(N, pl); if (p.empty()) return ret(kBadArg); w = 24; p4(1); pool({}); ndr(); pstr(p.substr(0, 4095)); p4(0); return w | 1u << 31; }
        case 2811: { string s; asked(N, "*"); put_xml(s, props(N)); s += '\0'; return rool(s); } case 2878: asked(N, "*"); return rool(to_bin(props(N))); case 2888: { u64 b = uu(), z = uu(); asked(N, "*"); say("all properties", ""); return rbuf(to_bin(props(N)), b, z); }
        case 2805: { string k = str(); const Val *v = prop(N, k); say(k, v ? "found" : "none"); if (!v) return ret(kNotFound); string s; put_xml(s, *v); s += '\0'; return rool(s); }
        case 2812: { string k = str(); u32 cap = u(); const Val *v = prop(N, k); say(k, v ? "found" : "none"); if (!v) return ret(kNoRes); string s = v->t == 'D' ? v->s : v->t == 'S' ? v->s + '\0' : v->t == 'B' ? string(v->n ? "Yes" : "No") + '\0' : v->t == 'N' ? string((char *)&v->n, std::min(8u, (v->bits + 7) / 8)) : string(); if (v->t != 'D' && s.empty()) return ret(kBadArg); if (s.size() > cap) return ret(0xe00002d0); ret(0); pblob(s); return w; }
        case 2855: case 2879: case 2889: { string pl = str(), k = str(); u32 opt = u(); u64 b = 0, z = 0; if (id == 2889) { b = uu(); z = uu(); } const Val *v = search(N, pl, k, opt); say(k, v ? "found" : "none"); if (!v) return ret(kNotFound); if (id == 2855) { string s; put_xml(s, *v); s += '\0'; return rool(s); } return id == 2889 ? rbuf(to_bin(*v), b, z) : rool(to_bin(*v)); }
        case 2844: case 2858: case 2882: { Val v = table(id == 2844 ? str() : id == 2882 ? blob(u()) : ool()); bool y = v.t == 'd' && matches(N, v); ret(0); if (id == 2858) p4(0); p4(y); return w; }
        case 2828: { Val v; string s = ool(); parse(s.data(), s.size(), v); if (g_trace) { string q; put_xml(q, v); say("set " + q, "refused"); } ret(0); p4(kUnsupported); return w; }
        case 2862: { u32 ty = u(); if (ty == 0x65737563) { const Val &q = props(N); auto num = [&](const char *k) { const Val *v = q.get(k); return v ? v->n : 0; }; const bool screen = num("DisplayIntegrated"); const u32 page = num("PrimaryUsagePage"); say("open events", "opened");   // an input device's events
                Locked l; Obj *o = sh_new<Obj>(3); o->node = N; o->type = ty; strcpy(o->cls, "HID"); hid_open(o, n.id, screen, page); Port *p = port_new(K_IOOBJ); p->kobj2 = (u64)o; u32 k = name_make_send(g_space, p); port_unref(p); return rport2(k, 0); }
            if (n.cls == "IOSurfaceRoot" || n.cls == "AppleParavirtDisplay" || n.cls == "IOPMrootDomain" || n.cls == "AppleKeyStore" || n.cls == "AppleMobileFileIntegrity" || n.cls == "IONetworkStack" || (n.cls == "AppleParavirtGPU" && gpu_ready())) { say("open type " + std::to_string(ty), "opened"); Locked l; Obj *o = sh_new<Obj>(3); o->node = N; o->type = ty; snprintf(o->cls, sizeof o->cls, "%s", string(n.cls).c_str()); Port *p = port_new(K_IOOBJ); p->kobj2 = (u64)o; u32 k = name_make_send(g_space, p); port_unref(p); return rport2(k, 0); }
            say("open type " + std::to_string(ty), "refused"); if (!g_trace) { logf("iosrun: %s wanted to open %s <%s> type %u", g_space->name, string(n.name).c_str(), string(n.cls).c_str(), ty); } return rport2(0, kUnsupported); }
        case 2875: ret(0); p8(0); return w; case 2876: return ret(kUnsupported); case 2842: return ret(0); } }
    if (g_trace) logf("  iokit message %d (%u bytes): not handled", id, h->size); return ret(id >= 2815 && id <= 2872 ? kBadArg : kUnsupported);
}
