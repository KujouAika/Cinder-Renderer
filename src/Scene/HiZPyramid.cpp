#include "Scene/HiZPyramid.h"
#include "Core/Macro.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace
{
    constexpr uint64_t DISPATCH_INDIRECT_STRIDE_BYTES = 12ULL;
}

uint32_t FHiZPyramid::CalculateMipCount(uint32_t InWidth, uint32_t InHeight)
{
    const uint32_t MaxDim = std::max(std::max(InWidth, InHeight), 1U);
    return static_cast<uint32_t>(std::floor(std::log2(static_cast<double>(MaxDim)))) + 1U;
}

uint32_t FHiZPyramid::CalculateEvenMipSteps(uint32_t InWidth, uint32_t InHeight, uint32_t InMipCount)
{
    uint32_t Steps = 0U;
    while (Steps < 4U && (Steps + 1U) < InMipCount)
    {
        const uint32_t Divisor = 1U << (Steps + 1U);
        if ((InWidth % Divisor) == 0U && (InHeight % Divisor) == 0U)
        {
            ++Steps;
        }
        else
        {
            break;
        }
    }
    return Steps;
}

void FHiZPyramid::CreateSamplers(FRHIDevice& InDevice)
{
    if (!HiZMinSampler)
    {
        // Reverse-Z 保守 MIN 归约采样器：Linear + Mipmap Nearest + ClampToEdge + ReductionMode::Min
        FRHISamplerDesc MinDesc{};
        MinDesc.MagFilter = ERHISamplerFilter::Linear;
        MinDesc.MinFilter = ERHISamplerFilter::Linear;
        MinDesc.MipmapMode = ERHISamplerFilter::Nearest;
        MinDesc.AddressModeU = ERHISamplerAddressMode::ClampToEdge;
        MinDesc.AddressModeV = ERHISamplerAddressMode::ClampToEdge;
        MinDesc.AddressModeW = ERHISamplerAddressMode::ClampToEdge;
        MinDesc.MinLod = 0.0f;
        MinDesc.MaxLod = 32.0f;
        MinDesc.bEnableAnisotropy = false;
        MinDesc.ReductionMode = ERHISamplerReductionMode::Min;

        HiZMinSampler = InDevice.CreateSampler(MinDesc);
        InDevice.SetResourceName(HiZMinSampler.get(), "HiZMinSampler");
        HiZMinSamplerSlot = InDevice.RegisterBindlessSampler(HiZMinSampler.get());
    }

    if (!PointSampler)
    {
        // 精确点采样器（用于 Hi-Z 可视化调试与无插值读取）
        FRHISamplerDesc PointDesc{};
        PointDesc.MagFilter = ERHISamplerFilter::Nearest;
        PointDesc.MinFilter = ERHISamplerFilter::Nearest;
        PointDesc.MipmapMode = ERHISamplerFilter::Nearest;
        PointDesc.AddressModeU = ERHISamplerAddressMode::ClampToEdge;
        PointDesc.AddressModeV = ERHISamplerAddressMode::ClampToEdge;
        PointDesc.AddressModeW = ERHISamplerAddressMode::ClampToEdge;
        PointDesc.MinLod = 0.0f;
        PointDesc.MaxLod = 32.0f;
        PointDesc.bEnableAnisotropy = false;
        PointDesc.ReductionMode = ERHISamplerReductionMode::Standard;

        PointSampler = InDevice.CreateSampler(PointDesc);
        InDevice.SetResourceName(PointSampler.get(), "HiZPointSampler");
        PointSamplerSlot = InDevice.RegisterBindlessSampler(PointSampler.get());
    }
}

void FHiZPyramid::Init(FRHIDevice& InDevice, FRHITexture* InDepthTexture)
{
    check(InDepthTexture != nullptr);
    CreateSamplers(InDevice);
    Resize(InDevice, InDepthTexture);
}

void FHiZPyramid::Resize(FRHIDevice& InDevice, FRHITexture* InDepthTexture)
{
    check(InDepthTexture != nullptr);
    const FRHITextureDesc& DepthDesc = InDepthTexture->GetDesc();
    if (DepthDesc.Width == 0 || DepthDesc.Height == 0)
    {
        return;
    }

    CreateSamplers(InDevice);

    const uint32_t NewWidth = DepthDesc.Width;
    const uint32_t NewHeight = DepthDesc.Height;
    const uint32_t NewMipCount = CalculateMipCount(NewWidth, NewHeight);
    const uint32_t NewEvenMipSteps = CalculateEvenMipSteps(NewWidth, NewHeight, NewMipCount);

    // 若现有尺寸一致且资源已创建，仅需原地刷新 DepthSampledSlot（应对深度纹理被重建的情形）
    if (HiZTexture && Width == NewWidth && Height == NewHeight && MipCount == NewMipCount)
    {
        EvenMipSteps = NewEvenMipSteps;
        if (DepthSampledSlot == INVALID_BINDLESS_SLOT)
        {
            DepthSampledSlot = InDevice.RegisterBindlessTexture(InDepthTexture->GetDefaultView());
        }
        else
        {
            InDevice.UpdateBindlessTexture(DepthSampledSlot, InDepthTexture->GetDefaultView());
        }
        bHasValidHistory = false;
        return;
    }

    // 销毁旧纹理与每级 Mip 视图前确保 GPU 已完成全部在途任务
    if (HiZTexture)
    {
        InDevice.WaitUntilIdle();
        MipViews.clear();
        HiZTexture.reset();
    }

    Width = NewWidth;
    Height = NewHeight;
    MipCount = NewMipCount;
    EvenMipSteps = NewEvenMipSteps;
    bHasValidHistory = false;
    CurrentState = ERHIResourceState::Undefined;

    // 创建完整 Mip 链 R32_SFLOAT 纹理（同时支持 ShaderResource 采样与 Storage 写入）
    FRHITextureDesc HiZDesc{};
    HiZDesc.Width = Width;
    HiZDesc.Height = Height;
    HiZDesc.MipLevels = MipCount;
    HiZDesc.Format = ERHIFormat::R32_SFLOAT;
    HiZDesc.Usage = ERHITextureUsage::ShaderResource | ERHITextureUsage::Storage;
    HiZDesc.bTransient = false;

    HiZTexture = InDevice.CreateTexture(HiZDesc);
    InDevice.SetResourceName(HiZTexture.get(), "HiZTexture");

    // 注册或原地更新全链 Hi-Z 采样槽位 (Set 1)
    if (FullChainSampledSlot == INVALID_BINDLESS_SLOT)
    {
        FullChainSampledSlot = InDevice.RegisterBindlessTexture(HiZTexture->GetDefaultView());
    }
    else
    {
        InDevice.UpdateBindlessTexture(FullChainSampledSlot, HiZTexture->GetDefaultView());
    }

    // 注册或原地更新深度缓冲采样槽位 (Set 1，用于 HiZBuild Mip 0 精确拷贝与融合 LDS 读取)
    if (DepthSampledSlot == INVALID_BINDLESS_SLOT)
    {
        DepthSampledSlot = InDevice.RegisterBindlessTexture(InDepthTexture->GetDefaultView());
    }
    else
    {
        InDevice.UpdateBindlessTexture(DepthSampledSlot, InDepthTexture->GetDefaultView());
    }

    // 创建每级独立 Mip 视图，并原地更新 / 增量注册至 Set 1 (Sampled) 与 Set 2 (Storage)
    MipViews.reserve(MipCount);
    for (uint32_t Mip = 0; Mip < MipCount; ++Mip)
    {
        std::unique_ptr<FRHITextureView> View = InDevice.CreateTextureView(HiZTexture.get(), Mip, 1);
        const std::string MipViewName = "HiZTexture_Mip" + std::to_string(Mip);
        InDevice.SetResourceName(View.get(), MipViewName.c_str());

        if (Mip < MipSampledSlots.size())
        {
            InDevice.UpdateBindlessTexture(MipSampledSlots[Mip], View.get());
        }
        else
        {
            MipSampledSlots.push_back(InDevice.RegisterBindlessTexture(View.get()));
        }

        if (Mip < MipStorageSlots.size())
        {
            InDevice.UpdateBindlessStorageTexture(MipStorageSlots[Mip], View.get());
        }
        else
        {
            MipStorageSlots.push_back(InDevice.RegisterBindlessStorageTexture(View.get()));
        }

        MipViews.push_back(std::move(View));
    }

    std::cout << "Reverse-Z Hi-Z 深度金字塔构建完成: " << Width << "x" << Height
              << ", Mips=" << MipCount
              << ", EvenMipSteps=" << EvenMipSteps
              << " (融合 LDS 写出 Mip 0.." << EvenMipSteps << ")"
              << ", FullChainSlot=" << FullChainSampledSlot
              << ", DepthSlot=" << DepthSampledSlot
              << std::endl;
}

void FHiZPyramid::RecordBuildInternal(
    FRHICommandList* InCmdList,
    FRHITexture* InDepthTexture,
    FRHIPipeline* InFusedPipeline,
    FRHIPipeline* InCoarsePipeline,
    FRHIBuffer* InPostHiZDispatchBuf,
    bool bInAllowFragmentSample)
{
    check(InCmdList != nullptr);
    check(InDepthTexture != nullptr);
    check(InFusedPipeline != nullptr);
    check(InCoarsePipeline != nullptr);
    check(HiZTexture != nullptr);

    const bool bUseIndirect = (InPostHiZDispatchBuf != nullptr);
    const ERHIResourceState TargetReadState = bInAllowFragmentSample
        ? ERHIResourceState::ComputeAndFragmentResource
        : ERHIResourceState::ComputeShaderResource;

    InCmdList->BeginDebugLabel(bUseIndirect ? "HiZPyramidBuildIndirectPass" : "HiZPyramidBuildPass");

    // 1. 将整条 Hi-Z Mip 链转换至 UnorderedAccess (GENERAL)
    //    注意：使用 CurrentState（非 Undefined）以在 DispatchIndirect=(0,0,0) 时完整保留 MidFrameHiZ 内容
    InCmdList->ResourceBarrier({
        { HiZTexture.get(), CurrentState, ERHIResourceState::UnorderedAccess, 0U, UINT32_MAX }
    });

    uint32_t IndirectEntryIdx = 0U;
    uint32_t CoarseStartMip = 1U;

    if (EvenMipSteps > 0U)
    {
        // 2a. 融合多级 LDS 降采样 Pass: 单次调度写出 Mip 0 .. EvenMipSteps
        InCmdList->BindPipeline(InFusedPipeline);
        InCmdList->BindBindlessResources(InFusedPipeline);

        FHiZBuildPushConstants FusedPC{};
        FusedPC.SrcTexBindlessId = DepthSampledSlot;
        FusedPC.DstStorageSlot0 = MipStorageSlots[0];
        FusedPC.DstStorageSlot1 = (EvenMipSteps >= 1U) ? MipStorageSlots[1] : MipStorageSlots[0];
        FusedPC.DstStorageSlot2 = (EvenMipSteps >= 2U) ? MipStorageSlots[2] : MipStorageSlots[0];
        FusedPC.DstStorageSlot3 = (EvenMipSteps >= 3U) ? MipStorageSlots[3] : MipStorageSlots[0];
        FusedPC.DstStorageSlot4 = (EvenMipSteps >= 4U) ? MipStorageSlots[4] : MipStorageSlots[0];
        FusedPC.SrcWidth = Width;
        FusedPC.SrcHeight = Height;
        FusedPC.DstWidth = Width;
        FusedPC.DstHeight = Height;
        FusedPC.Mode = 0U;
        FusedPC.EvenMipSteps = EvenMipSteps;

        InCmdList->PushConstants(0, sizeof(FHiZBuildPushConstants), &FusedPC);
        if (bUseIndirect)
        {
            InCmdList->DispatchIndirect(InPostHiZDispatchBuf, IndirectEntryIdx * DISPATCH_INDIRECT_STRIDE_BYTES);
        }
        else
        {
            InCmdList->Dispatch((Width + 15U) / 16U, (Height + 15U) / 16U, 1U);
        }
        ++IndirectEntryIdx;

        // 单次同步屏障将 Mip 0 .. EvenMipSteps 一次性从 UnorderedAccess 转为 TargetReadState
        InCmdList->ResourceBarrier({
            { HiZTexture.get(), ERHIResourceState::UnorderedAccess, TargetReadState, 0U, EvenMipSteps + 1U }
        });

        CoarseStartMip = EvenMipSteps + 1U;
    }
    else
    {
        // 2b. 奇数分辨率回退路径 (EvenMipSteps == 0): Mode 0 精确拷贝深度至 Mip 0
        InCmdList->BindPipeline(InCoarsePipeline);
        InCmdList->BindBindlessResources(InCoarsePipeline);

        FHiZBuildPushConstants CopyPC{};
        CopyPC.SrcTexBindlessId = DepthSampledSlot;
        CopyPC.DstStorageSlot0 = MipStorageSlots[0];
        CopyPC.SrcWidth = Width;
        CopyPC.SrcHeight = Height;
        CopyPC.DstWidth = Width;
        CopyPC.DstHeight = Height;
        CopyPC.Mode = 0U;
        CopyPC.EvenMipSteps = 0U;

        InCmdList->PushConstants(0, sizeof(FHiZBuildPushConstants), &CopyPC);
        if (bUseIndirect)
        {
            InCmdList->DispatchIndirect(InPostHiZDispatchBuf, IndirectEntryIdx * DISPATCH_INDIRECT_STRIDE_BYTES);
        }
        else
        {
            InCmdList->Dispatch((Width + 7U) / 8U, (Height + 7U) / 8U, 1U);
        }
        ++IndirectEntryIdx;

        InCmdList->ResourceBarrier({
            { HiZTexture.get(), ERHIResourceState::UnorderedAccess, TargetReadState, 0U, 1U }
        });

        CoarseStartMip = 1U;
    }

    // 3. 剩余粗粒度 Mip (CoarseStartMip .. MipCount - 1): 奇数尺寸安全 3x3 保守 Reverse-Z MIN 归约
    if (CoarseStartMip < MipCount)
    {
        if (EvenMipSteps > 0U)
        {
            InCmdList->BindPipeline(InCoarsePipeline);
            InCmdList->BindBindlessResources(InCoarsePipeline);
        }

        for (uint32_t Mip = CoarseStartMip; Mip < MipCount; ++Mip)
        {
            const uint32_t SrcW = std::max(1U, Width >> (Mip - 1U));
            const uint32_t SrcH = std::max(1U, Height >> (Mip - 1U));
            const uint32_t DstW = std::max(1U, Width >> Mip);
            const uint32_t DstH = std::max(1U, Height >> Mip);

            FHiZBuildPushConstants CoarsePC{};
            CoarsePC.SrcTexBindlessId = MipSampledSlots[Mip - 1U];
            CoarsePC.DstStorageSlot0 = MipStorageSlots[Mip];
            CoarsePC.SrcWidth = SrcW;
            CoarsePC.SrcHeight = SrcH;
            CoarsePC.DstWidth = DstW;
            CoarsePC.DstHeight = DstH;
            CoarsePC.Mode = 1U;
            CoarsePC.EvenMipSteps = 0U;

            InCmdList->PushConstants(0, sizeof(FHiZBuildPushConstants), &CoarsePC);
            if (bUseIndirect)
            {
                InCmdList->DispatchIndirect(InPostHiZDispatchBuf, IndirectEntryIdx * DISPATCH_INDIRECT_STRIDE_BYTES);
            }
            else
            {
                InCmdList->Dispatch((DstW + 7U) / 8U, (DstH + 7U) / 8U, 1U);
            }
            ++IndirectEntryIdx;

            InCmdList->ResourceBarrier({
                { HiZTexture.get(), ERHIResourceState::UnorderedAccess, TargetReadState, Mip, 1U }
            });
        }
    }

    CurrentState = TargetReadState;
    bHasValidHistory = true;

    InCmdList->EndDebugLabel();
}

void FHiZPyramid::Build(
    FRHICommandList* InCmdList,
    FRHITexture* InDepthTexture,
    FRHIPipeline* InFusedPipeline,
    FRHIPipeline* InCoarsePipeline,
    bool bInAllowFragmentSample)
{
    RecordBuildInternal(
        InCmdList,
        InDepthTexture,
        InFusedPipeline,
        InCoarsePipeline,
        nullptr,
        bInAllowFragmentSample);
}

void FHiZPyramid::BuildIndirect(
    FRHICommandList* InCmdList,
    FRHITexture* InDepthTexture,
    FRHIPipeline* InFusedPipeline,
    FRHIPipeline* InCoarsePipeline,
    FRHIBuffer* InPostHiZDispatchBuf,
    bool bInAllowFragmentSample)
{
    check(InPostHiZDispatchBuf != nullptr);
    RecordBuildInternal(
        InCmdList,
        InDepthTexture,
        InFusedPipeline,
        InCoarsePipeline,
        InPostHiZDispatchBuf,
        bInAllowFragmentSample);
}

void FHiZPyramid::Release()
{
    MipViews.clear();
    HiZTexture.reset();
    HiZMinSampler.reset();
    PointSampler.reset();

    Width = 0;
    Height = 0;
    MipCount = 0;
    EvenMipSteps = 0;
    bHasValidHistory = false;
    CurrentState = ERHIResourceState::Undefined;
    HiZMinSamplerSlot = INVALID_BINDLESS_SLOT;
    PointSamplerSlot = INVALID_BINDLESS_SLOT;
    FullChainSampledSlot = INVALID_BINDLESS_SLOT;
    DepthSampledSlot = INVALID_BINDLESS_SLOT;
    MipSampledSlots.clear();
    MipStorageSlots.clear();
}
