#include "draw_setups.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>

#include "gx/gx.hpp"

namespace vita::gx {
namespace {

using namespace aurora::gx;

/** The numbers that a setup depends on. */
template <uint32_t Size>
struct Numbers {
    uint32_t count = 0;
    uint32_t hash = 0;
    std::array<uint32_t, Size> values;

    void add(uint32_t value) {
        values[count++] = value;
        hash = (hash ^ value) * 0x9E3779B1u;
        hash ^= hash >> 15;
    }
    bool operator==(const Numbers& other) const {
        return hash == other.hash && count == other.count && std::memcmp(values.data(), other.values.data(), count * sizeof(uint32_t)) == 0;
    }
};

template <typename Setup, uint32_t Size, uint32_t Limit>
class Memory {
public:
    using Key = Numbers<Size>;

    template <typename Build>
    const Setup& find(const Key& key, Build&& build) {
        std::unique_ptr<Entry>& first = mBuckets[key.hash >> 7 & (Buckets - 1)];
        for (const Entry* entry = first.get(); entry != nullptr; entry = entry->next.get()) {
            if (entry->key == key) {
                return entry->setup;
            }
        }
        first = std::make_unique<Entry>(Entry{key, std::move(first), build()});
        mCount++;
        return first->setup;
    }

    bool is_full() const { return mCount > Limit; }
    void clear() {
        mBuckets = {};
        mCount = 0;
    }

private:
    struct Entry {
        Key key;
        std::unique_ptr<Entry> next;
        Setup setup;
    };
    static constexpr uint32_t Buckets = 1024;

    std::array<std::unique_ptr<Entry>, Buckets> mBuckets;
    uint32_t mCount = 0;
};

using FragmentMemory = Memory<FragmentSetup, 80, 1024>;
using VertexMemory = Memory<VertexSetup, 32, 2048>;
FragmentMemory s_fragments;
VertexMemory s_vertices;

/** 0 and 255 make some comparisons of the alpha constant. Other references are all the same for a shader. */
uint32_t without_references(uint32_t alphaCompare) {
    const auto kind = [](uint32_t reference) { return reference == 0 ? 0u : reference == 255 ? 2u : 1u; };
    return (alphaCompare & 0xFFFF0000) | kind(alphaCompare & 0xFF) | kind(alphaCompare >> 8 & 0xFF) << 8;
}

}  // namespace

const FragmentSetup& find_fragment_setup(bool keepsAlpha, bool testsAlpha) noexcept {
    const uint32_t* const registers = g_gxState.bpRegCache.data();
    const uint32_t stages = std::clamp<uint32_t>(g_gxState.numTevStages, 1, MaxStages);
    FragmentMemory::Key key;
    key.add(g_gxState.numTevStages | uint32_t(g_gxState.numIndStages) << 8 | uint32_t(g_gxState.fog.type) << 16 | uint32_t(keepsAlpha) << 24 |
            uint32_t(testsAlpha) << 25);
    key.add(registers[0x41]);
    key.add(registers[0x42] & 0xFF000700);  // the constant alpha itself is a uniform
    key.add(registers[0x43]);
    key.add(without_references(registers[0xF3]));
    if (g_gxState.numIndStages != 0) {
        key.add(registers[0x25]);
        key.add(registers[0x26]);
        key.add(registers[0x27]);
    }
    uint32_t swaps = 0;
    for (uint32_t i = 0; i < 8; i++) {
        swaps = swaps << 4 | (registers[0xF6 + i] & 15);
    }
    key.add(swaps);
    for (uint32_t i = 0; i < stages; i++) {
        key.add(registers[0xC0 + 2 * i]);
        key.add(registers[0xC1 + 2 * i]);
        key.add(registers[0x10 + i]);
        // Two stages share the registers with the textures and the constants
        const uint32_t order = registers[0x28 + i / 2] >> i % 2 * 12 & 0xFFF, constants = registers[0xF6 + i / 2] >> (4 + i % 2 * 10) & 0x3FF;
        key.add(order | constants << 16);
    }
    return s_fragments.find(key, [&] { return build_fragment_setup(keepsAlpha, testsAlpha); });
}

const VertexSetup& find_vertex_setup(const FragmentSetup& fragment, bool viewSpace) noexcept {
    const uint32_t* const registers = g_gxState.xfRegCache.data();
    VertexMemory::Key key;
    key.add(uint32_t(reinterpret_cast<uintptr_t>(&fragment)) | uint32_t(viewSpace));
    key.add(g_gxState.cpRegCache[0x50]);
    key.add(g_gxState.cpRegCache[0x60]);
    for (uint32_t i = 0; i < 4; i++) {
        key.add(registers[0x0E + i]);
    }
    uint32_t coords = 0;
    for (uint32_t i = 0; i < fragment.coordCount; i++) {
        coords = std::max(coords, fragment.coordMap[i] + 1u);
    }
    if (coords != 0) {
        key.add(registers[0x18] >> 6);  // the rest names the matrix of the positions
        key.add(registers[0x19]);
        for (uint32_t i = 0; i < coords; i++) {
            key.add(registers[0x40 + i]);
            key.add(registers[0x50 + i]);
        }
    }
    return s_vertices.find(key, [&] { return build_vertex_setup(fragment, viewSpace); });
}

void limit_setups() noexcept {
    if (s_fragments.is_full() || s_vertices.is_full()) {
        s_fragments.clear();
        s_vertices.clear();
    }
}

}  // namespace vita::gx
