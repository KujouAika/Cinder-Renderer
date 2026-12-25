#pragma once
#include "Application/Window.h"
#include "Core/Config.h"
#include "Core/RenderDocCapture.h"
#include "RHI/GpuPtr.h"
#include "RHI/RenderGraph.h"
#include "RHI/RHIDevice.h"
#include "Scene/Camera.h"
#include "Scene/CascadedShadowMap.h"
#include "Scene/GeometryPool.h"
#include "Scene/GlobalSdfClipmap.h"
#include "Scene/GpuScene.h"
#include "Scene/HiZPyramid.h"
#include "Scene/Material.h"
#include "Scene/PostProcess.h"
#include "Scene/RadianceCache.h"
#include "Scene/RayTracingScene.h"
#include "Scene/SkyAtmosphere.h"
#include "Scene/SpatioTemporalDenoiser.h"
#include "Scene/TextureGenerator.h"
#include "UI/DebugHud.h"
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <glm/glm.hpp>

// 渲染管线模式
enum class ERenderPipelineMode : uint8_t
{
    Indirect = 0,   // GPU-Driven Mesh-Batched DrawIndexedIndirectCount 传统顶点管线
    MeshShader = 1, // VK_EXT_mesh_shader 硬件 Task + Mesh Shader 管线
    Hybrid = 2      // Stage 14 Nanite 风格 HW MeshShader + 64-Bit 原子 SW 计算光栅化混合管线
};

// 渲染路径模式
enum class ERenderPath : uint8_t
{
    Forward = 0,    // 前向 Bindless PBR 渲染路径
    VisBuffer = 1   // 64-Bit Visibility Buffer + 全屏解析梯度延迟材质重建路径
};

// 调试可视化模式
enum class EDebugVizMode : uint8_t
{
    Shaded = 0,    // 正常 Bindless PBR 渲染
    Phase = 1,     // Phase 1 vs Phase 2 新显露补绘对比着色
    HiZ = 2,       // Reverse-Z Hi-Z 深度金字塔全屏热力图可视化
    Meshlets = 3,  // Nanite 风格逐 Meshlet 聚类彩色调试可视化
    VisBuffer = 4, // 64-Bit Visibility Buffer 逐三角形 ID 彩色调试可视化
    Cascades = 5,  // 3-Cascade CSM 阴影级联分布可视化 (Emerald / Amber / Cobalt)
    Lod = 6,       // GPU-Driven 屏幕空间误差度量 Multi-LOD 分级可视化 (绿/青/琥珀/珊瑚红)
    Hybrid = 7,    // Stage 14 HW(青色) vs SW(洋红) 混合光栅化路由可视化
    Sdf = 8,           // Stage 15 Global 3-Clipmap SDF 全屏 Sphere Tracing 可视化
    Gi = 9,            // Stage 16 3D Radiance Cache 纯间接漫反射辐照度可视化 (直显 Color Bleeding)
    Shadows = 10,      // Stage 16 纯灰度阴影可见度因子可视化 (CSM / SDF / Hybrid 对比)
    DenoiserRaw = 11,  // Stage 17 SVGF 原始 1-spp 噪声解调间接 GI * SDF AO 可视化
    DenoiserClean = 12,// Stage 17 SVGF 时空降噪后解调间接 GI * SDF AO 可视化
    DenoiserSplit = 13,// Stage 17 SVGF 左原始噪声 / 右降噪分屏对比可视化
    RtAo = 14          // Stage 19 RTX 40 硬件 RayQuery 半球 RTAO 可视化
};

struct FAppConfig
{
    uint32_t Width = WINDOW_DEFAULT_WIDTH;
    uint32_t Height = WINDOW_DEFAULT_HEIGHT;
    uint32_t MaxFrames = 0; // 0 表示交互模式，> 0 表示渲染指定帧数后退出
    uint32_t InstanceCount = 10000;
    std::string ScreenshotPath;
    std::string CameraPreset = "overview";
    bool bEnableSyncValidation = false;
    bool bDisableFrustumCull = false;
    bool bDisableOcclusionCull = false;
    bool bDisablePostHiZSkip = false;
    bool bDisableConeCull = false;
    bool bDisableShadows = false;
    bool bDisableLod = false;
    bool bDisableShadowSubTexelCull = false;
    float LodPixelErrorThreshold = 1.25f;
    bool bHighPoly = false;
    bool bTestDisocclusion = false;
    bool bTestResize = false;
    bool bRenderDocCapture = false;
    bool bFreezeCull = false;
    bool bVerifyFrustum = false;
    bool bHeadless = false;
    bool bShowWindow = false;
    std::optional<bool> ShowHudOverride; // --hud / --no-hud；未指定时交互模式默认开启、定帧模式默认关闭
    ERenderPipelineMode PipelineMode = ERenderPipelineMode::Indirect;
    ERenderPath RenderPath = ERenderPath::VisBuffer;
    EDebugVizMode VizMode = EDebugVizMode::Shaded;
    uint32_t HiZMipLevel = 0;
    ERHIDescriptorMode DescriptorMode = ERHIDescriptorMode::DescriptorBuffer;

    // Stage 13: HDR10 交换链、色调映射、Bloom 与 Hillaire 物理天空大气参数
    bool bRequestHdr10 = false;
    EToneMapper ToneMapper = EToneMapper::Aces;
    float ExposureEv = 0.0f;
    float SunElevationDeg = 51.3f;
    float SunAzimuthDeg = 37.4f;
    bool bDisableAtmosphere = false;
    bool bDisableBloom = false;
    float BloomIntensity = 0.04f;

    // Stage 14: HW/SW 混合光栅化参数
    float SwRasterThresholdPx = 16.0f;

    // Stage 15: 自定义二进制网格资产管线 (.cmesh) 与局部 SDF 缓存参数
    bool bRebakeAssets = false;
    bool bVerifyAssets = false;
    std::string AssetCacheDir;

    // Stage 16: SWRT 软阴影 / 混合阴影 (CSM+SDF) 与 Lumen 风格 3D Radiance Cache GI 参数
    EShadowMode ShadowMode = EShadowMode::Hybrid;
    bool bDisableGi = false;
    float GiIntensity = 1.0f;

    // Stage 17: SVGF 时空降噪管线参数
    bool bDisableDenoiser = false;

    // Stage 18: Slang 着色器前端与 VK_EXT_graphics_pipeline_library (GPL) 管线模式
    ERHIShaderLang ShaderLang = ERHIShaderLang::Hlsl;
    ERHIPsoMode PsoMode = ERHIPsoMode::Gpl;

    // Stage 19: 独立异步计算队列与 RenderGraph 诊断参数
    bool bEnableAsyncCompute = false;
    bool bPrintRenderGraph = false;
};

struct FBindlessPbrTextureIds
{
    uint32_t AlbedoTexId = 0;
    uint32_t NormalTexId = 0;
    uint32_t OrmTexId = 0;
};

class FApplication
{
public:
    explicit FApplication(const FAppConfig& InConfig = FAppConfig{});
    ~FApplication();

    void Init();
    int Run();

private:
    uint32_t UploadAndRegisterTexture(const FTextureData& InData, bool bInGenerateMipmaps);
    FBindlessPbrTextureIds UploadAndRegisterPbrSet(const FPbrTextureSet& InSet);
    void BuildScene();
    void CreateBindlessPbrPipeline();
    void CreateMeshletPbrPipeline();
    void CreateVisBufferPipelines();
    void CreateHybridRasterPipelines();
    void CreateTwoPhaseCullPipelines();
    void CreateHiZDebugPipeline();
    void CreateOrResizeDepthTexture(uint32_t InWidth, uint32_t InHeight);
    void CreateOrResizeVisBufferTexture(uint32_t InWidth, uint32_t InHeight);
    void CreateOrResizeSwVisBuffer(uint32_t InWidth, uint32_t InHeight);
    void CreateOrResizeHdrColorTexture(uint32_t InWidth, uint32_t InHeight);
    void UpdateCameraInput(float InDeltaTime);
    void ReleaseSceneResources();

    FAppConfig Config;
    FRenderDocCapture RenderDoc;
    FDebugHud DebugHud;
    std::unique_ptr<FWindow> AppWindow;
    std::unique_ptr<FRHIDevice> RHIDevice;

    // 场景、Bindless 纹理材质与 GPU-Driven Two-Phase Hi-Z 遮挡剔除资源
    FCamera Camera;
    FGeometryPool GeometryPool;
    FMaterialManager MaterialManager;
    FGpuScene GpuScene;
    FGlobalSdfClipmap GlobalSdfClipmap;
    FRadianceCache RadianceCache;
    FHiZPyramid HiZPyramid;
    FCascadedShadowMap CascadedShadowMap;
    FSkyAtmosphere SkyAtmosphere;
    FSpatioTemporalDenoiser SpatioTemporalDenoiser;
    FPostProcess PostProcess;
    FRayTracingScene RayTracingScene;
    FRenderGraph RenderGraph;

    std::unique_ptr<FRHISampler> AnisoSampler;
    uint32_t DefaultSamplerId = 0;
    std::vector<std::unique_ptr<FRHITexture>> SceneTextures;
    std::array<TGpuBuffer<FGpuFrameData>, MAX_FRAMES_IN_FLIGHT> FrameDataBuffers;
    std::unique_ptr<FRHITexture> DepthTexture;
    ERHIResourceState DepthTextureState = ERHIResourceState::Undefined;
    std::unique_ptr<FRHITexture> VisBufferTexture;
    ERHIResourceState VisBufferTextureState = ERHIResourceState::Undefined;
    uint32_t VisBufferBindlessSlot = 0;
    bool bHasVisBufferBindlessSlot = false;
    std::unique_ptr<FRHIBuffer> SwVisBuffer;
    ERHIResourceState SwVisBufferState = ERHIResourceState::Undefined;
    uint32_t SwVisBufferBindlessSlot = 0;
    bool bHasSwVisBufferBindlessSlot = false;
    uint32_t SwVisBufferWidth = 0;
    uint32_t SwVisBufferHeight = 0;
    std::unique_ptr<FRHITexture> HdrColorTexture;
    ERHIResourceState HdrColorTextureState = ERHIResourceState::Undefined;
    uint32_t HdrColorSampledSlot = 0;
    uint32_t HdrColorUavSlot = 0;
    bool bHasHdrColorBindlessSlots = false;

    std::unique_ptr<FRHIPipeline> BindlessPbrPipeline;
    std::unique_ptr<FRHIPipeline> MeshletPbrPipeline;
    std::unique_ptr<FRHIPipeline> VisBufferWriteIndirectPipeline;
    std::unique_ptr<FRHIPipeline> VisBufferWriteMeshletPipeline;
    std::unique_ptr<FRHIPipeline> VisBufferShadePipeline;
    std::unique_ptr<FRHIPipeline> SwRasterClearPipeline;
    std::unique_ptr<FRHIPipeline> SwRasterizePipeline;
    std::unique_ptr<FRHIPipeline> HybridResolvePipeline;
    std::unique_ptr<FRHIPipeline> HiZBuildPipeline;
    std::unique_ptr<FRHIPipeline> HiZBuildFusedPipeline;
    std::unique_ptr<FRHIPipeline> PrepareFramePipeline;
    std::unique_ptr<FRHIPipeline> CompactPhase1Pipeline;
    std::unique_ptr<FRHIPipeline> CompactPhase2Pipeline;
    std::unique_ptr<FRHIPipeline> CullPhase1Pipeline;
    std::unique_ptr<FRHIPipeline> CullPhase2Pipeline;
    std::unique_ptr<FRHIPipeline> HiZDebugPipeline;

    // 视锥冻结、管线切换、阴影/LOD 开关、HUD 开关与调试可视化交互状态（支持 F/H/M/V/L/1-7/[ / ]/F12）
    bool bShowHud = false;
    bool bFrustumCullEnabled = true;
    bool bOcclusionCullEnabled = true;
    bool bPostHiZSkipEnabled = true;
    bool bConeCullEnabled = true;
    bool bCullFrozen = false;
    bool bShadowsEnabled = true;
    bool bLodEnabled = true;
    bool bShadowSubTexelCullEnabled = true;
    float LodPixelErrorThreshold = 1.25f;
    bool bHasFrozenFrustum = false;
    bool bPrevFreezeKeyDown = false;
    bool bPrevKeyHDown = false;
    bool bPrevKey1Down = false;
    bool bPrevKey2Down = false;
    bool bPrevKey3Down = false;
    bool bPrevKey4Down = false;
    bool bPrevKey5Down = false;
    bool bPrevKey6Down = false;
    bool bPrevKey7Down = false;
    bool bPrevKey8Down = false;
    bool bPrevKey9Down = false;
    bool bPrevKey0Down = false;
    bool bPrevKeyMDown = false;
    bool bPrevKeyVDown = false;
    bool bPrevKeyLDown = false;
    bool bPrevBracketLeftDown = false;
    bool bPrevBracketRightDown = false;
    bool bPrevF12Down = false;
    ERenderPipelineMode ActivePipelineMode = ERenderPipelineMode::Indirect;
    ERenderPath ActiveRenderPath = ERenderPath::Forward;
    EDebugVizMode ActiveVizMode = EDebugVizMode::Shaded;
    uint32_t HiZDebugMipLevel = 0;
    float SwRasterThresholdPx = 16.0f;

    // Stage 13: HDR 后处理与物理天空大气运行时交互状态
    EToneMapper ActiveToneMapper = EToneMapper::Aces;
    float ExposureEv = 0.0f;
    float SunElevationDeg = 51.3f;
    float SunAzimuthDeg = 37.4f;
    bool bAtmosphereEnabled = true;
    bool bBloomEnabled = true;
    float BloomIntensity = 0.04f;

    // Stage 16/17: SWRT 软阴影、3D Radiance Cache GI 与 SVGF 时空降噪运行时交互状态
    EShadowMode ActiveShadowMode = EShadowMode::Hybrid;
    bool bGiEnabled = true;
    float GiIntensity = 1.0f;
    bool bDenoiserEnabled = true;

    std::array<glm::vec4, 6> FrozenFrustumPlanes{};
    glm::mat4 PrevViewMatrix = glm::mat4(1.0f);
    glm::mat4 PrevProjMatrix = glm::mat4(1.0f);
    glm::mat4 PrevViewProjMatrix = glm::mat4(1.0f);
    glm::vec3 PrevCameraPos = glm::vec3(0.0f);
    bool bHasPrevCamera = false;

    // Stage 15: 资产缓存与 Global SDF 运行时遥测
    std::string AssetCacheSummary;
    bool bAssetVerifyPassed = true;
};
