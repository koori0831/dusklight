#include "work_clock.hpp"

#include <psp2/kernel/processmgr.h>

#include <algorithm>
#include <utility>
#include <vector>

#include "drawing_thread.hpp"

namespace vita::gx {
namespace {

constexpr uint32_t Period = 16;  // frames

std::array<uint32_t, Works> s_times{};
uint32_t s_frames = 0;
Work s_current = Work::Commands;
uint64_t s_last = 0;

struct Parts {
    std::vector<PartTime> times;  // sums
    const char* current = nullptr;
    uint64_t start = 0;
    uint32_t waited = 0;  // at the start
    uint32_t frames = 0;
};
Parts s_parts;

}  // namespace

bool g_measuresWork = false;
constinit std::atomic<Work> g_work{Work::Waits};

const char* work_name(Work work) noexcept {
    constexpr std::array<const char*, Works> Names = {"commands", "states", "textures", "uniforms", "vertices",
                                                      "meshes", "calls", "scenes", "waits for the game", "waits for the GPU"};
    return Names[uint32_t(work)];
}

Work Working::change(Work work) noexcept {
    const uint64_t now = sceKernelGetProcessTimeWide();
    s_times[uint32_t(s_current)] += uint32_t(now - s_last);
    s_last = now;
    return std::exchange(s_current, work);
}

void start_measuring(uint32_t frame) noexcept {
    const uint64_t now = sceKernelGetProcessTimeWide();
    if (g_measuresWork) {
        s_times[uint32_t(s_current)] += uint32_t(now - s_last);
        s_frames++;
    }
    s_last = now;
    g_measuresWork = frame % Period == 0;
}

std::array<float, Works> take_work_times() noexcept {
    std::array<float, Works> result{};
    for (uint32_t i = 0; i < Works; i++) {
        result[i] = s_frames == 0 ? 0 : float(s_times[i]) / float(s_frames);
    }
    s_times = {};
    s_frames = 0;
    return result;
}

void measure_part(const char* name) noexcept {
    const uint64_t now = sceKernelGetProcessTimeWide();
    const uint32_t waited = all_waiting_time();
    if (s_parts.current != nullptr) {
        auto place = std::ranges::find(s_parts.times, s_parts.current, &PartTime::name);
        if (place == s_parts.times.end()) {
            place = s_parts.times.insert(place, {s_parts.current, 0});
        }
        place->time += float(uint32_t(now - s_parts.start) - std::min(uint32_t(now - s_parts.start), waited - s_parts.waited));
        s_parts.frames += name == nullptr ? 1 : 0;
    }
    s_parts.current = name;
    s_parts.start = now;
    s_parts.waited = waited;
}

std::span<const PartTime> take_part_times() noexcept {
    static std::vector<PartTime> result;
    result = std::exchange(s_parts.times, {});
    for (PartTime& part : result) {
        part.time /= float(std::max(s_parts.frames, 1u));
    }
    s_parts.frames = 0;
    std::ranges::sort(result, std::ranges::greater{}, &PartTime::time);
    return result;
}

}  // namespace vita::gx
