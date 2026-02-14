#pragma once

class FRHITextureView;

enum class ERHIBackend {
    Vulkan,
    DirectX12,
    Metal
};

enum class ERHIFormat {
    R8G8B8A8_UNORM,
    B8G8R8A8_UNORM,
};

// Buffer 使用标志
enum class ERHIBufferUsage : uint32_t {
    None = 0,
    VertexBuffer = 1 << 0,
    IndexBuffer = 1 << 1,
    UniformBuffer = 1 << 2,
    TransferSrc = 1 << 3,  // 用于 Staging Buffer
    TransferDst = 1 << 4,  // 用于目标 Buffer
};

inline ERHIBufferUsage operator|(ERHIBufferUsage a, ERHIBufferUsage b) {
    return static_cast<ERHIBufferUsage>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

inline bool operator&(ERHIBufferUsage a, ERHIBufferUsage b) {
    return (static_cast<uint32_t>(a) & static_cast<uint32_t>(b)) != 0;
}

// 内存使用类型
enum class ERHIMemoryUsage {
    GPUOnly,        // 仅 GPU 可访问 (最快，用于顶点/索引缓冲)
    CPUToGPU,       // CPU 可写，GPU 可读 (用于 Staging Buffer)
    GPUToCPU,       // GPU 可写，CPU 可读 (用于回读)
};

struct FRHIExtent2D {
    uint32_t Width;
    uint32_t Height;
};

struct FRHIBufferDesc {
    uint64_t Size;
    ERHIBufferUsage Usage = ERHIBufferUsage::None;
    ERHIMemoryUsage MemoryUsage = ERHIMemoryUsage::GPUOnly;
};

// Texture 使用标志
enum class ERHITextureUsage : uint32_t {
    None = 0,
    RenderTarget = 1 << 0,      // 用作渲染目标
    DepthStencil = 1 << 1,      // 用作深度/模板缓冲
    ShaderResource = 1 << 2,    // 用作着色器资源
    TransientAttachment = 1 << 3, // 瞬态附件 (仅在 GPU 片上内存存在)
};

inline ERHITextureUsage operator|(ERHITextureUsage a, ERHITextureUsage b) {
    return static_cast<ERHITextureUsage>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

inline bool operator&(ERHITextureUsage a, ERHITextureUsage b) {
    return (static_cast<uint32_t>(a) & static_cast<uint32_t>(b)) != 0;
}

struct FRHITextureDesc {
    uint32_t Width;
    uint32_t Height;
    uint32_t MipLevels;
    ERHIFormat Format;
    ERHITextureUsage Usage = ERHITextureUsage::None;
    bool bTransient = false;  // 是否为瞬态附件 (Transient Attachment)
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