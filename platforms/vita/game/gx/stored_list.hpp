#pragma once
/** Display lists that the drawing thread keeps, see vita/known_list.hpp. */
#include <cstdint>

namespace vita::gx {

/** Pictures after which an unused list is given up. The game sends it again when it was not in use for half of that. */
constexpr uint32_t PicturesToKeep = 1200;

/** Takes a list out of the stream. Everything in it stays valid for as long as the list has this number. */
void store_list(uint32_t number, const uint8_t* commands, uint32_t size) noexcept;

/** Does what the commands of the list say. */
void run_list(uint32_t number) noexcept;

/** Drops what was not used for a while. At the start of a frame. */
void age_lists() noexcept;

}  // namespace vita::gx
