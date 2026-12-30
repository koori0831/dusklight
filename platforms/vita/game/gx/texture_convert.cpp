#include "texture_convert.hpp"

#include <arm_neon.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <vector>

namespace vita::gx {
namespace {

/** GXTexFmt and the colour index formats. */
enum : uint32_t {
    I4 = 0,
    I8 = 1,
    IA4 = 2,
    IA8 = 3,
    RGB565 = 4,
    RGB5A3 = 5,
    RGBA8 = 6,
    C4 = 8,
    C8 = 9,
    C14X2 = 10,
    CMPR = 14,
};

struct BlockShape {
    uint32_t width, height, bytes;
};

BlockShape block_shape(uint32_t format) {
    switch (format) {
    case I4:
    case C4:
    case CMPR:
        return {8, 8, 32};
    case I8:
    case IA4:
    case C8:
        return {8, 4, 32};
    case IA8:
    case RGB565:
    case RGB5A3:
    case C14X2:
        return {4, 4, 32};
    case RGBA8:
        return {4, 4, 64};
    default:
        return {0, 0, 0};
    }
}

uint32_t blocks(uint32_t texels, uint32_t block) {
    return (texels + block - 1) / block;
}

uint16_t half(const uint8_t* p) {
    return uint16_t(p[0] << 8 | p[1]);
}

/** Red in the lowest byte. */
uint32_t rgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    return r | g << 8 | b << 16 | a << 24;
}

uint32_t expand5(uint32_t v) { return v << 3 | v >> 2; }
uint32_t expand6(uint32_t v) { return v << 2 | v >> 4; }
uint32_t expand4(uint32_t v) { return v * 17; }
uint32_t expand3(uint32_t v) { return v << 5 | v << 2 | v >> 1; }

uint32_t from_rgb565(uint32_t v) {
    return rgba(expand5(v >> 11), expand6(v >> 5 & 63), expand5(v & 31), 255);
}

uint32_t from_rgb5a3(uint32_t v) {
    if (v & 0x8000) {
        return rgba(expand5(v >> 10 & 31), expand5(v >> 5 & 31), expand5(v & 31), 255);
    }
    return rgba(expand4(v >> 8 & 15), expand4(v >> 4 & 15), expand4(v & 15), expand3(v >> 12 & 7));
}

uint32_t from_ia8(uint32_t v) {
    const uint32_t i = v & 255;
    return rgba(i, i, i, v >> 8);
}

/** Bits of the position in Morton order, y in the lowest one, for squares of the shorter side. */
struct MortonTable {
    std::vector<uint32_t> x, y;

    MortonTable(uint32_t width, uint32_t height) : x(width), y(height) {
        const uint32_t bits = uint32_t(std::bit_width(std::min(width, height))) - 1;
        const auto spread = [bits](uint32_t v) {
            uint32_t index = (v >> bits) << (2 * bits);
            for (uint32_t bit = 0; bit < bits; bit++) {
                index |= (v >> bit & 1) << (2 * bit);
            }
            return index;
        };
        for (uint32_t i = 0; i < width; i++) {
            const uint32_t square = i >> bits << (2 * bits);
            x[i] = (spread(i) & ((1u << (2 * bits)) - 1)) << 1 | square;
        }
        for (uint32_t i = 0; i < height; i++) {
            y[i] = spread(i);
        }
    }
};

uint32_t bits_per_texel(NativeFormat format) {
    switch (format) {
    case NativeFormat::UBC1:
    case NativeFormat::P4:
        return 4;
    case NativeFormat::P8:
    case NativeFormat::U8:
        return 8;
    case NativeFormat::U8U8:
    case NativeFormat::U5U6U5:
    case NativeFormat::U1U5U5U5:
        return 16;
    default:
        return 32;
    }
}

/** RGB5A3 has 1 or 3 bits of alpha for each texel. One is enough if all are clear or opaque. */
bool has_partial_alpha(const TextureSource& s) {
    const uint32_t count = source_bytes(s) / 2;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t v = half(s.data + 2 * i);
        if ((v & 0x8000) == 0 && (v & 0x7000) != 0 && (v & 0x7000) != 0x7000) {
            return true;
        }
    }
    return false;
}

/** The four colours of a CMPR block. */
std::array<uint32_t, 4> cmpr_colors(uint32_t c0, uint32_t c1) {
    const uint32_t a = from_rgb565(c0), b = from_rgb565(c1);
    const auto mix = [&](uint32_t wa, uint32_t wb, uint32_t shift, uint32_t alpha) {
        const auto part = [&](int s) { return ((a >> s & 255) * wa + (b >> s & 255) * wb) >> shift; };
        return rgba(part(0), part(8), part(16), alpha);
    };
    if (c0 > c1) {
        return {a, b, mix(5, 3, 3, 255), mix(3, 5, 3, 255)};
    }
    return {a, b, mix(1, 1, 1, 255), mix(1, 1, 1, 0)};
}

/** The 4x4 texel block (bx, by): 8x8 blocks of 2x2 of them. */
const uint8_t* cmpr_block(const uint8_t* level, uint32_t width, uint32_t bx, uint32_t by) {
    return level + (by / 2 * blocks(width, 8) + bx / 2) * 32 + (by % 2 * 2 + bx % 2) * 8;
}

/** The texel numbers of a row, first texel in the high bits, to first in the low bits. */
uint8_t reverse_pairs(uint8_t v) {
    v = uint8_t(v >> 4 | v << 4);
    return uint8_t((v & 0x33) << 2 | (v >> 2 & 0x33));
}

/** True if the block has transparent texels that become black. */
bool convert_cmpr_block(const uint8_t* in, bool keepTransparency, uint8_t* out) {
    uint32_t c0 = half(in), c1 = half(in + 2);
    std::array<uint8_t, 4> rows{reverse_pairs(in[4]), reverse_pairs(in[5]), reverse_pairs(in[6]), reverse_pairs(in[7])};
    bool black = false;
    if (c0 <= c1) {
        bool transparent = false;
        for (const uint8_t row : rows) {
            transparent |= (row & row >> 1 & 0x55) != 0;
        }
        if (transparent && keepTransparency) {
            black = true;
        } else if (transparent && c0 == c1) {
            rows = {};  // every colour of the block is the same
        } else if (transparent) {
            // Four-colour mode: swap the endpoints, and take the nearer third for the average.
            static constexpr std::array<uint8_t, 4> Swapped{1, 0, 2, 2};
            std::swap(c0, c1);
            for (uint8_t& row : rows) {
                uint8_t changed = 0;
                for (int i = 0; i < 8; i += 2) {
                    changed |= uint8_t(Swapped[row >> i & 3] << i);
                }
                row = changed;
            }
        }
    }
    const std::array<uint8_t, 8> block{uint8_t(c0), uint8_t(c0 >> 8), uint8_t(c1), uint8_t(c1 >> 8), rows[0], rows[1], rows[2], rows[3]};
    std::memcpy(out, block.data(), block.size());
    return black;
}

/**
 * The four blocks of 8x8 texels at once, which also lie next to each other in Morton order. False if one of them has
 * transparent texels: those take the way above.
 */
bool convert_opaque_cmpr(const uint8_t* in, uint8_t* out) {
    const uint8x16x2_t blocks{vld1q_u8(in), vld1q_u8(in + 16)};
    const uint8x16_t isRow = vreinterpretq_u8_u64(vdupq_n_u64(0xFFFFFFFF00000000));
    uint8x16x2_t converted;
    uint8x16_t transparent = vdupq_n_u8(0);
    for (int i = 0; i < 2; i++) {
        const uint16x8_t colors = vreinterpretq_u16_u8(vrev16q_u8(blocks.val[i]));
        uint8x16_t rows = vsliq_n_u8(vshrq_n_u8(blocks.val[i], 4), blocks.val[i], 4);
        rows = vorrq_u8(vshlq_n_u8(vandq_u8(rows, vdupq_n_u8(0x33)), 2), vandq_u8(vshrq_n_u8(rows, 2), vdupq_n_u8(0x33)));
        // c0 <= c1, spread from the first lane of the block to all of it
        const uint16x8_t threeColors = vcleq_u16(colors, vreinterpretq_u16_u32(vshrq_n_u32(vreinterpretq_u32_u16(colors), 16)));
        const uint32x4_t inBlock = vreinterpretq_u32_s32(vnegq_s32(vreinterpretq_s32_u32(vandq_u32(vreinterpretq_u32_u16(threeColors), vdupq_n_u32(1)))));
        const uint8x16_t last = vandq_u8(vandq_u8(rows, vshrq_n_u8(rows, 1)), vdupq_n_u8(0x55));
        const uint32x4_t ofRows = vreinterpretq_u32_u64(vshlq_n_u64(vreinterpretq_u64_u32(inBlock), 32));
        transparent = vorrq_u8(transparent, vandq_u8(last, vreinterpretq_u8_u32(ofRows)));
        converted.val[i] = vbslq_u8(isRow, rows, vreinterpretq_u8_u16(colors));
    }
    const uint32x2_t some = vreinterpret_u32_u8(vorr_u8(vget_low_u8(transparent), vget_high_u8(transparent)));
    if ((vget_lane_u32(some, 0) | vget_lane_u32(some, 1)) != 0) {
        return false;
    }
    // Upper left, lower left, upper right, lower right.
    vst1_u8(out, vget_low_u8(converted.val[0]));
    vst1_u8(out + 8, vget_low_u8(converted.val[1]));
    vst1_u8(out + 16, vget_high_u8(converted.val[0]));
    vst1_u8(out + 24, vget_high_u8(converted.val[1]));
    return true;
}

bool convert_cmpr_level(const uint8_t* in, uint32_t width, uint32_t height, bool keepTransparency, uint8_t* out) {
    const uint32_t w = std::max(1u, width / 4), h = std::max(1u, height / 4);
    const MortonTable morton(w, h);
    bool black = false;
    if (w == 1 || h == 1) {
        for (uint32_t y = 0; y < h; y++) {
            for (uint32_t x = 0; x < w; x++) {
                black |= convert_cmpr_block(cmpr_block(in, width, x, y), keepTransparency, out + (morton.x[x] | morton.y[y]) * 8);
            }
        }
        return black;
    }
    for (uint32_t y = 0; y < h; y += 2) {
        for (uint32_t x = 0; x < w; x += 2, in += 32) {
            uint8_t* const place = out + (morton.x[x] | morton.y[y]) * 8;
            if (!convert_opaque_cmpr(in, place)) {
                black |= convert_cmpr_block(in, keepTransparency, place);
                black |= convert_cmpr_block(in + 8, keepTransparency, place + 16);
                black |= convert_cmpr_block(in + 16, keepTransparency, place + 8);
                black |= convert_cmpr_block(in + 24, keepTransparency, place + 24);
            }
        }
    }
    return black;
}

/** 8x8 texels of 4 bits to the same in Morton order: the first texel in the low bits, y before x. */
void convert_nibbles(const uint8_t* in, uint8_t* out) {
    // Rows 0, 2, 4, 6 and rows 1, 3, 5, 7. Each byte has two texels, the first one in the high bits.
    const uint32x4x2_t rows = vld2q_u32(reinterpret_cast<const uint32_t*>(in));
    const uint8x16_t upper = vreinterpretq_u8_u32(rows.val[0]), lower = vreinterpretq_u8_u32(rows.val[1]);
    const uint8x16_t first = vsriq_n_u8(lower, upper, 4);   // x even: the upper one below, the lower one above
    const uint8x16_t second = vsliq_n_u8(upper, lower, 4);  // x odd
    const uint8x16x2_t squares = vzipq_u8(first, second);   // of 2x2 texels, four in a row
    const uint16x8_t top = vreinterpretq_u16_u8(squares.val[0]), bottom = vreinterpretq_u16_u8(squares.val[1]);
    const uint16x4x2_t a = vzip_u16(vget_low_u16(top), vget_high_u16(top));
    const uint16x4x2_t b = vzip_u16(vget_low_u16(bottom), vget_high_u16(bottom));
    auto* const halves = reinterpret_cast<uint16_t*>(out);
    vst1_u16(halves, a.val[0]);
    vst1_u16(halves + 4, b.val[0]);
    vst1_u16(halves + 8, a.val[1]);
    vst1_u16(halves + 12, b.val[1]);
}

/** Where the texels of a level go. */
struct Destination {
    uint8_t* out;
    uint32_t width, height;
    uint32_t stride;             // of a linear texture, in texels
    const MortonTable* morton;   // of a swizzled one
};

/** Without a call, which would take longer than the copy. */
template <uint32_t Bytes>
void copy_row(void* to, const void* from) {
    static_assert(Bytes == 8 || Bytes % 16 == 0);
    auto* const out = static_cast<uint8_t*>(to);
    const auto* const in = static_cast<const uint8_t*>(from);
    if constexpr (Bytes == 8) {
        vst1_u8(out, vld1_u8(in));
    } else {
        for (uint32_t i = 0; i < Bytes; i += 16) {
            vst1q_u8(out + i, vld1q_u8(in + i));
        }
    }
}

/**
 * Converts a level block by block: `decode(block, texels)` writes the texels of one, row by row. In Morton order each
 * square of 4x4 texels lies in one piece.
 */
template <typename T, uint32_t Width, uint32_t Height, class Decode>
void convert_blocks(const uint8_t* in, uint32_t blockBytes, const Destination& to, Decode decode) {
    alignas(16) T texels[Height][Width];
    T* const out = reinterpret_cast<T*>(to.out);
    const bool inSquares = to.morton != nullptr && to.width >= 4 && to.height >= 4;
    for (uint32_t top = 0; top < to.height; top += Height) {
        for (uint32_t left = 0; left < to.width; left += Width, in += blockBytes) {
            decode(in, &texels[0][0]);
            const uint32_t rows = std::min(Height, to.height - top), columns = std::min(Width, to.width - left);
            if (inSquares) {
                for (uint32_t y = 0; y < rows; y += 4) {
                    for (uint32_t x = 0; x < columns; x += 4) {
                        T* const square = out + (to.morton->x[left + x] | to.morton->y[top + y]);
                        const T *const a = &texels[y][x], *const b = a + Width, *const c = b + Width, *const d = c + Width;
                        square[0] = a[0], square[1] = b[0], square[2] = a[1], square[3] = b[1];
                        square[4] = c[0], square[5] = d[0], square[6] = c[1], square[7] = d[1];
                        square[8] = a[2], square[9] = b[2], square[10] = a[3], square[11] = b[3];
                        square[12] = c[2], square[13] = d[2], square[14] = c[3], square[15] = d[3];
                    }
                }
            } else if (to.morton != nullptr) {
                for (uint32_t y = 0; y < rows; y++) {
                    for (uint32_t x = 0; x < columns; x++) {
                        out[to.morton->x[left + x] | to.morton->y[top + y]] = texels[y][x];
                    }
                }
            } else {
                T* row = out + top * to.stride + left;
                for (uint32_t y = 0; y < rows; y++, row += to.stride) {
                    if (columns == Width) {
                        copy_row<Width * sizeof(T)>(row, texels[y]);
                    } else {
                        std::copy_n(texels[y], columns, row);
                    }
                }
            }
        }
    }
}

/** The 64 texels of a block of 4 bits each. */
void widen_nibbles(const uint8_t* in, uint8_t* out, bool gray) {
    const uint8x16_t low = vdupq_n_u8(15);
    for (uint32_t i = 0; i < 2; i++) {
        const uint8x16_t pairs = vld1q_u8(in + 16 * i);
        uint8x16x2_t texels = vzipq_u8(vshrq_n_u8(pairs, 4), vandq_u8(pairs, low));
        if (gray) {
            texels.val[0] = vsliq_n_u8(texels.val[0], texels.val[0], 4);
            texels.val[1] = vsliq_n_u8(texels.val[1], texels.val[1], 4);
        }
        vst1q_u8(out + 32 * i, texels.val[0]);
        vst1q_u8(out + 32 * i + 16, texels.val[1]);
    }
}

void decode_cmpr(const uint8_t* in, uint32_t* out) {
    for (uint32_t i = 0; i < 4; i++, in += 8) {
        const auto palette = cmpr_colors(half(in), half(in + 2));
        uint32_t* row = out + i / 2 * 32 + i % 2 * 4;
        for (uint32_t y = 0; y < 4; y++, row += 8) {
            const uint32_t v = in[4 + y];
            row[0] = palette[v >> 6];
            row[1] = palette[v >> 4 & 3];
            row[2] = palette[v >> 2 & 3];
            row[3] = palette[v & 3];
        }
    }
}

/** One level in anything but UBC1. */
void convert_level(uint32_t from, const uint32_t* colors, NativeFormat format, const uint8_t* in, const Destination& to) {
    switch (from) {
    case CMPR:
        convert_blocks<uint32_t, 8, 8>(in, 32, to, decode_cmpr);
        break;
    case I4:
    case C4:
        if (format == NativeFormat::P4 && to.width >= 8 && to.height >= 8) {
            for (uint32_t y = 0; y < to.height; y += 8) {
                for (uint32_t x = 0; x < to.width; x += 8, in += 32) {
                    convert_nibbles(in, to.out + (to.morton->x[x] | to.morton->y[y]) / 2);
                }
            }
        } else if (format == NativeFormat::P4) {
            std::memset(to.out, 0, (to.width * to.height + 1) / 2);
            for (uint32_t y = 0; y < to.height; y++) {
                for (uint32_t x = 0; x < to.width; x++) {
                    const uint32_t i = y % 8 * 8 + x % 8, block = y / 8 * blocks(to.width, 8) + x / 8;
                    const uint32_t v = in[block * 32 + i / 2] >> (i % 2 == 0 ? 4 : 0) & 15;
                    const uint32_t at = to.morton->x[x] | to.morton->y[y];
                    to.out[at / 2] = uint8_t(at % 2 == 0 ? (to.out[at / 2] & 0xF0) | v : (to.out[at / 2] & 0x0F) | v << 4);
                }
            }
        } else {
            convert_blocks<uint8_t, 8, 8>(in, 32, to, [gray = format != NativeFormat::P8](const uint8_t* b, uint8_t* t) { widen_nibbles(b, t, gray); });
        }
        break;
    case I8:
    case C8:
        convert_blocks<uint8_t, 8, 4>(in, 32, to, [](const uint8_t* b, uint8_t* t) { copy_row<32>(t, b); });
        break;
    case IA4:
        convert_blocks<uint16_t, 8, 4>(in, 32, to, [](const uint8_t* b, uint16_t* t) {
            for (uint32_t i = 0; i < 32; i++) {
                t[i] = uint16_t((b[i] & 15u) * 17 | (b[i] >> 4) * 17u << 8);
            }
        });
        break;
    case IA8:
    case RGB565:
        convert_blocks<uint16_t, 4, 4>(in, 32, to, [](const uint8_t* b, uint16_t* t) {
            for (uint32_t i = 0; i < 16; i++) {
                t[i] = half(b + 2 * i);
            }
        });
        break;
    case RGB5A3:
        if (format == NativeFormat::U1U5U5U5) {
            convert_blocks<uint16_t, 4, 4>(in, 32, to, [](const uint8_t* b, uint16_t* t) {
                for (uint32_t i = 0; i < 16; i++) {
                    const uint32_t v = half(b + 2 * i);
                    const auto wider = [](uint32_t c) { return c << 1 | c >> 3; };  // from 4 bits to 5
                    t[i] = uint16_t(v & 0x8000 ? v : (v & 0x7000 ? 0x8000 : 0) | wider(v >> 8 & 15) << 10 | wider(v >> 4 & 15) << 5 | wider(v & 15));
                }
            });
        } else {
            convert_blocks<uint32_t, 4, 4>(in, 32, to, [](const uint8_t* b, uint32_t* t) {
                for (uint32_t i = 0; i < 16; i++) {
                    t[i] = from_rgb5a3(half(b + 2 * i));
                }
            });
        }
        break;
    case C14X2:
        convert_blocks<uint32_t, 4, 4>(in, 32, to, [colors](const uint8_t* b, uint32_t* t) {
            for (uint32_t i = 0; i < 16; i++) {
                t[i] = colors[half(b + 2 * i) & 0x3FFF];
            }
        });
        break;
    default:  // RGBA8: AR AR ..., then GB GB ...
        convert_blocks<uint32_t, 4, 4>(in, 64, to, [](const uint8_t* b, uint32_t* t) {
            const uint8x16x2_t ar = vld2q_u8(b), gb = vld2q_u8(b + 32);
            vst4q_u8(reinterpret_cast<uint8_t*>(t), (uint8x16x4_t{ar.val[1], gb.val[0], gb.val[1], ar.val[0]}));
        });
        break;
    }
}

/** Texels from one row to the next in a linear texture. */
uint32_t linear_stride(uint32_t width) {
    return (width + 7) & ~7u;
}

uint32_t level_bytes(const NativeLayout& layout, uint32_t width, uint32_t height) {
    if (layout.format == NativeFormat::UBC1) {
        return std::max(1u, width / 4) * std::max(1u, height / 4) * 8;
    }
    return ((layout.swizzled ? width : linear_stride(width)) * height * bits_per_texel(layout.format) + 7) / 8;
}

}  // namespace

uint32_t source_bytes(const TextureSource& s) noexcept {
    const BlockShape b = block_shape(s.format);
    if (b.bytes == 0 || s.width == 0 || s.height == 0) {
        return 0;
    }
    uint32_t bytes = 0;
    for (uint32_t i = 0; i < s.levels; i++) {
        bytes += blocks(std::max(1u, s.width >> i), b.width) * blocks(std::max(1u, s.height >> i), b.height) * b.bytes;
    }
    return bytes;
}

NativeLayout native_layout(const TextureSource& s, const PaletteSource&) noexcept {
    NativeLayout layout{};
    layout.swizzled = std::has_single_bit(s.width) && std::has_single_bit(s.height);
    // The GPU has no level smaller than the shorter side allows.
    const uint32_t most = layout.swizzled ? uint32_t(std::bit_width(std::min(s.width, s.height))) : 1;
    layout.levels = uint8_t(std::clamp(s.levels, 1u, most));
    switch (s.format) {
    case I4:
    case C4:
        layout.format = layout.swizzled ? NativeFormat::P4 : s.format == I4 ? NativeFormat::U8 : NativeFormat::P8;
        layout.grayPalette = s.format == I4 && layout.swizzled;
        break;
    case I8:
        layout.format = NativeFormat::U8;
        break;
    case C8:
        layout.format = NativeFormat::P8;
        break;
    case IA4:
    case IA8:
        layout.format = NativeFormat::U8U8;
        break;
    case RGB565:
        layout.format = NativeFormat::U5U6U5;
        break;
    case RGB5A3:
        layout.format = has_partial_alpha(s) ? NativeFormat::U8U8U8U8 : NativeFormat::U1U5U5U5;
        break;
    case CMPR:
        layout.format = layout.swizzled ? NativeFormat::UBC1 : NativeFormat::U8U8U8U8;
        break;
    default:
        layout.format = NativeFormat::U8U8U8U8;
        break;
    }
    for (uint32_t i = 0; i < layout.levels; i++) {
        layout.bytes += level_bytes(layout, std::max(1u, s.width >> i), std::max(1u, s.height >> i));
    }
    return layout;
}

void convert_palette(const PaletteSource& palette, uint32_t count, uint32_t* out) noexcept {
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t v = i < palette.entries ? half(palette.data + 2 * i) : 0;
        out[i] = i >= palette.entries ? 0 : palette.format == 0 ? from_ia8(v) : palette.format == 1 ? from_rgb565(v) : from_rgb5a3(v);
    }
}

bool convert_texture(const TextureSource& s, const PaletteSource& palette, const NativeLayout& layout, bool keepTransparency,
                     uint8_t* out) noexcept {
    std::vector<uint32_t> colors;
    if (s.format == C14X2) {
        colors.resize(16384);
        convert_palette(palette, 16384, colors.data());
    }
    const BlockShape b = block_shape(s.format);
    const uint8_t* in = s.data;
    bool black = false;
    for (uint32_t i = 0; i < layout.levels; i++) {
        const uint32_t width = std::max(1u, s.width >> i), height = std::max(1u, s.height >> i);
        if (layout.format == NativeFormat::UBC1) {
            black |= convert_cmpr_level(in, width, height, keepTransparency, out);
        } else if (layout.swizzled) {
            const MortonTable morton(width, height);
            convert_level(s.format, colors.data(), layout.format, in, {out, width, height, 0, &morton});
        } else {
            convert_level(s.format, colors.data(), layout.format, in, {out, width, height, linear_stride(width), nullptr});
        }
        in += blocks(width, b.width) * blocks(height, b.height) * b.bytes;
        out += level_bytes(layout, width, height);
    }
    return black;
}

}  // namespace vita::gx
