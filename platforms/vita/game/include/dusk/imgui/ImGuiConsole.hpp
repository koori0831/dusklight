#pragma once

#include <imgui.h>

#include "dusk/main.h"

namespace dusk {
/** The debug windows of the desktop build: nothing to draw on the console. */
struct ImGuiConsole {
    void PreDraw() {}
    void PostDraw() {}
};
inline ImGuiConsole g_imguiConsole;
}  // namespace dusk
