#include "shadows.hpp"

#include <vita/shadows.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>

#include "draw.hpp"
#include "gx/gx.hpp"
#include "stream.hpp"

namespace vita::gx {

using namespace aurora::gx;

namespace {

/** A part of the picture of a shadow, from 0 to 1 and from the upper left. */
struct Area {
    float low[2], high[2];
};
constexpr Area Nothing{{1, 1}, {0, 0}}, Everything{{0, 0}, {1, 1}};

constexpr uint32_t MostShadows = 8, NoShadow = MostShadows;
/** The picture is made smaller and its texels are mixed with their neighbours: a few texels more on each side. */
constexpr float Margin = 1.0f / 48;

std::array<Area, MostShadows> s_areas;
uint32_t s_current = NoShadow;

struct Corner {
    float place[3];
    float at[2];  // in the picture
};

Corner between(const Corner& a, const Corner& b, float part) {
    Corner result;
    for (int i = 0; i < 3; i++) {
        result.place[i] = a.place[i] + (b.place[i] - a.place[i]) * part;
    }
    for (int i = 0; i < 2; i++) {
        result.at[i] = a.at[i] + (b.at[i] - a.at[i]) * part;
    }
    return result;
}

/** A triangle cut by four lines has seven corners at most. */
struct Polygon {
    std::array<Corner, 8> corners;
    uint32_t count = 0;
};

/** Keeps what is on the right side of a line: where `sign` times the coordinate is not more than `limit`. */
void cut(Polygon& polygon, int axis, float sign, float limit) {
    Polygon result;
    for (uint32_t i = 0; i < polygon.count; i++) {
        const Corner &a = polygon.corners[i], &b = polygon.corners[i + 1 == polygon.count ? 0 : i + 1];
        const float da = limit - sign * a.at[axis], db = limit - sign * b.at[axis];
        if (da >= 0) {
            result.corners[result.count++] = a;
        }
        if ((da >= 0) != (db >= 0)) {
            result.corners[result.count++] = between(a, b, da / (da - db));
        }
    }
    polygon = result;
}

}  // namespace

bool has_only_places(const VertexLayout& layout) noexcept {
    constexpr uint8_t Position = 0, Matrices = 14;  // the names of the fields, see AttributeNames
    return std::all_of(layout.fields.begin(), layout.fields.begin() + layout.count,
                       [](const VertexField& field) { return field.name == Position || field.name == Matrices; });
}

std::vector<MatrixBox> find_boxes(const VertexLayout& layout, const uint8_t* vertices, uint32_t count) noexcept {
    struct Range {
        float low[3], high[3];
        bool used = false;
    };
    std::array<Range, 256> ranges{};
    uint32_t place = 0, matrix = ~0u;
    for (uint32_t i = 0; i < layout.count; i++) {
        (layout.fields[i].name == 0 ? place : matrix) = layout.fields[i].offset;
    }
    for (uint32_t i = 0; i < count; i++, vertices += layout.stride) {
        Range& range = ranges[matrix == ~0u ? CurrentMatrix : vertices[matrix]];
        float at[3];
        std::memcpy(at, vertices + place, sizeof at);
        for (int axis = 0; axis < 3; axis++) {
            range.low[axis] = range.used ? std::min(range.low[axis], at[axis]) : at[axis];
            range.high[axis] = range.used ? std::max(range.high[axis], at[axis]) : at[axis];
        }
        range.used = true;
    }
    std::vector<MatrixBox> boxes;
    for (uint32_t i = 0; i < ranges.size(); i++) {
        if (ranges[i].used) {
            MatrixBox& box = boxes.emplace_back();
            box.matrix = uint8_t(i);
            for (int axis = 0; axis < 3; axis++) {
                box.center[axis] = (ranges[i].low[axis] + ranges[i].high[axis]) / 2;
                box.extent[axis] = (ranges[i].high[axis] - ranges[i].low[axis]) / 2;
            }
        }
    }
    return boxes;
}

void start_shadow_picture(uint32_t number) noexcept {
    s_current = std::min(number, NoShadow);
    if (s_current != NoShadow) {
        s_areas[s_current] = Nothing;
    }
}

void end_shadow_picture() noexcept { s_current = NoShadow; }

void add_to_shadow(const std::vector<MatrixBox>& boxes) noexcept {
    if (s_current == NoShadow) {
        return;
    }
    Area& area = s_areas[s_current];
    const float* const projection = reinterpret_cast<const float*>(&g_gxState.proj);
    if (boxes.empty() || projection[12] != 0 || projection[13] != 0 || projection[14] != 0 || projection[15] != 1) {
        area = Everything;
        return;
    }
    for (const MatrixBox& box : boxes) {
        const uint32_t number = box.matrix == CurrentMatrix ? uint32_t(g_gxState.currentPnMtx) : box.matrix / 3u;
        const float* const matrix = reinterpret_cast<const float*>(&g_gxState.pnMtx[number % MaxPnMtx].pos);
        float center[3], extent[3];
        for (int row = 0; row < 3; row++) {
            const float* const m = matrix + 4 * row;
            center[row] = m[0] * box.center[0] + m[1] * box.center[1] + m[2] * box.center[2] + m[3];
            extent[row] = std::fabs(m[0]) * box.extent[0] + std::fabs(m[1]) * box.extent[1] + std::fabs(m[2]) * box.extent[2];
        }
        for (int axis = 0; axis < 2; axis++) {
            const float* const p = projection + 4 * axis;
            const float middle = p[0] * center[0] + p[1] * center[1] + p[2] * center[2] + p[3];
            const float size = std::fabs(p[0]) * extent[0] + std::fabs(p[1]) * extent[1] + std::fabs(p[2]) * extent[2];
            const float at = 0.5f + (axis == 0 ? 0.5f : -0.5f) * middle;  // rows count from the top
            area.low[axis] = std::min(area.low[axis], at - 0.5f * size - Margin);
            area.high[axis] = std::max(area.high[axis], at + 0.5f * size + Margin);
        }
    }
}

void add_everything_to_shadow() noexcept {
    if (s_current != NoShadow) {
        s_areas[s_current] = Everything;
    }
}

void draw_shadow_ground(const ShadowGround& ground) noexcept {
    Area area = ground.number < MostShadows ? s_areas[ground.number] : Everything;
    for (int axis = 0; axis < 2; axis++) {
        area.low[axis] = std::max(area.low[axis], 0.0f);
        area.high[axis] = std::min(area.high[axis], 1.0f);
        if (!(area.low[axis] < area.high[axis])) {
            return;
        }
    }
    float rows[2][4];
    std::memcpy(rows, ground.toPicture, sizeof rows);
    static std::vector<uint32_t> s_words;
    s_words.clear();
    const auto write = [](const Corner& corner) {
        for (const float value : corner.place) {
            s_words.push_back(std::byteswap(std::bit_cast<uint32_t>(value)));  // as the game writes vertices
        }
    };
    const uint8_t* from = ground.vertices;
    for (uint32_t i = 0; i + 3 <= ground.vertexCount; i += 3) {
        Polygon polygon;
        polygon.count = 3;
        uint32_t outside[4]{};
        for (uint32_t c = 0; c < 3; c++, from += 12) {
            Corner& corner = polygon.corners[2 - c];
            std::memcpy(corner.place, from, sizeof corner.place);
            for (int axis = 0; axis < 2; axis++) {
                const float* const row = rows[axis];
                corner.at[axis] = row[0] * corner.place[0] + row[1] * corner.place[1] + row[2] * corner.place[2] + row[3];
                outside[axis] += corner.at[axis] < area.low[axis];
                outside[axis + 2] += corner.at[axis] > area.high[axis];
            }
        }
        if (std::ranges::find(outside, 3u) != std::end(outside)) {
            continue;
        }
        for (int axis = 0; axis < 2; axis++) {
            if (outside[axis] != 0) {
                cut(polygon, axis, -1, -area.low[axis]);
            }
            if (outside[axis + 2] != 0) {
                cut(polygon, axis, 1, area.high[axis]);
            }
        }
        for (uint32_t c = 2; c < polygon.count; c++) {
            write(polygon.corners[0]);
            write(polygon.corners[c - 1]);
            write(polygon.corners[c]);
        }
    }
    if (!s_words.empty()) {
        draw({GX_TRIANGLES, GX_VTXFMT0, uint32_t(s_words.size() / 3), 12, reinterpret_cast<const uint8_t*>(s_words.data())});
    }
}

}  // namespace vita::gx

namespace fifo = aurora::gx::fifo;

static void write_step(u8 number) {
    fifo::write_u8(vita::gx::CommandPrefix);
    fifo::write_u16(vita::gx::ShadowPictureCommand);
    fifo::write_u8(number);
}

void vita::start_shadow_picture(u32 number) { write_step(u8(number)); }

void vita::end_shadow_picture() { write_step(0xFF); }

void vita::draw_shadow_ground(u32 number, const Mtx toPicture, const Vec* vertices, u32 count) {
    if (count == 0) {
        return;
    }
    gx::begin_drawing(gx::ShadowGroundCommand);
    fifo::write_u32(number);
    fifo::write_u32(count);
    fifo::write_data(toPicture, 2 * sizeof(toPicture[0]));
    fifo::write_data(vertices, count * sizeof(Vec));
    fifo::finish_draw();
}
