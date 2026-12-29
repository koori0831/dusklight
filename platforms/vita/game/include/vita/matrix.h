#pragma once
/** What the models of the game calculate most, for the NEON unit. */
#include <dolphin/mtx.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * The matrix of a vertex that hangs on more than one joint: the sum of joint * inverse * weight.
 * `indices`, `weights` and `inverses` are as they come from the disc, with the highest byte first.
 */
void vita_mix_joints(const void* indices, const void* weights, u32 count, const Mtx* joints, const void* inverses, Mtx out);

#ifdef __cplusplus
}
#endif
