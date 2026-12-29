#include <vita/steady_commands.hpp>

#include <cstring>

#include "dolphin/gx/__gx.h"
#include "drawing_thread.hpp"
#include "gx/fifo.hpp"
#include "renderer.hpp"

namespace vita {

using namespace aurora::gx;

struct SteadyCommands::FrontEnd {
    __GXData_struct state;
};

SteadyCommands::SteadyCommands() : mFrontEnd(new FrontEnd{}) {}

SteadyCommands::~SteadyCommands() {
    delete mFrontEnd;
}

bool SteadyCommands::repeat() {
    const u32 picture = gx::pictures_begun(), last = mPicture;
    mPicture = picture;
    if (mRepeatsLeft != 0 && last + 1 == picture && !fifo::in_display_list()) {
        mRepeatsLeft--;
        if (__gx->dirtyState != 0) {
            __GXSetDirtyState();
        }
        fifo::write_u8(gx::CommandPrefix);
        fifo::write_u16(gx::CallCommand);
        fifo::write_u32(u32(reinterpret_cast<uintptr_t>(mBytes.data())));
        fifo::write_u32(u32(mBytes.size()));
        *__gx = mFrontEnd->state;
        return true;
    }
    mRepeatsLeft = 0;
    mStart = fifo::get_buffer_size();
    return false;
}

void SteadyCommands::end() {
    const u32 size = fifo::get_buffer_size();
    if (fifo::in_display_list() || size < mStart) {
        forget();  // the buffer started over
        return;
    }
    const u8* const written = fifo::get_buffer_data() + mStart;
    const u32 bytes = size - mStart;
    if (mBytes.size() == bytes && std::memcmp(mBytes.data(), written, bytes) == 0) {
        mRepeatsLeft = Repeats;
        mFrontEnd->state = *__gx;
    } else {
        mBytes.swap(mBytesBefore);
        mBytes.assign(written, written + bytes);
    }
}

void SteadyCommands::forget() {
    mBytes.clear();  // leaves the memory as it is
    mRepeatsLeft = 0;
}

}  // namespace vita
