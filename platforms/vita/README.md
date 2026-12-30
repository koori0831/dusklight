# Dusklight for PS Vita

A native PS Vita version of Dusklight, in two parts that will grow together:

- The game, with a thin GX layer on SceGxm. It writes a short shader program for each state of the
  GameCube's GPU, and keeps textures in the formats of the Vita. It starts and can be played on a
  console, still below full speed.
- A model renderer that talks to SceGxm directly: models, materials and textures are converted on a
  PC from the user's own disc, and nothing translates GX state while the game runs. So far it draws
  single rooms with their sky, to measure the approach on real hardware. It will replace the way
  the game draws its models.

| Folder | Content |
| --- | --- |
| `common` | The scene pack format, shared by the tools and the runtime |
| `tools/scenepack` | PC tool: one room of the disc to a scene pack |
| `tools/packview` | PC check: draws a scene pack with OpenGL |
| `tools/framereplay` | PC check: draws a frame that the game captured |
| `tools/make_package.py` | Puts your disc image, mods and compiled shaders into the package |
| `tools/shader_baker.py`, `tools/console_compiler.py` | For it: run the shader compiler of your console on a PC |
| `tools/shadertext` | For the build: the texts of the shaders that a shader list names |
| `tools/profile.py` | Lists the functions that took the time of the game |
| `sceneviewer` | Vita app: draws scene packs and measures |
| `game/gx` | The game's renderer |
| `game/system` | What the desktop build gets from Aurora, SDL and Borealis: start, disc, input, sound, log |
| `game/aurora` | Stand-ins for headers of the desktop build |

## The game

The build needs the [Vita SDK](https://vitasdk.org) and the sources of four libraries, of which all
but Abseil are only headers:

    cmake -S . -B build/vita -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake \
        -DVITA_ABSEIL_DIR=... -DVITA_JSON_DIR=... -DVITA_TRACY_DIR=... -DVITA_XXHASH_DIR=...
    cmake --build build/vita

Then put your own disc image into the package, and mods if you like:

    platforms/vita/tools/make_package.py dusklight_vita.vpk game.iso my_dusklight.vpk --mod korean.dusk

Without arguments, for example after a double click on Windows, the tool opens a window that asks for the files.
The new package holds the game: keep it to yourself. Or install `dusklight_vita.vpk` as it is, and copy the disc
image (`.iso`) to `ux0:data/dusklight_vita` and mods to the folder `mods` there.

The installation of the whole package takes long. For a new version it is enough to copy `eboot.bin`, `shaders.list` and
`shaders.gxp` from it to `ux0:app/DUSKTP001`. That needs the first installation, though: "Refresh LiveArea" of VitaShell
leaves out a folder without `sce_sys/package/head.bin`, which VitaShell writes when it installs a package.

Circle is A, Cross B, Triangle X, Square Y, SELECT Z, and START, L, R and the pad are what they were. The left
stick is the control stick, the right one the C stick. The game shows these in place of those of the GameCube
(`game/system/button_art.cpp`).

### Shaders

`make_package.py` also compiles the shaders of the game, so that the console does not have to while you play. It
does so with the shader compiler of your own console, and stops if that is missing: copy `ur0:data/libshacccg.suprx`,
for example with VitaShell, to the folder of `make_package.py`, or choose it in the window (`--shader-compiler`).
Never pass it on, and keep it out of this repository.

The compiler is a program for the ARM processor of the Vita. It runs in the emulator Unicorn, which the window
offers to install, or `pip install unicorn==2.1.1` does. Later versions work too, but are about five times slower.
The results are the same, byte for byte, as when the console compiles. A thousand shaders take half a minute on four
cores. They stay in the folder `compiled_shaders` next to the new package, so only new ones take time again. In the
package they are one file, `shaders.gxp`: the console needs a seventh of a second to open one.

What to compile comes from `shaders.list`, in which the game notes on the console what shaders it ever needed. Build
with such a list (`-DVITA_SHADER_LIST=...`), and the package also has the texts of these shaders for the tool.

To play through the whole game for that list is not needed. A build with `-DVITA_SHOWCASE=ON` draws what the disc has:
the line `24 show models` in `tour.txt` shows each model of the archives in `models.txt`, with the first, middle and last
picture of its animations and in different light, `show effects` starts all particles, and `show screens` draws the panes of
the archives in `screens.txt` (`game/system/showcase.cpp`). An emulator without a shader compiler does for this.

A shader that is not in the package compiles on the console, in the background: what needs one appears a moment
later the first time. That needs `ur0:data/libshacccg.suprx` there, too. The results are kept in
`ux0:data/dusklight_vita/gxp`. `make_package.py --console-data` takes them from a copy of the data folder.

### Mods

Of a `.dusk` file, the console uses the files in its folder `overlay`, which take the place of those on the disc.
That is enough for translations. Code and textures of mods do not work yet.

### How it uses the console

| Core | Thread |
| --- | --- |
| 0 | The game. It writes GX commands to a buffer. At the end of each step, the drawing thread has to be done with the picture that was written at its start |
| 1 | Drawing: reads the commands and talks to SceGxm |
| 2 | Sound |
| any | Files, unpacking, and the shader compiler with the lowest priority |

Display lists of static shapes become indexed meshes in GPU memory the first time they are drawn
(`game/gx/mesh.cpp`). The disc image is read 128 KiB at a time (`game/system/nod.cpp`).

The bloom is a chain of small pictures of our own (`game/gx/effects.cpp`) instead of the copies and layers that the
GameCube needed. Copies of the picture that only a late draw reads wait until that draw comes. The sky comes after the
ground, behind it. Draws that leave the alpha of the picture alone write the known value again: the GPU leaves out what
lies behind other things only if a draw replaces all four channels. Mist and most other effects come with a test for an
alpha of zero. Where blending makes such a pixel change nothing anyway, the shader does without the test, so that the GPU
need not wait for each layer before the next.

Most of what the game sends to the GPU changes nothing. `game/gx/command_reader.cpp` passes over it. A display list
of a material that the game does not write again goes to the drawing thread once and then only as a number
(`game/gx/known_list.cpp`), and what the drawing thread works out from the registers for a material is there for the
next time (`game/gx/draw_setups.cpp`). Panes of the display over the game that stand still are not laid out again
(`game/gx/steady_commands.cpp`). Searches for an actor go through a compact list instead of the actors themselves
(`game/system/process_list.cpp`).
Of grass and flowers the game sends only the place and the color of each one: the drawing thread makes their
triangles (`game/gx/leaves.cpp`). The particles of an emitter are one draw, too, and so are rain, snow, clouds and the
dust of the twilight: the game sends a matrix and the colors of each one, the drawing thread its corners
(`game/gx/particles.cpp`).

While a room loads, its models go through the drawing thread without a picture, some with every frame. Then their meshes
and textures are there when the room appears (`game/system/prepare.cpp`). The shadow of a character that just came may
be complete a few frames later.

Sequences of sounds call back into the game on the thread of the sound. `game/system/sound_guard.cpp` keeps that apart
from what the game does with sounds at the same time.

Dusklight can draw pictures between two steps of the game. The Vita has no time for that, and all of it is compiled out.

The JPEG hardware decodes the pictures of movies (`game/system/movie.cpp`).

The game moves on by a 30th of a second with every step, so it would play in slow motion when a picture takes
longer. When it is late it makes one step without a picture between two others (`game/system/pace.cpp`). A file
with the name `every_picture` in `ux0:data/dusklight_vita` turns that off.

### What it reports

`ux0:data/dusklight_vita/dusklight.log` tells what happened. Every 300 frames it adds the time of a frame on
both cores and the GPU, what the drawing and each kind of scene took, the parts of the game that took the most, and how
many draws, meshes and shaders there were. The drawing time is there twice: by the kind of work, and by the part of the
picture that it was for. When one picture takes more than 75 ms, a line tells what the game and the drawing were seen
doing in that time (`game/system/watcher.cpp`). The processor's own counters tell what both threads wait for: code, data,
page tables (`game/system/counters.cpp`). A console may refuse them, which the log tells as well. A file with the name `verbose` next to it adds the reports of the game
itself. The log of the time before is kept as `dusklight_last.log`.

A file `tour.txt` makes the game visit places by itself, to compare two builds at the same spots.
`game/system/tour.cpp` describes the format. It can also make a fast console, or an emulator, slower.
A line such as `20 gpu 2` leaves out a part of what the GPU does for the world (`include/vita/gpu_trial.hpp`), and the log
then has a report for each of these trials: what the picture gains without textures, without blending and so on.

A build with `-DVITA_SAMPLER=ON` looks at the game and the drawing thread every 4 ms and writes where they are
to `profile.bin`. `tools/profile.py` turns it into a list of functions, with the ELF file of the same
build. If the game ends with the first samples, the next start leaves the threads alone.
This works in an emulator. The one console that tried it did not let a thread stop another, and wrote no samples.

`-DVITA_PROCESS_TIMES=ON` adds the time of each kind of process to the log. `-DVITA_DRY_RUN=ON` draws nothing, but
does all the work of the processor for it: an emulator without a shader compiler skips most of that otherwise.

`-DVITA_TRAINING=ON` counts what the code does while the game runs, and writes that to `training.gcfn`. Of this file,
`tools/unpack_training.py` makes the folder for `-DVITA_TRAINING_DATA=...`, with which the compiler lays out the
code for what runs often. Code that never ran is compiled as without it.
It has to come from a build with the same options for the compiler: `-Wcoverage-mismatch` names the functions that differ.

With `-DVITA_CAPTURE=ON` the game writes every 300th frame to `ux0:data/dusklight_vita/frames`, or every
n-th with the number n in the file `period` there. `tools/framereplay/framereplay.py` draws such a file on a
PC. This works in an emulator without a shader compiler, too. A captured frame holds game data: keep it to
yourself. What a frame takes from earlier ones, such as the mini map, is there with `--before` and their files.

Known gap: the range adjustment of the fog is left out.

## The scene viewer

1. Build the converter with any C++20 compiler:

       cmake -S platforms/vita/tools/scenepack -B build/scenepack
       cmake --build build/scenepack --config Release

2. Convert rooms from your own GameCube disc image. `--measure` names the start points to measure:

       scenepack game.iso F_SP103 0 F_SP103.dvpk --measure 1,23

3. Build the app with the [Vita SDK](https://vitasdk.org), with the packs inside:

       cmake -S platforms/vita/sceneviewer -B build/sceneviewer -DSCENE_PACKS="F_SP103.dvpk"
       cmake --build build/sceneviewer

   Packs in `ux0:data/dusklight_vita/scenes` replace those in the package.

4. Install `scene_viewer.vpk`. The console needs `ur0:data/libshacccg.suprx`, its own shader
   compiler. The first start compiles all programs and keeps them in `ux0:data/dusklight_vita/gxp`.

START measures every setup at the marked places. The results are in `ux0:data/dusklight_vita`:
`scene_viewer.csv`, `scene_viewer.log`, and a picture of both sides at each place.

| Button | |
| --- | --- |
| Sticks, R | Move, look, move faster |
| D-pad left/right, up/down | Place, scene |
| Triangle | Shaders: native, or in the way of a run-time GX layer |
| Square | Textures: native formats, or linear RGBA8 |
| Circle, Cross | 4x MSAA, 720x408 |
| SELECT | Help and text off, text on |

A scene pack or a package with packs in it holds game data. Keep both to yourself.

## What a scene pack leaves out

- Materials that read the frame buffer (`MA02`, `MA10`): water with a view of what is behind it
- Materials with more than one kind of indirect offset (`MA03`, `MA09`)
- Everything that moves: actors, particles, animated textures, cloud movement
- Light of a time of day between the six palettes of the game

## References

[DuskOnVita](https://github.com/NathanKneT/DuskOnVita) (MIT) showed which options of the shader
compiler and which texture settings work on the console. No code of it is in this folder.
