#include "texture_convert.hpp"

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

constexpr uint32_t MaxSide = 1024;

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
    std::array<uint32_t, MaxSide> x, y;

    MortonTable(uint32_t width, uint32_t height) {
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

bool convert_cmpr_level(const uint8_t* in, uint32_t width, uint32_t height, bool keepTransparency, uint8_t* out) {
    const uint32_t w = std::max(1u, width / 4), h = std::max(1u, height / 4);
    const MortonTable morton(w, h);
    bool black = false;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            black |= convert_cmpr_block(cmpr_block(in, width, x, y), keepTransparency, out + (morton.x[x] | morton.y[y]) * 8);
        }
    }
    return black;
}

/** Calls texel(x, y, block, index in the block) for every texel inside the level. */
template <class F>
void each_texel(const uint8_t* level, uint32_t width, uint32_t height, const BlockShape& b, F texel) {
    const uint32_t across = blocks(width, b.width);
    for (uint32_t by = 0; by * b.height < height; by++) {
        for (uint32_t bx = 0; bx < across; bx++) {
            const uint8_t* const block = level + (by * across + bx) * b.bytes;
            const uint32_t top = by * b.height, left = bx * b.width;
            const uint32_t rows = std::min(b.height, height - top), columns = std::min(b.width, width - left);
            for (uint32_t y = 0; y < rows; y++) {
                for (uint32_t x = 0; x < columns; x++) {
                    texel(left + x, top + y, block, y * b.width + x);
                }
            }
        }
    }
}

template <typename T>
void put(uint8_t* out, uint32_t index, uint32_t value) {
    reinterpret_cast<T*>(out)[index] = T(value);
}

/** One level in anything but UBC1. `place` gives the index of a texel. */
template <class Place>
void convert_level(const TextureSource& s, const uint32_t* colors, NativeFormat format, const uint8_t* in, uint32_t width,
                   uint32_t height, Place place, uint8_t* out) {
    if (s.format == CMPR) {
        for (uint32_t by = 0; by * 4 < height; by++) {
            for (uint32_t bx = 0; bx * 4 < width; bx++) {
                const uint8_t* const b = cmpr_block(in, width, bx, by);
                const auto palette = cmpr_colors(half(b), half(b + 2));
                for (uint32_t y = 0; y < std::min(4u, height - by * 4); y++) {
                    for (uint32_t x = 0; x < std::min(4u, width - bx * 4); x++) {
                        put<uint32_t>(out, place(bx * 4 + x, by * 4 + y), palette[b[4 + y] >> (6 - 2 * x) & 3]);
                    }
                }
            }
        }
        return;
    }
    const auto run = [&](auto texel) { each_texel(in, width, height, block_shape(s.format), texel); };
    switch (s.format) {
    case I4:
    case C4:
        if (format == NativeFormat::P4) {
            run([&](uint32_t x, uint32_t y, const uint8_t* b, uint32_t i) {
                const uint32_t at = place(x, y), v = b[i / 2] >> (i % 2 == 0 ? 4 : 0) & 15;
                out[at / 2] = uint8_t(at % 2 == 0 ? (out[at / 2] & 0xF0) | v : (out[at / 2] & 0x0F) | v << 4);
            });
        } else {
            run([&](uint32_t x, uint32_t y, const uint8_t* b, uint32_t i) {
                const uint32_t v = b[i / 2] >> (i % 2 == 0 ? 4 : 0) & 15;
                out[place(x, y)] = uint8_t(format == NativeFormat::P8 ? v : v * 17);
            });
        }
        break;
    case I8:
    case C8:
        run([&](uint32_t x, uint32_t y, const uint8_t* b, uint32_t i) { out[place(x, y)] = b[i]; });
        break;
    case IA4:
        run([&](uint32_t x, uint32_t y, const uint8_t* b, uint32_t i) {
            put<uint16_t>(out, place(x, y), (b[i] & 15u) * 17 | (b[i] >> 4) * 17u << 8);
        });
        break;
    case IA8:
        run([&](uint32_t x, uint32_t y, const uint8_t* b, uint32_t i) { put<uint16_t>(out, place(x, y), half(b + 2 * i)); });
        break;
    case RGB565:
        run([&](uint32_t x, uint32_t y, const uint8_t* b, uint32_t i) { put<uint16_t>(out, place(x, y), half(b + 2 * i)); });
        break;
    case RGB5A3:
        if (format == NativeFormat::U1U5U5U5) {
            run([&](uint32_t x, uint32_t y, const uint8_t* b, uint32_t i) {
                const uint32_t v = half(b + 2 * i);
                const auto wider = [](uint32_t c) { return c << 1 | c >> 3; };  // from 4 bits to 5
                put<uint16_t>(out, place(x, y), v & 0x8000 ? v :
                              (v & 0x7000 ? 0x8000 : 0) | wider(v >> 8 & 15) << 10 | wider(v >> 4 & 15) << 5 | wider(v & 15));
            });
        } else {
            run([&](uint32_t x, uint32_t y, const uint8_t* b, uint32_t i) {
                put<uint32_t>(out, place(x, y), from_rgb5a3(half(b + 2 * i)));
            });
        }
        break;
    case C14X2:
        run([&](uint32_t x, uint32_t y, const uint8_t* b, uint32_t i) {
            put<uint32_t>(out, place(x, y), colors[half(b + 2 * i) & 0x3FFF]);
        });
        break;
    default:  // RGBA8: AR AR ..., then GB GB ...
        run([&](uint32_t x, uint32_t y, const uint8_t* b, uint32_t i) {
            put<uint32_t>(out, place(x, y), rgba(b[2 * i + 1], b[32 + 2 * i], b[33 + 2 * i], b[2 * i]));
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
            convert_level(s, colors.data(), layout.format, in, width, height,
                          [&](uint32_t x, uint32_t y) { return morton.x[x] | morton.y[y]; }, out);
        } else {
            const uint32_t stride = linear_stride(width);
            convert_level(s, colors.data(), layout.format, in, width, height,
                          [&](uint32_t x, uint32_t y) { return y * stride + x; }, out);
        }
        in += blocks(width, b.width) * blocks(height, b.height) * b.bytes;
        out += level_bytes(layout, width, height);
    }
    return black;
}

}  // namespace vita::gx
