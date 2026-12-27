#pragma once
/** One scene pack in GPU memory, and the renderer for it. */
#include <psp2/gxm.h>

#include <string>
#include <vector>

#include "../../common/pack_format.h"
#include "gxm_device.hpp"
#include "math.hpp"
#include "shader_cache.hpp"

namespace viewer {

/** What the comparison changes. Both sides draw the same triangles to the same picture. */
struct DrawMode {
    bool nativeShaders = true;   // off: programs in the way of a run-time GX layer, and its draw order
    bool nativeTextures = true;  // off: linear RGBA8 copies
    bool operator==(const DrawMode&) const = default;
};

struct DrawStatistics {
    uint32_t draws = 0, triangles = 0, clusters = 0;
};

class Scene {
public:
    ~Scene();

    /** progress is called with a line of text while programs compile. */
    bool load(Device& device, ShaderCache& cache, const char* path, void (*progress)(const char*));

    const char* stage() const { return mHeader.stage; }
    int room() const { return int(mHeader.room); }
    const std::vector<dusk::vita::PackCamera>& cameras() const { return mCameras; }
    uint32_t nativeTextureBytes() const { return mTextureMemory.size; }
    uint32_t rgbaTextureBytes() const { return mCompatMemory.size; }

    /** Draws into the open scene of the device. */
    DrawStatistics draw(Device& device, const Camera& camera, const RenderMode& target, DrawMode mode);

private:
    static constexpr uint32_t MsaaModes = 2;  // none, 4x

    struct Program {
        const SceGxmProgram* program = nullptr;
        SceGxmShaderPatcherId id = nullptr;
    };
    /** Everything that a draw needs, worked out once: nothing is translated during a frame. */
    struct Pipeline {
        SceGxmVertexProgram* vertex = nullptr;
        SceGxmFragmentProgram* fragment[MsaaModes]{};
        const SceGxmProgramParameter *mvp = nullptr, *fogRow = nullptr, *fogDepth = nullptr;
        std::vector<uint32_t> vertexConstants;    // the default uniform buffer with the values that never change
        const void* fragmentConstants = nullptr;  // the same for the fragment program, already in GPU memory
        uint32_t textures = 0;                    // bits of the units in use
    };

    template <class T>
    std::vector<T> readList(int file, dusk::vita::PackSection section) const;
    bool readInto(int file, dusk::vita::PackSection section, uint8_t* target) const;
    bool createTextures();
    bool createProgram(Device& device, ShaderCache& cache, uint32_t index);
    bool createPipeline(Device& device, const dusk::vita::PackMesh& mesh, bool native, Pipeline& pipeline);
    void applySampler(SceGxmTexture& texture, const dusk::vita::PackSampler& sampler, uint32_t mips) const;
    const void* storeConstants(const std::vector<uint32_t>& data);

    Device* mDevice = nullptr;
    dusk::vita::PackHeader mHeader{};
    std::vector<dusk::vita::PackTexture> mTextures;
    std::vector<dusk::vita::PackShader> mShaders;
    std::vector<dusk::vita::PackMaterial> mMaterials;
    std::vector<dusk::vita::PackLayout> mLayouts;
    std::vector<dusk::vita::PackMesh> mMeshes;
    std::vector<dusk::vita::PackCluster> mClusters;
    std::vector<dusk::vita::PackCamera> mCameras;
    dusk::vita::PackEnvironment mEnvironment{};
    std::vector<char> mText;

    GpuMemory mTextureMemory, mCompatMemory, mGeometry, mConstants;
    uint32_t mConstantsUsed = 0;
    std::vector<Program> mPrograms;
    std::vector<Pipeline> mPipelines[2];        // by mesh: comparison, native
    std::vector<SceGxmTexture> mUnits[2];       // by material and sampler: RGBA8, native
};

}  // namespace viewer
