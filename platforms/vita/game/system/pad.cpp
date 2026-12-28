// The controller functions of the GameCube's SDK (PAD) for the buttons, sticks and motion sensors
// of the console. There is one player.
#include "pad.hpp"
#include "tour.hpp"

#include <dolphin/pad.h>

#include <psp2/ctrl.h>
#include <psp2/motion.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace {

struct Mapping {
    uint32_t native;
    uint16_t pad;
};

// A confirms with the circle and B is next to it, as in the games of the console in Japan. X and Y are where the
// Wii U has them.
constexpr Mapping ButtonMap[] = {
    {SCE_CTRL_CIRCLE, PAD_BUTTON_A},      {SCE_CTRL_CROSS, PAD_BUTTON_B},   {SCE_CTRL_TRIANGLE, PAD_BUTTON_X},
    {SCE_CTRL_SQUARE, PAD_BUTTON_Y},      {SCE_CTRL_START, PAD_BUTTON_START}, {SCE_CTRL_SELECT, PAD_TRIGGER_Z},
    {SCE_CTRL_LTRIGGER, PAD_TRIGGER_L},   {SCE_CTRL_RTRIGGER, PAD_TRIGGER_R}, {SCE_CTRL_UP, PAD_BUTTON_UP},
    {SCE_CTRL_DOWN, PAD_BUTTON_DOWN},     {SCE_CTRL_LEFT, PAD_BUTTON_LEFT}, {SCE_CTRL_RIGHT, PAD_BUTTON_RIGHT},
};

constexpr int StickCentre = 128, StickMinimum = 15;
constexpr float StandardGravity = 9.80665f;

/** The range of a GameCube stick: an octagon, max along the axes and corner in both on the diagonals. */
struct StickRange {
    int max, corner, radius;
};
constexpr StickRange MainStick{72, 40, 56}, SubStick{59, 31, 44};

uint32_t s_held = 0;
bool s_motionSampling = false, s_gyro = false, s_accelerometer = false;

s8 stick_value(uint8_t value, bool inverted) {
    const int offset = inverted ? StickCentre - 1 - value : value - StickCentre;
    return static_cast<s8>(std::clamp(offset, -127, 127));
}

int without_minimum(int value) {
    return std::abs(value) < StickMinimum ? 0 : value > 0 ? value - StickMinimum : value + StickMinimum;
}

void clamp_octagon(s8& stickX, s8& stickY, const StickRange& range) {
    const int signX = stickX < 0 ? -1 : 1, signY = stickY < 0 ? -1 : 1;
    int x = std::abs(without_minimum(stickX)) * range.max / (127 - StickMinimum);
    int y = std::abs(without_minimum(stickY)) * range.max / (127 - StickMinimum);
    const int longer = std::max(x, y), shorter = std::min(x, y);
    // Outside the edge between an axis and the diagonal: back to it, along the direction held.
    const int distance = range.corner * longer + (range.max - range.corner) * shorter;
    if (range.corner * range.max < distance) {
        x = range.corner * range.max * x / distance;
        y = range.corner * range.max * y / distance;
    }
    stickX = static_cast<s8>(signX * x);
    stickY = static_cast<s8>(signY * y);
}

void clamp_circle(s8& stickX, s8& stickY, int radius) {
    int x = without_minimum(stickX), y = without_minimum(stickY);
    if (const int squared = x * x + y * y; squared > radius * radius) {
        const int length = static_cast<int>(std::sqrt(static_cast<float>(squared)));
        x = x * radius / length;
        y = y * radius / length;
    }
    stickX = static_cast<s8>(x);
    stickY = static_cast<s8>(y);
}

void update_motion_sampling() {
    const bool wanted = s_gyro || s_accelerometer;
    if (wanted && !s_motionSampling) {
        sceMotionStartSampling();
    } else if (!wanted && s_motionSampling) {
        sceMotionStopSampling();
    }
    s_motionSampling = wanted;
}

}  // namespace

uint32_t vita::held_buttons() noexcept {
    return s_held;
}

extern "C" {

BOOL PADInit() {
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
    return TRUE;
}

u32 PADRead(PADStatus* status) {
    for (u32 port = 0; port < PAD_CHANMAX; port++) {
        status[port] = {};
        status[port].err = PAD_ERR_NO_CONTROLLER;
    }
    SceCtrlData data{};
    if (sceCtrlPeekBufferPositive(0, &data, 1) < 0) {
        s_held = 0;
        return 0;
    }
    s_held = data.buttons;

    PADStatus& pad = status[PAD_CHAN0];
    pad.err = PAD_ERR_NONE;
    for (const Mapping& mapping : ButtonMap) {
        if (data.buttons & mapping.native) {
            pad.button |= mapping.pad;
        }
    }
    pad.stickX = stick_value(data.lx, false);
    pad.stickY = stick_value(data.ly, true);
    pad.substickX = stick_value(data.rx, false);
    pad.substickY = stick_value(data.ry, true);
    vita::tour::hold(pad);
    pad.triggerLeft = pad.button & PAD_TRIGGER_L ? 0xFF : 0;
    pad.triggerRight = pad.button & PAD_TRIGGER_R ? 0xFF : 0;
    return 0;  // no port has a motor
}

BOOL PADReset(u32) { return TRUE; }
BOOL PADRecalibrate(u32) { return TRUE; }
void PADControlMotor(u32, u32) {}
void PADControlAllMotors(const u32*) {}
void PADSetSpec(u32) {}
void PADSetAnalogMode(u32) {}
PADKeyButtonBinding* PADGetKeyButtonBindings(u32, u32*) { return nullptr; }

// The triggers of the console are buttons: their value needs no clamping, only the sticks do.
void PADClamp(PADStatus* status) {
    if (status[PAD_CHAN0].err == PAD_ERR_NONE) {
        clamp_octagon(status[PAD_CHAN0].stickX, status[PAD_CHAN0].stickY, MainStick);
        clamp_octagon(status[PAD_CHAN0].substickX, status[PAD_CHAN0].substickY, SubStick);
    }
}

void PADClampCircle(PADStatus* status) {
    if (status[PAD_CHAN0].err == PAD_ERR_NONE) {
        clamp_circle(status[PAD_CHAN0].stickX, status[PAD_CHAN0].stickY, MainStick.radius);
        clamp_circle(status[PAD_CHAN0].substickX, status[PAD_CHAN0].substickY, SubStick.radius);
    }
}

BOOL PADHasSensor(u32 port, PADSensorType sensor) {
    return port == PAD_CHAN0 && (sensor == PAD_SENSOR_GYRO || sensor == PAD_SENSOR_ACCEL);
}

BOOL PADSetSensorEnabled(u32 port, PADSensorType sensor, BOOL enabled) {
    if (!PADHasSensor(port, sensor)) {
        return FALSE;
    }
    (sensor == PAD_SENSOR_GYRO ? s_gyro : s_accelerometer) = enabled;
    update_motion_sampling();
    return TRUE;
}

/**
 * The axes of a controller lying flat: x right, y up, z towards the player. The console's sensors
 * use x right, y towards the top edge and z out of the screen, which is the same for a console held
 * upright. Rates are in radians, accelerations in metres per second.
 */
BOOL PADGetSensorData(u32 port, PADSensorType sensor, f32* data, int nValues) {
    SceMotionState state;
    if (!PADHasSensor(port, sensor) || nValues < 3 || sceMotionGetState(&state) < 0) {
        return FALSE;
    }
    if (sensor == PAD_SENSOR_GYRO) {
        data[0] = state.angularVelocity.x;
        data[1] = state.angularVelocity.y;
        data[2] = state.angularVelocity.z;
    } else {
        data[0] = -state.acceleration.x * StandardGravity;
        data[1] = -state.acceleration.y * StandardGravity;
        data[2] = -state.acceleration.z * StandardGravity;
    }
    return TRUE;
}

}  // extern "C"
