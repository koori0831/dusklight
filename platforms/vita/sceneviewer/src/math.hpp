#pragma once
/** Matrices as rows, vectors as columns: a row dotted with a point gives one coordinate. */
#include <array>
#include <cmath>

namespace viewer {

using Row = std::array<float, 4>;
using Matrix = std::array<Row, 4>;

inline Matrix multiply(const Matrix& a, const Matrix& b) {
    Matrix m;
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            m[r][c] = a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c] + a[r][3] * b[3][c];
        }
    }
    return m;
}

/** Scales the first three columns: for positions that are stored as integers. */
inline Matrix scaled(Matrix m, float scale) {
    for (Row& row : m) {
        for (int c = 0; c < 3; c++) {
            row[c] *= scale;
        }
    }
    return m;
}

struct Camera {
    float x = 0, y = 0, z = 0;
    float yaw = 0, pitch = 0;  // radians; yaw 0 looks along +Z
};

inline Matrix viewMatrix(const Camera& c) {
    const float sy = std::sin(c.yaw), cy = std::cos(c.yaw), sp = std::sin(c.pitch), cp = std::cos(c.pitch);
    const float axes[3][3] = {{-cy, 0, sy}, {-sy * sp, cp, -cy * sp}, {-sy * cp, -sp, -cy * cp}};
    Matrix m{};
    for (int r = 0; r < 3; r++) {
        m[r] = {axes[r][0], axes[r][1], axes[r][2], -(axes[r][0] * c.x + axes[r][1] * c.y + axes[r][2] * c.z)};
    }
    m[3][3] = 1;
    return m;
}

/** Depth from -w to w, for the usual viewport of GXM. */
inline Matrix projectionMatrix(float fovY, float aspect, float nearZ, float farZ) {
    const float f = 1 / std::tan(fovY / 2);
    Matrix m{};
    m[0][0] = f / aspect;
    m[1][1] = f;
    m[2][2] = (nearZ + farZ) / (nearZ - farZ);
    m[2][3] = 2 * nearZ * farZ / (nearZ - farZ);
    m[3][2] = -1;
    return m;
}

/** Whether a box can be visible: it is not wholly on the outer side of one clip plane. */
inline bool isVisible(const Matrix& clip, const float (&center)[3], const float (&extent)[3]) {
    for (int plane = 0; plane < 6; plane++) {
        const Row& axis = clip[plane / 2];
        const float sign = plane % 2 == 0 ? 1.0f : -1.0f;
        float distance = clip[3][3] + sign * axis[3], reach = 0;
        for (int i = 0; i < 3; i++) {
            const float n = clip[3][i] + sign * axis[i];
            distance += n * center[i];
            reach += std::fabs(n) * extent[i];
        }
        if (distance + reach < 0) {
            return false;
        }
    }
    return true;
}

}  // namespace viewer
