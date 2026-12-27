#pragma once

#include <cstdint>

namespace vita {

/** The buttons of the console held at the last PADRead, as SceCtrlButtons. */
uint32_t held_buttons() noexcept;

}  // namespace vita
