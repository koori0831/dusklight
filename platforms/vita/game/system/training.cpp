// A build with VITA_TRAINING counts how often each branch of the code is taken. The compiler then
// knows for the real build what is worth to be fast and next to each other in memory, and what
// can be small and out of the way. The processor has only 32 KiB of cache for code.
#include "training.hpp"

#include <psp2/io/fcntl.h>
#include <psp2/io/rename.h>

#include <cstdlib>
#include <string>

#include "dusk/logging.h"
#include "log.hpp"

// From libgcov. The headers of the SDK do not have them.
struct gcov_info;
extern "C" {
void __gcov_info_to_gcda(const gcov_info* info, void (*filename)(const char*, void*), void (*dump)(const void*, unsigned, void*),
                         void* (*allocate)(unsigned, void*), void* arg);
void __gcov_filename_to_gcfn(const char* filename, void (*dump)(const void*, unsigned, void*), void* arg);
// The section that -fprofile-info-section names.
extern const gcov_info* const __start_gcov_info[];
extern const gcov_info* const __stop_gcov_info[];
}

namespace {

constexpr int FramesBetween = 30 * 60;

/** Everything in one file, which gcov-tool merge-stream takes apart again. */
class Output {
public:
    explicit Output(const std::string& path) : m_file(sceIoOpen(path.c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666)) {}
    ~Output() {
        flush();
        sceIoClose(m_file);
    }

    static void write(const void* data, unsigned length, void* output) {
        Output& self = *static_cast<Output*>(output);
        self.m_buffer.append(static_cast<const char*>(data), length);
        if (self.m_buffer.size() >= 256 * 1024) {
            self.flush();
        }
    }

private:
    void flush() {
        sceIoWrite(m_file, m_buffer.data(), m_buffer.size());
        m_buffer.clear();
    }

    SceUID m_file;
    std::string m_buffer;
};

}  // namespace

void vita::write_training() noexcept {
    static int s_frame = 0;
    if (++s_frame % FramesBetween != 0) {
        return;
    }
    const std::string path = std::string(DataFolder) + "/training.gcfn", temporary = path + ".new";
    {
        Output output(temporary);
        for (const gcov_info* const* info = __start_gcov_info; info != __stop_gcov_info; info++) {
            __gcov_info_to_gcda(
                *info, [](const char* name, void* out) { __gcov_filename_to_gcfn(name, Output::write, out); }, Output::write,
                [](unsigned length, void*) { return std::malloc(length); }, &output);
        }
    }
    sceIoRemove(path.c_str());
    sceIoRename(temporary.c_str(), path.c_str());
    DuskLog.info("Training data written after {} frames", s_frame);
}
