#ifndef TMT_SIMD_SCAN_H
#define TMT_SIMD_SCAN_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#elif defined(__x86_64__) && defined(__SSE2__)
#include <emmintrin.h>
#endif

/* Portable 16-lane byte mask helper: bit (i) is 1 iff lane i matched (for x86_64),
   or nibble (4*i) is 0xF iff lane i matched (for ARM64 NEON via vshrn_n_u16). */

#if defined(__aarch64__)
static inline uint64_t tmt_neon_movemask(uint8x16_t cmp) {
  const uint8x8_t narrowed = vshrn_n_u16(vreinterpretq_u16_u8(cmp), 4);
  return vget_lane_u64(vreinterpret_u64_u8(narrowed), 0);
}
#endif

/* Vectorized newline indexer: fills `line_starts[0..count-1]` with byte offsets of each 1-based line
   (line_starts[0] = 0, line_starts[k] = offset immediately after the k-th '\n').
   Returns total number of lines stored (up to `cap`). */
static inline size_t tmt_simd_index_lines(const uint8_t *buf, size_t len,
                                          uint32_t *line_starts, size_t cap) {
  if (cap == 0) return 0;
  size_t count = 0;
  line_starts[count++] = 0;
  size_t i = 0;

#if defined(__aarch64__)
  const uint8x16_t nl_vec = vdupq_n_u8('\n');
  while (i + 16 <= len && count < cap) {
    uint8x16_t v = vld1q_u8(buf + i);
    uint8x16_t cmp = vceqq_u8(v, nl_vec);
    uint64_t mask = tmt_neon_movemask(cmp);
    while (mask != 0 && count < cap) {
      unsigned lane = (unsigned)(__builtin_ctzll(mask) >> 2);
      line_starts[count++] = (uint32_t)(i + lane + 1);
      mask &= ~(0xFULL << (lane * 4));
    }
    i += 16;
  }
#elif defined(__x86_64__) && defined(__SSE2__)
  const __m128i nl_vec = _mm_set1_epi8('\n');
  while (i + 16 <= len && count < cap) {
    __m128i v = _mm_loadu_si128((const __m128i *)(buf + i));
    uint32_t mask = (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(v, nl_vec));
    while (mask != 0 && count < cap) {
      unsigned lane = (unsigned)__builtin_ctz(mask);
      line_starts[count++] = (uint32_t)(i + lane + 1);
      mask &= (mask - 1);
    }
    i += 16;
  }
#endif

  while (i < len && count < cap) {
    if (buf[i] == '\n') {
      line_starts[count++] = (uint32_t)(i + 1);
    }
    i++;
  }
  return count;
}

/* Vectorized scan to next '\n' starting at `pos`. Returns offset of '\n' or `len`. */
static inline size_t tmt_simd_next_newline(const uint8_t *buf, size_t len, size_t pos) {
  size_t i = pos;
#if defined(__aarch64__)
  const uint8x16_t nl_vec = vdupq_n_u8('\n');
  while (i + 16 <= len) {
    uint64_t mask = tmt_neon_movemask(vceqq_u8(vld1q_u8(buf + i), nl_vec));
    if (mask != 0) {
      return i + (size_t)(__builtin_ctzll(mask) >> 2);
    }
    i += 16;
  }
#elif defined(__x86_64__) && defined(__SSE2__)
  const __m128i nl_vec = _mm_set1_epi8('\n');
  while (i + 16 <= len) {
    uint32_t mask = (uint32_t)_mm_movemask_epi8(
      _mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(buf + i)), nl_vec));
    if (mask != 0) {
      return i + (size_t)__builtin_ctz(mask);
    }
    i += 16;
  }
#endif
  while (i < len && buf[i] != '\n') i++;
  return i;
}

/* Vectorized scan for next interesting C syntax byte:
   '\n', '#', '/', '"', '\'', '{', '}', '-', '<', '>', '=', '!'.
   Returns offset of first interesting byte >= pos, or `len`. */
static inline size_t tmt_simd_next_c_token(const uint8_t *buf, size_t len, size_t pos) {
  size_t i = pos;
#if defined(__aarch64__)
  const uint8x16_t v_nl = vdupq_n_u8('\n');
  const uint8x16_t v_hash = vdupq_n_u8('#');
  const uint8x16_t v_slash = vdupq_n_u8('/');
  const uint8x16_t v_dq = vdupq_n_u8('"');
  const uint8x16_t v_sq = vdupq_n_u8('\'');
  const uint8x16_t v_lb = vdupq_n_u8('{');
  const uint8x16_t v_rb = vdupq_n_u8('}');
  const uint8x16_t v_dash = vdupq_n_u8('-');
  const uint8x16_t v_lt = vdupq_n_u8('<');
  const uint8x16_t v_gt = vdupq_n_u8('>');
  const uint8x16_t v_eq = vdupq_n_u8('=');
  const uint8x16_t v_bang = vdupq_n_u8('!');
  while (i + 16 <= len) {
    uint8x16_t v = vld1q_u8(buf + i);
    uint8x16_t m0 = vorrq_u8(vorrq_u8(vceqq_u8(v, v_nl), vceqq_u8(v, v_hash)),
                             vorrq_u8(vceqq_u8(v, v_slash), vceqq_u8(v, v_dq)));
    uint8x16_t m1 = vorrq_u8(vorrq_u8(vceqq_u8(v, v_sq), vceqq_u8(v, v_lb)),
                             vorrq_u8(vceqq_u8(v, v_rb), vceqq_u8(v, v_dash)));
    uint8x16_t m2 = vorrq_u8(vorrq_u8(vceqq_u8(v, v_lt), vceqq_u8(v, v_gt)),
                             vorrq_u8(vceqq_u8(v, v_eq), vceqq_u8(v, v_bang)));
    uint64_t mask = tmt_neon_movemask(vorrq_u8(vorrq_u8(m0, m1), m2));
    if (mask != 0) {
      return i + (size_t)(__builtin_ctzll(mask) >> 2);
    }
    i += 16;
  }
#elif defined(__x86_64__) && defined(__SSE2__)
  const __m128i v_nl = _mm_set1_epi8('\n');
  const __m128i v_hash = _mm_set1_epi8('#');
  const __m128i v_slash = _mm_set1_epi8('/');
  const __m128i v_dq = _mm_set1_epi8('"');
  const __m128i v_sq = _mm_set1_epi8('\'');
  const __m128i v_lb = _mm_set1_epi8('{');
  const __m128i v_rb = _mm_set1_epi8('}');
  const __m128i v_dash = _mm_set1_epi8('-');
  const __m128i v_lt = _mm_set1_epi8('<');
  const __m128i v_gt = _mm_set1_epi8('>');
  const __m128i v_eq = _mm_set1_epi8('=');
  const __m128i v_bang = _mm_set1_epi8('!');
  while (i + 16 <= len) {
    __m128i v = _mm_loadu_si128((const __m128i *)(buf + i));
    __m128i m0 = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, v_nl), _mm_cmpeq_epi8(v, v_hash)),
                              _mm_or_si128(_mm_cmpeq_epi8(v, v_slash), _mm_cmpeq_epi8(v, v_dq)));
    __m128i m1 = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, v_sq), _mm_cmpeq_epi8(v, v_lb)),
                              _mm_or_si128(_mm_cmpeq_epi8(v, v_rb), _mm_cmpeq_epi8(v, v_dash)));
    __m128i m2 = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, v_lt), _mm_cmpeq_epi8(v, v_gt)),
                              _mm_or_si128(_mm_cmpeq_epi8(v, v_eq), _mm_cmpeq_epi8(v, v_bang)));
    uint32_t mask = (uint32_t)_mm_movemask_epi8(_mm_or_si128(_mm_or_si128(m0, m1), m2));
    if (mask != 0) {
      return i + (size_t)__builtin_ctz(mask);
    }
    i += 16;
  }
#endif
  while (i < len) {
    uint8_t c = buf[i];
    if (c == '\n' || c == '#' || c == '/' || c == '"' || c == '\'' ||
        c == '{' || c == '}' || c == '-' || c == '<' || c == '>' ||
        c == '=' || c == '!') {
      return i;
    }
    i++;
  }
  return len;
}

#endif
