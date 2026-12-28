#pragma once
/**
 * Finds out what holds a picture up. A thread looks every few milliseconds at what the game and the drawing are
 * doing. When a picture took much longer than usual, the log says what was seen.
 */
namespace vita {

void start_watcher();

/** The game's own thread, at the end of each picture. */
void picture_ends() noexcept;

}  // namespace vita
