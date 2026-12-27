#pragma once
/** GameCube textures to the formats and the memory layout of the Vita GPU. */
#include "../../common/pack_format.h"
#include "j3d.hpp"

namespace scenepack {

struct NativeTexture {
    dusk::vita::PackTextureFormat format;
    uint8_t mips;
    bool transparentTexels = false;
    Bytes data;     // Morton order, mip levels one after another
    Bytes palette;  // RGBA8 entries, or empty
    Bytes compat;   // linear RGBA8 mip chain, the way of a GX compatibility layer
};

/**
 * keepTransparency: false when no user of the texture reads its alpha. The transparent texels of a
 * CMPR block have a colour on the GameCube, but are black in UBC1, so such blocks are re-encoded.
 */
NativeTexture convertTexture(const Timg& timg, bool keepTransparency);

/** Decodes level 0 back from the native layout, for the checks: RGBA8, row by row. */
Bytes decodeNative(const NativeTexture& texture, uint32_t width, uint32_t height);
/** Decodes level 0 of the original. */
Bytes decodeOriginal(const Timg& timg);

/** Position of (x, y) in Morton order with y in bit 0, over squares of the shorter side. */
uint32_t mortonIndex(uint32_t x, uint32_t y, uint32_t width, uint32_t height);

}  // namespace scenepack
