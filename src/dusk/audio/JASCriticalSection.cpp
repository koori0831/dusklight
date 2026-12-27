#include "JSystem/JAudio2/JASCriticalSection.h"

#include <tracy/Tracy.hpp>

#include <mutex>

#if TARGET_VITA
#include "vita/threads.hpp"

// Before the global objects that may use it
__attribute__((init_priority(101))) static vita::RecursiveMutex gAudioThreadMutex;
#else
static TracyLockable(std::recursive_mutex, gAudioThreadMutex);
#endif

JASCriticalSection::JASCriticalSection() {
    gAudioThreadMutex.lock();
}

JASCriticalSection::~JASCriticalSection() {
    gAudioThreadMutex.unlock();
}
