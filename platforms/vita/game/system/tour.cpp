// A tour goes through places of the game by itself, so that two builds can be compared at the same
// spots. The file tour.txt in the data folder describes it, one line for each thing to do:
//
//     <second> warp <stage> <point> <room> [layer]
//     <second> stick <x> <y>          main stick, -72 to 72
//     <second> camera <x> <y>         right stick, -59 to 59
//     <second> hold <buttons>         hexadecimal PAD_BUTTON_ bits, 0 lets go
//     <second> items <x> <y>          these item numbers (hexadecimal) on the buttons X and Y
//     <second> wolf <on>              1 makes a wolf of Link at the next warp, with Midna on its back
//     <second> float <message>        shows this message (hexadecimal) without a window
//     <second> hint <action>          shows the button Z with the words of this action, 0 ends that
//     <second> slow <step> <picture>  makes the console slower by these milliseconds
//     <second> show <what>            shows all models, effects or screens, see showcase.hpp
//     <second> gpu <trial>            leaves out a part of the work of the GPU, see vita/gpu_trial.hpp
//     <second> hurry <on>             1 plays as fast as the console can, 0 at the normal speed
//
// The seconds count steps of the game (30 a second), not real time, so that a slow build sees the
// same tour. A # starts a comment.
#include "tour.hpp"

#include "d/d_com_inf_game.h"
#include "d/d_meter2_info.h"
#include "dusk/logging.h"
#include "log.hpp"
#include "showcase.hpp"

#include <cstdio>
#include <string>
#include <vector>

#include <vita/gpu_trial.hpp>
#include <vita/pace.hpp>

namespace {

struct Stop {
    enum class Kind { Warp, Stick, Camera, Hold, Items, Wolf, Float, Hint, Slow, Gpu, Hurry, Show } kind;
    int tick;
    std::string stage;
    int x = 0, y = 0, layer = -1;
};

constexpr int TicksPerSecond = 30;

std::vector<Stop> s_stops;
size_t s_next = 0;
int s_tick = 0;
int s_stickX = 0, s_stickY = 0, s_cameraX = 0, s_cameraY = 0;
unsigned s_buttons = 0;
u8 s_hint = 0;

void warp(const Stop& stop) {
    DuskLog.info("Tour: {} point {} room {} layer {}", stop.stage, stop.x, stop.y, stop.layer);
    dComIfGp_setNextStage(stop.stage.c_str(), static_cast<s16>(stop.x), static_cast<s8>(stop.y), static_cast<s8>(stop.layer));
}

void carry(const Stop& stop) {
    dComIfGs_setItem(SLOT_0, static_cast<u8>(stop.x));
    dComIfGs_setItem(SLOT_1, static_cast<u8>(stop.y));
    dComIfGs_setSelectItemIndex(SELECT_ITEM_X, SLOT_0);
    dComIfGs_setSelectItemIndex(SELECT_ITEM_Y, SLOT_1);
    dComIfGs_setArrowNum(30);
}

void transform(bool wolf) {
    dComIfGs_setTransformStatus(wolf ? 1 : 0);
    if (wolf) {
        dComIfGs_onEventBit(dSv_event_flag_c::M_009);  // she got on its back in the prison
        dComIfGs_onEventBit(dSv_event_flag_c::M_011);  // no chains
        dComIfGs_onEventBit(dSv_event_flag_c::M_067);  // she rides
        dComIfGs_onEventBit(dSv_event_flag_c::M_077);  // the crystal, without which the form depends on the story
    }
}

}  // namespace

void vita::tour::load() {
    FILE* file = std::fopen((std::string(vita::DataFolder) + "/tour.txt").c_str(), "r");
    if (!file) {
        return;
    }
    char line[128];
    while (std::fgets(line, sizeof line, file)) {
        float second = 0;
        char stage[16] = "";
        Stop stop{};
        if (std::sscanf(line, "%f warp %8s %d %d %d", &second, stage, &stop.x, &stop.y, &stop.layer) >= 4) {
            stop.kind = Stop::Kind::Warp;
            stop.stage = stage;
        } else if (std::sscanf(line, "%f stick %d %d", &second, &stop.x, &stop.y) == 3) {
            stop.kind = Stop::Kind::Stick;
        } else if (std::sscanf(line, "%f camera %d %d", &second, &stop.x, &stop.y) == 3) {
            stop.kind = Stop::Kind::Camera;
        } else if (std::sscanf(line, "%f hold %x", &second, reinterpret_cast<unsigned*>(&stop.x)) == 2) {
            stop.kind = Stop::Kind::Hold;
        } else if (std::sscanf(line, "%f items %x %x", &second, reinterpret_cast<unsigned*>(&stop.x), reinterpret_cast<unsigned*>(&stop.y)) == 3) {
            stop.kind = Stop::Kind::Items;
        } else if (std::sscanf(line, "%f wolf %d", &second, &stop.x) == 2) {
            stop.kind = Stop::Kind::Wolf;
        } else if (std::sscanf(line, "%f float %x", &second, reinterpret_cast<unsigned*>(&stop.x)) == 2) {
            stop.kind = Stop::Kind::Float;
        } else if (std::sscanf(line, "%f hint %d", &second, &stop.x) == 2) {
            stop.kind = Stop::Kind::Hint;
        } else if (std::sscanf(line, "%f slow %d %d", &second, &stop.x, &stop.y) == 3) {
            stop.kind = Stop::Kind::Slow;
        } else if (std::sscanf(line, "%f hurry %d", &second, &stop.x) == 2) {
            stop.kind = Stop::Kind::Hurry;
        } else if (std::sscanf(line, "%f gpu %d", &second, &stop.x) == 2) {
            stop.kind = Stop::Kind::Gpu;
        } else if (std::sscanf(line, "%f show %8s", &second, stage) == 2) {
            stop.kind = Stop::Kind::Show;
            stop.stage = stage;
        } else {
            continue;
        }
        stop.tick = static_cast<int>(second * TicksPerSecond);
        s_stops.push_back(std::move(stop));
    }
    std::fclose(file);
    DuskLog.info("Tour: {} stops", s_stops.size());
}

void vita::tour::step() {
    for (; s_next < s_stops.size() && s_stops[s_next].tick <= s_tick; s_next++) {
        const Stop& stop = s_stops[s_next];
        switch (stop.kind) {
        case Stop::Kind::Warp: warp(stop); break;
        case Stop::Kind::Stick: s_stickX = stop.x; s_stickY = stop.y; break;
        case Stop::Kind::Camera: s_cameraX = stop.x; s_cameraY = stop.y; break;
        case Stop::Kind::Hold: s_buttons = static_cast<unsigned>(stop.x); break;
        case Stop::Kind::Items: carry(stop); break;
        case Stop::Kind::Wolf: transform(stop.x != 0); break;
        case Stop::Kind::Float: dMeter2Info_setFloatingMessage(static_cast<u16>(stop.x), 5 * TicksPerSecond, false); break;
        case Stop::Kind::Hint: s_hint = static_cast<u8>(stop.x); break;
        case Stop::Kind::Slow: vita::pace::slow_down(stop.x * 1000, stop.y * 1000); break;
        case Stop::Kind::Gpu: vita::gpu_trial::set(static_cast<uint32_t>(stop.x)); break;
        case Stop::Kind::Hurry: vita::pace::hurry(stop.x != 0); break;
        case Stop::Kind::Show: vita::showcase::start(stop.stage); break;
        }
    }
    if (s_hint != 0) {
        dComIfGp_setZStatusForce(s_hint, 1);
    }
    s_tick++;
}

void vita::tour::hold(PADStatus& pad) {
    if (s_stops.empty()) {
        return;
    }
    pad.button |= static_cast<u16>(s_buttons);
    // PADClamp takes the dead zone away from what a stick says, and scales the rest.
    const auto add = [](s8& stick, int value, int max) {
        if (value != 0) {
            stick = static_cast<s8>((value > 0 ? 15 : -15) + value * 112 / max);
        }
    };
    add(pad.stickX, s_stickX, 72);
    add(pad.stickY, s_stickY, 72);
    add(pad.substickX, s_cameraX, 59);
    add(pad.substickY, s_cameraY, 59);
}
