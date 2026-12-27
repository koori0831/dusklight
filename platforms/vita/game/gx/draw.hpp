#pragma once
/** Turns one draw of the command stream, with the state of the moment, into work for the GPU. */
#include <dolphin/gx.h>

#include <cstdint>

namespace vita::gx {

struct DrawCall {
    GXPrimitive primitive;
    GXVtxFmt format;
    uint32_t vertexCount;
    uint32_t vertexSize;      // bytes of one vertex in the stream
    const uint8_t* vertices;  // big endian, as the game writes them
    const uint16_t* indices = nullptr;  // for triangles with their own indices, not aligned
    uint32_t indexCount = 0;
};

void draw(const DrawCall& call) noexcept;

/** Hands the triangles that wait for more of the same state to the GPU. */
void flush_draws() noexcept;

/** What was drawn since the last call, and how long that took on this side. */
struct DrawCounts {
    uint32_t draws = 0, states = 0, batches = 0, vertices = 0;
    uint32_t stateTime = 0, vertexTime = 0;  // microseconds
    uint64_t firstDraw = 0;                  // when it began
};
DrawCounts take_draw_counts() noexcept;

}  // namespace vita::gx
