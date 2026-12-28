// Log output of the game (borealis::log) and of Aurora: a file on the memory card, and the console
// of an emulator or debugger.
#include "log.hpp"

#include <borealis/log.hpp>

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <utility>

#include "internal.hpp"

namespace {

SceUID s_file = -1, s_linesWait = -1;
std::atomic<borealis::LogLevel> s_level{borealis::LogLevel::Info};

std::mutex s_mutex;  // for the two below
std::string s_lines;  // that are not in the file yet
bool s_hasError = false;

constexpr int Priority = 0x10000100 + 8, StackBytes = 16 * 1024;

void write_lines() {
    static std::mutex s_writing;  // keeps the lines in order
    const std::lock_guard writing(s_writing);
    std::string lines;
    bool sync;
    {
        const std::lock_guard lock(s_mutex);
        lines.swap(s_lines);
        sync = std::exchange(s_hasError, false);
    }
    if (!lines.empty()) {
        sceIoWrite(s_file, lines.data(), lines.size());
    }
    if (sync) {
        sceIoSyncByFd(s_file, 0);
    }
}

/** One write to the memory card can take half a second, so neither the game nor the drawing may wait for it. */
int log_thread(SceSize, void*) {
    for (;;) {
        sceKernelWaitSema(s_linesWait, 1, nullptr);
        write_lines();
    }
    return 0;
}

/** Milliseconds since the start in front of each line show where loading time goes. */
void write_line(borealis::LogLevel level, std::string_view module, std::string_view text) {
    const std::string line =
        fmt::format("{:7} {} {}: {}\n", sceKernelGetProcessTimeWide() / 1000, borealis::to_string(level), module, text);
    sceClibPrintf("%s", line.c_str());
    if (s_file < 0) {
        return;
    }
    {
        const std::lock_guard lock(s_mutex);
        s_lines += line;
        s_hasError |= level >= borealis::LogLevel::Error;
    }
    if (level >= borealis::LogLevel::Fatal || s_linesWait < 0) {
        write_lines();
    } else {
        sceKernelSignalSema(s_linesWait, 1);
    }
}

}  // namespace

void vita::open_log() {
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir(DataFolder, 0777);
    const std::string path = std::string(DataFolder) + "/dusklight.log", last = std::string(DataFolder) + "/dusklight_last.log";
    sceIoRemove(last.c_str());
    sceIoRename(path.c_str(), last.c_str());
    s_file = sceIoOpen(path.c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    const SceUID thread = sceKernelCreateThread("log", log_thread, Priority, StackBytes, 0, 0, nullptr);
    if (thread >= 0) {
        s_linesWait = sceKernelCreateSema("log lines", 0, 0, 1 << 20, nullptr);
        sceKernelStartThread(thread, 0, nullptr);
    }
}

namespace borealis {

std::string_view to_string(LogLevel level) noexcept {
    constexpr std::string_view Names[] = {"TRACE", "DEBUG", "INFO", "WARNING", "ERROR", "FATAL"};
    return Names[std::clamp(int(level), 0, int(std::size(Names)) - 1)];
}

namespace log {

LogLevel level() {
    return s_level;
}

void set_level(LogLevel level) {
    s_level = level;
}

namespace detail {

bool enabled(LogLevel level, std::string_view) noexcept {
    return level >= s_level;
}

void write(LogLevel level, std::string_view module, std::string_view text) {
    write_line(level, module, text);
}

void write_fatal(std::string_view module, std::string_view text) {
    write_line(LogLevel::Fatal, module, text);
    sceKernelExitProcess(1);
    __builtin_unreachable();
}

}  // namespace detail
}  // namespace log
}  // namespace borealis

namespace aurora {

void log_internal(const AuroraLogLevel level, const char* module, const char* message, const unsigned int len) noexcept {
    // Aurora's levels start at debug, those of Borealis at trace.
    const auto target = static_cast<borealis::LogLevel>(int(level) + 1);
    if (target >= s_level) {
        write_line(target, module != nullptr ? module : "", {message, len});
    }
}

}  // namespace aurora
