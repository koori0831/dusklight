#include "renderer.hpp"

#include <psp2/kernel/processmgr.h>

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

/** What the frames cost on this side, for the log. */
struct Report {
    uint64_t start = 0, waited = 0;
    uint32_t frames = 0;
    DrawCounts counts;
};
Report s_report;

void add_to_report(uint64_t waited) {
    const uint64_t now = sceKernelGetProcessTimeWide();
    if (s_report.start == 0) {
        s_report.start = now;
        return;
    }
    const DrawCounts counts = take_draw_counts();
    s_report.waited += waited;
    s_report.counts.draws += counts.draws;
    s_report.counts.states += counts.states;
    s_report.counts.batches += counts.batches;
    s_report.counts.vertices += counts.vertices;
    if (++s_report.frames < ReportPeriod) {
        return;
    }
    const float frames = float(s_report.frames);
    Log.info("{:.2f} ms per frame, {:.2f} of it waiting for the GPU; {:.0f} draws, {:.0f} states, {:.0f} batches, {:.0f} vertices",
             float(now - s_report.start) / 1000 / frames, float(s_report.waited) / 1000 / frames, float(s_report.counts.draws) / frames,
             float(s_report.counts.states) / frames, float(s_report.counts.batches) / frames, float(s_report.counts.vertices) / frames);
    s_report = {};
    s_report.start = now;
}

}  // namespace

bool initialize() {
    return start_device();
}

void begin_frame() {
    const uint64_t before = sceKernelGetProcessTimeWide();
    start_frame();
    add_to_report(sceKernelGetProcessTimeWide() - before);
    age_textures();
    aurora::gx::g_gxState.dirty = aurora::gx::DirtyAll;
    aurora::gx::fifo::begin_frame();
}

void end_frame() {
    aurora::gx::fifo::drain();
    aurora::gx::fifo::end_frame();
    flush_draws();
    finish_frame();
}

}  // namespace vita::gx
