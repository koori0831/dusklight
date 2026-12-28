#include <vita/known_list.hpp>

#include "dolphin/gx/__gx.h"
#include "drawing_thread.hpp"
#include "gx/fifo.hpp"
#include "renderer.hpp"
#include "stored_list.hpp"

namespace fifo = aurora::gx::fifo;

void vita::KnownList::call(const void* list, u32 size) {
    if (mState == State::New || fifo::in_display_list()) {
        mState = State::Same;
        GXCallDisplayList(list, size);
        return;
    }
    // As GXCallDisplayList does
    if (__gx->dirtyState != 0) {
        __GXSetDirtyState();
    }
    if (*reinterpret_cast<u32*>(&__gx->vNum) != 0) {
        __GXSendFlushPrim();
    }
    const u32 picture = gx::pictures_begun();
    fifo::write_u8(gx::CommandPrefix);
    if (mState == State::Same || picture - mPicture > gx::PicturesToKeep / 2) {
        static u32 s_lastNumber = 0;
        mNumber = ++s_lastNumber;
        mState = State::Sent;
        fifo::write_u16(gx::StoreListCommand);
        fifo::write_u32(mNumber);
        fifo::write_u32(size);
        fifo::write_data(list, size);
    } else {
        fifo::write_u16(gx::RunListCommand);
        fifo::write_u32(mNumber);
    }
    mPicture = picture;
    fifo::publish();
}
