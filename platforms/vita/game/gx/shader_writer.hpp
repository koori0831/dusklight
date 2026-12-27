#pragma once
/**
 * Writes the vertex and the fragment program of a key. The text is Cg for the console, and the same
 * statements as GLSL to look at a captured frame on a PC.
 *
 * What the programs do follows lib/gx/shader.cpp of Aurora (MIT license).
 */
#include <string>
#include <vector>

#include "shader_key.hpp"

namespace vita::gx {

enum class Uniform : uint8_t {
    Mvp,            // 4 rows: model to clip space
    Projection,     // 4 rows
    Model,          // 3 rows: model to view space
    Normal,         // 3 rows
    Palette,        // 10 matrices of 3 rows
    NormalPalette,  // 10 matrices of 3 rows
    TexturePalette, // 10 matrices of 3 rows
    TextureMatrix,  // 3 rows for each coordinate
    PostMatrix,     // 3 rows for each coordinate
    Material,       // for each of the 2 channels
    Ambient,        // for each of the 2 channels
    Light,          // LightRows for each group of lights
    LightColor,     // for each group, each of the 2 channels, and each of r, g, b, a: one row
    VertexFog,
    Register,       // one uniform for each of the 4
    Konst,          // one uniform for each of the 4
    AlphaReference, // the limits below and above both references
    FogColor,
    IndirectMatrix, // 2 rows for each of the 3
    CoordScale,     // for each coordinate: the size in texels that it was made for
    TexelSize,      // for each unit: 1 / size
    ConstantAlpha,
};

/** Rows of Uniform::Light for one group. Each holds one number of each of the four lights. */
enum LightRow : uint8_t {
    LightPosition,       // x, y, z
    LightDirection = 3,  // x, y, z
    LightAngle = 6,      // the three factors for the powers of the cosine
    LightDistance = 9,   // the three factors for the powers of the distance
    LightRows = 12,
};
constexpr uint32_t LightColorRows = 8;

struct UniformUse {
    Uniform uniform;
    uint8_t index;  // for those that are apart
    uint8_t count;  // float4 values
};

std::string uniform_name(const UniformUse& use);

struct ShaderText {
    std::string cg, glsl;
    std::vector<UniformUse> uniforms;
};

ShaderText write_fragment_shader(const FragmentKey& key);
ShaderText write_vertex_shader(const VertexKey& key);

/** Names of the inputs of a vertex program. */
constexpr const char* AttributeNames[] = {"position", "normal", "binormal", "tangent", "color0", "color1",
                                          "uv0", "uv1", "uv2", "uv3", "uv4", "uv5", "uv6", "uv7", "matrices"};

}  // namespace vita::gx
