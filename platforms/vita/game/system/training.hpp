#pragma once

namespace vita {

#ifdef VITA_TRAINING
/** Once a frame: writes now and then what the code did so far. */
void write_training() noexcept;
#else
inline void write_training() noexcept {}
#endif

}  // namespace vita
