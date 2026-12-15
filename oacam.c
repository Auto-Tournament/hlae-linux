/* Copyright (c) 2026 Sivert Gullberg Hansen. MIT licence: see LICENSE.
 * Portions ported from HLAE (advancedfx), MIT licence: see THIRD_PARTY.md.
 *
 * Camera for Linux CS2: an LD_PRELOAD library that takes over the spectator's view.
 * Like HLAE's AfxHookSource2, it replaces the engine->IsPlayingDemo() call inside
 * CViewRender::SetUpView with a call to us, and rewrites the CViewSetup's origin, angles and FOV.
 * Commands arrive as text on UDP 127.0.0.1:27999 (port: OACAM_PORT):
 *   cam x y z pitch yaw fov                       hold this view
 *   path secs x1 y1 z1 p1 y1 f1 x2 y2 z2 p2 y2 f2  ease from one view to the other
 *   off                                           give the view back to the game
 *   exec <console commands>                       run them in the game, as the console would
 *   time                                          answers "time <curtime>": the game time on screen
 *   campath add [t x y z pitch yaw roll fov]      a key (no numbers: the view on screen, at the game time)
 *   campath enabled 0|1 | edit start [abs <t>|delta+<s>|delta-<s>] | clear | print | save|load <file>   HLAE's mirv_campath (campath.h)
 *   fly [fwd right up pitch yaw]                  free camera from the view on screen; rates in units/s and deg/s
 *   glow on|off | glow RRGGBB RRGGBB              x-ray outlines on or off, or their T and CT colours
 *   cmd addAtTick|addAtTime|addTick|add|edit|remove|enabled|clear|print|load|save ...   HLAE's mirv_cmd (cmdsched.h)
 * HLAE's names work too, over UDP and as console commands in the game:
 *   mirv_campath ...                              campath ...
 *   mirv_cmd ...                                  cmd ...
 *   mirv_input camera | end                       fly (no rates) | off
 *   mirv_input cfg|position|angles|fov|mem ...    HLAE's mirv_input (input.h): fly is its camera, on keyboard and mouse
 *   mirv_colors glow t|ct default|<name>|<r> <g> <b> <a>   one team's x-ray colour, as glow RRGGBB RRGGBB sets both
 * The keyboard and mouse come from SDL3's event filter, which keeps the camera's keys from the game.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dlfcn.h>
#include <link.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "campath.h"
#include "cmdsched.h"
#include "input.h"

/* CViewSetup fields, as HLAE reads them (same on Linux). The size is the unscaled one, still last frame's when
   the hook runs, as HLAE's LastWidth and LastHeight are. */
enum { OFF_WIDTH = 0x434, OFF_HEIGHT = 0x43c, OFF_FOV = 0x498, OFF_ORIGIN = 0x4a0, OFF_ANGLES = 0x4b8 };

/* lea rax,[rip+engine]; mov rdi,[rax]; mov rax,[rdi]; call [rax+0x150]; test al,al; je;
   then the cl_demoviewoverride read: mov rax,[rip+cvar]; pxor xmm1,xmm1; movss xmm0,[rax+0x58] */
static const char PATTERN[] = "48 8d 05 ?? ?? ?? ?? 48 8b 38 48 8b 07 ff 90 50 01 00 00 84 c0 74 ?? 48 8b 05 ?? ?? ?? ?? 66 0f ef c9 f3 0f 10 40 58";
/* X-ray colours, packed a,b,g,r. Alpha 0 keeps the game's alpha; HLAE's colours set their own. */
#define GLOW_T_DEFAULT 0x56AFE0u
#define GLOW_CT_DEFAULT 0xDD9B72u
static volatile int g_glow_on = 1;
static volatile uint32_t g_glow_t = 0x482AC0u;  /* #c02a48, T outline */
static volatile uint32_t g_glow_ct = 0xC05448u; /* #4854c0, CT outline */

static void** g_engine_slot; /* where the client keeps the engine interface pointer */
static int g_sock = -1;

typedef struct { double v[6]; } view_t; /* x y z pitch yaw fov */
static int g_mode;                       /* 0 off, 1 hold, 2 path; fly is mirv_input's camera, g_in.on */
static view_t g_a, g_b;
static double g_t0, g_secs;
static char g_exec[1024]; /* commands waiting for the game thread */
static void** g_globals_slot; /* where the client keeps its CGlobalVars pointer */
static volatile float g_curtime = -1;
static campath g_cp;
static int g_cp_on;
/* mirv_input. Its view on screen (last) is campath add's too. SDL's event filter may run on another thread than
   the frame and the console, so all three take the lock, and none calls SDL or the engine while holding it. */
static input g_in = INPUT_INIT;
static pthread_mutex_t g_in_lock = PTHREAD_MUTEX_INITIALIZER;
static cmdsched g_cmds = {.last_tick = -1, .last_time = -1};
static char g_due[CMDSCHED_MAX * CMDSCHED_LEN + 1]; /* this frame's due commands */

static double now(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* HLAE's mirv_colors glow t|ct: one team's x-ray colour. A colour turns the x-ray colours on, as `glow RRGGBB
   RRGGBB` does; HLAE lifts 0 channels to 1, since a 0 breaks the glow. */
static void colors_console(const char* line, char* out, size_t size) {
  char what[16], team[8], word[16], more[2];
  const char* rest = con_word(con_word(line, what, sizeof what), team, sizeof team);
  int t = con_is(team, "t");
  volatile uint32_t* c = t ? &g_glow_t : con_is(team, "ct") ? &g_glow_ct : NULL;
  uint32_t v, def = t ? GLOW_T_DEFAULT : GLOW_CT_DEFAULT;
  if (!con_is(what, "glow") || !c) {
    con_say(out, size, "mirv_colors glow t <option> - Control T color.\nmirv_colors glow ct <option> - Control CT color.\n");
    return;
  }
  con_word(con_word(rest, word, sizeof word), more, sizeof more);
  if (con_is(word, "default") && !more[0]) {
    *c = def;
  } else if (con_color(rest, &v)) {
    for (int s = 0; s < 32; s += 8)
      if (!(v >> s & 0xFF)) v |= 1u << s;
    *c = v, g_glow_on = 1;
  } else {
    con_say(out, size, "mirv_colors glow %s <option> - Control %s color.\nCurrent value: ", t ? "t" : "ct", t ? "T" : "CT");
    if ((*c & 0xFFFFFFu) == def) con_say(out, size, "default\n");
    else con_say(out, size, "%u %u %u %u\n", *c & 0xFF, *c >> 8 & 0xFF, *c >> 16 & 0xFF, *c >> 24);
    con_say(out, size, "<option>: default, red, green, blue, yellow, cyan, magenta, white, black or <r> <g> <b> <a>\n");
  }
}

/* What follows `name` if `buf` starts with that word, else NULL. */
static const char* after(const char* buf, const char* name) {
  size_t n = strlen(name);
  return !strncmp(buf, name, n) && (buf[n] == ' ' || !buf[n]) ? buf + n : NULL;
}

/* One command, from the UDP port or the console. A reply, if any, goes in `out` ("" = none). cam, path, fly and off
   take turns: fly is mirv_input's camera, with its rates as constant motion, and off is its end. */
static void handle(const char* buf, char* out, size_t outlen) {
  out[0] = 0;
  double a[13];
  const char* rest;
  pthread_mutex_lock(&g_in_lock);
  if (sscanf(buf, "cam %lf %lf %lf %lf %lf %lf", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5]) == 6) {
    memcpy(g_a.v, a, sizeof g_a.v);
    g_mode = 1, input_end(&g_in);
  } else if (sscanf(buf, "path %lf %lf %lf %lf %lf %lf %lf %lf %lf %lf %lf %lf %lf", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &a[6],
                    &a[7], &a[8], &a[9], &a[10], &a[11], &a[12]) == 13) {
    g_secs = a[0] > 0.05 ? a[0] : 0.05;
    memcpy(g_a.v, a + 1, sizeof g_a.v);
    memcpy(g_b.v, a + 7, sizeof g_b.v);
    g_t0 = now();
    g_mode = 2, input_end(&g_in);
  } else if (!strncmp(buf, "glow", 4)) {
    unsigned t, ct;
    if (!strcmp(buf, "glow off")) g_glow_on = 0;
    else if (!strcmp(buf, "glow on")) g_glow_on = 1;
    else if (sscanf(buf, "glow %6x %6x", &t, &ct) == 2) /* RRGGBB for T, then CT */
      g_glow_t = ((t & 0xFF) << 16) | (t & 0xFF00) | (t >> 16), g_glow_ct = ((ct & 0xFF) << 16) | (ct & 0xFF00) | (ct >> 16), g_glow_on = 1;
  } else if (!strncmp(buf, "fly", 3)) {
    g_mode = 0, g_in.on = 1;
    if (sscanf(buf, "fly %lf %lf %lf %lf %lf", &a[0], &a[1], &a[2], &a[3], &a[4]) == 5) input_fly(&g_in, a);
  } else if (!strncmp(buf, "off", 3)) {
    g_mode = 0, input_end(&g_in);
  } else if (!strncmp(buf, "time", 4)) {
    snprintf(out, outlen, "time %.4f", (double)g_curtime);
  } else if ((rest = after(buf, "campath")) || (rest = after(buf, "mirv_campath"))) {
    campath_console(&g_cp, &g_cp_on, g_curtime, &g_in.last, rest, out, outlen);
  } else if ((rest = after(buf, "cmd")) || (rest = after(buf, "mirv_cmd"))) {
    cmdsched_console(&g_cmds, rest, out, outlen);
  } else if ((rest = after(buf, "mirv_input"))) {
    char w[8];
    con_word(rest, w, sizeof w);
    input_console(&g_in, rest, out, outlen);
    if (g_in.on || con_is(w, "end")) g_mode = 0; /* camera, as fly; end, as off */
  } else if ((rest = after(buf, "mirv_colors"))) {
    colors_console(rest, out, outlen);
  } else if (!strncmp(buf, "exec ", 5)) {
    size_t have = strlen(g_exec), add = strlen(buf + 5);
    if (have + add + 2 < sizeof g_exec) {
      if (have) g_exec[have++] = ';';
      memcpy(g_exec + have, buf + 5, add + 1);
    }
  }
  pthread_mutex_unlock(&g_in_lock);
}

/* Room for `mirv_cmd print` with every command at full length. */
#define OUT_SIZE (CMDSCHED_MAX * (CMDSCHED_LEN + 64))

static void poll_commands(void) {
  static char out[OUT_SIZE];
  char buf[512];
  for (;;) {
    struct sockaddr_in from;
    socklen_t flen = sizeof from;
    ssize_t n = recvfrom(g_sock, buf, sizeof buf - 1, MSG_DONTWAIT, (struct sockaddr*)&from, &flen);
    if (n <= 0) return;
    while (n && isspace((unsigned char)buf[n - 1])) --n; /* `echo cmd | nc -u` sends a newline */
    buf[n] = 0;
    handle(buf, out, sizeof out);
    size_t len = strlen(out);
    if (len > 65507) memcpy(out + 65504, "...", 4), len = 65507; /* the most one UDP datagram holds */
    if (len) sendto(g_sock, out, len, 0, (struct sockaddr*)&from, flen);
  }
}

/* Console commands: CS2's ICvar (tier0, "VEngineCvar007") RegisterConCommand, vtable slot 42, as
   HLAE's WrpConsole does. The command record's layout and its constants are HLAE's (icvar.h). */
typedef struct {
  const char* name;
  const char* help;
  int64_t flags;
  void* callback; /* an object whose vtable's first entry is the handler */
  size_t kind;    /* 0x0101: the callback is an interface object */
  size_t unk40;
  size_t unk48;
  size_t next;
} console_cmd;

static void (*g_msg)(const char*, ...);

/* CCommand keeps the whole line in an inline buffer: find it by the command's own name, then handle it
   as the same line over UDP would be. */
static void console_line(const char* args, const char* name) {
  const char* line = memmem(args, 1024, name, strlen(name));
  if (!line) return;
  static char out[OUT_SIZE];
  char buf[512];
  snprintf(buf, sizeof buf, "%s", line);
  size_t n = strlen(buf);
  while (n && (buf[n - 1] == ' ' || buf[n - 1] == '\n')) buf[--n] = 0;
  handle(buf, out, sizeof out);
  /* A line per call, as HLAE prints: `mirv_cmd print` can run to kilobytes. */
  for (char* l = out; *l && g_msg;) {
    char* nl = strchr(l, '\n');
    if (nl) *nl = 0;
    g_msg("%s\n", l);
    l = nl ? nl + 1 : l + strlen(l);
  }
}

/* The engine calls the callback object's first virtual with the object itself, so one handler serves every
   command: the object carries the command's name. */
typedef struct { void** vtable; const char* name; } console_cb;
static void on_console(console_cb* self, void* ctx, const char* args) {
  (void)ctx;
  console_line(args, self->name);
}
static void* g_console_vtable[] = {(void*)on_console};
static console_cb g_console_cbs[] = {
    {g_console_vtable, "mirv_campath"}, {g_console_vtable, "mirv_cmd"}, {g_console_vtable, "mirv_input"}, {g_console_vtable, "mirv_colors"}};
static console_cmd g_console_cmds[] = {
    {"mirv_campath", "HLAE's campath on Linux. mirv_campath for usage.", 0, &g_console_cbs[0], 0x0101, 0, 1, 0},
    {"mirv_cmd", "HLAE's mirv_cmd on Linux: commands at demo ticks. mirv_cmd for usage.", 0, &g_console_cbs[1], 0x0101, 0, 1, 0},
    {"mirv_input", "HLAE's mirv_input on Linux: the free camera. mirv_input for usage.", 0, &g_console_cbs[2], 0x0101, 0, 1, 0},
    {"mirv_colors", "HLAE's mirv_colors on Linux: x-ray colours. mirv_colors for usage.", 0, &g_console_cbs[3], 0x0101, 0, 1, 0}};

static void register_commands(void) {
  void* tier0 = dlopen("libtier0.so", RTLD_NOW | RTLD_NOLOAD);
  if (!tier0) return;
  g_msg = (void (*)(const char*, ...))dlsym(tier0, "Msg");
  void* (*create)(const char*, int*) = (void* (*)(const char*, int*))dlsym(tier0, "CreateInterface");
  void* cvar = create ? create("VEngineCvar007", NULL) : NULL;
  if (!cvar) return;
  size_t (*reg)(void*, console_cmd*, int64_t) = (*(size_t (***)(void*, console_cmd*, int64_t))cvar)[42];
  for (size_t i = 0; i < sizeof g_console_cmds / sizeof *g_console_cmds; ++i) {
    size_t id = reg(cvar, &g_console_cmds[i], 0);
    if (g_msg) g_msg("liboacam: %s registered (%zu)\n", g_console_cmds[i].name, id);
  }
}

static double ease(double t) { return t <= 0 ? 0 : t >= 1 ? 1 : t * t * (3 - 2 * t); }

/* Yaw takes the short way round. */
static double lerp_angle(double a, double b, double e) {
  double d = fmod(b - a + 540.0, 360.0) - 180.0;
  return a + d * e;
}

/* SDL3's events, as SDL_events.h (3.2) lays them out; SDL keeps layouts and numbers across 3.x, and CS2 ships 3.5.
   Only what mirv_input reads. */
enum {
  EV_FOCUS_GAINED = 0x20e, EV_FOCUS_LOST, EV_KEY_DOWN = 0x300, EV_KEY_UP, EV_TEXT_EDITING, EV_TEXT_INPUT,
  EV_MOUSE_MOTION = 0x400, EV_BUTTON_DOWN, EV_BUTTON_UP, EV_WHEEL
};
typedef union {
  uint32_t type;
  struct { uint32_t type, reserved; uint64_t timestamp; uint32_t window, which; int32_t scancode; uint32_t key; uint16_t mod, raw; bool down, repeat; } key;
  struct { uint32_t type, reserved; uint64_t timestamp; uint32_t window, which, state; float x, y, xrel, yrel; } motion;
  struct { uint32_t type, reserved; uint64_t timestamp; uint32_t window, which; uint8_t button; bool down; uint8_t clicks, padding; float x, y; } button;
  struct { uint32_t type, reserved; uint64_t timestamp; uint32_t window, which; float x, y; } wheel;
  uint8_t padding[128];
} sdl_event;
typedef bool (*sdl_filter)(void*, sdl_event*);
static sdl_filter g_sdl_next; /* the filter that was there before ours */
static void* g_sdl_next_data;
static void* (*g_sdl_focus)(void);               /* SDL_GetKeyboardFocus */
static bool (*g_sdl_relative)(void*);            /* SDL_GetWindowRelativeMouseMode */
static bool (*g_sdl_set_relative)(void*, bool);  /* SDL_SetWindowRelativeMouseMode */
static bool (*g_sdl_text)(void*);                /* SDL_TextInputActive: mirv_input waits while the console has the keys */
static double g_frame_at;                        /* when view_frame last ran */

/* HLAE's window procedure hook as an SDL event filter: mirv_input sees each event before the game and keeps the
   ones HLAE keeps from it. It runs on whichever thread pumps SDL's events. */
static bool on_sdl_event(void* data, sdl_event* e) {
  (void)data;
  int eat = 0;
  pthread_mutex_lock(&g_in_lock);
  if (now() - g_frame_at > 0.25) g_in.suspend = 1; /* no frames, as out of the map: the game has its input */
  switch (e->type) {
  case EV_FOCUS_GAINED:
  case EV_FOCUS_LOST: input_focus(&g_in, e->type == EV_FOCUS_GAINED); break;
  case EV_KEY_DOWN:
  case EV_KEY_UP: eat = input_key(&g_in, e->key.scancode, e->key.key, e->type == EV_KEY_DOWN); break;
  case EV_TEXT_INPUT: eat = input_text(&g_in); break;
  case EV_MOUSE_MOTION: eat = input_motion(&g_in, e->motion.xrel, e->motion.yrel); break;
  case EV_BUTTON_DOWN:
  case EV_BUTTON_UP: eat = input_button(&g_in, e->button.button, e->type == EV_BUTTON_DOWN); break;
  case EV_WHEEL: eat = input_wheel(&g_in, e->wheel.y); break;
  }
  pthread_mutex_unlock(&g_in_lock);
  return !eat && (!g_sdl_next || g_sdl_next(g_sdl_next_data, e));
}

/* HLAE hides the cursor and keeps it in the window while the camera has the mouse. SDL's relative mode does both:
   we switch it on if the game had it off, and off again when the camera lets go. */
static void sdl_mouse(int active) {
  static void* win;
  if (!g_sdl_set_relative) return;
  if (active && !win) {
    void* w = g_sdl_focus();
    if (w && !g_sdl_relative(w)) g_sdl_set_relative(w, true), win = w;
  } else if (!active && win) {
    g_sdl_set_relative(win, false), win = NULL;
  }
}

/* The frame's view: campath, cam or path, then mirv_input, in HLAE's order. dt is the time since the last frame.
   Returns whether the camera has the keyboard and mouse. */
static int view_frame(unsigned char* setup, double dt, int console) {
  float* o = (float*)(setup + OFF_ORIGIN);
  float* r = (float*)(setup + OFF_ANGLES);
  float* fov = (float*)(setup + OFF_FOV);
  campath_view v = {o[0], o[1], o[2], r[0], r[1], r[2], *fov};
  pthread_mutex_lock(&g_in_lock);
  g_in.game = v, g_in.suspend = console, g_frame_at = now();
  g_in.width = *(const int*)(setup + OFF_WIDTH), g_in.height = *(const int*)(setup + OFF_HEIGHT);
  int over = !g_mode && g_cp_on && campath_eval(&g_cp, g_curtime, &v);
  if (g_mode) {
    view_t a = g_a;
    if (g_mode == 2) {
      double e = ease((now() - g_t0) / g_secs);
      for (int i = 0; i < 6; ++i) a.v[i] = i == 4 ? lerp_angle(g_a.v[i], g_b.v[i], e) : g_a.v[i] + (g_b.v[i] - g_a.v[i]) * e;
    }
    v = (campath_view){a.v[0], a.v[1], a.v[2], a.v[3], a.v[4], 0, a.v[5]};
    over = 1;
  }
  over |= input_override(&g_in, dt, &v);
  if (over) o[0] = v.x, o[1] = v.y, o[2] = v.z, r[0] = v.pitch, r[1] = v.yaw, r[2] = v.roll, *fov = v.fov;
  g_in.last = (campath_view){o[0], o[1], o[2], r[0], r[1], r[2], *fov};
  input_frame_end(&g_in);
  int active = input_active(&g_in);
  pthread_mutex_unlock(&g_in_lock);
  return active;
}

/* Called from SetUpView in place of engine->IsPlayingDemo(), with the CViewSetup. */
static int on_setup_view(unsigned char* setup) {
  float interp = 0; /* how far the frame is between ticks */
  /* CGlobalVars: curtime is the float at +48 (HLAE's MirvTime). */
  if (g_globals_slot && *g_globals_slot) {
    g_curtime = *(float*)((unsigned char*)*g_globals_slot + 48);
    interp = *(float*)((unsigned char*)*g_globals_slot + 56); /* interpolation amount, as HLAE's MirvTime */
  }
  static int registered;
  if (!registered) registered = 1, register_commands();
  if (g_sock >= 0) poll_commands();
  static double at;
  double t = now(), dt = at ? fmin(t - at, 0.1) : 0; /* a stall must not throw the camera across the map */
  at = t;
  /* HLAE asks IGameUIService::Con_IsVisible (slot 25), which is always false in Linux CS2; the console's text input
     is on in SDL exactly while it is open. */
  void* window = g_sdl_text && g_sdl_focus ? g_sdl_focus() : NULL;
  int console = window && g_sdl_text(window);
  sdl_mouse(view_frame(setup, dt, console));
  void* engine = *g_engine_slot;
  /* ISource2EngineToClient::ExecuteClientCmd, slot 51 (HLAE's cdll_int.h); IsPlayingDemo is 42. */
  void (*execute)(void*, int, const char*, int, double, uint64_t) = (*(void (***)(void*, int, const char*, int, double, uint64_t))engine)[51];
  /* HLAE's command system tick: ISource2EngineToClient::GetDemoFile (slot 69), IDemoFile::GetDemoTick
     plus the interpolation amount; 0 without a demo. Its time is curtime. The object is a CDemoPlayer, and
     GetDemoTick is slot 4 here, HLAE's 3: Linux vtables start with two destructors, Windows ones with one. */
  void* demo = (*(void* (***)(void*))engine)[69](engine);
  double tick = demo ? (*(int (***)(void*))demo)[4](demo) + (double)interp : 0;
  cmdsched_due(&g_cmds, tick, g_curtime, g_due, sizeof g_due);
  for (const char* c = g_due; *c; c += strlen(c) + 1) execute(engine, 0, c, 1, NAN, 0);
  if (g_exec[0]) {
    execute(engine, 0, g_exec, 1, NAN, 0);
    g_exec[0] = 0;
  }
  int (*is_playing_demo)(void*) = (*(int (***)(void*))engine)[0x150 / 8];
  return is_playing_demo(engine);
}

static int (*const g_hook)(unsigned char*) = on_setup_view; /* call [rax] reads the target from here */

static int match_pat(const unsigned char* p, const char* s) {
  for (; *s; s += (s[2] ? 3 : 2), ++p) {
    if (s[0] == '?') continue;
    if (*p != (unsigned char)strtoul((char[]){s[0], s[1], 0}, NULL, 16)) return 0;
  }
  return 1;
}

struct find { uintptr_t lo, hi; };
static int find_client(struct dl_phdr_info* info, size_t size, void* data) {
  (void)size;
  if (!info->dlpi_name || !strstr(info->dlpi_name, "/libclient.so")) return 0;
  struct find* f = data;
  for (int i = 0; i < info->dlpi_phnum; ++i) {
    const ElfW(Phdr)* ph = &info->dlpi_phdr[i];
    if (ph->p_type == PT_LOAD && (ph->p_flags & PF_X)) {
      f->lo = info->dlpi_addr + ph->p_vaddr;
      f->hi = f->lo + ph->p_memsz;
    }
  }
  return 1;
}

static int patch(void) {
  struct find f = {0, 0};
  dl_iterate_phdr(find_client, &f);
  if (!f.lo) return 0;
  unsigned char* hit = NULL;
  int count = 0;
  for (unsigned char* p = (unsigned char*)f.lo; p + 48 < (unsigned char*)f.hi; ++p)
    if (match_pat(p, PATTERN)) hit = p, ++count;
  if (count != 1) {
    fprintf(stderr, "oacam: SetUpView pattern found %d times, not patching\n", count);
    return -1;
  }
  /* Same register as the [r14+0x4a0] origin reads before it. */
  g_engine_slot = (void**)(hit + 7 + *(int32_t*)(hit + 3));
  unsigned char code[19] = {0x4c, 0x89, 0xf7, /* mov rdi, r14 (CViewSetup) */
                            0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, /* movabs rax, &g_hook */
                            0xff, 0x10, /* call [rax] */
                            0x0f, 0x1f, 0x40, 0x00}; /* nop */
  const void* target = &g_hook;
  memcpy(code + 5, &target, 8);
  uintptr_t page = (uintptr_t)hit & ~(uintptr_t)4095;
  if (mprotect((void*)page, 8192, PROT_READ | PROT_WRITE | PROT_EXEC)) return -1;
  memcpy(hit, code, sizeof code);
  mprotect((void*)page, 8192, PROT_READ | PROT_EXEC);
  fprintf(stderr, "oacam: patched SetUpView at libclient+0x%lx\n", (unsigned long)((uintptr_t)hit - f.lo));
  return 1;
}

/* X-ray colours, as HLAE's mirv_colors: the glow colour setter stores RGBA (packed a,b,g,r) at +0x40, then
 * notifies the object at +0x18. CS2's own T and CT x-ray colours are swapped for ours; other glows pass through. */
#define GLOW_PATTERN "39 77 40 74 03 89 77 40 48 8B 7F 18 48 85 FF 74 ?? E9"
static void (*g_glow_notify)(void*, uint32_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
static void on_set_glow(unsigned char* prop, uint32_t color, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5) {
  uint32_t rgb = color & 0xFFFFFFu;
  volatile uint32_t* ours = !g_glow_on ? NULL : rgb == GLOW_T_DEFAULT ? &g_glow_t : rgb == GLOW_CT_DEFAULT ? &g_glow_ct : NULL;
  if (ours) color = *ours >> 24 ? *ours : (color & 0xFF000000u) | *ours;
  *(uint32_t*)(prop + 0x40) = color;
  void* child = *(void**)(prop + 0x18);
  if (child) g_glow_notify(child, color, a2, a3, a4, a5);
}
static void (*const g_glow_hook)(unsigned char*, uint32_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t) = on_set_glow;

static void patch_glow(void) {
  struct find f = {0, 0};
  dl_iterate_phdr(find_client, &f);
  unsigned char* hit = NULL;
  int count = 0;
  for (unsigned char* p = (unsigned char*)f.lo; f.lo && p + 32 < (unsigned char*)f.hi; ++p)
    if (match_pat(p, GLOW_PATTERN)) hit = p, ++count;
  if (count != 1) return (void)fprintf(stderr, "oacam: glow colour setter found %d times, x-ray keeps CS2's colours\n", count);
  g_glow_notify = (void*)(hit + 22 + *(int32_t*)(hit + 18));
  unsigned char code[12] = {0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, /* movabs rax, on_set_glow */
                            0xff, 0xe0};                         /* jmp rax */
  const void* target = (const void*)g_glow_hook;
  memcpy(code + 2, &target, 8);
  uintptr_t page = (uintptr_t)hit & ~(uintptr_t)4095;
  if (mprotect((void*)page, 8192, PROT_READ | PROT_WRITE | PROT_EXEC)) return;
  memcpy(hit, code, sizeof code);
  mprotect((void*)page, 8192, PROT_READ | PROT_EXEC);
  fprintf(stderr, "oacam: x-ray colours at libclient+0x%lx\n", (unsigned long)((uintptr_t)hit - f.lo));
}

/* Source2Client002's SetGlobals (slot 11, as HLAE) stores its argument: mov [rip+x], rsi. */
static void find_globals(void) {
  void* h = dlopen("libclient.so", RTLD_NOW | RTLD_NOLOAD);
  if (!h) return;
  void* (*create)(const char*, int*) = (void* (*)(const char*, int*))dlsym(h, "CreateInterface");
  void* client = create ? create("Source2Client002", NULL) : NULL;
  if (!client) return fprintf(stderr, "oacam: no Source2Client002\n"), (void)0;
  for (int slot = 11; slot <= 12 && !g_globals_slot; ++slot) {
    unsigned char* fn = (*(unsigned char***)client)[slot];
    for (int i = 0; i < 48; ++i)
      if (fn[i] == 0x48 && fn[i + 1] == 0x89 && fn[i + 2] == 0x35) {
        g_globals_slot = (void**)(fn + i + 7 + *(int32_t*)(fn + i + 3));
        fprintf(stderr, "oacam: globals via slot %d\n", slot);
        break;
      }
  }
  if (!g_globals_slot) fprintf(stderr, "oacam: SetGlobals not recognised, no game time\n");
}

/* SDL3, which CS2 loads from its bin folder before the client: input, and the console's state. */
static void hook_input(void) {
  void* sdl = dlopen("libSDL3.so.0", RTLD_NOW | RTLD_NOLOAD);
  bool (*get)(sdl_filter*, void**) = sdl ? (bool (*)(sdl_filter*, void**))dlsym(sdl, "SDL_GetEventFilter") : NULL;
  void (*set)(sdl_filter, void*) = sdl ? (void (*)(sdl_filter, void*))dlsym(sdl, "SDL_SetEventFilter") : NULL;
  if (!get || !set) {
    fprintf(stderr, "oacam: no SDL3, so mirv_input has no keyboard and mouse\n");
    return;
  }
  g_sdl_focus = (void* (*)(void))dlsym(sdl, "SDL_GetKeyboardFocus");
  g_sdl_text = (bool (*)(void*))dlsym(sdl, "SDL_TextInputActive");
  g_sdl_relative = (bool (*)(void*))dlsym(sdl, "SDL_GetWindowRelativeMouseMode");
  if (g_sdl_focus && g_sdl_relative) g_sdl_set_relative = (bool (*)(void*, bool))dlsym(sdl, "SDL_SetWindowRelativeMouseMode");
  if (!get(&g_sdl_next, &g_sdl_next_data)) g_sdl_next = NULL;
  set(on_sdl_event, NULL);
  fprintf(stderr, "oacam: mirv_input on SDL's event filter%s%s\n", g_sdl_next ? ", before the game's" : "", g_sdl_text ? "" : ", no console state");
}

static void* waiter(void* arg) {
  (void)arg;
  for (int i = 0; i < 600; ++i) { /* libclient.so is dlopen'ed late; wait up to 2 minutes */
    int r = patch();
    if (r) {
      if (r > 0) find_globals(), patch_glow(), hook_input();
      return NULL;
    }
    usleep(200000);
  }
  fprintf(stderr, "oacam: libclient.so never loaded\n");
  return NULL;
}

__attribute__((constructor)) static void init(void) {
  const char* exe = getenv("OACAM_ONLY");
  char self[256] = "";
  ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
  if (n > 0) self[n] = 0;
  if (!strstr(self, exe && *exe ? exe : "/cs2")) return; /* LD_PRELOAD reaches every child process */
  g_sock = socket(AF_INET, SOCK_DGRAM, 0);
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  const char* port = getenv("OACAM_PORT");
  a.sin_port = htons(port ? atoi(port) : 27999);
  if (bind(g_sock, (struct sockaddr*)&a, sizeof a)) close(g_sock), g_sock = -1;
  pthread_t t;
  pthread_create(&t, NULL, waiter, NULL);
  pthread_detach(t);
}
