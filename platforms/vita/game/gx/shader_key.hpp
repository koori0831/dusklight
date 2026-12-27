#pragma once
/**
 * What makes two draws need different shader programs. The values that the game changes all the time
 * (colours, matrices, alpha references) are uniforms and not part of a key. Fields that do not
 * matter for a draw are zero, so that equal programs have equal keys.
 */
#include <array>
#include <cstddef>
#include <cstdint>

namespace vita::gx {

constexpr uint32_t MaxStages = 16, MaxUnits = 8, MaxCoords = 8, MaxLights = 8, MaxIndirect = 4;
constexpr uint32_t LightGroup = 4;  // lights that a vertex program works on at once
constexpr uint8_t None = 0xFF;

/** The numbers are those of the GX enums. */
struct StageKey {
    std::array<uint8_t, 4> colorArg, alphaArg;
    uint8_t colorOp, colorBias, colorScale, colorClamp, colorReg;
    uint8_t alphaOp, alphaBias, alphaScale, alphaClamp, alphaReg;
    uint8_t konstColor, konstAlpha;
    uint8_t coord, unit;   // of the shader, not of GX. None if the stage has no texture
    uint8_t channel;       // 0, 1, or None for black
    uint8_t bump;          // the raster colour is the alpha of the indirect stage: 1, or 2 if normalized
    uint8_t rasterSwap, textureSwap;  // two bits for each of r, g, b, a
    uint8_t indirect;      // indirect stage, or None
    uint8_t indFormat, indBias, indAlpha, indMatrix, indWrapS, indWrapT, indPrevious;
};

struct IndirectKey {
    uint8_t coord, unit, scaleS, scaleT;
};

struct FragmentKey {
    uint8_t stages, indirects;
    uint8_t wideRegs;       // bit n: the register can start outside of 0..1
    uint8_t projective;     // bit n: coordinate n needs a division
    uint8_t blackTexels;    // bit n: the transparent texels of unit n are black, see TextureInfo
    uint8_t fog;            // GXFogType without the bit for orthographic views
    uint8_t fogCoord;       // the interpolator of the fog: 7, or 8 if the textures need all others
    uint8_t constantAlpha;  // the alpha to write is a uniform
    uint8_t alphaOp;
    std::array<uint8_t, 2> alphaCompare, alphaClass;  // GXCompare, and 0: reference 0, 1: 255, 2: other
    std::array<IndirectKey, MaxIndirect> indirect;
    std::array<StageKey, MaxStages> stage;  // the last member: only the used stages are compared

    uint32_t size() const { return uint32_t(offsetof(FragmentKey, stage) + stages * sizeof(StageKey)); }
};

struct CoordKey {
    uint8_t source;      // GXTexGenSrc
    uint8_t matrix;      // 0: none, 1: uniform, 2: picked by the vertex
    uint8_t normalize;   // and then a second matrix
    uint8_t projective;  // three components
};

struct ChannelKey {
    uint8_t lit;
    uint8_t vertexMaterial, vertexAmbient;  // the colour comes from the vertex and not from a register
    uint8_t diffuse, attenuation;           // GXDiffuseFn, GXAttnFn
    uint8_t shines;                         // there are lights for it
};

struct VertexKey {
    uint8_t palette;      // the vertex picks its matrix
    uint8_t normal, color0, color1;  // the vertex has them
    uint8_t uvs;          // bit n: texture coordinate n is an input
    uint8_t channels;     // bit n: channel n is an output
    uint8_t innerChannels;  // bit n: only a texture coordinate uses it
    uint8_t lightGroups;  // of four lights
    uint8_t coords;
    uint8_t fog;          // 0: none, 1: perspective, 2: orthographic
    uint8_t fogCoord;     // as in FragmentKey
    std::array<ChannelKey, 4> channel;  // colour 0, colour 1, alpha 0, alpha 1
    std::array<CoordKey, MaxCoords> coord;
};

}  // namespace vita::gx
