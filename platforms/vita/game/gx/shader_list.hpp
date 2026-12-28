#pragma once
/**
 * The keys of the shaders that the game is known to need, so that they are compiled before it asks for
 * them. The list grows by itself: what is not in the package's app0:shaders.list goes to
 * ux0:data/dusklight_vita/shaders.list. A key stays right when the text that we write for it changes.
 */
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "shader_key.hpp"

namespace vita::gx {

/** Before the game needs the first shader. */
void read_shader_lists();

/** The game needs a shader. From any thread, and does not touch the memory card. */
void remember_shader(const VertexKey& key) noexcept;
void remember_shader(const FragmentKey& key) noexcept;
/** One of the few that have no key. */
void remember_shader(bool fragment, std::string_view text) noexcept;

struct ListedShader {
    bool fragment;
    std::string source;
};

// For the shader thread

/** The next shader of the lists, or none after the last one. */
std::optional<ListedShader> next_listed_shader();

/** Shaders in the lists. */
uint32_t listed_shaders() noexcept;

/** Writes what the game needed since the last time to the memory card. */
void save_shader_list();

}  // namespace vita::gx
