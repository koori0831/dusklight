#include "renderer.hpp"

#include <malloc.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>

#include <algorithm>

#include "device.hpp"
#include "draw.hpp"
#include "gx/fifo.hpp"
#include "gx/gx.hpp"
#include "internal.hpp"
#include "texture_cache.hpp"

namespace vita::gx {
namespace {

constexpr aurora::Module Log{"frame"};
constexpr uint32_t ReportPeriod = 300;  // frames

/** What the frames cost on this side, for the log. All times in microseconds. */
struct Report {
    uint64_t start = 0;
    uint32_t frames = 0;
    uint64_t waiting = 0, idle = 0, drawing = 0, state = 0, vertices = 0;
    DrawCounts counts;
};
Report s_report;

void write_report(uint64_t now) {
    const auto each = [frames = float(s_report.frames)](auto value) { return float(value) / frames; };
    const auto time = [&](uint64_t value) { return each(value) / 1000; };
    const uint64_t all = now - s_report.start;
    const uint64_t logic = all - std::min(all, s_report.waiting + s_report.idle + s_report.drawing);
    Log.info("{:.2f} ms per frame: logic {:.2f}, drawing {:.2f} (states {:.2f}, vertices {:.2f}), waiting for the GPU {:.2f}, idle {:.2f}",
             time(all), time(logic), time(s_report.drawing), time(s_report.state), time(s_report.vertices), time(s_report.waiting),
             time(s_report.idle));
    const TextureCounts textures = take_texture_counts();
    Log.info("per frame {:.0f} draws, {:.0f} states, {:.0f} batches, {:.0f} vertices, {:.1f} KiB of textures hashed; {} uploads",
             each(s_report.counts.draws), each(s_report.counts.states), each(s_report.counts.batches), each(s_report.counts.vertices),
             each(textures.hashedBytes) / 1024, textures.uploads);
    SceKernelFreeMemorySizeInfo left{};
    left.size = sizeof left;
    sceKernelGetFreeMemorySize(&left);
    Log.info("{} textures and targets in {} KiB; {} KiB from malloc; {} KiB of user and {} KiB of video memory left", textures.textures,
             used_texture_memory() / 1024, mallinfo().uordblks / 1024, left.size_user / 1024, left.size_cdram / 1024);
}

/** At the end of a frame, before it waits for anything. */
void add_to_report() {
    const DrawCounts counts = take_draw_counts();
    const uint64_t now = sceKernelGetProcessTimeWide();
    s_report.frames++;
    s_report.drawing += counts.firstDraw != 0 ? now - counts.firstDraw : 0;
    s_report.state += counts.stateTime;
    s_report.vertices += counts.vertexTime;
    s_report.counts.draws += counts.draws;
    s_report.counts.states += counts.states;
    s_report.counts.batches += counts.batches;
    s_report.counts.vertices += counts.vertices;
    if (s_report.frames == ReportPeriod) {
        write_report(now);
        s_report = {};
        s_report.start = sceKernelGetProcessTimeWide();
    }
}

}  // namespace

bool initialize() {
    return start_device();
}

void begin_frame() {
    const uint64_t before = sceKernelGetProcessTimeWide();
    if (s_report.start == 0) {
        s_report.start = before;
    }
    start_frame();
    s_report.waiting += sceKernelGetProcessTimeWide() - before;
    age_textures();
    aurora::gx::g_gxState.dirty = aurora::gx::DirtyAll;
    aurora::gx::fifo::begin_frame();
}

void end_frame() {
    aurora::gx::fifo::drain();
    aurora::gx::fifo::end_frame();
    flush_draws();
    finish_frame();
    add_to_report();
}

void add_idle_time(uint64_t time) noexcept {
    s_report.idle += time;
}

}  // namespace vita::gx
