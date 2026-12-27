#pragma once
/** The primitives of the GameCube's GPU as single triangles. */
#include <dolphin/gx.h>

#include <cstdint>

namespace vita::gx {

/** How many indices `write_triangles` writes. Zero for lines and points. */
constexpr uint32_t triangle_indices(GXPrimitive primitive, uint32_t vertices) noexcept {
    switch (primitive) {
    case GX_TRIANGLES:
        return vertices / 3 * 3;
    case GX_TRIANGLESTRIP:
    case GX_TRIANGLEFAN:
        return vertices < 3 ? 0 : (vertices - 2) * 3;
    case GX_QUADS:
        return vertices / 4 * 6;
    default:
        return 0;
    }
}

/** `index(n)` gives what to write for vertex n. */
template <typename Index>
void write_triangles(GXPrimitive primitive, uint32_t vertices, uint16_t* to, Index&& index) noexcept {
    switch (primitive) {
    case GX_TRIANGLES:
        for (uint32_t i = 0; i < vertices / 3 * 3; i++) {
            to[i] = index(i);
        }
        break;
    case GX_TRIANGLESTRIP:
        for (uint32_t i = 2; i < vertices; i++, to += 3) {
            const uint32_t odd = i & 1;
            to[0] = index(i - 2 + odd);
            to[1] = index(i - 1 - odd);
            to[2] = index(i);
        }
        break;
    case GX_TRIANGLEFAN:
        for (uint32_t i = 2; i < vertices; i++, to += 3) {
            to[0] = index(0);
            to[1] = index(i - 1);
            to[2] = index(i);
        }
        break;
    case GX_QUADS:
        for (uint32_t i = 0; i + 3 < vertices; i += 4, to += 6) {
            to[0] = index(i);
            to[1] = index(i + 1);
            to[2] = index(i + 2);
            to[3] = index(i + 2);
            to[4] = index(i + 3);
            to[5] = index(i);
        }
        break;
    default:
        break;
    }
}

}  // namespace vita::gx
