#pragma once

#include "dusk/action_bindings.h"
#include "dusk/menu_pointer.h"
#include "dusk/ui/controls.hpp"

#include <array>
#include <string>

namespace dusk::ui {

enum class ControlOverride {
    Default,
    Action,
};

// The console has buttons: no controls are drawn on the touch screen.
inline bool get_equip_target(int, EquipTarget&) noexcept { return false; }
inline void set_control_override(Control, ControlOverride) noexcept {}
inline void sync_virtual_input() noexcept {}

}  // namespace dusk::ui
