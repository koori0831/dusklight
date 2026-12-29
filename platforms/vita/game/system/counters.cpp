#include "counters.hpp"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/perf.h>
#include <psp2/sysmodule.h>

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <string>

#include "internal.hpp"
#include "log.hpp"

namespace vita {
namespace {

constexpr aurora::Module Log{"counters"};

constexpr uint32_t Counters = 6;  // of a Cortex-A9
constexpr uint32_t ReportPeriod = 300, TrialPictures = 30;

struct Event {
    ScePerfArmPmonEventCode code;
    const char* name;
    bool cycles;  // or a number of times
};

/** They take turns, one group a picture. Each has the cycles as well, to compare it with the others. */
constexpr uint32_t Groups = 3;
constexpr Event Events[Groups][Counters] = {
    {
        {SCE_PERF_ARM_PMON_CYCLE_COUNT, "all", true},
        {SCE_PERF_ARM_PMON_INST_RENAME, "instructions", false},
        {SCE_PERF_ARM_PMON_ICACHE_STALL, "waits for code", true},
        {SCE_PERF_ARM_PMON_DCACHE_STALL, "waits for data", true},
        {SCE_PERF_ARM_PMON_ICACHE_MISS, "code misses", false},
        {SCE_PERF_ARM_PMON_DCACHE_MISS, "data misses", false},
    },
    {
        {SCE_PERF_ARM_PMON_CYCLE_COUNT, "all", true},
        {SCE_PERF_ARM_PMON_MAINTLB_STALL, "waits for page tables", true},
        {SCE_PERF_ARM_PMON_INST_MAINTLB_STALL, "of them for code", true},
        {SCE_PERF_ARM_PMON_DATA_MAINTLB_STALL, "of them for data", true},
        {SCE_PERF_ARM_PMON_INST_UTLB_STALL, "small table for code", true},
        {SCE_PERF_ARM_PMON_DATA_UTLB_STALL, "small table for data", true},
    },
    {
        {SCE_PERF_ARM_PMON_CYCLE_COUNT, "all", true},
        {SCE_PERF_ARM_PMON_ISSUE_EMPTY, "nothing to do", true},
        {SCE_PERF_ARM_PMON_ISSUE_NO_DISPATCH, "nothing started", true},
        {SCE_PERF_ARM_PMON_WRITE_STALL, "waits for writes", true},
        {SCE_PERF_ARM_PMON_DMB_STALL, "waits at barriers", true},
        {SCE_PERF_ARM_PMON_BRANCH_MISPREDICT, "wrong guesses", false},
    },
};

struct Thread {
    const char* name;
    uint32_t pictures = 0, group = 0;
    std::array<uint32_t, Groups> measured{};
    std::array<std::array<uint64_t, Counters>, Groups> sums{};
};

/** A console may not know these functions. While this file is there they have not gone well yet, and the next start leaves them alone. */
std::string trial_file() {
    return std::string(DataFolder) + "/counters.trial";
}

bool usable() noexcept {
    SceIoStat stat{};
    if (sceIoGetstat(trial_file().c_str(), &stat) >= 0) {
        Log.info("Not used: the last start ended with the first of them. Delete {} to try again", trial_file());
        return false;
    }
    if (const int result = sceSysmoduleLoadModule(SCE_SYSMODULE_PERF); result < 0) {
        Log.info("Not there: 0x{:08X}", uint32_t(result));
        return false;
    }
    const SceUID file = sceIoOpen(trial_file().c_str(), SCE_O_WRONLY | SCE_O_CREAT, 0666);
    sceIoClose(file);
    return file >= 0;
}

bool start(uint32_t group) noexcept {
    int result = scePerfArmPmonReset(SCE_PERF_ARM_PMON_THREAD_ID_SELF);
    for (uint32_t i = 0; i < Counters && result >= 0; i++) {
        result = scePerfArmPmonSelectEvent(SCE_PERF_ARM_PMON_THREAD_ID_SELF, i, SceUInt8(Events[group][i].code));
    }
    if (result >= 0) {
        result = scePerfArmPmonStart(SCE_PERF_ARM_PMON_THREAD_ID_SELF);
    }
    if (result < 0) {
        Log.info("They do not start: 0x{:08X}", uint32_t(result));
    }
    return result >= 0;
}

bool stop(Thread& thread) noexcept {
    int result = scePerfArmPmonStop(SCE_PERF_ARM_PMON_THREAD_ID_SELF);
    for (uint32_t i = 0; i < Counters && result >= 0; i++) {
        SceUInt32 value = 0;
        result = scePerfArmPmonGetCounterValue(SCE_PERF_ARM_PMON_THREAD_ID_SELF, i, &value);
        thread.sums[thread.group][i] += value;
    }
    thread.measured[thread.group]++;
    return result >= 0;
}

void report(const Thread& thread) {
    std::string text;
    for (uint32_t group = 0; group < Groups; group++) {
        const float pictures = float(std::max(thread.measured[group], 1u)) * 1000;
        for (uint32_t i = 0; i < Counters; i++) {
            const Event& event = Events[group][i];
            fmt::format_to(std::back_inserter(text), "{}{} {:.0f}{}", i != 0 ? ", " : group != 0 ? "; " : "", event.name,
                           float(thread.sums[group][i]) / pictures, event.cycles ? "" : "x");
        }
    }
    Log.info("{}, thousands of cycles (x: times) per picture: {}", thread.name, text);
}

/** Nanoseconds from one page to the next, with everything but the page table in the first cache. */
float step_time(uint8_t* memory) noexcept {
    constexpr uint32_t Pages = 512, PageBytes = 4096, LineBytes = 32, Stride = 167, Rounds = 8;
    const auto place = [&](uint32_t page) { return reinterpret_cast<void**>(memory + page * PageBytes + page % (PageBytes / LineBytes) * LineBytes); };
    for (uint32_t page = 0; page < Pages; page++) {
        *place(page) = place((page + Stride) % Pages);
    }
    uint32_t best = UINT32_MAX;
    for (uint32_t i = 0; i < 4; i++) {
        void** volatile start = place(0);
        void** at = start;
        const uint64_t begin = sceKernelGetProcessTimeWide();
        for (uint32_t step = 0; step < Pages * Rounds; step++) {
            at = static_cast<void**>(*at);
        }
        start = at;
        best = std::min(best, uint32_t(sceKernelGetProcessTimeWide() - begin));
    }
    return float(best) * 1000 / (Pages * Rounds);
}

float step_time(SceKernelMemBlockType type, uint32_t alignment) noexcept {
    constexpr uint32_t Bytes = 2 * 1024 * 1024;
    SceKernelAllocMemBlockOpt options{};
    options.size = sizeof options;
    options.attr = SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT;
    options.alignment = alignment;
    const SceUID block = sceKernelAllocMemBlock("steps", type, Bytes, alignment != 0 ? &options : nullptr);
    void* memory = nullptr;
    if (block < 0 || sceKernelGetMemBlockBase(block, &memory) < 0) {
        return 0;
    }
    const float time = step_time(static_cast<uint8_t*>(memory));
    sceKernelFreeMemBlock(block);
    return time;
}

}  // namespace

void count_waits(MeasuredThread which) noexcept {
    static Thread s_threads[] = {{"game"}, {"drawing"}};
    static std::atomic<bool> s_works{true};
    if (!s_works.load(std::memory_order_relaxed)) {
        return;
    }
    static const bool s_usable = usable();
    Thread& thread = s_threads[size_t(which)];
    if (!s_usable || (thread.pictures != 0 && !stop(thread))) {
        s_works = false;
        return;
    }
    thread.pictures++;
    if (thread.pictures == TrialPictures) {
        sceIoRemove(trial_file().c_str());
    }
    if (thread.pictures % ReportPeriod == 0) {
        report(thread);
        thread.measured = {};
        thread.sums = {};
    }
    thread.group = (thread.group + 1) % Groups;
    if (!start(thread.group)) {
        s_works = false;
    }
}

void measure_memory() noexcept {
    constexpr uint32_t HeapBytes = 2 * 1024 * 1024 + 4096;
    float heap = 0;
    if (auto* const memory = static_cast<uint8_t*>(std::malloc(HeapBytes))) {
        heap = step_time(reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(memory) + 4095) & ~uintptr_t(4095)));
        std::free(memory);
    }
    const float normal = step_time(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, 0), aligned = step_time(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, 1024 * 1024),
                whole = step_time(SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_RW, 0);
    SceKernelFreeMemorySizeInfo left{};
    left.size = sizeof left;
    sceKernelGetFreeMemorySize(&left);
    Log.info("A step to another page: {:.1f} ns in the heap, {:.1f} in a block, {:.1f} in an aligned one, {:.1f} in contiguous memory ({} KiB left)", heap,
             normal, aligned, whole, left.size_phycont / 1024);
}

}  // namespace vita
