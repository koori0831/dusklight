#include "shader_cache.hpp"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/shacccg.h>
#include <shacccg_ext.h>

#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <xxhash.h>

#include "../system/log.hpp"
#include "device.hpp"
#include "gpu_memory.hpp"
#include "internal.hpp"

namespace vita::gx {
namespace {

constexpr aurora::Module Log{"shaders"};
constexpr const char* CompilerPaths[] = {"ur0:data/libshacccg.suprx", "ur0:data/external/libshacccg.suprx"};

using Code = std::vector<uint32_t>;

bool is_program(const Code& code) {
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

}  // namespace

uint64_t hash_text(std::string_view text) noexcept {
    return XXH3_64bits(text.data(), text.size());
}

Program load_program(uint64_t hash, bool fragment, std::string_view source) noexcept {
    static std::vector<std::unique_ptr<Code>> s_programs;  // GXM reads them as long as they are in use
    const std::string name = fmt::format("{:016x}.{}", hash, fragment ? "frag" : "vert");
    const std::string folder = std::string(DataFolder) + "/gxp";
    Code code = read_file("app0:gxp/" + name + ".gxp");
    if (code.empty()) {
        code = read_file(folder + "/" + name + ".gxp");
    }
    if (code.empty() && start_compiler()) {
        const uint64_t start = sceKernelGetProcessTimeWide();
        code = compile(fragment, source);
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
    }
    Program result;
    if (code.empty()) {
        return result;
    }
    s_programs.push_back(std::make_unique<Code>(std::move(code)));
    result.program = reinterpret_cast<const SceGxmProgram*>(s_programs.back()->data());
    if (!check(sceGxmShaderPatcherRegisterProgram(patcher(), result.program, &result.id), "sceGxmShaderPatcherRegisterProgram")) {
        result.id = nullptr;
    }
    return result;
}

}  // namespace vita::gx
