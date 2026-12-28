#pragma once
/** The registers of the GameCube's GPU on the way from the stream to Aurora's decoder, without those that keep their value. */
#include <array>
#include <cstdint>

namespace vita::gx {

/** Sets `field` and tells if it changed. */
template <typename T>
bool change(T& field, T value) noexcept {
    if (field == value) {
        return false;
    }
    field = value;
    return true;
}

/** Uniforms that may have other values than for the last draw. */
enum ValueChange : uint8_t {
    VertexValues = 1,
    FragmentValues = 2,
};
inline uint8_t g_valueChanges = 0;

/** The registers 0xE0 to 0xE7 stand for two kinds of colors, and a bit of the value says which one. Zero: not known. */
inline std::array<uint32_t, 16> g_knownColors{};

inline bool is_color(uint32_t name) noexcept { return name >= 0xE0 && name <= 0xE7; }
inline uint32_t& known_color(uint32_t value) noexcept { return g_knownColors[(value >> 24 & 7) | (value >> 20 & 8)]; }

/** Sets a register of the color stages. Its name is in the upper eight bits. */
void set_register(uint32_t value) noexcept;

/** Sets registers or memory of the vertex stage. The values are big-endian. */
void set_stage(uint32_t address, const uint8_t* values, uint32_t words) noexcept;

/** How often the layout of the vertices or one of their arrays has changed. */
inline uint32_t g_vertexChanges = 0;

/** Sets a register for the layout of the vertices. */
void set_vertex_register(uint32_t name, uint32_t value) noexcept;

struct ArrayUse {
    uint32_t attribute;  // GXAttr
    const void* data;
    uint32_t size;
    uint32_t littleEndian;
};
void set_array(const ArrayUse& use) noexcept;

struct TextureSetting {
    uint32_t map;
    const void* data;
    uint32_t width, height, format, palette, mipmaps, object, version;
};
void set_texture(const TextureSetting& setting) noexcept;

}  // namespace vita::gx
