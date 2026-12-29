#pragma once

#include <dolphin/mtx.h>

#include <cstdint>
#include <memory>

#ifdef __cplusplus
namespace dusk::interp {

typedef void (*InterpolationCallBack)(void* pUserWork);

#if TARGET_VITA
// Every picture on the console shows a step of the game as it is. That is known here, so the compiler
// leaves out what the game would do for pictures in between.
constexpr bool is_enabled() { return false; }
constexpr bool should_capture() { return false; }
constexpr bool is_presentation_active() { return false; }
constexpr bool presentation_sync_active() { return false; }
constexpr float get_interpolation_step() { return 0.0f; }
constexpr uint64_t sim_tick_seq() { return 0; }
inline void begin_record() {}
inline void end_record() {}
inline void begin_sim_tick() {}
inline void begin_frame(float) {}
inline void begin_presentation(float) {}
inline void end_presentation() {}
inline void request_presentation_sync() {}
inline void record_final_mtx(Mtx, const void*) {}
inline void record_final_mtx(Mtx) {}
inline void forget_mtx(const void*) {}
inline bool lookup_replacement(const void*, Mtx) { return false; }
inline bool lookup_concat_replacement(const void*, const void*, Mtx) { return false; }
inline void add_interpolation_callback(InterpolationCallBack, void*) {}
inline void add_interpolation_callback(InterpolationCallBack, void*, std::shared_ptr<void>) {}
#else
void begin_record();
void end_record();
void begin_sim_tick();
uint64_t sim_tick_seq();
void begin_frame(float step);
float get_interpolation_step();

void request_presentation_sync();
bool presentation_sync_active();

bool is_enabled();

bool should_capture();

void record_final_mtx(Mtx m, const void* key);
void record_final_mtx(Mtx m);

void forget_mtx(const void* key);

bool lookup_replacement(const void* key, Mtx out);
bool lookup_concat_replacement(const void* lhs, const void* rhs, Mtx out);

void begin_presentation(float step);
void end_presentation();
bool is_presentation_active();

void add_interpolation_callback(InterpolationCallBack pCallBack, void* pUserWork);
void add_interpolation_callback(InterpolationCallBack pCallBack, void* pUserWork, std::shared_ptr<void> owner);
#endif

}  // namespace dusk::interp
#endif
