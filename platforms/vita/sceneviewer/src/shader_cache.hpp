#pragma once
/**
 * Compiled shader programs. The Cg sources come with the scene pack. A program is taken from the
 * package (app0:gxp), then from the cache on the memory card, and only then compiled with the
 * console's own libshacccg.suprx, which cannot be shipped with the app.
 */
#include <psp2/gxm.h>

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace viewer {

enum class CompilerState { NotNeeded, Ready, Missing };

class ShaderCache {
public:
    /** A checked program, or an empty pointer. The memory stays valid as long as the cache lives. */
    const SceGxmProgram* get(uint64_t hash, bool fragment, std::string_view source);

    CompilerState compiler() const { return mCompiler; }
    uint32_t compiled() const { return mCompiled; }
    uint32_t failed() const { return mFailed; }

private:
    std::vector<uint32_t> load(const char* path) const;
    std::vector<uint32_t> compile(bool fragment, std::string_view source);
    bool startCompiler();

    std::vector<std::unique_ptr<std::vector<uint32_t>>> mPrograms;
    CompilerState mCompiler = CompilerState::NotNeeded;
    uint32_t mCompiled = 0, mFailed = 0;
};

}  // namespace viewer
