#pragma once
/**
 * Where the time of the game's own thread goes, for the log. The time of a zone does not include
 * that of the zones within it.
 */
#include <cstdint>

namespace vita::profile {

struct Site {
    const char* name;
    uint32_t time = 0, calls = 0;  // microseconds
    Site* next = nullptr;
    bool listed = false;
};

/** To ask for the time takes as long as many of the functions that are measured, so only some frames do it. */
extern bool g_measures;

class Zone {
public:
    explicit Zone(Site& site) noexcept : mOuter(g_measures ? enter(site) : nullptr) {}
    ~Zone() {
        if (mOuter != nullptr) {
            leave(*mOuter);
        }
    }
    Zone(const Zone&) = delete;
    Zone& operator=(const Zone&) = delete;

private:
    static Site* enter(Site& site) noexcept;
    static void leave(Site& outer) noexcept;

    Site* mOuter;
};

/** The zone of one kind of process, by its number among the profiles. */
Site& process_site(int number, bool draws) noexcept;

/** At the end of a frame. Writes to the log from time to time. */
void count_frame();

/** A read of the disc image, on any thread. */
void count_disc_read(uint32_t bytes, uint32_t microseconds) noexcept;

}  // namespace vita::profile

#define VITA_ZONE(text)                                   \
    static ::vita::profile::Site vitaZoneSite{text};      \
    const ::vita::profile::Zone vitaZone { vitaZoneSite }
// There are hundreds of these in a frame.
#if VITA_PROCESS_TIMES
#define VITA_PROCESS_ZONE(number, draws) \
    const ::vita::profile::Zone vitaZone { ::vita::profile::process_site(number, draws) }
#else
#define VITA_PROCESS_ZONE(number, draws)
#endif
