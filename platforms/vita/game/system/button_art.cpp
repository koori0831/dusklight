#include <vita/button_art.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <mutex>
#include <span>
#include <string_view>
#include <vector>

namespace vita {
namespace {

// A is the circle, B the cross, X the triangle and Y the square, as in pad.cpp. The sticks carry the letter
// that is next to them on the console: the left one is the control stick, the right one the C stick.
enum class Symbol : uint8_t { None, Cross, Square, Circle, Triangle, Select, Start, LeftStick, RightStick };

enum class Look : uint8_t {
    Bright,    // only the symbol, which is white. It lies over a texture with the button
    Button,    // only the button, white with a dark edge
    Dark,      // a white button with a dark symbol
    Inverted,  // a black button with a white symbol
    Star,      // like Dark, with the points of "press it again and again"
    Stick,     // a white disc with the edge of the stick on it, and the letter in the middle
    Tilted,    // the same stick, held to the left
    Empty,     // nothing: the symbol is part of the button
};

struct Art {
    const char* name;
    Symbol symbol;
    Look look;
    uint8_t white = 255;  // how bright the button is
    // Another shape for the texture, with no more texels than it has on the disc
    uint16_t width = 0, height = 0;
};

// SELECT and START are much wider than Z and S. These are the texels of the button and of the word on it.
constexpr uint16_t LongWidth = 72, LongHeight = 32, WordWidth = 56, WordHeight = 16;
// The four symbols are squares, and so are their buttons, which were of three sizes and shapes on the GameCube.
constexpr uint16_t ButtonTexels = 32, SymbolTexels = 24;

constexpr Art Arts[] = {
    // The display while the game is played, and menus
    {"tt_zelda_button_ab_maru.bti", Symbol::None, Look::Button, 204, ButtonTexels, ButtonTexels},
    {"tt_zelda_button_a_text.bti", Symbol::Circle, Look::Bright, 255, SymbolTexels, SymbolTexels},
    {"tt_zelda_button_a_8ia.bti", Symbol::Circle, Look::Bright, 255, SymbolTexels, SymbolTexels},
    {"tt_zelda_button_b_text.bti", Symbol::Cross, Look::Bright, 255, SymbolTexels, SymbolTexels},
    {"tt_ia4_bbtn.bti", Symbol::Cross, Look::Inverted},
    {"tt_zelda_button_x_text.bti", Symbol::Triangle, Look::Bright, 255, SymbolTexels, SymbolTexels},
    {"tt_zelda_button_x_base.bti", Symbol::Triangle, Look::Button, 204, ButtonTexels, ButtonTexels},
    {"tt_zelda_button_x.bti", Symbol::Triangle, Look::Dark, 204, ButtonTexels, ButtonTexels},
    {"tt_zelda_button_y_text.bti", Symbol::Square, Look::Bright, 255, SymbolTexels, SymbolTexels},
    {"tt_zelda_button_y_base.bti", Symbol::Square, Look::Button, 204, ButtonTexels, ButtonTexels},
    {"tt_zelda_button_y.bti", Symbol::Square, Look::Dark, 204, ButtonTexels, ButtonTexels},
    {"im_zelda_button_z_text.bti", Symbol::Select, Look::Bright, 255, WordWidth, WordHeight},
    {"im_zelda_button_z_base.bti", Symbol::Select, Look::Button, 204, LongWidth, LongHeight},
    {"tt_start_00.bti", Symbol::Start, Look::Bright, 255, WordWidth, WordHeight},
    {"im_z_button_02.bti", Symbol::None, Look::Empty},
    {"tt_ia4_3d_btn.bti", Symbol::LeftStick, Look::Stick},
    {"tt_title3dstickanim_00.bti", Symbol::LeftStick, Look::Stick},
    {"c_stick_anim_otah.10.bti", Symbol::RightStick, Look::Stick},
    // Between the letters of a message, where select_icon() is the Z button
    {"font_00.bti", Symbol::Circle, Look::Dark},
    {"font_01.bti", Symbol::Cross, Look::Dark},
    {"font_02.bti", Symbol::Triangle, Look::Dark},
    {"font_03.bti", Symbol::Square, Look::Dark},
    {"font_12.bti", Symbol::Circle, Look::Star},
    {"font_24.bti", Symbol::Cross, Look::Dark},
    {"font_07_01.bti", Symbol::LeftStick, Look::Stick},
    {"font_07_02.bti", Symbol::LeftStick, Look::Tilted},
    {"font_09.bti", Symbol::RightStick, Look::Stick},
    {"font_09_2.bti", Symbol::RightStick, Look::Stick},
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

/** One of the letters in SELECT and START, which is two units high and one wide. */
float to_letter(char letter, Point p, float unit, Point move) {
    static constexpr Point A[] = {{0, 1}, {0, -1}, {1, -1}, {1, 1}}, C[] = {{1, -1}, {0, -1}, {0, 1}, {1, 1}}, L[] = {{0, -1}, {0, 1}, {1, 1}},
                           R[] = {{0, 1}, {0, -1}, {1, -1}, {1, 0}, {0, 0}}, S[] = {{1, -1}, {0, -1}, {0, 0}, {1, 0}, {1, 1}, {0, 1}},
                           Middle[] = {{0, 0}, {0.9f, 0}}, Leg[] = {{0.4f, 0}, {1, 1}}, Top[] = {{0, -1}, {1, -1}}, Stem[] = {{0.5f, -1}, {0.5f, 1}};
    const auto to = [&](const auto& points) { return to_lines(p, points, unit, move); };
    switch (letter) {
    case 'A': return std::min(to(A), to(Middle));
    case 'C': return to(C);
    case 'E': return std::min(to(C), to(Middle));
    case 'L': return to(L);
    case 'R': return std::min(to(R), to(Leg));
    case 'S': return to(S);
    case 'T': return std::min(to(Top), to(Stem));
    default: return 1e9f;
    }
}

/** A word around the origin. The letters are as far from each other as a line is thick. */
float to_word(std::string_view word, Point p, float halfHeight, float line) {
    const float unit = halfHeight - line / 2, step = unit + 2 * line;
    float nearest = 1e9f, x = -(float(word.size() - 1) * step + unit) / 2;
    for (const char letter : word) {
        nearest = std::min(nearest, to_letter(letter, p, unit, {x, 0}));
        x += step;
    }
    return nearest - line / 2;
}

/** A symbol that fills a circle of the radius. */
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
    case Symbol::LeftStick: {
        static constexpr Point L[] = {{-0.55f, -0.85f}, {-0.55f, 0.85f}, {0.6f, 0.85f}};
        return to_lines(p, L, reach) - line / 2;
    }
    case Symbol::RightStick: {
        static constexpr Point Bow[] = {{-0.55f, 0.85f}, {-0.55f, -0.85f}, {0.25f, -0.85f}, {0.6f, -0.6f}, {0.6f, -0.25f}, {0.25f, 0}, {-0.55f, 0}},
                               Leg[] = {{0.05f, 0}, {0.65f, 0.85f}};
        return std::min(to_lines(p, Bow, reach), to_lines(p, Leg, reach)) - line / 2;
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
    if (art.symbol == Symbol::Select || art.symbol == Symbol::Start) {
        const float outside = to_round_box(p, LongWidth / 2 - 0.5f, 11, 10);
        const float word = cover(to_word(art.symbol == Symbol::Select ? "SELECT" : "START", p, 6.3f, 1.8f));
        return art.look == Look::Bright ? Shade{1, word} : Shade{cover(outside + 1.8f) * float(art.white) / 255 * (art.look == Look::Dark ? 1 - word : 1), cover(outside)};
    }
    if (art.look == Look::Bright) {
        return {1, cover(to_symbol(art.symbol, p, radius - 0.5f, std::max(radius * 0.27f, 2.0f)))};
    }
    const float edge = std::max(radius * 0.1f, 1.2f);
    if (art.look == Look::Stick || art.look == Look::Tilted) {
        const float outside = std::hypot(p.x, p.y) - radius + 0.5f, line = std::max(radius * 0.07f, 0.8f);
        // Tilted, the top of the stick is nearer to the edge and seen from the side
        const Point top = art.look == Look::Tilted ? Point{(p.x + radius * 0.16f) * 1.25f, p.y} : p;
        const float ring = cover(std::abs(std::hypot(top.x, top.y) - radius * 0.72f) - line / 2);
        const float letter = cover(to_symbol(art.symbol, top, radius * 0.5f, std::max(radius * 0.15f, 1.6f)));
        return {cover(outside + edge) * (1 - std::max(ring, letter)), cover(outside)};
    }
    const float outside = art.look == Look::Star ? std::hypot(p.x, p.y) - radius * (0.86f + 0.12f * std::cos(8 * std::atan2(p.y, p.x))) :
                                                   std::hypot(p.x, p.y) - radius + 0.5f;
    const float white = cover(outside + edge) * float(art.white) / 255;
    const float symbol = art.look == Look::Button ? 0 : cover(to_symbol(art.symbol, p, radius * 0.62f, std::max(radius * 0.17f, 1.7f)));
    const float light = art.look == Look::Inverted ? symbol : white * (1 - symbol);
    return {light, cover(outside)};
}

// ---------------------------------------------------------------------------------------------
// Textures of the GameCube

constexpr uint8_t FormatI4 = 0, FormatI8 = 1, FormatIA4 = 2, FormatIA8 = 3, FormatC4 = 8, PaletteRGB5A3 = 2;

uint32_t number(const uint8_t* bytes, uint32_t count) {
    uint32_t result = 0;
    for (uint32_t i = 0; i < count; i++) {
        result = result << 8 | bytes[i];
    }
    return result;
}

// ---------------------------------------------------------------------------------------------
// Layouts of the GameCube ("blo"): blocks with a kind and a size, one for each pane

constexpr uint32_t kind(const char (&name)[5]) {
    return uint32_t(uint8_t(name[0])) << 24 | uint8_t(name[1]) << 16 | uint8_t(name[2]) << 8 | uint8_t(name[3]);
}

constexpr uint64_t tag(const char* name) {
    uint64_t result = 0;
    while (*name != 0) {
        result = result << 8 | uint8_t(*name++);
    }
    return result;
}

/** The part that every pane has. Its place is that of the upper left corner, or of the middle. */
class Pane {
public:
    Pane(uint8_t* data, const uint8_t* parent) : m_data(data), m_parent(parent) {}

    uint64_t name() const { return uint64_t(number(m_data + 0x10, 4)) << 32 | number(m_data + 0x14, 4); }
    const uint8_t* parent() const { return m_parent; }
    const uint8_t* data() const { return m_data; }
    float width() const { return get(0x20); }
    float height() const { return get(0x24); }

    /** The middle in the coordinates of its parent, or of what is in the pane itself. */
    Point middle(bool inside) const {
        const Point half = m_data[0x0D] % 3 == 1 ? Point{0, 0} : Point{width() / 2, height() / 2};
        if (inside) {
            return half;
        }
        const float angle = -get(0x38) * 3.14159265f / 180, c = std::cos(angle), s = std::sin(angle);
        return {get(0x3C) + half.x * c - half.y * s, get(0x40) + half.x * s + half.y * c};
    }

    void place(Point middle, float width, float height) {
        const bool byMiddle = m_data[0x0D] % 3 == 1;
        set(0x20, width);
        set(0x24, height);
        set(0x38, 0);
        set(0x3C, byMiddle ? middle.x : middle.x - width / 2);
        set(0x40, byMiddle ? middle.y : middle.y - height / 2);
    }

    Point place() const { return {get(0x3C), get(0x40)}; }
    void move(Point place) {
        set(0x3C, place.x);
        set(0x40, place.y);
    }

    /** For a box with words, whose place is that of its upper right corner. The words are at that side, or at the left one. */
    void bind_words(bool left) { m_data[0x48 + 0x0E] = left ? BindLeft : BindRight; }

private:
    static constexpr uint8_t BindRight = 1, BindLeft = 2;

    float get(uint32_t offset) const { return std::bit_cast<float>(number(m_data + offset, 4)); }
    void set(uint32_t offset, float value) {
        const uint32_t bits = std::bit_cast<uint32_t>(value);
        for (uint32_t i = 0; i < 4; i++) {
            m_data[offset + i] = uint8_t(bits >> (24 - 8 * i));
        }
    }

    uint8_t* m_data;
    const uint8_t* m_parent;
};

/** The blocks with the names of textures and with the materials. A picture has the number of its material, which chooses from tables. */
class Materials {
public:
    uint8_t *textures = nullptr, *materials = nullptr;

    std::string_view texture(const Pane& pane) const {
        const uint8_t* const which = entry(pane, 0x38, 0x38, 2);
        if (which == nullptr || textures == nullptr) {
            return {};
        }
        const uint8_t* const names = textures + number(textures + 0x0C, 4);
        const uint8_t* const name = names + number(names + 2 + 2 * number(which, 2), 2) + 1;
        return {reinterpret_cast<const char*>(name + 1), name[0]};
    }

    void use_texture_of(const Pane& pane, const Pane& other) const {
        const uint8_t* const from = index(other, 0x38);
        uint8_t* const to = index(pane, 0x38);
        if (from != nullptr && to != nullptr) {
            std::memcpy(to, from, 2);
        }
    }

    /** What black and white in the texture become, or null. Each has red, green, blue and alpha as 16 bit numbers. */
    uint8_t* black(const Pane& pane) const { return entry(pane, 0x92, 0x44, 8); }
    uint8_t* white(const Pane& pane) const { return entry(pane, 0x94, 0x44, 8); }

    /** The four corners of a picture, with four bytes each: the upper two, then the lower two. */
    static uint8_t* corners(const Pane& pane) { return picture(pane) + 0x20; }

private:
    static bool is_picture(const Pane& pane) { return number(pane.data(), 4) == kind("pan2") && number(pane.data() - 8, 4) == kind("PIC2"); }
    static uint8_t* picture(const Pane& pane) { return const_cast<uint8_t*>(pane.data()) + number(pane.data() + 4, 4); }

    /** Where the material of a picture has the number of what it uses from one of the tables. */
    uint8_t* index(const Pane& pane, uint32_t place) const {
        if (materials == nullptr || !is_picture(pane)) {
            return nullptr;
        }
        const uint32_t material = number(picture(pane) + 4, 2);
        if (material == 0xFFFF) {
            return nullptr;
        }
        const uint32_t which = number(materials + number(materials + 0x10, 4) + 2 * material, 2);
        return materials + number(materials + 0x0C, 4) + 0xE8 * which + place;
    }

    uint8_t* entry(const Pane& pane, uint32_t place, uint32_t table, uint32_t size) const {
        const uint8_t* const which = index(pane, place);
        return which == nullptr || number(which, 2) == 0xFFFF ? nullptr : materials + number(materials + table, 4) + size * number(which, 2);
    }
};

/** What lies on SELECT and START as a pane of its own, and fits the shape that the button had. The sizes are parts of that of the button. */
struct Overlay {
    uint64_t pane, button;
    float up, width, height;
    float scale = 1;  // of the button itself
};

// SELECT and START lie flat and are wider than Z and S, whose panes are squares. This is a texel, as a part of the square.
constexpr float LongTexel = 1 / 44.0f;
constexpr Overlay long_light(const char* pane, const char* button, float scale = 1) {
    return {tag(pane), tag(button), 5 * LongTexel, 60 * LongTexel, 9 * LongTexel, scale};
}
constexpr Overlay long_word(const char* pane, const char* button, float scale = 1) {
    return {tag(pane), tag(button), 0, WordWidth * LongTexel, WordHeight * LongTexel, scale};
}
constexpr float StartScale = 39 / 34.0f;  // as large as SELECT, whose square is larger
constexpr Overlay LongOverlays[] = {
    long_light("z_btnl", "zbtn"), long_light("z_btn_l", "z_btn"), long_light("g_zbtn_l", "g_zbtn"),
    long_word("z_btn_t", "zbtn"), long_word("b_text_z", "zbtn"),  long_word("g_zbtn_t", "g_zbtn"),
    long_light("a_btn_l2", "a_btn2", StartScale), long_word("a_btn_t1", "a_btn2", StartScale),
};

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

void set_size(uint8_t* image, uint16_t width, uint16_t height) {
    image[2] = uint8_t(width >> 8);
    image[3] = uint8_t(width);
    image[4] = uint8_t(height >> 8);
    image[5] = uint8_t(height);
}

/** How many texels a block of 32 bytes has. */
struct BlockShape {
    uint32_t width, height;
};

BlockShape block_shape(uint32_t format) {
    return {format == FormatIA8 ? 4u : 8u, format == FormatI4 || format == FormatC4 ? 8u : 4u};
}

uint32_t texel_bytes(uint32_t format, uint32_t width, uint32_t height) {
    const auto [blockWidth, blockHeight] = block_shape(format);
    return (width + blockWidth - 1) / blockWidth * ((height + blockHeight - 1) / blockHeight) * 32;
}

/** What draw() made of a button. */
struct DrawnArt {
    uint32_t format = 0, width = 0, height = 0;
    std::vector<uint8_t> texels;
};

void draw(const Art& art, uint8_t* texels, uint32_t format, uint32_t width, uint32_t height) {
    const bool half = format == FormatI4 || format == FormatC4;
    const auto [blockWidth, blockHeight] = block_shape(format);
    const uint32_t across = (width + blockWidth - 1) / blockWidth;
    for (uint32_t y = 0; y < (height + blockHeight - 1) / blockHeight * blockHeight; y++) {
        for (uint32_t x = 0; x < across * blockWidth; x++) {
            Shade s{0, 0};
            if (x < width && y < height) {
                s = shade(art, {float(x) + 0.5f - float(width) / 2, float(y) + 0.5f - float(height) / 2}, float(width), float(height));
            }
            const uint32_t block = y / blockHeight * across + x / blockWidth;
            const uint32_t place = y % blockHeight * blockWidth + x % blockWidth;
            uint8_t& target = texels[block * 32 + (half ? place / 2 : format == FormatIA8 ? place * 2 : place)];
            if (half) {
                const uint32_t value = format == FormatI4 ? level(s.alpha, 15) : palette_index(s);
                target = place % 2 == 0 ? uint8_t((target & 0x0F) | value << 4) : uint8_t((target & 0xF0) | value);
            } else if (format == FormatIA8) {
                target = uint8_t(level(s.alpha, 255));
                (&target)[1] = uint8_t(level(s.light, 255));
            } else {
                target = format == FormatI8 ? uint8_t(level(s.alpha, 255)) : uint8_t(level(s.alpha, 15) << 4 | level(s.light, 15));
            }
        }
    }
}

/**
 * Where the buttons are on the display while the game is played, and in menus with only two of them: as on the
 * console, each as far from the middle as it is wide. The pictures of X and Y are left of their buttons. All of
 * this is a bit further left than on the GameCube, for the words of A, which have B below them now. SELECT is
 * below Midna, who would hide a part of it.
 */
struct Place {
    uint64_t pane;
    Point place;
    uint64_t parent = tag("cont_n");
};
constexpr float ButtonSize = 28, MapSelectWidth = 50;
constexpr Point PlayMiddle = {-44, 10}, MenuMiddle = {-64, 10};
constexpr Point beside(Point middle, float x, float y) {
    return {middle.x + x, middle.y + y};
}
constexpr Place PlayPlaces[] = {
    {tag("xbtn_n"), beside(PlayMiddle, 0, -ButtonSize)}, {tag("ybtn_n"), beside(PlayMiddle, -ButtonSize, 0)},
    {tag("abtn_n"), beside(PlayMiddle, ButtonSize, 0)},  {tag("bbtn_n"), beside(PlayMiddle, 0, ButtonSize)},
    {tag("item_y_n"), beside(PlayMiddle, -72, 2)},       {tag("item_x_n"), beside(PlayMiddle, -52, -40)},
    {tag("item_b_n"), beside(PlayMiddle, -21, 24)},      {tag("uzu_n"), beside(PlayMiddle, -41, -45)},
    {tag("zbtn_n"), {59, -27}},                          {tag("midona"), {65, -8}, tag("zbtn_n")},
};
constexpr Place MenuPlaces[] = {
    {tag("abtn_n"), beside(MenuMiddle, ButtonSize, 0)},  {tag("bbtn_n"), beside(MenuMiddle, 0, ButtonSize)},
    {tag("abtn_n1"), beside(MenuMiddle, ButtonSize, 0)}, {tag("bbtn_n1"), beside(MenuMiddle, 0, ButtonSize)},
    {tag("uzu_n"), beside(MenuMiddle, -41, -45)},        {tag("g_zbtn_n"), {260, 0}, tag("z_gc_n")},
    {tag("zbtn_n1"), beside(MenuMiddle, ButtonSize, -37)},
};

/**
 * The words that say what a button does. They are next to it: right of A, left of the others. While the game is played
 * the picture of the item on Y is where those of B would be, so they are on the other side.
 */
struct Words {
    uint64_t pane, button, other;
    bool right, rightInPlay;
    float below = 0;  // the place of the button
};
constexpr Words ButtonWords[] = {
    {tag("a_text_n"), tag("abtn_n"), tag("abtn_n1"), true, true},
    {tag("b_text_n"), tag("bbtn_n"), tag("bbtn_n1"), false, true},
    {tag("x_text_n"), tag("xbtn_n"), 0, false, false},
    {tag("y_text_n"), tag("ybtn_n"), 0, false, false},
    {tag("z_text_n"), tag("zbtn_n1"), 0, false, false, 6},  // on the map
};

/** The boxes in the pane are the words themselves and their shadows, which are up to two units away. */
void place_words(std::span<Pane> panes, Pane& words, const Pane& button, bool right, float reach, float below) {
    const Pane* last = nullptr;
    for (const Pane& box : panes) {
        if (box.parent() == words.data()) {
            last = &box;
        }
    }
    if (last == nullptr) {
        return;
    }
    // The place of a box is that of its upper right corner
    const Point old = last->place(), corner = {right ? last->width() : 0, -last->height() / 2};
    for (Pane& box : panes) {
        if (box.parent() == words.data()) {
            const Point place = box.place();
            box.move({place.x - old.x + corner.x, place.y - old.y + corner.y});
            box.bind_words(right);
        }
    }
    const Point middle = button.place();
    words.move({middle.x + (right ? reach : -reach), middle.y + below});
}

// The two greys of the buttons, the upper part of a button and its lower one, and that of the symbols
constexpr uint8_t ButtonGrey = 166, LowerGrey = 100, SymbolGrey = 194;

/** How large the buttons are where there is little room for them, or where the game makes them larger. */
struct Size {
    uint64_t pane;
    float size;
};
constexpr Size Sizes[] = {
    {tag("abtn"), 20},  {tag("w_abtn"), 20},   {tag("wabtn"), 25}, {tag("wbbtn"), 25},
    {tag("xbtn"), 26},  {tag("ybtn"), 26},
};
constexpr float PlayScaleAB = 1.1f;

bool is_one_of(std::string_view name, std::initializer_list<std::string_view> names) {
    return std::find(names.begin(), names.end(), name) != names.end();
}

void set_color(uint8_t* color, uint8_t grey) {
    for (uint32_t i = 0; i < 3; i++) {
        color[2 * i] = 0;
        color[2 * i + 1] = grey;
    }
}

void set_corners(const Pane& pane, uint8_t upper, uint8_t lower) {
    uint8_t* const corners = Materials::corners(pane);
    for (uint32_t i = 0; i < 16; i++) {
        if (i % 4 != 3) {
            corners[i] = i < 8 ? upper : lower;
        }
    }
}

/** Makes a round button or the plate of SELECT grey. The game itself has this grey for X and Y while it is played. */
void paint_button(const Materials& materials, const Pane& pane, bool playing) {
    uint8_t* const white = materials.white(pane);
    if (white == nullptr) {
        return;
    }
    if (number(white + 6, 2) == 0) {
        // The texture is as it is, with no colour from the material
        set_corners(pane, ButtonGrey, ButtonGrey * LowerGrey / 255);
    } else {
        set_color(white, ButtonGrey);
        set_color(materials.black(pane), 0);
        set_corners(pane, 255, LowerGrey);
    }
    constexpr uint8_t PlayAlpha[] = {0xAD, 0xDA, 0xB0, 0xD2};
    for (uint32_t i = 0; i < 4; i++) {
        Materials::corners(pane)[4 * i + 3] = playing ? PlayAlpha[i] : 255;
    }
}

/** All buttons with a symbol have the same size and the same grey, where they had three sizes and four colours. */
void fit_symbols(std::span<Pane> panes, const Materials& materials, bool playing) {
    const auto is_symbol = [&](const Pane& pane) {
        return is_one_of(materials.texture(pane), {"tt_zelda_button_a_text.bti", "tt_zelda_button_a_8ia.bti", "tt_zelda_button_b_text.bti",
                                                   "tt_zelda_button_x_text.bti", "tt_zelda_button_y_text.bti"});
    };
    const auto is_base = [&](const Pane& pane) {
        return is_one_of(materials.texture(pane), {"tt_zelda_button_ab_maru.bti", "tt_zelda_button_x_base.bti", "tt_zelda_button_y_base.bti"});
    };
    const auto is_shadow = [&](const Pane& pane) {
        const uint8_t* const white = materials.white(pane);
        return white != nullptr && number(white, 4) == 0 && number(white + 4, 2) == 0 && number(white + 6, 2) != 0;
    };
    for (Pane& pane : panes) {
        if (is_symbol(pane)) {
            // The textures are squares now
            const float size = (pane.width() + pane.height()) / 2;
            pane.place(pane.middle(false), size, size);
        }
    }
    for (Pane& button : panes) {
        if (!is_base(button) || is_shadow(button)) {
            continue;
        }
        const auto symbol = std::find_if(panes.begin(), panes.end(), [&](const Pane& each) { return each.parent() == button.parent() && is_symbol(each); });
        if (symbol == panes.end()) {
            continue;
        }
        const auto* const found = std::find_if(std::begin(Sizes), std::end(Sizes), [&](const Size& each) { return each.pane == button.name(); });
        float size = found != std::end(Sizes) ? found->size : ButtonSize;
        if (playing && (button.name() == tag("a_btn") || button.name() == tag("b_btn"))) {
            size /= PlayScaleAB;
        }
        Point middle = button.middle(false);
        if (std::abs(middle.x) < 6 && std::abs(middle.y) < 6) {
            middle = {0, 0};
        }
        button.place(middle, size, size);
        paint_button(materials, button, playing);
        symbol->place(middle, size * 0.54f, size * 0.54f);
        const uint8_t* const white = materials.white(*symbol);
        if (white == nullptr || number(white + 6, 2) == 0 || number(white, 2) == 255) {
            set_corners(*symbol, SymbolGrey, SymbolGrey);
        }
        for (Pane& other : panes) {
            const bool inside = other.parent() == button.data();
            if (!inside && other.parent() != button.parent()) {
                continue;
            }
            if (materials.texture(other) == "bow_light.bti") {
                const Point center = inside ? button.middle(true) : middle;
                other.place({center.x, center.y - size * 0.04f}, size * 0.85f, size * 0.85f);
            } else if (is_shadow(other) && (is_base(other) || is_one_of(materials.texture(other), {"tt_zelda_button_x.bti", "tt_zelda_button_y.bti"}))) {
                const bool below = !is_base(other);
                other.place({middle.x, middle.y + (below ? 2 : 0)}, size + (below ? 3 : 6), size + (below ? 3 : 6));
            }
        }
    }
}

/** SELECT and START, and the stick that was yellow. Does nothing once they have their size, so that a layout can come here twice. */
void fit_others(std::span<Pane> panes, const Materials& materials) {
    const auto is_plate = [&](const Pane& pane) { return materials.texture(pane) == "im_zelda_button_z_base.bti"; };
    for (Pane& button : panes) {
        if (is_one_of(materials.texture(button), {"c_stick_anim_otah.10.bti", "font_09_2.bti"}) && materials.white(button) != nullptr) {
            set_color(materials.white(button), 255);
            set_corners(button, 255, 200);
        }
        const auto* const found = std::find_if(std::begin(LongOverlays), std::end(LongOverlays), [&](const Overlay& each) { return each.button == button.name(); });
        if (found == std::end(LongOverlays) || button.width() != button.height()) {
            continue;
        }
        for (Pane& pane : panes) {
            const bool inside = pane.parent() == button.data();
            if (!inside && pane.parent() != button.parent()) {
                continue;
            }
            for (const Overlay& overlay : LongOverlays) {
                if (pane.name() == overlay.pane && button.name() == overlay.button) {
                    const Point middle = button.middle(inside);
                    const float across = button.width() * overlay.scale;
                    pane.place({middle.x, middle.y - across * overlay.up}, across * overlay.width, across * overlay.height);
                    if (is_one_of(materials.texture(pane), {"im_zelda_button_z_text.bti", "tt_start_00.bti"})) {
                        set_corners(pane, SymbolGrey, SymbolGrey);
                    }
                }
            }
        }
        const float texel = button.width() * found->scale * LongTexel;
        button.place(button.middle(false), LongWidth * texel, LongHeight * texel);
        if (!is_plate(button)) {
            // START was as round as A
            const auto plate = std::find_if(panes.begin(), panes.end(), is_plate);
            if (plate != panes.end()) {
                materials.use_texture_of(button, *plate);
            }
        }
        paint_button(materials, button, false);
    }
}

}  // namespace

void fit_layout(uint8_t* layout) noexcept {
    if (std::memcmp(layout, "SCRNblo2", 8) != 0) {
        return;
    }
    const uint8_t* const end = layout + number(layout + 8, 4);
    std::vector<Pane> panes;
    Materials materials;
    std::vector<const uint8_t*> parents{nullptr};
    const uint8_t* last = nullptr;
    for (uint8_t* block = layout + 0x20; block + 8 <= end;) {
        const uint32_t type = number(block, 4), size = number(block + 4, 4);
        if (type == kind("BGN1")) {
            parents.push_back(last);
        } else if (type == kind("END1")) {
            parents.pop_back();
        } else if (type == kind("TEX1")) {
            materials.textures = block;
        } else if (type == kind("MAT1")) {
            materials.materials = block;
        } else if (type == kind("PAN2") || type == kind("PIC2") || type == kind("WIN2") || type == kind("TBX2")) {
            last = type == kind("PAN2") ? block : block + 8;
            panes.emplace_back(const_cast<uint8_t*>(last), parents.back());
        }
        if (type == kind("EXT1") || size == 0 || parents.empty()) {
            break;
        }
        block += size;
    }
    const auto find = [&](uint64_t name) {
        const auto found = std::find_if(panes.begin(), panes.end(), [&](const Pane& each) { return each.name() == name; });
        return found != panes.end() ? &*found : nullptr;
    };
    const bool playing = find(tag("cont_n")) != nullptr && find(tag("xbtn_n")) != nullptr;
    const std::span<const Place> places = playing ? std::span<const Place>(PlayPlaces) : MenuPlaces;
    for (Pane& pane : panes) {
        const auto parent = std::find_if(panes.begin(), panes.end(), [&](const Pane& each) { return each.data() == pane.parent(); });
        const auto found = std::find_if(places.begin(), places.end(), [&](const Place& each) { return each.pane == pane.name(); });
        if (parent != panes.end() && found != places.end() && parent->name() == found->parent) {
            pane.move(found->place);
        }
    }
    for (const Words& each : ButtonWords) {
        Pane* const words = find(each.pane);
        const Pane* const button = find(each.button) != nullptr ? find(each.button) : find(each.other);
        if (words != nullptr && button != nullptr && find(tag("cont_n")) != nullptr && words->parent() == find(tag("cont_n"))->data() &&
            button->parent() == words->parent()) {
            const float width = each.button == tag("zbtn_n1") ? MapSelectWidth : ButtonSize;
            place_words(panes, *words, *button, playing ? each.rightInPlay : each.right, width / 2 + 5, each.below);
        }
    }
    fit_symbols(panes, materials, playing);
    fit_others(panes, materials);
}

bool draw_button(const char* name, uint8_t* image) noexcept {
    const auto* const art = std::find_if(std::begin(Arts), std::end(Arts), [&](const Art& each) { return std::strcmp(each.name, name) == 0; });
    if (art == std::end(Arts) || image == nullptr) {
        return false;
    }
    const uint32_t format = image[0];
    uint32_t width = number(image + 2, 2), height = number(image + 4, 2);
    if (art->width != 0) {
        if ((format != FormatIA4 && format != FormatI4) || art->width * art->height > width * height) {
            return false;
        }
        width = art->width;
        height = art->height;
        set_size(image, art->width, art->height);
    }
    uint8_t* const texels = image + number(image + 0x1C, 4);
    if (format == FormatC4) {
        if (image[9] != PaletteRGB5A3 || number(image + 10, 2) < 16) {
            return false;
        }
        write_palette(image + number(image + 12, 4));
    } else if (format != FormatI4 && format != FormatI8 && format != FormatIA4 && format != FormatIA8) {
        return false;
    }
    // The game loads the same pictures again for every hint, and to draw them took half of the time of that.
    static std::array<DrawnArt, std::size(Arts)> s_drawn;
    static std::mutex s_mutex;
    const std::lock_guard lock(s_mutex);
    DrawnArt& drawn = s_drawn[art - Arts];
    if (drawn.format != format || drawn.width != width || drawn.height != height || drawn.texels.empty()) {
        drawn = {format, width, height, std::vector<uint8_t>(texel_bytes(format, width, height))};
        draw(*art, drawn.texels.data(), format, width, height);
    }
    std::memcpy(texels, drawn.texels.data(), drawn.texels.size());
    return true;
}

const uint8_t* select_icon(const uint8_t* image) noexcept {
    constexpr uint32_t Header = 32;
    alignas(32) static uint8_t icon[Header + LongWidth * LongHeight];
    if (icon[0x1F] != Header) {
        std::memcpy(icon, image, Header);
        icon[0] = FormatIA4;
        set_size(icon, LongWidth, LongHeight);
        icon[0x1C] = icon[0x1D] = icon[0x1E] = 0;
        icon[0x1F] = Header;
        draw({"", Symbol::Select, Look::Dark}, icon + Header, FormatIA4, LongWidth, LongHeight);
    }
    return icon;
}

}  // namespace vita
