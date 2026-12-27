#include "gxm_device.hpp"

#include <psp2/display.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "log.hpp"

namespace viewer {
namespace {

constexpr uint32_t MaxWidth = 960, MaxHeight = 544;
constexpr uint32_t VdmBytes = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
constexpr uint32_t VertexRingBytes = 1024 * 1024;
constexpr uint32_t FragmentRingBytes = SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE;
constexpr uint32_t PatcherBytes = 1024 * 1024;

uint32_t strideOf(uint32_t width) {
    return (width + 63) & ~63u;  // the display controller needs a multiple of 64 pixels
}

struct DisplayData {
    void* pixels;
    uint32_t width, height, stride;
    bool wait;
    const char* text;  // in Device::mTexts, GXM copies only this structure
};

void setFrameBuffer(void* pixels, uint32_t width, uint32_t height, uint32_t stride) {
    SceDisplayFrameBuf buffer{};
    buffer.size = sizeof buffer;
    buffer.base = pixels;
    buffer.pitch = stride;
    buffer.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    buffer.width = width;
    buffer.height = height;
    sceDisplaySetFrameBuf(&buffer, SCE_DISPLAY_SETBUF_NEXTFRAME);
}

/** Runs on GXM's display thread, when the GPU has finished the picture. */
void showPicture(const void* argument) {
    const auto& data = *static_cast<const DisplayData*>(argument);
    if (data.text != nullptr) {
        drawText({static_cast<uint32_t*>(data.pixels), data.stride, data.width, data.height}, 8, 8,
                 data.width > 800 ? 2 : 1, data.text);
    }
    setFrameBuffer(data.pixels, data.width, data.height, data.stride);
    if (data.wait) {
        sceDisplayWaitVblankStart();
    }
}

bool allocateUsse(GpuMemory& memory, const char* name, uint32_t size, bool vertex, unsigned int& offset) {
    size = (size + 4095) & ~4095u;
    memory.block = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size, nullptr);
    void* base = nullptr;
    if (!check(memory.block, name) || !check(sceKernelGetMemBlockBase(memory.block, &base), name)) {
        return false;
    }
    memory.base = static_cast<uint8_t*>(base);
    memory.size = size;
    return check(vertex ? sceGxmMapVertexUsseMemory(base, size, &offset) : sceGxmMapFragmentUsseMemory(base, size, &offset), name);
}

}  // namespace

bool allocate(GpuMemory& memory, const char* name, Placement placement, uint32_t size, bool gpuWrites) {
    const bool video = placement == Placement::VideoMemory;
    const uint32_t alignment = video ? 256 * 1024 : 4096;
    size = (std::max(size, 1u) + alignment - 1) & ~(alignment - 1);
    memory.block = sceKernelAllocMemBlock(
        name, video ? SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW : SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size, nullptr);
    void* base = nullptr;
    if (!check(memory.block, name) || !check(sceKernelGetMemBlockBase(memory.block, &base), name)) {
        return false;
    }
    memory.base = static_cast<uint8_t*>(base);
    memory.size = size;
    return check(sceGxmMapMemory(base, size, gpuWrites ? SCE_GXM_MEMORY_ATTRIB_RW : SCE_GXM_MEMORY_ATTRIB_READ), name);
}

void release(GpuMemory& memory) {
    if (memory.base != nullptr) {
        sceGxmUnmapMemory(memory.base);
    }
    if (memory.block >= 0) {
        sceKernelFreeMemBlock(memory.block);
    }
    memory = {};
}

bool Device::start() {
    SceGxmInitializeParams init{};
    init.displayQueueMaxPendingCount = DisplayBuffers - 1;
    init.displayQueueCallback = showPicture;
    init.displayQueueCallbackDataSize = sizeof(DisplayData);
    init.parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;
    if (!check(sceGxmInitialize(&init), "sceGxmInitialize")) {
        return false;
    }
    for (uint32_t i = 0; i < DisplayBuffers; i++) {
        if (!allocate(mDisplay[i], "display", Placement::VideoMemory, MaxWidth * MaxHeight * 4, true) ||
            !check(sceGxmSyncObjectCreate(&mSync[i]), "sceGxmSyncObjectCreate")) {
            return false;
        }
        std::memset(mDisplay[i].base, 0, mDisplay[i].size);
    }

    unsigned int usseOffset = 0;
    if (!allocate(mVdm, "vdm ring", Placement::MainMemory, VdmBytes) ||
        !allocate(mVertexRing, "vertex ring", Placement::MainMemory, VertexRingBytes) ||
        !allocate(mFragmentRing, "fragment ring", Placement::MainMemory, FragmentRingBytes) ||
        !allocateUsse(mFragmentUsse, "fragment usse ring", SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE, false, usseOffset)) {
        return false;
    }
    mHostMemory = std::malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE);
    SceGxmContextParams params{};
    params.hostMem = mHostMemory;
    params.hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
    params.vdmRingBufferMem = mVdm.base;
    params.vdmRingBufferMemSize = VdmBytes;
    params.vertexRingBufferMem = mVertexRing.base;
    params.vertexRingBufferMemSize = VertexRingBytes;
    params.fragmentRingBufferMem = mFragmentRing.base;
    params.fragmentRingBufferMemSize = FragmentRingBytes;
    params.fragmentUsseRingBufferMem = mFragmentUsse.base;
    params.fragmentUsseRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
    params.fragmentUsseRingBufferOffset = usseOffset;
    if (!check(sceGxmCreateContext(&params, &mContext), "sceGxmCreateContext")) {
        return false;
    }

    // The depth stays in the tile memory of the GPU. This buffer is only for the case that a scene
    // does not fit in the parameter buffer. It has room for 4x multisampling.
    if (!allocate(mDepth, "depth", Placement::MainMemory, (MaxWidth * 2) * (MaxHeight * 2) * 4, true) || !createPatcher()) {
        return false;
    }

    mNotifications = sceGxmGetNotificationRegion();
    for (uint32_t i = 0; i < 2 * NotificationRing; i++) {
        mNotifications[i] = 0;
    }
    mSubmitted = sceKernelCreateSema("submitted", 0, 0, NotificationRing, nullptr);
    mTimed = sceKernelCreateSema("timed", 0, NotificationRing, NotificationRing, nullptr);
    const SceUID thread = sceKernelCreateThread("gpu times", timingMain, 64, 16 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, nullptr);
    Device* self = this;
    return check(mSubmitted, "semaphore") && check(mTimed, "semaphore") && check(thread, "timing thread") &&
           check(sceKernelStartThread(thread, sizeof self, &self), "timing thread");
}

bool Device::createPatcher() {
    unsigned int vertexOffset = 0, fragmentOffset = 0;
    if (!allocate(mPatcherBuffer, "patcher", Placement::MainMemory, PatcherBytes) ||
        !allocateUsse(mPatcherVertex, "patcher vertex", PatcherBytes, true, vertexOffset) ||
        !allocateUsse(mPatcherFragment, "patcher fragment", PatcherBytes, false, fragmentOffset)) {
        return false;
    }
    SceGxmShaderPatcherParams params{};
    params.hostAllocCallback = [](void*, unsigned int size) { return std::malloc(size); };
    params.hostFreeCallback = [](void*, void* memory) { std::free(memory); };
    params.bufferMem = mPatcherBuffer.base;
    params.bufferMemSize = mPatcherBuffer.size;
    params.vertexUsseMem = mPatcherVertex.base;
    params.vertexUsseMemSize = mPatcherVertex.size;
    params.vertexUsseOffset = vertexOffset;
    params.fragmentUsseMem = mPatcherFragment.base;
    params.fragmentUsseMemSize = mPatcherFragment.size;
    params.fragmentUsseOffset = fragmentOffset;
    return check(sceGxmShaderPatcherCreate(&params, &mPatcher), "sceGxmShaderPatcherCreate");
}

const SceGxmRenderTarget* Device::renderTarget(const RenderMode& mode) {
    for (uint32_t i = 0; i < mTargetCount; i++) {
        if (mTargets[i].mode == mode) {
            return mTargets[i].target;
        }
    }
    if (mTargetCount == mTargets.size()) {
        return nullptr;
    }
    SceGxmRenderTargetParams params{};
    params.width = uint16_t(mode.width);
    params.height = uint16_t(mode.height);
    params.scenesPerFrame = 1;
    params.multisampleMode = uint16_t(mode.msaa);
    params.driverMemBlock = -1;
    Target target{mode, nullptr};
    if (!check(sceGxmCreateRenderTarget(&params, &target.target), "sceGxmCreateRenderTarget")) {
        return nullptr;
    }
    mTargets[mTargetCount++] = target;
    return target.target;
}

bool Device::beginFrame(const RenderMode& mode) {
    const SceGxmRenderTarget* target = renderTarget(mode);
    if (target == nullptr) {
        return false;
    }
    if (!(mode == mMode)) {
        sceGxmFinish(mContext);
    }
    mMode = mode;
    const bool multisampled = mode.msaa != SCE_GXM_MULTISAMPLE_NONE;
    const uint32_t samplesX = mode.msaa == SCE_GXM_MULTISAMPLE_4X ? 2 : 1;
    const uint32_t depthStride = (mode.width * samplesX + 31) & ~31u;
    if (!check(sceGxmColorSurfaceInit(&mColorSurface, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
                                      multisampled ? SCE_GXM_COLOR_SURFACE_SCALE_MSAA_DOWNSCALE : SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                      SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, mode.width, mode.height, strideOf(mode.width),
                                      mDisplay[mBack].base),
               "sceGxmColorSurfaceInit") ||
        !check(sceGxmDepthStencilSurfaceInit(&mDepthSurface, SCE_GXM_DEPTH_STENCIL_FORMAT_DF32,
                                             SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, depthStride, mDepth.base, nullptr),
               "sceGxmDepthStencilSurfaceInit")) {
        return false;
    }
    sceGxmDepthStencilSurfaceSetBackgroundDepth(&mDepthSurface, 1.0f);
    // Leaves room in the ring of the timing thread. Without a slow GPU this never waits.
    sceKernelWaitSema(mTimed, 1, nullptr);
    mFrameStart = sceKernelGetProcessTimeWide();
    if (!check(sceGxmBeginScene(mContext, 0, target, nullptr, nullptr, mSync[mBack], &mColorSurface, &mDepthSurface),
               "sceGxmBeginScene")) {
        sceKernelSignalSema(mTimed, 1);
        return false;
    }
    return true;
}

void Device::endFrame(const char* text, bool waitForVblank) {
    mFrame++;
    const uint32_t slot = mFrame % NotificationRing;
    const SceGxmNotification vertex{&mNotifications[2 * slot], mFrame}, fragment{&mNotifications[2 * slot + 1], mFrame};
    check(sceGxmEndScene(mContext, &vertex, &fragment), "sceGxmEndScene");
    const uint64_t now = sceKernelGetProcessTimeWide();
    mPending[slot] = {mFrame, uint32_t(now - mFrameStart), now};
    mFrameGap[slot] = uint32_t(now - mLastSubmit);
    mLastSubmit = now;
    sceKernelSignalSema(mSubmitted, 1);

    sceGxmPadHeartbeat(&mColorSurface, mSync[mBack]);
    DisplayData data{};
    data.pixels = mDisplay[mBack].base;
    data.width = mMode.width;
    data.height = mMode.height;
    data.stride = strideOf(mMode.width);
    data.wait = waitForVblank;
    if (text[0] != 0) {
        auto& copy = mTexts[mFrame % mTexts.size()];
        std::snprintf(copy.data(), copy.size(), "%s", text);
        data.text = copy.data();
    }
    check(sceGxmDisplayQueueAddEntry(mSync[mFront], mSync[mBack], &data), "sceGxmDisplayQueueAddEntry");
    mFront = mBack;
    mBack = (mBack + 1) % DisplayBuffers;
}

int Device::timingMain(SceSize, void* argument) {
    (*static_cast<Device**>(argument))->timeFrames();
    return 0;
}

/** Sleeps until the GPU writes the notifications of each frame and notes the time. */
void Device::timeFrames() {
    uint64_t vertexDone = 0, fragmentDone = 0;
    for (uint32_t frame = 1;; frame++) {
        sceKernelWaitSema(mSubmitted, 1, nullptr);
        const uint32_t slot = frame % NotificationRing;
        const Pending pending = mPending[slot];
        const uint32_t gap = mFrameGap[slot];
        const SceGxmNotification vertex{&mNotifications[2 * slot], frame}, fragment{&mNotifications[2 * slot + 1], frame};
        sceGxmNotificationWait(&vertex);
        const uint64_t vertexStart = std::max(pending.submitted, vertexDone);
        vertexDone = sceKernelGetProcessTimeWide();
        sceGxmNotificationWait(&fragment);
        const uint64_t start = std::max(pending.submitted, fragmentDone);
        fragmentDone = sceKernelGetProcessTimeWide();
        mTimes[frame % TimingRing] = {pending.cpu, uint32_t(vertexDone - vertexStart), uint32_t(fragmentDone - start), gap};
        mCompleted.store(frame, std::memory_order_release);
        sceKernelSignalSema(mTimed, 1);
    }
}

void Device::showText(const char* text) {
    finish();
    std::memset(mDisplay[mBack].base, 0x18, MaxWidth * MaxHeight * 4);
    drawText({reinterpret_cast<uint32_t*>(mDisplay[mBack].base), MaxWidth, MaxWidth, MaxHeight}, 24, 24, 2, text);
    setFrameBuffer(mDisplay[mBack].base, MaxWidth, MaxHeight, MaxWidth);
    sceDisplayWaitVblankStart();
    mFront = mBack;
    mBack = (mBack + 1) % DisplayBuffers;
}

void Device::finish() {
    if (mContext != nullptr) {
        sceGxmFinish(mContext);
        sceGxmDisplayQueueFinish();
    }
}

bool Device::saveScreenshot(const char* path) {
    finish();
    const uint32_t width = mMode.width, height = mMode.height, stride = strideOf(width);
    const uint32_t row = width * 3, size = 54 + row * height;  // every width in use makes rows of 4n bytes
    std::vector<uint8_t> file(size);
    const auto put = [&](uint32_t at, uint32_t value) { std::memcpy(&file[at], &value, 4); };
    file[0] = 'B';
    file[1] = 'M';
    put(2, size);
    put(10, 54);
    put(14, 40);
    put(18, width);
    put(22, height);
    put(26, 1 | 24 << 16);
    put(34, row * height);
    const auto* pixels = reinterpret_cast<const uint32_t*>(mDisplay[mFront].base);
    std::vector<uint32_t> line(width);
    for (uint32_t y = 0; y < height; y++) {
        std::memcpy(line.data(), pixels + (height - 1 - y) * stride, width * 4);
        uint8_t* out = &file[54 + y * row];
        for (const uint32_t p : line) {
            *out++ = uint8_t(p >> 16);
            *out++ = uint8_t(p >> 8);
            *out++ = uint8_t(p);
        }
    }
    const SceUID target = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (!check(target, path)) {
        return false;
    }
    const bool written = sceIoWrite(target, file.data(), size) == int(size);
    sceIoClose(target);
    return written;
}

}  // namespace viewer
