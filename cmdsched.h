/* Copyright (c) 2026 Sivert Gullberg Hansen. MIT licence: see LICENSE.
 * Portions ported from HLAE (advancedfx), MIT licence: see THIRD_PARTY.md.
 *
 * mirv_cmd for liboacam (HLAE's shared/CommandSystem.cpp): console commands scheduled on the demo
 * tick or the game time. Each command covers an interval [low, high] (a single tick or time unless
 * loaded or edited otherwise) and runs on every frame whose step from the last frame overlaps it:
 * low < now, and last <= high (last < high when epsilon is 0). So a command at T runs on the first
 * frame past T, seeking forward runs what it skips, and seeking back runs nothing and arms it again.
 * Unlike HLAE's interval tree walk, which can skip some when several are due in one frame, every
 * due command runs, in index order. addCurves and formatted commands are not ported.
 * No CS2 here, so cmdsched_test.c runs it on any machine.
 */
#pragma once
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CMDSCHED_MAX 256
#define CMDSCHED_LEN 256

typedef struct {
  double low, high;
  int eps;  /* closed interval end (HLAE's epsilon) */
  int time; /* 1: game time, 0: demo tick */
  char cmd[CMDSCHED_LEN];
} cmdsched_entry;

/* Start it as {.last_tick = -1, .last_time = -1}: enabled, empty, no frame seen. */
typedef struct {
  int n, off;
  double last_tick, last_time; /* the frame before */
  cmdsched_entry e[CMDSCHED_MAX];
} cmdsched;

/* HLAE's order and index: tick commands, then time commands, each by start, then end, then when added. */
static inline int cmdsched_before(const cmdsched_entry* a, const cmdsched_entry* b) {
  if (a->time != b->time) return a->time < b->time;
  return a->low != b->low ? a->low < b->low : a->high < b->high;
}

static inline int cmdsched_insert(cmdsched* s, const cmdsched_entry* x) {
  if (s->n == CMDSCHED_MAX) return 0;
  int i = s->n;
  while (i > 0 && cmdsched_before(x, &s->e[i - 1])) s->e[i] = s->e[i - 1], --i;
  s->e[i] = *x;
  ++s->n;
  return 1;
}

static inline int cmdsched_add(cmdsched* s, int time, double low, double high, int eps, const char* cmd) {
  cmdsched_entry x = {low, high, eps, time, {0}};
  size_t len = strlen(cmd);
  if (len >= CMDSCHED_LEN) return 0;
  memcpy(x.cmd, cmd, len + 1);
  return cmdsched_insert(s, &x);
}

static inline cmdsched_entry cmdsched_take(cmdsched* s, int i) {
  cmdsched_entry x = s->e[i];
  memmove(&s->e[i], &s->e[i + 1], (size_t)(s->n - i - 1) * sizeof s->e[0]);
  --s->n;
  return x;
}

/* HLAE's edit startTick / startTime: moves the tick (or time) commands so the first starts at `start`. */
static inline void cmdsched_shift(cmdsched* s, int time, double start) {
  double by = NAN;
  for (int i = 0; i < s->n; ++i)
    if (s->e[i].time == time) {
      if (isnan(by)) by = start - s->e[i].low;
      s->e[i].low += by, s->e[i].high += by;
    }
}

static inline int cmdsched_overlaps(const cmdsched_entry* e, double last, double now) {
  return e->low < now && (e->eps ? last <= e->high : last < e->high);
}

/* Copies the commands due this frame into `due`, each ending in NUL and the list in an empty string, so
 * running them (mirv_cmd clear, say) can't disturb the schedule. Returns how many. A tick of 0 is not a
 * frame on the tick schedule: there is no demo, or the demo UI's previous-tick button passes through 0. */
static inline int cmdsched_due(cmdsched* s, double tick, double time, char* due, size_t size) {
  size_t used = 0;
  int count = 0;
  for (int kind = 0; kind < 2; ++kind) {
    double now = kind ? time : tick, *last = kind ? &s->last_time : &s->last_tick;
    if (!kind && tick == 0) continue;
    if (!s->off && *last != now)
      for (int i = 0; i < s->n; ++i) {
        size_t len = strlen(s->e[i].cmd) + 1;
        if (s->e[i].time == kind && s->e[i].cmd[0] && cmdsched_overlaps(&s->e[i], *last, now) && used + len < size)
          memcpy(due + used, s->e[i].cmd, len), used += len, ++count;
      }
    *last = now;
  }
  due[used] = 0;
  return count;
}

static inline void cmdsched_xml_text(FILE* f, const char* s) {
  for (; *s; ++s) {
    if (*s == '&') fputs("&amp;", f);
    else if (*s == '<') fputs("&lt;", f);
    else if (*s == '>') fputs("&gt;", f);
    else fputc(*s, f);
  }
}

/* HLAE's commandSystem XML. epsilon is written when it is 0, which both HLAE and cmdsched_load read back. */
static inline int cmdsched_save(const cmdsched* s, const char* path) {
  FILE* f = fopen(path, "wb");
  if (!f) return 0;
  fprintf(f, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<commandSystem>\n\t<commands>\n");
  for (int i = 0; i < s->n; ++i) {
    const cmdsched_entry* e = &s->e[i];
    fprintf(f, "\t\t<c %s=\"%f\"", e->time ? "t" : "tick", e->low);
    if (e->high != e->low) fprintf(f, " end=\"%f\"", e->high);
    if (!e->eps) fprintf(f, " epsilon=\"0\"");
    fprintf(f, ">\n\t\t\t<body>");
    cmdsched_xml_text(f, e->cmd);
    fprintf(f, "</body>\n\t\t</c>\n");
  }
  fprintf(f, "\t</commands>\n</commandSystem>\n");
  return fclose(f) == 0;
}

/* The value of attribute `name` in the tag [tag, end), or NULL. */
static inline const char* cmdsched_attr(const char* tag, const char* end, const char* name) {
  char pat[32];
  snprintf(pat, sizeof pat, " %s=\"", name);
  const char* a = strstr(tag, pat);
  return a && a < end ? a + strlen(pat) : NULL;
}

/* XML text [from, to) into `out` with entities decoded (rapidxml's set) and surrounding space trimmed. */
static inline int cmdsched_xml_value(const char* from, const char* to, char* out, size_t size) {
  while (from < to && isspace((unsigned char)*from)) ++from;
  while (to > from && isspace((unsigned char)to[-1])) --to;
  size_t k = 0;
  while (from < to) {
    unsigned long c = (unsigned char)*from++;
    if (c == '&') {
      static const char* const names[] = {"amp;", "lt;", "gt;", "quot;", "apos;"};
      static const char chars[] = "&<>\"'";
      int found = 0;
      for (int i = 0; i < 5 && !found; ++i)
        if (!strncmp(from, names[i], strlen(names[i])) && from + strlen(names[i]) <= to)
          c = (unsigned char)chars[i], from += strlen(names[i]), found = 1;
      if (!found && *from == '#') {
        char* stop;
        unsigned long v = from[1] == 'x' ? strtoul(from + 2, &stop, 16) : strtoul(from + 1, &stop, 10);
        if (*stop == ';' && stop < to && v && v < 0x110000) c = v, from = stop + 1;
      }
    }
    /* UTF-8 for numeric references, as rapidxml does. */
    char enc[4];
    size_t len = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
    if (len == 1) enc[0] = (char)c;
    else {
      for (size_t i = len - 1; i > 0; --i) enc[i] = (char)(0x80 | (c & 0x3F)), c >>= 6;
      enc[0] = (char)((len == 2 ? 0xC0 : len == 3 ? 0xE0 : 0xF0) | c);
    }
    if (k + len >= size) return 0;
    memcpy(out + k, enc, len), k += len;
  }
  out[k] = 0;
  return 1;
}

/* HLAE's commandSystem XML. 1 if loaded, 0 if unreadable, -1 if it uses curves or formatted commands, which
 * are not ported. The schedule only changes when the whole file loads. */
static inline int cmdsched_load(cmdsched* s, const char* path) {
  FILE* f = fopen(path, "rb");
  if (!f) return 0;
  static char buf[1 << 20];
  size_t n = fread(buf, 1, sizeof buf - 1, f);
  int whole = feof(f);
  fclose(f);
  buf[n] = 0;
  const char* list = strstr(buf, "<commandSystem");
  list = list ? strstr(list, "<commands") : NULL;
  if (!whole || !list) return 0;
  static cmdsched next;
  next.n = 0;
  for (const char* el = strstr(list, "<c"); el; el = strstr(el + 1, "<c")) {
    if (el[2] != ' ' && el[2] != '>' && el[2] != '/') continue; /* <commands>, <curve> */
    const char* tag_end = strchr(el, '>');
    if (!tag_end) return 0;
    const char* close = tag_end[-1] == '/' ? tag_end : strstr(tag_end, "</c>");
    if (!close) return 0;
    const char* formatted = cmdsched_attr(el, tag_end, "formated");
    if ((formatted && atoi(formatted)) || (close > tag_end && strstr(tag_end, "<curve") && strstr(tag_end, "<curve") < close))
      return -1;
    /* The last <body> wins; without one, the element's own text. */
    const char *from = tag_end + 1, *to = close;
    for (const char* b = strstr(tag_end, "<body>"); b && b < close; b = strstr(b + 6, "<body>")) {
      from = b + 6;
      to = strstr(from, "</body>");
      if (!to || to > close) return 0;
    }
    if (to == close && strchr(from, '<') && strchr(from, '<') < close) to = strchr(from, '<');
    char cmd[CMDSCHED_LEN];
    if (close == tag_end) cmd[0] = 0;
    else if (!cmdsched_xml_value(from, to, cmd, sizeof cmd)) return 0;
    const char* eps = cmdsched_attr(el, tag_end, "epsilon");
    const char* end = cmdsched_attr(el, tag_end, "end");
    for (int time = 0; time < 2; ++time) { /* an element with both tick and t is added to both, as in HLAE */
      const char* at = cmdsched_attr(el, tag_end, time ? "t" : "tick");
      if (!at) continue;
      double low = strtod(at, NULL);
      if (!cmdsched_add(&next, time, low, end ? strtod(end, NULL) : low, !eps || atoi(eps) != 0, cmd)) return 0;
    }
    el = close;
  }
  memcpy(s->e, next.e, (size_t)next.n * sizeof next.e[0]);
  s->n = next.n;
  return 1;
}

/* Console words are case-insensitive, as in HLAE. */
static inline int cmdsched_is(const char* word, const char* name) {
  for (; *word && *name; ++word, ++name)
    if (tolower((unsigned char)*word) != tolower((unsigned char)*name)) return 0;
  return !*word && !*name;
}

/* The next word of a console line into `w` ("quoted" or bare); returns what follows. */
static inline const char* cmdsched_word(const char* p, char* w, size_t size) {
  size_t k = 0;
  while (*p == ' ' || *p == '\t') ++p;
  int quoted = *p == '"';
  p += quoted;
  for (; *p && (quoted ? *p != '"' : *p != ' ' && *p != '\t'); ++p)
    if (k + 1 < size) w[k++] = *p;
  p += quoted && *p;
  w[k] = 0;
  return p;
}

static inline const char* cmdsched_rest(const char* p) {
  while (*p == ' ' || *p == '\t') ++p;
  return p;
}

__attribute__((format(printf, 3, 4))) static inline void cmdsched_say(char* out, size_t size, const char* fmt, ...) {
  size_t used = strlen(out);
  if (used + 1 >= size) return;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(out + used, size - used, fmt, ap);
  va_end(ap);
}

static inline void cmdsched_print(const cmdsched* s, char* out, size_t size) {
  for (int time = 0; time < 2; ++time) {
    cmdsched_say(out, size, "index: %s -> command\n", time ? "time" : "tick");
    for (int i = 0; i < s->n; ++i) {
      const cmdsched_entry* e = &s->e[i];
      if (e->time != time) continue;
      if (e->low == e->high) cmdsched_say(out, size, "%d: %f (eps=%d) -> %s\n", i, e->low, e->eps, e->cmd);
      else cmdsched_say(out, size, "%d: %f - %f (eps=%d) -> %s\n", i, e->low, e->high, e->eps, e->cmd);
    }
    cmdsched_say(out, size, "----\n");
  }
  cmdsched_say(out, size, s->off ? "COMMAND SYSTEM IS NOT ENABLED (mirv_cmd enabled is 0)." : "Command system is enabled (mirv_cmd enabled is 1).");
}

/* mirv_cmd edit cmd <index> start|end [noAuto] <value> | epsilon 0|1 | cmd <command>. */
static inline void cmdsched_edit_cmd(cmdsched* s, const char* p, char* out, size_t size) {
  char w[CMDSCHED_LEN], what[16];
  p = cmdsched_word(p, w, sizeof w);
  char* stop;
  long i = strtol(w, &stop, 10);
  p = cmdsched_word(p, what, sizeof what);
  if (!w[0] || *stop || i < 0 || i >= s->n) {
    cmdsched_say(out, size, "AFXERROR: Invalid command index.");
    return;
  }
  cmdsched_entry* e = &s->e[i];
  int start = cmdsched_is(what, "start"), end = cmdsched_is(what, "end");
  if (start || end) {
    p = cmdsched_word(p, w, sizeof w);
    int keep = cmdsched_is(w, "noAuto");
    if (keep) p = cmdsched_word(p, w, sizeof w);
    if (!w[0]) {
      cmdsched_say(out, size, "mirv_cmd edit cmd %ld %s [noAuto] <fValue> - Set the %s; with noAuto the other end stays.\nCurrent value: %f",
                   i, what, start ? "start" : "end", start ? e->low : e->high);
      return;
    }
    cmdsched_entry x = cmdsched_take(s, (int)i);
    double v = strtod(w, NULL), length = x.high - x.low;
    if (start) x.low = v, x.high = keep ? x.high : v + length;
    else x.high = v, x.low = keep ? x.low : v - length;
    cmdsched_insert(s, &x); /* the index can change, as in HLAE */
    cmdsched_say(out, size, "ok");
  } else if (cmdsched_is(what, "epsilon")) {
    p = cmdsched_word(p, w, sizeof w);
    if (w[0]) e->eps = atoi(w) != 0, cmdsched_say(out, size, "ok");
    else cmdsched_say(out, size, "mirv_cmd edit cmd %ld epsilon 0|1 - Closed (1) or open (0) interval end.\nCurrent value: %d", i, e->eps);
  } else if (cmdsched_is(what, "cmd")) {
    p = cmdsched_rest(p);
    if (!*p) cmdsched_say(out, size, "mirv_cmd edit cmd %ld cmd <command> - Set the command.\nCurrent value: %s", i, e->cmd);
    else if (strlen(p) >= CMDSCHED_LEN) cmdsched_say(out, size, "err too long");
    else memcpy(e->cmd, p, strlen(p) + 1), cmdsched_say(out, size, "ok");
  } else if (cmdsched_is(what, "formated") || cmdsched_is(what, "curves")) {
    cmdsched_say(out, size, "AFXERROR: curves and formatted commands are not ported.");
  } else {
    cmdsched_say(out, size,
                 "mirv_cmd edit cmd <index> start [...] - Edit start tick / time.\n"
                 "mirv_cmd edit cmd <index> end [...] - Edit end tick / time.\n"
                 "mirv_cmd edit cmd <index> epsilon [...] - Edit if to use open or closed interval end.\n"
                 "mirv_cmd edit cmd <index> cmd [...] - Edit command string.\n"
                 "Be aware: The index can and often will change when editing start/end!");
  }
}

/* One mirv_cmd line, after the command's name. The reply, if any, goes in `out`. */
static inline void cmdsched_console(cmdsched* s, const char* line, char* out, size_t size) {
  char sub[16], w[512] = "";
  out[0] = 0;
  const char* p = cmdsched_word(line, sub, sizeof sub);
  int at_tick = cmdsched_is(sub, "addAtTick"), at_time = cmdsched_is(sub, "addAtTime");
  if (at_tick || at_time || cmdsched_is(sub, "addTick") || cmdsched_is(sub, "add")) {
    int time = at_time || cmdsched_is(sub, "add");
    double at = time ? s->last_time : s->last_tick;
    if (at_tick || at_time) p = cmdsched_word(p, w, sizeof w), at = strtod(w, NULL);
    if (!(at_tick || at_time) || w[0]) {
      cmdsched_say(out, size, cmdsched_add(s, time, at, at, 1, cmdsched_rest(p)) ? "ok" : "err too long or full");
      return;
    }
  } else if (cmdsched_is(sub, "enabled")) {
    cmdsched_word(p, w, sizeof w);
    if (w[0]) s->off = strtod(w, NULL) == 0, cmdsched_say(out, size, "ok");
    else cmdsched_say(out, size, "mirv_cmd enabled 0|1 - Disable / enable command system.\nCurrent value: %d", !s->off);
    return;
  } else if (cmdsched_is(sub, "clear") && !*cmdsched_rest(p)) {
    s->n = 0;
    cmdsched_say(out, size, "ok");
    return;
  } else if (cmdsched_is(sub, "print") && !*cmdsched_rest(p)) {
    cmdsched_print(s, out, size);
    return;
  } else if (cmdsched_is(sub, "remove") && (cmdsched_word(p, w, sizeof w), w[0])) {
    long i = strtol(w, NULL, 10);
    if (i >= 0 && i < s->n) cmdsched_take(s, (int)i), cmdsched_say(out, size, "ok");
    else cmdsched_say(out, size, "AFXERROR: Invalid command index.");
    return;
  } else if (cmdsched_is(sub, "save") || cmdsched_is(sub, "load")) {
    p = cmdsched_word(p, w, sizeof w);
    if (w[0] && !*cmdsched_rest(p)) {
      int r = cmdsched_is(sub, "save") ? cmdsched_save(s, w) : cmdsched_load(s, w);
      cmdsched_say(out, size, "%s command system: %s.", cmdsched_is(sub, "save") ? "Saving" : "Loading",
                   r > 0 ? "OK" : r < 0 ? "ERROR (curves and formatted commands are not ported)" : "ERROR");
      return;
    }
  } else if (cmdsched_is(sub, "edit")) {
    char at[64];
    p = cmdsched_word(p, w, sizeof w);
    cmdsched_word(p, at, sizeof at);
    int start = cmdsched_is(w, "start"), start_time = cmdsched_is(w, "startTime"), start_tick = cmdsched_is(w, "startTick");
    if (cmdsched_is(w, "cmd")) {
      cmdsched_edit_cmd(s, p, out, size);
      return;
    }
    if (start || start_time || start_tick) {
      /* As in HLAE: without a value, startTime is just after the last frame's time, startTick its tick. */
      double time = start_time && at[0] ? strtod(at, NULL) : start ? s->last_time : nextafter(s->last_time, s->last_time + 1.0);
      double tick = start_tick && at[0] ? strtod(at, NULL) : s->last_tick;
      if (!start_tick) cmdsched_shift(s, 1, time);
      if (!start_time) cmdsched_shift(s, 0, tick);
      cmdsched_say(out, size, "ok");
      return;
    }
  }
  cmdsched_say(out, size,
               "mirv_cmd enabled [...] - Control if command system is enabled (by default it is).\n"
               "mirv_cmd addTick <command> - Adds a command at the current tick.\n"
               "mirv_cmd add <command> - Adds a command at the current time.\n"
               "mirv_cmd addAtTick <iTick> <command> - Adds a command at the given tick.\n"
               "mirv_cmd addAtTime <fTime> <command> - Adds a command at the given time.\n"
               "mirv_cmd edit start - Set current time and tick as start time / tick.\n"
               "mirv_cmd edit startTime [fTime] - Set start time, current if argument not given.\n"
               "mirv_cmd edit startTick [fTick] - Set start tick, current if argument not given.\n"
               "mirv_cmd edit cmd [...] - Edit a specific command.\n"
               "mirv_cmd clear - Removes all commands.\n"
               "mirv_cmd print - Prints commands / state.\n"
               "mirv_cmd remove <index> - Removes a command by its index.\n"
               "mirv_cmd load <fileName> - loads commands from the file (XML format)\n"
               "mirv_cmd save <fileName> - saves commands to the file (XML format)");
}
