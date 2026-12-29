#pragma once
/** Sine and cosine of four angles at once. */
#include <arm_neon.h>

namespace vita {

struct SinCos {
    float32x4_t sin, cos;
};

/** `angles` in radians, up to a few turns. Right to about seven digits. */
inline SinCos sin_cos(float32x4_t angles) {
    const auto n = [](float value) { return vdupq_n_f32(value); };
    // The nearest multiple of a quarter turn, and what the angle is away from it
    const float32x4_t half = vbslq_f32(vdupq_n_u32(0x80000000), angles, n(0.5f));
    const int32x4_t quarters = vcvtq_s32_f32(vaddq_f32(vmulq_f32(angles, n(0.636619772f)), half));
    const float32x4_t count = vcvtq_f32_s32(quarters);
    float32x4_t x = vmlsq_f32(angles, count, n(1.5703125f));
    x = vmlsq_f32(x, count, n(4.83751296997e-4f));
    x = vmlsq_f32(x, count, n(7.549789948768648e-8f));

    const float32x4_t square = vmulq_f32(x, x);
    float32x4_t s = vmlaq_f32(n(8.3321608736e-3f), square, n(-1.9515295891e-4f));
    s = vmlaq_f32(n(-1.6666654611e-1f), square, s);
    s = vmlaq_f32(x, vmulq_f32(square, x), s);
    float32x4_t c = vmlaq_f32(n(-1.388731625493765e-3f), square, n(2.443315711809948e-5f));
    c = vmlaq_f32(n(4.166664568298827e-2f), square, c);
    c = vmlaq_f32(vmlsq_f32(n(1.0f), square, n(0.5f)), vmulq_f32(square, square), c);

    // Each quarter turn makes a sine of the cosine and a negative cosine of the sine
    const uint32x4_t odd = vtstq_s32(quarters, vdupq_n_s32(1));
    const uint32x4_t signs = vdupq_n_u32(0x80000000);
    const uint32x4_t sinSign = vandq_u32(vshlq_n_u32(vreinterpretq_u32_s32(quarters), 30), signs);
    const uint32x4_t cosSign = vandq_u32(vshlq_n_u32(vreinterpretq_u32_s32(vaddq_s32(quarters, vdupq_n_s32(1))), 30), signs);
    return {vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(vbslq_f32(odd, c, s)), sinSign)),
            vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(vbslq_f32(odd, s, c)), cosSign))};
}

}  // namespace vita
