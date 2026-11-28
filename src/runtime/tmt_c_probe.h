#ifndef TMT_C_PROBE_H
#define TMT_C_PROBE_H

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef TMT_MAX_SITES
#define TMT_MAX_SITES 4096
#endif

typedef struct tmt_site_obs_s {
  const char *fst_file;
  uint32_t fst_line;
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
static bool tmt_probe_registered = false;

static void tmt_probe_dump(void) {
  const char *path = getenv("TMT_TRACE_OUT");
  if (!path || !path[0]) return;
  FILE *fp = fopen(path, "w");
  if (!fp) return;
  for (uint32_t i = 0; i < TMT_MAX_SITES; i++) {
    const tmt_site_obs *s = &tmt_probe_sites[i];
    if (s->count == 0) continue;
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
  fclose(fp);
}

static inline void tmt_probe_record_loc(uint32_t site, const char *fst_file, uint32_t fst_line,
                                        uint8_t op, int64_t lhs, int64_t rhs) {
  if (site >= TMT_MAX_SITES) return;
  if (!tmt_probe_registered) {
    tmt_probe_registered = true;
    atexit(tmt_probe_dump);
  }
  tmt_site_obs *s = &tmt_probe_sites[site];
  if (s->count == 0) {
    s->fst_file = fst_file;
    s->fst_line = fst_line;
  }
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
}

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

#endif
