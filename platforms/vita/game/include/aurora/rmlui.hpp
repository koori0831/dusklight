#pragma once

// menu_pointer.cpp asks the menus of the desktop build for the size of the window its pointer moves
// in. On the console that is the panel, which the touch screen covers.
namespace aurora::rmlui {

struct Dimensions {
    int x = 960, y = 544;
};

struct Context {
    Dimensions GetDimensions() const noexcept { return {}; }
    float GetDensityIndependentPixelRatio() const noexcept { return 1.0f; }
};

inline Context* get_context() noexcept {
    static Context context;
    return &context;
}

}  // namespace aurora::rmlui
