#pragma once
/**
 * The GXM context, frames, scenes and render targets. A scene starts by itself with the first draw
 * after a change of the target.
 */
#include <psp2/gxm.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "gfx/recording.hpp"
#include "renderer.hpp"

namespace vita::gx {

constexpr uint32_t FramesInFlight = 3;

/** A copy of the picture that nobody has needed yet, see vita::let_next_copy_wait. */
struct WaitingCopy {
    uint8_t* pixels;
    aurora::gfx::ClipRect rect;
    GXTexFmt format;
    bool opaque;
    uint32_t frame;
};

/** What a wgpu::Texture holds here: the picture of an EFB copy. */
struct GpuTexture {
    SceGxmTexture texture{};
    uint8_t* memory = nullptr;
    uint32_t width = 0, height = 0;
    uint32_t lastUse = 0;  // the frame of the last draw with it
    std::optional<WaitingCopy> waiting;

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

/** How many pictures stayed for one refresh of the screen, for two and so on, since the last call. The last number is for longer ones too. */
constexpr uint32_t MostRefreshes = 4;
std::array<uint32_t, MostRefreshes> take_refreshes() noexcept;
/** How many of them were early and had to wait for their refresh. */
uint32_t take_held_pictures() noexcept;

/** Starts the scene of the current target if there is none. False if nothing can be drawn. */
bool ensure_scene() noexcept;

/** The alpha of the current target if all of its pixels have the same. */
std::optional<float> even_alpha() noexcept;

/** After a draw that writes its own alpha. */
void alpha_written() noexcept;

/** Grows with every scene. The state of the context is lost when it changes. */
uint32_t scene_number() noexcept;

bool in_scene() noexcept;

/** Which gpu_trial::Trial counts for the current scene. They are only about that of the world. */
uint32_t world_trial() noexcept;

/** True if viewport or scissor wait for apply_view. */
bool view_changed() noexcept;

/** While it is on, draws have the greatest depth, and show only where nothing has been drawn. */
void set_backdrop(bool on) noexcept;
bool is_backdrop() noexcept;

/** Brings viewport and scissor to the GPU if they changed. Part of every draw. */
void apply_view() noexcept;

/** Texture memory. The GPU may still read what is released: it is free three frames later. */
uint8_t* allocate_texture_memory(uint32_t size) noexcept;
uint32_t used_texture_memory() noexcept;
void release_texture_memory(uint8_t* memory) noexcept;

/** Memory for the vertices and indices of this frame. Null when there is none left. */
uint8_t* allocate_frame_memory(uint32_t size, uint32_t alignment) noexcept;

/** Marks the texture as used by a draw, and makes its copy if that waits. Before the scene of the draw starts. */
void use_copy(GpuTexture& texture) noexcept;

/** The next copy may wait until a draw uses it. */
void let_copy_wait() noexcept;

std::shared_ptr<GpuTexture> create_render_texture(uint32_t width, uint32_t height) noexcept;

// For effects that work on whole pictures

/** A program for quads that cover their target. */
struct QuadProgram {
    SceGxmFragmentProgram* program = nullptr;
    const SceGxmProgramParameter* numbers = nullptr;
    std::string body;
    SceGxmBlendInfo blend{};
    bool blends = false;
};

/**
 * `body` are the statements of the program: from t0, the place in the picture from 0 to 1, the textures s0, s1... and
 * `numbers` times four numbers in p. It has to stay in the memory. Without `blend` the result replaces what was there.
 */
QuadProgram create_quad_program(std::string_view body, uint32_t textures, uint32_t numbers, const SceGxmBlendInfo* blend = nullptr) noexcept;

/** A scene that draws on a texture. The current target goes on in a new scene later. */
bool begin_texture_scene(GpuTexture& target) noexcept;
void end_texture_scene() noexcept;

/** Draws on all of the target of the current scene. */
void cover_target(const QuadProgram& program, std::span<const SceGxmTexture> textures, std::span<const float> numbers) noexcept;

/** What the current target shows so far, as a texture. Ends its scene. */
SceGxmTexture target_picture() noexcept;

/**
 * The picture so far, from target_picture(), stays as it is, and what follows becomes a new one. The next draw has to
 * cover all of it. The GPU then does not have to read what the scenes before have left in the memory.
 */
bool replace_picture() noexcept;

/** The next scene of the screen is the last one that needs the depth, unless GXPeekZ does. */
void keep_depth_only_if_asked() noexcept;

/** The caches that keep the state of the context from being set twice. */
/** They return whether it is another one than before. If not, its uniforms are still there, too. */
bool bind_vertex_program(const SceGxmVertexProgram* program) noexcept;
bool bind_fragment_program(const SceGxmFragmentProgram* program) noexcept;
void bind_depth(SceGxmDepthFunc function, bool writes) noexcept;
void bind_cull(SceGxmCullMode mode) noexcept;
void bind_depth_bias(int factor, int units) noexcept;

}  // namespace vita::gx
