/* cc -std=c11 -Wall -Wextra -o input_test input_test.c -lm && ./input_test */
#include "input.h"
#include <assert.h>

static int near(double a, double b, double eps) { return fabs(a - b) <= eps; }

static input in = INPUT_INIT;

static const char* con(const char* line) {
  static char out[8192];
  input_console(&in, line, out, sizeof out);
  return out;
}

/* One frame over the game's view `game`; what it shows becomes the last view, as oacam.c keeps it. */
static campath_view frame(double dt, campath_view game) {
  campath_view v = game;
  in.game = game;
  input_override(&in, dt, &v);
  in.last = v;
  input_frame_end(&in);
  return v;
}

static int same(campath_view a, campath_view b) {
  return near(a.x, b.x, 1e-6) && near(a.y, b.y, 1e-6) && near(a.z, b.z, 1e-6) && near(a.pitch, b.pitch, 1e-6) &&
         near(a.yaw, b.yaw, 1e-6) && near(a.roll, b.roll, 1e-6) && near(a.fov, b.fov, 1e-6);
}

int main(void) {
  const campath_view game = {0, 0, 0, 0, 0, 0, 90};
  campath_view v;

  /* Off: keys and the mouse are the game's, and the game's view stays. */
  assert(!input_key(&in, IN_SC_W, 'w', 1) && in.held[0] == 0 && !input_motion(&in, 5, 5) && !input_text(&in));
  assert(same(frame(0.1, game), game));

  /* camera starts from the view on screen (the last one), not the game's. */
  in.last = (campath_view){100, 200, 300, 10, 90, 5, 80};
  assert(!con("camera")[0] && in.on);
  assert(same(frame(0, game), in.last));

  /* The keys HLAE binds, by SDL scancode; they never reach the game while the camera is on. */
  con("angles 0 90 0");
  frame(0, game);
  assert(input_key(&in, IN_SC_W, 'w', 1) && in.held[0] == 320);
  v = frame(0.5, game); /* yaw 90: forward is +y */
  assert(near(v.x, 100, 1e-9) && near(v.y, 360, 1e-9) && near(v.z, 300, 1e-9));
  assert(input_key(&in, IN_SC_W, 'w', 0) && in.held[0] == 0);
  assert(input_key(&in, IN_SC_KP(4), 0, 1) && in.held[2] == 320 && input_key(&in, IN_SC_KP(4), 0, 0)); /* numpad 4: left */
  assert(input_key(&in, IN_SC_PAGEUP, 0, 1) && in.held[13] == 10 && input_key(&in, IN_SC_PAGEUP, 0, 0));
  assert(!input_key(&in, 20, 'q', 1) && !input_key(&in, 20, 'q', 0)); /* Q is the game's */
  assert(input_text(&in));                                               /* typed text is not */

  /* + and - step the speed twice (HLAE's WM_CHAR loop); numpad + and - are kept from the game, the main ones not. */
  assert(input_key(&in, IN_SC_KP_PLUS, IN_KEY_KP_PLUS, 1) && in.speed == 4);
  assert(!input_key(&in, 46, '+', 1) && in.speed == 16); /* shift and = on a US keyboard */
  assert(input_key(&in, IN_SC_KP_MINUS, IN_KEY_KP_MINUS, 1) && in.speed == 4);
  con("cfg stepFactor 10");
  assert(in.step == 8 && strstr(con("cfg stepFactor"), "Current value: 8.000000"));
  con("cfg stepFactor 2");
  /* ksens scales the keys; the speed scales what they do. */
  con("cfg ksens 2");
  assert(input_key(&in, IN_SC_D, 'd', 1) && in.held[3] == 640);
  v = frame(0.25, game); /* right at yaw 90 is +x: 0.25 s * 4 * 640 */
  assert(near(v.x, 740, 1e-9) && near(v.y, 360, 1e-9));
  input_key(&in, IN_SC_D, 'd', 0);
  con("cfg ksens 1");
  /* Home (and numpad 5) resets the view and the speed. */
  assert(input_key(&in, IN_SC_HOME, 0, 1) && in.speed == 1);
  v = frame(0, game);
  assert(v.pitch == 0 && v.yaw == 0 && v.roll == 0 && v.fov == 90 && near(v.x, 740, 1e-9));

  /* After Ctrl comes up, the next key is the game's. */
  assert(input_key(&in, IN_SC_LCTRL, 0, 1) && input_key(&in, IN_SC_LCTRL, 0, 0) && in.ignore_next);
  assert(!input_key(&in, IN_SC_W, 'w', 1) && in.held[0] == 0 && !input_text(&in) && !input_key(&in, IN_SC_W, 'w', 0));
  assert(input_key(&in, IN_SC_W, 'w', 1) && input_key(&in, IN_SC_W, 'w', 0));
  /* With the console open everything is the game's, the key-up of a key pressed there too. */
  in.suspend = 1;
  assert(!input_key(&in, IN_SC_S, 's', 1) && !input_motion(&in, 3, 3) && !input_text(&in));
  in.suspend = 0;
  assert(!input_key(&in, IN_SC_S, 's', 0) && input_key(&in, IN_SC_S, 's', 1) && in.held[1] == 320);
  /* Keys held when focus goes stop; the window's events are the game's until it is back. */
  input_focus(&in, 0);
  assert(in.held[1] == 0 && !input_key(&in, IN_SC_S, 's', 0) && !input_motion(&in, 1, 1));
  input_focus(&in, 1);

  /* The mouse looks around: HLAE's speeds times msens, per frame, times the frame time. */
  assert(input_motion(&in, 10, -5) && in.mouse[IN_YAW] == -180 && in.mouse[IN_PITCH] == -90);
  v = frame(0.01, game);
  assert(near(v.yaw, -1.8, 1e-9) && near(v.pitch, -0.9, 1e-9) && in.mouse[IN_YAW] == 0);
  /* Buttons and the wheel are the game's unless mouseMoveSupport is on; then a held button moves the camera. */
  assert(!input_button(&in, 1, 1) && in.lbutton && !input_button(&in, 2, 1) && !input_wheel(&in, 1));
  input_button(&in, 1, 0);
  con("cfg mouseMoveSupport 1");
  assert(!strcmp(con("cfg mouseMoveSupport"), "Value: 1\n"));
  assert(input_button(&in, 1, 1) && input_motion(&in, -10, -10) && in.mouse[IN_FORWARD] == 320 && in.mouse[IN_LEFT] == 320);
  assert(input_button(&in, 1, 0) && !in.lbutton && !input_button(&in, 2, 1));
  input_frame_end(&in);
  assert(input_wheel(&in, 1) && in.mouse[IN_FOV] == -540); /* a notch up zooms in */
  v = frame(0.01, game);
  assert(near(v.fov, 90 - 5.4, 1e-9));
  con("cfg mouseMoveSupport 0");

  /* fly's rates are constant motion on top, not scaled by the speed; it moves along the turned view, as HLAE does. */
  input_key(&in, IN_SC_HOME, 0, 1);
  frame(0, game);
  in.speed = 4;
  input_fly(&in, (const double[]){100, 50, 0, 0, 10});
  v = frame(1, game);
  const double c10 = cos(10 * CP_RAD), s10 = sin(10 * CP_RAD);
  assert(near(v.yaw, 10, 1e-9) && near(v.x, 740 + 100 * c10 + 50 * s10, 1e-9) && near(v.y, 360 + 100 * s10 - 50 * c10, 1e-9));
  in.speed = 1;
  input_fly(&in, (const double[]){0, 0, 0, 0, 10});
  assert(near(frame(36, game).yaw, 10, 1e-9)); /* 370 wraps to 10, so hours of turning keep their precision */

  /* Escape ends the camera, and with it fly's rates. */
  assert(input_key(&in, IN_SC_ESCAPE, 0, 1) && in.on && input_key(&in, IN_SC_ESCAPE, 0, 0) && !in.on && in.rate[IN_YAW] == 0);
  assert(same(frame(0.1, game), game));

  /* position, angles and fov hold for one frame outside camera mode, and move the camera in it. */
  con("position 1 2 3");
  v = frame(0, game);
  assert(v.x == 1 && v.y == 2 && v.z == 3 && v.fov == 90 && same(frame(0, game), game));
  con("camera");
  con("position 5 * *");
  con("position * 6 *"); /* * keeps the earlier set */
  con("fov 500");
  v = frame(0, game);
  assert(v.x == 5 && v.y == 6 && v.z == 0 && v.fov == 180 - 1e-6 && frame(0, game).x == 5);
  /* fov real is the fov that shows that much across this 16:9 view (HLAE's inverse scaling from 4:3). */
  in.width = 1920, in.height = 1080;
  assert(!con("fov real 106.2602")[0] && near(frame(0, game).fov, 90, 1e-3));
  con("fov real 90");
  assert(near(frame(0, game).fov, 73.7398, 1e-3));
  assert(strstr(con("fov real"), "mirv_input fov [real] <fov> - Set new fov") && strstr(con("fov 90 1"), "Current value: 73.73"));

  /* rotLocalSpace turns in the camera's own axes: rolled 90, the pitch keys turn the view sideways. */
  con("angles 0 0 90");
  frame(0, game);
  input_key(&in, IN_SC_DOWN, 0, 1);
  frame(0.1, game);
  assert(near(in.last.pitch, 18, 1e-6) && near(in.last.roll, 90, 1e-6));
  con("angles 0 0 90");
  frame(0, game);
  con("cfg rotLocalSpace 1");
  assert(strstr(con("cfg rotLocalSpace"), "Current value: 1"));
  v = frame(0.1, game);
  assert(near(v.yaw, 18, 1e-6) && near(v.pitch, 0, 1e-6) && near(v.roll, 90, 1e-6));
  input_key(&in, IN_SC_DOWN, 0, 0);
  con("cfg rotLocalSpace 0");

  /* offsetMode: where each frame starts. last: the view shown; ownLast: the camera's own; game; current: as given. */
  con("position 0 0 0"), con("angles 0 0 0");
  frame(0, game);
  in.last.x = 50; /* someone else moved the view on screen */
  assert(frame(0, game).x == 50);
  con("cfg offsetMode ownLast");
  in.last.x = 70;
  assert(frame(0, game).x == 50 && !strcmp(con("cfg offsetMode"), "Value: ownLast\n"));
  con("cfg offsetMode game");
  assert(same(frame(0, (campath_view){7, 8, 9, 1, 2, 3, 60}), (campath_view){7, 8, 9, 1, 2, 3, 60}));
  con("cfg offsetMode current");
  v = (campath_view){1, 1, 1, 0, 0, 0, 90};
  input_override(&in, 0, &v);
  assert(v.x == 1 && !strcmp(con("cfg offsetMode nope"), "AFXERROR: nope is not a valid offset mode.\n"));
  con("cfg offsetMode last");

  /* Smoothing: halfway to the target per half time: position, angle (slerp) and fov (in the view's width). */
  assert(strstr(con("cfg smooth enabled"), "Current value: 0"));
  con("cfg smooth enabled 1");
  con("cfg smooth halfTime 1");
  assert(strstr(con("cfg smooth halfTimeAng"), "Current value: 1.000000"));
  con("position 0 0 0"), con("angles 0 0 0"), con("fov 90");
  frame(0, game); /* the first smoothed frame starts here */
  con("position 100 0 0"), con("angles 0 90 0"), con("fov 60");
  v = frame(1, game);
  assert(near(v.x, 50, 1e-9) && near(v.yaw, 45, 1e-6) && near(v.fov, 2 * atan((1 + tan(30 * CP_RAD)) / 2) / CP_RAD, 1e-9));
  /* rotShortestPath: yaw 270 is -90 the short way; without it, 270 the long way. */
  con("cfg smooth halfTimeVec 0"), con("cfg smooth halfTimeFov 0");
  con("cfg smooth enabled 0"), con("angles 0 0 0"), frame(0, game);
  con("cfg smooth enabled 1"), frame(0, game);
  con("angles 0 270 0");
  assert(near(frame(1, game).yaw, -45, 1e-6));
  con("cfg smooth enabled 0"), con("angles 0 0 0"), frame(0, game);
  con("cfg smooth enabled 1"), con("cfg smooth rotShortestPath 0"), frame(0, game);
  con("angles 0 270 0");
  assert(near(frame(1, game).yaw, 135, 1e-6));
  assert(strstr(con("cfg smooth rotShortestPath"), "Current value: 0") && strstr(con("cfg smooth"), "rotShortestPath [...] - If to rotate"));
  con("cfg smooth enabled 0");

  /* HLAE's words and replies. */
  assert(!strncmp(con(""), "Usage:\nmirv_input camera - Enable camera input mode", 51) && strstr(con("nope"), "mirv_input mem [...]"));
  assert(!strcmp(con("cfg msens"), "Value: 0.100000\n") && !con("cfg MSENS 0.2")[0] && in.cfg[IN_MSENS] == 0.2);
  assert(!con("cfg mBackSpeed 99")[0] && in.cfg[IN_MBACK] == 99 && !strcmp(con("cfg kFovNegativeSpeed"), "Value: 10.000000\n"));
  const char* usage = con("cfg");
  assert(!strncmp(usage, "Usage:\nmirv_input cfg mouseMoveSupport - Get value.", 50) && strstr(usage, "mirv_input cfg mBackwardSpeed <dValue> - Set value.\n"));
  assert(strstr(usage, "cfg stepFactor [...] - The factor to use for the speed increase/decrase.\n"));
  in.last = (campath_view){1, 2, 3, 4, 5, 6, 70};
  assert(!strcmp(con("position 1 2"), "mirv_input position <x> <y> <z> - Set new position (only useful in camera input mode), use * where you don't want changes.\nCurrent value: 1.000000 2.000000 3.000000\n"));
  assert(strstr(con("angles"), "angles <yPitch> <xRoll> <zYaw>") && strstr(con("angles"), "Current value: 4.000000 5.000000 6.000000"));
  assert(!con("end")[0] && !in.on);

  /* mem: view states by name, in HLAE's case-insensitive order, and its XML. */
  con("mem store b");
  in.last = (campath_view){10, 20, 30, 40, 50, 60, 80};
  con("mem store \"A &\\\"q\"");
  con("mem store B"); /* the same state as b */
  assert(in.nmem == 2 && !strcmp(in.mem[1].name, "b") && in.mem[1].v.x == 10);
  assert(!strcmp(con("mem print"), "name: x y z | xRoll yPitch zYaw | fov\nA &\\: 10.000000 20.000000 30.000000 | 50.000000 40.000000 60.000000 | 80.000000\n"
                                   "b: 10.000000 20.000000 30.000000 | 50.000000 40.000000 60.000000 | 80.000000\n"));
  con("mem store c");
  in.mem[2].v = (campath_view){1, 2, 3, 4, 5, 6, 70};
  con("mem use c angles");
  v = frame(0, game);
  assert(v.x == 0 && v.pitch == 4 && v.yaw == 5 && v.roll == 6 && v.fov == 90);
  con("mem use C");
  assert(same(frame(0, game), in.mem[2].v));
  assert(!strcmp(con("mem use nope"), "Error: There is no state with name nope.\n"));
  assert(!con("mem remove b")[0] && in.nmem == 2 && !strcmp(in.mem[1].name, "c"));
  assert(!strcmp(con("mem remove b"), "Error: There is no state with name b.\n"));
  const char* path = "/tmp/input_test.xml";
  char line[128];
  snprintf(line, sizeof line, "mem save %s", path);
  assert(!strcmp(con(line), "Saving: OK.\n"));
  con("mem clear");
  assert(in.nmem == 0);
  snprintf(line, sizeof line, "mem load %s", path);
  assert(!strcmp(con(line), "Loading: OK.\n") && in.nmem == 2 && !strcmp(in.mem[0].name, "A &\\") && same(in.mem[1].v, (campath_view){1, 2, 3, 4, 5, 6, 70}));
  /* As HLAE writes it: rx is the yaw, ry the pitch, rz the roll; names may carry entities. */
  FILE* f = fopen(path, "wb");
  fputs("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<mirvInput>\n\t<states>\n"
        "\t\t<s name=\"c\" x=\"9.000000\" y=\"8.000000\" z=\"7.000000\" rx=\"20.000000\" ry=\"10.000000\" rz=\"30.000000\" fov=\"75.000000\"/>\n"
        "\t\t<s name=\"&quot;d&amp;\" x=\"1\"/>\n\t\t<s x=\"1\"/>\n\t</states>\n</mirvInput>\n", f);
  fclose(f);
  assert(!strcmp(con(line), "Loading: OK.\n") && in.nmem == 3 && !strcmp(in.mem[0].name, "\"d&") && in.mem[0].v.fov == 90);
  assert(same(in.mem[2].v, (campath_view){9, 8, 7, 10, 20, 30, 75}));
  assert(!strcmp(con("mem load /nonexistent/mem.xml"), "Loading: ERROR.\n") && in.nmem == 3);
  assert(strstr(con("mem"), "mirv_input mem store <name> - Store current view state.\n") && strstr(con("mem store"), "mirv_input mem load <fileName>"));
  remove(path);
  puts("input ok");
  return 0;
}
