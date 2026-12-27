#pragma once
/**
 * Compiled shader programs. A program comes from the package (app0:gxp), then from the cache on the
 * memory card, and only then from the console's own compiler, libshacccg.suprx, which cannot be
 * shipped with the game.
 */
#include <psp2/gxm.h>

#include <cstdint>
#include <string_view>

namespace vita::gx {

struct Program {
    const SceGxmProgram* program = nullptr;
    SceGxmShaderPatcherId id = nullptr;

    explicit operator bool() const { return id != nullptr; }
};

/** The same text always has the same hash. An empty program if it cannot be had. */
Program load_program(uint64_t hash, bool fragment, std::string_view source) noexcept;

uint64_t hash_text(std::string_view text) noexcept;

}  // namespace vita::gx
