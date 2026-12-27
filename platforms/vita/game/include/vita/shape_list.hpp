#pragma once
/** For J3D: display lists that the renderer may keep on the GPU instead of reading them every time. */
#include <dolphin/types.h>

namespace vita {

/** A number for a display list, new again whenever its content changes. */
u32 new_shape_number();

/**
 * Like GXCallDisplayList, for a list that holds only draws and stays as it is for as long as it has
 * this number. The list has to exist until GXDrawDone.
 */
void draw_shape_list(const void* list, u32 size, u32 number);

}  // namespace vita
