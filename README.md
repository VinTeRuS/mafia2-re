# mafia2-re

[Русский](README.ru.md) | English

Native Android port of Mafia II (2010). Not an emulator and not Wine: `pc/mafia2.exe` is statically recompiled from
x86 to C, built for arm64 and run on top of my own Win32/D3D9 layer (SDL2, DXVK). The game's physics is the real
PhysX 2.8.3 and APEX, recompiled the same way.

> **The project is at a very early stage.** This is a first test build, not a finished port: expect crashes, graphics
> glitches, slowdowns and lost progress. Frequent commits and quick fixes, things will break and get rewritten.

News of the port (and my other ports) on Telegram: **[t.me/vinterusports](https://t.me/vinterusports)**.

## Status

- The whole game runs: intro videos, menus, new game and saves, the story missions, the city, driving, shooting,
  cutscenes with subtitles, sound and music. The DLC episodes (Jimmy's Vendetta, Betrayal of Jimmy) start too.
- Touch controls change with the situation (on foot, in a car, in menus) and hide during videos, with gas/brake
  buttons in a car and optional gyro aiming. Gamepads work (Xbox, PlayStation and other Android pads), and a
  USB/Bluetooth mouse can turn the camera freely ("Mouse capture").
- Settings (gear button, four tabs): resolution, texture quality, FPS limit, game graphics preset, battery saver,
  button size and opacity, button labels, vibration, camera speed, invert Y, aim hold/toggle, gyro aim, car steering
  with a stick or two buttons, touch as a gamepad (all touch controls go to the game as one gamepad: a small stick tilt walks, the camera drag is the right stick), invert gyro, screen 16:9 or stretched, cloth physics, mouse capture, GPU driver, renderer (standard or for old GPUs),
  interface language, game language (English by default
  when the English text and speech, an English install's `pc/sds_en`, are there; Russian otherwise), voice (English speech with Russian text: the
  fan pack's `sds_ru` copied as `pc/sds_ru_en`). The DLC episodes keep the language of their own files.
- Developed on a Pixel 6 (Mali-G78); players run it on many Adreno and Mali phones. On Adreno the bundled Turnip
  driver (Mesa) is used. Old Mali drivers (r38, Vulkan 1.3.219, e.g. Mali-G57/G68/G715) switch to DXVK 1.9.2 by
  themselves from the second start (DXVK 2 draws garbage there).
- Phones whose driver only has Vulkan 1.1 or 1.2 (older Mali, PowerVR) run with DXVK 1.9.2, which the APK also
  carries. A custom Vulkan driver (PanVK for Mali, a Turnip build for Adreno) can be loaded in the gear menu →
  System → GPU driver, as a `.so` or a driver `.zip`.
  With **Built-in** selected, tap either arrow on that row and choose a compatible ZIP without extracting it.
  If you saved it to Downloads with [Driver Driver](https://github.com/chosen-man/driver-driver/blob/main/docs/start/en.md), look in the creator’s folder under `Driver Driver`.
  With **Custom** selected, either arrow **removes the installed copy** and switches back to the built-in driver.
  The original ZIP stays in place. Restart the game after either change.
- Known problems: heavy scenes (the city at night, big fights) drop frames; rare 1-2 s freezes on some Mali phones;
  no multiplayer yet.

## Performance and weak phones

This is a 2010 PC game that was never made for phones, and the port runs it without the original source code: every
x86 instruction of a 22 MB exe is translated to C, D3D9 goes through DXVK to Vulkan, PhysX and APEX run recompiled
on the CPU. The game issues 3 000-5 000 draw calls a frame and simulates a whole city on 2-3 CPU cores; on a phone
both the CPU and the GPU are at their limit.

- On a Pixel 6 the game's built-in benchmark gives about 35 fps on average, with drops to 15-20 fps in heavy scenes.
  After 10-15 minutes the phone heats up and gets ~20% slower.
- **On weaker phones the game may run badly or not start at all.** Roughly: a phone slower than a Pixel 6 (older or
  mid-range chips, less than 8 GB of RAM) will likely be unplayable, and devices with 4-6 GB of RAM may crash from
  running out of memory. Lower the resolution, textures and the game graphics preset in the settings first.
- Other GPUs (PowerVR, Xclipse) are untested and may show bugs no one has seen yet. Reports with the phone model and
  the logs are welcome.

### Options in `mafia2re.ini`

Most settings are in the gear menu. A few more go into `Android/data/com.mafia2re.game/files/mafia2re.ini`:

- `vulkan_driver = system`: on Adreno, the phone's own Vulkan driver instead of the bundled Turnip.
- `turnip_debug = 0`: Adreno 8xx back to Turnip's faster GMEM mode (Adreno 840 uses it by default; may show broken
  graphics on other 8xx); `turnip_debug = noubwc`: if screen recordings or screenshots show garbage.
- `lod_distance = N`: detail distance in percent of the graphics preset's (default 90 on phones, 100 = the game's).
- `input_log = 1`: logs each second the mouse and gamepad input the game received (for camera or aiming bugs).
- `fps_pacing = 0`: with "FPS limit: None" the game shows frames at an even 30 when it cannot keep 60 (smoother than
  25-40); this turns that off.
- `pad_mapping = ...`: your own SDL mapping (the part after `guid,name,`) for a generic gamepad the automatic one gets
  wrong; `input_log = 1` logs which raw axes and buttons the pad sends.
- `decode_threads = N`: cores used to decode DXT textures on GPUs without DXT support (Mali, PowerVR; default 4).
- `dxvk_compiler_threads = N`: caps DXVK's shader compiler threads (default 0 = DXVK's own count).
- Mods: files put under `Mafia II/mods/` with the game's folder layout (e.g. `mods/pc/sds/...`) are used instead of
  the game's own, which stay untouched (delete `mods/` to undo). `.lua` files in `Mafia II/mods/scripts/` run in the
  game's Lua after every mission load (like ScriptHook scripts, without ScriptHook's own functions; errors go to
  `mafia2-native.log`). `mod_keys = F1 F2 G` adds a touch button for each key a mod uses.
- Saves from another phone or a backup: put the `.dat` files into `Android/data/com.mafia2re.game/files/save_import/` or into a `save_import` folder inside the game folder (`Mafia II/save_import/`, easier to reach with the Files app);
  the next start copies them into the game's save folder.
- `city_density = N`: ambient cars around the player in percent (default by the graphics preset: 50/75/100).
- `dxvk_config = dxvk.numCompilerThreads = 4`: fewer shader compiler threads.

## Installing

Android 10+, arm64.

1. Copy your installed game folder (`pc`, `edit`; `pc/jre` and `Redist` aren't needed) to
   `Internal storage/Android/data/com.mafia2re.game/files/game` or to `Internal storage/Mafia II`.
2. Next to it, a `physx` folder with `PhysXCore_283.dll` and `NxCooking_283.dll` (PhysX 2.8.3), taken from the
   PhysX installer the game ships in `Redist` (for example with 7-Zip).
3. Install the APK and start it.

The APK has no game files in it: you need your own copy of the game.

## Reporting bugs

**Every report must include the logs**, otherwise it can't be fixed. After the problem happens, take these two files
from `Internal storage/Android/data/com.mafia2re.game/files/` and attach them to the issue:

- `mafia2-native.log` (and `mafia2-native.prev.log` if the game crashed and you restarted it)
- `app_process64_d3d9.log`

Also write your phone model, the port's version, and what you saw (a screenshot helps for graphics problems).

## Game version

GOG Mafia II (the 2010 original, not the Definitive Edition), `pc/mafia2.exe` (sha256 in `re/target.sha256`). Other
builds won't work.

## What's in the repo

My own code: the Win32/D3D9/DirectSound host (`src/native`), the Android app (`android/`, Java: touch controls and
settings), build and test scripts (`tools/`) and the shared recompiler (`third_party/recompkit`, a link to recompkit, a separate private repository). Hand-written replacements
for a few hot game functions are checked against the original machine code (`tools/difftest`). No game files and no
recompiled game code: that code is generated from your own copy of the game at build time.

## Building (rough)

Linux, Python 3 with `capstone` and `pefile`, the Android NDK and SDK build-tools, the game installed at
`~/mafia2-re-data/game`, a Ghidra function list of the exe in `re/decomp/functions.csv`.

1. `sh tools/regen_main.sh` generates C from the game (settings in `tools/recomp/game.py`); run it twice the first
   time. `tools/regen_extra.sh` does the same for PhysX and APEX.
2. `make -C src/native -j4` for a desktop (Linux) build; `tools/run-input.sh` runs it headless with scripted input.
3. Android dependencies (SDL2, DXVK, a Bink-only FFmpeg) in `~/mafia2-re-data/android-*`, then
   `make -C src/native -j4 PLATFORM=android` and `android/build-apk.sh` give `build/apk/mafia2.apk`.

`tools/autoplay.sh` plays a scripted scenario on a connected phone (for example the game's built-in benchmark,
`tools/autoplay/builtin_bench.txt`) and collects the log and screenshots.

## Credits and forks

Port author: **VinTeRuS** (https://github.com/VinTeRuS). If you fork this project, share the port, publish a build
of it or use its code (the host, the recompiler, the Android app, any part of it), you **must**:

- credit the author of the original port (VinTeRuS) and link this repository: https://github.com/VinTeRuS/mafia2-re,
  in your README, release notes and in the app's description;
- say clearly which changes are yours, and not present the port or its parts as your own work;
- not sell builds or put them behind a paywall;
- not add game files or code generated from the game to your fork or builds.

DXVK: the Android fork of DXVK (zlib license) shared by my ports, https://github.com/VinTeRuS/dxvk.

Bundled Vulkan drivers for Adreno: Mesa's Turnip (MIT license), and for Adreno 8xx Turnip T30 by Mr_Purple_666
(https://github.com/MrPurple666/purple-turnip).

## Legal

The repository has no game files and no code generated from them, and the port does not bypass any DRM: you need
your own bought copy of Mafia II. Mafia II is a trademark of Take-Two Interactive; this project isn't affiliated with
Take-Two, 2K or Hangar 13.
