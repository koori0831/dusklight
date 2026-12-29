/*
 * The matrix functions that the game calls most, for the NEON unit. They add and multiply in the
 * same order as those of Aurora (lib/dolphin/mtx), which game.cmake renames, so the results are the
 * same to the last bit, except for numbers too small for the unit, which become zero.
 */
#include <arm_neon.h>
#include <dolphin/mtx.h>
#include <vita/matrix.h>

void C_MTXCopy(const Mtx src, Mtx dst) {
    const float32x4_t x = vld1q_f32(src[0]), y = vld1q_f32(src[1]), z = vld1q_f32(src[2]);
    vst1q_f32(dst[0], x);
    vst1q_f32(dst[1], y);
    vst1q_f32(dst[2], z);
}

/* A row of the product: `row` weighs the rows of the right matrix, and its last number is added to the last one. */
static inline float32x4_t concat_row(const f32* row, float32x4_t x, float32x4_t y, float32x4_t z) {
    const float32x4_t weights = vld1q_f32(row);
    const uint32x4_t last = vsetq_lane_u32(0xFFFFFFFF, vdupq_n_u32(0), 3);
    float32x4_t sum = vmulq_lane_f32(x, vget_low_f32(weights), 0);
    sum = vmlaq_lane_f32(sum, y, vget_low_f32(weights), 1);
    sum = vmlaq_lane_f32(sum, z, vget_high_f32(weights), 0);
    return vaddq_f32(sum, vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(weights), last)));
}

void C_MTXConcat(const Mtx a, const Mtx b, Mtx ab) {
    const float32x4_t x = vld1q_f32(b[0]), y = vld1q_f32(b[1]), z = vld1q_f32(b[2]);
    const float32x4_t first = concat_row(a[0], x, y, z);
    const float32x4_t second = concat_row(a[1], x, y, z);
    const float32x4_t third = concat_row(a[2], x, y, z);
    vst1q_f32(ab[0], first);
    vst1q_f32(ab[1], second);
    vst1q_f32(ab[2], third);
}

void C_MTXConcatArray(const Mtx a, const Mtx* srcBase, Mtx* dstBase, u32 count) {
    for (u32 i = 0; i < count; i++) {
        C_MTXConcat(a, srcBase[i], dstBase[i]);
    }
}

static inline float32x4_t load_swapped(const u8* numbers) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(numbers))); }

void vita_mix_joints(const void* indices, const void* weights, u32 count, const Mtx* joints, const void* inverses, Mtx out) {
    float32x4_t first = vdupq_n_f32(0.0f), second = first, third = first;
    for (u32 i = 0; i < count; i++) {
        const u32 joint = __builtin_bswap16(((const u16*)indices)[i]), bits = __builtin_bswap32(((const u32*)weights)[i]);
        const float32x2_t weight = vreinterpret_f32_u32(vdup_n_u32(bits));
        const u8* const inverse = (const u8*)inverses + joint * sizeof(Mtx);
        const float32x4_t x = load_swapped(inverse), y = load_swapped(inverse + 16), z = load_swapped(inverse + 32);
        first = vmlaq_lane_f32(first, concat_row(joints[joint][0], x, y, z), weight, 0);
        second = vmlaq_lane_f32(second, concat_row(joints[joint][1], x, y, z), weight, 0);
        third = vmlaq_lane_f32(third, concat_row(joints[joint][2], x, y, z), weight, 0);
    }
    vst1q_f32(out[0], first);
    vst1q_f32(out[1], second);
    vst1q_f32(out[2], third);
}
