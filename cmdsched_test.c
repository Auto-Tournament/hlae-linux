/* cc -std=c11 -Wall -Wextra -o cmdsched_test cmdsched_test.c && ./cmdsched_test */
#include "cmdsched.h"
#include <assert.h>
#include <stdio.h>

static char due[CMDSCHED_MAX * CMDSCHED_LEN + 1];

/* Runs one frame at `tick` and returns the commands it ran, joined by '|'. */
static const char* frame(cmdsched* s, double tick) {
  static char joined[1024];
  joined[0] = 0;
  cmdsched_due(s, tick, due, sizeof due);
  for (const char* c = due; *c; c += strlen(c) + 1) {
    if (joined[0]) strcat(joined, "|");
    strcat(joined, c);
  }
  return joined;
}

int main(void) {
  static cmdsched s;
  assert(cmdsched_add(&s, 300, "c") && cmdsched_add(&s, 220, "a") && cmdsched_add(&s, 220, "b")); /* out of order */
  assert(s.n == 3 && !strcmp(s.e[0].cmd, "a") && !strcmp(s.e[1].cmd, "b") && !strcmp(s.e[2].cmd, "c"));

  assert(!strcmp(frame(&s, 100), ""));
  assert(!strcmp(frame(&s, 220), ""));    /* reaching T is not passing it */
  assert(!strcmp(frame(&s, 221), "a|b")); /* the first frame past T */
  assert(!strcmp(frame(&s, 221), ""));    /* a repeated tick runs nothing */
  assert(!strcmp(frame(&s, 0), ""));      /* tick 0 is skipped and does not move the last tick */
  assert(!strcmp(frame(&s, 400), "c"));
  assert(!strcmp(frame(&s, 150), ""));             /* seeking back runs nothing */
  assert(!strcmp(frame(&s, 500), "a|b|c"));        /* and arms everything again; seeking forward runs what it skips */

  s.off = 1;
  assert(!strcmp(frame(&s, 100), "") && !strcmp(frame(&s, 250), "")); /* disabled, but the last tick still moves */
  s.off = 0;
  assert(!strcmp(frame(&s, 260), ""));
  assert(!strcmp(frame(&s, 301), "c"));

  char long_cmd[CMDSCHED_LEN + 1];
  memset(long_cmd, 'x', CMDSCHED_LEN), long_cmd[CMDSCHED_LEN] = 0;
  assert(!cmdsched_add(&s, 1, long_cmd) && !cmdsched_add(&s, 1, ""));
  s.n = 0; /* mirv_cmd clear */
  for (int i = 0; i < CMDSCHED_MAX; ++i) assert(cmdsched_add(&s, i, "echo"));
  assert(!cmdsched_add(&s, 1, "echo")); /* full */
  puts("cmdsched ok");
  return 0;
}
