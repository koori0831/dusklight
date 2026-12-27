#pragma once

struct view_class;
struct view_port_class;

namespace dusk::mods {
// Mods that draw with WebGPU cannot run on the console.
enum GfxStage {
    GFX_STAGE_SCENE_BEGIN,
    GFX_STAGE_SCENE_AFTER_TERRAIN,
    GFX_STAGE_SCENE_AFTER_OPAQUE,
    GFX_STAGE_FRAME_BEFORE_HUD,
    GFX_STAGE_FRAME_AFTER_HUD,
};
inline void gfx_run_stage(int, const view_class* = nullptr, const view_port_class* = nullptr) {}
}  // namespace dusk::mods
using enum dusk::mods::GfxStage;
