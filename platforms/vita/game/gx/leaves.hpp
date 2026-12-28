#pragma once
/**
 * Grass and flowers. The game says where each one is and which color it has, and only here do vertices come of it.
 * As vertices of the command stream they were half of all that the game sent in a frame.
 */
#include <dolphin/gx.h>
#include <dolphin/mtx.h>

#include <cstdint>
#include <vector>

#include <arm_neon.h>

#include "helpers/batch.hpp"
#include "vertex_decode.hpp"

namespace vita::gx {

/** One of them in the command stream. */
struct Leaf {
    float matrix[3][4];
    uint32_t color;  // as the bytes of a GXColor
};

struct LeafCall {
    const batch::LeafTemplate* shape;
    const Vec* positions;
    const GXColor* alphas;  // colors that the alpha of each vertex comes from, or null
    const uint8_t* leaves;  // Leaf, not aligned
    uint32_t count;
};

/** The vertices of one leaf as the GPU reads them, still without their places and colors. */
class LeafMold {
public:
    /** With the arrays of the present state, and after `decoder.prepare` with this layout. */
    void prepare(const LeafCall& call, const VertexDecoder& decoder, const VertexLayout& layout, uint32_t vertexSize) noexcept;

    uint32_t vertices() const noexcept { return uint32_t(mVertices.size()); }
    const std::vector<uint16_t>& indices() const noexcept { return mIndices; }

    /** The vertices of `count` leaves from `first` on. `out` may be memory that is slow to read. */
    void write(const LeafCall& call, uint32_t first, uint32_t count, uint8_t* out) noexcept;

private:
    struct Vertex {
        batch::LeafTemplate::Vtx source;
        uint8_t place;   // in mPlaces
        uint32_t alpha;  // in its place in the color
    };

    void find_vertices(const batch::LeafTemplate& shape);

    batch::LeafTemplate mShape;  // that the vertices and the indices belong to
    std::vector<Vertex> mVertices;
    std::vector<uint16_t> mIndices;
    std::vector<uint8_t> mBytes;
    uint32_t mStride = 0, mColor = 0;  // where the color is in a vertex
    bool mHasColor = false;
    float32x4_t mPlaces[batch::LeafTemplate::kMaxPosRefs];
};

}  // namespace vita::gx
