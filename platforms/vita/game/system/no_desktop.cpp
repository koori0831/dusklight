// Parts of the desktop build that the game calls and the console does without: achievements, the
// mouse, coloured controller lights and debug tools.
#include "JSystem/JKernel/JKRHeap.h"
#include "dusk/achievements.h"
#include "dusk/commands.hpp"
#include "dusk/gamepad_color.h"
#include "dusk/logging.h"
#include "dusk/mouse.h"
#include "dusk/trigger_viewer.h"

namespace dusk {

AchievementSystem::AchievementSystem() = default;
AchievementSystem& AchievementSystem::get() {
    static AchievementSystem system;
    return system;
}
void AchievementSystem::tick() {}
void AchievementSystem::signal(const char*) {}

void mouse::get_aim_deltas(float& yaw, float& pitch) { yaw = pitch = 0.0f; }
void mouse::get_camera_deltas(float& yaw, float& pitch) { yaw = pitch = 0.0f; }

void input::handleGamepadColor() {}
void TriggerView::execute() {}
void ApplyBloomOverride() {}
bool isCameraDetached() { return false; }

}  // namespace dusk

bool JKRHeap::dump_sort() {
    return true;
}
