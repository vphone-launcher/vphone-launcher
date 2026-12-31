// Mach ports and messages. Every process maps one shared region at the same address, so ports, their queues and each
// process's table of names are plain objects that all of them can use, under one lock.
#pragma once
#include "os.h"
#include <map>
#include <chrono>
#include "guest.h"
#include <list>
#include <pthread.h>
#include <unordered_map>
#include <vector>

void sh_pin(u64 at, u64 size); bool sh_pinned(u64 at);           // the GPU holds on to the 64 MB pieces of that range from now on; lock held
void *sh_alloc(size_t n, bool gpu = false);                        // from the shared region; the lock must be held
void sh_free(void *p);
template <class T> struct ShAlloc {
    using value_type = T; ShAlloc() = default; template <class U> ShAlloc(const ShAlloc<U> &) {}
    T *allocate(size_t n) { return (T *)sh_alloc(n * sizeof(T)); } void deallocate(T *p, size_t) { sh_free(p); }
    template <class U> bool operator==(const ShAlloc<U> &) const { return true; }
};
template <class T> using ShVec = std::vector<T, ShAlloc<T>>;
template <class K, class V> using ShMap = std::unordered_map<K, V, std::hash<K>, std::equal_to<K>, ShAlloc<std::pair<const K, V>>>;
using ShFree = std::map<u64, u64, std::less<u64>, ShAlloc<std::pair<const u64, u64>>>;   // free memory: where, how much
template <class T, class... A> T *sh_new(A &&...a) { return new (sh_alloc(sizeof(T))) T(std::forward<A>(a)...); }
template <class T> void sh_delete(T *p) { p->~T(); sh_free(p); }

enum Kind : u32 { K_PORT, K_SET, K_TASK, K_TASKNAME, K_THREAD, K_HOST, K_CLOCK, K_SEM, K_MEM, K_VOUCHER, K_TIMER, K_IOMAIN, K_IOOBJ, K_OTHER, K_LINK };
enum : u32 { T_SEND = 1 << 16, T_RECV = 1 << 17, T_SONCE = 1 << 18, T_SET = 1 << 19, T_DEAD = 1 << 20 };
enum : u32 { MOVE_RECV = 16, MOVE_SEND = 17, MOVE_SONCE = 18, COPY_SEND = 19, MAKE_SEND = 20, MAKE_SONCE = 21 };
struct Port; struct Space;
struct Model { std::string machine, board; u32 w, h; }; const Model &model(); const std::pair<std::string, std::string> &ios_version();   // 27.1, 24A94425   // the iPhone model this phone is, from its registry (iokit.cpp)
struct Desc { u8 type, disp, copy; u16 gflags; Port *port; void *mem; u32 size; Port **ports; u64 ctx; };
// On whose behalf a request is made: who asked first and who passed it on last, plus what libdispatch stores (keys 4 and 7).
struct Party { u64 unique; i32 pid; u32 flags, version, persona, uid, gid; u8 uuid[16]; };
struct Voucher { bool bank = false; Party first{}, last{}; struct { u32 cmd = 0, n = 0; u8 b[192]; } keep[9]; };
struct Msg {
    Msg *next; Port *dst; Port *reply; Port *voucher; u8 replydisp; bool once; i32 id; u32 size, ndesc; bool complex;   // size: with the header
    u8 *body; Desc *desc; u8 *aux; u32 auxsize; u32 uid, gid, pid, pidver, prio;
};
struct DnReq { Space *sp; u32 name; Port *notify; u32 id; };
struct Port {
    Kind kind = K_PORT; u32 refs = 0, srights = 0, sorights = 0, mscount = 0, seqno = 0, qn = 0; bool dead = false, guarded = false;
    Space *rspace = nullptr; u32 rname = 0;      // who may receive, and under which name
    u64 ctx = 0, homectx = 0, kobj = 0, kobj2 = 0; Msg *head = nullptr, *tail = nullptr; Port *nsreq = nullptr, *pdreq = nullptr; u32 seq = 0, waiters = 0; bool watched = false; u32 sched[6]{};           // sched, of a thread: shares time, fixed or real-time (0-2), the real-time numbers, importance
    ShVec<Port *> sets, members; ShVec<DnReq> dn;
};
struct Entry { Port *p; u32 type, urefs; };
struct Space {
    i32 pid = 0, linuxpid = 0; u32 waking = 0;                                  // its number in Linux's /proc; threads that have let go of the lock and still have programs to wake
    u32 ver = 0; bool dead = false; u32 next = 4; ShMap<u32, Entry> names; ShMap<Port *, u32> byport; ShVec<u32> freed;
    Port *task = nullptr, *taskname = nullptr, *special[16]{}, *registered[3]{}; u32 evseq = 0; ShVec<Port *> events;   // ports with news for this process's event queues
    char name[64]{}, path[512]{}, container[512]{}; i32 ppid = 0; u64 started = 0; i32 exitcode = -1; bool debugged = false, execwatch = false; u32 uid = 0, gid = 0, persona = 200; u32 csflags = 0x26006001; ShMap<u32, u32> surfs; ShMap<Port *, u32> maps; u32 idle = 0; i32 band = -1; u64 since = 0;   // idle: 1 says when it is busy, 2 may be ended when it is not, 4 busy; band: how much runningboardd wants to keep it, 0 not at all; since: of the last change; maps: memory entries this process has mapped, dropped when it ends
};
struct Shared {
    u64 magic; OsLock lock; u64 bump, end; void *freel[48]; ShFree *gpufree; Port *host, *clocks[2], *iomain, *hostspecial[64]; ShMap<i32, Space *> *spaces; u32 pidver; u64 boottime, coalition; Port **ioentries; ShMap<u32, struct Surface *> *surfaces; u32 lastsurface; struct Screen *screen; struct Gpu *gpu; struct NamedSem *sems; struct Input *input;
    u32 logsv; char logs[512]; char debug[64], debugsock[100]; struct Devices *devices; u64 pinned[4]; u32 memlevel, memseq; u32 near;   // near counts moves of the pointer over the window, a touch may follow (app/src/screen.cpp)
    // execs: the last programs that became another one (exec), execseq counts them: launchd waits for it to call a service that xpcproxy starts "running"
    // logs: whose system log messages go to ours: "NAME,NAME+", changed by build/view logs; logsv counts the changes (src/oslog.cpp)
    u32 execseq; i32 execs[256];
};
constexpr u64 kShared = 0x500000000000, kSharedSize = 16ull << 30;
#define SH ((Shared *)kShared)
extern Space *g_space;                           // this process
extern std::string g_shpath;
void ipc_init(const char *join);                 // join: the region's file, or null to make a new one
struct Locked { Locked(); ~Locked(); };          // holds the lock; its end also sends the wake-ups that piled up

// lock held
Port *port_new(Kind k, u64 kobj = 0); void port_ref(Port *p); void port_unref(Port *p); void port_die(Port *p);
u32 name_of_send(Space *s, Port *p);             // gives s a send right that the caller made (srights counted)
u32 name_make_send(Space *s, Port *p);           // makes a new send right for s
u32 name_recv(Space *s, Port *p, u32 want = 0);  // gives s the receive right
u32 name_sonce(Space *s, Port *p); u32 name_set(Space *s, Port *p);
Entry *entry(Space *s, u32 name); Port *lookup(Space *s, u32 name, u32 type);
int copyin(Space *s, u32 name, u32 disp, Port **out);   // 0, or a kern_return
void drop_right(Port *p, u32 disp);              // disp: 16, 17 or 18 as carried
Space *space_new(i32 pid); void space_destroy(Space *s); Space *space_of(Space *self, u32 taskname);
void post(Port *dst, Msg *m); void notify(Port *sonce, i32 id, const void *body, u32 n);
Msg *take(Port *p, u32 maxsize, bool large, u32 *toobig, Port **from, u64 opt); void msg_free(Msg *m, bool rights);

i64 msg_receive_into(Thread &t, Msg *m, u64 buf, u32 cap, u64 aux, u32 auxcap, u64 opt, u32 *total, u32 *auxout);   // lock not held
u32 msg_wire_size(const Msg *m, u64 opt);
void futex_wait(u32 *w, u32 v, const timespec *abs_mono); long futex_sleep(void *w, u32 v, const timespec *abs_mono, bool shared = true);
// Waits on a condition; a thread that sleeps for longer gives back the memory of its stack first.
template <class C, class L, class P> void sleep_on(C &c, L &l, P ready) { if (c.wait_for(l, std::chrono::milliseconds(300), ready)) return; l.unlock(); os_stack_back(); l.lock(); c.wait(l, ready); }
 void futex_wake(u32 *w, int n = 0x7fffffff);
