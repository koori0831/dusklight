#pragma once
/**
 * Keeps the game at 30 steps a second. A step normally comes with a picture. When the console needs
 * longer than a thirtieth of a second for both, a step now and then goes without its picture, so
 * that the game gets less smooth, but not slower.
 */
#include <cstdint>

namespace vita::pace {

/** Reads the choice of the player: a file named every_picture in the data folder turns the skipping off. */
void load();

/** Whether the game is late by a whole step, so that the next one should go without a picture. */
bool is_late() noexcept;

/** Between these two calls, steps of the game do not draw their picture. */
void begin_step_without_picture() noexcept;
void end_step_without_picture() noexcept;
bool skips_picture() noexcept;

/** Waits until it is time for the next step. */
void wait_for_step() noexcept;

void begin_picture() noexcept;
/** Nothing is drawn after this until the next picture. */
void end_picture() noexcept;
/** From here on the memory that the last picture was drawn from may change. */
void wait_until_drawn() noexcept;
/** What moves in the drawing functions of the game moves by this many steps. One outside of a picture. */
int steps_to_draw() noexcept;

/** Microseconds that the game has waited since the last call. */
uint32_t take_idle_time() noexcept;

/** Makes the console seem slower, to try the above: microseconds to waste for each step and each picture. */
void slow_down(uint32_t step, uint32_t picture) noexcept;

/** Whether to start the next step at once, instead of when it is due. For tours that are to end soon. */
void hurry(bool on) noexcept;

/** Whether there is a picture for each step, at 30 a second. */
bool is_steady() noexcept;

/** Tells the log how fast the game ran. */
void count_step() noexcept;

}  // namespace vita::pace
