#include "scene.hpp"

#include <psp2/io/fcntl.h>
#include <psp2/kernel/cpu.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "log.hpp"

namespace viewer {

using namespace dusk::vita;

namespace {

constexpr uint32_t ConstantBytes = 512 * 1024;
constexpr uint32_t NoLodBias = 31;

constexpr SceGxmDepthFunc DepthFunctions[] = {
    SCE_GXM_DEPTH_FUNC_NEVER, SCE_GXM_DEPTH_FUNC_LESS, SCE_GXM_DEPTH_FUNC_EQUAL, SCE_GXM_DEPTH_FUNC_LESS_EQUAL,
    SCE_GXM_DEPTH_FUNC_GREATER, SCE_GXM_DEPTH_FUNC_NOT_EQUAL, SCE_GXM_DEPTH_FUNC_GREATER_EQUAL, SCE_GXM_DEPTH_FUNC_ALWAYS};

// GXCullMode: 1 culls front faces, which are clockwise, 2 culls back faces.
constexpr SceGxmCullMode CullModes[] = {SCE_GXM_CULL_NONE, SCE_GXM_CULL_CW, SCE_GXM_CULL_CCW, SCE_GXM_CULL_NONE};

/** GXBlendFactor. 2 and 3 are the other side's colour: the destination as a source factor. */
SceGxmBlendFactor blendFactor(uint8_t factor, bool isSource) {
    switch (factor) {
    case 0:
        return SCE_GXM_BLEND_FACTOR_ZERO;
    case 1:
        return SCE_GXM_BLEND_FACTOR_ONE;
    case 2:
        return isSource ? SCE_GXM_BLEND_FACTOR_DST_COLOR : SCE_GXM_BLEND_FACTOR_SRC_COLOR;
    case 3:
        return isSource ? SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_COLOR : SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 4:
        return SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
    case 5:
        return SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 6:
        return SCE_GXM_BLEND_FACTOR_DST_ALPHA;
    default:
        return SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    }
}

SceGxmTextureFormat textureFormat(uint8_t format) {
    switch (format) {
    case PackFormatUBC1:
        return SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR;
    case PackFormatP4:
        return SCE_GXM_TEXTURE_FORMAT_P4_ABGR;
    case PackFormatP8:
        return SCE_GXM_TEXTURE_FORMAT_P8_ABGR;
    case PackFormatU8:
        return SCE_GXM_TEXTURE_FORMAT_U8_RRRR;
    case PackFormatU8U8:
        return SCE_GXM_TEXTURE_FORMAT_U8U8_GRRR;
    case PackFormatU5U6U5:
        return SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB;
    case PackFormatU1U5U5U5:
        return SCE_GXM_TEXTURE_FORMAT_U1U5U5U5_ARGB;
    default:
        return SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
    }
}

constexpr const char* AttributeNames[] = {"position", "normal", "color", "uv0", "uv1"};
constexpr uint8_t AttributeFormats[] = {SCE_GXM_ATTRIBUTE_FORMAT_F32, SCE_GXM_ATTRIBUTE_FORMAT_S16,
                                        SCE_GXM_ATTRIBUTE_FORMAT_S8N, SCE_GXM_ATTRIBUTE_FORMAT_U8N};

void setConstant(const SceGxmProgram* program, std::vector<uint32_t>& buffer, const char* name, const float* data,
                 uint32_t count) {
    const SceGxmProgramParameter* p = sceGxmProgramFindParameterByName(program, name);
    if (p != nullptr && !buffer.empty()) {
        // The compiler may have kept only the first entries of an array.
        const uint32_t size = sceGxmProgramParameterGetArraySize(p) * sceGxmProgramParameterGetComponentCount(p);
        check(sceGxmSetUniformDataF(buffer.data(), p, 0, std::min(count, size), data), name);
    }
}

}  // namespace

template <class T>
std::vector<T> Scene::readList(int file, PackSection section) const {
    std::vector<T> list(mHeader.sections[section].size / sizeof(T));
    readInto(file, section, reinterpret_cast<uint8_t*>(list.data()));
    return list;
}

bool Scene::readInto(int file, PackSection section, uint8_t* target) const {
    const PackRange range = mHeader.sections[section];
    sceIoLseek(file, range.offset, SCE_SEEK_SET);
    // In parts: one large read into uncached memory can fail.
    constexpr uint32_t Part = 1024 * 1024;
    for (uint32_t done = 0; done < range.size;) {
        const int got = sceIoRead(file, target + done, std::min(Part, range.size - done));
        if (got <= 0) {
            return check(got < 0 ? got : -1, "reading the scene pack");
        }
        done += uint32_t(got);
    }
    return true;
}

Scene::~Scene() {
    if (mDevice == nullptr) {
        return;
    }
    mDevice->finish();
    for (auto& pipelines : mPipelines) {
        for (Pipeline& p : pipelines) {
            for (SceGxmFragmentProgram* fragment : p.fragment) {
                if (fragment != nullptr) {
                    sceGxmShaderPatcherReleaseFragmentProgram(mDevice->patcher(), fragment);
                }
            }
            if (p.vertex != nullptr) {
                sceGxmShaderPatcherReleaseVertexProgram(mDevice->patcher(), p.vertex);
            }
        }
    }
    for (Program& p : mPrograms) {
        if (p.id != nullptr) {
            sceGxmShaderPatcherUnregisterProgram(mDevice->patcher(), p.id);
        }
    }
    for (GpuMemory* memory : {&mTextureMemory, &mCompatMemory, &mGeometry, &mConstants}) {
        release(*memory);
    }
}

bool Scene::load(Device& device, ShaderCache& cache, const char* path, void (*progress)(const char*)) {
    mDevice = &device;
    const SceUID file = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (!check(file, path)) {
        return false;
    }
    bool good = sceIoRead(file, &mHeader, sizeof mHeader) == int(sizeof mHeader) && mHeader.magic == PackMagic;
    if (!good || mHeader.version != PackVersion) {
        log("ERROR %s: %s", path, good ? "made by another version of scenepack" : "not a scene pack");
        sceIoClose(file);
        return false;
    }
    mTextures = readList<PackTexture>(file, PackSectionTextures);
    mShaders = readList<PackShader>(file, PackSectionShaders);
    mMaterials = readList<PackMaterial>(file, PackSectionMaterials);
    mLayouts = readList<PackLayout>(file, PackSectionLayouts);
    mMeshes = readList<PackMesh>(file, PackSectionMeshes);
    mClusters = readList<PackCluster>(file, PackSectionClusters);
    mCameras = readList<PackCamera>(file, PackSectionCameras);
    mText = readList<char>(file, PackSectionText);
    good = readInto(file, PackSectionEnvironment, reinterpret_cast<uint8_t*>(&mEnvironment)) &&
           allocate(mTextureMemory, "textures", Placement::VideoMemory, mHeader.sections[PackSectionTextureData].size) &&
           allocate(mCompatMemory, "rgba8 textures", Placement::VideoMemory, mHeader.sections[PackSectionCompatData].size) &&
           allocate(mGeometry, "geometry", Placement::MainMemory, mHeader.sections[PackSectionGeometry].size) &&
           allocate(mConstants, "constants", Placement::MainMemory, ConstantBytes) &&
           readInto(file, PackSectionTextureData, mTextureMemory.base) &&
           readInto(file, PackSectionCompatData, mCompatMemory.base) &&
           readInto(file, PackSectionGeometry, mGeometry.base);
    sceIoClose(file);
    if (!good || !createTextures()) {
        return false;
    }

    mPrograms.resize(mShaders.size());
    uint32_t missing = 0;
    for (uint32_t i = 0; i < mShaders.size(); i++) {
        char line[128];
        std::snprintf(line, sizeof line, "%s: shader %u of %u", mHeader.stage, unsigned(i + 1), unsigned(mShaders.size()));
        progress(line);
        missing += !createProgram(device, cache, i);
        if (cache.compiler() == CompilerState::Missing) {
            return false;
        }
    }
    for (int native = 0; native < 2; native++) {
        mPipelines[native].resize(mMeshes.size());
        for (size_t i = 0; i < mMeshes.size(); i++) {
            missing += !createPipeline(device, mMeshes[i], native != 0, mPipelines[native][i]);
        }
    }
    log("%s room %d: %u meshes, %u programs, %u problems, constants %u bytes", mHeader.stage, int(mHeader.room),
        unsigned(mMeshes.size()), unsigned(mShaders.size()), unsigned(missing), unsigned(mConstantsUsed));
    return true;
}

void Scene::applySampler(SceGxmTexture& texture, const PackSampler& sampler, uint32_t mips) const {
    const auto wrap = [](uint8_t mode) {
        return mode == 1 ? SCE_GXM_TEXTURE_ADDR_REPEAT : mode == 2 ? SCE_GXM_TEXTURE_ADDR_MIRROR : SCE_GXM_TEXTURE_ADDR_CLAMP;
    };
    // GXTexFilter: odd values are linear inside a level, 2 to 5 use mip levels, 4 and 5 blend them.
    const auto inside = [](uint8_t filter) { return filter % 2 != 0 ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT; };
    // The setters refuse to mirror a linear texture, but the GPU does it.
    texture.generic.uaddr_mode = wrap(sampler.wrapS);
    texture.generic.vaddr_mode = wrap(sampler.wrapT);
    sceGxmTextureSetMinFilter(&texture, inside(sampler.minFilter));
    sceGxmTextureSetMagFilter(&texture, inside(sampler.magFilter));
    sceGxmTextureSetMipmapCount(&texture, sampler.minFilter >= 2 ? mips : 1);
    sceGxmTextureSetMipFilter(&texture, sampler.minFilter >= 4 && mips > 1 ? SCE_GXM_TEXTURE_MIP_FILTER_ENABLED :
                                                                            SCE_GXM_TEXTURE_MIP_FILTER_DISABLED);
    const int bias = int(NoLodBias) + int(sampler.lodBias * 8);
    sceGxmTextureSetLodBias(&texture, uint32_t(std::clamp(bias, 0, 63)));
}

bool Scene::createTextures() {
    bool good = true;
    for (int native = 0; native < 2; native++) {
        auto& units = mUnits[native];
        units.resize(mMaterials.size() * PackMaxTextures);
        for (size_t i = 0; i < mMaterials.size(); i++) {
            const PackMaterial& m = mMaterials[i];
            for (uint32_t s = 0; s < m.samplerCount; s++) {
                const PackTexture& t = mTextures.at(m.samplers[s].texture);
                SceGxmTexture& unit = units[i * PackMaxTextures + s];
                if (native != 0) {
                    good &= check(sceGxmTextureInitSwizzled(&unit, mTextureMemory.base + t.data, textureFormat(t.format),
                                                            t.width, t.height, t.mips),
                                  "sceGxmTextureInitSwizzled");
                    if (t.palette != PackNone) {
                        good &= check(sceGxmTextureSetPalette(&unit, mTextureMemory.base + t.palette), "sceGxmTextureSetPalette");
                    }
                } else if (t.compatData != PackNone) {
                    good &= check(sceGxmTextureInitLinear(&unit, mCompatMemory.base + t.compatData,
                                                          SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, t.width, t.height, t.mips),
                                  "sceGxmTextureInitLinear");
                }
                applySampler(unit, m.samplers[s], t.mips);
            }
        }
    }
    return good;
}

bool Scene::createProgram(Device& device, ShaderCache& cache, uint32_t index) {
    const PackShader& s = mShaders[index];
    const uint64_t hash = uint64_t(s.hashHigh) << 32 | s.hashLow;
    Program& p = mPrograms[index];
    p.program = cache.get(hash, s.stage == PackStageFragment, {&mText.at(s.source), s.sourceSize});
    return p.program != nullptr &&
           check(sceGxmShaderPatcherRegisterProgram(device.patcher(), p.program, &p.id), "sceGxmShaderPatcherRegisterProgram");
}

const void* Scene::storeConstants(const std::vector<uint32_t>& data) {
    const uint32_t bytes = (uint32_t(data.size()) * 4 + 15) & ~15u;
    if (mConstantsUsed + bytes > mConstants.size) {
        log("ERROR no room for the constants");
        return nullptr;
    }
    uint8_t* place = mConstants.base + mConstantsUsed;
    std::memcpy(place, data.data(), data.size() * 4);
    mConstantsUsed += bytes;
    return place;
}

bool Scene::createPipeline(Device& device, const PackMesh& mesh, bool native, Pipeline& out) {
    const PackMaterial& m = mMaterials.at(mesh.material);
    const PackLayout& layout = mLayouts.at(mesh.layout);
    const uint16_t vs = native ? m.vertexShader : m.compatVertexShader;
    const uint16_t fs = native ? m.fragmentShader : m.compatFragmentShader;
    if (vs == PackNone16 || fs == PackNone16 || mPrograms.at(vs).id == nullptr || mPrograms.at(fs).id == nullptr) {
        return false;
    }
    const SceGxmProgram *vertex = mPrograms[vs].program, *fragment = mPrograms[fs].program;

    SceGxmVertexAttribute attributes[PackMaxAttributes]{};
    uint32_t count = 0;
    for (uint32_t i = 0; i < layout.count; i++) {
        const PackLayoutAttribute& a = layout.attributes[i];
        const SceGxmProgramParameter* p = sceGxmProgramFindParameterByName(vertex, AttributeNames[a.attribute]);
        if (p != nullptr) {
            attributes[count++] = {0, a.offset, AttributeFormats[a.format], a.components,
                                   uint16_t(sceGxmProgramParameterGetResourceIndex(p))};
        }
    }
    const SceGxmVertexStream stream{uint16_t(layout.stride), SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
    if (!check(sceGxmShaderPatcherCreateVertexProgram(device.patcher(), mPrograms[vs].id, attributes, count, &stream, 1, &out.vertex),
               "sceGxmShaderPatcherCreateVertexProgram")) {
        return false;
    }
    SceGxmBlendInfo blend{};
    blend.colorMask = SCE_GXM_COLOR_MASK_ALL;
    blend.colorFunc = blend.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
    blend.colorSrc = blendFactor(m.blendSrc, true);
    blend.colorDst = blendFactor(m.blendDst, false);
    blend.alphaSrc = SCE_GXM_BLEND_FACTOR_ZERO;
    blend.alphaDst = SCE_GXM_BLEND_FACTOR_ONE;
    for (uint32_t i = 0; i < MsaaModes; i++) {
        if (!check(sceGxmShaderPatcherCreateFragmentProgram(
                       device.patcher(), mPrograms[fs].id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
                       i == 0 ? SCE_GXM_MULTISAMPLE_NONE : SCE_GXM_MULTISAMPLE_4X, m.blend != 0 ? &blend : nullptr, vertex,
                       &out.fragment[i]),
                   "sceGxmShaderPatcherCreateFragmentProgram")) {
            return false;
        }
    }

    // All values of the material go in now. Only the camera is left for each frame.
    out.mvp = sceGxmProgramFindParameterByName(vertex, "uMvp");
    out.fogRow = sceGxmProgramFindParameterByName(vertex, "uFogRow");
    out.vertexConstants.resize(sceGxmProgramGetDefaultUniformBufferSize(vertex) / 4);
    setConstant(vertex, out.vertexConstants, "uLightDir", mEnvironment.lightDirection[0], 8);
    setConstant(vertex, out.vertexConstants, "uLightCol", mEnvironment.lightColor[0], 8);
    setConstant(vertex, out.vertexConstants, "uAmbient", mEnvironment.ambient[m.layer], 4);
    setConstant(vertex, out.vertexConstants, "uMatColor", m.matColor, 4);
    setConstant(vertex, out.vertexConstants, "uUvScale", m.uvScale, 4);
    setConstant(vertex, out.vertexConstants, "uTexMtx", m.texMtx[0][0], m.texMtxCount * 12u);

    std::vector<uint32_t> constants(sceGxmProgramGetDefaultUniformBufferSize(fragment) / 4);
    if (!constants.empty()) {
        const float range = m.fogEnd - m.fogStart, nearZ = mEnvironment.nearZ, farZ = mEnvironment.farZ;
        const float fogDepth[4] = {nearZ * farZ / (farZ - nearZ) / range, farZ / (farZ - nearZ), m.fogStart / range, 0};
        setConstant(fragment, constants, "uReg", m.reg[0], 16);
        setConstant(fragment, constants, "uKonst", m.konst[0], 16);
        setConstant(fragment, constants, "uFogColor", m.fogColor, 4);
        setConstant(fragment, constants, "uIndMtx", m.indMtx[0], 8);
        setConstant(fragment, constants, "uFogZ", fogDepth, 4);
        out.fragmentConstants = storeConstants(constants);
        if (out.fragmentConstants == nullptr) {
            return false;
        }
    }
    for (uint32_t s = 0; s < m.samplerCount; s++) {
        const char name[3] = {'s', char('0' + s), 0};
        if (sceGxmProgramFindParameterByName(fragment, name) != nullptr) {
            out.textures |= 1u << s;
        }
    }
    return true;
}

DrawStatistics Scene::draw(Device& device, const Camera& camera, const RenderMode& target, DrawMode mode) {
    SceGxmContext* context = device.context();
    const uint32_t msaa = target.msaa == SCE_GXM_MULTISAMPLE_NONE ? 0 : 1;
    const auto& pipelines = mPipelines[mode.nativeShaders];
    const auto& units = mUnits[mode.nativeTextures];
    const float width = float(target.width), height = float(target.height);

    const Matrix view = viewMatrix(camera);
    const Matrix projection = projectionMatrix(60 * 3.14159265f / 180, 960.0f / 544.0f, mEnvironment.nearZ, mEnvironment.farZ);
    const Matrix room = multiply(projection, view);
    Matrix skyView = view;
    for (int r = 0; r < 3; r++) {  // follows the camera, a little less in height, as in the game
        skyView[r][3] = -view[r][1] * camera.y * 0.09f;
    }
    const Matrix sky = multiply(projection, skyView);

    // The tile-based GPU shades only what stays visible among opaque triangles. So the room comes
    // first and the sky fills what is left. The comparison keeps the order of the original.
    static constexpr PackPass NativeOrder[] = {PackPassOpaque, PackPassAlphaTest, PackPassSky, PackPassTranslucent};
    static constexpr PackPass OriginalOrder[] = {PackPassSky, PackPassOpaque, PackPassAlphaTest, PackPassTranslucent};

    DrawStatistics statistics;
    const SceGxmVertexProgram* boundVertex = nullptr;
    const SceGxmFragmentProgram* boundFragment = nullptr;
    const SceGxmTexture* boundTextures[PackMaxTextures]{};
    uint32_t boundState = ~0u;
    for (const PackPass pass : mode.nativeShaders ? NativeOrder : OriginalOrder) {
        const bool isSky = pass == PackPassSky;
        // The depth of the sky is the far end of the range, whatever its size.
        sceGxmSetViewport(context, width / 2, width / 2, height / 2, -height / 2, isSky ? 1.0f : 0.5f, isSky ? 0.0f : 0.5f);
        for (size_t i = 0; i < mMeshes.size(); i++) {
            const PackMesh& mesh = mMeshes[i];
            const PackMaterial& m = mMaterials[mesh.material];
            const Pipeline& p = pipelines[i];
            if (m.pass != pass || p.fragment[msaa] == nullptr || (!isSky && !isVisible(room, mesh.center, mesh.extent))) {
                continue;
            }

            const uint32_t depthFunction = isSky ? 3 : m.depthTest ? m.depthFunc : 7;
            const uint32_t state = depthFunction | uint32_t(m.depthWrite && m.depthTest) << 4 | uint32_t(m.cull) << 8;
            if (state != boundState) {
                sceGxmSetFrontDepthFunc(context, DepthFunctions[depthFunction & 7]);
                sceGxmSetFrontDepthWriteEnable(context, state >> 4 & 1 ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED);
                sceGxmSetCullMode(context, CullModes[m.cull & 3]);
                boundState = state;
            }
            if (p.vertex != boundVertex) {
                sceGxmSetVertexProgram(context, p.vertex);
                boundVertex = p.vertex;
            }
            if (p.fragment[msaa] != boundFragment) {
                sceGxmSetFragmentProgram(context, p.fragment[msaa]);
                boundFragment = p.fragment[msaa];
            }
            for (uint32_t s = 0; s < m.samplerCount; s++) {
                const SceGxmTexture* unit = &units[mesh.material * PackMaxTextures + s];
                if ((p.textures >> s & 1) != 0 && boundTextures[s] != unit) {
                    sceGxmSetFragmentTexture(context, s, unit);
                    boundTextures[s] = unit;
                }
            }
            if (p.fragmentConstants != nullptr) {
                sceGxmSetFragmentDefaultUniformBuffer(context, p.fragmentConstants);
            }
            void* constants = nullptr;
            if (!p.vertexConstants.empty() && check(sceGxmReserveVertexDefaultUniformBuffer(context, &constants), "vertex constants")) {
                std::memcpy(constants, p.vertexConstants.data(), p.vertexConstants.size() * 4);
                const Matrix clip = scaled(isSky ? sky : room, mesh.positionScale);
                sceGxmSetUniformDataF(constants, p.mvp, 0, 16, clip[0].data());
                if (p.fogRow != nullptr) {
                    Row fog = scaled(isSky ? skyView : view, mesh.positionScale)[2];
                    for (float& value : fog) {
                        value /= -(m.fogEnd - m.fogStart);
                    }
                    fog[3] -= m.fogStart / (m.fogEnd - m.fogStart);
                    sceGxmSetUniformDataF(constants, p.fogRow, 0, 4, fog.data());
                }
            }
            sceGxmSetVertexStream(context, 0, mGeometry.base + mesh.vertices);

            // Clusters lie one after another in the index list: visible neighbours make one draw.
            const auto* indices = reinterpret_cast<const uint16_t*>(mGeometry.base + mesh.indices);
            uint32_t first = 0, count = 0;
            const auto flush = [&] {
                if (count != 0) {
                    sceGxmDraw(context, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices + first, count);
                    statistics.draws++;
                    statistics.triangles += count / 3;
                    count = 0;
                }
            };
            for (uint32_t c = 0; c < mesh.clusterCount; c++) {
                const PackCluster& cluster = mClusters[mesh.firstCluster + c];
                if (!isSky && !isVisible(room, cluster.center, cluster.extent)) {
                    flush();
                    continue;
                }
                if (count == 0) {
                    first = cluster.firstIndex;
                }
                count += cluster.indexCount;
                statistics.clusters++;
            }
            flush();
        }
    }
    return statistics;
}

}  // namespace viewer
