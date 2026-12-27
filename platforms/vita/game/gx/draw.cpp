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
#include "device.hpp"
#include "draw_state.hpp"
#include "gpu_memory.hpp"
#include "gx/gx.hpp"
#include "internal.hpp"
#include "shader_cache.hpp"
#include "texture_cache.hpp"
#include "vertex_decode.hpp"

namespace vita::gx {
namespace {

using namespace aurora::gx;

constexpr aurora::Module Log{"draw"};
constexpr uint32_t MaxVertices = 65536;  // of one batch, for indices of 16 bits
constexpr uint32_t MaxIndices = 196608;

// ---------------------------------------------------------------------------------------------
// Programs

struct BoundUniform {
    UniformUse use;
    const SceGxmProgramParameter* parameter;  // null if the compiler found no use for it
    uint32_t offset;                          // in the default uniform buffer, in floats
    uint32_t floats;                          // the compiler can keep less than the text asks for
    bool plain;                               // the floats lie in the buffer as they are
};

struct Shader {
    Program program;
    std::vector<BoundUniform> uniforms;
    bool hasBuffer = false;
    std::string glsl;  // for a capture
};

struct VertexShader : Shader {
    VertexLayout layout;
    SceGxmVertexProgram* patched = nullptr;
};

std::unordered_map<uint64_t, VertexShader> s_vertexShaders;             // by the hash of the key
std::unordered_map<uint64_t, Shader> s_fragmentShaders;                 // by the hash of the key
std::unordered_map<uint64_t, SceGxmFragmentProgram*> s_fragmentPrograms;  // by both shaders and the blending

void load_shader(Shader& shader, ShaderText&& text, bool fragment) {
    shader.program = load_program(hash_text(text.cg), fragment, text.cg);
    if constexpr (CaptureBuild) {
        capture_program(hash_text(text.cg), fragment, text.cg);
        shader.glsl = std::move(text.glsl);
    }
    for (const UniformUse& use : text.uniforms) {
        BoundUniform bound{use, nullptr, 0, 0, false};
        if (shader.program) {
            bound.parameter = sceGxmProgramFindParameterByName(shader.program.program, uniform_name(use).c_str());
        }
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
        shader.uniforms.push_back(bound);
    }
    shader.hasBuffer = shader.program && sceGxmProgramGetDefaultUniformBufferSize(shader.program.program) > 0;
}

VertexShader& find_vertex_shader(const VertexKey& key) {
    static VertexKey lastKey;
    static VertexShader* last = nullptr;
    if (last != nullptr && std::memcmp(&lastKey, &key, sizeof key) == 0) {
        return *last;
    }
    const auto [it, isNew] = s_vertexShaders.try_emplace(XXH3_64bits(&key, sizeof key));
    VertexShader& shader = it->second;
    lastKey = key;
    last = &shader;
    if (!isNew) {
        return shader;
    }
    load_shader(shader, write_vertex_shader(key), false);
    shader.layout = vertex_layout(key);
    if (shader.program) {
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
    return shader;
}

Shader& find_fragment_shader(const FragmentKey& key) {
    static FragmentKey lastKey;
    static Shader* last = nullptr;
    const uint32_t size = key.size();
    if (last != nullptr && lastKey.stages == key.stages && std::memcmp(&lastKey, &key, size) == 0) {
        return *last;
    }
    const auto [it, isNew] = s_fragmentShaders.try_emplace(XXH3_64bits(&key, size));
    std::memcpy(&lastKey, &key, size);
    last = &it->second;
    if (isNew) {
        load_shader(it->second, write_fragment_shader(key), true);
    }
    return it->second;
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
    } else if (hasAlpha && !g_gxState.alphaUpdate) {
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
    if (state.fragment.constantAlpha == 0) {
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
    GXVtxFmt format = GX_MAX_VTXFMT;
    uint32_t matrix = 0, scene = 0;
    const VertexShader* vertexShader = nullptr;
    CapturedDraw captured{};

    uint8_t* vertices = nullptr;
    uint32_t vertexCount = 0;
    std::vector<uint16_t> indices;
};
Batch s_batch;
DrawState s_state;
VertexDecoder s_decoder;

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
    return g_gxState.depthCompare ? Functions[uint32_t(g_gxState.depthFunc) & 7] : SCE_GXM_DEPTH_FUNC_ALWAYS;
}

void set_uniforms(const Shader& shader, bool fragment) {
    void* buffer = nullptr;
    if (shader.hasBuffer) {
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
            std::memcpy(static_cast<float*>(buffer) + u.offset, values, u.floats * sizeof(float));
        } else {
            sceGxmSetUniformDataF(buffer, u.parameter, 0, u.floats, values);
        }
    }
}

/** Brings the state of the game to the GPU. False if a draw with it shows nothing. */
bool set_up(GXVtxFmt format, bool wide) {
    const bool writesDepth = g_gxState.depthCompare && g_gxState.depthUpdate;
    if (!wide && g_gxState.cullMode == GX_CULL_ALL) {
        return false;
    }
    build_fragment_state(s_state);
    if (!s_state.writesColor && !writesDepth) {
        return false;
    }
    std::array<SceGxmTexture, MaxUnits> textures;
    for (uint32_t i = 0; i < s_state.unitCount; i++) {
        const TextureUse use = find_texture(s_state.unitMap[i], s_state.alphaRead >> i & 1);
        textures[i] = use.texture;
        if (use.blackTexels) {
            s_state.fragment.blackTexels |= uint8_t(1u << i);
        }
    }
    s_state.viewSpace = wide;
    build_vertex_state(s_state);

    const VertexShader& vertex = find_vertex_shader(s_state.vertex);
    const Shader& fragment = find_fragment_shader(s_state.fragment);
    const Blend blend = current_blend(s_state);
    SceGxmFragmentProgram* const program = vertex.patched != nullptr && fragment.program ? find_fragment_program(vertex, fragment, blend) : nullptr;
    s_batch.drawable = program != nullptr;
    s_batch.vertexShader = &vertex;
    if ((!s_batch.drawable && !capturing()) || !ensure_scene()) {
        return false;
    }
    apply_view();

    const SceGxmDepthFunc depth = depth_function();
    const SceGxmCullMode cull = wide || g_gxState.cullMode == GX_CULL_NONE ? SCE_GXM_CULL_NONE :
                                g_gxState.cullMode == GX_CULL_FRONT        ? SCE_GXM_CULL_CW :
                                                                             SCE_GXM_CULL_CCW;
    const auto whole = [](float value) { return int(value < 0 ? std::floor(value) : std::ceil(value)); };
    const bool backs = g_gxState.cullMode == GX_CULL_FRONT;
    const int factor = whole(backs ? g_gxState.backScale : g_gxState.frontScale);
    const int units = whole(backs ? g_gxState.backOffset : g_gxState.frontOffset);
    if (s_batch.drawable) {
        bind_vertex_program(vertex.patched);
        bind_fragment_program(program);
        bind_depth(depth, writesDepth);
        bind_cull(cull);
        bind_depth_bias(factor, units);
        const bool known = s_boundTextureScene == scene_number();
        for (uint32_t i = 0; i < s_state.unitCount; i++) {
            if (!known || std::memcmp(&s_boundTextures[i], &textures[i], sizeof textures[i]) != 0) {
                check(sceGxmSetFragmentTexture(context(), i, &textures[i]), "sceGxmSetFragmentTexture");
                s_boundTextures[i] = textures[i];
            }
        }
        if (!known) {
            for (uint32_t i = s_state.unitCount; i < MaxUnits; i++) {
                s_boundTextures[i] = {};
            }
            s_boundTextureScene = scene_number();
        }
    }
    if (capturing()) {
        capture_state();
        for (uint32_t i = 0; i < s_state.unitCount; i++) {
            capture_texture(i, textures[i]);
        }
        for (uint32_t i = 0; i < vertex.layout.count; i++) {
            const VertexField& field = vertex.layout.fields[i];
            capture_attribute(AttributeNames[field.name], field.offset, field.components, field.format);
        }
        s_batch.captured = {&vertex.glsl, &fragment.glsl, uint32_t(cull), uint32_t(depth), writesDepth, blend.mask, uint32_t(blend.function),
                            uint32_t(blend.source), uint32_t(blend.target), factor, units, nullptr, 0, vertex.layout.stride, nullptr, 0};
    }
    set_uniforms(vertex, false);
    set_uniforms(fragment, true);
    s_decoder.prepare(format, s_state, vertex.layout);
    s_counts.states++;
    return true;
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
    const uint32_t count = call.vertexCount;
    const auto fill = [&](uint32_t total, auto&& write) {
        out.resize(start + total);
        write(out.data() + start);
    };
    if (call.indices != nullptr) {
        fill(call.indexCount / 3 * 3, [&](uint16_t* to) {
            std::memcpy(to, call.indices, call.indexCount / 3 * 3 * sizeof *to);
            for (uint32_t i = 0; i < call.indexCount / 3 * 3; i++) {
                to[i] = uint16_t(to[i] + base);
            }
        });
        return;
    }
    switch (call.primitive) {
    case GX_TRIANGLES:
        fill(count / 3 * 3, [&](uint16_t* to) {
            for (uint32_t i = 0; i < count / 3 * 3; i++) {
                to[i] = uint16_t(base + i);
            }
        });
        break;
    case GX_TRIANGLESTRIP:
        fill(count < 3 ? 0 : (count - 2) * 3, [&](uint16_t* to) {
            for (uint32_t i = 2; i < count; i++, to += 3) {
                const uint32_t odd = i & 1;
                to[0] = uint16_t(base + i - 2 + odd);
                to[1] = uint16_t(base + i - 1 - odd);
                to[2] = uint16_t(base + i);
            }
        });
        break;
    case GX_TRIANGLEFAN:
        fill(count < 3 ? 0 : (count - 2) * 3, [&](uint16_t* to) {
            for (uint32_t i = 2; i < count; i++, to += 3) {
                to[0] = uint16_t(base);
                to[1] = uint16_t(base + i - 1);
                to[2] = uint16_t(base + i);
            }
        });
        break;
    default:  // GX_QUADS
        fill(count / 4 * 6, [&](uint16_t* to) {
            for (uint32_t i = 0; i + 3 < count; i += 4, to += 6) {
                const uint32_t corners[6] = {0, 1, 2, 2, 3, 0};
                for (int c = 0; c < 6; c++) {
                    to[c] = uint16_t(base + i + corners[c]);
                }
            }
        });
        break;
    }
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

/** A copy of a vertex, moved by some pixels. */
void write_corner(uint8_t* to, const uint8_t* vertex, uint32_t stride, const Point& point, float x, float y) {
    std::memcpy(to, vertex, stride);
    const float perX = 2 / std::max(g_gxState.renderViewport.width, 1.0f) * point.w / g_gxState.proj.m0[0];
    const float perY = 2 / std::max(g_gxState.renderViewport.height, 1.0f) * point.w / g_gxState.proj.m1[1];
    const float position[3] = {point.view[0] + x * perX, point.view[1] + y * perY, point.view[2]};
    std::memcpy(to, position, sizeof position);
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
    for (uint32_t i = 0; i < shapes; i++) {
        const uint8_t* const a = decoded.data() + i * step * stride;
        uint8_t* const to = corners.data() + i * 4 * stride;
        const Point from = project(a);
        if (points) {
            for (uint32_t c = 0; c < 4; c++) {
                const bool right = c & 1, low = c >= 2;
                write_corner(to + c * stride, a, stride, from, right ? half : -half, low ? half : -half);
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
            write_corner(to + c * stride, c < 2 ? a : b, stride, c < 2 ? from : end, -y * side, x * side);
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

}  // namespace

void draw(const DrawCall& call) noexcept {
    if (call.vertexCount == 0 || call.vertexCount > MaxVertices) {
        return;
    }
    const uint64_t start = sceKernelGetProcessTimeWide();
    if (s_counts.draws++ == 0) {
        s_counts.firstDraw = start;
    }
    const bool wide = is_wide(call.primitive);
    const bool same = g_gxState.dirty == 0 && call.format == s_batch.format && wide == s_batch.wide &&
                      g_gxState.currentPnMtx == s_batch.matrix && scene_number() == s_batch.scene && in_scene() && !view_changed();
    if (!same) {
        flush_draws();
        s_batch.visible = set_up(call.format, wide);
        s_batch.format = call.format;
        s_batch.wide = wide;
        s_batch.matrix = g_gxState.currentPnMtx;
        s_batch.scene = scene_number();
        g_gxState.dirty = 0;
    }
    const uint64_t ready = sceKernelGetProcessTimeWide();
    s_counts.stateTime += uint32_t(ready - start);
    if (!s_batch.visible) {
        return;
    }
    s_counts.vertices += call.vertexCount;
    if (wide) {
        draw_wide(call);
    } else if (uint8_t* const memory = add_vertices(call.vertexCount)) {
        s_decoder.decode(call.vertices, call.vertexSize, call.vertexCount, memory);
        add_indices(call, s_batch.vertexCount);
        s_batch.vertexCount += call.vertexCount;
    }
    s_counts.vertexTime += uint32_t(sceKernelGetProcessTimeWide() - ready);
}

void flush_draws() noexcept {
    const uint32_t count = uint32_t(s_batch.indices.size());
    if (count != 0) {
        auto* const indices = reinterpret_cast<uint16_t*>(allocate_frame_memory(count * sizeof(uint16_t), 4));
        if (indices != nullptr) {
            std::memcpy(indices, s_batch.indices.data(), count * sizeof(uint16_t));
            if (s_batch.drawable) {
                check(sceGxmDraw(context(), SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices, count), "sceGxmDraw");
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
