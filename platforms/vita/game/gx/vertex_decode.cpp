#include "vertex_decode.hpp"

#include <algorithm>
#include <bit>
#include <cstring>

#include "copy.hpp"
#include "gx/gx.hpp"
#include "internal.hpp"

namespace vita::gx {
namespace {

using namespace aurora::gx;

constexpr uint32_t Batch = 64;  // vertices at a time, so that the work stays in the cache
constexpr uint32_t MaxStride = 128;

enum Name : uint8_t { Position, Normal, Binormal, Tangent, Color0, Color1, Uv0, Matrices = 14 };

template <typename T>
struct Raw {
    using Bits = std::conditional_t<sizeof(T) == 1, uint8_t, std::conditional_t<sizeof(T) == 2, uint16_t, uint32_t>>;
};

template <typename T, bool Little>
float read(const uint8_t* p) {
    typename Raw<T>::Bits bits;
    std::memcpy(&bits, p, sizeof bits);
    if constexpr (sizeof(T) > 1 && !Little) {
        bits = std::byteswap(bits);
    }
    return float(std::bit_cast<T>(bits));
}

/** `Have` numbers of a type to `Want` floats. */
template <typename T, bool Little, uint32_t Have, uint32_t Want, typename Column>
void convert_floats(const Column& column, const uint8_t* const* in, uint32_t count, uint8_t* out, uint32_t stride) {
    const float scale = column.scale;
    for (uint32_t i = 0; i < count; i++, out += stride) {
        float values[Want];
        for (uint32_t c = 0; c < Want; c++) {
            if (c >= Have) {
                values[c] = 0;
            } else if constexpr (std::is_same_v<T, float>) {
                values[c] = read<T, Little>(in[i] + c * sizeof(T));
            } else {
                values[c] = read<T, Little>(in[i] + c * sizeof(T)) * scale;
            }
        }
        std::memcpy(out, values, sizeof values);
    }
}

/** One number of each vertex. Returns its size. */
template <typename T>
uint32_t clear(uint8_t* out, uint32_t count, uint32_t stride) {
    for (uint32_t i = 0; i < count; i++, out += stride) {
        *reinterpret_cast<T*>(out) = 0;
    }
    return sizeof(T);
}

uint32_t color_of(GXCompType type, const uint8_t* p, bool little) {
    const auto half = [&] { return little ? uint32_t(p[0] | p[1] << 8) : uint32_t(p[0] << 8 | p[1]); };
    const auto pack = [](uint32_t r, uint32_t g, uint32_t b, uint32_t a) { return r | g << 8 | b << 16 | a << 24; };
    const auto six = [](uint32_t v) { return v << 2 | v >> 4; };
    const auto five = [](uint32_t v) { return v << 3 | v >> 2; };
    switch (int(type)) {
    case GX_RGB565: {
        const uint32_t v = half();
        return pack(five(v >> 11), six(v >> 5 & 63), five(v & 31), 255);
    }
    case GX_RGB8:
    case GX_RGBX8:
        return pack(p[0], p[1], p[2], 255);
    case GX_RGBA4: {
        const uint32_t v = half();
        return pack((v >> 12) * 17, (v >> 8 & 15) * 17, (v >> 4 & 15) * 17, (v & 15) * 17);
    }
    case GX_RGBA6: {
        const uint32_t v = uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | p[2];
        return pack(six(v >> 18), six(v >> 12 & 63), six(v >> 6 & 63), six(v & 63));
    }
    default:
        return pack(p[0], p[1], p[2], p[3]);
    }
}

template <int Type, bool Little, typename Column>
void convert_colors(const Column&, const uint8_t* const* in, uint32_t count, uint8_t* out, uint32_t stride) {
    for (uint32_t i = 0; i < count; i++, out += stride) {
        const uint32_t color = color_of(GXCompType(Type), in[i], Little);
        std::memcpy(out, &color, sizeof color);
    }
}

template <typename Column>
void convert_byte(const Column&, const uint8_t* const* in, uint32_t count, uint8_t* out, uint32_t stride) {
    for (uint32_t i = 0; i < count; i++, out += stride) {
        *out = *in[i];
    }
}

/** Texture matrix numbers start at 30, after those for positions. */
template <typename Column>
void convert_texture_matrix(const Column&, const uint8_t* const* in, uint32_t count, uint8_t* out, uint32_t stride) {
    for (uint32_t i = 0; i < count; i++, out += stride) {
        const uint8_t row = *in[i];
        *out = row >= GX_TEXMTX0 && row < GX_IDENTITY ? uint8_t(row - GX_TEXMTX0) : 0;
    }
}

}  // namespace

VertexLayout vertex_layout(const VertexKey& key) noexcept {
    VertexLayout layout;
    const auto add = [&](uint8_t name, SceGxmAttributeFormat format, uint8_t components, uint32_t bytes) {
        layout.fields[layout.count++] = {name, uint8_t(layout.stride), uint8_t(format), components};
        layout.stride += bytes;
    };
    add(Position, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 12);
    if (key.normal != 0) {
        add(Normal, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 12);
    }
    if (key.normal == 2) {
        add(Binormal, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 12);
        add(Tangent, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 12);
    }
    if (key.color0 != 0) {
        add(Color0, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 4);
    }
    if (key.color1 != 0) {
        add(Color1, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 4);
    }
    for (uint32_t i = 0; i < 8; i++) {
        if (key.uvs >> i & 1) {
            add(uint8_t(Uv0 + i), SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 8);
        }
    }
    bool picks = key.palette != 0;
    for (uint32_t i = 0; i < key.coords; i++) {
        picks |= key.coord[i].matrix == 2;
    }
    if (picks) {
        add(Matrices, SCE_GXM_ATTRIBUTE_FORMAT_U8, 4, 4);
    }
    return layout;
}

VertexDecoder::Convert VertexDecoder::converter(GXCompType type, uint32_t have, uint32_t want, bool little) noexcept {
    const auto pick = [&]<typename T>() -> Convert {
        const auto counted = [&]<bool Little>() -> Convert {
            if (want == 3) {
                return have >= 3 ? &convert_floats<T, Little, 3, 3, Column> : &convert_floats<T, Little, 2, 3, Column>;
            }
            return have >= 2 ? &convert_floats<T, Little, 2, 2, Column> : &convert_floats<T, Little, 1, 2, Column>;
        };
        return little ? counted.template operator()<true>() : counted.template operator()<false>();
    };
    switch (type) {
    case GX_U8:
        return pick.template operator()<uint8_t>();
    case GX_S8:
        return pick.template operator()<int8_t>();
    case GX_U16:
        return pick.template operator()<uint16_t>();
    case GX_S16:
        return pick.template operator()<int16_t>();
    default:
        return pick.template operator()<float>();
    }
}

void VertexDecoder::add(GXAttr attribute, GXVtxFmt format, const VertexField& field, uint32_t part, uint32_t components) noexcept {
    Column& column = mColumns[mCount++];
    column = {};
    column.target = field.offset;
    column.targetBytes = uint8_t(components * 4);
    const GXAttrType source = g_gxState.vtxDesc[attribute];
    if (source == GX_NONE) {
        return;
    }
    const VtxAttrFmt& type = g_gxState.vtxFmts[format].attrs[attribute];
    column.offset = mOffsets[attribute];
    bool little = false;
    uint32_t within = 0;
    const uint32_t size = comp_type_size(attribute, type.type);
    if (attribute == GX_VA_NRM && part != 0) {
        if (type.cnt == GX_NRM_XYZ) {
            return;
        }
        within = part * 3 * size;
    }
    if (source == GX_DIRECT) {
        column.offset = uint8_t(column.offset + within);
    } else {
        const AttrArray& array = g_gxState.arrays[attribute];
        if (array.data == nullptr) {
            return;
        }
        column.indexBytes = source == GX_INDEX8 ? 1 : 2;
        if (type.cnt == GX_NRM_NBT3 && attribute == GX_VA_NRM) {
            column.offset = uint8_t(column.offset + part * column.indexBytes);
        }
        column.array = static_cast<const uint8_t*>(array.data) + within;
        column.stride = array.stride;
        column.size = array.size > within ? array.size - within : 0;
        little = array.le;
    }
    if (attribute == GX_VA_CLR0 || attribute == GX_VA_CLR1) {
        column.targetBytes = 4;
        const auto pick = [&]<int Type>() -> Convert {
            return little ? &convert_colors<Type, true, Column> : &convert_colors<Type, false, Column>;
        };
        switch (int(type.type)) {
        case GX_RGB565:
            column.convert = pick.template operator()<GX_RGB565>();
            break;
        case GX_RGB8:
        case GX_RGBX8:
            column.convert = pick.template operator()<GX_RGB8>();
            break;
        case GX_RGBA4:
            column.convert = pick.template operator()<GX_RGBA4>();
            break;
        case GX_RGBA6:
            column.convert = pick.template operator()<GX_RGBA6>();
            break;
        default:
            column.convert = pick.template operator()<GX_RGBA8>();
            break;
        }
        return;
    }
    if (attribute == GX_VA_NRM) {
        // The scale of normals is fixed.
        column.scale = type.type == GX_S8 || type.type == GX_U8 ? 1.0f / 64 : 1.0f / 16384;
    } else {
        column.scale = 1.0f / float(1u << (type.frac & 31));
    }
    const uint32_t have = attribute == GX_VA_NRM ? 3 : comp_cnt_count(attribute, type.cnt);
    column.convert = converter(type.type, have, components, little);
}

void VertexDecoder::prepare(GXVtxFmt format, const DrawState& state, const VertexLayout& layout) noexcept {
    uint32_t offset = 0;
    for (int i = GX_VA_PNMTXIDX; i <= GX_VA_TEX7; i++) {
        const auto attribute = GXAttr(i);
        mOffsets[size_t(i)] = uint8_t(offset);
        const VtxAttrFmt& type = g_gxState.vtxFmts[format].attrs[i];
        const uint32_t indices = i == GX_VA_NRM && type.cnt == GX_NRM_NBT3 ? 3 : 1;
        switch (g_gxState.vtxDesc[i]) {
        case GX_NONE:
            break;
        case GX_DIRECT:
            offset += comp_type_size(attribute, type.type) * comp_cnt_count(attribute, type.cnt);
            break;
        case GX_INDEX8:
            offset += indices;
            break;
        case GX_INDEX16:
            offset += 2 * indices;
            break;
        }
    }
    mCount = 0;
    mStride = layout.stride;
    for (uint32_t f = 0; f < layout.count; f++) {
        const VertexField& field = layout.fields[f];
        switch (field.name) {
        case Position:
            add(GX_VA_POS, format, field, 0, 3);
            break;
        case Normal:
        case Binormal:
        case Tangent:
            add(GX_VA_NRM, format, field, uint32_t(field.name) - Normal, 3);
            break;
        case Color0:
        case Color1:
            add(GXAttr(GX_VA_CLR0 + field.name - Color0), format, field, 0, 1);
            break;
        case Matrices: {
            const auto byte = [&](GXAttr attribute, uint32_t place, Convert convert) {
                Column& column = mColumns[mCount++];
                column = {};
                column.target = uint8_t(field.offset + place);
                column.targetBytes = 1;
                if (attribute <= GX_VA_TEX7MTXIDX && g_gxState.vtxDesc[attribute] != GX_NONE) {
                    column.offset = mOffsets[attribute];
                    column.convert = convert;
                }
            };
            byte(GX_VA_PNMTXIDX, 0, &convert_byte<Column>);
            for (uint32_t i = 0; i < 3; i++) {
                byte(GXAttr(state.vertex->pickedMatrix[i]), i + 1, &convert_texture_matrix<Column>);
            }
            break;
        }
        default:
            add(GXAttr(GX_VA_TEX0 + field.name - Uv0), format, field, 0, 2);
            break;
        }
    }
}

void VertexDecoder::decode(const uint8_t* vertices, uint32_t vertexSize, uint32_t count, uint8_t* out) const noexcept {
    alignas(16) uint8_t buffer[Batch * MaxStride];
    const uint8_t* sources[Batch];
    static constexpr uint8_t Zeros[16]{};
    for (uint32_t done = 0; done < count; done += Batch) {
        const uint32_t now = std::min(Batch, count - done);
        const uint8_t* const first = vertices + done * vertexSize;
        for (uint32_t c = 0; c < mCount; c++) {
            const Column& column = mColumns[c];
            uint8_t* const target = buffer + column.target;
            if (column.convert == nullptr) {
                for (uint32_t byte = 0; byte < column.targetBytes;) {
                    byte += column.targetBytes % 4 == 0 ? clear<uint32_t>(target + byte, now, mStride) : clear<uint8_t>(target + byte, now, mStride);
                }
                continue;
            }
            const uint8_t* from = first + column.offset;
            if (column.indexBytes == 0) {
                for (uint32_t i = 0; i < now; i++, from += vertexSize) {
                    sources[i] = from;
                }
            } else {
                for (uint32_t i = 0; i < now; i++, from += vertexSize) {
                    const uint32_t index = column.indexBytes == 1 ? from[0] : uint32_t(from[0] << 8 | from[1]);
                    const uint32_t offset = index * column.stride;
                    sources[i] = offset < column.size ? column.array + offset : Zeros;
                }
            }
            column.convert(column, sources, now, target, mStride);
        }
        copy_words(out + done * mStride, buffer, now * mStride);
    }
}

}  // namespace vita::gx
