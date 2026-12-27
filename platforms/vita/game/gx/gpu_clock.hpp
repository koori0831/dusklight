#pragma once
/** How long the GPU works: from the kick of each scene, or the end of the scene before, to its end. */
#include <psp2/gxm.h>

#include <cstdint>

namespace vita::gx {

void start_gpu_clock() noexcept;

/** For sceGxmEndScene. Call `scene_kicked` right after it succeeded. */
SceGxmNotification scene_done() noexcept;
void scene_kicked() noexcept;

/** Microseconds since the last call. */
uint32_t take_gpu_time() noexcept;

}  // namespace vita::gx
