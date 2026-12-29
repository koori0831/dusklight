/**
 * The buffer between the GX functions and the renderer. The game writes commands on its own thread,
 * and the drawing thread reads them on another core, like the GPU of the GameCube did.
 * The interface is that of lib/gx/fifo.cpp of Aurora (MIT license).
 */
#include "gx/fifo.hpp"

#include "dolphin/gx/__gx.h"

#include <dolphin/gd/GDGeometry.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <utility>

#include <vita/profile.hpp>

#include "../system/sampler.hpp"
#include "command_reader.hpp"
#include "drawing_thread.hpp"
#include "work_clock.hpp"

namespace aurora::gx::fifo {

namespace detail {
uint8_t* sBufferData = nullptr;
uint32_t sBufferSize = 0;
uint32_t sBufferCapacity = 0;
bool sInDisplayList = false;
uint8_t* sDlBuffer = nullptr;
uint32_t sDlSize = 0;
uint32_t sDlWritePos = 0;
}  // namespace detail

namespace {

constexpr Module Log{"gx"};

/** The buffer starts over when the reader has caught up. Past the limit the game waits for that. */
constexpr uint32_t Capacity = 6 * 1024 * 1024, Limit = 4 * 1024 * 1024;
constexpr int Priority = 0x10000100 - 8, StackBytes = 512 * 1024;  // before threads that load and unpack files
constexpr uint32_t SpinMicroseconds = 30;
/** Commands go to the reader in pieces of this size, so that it is not woken for every small draw. */
constexpr uint32_t Piece = 8192;

bool sFrameActive = false;
std::atomic<DrawDoneCallback> sDrawDone{nullptr};

// Positions in the stream count all bytes since the start, modulo 2^32.
uint32_t sStreamBase = 0;  // of the first byte in the buffer. Changes only while the reader has nothing to do
std::atomic<uint32_t> sPublished{0}, sProcessed{0};
std::atomic<bool> sReaderSleeps{false}, sWriterSleeps{false};
SceUID sReaderWake = -1, sWriterWake = -1;
std::atomic<uint32_t> sReaderIdle{0}, sWriterIdle{0};  // microseconds
uint32_t sReaderIdleSinceStart = 0;

/** Waits until there is something after `processed`. Between the draws of a frame that takes no sleep. */
uint32_t waitForCommands(uint32_t processed) noexcept {
    const vita::gx::Working working(vita::gx::Work::Waits);
    const uint64_t start = sceKernelGetProcessTimeWide();
    uint32_t published;
    while ((published = sPublished.load(std::memory_order_acquire)) == processed) {
        if (sceKernelGetProcessTimeWide() - start < SpinMicroseconds) {
            continue;
        }
        sReaderSleeps.store(true);
        if (sPublished.load() == processed) {
            sceKernelWaitSema(sReaderWake, 1, nullptr);
        }
        sReaderSleeps.store(false);
    }
    const auto idle = uint32_t(sceKernelGetProcessTimeWide() - start);
    sReaderIdle.fetch_add(idle, std::memory_order_relaxed);
    sReaderIdleSinceStart += idle;
    return published;
}

int readerThread(SceSize, void*) {
    uint32_t processed = sProcessed.load();
    for (;;) {
        uint32_t published = sPublished.load(std::memory_order_acquire);
        if (published == processed) {
            published = waitForCommands(processed);
        }
        const vita::gx::ReadResult result = vita::gx::read_commands(detail::sBufferData + (processed - sStreamBase), published - processed);
        if (result.drawDone) {
            if (const DrawDoneCallback callback = sDrawDone.load()) {
                callback();
            }
        }
        processed += result.bytes;
        sProcessed.store(processed);
        if (sWriterSleeps.load() && sWriterSleeps.exchange(false)) {
            sceKernelSignalSema(sWriterWake, 1);
        }
    }
    return 0;
}

void publishAll() noexcept {
    sPublished.store(sStreamBase + detail::sBufferSize);
    if (sReaderSleeps.load() && sReaderSleeps.exchange(false)) {
        sceKernelSignalSema(sReaderWake, 1);
    }
}

}  // namespace

ProcessingMode processing_mode() noexcept { return ProcessingMode::Thread; }

void init() {
    detail::sBufferData = static_cast<uint8_t*>(std::malloc(Capacity));
    AURORA_ASSERT(detail::sBufferData != nullptr, "no memory for the commands");
    detail::sBufferCapacity = Capacity;
    sReaderWake = sceKernelCreateSema("commands", 0, 0, 1 << 20, nullptr);
    sWriterWake = sceKernelCreateSema("commands read", 0, 0, 1 << 20, nullptr);
    const SceUID thread = vita::create_game_thread("drawing", readerThread, Priority, StackBytes, SCE_KERNEL_CPU_MASK_USER_1);
    AURORA_ASSERT(thread >= 0, "no drawing thread: 0x{:08X}", uint32_t(thread));
    sceKernelStartThread(thread, 0, nullptr);
}

void begin_frame() noexcept { sFrameActive = true; }
void end_frame() noexcept { sFrameActive = false; }

void write_data_grow(const void*, uint32_t length) {
    // The reader may be at work in the buffer, so it stays where it is.
    Log.fatal("no room for {} bytes after {} bytes of commands", length, detail::sBufferSize);
}

void patch_u32(uint32_t offset, uint32_t value) {
    const uint32_t swapped = bswap(value);
    std::memcpy(detail::sBufferData + offset, &swapped, sizeof swapped);
}

/** Somebody waits for the end of the drawing without asking the reader for it. */
static bool endsWithDrawDone() noexcept {
    const uint8_t* const last = detail::sBufferData + detail::sBufferSize - 5;
    return detail::sBufferSize >= 5 && last[0] == GX_LOAD_BP_REG && last[1] == GX_BP_REG_DRAWDONE;
}

void publish() noexcept {
    if (detail::sInDisplayList) {
        return;
    }
    if (detail::sBufferSize > Limit) {
        drain();
    } else if (sFrameActive && (sStreamBase + detail::sBufferSize - sPublished.load(std::memory_order_relaxed) >= Piece || endsWithDrawDone())) {
        publishAll();
    }
}

void finish_draw() noexcept { publish(); }

/** Waits until the reader is done with everything that was published. What came later moves to the start of the buffer. */
static void waitForReader() noexcept {
    const uint32_t target = sPublished.load(std::memory_order_relaxed);
    if (sProcessed.load(std::memory_order_acquire) != target) {
        VITA_ZONE("waits for the drawing");
        const uint64_t start = sceKernelGetProcessTimeWide();
        while (sProcessed.load() != target) {
            sWriterSleeps.store(true);
            if (sProcessed.load() != target) {
                sceKernelWaitSema(sWriterWake, 1, nullptr);
            }
            sWriterSleeps.store(false);
        }
        sWriterIdle.fetch_add(uint32_t(sceKernelGetProcessTimeWide() - start), std::memory_order_relaxed);
    }
    const uint32_t rest = sStreamBase + detail::sBufferSize - target;
    if (rest != 0) {
        std::memmove(detail::sBufferData, detail::sBufferData + (target - sStreamBase), rest);
    }
    sStreamBase = target;
    detail::sBufferSize = rest;
}

void drain() {
    publishAll();
    waitForReader();
}

DrawDoneCallback set_draw_done_callback(DrawDoneCallback callback) noexcept { return sDrawDone.exchange(callback); }

void begin_display_list(uint8_t* buffer, uint32_t size) {
    detail::sInDisplayList = true;
    detail::sDlBuffer = buffer;
    detail::sDlSize = size;
    detail::sDlWritePos = 0;
}

uint32_t end_display_list() {
    // The size of a display list is a multiple of 32. Zero is the command that does nothing.
    const uint32_t padded = (detail::sDlWritePos + 31) & ~31u;
    const uint32_t end = std::min(padded, detail::sDlSize);
    if (detail::sDlWritePos < end) {
        std::memset(detail::sDlBuffer + detail::sDlWritePos, 0, end - detail::sDlWritePos);
    }
    detail::sInDisplayList = false;
    detail::sDlBuffer = nullptr;
    detail::sDlSize = 0;
    detail::sDlWritePos = 0;
    return padded;
}

bool in_display_list() { return detail::sInDisplayList; }

const uint8_t* get_buffer_data() { return detail::sBufferData; }
uint32_t get_buffer_size() { return detail::sBufferSize; }
void clear_buffer() { drain(); }

}  // namespace aurora::gx::fifo

namespace vita::gx {

using namespace aurora::gx;

void start_drawing_thread() {
    fifo::init();
}

void run_on_drawing_thread(void (*function)()) noexcept {
    fifo::write_u8(CommandPrefix);
    fifo::write_u16(RunCommand);
    fifo::write_u32(uint32_t(reinterpret_cast<uintptr_t>(function)));
    fifo::publishAll();
}

void wait_for_drawing_thread() noexcept {
    fifo::drain();
}

void wait_for_published_commands() noexcept {
    fifo::waitForReader();
}

void start_part(const char* name) noexcept {
    if (fifo::detail::sInDisplayList) {
        return;
    }
    fifo::write_u8(CommandPrefix);
    fifo::write_u16(PartCommand);
    fifo::write_u32(uint32_t(reinterpret_cast<uintptr_t>(name)));
}

static void prepare(PrepareStep step) noexcept {
    // The front end keeps some registers for the next draw.
    if (__gx->dirtyState != 0) {
        __GXSetDirtyState();
    }
    fifo::write_u8(CommandPrefix);
    fifo::write_u16(PrepareCommand);
    fifo::write_u8(uint8_t(step));
}

void begin_preparing() noexcept {
    prepare(PrepareStep::Begin);
}

void end_preparing() noexcept {
    prepare(PrepareStep::End);
}

void prepare_without_last_stage() noexcept {
    prepare(PrepareStep::WithoutLastStage);
}

uint32_t all_waiting_time() noexcept {
    return fifo::sReaderIdleSinceStart;
}

uint32_t take_drawing_idle_time() noexcept {
    return fifo::sReaderIdle.exchange(0, std::memory_order_relaxed);
}

uint32_t take_command_bytes() noexcept {
    static uint32_t s_last = 0;
    const uint32_t now = fifo::sProcessed.load(std::memory_order_relaxed);
    return now - std::exchange(s_last, now);
}

uint32_t take_drawing_wait_time() noexcept {
    return fifo::sWriterIdle.exchange(0, std::memory_order_relaxed);
}

}  // namespace vita::gx
