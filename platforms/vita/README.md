# Dusklight for PS Vita

A native PS Vita version of Dusklight. The model renderer talks to SceGxm directly: models,
materials and textures are converted on a PC from the user's own disc, and nothing translates GX
state while the game runs.

This is the first step: single rooms with their sky, to measure the approach on real hardware.

| Folder | Content |
| --- | --- |
| `common` | The scene pack format, shared by the tools and the runtime |
| `tools/scenepack` | PC tool: one room of the disc to a scene pack |
| `tools/packview` | PC check: draws a scene pack with OpenGL |
| `sceneviewer` | Vita app: draws scene packs and measures |

## Build and run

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
