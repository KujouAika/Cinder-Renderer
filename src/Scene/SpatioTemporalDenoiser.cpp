#include "Scene/SpatioTemporalDenoiser.h"
#include "Core/Macro.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

namespace
{
    constexpr float TELEPORT_RESET_DISTANCE = 100.0f;

    // 是否属于需要执行完整 SVGF 时空降噪的可视化模式
    // (0=Shaded, 9=Gi, 11=DenoiserRaw, 12=DenoiserClean, 13=DenoiserSplit, 14=RtAo)
    bool NeedsDenoiserFiltering(uint32_t InVizMode)
    {
        return InVizMode == 0U ||
               InVizMode == 9U ||
               InVizMode == 11U ||
               InVizMode == 12U ||
               InVizMode == 13U ||
               InVizMode == 14U;
    }
}

void FSpatioTemporalDenoiser::Init(FRHIDevice& InDevice, uint32_t InWidth, uint32_t InHeight)
{
    if (bIsInitialized)
    {
        return;
    }

    NormalDepthStates.fill(ERHIResourceState::Undefined);
    HistoryIrradianceStates.fill(ERHIResourceState::Undefined);
    HistoryMomentsStates.fill(ERHIResourceState::Undefined);
    AtrousStates.fill(ERHIResourceState::Undefined);

    NormalDepthSampledSlots.fill(INVALID_BINDLESS_SLOT);
    HistoryIrradianceSampledSlots.fill(INVALID_BINDLESS_SLOT);
    HistoryIrradianceUavSlots.fill(INVALID_BINDLESS_SLOT);
    HistoryMomentsSampledSlots.fill(INVALID_BINDLESS_SLOT);
    HistoryMomentsUavSlots.fill(INVALID_BINDLESS_SLOT);
    AtrousSampledSlots.fill(INVALID_BINDLESS_SLOT);
    AtrousUavSlots.fill(INVALID_BINDLESS_SLOT);

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i)
    {
        DenoiserDataBuffers[i].Create(
            InDevice,
            1,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::CPUToGPU);
        const std::string BufName = "DenoiserDataBuffer_" + std::to_string(i);
        InDevice.SetResourceName(DenoiserDataBuffers[i].GetBuffer(), BufName.c_str());
    }

    CreatePipelines(InDevice);
    Resize(InDevice, InWidth, InHeight);

    bIsInitialized = true;
    std::cout << "SVGF 时空降噪子系统 (FSpatioTemporalDenoiser) 初始化成功: "
              << Width << "x" << Height
              << " (4-MRT R16G16B16A16_SFLOAT + Temporal + 3-Level A-Trous)" << std::endl;
}

void FSpatioTemporalDenoiser::CreatePipelines(FRHIDevice& InDevice)
{
    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "DenoiserTemporal.comp.spv";
        Desc.EntryPoint = "CSTemporalAccumulate";
        Desc.PushConstantSize = sizeof(FDenoiserPushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "DenoiserTemporalAccumulatePipeline";
        TemporalAccumulatePipeline = InDevice.CreateComputePipeline(Desc);
    }

    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "DenoiserATrous.comp.spv";
        Desc.EntryPoint = "CSATrousFilter";
        Desc.PushConstantSize = sizeof(FDenoiserPushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "DenoiserATrousFilterPipeline";
        ATrousFilterPipeline = InDevice.CreateComputePipeline(Desc);
    }

    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "DenoiserComposite.comp.spv";
        Desc.EntryPoint = "CSDenoiserComposite";
        Desc.PushConstantSize = sizeof(FDenoiserPushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "DenoiserCompositePipeline";
        CompositePipeline = InDevice.CreateComputePipeline(Desc);
    }
}

void FSpatioTemporalDenoiser::Resize(FRHIDevice& InDevice, uint32_t InWidth, uint32_t InHeight)
{
    if (InWidth == 0 || InHeight == 0)
    {
        return;
    }

    if (Width == InWidth && Height == InHeight && HdrDirectSpecTexture != nullptr)
    {
        return;
    }

    if (HdrDirectSpecTexture != nullptr)
    {
        InDevice.WaitUntilIdle();
        HdrDirectSpecTexture.reset();
        RawIndirectTexture.reset();
        GBufferDiffuseAlbedoTexture.reset();
        for (uint32_t i = 0; i < 2; ++i)
        {
            NormalDepthTextures[i].reset();
            HistoryIrradianceTextures[i].reset();
            HistoryMomentsTextures[i].reset();
            AtrousPingPongTextures[i].reset();
        }
    }

    Width = InWidth;
    Height = InHeight;
    bHasHistory = false;
    HistoryWriteIndex = 0;

    auto RegisterOrUpdateSampled = [&](uint32_t& InOutSlot, FRHITextureView* InView)
    {
        if (InOutSlot == INVALID_BINDLESS_SLOT)
        {
            InOutSlot = InDevice.RegisterBindlessTexture(InView);
        }
        else
        {
            InDevice.UpdateBindlessTexture(InOutSlot, InView);
        }
    };

    auto RegisterOrUpdateStorage = [&](uint32_t& InOutSlot, FRHITextureView* InView)
    {
        if (InOutSlot == INVALID_BINDLESS_SLOT)
        {
            InOutSlot = InDevice.RegisterBindlessStorageTexture(InView);
        }
        else
        {
            InDevice.UpdateBindlessStorageTexture(InOutSlot, InView);
        }
    };

    // 1. 4-MRT 渲染目标纹理 (RenderTarget | ShaderResource)
    FRHITextureDesc MrtDesc{};
    MrtDesc.Width = Width;
    MrtDesc.Height = Height;
    MrtDesc.MipLevels = 1;
    MrtDesc.Format = ERHIFormat::R16G16B16A16_SFLOAT;
    MrtDesc.Usage = ERHITextureUsage::RenderTarget | ERHITextureUsage::ShaderResource;
    MrtDesc.bTransient = false;

    HdrDirectSpecTexture = InDevice.CreateTexture(MrtDesc);
    InDevice.SetResourceName(HdrDirectSpecTexture.get(), "DenoiserDirectSpecTexture");
    DirectSpecState = ERHIResourceState::Undefined;
    RegisterOrUpdateSampled(DirectSpecSampledSlot, HdrDirectSpecTexture->GetDefaultView());

    RawIndirectTexture = InDevice.CreateTexture(MrtDesc);
    InDevice.SetResourceName(RawIndirectTexture.get(), "DenoiserRawIndirectTexture");
    RawIndirectState = ERHIResourceState::Undefined;
    RegisterOrUpdateSampled(RawIndirectSampledSlot, RawIndirectTexture->GetDefaultView());

    GBufferDiffuseAlbedoTexture = InDevice.CreateTexture(MrtDesc);
    InDevice.SetResourceName(GBufferDiffuseAlbedoTexture.get(), "DenoiserDiffuseAlbedoTexture");
    DiffuseAlbedoState = ERHIResourceState::Undefined;
    RegisterOrUpdateSampled(DiffuseAlbedoSampledSlot, GBufferDiffuseAlbedoTexture->GetDefaultView());

    for (uint32_t i = 0; i < 2; ++i)
    {
        NormalDepthTextures[i] = InDevice.CreateTexture(MrtDesc);
        const std::string Name = "DenoiserNormalDepth_" + std::to_string(i);
        InDevice.SetResourceName(NormalDepthTextures[i].get(), Name.c_str());
        NormalDepthStates[i] = ERHIResourceState::Undefined;
        RegisterOrUpdateSampled(NormalDepthSampledSlots[i], NormalDepthTextures[i]->GetDefaultView());
    }

    // 2. 时序历史与 À-Trous 乒乓滤波纹理 (ShaderResource | Storage)
    FRHITextureDesc StorageDesc{};
    StorageDesc.Width = Width;
    StorageDesc.Height = Height;
    StorageDesc.MipLevels = 1;
    StorageDesc.Format = ERHIFormat::R16G16B16A16_SFLOAT;
    StorageDesc.Usage = ERHITextureUsage::ShaderResource | ERHITextureUsage::Storage;
    StorageDesc.bTransient = false;

    for (uint32_t i = 0; i < 2; ++i)
    {
        HistoryIrradianceTextures[i] = InDevice.CreateTexture(StorageDesc);
        const std::string IrrName = "DenoiserHistoryIrradiance_" + std::to_string(i);
        InDevice.SetResourceName(HistoryIrradianceTextures[i].get(), IrrName.c_str());
        HistoryIrradianceStates[i] = ERHIResourceState::Undefined;
        RegisterOrUpdateSampled(HistoryIrradianceSampledSlots[i], HistoryIrradianceTextures[i]->GetDefaultView());
        RegisterOrUpdateStorage(HistoryIrradianceUavSlots[i], HistoryIrradianceTextures[i]->GetDefaultView());

        HistoryMomentsTextures[i] = InDevice.CreateTexture(StorageDesc);
        const std::string MomName = "DenoiserHistoryMoments_" + std::to_string(i);
        InDevice.SetResourceName(HistoryMomentsTextures[i].get(), MomName.c_str());
        HistoryMomentsStates[i] = ERHIResourceState::Undefined;
        RegisterOrUpdateSampled(HistoryMomentsSampledSlots[i], HistoryMomentsTextures[i]->GetDefaultView());
        RegisterOrUpdateStorage(HistoryMomentsUavSlots[i], HistoryMomentsTextures[i]->GetDefaultView());

        AtrousPingPongTextures[i] = InDevice.CreateTexture(StorageDesc);
        const std::string AtrousName = "DenoiserAtrousPingPong_" + std::to_string(i);
        InDevice.SetResourceName(AtrousPingPongTextures[i].get(), AtrousName.c_str());
        AtrousStates[i] = ERHIResourceState::Undefined;
        RegisterOrUpdateSampled(AtrousSampledSlots[i], AtrousPingPongTextures[i]->GetDefaultView());
        RegisterOrUpdateStorage(AtrousUavSlots[i], AtrousPingPongTextures[i]->GetDefaultView());
    }
}

void FSpatioTemporalDenoiser::Release()
{
    CompositePipeline.reset();
    ATrousFilterPipeline.reset();
    TemporalAccumulatePipeline.reset();

    for (auto& Buf : DenoiserDataBuffers)
    {
        Buf.Reset();
    }

    HdrDirectSpecTexture.reset();
    RawIndirectTexture.reset();
    GBufferDiffuseAlbedoTexture.reset();
    for (uint32_t i = 0; i < 2; ++i)
    {
        NormalDepthTextures[i].reset();
        HistoryIrradianceTextures[i].reset();
        HistoryMomentsTextures[i].reset();
        AtrousPingPongTextures[i].reset();
    }

    DirectSpecState = ERHIResourceState::Undefined;
    RawIndirectState = ERHIResourceState::Undefined;
    DiffuseAlbedoState = ERHIResourceState::Undefined;
    NormalDepthStates.fill(ERHIResourceState::Undefined);
    HistoryIrradianceStates.fill(ERHIResourceState::Undefined);
    HistoryMomentsStates.fill(ERHIResourceState::Undefined);
    AtrousStates.fill(ERHIResourceState::Undefined);

    DirectSpecSampledSlot = INVALID_BINDLESS_SLOT;
    RawIndirectSampledSlot = INVALID_BINDLESS_SLOT;
    DiffuseAlbedoSampledSlot = INVALID_BINDLESS_SLOT;
    NormalDepthSampledSlots.fill(INVALID_BINDLESS_SLOT);
    HistoryIrradianceSampledSlots.fill(INVALID_BINDLESS_SLOT);
    HistoryIrradianceUavSlots.fill(INVALID_BINDLESS_SLOT);
    HistoryMomentsSampledSlots.fill(INVALID_BINDLESS_SLOT);
    HistoryMomentsUavSlots.fill(INVALID_BINDLESS_SLOT);
    AtrousSampledSlots.fill(INVALID_BINDLESS_SLOT);
    AtrousUavSlots.fill(INVALID_BINDLESS_SLOT);

    Width = 0;
    Height = 0;
    HistoryWriteIndex = 0;
    bHasHistory = false;
    bIsInitialized = false;
}

void FSpatioTemporalDenoiser::UpdateFrameData(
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
    uint32_t InHdrColorUavBindlessSlot)
{
    check(bIsInitialized);

    // 极大距离瞬移时主动清空历史；中等跨度切换（如 --test-disocclusion）由片元级深度/法线拒绝自动处理
    if (bHasHistory && glm::length(InCameraPos - InPrevCameraPos) > TELEPORT_RESET_DISTANCE)
    {
        bHasHistory = false;
    }

    const uint32_t WriteSlot = HistoryWriteIndex;
    const uint32_t ReadSlot = 1U - WriteSlot;

    FGpuDenoiserData Data{};
    Data.InvViewProjMatrix = InInvViewProj;
    Data.PrevViewProjMatrix = InPrevViewProj;
    Data.CameraPosAndNearZ = glm::vec4(InCameraPos, InNearZ);
    Data.PrevCameraPosAndFarZ = glm::vec4(InPrevCameraPos, InFarZ);
    Data.ScreenWidth = Width;
    Data.ScreenHeight = Height;
    Data.bHistoryValid = (bHasHistory && bInEnableDenoiser) ? 1U : 0U;
    Data.VizMode = InVizMode;
    Data.bEnableDenoiser = bInEnableDenoiser ? 1U : 0U;
    Data.DepthTexId = InDepthTexBindlessSlot;
    Data.DirectSpecTexId = DirectSpecSampledSlot;
    Data.RawIndirectTexId = RawIndirectSampledSlot;
    Data.DiffuseAlbedoTexId = DiffuseAlbedoSampledSlot;
    Data.CurNormalDepthTexId = NormalDepthSampledSlots[WriteSlot];
    Data.PrevNormalDepthTexId = NormalDepthSampledSlots[ReadSlot];
    Data.PrevHistoryIrradTexId = HistoryIrradianceSampledSlots[ReadSlot];
    Data.PrevHistoryMomentsTexId = HistoryMomentsSampledSlots[ReadSlot];
    Data.CurHistoryIrradUavId = HistoryIrradianceUavSlots[WriteSlot];
    Data.CurHistoryMomentsUavId = HistoryMomentsUavSlots[WriteSlot];
    Data.AtrousPingTexId = AtrousSampledSlots[0];
    Data.AtrousPongTexId = AtrousSampledSlots[1];
    Data.AtrousPingUavId = AtrousUavSlots[0];
    Data.AtrousPongUavId = AtrousUavSlots[1];
    Data.HdrColorUavId = InHdrColorUavBindlessSlot;

    DenoiserDataBuffers[InFrameSlot].Update(Data);
}

void FSpatioTemporalDenoiser::TransitionMrtForWrite(FRHICommandList* InCmdList)
{
    check(bIsInitialized);
    check(InCmdList != nullptr);

    const uint32_t WriteSlot = HistoryWriteIndex;

    InCmdList->ResourceBarrier({
        { HdrDirectSpecTexture.get(),          DirectSpecState,              ERHIResourceState::ColorAttachment },
        { RawIndirectTexture.get(),            RawIndirectState,             ERHIResourceState::ColorAttachment },
        { NormalDepthTextures[WriteSlot].get(), NormalDepthStates[WriteSlot], ERHIResourceState::ColorAttachment },
        { GBufferDiffuseAlbedoTexture.get(),   DiffuseAlbedoState,           ERHIResourceState::ColorAttachment }
    });

    DirectSpecState = ERHIResourceState::ColorAttachment;
    RawIndirectState = ERHIResourceState::ColorAttachment;
    NormalDepthStates[WriteSlot] = ERHIResourceState::ColorAttachment;
    DiffuseAlbedoState = ERHIResourceState::ColorAttachment;
}

std::array<FRHITextureView*, FSpatioTemporalDenoiser::MRT_ATTACHMENT_COUNT> FSpatioTemporalDenoiser::GetMrtViews() const
{
    check(bIsInitialized);
    const uint32_t WriteSlot = HistoryWriteIndex;
    return {
        HdrDirectSpecTexture->GetDefaultView(),
        RawIndirectTexture->GetDefaultView(),
        NormalDepthTextures[WriteSlot]->GetDefaultView(),
        GBufferDiffuseAlbedoTexture->GetDefaultView()
    };
}

void FSpatioTemporalDenoiser::RecordDenoiseAndCompositePass(
    FRHICommandList* InCmdList,
    uint32_t InFrameSlot,
    FRHITexture* InDepthTexture,
    ERHIResourceState& InOutDepthState,
    FRHITexture* InHdrColorTexture,
    ERHIResourceState& InOutHdrColorState,
    uint32_t InVizMode,
    bool bInEnableDenoiser,
    bool bInManagedByRenderGraph)
{
    check(bIsInitialized);
    check(InCmdList != nullptr);
    check(InDepthTexture != nullptr && InHdrColorTexture != nullptr);

    if (Width == 0 || Height == 0)
    {
        return;
    }

    const uint32_t WriteSlot = HistoryWriteIndex;
    const uint32_t ReadSlot = 1U - WriteSlot;
    const uint32_t GroupX = (Width + 7U) / 8U;
    const uint32_t GroupY = (Height + 7U) / 8U;

    const bool bRunFullDenoiser = bInEnableDenoiser && NeedsDenoiserFiltering(InVizMode);

    InCmdList->BeginGpuTimestamp("Denoiser");
    InCmdList->BeginDebugLabel("SvgfSpatioTemporalDenoiserPass");

    if (bRunFullDenoiser)
    {
        // =====================================================================
        // Pass 1: CSTemporalAccumulate (运动向量重投影 + 2x2 去遮挡拒绝 + 矩方差)
        // =====================================================================
        {
            std::vector<FRHITextureBarrier> TemporalBarriers;
            TemporalBarriers.reserve(9);

            TemporalBarriers.push_back({ RawIndirectTexture.get(), RawIndirectState, ERHIResourceState::ComputeShaderResource });
            RawIndirectState = ERHIResourceState::ComputeShaderResource;

            TemporalBarriers.push_back({ NormalDepthTextures[WriteSlot].get(), NormalDepthStates[WriteSlot], ERHIResourceState::ComputeShaderResource });
            NormalDepthStates[WriteSlot] = ERHIResourceState::ComputeShaderResource;

            if (InOutDepthState != ERHIResourceState::ComputeShaderResource)
            {
                TemporalBarriers.push_back({ InDepthTexture, InOutDepthState, ERHIResourceState::ComputeShaderResource });
                InOutDepthState = ERHIResourceState::ComputeShaderResource;
            }

            // 确保历史读槽在首帧或 Resize 后也处于合法 SHADER_READ_ONLY_OPTIMAL 布局（Sync2 零告警）
            if (NormalDepthStates[ReadSlot] != ERHIResourceState::ComputeShaderResource)
            {
                TemporalBarriers.push_back({ NormalDepthTextures[ReadSlot].get(), NormalDepthStates[ReadSlot], ERHIResourceState::ComputeShaderResource });
                NormalDepthStates[ReadSlot] = ERHIResourceState::ComputeShaderResource;
            }
            if (HistoryIrradianceStates[ReadSlot] != ERHIResourceState::ComputeShaderResource)
            {
                TemporalBarriers.push_back({ HistoryIrradianceTextures[ReadSlot].get(), HistoryIrradianceStates[ReadSlot], ERHIResourceState::ComputeShaderResource });
                HistoryIrradianceStates[ReadSlot] = ERHIResourceState::ComputeShaderResource;
            }
            if (HistoryMomentsStates[ReadSlot] != ERHIResourceState::ComputeShaderResource)
            {
                TemporalBarriers.push_back({ HistoryMomentsTextures[ReadSlot].get(), HistoryMomentsStates[ReadSlot], ERHIResourceState::ComputeShaderResource });
                HistoryMomentsStates[ReadSlot] = ERHIResourceState::ComputeShaderResource;
            }

            TemporalBarriers.push_back({ HistoryIrradianceTextures[WriteSlot].get(), HistoryIrradianceStates[WriteSlot], ERHIResourceState::UnorderedAccess });
            HistoryIrradianceStates[WriteSlot] = ERHIResourceState::UnorderedAccess;

            TemporalBarriers.push_back({ HistoryMomentsTextures[WriteSlot].get(), HistoryMomentsStates[WriteSlot], ERHIResourceState::UnorderedAccess });
            HistoryMomentsStates[WriteSlot] = ERHIResourceState::UnorderedAccess;

            TemporalBarriers.push_back({ AtrousPingPongTextures[0].get(), AtrousStates[0], ERHIResourceState::UnorderedAccess });
            AtrousStates[0] = ERHIResourceState::UnorderedAccess;

            InCmdList->ResourceBarrier(TemporalBarriers);

            InCmdList->BeginDebugLabel("SvgfTemporalAccumulatePass");
            InCmdList->BindPipeline(TemporalAccumulatePipeline.get());
            InCmdList->BindBindlessResources(TemporalAccumulatePipeline.get());

            FDenoiserPushConstants TemporalPC{};
            TemporalPC.DenoiserDataAddr = DenoiserDataBuffers[InFrameSlot].GetGpuPtr();
            TemporalPC.StepWidth = 1U;
            TemporalPC.SrcAtrousIndex = 0U;
            TemporalPC.DstAtrousIndex = 0U;
            InCmdList->PushConstants(0, sizeof(FDenoiserPushConstants), &TemporalPC);
            InCmdList->Dispatch(GroupX, GroupY, 1U);
            InCmdList->EndDebugLabel();
        }

        // =====================================================================
        // Pass 2: CSATrousFilter (3 级方差引导保边小波滤波: Step = 1, 2, 4)
        //   Ping(0) -> Pong(1) -> Ping(0) -> Pong(1)
        // =====================================================================
        {
            InCmdList->BeginDebugLabel("SvgfATrousWavelet3LevelPass");
            InCmdList->BindPipeline(ATrousFilterPipeline.get());
            InCmdList->BindBindlessResources(ATrousFilterPipeline.get());

            static constexpr std::array<uint32_t, 3> StepWidths = { 1U, 2U, 4U };
            for (uint32_t Iter = 0; Iter < 3U; ++Iter)
            {
                const uint32_t SrcIdx = Iter & 1U;
                const uint32_t DstIdx = 1U - SrcIdx;

                InCmdList->ResourceBarrier({
                    { AtrousPingPongTextures[SrcIdx].get(), AtrousStates[SrcIdx], ERHIResourceState::ComputeShaderResource },
                    { AtrousPingPongTextures[DstIdx].get(), AtrousStates[DstIdx], ERHIResourceState::UnorderedAccess }
                });
                AtrousStates[SrcIdx] = ERHIResourceState::ComputeShaderResource;
                AtrousStates[DstIdx] = ERHIResourceState::UnorderedAccess;

                FDenoiserPushConstants AtrousPC{};
                AtrousPC.DenoiserDataAddr = DenoiserDataBuffers[InFrameSlot].GetGpuPtr();
                AtrousPC.StepWidth = StepWidths[Iter];
                AtrousPC.SrcAtrousIndex = SrcIdx;
                AtrousPC.DstAtrousIndex = DstIdx;
                InCmdList->PushConstants(0, sizeof(FDenoiserPushConstants), &AtrousPC);
                InCmdList->Dispatch(GroupX, GroupY, 1U);
            }

            InCmdList->EndDebugLabel();
        }
    }

    // =========================================================================
    // Pass 3: CSDenoiserComposite (反照率重调制 / 调试可视化合成 -> HdrColorTexture UAV)
    // =========================================================================
    {
        std::vector<FRHITextureBarrier> CompositeBarriers;
        CompositeBarriers.reserve(6);

        CompositeBarriers.push_back({ HdrDirectSpecTexture.get(), DirectSpecState, ERHIResourceState::ComputeShaderResource });
        DirectSpecState = ERHIResourceState::ComputeShaderResource;

        CompositeBarriers.push_back({ GBufferDiffuseAlbedoTexture.get(), DiffuseAlbedoState, ERHIResourceState::ComputeShaderResource });
        DiffuseAlbedoState = ERHIResourceState::ComputeShaderResource;

        if (RawIndirectState != ERHIResourceState::ComputeShaderResource)
        {
            CompositeBarriers.push_back({ RawIndirectTexture.get(), RawIndirectState, ERHIResourceState::ComputeShaderResource });
            RawIndirectState = ERHIResourceState::ComputeShaderResource;
        }
        if (NormalDepthStates[WriteSlot] != ERHIResourceState::ComputeShaderResource)
        {
            CompositeBarriers.push_back({ NormalDepthTextures[WriteSlot].get(), NormalDepthStates[WriteSlot], ERHIResourceState::ComputeShaderResource });
            NormalDepthStates[WriteSlot] = ERHIResourceState::ComputeShaderResource;
        }
        if (bRunFullDenoiser)
        {
            CompositeBarriers.push_back({ AtrousPingPongTextures[1].get(), AtrousStates[1], ERHIResourceState::ComputeShaderResource });
            AtrousStates[1] = ERHIResourceState::ComputeShaderResource;
        }
        else if (AtrousStates[1] != ERHIResourceState::ComputeShaderResource)
        {
            CompositeBarriers.push_back({ AtrousPingPongTextures[1].get(), AtrousStates[1], ERHIResourceState::ComputeShaderResource });
            AtrousStates[1] = ERHIResourceState::ComputeShaderResource;
        }

        if (!bInManagedByRenderGraph)
        {
            CompositeBarriers.push_back({ InHdrColorTexture, InOutHdrColorState, ERHIResourceState::UnorderedAccess });
            InOutHdrColorState = ERHIResourceState::UnorderedAccess;
        }

        InCmdList->ResourceBarrier(CompositeBarriers);

        InCmdList->BeginDebugLabel("SvgfDenoiserCompositePass");
        InCmdList->BindPipeline(CompositePipeline.get());
        InCmdList->BindBindlessResources(CompositePipeline.get());

        FDenoiserPushConstants CompPC{};
        CompPC.DenoiserDataAddr = DenoiserDataBuffers[InFrameSlot].GetGpuPtr();
        CompPC.StepWidth = 1U;
        CompPC.SrcAtrousIndex = 1U;
        CompPC.DstAtrousIndex = 1U;
        CompPC.PassFlags = bRunFullDenoiser ? 1U : 0U;
        InCmdList->PushConstants(0, sizeof(FDenoiserPushConstants), &CompPC);
        InCmdList->Dispatch(GroupX, GroupY, 1U);
        InCmdList->EndDebugLabel();
    }

    InCmdList->EndDebugLabel();
    InCmdList->EndGpuTimestamp("Denoiser");

    if (bRunFullDenoiser)
    {
        bHasHistory = true;
        HistoryWriteIndex = 1U - HistoryWriteIndex;
    }
    else
    {
        bHasHistory = false;
    }
}
