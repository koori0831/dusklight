#pragma once
/** How long the GPU works: from the kick of each scene, or the end of the scene before, to its end. */
#include <psp2/gxm.h>

#include <cstdint>
#include <vector>

namespace vita::gx {

void start_gpu_clock() noexcept;

enum class SceneKind : uint8_t {
    World,      // the first scene of the screen
    Rest,       // the others
    Offscreen,  // other targets of the game: shadows, the map
    Texture,    // copies and effects
};
constexpr uint32_t SceneKinds = 4;

/** For sceGxmEndScene, with the size of the target. Call `scene_kicked` right after it succeeded. */
SceGxmNotification scene_done(SceneKind kind, uint32_t width, uint32_t height) noexcept;
void scene_kicked() noexcept;

/** Microseconds since the last call. */
uint32_t take_gpu_time(SceneKind kind) noexcept;

/** All scenes since the last call that had the same kind of target. */
struct SceneTimes {
    SceneKind kind;
    uint16_t width, height;
    uint32_t count, time;  // microseconds
};
std::vector<SceneTimes> take_scene_times();

}  // namespace vita::gx
