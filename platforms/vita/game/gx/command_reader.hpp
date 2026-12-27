#pragma once
/** Reads the command stream of the GameCube's GPU. */
#include <dolphin/gx.h>

#include <cstdint>

namespace vita::gx {

struct ReadResult {
    uint32_t bytes;
    bool drawDone;  // stopped after the command that tells the game that the GPU got here
};

ReadResult read_commands(const uint8_t* data, uint32_t size) noexcept;

/** Bytes of one vertex in the stream. */
uint32_t vertex_size(GXVtxFmt format) noexcept;

}  // namespace vita::gx
