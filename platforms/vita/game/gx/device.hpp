#pragma once
/**
 * The GXM context, frames, scenes and render targets. A scene starts by itself with the first draw
 * after a change of the target.
 */
#include <psp2/gxm.h>

#include <cstdint>

#include "renderer.hpp"

namespace vita::gx {

constexpr uint32_t FramesInFlight = 3;

/** What a wgpu::Texture holds here: the picture of an EFB copy. */
struct GpuTexture {
    SceGxmTexture texture{};
    uint8_t* memory = nullptr;
    uint32_t width = 0, height = 0;

    GpuTexture() = default;
    GpuTexture(const GpuTexture&) = delete;
    GpuTexture& operator=(const GpuTexture&) = delete;
    ~GpuTexture();
};

bool start_device() noexcept;
SceGxmContext* context() noexcept;
SceGxmShaderPatcher* patcher() noexcept;

/** Counts up from 1. */
uint32_t frame_number() noexcept;
void start_frame() noexcept;
void finish_frame() noexcept;

/** Microseconds since the last call that this side waited for the GPU or the display. */
uint32_t take_gpu_wait_time() noexcept;

/** Starts the scene of the current target if there is none. False if nothing can be drawn. */
bool ensure_scene() noexcept;

/** Grows with every scene. The state of the context is lost when it changes. */
uint32_t scene_number() noexcept;

bool in_scene() noexcept;

/** True if viewport or scissor wait for apply_view. */
bool view_changed() noexcept;

/** Brings viewport and scissor to the GPU if they changed. Part of every draw. */
void apply_view() noexcept;

/** Texture memory. The GPU may still read what is released: it is free three frames later. */
uint8_t* allocate_texture_memory(uint32_t size) noexcept;
uint32_t used_texture_memory() noexcept;
void release_texture_memory(uint8_t* memory) noexcept;

/** Memory for the vertices and indices of this frame. Null when there is none left. */
uint8_t* allocate_frame_memory(uint32_t size, uint32_t alignment) noexcept;

/** The caches that keep the state of the context from being set twice. */
void bind_vertex_program(const SceGxmVertexProgram* program) noexcept;
void bind_fragment_program(const SceGxmFragmentProgram* program) noexcept;
void bind_depth(SceGxmDepthFunc function, bool writes) noexcept;
void bind_cull(SceGxmCullMode mode) noexcept;
void bind_depth_bias(int factor, int units) noexcept;

}  // namespace vita::gx
