#include "watcher.hpp"

#include <vita/profile.hpp>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "../gx/shader_cache.hpp"
#include "../gx/work_clock.hpp"
#include "dusk/logging.h"

namespace vita {
namespace {

constexpr uint32_t Period = 5000, SlowPicture = 75000;  // microseconds
constexpr uint32_t MostLooks = 400, MostNames = 6;
constexpr int Priority = 0x10000100 - 16, StackBytes = 16 * 1024;

struct Look {
    const profile::Site* zone;
    gx::Work work;
    bool reads, compiles;
};
std::array<Look, MostLooks> s_looks;

std::atomic<uint32_t> s_pictures{0}, s_pictureTime{0};

/** "waits 12, commands 3": how often each was seen, the most frequent first. */
template <typename Value, typename Name>
std::string count_names(uint32_t looks, Value value, Name name) {
    struct Count {
        std::string name;
        uint32_t count;
    };
    std::vector<Count> counts;
    for (uint32_t i = 0; i < looks; i++) {
        std::string text(name(value(s_looks[i])));
        const auto place = std::ranges::find(counts, text, &Count::name);
        if (place == counts.end()) {
            counts.push_back({std::move(text), 1});
        } else {
            place->count++;
        }
    }
    std::ranges::stable_sort(counts, std::ranges::greater{}, &Count::count);
    std::string result;
    for (const Count& count : std::span(counts).first(std::min<size_t>(counts.size(), MostNames))) {
        fmt::format_to(std::back_inserter(result), "{}{} {}", result.empty() ? "" : ", ", count.name, count.count);
    }
    return result;
}

void write_looks(uint32_t looks, uint32_t time) {
    const auto all = std::span(s_looks).first(looks);
    DuskLog.info("a picture took {} ms. Seen in {} looks: game: {}; drawing: {}; reading the disc {}, compiling a shader {}", time / 1000, looks,
                 count_names(looks, [](const Look& look) { return look.zone; }, profile::site_name),
                 count_names(looks, [](const Look& look) { return look.work; }, gx::work_name),
                 std::ranges::count(all, true, &Look::reads), std::ranges::count(all, true, &Look::compiles));
}

int watcher_thread(SceSize, void*) {
    uint32_t picture = 0, looks = 0;
    for (;;) {
        sceKernelDelayThread(Period);
        if (const uint32_t last = s_pictures.load(std::memory_order_acquire); last != picture) {
            if (const uint32_t time = s_pictureTime.load(std::memory_order_relaxed); last == picture + 1 && time >= SlowPicture) {
                write_looks(looks, time);
            }
            picture = last;
            looks = 0;
        }
        if (looks < MostLooks) {
            s_looks[looks++] = {profile::g_now.load(std::memory_order_relaxed), gx::g_work.load(std::memory_order_relaxed),
                                profile::reads_disc(), gx::is_compiling()};
        }
    }
    return 0;
}

}  // namespace

void start_watcher() {
    const SceUID thread = sceKernelCreateThread("watcher", watcher_thread, Priority, StackBytes, 0, SCE_KERNEL_CPU_MASK_USER_2, nullptr);
    if (thread >= 0) {
        sceKernelStartThread(thread, 0, nullptr);
    }
}

void picture_ends() noexcept {
    static uint64_t last = 0;
    const uint64_t now = sceKernelGetProcessTimeWide();
    s_pictureTime.store(uint32_t(now - last), std::memory_order_relaxed);
    s_pictures.fetch_add(1, std::memory_order_release);
    last = now;
}

}  // namespace vita
