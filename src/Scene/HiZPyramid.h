#pragma once

#include "RHI/RHICommandList.h"
#include "RHI/RHIDevice.h"
#include "RHI/RHIResources.h"
#include <cstdint>
#include <memory>
#include <vector>

// =============================================================================
// FHiZBuildPushConstants: Hi-Z 融合多级 LDS 与奇数安全粗粒度构建共享推送常量 (严格 48 字节)
// =============================================================================
struct FHiZBuildPushConstants
{
    uint32_t SrcTexBindlessId = 0; // Set 1 源纹理槽位 (Depth 或上一级 Mip)
    uint32_t DstStorageSlot0 = 0;  // Set 2 目标存储图像槽位 (CSMain 输出 / CSMainFused Mip 0)
    uint32_t DstStorageSlot1 = 0;  // Set 2 CSMainFused Mip 1
    uint32_t DstStorageSlot2 = 0;  // Set 2 CSMainFused Mip 2
    uint32_t DstStorageSlot3 = 0;  // Set 2 CSMainFused Mip 3
    uint32_t DstStorageSlot4 = 0;  // Set 2 CSMainFused Mip 4
    uint32_t SrcWidth = 0;
    uint32_t SrcHeight = 0;
    uint32_t DstWidth = 0;
    uint32_t DstHeight = 0;
    uint32_t Mode = 0;             // CSMain: 0 = 拷贝深度至 Mip 0, 1 = 奇数尺寸安全 3x3 保守 MIN 归约
    uint32_t EvenMipSteps = 0;     // CSMainFused: 1..4 融合降采样级数
};
static_assert(sizeof(FHiZBuildPushConstants) == 48, "FHiZBuildPushConstants 必须严格为 48 字节以匹配 HiZBuild.hlsl");

// =============================================================================
// FHiZDebugPushConstants: Hi-Z 深度金字塔可视化调试 Pass 推送常量 (严格 32 字节)
// =============================================================================
struct FHiZDebugPushConstants
{
    uint32_t HiZTexBindlessId = 0;
    uint32_t PointSamplerBindlessId = 0;
    uint32_t MipLevel = 0;
    uint32_t HiZMipCount = 1;
    float NearZ = 0.1f;
    float FarZ = 280.0f;
    uint32_t Padding0 = 0;
    uint32_t Padding1 = 0;
};
static_assert(sizeof(FHiZDebugPushConstants) == 32, "FHiZDebugPushConstants 必须严格为 32 字节以匹配 HiZDebug.hlsl");

// =============================================================================
// FHiZPyramid: 融合多级 LDS + 奇数尺寸安全保守 Reverse-Z Hi-Z 深度金字塔
//   - R32_SFLOAT 完整 Mip 链 (MipCount = floor(log2(max(W, H))) + 1)
//   - 动态计算 EvenMipSteps (0..4)：例如 1280x720 -> EvenMipSteps=4，单 Pass 写出 Mip 0..4
//   - 支持常规 Build (Mid-Frame Hi-Z) 与 GPU 自主条件跳过 BuildIndirect (Post-Frame Hi-Z)
//   - 维护持久化 Bindless 槽位，Resize 时原地 Update 绝不泄漏描述符槽位
// =============================================================================
class FHiZPyramid
{
public:
    FHiZPyramid() = default;
    ~FHiZPyramid() = default;

    FHiZPyramid(const FHiZPyramid&) = delete;
    FHiZPyramid& operator=(const FHiZPyramid&) = delete;

    // 初始化采样器与首帧金字塔资源（需传入有效深度纹理）
    void Init(FRHIDevice& InDevice, FRHITexture* InDepthTexture);

    // 尺寸变化或深度纹理重建时同步更新 Hi-Z 纹理与所有 Bindless 槽位（原地覆写，零槽位泄漏）
    void Resize(FRHIDevice& InDevice, FRHITexture* InDepthTexture);

    // 录制完整 Hi-Z 降采样命令链（直接 Dispatch，用于 Mid-Frame Hi-Z 或关闭遮挡时的可视化）
    void Build(
        FRHICommandList* InCmdList,
        FRHITexture* InDepthTexture,
        FRHIPipeline* InFusedPipeline,
        FRHIPipeline* InCoarsePipeline,
        bool bInAllowFragmentSample = false);

    // 录制 GPU 驱动条件间接 Hi-Z 降采样命令链（DispatchIndirect，用于 Post-Frame Hi-Z）
    // 当 PostHiZDispatchBuf 中各条目为 (0,0,0) 时启动 0 工作组并完整保留 Mid-Frame Hi-Z 内容
    void BuildIndirect(
        FRHICommandList* InCmdList,
        FRHITexture* InDepthTexture,
        FRHIPipeline* InFusedPipeline,
        FRHIPipeline* InCoarsePipeline,
        FRHIBuffer* InPostHiZDispatchBuf,
        bool bInAllowFragmentSample = false);

    // 释放全部 GPU 纹理、视图与采样器（须在 FRHIDevice::Destroy() 之前调用）
    void Release();

    // 使历史深度金字塔失效（例如大幅重置场景后首帧避免使用陈旧历史）
    void InvalidateHistory() { bHasValidHistory = false; }

    uint32_t GetWidth() const { return Width; }
    uint32_t GetHeight() const { return Height; }
    uint32_t GetMipCount() const { return MipCount; }
    uint32_t GetEvenMipSteps() const { return EvenMipSteps; }
    uint32_t GetFullChainSampledSlot() const { return FullChainSampledSlot; }
    uint32_t GetDepthSampledSlot() const { return DepthSampledSlot; }
    uint32_t GetHiZMinSamplerSlot() const { return HiZMinSamplerSlot; }
    uint32_t GetPointSamplerSlot() const { return PointSamplerSlot; }
    bool HasValidHistory() const { return bHasValidHistory; }
    FRHITexture* GetTexture() const { return HiZTexture.get(); }

    static uint32_t CalculateMipCount(uint32_t InWidth, uint32_t InHeight);
    static uint32_t CalculateEvenMipSteps(uint32_t InWidth, uint32_t InHeight, uint32_t InMipCount);

private:
    static constexpr uint32_t INVALID_BINDLESS_SLOT = UINT32_MAX;

    void CreateSamplers(FRHIDevice& InDevice);

    void RecordBuildInternal(
        FRHICommandList* InCmdList,
        FRHITexture* InDepthTexture,
        FRHIPipeline* InFusedPipeline,
        FRHIPipeline* InCoarsePipeline,
        FRHIBuffer* InPostHiZDispatchBuf,
        bool bInAllowFragmentSample);

    uint32_t Width = 0;
    uint32_t Height = 0;
    uint32_t MipCount = 0;
    uint32_t EvenMipSteps = 0;
    bool bHasValidHistory = false;
    ERHIResourceState CurrentState = ERHIResourceState::Undefined;

    std::unique_ptr<FRHITexture> HiZTexture;
    std::vector<std::unique_ptr<FRHITextureView>> MipViews;

    std::unique_ptr<FRHISampler> HiZMinSampler;
    std::unique_ptr<FRHISampler> PointSampler;

    // 持久化 Bindless 槽位（Set 0 = Sampler, Set 1 = SampledImage, Set 2 = StorageImage）
    uint32_t HiZMinSamplerSlot = INVALID_BINDLESS_SLOT;
    uint32_t PointSamplerSlot = INVALID_BINDLESS_SLOT;
    uint32_t FullChainSampledSlot = INVALID_BINDLESS_SLOT;
    uint32_t DepthSampledSlot = INVALID_BINDLESS_SLOT;
    std::vector<uint32_t> MipSampledSlots;
    std::vector<uint32_t> MipStorageSlots;
};
