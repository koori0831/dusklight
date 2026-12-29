#pragma once
/** What the models of the game calculate most, for the NEON unit. */
#include <dolphin/mtx.h>

#ifdef __cplusplus
extern "C" {
#endif

/** What a model says about its vertices that hang on more than one joint, as it comes from the disc: highest byte first. */
typedef struct {
    const u8* counts;      /* the number of joints of each mixture */
    const void* indices;   /* these joints */
    const void* weights;   /* and their weights */
    const void* inverses;  /* a matrix for each joint */
    u32 mixtures;
} VitaMixtures;

/**
 * The matrices of such vertices: the sum of joint * inverse * weight. The flag of a mixture is set if those of all its
 * joints are.
 */
void vita_mix_joints(const VitaMixtures* mixtures, const Mtx* joints, const u8* flags, Mtx* out, u8* outFlags);

#ifdef __cplusplus
}
#endif
