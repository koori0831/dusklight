#pragma once

namespace vita {

/** Folder for everything the game reads and writes on the memory card. */
constexpr const char* DataFolder = "ux0:data/dusklight_vita";

/** Starts the log file dusklight.log in the data folder. */
void open_log();

}  // namespace vita
