#pragma once
/** How long the GPU works: from the kick of each scene, or the end of the scene before, to its end. */
#include <psp2/gxm.h>

#include <cstdint>

namespace vita::gx {

void start_gpu_clock() noexcept;

enum class SceneKind : uint8_t {
    World,      // the first scene of the screen
    Rest,       // the others
    Offscreen,  // other targets of the game: shadows, the map
    Texture,    // copies and effects
};
constexpr uint32_t SceneKinds = 4;

/** For sceGxmEndScene. Call `scene_kicked` right after it succeeded. */
SceGxmNotification scene_done(SceneKind kind) noexcept;
void scene_kicked() noexcept;

/** Microseconds since the last call. */
uint32_t take_gpu_time(SceneKind kind) noexcept;

}  // namespace vita::gx
