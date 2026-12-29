/*
 * fmodf of the C library goes bit by bit, and the game asks for it hundreds of times in a picture, most of all for its
 * random numbers. This one gives the same results.
 */
#include <math.h>

float fmodf(float x, float y) {
    const double quotient = (double)x / (double)y;
    if (fabs(quotient) < 0x1p29) {
        // The whole part has 29 bits and y has 24, so neither the product nor the difference is rounded. The quotient
        // is at least 2^-24 away from the next whole number, which is more than its own error.
        const double rest = (double)x - (double)(int)quotient * (double)y;
        return copysignf((float)rest, x);
    }
    return (float)fmod(x, y);
}
