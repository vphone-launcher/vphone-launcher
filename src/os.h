// What the engine needs of the system it runs on: os_linux.cpp and os_windows.cpp do it, each empty on the other system (docs/WINDOWS.md). So far: waiting and memory.
#pragma once
#include <string>
#include <cstddef>
#include <cstdint>
#include <ctime>
#ifdef __linux__
#include <pthread.h>
using OsLock = pthread_mutex_t;
#else
struct OsLock { uint32_t v; };                    // 0 free, else the number of the process that holds it, + 1 if others wait
#endif

// Compare and wait, as a futex: sleeps while *w is v. 0: woken (or for no reason), else -1 and errno: EAGAIN (*w is not v), ETIMEDOUT, EINTR (a signal). end: by the monotonic clock, null for no end.
// shared: other processes that have this memory, at the same address, may wake.
long os_wait(void *w, uint32_t v, const timespec *end, bool shared = true);
long os_wake(void *w, int n = 0x7fffffff, bool shared = true);        // how many were woken

// A lock in shared memory that survives the end of the process that holds it
void os_lock_init(OsLock *l); void os_lock(OsLock *l); bool os_trylock(OsLock *l); void os_unlock(OsLock *l);

void os_process_gone(int pid);                    // the system's number of a process that has ended, from who saw it, before the number can be given out again (Windows: while a handle to it is open)
void os_stack_back();                             // gives back the memory of the calling thread's stack below here

// ---- memory: the program's own addresses are the host's. Pieces of 4K and up; prot: 1 read, 2 write, 0 neither. False: errno says why.
enum : int { kOver = 1, kSharedMap = 2 };         // flags. kOver: may take the place of what is there, else EEXIST; kSharedMap: writes are seen by others (else they stay ours)
bool os_map(uint64_t at, uint64_t size, int prot, int flags = 0);                           // empty memory
bool os_map_file(uint64_t at, uint64_t size, int prot, int fd, uint64_t off, int flags = 0);
bool os_map_region(uint64_t at, uint64_t size, int prot, uint64_t off, bool own);           // a piece of the shared region, over what is there; own: our writes stay ours
uint64_t os_map_any(uint64_t size, uint64_t align, int prot);                               // empty memory where the system likes, 0 if there is none
bool os_unmap(uint64_t at, uint64_t size); bool os_protect(uint64_t at, uint64_t size, int prot);
void os_unneeded(uint64_t at, uint64_t size);     // what is there may be lost
bool os_zero(uint64_t at, uint64_t size);         // empty from now on
struct OsPiece { uint64_t at, size, off; uint32_t prot; bool shared; };
bool os_piece(uint64_t a, OsPiece &o);            // the piece at an address or the next one after it, false: none
std::string os_maps();                             // all pieces and the files in them, written as in Linux's /proc/self/maps: for the debugger
long os_peek(void *to, uint64_t from, size_t n);  // reads what may not be there: how much could be read, -1 for nothing
bool os_reachable(uint64_t at, uint64_t size);    // before the system is given an address of the program's: Windows does not make memory for itself. False: something is missing there

bool os_region_open(const char *path, uint64_t at, uint64_t size, bool join);                // the shared region: made, or that of another process
void os_region_return(uint64_t at, uint64_t size);                                           // a part of it is not used any more, and empty from now on
int os_region_file(const char *path);             // the region for a library that maps parts of it again: a file's number, on Windows a section's handle
extern const double os_budget;                       // from how many GB on, by os_used, a phone's idle programs are ended
uint64_t os_used(int pid);                         // memory that a program has for itself, by its number in Space::linuxpid; 0: not known
// ---- the computer's speakers: stereo, 32-bit float, at one rate. Writing waits until there is room, so the caller keeps the device's time. False: there is no device, or not any more
bool os_sound_open(int rate); bool os_sound_write(const float *b, uint32_t frames); void os_sound_close();
void os_urgent(int tid, bool on);                  // a thread that must be on time (sound, a display's): before the others when both could run. Linux gives that to no plain user, so nothing happens there
void os_still(const char *folder);                // nothing in this folder changes while this program runs, so what is in it may be remembered
bool os_no_links(const char *path, bool last);     // whether the system can tell at once that no link is on the way to a file (last: nor is it one itself). False: look at each folder
bool os_fast_cores();                             // this program stays on the fast cores of a processor that has two kinds. False: not done here
