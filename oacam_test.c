/* cc -std=c11 -Wall -Wextra -o oacam_test oacam_test.c -lpthread -lm -ldl && ./oacam_test
   The library only switches on inside cs2, so a test can include it and send it commands. */
#include "oacam.c"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>

static const char* h(const char* line) {
  static char out[8192];
  handle(line, out, sizeof out);
  return out;
}

/* The game's SDL event filter, after ours, and the game console's Msg. */
static int g_passed;
static bool game_filter(void* data, sdl_event* e) {
  (void)data, (void)e;
  return ++g_passed, true;
}
static char g_said[8192];
static void say(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  size_t n = strlen(g_said);
  vsnprintf(g_said + n, sizeof g_said - n, fmt, ap);
  va_end(ap);
}

static int near(float a, double b) { return fabs(a - b) < 1e-3; }

/* SDL's relative mouse mode, for one window. */
static int g_window, g_sets;
static bool g_relative;
static void* fake_focus(void) { return &g_window; }
static bool fake_relative(void* w) { return (void)w, g_relative; }
static bool fake_set_relative(void* w, bool on) { return (void)w, ++g_sets, g_relative = on, true; }

/* The game's side of the colour hooks. */
static int g_updates;
static int g_pt[4];
static float g_cpv[4][3];
static bool fake_update(void* mgr, int idx, int cp, const float* v, float delay) {
  assert(mgr == (void*)g_pt && idx == 7 && delay == 0 && g_updates < 4);
  g_pt[g_updates] = cp, memcpy(g_cpv[g_updates++], v, sizeof g_cpv[0]);
  return true;
}
static void fake_draw(unsigned char* ent, bool b) {
  (void)b;
  *(int*)(ent + g_trail_at) = 7; /* the game makes the trail */
}
static void* fake_particles(void) { return g_pt; }
static int g_smoke_applied;
static void fake_apply_smoke(unsigned char* ent) { (void)ent, ++g_smoke_applied; }
static unsigned char g_cb[SMOKE_CB_SIZE];
static int g_unlocked;
static void* fake_lock(void* ctx, uint32_t size, void** out) { return (void)ctx, *out = g_cb, (void*)(uintptr_t)size; }
static void fake_unlock(void* ctx, void* h, uint32_t size) { (void)ctx, (void)h, (void)size, ++g_unlocked; }
static void* g_fake_vt[34];
static void fake_render_smokes(void* a, void* ctx, void* c, void* d, void* e, void* f) {
  (void)a, (void)c, (void)d, (void)e, (void)f;
  void** vt = *(void***)ctx;
  void* out;
  void* h = ((void* (*)(void*, uint32_t, void**))vt[32])(ctx, SMOKE_CB_SIZE, &out);
  *(int*)(g_cb + SMOKE_CB_COUNT) = 2;
  for (int i = 0; i < 3; ++i) *(float*)(g_cb + SMOKE_CB_FADE + 16 * i) = 0.5f;
  ((void (*)(void*, void*, uint32_t))vt[33])(ctx, h, SMOKE_CB_SIZE);
}
static unsigned char g_washes[4][0x18];
static bool fake_parse(void* self, uint8_t a, const char* v) {
  (void)a;
  *(uint32_t*)((unsigned char*)self + WASH_COLOR) = strcmp(v, "#eabe54") ? 0xFFFAC896u : 0xFF54BEEAu;
  return true;
}
static void fake_clone(void* self, void* target) { memcpy((unsigned char*)target + WASH_COLOR, (unsigned char*)self + WASH_COLOR, 4); }
static int fake_load(void* self, const char* path, uint8_t f) { /* panorama, through our Parse and Clone hooks */
  (void)self, (void)f;
  if (strstr(path, "hudreticle")) {
    on_wash_parse(g_washes[0], 0, "#eabe54"), on_wash_parse(g_washes[1], 0, "rgb(150, 200, 250)");
    on_wash_clone(g_washes[1], g_washes[2]);
  } else {
    on_wash_parse(g_washes[3], 0, "#eabe54");
  }
  return 1;
}
static uint32_t wash(int i) { return *(uint32_t*)(g_washes[i] + WASH_COLOR); }
/* ICvar's FindCommand and DispatchConCommand; the dispatch reads the CCommand at the engine's offsets. */
static char g_ran[256];
static uint64_t fake_find(void* self, const char* name, bool dev) {
  (void)self;
  assert(!dev); /* startmovie and endmovie are development commands */
  return !strcmp(name, "startmovie") ? 0x7 : !strcmp(name, "endmovie") ? 0x8 : 0xFFFF;
}
static void fake_dispatch(void* self, uint64_t handle, const int* context, const ccommand* c) {
  (void)self;
  int argc = *(const int*)((const char*)c + 0x438);
  char* const* argv = *(char* const* const*)((const char*)c + 0x440);
  size_t n = strlen(g_ran);
  snprintf(g_ran + n, sizeof g_ran - n, "%u %d %d [%s]", (unsigned)handle, context[0], argc, c->args.fixed);
  for (int i = 0; i < argc; ++i) n = strlen(g_ran), snprintf(g_ran + n, sizeof g_ran - n, " %s", argv[i]);
  strcat(g_ran, ";");
}
static void* (*g_fake_orig)(void);
static void* fake_hook(void) { return (unsigned char*)g_fake_orig() + 1; }

int main(void) {
  /* mirv_input position|angles take three values; `*` keeps one. */
  double x = 1, y = 2, z = 3;
  double* const v[3] = {&x, &y, &z};
  assert(con_three(" 10 * -5.5", v) && x == 10 && y == 2 && z == -5.5);
  assert(!con_three(" 7 8", v) && x == 10); /* too few: nothing changes */
  assert(!con_three(" 7 8 9 10", v) && x == 10);

  /* mirv_colors: a name or <r> <g> <b> <a>, packed a,b,g,r. */
  uint32_t c = 0;
  assert(con_color(" Cyan", 4, &c) && c == 0xFFFFFF00u);
  assert(con_color(" 224 175 86 128", 4, &c) && c == 0x8056AFE0u);
  assert(con_color(" 256 0 0 255", 4, &c) && c == 0xFF000000u); /* (uint8_t)atoi, as HLAE */
  assert(!con_color(" pink", 4, &c) && !con_color(" 1 2 3", 4, &c) && !con_color(" default", 4, &c));
  assert(con_color(" 1 2 3", 3, &c) && c == 0xFF030201u && !con_color(" 1 2 3 4", 3, &c)); /* smokes: <r> <g> <b> */

  /* HLAE's names reach the same handlers as the old ones. */
  g_in.last = (campath_view){10, 20, 30, 5, 90, 7, 75};
  assert(strstr(h("mirv_campath print"), "campath 0 keys") && strstr(h("campath print"), "campath 0 keys"));
  h("mirv_cmd addAtTick 100 echo hi");
  assert(strstr(h("cmd print"), "echo hi") && strstr(h("mirv_cmd print"), "echo hi"));
  assert(!h("mirv_cmdx print")[0]); /* a name is a whole word */

  /* mirv_input camera starts from the view on screen, roll included; position, angles and fov move it. The frame
     writes the view into the CViewSetup the game passed, whose size is 16:9 here. */
  _Alignas(8) unsigned char setup[0x500] = {0};
  float *o = (float*)(setup + OFF_ORIGIN), *r = (float*)(setup + OFF_ANGLES), *fov = (float*)(setup + OFF_FOV);
  *(int*)(setup + OFF_WIDTH) = 1920, *(int*)(setup + OFF_HEIGHT) = 1080, *fov = 90;
  assert(!h("mirv_input camera")[0] && g_in.on && g_mode == 0);
  assert(view_frame(setup, 0, 0) && o[0] == 10 && r[0] == 5 && r[1] == 90 && r[2] == 7 && *fov == 75);
  h("mirv_input position 1 * 3");
  h("mirv_input angles * 45 -10");
  h("mirv_input fov 60");
  view_frame(setup, 0, 0);
  assert(o[0] == 1 && o[1] == 20 && o[2] == 3 && r[0] == 5 && r[1] == 45 && r[2] == -10 && *fov == 60);
  /* fov real sets the fov that shows 90 across 16:9 (the old liboacam only printed the usage). */
  assert(!h("mirv_input fov real 90")[0]);
  view_frame(setup, 0, 0);
  assert(near(*fov, 73.7398) && strstr(h("mirv_input fov"), "Current value: 73.73"));
  /* HLAE's replies, over UDP and in the console, a Msg per line. */
  assert(!strncmp(h("mirv_input"), "Usage:\nmirv_input camera - Enable camera input mode", 51));
  assert(!strcmp(h("mirv_input cfg msens"), "Value: 0.100000\n") && !h("mirv_input mem store here")[0]);
  assert(strstr(h("mirv_input mem print"), "\nhere: 1.000000 20.000000 3.000000 | 45.000000 5.000000 -10.000000 | 73.739"));
  char args[1024] = "mirv_input cfg offsetMode";
  g_msg = say;
  console_line(args, "mirv_input");
  assert(!strcmp(g_said, "Value: last\n"));
  g_msg = NULL;

  /* SDL's events: the camera's keys and mouse stop at our filter, the rest go on to the game's filter. */
  g_sdl_next = game_filter;
  sdl_event e = {.key = {.type = EV_KEY_DOWN, .scancode = IN_SC_W, .key = 'w'}};
  assert(!on_sdl_event(NULL, &e) && g_in.held[0] == 320 && g_passed == 0);
  e.key.scancode = 20, e.key.key = 'q';
  assert(on_sdl_event(NULL, &e) && g_passed == 1);
  view_frame(setup, 0.5, 0); /* yaw 45, pitch 5: forward 160 units */
  assert(near(o[0], 1 + 160 * cos(5 * CP_RAD) * cos(45 * CP_RAD)) && near(o[2], 3 - 160 * sin(5 * CP_RAD)));
  e = (sdl_event){.type = EV_TEXT_INPUT};
  assert(!on_sdl_event(NULL, &e) && g_passed == 1);
  e = (sdl_event){.motion = {.type = EV_MOUSE_MOTION, .xrel = 10, .yrel = -5}};
  assert(!on_sdl_event(NULL, &e) && g_in.mouse[IN_YAW] == -180 && g_in.mouse[IN_PITCH] == -90);
  view_frame(setup, 0.01, 0);
  assert(near(r[1], 45 - 1.8) && near(r[0], 5 - 0.9) && g_in.mouse[IN_YAW] == 0);
  e = (sdl_event){.button = {.type = EV_BUTTON_DOWN, .button = 1, .down = true}};
  assert(on_sdl_event(NULL, &e) && g_in.lbutton && g_passed == 2); /* the game's, without mouseMoveSupport */
  e = (sdl_event){.button = {.type = EV_BUTTON_UP, .button = 1}};
  on_sdl_event(NULL, &e);
  e = (sdl_event){.wheel = {.type = EV_WHEEL, .y = 1}};
  assert(on_sdl_event(NULL, &e) && g_passed == 4);
  /* Losing focus stops the held key; the console open, the camera lets go of the mouse. */
  e = (sdl_event){.type = EV_FOCUS_LOST};
  assert(on_sdl_event(NULL, &e) && !g_in.focus && g_in.held[0] == 0 && !view_frame(setup, 0, 0));
  e.type = EV_FOCUS_GAINED;
  on_sdl_event(NULL, &e);
  assert(view_frame(setup, 0, 0) && !view_frame(setup, 0, 1) && view_frame(setup, 0, 0));
  /* No frame for a while, as out of the map: the game has the keys. */
  g_frame_at -= 1;
  e = (sdl_event){.key = {.type = EV_KEY_DOWN, .scancode = IN_SC_W, .key = 'w'}};
  assert(on_sdl_event(NULL, &e) && g_in.held[0] == 0);
  e.type = EV_KEY_UP;
  assert(on_sdl_event(NULL, &e) && view_frame(setup, 0, 0));
  e = (sdl_event){.key = {.type = EV_KEY_DOWN, .scancode = IN_SC_ESCAPE}};
  assert(!on_sdl_event(NULL, &e));
  e.type = EV_KEY_UP;
  assert(!on_sdl_event(NULL, &e) && !g_in.on && !view_frame(setup, 0, 0));
  g_sdl_next = NULL;

  /* fly is the same camera with constant rates on top; cam, path and off end it. */
  h("fly 100 0 0 0 10");
  assert(g_in.on && g_mode == 0 && g_in.rate[IN_FORWARD] == 100 && g_in.rate[IN_YAW] == 10);
  float yaw = r[1];
  view_frame(setup, 0.1, 0);
  assert(near(r[1], yaw + 1));
  h("fly"); /* no rates: the same camera and rates go on */
  assert(g_in.on && g_in.rate[IN_FORWARD] == 100);
  h("cam 1 2 3 4 5 6");
  assert(g_mode == 1 && !g_in.on && g_in.rate[IN_FORWARD] == 0);
  view_frame(setup, 0.1, 0);
  assert(o[0] == 1 && r[0] == 4 && r[1] == 5 && r[2] == 0 && *fov == 6);
  h("mirv_input camera"); /* from cam's view */
  assert(g_mode == 0 && g_in.on && view_frame(setup, 0.1, 0) && o[0] == 1 && *fov == 6);
  h("path 1 0 0 0 0 0 90 10 0 0 0 0 90");
  assert(g_mode == 2 && !g_in.on);
  h("fly 1 2 3 4 5");
  assert(g_mode == 0 && g_in.on && g_in.rate[IN_LEFT] == -2);
  h("off");
  assert(g_mode == 0 && !g_in.on && g_in.rate[IN_LEFT] == 0);
  h("cam 1 2 3 4 5 6");
  h("mirv_input end"); /* HLAE's end is off */
  assert(g_mode == 0);

  /* The camera holds the mouse only if the game had let it go, and lets go of only what it took. */
  g_sdl_focus = fake_focus, g_sdl_relative = fake_relative, g_sdl_set_relative = fake_set_relative;
  sdl_mouse(1), sdl_mouse(1);
  assert(g_relative && g_sets == 1);
  sdl_mouse(0);
  assert(!g_relative && g_sets == 2);
  g_relative = 1; /* the game's own */
  sdl_mouse(1), sdl_mouse(0);
  assert(g_relative && g_sets == 2);
  g_sdl_set_relative = NULL;

  /* mirv_colors glow sets one team; HLAE lifts 0 channels to 1. */
  h("glow off");
  h("mirv_colors glow t red");
  assert(g_glow_t == 0xFF0101FFu && g_glow_on);
  h("mirv_colors glow ct 0 10 20 0");
  assert(g_glow_ct == 0x01140A01u && strstr(h("mirv_colors glow ct"), "Current value: 1 10 20 1"));
  h("mirv_colors glow t default");
  assert(g_glow_t == GLOW_T_DEFAULT && strstr(h("mirv_colors glow t"), "Current value: default"));

  /* The hook: a colour with alpha replaces the game's; the old RRGGBB form keeps the game's alpha. */
  unsigned char prop[0x48] = {0};
  h("mirv_colors glow t 1 2 3 4");
  on_set_glow(prop, 0x77000000u | GLOW_T_DEFAULT, 0, 0, 0, 0);
  assert(*(uint32_t*)(prop + 0x40) == 0x04030201u);
  h("glow 000000 4854c0");
  on_set_glow(prop, 0x55000000u | GLOW_T_DEFAULT, 0, 0, 0, 0);
  assert(*(uint32_t*)(prop + 0x40) == 0x55000000u); /* black stays black */
  on_set_glow(prop, 0x55000000u | GLOW_CT_DEFAULT, 0, 0, 0, 0);
  assert(*(uint32_t*)(prop + 0x40) == 0x55C05448u);
  h("glow off");
  on_set_glow(prop, 0x55000000u | GLOW_T_DEFAULT, 0, 0, 0, 0);
  assert(*(uint32_t*)(prop + 0x40) == (0x55000000u | GLOW_T_DEFAULT));

  /* The console: each command's callback object carries its name, and the engine hands it the line in a
     1024-byte buffer. */
  for (size_t i = 0; i < sizeof g_console_cmds / sizeof *g_console_cmds; ++i)
    assert(g_console_cmds[i].callback == &g_console_cbs[i] && !strcmp(g_console_cbs[i].name, g_console_cmds[i].name));
  strcpy(args, "mirv_input camera \n");
  ((void (*)(console_cb*, void*, const char*))g_console_vtable[0])(&g_console_cbs[2], NULL, args);
  assert(g_in.on && g_mode == 0);

  /* UDP: `echo ... | nc -u` ends the line with a newline. */
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  socklen_t alen = sizeof a;
  int me = socket(AF_INET, SOCK_DGRAM, 0);
  g_sock = socket(AF_INET, SOCK_DGRAM, 0);
  assert(!bind(g_sock, (struct sockaddr*)&a, sizeof a) && !getsockname(g_sock, (struct sockaddr*)&a, &alen));
  assert(sendto(me, "cmd clear\n", 10, 0, (struct sockaddr*)&a, sizeof a) == 10);
  struct pollfd ready = {g_sock, POLLIN, 0};
  assert(poll(&ready, 1, 1000) == 1); /* loopback can take a moment */
  poll_commands();
  char reply[16] = "";
  assert(recv(me, reply, sizeof reply - 1, 0) == 2 && !strcmp(reply, "ok"));

  /* mirv_colors' replies, in HLAE's words. */
  assert(strstr(h("mirv_colors"), "mirv_colors glow [...] - Control glow colors.\n") &&
         strstr(h("mirv_colors"), "mirv_colors teamid [...] - Control team id overhead colors.\n"));
  assert(strstr(h("mirv_colors smokes"), "color in RGB format") && !strstr(h("mirv_colors smokes"), "width"));
  assert(strstr(h("mirv_colors trails"), "trails width <f>") && strstr(h("mirv_colors trails x"), "RGBA format"));
  assert(strstr(h("mirv_colors trails width"), "Current value: 1.0") && strstr(h("mirv_colors trails t"), "Current value: default"));

  /* trails: with spec_show_xray on, a team's colour goes on point 16 and HLAE's lifetime, width and alpha on 3. */
  static unsigned char ent[0x1400], xray_rec[0x60];
  unsigned char* xray_ref[2] = {NULL, xray_rec};
  g_team_at = 0x557, g_trail_at = 0x1288, g_xray = (unsigned char*)xray_ref;
  g_draw_stuff = fake_draw, g_particles = fake_particles, g_update_particle = fake_update;
  ent[0x557] = 3, ent[CAN_TRAIL] = 1, *(int*)(ent + g_trail_at) = -1;
  on_draw_stuff(ent, 0);
  assert(g_updates == 0); /* no colour and the default width: the game's trail */
  h("mirv_colors trails ct 0 255 0 128");
  assert(strstr(h("mirv_colors trails ct"), "Current value: 0 255 0 128"));
  on_draw_stuff(ent, 0);
  assert(g_updates == 0); /* x-ray off */
  xray_rec[0x58] = 1;
  on_draw_stuff(ent, 0);
  assert(g_updates == 2 && g_pt[0] == 16 && g_cpv[0][1] == 255 && g_cpv[0][0] == 0 && g_pt[1] == 3);
  assert(g_cpv[1][0] == 4 && g_cpv[1][1] == 1 && near(g_cpv[1][2], 128 / 255.0));
  h("mirv_colors trails width 2.5");
  ent[0x557] = 2, g_updates = 0;
  on_draw_stuff(ent, 0);
  assert(g_updates == 1 && g_pt[0] == 3 && g_cpv[0][1] == 2.5f && g_cpv[0][2] == 1); /* T keeps its colour */
  h("mirv_colors trails ct default");
  h("mirv_colors trails width 1");
  ent[0x557] = 3, g_updates = 0;
  on_draw_stuff(ent, 0);
  assert(g_updates == 0);

  /* smokes: the team's colour goes into m_vSmokeColor, 0-255 floats, before the game's ApplySmokeProps. */
  g_apply_smoke = fake_apply_smoke;
  float* smoke = (float*)(ent + SMOKE_COLOR);
  smoke[0] = 9;
  on_apply_smoke(ent);
  assert(g_smoke_applied == 1 && smoke[0] == 9);
  h("mirv_colors smokes ct 10 20 30");
  assert(strstr(h("mirv_colors smokes ct"), "Current value: 10 20 30\n"));
  on_apply_smoke(ent);
  assert(g_smoke_applied == 2 && smoke[0] == 10 && smoke[1] == 20 && smoke[2] == 30);
  /* and each smoke's fade, between the render context's Lock and Unlock, which hook themselves in on first use */
  void* ctx[1] = {g_fake_vt};
  g_fake_vt[32] = (void*)fake_lock, g_fake_vt[33] = (void*)fake_unlock;
  g_render_smokes = fake_render_smokes;
  h("mirv_colors smokes ct default");
  on_render_smokes(NULL, ctx, NULL, NULL, NULL, NULL);
  assert(g_fake_vt[32] == (void*)fake_lock && *(float*)(g_cb + SMOKE_CB_FADE) == 0.5f && g_unlocked == 1);
  h("mirv_colors smokes t blue");
  on_render_smokes(NULL, ctx, NULL, NULL, NULL, NULL);
  assert(g_fake_vt[32] == (void*)on_lock && g_fake_vt[33] == (void*)on_unlock && g_render_nvt == 1 && g_unlocked == 2);
  assert(*(float*)(g_cb + SMOKE_CB_FADE) == 0 && *(float*)(g_cb + SMOKE_CB_FADE + 16) == 0 && *(float*)(g_cb + SMOKE_CB_FADE + 32) == 0.5f);
  assert(!g_smoke_pass && on_lock(ctx, SMOKE_CB_SIZE, (void*[1]){0}) && !g_smoke_handle); /* outside RenderSmokes */

  /* teamid: the wash colours hudreticle.xml parses from the team colours, and their clones, take the team's colour,
     also when it was set before the HUD loaded. */
  g_load_layout = fake_load, g_wash_parse = fake_parse, g_wash_clone = fake_clone;
  h("mirv_colors teamid t 255 0 0 255");
  on_load_layout(NULL, "panorama/layout/hud/hudreticle.xml", 0);
  assert(g_nwash[0] == 1 && g_nwash[1] == 2 && wash(0) == 0xFF0000FFu && wash(1) == 0xFFFAC896u && wash(2) == 0xFFFAC896u);
  h("mirv_colors teamid ct cyan");
  assert(wash(1) == 0xFFFFFF00u && wash(2) == 0xFFFFFF00u && wash(0) == 0xFF0000FFu);
  on_load_layout(NULL, "panorama/layout/hud/hudscoreboard.xml", 0);
  assert(g_nwash[0] == 1 && wash(3) == 0xFF54BEEAu); /* other layouts keep theirs */
  h("mirv_colors teamid t default");
  assert(wash(0) == 0xFF54BEEAu && strstr(h("mirv_colors teamid t"), "Current value: default"));

  /* mirv_streams: starting and ending a take queues host_framerate for the game thread, after any exec. */
  char rec[] = "/tmp/oacam_testXXXXXX", line[64];
  assert(mkdtemp(rec));
  snprintf(line, sizeof line, "mirv_streams record name %s", rec);
  g_exec[0] = 0;
  h(line), h("mirv_streams record fps 30"), h("exec spec_mode 2");
  assert(strstr(h("mirv_streams record start"), "/take0000") && !strcmp(g_exec, "spec_mode 2;host_framerate 30"));
  h("mirv_streams record end");
  assert(!strcmp(g_exec, "spec_mode 2;host_framerate 30;host_framerate 0") && !oacam_streams.recording);

  /* startMovieWav: the take's start and end run startmovie and endmovie through ICvar, and the game's <key>.wav
     opens and stats as the take's audio.wav, also when the game reopens it after endmovie. */
  static void* cvar_vt[21];
  void* cvar[1] = {cvar_vt};
  cvar_vt[17] = (void*)fake_find, cvar_vt[20] = (void*)fake_dispatch, g_cvar = cvar;
  const char* key_wav = "/game/csgo/movie/2026_12_15_15_57_20/" WAV_KEY ".wav";
  wav_sync();
  assert(!g_ran[0] && wav_path(key_wav) == key_wav);
  h("mirv_streams record start");
  wav_sync(), wav_sync();
  assert(!strcmp(g_ran, "7 0 5 [startmovie " WAV_KEY " wav framerate 30] startmovie " WAV_KEY " wav framerate 30;"));
  char take_wav[128];
  snprintf(take_wav, sizeof take_wav, "%s/take0001/audio.wav", rec);
  assert(!strcmp(wav_path(key_wav), take_wav));
  FILE* wav = fopen(key_wav, "w+b");
  struct stat64 st;
  assert(wav && fputs("RIFF", wav) >= 0 && !fclose(wav) && !__xstat64(1, key_wav, &st) && st.st_size == 4); /* CS2's stat */
  h("mirv_streams record end");
  g_ran[0] = 0, wav_sync();
  assert(!strcmp(g_ran, "8 0 1 [endmovie] endmovie;"));
  int fd = open(key_wav, O_RDWR);
  assert(fd >= 0 && write(fd, "riff", 4) == 4 && !close(fd));
  assert((wav = fopen(take_wav, "rb")) && fgetc(wav) == 'r' && !fclose(wav));
  h("mirv_streams record startMovieWav 0"), h("mirv_streams record start");
  g_ran[0] = 0, wav_sync();
  assert(!g_ran[0]);
  h("mirv_streams record end");
  g_cvar = NULL;
  snprintf(line, sizeof line, "rm -r %s", rec);
  assert(!system(line));
  g_exec[0] = 0;

  /* detour: a prologue with a rip-relative lea, as LoadFromFile's, runs in the trampoline and goes on in place. */
  unsigned char* fn = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  memcpy(fn, (const unsigned char[]){0x55, 0x48, 0x8d, 0x05, 0x00, 0x01, 0x00, 0x00, /* push rbp; lea rax,[rip+0x100] */
                                     0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x5f, 0x5d, 0xc3}, /* mov rbp,rsp; push r15; pop r15; pop rbp; ret */
         17);
  void* (*f)(void) = (void* (*)(void))fn;
  assert(f() == fn + 0x108);
  assert(detour(fn, 13, (const void*)fake_hook, 1, &g_fake_orig) && fn[0] == 0x48 && fn[12] == 0x90 && fn[13] == 0x41);
  assert(f() == fn + 0x109);

  /* swap_slot on real RELRO, as the game's vtables: the one slot holding fn is swapped and sealed again; a
     function in more than one slot is refused. */
  static void* const vt[3] = {(void*)poll_commands, (void*)now, (void*)now};
  struct find self = {.addr = (uintptr_t)vt};
  int zero = open("/dev/zero", O_RDONLY);
  assert(dl_iterate_phdr(find_lib, &self) && read(zero, (void*)vt, 1) == -1 && errno == EFAULT); /* sealed */
  void* was = NULL;
  assert(swap_slot(&self, (void*)poll_commands, (const void*)now, &was, "test") && was == (void*)poll_commands);
  assert(*(void* volatile*)&vt[0] == (void*)now && read(zero, (void*)vt, 1) == -1 && errno == EFAULT);
  assert(!swap_slot(&self, (void*)now, (const void*)poll_commands, &was, "test") && *(void* volatile*)&vt[1] == (void*)now);
  close(zero);
  puts("oacam ok");
  return 0;
}
