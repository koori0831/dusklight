#include "capture.hpp"

#ifdef VITA_CAPTURE

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string_view>
#include <vector>

#include <fmt/format.h>

#include "internal.hpp"

namespace vita::gx {
namespace {

constexpr aurora::Module Log{"capture"};
constexpr const char* Folder = "ux0:data/dusklight_vita/frames";
constexpr uint32_t DefaultPeriod = 300;

/**
 * The file: records of a tag of four letters, the number of bytes, and the bytes. All numbers have
 * four bytes. A text comes with its length in front.
 */
std::vector<uint8_t> s_file;
size_t s_record = 0;
bool s_capturing = false;
uint32_t s_frame = 0;
std::set<const void*> s_written;  // shaders and textures that the file has already

void put(const void* data, size_t size) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    s_file.insert(s_file.end(), bytes, bytes + size);
}

template <typename T>
void put(const T& value) {
    static_assert(sizeof(T) % 4 == 0);
    put(&value, sizeof value);
}

void put_text(std::string_view text) {
    put(uint32_t(text.size()));
    put(text.data(), text.size());
}

void begin(const char (&tag)[5]) {
    put(tag, 4);
    s_record = s_file.size();
    put(uint32_t(0));
}

void end() {
    const uint32_t size = uint32_t(s_file.size() - s_record - 4);
    std::memcpy(s_file.data() + s_record, &size, sizeof size);
}

/** The frames to write: every n-th, with n from the file "period". */
uint32_t period() {
    static const uint32_t value = [] {
        sceIoMkdir(Folder, 0777);
        char text[16]{};
        const SceUID file = sceIoOpen(fmt::format("{}/period", Folder).c_str(), SCE_O_RDONLY, 0);
        if (file >= 0) {
            sceIoRead(file, text, sizeof text - 1);
            sceIoClose(file);
        }
        const uint32_t n = uint32_t(std::strtoul(text, nullptr, 10));
        return n != 0 ? n : DefaultPeriod;
    }();
    return value;
}

uint32_t shader_id(const std::string* text) {
    if (s_written.insert(text).second) {
        begin("SHAD");
        put(text);
        put_text(*text);
        end();
    }
    return uint32_t(reinterpret_cast<uintptr_t>(text));
}

/** Bytes of the texels, with all levels. */
uint32_t texel_bytes(const SceGxmTexture& texture) {
    const uint32_t format = uint32_t(sceGxmTextureGetFormat(&texture)) & 0xFF000000;
    uint32_t bits = 32;
    switch (format) {
    case SCE_GXM_TEXTURE_BASE_FORMAT_UBC1:
    case SCE_GXM_TEXTURE_BASE_FORMAT_P4:
        bits = 4;
        break;
    case SCE_GXM_TEXTURE_BASE_FORMAT_P8:
    case SCE_GXM_TEXTURE_BASE_FORMAT_U8:
        bits = 8;
        break;
    case SCE_GXM_TEXTURE_BASE_FORMAT_U8U8:
    case SCE_GXM_TEXTURE_BASE_FORMAT_U5U6U5:
    case SCE_GXM_TEXTURE_BASE_FORMAT_U1U5U5U5:
        bits = 16;
        break;
    default:
        break;
    }
    const uint32_t width = sceGxmTextureGetWidth(&texture), height = sceGxmTextureGetHeight(&texture);
    if (sceGxmTextureGetType(&texture) == SCE_GXM_TEXTURE_LINEAR) {
        return ((width + 7) & ~7u) * height * bits / 8;
    }
    uint32_t bytes = 0;
    for (uint32_t w = width, h = height;; w = std::max(w / 2, 1u), h = std::max(h / 2, 1u)) {
        const bool blocks = format == SCE_GXM_TEXTURE_BASE_FORMAT_UBC1;
        bytes += blocks ? std::max(w / 4, 1u) * std::max(h / 4, 1u) * 8 : std::max(w * h * bits / 8, 1u);
        if (w == 1 || h == 1) {
            return bytes;
        }
    }
}

void put_memory(const void* data, uint32_t bytes) {
    if (data != nullptr && s_written.insert(data).second) {
        begin("DATA");
        put(data);
        put(data, bytes);
        s_file.resize((s_file.size() + 3) & ~size_t(3));
        end();
    }
}

}  // namespace

bool capturing() noexcept { return s_capturing; }

void capture_frame_start(uint32_t frame) noexcept {
    s_frame = frame;
    s_capturing = frame % period() == 0;
    s_file.clear();
    s_written.clear();
}

void capture_frame_end() noexcept {
    if (!s_capturing) {
        return;
    }
    const std::string path = fmt::format("{}/{:06}.frame", Folder, s_frame);
    const SceUID file = sceIoOpen(path.c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (file >= 0) {
        sceIoWrite(file, s_file.data(), SceSize(s_file.size()));
        sceIoClose(file);
    }
    Log.info("{}: {} bytes", path, s_file.size());
    s_capturing = false;
}

void capture_program(uint64_t hash, bool fragment, const std::string& cg) noexcept {
    period();  // makes the folder
    const std::string path = fmt::format("{}/{:016x}.{}.cg", Folder, hash, fragment ? "frag" : "vert");
    const SceUID file = sceIoOpen(path.c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (file >= 0) {
        sceIoWrite(file, cg.data(), SceSize(cg.size()));
        sceIoClose(file);
    }
}

void capture_target(const void* pixels, uint32_t width, uint32_t height) noexcept {
    if (s_capturing) {
        begin("TARG");
        put(pixels);
        put(width);
        put(height);
        end();
    }
}

void capture_view(float left, float top, float width, float height, float nearZ, float farZ, const int32_t (&scissor)[4]) noexcept {
    if (s_capturing) {
        begin("VIEW");
        const float view[6] = {left, top, width, height, nearZ, farZ};
        put(view);
        put(scissor);
        end();
    }
}

void capture_clear(const int32_t (&rect)[4], uint32_t mask, bool depth, const float (&color)[4], float depthValue) noexcept {
    if (s_capturing) {
        begin("CLER");
        put(rect);
        put(mask);
        put(uint32_t(depth));
        put(color);
        put(depthValue);
        end();
    }
}

void capture_background(float depthValue) noexcept {
    if (s_capturing) {
        begin("BACK");
        put(depthValue);
        end();
    }
}

void capture_copy(const void* source, const void* target, uint32_t width, uint32_t height, const float (&uv)[4],
                  const std::string& expression, bool fromDepth, bool smooth) noexcept {
    if (s_capturing) {
        s_written.insert(target);  // the picture is not in the memory without a GPU
        begin("COPY");
        put(source);
        put(target);
        put(width);
        put(height);
        put(uv);
        put(uint32_t(fromDepth));
        put(uint32_t(smooth));
        put_text(expression);
        end();
    }
}

void capture_effect(const CapturedEffect& effect) noexcept {
    if (!s_capturing) {
        return;
    }
    s_written.insert(effect.pixels);
    begin("EFCT");
    put(effect.pixels);
    put(effect.width);
    put(effect.height);
    put(uint32_t(effect.blend != nullptr ? effect.blend->colorSrc : SCE_GXM_BLEND_FACTOR_ONE));
    put(uint32_t(effect.blend != nullptr ? effect.blend->colorDst : SCE_GXM_BLEND_FACTOR_ZERO));
    put(uint32_t(effect.blend != nullptr ? effect.blend->colorMask : SCE_GXM_COLOR_MASK_ALL));
    put(uint32_t(effect.textures.size()));
    for (const SceGxmTexture& texture : effect.textures) {
        put(sceGxmTextureGetData(&texture));
    }
    put(uint32_t(effect.numbers.size()));
    put(effect.numbers.data(), uint32_t(effect.numbers.size_bytes()));
    put_text(std::string(effect.body));
    end();
}

void capture_state() noexcept {
    if (s_capturing) {
        begin("STAT");
        end();
    }
}

void capture_attribute(const char* name, uint32_t offset, uint32_t components, uint32_t kind) noexcept {
    if (s_capturing) {
        begin("ATTR");
        put(offset);
        put(components);
        put(uint32_t(kind == SCE_GXM_ATTRIBUTE_FORMAT_F32 ? 0 : kind == SCE_GXM_ATTRIBUTE_FORMAT_U8N ? 1 : 2));
        put_text(name);
        end();
    }
}

void capture_uniform(const std::string& name, const float* values, uint32_t count) noexcept {
    if (s_capturing) {
        begin("UNIF");
        put(count);
        put(values, count * 16);
        put_text(name);
        end();
    }
}

void capture_texture(uint32_t unit, const SceGxmTexture& texture) noexcept {
    if (!s_capturing) {
        return;
    }
    const uint32_t format = uint32_t(sceGxmTextureGetFormat(&texture));
    const void* const data = sceGxmTextureGetData(&texture);
    const bool hasPalette = (format & 0xFF000000) == SCE_GXM_TEXTURE_BASE_FORMAT_P4 || (format & 0xFF000000) == SCE_GXM_TEXTURE_BASE_FORMAT_P8;
    const void* const palette = hasPalette ? sceGxmTextureGetPalette(&texture) : nullptr;
    put_memory(data, texel_bytes(texture));
    put_memory(palette, (format & 0xFF000000) == SCE_GXM_TEXTURE_BASE_FORMAT_P4 ? 64 : 1024);
    begin("TEXU");
    put(unit);
    put(data);
    put(palette);
    put(format);
    put(sceGxmTextureGetWidth(&texture));
    put(sceGxmTextureGetHeight(&texture));
    put(uint32_t(sceGxmTextureGetType(&texture) == SCE_GXM_TEXTURE_LINEAR));
    put(uint32_t(texture.generic.uaddr_mode));
    put(uint32_t(texture.generic.vaddr_mode));
    put(uint32_t(sceGxmTextureGetMinFilter(&texture)));
    put(uint32_t(sceGxmTextureGetMagFilter(&texture)));
    put(uint32_t(sceGxmTextureGetMipFilter(&texture) == SCE_GXM_TEXTURE_MIP_FILTER_ENABLED));
    put(uint32_t(sceGxmTextureGetMipmapCount(&texture)));
    put(uint32_t(sceGxmTextureGetLodBias(&texture)));
    end();
}

void capture_draw(const CapturedDraw& draw) noexcept {
    if (!s_capturing) {
        return;
    }
    const uint32_t vertexShader = shader_id(draw.vertexText), fragmentShader = shader_id(draw.fragmentText);
    begin("DRAW");
    const uint32_t numbers[] = {vertexShader,     fragmentShader,   draw.cull,        draw.depthFunction, draw.depthWrites,
                                draw.colorMask,   draw.blendFunction, draw.blendSource, draw.blendTarget,   uint32_t(draw.biasFactor),
                                uint32_t(draw.biasUnits), draw.stride, draw.vertexBytes, draw.indexCount};
    put(numbers);
    put(draw.vertices, draw.vertexBytes);
    put(draw.indices, draw.indexCount * sizeof(uint16_t));
    s_file.resize((s_file.size() + 3) & ~size_t(3));
    end();
}

}  // namespace vita::gx

#endif
