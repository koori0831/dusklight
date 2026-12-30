#pragma once
/**
 * Leaves out a part of what the GPU does for the world, so that the log of a console tells what that part costs. For
 * tours: a report starts with every change. The picture looks wrong meanwhile.
 */
#include <cstdint>

namespace vita::gpu_trial {

enum Trial : uint32_t {
    Everything,
    NoPixels,       // vertices, and what a scene costs in any case
    SmallTextures,  // white ones of 8x8 texels, so that the memory has nothing to do for them
    QuarterPixels,  // half of the width and of the height
    NoBlending,     // without the draws that are mixed with what lies behind
    NoAlphaTest,    // without the draws that leave out pixels
    TiledDepth,     // the depth in the order of the tiles. Looks right
    NoCopy,         // no copy of the picture in the middle of it, which cuts the scene in two
    Trials
};

/** From the next picture on. */
void set(uint32_t trial) noexcept;

}  // namespace vita::gpu_trial
