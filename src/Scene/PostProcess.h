#pragma once

#include "RHI/RHICommandList.h"
#include "RHI/RHIDevice.h"
#include "RHI/RHIResources.h"
#include "RHI/RHISwapchain.h"
#include <array>
#include <cstdint>
#include <memory>

// =============================================================================
// EToneMapper: 可选电影级与 PBR 色调映射算子
// =============================================================================
enum class EToneMapper : uint8_t
{
    Aces = 0,    // Stephen Hill 拟合 ACES Filmic (sRGB -> AP1/RRT+ODT -> sRGB)
    AgX = 1,     // Troy Sobotka AgX (log2 EV + 6 阶 Sigmoid + Inset/Outset 矩阵)
    Neutral = 2, // Khronos PBR Neutral (2024 标准)
    None = 3     // 线性裁切
};

// =============================================================================
// FPostProcessParams: 每帧后处理可交互参数
// =============================================================================
struct FPostProcessParams
{
    EToneMapper ToneMapper = EToneMapper::Aces;
    float ExposureEv = 0.0f;
    bool bBloomEnabled = true;
    float BloomIntensity = 0.04f;
    float BloomThreshold = 1.0f;
    float BloomKnee = 0.5f;
    float PaperWhiteNits = 203.0f;
    float PeakLuminanceNits = 1000.0f;
    uint32_t VizMode = 0;
};

// =============================================================================
// FBloomPushConstants: PostProcessBloom.hlsl 双核共享推送常量 (严格 40 字节)
// =============================================================================
struct FBloomPushConstants
{
    uint32_t SrcTexBindlessId = 0;
    uint32_t DstUavBindlessId = 0;
    uint32_t LinearSamplerId = 0;
    uint32_t MipIndex = 0;
    uint32_t DstWidth = 0;
    uint32_t DstHeight = 0;
    float InvSrcWidth = 0.0f;
    float InvSrcHeight = 0.0f;
    float Threshold = 1.0f;
    float Knee = 0.5f;
};
static_assert(sizeof(FBloomPushConstants) == 40, "FBloomPushConstants 必须严格为 40 字节以匹配 HLSL");

// =============================================================================
// FToneMapPushConstants: PostProcessToneMap.hlsl 全屏色调映射推送常量 (严格 48 字节)
// =============================================================================
struct FToneMapPushConstants
{
    uint32_t HdrColorTexId = 0;
    uint32_t BloomTexId = 0;
    uint32_t LinearSamplerId = 0;
    uint32_t ToneMapper = 0;         // 0=ACES, 1=AgX, 2=Neutral, 3=None
    uint32_t OutputEncodingMode = 0; // 0=HW sRGB, 1=10-bit SDR 手动 sRGB, 2=HDR10 ST2084 PQ Rec.2020
    uint32_t bEnableBloom = 1;
    float Exposure = 1.0f;
    float BloomIntensity = 0.04f;
    float PaperWhiteNits = 203.0f;
    float PeakLuminanceNits = 1000.0f;
    uint32_t VizMode = 0;
    uint32_t Pad0 = 0;
};
static_assert(sizeof(FToneMapPushConstants) == 48, "FToneMapPushConstants 必须严格为 48 字节以匹配 HLSL");

// =============================================================================
// FPostProcess: 5 级 Dual-Kawase HDR Bloom + 全屏 ToneMapping & HDR10 ST2084 输出子系统
//   - Bloom 金字塔 (W/2..W/32, R16G16B16A16_SFLOAT) 维护持久化 Bindless 槽位，Resize 原地更新零泄漏
//   - Mip 0 采用 13-Tap Karis 平均 + Soft-Knee 阈值抑制单像素高光萤火虫噪点
//   - Mip 1..4 采用 Dual-Kawase 5-Tap 降采样，回升采用 8-Tap 帐篷滤镜逐级叠加
//   - 自动适配 8-bit sRGB / 10-bit SDR / 10-bit HDR10 ST2084 三种交换链输出编码
// =============================================================================
class FPostProcess
{
public:
    static constexpr uint32_t BLOOM_MIP_COUNT = 5;

    FPostProcess() = default;
    ~FPostProcess() = default;

    FPostProcess(const FPostProcess&) = delete;
    FPostProcess& operator=(const FPostProcess&) = delete;

    // 初始化采样器、Bloom 与 ToneMap 管线及初始分辨率 Bloom 金字塔
    void Init(
        FRHIDevice& InDevice,
        uint32_t InWidth,
        uint32_t InHeight,
        ERHIFormat InSwapchainFormat,
        ERHIShaderLang InShaderLang = ERHIShaderLang::Hlsl);

    // 响应分辨率变化原地重建 5 级 Bloom 纹理与更新持久化 Bindless 槽位（零槽位泄漏）
    void Resize(FRHIDevice& InDevice, uint32_t InWidth, uint32_t InHeight);

    // 显式释放全部 GPU 资源（须在 FRHIDevice::Destroy() 之前调用）
    void Release();

    // 录制 Bloom (可选) + 全屏色调映射输出至 Swapchain Pass（含 Sync2 屏障与 [PostProcess] 时间戳）
    void RecordPass(
        FRHICommandList* InCmdList,
        FRHITexture* InHdrColorTexture,
        ERHIResourceState& InOutHdrColorState,
        uint32_t InHdrColorSampledSlot,
        FRHISwapchain* InSwapchain,
        const FPostProcessParams& InParams);

    bool IsInitialized() const { return bIsInitialized; }

private:
    static constexpr uint32_t INVALID_BINDLESS_SLOT = UINT32_MAX;

    void CreatePipelines(FRHIDevice& InDevice, ERHIFormat InSwapchainFormat, ERHIShaderLang InShaderLang);

    bool bIsInitialized = false;
    uint32_t BaseWidth = 0;
    uint32_t BaseHeight = 0;

    std::array<std::unique_ptr<FRHITexture>, BLOOM_MIP_COUNT> BloomMips;
    std::array<ERHIResourceState, BLOOM_MIP_COUNT> BloomMipStates{};
    std::array<uint32_t, BLOOM_MIP_COUNT> BloomSampledSlots{};
    std::array<uint32_t, BLOOM_MIP_COUNT> BloomUavSlots{};
    std::array<uint32_t, BLOOM_MIP_COUNT> BloomWidths{};
    std::array<uint32_t, BLOOM_MIP_COUNT> BloomHeights{};

    std::unique_ptr<FRHISampler> LinearClampSampler;
    uint32_t LinearClampSamplerId = INVALID_BINDLESS_SLOT;

    std::unique_ptr<FRHIPipeline> BloomDownsamplePipeline;
    std::unique_ptr<FRHIPipeline> BloomUpsamplePipeline;
    std::unique_ptr<FRHIPipeline> ToneMapPipeline;
};
