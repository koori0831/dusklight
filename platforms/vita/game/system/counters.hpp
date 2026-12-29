#pragma once
/** What the processor itself counts: how long it waits for code and data, and why. For the log. */

namespace vita {

enum class MeasuredThread { Game, Drawing };

/** Once a picture, on the thread itself. */
void count_waits(MeasuredThread which) noexcept;

/** Writes to the log how long a step to another page takes, for each kind of memory. */
void measure_memory() noexcept;

}  // namespace vita
