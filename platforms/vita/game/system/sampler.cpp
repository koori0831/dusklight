#include "sampler.hpp"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "internal.hpp"
#include "log.hpp"

// Meant for virtual machines, which stop their threads to collect garbage. Not in the headers of the SDK.
struct ThreadRegisters {
    SceSize size;
    uint32_t cpsr, reg[16], tpidrurw, teehbr, stackBottom, stackTop;
};
struct ThreadFloatRegisters {
    SceSize size;
    uint32_t fpscr;
    float reg[64];
};
extern "C" {
int sceKernelSuspendThreadForVM(SceUID thread);
int sceKernelResumeThreadForVM(SceUID thread);
int _sceKernelGetThreadContextForVM(SceUID thread, ThreadRegisters* registers, ThreadFloatRegisters* floats);
}

#ifdef VITA_SAMPLER
namespace {

constexpr aurora::Module Log{"sampler"};
constexpr uint32_t Period = 4000;  // microseconds
constexpr uint32_t MostThreads = 4, Callers = 14, StackWords = 700;
constexpr uint32_t BufferSamples = 4096, MostBytes = 48 * 1024 * 1024;
constexpr uint32_t TrialRounds = 2500;
constexpr int Priority = 0x44, StackBytes = 32 * 1024;
constexpr SceUInt VirtualMachineThread = 0x04000000;  // attribute of threads that another one may stop

struct Sample {
    uint32_t place;  // milliseconds since the start times four, plus the number of the thread
    uint32_t pc;
    uint32_t callers[Callers];
};

std::array<std::atomic<SceUID>, MostThreads> s_threads{};
std::array<uint32_t, MostThreads> s_stackEnds{};
uint32_t s_textStart = 0, s_textEnd = 0;

bool is_code(uint32_t address) {
    return address >= s_textStart + 8 && address < s_textEnd;
}

/** True if the instruction before `address` is a call. */
bool follows_call(uint32_t address) {
    if (!is_code(address)) {
        return false;
    }
    if ((address & 1) != 0) {
        const auto* const code = reinterpret_cast<const uint16_t*>(uintptr_t(address - 1));
        return (code[-1] & 0xFF87) == 0x4780 || ((code[-2] & 0xF800) == 0xF000 && (code[-1] & 0xC000) == 0xC000);
    }
    if ((address & 2) != 0) {
        return false;
    }
    const uint32_t code = reinterpret_cast<const uint32_t*>(uintptr_t(address))[-1];
    return (code & 0x0F000000) == 0x0B000000 || (code & 0xFE000000) == 0xFA000000 || (code & 0x0FFFFFF0) == 0x012FFF30;
}

/** Below zero if the console does not allow it. */
int take_sample(SceUID thread, uint32_t stackEnd, Sample& sample) {
    if (const int error = sceKernelSuspendThreadForVM(thread); error < 0) {
        return error;
    }
    // Nothing here may wait for a lock: the thread could hold it.
    ThreadRegisters registers{};
    registers.size = sizeof registers;
    ThreadFloatRegisters floats{};
    floats.size = sizeof floats;
    const int result = _sceKernelGetThreadContextForVM(thread, &registers, &floats);
    if (result >= 0) {
        sample.pc = registers.reg[15];
        uint32_t count = 0;
        if (follows_call(registers.reg[14])) {
            sample.callers[count++] = registers.reg[14];
        }
        const uint32_t bottom = registers.reg[13];
        const uint32_t words = bottom < stackEnd ? std::min((stackEnd - bottom) / 4, StackWords) : 0;
        const auto* const stack = reinterpret_cast<const uint32_t*>(uintptr_t(bottom & ~3u));
        for (uint32_t i = 0; i < words && count < Callers; i++) {
            if (follows_call(stack[i]) && (count == 0 || sample.callers[count - 1] != stack[i])) {
                sample.callers[count++] = stack[i];
            }
        }
    }
    sceKernelResumeThreadForVM(thread);
    return result;
}

/**
 * Stopping threads is not proven on every console. While this file is there, the first samples have
 * not gone well yet: the next start finds it and leaves the threads alone.
 */
std::string trial_file() {
    return std::string(vita::DataFolder) + "/profile.trial";
}

bool begin_trial() {
    SceIoStat stat{};
    if (sceIoGetstat(trial_file().c_str(), &stat) >= 0) {
        Log.info("No samples: the last start ended with the first of them. Delete {} to try again", trial_file());
        return false;
    }
    const SceUID file = sceIoOpen(trial_file().c_str(), SCE_O_WRONLY | SCE_O_CREAT, 0666);
    if (file < 0) {
        return false;
    }
    sceIoClose(file);
    return true;
}

int sampler_thread(SceSize, void*) {
    if (!begin_trial()) {
        return 0;
    }
    SceKernelModuleInfo module{};
    module.size = sizeof module;
    sceKernelGetModuleInfo(sceKernelGetModuleIdByAddr(reinterpret_cast<void*>(sampler_thread)), &module);
    s_textStart = uint32_t(reinterpret_cast<uintptr_t>(module.segments[0].vaddr));
    s_textEnd = s_textStart + module.segments[0].memsz;
    const SceUID file = sceIoOpen((std::string(vita::DataFolder) + "/profile.bin").c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (file < 0) {
        return 0;
    }
    std::vector<Sample> samples;
    samples.reserve(BufferSamples);
    samples.push_back({s_textStart, s_textEnd, {}});
    uint32_t written = 0, rounds = 0;
    while (written < MostBytes) {
        sceKernelDelayThread(Period);
        if (++rounds == TrialRounds) {
            sceIoRemove(trial_file().c_str());
        }
        for (uint32_t i = 0; i < MostThreads; i++) {
            const SceUID thread = s_threads[i].load();
            if (thread == 0) {
                continue;
            }
            Sample sample{uint32_t(sceKernelGetProcessTimeWide() / 1000) << 2 | i, 0, {}};
            if (const int error = take_sample(thread, s_stackEnds[i], sample); error < 0) {
                Log.info("Cannot look at thread {}: 0x{:08X}", i, uint32_t(error));
                s_threads[i] = 0;
                continue;
            }
            samples.push_back(sample);
        }
        if (samples.size() + MostThreads > BufferSamples) {
            const auto bytes = SceSize(samples.size() * sizeof(Sample));
            sceIoWrite(file, samples.data(), bytes);
            written += bytes;
            samples.clear();
        }
    }
    sceIoClose(file);
    return 0;
}

}  // namespace
#endif

SceUID vita::create_game_thread(const char* name, SceKernelThreadEntry entry, int priority, SceSize stackBytes, int cpuMask) {
#ifdef VITA_SAMPLER
    static uint32_t s_count = 0;
    const SceUID thread = sceKernelCreateThread(name, entry, priority, stackBytes, VirtualMachineThread, cpuMask, nullptr);
    if (thread < 0) {
        Log.info("No thread that we may look at: 0x{:08X}", uint32_t(thread));
    } else if (s_count < MostThreads) {
        SceKernelThreadInfo info{};
        info.size = sizeof info;
        sceKernelGetThreadInfo(thread, &info);
        s_stackEnds[s_count] = uint32_t(reinterpret_cast<uintptr_t>(info.stack)) + info.stackSize;
        s_threads[s_count++] = thread;
        if (s_count == 1) {
            const SceUID sampler = sceKernelCreateThread("sampler", sampler_thread, Priority, StackBytes, 0, SCE_KERNEL_CPU_MASK_USER_2, nullptr);
            sceKernelStartThread(sampler, 0, nullptr);
        }
        return thread;
    }
#endif
    return sceKernelCreateThread(name, entry, priority, stackBytes, 0, cpuMask, nullptr);
}
