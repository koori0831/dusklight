#pragma once
/** Reads the command stream of the GameCube's GPU. */
#include <dolphin/gx.h>

#include <cstdint>

#include "registers.hpp"

namespace aurora {
class ByteReader;
}

namespace vita::gx {

struct ReadResult {
    uint32_t bytes;
    bool drawDone;  // stopped after the command that tells the game that the GPU got here
};

ReadResult read_commands(const uint8_t* data, uint32_t size) noexcept;

/** The rest of commands of Aurora, after their number. The sizes are those with the number. */
constexpr uint32_t ArrayCommandBytes = 15, TextureCommandBytes = 36;
ArrayUse read_array(uint32_t command, aurora::ByteReader& reader) noexcept;
TextureSetting read_texture(aurora::ByteReader& reader) noexcept;

/** Bytes of one vertex in the stream. */
uint32_t vertex_size(GXVtxFmt format) noexcept;

}  // namespace vita::gx
