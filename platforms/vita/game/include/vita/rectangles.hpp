#pragma once
/** Rectangles with one texture and a color each, in one draw. */
#include <arm_neon.h>

#include <array>
#include <cstring>
#include <optional>

#include <vita/particles.hpp>

namespace vita {

/** The two directions across the picture, in the world. */
struct PictureAxes {
    Vec right, up;

    /** `camera` turns what the camera sees into the world. */
    explicit PictureAxes(const f32 (*camera)[4])
        : right{camera[0][0], camera[1][0], camera[2][0]}, up{camera[0][1], camera[1][1], camera[2][1]} {}
};

class RectangleBatch {
public:
    /** The texture goes up to `end` on each of them. Room for `most`. */
    explicit RectangleBatch(u32 most, f32 end = 255.0f / 256.0f)
        : mParticles(std::in_place, corners(end).data(), 4, false, most) {}

    /** Has to come before all other commands. The end of the batch does it too. */
    void draw() { mParticles.reset(); }

    /** The corner with the beginning of the texture, the way to the next one, and the one to the last one. */
    void add(const Vec& corner, const Vec& across, const Vec& down, const GXColor& color) {
        write(color, Rows{{{{across.x, down.x, 0.0f, corner.x}}, {{across.y, down.y, 0.0f, corner.y}}, {{across.z, down.z, 0.0f, corner.z}}}});
    }

    /** Turned to the camera. `right` and `up` are half of its sides, and with a minus they mirror the texture. */
    void add(const Vec& middle, const PictureAxes& axes, f32 right, f32 up, const GXColor& color, const GXColor& color1 = {}) {
        const auto row = [=](f32 m, f32 r, f32 u) { return Row{{2.0f * right * r, -2.0f * up * u, 0.0f, m - right * r + up * u}}; };
        write(color, Rows{{row(middle.x, axes.right.x, axes.up.x), row(middle.y, axes.right.y, axes.up.y), row(middle.z, axes.right.z, axes.up.z)}}, color1);
    }

    /** Any four corners, one after the other. */
    void add(const Vec* c, const GXColor& color) {
        const auto row = [](f32 a, f32 b, f32 c, f32 d) { return Row{{b - a, d - a, c - b - d + a, a}}; };
        write(color, Rows{{row(c[0].x, c[1].x, c[2].x, c[3].x), row(c[0].y, c[1].y, c[2].y, c[3].y), row(c[0].z, c[1].z, c[2].z, c[3].z)}});
    }

    /** The same with the numbers of the four corners side by side. */
    void add(float32x4_t x, float32x4_t y, float32x4_t z, const GXColor& color) {
        Particle& to = mParticles->add();
        const float32x4_t* const axes[] = {&x, &y, &z};
        for (u32 i = 0; i < 3; i++) {
            const float32x2_t ab = vget_low_f32(*axes[i]), cd = vget_high_f32(*axes[i]);
            const float32x2_t aa = vdup_lane_f32(ab, 0), bd = vset_lane_f32(vget_lane_f32(cd, 1), vrev64_f32(ab), 1);
            const float32x2_t sides = vsub_f32(bd, aa);                                                  // b - a, d - a
            const float32x2_t rest = vsub_f32(vsub_f32(vdup_lane_f32(cd, 0), aa), vpadd_f32(sides, sides));  // c - a - both
            vst1q_f32(to.matrix[i], vcombine_f32(sides, vset_lane_f32(vget_lane_f32(ab, 0), rest, 1)));
        }
        set_colors(to, color);
    }

private:
    static std::array<ParticleBatch::Corner, 4> corners(f32 end) {
        // The last of the three numbers is there for rectangles whose sides are not parallel
        return {{{0, 0, 0, 0, 0}, {1, 0, 0, end, 0}, {1, 1, 1, end, end}, {0, 1, 0, 0, end}}};
    }

    struct Row {
        f32 numbers[4];
    };
    struct Rows {
        Row rows[3];
    };

    static void set_colors(Particle& to, const GXColor& color, const GXColor& color1 = {}) {
        std::memcpy(&to.color0, &color, sizeof to.color0);
        std::memcpy(&to.color1, &color1, sizeof to.color1);
    }

    void write(const GXColor& color, const Rows& rows, const GXColor& color1 = {}) {
        Particle& to = mParticles->add();
        std::memcpy(to.matrix, &rows, sizeof to.matrix);
        set_colors(to, color, color1);
    }

    std::optional<ParticleBatch> mParticles;
};

}  // namespace vita
