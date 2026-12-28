#pragma once
/**
 * A development tool: writes everything that one frame hands to the GPU into a file, to draw it on a
 * PC with tools/framereplay. Without the CMake option VITA_CAPTURE nothing of it is compiled.
 */
#include <psp2/gxm.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace vita::gx {

struct ShaderText;

struct CapturedDraw {
    const std::string *vertexText, *fragmentText;  // GLSL
    uint32_t cull, depthFunction, depthWrites;
    uint32_t colorMask, blendFunction, blendSource, blendTarget;  // GXM values
    int biasFactor, biasUnits;
    const void* vertices;
    uint32_t vertexBytes, stride;
    const uint16_t* indices;
    uint32_t indexCount;
};

/** A quad over a whole target with a program of ours. */
struct CapturedEffect {
    const void* pixels;
    uint32_t width, height;
    std::span<const SceGxmTexture> textures;
    std::span<const float> numbers;
    std::string_view body;
    const SceGxmBlendInfo* blend;
};

#ifdef VITA_CAPTURE

constexpr bool CaptureBuild = true;
bool capturing() noexcept;
void capture_frame_start(uint32_t frame) noexcept;
/** Writes the text of a program to a file of its own. */
void capture_program(uint64_t hash, bool fragment, const std::string& cg) noexcept;
void capture_frame_end() noexcept;
/** A new scene. Colour and depth stay as they were in this memory. */
void capture_target(const void* pixels, uint32_t width, uint32_t height) noexcept;
void capture_view(float left, float top, float width, float height, float nearZ, float farZ, const int32_t (&scissor)[4]) noexcept;
void capture_clear(const int32_t (&rect)[4], uint32_t mask, bool depth, const float (&color)[4], float depthValue) noexcept;
/** The depth of the whole target before the first draw of a scene. */
void capture_background(float depthValue) noexcept;
void capture_copy(const void* source, const void* target, uint32_t width, uint32_t height, const float (&uv)[4],
                  const std::string& expression, bool fromDepth, bool smooth) noexcept;
void capture_effect(const CapturedEffect& effect) noexcept;
/** Forgets attributes, uniforms and textures. Those that follow count for all draws up to the next call. */
void capture_state() noexcept;
void capture_attribute(const char* name, uint32_t offset, uint32_t components, uint32_t kind) noexcept;
void capture_uniform(const std::string& name, const float* values, uint32_t count) noexcept;
void capture_texture(uint32_t unit, const SceGxmTexture& texture) noexcept;
void capture_draw(const CapturedDraw& draw) noexcept;

#else

constexpr bool CaptureBuild = false;
inline bool capturing() noexcept { return false; }
inline void capture_frame_start(uint32_t) noexcept {}
inline void capture_program(uint64_t, bool, const std::string&) noexcept {}
inline void capture_frame_end() noexcept {}
inline void capture_target(const void*, uint32_t, uint32_t) noexcept {}
inline void capture_view(float, float, float, float, float, float, const int32_t (&)[4]) noexcept {}
inline void capture_clear(const int32_t (&)[4], uint32_t, bool, const float (&)[4], float) noexcept {}
inline void capture_background(float) noexcept {}
inline void capture_copy(const void*, const void*, uint32_t, uint32_t, const float (&)[4], const std::string&, bool, bool) noexcept {}
inline void capture_effect(const CapturedEffect&) noexcept {}
inline void capture_state() noexcept {}
inline void capture_attribute(const char*, uint32_t, uint32_t, uint32_t) noexcept {}
inline void capture_uniform(const std::string&, const float*, uint32_t) noexcept {}
inline void capture_texture(uint32_t, const SceGxmTexture&) noexcept {}
inline void capture_draw(const CapturedDraw&) noexcept {}

#endif

}  // namespace vita::gx
