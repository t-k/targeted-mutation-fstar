#ifndef TMT_C_PROBE_H
#define TMT_C_PROBE_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef TMT_MAX_SITES
#define TMT_MAX_SITES 4096
#endif

typedef struct tmt_site_obs_s {
  const char *fst_file;
  uint32_t fst_line;
  bool registered;
  uint64_t count;
  bool has_below;
  int64_t max_below;
  bool has_eq;
  bool has_above;
  int64_t min_above;
  int64_t last_rhs;
  bool rhs_const;
  bool rhs_init;
  uint8_t op;
} tmt_site_obs;

static tmt_site_obs tmt_probe_sites[TMT_MAX_SITES];
static atomic_flag tmt_probe_lock = ATOMIC_FLAG_INIT;
static atomic_bool tmt_probe_registered = false;

static inline void tmt_probe_acquire(void) {
  while (atomic_flag_test_and_set_explicit(&tmt_probe_lock, memory_order_acquire)) {}
}

static inline void tmt_probe_release(void) {
  atomic_flag_clear_explicit(&tmt_probe_lock, memory_order_release);
}

static void tmt_probe_dump(void) {
  const char *path = getenv("TMT_TRACE_OUT");
  if (!path || !path[0]) return;
  /* Append mode prevents multiple translation units from truncating each other's traces. */
  FILE *fp = fopen(path, "a");
  if (!fp) return;
  tmt_probe_acquire();
  for (uint32_t i = 0; i < TMT_MAX_SITES; i++) {
    const tmt_site_obs *s = &tmt_probe_sites[i];
    if (!s->registered && s->count == 0) continue;
    fprintf(fp, "%u\t%s\t%u\t%llu\t%u\t%d\t%lld\t%d\t%d\t%lld\t%d\t%lld\n",
      i,
      s->fst_file ? s->fst_file : "",
      (unsigned)s->fst_line,
      (unsigned long long)s->count,
      (unsigned)s->op,
      s->has_below ? 1 : 0,
      (long long)s->max_below,
      s->has_eq ? 1 : 0,
      s->has_above ? 1 : 0,
      (long long)s->min_above,
      s->rhs_const ? 1 : 0,
      (long long)s->last_rhs);
  }
  tmt_probe_release();
  fclose(fp);
}

static inline void tmt_probe_ensure_atexit(void) {
  bool expected = false;
  if (atomic_compare_exchange_strong(&tmt_probe_registered, &expected, true)) {
    atexit(tmt_probe_dump);
  }
}

/* Pre-register a comparison site so unreached sites (count == 0) are emitted as UNREACHED. */
static inline void tmt_probe_register_loc(uint32_t site, const char *fst_file, uint32_t fst_line,
                                          uint8_t op, int64_t rhs) {
  if (site >= TMT_MAX_SITES) return;
  tmt_probe_ensure_atexit();
  tmt_probe_acquire();
  tmt_site_obs *s = &tmt_probe_sites[site];
  s->registered = true;
  s->fst_file = fst_file;
  s->fst_line = fst_line;
  s->op = op;
  if (!s->rhs_init) {
    s->rhs_init = true;
    s->rhs_const = true;
    s->last_rhs = rhs;
  }
  tmt_probe_release();
}

static inline void tmt_probe_record_loc(uint32_t site, const char *fst_file, uint32_t fst_line,
                                        uint8_t op, int64_t lhs, int64_t rhs) {
  if (site >= TMT_MAX_SITES) return;
  tmt_probe_ensure_atexit();
  tmt_probe_acquire();
  tmt_site_obs *s = &tmt_probe_sites[site];
  if (!s->registered && s->count == 0) {
    s->fst_file = fst_file;
    s->fst_line = fst_line;
  }
  s->registered = true;
  s->count++;
  s->op = op;
  if (!s->rhs_init) {
    s->rhs_init = true;
    s->rhs_const = true;
    s->last_rhs = rhs;
  } else if (s->last_rhs != rhs) {
    s->rhs_const = false;
  }
  if (lhs < rhs) {
    if (!s->has_below || lhs > s->max_below) {
      s->has_below = true;
      s->max_below = lhs;
    }
  } else if (lhs == rhs) {
    s->has_eq = true;
  } else {
    if (!s->has_above || lhs < s->min_above) {
      s->has_above = true;
      s->min_above = lhs;
    }
  }
  tmt_probe_release();
}

/* Signed 64-bit comparison probe: evaluates and returns exact signed comparison result. */
static inline bool tmt_probe_cmp_loc(uint32_t site, const char *fst_file, uint32_t fst_line,
                                     uint8_t op, int64_t lhs, int64_t rhs) {
  tmt_probe_record_loc(site, fst_file, fst_line, op, lhs, rhs);
  switch (op) {
    case 1: return lhs < rhs;
    case 2: return lhs <= rhs;
    case 3: return lhs > rhs;
    case 4: return lhs >= rhs;
    case 5: return lhs == rhs;
    case 6: return lhs != rhs;
    default: return false;
  }
}

/* Unsigned 64-bit comparison probe: preserves exact unsigned semantics (e.g. UINT64_MAX > 0). */
static inline bool tmt_probe_cmp_u64_loc(uint32_t site, const char *fst_file, uint32_t fst_line,
                                         uint8_t op, uint64_t lhs, uint64_t rhs) {
  if (lhs <= (uint64_t)INT64_MAX && rhs <= (uint64_t)INT64_MAX) {
    tmt_probe_record_loc(site, fst_file, fst_line, op, (int64_t)lhs, (int64_t)rhs);
  }
  switch (op) {
    case 1: return lhs < rhs;
    case 2: return lhs <= rhs;
    case 3: return lhs > rhs;
    case 4: return lhs >= rhs;
    case 5: return lhs == rhs;
    case 6: return lhs != rhs;
    default: return false;
  }
}

#endif
