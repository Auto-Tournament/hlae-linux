/* cc -std=c11 -Wall -Wextra -o campath_test campath_test.c -lm && ./campath_test */
#include "campath.h"
#include <assert.h>

static int near(double a, double b, double eps) { return fabs(a - b) <= eps; }

/* One mirv_campath line at game time `now` with this view on screen; returns the reply. */
static campath con_path;
static int con_on;
static const char* con(double now, const char* line) {
  static char out[2048];
  const campath_view shown = {1, 2, 3, 0, 90, 0, 80};
  campath_console(&con_path, &con_on, now, &shown, line, out, sizeof out);
  return out;
}

int main(void) {
  /* Angles survive the quaternion round trip, roll included. */
  double q[4], p, y, r;
  campath_quat(-20, 135, 10, q);
  campath_angles(q, &p, &y, &r);
  assert(near(p, -20, 1e-6) && near(y, 135, 1e-6) && near(r, 10, 1e-6));

  campath c = {0};
  campath_view a = {0, 0, 100, 0, 0, 0, 90}, b = {100, 0, 100, 0, 90, 0, 70}, d = {200, 100, 100, 0, 180, 0, 90};
  assert(campath_add(&c, 10, &b) && campath_add(&c, 0, &a) && campath_add(&c, 20, &d)); /* out of order */
  assert(c.n == 3 && c.k[0].t == 0 && c.k[1].t == 10 && c.k[2].t == 20);

  campath_view v;
  assert(!campath_eval(&c, -1, &v) && !campath_eval(&c, 21, &v)); /* outside: the game's camera */
  assert(campath_eval(&c, 10, &v) && near(v.x, 100, 1e-9) && near(v.fov, 70, 1e-9) && near(v.yaw, 90, 1e-6));
  assert(campath_eval(&c, 5, &v) && v.x > 0 && v.x < 100 && v.yaw > 30 && v.yaw < 60); /* squad eases in at the ends */
  /* Yaw goes the short way: 170 -> -170 passes 180, not 0. */
  campath w = {0};
  campath_view e = {0, 0, 0, 0, 170, 0, 90}, f = {0, 0, 0, 0, -170, 0, 90};
  campath_add(&w, 0, &e), campath_add(&w, 1, &f);
  assert(campath_eval(&w, 0.5, &v) && near(fabs(v.yaw), 180, 1e-6));

  /* Shifted to start later, the path keeps its shape. */
  campath sh = c;
  campath_shift(&sh, 100);
  campath_view u;
  assert(sh.k[0].t == 100 && campath_eval(&sh, 105, &v) && campath_eval(&c, 5, &u) && near(v.yaw, u.yaw, 1e-9) && near(v.x, u.x, 1e-9));

  /* Squad: through the keys, and no jump in turning speed at a key (slerp had 60 then 120 deg/s here). */
  campath rp = {0};
  campath_view r0 = {0, 0, 0, 0, 0, 0, 90}, r1 = {0, 0, 0, 0, 60, 0, 90}, r2 = {0, 0, 0, 0, 180, 0, 90};
  campath_add(&rp, 0, &r0), campath_add(&rp, 1, &r1), campath_add(&rp, 2, &r2);
  campath_view a1, b1, c1;
  assert(campath_eval(&rp, 1, &b1) && near(b1.yaw, 60, 1e-6));
  assert(campath_eval(&rp, 0.99, &a1) && campath_eval(&rp, 1.01, &c1));
  double before = (b1.yaw - a1.yaw) / 0.01, after = (c1.yaw - b1.yaw) / 0.01;
  assert(fabs(after - before) < 0.25 * after);
  assert(campath_eval(&rp, 0.5, &a1) && a1.yaw > 0 && a1.yaw < 60);

  /* HLAE XML round trip. */
  const char* path = "/tmp/campath_test.xml";
  assert(campath_save(&c, path));
  campath back = {0};
  assert(campath_load(&back, path) && back.n == 3);
  for (int i = 0; i < 3; ++i) assert(near(back.k[i].x, c.k[i].x, 1e-5) && near(back.k[i].q[0], c.k[i].q[0], 1e-8));
  remove(path);

  /* The console speaks HLAE's mirv_campath words, as gameflow schedules them through mirv_cmd. */
  assert(!strncmp(con(0, "enabled 1"), "Warning: Campath enabled but can not be evaluated yet.", 54) && con_on);
  assert(!strcmp(con(0, "ENABLE 0"), "ok") && !con_on); /* HLAE takes enable too, in any case */
  assert(!strcmp(con(50, "add"), "ok") && con_path.n == 1 && con_path.k[0].t == 50 && con_path.k[0].x == 1);
  assert(!strcmp(con(0, "add 60 0 0 0 0 0 0 90"), "ok") && con_path.n == 2 && con_path.k[1].t == 60);
  assert(!strcmp(con(0, "enabled 1"), "ok") && con_on);
  assert(!strcmp(con(100, "edit start"), "ok") && con_path.k[0].t == 100 && con_path.k[1].t == 110);
  assert(!strcmp(con(0, "edit start abs 20"), "ok") && con_path.k[0].t == 20 && con_path.k[1].t == 30);
  assert(!strcmp(con(0, "edit start delta+1.5"), "ok") && con_path.k[0].t == 21.5);
  assert(!strcmp(con(0, "edit  start  delta-0.5"), "ok") && con_path.k[0].t == 21);
  assert(!strcmp(con(7, "start"), "ok") && con_path.k[0].t == 7); /* liboacam's older word */
  assert(!strncmp(con(0, "edit start delta1"), "mirv_campath add", 16) && con_path.k[0].t == 7);
  assert(!strcmp(con(0, "print"), "campath 2 keys, 7.000-17.000, on"));
  const char* spaced = "/tmp/campath console test.xml";
  char line[128];
  snprintf(line, sizeof line, "save \"%s\"", spaced);
  assert(!strcmp(con(0, line), "Saving campath: OK."));
  assert(!strcmp(con(0, "clear"), "ok") && con_path.n == 0);
  assert(!strcmp(con(0, "edit start"), "ok")); /* nothing to move */
  snprintf(line, sizeof line, "load \"%s\"", spaced);
  assert(!strcmp(con(0, line), "Loading campath: OK.") && con_path.n == 2 && near(con_path.k[1].t, 17, 1e-6));
  assert(!strcmp(con(0, "load /nonexistent/campath.xml"), "Loading campath: ERROR.") && con_path.n == 2);
  assert(!strncmp(con(0, ""), "mirv_campath add", 16) && !strncmp(con(0, "draw"), "mirv_campath add", 16));
  remove(spaced);
  puts("campath ok");
  return 0;
}
