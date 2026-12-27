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

}  // namespace vita::gx
