/* Copyright (c) 2026 Sivert Gullberg Hansen. MIT licence: see LICENSE.
 *
 * Console lines for liboacam's HLAE commands (campath.h, cmdsched.h): words as HLAE's console splits
 * them, case-insensitive names, and replies appended to a buffer.
 */
#pragma once
#include <stdarg.h>
#include <stdio.h>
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
