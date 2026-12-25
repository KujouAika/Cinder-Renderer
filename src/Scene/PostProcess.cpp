#include "Scene/PostProcess.h"
#include "Core/Macro.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <string>

void FPostProcess::Init(
    FRHIDevice& InDevice,
    uint32_t InWidth,
    uint32_t InHeight,
    ERHIFormat InSwapchainFormat,
    ERHIShaderLang InShaderLang)
{
    if (bIsInitialized)
    {
        return;
    }

    BloomMipStates.fill(ERHIResourceState::Undefined);
    BloomSampledSlots.fill(INVALID_BINDLESS_SLOT);
    BloomUavSlots.fill(INVALID_BINDLESS_SLOT);
    BloomWidths.fill(0);
    BloomHeights.fill(0);

    // 线性 ClampToEdge 采样器（供 Bloom 金字塔降/升采样及全屏 ToneMap 采样）
    FRHISamplerDesc SamplerDesc{};
    SamplerDesc.MagFilter = ERHISamplerFilter::Linear;
    SamplerDesc.MinFilter = ERHISamplerFilter::Linear;
    SamplerDesc.MipmapMode = ERHISamplerFilter::Nearest;
    SamplerDesc.AddressModeU = ERHISamplerAddressMode::ClampToEdge;
    SamplerDesc.AddressModeV = ERHISamplerAddressMode::ClampToEdge;
    SamplerDesc.AddressModeW = ERHISamplerAddressMode::ClampToEdge;
    SamplerDesc.MinLod = 0.0f;
    SamplerDesc.MaxLod = 0.0f;

    LinearClampSampler = InDevice.CreateSampler(SamplerDesc);
    InDevice.SetResourceName(LinearClampSampler.get(), "PostProcessLinearClampSampler");
    LinearClampSamplerId = InDevice.RegisterBindlessSampler(LinearClampSampler.get());

    CreatePipelines(InDevice, InSwapchainFormat, InShaderLang);
    Resize(InDevice, InWidth, InHeight);

    bIsInitialized = true;
    std::cout << "HDR 后处理与 Dual-Kawase Bloom 子系统初始化完成: "
              << BLOOM_MIP_COUNT << "-Level Pyramid ("
              << BloomWidths[0] << "x" << BloomHeights[0]
              << " .. " << BloomWidths[BLOOM_MIP_COUNT - 1] << "x" << BloomHeights[BLOOM_MIP_COUNT - 1]
              << ")" << std::endl;
}

void FPostProcess::CreatePipelines(FRHIDevice& InDevice, ERHIFormat InSwapchainFormat, ERHIShaderLang InShaderLang)
{
    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "PostProcessBloomDownsample.comp.spv";
        Desc.EntryPoint = "CSBloomDownsample";
        Desc.PushConstantSize = sizeof(FBloomPushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "BloomDownsampleComputePipeline";
        BloomDownsamplePipeline = InDevice.CreateComputePipeline(Desc);
    }

    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "PostProcessBloomUpsample.comp.spv";
        Desc.EntryPoint = "CSBloomUpsample";
        Desc.PushConstantSize = sizeof(FBloomPushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "BloomUpsampleComputePipeline";
        BloomUpsamplePipeline = InDevice.CreateComputePipeline(Desc);
    }

    {
        const bool bUseSlang = (InShaderLang == ERHIShaderLang::Slang);
        FRHIGraphicsPipelineDesc Desc{};
        Desc.VertexShaderPath = bUseSlang ? "PostProcessToneMap.slang.vert.spv" : "PostProcessToneMap.vert.spv";
        Desc.VertexEntryPoint = "VSMain";
        Desc.FragmentShaderPath = bUseSlang ? "PostProcessToneMap.slang.frag.spv" : "PostProcessToneMap.frag.spv";
        Desc.FragmentEntryPoint = "PSMain";
        Desc.ColorAttachmentFormats = { InSwapchainFormat };
        Desc.DepthAttachmentFormat = ERHIFormat::Undefined;
        Desc.CullMode = ERHICullMode::None;
        Desc.FrontFace = ERHIFrontFace::CounterClockwise;
        Desc.bDepthTest = false;
        Desc.bDepthWrite = false;
        Desc.bBlendEnable = false;
        Desc.bUseBindlessLayout = true;
        Desc.PushConstantSize = sizeof(FToneMapPushConstants);
        Desc.PushConstantStages = ERHIShaderStage::All;
        Desc.DebugName = bUseSlang ? "PostProcessToneMapSlangPipeline" : "PostProcessToneMapGraphicsPipeline";
        ToneMapPipeline = InDevice.CreateGraphicsPipeline(Desc);
    }
}

void FPostProcess::Resize(FRHIDevice& InDevice, uint32_t InWidth, uint32_t InHeight)
{
    if (InWidth == 0 || InHeight == 0)
    {
        return;
    }

    if (BaseWidth == InWidth && BaseHeight == InHeight && BloomMips[0] != nullptr)
    {
        return;
    }

    if (BloomMips[0] != nullptr)
    {
        InDevice.WaitUntilIdle();
        for (auto& Tex : BloomMips)
        {
            Tex.reset();
        }
    }

    BaseWidth = InWidth;
    BaseHeight = InHeight;

    uint32_t MipW = std::max(InWidth / 2U, 1U);
    uint32_t MipH = std::max(InHeight / 2U, 1U);

    for (uint32_t i = 0; i < BLOOM_MIP_COUNT; ++i)
    {
        BloomWidths[i] = MipW;
        BloomHeights[i] = MipH;

        FRHITextureDesc Desc{};
        Desc.Width = MipW;
        Desc.Height = MipH;
        Desc.MipLevels = 1;
        Desc.Format = ERHIFormat::R16G16B16A16_SFLOAT;
        Desc.Usage = ERHITextureUsage::ShaderResource | ERHITextureUsage::Storage;
        Desc.bTransient = false;

        BloomMips[i] = InDevice.CreateTexture(Desc);
        const std::string Name = "BloomMip_" + std::to_string(i);
        InDevice.SetResourceName(BloomMips[i].get(), Name.c_str());
        BloomMipStates[i] = ERHIResourceState::Undefined;

        // 首次注册槽位，后续 Resize 原地 Update（零 Bindless 槽位泄漏）
        if (BloomSampledSlots[i] == INVALID_BINDLESS_SLOT)
        {
            BloomSampledSlots[i] = InDevice.RegisterBindlessTexture(BloomMips[i]->GetDefaultView());
        }
        else
        {
            InDevice.UpdateBindlessTexture(BloomSampledSlots[i], BloomMips[i]->GetDefaultView());
        }

        if (BloomUavSlots[i] == INVALID_BINDLESS_SLOT)
        {
            BloomUavSlots[i] = InDevice.RegisterBindlessStorageTexture(BloomMips[i]->GetDefaultView());
        }
        else
        {
            InDevice.UpdateBindlessStorageTexture(BloomUavSlots[i], BloomMips[i]->GetDefaultView());
        }

        MipW = std::max(MipW / 2U, 1U);
        MipH = std::max(MipH / 2U, 1U);
    }
}

void FPostProcess::Release()
{
    ToneMapPipeline.reset();
    BloomUpsamplePipeline.reset();
    BloomDownsamplePipeline.reset();
    LinearClampSampler.reset();
    LinearClampSamplerId = INVALID_BINDLESS_SLOT;

    for (uint32_t i = 0; i < BLOOM_MIP_COUNT; ++i)
    {
        BloomMips[i].reset();
        BloomMipStates[i] = ERHIResourceState::Undefined;
        BloomSampledSlots[i] = INVALID_BINDLESS_SLOT;
        BloomUavSlots[i] = INVALID_BINDLESS_SLOT;
        BloomWidths[i] = 0;
        BloomHeights[i] = 0;
    }

    BaseWidth = 0;
    BaseHeight = 0;
    bIsInitialized = false;
}

void FPostProcess::RecordPass(
    FRHICommandList* InCmdList,
    FRHITexture* InHdrColorTexture,
    ERHIResourceState& InOutHdrColorState,
    uint32_t InHdrColorSampledSlot,
    FRHISwapchain* InSwapchain,
    const FPostProcessParams& InParams)
{
    check(bIsInitialized);
    check(InCmdList != nullptr && InHdrColorTexture != nullptr && InSwapchain != nullptr);

    const FRHIExtent2D Extent = InSwapchain->GetExtent();
    if (Extent.Width == 0 || Extent.Height == 0)
    {
        return;
    }

    const bool bRunBloom =
        InParams.bBloomEnabled &&
        (InParams.VizMode == 0U) &&
        (InParams.BloomIntensity > 1e-5f);

    InCmdList->BeginGpuTimestamp("PostProcess");
    InCmdList->BeginDebugLabel("HdrPostProcessPass");

    // 1. 转换 HdrColorTexture 至目标只读状态
    const ERHIResourceState TargetHdrReadState = bRunBloom
        ? ERHIResourceState::ComputeAndFragmentResource
        : ERHIResourceState::ShaderResource;

    if (InOutHdrColorState != TargetHdrReadState)
    {
        InCmdList->ResourceBarrier({
            { InHdrColorTexture, InOutHdrColorState, TargetHdrReadState }
        });
        InOutHdrColorState = TargetHdrReadState;
    }

    // 2. 5 级 Dual-Kawase HDR Bloom（仅在 Shaded 模式且开启 Bloom 时执行）
    if (bRunBloom)
    {
        InCmdList->BeginDebugLabel("DualKawaseBloomPass");

        // 2a. 降采样链: HdrColor -> Mip 0 (13-Tap Karis + Soft-Knee), Mip 0->1->2->3->4 (Dual-Kawase 5-Tap)
        InCmdList->BindPipeline(BloomDownsamplePipeline.get());
        InCmdList->BindBindlessResources(BloomDownsamplePipeline.get());

        for (uint32_t i = 0; i < BLOOM_MIP_COUNT; ++i)
        {
            InCmdList->ResourceBarrier({
                { BloomMips[i].get(), BloomMipStates[i], ERHIResourceState::UnorderedAccess }
            });
            BloomMipStates[i] = ERHIResourceState::UnorderedAccess;

            const uint32_t SrcW = (i == 0U) ? Extent.Width : BloomWidths[i - 1U];
            const uint32_t SrcH = (i == 0U) ? Extent.Height : BloomHeights[i - 1U];

            FBloomPushConstants PC{};
            PC.SrcTexBindlessId = (i == 0U) ? InHdrColorSampledSlot : BloomSampledSlots[i - 1U];
            PC.DstUavBindlessId = BloomUavSlots[i];
            PC.LinearSamplerId = LinearClampSamplerId;
            PC.MipIndex = i;
            PC.DstWidth = BloomWidths[i];
            PC.DstHeight = BloomHeights[i];
            PC.InvSrcWidth = 1.0f / static_cast<float>(std::max(SrcW, 1U));
            PC.InvSrcHeight = 1.0f / static_cast<float>(std::max(SrcH, 1U));
            PC.Threshold = InParams.BloomThreshold;
            PC.Knee = InParams.BloomKnee;

            InCmdList->PushConstants(0, sizeof(FBloomPushConstants), &PC);
            InCmdList->Dispatch(
                (BloomWidths[i] + 7U) / 8U,
                (BloomHeights[i] + 7U) / 8U,
                1U);

            InCmdList->ResourceBarrier({
                { BloomMips[i].get(), BloomMipStates[i], ERHIResourceState::ComputeShaderResource }
            });
            BloomMipStates[i] = ERHIResourceState::ComputeShaderResource;
        }

        // 2b. 升采样链: Mip 4 -> 3 -> 2 -> 1 -> 0 (Dual-Kawase 8-Tap 帐篷滤镜逐级叠加)
        InCmdList->BindPipeline(BloomUpsamplePipeline.get());
        InCmdList->BindBindlessResources(BloomUpsamplePipeline.get());

        for (int DstMip = static_cast<int>(BLOOM_MIP_COUNT) - 2; DstMip >= 0; --DstMip)
        {
            const uint32_t DstIdx = static_cast<uint32_t>(DstMip);
            const uint32_t SrcIdx = DstIdx + 1U;

            InCmdList->ResourceBarrier({
                { BloomMips[DstIdx].get(), BloomMipStates[DstIdx], ERHIResourceState::UnorderedAccess }
            });
            BloomMipStates[DstIdx] = ERHIResourceState::UnorderedAccess;

            FBloomPushConstants PC{};
            PC.SrcTexBindlessId = BloomSampledSlots[SrcIdx];
            PC.DstUavBindlessId = BloomUavSlots[DstIdx];
            PC.LinearSamplerId = LinearClampSamplerId;
            PC.MipIndex = DstIdx;
            PC.DstWidth = BloomWidths[DstIdx];
            PC.DstHeight = BloomHeights[DstIdx];
            PC.InvSrcWidth = 1.0f / static_cast<float>(std::max(BloomWidths[SrcIdx], 1U));
            PC.InvSrcHeight = 1.0f / static_cast<float>(std::max(BloomHeights[SrcIdx], 1U));
            PC.Threshold = 1.0f;
            PC.Knee = 0.0f;

            InCmdList->PushConstants(0, sizeof(FBloomPushConstants), &PC);
            InCmdList->Dispatch(
                (BloomWidths[DstIdx] + 7U) / 8U,
                (BloomHeights[DstIdx] + 7U) / 8U,
                1U);

            const ERHIResourceState NextState = (DstIdx == 0U)
                ? ERHIResourceState::ShaderResource
                : ERHIResourceState::ComputeShaderResource;
            InCmdList->ResourceBarrier({
                { BloomMips[DstIdx].get(), BloomMipStates[DstIdx], NextState }
            });
            BloomMipStates[DstIdx] = NextState;
        }

        InCmdList->EndDebugLabel();
    }

    // 3. 全屏色调映射与输出编码 Pass -> Swapchain
    {
        uint32_t OutputEncodingMode = 0U; // 0 = 硬件 sRGB
        if (InSwapchain->IsHdr10Active())
        {
            OutputEncodingMode = 2U;      // 2 = HDR10 ST2084 PQ Rec.2020
        }
        else if (!InSwapchain->IsSrgbFormat())
        {
            OutputEncodingMode = 1U;      // 1 = 10-bit / 非 sRGB 手动 sRGB 编码
        }

        FRHIColorAttachment ColorAttachment{};
        ColorAttachment.TextureView = InSwapchain->GetCurrentTextureView();
        ColorAttachment.LoadOp = ERHILoadOp::DontCare;
        ColorAttachment.StoreOp = ERHIStoreOp::Store;

        FRHIRenderingInfo RenderingInfo{};
        RenderingInfo.RenderArea = { 0, 0, Extent.Width, Extent.Height };
        RenderingInfo.LayerCount = 1;
        RenderingInfo.ColorAttachments = &ColorAttachment;
        RenderingInfo.ColorAttachmentCount = 1;
        RenderingInfo.DepthAttachment = nullptr;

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

        InCmdList->BeginDebugLabel("ToneMappingOutputPass");
        InCmdList->BeginRendering(RenderingInfo);
        InCmdList->SetViewport(Viewport);
        InCmdList->SetScissor(Scissor);

        InCmdList->BindPipeline(ToneMapPipeline.get());
        InCmdList->BindBindlessResources(ToneMapPipeline.get());

        FToneMapPushConstants PC{};
        PC.HdrColorTexId = InHdrColorSampledSlot;
        PC.BloomTexId = BloomSampledSlots[0];
        PC.LinearSamplerId = LinearClampSamplerId;
        PC.ToneMapper = static_cast<uint32_t>(InParams.ToneMapper);
        PC.OutputEncodingMode = OutputEncodingMode;
        PC.bEnableBloom = bRunBloom ? 1U : 0U;
        PC.Exposure = std::exp2(InParams.ExposureEv);
        PC.BloomIntensity = InParams.BloomIntensity;
        PC.PaperWhiteNits = InParams.PaperWhiteNits;
        PC.PeakLuminanceNits = InParams.PeakLuminanceNits;
        PC.VizMode = InParams.VizMode;

        InCmdList->PushConstants(0, sizeof(FToneMapPushConstants), &PC);
        InCmdList->Draw(3U, 1U, 0U, 0U);

        InCmdList->EndRendering();
        InCmdList->EndDebugLabel();
    }

    InCmdList->EndDebugLabel();
    InCmdList->EndGpuTimestamp("PostProcess");
}
