#pragma once
/**
 * Aurora's GX front end (the GX functions, the display list reader and the register decoder) is used
 * as it is. Its headers name types of WebGPU, which does not exist on the console. This file stands
 * in for them, and carries the texture of the GXM renderer where Aurora keeps one of WebGPU.
 */
#include <cstdint>
#include <memory>
#include <string_view>

namespace vita::gx {
struct GpuTexture;
}

namespace wgpu {

struct StringView : std::string_view {
    using std::string_view::string_view;
};

struct Extent3D {
    uint32_t width = 1, height = 1, depthOrArrayLayers = 1;
};

struct Texture {
    std::shared_ptr<vita::gx::GpuTexture> gpu;
};

struct TextureView {};
struct Sampler {};
struct Buffer {};
struct BindGroup {};
struct RenderPipeline {};
struct ShaderModule {};
struct Device {};
struct Queue {};
struct Surface {};
struct Instance {};
struct AdapterInfo {};
struct CommandEncoder {};
struct RenderPassEncoder {};
struct SurfaceConfiguration {};
struct SamplerDescriptor {};
struct VertexBufferLayout {};
struct TexelCopyBufferLayout {};
struct TexelCopyTextureInfo {};
struct Color {
    double r, g, b, a;
};

enum class BackendType { Undefined };
enum class LoadOp { Undefined, Load, Clear };
enum class StoreOp { Undefined, Store, Discard };
enum class TextureFormat { Undefined, RGBA8Unorm, RGB10A2Unorm };

}  // namespace wgpu
