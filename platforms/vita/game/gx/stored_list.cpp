/**
 * A material sets about a hundred registers, one command for each, and nearly all of them have that value already. Here
 * they are kept as plain values, which takes a fraction of the time to compare.
 */
#include "stored_list.hpp"

#include <dolphin/gd/GDGeometry.h>
#include <dolphin/gx/GXAurora.h>

#include <array>
#include <bitset>
#include <cstdlib>
#include <cstring>
#include <new>
#include <utility>
#include <vector>

#include "command_reader.hpp"
#include "device.hpp"
#include "gx/gx.hpp"
#include "gx/regs.hpp"
#include "internal.hpp"
#include "registers.hpp"

namespace vita::gx {
namespace {

using namespace aurora::gx;

constexpr aurora::Module Log{"lists"};

constexpr uint32_t Buckets = 2048, AgePeriod = 64;
constexpr uint32_t WholeRegister = 0xFFFFFF;
constexpr uint32_t StageMemory = 0x1000;  // where the registers of the vertex stage begin
constexpr uint32_t ViewBegin = 0x1A, ViewEnd = 0x27;  // those of the viewport and the projection
constexpr uint32_t MaskName = 0xFE;

/** The parts of a register that a command sets. */
struct PartOfRegister {
    uint32_t mask, value;
};
struct VertexRegister {
    uint32_t name, value;
};

/** What there is of each kind follows the struct in the order of the counts. */
struct StoredList {
    uint32_t number, lastFrame;
    StoredList* next;         // in the same bucket
    uint32_t vertexChanges;   // g_vertexChanges after the last use of the list
    uint16_t registers, colors, parts, vertexRegisters, arrays, textures;
    uint16_t stageWords;      // runs of registers: the first one and their number << 16, and their values
    uint32_t restBytes;       // commands to run as they are

    const uint32_t* words() const { return reinterpret_cast<const uint32_t*>(this + 1); }
};

std::array<StoredList*, Buckets> s_lists{};

uint32_t load_word(const uint8_t* at) noexcept {
    uint32_t value;
    std::memcpy(&value, at, sizeof value);
    return std::byteswap(value);
}

/** Sorts the commands of a list by what they set. Of several values for the same thing the last one is left. */
class Digest {
public:
    /** False if the list holds something that has to happen in its order. */
    bool read(const uint8_t* at, const uint8_t* const end) {
        while (at < end) {
            const uint32_t left = uint32_t(end - at);
            switch (*at) {
            case GX_NOP:
                at++;
                break;
            case GX_LOAD_BP_REG:
                if (left < 5 || !add_register(load_word(at + 1))) {
                    return false;
                }
                at += 5;
                break;
            case GX_LOAD_CP_REG:
                if (left < 6) {
                    return false;
                }
                add_vertex_register(at[1], load_word(at + 2));
                at += 6;
                break;
            case GX_LOAD_XF_REG: {
                const uint32_t header = left < 5 ? 0 : load_word(at + 1), words = (header >> 16) + 1, bytes = 5 + 4 * words;
                if (left < bytes) {
                    return false;
                }
                add_stage(uint16_t(header), words, at);
                at += bytes;
                break;
            }
            case GX_AURORA: {
                const uint32_t bytes = add_extension(at + 1, left - 1);
                if (bytes == 0) {
                    return false;
                }
                at += 1 + bytes;
                break;
            }
            default:
                return false;
            }
        }
        return mMask == WholeRegister;
    }

    StoredList* store() const {
        std::vector<uint32_t> words;
        StoredList list{};
        for (uint32_t name = 1; name < mRegisters.size(); name++) {
            if (mRegisters[name].mask == WholeRegister) {
                words.push_back(name << 24 | mRegisters[name].value);
                list.registers++;
            }
        }
        for (const uint32_t color : mColors) {
            if (color != 0) {
                words.push_back(color);
                list.colors++;
            }
        }
        for (uint32_t name = 0; name < mRegisters.size(); name++) {
            // The first register loses its value whenever the vertex stage gets the same numbers
            if (const auto [mask, value] = mRegisters[name]; mask != 0 && (mask != WholeRegister || name == 0)) {
                words.insert(words.end(), {mask, name << 24 | value});
                list.parts++;
            }
        }
        list.vertexRegisters = uint16_t(mVertexRegisters.size());
        add(words, mVertexRegisters);
        list.arrays = uint16_t(mArrays.size());
        add(words, mArrays);
        list.textures = uint16_t(mTextures.size());
        add(words, mTextures);
        const size_t stages = words.size();
        for (uint32_t i = 0; i < XfRegCount; i++) {
            if (!mHasStage.test(i)) {
                continue;
            }
            const size_t header = words.size();
            const uint32_t first = i;
            words.push_back(0);
            for (; i < XfRegCount && mHasStage.test(i); i++) {
                words.push_back(mStage[i]);
            }
            words[header] = first | (i - first) << 16;
        }
        list.stageWords = uint16_t(words.size() - stages);
        return allocate(list, words, mRest.data(), uint32_t(mRest.size()));
    }

    static StoredList* store_as_it_is(const uint8_t* commands, uint32_t size) { return allocate({}, {}, commands, size); }

private:
    static StoredList* allocate(StoredList list, const std::vector<uint32_t>& words, const uint8_t* rest, uint32_t restBytes) {
        const size_t wordBytes = words.size() * sizeof(uint32_t);
        list.restBytes = restBytes;
        auto* const memory = static_cast<uint8_t*>(std::malloc(sizeof list + wordBytes + restBytes));
        AURORA_ASSERT(memory != nullptr, "no memory for a display list");
        std::memcpy(memory + sizeof list, words.data(), wordBytes);
        std::memcpy(memory + sizeof list + wordBytes, rest, restBytes);
        return new (memory) StoredList(list);
    }

    template <typename T>
    static void add(std::vector<uint32_t>& words, const std::vector<T>& values) {
        static_assert(sizeof(T) % sizeof(uint32_t) == 0);
        const size_t start = words.size();
        words.resize(start + values.size() * sizeof(T) / sizeof(uint32_t));
        std::memcpy(words.data() + start, values.data(), values.size() * sizeof(T));
    }

    bool add_register(uint32_t command) {
        const uint32_t name = command >> 24, value = command & WholeRegister;
        if (name == MaskName) {
            mMask = value;
            return true;
        }
        const uint32_t mask = std::exchange(mMask, WholeRegister);
        if (is_color(name)) {
            mColors[&known_color(command) - g_knownColors.data()] = command;
            return mask == WholeRegister;
        }
        // The end of the drawing, tokens, a copy of the frame and the load of a palette are more than a value.
        // Others share numbers with the vertex stage, where the last one counts.
        if ((name >= 0x45 && name <= 0x48) || name == 0x52 || name == 0x64 || name == 0x65 || (name == 0 && mHasSharedNumbers)) {
            return false;
        }
        PartOfRegister& all = mRegisters[name];
        all = {all.mask | mask, (all.value & ~mask) | (value & mask)};
        return true;
    }

    void add_vertex_register(uint32_t name, uint32_t value) {
        for (VertexRegister& known : mVertexRegisters) {
            if (known.name == name) {
                known.value = value;
                return;
            }
        }
        mVertexRegisters.push_back({name, value});
    }

    void add_stage(uint32_t address, uint32_t words, const uint8_t* command) {
        const uint32_t first = address - StageMemory;
        if (address < StageMemory || first + words > XfRegCount || (first < ViewEnd && first + words > ViewBegin)) {
            mRest.insert(mRest.end(), command, command + 5 + 4 * words);
            return;
        }
        for (uint32_t i = 0; i < words; i++) {
            mStage[first + i] = load_word(command + 5 + 4 * i);
            mHasStage.set(first + i);
            mHasSharedNumbers |= first + i == 0x09 || first + i == 0x3F;
        }
    }

    /** Returns the size of the command, or zero. */
    uint32_t add_extension(const uint8_t* const at, uint32_t left) {
        aurora::ByteReader reader{at, left};
        const uint32_t command = left < 2 ? 0 : reader.read<uint16_t>();
        if (command >= GX_AURORA_LOAD_ARRAYBASE && command <= (GX_AURORA_LOAD_ARRAYBASE | 0x0F)) {
            if (left < ArrayCommandBytes) {
                return 0;
            }
            const ArrayUse use = read_array(command, reader);
            std::erase_if(mArrays, [&](const ArrayUse& other) { return other.attribute == use.attribute; });
            mArrays.push_back(use);
            return ArrayCommandBytes;
        }
        if (command == GX_AURORA_LOAD_TEXOBJ && left >= TextureCommandBytes) {
            const TextureSetting setting = read_texture(reader);
            std::erase_if(mTextures, [&](const TextureSetting& other) { return other.map == setting.map; });
            mTextures.push_back(setting);
            return TextureCommandBytes;
        }
        return 0;
    }

    uint32_t mMask = WholeRegister;
    std::array<PartOfRegister, 256> mRegisters{};
    std::array<uint32_t, 16> mColors{};
    std::vector<VertexRegister> mVertexRegisters;
    std::vector<ArrayUse> mArrays;
    std::vector<TextureSetting> mTextures;
    std::array<uint32_t, XfRegCount> mStage{};
    std::bitset<XfRegCount> mHasStage;
    bool mHasSharedNumbers = false;
    std::vector<uint8_t> mRest;
};

StoredList& find_list(uint32_t number) noexcept {
    StoredList* list = s_lists[number % Buckets];
    while (list != nullptr && list->number != number) {
        list = list->next;
    }
    AURORA_ASSERT(list != nullptr, "the list {} is not there", number);
    return *list;
}

/** The values of a kind, and `words` moves on to the next one. */
template <typename T>
const T* take(const uint32_t*& words, uint32_t count) noexcept {
    const T* const values = reinterpret_cast<const T*>(words);
    words += count * sizeof(T) / sizeof(uint32_t);
    return values;
}

}  // namespace

void store_list(uint32_t number, const uint8_t* commands, uint32_t size) noexcept {
    Digest digest;
    StoredList* const list = digest.read(commands, commands + size) ? digest.store() : Digest::store_as_it_is(commands, size);
    list->number = number;
    list->vertexChanges = g_vertexChanges - 1;
    list->next = s_lists[number % Buckets];
    s_lists[number % Buckets] = list;
}

void run_list(uint32_t number) noexcept {
    StoredList& list = find_list(number);
    list.lastFrame = frame_number();
    const uint32_t* words = list.words();
    for (uint32_t ahead = 32; ahead < 256; ahead += 32) {
        __builtin_prefetch(reinterpret_cast<const uint8_t*>(&list) + ahead);
    }

    const uint32_t* const known = g_gxState.bpRegCache.data();
    if (known[MaskName] != WholeRegister) {
        set_register(MaskName << 24 | WholeRegister);
    }
    for (const uint32_t* const end = words + list.registers; words < end; words++) {
        if (known[*words >> 24] != *words) {
            set_register(*words);
        }
    }
    for (const uint32_t* const end = words + list.colors; words < end; words++) {
        if (known_color(*words) != *words) {
            set_register(*words);
        }
    }
    const PartOfRegister* const parts = take<PartOfRegister>(words, list.parts);
    for (uint32_t i = 0; i < list.parts; i++) {
        const auto [mask, value] = parts[i];
        const uint32_t name = value >> 24;
        if (((known[name] ^ value) & mask) != 0 || !g_gxState.bpRegValid.test(name)) {
            set_register(MaskName << 24 | mask);
            set_register(value);
        }
    }

    const VertexRegister* const vertexRegisters = take<VertexRegister>(words, list.vertexRegisters);
    const ArrayUse* const arrays = take<ArrayUse>(words, list.arrays);
    if (list.vertexChanges != g_vertexChanges) {
        for (uint32_t i = 0; i < list.vertexRegisters; i++) {
            set_vertex_register(vertexRegisters[i].name, vertexRegisters[i].value);
        }
        for (uint32_t i = 0; i < list.arrays; i++) {
            set_array(arrays[i]);
        }
        list.vertexChanges = g_vertexChanges;
    }

    const TextureSetting* const textures = take<TextureSetting>(words, list.textures);
    for (uint32_t i = 0; i < list.textures; i++) {
        set_texture(textures[i]);
    }

    for (const uint32_t* const end = words + list.stageWords; words < end;) {
        const uint32_t first = *words & 0xFFFF, count = *words >> 16;
        words++;
        for (uint32_t i = first; i < first + count; i++, words++) {
            if (g_gxState.xfRegCache[i] != *words || !g_gxState.xfRegValid.test(i)) {
                const uint32_t swapped = std::byteswap(*words);
                set_stage(StageMemory + i, reinterpret_cast<const uint8_t*>(&swapped), 1);
            }
        }
    }
    if (list.restBytes != 0) {
        read_commands(reinterpret_cast<const uint8_t*>(words), list.restBytes);
    }
}

void age_lists() noexcept {
    const uint32_t now = frame_number();
    for (uint32_t bucket = now % AgePeriod; bucket < Buckets; bucket += AgePeriod) {
        for (StoredList** place = &s_lists[bucket]; *place != nullptr;) {
            StoredList* const list = *place;
            if (now - list->lastFrame > PicturesToKeep) {
                *place = list->next;
                std::free(list);
            } else {
                place = &list->next;
            }
        }
    }
}

}  // namespace vita::gx
