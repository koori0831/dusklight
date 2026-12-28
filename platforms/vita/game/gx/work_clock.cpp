#include "work_clock.hpp"

#include <psp2/kernel/processmgr.h>

#include <utility>

namespace vita::gx {
namespace {

constexpr uint32_t Period = 16;  // frames

std::array<uint32_t, Works> s_times{};
uint32_t s_frames = 0;
Work s_current = Work::Commands;
uint64_t s_last = 0;

}  // namespace

bool g_measuresWork = false;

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

}  // namespace vita::gx
