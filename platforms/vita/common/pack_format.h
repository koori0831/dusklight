#pragma once
/**
 * Native scene pack: the output of tools/scenepack, read by the Vita runtime.
 *
 * Everything in it is already in the layout that the Vita GPU reads. The runtime copies the texture
 * section to CDRAM and the geometry section to LPDDR, and does no conversion of its own.
 *
 * Little endian, 4-byte aligned, no pointers: only offsets from the start of a section.
 * No SDK headers here, the PC tools include this file as well.
 */
#include <cstdint>

namespace dusk::vita {

constexpr uint32_t PackMagic = 0x4B505644;  // "DVPK"
constexpr uint32_t PackVersion = 2;

constexpr uint32_t PackMaxTextures = 8;   // texture units that a material can use
constexpr uint32_t PackMaxTexGens = 8;
constexpr uint32_t PackMaxAttributes = 6;
constexpr uint32_t PackNone = 0xFFFFFFFF;
constexpr uint16_t PackNone16 = 0xFFFF;

constexpr uint32_t PackTextureAlignment = 256;  // enough for every texture layout, and for palettes

enum PackSection : uint32_t {
    PackSectionTextures,     // PackTexture[]
    PackSectionShaders,      // PackShader[]
    PackSectionMaterials,    // PackMaterial[]
    PackSectionLayouts,      // PackLayout[]
    PackSectionMeshes,       // PackMesh[]
    PackSectionClusters,     // PackCluster[]
    PackSectionCameras,      // PackCamera[]
    PackSectionEnvironment,  // PackEnvironment
    PackSectionText,         // NUL-terminated names and shader sources
    PackSectionTextureData,  // goes to CDRAM
    PackSectionGeometry,     // vertices and indices, goes to LPDDR
    PackSectionCompatData,   // RGBA8 copies of the textures, only for the comparison mode
    PackSectionCount,
};

struct PackRange {
    uint32_t offset, size;  // in bytes, from the start of the file
};

struct PackHeader {
    uint32_t magic, version, fileSize, flags;
    char stage[16];
    int32_t room;
    uint32_t reserved[3];
    PackRange sections[PackSectionCount];
};

enum PackTextureFormat : uint8_t {
    PackFormatUBC1,         // from CMPR
    PackFormatP4,           // from I4 and C4, 16-entry RGBA8 palette
    PackFormatP8,           // from C8, 256-entry RGBA8 palette
    PackFormatU8,           // from I8, read as RRRR
    PackFormatU8U8,         // from IA4 and IA8, intensity then alpha, read as GRRR
    PackFormatU5U6U5,       // from RGB565
    PackFormatU1U5U5U5,     // from RGB5A3 when every alpha is 0 or 1
    PackFormatU8U8U8U8,     // from RGBA8, and from RGB5A3 with partial alpha
};

struct PackTexture {
    uint32_t name;
    uint32_t data, dataSize;  // in PackSectionTextureData; Morton order, mip levels one after another
    uint32_t palette;         // in PackSectionTextureData, or PackNone
    uint32_t compatData;      // in PackSectionCompatData, linear RGBA8 mip chain, or PackNone
    uint16_t width, height;
    uint8_t format, mips;
    uint8_t gcFormat;
    uint8_t transparentTexels;  // UBC1: has punch-through texels, which decode to black
};

enum PackShaderStage : uint32_t { PackStageVertex, PackStageFragment };

struct PackShader {
    uint32_t stage;
    uint32_t source, sourceSize;  // Cg, in PackSectionText
    uint32_t hashLow, hashHigh;   // of the source: the name of the compiled program in the cache
};

enum PackPass : uint8_t {
    PackPassSky,          // camera-centred, behind everything
    PackPassOpaque,       // no blending, no discard: hidden-surface removal works fully
    PackPassAlphaTest,
    PackPassTranslucent,  // in the order of the original
    PackPassCount,
};

struct PackSampler {
    uint32_t texture;  // or PackNone
    uint8_t wrapS, wrapT;  // GXTexWrapMode
    uint8_t minFilter, magFilter;  // GXTexFilter
    float lodBias;
};

/**
 * The shaders have only the constants they need, found by name:
 *   uMvp[4]        rows of model-view-projection, for positions as they are stored; depth -w..w
 *   uFogRow        dot with the position gives the fog amount
 *   uLightDir[2], uLightCol[2], uAmbient, uMatColor
 *   uTexMtx[3 * n] rows, in the order of PackMaterial::texMtx
 *   uUvScale       uv0 in xy, uv1 in zw
 *   uReg[4]        initial PREV, C0, C1, C2
 *   uKonst[4], uFogColor, uIndMtx[2]
 *   uFogZ          fog from the pixel depth, comparison mode only
 */
struct PackMaterial {
    uint32_t name;
    uint16_t vertexShader, fragmentShader;
    uint16_t compatVertexShader, compatFragmentShader;  // comparison mode, or PackNone16
    uint8_t pass, cull;                                 // cull: GXCullMode
    uint8_t depthTest, depthFunc, depthWrite;           // depthFunc: GXCompare
    uint8_t blend, blendSrc, blendDst;                  // GXBlendFactor
    uint8_t samplerCount, texMtxCount;
    uint8_t layer;                                      // ambient colour of the room layer, 0-3
    uint8_t reserved;
    float matColor[4];
    float reg[4][4];
    float konst[4][4];
    float uvScale[4];
    float texMtx[PackMaxTexGens][3][4];
    float indMtx[2][4];
    float fogColor[4];
    float fogStart, fogEnd;
    PackSampler samplers[PackMaxTextures];
};

enum PackAttribute : uint8_t {
    PackAttributePosition,
    PackAttributeNormal,
    PackAttributeColor,
    PackAttributeUv0,
    PackAttributeUv1,
};

enum PackAttributeFormat : uint8_t { PackAttributeF32, PackAttributeS16, PackAttributeS8N, PackAttributeU8N };

struct PackLayoutAttribute {
    uint8_t attribute, format, components, offset;
};

struct PackLayout {
    uint32_t stride, count;
    PackLayoutAttribute attributes[PackMaxAttributes];
};

struct PackMesh {
    uint32_t material, layout;
    uint32_t vertices;       // byte offset in PackSectionGeometry
    uint32_t indices;        // byte offset in PackSectionGeometry, 16-bit triangle list
    uint32_t vertexCount, indexCount;
    uint32_t firstCluster, clusterCount;
    float positionScale;
    float center[3], extent[3];
};

/** A spatially compact run of a mesh's triangles, the unit of view culling. */
struct PackCluster {
    uint32_t firstIndex, indexCount;
    float center[3], extent[3];
};

struct PackCamera {
    int32_t point;  // number of the player start point, as in a stage change
    float position[3];
    float yaw;  // radians, 0 looks along +Z
    uint32_t benchmark;  // 1: one of the places that the viewer measures
};

struct PackEnvironment {
    float ambient[4][4];
    float lightDirection[2][4];  // towards the light, world space
    float lightColor[2][4];
    float fogColor[4];
    float fogStart, fogEnd;
    float cloudShadow;
    float nearZ, farZ;
    float clearColor[4];
};

static_assert(sizeof(PackHeader) == 48 + 8 * PackSectionCount);
static_assert(sizeof(PackTexture) == 28);
static_assert(sizeof(PackMesh) == 60);
static_assert(sizeof(PackCluster) == 32);

}  // namespace dusk::vita
