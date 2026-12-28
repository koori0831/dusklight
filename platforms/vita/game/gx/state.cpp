/**
 * The state of the GameCube's GPU as the command stream sets it, and the step from the picture size
 * of the game to the size of the target. After lib/gx/gx.cpp of Aurora (MIT license).
 */
#include <algorithm>
#include <cmath>

#include "dolphin/vi/vi_internal.hpp"
#include "gfx/recording.hpp"
#include "gx/gx.hpp"
#include "registers.hpp"

namespace aurora::gx {

GXState g_gxState{};

void set_viewport_policy(AuroraViewportPolicy policy) noexcept {
    g_gxState.viewportPolicy = policy;
}

Vec2<uint32_t> logical_fb_size() noexcept {
    return gfx::is_offscreen() ? gfx::get_render_target_size() : vi::configured_fb_size();
}

namespace {

/** The step from the game's picture to the target. False when there is none. */
bool targetScale(float& x, float& y) noexcept {
    const auto [fromWidth, fromHeight] = logical_fb_size();
    const auto [toWidth, toHeight] = gfx::get_render_target_size();
    if (g_gxState.viewportPolicy == AURORA_VIEWPORT_NATIVE || fromWidth == 0 || fromHeight == 0 || toWidth == 0 ||
        toHeight == 0) {
        return false;
    }
    x = float(toWidth) / float(fromWidth);
    y = float(toHeight) / float(fromHeight);
    return true;
}

}  // namespace

gfx::Viewport map_logical_viewport(const gfx::Viewport& viewport) noexcept {
    float x = 1, y = 1;
    if (!targetScale(x, y)) {
        return viewport;
    }
    return {viewport.left * x, viewport.top * y, viewport.width * x, viewport.height * y, viewport.znear, viewport.zfar};
}

gfx::ClipRect map_logical_scissor(const gfx::ClipRect& scissor) noexcept {
    float x = 1, y = 1;
    if (!targetScale(x, y)) {
        return scissor;
    }
    const auto [width, height] = gfx::get_render_target_size();
    const int32_t left = std::clamp(int32_t(std::floor(float(scissor.x) * x)), 0, int32_t(width));
    const int32_t top = std::clamp(int32_t(std::floor(float(scissor.y) * y)), 0, int32_t(height));
    const int32_t right = std::clamp(int32_t(std::ceil(float(scissor.x + scissor.width) * x)), left, int32_t(width));
    const int32_t bottom = std::clamp(int32_t(std::ceil(float(scissor.y + scissor.height) * y)), top, int32_t(height));
    return {left, top, right - left, bottom - top};
}

void set_logical_viewport(const gfx::Viewport& viewport) noexcept {
    g_gxState.logicalViewport = viewport;
    set_render_viewport(map_logical_viewport(viewport));
}

void set_render_viewport(const gfx::Viewport& viewport) noexcept {
    if (!(g_gxState.renderViewport == viewport)) {
        g_gxState.renderViewport = viewport;
        g_gxState.dirty |= DirtyUniform;  // the fog depends on the range of the depth
        vita::gx::g_valueChanges |= vita::gx::VertexValues;
    }
    gfx::set_viewport(viewport);
}

void set_logical_scissor(const gfx::ClipRect& scissor) noexcept {
    g_gxState.logicalScissor = scissor;
    set_render_scissor(map_logical_scissor(scissor));
}

void set_render_scissor(const gfx::ClipRect& scissor) noexcept {
    g_gxState.renderScissor = scissor;
    gfx::set_scissor(scissor);
}

}  // namespace aurora::gx
