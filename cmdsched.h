/* Copyright (c) 2026 Sivert Gullberg Hansen. MIT licence: see LICENSE.
 * Portions ported from HLAE (advancedfx), MIT licence: see THIRD_PARTY.md.
 *
 * mirv_cmd addAtTick for liboacam: console commands that run when demo playback passes a tick,
 * with HLAE's rule (shared/CommandSystem.cpp): a command at tick T runs on the first frame past T,
 * when the frame before was at or before T. Seeking forward runs everything it skips, seeking back
 * runs nothing and arms the commands again. No CS2 here, so cmdsched_test.c runs it on any machine.
 */
#pragma once
#include <stddef.h>
#include <string.h>

#define CMDSCHED_MAX 256
#define CMDSCHED_LEN 256

typedef struct {
  double tick;
  char cmd[CMDSCHED_LEN];
} cmdsched_entry;

typedef struct {
  int n, off;  /* zeroed: empty and enabled, as in HLAE */
  double last; /* the demo tick of the frame before */
  cmdsched_entry e[CMDSCHED_MAX];
} cmdsched;

/* Kept in tick order; commands at the same tick run in the order they were added. */
static inline int cmdsched_add(cmdsched* s, double tick, const char* cmd) {
  size_t len = strlen(cmd);
  if (s->n == CMDSCHED_MAX || !len || len >= CMDSCHED_LEN) return 0;
  int i = s->n;
  while (i > 0 && s->e[i - 1].tick > tick) s->e[i] = s->e[i - 1], --i;
  s->e[i].tick = tick;
  memcpy(s->e[i].cmd, cmd, len + 1);
  ++s->n;
  return 1;
}

/* Copies the commands due at `tick` into `due`, each ending in NUL and the list in an empty string,
 * so running them (mirv_cmd clear, say) can't disturb the schedule. Returns how many. */
static inline int cmdsched_due(cmdsched* s, double tick, char* due, size_t size) {
  size_t used = 0;
  int count = 0;
  if (tick != 0) { /* the demo UI's previous-tick button passes through tick 0 */
    if (!s->off && s->last != tick)
      for (int i = 0; i < s->n; ++i) {
        size_t len = strlen(s->e[i].cmd) + 1;
        if (s->last <= s->e[i].tick && s->e[i].tick < tick && used + len < size)
          memcpy(due + used, s->e[i].cmd, len), used += len, ++count;
      }
    s->last = tick;
  }
  due[used] = 0;
  return count;
}
