#include "vita/threads.hpp"

namespace vita {
namespace {

struct Entry {
    /** The thread that has this entry, or 0. Only that thread reads and writes the variables. */
    std::atomic<uintptr_t> owner;
    ThreadVariables variables;
};

/** The game thread comes first in practice, since it is the first to ask. */
constinit Entry s_entries[48]{};

/** For a thread that found no entry left. It stays with these. */
thread_local ThreadVariables s_variables{};
thread_local bool s_hasNoEntry = false;

}  // namespace

ThreadVariables& thread_variables() noexcept {
    const uintptr_t thread = this_thread();
    for (Entry& entry : s_entries) {
        if (entry.owner.load(std::memory_order_relaxed) == thread) {
            return entry.variables;
        }
    }
    if (s_hasNoEntry) {
        return s_variables;
    }
    for (Entry& entry : s_entries) {
        uintptr_t nobody = 0;
        if (entry.owner.compare_exchange_strong(nobody, thread, std::memory_order_acquire)) {
            return entry.variables;
        }
    }
    s_hasNoEntry = true;
    return s_variables;
}

void release_thread_variables() noexcept {
    const uintptr_t thread = this_thread();
    for (Entry& entry : s_entries) {
        if (entry.owner.load(std::memory_order_relaxed) == thread) {
            entry.variables = {};
            entry.owner.store(0, std::memory_order_release);
            return;
        }
    }
}

}  // namespace vita
