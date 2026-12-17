/* Copyright (c) 2026 Sivert Gullberg Hansen. MIT licence: see LICENSE.
 * Portions ported from HLAE (advancedfx), MIT licence: see THIRD_PARTY.md.
 *
 * mirv_input for liboacam (HLAE's shared/MirvInput.cpp): the free camera on keyboard and mouse, its cfg, mem, and
 * the one-frame position, angles and fov sets, with HLAE's smoothing and local-space rotation. Keys are SDL3
 * scancodes and mouse motion is SDL's relative motion; oacam.c feeds them from SDL's event filter. On top of HLAE,
 * `rate` holds liboacam's `fly` speeds: constant motion next to the keys'. No CS2 or SDL here, so input_test.c runs
 * it on any machine.
 */
#pragma once
#include "cmdsched.h" /* campath.h's views and quaternions, cmdsched's XML text */

/* SDL3's SDL_Scancode values (SDL_scancode.h) for the keys HLAE binds: positions on a US keyboard. */
enum {
  IN_SC_A = 4, IN_SC_D = 7, IN_SC_F = 9, IN_SC_R = 21, IN_SC_S = 22, IN_SC_W = 26, IN_SC_X = 27, IN_SC_Z = 29,
  IN_SC_ESCAPE = 41, IN_SC_HOME = 74, IN_SC_PAGEUP = 75, IN_SC_PAGEDOWN = 78, IN_SC_RIGHT = 79, IN_SC_LEFT = 80,
  IN_SC_DOWN = 81, IN_SC_UP = 82, IN_SC_KP_MINUS = 86, IN_SC_KP_PLUS = 87, IN_SC_KP_0 = 98, IN_SC_KP_PERIOD = 99,
  IN_SC_LCTRL = 224, IN_SC_RCTRL = 228
};
#define IN_SC_KP(n) (88 + (n)) /* SDL_SCANCODE_KP_1 .. KP_9 */
/* SDL keycodes (SDL_keycode.h) of the numpad's + and -; the other keys' + and - are their characters. */
#define IN_KEY_KP_MINUS 0x40000056u
#define IN_KEY_KP_PLUS 0x40000057u

/* HLAE's numeric cfg values. The keyboard speeds pair up by axis (positive, negative), as the keys do. */
enum { IN_MSENS, IN_KSENS, IN_K, IN_MYAW = IN_K + 14, IN_MPITCH, IN_MFOVPOS, IN_MFOVNEG, IN_MFWD, IN_MBACK, IN_MLEFT, IN_MRIGHT, IN_MUP, IN_MDOWN, IN_NCFG };
/* The camera's axes: held keys, mouse motion and fly rates, per second. */
enum { IN_FORWARD, IN_LEFT, IN_UP, IN_PITCH, IN_YAW, IN_ROLL, IN_FOV };
enum { IN_OFF_LAST, IN_OFF_OWNLAST, IN_OFF_GAME, IN_OFF_CURRENT };
#define INPUT_MEM_MAX 256

typedef struct {
  char name[64];
  campath_view v;
} input_state;

typedef struct {
  double cfg[IN_NCFG];
  int mmove, offset, local, smooth, shortest;
  double half_vec, half_ang, half_fov, step;
  /* HLAE's dependencies, which the caller keeps current: the last view shown, the game's own, the view's size and
     whether the console is open (input waits while it is). */
  campath_view last, game;
  int width, height, suspend;
  /* keyboard and mouse */
  int on, focus, ignore_up, ignore_next, reset, lbutton, rbutton;
  double speed, held[14], mouse[7], rate[7];
  /* the camera: its view, the pending sets (NAN: none) and the smoothing's last output */
  int input_on, smooth_was;
  campath_view cur;
  double pend[7], sm_x, sm_y, sm_z, sm_fov, sm_q[4];
  int nmem;
  input_state mem[INPUT_MEM_MAX];
} input;

/* HLAE's defaults. */
#define INPUT_INIT                                                                                                      \
  {.cfg = {0.1, 1, 320, 320, 320, 320, 320, 320, 180, 180, 180, 180, 180, 180, 10, 10, 180, 180, 45, 45, 320, 320, 320, \
           320, 320, 320},                                                                                              \
   .shortest = 1, .half_vec = 0.5, .half_ang = 0.5, .half_fov = 0.5, .step = 2, .last = {.fov = 90}, .game = {.fov = 90}, \
   .width = 1920, .height = 1080, .focus = 1, .speed = 1, .cur = {.fov = 90},                                            \
   .pend = {NAN, NAN, NAN, NAN, NAN, NAN, NAN}, .sm_fov = 90, .sm_q = {1}}

static inline double input_limit_fov(double fov) { return fov < 1e-6 ? 1e-6 : fov > 180 - 1e-6 ? 180 - 1e-6 : fov; }

/* HLAE's IsActive: the camera has the keyboard and mouse. */
static inline int input_active(const input* in) { return in->focus && !in->suspend && in->on; }

/* HLAE's end, which is also liboacam's off: fly's rates go, and keys held now must not move the next camera. */
static inline void input_end(input* in) {
  in->on = 0;
  memset(in->rate, 0, sizeof in->rate);
  memset(in->held, 0, sizeof in->held);
}

/* liboacam's fly: forward, right, up (units/s), pitch, yaw (degrees/s), not scaled by the speed keys. */
static inline void input_fly(input* in, const double r[5]) {
  in->rate[IN_FORWARD] = r[0], in->rate[IN_LEFT] = -r[1], in->rate[IN_UP] = r[2], in->rate[IN_PITCH] = r[3], in->rate[IN_YAW] = r[4];
}

/* HLAE's Supply_KeyEvent on SDL scancodes, with its Supply_CharEvent's + and - on the key's character (SDL keycode).
   Returns 1 to swallow the event, as HLAE does with the keys it binds while the camera is on. */
static inline int input_key(input* in, int scancode, unsigned key, int down) {
  enum { ESCAPE = 14, CONTROL, RESET, SPEED };
  static const struct { unsigned char sc, act; } keys[] = {
      {IN_SC_W, 0},          {IN_SC_KP(8), 0},       {IN_SC_S, 1},     {IN_SC_KP(2), 1},      {IN_SC_A, 2},
      {IN_SC_KP(4), 2},      {IN_SC_D, 3},           {IN_SC_KP(6), 3}, {IN_SC_R, 4},          {IN_SC_KP(9), 4},
      {IN_SC_F, 5},          {IN_SC_KP(3), 5},       {IN_SC_DOWN, 6},  {IN_SC_UP, 7},         {IN_SC_LEFT, 8},
      {IN_SC_RIGHT, 9},      {IN_SC_X, 10},          {IN_SC_KP_PERIOD, 10}, {IN_SC_Z, 11},    {IN_SC_KP_0, 11},
      {IN_SC_KP(1), 12},     {IN_SC_PAGEDOWN, 12},   {IN_SC_KP(7), 13}, {IN_SC_PAGEUP, 13},   {IN_SC_ESCAPE, ESCAPE},
      {IN_SC_LCTRL, CONTROL}, {IN_SC_RCTRL, CONTROL}, {IN_SC_HOME, RESET}, {IN_SC_KP(5), RESET}, {IN_SC_KP_PLUS, SPEED},
      {IN_SC_KP_MINUS, SPEED}};
  if (!in->focus) return 0;
  if (in->suspend) return in->ignore_up = down, 0; /* the console has it; its key-up is the game's too */
  if (in->ignore_up && !down) return in->ignore_up = 0, 0;
  if (in->ignore_next) {
    if (!down) in->ignore_next = 0;
    return 0;
  }
  if (!in->on) return 0;
  /* Each + or - steps the speed twice: HLAE's WM_CHAR loop runs the repeat count (1) plus one times. */
  int plus = key == '+' || key == IN_KEY_KP_PLUS;
  if (down && (plus || key == '-' || key == IN_KEY_KP_MINUS))
    for (int i = 0; i < 2; ++i) in->speed = plus ? fmin(in->speed * in->step, 256) : fmax(in->speed / in->step, 1.0 / 256);
  for (size_t i = 0; i < sizeof keys / sizeof *keys; ++i) {
    if (keys[i].sc != scancode) continue;
    int a = keys[i].act;
    if (a < 14) in->held[a] = down ? in->cfg[IN_KSENS] * in->cfg[IN_K + a] : 0;
    else if (a == ESCAPE && !down) input_end(in);
    else if (a == CONTROL && !down) in->ignore_next = 1; /* the next key goes to the game */
    else if (a == RESET && down) in->reset = 1, in->speed = 1;
    return 1;
  }
  return 0;
}

/* Typed text (HLAE's WM_CHAR) does not reach the game while the camera is on. */
static inline int input_text(const input* in) { return in->focus && !in->suspend && !in->ignore_next && in->on; }

/* HLAE's raw mouse input on SDL's relative motion: look around, or with mouseMoveSupport and a button held, move.
   Returns 1 to swallow it, so the game does not move too. */
static inline int input_motion(input* in, double dx, double dy) {
  if (!input_active(in)) return 0;
  const double *c = in->cfg, s = c[IN_MSENS];
  if (!(in->mmove && (in->lbutton || in->rbutton))) {
    in->mouse[IN_YAW] += s * c[IN_MYAW] * -dx;
    in->mouse[IN_PITCH] += s * c[IN_MPITCH] * dy;
  } else {
    in->mouse[IN_LEFT] += s * (dx < 0 ? c[IN_MLEFT] : c[IN_MRIGHT]) * -dx;
    if (in->lbutton) in->mouse[IN_FORWARD] += s * (dy < 0 ? c[IN_MFWD] : c[IN_MBACK]) * -dy;
    if (in->rbutton) in->mouse[IN_UP] += s * (dy < 0 ? c[IN_MUP] : c[IN_MDOWN]) * -dy;
  }
  return 1;
}

/* Left (1) and right (3) buttons, as SDL numbers them. HLAE keeps them from the game only with mouseMoveSupport. */
static inline int input_button(input* in, int button, int down) {
  if (!in->focus || in->suspend || (button != 1 && button != 3)) return 0;
  *(button == 1 ? &in->lbutton : &in->rbutton) = down;
  return in->on && in->mmove;
}

/* The wheel zooms with mouseMoveSupport. SDL counts notches; Windows, which HLAE's speeds are for, 120 a notch. */
static inline int input_wheel(input* in, double notches) {
  if (!input_active(in) || !in->mmove) return 0;
  double d = 120 * notches;
  in->mouse[IN_FOV] += in->cfg[IN_MSENS] * (d > 0 ? in->cfg[IN_MFOVNEG] : in->cfg[IN_MFOVPOS]) * -d;
  return 1;
}

static inline void input_focus(input* in, int focus) {
  in->focus = focus;
  if (!focus) memset(in->held, 0, sizeof in->held); /* no key-up reaches us once the window is gone */
}

/* HLAE's Supply_MouseFrameEnd: the frame used up its mouse motion. */
static inline void input_frame_end(input* in) { memset(in->mouse, 0, sizeof in->mouse); }

/* HLAE's MakeVectors(roll, pitch, yaw): the camera's forward, right and up. */
static inline void input_axes(const campath_view* v, double f[3], double r[3], double u[3]) {
  double sp = sin(v->pitch * CP_RAD), cp = cos(v->pitch * CP_RAD), sy = sin(v->yaw * CP_RAD), cy = cos(v->yaw * CP_RAD);
  double sr = sin(v->roll * CP_RAD), cr = cos(v->roll * CP_RAD);
  f[0] = cp * cy, f[1] = cp * sy, f[2] = -sp;
  r[0] = -sr * sp * cy + cr * sy, r[1] = -sr * sp * sy - cr * cy, r[2] = -sr * cp;
  u[0] = cr * sp * cy + sr * sy, u[1] = cr * sp * sy - sr * cy, u[2] = cr * cp;
}

/* HLAE's CalcExpSmooth: halfway from `from` to `to` for each unit of t (seconds over the half time). */
static inline double input_smooth(double t, double from, double to) {
  if (t < 0) return from;
  if (t > 19.931568569324174) return to;
  double x = exp(-t * 0.69314718055994531);
  return x * from + (1 - x) * to;
}

/* HLAE's MirvInput::Override: moves the view `v` (the frame's view so far) on by dt seconds of input. Returns 1 if
   it changed the view. Call input_frame_end after it, once the view is shown. */
static inline int input_override(input* in, double dt, campath_view* v) {
  int over = 0;
  if (in->on) {
    over = 1;
    if (!in->input_on) in->input_on = 1, in->cur = in->last;
    if (in->offset == IN_OFF_LAST) in->cur = in->last;
    else if (in->offset == IN_OFF_GAME) in->cur = in->game;
    else if (in->offset == IN_OFF_CURRENT) in->cur = *v;
    double d[7], f[3], r[3], u[3];
    for (int a = 0; a < 7; ++a) d[a] = dt * (in->speed * (in->held[2 * a] - in->held[2 * a + 1] + in->mouse[a]) + in->rate[a]);
    const campath_view* c = &in->cur;
    if (in->local) { /* the turn in the camera's own axes: current * delta */
      double qc[4], qd[4], q[4];
      campath_quat(c->pitch, c->yaw, c->roll, qc);
      campath_quat(d[IN_PITCH], d[IN_YAW], d[IN_ROLL], qd);
      campath_qmul(qc, qd, q);
      campath_angles(q, &v->pitch, &v->yaw, &v->roll);
    } else {
      /* wrapped, so hours of turning keep their precision */
      v->pitch = remainder(c->pitch + d[IN_PITCH], 360), v->yaw = remainder(c->yaw + d[IN_YAW], 360), v->roll = remainder(c->roll + d[IN_ROLL], 360);
    }
    v->fov = input_limit_fov(c->fov + d[IN_FOV]);
    if (in->reset) in->reset = 0, v->pitch = v->yaw = v->roll = 0, v->fov = 90;
    input_axes(v, f, r, u);
    v->x = c->x + d[IN_FORWARD] * f[0] - d[IN_LEFT] * r[0] + d[IN_UP] * u[0];
    v->y = c->y + d[IN_FORWARD] * f[1] - d[IN_LEFT] * r[1] + d[IN_UP] * u[1];
    v->z = c->z + d[IN_FORWARD] * f[2] - d[IN_LEFT] * r[2] + d[IN_UP] * u[2];
  } else {
    in->input_on = 0;
  }
  /* position, angles, fov and mem use: for one frame, or from there on in camera mode */
  double* const field[7] = {&v->x, &v->y, &v->z, &v->pitch, &v->yaw, &v->roll, &v->fov};
  for (int i = 0; i < 7; ++i)
    if (!isnan(in->pend[i])) *field[i] = i == 6 ? input_limit_fov(in->pend[i]) : in->pend[i], in->pend[i] = NAN, over = 1;
  if (in->input_on) in->cur = *v;
  if (!in->input_on || !in->smooth || !in->smooth_was) {
    in->sm_x = v->x, in->sm_y = v->y, in->sm_z = v->z, in->sm_fov = v->fov;
    campath_quat(v->pitch, v->yaw, v->roll, in->sm_q);
    in->smooth_was = in->input_on && in->smooth;
    return over;
  }
  if (in->half_ang) { /* slerp the last output toward the view by the smoothed share of the angle between them */
    double q[4], inv[4] = {in->sm_q[0], -in->sm_q[1], -in->sm_q[2], -in->sm_q[3]}, rel[4], lg[4];
    campath_quat(v->pitch, v->yaw, v->roll, q);
    if (in->shortest && q[0] * in->sm_q[0] + q[1] * in->sm_q[1] + q[2] * in->sm_q[2] + q[3] * in->sm_q[3] < 0)
      for (int i = 0; i < 4; ++i) q[i] = -q[i];
    campath_qmul(inv, q, rel);
    campath_qlog(rel, lg);
    double target = 2 * sqrt(lg[1] * lg[1] + lg[2] * lg[2] + lg[3] * lg[3]) / CP_RAD;
    double angle = input_smooth(dt / in->half_ang, 0, target), n = 0;
    if (fabs(angle) > 1e-6) {
      for (int i = 1; i < 4; ++i) lg[i] *= angle / target;
      campath_qexp(lg, q);
      campath_qmul(in->sm_q, q, rel);
      for (int i = 0; i < 4; ++i) n += rel[i] * rel[i];
      for (int i = 0; i < 4; ++i) in->sm_q[i] = rel[i] / sqrt(n);
    }
    campath_angles(in->sm_q, &v->pitch, &v->yaw, &v->roll);
    over = 1;
  } else {
    campath_quat(v->pitch, v->yaw, v->roll, in->sm_q);
  }
  if (in->half_vec) {
    double t = dt / in->half_vec;
    v->x = in->sm_x = input_smooth(t, in->sm_x, v->x);
    v->y = in->sm_y = input_smooth(t, in->sm_y, v->y);
    v->z = in->sm_z = input_smooth(t, in->sm_z, v->z);
    over = 1;
  } else {
    in->sm_x = v->x, in->sm_y = v->y, in->sm_z = v->z;
  }
  if (in->half_fov) { /* in the view's width, not its angle */
    double w = input_smooth(dt / in->half_fov, 2 * tan(0.5 * in->sm_fov * CP_RAD), 2 * tan(0.5 * v->fov * CP_RAD));
    v->fov = in->sm_fov = 2 * atan(0.5 * w) / CP_RAD;
    over = 1;
  } else {
    in->sm_fov = v->fov;
  }
  return over;
}

/* HLAE's GetInverseScaledFov: the fov to set for a real `fov` across this view, as CS2 scales fovs from 4:3. */
static inline double input_real_fov(const input* in, double fov) {
  if (!in->height) return fov;
  double ratio = (double)in->width / in->height / (4.0 / 3.0);
  return 2 * atan(tan(0.5 * fov * CP_RAD) / ratio) / CP_RAD;
}

/* A stored state by name, in HLAE's case-insensitive order; `add` makes it if missing. NULL if none (or full). */
static inline input_state* input_mem_find(input* in, const char* name, int add) {
  int i = 0;
  while (i < in->nmem && strcasecmp(in->mem[i].name, name) < 0) ++i;
  if (i < in->nmem && !strcasecmp(in->mem[i].name, name)) return &in->mem[i];
  if (!add || in->nmem == INPUT_MEM_MAX) return NULL;
  memmove(&in->mem[i + 1], &in->mem[i], (size_t)(in->nmem - i) * sizeof in->mem[0]);
  ++in->nmem;
  snprintf(in->mem[i].name, sizeof in->mem[i].name, "%s", name);
  return &in->mem[i];
}

/* HLAE's mirvInput XML. It writes the yaw as rx and the roll as rz (its labels are one off), and reads them back
   the same way, so files go both ways between it and us. */
static inline int input_mem_save(const input* in, const char* path) {
  FILE* f = fopen(path, "wb");
  if (!f) return 0;
  fprintf(f, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<mirvInput>\n\t<states>\n");
  for (int i = 0; i < in->nmem; ++i) {
    const campath_view* v = &in->mem[i].v;
    fprintf(f, "\t\t<s name=\"");
    cmdsched_xml_text(f, in->mem[i].name);
    fprintf(f, "\" x=\"%f\" y=\"%f\" z=\"%f\" rx=\"%f\" ry=\"%f\" rz=\"%f\" fov=\"%f\"/>\n", v->x, v->y, v->z, v->yaw, v->pitch, v->roll, v->fov);
  }
  fprintf(f, "\t</states>\n</mirvInput>\n");
  return fclose(f) == 0;
}

/* Adds the file's states, replacing those with the same name. 0 if unreadable. */
static inline int input_mem_load(input* in, const char* path) {
  const char* buf = con_file(path);
  if (!buf) return 0;
  const char* list = strstr(buf, "<mirvInput");
  list = list ? strstr(list, "<states") : NULL;
  for (const char* el = list ? strstr(list, "<s ") : NULL; el; el = strstr(el + 3, "<s ")) {
    const char *end = strchr(el, '>'), *q = strstr(el, " name=\""), *qe = q ? strchr(q + 7, '"') : NULL;
    char name[64];
    if (!end) break;
    if (!qe || qe > end || !cmdsched_xml_value(q + 7, qe, name, sizeof name)) continue;
    campath_view v = {.fov = 90};
    (void)campath_attr(el, end, "x", &v.x), (void)campath_attr(el, end, "y", &v.y), (void)campath_attr(el, end, "z", &v.z);
    (void)campath_attr(el, end, "rx", &v.yaw), (void)campath_attr(el, end, "ry", &v.pitch), (void)campath_attr(el, end, "rz", &v.roll);
    (void)campath_attr(el, end, "fov", &v.fov);
    input_state* s = input_mem_find(in, name, 1);
    if (s) s->v = v;
  }
  return 1;
}

/* mirv_input mem, after "mem". */
static inline void input_mem(input* in, const char* p, char* out, size_t size) {
  char sub[16], w[512], name[64]; /* w: a file name; name: the same word as a state's name */
  p = con_word(p, sub, sizeof sub);
  con_word(p, name, sizeof name);
  p = con_word(p, w, sizeof w);
  input_state* s = w[0] ? input_mem_find(in, name, con_is(sub, "store")) : NULL;
  if (con_is(sub, "store") && w[0]) {
    if (s) s->v = in->last;
    else con_say(out, size, "Error: No room for more states.\n");
    return;
  }
  if ((con_is(sub, "use") || con_is(sub, "remove")) && w[0]) {
    if (!s) {
      con_say(out, size, "Error: There is no state with name %s.\n", name);
    } else if (con_is(sub, "remove")) {
      memmove(s, s + 1, (size_t)(in->mem + --in->nmem - s) * sizeof *s);
    } else {
      int o = 0, a = 0, f = 0;
      char opt[16];
      for (p = con_word(p, opt, sizeof opt); opt[0]; p = con_word(p, opt, sizeof opt))
        o |= con_is(opt, "origin"), a |= con_is(opt, "angles"), f |= con_is(opt, "fov");
      if (!(o || a || f)) o = a = f = 1;
      const double v[7] = {s->v.x, s->v.y, s->v.z, s->v.pitch, s->v.yaw, s->v.roll, s->v.fov};
      for (int i = 0; i < 7; ++i)
        if (i < 3 ? o : i < 6 ? a : f) in->pend[i] = v[i];
    }
    return;
  }
  if (con_is(sub, "print")) {
    con_say(out, size, "name: x y z | xRoll yPitch zYaw | fov\n");
    for (int i = 0; i < in->nmem; ++i) {
      const campath_view* v = &in->mem[i].v;
      con_say(out, size, "%s: %f %f %f | %f %f %f | %f\n", in->mem[i].name, v->x, v->y, v->z, v->yaw, v->pitch, v->roll, v->fov);
    }
    return;
  }
  if (con_is(sub, "clear")) {
    in->nmem = 0;
    return;
  }
  if ((con_is(sub, "save") || con_is(sub, "load")) && w[0]) {
    int save = con_is(sub, "save");
    con_say(out, size, "%s: %s.\n", save ? "Saving" : "Loading", (save ? input_mem_save(in, w) : input_mem_load(in, w)) ? "OK" : "ERROR");
    return;
  }
  con_say(out, size,
          "mirv_input mem store <name> - Store current view state.\n"
          "mirv_input mem use <name> [origin] [angles] [fov] - Restore view state, if only name is given, then all properties are restored, otherwise only the given properties.\n"
          "mirv_input mem remove <name> - Remove stored state.\n"
          "mirv_input mem print - Print currently stored states.\n"
          "mirv_input mem clear - Clear all stored states.\n"
          "mirv_input mem save <fileName> - Save all states to file in XML format.\n"
          "mirv_input mem load <fileName> - Load states from file (adding to existing states / overwriting states with same name).\n");
}

/* mirv_input cfg, after "cfg". */
static inline void input_cfg(input* in, const char* p, char* out, size_t size) {
  static const char* const names[IN_NCFG] = {
      "msens", "ksens", "kForwardSpeed", "kBackwardSpeed", "kLeftSpeed", "kRightSpeed", "kUpSpeed", "kDownSpeed",
      "kPitchPositiveSpeed", "kPitchNegativeSpeed", "kYawPositiveSpeed", "kYawNegativeSpeed", "kRollPositiveSpeed",
      "kRollNegativeSpeed", "kFovPositiveSpeed", "kFovNegativeSpeed", "mYawSpeed", "mPitchSpeed", "mFovPositiveSpeed",
      "mFovNegativeSpeed", "mForwardSpeed", "mBackSpeed", "mLeftSpeed", "mRightSpeed", "mUpSpeed", "mDownSpeed"};
  static const char* const modes[] = {"last", "ownLast", "game", "current"};
  char w[32], v[64], x[64];
  con_word(con_word(con_word(p, w, sizeof w), v, sizeof v), x, sizeof x);
  for (int i = 0; i < IN_NCFG; ++i)
    if (con_is(w, names[i])) {
      if (v[0]) in->cfg[i] = atof(v);
      else con_say(out, size, "Value: %f\n", in->cfg[i]);
      return;
    }
  if (con_is(w, "mouseMoveSupport")) {
    if (v[0]) in->mmove = atoi(v) != 0;
    else con_say(out, size, "Value: %i\n", in->mmove);
    return;
  }
  if (con_is(w, "offsetMode")) {
    int i = 0;
    while (i < 4 && !con_is(v, modes[i])) ++i;
    if (!v[0]) con_say(out, size, "Value: %s\n", modes[in->offset]);
    else if (i < 4) in->offset = i;
    else con_say(out, size, "AFXERROR: %s is not a valid offset mode.\n", v);
    return;
  }
  if (con_is(w, "smooth")) {
    double* const half[] = {&in->half_vec, &in->half_ang, &in->half_fov};
    static const char* const half_names[] = {"halfTimeVec", "halfTimeAng", "halfTimeFov"};
    if (con_is(v, "enabled")) {
      if (x[0]) in->smooth = atoi(x) != 0;
      else con_say(out, size, "mirv_input cfg smooth enabled 0|1 - Disable / enable smoothing.\nCurrent value: %i\n", in->smooth);
      return;
    }
    if (con_is(v, "halfTime")) {
      if (x[0]) in->half_vec = in->half_ang = in->half_fov = atof(x);
      else con_say(out, size, "mirv_input cfg smooth halfTime <fHalfTimeSecs> - Set new value for vec,ang,fov.\n");
      return;
    }
    for (int i = 0; i < 3; ++i)
      if (con_is(v, half_names[i])) {
        if (x[0]) *half[i] = atof(x);
        else con_say(out, size, "mirv_input cfg smooth %s <fHalfTimeSecs> - Set new value.\nCurrent value: %f\n", half_names[i], *half[i]);
        return;
      }
    if (con_is(v, "rotShortestPath")) {
      if (x[0]) in->shortest = atoi(x) != 0;
      else con_say(out, size, "mirv_input cfg smooth rotShortestPath 0|1 - Set new value.\nCurrent value: %i\n", in->shortest);
      return;
    }
    con_say(out, size,
            "mirv_input cfg smooth enabled [...]\n"
            "mirv_input cfg smooth halfTime [...]\n"
            "mirv_input cfg smooth halfTimeVec [...]\n"
            "mirv_input cfg smooth halfTimeAng [...]\n"
            "mirv_input cfg smooth halfTimeFov [...]\n"
            "mirv_input cfg smooth rotShortestPath [...] - If to rotate shortest path.\n");
    return;
  }
  if (con_is(w, "rotLocalSpace")) {
    if (v[0]) in->local = atoi(v) != 0;
    else con_say(out, size, "mirv_input cfg rotLocalSpace 0|1\nCurrent value: %i\n", in->local);
    return;
  }
  if (con_is(w, "stepFactor")) {
    if (v[0]) in->step = fmin(fmax(atof(v), 1), 8);
    else con_say(out, size, "mirv_input cfg stepFactor <fVal> - Where 1 <= <fVal> <= 8\nCurrent value: %f\n", in->step);
    return;
  }
  con_say(out, size,
          "Usage:\n"
          "mirv_input cfg mouseMoveSupport - Get value.\n"
          "mirv_input cfg mouseMoveSupport 0|1 - Disable / Enable mouse move support (use left / right mouse button).\n"
          "mirv_input cfg offsetMode - Get value.\n"
          "mirv_input cfg offsetMode last|ownLast|game|current - Default: current, last = old method (last outputted), ownLast = as outputted by mirv_input, game = as outputted by game, current = as outputted by current overrides.\n"
          "mirv_input cfg msens - Get mouse sensitivity.\n"
          "mirv_input cfg msens <dValue> - Set mouse sensitivity.\n"
          "mirv_input cfg ksens - Get keyboard sensitivity.\n"
          "mirv_input cfg ksens <dValue> - Set keyboard sensitivity.\n");
  for (int i = IN_K; i < IN_NCFG; ++i) {
    /* HLAE lists mForwardSpeed .. mDownSpeed with mBackwardSpeed, but takes mBackSpeed. */
    const char* n = i == IN_MBACK ? "mBackwardSpeed" : names[i];
    con_say(out, size, "mirv_input cfg %s - Get value.\nmirv_input cfg %s <dValue> - Set value.\n", n, n);
  }
  con_say(out, size,
          "mirv_input cfg smooth [...]\n"
          "mirv_input cfg rotLocalSpace [...] - Enable rotating in local space instead of global space\n"
          "mirv_input cfg stepFactor [...] - The factor to use for the speed increase/decrase.\n");
}

/* One mirv_input line, after the command's name, in HLAE's words; the reply, if any, goes in `out`. HLAE's usage
   calls the angles <yPitch> <xRoll> <zYaw>, but it takes them as pitch, yaw, roll. */
static inline void input_console(input* in, const char* line, char* out, size_t size) {
  char sub[16];
  out[0] = 0;
  const char* rest = con_word(line, sub, sizeof sub);
  const campath_view* l = &in->last;
  if (con_is(sub, "camera")) {
    in->on = 1;
  } else if (con_is(sub, "end")) {
    input_end(in);
  } else if (con_is(sub, "cfg")) {
    input_cfg(in, rest, out, size);
  } else if (con_is(sub, "mem")) {
    input_mem(in, rest, out, size);
  } else if (con_is(sub, "position") || con_is(sub, "angles")) {
    int at = con_is(sub, "angles") ? 3 : 0;
    double v[3] = {NAN, NAN, NAN};
    if (con_three(rest, (double* const[]){&v[0], &v[1], &v[2]})) {
      for (int i = 0; i < 3; ++i)
        if (!isnan(v[i])) in->pend[at + i] = v[i];
    } else if (at) {
      con_say(out, size,
              "mirv_input angles <yPitch> <xRoll> <zYaw> - Set new angles (only useful in camera input mode), use * where you don't want changes.\n"
              "Current value: %f %f %f\n",
              l->pitch, l->yaw, l->roll);
    } else {
      con_say(out, size,
              "mirv_input position <x> <y> <z> - Set new position (only useful in camera input mode), use * where you don't want changes.\n"
              "Current value: %f %f %f\n",
              l->x, l->y, l->z);
    }
  } else if (con_is(sub, "fov")) {
    char a[32], b[32];
    con_word(con_word(rest, a, sizeof a), b, sizeof b);
    if (b[0] && con_is(a, "real")) in->pend[6] = input_real_fov(in, atof(b));
    else if (a[0] && !b[0] && !con_is(a, "real")) in->pend[6] = atof(a); /* HLAE would take a bare `real` as fov 0 */
    else con_say(out, size, "mirv_input fov [real] <fov> - Set new fov (only useful in camera input mode).\nCurrent value: %f\n", l->fov);
  } else {
    con_say(out, size,
            "Usage:\n"
            "mirv_input camera - Enable camera input mode, see HLAE manual for keybinds etc.\n"
            "mirv_input cfg [...] - Control input mode configuration.\n"
            "mirv_input end - End input mode(s).\n"
            "mirv_input position [...]\n"
            "mirv_input angles [...]\n"
            "mirv_input fov [...]\n"
            "mirv_input mem [...] - Store, use, save and load mirv_input view states.\n");
  }
}
