<div align="center">
  <img src=".github/icon.svg" alt="HLAE for Linux" width="96" />
  <h1>HLAE for Linux</h1>
  <p><strong>HLAE's CS2 camera and recording tools, ported to Linux CS2</strong></p>
  <p>
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-MIT-blue.svg" alt="License: MIT" /></a>
    <a href="https://github.com/advancedfx/advancedfx"><img src="https://img.shields.io/badge/based%20on-HLAE-orange" alt="Based on HLAE" /></a>
    <a href="https://discord.gg/n7gHYau7aW"><img src="https://img.shields.io/badge/Discord-join-5865F2?logo=discord&logoColor=white" alt="Discord" /></a>
  </p>
</div>

<br />

> [!CAUTION]
> Early days. The camera, `mirv_cmd`, `mirv_colors` and recording work: the screen through FFmpeg and the game's audio. The rest of HLAE is still to come (see [PORT.md](PORT.md)).

[HLAE](https://github.com/advancedfx/advancedfx) is the movie-making and broadcast toolkit for Counter-Strike, and it only runs on Windows. This repo brings its CS2 side to Linux, one piece at a time.

It's a small library, `liboacam.so`. You load it into CS2 with `LD_PRELOAD`. It finds the same spot in the Linux `libclient.so` that HLAE hooks in `client.dll` (the `IsPlayingDemo()` call inside `CViewRender::SetUpView`) and takes over the view from there.

This is not an official HLAE project and isn't affiliated with advancedfx. It's part of [Auto Tournament](https://github.com/Auto-Tournament/auto-tournament).

## Features

- Take over the spectator's view: hold a fixed camera, or ease from one view to another
- `mirv_campath` as in HLAE: keyframes on the game clock, smooth position, rotation and FOV, and HLAE's campath XML for save and load
- HLAE's free camera (`mirv_input`) on keyboard and mouse, starting from whatever is on screen
- Your own T and CT colours for x-ray outlines, grenade trails, smokes and the team ids over players' heads (`mirv_colors`)
- Run console commands in the game from outside it, or at a demo tick or game time with `mirv_cmd`
- Read the game time on screen
- Record the game's screen, frame by frame at a fixed rate, through FFmpeg (HLAE's `mirv_streams record screen`), and the game's audio with it (`record startMovieWav`)
- HLAE's command names (`mirv_campath`, `mirv_cmd`, `mirv_input`, `mirv_colors`, `mirv_streams`) next to the short ones, over UDP and in the game console

## Build

You need Docker. `build.sh` builds in Valve's Steam Runtime (sniper) SDK, so the library loads inside CS2's runtime:

```bash
./build.sh
```

That gives you `liboacam.so`. The campath maths, the tick schedule, the free camera, the recording commands and the command handling have their own tests, which run anywhere:

```bash
cc -std=c11 -Wall -Wextra -o campath_test campath_test.c -lm && ./campath_test
cc -std=c11 -Wall -Wextra -o cmdsched_test cmdsched_test.c -lm && ./cmdsched_test
cc -std=c11 -Wall -Wextra -o input_test input_test.c -lm && ./input_test
cc -std=c11 -Wall -Wextra -o streams_test streams_test.c -lpthread && ./streams_test
cc -std=c11 -Wall -Wextra -o oacam_test oacam_test.c -lpthread -lm -ldl && ./oacam_test
```

## Use

Start CS2 with the library in `LD_PRELOAD` and with `-insecure` (like HLAE, it changes the game, so stay off VAC servers). For example, in Steam's launch options:

```
LD_PRELOAD=/path/to/liboacam.so %command% -insecure
```

The library only switches on in the `cs2` process. Set `OACAM_ONLY` to match a different executable name.

Then send it text commands over UDP on `127.0.0.1:27999` (set `OACAM_PORT` to change the port):

```bash
echo "cam 0 0 128 10 90 90" | nc -u -w0 127.0.0.1 27999
```

| Command | What it does |
| --- | --- |
| `cam x y z pitch yaw fov` | Hold this view |
| `path secs x1 y1 z1 p1 y1 f1 x2 y2 z2 p2 y2 f2` | Ease from the first view to the second |
| `fly [fwd right up pitch yaw]` | The free camera (`mirv_input camera`) from the view on screen; the rates, in units/s and degrees/s along the camera's axes, move it on top of the keys |
| `off` | Give the view back to the game; ends the free camera |
| `exec <console commands>` | Run them in the game, as the console would |
| `time` | Replies `time <curtime>`, the game time on screen |
| `campath add [t x y z pitch yaw roll fov]` | Add a key; with no numbers, the view on screen at the current game time |
| `campath enabled 0\|1`, `clear`, `print`, `save <file>`, `load <file>` | HLAE's `mirv_campath`; a file name can be quoted |
| `campath edit start` (or the older `campath start`), `edit start abs <time>`, `edit start delta+<secs>` or `delta-<secs>` | Move the path to start now, at that time, or by that many seconds |
| `glow on\|off`, `glow RRGGBB RRGGBB` | X-ray outlines on or off, or their T and CT colours |
| `cmd addAtTick <tick> <command>`, `addAtTime <time> <command>` | Run a console command when the demo passes that tick, or the game that time, as HLAE's `mirv_cmd` |
| `cmd addTick <command>`, `add <command>` | The same, at the tick or time on screen |
| `cmd edit start`, `edit startTick [tick]`, `edit startTime [time]` | Move the whole schedule to start now, or at that tick or time |
| `cmd edit cmd <index> start\|end [noAuto] <value>`, `epsilon 0\|1`, `cmd <command>` | Change one scheduled command |
| `cmd remove <index>`, `enabled 0\|1`, `clear`, `print` | Remove one, pause, empty or list the schedule |
| `cmd save <file>`, `load <file>` | HLAE's command XML |

### HLAE's names

The commands above keep their names. HLAE's names work too, with HLAE's words, over UDP and in the game console:

| HLAE | Same as |
| --- | --- |
| `mirv_campath ...` | `campath ...` |
| `mirv_cmd ...` | `cmd ...` |
| `mirv_input camera` | `fly` with no rates: the free camera from the view on screen, on keyboard and mouse |
| `mirv_input end` | `off` |
| `mirv_input position <x> <y> <z>`, `angles <pitch> <yaw> <roll>`, `fov <fov>` | Move the free camera, or set the view for one frame without it; `*` keeps a value |
| `mirv_input fov real <fov>` | The same, with `<fov>` the FOV across the screen's real width (CS2 widens FOVs from 4:3) |
| `mirv_input cfg ...` | HLAE's settings: `msens`, `ksens`, the key and mouse speeds, `mouseMoveSupport`, `offsetMode`, `smooth ...`, `rotLocalSpace`, `stepFactor` |
| `mirv_input mem store\|use\|remove\|print\|clear\|save\|load ...` | Named views; `save` and `load` use HLAE's XML |
| `mirv_colors glow t\|ct <colour>` | One team's colour of `glow RRGGBB RRGGBB`. `<colour>` is `default`, `red`, `green`, `blue`, `yellow`, `cyan`, `magenta`, `white`, `black` or `<r> <g> <b> <a>`; a colour turns the x-ray colours on, as `glow` does |
| `mirv_colors trails t\|ct <colour>`, `trails width <f>` | The grenade trails x-ray shows: one team's colour, alpha included, and their width (default 1.0) |
| `mirv_colors smokes t\|ct <colour>` | One team's smoke colour, from the next smoke on. `<colour>` is `default`, a name or `<r> <g> <b>` |
| `mirv_colors teamid t\|ct <colour>` | One team's colour of the team ids over the players' heads, which CS2 shows in team colours with `cl_teamid_overhead_colors_show 0` (else each player's own) |
| `mirv_streams record name <path>`, `record fps <fps>`, `record start`, `record end` | Record takes into `<path>/take0000`, `take0001` and on, with `host_framerate` at `<fps>` while recording |
| `mirv_streams record screen enabled 0\|1`, `settings <name>`, `name <name>` | Whether the screen records, and how; see [Recording](#recording) |
| `mirv_streams record startMovieWav 0\|1` | Whether the take records the game's audio to `audio.wav` (1, the default) |
| `mirv_streams settings add ffmpeg <name> "<options>"`, `settings print` | An FFmpeg setting with HLAE's `{QUOTE}`, `{AFX_STREAM_PATH}` and `{AFX_OUTPUT_FILE}`, next to HLAE's `afxFfmpeg*` presets and `afxClassic` (TGA images, the default) |

`cam`, `path`, `time`, `exec` and `glow on|off` have no HLAE counterpart in CS2. `default` gives a colour back to the game.

### Keyboard and mouse

While the free camera is on, it takes HLAE's keys from the game (by their place on a US keyboard); other keys still reach the game. It waits while the console is open, the game window isn't focused or no frames are drawn (out of the map), and it holds the mouse in the window.

| Key | What it does |
| --- | --- |
| `W` `S`, numpad `8` `2` | Forward, back |
| `A` `D`, numpad `4` `6` | Left, right |
| `R` `F`, numpad `9` `3` | Up, down |
| Arrow keys | Look that way |
| `X` `Z`, numpad `.` `0` | Roll |
| `PageDown` `PageUp`, numpad `1` `7` | Widen, narrow the FOV |
| `+` `-`, numpad `+` `-` | Faster, slower (by `stepFactor` twice) |
| `Home`, numpad `5` | Level the view, FOV 90 and normal speed |
| `Esc` | `mirv_input end` |
| `Ctrl` | Once it is up, the next key goes to the game |
| Mouse | Look around. With `mirv_input cfg mouseMoveSupport 1`, the left button and the mouse move forward and sideways, the right button up and sideways, and the wheel zooms |

### Recording

The screen recording is a Vulkan layer inside `liboacam.so`. Turn it on next to `LD_PRELOAD`, with `oacam_layer.json` in the same folder as the library:

```
LD_PRELOAD=/path/to/liboacam.so VK_LAYER_PATH=/path/to VK_INSTANCE_LAYERS=VK_LAYER_oacam_capture %command% -insecure
```

While a take records, every frame the game presents goes to FFmpeg (`OACAM_FFMPEG` picks the binary, else `ffmpeg` from `PATH`), and `host_framerate` makes each frame the same step of game time, so the video is frame-exact however slowly the game renders. When the game presents an image again without drawing it, the take repeats the last frame instead. For example, 60 fps H.264 into `/tmp/rec/take0000/video.mp4`:

```
mirv_streams record name /tmp/rec
mirv_streams record fps 60
mirv_streams settings add ffmpeg h264 "-c:v libx264 -crf 18 -pix_fmt yuv420p {QUOTE}{AFX_STREAM_PATH}/video.mp4{QUOTE}"
mirv_streams record screen settings h264
mirv_streams record screen enabled 1
mirv_cmd addAtTick 1000 mirv_streams record start
mirv_cmd addAtTick 1640 mirv_streams record end
```

The screen is what the game shows, HUD included. For the camera view alone, run this before the take (the `cl_hud_telemetry_*` ones are saved settings):

```
cl_drawhud 0; cl_drawhud_force_deathnotices 0; cl_drawhud_force_radar 0; cl_drawhud_force_teamid_overhead 0; spec_show_xray 0; cl_trueview_show_status 0; cl_hud_telemetry_frametime_show 0; cl_hud_telemetry_ping_show 0; cl_hud_telemetry_net_misdelivery_show 0; cl_hud_telemetry_net_quality_graph_show 0; cl_hud_telemetry_serverrecvmargin_graph_show 0
```

With `record startMovieWav 1`, the take's `audio.wav` is the game's own: liboacam runs `startmovie <key> wav framerate <record fps>` and `endmovie` with the take, as HLAE does (the console refuses them: CS2 keeps them for development), and opens the game's `<key>.wav` as the take's file. The game mixes it frame by frame, so it keeps time with the video. It needs a sound device: on a machine without one (the game logs `Device Sampling Rate: 0`), start CS2 with `SDL_AUDIO_DRIVER=dummy`. Each take leaves an empty folder in `game/csgo/movie`.

HLAE's other streams (normal, depth, HUD on black) and its samplers need more of the renderer and are not ported yet.

## What's next

[PORT.md](PORT.md) lists the rest of HLAE's CS2 side in the order we plan to port it. Anything HLAE draws or records through Direct3D 11 needs a Vulkan rewrite on Linux, so HLAE's other recording streams and the in-game campath drawing come last.

## Licence

MIT, see [LICENSE](LICENSE). Parts are ported from HLAE, which is also MIT; its notice is in [THIRD_PARTY.md](THIRD_PARTY.md).
