#pragma once
/** Shadows of characters, of whose ground only as much is drawn as the shadow needs, see gx/shadows.hpp. */
#include <dolphin/gx.h>
#include <dolphin/mtx.h>

namespace vita {

/** What is drawn from here to the end is the picture of a shadow, which has a number below eight in every frame. */
void start_shadow_picture(u32 number);
void end_shadow_picture();

/**
 * Draws the ground around a character, three corners for each triangle and in the order of GX_CULL_FRONT and GX_CULL_BACK turned
 * around, as the lists of the game have them. The rows of the matrix lead from the world to the picture, from 0 to 1.
 */
void draw_shadow_ground(u32 number, const Mtx toPicture, const Vec* vertices, u32 count);

}  // namespace vita
