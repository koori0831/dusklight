// The console's version of src/dusk/action_bindings.cpp: a binding is the number of a bit of
// SceCtrlButtons, and there are neither a keyboard nor controls drawn on the screen.
#include "dusk/action_bindings.h"

#include "dusk/settings.h"
#include "pad.hpp"

namespace dusk {
namespace {
constexpr u32 kPort = 0;

struct ActionState {
    ActionBindPressData press;
    bool virtualPressed = false;
    bool virtualAvailable = false;
};
std::array<ActionState, static_cast<int>(ActionBinds::COUNT)> s_actions{};

ActionState& state(ActionBinds action) {
    return s_actions[static_cast<int>(action)];
}
}  // namespace

ActionBindsMap& getActionBinds() {
    static ActionBindsMap actionBinds = {
        {ActionBinds::FIRST_PERSON_CAMERA, {&getSettings().actionBindings.firstPersonCamera, "First Person Camera"}},
        {ActionBinds::CALL_MIDNA, {&getSettings().actionBindings.callMidna, "Call Midna"}},
        {ActionBinds::OPEN_MAP_SCREEN, {&getSettings().actionBindings.openMapScreen, "Open Map Screen"}},
        {ActionBinds::TOGGLE_MINIMAP, {&getSettings().actionBindings.toggleMinimap, "Toggle Minimap"}},
        {ActionBinds::OPEN_DUSKLIGHT_MENU, {&getSettings().actionBindings.openDusklightMenu, "Open Dusklight Menu"}},
        {ActionBinds::TURBO_SPEED_BUTTON, {&getSettings().actionBindings.turboSpeedButton, "Turbo Speed Button"}},
    };
    return actionBinds;
}

int getActionBindButton(ActionBinds action, u32 port) {
    return (*getActionBinds()[action].configVars)[port];
}

bool isActionBound(ActionBinds action, u32 port) {
    return port == kPort &&
           (state(action).virtualAvailable || getActionBindButton(action, port) != PAD_NATIVE_BUTTON_INVALID);
}

bool isActionBoundAnyPort(ActionBinds action) {
    return isActionBound(action, kPort);
}

void updateActionBindings() {
    const uint32_t held = vita::held_buttons();
    for (auto& [action, _] : getActionBinds()) {
        ActionState& current = state(action);
        const int button = getActionBindButton(action, kPort);
        current.press.pressedPrevFrame = current.press.pressedCurFrame;
        current.press.pressedCurFrame = (current.virtualAvailable && current.virtualPressed) ||
                                        (button >= 0 && button < 32 && (held >> button & 1) != 0);
    }
}

void setVirtualActionBind(ActionBinds action, u32 port, bool pressed, bool available) {
    if (port == kPort) {
        state(action).virtualPressed = pressed;
        state(action).virtualAvailable = available;
    }
}

void clearVirtualActionBind(ActionBinds action, u32 port) {
    setVirtualActionBind(action, port, false, false);
}

void clearAllVirtualActionBinds() {
    for (ActionState& current : s_actions) {
        current.virtualPressed = false;
        current.virtualAvailable = false;
    }
}

bool getActionBindTrig(ActionBinds action, u32 port) {
    const ActionBindPressData& press = state(action).press;
    return port == kPort && press.pressedCurFrame && !press.pressedPrevFrame;
}

bool getActionBindHold(ActionBinds action, u32 port) {
    const ActionBindPressData& press = state(action).press;
    return port == kPort && press.pressedCurFrame && press.pressedPrevFrame;
}

bool getActionBindHoldAnyPort(ActionBinds action) {
    return getActionBindHold(action, kPort);
}

}  // namespace dusk
