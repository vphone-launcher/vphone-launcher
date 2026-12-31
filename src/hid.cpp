// The input drivers: Apple's IOHIDEventServicePlugin opens each event service of the registry ("esuc"), maps one data queue and sleeps on
// a port. The window (tools/view) puts fingers and keys into SH->input; a thread of the program that opened the services (backboardd)
// makes the events that the phone's own drivers would. The layout is that of
// IOHIDEventCreateDataInternal, each event with a head of its own (tools/hidprobe prints samples).
#include "guest.h"
#include "ipc.h"
#include "iokit.h"
#include "screen.h"
#include <signal.h>
#include <string.h>
#include <thread>
#include <vector>
u64 mach_now();
constexpr u32 kQueue = 0x4000 - 12;                                     // bytes after the queue's three words: size, head (reader), tail (writer)
struct Head { u64 time, sender; u32 options, attributes, count; } __attribute__((packed));
struct Digi { u32 size, type, options, depth; double x, y, z; u32 index, kind, identity, mask, children, buttons; double tip, barrel, twist; u32 orientation, pad; double quality, density, irregularity, major, minor, rest[3]; };
struct Key { u32 size, type, options, depth; u16 page, usage; u32 down, presses, flags; };
static_assert(sizeof(Digi) == 160 && sizeof(Key) == 32 && sizeof(Head) == 28);
enum { TOUCH = 1, KEYS, BUTTONS, OTHER };                                 // Obj: v[2] = which, v[3] = the queue, v[4] = the service's id
static std::vector<Obj *> g_open;                                         // this program's; the lock guards it
Input *hid_input() { if (!SH->input) { Input *i = (Input *)sh_alloc(sizeof(Input)); memset(i, 0, sizeof *i); SH->input = i; } return SH->input; }   // lock held
static void put(Obj *o, const void *b, u32 n) {                          // lock held; as XNU's IODataQueue::enqueue. Full: the event is lost
    if (!o->v[3] || !o->wake || o->wake->dead) return; u32 *q = (u32 *)o->v[3]; const u32 head = __atomic_load_n(&q[1], 5), tail = q[2], need = n + 4; u8 *d = (u8 *)(q + 3); u32 at, next;
    if (tail >= head) { if (tail + need <= kQueue) { at = tail; next = tail + need; } else if (head > need) { if (tail + 4 <= kQueue) memcpy(d + tail, &n, 4); at = 0; next = need; } else return; } else if (head - tail > need) { at = tail; next = tail + need; } else return;
    memcpy(d + at, &n, 4); memcpy(d + at + 4, b, n); __atomic_store_n(&q[2], next, 5); if (!o->wake->qn) { Msg *m = sh_new<Msg>(); *m = {}; m->size = 24; post(o->wake, m); }
}
static void event(const Input::Event &e) {                                // lock held
    if (e.kind == 1) { struct { struct { Head h; Digi d; } __attribute__((packed)) e[2]; } __attribute__((packed)) b{}; const bool on = e.a != 2; const u32 bits = on ? 0x30000 : 0;
        // a touch from the screen's edge says so, or no edge gesture begins; the window counts 1 top, 2 bottom, 4 right, 8 left, the event swaps the first two
        const u32 aim = (e.flags & 1 ? 2 : 0) | (e.flags & 2 ? 1 : 0) | (e.flags & 12), mask = (e.a == 1 ? 4u : 0x23u) | (aim ? 0x800 | aim << 24 : 0);
        for (int i = 0; i < 2; i++) { Digi d{}; b.e[i].h = {e.time, 0, bits | 1, 0, i ? 1u : 2u}; d.size = sizeof d; d.type = 11; d.options = bits | 0x80011; d.depth = i; d.x = e.x; d.y = e.y; d.mask = mask; if (i) { d.index = 1; d.kind = d.identity = d.orientation = 2; d.quality = d.density = d.irregularity = 1; d.major = d.minor = 5; } else { d.kind = 3; d.children = mask; } b.e[i].d = d; }
        for (Obj *o : g_open) if (o->v[2] == TOUCH) { b.e[0].h.sender = b.e[1].h.sender = o->v[4]; put(o, &b, sizeof b); } return; }
    struct { Head h; Key k; } __attribute__((packed)) b{}; b.h = {e.time, 0, 1, 0, 1}; b.k = {sizeof(Key), 3, 0x11, 0, (u16)(e.a >> 16), (u16)e.a, e.b, 0, 1}; const u64 want = e.a >> 16 == 7 ? KEYS : BUTTONS;
    for (Obj *o : g_open) if (o->v[2] == want) { b.h.sender = o->v[4]; put(o, &b, sizeof b); }
}
static void pump(Input *in, u32 rd) { for (;;) { u32 w; while ((w = __atomic_load_n(&in->wr, 5)) == rd) futex_wait(&in->wr, w, nullptr); Locked l; if (w - rd > Input::N) rd = w - Input::N; for (; rd != w; rd++) event(in->ev[rd % Input::N]); } }
void hid_open(Obj *o, u64 id, bool screen, u32 page) {                    // lock held
    o->v[2] = screen ? TOUCH : page == 7 || page == 1 ? KEYS : page == 12 ? BUTTONS : OTHER; o->v[4] = id; g_open.push_back(o); static bool on; if (on) return; on = true; Input *in = hid_input(); const u32 rd = in->wr;
    sigset_t all, old; sigfillset(&all); pthread_sigmask(SIG_SETMASK, &all, &old); std::thread(pump, in, rd).detach(); pthread_sigmask(SIG_SETMASK, &old, nullptr);
}
void hid_close(Obj *o) { std::erase(g_open, o); if (o->v[3]) sh_free((void *)o->v[3]); o->v[3] = 0; }     // lock held
u64 hid_queue(Obj *o) { if (!o->v[3]) { u32 *q = (u32 *)sh_alloc(kPage); memset(q, 0, kPage); q[0] = kQueue; o->v[3] = (u64)q; } return o->v[3]; }      // lock held
u32 hid_call(Obj *, Call &k) { return k.sel < 2 ? 0 : (u32)kUnsupported; }        // open and close; asking for a past event is refused
