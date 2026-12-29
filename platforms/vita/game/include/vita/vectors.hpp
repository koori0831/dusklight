#pragma once
/**
 * Comparisons of four numbers at once. GCC turns `vcgtq_f32` and its relatives into sixteen comparisons of single
 * numbers, unless all of the code may ignore the rules for numbers that are not numbers.
 */
#include <arm_neon.h>

namespace vita {

inline uint32x4_t greater(float32x4_t a, float32x4_t b) noexcept {
    uint32x4_t result;
    asm("vcgt.f32 %q0, %q1, %q2" : "=w"(result) : "w"(a), "w"(b));
    return result;
}

inline uint32x4_t less(float32x4_t a, float32x4_t b) noexcept { return greater(b, a); }

inline uint32x4_t greater_or_equal(float32x4_t a, float32x4_t b) noexcept {
    uint32x4_t result;
    asm("vcge.f32 %q0, %q1, %q2" : "=w"(result) : "w"(a), "w"(b));
    return result;
}

}  // namespace vita
