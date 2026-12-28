#include "gpu_clock.hpp"

#include <psp2/kernel/cpu.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <algorithm>
#include <atomic>

namespace vita::gx {
namespace {

constexpr uint32_t Scenes = 256;  // far more than can wait for the GPU at a time
constexpr int Priority = 0x48, StackBytes = 16 * 1024;

volatile unsigned int* s_values = nullptr;
uint32_t s_scene = 1;  // the next one
uint64_t s_kicked[Scenes];
SceneKind s_kinds[Scenes];
std::atomic<uint32_t> s_busy[SceneKinds]{};
SceUID s_waiting = -1;

SceGxmNotification notification(uint32_t scene) {
    return {s_values + scene % Scenes, scene};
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
        s_busy[uint32_t(s_kinds[scene % Scenes])].fetch_add(uint32_t(now - std::max(last, s_kicked[scene % Scenes])), std::memory_order_relaxed);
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

SceGxmNotification scene_done(SceneKind kind) noexcept {
    s_kinds[s_scene % Scenes] = kind;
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

}  // namespace vita::gx
