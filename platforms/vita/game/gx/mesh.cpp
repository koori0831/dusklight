#include "mesh.hpp"

#include <dolphin/gx/GXAurora.h>

#include <algorithm>
#include <cstring>
#include <unordered_map>

#include <xxhash.h>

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

/** The arrays that the game computes are in the byte order of the console, those from the disc are not. */
bool has_changing_arrays() {
    for (uint32_t i = GX_VA_POS; i <= GX_VA_TEX7; i++) {
        const GXAttrType type = g_gxState.vtxDesc[i];
        if ((type == GX_INDEX8 || type == GX_INDEX16) && g_gxState.arrays[i].le) {
            return true;
        }
    }
    return false;
}

/** Gives vertices that are the same byte for byte the same number. */
class VertexSet {
public:
    VertexSet(uint32_t size, uint32_t most) : mSize(size) {
        uint32_t places = 64;
        while (places < most * 2) {
            places *= 2;
        }
        mPlaces.assign(places, 0);
        mVertices.reserve(size_t(most) * size);
    }

    uint32_t add(const uint8_t* vertex) {
        const uint32_t mask = uint32_t(mPlaces.size()) - 1;
        for (uint32_t place = uint32_t(XXH3_64bits(vertex, mSize)) & mask;; place = (place + 1) & mask) {
            uint32_t& number = mPlaces[place];
            if (number == 0) {
                mVertices.insert(mVertices.end(), vertex, vertex + mSize);
                number = ++mCount;
                return mCount - 1;
            }
            if (std::memcmp(mVertices.data() + size_t(number - 1) * mSize, vertex, mSize) == 0) {
                return number - 1;
            }
        }
    }

    uint32_t count() const { return mCount; }
    const uint8_t* data() const { return mVertices.data(); }

private:
    uint32_t mSize, mCount = 0;
    std::vector<uint32_t> mPlaces;  // number of a vertex plus one
    std::vector<uint8_t> mVertices;
};

void build(Mesh& mesh, const Shape& shape, const ShapeList& list, const DrawState& state) {
    VertexSet vertices(shape.vertexSize, shape.vertexCount);
    std::vector<uint32_t> numbers;
    std::vector<uint16_t> indices, triangles;
    indices.reserve(shape.indexCount);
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
            if (a != b && b != c && a != c) {
                indices.insert(indices.end(), {a, b, c});
            }
        }
        return true;
    });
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
    decoder.decode(vertices.data(), shape.vertexSize, mesh.vertexCount, memory);
    uint8_t* const end = memory + mesh.vertexCount * mesh.source.layout.stride;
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

}  // namespace

Shape* find_shape(const ShapeList& list) noexcept {
    if (has_changing_arrays()) {
        return nullptr;
    }
    const auto [it, isNew] = s_shapes.try_emplace(list.number);
    Shape& shape = it->second;
    if (isNew) {
        examine(shape, list);
    }
    shape.lastFrame = frame_number();
    return shape.usable && shape.vertexSize == vertex_size(shape.format) ? &shape : nullptr;
}

const Mesh* find_mesh(Shape& shape, const ShapeList& list, const DrawState& state, const VertexLayout& layout, bool& isNew) noexcept {
    Mesh::Source source{layout, {state.pickedMatrix[0], state.pickedMatrix[1], state.pickedMatrix[2]}, {}};
    for (uint32_t i = GX_VA_POS; i <= GX_VA_TEX7; i++) {
        const GXAttrType type = g_gxState.vtxDesc[i];
        source.arrays[i - GX_VA_POS] = type == GX_INDEX8 || type == GX_INDEX16 ? g_gxState.arrays[i].data : nullptr;
    }
    const auto found = std::find_if(shape.meshes.begin(), shape.meshes.end(), [&](const Mesh& mesh) { return same_source(mesh.source, source); });
    isNew = found == shape.meshes.end();
    if (!isNew) {
        return found->vertices != nullptr ? &*found : nullptr;
    }
    Mesh& mesh = shape.meshes.emplace_back();
    mesh.source = source;
    build(mesh, shape, list, state);
    return mesh.vertices != nullptr ? &mesh : nullptr;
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
