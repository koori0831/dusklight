#pragma once
/** Memory that the GPU reaches: large blocks, and a pool of small pieces for textures. */
#include <psp2/types.h>

#include <cstdint>
#include <map>
#include <vector>

namespace vita::gx {

/** Logs a failed call. True if `result` is a success. */
bool check(int result, const char* what) noexcept;

enum class Placement { VideoMemory, MainMemory };

struct GpuBlock {
    SceUID id = -1;
    uint8_t* base = nullptr;
    uint32_t size = 0;
};

/** Allocates and maps a block. `gpuWrites` is for render targets. */
bool allocate_block(GpuBlock& block, const char* name, Placement placement, uint32_t size, bool gpuWrites) noexcept;

/** Memory for shader code, which GXM maps in its own way. */
bool allocate_program_memory(GpuBlock& block, const char* name, uint32_t size, bool vertex, unsigned int& offset) noexcept;

/** Pieces of large blocks, first fit. Grows by a block when it is full. */
class GpuPool {
public:
    GpuPool(const char* name, uint32_t blockSize) : mName(name), mBlockSize(blockSize) {}

    /** At least 64-byte aligned, which every texture and palette needs. Null when there is no memory left. */
    uint8_t* allocate(uint32_t size) noexcept;
    void release(uint8_t* memory) noexcept;

    uint32_t used() const { return mUsed; }
    uint32_t capacity() const { return mCapacity; }

private:
    bool grow(uint32_t least) noexcept;
    uint8_t* take(uint32_t size) noexcept;

    const char* mName;
    uint32_t mBlockSize;
    uint32_t mUsed = 0, mCapacity = 0;
    std::map<uint8_t*, uint32_t> mFree;  // by address
    std::map<uint8_t*, uint32_t> mTaken;
};

}  // namespace vita::gx
