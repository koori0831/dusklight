/**
 * f_op_actor_tag.cpp
 *
 */

#include "f_op/f_op_actor_tag.h"
#include "SSystem/SComponent/c_list.h"
#if TARGET_VITA
#include <vita/process_list.hpp>
#endif

DUSK_GAME_DATA node_list_class g_fopAcTg_Queue = {NULL, NULL, 0};

int fopAcTg_ToActorQ(create_tag_class* i_createTag) {
#if TARGET_VITA
    vita::actors_changed();
#endif
    return cTg_Addition(&g_fopAcTg_Queue, i_createTag);
}

void fopAcTg_ActorQTo(create_tag_class* i_createTag) {
#if TARGET_VITA
    vita::actors_changed();
#endif
    int _ = cTg_SingleCutFromTree(i_createTag);
}

int fopAcTg_Init(create_tag_class* i_createTag, void* i_data) {
    cTg_Create(i_createTag, i_data);
    return 1;
}
