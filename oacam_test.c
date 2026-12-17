/* cc -std=c11 -Wall -Wextra -o oacam_test oacam_test.c -lpthread -lm -ldl && ./oacam_test
   The library only switches on inside cs2, so a test can include it and send it commands. */
#include "oacam.c"
#include <assert.h>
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

int main(void) {
  /* mirv_input position|angles take three values; `*` keeps one. */
  double x = 1, y = 2, z = 3;
  double* const v[3] = {&x, &y, &z};
  assert(con_three(" 10 * -5.5", v) && x == 10 && y == 2 && z == -5.5);
  assert(!con_three(" 7 8", v) && x == 10); /* too few: nothing changes */
  assert(!con_three(" 7 8 9 10", v) && x == 10);

  /* mirv_colors: a name or <r> <g> <b> <a>, packed a,b,g,r. */
  uint32_t c = 0;
  assert(con_color(" Cyan", &c) && c == 0xFFFFFF00u);
  assert(con_color(" 224 175 86 128", &c) && c == 0x8056AFE0u);
  assert(con_color(" 256 0 0 255", &c) && c == 0xFF000000u); /* (uint8_t)atoi, as HLAE */
  assert(!con_color(" pink", &c) && !con_color(" 1 2 3", &c) && !con_color(" default", &c));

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
  puts("oacam ok");
  return 0;
}
