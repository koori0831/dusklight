#pragma once
/**
 * Remembers what the registers mean. A frame has hundreds of changes between a few dozen materials, and to look at the
 * numbers in the registers takes far less time than to work out a key for the shaders from them.
 */
#include "draw_state.hpp"

namespace vita::gx {

/** For the current registers. Valid until the next frame starts. */
const FragmentSetup& find_fragment_setup(bool keepsAlpha, bool testsAlpha) noexcept;
const VertexSetup& find_vertex_setup(const FragmentSetup& fragment, bool viewSpace) noexcept;

/** Starts over when there are too many. At the start of a frame. */
void limit_setups() noexcept;

}  // namespace vita::gx
