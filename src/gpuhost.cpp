// The GPU process: runs the host GPU library (reims-vgpu, which draws with Vulkan) over the queues in the shared region.
#include <sched.h>
#include "gpu.h"
#include <atomic>
#include <cstring>
#include <dlfcn.h>
#include <csignal>
#include <fcntl.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include "../third/reims-vgpu/crates/reims-vgpu-c/include/reims_vgpu.h"
#include <cstdarg>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
// The library asks a virtual machine (KVM) which memory was written, to copy only that to the card. There is none here: this descriptor
// stands for it, and its two questions are answered from Gpu::written.
static int g_kvm = -1; static void (*g_slot)(void *, u32, u64, u64, u64);
static int asked(u64 what, void *arg) {
    const u64 *t = (u64 *)SH->gpu->tracked; u64 *w = (u64 *)SH->gpu->written;
    if ((u32)what == 0x4010ae42) { struct A { u32 slot, pad; u64 *bits; } *a = (A *)arg; std::atomic_thread_fence(std::memory_order_seq_cst); for (u64 i = 0; i < kSharedSize >> 18; i++) a->bits[i] = __atomic_load_n(w + i, __ATOMIC_RELAXED) | ~__atomic_load_n(t + i, __ATOMIC_RELAXED); return 0; }
    if ((u32)what == 0xc018aec0) { struct A { u32 slot, n; u64 first; const u64 *bits; } *a = (A *)arg; for (u64 i = 0; i < (a->n + 63) / 64 && a->first / 64 + i < kSharedSize >> 18; i++) if (a->bits[i]) __atomic_fetch_and(w + a->first / 64 + i, ~a->bits[i], 5); return 0; }
    errno = ENOTTY; return -1;
}
#ifdef __linux__
extern "C" int ioctl(int fd, unsigned long what, ...) noexcept { va_list v; va_start(v, what); void *arg = va_arg(v, void *); va_end(v); return fd != g_kvm || fd < 0 ? syscall(SYS_ioctl, fd, what, arg) : asked(what, arg); }
#endif
static std::atomic<u32> g_irq; static void irq(void *, u32) { g_irq++; g_irq.notify_one(); }
// The library ended itself: say what work it was in, with the words of its commands and the objects of its task's list that they name.
static void last_words(int) {
    static bool once; if (once) _exit(1); once = true; Gpu *g = SH->gpu; const u32 fin = __atomic_load_n((u32 *)g->fifo + 1, 5); const u8 *ring = (u8 *)g->ring; auto word = [&](u32 at) { u32 v; for (int k = 0; k < 4; k++) ((u8 *)&v)[k] = ring[(at + k) % kRing]; return v; };
    u32 at = 0, end = g->wr[1]; for (u32 back = end > kRing ? end - kRing : 0, a = end; a > back; a -= 4) if (word(a - 4) == fin + 0x100 && (word(a - 12) >> 16) == 1) { at = a - 12; break; }
    for (int m = 0; at && at < end && m < 24; m++, at += word(at + 4)) { const u32 len = word(at + 4); logf("iosrun: the GPU library ended near command %u, %u bytes, stamp %#x", word(at) & 0xffff, len, word(at + 8)); if ((word(at) & 0xffff) != 67 || len > 4096) continue; const u32 p = at + 20, task = word(p), nr = word(p + 4), nc = word(p + 8); GDev *d = nullptr; for (GDev *x : g->devs) if (x->task == task) d = x; if (!d) continue;
    logf("  it is of %s: %u objects, %u runs", d->name, nr, nc); auto host = [&](u64 va) -> const u8 * { for (auto &[i, r] : d->res) if (va >= r.va && va < r.va + r.size) return (u8 *)r.base + (va - r.va); return nullptr; };
    for (u32 c = 0; c < nc; c++) { const u32 q = p + 12 + nr * 8 + c * 16; const u64 va = word(q) | (u64)word(q + 4) << 32; const u32 n = word(q + 8) / 4; const u32 *w = (const u32 *)host(va); if (!w) continue; for (u32 i = 0; i < n && i < 4096; i += 64) { std::string t; for (u32 k = i; k < n && k < i + 64; k++) { char b[12]; snprintf(b, sizeof b, " %x", w[k]); t += b; } logf("  run %u +%x:%s", c, i * 4, t.c_str()); } } }
}
// Drawing has 8.3 ms a frame: it stays on the fast cores of a processor that has two kinds (Intel's name them here). Threads started
// later follow.
void fast_cores() {
    if (getenv("IOSRUN_ANYCORE") || os_fast_cores()) return; char b[256] = ""; if (FILE *f = fopen("/sys/devices/cpu_core/cpus", "r")) { if (!fgets(b, sizeof b, f)) b[0] = 0; fclose(f); } cpu_set_t set; CPU_ZERO(&set);
    for (char *p = b; *p >= '0' && *p <= '9';) { long i = strtol(p, &p, 10), e = *p == '-' ? strtol(p + 1, &p, 10) : i; for (; i <= e && i < CPU_SETSIZE; i++) CPU_SET(i, &set); if (*p == ',') p++; }
    if (CPU_COUNT(&set) >= 4) sched_setaffinity(0, sizeof set, &set);
}
#ifdef _WIN32
static const char kLibrary[] = "/lib/reims_vgpu_c.dll";
#else
static const char kLibrary[] = "/lib/libreims_vgpu_c.so";
#endif
int gpu_main() {
    fast_cores();
    const char *shm = getenv("IOSRUN_JOIN"); if (!shm) return 64; signal(SIGABRT, last_words); const char *say = getenv("IOSRUN_GPULOG"); setenv("REIMS_VGPU_LOG", say ? say : "error", 0); if (const char *f = getenv("IOSRUN_LOG")) if (int o = open(f, O_WRONLY | O_APPEND | O_CLOEXEC); o >= 0) { dup2(o, 2); close(o); } ipc_init(shm); Gpu *g = SH->gpu; auto fail = [&](const char *w, const char *why) { logf("iosrun: the GPU process: %s: %s", w, why ? why : "?"); __atomic_store_n(&g->state, 3, 5); futex_wake(&g->state); return 1; };
    char exe[4096]{}; (void)!readlink("/proc/self/exe", exe, sizeof exe - 1); std::string dir(exe); dir = dir.substr(0, dir.rfind('/')); const char *lib = getenv("IOSRUN_GPULIB"); void *h = dlopen(lib ? lib : (dir + kLibrary).c_str(), RTLD_NOW | RTLD_LOCAL); if (!h) return fail("library", dlerror());
    auto f = [&](const char *n) { void *p = dlsym(h, n); if (!p) logf("iosrun: the GPU library has no %s", n); return p; }; auto create = (decltype(&rvg_device_create))f("rvg_device_create"); auto rd = (decltype(&rvg_device_mmio_read))f("rvg_device_mmio_read"); auto wr = (decltype(&rvg_device_mmio_write))f("rvg_device_mmio_write"); auto msg = (decltype(&rvg_status_message))f("rvg_status_message"); if (!create || !rd || !wr) return fail("library", "too old");
#ifdef _WIN32
    if (auto to = (decltype(&rvg_log_set_handler))f("rvg_log_set_handler")) to([](void *, RvgLogLevel, const char *t, size_t tn, const char *m, size_t mn) { logf("%.*s: %.*s", (int)tn, t, (int)mn, m); }, nullptr, RVG_LOG_ERROR);
#endif
    const int fd = os_region_file(shm); RvgMemoryRange r{0, kSharedSize, (void *)kShared}; RvgMemoryMap m{&r, 1}; RvgMemoryRangeFile mf{}; mf.fd = fd; RvgHostCallbacks cb{}; cb.struct_size = sizeof cb; cb.raise_interrupt = irq;
    auto icreate = (decltype(&rvg_iosurface_device_create))f("rvg_iosurface_device_create"); auto iwr = (decltype(&rvg_iosurface_device_mmio_write))f("rvg_iosurface_device_mmio_write"); if (!icreate || !iwr) return fail("library", "too old"); RvgIOSurfaceCallbacks ic{}; ic.struct_size = sizeof ic; ic.raise_interrupt = [](void *, uint32_t) {}; RvgIOSurfaceDeviceConfig iq{}; iq.struct_size = sizeof iq; iq.memory_map = &m; iq.callbacks = &ic; iq.guest_page_shift = 14; RvgIOSurfaceDevice *id = nullptr;
    RvgDeviceConfig c{}; c.use_iosurface_mapper = true; c.struct_size = sizeof c; c.display_port_count = 1; c.process_isolation = true; c.memory_map = &m; c.memory_files = &mf; c.callbacks = &cb; c.guest_page_shift = 14; RvgDirtySource ds{}; ds.struct_size = sizeof ds; ds.kvm_vm_fd = -1; if (!getenv("IOSRUN_COPYALL") && (g_slot = (decltype(g_slot))f("rvg_dirty_slot"))) { ds.kvm_vm_fd = g_kvm = eventfd(0, EFD_CLOEXEC); if (auto by = (void (*)(int (*)(u64, void *)))dlsym(h, "rvg_dirty_answered_by")) by(asked); ds.flush_vcpus = [](void *, u64) { return true; }; ds.for_each_slot = [](void *, void *to) { g_slot(to, 0, 0, kSharedSize, 0); return true; }; c.dirty_source = &ds; } RvgDevice *d = nullptr; if (RvgStatus s = create(&c, &d)) { return fail("device", msg ? msg(s) : "?"); }
    if (RvgStatus s = icreate(&iq, &id)) return fail("surfaces", msg ? msg(s) : "?"); auto pa = [](u64 a) { return a - kShared; }; iwr(id, 0x1030, 1); iwr(id, 0x1010, pa(g->maptable)); iwr(id, 0x1000, pa(g->mapring)); iwr(id, 0x1008, 1024);
    wr(d, 0x1034, 245); wr(d, 0x101c, page_no(g->root)); wr(d, 0x1030, page_no(g->fifo)); wr(d, 0x1004, 0x4000); wr(d, 0x1010, 0x400); wr(d, 0x1000, 1); if (rd(d, 0x1000) != 1) return fail("queue", "refused");
    std::thread([&] { for (u32 seen = 0;;) { g_irq.wait(seen); seen = g_irq; rd(d, 0x1018); __atomic_store_n((u32 *)(g->fifo + 16384 + 8), rd(d, 0x100c), 5);
        if (rd(d, 0x102c)) { const u32 root = rd(d, 0x103c), kid = ((u32 *)(g->root + 0x400))[2]; auto show = [&](const char *n, u64 ring, u32 cap, u32 at) { std::string s; for (u32 i = 0; i < 24; i++) { char b[12]; snprintf(b, sizeof b, " %x", *(u32 *)(ring + (at + 4 * i) % cap)); s += b; } logf("iosrun: the GPU refused a command on the %s queue:%s", n, s.c_str()); }; g->faults++; if (root != ~0u) { show("first", g->fifo + 0x400, kRootRing, root); wr(d, 0x1024, 0); } if (kid != ~0u) { show("work", g->ring, kRing, kid); wr(d, 0x1028, 1); } }
        Locked l; gpu_done(g); } }).detach();
    __atomic_store_n(&g->state, 2, 5); futex_wake(&g->state); logf("iosrun: the GPU process is ready"); u32 last[2]{}, lastmap = 0;
    for (u32 b = 0;;) { u32 w0, w1; { Locked l; w0 = g->wr[0]; w1 = g->wr[1]; } if (const u32 n = __atomic_load_n(&g->mapwr, 5); n != lastmap) iwr(id, 0x1018, lastmap = n); if (w0 != last[0]) wr(d, 0x1008, last[0] = w0); if (w1 != last[1]) { last[1] = w1; wr(d, 0x1020, 1); }
        timespec t; clock_gettime(CLOCK_MONOTONIC, &t); t.tv_sec += 1; futex_wait(&g->bell, b, &t); b = __atomic_load_n(&g->bell, 5); if (static i64 seen; clock_gettime(CLOCK_MONOTONIC, &t), t.tv_sec == seen) continue; else seen = t.tv_sec;   // once a second: is anyone left
#ifndef _WIN32   // there the region has no file, and all of a phone's programs end together
        struct stat st; if (stat(shm, &st)) _exit(0);
#endif
        bool any = false; { Locked l; for (auto &[p, s] : *SH->spaces) if (!s->dead && !kill(p, 0)) any = true; } if (!any) { unlink(shm); _exit(0); } }
}
