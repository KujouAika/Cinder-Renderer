#pragma once

class FRHITextureView;

enum class FRHIBackend {
    Vulkan,
    DirectX12,
    Metal
};

enum class FRHIFormat {
    R8G8B8A8_UNORM,
    B8G8R8A8_UNORM,
};

struct FRHIExtent2D {
    uint32_t width;
    uint32_t height;
};

struct FRHIBufferDesc {
    uint64_t Size;
    // EBufferUsage Usage; // Vertex, Index, Uniform...
    // EMemoryUsage Memory; // GPU_Only, CPU_To_GPU...
};

struct FRHITextureDesc {
    uint32_t Width;
    uint32_t Height;
    uint32_t MipLevels;
    FRHIFormat Format;
    // ETextureUsage Usage; // RenderTarget, ShaderResource...
    // EMemoryUsage Memory; // GPU_Only, CPU_To_GPU...
};

struct FRHIPipelineDesc {
    // ... Shader, BlendState, DepthState ...
};

struct FRHIViewport {
    float X, Y, Width, Height;
    float MinDepth = 0.0f;
    float MaxDepth = 1.0f;
};

// 裁剪矩形
struct FRHIScissor {
    int32_t X, Y;
    uint32_t Width, Height;
};

struct FRHIRect {
    int32_t OffsetX;
    int32_t OffsetY;
    uint32_t Width;
    uint32_t Height;
};

enum class ERHIResourceState : uint8_t {
    Undefined,
    ColorAttachment,
    Present,
    TransferDst,
    ShaderResource,
    // ...
};

enum class ERHILoadOp { Load, Clear, DontCare };
enum class ERHIStoreOp { Store, DontCare };

struct FRHIColorAttachment {
    FRHITextureView* TextureView = nullptr;
    ERHILoadOp LoadOp = ERHILoadOp::Clear;
    ERHIStoreOp StoreOp = ERHIStoreOp::Store;
    float ClearValue[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
};

struct FRHIRenderingInfo {
    FRHIScissor RenderArea;
    uint32_t LayerCount = 1;
    const FRHIColorAttachment* ColorAttachments = nullptr;
    uint32_t ColorAttachmentCount = 0;
};

// 资源屏障描述 (Sync2 核心)
struct FRHITextureBarrier {
    class FRHITexture* Texture;
    ERHIResourceState OldState; // 自定义枚举: Undefined, ColorAttachment, Present...
    ERHIResourceState NewState;
};