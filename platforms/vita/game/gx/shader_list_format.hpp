#pragma once
/**
 * The file with the keys of shaders, and the texts of those that no key stands for. The game reads and writes it,
 * tools/shadertext reads it on a PC.
 */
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

// After it, for each shader: its kind, the size of the key in two bytes, and the key, or the text itself.
constexpr uint32_t ListEntryStart = 3;

enum class ListedKind : uint8_t {
    VertexKey = 0,
    FragmentKey = 1,
    VertexText = 2,
    FragmentText = 3,
};

constexpr bool is_fragment(ListedKind kind) { return (uint8_t(kind) & 1) != 0; }

inline bool is_key(ListedKind kind, const uint8_t* key, uint32_t size) {
    switch (kind) {
    case ListedKind::VertexKey:
        return size == sizeof(VertexKey);
    case ListedKind::FragmentKey:
        return size > offsetof(FragmentKey, stage) && key[0] <= MaxStages && size == offsetof(FragmentKey, stage) + key[0] * sizeof(StageKey);
    case ListedKind::VertexText:
    case ListedKind::FragmentText:
        return size != 0;
    }
    return false;
}

/** Calls found(kind, key, size) for each entry. False if the file is none that can be used. */
template <class Found>
bool read_keys(std::span<const uint8_t> file, Found&& found) {
    const ListHeader header;
    if (file.size() < sizeof header || std::memcmp(file.data(), &header, sizeof header) != 0) {
        return false;
    }
    for (size_t at = sizeof header; at + ListEntryStart <= file.size();) {
        const auto kind = ListedKind(file[at]);
        const uint32_t size = file[at + 1] | file[at + 2] << 8;
        const uint8_t* const key = file.data() + at + ListEntryStart;
        at += ListEntryStart + size;
        if (at > file.size() || !is_key(kind, key, size)) {
            break;
        }
        found(kind, key, size);
    }
    return true;
}

/** The Cg text for an entry of the file. */
inline std::string write_shader(ListedKind kind, const uint8_t* bytes, uint32_t size) {
    if (kind == ListedKind::VertexText || kind == ListedKind::FragmentText) {
        return std::string(reinterpret_cast<const char*>(bytes), size);
    }
    if (kind == ListedKind::FragmentKey) {
        FragmentKey key{};
        std::memcpy(&key, bytes, size);
        return write_fragment_shader(key).cg;
    }
    VertexKey key{};
    std::memcpy(&key, bytes, size);
    return write_vertex_shader(key).cg;
}

}  // namespace vita::gx
