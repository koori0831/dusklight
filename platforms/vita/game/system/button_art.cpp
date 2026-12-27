#include <vita/button_art.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

namespace vita {
namespace {

// The game's A, B, X and Y are at the places of these.
enum class Symbol : uint8_t { None, Cross, Square, Circle, Triangle, Select };

enum class Look : uint8_t {
    Bright,    // only the symbol, which is white. It lies over a texture with the button
    Button,    // only the button, white with a dark edge
    Dark,      // a white button with a dark symbol
    Inverted,  // a black button with a white symbol
    Star,      // like Dark, with the points of "press it again and again"
    Empty,     // nothing: the symbol is part of the button
};

struct Art {
    const char* name;
    Symbol symbol;
    Look look;
    uint8_t white = 255;  // how bright the button is
};

constexpr Art Arts[] = {
    // The display while the game is played, and menus
    {"tt_zelda_button_a_text.bti", Symbol::Cross, Look::Bright},
    {"tt_zelda_button_a_8ia.bti", Symbol::Cross, Look::Bright},
    {"tt_zelda_button_b_text.bti", Symbol::Square, Look::Bright},
    {"tt_ia4_bbtn.bti", Symbol::Square, Look::Inverted},
    {"tt_zelda_button_x_text.bti", Symbol::Circle, Look::Bright},
    {"tt_zelda_button_x_base.bti", Symbol::Circle, Look::Button, 204},
    {"tt_zelda_button_x.bti", Symbol::Circle, Look::Dark, 204},
    {"tt_zelda_button_y_text.bti", Symbol::Triangle, Look::Bright},
    {"tt_zelda_button_y_base.bti", Symbol::Triangle, Look::Button, 204},
    {"tt_zelda_button_y.bti", Symbol::Triangle, Look::Dark, 204},
    {"im_zelda_button_z_text.bti", Symbol::Select, Look::Empty},
    {"im_zelda_button_z_base.bti", Symbol::Select, Look::Dark},
    {"im_z_button_02.bti", Symbol::Select, Look::Empty},
    // Between the letters of a message
    {"font_00.bti", Symbol::Cross, Look::Dark},
    {"font_01.bti", Symbol::Square, Look::Dark},
    {"font_02.bti", Symbol::Circle, Look::Dark},
    {"font_03.bti", Symbol::Triangle, Look::Dark},
    {"font_06.bti", Symbol::Select, Look::Dark},
    {"font_12.bti", Symbol::Cross, Look::Star},
    {"font_24.bti", Symbol::Square, Look::Dark},
    {"font_37.bti", Symbol::Select, Look::Dark},
};

// ---------------------------------------------------------------------------------------------
// Shapes, as the distance to their edge. It is negative inside.

struct Point {
    float x, y;
};

float to_segment(Point p, Point a, Point b) {
    const float x = b.x - a.x, y = b.y - a.y;
    const float along = std::clamp(((p.x - a.x) * x + (p.y - a.y) * y) / (x * x + y * y), 0.0f, 1.0f);
    return std::hypot(p.x - a.x - along * x, p.y - a.y - along * y);
}

/** Lines from each point to the next one. */
template <size_t N>
float to_lines(Point p, const Point (&points)[N], float scale, Point move = {0, 0}) {
    float nearest = 1e9f;
    for (size_t i = 0; i + 1 < N; i++) {
        nearest = std::min(nearest, to_segment(p, {points[i].x * scale + move.x, points[i].y * scale + move.y},
                                               {points[i + 1].x * scale + move.x, points[i + 1].y * scale + move.y}));
    }
    return nearest;
}

/** A rectangle with round corners around the origin. */
float to_round_box(Point p, float halfWidth, float halfHeight, float corner) {
    const float x = std::abs(p.x) - halfWidth + corner, y = std::abs(p.y) - halfHeight + corner;
    return std::hypot(std::max(x, 0.0f), std::max(y, 0.0f)) + std::min(std::max(x, y), 0.0f) - corner;
}

/** A symbol that fills a circle of the radius, or a word of three letters that is as wide. */
float to_symbol(Symbol symbol, Point p, float radius, float line) {
    const float reach = radius - line / 2;
    switch (symbol) {
    case Symbol::Cross: {
        static constexpr Point Down[] = {{-0.76f, -0.76f}, {0.76f, 0.76f}}, Up[] = {{-0.76f, 0.76f}, {0.76f, -0.76f}};
        return std::min(to_lines(p, Down, reach), to_lines(p, Up, reach)) - line / 2;
    }
    case Symbol::Square: {
        static constexpr Point Corners[] = {{-0.8f, -0.8f}, {0.8f, -0.8f}, {0.8f, 0.8f}, {-0.8f, 0.8f}, {-0.8f, -0.8f}};
        return to_lines(p, Corners, reach) - line / 2;
    }
    case Symbol::Circle:
        return std::abs(std::hypot(p.x, p.y) - reach * 0.94f) - line / 2;
    case Symbol::Triangle: {
        static constexpr Point Corners[] = {{0, -0.95f}, {0.95f, 0.7f}, {-0.95f, 0.7f}, {0, -0.95f}};
        return to_lines(p, Corners, reach) - line / 2;
    }
    case Symbol::Select: {
        // S, E and L. A letter is two units high and one wide.
        static constexpr Point S[] = {{1, -1}, {0, -1}, {0, 0}, {1, 0}, {1, 1}, {0, 1}}, E[] = {{1, -1}, {0, -1}, {0, 1}, {1, 1}}, Middle[] = {{0, 0}, {0.9f, 0}},
                               L[] = {{0, -1}, {0, 1}, {1, 1}};
        const float width = (2 * reach - 2 * line * 2) / 3, step = width + 2 * line;
        const auto letter = [&](const auto& points, float place) { return to_lines(p, points, width, {-reach + place * step, 0}); };
        return std::min({letter(S, 0), letter(E, 1), letter(Middle, 1), letter(L, 2)}) - line / 2;
    }
    default:
        return 1e9f;
    }
}

float cover(float distance) {
    return std::clamp(0.5f - distance, 0.0f, 1.0f);
}

struct Shade {
    float light, alpha;
};

Shade shade(const Art& art, Point p, float width, float height) {
    const float radius = std::min(width, height) / 2;
    if (art.look == Look::Empty) {
        return {0, 0};
    }
    if (art.look == Look::Bright) {
        return {1, cover(to_symbol(art.symbol, p, radius - 0.5f, std::max(radius * 0.27f, 2.0f)))};
    }
    const bool word = art.symbol == Symbol::Select;
    const float edge = std::max(radius * 0.1f, 1.2f);
    const float outside = word                     ? to_round_box(p, radius - 0.5f, radius * 0.5f, radius * 0.45f) :
                          art.look == Look::Star ? std::hypot(p.x, p.y) - radius * (0.86f + 0.12f * std::cos(8 * std::atan2(p.y, p.x))) :
                                                    std::hypot(p.x, p.y) - radius + 0.5f;
    const float white = cover(outside + edge) * float(art.white) / 255;
    const float symbol = art.look == Look::Button ? 0 :
                         word                       ? cover(to_symbol(art.symbol, p, radius * 0.72f, std::max(radius * 0.1f, 1.1f))) :
                                                      cover(to_symbol(art.symbol, p, radius * 0.62f, std::max(radius * 0.17f, 1.7f)));
    const float light = art.look == Look::Inverted ? symbol : white * (1 - symbol);
    return {light, cover(outside)};
}

// ---------------------------------------------------------------------------------------------
// Textures of the GameCube

constexpr uint8_t FormatI4 = 0, FormatI8 = 1, FormatIA4 = 2, FormatC4 = 8, PaletteRGB5A3 = 2;

uint32_t number(const uint8_t* bytes, uint32_t count) {
    uint32_t result = 0;
    for (uint32_t i = 0; i < count; i++) {
        result = result << 8 | bytes[i];
    }
    return result;
}

uint32_t level(float value, uint32_t most) {
    return uint32_t(std::lround(value * float(most)));
}

// Our palette: 0 to 7 are black with more and more alpha, 8 to 15 more and more light.
void write_palette(uint8_t* palette) {
    for (uint32_t i = 0; i < 16; i++) {
        const uint32_t light = i < 8 ? 0 : (i - 7) * 31 / 8;
        const uint32_t color = i < 7 ? i << 12 : 0x8000 | light << 10 | light << 5 | light;
        palette[2 * i] = uint8_t(color >> 8);
        palette[2 * i + 1] = uint8_t(color);
    }
}

uint32_t palette_index(Shade s) {
    if (s.alpha < 0.95f) {
        return level(s.alpha, 7);
    }
    return 7 + level(s.light, 8);
}

}  // namespace

bool draw_button(const char* name, uint8_t* image) noexcept {
    const auto* const art = std::find_if(std::begin(Arts), std::end(Arts), [&](const Art& each) { return std::strcmp(each.name, name) == 0; });
    if (art == std::end(Arts) || image == nullptr) {
        return false;
    }
    const uint32_t format = image[0], width = number(image + 2, 2), height = number(image + 4, 2);
    uint8_t* const texels = image + number(image + 0x1C, 4);
    if (format == FormatC4) {
        if (image[9] != PaletteRGB5A3 || number(image + 10, 2) < 16) {
            return false;
        }
        write_palette(image + number(image + 12, 4));
    } else if (format != FormatI4 && format != FormatI8 && format != FormatIA4) {
        return false;
    }
    // Blocks of 32 bytes
    const bool half = format == FormatI4 || format == FormatC4;
    const uint32_t blockWidth = 8, blockHeight = half ? 8 : 4;
    const uint32_t across = (width + blockWidth - 1) / blockWidth;
    for (uint32_t y = 0; y < (height + blockHeight - 1) / blockHeight * blockHeight; y++) {
        for (uint32_t x = 0; x < across * blockWidth; x++) {
            Shade s{0, 0};
            if (x < width && y < height) {
                s = shade(*art, {float(x) + 0.5f - float(width) / 2, float(y) + 0.5f - float(height) / 2}, float(width), float(height));
            }
            const uint32_t block = y / blockHeight * across + x / blockWidth;
            const uint32_t place = y % blockHeight * blockWidth + x % blockWidth;
            uint8_t& target = texels[block * 32 + (half ? place / 2 : place)];
            if (half) {
                const uint32_t value = format == FormatI4 ? level(s.alpha, 15) : palette_index(s);
                target = place % 2 == 0 ? uint8_t((target & 0x0F) | value << 4) : uint8_t((target & 0xF0) | value);
            } else {
                target = format == FormatI8 ? uint8_t(level(s.alpha, 255)) : uint8_t(level(s.alpha, 15) << 4 | level(s.light, 15));
            }
        }
    }
    return true;
}

}  // namespace vita
