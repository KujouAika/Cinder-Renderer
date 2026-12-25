#include "Application/Application.h"
#include "RHI/Vulkan/VulkanDevice.h"
#include "Scene/BinaryMeshAsset.h"
#include "Scene/SceneBuilder.h"
#include <SDL2/SDL.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <iostream>
#include <unordered_map>
#include <glm/gtc/matrix_transform.hpp>

FApplication::FApplication(const FAppConfig& InConfig)
    : Config(InConfig)
    , bShowHud(InConfig.ShowHudOverride.value_or(InConfig.MaxFrames == 0U))
    , bFrustumCullEnabled(!InConfig.bDisableFrustumCull)
    , bOcclusionCullEnabled(!InConfig.bDisableOcclusionCull)
    , bPostHiZSkipEnabled(!InConfig.bDisablePostHiZSkip)
    , bConeCullEnabled(!InConfig.bDisableConeCull)
    , bCullFrozen(InConfig.bFreezeCull)
    , bShadowsEnabled(!InConfig.bDisableShadows)
    , bLodEnabled(!InConfig.bDisableLod)
    , bShadowSubTexelCullEnabled(!InConfig.bDisableShadowSubTexelCull)
    , LodPixelErrorThreshold(std::clamp(InConfig.LodPixelErrorThreshold, 0.1f, 20.0f))
    , ActivePipelineMode(InConfig.PipelineMode)
    , ActiveRenderPath(InConfig.RenderPath)
    , ActiveVizMode(InConfig.VizMode)
    , HiZDebugMipLevel(InConfig.HiZMipLevel)
    , SwRasterThresholdPx(std::clamp(InConfig.SwRasterThresholdPx, 0.0f, 64.0f))
    , ActiveToneMapper(InConfig.ToneMapper)
    , ExposureEv(std::clamp(InConfig.ExposureEv, -6.0f, 6.0f))
    , SunElevationDeg(std::clamp(InConfig.SunElevationDeg, 1.0f, 88.0f))
    , SunAzimuthDeg(InConfig.SunAzimuthDeg)
    , bAtmosphereEnabled(!InConfig.bDisableAtmosphere)
    , bBloomEnabled(!InConfig.bDisableBloom)
    , BloomIntensity(std::clamp(InConfig.BloomIntensity, 0.0f, 0.5f))
    , ActiveShadowMode(InConfig.ShadowMode)
    , bGiEnabled(!InConfig.bDisableGi)
    , GiIntensity(std::clamp(InConfig.GiIntensity, 0.0f, 3.0f))
    , bDenoiserEnabled(!InConfig.bDisableDenoiser)
{
    // 初始化 SDL (SDL_INIT_VIDEO 会自动初始化事件子系统)
    if (SDL_Init(SDL_INIT_VIDEO) != 0)
    {
        throw std::runtime_error("错误：初始化 SDL 失败: " + std::string(SDL_GetError()));
    }
}

FApplication::~FApplication()
{
    if (RHIDevice)
    {
        RHIDevice->WaitUntilIdle();
        ReleaseSceneResources();
        RHIDevice->Destroy();
        RHIDevice.reset();
    }
    AppWindow.reset();

    SDL_Quit();
    std::cout << "SDL 已安全关闭。" << std::endl;
}

void FApplication::Init()
{
    // 尽早检测 RenderDoc 注入（须在创建 Vulkan Device 之前完成 API 探测）
    RenderDoc.Init();
    if (Config.bRenderDocCapture && !RenderDoc.IsAttached())
    {
        std::cout << "[RenderDoc] 提示：已传入 --renderdoc-capture，但当前进程未通过 RenderDoc 启动，将跳过 .rdc 截帧" << std::endl;
    }

    // 定帧自动化或 --headless 默认采用隐藏窗口（零闪烁、不抢占焦点）；显式传入 --show-window 时强制显示
    const bool bHiddenWindow = !Config.bShowWindow && (Config.bHeadless || (Config.MaxFrames > 0U));
    AppWindow = std::make_unique<FWindow>(
        APP_NAME,
        static_cast<int>(Config.Width),
        static_cast<int>(Config.Height),
        bHiddenWindow);
    if (bHiddenWindow)
    {
        std::cout << "已启用隐藏窗口无焦点模式 (SDL_WINDOW_HIDDEN, " << Config.Width << "x" << Config.Height << ")" << std::endl;
    }
    RHIDevice = std::make_unique<FVulkanDevice>(
        *AppWindow,
        Config.bEnableSyncValidation,
        Config.DescriptorMode,
        Config.bRequestHdr10,
        Config.PsoMode);
    RHIDevice->Init();

    if (Config.ShaderLang == ERHIShaderLang::Slang)
    {
        std::cout << "[ShaderLang] Active=Slang (slangc 2025.17.2) | IGeometry/IMaterial/IToneMapper" << std::endl;
    }
    else
    {
        std::cout << "[ShaderLang] Active=HLSL (DXC sm_6_6)" << std::endl;
    }

    const FRHIExtent2D Extent = RHIDevice->GetSwapchain()->GetExtent();
    const float Aspect = static_cast<float>(Extent.Width) / static_cast<float>(std::max(Extent.Height, 1U));
    Camera.SetPerspective(50.0f, Aspect, 0.1f, 280.0f);

    if (Config.bTestDisocclusion)
    {
        // 反遮挡压力测试：前几帧面朝巨墙预热 Hi-Z，最后一帧瞬间切换至 overview 检验 Phase 2 零延迟补绘
        Camera.ApplyPreset("occluder");
        std::cout << "已启用反遮挡压力测试 (--test-disocclusion): 前序帧 occluder -> 最终帧 overview" << std::endl;
    }
    else
    {
        Camera.ApplyPreset(Config.CameraPreset);
    }

    CreateOrResizeDepthTexture(Extent.Width, Extent.Height);
    CreateOrResizeVisBufferTexture(Extent.Width, Extent.Height);
    CreateOrResizeSwVisBuffer(Extent.Width, Extent.Height);
    CreateOrResizeHdrColorTexture(Extent.Width, Extent.Height);
    CreateBindlessPbrPipeline();
    CreateMeshletPbrPipeline();
    CreateVisBufferPipelines();
    CreateHybridRasterPipelines();
    CreateTwoPhaseCullPipelines();
    CreateHiZDebugPipeline();
    SkyAtmosphere.Init(*RHIDevice);
    SpatioTemporalDenoiser.Init(*RHIDevice, Extent.Width, Extent.Height);
    PostProcess.Init(*RHIDevice, Extent.Width, Extent.Height, RHIDevice->GetSwapchain()->GetFormat(), Config.ShaderLang);
    BuildScene();
    RHIDevice->RunGplBenchmark();

    const bool bHybridSupported =
        (VisBufferWriteMeshletPipeline != nullptr) &&
        (SwRasterClearPipeline != nullptr) &&
        (SwRasterizePipeline != nullptr) &&
        (HybridResolvePipeline != nullptr) &&
        (SwVisBuffer != nullptr);

    if (ActivePipelineMode == ERenderPipelineMode::Hybrid)
    {
        if (!bHybridSupported)
        {
            std::cerr << "警告：当前 GPU 不支持 VK_EXT_mesh_shader 或 shaderBufferInt64Atomics，自动回退至 "
                      << (MeshletPbrPipeline ? "MeshShader" : "Indirect") << " 管线！" << std::endl;
            ActivePipelineMode = MeshletPbrPipeline ? ERenderPipelineMode::MeshShader : ERenderPipelineMode::Indirect;
        }
        else if (ActiveRenderPath != ERenderPath::VisBuffer)
        {
            std::cout << "提示：已指定 --pipeline hybrid，自动启用 64-Bit Visibility Buffer 渲染路径！" << std::endl;
            ActiveRenderPath = ERenderPath::VisBuffer;
        }
    }

    if (ActivePipelineMode == ERenderPipelineMode::MeshShader && !MeshletPbrPipeline)
    {
        std::cerr << "警告：当前 GPU 不支持 VK_EXT_mesh_shader，自动回退至 Indirect 管线！" << std::endl;
        ActivePipelineMode = ERenderPipelineMode::Indirect;
    }

    if (ActiveVizMode == EDebugVizMode::Hybrid)
    {
        if (bHybridSupported && ActivePipelineMode != ERenderPipelineMode::Hybrid)
        {
            std::cout << "提示：已指定 --viz hybrid，自动启用 Hybrid 混合光栅化管线与 VisBuffer 路径！" << std::endl;
            ActivePipelineMode = ERenderPipelineMode::Hybrid;
        }
        if (ActiveRenderPath != ERenderPath::VisBuffer)
        {
            ActiveRenderPath = ERenderPath::VisBuffer;
        }
    }

    if (ActiveVizMode == EDebugVizMode::VisBuffer && ActiveRenderPath != ERenderPath::VisBuffer)
    {
        std::cout << "提示：已指定 --viz visbuffer，自动启用 Visibility Buffer 渲染路径！" << std::endl;
        ActiveRenderPath = ERenderPath::VisBuffer;
    }

    if ((ActiveVizMode == EDebugVizMode::DenoiserRaw ||
         ActiveVizMode == EDebugVizMode::DenoiserClean ||
         ActiveVizMode == EDebugVizMode::DenoiserSplit ||
         ActiveVizMode == EDebugVizMode::RtAo) &&
        ActiveRenderPath != ERenderPath::VisBuffer)
    {
        std::cout << "提示：已指定 SVGF/RTAO 调试可视化，自动启用 Visibility Buffer 渲染路径！" << std::endl;
        ActiveRenderPath = ERenderPath::VisBuffer;
    }

    // 交互模式或显式传入 --hud 时初始化 Dear ImGui Vulkan 1.3 Dynamic Rendering 实时分析面板
    if (bShowHud || Config.MaxFrames == 0U)
    {
        auto* VulkanDevice = static_cast<FVulkanDevice*>(RHIDevice.get());
        DebugHud.Init(*VulkanDevice, *AppWindow);
        AppWindow->SetEventCallback([this](const SDL_Event& InEvent)
        {
            DebugHud.ProcessEvent(InEvent);
        });
    }
}

void FApplication::CreateOrResizeDepthTexture(uint32_t InWidth, uint32_t InHeight)
{
    if (InWidth == 0 || InHeight == 0)
    {
        return;
    }

    if (DepthTexture &&
        DepthTexture->GetDesc().Width == InWidth &&
        DepthTexture->GetDesc().Height == InHeight)
    {
        return;
    }

    // 重建深度附件前确保 GPU 空闲，防止释放仍在使用的图像资源
    if (DepthTexture)
    {
        RHIDevice->WaitUntilIdle();
        DepthTexture.reset();
    }

    FRHITextureDesc DepthDesc{};
    DepthDesc.Width = InWidth;
    DepthDesc.Height = InHeight;
    DepthDesc.MipLevels = 1;
    DepthDesc.Format = ERHIFormat::D32_SFLOAT;
    DepthDesc.Usage = ERHITextureUsage::DepthStencil | ERHITextureUsage::ShaderResource;
    DepthDesc.bTransient = false;

    DepthTexture = RHIDevice->CreateTexture(DepthDesc);
    RHIDevice->SetResourceName(DepthTexture.get(), "DepthTexture");
    DepthTextureState = ERHIResourceState::Undefined;

    std::cout << "Reverse-Z 深度缓冲创建成功: " << InWidth << "x" << InHeight << " (D32_SFLOAT)" << std::endl;

    // 同步创建或原地更新 Hi-Z 深度金字塔与 Bindless 槽位（零槽位泄漏）
    HiZPyramid.Resize(*RHIDevice, DepthTexture.get());
    const uint32_t MaxMip = (HiZPyramid.GetMipCount() > 0U) ? (HiZPyramid.GetMipCount() - 1U) : 0U;
    HiZDebugMipLevel = std::min(HiZDebugMipLevel, MaxMip);
    bHasPrevCamera = false;
}

void FApplication::CreateOrResizeVisBufferTexture(uint32_t InWidth, uint32_t InHeight)
{
    if (InWidth == 0 || InHeight == 0)
    {
        return;
    }

    if (VisBufferTexture &&
        VisBufferTexture->GetDesc().Width == InWidth &&
        VisBufferTexture->GetDesc().Height == InHeight)
    {
        return;
    }

    if (VisBufferTexture)
    {
        RHIDevice->WaitUntilIdle();
        VisBufferTexture.reset();
    }

    FRHITextureDesc VisDesc{};
    VisDesc.Width = InWidth;
    VisDesc.Height = InHeight;
    VisDesc.MipLevels = 1;
    VisDesc.Format = ERHIFormat::R32G32_UINT;
    VisDesc.Usage = ERHITextureUsage::RenderTarget | ERHITextureUsage::ShaderResource;
    VisDesc.bTransient = false;

    VisBufferTexture = RHIDevice->CreateTexture(VisDesc);
    RHIDevice->SetResourceName(VisBufferTexture.get(), "VisBufferTexture");
    VisBufferTextureState = ERHIResourceState::Undefined;

    if (!bHasVisBufferBindlessSlot)
    {
        VisBufferBindlessSlot = RHIDevice->RegisterBindlessTexture(VisBufferTexture->GetDefaultView());
        bHasVisBufferBindlessSlot = true;
    }
    else
    {
        RHIDevice->UpdateBindlessTexture(VisBufferBindlessSlot, VisBufferTexture->GetDefaultView());
    }

    std::cout << "64-Bit Visibility Buffer 创建成功: " << InWidth << "x" << InHeight
              << " (R32G32_UINT, BindlessSlot=" << VisBufferBindlessSlot << ")" << std::endl;
}

void FApplication::CreateOrResizeSwVisBuffer(uint32_t InWidth, uint32_t InHeight)
{
    if (InWidth == 0 || InHeight == 0 || !RHIDevice->SupportsBufferInt64Atomics())
    {
        return;
    }

    if (SwVisBuffer &&
        SwVisBufferWidth == InWidth &&
        SwVisBufferHeight == InHeight)
    {
        return;
    }

    if (SwVisBuffer)
    {
        RHIDevice->WaitUntilIdle();
        SwVisBuffer.reset();
    }

    const uint64_t ByteSize =
        static_cast<uint64_t>(InWidth) * static_cast<uint64_t>(InHeight) * sizeof(uint64_t);

    FRHIBufferDesc SwDesc{};
    SwDesc.Size = ByteSize;
    SwDesc.Usage = ERHIBufferUsage::StorageBuffer |
                   ERHIBufferUsage::ShaderDeviceAddress |
                   ERHIBufferUsage::TransferDst;
    SwDesc.MemoryUsage = ERHIMemoryUsage::GPUOnly;

    SwVisBuffer = RHIDevice->CreateBuffer(SwDesc);
    RHIDevice->SetResourceName(SwVisBuffer.get(), "SwVisBuffer64");
    SwVisBufferState = ERHIResourceState::Undefined;
    SwVisBufferWidth = InWidth;
    SwVisBufferHeight = InHeight;

    // 首次注册 Set 3 Bindless 槽位，后续动态 Resize 原地 Update（零槽位泄漏）
    if (!bHasSwVisBufferBindlessSlot)
    {
        SwVisBufferBindlessSlot = RHIDevice->RegisterBindlessStorageBuffer(SwVisBuffer.get());
        bHasSwVisBufferBindlessSlot = true;
    }
    else
    {
        RHIDevice->UpdateBindlessStorageBuffer(SwVisBufferBindlessSlot, SwVisBuffer.get());
    }

    std::cout << "64-Bit 原子软件光栅化缓冲 (SwVisBuffer) 创建成功: " << InWidth << "x" << InHeight
              << " (" << (static_cast<double>(ByteSize) / (1024.0 * 1024.0)) << " MB, Set3Slot="
              << SwVisBufferBindlessSlot << ")" << std::endl;
}

void FApplication::CreateOrResizeHdrColorTexture(uint32_t InWidth, uint32_t InHeight)
{
    if (InWidth == 0 || InHeight == 0)
    {
        return;
    }

    if (HdrColorTexture &&
        HdrColorTexture->GetDesc().Width == InWidth &&
        HdrColorTexture->GetDesc().Height == InHeight)
    {
        return;
    }

    if (HdrColorTexture)
    {
        RHIDevice->WaitUntilIdle();
        HdrColorTexture.reset();
    }

    FRHITextureDesc HdrDesc{};
    HdrDesc.Width = InWidth;
    HdrDesc.Height = InHeight;
    HdrDesc.MipLevels = 1;
    HdrDesc.Format = ERHIFormat::R16G16B16A16_SFLOAT;
    HdrDesc.Usage = ERHITextureUsage::RenderTarget | ERHITextureUsage::ShaderResource | ERHITextureUsage::Storage;
    HdrDesc.bTransient = false;

    HdrColorTexture = RHIDevice->CreateTexture(HdrDesc);
    RHIDevice->SetResourceName(HdrColorTexture.get(), "HdrColorTexture");
    HdrColorTextureState = ERHIResourceState::Undefined;

    // 原地更新 Bindless Sampled (Set 1) 与 Storage (Set 2) 槽位，Resize 零槽位泄漏
    if (!bHasHdrColorBindlessSlots)
    {
        HdrColorSampledSlot = RHIDevice->RegisterBindlessTexture(HdrColorTexture->GetDefaultView());
        HdrColorUavSlot = RHIDevice->RegisterBindlessStorageTexture(HdrColorTexture->GetDefaultView());
        bHasHdrColorBindlessSlots = true;
    }
    else
    {
        RHIDevice->UpdateBindlessTexture(HdrColorSampledSlot, HdrColorTexture->GetDefaultView());
        RHIDevice->UpdateBindlessStorageTexture(HdrColorUavSlot, HdrColorTexture->GetDefaultView());
    }

    std::cout << "16-Bit 线性 HDR 颜色目标创建成功: " << InWidth << "x" << InHeight
              << " (R16G16B16A16_SFLOAT, SampledSlot=" << HdrColorSampledSlot
              << ", UavSlot=" << HdrColorUavSlot << ")" << std::endl;
}

void FApplication::CreateBindlessPbrPipeline()
{
    const bool bUseSlang = (Config.ShaderLang == ERHIShaderLang::Slang);
    FRHIGraphicsPipelineDesc Desc{};
    Desc.VertexShaderPath = bUseSlang ? "BindlessPbr.slang.vert.spv" : "BindlessPbr.vert.spv";
    Desc.VertexEntryPoint = "VSMain";
    Desc.FragmentShaderPath = bUseSlang ? "BindlessPbr.slang.frag.spv" : "BindlessPbr.frag.spv";
    Desc.FragmentEntryPoint = "PSMain";
    Desc.ColorAttachmentFormats = { ERHIFormat::R16G16B16A16_SFLOAT };
    Desc.DepthAttachmentFormat = ERHIFormat::D32_SFLOAT;
    Desc.CullMode = ERHICullMode::Back;
    Desc.FrontFace = ERHIFrontFace::CounterClockwise;
    Desc.bDepthTest = true;
    Desc.bDepthWrite = true;
    // Reverse-Z: Near=1.0, Far=0.0，越近深度值越大
    Desc.DepthCompareOp = ERHICompareOp::GreaterOrEqual;
    Desc.bBlendEnable = false;
    Desc.bUseBindlessLayout = true;
    Desc.PushConstantSize = sizeof(FBindlessPbrPushConstants);
    Desc.PushConstantStages = ERHIShaderStage::All;
    Desc.DebugName = bUseSlang ? "BindlessPbrSlangReverseZPipeline" : "BindlessPbrReverseZPipeline";

    BindlessPbrPipeline = RHIDevice->CreateGraphicsPipeline(Desc);
}

void FApplication::CreateMeshletPbrPipeline()
{
    if (!RHIDevice->SupportsMeshShader())
    {
        return;
    }

    FRHIGraphicsPipelineDesc Desc{};
    Desc.TaskShaderPath = "MeshletPbr.task.spv";
    Desc.TaskEntryPoint = "ASMain";
    Desc.MeshShaderPath = "MeshletPbr.mesh.spv";
    Desc.MeshEntryPoint = "MSMain";
    Desc.FragmentShaderPath = "MeshletPbr.frag.spv";
    Desc.FragmentEntryPoint = "PSMain";
    Desc.bUseMeshShader = true;
    Desc.ColorAttachmentFormats = { ERHIFormat::R16G16B16A16_SFLOAT };
    Desc.DepthAttachmentFormat = ERHIFormat::D32_SFLOAT;
    Desc.CullMode = ERHICullMode::Back;
    Desc.FrontFace = ERHIFrontFace::CounterClockwise;
    Desc.bDepthTest = true;
    Desc.bDepthWrite = true;
    // Reverse-Z: Near=1.0, Far=0.0
    Desc.DepthCompareOp = ERHICompareOp::GreaterOrEqual;
    Desc.bBlendEnable = false;
    Desc.bUseBindlessLayout = true;
    Desc.PushConstantSize = sizeof(FMeshletPbrPushConstants);
    Desc.PushConstantStages = ERHIShaderStage::All;
    Desc.DebugName = "MeshletPbrReverseZPipeline";

    MeshletPbrPipeline = RHIDevice->CreateGraphicsPipeline(Desc);
}

void FApplication::CreateVisBufferPipelines()
{
    // 1. Indirect 几何写入管线 (R32G32_UINT + Reverse-Z D32_SFLOAT)
    {
        FRHIGraphicsPipelineDesc Desc{};
        Desc.VertexShaderPath = "VisBufferWriteIndirect.vert.spv";
        Desc.VertexEntryPoint = "VSMain";
        Desc.FragmentShaderPath = "VisBufferWriteIndirect.frag.spv";
        Desc.FragmentEntryPoint = "PSMain";
        Desc.ColorAttachmentFormats = { ERHIFormat::R32G32_UINT };
        Desc.DepthAttachmentFormat = ERHIFormat::D32_SFLOAT;
        Desc.CullMode = ERHICullMode::Back;
        Desc.FrontFace = ERHIFrontFace::CounterClockwise;
        Desc.bDepthTest = true;
        Desc.bDepthWrite = true;
        Desc.DepthCompareOp = ERHICompareOp::GreaterOrEqual;
        Desc.bBlendEnable = false;
        Desc.bUseBindlessLayout = true;
        Desc.PushConstantSize = sizeof(FBindlessPbrPushConstants);
        Desc.PushConstantStages = ERHIShaderStage::All;
        Desc.DebugName = "VisBufferWriteIndirectPipeline";

        VisBufferWriteIndirectPipeline = RHIDevice->CreateGraphicsPipeline(Desc);
    }

    // 2. Mesh Shader 几何写入管线（复用 MeshletPbr.task.spv + 轻量级 VisBufferWriteMeshlet.mesh/frag）
    if (RHIDevice->SupportsMeshShader())
    {
        FRHIGraphicsPipelineDesc Desc{};
        Desc.TaskShaderPath = "MeshletPbr.task.spv";
        Desc.TaskEntryPoint = "ASMain";
        Desc.MeshShaderPath = "VisBufferWriteMeshlet.mesh.spv";
        Desc.MeshEntryPoint = "MSMain";
        Desc.FragmentShaderPath = "VisBufferWriteMeshlet.frag.spv";
        Desc.FragmentEntryPoint = "PSMain";
        Desc.bUseMeshShader = true;
        Desc.ColorAttachmentFormats = { ERHIFormat::R32G32_UINT };
        Desc.DepthAttachmentFormat = ERHIFormat::D32_SFLOAT;
        Desc.CullMode = ERHICullMode::Back;
        Desc.FrontFace = ERHIFrontFace::CounterClockwise;
        Desc.bDepthTest = true;
        Desc.bDepthWrite = true;
        Desc.DepthCompareOp = ERHICompareOp::GreaterOrEqual;
        Desc.bBlendEnable = false;
        Desc.bUseBindlessLayout = true;
        Desc.PushConstantSize = sizeof(FMeshletPbrPushConstants);
        Desc.PushConstantStages = ERHIShaderStage::All;
        Desc.DebugName = "VisBufferWriteMeshletPipeline";

        VisBufferWriteMeshletPipeline = RHIDevice->CreateGraphicsPipeline(Desc);
    }

    // 3. 全屏延迟材质重建与解析重心梯度着色管线 (输出 4-MRT SVGF 解调目标: DirectSpec / RawIndirect / NormalDepth / DiffuseAlbedo)
    {
        FRHIGraphicsPipelineDesc Desc{};
        Desc.VertexShaderPath = "VisBufferShade.vert.spv";
        Desc.VertexEntryPoint = "VSMain";
        Desc.FragmentShaderPath = "VisBufferShade.frag.spv";
        Desc.FragmentEntryPoint = "PSMain";
        Desc.ColorAttachmentFormats = {
            ERHIFormat::R16G16B16A16_SFLOAT,
            ERHIFormat::R16G16B16A16_SFLOAT,
            ERHIFormat::R16G16B16A16_SFLOAT,
            ERHIFormat::R16G16B16A16_SFLOAT
        };
        Desc.DepthAttachmentFormat = ERHIFormat::Undefined;
        Desc.CullMode = ERHICullMode::None;
        Desc.FrontFace = ERHIFrontFace::CounterClockwise;
        Desc.bDepthTest = false;
        Desc.bDepthWrite = false;
        Desc.bBlendEnable = false;
        Desc.bUseBindlessLayout = true;
        Desc.PushConstantSize = sizeof(FVisBufferShadePushConstants);
        Desc.PushConstantStages = ERHIShaderStage::All;
        Desc.DebugName = "VisBufferShadeFullscreenMrtPipeline";

        VisBufferShadePipeline = RHIDevice->CreateGraphicsPipeline(Desc);
    }
}

void FApplication::CreateHybridRasterPipelines()
{
    if (!RHIDevice->SupportsBufferInt64Atomics())
    {
        return;
    }

    // 1. SwVisBuffer 64-Bit 清零 Compute 管线
    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "SwRasterClear.comp.spv";
        Desc.EntryPoint = "CSClearSwVisBuffer";
        Desc.PushConstantSize = sizeof(FSwRasterizePushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "SwVisBufferClearComputePipeline";
        SwRasterClearPipeline = RHIDevice->CreateComputePipeline(Desc);
    }

    // 2. Nanite 风格 64-Bit 原子计算软件光栅化器 Compute 管线
    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "SwRasterize.comp.spv";
        Desc.EntryPoint = "CSMain";
        Desc.PushConstantSize = sizeof(FSwRasterizePushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "SwRasterizeComputePipeline";
        SwRasterizePipeline = RHIDevice->CreateComputePipeline(Desc);
    }

    // 3. SW->HW VisBuffer + Reverse-Z Depth 全屏硬件深度测试合并管线
    {
        FRHIGraphicsPipelineDesc Desc{};
        Desc.VertexShaderPath = "HybridResolve.vert.spv";
        Desc.VertexEntryPoint = "VSMain";
        Desc.FragmentShaderPath = "HybridResolve.frag.spv";
        Desc.FragmentEntryPoint = "PSMain";
        Desc.ColorAttachmentFormats = { ERHIFormat::R32G32_UINT };
        Desc.DepthAttachmentFormat = ERHIFormat::D32_SFLOAT;
        Desc.CullMode = ERHICullMode::None;
        Desc.FrontFace = ERHIFrontFace::CounterClockwise;
        Desc.bDepthTest = true;
        Desc.bDepthWrite = true;
        Desc.DepthCompareOp = ERHICompareOp::GreaterOrEqual;
        Desc.bBlendEnable = false;
        Desc.bUseBindlessLayout = true;
        Desc.PushConstantSize = sizeof(FHybridResolvePushConstants);
        Desc.PushConstantStages = ERHIShaderStage::All;
        Desc.DebugName = "HybridSwToHwResolvePipeline";
        HybridResolvePipeline = RHIDevice->CreateGraphicsPipeline(Desc);
    }
}

void FApplication::CreateTwoPhaseCullPipelines()
{
    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "HiZBuild.comp.spv";
        Desc.EntryPoint = "CSMain";
        Desc.PushConstantSize = sizeof(FHiZBuildPushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "HiZBuildPyramidPipeline";
        HiZBuildPipeline = RHIDevice->CreateComputePipeline(Desc);
    }

    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "HiZBuildFused.comp.spv";
        Desc.EntryPoint = "CSMainFused";
        Desc.PushConstantSize = sizeof(FHiZBuildPushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "HiZBuildFusedLdsPipeline";
        HiZBuildFusedPipeline = RHIDevice->CreateComputePipeline(Desc);
    }

    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "PrepareFrame.comp.spv";
        Desc.EntryPoint = "CSPrepareFrame";
        Desc.PushConstantSize = sizeof(FMeshBatchHelperPushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "MeshBatchPrepareFramePipeline";
        PrepareFramePipeline = RHIDevice->CreateComputePipeline(Desc);
    }

    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "CompactPhase1.comp.spv";
        Desc.EntryPoint = "CSCompactPhase1";
        Desc.PushConstantSize = sizeof(FMeshBatchHelperPushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "MeshBatchCompactPhase1Pipeline";
        CompactPhase1Pipeline = RHIDevice->CreateComputePipeline(Desc);
    }

    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "CompactPhase2.comp.spv";
        Desc.EntryPoint = "CSCompactPhase2";
        Desc.PushConstantSize = sizeof(FMeshBatchHelperPushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "MeshBatchCompactPhase2Pipeline";
        CompactPhase2Pipeline = RHIDevice->CreateComputePipeline(Desc);
    }

    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "TwoPhaseCullPhase1.comp.spv";
        Desc.EntryPoint = "CSMainPhase1";
        Desc.PushConstantSize = sizeof(FTwoPhaseCullPushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "TwoPhaseCullPhase1Pipeline";
        CullPhase1Pipeline = RHIDevice->CreateComputePipeline(Desc);
    }

    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "TwoPhaseCullPhase2.comp.spv";
        Desc.EntryPoint = "CSMainPhase2";
        Desc.PushConstantSize = sizeof(FTwoPhaseCullPushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "TwoPhaseCullPhase2Pipeline";
        CullPhase2Pipeline = RHIDevice->CreateComputePipeline(Desc);
    }
}

void FApplication::CreateHiZDebugPipeline()
{
    FRHIGraphicsPipelineDesc Desc{};
    Desc.VertexShaderPath = "HiZDebug.vert.spv";
    Desc.VertexEntryPoint = "VSMain";
    Desc.FragmentShaderPath = "HiZDebug.frag.spv";
    Desc.FragmentEntryPoint = "PSMain";
    Desc.ColorAttachmentFormats = { RHIDevice->GetSwapchain()->GetFormat() };
    Desc.DepthAttachmentFormat = ERHIFormat::Undefined;
    Desc.CullMode = ERHICullMode::None;
    Desc.FrontFace = ERHIFrontFace::CounterClockwise;
    Desc.bDepthTest = false;
    Desc.bDepthWrite = false;
    Desc.bBlendEnable = false;
    Desc.bUseBindlessLayout = true;
    Desc.PushConstantSize = sizeof(FHiZDebugPushConstants);
    Desc.PushConstantStages = ERHIShaderStage::All;
    Desc.DebugName = "HiZDebugVisualizationPipeline";

    HiZDebugPipeline = RHIDevice->CreateGraphicsPipeline(Desc);
}

uint32_t FApplication::UploadAndRegisterTexture(const FTextureData& InData, bool bInGenerateMipmaps)
{
    const uint32_t MipLevels = bInGenerateMipmaps
        ? FTextureGenerator::CalculateMipLevels(InData.Width, InData.Height)
        : 1U;

    FRHITextureDesc Desc{};
    Desc.Width = InData.Width;
    Desc.Height = InData.Height;
    Desc.MipLevels = MipLevels;
    Desc.Format = InData.Format;
    Desc.Usage = ERHITextureUsage::ShaderResource | ERHITextureUsage::TransferDst;
    if (MipLevels > 1)
    {
        Desc.Usage |= ERHITextureUsage::TransferSrc;
    }

    auto Texture = RHIDevice->CreateTexture(Desc);
    const std::string TexName = "SceneTexture_" + std::to_string(SceneTextures.size());
    RHIDevice->SetResourceName(Texture.get(), TexName.c_str());
    if (MipLevels > 1)
    {
        RHIDevice->UploadTextureWithMipmaps(Texture.get(), InData.Pixels.data(), InData.Pixels.size());
    }
    else
    {
        RHIDevice->UploadTextureData(Texture.get(), InData.Pixels.data(), InData.Pixels.size(), 0);
    }

    const uint32_t TexId = RHIDevice->RegisterBindlessTexture(Texture->GetDefaultView());
    SceneTextures.push_back(std::move(Texture));
    return TexId;
}

FBindlessPbrTextureIds FApplication::UploadAndRegisterPbrSet(const FPbrTextureSet& InSet)
{
    FBindlessPbrTextureIds Ids{};
    Ids.AlbedoTexId = UploadAndRegisterTexture(InSet.Albedo, true);
    Ids.NormalTexId = UploadAndRegisterTexture(InSet.Normal, true);
    Ids.OrmTexId    = UploadAndRegisterTexture(InSet.Orm, true);
    return Ids;
}

void FApplication::BuildScene()
{
    // 1. 创建各向异性线性 Mipmap 采样器并注册到 Bindless Sampler 槽位
    FRHISamplerDesc SamplerDesc{};
    SamplerDesc.MagFilter = ERHISamplerFilter::Linear;
    SamplerDesc.MinFilter = ERHISamplerFilter::Linear;
    SamplerDesc.MipmapMode = ERHISamplerFilter::Linear;
    SamplerDesc.AddressModeU = ERHISamplerAddressMode::Repeat;
    SamplerDesc.AddressModeV = ERHISamplerAddressMode::Repeat;
    SamplerDesc.AddressModeW = ERHISamplerAddressMode::Repeat;
    SamplerDesc.bEnableAnisotropy = true;
    SamplerDesc.MaxAnisotropy = 16.0f;
    SamplerDesc.MinLod = 0.0f;
    SamplerDesc.MaxLod = 16.0f;

    AnisoSampler = RHIDevice->CreateSampler(SamplerDesc);
    RHIDevice->SetResourceName(AnisoSampler.get(), "AnisoSampler");
    DefaultSamplerId = RHIDevice->RegisterBindlessSampler(AnisoSampler.get());

    // 2. 上传 1x1 默认回退纹理（White / FlatNormal / DefaultORM）
    const uint32_t DefaultWhiteTexId  = UploadAndRegisterTexture(FTextureGenerator::CreateDefaultWhite(), false);
    const uint32_t DefaultNormalTexId = UploadAndRegisterTexture(FTextureGenerator::CreateDefaultNormal(), false);
    const uint32_t DefaultOrmTexId    = UploadAndRegisterTexture(FTextureGenerator::CreateDefaultOrm(), false);
    (void)DefaultWhiteTexId;
    (void)DefaultNormalTexId;
    (void)DefaultOrmTexId;

    // 3. 生成并上传 5 套 512x512 程序化 PBR 纹理组（每张含 10 级 GPU Mipmap）
    const FBindlessPbrTextureIds StoneBrickTex     = UploadAndRegisterPbrSet(FTextureGenerator::CreateStoneBrick(512));
    const FBindlessPbrTextureIds BrushedMetalTex   = UploadAndRegisterPbrSet(FTextureGenerator::CreateBrushedMetal(512));
    const FBindlessPbrTextureIds TechHexTex        = UploadAndRegisterPbrSet(FTextureGenerator::CreateTechHexPanel(512));
    const FBindlessPbrTextureIds PolishedMarbleTex = UploadAndRegisterPbrSet(FTextureGenerator::CreatePolishedMarble(512));
    const FBindlessPbrTextureIds CheckeredFloorTex = UploadAndRegisterPbrSet(FTextureGenerator::CreateCheckeredFloor(512));

    std::cout << "Bindless PBR 纹理上传完成: 纹理总数=" << SceneTextures.size()
              << " (含 3 张 1x1 回退纹理 + 5 套 512x512 10-Mip PBR 纹理组)" << std::endl;

    // 4. 注册 9 种 Texture-ID Bindless PBR 材质到 FMaterialManager
    auto MakeMaterial = [&](
        const FBindlessPbrTextureIds& InTexIds,
        const glm::vec3& InBaseColor,
        float InUvScale,
        float InMetallicFactor,
        float InRoughnessFactor,
        float InNormalStrength,
        const glm::vec3& InEmissive = glm::vec3(0.0f)) -> uint32_t
    {
        FGpuMaterialData Mat{};
        Mat.BaseColorFactor = glm::vec4(InBaseColor, 1.0f);
        Mat.EmissiveAndUvScale = glm::vec4(InEmissive, InUvScale);
        Mat.AlbedoTexId = InTexIds.AlbedoTexId;
        Mat.NormalTexId = InTexIds.NormalTexId;
        Mat.OrmTexId = InTexIds.OrmTexId;
        Mat.SamplerId = DefaultSamplerId;
        Mat.MetallicFactor = InMetallicFactor;
        Mat.RoughnessFactor = InRoughnessFactor;
        Mat.NormalStrength = InNormalStrength;
        return MaterialManager.AddMaterial(Mat);
    };

    FSceneMaterialPalette MaterialPalette{};
    MaterialPalette.Floor          = MakeMaterial(CheckeredFloorTex, glm::vec3(1.00f, 1.00f, 1.00f), 0.25f, 1.0f, 1.00f, 1.15f);
    MaterialPalette.StoneBrick     = MakeMaterial(StoneBrickTex,     glm::vec3(1.00f, 0.98f, 0.95f), 1.00f, 1.0f, 1.00f, 1.30f);
    MaterialPalette.BrushedGold    = MakeMaterial(BrushedMetalTex,   glm::vec3(1.00f, 0.66f, 0.18f), 2.00f, 1.0f, 0.85f, 0.65f);
    MaterialPalette.BrushedCopper  = MakeMaterial(BrushedMetalTex,   glm::vec3(0.96f, 0.46f, 0.30f), 2.00f, 1.0f, 0.92f, 0.65f);
    MaterialPalette.BrushedSteel   = MakeMaterial(BrushedMetalTex,   glm::vec3(0.90f, 0.93f, 0.98f), 2.00f, 1.0f, 0.72f, 0.60f);
    MaterialPalette.BrushedCobalt  = MakeMaterial(BrushedMetalTex,   glm::vec3(0.22f, 0.50f, 0.95f), 2.00f, 1.0f, 0.85f, 0.65f);
    MaterialPalette.TechHex        = MakeMaterial(TechHexTex,        glm::vec3(1.00f, 1.00f, 1.00f), 1.00f, 1.0f, 1.00f, 1.25f);
    MaterialPalette.PolishedMarble = MakeMaterial(PolishedMarbleTex, glm::vec3(1.00f, 1.00f, 1.00f), 1.50f, 1.0f, 0.95f, 0.42f);
    MaterialPalette.CrimsonMarble  = MakeMaterial(PolishedMarbleTex, glm::vec3(0.88f, 0.22f, 0.20f), 1.50f, 1.0f, 0.90f, 0.42f);

    MaterialManager.BuildGpuBuffer(*RHIDevice);

    // 5. 加载或烘焙 5 种逻辑基础网格的自定义二进制 .cmesh 资产 (每基础网格含 4 级 LOD + 预构建 Meshlet + 32^3 局部 SDF)
    const std::filesystem::path CacheDir = Config.AssetCacheDir.empty()
        ? (std::filesystem::current_path() / "Assets")
        : std::filesystem::path(Config.AssetCacheDir);
    const std::string ModeSuffix = Config.bHighPoly ? "_hp.cmesh" : "_std.cmesh";

    struct FBaseMeshSpec
    {
        std::string Name;
        std::array<float, MAX_LOD_LEVELS> Errors;
        std::function<std::array<FMeshData, MAX_LOD_LEVELS>()> Generator;
    };

    std::array<FBaseMeshSpec, 5> MeshSpecs;
    MeshSpecs[0] = {
        "plane",
        { 0.0f, 0.0f, 0.0f, 0.0f },
        []()
        {
            const FMeshData PlaneMesh = FMeshGenerator::CreatePlane(180.0f, 180.0f, 90.0f);
            return std::array<FMeshData, MAX_LOD_LEVELS>{ PlaneMesh, PlaneMesh, PlaneMesh, PlaneMesh };
        }
    };

    if (Config.bHighPoly)
    {
        MeshSpecs[1] = {
            "cube",
            { 0.0f, 0.004f, 0.012f, 0.012f },
            []()
            {
                const FMeshData BaseCube = FMeshGenerator::CreateCube(1.0f);
                return std::array<FMeshData, MAX_LOD_LEVELS>{
                    FMeshGenerator::CreateSubdividedCube(1.0f, 4),
                    FMeshGenerator::CreateSubdividedCube(1.0f, 2),
                    BaseCube,
                    BaseCube
                };
            }
        };
        MeshSpecs[2] = {
            "sphere",
            { 0.0f, 0.0045f, 0.016f, 0.055f },
            []()
            {
                return std::array<FMeshData, MAX_LOD_LEVELS>{
                    FMeshGenerator::CreateSphere(0.5f, 48, 32),
                    FMeshGenerator::CreateSphere(0.5f, 28, 18),
                    FMeshGenerator::CreateSphere(0.5f, 16, 10),
                    FMeshGenerator::CreateSphere(0.5f, 8, 6)
                };
            }
        };
        MeshSpecs[3] = {
            "torus",
            { 0.0f, 0.005f, 0.018f, 0.058f },
            []()
            {
                return std::array<FMeshData, MAX_LOD_LEVELS>{
                    FMeshGenerator::CreateTorus(0.45f, 0.17f, 48, 24),
                    FMeshGenerator::CreateTorus(0.45f, 0.17f, 32, 16),
                    FMeshGenerator::CreateTorus(0.45f, 0.17f, 18, 10),
                    FMeshGenerator::CreateTorus(0.45f, 0.17f, 10, 6)
                };
            }
        };
        MeshSpecs[4] = {
            "cylinder",
            { 0.0f, 0.004f, 0.015f, 0.045f },
            []()
            {
                return std::array<FMeshData, MAX_LOD_LEVELS>{
                    FMeshGenerator::CreateCylinder(0.4f, 1.0f, 48),
                    FMeshGenerator::CreateCylinder(0.4f, 1.0f, 24),
                    FMeshGenerator::CreateCylinder(0.4f, 1.0f, 12),
                    FMeshGenerator::CreateCylinder(0.4f, 1.0f, 8)
                };
            }
        };
        std::cout << "已启用高面数 4-Level Multi-LOD 模式 (--high-poly): 5 基础网格 x 4 LOD = 20 桶" << std::endl;
    }
    else
    {
        MeshSpecs[1] = {
            "cube",
            { 0.0f, 0.0f, 0.0f, 0.0f },
            []()
            {
                const FMeshData BaseCube = FMeshGenerator::CreateCube(1.0f);
                return std::array<FMeshData, MAX_LOD_LEVELS>{ BaseCube, BaseCube, BaseCube, BaseCube };
            }
        };
        MeshSpecs[2] = {
            "sphere",
            { 0.0f, 0.008f, 0.022f, 0.055f },
            []()
            {
                return std::array<FMeshData, MAX_LOD_LEVELS>{
                    FMeshGenerator::CreateSphere(0.5f, 28, 18),
                    FMeshGenerator::CreateSphere(0.5f, 18, 12),
                    FMeshGenerator::CreateSphere(0.5f, 12, 8),
                    FMeshGenerator::CreateSphere(0.5f, 8, 6)
                };
            }
        };
        MeshSpecs[3] = {
            "torus",
            { 0.0f, 0.009f, 0.024f, 0.058f },
            []()
            {
                return std::array<FMeshData, MAX_LOD_LEVELS>{
                    FMeshGenerator::CreateTorus(0.45f, 0.17f, 32, 18),
                    FMeshGenerator::CreateTorus(0.45f, 0.17f, 20, 12),
                    FMeshGenerator::CreateTorus(0.45f, 0.17f, 14, 8),
                    FMeshGenerator::CreateTorus(0.45f, 0.17f, 10, 6)
                };
            }
        };
        MeshSpecs[4] = {
            "cylinder",
            { 0.0f, 0.007f, 0.020f, 0.045f },
            []()
            {
                return std::array<FMeshData, MAX_LOD_LEVELS>{
                    FMeshGenerator::CreateCylinder(0.4f, 1.0f, 24),
                    FMeshGenerator::CreateCylinder(0.4f, 1.0f, 16),
                    FMeshGenerator::CreateCylinder(0.4f, 1.0f, 10),
                    FMeshGenerator::CreateCylinder(0.4f, 1.0f, 8)
                };
            }
        };
    }

    const auto AssetStartTime = std::chrono::high_resolution_clock::now();
    uint32_t LoadedCount = 0U;
    uint32_t BakedCount = 0U;
    std::array<FCmeshAsset, 5> LoadedAssets;
    std::array<uint32_t, 5> BaseMeshIds{};

    for (size_t i = 0; i < MeshSpecs.size(); ++i)
    {
        const FBaseMeshSpec& Spec = MeshSpecs[i];
        const std::filesystem::path AssetPath = CacheDir / (Spec.Name + ModeSuffix);
        FCmeshAsset& Asset = LoadedAssets[i];
        bool bLoadedFromCache = false;

        if (!Config.bRebakeAssets && std::filesystem::exists(AssetPath))
        {
            std::string LoadError;
            if (FBinaryMeshAsset::LoadFromFile(AssetPath, Config.bHighPoly, Asset, &LoadError))
            {
                Asset.Name = Spec.Name;
                bLoadedFromCache = true;
                ++LoadedCount;
            }
            else
            {
                std::cerr << "[AssetCache] 警告：缓存文件校验失败，将重新烘焙 " << AssetPath.string()
                          << " (" << LoadError << ")" << std::endl;
            }
        }

        if (!bLoadedFromCache)
        {
            const auto LodMeshes = Spec.Generator();
            Asset = FBinaryMeshAsset::BuildFromLods(Spec.Name, LodMeshes, Spec.Errors, Config.bHighPoly);
            FBinaryMeshAsset::SaveToFile(AssetPath, Asset);
            ++BakedCount;
        }

        BaseMeshIds[i] = GeometryPool.AddMeshPrebuilt(Asset);
    }

    const auto AssetEndTime = std::chrono::high_resolution_clock::now();
    const double AssetElapsedMs =
        std::chrono::duration<double, std::milli>(AssetEndTime - AssetStartTime).count();

    uint32_t VerifyPassedCount = 0U;
    uint32_t VerifyErrorCount = 0U;
    if (Config.bVerifyAssets)
    {
        for (size_t i = 0; i < MeshSpecs.size(); ++i)
        {
            std::string FailureMsg;
            const uint32_t TestGlobalVertOffset = static_cast<uint32_t>((i + 1U) * 1024U);
            if (FBinaryMeshAsset::VerifyRoundTrip(LoadedAssets[i], TestGlobalVertOffset, FailureMsg))
            {
                ++VerifyPassedCount;
            }
            else
            {
                ++VerifyErrorCount;
                std::cerr << "[VerifyAssets] FAIL (" << MeshSpecs[i].Name << "): " << FailureMsg << std::endl;
            }
        }
    }

    char CacheSummaryBuf[96];
    if (BakedCount == 0U)
    {
        std::cout << "[AssetCache] Loaded " << LoadedCount << " meshes from cache ("
                  << std::fixed << std::setprecision(2) << AssetElapsedMs << " ms, dir="
                  << CacheDir.string() << ")" << std::defaultfloat << std::endl;
        std::snprintf(CacheSummaryBuf, sizeof(CacheSummaryBuf), "Loaded %u/5 (%.2f ms)", LoadedCount, AssetElapsedMs);
    }
    else if (LoadedCount == 0U)
    {
        std::cout << "[AssetCache] Baked " << BakedCount << " meshes ("
                  << std::fixed << std::setprecision(2) << AssetElapsedMs << " ms, dir="
                  << CacheDir.string() << ")" << std::defaultfloat << std::endl;
        std::snprintf(CacheSummaryBuf, sizeof(CacheSummaryBuf), "Baked %u/5 (%.1f ms)", BakedCount, AssetElapsedMs);
    }
    else
    {
        std::cout << "[AssetCache] Loaded " << LoadedCount << ", Baked " << BakedCount << " meshes ("
                  << std::fixed << std::setprecision(2) << AssetElapsedMs << " ms, dir="
                  << CacheDir.string() << ")" << std::defaultfloat << std::endl;
        std::snprintf(CacheSummaryBuf, sizeof(CacheSummaryBuf), "Loaded %u / Baked %u (%.1f ms)", LoadedCount, BakedCount, AssetElapsedMs);
    }
    AssetCacheSummary = CacheSummaryBuf;

    if (Config.bVerifyAssets)
    {
        bAssetVerifyPassed = (VerifyErrorCount == 0U && VerifyPassedCount == MeshSpecs.size());
        if (bAssetVerifyPassed)
        {
            std::cout << "[VerifyAssets] PASS (" << VerifyPassedCount << "/" << MeshSpecs.size()
                      << " meshes, 0 errors)" << std::endl;
        }
        else
        {
            std::cerr << "[VerifyAssets] FAIL (" << VerifyPassedCount << "/" << MeshSpecs.size()
                      << " meshes passed, " << VerifyErrorCount << " errors)" << std::endl;
        }
    }

    FSceneMeshPalette MeshPalette{};
    MeshPalette.PlaneMeshId    = BaseMeshIds[0];
    MeshPalette.CubeMeshId     = BaseMeshIds[1];
    MeshPalette.SphereMeshId   = BaseMeshIds[2];
    MeshPalette.TorusMeshId    = BaseMeshIds[3];
    MeshPalette.CylinderMeshId = BaseMeshIds[4];

    GeometryPool.BuildGpuBuffers(*RHIDevice);

    // 6. 构建 10,000+ 实例高密度建筑庭院与巨型遮挡体城市并上传至 GPU-Driven 场景缓冲
    std::vector<FGpuInstanceData> Instances = FSceneBuilder::BuildHighDensityScene(
        GeometryPool,
        MeshPalette,
        MaterialPalette,
        Config.InstanceCount);

    GpuScene.BuildGpuBuffers(*RHIDevice, GeometryPool, std::move(Instances));

    // 6a. Stage 19: 基于 GeometryPool Mega-Buffer (零几何复制) 与全部实例构建 RTX 40 硬件光追 BLAS + TLAS
    const FRHIExtent2D InitExtent = RHIDevice->GetSwapchain()->GetExtent();
    RayTracingScene.Init(*RHIDevice, GeometryPool, GpuScene, DepthTexture.get(), InitExtent.Width, InitExtent.Height);
    if (ActiveShadowMode == EShadowMode::RayQuery && !RayTracingScene.IsReady())
    {
        std::cerr << "警告：当前 GPU 不支持硬件 RayQuery，阴影模式自动回退至 Hybrid (CSM+SDF)！" << std::endl;
        ActiveShadowMode = EShadowMode::Hybrid;
    }

    // 6b. 初始化 Global 3-Clipmap SDF 子系统（上传 32^3 局部 SDF 与分配 3 x 4 MB 嵌套 Clipmap + 512 KB Albedo 体积）
    GlobalSdfClipmap.Init(
        *RHIDevice,
        GeometryPool,
        GpuScene.GetInstanceCount(),
        RHIDevice->GetSwapchain()->GetFormat());

    // 6c. 初始化 Lumen 风格 3D Radiance Cache (16x8x16 = 2048 L1 SH 探针 GI)
    RadianceCache.Init(*RHIDevice);

    // 7. 初始化 GPU-Driven 3-Cascade CSM 阴影子系统（按 Multi-LOD 可见槽容量分配）
    CascadedShadowMap.Init(
        *RHIDevice,
        GpuScene.GetMeshCount(),
        GpuScene.GetInstanceCount(),
        GpuScene.GetVisibleIdCapacity());

    // 8. 创建每帧独立的 CPUToGPU FrameData BDA Buffer
    for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i)
    {
        FrameDataBuffers[i].Create(
            *RHIDevice,
            1,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::CPUToGPU);
        const std::string FrameBufName = "FrameDataBuffer_" + std::to_string(i);
        RHIDevice->SetResourceName(FrameDataBuffers[i].GetBuffer(), FrameBufName.c_str());
    }

    const char* PipelineModeName = "Indirect (Mesh-Batched)";
    if (ActivePipelineMode == ERenderPipelineMode::Hybrid)
    {
        PipelineModeName = "Hybrid (HW MeshShader + 64-Bit Atomic SW Compute)";
    }
    else if (ActivePipelineMode == ERenderPipelineMode::MeshShader)
    {
        PipelineModeName = "MeshShader (VK_EXT_mesh_shader)";
    }

    const char* ShadowModeName = "Hybrid (CSM+SDF)";
    if (ActiveShadowMode == EShadowMode::Csm)
    {
        ShadowModeName = "CSM";
    }
    else if (ActiveShadowMode == EShadowMode::Sdf)
    {
        ShadowModeName = "SDF";
    }
    else if (ActiveShadowMode == EShadowMode::RayQuery)
    {
        ShadowModeName = "RTX RayQuery (HW)";
    }

    std::cout << "GPU-Driven 高密度场景初始化完成: 实例数=" << GpuScene.GetInstanceCount()
              << ", 材质数=" << MaterialManager.GetMaterialCount()
              << ", 渲染管线=" << PipelineModeName
              << ", 渲染路径=" << (ActiveRenderPath == ERenderPath::VisBuffer ? "VisBuffer (64-Bit Deferred Material)" : "Forward (Bindless PBR)")
              << ", SW 阈值=" << SwRasterThresholdPx << " px"
              << ", 视锥剔除=" << (Config.bDisableFrustumCull ? "关闭" : "开启")
              << ", Two-Phase Hi-Z 遮挡剔除=" << (Config.bDisableOcclusionCull ? "关闭" : "开启")
              << ", 背面圆锥剔除=" << (Config.bDisableConeCull ? "关闭" : "开启")
              << ", 阴影=" << (bShadowsEnabled ? ShadowModeName : "关闭")
              << ", RadianceCache GI=" << (bGiEnabled ? "开启" : "关闭") << " (Int=" << GiIntensity << ")"
              << ", SVGF Denoiser=" << (bDenoiserEnabled ? "开启" : "关闭")
              << ", GPU Error-Metric LOD=" << (bLodEnabled ? "开启" : "关闭")
              << " (Threshold=" << LodPixelErrorThreshold << " px)"
              << ", Shadow Sub-Texel Cull=" << (bShadowSubTexelCullEnabled ? "开启" : "关闭")
              << ", 冻结视锥=" << (bCullFrozen ? "开启" : "关闭")
              << std::endl;
}

void FApplication::UpdateCameraInput(float InDeltaTime)
{
    const bool bHudCaptureMouse = bShowHud && DebugHud.WantsCaptureMouse();
    const bool bHudCaptureKeyboard = bShowHud && DebugHud.WantsCaptureKeyboard();

    float DeltaX = 0.0f;
    float DeltaY = 0.0f;
    AppWindow->ConsumeMouseDelta(DeltaX, DeltaY);

    constexpr float MouseSensitivity = 0.0045f;
    if (!bHudCaptureMouse && (DeltaX != 0.0f || DeltaY != 0.0f))
    {
        Camera.Rotate(DeltaX * MouseSensitivity, -DeltaY * MouseSensitivity);
    }

    // 交互式 H 键边沿触发切换 ImGui HUD 显隐
    const bool bKeyHDown = AppWindow->IsKeyDown(SDL_SCANCODE_H);
    if (!bHudCaptureKeyboard && bKeyHDown && !bPrevKeyHDown)
    {
        bShowHud = !bShowHud;
        std::cout << "Dear ImGui 实时调试 HUD 已" << (bShowHud ? "开启" : "隐藏") << " (按 H 切换)" << std::endl;
    }
    bPrevKeyHDown = bKeyHDown;

    if (bHudCaptureKeyboard)
    {
        return;
    }

    float MoveForward = 0.0f;
    float MoveRight = 0.0f;
    float MoveUp = 0.0f;

    if (AppWindow->IsKeyDown(SDL_SCANCODE_W)) MoveForward += 1.0f;
    if (AppWindow->IsKeyDown(SDL_SCANCODE_S)) MoveForward -= 1.0f;
    if (AppWindow->IsKeyDown(SDL_SCANCODE_D)) MoveRight += 1.0f;
    if (AppWindow->IsKeyDown(SDL_SCANCODE_A)) MoveRight -= 1.0f;
    if (AppWindow->IsKeyDown(SDL_SCANCODE_E)) MoveUp += 1.0f;
    if (AppWindow->IsKeyDown(SDL_SCANCODE_Q)) MoveUp -= 1.0f;

    if (MoveForward != 0.0f || MoveRight != 0.0f || MoveUp != 0.0f)
    {
        const float Speed = AppWindow->IsKeyDown(SDL_SCANCODE_LSHIFT) ? 24.0f : 10.0f;
        Camera.MoveLocal(MoveForward, MoveRight, MoveUp, Speed * InDeltaTime);
    }

    // 交互式 F 键边沿触发切换视锥剔除冻结
    const bool bFreezeKeyDown = AppWindow->IsKeyDown(SDL_SCANCODE_F);
    if (bFreezeKeyDown && !bPrevFreezeKeyDown)
    {
        bCullFrozen = !bCullFrozen;
        if (bCullFrozen)
        {
            Camera.ExtractFrustumPlanes(FrozenFrustumPlanes);
            bHasFrozenFrustum = true;
            std::cout << "视锥剔除已冻结 (按 F 解除冻结以恢复实时剔除)" << std::endl;
        }
        else
        {
            bHasFrozenFrustum = false;
            std::cout << "视锥剔除已解除冻结 (恢复实时相机视锥剔除)" << std::endl;
        }
    }
    bPrevFreezeKeyDown = bFreezeKeyDown;

    // 交互式 1 / 2 / 3 键切换调试可视化模式 (Shaded / Phase / HiZ)
    const bool bKey1Down = AppWindow->IsKeyDown(SDL_SCANCODE_1);
    if (bKey1Down && !bPrevKey1Down)
    {
        ActiveVizMode = EDebugVizMode::Shaded;
        std::cout << "可视化模式已切换: Shaded (Bindless PBR)" << std::endl;
    }
    bPrevKey1Down = bKey1Down;

    const bool bKey2Down = AppWindow->IsKeyDown(SDL_SCANCODE_2);
    if (bKey2Down && !bPrevKey2Down)
    {
        ActiveVizMode = EDebugVizMode::Phase;
        std::cout << "可视化模式已切换: Phase (Phase 1 vs Phase 2 新显露补绘对比)" << std::endl;
    }
    bPrevKey2Down = bKey2Down;

    const bool bKey3Down = AppWindow->IsKeyDown(SDL_SCANCODE_3);
    if (bKey3Down && !bPrevKey3Down)
    {
        ActiveVizMode = EDebugVizMode::HiZ;
        std::cout << "可视化模式已切换: Hi-Z (Reverse-Z 深度金字塔热力图, Mip=" << HiZDebugMipLevel << ")" << std::endl;
    }
    bPrevKey3Down = bKey3Down;

    const bool bKey4Down = AppWindow->IsKeyDown(SDL_SCANCODE_4);
    if (bKey4Down && !bPrevKey4Down)
    {
        ActiveVizMode = EDebugVizMode::Meshlets;
        if (ActivePipelineMode != ERenderPipelineMode::MeshShader && MeshletPbrPipeline)
        {
            ActivePipelineMode = ERenderPipelineMode::MeshShader;
            std::cout << "已自动切换至 MeshShader 管线以展示 Meshlet 聚类视图" << std::endl;
        }
        std::cout << "可视化模式已切换: Meshlets (Nanite 风格逐 Meshlet 聚类着色)" << std::endl;
    }
    bPrevKey4Down = bKey4Down;

    const bool bKey5Down = AppWindow->IsKeyDown(SDL_SCANCODE_5);
    if (bKey5Down && !bPrevKey5Down)
    {
        ActiveVizMode = EDebugVizMode::VisBuffer;
        if (ActiveRenderPath != ERenderPath::VisBuffer)
        {
            ActiveRenderPath = ERenderPath::VisBuffer;
            std::cout << "已自动切换至 VisBuffer 路径以展示 64-Bit 逐三角形 ID 视图" << std::endl;
        }
        std::cout << "可视化模式已切换: VisBuffer (64-Bit 逐三角形 ID 彩色调试)" << std::endl;
    }
    bPrevKey5Down = bKey5Down;

    const bool bKey6Down = AppWindow->IsKeyDown(SDL_SCANCODE_6);
    if (bKey6Down && !bPrevKey6Down)
    {
        ActiveVizMode = EDebugVizMode::Cascades;
        std::cout << "可视化模式已切换: Cascades (3-Cascade CSM 级联着色: 绿/琥珀/蓝)" << std::endl;
    }
    bPrevKey6Down = bKey6Down;

    const bool bKey7Down = AppWindow->IsKeyDown(SDL_SCANCODE_7);
    if (bKey7Down && !bPrevKey7Down)
    {
        ActiveVizMode = EDebugVizMode::Lod;
        std::cout << "可视化模式已切换: Error-Metric LOD (绿=LOD0 / 青=LOD1 / 琥珀=LOD2 / 珊瑚红=LOD3)" << std::endl;
    }
    bPrevKey7Down = bKey7Down;

    const bool bKey8Down = AppWindow->IsKeyDown(SDL_SCANCODE_8);
    if (bKey8Down && !bPrevKey8Down)
    {
        ActiveVizMode = EDebugVizMode::Hybrid;
        if (SwRasterizePipeline && HybridResolvePipeline && VisBufferWriteMeshletPipeline)
        {
            ActivePipelineMode = ERenderPipelineMode::Hybrid;
            ActiveRenderPath = ERenderPath::VisBuffer;
        }
        std::cout << "可视化模式已切换: Hybrid HW/SW (亮青=HW MeshShader / 鲜洋红=SW 软光栅)" << std::endl;
    }
    bPrevKey8Down = bKey8Down;

    const bool bKey9Down = AppWindow->IsKeyDown(SDL_SCANCODE_9);
    if (bKey9Down && !bPrevKey9Down)
    {
        ActiveVizMode = EDebugVizMode::Sdf;
        std::cout << "可视化模式已切换: Global SDF (3-Clipmap 全屏 Sphere Tracing)" << std::endl;
    }
    bPrevKey9Down = bKey9Down;

    const bool bKey0Down = AppWindow->IsKeyDown(SDL_SCANCODE_0);
    if (bKey0Down && !bPrevKey0Down)
    {
        ActiveVizMode = EDebugVizMode::Gi;
        std::cout << "可视化模式已切换: Indirect GI (3D Radiance Cache 间接漫反射辐照度)" << std::endl;
    }
    bPrevKey0Down = bKey0Down;

    // 交互式 L 键实时切换 3-Cascade CSM 动态阴影
    const bool bKeyLDown = AppWindow->IsKeyDown(SDL_SCANCODE_L);
    if (bKeyLDown && !bPrevKeyLDown)
    {
        bShadowsEnabled = !bShadowsEnabled;
        std::cout << "3-Cascade CSM 软阴影已实时切换: " << (bShadowsEnabled ? "开启" : "关闭") << std::endl;
    }
    bPrevKeyLDown = bKeyLDown;

    // 交互式 V 键实时切换 Forward vs 64-Bit Visibility Buffer 渲染路径
    const bool bKeyVDown = AppWindow->IsKeyDown(SDL_SCANCODE_V);
    if (bKeyVDown && !bPrevKeyVDown)
    {
        if (ActiveRenderPath == ERenderPath::Forward)
        {
            ActiveRenderPath = ERenderPath::VisBuffer;
            std::cout << "渲染路径已实时切换: VisBuffer (64-Bit Visibility Buffer + SampleGrad 延迟材质重建)" << std::endl;
        }
        else if (ActivePipelineMode != ERenderPipelineMode::Hybrid)
        {
            ActiveRenderPath = ERenderPath::Forward;
            if (ActiveVizMode == EDebugVizMode::VisBuffer ||
                ActiveVizMode == EDebugVizMode::Hybrid ||
                ActiveVizMode == EDebugVizMode::DenoiserRaw ||
                ActiveVizMode == EDebugVizMode::DenoiserClean ||
                ActiveVizMode == EDebugVizMode::DenoiserSplit ||
                ActiveVizMode == EDebugVizMode::RtAo)
            {
                ActiveVizMode = EDebugVizMode::Shaded;
            }
            std::cout << "渲染路径已实时切换: Forward (Bindless PBR 前向渲染)" << std::endl;
        }
        else
        {
            std::cout << "提示：Hybrid 混合光栅化管线强依赖 64-Bit VisBuffer 路径" << std::endl;
        }
    }
    bPrevKeyVDown = bKeyVDown;

    // 交互式 M 键实时循环切换 Indirect -> Hardware Mesh Shader -> Hybrid (HW+SW)
    const bool bKeyMDown = AppWindow->IsKeyDown(SDL_SCANCODE_M);
    if (bKeyMDown && !bPrevKeyMDown)
    {
        if (ActivePipelineMode == ERenderPipelineMode::Indirect)
        {
            if (MeshletPbrPipeline)
            {
                ActivePipelineMode = ERenderPipelineMode::MeshShader;
                std::cout << "渲染管线已实时切换: Hardware Mesh Shader (VK_EXT_mesh_shader)" << std::endl;
            }
            else
            {
                std::cout << "提示：当前设备不支持 VK_EXT_mesh_shader，无法切换至 Mesh Shader 管线" << std::endl;
            }
        }
        else if (ActivePipelineMode == ERenderPipelineMode::MeshShader)
        {
            if (SwRasterizePipeline && HybridResolvePipeline && VisBufferWriteMeshletPipeline && SwVisBuffer)
            {
                ActivePipelineMode = ERenderPipelineMode::Hybrid;
                ActiveRenderPath = ERenderPath::VisBuffer;
                std::cout << "渲染管线已实时切换: Hybrid (HW MeshShader + 64-Bit Atomic SW Compute)" << std::endl;
            }
            else
            {
                ActivePipelineMode = ERenderPipelineMode::Indirect;
                std::cout << "渲染管线已实时切换: Indirect (GPU-Driven Mesh-Batched)" << std::endl;
            }
        }
        else
        {
            ActivePipelineMode = ERenderPipelineMode::Indirect;
            std::cout << "渲染管线已实时切换: Indirect (GPU-Driven Mesh-Batched)" << std::endl;
        }
    }
    bPrevKeyMDown = bKeyMDown;

    // 交互式 [ / ] 键步进切换 Hi-Z 可视化 Mip 级别
    const uint32_t MaxHiZMip = (HiZPyramid.GetMipCount() > 0U) ? (HiZPyramid.GetMipCount() - 1U) : 0U;
    const bool bBracketLeftDown = AppWindow->IsKeyDown(SDL_SCANCODE_LEFTBRACKET);
    if (bBracketLeftDown && !bPrevBracketLeftDown)
    {
        if (HiZDebugMipLevel > 0U)
        {
            --HiZDebugMipLevel;
        }
        std::cout << "Hi-Z 可视化 Mip 级别: " << HiZDebugMipLevel << " / " << MaxHiZMip << std::endl;
    }
    bPrevBracketLeftDown = bBracketLeftDown;

    const bool bBracketRightDown = AppWindow->IsKeyDown(SDL_SCANCODE_RIGHTBRACKET);
    if (bBracketRightDown && !bPrevBracketRightDown)
    {
        if (HiZDebugMipLevel < MaxHiZMip)
        {
            ++HiZDebugMipLevel;
        }
        std::cout << "Hi-Z 可视化 Mip 级别: " << HiZDebugMipLevel << " / " << MaxHiZMip << std::endl;
    }
    bPrevBracketRightDown = bBracketRightDown;

    // 交互式 F12 键触发 RenderDoc 下一帧捕获
    const bool bF12Down = AppWindow->IsKeyDown(SDL_SCANCODE_F12);
    if (bF12Down && !bPrevF12Down)
    {
        RenderDoc.TriggerCapture();
    }
    bPrevF12Down = bF12Down;
}

void FApplication::ReleaseSceneResources()
{
    if (AppWindow)
    {
        AppWindow->SetEventCallback(nullptr);
    }
    DebugHud.Destroy();

    RayTracingScene.Release();
    HiZDebugPipeline.reset();
    PostProcess.Release();
    SpatioTemporalDenoiser.Release();
    SkyAtmosphere.Release();
    HybridResolvePipeline.reset();
    SwRasterizePipeline.reset();
    SwRasterClearPipeline.reset();
    VisBufferShadePipeline.reset();
    VisBufferWriteMeshletPipeline.reset();
    VisBufferWriteIndirectPipeline.reset();
    CullPhase2Pipeline.reset();
    CullPhase1Pipeline.reset();
    CompactPhase2Pipeline.reset();
    CompactPhase1Pipeline.reset();
    PrepareFramePipeline.reset();
    HiZBuildFusedPipeline.reset();
    HiZBuildPipeline.reset();
    MeshletPbrPipeline.reset();
    BindlessPbrPipeline.reset();
    HiZPyramid.Release();
    HdrColorTexture.reset();
    HdrColorTextureState = ERHIResourceState::Undefined;
    bHasHdrColorBindlessSlots = false;
    SwVisBuffer.reset();
    SwVisBufferState = ERHIResourceState::Undefined;
    bHasSwVisBufferBindlessSlot = false;
    SwVisBufferWidth = 0;
    SwVisBufferHeight = 0;
    VisBufferTexture.reset();
    VisBufferTextureState = ERHIResourceState::Undefined;
    bHasVisBufferBindlessSlot = false;
    DepthTexture.reset();
    DepthTextureState = ERHIResourceState::Undefined;
    for (auto& FrameBuffer : FrameDataBuffers)
    {
        FrameBuffer.Reset();
    }
    CascadedShadowMap.Release();
    RadianceCache.Release();
    GlobalSdfClipmap.Release();
    GpuScene.ReleaseGpuBuffers();
    MaterialManager.ReleaseGpuBuffer();
    GeometryPool.ReleaseGpuBuffers();
    SceneTextures.clear();
    AnisoSampler.reset();
}

int FApplication::Run()
{
    auto StartTime = std::chrono::high_resolution_clock::now();
    auto LastFrameTime = StartTime;
    uint32_t RenderedFrames = 0;
    uint32_t LastRenderedFrameSlot = 0;
    uint32_t LastCpuRefPassed = 0;
    bool bScreenshotCaptured = false;
    bool bResizeTestExecuted = false;
    bool bLastFrameRecordedShadows = false;

    const uint32_t DisocclusionSnapFrame = (Config.MaxFrames > 1U) ? (Config.MaxFrames - 1U) : 4U;

    // 稳态 GPU 时间戳统计累加器（MaxFrames >= 4 时跳过前 2 帧预热帧，仅统计帧 >= 2）
    const uint32_t MinSteadyFrame = (Config.MaxFrames >= 4U || Config.MaxFrames == 0U) ? 2U : 0U;
    std::array<int64_t, MAX_FRAMES_IN_FLIGHT> SlotFrameNumbers{};
    SlotFrameNumbers.fill(-1);
    std::array<bool, MAX_FRAMES_IN_FLIGHT> SlotRecordedShadows{};
    SlotRecordedShadows.fill(false);

    // 实时 HUD 遥测缓存（由每帧 Timeline Semaphore 完成后零停顿回读更新）
    std::vector<FGpuTimingResult> LastResolvedGpuTimings;
    FGpuCullStats LastLiveCullStats{};
    std::array<FShadowDrawStats, FCascadedShadowMap::CASCADE_COUNT> LastLiveShadowStats{};
    bool bHasLiveCullStats = false;
    bool bHasLiveShadowStats = false;
    float SmoothedCpuFrameMs = 16.67f;
    bool bHasSmoothedCpuFrame = false;

    uint32_t SteadyTimingFrameCount = 0U;
    std::vector<std::string> TimingScopeOrder;
    std::unordered_map<std::string, double> TimingScopeSumsMs;
    std::unordered_map<std::string, uint32_t> TimingScopeCounts;

    // Stage 15: 单独捕获冷帧 (Frame 0) 与稳态帧 GlobalSdf GPU 合成耗时
    double ColdGlobalSdfComposeMs = 0.0;
    double LastGlobalSdfComposeMs = 0.0;
    bool bHasGlobalSdfComposeTiming = false;
    double SteadyGlobalSdfSumMs = 0.0;
    uint32_t SteadyGlobalSdfFrames = 0U;

    // Stage 19: RenderGraph 统计与异步计算队列遥测
    FRGStats LastRenderGraphStats{};
    bool bPrintedRenderGraph = false;
    uint32_t AsyncComputeFrameCount = 0U;

    auto AccumulateGpuTimings = [&](int64_t InResolvedFrameNumber, const std::vector<FGpuTimingResult>& InTimings)
    {
        if (InResolvedFrameNumber < 0 || InTimings.empty())
        {
            return;
        }

        double FrameGlobalSdfMs = 0.0;
        bool bFrameRebuiltGlobalSdf = false;
        for (const FGpuTimingResult& Item : InTimings)
        {
            if (Item.Name == "GlobalSdf")
            {
                FrameGlobalSdfMs = Item.DurationMs;
                bFrameRebuiltGlobalSdf = true;
                LastGlobalSdfComposeMs = Item.DurationMs;
                if (!bHasGlobalSdfComposeTiming)
                {
                    ColdGlobalSdfComposeMs = Item.DurationMs;
                    bHasGlobalSdfComposeTiming = true;
                }
            }
        }

        if (static_cast<uint32_t>(InResolvedFrameNumber) < MinSteadyFrame)
        {
            return;
        }
        ++SteadyTimingFrameCount;
        SteadyGlobalSdfSumMs += bFrameRebuiltGlobalSdf ? FrameGlobalSdfMs : 0.0;
        ++SteadyGlobalSdfFrames;

        for (const FGpuTimingResult& Item : InTimings)
        {
            if (TimingScopeSumsMs.find(Item.Name) == TimingScopeSumsMs.end())
            {
                TimingScopeOrder.push_back(Item.Name);
                TimingScopeSumsMs[Item.Name] = 0.0;
                TimingScopeCounts[Item.Name] = 0U;
            }
            TimingScopeSumsMs[Item.Name] += Item.DurationMs;
            TimingScopeCounts[Item.Name] += 1U;
        }
    };

    while (!AppWindow->ShouldClose())
    {
        AppWindow->PollEvents();

        // 动态 Resize 压力测试：渲染完第 2 帧后主动将窗口、交换链、深度缓冲与 Hi-Z 调整至 960x540
        if (Config.bTestResize && !bResizeTestExecuted && RenderedFrames == 2U)
        {
            bResizeTestExecuted = true;
            constexpr uint32_t TargetWidth = 960U;
            constexpr uint32_t TargetHeight = 540U;
            AppWindow->SetSize(static_cast<int>(TargetWidth), static_cast<int>(TargetHeight));
            AppWindow->PollEvents();
            AppWindow->ResetFramebufferResized();

            RHIDevice->Resize(TargetWidth, TargetHeight);
            const FRHIExtent2D NewExtent = RHIDevice->GetSwapchain()->GetExtent();
            CreateOrResizeDepthTexture(NewExtent.Width, NewExtent.Height);
            CreateOrResizeVisBufferTexture(NewExtent.Width, NewExtent.Height);
            CreateOrResizeSwVisBuffer(NewExtent.Width, NewExtent.Height);
            CreateOrResizeHdrColorTexture(NewExtent.Width, NewExtent.Height);
            RayTracingScene.Resize(*RHIDevice, DepthTexture.get(), NewExtent.Width, NewExtent.Height);
            SpatioTemporalDenoiser.Resize(*RHIDevice, NewExtent.Width, NewExtent.Height);
            PostProcess.Resize(*RHIDevice, NewExtent.Width, NewExtent.Height);
            DebugHud.OnSwapchainResized(RHIDevice->GetSwapchain()->GetImageCount());

            std::cout << "[ResizeTest] 第 2 帧后动态调整分辨率完成: 目标="
                      << TargetWidth << "x" << TargetHeight
                      << ", 实际Swapchain=" << NewExtent.Width << "x" << NewExtent.Height
                      << ", HiZMips=" << HiZPyramid.GetMipCount()
                      << ", EvenMipSteps=" << HiZPyramid.GetEvenMipSteps()
                      << ", bHiZValid=" << (HiZPyramid.HasValidHistory() ? 1 : 0)
                      << std::endl;
        }

        if (AppWindow->IsFramebufferResized())
        {
            int NewWidth = 0;
            int NewHeight = 0;
            AppWindow->GetSize(NewWidth, NewHeight);
            if (NewWidth > 0 && NewHeight > 0)
            {
                const FRHIExtent2D CurExtent = RHIDevice->GetSwapchain()->GetExtent();
                if (static_cast<uint32_t>(NewWidth) != CurExtent.Width ||
                    static_cast<uint32_t>(NewHeight) != CurExtent.Height)
                {
                    RHIDevice->Resize(static_cast<uint32_t>(NewWidth), static_cast<uint32_t>(NewHeight));
                    const FRHIExtent2D ActualExtent = RHIDevice->GetSwapchain()->GetExtent();
                    CreateOrResizeDepthTexture(ActualExtent.Width, ActualExtent.Height);
                    CreateOrResizeVisBufferTexture(ActualExtent.Width, ActualExtent.Height);
                    CreateOrResizeSwVisBuffer(ActualExtent.Width, ActualExtent.Height);
                    CreateOrResizeHdrColorTexture(ActualExtent.Width, ActualExtent.Height);
                    RayTracingScene.Resize(*RHIDevice, DepthTexture.get(), ActualExtent.Width, ActualExtent.Height);
                    SpatioTemporalDenoiser.Resize(*RHIDevice, ActualExtent.Width, ActualExtent.Height);
                    PostProcess.Resize(*RHIDevice, ActualExtent.Width, ActualExtent.Height);
                    DebugHud.OnSwapchainResized(RHIDevice->GetSwapchain()->GetImageCount());
                }
            }
            AppWindow->ResetFramebufferResized();
        }

        if (AppWindow->ShouldClose())
        {
            break;
        }

        auto CurrentTime = std::chrono::high_resolution_clock::now();
        const float RawDeltaTimeSec = std::chrono::duration<float>(CurrentTime - LastFrameTime).count();
        const float DeltaTime = std::min(RawDeltaTimeSec, 0.1f);
        LastFrameTime = CurrentTime;
        const float InstantCpuFrameMs = std::max(RawDeltaTimeSec * 1000.0f, 0.001f);
        if (!bHasSmoothedCpuFrame)
        {
            SmoothedCpuFrameMs = InstantCpuFrameMs;
            bHasSmoothedCpuFrame = true;
        }
        else
        {
            SmoothedCpuFrameMs = SmoothedCpuFrameMs * 0.85f + InstantCpuFrameMs * 0.15f;
        }
        // 自动化定帧模式使用确定性时间，确保剔除/非剔除与双描述符模式渲染逐像素可比对
        const float ElapsedTime = (Config.MaxFrames > 0)
            ? (static_cast<float>(RenderedFrames) / 60.0f)
            : std::chrono::duration<float>(CurrentTime - StartTime).count();

        // 仅在交互模式下响应自由相机与快捷键输入，自动化定帧模式保持确定性视角
        if (Config.MaxFrames == 0)
        {
            UpdateCameraInput(DeltaTime);
        }

        // 若启用了 --renderdoc-capture 且已挂载 RenderDoc，则在最终帧包裹 StartFrameCapture / EndFrameCapture
        const bool bCaptureFrameWithRenderDoc =
            Config.bRenderDocCapture &&
            RenderDoc.IsAttached() &&
            ((Config.MaxFrames > 0U && (RenderedFrames + 1U) == Config.MaxFrames) ||
             (Config.MaxFrames == 0U && RenderedFrames == 2U));

        if (bCaptureFrameWithRenderDoc)
        {
            RenderDoc.StartFrameCapture();
        }

        FRHICommandList* CmdList = RHIDevice->BeginFrame();
        if (CmdList)
        {
            const uint32_t FrameSlot = RHIDevice->GetCurrentFrameIndex();
            if (SlotFrameNumbers[FrameSlot] >= 0)
            {
                // BeginFrame() 已在 Timeline Semaphore 等待完成后解析了本槽上一周期的时间戳结果（零停顿）
                LastResolvedGpuTimings = RHIDevice->GetLastFrameGpuTimings();
                AccumulateGpuTimings(SlotFrameNumbers[FrameSlot], LastResolvedGpuTimings);

                // 非阻塞回读上一周期同槽位 GPU 剔除统计与 CSM 阴影统计，驱动实时 HUD 遥测（零额外停顿）
                LastLiveCullStats = GpuScene.ReadbackCullStats(FrameSlot);
                bHasLiveCullStats = true;
                if (SlotRecordedShadows[FrameSlot])
                {
                    LastLiveShadowStats = CascadedShadowMap.ReadbackShadowStats(FrameSlot);
                    bHasLiveShadowStats = true;
                }
            }
            SlotFrameNumbers[FrameSlot] = static_cast<int64_t>(RenderedFrames);

            FRHISwapchain* Swapchain = RHIDevice->GetSwapchain();
            const FRHIExtent2D Extent = Swapchain->GetExtent();

            // 若交换链在 Acquire 期间因 OUT_OF_DATE 自动重建，确保深度缓冲、VisBuffer、Hi-Z 与 HUD 同步
            if (!DepthTexture ||
                DepthTexture->GetDesc().Width != Extent.Width ||
                DepthTexture->GetDesc().Height != Extent.Height)
            {
                CreateOrResizeDepthTexture(Extent.Width, Extent.Height);
                RayTracingScene.Resize(*RHIDevice, DepthTexture.get(), Extent.Width, Extent.Height);
                DebugHud.OnSwapchainResized(Swapchain->GetImageCount());
            }
            if (!VisBufferTexture ||
                VisBufferTexture->GetDesc().Width != Extent.Width ||
                VisBufferTexture->GetDesc().Height != Extent.Height)
            {
                CreateOrResizeVisBufferTexture(Extent.Width, Extent.Height);
            }
            if (RHIDevice->SupportsBufferInt64Atomics() &&
                (!SwVisBuffer || SwVisBufferWidth != Extent.Width || SwVisBufferHeight != Extent.Height))
            {
                CreateOrResizeSwVisBuffer(Extent.Width, Extent.Height);
            }
            if (!HdrColorTexture ||
                HdrColorTexture->GetDesc().Width != Extent.Width ||
                HdrColorTexture->GetDesc().Height != Extent.Height)
            {
                CreateOrResizeHdrColorTexture(Extent.Width, Extent.Height);
                SpatioTemporalDenoiser.Resize(*RHIDevice, Extent.Width, Extent.Height);
                PostProcess.Resize(*RHIDevice, Extent.Width, Extent.Height);
            }

            // 反遮挡压力测试：在最终帧瞬间从 occluder 切换至 overview
            if (Config.bTestDisocclusion && RenderedFrames == DisocclusionSnapFrame)
            {
                Camera.ApplyPreset("overview");
                std::cout << "[DisocclusionTest] 第 " << RenderedFrames
                          << " 帧相机已从 occluder 瞬间切换至 overview，由 Phase 2 实时补绘新显露物体" << std::endl;
            }

            // 构建 Dear ImGui 实时分析与控制面板（若交互修改状态，将在本帧渲染前即刻生效）
            if (bShowHud && DebugHud.IsInitialized())
            {
                auto* VulkanDevice = static_cast<FVulkanDevice*>(RHIDevice.get());
                const uint32_t MaxHiZMip = (HiZPyramid.GetMipCount() > 0U) ? (HiZPyramid.GetMipCount() - 1U) : 0U;

                FHudState HudState{};
                HudState.DeviceName = VulkanDevice->GetDeviceName();
                HudState.SwapchainFormatName = Swapchain->GetFormatName();
                HudState.SwapchainColorSpaceName = Swapchain->GetColorSpaceName();
                HudState.bHdr10Active = Swapchain->IsHdr10Active();
                HudState.bHdrMetadataActive = Swapchain->SupportsHdrMetadata();
                HudState.Width = Extent.Width;
                HudState.Height = Extent.Height;
                HudState.DescriptorMode = RHIDevice->GetDescriptorMode();
                HudState.ShaderLang = Config.ShaderLang;
                HudState.GplStats = RHIDevice->GetGplStats();
                HudState.bSupportsMeshShader = RHIDevice->SupportsMeshShader();
                HudState.bSupportsBufferInt64Atomics = RHIDevice->SupportsBufferInt64Atomics();
                HudState.bSupportsRayQuery = RHIDevice->SupportsRayQuery();
                HudState.bSupportsSer = RHIDevice->SupportsSer();
                HudState.bSupportsOmm = RHIDevice->SupportsOmm();
                HudState.SerHintName = RHIDevice->GetSerReorderingHintName();
                HudState.bAsyncComputeActive = Config.bEnableAsyncCompute && RHIDevice->HasDedicatedAsyncCompute();
                HudState.bRenderDocAttached = RenderDoc.IsAttached();

                HudState.CpuFrameTimeMs = SmoothedCpuFrameMs;
                HudState.Fps = (SmoothedCpuFrameMs > 1e-3f) ? (1000.0f / SmoothedCpuFrameMs) : 0.0f;
                HudState.FrameIndex = RenderedFrames;
                HudState.GpuTimings = LastResolvedGpuTimings;

                HudState.CullStats = LastLiveCullStats;
                HudState.ShadowStats = LastLiveShadowStats;
                HudState.bHasLiveStats = bHasLiveCullStats;
                HudState.bHasShadowStats = bHasLiveShadowStats;
                HudState.HiZMaxMip = MaxHiZMip;

                HudState.AssetCacheSummary = AssetCacheSummary;
                HudState.GlobalSdfMemoryMb = GlobalSdfClipmap.GetTotalMemoryMb();
                HudState.GlobalSdfRebuildCount = GlobalSdfClipmap.GetTotalRebuildCount();
                HudState.GlobalSdfLastComposeMs = LastGlobalSdfComposeMs;
                HudState.bHasGlobalSdfComposeTiming = bHasGlobalSdfComposeTiming;

                HudState.ShadowMode = static_cast<int>(ActiveShadowMode);
                HudState.bGiEnabled = bGiEnabled;
                HudState.GiIntensity = GiIntensity;
                HudState.bDenoiserEnabled = bDenoiserEnabled;
                HudState.RadianceCacheProbeKb = RadianceCache.GetProbeBufferMemoryKb();
                HudState.AlbedoVolumeKb = GlobalSdfClipmap.GetAlbedoVolumeMemoryKb();

                HudState.PipelineMode = static_cast<int>(ActivePipelineMode);
                HudState.RenderPath = static_cast<int>(ActiveRenderPath);
                HudState.VizMode = static_cast<int>(ActiveVizMode);
                HudState.HiZDebugMip = static_cast<int>(std::min(HiZDebugMipLevel, MaxHiZMip));
                HudState.SwRasterThresholdPx = SwRasterThresholdPx;
                HudState.bShadowsEnabled = bShadowsEnabled;
                HudState.bFrustumCullEnabled = bFrustumCullEnabled;
                HudState.bOcclusionCullEnabled = bOcclusionCullEnabled;
                HudState.bPostHiZSkipEnabled = bPostHiZSkipEnabled;
                HudState.bConeCullEnabled = bConeCullEnabled;
                HudState.bFreezeFrustum = bCullFrozen;
                HudState.bLodEnabled = bLodEnabled;
                HudState.LodErrorThresholdPx = LodPixelErrorThreshold;
                HudState.bShadowSubTexelCullEnabled = bShadowSubTexelCullEnabled;

                HudState.ToneMapper = static_cast<int>(ActiveToneMapper);
                HudState.ExposureEv = ExposureEv;
                HudState.SunElevationDeg = SunElevationDeg;
                HudState.SunAzimuthDeg = SunAzimuthDeg;
                HudState.bAtmosphereEnabled = bAtmosphereEnabled;
                HudState.bBloomEnabled = bBloomEnabled;
                HudState.BloomIntensity = BloomIntensity;

                DebugHud.BeginFrame(HudState);

                // 回写交互式 HUD 控制更改
                const bool bHybridReady =
                    (VisBufferWriteMeshletPipeline != nullptr) &&
                    (SwRasterClearPipeline != nullptr) &&
                    (SwRasterizePipeline != nullptr) &&
                    (HybridResolvePipeline != nullptr) &&
                    (SwVisBuffer != nullptr);
                const auto RequestedPipeline = static_cast<ERenderPipelineMode>(HudState.PipelineMode);
                if (RequestedPipeline == ERenderPipelineMode::Hybrid && bHybridReady)
                {
                    ActivePipelineMode = ERenderPipelineMode::Hybrid;
                    ActiveRenderPath = ERenderPath::VisBuffer;
                }
                else if (RequestedPipeline == ERenderPipelineMode::MeshShader && MeshletPbrPipeline != nullptr)
                {
                    ActivePipelineMode = ERenderPipelineMode::MeshShader;
                }
                else
                {
                    ActivePipelineMode = ERenderPipelineMode::Indirect;
                }

                SwRasterThresholdPx = std::clamp(HudState.SwRasterThresholdPx, 0.0f, 64.0f);

                const auto RequestedRenderPath = static_cast<ERenderPath>(HudState.RenderPath);
                const auto RequestedVizMode = static_cast<EDebugVizMode>(HudState.VizMode);
                if (RequestedVizMode != ActiveVizMode)
                {
                    ActiveVizMode = RequestedVizMode;
                    if (ActiveVizMode == EDebugVizMode::Hybrid && bHybridReady)
                    {
                        ActivePipelineMode = ERenderPipelineMode::Hybrid;
                        ActiveRenderPath = ERenderPath::VisBuffer;
                    }
                    else if (ActiveVizMode == EDebugVizMode::Meshlets &&
                             ActivePipelineMode == ERenderPipelineMode::Indirect &&
                             MeshletPbrPipeline != nullptr)
                    {
                        ActivePipelineMode = ERenderPipelineMode::MeshShader;
                    }
                    else if (ActiveVizMode == EDebugVizMode::VisBuffer ||
                             ActiveVizMode == EDebugVizMode::DenoiserRaw ||
                             ActiveVizMode == EDebugVizMode::DenoiserClean ||
                             ActiveVizMode == EDebugVizMode::DenoiserSplit ||
                             ActiveVizMode == EDebugVizMode::RtAo)
                    {
                        ActiveRenderPath = ERenderPath::VisBuffer;
                    }
                }
                else if (RequestedRenderPath != ActiveRenderPath && ActivePipelineMode != ERenderPipelineMode::Hybrid)
                {
                    ActiveRenderPath = RequestedRenderPath;
                    if (ActiveRenderPath == ERenderPath::Forward &&
                        (ActiveVizMode == EDebugVizMode::VisBuffer ||
                         ActiveVizMode == EDebugVizMode::Hybrid ||
                         ActiveVizMode == EDebugVizMode::DenoiserRaw ||
                         ActiveVizMode == EDebugVizMode::DenoiserClean ||
                         ActiveVizMode == EDebugVizMode::DenoiserSplit ||
                         ActiveVizMode == EDebugVizMode::RtAo))
                    {
                        ActiveVizMode = EDebugVizMode::Shaded;
                    }
                }

                HiZDebugMipLevel = static_cast<uint32_t>(std::clamp(HudState.HiZDebugMip, 0, static_cast<int>(MaxHiZMip)));
                bShadowsEnabled = HudState.bShadowsEnabled;
                bFrustumCullEnabled = HudState.bFrustumCullEnabled;
                if (HudState.bOcclusionCullEnabled != bOcclusionCullEnabled)
                {
                    bOcclusionCullEnabled = HudState.bOcclusionCullEnabled;
                    bHasPrevCamera = false;
                }
                bPostHiZSkipEnabled = HudState.bPostHiZSkipEnabled;
                bConeCullEnabled = HudState.bConeCullEnabled;
                bLodEnabled = HudState.bLodEnabled;
                LodPixelErrorThreshold = std::clamp(HudState.LodErrorThresholdPx, 0.1f, 20.0f);
                bShadowSubTexelCullEnabled = HudState.bShadowSubTexelCullEnabled;

                ActiveToneMapper = static_cast<EToneMapper>(std::clamp(HudState.ToneMapper, 0, 3));
                ExposureEv = std::clamp(HudState.ExposureEv, -6.0f, 6.0f);
                SunElevationDeg = std::clamp(HudState.SunElevationDeg, 1.0f, 88.0f);
                SunAzimuthDeg = HudState.SunAzimuthDeg;
                bAtmosphereEnabled = HudState.bAtmosphereEnabled;
                bBloomEnabled = HudState.bBloomEnabled;
                BloomIntensity = std::clamp(HudState.BloomIntensity, 0.0f, 0.5f);

                ActiveShadowMode = static_cast<EShadowMode>(
                    std::clamp(HudState.ShadowMode, 0, RayTracingScene.IsReady() ? 3 : 2));
                bGiEnabled = HudState.bGiEnabled;
                GiIntensity = std::clamp(HudState.GiIntensity, 0.0f, 3.0f);
                bDenoiserEnabled = HudState.bDenoiserEnabled;

                if (HudState.bFreezeFrustum != bCullFrozen)
                {
                    bCullFrozen = HudState.bFreezeFrustum;
                    if (bCullFrozen)
                    {
                        Camera.ExtractFrustumPlanes(FrozenFrustumPlanes);
                        bHasFrozenFrustum = true;
                    }
                    else
                    {
                        bHasFrozenFrustum = false;
                    }
                }

                if (!HudState.RequestedCameraPreset.empty())
                {
                    Camera.ApplyPreset(HudState.RequestedCameraPreset);
                }
                if (HudState.bRequestRenderDocCapture)
                {
                    RenderDoc.TriggerCapture();
                }
            }

            const bool bOcclusionEnabled = bOcclusionCullEnabled;

            Camera.SetAspect(static_cast<float>(Extent.Width) / static_cast<float>(std::max(Extent.Height, 1U)));

            const uint32_t InstanceCount = GpuScene.GetInstanceCount();
            const uint32_t MeshCount = GpuScene.GetMeshCount();

            uint32_t CullFlags = 0U;
            if (bFrustumCullEnabled)
            {
                CullFlags |= CULL_FLAG_ENABLE_FRUSTUM;
            }
            if (bOcclusionEnabled)
            {
                CullFlags |= CULL_FLAG_ENABLE_OCCLUSION;
            }

            // 计算当前相机视锥平面（若冻结则沿用冻结平面）
            std::array<glm::vec4, 6> ActiveFrustumPlanes{};
            if (bCullFrozen)
            {
                if (!bHasFrozenFrustum)
                {
                    Camera.ExtractFrustumPlanes(FrozenFrustumPlanes);
                    bHasFrozenFrustum = true;
                }
                ActiveFrustumPlanes = FrozenFrustumPlanes;
            }
            else
            {
                Camera.ExtractFrustumPlanes(ActiveFrustumPlanes);
            }

            const glm::mat4 ViewMat = Camera.GetViewMatrix();
            const glm::mat4 ProjMat = Camera.GetProjMatrix();
            const glm::mat4 ViewProjMat = ProjMat * ViewMat;
            const glm::mat4 InvViewProjMat = glm::inverse(ViewProjMat);
            const glm::vec3 CurCameraPos = Camera.GetPosition();

            if (!bHasPrevCamera)
            {
                PrevViewMatrix = ViewMat;
                PrevProjMatrix = ProjMat;
                PrevViewProjMatrix = ViewProjMat;
                PrevCameraPos = CurCameraPos;
                bHasPrevCamera = true;
            }

            const bool bHiZValidForPhase1 = bOcclusionEnabled && HiZPyramid.HasValidHistory();
            const glm::vec3 SunDir = FSkyAtmosphere::ComputeSunDirection(SunElevationDeg, SunAzimuthDeg);

            // 保护低太阳仰角下的 CSM 正交投影稳定性：阴影方向仰角钳位至 >= 4.0°，天空圆盘保持真实仰角
            glm::vec3 ShadowSunDir = SunDir;
            const float MinShadowSinEl = std::sin(glm::radians(4.0f));
            if (ShadowSunDir.y < MinShadowSinEl)
            {
                glm::vec2 Horiz(ShadowSunDir.x, ShadowSunDir.z);
                const float HorizLen = glm::length(Horiz);
                const float TargetHoriz = std::sqrt(std::max(1.0f - MinShadowSinEl * MinShadowSinEl, 0.0f));
                Horiz = (HorizLen > 1e-5f) ? ((Horiz / HorizLen) * TargetHoriz) : glm::vec2(TargetHoriz, 0.0f);
                ShadowSunDir = glm::normalize(glm::vec3(Horiz.x, MinShadowSinEl, Horiz.y));
            }

            // 计算 3-Cascade CSM 光空间正交投影与 6 平面视锥并更新当前帧槽 FGpuShadowData BDA 缓冲
            constexpr float ShadowSubTexelMin = 2.0f;
            CascadedShadowMap.UpdateFrameData(
                FrameSlot,
                Camera,
                ShadowSunDir,
                bShadowsEnabled,
                ActiveVizMode == EDebugVizMode::Cascades,
                bLodEnabled,
                bShadowSubTexelCullEnabled,
                ShadowSubTexelMin);

            // 物理计算随太阳仰角变化的光照、天空与地面反弹色彩，并更新 SkyAtmosphere GPU 参数缓冲
            glm::vec3 SunColor(1.0f, 0.95f, 0.86f);
            float SunIntensity = 3.5f;
            glm::vec3 SkyAmbientColor(0.32f, 0.54f, 0.90f);
            glm::vec3 GroundAmbientColor(0.14f, 0.12f, 0.11f);
            if (bAtmosphereEnabled)
            {
                SkyAtmosphere.ComputeSunAndSkyColors(
                    SunDir,
                    SunColor,
                    SunIntensity,
                    SkyAmbientColor,
                    GroundAmbientColor);
            }

            SkyAtmosphere.UpdateFrameData(
                FrameSlot,
                Camera,
                SunDir,
                Extent.Width,
                Extent.Height,
                static_cast<uint32_t>(ActiveVizMode),
                HiZPyramid.GetDepthSampledSlot(),
                HdrColorUavSlot);

            GlobalSdfClipmap.UpdateFrameData(
                FrameSlot,
                Camera,
                SunDir,
                Swapchain->GetFormat(),
                Swapchain->IsHdr10Active());

            const float GroundFallbackLuma =
                (GroundAmbientColor.r + GroundAmbientColor.g + GroundAmbientColor.b) * (1.0f / 3.0f);
            RadianceCache.UpdateFrameData(
                FrameSlot,
                RenderedFrames,
                Camera,
                SunDir,
                SunColor,
                SunIntensity,
                SkyAmbientColor,
                GroundFallbackLuma,
                GiIntensity,
                bGiEnabled,
                bAtmosphereEnabled,
                GlobalSdfClipmap.GetGlobalSdfDataPtr(FrameSlot),
                SkyAtmosphere.GetSkyDataPtr(FrameSlot),
                GlobalSdfClipmap.GetAlbedoVolumeBindlessId());

            const bool bUseRtRayQuery =
                RayTracingScene.IsReady() &&
                (ActiveVizMode != EDebugVizMode::HiZ) &&
                (ActiveVizMode != EDebugVizMode::Sdf) &&
                ((bShadowsEnabled && ActiveShadowMode == EShadowMode::RayQuery) ||
                 (ActiveVizMode == EDebugVizMode::RtAo));

            if (bUseRtRayQuery)
            {
                // --viz shadows 模式下禁用太阳圆盘抖动以展示 100% 锐利硬件光追阴影
                const bool bSoftRtShadow = (ActiveVizMode != EDebugVizMode::Shadows);
                RayTracingScene.UpdateFrameData(FrameSlot, Camera, SunDir, bSoftRtShadow);
            }

            // 更新当前 Frame-in-Flight 槽位的 FrameData BDA Buffer
            FGpuFrameData FrameData{};
            FrameData.ViewMatrix = ViewMat;
            FrameData.ProjMatrix = ProjMat;
            FrameData.ViewProjMatrix = ViewProjMat;
            FrameData.PrevViewProjMatrix = PrevViewProjMatrix;
            FrameData.PrevViewMatrix = PrevViewMatrix;
            FrameData.PrevProjMatrix = PrevProjMatrix;
            FrameData.CameraPosTime = glm::vec4(Camera.GetPosition(), ElapsedTime);
            FrameData.SunDirIntensity = glm::vec4(SunDir, SunIntensity);
            FrameData.SunColorAmbient = glm::vec4(SunColor, 0.58f);
            FrameData.SkyColor = glm::vec4(SkyAmbientColor, 1.0f);
            FrameData.GroundColor = glm::vec4(GroundAmbientColor, 1.0f);
            FrameData.CameraNearFarHiZ = glm::vec4(
                Camera.GetNearZ(),
                Camera.GetFarZ(),
                static_cast<float>(HiZPyramid.GetWidth()),
                static_cast<float>(HiZPyramid.GetHeight()));
            FrameData.FrustumPlanes = ActiveFrustumPlanes;
            FrameData.InstanceCount = InstanceCount;
            FrameData.CullFlags = CullFlags;
            FrameData.VizMode = static_cast<uint32_t>(ActiveVizMode);
            FrameData.FrameIndex = RenderedFrames;
            FrameData.HiZMipCount = HiZPyramid.GetMipCount();
            FrameData.bHiZValid = bHiZValidForPhase1 ? 1U : 0U;
            FrameData.RtShadowAoTexId = bUseRtRayQuery ? RayTracingScene.GetRtShadowAoBindlessSlot() : 0U;
            FrameData.RtFlags = bUseRtRayQuery ? 1U : 0U;
            FrameData.ShadowDataAddr = CascadedShadowMap.GetShadowDataPtr(FrameSlot);
            FrameData.LodParams = glm::vec4(
                LodPixelErrorThreshold,
                bLodEnabled ? 1.0f : 0.0f,
                ShadowSubTexelMin,
                bShadowSubTexelCullEnabled ? 1.0f : 0.0f);
            FrameData.SkyDataAddr = SkyAtmosphere.GetSkyDataPtr(FrameSlot);
            FrameData.SkyFlags = bAtmosphereEnabled ? SKY_FLAG_ENABLE_ATMOSPHERE : 0U;
            FrameData.RadianceCacheAddr = RadianceCache.GetRadianceCacheDataPtr(FrameSlot);
            FrameData.ShadowMode = static_cast<uint32_t>(ActiveShadowMode);
            FrameData.GiFlags = bGiEnabled ? GI_FLAG_ENABLE_GI : 0U;
            FrameDataBuffers[FrameSlot].Update(FrameData);

            // 更新 SVGF 时空降噪子系统本帧 BDA 参数（须在覆盖 PrevViewProjMatrix / PrevCameraPos 前调用）
            SpatioTemporalDenoiser.UpdateFrameData(
                FrameSlot,
                InvViewProjMat,
                PrevViewProjMatrix,
                CurCameraPos,
                PrevCameraPos,
                Camera.GetNearZ(),
                Camera.GetFarZ(),
                static_cast<uint32_t>(ActiveVizMode),
                bDenoiserEnabled,
                HiZPyramid.GetDepthSampledSlot(),
                HdrColorUavSlot);

            // 保存本帧相机矩阵与位置供下一帧 Phase 1 重投影及 SVGF 运动向量使用
            PrevViewMatrix = ViewMat;
            PrevProjMatrix = ProjMat;
            PrevViewProjMatrix = ViewProjMat;
            PrevCameraPos = CurCameraPos;

            FRHIBuffer* Phase1MeshCmdBuf = GpuScene.GetPhase1MeshCmdBuffer(FrameSlot);
            FRHIBuffer* Phase2MeshCmdBuf = GpuScene.GetPhase2MeshCmdBuffer(FrameSlot);
            FRHIBuffer* Phase1CompactCmdBuf = GpuScene.GetPhase1CompactCmdBuffer(FrameSlot);
            FRHIBuffer* Phase2CompactCmdBuf = GpuScene.GetPhase2CompactCmdBuffer(FrameSlot);
            FRHIBuffer* Phase1TaskWorkBuf = GpuScene.GetPhase1TaskWorkBuffer(FrameSlot);
            FRHIBuffer* Phase2TaskWorkBuf = GpuScene.GetPhase2TaskWorkBuffer(FrameSlot);
            FRHIBuffer* Phase1TaskCmdBuf = GpuScene.GetPhase1TaskCmdBuffer(FrameSlot);
            FRHIBuffer* Phase2TaskCmdBuf = GpuScene.GetPhase2TaskCmdBuffer(FrameSlot);
            FRHIBuffer* Phase1SwWorkBuf = GpuScene.GetPhase1SwWorkBuffer(FrameSlot);
            FRHIBuffer* Phase2SwWorkBuf = GpuScene.GetPhase2SwWorkBuffer(FrameSlot);
            FRHIBuffer* Phase1SwCmdBuf = GpuScene.GetPhase1SwCmdBuffer(FrameSlot);
            FRHIBuffer* Phase2SwCmdBuf = GpuScene.GetPhase2SwCmdBuffer(FrameSlot);
            FRHIBuffer* PostHiZDispatchBuf = GpuScene.GetPostHiZDispatchBuffer(FrameSlot);
            FRHIBuffer* Phase1VisibleBuf = GpuScene.GetPhase1VisibleIdBuffer(FrameSlot);
            FRHIBuffer* Phase2VisibleBuf = GpuScene.GetPhase2VisibleIdBuffer(FrameSlot);
            FRHIBuffer* VisibilityStateBuf = GpuScene.GetVisibilityStateBuffer(FrameSlot);
            FRHIBuffer* CullStatsBuf = GpuScene.GetCullStatsBuffer(FrameSlot);
            FRHIBuffer* CullStatsReadbackBuf = GpuScene.GetCullStatsReadbackBuffer(FrameSlot);
            ERHIResourceState CullStatsState = ERHIResourceState::UnorderedAccess;

            const bool bUseHybrid =
                (ActivePipelineMode == ERenderPipelineMode::Hybrid) &&
                (VisBufferWriteMeshletPipeline != nullptr) &&
                (SwRasterClearPipeline != nullptr) &&
                (SwRasterizePipeline != nullptr) &&
                (HybridResolvePipeline != nullptr) &&
                (SwVisBuffer != nullptr) &&
                (VisBufferTexture != nullptr) &&
                (VisBufferShadePipeline != nullptr);
            const bool bUseMeshShader =
                bUseHybrid ||
                ((ActivePipelineMode == ERenderPipelineMode::MeshShader) && (MeshletPbrPipeline != nullptr));
            const bool bUseVisBuffer =
                bUseHybrid ||
                ((ActiveRenderPath == ERenderPath::VisBuffer) &&
                 (VisBufferTexture != nullptr) &&
                 (VisBufferShadePipeline != nullptr) &&
                 (bUseMeshShader ? (VisBufferWriteMeshletPipeline != nullptr) : (VisBufferWriteIndirectPipeline != nullptr)));

            const uint32_t DispatchGroupCountX = (InstanceCount + 63U) / 64U;
            const uint32_t MeshGroupCountX = (std::max(MeshCount, 1U) + 63U) / 64U;

            uint32_t Phase1MeshletCullFlags = 0U;
            if (bFrustumCullEnabled)
            {
                Phase1MeshletCullFlags |= MESHLET_CULL_FLAG_FRUSTUM;
            }
            if (bConeCullEnabled)
            {
                Phase1MeshletCullFlags |= MESHLET_CULL_FLAG_CONE;
            }
            const uint32_t Phase2MeshletCullFlags = Phase1MeshletCullFlags | MESHLET_CULL_FLAG_HIZ;

            FRHIViewport Viewport{};
            Viewport.X = 0.0f;
            Viewport.Y = 0.0f;
            Viewport.Width = static_cast<float>(Extent.Width);
            Viewport.Height = static_cast<float>(Extent.Height);
            Viewport.MinDepth = 0.0f;
            Viewport.MaxDepth = 1.0f;

            FRHIScissor Scissor{};
            Scissor.X = 0;
            Scissor.Y = 0;
            Scissor.Width = Extent.Width;
            Scissor.Height = Extent.Height;

            // =================================================================
            // 0. Global 3-Clipmap SDF 增量脏更新 + Sky LUT 更新 + 3D Radiance Cache GI + CSM 阴影 Pass
            //    (--async-compute 开启且稳态时，将 SkyViewLUT + AerialLUT + RadianceCache 卸载至
            //     Compute Queue Family 2 与 Graphics Batch 1 的 ShadowCSM + Phase1/2 几何前端硬件并行!)
            // =================================================================
            const bool bNeedSkyAndGi =
                (ActiveVizMode != EDebugVizMode::HiZ) &&
                (ActiveVizMode != EDebugVizMode::Sdf);
            const bool bRecordShadowCsm =
                bShadowsEnabled &&
                (ActiveShadowMode != EShadowMode::Sdf) &&
                !(ActiveShadowMode == EShadowMode::RayQuery && RayTracingScene.IsReady());
            const bool bRunAsyncComputeThisFrame =
                Config.bEnableAsyncCompute &&
                RHIDevice->HasDedicatedAsyncCompute() &&
                bNeedSkyAndGi &&
                bUseVisBuffer &&
                (bAtmosphereEnabled || bGiEnabled) &&
                !GlobalSdfClipmap.HasPendingRebuild() &&
                !SkyAtmosphere.AreStaticLutsDirty();

            if (bRunAsyncComputeThisFrame)
            {
                if (FRHICommandList* AsyncCmd = RHIDevice->BeginAsyncCompute())
                {
                    if (bAtmosphereEnabled)
                    {
                        SkyAtmosphere.RecordLutUpdatePass(AsyncCmd, FrameSlot);
                    }
                    if (bGiEnabled)
                    {
                        RadianceCache.RecordUpdatePass(AsyncCmd, FrameSlot);
                    }
                    RHIDevice->SubmitAsyncCompute();
                    ++AsyncComputeFrameCount;
                }
            }

            CmdList->BeginGpuTimestamp("FrameTotal");
            GlobalSdfClipmap.RecordUpdatePass(
                CmdList,
                FrameSlot,
                GpuScene,
                MaterialManager.GetMaterialBufferPtr());
            if (!bRunAsyncComputeThisFrame)
            {
                if (bNeedSkyAndGi && bAtmosphereEnabled)
                {
                    SkyAtmosphere.RecordLutUpdatePass(CmdList, FrameSlot);
                }
                if (bNeedSkyAndGi && bGiEnabled)
                {
                    RadianceCache.RecordUpdatePass(CmdList, FrameSlot);
                }
            }
            if (bRecordShadowCsm)
            {
                CascadedShadowMap.RecordShadowPass(CmdList, FrameSlot, GeometryPool, GpuScene);
            }

            // =================================================================
            // 1. PrepareFrame + Phase 1 Cull + 合批压缩 / Task Work 生成
            // =================================================================
            CmdList->BeginGpuTimestamp("Phase1Cull");
            CmdList->BeginDebugLabel("TwoPhaseCullPhase1Pass");

            // 1a. GPU 端重置 CullStatsBuf 并初始化 Phase 1 / Phase 2 间接命令缓冲
            CmdList->BindPipeline(PrepareFramePipeline.get());
            CmdList->BindBindlessResources(PrepareFramePipeline.get());

            FMeshBatchHelperPushConstants PreparePC{};
            PreparePC.MeshInfoBufferAddr = GpuScene.GetMeshInfoBufferPtr();
            PreparePC.Phase1MeshCmdAddr = bUseMeshShader
                ? TGpuPtr<FDrawIndexedIndirectCommand>{}
                : GpuScene.GetPhase1MeshCmdBufferPtr(FrameSlot);
            PreparePC.Phase2MeshCmdAddr = (!bUseMeshShader && bOcclusionEnabled)
                ? GpuScene.GetPhase2MeshCmdBufferPtr(FrameSlot)
                : TGpuPtr<FDrawIndexedIndirectCommand>{};
            PreparePC.Phase1TaskCmdAddr = bUseMeshShader
                ? GpuScene.GetPhase1TaskCmdBufferPtr(FrameSlot)
                : TGpuPtr<FDrawMeshTasksIndirectCommand>{};
            PreparePC.Phase2TaskCmdAddr = (bUseMeshShader && bOcclusionEnabled)
                ? GpuScene.GetPhase2TaskCmdBufferPtr(FrameSlot)
                : TGpuPtr<FDrawMeshTasksIndirectCommand>{};
            PreparePC.Phase1SwCmdAddr = bUseHybrid
                ? GpuScene.GetPhase1SwCmdBufferPtr(FrameSlot)
                : TGpuPtr<FDispatchIndirectCommand>{};
            PreparePC.Phase2SwCmdAddr = (bUseHybrid && bOcclusionEnabled)
                ? GpuScene.GetPhase2SwCmdBufferPtr(FrameSlot)
                : TGpuPtr<FDispatchIndirectCommand>{};
            PreparePC.StatsBufferBindlessId = GpuScene.GetCullStatsBindlessId(FrameSlot);
            PreparePC.MeshCount = bUseMeshShader ? 0U : MeshCount;
            PreparePC.InstanceCount = InstanceCount;

            CmdList->PushConstants(0, sizeof(FMeshBatchHelperPushConstants), &PreparePC);
            CmdList->Dispatch(bUseMeshShader ? 1U : MeshGroupCountX, 1U, 1U);

            if (bUseMeshShader)
            {
                std::vector<FRHIBufferBarrier> PrepareBarriers =
                {
                    { CullStatsBuf,     ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess },
                    { Phase1TaskCmdBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess }
                };
                if (bOcclusionEnabled)
                {
                    PrepareBarriers.push_back({ Phase2TaskCmdBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess });
                }
                if (bUseHybrid)
                {
                    PrepareBarriers.push_back({ Phase1SwCmdBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::TaskShaderUnorderedAccess });
                    if (bOcclusionEnabled)
                    {
                        PrepareBarriers.push_back({ Phase2SwCmdBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::TaskShaderUnorderedAccess });
                    }
                }
                CmdList->BufferBarrier(PrepareBarriers);
            }
            else if (bOcclusionEnabled)
            {
                CmdList->BufferBarrier({
                    { CullStatsBuf,     ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess },
                    { Phase1MeshCmdBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess },
                    { Phase2MeshCmdBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess }
                });
            }
            else
            {
                CmdList->BufferBarrier({
                    { CullStatsBuf,     ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess },
                    { Phase1MeshCmdBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess }
                });
            }
            CullStatsState = ERHIResourceState::UnorderedAccess;

            // 1b. Phase 1 Cull: 当前帧视锥剔除 + 上一帧 Hi-Z 重投影 + 合批或 Task Work 发射
            CmdList->BindPipeline(CullPhase1Pipeline.get());
            CmdList->BindBindlessResources(CullPhase1Pipeline.get());

            FTwoPhaseCullPushConstants Phase1CullPC{};
            Phase1CullPC.FrameDataAddr = FrameDataBuffers[FrameSlot].GetGpuPtr();
            Phase1CullPC.InstanceBufferAddr = GpuScene.GetInstanceBufferPtr();
            Phase1CullPC.MeshInfoBufferAddr = GpuScene.GetMeshInfoBufferPtr();
            Phase1CullPC.VisibleIdBufferAddr = GpuScene.GetPhase1VisibleIdBufferPtr(FrameSlot);
            Phase1CullPC.VisibilityStateBufferAddr = GpuScene.GetVisibilityStateBufferPtr(FrameSlot);
            Phase1CullPC.MeshCmdBufBindlessId = GpuScene.GetPhase1MeshCmdBindlessId(FrameSlot);
            Phase1CullPC.StatsBufferBindlessId = GpuScene.GetCullStatsBindlessId(FrameSlot);
            Phase1CullPC.HiZTexBindlessId = HiZPyramid.GetFullChainSampledSlot();
            Phase1CullPC.HiZSamplerBindlessId = HiZPyramid.GetHiZMinSamplerSlot();
            Phase1CullPC.InstanceCount = InstanceCount;
            Phase1CullPC.CullFlags = CullFlags;
            Phase1CullPC.TaskWorkBufferAddr = GpuScene.GetPhase1TaskWorkBufferPtr(FrameSlot);
            Phase1CullPC.TaskCmdBufBindlessId = GpuScene.GetPhase1TaskCmdBindlessId(FrameSlot);
            Phase1CullPC.bEmitTaskWork = bUseMeshShader ? 1U : 0U;

            CmdList->PushConstants(0, sizeof(FTwoPhaseCullPushConstants), &Phase1CullPC);
            CmdList->Dispatch(DispatchGroupCountX, 1U, 1U);

            if (bUseMeshShader)
            {
                if (bOcclusionEnabled)
                {
                    CmdList->BufferBarrier({
                        { Phase1TaskCmdBuf,   ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectArgument },
                        { Phase1TaskWorkBuf,  ERHIResourceState::UnorderedAccess, ERHIResourceState::ShaderResource },
                        { CullStatsBuf,       ERHIResourceState::UnorderedAccess, ERHIResourceState::TaskShaderUnorderedAccess },
                        { VisibilityStateBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::ComputeShaderResource }
                    });
                }
                else
                {
                    CmdList->BufferBarrier({
                        { Phase1TaskCmdBuf,  ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectArgument },
                        { Phase1TaskWorkBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::ShaderResource },
                        { CullStatsBuf,      ERHIResourceState::UnorderedAccess, ERHIResourceState::TaskShaderUnorderedAccess }
                    });
                }
                CullStatsState = ERHIResourceState::TaskShaderUnorderedAccess;
            }
            else
            {
                if (bOcclusionEnabled)
                {
                    CmdList->BufferBarrier({
                        { Phase1MeshCmdBuf,   ERHIResourceState::UnorderedAccess, ERHIResourceState::ComputeShaderResource },
                        { CullStatsBuf,       ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess },
                        { Phase1VisibleBuf,   ERHIResourceState::UnorderedAccess, ERHIResourceState::ShaderResource },
                        { VisibilityStateBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::ComputeShaderResource }
                    });
                }
                else
                {
                    CmdList->BufferBarrier({
                        { Phase1MeshCmdBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::ComputeShaderResource },
                        { CullStatsBuf,     ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess },
                        { Phase1VisibleBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::ShaderResource }
                    });
                }

                // 1c. CompactPhase1: 剔除空网格并输出紧凑的多实例间接绘制命令 (<= MeshCount 条)
                CmdList->BindPipeline(CompactPhase1Pipeline.get());
                CmdList->BindBindlessResources(CompactPhase1Pipeline.get());

                FMeshBatchHelperPushConstants CompactP1PC{};
                CompactP1PC.Phase1MeshCmdAddr = GpuScene.GetPhase1MeshCmdBufferPtr(FrameSlot);
                CompactP1PC.CompactCmdDstAddr = GpuScene.GetPhase1CompactCmdBufferPtr(FrameSlot);
                CompactP1PC.StatsBufferBindlessId = GpuScene.GetCullStatsBindlessId(FrameSlot);
                CompactP1PC.MeshCount = MeshCount;

                CmdList->PushConstants(0, sizeof(FMeshBatchHelperPushConstants), &CompactP1PC);
                CmdList->Dispatch(MeshGroupCountX, 1U, 1U);

                if (bOcclusionEnabled)
                {
                    CmdList->BufferBarrier({
                        { Phase1CompactCmdBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectArgument },
                        { CullStatsBuf,        ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectArgument }
                    });
                    CullStatsState = ERHIResourceState::IndirectArgument;
                }
                else
                {
                    CmdList->BufferBarrier({
                        { Phase1CompactCmdBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectArgument },
                        { CullStatsBuf,        ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectAndTransferSrc }
                    });
                    CullStatsState = ERHIResourceState::IndirectAndTransferSrc;
                }
            }

            CmdList->EndDebugLabel();
            CmdList->EndGpuTimestamp("Phase1Cull");

            // Stage 14 辅助闭包：执行当前 Phase 的 64-Bit 原子 SW 计算光栅化与 SW->HW VisBuffer+Depth 合并 Pass
            auto RecordSwRasterAndResolve = [&](
                uint32_t InPassPhase,
                FRHIBuffer* InSwWorkBuf,
                TGpuPtr<FSwRasterWorkItem> InSwWorkPtr,
                FRHIBuffer* InSwCmdBuf)
            {
                const uint32_t TotalPixels = Extent.Width * Extent.Height;

                // A. SwVisBuffer 清零 + 64-Bit 原子软件光栅化 Compute Pass
                CmdList->BeginGpuTimestamp("SwRasterize");
                CmdList->BeginDebugLabel(InPassPhase == 1U ? "Phase1SwRasterizePass" : "Phase2SwRasterizePass");

                CmdList->BufferBarrier({
                    { InSwCmdBuf,        ERHIResourceState::TaskShaderUnorderedAccess, ERHIResourceState::IndirectArgument },
                    { InSwWorkBuf,       ERHIResourceState::TaskShaderUnorderedAccess, ERHIResourceState::ComputeAndFragmentResource },
                    { CullStatsBuf,      CullStatsState,                               ERHIResourceState::UnorderedAccess },
                    { SwVisBuffer.get(), SwVisBufferState,                             ERHIResourceState::UnorderedAccess }
                });
                CullStatsState = ERHIResourceState::UnorderedAccess;
                SwVisBufferState = ERHIResourceState::UnorderedAccess;

                FSwRasterizePushConstants SwPC{};
                SwPC.VertexBufferAddr = GeometryPool.GetVertexBufferPtr();
                SwPC.FrameDataAddr = FrameDataBuffers[FrameSlot].GetGpuPtr();
                SwPC.InstanceBufferAddr = GpuScene.GetInstanceBufferPtr();
                SwPC.MeshletBufferAddr = GeometryPool.GetMeshletBufferPtr();
                SwPC.MeshletVertexBufferAddr = GeometryPool.GetMeshletVertexBufferPtr();
                SwPC.MeshletTriangleBufferAddr = GeometryPool.GetMeshletTriangleBufferPtr();
                SwPC.SwWorkBufferAddr = InSwWorkPtr;
                SwPC.SwVisBufBindlessId = SwVisBufferBindlessSlot;
                SwPC.StatsBufferBindlessId = GpuScene.GetCullStatsBindlessId(FrameSlot);
                SwPC.ScreenWidth = Extent.Width;
                SwPC.ScreenHeight = Extent.Height;
                SwPC.MaxSwWorkItems = GpuScene.GetMaxSwWorkItems();

                CmdList->BindPipeline(SwRasterClearPipeline.get());
                CmdList->BindBindlessResources(SwRasterClearPipeline.get());
                CmdList->PushConstants(0, sizeof(FSwRasterizePushConstants), &SwPC);
                CmdList->Dispatch((TotalPixels + 255U) / 256U, 1U, 1U);

                CmdList->BufferBarrier({
                    { SwVisBuffer.get(), ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess }
                });

                CmdList->BindPipeline(SwRasterizePipeline.get());
                CmdList->BindBindlessResources(SwRasterizePipeline.get());
                CmdList->PushConstants(0, sizeof(FSwRasterizePushConstants), &SwPC);
                CmdList->DispatchIndirect(InSwCmdBuf, 0);

                CmdList->EndDebugLabel();
                CmdList->EndGpuTimestamp("SwRasterize");

                // B. SW -> HW VisBuffer + Reverse-Z Depth 硬件深度测试合并 Pass
                CmdList->BeginGpuTimestamp("HybridResolve");
                CmdList->BeginDebugLabel(InPassPhase == 1U ? "Phase1HybridResolvePass" : "Phase2HybridResolvePass");

                CmdList->BufferBarrier({
                    { SwVisBuffer.get(), ERHIResourceState::UnorderedAccess, ERHIResourceState::ShaderResource }
                });
                SwVisBufferState = ERHIResourceState::ShaderResource;

                CmdList->ResourceBarrier({
                    { VisBufferTexture.get(), VisBufferTextureState, ERHIResourceState::ColorAttachment },
                    { DepthTexture.get(),     DepthTextureState,     ERHIResourceState::DepthStencilWrite }
                });
                VisBufferTextureState = ERHIResourceState::ColorAttachment;
                DepthTextureState = ERHIResourceState::DepthStencilWrite;

                FRHIColorAttachment ResolveColorAtt{};
                ResolveColorAtt.TextureView = VisBufferTexture->GetDefaultView();
                ResolveColorAtt.LoadOp = ERHILoadOp::Load;
                ResolveColorAtt.StoreOp = ERHIStoreOp::Store;

                FRHIDepthAttachment ResolveDepthAtt{};
                ResolveDepthAtt.TextureView = DepthTexture->GetDefaultView();
                ResolveDepthAtt.LoadOp = ERHILoadOp::Load;
                ResolveDepthAtt.StoreOp = ERHIStoreOp::Store;
                ResolveDepthAtt.bReadOnly = false;

                FRHIRenderingInfo ResolveInfo{};
                ResolveInfo.RenderArea = { 0, 0, Extent.Width, Extent.Height };
                ResolveInfo.LayerCount = 1;
                ResolveInfo.ColorAttachments = &ResolveColorAtt;
                ResolveInfo.ColorAttachmentCount = 1;
                ResolveInfo.DepthAttachment = &ResolveDepthAtt;

                CmdList->BeginRendering(ResolveInfo);
                CmdList->SetViewport(Viewport);
                CmdList->SetScissor(Scissor);

                CmdList->BindPipeline(HybridResolvePipeline.get());
                CmdList->BindBindlessResources(HybridResolvePipeline.get());

                FHybridResolvePushConstants ResolvePC{};
                ResolvePC.SwWorkBufferAddr = InSwWorkPtr;
                ResolvePC.SwVisBufBindlessId = SwVisBufferBindlessSlot;
                ResolvePC.ScreenWidth = Extent.Width;
                ResolvePC.ScreenHeight = Extent.Height;
                ResolvePC.MaxSwWorkItems = GpuScene.GetMaxSwWorkItems();

                CmdList->PushConstants(0, sizeof(FHybridResolvePushConstants), &ResolvePC);
                CmdList->Draw(3U, 1U, 0U, 0U);

                CmdList->EndRendering();
                CmdList->EndDebugLabel();
                CmdList->EndGpuTimestamp("HybridResolve");
            };

            // =================================================================
            // 3. Phase 1 Draw: 清屏并绘制全部遮挡体与上一帧可见实例
            // =================================================================
            CmdList->BeginGpuTimestamp("Phase1Draw");
            if (bUseVisBuffer)
            {
                CmdList->ResourceBarrier({
                    { DepthTexture.get(), DepthTextureState, ERHIResourceState::DepthStencilWrite },
                    { VisBufferTexture.get(), VisBufferTextureState, ERHIResourceState::ColorAttachment }
                });
                DepthTextureState = ERHIResourceState::DepthStencilWrite;
                VisBufferTextureState = ERHIResourceState::ColorAttachment;
            }
            else
            {
                CmdList->ResourceBarrier({
                    { DepthTexture.get(), DepthTextureState, ERHIResourceState::DepthStencilWrite },
                    { HdrColorTexture.get(), HdrColorTextureState, ERHIResourceState::ColorAttachment }
                });
                DepthTextureState = ERHIResourceState::DepthStencilWrite;
                HdrColorTextureState = ERHIResourceState::ColorAttachment;
            }

            {
                FRHIColorAttachment ColorAttachment{};
                if (bUseVisBuffer)
                {
                    ColorAttachment.TextureView = VisBufferTexture->GetDefaultView();
                    ColorAttachment.LoadOp = ERHILoadOp::Clear;
                    ColorAttachment.StoreOp = ERHIStoreOp::Store;
                    ColorAttachment.bUseUintClear = true;
                    ColorAttachment.ClearUint[0] = 0U;
                    ColorAttachment.ClearUint[1] = 0U;
                    ColorAttachment.ClearUint[2] = 0U;
                    ColorAttachment.ClearUint[3] = 0U;
                }
                else
                {
                    ColorAttachment.TextureView = HdrColorTexture->GetDefaultView();
                    ColorAttachment.LoadOp = ERHILoadOp::Clear;
                    ColorAttachment.StoreOp = ERHIStoreOp::Store;
                    if (bAtmosphereEnabled)
                    {
                        ColorAttachment.ClearValue[0] = 0.0f;
                        ColorAttachment.ClearValue[1] = 0.0f;
                        ColorAttachment.ClearValue[2] = 0.0f;
                        ColorAttachment.ClearValue[3] = 1.0f;
                    }
                    else
                    {
                        ColorAttachment.ClearValue[0] = 0.08f;
                        ColorAttachment.ClearValue[1] = 0.14f;
                        ColorAttachment.ClearValue[2] = 0.26f;
                        ColorAttachment.ClearValue[3] = 1.0f;
                    }
                }

                FRHIDepthAttachment DepthAttachment{};
                DepthAttachment.TextureView = DepthTexture->GetDefaultView();
                DepthAttachment.LoadOp = ERHILoadOp::Clear;
                DepthAttachment.StoreOp = ERHIStoreOp::Store;
                // Reverse-Z: 远平面清空为 0.0
                DepthAttachment.ClearDepth = 0.0f;
                DepthAttachment.ClearStencil = 0;
                DepthAttachment.bReadOnly = false;

                FRHIRenderingInfo RenderingInfo{};
                RenderingInfo.RenderArea = { 0, 0, Extent.Width, Extent.Height };
                RenderingInfo.LayerCount = 1;
                RenderingInfo.ColorAttachments = &ColorAttachment;
                RenderingInfo.ColorAttachmentCount = 1;
                RenderingInfo.DepthAttachment = &DepthAttachment;

                const char* Phase1Label = bUseVisBuffer
                    ? (bUseMeshShader ? "Phase1VisBufferMeshShaderPass" : "Phase1VisBufferIndirectPass")
                    : (bUseMeshShader ? "Phase1MeshShaderPbrPass" : "Phase1BindlessPbrPass");
                CmdList->BeginDebugLabel(Phase1Label);
                CmdList->BeginRendering(RenderingInfo);
                CmdList->SetViewport(Viewport);
                CmdList->SetScissor(Scissor);

                if (bUseMeshShader)
                {
                    FRHIPipeline* Phase1Pipeline = bUseVisBuffer
                        ? VisBufferWriteMeshletPipeline.get()
                        : MeshletPbrPipeline.get();
                    CmdList->BindPipeline(Phase1Pipeline);
                    CmdList->BindBindlessResources(Phase1Pipeline);

                    FMeshletPbrPushConstants MeshPC{};
                    MeshPC.VertexBufferAddr = GeometryPool.GetVertexBufferPtr();
                    MeshPC.FrameDataAddr = FrameDataBuffers[FrameSlot].GetGpuPtr();
                    MeshPC.InstanceBufferAddr = GpuScene.GetInstanceBufferPtr();
                    MeshPC.MaterialBufferAddr = MaterialManager.GetMaterialBufferPtr();
                    MeshPC.MeshletBufferAddr = GeometryPool.GetMeshletBufferPtr();
                    MeshPC.MeshletVertexBufferAddr = GeometryPool.GetMeshletVertexBufferPtr();
                    MeshPC.MeshletTriangleBufferAddr = GeometryPool.GetMeshletTriangleBufferPtr();
                    MeshPC.TaskWorkBufferAddr = GpuScene.GetPhase1TaskWorkBufferPtr(FrameSlot);
                    MeshPC.StatsBufferBindlessId = GpuScene.GetCullStatsBindlessId(FrameSlot);
                    MeshPC.HiZTexBindlessId = HiZPyramid.GetFullChainSampledSlot();
                    MeshPC.HiZSamplerBindlessId = HiZPyramid.GetHiZMinSamplerSlot();
                    MeshPC.PassPhase = 1U;
                    MeshPC.VizMode = static_cast<uint32_t>(ActiveVizMode);
                    MeshPC.MeshletCullFlags = Phase1MeshletCullFlags;
                    MeshPC.SwWorkBufferAddr = GpuScene.GetPhase1SwWorkBufferPtr(FrameSlot);
                    MeshPC.SwCmdBufBindlessId = GpuScene.GetPhase1SwCmdBindlessId(FrameSlot);
                    MeshPC.SwRasterThresholdPx = SwRasterThresholdPx;
                    MeshPC.MaxSwWorkItems = GpuScene.GetMaxSwWorkItems();
                    MeshPC.bEnableHybridRouting = bUseHybrid ? 1U : 0U;

                    CmdList->PushConstants(0, sizeof(FMeshletPbrPushConstants), &MeshPC);
                    CmdList->DrawMeshTasksIndirect(
                        Phase1TaskCmdBuf,
                        0,
                        1U,
                        sizeof(FDrawMeshTasksIndirectCommand));
                }
                else
                {
                    FRHIPipeline* Phase1Pipeline = bUseVisBuffer
                        ? VisBufferWriteIndirectPipeline.get()
                        : BindlessPbrPipeline.get();
                    CmdList->BindPipeline(Phase1Pipeline);
                    CmdList->BindBindlessResources(Phase1Pipeline);
                    CmdList->BindIndexBuffer(GeometryPool.GetIndexBuffer(), 0, ERHIIndexType::UInt32);

                    FBindlessPbrPushConstants PbrPC{};
                    PbrPC.VertexBufferAddr = GeometryPool.GetVertexBufferPtr();
                    PbrPC.FrameDataAddr = FrameDataBuffers[FrameSlot].GetGpuPtr();
                    PbrPC.InstanceBufferAddr = GpuScene.GetInstanceBufferPtr();
                    PbrPC.MaterialBufferAddr = MaterialManager.GetMaterialBufferPtr();
                    PbrPC.VisibleIdBufferAddr = GpuScene.GetPhase1VisibleIdBufferPtr(FrameSlot);
                    PbrPC.PassPhase = 1U;
                    PbrPC.VizMode = static_cast<uint32_t>(ActiveVizMode);

                    CmdList->PushConstants(0, sizeof(FBindlessPbrPushConstants), &PbrPC);
                    CmdList->DrawIndexedIndirectCount(
                        Phase1CompactCmdBuf,
                        0,
                        CullStatsBuf,
                        0,
                        MeshCount,
                        sizeof(FDrawIndexedIndirectCommand));
                }

                CmdList->EndRendering();
                CmdList->EndDebugLabel();
            }
            CmdList->EndGpuTimestamp("Phase1Draw");

            // 3b. Hybrid 模式下执行 Phase 1 64-Bit 原子 SW 计算光栅化并合并至 VisBuffer + Depth (供 MidFrameHiZ 使用)
            if (bUseHybrid)
            {
                RecordSwRasterAndResolve(
                    1U,
                    Phase1SwWorkBuf,
                    GpuScene.GetPhase1SwWorkBufferPtr(FrameSlot),
                    Phase1SwCmdBuf);
            }

            // =================================================================
            // 4. 若开启 Two-Phase Hi-Z 遮挡剔除：融合 LDS Mid-HiZ -> Phase 2 补测/合批 -> 补绘 -> 间接 Post-HiZ
            // =================================================================
            if (bOcclusionEnabled)
            {
                // 4a. 帧中融合 LDS Hi-Z 构建（由 Phase 1 深度缓冲生成当前帧保守 Reverse-Z 深度金字塔）
                CmdList->BeginGpuTimestamp("MidFrameHiZ");
                CmdList->ResourceBarrier({
                    { DepthTexture.get(), DepthTextureState, ERHIResourceState::ComputeShaderResource }
                });
                DepthTextureState = ERHIResourceState::ComputeShaderResource;

                HiZPyramid.Build(
                    CmdList,
                    DepthTexture.get(),
                    HiZBuildFusedPipeline.get(),
                    HiZBuildPipeline.get(),
                    false);
                CmdList->EndGpuTimestamp("MidFrameHiZ");

                // 4b. Phase 2 Cull + CompactPhase2 (含 Post-Frame Hi-Z GPU 自主条件调度表生成)
                CmdList->BeginGpuTimestamp("Phase2Cull");
                CmdList->BeginDebugLabel("TwoPhaseCullPhase2Pass");

                CmdList->BufferBarrier({
                    { CullStatsBuf, CullStatsState, ERHIResourceState::UnorderedAccess }
                });
                CullStatsState = ERHIResourceState::UnorderedAccess;

                CmdList->BindPipeline(CullPhase2Pipeline.get());
                CmdList->BindBindlessResources(CullPhase2Pipeline.get());

                FTwoPhaseCullPushConstants Phase2CullPC{};
                Phase2CullPC.FrameDataAddr = FrameDataBuffers[FrameSlot].GetGpuPtr();
                Phase2CullPC.InstanceBufferAddr = GpuScene.GetInstanceBufferPtr();
                Phase2CullPC.MeshInfoBufferAddr = GpuScene.GetMeshInfoBufferPtr();
                Phase2CullPC.VisibleIdBufferAddr = GpuScene.GetPhase2VisibleIdBufferPtr(FrameSlot);
                Phase2CullPC.VisibilityStateBufferAddr = GpuScene.GetVisibilityStateBufferPtr(FrameSlot);
                Phase2CullPC.MeshCmdBufBindlessId = GpuScene.GetPhase2MeshCmdBindlessId(FrameSlot);
                Phase2CullPC.StatsBufferBindlessId = GpuScene.GetCullStatsBindlessId(FrameSlot);
                Phase2CullPC.HiZTexBindlessId = HiZPyramid.GetFullChainSampledSlot();
                Phase2CullPC.HiZSamplerBindlessId = HiZPyramid.GetHiZMinSamplerSlot();
                Phase2CullPC.InstanceCount = InstanceCount;
                Phase2CullPC.CullFlags = CullFlags;
                Phase2CullPC.TaskWorkBufferAddr = GpuScene.GetPhase2TaskWorkBufferPtr(FrameSlot);
                Phase2CullPC.TaskCmdBufBindlessId = GpuScene.GetPhase2TaskCmdBindlessId(FrameSlot);
                Phase2CullPC.bEmitTaskWork = bUseMeshShader ? 1U : 0U;

                CmdList->PushConstants(0, sizeof(FTwoPhaseCullPushConstants), &Phase2CullPC);
                CmdList->Dispatch(DispatchGroupCountX, 1U, 1U);

                if (bUseMeshShader)
                {
                    CmdList->BufferBarrier({
                        { Phase2TaskCmdBuf,  ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectArgument },
                        { Phase2TaskWorkBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::ShaderResource },
                        { CullStatsBuf,      ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess }
                    });
                }
                else
                {
                    CmdList->BufferBarrier({
                        { Phase2MeshCmdBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::ComputeShaderResource },
                        { CullStatsBuf,     ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess },
                        { Phase2VisibleBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::ShaderResource }
                    });
                }

                // CompactPhase2: Indirect 模式下压缩非空网格命令；双模式下均根据 Phase2DrawnInstances 生成 Post-HiZ 调度表
                CmdList->BindPipeline(CompactPhase2Pipeline.get());
                CmdList->BindBindlessResources(CompactPhase2Pipeline.get());

                FMeshBatchHelperPushConstants CompactP2PC{};
                CompactP2PC.Phase2MeshCmdAddr = GpuScene.GetPhase2MeshCmdBufferPtr(FrameSlot);
                CompactP2PC.CompactCmdDstAddr = GpuScene.GetPhase2CompactCmdBufferPtr(FrameSlot);
                CompactP2PC.PostHiZDispatchAddr = GpuScene.GetPostHiZDispatchBufferPtr(FrameSlot);
                CompactP2PC.StatsBufferBindlessId = GpuScene.GetCullStatsBindlessId(FrameSlot);
                CompactP2PC.MeshCount = bUseMeshShader ? 0U : MeshCount;
                CompactP2PC.HiZWidth = HiZPyramid.GetWidth();
                CompactP2PC.HiZHeight = HiZPyramid.GetHeight();
                CompactP2PC.HiZMipCount = HiZPyramid.GetMipCount();
                CompactP2PC.HiZEvenMipSteps = HiZPyramid.GetEvenMipSteps();
                CompactP2PC.ForcePostHiZ = bPostHiZSkipEnabled ? 0U : 1U;

                CmdList->PushConstants(0, sizeof(FMeshBatchHelperPushConstants), &CompactP2PC);
                CmdList->Dispatch(bUseMeshShader ? 1U : MeshGroupCountX, 1U, 1U);

                if (bUseMeshShader)
                {
                    CmdList->BufferBarrier({
                        { CullStatsBuf,       ERHIResourceState::UnorderedAccess, ERHIResourceState::TaskShaderUnorderedAccess },
                        { PostHiZDispatchBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectArgument }
                    });
                    CullStatsState = ERHIResourceState::TaskShaderUnorderedAccess;
                }
                else
                {
                    CmdList->BufferBarrier({
                        { Phase2CompactCmdBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectArgument },
                        { CullStatsBuf,        ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectAndTransferSrc },
                        { PostHiZDispatchBuf,  ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectArgument }
                    });
                    CullStatsState = ERHIResourceState::IndirectAndTransferSrc;
                }

                CmdList->EndDebugLabel();
                CmdList->EndGpuTimestamp("Phase2Cull");

                // 4c. Phase 2 Draw: 保留 Phase 1 颜色/VisBuffer 与深度 (LoadOp::Load) 补绘全部新显露物体
                CmdList->BeginGpuTimestamp("Phase2Draw");
                if (bUseVisBuffer)
                {
                    CmdList->ResourceBarrier({
                        { DepthTexture.get(), DepthTextureState, ERHIResourceState::DepthStencilWrite },
                        { VisBufferTexture.get(), VisBufferTextureState, ERHIResourceState::ColorAttachment }
                    });
                    DepthTextureState = ERHIResourceState::DepthStencilWrite;
                    VisBufferTextureState = ERHIResourceState::ColorAttachment;
                }
                else
                {
                    CmdList->ResourceBarrier({
                        { DepthTexture.get(), DepthTextureState, ERHIResourceState::DepthStencilWrite },
                        { HdrColorTexture.get(), HdrColorTextureState, ERHIResourceState::ColorAttachment }
                    });
                    DepthTextureState = ERHIResourceState::DepthStencilWrite;
                    HdrColorTextureState = ERHIResourceState::ColorAttachment;
                }

                {
                    FRHIColorAttachment ColorAttachment{};
                    ColorAttachment.TextureView = bUseVisBuffer
                        ? VisBufferTexture->GetDefaultView()
                        : HdrColorTexture->GetDefaultView();
                    ColorAttachment.LoadOp = ERHILoadOp::Load;
                    ColorAttachment.StoreOp = ERHIStoreOp::Store;

                    FRHIDepthAttachment DepthAttachment{};
                    DepthAttachment.TextureView = DepthTexture->GetDefaultView();
                    DepthAttachment.LoadOp = ERHILoadOp::Load;
                    DepthAttachment.StoreOp = ERHIStoreOp::Store;
                    DepthAttachment.bReadOnly = false;

                    FRHIRenderingInfo RenderingInfo{};
                    RenderingInfo.RenderArea = { 0, 0, Extent.Width, Extent.Height };
                    RenderingInfo.LayerCount = 1;
                    RenderingInfo.ColorAttachments = &ColorAttachment;
                    RenderingInfo.ColorAttachmentCount = 1;
                    RenderingInfo.DepthAttachment = &DepthAttachment;

                    const char* Phase2Label = bUseVisBuffer
                        ? (bUseMeshShader ? "Phase2DisocclusionVisBufferMeshPass" : "Phase2DisocclusionVisBufferIndirectPass")
                        : (bUseMeshShader ? "Phase2DisocclusionMeshShaderPass" : "Phase2DisocclusionBindlessPbrPass");
                    CmdList->BeginDebugLabel(Phase2Label);
                    CmdList->BeginRendering(RenderingInfo);
                    CmdList->SetViewport(Viewport);
                    CmdList->SetScissor(Scissor);

                    if (bUseMeshShader)
                    {
                        FRHIPipeline* Phase2Pipeline = bUseVisBuffer
                            ? VisBufferWriteMeshletPipeline.get()
                            : MeshletPbrPipeline.get();
                        CmdList->BindPipeline(Phase2Pipeline);
                        CmdList->BindBindlessResources(Phase2Pipeline);

                        FMeshletPbrPushConstants MeshPC{};
                        MeshPC.VertexBufferAddr = GeometryPool.GetVertexBufferPtr();
                        MeshPC.FrameDataAddr = FrameDataBuffers[FrameSlot].GetGpuPtr();
                        MeshPC.InstanceBufferAddr = GpuScene.GetInstanceBufferPtr();
                        MeshPC.MaterialBufferAddr = MaterialManager.GetMaterialBufferPtr();
                        MeshPC.MeshletBufferAddr = GeometryPool.GetMeshletBufferPtr();
                        MeshPC.MeshletVertexBufferAddr = GeometryPool.GetMeshletVertexBufferPtr();
                        MeshPC.MeshletTriangleBufferAddr = GeometryPool.GetMeshletTriangleBufferPtr();
                        MeshPC.TaskWorkBufferAddr = GpuScene.GetPhase2TaskWorkBufferPtr(FrameSlot);
                        MeshPC.StatsBufferBindlessId = GpuScene.GetCullStatsBindlessId(FrameSlot);
                        MeshPC.HiZTexBindlessId = HiZPyramid.GetFullChainSampledSlot();
                        MeshPC.HiZSamplerBindlessId = HiZPyramid.GetHiZMinSamplerSlot();
                        MeshPC.PassPhase = 2U;
                        MeshPC.VizMode = static_cast<uint32_t>(ActiveVizMode);
                        MeshPC.MeshletCullFlags = Phase2MeshletCullFlags;
                        MeshPC.SwWorkBufferAddr = GpuScene.GetPhase2SwWorkBufferPtr(FrameSlot);
                        MeshPC.SwCmdBufBindlessId = GpuScene.GetPhase2SwCmdBindlessId(FrameSlot);
                        MeshPC.SwRasterThresholdPx = SwRasterThresholdPx;
                        MeshPC.MaxSwWorkItems = GpuScene.GetMaxSwWorkItems();
                        MeshPC.bEnableHybridRouting = bUseHybrid ? 1U : 0U;

                        CmdList->PushConstants(0, sizeof(FMeshletPbrPushConstants), &MeshPC);
                        CmdList->DrawMeshTasksIndirect(
                            Phase2TaskCmdBuf,
                            0,
                            1U,
                            sizeof(FDrawMeshTasksIndirectCommand));
                    }
                    else
                    {
                        FRHIPipeline* Phase2Pipeline = bUseVisBuffer
                            ? VisBufferWriteIndirectPipeline.get()
                            : BindlessPbrPipeline.get();
                        CmdList->BindPipeline(Phase2Pipeline);
                        CmdList->BindBindlessResources(Phase2Pipeline);
                        CmdList->BindIndexBuffer(GeometryPool.GetIndexBuffer(), 0, ERHIIndexType::UInt32);

                        FBindlessPbrPushConstants PbrPC{};
                        PbrPC.VertexBufferAddr = GeometryPool.GetVertexBufferPtr();
                        PbrPC.FrameDataAddr = FrameDataBuffers[FrameSlot].GetGpuPtr();
                        PbrPC.InstanceBufferAddr = GpuScene.GetInstanceBufferPtr();
                        PbrPC.MaterialBufferAddr = MaterialManager.GetMaterialBufferPtr();
                        PbrPC.VisibleIdBufferAddr = GpuScene.GetPhase2VisibleIdBufferPtr(FrameSlot);
                        PbrPC.PassPhase = 2U;
                        PbrPC.VizMode = static_cast<uint32_t>(ActiveVizMode);

                        CmdList->PushConstants(0, sizeof(FBindlessPbrPushConstants), &PbrPC);
                        // CountOffset = 4 指向 FGpuCullStats::Phase2DrawCallCount (<= MeshCount)
                        CmdList->DrawIndexedIndirectCount(
                            Phase2CompactCmdBuf,
                            0,
                            CullStatsBuf,
                            sizeof(uint32_t),
                            MeshCount,
                            sizeof(FDrawIndexedIndirectCommand));
                    }

                    CmdList->EndRendering();
                    CmdList->EndDebugLabel();
                }
                CmdList->EndGpuTimestamp("Phase2Draw");

                // 4c-2. Hybrid 模式下执行 Phase 2 64-Bit 原子 SW 计算光栅化并合并至 VisBuffer + Depth (供 PostFrameHiZ 使用)
                if (bUseHybrid)
                {
                    RecordSwRasterAndResolve(
                        2U,
                        Phase2SwWorkBuf,
                        GpuScene.GetPhase2SwWorkBufferPtr(FrameSlot),
                        Phase2SwCmdBuf);
                }

                // 4d. 帧末条件间接 Hi-Z 构建（Phase2Drawn == 0 时 GPU 自主启动 0 工作组并保留 MidFrameHiZ）
                CmdList->BeginGpuTimestamp("PostFrameHiZ");
                CmdList->ResourceBarrier({
                    { DepthTexture.get(), DepthTextureState, ERHIResourceState::ComputeShaderResource }
                });
                DepthTextureState = ERHIResourceState::ComputeShaderResource;

                const bool bAllowFragmentSample = (ActiveVizMode == EDebugVizMode::HiZ);
                HiZPyramid.BuildIndirect(
                    CmdList,
                    DepthTexture.get(),
                    HiZBuildFusedPipeline.get(),
                    HiZBuildPipeline.get(),
                    PostHiZDispatchBuf,
                    bAllowFragmentSample);
                CmdList->EndGpuTimestamp("PostFrameHiZ");
            }
            else if (ActiveVizMode == EDebugVizMode::HiZ)
            {
                // 即使关闭遮挡剔除，若处于 Hi-Z 调试可视化模式仍构建当前帧金字塔以供查看
                CmdList->BeginGpuTimestamp("PostFrameHiZ");
                CmdList->ResourceBarrier({
                    { DepthTexture.get(), DepthTextureState, ERHIResourceState::ComputeShaderResource }
                });
                DepthTextureState = ERHIResourceState::ComputeShaderResource;
                HiZPyramid.Build(
                    CmdList,
                    DepthTexture.get(),
                    HiZBuildFusedPipeline.get(),
                    HiZBuildPipeline.get(),
                    true);
                CmdList->EndGpuTimestamp("PostFrameHiZ");
            }

            // =================================================================
            // 5 & 6. Stage 19 轻量 FRenderGraph 编排后半帧 DAG：
            //    [可选 AsyncCompute Timeline Join] -> HardwareRayQuery -> VisBufferShade
            //    -> Denoiser -> SkyComposite -> PostProcess (零冗余 Sync2 屏障!)
            // =================================================================
            if (bRunAsyncComputeThisFrame)
            {
                // 立即提交 Graphics Batch 1 (几何前端)，并在 Batch 2 通过 Timeline Semaphore 汇合异步计算结果
                RHIDevice->SplitGraphicsBeforeAsyncWait();
            }

            if (ActiveVizMode != EDebugVizMode::HiZ && ActiveVizMode != EDebugVizMode::Sdf)
            {
                RenderGraph.Reset();
                const FRGTextureHandle RgDepthTex = RenderGraph.ImportTexture(
                    "DepthTexture", DepthTexture.get(), DepthTextureState, &DepthTextureState);
                const FRGTextureHandle RgHdrTex = RenderGraph.ImportTexture(
                    "HdrColorTexture", HdrColorTexture.get(), HdrColorTextureState, &HdrColorTextureState);
                const FRGTextureHandle RgVisBufTex = (bUseVisBuffer && VisBufferTexture != nullptr)
                    ? RenderGraph.ImportTexture(
                        "VisBufferTexture", VisBufferTexture.get(), VisBufferTextureState, &VisBufferTextureState)
                    : FRGTextureHandle{};
                const FRGTextureHandle RgRtShadowAoTex = (bUseRtRayQuery && RayTracingScene.GetRtShadowAoTexture() != nullptr)
                    ? RenderGraph.ImportTexture(
                        "RtShadowAoTexture",
                        RayTracingScene.GetRtShadowAoTexture(),
                        RayTracingScene.GetRtShadowAoStateRef(),
                        &RayTracingScene.GetRtShadowAoStateRef())
                    : FRGTextureHandle{};

                // Pass A: RTX 40 硬件 RayQuery Sun Shadow + 1-spp RTAO (在 VisBufferShade 前完成，零额外 G-Buffer)
                if (bUseRtRayQuery)
                {
                    const bool bSoftRtShadow = (ActiveVizMode != EDebugVizMode::Shadows);
                    const TGpuPtr<FGpuFrameData> FrameDataPtr = FrameDataBuffers[FrameSlot].GetGpuPtr();
                    RenderGraph.AddPass(
                        "HardwareRayQuery",
                        ERenderGraphQueue::Graphics,
                        { { RgDepthTex, ERHIResourceState::ComputeShaderResource } },
                        { { RgRtShadowAoTex, ERHIResourceState::UnorderedAccess } },
                        {},
                        {},
                        [this, FrameSlot, FrameDataPtr, RenderedFrames, bSoftRtShadow](FRHICommandList* InCmd)
                        {
                            RayTracingScene.RecordRayQueryPass(
                                InCmd,
                                FrameSlot,
                                FrameDataPtr,
                                RenderedFrames,
                                bSoftRtShadow,
                                true,
                                DepthTexture.get(),
                                DepthTextureState,
                                true);
                        });
                }

                // Pass B & C: 64-Bit Visibility Buffer 全屏延迟材质重建 + SVGF 时空降噪合成
                if (bUseVisBuffer)
                {
                    std::vector<FRGTextureAccess> VisShadeReads =
                    {
                        { RgVisBufTex, ERHIResourceState::ShaderResource }
                    };
                    if (bUseRtRayQuery && RgRtShadowAoTex.IsValid())
                    {
                        VisShadeReads.push_back({ RgRtShadowAoTex, ERHIResourceState::ShaderResource });
                    }

                    RenderGraph.AddPass(
                        "VisBufferShade",
                        ERenderGraphQueue::Graphics,
                        std::move(VisShadeReads),
                        {},
                        {},
                        {},
                        [this, FrameSlot, Extent, Viewport, Scissor](FRHICommandList* InCmd)
                        {
                            InCmd->BeginGpuTimestamp("VisBufferShade");
                            SpatioTemporalDenoiser.TransitionMrtForWrite(InCmd);

                            const auto MrtViews = SpatioTemporalDenoiser.GetMrtViews();
                            std::array<FRHIColorAttachment, FSpatioTemporalDenoiser::MRT_ATTACHMENT_COUNT> ColorAttachments{};
                            for (uint32_t i = 0; i < FSpatioTemporalDenoiser::MRT_ATTACHMENT_COUNT; ++i)
                            {
                                ColorAttachments[i].TextureView = MrtViews[i];
                                ColorAttachments[i].LoadOp = ERHILoadOp::DontCare;
                                ColorAttachments[i].StoreOp = ERHIStoreOp::Store;
                            }

                            FRHIRenderingInfo RenderingInfo{};
                            RenderingInfo.RenderArea = { 0, 0, Extent.Width, Extent.Height };
                            RenderingInfo.LayerCount = 1;
                            RenderingInfo.ColorAttachments = ColorAttachments.data();
                            RenderingInfo.ColorAttachmentCount = static_cast<uint32_t>(ColorAttachments.size());
                            RenderingInfo.DepthAttachment = nullptr;

                            InCmd->BeginDebugLabel("VisBufferFullscreenMaterialMrtPass");
                            InCmd->BeginRendering(RenderingInfo);
                            InCmd->SetViewport(Viewport);
                            InCmd->SetScissor(Scissor);

                            InCmd->BindPipeline(VisBufferShadePipeline.get());
                            InCmd->BindBindlessResources(VisBufferShadePipeline.get());

                            FVisBufferShadePushConstants ShadePC{};
                            ShadePC.VertexBufferAddr = GeometryPool.GetVertexBufferPtr();
                            ShadePC.IndexBufferAddr = GeometryPool.GetIndexBufferPtr();
                            ShadePC.FrameDataAddr = FrameDataBuffers[FrameSlot].GetGpuPtr();
                            ShadePC.InstanceBufferAddr = GpuScene.GetInstanceBufferPtr();
                            ShadePC.MaterialBufferAddr = MaterialManager.GetMaterialBufferPtr();
                            ShadePC.MeshInfoBufferAddr = GpuScene.GetMeshInfoBufferPtr();
                            ShadePC.MeshletBufferAddr = GeometryPool.GetMeshletBufferPtr();
                            ShadePC.MeshletVertexBufferAddr = GeometryPool.GetMeshletVertexBufferPtr();
                            ShadePC.MeshletTriangleBufferAddr = GeometryPool.GetMeshletTriangleBufferPtr();
                            ShadePC.VisBufferTexBindlessId = VisBufferBindlessSlot;
                            ShadePC.VizMode = static_cast<uint32_t>(ActiveVizMode);
                            ShadePC.ScreenWidth = Extent.Width;
                            ShadePC.ScreenHeight = Extent.Height;

                            InCmd->PushConstants(0, sizeof(FVisBufferShadePushConstants), &ShadePC);
                            InCmd->Draw(3U, 1U, 0U, 0U);

                            InCmd->EndRendering();
                            InCmd->EndDebugLabel();
                            InCmd->EndGpuTimestamp("VisBufferShade");
                        });

                    RenderGraph.AddPass(
                        "Denoiser",
                        ERenderGraphQueue::Graphics,
                        { { RgDepthTex, ERHIResourceState::ComputeShaderResource } },
                        { { RgHdrTex, ERHIResourceState::UnorderedAccess } },
                        {},
                        {},
                        [this, FrameSlot](FRHICommandList* InCmd)
                        {
                            SpatioTemporalDenoiser.RecordDenoiseAndCompositePass(
                                InCmd,
                                FrameSlot,
                                DepthTexture.get(),
                                DepthTextureState,
                                HdrColorTexture.get(),
                                HdrColorTextureState,
                                static_cast<uint32_t>(ActiveVizMode),
                                bDenoiserEnabled,
                                true);
                        });
                }
                else
                {
                    SpatioTemporalDenoiser.InvalidateHistory();
                }

                // Pass D: Hillaire 物理天空大气与 32^3 空气透视全屏合成 (DepthTex 只读屏障自动 Elided!)
                if (bAtmosphereEnabled)
                {
                    RenderGraph.AddPass(
                        "SkyComposite",
                        ERenderGraphQueue::Graphics,
                        { { RgDepthTex, ERHIResourceState::ComputeShaderResource } },
                        { { RgHdrTex, ERHIResourceState::UnorderedAccess } },
                        {},
                        {},
                        [this, FrameSlot, Extent](FRHICommandList* InCmd)
                        {
                            SkyAtmosphere.RecordCompositePass(
                                InCmd,
                                FrameSlot,
                                DepthTexture.get(),
                                DepthTextureState,
                                HdrColorTexture.get(),
                                HdrColorTextureState,
                                Extent.Width,
                                Extent.Height,
                                true);
                        });
                }

                // Pass E: Dual-Kawase HDR Bloom & ToneMapping 后处理 -> Swapchain
                const bool bRunBloomPass =
                    bBloomEnabled &&
                    (ActiveVizMode == EDebugVizMode::Shaded) &&
                    (BloomIntensity > 1e-5f);
                const ERHIResourceState PostHdrReadState = bRunBloomPass
                    ? ERHIResourceState::ComputeAndFragmentResource
                    : ERHIResourceState::ShaderResource;

                RenderGraph.AddPass(
                    "PostProcess",
                    ERenderGraphQueue::Graphics,
                    { { RgHdrTex, PostHdrReadState } },
                    {},
                    {},
                    {},
                    [this, Swapchain](FRHICommandList* InCmd)
                    {
                        FPostProcessParams PostParams{};
                        PostParams.ToneMapper = ActiveToneMapper;
                        PostParams.ExposureEv = ExposureEv;
                        PostParams.bBloomEnabled = bBloomEnabled;
                        PostParams.BloomIntensity = BloomIntensity;
                        PostParams.VizMode = static_cast<uint32_t>(ActiveVizMode);

                        PostProcess.RecordPass(
                            InCmd,
                            HdrColorTexture.get(),
                            HdrColorTextureState,
                            HdrColorSampledSlot,
                            Swapchain,
                            PostParams);
                    });

                RenderGraph.Compile();
                RenderGraph.Execute(CmdList);
                LastRenderGraphStats = RenderGraph.GetStats();
                if (Config.bPrintRenderGraph && !bPrintedRenderGraph && RenderedFrames >= MinSteadyFrame)
                {
                    RenderGraph.PrintSummary(true);
                    bPrintedRenderGraph = true;
                }
            }
            else if (ActiveVizMode == EDebugVizMode::Sdf)
            {
                SpatioTemporalDenoiser.InvalidateHistory();
                // =============================================================
                // 6a. Stage 15 Global 3-Clipmap SDF 全屏 Sphere Tracing 调试可视化 (--viz sdf 或按 9 键)
                // =============================================================
                GlobalSdfClipmap.RecordDebugPass(CmdList, FrameSlot, Swapchain);
            }
            else
            {
                SpatioTemporalDenoiser.InvalidateHistory();
                // =============================================================
                // 6b. 可选 Hi-Z 深度金字塔全屏调试可视化 Pass (--viz hiz 或按 3 键)
                // =============================================================
                CmdList->ResourceBarrier({
                    { Swapchain->GetCurrentTexture(), ERHIResourceState::ColorAttachment, ERHIResourceState::ColorAttachment }
                });

                FRHIColorAttachment ColorAttachment{};
                ColorAttachment.TextureView = Swapchain->GetCurrentTextureView();
                ColorAttachment.LoadOp = ERHILoadOp::DontCare;
                ColorAttachment.StoreOp = ERHIStoreOp::Store;

                FRHIRenderingInfo RenderingInfo{};
                RenderingInfo.RenderArea = { 0, 0, Extent.Width, Extent.Height };
                RenderingInfo.LayerCount = 1;
                RenderingInfo.ColorAttachments = &ColorAttachment;
                RenderingInfo.ColorAttachmentCount = 1;
                RenderingInfo.DepthAttachment = nullptr;

                CmdList->BeginDebugLabel("HiZDebugVisualizationPass");
                CmdList->BeginRendering(RenderingInfo);
                CmdList->SetViewport(Viewport);
                CmdList->SetScissor(Scissor);

                CmdList->BindPipeline(HiZDebugPipeline.get());
                CmdList->BindBindlessResources(HiZDebugPipeline.get());

                FHiZDebugPushConstants DebugPC{};
                DebugPC.HiZTexBindlessId = HiZPyramid.GetFullChainSampledSlot();
                DebugPC.PointSamplerBindlessId = HiZPyramid.GetPointSamplerSlot();
                const uint32_t MaxHiZMip = (HiZPyramid.GetMipCount() > 0U) ? (HiZPyramid.GetMipCount() - 1U) : 0U;
                DebugPC.MipLevel = std::min(HiZDebugMipLevel, MaxHiZMip);
                DebugPC.HiZMipCount = HiZPyramid.GetMipCount();
                DebugPC.NearZ = Camera.GetNearZ();
                DebugPC.FarZ = Camera.GetFarZ();

                CmdList->PushConstants(0, sizeof(FHiZDebugPushConstants), &DebugPC);
                CmdList->Draw(3U, 1U, 0U, 0U);

                CmdList->EndRendering();
                CmdList->EndDebugLabel();
            }

            // =================================================================
            // 7. Dear ImGui Vulkan 1.3 Dynamic Rendering 实时分析面板叠加 Pass
            // =================================================================
            if (bShowHud && DebugHud.IsInitialized())
            {
                DebugHud.Render(CmdList, Swapchain);
            }

            // 8. 将本帧剔除统计拷贝至 CPU 可读回读缓冲
            if (CullStatsState != ERHIResourceState::IndirectAndTransferSrc &&
                CullStatsState != ERHIResourceState::TransferSrc)
            {
                CmdList->BufferBarrier({
                    { CullStatsBuf, CullStatsState, ERHIResourceState::TransferSrc }
                });
                CullStatsState = ERHIResourceState::TransferSrc;
            }
            CmdList->CopyBuffer(CullStatsBuf, CullStatsReadbackBuf, 0, 0, sizeof(FGpuCullStats));
            CmdList->EndGpuTimestamp("FrameTotal");

            // 决定是否在当前帧执行截屏（在 EndFrame 转换至 PRESENT_SRC_KHR 之前）
            const uint32_t NextFrameIndex = RenderedFrames + 1;
            const bool bShouldCapture =
                !Config.ScreenshotPath.empty() &&
                !bScreenshotCaptured &&
                ((Config.MaxFrames > 0 && NextFrameIndex == Config.MaxFrames) ||
                 (Config.MaxFrames == 0 && NextFrameIndex == 10));

            if (bShouldCapture)
            {
                RHIDevice->CaptureSwapchainToPNG(Config.ScreenshotPath);
                bScreenshotCaptured = true;
            }

            LastRenderedFrameSlot = FrameSlot;
            SlotRecordedShadows[FrameSlot] = bRecordShadowCsm;
            bLastFrameRecordedShadows = bRecordShadowCsm;
            const bool bIsLastPlannedFrame = (Config.MaxFrames > 0 && NextFrameIndex == Config.MaxFrames);
            if (bIsLastPlannedFrame || Config.MaxFrames == 0 || Config.bVerifyFrustum)
            {
                LastCpuRefPassed = !bFrustumCullEnabled
                    ? InstanceCount
                    : GpuScene.CountCpuFrustumVisible(ActiveFrustumPlanes);
            }

            RHIDevice->EndFrame();
            if (bCaptureFrameWithRenderDoc)
            {
                RenderDoc.EndFrameCapture();
            }
            RenderedFrames++;

            if (Config.MaxFrames > 0 && RenderedFrames >= Config.MaxFrames)
            {
                break;
            }
        }
        else if (bCaptureFrameWithRenderDoc)
        {
            RenderDoc.EndFrameCapture();
        }
    }

    // 显式等待 GPU 完成全部帧提交，在释放资源前安全回读最后一帧的 Two-Phase GPU 剔除统计与时间戳
    RHIDevice->WaitUntilIdle();

    // 按帧号升序解析尚未在 BeginFrame 回读的尾部在途帧槽（确保短帧测试也能采集完整稳态 GPU 耗时）
    std::vector<std::pair<int64_t, uint32_t>> PendingSlots;
    for (uint32_t SlotIdx = 0; SlotIdx < MAX_FRAMES_IN_FLIGHT; ++SlotIdx)
    {
        if (SlotFrameNumbers[SlotIdx] >= 0)
        {
            PendingSlots.emplace_back(SlotFrameNumbers[SlotIdx], SlotIdx);
        }
    }
    std::sort(PendingSlots.begin(), PendingSlots.end());
    for (const auto& [FrameNum, SlotIdx] : PendingSlots)
    {
        RHIDevice->ResolveFinalGpuTimings(SlotIdx);
        AccumulateGpuTimings(FrameNum, RHIDevice->GetLastFrameGpuTimings());
        SlotFrameNumbers[SlotIdx] = -1;
    }

    if (SteadyTimingFrameCount > 0U && !TimingScopeOrder.empty())
    {
        std::cout << "[GpuProfile] SteadyFrames=" << SteadyTimingFrameCount << std::fixed << std::setprecision(3);
        for (const std::string& ScopeName : TimingScopeOrder)
        {
            const uint32_t Count = std::max(TimingScopeCounts[ScopeName], 1U);
            const double AvgMs = TimingScopeSumsMs[ScopeName] / static_cast<double>(Count);
            std::cout << " | " << ScopeName << "=" << AvgMs << " ms";
        }
        std::cout << std::defaultfloat << std::endl;
    }

    if (LastRenderGraphStats.TotalPasses > 0U)
    {
        std::cout << "[RenderGraph] Passes=" << LastRenderGraphStats.TotalPasses
                  << ", Barriers=" << LastRenderGraphStats.EmittedBarriers
                  << ", Elided=" << LastRenderGraphStats.SkippedRedundantBarriers
                  << std::endl;
    }

    if (Config.bEnableAsyncCompute)
    {
        std::cout << "[AsyncCompute] DedicatedQueue=" << (RHIDevice->HasDedicatedAsyncCompute() ? "Yes" : "No")
                  << ", OffloadedFrames=" << AsyncComputeFrameCount
                  << "/" << RenderedFrames
                  << std::endl;
    }

    if (GlobalSdfClipmap.IsInitialized())
    {
        const double SteadyGlobalSdfAvgMs = (SteadyGlobalSdfFrames > 0U)
            ? (SteadyGlobalSdfSumMs / static_cast<double>(SteadyGlobalSdfFrames))
            : 0.0;
        std::cout << "[GlobalSdf] Rebuilds=" << GlobalSdfClipmap.GetTotalRebuildCount()
                  << ", ColdComposeMs=" << std::fixed << std::setprecision(3) << ColdGlobalSdfComposeMs << " ms"
                  << ", SteadyComposeMs=" << SteadyGlobalSdfAvgMs << " ms"
                  << ", Memory=" << std::setprecision(2) << GlobalSdfClipmap.GetTotalMemoryMb() << " MB"
                  << std::defaultfloat << std::endl;
    }

    FGpuCullStats FinalStats{};
    if (RenderedFrames > 0)
    {
        FinalStats = GpuScene.ReadbackCullStats(LastRenderedFrameSlot);
    }

    const uint32_t ExpectedInstances = GpuScene.GetInstanceCount();
    const uint32_t TotalInstances = FinalStats.TotalInstances;
    const uint32_t FrustumPassed = FinalStats.FrustumPassed;
    const uint32_t Phase1Drawn = FinalStats.Phase1DrawnInstances;
    const uint32_t Phase2Drawn = FinalStats.Phase2DrawnInstances;
    const uint32_t TotalDrawn = Phase1Drawn + Phase2Drawn;
    const uint32_t OcclusionCulled = FinalStats.FinalOccluded;
    const double OcclusionPercent = (FrustumPassed > 0U)
        ? (100.0 * static_cast<double>(OcclusionCulled) / static_cast<double>(FrustumPassed))
        : 0.0;
    const uint32_t Phase1DrawCalls = FinalStats.Phase1DrawCallCount;
    const uint32_t Phase2DrawCalls = FinalStats.Phase2DrawCallCount;
    const uint32_t DrawCalls = Phase1DrawCalls + Phase2DrawCalls;

    std::cout << "[CullStats] Total=" << TotalInstances
              << ", FrustumPassed=" << FrustumPassed
              << ", Phase1Drawn=" << Phase1Drawn
              << ", Phase2Drawn=" << Phase2Drawn
              << ", TotalDrawn=" << TotalDrawn
              << ", OcclusionCulled=" << OcclusionCulled
              << " (" << std::fixed << std::setprecision(1) << OcclusionPercent << "% of Frustum)"
              << ", DrawCalls=" << DrawCalls
              << " (P1=" << Phase1DrawCalls << ", P2=" << Phase2DrawCalls << ")"
              << std::defaultfloat << std::endl;

    std::cout << "[LodStats] LOD0=" << FinalStats.LodDrawnCounts[0]
              << ", LOD1=" << FinalStats.LodDrawnCounts[1]
              << ", LOD2=" << FinalStats.LodDrawnCounts[2]
              << ", LOD3=" << FinalStats.LodDrawnCounts[3]
              << std::endl;

    if (ActivePipelineMode == ERenderPipelineMode::MeshShader ||
        ActivePipelineMode == ERenderPipelineMode::Hybrid ||
        FinalStats.MeshletsTotal > 0U)
    {
        const uint32_t CulledMeshlets =
            FinalStats.MeshletsFrustumCulled +
            FinalStats.MeshletsConeCulled +
            FinalStats.MeshletsHiZCulled;
        const double CulledPercent = (FinalStats.MeshletsTotal > 0U)
            ? (100.0 * static_cast<double>(CulledMeshlets) / static_cast<double>(FinalStats.MeshletsTotal))
            : 0.0;
        std::cout << "[MeshletStats] Total=" << FinalStats.MeshletsTotal
                  << ", FrustumCulled=" << FinalStats.MeshletsFrustumCulled
                  << ", ConeCulled=" << FinalStats.MeshletsConeCulled
                  << ", HiZCulled=" << FinalStats.MeshletsHiZCulled
                  << ", Emitted=" << FinalStats.MeshletsEmitted
                  << " (" << std::fixed << std::setprecision(1) << CulledPercent << "% culled)"
                  << std::defaultfloat << std::endl;
    }

    if (ActivePipelineMode == ERenderPipelineMode::Hybrid || FinalStats.SwMeshlets > 0U)
    {
        const uint32_t TotalHybridMeshlets = FinalStats.HwMeshlets + FinalStats.SwMeshlets;
        const double SwPercent = (TotalHybridMeshlets > 0U)
            ? (100.0 * static_cast<double>(FinalStats.SwMeshlets) / static_cast<double>(TotalHybridMeshlets))
            : 0.0;
        std::cout << "[HybridStats] HwMeshlets=" << FinalStats.HwMeshlets
                  << ", SwMeshlets=" << FinalStats.SwMeshlets
                  << " (" << std::fixed << std::setprecision(1) << SwPercent << "% SW)"
                  << ", SwTris=" << FinalStats.SwTrianglesRasterized
                  << ", Threshold=" << SwRasterThresholdPx << " px"
                  << std::defaultfloat << std::endl;
    }

    if (RenderedFrames > 0 && bLastFrameRecordedShadows)
    {
        const auto ShadowStats = CascadedShadowMap.ReadbackShadowStats(LastRenderedFrameSlot);
        const uint32_t TotalShadowDraws =
            ShadowStats[0].DrawCallCount + ShadowStats[1].DrawCallCount + ShadowStats[2].DrawCallCount;
        const uint32_t TotalShadowInst =
            ShadowStats[0].DrawnInstances + ShadowStats[1].DrawnInstances + ShadowStats[2].DrawnInstances;
        std::cout << "[ShadowStats] C0=(Draws=" << ShadowStats[0].DrawCallCount
                  << ", Inst=" << ShadowStats[0].DrawnInstances << ")"
                  << ", C1=(Draws=" << ShadowStats[1].DrawCallCount
                  << ", Inst=" << ShadowStats[1].DrawnInstances << ")"
                  << ", C2=(Draws=" << ShadowStats[2].DrawCallCount
                  << ", Inst=" << ShadowStats[2].DrawnInstances << ")"
                  << ", TotalDraws=" << TotalShadowDraws
                  << ", TotalInst=" << TotalShadowInst
                  << std::endl;
    }

    bool bFrustumVerifyFailed = false;
    if (Config.bVerifyFrustum)
    {
        if (RenderedFrames == 0 ||
            TotalInstances != ExpectedInstances ||
            FrustumPassed != LastCpuRefPassed ||
            (TotalDrawn + OcclusionCulled) != FrustumPassed)
        {
            std::cerr << "错误：GPU 剔除校验失败！ExpectedTotal=" << ExpectedInstances
                      << ", GpuTotal=" << TotalInstances
                      << ", GpuFrustumPassed=" << FrustumPassed
                      << ", CpuRefPassed=" << LastCpuRefPassed
                      << ", TotalDrawn=" << TotalDrawn
                      << ", OcclusionCulled=" << OcclusionCulled << std::endl;
            bFrustumVerifyFailed = true;
        }
        else
        {
            std::cout << "Two-Phase GPU 剔除一致性校验通过: FrustumPassed == CpuRefPassed == "
                      << FrustumPassed << " (TotalDrawn=" << TotalDrawn
                      << ", OcclusionCulled=" << OcclusionCulled << ")" << std::endl;
        }
    }

    ReleaseSceneResources();
    RHIDevice->Destroy();

    const uint32_t ValidationErrors = RHIDevice->GetValidationErrorCount();
    const uint32_t ValidationWarnings = RHIDevice->GetValidationWarningCount();
    const char* DescriptorModeName = (RHIDevice->GetDescriptorMode() == ERHIDescriptorMode::DescriptorBuffer)
        ? "DescriptorBuffer"
        : "DescriptorSet";

    std::cout << "[Verify] DescriptorMode=" << DescriptorModeName
              << ", Frames=" << RenderedFrames
              << ", ValidationErrors=" << ValidationErrors
              << ", ValidationWarnings=" << ValidationWarnings
              << ", Screenshot=" << (bScreenshotCaptured ? Config.ScreenshotPath : "none")
              << std::endl;

    if (ValidationErrors > 0 || ValidationWarnings > 0)
    {
        return 2;
    }
    if (bFrustumVerifyFailed)
    {
        return 3;
    }
    if (Config.bVerifyAssets && !bAssetVerifyPassed)
    {
        return 4;
    }
    return 0;
}
