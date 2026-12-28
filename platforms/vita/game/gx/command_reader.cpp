/**
 * The commands of the stream: registers go to Aurora's decoder, draws to our renderer.
 * After lib/gx/command_processor.cpp of Aurora (MIT license).
 */
#include "command_reader.hpp"

#include <arm_neon.h>
#include <dolphin/gd/GDGeometry.h>
#include <dolphin/gx/GXAurora.h>

#include <array>
#include <bit>
#include <cstring>

#include "device.hpp"
#include "draw.hpp"
#include "drawing_thread.hpp"
#include "effects.hpp"
#include "gfx/depth_peek.hpp"
#include "gfx/recording.hpp"
#include "gx/gx.hpp"
#include "gx/regs.hpp"
#include "gx/texture.hpp"
#include "internal.hpp"
#include "leaves.hpp"
#include "mesh.hpp"
#include "texture_cache.hpp"

namespace vita::gx {
namespace {

using namespace aurora;
using namespace aurora::gx;

constexpr Module Log{"gx"};

void readDraw(uint8_t command, uint32_t count, ByteReader& reader) noexcept {
    const auto format = GXVtxFmt(command & GX_VAT_MASK);
    const uint32_t size = vertex_size(format);
    const auto vertices = reader.take(count * size);
    if (count != 0) {
        draw({GXPrimitive(command & GX_OPCODE_MASK), format, count, size, vertices.data()});
    }
}

/** The commands that set the lights last. A material brings all eight along, mostly those of the material before. */
struct {
    uint32_t size = 0;
    std::array<uint8_t, 1024> bytes;
} s_lights;

/** Loads a matrix or a light from the memory of the game. */
void readIndexedLoad(uint8_t opcode, ByteReader& reader) noexcept {
    const uint32_t type = GX_POS_MTX_ARRAY + (opcode - GX_LOAD_INDX_A) / 8u;
    const uint32_t index = reader.read<uint16_t>();
    const uint32_t target = reader.read<uint16_t>();
    const uint32_t words = (target >> 12) + 1;
    const AttrArray& array = g_gxState.arrays[type];
    const uint32_t offset = index * array.stride;
    AURORA_ASSERT(array.data != nullptr && offset + words * 4 <= array.size,
                  "indexed load outside of array {}: offset {}, {} words, size {}", type, offset, words, array.size);
    s_lights.size = 0;  // it could be one of them
    fifo::copy_xf_data(target & 0x0FFF, static_cast<const uint8_t*>(array.data) + offset, words,
                       array.le ? std::endian::little : std::endian::big);
}

/** Sets `field` and tells if it changed. */
template <typename T>
bool change(T& field, T value) noexcept {
    if (field == value) {
        return false;
    }
    field = value;
    return true;
}

const void* readPointer(ByteReader& reader) noexcept {
    return reinterpret_cast<const void*>(uintptr_t(reader.read<uint64_t>()));
}

void readArray(uint32_t attribute, ByteReader& reader) noexcept {
    AttrArray& array = g_gxState.arrays[attribute];
    bool changed = change(array.data, readPointer(reader));
    changed |= change(array.size, reader.read<uint32_t>());
    if (change(array.le, reader.read<uint8_t>() == 1)) {
        g_gxState.dirty |= DirtyPipeline;
    }
    if (changed) {
        g_gxState.dirty |= DirtyImmediates;
    }
}

void readTexture(ByteReader& reader) noexcept {
    const uint32_t map = reader.read<uint8_t>();
    AURORA_ASSERT(map < MaxTextures, "texture map {}", map);
    GXTexObj_& slot = g_gxState.loadedTextures[map];
    bool changed = change(slot.data, readPointer(reader));
    changed |= change(slot.mWidth, reader.read<uint32_t>());
    changed |= change(slot.mHeight, reader.read<uint32_t>());
    changed |= change(slot.mFormat, reader.read<uint32_t>());
    changed |= change(slot.tlut, GXTlut(reader.read<uint32_t>()));
    const bool mipmaps = reader.read<uint8_t>() != 0;
    changed |= change(slot.flags, uint8_t((slot.flags & ~0x81u) | (mipmaps ? 1u : 0u)));
    changed |= change(slot.texObjId, reader.read<uint32_t>());
    changed |= change(slot.texDataVersion, reader.read<uint32_t>());
    if (changed) {
        g_gxState.dirty |= DirtyTextures;
    }
}

void readPalette(ByteReader& reader) noexcept {
    const uint32_t index = reader.read<uint8_t>();
    AURORA_ASSERT(index < MaxTluts, "palette {}", index);
    GXTlutObj_& slot = g_gxState.loadedTluts[index];
    bool changed = change(slot.data, readPointer(reader));
    changed |= change(slot.format, GXTlutFmt(reader.read<uint32_t>()));
    changed |= change(slot.numEntries, reader.read<uint16_t>());
    changed |= change(slot.tlutObjId, reader.read<uint32_t>());
    changed |= change(slot.tlutDataVersion, reader.read<uint32_t>());
    changed |= change(slot.flags, uint8_t(slot.flags & ~0x80u));
    if (changed) {
        g_gxState.dirty |= DirtyTextures;
    }
}

void readPolygonOffset(ByteReader& reader) noexcept {
    bool changed = change(g_gxState.frontOffset, reader.read<float>());
    changed |= change(g_gxState.frontScale, reader.read<float>());
    changed |= change(g_gxState.backOffset, reader.read<float>());
    changed |= change(g_gxState.backScale, reader.read<float>());
    changed |= change(g_gxState.clamp, reader.read<float>());
    if (changed) {
        g_gxState.dirty |= DirtyPipeline;
    }
}

gfx::ClipRect readRectangle(ByteReader& reader) noexcept {
    gfx::ClipRect r{};
    r.x = reader.read<int32_t>();
    r.y = reader.read<int32_t>();
    r.width = reader.read<int32_t>();
    r.height = reader.read<int32_t>();
    return r;
}

/** The commands that Aurora adds to those of the hardware. */
void readAurora(ByteReader& reader) noexcept {
    const uint16_t command = reader.read<uint16_t>();
    if (command >= GX_AURORA_LOAD_ARRAYBASE && command <= (GX_AURORA_LOAD_ARRAYBASE | 0x0F)) {
        readArray(command - GX_AURORA_LOAD_ARRAYBASE + GX_VA_POS, reader);
        return;
    }
    switch (command) {
    case GX_AURORA_LOAD_VIEWPORT_RENDER: {
        gfx::Viewport v{};
        for (float* field : {&v.left, &v.top, &v.width, &v.height, &v.znear, &v.zfar}) {
            *field = reader.read<float>();
        }
        set_render_viewport(v);
        break;
    }
    case GX_AURORA_LOAD_SCISSOR_RENDER:
        set_render_scissor(readRectangle(reader));
        break;
    case GX_AURORA_LOAD_PROJECTION_FULL:
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                g_gxState.proj[row][column] = reader.read<float>();
            }
        }
        for (uint32_t reg = 0x20; reg <= 0x26; ++reg) {
            g_gxState.xfRegValid.reset(reg);
        }
        g_gxState.dirty |= DirtyUniform;
        break;
    case GX_AURORA_LOAD_TEXOBJ:
        readTexture(reader);
        break;
    case GX_AURORA_LOAD_TLUT:
        readPalette(reader);
        break;
    case GX2_SET_POLYGON_OFFSET:
        readPolygonOffset(reader);
        break;
    case GX_AURORA_LOAD_COPY_SRC:
        g_gxState.texCopySrc = readRectangle(reader);
        break;
    case GX_AURORA_LOAD_COPY_DST:
        g_gxState.texCopyDstWidth = reader.read<uint32_t>();
        g_gxState.texCopyDstHeight = reader.read<uint32_t>();
        g_gxState.texCopyFmt = GXTexFmt(reader.read<uint32_t>());
        reader.skip(1);  // mipmaps, which the game does not ask for
        g_gxState.texCopyDstWide = true;
        break;
    case GX_AURORA_LOAD_COPY_DEST:
        g_gxState.texCopyDest = readPointer(reader);
        break;
    case GX_AURORA_REQUEST_DEPTH_SNAPSHOT:
        gfx::depth_peek::request_snapshot();
        break;
    case GX_AURORA_BEGIN_OFFSCREEN: {
        const uint32_t width = reader.read<uint32_t>();
        const uint32_t height = reader.read<uint32_t>();
        gfx::begin_offscreen(width, height);
        break;
    }
    case GX_AURORA_END_OFFSCREEN:
        gfx::end_offscreen();
        break;
    case GX_AURORA_DESTROY_TEXOBJ:
        evict_texture_object(reader.read<uint32_t>());
        break;
    case GX_AURORA_DESTROY_TLUT:
        evict_tlut_object(reader.read<uint32_t>());
        break;
    case GX_AURORA_DESTROY_COPY_TEX:
        evict_copy_texture(readPointer(reader));
        break;
    case GX_AURORA_DRAW_SIZED: {
        const uint8_t draw = reader.read<uint8_t>();
        const uint32_t bytes = reader.read<uint32_t>();
        if (bytes != 0) {
            const uint32_t size = vertex_size(GXVtxFmt(draw & GX_VAT_MASK));
            AURORA_ASSERT(size != 0 && bytes % size == 0, "a draw of {} bytes with vertices of {}", bytes, size);
            readDraw(draw, bytes / size, reader);
        }
        break;
    }
    case GX_AURORA_DRAW_INDEXED: {
        const auto format = GXVtxFmt(reader.read<uint8_t>() & GX_VAT_MASK);
        const uint32_t vertices = reader.read<uint16_t>();
        const uint32_t indices = reader.read<uint32_t>();
        const uint32_t size = vertex_size(format);
        const auto indexData = reader.take(indices * sizeof(uint16_t));
        const auto vertexData = reader.take(vertices * size);
        if (indices != 0) {
            draw({GX_TRIANGLES, format, vertices, size, vertexData.data(),
                  reinterpret_cast<const uint16_t*>(indexData.data()), indices});
        }
        break;
    }
    case ShapeCommand: {
        ShapeList list{};
        list.data = reinterpret_cast<const uint8_t*>(uintptr_t(reader.read<uint32_t>()));
        list.size = reader.read<uint32_t>();
        list.number = reader.read<uint32_t>();
        if (!draw_shape(list)) {
            read_commands(list.data, list.size);
        }
        break;
    }
    case BloomCommand: {
        BloomSettings settings;
        std::memcpy(&settings, reader.take(sizeof settings).data(), sizeof settings);
        flush_draws();
        draw_bloom(settings);
        break;
    }
    case BackdropCommand:
        flush_draws();
        set_backdrop(reader.read<uint8_t>() != 0);
        break;
    case LeavesCommand: {
        LeafCall call{};
        call.shape = reinterpret_cast<const batch::LeafTemplate*>(uintptr_t(reader.read<uint32_t>()));
        call.positions = reinterpret_cast<const Vec*>(uintptr_t(reader.read<uint32_t>()));
        call.alphas = reinterpret_cast<const GXColor*>(uintptr_t(reader.read<uint32_t>()));
        call.count = reader.read<uint32_t>();
        call.leaves = reader.take(call.count * sizeof(Leaf)).data();
        draw_leaves(call);
        break;
    }
    case LateCopyCommand:
        let_copy_wait();
        break;
    case RunCommand:
        reinterpret_cast<void (*)()>(uintptr_t(reader.read<uint32_t>()))();
        break;
    case GX_AURORA_DEBUG_GROUP_PUSH:
    case GX_AURORA_DEBUG_MARKER_INSERT:
        reader.skip(reader.read<uint16_t>());
        break;
    case GX_AURORA_DEBUG_GROUP_POP:
        break;
    default:
        Log.fatal("unknown command 0x{:04X} of Aurora at {}", command, reader.offset());
    }
}

/** Display lists are filled up with these. */
const uint8_t* skip_nops(const uint8_t* at, const uint8_t* end) noexcept {
    for (uint32_t four = 0; end - at >= 4; at += 4) {
        std::memcpy(&four, at, sizeof four);
        if (four != 0) {
            break;
        }
    }
    while (at < end && *at == GX_NOP) {
        at++;
    }
    return at;
}

uint32_t load_word(const uint8_t* at) noexcept {
    uint32_t value;
    std::memcpy(&value, at, sizeof value);
    return std::byteswap(value);
}

constexpr uint32_t RegisterBytes = 5;  // of a command that sets a register of the color stages

/** The registers 0xE0 to 0xE7 stand for two kinds of colors, and a bit of the value says which one. Zero: not known. */
std::array<uint32_t, 16> s_colors{};

bool is_color(uint32_t name) noexcept { return name >= 0xE0 && name <= 0xE7; }
uint32_t& known_color(uint32_t value) noexcept { return s_colors[(value >> 24 & 7) | (value >> 20 & 8)]; }

/**
 * Skips the commands that change nothing: every material sets all registers of its color stages, and most
 * of them have that value already. Returns where something else begins.
 */
const uint8_t* skip_known(const uint8_t* at, const uint8_t* end) noexcept {
    const uint32_t* const known = g_gxState.bpRegCache.data();
    if (known[0xFE] != 0xFFFFFF) {
        return at;  // the next write counts only in part
    }
    while (end - at >= RegisterBytes && *at == GX_LOAD_BP_REG) {
        uint32_t value = load_word(at + 1), name = value >> 24, mask = 0xFFFFFFFF, bytes = RegisterBytes;
        if (name == 0xFE) {
            // Some bits of the register that comes after it
            if (end - at < 2 * RegisterBytes || at[RegisterBytes] != GX_LOAD_BP_REG) {
                break;
            }
            mask = value & 0xFFFFFF;
            value = load_word(at + RegisterBytes + 1);
            name = value >> 24;
            bytes = 2 * RegisterBytes;
            if (name == 0xFE || is_color(name)) {
                break;
            }
        }
        if (is_color(name)) {
            if (known_color(value) != value) {
                break;
            }
        } else if (((known[name] ^ value) & mask) != 0 || !g_gxState.bpRegValid.test(name) || name == 0x52 || name == 0x65 ||
                   name == GX_BP_REG_DRAWDONE) {
            // A copy of the frame, the load of a palette and the end of the drawing are more than a value.
            break;
        }
        at += bytes;
    }
    return at;
}

void write_register(uint32_t value) noexcept {
    const bool whole = g_gxState.bpRegCache[0xFE] == 0xFFFFFF;
    fifo::handle_bp(value);
    if (is_color(value >> 24)) {
        known_color(value) = whole ? value : 0;
    } else if (value >> 24 == 0x52) {
        forget_recent_textures();
    }
}

bool same_bytes(const uint8_t* a, const uint8_t* b, uint32_t size) noexcept {
    uint32_t i = 0;
    for (; i + 32 <= size; i += 32) {
        const uint8x16_t different = vorrq_u8(veorq_u8(vld1q_u8(a + i), vld1q_u8(b + i)), veorq_u8(vld1q_u8(a + i + 16), vld1q_u8(b + i + 16)));
        const uint32x2_t any = vreinterpret_u32_u8(vorr_u8(vget_low_u8(different), vget_high_u8(different)));
        if ((vget_lane_u32(any, 0) | vget_lane_u32(any, 1)) != 0) {
            return false;
        }
    }
    for (; i < size; i++) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

constexpr uint32_t LightsBegin = 0x600, LightsEnd = 0x680, HeaderBytes = 5;

/** Reads the commands from `at` on that set lights. Returns where something else begins, `at` itself if there are none. */
const uint8_t* read_lights(const uint8_t* const at, const uint8_t* const end) noexcept {
    if (s_lights.size != 0 && uint32_t(end - at) >= s_lights.size && same_bytes(at, s_lights.bytes.data(), s_lights.size)) {
        return at + s_lights.size;
    }
    const uint8_t* now = at;
    while (uint32_t(end - now) >= HeaderBytes && (now[0] & GX_OPCODE_MASK) == GX_LOAD_XF_REG && now[0] < 0x80) {
        const uint32_t header = load_word(now + 1), address = uint16_t(header), bytes = ((header >> 16) + 1) * 4;
        if (address < LightsBegin || address >= LightsEnd || uint32_t(end - now) < HeaderBytes + bytes) {
            break;
        }
        fifo::handle_xf(uint16_t(address), {now + HeaderBytes, bytes});
        now += HeaderBytes + bytes;
    }
    if (now == at) {
        return at;
    }
    const uint32_t size = uint32_t(now - at);
    s_lights.size = size <= s_lights.bytes.size() ? size : 0;
    std::memcpy(s_lights.bytes.data(), at, s_lights.size);
    return now;
}

/** True if the registers of the vertex stage have these values already. */
bool registers_known(uint32_t address, const uint8_t* data, uint32_t words) noexcept {
    const uint32_t first = address - 0x1000;
    if (first >= XfRegCount || first + words > XfRegCount || (first <= 0x26 && first + words > 0x1A)) {
        return false;  // the view is more than its values
    }
    for (uint32_t i = 0; i < words; i++) {
        if (g_gxState.xfRegCache[first + i] != load_word(data + i * 4) || !g_gxState.xfRegValid.test(first + i)) {
            return false;
        }
    }
    return true;
}

/** Four floats of the stream, which are big-endian. Returns the bits that they change. */
uint32x4_t load_row(float* to, uint8x16_t bytes) noexcept {
    const uint32x4_t row = vreinterpretq_u32_u8(vrev32q_u8(bytes));
    const uint32x4_t changes = veorq_u32(row, vreinterpretq_u32_f32(vld1q_f32(to)));
    vst1q_f32(to, vreinterpretq_f32_u32(row));
    return changes;
}

/** Loads what the game loads most: whole matrices for positions, normals and textures. False if it is something else. */
bool load_matrix(uint32_t address, const uint8_t* data, uint32_t words) noexcept {
    uint32x4_t changes;
    if (words == 12 && address < 0xF0 && address % 12 == 0) {
        float* const to = address < 0x78 ? &g_gxState.pnMtx[address / 12].pos.m0[0] : &g_gxState.texMtxs[(address - 0x78) / 12].m0[0];
        changes = load_row(to, vld1q_u8(data));
        changes = vorrq_u32(changes, load_row(to + 4, vld1q_u8(data + 16)));
        changes = vorrq_u32(changes, load_row(to + 8, vld1q_u8(data + 32)));
    } else if (words == 9 && address >= 0x400 && address < 0x45A && (address - 0x400) % 9 == 0) {
        // Three floats to a row, of which the fourth is not used
        float* const to = &g_gxState.pnMtx[(address - 0x400) / 9].nrm.m0[0];
        const uint8x16_t unused = vdupq_n_u8(0), last = vld1q_u8(data + 20);
        changes = load_row(to, vextq_u8(vextq_u8(unused, vld1q_u8(data), 12), unused, 4));
        changes = vorrq_u32(changes, load_row(to + 4, vextq_u8(vextq_u8(unused, vld1q_u8(data + 12), 12), unused, 4)));
        changes = vorrq_u32(changes, load_row(to + 8, vextq_u8(last, unused, 4)));
    } else {
        return false;
    }
    const uint32x2_t any = vorr_u32(vget_low_u32(changes), vget_high_u32(changes));
    if ((vget_lane_u32(any, 0) | vget_lane_u32(any, 1)) != 0) {
        g_gxState.dirty |= DirtyUniform;
    }
    return true;
}

}  // namespace

uint32_t vertex_size(GXVtxFmt format) noexcept {
    if (g_gxState.lastVtxFmt == format) {
        return g_gxState.lastVtxSize;
    }
    uint32_t size = 0;
    for (int i = GX_VA_PNMTXIDX; i <= GX_VA_TEX7; ++i) {
        const auto attribute = GXAttr(i);
        const VtxAttrFmt& layout = g_gxState.vtxFmts[format].attrs[i];
        const bool threeIndices = i == GX_VA_NRM && layout.cnt == GX_NRM_NBT3;
        switch (g_gxState.vtxDesc[i]) {
        case GX_NONE:
            break;
        case GX_DIRECT:
            size += comp_type_size(attribute, layout.type) * comp_cnt_count(attribute, layout.cnt);
            break;
        case GX_INDEX8:
            size += threeIndices ? 3 : 1;
            break;
        case GX_INDEX16:
            size += threeIndices ? 6 : 2;
            break;
        }
    }
    g_gxState.lastVtxFmt = format;
    g_gxState.lastVtxSize = uint16_t(size);
    return size;
}

ReadResult read_commands(const uint8_t* data, uint32_t size) noexcept {
    ByteReader reader{data, size};
    for (;;) {
        reader.skip(size_t(skip_known(data + reader.offset(), data + size) - (data + reader.offset())));
        if (reader.empty()) {
            break;
        }
        const uint8_t command = reader.read<uint8_t>();
        const uint8_t opcode = command & GX_OPCODE_MASK;
        if (command >= 0x80) {
            const uint32_t count = reader.read<uint16_t>();
            readDraw(command, count, reader);
            continue;
        }
        switch (opcode) {
        case GX_NOP:
            reader.skip(size_t(skip_nops(data + reader.offset(), data + size) - (data + reader.offset())));
            break;
        case GX_LOAD_BP_REG & GX_OPCODE_MASK: {
            const uint32_t value = reader.read<uint32_t>();
            write_register(value);
            if (value >> 24 == GX_BP_REG_DRAWDONE) {
                return {uint32_t(reader.offset()), true};
            }
            break;
        }
        case GX_LOAD_CP_REG: {
            const uint8_t address = reader.read<uint8_t>();
            fifo::handle_cp(address, reader.read<uint32_t>());
            break;
        }
        case GX_LOAD_XF_REG: {
            const uint8_t* const at = data + reader.offset() - 1;
            if (const uint32_t lights = uint32_t(read_lights(at, data + size) - at); lights != 0) {
                reader.skip(lights - 1);
                break;
            }
            const uint32_t header = reader.read<uint32_t>();
            const uint32_t words = (header >> 16) + 1;
            const auto values = reader.take(words * 4);
            if (!load_matrix(uint16_t(header), values.data(), words) && !registers_known(uint16_t(header), values.data(), words)) {
                fifo::handle_xf(uint16_t(header), values);
            }
            break;
        }
        case GX_LOAD_INDX_A:
        case GX_LOAD_INDX_B:
        case GX_LOAD_INDX_C:
        case GX_LOAD_INDX_D:
            readIndexedLoad(opcode, reader);
            break;
        case GX_CMD_CALL_DL:
            reader.skip(8);
            break;
        case GX_CMD_INVL_VC:
            g_gxState.dirty |= DirtyImmediates;  // the game changed the arrays in place
            break;
        case GX_AURORA:
            readAurora(reader);
            break;
        default:
            Log.fatal("unknown command 0x{:02X} at {} of {}", command, reader.offset() - 1, size);
        }
    }
    return {size, false};
}

}  // namespace vita::gx
