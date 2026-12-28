#pragma once
/** From the decoded registers of the GameCube's GPU to shader keys, uniforms and vertex inputs. */
#include <cstdint>

#include "shader_key.hpp"
#include "shader_writer.hpp"

namespace vita::gx {

/** The shader programs that go with some settings, by what else of the key depends on the draw. */
template <typename Shader>
class ShaderChoice {
public:
    Shader* find(uint32_t variation) const {
        for (uint32_t i = 0; i < Size; i++) {
            if (mShaders[i] != nullptr && mVariations[i] == variation) {
                return mShaders[i];
            }
        }
        return nullptr;
    }
    void add(uint32_t variation, Shader* shader) {
        mVariations[mNext] = variation;
        mShaders[mNext] = shader;
        mNext = (mNext + 1) % Size;
    }

private:
    static constexpr uint32_t Size = 4;
    std::array<uint32_t, Size> mVariations{};
    std::array<Shader*, Size> mShaders{};
    uint32_t mNext = 0;
};

struct FragmentShader;
struct VertexShader;

/** What the registers of the color stages mean. Found once for all draws with the same values, see draw_setups.hpp. */
struct FragmentSetup {
    FragmentKey key;  // wideRegs, projective and blackTexels are not set: they depend on more than registers

    uint8_t unitCount, coordCount;
    std::array<uint8_t, MaxUnits> unitMap;    // GX texture map of each unit
    std::array<uint8_t, MaxCoords> coordMap;  // GX texture coordinate of each coordinate
    uint8_t alphaRead;                        // bit n: the result depends on the alpha of unit n
    bool writesColor;
    bool usesColors;  // the values of the color registers count
    mutable ShaderChoice<FragmentShader> shaders;
};

/** The same for the vertex stage, with the format of the vertices. */
struct VertexSetup {
    VertexKey key;  // lightGroups is not set, and projective not for the coordinates below

    std::array<uint8_t, 3> pickedMatrix;  // attributes with the texture matrices that the vertex picks
    uint8_t projective;                   // bit n: coordinate n needs a division
    uint8_t checkedCoords;                // bit n: that depends on its matrix
    uint8_t lights;                       // bit n: light n shines on any channel in use
    std::array<uint8_t, 4> channelLights;  // the lights of each channel
    mutable ShaderChoice<VertexShader> shaders;
};

struct DrawState {
    const FragmentSetup* fragment;
    const VertexSetup* vertex;

    // The parts of the keys that are not in the setups
    uint8_t wideRegs, projective, blackTexels, lightGroups;

    std::array<uint8_t, MaxLights> lightMap;  // GX light of each place in the groups of lights
    uint8_t lightCount;
    std::array<uint8_t, 2> lightMask;         // for channel 0 and 1: bits of the places whose colour counts
    std::array<uint8_t, 2> lightAlphaMask;
    bool keepsAlpha;  // the draw replaces the colours and leaves the alpha alone, which is known: it writes `alpha` again
    float alpha;
    bool viewSpace;  // the vertices come in view space already

    FragmentKey fragment_key() const;
    VertexKey vertex_key() const;
};

/** From the current registers, without looking for a setup that is there already. */
FragmentSetup build_fragment_setup(bool keepsAlpha, bool testsAlpha) noexcept;
VertexSetup build_vertex_setup(const FragmentSetup& fragment, bool viewSpace) noexcept;

/**
 * Whether the alpha test counts. Not if it only keeps out pixels that would change nothing, because they are blended with
 * an alpha of zero. Most effects have such a test, and the GPU has to draw the layers of a pixel one by one with it.
 */
bool needs_alpha_test() noexcept;

/** Finds `keepsAlpha` and `alpha`. */
void update_alpha(DrawState& state) noexcept;
/** What depends on the values of the color registers. Needs the fragment setup. */
void update_fragment_values(DrawState& state) noexcept;
/** What depends on matrices and lights. Needs both setups. */
void update_vertex_values(DrawState& state) noexcept;

/** Room for the values of the largest uniform. */
using UniformScratch = float[4 * 5 * MaxLights];

/** The current values of a uniform: `use.count` times four floats, which may be in `scratch`. */
const float* uniform_values(const UniformUse& use, const DrawState& state, UniformScratch& scratch) noexcept;

}  // namespace vita::gx
