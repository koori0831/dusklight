#pragma once

namespace dusk::ui {
struct PrelaunchState {
    bool returnToPrelaunchOnReset = false;
};
inline PrelaunchState& prelaunch_state() noexcept {
    static PrelaunchState state;
    return state;
}
inline void return_to_prelaunch() noexcept {}

struct Prelaunch {
    static void refresh_menu_buttons() noexcept {}
};
}  // namespace dusk::ui
