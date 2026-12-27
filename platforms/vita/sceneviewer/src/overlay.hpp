#pragma once
/**
 * Text written by the CPU into a finished picture. It needs no shader, so it also works when the
 * shader compiler is missing, and it adds nothing to the GPU times that it shows.
 */
#include <cstdint>

namespace viewer {

struct Picture {
    uint32_t* pixels;  // A8B8G8R8
    uint32_t stride, width, height;
};

/** Draws with a dark background. Returns the y of the next line. '\n' starts a new line. */
uint32_t drawText(const Picture& picture, uint32_t x, uint32_t y, uint32_t scale, const char* text);

}  // namespace viewer
