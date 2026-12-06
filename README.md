<p align="center"><img src="docs/banner.png" alt="the game's canyon sky: red mesas under a ringed cartoon sun"></p>

<h1 align="center">Taz: Wanted — Native PC Recompilation</h1>

<p align="center"><b>The 2002 PC game, statically recompiled from x86 to C and rebuilt as a modern 64-bit program for Windows and Linux, Steam Deck included</b><br>
widescreen · HD textures · ink outlines and shadows · controller support · camera options · built from your own disc</p>

<p align="center">
<a href="https://github.com/antonio-padalino/taz-wanted-recomp/releases/latest"><img src="https://img.shields.io/github/v/release/antonio-padalino/taz-wanted-recomp?color=ff8c42" alt="latest release"></a>
<img src="https://img.shields.io/badge/platform-Windows%20x64%20%7C%20Linux-38b6ff" alt="Windows x64 and Linux">
<img src="https://img.shields.io/badge/Steam%20Deck-60%20fps-b67cff" alt="Steam Deck: 60 fps">
<img src="https://img.shields.io/badge/license-MIT-3ddc97" alt="MIT license">
</p>

*Taz: Wanted* (Blitz Games, Infogrames, 2002) sends the Tasmanian Devil on the run from Yosemite
Sam's zoo, spinning through the zoo, a city, the Wild West and Tasmania and tearing down his own
wanted posters. It was built for Windows 98 to XP: Direct3D 8, DirectInput joysticks and a 4:3
screen. Here it runs **without emulation**: every function of the original `TAZ.EXE` (and its
Bink video DLL) is translated to C by the lifter in `tools/`, and a runtime in `runtime/` stands
in for Windows, Direct3D 8 (through DXVK), DirectInput and DirectSound. The same code also builds
as a native Linux program (SDL2 and DXVK-native), with a controller-friendly launcher and
one-step setup for the Steam Deck.

On top of the faithful port comes a refresh that keeps the game's cartoon look:

| | Original (2002) | This recompilation |
|---|---|---|
| Platform | 32-bit Windows 98 to XP | 64-bit Windows and Linux, Steam Deck included (60 fps at 1280x800) |
| Screen | 4:3 | any resolution, Hor+ widescreen with the HUD and menus kept 4:3 |
| Edges | aliased | up to 8x MSAA, FXAA, alpha-to-coverage, 16x anisotropic filtering |
| Textures | as shipped | AI-upscaled 4x (Real-ESRGAN), made locally from your disc |
| Look | Cartoon Lighting / Outlines | cel-shaded ink outlines, character shadows; F9 effects menu with presets Original, Clean, Modern and Retro: rim light, ambient occlusion, bloom, CRT scanlines... |
| Camera | fixed distance, "string" camera | distance, field of view, follow mode and look up / down on the right stick, in the F9 menu |
| Controllers | DirectInput joysticks | Xbox pads and the Steam Deck through XInput, keyboard and pad together, the game's own pad icons |
| Display | fullscreen or windowed | windowed, borderless or exclusive fullscreen; frame cap or vsync |
| Launch | `config.exe` | a new launcher for every setting and both players' controls; a controller-friendly one on the Deck |

This repository contains **code only**: no game code or data, and no game art apart from the
banner above (one of the game's sky backgrounds). You need your own copy of the original PC disc;
the setup builds everything from it.

## Quick start (Windows)

1. Install [Python 3.10+](https://www.python.org) and [MSYS2](https://www.msys2.org). In an MSYS2
   shell, install the compiler and build tools:

   ```sh
   pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-zlib mingw-w64-ucrt-x86_64-libiconv
   ```

2. From this folder, point the setup at your disc: an image (`.bin`/`.cue`/`.iso`) or the
   mounted CD drive.

   ```sh
   python setup_game.py --disc path/to/TazWanted.cue --shortcut
   ```

   It extracts the disc, recreates the installed game, analyses and lifts `TAZ.EXE` to C,
   builds it, fetches DXVK and publishes the result to `play/` (about 5 minutes; reruns skip
   finished steps). `--shortcut` adds a Desktop shortcut.

3. Play: `play/launcher.exe` (settings, then Play). F9 in game opens the effects / camera menu.

Optional: HD textures (Real-ESRGAN upscales of the game's own textures, which never leave your
PC) are made with `tools/hd_textures.py` after collecting the textures with the level tour; see
"Level tour" and the HD textures entry under "Graphics enhancements".

## Quick start (Linux and Steam Deck)

SteamOS has no compiler, so for a Steam Deck you build on any Linux PC (WSL2 Ubuntu on Windows
works too) and copy the result over.

1. Install Python 3.10+, GCC, CMake, Ninja and the SDL2 and zlib development files:

   ```sh
   sudo apt install python3-venv gcc cmake ninja-build libsdl2-dev zlib1g-dev    # Debian, Ubuntu
   sudo pacman -S python gcc cmake ninja sdl2 zlib                               # Arch
   ```

2. From this folder, point the setup at your disc (`--deck` sets the game to 1280×800 with
   player 1 on the first controller):

   ```sh
   python3 setup_game.py --disc path/to/TazWanted.cue --deck
   ```

   The same steps as on Windows build the native Linux version and assemble `dist/TazWanted`:
   one self-contained folder with the game, the launcher and DXVK-native.

3. Copy `dist/TazWanted` where you want it (on a Deck, e.g. `~/Games/TazWanted`), then from
   that folder run `./add_to_steam.sh` once to add it to Steam, or `./taz.sh` to play.

In Steam's Game Mode the game opens a controller-friendly launcher (Play, Settings, Quit); add
`--play` as the shortcut's launch option to skip it. L3 + R3 open the effects / camera menu. See
"Linux and Steam Deck" for details.

| Key | |
|---|---|
| F9 (pad: both sticks, L3 + R3) | effects and camera menu (the game gets no input while it is open; choices are saved) |
| Page Up / Page Down (pad: right stick) | look up / down |
| game controls | set per player in the launcher: keyboard, controller, or both |

## Under the hood

The rest of this page is the technical record: what the game is made of, how it is
recompiled, and what each part of the refresh does.

### Target

| | |
|---|---|
| Binary | `TAZ.EXE` (disc root; the installer does not copy it), built 2002-07-22 with MSVC |
| Arch | x86 (i386), image base `0x400000`, entry `0x5DC977` |
| Code | `.text` ≈ 2.0 MB, 5,716 functions (Ghidra), no packer or DRM wrapper detected |
| APIs | Direct3D 8 (COM, via `Direct3DCreate8`), DirectInput 8, DirectSound, Bink, Win32 |
| Data | `Paks/*.pc` (625 files, 807 MB), `Videos/*.bik`, `binkw32.dll` — from `SETUP/DATA*.CAB` |

### Toolchain

- **MSYS2 UCRT64**: GCC, CMake, Ninja (and zlib, libiconv for unshield).
- **unshield 1.6.2**: `setup_game.py` builds it from source into `third_party/unshield` when none
  is installed (with `-std=gnu17`: GCC 16's default C23 breaks it).
- **Ghidra 12.1.4** with JDK 21 (Temurin): only for research (`tools/ghidra_scripts/Decompile.java`).
  The build no longer needs it: its function entry points are kept as addresses in
  `config/taz_seeds.txt`, and `analyze.py` with those seeds reproduces the Ghidra-seeded
  `cfg.json` byte for byte.

### Pipeline

What `setup_game.py` runs, step by step:

```sh
# 1. Disc image -> files (raw .bin or .iso)
python -I tools/iso_list.py game/disc/TazWanted.bin --extract game/disc_files

# 2. InstallShield cabinets -> installed game layout
unshield -d game/installed x game/disc_files/SETUP/DATA1.HDR
.venv/Scripts/python -I tools/make_install.py

# 3. Disassembly + control-flow recovery -> analysis/cfg.json (and the Bink DLL's)
.venv/Scripts/python -I tools/analyze.py game/disc_files/TAZ.EXE --seeds config/taz_seeds.txt
.venv/Scripts/python -I tools/analyze.py game/c_drive/TazWanted/binkw32.dll \
    --seeds none --out analysis/binkw32/cfg.json
.venv/Scripts/python -I tools/analyze.py game/disc_files/TAZ.EXE --seeds config/taz_seeds.txt --dump 0x5e908c
```

`config/taz_seeds.txt` came from a Ghidra auto-analysis (`ExportAnalysis.java`, `--ghidra
analysis/functions.csv`); without seeds, recursive descent alone finds 6,720 of the 7,331 functions.
For DLLs, exports are seeds and the relocation table gives the exact set of code pointers
(no float lookalikes), so `binkw32.dll` reaches 96% coverage without Ghidra.

Python deps: `python -m venv .venv && .venv/Scripts/python -m pip install -r requirements.txt`.

### Tools

- `tools/iso_list.py` — list / extract files from a raw MODE1/2352 CD image.
- `tools/ghidra_scripts/ExportAnalysis.java` — export function boundaries and IAT slots.
- `tools/analyze.py` + `tools/recomp/` — PE loader and CFG recovery:
  - recursive descent from the entry point, Ghidra's functions, and every call target;
  - MSVC switch tables (`cmp`/`ja`, `and`-masked, two-level byte index, `push N; pop reg` bounds);
  - import calls, tail calls, `jmp [global]` / `.data` dispatch-table thunks;
  - non-returning functions (fixpoint over `ExitProcess`, `RaiseException`, …);
  - address-taken code (vtables, callbacks, SEH handlers) from imm32 operands and data
    pointers, validated by trial decoding to reject float constants and other data.

### CFG pass results (`TAZ.EXE`)

| | |
|---|---|
| Functions | 7,097 (Ghidra 5,716 + 1,381 found via pointers) |
| Agreement with Ghidra | 5,685 / 5,716 identical body size; differences reviewed (shared CRT asm tails) |
| Instructions / blocks | 541,098 / 74,603, zero decode errors |
| Code coverage | 89.1% of `.text`; the rest is padding and unreferenced static-library code (e.g. DXErr8) |
| Switch tables | 381 (11 two-level; 102 sized heuristically) |
| Unresolved jumps | 16 — CRT SEH/C++ EH machinery and `memcpy`/`memmove` (to be replaced natively) |

Notes for the lifter: code uses 3DNow! paths (`femms`), indirect calls are common (3,047),
and 234 address-taken targets are block starts inside functions (SEH filters/handlers).

### Lifter and runtime

```sh
# 5. Lift both modules to C (gen/, ignored by git). --stop stubs out functions; omit --all to
#    lift only what is reachable from the exe's entry point and the given function-pointer tables.
.venv/Scripts/python -I tools/lift.py game/disc_files/TAZ.EXE --all \
    --module game/c_drive/TazWanted/binkw32.dll:analysis/binkw32/cfg.json

# 6. Build with MSYS2 UCRT64 (≈45 s for the whole game on 16 cores)
PATH=/c/msys64/ucrt64/bin:$PATH cmake -S . -B build -G Ninja
PATH=/c/msys64/ucrt64/bin:$PATH cmake --build build

# 7. Recreate the installed layout (hard links, once), then run. The runtime loads your
#    TAZ.EXE into guest memory at startup; extra arguments are appended to the guest command line.
.venv/Scripts/python -I tools/make_install.py
RECOMP_TRACE_IMPORTS=1 ./build/taz.exe game/disc_files/TAZ.EXE
```

#### Emulated environment

The runtime recreates what the installer and `TazLauncher.exe` would have set up, without
touching the host system:

| | |
|---|---|
| Command line | `D:\TAZ.EXE Launched` — `WinMain` refuses to start without the launcher's `Launched` |
| Registry | in-memory (`runtime/advapi32.c`), seeded with `HKLM\Software\Infogrames\TazWanted\Release\Location = C:\TazWanted`; the host registry is never read or written |
| `C:` | `game/c_drive` (override: `RECOMP_C_ROOT`); `C:\TazWanted` is built by `make_install.py`, including `TAZ.EXE` (copied from the CD by the real installer) |
| `taz.dat` | the settings file `config.exe` writes; `make_install.py` creates a default one (640×480×32, max draw distance, default controls, UK English). Without it the draw distance is 0 and fog covers everything; with zeroed control blocks no keys are bound. Layout: see `default_taz_dat()` (delete the file and rerun to regenerate) |
| `D:` | the CD, `game/disc_files` (override: `RECOMP_CD_ROOT`), read-only, drive type CD-ROM, label `TazWanted` (the disc's Joliet label, as Windows reports it; the game's case-sensitive CD check fails on the ISO 9660 `TAZWANTED`) |
| Threads | real host threads, each with its own `Ctx`, guest stack and TEB (TLS slots at `fs:[0xE10]`); critical sections, mutexes, events and `Interlocked*` map to host primitives |
| Windows | real host windows; a trampoline calls the guest window procedure for scalar messages and `WM_(NC)CREATE` (with a 32-bit `CREATESTRUCT`), everything else goes to the host `DefWindowProc` |

`runtime/overrides.c` replaces guest functions with native code: `OVERRIDE(005DD310) { ... }`
makes the lifter skip that function (currently the CRT `memcpy`/`memmove`, whose hand-written
jump tables also defeat static analysis). `tools/xref.py <exe> <addr>...` finds code referencing
an address, which is how the registry key, the `Launched` check and the CD check were found.

- `WRAP(address)` at line start in a runtime file: `lift.py` still lifts that function, as `lifted_XXXXXXXX`, and the runtime's `f_XXXXXXXX` runs code around it (`OVERRIDE` replaces it outright).
- `tools/recomp/lift.py` — x86 → C: one C function per guest function, `goto` for branches,
  `switch` for jump tables, x87 on a `double` register stack. Unsupported instructions become
  `unimplemented()` traps and are counted in the lifter's output.
- `runtime/recomp.h` — the contract with generated code: `Ctx` registers, lazy flags, guest
  memory macros (`RAM + addr`), ALU/shift/string/x87 helpers.
- `runtime/main.c` — reserves the 4 GB guest space, loads and checks `TAZ.EXE`, builds TEB/PEB,
  reports crashes with the guest function/block and registers.
- `runtime/services.c` — indirect-call dispatch, import calls, error traps, CPUID (Pentium III
  class *without* MMX/SSE/3DNow!, so dispatched libraries take the x87 paths).
- `runtime/heap.c`, `runtime/kernel32.c` — guest heap/VirtualAlloc and the KERNEL32 imports.
  Implement an import with `IMPORT(DLL, Name) { ... RETURN_STDCALL(nargs, value); }`; the lifter
  finds it automatically. Missing imports stop the program with their name.

### DirectX shims

The game's DirectX objects are host COM objects wrapped for the guest (`runtime/com.c`): each
appears as a small guest object whose vtable entries are native method addresses
(`0xFFE00000+`), dispatched by `call_indirect`.

- **Direct3D 8** → DXVK's 64-bit `d3d8.dll` (Windows only ships a 32-bit one). Download DXVK
  3.1.1 into `third_party/dxvk/` (git-ignored); `RECOMP_D3D8=<path>` selects another backend.
  `tools/gen_com.py d3d8` generates all 250 method thunks (`runtime/d3d8_thunks.c`) from MinGW's
  `d3d8.h`; `runtime/d3d8.c` hand-writes those that need real translation (device creation /
  `D3DPRESENT_PARAMETERS`, buffer and surface locks via guest staging memory, `Present`, ...)
  and `runtime/d3d8_enhance.c` the graphics enhancements (see [Graphics enhancements](#graphics-enhancements)).
- **DirectInput 8** → host `dinput8.dll` (`runtime/dinput8.c`, hand-written: data formats,
  buffered data and enumeration callbacks need 32↔64-bit translation).
- **DirectSound 8** → host `dsound.dll`. `tools/gen_com.py dsound` generates 77 of the 111
  methods of the 7 interfaces used; `runtime/dsound.c` hand-writes buffer creation
  (`DSBUFFERDESC` holds a pointer), `Lock`/`Unlock` (guest shadow buffers, two regions on
  wrap-around), notification positions and the unsupported FX paths. `IDirectSound`/`IDirectSoundBuffer`
  share the `…8` vtables because native DirectSound returns the same object for both.
  Wrappers are found by host pointer; one of another type at the same address is stale (COM
  reference counts are per object, so releasing a buffer frees its `IDirectSoundNotify` too,
  and DirectSound reuses the address) and is replaced — before this fix the game could get a
  dead buffer wrapper for a new notify interface, call `GetCaps` instead of
  `SetNotificationPositions` and crash starting a streamed sound.
- **Bink**: the game's own `binkw32.dll` is recompiled as a second module (see below).

#### Multiple modules

`lift.py --module PATH:CFG` lifts DLLs alongside the exe into one program:

- imports one lifted module takes from another (the game's 9 `_Bink…` imports) become direct
  calls; their IAT slots hold the real export addresses, so calls through registers work too;
- `gen/modules.c` describes each module (base, size, timestamp, entry, exports); the runtime
  maps each at its preferred base (no relocation: `binkw32.dll` is at `0x30000000`, so the
  guest heap ends there), fills all IATs, and runs each DLL's `DllMain` before the exe's entry;
- `GetModuleHandle`/`GetProcAddress`/`GetModuleFileName` know the lifted modules, and
  *virtual modules* let guest code `LoadLibrary` DLLs the runtime emulates (Bink loads
  `DSOUND.DLL` itself and gets `DirectSoundCreate` from the DirectSound shim).

Bink takes its non-MMX code paths (our CPUID reports no MMX), so its 4,166 MMX instructions
stay unlifted traps without being reached.

`tools/gen_com.py` is generic: it resolves the header's `LP…` typedefs, reads IIDs from
`DEFINE_GUID`, and refuses to generate thunks for structs with pointers (they must be listed
as hand-written), so a 32/64-bit layout mismatch cannot slip through silently.

Debug switches (environment variables):

| | |
|---|---|
| `RECOMP_FULLSCREEN=1` | use the game's fullscreen mode (default: forced windowed) |
| `RECOMP_SCREENSHOT=N` or `N,pairs` | save the back buffer every N frames to `build/shots/*.bmp` (`tools/bmp2png.py` converts); `pairs` also saves each following frame. Shot N shows what was drawn during frame N−1 |
| `RECOMP_WIDESCREEN_AB=1` | widescreen and HUD correction only on even frames: with `pairs`, before/after shots of consecutive frames |
| `RECOMP_HUD_LOG=N` | log the horizontal extent of every 2D draw in frame N |
| `RECOMP_MSAA`, `RECOMP_ANISOTROPY`, `RECOMP_WIDESCREEN`, `RECOMP_HUD`, `RECOMP_INK`, `RECOMP_INK_WIDTH`, `RECOMP_INK_STRENGTH`, `RECOMP_SHADOWS`, `RECOMP_SHADOW_STRENGTH` | override the `[graphics]` settings |
| `RECOMP_INK_DEBUG=1/2/3/5` | ink pass shows a red tint (pass runs) / the depth it reads / the line mask / shadow light term |
| `RECOMP_SHADOW_LOG=N` | log the shadow caster box for the first N frames |
| `RECOMP_INK_RAMP=start,end` | ink edge thresholds (relative depth Laplacian, default `0.08,0.16`) |
| `RECOMP_HD_TEXTURES=0/1`, `RECOMP_TEX_DUMP=0/1` | override `[graphics] hd_textures` / `dump_textures` |
| `RECOMP_TEX_LOG=N` | log every `SetTexture` of frame N with the texture's hash (and whether it is replaced) |
| `RECOMP_HD_SKIP=hash,...` | keep these textures original — with `RECOMP_TEX_LOG`, how a bad replacement is bisected |
| `RECOMP_D3D_METHODS=1` | log the first use of every D3D8 method, and every `CreateTexture` |
| `RECOMP_D3D_TRACE=N` or `FROM:N` | log every D3D call (with decoded key arguments) for those frames; failures are always logged |
| `RECOMP_NOFOG=1` | keep fog disabled |
| `RECOMP_NOSOUND=1` | DirectSound reports "no driver" (the game runs silently) |
| `RECOMP_DS_TRACE=1` | log every DirectSound call (failures are always logged) |
| `RECOMP_DS_DUMP=1` | save every unlocked sound region as `build/sounds/*.wav` |
| `RECOMP_WATCH=addr,...` | log guest dwords (hex and float) each frame they change — how the fog bug was traced |
| `RECOMP_TRACE_IMPORTS=1` | log every Win32 import call |
| `RECOMP_FPS=N` or `vsync` | frame-rate cap (`0` = uncapped; `vsync`: DXVK waits for the display refresh — `d3d9.presentInterval = 1` — and the limiter is off) |
| `RECOMP_PAD="frame:BUTTON[*hold],..."` | scripted presses on virtual controller 1 (`A B X Y LB RB BACK START LS RS LT RT UP DOWN LEFT RIGHT`, `LX± LY± RX±` full stick); `tools/test_run.py --pad` puts player 1 on it |
| `RECOMP_KEYS="frame:KEY[*hold],..."` | scripted key presses (DIK names like `RETURN`, `UP`, `A`, or `0xNN`; hold in 1/60 s, default 6). While set, the keyboard also works unfocused, for headless runs |

Every 600 frames the log reports frame timing: work (game + rendering, without the limiter's
wait), present-to-present interval p99/max, and frames over 25 ms. A 60 fps cap on a 100 Hz panel
holds frames alternately for 2 and 1 refreshes; `fps = vsync` (the launcher's default, "Match
display") gives an even 10.2 ms on that panel. The game's logic runs on real time (the intro
cutscene lasts 10 s at 60 and at 100 fps), so any rate works.

A watchdog logs every guest thread's location when no frame is presented for 3 s, and
`tools/montage.py build/shots out.png` tiles screenshots into a contact sheet.

**Test runs never touch the player's save**: `tools/test_run.py SECONDS [--res WxH] [--exe PATH]
[section.key=value ...] [ENV=value ...]` runs `build/taz.exe` with `C:` mapped to
`build/testc` (hard links to `game/c_drive`, with private copies of the save and `taz.dat`) and
its own `settings.ini`, logging to `build/test_run.log`. Scripted keys still go to the shared
keyboard, so a player using the PC at the same time also steers the test run.

#### Playing

The README's banner (`docs/banner.png`) is made by `tools/make_banner.py` from one of the game's
sky panoramas (its HD upscale), shown whole.

Icon: `assets/taz_icon.svg`, a whirlwind on a yellow rounded tile drawn by `tools/make_icon.py`
(original artwork) → `assets/taz_icon.ico` (`tools/svg_to_ico.py`, 16–256 px). CMake writes the
resource scripts (`build/taz_res.rc`, `build/launcher_res.rc`) that embed it in `taz.exe` (the game
window) and `launcher.exe`, and `publish_build.py` copies it to `play/taz_icon.ico` for the Desktop
shortcut. To use your own icon in your builds, put it at `local/icon.ico` (git-ignored, never
uploaded) and re-run CMake: both take it instead.

Start **`play/launcher.exe`** (the Desktop shortcut points to it). It edits the settings and
starts `play/taz.exe`, the latest build verified playable (history in `play/BUILDS.txt`,
newest first), logging to `play/last_run.log` and showing its end if the game crashes.
`Play Taz Wanted.bat` starts the game directly with the saved settings. After verifying a new
build, publish it (copies `taz.exe` and `launcher.exe` into `play/`) with:

```sh
.venv/Scripts/python -I tools/publish_build.py "what is new"
```

The work-in-progress build can still be run directly: `./build/taz.exe game/disc_files/TAZ.EXE`.

Menus: arrow keys + Enter. In game the default controls apply (arrow keys move).

Closing the window (its X button, Alt+F4) quits. The game itself only quits from "Exit Game":
it leaves `WM_CLOSE` to `DefWindowProc`, and its per-frame message pump (`0x57F400`) discards
`WM_QUIT` — the original ran fullscreen without a close button. Before the fix, closing the
window destroyed it while the game loop ran on invisibly (two such copies once ate two cores);
now `user32.c` keeps the window and exits the process at the next message pump.

Indirect calls to code the analysis missed stop the program with the address; add it to
`analysis_seeds.txt` (hex, one per line) and rerun `analyze.py`, `lift.py` and the build.

### Launcher and settings

`launcher/launcher.c` (target `launcher`) replaces the original `config.exe` ("Taz: Wanted
Launcher"): resolution, display mode, frame cap, Cartoon Lighting / Cartoon Outlines, ink
outlines, character shadows, widescreen,
4:3 HUD, anti-aliasing, texture filtering, draw distance, language, and the controls of both
players: keyboard, or controller 1 / 2 (plus the keyboard), with keys edited per action (click an
action, press a key; only keys the engine can bind are accepted), and skipping the start-up
logos and intro. It writes two files:

- **`settings.ini`** (project root, runtime): `[display] mode=windowed|borderless|fullscreen`,
  `fps=60`. Windowed sizes the game window to the back buffer (scaled to fit the screen);
  borderless covers the monitor; fullscreen uses the game's exclusive mode.
  `[graphics] widescreen=1`, `hud=1`, `msaa=4` (0/2/4/8), `anisotropy=16` (0/2/4/8/16),
  `ink=1`, `ink_width=2` (1 thin … 3 thick), `ink_strength=85` (%), `shadows=1`,
  `shadow_strength=45` (%), `hd_textures=1`,
  `dump_textures=1` — see below.
  `[game] skip_intro=1` (`runtime/game_options.c`): zeroes the logo-movie count at `0x640428`
  (read by `0x4AA160`, table `0x64041C`: Infogrames, Warner, Blitz), and skips the intro cutscene
  (see Camera and interface options); the title screen comes up in about 15 s instead of about 45.
- **`game/c_drive/TazWanted/taz.dat`** (the game's own file, 0x16C bytes, decoded from TAZ.EXE's
  reader at `0x4A1850`/`0x4A1970`/`0x48AB10`):

| Offset | Meaning |
|---|---|
| `0x00` | float version, must be 18.0 |
| `0x04` | sound device GUID (zero = default) |
| `0x14` | display device GUID — must be non-zero or the display settings below are ignored; an unknown GUID falls back to the default adapter |
| `0x24`, `0x28` | width, height (any size works; wider than 4:3 needs `[graphics] widescreen`) |
| `0x2C`, `0x30` | depth bits, colour bits |
| `0x34` | non-zero = keep the default resolution |
| `0x38`, `0x3C` | Cartoon Lighting, Cartoon Outlines (non-zero = on; stored inverted in bits 0/1 of `0x6F4B00`) |
| `0x40` | Compatibility Mode (Voodoo cards) |
| `0x44` | draw distance ×250, clamped to 10,000…75,000 (fog range scales with it) |
| `0x48`, `0xD8` | player 1 / 2 controls, 0x90 bytes each: GUID (all-FF = default controls, zero = custom keyboard, else a joystick), then dwords `[4..0x11]` = Left, Right, Forward, Back, Jump, Spin, Tip-toe, Bite, Rant, Look around, Camera left, Camera right, Pause, Map as DirectInput scan codes + `[0x12]` (joystick button count); `[0x14..0x21]` joystick input of each action (input code − 9: 1–32 buttons, 0x21–0x26 axes X Y Z Rx Ry Rz; for pause and map, values ≥ `[0x12]` are keys) — see Controllers |
| `0x168` | language: 0 English, 1 French, 2 German, 3 Italian, 4 Spanish |

#### Camera and interface options (F9 menu, `runtime/game_options.c`)

`[game]` keys, live in the F9 menu (outside the visual presets):

| Option | How |
|---|---|
| Camera distance (`camera_distance`, closer / default / far / farther = x0.75 / 1 / 1.3 / 1.6) | the main camera (`0x708A50`, updated by `0x4DFEF0` after the player update) keeps its base distance at `+0x2E4`; `0x4E0F00` copies it to `+0x60` each frame, and the update pushes the desired position to that distance before the camera's collision. The base is scaled once a frame; the game eases it slightly every frame, so only a change of more than 5% counts as a new value from the game (scaling every change compounded it to millions of units) |
| Field of view (`camera_fov`, +10/20/30%) | the half-angles in the projection override (`runtime/camera.c`, `0x56B040`), capped at 80 degrees |
| Camera follows Taz around (`camera_auto`) | the game's camera is a "string": the desired position (`+0x20`) stays put while Taz moves and is pulled back to the distance, so every sideways step turns the view. Off moves the desired position along with the followed object's motion (`+0xA4` → position `+0xC0`) once a frame (teleports skipped); per-frame differences telescope, so the error stays within one frame of motion |
| Invert camera stick (`camera_invert`, on by default) | the right stick's X is negated in `runtime/xpad.c` |
| Look up / down (`camera_pitch`: Normal, Inverted, Off) | modern third-person vertical look on the right stick's Y (which the game never reads; `xpad_look_y`, radial dead zone so diagonals tilt too) or Page Up / Page Down; the tilt stays until the level changes. The stick sets a turning speed (up to 2.2 rad/s, response curve ^1.6, smoothed over ~55 ms) and, while it moves, the pitch (`+0x2E0`, radians) is written directly: every frame `0x40F9F0` eases the pitch down to the default pitch, the constant at `0x649B44` (0.30), at only 0.26 rad/s and snaps it up there when lower, so going through the default alone made looking up crawl at 15 degrees a second while looking down jumped. The default is moved too, so the game settles there and Taz's state changes (which reset to it) keep the tilt. Range -0.35 (low behind Taz, looking up) to 1.25 (overhead). Not in look-around mode (camera flag `0x800`) |
| Text size (`text_size`, x0.85 / x0.72) | both text renderers draw in string-local coordinates (a line spans y ≈ −19…21 around the string's origin; the world matrix places it): glyph by glyph via `0x577DA8`, a string at a time via `0x577DE0` (returning to `0x5780ED`). Draws called from there (guest return addresses on the stack) are drawn from a copy with x and y scaled, so strings shrink around their own anchor; text at absolute positions is left alone |
| Box behind subtitles (`text_box`) | `0x4D158D` draws the translucent box (fill: return address `0x4D1388`) and its border (`0x4D1484`) behind subtitles and menu prompts; those draws are skipped |
| Menu speed (`menu_speed`: Original / Fast / Faster = x1 / x2 / x3, Faster by default) | menu items (`PageItemFX.cpp`: slides, drops, fades) animate with their own frame time `0x6C7EE0`, set with the gameplay frame time `0x6F4C48` by the frame timer `0x4DC0C0`. `runtime/menu_timer.c` wraps the timer (the lifted original, then a scale) while the pause menu (state 3) or the front end (scene 1) is up, so the pause menu's options arrive within ~0.2 s instead of after a second. The effects that loop on a shown item (the selected option's letter wave `0x537DD0`, flashing `0x536AD0`, popup wobble `0x535950`) are wrapped to get the original frame time back: at x3 they trembled. The effects clamp each step to 0.05 s, so x3 is the most that helps at 60 fps |

| Fluid controls (`fluid_controls`, on by default) | two of Taz's states play a "stop" animation during which the stick is ignored (state at `+0xB0` of his state block, `taz + 0x1C8`; the state to return to at `+0xB4`): `0x0E` after the tornado (`0x482240` starts "spindown", `0x482440` waits for it, checking only jump and bite) and `0x01`, the skid after running ("runstop"). With the stick pushed past 25%, the state ends at once the way the game ends it when the animation is over (`0x0E` also frees the spin effect through `0x449610`) |

Found with `RECOMP_HUD_LOG=frame` (every draw of a frame with its guest return addresses),
`RECOMP_SKIP_RET=addr,...` (skip draws called from there) and `RECOMP_CAMLOG=N` (camera struct).
`skip_intro` also skips the start-up intro cutscene (scene 0, game state 9) the way a button press
does: flag 8 at `+0x4050` of the running cutscene (`0x704D38`, see `0x4A7B10`) — the logo count
alone did not stop it.

#### Level tour (for the HD textures)

`RECOMP_TOUR=1` (with `RECOMP_TOUR_FRAMES`, default 600) visits every level in turn, so every
texture the game uploads is dumped for `tools/hd_textures.py`. `RECOMP_TOUR_FROM=<level>` starts
at a level, `RECOMP_TOUR_LIST=a,b,...` visits only those. It loads each scene the way the game's
"scenechange" handler (`0x49B310`) does from boss and race levels: `0x436250` (thiscall, `ecx` =
`0x708D38`; arguments `0x6C8C18, 0, scene, 1.0f, 0, 0`) then `0x4A9610(0x6C8C18, 5, 0, 0, 0)`. A
request from a hub would go through `0x49B120` instead, which refuses levels the save has not
opened, and one from a normal level brings up "return to base?". Things learned on the way:

- the scene byte (`0x704CF0`) changes at once, while the old level keeps running until the fade,
  so a level counts as loaded only 1500+ frames after the request, out of the loading states
  (5, 6, 8) and cutscenes (9);
- state 14 is the mission briefing book of races, destructions and bosses ("press jump"): the tour
  presses Space and C until it goes;
- level intro cutscenes are skipped; `tasmania_intro` (a cutscene scene) never leaves state 8 when
  loaded this way, and `tazhub` loaded straight from `westboss` crashed (fine from the zoo hub).

The full game came to 7,593 dumped textures (2,385 before the tour).

```sh
.venv/Scripts/python -I tools/test_run.py 4200 RECOMP_TOUR=1 RECOMP_TOUR_FRAMES=300 RECOMP_KEYS=1300:RETURN,...,3400:RETURN
.venv/Scripts/python -I tools/hd_textures.py update
```

#### Visual effects and the F9 menu

`runtime/d3d9_fx.c`, on the same D3D9 device as the ink pass. **F9** (or both sticks pressed on
a pad) opens an overlay menu that switches every effect live and sets its strength; the game
gets no input while it is open, and the choices are saved to `settings.ini` (`[effects]`, plus
`[graphics] ink` / `shadows`). Presets: Original (as shipped), Clean (anti-aliasing + cartoon
look, the default), Modern, Retro.

| Group | Effect | How |
|---|---|---|
| Anti-aliasing | FXAA | post AA on the composite (catches shader, texture and ink edges MSAA misses) |
| | Alpha-to-coverage | the D3D9 `ATOC` render-state hack (`D3DRS_ADAPTIVETESS_Y`) for alpha-tested cut-outs under MSAA; whether DXVK honours it is not yet confirmed |
| Cartoon | Ink outlines, character shadows | as above, now switchable in game |
| | Rim light | additive, on character pixels only (stencil 1): lit where the depth just beyond the outline, towards the sun, is far behind |
| Light | Ambient occlusion | Soft / Strong / Cartoon. Half resolution, 12 samples rotated by a 4x4 Bayer pattern, then an edge-preserving 8-tap blur each way that cancels the pattern (per-pixel noise left diagonal hatching); normals over a 3-pixel baseline and a distance-scaled minimum sample distance (24-bit depth steps drew row lines). Cartoon turns it into one flat, cool contact shade with a crisp edge |
| | Bloom | quarter-resolution blur (two separable Gaussian passes), bright part added back |
| | Distance haze | depth-based, towards a pale sky colour |
| Colour & lens | Vivid colours | vibrance, gentle S-curve, slight warmth |
| | Sharpen | contrast-adaptive |
| | Vignette, depth of field | far blur from the quarter-res blur, from 4,000 to 20,000 units |
| Retro | Film grain, chromatic aberration | |
| | CRT scanlines | at Present, over the HUD too: scanlines (period ≈ height / 270) and an RGB mask |
| | Pixelate + dither | 480 / 360 / 240 virtual lines, 4×4 Bayer dither to 5 bits per channel; the HUD stays sharp |

Everything except CRT runs before the 2D layer, so menus and HUD are untouched. Cost: no
measurable CPU change (the game is CPU-bound); the GPU work is a few full-screen passes.
`RECOMP_FX="preset=2"` or `"ao=2,bloom=1,..."` sets levels for test runs; `RECOMP_FX_DEBUG=1`
shows the AO buffer.

#### Controllers

The engine has full DirectInput joystick support (`0x57B0E0` enumerates game controllers into
four slots, matched to the players by the instance GUID in `taz.dat`; `0x57BB20` reads
`DIJOYSTATE` and calibrates 6 axes from `DIPROP_RANGE` with a 35% dead zone; `0x57BE60` turns
input codes into channel values: keys `0x36…0xA0`, buttons `10…41`, axes `0x2A…0x2F`, POV
`0x30…0x33`; `0x48AB10` binds a player's channels, analog for movement and camera). What it
lacks is a way to set it up — that was `config.exe` — and a controller that fits it.

`runtime/xpad.c` adds two **virtual controllers** backed by XInput (Xbox pads on Windows; the
Steam Deck and other pads through Steam Input / Proton's XInput). They are listed first in every
game-controller enumeration, always (a pad plugged in later works), with fixed instance GUIDs
`{7A2D5450-4144-4D50-5849-4E505554000n}` and a fixed layout: left stick X/Y (the d-pad pushes it
fully too, so it walks and drives menus), right stick Rx/Ry, buttons A B X Y LB RB Back Start LS
RS LT RT d-pad, POV = d-pad. Sticks get a 12% radial dead zone and are lifted past the game's 35%
so the whole travel is usable; the right stick (camera) has 1.2x gain, past the axis range on
purpose (the engine does not clamp calibrated axes), so the camera turns a little faster than the
game allows on a joystick. Empty XInput slots are polled once a second (the call is slow);
an unfocused window reads as idle.

Controller *n* is the *n*-th connected XInput slot. **Steam Controller and PlayStation pads**
are not XInput devices: Steam turns them into a virtual Xbox pad only inside programs it starts
(it hooks XInput there), so add `play/launcher.exe` to Steam as a non-Steam game, use a gamepad
layout, and start it from Steam; elsewhere Steam applies its desktop (keyboard/mouse) layout. The
log says when no XInput controller is visible.

The launcher puts player 1 on controller 1 when its controls are the untouched defaults.
Choosing "Controller *n* + keyboard" in the launcher writes the GUID and this mapping: movement
left stick, camera right stick, Jump A, Spin X, Bite B, Rant Y, Tip-toe LT, Look around RT, Pause
Start, Map Back. With a joystick the engine binds no keys for that player, so the player's keys
stay in the block (`[4..0x11]` as DIK + `[0x12]`) and the controller merges them from the
engine's own keyboard buffer (`0x751438`): keyboard and pad both work. The menus accept A
natively and show the game's own pad icons.

#### Graphics enhancements

All in the D3D8 shim; the game code is untouched. Each was checked with before/after shots of
consecutive frames (`RECOMP_WIDESCREEN_AB`).

- **Widescreen (Hor+)**, in the engine itself (`runtime/camera.c`): `0x56B040` builds the 3D
  projection (`0x7411A8`) from the camera globals — near/far `0x740F14`/`0x740F18`, horizontal and
  vertical FOV `0x740F1C`/`0x740F20` (from the game's data, for 4:3) — and everything derives from
  it: the D3D transform, the skinned models' world-view-projection, the screen matrix that
  projects sprites on the CPU, and the sphere-frustum culling at `0x56BA10` (reads `_11`/`_22`).
  An override rebuilds it with the x scale multiplied by (4/3)/aspect. (A first version
  corrected the matrices in the D3D shim instead; the engine still culled at the 4:3 edges, so
  objects popped in at the sides. Now the hub draws 150–300 more objects per frame at 16:9.)
  With `widescreen=0` the override reproduces the original matrix exactly.
- **4:3 HUD**: menus, text and HUD use a pixel-space orthographic projection, squeezed around the
  screen centre into a centred 4:3 area. Pre-transformed (`XYZRHW`) draws are sprites the engine
  projected itself with its (now wide) matrices and are left alone; `RECOMP_HUD_RHW=1` squeezes
  them too, from a corrected copy of their vertices (guest buffer shadows, drawn with the `…UP`
  calls, stream 0 and indices restored). Draws spanning ≥ 90% of the width (fades, backdrops) and
  draws centred off screen stay as they are — the game parks its mouse pointer, a quad centred
  on the arrow's tip, just beyond the right edge, where squeezing would reveal it.
  Draws that cover the whole screen (full-screen fades, black loading screens) are grown by 2
  pixels on every side from a copy of their vertices: their exact bounds landed half a pixel off,
  leaving the top row and left column uncovered, a thin frame visible on black screens.
- **Anti-aliasing**: multisampled back buffer and depth buffer (highest supported count up to
  the setting). The game asks for a lockable back buffer, which D3D forbids with MSAA; the flag
  is dropped — Bink's movie frames are the only back buffer locks and DXVK still accepts them.
- **Anisotropic filtering**: linear minification becomes anisotropic.

- **Ink outlines** (`runtime/d3d9_post.c`): screen-space black lines along every silhouette and
  convex crease — scenery, props and characters — complementing the engine's own character
  outlines. Once per frame, between the 3D scene and the 2D layer (at the first orthographic
  projection, else at `Present`, and only if a perspective scene was drawn — never on Bink
  frames or text), the pass resolves the depth buffer into an `INTZ` texture, copies the colour
  buffer, and draws a full-screen triangle whose pixel shader darkens pixels where the depth
  Laplacian is positive (neighbours farther than the plane through the pixel). Post-projection
  depth is linear in screen space on any plane, so flat ground at grazing angles never gets
  lines; dividing by `_33 − d` (∝ 1/view z) makes the test distance-independent. The Laplacian
  is the isotropic 8-neighbour one, required at the sample distance and at twice it; the mask is
  averaged over a 2×2 footprint (soft edges) and fades out from 6,000 to 30,000 units.

  **Dotted lines** along the grass rims on the title screen were not weak edges (raising the
  threshold 25× left them unchanged): they were strong depth jumps at single pixels — hairline
  seams between nearly coplanar polygons let the far background through, and the pass correctly
  outlined each crack. A crack-fill pass now runs first, into an R32F target: a pixel takes the
  nearer depth when both neighbours on some opposite side (horizontal, vertical, diagonal) are
  nearer, which holds for 1-pixel cracks and never for a real edge. Since the title camera drifts
  and the cracks with it, this was judged over a series of frames, not one (8 of 8 frames
  dotted before, none after). `RECOMP_INK_RAW=1` skips the fill; `RECOMP_INK_DEBUG=4` shows
  which pixels it changed (red) and the edge response (green). Cost:
  none measurable (the game is CPU-bound).

  Plumbing, all inside the process and only with `ink=1`:
  - **The D3D9 device under DXVK's D3D8**: DXVK's `D3D8WrappedObject` holds the wrapped D3D9
    object right after the COM header (device + 16); `post_attach` finds it by vtable address
    (inside DXVK's `d3d9.dll`) and `QueryInterface`.
  - **Shader model 3**: DXVK's D3D8 layer switches its D3D9 interface to "D3D8 compatibility"
    through an internal bridge (`IDxvkLegacyD3DInterfaceBridge`), which caps shaders at model 1.
    The runtime patches `d3d8.dll`'s import of `Direct3DCreate9`; the D3D9 interface gets a
    vtable copy whose `QueryInterface` returns a bridge wrapper that ignores
    `SetD3DCompatibility`. Shaders are HLSL compiled at start-up by Windows'
    `d3dcompiler_47.dll`. Side effects of leaving compatibility mode, per DXVK's source: slightly
    stricter `StretchRect`/`GetRenderTargetData` validation (no failures seen in the logs),
    D3D state blocks count as losable resources at `Reset` (the game uses none we have seen),
    and vendor render-state hacks become available (the game sets none).
  - **Depth**: D3D9 cannot sample a (multisampled) depth buffer; the ATI "RESZ" resolve can
    (bind the `INTZ` texture, set `D3DRS_POINTSIZE = 0x7FA05000`). DXVK only honours it when the
    adapter reports AMD, so `DXVK_CONFIG` gets `d3d9.customVendorId = 1002` (only the vendor id
    the game and DXVK's D3D9 layer see changes; the Vulkan driver is untouched).
  - Every state the pass changes is restored with a D3D9 state block, so DXVK's D3D8 layer,
    which passes state straight through, never notices; the textures are released before `Reset`.

- **Character shadows** (`runtime/d3d9_shadows.c`, composited by the ink pass): characters cast
  real shadows from a fixed sun, replacing the engine's round blob (texture `513e2883…`, whose
  draws are skipped). Characters are the vertex-shader draws (handle odd, ~1,200 small
  `DrawPrimitive`s a frame); each is recorded (shader, declaration, stream 0, constants c0–c95)
  and replayed depth-only into a 2048² `INTZ` shadow map. The game's shader keeps
  (T·V·P)ᵀ in c92–c95, T being the translation to the character's origin, so the replay
  re-aims it as M·(VP)⁻¹·Lv·Lp, with V, P the scene camera (taken at fixed-function 3D draws:
  before 2D the game sets an identity view under the 3D projection). The light's box fits the
  bones (c0.. translations + T) near the camera, snapped to whole texels so shadows don't swim.
  The ink pass reprojects each pixel's depth into light space (2×2 comparison taps) and darkens
  by `shadow_strength`. **No self-shadowing**: character draws write stencil 1 (the game never
  uses the stencil and clears it each frame), and the composite runs twice, shadowed where the
  stencil isn't 1. Cost: ≈0.5 ms of CPU a frame in the hub (7.0 vs 6.5 ms of work at 1080p).

- **HD textures** (`runtime/d3d8_textures.c`, `tools/hd_textures.py`): AI-upscaled (4×)
  replacements. The game's ~1,500 textures per area (managed pool, one mip level, almost all
  A1R5G5B5, 16×16 … 256×256) are filled with `LockRect`/`UnlockRect`; after each upload of level
  0 the runtime hashes the pixels (FNV-1a 64 over format, size and rows). New ones are dumped to
  `game/textures/dump/` while playing; `game/textures/hd/<hash>.dds` (32-bit BGRA with mips), if
  present, is loaded into its own texture attached to the game's wrapper (`ComObj.alt`):
  `SetTexture` binds it, every other method still reaches the original, so sizes and locks are
  what the game expects. Trilinear filtering is enabled (the originals have no mips). Loaded
  replacements are cached by hash; unreferenced ones are evicted beyond 768 MB. Cost: ≈0.85 GB
  more RAM in the hub, no measurable load-time or frame-rate difference.

  The offline side (`numpy`, `Pillow` in `.venv`; Real-ESRGAN ncnn-vulkan 20220424 in
  `third_party/realesrgan/`, model `realesrgan-x4plus-anime`, on the discrete GPU — 1,900 images
  in 48 s on an RTX 4060):

  ```sh
  .venv/Scripts/python -I tools/hd_textures.py update     # after playing new areas
  ```

  Rules learned by comparing frames (`RECOMP_WIDESCREEN_AB` toggles HD textures too):
  - **lookup tables are not pictures** — skipped: 16 px or less (the 16×16 cel-shading table on
    stage 1: upscaled, Taz's hard two-tone shading turned into a grainy gradient), thinner than
    1:8, or varying along one axis only (ramps);
  - **colour is bled into transparent texels** before upscaling, so cut-out edges get no dark fringe;
  - **alpha is never AI-upscaled**: a smooth (Lanczos) upscale keeps soft blended edges soft and
    gives alpha-tested cut-outs smooth contours;
  - **grey masks and gradients get the smooth upscale too** — the AI hardens soft falloffs. Found
    by bisecting the shadow under Taz (`RECOMP_TEX_LOG` + `RECOMP_HD_SKIP`): it is a 32×32 white
    blob on black that modulates the ground, and came out as a hard-edged disc;
  - **fonts are the exception**: the runtime lists textures drawn under the 2D projection in
    `game/textures/dump/ui.txt`; their multi-bit alpha (the menu font's glyphs) is AI-upscaled for
    crisp letters, mixed per pixel with the smooth upscale inside soft ramps (drop shadows), with
    the AI's faint alpha floor snapped to 0 (icons are alpha-tested: the floor drew a dark box).
    1-bit icons keep the smooth alpha (it keeps their rounded corners), and 2D textures get mips
    only down to their original size.

Cost at 1920×1080 uncapped: ≈320 fps with everything off, ≈230 fps with 8× MSAA; the ink pass
adds nothing measurable.

### Linux and Steam Deck

The same lifted game code builds as a native Linux program. Only the runtime's host side
changes: `runtime/linux` implements the Win32 calls the runtime makes on POSIX and SDL2
(case-insensitive files under Windows paths, threads, timers, the window, keyboard and
controllers, DirectSound over SDL audio), and Direct3D 8/9 is
[DXVK-native](https://github.com/doitsujin/dxvk) 3.1.1, so rendering and every enhancement
(widescreen, MSAA, HD textures, ink outlines, shadows, post effects) match the Windows build.
Verified on a Steam Deck (SteamOS 3.9): 60 fps at 1280×800 with 8× MSAA and HD textures.

**`dist/TazWanted`** (`tools/package_linux.py`, run by `setup_game.py` on Linux):

| | |
|---|---|
| `taz` | the game (finds `lib/` next to itself) |
| `lib/` | `libdxvk_d3d8.so.0`, `libdxvk_d3d9.so.0` |
| `launcher`, `taz.sh` | the launcher; `taz.sh` opens it from its own folder (`--play` skips it) |
| `add_to_steam.sh` | adds the folder, wherever it is, to Steam as a non-Steam game |
| `settings.ini` | the runtime's settings, as on Windows |
| `fonts/` | the launcher's fonts |
| `game/` | your game files; the save is `game/c_drive/TazWanted/TazWanted.sav` |

The folder holds everything and needs no install: move it anywhere (then run `add_to_steam.sh`
again). Logs: `last_run.log` (game), `launcher.log`.

**Launcher** (`launcher/deck_launcher.c`). Steam's Game Mode can't offer launch options for a
non-Steam game, so the game opens a full-screen menu driven by the d-pad / stick, A and B (mouse,
touch and keyboard work too). It is styled after the original 2002 launcher, whose picture it
reads from your own game files. Settings edits the same `settings.ini` and `taz.dat` values as the
Windows launcher: resolution, display mode, frame rate, widescreen and its HUD, HD textures, MSAA, texture
filtering, shadows, ink outlines, cartoon lighting and outlines, draw distance, language, intro
skip and player 1's controls. Optional, on Windows: `tools/launcher_art.py` upscales that picture
with Real-ESRGAN.

**Notes**

- Build on a distribution whose glibc is not newer than the target's (Ubuntu 24.04 has 2.39;
  SteamOS 3.9 has 2.43).
- HD textures are made on Windows (`tools/hd_textures.py`). Copy `game/textures/hd` into the
  checkout before running the setup and it goes into the package.
- The post effects use shaders precompiled on Windows (`tools/gen_shaders.py` →
  `runtime/linux/shaders.h`); re-run it after editing a shader.
- Manual build: `cmake -S . -B build -G Ninja -DDXVK_NATIVE_DIR=<dxvk-native>/usr`, then
  `tools/package_linux.py`. `-DRECOMP_ASAN=ON` builds the runtime with AddressSanitizer (run with
  `ASAN_OPTIONS=use_sigaltstack=0`).

### Roadmap

1. **Graphics** (backlog item 2). Done: the engine's own cel shading (Cartoon Lighting and
   Outlines were off because of our zeroed `taz.dat`), any resolution, widescreen with a 4:3
   HUD, MSAA and anisotropic filtering, screen-space ink outlines, AI-upscaled HD textures. Next:
   - smoother toon shading for characters (shader model 3 is now available on the device, so a
     per-draw pixel shader can replace the engine's ramp-texture lighting);
   - HD textures for the whole game (play through with dumping on, then `hd_textures.py update`);
     optionally DXT-compress them to halve the memory;
2. **Robustness**: atomic `LOCK` instructions (game and Bink are multi-threaded), SEH / C++
   exceptions, MMX/SSE on optional paths.
3. **Play further**: later levels, two-player, Extras; fix what turns up.
4. Launcher extras as features land (rebinding controller buttons; options for the outline/texture work).

### Lifter test harness

```sh
.venv/Scripts/python -I tools/test_lifter.py game/disc_files/TAZ.EXE --cases 64 --pairs 24
.venv/Scripts/python -I tools/test_lifter.py game/disc_files/TAZ.EXE --only ADC,SBB --show 10
```

Differential testing against the real CPU. For every instruction form the game uses (plus all
16 `SETcc` conditions, which share the `CC_*` macros with `Jcc`), random cases are run:

- natively in a 32-bit process (`tests/harness/native_runner.c`, built with MSYS2 i686 GCC), and
- through `lift.py` + `recomp.h` (`tests/harness/lifted_runner.c`),

then registers, flags (minus those the manual leaves undefined), memory and x87 state (TOP,
condition bits, stack values) are compared. **Pair tests** run a flag producer followed by a
consumer (`ADC`, `INC`, `SETcc`, `CMOVcc`, `LAHF`, zero-count shifts, …) to exercise the lazy
flags. `--runtime-include DIR` builds the lifted side against another `recomp.h` (used to
mutation-test the harness: a wrong OF formula yields hundreds of failures).

Current result: **83,424 / 83,424 cases pass** (379 forms, `--cases 256 --pairs 96 --seed 2`).
Not covered: branches/calls (control flow), MMX/SSE/3DNow!, `FNSAVE`/`FRSTOR`/`FLDENV`/`FNSTENV`.
Known x87 differences by design: 64-bit doubles instead of 80-bit (tests run in 53-bit precision
mode), and `FSIN`/`FCOS`/`FPTAN` with huge arguments (|x| ≫ 1000) differ in the last digits.

Guest address map: stack `0x100000–0x300000`, image `0x400000`, heap `0x10000000–0x40000000`,
VirtualAlloc `0x40000000–0x70000000`, TEB/PEB `0x7FFDE000`, fake import addresses `0xFFF00000+`.

### Status

- [x] Disc unpacked, game installed, `TAZ.EXE` analysed, CFG recovered
- [x] Lifter + runtime vertical slice: the recompiled MSVC CRT startup runs natively through
      heap/TLS/IO/locale init and all C/C++ static initializers, and reaches `WinMain`
      (`0x4AA0A0`) with correct arguments
- [x] Differential test harness vs the real CPU: all 379 tested instruction forms pass
- [x] `WinMain` runs to `Direct3DCreate8(120)`: window + message loop, virtual registry and
      file system, `taz.dat` (absent → defaults), launcher/instance/CD checks, worker thread,
      diagnostics logging. DirectSound currently reports "no driver" (the game copes).
- [x] Threads (one `Ctx`, guest stack and TEB per guest thread)
- [x] Direct3D 8 (via DXVK) and DirectInput 8 shims: the in-engine intro cutscene renders and
      animates (≈5,000 draw calls/frame, vertex shaders)
- [x] Fog: needed `taz.dat` (draw distance 0 → fog range 0..0 → `1/0`); default settings file
      now generated by `make_install.py`
- [x] Front end and gameplay: intro (skippable), title, main menu, new game (icon, initials),
      tutorial level loads and Taz is controllable; 60 fps cap. Fixes: CD label, vtable
      targets as function entries, default controls in `taz.dat`
- [x] Sound: DirectSound shim — effects, positional volume/pan and the streamed 44.1 kHz
      soundtrack play (samples verified non-silent and speech/music-like). Saving works
      (`C:\TazWanted\TazWanted.sav`) and the save loads on the slot screen
- [x] Movies: `binkw32.dll` recompiled as a second module — the Infogrames / Warner / Blitz
      logo movies play with picture and sound. Fixed a race in the COM bridge (growable wrapper
      table read without a lock while another thread grew it)
- [x] Launcher (replaces `config.exe`): resolution, display mode, frame cap, cartoon lighting and
      outlines, draw distance, language, key bindings; `taz.dat` fully decoded; the engine's
      cel shading is now on by default
- [x] Graphics, first round: Hor+ widescreen (world and skinned characters), menus and HUD kept
      4:3, 4× MSAA and 16× anisotropic filtering by default, all in the launcher. Fixed a stale
      COM wrapper crash when starting streamed sounds
- [x] Ink outlines: screen-space depth-based lines on the D3D9 device under DXVK (shader model 3
      kept available, depth via RESZ), drawn before the 2D layer; launcher option with thickness
- [x] HD textures: AI-upscaled (Real-ESRGAN, 4×) replacements by content hash, dumped while
      playing; lookup tables, alpha, masks and gradients handled so the art and cel shading keep
      their look. Covered: the whole game, every level, hub, boss, race and destruction level, found with the level tour (7,162 HD textures from 7,593 dumped; 6.1 GB)
- [x] Fixes from play: closing the window left the game running invisibly; vsync frame pacing
      ("Match display"); widescreen moved into the engine's projection (no more pop-in at the
      sides); crisp HD fonts
- [x] Dotted ink lines: depth cracks at polygon seams filled before edge detection
- [x] Character shadows: shadow-mapped from a fixed sun, replacing the round blob, no
      self-shadowing; launcher option
- [x] Controllers: virtual XInput pads on the engine's own analog joystick code (Xbox pads,
      Steam Deck), keyboard still active; launcher choice per player
- [x] Native Linux and Steam Deck port: POSIX/SDL2 host layer, DXVK-native, controller-friendly
      launcher styled after the original, one-step setup to a self-contained folder and Steam shortcut
- [ ] Graphics, more: smoother cel shading on characters; HD textures for later levels — see Roadmap
- [ ] Play further: tutorials and first levels, other menus, two-player
- [ ] Remaining instructions: MMX/SSE/3DNow! (1.8%, on CPU-dispatched paths), FNSAVE/FRSTOR
- [ ] SEH / C++ exceptions (`RaiseException`/`RtlUnwind` currently stop with an error)
- [ ] `LOCK`-prefixed instructions are lifted non-atomically

## License

The project's own code (lifter, runtime, launcher, tools) is under the [MIT License](LICENSE).
It does not cover the game, which stays the property of its owners, nor the third-party
components the setup downloads (DXVK, DXVK-native, unshield), which keep their own licenses. The
Linux launcher's fonts in `assets/fonts` (Lilita One, Varela Round) are under the SIL Open Font
License; `runtime/linux/stb_truetype.h` is public domain.

## Legal

This is an unofficial fan project for preservation and research. It is not affiliated with or
endorsed by Warner Bros., Atari (formerly Infogrames) or Blitz Games. *Taz*, *Looney Tunes* and
*Taz: Wanted* are trademarks of their respective owners. The repository contains no code or data
from the game, and no art apart from the README banner (`docs/banner.png`, one of the game's sky
backgrounds, upscaled), shown to illustrate the project: everything else is built locally from a
disc you own.
