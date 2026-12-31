// What the display shows, for the window (tools/view): in the shared region, three pictures used in turn.
#pragma once
#include <cstdint>
constexpr uint64_t kScreenMagic = 0x6e65657263536f69;
struct Screen { uint64_t magic; uint32_t w, h, stride, slot; uint64_t seq, time, px[3];  uint32_t off; };
// Fingers and keys, from the window to the input drivers (src/hid.cpp). Write ev[wr % N], then raise wr and wake its futex.
struct Input { static constexpr uint32_t N = 256; uint32_t wr, rest; struct Event { uint64_t time; uint32_t kind, a, b, flags; float x, y; } ev[N]; };
// kind 1: a finger, a = 0 down 1 moved 2 up, x and y from 0 to 1, flags = the edge it came from; kind 2: a key, a = page << 16 | usage, b = down
