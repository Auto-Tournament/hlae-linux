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
 *   mirv_colors trails|teamid t|ct ..., smokes t|ct default|<name>|<r> <g> <b>, trails width <f>   HLAE's other colours
 *   mirv_streams record name|fps|start|end|screen|startMovieWav ..., settings add ffmpeg ...   HLAE's screen recording and its audio (streams.h, capture.c)
 * The keyboard and mouse come from SDL3's event filter, which keeps the camera's keys from the game.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <link.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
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
#include "streams.h"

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
/* mirv_colors trails, smokes and teamid: each team's colour ([0] T, [1] CT), packed a,b,g,r, if the user set one
   (HLAE's `use`); otherwise the game keeps its own. */
typedef struct { volatile uint32_t abgr[2]; volatile int use[2]; } team_colors;
static team_colors g_trails, g_smokes, g_teamid;
static volatile float g_trail_width = 1;
static const uint32_t TEAMID_DEFAULT[2] = {0xFF54BEEAu, 0xFFFAC896u}; /* #eabe54, rgb(150, 200, 250) */
static void teamid_apply(void);

static void** g_engine_slot; /* where the client keeps the engine interface pointer */
static int g_sock = -1;

typedef struct { double v[6]; } view_t; /* x y z pitch yaw fov */
static int g_mode;                       /* 0 off, 1 hold, 2 path; fly is mirv_input's camera, g_in.on */
static view_t g_a, g_b;
static double g_t0, g_secs;
static char g_exec[1024]; /* commands waiting for the game thread */
streams oacam_streams = STREAMS_INIT; /* not static: capture.c, the Vulkan layer, records what it says */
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

/* HLAE's mirv_colors: glow, trails, smokes and teamid, each for T or CT, and the trails' width. Smokes take
   <r> <g> <b>, the others <r> <g> <b> <a>. A glow colour turns the x-ray colours on, as `glow RRGGBB RRGGBB` does;
   HLAE lifts its 0 channels to 1, since a 0 breaks the glow. */
static void colors_console(const char* line, char* out, size_t size) {
  static const char* const kinds[] = {"glow", "trails", "smokes", "teamid"};
  static const char* const about[] = {"glow", "trails", "smokes", "team id overhead"};
  team_colors* const sets[] = {NULL, &g_trails, &g_smokes, &g_teamid};
  volatile uint32_t* const glow[] = {&g_glow_t, &g_glow_ct};
  const uint32_t glow_def[] = {GLOW_T_DEFAULT, GLOW_CT_DEFAULT};
  char kind[16], team[8], word[16], more[2];
  const char* rest = con_word(con_word(line, kind, sizeof kind), team, sizeof team);
  int k = 0;
  while (k < 4 && !con_is(kind, kinds[k])) ++k;
  if (k == 4) {
    for (int i = 0; i < 4; ++i) con_say(out, size, "mirv_colors %s [...] - Control %s colors.\n", kinds[i], about[i]);
    return;
  }
  con_word(con_word(rest, word, sizeof word), more, sizeof more);
  if (k == 1 && con_is(team, "width")) {
    if (word[0] && !more[0]) g_trail_width = (float)atof(word);
    else con_say(out, size, "mirv_colors trails width <f> - Set width of trails (Default: 1.0).\nCurrent value: %.1f\n", g_trail_width);
    return;
  }
  int ct = con_is(team, "ct"), n = k == 2 ? 3 : 4;
  team_colors* s = sets[k];
  uint32_t v;
  if (!ct && !con_is(team, "t")) {
    con_say(out, size, "mirv_colors %s t <option> - Control T color.\nmirv_colors %s ct <option> - Control CT color.\n", kinds[k], kinds[k]);
    if (k == 1) con_say(out, size, "mirv_colors trails width <f> - Set width of trails (Default: 1.0).\n");
    con_say(out, size,
            "Where <option> is one of:\ndefault - use default game color\n<color> - one of the default colors e.g. red\n%s\n"
            "Available colors:\nred, green, blue, yellow, cyan, magenta, white, black\n",
            n == 3 ? "<0-255> <0-255> <0-255> - color in RGB format e.g. 255 0 0 " : "<0-255> <0-255> <0-255> <0-255> - color in RGBA format e.g. 255 0 0 255");
    return;
  }
  if (con_is(word, "default") && !more[0]) {
    if (s) s->use[ct] = 0;
    else *glow[ct] = glow_def[ct];
  } else if (con_color(rest, n, &v)) {
    if (s) {
      s->abgr[ct] = v, s->use[ct] = 1;
    } else {
      for (int b = 0; b < 32; b += 8)
        if (!(v >> b & 0xFF)) v |= 1u << b;
      *glow[ct] = v, g_glow_on = 1;
    }
  } else {
    uint32_t c = s ? s->abgr[ct] : *glow[ct];
    con_say(out, size, "mirv_colors %s %s <option> - Control %s color.\nCurrent value: ", kinds[k], ct ? "ct" : "t", ct ? "CT" : "T");
    if (s ? !s->use[ct] : (c & 0xFFFFFFu) == glow_def[ct]) con_say(out, size, "default\n");
    else if (n == 3) con_say(out, size, "%u %u %u\n", c & 0xFF, c >> 8 & 0xFF, c >> 16 & 0xFF);
    else con_say(out, size, "%u %u %u %u\n", c & 0xFF, c >> 8 & 0xFF, c >> 16 & 0xFF, c >> 24);
    return;
  }
  if (k == 3) teamid_apply();
}

/* Queues console commands for the game thread, which runs them after this frame's mirv_cmd ones. */
static void exec_later(const char* cmds) {
  size_t have = strlen(g_exec), add = strlen(cmds);
  if (have + add + 2 < sizeof g_exec) {
    if (have) g_exec[have++] = ';';
    memcpy(g_exec + have, cmds, add + 1);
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
  } else if ((rest = after(buf, "mirv_streams"))) {
    char later[64];
    streams_console(&oacam_streams, rest, out, outlen, later, sizeof later);
    if (later[0]) exec_later(later);
  } else if (!strncmp(buf, "exec ", 5)) {
    exec_later(buf + 5);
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
    {g_console_vtable, "mirv_campath"}, {g_console_vtable, "mirv_cmd"}, {g_console_vtable, "mirv_input"}, {g_console_vtable, "mirv_colors"}, {g_console_vtable, "mirv_streams"}};
static console_cmd g_console_cmds[] = {
    {"mirv_campath", "HLAE's campath on Linux. mirv_campath for usage.", 0, &g_console_cbs[0], 0x0101, 0, 1, 0},
    {"mirv_cmd", "HLAE's mirv_cmd on Linux: commands at demo ticks. mirv_cmd for usage.", 0, &g_console_cbs[1], 0x0101, 0, 1, 0},
    {"mirv_input", "HLAE's mirv_input on Linux: the free camera. mirv_input for usage.", 0, &g_console_cbs[2], 0x0101, 0, 1, 0},
    {"mirv_colors", "HLAE's mirv_colors on Linux: x-ray, trail, smoke and team id colours. mirv_colors for usage.", 0, &g_console_cbs[3], 0x0101, 0, 1, 0},
    {"mirv_streams", "HLAE's mirv_streams on Linux: screen recording. mirv_streams for usage.", 0, &g_console_cbs[4], 0x0101, 0, 1, 0}};

static void* g_cvar;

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
  g_cvar = cvar;
}

/* tier1's CCommand, laid out as the engine reads it: startmovie takes the argument count at 0x438 and the array
   at 0x440. Each buffer is a CUtlVector over fixed storage: size, then memory, count and grow flags. */
typedef struct { int size; char* base; int alloc, grow; char fixed[512]; } cmd_chars;
typedef struct {
  int argv0_size;
  cmd_chars args, argv;
  struct { int size; char** base; int alloc, grow; char* fixed[64]; } list;
} ccommand;
_Static_assert(offsetof(ccommand, list) == 0x438 && offsetof(ccommand, list.base) == 0x440, "tier1's CCommand");

/* Runs a command the console refuses: CS2 keeps startmovie and endmovie for development. HLAE runs them through
   ICvar's FindCommand (slot 17) and DispatchConCommand (20), with a CCommand as tier1's constructor builds it.
   The game thread only. */
static void dispatch(int argc, const char* const* argv) {
  if (!g_cvar) return;
  uint64_t (*find)(void*, const char*, bool) = (*(uint64_t (***)(void*, const char*, bool))g_cvar)[17];
  void (*run)(void*, uint64_t, const int*, const ccommand*) = (*(void (***)(void*, uint64_t, const int*, const ccommand*))g_cvar)[20];
  uint64_t handle = find(g_cvar, argv[0], false); /* a ConCommandHandle: 16 bits, 0xFFFF for none */
  if ((uint16_t)handle == 0xFFFF) {
    if (g_msg) g_msg("liboacam: the game has no %s command\n", argv[0]);
    return;
  }
  static ccommand c;
  memset(&c, 0, sizeof c);
  c.args = c.argv = (cmd_chars){.alloc = 512, .grow = INT32_MIN}; /* CUtlMemory's EXTERNAL_BUFFER_MARKER */
  c.args.base = c.args.fixed, c.argv.base = c.argv.fixed;
  c.list.base = c.list.fixed, c.list.alloc = 64, c.list.grow = INT32_MIN;
  char *a = c.argv.fixed, *s = c.args.fixed;
  for (int i = 0; i < argc; ++i) {
    size_t n = strlen(argv[i]);
    c.list.fixed[c.list.size++] = memcpy(a, argv[i], n + 1);
    a += n + 1;
    if (!i) c.argv0_size = (int)n + 1;
    memcpy(s, argv[i], n), s += n;
    *s++ = i + 1 < argc ? ' ' : 0;
  }
  const int context[2] = {0, 0}; /* CCommandContext: the first split-screen client, player slot 0 */
  run(g_cvar, handle, context, &c);
}

/* HLAE's startMovieWav: `startmovie <key> wav` has the game record its audio, frame by frame, to <key>.wav, and
   HLAE's file hooks open the take's audio.wav instead. Here the hooks are libc's, which the game's file code
   calls through this LD_PRELOAD library: opening the file, and its stat after, or the game drops the file. HLAE
   lets the game reopen it once after endmovie, to finish it, so the path stays until the next take. */
#define WAV_KEY "advancedfx-802bb089-972b-4841-bdf3-5108175ab59d"
static char g_wav[STREAMS_PATH + 32]; /* the take's audio.wav, once a take records audio */
static unsigned g_wav_take;           /* the take the game's movie is recording, 0 for none */

static const char* wav_path(const char* path) {
  size_t n = g_wav[0] && path ? strlen(path) : 0, k = strlen(WAV_KEY ".wav");
  return n >= k && !strcasecmp(path + n - k, WAV_KEY ".wav") ? g_wav : path;
}

#define WAV_OPEN(name)                                                                                              \
  int name(const char* path, int flags, ...) {                                                                       \
    static int (*real)(const char*, int, ...);                                                                        \
    if (!real) real = (int (*)(const char*, int, ...))dlsym(RTLD_NEXT, #name);                                         \
    unsigned mode = 0;                                                                                                \
    if ((flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE) { /* as glibc's __OPEN_NEEDS_MODE */                  \
      va_list ap;                                                                                                     \
      va_start(ap, flags), mode = va_arg(ap, unsigned), va_end(ap);                                                   \
    }                                                                                                                 \
    return real(wav_path(path), flags, mode);                                                                         \
  }
#define WAV_FOPEN(name)                                                                                             \
  FILE* name(const char* path, const char* how) {                                                                    \
    static FILE* (*real)(const char*, const char*);                                                                    \
    if (!real) real = (FILE * (*)(const char*, const char*)) dlsym(RTLD_NEXT, #name);                                  \
    return real(wav_path(path), how);                                                                                 \
  }
/* CS2's libraries call glibc's old stat ABI, which newer glibc keeps only under its first version. */
#define WAV_STAT(name, T)                                                                                           \
  int name(int ver, const char* path, T* st) {                                                                       \
    static int (*real)(int, const char*, T*);                                                                         \
    if (!real) real = (int (*)(int, const char*, T*))dlvsym(RTLD_NEXT, #name, "GLIBC_2.2.5");                          \
    return real(ver, wav_path(path), st);                                                                             \
  }
WAV_OPEN(open)
WAV_OPEN(open64)
WAV_FOPEN(fopen)
WAV_FOPEN(fopen64)
WAV_STAT(__xstat, struct stat)
WAV_STAT(__xstat64, struct stat64)

/* Starts and ends the game's movie with the takes that record audio, on the game thread. The movie steps the game
   at its own framerate, 30 unless told: it gets the take's, as host_framerate is only queued this frame. */
static void wav_sync(void) {
  pthread_mutex_lock(&oacam_streams.lock);
  unsigned take = oacam_streams.recording && oacam_streams.wav ? oacam_streams.take_id : 0;
  char path[sizeof g_wav], fps[32];
  snprintf(path, sizeof path, "%s/audio.wav", oacam_streams.take);
  snprintf(fps, sizeof fps, "%g", oacam_streams.fps);
  pthread_mutex_unlock(&oacam_streams.lock);
  if (take == g_wav_take) return;
  if (g_wav_take) dispatch(1, (const char*[]){"endmovie"});
  if (take) memcpy(g_wav, path, sizeof g_wav), dispatch(5, (const char*[]){"startmovie", WAV_KEY, "wav", "framerate", fps});
  g_wav_take = take;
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
  wav_sync();
  int (*is_playing_demo)(void*) = (*(int (***)(void*))engine)[0x150 / 8];
  return is_playing_demo(engine);
}

static int (*const g_hook)(unsigned char*) = on_setup_view; /* call [rax] reads the target from here */

/* A loaded library, by name or as the one holding addr: its load base, code and RELRO. */
struct find { const char* name; uintptr_t addr, base, lo, hi, rlo, rhi; };
static int find_lib(struct dl_phdr_info* info, size_t size, void* data) {
  (void)size;
  struct find *f = data, g = {f->name, f->addr, info->dlpi_addr, 0, 0, 0, 0};
  int holds = 0;
  for (int i = 0; i < info->dlpi_phnum; ++i) {
    const ElfW(Phdr)* ph = &info->dlpi_phdr[i];
    uintptr_t at = info->dlpi_addr + ph->p_vaddr;
    if (ph->p_type == PT_LOAD) holds |= f->addr - at < ph->p_memsz;
    if (ph->p_type == PT_LOAD && (ph->p_flags & PF_X)) g.lo = at, g.hi = at + ph->p_memsz;
    if (ph->p_type == PT_GNU_RELRO) g.rlo = at, g.rhi = at + ph->p_memsz;
  }
  if (f->name ? !info->dlpi_name || !strstr(info->dlpi_name, f->name) : !holds) return 0;
  *f = g;
  return 1;
}
/* name is "/libx.so". dlopen waits out a load in progress, so the library is relocated and its RELRO sealed. */
static struct find lib(const char* name) {
  struct find f = {.name = name};
  void* h = dlopen(name + 1, RTLD_NOW | RTLD_NOLOAD);
  if (h) dl_iterate_phdr(find_lib, &f), dlclose(h);
  return f;
}

/* The one place in [lo, hi) that matches the pattern ("48 8b ?? ..."), or NULL, logged, if none or several. */
static unsigned char* find_once(uintptr_t lo, uintptr_t hi, const char* pat, const char* what) {
  unsigned char b[128], any[128];
  size_t n = 0;
  for (const char* s = pat; *s && n < sizeof b; s += s[2] ? 3 : 2, ++n)
    any[n] = s[0] == '?', b[n] = any[n] ? 0 : (unsigned char)strtoul((char[]){s[0], s[1], 0}, NULL, 16);
  unsigned char* hit = NULL;
  int count = 0;
  for (unsigned char* p = (unsigned char*)lo; lo && p + n <= (unsigned char*)hi; ++p) {
    size_t i = 0;
    while (i < n && (any[i] || p[i] == b[i])) ++i;
    if (i == n) hit = p, ++count;
  }
  if (count != 1) fprintf(stderr, "oacam: %s found %d times\n", what, count);
  return count == 1 ? hit : NULL;
}

/* Writes over the game's code, which is mapped read and execute: only the pages the bytes are on, since a page
   after them may be another mapping's. */
static int patch_code(void* at, const void* code, size_t n) {
  uintptr_t page = (uintptr_t)at & ~(uintptr_t)4095, len = (uintptr_t)at + n - page;
  if (mprotect((void*)page, len, PROT_READ | PROT_WRITE | PROT_EXEC)) return 0;
  memcpy(at, code, n);
  mprotect((void*)page, len, PROT_READ | PROT_EXEC);
  return 1;
}

/* Sends fn's calls to hook: fn's first n bytes become movabs rax, hook; jmp rax (rax is free at a function's entry).
   The trampoline, which runs those bytes and then the rest of fn, goes in *orig before the jump does; a lea
   rax,[rip+d] at byte `lea` (-1: none) moves into it as a movabs. */
static int detour(unsigned char* fn, size_t n, const void* hook, int lea, void* orig) {
  static unsigned char* page;
  static size_t used;
  if (!page) page = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (page == MAP_FAILED || used + n + 20 > 4096) return 0;
  unsigned char *t = page + used, *w = t;
  for (size_t i = 0; i < n;) {
    if ((int)i == lea) {
      const unsigned char* to = fn + i + 7 + *(int32_t*)(fn + i + 3);
      *w++ = 0x48, *w++ = 0xb8, memcpy(w, &to, 8), w += 8, i += 7;
    } else {
      *w++ = fn[i++];
    }
  }
  const unsigned char* back = fn + n;
  memcpy(w, (const unsigned char[]){0xff, 0x25, 0, 0, 0, 0}, 6), memcpy(w + 6, &back, 8), w += 14; /* jmp [rip]; back */
  used = (size_t)(w - page);
  memcpy(orig, &t, sizeof t);
  unsigned char code[16] = {0x48, 0xb8, [10] = 0xff, 0xe0, 0x90, 0x90, 0x90, 0x90};
  memcpy(code + 2, &hook, 8);
  return patch_code(fn, code, n);
}

/* Points a vtable slot at hook. The loader made RELRO read-only up to its last page, which it left writable. */
static int set_slot(void** slot, const void* hook) {
  struct find f = {.addr = (uintptr_t)slot};
  dl_iterate_phdr(find_lib, &f);
  uintptr_t page = (uintptr_t)slot & ~(uintptr_t)4095;
  if (mprotect((void*)page, 4096, PROT_READ | PROT_WRITE)) return 0;
  memcpy(slot, &hook, sizeof hook);
  if (page < (f.rhi & ~(uintptr_t)4095)) mprotect((void*)page, 4096, PROT_READ);
  return 1;
}

/* Swaps the one vtable slot in the library's RELRO that holds fn for hook, fn going in *orig first. It reads
   RELRO word by word, padding included. */
__attribute__((no_sanitize_address)) static int swap_slot(const struct find* f, void* fn, const void* hook, void* orig, const char* what) {
  void** slot = NULL;
  int count = 0;
  for (void** p = (void**)((f->rlo + 7) & ~(uintptr_t)7); fn && f->rlo && (uintptr_t)(p + 1) <= f->rhi; ++p)
    if (*p == fn) slot = p, ++count;
  if (count != 1) return fprintf(stderr, "oacam: %s's vtable slot found %d times\n", what, count), 0;
  memcpy(orig, &fn, sizeof fn);
  return set_slot(slot, hook);
}

static int patch(void) {
  struct find f = lib("/libclient.so");
  if (!f.lo) return 0;
  unsigned char* hit = find_once(f.lo, f.hi, PATTERN, "SetUpView");
  if (!hit) return -1;
  /* Same register as the [r14+0x4a0] origin reads before it. */
  g_engine_slot = (void**)(hit + 7 + *(int32_t*)(hit + 3));
  unsigned char code[19] = {0x4c, 0x89, 0xf7, /* mov rdi, r14 (CViewSetup) */
                            0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, /* movabs rax, &g_hook */
                            0xff, 0x10, /* call [rax] */
                            0x0f, 0x1f, 0x40, 0x00}; /* nop */
  const void* target = &g_hook;
  memcpy(code + 5, &target, 8);
  if (!patch_code(hit, code, sizeof code)) return -1;
  fprintf(stderr, "oacam: patched SetUpView at libclient+0x%lx\n", (unsigned long)((uintptr_t)hit - f.base));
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

static void patch_glow(void) {
  struct find f = lib("/libclient.so");
  unsigned char* hit = find_once(f.lo, f.hi, GLOW_PATTERN, "The glow colour setter");
  if (!hit) return (void)fprintf(stderr, "oacam: x-ray keeps CS2's colours\n");
  g_glow_notify = (void*)(hit + 22 + *(int32_t*)(hit + 18));
  unsigned char code[12] = {0x48, 0xb8, [10] = 0xff, 0xe0}; /* movabs rax, on_set_glow; jmp rax: it replaces the setter */
  void (*hook)(unsigned char*, uint32_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t) = on_set_glow;
  memcpy(code + 2, &hook, 8);
  if (patch_code(hit, code, sizeof code))
    fprintf(stderr, "oacam: x-ray colours at libclient+0x%lx\n", (unsigned long)((uintptr_t)hit - f.base));
}

/* mirv_colors trails, as HLAE's DrawStuff hook. While spec_show_xray shows the grenade trails, a team's colour goes
   on the trail particle's control point 16 and HLAE's lifetime, width and alpha on point 3, every frame. Linux CS2
   makes the trail inside DrawStuff, so this colours the game's trail where HLAE makes its own. */
#define DRAW_STUFF "55 48 89 e5 41 57 41 56 41 55 41 54 53 48 81 ec ?? ?? ?? ?? 0f b6 9f 85 12 00 00 84 db 0f 84 ?? ?? ?? ?? 49 89 fe 40 84 f6 0f 84"
/* In DrawStuff: the trail's index is stored, GetParticleManager called, then its colour set (point 16). */
#define TRAIL_CP "e8 ?? ?? ?? ?? 41 89 86 ?? ?? ?? ?? e8 ?? ?? ?? ?? 66 0f ef c0 4c 89 e1 41 8b b6 ?? ?? ?? ?? 48 89 c7 0f b6 85 ?? ?? ?? ?? ba 10 00 00 00"
#define TEAM_NUM "41 8b 86 ?? ?? ?? ?? 45 31 ed 41 80 be ?? ?? ?? ?? 03 0f 84" /* cmp byte [r14+m_iTeamNum], 3 */
#define XRAY "48 8d 05 ?? ?? ?? ?? 41 89 dc 66 0f ef c0 48 8b 40 08 8b 70 58" /* spec_show_xray's value */
#define UPDATE_PARTICLE "55 48 89 e5 41 54 53 89 d3 48 83 ec 30 48 8b 11 c7 45 dc 00 00 80 3f f3 0f 10 49 08"
enum { CAN_TRAIL = 0x1285 }; /* m_bCanCreateGrenadeTrail, which DRAW_STUFF pins */
static uint32_t g_trail_at, g_team_at; /* m_nSnapshotTrajectoryEffectIndex and m_iTeamNum, from the code */
static unsigned char* g_xray;          /* spec_show_xray: its value is at +0x58 of the record at +8 */
static void (*g_draw_stuff)(unsigned char*, bool);
static void* (*g_particles)(void);
static bool (*g_update_particle)(void*, int, int, const float*, float); /* the float is a delay: 0 updates now */
static void on_draw_stuff(unsigned char* ent, bool arg) {
  g_draw_stuff(ent, arg);
  int t = ent[g_team_at] - 2, idx = *(int*)(ent + g_trail_at), use = t >= 0 && t < 2 && g_trails.use[t];
  float width = g_trail_width;
  if (t < 0 || t > 1 || (!use && width == 1) || idx == -1 || !ent[CAN_TRAIL]) return;
  const unsigned char* xray = *(unsigned char**)(g_xray + 8);
  void* mgr = xray && xray[0x58] ? g_particles() : NULL;
  if (!mgr) return;
  uint32_t c = g_trails.abgr[t];
  if (use) g_update_particle(mgr, idx, 16, (const float[]){c & 0xFF, c >> 8 & 0xFF, c >> 16 & 0xFF}, 0);
  g_update_particle(mgr, idx, 3, (const float[]){4, width, use ? (c >> 24) / 255.0f : 1}, 0);
}

/* mirv_colors smokes, as HLAE: a team's colour goes into m_vSmokeColor before ApplySmokeProps (C_SmokeGrenadeProjectile's
   vtable, slot 112) passes it on to the smoke. */
#define APPLY_SMOKE                                                                                                     \
  "55 48 89 e5 53 48 89 fb 48 83 ec 08 8b b7 e8 12 00 00 85 f6 75 ?? 80 bf ec 12 00 00 00 74 ?? 80 bb ?? ?? ?? ?? 00 " \
  "74 ?? 48 8b 5d f8 c9 c3 66 90 48 8d bb ?? ?? ?? ?? b8 00 01 00 00 66 89 83 ?? ?? ?? ?? 48 8b 83 00 13 00 00 48 89 "  \
  "83 ?? ?? ?? ?? 8b 83 08 13 00 00 89 83 ?? ?? ?? ?? 48 8b 83 f4 12 00 00"
enum { SMOKE_COLOR = 0x12f4 }; /* m_vSmokeColor, which APPLY_SMOKE pins */
static void (*g_apply_smoke)(unsigned char*);
static void on_apply_smoke(unsigned char* ent) {
  int t = ent[g_team_at] - 2;
  if (t >= 0 && t < 2 && g_smokes.use[t]) {
    uint32_t c = g_smokes.abgr[t];
    float* rgb = (float*)(ent + SMOKE_COLOR);
    rgb[0] = c & 0xFF, rgb[1] = c >> 8 & 0xFF, rgb[2] = c >> 16 & 0xFF;
  }
  g_apply_smoke(ent);
}

/* And HLAE zeroes each smoke's colour fade in the smoke shader's constants, which RenderSmokes (render context in
   rsi) fills between the context's Lock (slot 32) and Unlock (slot 33) at this size. The smoke count's and the
   fade's places in the buffer are HLAE's. */
#define RENDER_SMOKES "55 48 89 e5 41 57 41 56 41 55 41 54 53 4c 89 c3 48 81 ec ?? ?? ?? ?? 48 8d 05 ?? ?? ?? ?? 48 89 b5 ?? ?? ?? ?? 4c 89 8d ?? ?? ?? ?? 48 8b 40 08 80 78 58 00"
#define SMOKE_LOCK "be c0 09 00 00 48 8b 07 ff 90 00 01 00 00"
#define SMOKE_UNLOCK "ba c0 09 00 00 ?? ?? ?? ?? ?? ?? ff 90 08 01 00 00"
enum { SMOKE_CB_SIZE = 0x9c0, SMOKE_CB_COUNT = 0x9b0, SMOKE_CB_FADE = 0x508 };
typedef struct { void** vt; void* (*lock)(void*, uint32_t, void**); void (*unlock)(void*, void*, uint32_t); } render_vt;
static render_vt g_render_vts[4]; /* each render context class's Lock and Unlock, as they were */
static int g_render_nvt;
static pthread_mutex_t g_render_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread int g_smoke_pass; /* in RenderSmokes, with a smoke colour of ours */
static __thread void *g_smoke_handle, *g_smoke_data;
static void (*g_render_smokes)(void*, void*, void*, void*, void*, void*);

static const render_vt* render_vt_of(void* ctx) {
  int n = __atomic_load_n(&g_render_nvt, __ATOMIC_ACQUIRE);
  for (int i = 0; i < n; ++i)
    if (g_render_vts[i].vt == *(void***)ctx) return &g_render_vts[i];
  return NULL; /* not reached: only the vtables listed lead here */
}
static void* on_lock(void* ctx, uint32_t size, void** out) {
  void* h = render_vt_of(ctx)->lock(ctx, size, out);
  if (g_smoke_pass && size == SMOKE_CB_SIZE && h && out && *out) g_smoke_handle = h, g_smoke_data = *out;
  return h;
}
static void on_unlock(void* ctx, void* h, uint32_t size) {
  if (g_smoke_pass && size == SMOKE_CB_SIZE && h && h == g_smoke_handle) {
    unsigned char* cb = g_smoke_data;
    int n = *(int*)(cb + SMOKE_CB_COUNT);
    for (int i = 0; i < (n < 0 || n > 16 ? 0 : n); ++i) *(float*)(cb + SMOKE_CB_FADE + 16 * i) = 0;
    g_smoke_handle = NULL;
  }
  render_vt_of(ctx)->unlock(ctx, h, size);
}
static void on_render_smokes(void* a, void* ctx, void* c, void* d, void* e, void* f) {
  if (!g_smokes.use[0] && !g_smokes.use[1]) {
    g_render_smokes(a, ctx, c, d, e, f);
    return;
  }
  if (ctx && !render_vt_of(ctx)) { /* a context class not seen yet: hook its Lock and Unlock */
    pthread_mutex_lock(&g_render_lock);
    void** vt = *(void***)ctx;
    if (!render_vt_of(ctx) && g_render_nvt < 4) {
      render_vt* r = &g_render_vts[g_render_nvt];
      r->vt = vt, memcpy(&r->lock, &vt[32], sizeof r->lock), memcpy(&r->unlock, &vt[33], sizeof r->unlock);
      __atomic_store_n(&g_render_nvt, g_render_nvt + 1, __ATOMIC_RELEASE);
      set_slot(&vt[32], (const void*)on_lock), set_slot(&vt[33], (const void*)on_unlock);
    }
    pthread_mutex_unlock(&g_render_lock);
  }
  g_smoke_handle = NULL, g_smoke_pass = 1;
  g_render_smokes(a, ctx, c, d, e, f);
  g_smoke_pass = 0;
}

static void hook_colors(void) {
  struct find f = lib("/libclient.so");
  unsigned char* draw = find_once(f.lo, f.hi, DRAW_STUFF, "DrawStuff");
  unsigned char* cp = find_once(f.lo, f.hi, TRAIL_CP, "The trail's colour");
  unsigned char* team = find_once(f.lo, f.hi, TEAM_NUM, "m_iTeamNum");
  unsigned char* xray = find_once(f.lo, f.hi, XRAY, "spec_show_xray");
  unsigned char* update = find_once(f.lo, f.hi, UPDATE_PARTICLE, "UpdateParticle");
  unsigned char* smoke = find_once(f.lo, f.hi, APPLY_SMOKE, "ApplySmokeProps");
  unsigned char* render = find_once(f.lo, f.hi, RENDER_SMOKES, "RenderSmokes");
  if (team) g_team_at = *(uint32_t*)(team + 13);
  int trails = 0, smokes = 0, fade = 0;
  if (draw && cp && team && xray && update) {
    g_trail_at = *(uint32_t*)(cp + 8);
    g_particles = (void* (*)(void))(cp + 17 + *(int32_t*)(cp + 13));
    g_xray = xray + 7 + *(int32_t*)(xray + 3);
    g_update_particle = (bool (*)(void*, int, int, const float*, float))update;
    trails = detour(draw, 12, (const void*)on_draw_stuff, -1, &g_draw_stuff);
  }
  if (team && smoke) smokes = swap_slot(&f, smoke, (const void*)on_apply_smoke, &g_apply_smoke, "ApplySmokeProps");
  uintptr_t in = (uintptr_t)render;
  if (smokes && render && find_once(in, in + 0x4000, SMOKE_LOCK, "The smokes' Lock") && find_once(in, in + 0x4000, SMOKE_UNLOCK, "The smokes' Unlock"))
    fade = detour(render, 12, (const void*)on_render_smokes, -1, &g_render_smokes);
  fprintf(stderr, "oacam: mirv_colors trails %s, smokes %s\n", trails ? "on" : "off", !smokes ? "off" : fade ? "on" : "on without the fade");
}

/* mirv_colors teamid, as HLAE: while panorama loads hudreticle.xml, the wash colours parsed from the team colours,
   and their clones, are the overhead team ids'. Parse and Clone are CStylePropertyWashColor's slots 7 and 2. */
#define LOAD_LAYOUT "55 48 8d 05 ?? ?? ?? ?? 48 89 e5 41 57 41 56 41 55 49 89 f5 41 54 48 8d 35 ?? ?? ?? ?? 41 89 d4 53 48 89 fb 41 83 f4 01 48 8d 3d"
#define WASH_CLONE                                                                                                    \
  "0f b6 46 08 38 47 08 75 ?? 55 48 89 e5 41 54 49 89 fc 53 80 7f 09 00 48 89 f3 74 ?? c6 46 09 01 48 8b 03 48 89 df " \
  "ff 50 48 84 c0 75 ?? 41 8b 44 24 0c 89 43 0c 41 0f b6 44 24 10 88 43 10"
#define WASH_PARSE "55 48 89 d6 48 89 e5 41 54 49 89 d4 53 48 89 fb 48 8d 3d ?? ?? ?? ?? e8 ?? ?? ?? ?? 85 c0 75 ?? c7 43 0c 00 00 00 00 c6 43 10 01"
enum { WASH_COLOR = 0x0c, WASH_MAX = 256 }; /* the colour, which WASH_CLONE pins */
static unsigned char* g_wash[2][WASH_MAX];
static int g_nwash[2], g_in_reticle;
static int (*g_load_layout)(void*, const char*, uint8_t);
static bool (*g_wash_parse)(void*, uint8_t, const char*);
static void (*g_wash_clone)(void*, void*);

static int wash_has(int t, const void* p) {
  for (int i = 0; i < g_nwash[t]; ++i)
    if (g_wash[t][i] == p) return 1;
  return 0;
}
static void wash_add(int t, void* p) {
  if (!wash_has(t, p) && g_nwash[t] < WASH_MAX) g_wash[t][g_nwash[t]++] = p;
}
static void teamid_apply(void) {
  for (int t = 0; t < 2; ++t)
    for (int i = 0; i < g_nwash[t]; ++i) *(uint32_t*)(g_wash[t][i] + WASH_COLOR) = g_teamid.use[t] ? g_teamid.abgr[t] : TEAMID_DEFAULT[t];
}
static int on_load_layout(void* self, const char* path, uint8_t flag) {
  size_t n = path ? strlen(path) : 0;
  if (n < 14 || strcmp(path + n - 14, "hudreticle.xml")) return g_load_layout(self, path, flag);
  g_nwash[0] = g_nwash[1] = 0, g_in_reticle = 1;
  int r = g_load_layout(self, path, flag);
  g_in_reticle = 0;
  if (g_teamid.use[0] || g_teamid.use[1]) teamid_apply(); /* colours set before the HUD loaded */
  return r;
}
static bool on_wash_parse(void* self, uint8_t a, const char* value) {
  bool r = g_wash_parse(self, a, value);
  if (g_in_reticle && value && !strcmp(value, "#eabe54")) wash_add(0, self);
  if (g_in_reticle && value && !strcmp(value, "rgb(150, 200, 250)")) wash_add(1, self);
  return r;
}
static void on_wash_clone(void* self, void* target) {
  g_wash_clone(self, target);
  for (int t = 0; t < 2 && g_in_reticle; ++t)
    if (wash_has(t, self)) wash_add(t, target);
}

/* Returns 0 until libpanorama is loaded. */
static int hook_panorama(void) {
  struct find f = lib("/libpanorama.so");
  if (!f.lo) return 0;
  unsigned char* load = find_once(f.lo, f.hi, LOAD_LAYOUT, "CLayoutFile::LoadFromFile");
  unsigned char* parse = find_once(f.lo, f.hi, WASH_PARSE, "The wash colour's Parse");
  unsigned char* clone = find_once(f.lo, f.hi, WASH_CLONE, "The wash colour's Clone");
  int on = load && swap_slot(&f, parse, (const void*)on_wash_parse, &g_wash_parse, "Parse") &&
           swap_slot(&f, clone, (const void*)on_wash_clone, &g_wash_clone, "Clone") &&
           detour(load, 13, (const void*)on_load_layout, 1, &g_load_layout);
  fprintf(stderr, "oacam: mirv_colors teamid %s\n", on ? "on" : "off");
  return 1;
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
  /* libclient.so is dlopen'ed late; wait up to 2 minutes. libpanorama is hooked as soon as it is there, before
     the HUD loads hudreticle.xml. */
  int client = 0, panorama = 0;
  for (int i = 0; i < 600 && !(client && panorama); ++i) {
    if (!panorama) panorama = hook_panorama();
    if (!client && (client = patch()) > 0) find_globals(), patch_glow(), hook_input(), hook_colors();
    if (!(client && panorama)) usleep(200000);
  }
  if (!client) fprintf(stderr, "oacam: libclient.so never loaded\n");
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
