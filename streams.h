/* Copyright (c) 2026 Sivert Gullberg Hansen. MIT licence: see LICENSE.
 * Portions ported from HLAE (advancedfx), MIT licence: see THIRD_PARTY.md.
 *
 * mirv_streams for liboacam, the part that records the game's screen (HLAE's `mirv_streams record screen`): record
 * name, fps, start and end, the screen's enabled, settings and name, and FFmpeg settings (HLAE's afxFfmpeg* presets
 * and `settings add ffmpeg`). capture.c, a Vulkan layer in the same library, copies every frame the game presents
 * and pipes it to FFmpeg; with record startMovieWav, oacam.c has the game's own startmovie write the take's audio.wav.
 * Normal, depth and HUD streams, samplers and ffmpegEx are not ported, and the record fps must be set: unlike HLAE,
 * it does not fall back to host_framerate. No CS2 here, so streams_test.c runs it on any machine.
 */
#pragma once
#include "console.h"
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <sys/stat.h>

enum { STREAMS_SETTINGS = 32, STREAMS_PATH = 512, STREAMS_OPTIONS = 1024 };

typedef struct {
  char name[64];
  char options[STREAMS_OPTIONS]; /* FFmpeg's output options, with HLAE's {QUOTE}, {AFX_STREAM_PATH} and {AFX_OUTPUT_FILE} */
  char path[96];                 /* {AFX_OUTPUT_FILE}, from {STREAM_PATH} */
} streams_setting;

typedef struct {
  pthread_mutex_t lock; /* the console's thread and the render thread (capture.c) share the state */
  char name[STREAMS_PATH]; /* {RECORD_PATH} */
  char screen_name[64];    /* {STREAM_NAME} of the screen recording */
  int screen;              /* record screen enabled */
  int wav;                 /* record startMovieWav: the take's audio.wav, from the game's startmovie */
  int setting;             /* the screen's settings: an index into settings */
  double fps;              /* record fps; 0 is default */
  int recording;
  unsigned take_id;        /* counts takes, so capture.c knows a new one from the last */
  char take[STREAMS_PATH + 16]; /* {RECORD_PATH}/take<NNNN>, which is the screen's {STREAM_PATH} */
  int n;
  streams_setting settings[STREAMS_SETTINGS];
} streams;

/* HLAE's built-in settings (shared/RecordingSettings.cpp). afxClassic writes TGA images, here through FFmpeg. */
#define STREAMS_PRESET(name, options, file) {name, options " {QUOTE}{AFX_OUTPUT_FILE}{QUOTE}", "{STREAM_PATH}/" file}
#define STREAMS_INIT                                                                                                   \
  {.lock = PTHREAD_MUTEX_INITIALIZER, .name = "untitled_rec", .screen_name = "screen", .wav = 1, .n = 15,                        \
   .settings = {                                                                                                       \
       STREAMS_PRESET("afxClassic", "-f image2 -start_number 0", "%05d.tga"),                                         \
       STREAMS_PRESET("afxFfmpeg", "-c:v libx264 -preset slow -crf 22", "video.mp4"),                                 \
       STREAMS_PRESET("afxFfmpegYuv420p", "-c:v libx264 -pix_fmt yuv420p -preset slow -crf 22", "video.mp4"),         \
       STREAMS_PRESET("afxFfmpegLosslessFast", "-c:v libx264rgb -preset ultrafast -crf 0", "video.mp4"),              \
       STREAMS_PRESET("afxFfmpegLosslessBest", "-c:v libx264rgb -preset veryslow -crf 0", "video.mp4"),               \
       STREAMS_PRESET("afxFfmpegRaw", "-c:v rawvideo", "video.avi"),                                                  \
       STREAMS_PRESET("afxFfmpegHuffyuv", "-c:v huffyuv", "video.avi"),                                               \
       STREAMS_PRESET("afxFfmpegProres422Proxy", "-c:v prores_ks -profile:v 0 -pix_fmt yuv422p10le", "video.mov"),    \
       STREAMS_PRESET("afxFfmpegProres422LT", "-c:v prores_ks -profile:v 1 -pix_fmt yuv422p10le", "video.mov"),       \
       STREAMS_PRESET("afxFfmpegProres422", "-c:v prores_ks -profile:v 2 -pix_fmt yuv422p10le", "video.mov"),         \
       STREAMS_PRESET("afxFfmpegProres422HQ", "-c:v prores_ks -profile:v 3 -pix_fmt yuv422p10le", "video.mov"),       \
       STREAMS_PRESET("afxFfmpegProres4444", "-c:v prores_ks -profile:v 4 -pix_fmt yuv444p10le", "video.mov"),        \
       STREAMS_PRESET("afxFfmpegProres4444Alpha", "-c:v prores_ks -profile:v 4 -pix_fmt yuva444p10le", "video.mov"),  \
       STREAMS_PRESET("afxFfmpegProres", "-c:v prores_ks -profile:v 4 -q:v 9 -pix_fmt yuv444p10le", "video.mov"),     \
       STREAMS_PRESET("afxFfmpegProresAlpha", "-c:v prores_ks -profile:v 4 -q:v 9 -pix_fmt yuva444p10le", "video.mov")}}

static inline int streams_find(const streams* s, const char* name) {
  for (int i = 0; i < s->n; ++i)
    if (con_is(s->settings[i].name, name)) return i;
  return -1;
}

/* HLAE's replacements: {QUOTE}, {STREAM_PATH}, {AFX_STREAM_PATH}, {AFX_OUTPUT_FILE}, {{ and }}. A backslash right after
   a path is a Windows separator (HLAE's own options say `{AFX_STREAM_PATH}\video.mov`), so it becomes a slash.
   Returns 0 if `out` is too small. */
static inline int streams_expand(const char* in, const char* stream, const char* file, char* out, size_t size) {
  static const char* const keys[] = {"{QUOTE}", "{STREAM_PATH}", "{AFX_STREAM_PATH}", "{AFX_OUTPUT_FILE}", "{{", "}}"};
  const char* values[] = {"\"", stream, stream, file, "{", "}"};
  size_t k = 0;
  while (*in) {
    int i = 0;
    while (i < 6 && strncmp(in, keys[i], strlen(keys[i]))) ++i;
    char one[2] = {*in, 0};
    const char* v = i < 6 ? values[i] : one;
    in += i < 6 ? strlen(keys[i]) : 1;
    size_t n = strlen(v);
    if (k + n + 1 >= size) return 0;
    memcpy(out + k, v, n), k += n;
    if (i >= 1 && i <= 3 && *in == '\\') out[k++] = '/', ++in;
  }
  out[k] = 0;
  return 1;
}

/* mkdir -p; returns 0 on failure. */
static inline int streams_mkdirs(const char* path) {
  char p[STREAMS_PATH + 16];
  snprintf(p, sizeof p, "%s", path);
  for (char* c = p + 1;; ++c)
    if (!*c || *c == '/') {
      char end = *c;
      *c = 0;
      if (mkdir(p, 0755) && errno != EEXIST) return 0;
      if (!end) return 1;
      *c = end;
    }
}

/* HLAE's {TAKE_NUMBER}: one past the highest take<N> in the record folder, 0 if there is none. */
static inline unsigned streams_next_take(const char* record) {
  unsigned next = 0, n;
  char tail;
  DIR* d = opendir(record);
  for (struct dirent* e; d && (e = readdir(d));)
    if (sscanf(e->d_name, "take%u%c", &n, &tail) == 1 && n >= next) next = n + 1;
  if (d) closedir(d);
  return next;
}

/* The FFmpeg command line for the screen's take, HLAE's: raw frames on stdin, then the setting's options. Returns 0,
   writing nothing, unless the screen records. */
static inline int streams_ffmpeg(streams* s, unsigned w, unsigned h, const char* pixfmt, const char* exe, char* cmd,
                                 size_t size, unsigned* take_id) {
  pthread_mutex_lock(&s->lock);
  int on = s->recording && s->screen;
  if (on) {
    const streams_setting* set = &s->settings[s->setting];
    char file[STREAMS_PATH + 128], opts[STREAMS_OPTIONS + 4 * STREAMS_PATH];
    int n = snprintf(cmd, size,
                     "\"%s\" -f rawvideo -pixel_format %s -loglevel repeat+level+warning -framerate %g -video_size %ux%u "
                     "-i pipe:0 -vf setsar=sar=1/1 ",
                     exe, pixfmt, s->fps, w, h);
    on = streams_expand(set->path, s->take, "", file, sizeof file) && streams_expand(set->options, s->take, file, opts, sizeof opts) &&
         n > 0 && (size_t)n + strlen(opts) < size;
    if (on) strcat(cmd, opts), *take_id = s->take_id;
  }
  pthread_mutex_unlock(&s->lock);
  return on;
}

static inline void streams_end(streams* s, char* later, size_t later_size) {
  if (!s->recording) return;
  s->recording = 0;
  snprintf(later, later_size, "host_framerate 0");
}

static inline void streams_start(streams* s, char* out, size_t size, char* later, size_t later_size) {
  streams_end(s, later, later_size);
  if (s->fps <= 0) {
    con_say(out, size, "You probably forgot to set mirv_streams record fps or host_framerate to the FPS you want to record.\n"
                       "Recording has failed.\n");
    return;
  }
  con_say(out, size, "Starting recording ... \n");
  snprintf(s->take, sizeof s->take, "%s/take%04u", s->name, streams_next_take(s->name));
  if (!streams_mkdirs(s->take)) {
    con_say(out, size, "AFXERROR: Could not create %s: %s\nRecording has failed.\n", s->take, strerror(errno));
    return;
  }
  if (!s->screen) con_say(out, size, "AFXWARNING: On Linux only the screen records, and mirv_streams record screen enabled is 0.\n");
  s->recording = 1, ++s->take_id;
  snprintf(later, later_size, "host_framerate %g", s->fps);
  con_say(out, size, "%s\n", s->take);
}

static inline void streams_record_screen(streams* s, const char* p, char* out, size_t size) {
  char w[16], v[64];
  con_word(con_word(p, w, sizeof w), v, sizeof v);
  if (con_is(w, "enabled")) {
    if (v[0]) s->screen = atoi(v) != 0;
    else con_say(out, size, "mirv_streams record screen enabled 0|1 - Disable (0, default) or enable (1) game screen recording.\nCurrent value: %i\n", s->screen);
  } else if (con_is(w, "settings")) {
    int i = v[0] ? streams_find(s, v) : -1;
    if (i >= 0) s->setting = i;
    else if (v[0]) con_say(out, size, "AFXERROR: There is no recording setting named %s\n", v);
    else con_say(out, size, "mirv_streams record screen settings <name> - Set recording settings to use from mirv_streams settings.\nCurrent value: %s\n", s->settings[s->setting].name);
  } else if (con_is(w, "name")) {
    if (v[0]) snprintf(s->screen_name, sizeof s->screen_name, "%s", v);
    else con_say(out, size, "mirv_streams record screen name <name> - Set the name used for {STREAM_NAME} in the output path of the screen recording (default: screen).\nCurrent value: %s\n", s->screen_name);
  } else {
    con_say(out, size, "mirv_streams record screen enabled [...] - Enables / disables screen recording.\n"
                       "mirv_streams record screen settings [...] - Controls recording settings.\n"
                       "mirv_streams record screen name [...] - Name used for {STREAM_NAME}.\n");
  }
}

static inline void streams_record(streams* s, const char* p, char* out, size_t size, char* later, size_t later_size) {
  char w[24], v[STREAMS_PATH];
  const char* rest = con_word(p, w, sizeof w);
  con_word(rest, v, sizeof v);
  if (con_is(w, "name")) {
    if (v[0]) snprintf(s->name, sizeof s->name, "%s", v);
    else con_say(out, size, "mirv_streams record name <name> - Set record name to <name>, the full path of it is {RECORD_PATH}.\nCurrent value: %s.\n", s->name);
  } else if (con_is(w, "start")) {
    streams_start(s, out, size, later, later_size);
  } else if (con_is(w, "end")) {
    streams_end(s, later, later_size);
  } else if (con_is(w, "fps")) {
    if (con_is(v, "default")) s->fps = 0;
    else if (v[0] && atof(v) > 0) s->fps = atof(v);
    else if (s->fps > 0) con_say(out, size, "mirv_streams record fps default|<fValue>\nCurrent value: %f\n", s->fps);
    else con_say(out, size, "mirv_streams record fps default|<fValue>\nCurrent value: default\n");
  } else if (con_is(w, "screen")) {
    streams_record_screen(s, rest, out, size);
  } else if (con_is(w, "startMovieWav")) {
    if (v[0]) s->wav = atoi(v) != 0;
    else con_say(out, size, "mirv_streams record startMovieWav 0|1 - Whether to record WAV audio (1) or not (0).\nCurrent value: %i.\n", s->wav);
  } else if (w[0]) {
    con_say(out, size, "AFXERROR: mirv_streams record %s is not on Linux yet.\n", w);
  } else {
    con_say(out, size, "mirv_streams record name [...] - Set/get record name.\n"
                       "mirv_streams record start - Begin recording.\n"
                       "mirv_streams record end - End recording.\n"
                       "mirv_streams record fps [...] - Set the FPS to record at: host_framerate while recording.\n"
                       "mirv_streams record screen [...] - Controls capturing the game content drawn to screen right before being presented.\n"
                       "mirv_streams record startMovieWav [...] - Controls WAV audio recording.\n");
  }
}

static inline void streams_settings(streams* s, const char* p, char* out, size_t size) {
  char w[16], kind[16], name[64], opts[STREAMS_OPTIONS], more[2];
  const char* rest = con_word(con_word(con_word(p, w, sizeof w), kind, sizeof kind), name, sizeof name);
  con_word(con_word(rest, opts, sizeof opts), more, sizeof more);
  if (con_is(w, "add") && con_is(kind, "ffmpeg") && opts[0] && !more[0]) {
    if (!strncasecmp(name, "afx", 3)) con_say(out, size, "AFXERROR: Custom presets must not begin with \"afx\".\n");
    else if (streams_find(s, name) >= 0) con_say(out, size, "AFXERROR: There is already a setting named %s\n", name);
    else if (s->n == STREAMS_SETTINGS) con_say(out, size, "AFXERROR: No room for another setting.\n");
    else {
      streams_setting* set = &s->settings[s->n++];
      snprintf(set->name, sizeof set->name, "%s", name);
      snprintf(set->options, sizeof set->options, "%s", opts);
      snprintf(set->path, sizeof set->path, "{STREAM_PATH}/video.mp4");
    }
  } else if (con_is(w, "print")) {
    for (int i = 0; i < s->n; ++i) con_say(out, size, "%s\n", s->settings[i].name);
  } else if (con_is(w, "add") && kind[0] && !con_is(kind, "ffmpeg")) {
    con_say(out, size, "AFXERROR: mirv_streams settings add %s is not on Linux yet.\n", kind);
  } else {
    con_say(out, size, "mirv_streams settings add ffmpeg <name> \"<yourOptionsHere>\" - Adds an FFMPEG setting, <yourOptionsHere> are output options, use {QUOTE} for \", {AFX_OUTPUT_FILE} for the output file, {AFX_STREAM_PATH} for the folder of the output file, {{ for {, }} for }.\n"
                       "mirv_streams settings print - Prints the settings.\n");
  }
}

/* One mirv_streams line, after the command's name. When recording starts or ends, `later` gets the host_framerate
   command to run in the game; the reply, if any, goes in `out`. */
static inline void streams_console(streams* s, const char* line, char* out, size_t size, char* later, size_t later_size) {
  char w[16];
  const char* rest = con_word(line, w, sizeof w);
  out[0] = later[0] = 0;
  pthread_mutex_lock(&s->lock);
  if (con_is(w, "record")) streams_record(s, rest, out, size, later, later_size);
  else if (con_is(w, "settings")) streams_settings(s, rest, out, size);
  else if (w[0]) con_say(out, size, "AFXERROR: mirv_streams %s is not on Linux yet: only the screen records.\n", w);
  else con_say(out, size, "mirv_streams record [...] - Recording control.\nmirv_streams settings [...] - Recording settings.\n");
  pthread_mutex_unlock(&s->lock);
}
