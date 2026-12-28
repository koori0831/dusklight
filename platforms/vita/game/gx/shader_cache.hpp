#pragma once
/**
 * Compiled shader programs. A program comes from the package (app0:shaders.gxp), then from the cache on the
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

enum class ProgramState : uint8_t {
    Pending,  // the shader thread is at it
    Ready,
    Missing,  // it cannot be had
};

/** Reads what is in the cache already, and then waits for requests. Without any, makes the programs of the lists. */
void start_shader_thread();

/** The same text always has the same hash. */
uint64_t hash_text(std::string_view text) noexcept;

/** Asks the shader thread for a program. It can take seconds to compile one. */
void request_program(uint64_t hash, bool fragment, std::string_view source) noexcept;

/** What became of a request. */
ProgramState find_program(uint64_t hash, Program& result) noexcept;
/** The same, but never pending. */
ProgramState wait_for_program(uint64_t hash, Program& result) noexcept;

/** Changes when find_program can find more than before. */
uint32_t finished_programs() noexcept;

/** Whether the shader thread has to make a program at this moment. */
bool is_compiling() noexcept;

/** Asks and waits. An empty program if it cannot be had. */
Program load_program(uint64_t hash, bool fragment, std::string_view source) noexcept;

}  // namespace vita::gx
