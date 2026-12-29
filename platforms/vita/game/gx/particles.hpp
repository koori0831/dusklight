#pragma once
/** The vertices of particles, see vita/particles.hpp. */
#include <cstdint>

#include <vita/particles.hpp>

#include "vertex_decode.hpp"

namespace vita::gx {

struct ParticleCall {
    const uint8_t* corners;  // ParticleBatch::Corner, not aligned
    uint32_t cornerCount;    // a multiple of four, at most MaxCorners
    const uint8_t* particles;
    uint32_t particleBytes;  // of each one, with a ParticleTexture if there is room for it
    uint32_t count;
};

/** Writes the vertices of `count` particles from `first` on to memory that may be slow to read. */
void write_particles(const ParticleCall& call, const VertexLayout& layout, uint32_t first, uint32_t count, uint8_t* out) noexcept;

}  // namespace vita::gx
