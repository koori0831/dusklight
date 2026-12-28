#pragma once
/** The file with the keys of shaders. The game reads and writes it, tools/shadertext reads it on a PC. */
#include <array>
#include <cstring>
#include <span>

#include "shader_writer.hpp"

namespace vita::gx {

/** The start of the file. One with keys of another shape is of no use. */
struct ListHeader {
    std::array<char, 4> magic{'D', 'K', 'S', 'L'};
    uint16_t version = 1;  // counts up when the fields of a key get another meaning
    uint16_t vertexBytes = sizeof(VertexKey), stageBytes = sizeof(StageKey), fragmentBytes = offsetof(FragmentKey, stage);

    bool operator==(const ListHeader&) const = default;
};

// After it, for each shader: 1 for a fragment shader or 0, the size of the key in two bytes, and the key.
constexpr uint32_t ListEntryStart = 3;

inline bool is_key(bool fragment, const uint8_t* key, uint32_t size) {
    if (!fragment) {
        return size == sizeof(VertexKey);
    }
    return size > offsetof(FragmentKey, stage) && key[0] <= MaxStages && size == offsetof(FragmentKey, stage) + key[0] * sizeof(StageKey);
}

/** Calls found(fragment, key, size) for each key. False if the file is none that can be used. */
template <class Found>
bool read_keys(std::span<const uint8_t> file, Found&& found) {
    const ListHeader header;
    if (file.size() < sizeof header || std::memcmp(file.data(), &header, sizeof header) != 0) {
        return false;
    }
    for (size_t at = sizeof header; at + ListEntryStart <= file.size();) {
        const bool fragment = file[at] != 0;
        const uint32_t size = file[at + 1] | file[at + 2] << 8;
        const uint8_t* const key = file.data() + at + ListEntryStart;
        at += ListEntryStart + size;
        if (at > file.size() || !is_key(fragment, key, size)) {
            break;
        }
        found(fragment, key, size);
    }
    return true;
}

/** The Cg text for a key of the file. */
inline std::string write_shader(bool fragment, const uint8_t* bytes, uint32_t size) {
    if (fragment) {
        FragmentKey key{};
        std::memcpy(&key, bytes, size);
        return write_fragment_shader(key).cg;
    }
    VertexKey key{};
    std::memcpy(&key, bytes, size);
    return write_vertex_shader(key).cg;
}

}  // namespace vita::gx
