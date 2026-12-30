#include "device.hpp"

#include <psp2/display.h>
#include <psp2/kernel/processmgr.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "capture.hpp"
#include "dolphin/vi/vi_internal.hpp"
#include "draw.hpp"
#include "effects.hpp"
#include "gfx/depth_peek.hpp"
#include "gfx/recording.hpp"
#include "gfx/tex_copy_conv.hpp"
#include "gpu_clock.hpp"
#include "gpu_memory.hpp"
#include "gx/gx.hpp"
#include "internal.hpp"
#include "shader_cache.hpp"
#include "work_clock.hpp"

#include <vita/gpu_trial.hpp>
#include <vita/pace.hpp>

extern "C" void sceGxmDepthStencilSurfaceSetBackgroundMask(SceGxmDepthStencilSurface* surface, SceBool mask);  // the SDK only has its stub

namespace vita::gx {
namespace {

using aurora::gfx::ClipRect;
using aurora::gfx::Viewport;

constexpr aurora::Module Log{"gxm"};

constexpr uint32_t DisplayBuffers = 3;
constexpr uint32_t VdmBytes = 256 * 1024;
constexpr uint32_t VertexRingBytes = 3 * 1024 * 1024, FragmentRingBytes = 1536 * 1024, FragmentUsseRingBytes = 64 * 1024;
constexpr uint32_t PatcherBufferBytes = 1024 * 1024, PatcherVertexBytes = 1536 * 1024, PatcherFragmentBytes = 2 * 1024 * 1024;
constexpr uint32_t PoolBlockBytes = 16 * 1024 * 1024;
constexpr uint32_t ChunkBytes = 1024 * 1024, MaxChunks = 30;
constexpr uint32_t TileSize = 32;
constexpr uint32_t ScenesPerFrame = 8;  // the most that GXM allows for one render target

SceGxmContext* s_context = nullptr;
SceGxmShaderPatcher* s_patcher = nullptr;
GpuPool s_textures("textures", PoolBlockBytes);

// ---------------------------------------------------------------------------------------------
// Frames

std::array<GpuBlock, DisplayBuffers> s_display;
GpuBlock s_spare;  // see replace_picture
std::array<SceGxmSyncObject*, DisplayBuffers> s_sync{};
uint32_t s_back = 0, s_front = 0;
uint32_t s_frame = 0;
bool s_frameActive = false;
uint32_t s_gpuWait = 0;  // microseconds

SceGxmNotification s_lastScene{};  // the latest that the GPU got

struct FrameSlot {
    SceGxmNotification done{};          // for the last scene of the last frame that used it
    std::vector<uint8_t*> chunks;       // vertices and indices
    std::vector<uint8_t*> released;     // textures to free once this frame is done
    std::shared_ptr<GpuTexture> depth;  // see copy_depth
    bool hasDepth = false;
};
std::array<FrameSlot, FramesInFlight> s_slots;
std::vector<uint8_t*> s_freeChunks;
uint32_t s_chunkCount = 0, s_chunkUsed = ChunkBytes;

FrameSlot& slot() {
    return s_slots[s_frame % FramesInFlight];
}

struct DisplayData {
    void* pixels;
    bool steady;  // whether the game makes a picture for every second refresh of the screen
};
std::array<std::atomic<uint32_t>, MostRefreshes> s_refreshes{};
std::atomic<uint32_t> s_waitingPictures{0}, s_heldPictures{0};

/**
 * Some pictures are finished just before a refresh of the screen and some just after it. If each came as soon as it could,
 * they would stay for one refresh and for three in turn, and movements would shake. So a picture that is early waits for
 * the second refresh, unless the next one is waiting already. When all are early for a while the screen is behind for
 * nothing, and one of them may come sooner. `veryEarly` is one that was there before the last one was shown.
 */
bool has_to_wait(int shown, bool veryEarly) noexcept {
    constexpr uint32_t MostHeld = 150;
    static uint32_t s_held = 0;  // in a row
    if (sceDisplayGetVcount() != shown || s_waitingPictures.load(std::memory_order_relaxed) > 1 || s_held >= MostHeld) {
        s_held = 0;
        return false;
    }
    s_held += veryEarly ? 5 : 1;
    s_heldPictures.fetch_add(1, std::memory_order_relaxed);
    return true;
}

/** Runs on GXM's display thread, when the GPU has finished the picture. */
void show_picture(const void* argument) {
    static int s_shown = 0;  // the refresh that brought the last picture
    static bool s_nextWaits = false;
    if (static_cast<const DisplayData*>(argument)->steady && has_to_wait(s_shown, s_nextWaits)) {
        sceDisplayWaitVblankStart();
    }
    SceDisplayFrameBuf buffer{};
    buffer.size = sizeof buffer;
    buffer.base = static_cast<const DisplayData*>(argument)->pixels;
    buffer.pitch = ScreenWidth;
    buffer.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    buffer.width = ScreenWidth;
    buffer.height = ScreenHeight;
    sceDisplaySetFrameBuf(&buffer, SCE_DISPLAY_SETBUF_NEXTFRAME);
    sceDisplayWaitVblankStart();
    const int now = sceDisplayGetVcount();
    s_refreshes[std::clamp(now - s_shown, 1, int(MostRefreshes)) - 1].fetch_add(1, std::memory_order_relaxed);
    s_shown = now;
    s_nextWaits = s_waitingPictures.fetch_sub(1, std::memory_order_relaxed) > 1;
}

// ---------------------------------------------------------------------------------------------
// Targets and scenes

struct Clear {
    ClipRect rect{};
    uint32_t mask = 0;  // SceGxmColorMask
    bool depth = false;
    aurora::Vec4<float> color{};
    float depthValue = 1;
};

struct Target {
    uint32_t width = 0, height = 0, stride = 0;  // in pixels
    uint8_t* pixels = nullptr;
    uint8_t* depth = nullptr;
    uint8_t* stencil = nullptr;  // only for draw_mask
    SceGxmSyncObject* sync = nullptr;
    bool depthStored = false;  // a scene left its depth in the memory
    bool storesDepth = true;   // the scenes to come do that
    bool masked = false;       // and a mask, see draw_mask
    float backgroundDepth = 1;
    Clear clear;               // to do at the start of the next scene
    std::optional<float> alpha;  // of all pixels
    SceGxmColorSurface colorSurface{};
    SceGxmDepthStencilSurface depthSurface{};
};

Target s_screen;
Target s_textureTarget;  // for a scene on a GpuTexture
std::map<std::pair<uint32_t, uint32_t>, Target> s_offscreen;
Target* s_target = &s_screen;
bool s_inScene = false, s_firstScene = false, s_inTextureScene = false;
uint32_t s_scene = 0;

struct RenderTargetSet {
    std::vector<SceGxmRenderTarget*> targets;
    uint32_t frame = 0, scenes = 0;
};
std::map<std::pair<uint32_t, uint32_t>, RenderTargetSet> s_renderTargets;

const SceGxmRenderTarget* render_target(uint32_t width, uint32_t height) {
    RenderTargetSet& set = s_renderTargets[{width, height}];
    if (set.frame != s_frame) {
        set.frame = s_frame;
        set.scenes = 0;
    }
    const uint32_t index = set.scenes++ / ScenesPerFrame;
    if (index == set.targets.size()) {
        SceGxmRenderTargetParams params{};
        params.width = uint16_t(width);
        params.height = uint16_t(height);
        params.scenesPerFrame = ScenesPerFrame;
        params.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
        params.driverMemBlock = -1;
        SceGxmRenderTarget* target = nullptr;
        if (!check(sceGxmCreateRenderTarget(&params, &target), "sceGxmCreateRenderTarget")) {
            return set.targets.empty() ? nullptr : set.targets.front();
        }
        set.targets.push_back(target);
        Log.info("render target {}x{} number {}", width, height, set.targets.size());
    }
    return set.targets[index];
}

// ---------------------------------------------------------------------------------------------
// State of the context

struct Bound {
    const SceGxmVertexProgram* vertex = nullptr;
    const SceGxmFragmentProgram* fragment = nullptr;
    int depthFunction = -1, depthWrites = -1, cull = -1, biasFactor = 0, biasUnits = 0;
};
Bound s_bound;

Viewport s_viewport{0, 0, float(ScreenWidth), float(ScreenHeight), 0, 1}, s_screenViewport{};
ClipRect s_scissor{0, 0, int32_t(ScreenWidth), int32_t(ScreenHeight)}, s_screenScissor{};
bool s_viewDirty = true, s_masked = false, s_backdrop = false;

constexpr uint32_t FramesInUse = 30;  // that a copy counts as needed after the last use
bool s_copyMayWait = false;

void set_full_view(const Target& target) {
    const float width = float(target.width), height = float(target.height);
    sceGxmSetViewport(s_context, width / 2, width / 2, height / 2, -height / 2, 0.5f, 0.5f);
    s_viewDirty = true;
}

// ---------------------------------------------------------------------------------------------
// Quads for clears, copies and masks

constexpr std::string_view QuadVertexText =
    "void main(float3 position : POSITION, float2 uv0 : TEXCOORD0, out float4 pos : POSITION, out float2 t0 : TEXCOORD0)\n"
    "{\n    pos = float4(position, 1.0);\n    t0 = uv0;\n}\n";
constexpr std::string_view ClearFragmentText =
    "half4 main(uniform float4 uColor) : COLOR\n{\n    return uColor;\n}\n";

struct QuadVertex {
    float x, y, z, u, v;
};

Program s_quadVertex;
SceGxmVertexProgram* s_quadProgram = nullptr;
SceGxmFragmentProgram* s_maskProgram = nullptr;
Program s_clearFragment;
std::map<uint32_t, SceGxmFragmentProgram*> s_clearPrograms;  // by colour mask

bool create_quad_programs() {
    s_quadVertex = load_program(hash_text(QuadVertexText), false, QuadVertexText);
    s_clearFragment = load_program(hash_text(ClearFragmentText), true, ClearFragmentText);
    if (!check(sceGxmShaderPatcherCreateMaskUpdateFragmentProgram(s_patcher, &s_maskProgram), "mask program")) {
        s_maskProgram = nullptr;
    }
    if (!s_quadVertex || !s_clearFragment) {
        return false;
    }
    std::array<SceGxmVertexAttribute, 2> attributes{};
    uint32_t count = 0;
    const auto attribute = [&](const char* name, uint16_t offset, uint8_t components) {
        if (const SceGxmProgramParameter* p = sceGxmProgramFindParameterByName(s_quadVertex.program, name)) {
            attributes[count++] = {0, offset, SCE_GXM_ATTRIBUTE_FORMAT_F32, components, uint16_t(sceGxmProgramParameterGetResourceIndex(p))};
        }
    };
    attribute("position", 0, 3);
    attribute("uv0", 12, 2);
    const SceGxmVertexStream stream{sizeof(QuadVertex), SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
    return check(sceGxmShaderPatcherCreateVertexProgram(s_patcher, s_quadVertex.id, attributes.data(), count, &stream, 1, &s_quadProgram),
                 "quad vertex program");
}

SceGxmFragmentProgram* create_fragment_program(const Program& program, uint32_t mask) {
    SceGxmBlendInfo blend{};
    blend.colorMask = uint8_t(mask);
    blend.colorFunc = blend.alphaFunc = SCE_GXM_BLEND_FUNC_NONE;
    blend.colorSrc = blend.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
    blend.colorDst = blend.alphaDst = SCE_GXM_BLEND_FACTOR_ZERO;
    SceGxmFragmentProgram* result = nullptr;
    check(sceGxmShaderPatcherCreateFragmentProgram(s_patcher, program.id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE,
                                                   mask == SCE_GXM_COLOR_MASK_ALL ? nullptr : &blend, s_quadVertex.program, &result),
          "quad fragment program");
    return result;
}

/** A rectangle in pixels of the target. The programs and the state come before. */
void draw_quad(const Target& target, const ClipRect& rect, float depth, const float (&uv)[4]) {
    auto* vertices = reinterpret_cast<QuadVertex*>(allocate_frame_memory(4 * sizeof(QuadVertex) + 4 * sizeof(uint16_t), 16));
    if (vertices == nullptr || s_quadProgram == nullptr) {
        return;
    }
    const float left = 2 * float(rect.x) / float(target.width) - 1, right = 2 * float(rect.x + rect.width) / float(target.width) - 1;
    const float top = 1 - 2 * float(rect.y) / float(target.height), bottom = 1 - 2 * float(rect.y + rect.height) / float(target.height);
    const float z = 2 * depth - 1;
    vertices[0] = {left, top, z, uv[0], uv[1]};
    vertices[1] = {right, top, z, uv[2], uv[1]};
    vertices[2] = {left, bottom, z, uv[0], uv[3]};
    vertices[3] = {right, bottom, z, uv[2], uv[3]};
    auto* indices = reinterpret_cast<uint16_t*>(vertices + 4);
    for (uint16_t i = 0; i < 4; i++) {
        indices[i] = i;
    }
    sceGxmSetVertexStream(s_context, 0, vertices);
    check(sceGxmDraw(s_context, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, indices, 4), "quad");
}

constexpr float WholeTexture[4] = {0, 0, 1, 1};

void draw_clear(Target& target, const Clear& clear) {
    capture_clear({clear.rect.x, clear.rect.y, clear.rect.width, clear.rect.height}, clear.mask, clear.depth,
                  {clear.color[0], clear.color[1], clear.color[2], clear.color[3]}, clear.depthValue);
    if (s_quadProgram == nullptr) {
        return;
    }
    SceGxmFragmentProgram*& program = s_clearPrograms[clear.mask];
    if (program == nullptr && (program = create_fragment_program(s_clearFragment, clear.mask)) == nullptr) {
        return;
    }
    set_full_view(target);
    sceGxmSetRegionClip(s_context, SCE_GXM_REGION_CLIP_NONE, 0, 0, 0, 0);
    bind_vertex_program(s_quadProgram);
    bind_fragment_program(program);
    bind_depth(SCE_GXM_DEPTH_FUNC_ALWAYS, clear.depth);
    bind_cull(SCE_GXM_CULL_NONE);
    bind_depth_bias(0, 0);
    void* uniforms = nullptr;
    if (check(sceGxmReserveFragmentDefaultUniformBuffer(s_context, &uniforms), "clear uniforms")) {
        const SceGxmProgramParameter* color = sceGxmProgramFindParameterByName(s_clearFragment.program, "uColor");
        const float values[4] = {clear.color[0], clear.color[1], clear.color[2], clear.color[3]};
        sceGxmSetUniformDataF(uniforms, color, 0, 4, values);
        draw_quad(target, clear.rect, clear.depthValue, WholeTexture);
    }
}

/** Pixels of a depth surface, which is made of whole tiles. */
uint32_t depth_pixels(uint32_t width, uint32_t height) {
    return ((width + TileSize - 1) & ~(TileSize - 1)) * ((height + TileSize - 1) & ~(TileSize - 1));
}

bool depth_in_tiles() { return trial() == gpu_trial::TiledDepth; }

bool begin_scene(Target& target, bool withDepth) {
    const SceGxmRenderTarget* renderTarget = render_target(target.width, target.height);
    if (renderTarget == nullptr ||
        !check(sceGxmColorSurfaceInit(&target.colorSurface, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
                                      SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, target.width, target.height,
                                      target.stride, target.pixels),
               "sceGxmColorSurfaceInit")) {
        return false;
    }
    if (withDepth) {
        const uint32_t stride = (target.width + TileSize - 1) & ~(TileSize - 1);
        if (!check(sceGxmDepthStencilSurfaceInit(&target.depthSurface, SCE_GXM_DEPTH_STENCIL_FORMAT_DF32M_S8,
                                                 depth_in_tiles() ? SCE_GXM_DEPTH_STENCIL_SURFACE_TILED : SCE_GXM_DEPTH_STENCIL_SURFACE_LINEAR, stride,
                                                 target.depth, target.stencil),
                   "sceGxmDepthStencilSurfaceInit")) {
            return false;
        }
        sceGxmDepthStencilSurfaceSetBackgroundDepth(&target.depthSurface, target.backgroundDepth);
        sceGxmDepthStencilSurfaceSetBackgroundMask(&target.depthSurface, SCE_TRUE);
        sceGxmDepthStencilSurfaceSetForceLoadMode(
            &target.depthSurface, target.depthStored ? SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED : SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
        sceGxmDepthStencilSurfaceSetForceStoreMode(
            &target.depthSurface, target.storesDepth ? SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED : SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);
    } else {
        sceGxmDepthStencilSurfaceInitDisabled(&target.depthSurface);
    }
    if (!check(sceGxmBeginScene(s_context, 0, renderTarget, nullptr, nullptr, target.sync, &target.colorSurface, &target.depthSurface),
               "sceGxmBeginScene")) {
        return false;
    }
    capture_target(target.pixels, target.width, target.height);
    if (withDepth && !target.depthStored) {
        capture_background(target.backgroundDepth);
    }
    s_scene++;
    s_bound = {};
    s_viewDirty = true;
    s_masked = withDepth && target.depthStored && target.masked;
    sceGxmSetTwoSidedEnable(s_context, SCE_GXM_TWO_SIDED_DISABLED);
    sceGxmSetFrontStencilFunc(s_context, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP,
                              SCE_GXM_STENCIL_OP_KEEP, 0, 0);
    sceGxmSetFrontDepthBias(s_context, 0, 0);
    return true;
}

void kick_scene(SceneKind kind, const Target& target) {
    const SceGxmNotification done = scene_done(kind, target.width, target.height);
    if (check(sceGxmEndScene(s_context, nullptr, &done), "sceGxmEndScene")) {
        scene_kicked();
        s_lastScene = done;
    }
}

void end_scene() {
    if (s_inScene) {
        const Working working(Work::Scenes);
        kick_scene(s_target != &s_screen ? SceneKind::Offscreen : std::exchange(s_firstScene, false) ? SceneKind::World : SceneKind::Rest, *s_target);
        s_inScene = false;
        s_target->depthStored = s_target->storesDepth;
        s_target->masked = s_masked;
    }
}

/**
 * Lets through only what lies in `rect`, to the pixel. The mask is a bit of the depth: the M of the format DF32M.
 * With a format that has none the console refuses these draws with 0x805B001F. No emulator shows that.
 */
void draw_mask(const Target& target, const ClipRect* rect) {
    if (s_maskProgram == nullptr || s_quadProgram == nullptr) {
        return;
    }
    set_full_view(target);
    bind_vertex_program(s_quadProgram);
    bind_fragment_program(s_maskProgram);
    bind_depth(SCE_GXM_DEPTH_FUNC_ALWAYS, false);
    bind_cull(SCE_GXM_CULL_NONE);
    bind_depth_bias(0, 0);
    const auto stencil = [](SceGxmStencilFunc function) {
        sceGxmSetFrontStencilFunc(s_context, function, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0, 0);
    };
    const ClipRect all{0, 0, int32_t(target.width), int32_t(target.height)};
    if (rect != nullptr) {
        stencil(SCE_GXM_STENCIL_FUNC_NEVER);
        draw_quad(target, all, 0, WholeTexture);
        stencil(SCE_GXM_STENCIL_FUNC_ALWAYS);
        draw_quad(target, *rect, 0, WholeTexture);
    } else {
        stencil(SCE_GXM_STENCIL_FUNC_ALWAYS);
        draw_quad(target, all, 0, WholeTexture);
    }
    s_masked = rect != nullptr;
}

// ---------------------------------------------------------------------------------------------
// Copies

struct CopyProgram {
    std::string expression;
    bool fromDepth = false;
    Program fragment;
    SceGxmFragmentProgram* program = nullptr;
};
std::map<std::pair<GXTexFmt, bool>, CopyProgram> s_copyPrograms;  // by format, and whether the alpha of the source does not count

/** What a copy writes, from c, the colour of the source, or z, its depth from 0 to 1. */
std::string copy_expression(GXTexFmt format, bool opaque, bool& fromDepth) {
    const std::string intensity = "(dot(c.rgb, half3(0.257, 0.504, 0.098)) + 0.0627451)";
    const auto four = [](const std::string& v) { return "(floor(" + v + " * 16.0) / 15.0)"; };
    const auto gray = [](const std::string& v) { return "half4(" + v + "," + v + "," + v + "," + v + ")"; };
    const auto grayAlpha = [](const std::string& v, const std::string& a) { return "half4(" + v + "," + v + "," + v + "," + a + ")"; };
    const std::string alpha = opaque ? "1.0" : "c.a";
    fromDepth = false;
    switch (uint32_t(format)) {
    case GX_TF_I4:
        return gray(four(intensity));
    case GX_TF_I8:
        return gray(intensity);
    case GX_TF_IA4:
        return grayAlpha(four(intensity), four(alpha));
    case GX_TF_IA8:
        return grayAlpha(intensity, alpha);
    case GX_CTF_R4:
        return gray(four("c.r"));
    case GX_CTF_RA4:
        return grayAlpha(four("c.r"), four(alpha));
    case GX_CTF_RA8:
        return grayAlpha("c.r", alpha);
    case GX_CTF_A8:
        return gray(alpha);
    case GX_CTF_R8:
        return gray("c.r");
    case GX_CTF_G8:
        return gray("c.g");
    case GX_CTF_B8:
        return gray("c.b");
    case GX_CTF_RG8:
        return grayAlpha("c.r", "c.g");
    case GX_CTF_GB8:
        return grayAlpha("c.g", "c.b");
    case GX_TF_Z8:
        fromDepth = true;
        return gray("(floor(z * 255.99) / 255.0)");
    case GX_TF_Z16:
        fromDepth = true;
        return grayAlpha("(floor(z * 255.99) / 255.0)", "frac(z * 255.99)");
    case GX_TF_Z24X8:
        fromDepth = true;
        return "half4(floor(z * 255.99) / 255.0, frac(z * 255.99), frac(z * 65535.0), 1.0)";
    case GX_TF_RGB565:
        return "half4(c.rgb, 1.0)";
    default:
        return opaque ? "half4(c.rgb, 1.0)" : "c";
    }
}

CopyProgram create_copy_program(const std::string& expression, bool fromDepth) {
    CopyProgram result{expression, fromDepth};
    if (s_quadVertex) {
        const std::string text = std::string("half4 main(float2 t0 : TEXCOORD0, uniform sampler2D s0 : TEXUNIT0) : COLOR\n{\n    ") +
                                 (fromDepth ? "float z = min(tex2D(s0, t0).r, 1.0);\n" : "half4 c = tex2D(s0, t0);\n") +
                                 "    return " + expression + ";\n}\n";
        result.fragment = load_program(hash_text(text), true, text);
        if (result.fragment) {
            result.program = create_fragment_program(result.fragment, SCE_GXM_COLOR_MASK_ALL);
        }
    }
    return result;
}

const CopyProgram& copy_program(GXTexFmt format, bool opaque) {
    const auto [it, isNew] = s_copyPrograms.try_emplace({format, opaque});
    if (isNew) {
        bool fromDepth = false;
        const std::string expression = copy_expression(format, opaque, fromDepth);
        it->second = create_copy_program(expression, fromDepth);
    }
    return it->second;
}

SceGxmTexture picture_of(const Target& target) {
    SceGxmTexture texture{};
    check(sceGxmTextureInitLinear(&texture, target.pixels, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, target.width, target.height, 1),
          "texture of a target");
    return texture;
}

void copy_target(Target& source, const ClipRect& rect, GpuTexture& result, const CopyProgram& copy) {
    const bool smooth = !copy.fromDepth && (rect.width != int32_t(result.width) || rect.height != int32_t(result.height));
    const float width = float(source.width), height = float(source.height);
    const float uv[4] = {float(rect.x) / width, float(rect.y) / height, float(rect.x + rect.width) / width, float(rect.y + rect.height) / height};
    capture_copy(source.pixels, result.memory, result.width, result.height, uv, copy.expression, copy.fromDepth, smooth);

    SceGxmTexture texture;
    if (copy.fromDepth) {
        if (!check(depth_in_tiles() ? sceGxmTextureInitTiled(&texture, source.depth, SCE_GXM_TEXTURE_FORMAT_F32M_R, source.width, source.height, 1) :
                                      sceGxmTextureInitLinearStrided(&texture, source.depth, SCE_GXM_TEXTURE_FORMAT_F32M_R, source.width, source.height,
                                                                     ((source.width + TileSize - 1) & ~(TileSize - 1)) * 4),
                   "texture of a depth")) {
            return;
        }
    } else {
        texture = picture_of(source);
    }
    if (copy.program == nullptr) {
        return;
    }
    const SceGxmTextureFilter filter = smooth ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT;
    sceGxmTextureSetMinFilter(&texture, filter);
    sceGxmTextureSetMagFilter(&texture, filter);
    if (begin_texture_scene(result)) {
        set_full_view(s_textureTarget);
        sceGxmSetRegionClip(s_context, SCE_GXM_REGION_CLIP_NONE, 0, 0, 0, 0);
        bind_vertex_program(s_quadProgram);
        bind_fragment_program(copy.program);
        bind_depth(SCE_GXM_DEPTH_FUNC_ALWAYS, false);
        bind_cull(SCE_GXM_CULL_NONE);
        sceGxmSetFragmentTexture(s_context, 0, &texture);
        draw_quad(s_textureTarget, {0, 0, int32_t(result.width), int32_t(result.height)}, 0, uv);
        end_texture_scene();
    }
}

// For GXPeekZ. Reading the depth buffer itself would find a picture that the GPU is working on, so a small copy
// is made of the last one, while someone asks. It can be read when the GPU is done with that frame.
constexpr uint32_t DepthCopyWidth = 240, DepthCopyHeight = 136;
constexpr int FramesWithDepth = 30;  // after the last question
constexpr const char* DepthCopyExpression =
    "z >= 1.0 ? half4(1.0, 1.0, 1.0, 1.0) : "
    "half4(floor(z * 256.0) / 255.0, floor(frac(z * 256.0) * 256.0) / 255.0, floor(frac(z * 65536.0) * 256.0) / 255.0, 1.0)";
CopyProgram s_depthCopy;
std::atomic<int> s_depthAsked{0};
std::atomic<const uint8_t*> s_depth{nullptr};

void copy_depth() {
    if (s_depthAsked.load(std::memory_order_relaxed) <= 0) {
        return;
    }
    s_depthAsked.fetch_sub(1, std::memory_order_relaxed);
    FrameSlot& now = slot();
    if (!now.depth) {
        now.depth = create_render_texture(DepthCopyWidth, DepthCopyHeight);
    }
    if (now.depth) {
        copy_target(s_screen, {0, 0, int32_t(ScreenWidth), int32_t(ScreenHeight)}, *now.depth, s_depthCopy);
        now.hasDepth = true;
    }
}

/** Where the target is cleared once drawing goes on. */
void set_clear(Target& target, const Clear& clear) {
    const bool whole = clear.rect.x <= 0 && clear.rect.y <= 0 && clear.rect.x + clear.rect.width >= int32_t(target.width) &&
                       clear.rect.y + clear.rect.height >= int32_t(target.height);
    target.clear = clear;
    if ((clear.mask & SCE_GXM_COLOR_MASK_A) != 0 && (whole || target.alpha != clear.color[3])) {
        target.alpha = whole ? std::optional(clear.color[3]) : std::nullopt;
    }
    if (clear.depth && whole) {
        target.depthStored = false;  // the tiles start with the background depth, without a load
        target.backgroundDepth = clear.depthValue;
        target.clear.depth = false;
    }
}

bool create_context() {
    GpuBlock vdm, vertexRing, fragmentRing, fragmentUsse;
    unsigned int usseOffset = 0;
    if (!allocate_block(vdm, "vdm ring", Placement::MainMemory, VdmBytes, false) ||
        !allocate_block(vertexRing, "vertex ring", Placement::MainMemory, VertexRingBytes, false) ||
        !allocate_block(fragmentRing, "fragment ring", Placement::MainMemory, FragmentRingBytes, false) ||
        !allocate_program_memory(fragmentUsse, "fragment usse ring", FragmentUsseRingBytes, false, usseOffset)) {
        return false;
    }
    SceGxmContextParams params{};
    params.hostMem = std::malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE);
    params.hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
    params.vdmRingBufferMem = vdm.base;
    params.vdmRingBufferMemSize = vdm.size;
    params.vertexRingBufferMem = vertexRing.base;
    params.vertexRingBufferMemSize = vertexRing.size;
    params.fragmentRingBufferMem = fragmentRing.base;
    params.fragmentRingBufferMemSize = fragmentRing.size;
    params.fragmentUsseRingBufferMem = fragmentUsse.base;
    params.fragmentUsseRingBufferMemSize = fragmentUsse.size;
    params.fragmentUsseRingBufferOffset = usseOffset;
    return check(sceGxmCreateContext(&params, &s_context), "sceGxmCreateContext");
}

bool create_patcher() {
    GpuBlock buffer, vertex, fragment;
    unsigned int vertexOffset = 0, fragmentOffset = 0;
    if (!allocate_block(buffer, "patcher", Placement::MainMemory, PatcherBufferBytes, false) ||
        !allocate_program_memory(vertex, "vertex programs", PatcherVertexBytes, true, vertexOffset) ||
        !allocate_program_memory(fragment, "fragment programs", PatcherFragmentBytes, false, fragmentOffset)) {
        return false;
    }
    SceGxmShaderPatcherParams params{};
    params.hostAllocCallback = [](void*, unsigned int size) { return std::malloc(size); };
    params.hostFreeCallback = [](void*, void* memory) { std::free(memory); };
    params.bufferMem = buffer.base;
    params.bufferMemSize = buffer.size;
    params.vertexUsseMem = vertex.base;
    params.vertexUsseMemSize = vertex.size;
    params.vertexUsseOffset = vertexOffset;
    params.fragmentUsseMem = fragment.base;
    params.fragmentUsseMemSize = fragment.size;
    params.fragmentUsseOffset = fragmentOffset;
    return check(sceGxmShaderPatcherCreate(&params, &s_patcher), "sceGxmShaderPatcherCreate");
}

}  // namespace

GpuTexture::~GpuTexture() {
    release_texture_memory(memory);
}

bool start_device() noexcept {
    SceGxmInitializeParams init{};
    init.displayQueueMaxPendingCount = DisplayBuffers - 1;
    init.displayQueueCallback = show_picture;
    init.displayQueueCallbackDataSize = sizeof(DisplayData);
    init.parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;
    if (!check(sceGxmInitialize(&init), "sceGxmInitialize")) {
        return false;
    }
    for (uint32_t i = 0; i < DisplayBuffers; i++) {
        if (!allocate_block(s_display[i], "display", Placement::VideoMemory, ScreenWidth * ScreenHeight * 4, true) ||
            !check(sceGxmSyncObjectCreate(&s_sync[i]), "sceGxmSyncObjectCreate")) {
            return false;
        }
        std::memset(s_display[i].base, 0, s_display[i].size);
    }
    if (!allocate_block(s_spare, "display", Placement::VideoMemory, ScreenWidth * ScreenHeight * 4, true)) {
        return false;
    }
    if (!create_context() || !create_patcher()) {
        return false;
    }
    start_gpu_clock();
    s_screen.width = ScreenWidth;
    s_screen.height = ScreenHeight;
    s_screen.stride = ScreenWidth;
    s_screen.depth = allocate_texture_memory(depth_pixels(ScreenWidth, ScreenHeight) * 4);
    s_screen.stencil = allocate_texture_memory(depth_pixels(ScreenWidth, ScreenHeight));
    if (s_screen.depth == nullptr || s_screen.stencil == nullptr) {
        return false;
    }
    start_shader_thread();
    if (!create_quad_programs()) {
        Log.error("the picture stays black: no shaders");
    }
    s_depthCopy = create_copy_program(DepthCopyExpression, true);  // rather now than when the sun comes up
    prepare_effects();
    return true;
}

std::shared_ptr<GpuTexture> create_render_texture(uint32_t width, uint32_t height) noexcept {
    auto texture = std::make_shared<GpuTexture>();
    const uint32_t stride = (width + 7) & ~7u;
    texture->width = width;
    texture->height = height;
    texture->memory = allocate_texture_memory(stride * height * 4);
    if (texture->memory == nullptr) {
        Log.error("no memory for a picture of {}x{}", width, height);
        return nullptr;
    }
    std::memset(texture->memory, 0, stride * height * 4);
    check(sceGxmTextureInitLinear(&texture->texture, texture->memory, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, width, height, 1), "sceGxmTextureInitLinear");
    return texture;
}

SceGxmContext* context() noexcept { return s_context; }
SceGxmShaderPatcher* patcher() noexcept { return s_patcher; }
uint32_t frame_number() noexcept { return s_frame; }
uint32_t take_gpu_wait_time() noexcept { return std::exchange(s_gpuWait, 0); }

uint32_t take_held_pictures() noexcept { return s_heldPictures.exchange(0, std::memory_order_relaxed); }

std::array<uint32_t, MostRefreshes> take_refreshes() noexcept {
    std::array<uint32_t, MostRefreshes> result;
    std::ranges::transform(s_refreshes, result.begin(), [](auto& count) { return count.exchange(0, std::memory_order_relaxed); });
    return result;
}
std::optional<float> even_alpha() noexcept { return s_target->alpha; }
uint32_t scene_number() noexcept { return s_scene; }
bool in_scene() noexcept { return s_inScene; }
bool view_changed() noexcept { return s_viewDirty; }
uint32_t world_trial() noexcept { return s_firstScene && s_target == &s_screen && !s_inTextureScene ? trial() : uint32_t(gpu_trial::Everything); }
bool is_backdrop() noexcept { return s_backdrop; }

void start_frame() noexcept {
    s_frame++;
    FrameSlot& now = slot();
    if (now.done.address != nullptr) {
        const Working working(Work::GpuWaits);
        const uint64_t start = sceKernelGetProcessTimeWide();
        sceGxmNotificationWait(&now.done);
        s_gpuWait += uint32_t(sceKernelGetProcessTimeWide() - start);
        now.done = {};
    }
    s_freeChunks.insert(s_freeChunks.end(), now.chunks.begin(), now.chunks.end());
    now.chunks.clear();
    s_chunkUsed = ChunkBytes;
    for (uint8_t* memory : now.released) {
        s_textures.release(memory);
    }
    now.released.clear();
    if (std::exchange(now.hasDepth, false)) {
        s_depth.store(now.depth->memory, std::memory_order_release);
    }

    s_screen.pixels = s_display[s_back].base;
    s_screen.sync = s_sync[s_back];
    s_target = &s_screen;
    s_screen.storesDepth = s_firstScene = true;
    s_frameActive = true;
    capture_frame_start(s_frame);
    const auto& state = aurora::gx::g_gxState;
    Clear clear;
    clear.rect = {0, 0, int32_t(ScreenWidth), int32_t(ScreenHeight)};
    clear.mask = SCE_GXM_COLOR_MASK_ALL;
    clear.color = state.clearColor;
    clear.depth = true;
    clear.depthValue = float(state.clearDepth) / 16777215.f;
    set_clear(s_screen, clear);
}

void finish_frame() noexcept {
    if (!s_frameActive) {
        return;
    }
    s_target = &s_screen;
    ensure_scene();
    end_scene();
    copy_depth();
    slot().done = s_lastScene;
    capture_frame_end();
    s_frameActive = false;
    sceGxmPadHeartbeat(&s_screen.colorSurface, s_sync[s_back]);
    const DisplayData data{s_display[s_back].base, vita::pace::is_steady()};
    const Working working(Work::GpuWaits);
    const uint64_t start = sceKernelGetProcessTimeWide();
    s_waitingPictures.fetch_add(1, std::memory_order_relaxed);
    check(sceGxmDisplayQueueAddEntry(s_sync[s_front], s_sync[s_back], &data), "sceGxmDisplayQueueAddEntry");
    s_gpuWait += uint32_t(sceKernelGetProcessTimeWide() - start);
    s_front = s_back;
    s_back = (s_back + 1) % DisplayBuffers;
}

bool ensure_scene() noexcept {
    if (s_inScene) {
        return true;
    }
    const Working working(Work::Scenes);
    if (!s_frameActive || !begin_scene(*s_target, true)) {
        return false;
    }
    s_inScene = true;
    if (s_target->clear.mask != 0 || s_target->clear.depth) {
        if (s_masked) {
            draw_mask(*s_target, nullptr);
        }
        draw_clear(*s_target, s_target->clear);
        s_target->clear = {};
    }
    return true;
}

void apply_view() noexcept {
    if (!s_viewDirty) {
        return;
    }
    const Target& target = *s_target;
    Viewport viewport = s_viewport;
    ClipRect scissor = s_scissor;
    if (world_trial() == gpu_trial::QuarterPixels) {
        viewport = {viewport.left / 2, viewport.top / 2, viewport.width / 2, viewport.height / 2, viewport.znear, viewport.zfar};
        scissor = {scissor.x / 2, scissor.y / 2, scissor.width / 2, scissor.height / 2};
    }
    const auto limit = [](float value, uint32_t most) { return std::clamp(int32_t(value), 0, int32_t(most)); };
    // The GameCube clips at the edges of the viewport, GXM does not.
    const int32_t left = std::max(limit(float(scissor.x), target.width), limit(viewport.left + 0.5f, target.width));
    const int32_t top = std::max(limit(float(scissor.y), target.height), limit(viewport.top + 0.5f, target.height));
    const int32_t right = std::min(limit(float(scissor.x + scissor.width), target.width),
                                   limit(viewport.left + viewport.width + 0.5f, target.width));
    const int32_t bottom = std::min(limit(float(scissor.y + scissor.height), target.height),
                                    limit(viewport.top + viewport.height + 0.5f, target.height));
    const float nearest = s_backdrop ? 1 : viewport.znear, farthest = s_backdrop ? 1 : viewport.zfar;
    capture_view(viewport.left, viewport.top, viewport.width, viewport.height, nearest, farthest,
                 {left, top, right - left, bottom - top});

    // Whole tiles are cut by the region of the GPU, and the rest by a mask.
    constexpr int32_t Tile = TileSize;
    const auto aligned = [](int32_t edge, uint32_t end) { return edge % Tile == 0 || edge == int32_t(end); };
    const bool empty = right <= left || bottom <= top || world_trial() == gpu_trial::NoPixels;
    const bool exact = empty || (aligned(left, target.width) && aligned(top, target.height) && aligned(right, target.width) &&
                                 aligned(bottom, target.height));
    if (exact && s_masked) {
        sceGxmSetRegionClip(s_context, SCE_GXM_REGION_CLIP_NONE, 0, 0, 0, 0);
        draw_mask(target, nullptr);
    }
    if (empty) {
        sceGxmSetRegionClip(s_context, SCE_GXM_REGION_CLIP_ALL, 0, 0, TileSize - 1, TileSize - 1);
    } else if (left == 0 && top == 0 && right == int32_t(target.width) && bottom == int32_t(target.height)) {
        sceGxmSetRegionClip(s_context, SCE_GXM_REGION_CLIP_NONE, 0, 0, 0, 0);
    } else {
        sceGxmSetRegionClip(s_context, SCE_GXM_REGION_CLIP_OUTSIDE, uint32_t(left / Tile * Tile), uint32_t(top / Tile * Tile),
                            uint32_t((right + Tile - 1) / Tile * Tile - 1), uint32_t((bottom + Tile - 1) / Tile * Tile - 1));
        if (!exact) {
            const ClipRect rect{left, top, right - left, bottom - top};
            draw_mask(target, &rect);
        }
    }
    const float width = viewport.width / 2, height = viewport.height / 2;
    const float range = (farthest - nearest) / 2;
    sceGxmSetViewport(s_context, viewport.left + width, width, viewport.top + height, -height, nearest + range, range);
    s_viewDirty = false;
}

void set_backdrop(bool on) noexcept {
    s_backdrop = on;
    s_viewDirty = true;  // which makes the next draw set all of its state
}

void alpha_written() noexcept {
    // On the screen only the shadows do that, and they put back the old alpha at the end.
    if (s_target != &s_screen) {
        s_target->alpha.reset();
    }
}

uint8_t* allocate_texture_memory(uint32_t size) noexcept {
    return s_textures.allocate(size);
}

void let_copy_wait() noexcept { s_copyMayWait = true; }

void use_copy(GpuTexture& texture) noexcept {
    texture.lastUse = s_frame;
    if (!texture.waiting || trial() == gpu_trial::NoCopy) {
        return;
    }
    const WaitingCopy copy = *std::exchange(texture.waiting, std::nullopt);
    const CopyProgram& program = copy_program(copy.format, copy.opaque);
    Target source = s_screen;
    if (copy.frame == s_frame) {
        end_scene();
    } else if (program.fromDepth) {
        return;  // that depth is gone
    }
    source.pixels = copy.pixels;  // of an earlier frame, or of this one from before replace_picture
    copy_target(source, copy.rect, texture, program);
}

QuadProgram create_quad_program(std::string_view body, uint32_t textures, uint32_t numbers, const SceGxmBlendInfo* blend) noexcept {
    QuadProgram result;
    result.body = body;
    if (blend != nullptr) {
        result.blend = *blend;
        result.blends = true;
    }
    std::string text = "half4 main(float2 t0 : TEXCOORD0";
    for (uint32_t i = 0; i < textures; i++) {
        text += fmt::format(", uniform sampler2D s{} : TEXUNIT{}", i, i);
    }
    text += fmt::format(", uniform float4 p[{}]) : COLOR\n{{\n{}}}\n", numbers, body);
    if (const Program fragment = load_program(hash_text(text), true, text)) {
        result.numbers = sceGxmProgramFindParameterByName(fragment.program, "p");
        check(sceGxmShaderPatcherCreateFragmentProgram(s_patcher, fragment.id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE,
                                                       blend, s_quadVertex.program, &result.program),
              "program of an effect");
    }
    return result;
}

bool begin_texture_scene(GpuTexture& texture) noexcept {
    end_scene();
    s_textureTarget = {};
    s_textureTarget.width = texture.width;
    s_textureTarget.height = texture.height;
    s_textureTarget.stride = (texture.width + 7) & ~7u;
    s_textureTarget.pixels = texture.memory;
    s_inTextureScene = begin_scene(s_textureTarget, false);
    return s_inTextureScene;
}

void end_texture_scene() noexcept {
    kick_scene(SceneKind::Texture, s_textureTarget);
    s_inTextureScene = false;
    s_bound = {};
}

void cover_target(const QuadProgram& quad, std::span<const SceGxmTexture> textures, std::span<const float> numbers) noexcept {
    const Target& target = s_inTextureScene ? s_textureTarget : *s_target;
    capture_effect({target.pixels, target.width, target.height, textures, numbers, quad.body, quad.blends ? &quad.blend : nullptr});
    if (quad.program == nullptr) {
        return;
    }
    if (s_masked) {
        draw_mask(target, nullptr);
    }
    set_full_view(target);
    sceGxmSetRegionClip(s_context, SCE_GXM_REGION_CLIP_NONE, 0, 0, 0, 0);
    bind_vertex_program(s_quadProgram);
    bind_fragment_program(quad.program);
    bind_depth(SCE_GXM_DEPTH_FUNC_ALWAYS, false);
    bind_cull(SCE_GXM_CULL_NONE);
    bind_depth_bias(0, 0);
    for (uint32_t i = 0; i < textures.size(); i++) {
        sceGxmSetFragmentTexture(s_context, i, &textures[i]);
    }
    void* uniforms = nullptr;
    if (quad.numbers == nullptr || check(sceGxmReserveFragmentDefaultUniformBuffer(s_context, &uniforms), "numbers of an effect")) {
        if (uniforms != nullptr) {
            sceGxmSetUniformDataF(uniforms, quad.numbers, 0, uint32_t(numbers.size()), numbers.data());
        }
        draw_quad(target, {0, 0, int32_t(target.width), int32_t(target.height)}, 0, WholeTexture);
    }
}

SceGxmTexture target_picture() noexcept {
    ensure_scene();  // it may be that the target is only cleared
    end_scene();
    return picture_of(*s_target);
}

bool replace_picture() noexcept {
    if (s_inScene || s_target != &s_screen) {
        return false;
    }
    std::swap(s_display[s_back], s_spare);
    s_screen.pixels = s_display[s_back].base;
    return ensure_scene();
}

void keep_depth_only_if_asked() noexcept {
    if (s_target == &s_screen) {
        s_screen.storesDepth = s_depthAsked.load(std::memory_order_relaxed) > 0;
    }
}

uint32_t used_texture_memory() noexcept {
    return s_textures.used();
}

void release_texture_memory(uint8_t* memory) noexcept {
    if (memory != nullptr) {
        slot().released.push_back(memory);
    }
}

uint8_t* allocate_frame_memory(uint32_t size, uint32_t alignment) noexcept {
    uint32_t start = (s_chunkUsed + alignment - 1) & ~(alignment - 1);
    if (start + size > ChunkBytes) {
        if (size > ChunkBytes) {
            return nullptr;
        }
        if (s_freeChunks.empty()) {
            GpuBlock block;
            if (s_chunkCount == MaxChunks || !allocate_block(block, "vertices", Placement::MainMemory, ChunkBytes, false)) {
                return nullptr;
            }
            s_chunkCount++;
            s_freeChunks.push_back(block.base);
        }
        slot().chunks.push_back(s_freeChunks.back());
        s_freeChunks.pop_back();
        start = 0;
    }
    s_chunkUsed = start + size;
    return slot().chunks.back() + start;
}

bool bind_vertex_program(const SceGxmVertexProgram* program) noexcept {
    if (std::exchange(s_bound.vertex, program) == program) {
        return false;
    }
    sceGxmSetVertexProgram(s_context, program);
    return true;
}

bool bind_fragment_program(const SceGxmFragmentProgram* program) noexcept {
    if (std::exchange(s_bound.fragment, program) == program) {
        return false;
    }
    sceGxmSetFragmentProgram(s_context, program);
    return true;
}

void bind_depth(SceGxmDepthFunc function, bool writes) noexcept {
    if (std::exchange(s_bound.depthFunction, int(function)) != int(function)) {
        sceGxmSetFrontDepthFunc(s_context, function);
    }
    if (std::exchange(s_bound.depthWrites, int(writes)) != int(writes)) {
        sceGxmSetFrontDepthWriteEnable(s_context, writes ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED);
    }
}

void bind_cull(SceGxmCullMode mode) noexcept {
    if (std::exchange(s_bound.cull, int(mode)) != int(mode)) {
        sceGxmSetCullMode(s_context, mode);
    }
}

void bind_depth_bias(int factor, int units) noexcept {
    if (s_bound.biasFactor != factor || s_bound.biasUnits != units) {
        s_bound.biasFactor = factor;
        s_bound.biasUnits = units;
        sceGxmSetFrontDepthBias(s_context, factor, units);
    }
}

}  // namespace vita::gx

// ---------------------------------------------------------------------------------------------
// The functions of Aurora's recorder that its GX front end calls

namespace aurora::gfx {

using namespace vita::gx;

Vec2<uint32_t> get_render_target_size() noexcept {
    return {s_target->width, s_target->height};
}

bool is_offscreen() noexcept {
    return s_target != &s_screen;
}

void set_viewport(const Viewport& viewport) noexcept {
    if (!(viewport == s_viewport)) {
        flush_draws();
        s_viewport = viewport;
        s_viewDirty = true;
    }
}

void set_scissor(const ClipRect& scissor) noexcept {
    if (scissor != s_scissor) {
        flush_draws();
        s_scissor = scissor;
        s_viewDirty = true;
    }
}

void begin_offscreen(uint32_t width, uint32_t height) {
    flush_draws();
    if (!is_offscreen()) {
        s_screenViewport = s_viewport;
        s_screenScissor = s_scissor;
    }
    // The picture of the screen goes on in a new scene later. What waits to be cleared stays so.
    end_scene();
    Target& target = s_offscreen[{width, height}];
    if (target.pixels == nullptr) {
        target.width = width;
        target.height = height;
        target.stride = (width + 7) & ~7u;
        target.pixels = allocate_texture_memory(target.stride * height * 4);
        target.depth = allocate_texture_memory(depth_pixels(width, height) * 4);
        target.stencil = allocate_texture_memory(depth_pixels(width, height));
        AURORA_ASSERT(target.pixels != nullptr && target.depth != nullptr && target.stencil != nullptr, "no memory for a target of {}x{}",
                      width, height);
    }
    const ClipRect all{0, 0, int32_t(width), int32_t(height)};
    Clear clear;
    clear.rect = all;
    clear.mask = SCE_GXM_COLOR_MASK_ALL;
    clear.depth = true;
    set_clear(target, clear);
    s_target = &target;
    s_viewport = {0, 0, float(width), float(height), 0, 1};
    s_scissor = all;
    s_viewDirty = true;
}

void end_offscreen() {
    flush_draws();
    end_scene();
    s_target = &s_screen;
    s_viewport = s_screenViewport;
    s_scissor = s_screenScissor;
    s_viewDirty = true;
}

TextureHandle new_render_texture(uint32_t width, uint32_t height, u32 format, const char*) noexcept {
    return std::make_shared<TextureRef>(wgpu::Texture{create_render_texture(width, height)}, wgpu::TextureView{}, wgpu::TextureView{},
                                        wgpu::Extent3D{width, height, 1}, wgpu::TextureFormat::RGBA8Unorm, 1, format);
}

TextureHandle new_conv_texture(uint32_t width, uint32_t height, u32 format, const char* label) noexcept {
    return new_render_texture(width, height, format, label);
}

void resolve_pass_into(TextureHandle texture, ClipRect rect, bool clearColor, bool clearAlpha, bool clearDepth, Vec4<float> clearColorValue,
                       float clearDepthValue, GXTexFmt resolveFormat, GXPixelFmt sourceFormat) {
    flush_draws();
    if (!s_frameActive) {
        return;
    }
    GpuTexture* const result = texture && rect.width > 0 && rect.height > 0 ? texture->texture.gpu.get() : nullptr;
    const bool opaque = !gx::efb_has_alpha(sourceFormat);
    const bool mayWait = std::exchange(s_copyMayWait, false) && !is_offscreen() && !clearColor && !clearAlpha && !clearDepth;
    if (result != nullptr) {
        result->waiting.reset();
        if (mayWait && s_frame - result->lastUse > FramesInUse) {
            result->waiting = {s_target->pixels, rect, resolveFormat, opaque, s_frame};
            return;
        }
    }
    if (!s_inScene && (s_target->clear.mask != 0 || s_target->clear.depth || !s_target->depthStored)) {
        ensure_scene();  // the copy shows a target that is only cleared
    }
    end_scene();
    if (result != nullptr) {
        const Working working(Work::Scenes);
        copy_target(*s_target, rect, *result, copy_program(resolveFormat, opaque));
    }
    Clear clear;
    clear.rect = rect;
    clear.mask = (clearColor ? SCE_GXM_COLOR_MASK_R | SCE_GXM_COLOR_MASK_G | SCE_GXM_COLOR_MASK_B : 0) | (clearAlpha ? SCE_GXM_COLOR_MASK_A : 0);
    clear.color = clearColorValue;
    clear.depth = clearDepth;
    clear.depthValue = 1.0f - clearDepthValue;  // Aurora counts the depth from the far end
    if (clear.mask != 0 || clear.depth) {
        set_clear(*s_target, clear);
    }
}

void depth_peek::request_snapshot() noexcept {}

bool tex_copy_conv::needs_conversion(GXTexFmt) { return false; }

}  // namespace aurora::gfx

/** The depth under a point of the picture, of up to three frames ago. */
extern "C" void GXPeekZ(u16 x, u16 y, u32* z) {
    using namespace vita::gx;
    s_depthAsked.store(FramesWithDepth, std::memory_order_relaxed);
    if (z == nullptr) {
        return;
    }
    const uint8_t* const depth = s_depth.load(std::memory_order_acquire);
    const auto [width, height] = aurora::vi::configured_fb_size();
    if (depth == nullptr || x >= width || y >= height) {
        *z = 0;
        return;
    }
    const uint32_t column = x * DepthCopyWidth / width, row = y * DepthCopyHeight / height;
    uint32_t value = 0;  // red in the lowest byte
    std::memcpy(&value, depth + (row * DepthCopyWidth + column) * 4, sizeof value);
    *z = __builtin_bswap32(value) >> 8;
}
