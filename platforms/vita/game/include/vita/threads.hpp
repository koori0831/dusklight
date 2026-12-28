#pragma once
/**
 * What the threads of the game need all the time, without the way through pthreads: a mutex, and variables
 * of each thread. The compiler has no quicker way to a thread_local on the Vita than a search through
 * two tables, and every allocation of the game asks for its thread and its heap.
 */
#include <psp2/kernel/threadmgr.h>

#include <atomic>
#include <cstdint>

class JKRHeap;
struct OSThread;

namespace vita {

/** Tells the calling thread from all others that run: the address of its own memory in the system. */
inline uintptr_t this_thread() noexcept {
    uintptr_t address;
    asm("mrc p15, 0, %0, c13, c0, 3" : "=r"(address));
    return address;
}

/**
 * Stands in for std::recursive_mutex. The system is only asked when another thread holds it. Threads get
 * it in the order in which they came, so one that takes it again at once does not keep the others waiting.
 */
class RecursiveMutex {
public:
    RecursiveMutex() = default;
    ~RecursiveMutex() {
        if (const SceUID semaphore = m_turn.load(std::memory_order_relaxed)) {
            sceKernelDeleteSema(semaphore);
        }
    }
    RecursiveMutex(const RecursiveMutex&) = delete;
    RecursiveMutex& operator=(const RecursiveMutex&) = delete;

    void lock() noexcept {
        const uintptr_t self = this_thread();
        if (m_owner.load(std::memory_order_relaxed) != self) {
            if (m_threads.fetch_add(1, std::memory_order_acquire) != 0) {
                sceKernelWaitSema(turn(), 1, nullptr);
            }
            m_owner.store(self, std::memory_order_relaxed);
        }
        m_depth++;
    }

    bool try_lock() noexcept {
        const uintptr_t self = this_thread();
        if (m_owner.load(std::memory_order_relaxed) != self) {
            int nobody = 0;
            if (!m_threads.compare_exchange_strong(nobody, 1, std::memory_order_acquire, std::memory_order_relaxed)) {
                return false;
            }
            m_owner.store(self, std::memory_order_relaxed);
        }
        m_depth++;
        return true;
    }

    void unlock() noexcept {
        if (--m_depth == 0) {
            m_owner.store(0, std::memory_order_relaxed);
            if (m_threads.fetch_sub(1, std::memory_order_release) > 1) {
                sceKernelSignalSema(turn(), 1);
            }
        }
    }

private:
    /**
     * The semaphore that threads wait at. It is made when two threads meet for the first time: the game
     * has thousands of heaps with a mutex each, and hardly any of them is ever used by two threads.
     */
    SceUID turn() noexcept {
        SceUID semaphore = m_turn.load(std::memory_order_acquire);
        if (semaphore == 0) {
            const SceUID made = sceKernelCreateSema("mutex", 0, 0, 0x7FFF, nullptr);
            if (m_turn.compare_exchange_strong(semaphore, made, std::memory_order_acq_rel)) {
                return made;
            }
            sceKernelDeleteSema(made);
        }
        return semaphore;
    }

    /** Threads that have the mutex or wait for it. */
    std::atomic<int> m_threads{0};
    std::atomic<uintptr_t> m_owner{0};
    int m_depth = 0;
    std::atomic<SceUID> m_turn{0};
};

struct ThreadVariables {
    JKRHeap* heap;
    OSThread* thread;
};

/** The variables of the calling thread. They start as null pointers. */
ThreadVariables& thread_variables() noexcept;

/** For the end of a thread: another one may get its variables. */
void release_thread_variables() noexcept;

}  // namespace vita
