#include <vita/shape_list.hpp>

#include <atomic>

#include "dolphin/gx/__gx.h"
#include "drawing_thread.hpp"
#include "gx/fifo.hpp"

namespace fifo = aurora::gx::fifo;

u32 vita::new_shape_number() {
    static std::atomic<u32> last{0};
    return ++last;
}

void vita::draw_shape_list(const void* list, u32 size, u32 number) {
    if (fifo::in_display_list()) {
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
    fifo::write_u8(gx::CommandPrefix);
    fifo::write_u16(gx::ShapeCommand);
    fifo::write_u32(u32(reinterpret_cast<uintptr_t>(list)));
    fifo::write_u32(size);
    fifo::write_u32(number);
    fifo::publish();
}
