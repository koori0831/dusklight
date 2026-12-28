#pragma once
/**
 * Searches among the processes of the game. Its own lists run through the memory of every process, which
 * costs the cache a miss for each. These copies hold what most searches ask for, in the same order, and are
 * made again after a change of the lists.
 */
#include <dolphin/types.h>

namespace vita {

using JudgeFunction = void* (*)(void* process, void* data);

/** After a process came to the layers or left them. */
void processes_changed() noexcept;
/** The same for the queue of the actors. */
void actors_changed() noexcept;

/** The first result that is not null, of all processes in all layers. */
void* judge_processes(JudgeFunction judge, void* data);
/** Of all actors in the queue. */
void* judge_actors(JudgeFunction judge, void* data);
/** Only of the processes with a name, for a `judge` that wants no others. */
void* judge_named_processes(s16 name, JudgeFunction judge, void* data);

}  // namespace vita
