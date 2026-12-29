#include_next <dolphin/mtx.h>

/**
 * The short functions for vectors without a call. Aurora's follow the processor of the GameCube to the last bit,
 * with 64 bit numbers and an estimate from a table, which takes several times as long as the square root here.
 */
#if !defined(VITA_INLINE_VECTORS_H) && !defined(VITA_PLAIN_VECTORS)
#define VITA_INLINE_VECTORS_H

static inline void vita_vec_add(const Vec* a, const Vec* b, Vec* sum) {
    const f32 x = a->x + b->x, y = a->y + b->y, z = a->z + b->z;
    sum->x = x;
    sum->y = y;
    sum->z = z;
}

static inline void vita_vec_subtract(const Vec* a, const Vec* b, Vec* difference) {
    const f32 x = a->x - b->x, y = a->y - b->y, z = a->z - b->z;
    difference->x = x;
    difference->y = y;
    difference->z = z;
}

static inline void vita_vec_scale(const Vec* vector, Vec* scaled, f32 scale) {
    const f32 x = vector->x * scale, y = vector->y * scale, z = vector->z * scale;
    scaled->x = x;
    scaled->y = y;
    scaled->z = z;
}

static inline f32 vita_vec_dot(const Vec* a, const Vec* b) { return a->z * b->z + (a->x * b->x + a->y * b->y); }

static inline f32 vita_vec_square(const Vec* vector) { return vita_vec_dot(vector, vector); }

/** Without the call that __builtin_sqrtf has for numbers below zero. */
static inline f32 vita_square_root(f32 value) {
    f32 root;
    __asm__("vsqrt.f32 %0, %1" : "=t"(root) : "t"(value));
    return root;
}

static inline f32 vita_vec_length(const Vec* vector) { return vita_square_root(vita_vec_square(vector)); }

static inline void vita_vec_normalize(const Vec* vector, Vec* unit) {
    vita_vec_scale(vector, unit, 1.0f / vita_vec_length(vector));
}

static inline f32 vita_vec_square_distance(const Vec* a, const Vec* b) {
    const f32 x = a->x - b->x, y = a->y - b->y, z = a->z - b->z;
    return x * x + y * y + z * z;
}

static inline f32 vita_vec_distance(const Vec* a, const Vec* b) { return vita_square_root(vita_vec_square_distance(a, b)); }

#undef VECAdd
#undef VECSubtract
#undef VECScale
#undef VECDotProduct
#undef VECNormalize
#undef VECSquareMag
#undef VECMag
#undef VECSquareDistance
#undef VECDistance
#define VECAdd vita_vec_add
#define VECSubtract vita_vec_subtract
#define VECScale vita_vec_scale
#define VECDotProduct vita_vec_dot
#define VECNormalize vita_vec_normalize
#define VECSquareMag vita_vec_square
#define VECMag vita_vec_length
#define VECSquareDistance vita_vec_square_distance
#define VECDistance vita_vec_distance
#define PSVECNormalize vita_vec_normalize
#define PSVECSquareMag vita_vec_square
#define PSVECMag vita_vec_length
#define PSVECSquareDistance vita_vec_square_distance
#define PSVECDistance vita_vec_distance
#endif
