#pragma once

namespace dusk::ui {
// The console starts straight into the game, without the launcher of the desktop build.
inline bool is_prelaunch_open() noexcept { return false; }
}  // namespace dusk::ui
