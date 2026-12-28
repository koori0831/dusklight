#pragma once
/**
 * Where the time of the game's own thread goes, for the log. The time of a zone does not include
 * that of the zones within it.
 */
#include <atomic>
#include <cstdint>
#include <string>

namespace vita::profile {

struct Site {
    const char* name;
    uint32_t time = 0, calls = 0;  // microseconds
    Site* next = nullptr;
    bool listed = false;
};

/** To ask for the time takes as long as many of the functions that are measured, so only some frames do it. */
extern bool g_measures;

/** Where the game's own thread is right now. Null outside of all zones. */
extern std::atomic<const Site*> g_now;

class Zone {
public:
    explicit Zone(Site& site) noexcept : mLast(g_now.load(std::memory_order_relaxed)), mOuter(g_measures ? enter(site) : nullptr) {
        g_now.store(&site, std::memory_order_relaxed);
    }
    ~Zone() {
        g_now.store(mLast, std::memory_order_relaxed);
        if (mOuter != nullptr) {
            leave(*mOuter);
        }
    }
    Zone(const Zone&) = delete;
    Zone& operator=(const Zone&) = delete;

private:
    static Site* enter(Site& site) noexcept;
    static void leave(Site& outer) noexcept;

    const Site* mLast;
    Site* mOuter;
};

std::string site_name(const Site* site);

/** The zone of one kind of process, by its number among the profiles. */
Site& process_site(int number, bool draws) noexcept;

/** At the end of a frame. Writes to the log from time to time. */
void count_frame();

/** While there is one of these, a thread reads the disc image. */
class DiscRead {
public:
    DiscRead() noexcept;
    ~DiscRead();
    DiscRead(const DiscRead&) = delete;
    DiscRead& operator=(const DiscRead&) = delete;

    void got(uint32_t bytes) noexcept { mBytes = bytes; }

private:
    uint64_t mStart;
    uint32_t mBytes = 0;
};
bool reads_disc() noexcept;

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
