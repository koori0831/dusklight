#include <vita/quick_gx.hpp>

#include <arm_neon.h>

#include <cstring>
#include <vector>

#include "dolphin/gx/__gx.h"
#include "drawing_thread.hpp"
#include "gx/fifo.hpp"
#include "leaves.hpp"

namespace vita {
namespace {

using namespace aurora;
using namespace aurora::gx;

constexpr Module Log{"gx"};
constexpr u32 HeaderBytes = 5, NotRecorded = 0xFFFFFFFF;

/** The command that writes to the matrix memory, up to its data. */
void write_header(u8* out, u16 address, u32 numbers) {
    out[0] = GX_LOAD_XF_REG;
    out[1] = 0;
    out[2] = u8(numbers - 1);
    out[3] = u8(address >> 8);
    out[4] = u8(address);
}

uint8x16_t load_swapped(const float* numbers) { return vrev32q_u8(vreinterpretq_u8_f32(vld1q_f32(numbers))); }

/** Room for the data of a command. The buffer has far more of it than the largest one needs. */
u8* take(u32 bytes) {
    using namespace fifo::detail;
    AURORA_ASSERT(!sInDisplayList && bytes <= sBufferCapacity - sBufferSize, "no room for {} bytes of leaves", bytes);
    u8* const place = sBufferData + sBufferSize;
    sBufferSize += bytes;
    return place;
}

}  // namespace

void load_matrix_3x4(u16 address, const float (*matrix)[4]) {
    u8 command[HeaderBytes + 48];
    write_header(command, address, 12);
    for (u32 row = 0; row < 3; row++) {
        vst1q_u8(command + HeaderBytes + row * 16, load_swapped(matrix[row]));
    }
    fifo::write_data(command, sizeof command);
}

void load_matrix_3x3(u16 address, const float* matrix, u32 rowLength) {
    u8 command[HeaderBytes + 36];
    write_header(command, address, 9);
    u8* out = command + HeaderBytes;
    for (u32 row = 0; row < 3; row++, out += 12) {
        const float32x2_t xy = vld1_f32(matrix + row * rowLength);
        const float32x2_t z = vld1_dup_f32(matrix + row * rowLength + 2);
        vst1_u8(out, vrev32_u8(vreinterpret_u8_f32(xy)));
        const u32 last = vget_lane_u32(vreinterpret_u32_u8(vrev32_u8(vreinterpret_u8_f32(z))), 0);
        std::memcpy(out + 8, &last, 4);
    }
    fifo::write_data(command, sizeof command);
}

namespace {

/** What the front end remembers of the registers that a reset sets. */
struct FrontEndStages {
    decltype(__gx->tref) tref;
    decltype(__gx->texmapId) texmapId;
    decltype(__gx->tevc) tevc;
    decltype(__gx->teva) teva;
    decltype(__gx->tevKsel) tevKsel;
    decltype(__gx->tImage0) tImage0;
    decltype(__gx->tMode0) tMode0;
    u32 iref, scale0, scale1;

    template <typename Copy>
    void each(Copy&& copy) {
        copy(tref, __gx->tref);
        copy(texmapId, __gx->texmapId);
        copy(tevc, __gx->tevc);
        copy(teva, __gx->teva);
        copy(tevKsel, __gx->tevKsel);
        copy(tImage0, __gx->tImage0);
        copy(tMode0, __gx->tMode0);
        copy(iref, __gx->iref);
        copy(scale0, __gx->IndTexScale0);
        copy(scale1, __gx->IndTexScale1);
    }
};

/** Writes of registers, without those that a later one undoes. */
std::vector<u8> last_writes(const u8* commands, u32 size) {
    constexpr u32 Bytes = 5;
    std::vector<u8> result;
    for (u32 at = 0; at < size; at += Bytes) {
        AURORA_ASSERT(commands[at] == GX_LOAD_BP_REG && commands[at + 1] != 0xFE, "a reset of the stages has a command 0x{:02X}", commands[at]);
        const u8 name = commands[at + 1];
        const bool shared = name >= 0xE0 && name <= 0xE7;  // two kinds of colors have the same number
        bool last = true;
        for (u32 later = at + Bytes; later < size && !shared; later += Bytes) {
            last &= commands[later + 1] != name;
        }
        if (last) {
            result.insert(result.end(), commands + at, commands + at + Bytes);
        }
    }
    return result;
}

}  // namespace

void reset_textures_and_stages(void (*textures)(), void (*stages)()) {
    static std::vector<u8> s_commands;
    static FrontEndStages s_frontEnd;
    if (fifo::detail::sInDisplayList) {
        textures();
        stages();
        return;
    }
    if (s_commands.empty()) {
        const u32 start = fifo::detail::sBufferSize;
        textures();
        const u32 middle = fifo::detail::sBufferSize;
        stages();
        const u8* const written = fifo::detail::sBufferData;
        s_commands.assign(written + start, written + middle);
        const std::vector<u8> rest = last_writes(written + middle, fifo::detail::sBufferSize - middle);
        s_commands.insert(s_commands.end(), rest.begin(), rest.end());
        s_frontEnd.each([](auto& mine, const auto& theirs) { std::memcpy(&mine, &theirs, sizeof mine); });
        return;
    }
    fifo::write_data(s_commands.data(), u32(s_commands.size()));
    s_frontEnd.each([](const auto& mine, auto& theirs) { std::memcpy(&theirs, &mine, sizeof mine); });
    __gx->bpSent = 1;
    __gx->dirtyState |= 3;
}

void RecordedCommands::begin() {
    mBytes.clear();
    mStart = fifo::detail::sInDisplayList ? NotRecorded : fifo::detail::sBufferSize;
}

void RecordedCommands::end() {
    if (mStart != NotRecorded) {
        const u8* const written = fifo::detail::sBufferData;
        mBytes.assign(written + mStart, written + fifo::detail::sBufferSize);
    }
}

void RecordedCommands::write() const {
    fifo::write_data(mBytes.data(), u32(mBytes.size()));
}

LeafBatch::LeafBatch(const batch::LeafTemplate& shape, const Vec* positions, const GXColor* alphas) {
    // As GXBegin does
    if (__gx->dirtyState != 0) {
        __GXSetDirtyState();
    }
    if (*reinterpret_cast<u32*>(&__gx->vNum) != 0) {
        __GXSendFlushPrim();
    }
    const auto address = [](const void* data) { return u32(reinterpret_cast<uintptr_t>(data)); };
    fifo::write_u8(gx::CommandPrefix);
    fifo::write_u16(gx::LeavesCommand);
    fifo::write_u32(address(&shape));
    fifo::write_u32(address(positions));
    fifo::write_u32(address(alphas));
    mCountAt = fifo::get_buffer_size();
    fifo::write_u32(0);
}

LeafBatch::~LeafBatch() {
    fifo::patch_u32(mCountAt, mCount);
    fifo::finish_draw();
}

void LeafBatch::add(const Mtx matrix, GXColor color) {
    u8* const out = take(sizeof(gx::Leaf));
    for (u32 row = 0; row < 3; row++) {
        vst1q_u8(out + row * 16, vreinterpretq_u8_f32(vld1q_f32(matrix[row])));
    }
    std::memcpy(out + offsetof(gx::Leaf, color), &color, sizeof color);
    mCount++;
}

}  // namespace vita
