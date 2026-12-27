#pragma once
/**
 * One vertex and one fragment program per material setup, written from the TEV stages.
 *
 * The program holds only what this material and this mesh need: registers that are 0 or 1 become
 * constants, stages that change nothing disappear, results that cannot leave 0..1 are not clamped,
 * and fog is worked out per vertex. A layer that takes the GX state at run time cannot do this,
 * because it does not know which values will change.
 */
#include <functional>

#include "../../common/pack_format.h"
#include "j3d.hpp"

namespace scenepack {

/** The parts of a material that the game changes while it runs. */
struct DynamicValues {
    std::array<bool, 4> reg{};    // PREV, C0, C1, C2
    std::array<bool, 4> konst{};
};

struct TextureTraits {
    bool opaque = false;       // alpha is always 1
    bool punchThrough = false; // transparent texels are black: the filtered colour needs a division
    uint16_t width = 1, height = 1;
};

struct ShaderRequest {
    const Material& material;
    const Shape& shape;
    bool vertexAlphaIsOne = false;
    DynamicValues dynamic;
    std::array<TextureTraits, 8> textures;
};

struct ShaderText {
    std::string cg;    // for the console
    std::string glsl;  // the same statements for the checks on a PC
};

struct MaterialShader {
    ShaderText vertex, fragment;
    std::array<bool, 8> alphaRead{};  // by GX texture map: the result depends on the texture's alpha
    int instructions = 0;             // statements of the fragment program, as a rough measure
};

/** The samplers and texture matrices of a material, the same for all of its programs. */
struct MaterialSlots {
    std::vector<int> textureMaps;  // GX texture map of each sampler
    std::vector<int> texMtxGens;   // texgen of each entry of uTexMtx
    int indMatrix = -1;            // the indirect matrix in use, and the texture it moves
    int indTarget = -1;
    uint8_t indBias = 0;
};

MaterialSlots materialSlots(const Material& material);

/** Throws Error for a feature that is not written yet. */
MaterialShader buildNativeShader(const ShaderRequest& request);

/**
 * The same material the way a run-time GX layer builds it: every register in a uniform, full float
 * precision, every stage and clamp written out, fog from the depth of each pixel. Only for the
 * comparison mode of the scene viewer.
 */
MaterialShader buildCompatShader(const ShaderRequest& request);

/** The texture matrix as J3DTexMtx::calcTexMtx makes it, with an identity model matrix. */
std::array<std::array<float, 4>, 3> textureMatrix(const TexMtx& info);

}  // namespace scenepack
