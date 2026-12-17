/* cc -std=c11 -Wall -Wextra -o streams_test streams_test.c -lpthread && ./streams_test */
#define _GNU_SOURCE
#include "streams.h"
#include <assert.h>
#include <stdlib.h>

static streams s = STREAMS_INIT;
static char later[64];

static const char* con(const char* line) {
  static char out[8192];
  streams_console(&s, line, out, sizeof out, later, sizeof later);
  return out;
}

static const char* ffmpeg(unsigned* take) {
  static char cmd[4096];
  return streams_ffmpeg(&s, 1920, 1080, "bgr0", "/x/ffmpeg", cmd, sizeof cmd, take) ? cmd : NULL;
}

int main(void) {
  char dir[] = "/tmp/streams_testXXXXXX", rec[128], path[256];
  assert(mkdtemp(dir));
  snprintf(rec, sizeof rec, "%s/a b/rec", dir);
  unsigned take = 0;

  assert(strstr(con("record name"), "Current value: untitled_rec."));
  assert(strstr(con("record screen enabled"), "Current value: 0"));
  assert(strstr(con("record screen settings"), "Current value: afxClassic"));
  assert(strstr(con("record fps"), "Current value: default"));
  assert(strstr(con("record startMovieWav"), "Current value: 1.") && !*con("record startMovieWav 0") && !s.wav);
  assert(!*con("record startMovieWav 1") && s.wav);
  assert(strstr(con("add normal main"), "not on Linux yet"));
  assert(strstr(con("record startMovieWavPath"), "not on Linux yet"));

  /* HLAE's own option strings, as gameflow sends them: Windows separators after the path. */
  assert(!*con("settings add ffmpeg gfPreview \"-c:v libx264 -crf 16 {QUOTE}{AFX_STREAM_PATH}\\video.mp4{QUOTE}\""));
  assert(strstr(con("settings add ffmpeg gfPreview \"x\""), "already a setting named gfPreview"));
  assert(strstr(con("settings add ffmpeg afxMine \"x\""), "must not begin with \"afx\""));
  assert(strstr(con("record screen settings nope"), "no recording setting named nope"));
  assert(!*con("record screen settings gfPreview") && streams_find(&s, "gfpreview") == s.setting);

  /* No fps, no recording, as HLAE when host_framerate is 0. */
  assert(strstr(con("record start"), "Recording has failed") && !s.recording && !later[0] && !ffmpeg(&take));

  snprintf(path, sizeof path, "record name \"%s\"", rec);
  con(path);
  con("record fps 60");
  con("record screen enabled 1");
  assert(strstr(con("record start"), "Starting recording") && !strcmp(later, "host_framerate 60"));
  snprintf(path, sizeof path, "%s/take0000", rec);
  struct stat st;
  assert(!stat(path, &st) && S_ISDIR(st.st_mode) && !strcmp(s.take, path));
  const char* cmd = ffmpeg(&take);
  char want[1024];
  snprintf(want, sizeof want,
           "\"/x/ffmpeg\" -f rawvideo -pixel_format bgr0 -loglevel repeat+level+warning -framerate 60 -video_size 1920x1080 "
           "-i pipe:0 -vf setsar=sar=1/1 -c:v libx264 -crf 16 \"%s/video.mp4\"",
           path);
  assert(cmd && !strcmp(cmd, want) && take == 1);
  assert(!*con("record end") && !strcmp(later, "host_framerate 0") && !ffmpeg(&take));

  /* The next take, past the highest one there, even with a gap. */
  snprintf(path, sizeof path, "%s/take0007", rec);
  assert(!mkdir(path, 0755));
  con("record screen settings afxFfmpegProres4444");
  con("record start");
  snprintf(path, sizeof path, "%s/take0008", rec);
  assert(!strcmp(s.take, path) && (cmd = ffmpeg(&take)) && take == 2);
  snprintf(want, sizeof want, "-c:v prores_ks -profile:v 4 -pix_fmt yuv444p10le \"%s/video.mov\"", path);
  assert(strstr(cmd, want));
  /* start again while recording: the old take ends first, as in HLAE. */
  con("record start");
  assert(s.recording && take != s.take_id && !strcmp(later, "host_framerate 60"));
  con("record end");

  /* Screen off: the take starts (host_framerate too) but nothing records. */
  con("record screen enabled 0");
  assert(strstr(con("record start"), "only the screen records") && s.recording && !ffmpeg(&take));
  con("record end");

  char out[64];
  assert(streams_expand("{{x}} {QUOTE}{AFX_OUTPUT_FILE}\\y", "/s", "/s/f.mp4", out, sizeof out) && !strcmp(out, "{x} \"/s/f.mp4/y"));
  assert(!streams_expand("{AFX_STREAM_PATH}", "/a/very/long/path", "", out, 8));

  snprintf(path, sizeof path, "rm -r '%s'", dir);
  assert(!system(path));
  puts("streams ok");
}
