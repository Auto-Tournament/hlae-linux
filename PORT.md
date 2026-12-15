# Porting HLAE's CS2 side to Linux

`liboacam.so` is the start: HLAE's SetUpView camera override and its
`ExecuteClientCmd` call, found again in the Linux `libclient.so`. This is the
rest of `AfxHookSource2` (about 21,000 lines) and the shared code it uses,
in the order that pays off first.

Source: https://github.com/advancedfx/advancedfx, MIT (see THIRD_PARTY.md).

## What it takes on Linux

- **Hooks.** HLAE uses Microsoft Detours and byte patterns in `client.dll`.
  Here: an `LD_PRELOAD` library, patterns found again in the Linux
  binaries, and our own small patcher (inline jumps or call-site patches,
  like the SetUpView one). The vtable slots match HLAE's (`IsPlayingDemo`
  is slot 42 on both), except in classes with a virtual destructor: Linux
  has two destructor slots where Windows has one, so the slots after it are
  one higher (CDemoPlayer's `GetDemoTick` is 4 here, HLAE's 3).
- **Interfaces.** HLAE gets engine interfaces from `CreateInterface`. The same
  exports exist in the Linux `.so` files, so `dlsym` gives them to us.
- **Rendering.** Everything drawn or recorded goes through Direct3D 11 on
  Windows (`RenderSystemDX11Hooks.cpp`, 6,500 lines). Linux CS2 renders with
  Vulkan, so those parts are rewrites, not ports.

## Order

1. **Console commands in the game.** Started (2026-11-16): `mirv_campath` is registered through `ICvar::RegisterConCommand` (slot 42) and shares the UDP handler. The next `mirv_*` commands reuse `console_cmd`.
   `mirv_cmd` (2026-12-14): all of `shared/CommandSystem.cpp` except `addCurves` and formatted commands, in `cmdsched.h`. The tick is `GetDemoFile()->GetDemoTick()` plus the interpolation amount, the time is curtime, as in HLAE.
   HLAE's names (2026-12-14): `mirv_input` and `mirv_colors` are console commands too, and every `mirv_*` name also works over UDP next to the old one. One callback serves all of them: the engine passes the callback object, which carries the name.
   Register `mirv_*` commands with the
   engine's `ICvar`, so everything below runs from the console, cfgs and binds,
   as well as from our UDP port.
2. **mirv_campath.** Done (2026-11-16): `campath.h`, driven over the UDP port (`campath add/enable/clear/print/save/load`), HLAE's XML. Rotation is squad, HLAE's default sCubic.
   HLAE's words (2026-12-14): `campath_console` takes `enabled`, `edit start [abs <t> | delta±<s>]` and quoted file names, as cfgs and `mirv_cmd` schedules send them. Still to port: `draw`, `remove`, `select`, `offset`, `hold` and the other `edit`s.
   `shared/CamPath.cpp` and `shared/MirvCampath.cpp`: keyframes,
   cubic interpolation, save and load. It's plain C++ and ports almost as is. It
   plugs into the SetUpView override we already have.
3. **mirv_input and mirv_camio.** A free camera, plus camera import and export.
   `mirv_input` done (2026-12-14): all of `shared/MirvInput.cpp` in `input.h` (`camera`, `end`, `position`, `angles`, `fov` and `fov real`, `cfg`, `mem`), with HLAE's keys and mouse from SDL3's event filter, the console's state from SDL's text input (HLAE's `IGameUIService::Con_IsVisible`, slot 25, is always false here) and the view's size from the CViewSetup. `fly` is its camera with constant rates on top. Still to port: `mirv_camio`.
4. **mirv_fov, mirv_time.** Small. They need the game clock and the FOV hook.
5. **Game-side looks:** `mirv_deathmsg`, `mirv_replace_name`, `mirv_colors`,
   `mirv_glow`, `mirv_noflash`, `mirv_viewmodel`, `mirv_sky`, `mirv_fix`. Each one
   needs its own patterns found again in the Linux binaries.
   `mirv_colors glow` done (2026-12-14) on the x-ray colour hook (`glow`), which is HLAE's setGlowColor hook.
   `mirv_colors trails`, `smokes` and `teamid` done (2026-12-14), all tested in game (2026-12-15): DrawStuff (inline jump and trampoline) colours the trail the game makes, where HLAE makes its own; ApplySmokeProps (vtable slot) and RenderSmokes with the render context's Lock and Unlock (slots 32, 33) for the smokes; libpanorama's CLayoutFile::LoadFromFile and CStylePropertyWashColor's Parse and Clone (slots 7, 2) for the team ids. The wash colour sits at +0x0c on Linux, not +0x10.
6. **Entities and events:** `mirv_listentities`, the game event hooks, the schema
   system.
7. **mirv_streams** (recording passes, depth and matte): a Vulkan rewrite.
   `mirv_streams record screen` done (2026-12-15), in `streams.h` and `capture.c`: a Vulkan layer in the same library copies each presented swapchain image to host memory and pipes it to FFmpeg, with HLAE's command line, presets and replacements; `record fps` sets `host_framerate` while recording. Tested in CS2 (2026-12-15): 960x540 takes at 30 fps, also started and ended by `mirv_cmd addAtTick`; FFmpeg runs without the game's `LD_PRELOAD` and `LD_LIBRARY_PATH`. On Mesa Dozen, CS2 sometimes presents an image again without drawing it (its log says "looped for 21 iterations without a present event"), so a take repeats the last frame when an image comes back unchanged. `record startMovieWav` done (2026-12-15): the game's `startmovie <key> wav framerate <fps>` (without `framerate` the movie steps the game at 30 fps, whatever `host_framerate` says) and `endmovie` through ICvar's FindCommand and DispatchConCommand, and libc's `open`, `fopen` and old `__xstat` calls on `<key>.wav` sent to the take's `audio.wav` (HLAE hooks CreateFileW and GetFileAttributesExW). Tested in CS2 (2026-12-15) with `SDL_AUDIO_DRIVER=dummy`: 44.1 kHz stereo, as long as the movie's frame count. On Dozen the game's movie skips the frames CS2 presents without drawing, so the WAV is that much shorter than the video (291 of 300 frames in a 10 s take). Next: the normal stream before the UI, the HUD on black, depth and samplers.
8. **Drawing the campath in the game** (`CampathDrawer`): Vulkan.
9. **mirv_script** (HLAE's Rust/JS scripting) and ReShade.
