#include "gpu_clock.hpp"

#include <psp2/kernel/cpu.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <algorithm>
#include <array>
#include <atomic>

namespace vita::gx {
namespace {

constexpr uint32_t Scenes = 256;  // far more than can wait for the GPU at a time
constexpr int Priority = 0x48, StackBytes = 16 * 1024;

volatile unsigned int* s_values = nullptr;
uint32_t s_scene = 1;  // the next one
uint64_t s_kicked[Scenes];
struct Target {
    SceneKind kind;
    uint16_t width, height;
} s_targets[Scenes];
std::atomic<uint32_t> s_busy[SceneKinds]{};

/** One table is read while the clock writes to the other. */
struct Table {
    std::array<SceneTimes, 32> targets{};
    uint32_t used = 0;
} s_tables[2];
std::atomic<uint32_t> s_table{0};
SceUID s_waiting = -1;

SceGxmNotification notification(uint32_t scene) {
    return {s_values + scene % Scenes, scene};
}

void add_time(Target target, uint32_t time) noexcept {
    Table& table = s_tables[s_table.load()];
    const auto end = table.targets.begin() + table.used;
    const auto known = std::find_if(table.targets.begin(), end, [&](const SceneTimes& other) {
        return other.kind == target.kind && other.width == target.width && other.height == target.height;
    });
    if (known != end) {
        known->count++;
        known->time += time;
    } else if (table.used < table.targets.size()) {
        table.targets[table.used++] = {target.kind, target.width, target.height, 1, time};
    }
}

int clock_thread(SceSize, void*) {
    uint64_t last = 0;
    for (uint32_t scene = 1;; scene++) {
        sceKernelWaitSema(s_waiting, 1, nullptr);
        const SceGxmNotification done = notification(scene);
        if (int32_t(*done.address - scene) < 0) {  // else a later scene has taken the place already
            sceGxmNotificationWait(&done);
        }
        const uint64_t now = sceKernelGetProcessTimeWide();
        const Target target = s_targets[scene % Scenes];
        const auto time = uint32_t(now - std::max(last, s_kicked[scene % Scenes]));
        s_busy[uint32_t(target.kind)].fetch_add(time, std::memory_order_relaxed);
        add_time(target, time);
        last = now;
    }
    return 0;
}

}  // namespace

void start_gpu_clock() noexcept {
    s_values = sceGxmGetNotificationRegion();
    for (uint32_t i = 0; i < Scenes; i++) {
        s_values[i] = 0;
    }
    s_waiting = sceKernelCreateSema("scenes", 0, 0, Scenes, nullptr);
    const SceUID thread = sceKernelCreateThread("gpu clock", clock_thread, Priority, StackBytes, 0, SCE_KERNEL_CPU_MASK_USER_2, nullptr);
    if (thread >= 0) {
        sceKernelStartThread(thread, 0, nullptr);
    }
}

SceGxmNotification scene_done(SceneKind kind, uint32_t width, uint32_t height) noexcept {
    s_targets[s_scene % Scenes] = {kind, uint16_t(width), uint16_t(height)};
    s_kicked[s_scene % Scenes] = sceKernelGetProcessTimeWide();
    return notification(s_scene);
}

void scene_kicked() noexcept {
    s_scene++;
    sceKernelSignalSema(s_waiting, 1);
}

uint32_t take_gpu_time(SceneKind kind) noexcept {
    return s_busy[uint32_t(kind)].exchange(0, std::memory_order_relaxed);
}

std::vector<SceneTimes> take_scene_times() {
    Table& table = s_tables[s_table.fetch_xor(1)];
    std::vector<SceneTimes> times(table.targets.begin(), table.targets.begin() + table.used);
    table.used = 0;
    std::sort(times.begin(), times.end(), [](const SceneTimes& a, const SceneTimes& b) { return a.time > b.time; });
    return times;
}

}  // namespace vita::gx
