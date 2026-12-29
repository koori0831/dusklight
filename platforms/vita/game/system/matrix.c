/*
 * The matrix functions that the game calls most, for the NEON unit. They add and multiply in the
 * same order as those of Aurora (lib/dolphin/mtx), which game.cmake renames, so the results are the
 * same to the last bit, except for numbers too small for the unit, which become zero, and for the products
 * with a vector.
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

/** The three rows of a matrix times a vector whose fourth number is `last`. */
static inline void multiply(const Mtx m, const Vec* vector, f32 last, Vec* out) {
    const float32x4_t v = vcombine_f32(vld1_f32(&vector->x), vld1_lane_f32(&vector->z, vdup_n_f32(last), 0));
    const float32x4_t x = vmulq_f32(vld1q_f32(m[0]), v), y = vmulq_f32(vld1q_f32(m[1]), v), z = vmulq_f32(vld1q_f32(m[2]), v);
    const float32x2_t first = vpadd_f32(vpadd_f32(vget_low_f32(x), vget_high_f32(x)), vpadd_f32(vget_low_f32(y), vget_high_f32(y)));
    const float32x2_t third = vpadd_f32(vget_low_f32(z), vget_high_f32(z));
    vst1_f32(&out->x, first);
    vst1_lane_f32(&out->z, vpadd_f32(third, third), 0);
}

void C_MTXMultVec(const Mtx m, const Vec* src, Vec* dst) { multiply(m, src, 1.0f, dst); }

void C_MTXMultVecSR(const Mtx m, const Vec* src, Vec* dst) { multiply(m, src, 0.0f, dst); }

void C_MTXConcatArray(const Mtx a, const Mtx* srcBase, Mtx* dstBase, u32 count) {
    for (u32 i = 0; i < count; i++) {
        C_MTXConcat(a, srcBase[i], dstBase[i]);
    }
}

static inline float32x4_t load_swapped(const u8* numbers) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(numbers))); }

enum { KeptProducts = 256 };

void vita_mix_joints(const VitaMixtures* mixtures, const Mtx* joints, const u8* flags, Mtx* out, u8* outFlags) {
    /* A joint has a part in many mixtures, so its product with the inverse is kept. */
    static Mtx products[KeptProducts];
    u32 known[KeptProducts / 32] = {0};
    const u16* index = (const u16*)mixtures->indices;
    const u32* share = (const u32*)mixtures->weights;
    for (u32 i = 0; i < mixtures->mixtures; i++) {
        float32x4_t first = vdupq_n_f32(0.0f), second = first, third = first;
        u8 flag = 1;
        for (const u16* const end = index + mixtures->counts[i]; index < end; index++, share++) {
            const u32 joint = __builtin_bswap16(*index), place = joint % KeptProducts, bit = 1u << place % 32;
            f32(*const product)[4] = products[place];
            if (joint >= KeptProducts || (known[place / 32] & bit) == 0) {
                const u8* const inverse = (const u8*)mixtures->inverses + joint * sizeof(Mtx);
                const float32x4_t x = load_swapped(inverse), y = load_swapped(inverse + 16), z = load_swapped(inverse + 32);
                vst1q_f32(product[0], concat_row(joints[joint][0], x, y, z));
                vst1q_f32(product[1], concat_row(joints[joint][1], x, y, z));
                vst1q_f32(product[2], concat_row(joints[joint][2], x, y, z));
                known[place / 32] = joint < KeptProducts ? known[place / 32] | bit : known[place / 32] & ~bit;
            }
            const float32x2_t weight = vreinterpret_f32_u8(vrev32_u8(vreinterpret_u8_u32(vld1_dup_u32(share))));
            first = vmlaq_lane_f32(first, vld1q_f32(product[0]), weight, 0);
            second = vmlaq_lane_f32(second, vld1q_f32(product[1]), weight, 0);
            third = vmlaq_lane_f32(third, vld1q_f32(product[2]), weight, 0);
            flag &= flags[joint];
        }
        vst1q_f32(out[i][0], first);
        vst1q_f32(out[i][1], second);
        vst1q_f32(out[i][2], third);
        outFlags[i] = flag;
    }
}
