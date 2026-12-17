/* Copyright (c) 2026 Sivert Gullberg Hansen. MIT licence: see LICENSE.
 *
 * Console lines for liboacam's HLAE commands (campath.h, cmdsched.h, mirv_input, mirv_colors): words as
 * HLAE's console splits them, case-insensitive names, and replies appended to a buffer.
 */
#pragma once
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static inline const char* con_rest(const char* p) {
  while (*p == ' ' || *p == '\t') ++p;
  return p;
}

/* The next word of a console line into `w` ("quoted" or bare); returns what follows. */
static inline const char* con_word(const char* p, char* w, size_t size) {
  size_t k = 0;
  p = con_rest(p);
  int quoted = *p == '"';
  if (quoted) ++p;
  for (; *p && (quoted ? *p != '"' : *p != ' ' && *p != '\t'); ++p)
    if (k + 1 < size) w[k++] = *p;
  if (quoted && *p) ++p;
  w[k] = 0;
  return p;
}

/* The whole file, in a buffer the next call reuses; NULL if unreadable or over 1 MiB. */
static inline const char* con_file(const char* path) {
  static char buf[1 << 20];
  FILE* f = fopen(path, "rb");
  if (!f) return NULL;
  size_t n = fread(buf, 1, sizeof buf - 1, f);
  int whole = feof(f);
  fclose(f);
  buf[n] = 0;
  return whole ? buf : NULL;
}

/* Console words are case-insensitive, as in HLAE. */
static inline int con_is(const char* word, const char* name) { return !strcasecmp(word, name); }

__attribute__((format(printf, 3, 4))) static inline void con_say(char* out, size_t size, const char* fmt, ...) {
  size_t used = strlen(out);
  if (used + 1 >= size) return;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(out + used, size - used, fmt, ap);
  va_end(ap);
}

/* Exactly three values, as HLAE's `mirv_input position|angles` take them; `*` keeps a value. Returns 0,
   changing nothing, unless there are three. */
static inline int con_three(const char* p, double* const v[3]) {
  char w[3][32], more[2];
  for (int i = 0; i < 3; ++i) p = con_word(p, w[i], sizeof w[i]);
  con_word(p, more, sizeof more);
  if (!w[2][0] || more[0]) return 0;
  for (int i = 0; i < 3; ++i)
    if (strcmp(w[i], "*")) *v[i] = atof(w[i]);
  return 1;
}

/* A colour as HLAE's mirv_colors takes one: a name or n (3 or 4) numbers <r> <g> <b> [<a>] (0-255, alpha 255 if
   left out), packed a,b,g,r as CS2 stores colours. Returns 0 if the words are no colour; `default` is the caller's. */
static inline int con_color(const char* p, int n, uint32_t* abgr) {
  static const struct { const char* name; uint32_t abgr; } named[] = {
      {"red", 0xFF0000FFu},  {"green", 0xFF00FF00u},   {"blue", 0xFFFF0000u},  {"yellow", 0xFF00FFFFu},
      {"cyan", 0xFFFFFF00u}, {"magenta", 0xFFFF00FFu}, {"white", 0xFFFFFFFFu}, {"black", 0xFF000000u}};
  char w[5][16];
  for (int i = 0; i < 5; ++i) p = con_word(p, w[i], sizeof w[i]);
  if (w[0][0] && !w[1][0]) {
    for (size_t i = 0; i < sizeof named / sizeof *named; ++i)
      if (con_is(w[0], named[i].name)) return *abgr = named[i].abgr, 1;
    return 0;
  }
  if (!w[n - 1][0] || w[n][0]) return 0;
  *abgr = n == 3 ? 0xFF000000u : 0;
  for (int i = 0; i < n; ++i) *abgr |= (uint32_t)(uint8_t)atoi(w[i]) << 8 * i; /* HLAE: (uint8_t)atoi */
  return 1;
}
