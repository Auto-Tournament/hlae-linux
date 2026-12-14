/* cc -std=c11 -Wall -Wextra -o cmdsched_test cmdsched_test.c -lm && ./cmdsched_test */
#include "cmdsched.h"
#include <assert.h>

static char due[CMDSCHED_MAX * CMDSCHED_LEN + 1];

/* Runs one frame and returns the commands it ran, joined by '|'. */
static const char* frame(cmdsched* s, double tick, double time) {
  static char joined[1024];
  joined[0] = 0;
  cmdsched_due(s, tick, time, due, sizeof due);
  for (const char* c = due; *c; c += strlen(c) + 1) {
    if (joined[0]) strcat(joined, "|");
    strcat(joined, c);
  }
  return joined;
}

/* Sends one console line and returns the reply. */
static const char* con(cmdsched* s, const char* line) {
  static char out[8192];
  cmdsched_console(s, line, out, sizeof out);
  return out;
}

static void write_file(const char* path, const char* text) {
  FILE* f = fopen(path, "wb");
  assert(f && fputs(text, f) >= 0 && !fclose(f));
}

int main(void) {
  static cmdsched s = {.last_tick = -1, .last_time = -1};

  /* Ticks: a command at T runs on the first frame past T; seeking forward runs what it skips, back arms it again. */
  assert(!strcmp(con(&s, "addAtTick 300 c"), "ok") && !strcmp(con(&s, " ADDATTICK 220 a"), "ok"));
  assert(!strcmp(con(&s, "addAtTick 220 b"), "ok"));
  assert(s.n == 3 && !strcmp(s.e[0].cmd, "a") && !strcmp(s.e[1].cmd, "b") && !strcmp(s.e[2].cmd, "c"));
  assert(!strcmp(frame(&s, 100, 1), ""));
  assert(!strcmp(frame(&s, 220, 1), ""));       /* reaching T is not passing it */
  assert(!strcmp(frame(&s, 220.25, 1), "a|b")); /* CS2's tick includes the interpolation amount */
  assert(!strcmp(frame(&s, 220.25, 1), ""));    /* a repeated tick runs nothing */
  assert(!strcmp(frame(&s, 0, 1), ""));         /* tick 0 is skipped and does not move the last tick */
  assert(!strcmp(frame(&s, 400, 1), "c"));
  assert(!strcmp(frame(&s, 150, 1), ""));
  assert(!strcmp(frame(&s, 500, 1), "a|b|c")); /* all of them, unlike HLAE's tree walk */
  assert(!strcmp(con(&s, "enabled 0"), "ok") && !strcmp(frame(&s, 100, 1), "") && !strcmp(frame(&s, 250, 1), ""));
  assert(!strcmp(con(&s, "enabled"), "mirv_cmd enabled 0|1 - Disable / enable command system.\nCurrent value: 0"));
  assert(!strcmp(con(&s, "enabled 1"), "ok") && !strcmp(frame(&s, 301, 1), "c")); /* disabled, the last tick still moved */

  /* Time, scheduled on curtime alongside the ticks; tick 0 (no demo) does not hold it up. */
  assert(!strcmp(con(&s, "addAtTime 12.5 t1"), "ok"));
  assert(!strcmp(frame(&s, 0, 12.5), ""));
  assert(!strcmp(frame(&s, 0, 12.6), "t1"));
  /* add and addTick schedule at the last frame's time and tick, so they run on the next frame. */
  assert(!strcmp(con(&s, "add now_time"), "ok") && !strcmp(con(&s, "addTick now_tick"), "ok"));
  assert(!strcmp(frame(&s, 302, 12.7), "now_tick|now_time"));
  assert(!strcmp(con(&s, "addAtTick 400"), "ok") && !strcmp(frame(&s, 401, 12.8), "")); /* empty, as HLAE allows */

  /* The index: tick commands, then time commands. */
  assert(!strcmp(con(&s, "print"),
                 "index: tick -> command\n"
                 "0: 220.000000 (eps=1) -> a\n"
                 "1: 220.000000 (eps=1) -> b\n"
                 "2: 300.000000 (eps=1) -> c\n"
                 "3: 301.000000 (eps=1) -> now_tick\n"
                 "4: 400.000000 (eps=1) -> \n"
                 "----\n"
                 "index: time -> command\n"
                 "5: 12.500000 (eps=1) -> t1\n"
                 "6: 12.600000 (eps=1) -> now_time\n"
                 "----\n"
                 "Command system is enabled (mirv_cmd enabled is 1)."));
  assert(!strcmp(con(&s, "remove 4"), "ok") && s.n == 6 && !strcmp(s.e[4].cmd, "t1"));
  assert(!strcmp(con(&s, "remove 9"), "AFXERROR: Invalid command index.") && s.n == 6);
  assert(!strcmp(con(&s, "remove x"), "AFXERROR: Invalid command index.") && s.n == 6);

  /* edit startTick / startTime move every command of that kind, so the first starts there. */
  assert(!strcmp(con(&s, "edit startTick 1000"), "ok"));
  assert(s.e[0].low == 1000 && s.e[2].low == 1080 && s.e[3].low == 1081 && s.e[4].low == 12.5);
  assert(!strcmp(con(&s, "edit startTime 20"), "ok") && s.e[4].low == 20 && fabs(s.e[5].low - 20.1) < 1e-9);
  frame(&s, 2000, 30);
  assert(!strcmp(con(&s, "edit start"), "ok") && s.e[0].low == 2000 && s.e[4].low == 30);
  assert(!strcmp(con(&s, "edit startTick"), "ok") && s.e[0].low == 2000);
  assert(!strcmp(con(&s, "edit startTime"), "ok") && s.e[4].low > 30 && s.e[4].low < 30.000001);

  /* edit cmd: start and end move the whole interval unless noAuto; the index can change. */
  assert(!strcmp(con(&s, "edit cmd 0 start 5000"), "ok") && !strcmp(s.e[3].cmd, "a") && s.e[3].high == 5000);
  assert(!strcmp(con(&s, "edit cmd 3 end noAuto 5100"), "ok") && s.e[3].low == 5000 && s.e[3].high == 5100);
  assert(!strcmp(con(&s, "edit cmd 3 end 5200"), "ok") && s.e[3].low == 5100 && s.e[3].high == 5200);
  assert(!strcmp(con(&s, "edit cmd 3 epsilon 0"), "ok") && !s.e[3].eps);
  assert(!strcmp(con(&s, "edit cmd 3 cmd echo \"a b\""), "ok") && !strcmp(s.e[3].cmd, "echo a b")); /* HLAE joins the words */
  assert(!strcmp(con(&s, "edit cmd 3 epsilon"), "mirv_cmd edit cmd 3 epsilon 0|1 - Closed (1) or open (0) interval end.\nCurrent value: 0"));
  assert(!strncmp(con(&s, "edit cmd 3 curves print"), "AFXERROR: curves", 16));
  /* A quoted command keeps its `;` as one command; epsilon re-inserts it last among equal intervals, as HLAE does. */
  static cmdsched t = {.last_tick = -1, .last_time = -1};
  assert(!strcmp(con(&t, "addAtTick 9 x"), "ok") && !strcmp(con(&t, "addAtTick 9 \"echo a; echo b\""), "ok"));
  assert(!strcmp(con(&t, "edit cmd 0 epsilon 0"), "ok") && !strcmp(t.e[0].cmd, "echo a; echo b") && !strcmp(t.e[1].cmd, "x") && !t.e[1].eps);
  assert(!strcmp(con(&s, "edit cmd 7 start 1"), "AFXERROR: Invalid command index."));

  /* A range runs on every frame that overlaps it; with epsilon 0 its end is open. */
  frame(&s, 5000, 30);
  assert(!strcmp(frame(&s, 5150, 30), "echo a b"));
  assert(!strcmp(frame(&s, 5200, 30), "echo a b"));
  assert(!strcmp(frame(&s, 5201, 30), ""));

  /* HLAE XML: a round trip keeps order, ranges, epsilon and markup in commands; numbers to 6 decimals (%f), as in HLAE. */
  const char* path = "/tmp/cmdsched_test.xml";
  assert(!strcmp(con(&s, "addAtTick 7 echo <a & b>"), "ok"));
  char line[600];
  snprintf(line, sizeof line, "save \"%s\"", path);
  assert(!strcmp(con(&s, line), "Saving command system: OK."));
  static cmdsched back = {.last_tick = -1, .last_time = -1};
  snprintf(line, sizeof line, "load %s", path);
  assert(!strcmp(con(&back, line), "Loading command system: OK.") && back.n == s.n);
  for (int i = 0; i < s.n; ++i)
    assert(fabs(back.e[i].low - s.e[i].low) < 1e-6 && fabs(back.e[i].high - s.e[i].high) < 1e-6 && back.e[i].eps == s.e[i].eps &&
           back.e[i].time == s.e[i].time && !strcmp(back.e[i].cmd, s.e[i].cmd));

  /* As HLAE writes it (epsilon="1" on time commands), plus its older body-less form and entities. */
  write_file(path,
             "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<commandSystem>\n\t<commands>\n"
             "\t\t<c tick=\"64.000000\">\n\t\t\t<body>mirv_streams record start</body>\n\t\t</c>\n"
             "\t\t<c tick=\"10.000000\" end=\"20.000000\" epsilon=\"0\">\n\t\t\t<body>echo &quot;x&quot;</body>\n\t\t</c>\n"
             "\t\t<c t=\"1.500000\" epsilon=\"1\">\n\t\t\t<body>host_timescale 1</body>\n\t\t</c>\n"
             "\t\t<c tick=\"5\">echo legacy</c>\n"
             "\t</commands>\n</commandSystem>\n");
  assert(!strcmp(con(&back, line), "Loading command system: OK.") && back.n == 4);
  assert(!strcmp(back.e[0].cmd, "echo legacy") && back.e[0].low == 5);
  assert(!strcmp(back.e[1].cmd, "echo \"x\"") && back.e[1].high == 20 && !back.e[1].eps);
  assert(!strcmp(back.e[2].cmd, "mirv_streams record start") && back.e[2].eps);
  assert(back.e[3].time && back.e[3].low == 1.5 && back.e[3].eps && !strcmp(back.e[3].cmd, "host_timescale 1"));

  /* Curves are not ported: such a file fails and leaves the schedule as it was. */
  write_file(path,
             "<commandSystem><commands><c tick=\"1\" end=\"9\" formated=\"1\"><curve><p t=\"0\" v=\"1\"/></curve>"
             "<body>fov {0}</body></c></commands></commandSystem>");
  assert(!strcmp(con(&back, line), "Loading command system: ERROR (curves and formatted commands are not ported).") && back.n == 4);
  write_file(path, "<commandSystem><commands><c tick=\"1\"><body>echo &#65;</body></c></commands></commandSystem>");
  assert(!strcmp(con(&back, line), "Loading command system: ERROR.") && back.n == 4);
  write_file(path, "<commandSystem><commands><c tick=\"1\"><body>unclosed</c></commands></commandSystem>");
  assert(!strcmp(con(&back, line), "Loading command system: ERROR.") && back.n == 4);
  remove(path);
  assert(!strcmp(con(&back, line), "Loading command system: ERROR."));

  /* Limits, and anything unknown prints the usage. */
  char long_cmd[CMDSCHED_LEN + 20];
  memset(long_cmd, 'x', sizeof long_cmd - 1), long_cmd[sizeof long_cmd - 1] = 0;
  memcpy(long_cmd, "addAtTick 1 ", 12);
  assert(!strcmp(con(&s, long_cmd), "err too long or full"));
  assert(!strcmp(con(&s, "clear"), "ok") && s.n == 0);
  for (int i = 0; i < CMDSCHED_MAX; ++i) assert(cmdsched_add(&s, 0, i, i, 1, "echo"));
  assert(!strcmp(con(&s, "addAtTick 1 echo"), "err too long or full"));
  assert(!strncmp(con(&s, "addAtTick"), "mirv_cmd enabled [...]", 22) && !strncmp(con(&s, "bogus"), "mirv_cmd enabled [...]", 22));
  assert(!strncmp(con(&s, "clear now"), "mirv_cmd enabled [...]", 22) && s.n == CMDSCHED_MAX);
  puts("cmdsched ok");
  return 0;
}
