// Entry point of the game on the console. The counterpart on the desktop is
// src/m_Do/m_Do_main.cpp: this one has no window, launcher or command line, and takes the disc image
// from the memory card.
#include "m_Do/m_Do_main.h"

#include "DynamicLink.h"
#include "JSystem/JFramework/JFWSystem.h"
#include "JSystem/JKernel/JKRSolidHeap.h"
#include "JSystem/JUtility/JUTConsole.h"
#include "SSystem/SComponent/c_API_graphic.h"
#include "c/c_dylink.h"
#include "d/d_com_inf_game.h"
#include "d/d_menu_window.h"
#include "f_ap/f_ap_game.h"
#include "f_op/f_op_actor_mng.h"
#include "m_Do/m_Do_Reset.h"
#include "m_Do/m_Do_audio.h"
#include "m_Do/m_Do_controller_pad.h"
#include "m_Do/m_Do_dvd_thread.h"
#include "m_Do/m_Do_ext2.h"
#include "m_Do/m_Do_graphic.h"
#include "m_Do/m_Do_machine.h"

#include "dusk/audio/DuskAudioSystem.h"
#include "dusk/config.hpp"
#include "dusk/dusk.h"
#include "dusk/game_clock.h"
#include "dusk/game_combos.h"
#include "dusk/gyro.h"
#include "dusk/interp/frame_interpolation.h"
#include "dusk/logging.h"
#include "dusk/main.h"
#include "dusk/os.h"
#include "dusk/settings.h"
#include "dusk/version.hpp"

#include <aurora/aurora.h>
#include <aurora/dvd.h>
#include <vita/pace.hpp>
#include <vita/profile.hpp>

#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <algorithm>
#include <string>
#include <string_view>

#include "../gx/renderer.hpp"
#include "counters.hpp"
#include "host.hpp"
#include "log.hpp"
#include "mods.hpp"
#include "nod.hpp"
#include "sampler.hpp"
#include "tour.hpp"
#include "watcher.hpp"
#include "training.hpp"

// Memory for malloc: the game's own heaps (see host.cpp), and everything that Aurora and the C++
// library allocate. Textures and the buffers of the GPU come from separate memory.
unsigned int _newlib_heap_size_user = 144 * 1024 * 1024;
/** Threads made with std::thread. The library's own default is 32 KiB. */
unsigned int _pthread_stack_default_user = 256 * 1024;

DUSK_GAME_DATA s8 mDoMain::developmentMode = 0;
DUSK_GAME_DATA OSTime mDoMain::sPowerOnTime;
DUSK_GAME_DATA OSTime mDoMain::sHungUpTime;
DUSK_GAME_DATA u32 mDoMain::memMargin = 0xFFFFFFFF;
DUSK_GAME_DATA char mDoMain::COPYDATE_STRING[18] = "??/??/?? ??:??:??";

namespace {

constexpr u32 AudioHeapSize = 0x14D800 * 2;

u8 s_language = 0;

bool has_ending(std::string_view name, std::string_view ending) {
    return name.size() > ending.size() &&
           std::equal(ending.begin(), ending.end(), name.end() - ending.size(),
                      [](char a, char b) { return a == std::tolower(static_cast<unsigned char>(b)); });
}

/** The first disc image in the package or the data folder. */
std::string find_disc() {
    for (const std::string folder : {std::string("app0:"), std::string(vita::DataFolder) + "/"}) {
        const SceUID directory = sceIoDopen(folder.c_str());
        if (directory < 0) {
            continue;
        }
        std::string found;
        SceIoDirent entry{};
        while (found.empty() && sceIoDread(directory, &entry) > 0) {
            if (has_ending(entry.d_name, ".iso") || has_ending(entry.d_name, ".gcm")) {
                found = folder + entry.d_name;
            }
        }
        sceIoDclose(directory);
        if (!found.empty()) {
            return found;
        }
    }
    return {};
}

void open_disc() {
    const std::string path = find_disc();
    if (path.empty()) {
        DuskLog.fatal("No disc image: copy the .iso of the GameCube disc to {}", vita::DataFolder);
    }
    vita::set_disc_path(path);
    if (!aurora_dvd_open(path.c_str())) {
        DuskLog.fatal("Not a GameCube disc image: {}", path);
    }
    DuskLog.info("Disc image: {}", path);
}

/** A file with this name in the data folder makes the game write all of its own reports to the log. */
constexpr const char* VerboseFile = "/verbose";

bool file_exists(const std::string& path) {
    SceIoStat stat{};
    return sceIoGetstat(path.c_str(), &stat) >= 0;
}

/** The texts on the disc decide the language. Only the European disc has several. */
void set_language() {
    using dusk::version::isRegionJpn, dusk::version::isRegionPal;
    auto& language = dusk::getSettings().game.language;
    if (isRegionJpn()) {
        language.setValue(dusk::GameLanguage::Japanese);
    } else if (!isRegionPal() || language.getValue() == dusk::GameLanguage::Japanese) {
        language.setValue(dusk::GameLanguage::English);
    }
    s_language = isRegionPal() ? static_cast<u8>(language.getValue()) : 0;
}

/** One step of the game: input, logic, and sound. Draws too, unless drawing has its own step. */
void run_tick(float seconds) {
    dusk::game_clock::begin_sim_tick();
    vita::tour::step();
    mDoCPd_c::read();
    dusk::gyro::read(seconds);
    dusk::processGameCombos();
    fapGm_Execute();
    mDoAud_Execute();
    dusk::game_clock::commit_sim_tick();
    vita::pace::count_step();
}

/** For a game that is late: a step without a picture, before one that has it. */
void catch_up() {
    dusk::game_clock::advance();
    dusk::interp::begin_frame(0.0f);
    vita::pace::begin_step_without_picture();
    run_tick(dusk::game_clock::kSimPeriod);
    vita::pace::end_step_without_picture();
}

void draw_between_ticks(bool interpolating) {
    dusk::interp::begin_presentation(interpolating ? dusk::game_clock::sample_interpolation_step() : 1.0f);
    fpcM_DrawIterater((fpcM_DrawIteraterFunc)fpcM_Draw);
    cAPIGph_Painter();
    dusk::interp::end_presentation();
}

void run_frame() {
    VIWaitForRetrace();
    mDoGph_gInf_c::updateRenderSize();

    // A pending capture of the screen has to be painted before the next tick.
    if (!dusk::game_clock::g_frameTiming.separatePresentation && vita::pace::is_late() && !dMw_isCapturePending()) {
        catch_up();
    }
    const auto timing = dusk::game_clock::advance();
    if (!timing.separatePresentation) {
        dusk::interp::begin_frame(0.0f);
        run_tick(timing.dt);
        return;
    }
    if (timing.numSimTicks > 0) {
        dusk::interp::begin_frame(0.0f);
    }
    for (int i = 0; i < timing.numSimTicks && !dMw_isCapturePending(); i++) {
        if (timing.interpolating) {
            dusk::interp::begin_sim_tick();
        }
        run_tick(dusk::game_clock::kSimPeriod);
    }
    draw_between_ticks(timing.interpolating);
}

void create_game() {
    mDoMch_Create();
    mDoGph_Create();
    mDoCPd_c::create();
    if (JUTConsole* console = JFWSystem::getSystemConsole()) {
        console->setOutput(JUTConsole::OUTPUT_NONE);
        console->setPosition(32, 42);
    }
    fapGm_Create();
    fopAcM_initManager();
    cDyl_InitAsync();
    g_mDoAud_audioHeap = JKRCreateSolidHeap(AudioHeapSize, JKRGetCurrentHeap(), false);
    JKRHEAP_NAME(g_mDoAud_audioHeap, "g_mDoAud_audioHeap");
}

}  // namespace

u8 OSGetLanguage() {
    return s_language;
}

namespace {

int game_thread(SceSize, void*) {
    dusk::OSReportReallyForceEnable = file_exists(std::string(vita::DataFolder) + VerboseFile);

    dusk::registerSettings();
    // Turning the console aims the bow and the like, unless the settings file says otherwise.
    dusk::getSettings().game.enableGyroAim.setValue(true);
    dusk::ConfigPath = vita::DataFolder;
    dusk::CachePath = vita::DataFolder;
    dusk::config::load_from_user_preferences();
    dusk::audio::SetMasterVolume(dusk::audio::MasterVolumeToLinear(dusk::getSettings().audio.masterVolume / 100.0f));
    dusk::audio::SetEnableReverb(dusk::getSettings().audio.enableReverb);

    if (!vita::gx::initialize()) {
        DuskLog.fatal("Could not start the renderer");
    }
    open_disc();
    vita::load_mods();
    dusk::IsGameLaunched = true;
    dusk::version::init();
    set_language();

    OSInit();
    mDoMain::sPowerOnTime = OSGetSystemTime();
    static mDoRstData resetData{};
    mDoRst::setResetData(&resetData);
    mDoRst::offReset();
    mDoRst::setLogoScnFlag(0);
    dComIfG_ct();
    mDoDvdThd::SyncWidthSound = false;

    create_game();
    vita::tour::load();
    vita::pace::load();
    vita::start_watcher();
    vita::measure_memory();
    DuskLog.info("The game starts, build {}", VITA_COMMIT);
    dusk::game_clock::initialize();
    while (dusk::IsRunning) {
        aurora_update();
        if (aurora_begin_frame()) {
            run_frame();
            vita::gx::add_idle_time(vita::pace::take_idle_time());
            aurora_end_frame();
            vita::profile::count_frame();
            vita::count_waits(vita::MeasuredThread::Game);
            vita::picture_ends();
            vita::write_training();
        }
    }
    sceKernelExitProcess(0);
    return 0;
}

}  // namespace

/** The game has a core for itself. Threads that load and unpack files come after it, on the others. */
int main() {
    vita::start_host();
    constexpr int Priority = 0x10000100 - 8, StackBytes = 1024 * 1024;
    const SceUID thread = vita::create_game_thread("game", game_thread, Priority, StackBytes, SCE_KERNEL_CPU_MASK_USER_0);
    if (thread < 0 || sceKernelStartThread(thread, 0, nullptr) < 0) {
        DuskLog.fatal("Could not start the thread of the game");
    }
    sceKernelWaitThreadEnd(thread, nullptr, nullptr);
    return 0;
}
