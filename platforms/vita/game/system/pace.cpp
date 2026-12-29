#include <vita/pace.hpp>
#include <vita/profile.hpp>

#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <algorithm>
#include <string>
#include <utility>

#include "../gx/drawing_thread.hpp"
#include "../gx/renderer.hpp"
#include "dusk/game_clock.h"
#include "dusk/logging.h"
#include "log.hpp"

namespace vita::pace {
namespace {

constexpr const char* EveryPictureFile = "/every_picture";

constexpr int64_t StepTime = 1001 * 1000 / 30;  // microseconds. Like the video signal: 29.97 steps a second
/** Whoever is later than this was loading, or is too slow for any skipping to help. That time is let go. */
constexpr int64_t MostDelay = 4 * StepTime;
/** Sleeping ends late by about this much. The rest of the time passes in short sleeps. */
constexpr int64_t SleepError = 300;
constexpr uint32_t ReportPeriod = 300;  // steps

bool s_everyPicture = false, s_skips = false, s_draws = false, s_hurries = false;
int64_t s_nextStep = 0;  // when it is due
int s_stepsSincePicture = 0;
uint32_t s_idle = 0;
uint32_t s_wasteOfStep = 0, s_wasteOfPicture = 0;

struct {
    int64_t start = 0;
    uint32_t steps = 0, pictures = 0;
} s_report;

int64_t now() noexcept { return int64_t(sceKernelGetProcessTimeWide()); }

void waste(uint32_t time) noexcept {
    for (const int64_t end = now() + time; now() < end;) {
    }
}

/** Every step calls this once, at its start. */
void step_starts(int64_t time) noexcept {
    s_nextStep = (time - s_nextStep > MostDelay ? time : s_nextStep) + StepTime;
    s_stepsSincePicture++;
    waste(s_wasteOfStep);
}

}  // namespace

void load() {
    SceIoStat stat{};
    s_everyPicture = sceIoGetstat((std::string(DataFolder) + EveryPictureFile).c_str(), &stat) >= 0;
}

bool is_late() noexcept {
    return !s_everyPicture && s_nextStep != 0 && now() - s_nextStep >= StepTime;
}

void begin_step_without_picture() noexcept {
    s_skips = true;
    step_starts(now());
}

void end_step_without_picture() noexcept { s_skips = false; }
bool skips_picture() noexcept { return s_skips; }

void wait_for_step() noexcept {
    VITA_ZONE("waits for the next step");
    const int64_t start = now();
    int64_t time = start;
    while (time < s_nextStep && !s_hurries) {
        const int64_t left = s_nextStep - time;
        sceKernelDelayThread(SceUInt(left > 2 * SleepError ? left - SleepError : 50));
        time = now();
    }
    s_idle += uint32_t(time - start);
    step_starts(time);
}

void begin_picture() noexcept { s_draws = true; }

void end_picture() noexcept {
    waste(s_wasteOfPicture);
    gx::finish_picture();
    s_draws = false;
    s_stepsSincePicture = 0;
    s_report.pictures++;
}

void wait_until_drawn() noexcept { gx::wait_for_published_commands(); }

int steps_to_draw() noexcept { return s_draws ? std::max(s_stepsSincePicture, 1) : 1; }

uint32_t take_idle_time() noexcept { return std::exchange(s_idle, 0); }

void slow_down(uint32_t step, uint32_t picture) noexcept {
    s_wasteOfStep = step;
    s_wasteOfPicture = picture;
}

void hurry(bool on) noexcept { s_hurries = on; }

bool is_steady() noexcept { return !s_hurries && !dusk::game_clock::g_frameTiming.separatePresentation; }

void count_step() noexcept {
    const int64_t time = now();
    if (s_report.start == 0) {
        s_report = {.start = time};
    } else if (++s_report.steps == ReportPeriod) {
        const float seconds = float(time - s_report.start) / 1000000;
        DuskLog.info("The game runs at {:.0f} % of its speed, with {:.1f} pictures a second",
                     100 * float(ReportPeriod) * float(StepTime) / 1000000 / seconds, float(s_report.pictures) / seconds);
        s_report = {.start = time};
    }
}

}  // namespace vita::pace
