#include "JSystem/JSystem.h" // IWYU pragma: keep

#include "JSystem/J3DU/J3DUClipper.h"
#include "global.h"
#include <cmath>
#include "global.h"

#if TARGET_VITA
#include <vita/vectors.hpp>
#endif

void J3DUClipper::init() {
    mNear = 1.0f;
    mFar = 100000.0f;
}

void J3DUClipper::calcViewFrustum() {
#if TARGET_VITA
    // For every actor the game changes how far one can see, and changes it back. That is not in any of this.
    f32* const last = reinterpret_cast<f32*>(_34);
    if (last[0] == mFovY && last[1] == mAspect && last[2] == mNear) {
        return;
    }
    last[0] = mFovY;
    last[1] = mAspect;
    last[2] = mNear;
#endif
    static const f32 unused[3] = {0.0f};
    f32 f0 = tan(0.5f * mFovY * (M_PI / 180.0f));
    f32 f4 = mNear * f0;
    f32 f5 = mAspect * f4;
    Vec tmp1 = {-f5, -f4, -mNear};
    Vec tmp2 = {-f5, f4, -mNear};
    Vec tmp3 = {f5, f4, -mNear};
    Vec tmp4 = {f5, -f4, -mNear};
    VECCrossProduct(&tmp2, &tmp1, &_04);
    VECCrossProduct(&tmp3, &tmp2, &_10);
    VECCrossProduct(&tmp4, &tmp3, &_1C);
    VECCrossProduct(&tmp1, &tmp4, &_28);
    VECNormalize(&_04, &_04);
    VECNormalize(&_10, &_10);
    VECNormalize(&_1C, &_1C);
    VECNormalize(&_28, &_28);
}

#if TARGET_VITA
/** Loads three numbers and `last`. */
static float32x4_t load(const Vec& vector, f32 last) {
    return vcombine_f32(vld1_f32(&vector.x), vld1_lane_f32(&vector.z, vdup_n_f32(last), 0));
}

/**
 * If something with this middle is seen by none, because it lies farther behind one of the sides than it reaches.
 * `half` is half the size of a box along its axes, and `radius` is that of a ball.
 */
static bool isOutside(const f32 (*matrix)[4], const Vec* sides, const f32* depths, float32x4_t middle, float32x4_t half, float32x4_t radius) {
    const float32x4x3_t side = vld3q_f32(&sides->x);
    const float32x4_t x = vld1q_f32(matrix[0]), y = vld1q_f32(matrix[1]), z = vld1q_f32(matrix[2]);
    // How far each axis goes along each of the four sides
    const auto along = [&](float32x2_t x, float32x2_t y, float32x2_t z, auto lane) {
        return vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32(side.val[0], x, lane()), side.val[1], y, lane()), side.val[2], z, lane());
    };
    const auto first = [] { return 0; };
    const auto second = [] { return 1; };
    const float32x4_t a = along(vget_low_f32(x), vget_low_f32(y), vget_low_f32(z), first);
    const float32x4_t b = along(vget_low_f32(x), vget_low_f32(y), vget_low_f32(z), second);
    const float32x4_t c = along(vget_high_f32(x), vget_high_f32(y), vget_high_f32(z), first);
    const float32x4_t moved = along(vget_high_f32(x), vget_high_f32(y), vget_high_f32(z), second);

    float32x4_t out = vmlaq_lane_f32(moved, a, vget_low_f32(middle), 0);
    out = vmlaq_lane_f32(out, b, vget_low_f32(middle), 1);
    out = vmlaq_lane_f32(out, c, vget_high_f32(middle), 0);
    float32x4_t reach = vmlaq_lane_f32(radius, vabsq_f32(a), vget_low_f32(half), 0);
    reach = vmlaq_lane_f32(reach, vabsq_f32(b), vget_low_f32(half), 1);
    reach = vmlaq_lane_f32(reach, vabsq_f32(c), vget_high_f32(half), 0);

    // The same for the distance from the camera, which is negative here
    const float32x4_t parts = vmulq_f32(z, middle), sizes = vmulq_f32(vabsq_f32(z), half);
    const float32x2_t both = vpadd_f32(vpadd_f32(vget_low_f32(parts), vget_high_f32(parts)), vpadd_f32(vget_low_f32(sizes), vget_high_f32(sizes)));
    const float32x2_t tooNear = vadd_f32(vld1_f32(depths), vdup_lane_f32(both, 0));  // and beyond the end if negative
    const float32x2_t beyond = vreinterpret_f32_u32(veor_u32(vreinterpret_u32_f32(tooNear), vcreate_u32(0x8000000000000000)));
    const float32x4_t deep = vcombine_f32(beyond, beyond), size = vaddq_f32(radius, vdupq_lane_f32(both, 1));

    const uint32x4_t outside = vorrq_u32(vita::greater(out, reach), vita::greater(deep, size));
    const uint32x2_t two = vorr_u32(vget_low_u32(outside), vget_high_u32(outside));
    return vget_lane_u32(vpmax_u32(two, two), 0) != 0;
}

int J3DUClipper::clip(f32 const (*matrix)[4], Vec center, f32 radius) const {
    return isOutside(matrix, &_04, &mNear, load(center, 1.0f), vdupq_n_f32(0.0f), vdupq_n_f32(radius));
}

int J3DUClipper::clip(f32 const (*matrix)[4], Vec* max, Vec* min) const {
    const float32x4_t high = load(*max, 1.0f), low = load(*min, 1.0f), half = vdupq_n_f32(0.5f);
    return isOutside(matrix, &_04, &mNear, vmulq_f32(vaddq_f32(high, low), half), vmulq_f32(vabdq_f32(high, low), half), vdupq_n_f32(0.0f));
}
#else
int J3DUClipper::clip(f32 const (*param_0)[4], Vec param_1, f32 param_2) const {
    Vec vec1;
    MTXMultVec(param_0, &param_1, &vec1);
    if (-vec1.z < mNear - param_2) {
        return 1;
    }

    if (-vec1.z > mFar + param_2) {
        return 1;
    }

    if (vec1.x * _04.x + vec1.y * _04.y + vec1.z * _04.z > param_2) {
        return 1;
    }

    if (vec1.x * _10.x + vec1.y * _10.y + vec1.z * _10.z > param_2) {
        return 1;
    }

    if (vec1.x * _1C.x + vec1.y * _1C.y + vec1.z * _1C.z > param_2) {
        return 1;
    }
    
    if (vec1.x * _28.x + vec1.y * _28.y + vec1.z * _28.z > param_2) {
        return 1;
    }

    return 0;
}


int J3DUClipper::clip(f32 const (*param_1)[4], Vec* param_2, Vec* param_3) const {
    s32 local_98[6];
    for (int i = 0; i < 6; i++) {
        local_98[i] = 0;
    }
    Vec local_80[8];
    local_80[0].x = param_3->x;
    local_80[0].y = param_3->y;
    local_80[0].z = param_2->z;
    local_80[1].x = param_3->x;
    local_80[1].y = param_3->y;
    local_80[1].z = param_3->z;
    local_80[2].x = param_2->x;
    local_80[2].y = param_3->y;
    local_80[2].z = param_3->z;
    local_80[3].x = param_2->x;
    local_80[3].y = param_3->y;
    local_80[3].z = param_2->z;
    local_80[4].x = param_3->x;
    local_80[4].y = param_2->y;
    local_80[4].z = param_2->z;
    local_80[5].x = param_3->x;
    local_80[5].y = param_2->y;
    local_80[5].z = param_3->z;
    local_80[6].x = param_2->x;
    local_80[6].y = param_2->y;
    local_80[6].z = param_3->z;
    local_80[7].x = param_2->x;
    local_80[7].y = param_2->y;
    local_80[7].z = param_2->z;

    for (u32 i = 0; i < 8; i++) {
        Vec vec1;
        MTXMultVec(param_1, local_80 + i, &vec1);
        s32 r4 = 0;
        if (-vec1.z < mNear) {
            local_98[4]++;
            r4 = 1;
        }

        if (-vec1.z > mFar) {
            local_98[5]++;
            r4++;
        }

        if (vec1.x * _04.x + vec1.y * _04.y + vec1.z * _04.z > 0.0f) {
            local_98[0]++;
            r4++;
        }

        if (vec1.x * _10.x + vec1.y * _10.y + vec1.z * _10.z > 0.0f) {
            local_98[1]++;
            r4++;
        }

        if (vec1.x * _1C.x + vec1.y * _1C.y + vec1.z * _1C.z > 0.0f) {
            local_98[2]++;
            r4++;
        }

        if (vec1.x * _28.x + vec1.y * _28.y + vec1.z * _28.z > 0.0f) {
            local_98[3]++;
            r4++;
        }

        if (r4 == 0) {
            return 0;
        }
    }

    if (local_98[0] == 8) {
        return 1;
    }
    if (local_98[2] == 8) {
        return 1;
    }
    if (local_98[1] == 8) {
        return 1;
    }
    if (local_98[3] == 8) {
        return 1;
    }
    if (local_98[4] == 8) {
        return 1;
    }
    if (local_98[5] == 8) {
        return 1;
    }
    return 0;
}

#endif

static char const* const stringBase_8039A984 = " J3DUClipper::mFovy = %f";

static char const* const stringBase_8039A99D = " J3DUClipper::mAspect = %f";

static char const* const stringBase_8039A9B8 = " J3DUClipper::mNear = %f";

static char const* const stringBase_8039A9D1 = " J3DUClipper::mFar = %f";
