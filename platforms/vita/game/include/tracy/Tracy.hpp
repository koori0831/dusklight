#pragma once
/** The profiler of the desktop does nothing here. In files with VITA_ZONES its zones go to our log. */
#include_next <tracy/Tracy.hpp>

#ifdef VITA_ZONES
#include <vita/profile.hpp>
#undef ZoneScoped
#undef ZoneScopedN
#define ZoneScoped VITA_ZONE(__func__)
#define ZoneScopedN(name) VITA_ZONE(name)
#endif
