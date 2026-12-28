#pragma once
/** For J3D: display lists that seldom change. The renderer reads them once and keeps what they mean. */
#include <dolphin/types.h>

namespace vita {

/** Belongs to one display list, and lives as long as it does. */
class KnownList {
public:
    /** The list has a new content. */
    void changed() { mState = State::New; }

    /** Like GXCallDisplayList. */
    void call(const void* list, u32 size);

private:
    enum class State : u8 {
        New,   // no call since the last change. Lists that change for every picture stay here
        Same,  // one call
        Sent,  // the renderer has it
    };

    u32 mNumber = 0;
    u32 mPicture = 0;  // of the last call
    State mState = State::New;
};

}  // namespace vita
