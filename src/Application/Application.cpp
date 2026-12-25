#include "Application/Application.h"
#include "RHI/Vulkan/VulkanDevice.h"
#include "Scene/SceneBuilder.h"
#include <SDL2/SDL.h>
#include <algorithm>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <unordered_map>
#include <glm/gtc/matrix_transform.hpp>

FApplication::FApplication(const FAppConfig& InConfig)
    : Config(InConfig)
    , bCullFrozen(InConfig.bFreezeCull)
    , ActiveVizMode(InConfig.VizMode)
    , HiZDebugMipLevel(InConfig.HiZMipLevel)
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

    AppWindow = std::make_unique<FWindow>(
        APP_NAME,
        static_cast<int>(Config.Width),
        static_cast<int>(Config.Height));
    RHIDevice = std::make_unique<FVulkanDevice>(
        *AppWindow,
        Config.bEnableSyncValidation,
        Config.DescriptorMode);
    RHIDevice->Init();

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
    CreateBindlessPbrPipeline();
    CreateTwoPhaseCullPipelines();
    CreateHiZDebugPipeline();
    BuildScene();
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

void FApplication::CreateBindlessPbrPipeline()
{
    FRHIGraphicsPipelineDesc Desc{};
    Desc.VertexShaderPath = "BindlessPbr.vert.spv";
    Desc.VertexEntryPoint = "VSMain";
    Desc.FragmentShaderPath = "BindlessPbr.frag.spv";
    Desc.FragmentEntryPoint = "PSMain";
    Desc.ColorAttachmentFormats = { RHIDevice->GetSwapchain()->GetFormat() };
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
    Desc.DebugName = "BindlessPbrReverseZPipeline";

    BindlessPbrPipeline = RHIDevice->CreateGraphicsPipeline(Desc);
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

    // 5. 注册 5 种程序化 3D 基础网格到统一 Mega-Buffer 池（地面 180m x 180m 大广场）
    FSceneMeshPalette MeshPalette{};
    MeshPalette.PlaneMeshId    = GeometryPool.AddMesh(FMeshGenerator::CreatePlane(180.0f, 180.0f, 90.0f));
    MeshPalette.CubeMeshId     = GeometryPool.AddMesh(FMeshGenerator::CreateCube(1.0f));
    MeshPalette.SphereMeshId   = GeometryPool.AddMesh(FMeshGenerator::CreateSphere(0.5f, 28, 18));
    MeshPalette.TorusMeshId    = GeometryPool.AddMesh(FMeshGenerator::CreateTorus(0.45f, 0.17f, 32, 18));
    MeshPalette.CylinderMeshId = GeometryPool.AddMesh(FMeshGenerator::CreateCylinder(0.4f, 1.0f, 24));

    GeometryPool.BuildGpuBuffers(*RHIDevice);

    // 6. 构建 10,000+ 实例高密度建筑庭院与巨型遮挡体城市并上传至 GPU-Driven 场景缓冲
    std::vector<FGpuInstanceData> Instances = FSceneBuilder::BuildHighDensityScene(
        GeometryPool,
        MeshPalette,
        MaterialPalette,
        Config.InstanceCount);

    GpuScene.BuildGpuBuffers(*RHIDevice, GeometryPool, std::move(Instances));

    // 7. 创建每帧独立的 CPUToGPU FrameData BDA Buffer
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

    std::cout << "GPU-Driven 高密度场景初始化完成: 实例数=" << GpuScene.GetInstanceCount()
              << ", 材质数=" << MaterialManager.GetMaterialCount()
              << ", 视锥剔除=" << (Config.bDisableFrustumCull ? "关闭" : "开启")
              << ", Two-Phase Hi-Z 遮挡剔除=" << (Config.bDisableOcclusionCull ? "关闭" : "开启")
              << ", 冻结视锥=" << (bCullFrozen ? "开启" : "关闭")
              << std::endl;
}

void FApplication::UpdateCameraInput(float InDeltaTime)
{
    float DeltaX = 0.0f;
    float DeltaY = 0.0f;
    AppWindow->ConsumeMouseDelta(DeltaX, DeltaY);

    constexpr float MouseSensitivity = 0.0045f;
    if (DeltaX != 0.0f || DeltaY != 0.0f)
    {
        Camera.Rotate(DeltaX * MouseSensitivity, -DeltaY * MouseSensitivity);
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
    HiZDebugPipeline.reset();
    CullPhase2Pipeline.reset();
    CullPhase1Pipeline.reset();
    CompactPhase2Pipeline.reset();
    CompactPhase1Pipeline.reset();
    PrepareFramePipeline.reset();
    HiZBuildFusedPipeline.reset();
    HiZBuildPipeline.reset();
    BindlessPbrPipeline.reset();
    HiZPyramid.Release();
    DepthTexture.reset();
    DepthTextureState = ERHIResourceState::Undefined;
    for (auto& FrameBuffer : FrameDataBuffers)
    {
        FrameBuffer.Reset();
    }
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

    const bool bOcclusionEnabled = !Config.bDisableOcclusionCull;
    const uint32_t DisocclusionSnapFrame = (Config.MaxFrames > 1U) ? (Config.MaxFrames - 1U) : 4U;

    // 稳态 GPU 时间戳统计累加器（MaxFrames >= 4 时跳过前 2 帧预热帧，仅统计帧 >= 2）
    const uint32_t MinSteadyFrame = (Config.MaxFrames >= 4U || Config.MaxFrames == 0U) ? 2U : 0U;
    std::array<int64_t, MAX_FRAMES_IN_FLIGHT> SlotFrameNumbers{};
    SlotFrameNumbers.fill(-1);
    uint32_t SteadyTimingFrameCount = 0U;
    std::vector<std::string> TimingScopeOrder;
    std::unordered_map<std::string, double> TimingScopeSumsMs;
    std::unordered_map<std::string, uint32_t> TimingScopeCounts;

    auto AccumulateGpuTimings = [&](int64_t InResolvedFrameNumber, const std::vector<FGpuTimingResult>& InTimings)
    {
        if (InResolvedFrameNumber < 0 || InTimings.empty())
        {
            return;
        }
        if (static_cast<uint32_t>(InResolvedFrameNumber) < MinSteadyFrame)
        {
            return;
        }
        ++SteadyTimingFrameCount;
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
                }
            }
            AppWindow->ResetFramebufferResized();
        }

        if (AppWindow->ShouldClose())
        {
            break;
        }

        auto CurrentTime = std::chrono::high_resolution_clock::now();
        const float DeltaTime = std::min(std::chrono::duration<float>(CurrentTime - LastFrameTime).count(), 0.1f);
        LastFrameTime = CurrentTime;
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
                // BeginFrame() 已在 Timeline Semaphore 等待完成后解析了本槽上一周期的时间戳结果
                AccumulateGpuTimings(SlotFrameNumbers[FrameSlot], RHIDevice->GetLastFrameGpuTimings());
            }
            SlotFrameNumbers[FrameSlot] = static_cast<int64_t>(RenderedFrames);

            FRHISwapchain* Swapchain = RHIDevice->GetSwapchain();
            const FRHIExtent2D Extent = Swapchain->GetExtent();

            // 若交换链在 Acquire 期间因 OUT_OF_DATE 自动重建，确保深度缓冲与 Hi-Z 尺寸同步
            if (!DepthTexture ||
                DepthTexture->GetDesc().Width != Extent.Width ||
                DepthTexture->GetDesc().Height != Extent.Height)
            {
                CreateOrResizeDepthTexture(Extent.Width, Extent.Height);
            }

            // 反遮挡压力测试：在最终帧瞬间从 occluder 切换至 overview
            if (Config.bTestDisocclusion && RenderedFrames == DisocclusionSnapFrame)
            {
                Camera.ApplyPreset("overview");
                std::cout << "[DisocclusionTest] 第 " << RenderedFrames
                          << " 帧相机已从 occluder 瞬间切换至 overview，由 Phase 2 实时补绘新显露物体" << std::endl;
            }

            Camera.SetAspect(static_cast<float>(Extent.Width) / static_cast<float>(std::max(Extent.Height, 1U)));

            const uint32_t InstanceCount = GpuScene.GetInstanceCount();
            const uint32_t MeshCount = GpuScene.GetMeshCount();

            uint32_t CullFlags = 0U;
            if (!Config.bDisableFrustumCull)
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

            if (!bHasPrevCamera)
            {
                PrevViewMatrix = ViewMat;
                PrevProjMatrix = ProjMat;
                PrevViewProjMatrix = ViewProjMat;
                bHasPrevCamera = true;
            }

            const bool bHiZValidForPhase1 = bOcclusionEnabled && HiZPyramid.HasValidHistory();

            // 更新当前 Frame-in-Flight 槽位的 FrameData BDA Buffer
            FGpuFrameData FrameData{};
            FrameData.ViewMatrix = ViewMat;
            FrameData.ProjMatrix = ProjMat;
            FrameData.ViewProjMatrix = ViewProjMat;
            FrameData.PrevViewProjMatrix = PrevViewProjMatrix;
            FrameData.PrevViewMatrix = PrevViewMatrix;
            FrameData.PrevProjMatrix = PrevProjMatrix;
            FrameData.CameraPosTime = glm::vec4(Camera.GetPosition(), ElapsedTime);
            FrameData.SunDirIntensity = glm::vec4(glm::normalize(glm::vec3(0.55f, 0.78f, 0.42f)), 3.5f);
            FrameData.SunColorAmbient = glm::vec4(1.0f, 0.95f, 0.86f, 0.58f);
            FrameData.SkyColor = glm::vec4(0.32f, 0.54f, 0.90f, 1.0f);
            FrameData.GroundColor = glm::vec4(0.14f, 0.12f, 0.11f, 1.0f);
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
            FrameDataBuffers[FrameSlot].Update(FrameData);

            // 保存本帧相机矩阵供下一帧 Phase 1 时序重投影使用
            PrevViewMatrix = ViewMat;
            PrevProjMatrix = ProjMat;
            PrevViewProjMatrix = ViewProjMat;

            FRHIBuffer* Phase1MeshCmdBuf = GpuScene.GetPhase1MeshCmdBuffer(FrameSlot);
            FRHIBuffer* Phase2MeshCmdBuf = GpuScene.GetPhase2MeshCmdBuffer(FrameSlot);
            FRHIBuffer* Phase1CompactCmdBuf = GpuScene.GetPhase1CompactCmdBuffer(FrameSlot);
            FRHIBuffer* Phase2CompactCmdBuf = GpuScene.GetPhase2CompactCmdBuffer(FrameSlot);
            FRHIBuffer* PostHiZDispatchBuf = GpuScene.GetPostHiZDispatchBuffer(FrameSlot);
            FRHIBuffer* Phase1VisibleBuf = GpuScene.GetPhase1VisibleIdBuffer(FrameSlot);
            FRHIBuffer* Phase2VisibleBuf = GpuScene.GetPhase2VisibleIdBuffer(FrameSlot);
            FRHIBuffer* VisibilityStateBuf = GpuScene.GetVisibilityStateBuffer(FrameSlot);
            FRHIBuffer* CullStatsBuf = GpuScene.GetCullStatsBuffer(FrameSlot);
            FRHIBuffer* CullStatsReadbackBuf = GpuScene.GetCullStatsReadbackBuffer(FrameSlot);

            const uint32_t DispatchGroupCountX = (InstanceCount + 63U) / 64U;
            const uint32_t MeshGroupCountX = (std::max(MeshCount, 1U) + 63U) / 64U;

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
            // 1. PrepareFrame + Phase 1 Cull + Mesh-Batched 合批压缩
            // =================================================================
            CmdList->BeginGpuTimestamp("FrameTotal");
            CmdList->BeginGpuTimestamp("Phase1Cull");
            CmdList->BeginDebugLabel("TwoPhaseCullPhase1Pass");

            // 1a. GPU 端重置 CullStatsBuf 并初始化 Phase 1 / Phase 2 按网格间接绘制命令
            CmdList->BindPipeline(PrepareFramePipeline.get());
            CmdList->BindBindlessResources(PrepareFramePipeline.get());

            FMeshBatchHelperPushConstants PreparePC{};
            PreparePC.MeshInfoBufferAddr = GpuScene.GetMeshInfoBufferPtr();
            PreparePC.Phase1MeshCmdAddr = GpuScene.GetPhase1MeshCmdBufferPtr(FrameSlot);
            PreparePC.Phase2MeshCmdAddr = bOcclusionEnabled
                ? GpuScene.GetPhase2MeshCmdBufferPtr(FrameSlot)
                : TGpuPtr<FDrawIndexedIndirectCommand>{};
            PreparePC.StatsBufferBindlessId = GpuScene.GetCullStatsBindlessId(FrameSlot);
            PreparePC.MeshCount = MeshCount;
            PreparePC.InstanceCount = InstanceCount;

            CmdList->PushConstants(0, sizeof(FMeshBatchHelperPushConstants), &PreparePC);
            CmdList->Dispatch(MeshGroupCountX, 1U, 1U);

            if (bOcclusionEnabled)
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

            // 1b. Phase 1 Cull: 当前帧视锥剔除 + 上一帧 Hi-Z 重投影 + Wave 标量化按 MeshId 合批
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

            CmdList->PushConstants(0, sizeof(FTwoPhaseCullPushConstants), &Phase1CullPC);
            CmdList->Dispatch(DispatchGroupCountX, 1U, 1U);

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
            }
            else
            {
                CmdList->BufferBarrier({
                    { Phase1CompactCmdBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectArgument },
                    { CullStatsBuf,        ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectAndTransferSrc }
                });
            }

            CmdList->EndDebugLabel();
            CmdList->EndGpuTimestamp("Phase1Cull");

            // =================================================================
            // 3. Phase 1 Draw: 清屏并绘制全部遮挡体与上一帧可见实例
            // =================================================================
            CmdList->BeginGpuTimestamp("Phase1Draw");
            CmdList->ResourceBarrier({
                { DepthTexture.get(), DepthTextureState, ERHIResourceState::DepthStencilWrite }
            });
            DepthTextureState = ERHIResourceState::DepthStencilWrite;

            {
                FRHIColorAttachment ColorAttachment{};
                ColorAttachment.TextureView = Swapchain->GetCurrentTextureView();
                ColorAttachment.LoadOp = ERHILoadOp::Clear;
                ColorAttachment.StoreOp = ERHIStoreOp::Store;
                ColorAttachment.ClearValue[0] = 0.08f;
                ColorAttachment.ClearValue[1] = 0.14f;
                ColorAttachment.ClearValue[2] = 0.26f;
                ColorAttachment.ClearValue[3] = 1.0f;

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

                CmdList->BeginDebugLabel("Phase1BindlessPbrPass");
                CmdList->BeginRendering(RenderingInfo);
                CmdList->SetViewport(Viewport);
                CmdList->SetScissor(Scissor);

                CmdList->BindPipeline(BindlessPbrPipeline.get());
                CmdList->BindBindlessResources(BindlessPbrPipeline.get());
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

                CmdList->EndRendering();
                CmdList->EndDebugLabel();
            }
            CmdList->EndGpuTimestamp("Phase1Draw");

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
                    { CullStatsBuf, ERHIResourceState::IndirectArgument, ERHIResourceState::UnorderedAccess }
                });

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

                CmdList->PushConstants(0, sizeof(FTwoPhaseCullPushConstants), &Phase2CullPC);
                CmdList->Dispatch(DispatchGroupCountX, 1U, 1U);

                CmdList->BufferBarrier({
                    { Phase2MeshCmdBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::ComputeShaderResource },
                    { CullStatsBuf,     ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess },
                    { Phase2VisibleBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::ShaderResource }
                });

                // CompactPhase2: 压缩非空网格命令 + 当 Phase2DrawnInstances==0 时写 (0,0,0) 跳过 Post-HiZ
                CmdList->BindPipeline(CompactPhase2Pipeline.get());
                CmdList->BindBindlessResources(CompactPhase2Pipeline.get());

                FMeshBatchHelperPushConstants CompactP2PC{};
                CompactP2PC.Phase2MeshCmdAddr = GpuScene.GetPhase2MeshCmdBufferPtr(FrameSlot);
                CompactP2PC.CompactCmdDstAddr = GpuScene.GetPhase2CompactCmdBufferPtr(FrameSlot);
                CompactP2PC.PostHiZDispatchAddr = GpuScene.GetPostHiZDispatchBufferPtr(FrameSlot);
                CompactP2PC.StatsBufferBindlessId = GpuScene.GetCullStatsBindlessId(FrameSlot);
                CompactP2PC.MeshCount = MeshCount;
                CompactP2PC.HiZWidth = HiZPyramid.GetWidth();
                CompactP2PC.HiZHeight = HiZPyramid.GetHeight();
                CompactP2PC.HiZMipCount = HiZPyramid.GetMipCount();
                CompactP2PC.HiZEvenMipSteps = HiZPyramid.GetEvenMipSteps();
                CompactP2PC.ForcePostHiZ = Config.bDisablePostHiZSkip ? 1U : 0U;

                CmdList->PushConstants(0, sizeof(FMeshBatchHelperPushConstants), &CompactP2PC);
                CmdList->Dispatch(MeshGroupCountX, 1U, 1U);

                CmdList->BufferBarrier({
                    { Phase2CompactCmdBuf, ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectArgument },
                    { CullStatsBuf,        ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectAndTransferSrc },
                    { PostHiZDispatchBuf,  ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectArgument }
                });

                CmdList->EndDebugLabel();
                CmdList->EndGpuTimestamp("Phase2Cull");

                // 4c. Phase 2 Draw: 保留 Phase 1 颜色与深度 (LoadOp::Load) 补绘全部新显露物体
                CmdList->BeginGpuTimestamp("Phase2Draw");
                CmdList->ResourceBarrier({
                    { DepthTexture.get(), DepthTextureState, ERHIResourceState::DepthStencilWrite },
                    { Swapchain->GetCurrentTexture(), ERHIResourceState::ColorAttachment, ERHIResourceState::ColorAttachment }
                });
                DepthTextureState = ERHIResourceState::DepthStencilWrite;

                {
                    FRHIColorAttachment ColorAttachment{};
                    ColorAttachment.TextureView = Swapchain->GetCurrentTextureView();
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

                    CmdList->BeginDebugLabel("Phase2DisocclusionBindlessPbrPass");
                    CmdList->BeginRendering(RenderingInfo);
                    CmdList->SetViewport(Viewport);
                    CmdList->SetScissor(Scissor);

                    CmdList->BindPipeline(BindlessPbrPipeline.get());
                    CmdList->BindBindlessResources(BindlessPbrPipeline.get());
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

                    CmdList->EndRendering();
                    CmdList->EndDebugLabel();
                }
                CmdList->EndGpuTimestamp("Phase2Draw");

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
            // 5. 可选 Hi-Z 深度金字塔全屏调试可视化 Pass (--viz hiz 或按 3 键)
            // =================================================================
            if (ActiveVizMode == EDebugVizMode::HiZ)
            {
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

            // 6. 将本帧剔除统计拷贝至 CPU 可读回读缓冲（已由 IndirectAndTransferSrc 屏障保证可见性）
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
            const bool bIsLastPlannedFrame = (Config.MaxFrames > 0 && NextFrameIndex == Config.MaxFrames);
            if (bIsLastPlannedFrame || Config.MaxFrames == 0 || Config.bVerifyFrustum)
            {
                LastCpuRefPassed = Config.bDisableFrustumCull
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
    return 0;
}
