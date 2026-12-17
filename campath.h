/* Copyright (c) 2026 Sivert Gullberg Hansen. MIT licence: see LICENSE.
 * Portions ported from HLAE (advancedfx), MIT licence: see THIRD_PARTY.md.
 *
 * mirv_campath for liboacam: camera keyframes on the game clock, read and written in HLAE's
 * campath XML. Position and FOV are cubic (Catmull-Rom tangents over the key times), rotation
 * is squad (HLAE's default sCubic): spherical and smooth across keys. No CS2 here, so campath_test.c runs it on any machine.
 */
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "console.h"

#define CAMPATH_MAX 512

typedef struct {
  double t, x, y, z, fov;
  double q[4]; /* w x y z */
} campath_key;

typedef struct {
  int n;
  campath_key k[CAMPATH_MAX];
} campath;

typedef struct {
  double x, y, z, pitch, yaw, roll, fov;
} campath_view;

#define CP_RAD (3.14159265358979323846 / 180.0)

/* Source's AngleQuaternion (pitch about y, yaw about z, roll about x), degrees. */
static inline void campath_quat(double pitch, double yaw, double roll, double q[4]) {
  double sp = sin(pitch * CP_RAD / 2), cp = cos(pitch * CP_RAD / 2);
  double sy = sin(yaw * CP_RAD / 2), cy = cos(yaw * CP_RAD / 2);
  double sr = sin(roll * CP_RAD / 2), cr = cos(roll * CP_RAD / 2);
  q[1] = sr * cp * cy - cr * sp * sy;
  q[2] = cr * sp * cy + sr * cp * sy;
  q[3] = cr * cp * sy - sr * sp * cy;
  q[0] = cr * cp * cy + sr * sp * sy;
}

/* Back to angles through the rotation matrix, as Source's MatrixAngles does. */
static inline void campath_angles(const double q[4], double* pitch, double* yaw, double* roll) {
  double w = q[0], x = q[1], y = q[2], z = q[3];
  double fx = 1 - 2 * (y * y + z * z), fy = 2 * (x * y + w * z), fz = 2 * (x * z - w * y);
  double lz = 2 * (y * z + w * x), uz = 1 - 2 * (x * x + y * y);
  double xy = sqrt(fx * fx + fy * fy);
  *pitch = atan2(-fz, xy) / CP_RAD;
  *yaw = atan2(fy, fx) / CP_RAD;
  *roll = xy > 0.001 ? atan2(lz, uz) / CP_RAD : 0;
}

static inline void campath_slerp(const double a[4], const double b0[4], double s, double out[4]) {
  double b[4] = {b0[0], b0[1], b0[2], b0[3]};
  double d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
  if (d < 0) { /* the short way round */
    d = -d;
    for (int i = 0; i < 4; ++i) b[i] = -b[i];
  }
  double wa = 1 - s, wb = s;
  if (d < 0.9995) {
    double th = acos(d), st = sin(th);
    wa = sin((1 - s) * th) / st;
    wb = sin(s * th) / st;
  }
  double len = 0;
  for (int i = 0; i < 4; ++i) {
    out[i] = wa * a[i] + wb * b[i];
    len += out[i] * out[i];
  }
  len = sqrt(len);
  for (int i = 0; i < 4; ++i) out[i] /= len;
}

/* Adds (or replaces, at the same time) a key, keeping them sorted. 0 when full. */
static inline int campath_add(campath* p, double t, const campath_view* v) {
  int i = 0;
  while (i < p->n && p->k[i].t < t - 1e-6) ++i;
  if (!(i < p->n && fabs(p->k[i].t - t) <= 1e-6)) {
    if (p->n >= CAMPATH_MAX) return 0;
    memmove(&p->k[i + 1], &p->k[i], (size_t)(p->n - i) * sizeof p->k[0]);
    ++p->n;
  }
  campath_key* k = &p->k[i];
  k->t = t, k->x = v->x, k->y = v->y, k->z = v->z, k->fov = v->fov;
  campath_quat(v->pitch, v->yaw, v->roll, k->q);
  return 1;
}

/* Moves every key by dt seconds (the path keeps its shape). */
static inline void campath_shift(campath* p, double dt) {
  for (int i = 0; i < p->n; ++i) p->k[i].t += dt;
}

/* Quaternion product a*b, (w x y z). */
static inline void campath_qmul(const double a[4], const double b[4], double o[4]) {
  o[0] = a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3];
  o[1] = a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2];
  o[2] = a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1];
  o[3] = a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0];
}

/* log of a unit quaternion (a pure quaternion, w = 0) and exp back. */
static inline void campath_qlog(const double q[4], double o[4]) {
  double v = sqrt(q[1] * q[1] + q[2] * q[2] + q[3] * q[3]), th = atan2(v, q[0]), k = v > 1e-12 ? th / v : 1;
  o[0] = 0, o[1] = q[1] * k, o[2] = q[2] * k, o[3] = q[3] * k;
}
static inline void campath_qexp(const double q[4], double o[4]) {
  double th = sqrt(q[1] * q[1] + q[2] * q[2] + q[3] * q[3]), k = th > 1e-12 ? sin(th) / th : 1;
  o[0] = cos(th), o[1] = q[1] * k, o[2] = q[2] * k, o[3] = q[3] * k;
}

/* Key j's quaternion, flipped into the same hemisphere as `ref` (q and -q are the same rotation). */
static inline void campath_near(const campath* p, int j, const double ref[4], double o[4]) {
  const double* q = p->k[j].q;
  double d = q[0] * ref[0] + q[1] * ref[1] + q[2] * ref[2] + q[3] * ref[3], sg = d < 0 ? -1 : 1;
  for (int i = 0; i < 4; ++i) o[i] = sg * q[i];
}

/* Squad's inner control point at key i: q_i * exp(-(log(q_i^-1 q_{i+1}) + log(q_i^-1 q_{i-1})) / 4). */
static inline void campath_inner(const double prev[4], const double cur[4], const double next[4], double o[4]) {
  double inv[4] = {cur[0], -cur[1], -cur[2], -cur[3]}, a[4], b[4], la[4], lb[4], e[4];
  campath_qmul(inv, next, a);
  campath_qmul(inv, prev, b);
  campath_qlog(a, la);
  campath_qlog(b, lb);
  for (int i = 0; i < 4; ++i) e[i] = -(la[i] + lb[i]) / 4;
  campath_qexp(e, a);
  campath_qmul(cur, a, o);
}

/* Rotation between keys i and i+1 at s in [0, 1]: squad, with the ends' missing neighbour = the end itself. */
static inline void campath_squad(const campath* p, int i, double s, double out[4]) {
  double q1[4], q2[4], q0[4], q3[4], s1[4], s2[4], a[4], b[4];
  memcpy(q1, p->k[i].q, sizeof q1);
  campath_near(p, i + 1, q1, q2);
  campath_near(p, i > 0 ? i - 1 : i, q1, q0);
  campath_near(p, i + 2 < p->n ? i + 2 : i + 1, q2, q3);
  campath_inner(q0, q1, q2, s1);
  campath_inner(q1, q2, q3, s2);
  campath_slerp(q1, q2, s, a);
  campath_slerp(s1, s2, s, b);
  campath_slerp(a, b, 2 * s * (1 - s), out);
}

/* Cubic Hermite through keys i and i+1 with Catmull-Rom tangents over the key times. */
static inline double campath_cubic(const campath* p, int i, double s, size_t off) {
#define CPV(j) (*(const double*)((const char*)&p->k[(j)] + off))
  int a = i > 0 ? i - 1 : i, d = i + 2 < p->n ? i + 2 : i + 1;
  double t0 = p->k[i].t, t1 = p->k[i + 1].t, h = t1 - t0;
  double m0 = (CPV(i + 1) - CPV(a)) / (p->k[i + 1].t - p->k[a].t) * h;
  double m1 = (CPV(d) - CPV(i)) / (p->k[d].t - p->k[i].t) * h;
  double s2 = s * s, s3 = s2 * s;
  return (2 * s3 - 3 * s2 + 1) * CPV(i) + (s3 - 2 * s2 + s) * m0 + (-2 * s3 + 3 * s2) * CPV(i + 1) + (s3 - s2) * m1;
#undef CPV
}

/* The view at game time t. 0 outside the path (the game keeps its camera), or with under 2 keys. */
static inline int campath_eval(const campath* p, double t, campath_view* v) {
  if (p->n < 2 || t < p->k[0].t || t > p->k[p->n - 1].t) return 0;
  int i = 0;
  while (i + 2 < p->n && p->k[i + 1].t < t) ++i;
  double s = (t - p->k[i].t) / (p->k[i + 1].t - p->k[i].t);
  v->x = campath_cubic(p, i, s, offsetof(campath_key, x));
  v->y = campath_cubic(p, i, s, offsetof(campath_key, y));
  v->z = campath_cubic(p, i, s, offsetof(campath_key, z));
  v->fov = campath_cubic(p, i, s, offsetof(campath_key, fov));
  double q[4];
  campath_squad(p, i, s, q);
  campath_angles(q, &v->pitch, &v->yaw, &v->roll);
  return 1;
}

static inline int campath_attr(const char* el, const char* end, const char* name, double* out) {
  char pat[16];
  snprintf(pat, sizeof pat, " %s=\"", name);
  const char* a = strstr(el, pat);
  if (!a || a > end) return 0;
  *out = strtod(a + strlen(pat), NULL);
  return 1;
}

/* HLAE's campath XML: <campath><points><p t x y z fov rx ry rz qw qx qy qz/>. 0 if unreadable. */
static inline int campath_load(campath* p, const char* path) {
  FILE* f = fopen(path, "rb");
  if (!f) return 0;
  static char buf[1 << 20];
  size_t n = fread(buf, 1, sizeof buf - 1, f);
  fclose(f);
  buf[n] = 0;
  campath next = {0};
  for (const char* el = strstr(buf, "<p "); el; el = strstr(el + 3, "<p ")) {
    const char* end = strchr(el, '>');
    if (!end) break;
    campath_view v = {0};
    double t, qw, qx, qy, qz;
    if (!campath_attr(el, end, "t", &t) || !campath_attr(el, end, "x", &v.x) || !campath_attr(el, end, "y", &v.y) ||
        !campath_attr(el, end, "z", &v.z) || !campath_attr(el, end, "fov", &v.fov))
      continue;
    (void)campath_attr(el, end, "rx", &v.roll);
    (void)campath_attr(el, end, "ry", &v.pitch);
    (void)campath_attr(el, end, "rz", &v.yaw);
    if (!campath_add(&next, t, &v)) break;
    if (campath_attr(el, end, "qw", &qw) && campath_attr(el, end, "qx", &qx) && campath_attr(el, end, "qy", &qy) &&
        campath_attr(el, end, "qz", &qz)) {
      for (int i = 0; i < next.n; ++i)
        if (fabs(next.k[i].t - t) <= 1e-6) next.k[i].q[0] = qw, next.k[i].q[1] = qx, next.k[i].q[2] = qy, next.k[i].q[3] = qz;
    }
  }
  *p = next;
  return 1;
}

static inline int campath_save(const campath* p, const char* path) {
  FILE* f = fopen(path, "wb");
  if (!f) return 0;
  fprintf(f, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<campath>\n\t<points>\n");
  for (int i = 0; i < p->n; ++i) {
    const campath_key* k = &p->k[i];
    double pitch, yaw, roll;
    campath_angles(k->q, &pitch, &yaw, &roll);
    fprintf(f, "\t\t<p t=\"%.6f\" x=\"%.6f\" y=\"%.6f\" z=\"%.6f\" fov=\"%.6f\" rx=\"%.6f\" ry=\"%.6f\" rz=\"%.6f\" qw=\"%.9f\" qx=\"%.9f\" qy=\"%.9f\" qz=\"%.9f\"/>\n",
            k->t, k->x, k->y, k->z, k->fov, roll, pitch, yaw, k->q[0], k->q[1], k->q[2], k->q[3]);
  }
  fprintf(f, "\t</points>\n</campath>\n");
  return fclose(f) == 0;
}

/* One mirv_campath line, after the command's name, in HLAE's words; the reply, if any, goes in `out`. `now` is the
 * game time and `shown` the view on screen, for add. Not ported: draw, remove, select, offset, hold, and the edits
 * other than start. */
static inline void campath_console(campath* p, int* on, double now, const campath_view* shown, const char* line, char* out,
                                   size_t size) {
  char sub[16], w[512] = "";
  out[0] = 0;
  const char* rest = con_word(line, sub, sizeof sub);
  if (con_is(sub, "add")) {
    campath_view v = *shown;
    double t = now;
    /* liboacam also takes the key as numbers: t x y z pitch yaw roll fov. */
    if (!*con_rest(rest) || sscanf(rest, "%lf %lf %lf %lf %lf %lf %lf %lf", &t, &v.x, &v.y, &v.z, &v.pitch, &v.yaw, &v.roll, &v.fov) == 8) {
      con_say(out, size, campath_add(p, t, &v) ? "ok" : "err full");
      return;
    }
  } else if (con_is(sub, "enabled") || con_is(sub, "enable")) {
    con_word(rest, w, sizeof w);
    if (w[0]) {
      *on = atoi(w) != 0;
      con_say(out, size, *on && p->n < 2 ? "Warning: Campath enabled but can not be evaluated yet.\nDid you add enough points?" : "ok");
      return;
    }
  } else if (con_is(sub, "clear") && !*con_rest(rest)) {
    p->n = 0;
    con_say(out, size, "ok");
    return;
  } else if (con_is(sub, "print") && !*con_rest(rest)) {
    con_say(out, size, "campath %d keys, %.3f-%.3f, %s", p->n, p->n ? p->k[0].t : 0, p->n ? p->k[p->n - 1].t : 0, *on ? "on" : "off");
    return;
  } else if (con_is(sub, "load") || con_is(sub, "save")) {
    rest = con_word(rest, w, sizeof w);
    if (w[0] && !*con_rest(rest)) {
      int save = con_is(sub, "save");
      int ok = save ? campath_save(p, w) : campath_load(p, w);
      con_say(out, size, "%s campath: %s.", save ? "Saving" : "Loading", ok ? "OK" : "ERROR");
      return;
    }
  } else if (con_is(sub, "edit") || con_is(sub, "start")) { /* start: liboacam's older word for edit start */
    if (con_is(sub, "edit")) rest = con_word(rest, w, sizeof w);
    if (con_is(sub, "start") || con_is(w, "start")) {
      char at[64], value[64];
      con_word(con_word(rest, at, sizeof at), value, sizeof value);
      /* The path moves so its first key is at the game time now, at the given time, or by the given seconds. */
      double by = NAN;
      if (!at[0]) by = now - p->k[0].t;
      else if (con_is(at, "abs") && value[0]) by = strtod(value, NULL) - p->k[0].t;
      else if (!strncasecmp(at, "delta", 5) && (at[5] == '+' || at[5] == '-') && !value[0]) by = strtod(at + 5, NULL);
      if (!isnan(by)) {
        campath_shift(p, by); /* nothing to move on an empty path */
        con_say(out, size, "ok");
        return;
      }
    }
  }
  con_say(out, size,
          "mirv_campath add [t x y z pitch yaw roll fov] - Adds a key: the view on screen at the game time, or the given one.\n"
          "mirv_campath enabled 0|1 - Set whether the camera path is active or not (it needs 2 keys).\n"
          "mirv_campath clear - Removes all keys.\n"
          "mirv_campath print - Prints the keys' times and whether it is on.\n"
          "mirv_campath load <fileName> - Loads the campath from the file (XML format).\n"
          "mirv_campath save <fileName> - Saves the campath to the file (XML format).\n"
          "mirv_campath edit start - Sets the current game time as the path's start.\n"
          "mirv_campath edit start abs <dValue> - Sets the given time as the path's start.\n"
          "mirv_campath edit start delta(+|-)<dValue> - Moves the path by the given seconds.");
}
