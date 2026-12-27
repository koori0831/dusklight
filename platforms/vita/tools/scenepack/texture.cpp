#include "texture.hpp"

#include <algorithm>
#include <bit>

namespace scenepack {

using namespace dusk::vita;

namespace {

/** GXTexFmt and the CI formats. */
enum : uint8_t {
    GcI4 = 0,
    GcI8 = 1,
    GcIA4 = 2,
    GcIA8 = 3,
    GcRGB565 = 4,
    GcRGB5A3 = 5,
    GcRGBA8 = 6,
    GcC4 = 8,
    GcC8 = 9,
    GcC14X2 = 10,
    GcCMPR = 14,
};

struct BlockShape {
    uint32_t width, height, bytes;
};

BlockShape gcBlock(uint8_t format) {
    switch (format) {
    case GcI4:
    case GcC4:
    case GcCMPR:
        return {8, 8, 32};
    case GcI8:
    case GcIA4:
    case GcC8:
        return {8, 4, 32};
    case GcIA8:
    case GcRGB565:
    case GcRGB5A3:
    case GcC14X2:
        return {4, 4, 32};
    case GcRGBA8:
        return {4, 4, 64};
    default:
        throw Error("unknown texture format " + std::to_string(format));
    }
}

uint32_t alignUp(uint32_t value, uint32_t alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

struct Rgba {
    uint8_t r, g, b, a;
};

uint8_t expand(uint32_t value, uint32_t bits) {
    return uint8_t(value * 255 / ((1u << bits) - 1));
}

Rgba fromRgb565(uint16_t v) {
    return {expand(v >> 11, 5), expand(v >> 5 & 63, 6), expand(v & 31, 5), 255};
}

Rgba fromRgb5a3(uint16_t v) {
    if (v & 0x8000) {
        return {expand(v >> 10 & 31, 5), expand(v >> 5 & 31, 5), expand(v & 31, 5), 255};
    }
    return {expand(v >> 8 & 15, 4), expand(v >> 4 & 15, 4), expand(v & 15, 4), expand(v >> 12 & 7, 3)};
}

Rgba fromIa8(uint16_t v) {
    const uint8_t i = uint8_t(v), a = uint8_t(v >> 8);
    return {i, i, i, a};
}

struct Level {
    View data;
    uint32_t width, height;
};

std::vector<Level> levels(const Timg& t, uint32_t count) {
    const BlockShape block = gcBlock(t.format);
    std::vector<Level> result;
    size_t offset = t.header.u32(0x1C);
    if (offset == 0) {
        throw Error(t.name + ": the texture has no texels here");
    }
    uint32_t w = t.width, h = t.height;
    for (uint32_t i = 0; i < count; i++) {
        const size_t bytes = size_t(alignUp(w, block.width) / block.width) *
                             (alignUp(h, block.height) / block.height) * block.bytes;
        result.push_back({t.header.sub(offset, bytes), w, h});
        offset += bytes;
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
    }
    return result;
}

std::vector<Rgba> palette(const Timg& t) {
    std::vector<Rgba> colors(t.format == GcC4 ? 16 : t.format == GcC8 ? 256 : 16384, Rgba{0, 0, 0, 0});
    const View data = t.header.from(t.header.u32(0x0C));
    for (size_t i = 0; i < t.paletteCount && i < colors.size(); i++) {
        const uint16_t v = data.u16(2 * i);
        colors[i] = t.paletteFormat == 0 ? fromIa8(v) : t.paletteFormat == 1 ? fromRgb565(v) : fromRgb5a3(v);
    }
    return colors;
}

/** Calls texel(x, y, block data, index in the block) for every texel inside the level. */
template <class F>
void eachTexel(const Level& level, uint8_t format, F texel) {
    const BlockShape b = gcBlock(format);
    const uint32_t across = alignUp(level.width, b.width) / b.width;
    for (uint32_t y = 0; y < level.height; y++) {
        for (uint32_t x = 0; x < level.width; x++) {
            const size_t block = size_t(y / b.height) * across + x / b.width;
            texel(x, y, level.data.at(block * b.bytes, b.bytes), (y % b.height) * b.width + x % b.width);
        }
    }
}

/** The four colours of a CMPR block; the fourth of a three-colour block is transparent. */
std::array<Rgba, 4> cmprColors(uint16_t c0, uint16_t c1) {
    const Rgba a = fromRgb565(c0), b = fromRgb565(c1);
    const auto mix = [&](int wa, int wb, int shift, uint8_t alpha) {
        return Rgba{uint8_t((a.r * wa + b.r * wb) >> shift), uint8_t((a.g * wa + b.g * wb) >> shift),
                    uint8_t((a.b * wa + b.b * wb) >> shift), alpha};
    };
    if (c0 > c1) {
        return {a, b, mix(5, 3, 3, 255), mix(3, 5, 3, 255)};
    }
    return {a, b, mix(1, 1, 1, 255), mix(1, 1, 1, 0)};
}

const uint8_t* cmprSubBlock(const Level& level, uint32_t bx, uint32_t by) {
    // 8x8 macro blocks of 2x2 DXT1 blocks
    const uint32_t across = alignUp(level.width, 8) / 8;
    const size_t macro = size_t(by / 2) * across + bx / 2;
    return level.data.at(macro * 32 + (by % 2 * 2 + bx % 2) * 8, 8);
}

std::vector<Rgba> decode(const Timg& t, const Level& level) {
    std::vector<Rgba> out(size_t(level.width) * level.height);
    if (t.format == GcCMPR) {
        for (uint32_t y = 0; y < level.height; y++) {
            for (uint32_t x = 0; x < level.width; x++) {
                const uint8_t* b = cmprSubBlock(level, x / 4, y / 4);
                const auto colors = cmprColors(uint16_t(b[0] << 8 | b[1]), uint16_t(b[2] << 8 | b[3]));
                out[size_t(y) * level.width + x] = colors[b[4 + y % 4] >> (6 - 2 * (x % 4)) & 3];
            }
        }
        return out;
    }
    const bool indexed = t.format >= GcC4 && t.format <= GcC14X2;
    const std::vector<Rgba> colors = indexed ? palette(t) : std::vector<Rgba>();
    eachTexel(level, t.format, [&](uint32_t x, uint32_t y, const uint8_t* b, uint32_t i) {
        const auto half = [&] { return uint16_t(b[2 * i] << 8 | b[2 * i + 1]); };
        const uint8_t nibble = b[i / 2] >> (i % 2 == 0 ? 4 : 0) & 15;
        Rgba& c = out[size_t(y) * level.width + x];
        switch (t.format) {
        case GcI4:
            c = {uint8_t(nibble * 17), uint8_t(nibble * 17), uint8_t(nibble * 17), uint8_t(nibble * 17)};
            break;
        case GcI8:
            c = {b[i], b[i], b[i], b[i]};
            break;
        case GcIA4: {
            const uint8_t v = uint8_t((b[i] & 15) * 17);
            c = {v, v, v, uint8_t((b[i] >> 4) * 17)};
            break;
        }
        case GcIA8:
            c = fromIa8(half());
            break;
        case GcRGB565:
            c = fromRgb565(half());
            break;
        case GcRGB5A3:
            c = fromRgb5a3(half());
            break;
        case GcRGBA8:  // AR AR ..., then GB GB ...
            c = {b[2 * i + 1], b[32 + 2 * i], b[32 + 2 * i + 1], b[2 * i]};
            break;
        case GcC4:
            c = colors[nibble];
            break;
        case GcC8:
            c = colors[b[i]];
            break;
        default:
            c = colors[half() & 0x3FFF];
            break;
        }
    });
    return out;
}

/** A CMPR block as UBC1. The endpoints are little endian and the first texel is in the low bits. */
void convertCmprBlock(const uint8_t* in, bool keepTransparency, uint8_t* out, bool& transparent) {
    uint16_t c0 = uint16_t(in[0] << 8 | in[1]), c1 = uint16_t(in[2] << 8 | in[3]);
    std::array<uint8_t, 16> index;
    bool hasTransparent = false;
    for (int i = 0; i < 16; i++) {
        index[size_t(i)] = in[4 + i / 4] >> (6 - 2 * (i % 4)) & 3;
        hasTransparent |= index[size_t(i)] == 3;
    }
    if (c0 <= c1 && hasTransparent) {
        if (keepTransparency) {
            transparent = true;
        } else if (c0 == c1) {
            for (uint8_t& i : index) {
                i = 0;  // every colour of the block is the same
            }
        } else {
            // Four-colour mode: swap the endpoints, and take the nearer third for the average.
            static constexpr std::array<uint8_t, 4> Swapped{1, 0, 2, 2};
            std::swap(c0, c1);
            for (uint8_t& i : index) {
                i = Swapped[i];
            }
        }
    }
    out[0] = uint8_t(c0);
    out[1] = uint8_t(c0 >> 8);
    out[2] = uint8_t(c1);
    out[3] = uint8_t(c1 >> 8);
    for (int row = 0; row < 4; row++) {
        out[4 + row] = uint8_t(index[size_t(4 * row)] | index[size_t(4 * row + 1)] << 2 |
                               index[size_t(4 * row + 2)] << 4 | index[size_t(4 * row + 3)] << 6);
    }
}

void put16(uint8_t* out, uint32_t value) {
    out[0] = uint8_t(value);
    out[1] = uint8_t(value >> 8);
}

}  // namespace

uint32_t mortonIndex(uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
    const uint32_t side = std::min(width, height);
    const uint32_t bits = uint32_t(std::bit_width(side)) - 1;
    const uint32_t square = (x >> bits) | (y >> bits);
    uint32_t index = square << (2 * bits);
    for (uint32_t bit = 0; bit < bits; bit++) {
        index |= (x >> bit & 1) << (2 * bit + 1) | (y >> bit & 1) << (2 * bit);
    }
    return index;
}

Bytes decodeOriginal(const Timg& timg) {
    const auto texels = decode(timg, levels(timg, 1).front());
    Bytes out(texels.size() * 4);
    std::memcpy(out.data(), texels.data(), out.size());
    return out;
}

NativeTexture convertTexture(const Timg& timg, bool keepTransparency) {
    if (!std::has_single_bit(unsigned(timg.width)) || !std::has_single_bit(unsigned(timg.height)) ||
        timg.width > 1024 || timg.height > 1024) {
        throw Error(timg.name + ": texture size " + std::to_string(timg.width) + "x" +
                    std::to_string(timg.height) + " is not supported");
    }
    NativeTexture out;
    // The GPU has no level smaller than the shorter side allows.
    const uint32_t most = uint32_t(std::bit_width(unsigned(std::min(timg.width, timg.height))));
    const auto chain = levels(timg, std::min<uint32_t>(timg.mips, most));
    out.mips = uint8_t(chain.size());

    std::vector<std::vector<Rgba>> decoded;
    for (const Level& level : chain) {
        decoded.push_back(decode(timg, level));
        const uint32_t stride = std::max(8u, level.width);  // linear rows are 8 texels at least
        const size_t start = out.compat.size();
        out.compat.resize(start + size_t(stride) * level.height * 4);
        for (uint32_t y = 0; y < level.height; y++) {
            std::memcpy(&out.compat[start + size_t(y) * stride * 4],
                        &decoded.back()[size_t(y) * level.width], size_t(level.width) * 4);
        }
    }

    if (timg.format == GcCMPR) {
        out.format = PackFormatUBC1;
        for (const Level& level : chain) {
            const uint32_t w = std::max(1u, level.width / 4), h = std::max(1u, level.height / 4);
            const size_t start = out.data.size();
            out.data.resize(start + size_t(w) * h * 8);
            for (uint32_t y = 0; y < h; y++) {
                for (uint32_t x = 0; x < w; x++) {
                    convertCmprBlock(cmprSubBlock(level, x, y), keepTransparency,
                                     &out.data[start + size_t(mortonIndex(x, y, w, h)) * 8],
                                     out.transparentTexels);
                }
            }
        }
        return out;
    }

    uint32_t bits = 8;
    std::vector<Rgba> colors;
    switch (timg.format) {
    case GcI4:
    case GcC4:
        out.format = PackFormatP4;
        bits = 4;
        if (timg.format == GcC4) {
            colors = palette(timg);
        } else {
            for (int i = 0; i < 16; i++) {
                const uint8_t v = uint8_t(i * 17);
                colors.push_back({v, v, v, v});
            }
        }
        break;
    case GcC8:
        out.format = PackFormatP8;
        colors = palette(timg);
        break;
    case GcI8:
        out.format = PackFormatU8;
        break;
    case GcIA4:
    case GcIA8:
        out.format = PackFormatU8U8;
        bits = 16;
        break;
    case GcRGB565:
        out.format = PackFormatU5U6U5;
        bits = 16;
        break;
    case GcRGB5A3: {
        bool partial = false;
        for (const auto& level : decoded) {
            for (const Rgba& c : level) {
                partial |= c.a != 0 && c.a != 255;
            }
        }
        out.format = partial ? PackFormatU8U8U8U8 : PackFormatU1U5U5U5;
        bits = partial ? 32 : 16;
        break;
    }
    default:
        out.format = PackFormatU8U8U8U8;
        bits = 32;
        break;
    }
    out.palette.resize(colors.size() * 4);
    if (!colors.empty()) {
        std::memcpy(out.palette.data(), colors.data(), out.palette.size());
    }

    for (size_t l = 0; l < chain.size(); l++) {
        const Level& level = chain[l];
        const size_t start = out.data.size();
        out.data.resize(start + (size_t(level.width) * level.height * bits + 7) / 8);
        const auto write = [&](uint32_t x, uint32_t y, uint8_t index) {
            const Rgba c = decoded[l][size_t(y) * level.width + x];
            const size_t at = mortonIndex(x, y, level.width, level.height);
            uint8_t* texel = &out.data[start + at * bits / 8];
            switch (out.format) {
            case PackFormatP4:
                *texel |= uint8_t(index << (at % 2 * 4));
                break;
            case PackFormatP8:
                *texel = index;
                break;
            case PackFormatU8:
                *texel = c.r;
                break;
            case PackFormatU8U8:
                texel[0] = c.r;
                texel[1] = c.a;
                break;
            case PackFormatU5U6U5:
                put16(texel, uint32_t(c.r >> 3) << 11 | uint32_t(c.g >> 2) << 5 | uint32_t(c.b >> 3));
                break;
            case PackFormatU1U5U5U5:
                put16(texel, uint32_t(c.a >> 7) << 15 | uint32_t(c.r >> 3) << 10 |
                                 uint32_t(c.g >> 3) << 5 | uint32_t(c.b >> 3));
                break;
            default:
                std::memcpy(texel, &c, 4);
                break;
            }
        };
        if (out.format == PackFormatP4 || out.format == PackFormatP8) {
            eachTexel(level, timg.format, [&](uint32_t x, uint32_t y, const uint8_t* b, uint32_t i) {
                write(x, y, out.format == PackFormatP8 ? b[i] : b[i / 2] >> (i % 2 == 0 ? 4 : 0) & 15);
            });
        } else {
            for (uint32_t y = 0; y < level.height; y++) {
                for (uint32_t x = 0; x < level.width; x++) {
                    write(x, y, 0);
                }
            }
        }
    }
    return out;
}

Bytes decodeNative(const NativeTexture& t, uint32_t width, uint32_t height) {
    Bytes out(size_t(width) * height * 4);
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            Rgba c{};
            if (t.format == PackFormatUBC1) {
                const uint32_t w = std::max(1u, width / 4), h = std::max(1u, height / 4);
                const uint8_t* b = &t.data[size_t(mortonIndex(x / 4, y / 4, w, h)) * 8];
                const uint16_t c0 = uint16_t(b[0] | b[1] << 8), c1 = uint16_t(b[2] | b[3] << 8);
                const Rgba p = fromRgb565(c0), q = fromRgb565(c1);
                const int index = b[4 + y % 4] >> (2 * (x % 4)) & 3;
                const auto mix = [&](int wp, int wq, int d) {
                    return Rgba{uint8_t((p.r * wp + q.r * wq) / d), uint8_t((p.g * wp + q.g * wq) / d),
                                uint8_t((p.b * wp + q.b * wq) / d), 255};
                };
                if (c0 > c1) {
                    c = index == 0 ? p : index == 1 ? q : index == 2 ? mix(2, 1, 3) : mix(1, 2, 3);
                } else {
                    c = index == 0 ? p : index == 1 ? q : index == 2 ? mix(1, 1, 2) : Rgba{0, 0, 0, 0};
                }
            } else {
                const size_t at = mortonIndex(x, y, width, height);
                const auto half = [&] { return uint16_t(t.data[2 * at] | t.data[2 * at + 1] << 8); };
                switch (t.format) {
                case PackFormatP4:
                    std::memcpy(&c, &t.palette[size_t(t.data[at / 2] >> (at % 2 * 4) & 15) * 4], 4);
                    break;
                case PackFormatP8:
                    std::memcpy(&c, &t.palette[size_t(t.data[at]) * 4], 4);
                    break;
                case PackFormatU8:
                    c = {t.data[at], t.data[at], t.data[at], t.data[at]};
                    break;
                case PackFormatU8U8:
                    c = {t.data[2 * at], t.data[2 * at], t.data[2 * at], t.data[2 * at + 1]};
                    break;
                case PackFormatU5U6U5:
                    c = fromRgb565(half());
                    break;
                case PackFormatU1U5U5U5:
                    c = fromRgb5a3(uint16_t(half() | 0x8000));
                    c.a = half() >> 15 ? 255 : 0;
                    break;
                default:
                    std::memcpy(&c, &t.data[4 * at], 4);
                    break;
                }
            }
            std::memcpy(&out[(size_t(y) * width + x) * 4], &c, 4);
        }
    }
    return out;
}

}  // namespace scenepack
