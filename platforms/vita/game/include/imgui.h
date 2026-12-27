#pragma once

// The debug windows of the desktop build do not exist on the console. The game code asks this
// interface for a keyboard and a mouse in a few places: there is none.
struct ImVec2 {
    float x = 0.0f, y = 0.0f;
};

struct ImGuiIO {
    bool WantCaptureKeyboard = true;
    bool WantCaptureMouse = true;
    ImVec2 MousePos{-1.0f, -1.0f};
};

enum ImGuiKey : int {
    ImGuiKey_A,
    ImGuiKey_D,
    ImGuiKey_E,
    ImGuiKey_Q,
    ImGuiKey_S,
    ImGuiKey_W,
    ImGuiKey_DownArrow,
    ImGuiKey_LeftArrow,
    ImGuiKey_RightArrow,
    ImGuiKey_UpArrow,
    ImGuiKey_LeftCtrl,
    ImGuiKey_LeftShift,
    ImGuiKey_Space,
};

enum ImGuiMouseButton_ : int { ImGuiMouseButton_Left, ImGuiMouseButton_Right };

namespace ImGui {
inline ImGuiIO& GetIO() {
    static ImGuiIO io;
    return io;
}
inline bool IsKeyDown(ImGuiKey) { return false; }
inline bool IsMouseDown(int) { return false; }
}  // namespace ImGui
