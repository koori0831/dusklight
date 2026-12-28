#pragma once
/** From the decoded registers of the GameCube's GPU to shader keys, uniforms and vertex inputs. */
#include <cstdint>

#include "shader_key.hpp"
#include "shader_writer.hpp"

namespace vita::gx {

struct DrawState {
    FragmentKey fragment;
    VertexKey vertex;

    uint8_t unitCount, coordCount;
    std::array<uint8_t, MaxUnits> unitMap;    // GX texture map of each unit
    std::array<uint8_t, MaxCoords> coordMap;  // GX texture coordinate of each coordinate
    uint8_t alphaRead;                        // bit n: the result depends on the alpha of unit n
    std::array<uint8_t, MaxLights> lightMap;  // GX light of each place in the groups of lights
    uint8_t lightCount;
    std::array<uint8_t, 2> lightMask;         // for channel 0 and 1: bits of the places whose colour counts
    std::array<uint8_t, 2> lightAlphaMask;
    std::array<uint8_t, 3> pickedMatrix;      // attributes with the texture matrices that the vertex picks
    bool writesColor;
    bool keepsAlpha;  // the draw replaces the colours and leaves the alpha alone, which is known: it writes `alpha` again
    float alpha;
    bool viewSpace;  // the vertices come in view space already
};

/** Everything but the parts that depend on the textures. */
void build_fragment_state(DrawState& state) noexcept;
/** Needs the fragment state and `viewSpace`. */
void build_vertex_state(DrawState& state) noexcept;

/** For a change of only the values of uniforms: the parts of the fragment state that depend on them. */
void update_fragment_state(DrawState& state) noexcept;

/** Room for the values of the largest uniform. */
using UniformScratch = float[4 * 5 * MaxLights];

/** The current values of a uniform: `use.count` times four floats, which may be in `scratch`. */
const float* uniform_values(const UniformUse& use, const DrawState& state, UniformScratch& scratch) noexcept;

}  // namespace vita::gx
