#pragma once
/** A text log on the memory card. Every line is written at once, so it survives a crash. */

namespace viewer {

constexpr const char* DataFolder = "ux0:data/dusklight_vita";

void openLog();
void log(const char* format, ...) __attribute__((format(printf, 1, 2)));

/** Logs a failed SDK call. Returns whether the call went well. */
bool check(int result, const char* what);

}  // namespace viewer
