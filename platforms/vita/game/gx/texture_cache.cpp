#include "texture_cache.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <utility>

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
constexpr uint32_t KeptFrames = 900;     // at most, of what nobody uses
constexpr uint32_t AgingPeriod = 16;
constexpr uint32_t CheckPeriod = 16;

/** When something was used. What served only a few frames, like the pictures of a movie, goes soon. */
struct Usage {
    uint32_t lastFrame = 0, frames = 0;

    void mark() {
        const uint32_t now = frame_number();
        frames += now != lastFrame;
        lastFrame = now;
    }
    bool old() const { return frame_number() - lastFrame > std::min(KeptFrames, 8 + 4 * frames); }
};

/**
 * How long texels and palettes stay: while there is room the game may well come back to the same place, menu or font.
 * To make them anew holds up a picture.
 */
bool is_stale(const Usage& usage) {
    constexpr uint32_t Room = 48 * 1024 * 1024, KeptWhileThereIsRoom = 5400, FewFrames = 10;
    const uint32_t most = used_texture_memory() < Room ? KeptWhileThereIsRoom : KeptFrames;
    return frame_number() - usage.lastFrame > (usage.frames < FewFrames ? 8 + 4 * usage.frames : most);
}

/** Texels in the memory of the GPU. */
struct Texels : Usage {
    uint8_t* memory = nullptr;
    SceGxmTexture texture{};
    NativeLayout layout{};
    bool blackTexels = false;

    Texels() = default;
    Texels(const Texels&) = delete;
    Texels& operator=(const Texels&) = delete;
    ~Texels() { release_texture_memory(memory); }
};

struct Palette : Usage {
    uint8_t* memory = nullptr;

    Palette() = default;
    Palette(const Palette&) = delete;
    Palette& operator=(const Palette&) = delete;
    ~Palette() { release_texture_memory(memory); }
};

/** The last result for a texture object of the game. While its version stays, so does the result. */
struct ObjectEntry : Usage {
    uint32_t version = 0;
    std::shared_ptr<Texels> opaque, transparent;
};

/**
 * The last result for a place in the memory of the game. The game makes many of its texture objects
 * anew for every frame. To look at a part of the texels then has to do, with a full look now and then.
 */
struct PlaceEntry : Usage {
    uint64_t sample = 0;
    uint32_t checked = 0;  // frame of the last full look
    std::shared_ptr<Texels> texels;
};

struct PaletteEntry : Usage {
    uint32_t version = 0;
    std::shared_ptr<Palette> palette;
    uint64_t hash = 0;
};

std::unordered_map<uint32_t, ObjectEntry> s_objects;               // by texObjId
std::unordered_map<uint64_t, PlaceEntry> s_places;                 // by address and shape
std::unordered_map<uint32_t, PaletteEntry> s_paletteObjects;       // by tlutObjId
std::unordered_map<uint64_t, std::shared_ptr<Texels>> s_texels;    // by content
std::unordered_map<uint64_t, std::shared_ptr<Palette>> s_palettes; // by content
TextureCounts s_counts;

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
    s_counts.uploads++;
    // In normal memory first: writing single bytes to the video memory is slow.
    const auto bytes = std::make_unique_for_overwrite<uint8_t[]>(texels->layout.bytes);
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
    entry.mark();
    entry.palette->mark();
    return &entry;
}

/** A hash of up to a kilobyte from all parts of the texels. */
uint64_t sample_hash(const uint8_t* data, uint32_t bytes) {
    constexpr uint32_t Pieces = 16, PieceBytes = 64;
    if (bytes <= Pieces * PieceBytes) {
        return XXH3_64bits(data, bytes);
    }
    std::array<uint8_t, Pieces * PieceBytes> sample;
    for (uint32_t i = 0; i < Pieces; i++) {
        std::memcpy(sample.data() + i * PieceBytes, data + uint64_t(bytes - PieceBytes) * i / (Pieces - 1), PieceBytes);
    }
    return XXH3_64bits(sample.data(), sample.size());
}

std::shared_ptr<Texels> find_by_content(const TextureSource& source, uint32_t bytes, const PaletteSource& palette, bool keep) {
    uint64_t seed = uint64_t(source.width) << 48 | uint64_t(source.height) << 32 | source.format << 16 | source.levels << 1 | uint32_t(keep);
    if (palette.data != nullptr) {
        seed ^= XXH3_64bits(palette.data, palette.entries * 2u);
    }
    s_counts.hashedBytes += bytes;
    std::shared_ptr<Texels>& known = s_texels[XXH3_64bits_withSeed(source.data, bytes, seed)];
    if (known == nullptr) {
        known = upload(source, palette, keep);
    }
    return known;
}

std::shared_ptr<Texels> find_by_place(const TextureSource& source, uint32_t bytes, bool keep) {
    const uint32_t shape[] = {uint32_t(reinterpret_cast<uintptr_t>(source.data)), source.width << 16 | source.height,
                              source.format << 16 | source.levels << 1 | uint32_t(keep)};
    PlaceEntry& entry = s_places[XXH3_64bits(shape, sizeof shape)];
    entry.mark();
    s_counts.samples++;
    const uint64_t sample = sample_hash(source.data, bytes);
    if (entry.texels == nullptr || entry.sample != sample || frame_number() - entry.checked >= CheckPeriod) {
        entry.sample = sample;
        entry.checked = frame_number();
        entry.texels = find_by_content(source, bytes, {}, keep);
    }
    return entry.texels;
}

/** The texels of a texture that lies in the memory of the game. */
std::shared_ptr<Texels> find_texels(const GXTexObj_& object, bool readsAlpha) {
    const TextureSource source{static_cast<const uint8_t*>(object.data), object.width(), object.height(), object.format(), object.mip_count()};
    const uint32_t bytes = source_bytes(source);
    if (bytes == 0 || source.width > MaxTextureSide || source.height > MaxTextureSide) {
        return nullptr;
    }
    const bool keep = readsAlpha || object.format() != GX_TF_CMPR;
    ObjectEntry& entry = s_objects[object.texObjId];
    if (entry.version != object.texDataVersion || object.texObjId == 0 || object.no_cache()) {
        entry.opaque = entry.transparent = nullptr;
        entry.version = object.texDataVersion;
    }
    entry.mark();
    std::shared_ptr<Texels>& result = keep ? entry.transparent : entry.opaque;
    if (result == nullptr) {
        if (object.format() == GX_TF_C14X2 && object.tlut < MaxTluts) {
            result = find_by_content(source, bytes, palette_source(g_gxState.loadedTluts[object.tlut]), keep);
        } else if (object.texDataVersion > 1) {
            result = find_by_content(source, bytes, {}, keep);  // the game says that the texels are new
        } else {
            result = find_by_place(source, bytes, keep);
        }
    }
    if (result != nullptr) {
        result->mark();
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

SceGxmTexture plain_texture(uint8_t value) {
    SceGxmTexture result{};
    if (uint8_t* const memory = allocate_texture_memory(8 * 8 * 4)) {
        std::memset(memory, value, 8 * 8 * 4);
        check(sceGxmTextureInitLinear(&result, memory, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 8, 8, 1), "texture");
    }
    return result;
}

TextureUse missing_texture() {
    static const SceGxmTexture texture = plain_texture(0);
    return {texture, false};
}

template <typename Map, typename Unused>
void drop(Map& map, Unused unused) {
    for (auto it = map.begin(); it != map.end();) {
        it = unused(it->second) ? map.erase(it) : std::next(it);
    }
}

/** What a texture came to, for the rest of the frame. The materials ask for the same few again and again. */
struct RecentTexture {
    GXTexObj_ object;
    bool readsAlpha = false;
    uint32_t frame = 0;
    TextureUse use{};
};
std::array<RecentTexture, 64> s_recent;

RecentTexture& recent_place(const GXTexObj_& object) {
    const uint32_t address = uint32_t(reinterpret_cast<uintptr_t>(object.data));
    return s_recent[(address >> 5 ^ address >> 12) % s_recent.size()];
}

}  // namespace

void forget_recent_textures() noexcept {
    for (RecentTexture& recent : s_recent) {
        recent.frame = 0;
    }
}

static TextureUse find_texture_of(const GXTexObj_& object, bool readsAlpha, bool& lasts);

TextureUse find_texture(uint32_t map, bool readsAlpha) noexcept {
    const GXTexObj_& object = g_gxState.loadedTextures[map];
    RecentTexture& recent = recent_place(object);
    if (recent.frame == frame_number() && recent.readsAlpha == readsAlpha && std::memcmp(&recent.object, &object, sizeof object) == 0) {
        return recent.use;
    }
    bool lasts = false;
    const TextureUse use = find_texture_of(object, readsAlpha, lasts);
    if (lasts) {
        std::memcpy(&recent.object, &object, sizeof object);
        recent.readsAlpha = readsAlpha;
        recent.frame = frame_number();
        recent.use = use;
    }
    return use;
}

/** `lasts`: the result stays the same until the next frame or the next copy of the picture. */
static TextureUse find_texture_of(const GXTexObj_& object, bool readsAlpha, bool& lasts) {
    if (const auto copy = g_gxState.copyTextures.find(object.data); copy != g_gxState.copyTextures.end()) {
        const auto& handle = copy->second.handle;
        if (!handle || !handle->texture.gpu) {
            return missing_texture();
        }
        use_copy(*handle->texture.gpu);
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
        return use;
    }
    lasts = object.format() != GX_TF_C14X2;
    return use;
}

SceGxmTexture white_texture() noexcept {
    static const SceGxmTexture texture = plain_texture(255);
    return texture;
}

void age_textures() noexcept {
    if (frame_number() % AgingPeriod == 0) {
        const auto old = [](const auto& entry) { return entry.old(); };
        drop(s_objects, old);
        drop(s_places, old);
        drop(s_paletteObjects, old);
        // Those that an entry above still names have to stay.
        const auto unused = [](const auto& pointer) { return pointer == nullptr || (pointer.use_count() == 1 && is_stale(*pointer)); };
        drop(s_texels, unused);
        drop(s_palettes, unused);
    }
}

TextureCounts take_texture_counts() noexcept {
    TextureCounts result = std::exchange(s_counts, {});
    result.objects = uint32_t(s_objects.size());
    result.textures = uint32_t(s_texels.size());
    return result;
}

}  // namespace vita::gx

namespace aurora::gx {

void texture::invalidate_bindings() noexcept {
    g_gxState.dirty |= DirtyTextures;
}

void evict_copy_texture(const void* data) noexcept {
    vita::gx::forget_recent_textures();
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
    vita::gx::forget_recent_textures();
    vita::gx::s_objects.erase(id);
}

void evict_tlut_object(u32 id) noexcept {
    vita::gx::s_paletteObjects.erase(id);
}

}  // namespace aurora::gx
