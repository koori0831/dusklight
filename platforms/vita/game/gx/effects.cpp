#include "effects.hpp"

#include <vita/effects.hpp>

#include <array>
#include <cmath>
#include <iterator>
#include <memory>

#include "device.hpp"
#include "drawing_thread.hpp"
#include "gx/fifo.hpp"
#include "work_clock.hpp"

namespace fifo = aurora::gx::fifo;

namespace vita::gx {
namespace {

// The bodies are Cg, and also GLSL for tools/framereplay.

/** What is brighter than p[0].z, from four pixels of the source for each one. p[0].xy is the size of a pixel of the source. */
constexpr const char* BrightText = R"(    half3 weights = half3(0.25, 0.25, 0.5);
    half3 a = tex2D(s0, t0 + float2(-p[0].x, -p[0].y)).rgb;
    half3 b = tex2D(s0, t0 + float2(p[0].x, -p[0].y)).rgb;
    half3 c = tex2D(s0, t0 + float2(-p[0].x, p[0].y)).rgb;
    half3 d = tex2D(s0, t0 + float2(p[0].x, p[0].y)).rgb;
    half3 sum = a * saturate(dot(a, weights) - p[0].z) + b * saturate(dot(b, weights) - p[0].z)
        + c * saturate(dot(c, weights) - p[0].z) + d * saturate(dot(d, weights) - p[0].z);
    return half4(sum * 0.25, 0.0);
)";

/** Eight places on a circle: at p[0].xy, p[0].zw and so on. Each counts p[4].x. */
constexpr const char* BlurText = R"(    half3 sum = tex2D(s0, t0 + p[0].xy).rgb + tex2D(s0, t0 + p[0].zw).rgb
        + tex2D(s0, t0 + p[1].xy).rgb + tex2D(s0, t0 + p[1].zw).rgb
        + tex2D(s0, t0 + p[2].xy).rgb + tex2D(s0, t0 + p[2].zw).rgb
        + tex2D(s0, t0 + p[3].xy).rgb + tex2D(s0, t0 + p[3].zw).rgb;
    return half4(sum * p[4].x, 0.0);
)";

/** All sizes on top of each other. The small ones are smoothed over four places, half of their pixels (p[1], p[2]) apart. */
constexpr const char* SumText = R"(    half3 sum = tex2D(s4, t0 + float2(-p[2].x, -p[2].y)).rgb + tex2D(s4, t0 + float2(p[2].x, -p[2].y)).rgb
        + tex2D(s4, t0 + float2(-p[2].x, p[2].y)).rgb + tex2D(s4, t0 + float2(p[2].x, p[2].y)).rgb;
    sum = saturate((sum * p[0].w + tex2D(s3, t0 + float2(-p[1].z, -p[1].w)).rgb + tex2D(s3, t0 + float2(p[1].z, -p[1].w)).rgb
        + tex2D(s3, t0 + float2(-p[1].z, p[1].w)).rgb + tex2D(s3, t0 + float2(p[1].z, p[1].w)).rgb) * 0.25);
    sum = saturate(sum * p[0].z + (tex2D(s2, t0 + float2(-p[1].x, -p[1].y)).rgb + tex2D(s2, t0 + float2(p[1].x, -p[1].y)).rgb
        + tex2D(s2, t0 + float2(-p[1].x, p[1].y)).rgb + tex2D(s2, t0 + float2(p[1].x, p[1].y)).rgb) * 0.25);
    sum = saturate(sum * p[0].y + tex2D(s1, t0).rgb);
    return half4(sum * p[0].x + tex2D(s0, t0).rgb, 0.0);
)";

constexpr const char* GlowText = R"(    return half4(tex2D(s0, t0).rgb * p[0].rgb, p[0].a);
)";

// Each has half the size of the one before.
constexpr uint32_t Sizes = 5, FirstWidth = ScreenWidth / 4, FirstHeight = ScreenHeight / 4;

struct Effects {
    QuadProgram bright, blur, sum, add, screen;
    std::shared_ptr<GpuTexture> source, result;
    std::array<std::shared_ptr<GpuTexture>, Sizes> glow;
    bool usable = false;
};
Effects s_effects;

SceGxmBlendInfo glow_blending(SceGxmBlendFactor source) {
    SceGxmBlendInfo blend{};
    blend.colorMask = SCE_GXM_COLOR_MASK_R | SCE_GXM_COLOR_MASK_G | SCE_GXM_COLOR_MASK_B;
    blend.colorFunc = blend.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
    blend.colorSrc = uint8_t(source);
    blend.colorDst = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
    blend.alphaSrc = SCE_GXM_BLEND_FACTOR_ZERO;
    blend.alphaDst = SCE_GXM_BLEND_FACTOR_ONE;
    return blend;
}

/** Makes `target` from the sources and the numbers. */
void make_texture(GpuTexture& target, const QuadProgram& program, std::span<const SceGxmTexture> sources, std::span<const float> numbers) {
    if (begin_texture_scene(target)) {
        cover_target(program, sources, numbers);
        end_texture_scene();
    }
}

}  // namespace

void prepare_effects() noexcept {
    Effects& e = s_effects;
    e.bright = create_quad_program(BrightText, 1, 1);
    e.blur = create_quad_program(BlurText, 1, 5);
    e.sum = create_quad_program(SumText, Sizes, 3);
    const SceGxmBlendInfo add = glow_blending(SCE_GXM_BLEND_FACTOR_ONE), screen = glow_blending(SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_COLOR);
    e.add = create_quad_program(GlowText, 1, 1, &add);
    e.screen = create_quad_program(GlowText, 1, 1, &screen);
    e.source = create_render_texture(FirstWidth, FirstHeight);
    e.result = create_render_texture(FirstWidth, FirstHeight);
    e.usable = e.source && e.result;
    for (uint32_t i = 0; i < Sizes; i++) {
        e.glow[i] = create_render_texture(FirstWidth >> i, FirstHeight >> i);
        e.usable &= e.glow[i] != nullptr;
    }
}

void draw_bloom(const BloomSettings& settings) noexcept {
    Effects& e = s_effects;
    if (!e.usable) {
        return;
    }
    const Working working(Work::Scenes);
    const auto smooth = [](SceGxmTexture texture) {
        sceGxmTextureSetMinFilter(&texture, SCE_GXM_TEXTURE_FILTER_LINEAR);
        sceGxmTextureSetMagFilter(&texture, SCE_GXM_TEXTURE_FILTER_LINEAR);
        return texture;
    };
    const SceGxmTexture picture[] = {smooth(target_picture())};
    make_texture(*e.source, e.bright, picture, std::array{1.0f / ScreenWidth, 1.0f / ScreenHeight, settings.threshold, 0.0f});

    std::array<float, 20> circle{};
    for (uint32_t i = 0; i < 8; i++) {
        const float angle = float(i) * 0.78539816f;
        circle[2 * i] = settings.radiusX * std::cos(angle);
        circle[2 * i + 1] = settings.radiusY * std::sin(angle);
    }
    circle[16] = settings.gain;
    std::array<SceGxmTexture, Sizes> glow;
    for (uint32_t i = 0; i < Sizes; i++) {
        const SceGxmTexture from[] = {smooth(i == 0 ? e.source->texture : e.glow[i - 1]->texture)};
        make_texture(*e.glow[i], e.blur, from, circle);
        glow[i] = smooth(e.glow[i]->texture);
    }
    const auto half = [&](uint32_t i, bool vertical) { return 0.5f / float(vertical ? e.glow[i]->height : e.glow[i]->width); };
    const float numbers[] = {settings.add[0], settings.add[1], settings.add[2], settings.add[3], half(2, false), half(2, true),
                             half(3, false),  half(3, true),   half(4, false),  half(4, true),   0,             0};
    make_texture(*e.result, e.sum, glow, numbers);

    keep_depth_only_if_asked();
    if (ensure_scene()) {
        const SceGxmTexture result[] = {smooth(e.result->texture)};
        cover_target(settings.screen != 0 ? e.screen : e.add, result, std::array{settings.color[0], settings.color[1], settings.color[2], settings.keep});
    }
}

}  // namespace vita::gx

void vita::draw_bloom(const Bloom& bloom) {
    gx::BloomSettings settings{};
    settings.threshold = bloom.threshold;
    settings.radiusX = bloom.radius * bloom.narrow;
    settings.radiusY = bloom.radius;
    // Every size gets its part of the gain, spread over the eight places of the blur. In steps of the colors of GX.
    settings.gain = std::floor(255 * std::pow(bloom.gain, 1.0f / float(gx::Sizes)) / 8) / 255;
    for (uint32_t i = 0; i < std::size(settings.add); i++) {
        settings.add[i] = std::pow(bloom.spread, 1.0f / float(i + 2));
    }
    settings.color[0] = float(bloom.color.r) / 255;
    settings.color[1] = float(bloom.color.g) / 255;
    settings.color[2] = float(bloom.color.b) / 255;
    settings.keep = float(bloom.color.a) / 255;
    settings.screen = bloom.screen;
    fifo::write_u8(gx::CommandPrefix);
    fifo::write_u16(gx::BloomCommand);
    fifo::write_data(&settings, sizeof settings);
    fifo::publish();
}

void vita::set_backdrop(bool on) {
    fifo::write_u8(gx::CommandPrefix);
    fifo::write_u16(gx::BackdropCommand);
    fifo::write_u8(on);
}

void vita::let_next_copy_wait() {
    fifo::write_u8(gx::CommandPrefix);
    fifo::write_u16(gx::LateCopyCommand);
}
