#pragma once

#include <cstdint>
#include <string>
#include <vector>

class FRHIBuffer;
class FRHITexture;
class FRHITextureView;
class FRHISampler;
class FRHIPipeline;

enum class ERHIBackend : uint8_t
{
    Vulkan,
    DirectX12,
    Metal
};

// Bindless 描述符绑定后端模式
enum class ERHIDescriptorMode : uint8_t
{
    DescriptorBuffer, // VK_EXT_descriptor_buffer (现代 GPU 显存描述符缓冲)
    DescriptorSet     // Vulkan 1.2 descriptorIndexing UpdateAfterBind 回退模式
};

// 着色器前端语言选择 (Stage 18: HLSL/DXC 与 Slang 模块化双链路)
enum class ERHIShaderLang : uint8_t
{
    Hlsl = 0,  // 经典 DXC HLSL 6.6 着色器
    Slang = 1  // 现代 Slang (IGeometry/IMaterial/IToneMapper + ParameterBlock) 着色器
};

// 图形管线构建模式 (Stage 18: Monolithic 单体 vs VK_EXT_graphics_pipeline_library 4-Part 模块化链接)
enum class ERHIPsoMode : uint8_t
{
    Monolithic = 0, // 传统单体全量编译创建
    Gpl = 1         // VK_EXT_graphics_pipeline_library 4 阶段模块化子库缓存与快速链接
};

// VK_EXT_graphics_pipeline_library (GPL) 统计与基准遥测数据
struct FGplStats
{
    bool bSupported = false;
    bool bFastLinking = false;
    bool bEnabled = false;
    uint32_t VertexInputLibCount = 0;
    uint32_t PreRasterLibCount = 0;
    uint32_t FragmentShaderLibCount = 0;
    uint32_t FragmentOutputLibCount = 0;
    uint32_t TotalSharedLibs = 0;
    uint32_t LinkedPsoCount = 0;
    uint32_t CacheHitCount = 0;
    double MonolithicAvgMs = 0.0;
    double GplColdBuildMs = 0.0;
    double GplIncrementalLinkMs = 0.0;
    double LinkSpeedup = 0.0;
};

// 像素与深度格式
enum class ERHIFormat : uint8_t
{
    Undefined = 0,
    R8G8B8A8_UNORM,
    R8G8B8A8_SRGB,
    B8G8R8A8_UNORM,
    B8G8R8A8_SRGB,
    A2B10G10R10_UNORM_PACK32,
    R16G16B16A16_SFLOAT,
    R32_SFLOAT,
    R32G32_UINT,
    D32_SFLOAT,
};

// Buffer 使用标志
enum class ERHIBufferUsage : uint32_t
{
    None = 0,
    VertexBuffer = 1 << 0,
    IndexBuffer = 1 << 1,
    UniformBuffer = 1 << 2,
    TransferSrc = 1 << 3,
    TransferDst = 1 << 4,
    StorageBuffer = 1 << 5,
    IndirectBuffer = 1 << 6,
    ShaderDeviceAddress = 1 << 7,
    ResourceDescriptorBuffer = 1 << 8,
    SamplerDescriptorBuffer = 1 << 9,
    AccelerationStructureInput = 1 << 10,
    AccelerationStructureStorage = 1 << 11,
};

inline ERHIBufferUsage operator|(ERHIBufferUsage InA, ERHIBufferUsage InB)
{
    return static_cast<ERHIBufferUsage>(static_cast<uint32_t>(InA) | static_cast<uint32_t>(InB));
}

inline ERHIBufferUsage& operator|=(ERHIBufferUsage& InOutA, ERHIBufferUsage InB)
{
    InOutA = InOutA | InB;
    return InOutA;
}

inline bool operator&(ERHIBufferUsage InA, ERHIBufferUsage InB)
{
    return (static_cast<uint32_t>(InA) & static_cast<uint32_t>(InB)) != 0;
}

// 内存使用类型
enum class ERHIMemoryUsage : uint8_t
{
    GPUOnly,        // 仅 GPU 可访问 (最快，用于顶点/索引/存储缓冲)
    CPUToGPU,       // CPU 可写，GPU 可读 (用于 Staging / Uniform Buffer)
    GPUToCPU,       // GPU 可写，CPU 可读 (用于回读与截图)
};

// Texture 使用标志
enum class ERHITextureUsage : uint32_t
{
    None = 0,
    RenderTarget = 1 << 0,        // 用作渲染目标
    DepthStencil = 1 << 1,        // 用作深度/模板缓冲
    ShaderResource = 1 << 2,      // 用作着色器采样资源
    TransientAttachment = 1 << 3, // 瞬态附件 (仅在 GPU 片上内存存在)
    Storage = 1 << 4,             // 用作存储图像 (UAV / RWTexture)
    TransferSrc = 1 << 5,         // 传输源
    TransferDst = 1 << 6,         // 传输目标
};

inline ERHITextureUsage operator|(ERHITextureUsage InA, ERHITextureUsage InB)
{
    return static_cast<ERHITextureUsage>(static_cast<uint32_t>(InA) | static_cast<uint32_t>(InB));
}

inline ERHITextureUsage& operator|=(ERHITextureUsage& InOutA, ERHITextureUsage InB)
{
    InOutA = InOutA | InB;
    return InOutA;
}

inline bool operator&(ERHITextureUsage InA, ERHITextureUsage InB)
{
    return (static_cast<uint32_t>(InA) & static_cast<uint32_t>(InB)) != 0;
}

// 资源同步状态 (映射至 Vulkan Sync2 精确管线阶段与访问掩码)
enum class ERHIResourceState : uint8_t
{
    Undefined = 0,
    ColorAttachment,
    DepthStencilWrite,
    DepthStencilRead,
    ShaderResource,
    ComputeShaderResource,
    ComputeAndFragmentResource,
    UnorderedAccess,
    TransferSrc,
    TransferDst,
    Present,
    IndirectArgument,
    IndirectAndTransferSrc,
    TaskShaderUnorderedAccess,
    VertexBuffer,
    IndexBuffer,
};

// 着色器阶段位掩码
enum class ERHIShaderStage : uint32_t
{
    None = 0,
    Vertex = 1 << 0,
    Fragment = 1 << 1,
    Compute = 1 << 2,
    Task = 1 << 3,
    Mesh = 1 << 4,
    AllGraphics = Vertex | Fragment,
    All = Vertex | Fragment | Compute,
};

inline ERHIShaderStage operator|(ERHIShaderStage InA, ERHIShaderStage InB)
{
    return static_cast<ERHIShaderStage>(static_cast<uint32_t>(InA) | static_cast<uint32_t>(InB));
}

inline ERHIShaderStage& operator|=(ERHIShaderStage& InOutA, ERHIShaderStage InB)
{
    InOutA = InOutA | InB;
    return InOutA;
}

inline bool operator&(ERHIShaderStage InA, ERHIShaderStage InB)
{
    return (static_cast<uint32_t>(InA) & static_cast<uint32_t>(InB)) != 0;
}

// 比较操作
enum class ERHICompareOp : uint8_t
{
    Never,
    Less,
    Equal,
    LessOrEqual,
    Greater,
    NotEqual,
    GreaterOrEqual,
    Always,
};

// 面剔除模式
enum class ERHICullMode : uint8_t
{
    None,
    Front,
    Back,
    FrontAndBack,
};

// 正面绕序
enum class ERHIFrontFace : uint8_t
{
    CounterClockwise,
    Clockwise,
};

// 采样器过滤模式
enum class ERHISamplerFilter : uint8_t
{
    Nearest,
    Linear,
};

// 采样器寻址模式
enum class ERHISamplerAddressMode : uint8_t
{
    Repeat,
    MirroredRepeat,
    ClampToEdge,
    ClampToBorder,
};

// 采样器归约模式 (用于 Hi-Z Min/Max 降采样)
enum class ERHISamplerReductionMode : uint8_t
{
    Standard,
    Min,
    Max,
};

// 索引缓冲类型
enum class ERHIIndexType : uint8_t
{
    UInt16,
    UInt32,
};

enum class ERHILoadOp : uint8_t
{
    Load,
    Clear,
    DontCare
};

enum class ERHIStoreOp : uint8_t
{
    Store,
    DontCare
};

struct FRHIExtent2D
{
    uint32_t Width = 0;
    uint32_t Height = 0;
};

struct FRHIBufferDesc
{
    uint64_t Size = 0;
    ERHIBufferUsage Usage = ERHIBufferUsage::None;
    ERHIMemoryUsage MemoryUsage = ERHIMemoryUsage::GPUOnly;
    bool bConcurrentQueueAccess = false; // true 时在独立异步计算队列上启用 VK_SHARING_MODE_CONCURRENT
};

struct FRHITextureDesc
{
    uint32_t Width = 1;
    uint32_t Height = 1;
    uint32_t MipLevels = 1;
    ERHIFormat Format = ERHIFormat::Undefined;
    ERHITextureUsage Usage = ERHITextureUsage::None;
    bool bTransient = false;
    bool bConcurrentQueueAccess = false; // true 时在独立异步计算队列上启用 VK_SHARING_MODE_CONCURRENT
};

struct FRHISamplerDesc
{
    ERHISamplerFilter MagFilter = ERHISamplerFilter::Linear;
    ERHISamplerFilter MinFilter = ERHISamplerFilter::Linear;
    ERHISamplerFilter MipmapMode = ERHISamplerFilter::Linear;
    ERHISamplerAddressMode AddressModeU = ERHISamplerAddressMode::Repeat;
    ERHISamplerAddressMode AddressModeV = ERHISamplerAddressMode::Repeat;
    ERHISamplerAddressMode AddressModeW = ERHISamplerAddressMode::Repeat;
    float MipLodBias = 0.0f;
    float MinLod = 0.0f;
    float MaxLod = 1000.0f;
    bool bEnableAnisotropy = false;
    float MaxAnisotropy = 1.0f;
    bool bCompareEnable = false;
    ERHICompareOp CompareOp = ERHICompareOp::Always;
    ERHISamplerReductionMode ReductionMode = ERHISamplerReductionMode::Standard;
};

struct FRHIGraphicsPipelineDesc
{
    std::string VertexShaderPath;
    std::string VertexEntryPoint = "VSMain";
    std::string TaskShaderPath;
    std::string TaskEntryPoint = "ASMain";
    std::string MeshShaderPath;
    std::string MeshEntryPoint = "MSMain";
    std::string FragmentShaderPath;
    std::string FragmentEntryPoint = "PSMain";
    bool bUseMeshShader = false;

    std::vector<ERHIFormat> ColorAttachmentFormats;
    ERHIFormat DepthAttachmentFormat = ERHIFormat::Undefined;

    ERHICullMode CullMode = ERHICullMode::Back;
    ERHIFrontFace FrontFace = ERHIFrontFace::Clockwise;

    bool bDepthTest = true;
    bool bDepthWrite = true;
    ERHICompareOp DepthCompareOp = ERHICompareOp::Less;
    bool bDepthBiasEnable = false;
    float DepthBiasConstantFactor = 0.0f;
    float DepthBiasSlopeFactor = 0.0f;
    bool bBlendEnable = false;

    uint32_t PushConstantSize = 0;
    ERHIShaderStage PushConstantStages = ERHIShaderStage::AllGraphics;

    // 是否使用全局共享的 Bindless 管线布局 (Set 0=Samplers, Set 1=SampledImages, Set 2=StorageImages)
    bool bUseBindlessLayout = false;

    // 是否允许在设备启用 GPL 时采用 VK_EXT_graphics_pipeline_library 4-Part 模块化子库链接
    bool bAllowGpl = true;

    // 可选：外部管理的原生管线布局句柄（如 Bindless 共享布局）；为空时自动创建并拥有
    void* NativePipelineLayout = nullptr;
    std::string DebugName;
};

struct FRHIComputePipelineDesc
{
    std::string ComputeShaderPath;
    std::string EntryPoint = "CSMain";
    uint32_t PushConstantSize = 0;
    bool bUseBindlessLayout = false;
    void* NativePipelineLayout = nullptr;
    std::string DebugName;
};

struct FRHIViewport
{
    float X = 0.0f;
    float Y = 0.0f;
    float Width = 0.0f;
    float Height = 0.0f;
    float MinDepth = 0.0f;
    float MaxDepth = 1.0f;
};

// 裁剪矩形
struct FRHIScissor
{
    int32_t X = 0;
    int32_t Y = 0;
    uint32_t Width = 0;
    uint32_t Height = 0;
};

struct FRHIRect
{
    int32_t OffsetX = 0;
    int32_t OffsetY = 0;
    uint32_t Width = 0;
    uint32_t Height = 0;
};

struct FRHIColorAttachment
{
    FRHITextureView* TextureView = nullptr;
    ERHILoadOp LoadOp = ERHILoadOp::Clear;
    ERHIStoreOp StoreOp = ERHIStoreOp::Store;
    float ClearValue[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    uint32_t ClearUint[4] = { 0, 0, 0, 0 };
    bool bUseUintClear = false;
};

struct FRHIDepthAttachment
{
    FRHITextureView* TextureView = nullptr;
    ERHILoadOp LoadOp = ERHILoadOp::Clear;
    ERHIStoreOp StoreOp = ERHIStoreOp::Store;
    float ClearDepth = 1.0f;
    uint32_t ClearStencil = 0;
    bool bReadOnly = false;
};

struct FRHIRenderingInfo
{
    FRHIScissor RenderArea{};
    uint32_t LayerCount = 1;
    const FRHIColorAttachment* ColorAttachments = nullptr;
    uint32_t ColorAttachmentCount = 0;
    const FRHIDepthAttachment* DepthAttachment = nullptr;
};

// 纹理资源屏障描述 (Sync2)
struct FRHITextureBarrier
{
    FRHITexture* Texture = nullptr;
    ERHIResourceState OldState = ERHIResourceState::Undefined;
    ERHIResourceState NewState = ERHIResourceState::Undefined;
    uint32_t BaseMipLevel = 0;
    uint32_t MipCount = UINT32_MAX;
};

// 缓冲资源屏障描述 (Sync2)
struct FRHIBufferBarrier
{
    FRHIBuffer* Buffer = nullptr;
    ERHIResourceState OldState = ERHIResourceState::Undefined;
    ERHIResourceState NewState = ERHIResourceState::Undefined;
    uint64_t Offset = 0;
    uint64_t Size = UINT64_MAX;
};

// GPU 时间戳性能采样结果
struct FGpuTimingResult
{
    std::string Name;
    double DurationMs = 0.0;
};
