#include "texture_cache.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <unordered_map>

#include <xxhash.h>

#include "device.hpp"
#include "gpu_memory.hpp"
#include "gx/gx.hpp"
#include "gx/texture.hpp"
#include "internal.hpp"
#include "texture_convert.hpp"

namespace vita::gx {
namespace {

using namespace aurora::gx;

constexpr aurora::Module Log{"textures"};
constexpr uint32_t NoLodBias = 31;       // of the GPU's field, in eighths
constexpr uint32_t KeptFrames = 900;     // of a texture that nobody uses
constexpr uint32_t AgingPeriod = 128;

/** Texels in the memory of the GPU. */
struct Texels {
    uint8_t* memory = nullptr;
    SceGxmTexture texture{};
    NativeLayout layout{};
    bool blackTexels = false;
    uint32_t lastFrame = 0;

    Texels() = default;
    Texels(const Texels&) = delete;
    Texels& operator=(const Texels&) = delete;
    ~Texels() { release_texture_memory(memory); }
};

struct Palette {
    uint8_t* memory = nullptr;
    uint32_t lastFrame = 0;

    Palette() = default;
    Palette(const Palette&) = delete;
    Palette& operator=(const Palette&) = delete;
    ~Palette() { release_texture_memory(memory); }
};

/** The last result for a texture object of the game. While its version stays, so does the result. */
struct ObjectEntry {
    uint32_t version = 0;
    std::shared_ptr<Texels> opaque, transparent;
    uint32_t lastFrame = 0;
};

struct PaletteEntry {
    uint32_t version = 0;
    std::shared_ptr<Palette> palette;
    uint64_t hash = 0;
    uint32_t lastFrame = 0;
};

std::unordered_map<uint32_t, ObjectEntry> s_objects;               // by texObjId
std::unordered_map<uint32_t, PaletteEntry> s_paletteObjects;       // by tlutObjId
std::unordered_map<uint64_t, std::shared_ptr<Texels>> s_texels;    // by content
std::unordered_map<uint64_t, std::shared_ptr<Palette>> s_palettes; // by content

SceGxmTextureFormat gpu_format(NativeFormat format) {
    switch (format) {
    case NativeFormat::UBC1:
        return SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR;
    case NativeFormat::P4:
        return SCE_GXM_TEXTURE_FORMAT_P4_ABGR;
    case NativeFormat::P8:
        return SCE_GXM_TEXTURE_FORMAT_P8_ABGR;
    case NativeFormat::U8:
        return SCE_GXM_TEXTURE_FORMAT_U8_RRRR;
    case NativeFormat::U8U8:
        return SCE_GXM_TEXTURE_FORMAT_U8U8_GRRR;
    case NativeFormat::U5U6U5:
        return SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB;
    case NativeFormat::U1U5U5U5:
        return SCE_GXM_TEXTURE_FORMAT_U1U5U5U5_ARGB;
    default:
        return SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
    }
}

const uint8_t* gray_palette() {
    static uint8_t* const memory = [] {
        uint8_t* const result = allocate_texture_memory(16 * 4);
        for (uint32_t i = 0; result != nullptr && i < 16; i++) {
            reinterpret_cast<uint32_t*>(result)[i] = i * 0x11111111u;
        }
        return result;
    }();
    return memory;
}

std::shared_ptr<Texels> upload(const TextureSource& source, const PaletteSource& palette, bool keepTransparency) {
    auto texels = std::make_shared<Texels>();
    texels->layout = native_layout(source, palette);
    texels->memory = allocate_texture_memory(texels->layout.bytes);
    if (texels->memory == nullptr) {
        Log.error("no memory for a texture of {}x{}", source.width, source.height);
        return nullptr;
    }
    // In normal memory first: writing single bytes to the video memory is slow.
    const auto bytes = std::make_unique<uint8_t[]>(texels->layout.bytes);
    texels->blackTexels = convert_texture(source, palette, texels->layout, keepTransparency, bytes.get());
    std::memcpy(texels->memory, bytes.get(), texels->layout.bytes);

    const SceGxmTextureFormat format = gpu_format(texels->layout.format);
    const int made = texels->layout.swizzled ?
                         sceGxmTextureInitSwizzled(&texels->texture, texels->memory, format, source.width, source.height, texels->layout.levels) :
                         sceGxmTextureInitLinear(&texels->texture, texels->memory, format, source.width, source.height, 1);
    if (!check(made, "texture")) {
        return nullptr;
    }
    if (texels->layout.grayPalette) {
        check(sceGxmTextureSetPalette(&texels->texture, gray_palette()), "sceGxmTextureSetPalette");
    }
    return texels;
}

PaletteSource palette_source(const GXTlutObj_& tlut) {
    return {static_cast<const uint8_t*>(tlut.data), tlut.numEntries, uint32_t(tlut.format)};
}

const PaletteEntry* find_palette(const GXTlutObj_& tlut) {
    if (tlut.data == nullptr) {
        return nullptr;
    }
    PaletteEntry& entry = s_paletteObjects[tlut.tlutObjId];
    if (entry.palette == nullptr || entry.version != tlut.tlutDataVersion || tlut.tlutObjId == 0 || tlut.no_cache()) {
        entry.version = tlut.tlutDataVersion;
        entry.hash = XXH3_64bits_withSeed(tlut.data, tlut.numEntries * 2u, uint64_t(tlut.format) << 32 | tlut.numEntries);
        std::shared_ptr<Palette>& palette = s_palettes[entry.hash];
        if (palette == nullptr) {
            // Always the full size: the number of entries can be less than the texels ask for.
            const uint32_t count = tlut.numEntries <= 16 ? 16 : 256;
            auto created = std::make_shared<Palette>();
            created->memory = allocate_texture_memory(count * 4);
            if (created->memory == nullptr) {
                return nullptr;
            }
            convert_palette(palette_source(tlut), count, reinterpret_cast<uint32_t*>(created->memory));
            palette = std::move(created);
        }
        entry.palette = palette;
    }
    entry.lastFrame = entry.palette->lastFrame = frame_number();
    return &entry;
}

/** The texels of a texture that lies in the memory of the game. */
std::shared_ptr<Texels> find_texels(const GXTexObj_& object, bool readsAlpha) {
    const TextureSource source{static_cast<const uint8_t*>(object.data), object.width(), object.height(), object.format(), object.mip_count()};
    const uint32_t bytes = source_bytes(source);
    if (bytes == 0 || source.width > 1024 || source.height > 1024) {
        return nullptr;
    }
    const bool keep = readsAlpha || object.format() != GX_TF_CMPR;
    ObjectEntry& entry = s_objects[object.texObjId];
    if (entry.version != object.texDataVersion || object.texObjId == 0 || object.no_cache()) {
        entry.opaque = entry.transparent = nullptr;
        entry.version = object.texDataVersion;
    }
    entry.lastFrame = frame_number();
    std::shared_ptr<Texels>& result = keep ? entry.transparent : entry.opaque;
    if (result == nullptr) {
        PaletteSource palette;
        uint64_t seed = uint64_t(source.width) << 48 | uint64_t(source.height) << 32 | source.format << 16 | source.levels << 1 | uint32_t(keep);
        if (object.format() == GX_TF_C14X2 && object.tlut < MaxTluts) {
            const GXTlutObj_& tlut = g_gxState.loadedTluts[object.tlut];
            palette = palette_source(tlut);
            seed ^= XXH3_64bits(tlut.data, tlut.numEntries * 2u);
        }
        const uint64_t hash = XXH3_64bits_withSeed(object.data, bytes, seed);
        std::shared_ptr<Texels>& known = s_texels[hash];
        if (known == nullptr) {
            known = upload(source, palette, keep);
        }
        result = known;
    }
    if (result != nullptr) {
        result->lastFrame = frame_number();
    }
    return result;
}

void apply_sampler(SceGxmTexture& texture, const GXTexObj_& object, uint32_t levels) {
    const auto wrap = [](GXTexWrapMode mode) {
        return mode == GX_REPEAT ? SCE_GXM_TEXTURE_ADDR_REPEAT : mode == GX_MIRROR ? SCE_GXM_TEXTURE_ADDR_MIRROR : SCE_GXM_TEXTURE_ADDR_CLAMP;
    };
    // GXTexFilter: odd values are linear inside a level, 2 to 5 use mip levels, 4 and 5 blend them.
    const auto inside = [](uint32_t filter) { return filter % 2 != 0 ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT; };
    const uint32_t minFilter = object.min_filter(), magFilter = object.mag_filter();
    // The setters refuse to mirror a linear texture, but the GPU does it.
    texture.generic.uaddr_mode = wrap(object.wrap_s());
    texture.generic.vaddr_mode = wrap(object.wrap_t());
    sceGxmTextureSetMinFilter(&texture, inside(minFilter));
    sceGxmTextureSetMagFilter(&texture, inside(magFilter));
    sceGxmTextureSetMipmapCount(&texture, minFilter >= GX_NEAR_MIP_NEAR ? levels : 1);
    sceGxmTextureSetMipFilter(&texture, minFilter >= GX_NEAR_MIP_LIN && levels > 1 ? SCE_GXM_TEXTURE_MIP_FILTER_ENABLED :
                                                                                     SCE_GXM_TEXTURE_MIP_FILTER_DISABLED);
    sceGxmTextureSetLodBias(&texture, uint32_t(std::clamp(int(NoLodBias) + int(object.lod_bias() * 8), 0, 63)));
}

TextureUse missing_texture() {
    static const SceGxmTexture texture = [] {
        SceGxmTexture result{};
        if (uint8_t* const memory = allocate_texture_memory(8 * 8 * 4)) {
            std::memset(memory, 0, 8 * 8 * 4);
            check(sceGxmTextureInitLinear(&result, memory, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 8, 8, 1), "texture");
        }
        return result;
    }();
    return {texture, false};
}

template <typename Map, typename Unused>
void drop(Map& map, Unused unused) {
    for (auto it = map.begin(); it != map.end();) {
        it = unused(it->second) ? map.erase(it) : std::next(it);
    }
}

}  // namespace

TextureUse find_texture(uint32_t map, bool readsAlpha) noexcept {
    const GXTexObj_& object = g_gxState.loadedTextures[map];
    if (const auto copy = g_gxState.copyTextures.find(object.data); copy != g_gxState.copyTextures.end()) {
        const auto& handle = copy->second.handle;
        if (!handle || !handle->texture.gpu) {
            return missing_texture();
        }
        TextureUse use{handle->texture.gpu->texture, false};
        apply_sampler(use.texture, object, 1);
        return use;
    }
    const std::shared_ptr<Texels> texels = object.has_data() ? find_texels(object, readsAlpha) : nullptr;
    if (texels == nullptr) {
        return missing_texture();
    }
    TextureUse use{texels->texture, texels->blackTexels};
    apply_sampler(use.texture, object, texels->layout.levels);
    if (object.format() == GX_TF_C4 || object.format() == GX_TF_C8) {
        const PaletteEntry* palette = object.tlut < MaxTluts ? find_palette(g_gxState.loadedTluts[object.tlut]) : nullptr;
        if (palette == nullptr) {
            return missing_texture();
        }
        check(sceGxmTextureSetPalette(&use.texture, palette->palette->memory), "sceGxmTextureSetPalette");
    }
    return use;
}

void age_textures() noexcept {
    const uint32_t frame = frame_number();
    if (frame % AgingPeriod != 0) {
        return;
    }
    const auto old = [frame](const auto& entry) { return frame - entry.lastFrame > KeptFrames; };
    drop(s_objects, old);
    drop(s_paletteObjects, old);
    // Those that an object still names have to stay: the object does not count its uses of them.
    const auto unusedPointer = [&](const auto& pointer) { return pointer == nullptr || (pointer.use_count() == 1 && old(*pointer)); };
    drop(s_texels, unusedPointer);
    drop(s_palettes, unusedPointer);
}

}  // namespace vita::gx

namespace aurora::gx {

void texture::invalidate_bindings() noexcept {
    g_gxState.dirty |= DirtyTextures;
}

void evict_copy_texture(const void* data) noexcept {
    g_gxState.copyTextures.erase(data);
    for (auto it = g_gxState.copyTextureCache.begin(); it != g_gxState.copyTextureCache.end();) {
        if (it->first.dest == data) {
            g_gxState.copyTextureCache.erase(it++);
        } else {
            ++it;
        }
    }
    g_gxState.dirty |= DirtyTextures;
}

void evict_texture_object(u32 id) noexcept {
    vita::gx::s_objects.erase(id);
}

void evict_tlut_object(u32 id) noexcept {
    vita::gx::s_paletteObjects.erase(id);
}

}  // namespace aurora::gx
