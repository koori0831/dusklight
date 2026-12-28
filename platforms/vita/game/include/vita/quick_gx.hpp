#pragma once
/**
 * Short ways to write what the game writes most: matrices, and grass and flowers.
 */
#include <dolphin/gx.h>
#include <dolphin/mtx.h>

#include <vector>

#include "helpers/batch.hpp"

namespace vita {

/** Three rows of four numbers, to this address of the matrix memory. */
void load_matrix_3x4(u16 address, const float (*matrix)[4]);
/** The left three columns, from rows that are `rowLength` numbers apart. */
void load_matrix_3x3(u16 address, const float* matrix, u32 rowLength);

/**
 * For J3DSys::reinitGX, which the game calls dozens of times in a frame. `textures` and `stages` set
 * registers of the texture maps and color stages: always the same ones, whole, to the same values.
 * After the first time only the commands that are left of them in the end are written.
 */
void reset_textures_and_stages(void (*textures)(), void (*stages)());

/** Commands that the game writes many times. Only for calls that do nothing but write. */
class RecordedCommands {
public:
    bool empty() const { return mBytes.empty(); }
    /** What the game writes between these two stays here, too. */
    void begin();
    void end();
    void write() const;

private:
    std::vector<u8> mBytes;
    u32 mStart = 0;
};

/** Grass and flowers: a few triangles at many places, in one draw. No other commands may come before the end of it. */
class LeafBatch {
public:
    /** The colors of the vertices take their alpha from `alphas`, or it is null and the color comes beside that of the shape. */
    LeafBatch(const batch::LeafTemplate& shape, const Vec* positions, const GXColor* alphas);
    ~LeafBatch();
    LeafBatch(const LeafBatch&) = delete;
    LeafBatch& operator=(const LeafBatch&) = delete;

    void add(const Mtx matrix, GXColor color);

private:
    u32 mCount = 0, mCountAt = 0;
};

}  // namespace vita
