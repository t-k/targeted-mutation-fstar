/* main.c built so that the signal numbered TMT_TEST_SIGNAL arrives while main releases its last
   memory. A real signal cannot be timed to hit that moment. */
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "tmt_internal.h"
#include <signal.h>
#include <stdlib.h>
#include <string.h>

static void free_and_signal(void *memory, const char *name) {
  const char *number = getenv("TMT_TEST_SIGNAL");
  if (number && strcmp(name, "cfg_ptr") == 0) raise(atoi(number));
  free(memory);
}

#define free(memory) free_and_signal(memory, #memory)
#include "main.c"
