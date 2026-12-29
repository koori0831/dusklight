#include <vita/prepare.hpp>

#include "JSystem/J3DGraphAnimator/J3DModelData.h"
#include "JSystem/J3DGraphBase/J3DMaterial.h"
#include "JSystem/J3DGraphBase/J3DShape.h"
#include "JSystem/J3DGraphBase/J3DShapeDraw.h"
#include "JSystem/J3DGraphBase/J3DSys.h"
#include "../gx/drawing_thread.hpp"

#include <deque>
#include <vector>

#include <vita/profile.hpp>

namespace {

struct Waiting {
    const void* owner;
    J3DModelData* model;
    u16 next;  // material
    bool endsWithWarp;
};
std::deque<Waiting> s_waiting;

/** Whose lists the drawing thread may still read: it is up to two pictures behind. */
struct Sent {
    const void* owner;
    u32 picture;
};
std::vector<Sent> s_sent;
u32 s_picture = 0;
constexpr u32 PicturesBehind = 3;

/** What a picture has time for, in bytes of display lists. The drawing thread takes about 0.25 ms for a KiB. */
constexpr u32 Budget = 12 * 1024, BudgetInTheDark = 120 * 1024;
constexpr u32 BytesOfMaterial = 1024;  // to look up a material and to convert a texture takes as long as this

/** Sends one material with what is drawn with it. */
u32 send(J3DMaterial* material, bool endsWithWarp) {
    J3DShape* const shape = material->getShape();
    if (shape == nullptr || material->getSharedDisplayListObj() == nullptr) {
        return 0;
    }
    material->loadSharedDL();
    if (endsWithWarp) {
        vita::gx::prepare_without_last_stage();
    }
    shape->simpleDraw();
    u32 bytes = BytesOfMaterial;
    for (u16 i = 0; i < shape->getMtxGroupNum(); i++) {
        if (const J3DShapeDraw* const draw = shape->getShapeDraw(i)) {
            bytes += draw->getDisplayListSize();
        }
    }
    return bytes;
}

}  // namespace

void vita::prepare::add(const void* owner, J3DModelData* model, bool endsWithWarp) {
    s_waiting.push_back({owner, model, 0, endsWithWarp});
}

void vita::prepare::forget(const void* owner) {
    std::erase_if(s_waiting, [&](const Waiting& waiting) { return waiting.owner == owner; });
    // Some archives go again right after they came.
    if (std::erase_if(s_sent, [&](const Sent& sent) { return sent.owner == owner; }) != 0) {
        gx::wait_for_drawing_thread();
    }
}

void vita::prepare::step(bool screenIsBlack) {
    s_picture++;
    std::erase_if(s_sent, [](const Sent& sent) { return s_picture - sent.picture > PicturesBehind; });
    if (s_waiting.empty()) {
        return;
    }
    VITA_ZONE("prepares models");
    J3DTexture* const texture = j3dSys.getTexture();
    gx::begin_preparing();
    const u32 budget = screenIsBlack ? BudgetInTheDark : Budget;
    for (u32 bytes = 0; bytes < budget && !s_waiting.empty();) {
        Waiting& waiting = s_waiting.front();
        if (waiting.next >= waiting.model->getMaterialNum()) {
            s_waiting.pop_front();
            continue;
        }
        if (s_sent.empty() || s_sent.back().owner != waiting.owner || s_sent.back().picture != s_picture) {
            s_sent.push_back({waiting.owner, s_picture});
        }
        waiting.model->syncJ3DSys();
        bytes += send(waiting.model->getMaterialNodePointer(waiting.next++), waiting.endsWithWarp);
    }
    gx::end_preparing();
    J3DShape::resetVcdVatCache();
    j3dSys.setTexture(texture);
}
