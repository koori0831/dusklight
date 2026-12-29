#pragma once
/**
 * The particles of an emitter in one draw. The game says where each one is and which colors it has, and the
 * drawing thread makes vertices of it.
 */
#include <dolphin/gx.h>
#include <dolphin/mtx.h>

namespace vita {

/** One of them in the command stream. */
struct Particle {
    float matrix[3][4];
    u32 color0, color1;  // as the bytes of a GXColor
};

/** What comes behind it if its texture moves: the first two rows of a matrix, without their third column. */
struct ParticleTexture {
    float rows[2][3];
};

/** No other commands may come before the end of it. */
class ParticleBatch {
public:
    /** A corner of the shape that all of them have. Each four are a rectangle. */
    struct Corner {
        float x, y, z, s, t;
    };

    /** Room for `most` particles. */
    ParticleBatch(const Corner* corners, u32 cornerCount, bool movingTexture, u32 most);
    ~ParticleBatch();
    ParticleBatch(const ParticleBatch&) = delete;
    ParticleBatch& operator=(const ParticleBatch&) = delete;

    /** The next particle. The caller writes all of its numbers. */
    Particle& add() {
        Particle* const particle = reinterpret_cast<Particle*>(mAt);
        mAt += mSize;
        return *particle;
    }
    static ParticleTexture& texture_of(Particle& particle) { return *reinterpret_cast<ParticleTexture*>(&particle + 1); }

private:
    u8 *mAt, *mFirst;
    u32 mSize, mStart, mCountAt;
};

}  // namespace vita
