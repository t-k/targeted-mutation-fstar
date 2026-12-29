#ifndef TMT_C_PROBE_H
#define TMT_C_PROBE_H

#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#if defined(_POSIX_C_SOURCE) || defined(_XOPEN_SOURCE) || defined(_GNU_SOURCE) || defined(_DEFAULT_SOURCE) || defined(__APPLE__)
#define TMT_PROBE_HAVE_SIGACTION 1
#endif
#endif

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

typedef struct tmt_probe_unit_s {
  tmt_site_obs *sites;
  uint32_t max_sites;
  atomic_flag *lock;
  atomic_flag dumped;
  struct tmt_probe_unit_s *next;
} tmt_probe_unit;

static tmt_site_obs tmt_probe_sites[TMT_MAX_SITES];
static atomic_flag tmt_probe_lock = ATOMIC_FLAG_INIT;
static atomic_bool tmt_probe_registered = false;
static tmt_probe_unit tmt_probe_local_unit = {
  tmt_probe_sites, TMT_MAX_SITES, &tmt_probe_lock, ATOMIC_FLAG_INIT, NULL
};

#if !defined(_WIN32) && defined(TMT_PROBE_HAVE_SIGACTION)
#if defined(__GNUC__) || defined(__clang__)
__attribute__((weak)) _Atomic(tmt_probe_unit *) tmt_probe_global_units_head = NULL;
__attribute__((weak)) atomic_bool tmt_probe_global_sig_installed = false;
__attribute__((weak)) char tmt_probe_global_out_path[4096] = {0};
__attribute__((weak)) atomic_flag tmt_probe_global_sig_active = ATOMIC_FLAG_INIT;
#else
static _Atomic(tmt_probe_unit *) tmt_probe_global_units_head = NULL;
static atomic_bool tmt_probe_global_sig_installed = false;
static char tmt_probe_global_out_path[4096] = {0};
static atomic_flag tmt_probe_global_sig_active = ATOMIC_FLAG_INIT;
#endif
#endif

static inline void tmt_probe_acquire(void) {
  while (atomic_flag_test_and_set_explicit(&tmt_probe_lock, memory_order_acquire)) {}
}

static inline void tmt_probe_release(void) {
  atomic_flag_clear_explicit(&tmt_probe_lock, memory_order_release);
}

#if !defined(_WIN32) && defined(TMT_PROBE_HAVE_SIGACTION)
static void tmt_probe_write_all(int fd, const char *buf, size_t len) {
  while (len > 0) {
    ssize_t w = write(fd, buf, len);
    if (w <= 0) break;
    buf += (size_t)w;
    len -= (size_t)w;
  }
}

static size_t tmt_probe_append_u64(char *dst, size_t cap, size_t pos, uint64_t v) {
  char tmp[32];
  size_t n = 0;
  do {
    tmp[n++] = (char)('0' + (v % 10ULL));
    v /= 10ULL;
  } while (v > 0 && n < sizeof(tmp));
  while (n > 0 && pos < cap) {
    dst[pos++] = tmp[--n];
  }
  return pos;
}

static size_t tmt_probe_append_i64(char *dst, size_t cap, size_t pos, int64_t v) {
  uint64_t mag;
  if (v < 0) {
    if (pos < cap) dst[pos++] = '-';
    mag = (uint64_t)(-(v + 1)) + 1ULL;
  } else {
    mag = (uint64_t)v;
  }
  return tmt_probe_append_u64(dst, cap, pos, mag);
}

static size_t tmt_probe_append_str(char *dst, size_t cap, size_t pos, const char *s) {
  if (!s) return pos;
  while (*s && pos < cap) {
    dst[pos++] = *s++;
  }
  return pos;
}

static size_t tmt_probe_append_ch(char *dst, size_t cap, size_t pos, char c) {
  if (pos < cap) dst[pos++] = c;
  return pos;
}

static void tmt_probe_dump_unit_signal_safe(int fd, tmt_probe_unit *u) {
  if (!u || !u->sites || !u->lock) return;
  if (atomic_flag_test_and_set_explicit(&u->dumped, memory_order_acq_rel)) return;
  /* Non-blocking try-lock: if a writer holds the lock (same or other thread), skip this unit
     to avoid deadlock and data races; the #PARTIAL marker already notifies the collector. */
  if (atomic_flag_test_and_set_explicit(u->lock, memory_order_acquire)) return;
  char line[1536];
  for (uint32_t i = 0; i < u->max_sites; i++) {
    const tmt_site_obs *s = &u->sites[i];
    if (!s->registered && s->count == 0) continue;
    size_t pos = 0;
    pos = tmt_probe_append_u64(line, sizeof(line), pos, (uint64_t)i);
    pos = tmt_probe_append_ch(line, sizeof(line), pos, '\t');
    pos = tmt_probe_append_str(line, sizeof(line), pos, s->fst_file ? s->fst_file : "");
    pos = tmt_probe_append_ch(line, sizeof(line), pos, '\t');
    pos = tmt_probe_append_u64(line, sizeof(line), pos, (uint64_t)s->fst_line);
    pos = tmt_probe_append_ch(line, sizeof(line), pos, '\t');
    pos = tmt_probe_append_u64(line, sizeof(line), pos, s->count);
    pos = tmt_probe_append_ch(line, sizeof(line), pos, '\t');
    pos = tmt_probe_append_u64(line, sizeof(line), pos, (uint64_t)s->op);
    pos = tmt_probe_append_ch(line, sizeof(line), pos, '\t');
    pos = tmt_probe_append_ch(line, sizeof(line), pos, s->has_below ? '1' : '0');
    pos = tmt_probe_append_ch(line, sizeof(line), pos, '\t');
    pos = tmt_probe_append_i64(line, sizeof(line), pos, s->max_below);
    pos = tmt_probe_append_ch(line, sizeof(line), pos, '\t');
    pos = tmt_probe_append_ch(line, sizeof(line), pos, s->has_eq ? '1' : '0');
    pos = tmt_probe_append_ch(line, sizeof(line), pos, '\t');
    pos = tmt_probe_append_ch(line, sizeof(line), pos, s->has_above ? '1' : '0');
    pos = tmt_probe_append_ch(line, sizeof(line), pos, '\t');
    pos = tmt_probe_append_i64(line, sizeof(line), pos, s->min_above);
    pos = tmt_probe_append_ch(line, sizeof(line), pos, '\t');
    pos = tmt_probe_append_ch(line, sizeof(line), pos, s->rhs_const ? '1' : '0');
    pos = tmt_probe_append_ch(line, sizeof(line), pos, '\t');
    pos = tmt_probe_append_i64(line, sizeof(line), pos, s->last_rhs);
    pos = tmt_probe_append_ch(line, sizeof(line), pos, '\n');
    tmt_probe_write_all(fd, line, pos);
  }
  atomic_flag_clear_explicit(u->lock, memory_order_release);
}

static void tmt_probe_signal_handler(int sig) {
  if (tmt_probe_global_out_path[0]) {
    int fd = open(tmt_probe_global_out_path, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd >= 0) {
      /* Always write #PARTIAL marker on every signal path before re-raising, even if concurrent
         signals race; leading newline guarantees separation from any truncated prior line. */
      static const char partial_marker[] = "\n#PARTIAL\n";
      tmt_probe_write_all(fd, partial_marker, sizeof(partial_marker) - 1);
      if (!atomic_flag_test_and_set_explicit(&tmt_probe_global_sig_active, memory_order_acq_rel)) {
        tmt_probe_unit *u = atomic_load_explicit(&tmt_probe_global_units_head, memory_order_acquire);
        while (u != NULL) {
          tmt_probe_dump_unit_signal_safe(fd, u);
          u = u->next;
        }
      }
      close(fd);
    }
  }
  struct sigaction dfl;
  dfl.sa_handler = SIG_DFL;
  sigemptyset(&dfl.sa_mask);
  dfl.sa_flags = 0;
  sigaction(sig, &dfl, NULL);
  raise(sig);
}

static void tmt_probe_install_sigaction_if_default(int sig) {
  struct sigaction old;
  if (sigaction(sig, NULL, &old) != 0) return;
  if ((old.sa_flags & SA_SIGINFO) != 0 || old.sa_handler != SIG_DFL) return;
  struct sigaction sa;
  sa.sa_handler = tmt_probe_signal_handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0;
  sigaction(sig, &sa, NULL);
}
#endif

static void tmt_probe_dump(void) {
  if (atomic_flag_test_and_set_explicit(&tmt_probe_local_unit.dumped, memory_order_acq_rel)) return;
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
#if !defined(_WIN32) && defined(TMT_PROBE_HAVE_SIGACTION)
    const char *path = getenv("TMT_TRACE_OUT");
    if (path && path[0]) {
      /* Link this translation unit into the process-wide list for signal dumps. */
      tmt_probe_unit *head = atomic_load_explicit(&tmt_probe_global_units_head, memory_order_relaxed);
      do {
        tmt_probe_local_unit.next = head;
      } while (!atomic_compare_exchange_weak_explicit(
                 &tmt_probe_global_units_head, &head, &tmt_probe_local_unit,
                 memory_order_release, memory_order_relaxed));

      bool sig_expected = false;
      if (atomic_compare_exchange_strong(&tmt_probe_global_sig_installed, &sig_expected, true)) {
        size_t i = 0;
        while (path[i] && i + 1 < sizeof(tmt_probe_global_out_path)) {
          tmt_probe_global_out_path[i] = path[i];
          i++;
        }
        tmt_probe_global_out_path[i] = '\0';
        tmt_probe_install_sigaction_if_default(SIGABRT);
        tmt_probe_install_sigaction_if_default(SIGTERM);
        tmt_probe_install_sigaction_if_default(SIGINT);
        tmt_probe_install_sigaction_if_default(SIGSEGV);
#ifdef SIGBUS
        tmt_probe_install_sigaction_if_default(SIGBUS);
#endif
        tmt_probe_install_sigaction_if_default(SIGFPE);
        tmt_probe_install_sigaction_if_default(SIGILL);
      }
    }
#endif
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
  } else if (site < TMT_MAX_SITES) {
    /* Count the visit without fabricating signed operands or a threshold. */
    tmt_probe_ensure_atexit();
    tmt_probe_acquire();
    tmt_site_obs *s = &tmt_probe_sites[site];
    if (!s->registered) {
      s->fst_file = fst_file;
      s->fst_line = fst_line;
    }
    s->registered = true;
    s->op = op;
    s->count++;
    if (rhs > (uint64_t)INT64_MAX) {
      s->rhs_const = false;
    } else if (!s->rhs_init) {
      s->last_rhs = (int64_t)rhs;
      s->rhs_const = true;
    } else if (s->last_rhs != (int64_t)rhs) {
      s->rhs_const = false;
    }
    s->rhs_init = true;
    tmt_probe_release();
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
