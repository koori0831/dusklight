#pragma once
/**
 * Sequences call back into the game, on the thread of the sound: a syllable has ended, or the music jumps. The game
 * then starts sounds and drops ended ones, in the same lists that its own thread works with. On the GameCube the two
 * shared one core. Here they run at the same time, and a sound could end between two looks at it.
 *
 * So the thread of the game holds a mutex in everything that starts, stops or steps sounds. The thread of the sound
 * never waits for it, since it holds the mutex of the sound driver, which the game takes too. When it comes at a bad
 * time, the command waits until the game is done.
 */
#include <cstdint>

class JASTrack;

namespace vita {

class SoundGuard {
public:
    SoundGuard() noexcept;
    ~SoundGuard();
    SoundGuard(const SoundGuard&) = delete;
    SoundGuard& operator=(const SoundGuard&) = delete;
};

/** To register with JASSeqParser: calls `seqCallback` of the game now or later. */
uint16_t on_sequence_command(JASTrack* track, uint16_t command);

}  // namespace vita

#define SOUND_GUARD() const vita::SoundGuard soundGuard
