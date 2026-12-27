#pragma once

#include <cstdint>
#include <cstring>

namespace vita {

/** The most that one group of Yaz0 data takes and gives: 8 copies of the longest kind. */
constexpr int32_t Yaz0GroupInput = 1 + 8 * 3, Yaz0GroupOutput = 8 * (0xFF + 0x12);

/**
 * Unpacks Yaz0 data for as long as whole groups of 8 entries cannot run into the end of the output.
 * Starts and stops in front of a group, and leaves the rest to the caller. A group may start up to
 * and including last_input. Returns the number of bytes written.
 */
inline uint32_t unpack_yaz0_groups(uint8_t*& input, const uint8_t* last_input, uint8_t*& output, const uint8_t* output_end) {
    const uint8_t* in = input;
    uint8_t* out = output;
    while (in <= last_input && output_end - out >= Yaz0GroupOutput) {
        uint32_t flags = *in++;
        if (flags == 0xFF) {
            std::memcpy(out, in, 8);
            out += 8;
            in += 8;
            continue;
        }
        // The bit above the flags says when all eight are used up.
        for (flags = flags << 24 | 1u << 23; flags != 1u << 31; flags <<= 1) {
            if ((flags & 1u << 31) != 0) {
                *out++ = *in++;
                continue;
            }
            const uint32_t distance = ((in[0] & 0x0Fu) << 8 | in[1]) + 1;
            int32_t length = in[0] >> 4;
            in += 2;
            length = length == 0 ? *in++ + 0x12 : length + 2;
            const uint8_t* from = out - distance;
            uint8_t* const end = out + length;
            // Whole words may write past the end of the copy: there is room, and the next entry
            // writes over it.
            if (distance >= 8) {
                do {
                    std::memcpy(out, from, 8);
                    out += 8;
                    from += 8;
                } while (out < end);
            } else if (distance == 1) {
                std::memset(out, *from, length);
            } else {
                do {
                    *out++ = *from++;
                } while (out < end);
            }
            out = end;
        }
    }
    const uint32_t written = out - output;
    input = const_cast<uint8_t*>(in);
    output = out;
    return written;
}

}  // namespace vita
