#include "shader_cache.hpp"

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/shacccg.h>
#include <shacccg_ext.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <xxhash.h>

#include "../system/log.hpp"
#include "device.hpp"
#include "gpu_memory.hpp"
#include "internal.hpp"
#include "shader_list.hpp"

namespace vita::gx {
namespace {

constexpr aurora::Module Log{"shaders"};
constexpr const char* CompilerPaths[] = {"ur0:data/libshacccg.suprx", "ur0:data/external/libshacccg.suprx"};

constexpr const char* PackageFile = "app0:shaders.gxp";

using Code = std::vector<uint32_t>;

std::string cache_folder() {
    return std::string(DataFolder) + "/gxp";
}

std::string program_name(uint64_t hash, bool fragment) {
    return fmt::format("{:016x}.{}", hash, fragment ? "frag" : "vert");
}

bool is_program(std::span<const uint32_t> code) {
    return code.size() * 4 > 64 && sceGxmProgramCheck(reinterpret_cast<const SceGxmProgram*>(code.data())) >= 0;
}

Code read_file(const std::string& path) {
    Code code;
    const SceUID file = sceIoOpen(path.c_str(), SCE_O_RDONLY, 0);
    if (file < 0) {
        return code;
    }
    const SceOff size = sceIoLseek(file, 0, SCE_SEEK_END);
    if (size > 0 && size < 1 << 20) {
        sceIoLseek(file, 0, SCE_SEEK_SET);
        code.resize(size_t(size + 3) / 4);
        if (sceIoRead(file, code.data(), SceSize(size)) != int(size)) {
            code.clear();
        }
    }
    sceIoClose(file);
    if (!is_program(code)) {
        code.clear();
    }
    return code;
}

void write_file(const std::string& path, const Code& code) {
    const SceUID file = sceIoOpen(path.c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (file >= 0) {
        sceIoWrite(file, code.data(), SceSize(code.size() * 4));
        sceIoClose(file);
    }
}

bool start_compiler() {
    static const bool ready = [] {
        for (const char* path : CompilerPaths) {
            const SceUID module = sceKernelLoadStartModule(path, 0, nullptr, 0, nullptr, nullptr);
            if (module >= 0) {
                sceShaccCgExtEnableExtensions();  // lifts the limits of the compiler
                sceShaccCgSetDefaultAllocator([](unsigned int size) { return std::malloc(size); }, std::free);
                return true;
            }
        }
        Log.error("No shader compiler: {} is missing. New shaders cannot be drawn", CompilerPaths[0]);
        return false;
    }();
    return ready;
}

SceShaccCgSourceFile s_source{};
std::atomic<bool> s_compiles{false};

Code compile(bool fragment, std::string_view source) {
    Code code;
    s_source = {"<built-in>", source.data(), SceUInt32(source.size())};
    SceShaccCgCompileOptions options;
    sceShaccCgInitializeCompileOptions(&options);
    options.mainSourceFile = "<built-in>";
    options.targetProfile = fragment ? SCE_SHACCCG_PROFILE_FP : SCE_SHACCCG_PROFILE_VP;
    options.entryFunctionName = "main";
    options.optimizationLevel = 3;
    options.useFastmath = 1;
    options.useFastprecision = 0;
    options.useFastint = 1;
    options.useFx = 1;
    options.locale = SCE_SHACCCG_ENGLISH;
    options.warningLevel = 1;
    SceShaccCgCallbackList callbacks;
    sceShaccCgInitializeCallbackList(&callbacks, SCE_SHACCCG_TRIVIAL);
    callbacks.openFile = [](const char*, const SceShaccCgSourceLocation*, const SceShaccCgCompileOptions*,
                            const char**) { return &s_source; };

    const SceShaccCgCompileOutput* output = sceShaccCgCompileProgram(&options, &callbacks, 0);
    if (output == nullptr) {
        Log.error("The shader compiler gave no output");
        return code;
    }
    for (int i = 0; i < output->diagnosticCount && i < 8; i++) {
        const SceShaccCgDiagnosticMessage& d = output->diagnostics[i];
        if (d.level == SCE_SHACCCG_DIAGNOSTIC_LEVEL_ERROR) {
            Log.error("line {}: {}", d.location != nullptr ? d.location->lineNumber : 0, d.message != nullptr ? d.message : "?");
        }
    }
    if (output->programData != nullptr && output->programSize != 0) {
        code.resize((output->programSize + 3) / 4);
        std::memcpy(code.data(), output->programData, output->programSize);
    }
    sceShaccCgDestroyCompileOutput(output);
    if (!is_program(code)) {
        code.clear();
    }
    return code;
}

/** From the memory card or from the compiler. Empty if there is none. */
Code make_program(uint64_t hash, bool fragment, std::string_view source) {
    const std::string name = program_name(hash, fragment);
    const std::string folder = cache_folder();
    Code code = read_file(folder + "/" + name + ".gxp");
    if (!code.empty() || !start_compiler()) {
        return code;
    }
    const uint64_t start = sceKernelGetProcessTimeWide();
    s_compiles.store(true, std::memory_order_relaxed);
    code = compile(fragment, source);
    s_compiles.store(false, std::memory_order_relaxed);
    sceIoMkdir(folder.c_str(), 0777);
    if (code.empty()) {
        // The text shows what went wrong.
        const SceUID file = sceIoOpen((folder + "/" + name + ".cg").c_str(), SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (file >= 0) {
            sceIoWrite(file, source.data(), SceSize(source.size()));
            sceIoClose(file);
        }
        Log.error("{} does not compile, see {}", name, folder);
    } else {
        write_file(folder + "/" + name + ".gxp", code);
        Log.info("compiled {} in {} ms", name, (sceKernelGetProcessTimeWide() - start) / 1000);
    }
    return code;
}

// ---------------------------------------------------------------------------------------------
// The shader thread. It uses what time the others leave.

constexpr int Priority = 0x10000100 + 16, StackBytes = 2 * 1024 * 1024;

struct Job {
    uint64_t hash;
    bool fragment;
    std::string source;
};

std::mutex s_mutex;  // for the containers
std::deque<Job> s_jobs;
std::unordered_set<uint64_t> s_known;                         // requested before
std::unordered_map<uint64_t, std::span<const uint32_t>> s_finished;  // empty: it cannot be had
std::deque<Code> s_codes;                                     // of those that were not in the package. GXM reads them while they are in use
std::atomic<uint32_t> s_finishedCount{0};
SceUID s_wake = -1, s_finishedSignal = -1;

void finish(uint64_t hash, Code&& code) {
    {
        const std::lock_guard lock(s_mutex);
        if (!s_finished.contains(hash)) {
            s_finished.emplace(hash, s_codes.emplace_back(std::move(code)));
        }
    }
    s_finishedCount.fetch_add(1, std::memory_order_release);
    sceKernelSignalSema(s_finishedSignal, 1);
}

bool do_next_job() {
    Job job;
    {
        const std::lock_guard lock(s_mutex);
        if (s_jobs.empty()) {
            return false;
        }
        job = std::move(s_jobs.front());
        s_jobs.pop_front();
        if (s_finished.contains(job.hash)) {
            return true;
        }
    }
    finish(job.hash, make_program(job.hash, job.fragment, job.source));
    return true;
}

/**
 * Reads the programs of the package. They are in one file: with one for each, the console took two minutes to open them
 * all. It begins with this header and with an entry for each program. tools/make_package.py writes it.
 */
void read_package() {
    struct Header {
        std::array<char, 4> magic;
        uint32_t count;
    };
    struct Entry {
        uint64_t hash;
        uint32_t offset, size;
    };
    const uint64_t start = sceKernelGetProcessTimeWide();
    const SceUID file = sceIoOpen(PackageFile, SCE_O_RDONLY, 0);
    if (file < 0) {
        return;
    }
    static Code s_package;  // stays, like s_finished
    s_package.resize(size_t(std::max<SceOff>(sceIoLseek(file, 0, SCE_SEEK_END), 0) + 3) / 4);
    sceIoLseek(file, 0, SCE_SEEK_SET);
    const int got = sceIoRead(file, s_package.data(), SceSize(s_package.size() * 4));
    sceIoClose(file);
    const auto* const bytes = reinterpret_cast<const uint8_t*>(s_package.data());
    const uint32_t size = uint32_t(std::max(got, 0));
    Header header{};
    if (size >= sizeof header) {
        std::memcpy(&header, bytes, sizeof header);
    }
    if (header.magic != std::array{'D', 'K', 'S', 'P'} || header.count > (size - sizeof header) / sizeof(Entry)) {
        Log.error("{} cannot be used", PackageFile);
        return;
    }
    uint32_t count = 0;
    for (uint32_t i = 0; i < header.count; i++) {
        Entry entry;
        std::memcpy(&entry, bytes + sizeof header + i * sizeof entry, sizeof entry);
        if (entry.offset % 4 != 0 || entry.offset > size || entry.size > size - entry.offset) {
            continue;
        }
        if (const std::span code(s_package.data() + entry.offset / 4, entry.size / 4); is_program(code)) {
            s_finished.try_emplace(entry.hash, code);
            count++;
        }
    }
    s_finishedCount.fetch_add(count, std::memory_order_release);
    Log.info("the package has {} programs, read in {} ms", count, (sceKernelGetProcessTimeWide() - start) / 1000);
}

/** Reads the programs of a folder, so that they are there when the game first needs them. */
uint32_t read_folder(const std::string& folder) {
    const SceUID directory = sceIoDopen(folder.c_str());
    if (directory < 0) {
        return 0;
    }
    uint32_t count = 0;
    SceIoDirent entry{};
    while (sceIoDread(directory, &entry) > 0) {
        while (do_next_job()) {
        }
        const std::string_view name = entry.d_name;
        uint64_t hash = 0;
        const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), hash, 16);
        if (error != std::errc() || end - name.data() != 16 || !name.ends_with(".gxp")) {
            continue;
        }
        {
            const std::lock_guard lock(s_mutex);
            if (s_finished.contains(hash)) {
                continue;
            }
        }
        if (Code code = read_file(folder + "/" + entry.d_name); !code.empty()) {
            finish(hash, std::move(code));
            count++;
        }
    }
    sceIoDclose(directory);
    return count;
}

/** Makes the next program of the lists that is not there yet. False when all of them are. */
bool prepare_listed() {
    static uint32_t s_made = 0;
    while (const std::optional<ListedShader> shader = next_listed_shader()) {
        const uint64_t hash = hash_text(shader->source);
        {
            const std::lock_guard lock(s_mutex);
            if (s_finished.contains(hash) || !s_known.insert(hash).second) {
                continue;
            }
        }
        finish(hash, make_program(hash, shader->fragment, shader->source));
        s_made++;
        return true;
    }
    Log.info("all {} shaders of the lists are there, {} of them new", listed_shaders(), s_made);
    return false;
}

int shader_thread(SceSize, void*) {
    const uint64_t start = sceKernelGetProcessTimeWide();
    const uint32_t count = read_folder(cache_folder());
    Log.info("read {} programs from the memory card in {} ms", count, (sceKernelGetProcessTimeWide() - start) / 1000);
    bool listed = true;
    for (;;) {
        // What the game waits for comes first.
        if (do_next_job()) {
            continue;
        }
        save_shader_list();
        listed = listed && prepare_listed();
        if (!listed) {
            sceKernelWaitSema(s_wake, 1, nullptr);
        }
    }
    return 0;
}

}  // namespace

uint64_t hash_text(std::string_view text) noexcept {
    return XXH3_64bits(text.data(), text.size());
}

void start_shader_thread() {
    read_shader_lists();
    read_package();
    s_wake = sceKernelCreateSema("shader requests", 0, 0, 1 << 20, nullptr);
    s_finishedSignal = sceKernelCreateSema("shaders", 0, 0, 1 << 20, nullptr);
    const SceUID thread = sceKernelCreateThread("shaders", shader_thread, Priority, StackBytes, 0, 0, nullptr);
    AURORA_ASSERT(thread >= 0, "no shader thread: 0x{:08X}", uint32_t(thread));
    sceKernelStartThread(thread, 0, nullptr);
}

void request_program(uint64_t hash, bool fragment, std::string_view source) noexcept {
    {
        const std::lock_guard lock(s_mutex);
        if (!s_known.insert(hash).second || s_finished.contains(hash)) {
            return;
        }
        s_jobs.push_back({hash, fragment, std::string(source)});
    }
    sceKernelSignalSema(s_wake, 1);
}

bool is_compiling() noexcept {
    return s_compiles.load(std::memory_order_relaxed);
}

uint32_t finished_programs() noexcept {
    return s_finishedCount.load(std::memory_order_acquire);
}

ProgramState find_program(uint64_t hash, Program& result) noexcept {
    static std::unordered_map<uint64_t, Program> s_registered;
    if (const auto it = s_registered.find(hash); it != s_registered.end()) {
        result = it->second;
        return result ? ProgramState::Ready : ProgramState::Missing;
    }
    std::span<const uint32_t> code;
    {
        const std::lock_guard lock(s_mutex);
        const auto it = s_finished.find(hash);
        if (it == s_finished.end()) {
            return ProgramState::Pending;
        }
        code = it->second;
    }
    result = {};
    if (!code.empty()) {
        result.program = reinterpret_cast<const SceGxmProgram*>(code.data());
        if (!check(sceGxmShaderPatcherRegisterProgram(patcher(), result.program, &result.id), "sceGxmShaderPatcherRegisterProgram")) {
            result.id = nullptr;
        }
    }
    s_registered[hash] = result;
    return result ? ProgramState::Ready : ProgramState::Missing;
}

ProgramState wait_for_program(uint64_t hash, Program& result) noexcept {
    for (;;) {
        const ProgramState state = find_program(hash, result);
        if (state != ProgramState::Pending) {
            return state;
        }
        SceUInt timeout = 100000;
        sceKernelWaitSema(s_finishedSignal, 1, &timeout);
    }
}

Program load_program(uint64_t hash, bool fragment, std::string_view source) noexcept {
    remember_shader(fragment, source);
    request_program(hash, fragment, source);
    Program result;
    wait_for_program(hash, result);
    return result;
}

}  // namespace vita::gx
