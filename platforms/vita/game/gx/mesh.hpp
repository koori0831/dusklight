#pragma once
/**
 * Display lists of models, kept as meshes in the memory of the GPU. Most of what the game draws never
 * changes: to convert its vertices once saves the largest part of the work of a frame.
 */
#include <cstdint>
#include <vector>

#include "draw_state.hpp"
#include "shadows.hpp"
#include "vertex_decode.hpp"

namespace vita::gx {

/** A display list that holds only draws, see vita/shape_list.hpp. */
struct ShapeList {
    const uint8_t* data;
    uint32_t size, number;
};

struct Mesh {
    /** What the vertices depend on besides the display list. */
    struct Source {
        VertexLayout layout;
        std::array<uint8_t, 4> pickedMatrix;
        std::array<const void*, 12> arrays;  // from GX_VA_POS to GX_VA_TEX7
    } source;
    const uint8_t* vertices = nullptr;  // null if there was no memory
    const uint16_t* indices = nullptr;
    uint32_t vertexCount = 0, indexCount = 0;
    std::vector<MatrixBox> boxes;  // only of those that can be in the picture of a shadow
};

struct Shape {
    bool usable = false;
    GXVtxFmt format = GX_VTXFMT0;
    uint32_t vertexSize = 0, vertexCount = 0, indexCount = 0;
    uint32_t lastFrame = 0;
    std::vector<Mesh> meshes;  // more than one if materials read different parts of the vertices
};

/** Null if the list has to be read again every time: with lines or points. */
Shape* find_shape(const ShapeList& list) noexcept;

struct FoundMesh {
    const Mesh* mesh;  // null if it cannot be had
    bool isNew, comesLater;
};

/** The mesh for the current state. With `mayWait` only some new ones are made in one picture. */
FoundMesh find_mesh(Shape& shape, const ShapeList& list, const DrawState& state, const VertexLayout& layout, bool mayWait) noexcept;

/** Drops what was not used for a while. */
void age_meshes() noexcept;

struct MeshMemory {
    uint32_t count, bytes;
};
MeshMemory mesh_memory() noexcept;

}  // namespace vita::gx
