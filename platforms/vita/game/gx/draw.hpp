#pragma once
/** Turns one draw of the command stream, with the state of the moment, into work for the GPU. */
#include <dolphin/gx.h>

#include <cstdint>

namespace vita::gx {

struct LeafCall;
struct ParticleCall;
struct ShapeList;

struct DrawCall {
    GXPrimitive primitive;
    GXVtxFmt format;
    uint32_t vertexCount;
    uint32_t vertexSize;      // bytes of one vertex in the stream
    const uint8_t* vertices;  // big endian, as the game writes them
    const uint16_t* indices = nullptr;  // for triangles with their own indices, not aligned
    uint32_t indexCount = 0;
};

void draw(const DrawCall& call) noexcept;

/** Draws a list of draws from memory of the GPU. False if it cannot: then its commands have to be read. */
bool draw_shape(const ShapeList& list) noexcept;

/** Grass or flowers, whose vertices have the format GX_VTXFMT1. */
void draw_leaves(const LeafCall& call) noexcept;
void draw_particles(const ParticleCall& call) noexcept;

/** From here on `draw_shape` only makes the texture, mesh and shaders of a draw. The end brings back the state of the start. */
void start_preparing() noexcept;
void end_preparing_draws() noexcept;

/** Hands the triangles that wait for more of the same state to the GPU. */
void flush_draws() noexcept;

/** What was drawn since the last call. */
struct DrawCounts {
    uint32_t draws = 0, states = 0, updates = 0, batches = 0, vertices = 0;  // updates: of only the uniforms
    uint32_t meshes = 0, meshIndices = 0, newMeshes = 0, prepared = 0;
    uint32_t skipped = 0;  // draws whose shaders are not there yet
};
DrawCounts take_draw_counts() noexcept;

}  // namespace vita::gx
