// The part-of-a-picture format kp_live --frames --slices N writes and kp_view --slices reads: a 32-byte header,
// then rows x width x 4 bytes (rgb0) that replace rows [row0, row0 + rows) of a width x height picture.
// The picture's top is on the screen while its bottom is still on the air (each field in N parts, ~4 ms each
// for N = 4), as analog goggles show it, instead of every line waiting for the field's last one.
#pragma once
#include <cstdint>

namespace kp {

constexpr uint32_t kSliceMagic = 0x314c534b;  // "KSL1"

struct SliceHeader {
  uint32_t magic = kSliceMagic;
  uint16_t width = 0, height = 0;
  uint16_t row0 = 0, rows = 0;
  uint16_t flags = 0;  // 1: the field is whole with this part
  uint16_t pad = 0;
  float age_ms = 0;    // how old these rows' middle line was when they left the decoder (radio's estimate)
  uint32_t pad2 = 0;
  int64_t sent = 0;    // when it was written: QueryPerformanceCounter ticks (Windows; the same clock in every process)
};
static_assert(sizeof(SliceHeader) == 32, "SliceHeader is 32 bytes on the pipe");

}  // namespace kp
