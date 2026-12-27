#pragma once

namespace vita {

/**
 * Lays the files that mods bring over those of the disc. Mods are the .dusk files in the folder
 * mods of the package, and of the data folder. Comes after the disc image is open.
 */
void load_mods();

}  // namespace vita
