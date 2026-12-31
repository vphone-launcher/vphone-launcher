// The GPU driver's shared state: phone programs (gpu.cpp) put work in the host GPU library's own queue format into the shared region,
// one GPU process (gpuhost.cpp) runs the library over it and reports what is done.
#pragma once
#include "iokit.h"
constexpr u32 kRing = 0x40000, kRootRing = 0x4000 - 0x400, kRefs = 16384; constexpr u64 kListVA = 0x4000, kRecVA = 0x40000, kRecMax = 0x400000, kPlaceVA = kRecVA + kRecMax, kPlaceMax = kRefs * 16, kFirstVA = 0x500000, kTaskLen = 0x4000000000;
struct GRes { u32 id = 0, ref = 0, type = 0, recz = 0; u64 va = 0, size = 0, raw = 0, base = 0, state = 0, rec = 0; u32 surf = 0, under = 0, underz = 0; u64 underrec = 0; Port *lent = nullptr; bool shown = false, wide = false; };   // lent: the program's own memory, not ours; shown: a texture that the program reads without asking
struct GObj { u64 rec = 0; u32 recz = 0; };
struct GMap { u32 id = 0; u64 root = 0; };      // a surface the library knows, by its number there
constexpr u32 kWide = 1u << 31;                  // in the number of a card's picture: the surface as a turned device draws into it, wider than high
struct GCard { u32 fmt = 0; u32 ref = 0; u64 va = 0, size = 0, raw = 0, base = 0, bpr = 0; };   // a surface whose picture stays on the card: its object of the library's own task
struct GNote { u32 id = 0; u64 raw = 0, ring = 0; Port *port = nullptr; };
struct GMem { u64 raw = 0, base = 0; u32 size = 0; };
struct GList { u64 base = 0, va = 0; u32 left = 0; bool all = false; ShVec<u32> stale; };   // a version of a task's list of objects: the stamp that it was left at, and what changed since
struct GDev { u32 task = 0, refs = 1, nextres = 1, nextq = 1, nextn = 1, nextm = 1; bool gone = false; u64 traw = 0, root = 0, list = 0, recs = 0, table = 0; ShMap<u32, u64> leaf; ShVec<u64> raws; u64 va = kFirstVA, rec = 0; ShMap<u64, ShVec<u64>> freeva, freerec; ShMap<u32, GRes> res; ShMap<u32, GObj> objs; ShMap<u32, u32> queue; ShMap<u32, GNote> note; ShMap<u32, GMem> mem; u64 states = 0, stateraw = 0; ShVec<u32> freeid; ShVec<u64> chunks; u64 dirty = 0; ShMap<u32, u32> dead; char name[32] = {}; ShVec<GList> lists; u32 cur = 0, top = 0, hidden = 0; };   // dirty: what the program's CPU changed, see drain in gpu.cpp; dead: numbers that were deleted, and when
// Something to do once the queue has reached a stamp: tell a program that its commands are done, or give memory back.
struct GPend { u32 ring = 1, stamp = 0; GDev *dev = nullptr; u32 note = 0; u64 cb[2]{}; ShVec<u64> raws; u64 va = 0, vaz = 0, rec = 0, recz = 0; u32 id = 0, surf = 0; bool task = false; Port *lent = nullptr; };
struct Gpu { u32 state = 0, bell = 0, trace = 0x1000, alloc = 0x100; u64 raw = 0, root = 0, fifo = 0, ring = 0, info = 0, tracepage = 0; u32 wr[2]{}, stamp[2]{}; u8 tasks[256]{}; ShVec<GPend> pend; u64 tracked = 0, written = 0, maptable = 0, mapdesc = 0, mapring = 0; u32 mapwr = 0, nextmap = 1; ShVec<u32> mapfree; ShMap<u32, GMap> maps; u32 faults = 0; ShVec<GDev *> devs; GDev *own = nullptr; ShMap<u32, GCard> cards; u32 nextcard = 0; ShMap<u32, u32> wide; };
struct Picture { u64 base, size, bpr; u32 w, h, bpe; }; bool surface_picture(u32 id, Picture &p);   // whether it is a large picture for the display, and where. Lock held
u64 gpu_now(); void gpu_done(Gpu *g);   // lock held
inline u32 page_no(u64 a) { return (a - kShared) >> 14; }
bool surface_describe(u32 id, void *desc, u64 *base, u64 *size); bool surface_hold(u32 id); void surface_track(u32 id);   // lock held
Port *lend(u64 at, u64 size);
// Pictures whose writes we hear of (a program locks and unlocks a surface around them): a bit for each 4 KiB of the region. Lock held.
void gpu_track(u64 base, u64 size, bool on);
bool gpu_wide(u32 surf, u64 &base, u64 &bpr);      // whether the GPU drew into it for a turned device last, and where that picture is once it is fetched
void gpu_show(u32 surf); u32 gpu_fetch(u32 surf); void gpu_wait(u32 stamp); void gpu_changed(u32 surf);
