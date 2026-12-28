#pragma once
/**
 * The buttons of the Vita, in place of those of the GameCube in the textures of the game. All of them
 * are shapes that are computed here, in the size and the format that the texture has on the disc.
 */
#include <cstdint>

namespace vita {

/** Draws over the image if `name`, the name of the file without its folder, is that of a button. False if it is not. */
bool draw_button(const char* name, uint8_t* image) noexcept;

/** Moves the light on the buttons X, Y and Z to where our buttons are, if this is a layout ("blo"). */
void place_highlights(uint8_t* layout) noexcept;

}  // namespace vita
