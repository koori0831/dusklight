#pragma once

#include <dolphin/pad.h>

namespace vita::tour {

/** Reads tour.txt of the data folder, if there is one. */
void load();
/** Does what the tour says for this step of the game. */
void step();
/** Adds the buttons and sticks that the tour holds to those of the player. */
void hold(PADStatus& pad);

}  // namespace vita::tour
