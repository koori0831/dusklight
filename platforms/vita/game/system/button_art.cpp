#include <vita/button_art.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <iterator>
#include <vector>

namespace vita {
namespace {

// A is the circle, B the cross, X the triangle and Y the square, as in pad.cpp. The sticks carry the letter
// that is next to them on the console: the left one is the control stick, the right one the C stick.
enum class Symbol : uint8_t { None, Cross, Square, Circle, Triangle, Select, LeftStick, RightStick };

enum class Look : uint8_t {
    Bright,    // only the symbol, which is white. It lies over a texture with the button
    Turned,    // the same for a word: turned to the right, since the texture is higher than wide. The layout turns it back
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
};

constexpr Art Arts[] = {
    // The display while the game is played, and menus
    {"tt_zelda_button_a_text.bti", Symbol::Circle, Look::Bright},
    {"tt_zelda_button_a_8ia.bti", Symbol::Circle, Look::Bright},
    {"tt_zelda_button_b_text.bti", Symbol::Cross, Look::Bright},
    {"tt_ia4_bbtn.bti", Symbol::Cross, Look::Inverted},
    {"tt_zelda_button_x_text.bti", Symbol::Triangle, Look::Bright},
    {"tt_zelda_button_x_base.bti", Symbol::Triangle, Look::Button, 204},
    {"tt_zelda_button_x.bti", Symbol::Triangle, Look::Dark, 204},
    {"tt_zelda_button_y_text.bti", Symbol::Square, Look::Bright},
    {"tt_zelda_button_y_base.bti", Symbol::Square, Look::Button, 204},
    {"tt_zelda_button_y.bti", Symbol::Square, Look::Dark, 204},
    {"im_zelda_button_z_text.bti", Symbol::Select, Look::Turned},
    {"im_zelda_button_z_base.bti", Symbol::Select, Look::Button},
    {"im_z_button_02.bti", Symbol::Select, Look::Empty},
    {"tt_ia4_3d_btn.bti", Symbol::LeftStick, Look::Stick},
    {"tt_title3dstickanim_00.bti", Symbol::LeftStick, Look::Stick},
    {"c_stick_anim_otah.10.bti", Symbol::RightStick, Look::Stick},
    // Between the letters of a message
    {"font_00.bti", Symbol::Circle, Look::Dark},
    {"font_01.bti", Symbol::Cross, Look::Dark},
    {"font_02.bti", Symbol::Triangle, Look::Dark},
    {"font_03.bti", Symbol::Square, Look::Dark},
    {"font_06.bti", Symbol::Select, Look::Dark},
    {"font_12.bti", Symbol::Circle, Look::Star},
    {"font_24.bti", Symbol::Cross, Look::Dark},
    {"font_37.bti", Symbol::Select, Look::Dark},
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

/** How much of the button a turned word covers with its texture: this part of the length, and of the width half of it. */
constexpr float TurnedLength = 40.0f / 48;

Shade shade(const Art& art, Point p, float width, float height) {
    const float radius = std::min(width, height) / 2;
    if (art.look == Look::Empty) {
        return {0, 0};
    }
    if (art.look == Look::Bright) {
        return {1, cover(to_symbol(art.symbol, p, radius - 0.5f, std::max(radius * 0.27f, 2.0f)))};
    }
    if (art.look == Look::Turned) {
        const float half = height / 2 / TurnedLength;
        return {1, cover(to_symbol(art.symbol, {p.y, -p.x}, half * 0.72f, half * 0.12f))};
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
    const bool word = art.symbol == Symbol::Select;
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

    void place(Point middle, float width, float height, float angle = 0) {
        const bool byMiddle = m_data[0x0D] % 3 == 1;
        set(0x20, width);
        set(0x24, height);
        set(0x38, angle);
        set(0x3C, byMiddle ? middle.x : middle.x - width / 2);
        set(0x40, byMiddle ? middle.y : middle.y - height / 2);
    }

    /** For a box with words that ends at its right edge, eight units from the middle of the parent: around that middle. */
    void center_words() {
        uint8_t& binding = m_data[0x48 + 0x0E];
        if (binding == BindRight) {
            binding = BindCenter;
            set(0x3C, get(0x3C) - 8 + width() / 2);
        }
    }

    void move(Point place) {
        set(0x3C, place.x);
        set(0x40, place.y);
    }

private:
    static constexpr uint8_t BindCenter = 0, BindRight = 1;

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

/** What lies on a button as a pane of its own, and fits the shape that the button had: its light, and the word SEL. */
struct Overlay {
    enum class Kind { RoundLight, LongLight, Word } kind;
    uint64_t pane, button;
};
constexpr Overlay Overlays[] = {
    {Overlay::Kind::RoundLight, tag("x_btn_l"), tag("x_btn")}, {Overlay::Kind::RoundLight, tag("x_btn_l"), tag("xbtn")},
    {Overlay::Kind::RoundLight, tag("y_btn_l"), tag("y_btn")}, {Overlay::Kind::RoundLight, tag("y_btn_l"), tag("ybtn")},
    {Overlay::Kind::LongLight, tag("z_btnl"), tag("zbtn")},    {Overlay::Kind::LongLight, tag("z_btn_l"), tag("z_btn")},
    {Overlay::Kind::LongLight, tag("g_zbtn_l"), tag("g_zbtn")}, {Overlay::Kind::Word, tag("z_btn_t"), tag("zbtn")},
    {Overlay::Kind::Word, tag("g_zbtn_t"), tag("g_zbtn")},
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

/**
 * Where the buttons are on the display while the game is played: as on the console, around a middle that is left
 * of A. What A does is written below it, since Y is on its other side now. The words of the others are left of
 * their buttons, and so are the pictures of X and Y. SELECT is below Midna, who would hide a part of it.
 */
struct Place {
    uint64_t pane;
    Point place;
};
constexpr uint64_t Buttons = tag("cont_n");
constexpr Place Places[] = {
    {tag("uzu_n"), {-65, -35}},   {tag("bbtn_n"), {-25, 41}},    {tag("ybtn_n"), {-52, 10}},   {tag("xbtn_n"), {-24, -21}},
    {tag("item_y_n"), {-98, 6}},  {tag("item_x_n"), {-67, -24}}, {tag("item_b_n"), {-46, 35}}, {tag("a_text_n"), {22, 38}},
    {tag("y_text_n"), {-73, 10}}, {tag("x_text_n"), {-65, -21}}, {tag("b_text_n"), {-39, 33}}, {tag("zbtn_n"), {59, -27}},
};

}  // namespace

void fit_layout(uint8_t* layout) noexcept {
    if (std::memcmp(layout, "SCRNblo2", 8) != 0) {
        return;
    }
    const uint8_t* const end = layout + number(layout + 8, 4);
    std::vector<Pane> panes;
    std::vector<const uint8_t*> parents{nullptr};
    const uint8_t* last = nullptr;
    for (uint8_t* block = layout + 0x20; block + 8 <= end;) {
        const uint32_t type = number(block, 4), size = number(block + 4, 4);
        if (type == kind("BGN1")) {
            parents.push_back(last);
        } else if (type == kind("END1")) {
            parents.pop_back();
        } else if (type == kind("PAN2") || type == kind("PIC2") || type == kind("WIN2") || type == kind("TBX2")) {
            last = type == kind("PAN2") ? block : block + 8;
            panes.emplace_back(const_cast<uint8_t*>(last), parents.back());
        }
        if (type == kind("EXT1") || size == 0 || parents.empty()) {
            break;
        }
        block += size;
    }
    for (Pane& pane : panes) {
        const auto parent = std::find_if(panes.begin(), panes.end(), [&](const Pane& each) { return each.data() == pane.parent(); });
        const auto* const found = std::find_if(std::begin(Places), std::end(Places), [&](const Place& each) { return each.pane == pane.name(); });
        if (parent != panes.end() && parent->name() == Buttons && found != std::end(Places)) {
            pane.move(found->place);
            if (pane.name() == tag("a_text_n")) {
                for (Pane& words : panes) {
                    if (words.parent() == pane.data()) {
                        words.center_words();
                    }
                }
            }
        }
    }
    for (Pane& pane : panes) {
        for (const Overlay& overlay : Overlays) {
            if (pane.name() != overlay.pane) {
                continue;
            }
            for (const Pane& button : panes) {
                const bool inside = pane.parent() == button.data();
                if (button.name() != overlay.button || (!inside && pane.parent() != button.parent())) {
                    continue;
                }
                const Point middle = button.middle(inside);
                const float across = std::min(button.width(), button.height());
                switch (overlay.kind) {
                case Overlay::Kind::RoundLight:
                    pane.place({middle.x, middle.y - across * 0.04f}, across * 0.85f, across * 0.85f);
                    break;
                case Overlay::Kind::LongLight:
                    pane.place({middle.x, middle.y - across * 0.04f}, across * 0.86f, across * 0.4f);
                    break;
                case Overlay::Kind::Word:
                    pane.place(middle, across / 2, across * TurnedLength, 90);
                    break;
                }
            }
        }
    }
}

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
    } else if (format != FormatI4 && format != FormatI8 && format != FormatIA4 && format != FormatIA8) {
        return false;
    }
    // Blocks of 32 bytes
    const bool half = format == FormatI4 || format == FormatC4;
    const uint32_t blockWidth = format == FormatIA8 ? 4 : 8, blockHeight = half ? 8 : 4;
    const uint32_t across = (width + blockWidth - 1) / blockWidth;
    for (uint32_t y = 0; y < (height + blockHeight - 1) / blockHeight * blockHeight; y++) {
        for (uint32_t x = 0; x < across * blockWidth; x++) {
            Shade s{0, 0};
            if (x < width && y < height) {
                s = shade(*art, {float(x) + 0.5f - float(width) / 2, float(y) + 0.5f - float(height) / 2}, float(width), float(height));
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
    return true;
}

}  // namespace vita
