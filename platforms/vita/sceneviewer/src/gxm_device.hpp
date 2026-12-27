#pragma once
/** The GXM context, the display buffers and the GPU clock-watch. */
#include <psp2/gxm.h>
#include <psp2/types.h>

#include <array>
#include <atomic>
#include <cstdint>

#include "overlay.hpp"

namespace viewer {

/** A block of memory that the GPU can reach. */
struct GpuMemory {
    SceUID block = -1;
    uint8_t* base = nullptr;
    uint32_t size = 0;
};

enum class Placement { VideoMemory, MainMemory };

bool allocate(GpuMemory& memory, const char* name, Placement placement, uint32_t size, bool gpuWrites = false);
void release(GpuMemory& memory);

struct RenderMode {
    uint32_t width = 960, height = 544;  // a size that the display controller scales by itself
    SceGxmMultisampleMode msaa = SCE_GXM_MULTISAMPLE_NONE;
    bool operator==(const RenderMode&) const = default;
};

/** Times of one frame in microseconds. */
struct FrameTimes {
    uint32_t cpu;     // building the command lists
    uint32_t vertex;  // until the vertex work of the frame was done
    uint32_t gpu;     // from the submission (or the end of the frame before) to the last pixel
    uint32_t frame;   // between two submissions
};

class Device {
public:
    bool start();

    SceGxmContext* context() const { return mContext; }
    SceGxmShaderPatcher* patcher() const { return mPatcher; }

    /** Starts the scene of a frame. The depth buffer is clear, the colours are not. */
    bool beginFrame(const RenderMode& mode);
    /** Ends it and queues it for the display. The text goes on top once the GPU is done. */
    void endFrame(const char* text, bool waitForVblank);

    /** Shows only text, without the GPU. */
    void showText(const char* text);

    void finish();

    /** The newest frame whose GPU work is complete. The number grows with each one. */
    uint32_t completedFrames() const { return mCompleted.load(std::memory_order_acquire); }
    FrameTimes times(uint32_t frame) const { return mTimes[frame % TimingRing]; }

    /** Saves the picture on the screen as a .bmp file. */
    bool saveScreenshot(const char* path);

private:
    static constexpr uint32_t DisplayBuffers = 3, TimingRing = 64, NotificationRing = 4;

    struct Target {
        RenderMode mode;
        SceGxmRenderTarget* target;
    };
    struct Pending {
        uint32_t frame, cpu;
        uint64_t submitted;
    };

    bool createPatcher();
    const SceGxmRenderTarget* renderTarget(const RenderMode& mode);
    static int timingMain(SceSize size, void* argument);
    void timeFrames();

    SceGxmContext* mContext = nullptr;
    SceGxmShaderPatcher* mPatcher = nullptr;
    void* mHostMemory = nullptr;
    GpuMemory mVdm, mVertexRing, mFragmentRing, mFragmentUsse, mPatcherBuffer, mPatcherVertex, mPatcherFragment, mDepth;
    std::array<GpuMemory, DisplayBuffers> mDisplay;
    std::array<SceGxmSyncObject*, DisplayBuffers> mSync{};
    std::array<Target, 8> mTargets{};
    uint32_t mTargetCount = 0;
    SceGxmColorSurface mColorSurface{};
    SceGxmDepthStencilSurface mDepthSurface{};
    RenderMode mMode;
    uint32_t mBack = 0, mFront = 0, mFrame = 0;
    uint64_t mFrameStart = 0, mLastSubmit = 0;
    std::array<std::array<char, 512>, 2 * DisplayBuffers> mTexts{};  // of the frames that wait for the display

    volatile unsigned int* mNotifications = nullptr;
    std::array<Pending, NotificationRing> mPending{};
    SceUID mSubmitted = -1, mTimed = -1;
    std::array<FrameTimes, TimingRing> mTimes{};
    std::array<uint32_t, NotificationRing> mFrameGap{};
    std::atomic<uint32_t> mCompleted{0};
};

}  // namespace viewer
