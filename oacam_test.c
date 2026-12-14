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
  g_shown = (campath_view){10, 20, 30, 5, 90, 7, 75};
  assert(strstr(h("mirv_campath print"), "campath 0 keys") && strstr(h("campath print"), "campath 0 keys"));
  h("mirv_cmd addAtTick 100 echo hi");
  assert(strstr(h("cmd print"), "echo hi") && strstr(h("mirv_cmd print"), "echo hi"));
  assert(!h("mirv_cmdx print")[0]); /* a name is a whole word */

  /* mirv_input camera is fly from the view on screen, roll included; position, angles and fov move it. */
  h("mirv_input camera");
  assert(g_mode == 3 && g_a.v[0] == 10 && g_a.v[3] == 5 && g_a.v[4] == 90 && g_fly_roll == 7 && g_a.v[5] == 75);
  h("mirv_input position 1 * 3");
  assert(g_a.v[0] == 1 && g_a.v[1] == 20 && g_a.v[2] == 3);
  h("mirv_input angles * 45 -10");
  assert(g_a.v[3] == 5 && g_a.v[4] == 45 && g_fly_roll == -10);
  h("mirv_input fov 60");
  assert(g_a.v[5] == 60);
  assert(strstr(h("mirv_input fov real 90"), "Current value: 75") && g_a.v[5] == 60);
  h("fly 1 2 3 4 5"); /* the old name keeps the camera and sets its rates */
  assert(g_mode == 3 && g_a.v[0] == 1 && g_fly_rate[4] == 5);
  h("mirv_input end");
  assert(g_mode == 0 && g_fly_rate[0] == 0);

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
  char args[1024] = "mirv_input camera \n";
  ((void (*)(console_cb*, void*, const char*))g_console_vtable[0])(&g_console_cbs[2], NULL, args);
  assert(g_mode == 3);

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
