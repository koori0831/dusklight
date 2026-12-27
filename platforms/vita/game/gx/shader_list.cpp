#include "shader_list.hpp"

#include <psp2/io/fcntl.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <unordered_set>
#include <vector>

#include <xxhash.h>

#include "../system/log.hpp"
#include "internal.hpp"
#include "shader_writer.hpp"

namespace vita::gx {
namespace {

constexpr aurora::Module Log{"shaders"};
constexpr const char* PackageList = "app0:shaders.list";

/** The start of a file. A file with keys of another shape is of no use. */
struct Header {
    std::array<char, 4> magic{'D', 'K', 'S', 'L'};
    uint16_t version = 1;  // counts up when the fields of a key get another meaning
    uint16_t vertexBytes = sizeof(VertexKey), stageBytes = sizeof(StageKey), fragmentBytes = offsetof(FragmentKey, stage);

    bool operator==(const Header&) const = default;
};

struct Entry {
    bool fragment;
    uint32_t offset, size;  // in s_keys
};

std::mutex s_mutex;  // for everything below
std::unordered_set<uint64_t> s_known;
std::vector<uint8_t> s_unsaved;  // entries of the file: whether it is a fragment shader, the size in two bytes, and the key

// Only for the shader thread
std::vector<uint8_t> s_keys;
std::vector<Entry> s_entries;
size_t s_next = 0;
bool s_ownListUsable = false;

std::string own_list() {
    return std::string(DataFolder) + "/shaders.list";
}

bool learn(bool fragment, const void* key, uint32_t size) {
    return s_known.insert(XXH3_64bits_withSeed(key, size, fragment)).second;
}

void remember(bool fragment, const void* key, uint32_t size) {
    const std::lock_guard lock(s_mutex);
    if (learn(fragment, key, size)) {
        s_unsaved.insert(s_unsaved.end(), {uint8_t(fragment), uint8_t(size), uint8_t(size >> 8)});
        const auto* const bytes = static_cast<const uint8_t*>(key);
        s_unsaved.insert(s_unsaved.end(), bytes, bytes + size);
    }
}

bool fits(bool fragment, const uint8_t* key, uint32_t size) {
    if (!fragment) {
        return size == sizeof(VertexKey);
    }
    return size > offsetof(FragmentKey, stage) && key[0] <= MaxStages && size == offsetof(FragmentKey, stage) + key[0] * sizeof(StageKey);
}

/** False if there is no list, or none that can be used. */
bool read_list(const std::string& path) {
    const SceUID file = sceIoOpen(path.c_str(), SCE_O_RDONLY, 0);
    if (file < 0) {
        return false;
    }
    std::vector<uint8_t> bytes(size_t(std::max<SceOff>(sceIoLseek(file, 0, SCE_SEEK_END), 0)));
    sceIoLseek(file, 0, SCE_SEEK_SET);
    const int got = sceIoRead(file, bytes.data(), SceSize(bytes.size()));
    sceIoClose(file);
    Header header;
    if (got != int(bytes.size()) || bytes.size() < sizeof header || std::memcmp(bytes.data(), &header, sizeof header) != 0) {
        Log.warn("{} is of another version", path);
        return false;
    }
    const std::lock_guard lock(s_mutex);
    for (size_t at = sizeof header; at + 3 <= bytes.size();) {
        const bool fragment = bytes[at] != 0;
        const uint32_t size = bytes[at + 1] | bytes[at + 2] << 8;
        const uint8_t* const key = bytes.data() + at + 3;
        at += 3 + size;
        if (at > bytes.size() || !fits(fragment, key, size)) {
            break;
        }
        if (learn(fragment, key, size)) {
            s_entries.push_back({fragment, uint32_t(s_keys.size()), size});
            s_keys.insert(s_keys.end(), key, key + size);
        }
    }
    return true;
}

}  // namespace

void read_shader_lists() {
    read_list(PackageList);
    s_ownListUsable = read_list(own_list());
}

void remember_shader(const VertexKey& key) noexcept {
    remember(false, &key, sizeof key);
}

void remember_shader(const FragmentKey& key) noexcept {
    remember(true, &key, key.size());
}

std::optional<ListedShader> next_listed_shader() {
    if (s_next == s_entries.size()) {
        return std::nullopt;
    }
    const Entry entry = s_entries[s_next++];
    if (entry.fragment) {
        FragmentKey key{};
        std::memcpy(&key, s_keys.data() + entry.offset, entry.size);
        return ListedShader{true, write_fragment_shader(key).cg};
    }
    VertexKey key{};
    std::memcpy(&key, s_keys.data() + entry.offset, entry.size);
    return ListedShader{false, write_vertex_shader(key).cg};
}

uint32_t listed_shaders() noexcept {
    return uint32_t(s_entries.size());
}

void save_shader_list() {
    std::vector<uint8_t> unsaved;
    {
        const std::lock_guard lock(s_mutex);
        unsaved.swap(s_unsaved);
    }
    if (unsaved.empty()) {
        return;
    }
    const SceUID file = sceIoOpen(own_list().c_str(), SCE_O_WRONLY | SCE_O_CREAT | (s_ownListUsable ? SCE_O_APPEND : SCE_O_TRUNC), 0666);
    if (file < 0) {
        return;
    }
    if (!s_ownListUsable) {
        s_ownListUsable = true;
        const Header header;
        sceIoWrite(file, &header, sizeof header);
    }
    sceIoWrite(file, unsaved.data(), SceSize(unsaved.size()));
    sceIoClose(file);
}

}  // namespace vita::gx
