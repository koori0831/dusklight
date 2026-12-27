#pragma once
/**
 * J3D models (.bmd, .bdl) as they are on the disc. Field names follow the J3D*InitData structures of
 * libs/JSystem; the values are GX enum values.
 */
#include <array>
#include <optional>

#include "bytes.hpp"

namespace scenepack {

using Matrix = std::array<std::array<float, 4>, 3>;

Matrix identity();
Matrix concat(const Matrix& a, const Matrix& b);

struct Timg {
    std::string name;
    uint8_t format = 0, wrapS = 0, wrapT = 0, paletteFormat = 0;
    uint16_t width = 0, height = 0, paletteCount = 0;
    uint8_t minFilter = 0, magFilter = 0, mips = 1;
    float lodBias = 0;
    View header;       // from the ResTIMG on: the offsets count from here
    bool external = false;  // the texels are in the stage archive, under the same name
};

Timg readTimg(std::string name, View fromHeader);

struct TevOp {
    uint8_t a, b, c, d, op, bias, scale, clamp, reg;
};

struct TevStage {
    uint8_t texCoord, texMap, channel;
    TevOp color, alpha;
    uint8_t konstColor, konstAlpha;
    std::array<uint8_t, 4> rasSwap, texSwap;
    uint8_t indStage, indFormat, indBias, indMatrix, indWrapS, indWrapT, indPrevious, indLod, indAlpha;
};

struct TexGen {
    uint8_t type, source, matrix;
};

struct TexMtx {
    uint8_t projection, info;
    std::array<float, 3> center;
    float scaleX, scaleY;
    int16_t rotation;
    float translateX, translateY;
    float effect[4][4];
};

struct ColorChannel {
    uint8_t enable, matSource, lightMask, diffuse, attenuation, ambSource;
};

struct IndTexStage {
    uint8_t coord, map, scaleS, scaleT;
};

struct Material {
    std::string name;
    uint8_t mode = 1;
    uint32_t cull = 0;
    uint8_t channelCount = 0;
    std::array<ColorChannel, 4> channels{};
    std::array<std::array<uint8_t, 4>, 2> matColor{}, ambColor{};
    std::vector<TexGen> texGens;
    std::array<std::optional<TexMtx>, 8> texMtx;
    std::array<int, 8> textures{};  // index in Model::textures, or -1
    std::vector<TevStage> stages;
    std::array<std::array<int16_t, 4>, 4> tevColor{};  // PREV, C0, C1, C2
    std::array<std::array<uint8_t, 4>, 4> konst{};
    std::vector<IndTexStage> indStages;
    std::array<std::array<float, 6>, 3> indMtx{};
    uint8_t fogType = 0;
    uint8_t alphaComp0 = 7, alphaRef0 = 0, alphaOp = 0, alphaComp1 = 7, alphaRef1 = 0;
    uint8_t blendType = 0, blendSrc = 0, blendDst = 0, blendOp = 0;
    uint8_t depthTest = 1, depthFunc = 3, depthWrite = 1;
};

struct Vertex {
    float position[3];
    float normal[3];
    uint8_t color[4];
    float uv[2][2];
    bool operator==(const Vertex&) const = default;
};

struct Shape {
    int material = -1;
    bool hasNormal = false, hasColor = false;
    std::array<bool, 2> hasUv{};
    std::vector<Vertex> triangles;  // three per triangle, in the order of the original
};

struct Model {
    std::vector<Material> materials;
    std::vector<Timg> textures;
    std::vector<Shape> shapes;  // in draw order
    int positionShift = -1;     // S16 positions with this many fraction bits, or -1 for floats
    std::vector<std::string> notes;  // features that the reader left out
};

Model readModel(View file);

}  // namespace scenepack
