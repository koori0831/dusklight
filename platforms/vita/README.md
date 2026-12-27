# Dusklight for PS Vita

A native PS Vita version of Dusklight, in two parts that will grow together:

- The game, with a thin GX layer on SceGxm. It writes a short shader program for each state of the
  GameCube's GPU, and keeps textures in the formats of the Vita. So far it runs up to the title screen in
  an emulator, where only its logic can be tested. Not yet tested on a console.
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

Install `dusklight_vita.vpk`, and copy your own disc image (`.iso`) to `ux0:data/dusklight_vita`. The
console needs `ur0:data/libshacccg.suprx`, its own shader compiler. A new shader stops the picture for
a moment the first time it is needed, and is then kept in `ux0:data/dusklight_vita/gxp`.

Cross is A, Square B, Circle X, Triangle Y, SELECT Z, and START, L and R are what they were.

`ux0:data/dusklight_vita/dusklight.log` tells what happened, with the times of a frame every ten seconds. A file
with the name `verbose` next to it adds the reports of the game itself.

With `-DVITA_CAPTURE=ON` the game writes every 300th frame to `ux0:data/dusklight_vita/frames`, or every
n-th with the number n in the file `period` there. `tools/framereplay/framereplay.py` draws such a file on a
PC. This works in an emulator without a shader compiler, too. A captured frame holds game data: keep it to
yourself.

Known gaps: movies stay black, `GXPeekZ` always sees the far end, and the range adjustment of the fog is left
out.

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
