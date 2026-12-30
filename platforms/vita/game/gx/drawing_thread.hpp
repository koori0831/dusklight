#pragma once
/**
 * The thread that reads the command stream of the game. All of SceGxm is called from there. What it
 * reads from the memory of the game has to stay as it is until GXDrawDone, as on the GameCube.
 */
#include <dolphin/gx.h>
#include <dolphin/gx/GXAurora.h>

#include <cstdint>

namespace vita::gx {

/** Commands of our own in the stream, behind the prefix of those that Aurora adds. */
constexpr uint8_t CommandPrefix = GX_AURORA;
constexpr uint16_t RunCommand = 0x7F01;   // u32: address of a function without arguments
constexpr uint16_t ShapeCommand = 0x7F02; // u32: address, u32: size, u32: number of a list of draws, see shape_list.hpp
constexpr uint16_t BloomCommand = 0x7F03;    // BloomSettings, see effects.hpp
constexpr uint16_t LateCopyCommand = 0x7F04; // the next copy may wait, see vita/effects.hpp
constexpr uint16_t BackdropCommand = 0x7F05; // u8: whether draws go behind everything else
constexpr uint16_t LeavesCommand = 0x7F06;   // u32: LeafTemplate, u32: Vec*, u32: GXColor* or 0, u32: count, and each Leaf, see leaves.hpp

constexpr uint16_t StoreListCommand = 0x7F07; // u32: number, u32: size, and the commands of a list to keep and to run, see stored_list.hpp
constexpr uint16_t RunListCommand = 0x7F08;   // u32: number
constexpr uint16_t PartCommand = 0x7F09;      // u32: address of a name or 0, see start_part
/** u8: bytes of a particle, u8: corners, u32: count, u8: length of a gap, the gap, the corners and the particles, see particles.hpp */
constexpr uint16_t ParticlesCommand = 0x7F0A;

enum class PrepareStep : uint8_t { End, Begin, WithoutLastStage };
constexpr uint16_t PrepareCommand = 0x7F0B;   // u8: PrepareStep
constexpr uint16_t CallCommand = 0x7F0C;      // u32: address, u32: size of commands that stay there until they are read
constexpr uint16_t ShadowPictureCommand = 0x7F0D; // u8: number of the shadow whose picture follows, or 0xFF
constexpr uint16_t ShadowGroundCommand = 0x7F0E;  // u32: number, u32: count, two rows of a matrix, and each Vec, see shadows.hpp

void start_drawing_thread();

/** Runs a function there once everything before it in the stream is done. Does not wait. */
void run_on_drawing_thread(void (*function)()) noexcept;

void wait_for_drawing_thread() noexcept;
/** The same without the latest commands: those that nobody has asked the thread to read yet. */
void wait_for_published_commands() noexcept;

/** The commands from here on belong to a part of the picture whose time the log gives. Null: not to any. */
void start_part(const char* name) noexcept;

/**
 * Lists of draws in between show nothing: the drawing thread only makes what it needs to draw them later. Whatever
 * the commands in between set is as before at the end.
 */
void begin_preparing() noexcept;
void end_preparing() noexcept;
/** Takes the last stage and its coordinate from the material that is set. */
void prepare_without_last_stage() noexcept;

/** Microseconds that the drawing thread has waited for the game. Only for that thread. */
uint32_t all_waiting_time() noexcept;
/** The same since the last call. */
uint32_t take_drawing_idle_time() noexcept;
/** Microseconds since the last call that the game waited for the drawing thread. */
uint32_t take_drawing_wait_time() noexcept;
/** Bytes of commands that the drawing thread has read since the last call. Only for that thread. */
uint32_t take_command_bytes() noexcept;

}  // namespace vita::gx
