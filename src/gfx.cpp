// The two drivers a picture needs: IOSurfaceRoot (pictures in memory that every process can share) and the display.
// Pixels live in the region all processes map at one address, so a surface has the same address everywhere.
// Layouts were read from Apple's libraries and checked against a real phone with tools/dispprobe.
#include <set>
#include <immintrin.h>
#include <csignal>
#include <thread>
#include <memory>
#include <condition_variable>
#include <deque>
#include "gpu.h"
#include "iokit.h"
#include "screen.h"
#include <algorithm>
#include <atomic>
#include <mutex>
#include <cmath>
#include <cstring>
#include <time.h>
using std::string;

struct PlaneRec { u64 w, h, _10, offset, bpr, size; u16 bpe; u8 ew, eh; u8 _34[0x98 - 0x34]; };                                    // 0x98 bytes each, at 0x88
struct SurfRec { u64 base, state, times; u32 id, _1c; u64 alloc, w, h, bpr, offset; u32 fmt, _4c; u64 size; u32 planes, _5c; u16 bpe; u8 ew, eh; u32 cache, _68, _6c, parent, slices; u64 trace, prot; PlaneRec p[20]; };
static_assert(sizeof(PlaneRec) == 0x98 && sizeof(SurfRec) == 0x88 + 20 * 0x98 && sizeof(SurfRec) == 0xc68);
struct SurfState { u64 regid; u32 _8, seed; u32 _10; u8 tiled, _15[3]; u32 use[2]; u32 valueseed, wired, _28; u8 casting, displayable, sysmem, dataprops, region, _31[3]; u8 attach[0x9c]; };       // 0xd0 bytes
static_assert(sizeof(SurfState) == 0xd0);
struct Surface { u32 refs = 0, writers = 0; void *raw = nullptr; SurfRec r{}; ShVec<u8> values; u32 detach[4]{}; };

static Surface *get(u64 id) { if (!SH->surfaces) return nullptr; auto i = SH->surfaces->find((u32)id); return i == SH->surfaces->end() ? nullptr : i->second; }
void gpu_forget(u32 surface);
static void track(Surface *s, bool on) { gpu_track(s->r.base, (s->r.alloc + kPage - 1) & ~(kPage - 1), on); }
void surface_track(u32 id) { if (Surface *s = get(id); s && !s->writers) track(s, true); }
static void unref(Surface *s, u32 n = 1) { if (s->refs > n) { s->refs -= n; return; } track(s, false); if (SH->gpu) gpu_forget(s->r.id); SH->surfaces->erase(s->r.id); sh_free(s->raw); sh_free((void *)s->r.state); sh_free((void *)s->r.times); sh_delete(s); }
std::string surface_report() {                                                 // for IOSRUN_IDLE: the pictures, and who holds most of them. Lock held
    if (!SH->surfaces) return ""; u64 all = 0; std::map<std::string, u64> by; char b[120]; for (auto &[id, s] : *SH->surfaces) all += s->r.alloc; for (auto &[pid, sp] : *SH->spaces) for (auto &[id, n] : sp->surfs) if (Surface *s = get(id)) by[std::string(sp->name) + (sp->dead ? "+" : "")] += s->r.alloc;
    std::vector<std::pair<u64, std::string>> v; for (auto &[n, z] : by) v.push_back({z, n}); std::sort(v.rbegin(), v.rend()); snprintf(b, sizeof b, "surfaces: %zu, %llu MB; held by", SH->surfaces->size(), (unsigned long long)all >> 20); std::string o = b;
    for (size_t i = 0; i < v.size() && i < 8; i++) { snprintf(b, sizeof b, " %s %llu", v[i].second.c_str(), (unsigned long long)v[i].first >> 20); o += b; } return o; }
void surface_drop(u32 id) { if (Surface *s = get(id)) unref(s); }
void surfaces_leave(Space *sp) { auto m = std::move(sp->surfs); sp->surfs.clear(); for (auto &[id, n] : m) if (Surface *s = get(id)) unref(s, n); }
bool surface_hold(u32 id) { Surface *s = get(id); if (s) s->refs++; return s; }
// A surface as the GPU library reads it (reims-vgpu iosurface/descriptor.rs, second form): 0x80 bytes, then 0x80 for each plane
bool surface_describe(u32 id, void *to, u64 *base, u64 *size) {
    Surface *s = get(id); if (!s) return false; const SurfRec &r = s->r; u8 *d = (u8 *)to; memset(d, 0, 0x400); if (r.planes > 7) return false; auto w32 = [](u8 *p, u32 at, u32 v) { memcpy(p + at, &v, 4); }; auto w64 = [](u8 *p, u32 at, u64 v) { memcpy(p + at, &v, 8); }; auto w16 = [](u8 *p, u32 at, u16 v) { memcpy(p + at, &v, 2); };
    *base = r.base; *size = (r.alloc + kPage - 1) & ~(kPage - 1); w32(d, 4, r.fmt); w64(d, 8, r.offset); w64(d, 0x18, *size); w64(d, 0x20, r.w); w64(d, 0x28, r.h); w64(d, 0x30, r.bpr); w16(d, 0x38, r.bpe); d[0x3c] = r.ew; d[0x3d] = r.eh; d[0x3e] = r.planes;
    for (u32 i = 0; i < r.planes; i++) { u8 *p = d + 0x80 * (i + 1); const PlaneRec &q = r.p[i]; w64(p, 8, q.offset); w64(p, 0x10, q.offset); w64(p, 0x18, std::min<u64>(q.size, r.alloc > q.offset ? r.alloc - q.offset : 0)); w64(p, 0x20, q.w); w64(p, 0x28, q.h); w64(p, 0x30, q.bpr); w16(p, 0x38, q.bpe); p[0x3a] = q.ew; p[0x3b] = q.eh; }
    return true; }
static void give(Surface *s, Call &k) { s->refs++; g_space->surfs[s->r.id]++; k.sout.assign((char *)&s->r, sizeof s->r); }

static u32 fourcc(const char *c) { return (u32)c[0] << 24 | (u32)c[1] << 16 | (u32)c[2] << 8 | (u32)c[3]; }
static u32 bytes_of(u32 f) { if (f == fourcc("RGhA")) return 8; if (f == fourcc("RGfA")) return 16; if (f == fourcc("L008") || f == fourcc("A008") || f == fourcc("420v") || f == fourcc("420f")) return 1; if (f == fourcc("L016") || f == fourcc("R565") || f == fourcc("565L") || f == fourcc("2C08") || f == fourcc("L00h")) return 2; if (f == fourcc("b64a") || f == fourcc("l64r") || f == fourcc("w40a")) return 8; return f == fourcc("BGRA") || f == fourcc("RGBA") || f == fourcc("l10r") || f == fourcc("w30r") || f == fourcc("L10r") || f == fourcc("R10k") ? 4 : 0; }
bool surface_picture(u32 id, Picture &p) { Surface *s = get(id); if (!s || !s->r.base || s->r.planes || s->r.offset || !(s->r.fmt == fourcc("RGhA") && s->r.bpe == 8 || s->r.fmt == fourcc("BGRA") && s->r.bpe == 4) || s->r.w * s->r.h < 1u << 20) return false; const SurfRec &r = s->r; p = {r.base, (r.alloc + 16383) & ~16383ull, r.bpr, (u32)r.w, (u32)r.h, r.bpe}; return true; }
static u32 create(const Val &d, u64 parent, Call &k) {
    auto num = [](const Val &v, const char *n, u64 def) -> u64 { const Val *x = v.get(n); if (!x || x->t != 'N') return def; if (x->bits != 63 && x->bits != 31) return x->n;
        double f; if (x->bits == 63) memcpy(&f, &x->n, 8); else { float g; memcpy(&g, &x->n, 4); f = g; } return f >= 0 && f < 1e15 ? (u64)f : ~0ull; };      // one with a fraction has an odd length (Flutter's sizes)
    SurfRec r{}; auto up = [](u64 v, u64 a) { return (v + a - 1) & ~(a - 1); };
    u64 need = 0; auto refuse = [&](const char *why) { if (static std::atomic<int> n{0}; n++ < 5) { logf("iosrun: %s: a surface is refused, %s: %lu x %lu, format %#x, row %lu, element %lu bytes for %lu x %lu, size %lu of %lu, offset %lu", g_space->name, why, (u64)r.w, (u64)r.h, (u32)r.fmt, (u64)r.bpr, (u64)r.bpe, (u64)r.ew, (u64)r.eh, (u64)r.alloc, need, (u64)r.offset);
        for (u32 i = 0; i < r.planes && i < 20; i++) { const PlaneRec &p = r.p[i]; logf("iosrun:   plane %u: %lu x %lu, row %lu, element %lu bytes for %lu x %lu, size %lu at %lu", i, (u64)p.w, (u64)p.h, (u64)p.bpr, (u64)p.bpe, (u64)p.ew, (u64)p.eh, (u64)p.size, (u64)p.offset); } } return kBadArg; };
    r.w = num(d, "IOSurfaceWidth", 0); r.h = num(d, "IOSurfaceHeight", 0); r.fmt = num(d, "IOSurfacePixelFormat", 0); r.ew = num(d, "IOSurfaceElementWidth", 1); r.eh = num(d, "IOSurfaceElementHeight", 1);
    r.bpe = num(d, "IOSurfaceBytesPerElement", 0); if (!r.bpe) r.bpe = bytes_of(r.fmt) ? bytes_of(r.fmt) : 1; r.cache = num(d, "IOSurfaceCacheMode", 0); r.parent = parent; r.offset = num(d, "IOSurfaceOffset", 0); r.prot = num(d, "IOSurfaceProtectionOptions", 0); if (!r.ew) r.ew = 1; if (!r.eh) r.eh = 1;
    if (r.w > 0x7fff * 16 || r.h > 0x7fff * 16) return refuse("too large"); const u64 least = (r.w + r.ew - 1) / r.ew * r.bpe; r.bpr = num(d, "IOSurfaceBytesPerRow", 0); if (r.bpr && r.bpr < least) return refuse("rows too short"); if (!r.bpr) r.bpr = up(least, 64);
    need = r.offset + r.bpr * ((r.h + r.eh - 1) / r.eh); const Val *pi = d.get("IOSurfacePlaneInfo");
    if (pi && pi->list() && !pi->v.empty()) { if (pi->v.size() > 20) return kBadArg; need = r.offset; r.planes = pi->v.size(); for (u32 i = 0; i < r.planes; i++) { const Val &q = pi->v[i].second; PlaneRec &p = r.p[i]; p.w = num(q, "IOSurfacePlaneWidth", r.w); p.h = num(q, "IOSurfacePlaneHeight", r.h); p.bpe = num(q, "IOSurfacePlaneBytesPerElement", 1); p.ew = std::max<u64>(1, num(q, "IOSurfacePlaneElementWidth", 1)); p.eh = std::max<u64>(1, num(q, "IOSurfacePlaneElementHeight", 1));
        p.bpr = num(q, "IOSurfacePlaneBytesPerRow", 0); if (!p.bpr) p.bpr = up((p.w + p.ew - 1) / p.ew * p.bpe, 64); p.size = num(q, "IOSurfacePlaneSize", p.bpr * ((p.h + p.eh - 1) / p.eh)); p.offset = num(q, "IOSurfacePlaneOffset", up(need, 64)); need = std::max(need, p.offset + p.size); }
        if (!d.get("IOSurfaceBytesPerRow")) r.bpr = r.p[0].bpr; }
    r.alloc = num(d, "IOSurfaceAllocSize", 0); if (!r.alloc) r.alloc = std::max<u64>(need, 1); for (u32 i = 0; i < r.planes; i++) { if (!i) need = r.offset; const PlaneRec &p = r.p[i]; need = std::max<u64>(need, p.offset + p.bpr * ((p.h + p.eh - 1) / p.eh)); }      // what is seen has to fit; a plane's size may count a border around it, in which its offset lies (the HEVC decoder)
    if (r.alloc < need || r.alloc > 1ull << 31) return refuse("wrong size"); r.size = r.alloc;
    Locked l; if (!SH->surfaces) SH->surfaces = sh_new<ShMap<u32, Surface *>>(); const u64 room = up(r.alloc, kPage); void *raw = sh_alloc(room + kPage, true); if (!raw) return kNoMem; u8 *px = (u8 *)up((u64)raw, kPage); memset(px, 0, room);
    Surface *s = sh_new<Surface>(); s->raw = raw; r.id = ++SH->lastsurface; r.trace = 0x0100000000000000ull | (r.id + 1); r.base = (u64)px; SurfState *st = (SurfState *)sh_alloc(sizeof *st); memset(st, 0, sizeof *st); st->valueseed = 1; st->_28 = 0x1000; st->casting = 1; st->sysmem = 1; r.state = (u64)st; r.times = (u64)sh_alloc(0x40); memset((void *)r.times, 0, 0x40); s->r = r; (*SH->surfaces)[r.id] = s;
    Val init; init.t = 'd'; if (const Val *cs = d.get("IOSurfaceColorSpace")) init.v.push_back({"IOSurfaceColorSpace", *cs}); if (const Val *nm = d.get("IOSurfaceName")) init.v.push_back({"IOSurfaceName", *nm}); if (!init.v.empty()) { string b = to_bin(init); s->values.assign(b.begin(), b.end()); }
    give(s, k); return 0;
}

static u32 word(const string &s, u32 at) { u32 v = 0; if (at + 4 <= s.size()) memcpy(&v, s.data() + at, 4); return v; }
static Val values(Surface *s) { Val v; if (s->values.empty() || !parse(s->values.data(), s->values.size(), v)) { v = {}; v.t = 'd'; } return v; }
static void store(Surface *s, const Val &v) { string b = to_bin(v); s->values.assign(b.begin(), b.end()); SurfState *st = (SurfState *)s->r.state; st->valueseed += 2; while (st->_28 < b.size() + 12) st->_28 *= 2; }

u32 surface_call(Obj *, Call &k) {
    const u32 sel = k.sel; auto arg = [&](u32 i) { return i < k.in.size() ? k.in[i] : 0; }; auto out32 = [&](u32 v) { k.sout.assign((char *)&v, 4); };
    switch (sel) {
    case 0: { Val d; if (!parse(k.sin.data(), k.sin.size(), d) || d.t != 'd') return kBadArg; if (g_trace) logf("  surface %lu x %lu, format %lx, %zu properties", d.get("IOSurfaceWidth") ? d.get("IOSurfaceWidth")->n : 0, d.get("IOSurfaceHeight") ? d.get("IOSurfaceHeight")->n : 0, d.get("IOSurfacePixelFormat") ? d.get("IOSurfacePixelFormat")->n : 0, d.v.size()); return create(d, arg(0), k); }
    case 4: { Locked l; Surface *s = get(arg(0)); if (!s) return kNotFound; give(s, k); return 0; }
    case 13: { static const u32 v[10] = {0x3f, 0x3f, 0x7fff, 0, 0x4000, 0, 0x4000, 0, 0x10000, 0}; k.sout.assign((char *)v, 40); return 0; }                 // limits
    case 9: { Locked l; Surface *s = get(word(k.sin, 0)); Val v; if (!s) return kNotFound; if (k.sin.size() < 16 || !parse(k.sin.data() + 12, k.sin.size() - 12, v) || !v.list() || v.v.empty()) return kBadArg; Val all = values(s);
        auto put = [&](const string &n, const Val &x) { for (auto &[a, b] : all.v) if (a == n) { b = x; return; } all.v.push_back({n, x}); }; if (v.v.size() > 1 && v.v[1].second.t == 'S') put(v.v[1].second.s, v.v[0].second); else for (auto &[a, b] : v.v[0].second.v) put(a, b);
        store(s, all); out32(((SurfState *)s->r.state)->valueseed); return 0; }
    case 10: { Locked l; Surface *s = get(word(k.sin, 0)); if (!s) return kNotFound; string key = k.sin.size() > 12 ? string(k.sin.c_str() + 12) : string(); Val all = values(s); u32 h[3] = {s->r.id, ((SurfState *)s->r.state)->valueseed, 0}; const Val *x = key.empty() ? all.v.empty() ? nullptr : &all : all.get(key); if (!x) return 0; k.sout.assign((char *)h, 12); k.sout += to_bin(*x); return 0; }
    case 11: { Locked l; Surface *s = get(word(k.sin, 0)); if (!s) return kNotFound; string key = k.sin.size() > 12 ? string(k.sin.c_str() + 12) : string(); Val all = values(s); if (key.empty()) all.v.clear(); else std::erase_if(all.v, [&](const Item &i) { return i.first == key; }); store(s, all); out32(((SurfState *)s->r.state)->valueseed); return 0; }
    case 0x1b: { Locked l; Surface *s = get(word(k.sin, 0x98)); if (!s) return kNotFound; SurfState *st = (SurfState *)s->r.state; memcpy(st->attach, k.sin.data(), std::min<u64>({k.sin.size(), word(k.sin, 0x88), sizeof st->attach})); return 0; }
    case 0x22: { Locked l; Port *p = lookup(g_space, arg(0), T_SEND); if (!p || p->kind != K_IOOBJ || !p->kobj2 || ((Obj *)p->kobj2)->what != 4) return kBadArg; Surface *s = get(((Obj *)p->kobj2)->id); if (!s) return kNotFound; give(s, k); return 0; }
    case 0x23: { Locked l; Surface *s = get(arg(0)); if (!s || k.out.empty()) return kNotFound; s->refs++; Obj *o = sh_new<Obj>(4); o->id = s->r.id; Port *p = port_new(K_IOOBJ); p->kobj2 = (u64)o; k.out = {name_make_send(g_space, p)}; port_unref(p); return 0; }
    case 0x14: for (u64 &x : k.out) x = 0; return 0;                                                                                                       // purgeable: it was not
    case 0x3a: k.out = {0, 0, 0}; return 0;                                                       // a picture's list of transactions: always empty
    case 0x19: k.out = {0}; return 0; case 0x33: case 0x1a: return kNotFound;
    case 0x18: { Locked l; Surface *s = get(word(k.sin, 0)); if (!s) return kNotFound; return 0; }
    case 5: case 0xc: case 0x12: case 0x13: case 0x15: case 0x16: case 0x1f: case 0x21: case 0x2b: case 0x2c: case 0x32: case 0x34: case 0x36: case 0x11: return 0;
    }
    logf("iosrun: %s: surface call %#x not handled (%zu numbers, %zu bytes)", g_space->name, sel, k.in.size(), k.sin.size()); return kUnsupported;
}
u32 surface_trap(u32 i, u64 a, u64 b, u64 c, u64 d) {
    if ((i == 2 || i == 3) && !(b & 1)) { Locked l; if (Surface *s = get(a)) { if (i == 2) s->writers++; else if (s->writers) s->writers--; track(s, !s->writers); } }
    if (i == 2) gpu_show(a); else if (i == 3 && !(b & 1)) gpu_changed(a);                         // lock, unlock
    Locked l; Surface *s = i < 6 || i == 8 || i == 9 ? get(a) : nullptr; SurfState *st = s ? (SurfState *)s->r.state : nullptr; if (i < 6 && !s) return kNotFound;
    switch (i) { case 0: st->use[b != 0]++; return 0; case 1: if (st->use[b != 0]) st->use[b != 0]--; return 0;
    case 2: *(u32 *)untag(c) = st->seed; return 0; case 3: if (!(b & 1)) st->seed++; if (c) *(u32 *)untag(c) = st->seed; return 0;
    case 4: return 0; case 5: { auto n = g_space->surfs.find(s->r.id); if (n == g_space->surfs.end()) return kNotFound; if (!--n->second) g_space->surfs.erase(n); unref(s); return 0; } case 8: case 9: return 0; }
    logf("iosrun: %s: surface trap %u not handled", g_space->name, i); return kUnsupported;
}

// ---- the display -----------------------------------------------------------------------------------------------------------
// A row of 16-bit floats (red, green, blue, alpha; the display's values already) as the window's pixels, four at a time.
__attribute__((target("avx2,f16c"))) static void row_half(u32 *o, const u8 *in, u32 n) {
    const __m256 lo = _mm256_setzero_ps(), hi = _mm256_set1_ps(1), k = _mm256_set1_ps(255), r = _mm256_set1_ps(.5f); const __m128i order = _mm_setr_epi8(2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15), full = _mm_set1_epi32(0xff000000);
    auto two = [&](const u8 *p) __attribute__((target("avx2,f16c"))) { return _mm256_cvttps_epi32(_mm256_add_ps(_mm256_mul_ps(_mm256_max_ps(_mm256_min_ps(_mm256_cvtph_ps(_mm_loadu_si128((const __m128i *)p)), hi), lo), k), r)); };
    auto four = [&](const u8 *p) __attribute__((target("avx2,f16c"))) { const __m256i a = two(p), b = two(p + 16); const __m128i x = _mm_packus_epi32(_mm256_castsi256_si128(a), _mm256_extracti128_si256(a, 1)), y = _mm_packus_epi32(_mm256_castsi256_si128(b), _mm256_extracti128_si256(b, 1)); return _mm_or_si128(_mm_shuffle_epi8(_mm_packus_epi16(x, y), order), full); };
    u32 i = 0; for (; i + 4 <= n; i += 4) _mm_storeu_si128((__m128i *)(o + i), four(in + i * 8ul)); if (i < n) { u8 p[32]{}; u32 q[4]; memcpy(p, in + i * 8ul, (n - i) * 8); _mm_storeu_si128((__m128i *)q, four(p)); memcpy(o + i, q, (n - i) * 4); }
}
static void blend(Screen *sc, u8 *to, const SurfRec &r, const u32 *src, const u32 *dst, bool first) {                                                          // one layer, nearest pixel
    const u32 f = r.fmt; if (!r.base || !src[2] || !src[3] || !dst[2] || !dst[3]) return; const u8 *b = (u8 *)r.base + r.offset; const bool copy = f == fourcc("BGRA") && src[2] == dst[2] && src[3] == dst[3];
    for (u32 y = 0; y < dst[3] && dst[1] + y < sc->h; y++) { const u64 sy = src[1] + (u64)y * src[3] / dst[3]; if (sy >= r.h) break; const u8 *row = b + sy * r.bpr; u32 *o = (u32 *)(to + (u64)(dst[1] + y) * sc->stride) + dst[0]; const u32 n = dst[0] < sc->w ? std::min(dst[2], sc->w - dst[0]) : 0;
        if (copy && first) { memcpy(o, row + src[0] * 4ul, std::min<u64>(n, r.w - std::min<u64>(r.w, src[0])) * 4); continue; }
        if (static const bool can = __builtin_cpu_supports("avx2") && __builtin_cpu_supports("f16c"); can && r.bpe == 8 && src[2] == dst[2]) { row_half(o, row + src[0] * 8ul, std::min<u64>(n, r.w - std::min<u64>(r.w, src[0]))); continue; }
        for (u32 x = 0; x < n; x++) { const u64 sx = src[0] + (u64)x * src[2] / dst[2]; if (sx >= r.w) break; u32 c, a = 255, R, G, B;
            if (r.bpe == 8) {   // the values are the display's already, not linear light
                const u16 *h = (u16 *)(row + sx * 8); auto half = [](u16 v) { int e = v >> 10 & 31; float m = v & 1023; float q = e ? std::ldexp(1 + m / 1024, e - 15) : std::ldexp(m, -24); if (v >> 15) q = 0; return (u32)(std::clamp(q, 0.f, 1.f) * 255 + .5f); }; R = half(h[0]); G = half(h[1]); B = half(h[2]); }
            else { memcpy(&c, row + sx * 4, 4); if (f == fourcc("b3a8")) { auto wide = [](u32 v) { return (u32)std::clamp(((int)(v & 1023) - 384) / 2, 0, 255); }; R = wide(c >> 20); G = wide(c >> 10); B = wide(c); }   // wide range: 384 is black, 894 white
                else if (f == fourcc("l10r") || f == fourcc("L10r")) { R = c >> 22 & 255; G = c >> 12 & 255; B = c >> 2 & 255; } else if (f == fourcc("RGBA")) { R = c & 255; G = c >> 8 & 255; B = c >> 16 & 255; a = c >> 24; } else { B = c & 255; G = c >> 8 & 255; R = c >> 16 & 255; a = c >> 24; } }
            if (!first && a < 255) { const u32 u = o[x], k = 255 - a; R = std::min(255u, R + (u >> 16 & 255) * k / 255); G = std::min(255u, G + (u >> 8 & 255) * k / 255); B = std::min(255u, B + (u & 255) * k / 255); } o[x] = 0xff000000 | R << 16 | G << 8 | B; } }
}
static Screen *screen() { if (!SH->screen) { Screen *s = (Screen *)sh_alloc(sizeof(Screen)); memset(s, 0, sizeof *s); s->magic = kScreenMagic; s->w = model().w; s->h = model().h; s->stride = s->w * 4; for (u64 &p : s->px) p = (u64)sh_alloc((u64)s->stride * s->h); SH->screen = s; } return SH->screen; }
// A turned iPhone or iPad: iOS draws the wide picture as it is to be seen (see `wide` in gpu.cpp), and it is laid on its side here, its top at the display's left. Eight rows at a time, which
// is what the processor's caches like.
static void lay(Screen *sc, u8 *to, const u8 *from) {
    const u32 W = sc->h, H = sc->w; for (u32 y = 0; y < H; y += 8) { const u32 n = std::min(8u, H - y); const u32 *r[8]; for (u32 i = 0; i < n; i++) r[i] = (const u32 *)(from + (u64)(y + i) * W * 4);
        for (u32 x = 0; x < W; x++) { u32 *o = (u32 *)(to + (u64)(W - 1 - x) * sc->stride) + y; if (n == 8) { const u32 v[8] = {r[0][x], r[1][x], r[2][x], r[3][x], r[4][x], r[5][x], r[6][x], r[7][x]}; memcpy(o, v, 32); } else for (u32 i = 0; i < n; i++) o[i] = r[i][x]; } }
}
struct Swap { string in; Surface *ly[4]{}; u32 stamp[4]{}; u64 wide[4]{}, bpr[4]{}; };
static void show(Screen *sc, const Swap &w) {                                               // fetches the picture from the GPU and puts it on the screen; takes w's holds
    const string &in = w.in; Surface *const *ly = w.ly;
    static const bool fps = getenv("IOSRUN_FPS"); auto us = [] { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000ull + t.tv_nsec / 1000; }; const u64 t0 = us();
    for (int i = 0; i < 4; i++) gpu_wait(w.stamp[i]);
    const u64 t1 = us();
    const u32 slot = (sc->slot + 1) % 3; u8 *to = (u8 *)sc->px[slot]; bool first = true;
    for (int i = 0; i < 4; i++) if (ly[i]) { const SurfRec &r = ly[i]->r; const u32 f = r.fmt; static std::set<u32> seen; if (seen.insert(f).second) logf("iosrun: the display shows a layer of format %.4s (%#x), %lux%lu, %lu bytes each, rows of %lu, at %lu of %lu", (char *)&f, f, (u64)r.w, (u64)r.h, (u64)r.bpe, (u64)r.bpr, (u64)r.offset, (u64)r.size); }
    if (w.wide[0] || w.wide[1] || w.wide[2] || w.wide[3]) {
        static std::vector<u8> v; Screen side = *sc; side.w = sc->h; side.h = sc->w; side.stride = side.w * 4; v.resize((u64)side.stride * side.h); const u32 all[4] = {0, 0, side.w, side.h};
        for (int i = 0; i < 4; i++) if (ly[i] && w.wide[i]) { SurfRec r = ly[i]->r; std::swap(r.w, r.h); r.base = w.wide[i]; r.offset = 0; r.bpr = w.bpr[i]; blend(&side, v.data(), r, all, all, first); first = false; } lay(sc, to, v.data()); }
    else for (int i = 0; i < 4; i++) { if (!ly[i]) continue; u32 a[4], b[4]; memcpy(a, in.data() + 0xac + 16 * i, 16); memcpy(b, in.data() + 0x10c + 16 * i, 16); if (first && (b[0] || b[1] || b[2] < sc->w || b[3] < sc->h)) memset(to, 0, (u64)sc->stride * sc->h); blend(sc, to, ly[i]->r, a, b, first); first = false; }
    sc->off = first;   // nothing to show: iOS turned the display off, and the window keeps the last picture
    if (fps) { static u64 last; const u64 t2 = us(); string q; for (int i = 0; i < 4; i++) if (Surface *x = ly[i]) { char h[64]; snprintf(h, sizeof h, " %.4s %ux%u", (char *)&x->r.fmt, x->r.w, x->r.h); q += h; } logf("iosrun: fps: %5.1f ms since the last, fetch %.1f, compose %.1f:%s", (t0 - last) / 1e3, (t1 - t0) / 1e3, (t2 - t1) / 1e3, q.c_str()); last = t0; }
    if (static const bool say = getenv("IOSRUN_FRAMES"); say) { string q; for (int i = 0; i < 4; i++) if (ly[i]) { char h[160]; u64 lit = 0; const SurfRec &r = ly[i]->r; const u8 *px = (u8 *)r.base + r.offset; if (r.base) for (u32 y = 0; y < r.h; y += 16) for (u32 x = 0; x < r.w; x += 16) { u32 v; memcpy(&v, px + (u64)y * r.bpr + x * r.bpe, 4); lit += (v & 0xffffff) != 0; } snprintf(h, sizeof h, " [%u %.4s %ux%u lit %lu]", r.id, (char *)&r.fmt, r.w, r.h, lit); q += h; } logf("iosrun: frame %u:%s", word(in, 0x98), q.c_str()); }
    if (static const char *raw = getenv("IOSRUN_RAW"); raw) { static u32 n; if (++n % 4 == 0) for (int i = 0; i < 4; i++) if (ly[i] && ly[i]->r.base) { const SurfRec &r = ly[i]->r; if (FILE *f = fopen((string(raw) + "/frame" + std::to_string(n) + "." + std::to_string(i)).c_str(), "wb")) { const u32 h[4] = {(u32)r.w, (u32)r.h, (u32)r.bpe, (u32)r.fmt}; fwrite(h, 16, 1, f); for (u32 y = 0; y < r.h; y++) fwrite((u8 *)r.base + r.offset + (u64)y * r.bpr, r.bpe, r.w, f); fclose(f); } } }   // every fourth frame's layers as they are
    if (g_trace) logf("  [%d] frame %u: surfaces %u %u %u %u", g_space->pid, word(in, 0x98), word(in, 0x9c), word(in, 0xa0), word(in, 0xa4), word(in, 0xa8));
    timespec t; clock_gettime(CLOCK_MONOTONIC, &t); sc->time = t.tv_sec * 1000000000ull + t.tv_nsec; if (!first) sc->slot = slot; __atomic_add_fetch(&sc->seq, 1, __ATOMIC_RELEASE); futex_wake((u32 *)&sc->seq); Locked l; for (int i = 0; i < 4; i++) if (ly[i]) unref(ly[i]);
}
// iOS goes on while a thread of ours waits for the picture, which the GPU sends as soon as it is drawn: two may be on their way (iOS draws into three in
// turn), the next waits.
static u32 swap_end(const string &in) {
    if (in.size() < 0x588) return kBadArg;                                       // iOS 26: 0x588, iOS 27: 0x6e0; the parts used here lie where they did
    static std::mutex mu; static std::condition_variable cv; static std::deque<std::unique_ptr<Swap>> next; static u32 ahead = 0; static Screen *sc;
    auto w = std::make_unique<Swap>(); w->in = in; { Locked l; sc = screen(); for (int i = 0; i < 4; i++) if (u32 id = word(in, 0x9c + 4 * i)) if ((w->ly[i] = get(id))) w->ly[i]->refs++; }
    { std::unique_lock l(mu); cv.wait(l, [] { return ahead < 2; }); ahead++; } for (int i = 0; i < 4; i++) if (w->ly[i]) { gpu_wide(w->ly[i]->r.id, w->wide[i], w->bpr[i]); w->stamp[i] = gpu_fetch(w->ly[i]->r.id); }
    static std::once_flag once; std::call_once(once, [] { sigset_t all, was; sigfillset(&all); pthread_sigmask(SIG_BLOCK, &all, &was); std::thread([] { for (;;) { std::unique_ptr<Swap> w; { std::unique_lock l(mu); cv.wait(l, [] { return !next.empty(); }); w = std::move(next.front()); next.pop_front(); } show(sc, *w); { std::lock_guard l(mu); ahead--; } cv.notify_all(); } }).detach(); pthread_sigmask(SIG_SETMASK, &was, nullptr); });
    { std::lock_guard l(mu); next.push_back(std::move(w)); } cv.notify_all(); return 0;
}
u32 display_call(Obj *c, Call &k) {
    auto arg = [&](u32 i) { return i < k.in.size() ? k.in[i] : 0; }; static std::atomic<u32> swap{0}; auto one = [&](u64 v) { if (k.out.empty()) return (u32)kBadArg; k.out = {v}; return 0u; };
    switch (k.sel) {
    case 3: return kError;                                                                                                                                 // the boot picture's surface: gone
    case 4: return one(++swap); case 5: return swap_end(k.sin); case 6: return 0;                                                                                       // begin, end, wait
    case 7: return one(0x11); case 8: if (k.out.size() < 2) return kBadArg; k.out = {model().w, model().h}; return 0;
    case 0x12: case 0x39: case 0x52: return one(0); case 0x19: return one(1); case 0x1c: case 0x5a: return one(0x59); case 0x50: return one(0xffffffff80000000); case 0x43: case 0x5b: case 0x5c: return kUnsupported; case 0x62: return 0xe0000001; case 0x18: return kNoDevice;
    case 0x1b: { std::vector<u32> v; for (u32 i = 0; i < 3; i++) for (u32 j = 0; j < 257; j++) v.push_back(4 * j); if (k.cap < v.size() * 4) return kBadArg; k.sout.assign((char *)v.data(), v.size() * 4); return 0; }                     // gamma: straight
    case 0x4a: case 0x4f: return kUnsupported; case 0xf: return one(0);                                                     // as the phone answers (tools/modeprobe)
    case 0x51: return k.in.empty() ? kBadArg : 0;
    case 0x1d: { if (k.cap < 8) return kBadArg; static const u32 v[2] = {0x41b6d4db, 0x417b536a}; k.sout.assign((char *)v, 8); return 0; }
    }
    logf("iosrun: %s: display call %#x not handled (%zu numbers %#lx %#lx, %zu bytes, wants %zu, %lu bytes)", g_space->name, k.sel, k.in.size(), arg(0), arg(1), k.sin.size(), k.out.size(), k.cap); for (u64 &x : k.out) x = 0; return 0;
}
