#include "shader_list.hpp"

#include <psp2/io/fcntl.h>

#include <algorithm>
#include <mutex>
#include <unordered_set>
#include <vector>

#include <xxhash.h>

#include "../system/log.hpp"
#include "internal.hpp"
#include "shader_list_format.hpp"

namespace vita::gx {
namespace {

constexpr aurora::Module Log{"shaders"};
constexpr const char* PackageList = "app0:shaders.list";

struct Entry {
    ListedKind kind;
    uint32_t offset, size;  // in s_keys
};

std::mutex s_mutex;  // for everything below
std::unordered_set<uint64_t> s_known;
std::vector<uint8_t> s_unsaved;  // entries of the file

// Only for the shader thread
std::vector<uint8_t> s_keys;
std::vector<Entry> s_entries;
size_t s_next = 0;
bool s_ownListUsable = false;

std::string own_list() {
    return std::string(DataFolder) + "/shaders.list";
}

bool learn(ListedKind kind, const void* key, uint32_t size) {
    return s_known.insert(XXH3_64bits_withSeed(key, size, uint64_t(kind))).second;
}

void remember(ListedKind kind, const void* key, uint32_t size) {
    const std::lock_guard lock(s_mutex);
    if (learn(kind, key, size)) {
        s_unsaved.insert(s_unsaved.end(), {uint8_t(kind), uint8_t(size), uint8_t(size >> 8)});
        const auto* const bytes = static_cast<const uint8_t*>(key);
        s_unsaved.insert(s_unsaved.end(), bytes, bytes + size);
    }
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
    const std::lock_guard lock(s_mutex);
    const bool usable = got == int(bytes.size()) && read_keys(bytes, [](ListedKind kind, const uint8_t* key, uint32_t size) {
        if (learn(kind, key, size)) {
            s_entries.push_back({kind, uint32_t(s_keys.size()), size});
            s_keys.insert(s_keys.end(), key, key + size);
        }
    });
    if (!usable) {
        Log.warn("{} is of another version", path);
    }
    return usable;
}

}  // namespace

void read_shader_lists() {
    read_list(PackageList);
    s_ownListUsable = read_list(own_list());
}

void remember_shader(const VertexKey& key) noexcept {
    remember(ListedKind::VertexKey, &key, sizeof key);
}

void remember_shader(const FragmentKey& key) noexcept {
    remember(ListedKind::FragmentKey, &key, key.size());
}

void remember_shader(bool fragment, std::string_view text) noexcept {
    remember(fragment ? ListedKind::FragmentText : ListedKind::VertexText, text.data(), uint32_t(text.size()));
}

std::optional<ListedShader> next_listed_shader() {
    if (s_next == s_entries.size()) {
        return std::nullopt;
    }
    const Entry entry = s_entries[s_next++];
    return ListedShader{is_fragment(entry.kind), write_shader(entry.kind, s_keys.data() + entry.offset, entry.size)};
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
        const ListHeader header;
        sceIoWrite(file, &header, sizeof header);
    }
    sceIoWrite(file, unsaved.data(), SceSize(unsaved.size()));
    sceIoClose(file);
}

}  // namespace vita::gx
