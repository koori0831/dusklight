#pragma once
/**
 * Gets models ready before the game shows them: the renderer keeps textures, meshes and materials in its own
 * form, and to make that for a whole room at once holds up a picture for more than 0.1 s. While a room loads there
 * is time for it.
 */
class J3DModelData;

namespace vita::prepare {

/**
 * The model stays where it is until `forget` with the same owner. `endsWithWarp`: its materials end with the stage
 * of the twilight portals, which is off as good as always.
 */
void add(const void* owner, J3DModelData* model, bool endsWithWarp);
void forget(const void* owner);

/** Sends some of what waits to the renderer. Once for each picture, between two draws. */
void step(bool screenIsBlack);

}  // namespace vita::prepare
