#include "registers.hpp"

#include "gx/gx.hpp"
#include "gx/regs.hpp"
#include "gx/texture.hpp"
#include "internal.hpp"
#include "texture_cache.hpp"

namespace vita::gx {
namespace {

using namespace aurora::gx;

constexpr aurora::Module Log{"gx"};

}  // namespace

void set_register(uint32_t value) noexcept {
    const bool whole = g_gxState.bpRegCache[0xFE] == 0xFFFFFF;
    fifo::handle_bp(value);
    const uint32_t name = value >> 24;
    g_valueChanges |= name >= 0xE8 && name <= 0xF2 ? VertexValues | FragmentValues : FragmentValues;  // fog is part of both
    if (is_color(name)) {
        known_color(value) = whole ? value : 0;
    } else if (name == 0x52) {
        forget_recent_textures();
    }
}

void set_stage(uint32_t address, const uint8_t* values, uint32_t words) noexcept {
    fifo::handle_xf(uint16_t(address), {values, words * sizeof(uint32_t)});
    g_valueChanges |= VertexValues;
}

void set_vertex_register(uint32_t name, uint32_t value) noexcept {
    if (g_gxState.cpRegCache[name] == value && g_gxState.cpRegValid.test(name)) {
        return;
    }
    fifo::handle_cp(uint8_t(name), value);
    g_vertexChanges++;
    g_valueChanges |= VertexValues;
}

void set_array(const ArrayUse& use) noexcept {
    AttrArray& array = g_gxState.arrays[use.attribute];
    bool changed = change(array.data, use.data);
    changed |= change(array.size, use.size);
    if (change(array.le, use.littleEndian != 0)) {
        g_gxState.dirty |= DirtyPipeline;
        changed = true;
    }
    if (changed) {
        g_gxState.dirty |= DirtyImmediates;
        g_vertexChanges++;
    }
}

void set_texture(const TextureSetting& setting) noexcept {
    AURORA_ASSERT(setting.map < MaxTextures, "texture map {}", setting.map);
    GXTexObj_& slot = g_gxState.loadedTextures[setting.map];
    bool changed = change(slot.data, setting.data);
    changed |= change(slot.mWidth, setting.width);
    changed |= change(slot.mHeight, setting.height);
    changed |= change(slot.mFormat, setting.format);
    changed |= change(slot.tlut, GXTlut(setting.palette));
    changed |= change(slot.flags, uint8_t((slot.flags & ~0x81u) | (setting.mipmaps != 0 ? 1u : 0u)));
    changed |= change(slot.texObjId, setting.object);
    changed |= change(slot.texDataVersion, setting.version);
    if (changed) {
        g_gxState.dirty |= DirtyTextures;
        g_valueChanges |= FragmentValues;
    }
}

}  // namespace vita::gx
