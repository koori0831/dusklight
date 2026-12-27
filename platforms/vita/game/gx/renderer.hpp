#pragma once
/**
 * The renderer behind Aurora's GX front end on the console. The front end turns the calls of the
 * game into the command stream of the GameCube's GPU; this part reads that stream and draws it with
 * SceGxm. It replaces Aurora's own renderer, which needs WebGPU.
 */
#include <cstdint>

namespace vita::gx {

constexpr uint32_t ScreenWidth = 960, ScreenHeight = 544;

bool initialize();
void begin_frame();
void end_frame();

/** For the report in the log: time that the game spent waiting for the next frame, in microseconds. */
void add_idle_time(uint64_t time) noexcept;

}  // namespace vita::gx
