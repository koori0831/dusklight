/**
 * The buffer between the GX functions and the renderer. The commands are read on the thread that
 * wrote them, at the end of every draw, so the buffer stays short and in the cache.
 * The interface is that of lib/gx/fifo.cpp of Aurora (MIT license).
 */
#include "gx/fifo.hpp"

#include <algorithm>
#include <cstdlib>
#include <utility>

#include "command_reader.hpp"

namespace aurora::gx::fifo {

namespace detail {
uint8_t* sBufferData = nullptr;
uint32_t sBufferSize = 0;
uint32_t sBufferCapacity = 0;
bool sInDisplayList = false;
uint8_t* sDlBuffer = nullptr;
uint32_t sDlSize = 0;
uint32_t sDlWritePos = 0;
}  // namespace detail

namespace {

constexpr Module Log{"gx"};
constexpr uint32_t FirstCapacity = 256 * 1024;

bool sFrameActive = false;
bool sReading = false;
DrawDoneCallback sDrawDone = nullptr;

void readAll() noexcept {
    if (sReading) {
        return;  // from the callback below: the loop reads what it wrote
    }
    sReading = true;
    uint32_t done = 0;
    while (done < detail::sBufferSize) {
        const vita::gx::ReadResult result = vita::gx::read_commands(detail::sBufferData + done, detail::sBufferSize - done);
        done += result.bytes;
        if (result.drawDone && sDrawDone != nullptr) {
            sDrawDone();
        }
    }
    detail::sBufferSize = 0;
    sReading = false;
}

}  // namespace

ProcessingMode processing_mode() noexcept { return ProcessingMode::Inline; }

void begin_frame() noexcept { sFrameActive = true; }
void end_frame() noexcept { sFrameActive = false; }

void write_data_grow(const void* data, uint32_t length) {
    const uint32_t needed = detail::sBufferSize + length;
    const uint32_t capacity = std::max({FirstCapacity, detail::sBufferCapacity * 2, needed});
    auto* buffer = static_cast<uint8_t*>(std::realloc(detail::sBufferData, capacity));
    AURORA_ASSERT(buffer != nullptr, "no memory for {} bytes of commands", capacity);
    detail::sBufferData = buffer;
    detail::sBufferCapacity = capacity;
    std::memcpy(buffer + detail::sBufferSize, data, length);
    detail::sBufferSize = needed;
}

void patch_u32(uint32_t offset, uint32_t value) {
    const uint32_t swapped = bswap(value);
    std::memcpy(detail::sBufferData + offset, &swapped, sizeof swapped);
}

void publish() noexcept {
    if (sFrameActive && !detail::sInDisplayList) {
        readAll();
    }
}

void finish_draw() noexcept { publish(); }

void drain() { readAll(); }

DrawDoneCallback set_draw_done_callback(DrawDoneCallback callback) noexcept { return std::exchange(sDrawDone, callback); }

void begin_display_list(uint8_t* buffer, uint32_t size) {
    detail::sInDisplayList = true;
    detail::sDlBuffer = buffer;
    detail::sDlSize = size;
    detail::sDlWritePos = 0;
}

uint32_t end_display_list() {
    // The size of a display list is a multiple of 32. Zero is the command that does nothing.
    const uint32_t padded = (detail::sDlWritePos + 31) & ~31u;
    const uint32_t end = std::min(padded, detail::sDlSize);
    if (detail::sDlWritePos < end) {
        std::memset(detail::sDlBuffer + detail::sDlWritePos, 0, end - detail::sDlWritePos);
    }
    detail::sInDisplayList = false;
    detail::sDlBuffer = nullptr;
    detail::sDlSize = 0;
    detail::sDlWritePos = 0;
    return padded;
}

bool in_display_list() { return detail::sInDisplayList; }

const uint8_t* get_buffer_data() { return detail::sBufferData; }
uint32_t get_buffer_size() { return detail::sBufferSize; }
void clear_buffer() { detail::sBufferSize = 0; }

}  // namespace aurora::gx::fifo
