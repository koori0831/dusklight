#pragma once
/** The textures that the game has loaded into the eight texture maps, as textures of the Vita's GPU. */
#include <psp2/gxm.h>

#include <cstdint>

namespace vita::gx {

struct TextureUse {
    SceGxmTexture texture;
    bool blackTexels;  // see convert_texture
};

/**
 * The texture of a GX texture map with its sampler, or a black one if there is none.
 * `readsAlpha`: false if the alpha does not matter for the draw.
 */
TextureUse find_texture(uint32_t map, bool readsAlpha) noexcept;

/** Drops what was not used for a while. */
void age_textures() noexcept;
/** After a copy of the picture: memory that was a texture of the game can stand for that copy now. */
void forget_recent_textures() noexcept;

/** What the cache did since the last call, and what it holds. */
struct TextureCounts {
    uint32_t samples = 0, uploads = 0, hashedBytes = 0;
    uint32_t objects = 0, textures = 0;
};
TextureCounts take_texture_counts() noexcept;

/** 8x8 white texels. */
SceGxmTexture white_texture() noexcept;

}  // namespace vita::gx
