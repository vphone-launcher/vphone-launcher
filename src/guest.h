// ios-native: runs iPhone (device) userland on x86-64 Linux. Apple's dyld, libSystem and programs run unmodified; the
// boundary is the XNU system call (svc #0x80), answered by native code here. Guest address == host address.
#pragma once
#include <cstdint>
void unmoved(uint64_t at, uint64_t size);   // mach.cpp
#include <cstdint>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <vector>
#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/exclusive_monitor.h>
using u8 = uint8_t; using u16 = uint16_t; using u32 = uint32_t; using u64 = uint64_t;
using i16 = int16_t; using i32 = int32_t; using i64 = int64_t;
constexpr u64 kPage = 0x4000;                    // iOS pages are 16K
inline u64 pgup(u64 v) { return (v + kPage - 1) & ~(kPage - 1); }
inline u64 untag(u64 a) { return a & 0x00ffffffffffffffull; }

extern int g_trace;                              // IOSRUN_TRACE: 1 = system calls
[[noreturn]] void die(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// One iPhone thread: its registers live in jit.
inline int host_prot(u64 p) { return (p & 3) | (p & 4 ? 1 : 0); }   // code is read by the translator, also where the program may only run it
struct Thread {
    std::unique_ptr<Dynarmic::A64::Jit> jit;
    u64 tls = 0, tpidr = 0;
    u32 port = 0;                                // the thread's own Mach port name
    u64 tid = 0;
    u64 wq = 0;                                  // a work queue thread's allocation
    void *kq = nullptr; bool kqmanager = false;  // the event queue it serves
    std::atomic<int> held{0};                    // how often thread_suspend has stopped it (src/debug.cpp)
    std::atomic<int> want{0}, state{1}; int why = 0; u64 whyat = 0, passed = 0;     // src/debug.cpp
    bool done = false; u64 jump = 0, jump_sp = 0; // set by a call: leave, or go on somewhere else
    volatile u32 sigs = 0; int sigpid = 0; u64 fault = 0; bool faulted = false, fault_write = false; std::vector<struct Saved *> saved; u64 altsp = 0, altsize = 0;   // signals
    Thread(); ~Thread();
    u64 x(int i) const { return jit->GetRegister(i); }
    void setx(int i, u64 v) { jit->SetRegister(i, v); }
    void run(u64 pc, u64 sp);
    void InterpreterFallback(u64 pc, size_t n);
    void CallSVC(u32 swi);
    void ExceptionRaised(u64 pc, Dynarmic::A64::Exception e);
    void InstructionCacheOperationRaised(Dynarmic::A64::InstructionCacheOperation op, u64 a);
    void dump(const char *why);
};
extern thread_local Thread *t_cur;

// What translated code calls back into. The translations are shared by all threads, so this is one object that acts on
// the calling thread (t_cur).
struct Callbacks final : Dynarmic::A64::UserCallbacks {
    std::optional<u32> MemoryReadCode(u64 a) override;
    u8 MemoryRead8(u64 a) override { return *(u8 *)untag(a); }
    u16 MemoryRead16(u64 a) override { u16 v; memcpy(&v, (void *)untag(a), 2); return v; }
    u32 MemoryRead32(u64 a) override { u32 v; memcpy(&v, (void *)untag(a), 4); return v; }
    u64 MemoryRead64(u64 a) override { u64 v; memcpy(&v, (void *)untag(a), 8); return v; }
    Dynarmic::A64::Vector MemoryRead128(u64 a) override { Dynarmic::A64::Vector v; memcpy(&v, (void *)untag(a), 16); return v; }
    void MemoryWrite8(u64 a, u8 v) override { *(u8 *)untag(a) = v; }
    void MemoryWrite16(u64 a, u16 v) override { memcpy((void *)untag(a), &v, 2); }
    void MemoryWrite32(u64 a, u32 v) override { memcpy((void *)untag(a), &v, 4); }
    void MemoryWrite64(u64 a, u64 v) override { memcpy((void *)untag(a), &v, 8); }
    void MemoryWrite128(u64 a, Dynarmic::A64::Vector v) override { memcpy((void *)untag(a), &v, 16); }
    template <class T> bool cas(u64 a, T v, T e) { return __atomic_compare_exchange_n((T *)untag(a), &e, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
    bool MemoryWriteExclusive8(u64 a, u8 v, u8 e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive16(u64 a, u16 v, u16 e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive32(u64 a, u32 v, u32 e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive64(u64 a, u64 v, u64 e) override { return cas(a, v, e); }
    bool MemoryWriteExclusive128(u64 a, Dynarmic::A64::Vector v, Dynarmic::A64::Vector e) override {
        unsigned __int128 nv, ev; memcpy(&nv, &v, 16); memcpy(&ev, &e, 16);
        return __sync_bool_compare_and_swap((unsigned __int128 *)untag(a), ev, nv);
    }
    void InterpreterFallback(u64 pc, size_t n) override { t_cur->InterpreterFallback(pc, n); }
    void CallSVC(u32 swi) override { t_cur->CallSVC(swi); }
    void ExceptionRaised(u64 pc, Dynarmic::A64::Exception e) override { t_cur->ExceptionRaised(pc, e); }
    void InstructionCacheOperationRaised(Dynarmic::A64::InstructionCacheOperation op, u64 a) override { t_cur->InstructionCacheOperationRaised(op, a); }
    void AddTicks(u64) override {}
    u64 GetTicksRemaining() override { return ~0ull; }
    u64 GetCNTPCT() override;
};
extern Callbacks g_calls;

struct Image { u64 base = 0, slide = 0, entry = 0, end = 0; };
Image load_macho(const std::string &host_path, u64 want);

// memory (mem.cpp)
u64 vm_alloc(u64 size, u64 align = kPage, int prot = 3);
void commpage_init();
std::string file_text(const std::string &path);                          // a whole file, "" if there is none
std::string host_path(const char *guest, bool last = true);       // an iPhone path -> the Linux file
u64 dyld_infos(u64 *size);                                                      // debug.cpp: the list of a program's libraries, which dyld keeps
std::string guest_path(const std::string &host);
int map_shared_cache(u32 nfiles, u64 files, u32 nmaps, u64 maps);

// kernel calls
void bsd_call(Thread &t, int nr);
i64 mach_trap(Thread &t, int nr);
u64 mach_now();

// threads (threads.cpp) and semaphores (mach.cpp)
i64 sem_signal(u32 name, bool all);
i64 sem_wait(u32 name, const timespec *relative);
i64 thread_register(u64 start, u64 wqstart, u64 size, u64 data, u64 len);
i64 thread_create(u64 fn, u64 arg, u64 stack, u64 pth, u32 flags);
void thread_exit(Thread &t, u64 stack, u64 size, u64 wake);
int workq_kernreturn(Thread &t, u32 op, u64 item, i32 a, u32 pri, i64 &r);
int ulock_wait(u32 op, u64 a, u64 v, u64 ns, int *left);
int ulock_wake(u32 op, u64 a);
int semwait_signal(u32 cond, u32 mutex, bool timeout, bool relative, i64 sec, i32 nsec);

constexpr u32 kSysVol = 0x01000002, kDataVol = 0x01000005, kHomeVol = 0x01000007; u32 volume_of(u64 dev);  // the phone's disks: its system, its data and the user's home (/var/mobile): the same id from stat, statfs and getattrlist
struct stat; bool one_disk(); void place_volume(struct stat &s, const char *path, int fd);
std::string folder_by_number(u32 vol, u64 n);                            // the path of a folder whose number was given out; empty if not known
u64 ino_base(u64 dev);                                                // added to the file numbers of that Linux disk
const std::string &device_dir(), &system_dir();                                               // the folder of the phone that runs (src/mem.cpp)
bool in_trust_cache(const u8 *hash, u32 size);                           // is this signature hash one of the system's own programs
bool entitled(const char *key);                                         // does this program's signature carry it
struct Owner { u32 uid = 0, gid = 0, flags = 0; }; Owner owner_of(const char *path, int fd = -1); void set_owner(const char *path, int fd, u32 uid, u32 gid); void own_new(const std::string &path);   void set_flags(const char *path, int fd, u32 flags);   // files.cpp: owners and flags (chflags) live in the attribute user.ios
int get_attributes(const std::string &path, const std::string &guest, u64 list, u64 buf, u64 cap, u64 opt);   // files.cpp
i64 read_folder(int fd, u64 buf, u64 cap, u64 basep);
