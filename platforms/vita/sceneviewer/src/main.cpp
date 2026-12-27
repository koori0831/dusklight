/**
 * Scene viewer: draws the packs of tools/scenepack straight through SceGxm, and measures what the
 * native form of the shaders and textures is worth against the form that a run-time GX layer uses.
 *
 * Results go to ux0:data/dusklight_vita/scene_viewer.log and scene_viewer.csv.
 */
#include <psp2/ctrl.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "gxm_device.hpp"
#include "log.hpp"
#include "scene.hpp"
#include "shader_cache.hpp"

// The shader compiler allocates from this heap.
unsigned int _newlib_heap_size_user = 96 * 1024 * 1024;

namespace viewer {
namespace {

constexpr float EyeHeight = 200;
constexpr float StartPitch = -5 * 3.14159265f / 180;

struct Setup {
    const char* name;
    DrawMode draw;
    RenderMode render;
};

constexpr RenderMode Full{960, 544, SCE_GXM_MULTISAMPLE_NONE}, Reduced{720, 408, SCE_GXM_MULTISAMPLE_NONE},
    Smooth{960, 544, SCE_GXM_MULTISAMPLE_4X};

constexpr Setup Setups[] = {
    {"native 960x544", {true, true}, Full},
    {"GX style 960x544", {false, false}, Full},
    {"native 720x408", {true, true}, Reduced},
    {"GX style 720x408", {false, false}, Reduced},
    {"native 960x544 4xMSAA", {true, true}, Smooth},
    {"GX style 960x544 4xMSAA", {false, false}, Smooth},
    {"native shaders, RGBA8 textures 960x544", {true, false}, Full},
    {"GX style shaders, native textures 960x544", {false, true}, Full},
};
constexpr uint32_t WarmUpFrames = 12, MeasuredFrames = 48;

struct Average {
    uint64_t cpu = 0, vertex = 0, gpu = 0, frame = 0;
    uint32_t worst = 0, count = 0;

    void add(const FrameTimes& t) {
        cpu += t.cpu;
        vertex += t.vertex;
        gpu += t.gpu;
        frame += t.frame;
        worst = std::max(worst, t.gpu);
        count++;
    }
    double milliseconds(uint64_t sum) const { return count != 0 ? double(sum) / count / 1000 : 0; }
};

Device sDevice;

void showProgress(const char* line) {
    static SceUInt64 last = 0;
    const SceUInt64 now = sceKernelGetProcessTimeWide();
    if (now - last < 200000) {  // drawing the text takes longer than loading a finished program
        return;
    }
    last = now;
    char text[512];
    std::snprintf(text, sizeof text, "Dusklight Vita scene viewer\n\n%s\n\nThe first start compiles the shaders.\nIt can take some minutes.", line);
    sDevice.showText(text);
}

[[noreturn]] void stopWith(const char* message) {
    log("STOP %s", message);
    char text[768];
    std::snprintf(text, sizeof text, "%s\n\nMore in %s/scene_viewer.log\n\nPress the PS button to leave.", message, DataFolder);
    for (;;) {
        sDevice.showText(text);
        sceKernelDelayThread(500 * 1000);
    }
}

std::vector<std::string> findPacks() {
    std::vector<std::string> packs;
    const std::string data = std::string(DataFolder) + "/scenes";
    for (const std::string& folder : {data, std::string("app0:scenes")}) {
        const SceUID handle = sceIoDopen(folder.c_str());
        if (handle < 0) {
            continue;
        }
        SceIoDirent entry{};
        while (sceIoDread(handle, &entry) > 0) {
            const std::string name = entry.d_name;
            if (name.ends_with(".dvpk")) {
                packs.push_back(folder + "/" + name);
            }
        }
        sceIoDclose(handle);
        if (!packs.empty()) {
            break;  // packs on the memory card replace those in the package
        }
    }
    std::sort(packs.begin(), packs.end());
    return packs;
}

Camera cameraAt(const dusk::vita::PackCamera& start) {
    return {start.position[0], start.position[1] + EyeHeight, start.position[2], start.yaw, StartPitch};
}

class Viewer {
public:
    void run() {
        const std::vector<std::string> packs = findPacks();
        if (packs.empty()) {
            stopWith("No scene packs in the package.\nMake one from your own disc with tools/scenepack.");
        }
        for (const std::string& path : packs) {
            log("load %s", path.c_str());
            auto scene = std::make_unique<Scene>();
            if (!scene->load(sDevice, mCache, path.c_str(), showProgress)) {
                if (mCache.compiler() == CompilerState::Missing) {
                    stopWith("The shader compiler is missing.\n\nThis app needs libshacccg.suprx from your own console\n"
                             "in ur0:data. The homebrew \"ShaRKF00D\" puts it there.");
                }
                stopWith("A scene could not be loaded.");
            }
            mScenes.push_back(std::move(scene));
        }
        log("%u programs compiled, %u failed", unsigned(mCache.compiled()), unsigned(mCache.failed()));
        selectScene(0);
        for (;;) {
            handleInput();
            frame(true);
        }
    }

private:
    Scene& scene() { return *mScenes[mScene]; }

    void selectScene(size_t index) {
        mScene = index;
        mStart = 0;
        const auto& cameras = scene().cameras();
        for (size_t i = 0; i < cameras.size(); i++) {
            if (cameras[i].benchmark != 0) {
                mStart = i;
                break;
            }
        }
        mCamera = cameraAt(cameras[mStart]);
    }

    void frame(bool wait) {
        if (!sDevice.beginFrame(mRender)) {
            stopWith("The GPU did not accept a frame.");
        }
        const DrawStatistics s = scene().draw(sDevice, mCamera, mRender, mDraw);
        char text[512] = "";
        if (mShowText) {
            const uint32_t done = sDevice.completedFrames();
            Average recent;
            for (uint32_t i = 0; i < 30 && i + 1 < done; i++) {
                recent.add(sDevice.times(done - i));
            }
            std::snprintf(text, sizeof text,
                          "%s room %d, start %d\nGPU %.2f ms  CPU %.2f ms\nshaders %s  textures %s\n%ux%u %s  %u draws %u triangles%s",
                          scene().stage(), scene().room(), int(scene().cameras()[mStart].point),
                          recent.milliseconds(recent.gpu), recent.milliseconds(recent.cpu),
                          mDraw.nativeShaders ? "native" : "GX style", mDraw.nativeTextures ? "native" : "RGBA8",
                          unsigned(mRender.width), unsigned(mRender.height),
                          mRender.msaa == SCE_GXM_MULTISAMPLE_NONE ? "" : "4xMSAA", unsigned(s.draws), unsigned(s.triangles),
                          mHelp ? "\n\nSTART measure    SELECT text on/off\nD-pad place and scene\n"
                                  "Triangle shaders  Square textures\nCircle MSAA  Cross resolution" :
                                  "");
        }
        sDevice.endFrame(text, wait);
        mStatistics = s;
    }

    void handleInput() {
        SceCtrlData pad{};
        sceCtrlPeekBufferPositive(0, &pad, 1);
        const uint32_t pressed = pad.buttons & ~mButtons;
        mButtons = pad.buttons;
        const auto stick = [](uint8_t value) {
            const float v = (float(value) - 127.5f) / 127.5f;
            return std::fabs(v) < 0.2f ? 0.0f : v;
        };
        const float speed = pad.buttons & SCE_CTRL_RTRIGGER ? 60.0f : 15.0f;
        const float forward = -stick(pad.ly) * speed, side = stick(pad.lx) * speed;
        const float sy = std::sin(mCamera.yaw), cy = std::cos(mCamera.yaw);
        mCamera.x += sy * std::cos(mCamera.pitch) * forward - cy * side;
        mCamera.z += cy * std::cos(mCamera.pitch) * forward + sy * side;
        mCamera.y += std::sin(mCamera.pitch) * forward;
        mCamera.yaw -= stick(pad.rx) * 0.04f;
        mCamera.pitch = std::clamp(mCamera.pitch - stick(pad.ry) * 0.03f, -1.5f, 1.5f);

        const size_t cameras = scene().cameras().size();
        if (pressed & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT)) {
            mStart = (mStart + (pressed & SCE_CTRL_RIGHT ? 1 : cameras - 1)) % cameras;
            mCamera = cameraAt(scene().cameras()[mStart]);
        }
        if (pressed & (SCE_CTRL_UP | SCE_CTRL_DOWN)) {
            selectScene((mScene + (pressed & SCE_CTRL_DOWN ? 1 : mScenes.size() - 1)) % mScenes.size());
        }
        if (pressed & SCE_CTRL_TRIANGLE) {
            mDraw.nativeShaders = !mDraw.nativeShaders;
        }
        if (pressed & SCE_CTRL_SQUARE) {
            mDraw.nativeTextures = !mDraw.nativeTextures;
        }
        if (pressed & SCE_CTRL_CIRCLE) {
            mRender.msaa = mRender.msaa == SCE_GXM_MULTISAMPLE_NONE ? SCE_GXM_MULTISAMPLE_4X : SCE_GXM_MULTISAMPLE_NONE;
        }
        if (pressed & SCE_CTRL_CROSS) {
            mRender.width = mRender.width == 960 ? 720 : 960;
            mRender.height = mRender.height == 544 ? 408 : 544;
        }
        if (pressed & SCE_CTRL_SELECT) {
            mShowText = mHelp ? true : !mShowText;
            mHelp = false;
        }
        if (pressed & SCE_CTRL_START) {
            measure();
        }
    }

    /** Every setup at every marked place, without waiting for the screen, and a picture of each side. */
    void measure() {
        log("measurement starts");
        const DrawMode draw = mDraw;
        const RenderMode render = mRender;
        const bool showText = mShowText;
        const size_t before = mScene;
        mShowText = false;
        std::string table = "scene,room,start,setup,draws,triangles,cpu_ms,gpu_ms,gpu_worst_ms,vertex_ms,frame_ms\n";
        for (size_t s = 0; s < mScenes.size(); s++) {
            selectScene(s);
            for (size_t c = 0; c < scene().cameras().size(); c++) {
                const auto& start = scene().cameras()[c];
                if (start.benchmark == 0) {
                    continue;
                }
                mStart = c;
                mCamera = cameraAt(start);
                for (const Setup& setup : Setups) {
                    mDraw = setup.draw;
                    mRender = setup.render;
                    Average average;
                    uint32_t seen = sDevice.completedFrames();
                    for (uint32_t i = 0; i < WarmUpFrames + MeasuredFrames; i++) {
                        frame(false);
                        if (i == WarmUpFrames) {
                            seen = sDevice.completedFrames();
                        }
                        for (; i > WarmUpFrames && seen < sDevice.completedFrames(); seen++) {
                            average.add(sDevice.times(seen + 1));
                        }
                    }
                    char line[256];
                    std::snprintf(line, sizeof line, "%s,%d,%d,\"%s\",%u,%u,%.3f,%.3f,%.3f,%.3f,%.3f", scene().stage(),
                                  scene().room(), int(start.point), setup.name, unsigned(mStatistics.draws),
                                  unsigned(mStatistics.triangles), average.milliseconds(average.cpu),
                                  average.milliseconds(average.gpu), double(average.worst) / 1000,
                                  average.milliseconds(average.vertex), average.milliseconds(average.frame));
                    log("%s", line);
                    table += line;
                    table += '\n';
                    if (&setup == &Setups[0] || &setup == &Setups[1]) {
                        char path[160];
                        std::snprintf(path, sizeof path, "%s/%s_%d_%s.bmp", DataFolder, scene().stage(), int(start.point),
                                      setup.draw.nativeShaders ? "native" : "gxstyle");
                        sDevice.saveScreenshot(path);
                    }
                }
            }
        }
        char path[128];
        std::snprintf(path, sizeof path, "%s/scene_viewer.csv", DataFolder);
        const SceUID file = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (check(file, path)) {
            sceIoWrite(file, table.data(), SceSize(table.size()));
            sceIoClose(file);
        }
        log("measurement done");
        mDraw = draw;
        mRender = render;
        mShowText = showText;
        selectScene(before);
        const std::string message = std::string("Measurement done.\n\nThe results are in\n") + DataFolder +
                                    "/scene_viewer.csv\nand the pictures next to it.\n\nPress a button to go on.";
        sDevice.showText(message.c_str());
        SceCtrlData pad{};
        do {
            sceKernelDelayThread(50 * 1000);
            sceCtrlPeekBufferPositive(0, &pad, 1);
        } while (pad.buttons == 0);
        mButtons = pad.buttons;
    }

    ShaderCache mCache;
    std::vector<std::unique_ptr<Scene>> mScenes;
    size_t mScene = 0, mStart = 0;
    Camera mCamera;
    DrawMode mDraw;
    RenderMode mRender = Full;
    DrawStatistics mStatistics;
    uint32_t mButtons = 0;
    bool mShowText = true, mHelp = true;
};

}  // namespace
}  // namespace viewer

int main() {
    using namespace viewer;
    openLog();
    log("Dusklight Vita scene viewer, built " __DATE__);
    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);
    log("clocks: ARM %d, bus %d, GPU %d, crossbar %d MHz", scePowerGetArmClockFrequency(), scePowerGetBusClockFrequency(),
        scePowerGetGpuClockFrequency(), scePowerGetGpuXbarClockFrequency());
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    if (!sDevice.start()) {
        log("STOP the GPU did not start");
        sceKernelExitProcess(1);
    }
    static Viewer viewer;
    viewer.run();
    return 0;
}
