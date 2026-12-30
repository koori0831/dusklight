#pragma once
/** Effects that work on the whole picture. They have their own small programs and do not go through GX. */
#include <cstdint>

namespace vita::gx {

/** For the drawing thread, see vita/effects.hpp. */
struct BloomSettings {
    float threshold, radiusX, radiusY, gain;
    float add[4];  // of the glow with half, a quarter... of the size of the first one
    float color[3], keep;
    float tint[4];  // the last one says how much of it
    uint32_t screen, glows;
};

/** Compiles the programs, rather at the start than in the middle of the game. */
void prepare_effects() noexcept;

void draw_bloom(const BloomSettings& settings) noexcept;

}  // namespace vita::gx
