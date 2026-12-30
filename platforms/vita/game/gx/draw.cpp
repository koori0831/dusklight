#include "draw.hpp"

#include <psp2/kernel/processmgr.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <xxhash.h>

#include "capture.hpp"
#include "command_reader.hpp"
#include "copy.hpp"
#include "device.hpp"
#include "draw_setups.hpp"
#include "gpu_memory.hpp"
#include "gx/gx.hpp"
#include "gfx/recording.hpp"
#include "internal.hpp"
#include "leaves.hpp"
#include "mesh.hpp"
#include "particles.hpp"
#include "registers.hpp"
#include "shader_cache.hpp"
#include "shader_list.hpp"
#include "texture_cache.hpp"
#include "triangles.hpp"
#include "vertex_decode.hpp"
#include "work_clock.hpp"

#include <vita/gpu_trial.hpp>

namespace vita::gx {

struct BoundUniform {
    UniformUse use;
    const SceGxmProgramParameter* parameter;  // null if the compiler found no use for it
    uint32_t offset;                          // in the default uniform buffer, in floats
    uint32_t floats;                          // the compiler can keep less than the text asks for
    bool plain;                               // the floats lie in the buffer as they are
};

struct Shader {
    uint64_t hash = 0;
    ProgramState state = ProgramState::Pending;
    uint32_t looked = 0;  // finished_programs() when it was last pending
    Program program;
    std::vector<BoundUniform> uniforms;
    bool hasBuffer = false;
    std::string glsl;  // for a capture
};

struct FragmentShader : Shader {};

struct VertexShader : Shader {
    VertexLayout layout;
    SceGxmVertexProgram* patched = nullptr;
};

namespace {

using namespace aurora::gx;

constexpr aurora::Module Log{"draw"};
constexpr uint32_t MaxVertices = 65536;  // of one batch, for indices of 16 bits
constexpr uint32_t MaxIndices = 196608;

/**
 * To measure the work of the processor in an emulator, where no shader can be compiled: does all of
 * it as if every program were there, except for the calls that need one.
 */
#if VITA_DRY_RUN
constexpr bool DryRun = true;
#else
constexpr bool DryRun = false;
#endif

// ---------------------------------------------------------------------------------------------
// Programs

std::unordered_map<uint64_t, VertexShader> s_vertexShaders;             // by the hash of the key
std::unordered_map<uint64_t, FragmentShader> s_fragmentShaders;         // by the hash of the key
std::unordered_map<uint64_t, SceGxmFragmentProgram*> s_fragmentPrograms;  // by both shaders and the blending

void request_shader(Shader& shader, ShaderText&& text, bool fragment) {
    shader.hash = hash_text(text.cg);
    request_program(shader.hash, fragment, text.cg);
    shader.looked = finished_programs() - 1;
    if constexpr (CaptureBuild) {
        capture_program(shader.hash, fragment, text.cg);
        shader.glsl = std::move(text.glsl);
    }
    for (const UniformUse& use : text.uniforms) {
        shader.uniforms.push_back({use, nullptr, 0, 0, false});
    }
}

/** Looks if the program of a shader is there now. */
void update_shader(Shader& shader, bool wait) {
    if (shader.state != ProgramState::Pending || (!wait && shader.looked == finished_programs())) {
        return;
    }
    shader.looked = finished_programs();
    shader.state = DryRun ? ProgramState::Ready :
                   wait   ? wait_for_program(shader.hash, shader.program) :
                            find_program(shader.hash, shader.program);
    if (shader.state != ProgramState::Ready) {
        return;
    }
    if constexpr (DryRun) {
        for (BoundUniform& bound : shader.uniforms) {
            bound.floats = bound.use.count * 4;
            bound.plain = shader.hasBuffer = true;
        }
        return;
    }
    for (BoundUniform& bound : shader.uniforms) {
        const UniformUse& use = bound.use;
        bound.parameter = sceGxmProgramFindParameterByName(shader.program.program, uniform_name(use).c_str());
        if (bound.parameter != nullptr) {
            const uint32_t components = sceGxmProgramParameterGetComponentCount(bound.parameter);
            bound.offset = sceGxmProgramParameterGetResourceIndex(bound.parameter);
            bound.floats = std::min<uint32_t>(sceGxmProgramParameterGetArraySize(bound.parameter), use.count) * components;
            bound.plain = components == 4 && sceGxmProgramParameterGetType(bound.parameter) == SCE_GXM_PARAMETER_TYPE_F32;
            if (components != 4) {
                Log.warn("uniform {} has {} components", uniform_name(use), components);
                bound.floats = 0;
            }
        }
    }
    shader.hasBuffer = sceGxmProgramGetDefaultUniformBufferSize(shader.program.program) > 0;
}

void update_vertex_shader(VertexShader& shader, bool wait) {
    if (shader.state != ProgramState::Pending) {
        return;
    }
    update_shader(shader, wait);
    if (shader.state != ProgramState::Ready || DryRun) {
        return;
    }
    std::array<SceGxmVertexAttribute, 16> attributes{};
    uint32_t count = 0;
    for (uint32_t i = 0; i < shader.layout.count; i++) {
        const VertexField& field = shader.layout.fields[i];
        const SceGxmProgramParameter* const p = sceGxmProgramFindParameterByName(shader.program.program, AttributeNames[field.name]);
        if (p != nullptr) {
            attributes[count++] = {0, field.offset, field.format, field.components, uint16_t(sceGxmProgramParameterGetResourceIndex(p))};
        }
    }
    const SceGxmVertexStream stream{uint16_t(shader.layout.stride), SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
    check(sceGxmShaderPatcherCreateVertexProgram(patcher(), shader.program.id, attributes.data(), count, &stream, 1, &shader.patched),
          "vertex program");
}

VertexShader& find_vertex_shader(const DrawState& state) {
    const uint32_t variation = state.lightGroups | uint32_t(state.projective) << 8;
    if (VertexShader* const known = state.vertex->shaders.find(variation)) {
        return *known;
    }
    const VertexKey key = state.vertex_key();
    const auto [it, isNew] = s_vertexShaders.try_emplace(XXH3_64bits(&key, sizeof key));
    VertexShader& shader = it->second;
    if (isNew) {
        remember_shader(key);
        request_shader(shader, write_vertex_shader(key), false);
        shader.layout = vertex_layout(key);
    }
    state.vertex->shaders.add(variation, &shader);
    return shader;
}

FragmentShader& find_fragment_shader(const DrawState& state) {
    const uint32_t variation = state.wideRegs | uint32_t(state.projective) << 8 | uint32_t(state.blackTexels) << 16;
    if (FragmentShader* const known = state.fragment->shaders.find(variation)) {
        return *known;
    }
    const FragmentKey key = state.fragment_key();
    const auto [it, isNew] = s_fragmentShaders.try_emplace(XXH3_64bits(&key, key.size()));
    FragmentShader& shader = it->second;
    if (isNew) {
        remember_shader(key);
        request_shader(shader, write_fragment_shader(key), true);
    }
    state.fragment->shaders.add(variation, &shader);
    return shader;
}

// ---------------------------------------------------------------------------------------------
// Blending

SceGxmBlendFactor blend_factor(GXBlendFactor factor, bool target, bool hasAlpha) {
    switch (factor) {
    case GX_BL_ZERO:
        return SCE_GXM_BLEND_FACTOR_ZERO;
    case GX_BL_SRCCLR:  // of the other side
        return target ? SCE_GXM_BLEND_FACTOR_SRC_COLOR : SCE_GXM_BLEND_FACTOR_DST_COLOR;
    case GX_BL_INVSRCCLR:
        return target ? SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_COLOR : SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case GX_BL_SRCALPHA:
        return SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
    case GX_BL_INVSRCALPHA:
        return SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case GX_BL_DSTALPHA:
        return hasAlpha ? SCE_GXM_BLEND_FACTOR_DST_ALPHA : SCE_GXM_BLEND_FACTOR_ONE;
    case GX_BL_INVDSTALPHA:
        return hasAlpha ? SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_ALPHA : SCE_GXM_BLEND_FACTOR_ZERO;
    default:
        return SCE_GXM_BLEND_FACTOR_ONE;
    }
}

SceGxmBlendFactor for_alpha(SceGxmBlendFactor factor) {
    switch (factor) {
    case SCE_GXM_BLEND_FACTOR_SRC_COLOR:
        return SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
    case SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_COLOR:
        return SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case SCE_GXM_BLEND_FACTOR_DST_COLOR:
        return SCE_GXM_BLEND_FACTOR_DST_ALPHA;
    case SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_COLOR:
        return SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    default:
        return factor;
    }
}

struct Blend {
    uint32_t mask;
    SceGxmBlendFunc function;
    SceGxmBlendFactor source, target, alphaSource, alphaTarget;

    uint32_t key() const {
        return mask | uint32_t(function) << 4 | uint32_t(source) << 8 | uint32_t(target) << 12 | uint32_t(alphaSource) << 16 |
               uint32_t(alphaTarget) << 20;
    }
    bool replaces() const { return function == SCE_GXM_BLEND_FUNC_ADD && source == SCE_GXM_BLEND_FACTOR_ONE && target == SCE_GXM_BLEND_FACTOR_ZERO &&
                                   alphaSource == source && alphaTarget == target; }
};

Blend current_blend(const DrawState& state) {
    const bool hasAlpha = efb_has_alpha(g_gxState.pixelFmt);
    Blend blend{SCE_GXM_COLOR_MASK_ALL, SCE_GXM_BLEND_FUNC_ADD, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO,
                SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ZERO};
    // Without alpha in the frame buffer nobody reads what is there. To leave it alone would cost a read of the target.
    if (!g_gxState.colorUpdate) {
        blend.mask = hasAlpha && g_gxState.alphaUpdate ? SCE_GXM_COLOR_MASK_A : SCE_GXM_COLOR_MASK_NONE;
    } else if (hasAlpha && !g_gxState.alphaUpdate && !state.keepsAlpha) {
        blend.mask = SCE_GXM_COLOR_MASK_R | SCE_GXM_COLOR_MASK_G | SCE_GXM_COLOR_MASK_B;
    }
    switch (g_gxState.blendMode) {
    case GX_BM_BLEND:
        blend.source = blend_factor(g_gxState.blendFacSrc, false, hasAlpha);
        blend.target = blend_factor(g_gxState.blendFacDst, true, hasAlpha);
        break;
    case GX_BM_SUBTRACT:
        blend.function = SCE_GXM_BLEND_FUNC_REVERSE_SUBTRACT;
        blend.target = SCE_GXM_BLEND_FACTOR_ONE;
        break;
    case GX_BM_LOGIC:
        if (g_gxState.blendOp == GX_LO_CLEAR) {
            blend.source = SCE_GXM_BLEND_FACTOR_ZERO;
        } else if (g_gxState.blendOp == GX_LO_NOOP) {
            blend.source = SCE_GXM_BLEND_FACTOR_ZERO;
            blend.target = SCE_GXM_BLEND_FACTOR_ONE;
        }
        break;
    default:
        break;
    }
    if (state.fragment->key.constantAlpha == 0) {
        blend.alphaSource = for_alpha(blend.source);
        blend.alphaTarget = for_alpha(blend.target);
    }
    return blend;
}

SceGxmFragmentProgram* find_fragment_program(const VertexShader& vertex, const Shader& fragment, const Blend& blend) {
    struct Key {
        const void *vertex, *fragment;
        uint64_t blend;
    };
    const Key key{&vertex, &fragment, blend.key()};
    const auto [it, isNew] = s_fragmentPrograms.try_emplace(XXH3_64bits(&key, sizeof key), nullptr);
    if (isNew) {
        SceGxmBlendInfo info{};
        info.colorMask = uint8_t(blend.mask);
        info.colorFunc = uint8_t(blend.function);
        info.alphaFunc = uint8_t(blend.function);
        info.colorSrc = uint8_t(blend.source);
        info.colorDst = uint8_t(blend.target);
        info.alphaSrc = uint8_t(blend.alphaSource);
        info.alphaDst = uint8_t(blend.alphaTarget);
        const bool plain = blend.mask == SCE_GXM_COLOR_MASK_ALL && blend.replaces();
        check(sceGxmShaderPatcherCreateFragmentProgram(patcher(), fragment.program.id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
                                                       SCE_GXM_MULTISAMPLE_NONE, plain ? nullptr : &info, vertex.program.program, &it->second),
              "fragment program");
    }
    return it->second;
}

// ---------------------------------------------------------------------------------------------
// The batch: draws that follow each other with the same state

struct Batch {
    // What the state of the context stands for
    bool visible = false, drawable = false, wide = false;
    uint32_t matrix = 0, scene = 0;
    const VertexShader* vertexShader = nullptr;
    const Shader* fragmentShader = nullptr;
    GXVtxFmt format = GX_MAX_VTXFMT;  // that the decoder is prepared for, or none
    CapturedDraw captured{};

    uint8_t* vertices = nullptr;
    uint32_t vertexCount = 0;
    std::vector<uint16_t> indices;
};
Batch s_batch;
DrawState s_state;
VertexDecoder s_decoder;

/** What the uniforms that the GPU has stand for. The values are those of `g_valueChanges` ago. */
struct UniformSource {
    const VertexSetup* vertex = nullptr;
    const FragmentSetup* fragment = nullptr;
    float alpha = 0;
    uint32_t scene = 0;
};
UniformSource s_uniforms;

std::array<SceGxmTexture, MaxUnits> s_boundTextures;
uint32_t s_boundTextureScene = 0;
DrawCounts s_counts;

bool is_wide(GXPrimitive primitive) {
    return primitive == GX_LINES || primitive == GX_LINESTRIP || primitive == GX_POINTS;
}

SceGxmDepthFunc depth_function() {
    static constexpr SceGxmDepthFunc Functions[] = {SCE_GXM_DEPTH_FUNC_NEVER,         SCE_GXM_DEPTH_FUNC_LESS,
                                                    SCE_GXM_DEPTH_FUNC_EQUAL,         SCE_GXM_DEPTH_FUNC_LESS_EQUAL,
                                                    SCE_GXM_DEPTH_FUNC_GREATER,       SCE_GXM_DEPTH_FUNC_NOT_EQUAL,
                                                    SCE_GXM_DEPTH_FUNC_GREATER_EQUAL, SCE_GXM_DEPTH_FUNC_ALWAYS};
    if (is_backdrop()) {
        return SCE_GXM_DEPTH_FUNC_LESS_EQUAL;
    }
    return g_gxState.depthCompare ? Functions[uint32_t(g_gxState.depthFunc) & 7] : SCE_GXM_DEPTH_FUNC_ALWAYS;
}

void draw_triangles(const uint16_t* indices, uint32_t count) {
    if constexpr (!DryRun) {
        const Working working(Work::Calls);
        check(sceGxmDraw(context(), SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices, count), "sceGxmDraw");
    }
}

void set_uniforms(const Shader& shader, bool fragment) {
    const Working working(Work::Uniforms);
    void* buffer = nullptr;
    if constexpr (DryRun) {
        static float s_dryBuffer[4096];
        buffer = s_dryBuffer;
    } else if (shader.hasBuffer) {
        const int reserved = fragment ? sceGxmReserveFragmentDefaultUniformBuffer(context(), &buffer) :
                                        sceGxmReserveVertexDefaultUniformBuffer(context(), &buffer);
        if (!check(reserved, "uniform buffer")) {
            buffer = nullptr;
        }
    }
    UniformScratch scratch;
    for (const BoundUniform& u : shader.uniforms) {
        if (u.floats == 0 && !capturing()) {
            continue;
        }
        const float* const values = uniform_values(u.use, s_state, scratch);
        if (capturing()) {
            capture_uniform(uniform_name(u.use), values, u.use.count);
        }
        if (buffer == nullptr || u.floats == 0) {
            continue;
        }
        if (u.plain) {
            copy_words(static_cast<float*>(buffer) + u.offset, values, u.floats * sizeof(float));
        } else {
            sceGxmSetUniformDataF(buffer, u.parameter, 0, u.floats, values);
        }
    }
}

/** Sets those that may have changed since the last draw. */
void set_uniforms(const VertexShader& vertex, const Shader& fragment) {
    const uint8_t changes = std::exchange(g_valueChanges, uint8_t(0));
    const bool sameScene = s_uniforms.scene == scene_number() && !capturing();
    if (!sameScene || s_uniforms.vertex != s_state.vertex || (changes & VertexValues) != 0) {
        set_uniforms(vertex, false);
    }
    if (!sameScene || s_uniforms.fragment != s_state.fragment || s_uniforms.alpha != s_state.alpha || (changes & FragmentValues) != 0) {
        set_uniforms(fragment, true);
    }
    s_uniforms = {s_state.vertex, s_state.fragment, s_state.alpha, scene_number()};
}

std::array<SceGxmTexture, MaxUnits> find_textures() {
    const Working working(Work::Textures);
    std::array<SceGxmTexture, MaxUnits> textures;
    const FragmentSetup& setup = *s_state.fragment;
    s_state.blackTexels = 0;
    for (uint32_t i = 0; i < setup.unitCount; i++) {
        const TextureUse use = find_texture(setup.unitMap[i], setup.alphaRead >> i & 1);
        textures[i] = use.texture;
        if (use.blackTexels) {
            s_state.blackTexels |= uint8_t(1u << i);
        }
    }
    return textures;
}

/** What the state of the game stands for. */
struct Found {
    std::array<SceGxmTexture, MaxUnits> textures;
    VertexShader* vertex;
    FragmentShader* fragment;
    Blend blend;
    SceGxmFragmentProgram* program;  // null if it is not there yet
};

/** Finds or makes what a draw with the current state needs. False if it shows nothing. */
bool find_all(bool wide, Found& found) {
    if (!wide && g_gxState.cullMode == GX_CULL_ALL) {
        return false;
    }
    update_alpha(s_state);
    s_state.fragment = &find_fragment_setup(s_state.keepsAlpha, needs_alpha_test());
    if (!s_state.fragment->writesColor && !(g_gxState.depthCompare && g_gxState.depthUpdate)) {
        return false;
    }
    s_state.viewSpace = wide;
    s_state.vertex = &find_vertex_setup(*s_state.fragment, wide);
    update_fragment_values(s_state);
    update_vertex_values(s_state);
    found.textures = find_textures();
    found.vertex = &find_vertex_shader(s_state);
    found.fragment = &find_fragment_shader(s_state);
    // What is missing in the picture is there soon. Not so in a texture that the game draws only once.
    const bool wait = aurora::gfx::is_offscreen();
    update_vertex_shader(*found.vertex, wait);
    update_shader(*found.fragment, wait);
    found.blend = current_blend(s_state);
    found.program = found.vertex->patched != nullptr && found.fragment->program ? find_fragment_program(*found.vertex, *found.fragment, found.blend) : nullptr;
    return true;
}

/** Brings the state of the game to the GPU. False if a draw with it shows nothing. */
bool set_up(bool wide) {
    Found found;
    if (!find_all(wide, found)) {
        return false;
    }
    auto& [textures, foundVertex, foundFragment, blend, program] = found;
    if (const uint32_t trial = world_trial(); trial != gpu_trial::Everything) {
        if ((trial == gpu_trial::NoBlending && !blend.replaces()) || (trial == gpu_trial::NoAlphaTest && needs_alpha_test())) {
            return false;
        }
        if (trial == gpu_trial::SmallTextures) {
            textures.fill(white_texture());
        }
    }
    VertexShader& vertex = *foundVertex;
    FragmentShader& fragment = *foundFragment;
    const bool writesDepth = g_gxState.depthCompare && g_gxState.depthUpdate;
    const uint32_t units = s_state.fragment->unitCount;
    if (vertex.state == ProgramState::Pending || fragment.state == ProgramState::Pending) {
        s_counts.skipped++;
    }
    s_batch.drawable = program != nullptr || DryRun;
    s_batch.vertexShader = &vertex;
    s_batch.fragmentShader = &fragment;
    if ((!s_batch.drawable && !capturing()) || !ensure_scene()) {
        return false;
    }
    apply_view();
    if ((blend.mask & SCE_GXM_COLOR_MASK_A) != 0 && !s_state.keepsAlpha) {
        alpha_written();
    }

    const SceGxmDepthFunc depth = depth_function();
    const SceGxmCullMode cull = wide || g_gxState.cullMode == GX_CULL_NONE ? SCE_GXM_CULL_NONE :
                                g_gxState.cullMode == GX_CULL_FRONT        ? SCE_GXM_CULL_CW :
                                                                             SCE_GXM_CULL_CCW;
    const auto whole = [](float value) { return int(value < 0 ? std::floor(value) : std::ceil(value)); };
    const bool backs = g_gxState.cullMode == GX_CULL_FRONT;
    const int factor = whole(backs ? g_gxState.backScale : g_gxState.frontScale);
    const int offset = whole(backs ? g_gxState.backOffset : g_gxState.frontOffset);
    if (s_batch.drawable) {
        const Working working(Work::Calls);
        if constexpr (!DryRun) {
            if (bind_vertex_program(vertex.patched)) {
                s_uniforms.vertex = nullptr;
            }
            if (bind_fragment_program(program)) {
                s_uniforms.fragment = nullptr;
            }
        }
        bind_depth(depth, writesDepth);
        bind_cull(cull);
        bind_depth_bias(factor, offset);
        const bool known = s_boundTextureScene == scene_number();
        for (uint32_t i = 0; i < units; i++) {
            if (!known || std::memcmp(&s_boundTextures[i], &textures[i], sizeof textures[i]) != 0) {
                check(sceGxmSetFragmentTexture(context(), i, &textures[i]), "sceGxmSetFragmentTexture");
                s_boundTextures[i] = textures[i];
            }
        }
        if (!known) {
            for (uint32_t i = units; i < MaxUnits; i++) {
                s_boundTextures[i] = {};
            }
            s_boundTextureScene = scene_number();
        }
    }
    if (capturing()) {
        capture_state();
        for (uint32_t i = 0; i < units; i++) {
            capture_texture(i, textures[i]);
        }
        for (uint32_t i = 0; i < vertex.layout.count; i++) {
            const VertexField& field = vertex.layout.fields[i];
            capture_attribute(AttributeNames[field.name], field.offset, field.components, field.format);
        }
        s_batch.captured = {&vertex.glsl, &fragment.glsl, uint32_t(cull), uint32_t(depth), writesDepth, blend.mask, uint32_t(blend.function),
                            uint32_t(blend.source), uint32_t(blend.target), factor, offset, nullptr, 0, vertex.layout.stride, nullptr, 0};
    }
    set_uniforms(vertex, fragment);
    s_counts.states++;
    return true;
}

/** Only the values of uniforms changed: does without the rest of set_up. False if that is not enough. */
bool update_uniforms() {
    if (!s_batch.visible || !s_batch.drawable || capturing()) {
        return false;
    }
    const auto variation = [] {
        return std::array{s_state.wideRegs, s_state.projective, s_state.lightGroups};
    };
    const auto before = variation();
    if ((g_valueChanges & FragmentValues) != 0) {
        update_fragment_values(s_state);
    }
    if ((g_valueChanges & VertexValues) != 0) {
        update_vertex_values(s_state);
    }
    if (variation() != before) {
        return false;
    }
    set_uniforms(*s_batch.vertexShader, *s_batch.fragmentShader);
    s_counts.updates++;
    return true;
}

/** Makes sure that the GPU has the current state. False if draws show nothing. */
bool bring_state(bool wide) {
    const uint32_t dirty = std::exchange(g_gxState.dirty, uint8_t(0));
    if ((dirty & ~DirtyUniform) != 0) {
        s_batch.format = GX_MAX_VTXFMT;  // the arrays may have changed
    }
    const bool sameContext = wide == s_batch.wide && scene_number() == s_batch.scene && in_scene() && !view_changed();
    const bool sameMatrix = g_gxState.currentPnMtx == s_batch.matrix;
    if (sameContext && sameMatrix && (dirty & ~DirtyImmediates) == 0) {
        return s_batch.visible;
    }
    const Working working(Work::States);
    flush_draws();
    s_batch.matrix = g_gxState.currentPnMtx;
    if (!sameContext || (dirty & (DirtyPipeline | DirtyTextures)) != 0 || !update_uniforms()) {
        s_batch.format = GX_MAX_VTXFMT;
        s_batch.visible = set_up(wide);
        s_batch.wide = wide;
        s_batch.scene = scene_number();
    }
    return s_batch.visible;
}

void prepare_decoder(GXVtxFmt format) {
    if (s_batch.format != format) {
        s_batch.format = format;
        s_decoder.prepare(format, s_state, s_batch.vertexShader->layout);
    }
}

/** Room for more vertices of the batch. Starts a new one with the same state if they cannot follow the others. */
uint8_t* add_vertices(uint32_t count) {
    const uint32_t stride = s_batch.vertexShader->layout.stride;
    if (s_batch.vertexCount + count > MaxVertices || s_batch.indices.size() > MaxIndices) {
        flush_draws();
    }
    uint8_t* const memory = allocate_frame_memory(count * stride, 4);
    if (memory == nullptr) {
        static uint32_t lastFrame = 0;
        if (lastFrame != frame_number()) {
            lastFrame = frame_number();
            Log.error("no memory for {} vertices", count);
        }
        return nullptr;
    }
    if (s_batch.vertices != nullptr && memory != s_batch.vertices + s_batch.vertexCount * stride) {
        flush_draws();
    }
    if (s_batch.vertices == nullptr) {
        s_batch.vertices = memory;
        if (s_batch.drawable) {
            sceGxmSetVertexStream(context(), 0, memory);
        }
    }
    return memory;
}

void add_indices(const DrawCall& call, uint32_t base) {
    std::vector<uint16_t>& out = s_batch.indices;
    const size_t start = out.size();
    if (call.indices != nullptr) {
        const uint32_t indices = call.indexCount / 3 * 3;
        out.resize(start + indices);
        uint16_t* const to = out.data() + start;
        std::memcpy(to, call.indices, indices * sizeof *to);
        for (uint32_t i = 0; i < indices; i++) {
            to[i] = uint16_t(to[i] + base);
        }
        return;
    }
    out.resize(start + triangle_indices(call.primitive, call.vertexCount));
    write_triangles(call.primitive, call.vertexCount, out.data() + start, [=](uint32_t i) { return uint16_t(base + i); });
}
// ---------------------------------------------------------------------------------------------
// Lines and points, as rectangles that face the screen

struct Point {
    float view[3];
    float x, y, w;  // on the screen, in pixels, and the divisor
};

Point project(const uint8_t* vertex) {
    float p[3];
    std::memcpy(p, vertex, sizeof p);
    const auto& m = g_gxState.pnMtx[g_gxState.currentPnMtx % MaxPnMtx].pos;
    const auto dot = [](const auto& row, const float* v) { return row[0] * v[0] + row[1] * v[1] + row[2] * v[2] + row[3]; };
    Point point;
    point.view[0] = dot(m.m0, p);
    point.view[1] = dot(m.m1, p);
    point.view[2] = dot(m.m2, p);
    const auto& projection = g_gxState.proj;
    point.w = dot(projection.m3, point.view);
    const float divisor = std::abs(point.w) < 1e-6f ? 1e-6f : point.w;
    point.x = dot(projection.m0, point.view) / divisor * 0.5f * g_gxState.renderViewport.width;
    point.y = dot(projection.m1, point.view) / divisor * 0.5f * g_gxState.renderViewport.height;
    return point;
}

/** The size of a pixel where the divisor is one. */
struct PixelSize {
    float x = 2 / std::max(g_gxState.renderViewport.width, 1.0f) / g_gxState.proj.m0[0];
    float y = 2 / std::max(g_gxState.renderViewport.height, 1.0f) / g_gxState.proj.m1[1];
};

/** A copy of a vertex, moved by some pixels. */
void write_corner(uint8_t* to, const uint8_t* vertex, uint32_t stride, const Point& point, const PixelSize& pixel, float x, float y) {
    const float position[3] = {point.view[0] + x * pixel.x * point.w, point.view[1] + y * pixel.y * point.w, point.view[2]};
    std::memcpy(to, position, sizeof position);
    for (uint32_t i = sizeof position; i < stride; i += 4) {  // a call of memcpy would take longer than the copy
        std::memcpy(to + i, vertex + i, 4);
    }
}

/** The step of the texture coordinates across a line or a point. */
float texture_step(GXTexOffset offset) {
    static constexpr float Steps[] = {0, 1.0f / 16, 1.0f / 8, 1.0f / 4, 1.0f / 2, 1};
    return uint32_t(offset) < std::size(Steps) ? Steps[offset] : 0;
}

void add_texture_step(uint8_t* vertex, const VertexLayout& layout, bool points, float s, float t) {
    for (uint32_t i = 0; i < layout.count; i++) {
        const VertexField& field = layout.fields[i];
        const uint32_t coord = uint32_t(field.name) - 6;
        if (coord >= MaxCoords) {
            continue;
        }
        const TexCoordScale& scale = g_gxState.texCoordScales[coord];
        if (points ? scale.pointOffset : scale.lineOffset) {
            float uv[2];
            std::memcpy(uv, vertex + field.offset, sizeof uv);
            uv[0] += s;
            uv[1] += t;
            std::memcpy(vertex + field.offset, uv, sizeof uv);
        }
    }
}

void draw_wide(const DrawCall& call) {
    static std::vector<uint8_t> decoded, corners;
    const VertexLayout& layout = s_batch.vertexShader->layout;
    const uint32_t stride = layout.stride;
    decoded.resize(call.vertexCount * stride);
    s_decoder.decode(call.vertices, call.vertexSize, call.vertexCount, decoded.data());

    const bool points = call.primitive == GX_POINTS;
    const uint32_t step = call.primitive == GX_LINES ? 2 : 1;
    const uint32_t shapes = points ? call.vertexCount : call.vertexCount < 2 ? 0 : call.primitive == GX_LINES ? call.vertexCount / 2 : call.vertexCount - 1;
    const auto& viewport = g_gxState.renderViewport;
    const auto& logical = g_gxState.logicalViewport;
    const float scale = std::min(viewport.width / std::max(logical.width, 1.0f), viewport.height / std::max(logical.height, 1.0f));
    const float half = float(points ? g_gxState.pointSize : g_gxState.lineWidth) / 6 * scale / 2;
    const float across = texture_step(points ? g_gxState.pointTexOffset : g_gxState.lineTexOffset);
    if (shapes == 0) {
        return;
    }
    corners.resize(shapes * 4 * stride);
    const PixelSize pixel;
    for (uint32_t i = 0; i < shapes; i++) {
        const uint8_t* const a = decoded.data() + i * step * stride;
        uint8_t* const to = corners.data() + i * 4 * stride;
        const Point from = project(a);
        if (points) {
            for (uint32_t c = 0; c < 4; c++) {
                const bool right = c & 1, low = c >= 2;
                write_corner(to + c * stride, a, stride, from, pixel, right ? half : -half, low ? half : -half);
                add_texture_step(to + c * stride, layout, true, right ? across : 0, low ? across : 0);
            }
            continue;
        }
        const uint8_t* const b = a + stride;
        const Point end = project(b);
        float x = end.x - from.x, y = end.y - from.y;
        const float length = std::sqrt(x * x + y * y);
        x = length > 1e-5f ? x / length : 1;
        y = length > 1e-5f ? y / length : 0;
        for (uint32_t c = 0; c < 4; c++) {
            const float side = c & 1 ? half : -half;
            write_corner(to + c * stride, c < 2 ? a : b, stride, c < 2 ? from : end, pixel, -y * side, x * side);
            add_texture_step(to + c * stride, layout, false, 0, c & 1 ? across : 0);
        }
    }
    uint8_t* const memory = add_vertices(shapes * 4);
    if (memory == nullptr) {
        return;
    }
    std::memcpy(memory, corners.data(), corners.size());
    for (uint32_t i = 0; i < shapes; i++) {
        for (const uint32_t c : {0, 1, 2, 2, 1, 3}) {
            s_batch.indices.push_back(uint16_t(s_batch.vertexCount + i * 4 + c));
        }
    }
    s_batch.vertexCount += shapes * 4;
}

// ---------------------------------------------------------------------------------------------
// Making things ready

/** The state from before `start_preparing`. */
struct Before {
    aurora::gx::GXState state;
    std::array<uint32_t, 16> colors;
};
std::unique_ptr<Before> s_before;

void prepare_shape(Shape& shape, const ShapeList& list) {
    Found found;
    if (shape.indexCount == 0 || !find_all(false, found)) {
        return;
    }
    const Working working(Work::Meshes);
    s_counts.prepared += find_mesh(shape, list, s_state, found.vertex->layout, false).isNew;
}

/** Position and matrix, and neither light nor textures. */
bool has_only_places(const VertexLayout& layout) {
    constexpr uint8_t Position = 0, Matrices = 14;  // the names of the fields, see AttributeNames
    return std::all_of(layout.fields.begin(), layout.fields.begin() + layout.count,
                       [](const VertexField& field) { return field.name == Position || field.name == Matrices; });
}

}  // namespace

void start_preparing() noexcept {
    flush_draws();
    s_before = std::make_unique<Before>(g_gxState, g_knownColors);
}

void end_preparing_draws() noexcept {
    g_gxState = std::move(s_before->state);
    g_knownColors = s_before->colors;
    s_before = nullptr;
    // As if everything had changed
    g_gxState.dirty = 0xFF;
    g_valueChanges = VertexValues | FragmentValues;
    g_vertexChanges++;
    forget_recent_textures();
    s_batch.scene = 0;
    s_batch.visible = false;
    s_batch.format = GX_MAX_VTXFMT;
    s_uniforms = {};
}

void draw(const DrawCall& call) noexcept {
    if (call.vertexCount == 0 || call.vertexCount > MaxVertices || s_before != nullptr) {
        return;
    }
    s_counts.draws++;
    const bool wide = is_wide(call.primitive);
    if (!bring_state(wide)) {
        return;
    }
    const Working working(Work::Vertices);
    prepare_decoder(call.format);
    s_counts.vertices += call.vertexCount;
    if (wide) {
        draw_wide(call);
    } else if (uint8_t* const memory = add_vertices(call.vertexCount)) {
        s_decoder.decode(call.vertices, call.vertexSize, call.vertexCount, memory);
        add_indices(call, s_batch.vertexCount);
        s_batch.vertexCount += call.vertexCount;
    }
}

bool draw_shape(const ShapeList& list) noexcept {
    Shape* const shape = find_shape(list);
    if (shape == nullptr) {
        return false;
    }
    if (s_before != nullptr) {
        prepare_shape(*shape, list);
        return true;
    }
    s_counts.draws++;
    if (shape->indexCount == 0 || !bring_state(false)) {
        return true;
    }
    const Working working(Work::Meshes);
    const VertexLayout& layout = s_batch.vertexShader->layout;
    // The shadow of a character that has just appeared may come a few pictures late.
    const bool isShadow = aurora::gfx::is_offscreen() && has_only_places(layout);
    const auto [mesh, isNew, comesLater] = find_mesh(*shape, list, s_state, layout, isShadow);
    s_counts.newMeshes += isNew;
    if (mesh == nullptr) {
        return comesLater;
    }
    flush_draws();
    if (s_batch.drawable) {
        sceGxmSetVertexStream(context(), 0, mesh->vertices);
        draw_triangles(mesh->indices, mesh->indexCount);
    }
    if (capturing()) {
        CapturedDraw& captured = s_batch.captured;
        captured.vertices = mesh->vertices;
        captured.vertexBytes = mesh->vertexCount * captured.stride;
        captured.indices = mesh->indices;
        captured.indexCount = mesh->indexCount;
        capture_draw(captured);
    }
    s_counts.meshes++;
    s_counts.meshIndices += mesh->indexCount;
    return true;
}

void draw_leaves(const LeafCall& call) noexcept {
    s_counts.draws++;
    if (call.count == 0 || !bring_state(false)) {
        return;
    }
    const Working working(Work::Vertices);
    static LeafMold s_mold;
    const VertexLayout& layout = s_batch.vertexShader->layout;
    prepare_decoder(GX_VTXFMT1);
    s_mold.prepare(call, s_decoder, layout, vertex_size(GX_VTXFMT1));
    const uint32_t vertices = s_mold.vertices(), indices = uint32_t(s_mold.indices().size());
    if (vertices == 0) {
        return;
    }
    constexpr uint32_t Piece = 16384;  // vertices that need memory without a gap
    const uint32_t most = Piece / vertices;
    for (uint32_t first = 0; first < call.count; first += most) {
        const uint32_t count = std::min(most, call.count - first);
        uint8_t* const memory = add_vertices(count * vertices);
        if (memory == nullptr) {
            return;
        }
        s_mold.write(call, first, count, memory);
        std::vector<uint16_t>& out = s_batch.indices;
        const size_t start = out.size();
        out.resize(start + count * indices);
        uint16_t* to = out.data() + start;
        for (uint32_t leaf = 0; leaf < count; leaf++) {
            const uint32_t base = s_batch.vertexCount + leaf * vertices;
            for (const uint16_t index : s_mold.indices()) {
                *to++ = uint16_t(base + index);
            }
        }
        s_batch.vertexCount += count * vertices;
        s_counts.vertices += count * vertices;
    }
}

void draw_particles(const ParticleCall& call) noexcept {
    s_counts.draws++;
    if (call.count == 0 || !bring_state(false)) {
        return;
    }
    const Working working(Work::Vertices);
    constexpr uint32_t Piece = 16384;  // vertices that need memory without a gap
    const uint32_t most = Piece / call.cornerCount;
    for (uint32_t first = 0; first < call.count; first += most) {
        const uint32_t count = std::min(most, call.count - first), vertices = count * call.cornerCount;
        uint8_t* const memory = add_vertices(vertices);
        if (memory == nullptr) {
            return;
        }
        write_particles(call, s_batch.vertexShader->layout, first, count, memory);
        std::vector<uint16_t>& out = s_batch.indices;
        const size_t start = out.size();
        out.resize(start + triangle_indices(GX_QUADS, vertices));
        write_triangles(GX_QUADS, vertices, out.data() + start, [base = s_batch.vertexCount](uint32_t i) { return uint16_t(base + i); });
        s_batch.vertexCount += vertices;
        s_counts.vertices += vertices;
    }
}

void flush_draws() noexcept {
    const uint32_t count = uint32_t(s_batch.indices.size());
    if (count != 0) {
        auto* const indices = reinterpret_cast<uint16_t*>(allocate_frame_memory(count * sizeof(uint16_t), 4));
        if (indices != nullptr) {
            std::memcpy(indices, s_batch.indices.data(), count * sizeof(uint16_t));
            if (s_batch.drawable) {
                draw_triangles(indices, count);
            }
            if (capturing()) {
                CapturedDraw& captured = s_batch.captured;
                captured.vertices = s_batch.vertices;
                captured.vertexBytes = s_batch.vertexCount * captured.stride;
                captured.indices = indices;
                captured.indexCount = count;
                capture_draw(captured);
            }
            s_counts.batches++;
        }
        s_batch.indices.clear();
    }
    s_batch.vertices = nullptr;
    s_batch.vertexCount = 0;
}

DrawCounts take_draw_counts() noexcept {
    return std::exchange(s_counts, {});
}

}  // namespace vita::gx
