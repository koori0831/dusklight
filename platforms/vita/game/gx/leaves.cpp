#include "leaves.hpp"

#include <algorithm>
#include <cstring>

#include "copy.hpp"
#include "internal.hpp"

namespace vita::gx {
namespace {

constexpr aurora::Module Log{"leaves"};
constexpr uint8_t Color0 = 4;  // the names of the fields, see AttributeNames

using Source = batch::LeafTemplate::Vtx;

bool same(const Source& a, const Source& b) { return std::memcmp(&a, &b, sizeof a) == 0; }

}  // namespace

/** The shape has three vertices for every triangle, of which most are the same as others. */
void LeafMold::find_vertices(const batch::LeafTemplate& shape) {
    mShape = shape;
    mVertices.clear();
    mIndices.clear();
    for (uint32_t i = 0; i < shape.vtxCount; i++) {
        const Source& source = shape.vtx[i];
        const auto found = std::find_if(mVertices.begin(), mVertices.end(), [&](const Vertex& each) { return same(each.source, source); });
        mIndices.push_back(uint16_t(found - mVertices.begin()));
        if (found == mVertices.end()) {
            const auto* const place = std::find(shape.posRefs, shape.posRefs + shape.posRefCount, source.pos);
            mVertices.push_back({source, uint8_t(place - shape.posRefs), 0});
        }
    }
}

void LeafMold::prepare(const LeafCall& call, const VertexDecoder& decoder, const VertexLayout& layout, uint32_t vertexSize) noexcept {
    const batch::LeafTemplate& shape = *call.shape;
    if (shape.vtxCount != mShape.vtxCount || std::memcmp(shape.vtx, mShape.vtx, shape.vtxCount * sizeof(Source)) != 0) {
        find_vertices(shape);
    }
    // The place, the index of a normal, the color, and the index of a texture coordinate. A color of its own
    // comes behind the index of one that belongs to the shape.
    const bool hasBoth = call.alphas == nullptr;
    const uint32_t size = 12 + 1 + (hasBoth ? 1 : 0) + 4 + 1;
    AURORA_ASSERT(size == vertexSize, "leaves with vertices of {} bytes", vertexSize);
    std::vector<uint8_t> raw(size * vertices());
    uint8_t* out = raw.data();
    for (Vertex& vertex : mVertices) {
        out[12] = vertex.source.nrm;
        if (hasBoth) {
            out[13] = vertex.source.clr;
        }
        out[size - 1] = vertex.source.tex;
        vertex.alpha = hasBoth ? 0 : uint32_t(call.alphas[vertex.source.clr].a) << 24;
        out += size;
    }
    mStride = layout.stride;
    mBytes.resize(mStride * vertices());
    decoder.decode(raw.data(), size, vertices(), mBytes.data());

    const uint8_t name = hasBoth ? Color0 + 1 : Color0;
    const auto* const end = layout.fields.data() + layout.count;
    const auto* const color = std::find_if(layout.fields.data(), end, [&](const VertexField& each) { return each.name == name; });
    mHasColor = color != end;
    mColor = mHasColor ? color->offset : 0;
}

void LeafMold::write(const LeafCall& call, uint32_t first, uint32_t count, uint8_t* out) noexcept {
    const uint8_t* leaf = call.leaves + first * sizeof(Leaf);
    const uint32_t bytes = uint32_t(mBytes.size());
    for (uint32_t i = 0; i < count; i++, leaf += sizeof(Leaf), out += bytes) {
        const auto row = [&](uint32_t number) { return vreinterpretq_f32_u8(vld1q_u8(leaf + number * 16)); };
        // The columns of the matrix
        const float32x4x2_t low = vtrnq_f32(row(0), row(1)), high = vtrnq_f32(row(2), vdupq_n_f32(0));
        const float32x4_t x = vcombine_f32(vget_low_f32(low.val[0]), vget_low_f32(high.val[0]));
        const float32x4_t y = vcombine_f32(vget_low_f32(low.val[1]), vget_low_f32(high.val[1]));
        const float32x4_t z = vcombine_f32(vget_high_f32(low.val[0]), vget_high_f32(high.val[0]));
        const float32x4_t origin = vcombine_f32(vget_high_f32(low.val[1]), vget_high_f32(high.val[1]));
        for (uint32_t p = 0; p < mShape.posRefCount; p++) {
            const Vec& from = call.positions[mShape.posRefs[p]];
            mPlaces[p] = vmlaq_n_f32(vmlaq_n_f32(vmlaq_n_f32(origin, x, from.x), y, from.y), z, from.z);
        }
        uint32_t color;
        std::memcpy(&color, leaf + offsetof(Leaf, color), sizeof color);
        const uint32_t shared = call.alphas != nullptr ? color & 0xFFFFFF : color;
        uint8_t* to = mBytes.data();
        for (const Vertex& vertex : mVertices) {
            const float32x4_t place = mPlaces[vertex.place];
            vst1_u8(to, vreinterpret_u8_f32(vget_low_f32(place)));
            const float depth = vgetq_lane_f32(place, 2);
            std::memcpy(to + 8, &depth, sizeof depth);
            if (mHasColor) {
                const uint32_t own = shared | vertex.alpha;
                std::memcpy(to + mColor, &own, sizeof own);
            }
            to += mStride;
        }
        copy_words(out, mBytes.data(), bytes);
    }
}

}  // namespace vita::gx
