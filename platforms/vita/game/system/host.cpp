// What the desktop build of Aurora does around the game: its configuration, the window and the
// frame. The console has one screen of a fixed size and no window events.
#include "host.hpp"

#include <aurora/aurora.h>
#include <aurora/event.h>
#include <aurora/gfx.h>
#include <dolphin/vi.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/power.h>

#include <algorithm>
#include <chrono>

#include "../../../../extern/aurora/lib/dolphin/vi/vi_internal.hpp"
#include "../../../../extern/aurora/lib/time_internal.hpp"
#include "../../../../extern/aurora/lib/window.hpp"
#include "../gx/renderer.hpp"
#include "log.hpp"

namespace aurora {
AuroraConfig g_config{};
char g_gameName[4];
}  // namespace aurora

namespace {

/** The memory of the GameCube is 24 MiB, and 16 MiB for sound. Our textures and buffers add to it. */
constexpr uint32_t MainMemory = 64 * 1024 * 1024, AuxiliaryMemory = 16 * 1024 * 1024;

// In MHz, the highest that a game may ask for.
constexpr int ArmClock = 444, BusClock = 222, GpuClock = 222, CrossbarClock = 166;

AuroraStats s_stats{};
float s_framesPerSecond = 0;

void measure_frame() {
    static SceUInt64 last = 0;
    const SceUInt64 now = sceKernelGetProcessTimeWide();
    if (last != 0) {
        const float current = 1000000.0f / static_cast<float>(std::max<SceUInt64>(now - last, 1));
        s_framesPerSecond += (current - s_framesPerSecond) * 0.05f;
    }
    last = now;
}

/** The steady clock of the library finds the data of its thread first, which takes longer than to read the time. */
aurora::time::native_clock::time_point read_clock() noexcept {
    return aurora::time::native_clock::time_point(std::chrono::microseconds(sceKernelGetProcessTimeWide()));
}

}  // namespace

void vita::start_host() {
    aurora::time::internal::set_now_function(read_clock);
    scePowerSetArmClockFrequency(ArmClock);
    scePowerSetBusClockFrequency(BusClock);
    scePowerSetGpuClockFrequency(GpuClock);
    scePowerSetGpuXbarClockFrequency(CrossbarClock);
    open_log();

    aurora::g_config.appName = "dusklight";
    aurora::g_config.userPath = DataFolder;
    aurora::g_config.cachePath = DataFolder;
    aurora::g_config.logLevel = LOG_INFO;
    aurora::g_config.mem1Size = MainMemory;
    aurora::g_config.mem2Size = AuxiliaryMemory;
}

const AuroraStats* aurora_get_stats() {
    return &s_stats;
}

float aurora_get_fps() {
    return s_framesPerSecond;
}

const AuroraEvent* aurora_update() {
    static const AuroraEvent None{.type = AURORA_NONE};
    return &None;
}

bool aurora_begin_frame() {
    measure_frame();
    vita::gx::begin_frame();
    return true;
}

void aurora_end_frame() {
    vita::gx::end_frame();
}

void aurora_enable_vsync(bool) {}
void aurora_set_log_level(AuroraLogLevel) {}
void aurora_set_pause_on_focus_lost(bool) {}
void aurora_set_background_input(bool) {}
void aurora_set_resampler(AuroraSampler) {}
AuroraBackend aurora_get_backend() { return BACKEND_AUTO; }
void aurora_set_timescale(float scale) { aurora::time::set_scale(scale); }
float aurora_get_timescale() { return aurora::time::scale(); }

namespace aurora::window {

AuroraWindowSize get_window_size() {
    using namespace vita::gx;
    return {.width = ScreenWidth,
            .height = ScreenHeight,
            .fb_width = ScreenWidth,
            .fb_height = ScreenHeight,
            .native_fb_width = ScreenWidth,
            .native_fb_height = ScreenHeight,
            .scale = 1.0f};
}

SDL_Window* get_sdl_window() { return nullptr; }

}  // namespace aurora::window

namespace aurora::vi {
namespace {
Vec2<uint32_t> s_size{640, 480};
}

void configure(const GXRenderModeObj* mode) noexcept {
    s_size = mode != nullptr ? Vec2<uint32_t>{mode->fbWidth, mode->efbHeight} : Vec2<uint32_t>{640, 480};
}

Vec2<uint32_t> configured_fb_size() noexcept { return s_size; }

}  // namespace aurora::vi

extern "C" {
void VIInit() {}
void VIConfigure(const GXRenderModeObj* mode) { aurora::vi::configure(mode); }
void VIConfigurePan(u16, u16, u16, u16) {}
u32 VIGetTvFormat() { return 0; }
void VIFlush() {}
void VISetWindowTitle(const char*) {}
void VISetWindowFullscreen(bool) {}
bool VIGetWindowFullscreen() { return true; }
void VISetWindowSize(uint32_t, uint32_t) {}
void VISetWindowPosition(uint32_t, uint32_t) {}
void VICenterWindow() {}
void VISetFrameBufferScale(float) {}
}
