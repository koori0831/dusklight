#pragma once
/** Copies that are too short for memcpy, which is a call into a module of the system. */
#include <arm_neon.h>

#include <cstdint>
#include <cstring>

namespace vita::gx {

/** `bytes` has to be a multiple of four. */
inline void copy_words(void* to, const void* from, uint32_t bytes) noexcept {
    auto* out = static_cast<uint8_t*>(to);
    const auto* in = static_cast<const uint8_t*>(from);
    for (; bytes >= 32; bytes -= 32, in += 32, out += 32) {
        const uint8x16x2_t both{vld1q_u8(in), vld1q_u8(in + 16)};
        vst1q_u8(out, both.val[0]);
        vst1q_u8(out + 16, both.val[1]);
    }
    if (bytes >= 16) {
        vst1q_u8(out, vld1q_u8(in));
        in += 16, out += 16, bytes -= 16;
    }
    for (; bytes >= 4; bytes -= 4, in += 4, out += 4) {
        uint32_t word;
        std::memcpy(&word, in, sizeof word);
        std::memcpy(out, &word, sizeof word);
    }
}

}  // namespace vita::gx
