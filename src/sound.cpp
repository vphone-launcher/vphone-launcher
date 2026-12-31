// What the phone plays. Its sound driver (firmware/sound) hands over the finished mix, 48000 times a second a number for left and right, and a thread here gives it to the computer (os_sound_*).
// The two clocks are never quite the same: a small store lies between them, which is filled with silence when it runs dry and cut when it grows.
// IOSRUN_SOUND: off for none, or a file that gets the samples in place of the computer's speakers (raw, 32-bit float, stereo): for tests.
#include "guest.h"
#include "os.h"
#include <algorithm>
#include <condition_variable>
#include <csignal>
#include <mutex>
#include <sys/syscall.h>
#include <unistd.h>
#include <thread>
#include <vector>
namespace { constexpr u32 kStep = 480, kStart = 4 * kStep, kMost = 15 * kStep;                    // 10 ms, 40 ms, 150 ms
std::mutex g_mu; std::condition_variable g_cv; std::vector<float> g_have; bool g_on, g_alive; int g_rate;
void work() {
    sigset_t all; sigfillset(&all); pthread_sigmask(SIG_BLOCK, &all, nullptr);
    os_urgent((int)syscall(SYS_gettid), true); auto next = std::chrono::steady_clock::now(); float b[kStep * 2]; bool open = false, bad = false; u32 quiet = 0; const char *to = getenv("IOSRUN_SOUND"); FILE *f = to && *to && strcmp(to, "off") ? fopen(to, "ab") : nullptr; const bool none = to && !strcmp(to, "off");
    for (bool filling = true;;) {
        { std::unique_lock l(g_mu); if (!g_on && g_have.empty()) quiet++; else quiet = 0;
          if (quiet > 50) { if (open) os_sound_close(); open = bad = false; g_cv.wait(l, [] { return g_on; }); quiet = 0; filling = true; }      // half a second after the last sound the computer's device is free again
          if (g_have.size() > kMost * 2) g_have.erase(g_have.begin(), g_have.end() - kStart * 2); if (filling && g_have.size() >= (g_on ? kStart : 1) * 2) filling = false;
          const size_t n = filling ? 0 : std::min<size_t>(g_have.size(), kStep * 2); std::copy_n(g_have.begin(), n, b); std::fill(b + n, b + kStep * 2, 0.f); g_have.erase(g_have.begin(), g_have.begin() + n); if (n < kStep * 2) filling = true; }
        if (f) { fwrite(b, 8, kStep, f); fflush(f); }
        if (!f && !none && !open && !bad) { open = os_sound_open(g_rate); if (!open) { bad = true; logf("iosrun: this computer plays no sound"); } }
        if (!open || !os_sound_write(b, kStep)) { if (open) { os_sound_close(); open = false; } const auto n = std::chrono::steady_clock::now(); next = std::max(next + std::chrono::microseconds(1000000ull * kStep / g_rate), n); std::this_thread::sleep_until(next); }
    } }
}
u64 sound_call(u64 op, u64 a, u64 n) {
    switch (op) {
    case 0: logf("iosrun: %.*s", (int)std::min<u64>(n, 200), (const char *)a); return 0;
    case 1: { std::lock_guard l(g_mu); g_rate = n; g_on = true; if (!g_alive) { g_alive = true; std::thread(work).detach(); } g_cv.notify_one(); return 0; }
    case 2: { std::lock_guard l(g_mu); g_on = false; return 0; }
    case 3: { if (!a || n > 1 << 16) return 22; std::lock_guard l(g_mu); g_have.insert(g_have.end(), (const float *)a, (const float *)a + n * 2); return 0; }
    }
    return 22; }
