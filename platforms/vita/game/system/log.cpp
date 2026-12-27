// Log output of the game (borealis::log) and of Aurora: a file on the memory card, and the console
// of an emulator or debugger.
#include "log.hpp"

#include <borealis/log.hpp>

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>

#include <algorithm>
#include <atomic>
#include <string>

#include "internal.hpp"

namespace {

SceUID s_file = -1;
std::atomic<borealis::LogLevel> s_level{borealis::LogLevel::Info};

/** Milliseconds since the start in front of each line show where loading time goes. */
void write_line(borealis::LogLevel level, std::string_view module, std::string_view text) {
    const std::string line =
        fmt::format("{:7} {} {}: {}\n", sceKernelGetProcessTimeWide() / 1000, borealis::to_string(level), module, text);
    sceClibPrintf("%s", line.c_str());
    if (s_file >= 0) {
        sceIoWrite(s_file, line.data(), line.size());
        if (level >= borealis::LogLevel::Error) {
            sceIoSyncByFd(s_file, 0);
        }
    }
}

}  // namespace

void vita::open_log() {
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir(DataFolder, 0777);
    const std::string path = std::string(DataFolder) + "/dusklight.log";
    s_file = sceIoOpen(path.c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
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
