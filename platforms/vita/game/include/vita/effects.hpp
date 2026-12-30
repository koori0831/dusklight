#pragma once
/** What the game can ask of the renderer of the Vita beyond GX: the light and the tint of the whole picture, and savings. */
#include <dolphin/gx.h>

namespace vita {

struct Bloom {
    float threshold;    // brightness that does not glow yet, from 0 to 1
    float radius;       // of the blur, as a part of the height of the picture
    float narrow;       // the width of a circle in the picture, as a part of its height in it
    float gain;         // of the brightness, over all steps of the blur
    float spread;       // how much of each wider glow goes into the next narrower one
    GXColor color;      // of the glow. The alpha is what stays of the picture
    bool screen;        // less glow where the picture is bright already
    GXColor tint;       // for the picture without its colors. The alpha says how much of it there is
    bool glows;         // false: only the tint
};

/** Tints the picture so far, and adds the glow of its bright places. */
void draw_bloom(const Bloom& bloom);

/**
 * The next copy of the picture waits until a draw needs it, if none did in the last second. The copies that the game
 * makes in every frame, just in case, cost as much time on the GPU as a part of the world. Only for those: what
 * waits holds all that is drawn by then.
 */
void let_next_copy_wait();

/**
 * What is drawn while this is on lies behind everything else: only where nothing is yet. For the sky, which the game
 * draws first. After the ground most of it is hidden, and the GPU does not have to shade it.
 */
void set_backdrop(bool on);

}  // namespace vita
