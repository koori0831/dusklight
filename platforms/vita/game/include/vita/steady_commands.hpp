#pragma once
/** For a part of the picture that is the same most of the time, like the hearts and buttons. */
#include <dolphin/gx.h>

#include <vector>

namespace vita {

/**
 * Keeps the commands of the part. Once two pictures in a row had the same ones, only every third picture draws the part
 * and looks if there is something new, and those between them write the commands again. While the part moves, each
 * picture draws it.
 */
class SteadyCommands {
public:
    SteadyCommands();
    ~SteadyCommands();

    /** Writes the commands again and returns true, or the part has to be drawn before the call of `end`. */
    bool repeat();
    void end();

    /** Has to be called before something that the commands name goes away, like a texture. */
    void forget();

private:
    static constexpr u32 Repeats = 2;

    /** The commands, and those before them: the drawing thread may still read these. */
    std::vector<u8> mBytes, mBytesBefore;
    struct FrontEnd;
    FrontEnd* mFrontEnd;  // what the GX functions remember after the commands
    u32 mStart = 0, mPicture = 0, mRepeatsLeft = 0;
};

}  // namespace vita
