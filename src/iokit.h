// Shared by the device registry (iokit.cpp) and the drivers behind it.
#pragma once
#include "ipc.h"
#include <string_view>
// ---- property values ---------------------------------------------------------------------------------------------------
struct Item; struct Val { char t = 0; std::string s; u64 n = 0; u32 bits = 0; std::vector<Item> v; Val(); Val(const Val &); Val(Val &&) noexcept; ~Val(); Val &operator=(const Val &); Val &operator=(Val &&) noexcept;    // d(ict) a(rray) s(et) S(tring) D(ata) N(umber) B(ool)
    const Val *get(std::string_view k) const; bool list() const { return t == 'a' || t == 's'; } };
struct Item { std::string first; Val second; };
bool same(const Val &a, const Val &b); bool parse(const void *b, size_t n, Val &o); std::string to_bin(const Val &v);
// A handle that is not a registry entry: 1 iterator, 2 notification (also an iterator), 3 connection to a driver, 4 surface.
struct Obj { u32 what; int cur = 0; char plane[32]{}; ShVec<int> list; u32 pos = 0; ShVec<std::pair<ShVec<int>, u32>> stack; int node = 0; Port *wake = nullptr; u32 type = 0, id = 0; char cls[48]{}; u64 v[8]{}; Obj(u32 w) : what(w) {} };
struct Call { u32 sel = 0; std::vector<u64> in; std::string sin; std::vector<u64> out; std::string sout; u64 cap = 0; Port *wake = nullptr; std::vector<u64> ref; };   // out: as many as the caller has room for
enum : u32 { kNotFound = 0xe00002f0, kUnsupported = 0xe00002c7, kBadArg = 0xe00002c2, kNoRes = 0xe00002be, kNoDevice = 0xe00002c0, kNoSpace = 0xe00002db, kNoMem = 0xe00002bd, kError = 0xe00002bc };
u32 surface_call(Obj *c, Call &k); u32 surface_trap(u32 index, u64 a, u64 b, u64 c, u64 d); void surface_drop(u32 id);   // the last with the lock held
u32 display_call(Obj *c, Call &k); u32 keystore_call(Obj *c, Call &k);
void hid_open(Obj *o, u64 id, bool screen, u32 page); void hid_close(Obj *o); u64 hid_queue(Obj *o); u32 hid_call(Obj *c, Call &k);   // the first three with the lock held
bool gpu_ready(); u32 gpu_call(Obj *c, Call &k); u32 gpu_trap(Obj *c, u32 index, const u64 *a); void gpu_port(Obj *c, u64 ref, Port *p); void gpu_close(Obj *c);   // the last with the lock held; v[7] is the connection's GDev
