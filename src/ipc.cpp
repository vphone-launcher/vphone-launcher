#include "ipc.h"
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <set>
#include <sys/mman.h>
#include <unistd.h>
Space *g_space; std::string g_shpath;
long futex_sleep(void *w, u32 v, const timespec *end, bool shared) {                         // as os_wait; a thread that sleeps for long gives its stack's memory back
    timespec q; clock_gettime(CLOCK_MONOTONIC, &q); q.tv_nsec += 300000000; if (q.tv_nsec >= 1000000000) q.tv_sec++, q.tv_nsec -= 1000000000;
    if (!end || q.tv_sec < end->tv_sec || (q.tv_sec == end->tv_sec && q.tv_nsec < end->tv_nsec)) { const long r = os_wait(w, v, &q, shared); if (r >= 0 || errno != ETIMEDOUT) return r; os_stack_back(); }
    return os_wait(w, v, end, shared);
}
void futex_wait(u32 *w, u32 v, const timespec *a) { futex_sleep(w, v, a); }
void futex_wake(u32 *w, int n) { os_wake(w, n); }

static thread_local u32 *t_wake[64]; static thread_local int t_nwake;
static void wake_later(u32 *w) { ++*w; for (int i = 0; i < t_nwake; i++) if (t_wake[i] == w) return; if (t_nwake < 64) t_wake[t_nwake++] = w; else futex_wake(w); }
Locked::Locked() { os_lock(&SH->lock); }
Locked::~Locked() { u32 *w[64]; int n = t_nwake; memcpy(w, t_wake, n * 8); t_nwake = 0; u32 *busy = n && g_space ? &g_space->waking : nullptr; if (busy) __atomic_add_fetch(busy, 1, __ATOMIC_SEQ_CST);
    os_unlock(&SH->lock); for (int i = 0; i < n; i++) futex_wake(w[i]); if (busy) __atomic_sub_fetch(busy, 1, __ATOMIC_SEQ_CST); }

// ---- the region's memory: blocks of a power of two, each with its class in front ----------------------------------------
// The part that the GPU sees, from the top down: the GPU library holds on to 64 MB pieces, all of whose pages stay in memory, so nothing that is given back may
// lie there, and what is free is used again before the part grows: the highest place that fits. Free neighbours are one.
static void *gpu_alloc(u64 n) {
    n = (n + 16 + 16383) & ~16383ull; if (!SH->gpufree) SH->gpufree = sh_new<ShFree>(); auto &fr = *SH->gpufree; u64 a = 0;
    for (auto i = fr.end(); i != fr.begin();) if ((--i)->second >= n) { a = i->first + i->second - n; if (!(i->second -= n)) fr.erase(i); break; }
    if (!a) { u64 end = SH->end; if (auto i = fr.find(end); i != fr.end()) { a = end + i->second - n; fr.erase(i); } else a = end - n; if (a < SH->bump) die("the shared region is full"); SH->end = a; }
    ((u32 *)a)[0] = n >> 14; ((u32 *)a)[1] = 1; return (void *)(a + 16);
}
static void gpu_free(u64 a) {
    auto &fr = *SH->gpufree; u64 n = (u64)*(u32 *)a << 14; auto i = fr.lower_bound(a); if (i != fr.end() && i->first == a + n) n += i->second, i = fr.erase(i);
    if (i != fr.begin()) if (auto j = std::prev(i); j->first + j->second == a) { j->second += n; return; } fr.emplace_hint(i, a, n);
}
void *sh_alloc(size_t n, bool gpu) {
    if (gpu) return gpu_alloc(n); int c = 6; while ((1ull << c) < n + 16) c++; void **fr = SH->freel;
    if (void *p = fr[c]) { fr[c] = *(void **)p; return p; }
    u64 sz = 1ull << c, a = c >= 14 ? (SH->bump + 16383) & ~16383ull : SH->bump;   // large blocks start on a page, so that they can be given back
    if (a + sz > SH->end) die("the shared region is full"); SH->bump = a + sz;
    *(u32 *)a = c; ((u32 *)a)[1] = 0; ((u32 *)a)[2] = 0; return (void *)(a + 16);
}
void sh_pin(u64 at, u64 size) { for (u64 f = (at - kShared) >> 26, i = f > 4 ? f - 4 : 0; i <= std::min<u64>(((at + size - 1 - kShared) >> 26) + 4, 255); i++) SH->pinned[i / 64] |= 1ull << i % 64; }
// The library maps up to four pieces ahead on either side, and the first one before any other.
bool sh_pinned(u64 at) { const u64 i = (at - kShared) >> 26; return !i || SH->pinned[i / 64] >> i % 64 & 1; }
void sh_free(void *p) {
    if (!p) return; u64 a = (u64)p - 16; int c = *(u32 *)a; if (((u32 *)a)[1]) return gpu_free(a);
    if (c >= 18) for (u64 p = a + 4096, end = a + (1ull << c), n; p < end; p = n) { n = std::min<u64>(end, (p | ((64ull << 20) - 1)) + 1); if (!sh_pinned(p)) os_region_return(p, n - p); }     // give large blocks back, but for what the GPU holds on to
    *(void **)p = SH->freel[c]; SH->freel[c] = p;
}
// For IOSRUN_IDLE: what of the region is in use and what lies there free, in MB. Lock held.
std::string sh_report() {
    std::set<u64> fr; for (int c = 0; c < 48; c++) for (void *p = SH->freel[c]; p; p = *(void **)p) fr.insert((u64)p - 16);
    std::map<int, std::pair<u64, u64>> by; u64 used = 0, idle = 0, gused = 0, gidle = 0, n = 0; char b[200]; std::string o;
    for (u64 a = kShared + 65536; a < SH->bump;) { const u32 c = *(u32 *)a; if (c < 6 || c > 40) { a = (a | 16383) + 1; continue; } const bool f = fr.count(a); (f ? idle : used) += 1ull << c; (f ? by[c].second : by[c].first) += 1ull << c; a += 1ull << c; }
    if (SH->gpufree) for (auto &[at, size] : *SH->gpufree) gidle += size; gused = kShared + kSharedSize - SH->end - gidle; for (auto &[pid, s] : *SH->spaces) n += !s->dead;
    snprintf(b, sizeof b, "region: general %llu used %llu free, for the GPU %llu used %llu free; blocks (used/free)", (unsigned long long)used >> 20, (unsigned long long)idle >> 20, (unsigned long long)gused >> 20, (unsigned long long)gidle >> 20); o = b;
    for (auto &[c, v] : by) if (v.first + v.second >= 4 << 20) { snprintf(b, sizeof b, " %lluK %llu/%llu", (1ull << c) >> 10, (unsigned long long)v.first >> 20, (unsigned long long)v.second >> 20); o += b; }
    return o;
}
void ipc_init(const char *join) {
    g_shpath = join ? join : getenv("IOSRUN_SHM") ? getenv("IOSRUN_SHM") : "/dev/shm/iosrun-" + std::to_string(getpid());
    if (!os_region_open(g_shpath.c_str(), kShared, kSharedSize, join)) die("shared region %s: %m", g_shpath.c_str());
    if (join) return;
    SH->magic = 0x696f7372756e; SH->bump = kShared + 65536; SH->end = kShared + kSharedSize; SH->boottime = time(nullptr);
    os_lock_init(&SH->lock);
    if (const char *w = getenv("IOSRUN_OSLOG")) { std::string s; for (const char *c = w; *c; c++) { if (*c == ',') s += '+'; s += *c; } if (strcmp(w, "all")) s += '+'; snprintf(SH->logs, sizeof SH->logs, "%s", s.c_str()); SH->logsv = 1; }
    Locked l; SH->spaces = sh_new<ShMap<i32, Space *>>(); SH->host = port_new(K_HOST); SH->clocks[0] = port_new(K_CLOCK, 0); SH->clocks[1] = port_new(K_CLOCK, 1); SH->iomain = port_new(K_IOMAIN);
}

// ---- ports ------------------------------------------------------------------------------------------------------------
Port *port_new(Kind k, u64 kobj) { Port *p = sh_new<Port>(); p->kind = k; p->kobj = kobj; p->refs = 1; return p; }
void port_ref(Port *p) { p->refs++; }
void iokit_free(Port *p);
// One of two linked signals (mach_eventlink, src/mach.cpp) has no user any more: both are over, and who waits for either is told
void link_end(Port *p) { for (Port *q : {(Port *)p->kobj2, p}) if (q && q->kobj) { q->kobj = q->kobj2 = 0; wake_later(&q->seq); } }
void port_unref(Port *p) { if (--p->refs == 0) { if (p->kind == K_LINK) link_end(p); if (p->kind == K_IOOBJ) iokit_free(p); if (p->kind == K_VOUCHER && p->kobj) sh_delete((Voucher *)p->kobj); if (p->kind == K_MEM) { if (p->ctx) sh_free((void *)p->ctx); if (Port *of = (Port *)p->tail) { p->tail = nullptr; port_unref(of); } } sh_delete(p); } }
static void news(Port *p) {                       // p has a message (or died): wake receivers and event queues
    if (p->waiters) wake_later(&p->seq); else p->seq++;
    auto tell = [](Port *q) { if (q->watched && q->rspace) { auto &e = q->rspace->events; if (std::find(e.begin(), e.end(), q) == e.end()) { port_ref(q); e.push_back(q); } wake_later(&q->rspace->evseq); } };
    tell(p); for (Port *s : p->sets) { if (s->waiters) wake_later(&s->seq); else s->seq++; tell(s); }
}
void msg_free(Msg *m, bool rights) {
    if (rights) { if (m->reply) drop_right(m->reply, m->replydisp); if (m->voucher) drop_right(m->voucher, MOVE_SEND); }
    for (u32 i = 0; i < m->ndesc; i++) { Desc &d = m->desc[i];
        if (rights && (d.type == 0 || d.type == 4) && d.port) drop_right(d.port, d.disp);
        if (d.type == 2) { if (rights) for (u32 k = 0; k < d.size; k++) if (d.ports[k]) drop_right(d.ports[k], d.disp); sh_free(d.ports); }
        sh_free(d.mem); }
    if (m->dst) port_unref(m->dst);
    sh_free(m->body); sh_free(m->desc); sh_free(m->aux); sh_delete(m);
}
void post(Port *dst, Msg *m) {
    if (dst->dead) { msg_free(m, true); return; }
    m->next = nullptr; m->dst = dst; port_ref(dst); if (dst->tail) dst->tail->next = m; else dst->head = m; dst->tail = m; dst->qn++; news(dst);
}
void notify(Port *so, i32 id, const void *body, u32 n) {      // consumes the send-once right
    Msg *m = sh_new<Msg>(); *m = {}; m->id = id; m->size = 24 + n; m->once = true; if (n) { m->body = (u8 *)sh_alloc(n); memcpy(m->body, body, n); }
    Port *p = so; if (p->sorights) p->sorights--; post(p, m); port_unref(p);
}
static void no_senders(Port *p) { if (p->kind == K_LINK && !p->srights) link_end(p); if (!p->srights && p->nsreq && !p->dead) { Port *n = p->nsreq; p->nsreq = nullptr; u32 b[3] = {0, 1, p->mscount}; notify(n, 70, b, 12); } }
// The receiver is gone, but someone asked to be given the port then (notice 69): it goes there alive, with its messages. launchd
// keeps its services' ports this way, and starts a service again only once it has them all back.
static bool give_back(Port *p) {
    Port *to = p->pdreq; if (!to) return false; p->pdreq = nullptr; p->rspace = nullptr; p->rname = 0; p->watched = false; p->mscount = p->seqno = 0; p->ctx = p->homectx; p->guarded = p->ctx; news(p);   // with the guard that its maker gave it
    for (Port *s : p->sets) { std::erase(s->members, p); port_unref(s); port_unref(p); } p->sets.clear();
    Msg *m = sh_new<Msg>(); *m = {}; m->id = 69; m->size = 40; m->once = m->complex = true; m->body = (u8 *)sh_alloc(16); memset(m->body, 0, 16); m->body[0] = 1; m->ndesc = 1; m->desc = (Desc *)sh_alloc(sizeof(Desc)); *m->desc = {}; m->desc->disp = MOVE_RECV; m->desc->port = p; port_ref(p);
    if (to->sorights) to->sorights--; post(to, m); port_unref(to); return true;
}
void port_die(Port *p) {
    if (p->dead || give_back(p)) return; p->dead = true; port_ref(p);
    while (Msg *m = p->head) { p->head = m->next; p->qn--; msg_free(m, true); } p->tail = nullptr;
    if (p->nsreq) { drop_right(p->nsreq, MOVE_SONCE); p->nsreq = nullptr; }
    news(p);
    for (Port *s : p->sets) { std::erase(s->members, p); port_unref(s); port_unref(p); } p->sets.clear();
    for (Port *q : p->members) { std::erase(q->sets, p); port_unref(p); port_unref(q); } p->members.clear();
    auto dn = std::move(p->dn); p->dn.clear();
    for (DnReq &r : dn) { if (r.sp && !r.sp->dead) if (Entry *e = entry(r.sp, r.name)) e->urefs++; u32 b[3] = {0, 1, r.name}; notify(r.notify, 72, b, 12); }
    p->rspace = nullptr; p->rname = 0; port_unref(p);
}
void drop_right(Port *p, u32 d) {
    if (d == MOVE_SEND) { if (p->srights) p->srights--; no_senders(p); port_unref(p); }
    else if (d == MOVE_SONCE) { if (p->dead) { if (p->sorights) p->sorights--; port_unref(p); } else if (p->kind == K_PORT) notify(p, 71, nullptr, 0); else port_unref(p); }
    else if (d == MOVE_RECV) { port_die(p); port_unref(p); }
}

// ---- names ------------------------------------------------------------------------------------------------------------
static u32 fresh(Space *s) {
    if (s->freed.size() > 64) { u32 n = s->freed.front(); s->freed.erase(s->freed.begin()); return n; }
    return s->next++ << 8 | 3;
}
static void stale(Space *s, const char *who, u32 n) { logf("iosrun: %s: %s: name %#x has no port (process %d)", s->name, who, n, s->pid); }
Entry *entry(Space *s, u32 n) {
    auto i = s->names.find(n | 3); if (i == s->names.end()) return nullptr; Entry &e = i->second; if (!e.p && e.type != T_DEAD) stale(s, "entry", n);
    if (e.p && e.p->dead && !(e.type & (T_SONCE | T_SET))) { s->byport.erase(e.p); e.p->srights -= (e.type & T_SEND) && e.p->srights; port_unref(e.p); e.p = nullptr; e.type = T_DEAD; if (!e.urefs) e.urefs = 1; }
    else if (e.p && e.p->dead) { port_unref(e.p); e.p = nullptr; e.type = T_DEAD; e.urefs = 1; }
    return &e;
}
static void forget(Space *s, u32 n) { s->names.erase(n | 3); u32 g = (n & 0xff) + 4; s->freed.push_back((n & ~0xffu) | (g > 0xff ? 3 : g)); }
Port *lookup(Space *s, u32 n, u32 type) { Entry *e = entry(s, n); return e && (e->type & type) ? e->p : nullptr; }
u32 name_of_send(Space *s, Port *p) {
    if (p->dead) { if (p->srights) p->srights--; port_unref(p); return ~0u; }
    auto i = s->byport.find(p);
    if (i != s->byport.end()) { Entry &e = s->names[i->second]; if (!e.p) stale(s, "send right", i->second); if (e.type & T_SEND) { e.urefs++; p->srights--; port_unref(p); } else { e.type |= T_SEND; e.urefs = 1; port_unref(p); } return i->second; }
    u32 n = fresh(s); s->names[n] = {p, T_SEND, 1}; s->byport[p] = n; return n;
}
u32 name_make_send(Space *s, Port *p) { if (!p) return 0; if (!p->dead) p->srights++; port_ref(p); return name_of_send(s, p); }
u32 name_recv(Space *s, Port *p, u32 want) {       // takes over the caller's reference
    p->rspace = s; auto i = s->byport.find(p);
    if (i != s->byport.end()) { Entry &e = s->names[i->second]; if (!e.p) stale(s, "receive right", i->second); e.type |= T_RECV; port_unref(p); return p->rname = i->second; }
    u32 n = want ? want | 3 : fresh(s); s->names[n] = {p, T_RECV, 0}; s->byport[p] = n; return p->rname = n;
}
u32 name_sonce(Space *s, Port *p) { if (p->dead) { port_unref(p); return ~0u; } u32 n = fresh(s); s->names[n] = {p, T_SONCE, 1}; return n; }
u32 name_set(Space *s, Port *p) { u32 n = fresh(s); p->rspace = s; p->rname = n; s->names[n] = {p, T_SET, 1}; return n; }
int copyin(Space *s, u32 n, u32 d, Port **out) {
    *out = nullptr; if (n == 0 || n == ~0u) return 0;
    Entry *e = entry(s, n); if (!e) return 15; if (e->type == T_DEAD) { if (d == COPY_SEND || d == MOVE_SEND || d == MOVE_SONCE) { if (d != COPY_SEND && --e->urefs == 0) forget(s, n); return 0; } return 17; }
    Port *p = e->p;
    switch (d) {
    case MAKE_SEND: if (!(e->type & T_RECV)) return 17; p->mscount++; p->srights++; port_ref(p); break;
    case MAKE_SONCE: if (!(e->type & T_RECV)) return 17; p->sorights++; port_ref(p); break;
    case COPY_SEND: if (!(e->type & T_SEND)) return 17; p->srights++; port_ref(p); break;
    case MOVE_SEND: if (!(e->type & T_SEND)) return 17; if (--e->urefs == 0) { e->type &= ~T_SEND; if (!e->type) { s->byport.erase(p); forget(s, n); } else port_ref(p); } else { p->srights++; port_ref(p); } break;
    case MOVE_SONCE: if (!(e->type & T_SONCE)) return 17; forget(s, n); break;
    case MOVE_RECV: if (!(e->type & T_RECV)) return 17; e->type &= ~T_RECV; p->rspace = nullptr; p->rname = 0; p->watched = false;
        for (Port *q : p->sets) { std::erase(q->members, p); port_unref(q); port_unref(p); } p->sets.clear();
        if (!e->type) { s->byport.erase(p); forget(s, n); } else port_ref(p); break;
    default: return 18; }
    *out = p; return 0;
}
Space *space_new(i32 pid) {
    Space *s = sh_new<Space>(); s->pid = pid; s->ver = ++SH->pidver; s->started = time(nullptr); s->task = port_new(K_TASK, (u64)s); s->taskname = port_new(K_TASKNAME, (u64)s); if (pid) (*SH->spaces)[pid] = s;
    s->names[0x203] = {s->task, T_SEND, 1}; s->byport[s->task] = 0x203; port_ref(s->task); s->task->srights++; s->next = 5;
    s->names[0x303] = {SH->host, T_SEND, 1}; s->byport[SH->host] = 0x303; port_ref(SH->host); SH->host->srights++; return s;
}
void surfaces_leave(Space *s);
void space_destroy(Space *s) {
    if (s->dead) return; s->dead = true; surfaces_leave(s); { auto maps = std::move(s->maps); s->maps.clear(); for (auto &[p, n] : maps) while (n--) port_unref(p); } std::vector<std::pair<Port *, u32>> all;
    for (auto &[n, e] : s->names) if (e.p) all.push_back({e.p, e.type});
    s->names.clear(); s->byport.clear();
    for (auto &[p, t] : all) {
        if (t & T_SET) { port_die(p); port_unref(p); continue; }
        if (t & T_SONCE) { drop_right(p, MOVE_SONCE); continue; }
        if ((t & T_SEND) && (t & T_RECV)) port_ref(p);
        if (t & T_RECV) drop_right(p, MOVE_RECV); if (t & T_SEND) drop_right(p, MOVE_SEND);
    }
    for (Port *&p : s->special) if (p) { drop_right(p, MOVE_SEND); p = nullptr; } for (Port *&p : s->registered) if (p) { drop_right(p, MOVE_SEND); p = nullptr; }
    for (Port *p : s->events) port_unref(p); s->events.clear();
    port_die(s->task); port_die(s->taskname); futex_wake(&s->evseq);
}
Space *space_of(Space *self, u32 n) { Port *p = lookup(self, n, T_SEND); return p && p->kind == K_TASK ? (Space *)p->kobj : nullptr; }

// ---- receiving ---------------------------------------------------------------------------------------------------------
static u32 trailer_size(u64 opt) { static const u8 z[9] = {8, 12, 20, 52, 60, 68, 68, 68, 68}; return z[std::min<u32>(8, (opt >> 24) & 0xf)]; }
u32 msg_wire_size(const Msg *m, u64 opt) { return ((m->size + 3) & ~3u) + trailer_size(opt); }
Msg *take(Port *p, u32 cap, bool large, u32 *toobig, Port **from, u64 opt) {   // the message and its trailer must both fit
    Port *q = nullptr; if (p->kind == K_SET) { for (size_t i = 0; i < p->members.size(); i++) if (p->members[i]->head) { q = p->members[i]; std::rotate(p->members.begin() + i, p->members.begin() + i + 1, p->members.end()); break; } } else if (p->head) q = p;
    if (!q) return nullptr; Msg *m = q->head; *from = q; *toobig = 0;
    if (msg_wire_size(m, opt) > cap) { *toobig = m->size; if (large) return nullptr; }
    q->head = m->next; if (!q->head) q->tail = nullptr; q->qn--; q->seqno++; return m;
}
i64 msg_receive_into(Thread &t, Msg *m, u64 buf, u32 cap, u64 aux, u32 auxcap, u64 opt, u32 *total, u32 *auxout) {
    u8 *b = (u8 *)untag(buf); const u32 sz = (m->size + 3) & ~3u, tr = std::min<u32>(trailer_size(opt), cap > sz ? cap - sz : 0); u32 h[6]; u64 ctx, seq;
    std::vector<u32> names; std::vector<std::vector<u32>> pn(m->ndesc); names.resize(m->ndesc);
    std::vector<u64> addr(m->ndesc);
    for (u32 i = 0; i < m->ndesc; i++) if (m->desc[i].type == 1 || m->desc[i].type == 3) { u32 n = m->desc[i].size; if (n) { addr[i] = vm_alloc(pgup(n)); memcpy((void *)addr[i], m->desc[i].mem, n); } }
    auto name = [&](Port *p, u32 d) -> u32 { if (!p) return 0; return d == MOVE_SEND ? name_of_send(g_space, p) : d == MOVE_SONCE ? name_sonce(g_space, p) : name_recv(g_space, p); };
    { Locked l; Port *d = m->dst; ctx = d->ctx; seq = d->seqno - 1; u32 rn = m->reply ? name(m->reply, m->replydisp) : 0;
      h[0] = (m->complex ? 1u << 31 : 0) | (m->reply ? m->replydisp : 0) | (m->once ? MOVE_SONCE : MOVE_SEND) << 8; h[1] = m->size; h[2] = rn; h[3] = d->rname; h[4] = 0; h[5] = m->id; if (m->voucher) { if (opt & 0x800) { h[4] = name(m->voucher, MOVE_SEND); h[0] |= MOVE_SEND << 16; } else drop_right(m->voucher, MOVE_SEND); }
      for (u32 i = 0; i < m->ndesc; i++) { Desc &q = m->desc[i]; if (q.type == 0 || q.type == 4) names[i] = name(q.port, q.disp); else if (q.type == 2) for (u32 k = 0; k < q.size; k++) pn[i].push_back(name(q.ports[k], q.disp)); } }
    memcpy(b, h, 24); if (m->size > 24) memcpy(b + 24, m->body, m->size - 24);
    if (m->complex) { u8 *p = b + 28; for (u32 i = 0; i < m->ndesc; i++) { Desc &q = m->desc[i];
        if (q.type == 0) { *(u32 *)p = names[i]; *(u64 *)(p + 4) = 0; p[10] = q.disp; p[11] = 0; p += 12; continue; }
        memset(p, 0, 16); p[10] = q.disp; p[11] = q.type;
        if (q.type == 4) { *(u64 *)p = q.ctx; *(u16 *)(p + 8) = q.gflags; *(u32 *)(p + 12) = names[i]; }
        else if (q.type == 2) { u64 a = 0; if (q.size) { a = vm_alloc(pgup(q.size * 4)); memcpy((void *)a, pn[i].data(), q.size * 4); } *(u64 *)p = a; p[8] = 1; p[9] = 1; *(u32 *)(p + 12) = q.size; }
        else { *(u64 *)p = addr[i]; p[8] = 1; p[9] = 1; p[10] = 0; *(u32 *)(p + 12) = q.size; } p += 16; } }
    struct { u32 type, size, seqno, uid, gid, tok[8]; u32 ctx[2]; u32 ad, labels; } T{0, trailer_size(opt), (u32)seq, m->uid, m->gid, {~0u, m->uid, m->gid, m->uid, m->gid, m->pid, 100000, m->pidver}, {(u32)ctx, (u32)(ctx >> 32)}, 0, 0};
    if (sz > m->size) memset(b + m->size, 0, sz - m->size); memcpy(b + sz, &T, std::min<u32>(tr, sizeof T));
    if (total) *total = sz + tr; if (auxout) *auxout = 0;
    if (aux && auxcap >= 8) { u64 zero = 0; if (m->aux && m->auxsize <= auxcap) { memcpy((void *)untag(aux), m->aux, m->auxsize); if (auxout) *auxout = m->auxsize; } else memcpy((void *)untag(aux), &zero, 8); }
    { Locked l; msg_free(m, false); } return 0;
}
