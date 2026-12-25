#pragma once

#include "Core/Config.h"
#include "RHI/GpuPtr.h"
#include "RHI/RHICommandList.h"
#include "RHI/RHIDevice.h"
#include "RHI/RHIResources.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <glm/glm.hpp>

// =============================================================================
// FGpuDenoiserData: SVGF 时空降噪管线每帧只读 BDA 参数缓冲 (严格 240 字节、16 字节对齐)
//   Bytes [  0.. 63]: InvViewProjMatrix
//   Bytes [ 64..127]: PrevViewProjMatrix
//   Bytes [128..143]: CameraPosAndNearZ      (xyz = CameraPos,     w = NearZ)
//   Bytes [144..159]: PrevCameraPosAndFarZ   (xyz = PrevCameraPos, w = FarZ)
//   Bytes [160..175]: uint4(ScreenWidth, ScreenHeight, bHistoryValid, VizMode)
//   Bytes [176..191]: uint4(bEnableDenoiser, DepthTexId, DirectSpecTexId, RawIndirectTexId)
//   Bytes [192..207]: uint4(DiffuseAlbedoTexId, CurNormalDepthTexId, PrevNormalDepthTexId, PrevHistoryIrradTexId)
//   Bytes [208..223]: uint4(PrevHistoryMomentsTexId, CurHistoryIrradUavId, CurHistoryMomentsUavId, AtrousPingTexId)
//   Bytes [224..239]: uint4(AtrousPongTexId, AtrousPingUavId, AtrousPongUavId, HdrColorUavId)
// =============================================================================
struct alignas(16) FGpuDenoiserData
{
    glm::mat4 InvViewProjMatrix = glm::mat4(1.0f);
    glm::mat4 PrevViewProjMatrix = glm::mat4(1.0f);
    glm::vec4 CameraPosAndNearZ = glm::vec4(0.0f);
    glm::vec4 PrevCameraPosAndFarZ = glm::vec4(0.0f);
    uint32_t ScreenWidth = 0;
    uint32_t ScreenHeight = 0;
    uint32_t bHistoryValid = 0;
    uint32_t VizMode = 0;
    uint32_t bEnableDenoiser = 1;
    uint32_t DepthTexId = 0;
    uint32_t DirectSpecTexId = 0;
    uint32_t RawIndirectTexId = 0;
    uint32_t DiffuseAlbedoTexId = 0;
    uint32_t CurNormalDepthTexId = 0;
    uint32_t PrevNormalDepthTexId = 0;
    uint32_t PrevHistoryIrradTexId = 0;
    uint32_t PrevHistoryMomentsTexId = 0;
    uint32_t CurHistoryIrradUavId = 0;
    uint32_t CurHistoryMomentsUavId = 0;
    uint32_t AtrousPingTexId = 0;
    uint32_t AtrousPongTexId = 0;
    uint32_t AtrousPingUavId = 0;
    uint32_t AtrousPongUavId = 0;
    uint32_t HdrColorUavId = 0;
};
static_assert(sizeof(FGpuDenoiserData) == 240, "FGpuDenoiserData 必须严格为 240 字节以匹配 HLSL");
static_assert(offsetof(FGpuDenoiserData, PrevViewProjMatrix) == 64, "PrevViewProjMatrix 偏移必须为 64");
static_assert(offsetof(FGpuDenoiserData, CameraPosAndNearZ) == 128, "CameraPosAndNearZ 偏移必须为 128");
static_assert(offsetof(FGpuDenoiserData, ScreenWidth) == 160, "ScreenWidth 偏移必须为 160");
static_assert(offsetof(FGpuDenoiserData, bEnableDenoiser) == 176, "bEnableDenoiser 偏移必须为 176");
static_assert(offsetof(FGpuDenoiserData, DiffuseAlbedoTexId) == 192, "DiffuseAlbedoTexId 偏移必须为 192");
static_assert(offsetof(FGpuDenoiserData, PrevHistoryMomentsTexId) == 208, "PrevHistoryMomentsTexId 偏移必须为 208");
static_assert(offsetof(FGpuDenoiserData, AtrousPongTexId) == 224, "AtrousPongTexId 偏移必须为 224");

// =============================================================================
// FDenoiserPushConstants: Denoiser.hlsl 3 个计算核共享超轻量推送常量 (严格 24 字节 <= 128 B)
// =============================================================================
struct FDenoiserPushConstants
{
    TGpuPtr<FGpuDenoiserData> DenoiserDataAddr; // Byte  0.. 7
    uint32_t StepWidth = 1;                     // Byte  8..11: À-Trous 步长 (1, 2, 4)
    uint32_t SrcAtrousIndex = 0;                // Byte 12..15: 0 = Ping, 1 = Pong
    uint32_t DstAtrousIndex = 1;                // Byte 16..19: 0 = Ping, 1 = Pong
    uint32_t PassFlags = 0;                     // Byte 20..23
};
static_assert(sizeof(FDenoiserPushConstants) == 24, "FDenoiserPushConstants 必须严格为 24 字节 (<= 128 B)");

// =============================================================================
// FSpatioTemporalDenoiser: Stage 17 SVGF 风格时空降噪子系统
//   - 管理 VisBuffer 4-MRT 解调目标 (DirectSpec / RawIndirect / NormalDepth[2] / DiffuseAlbedo)
//     以及双缓冲时序历史 (HistoryIrradiance[2], HistoryMoments[2]) 与 À-Trous Ping-Pong 缓冲
//   - 全部纹理采用持久 Bindless 槽位，Resize 时原地 Update（零槽位泄漏）
//   - 管线阶段:
//       1. CSTemporalAccumulate: 逆投影运动向量 + 2x2 双边去遮挡拒绝 + EMA 矩方差估计
//       2. CSATrousFilter (x3):  StepWidth = 1, 2, 4 的 5x5 B3 样条方差引导保边小波滤波
//       3. CSDenoiserComposite:  解调反照率重调制合成至 HdrColorTexture UAV 及调试可视化输出
// =============================================================================
class FSpatioTemporalDenoiser
{
public:
    static constexpr uint32_t INVALID_BINDLESS_SLOT = UINT32_MAX;
    static constexpr uint32_t MRT_ATTACHMENT_COUNT = 4U;

    FSpatioTemporalDenoiser() = default;
    ~FSpatioTemporalDenoiser() = default;

    FSpatioTemporalDenoiser(const FSpatioTemporalDenoiser&) = delete;
    FSpatioTemporalDenoiser& operator=(const FSpatioTemporalDenoiser&) = delete;

    // 创建 3 条计算管线、每帧槽 BDA 参数缓冲并按初始分辨率分配全部屏显降噪纹理
    void Init(FRHIDevice& InDevice, uint32_t InWidth, uint32_t InHeight);

    // 动态调整全屏降噪纹理分辨率并原地更新持久 Bindless 槽位，同时重置时序历史
    void Resize(FRHIDevice& InDevice, uint32_t InWidth, uint32_t InHeight);

    // 显式释放全部 GPU 资源（须在 FRHIDevice::Destroy() 之前调用）
    void Release();

    // 强制下一帧重置时序历史（用于切换路径/重置视图）
    void InvalidateHistory() { bHasHistory = false; }

    // 更新当前帧槽 FGpuDenoiserData 参数缓冲
    void UpdateFrameData(
        uint32_t InFrameSlot,
        const glm::mat4& InInvViewProj,
        const glm::mat4& InPrevViewProj,
        const glm::vec3& InCameraPos,
        const glm::vec3& InPrevCameraPos,
        float InNearZ,
        float InFarZ,
        uint32_t InVizMode,
        bool bInEnableDenoiser,
        uint32_t InDepthTexBindlessSlot,
        uint32_t InHdrColorUavBindlessSlot);

    // 在 VisBufferShade 4-MRT 渲染前，将 4 张 MRT 附件通过 Sync2 屏障转换至 ColorAttachment 状态
    void TransitionMrtForWrite(FRHICommandList* InCmdList);

    // 获取当前帧 VisBufferShade 所需的 4 张 MRT 纹理视图 (SV_TARGET0..3)
    std::array<FRHITextureView*, MRT_ATTACHMENT_COUNT> GetMrtViews() const;

    // 录制 SVGF 时空降噪与合成 Pass (包装于 [Denoiser] GPU 时间戳内)
    void RecordDenoiseAndCompositePass(
        FRHICommandList* InCmdList,
        uint32_t InFrameSlot,
        FRHITexture* InDepthTexture,
        ERHIResourceState& InOutDepthState,
        FRHITexture* InHdrColorTexture,
        ERHIResourceState& InOutHdrColorState,
        uint32_t InVizMode,
        bool bInEnableDenoiser,
        bool bInManagedByRenderGraph = false);

    bool IsInitialized() const { return bIsInitialized; }
    uint32_t GetWidth() const { return Width; }
    uint32_t GetHeight() const { return Height; }

private:
    void CreatePipelines(FRHIDevice& InDevice);

    bool bIsInitialized = false;
    bool bHasHistory = false;
    uint32_t HistoryWriteIndex = 0;
    uint32_t Width = 0;
    uint32_t Height = 0;

    // 4-MRT 解调目标纹理 (全 R16G16B16A16_SFLOAT)
    std::unique_ptr<FRHITexture> HdrDirectSpecTexture;
    std::unique_ptr<FRHITexture> RawIndirectTexture;
    std::unique_ptr<FRHITexture> GBufferDiffuseAlbedoTexture;
    std::array<std::unique_ptr<FRHITexture>, 2> NormalDepthTextures;

    // SVGF 双缓冲时序历史与 À-Trous 乒乓滤波纹理 (全 R16G16B16A16_SFLOAT)
    std::array<std::unique_ptr<FRHITexture>, 2> HistoryIrradianceTextures;
    std::array<std::unique_ptr<FRHITexture>, 2> HistoryMomentsTextures;
    std::array<std::unique_ptr<FRHITexture>, 2> AtrousPingPongTextures;

    // 显式 Sync2 资源状态跟踪
    ERHIResourceState DirectSpecState = ERHIResourceState::Undefined;
    ERHIResourceState RawIndirectState = ERHIResourceState::Undefined;
    ERHIResourceState DiffuseAlbedoState = ERHIResourceState::Undefined;
    std::array<ERHIResourceState, 2> NormalDepthStates{};
    std::array<ERHIResourceState, 2> HistoryIrradianceStates{};
    std::array<ERHIResourceState, 2> HistoryMomentsStates{};
    std::array<ERHIResourceState, 2> AtrousStates{};

    // 持久 Bindless 槽位（Resize 时原地 Update，零槽位泄漏）
    uint32_t DirectSpecSampledSlot = INVALID_BINDLESS_SLOT;
    uint32_t RawIndirectSampledSlot = INVALID_BINDLESS_SLOT;
    uint32_t DiffuseAlbedoSampledSlot = INVALID_BINDLESS_SLOT;
    std::array<uint32_t, 2> NormalDepthSampledSlots{};
    std::array<uint32_t, 2> HistoryIrradianceSampledSlots{};
    std::array<uint32_t, 2> HistoryIrradianceUavSlots{};
    std::array<uint32_t, 2> HistoryMomentsSampledSlots{};
    std::array<uint32_t, 2> HistoryMomentsUavSlots{};
    std::array<uint32_t, 2> AtrousSampledSlots{};
    std::array<uint32_t, 2> AtrousUavSlots{};

    // 3 条 Compute 管线
    std::unique_ptr<FRHIPipeline> TemporalAccumulatePipeline;
    std::unique_ptr<FRHIPipeline> ATrousFilterPipeline;
    std::unique_ptr<FRHIPipeline> CompositePipeline;

    // 每帧槽 CPUToGPU BDA 参数缓冲
    std::array<TGpuBuffer<FGpuDenoiserData>, MAX_FRAMES_IN_FLIGHT> DenoiserDataBuffers;
};
