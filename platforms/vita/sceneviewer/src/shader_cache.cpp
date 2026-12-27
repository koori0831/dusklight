#include "shader_cache.hpp"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/shacccg.h>
#include <shacccg_ext.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "log.hpp"

namespace viewer {
namespace {

constexpr const char* CompilerPaths[] = {"ur0:data/libshacccg.suprx", "ur0:data/external/libshacccg.suprx"};

SceShaccCgSourceFile sSource{};

SceShaccCgSourceFile* openSource(const char*, const SceShaccCgSourceLocation*, const SceShaccCgCompileOptions*,
                                 const char**) {
    return &sSource;
}

bool isProgram(const std::vector<uint32_t>& data) {
    return data.size() * 4 > 64 && sceGxmProgramCheck(reinterpret_cast<const SceGxmProgram*>(data.data())) >= 0;
}

}  // namespace

std::vector<uint32_t> ShaderCache::load(const char* path) const {
    std::vector<uint32_t> data;
    const SceUID file = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (file < 0) {
        return data;
    }
    const SceOff size = sceIoLseek(file, 0, SCE_SEEK_END);
    if (size > 0 && size < 1 << 20) {
        sceIoLseek(file, 0, SCE_SEEK_SET);
        data.resize(size_t(size + 3) / 4);
        if (sceIoRead(file, data.data(), SceSize(size)) != int(size)) {
            data.clear();
        }
    }
    sceIoClose(file);
    if (!isProgram(data)) {
        data.clear();
    }
    return data;
}

bool ShaderCache::startCompiler() {
    if (mCompiler != CompilerState::NotNeeded) {
        return mCompiler == CompilerState::Ready;
    }
    mCompiler = CompilerState::Missing;
    for (const char* path : CompilerPaths) {
        const SceUID module = sceKernelLoadStartModule(path, 0, nullptr, 0, nullptr, nullptr);
        log("%s: 0x%08x", path, unsigned(module));
        if (module >= 0) {
            // The extensions lift the limits of the compiler that comes with the PSM runtime.
            log("shader compiler extensions: 0x%08x", unsigned(sceShaccCgExtEnableExtensions()));
            sceShaccCgSetDefaultAllocator([](unsigned int size) { return std::malloc(size); }, std::free);
            mCompiler = CompilerState::Ready;
            break;
        }
    }
    return mCompiler == CompilerState::Ready;
}

std::vector<uint32_t> ShaderCache::compile(bool fragment, std::string_view source) {
    std::vector<uint32_t> data;
    if (!startCompiler()) {
        return data;
    }
    sSource = {"<built-in>", source.data(), SceUInt32(source.size())};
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
    options.warningLevel = 3;
    options.performanceWarnings = 1;
    SceShaccCgCallbackList callbacks;
    sceShaccCgInitializeCallbackList(&callbacks, SCE_SHACCCG_TRIVIAL);
    callbacks.openFile = openSource;

    const SceUInt64 start = sceKernelGetProcessTimeWide();
    const SceShaccCgCompileOutput* output = sceShaccCgCompileProgram(&options, &callbacks, 0);
    if (output == nullptr) {
        log("ERROR the shader compiler gave no output");
        return data;
    }
    for (int i = 0; i < output->diagnosticCount && i < 8; i++) {
        const SceShaccCgDiagnosticMessage& d = output->diagnostics[i];
        log("  %s line %u: %s", d.level == SCE_SHACCCG_DIAGNOSTIC_LEVEL_ERROR ? "ERROR" : "note",
            d.location != nullptr ? unsigned(d.location->lineNumber) : 0, d.message != nullptr ? d.message : "?");
    }
    if (output->programData != nullptr && output->programSize != 0) {
        data.resize((output->programSize + 3) / 4);
        std::memcpy(data.data(), output->programData, output->programSize);
    }
    sceShaccCgDestroyCompileOutput(output);
    if (!isProgram(data)) {
        data.clear();
    }
    log("  compiled in %u ms, %u bytes", unsigned((sceKernelGetProcessTimeWide() - start) / 1000), unsigned(data.size() * 4));
    return data;
}

const SceGxmProgram* ShaderCache::get(uint64_t hash, bool fragment, std::string_view source) {
    char name[48], path[128];
    std::snprintf(name, sizeof name, "%016llx.%s.gxp", static_cast<unsigned long long>(hash), fragment ? "frag" : "vert");
    std::snprintf(path, sizeof path, "app0:gxp/%s", name);
    std::vector<uint32_t> data = load(path);
    if (data.empty()) {
        std::snprintf(path, sizeof path, "%s/gxp/%s", DataFolder, name);
        data = load(path);
    }
    if (data.empty()) {
        log("compile %s", name);
        data = compile(fragment, source);
        if (data.empty()) {
            mFailed++;
            return nullptr;
        }
        mCompiled++;
        char folder[64];
        std::snprintf(folder, sizeof folder, "%s/gxp", DataFolder);
        sceIoMkdir(folder, 0777);
        const SceUID file = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (file >= 0) {
            sceIoWrite(file, data.data(), SceSize(data.size() * 4));
            sceIoClose(file);
        }
    }
    mPrograms.push_back(std::make_unique<std::vector<uint32_t>>(std::move(data)));
    return reinterpret_cast<const SceGxmProgram*>(mPrograms.back()->data());
}

}  // namespace viewer
