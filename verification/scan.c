#include "../src/runtime/tmt_simd_scan.h"

size_t reference(const uint8_t *buf) {
  for (size_t i = 0; i < 16; ++i)
    if (buf[i] == '\n') return i;
  return 16;
}

size_t newline(const uint8_t *buf) {
  return tmt_simd_next_newline(buf, 16, 0);
}

size_t index_first(const uint8_t *buf) {
  uint32_t starts[2];
  size_t n = tmt_simd_index_lines(buf, 16, starts, 2);
  if (starts[0] != 0 || n < 1 || n > 2) return 17;
  if (n == 1) return 16;
  return starts[1] <= 16 ? starts[1] - 1 : 17;
}
