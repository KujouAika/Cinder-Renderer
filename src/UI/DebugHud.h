#pragma once

#include "RHI/RHIDefinitions.h"
#include "RHI/Vulkan/VulkanCommon.h"
#include "Scene/CascadedShadowMap.h"
#include "Scene/GpuScene.h"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

class FRHICommandList;
class FRHISwapchain;
class FVulkanDevice;
class FWindow;
union SDL_Event;

// =============================================================================
// FHudState: 引擎实时遥测数据（只读展示）与交互控制开关（HUD 修改后回写生效）
// =============================================================================
struct FHudState
{
    // --- 硬件与上下文摘要 ---
    std::string DeviceName;
    std::string SwapchainFormatName;
    std::string SwapchainColorSpaceName;
    bool bHdr10Active = false;
    bool bHdrMetadataActive = false;
    uint32_t Width = 0;
    uint32_t Height = 0;
    ERHIDescriptorMode DescriptorMode = ERHIDescriptorMode::DescriptorBuffer;
    ERHIShaderLang ShaderLang = ERHIShaderLang::Hlsl;
    FGplStats GplStats{};
    bool bSupportsMeshShader = false;
    bool bSupportsBufferInt64Atomics = false;
    bool bSupportsRayQuery = false;
    bool bSupportsSer = false;
    bool bSupportsOmm = false;
    std::string SerHintName;
    bool bAsyncComputeActive = false;
    bool bRenderDocAttached = false;

    // --- 性能与 GPU 时间戳遥测 ---
    float CpuFrameTimeMs = 0.0f;
    float Fps = 0.0f;
    uint32_t FrameIndex = 0;
    std::vector<FGpuTimingResult> GpuTimings;

    // --- 剔除、CSM 阴影与 Meshlet 统计 ---
    FGpuCullStats CullStats{};
    std::array<FShadowDrawStats, FCascadedShadowMap::CASCADE_COUNT> ShadowStats{};
    bool bHasLiveStats = false;
    bool bHasShadowStats = false;
    uint32_t HiZMaxMip = 0;

    // --- Stage 15: .cmesh 资产缓存与 Global 3-Clipmap SDF 遥测 ---
    std::string AssetCacheSummary;
    double GlobalSdfMemoryMb = 12.0;
    uint32_t GlobalSdfRebuildCount = 0;
    double GlobalSdfLastComposeMs = 0.0;
    bool bHasGlobalSdfComposeTiming = false;

    // --- Stage 16/17/19: 阴影模式 (CSM/SDF/Hybrid/RTX RayQuery)、3D Radiance Cache GI 与 SVGF 降噪 ---
    int ShadowMode = 2; // 0 = CSM Only, 1 = SDF Only, 2 = Hybrid CSM+SDF, 3 = RTX RayQuery (HW)
    bool bGiEnabled = true;
    float GiIntensity = 1.0f;
    bool bDenoiserEnabled = true;
    double RadianceCacheProbeKb = 128.0;
    double AlbedoVolumeKb = 512.0;

    // --- 可交互实时渲染控制 ---
    int PipelineMode = 0; // 0 = Indirect, 1 = MeshShader, 2 = Hybrid (HW+SW)
    int RenderPath = 0;   // 0 = Forward, 1 = VisBuffer
    int VizMode = 0;      // 0 = Shaded, ..., 10 = Shadow Factor, 11 = Denoiser Raw, 12 = Denoiser Clean, 13 = Denoiser Split
    int HiZDebugMip = 0;
    float SwRasterThresholdPx = 16.0f;
    bool bShadowsEnabled = true;
    bool bFrustumCullEnabled = true;
    bool bOcclusionCullEnabled = true;
    bool bPostHiZSkipEnabled = true;
    bool bConeCullEnabled = true;
    bool bFreezeFrustum = false;
    bool bLodEnabled = true;
    float LodErrorThresholdPx = 1.25f;
    bool bShadowSubTexelCullEnabled = true;

    // --- Stage 13: HDR 后处理与物理天空大气控制 ---
    int ToneMapper = 0; // 0 = ACES, 1 = AgX, 2 = Khronos Neutral, 3 = Linear
    float ExposureEv = 0.0f;
    float SunElevationDeg = 51.3f;
    float SunAzimuthDeg = 37.4f;
    bool bAtmosphereEnabled = true;
    bool bBloomEnabled = true;
    float BloomIntensity = 0.04f;

    // --- 单帧交互动作请求（由 Application 消费后清零）---
    std::string RequestedCameraPreset;
    bool bRequestRenderDocCapture = false;
};

// =============================================================================
// FDebugHud: 基于 Dear ImGui (v1.91.9b) + Vulkan 1.3 Dynamic Rendering 的引擎实时分析面板
//   - 独立管理 VkDescriptorPool (FREE_DESCRIPTOR_SET_BIT)，须在 RHIDevice::Destroy() 前销毁
//   - 使用 Sync2 精确 ColorAttachment -> ColorAttachment 屏障与 LoadOp::Load 叠加绘制
// =============================================================================
class FDebugHud
{
public:
    static constexpr size_t FRAME_HISTORY_SIZE = 90;

    FDebugHud() = default;
    ~FDebugHud();

    FDebugHud(const FDebugHud&) = delete;
    FDebugHud& operator=(const FDebugHud&) = delete;

    // 初始化 ImGui 上下文、暗色引擎主题、SDL2 与 Vulkan 1.3 Dynamic Rendering 后端
    void Init(FVulkanDevice& InDevice, FWindow& InWindow);

    // 显式释放 ImGui 后端与独立 VkDescriptorPool（必须在 RHIDevice::Destroy() 之前调用）
    void Destroy();

    // 转发 SDL 事件至 ImGui 平台后端
    void ProcessEvent(const SDL_Event& InEvent);

    // 查询 ImGui 是否正在接管鼠标或键盘焦点
    bool WantsCaptureMouse() const;
    bool WantsCaptureKeyboard() const;

    // 响应交换链重建，同步更新 ImGui 后端 MinImageCount
    void OnSwapchainResized(uint32_t InMinImageCount);

    // 启动新帧并构建 Cinder Engine GPU-Driven 实时分析与控制面板
    void BeginFrame(FHudState& InOutState);

    // 插入 Sync2 Color->Color 屏障并以 Dynamic Rendering (LoadOp::Load) 绘制 HUD
    void Render(FRHICommandList* InCmdList, FRHISwapchain* InSwapchain);

    bool IsInitialized() const { return bInitialized; }

private:
    void ApplyDarkEngineTheme() const;
    void RecordFrameTimeSample(float InFrameTimeMs);
    void BuildHudWindow(FHudState& InOutState);

    VkDevice LogicalDevice = VK_NULL_HANDLE;
    VkDescriptorPool DescriptorPool = VK_NULL_HANDLE;
    VkFormat SwapchainColorFormat = VK_FORMAT_UNDEFINED;

    bool bInitialized = false;
    bool bHasFrameData = false;
    bool bSwapchainIsSrgb = true;
    bool bSwapchainIsHdr10 = false;

    std::array<float, FRAME_HISTORY_SIZE> FrameTimeHistory{};
    size_t FrameHistoryOffset = 0;
    size_t FrameHistoryCount = 0;
};
