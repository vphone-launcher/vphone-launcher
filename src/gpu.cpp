// The GPU driver (AppleParavirtGPU), the program's side. Apple's Metal driver runs unchanged and asks for memory, queues and submits;
// here each connection becomes a task of the host GPU library: a table of its pages, a list of its objects, and commands on a queue.
// The calls were recorded on the phone (with tools/gpurec), the host's side is reims-vgpu docs/testing.md, section 6.
#include "gpu.h"
#include <algorithm>
#include <cstring>
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <time.h>
#include <unistd.h>
using std::string;
#define G (SH->gpu)
u64 gpu_now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (t.tv_sec * 1000000000ull + t.tv_nsec) * 24 / 1000; }
static u64 up(u64 v) { return (v + 16383) & ~16383ull; }
static GMem pages(u64 size) {                                            // zeroed pages of the shared region
    size = up(size); const u64 raw = (u64)sh_alloc(size + 16384, true), base = up(raw); memset((void *)base, 0, size); return {raw, base, (u32)size};
}
static GDev *dev(Obj *c) { return (GDev *)c->v[7]; }

// ---- the queues to the host library: 0 defines and ends tasks, 1 does everything else ------------------------------------
static bool room(u32 r, u32 need) { const u32 cap = r ? kRing : kRootRing; const u32 *node = (u32 *)(G->root + 0x400); return G->wr[r] - (r ? __atomic_load_n(node + 1, 5) : __atomic_load_n((u32 *)(G->fifo + 16384 + 8), 5)) + need + 64 < cap; }
static u32 push(u32 r, u32 op, const void *pay, u32 n) {                 // lock held; every command waits for what the other queue was given before it
    const u32 other = 1 - r, len = 12 + 8 + n, cap = r ? kRing : kRootRing, st = G->stamp[r] += 0x100; u8 b[20]; const u16 a[2] = {(u16)op, 1}; const u32 h[4] = {len, st, other, G->stamp[other]}; memcpy(b, a, 4); memcpy(b + 4, h, 16);
    u8 *ring = (u8 *)(r ? G->ring : G->fifo + 0x400); auto put = [&](const void *p, u32 k) { for (u32 at = G->wr[r] % cap, i = 0; i < k;) { const u32 m = std::min(k - i, cap - at); memcpy(ring + at, (const u8 *)p + i, m); i += m; at = 0; } G->wr[r] += k; }; put(b, 20); put(pay, n);
    if (r) __atomic_store_n((u32 *)(G->root + 0x400), G->wr[1], __ATOMIC_RELEASE); return st;
}
static void ring_bell() { __atomic_add_fetch(&G->bell, 1, 5); futex_wake(&G->bell, 1); }

// ---- a connection --------------------------------------------------------------------------------------------------------
static bool map(GDev *d, u64 va, u64 base, u64 size, bool on = true) {
    if (on) os_reachable(base, size);                                    // the card's driver does not wait for memory to be made
    for (u64 o = 0; o < size; o += 16384) { const u64 p = (va + o) >> 14; u32 *top = (u32 *)d->table; u64 &l = d->leaf[p >> 12]; if (!l) { GMem m = pages(16384); d->raws.push_back(m.raw); l = m.base; top[p >> 12] = page_no(l) | 1u << 31; } ((u32 *)l)[p & 4095] = on ? page_no(base + o) | 1u << 31 : 0; } return true;
}
bool gpu_ready() {
    Locked *l = new Locked; if (!G) { Gpu *g = G = sh_new<Gpu>(); g->state = 1; GMem root = pages(16384), fifo = pages(32768), ring = pages(kRing), list = pages(16384), info = pages(16384), tr = pages(16384); g->root = root.base; g->fifo = fifo.base; g->ring = ring.base; g->info = info.base; g->tracepage = tr.base; *(u32 *)info.base = 0x800; g->tracked = (u64)sh_alloc(kSharedSize >> 15); g->written = (u64)sh_alloc(kSharedSize >> 15); memset((void *)g->tracked, 0, kSharedSize >> 15); memset((void *)g->written, 255, kSharedSize >> 15);
        for (u32 i = 0; i < kRing >> 14; i++) ((u32 *)list.base)[i] = page_no(ring.base) + i; u32 *node = (u32 *)(root.base + 0x400); node[3] = 1; node[4] = page_no(list.base); u32 one = 1; push(0, 48, &one, 4);
        GMem mt = pages(16384), md = pages(8192 * 0x400), mr = pages(16384); g->maptable = mt.base; g->mapdesc = md.base; g->mapring = mr.base; for (u32 i = 0; i < 512; i++) ((u32 *)mt.base)[i] = (page_no(md.base) + i) << 2 | 3; delete l;
        extern char **environ; string shm = "IOSRUN_JOIN=" + g_shpath; std::vector<char *> ev; for (char **e = environ; *e; e++) if (strncmp(*e, "IOSRUN_JOIN=", 12)) ev.push_back(*e); ev.push_back(shm.data()); char tls[] = "GLIBC_TUNABLES=glibc.rtld.optional_static_tls=65536"; ev.push_back(tls); ev.push_back(nullptr); char n[] = "iosrun-gpu", a[] = "--gpu"; char *av[] = {n, a, nullptr};
#ifdef _WIN32
        Plan at; at.session = true; if (at.start(av, ev.data(), false) < 0) { logf("iosrun: the GPU process did not start: %m"); G->state = 3; } }
#else
        posix_spawnattr_t at; posix_spawnattr_init(&at); sigset_t none; sigemptyset(&none); posix_spawnattr_setsigmask(&at, &none); posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSID); pid_t p; if (int e = posix_spawn(&p, "/proc/self/exe", nullptr, &at, av, ev.data())) { logf("iosrun: the GPU process did not start: %s", strerror(e)); G->state = 3; } }
#endif
    else delete l;
    for (u32 s; (s = __atomic_load_n(&G->state, 5)) == 1;) { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); t.tv_sec += 20; futex_wait(&G->state, 1, &t); timespec u; clock_gettime(CLOCK_MONOTONIC, &u); if (u.tv_sec >= t.tv_sec) { logf("iosrun: the GPU process did not get ready"); return false; } }
    return G->state == 2;
}
static GDev *open_dev(bool own = false) {                                                   // lock held; own: the library's own task, 0, which no program has
    u32 t = 1; while (t < 256 && G->tasks[t]) t++; if (t == 256) return nullptr; if (own) t = 0; else G->tasks[t] = 1; GDev *d = sh_new<GDev>(); d->task = t; snprintf(d->name, sizeof d->name, "%s", g_space->name); auto take = [&](u64 z) { GMem m = pages(z); d->raws.push_back(m.raw); return m.base; };
    d->root = take(16384); d->table = take(16384); d->list = take(kRefs * 12); d->recs = take(kRecMax); const u64 place = take(kPlaceMax); d->rec = kRecVA; map(d, kListVA, d->list, up(kRefs * 12)); map(d, kRecVA, d->recs, kRecMax); map(d, kPlaceVA, place, kPlaceMax); d->lists.push_back({d->list, kListVA});
    u32 r[10] = {page_no(d->table), 2, (u32)kListVA, 0, kRefs * 12}; memcpy((void *)d->root, r, 20); const u64 pl = kPlaceVA; memcpy((void *)(d->root + 0x1c), &pl, 8); const u32 pz = kPlaceMax; memcpy((void *)(d->root + 0x24), &pz, 4);
    const u64 len = own ? 1ull << 35 : kTaskLen; u32 def[4] = {t << 1, (u32)len, (u32)(len >> 32), page_no(d->root)}; push(0, 56, def, 16); ring_bell(); if (!own) G->devs.push_back(d); return d;
}
static void later(GPend &&p) { if (!p.stamp) p.stamp = G->stamp[p.ring]; G->pend.push_back(std::move(p)); }
void gpu_close(Obj *c) {                                                                    // the program closed it or ended: the task goes once its work is done
    GDev *d = dev(c); c->v[7] = 0; if (!d || !G) return; d->gone = true; std::erase(G->devs, d); for (auto &[i, n] : d->note) { if (n.port) drop_right(n.port, MOVE_SEND); n.port = nullptr; d->raws.push_back(n.raw); } for (auto &[i, m] : d->mem) d->raws.push_back(m.raw); for (auto &[i, r] : d->res) if (r.raw) d->raws.push_back(r.raw); for (u64 r : d->chunks) d->raws.push_back(r);
    const u32 t = d->task; push(0, 32, &t, 4); GPend p; p.ring = 0; p.dev = d; p.task = true; p.raws = std::move(d->raws); later(std::move(p)); ring_bell();
}
void gpu_port(Obj *c, u64 ref, Port *p) { Locked l; GDev *d = dev(c); auto n = d ? d->note.find(ref) : decltype(d->note.find(0)){}; if (!d || n == d->note.end()) { if (p) drop_right(p, MOVE_SEND); return; } if (n->second.port) drop_right(n->second.port, MOVE_SEND); n->second.port = p; if (g_trace) logf("  [%d] GPU: notifications of ring %lu", g_space->pid, ref); }

static u64 record(GDev *d, u32 ref, u32 type, const string &rec, u32 &recz) {                // puts an object in the task's list; lock held
    recz = (rec.size() + 63) & ~63u; u64 at; auto f = d->freerec.find(recz); if (f != d->freerec.end() && !f->second.empty()) { at = f->second.back(); f->second.pop_back(); } else { if (d->rec + recz > kRecVA + kRecMax) return 0; at = d->rec; d->rec += recz; } memcpy((void *)(d->recs + at - kRecVA), rec.data(), rec.size());
    u32 e[3] = {type | (u32)rec.size() << 8, (u32)at, (u32)(at >> 32)}; memcpy((void *)(d->list + ref * 12), e, 12); d->top = std::max(d->top, ref + 1);
    for (u32 i = 0; i < d->lists.size(); i++) if (GList &l = d->lists[i]; i != d->cur && !l.all) { if (l.stale.size() < 4096) l.stale.push_back(ref); else { l.stale.clear(); l.all = true; } } return at;
}
// Surfaces: the library maps each once, by a number of its own, from a description in a table.
static u32 surface_map(u32 id) {                                                            // its number, or 0; lock not held
    volatile u32 *st; u32 n; { Locked l; if (auto m = G->maps.find(id); m != G->maps.end()) return m->second.id; if (G->mapfree.size() > 64 || (G->nextmap >= 8191 && !G->mapfree.empty())) { n = G->mapfree.front(); G->mapfree.erase(G->mapfree.begin()); } else if (G->nextmap < 8191) n = G->nextmap++; else return 0;
        u32 *d = (u32 *)(G->mapdesc + n * 0x400ull); u64 base, size; if (!surface_describe(id, d, &base, &size) || size > 64ull << 20) return 0; surface_track(id); GMem root = pages(16384); for (u64 o = 0; o < size; o += 16384) ((u32 *)root.base)[o >> 14] = page_no(base + o) << 2 | 1; d[0] = page_no(root.base) << 2 | 1; G->maps[id] = {n, root.raw};
        u32 *e = (u32 *)(G->mapring + G->mapwr % 1024 * 16); e[0] = 1; e[1] = n; e[2] = 0x55555555; e[3] = 0; __atomic_add_fetch(&G->mapwr, 1, 5); st = e + 2; } ring_bell();
    for (int i = 0; i < 20000 && *st == 0x55555555; i++) usleep(50); if (*st) { logf("iosrun: %s: the GPU did not take surface %u: %#x", g_space->name, id, *st); return 0; } return n;
}
static void unlist(GDev *d, u32 ref);
void gpu_forget(u32 id) {                                                                   // the surface goes; lock held
    G->wide.erase(id); for (const u32 key : {id, id | kWide}) if (auto c = G->cards.find(key); c != G->cards.end()) { const u32 a[2] = {0, c->second.ref}; push(1, 37, a, 8); unlist(G->own, c->second.ref); GPend p; p.dev = G->own; p.va = c->second.va; p.vaz = c->second.size; if (c->second.raw) p.raws.push_back(c->second.raw); later(std::move(p)); G->cards.erase(c); ring_bell(); }
    auto m = G->maps.find(id); if (m == G->maps.end()) return; u32 *e = (u32 *)(G->mapring + G->mapwr % 1024 * 16); e[0] = 2; e[1] = m->second.id; e[2] = 0x55555555; e[3] = 0; __atomic_add_fetch(&G->mapwr, 1, 5); G->mapfree.push_back(m->second.id); sh_free((void *)m->second.root); G->maps.erase(m); ring_bell();
}
static void done_with(u32 stamp) {                                                          // waits until the GPU is past it; lock not held
    ring_bell(); const u32 *slot = (u32 *)G->fifo; for (int i = 0; (i32)(__atomic_load_n(slot + 1, 5) - stamp) < 0; i++) { if (i > 100000) { logf("iosrun: %s: the GPU did not answer", g_space->name); return; } usleep(i < 100 ? 20 : 50); }
}
// A number may be used again at once, while work that names what it was is still queued, and the library looks a thing up in the task's list when it runs
// the work. iOS deletes and makes the same few things in every frame, so waiting for the deletion would keep frames from overlapping. Instead the new
// thing goes into another version of the list, which the library is told to go on with from here in the queue. Lock not held.
static void fresh(GDev *d, u32 ref) {
    u32 st; { Locked l; auto past = [](u32 s) { return (i32)(__atomic_load_n((u32 *)G->fifo + 1, 5) - s) >= 0; };
        auto k = d->dead.find(ref); if (k == d->dead.end()) return; st = k->second; if (past(st)) { d->dead.erase(k); return; }
        u32 to = 0; while (to < d->lists.size() && (to == d->cur || !past(d->lists[to].left))) to++;
        if (to == d->lists.size() && to < 16) { GMem m = pages(kRefs * 12); d->raws.push_back(m.raw); GList n; n.base = m.base; n.va = d->va; n.all = true; d->va += up(kRefs * 12); map(d, n.va, n.base, up(kRefs * 12)); d->lists.push_back(std::move(n)); }
        if (to < d->lists.size()) { GList &n = d->lists[to]; if (n.all) memcpy((void *)n.base, (void *)d->list, d->top * 12ul); else for (u32 r : n.stale) memcpy((void *)(n.base + r * 12), (void *)(d->list + r * 12), 12); n.all = false; n.stale.clear();
            const u64 pl = kPlaceVA; const u32 q[7] = {d->task, (u32)n.va, (u32)(n.va >> 32), (u32)pl, (u32)(pl >> 32), kRefs * 12, (u32)kPlaceMax}; d->lists[d->cur].left = push(1, 68, q, sizeof q); d->cur = to; d->list = n.base; d->dead.clear(); return; }   // what was deleted before the change is out of the way too
        d->dead.erase(k); }
    done_with(st);
}
// A large picture for the display is drawn, mixed and drawn over by the GPU alone; kept in our memory, it would go there and back several times a frame (23 MB
// each). So it is a texture of the card's that the library's own task shares with every program that names it: our memory gets it when asked for (gpu_fetch).
// Drivers describe a picture in one of two ways, by their version: 32 bytes {kind | usage << 8 | format << 16, width, height, depth, levels, samples, layers,
// options, protection}, or 39 {kind, format, 4 bytes of usage, the same rest, swizzle}. This gives the second, and its format.
static bool described(const string &s, u32 *w, u32 &fmt) {
    if (s.size() < 112 + 48) return false; const u8 *in = (const u8 *)s.data() + 112; u32 op; memcpy(&op, in, 4); if (op != 12 && op != 47) { if (s.size() < 112 + 52) return false; memcpy(w, in, 52); fmt = w[3] >> 8 & 0xffff; return true; }
    u8 *o = (u8 *)w; memset(o, 0, 52); memcpy(o, in, 12); o[12] = in[12]; memcpy(o + 13, in + 14, 2); o[15] = in[13]; memcpy(o + 19, in + 16, 28); const u8 same[4] = {2, 3, 4, 5}; memcpy(o + 47, same, 4); fmt = in[14] | in[15] << 8; return true;
}
// iOS draws for a device that is held sideways as if the display's surface were turned, too: it opens it as a picture that is as wide as the surface is high, and leaves it to the hardware
// to turn what is drawn. Here that is a picture of its own, which the display part lays on its side (gfx.cpp).
static bool wide(const string &s, u32 surf) { u32 w[13], f, W, H; Picture p; if (!described(s, w, f) || !surface_picture(surf, p) || p.w == p.h) return false; memcpy(&W, (u8 *)w + 19, 4); memcpy(&H, (u8 *)w + 23, 4); return W == p.h && H == p.w; }   // lock held
static u32 card(u32 surf, const string &s, u32 &fmt, bool &wider) {                                                // its number in task 0, or 0; lock not held
    static const bool off = getenv("IOSRUN_NOCARD"); u32 w[13], as; if (off || !described(s, w, as)) return 0; Locked l; wider = wide(s, surf); const u32 key = wider ? surf | kWide : surf; if (auto c = G->cards.find(key); c != G->cards.end()) { fmt = c->second.fmt; return c->second.ref; }
    Picture p; if (G->maps.count(surf) || !surface_picture(surf, p)) return 0; if (!G->own && !(G->own = open_dev(true))) return 0; GDev *d = G->own; GCard c; if (wider) { std::swap(p.w, p.h); p.bpr = (p.w * (u64)p.bpe + 255) & ~255ull; p.size = up(p.bpr * p.h); const GMem m = pages(p.size); c.raw = m.raw; p.base = c.base = m.base; c.bpr = p.bpr; } c.size = p.size; do c.ref = G->nextcard = G->nextcard % (kRefs - 1) + 1; while (d->objs.count(c.ref));
    auto f = d->freeva.find(c.size); if (f != d->freeva.end() && !f->second.empty()) { c.va = f->second.back(); f->second.pop_back(); } else { c.va = d->va; d->va += c.size; } map(d, c.va, p.base, c.size);
    string rec; auto add = [&](auto v) { rec.append((char *)&v, sizeof v); }; const u64 all = p.bpr * p.h; add(c.size); add((u32)(c.va >> 14)); add((u16)1); add((u16)1); add((u64)0); add(all); add((u8)1); add((u8)1); add((u8)1); add((u8)p.bpe); add((u64)0); add(all); add(p.bpr); add(p.w); add(p.h); add(1u);
    w[0] = 53; w[1] = 0x34; w[2] = c.ref; w[9] = 0x2000; w[3] = (w[3] & 0xffffef) | 0x17u << 24; if (p.bpe == 4) w[3] = (w[3] & 0xff0000ff) | 80 << 8; fmt = c.fmt = w[3] >> 8 & 0xffff; rec.append((char *)w, 52); GObj o; if (!(o.rec = record(d, c.ref, 17, rec, o.recz))) return 0; d->objs[c.ref] = o; G->cards[key] = c; return c.ref;   // 0x2000: the card's memory; 0x17 << 24: shaders write it, or each pass that mixes with what is there would go through a copy, there and back; and programs may see it in another format (80: BGRA8Unorm)
}
static bool say_objects() { static const bool b = getenv("IOSRUN_GPUOBJ"); return b; }
static u32 create(GDev *d, Call &k) {
    const string &s = k.sin; if (s.size() < 112 || k.cap < 88) return kBadArg; u32 w[28]; memcpy(w, s.data(), 112); u64 size; memcpy(&size, w + 18, 8); if (size > 4ull << 30) return kNoMem; const u32 type = w[22] & 255, ref = w[23]; u64 own; memcpy(&own, w + 14, 8); if (type == 6 || (type != 4 && !(w[12] & 1))) own = 0; const u64 into = own & 16383, z = up(size + into);   // a program's own memory may start inside a page: the GPU gets whole pages, and the driver adds the rest itself
    const bool known = type <= 4 || type == 5 || type == 6 || type == 9 || type == 13; if (g_trace || !known || w[1] || say_objects()) { string q; for (size_t i = 0; i + 4 <= s.size() && q.size() < 700; i += 4) { char b[12]; u32 v; memcpy(&v, s.data() + i, 4); snprintf(b, sizeof b, " %x", v); q += b; } logf("iosrun: %s: GPU object:%s", g_space->name, q.c_str()); }
    if (ref >= kRefs) return kNoRes; if (ref && type && type != 5) fresh(d, ref); u32 mapped = 0; u32 fmt = 0; bool wider = false; const u32 oncard = type == 6 ? card(w[14], s, fmt, wider) : 0; if (type == 6 && !oncard && !(mapped = surface_map(w[14]))) return kNoRes;
    u32 hide = 0; if (oncard) { { Locked l; do hide = kRefs - 1 - d->hidden++ % 1024; while (d->objs.count(hide)); d->objs[hide] = {}; } fresh(d, hide); }   // a number for what lies under a view, should it be needed
    Port *lent = own ? lend(own - into, z) : nullptr;
    Locked l; GRes r; r.lent = lent; const bool obj = ref && type && type != 5; r.ref = obj ? ref : 0; r.type = obj ? type : 0; r.size = z; r.shown = obj && type == 2 && !(w[5] & 0x2000); if (!d->freeid.empty()) { r.id = d->freeid.back(); d->freeid.pop_back(); } else r.id = d->nextres++;
    if (z) { if (lent) r.base = lent->kobj; else { GMem m = pages(z); r.raw = m.raw; r.base = m.base; } auto f = d->freeva.find(z); if (f != d->freeva.end() && !f->second.empty()) { r.va = f->second.back(); f->second.pop_back(); } else { r.va = d->va; d->va += z; } map(d, r.va, r.base, z); }
    if (g_trace) logf("  GPU new: memory %u number %u type %u va %lx at %lx size %lx", r.id, ref, type, r.va, r.base, z);
    if (type == 6 && surface_hold(w[14])) { r.surf = w[14]; r.wide = wider; }
    while (r.id / 85 >= d->chunks.size()) d->chunks.push_back(pages(16384).raw); r.state = up(d->chunks[r.id / 85]) + r.id % 85 * 0xc0; for (u32 i = 0; i < 48; i++) ((u32 *)r.state)[i] = i % 16 ? 0xff : 0;
    if (obj) { string rec; const u32 page = r.va >> 14; auto add = [&](const void *p, u32 n) { rec.append((char *)p, n); }; const u32 n = std::min<u64>(w[24], s.size() - 112); u32 is = type;
        if (type == 1) { add(&z, 8); add(&page, 4); add(w + 26, 4); } else if (type == 13) { add(w + 24, 8); add(&page, 4); is = 19; } else if (type == 9) { add(&page, 4); add(w + 24, 8); add(w + 26, 4); is = 13; } else if (oncard) { const u32 q[3] = {oncard, 49, 8}; add(q, 12); is = 16; u32 as = 0, q2[13]; described(s, q2, as);
            // in another format than the card's: a view, over a picture that the program does not know of
            if (as != fmt) { r.under = hide; if (!(r.underrec = record(d, hide, 16, rec, r.underz))) return kNoRes; const u32 v[5] = {7, 20, ref, hide, as}; hide = 0; rec.assign((char *)v, 20); is = 8; } } else if (type == 6) { const u64 m = mapped; add(&m, 8); rec.append(s, 112, n); is = 11; } else { if (type == 3) is = 12; if (type == 4) is = 2; if (z) { add(type == 4 ? &z : &size, 8); add(&page, 4); } const size_t at = rec.size(); rec.append(s, 112, n);
            if (type == 4 && into && n >= 12) { u64 from; memcpy(&from, &rec[at + 4], 8); from += into; memcpy(&rec[at + 4], &from, 8); } }   // 3: colour and opacity in planes of their own; 4: rows as the program lays them out, as app icons are kept (ASTC)
        if (hide) d->objs.erase(hide); if (!(r.rec = record(d, ref, is, rec, r.recz))) return kNoRes; }
    u32 o[22]{}; const u64 cpu = w[5] & 0x2000 ? 0 : own ? own : r.base; memcpy(o, &r.va, 8); memcpy(o + 2, &cpu, 8); memcpy(o + 4, &r.state, 8); const u32 zz = r.surf ? 0x4000 : z; o[9] = r.id; o[10] = zz; const u64 tr = ++G->trace; memcpy(o + 12, &tr, 8); o[14] = ++G->alloc; o[20] = zz; k.sout.assign((char *)o, 88); d->res[r.id] = r; return 0;
}
// Objects without memory of their own: states and pipelines (0x101), memoryless textures (0x100), views and textures in heaps or
// buffers (0x105, {memory it is part of, number, ...}), functions (0x104).
static u32 object(GDev *d, u32 sel, const u32 *w, u32 n, u64 *out) {
    if (n < 3) return kBadArg; const u32 ref = w[sel == 0x105]; if (ref >= kRefs) return kBadArg; fresh(d, ref); string rec; u32 type = sel == 0x100 ? 9 : sel == 0x105 ? 8 : 7, from = sel == 0x105 ? 2 : 1; Locked l;
    if (sel == 0x104) { if (n < 9) return kBadArg; auto r = d->res.find(w[1]); if (r == d->res.end()) return kNotFound; u64 va, len; memcpy(&va, w + 2, 8); memcpy(&len, w + 4, 8); if (va + len > r->second.size) return kBadArg; va += r->second.va; rec.assign((char *)&va, 8); rec.append((char *)&len, 4); type = 6; from = 6; }
    if (say_objects()) { string q; for (u32 i = 0; i < n && i < 40; i++) { char b[12]; snprintf(b, sizeof b, " %x", w[i]); q += b; } logf("iosrun: %s: GPU object by %#x:%s", g_space->name, sel, q.c_str()); }
    rec.append((const char *)(w + from), (n - from) * 4); GObj o; if (!(o.rec = record(d, ref, type, rec, o.recz))) return kNoRes; d->objs[ref] = o; if (out) *out = ref; return 0;
}
static void unlist(GDev *d, u32 ref) { if (auto o = d->objs.find(ref); o != d->objs.end()) { GPend q; q.dev = d; q.rec = o->second.rec; q.recz = o->second.recz; d->objs.erase(o); later(std::move(q)); } }   // lock held
static u32 forget(GDev *d, u32 ref) { Locked l; const u32 a[2] = {d->task, ref}; d->dead[ref] = push(1, 37, a, 8); unlist(d, ref); ring_bell(); return 0; }
static u32 forget_state(GDev *d, Call &k) {                                                 // {its number, ?, what to delete, bytes, number}
    const u32 *w = (u32 *)k.sin.data(), n = k.sin.size() / 4; if (n < 5) return kBadArg; Locked l; std::vector<u32> p{d->task}; p.insert(p.end(), w + 2, w + n); d->dead[w[0]] = push(1, 40, p.data(), p.size() * 4); unlist(d, w[0]); ring_bell(); return 0;
}
// What the GPU drew into a surface stays on the card until asked for: gpu_show before the CPU looks at it, gpu_changed after the
// CPU wrote to it. Lock not held.
static u32 for_surface(u32 surf, bool all, u32 op, u32 flags) {
    u32 st = 0; Locked l; if (!G) return 0; if (auto c = G->cards.find(G->wide.count(surf) ? surf | kWide : surf); c != G->cards.end()) { if (op == 52) logf("iosrun: %s wrote to a picture on the card", g_space->name); const u32 p[4] = {0, 1, c->second.ref, flags}; return push(1, op, p, flags ? 16 : 12); }
    if (!G->maps.count(surf)) return 0; for (GDev *d : G->devs) for (auto &[i, r] : d->res) if (r.surf == surf && r.type && (all || !st)) { const u32 p[4] = {d->task, 1, r.ref, flags}; st = push(1, op, p, flags ? 16 : 12); } return st;
}
// A picture that nobody holds for writing is unchanged since its last write, so the library need not copy it to the card again. All other
// memory counts as written at any time.
void gpu_track(u64 base, u64 size, bool on) {
    if (!G) return; u64 *t = (u64 *)G->tracked, *w = (u64 *)G->written; for (u64 p = (base - kShared) >> 12, e = p + (size >> 12); p < e;) { const u64 n = std::min<u64>(64 - p % 64, e - p), m = (n == 64 ? ~0ull : (1ull << n) - 1) << p % 64; if (on) { __atomic_fetch_or(w + p / 64, m, 5); __atomic_fetch_or(t + p / 64, m, 5); } else __atomic_fetch_and(t + p / 64, ~m, 5); p += n; }
}
bool gpu_wide(u32 surf, u64 &base, u64 &bpr) { Locked l; if (!G || !G->wide.count(surf)) return false; auto c = G->cards.find(surf | kWide); if (c == G->cards.end()) return false; base = c->second.base; bpr = c->second.bpr; return true; }
u32 gpu_fetch(u32 surf) { const u32 st = for_surface(surf, true, 53, 0); if (st) ring_bell(); return st; }   // the first half of gpu_show; then gpu_wait
void gpu_wait(u32 stamp) { if (stamp) done_with(stamp); }
void gpu_show(u32 surf) { if (const u32 st = for_surface(surf, true, 53, 0)) done_with(st); }
void gpu_changed(u32 surf) { if (for_surface(surf, true, 52, 1 | 1u << 24)) ring_bell(); }
// The program's CPU notes what it changed in a ring that it shares with us: {done, room}, {written}, then {memory, what, 2 numbers}.
// The library has to hear of it before the next work, or it goes on using its older copy.
static u64 dirty_ring(GDev *d) { if (!d->dirty) { GMem m = pages(16384); d->raws.push_back(m.raw); d->dirty = m.base; ((u32 *)m.base)[1] = 512; } return d->dirty; }   // lock held
static void drain(GDev *d) {                                                                // lock held
    if (!d->dirty) return; u32 *h = (u32 *)d->dirty; const u32 to = __atomic_load_n(h + 16, 5); if (g_trace) { logf("  GPU drain: done %u room %u written %u", h[0], h[1], to); for (u32 i = h[0]; i != to && i < h[0] + 4; i++) { const u32 *e = (u32 *)(d->dirty + 128 + i % 512 * 24); logf("   note %u: %x %x %x %x %x %x", i, e[0], e[1], e[2], e[3], e[4], e[5]); } } std::vector<u32> p{d->task, 0}; for (u32 i = h[0]; i != to; i++) { const u32 *e = (u32 *)(d->dirty + 128 + i % 512 * 24); auto r = d->res.find(e[0]); if (r == d->res.end()) { if (g_trace) logf("  GPU: changed memory %u is not there", e[0]); continue; } if (!r->second.type) continue; p.push_back(r->second.ref); p.push_back(0x00000001 | 1u << 24); p[1]++; }
    if (p[1]) push(1, 52, p.data(), p.size() * 4); __atomic_store_n(h, to, 5);
}
// Calls that write an answer into the program's memory: {memory, 0, offset u64, ...}.
static u32 answer(GDev *d, Call &k) {
    const u32 *w = (u32 *)k.sin.data(), n = k.sin.size() / 4; if (n < 7) return kBadArg; u64 at, off; memcpy(&off, w + 2, 8); { Locked l; auto r = d->res.find(w[0]); if (r == d->res.end() || off >= r->second.size) return kNotFound; at = r->second.va + off; } u32 st;
    if (k.sel == 0x10a) { u64 ref = 0; if (u32 e = object(d, 0x101, w + 5, n - 5, &ref)) return e; Locked l; const u32 a[6] = {d->task, (u32)ref, w[4], w[4], (u32)at, (u32)(at >> 32)}; st = push(1, 59, a, 24); k.out = {ref}; }
    else { std::vector<u32> a{d->task, (u32)at, (u32)(at >> 32), w[4], 0, (n - 6) * 4}; a.insert(a.end(), w + 6, w + n); Locked l; st = push(1, 64, a.data(), a.size() * 4); }
    done_with(st); return 0;
}
static u32 release(GDev *d, u32 id) {                                                       // lock held
    auto i = d->res.find(id); if (i == d->res.end()) return kNotFound; drain(d); GRes r = i->second; d->res.erase(i);
    if (static const char *to = getenv("IOSRUN_ASTC"); to && r.rec && r.base && r.size && r.size < 64 << 20) { const u32 *w = (u32 *)(d->recs + r.rec - kRecVA); const u32 n = r.recz / 4; bool is = false; for (u32 j = 0; j < n; j++) is |= (w[j] & 0xff) == 0x42 && (w[j] >> 8 & 0x3ff) >= 186 && (w[j] >> 8 & 0x3ff) <= 235; static std::atomic<u32> no{0}; if (is) if (FILE *f = fopen((string(to) + "/" + g_space->name + "." + std::to_string(no++)).c_str(), "wb")) { fwrite(&n, 4, 1, f); fwrite(w, 4, n, f); fwrite((void *)r.base, 1, r.size, f); fclose(f); } }   // compressed textures as the program let go of them: number of words, its record, its memory
 if (g_trace) logf("  GPU let go: memory %u number %u va %lx at %lx size %lx, stamp %u", id, r.ref, r.va, r.base, r.size, G->stamp[1]);
    GPend p; p.dev = d; p.id = id; if (r.type) { u32 a[2] = {d->task, r.ref}; d->dead[r.ref] = push(1, 37, a, 8); p.rec = r.rec; p.recz = r.recz; p.surf = r.surf; if (r.under) { a[1] = r.under; d->dead[r.under] = push(1, 37, a, 8); d->objs.erase(r.under); GPend q; q.dev = d; q.rec = r.underrec; q.recz = r.underz; later(std::move(q)); } }
    if (r.size) { u32 a[5] = {d->task, (u32)r.va, (u32)(r.va >> 32), (u32)r.size, (u32)(r.size >> 32)}; push(1, 34, a, 20); p.va = r.va; p.vaz = r.size; if (r.raw) p.raws.push_back(r.raw); p.lent = r.lent; } later(std::move(p)); ring_bell(); return 0;
}

// One command buffer: its parts (each with the memory it uses) are in one block, what to run in another.
static u32 submit(GDev *d, u32 q, const u8 *arg, u32 stride) {
    if (stride < 0x20) return kBadArg; drain(d); u32 ids[2]; u64 cb[2]; memcpy(ids, arg, 8); memcpy(cb, arg + 0x10, 16); auto kc = d->mem.find(ids[0]), sg = d->mem.find(ids[1]); if (kc == d->mem.end() || sg == d->mem.end()) return kBadArg;
    const u32 *w = (u32 *)sg->second.base, wz = sg->second.size / 4; const u8 *c = (u8 *)kc->second.base; const u32 cz = kc->second.size; u32 n = w[3] >> 31 ? 0 : w[8], at = 10; bool any = false;   // the top bit: a command buffer with nothing in it, and what follows is an old one's list
   
    if (g_trace) { auto dump = [](const char *t, const u32 *w, u32 n) { string s; for (u32 i = 0; i < n; i++) if (w[i]) { char b[32]; snprintf(b, sizeof b, " %x:%x", i, w[i]); s += b; } logf("  GPU %s%s", t, s.substr(0, 1500).c_str()); }; dump("parts", w, 400); dump("commands", (u32 *)c, 400); }
    for (; n && at + 8 <= wz; n--) { const u32 from = w[at + 2], to = w[at + 3], groups = w[at + 7]; if (groups > 4096 || at + 8 + groups * 16 > wz || to > cz || from > to) { logf("iosrun: %s: GPU part not understood", g_space->name); return kBadArg; }
        std::vector<u32> list; for (u32 g = 0; g < groups; g++) { const u32 *e = w + at + 8 + g * 16; const u16 *acc = (u16 *)(e + 12); const u32 cnt = std::min<u32>(6, e[15] >> 16); for (u32 i = 0; i < cnt; i++) { auto r = d->res.find(e[i]); if (r == d->res.end()) { logf("iosrun: %s: GPU part names memory %u, which is not there", g_space->name, e[i]); continue; } u32 *st = (u32 *)r->second.state; const u32 s = (G->stamp[1] + 0x100) | 1; st[0] = 1; st[1] = s; if (acc[i] & 2) { st[16] = 1; st[17] = s; if (r->second.surf) { if (r->second.wide) G->wide[r->second.surf] = 1; else G->wide.erase(r->second.surf); } } if (r->second.type && r->second.type != 13) { list.push_back(r->second.under ? r->second.under : r->second.ref); list.push_back(acc[i] & 2 ? r->second.shown ? 6 : 2 : 0);   // 2: the GPU writes to it, 4: and what it wrote is copied to the program's memory
                } } }
        at += 8 + groups * 16; std::vector<u32> run; for (u32 p = from; p + 8 <= to;) { u32 h[5]{}; memcpy(h, c + p, std::min<u32>(20, to - p)); if (h[1] < 8 || h[1] > to - p) break; if (h[0] == 0x10000 && h[1] >= 20) { if (h[2] > (h[1] - 12) / 8) { logf("iosrun: %s: GPU run with %u, %u bytes", g_space->name, h[2], h[1]); return kBadArg; }
                for (u32 i = 0; i < h[2]; i++) { u32 e[2]; memcpy(e, c + p + 12 + i * 8, 8); auto r = d->res.find(e[0]); if (r == d->res.end()) return kBadArg; run.insert(run.end(), {(u32)r->second.va, (u32)(r->second.va >> 32), e[1], 0}); } }   // commands that did not fit into one memory go on in the next
            else { string t; for (u32 i = 0; i < h[1] && i < 200; i += 4) { char b[12]; u32 v; memcpy(&v, c + p + i, 4); snprintf(b, sizeof b, " %x", v); t += b; } logf("iosrun: %s: GPU command not handled:%s", g_space->name, t.c_str()); } p += h[1]; }
        if (run.empty()) continue; std::vector<u32> pay{d->task, (u32)list.size() / 2, (u32)run.size() / 4}; pay.insert(pay.end(), list.begin(), list.end()); pay.insert(pay.end(), run.begin(), run.end()); if (pay.size() * 4 > kRing / 2) return kNoSpace; push(1, 67, pay.data(), pay.size() * 4); any = true; }
    if (!any) push(1, 30, nullptr, 0); GPend p; p.dev = d; auto nq = d->queue.find(q); p.note = nq == d->queue.end() ? 0 : nq->second; p.cb[0] = cb[0]; p.cb[1] = cb[1]; later(std::move(p)); return 0;
}
static void wait_room(u32 need) { for (;;) { { Locked l; if (room(1, need) && room(0, 256)) return; } usleep(200); } }

u32 gpu_call(Obj *c, Call &k) {
    { Locked l; if (!dev(c)) c->v[7] = (u64)open_dev(); } GDev *d = dev(c); if (!d) return kNoRes; auto arg = [&](u32 i) { return i < k.in.size() ? k.in[i] : 0; }; auto words = [&](std::initializer_list<u32> v) { std::vector<u32> w(v); if (k.cap < w.size() * 4) return (u32)kNoSpace; k.sout.assign((char *)w.data(), w.size() * 4); return 0u; }; auto lo = [](u64 v) { return (u32)v; }; auto hi = [](u64 v) { return (u32)(v >> 32); }; wait_room(kRing / 2);
    switch (k.sel) {
    case 2: { std::vector<u32> w(134); w[0] = lo(G->info); w[1] = hi(G->info); w[2] = 4; w[5] = 0x20; for (u32 i = 0; i < 32; i++) w[6 + i] = 4 * i; if (k.cap < 536) return kNoSpace; k.sout.assign((char *)w.data(), 536); return 0; }
    case 0: return words({0, 0, 0, 0, 0, 0, 1, 0, 0x54eac000, 1, 0xffb00000, 0, 0, 0, 0, 0});
    case 4: { Locked l; if (!d->states) { d->chunks.push_back(pages(16384).raw); d->states = up(d->chunks[0]); *(u32 *)d->states = 0x8000; } return words({++G->trace, 0, lo(G->tracepage), hi(G->tracepage), lo(d->states), hi(d->states), 0x4000, 0}); }
    case 5: { Locked l; const u32 t = ++G->trace; return words({t, 7, t, 8}); }
    case 0x109: { static const u32 v[70] = {4, 0, 0x400, 0x400, 0x40, 0xc000, 1, 1, 1, 8, 0x1ff, 1, 0x10, 1, 0x100, 1, 1, 0x20007, 1, 2, 1, 2, 1, 1, 1, 1, 1, 7, 0x400, 0x1f, 0x10000, 0x10, 0xbff, 0x50, 0x800, 0xffffffff, 0x3f1, 0, 0, 0x10, 7, 3, 0x1010101, 0x1010101, 0x1010101, 0x1010101, 0x1010101, 0x1010101, 0x1010101, 0x1010101, 0x1010101, 0x1000001, 0x101, 2, 7, 0x1010001, 0x1010101, 0x1010101, 0x1010101, 1, 0x40, 1, 0x1010101, 0x1010101, 0x1010101, 0x1010101, 0x1010101, 0x1010101, 0x1010101, 0x1010101}; if (k.cap < 280) return kNoSpace; k.sout.assign((char *)v, 280); return 0; }     // what this PC's card can do, as the phone reported it
    case 6: { Locked l; const u32 q = d->nextq++; d->queue[q] = 0; return words({q, 0, ++G->trace, 0}); } case 7: { Locked l; d->queue.erase(arg(0)); return 0; }
    case 0xe: { const u64 cap = arg(0) * (arg(1) + 4) + arg(1) + 4; if (cap > 1 << 22) return kBadArg; Locked l; GMem m = pages(cap + 12); *(u32 *)m.base = cap; const u32 n = d->nextn++; GNote t; t.id = n; t.raw = m.raw; t.ring = m.base; d->note[n] = t; return words({lo(m.base), hi(m.base), n, 0}); }
    case 0xf: { Locked l; auto n = d->note.find(arg(0)); if (n == d->note.end()) return kNotFound; if (n->second.port) drop_right(n->second.port, MOVE_SEND); d->raws.push_back(n->second.raw); d->note.erase(n); return 0; }
    case 0x18: { Locked l; d->queue[arg(0)] = arg(1); return 0; } case 0x1a: k.out = {1}; return 0; case 0x1b: case 0x11: case 0x12: case 0x14: case 0x21: case 0x23: return 0;
    case 0x17: { u64 t = 0; Locked l; for (auto &[i, r] : d->res) t += r.size; for (u64 &x : k.out) x = t; return 0; }
    case 0xc: { Locked l; GMem m = pages(arg(0)); const u32 n = d->nextm++; d->mem[n] = m; return words({lo(m.base), hi(m.base), m.size, n}); }
    case 0xd: { Locked l; auto m = d->mem.find(arg(0)); if (m == d->mem.end()) return kNotFound; sh_free((void *)m->second.raw); d->mem.erase(m); return 0; }
    case 8: return create(d, k); case 0x100: case 0x101: case 0x104: case 0x105: { u64 ref = 0; const u32 e = object(d, k.sel, (u32 *)k.sin.data(), k.sin.size() / 4, &ref); if (!e) k.out = {ref}; return e; }
    case 0x102: case 0x106: return k.sin.size() < 8 ? kBadArg : forget(d, ((u32 *)k.sin.data())[1]); case 0x103: return forget_state(d, k); case 0x10a: case 0x10c: return answer(d, k);
    case 0x19: { const u32 n = arg(2), z = arg(3); if ((u64)n * z > k.sin.size()) return kBadArg; for (u32 i = 0; i < n; i++) { wait_room(kRing / 2); Locked l; if (u32 e = submit(d, arg(0), (u8 *)k.sin.data() + i * z, z)) return e; ring_bell(); } for (u64 &x : k.out) x = 0; return 0; }
    }
    string q; for (size_t i = 0; i + 4 <= k.sin.size() && i < 600; i += 4) { char b[12]; u32 v; memcpy(&v, k.sin.data() + i, 4); snprintf(b, sizeof b, " %x", v); q += b; } logf("iosrun: %s: GPU call %#x has:%s", g_space->name, k.sel, q.c_str());
    logf("iosrun: %s: GPU call %#x not handled (%zu numbers %#lx %#lx, %zu bytes, wants %zu, %lu bytes)", g_space->name, k.sel, k.in.size(), arg(0), arg(1), k.sin.size(), k.out.size(), k.cap); return kUnsupported;
}
u32 gpu_trap(Obj *c, u32 i, const u64 *a) {
    GDev *d = dev(c); if (!d) return kNoRes; switch (i) {
    case 0: { wait_room(kRing / 2); Locked l; u32 e = submit(d, a[0], (u8 *)untag(a[2]), a[1]); ring_bell(); if (g_trace) logf("  [%d] GPU submit on %lu = %#x", g_space->pid, a[0], e); return e; }
    case 1: { wait_room(4096); Locked l; return release(d, a[0]); } case 2: case 8: case 13: case 260: return 0;
    case 3: if (a[2]) *(u64 *)untag(a[2]) = 0; return 0;                                    // purgeable: it was not
    case 256: return forget(d, a[1]); case 257: { Locked l; const u64 r = dirty_ring(d), v[4] = {r, r + 64, r + 128, 512}; for (int j = 0; j < 4; j++) if (a[j]) *(u64 *)untag(a[j]) = v[j]; return 0; }
    case 258: { wait_room(kRing / 4); Locked l; drain(d); ring_bell(); return 0; }
    case 259: { if (a[1] >= kRefs) return kBadArg; fresh(d, a[1]); Locked l; auto h = d->res.find(a[0]); if (h == d->res.end()) return kNotFound; const u32 p[5] = {h->second.ref, (u32)a[2], (u32)(a[2] >> 32), (u32)a[3], (u32)(a[3] >> 32)}; GObj o; if (!(o.rec = record(d, a[1], 14, string((char *)p, 20), o.recz))) return kNoRes; d->objs[a[1]] = o; return 0; }   // a buffer in a heap
    case 261: { u32 st; { Locked l; auto r = d->res.find(a[0]); if (r == d->res.end() || !r->second.type) return kNotFound; drain(d); const u32 p[3] = {d->task, 1, r->second.ref}; st = push(1, 53, p, 12); } done_with(st); return 0; } }
    logf("iosrun: %s: GPU trap %u not handled (%#lx %#lx %#lx %#lx)", g_space->name, i, a[0], a[1], a[2], a[3]); return kUnsupported;
}
i64 gpu_trap_of(u32 conn, u32 i, const u64 *a) { Obj *c; { Locked l; Port *p = lookup(g_space, conn, T_SEND); c = p && p->kind == K_IOOBJ ? (Obj *)p->kobj2 : nullptr; if (!c || c->what != 3 || strcmp(c->cls, "AppleParavirtGPU")) return -1; } return gpu_trap(c, i, a); }

// ---- what the GPU process calls when the queues have moved (lock held) -----------------------------------------------------
static void tell(GNote &n, u64 cb, u64 from, u64 to) {                                      // one entry in a program's ring (Apple's IODataQueue)
    u32 *q = (u32 *)n.ring; const u32 z = 0x28, need = z + 4, cap = q[0], head = __atomic_load_n(q + 1, 5), tail = q[2]; u32 at = tail, next; u8 *b = (u8 *)(q + 3);
    if (tail >= head) { if (tail + need <= cap) next = tail + need; else if (head > need) { if (tail + 4 <= cap) memcpy(b + tail, &z, 4); at = 0; next = need; } else return; } else { if (head - tail <= need) return; next = tail + need; }
    const u64 e[5] = {cb, from, to, 0, 0}; memcpy(b + at, &z, 4); memcpy(b + at + 4, e, 40); __atomic_store_n(q + 2, next, 5);
    if (n.port && !n.port->dead && !n.port->qn) { Msg *m = sh_new<Msg>(); *m = {}; m->size = 24; post(n.port, m); }
}
void gpu_done(Gpu *g) {
    const u32 *slot = (u32 *)g->fifo; u32 *info = (u32 *)g->info; info[1] = __atomic_load_n(slot + 1, 5); auto &v = g->pend; ShVec<GPend> done; for (size_t i = 0, o = 0; i <= v.size(); i++) { if (i == v.size()) { v.resize(o); break; } if ((i32)(__atomic_load_n(slot + v[i].ring, 5) - v[i].stamp) >= 0) done.push_back(std::move(v[i])); else { if (o != i) v[o] = std::move(v[i]); o++; } }
    const u64 now = gpu_now(); for (GPend &p : done) { GDev *d = p.dev; if (p.task) { for (u64 r : p.raws) sh_free((void *)r); for (auto &[i, r] : d->res) { if (r.surf) surface_drop(r.surf); if (r.lent) port_unref(r.lent); } g->tasks[d->task] = 0; sh_delete(d); continue; } for (u64 r : p.raws) sh_free((void *)r); if (p.surf) surface_drop(p.surf); if (p.lent) port_unref(p.lent); if (d->gone) continue;
        if (p.vaz) { map(d, p.va, 0, p.vaz, false); d->freeva[p.vaz].push_back(p.va); } if (p.recz) d->freerec[p.recz].push_back(p.rec); if (p.id) d->freeid.push_back(p.id); 
        if (p.note) if (auto n = d->note.find(p.note); n != d->note.end()) for (u64 cb : p.cb) if (cb) tell(n->second, cb, now - 2400, now); }
}
