#include "mesh.hpp"

#include <dolphin/gx/GXAurora.h>

#include <algorithm>
#include <cstring>
#include <unordered_map>

#include "command_reader.hpp"
#include "device.hpp"
#include "gx/gx.hpp"
#include "internal.hpp"
#include "triangles.hpp"

namespace vita::gx {
namespace {

using namespace aurora::gx;

constexpr aurora::Module Log{"mesh"};
constexpr uint32_t MaxVertices = 65536;  // for indices of 16 bits
constexpr uint32_t FramesToKeep = 900, AgePeriod = 60;

std::unordered_map<uint32_t, Shape> s_shapes;  // by the number of the display list
MeshMemory s_memory{};

uint32_t mesh_bytes(const Mesh& mesh) {
    return mesh.vertexCount * mesh.source.layout.stride + mesh.indexCount * sizeof(uint16_t);
}

struct ListDraw {
    GXPrimitive primitive;
    GXVtxFmt format;
    uint32_t vertexCount;
    const uint8_t* vertices;
    const uint8_t* indices = nullptr;  // of 16 bits, not aligned
    uint32_t indexCount = 0;
};

/** Calls `each` for the draws of a list. False if there is anything else in it. */
template <typename Each>
bool read_draws(const ShapeList& list, Each&& each) {
    const uint8_t* at = list.data;
    const uint8_t* const end = at + list.size;
    const auto left = [&] { return uint32_t(end - at); };
    const auto half = [](const uint8_t* p) { return uint32_t(p[0] << 8 | p[1]); };
    while (at < end) {
        const uint8_t command = *at++;
        if (command == GX_NOP) {
            continue;
        }
        ListDraw draw{};
        if (command == GX_AURORA) {
            if (left() < 9 || half(at) != GX_AURORA_DRAW_INDEXED) {
                return false;
            }
            draw.primitive = GX_TRIANGLES;
            draw.format = GXVtxFmt(at[2] & GX_VAT_MASK);
            draw.vertexCount = half(at + 3);
            draw.indexCount = half(at + 5) << 16 | half(at + 7);
            at += 9;
            if (draw.indexCount > left() / 2) {
                return false;
            }
            draw.indices = at;
            at += draw.indexCount * 2;
        } else if (command >= GX_QUADS && command < GX_LINES && left() >= 2) {
            draw.primitive = GXPrimitive(command & GX_OPCODE_MASK);
            draw.format = GXVtxFmt(command & GX_VAT_MASK);
            draw.vertexCount = half(at);
            at += 2;
        } else {
            return false;
        }
        draw.vertices = at;
        const uint32_t bytes = draw.vertexCount * vertex_size(draw.format);
        if (bytes > left()) {
            return false;
        }
        at += bytes;
        if (!each(draw)) {
            return false;
        }
    }
    return true;
}

void examine(Shape& shape, const ShapeList& list) {
    bool first = true;
    shape.usable = read_draws(list, [&](const ListDraw& draw) {
        if (first) {
            first = false;
            shape.format = draw.format;
            shape.vertexSize = vertex_size(draw.format);
        }
        shape.vertexCount += draw.vertexCount;
        shape.indexCount += draw.indices != nullptr ? draw.indexCount / 3 * 3 : triangle_indices(draw.primitive, draw.vertexCount);
        return draw.format == shape.format;
    });
}

/** Gives vertices that are the same byte for byte the same number. The memory stays for the next mesh. */
class VertexSet {
public:
    void start(uint32_t size, uint32_t most) {
        mSize = size;
        mCount = 0;
        uint32_t places = 64;
        while (places < most * 2) {
            places *= 2;
        }
        mMask = places - 1;
        mPlaces.assign(places, 0);
        mVertices.resize(size_t(most) * size + sizeof(uint32_t));
    }

    uint32_t add(const uint8_t* vertex) {
        uint8_t* const next = mVertices.data() + size_t(mCount) * mSize;
        uint32_t hash = 0;
        uint32_t i = 0;
        for (; i + 4 <= mSize; i += 4) {
            uint32_t word;
            std::memcpy(&word, vertex + i, 4);
            std::memcpy(next + i, &word, 4);
            hash = (hash ^ word) * 0x9E3779B1u;
            hash ^= hash >> 15;
        }
        for (; i < mSize; i++) {
            next[i] = vertex[i];
            hash = (hash ^ vertex[i]) * 0x9E3779B1u;
        }
        hash ^= hash >> 13;
        for (uint32_t place = hash & mMask;; place = (place + 1) & mMask) {
            const uint32_t number = mPlaces[place];
            if (number == 0) {
                mPlaces[place] = ++mCount;
                return mCount - 1;
            }
            if (same(mVertices.data() + size_t(number - 1) * mSize, next)) {
                return number - 1;
            }
        }
    }

    uint32_t count() const { return mCount; }
    const uint8_t* data() const { return mVertices.data(); }

private:
    bool same(const uint8_t* a, const uint8_t* b) const {
        uint32_t i = 0;
        for (; i + 4 <= mSize; i += 4) {
            uint32_t x, y;
            std::memcpy(&x, a + i, 4);
            std::memcpy(&y, b + i, 4);
            if (x != y) {
                return false;
            }
        }
        for (; i < mSize; i++) {
            if (a[i] != b[i]) {
                return false;
            }
        }
        return true;
    }

    uint32_t mSize = 0, mCount = 0, mMask = 0;
    std::vector<uint32_t> mPlaces;  // number of a vertex plus one
    std::vector<uint8_t> mVertices;
};

void build(Mesh& mesh, const Shape& shape, const ShapeList& list, const DrawState& state) {
    static VertexSet vertices;
    static std::vector<uint32_t> numbers;
    static std::vector<uint16_t> indices, triangles;
    vertices.start(shape.vertexSize, shape.vertexCount);
    indices.resize(shape.indexCount);
    uint16_t* last = indices.data();
    read_draws(list, [&](const ListDraw& draw) {
        numbers.resize(draw.vertexCount);
        for (uint32_t i = 0; i < draw.vertexCount; i++) {
            numbers[i] = vertices.add(draw.vertices + i * shape.vertexSize);
        }
        if (draw.indices != nullptr) {
            triangles.resize(draw.indexCount / 3 * 3);
            for (size_t i = 0; i < triangles.size(); i++) {
                uint16_t index;
                std::memcpy(&index, draw.indices + i * 2, sizeof index);
                triangles[i] = index < numbers.size() ? uint16_t(numbers[index]) : 0;
            }
        } else {
            triangles.resize(triangle_indices(draw.primitive, draw.vertexCount));
            write_triangles(draw.primitive, draw.vertexCount, triangles.data(), [&](uint32_t i) { return uint16_t(numbers[i]); });
        }
        for (size_t i = 0; i < triangles.size(); i += 3) {
            const uint16_t a = triangles[i], b = triangles[i + 1], c = triangles[i + 2];
            last[0] = a;
            last[1] = b;
            last[2] = c;
            last += a != b && b != c && a != c ? 3 : 0;
        }
        return true;
    });
    indices.resize(size_t(last - indices.data()));
    if (vertices.count() > MaxVertices || indices.empty()) {
        return;
    }
    mesh.vertexCount = vertices.count();
    mesh.indexCount = uint32_t(indices.size());
    uint8_t* const memory = allocate_texture_memory(mesh_bytes(mesh));
    if (memory == nullptr) {
        Log.error("no memory for {} vertices", mesh.vertexCount);
        return;
    }
    VertexDecoder decoder;
    decoder.prepare(shape.format, state, mesh.source.layout);
    const uint32_t vertexBytes = mesh.vertexCount * mesh.source.layout.stride;
    if (has_only_places(mesh.source.layout)) {
        static std::vector<uint8_t> places;  // the memory of the GPU is slow to read
        places.resize(vertexBytes);
        decoder.decode(vertices.data(), shape.vertexSize, mesh.vertexCount, places.data());
        mesh.boxes = find_boxes(mesh.source.layout, places.data(), mesh.vertexCount);
        std::memcpy(memory, places.data(), vertexBytes);
    } else {
        decoder.decode(vertices.data(), shape.vertexSize, mesh.vertexCount, memory);
    }
    uint8_t* const end = memory + vertexBytes;
    std::memcpy(end, indices.data(), indices.size() * sizeof(uint16_t));
    mesh.vertices = memory;
    mesh.indices = reinterpret_cast<const uint16_t*>(end);
    s_memory.count++;
    s_memory.bytes += mesh_bytes(mesh);
}

bool same_source(const Mesh::Source& a, const Mesh::Source& b) {
    return a.layout.stride == b.layout.stride && a.layout.count == b.layout.count &&
           std::memcmp(a.layout.fields.data(), b.layout.fields.data(), a.layout.count * sizeof(VertexField)) == 0 &&
           a.pickedMatrix == b.pickedMatrix && a.arrays == b.arrays;
}

/** Those that may wait take no more than about 2 ms of a picture. */
bool is_time_for(uint32_t listBytes) {
    static uint32_t frame = 0, bytes = 0;
    if (frame != frame_number()) {
        frame = frame_number();
        bytes = 0;
    }
    if (bytes != 0 && bytes + listBytes > 8 * 1024) {
        return false;
    }
    bytes += listBytes;
    return true;
}

}  // namespace

Shape* find_shape(const ShapeList& list) noexcept {
    const auto [it, isNew] = s_shapes.try_emplace(list.number);
    Shape& shape = it->second;
    if (isNew) {
        examine(shape, list);
    }
    shape.lastFrame = frame_number();
    return shape.usable && shape.vertexSize == vertex_size(shape.format) ? &shape : nullptr;
}

FoundMesh find_mesh(Shape& shape, const ShapeList& list, const DrawState& state, const VertexLayout& layout, bool mayWait) noexcept {
    Mesh::Source source{layout, {state.vertex->pickedMatrix[0], state.vertex->pickedMatrix[1], state.vertex->pickedMatrix[2]}, {}};
    for (uint32_t i = GX_VA_POS; i <= GX_VA_TEX7; i++) {
        const GXAttrType type = g_gxState.vtxDesc[i];
        source.arrays[i - GX_VA_POS] = type == GX_INDEX8 || type == GX_INDEX16 ? g_gxState.arrays[i].data : nullptr;
    }
    const auto found = std::find_if(shape.meshes.begin(), shape.meshes.end(), [&](const Mesh& mesh) { return same_source(mesh.source, source); });
    if (found != shape.meshes.end()) {
        return {found->vertices != nullptr ? &*found : nullptr, false, false};
    }
    if (mayWait && !is_time_for(list.size)) {
        return {nullptr, false, true};
    }
    Mesh& mesh = shape.meshes.emplace_back();
    mesh.source = source;
    build(mesh, shape, list, state);
    return {mesh.vertices != nullptr ? &mesh : nullptr, true, false};
}

void age_meshes() noexcept {
    const uint32_t now = frame_number();
    if (now % AgePeriod != 0) {
        return;
    }
    std::erase_if(s_shapes, [&](const auto& entry) {
        const Shape& shape = entry.second;
        if (now - shape.lastFrame < FramesToKeep) {
            return false;
        }
        for (const Mesh& mesh : shape.meshes) {
            if (mesh.vertices != nullptr) {
                s_memory.count--;
                s_memory.bytes -= mesh_bytes(mesh);
                release_texture_memory(const_cast<uint8_t*>(mesh.vertices));
            }
        }
        return true;
    });
}

MeshMemory mesh_memory() noexcept {
    return s_memory;
}

}  // namespace vita::gx
