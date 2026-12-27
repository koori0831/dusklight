// The console's version of src/dusk/audio/DuskAudioSystem.cpp: renders the sound of the game on its
// own thread and hands it to the audio output of the console.
#include "dusk/audio/DuskAudioSystem.h"

#include "dusk/audio/DuskDsp.hpp"
#include "dusk/logging.h"

#include "JSystem/JAudio2/JASAiCtrl.h"
#include "JSystem/JAudio2/JASAudioThread.h"
#include "JSystem/JAudio2/JASChannel.h"
#include "JSystem/JAudio2/JASCriticalSection.h"
#include "JSystem/JAudio2/JASDSPChannel.h"
#include "JSystem/JAudio2/JASDriverIF.h"

#include <psp2/audioout.h>
#include <psp2/kernel/threadmgr.h>

#include <algorithm>
#include <atomic>
#include <cmath>

using namespace dusk::audio;

namespace {

constexpr int Channels = 2;
/** Samples per output call. A multiple of what the output takes (64) and of what one step renders. */
constexpr int Grain = DSP_SUBFRAME_SIZE * 16;
static_assert(Grain % SCE_AUDIO_MIN_LEN == 0);

constexpr int ThreadPriority = 0x40, ThreadStack = 128 * 1024;  // ahead of every other thread of the game

/** Sound of movies comes at 32 kHz: three samples for every two. */
class MovieSound {
public:
    void mix(OutputSubframe& out) {
        if (m_read == Out) {
            const s16* in = JASDriver::extMixCallback(In);
            if (in == nullptr) {
                return;
            }
            for (int channel = 0; channel < Channels; channel++) {
                resample(in + channel, channel);
            }
            m_read = 0;
        }
        for (int channel = 0; channel < Channels; channel++) {
            for (int i = 0; i < DSP_SUBFRAME_SIZE; i++) {
                out.channels[channel][i] += m_samples[channel][m_read + i];
            }
        }
        m_read += DSP_SUBFRAME_SIZE;
    }

private:
    static constexpr int In = DSP_SUBFRAME_SIZE * 2, Out = DSP_SUBFRAME_SIZE * 3;

    void resample(const s16* in, int channel) {
        constexpr float Scale = 1.0f / 32768.0f;
        float previous = m_last[channel];
        float* out = m_samples[channel];
        for (int i = 0; i < In; i += 2) {
            const float a = in[i * Channels] * Scale, b = in[(i + 1) * Channels] * Scale;
            *out++ = previous;
            *out++ = previous + (a - previous) * (2.0f / 3.0f);
            *out++ = a + (b - a) * (1.0f / 3.0f);
            previous = b;
        }
        m_last[channel] = previous;
    }

    float m_samples[Channels][Out];
    float m_last[Channels] = {};
    int m_read = Out;
} s_movieSound;

int s_port = -1;
SceUID s_thread = -1;
std::atomic<bool> s_running{false}, s_paused{false};
alignas(64) s16 s_buffers[2][Grain * Channels];

void render_subframe(s16* out) {
    static OutputSubframe subframe;
    subframe = {};
    JASDriver::updateDSP();
    DspRender(subframe);
    if (JASDriver::extMixCallback != nullptr && JASDriver::sMixMode == MIX_MODE_INTERLEAVE) {
        s_movieSound.mix(subframe);
    }
    for (int i = 0; i < DSP_SUBFRAME_SIZE; i++) {
        for (int channel = 0; channel < Channels; channel++) {
            const float sample = std::clamp(subframe.channels[channel][i], -1.0f, 1.0f);
            out[i * Channels + channel] = static_cast<s16>(sample * 32767.0f);
        }
    }
}

void render(s16* out) {
    static u32 left = 0;  // steps left of the current frame of the sound driver
    for (int done = 0; done < Grain; done += DSP_SUBFRAME_SIZE) {
        // Taken for each step, since the game waits when it starts or stops a sound meanwhile
        JASCriticalSection section;
        if (left == 0) {
            left = JASDriver::getSubFrames();
            JASAudioThread::setDSPSyncCount(left);
        }
        render_subframe(out + done * Channels);
        JASAudioThread::snIntCount -= 1;
        left--;
    }
}

int output_thread(SceSize, void*) {
    int index = 0;
    while (s_running) {
        s16* buffer = s_buffers[index];
        if (s_paused) {
            std::fill_n(buffer, Grain * Channels, s16(0));
        } else {
            render(buffer);
        }
        if (s_port >= 0) {
            sceAudioOutOutput(s_port, buffer);  // returns when the buffer before this one has ended
        } else {
            sceKernelDelayThread(Grain * 1000000 / SampleRate);
        }
        index ^= 1;
    }
    return 0;
}

}  // namespace

void dusk::audio::Initialize() {
    // Selects 48 kHz: the sound driver scales pitch and tempo to it.
    JASDriver::setOutputRate(static_cast<JASOutputRate>(-1));
    OutChannelCount = Channels;
    DspInit();
    JASDsp::initBuffer();
    JASDSPChannel::initAll();
    JASPoolAllocObject_MultiThreaded<JASChannel>::newMemPool(0x48);

    s_port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, Grain, SampleRate, SCE_AUDIO_OUT_MODE_STEREO);
    if (s_port < 0) {
        // Movies and parts of the game wait for the sound to go on, so it has to do that in silence.
        DuskLog.error("Could not open the audio output: {:#x}", static_cast<u32>(s_port));
    }
    s_running = true;
    s_thread = sceKernelCreateThread("audio output", output_thread, ThreadPriority, ThreadStack, 0,
                                     SCE_KERNEL_CPU_MASK_USER_2, nullptr);
    sceKernelStartThread(s_thread, 0, nullptr);
}

void dusk::audio::Reinitialize() {}

void dusk::audio::Shutdown() {
    if (s_running.exchange(false)) {
        sceKernelWaitThreadEnd(s_thread, nullptr, nullptr);
        if (s_port >= 0) {
            sceAudioOutReleasePort(s_port);
        }
    }
}

void dusk::audio::SetMasterVolume(const f32 value) {
    JASCriticalSection section;
    MasterVolume = value;
}

void dusk::audio::SetPaused(const bool paused) {
    s_paused = paused;
}

void dusk::audio::SetEnableReverb(const bool value) {
    JASCriticalSection section;
    EnableReverb = value;
}

u32 dusk::audio::GetResetCount(int channelIdx) {
    return ChannelAux[channelIdx].resetCount;
}

f32 dusk::audio::VolumeFromU16(u16 value) {
    return static_cast<f32>(value) / static_cast<f32>(JASDriver::getChannelLevel_dsp());
}
