#include "gpu_memory.hpp"

#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>

#include <algorithm>
#include <atomic>
#include <bit>

#include "internal.hpp"

namespace vita::gx {
namespace {

constexpr aurora::Module Log{"gxm"};
constexpr uint32_t PieceAlignment = 64;

}  // namespace

bool check(int result, const char* what) noexcept {
    if (result >= 0) {
        return true;
    }
    // A line takes 12 ms on the memory card, and what fails once mostly fails in every picture.
    static std::atomic<uint32_t> s_failures{0};
    const uint32_t failures = s_failures.fetch_add(1, std::memory_order_relaxed) + 1;
    if (failures <= 20 || std::has_single_bit(failures)) {
        Log.error("{} failed: 0x{:08X}, failure {}", what, uint32_t(result), failures);
    }
    return false;
}

bool allocate_block(GpuBlock& block, const char* name, Placement placement, uint32_t size, bool gpuWrites) noexcept {
    const bool video = placement == Placement::VideoMemory;
    const uint32_t alignment = video ? 256 * 1024 : 4096;
    size = (std::max(size, 1u) + alignment - 1) & ~(alignment - 1);
    block.id = sceKernelAllocMemBlock(
        name, video ? SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW : SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size, nullptr);
    void* base = nullptr;
    if (!check(block.id, name) || !check(sceKernelGetMemBlockBase(block.id, &base), name)) {
        return false;
    }
    if (!check(sceGxmMapMemory(base, size, gpuWrites ? SCE_GXM_MEMORY_ATTRIB_RW : SCE_GXM_MEMORY_ATTRIB_READ), name)) {
        sceKernelFreeMemBlock(block.id);
        return false;
    }
    block.base = static_cast<uint8_t*>(base);
    block.size = size;
    return true;
}

bool allocate_program_memory(GpuBlock& block, const char* name, uint32_t size, bool vertex, unsigned int& offset) noexcept {
    size = (size + 4095) & ~4095u;
    block.id = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size, nullptr);
    void* base = nullptr;
    if (!check(block.id, name) || !check(sceKernelGetMemBlockBase(block.id, &base), name)) {
        return false;
    }
    block.base = static_cast<uint8_t*>(base);
    block.size = size;
    return check(vertex ? sceGxmMapVertexUsseMemory(base, size, &offset) : sceGxmMapFragmentUsseMemory(base, size, &offset), name);
}

bool GpuPool::grow(uint32_t least) noexcept {
    const uint32_t size = std::max(least, mBlockSize);
    GpuBlock block;
    // The video memory first. It is faster for the GPU, and the main memory is for the game.
    if (!allocate_block(block, mName, Placement::VideoMemory, size, true) &&
        !allocate_block(block, mName, Placement::MainMemory, size, true)) {
        return false;
    }
    mFree.emplace(block.base, block.size);
    mCapacity += block.size;
    return true;
}

uint8_t* GpuPool::take(uint32_t size) noexcept {
    for (auto it = mFree.begin(); it != mFree.end(); ++it) {
        if (it->second < size) {
            continue;
        }
        uint8_t* const memory = it->first;
        const uint32_t rest = it->second - size;
        mFree.erase(it);
        if (rest != 0) {
            mFree.emplace(memory + size, rest);
        }
        mTaken.emplace(memory, size);
        mUsed += size;
        return memory;
    }
    return nullptr;
}

uint8_t* GpuPool::allocate(uint32_t size) noexcept {
    size = (std::max(size, 1u) + PieceAlignment - 1) & ~(PieceAlignment - 1);
    uint8_t* memory = take(size);
    if (memory == nullptr && grow(size)) {
        memory = take(size);
    }
    return memory;
}

void GpuPool::release(uint8_t* memory) noexcept {
    const auto taken = mTaken.find(memory);
    if (taken == mTaken.end()) {
        return;
    }
    uint32_t size = taken->second;
    mTaken.erase(taken);
    mUsed -= size;
    // Joins the free neighbours. Two blocks that happen to touch may join too: both stay for good.
    auto next = mFree.lower_bound(memory);
    if (next != mFree.end() && memory + size == next->first) {
        size += next->second;
        next = mFree.erase(next);
    }
    if (next != mFree.begin()) {
        const auto before = std::prev(next);
        if (before->first + before->second == memory) {
            before->second += size;
            return;
        }
    }
    mFree.emplace(memory, size);
}

}  // namespace vita::gx
