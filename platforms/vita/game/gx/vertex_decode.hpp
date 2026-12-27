#pragma once
/** The vertices of the command stream, with their indices into arrays, as plain vertices for the GPU. */
#include <psp2/gxm.h>

#include <array>
#include <cstdint>

#include "draw.hpp"
#include "draw_state.hpp"

namespace vita::gx {

struct VertexField {
    uint8_t name;        // in AttributeNames
    uint8_t offset;
    uint8_t format;      // SceGxmAttributeFormat
    uint8_t components;
};

struct VertexLayout {
    uint32_t stride = 0, count = 0;
    std::array<VertexField, 16> fields{};
};

/** The fields that the vertex program of the key reads. */
VertexLayout vertex_layout(const VertexKey& key) noexcept;

class VertexDecoder {
public:
    /** Looks up what the state says about the vertices. Again after every change of the state. */
    void prepare(GXVtxFmt format, const DrawState& state, const VertexLayout& layout) noexcept;

    /** Writes `count` vertices to `out`, which may be memory that is slow to read. */
    void decode(const uint8_t* vertices, uint32_t vertexSize, uint32_t count, uint8_t* out) const noexcept;

private:
    struct Column;
    using Convert = void (*)(const Column&, const uint8_t* const*, uint32_t, uint8_t*, uint32_t);

    struct Column {
        Convert convert = nullptr;  // null: the vertices do not have the field
        uint8_t indexBytes = 0;     // 0: the data is in the vertex itself
        uint8_t offset = 0;         // in the vertex of the stream
        uint8_t target = 0, targetBytes = 0;
        const uint8_t* array = nullptr;
        uint32_t stride = 0, size = 0;
        float scale = 1;
    };

    void add(GXAttr attribute, GXVtxFmt format, const VertexField& field, uint32_t part, uint32_t components) noexcept;
    static Convert converter(GXCompType type, uint32_t components, uint32_t wanted, bool little) noexcept;

    std::array<Column, 24> mColumns{};
    std::array<uint8_t, GX_VA_MAX_ATTR> mOffsets{};
    uint32_t mCount = 0, mStride = 0;
};

}  // namespace vita::gx
