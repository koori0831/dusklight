#pragma once
/** GameCube textures to the formats and the memory layout of the Vita's GPU. */
#include <cstdint>

namespace vita::gx {

enum class NativeFormat : uint8_t { UBC1, P4, P8, U8, U8U8, U5U6U5, U1U5U5U5, U8U8U8U8 };

/** What the GPU can read. More than the 1024 of the GameCube, as the game joins the pages of a font to one texture. */
constexpr uint32_t MaxTextureSide = 4096;

struct TextureSource {
    const uint8_t* data;
    uint32_t width, height;
    uint32_t format;  // GXTexFmt or a colour index format
    uint32_t levels;
};

struct PaletteSource {
    const uint8_t* data = nullptr;
    uint32_t entries = 0;
    uint32_t format = 0;  // GXTlutFmt
};

/** How a texture will lie in the memory of the GPU. */
struct NativeLayout {
    NativeFormat format;
    uint8_t levels;
    bool swizzled;     // both sides are powers of two
    bool grayPalette;  // needs the palette with 16 grays
    uint32_t bytes;
};

/** Bytes of the texture on the disc. 0 for an unknown format. */
uint32_t source_bytes(const TextureSource& source) noexcept;

NativeLayout native_layout(const TextureSource& source, const PaletteSource& palette) noexcept;

/**
 * Writes the texture. Returns true if it has texels that UBC1 makes black because they are
 * transparent: the GameCube gives them a colour, which shows where the filter mixes them with their
 * neighbours. Without `keepTransparency` such blocks become opaque and keep the colour instead.
 */
bool convert_texture(const TextureSource& source, const PaletteSource& palette, const NativeLayout& layout,
                     bool keepTransparency, uint8_t* out) noexcept;

/** Entries of a palette as RGBA8. Writes `count` of them, those without a source are zero. */
void convert_palette(const PaletteSource& palette, uint32_t count, uint32_t* out) noexcept;

}  // namespace vita::gx
