#pragma once
/**
 * Short ways to write what the game writes most: matrices, and the vertices of grass and flowers.
 * The bytes are those that the calls of GX for each number would write.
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

/** The positions that a template of leaves uses, moved to their place. */
struct PlacedLeaf {
    u8 positions[256][16];  // in the byte order of the commands, with four bytes that mean nothing
};
void place_leaf(const batch::LeafTemplate& leaf, const Vec* positions, const Mtx matrix, PlacedLeaf& out);

/** Vertices of a position, the index of a normal, a color, and the index of a texture coordinate. The alpha comes from `colors`. */
void draw_grass_blade(const batch::LeafTemplate& leaf, const PlacedLeaf& placed, const GXColor* colors, GXColor color);
/** The same with the index of a color before the color, which has its own alpha. */
void draw_flower(const batch::LeafTemplate& leaf, const PlacedLeaf& placed, GXColor color);

}  // namespace vita
