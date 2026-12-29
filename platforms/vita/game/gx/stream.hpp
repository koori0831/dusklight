#pragma once
/** What the commands of our own need to write to the command stream. Only for the thread of the game. */
#include <cstdint>

#include "dolphin/gx/__gx.h"
#include "drawing_thread.hpp"
#include "gx/fifo.hpp"
#include "internal.hpp"

namespace vita::gx {

/** Room for the data of a command. The buffer has far more of it than the largest one needs. */
inline uint8_t* take_stream(uint32_t bytes) {
    using namespace aurora::gx::fifo::detail;
    constexpr aurora::Module Log{"gx"};
    AURORA_ASSERT(!sInDisplayList && bytes <= sBufferCapacity - sBufferSize, "no room for {} bytes in the stream", bytes);
    uint8_t* const place = sBufferData + sBufferSize;
    sBufferSize += bytes;
    return place;
}

/** Starts a command that draws. As GXBegin, it first writes the state that the front end still holds back. */
inline void begin_drawing(uint16_t command) {
    if (__gx->dirtyState != 0) {
        __GXSetDirtyState();
    }
    if (*reinterpret_cast<u32*>(&__gx->vNum) != 0) {
        __GXSendFlushPrim();
    }
    aurora::gx::fifo::write_u8(CommandPrefix);
    aurora::gx::fifo::write_u16(command);
}

}  // namespace vita::gx
