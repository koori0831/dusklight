#include <vita/sound_guard.hpp>

#include <array>
#include <atomic>

#include <vita/threads.hpp>

uint16_t seqCallback(JASTrack* track, uint16_t command);

namespace {

vita::RecursiveMutex s_mutex;
int s_depth = 0;  // of the guards. Belongs to the thread with the mutex

/** Commands that came while the game was busy with sounds. One thread writes, and the one with the mutex reads. */
std::array<uint16_t, 32> s_waiting;
std::atomic<uint32_t> s_written{0}, s_read{0};

void run_waiting() {
    uint32_t at = s_read.load(std::memory_order_relaxed);
    while (at != s_written.load(std::memory_order_acquire)) {
        const uint16_t command = s_waiting[at % s_waiting.size()];
        s_read.store(++at, std::memory_order_release);
        seqCallback(nullptr, command);
    }
}

}  // namespace

vita::SoundGuard::SoundGuard() noexcept {
    s_mutex.lock();
    s_depth++;
}

vita::SoundGuard::~SoundGuard() {
    // With this guard still in place, so that those of the commands do not come here again
    if (s_depth == 1 && s_read.load(std::memory_order_relaxed) != s_written.load(std::memory_order_acquire)) {
        run_waiting();
    }
    s_depth--;
    s_mutex.unlock();
}

uint16_t vita::on_sequence_command(JASTrack* track, uint16_t command) {
    // In their order: not before those that wait
    if (s_mutex.try_lock()) {
        s_depth++;
        run_waiting();
        const uint16_t result = seqCallback(track, command);
        s_depth--;
        s_mutex.unlock();
        return result;
    }
    const uint32_t at = s_written.load(std::memory_order_relaxed);
    if (at - s_read.load(std::memory_order_acquire) < s_waiting.size()) {
        s_waiting[at % s_waiting.size()] = command;
        s_written.store(at + 1, std::memory_order_release);
    }
    return 0;
}
