#pragma once
/**
 * The buttons of the Vita, in place of those of the GameCube in the textures of the game. All of them
 * are shapes that are computed here, in the size and the format that the texture has on the disc.
 */
#include <cstdint>

namespace vita {

/** Draws over the image if `name`, the name of the file without its folder, is that of a button. False if it is not. */
bool draw_button(const char* name, uint8_t* image) noexcept;

/** The button SELECT for the text of messages, where it is wider than the icons of the others. `image` is that of the game. */
const uint8_t* select_icon(const uint8_t* image) noexcept;

/** The number of the icon of Z, and how many times wider than the others SELECT is in its place. */
constexpr int SelectIcon = 7;
constexpr float icon_width(int icon) noexcept {
    return icon == SelectIcon ? 2.25f : 1;
}

/** Moves the buttons in a layout ("blo") to where they are on the console, and the light on them to the round shape. */
void fit_layout(uint8_t* layout) noexcept;

}  // namespace vita
