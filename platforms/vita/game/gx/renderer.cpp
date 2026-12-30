#include "renderer.hpp"

#include <malloc.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <numeric>
#include <utility>

#include "../system/counters.hpp"
#include "../system/log.hpp"
#include "device.hpp"
#include "draw.hpp"
#include "draw_setups.hpp"
#include "drawing_thread.hpp"
#include "gpu_clock.hpp"
#include "gx/fifo.hpp"
#include "gx/gx.hpp"
#include "internal.hpp"
#include "mesh.hpp"
#include "stored_list.hpp"
#include "texture_cache.hpp"
#include "work_clock.hpp"

#include <vita/gpu_trial.hpp>

namespace vita::gx {
namespace {

constexpr aurora::Module Log{"frame"};
constexpr uint32_t ReportPeriod = 300;  // frames
constexpr size_t MostParts = 14;

std::atomic<uint32_t> s_idle{0};  // microseconds
bool s_ready = false;
uint32_t s_pictures = 0;
bool s_finished = false;  // whether the drawing thread has been told to finish the picture

// Everything below runs on the drawing thread.

/** What the frames cost, for the log. All times in microseconds. */
struct Report {
    uint64_t start = 0;
    uint32_t frames = 0, slowest = 0;
    uint64_t last = 0;
    uint64_t gameWaits = 0, gameIdle = 0, drawingIdle = 0, gpuWaits = 0;
    std::array<uint64_t, SceneKinds> gpu{};
    uint32_t mostGpu = 0;
    uint64_t commandBytes = 0;
    DrawCounts counts;
};
Report s_report;
std::atomic<uint32_t> s_nextTrial{gpu_trial::Everything};
uint32_t s_trial = gpu_trial::Everything;

void write_report(uint64_t now) {
    const auto each = [frames = float(s_report.frames)](auto value) { return float(value) / frames; };
    const auto time = [&](uint64_t value) { return each(value) / 1000; };
    const auto rest = [](uint64_t all, uint64_t parts) { return all - std::min(all, parts); };
    const uint64_t all = now - s_report.start;
    Log.info("{:.1f} ms per frame, the slowest {:.1f}: game {:.1f}, waits for the drawing {:.1f}, idle {:.1f}; GPU {:.1f}", time(all),
             float(s_report.slowest) / 1000, time(rest(all, s_report.gameWaits + s_report.gameIdle)), time(s_report.gameWaits),
             time(s_report.gameIdle), time(std::accumulate(s_report.gpu.begin(), s_report.gpu.end(), uint64_t(0))));
    const auto [one, two, three, more] = take_refreshes();
    Log.info("The screen showed {} pictures for two refreshes, {} for one, {} for three and {} for longer. {} were held back", two, one, three, more,
             take_held_pictures());
    const auto gpu = [&](SceneKind kind) { return time(s_report.gpu[uint32_t(kind)]); };
    Log.info("GPU: {:.1f} ms for the world, {:.1f} for the rest of the picture, {:.1f} for shadows and the map, {:.1f} for copies and effects. The most for one "
             "picture: {:.1f}",
             gpu(SceneKind::World), gpu(SceneKind::Rest), gpu(SceneKind::Offscreen), gpu(SceneKind::Texture), float(s_report.mostGpu) / 1000);
    if (const std::vector<SceneTimes> targets = take_scene_times(); !targets.empty()) {
        constexpr std::array<const char*, SceneKinds> Names = {"world", "rest", "shadows and map", "copies"};
        std::string text;
        for (const SceneTimes& target : targets) {
            fmt::format_to(std::back_inserter(text), "{}{} {}x{} {:.2f} ({:.1f} times)", text.empty() ? "" : ", ", Names[uint32_t(target.kind)],
                           target.width, target.height, time(target.time), each(target.count));
        }
        Log.info("GPU by target: {}", text);
    }
    const std::array<float, Works> times = take_work_times();
    const auto work = [&](Work part) { return times[uint32_t(part)] / 1000; };
    Log.info("drawing {:.1f} ms: commands {:.1f}, states {:.1f}, textures {:.1f}, uniforms {:.1f}, vertices {:.1f}, meshes {:.1f}, calls {:.1f}, "
             "scenes {:.1f}; waits for the GPU {:.1f}",
             time(rest(all, s_report.drawingIdle + s_report.gpuWaits)), work(Work::Commands), work(Work::States), work(Work::Textures),
             work(Work::Uniforms), work(Work::Vertices), work(Work::Meshes), work(Work::Calls), work(Work::Scenes), time(s_report.gpuWaits));
    if (const std::span<const PartTime> parts = take_part_times(); !parts.empty()) {
        std::string text;
        for (const PartTime& part : parts.first(std::min(parts.size(), MostParts))) {
            fmt::format_to(std::back_inserter(text), "{}{} {:.2f}", text.empty() ? "" : ", ", part.name, part.time / 1000);
        }
        Log.info("drawing by part of the picture: {}", text);
    }
    const DrawCounts& counts = s_report.counts;
    const TextureCounts textures = take_texture_counts();
    Log.info("per frame {:.0f} draws, {:.0f} states and {:.0f} updates, {:.0f} batches, {:.0f} vertices, {:.0f} meshes with {:.0f} indices, {:.1f} KiB of "
             "textures hashed, {:.0f} KiB of commands; {} uploads, {} new meshes and {} made ready before, {} draws without a shader yet",
             each(counts.draws), each(counts.states), each(counts.updates), each(counts.batches), each(counts.vertices), each(counts.meshes),
             each(counts.meshIndices), each(textures.hashedBytes) / 1024, each(s_report.commandBytes) / 1024, textures.uploads, counts.newMeshes, counts.prepared, counts.skipped);
    SceKernelFreeMemorySizeInfo left{};
    left.size = sizeof left;
    sceKernelGetFreeMemorySize(&left);
    const MeshMemory meshes = mesh_memory();
    Log.info("{} textures, targets and {} meshes in {} KiB ({} of the meshes); {} KiB from malloc; {} KiB of user and {} KiB of video memory left",
             textures.textures, meshes.count, used_texture_memory() / 1024, meshes.bytes / 1024, mallinfo().uordblks / 1024,
             left.size_user / 1024, left.size_cdram / 1024);
}

void add_to_report() {
    const DrawCounts counts = take_draw_counts();
    const uint64_t now = sceKernelGetProcessTimeWide();
    if (s_report.last != 0) {
        s_report.slowest = std::max(s_report.slowest, uint32_t(now - s_report.last));
    }
    s_report.last = now;
    s_report.frames++;
    s_report.gameWaits += take_drawing_wait_time();
    s_report.gameIdle += s_idle.exchange(0, std::memory_order_relaxed);
    s_report.drawingIdle += take_drawing_idle_time();
    s_report.gpuWaits += take_gpu_wait_time();
    s_report.commandBytes += take_command_bytes();
    uint32_t gpu = 0;
    for (uint32_t i = 0; i < SceneKinds; i++) {
        const uint32_t part = take_gpu_time(SceneKind(i));
        s_report.gpu[i] += part;
        gpu += part;
    }
    s_report.mostGpu = std::max(s_report.mostGpu, gpu);
    s_report.counts.draws += counts.draws;
    s_report.counts.states += counts.states;
    s_report.counts.updates += counts.updates;
    s_report.counts.batches += counts.batches;
    s_report.counts.vertices += counts.vertices;
    s_report.counts.meshes += counts.meshes;
    s_report.counts.meshIndices += counts.meshIndices;
    s_report.counts.newMeshes += counts.newMeshes;
    s_report.counts.prepared += counts.prepared;
    s_report.counts.skipped += counts.skipped;
    if (s_report.start == 0) {
        s_report = {};  // what came before the first frame does not count
        s_report.start = now;
    } else if (s_report.frames == ReportPeriod) {
        write_report(now);
        s_report = {};
        s_report.start = s_report.last = now;
    }
}

void start() {
    s_ready = start_device();
}

/** Every trial gets a report of its own. */
void change_trial() {
    const uint32_t trial = s_nextTrial.load(std::memory_order_relaxed);
    if (trial == s_trial) {
        return;
    }
    if (s_report.frames != 0) {
        const uint64_t now = sceKernelGetProcessTimeWide();
        write_report(now);
        s_report = {};
        s_report.start = s_report.last = now;
    }
    s_trial = trial;
    constexpr std::array<const char*, gpu_trial::Trials> Names = {"everything", "no pixels", "small textures", "a quarter of the pixels", "no blending",
                                                                  "no alpha test", "depth in tiles", "no copy of the picture"};
    Log.info("GPU trial: {}", Names[trial]);
}

void first_job() {
    change_trial();
    start_measuring(frame_number());
    start_frame();
    age_textures();
    age_meshes();
    age_lists();
    limit_setups();
    aurora::gx::g_gxState.dirty = aurora::gx::DirtyAll;
}

void last_job() {
    flush_draws();
    finish_frame();
    add_to_report();
    count_waits(MeasuredThread::Drawing);
}

}  // namespace

bool initialize() {
    start_drawing_thread();
    run_on_drawing_thread(start);
    wait_for_drawing_thread();
    return s_ready;
}

void begin_frame() {
    s_pictures++;
    s_finished = false;
    run_on_drawing_thread(first_job);
    aurora::gx::fifo::begin_frame();
}

void finish_picture() noexcept {
    if (!std::exchange(s_finished, true)) {
        run_on_drawing_thread(last_job);
    }
}

void end_frame() {
    aurora::gx::fifo::end_frame();
    finish_picture();
}

uint32_t pictures_begun() noexcept { return s_pictures; }

uint32_t trial() noexcept { return s_trial; }

void add_idle_time(uint64_t time) noexcept {
    s_idle.fetch_add(uint32_t(time), std::memory_order_relaxed);
}

}  // namespace vita::gx

void vita::gpu_trial::set(uint32_t trial) noexcept {
    gx::s_nextTrial.store(trial < Trials ? trial : Everything, std::memory_order_relaxed);
}
