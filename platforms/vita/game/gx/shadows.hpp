#pragma once
/**
 * Shadows of characters. Each is a small picture of its models, seen from the light, and the ground around them is drawn
 * once more to show it. Most of that picture is empty, and the ground may fill the screen, so only the part of the ground is
 * drawn that can show something. The boxes around the vertices of the models tell which part that is.
 */
#include <cstdint>
#include <vector>

#include "vertex_decode.hpp"

namespace vita::gx {

/** Around the vertices of a mesh that one matrix moves. */
struct MatrixBox {
    uint8_t matrix;  // the number in the vertices, or CurrentMatrix
    float center[3], extent[3];
};
constexpr uint8_t CurrentMatrix = 0xFF;

/** Position and matrix, and neither light nor textures: what the picture of a shadow needs. */
bool has_only_places(const VertexLayout& layout) noexcept;

std::vector<MatrixBox> find_boxes(const VertexLayout& layout, const uint8_t* vertices, uint32_t count) noexcept;

/** From here on draws belong to the picture of this shadow. */
void start_shadow_picture(uint32_t number) noexcept;
void end_shadow_picture() noexcept;

/** What a draw with the current matrices covers, if it belongs to a shadow. */
void add_to_shadow(const std::vector<MatrixBox>& boxes) noexcept;
/** For draws of which nobody knows where they are. */
void add_everything_to_shadow() noexcept;

/** The ground around a character. */
struct ShadowGround {
    uint32_t number;           // of the shadow
    uint32_t vertexCount;      // three for each triangle
    const uint8_t* toPicture;  // two rows of a matrix, from a place in the world to one in the picture, from 0 to 1
    const uint8_t* vertices;   // Vec, not aligned
};
void draw_shadow_ground(const ShadowGround& ground) noexcept;

}  // namespace vita::gx
