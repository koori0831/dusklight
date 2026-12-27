/**
 * scenepack: makes one room of the game into a native scene pack for the Vita scene viewer.
 *
 *   scenepack <disc.iso | extracted disc folder> <stage> <room> <output.dvpk> [options]
 *     --time dawn|morning|day|evening|dusk|night   colours and sun position (day)
 *     --measure 23,1,0                             start points that the viewer measures (first two)
 *     --no-compat                                  leave out the comparison mode
 *     --shaders <folder>                           also write the generated shaders as files
 *
 * The output holds data from the user's own disc. It is not for redistribution.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <numeric>
#include <unordered_map>

#include "disc.hpp"
#include "material_shader.hpp"
#include "texture.hpp"

namespace scenepack {
namespace {

using namespace dusk::vita;

constexpr uint32_t ClusterTriangles = 384;
constexpr float Pi = 3.14159265358979f;

struct TimeOfDay {
    const char* name;
    uint8_t slot;    // in the palette table of a weather
    float angle;     // of the day, in degrees
};
constexpr TimeOfDay Times[] = {{"dawn", 0, 90}, {"morning", 1, 105}, {"day", 2, 187.5f},
                               {"evening", 3, 262}, {"dusk", 4, 285}, {"night", 5, 0}};

struct Options {
    std::string input, stage, output, shaderFolder;
    int room = 0;
    TimeOfDay time = Times[2];
    bool compat = true;
    std::vector<int> measure;
};

/** Reads files of the disc, from the image or from a folder with its files. */
class Source {
public:
    explicit Source(const std::string& path) {
        if (std::filesystem::is_directory(path)) {
            mFolder = path;
        } else {
            mDisc.emplace(path);
            std::printf("disc: %s\n", mDisc->id().c_str());
        }
    }
    Bytes read(const std::string& path) {
        if (mDisc) {
            return mDisc->read(path);
        }
        std::ifstream file(mFolder + path, std::ios::binary);
        if (!file) {
            throw Error("cannot open " + mFolder + path);
        }
        return Bytes(std::istreambuf_iterator<char>(file), {});
    }

private:
    std::optional<Disc> mDisc;
    std::string mFolder;
};

/** A chunk of stage.dzs or room.dzr: entries of a fixed size. */
View stageChunk(View file, std::string_view tag, size_t entrySize) {
    for (uint32_t i = 0, count = file.u32(0); i < count; i++) {
        const View entry = file.sub(4 + 12 * size_t(i), 12);
        if (entry.tag(0, tag)) {
            return file.sub(entry.u32(8), entry.u32(4) * entrySize);
        }
    }
    return {};
}

using Color = std::array<uint8_t, 4>;

struct Kankyo {
    PackEnvironment pack{};
    Color sky, kumoBottom, kumoShadow, kasumiOuter, kasumiInner;
    uint8_t kumoAlpha = 0;
    bool hasSky = false;
};

void setColor(float (&out)[4], const uint8_t* rgb, float scale = 1.0f) {
    for (int i = 0; i < 3; i++) {
        out[i] = float(rgb[i]) / 255.0f * scale;
    }
    out[3] = 1.0f;
}

/** The palette of one moment, as dScnKy_env_light_c::setLight reads it. Weather 0. */
Kankyo readKankyo(View dzs, int room, const TimeOfDay& time) {
    const View env = stageChunk(dzs, "Env0", 65), col = stageChunk(dzs, "Col0", 12);
    const View pal = stageChunk(dzs, "PAL0", 0x34), vrb = stageChunk(dzs, "VRB0", 0x15);
    const View stag = stageChunk(dzs, "STAG", 0x3C);
    Kankyo k;
    k.pack.nearZ = std::max(stag.f32(0), 1.0f);
    k.pack.farZ = stag.f32(4);

    const size_t rooms = env.size() / 65;
    const uint8_t weather = env.u8(65 * std::min(size_t(room), rooms - 1));
    const View p = pal.from(0x34 * size_t(col.u8(12 * size_t(weather) + time.slot)));
    const float influence = float(p.u8(45)) > 200 ? 1.0f : float(p.u8(45)) * 0.01f;
    for (size_t i = 0; i < 4; i++) {
        setColor(k.pack.ambient[i], p.at(3 + 3 * i, 3));
        if (i > 0) {
            k.pack.ambient[i][3] = float(p.u8(48 + i)) / 255.0f;
        }
    }
    setColor(k.pack.fogColor, p.at(33, 3));
    k.pack.fogStart = p.f32(36);
    k.pack.fogEnd = p.f32(40);
    k.pack.cloudShadow = float(p.u8(46)) / 255.0f;
    std::copy_n(k.pack.fogColor, 4, k.pack.clearColor);

    // setSunpos: both lights are so far away that they count as directional.
    const auto body = [](float daytime) {
        float angle = daytime < 90 ? daytime + 360 : daytime;
        angle = daytime >= 90 && daytime < 270 ? (daytime - 90) / 180 * 150 + 105 : (angle - 270) / 180 * 210 + 255;
        const float a = angle * Pi / 180;
        return std::array<float, 3>{std::sin(a) * 80000, -std::cos(a) * 80000, std::cos(a) * -48000};
    };
    for (int i = 0; i < 2; i++) {
        const auto d = body(i == 0 ? time.angle : std::fmod(time.angle + 180, 360.0f));
        const float length = std::hypot(d[0], d[1], d[2]);
        for (size_t c = 0; c < 3; c++) {
            k.pack.lightDirection[i][c] = d[c] / length;
        }
        setColor(k.pack.lightColor[i], p.at(15 + 3 * size_t(i), 3), influence);
    }

    if (vrb.size() != 0) {
        const View v = vrb.from(0x15 * size_t(p.u8(44)));
        const auto rgba = [&](size_t at, bool alpha) {
            return Color{v.u8(at), v.u8(at + 1), v.u8(at + 2), alpha ? v.u8(at + 3) : uint8_t(255)};
        };
        k.sky = rgba(0, false);
        k.kumoBottom = rgba(6, false);
        k.kumoShadow = rgba(9, true);
        k.kumoAlpha = k.kumoShadow[3];
        k.kasumiOuter = rgba(13, true);
        k.kasumiInner = rgba(17, true);
        k.hasSky = true;
    }
    return k;
}

uint64_t hash(std::string_view text) {
    uint64_t h = 0xCBF29CE484222325;
    for (const char c : text) {
        h = (h ^ uint8_t(c)) * 0x100000001B3;
    }
    return h;
}

class Builder {
public:
    Builder(const Options& options, Source& source)
        : mOptions(options), mRoom(source.read(path("R" + twoDigits(options.room) + "_00.arc"))),
          mStage(source.read(path("STG_00.arc"))) {}

    void build() {
        const auto dzs = mStage.find("stage.dzs");
        if (!dzs) {
            throw Error("the stage has no stage.dzs");
        }
        mKankyo = readKankyo(*dzs, mOptions.room, mOptions.time);
        addSky();
        static constexpr const char* Layers[] = {"model.bmd", "model1.bmd", "model2.bmd",
                                                 "model3.bmd", "model4.bmd", "model5.bmd"};
        static constexpr uint8_t Ambient[] = {0, 1, 2, 3, 3, 0};
        for (size_t i = 0; i < std::size(Layers); i++) {
            const auto file = mRoom.find(Layers[i]);
            if (file) {
                addModel(Layers[i], readModel(*file), Ambient[i], false, [&](Material& m) { applyRoomValues(m); });
            }
        }
        addCameras();
        orderMeshes();
    }

    void write() {
        PackHeader header{};
        header.magic = PackMagic;
        header.version = PackVersion;
        std::snprintf(header.stage, sizeof header.stage, "%s", mOptions.stage.c_str());
        header.room = mOptions.room;
        Bytes file(sizeof header);
        const auto section = [&](PackSection id, const void* data, size_t size, size_t alignment = 16) {
            file.resize((file.size() + alignment - 1) / alignment * alignment);
            header.sections[id] = {uint32_t(file.size()), uint32_t(size)};
            const auto* bytes = static_cast<const uint8_t*>(data);
            file.insert(file.end(), bytes, bytes + size);
        };
        const auto list = [&](PackSection id, const auto& items) {
            section(id, items.data(), items.size() * sizeof items[0]);
        };
        list(PackSectionTextures, mTextures);
        list(PackSectionShaders, mShaders);
        list(PackSectionMaterials, mMaterials);
        list(PackSectionLayouts, mLayouts);
        list(PackSectionMeshes, mMeshes);
        list(PackSectionClusters, mClusters);
        list(PackSectionCameras, mCameras);
        section(PackSectionEnvironment, &mKankyo.pack, sizeof mKankyo.pack);
        section(PackSectionText, mText.data(), mText.size());
        section(PackSectionTextureData, mTextureData.data(), mTextureData.size(), 4096);
        section(PackSectionGeometry, mGeometry.data(), mGeometry.size(), 4096);
        section(PackSectionCompatData, mCompatData.data(), mCompatData.size(), 4096);
        header.fileSize = uint32_t(file.size());
        std::memcpy(file.data(), &header, sizeof header);

        std::ofstream out(mOptions.output, std::ios::binary);
        out.write(reinterpret_cast<const char*>(file.data()), std::streamsize(file.size()));
        out.close();
        if (!out) {
            throw Error("cannot write " + mOptions.output);
        }
    }

    void report() const {
        uint32_t triangles = 0, vertices = 0;
        for (const PackMesh& m : mMeshes) {
            triangles += m.indexCount / 3;
            vertices += m.vertexCount;
        }
        std::printf("%s room %d, %s: %zu meshes, %zu clusters, %u triangles, %u vertices, %zu materials, "
                    "%zu programs, %zu textures, %zu cameras\n",
                    mOptions.stage.c_str(), mOptions.room, mOptions.time.name, mMeshes.size(), mClusters.size(),
                    triangles, vertices, mMaterials.size(), mShaders.size(), mTextures.size(), mCameras.size());
        std::printf("textures %.2f MB native, %.2f MB as RGBA8; geometry %.2f MB\n",
                    double(mTextureData.size()) / 1e6, double(mRgbaSize) / 1e6, double(mGeometry.size()) / 1e6);
        for (const std::string& note : mNotes) {
            std::printf("note: %s\n", note.c_str());
        }
    }

private:
    std::string path(const std::string& file) const { return "/res/Stage/" + mOptions.stage + "/" + file; }
    static std::string twoDigits(int n) { return (n < 10 ? "0" : "") + std::to_string(n); }

    void note(std::string text) {
        if (std::find(mNotes.begin(), mNotes.end(), text) == mNotes.end()) {
            mNotes.push_back(std::move(text));
        }
    }

    uint32_t text(std::string_view value) {
        const auto [it, added] = mTextOffsets.try_emplace(std::string(value), uint32_t(mText.size()));
        if (added) {
            mText.insert(mText.end(), value.begin(), value.end());
            mText.push_back(0);
        }
        return it->second;
    }

    /** What daBg_c and setLightTevColorType_MAJI write into the materials of a room. */
    void applyRoomValues(Material& m) {
        const std::string kind = m.name.size() >= 7 ? m.name.substr(3, 4) : "";
        if (kind == "MA00" || kind == "MA01" || kind == "MA04" || kind == "MA16") {
            m.konst[1] = {uint8_t(std::lround(mKankyo.pack.cloudShadow * 255)), 0, 0, 0};
        }
        if (kind == "MA01") {
            m.alphaComp0 = m.alphaComp1 = 7;
            m.depthWrite = 0;
        }
    }

    void addSky() {
        if (!mKankyo.hasSky) {
            return;
        }
        const auto model = [&](const char* name, std::function<void(Model&)> colors) {
            const auto file = mStage.find(name);
            if (!file) {
                return;
            }
            Model m = readModel(*file);
            colors(m);
            for (Material& material : m.materials) {
                material.cull = 0;
            }
            addModel(name, std::move(m), 0, true, [](Material&) {});
        };
        const auto reg = [](Material& m, size_t i, const Color& c) { m.tevColor[i] = {c[0], c[1], c[2], c[3]}; };
        const Color sky = mKankyo.sky, inner = mKankyo.kasumiInner, outer = mKankyo.kasumiOuter;
        const Color bottom{mKankyo.kumoBottom[0], mKankyo.kumoBottom[1], mKankyo.kumoBottom[2], mKankyo.kumoAlpha};
        const Color shadow{mKankyo.kumoShadow[0], mKankyo.kumoShadow[1], mKankyo.kumoShadow[2], mKankyo.kumoAlpha};
        model("vrbox_sora.bmd", [&](Model& m) {
            reg(m.materials.at(0), 1, sky);
            if (m.materials.size() > 1) {
                reg(m.materials[1], 1, inner);
            }
        });
        model("vrbox_kumo.bmd", [&](Model& m) {
            for (Material& material : m.materials) {
                reg(material, 1, shadow);
                material.konst[0] = bottom;
            }
        });
        model("vrbox_kasumim.bmd", [&](Model& m) { reg(m.materials.at(0), 1, outer); });
    }

    void addModel(const char* name, Model model, uint8_t layer, bool sky, const std::function<void(Material&)>& runtime) {
        for (const std::string& n : model.notes) {
            note(std::string(name) + ": " + n);
        }
        for (Timg& t : model.textures) {
            if (!t.external) {
                continue;
            }
            const auto file = mStage.find(t.name + ".bti");
            if (!file) {
                throw Error(std::string(name) + ": the stage archive has no texture " + t.name);
            }
            const Timg found = readTimg(t.name, *file);
            // The sampler settings stay those of the model.
            const Timg own = t;
            t = found;
            t.wrapS = own.wrapS;
            t.wrapT = own.wrapT;
        }

        std::map<int, std::vector<const Shape*>> byMaterial;
        std::vector<int> order;
        for (const Shape& s : model.shapes) {
            if (s.triangles.empty() || s.material < 0) {
                continue;
            }
            auto& list = byMaterial[s.material];
            if (list.empty()) {
                order.push_back(s.material);
            }
            list.push_back(&s);
        }
        for (const int index : order) {
            Material material = model.materials.at(size_t(index));
            runtime(material);
            Shape merged = *byMaterial[index].front();
            for (size_t i = 1; i < byMaterial[index].size(); i++) {
                const Shape& s = *byMaterial[index][i];
                merged.triangles.insert(merged.triangles.end(), s.triangles.begin(), s.triangles.end());
                merged.hasColor |= s.hasColor;
                merged.hasNormal |= s.hasNormal;
                merged.hasUv[0] |= s.hasUv[0];
                merged.hasUv[1] |= s.hasUv[1];
            }
            const std::string kind = material.name.size() >= 7 ? material.name.substr(3, 4) : "";
            if (!sky && (kind == "MA02" || kind == "MA10")) {
                note(std::string(name) + " " + material.name + ": left out, it reads the frame buffer");
                continue;
            }
            try {
                addMaterial(model, material, merged, layer, sky);
            } catch (const Error& e) {
                note(std::string(name) + " " + material.name + ": left out, " + e.what());
            }
        }
    }

    struct AddedTexture {
        uint32_t index;
        TextureTraits traits;
    };

    AddedTexture addTexture(const Timg& timg, bool keepTransparency) {
        const std::string key = std::to_string(reinterpret_cast<uintptr_t>(timg.header.data())) +
                                (keepTransparency ? "a" : "c");
        // The stage archive and the room archive stay loaded, so the address identifies the texels.
        const auto it = mTextureIndex.find(key);
        if (it != mTextureIndex.end()) {
            return it->second;
        }
        const NativeTexture native = convertTexture(timg, keepTransparency);
        AddedTexture added{uint32_t(mTextures.size()), {}};
        added.traits.punchThrough = native.transparentTexels;
        added.traits.width = timg.width;
        added.traits.height = timg.height;
        added.traits.opaque = true;
        for (size_t i = 3; i < native.compat.size(); i += 4) {
            added.traits.opaque &= native.compat[i] == 255;
        }
        PackTexture t{};
        t.name = text(timg.name);
        t.data = append(mTextureData, native.data, PackTextureAlignment);
        t.dataSize = uint32_t(native.data.size());
        t.palette = native.palette.empty() ? PackNone : append(mTextureData, native.palette, PackTextureAlignment);
        t.compatData = mOptions.compat ? append(mCompatData, native.compat, PackTextureAlignment) : PackNone;
        mRgbaSize += native.compat.size();
        t.width = timg.width;
        t.height = timg.height;
        t.format = native.format;
        t.mips = native.mips;
        t.gcFormat = timg.format;
        t.transparentTexels = native.transparentTexels;
        mTextures.push_back(t);
        mTextureIndex.emplace(key, added);
        return added;
    }

    static uint32_t append(Bytes& to, const Bytes& data, size_t alignment) {
        to.resize((to.size() + alignment - 1) / alignment * alignment);
        const uint32_t offset = uint32_t(to.size());
        to.insert(to.end(), data.begin(), data.end());
        return offset;
    }

    uint16_t addShader(PackShaderStage stage, const ShaderText& code, const std::string& label) {
        const uint64_t h = hash(code.cg);
        const auto [it, added] = mShaderIndex.try_emplace(std::pair(h, uint32_t(stage)), uint16_t(mShaders.size()));
        if (added) {
            mShaders.push_back({stage, text(code.cg), uint32_t(code.cg.size()), uint32_t(h), uint32_t(h >> 32)});
            if (!mOptions.shaderFolder.empty()) {
                char name[96];
                std::snprintf(name, sizeof name, "%016llx.%s", static_cast<unsigned long long>(h),
                              stage == PackStageVertex ? "vert" : "frag");
                std::ofstream(mOptions.shaderFolder + "/" + name + ".cg") << "// " << label << "\n" << code.cg;
                std::ofstream(mOptions.shaderFolder + "/" + name + ".glsl") << code.glsl;
            }
        }
        return it->second;
    }

    static bool isBlended(const Material& m) { return m.blendType == 1 && !(m.blendSrc == 1 && m.blendDst == 0); }
    static bool hasAlphaTest(const Material& m) {
        return m.alphaOp == 1 ? m.alphaComp0 != 7 && m.alphaComp1 != 7 : m.alphaComp0 != 7 || m.alphaComp1 != 7;
    }

    void addMaterial(const Model& model, const Material& m, const Shape& shape, uint8_t layer, bool sky) {
        const bool alphaIsOne = std::all_of(shape.triangles.begin(), shape.triangles.end(),
                                            [](const Vertex& v) { return v.color[3] == 255; });
        ShaderRequest request{m, shape, alphaIsOne, {}, {}};
        const MaterialSlots slots = materialSlots(m);

        // The first pass finds out which textures need their alpha; the traits of the converted
        // textures then allow a simpler program.
        const MaterialShader draft = buildNativeShader(request);
        std::array<uint32_t, 8> textures;
        textures.fill(PackNone);
        for (const int map : slots.textureMaps) {
            const int index = m.textures[size_t(map)];
            if (index < 0) {
                throw Error("a TEV stage samples a missing texture");
            }
            const AddedTexture t = addTexture(model.textures.at(size_t(index)), draft.alphaRead[size_t(map)]);
            textures[size_t(map)] = t.index;
            request.textures[size_t(map)] = t.traits;
        }
        const MaterialShader native = buildNativeShader(request);

        PackMaterial out{};
        out.name = text(m.name);
        out.vertexShader = addShader(PackStageVertex, native.vertex, m.name);
        out.fragmentShader = addShader(PackStageFragment, native.fragment, m.name);
        out.compatVertexShader = out.compatFragmentShader = PackNone16;
        if (mOptions.compat) {
            try {
                const MaterialShader compat = buildCompatShader(request);
                out.compatVertexShader = addShader(PackStageVertex, compat.vertex, "comparison " + m.name);
                out.compatFragmentShader = addShader(PackStageFragment, compat.fragment, "comparison " + m.name);
            } catch (const Error& e) {
                note(m.name + ": " + e.what());
            }
        }
        out.pass = sky ? PackPassSky : isBlended(m) ? PackPassTranslucent : hasAlphaTest(m) ? PackPassAlphaTest : PackPassOpaque;
        out.cull = uint8_t(m.cull);
        out.depthTest = sky ? 0 : m.depthTest;
        out.depthFunc = m.depthFunc;
        out.depthWrite = sky ? 0 : m.depthWrite;
        out.blend = isBlended(m);
        out.blendSrc = m.blendSrc;
        out.blendDst = m.blendDst;
        out.layer = layer;
        for (size_t i = 0; i < 4; i++) {
            out.matColor[i] = float(m.matColor[0][i]) / 255.0f;
            for (size_t k = 0; k < 4; k++) {
                out.reg[k][i] = float(m.tevColor[k][i]) / 255.0f;
                out.konst[k][i] = float(m.konst[k][i]) / 255.0f;
            }
        }
        const PackEnvironment& env = mKankyo.pack;
        std::copy_n(env.fogColor, 4, out.fogColor);
        out.fogStart = env.fogStart;
        out.fogEnd = env.fogEnd;

        const float positionScale = model.positionShift >= 0 ? std::ldexp(1.0f, -model.positionShift) : 1.0f;
        for (const int gen : slots.texMtxGens) {
            const auto& info = m.texMtx.at((m.texGens[size_t(gen)].matrix - 30u) / 3);
            const auto matrix = info ? textureMatrix(*info) : identity();
            const bool fromPosition = m.texGens[size_t(gen)].source == 0;
            for (size_t r = 0; r < 3; r++) {
                for (size_t c = 0; c < 4; c++) {
                    out.texMtx[out.texMtxCount][r][c] = matrix[r][c] * (fromPosition && c < 3 ? positionScale : 1.0f);
                }
            }
            out.texMtxCount++;
        }
        if (slots.indMatrix >= 0) {
            const auto& ind = m.indMtx[size_t(slots.indMatrix)];
            const TextureTraits& target = request.textures[size_t(slots.indTarget)];
            for (size_t r = 0; r < 2; r++) {
                const float size = float(r == 0 ? target.width : target.height);
                for (size_t c = 0; c < 3; c++) {
                    out.indMtx[r][c] = ind[3 * r + c] * 255.0f / size;
                    out.indMtx[r][3] -= slots.indBias >> c & 1 ? ind[3 * r + c] * 128.0f / size : 0.0f;
                }
            }
        }
        for (const int map : slots.textureMaps) {
            const Timg& t = model.textures.at(size_t(m.textures[size_t(map)]));
            out.samplers[out.samplerCount++] = {textures[size_t(map)], t.wrapS, t.wrapT, t.minFilter, t.magFilter, t.lodBias};
        }
        addMeshes(shape, out, model.positionShift, sky);
    }

    /** The least number of fraction bits that keeps every texture coordinate exact, or -1. */
    static int uvShift(const Shape& shape, size_t uv) {
        for (int shift = 0; shift <= 15; shift++) {
            const float scale = std::ldexp(1.0f, shift);
            bool exact = true;
            for (const Vertex& v : shape.triangles) {
                for (const float c : v.uv[uv]) {
                    const float scaled = c * scale;
                    if (std::fabs(scaled) > 32767) {
                        return -1;
                    }
                    exact &= scaled == std::floor(scaled);
                }
            }
            if (exact) {
                return shift;
            }
        }
        return -1;
    }

    void addMeshes(const Shape& shape, PackMaterial& material, int positionShift, bool sky) {
        PackLayout layout{};
        const auto attribute = [&](PackAttribute a, PackAttributeFormat f, uint8_t components, uint32_t size) {
            layout.attributes[layout.count++] = {a, f, components, uint8_t(layout.stride)};
            layout.stride += size;
        };
        // S16 positions stay exact as long as the joints only move by whole units.
        const float toStored = positionShift >= 0 ? std::ldexp(1.0f, positionShift) : 1.0f;
        const bool shortPosition = positionShift >= 0 && std::all_of(shape.triangles.begin(), shape.triangles.end(), [&](const Vertex& v) {
            return std::all_of(v.position, v.position + 3, [&](float c) {
                const float s = c * toStored;
                return s == std::floor(s) && std::fabs(s) <= 32767;
            });
        });
        const float positionScale = shortPosition ? 1 / toStored : 1.0f;
        if (!shortPosition && positionShift > 0) {
            // The texture matrices were scaled for stored S16 positions.
            for (uint32_t i = 0; i < material.texMtxCount; i++) {
                note("float positions with a scaled texture matrix");
            }
        }
        attribute(PackAttributePosition, shortPosition ? PackAttributeS16 : PackAttributeF32, 3, shortPosition ? 8 : 12);
        if (shape.hasNormal) {
            attribute(PackAttributeNormal, PackAttributeS8N, 3, 4);
        }
        if (shape.hasColor) {
            attribute(PackAttributeColor, PackAttributeU8N, 4, 4);
        }
        int shift[2]{-1, -1};
        for (size_t uv = 0; uv < 2; uv++) {
            if (shape.hasUv[uv]) {
                shift[uv] = uvShift(shape, uv);
                const auto a = PackAttribute(PackAttributeUv0 + uv);
                shift[uv] >= 0 ? attribute(a, PackAttributeS16, 2, 4) : attribute(a, PackAttributeF32, 2, 8);
            }
            material.uvScale[2 * uv] = material.uvScale[2 * uv + 1] = shift[uv] >= 0 ? std::ldexp(1.0f, -shift[uv]) : 1.0f;
        }
        const uint32_t layoutIndex = addLayout(layout);
        const uint32_t materialIndex = uint32_t(mMaterials.size());
        mMaterials.push_back(material);

        const auto store = [&](const Vertex& v) {
            std::string b(layout.stride, '\0');
            char* p = b.data();
            const auto put = [&](const auto& value) {
                std::memcpy(p, &value, sizeof value);
                p += sizeof value;
            };
            for (const float c : v.position) {
                shortPosition ? put(int16_t(c * toStored)) : put(c);
            }
            if (shortPosition) {
                put(int16_t(0));
            }
            if (shape.hasNormal) {
                for (const float c : v.normal) {
                    put(int8_t(std::lround(c * 127)));
                }
                put(int8_t(0));
            }
            if (shape.hasColor) {
                put(v.color);
            }
            for (size_t uv = 0; uv < 2; uv++) {
                if (shape.hasUv[uv]) {
                    for (const float c : v.uv[uv]) {
                        shift[uv] >= 0 ? put(int16_t(std::ldexp(c, shift[uv]))) : put(c);
                    }
                }
            }
            return b;
        };

        // Triangles near each other go into one cluster. Blended meshes keep the original order.
        const uint32_t count = uint32_t(shape.triangles.size() / 3);
        std::vector<uint32_t> triangles(count);
        std::iota(triangles.begin(), triangles.end(), 0);
        std::vector<std::pair<uint32_t, uint32_t>> runs;
        if (material.pass == PackPassTranslucent || sky) {
            runs.emplace_back(0, count);
        } else {
            split(shape, triangles, 0, count, runs);
        }

        PackMesh mesh{};
        std::unordered_map<std::string, uint16_t> unique;
        Bytes vertices;
        std::vector<uint16_t> indices;
        const auto flush = [&] {
            if (indices.empty()) {
                return;
            }
            mesh.vertices = append(mGeometry, vertices, 16);
            mesh.vertexCount = uint32_t(unique.size());
            Bytes raw(indices.size() * 2);
            std::memcpy(raw.data(), indices.data(), raw.size());
            mesh.indices = append(mGeometry, raw, 16);
            mesh.indexCount = uint32_t(indices.size());
            mesh.clusterCount = uint32_t(mClusters.size()) - mesh.firstCluster;
            float low[3]{1e30f, 1e30f, 1e30f}, high[3]{-1e30f, -1e30f, -1e30f};
            for (uint32_t c = 0; c < mesh.clusterCount; c++) {
                const PackCluster& k = mClusters[mesh.firstCluster + c];
                for (int i = 0; i < 3; i++) {
                    low[i] = std::min(low[i], k.center[i] - k.extent[i]);
                    high[i] = std::max(high[i], k.center[i] + k.extent[i]);
                }
            }
            setBox(mesh.center, mesh.extent, low, high);
            mMeshes.push_back(mesh);
            unique.clear();
            vertices.clear();
            indices.clear();
        };
        const auto begin = [&] {
            mesh = {};
            mesh.material = materialIndex;
            mesh.layout = layoutIndex;
            mesh.positionScale = positionScale;
            mesh.firstCluster = uint32_t(mClusters.size());
        };
        begin();
        for (const auto& [first, size] : runs) {
            if (unique.size() + size_t(size) * 3 > 0xFFFF && !indices.empty()) {
                flush();
                begin();
            }
            PackCluster cluster{uint32_t(indices.size()), size * 3, {}, {}};
            float low[3]{1e30f, 1e30f, 1e30f}, high[3]{-1e30f, -1e30f, -1e30f};
            for (uint32_t t = first; t < first + size; t++) {
                for (uint32_t k = 0; k < 3; k++) {
                    const Vertex& v = shape.triangles[size_t(triangles[t]) * 3 + k];
                    const std::string stored = store(v);
                    if (unique.size() > 0xFFFF) {
                        throw Error("a mesh has too many vertices for 16-bit indices");
                    }
                    const auto [it, added] = unique.try_emplace(stored, uint16_t(unique.size()));
                    if (added) {
                        vertices.insert(vertices.end(), stored.begin(), stored.end());
                    }
                    indices.push_back(it->second);
                    for (int i = 0; i < 3; i++) {
                        low[i] = std::min(low[i], v.position[i]);
                        high[i] = std::max(high[i], v.position[i]);
                    }
                }
            }
            setBox(cluster.center, cluster.extent, low, high);
            mClusters.push_back(cluster);
        }
        flush();
    }

    static void setBox(float (&center)[3], float (&extent)[3], const float (&low)[3], const float (&high)[3]) {
        for (int i = 0; i < 3; i++) {
            center[i] = (low[i] + high[i]) / 2;
            extent[i] = (high[i] - low[i]) / 2;
        }
    }

    static void split(const Shape& shape, std::vector<uint32_t>& triangles, uint32_t first, uint32_t count,
                      std::vector<std::pair<uint32_t, uint32_t>>& runs) {
        if (count <= ClusterTriangles) {
            std::sort(triangles.begin() + first, triangles.begin() + first + count);  // the strips' order is good for the vertex cache
            runs.emplace_back(first, count);
            return;
        }
        const auto middle = [&](uint32_t t, int axis) {
            const Vertex* v = &shape.triangles[size_t(t) * 3];
            return v[0].position[axis] + v[1].position[axis] + v[2].position[axis];
        };
        int axis = 0;
        float longest = -1;
        for (int a = 0; a < 3; a++) {
            float low = 1e30f, high = -1e30f;
            for (uint32_t i = first; i < first + count; i++) {
                const float m = middle(triangles[i], a);
                low = std::min(low, m);
                high = std::max(high, m);
            }
            if (high - low > longest) {
                longest = high - low;
                axis = a;
            }
        }
        const uint32_t half = count / 2;
        const auto begin = triangles.begin() + first;
        std::nth_element(begin, begin + half, begin + count, [&](uint32_t a, uint32_t b) {
            const float x = middle(a, axis), y = middle(b, axis);
            return x != y ? x < y : a < b;
        });
        split(shape, triangles, first, half, runs);
        split(shape, triangles, first + half, count - half, runs);
    }

    uint32_t addLayout(const PackLayout& layout) {
        for (size_t i = 0; i < mLayouts.size(); i++) {
            if (std::memcmp(&mLayouts[i], &layout, sizeof layout) == 0) {
                return uint32_t(i);
            }
        }
        mLayouts.push_back(layout);
        return uint32_t(mLayouts.size() - 1);
    }

    void addCameras() {
        const auto dzr = mRoom.find("room.dzr");
        const View starts = dzr ? stageChunk(*dzr, "PLYR", 0x20) : View();
        for (size_t at = 0; at + 0x20 <= starts.size(); at += 0x20) {
            const View p = starts.sub(at, 0x20);
            mCameras.push_back({p.u16(28) & 0xFF,
                                {p.f32(12), p.f32(16), p.f32(20)},
                                float(p.s16(26)) * Pi / 32768.0f, 0});
        }
        std::sort(mCameras.begin(), mCameras.end(), [](const auto& a, const auto& b) { return a.point < b.point; });
        if (mCameras.empty()) {
            note("the room has no start point");
            mCameras.push_back({0, {0, 200, 0}, 0, 0});
        }
        std::vector<int> measure = mOptions.measure;
        if (measure.empty()) {
            for (size_t i = 0; i < mCameras.size() && i < 2; i++) {
                measure.push_back(mCameras[i].point);
            }
        }
        for (const int point : measure) {
            const auto it = std::find_if(mCameras.begin(), mCameras.end(), [&](const auto& c) { return c.point == point; });
            if (it == mCameras.end()) {
                throw Error("the room has no start point " + std::to_string(point));
            }
            it->benchmark = 1;
        }
    }

    /** By pass, then by program and texture, so that the renderer changes as little state as it can. */
    void orderMeshes() {
        const auto key = [&](const PackMesh& mesh) {
            const PackMaterial& m = mMaterials[mesh.material];
            return std::tuple(m.pass, m.vertexShader, m.fragmentShader, mesh.layout, m.samplers[0].texture);
        };
        std::stable_sort(mMeshes.begin(), mMeshes.end(), [&](const PackMesh& a, const PackMesh& b) {
            const uint8_t pa = mMaterials[a.material].pass, pb = mMaterials[b.material].pass;
            if (pa != pb || pa == PackPassSky || pa == PackPassTranslucent) {
                return pa < pb;
            }
            return key(a) < key(b);
        });
    }

    const Options& mOptions;
    Archive mRoom, mStage;
    Kankyo mKankyo;
    std::vector<PackTexture> mTextures;
    std::vector<PackShader> mShaders;
    std::vector<PackMaterial> mMaterials;
    std::vector<PackLayout> mLayouts;
    std::vector<PackMesh> mMeshes;
    std::vector<PackCluster> mClusters;
    std::vector<PackCamera> mCameras;
    Bytes mText, mTextureData, mGeometry, mCompatData;
    size_t mRgbaSize = 0;
    std::map<std::string, uint32_t> mTextOffsets;
    std::map<std::string, AddedTexture> mTextureIndex;
    std::map<std::pair<uint64_t, uint32_t>, uint16_t> mShaderIndex;
    std::vector<std::string> mNotes;
};

Options parse(int argc, char** argv) {
    std::vector<std::string> plain;
    Options o;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        const auto value = [&] {
            if (++i >= argc) {
                throw Error(a + " needs a value");
            }
            return std::string(argv[i]);
        };
        if (a == "--no-compat") {
            o.compat = false;
        } else if (a == "--measure") {
            std::string list = value();
            for (size_t at = 0; at < list.size();) {
                size_t used = 0;
                o.measure.push_back(std::stoi(list.substr(at), &used));
                at += used + 1;
            }
        } else if (a == "--shaders") {
            o.shaderFolder = value();
            std::filesystem::create_directories(o.shaderFolder);
        } else if (a == "--time") {
            const std::string name = value();
            const auto it = std::find_if(std::begin(Times), std::end(Times), [&](const auto& t) { return name == t.name; });
            if (it == std::end(Times)) {
                throw Error("unknown time of day: " + name);
            }
            o.time = *it;
        } else if (a.starts_with("--")) {
            throw Error("unknown option " + a);
        } else {
            plain.push_back(a);
        }
    }
    if (plain.size() != 4) {
        throw Error("usage: scenepack <disc.iso | folder> <stage> <room> <output.dvpk> [--time day] "
                    "[--measure 0,1] [--no-compat] [--shaders <folder>]");
    }
    o.input = plain[0];
    o.stage = plain[1];
    o.room = std::stoi(plain[2]);
    o.output = plain[3];
    return o;
}

}  // namespace
}  // namespace scenepack

int main(int argc, char** argv) {
    using namespace scenepack;
    try {
        const Options options = parse(argc, argv);
        Source source(options.input);
        Builder builder(options, source);
        builder.build();
        builder.write();
        builder.report();
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "scenepack: %s\n", e.what());
        return 1;
    }
}
