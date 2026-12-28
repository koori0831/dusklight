#pragma once
/** What the drawing thread spends its time on. The time of a part does not include that of the parts within it. */
#include <array>
#include <atomic>
#include <cstdint>
#include <span>

namespace vita::gx {

enum class Work : uint8_t {
    Commands,  // reading the stream, and all that has no part of its own
    States,    // finding the programs and what goes with them
    Textures,
    Uniforms,
    Vertices,  // that come with the commands
    Meshes,
    Calls,     // of the GPU library, for each draw
    Scenes,    // its beginnings and ends, copies and effects
    Waits,     // for commands
    GpuWaits,
};
constexpr uint32_t Works = 10;
const char* work_name(Work work) noexcept;

/** What the drawing thread is at right now. */
extern std::atomic<Work> g_work;

/** Asking for the time hundreds of times takes long itself, so only a few frames are measured. */
extern bool g_measuresWork;

class Working {
public:
    explicit Working(Work work) noexcept : mLast(g_work.load(std::memory_order_relaxed)), mMeasures(g_measuresWork) {
        g_work.store(work, std::memory_order_relaxed);
        if (mMeasures) {
            mOuter = change(work);
        }
    }
    ~Working() {
        g_work.store(mLast, std::memory_order_relaxed);
        if (mMeasures) {
            change(mOuter);
        }
    }
    Working(const Working&) = delete;
    Working& operator=(const Working&) = delete;

private:
    static Work change(Work work) noexcept;

    Work mLast;
    bool mMeasures;
    Work mOuter = Work::Commands;
};

/** At the start of a frame, on the drawing thread, with no `Working` around. */
void start_measuring(uint32_t frame) noexcept;

/** Microseconds for each part and measured frame since the last call. */
std::array<float, Works> take_work_times() noexcept;

/** The time from here on belongs to this part of the picture, but for waits. Null: the measured frame ends. */
void measure_part(const char* name) noexcept;

struct PartTime {
    const char* name;
    float time;  // microseconds for each measured frame
};
/** Those since the last call, the longest first. Valid until the next call. */
std::span<const PartTime> take_part_times() noexcept;

}  // namespace vita::gx
