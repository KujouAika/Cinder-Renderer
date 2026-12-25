#pragma once
#include "Application/Window.h"
#include "Core/Config.h"
#include "Core/RenderDocCapture.h"
#include "RHI/GpuPtr.h"
#include "RHI/RHIDevice.h"
#include "Scene/Camera.h"
#include "Scene/GeometryPool.h"
#include "Scene/GpuScene.h"
#include "Scene/HiZPyramid.h"
#include "Scene/Material.h"
#include "Scene/TextureGenerator.h"
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <glm/glm.hpp>

// 调试可视化模式
enum class EDebugVizMode : uint8_t
{
    Shaded = 0, // 正常 Bindless PBR 渲染
    Phase = 1,  // Phase 1 vs Phase 2 新显露补绘对比着色
    HiZ = 2     // Reverse-Z Hi-Z 深度金字塔全屏热力图可视化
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
    bool bTestDisocclusion = false;
    bool bTestResize = false;
    bool bRenderDocCapture = false;
    bool bFreezeCull = false;
    bool bVerifyFrustum = false;
    EDebugVizMode VizMode = EDebugVizMode::Shaded;
    uint32_t HiZMipLevel = 0;
    ERHIDescriptorMode DescriptorMode = ERHIDescriptorMode::DescriptorBuffer;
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
    void CreateTwoPhaseCullPipelines();
    void CreateHiZDebugPipeline();
    void CreateOrResizeDepthTexture(uint32_t InWidth, uint32_t InHeight);
    void UpdateCameraInput(float InDeltaTime);
    void ReleaseSceneResources();

    FAppConfig Config;
    FRenderDocCapture RenderDoc;
    std::unique_ptr<FWindow> AppWindow;
    std::unique_ptr<FRHIDevice> RHIDevice;

    // 场景、Bindless 纹理材质与 GPU-Driven Two-Phase Hi-Z 遮挡剔除资源
    FCamera Camera;
    FGeometryPool GeometryPool;
    FMaterialManager MaterialManager;
    FGpuScene GpuScene;
    FHiZPyramid HiZPyramid;

    std::unique_ptr<FRHISampler> AnisoSampler;
    uint32_t DefaultSamplerId = 0;
    std::vector<std::unique_ptr<FRHITexture>> SceneTextures;
    std::array<TGpuBuffer<FGpuFrameData>, MAX_FRAMES_IN_FLIGHT> FrameDataBuffers;
    std::unique_ptr<FRHITexture> DepthTexture;
    ERHIResourceState DepthTextureState = ERHIResourceState::Undefined;

    std::unique_ptr<FRHIPipeline> BindlessPbrPipeline;
    std::unique_ptr<FRHIPipeline> HiZBuildPipeline;
    std::unique_ptr<FRHIPipeline> HiZBuildFusedPipeline;
    std::unique_ptr<FRHIPipeline> PrepareFramePipeline;
    std::unique_ptr<FRHIPipeline> CompactPhase1Pipeline;
    std::unique_ptr<FRHIPipeline> CompactPhase2Pipeline;
    std::unique_ptr<FRHIPipeline> CullPhase1Pipeline;
    std::unique_ptr<FRHIPipeline> CullPhase2Pipeline;
    std::unique_ptr<FRHIPipeline> HiZDebugPipeline;

    // 视锥冻结与调试可视化交互状态（支持 --freeze-cull、F 键、1/2/3 键、[ / ] 键与 F12 截帧）
    bool bCullFrozen = false;
    bool bHasFrozenFrustum = false;
    bool bPrevFreezeKeyDown = false;
    bool bPrevKey1Down = false;
    bool bPrevKey2Down = false;
    bool bPrevKey3Down = false;
    bool bPrevBracketLeftDown = false;
    bool bPrevBracketRightDown = false;
    bool bPrevF12Down = false;
    EDebugVizMode ActiveVizMode = EDebugVizMode::Shaded;
    uint32_t HiZDebugMipLevel = 0;

    std::array<glm::vec4, 6> FrozenFrustumPlanes{};
    glm::mat4 PrevViewMatrix = glm::mat4(1.0f);
    glm::mat4 PrevProjMatrix = glm::mat4(1.0f);
    glm::mat4 PrevViewProjMatrix = glm::mat4(1.0f);
    bool bHasPrevCamera = false;
};
