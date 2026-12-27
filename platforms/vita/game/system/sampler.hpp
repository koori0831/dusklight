#pragma once
/** Looks many times a second at what the threads of the game are doing, for tools/profile.py. */
#include <psp2/kernel/threadmgr.h>

namespace vita {

/**
 * Creates a thread as sceKernelCreateThread does. In a build with VITA_SAMPLER the first call starts
 * the sampler as well, which looks at all of these threads and writes profile.bin to the data folder.
 */
SceUID create_game_thread(const char* name, SceKernelThreadEntry entry, int priority, SceSize stackBytes, int cpuMask);

}  // namespace vita
