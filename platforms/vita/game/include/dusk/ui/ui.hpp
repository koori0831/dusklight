#pragma once

#include <chrono>
#include <string>

namespace dusk::ui {

struct Toast {
    std::string type;
    std::string title;
    std::string content;
    std::chrono::milliseconds duration{0};
    std::string modId;
};

// The console starts straight into the game, without the launcher and the windows of the desktop
// build.
inline bool is_prelaunch_open() noexcept { return false; }
inline bool any_document_visible() noexcept { return false; }
inline void push_toast(const Toast&) noexcept {}
inline void apply_scale() noexcept {}

}  // namespace dusk::ui
