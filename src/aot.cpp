// Apple's system libraries and dyld lie at the same addresses in every program, so they are translated once: a boot with IOSRUN_TRAIN=DIR
// notes what each program used, `aot.sh` translates all of it into one file, and every program maps that file (its pages are shared).
#include "guest.h"
#include "aotkey.h"
#include <dynarmic/interface/A64/a64.h>
#include <csignal>
#include <fcntl.h>
#include <mutex>
#include <sys/mman.h>
#include <sys/personality.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>
using namespace Dynarmic;
constexpr u64 kLo = 0x180000000, kHi = 0x300000000, kCodeAt = 0x7e0000200000;
constexpr u32 kConfig = 3;                                                                  // raise it when base_config() or oslog_code() changes
static std::shared_ptr<A64::Jit::SharedCode> g_code; std::string host_path(const std::string &p);
static bool usable() { static const bool b = !getenv("IOSRUN_NOAOT"); return b; }
const std::string &system_dir();
static std::string file() { static const std::string f = getenv("IOSRUN_AOT") ? getenv("IOSRUN_AOT") : system_dir() + "/aot/system.a64"; return f; }
static bool uuid(u8 *u) { static u8 is[16]; static const bool ok = [] { const std::string at = host_path("/System/Cryptexes/OS/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e"); int fd = open((at + "_x1").c_str(), O_RDONLY | O_CLOEXEC); if (fd < 0) fd = open(at.c_str(), O_RDONLY | O_CLOEXEC); const bool r = fd >= 0 && pread(fd, is, 16, 0x58) == 16; if (fd >= 0) close(fd); return r; }(); memcpy(u, is, 16); return ok; }
static u64 key() { return AOT_KEY * 31 + kConfig + A64::Jit::HostFeatures() * 0x9E3779B97F4A7C15ull; }
void aot_layout(char **argv) {                                                              // the same addresses in every program; what we start inherits it
    const int p = personality(0xffffffff); if (p != -1 && !(p & ADDR_NO_RANDOMIZE) && personality(p | ADDR_NO_RANDOMIZE) != -1 && !getenv("IOSRUN_LAYOUT")) { setenv("IOSRUN_LAYOUT", "1", 1); execv("/proc/self/exe", argv); }
    unsetenv("IOSRUN_LAYOUT");
}
void aot_before() { A64::Jit::SetCodeCacheAddress(kCodeAt); A64::Jit::SetFastDispatchEntries(0x4000); }          // before the shared code is made
static void note() {                                                                        // what this program used, for the next image
    static const char *dir = getenv("IOSRUN_TRAIN"); if (!dir || !g_code) return; static std::mutex mu; std::lock_guard g(mu); auto v = A64::Jit::GetDynamicDescriptors(*g_code, kLo, kHi); auto w = A64::Jit::GetUsedImageDescriptors(*g_code, kLo, kHi); v.insert(v.end(), w.begin(), w.end());
    const std::string f = std::string(dir) + "/" + std::to_string(getpid()) + "." + std::to_string((u64)time(nullptr) / 100000), t = f + ".new"; if (int fd = open(t.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644); fd >= 0) { (void)!write(fd, v.data(), v.size() * 8); close(fd); rename(t.c_str(), f.c_str()); }
}
void aot_after(std::shared_ptr<A64::Jit::SharedCode> code) {
    g_code = code; u8 u[16]; if (usable() && !getenv("IOSRUN_AOT_BUILD") && uuid(u) && !access(file().c_str(), R_OK)) { const size_t n = A64::Jit::LoadPersistentCache(*code, file(), u, key(), kLo, kHi, true); if (g_trace || !n) logf("iosrun: %zu translated blocks of the system loaded", n); }
    if (getenv("IOSRUN_TRAIN")) std::thread([] { sigset_t all; sigfillset(&all); pthread_sigmask(SIG_BLOCK, &all, nullptr); sleep(8); for (;;) { note(); sleep(30); } }).detach();
}
void aot_end(A64::Jit *jit) {                                                               // the program ends: note what it used, or make the image
    note(); const char *list = getenv("IOSRUN_AOT_BUILD"); if (!list || !jit || getppid() == 1 || getenv("IOSRUN_JOIN")) return; int fd = open(list, O_RDONLY); struct stat st; if (fd < 0 || fstat(fd, &st)) return; std::vector<u64> d(st.st_size / 8); (void)!read(fd, d.data(), d.size() * 8); close(fd);
    size_t done = 0; for (u64 x : d) { if (A64::Jit::ChunkCodeEnd(*g_code) > 400u << 20) break; jit->Pretranslate(x); done++; } u8 u[16]; if (!uuid(u)) return; const std::string t = file() + ".new"; const size_t n = A64::Jit::SavePersistentCache(*g_code, t, u, key(), kLo, kHi); if (n) rename(t.c_str(), file().c_str());
    logf("iosrun: %zu of %zu blocks translated, image of %zu MB", done, d.size(), n >> 20);
}
