#include "draw_state.hpp"

#include <arm_neon.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

#include "device.hpp"
#include "gx/gx.hpp"

namespace vita::gx {
namespace {

using namespace aurora;
using namespace aurora::gx;

constexpr Module Log{"gx"};

uint8_t pack_swap(const TevSwap& swap) {
    return uint8_t(uint32_t(swap.red) | uint32_t(swap.green) << 2 | uint32_t(swap.blue) << 4 | uint32_t(swap.alpha) << 6);
}

/** The place of `value` in a list, at the end if it is new. */
template <size_t N>
uint8_t slot_of(std::array<uint8_t, N>& list, uint8_t& count, uint8_t value) {
    for (uint8_t i = 0; i < count; i++) {
        if (list[i] == value) {
            return i;
        }
    }
    if (count == N) {
        return 0;
    }
    list[count] = value;
    return count++;
}

template <typename Pass, typename... Args>
bool reads(const Pass& pass, Args... args) {
    const auto one = [&](auto arg) { return pass.a == arg || pass.b == arg || pass.c == arg || pass.d == arg; };
    return (one(args) || ...);
}

void build_operation(const TevOp& op, uint8_t& operation, uint8_t& bias, uint8_t& scale, uint8_t& clamp, uint8_t& reg) {
    operation = uint8_t(op.op);
    const bool compares = op.op >= GX_TEV_COMP_R8_GT;
    bias = compares ? 0 : uint8_t(op.bias);
    scale = compares ? 0 : uint8_t(op.scale);
    clamp = op.clamp;
    reg = uint8_t(op.outReg);
}

bool uses_previous_coordinate() {
    for (uint32_t i = 0; i < g_gxState.numTevStages; i++) {
        if (g_gxState.tevStages[i].indTexAddPrev) {
            return true;
        }
    }
    return false;
}

void build_stage(FragmentSetup& setup, uint32_t index, bool chained) {
    const TevStage& s = g_gxState.tevStages[index];
    StageKey& k = setup.key.stage[index];
    k.colorArg = {uint8_t(s.colorPass.a), uint8_t(s.colorPass.b), uint8_t(s.colorPass.c), uint8_t(s.colorPass.d)};
    k.alphaArg = {uint8_t(s.alphaPass.a), uint8_t(s.alphaPass.b), uint8_t(s.alphaPass.c), uint8_t(s.alphaPass.d)};
    build_operation(s.colorOp, k.colorOp, k.colorBias, k.colorScale, k.colorClamp, k.colorReg);
    build_operation(s.alphaOp, k.alphaOp, k.alphaBias, k.alphaScale, k.alphaClamp, k.alphaReg);
    k.konstColor = reads(s.colorPass, GX_CC_KONST) ? uint8_t(s.kcSel) : 0;
    k.konstAlpha = reads(s.alphaPass, GX_CA_KONST) ? uint8_t(s.kaSel) : 0;

    k.coord = k.unit = k.channel = k.indirect = None;
    const auto useIndirect = [&] {
        const uint32_t stage = uint32_t(s.indTexStage);
        if (stage >= g_gxState.numIndStages) {
            return;
        }
        const IndStage& from = g_gxState.indStages[stage];
        if (from.texMapId > GX_TEXMAP7 || from.texCoordId > GX_TEXCOORD7) {
            return;
        }
        k.indirect = uint8_t(stage);
        IndirectKey& ind = setup.key.indirect[stage];
        ind.coord = slot_of(setup.coordMap, setup.coordCount, uint8_t(from.texCoordId));
        ind.unit = slot_of(setup.unitMap, setup.unitCount, uint8_t(from.texMapId));
        ind.scaleS = uint8_t(from.scaleS);
        ind.scaleT = uint8_t(from.scaleT);
        setup.alphaRead |= uint8_t(1u << ind.unit);
        k.indFormat = uint8_t(s.indTexFormat);
    };

    if (reads(s.colorPass, GX_CC_RASC, GX_CC_RASA) || reads(s.alphaPass, GX_CA_RASA)) {
        const uint32_t id = uint32_t(s.channelId);
        if (id == GX_ALPHA_BUMP || id == GX_ALPHA_BUMPN) {
            k.bump = id == GX_ALPHA_BUMPN ? 2 : 1;
            useIndirect();
            k.indAlpha = k.indirect != None ? uint8_t(s.indTexAlphaSel) : 0;
        } else if (id < GX_COLOR_ZERO) {
            k.channel = id & 1;  // colour and alpha of channel 0 are 0, 2 and 4
            k.rasterSwap = pack_swap(g_gxState.tevSwapTable[s.tevSwapRas]);
        }
    }

    const bool colorSample = reads(s.colorPass, GX_CC_TEXC), alphaSample = reads(s.colorPass, GX_CC_TEXA) || reads(s.alphaPass, GX_CA_TEXA);
    const bool hasTexture = s.texMapId <= GX_TEXMAP7 && s.texCoordId <= GX_TEXCOORD7;
    const bool samples = hasTexture && (colorSample || alphaSample);
    const bool moves = s.indTexMtxId != GX_ITM_OFF || s.indTexWrapS != GX_ITW_OFF || s.indTexWrapT != GX_ITW_OFF || s.indTexAddPrev;
    if (!samples && !(moves && chained)) {
        return;
    }
    if (hasTexture) {
        k.coord = slot_of(setup.coordMap, setup.coordCount, uint8_t(s.texCoordId));
        k.unit = slot_of(setup.unitMap, setup.unitCount, uint8_t(s.texMapId));
    }
    if (samples) {
        k.textureSwap = pack_swap(g_gxState.tevSwapTable[s.tevSwapTex]);
        const uint32_t used = (colorSample ? 0x3Fu : 0u) | (alphaSample ? 0xC0u : 0u);
        for (uint32_t i = 0; i < 4; i++) {
            if ((used >> (2 * i) & 1) != 0 && (k.textureSwap >> (2 * i) & 3) == GX_CH_ALPHA) {
                setup.alphaRead |= uint8_t(1u << k.unit);
            }
        }
    }
    if (moves) {
        if (s.indTexMtxId != GX_ITM_OFF) {
            useIndirect();
            if (k.indirect != None) {
                k.indMatrix = uint8_t(s.indTexMtxId);
                k.indBias = uint8_t(s.indTexBiasSel);
            }
        }
        k.indWrapS = uint8_t(s.indTexWrapS);
        k.indWrapT = uint8_t(s.indTexWrapT);
        k.indPrevious = s.indTexAddPrev;
    }
}

/** 0 and 255 make some comparisons constant. */
uint8_t reference_class(GXCompare compare, uint32_t reference) {
    if (compare == GX_NEVER || compare == GX_ALWAYS) {
        return 0;
    }
    return reference == 0 ? 0 : reference >= 255 ? 1 : 2;
}

void dot_rows(float* out, const Vec4<float>& factors, const Mat3x4<float>& m) {
    for (int c = 0; c < 4; c++) {
        out[c] = factors[0] * m.m0[c] + factors[1] * m.m1[c] + factors[2] * m.m2[c];
    }
    out[3] += factors[3];
}

const Mat3x4<float> IdentityMatrix{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};

const TcgConfig& texgen(uint32_t coord) {
    const TcgConfig* gen = &g_gxState.tcgs[coord];
    // The offset of an embossed texture is left out: it follows the coordinate that it starts from.
    for (int step = 0; step < 2 && gen->type >= GX_TG_BUMP0 && gen->type <= GX_TG_BUMP7; step++) {
        gen = &g_gxState.tcgs[gen->embossSrc & 7];
    }
    return *gen;
}

/** The matrix of a texgen, with the second one worked in where that gives the same result. */
void texture_matrix(float* rows, uint32_t coord) {
    const TcgConfig& gen = texgen(coord);
    const uint32_t index = uint32_t(gen.mtx) / 3;
    Mat3x4<float> m = gen.mtx == GX_IDENTITY ? IdentityMatrix : index < MaxPnMtx ? g_gxState.pnMtx[index].pos :
                      index - MaxPnMtx < MaxTexMtx ? g_gxState.texMtxs[index - MaxPnMtx] : IdentityMatrix;
    if (gen.type != GX_TG_MTX3x4) {
        m.m2 = {0, 0, 0, 1};
    }
    if (gen.normalize || gen.postMtx == GX_PTIDENTITY) {
        std::memcpy(rows, &m, sizeof m);
        return;
    }
    const Mat3x4<float>& post = g_gxState.ptTexMtxs[(uint32_t(gen.postMtx) - GX_PTTEXMTX0) / 3 % MaxPTTexMtx];
    dot_rows(rows, post.m0, m);
    dot_rows(rows + 4, post.m1, m);
    dot_rows(rows + 8, post.m2, m);
}

bool from_uv(uint32_t source) {
    return source >= GX_TG_TEX0 && source <= GX_TG_TEX7;
}

/** The third row of a matrix often only makes a one. */
bool is_projective(uint32_t coord, uint32_t source) {
    float rows[12];
    texture_matrix(rows, coord);
    const float one = from_uv(source) ? rows[10] + rows[11] : rows[11];
    const bool affine = rows[8] == 0 && rows[9] == 0 && (from_uv(source) || rows[10] == 0) && std::abs(one - 1) < 1e-6f;
    return !affine;
}

void build_coordinate(VertexSetup& setup, const FragmentSetup& fragment, uint32_t index, uint32_t& picked) {
    const uint32_t coord = fragment.coordMap[index];
    const TcgConfig& gen = texgen(coord);
    CoordKey& k = setup.key.coord[index];
    k.source = uint8_t(gen.src);
    if (gen.type == GX_TG_SRTG || gen.src == GX_TG_COLOR0 || gen.src == GX_TG_COLOR1) {
        const uint32_t channel = gen.src == GX_TG_COLOR1 ? 1 : 0;
        k.source = uint8_t(GX_TG_COLOR0 + channel);
        if ((setup.key.channels >> channel & 1) == 0) {
            setup.key.innerChannels |= uint8_t(1u << channel);
        }
        return;
    }
    const bool full = gen.type == GX_TG_MTX3x4;
    k.normalize = gen.normalize;
    if (g_gxState.vtxDesc[GX_VA_TEX0MTXIDX + coord] == GX_DIRECT) {
        k.matrix = 2;
        k.projective = full;
        if (picked < setup.pickedMatrix.size()) {
            setup.pickedMatrix[picked++] = uint8_t(GX_VA_TEX0MTXIDX + coord);
        }
    } else {
        k.matrix = gen.mtx != GX_IDENTITY || (gen.postMtx != GX_PTIDENTITY && !gen.normalize);
        if (k.matrix == 0) {
            k.projective = full && !from_uv(k.source);
        } else if (full && !k.normalize) {
            setup.checkedCoords |= uint8_t(1u << index);
        }
    }
    if (k.normalize) {
        k.projective = full;
        k.matrix = std::max<uint8_t>(k.matrix, 1);
    }
    setup.projective |= uint8_t(k.projective << index);
}

Vec4<float> channel_color(uint32_t channel, Vec4<float> ColorChannelState::*color) {
    const Vec4<float>& rgb = g_gxState.colorChannelState[channel].*color;
    return {rgb[0], rgb[1], rgb[2], (g_gxState.colorChannelState[channel + 2].*color)[3]};
}

void multiply(float* out, const Mat4x4<float>& projection, const Mat3x4<float>& view) {
    const Vec4<float>* rows = &projection.m0;
    for (int r = 0; r < 4; r++) {
        dot_rows(out + 4 * r, rows[r], view);
    }
}

/** From the depth range of the GameCube, -w to 0, to -w to w. */
Mat4x4<float> gpu_projection() {
    Mat4x4<float> m = g_gxState.proj;
    for (int c = 0; c < 4; c++) {
        m.m2[c] = 2 * m.m2[c] + m.m3[c];
    }
    return m;
}

void vertex_fog(float* out) {
    const FogState& fog = g_gxState.fog;
    const float nearZ = g_gxState.renderViewport.znear, range = g_gxState.renderViewport.zfar - nearZ;
    if ((uint32_t(fog.type) & 8) != 0) {
        out[0] = fog.a * range * 0.5f;
        out[1] = fog.a * (nearZ + range * 0.5f) - fog.c;
        out[2] = out[3] = 0;
        return;
    }
    // With the depth range of the GameCube, depth = near + range * (1 - P22 + P23 / w).
    out[0] = fog.a;
    out[1] = fog.b - nearZ - range * (1 - g_gxState.proj.m2[2]);
    out[2] = -range * g_gxState.proj.m2[3];
    out[3] = fog.c;
}

bool is_black(const Vec4<float>& color) {
    return color[0] == 0 && color[1] == 0 && color[2] == 0 && color[3] == 0;
}

void light_rows(float* rows, const DrawState& state) {
    const uint32_t places = state.lightGroups * LightGroup;
    for (uint32_t i = 0; i < places; i++) {
        float* const column = rows + i / LightGroup * LightRows * 4 + i % LightGroup;
        const auto put = [&](uint32_t row, const Vec4<float>& value) {
            for (uint32_t c = 0; c < 3; c++) {
                column[4 * (row + c)] = value[c];
            }
        };
        if (i >= state.lightCount) {
            for (uint32_t row = 0; row < LightRows; row++) {
                column[4 * row] = row == LightDistance ? 1 : 0;
            }
            continue;
        }
        const Light& light = g_gxState.lights[state.lightMap[i]];
        put(LightPosition, light.pos);
        put(LightDirection, light.dir);
        put(LightAngle, light.cosAtt);
        put(LightDistance, light.distAtt);
    }
}

void light_colors(float* rows, const DrawState& state) {
    const uint32_t places = state.lightGroups * LightGroup;
    for (uint32_t i = 0; i < places; i++) {
        for (uint32_t channel = 0; channel < 2; channel++) {
            float* const column = rows + (i / LightGroup * LightColorRows + 4 * channel) * 4 + i % LightGroup;
            const Light* const light = i < state.lightCount ? &g_gxState.lights[state.lightMap[i]] : nullptr;
            for (uint32_t c = 0; c < 4; c++) {
                const uint32_t mask = c < 3 ? state.lightMask[channel] : state.lightAlphaMask[channel];
                column[4 * c] = light != nullptr && (mask >> i & 1) != 0 ? light->color[c] : 0;
            }
        }
    }
}

/** Bit n: register n holds a value that a colour cannot have. */
uint8_t wide_registers() {
    static_assert(sizeof g_gxState.colorRegs == MaxTevRegs * 4 * sizeof(float) && MaxTevRegs <= 8);
    const float32x4_t zero = vdupq_n_f32(0), one = vdupq_n_f32(1);
    uint8_t result = 0;
    for (uint32_t i = 0; i < MaxTevRegs; i++) {
        const float32x4_t values = vld1q_f32(&g_gxState.colorRegs[i][0]);
        const uint32x4_t outside = vorrq_u32(vcltq_f32(values, zero), vcgtq_f32(values, one));
        const uint32x2_t any = vorr_u32(vget_low_u32(outside), vget_high_u32(outside));
        if ((vget_lane_u32(any, 0) | vget_lane_u32(any, 1)) != 0) {
            result |= uint8_t(1u << i);
        }
    }
    return result;
}

}  // namespace

/**
 * A draw that leaves the alpha of the target alone makes the GPU read the target and shade all that lies behind other
 * things, too. Nearly all of the 3D picture is drawn like that. Where the alpha is known it is written once more instead.
 */
static bool keeps_known_alpha(float& alpha) {
    const bool replaces = g_gxState.blendMode == GX_BM_NONE ||
                          (g_gxState.blendMode == GX_BM_BLEND && g_gxState.blendFacSrc == GX_BL_ONE && g_gxState.blendFacDst == GX_BL_ZERO);
    if (!replaces || !g_gxState.colorUpdate || g_gxState.alphaUpdate || !efb_has_alpha(g_gxState.pixelFmt)) {
        return false;
    }
    const std::optional<float> known = even_alpha();
    alpha = known.value_or(0);
    return known.has_value();
}

void update_alpha(DrawState& state) noexcept {
    state.keepsAlpha = keeps_known_alpha(state.alpha);
}

bool needs_alpha_test() noexcept {
    const AlphaCompare& test = g_gxState.alphaCompare;
    if (!test) {
        return false;
    }
    const bool writesDepth = g_gxState.depthCompare && g_gxState.depthUpdate;
    const bool writesAlpha = efb_has_alpha(g_gxState.pixelFmt) && g_gxState.alphaUpdate;
    if (writesDepth || writesAlpha || g_gxState.blendMode != GX_BM_BLEND || g_gxState.blendFacSrc != GX_BL_SRCALPHA ||
        (g_gxState.blendFacDst != GX_BL_ONE && g_gxState.blendFacDst != GX_BL_INVSRCALPHA)) {
        return true;
    }
    const auto lets_all_but_zero_through = [](GXCompare compare, uint32_t reference) {
        return compare == GX_ALWAYS || ((compare == GX_GREATER || compare == GX_NEQUAL) && reference == 0) ||
               (compare == GX_GEQUAL && reference <= 1);
    };
    const bool first = lets_all_but_zero_through(test.comp0, test.ref0), second = lets_all_but_zero_through(test.comp1, test.ref1);
    return !(test.op == GX_AOP_AND ? first && second : test.op == GX_AOP_OR && (first || second));
}

FragmentSetup build_fragment_setup(bool keepsAlpha, bool testsAlpha) noexcept {
    FragmentSetup setup{};
    FragmentKey& k = setup.key;

    const bool hasAlpha = efb_has_alpha(g_gxState.pixelFmt) && g_gxState.alphaUpdate;
    setup.writesColor = g_gxState.colorUpdate || hasAlpha;
    const AlphaCompare& test = g_gxState.alphaCompare;
    setup.usesColors = setup.writesColor || testsAlpha;
    k.alphaCompare = {GX_ALWAYS, GX_ALWAYS};
    if (!setup.usesColors) {
        // Only the depth counts.
        k.stages = 1;
        StageKey& s = k.stage[0];
        s.colorArg.fill(GX_CC_ZERO);
        s.alphaArg.fill(GX_CA_ZERO);
        s.colorClamp = s.alphaClamp = 1;
        s.coord = s.unit = s.channel = s.indirect = None;
        return setup;
    }

    k.stages = uint8_t(std::clamp<uint32_t>(g_gxState.numTevStages, 1, MaxStages));
    k.indirects = uint8_t(std::min<uint32_t>(g_gxState.numIndStages, MaxIndirect));
    const bool chained = uses_previous_coordinate();
    for (uint32_t i = 0; i < k.stages; i++) {
        build_stage(setup, i, chained);
    }
    if (testsAlpha) {
        k.alphaOp = uint8_t(test.op);
        k.alphaCompare = {uint8_t(test.comp0), uint8_t(test.comp1)};
        k.alphaClass = {reference_class(test.comp0, test.ref0), reference_class(test.comp1, test.ref1)};
    }
    if (setup.writesColor) {
        k.fog = uint8_t(uint32_t(g_gxState.fog.type) & 7);
        k.fogCoord = k.fog == 0 ? 0 : setup.coordCount < MaxCoords ? 7 : 8;
        k.constantAlpha = keepsAlpha || (hasAlpha && g_gxState.dstAlpha != UINT32_MAX);
    }
    return setup;
}

void update_fragment_values(DrawState& state) noexcept {
    state.wideRegs = state.fragment->usesColors ? wide_registers() : 0;
}

VertexSetup build_vertex_setup(const FragmentSetup& fragment, bool viewSpace) noexcept {
    VertexSetup setup{};
    VertexKey& k = setup.key;
    setup.pickedMatrix = {None, None, None};
    const auto has = [](GXAttr attribute) { return g_gxState.vtxDesc[attribute] != GX_NONE; };

    for (uint32_t i = 0; i < fragment.key.stages; i++) {
        if (const uint8_t channel = fragment.key.stage[i].channel; channel != None) {
            k.channels |= uint8_t(1u << channel);
        }
    }
    k.palette = has(GX_VA_PNMTXIDX) && !viewSpace;
    k.coords = fragment.coordCount;
    k.fog = fragment.key.fog == 0 ? 0 : (uint32_t(g_gxState.fog.type) & 8) != 0 ? 2 : 1;
    k.fogCoord = fragment.key.fogCoord;
    uint32_t picked = 0;
    for (uint32_t i = 0; i < k.coords; i++) {
        build_coordinate(setup, fragment, i, picked);
    }

    // The lights that shine on any channel in use.
    const uint32_t channels = k.channels | k.innerChannels;
    bool needsNormal = false, needsBasis = false;
    for (uint32_t i = 0; i < 4; i++) {
        const ColorChannelConfig& c = g_gxState.colorChannelConfig[i];
        if ((channels >> (i & 1) & 1) == 0) {
            continue;
        }
        ChannelKey& out = k.channel[i];
        out.vertexMaterial = c.matSrc == GX_SRC_VTX;
        if (c.lightingEnabled) {
            out.lit = 1;
            out.vertexAmbient = c.ambSrc == GX_SRC_VTX;
            setup.channelLights[i] = uint8_t(g_gxState.colorChannelState[i].lightMask.to_ulong());
            if (setup.channelLights[i] != 0) {
                setup.lights |= setup.channelLights[i];
                out.shines = 1;
                out.attenuation = uint8_t(c.attnFn);
                out.diffuse = uint8_t(c.diffFn);
                needsNormal |= c.diffFn != GX_DF_NONE || c.attnFn == GX_AF_SPEC;
            }
        }
    }

    const auto usesColor = [&](uint32_t channel) {
        const ChannelKey &rgb = k.channel[channel], &a = k.channel[channel + 2];
        return rgb.vertexMaterial | rgb.vertexAmbient | a.vertexMaterial | a.vertexAmbient;
    };
    k.color0 = usesColor(0) && has(GX_VA_CLR0);
    k.color1 = usesColor(1) && has(GX_VA_CLR1);
    for (uint32_t i = 0; i < k.coords; i++) {
        const uint32_t source = k.coord[i].source;
        if (from_uv(source)) {
            if (has(GXAttr(GX_VA_TEX0 + source - GX_TG_TEX0))) {
                k.uvs |= uint8_t(1u << (source - GX_TG_TEX0));
            }
        }
        needsNormal |= source == GX_TG_NRM;
        needsBasis |= source == GX_TG_BINRM || source == GX_TG_TANGENT;
    }
    if (has(GX_VA_NRM)) {
        k.normal = needsBasis ? 2 : needsNormal ? 1 : 0;
    }
    return setup;
}

void update_vertex_values(DrawState& state) noexcept {
    const VertexSetup& setup = *state.vertex;
    state.projective = setup.projective;
    for (uint32_t coords = setup.checkedCoords; coords != 0; coords &= coords - 1) {
        const uint32_t i = uint32_t(std::countr_zero(coords));
        if (is_projective(state.fragment->coordMap[i], setup.key.coord[i].source)) {
            state.projective |= uint8_t(1u << i);
        }
    }

    // Without gaps, and without the lights that are off.
    state.lightCount = 0;
    state.lightMask = state.lightAlphaMask = {};
    for (uint32_t lights = setup.lights; lights != 0; lights &= lights - 1) {
        const uint32_t light = uint32_t(std::countr_zero(lights));
        if (is_black(g_gxState.lights[light].color)) {
            continue;
        }
        const uint32_t place = state.lightCount++;
        state.lightMap[place] = uint8_t(light);
        for (uint32_t i = 0; i < 2; i++) {
            state.lightMask[i] |= uint8_t((setup.channelLights[i] >> light & 1) << place);
            state.lightAlphaMask[i] |= uint8_t((setup.channelLights[i + 2] >> light & 1) << place);
        }
    }
    // At least one: a light that goes out must not lead to another program.
    state.lightGroups = setup.lights == 0 ? 0 : state.lightCount > LightGroup ? 2 : 1;
}

FragmentKey DrawState::fragment_key() const {
    FragmentKey key = fragment->key;
    key.wideRegs = wideRegs;
    key.projective = projective;
    key.blackTexels = blackTexels;
    return key;
}

VertexKey DrawState::vertex_key() const {
    VertexKey key = vertex->key;
    key.lightGroups = lightGroups;
    for (uint32_t i = 0; i < key.coords; i++) {
        key.coord[i].projective = projective >> i & 1;
    }
    return key;
}

const float* uniform_values(const UniformUse& use, const DrawState& state, UniformScratch& scratch) noexcept {
    const auto direct = [](const auto& value) { return reinterpret_cast<const float*>(&value); };
    const auto& matrix = g_gxState.pnMtx[g_gxState.currentPnMtx % MaxPnMtx];
    switch (use.uniform) {
    case Uniform::Mvp:
        multiply(scratch, gpu_projection(), state.viewSpace ? IdentityMatrix : matrix.pos);
        return scratch;
    case Uniform::Projection: {
        const Mat4x4<float> m = gpu_projection();
        std::memcpy(scratch, &m, sizeof m);
        return scratch;
    }
    case Uniform::Model:
        return direct(state.viewSpace ? IdentityMatrix : matrix.pos);
    case Uniform::Normal:
        return direct(matrix.nrm);
    case Uniform::Palette:
    case Uniform::NormalPalette:
        static_assert(sizeof(UniformScratch) >= MaxPnMtx * sizeof(Mat3x4<float>));
        for (uint32_t i = 0; i < MaxPnMtx; i++) {
            const PnMtx& from = g_gxState.pnMtx[i];
            std::memcpy(scratch + 12 * i, use.uniform == Uniform::Palette ? &from.pos : &from.nrm, sizeof from.pos);
        }
        return scratch;
    case Uniform::TexturePalette:
        return direct(g_gxState.texMtxs);
    case Uniform::TextureMatrix:
        for (uint32_t i = 0; i < state.fragment->coordCount; i++) {
            texture_matrix(scratch + 12 * i, state.fragment->coordMap[i]);
        }
        return scratch;
    case Uniform::PostMatrix:
        for (uint32_t i = 0; i < state.fragment->coordCount; i++) {
            const TcgConfig& gen = texgen(state.fragment->coordMap[i]);
            const Mat3x4<float>& post = gen.postMtx == GX_PTIDENTITY ?
                                            IdentityMatrix :
                                            g_gxState.ptTexMtxs[(uint32_t(gen.postMtx) - GX_PTTEXMTX0) / 3 % MaxPTTexMtx];
            std::memcpy(scratch + 12 * i, &post, sizeof post);
        }
        return scratch;
    case Uniform::Material:
    case Uniform::Ambient:
        for (uint32_t i = 0; i < 2; i++) {
            const Vec4<float> c = channel_color(i, use.uniform == Uniform::Material ? &ColorChannelState::matColor : &ColorChannelState::ambColor);
            std::memcpy(scratch + 4 * i, &c, sizeof c);
        }
        return scratch;
    case Uniform::Light:
        light_rows(scratch, state);
        return scratch;
    case Uniform::LightColor:
        light_colors(scratch, state);
        return scratch;
    case Uniform::VertexFog:
        vertex_fog(scratch);
        return scratch;
    case Uniform::Register:
        return direct(g_gxState.colorRegs[use.index]);
    case Uniform::Konst:
        return direct(g_gxState.kcolors[use.index]);
    case Uniform::AlphaReference: {
        const float r0 = float(g_gxState.alphaCompare.ref0), r1 = float(g_gxState.alphaCompare.ref1);
        scratch[0] = (r0 - 0.5f) / 255;
        scratch[1] = (r0 + 0.5f) / 255;
        scratch[2] = (r1 - 0.5f) / 255;
        scratch[3] = (r1 + 0.5f) / 255;
        return scratch;
    }
    case Uniform::FogColor:
        return direct(g_gxState.fog.color);
    case Uniform::IndirectMatrix:
        for (uint32_t i = 0; i < MaxIndTexMtxs; i++) {
            const IndTexMtxInfo& info = g_gxState.indTexMtxs[i];
            const float scale = std::exp2(float(info.scaleExp));
            float* rows = scratch + 8 * i;
            rows[0] = info.mtx.m0.x * scale;
            rows[1] = info.mtx.m1.x * scale;
            rows[2] = info.mtx.m2.x * scale;
            rows[4] = info.mtx.m0.y * scale;
            rows[5] = info.mtx.m1.y * scale;
            rows[6] = info.mtx.m2.y * scale;
            rows[3] = rows[7] = scale / 256;
        }
        return scratch;
    case Uniform::CoordScale:
        for (uint32_t i = 0; i < MaxCoords; i++) {
            const TexCoordScale& scale = g_gxState.texCoordScales[i < state.fragment->coordCount ? state.fragment->coordMap[i] : 0];
            scratch[4 * i] = float(scale.scaleS) + 1;
            scratch[4 * i + 1] = float(scale.scaleT) + 1;
            scratch[4 * i + 2] = scratch[4 * i + 3] = 0;
        }
        return scratch;
    case Uniform::TexelSize:
        for (uint32_t i = 0; i < MaxUnits; i++) {
            const GXTexObj_& texture = g_gxState.loadedTextures[i < state.fragment->unitCount ? state.fragment->unitMap[i] : 0];
            scratch[4 * i] = 1.0f / float(std::max(texture.width(), 1u));
            scratch[4 * i + 1] = 1.0f / float(std::max(texture.height(), 1u));
            scratch[4 * i + 2] = scratch[4 * i + 3] = 0;
        }
        return scratch;
    case Uniform::ConstantAlpha:
        scratch[0] = scratch[1] = scratch[2] = scratch[3] = state.keepsAlpha ? state.alpha : float(g_gxState.dstAlpha & 255) / 255;
        return scratch;
    }
    std::memset(scratch, 0, sizeof scratch);
    return scratch;
}

}  // namespace vita::gx
