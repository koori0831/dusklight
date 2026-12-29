#include "particles.hpp"

#include <arm_neon.h>

#include <algorithm>
#include <cstring>

#include "copy.hpp"
#include "stream.hpp"

namespace vita {

using namespace aurora::gx;

ParticleBatch::ParticleBatch(const Corner* corners, u32 cornerCount, bool movingTexture, u32 most) {
    gx::begin_drawing(gx::ParticlesCommand);
    mStart = fifo::get_buffer_size() - 3;
    mSize = sizeof(Particle) + (movingTexture ? sizeof(ParticleTexture) : 0);
    fifo::write_u8(u8(mSize));
    fifo::write_u8(u8(cornerCount));
    mCountAt = fifo::get_buffer_size();
    fifo::write_u32(0);
    // The numbers of the particles are written in place, for which their address has to be a multiple of four
    const u32 bytes = cornerCount * sizeof(Corner);
    u8* const place = gx::take_stream(1 + 3 + bytes + most * mSize);
    const u32 gap = -reinterpret_cast<uintptr_t>(place + 1) & 3;
    place[0] = u8(gap);
    std::memcpy(place + 1 + gap, corners, bytes);
    mAt = mFirst = place + 1 + gap + bytes;
}

ParticleBatch::~ParticleBatch() {
    const u32 count = u32(mAt - mFirst) / mSize;
    if (count == 0) {
        fifo::detail::sBufferSize = mStart;
        return;
    }
    fifo::detail::sBufferSize = u32(mAt - fifo::detail::sBufferData);
    fifo::patch_u32(mCountAt, count);
    fifo::finish_draw();
}

namespace gx {
namespace {

constexpr aurora::Module Log{"particles"};
constexpr uint32_t MaxCorners = 8, MaxStride = 64;
constexpr uint8_t Color0 = 4, Color1 = 5, Uv0 = 6;  // the names of the fields, see AttributeNames
constexpr uint32_t NoField = 0xFFFFFFFF;

uint32_t offset_of(const VertexLayout& layout, uint8_t name) {
    const auto* const end = layout.fields.data() + layout.count;
    const auto* const field = std::find_if(layout.fields.data(), end, [&](const VertexField& each) { return each.name == name; });
    return field == end ? NoField : field->offset;
}

/** Four corners, a number of each in one vector. */
struct Corners {
    float32x4_t x, y, z, s, t;
};

float32x4_t weigh(float32x4_t row, const Corners& c) {
    float32x4_t sum = vmlaq_lane_f32(vdupq_lane_f32(vget_high_f32(row), 1), c.x, vget_low_f32(row), 0);
    sum = vmlaq_lane_f32(sum, c.y, vget_low_f32(row), 1);
    return vmlaq_lane_f32(sum, c.z, vget_high_f32(row), 0);
}

}  // namespace

void write_particles(const ParticleCall& call, const VertexLayout& layout, uint32_t first, uint32_t count, uint8_t* out) noexcept {
    const uint32_t color0 = offset_of(layout, Color0), color1 = offset_of(layout, Color1), uv = offset_of(layout, Uv0);
    const uint32_t stride = layout.stride, rectangles = call.cornerCount / 4;
    Corners shape[MaxCorners / 4];
    for (uint32_t r = 0; r < rectangles; r++) {
        float corners[4][5];
        std::memcpy(corners, call.corners + r * sizeof corners, sizeof corners);
        const auto column = [&](uint32_t i) { return float32x4_t{corners[0][i], corners[1][i], corners[2][i], corners[3][i]}; };
        shape[r] = {column(0), column(1), column(2), column(3), column(4)};
    }
    const bool moving = call.particleBytes > sizeof(Particle);
    alignas(16) uint8_t vertices[4 * MaxStride]{};
    AURORA_ASSERT(stride <= MaxStride && rectangles <= std::size(shape), "particles with {} corners and vertices of {} bytes", call.cornerCount, stride);

    const uint8_t* from = call.particles + first * call.particleBytes;
    for (uint32_t i = 0; i < count; i++, from += call.particleBytes) {
        const auto row = [&](uint32_t number) { return vreinterpretq_f32_u8(vld1q_u8(from + number * 16)); };
        const float32x4_t rowX = row(0), rowY = row(1), rowZ = row(2);
        uint32_t colors[2];
        std::memcpy(colors, from + offsetof(Particle, color0), sizeof colors);
        for (uint32_t r = 0; r < rectangles; r++, out += 4 * stride) {
            const Corners& c = shape[r];
            const float32x4x3_t places{weigh(rowX, c), weigh(rowY, c), weigh(rowZ, c)};
            float32x4x2_t coords{c.s, c.t};
            if (moving) {
                float m[2][3];
                std::memcpy(m, from + sizeof(Particle), sizeof m);
                for (uint32_t axis = 0; axis < 2; axis++) {
                    coords.val[axis] = vmlaq_n_f32(vmlaq_n_f32(vdupq_n_f32(m[axis][2]), c.s, m[axis][0]), c.t, m[axis][1]);
                }
            }
            float* const to = reinterpret_cast<float*>(vertices);
            const uint32_t step = stride / 4;
            vst3q_lane_f32(to, places, 0);
            vst3q_lane_f32(to + step, places, 1);
            vst3q_lane_f32(to + 2 * step, places, 2);
            vst3q_lane_f32(to + 3 * step, places, 3);
            if (color0 != NoField) {
                for (uint32_t v = 0; v < 4; v++) {
                    std::memcpy(vertices + v * stride + color0, &colors[0], 4);
                }
            }
            if (color1 != NoField) {
                for (uint32_t v = 0; v < 4; v++) {
                    std::memcpy(vertices + v * stride + color1, &colors[1], 4);
                }
            }
            if (uv != NoField) {
                float* const at = to + uv / 4;
                vst2q_lane_f32(at, coords, 0);
                vst2q_lane_f32(at + step, coords, 1);
                vst2q_lane_f32(at + 2 * step, coords, 2);
                vst2q_lane_f32(at + 3 * step, coords, 3);
            }
            copy_words(out, vertices, 4 * stride);
        }
    }
}

}  // namespace gx
}  // namespace vita
