# snes2ps4recomp

Run statically recompiled Super Nintendo games natively on the **PS4**, built on
[snesrecomp](https://github.com/RetroPortingToolkit) and the
[OpenOrbis PS4 Toolchain](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain).
The SNES counterpart of `psx2ps4recomp`.

`snes2ps4recomp` takes a snesrecomp PC project and builds a PS4 pkg from it. The
PC project is only read; everything that gets generated lands in `work/<game>/`.

| | |
|---|---|
| Input | a snesrecomp PC project with generated code, and your own ROM |
| Output | a PS4 pkg for a jailbroken console |
| Build host | Windows |
| Target | PS4 Pro, firmware 11.02, GoldHEN |

## Games

| Game | PC project | Status |
|---|---|---|
| A Link to the Past (Germany) | [ALinkToThePast-Recomp](https://github.com/Benexdrake/ALinkToThePast-Recomp) | Runs; full speed in calm play since 01.02, drops on heavy moments |

## Download

There is no download. A pkg contains the recompiled game code and the ROM, so
none is published here: you build it yourself from your own copy of the game,
for private use only.

## What is built in

- **The PC project's own host:** save states with pictures, fast forward and
  its mods (16:9, HUD in the side areas, item switch).
- **Video** directly through `sceVideoOut`, drawn on its own thread.
- **Pad and sound.**
- **In-game menu** with save/load, FPS display, reset, per-game cheats, mod
  switches and mod options.
- **Remote control from the PC** for testing: screenshots, button presses,
  profiling (`tools/ps4.py`, port 9502).

### Controls

The face buttons sit where they sit on the SNES pad: cross = B, circle = A,
square = Y, triangle = X. L1/R1 are L/R, Options is Start, a touch pad click is
Select (sent when you let go).

| Buttons | Action |
|---|---|
| Touch pad + L3 | menu |
| Touch pad + R1 | save states with pictures |
| Touch pad + L1 (hold) | fast forward |

Rewind is switched off on the console: it costs too much CPU time.

## Requirements

- the retcomm Clang toolchain (`cmake-clang-v1` 1.0.14)
- [OpenOrbis](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain) v0.5.4
  (another location: set `OO_PS4_TOOLCHAIN`)
- Git Bash
- Python 3.11 or newer (with Pillow for a cover image)
- the PC project of the game, next to this folder, with `src/gen/` generated and
  its framework patches applied
- your own ROM

## Quick start

```bash
cd snes2ps4recomp
python snes2ps4.py alttp pgo        # once: record a profile (optional, much faster game)
python snes2ps4.py alttp            # build + pkg
python snes2ps4.py alttp ref build  # again, after the PC project's file list changed
python snes2ps4.py alttp build --all   # after a header changed
```

The result is `work/alttp/<content id>.pkg`. Copy it to the console and install
it there:

```bash
export MSYS_NO_PATHCONV=1      # Git Bash: keep /data/... as it is
python tools/ps4.py put work/alttp/<content id>.pkg /data/pkg/<NAME>.pkg
```

## Speed

A game whose recompiled code is small runs mostly in the interpreter, which is
heavy for the console's CPU. Three things help, none of them changes the
framework: the framework's faster ROM read path (`SNESRECOMP_INTERP_READ_IMPL=FUSED`),
link-time optimisation and a profile. `pgo` builds the PC project with
instrumentation and runs `games/<game>/pgo-script.txt` without a window. Put a
save state of your own there as `pgo-state.sav` (from the console:
`saves/save0.sav`), so the profile covers real gameplay.

**Several cores.** For every game on the framework's beam frame driver the
SNES picture is drawn in bands on up to four threads: each band gets its own
copy of the PPU and replays the frame's register writes. It is a small framework
patch (`core/patches/ppu-threads.patch`) that `build` applies to copies under
`work/`; the game needs nothing and its project stays untouched. If the patch
does not fit a game's framework version, `build` says so and draws on one
thread. The log prints the draw time (`[ppu] ...`), and a number in
`threads.txt` in the data folder sets the thread count (1 = off) to compare.
To check the picture on a PC, apply the patch to a framework checkout, build the
game with `render_workers.c` and `SNESRECOMP_PPU_WORKERS=1`, and run with
`SNESRECOMP_PPU_STATS=2`: every frame is redrawn on one thread and differences
are counted.

The CPU and sound emulation stay on one core: they wait on each other too often
to split.

On a PS4 Pro, turn on **Boost Mode** (system settings, System): it raises the CPU
clock for apps like this one.

To measure: `python tools/ps4.py prof 5`, and the `orbis: shown ...` lines of
the log.

## Adding a game

Create `games/<game>/ps4.toml` (template: `games/alttp/ps4.toml`).

| Field | Meaning |
|---|---|
| `project` | path to the PC project |
| `rom` | your ROM, it goes into the pkg |
| `title`, `title_id`, `content_id`, `version` | every game needs its own title ID (`RCDS00002`, ...); raise the version with every pkg |
| `cover` | square image in the game folder, becomes icon and background (not in git) |
| `[menu]` | `cheats` (a key the game's cheat plugin polls), `mods` (feature on/off) and `options` (feature values); labels may only use capitals, digits, `/ - : * + < >` |

The game needs no PS4-specific code. The PC project is configured (not built) to
get its source list and compile settings; the launcher (`recomp-ui`) and the
desktop OpenGL presenter are left out.

## How it works

| Part | File |
|---|---|
| Start: files to `/data/recompdev/snes/<game>`, log, 32 MB game thread | `core/port/orbis_main.c` |
| SDL window/renderer/texture calls to `sceVideoOut`, control server | `core/port/orbis_video.c` |
| Pad as SDL controller events, shortcuts, menu | `core/port/orbis_pad.c` |
| Workarounds for the PS4 toolkit (clock, `stat`, `getcwd`, `memcmp`, TLS) | `core/port/orbis_fixes.c` and others |

The PS4 port is hooked with `ld --wrap`, so it neither changes nor copies the
framework (threaded drawing patches copies of two framework files, see Speed). Shortcuts reach the host as its own keyboard keys (F1 to F11, Tab,
Ctrl+R).

The log is in `/data/recompdev/snes/<game>/log.txt` (FTP port 2121), start
markers in `boot.txt`. The line `orbis: shown ...` reports late frames and the
longest frame.

## Status

| Version | Result on the console |
|---|---|
| 01.00 | black screen: the host asked for the `opengles2` render driver and stopped; mods could not be loaded (relative paths are rejected) |
| 01.01 | runs, about 45 fps: the CPU is the limit, most of the game runs in the 65816 interpreter |
| 01.02 | scripted profile (PGO), link-time optimisation, faster interpreter ROM reads: 59.4 fps in calm play, still drops on heavy moments (leaving a building, opening a chest) |
| 01.03 | rewind off: better, slight drops outdoors (58 to 59 fps) |
| 01.04 | cheaper thread-local access, PIE code, profiler names the callers of system calls; about 55 fps at the lowest, walking outdoors |
| 01.05 | replaced the wrong clock function, no change |
| 01.06 | time from the time stamp counter instead of a system call on every sound chip access: 60 fps, no drops (PS4 Pro, Boost Mode) |
| 01.07 | picture drawn on four threads; pixel-identical to one thread on the PC (3300 frames, 16:9); on the console 60 fps, 1.2 ms draw time per frame, about 4.7 ms of each frame idle (PS4 Pro) |
| 01.08 | threaded drawing moved from the game project into this tool; clock reads of the framework's audio trace (one per sound sample) no longer a system call: 60 fps outdoors in rain, 16:9, about 4.5 ms of each frame idle (PS4 Pro, Boost Mode); late frames only in the first seconds after the start |

## Legal

You must own the original game. No ROMs, game data, cover art or pkg files are
part of this project, and none of them may be committed. A built pkg contains
game code and the ROM and must not be shared.

The original code here is under the [MIT license](LICENSE); the framework and
toolchain have their own terms, see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). This is an unofficial fan
project, not affiliated with Sony, Nintendo or any game publisher.
