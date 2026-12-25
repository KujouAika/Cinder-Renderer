#include "Scene/SkyAtmosphere.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <glm/gtc/matrix_inverse.hpp>

namespace
{
    float RaySphereIntersectTop(float InRadiusKm, float InCosZenith, float InTopRadiusKm)
    {
        const float Disc = InRadiusKm * InRadiusKm * (InCosZenith * InCosZenith - 1.0f) + InTopRadiusKm * InTopRadiusKm;
        return std::max(0.0f, -InRadiusKm * InCosZenith + std::sqrt(std::max(Disc, 0.0f)));
    }
}

void FSkyAtmosphere::Init(FRHIDevice& InDevice)
{
    if (bIsInitialized)
    {
        return;
    }

    auto CreateLutTexture = [&](
        uint32_t InWidth,
        uint32_t InHeight,
        const char* InName,
        uint32_t& OutSampledId,
        uint32_t& OutUavId) -> std::unique_ptr<FRHITexture>
    {
        FRHITextureDesc Desc{};
        Desc.Width = InWidth;
        Desc.Height = InHeight;
        Desc.MipLevels = 1;
        Desc.Format = ERHIFormat::R16G16B16A16_SFLOAT;
        Desc.Usage = ERHITextureUsage::ShaderResource | ERHITextureUsage::Storage;
        Desc.bTransient = false;
        Desc.bConcurrentQueueAccess = true;

        auto Tex = InDevice.CreateTexture(Desc);
        InDevice.SetResourceName(Tex.get(), InName);
        OutSampledId = InDevice.RegisterBindlessTexture(Tex->GetDefaultView());
        OutUavId = InDevice.RegisterBindlessStorageTexture(Tex->GetDefaultView());
        return Tex;
    };

    TransmittanceLut = CreateLutTexture(
        TRANSMITTANCE_WIDTH, TRANSMITTANCE_HEIGHT, "SkyTransmittanceLUT",
        TransmittanceTexId, TransmittanceUavId);
    MultiScatterLut = CreateLutTexture(
        MULTISCATTER_SIZE, MULTISCATTER_SIZE, "SkyMultiScatteringLUT",
        MultiScatterTexId, MultiScatterUavId);
    SkyViewLut = CreateLutTexture(
        SKYVIEW_WIDTH, SKYVIEW_HEIGHT, "SkyViewLUT",
        SkyViewTexId, SkyViewUavId);
    AerialLut = CreateLutTexture(
        AERIAL_ATLAS_WIDTH, AERIAL_ATLAS_HEIGHT, "SkyAerialPerspectiveLUT",
        AerialTexId, AerialUavId);

    TransmittanceState = ERHIResourceState::Undefined;
    MultiScatterState = ERHIResourceState::Undefined;
    SkyViewState = ERHIResourceState::Undefined;
    AerialState = ERHIResourceState::Undefined;

    // 线性 ClampToEdge 采样器（用于 Transmittance / MultiScattering / 2D-Tiled AerialPerspective）
    {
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
        InDevice.SetResourceName(LinearClampSampler.get(), "SkyLinearClampSampler");
        LinearClampSamplerId = InDevice.RegisterBindlessSampler(LinearClampSampler.get());
    }

    // U 方向周期无缝环绕、V 方向钳位采样器（专用于 SkyViewLUT 全向方位角采样）
    {
        FRHISamplerDesc SamplerDesc{};
        SamplerDesc.MagFilter = ERHISamplerFilter::Linear;
        SamplerDesc.MinFilter = ERHISamplerFilter::Linear;
        SamplerDesc.MipmapMode = ERHISamplerFilter::Nearest;
        SamplerDesc.AddressModeU = ERHISamplerAddressMode::Repeat;
        SamplerDesc.AddressModeV = ERHISamplerAddressMode::ClampToEdge;
        SamplerDesc.AddressModeW = ERHISamplerAddressMode::ClampToEdge;
        SamplerDesc.MinLod = 0.0f;
        SamplerDesc.MaxLod = 0.0f;

        SkyWrapSampler = InDevice.CreateSampler(SamplerDesc);
        InDevice.SetResourceName(SkyWrapSampler.get(), "SkyWrapClampSampler");
        SkyWrapSamplerId = InDevice.RegisterBindlessSampler(SkyWrapSampler.get());
    }

    // 创建每帧槽 BDA 参数缓冲
    for (uint32_t FrameIdx = 0; FrameIdx < MAX_FRAMES_IN_FLIGHT; ++FrameIdx)
    {
        SkyDataBuffers[FrameIdx].Create(
            InDevice,
            1,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::CPUToGPU,
            nullptr,
            true);
        const std::string BufName = "SkyAtmosphereDataBuffer_" + std::to_string(FrameIdx);
        InDevice.SetResourceName(SkyDataBuffers[FrameIdx].GetBuffer(), BufName.c_str());
    }

    CreatePipelines(InDevice);

    bStaticLutsDirty = true;
    bIsInitialized = true;

    std::cout << "Hillaire (EGSR 2020) 物理天空大气与空气透视子系统初始化完成: "
              << "Transmittance=" << TRANSMITTANCE_WIDTH << "x" << TRANSMITTANCE_HEIGHT
              << ", MultiScatter=" << MULTISCATTER_SIZE << "x" << MULTISCATTER_SIZE
              << ", SkyView=" << SKYVIEW_WIDTH << "x" << SKYVIEW_HEIGHT
              << ", Aerial=" << AERIAL_ATLAS_WIDTH << "x" << AERIAL_ATLAS_HEIGHT << " (32^3 tiled)"
              << std::endl;
}

void FSkyAtmosphere::CreatePipelines(FRHIDevice& InDevice)
{
    auto MakeCompute = [&](const char* InPath, const char* InEntry, const char* InName)
    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = InPath;
        Desc.EntryPoint = InEntry;
        Desc.PushConstantSize = sizeof(FSkyAtmospherePushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = InName;
        return InDevice.CreateComputePipeline(Desc);
    };

    TransmittancePipeline = MakeCompute("SkyTransmittanceLUT.comp.spv", "CSTransmittanceLUT", "SkyTransmittanceLUTPipeline");
    MultiScatterPipeline  = MakeCompute("SkyMultiScatteringLUT.comp.spv", "CSMultiScatteringLUT", "SkyMultiScatteringLUTPipeline");
    SkyViewPipeline       = MakeCompute("SkyViewLUT.comp.spv", "CSSkyViewLUT", "SkyViewLUTPipeline");
    AerialPipeline        = MakeCompute("SkyAerialPerspectiveLUT.comp.spv", "CSAerialPerspectiveLUT", "SkyAerialPerspectiveLUTPipeline");
    CompositePipeline     = MakeCompute("SkyAerialComposite.comp.spv", "CSSkyAerialComposite", "SkyAerialCompositePipeline");
}

void FSkyAtmosphere::Release()
{
    CompositePipeline.reset();
    AerialPipeline.reset();
    SkyViewPipeline.reset();
    MultiScatterPipeline.reset();
    TransmittancePipeline.reset();

    for (auto& Buf : SkyDataBuffers)
    {
        Buf.Reset();
    }

    SkyWrapSampler.reset();
    LinearClampSampler.reset();
    AerialLut.reset();
    SkyViewLut.reset();
    MultiScatterLut.reset();
    TransmittanceLut.reset();

    TransmittanceState = ERHIResourceState::Undefined;
    MultiScatterState = ERHIResourceState::Undefined;
    SkyViewState = ERHIResourceState::Undefined;
    AerialState = ERHIResourceState::Undefined;

    bStaticLutsDirty = true;
    bIsInitialized = false;
}

glm::vec3 FSkyAtmosphere::ComputeSunDirection(float InElevationDeg, float InAzimuthDeg)
{
    const float ElRad = glm::radians(std::clamp(InElevationDeg, -5.0f, 89.0f));
    const float AzRad = glm::radians(InAzimuthDeg);
    const float CosEl = std::cos(ElRad);
    return glm::normalize(glm::vec3(
        CosEl * std::sin(AzRad),
        std::sin(ElRad),
        CosEl * std::cos(AzRad)));
}

void FSkyAtmosphere::ComputeSunAndSkyColors(
    const glm::vec3& InSunDir,
    glm::vec3& OutSunColor,
    float& OutSunIntensity,
    glm::vec3& OutSkyColor,
    glm::vec3& OutGroundColor) const
{
    const glm::vec3 SunDir = glm::normalize(InSunDir);
    const float CosZenith = std::clamp(SunDir.y, -0.2f, 1.0f);
    const float StartRadius = BottomRadiusKm + 0.02f;

    // 数值积分沿太阳方向的瑞利 + 米氏 + 臭氧光学厚度，计算物理直达太阳透射率
    glm::vec3 Transmittance(0.0f);
    if (CosZenith > -0.08f)
    {
        const float RayLen = RaySphereIntersectTop(StartRadius, std::max(CosZenith, 0.005f), TopRadiusKm);
        constexpr int StepCount = 24;
        const float StepLen = RayLen / static_cast<float>(StepCount);
        glm::vec3 OpticalDepth(0.0f);

        for (int i = 0; i < StepCount; ++i)
        {
            const float T = (static_cast<float>(i) + 0.5f) * StepLen;
            const float R = std::sqrt(StartRadius * StartRadius + T * T + 2.0f * StartRadius * T * std::max(CosZenith, 0.005f));
            const float H = std::max(R - BottomRadiusKm, 0.0f);

            const float DensityR = std::exp(-H / RayleighScaleHeightKm);
            const float DensityM = std::exp(-H / MieScaleHeightKm);
            const float DensityO = std::max(0.0f, 1.0f - std::abs(H - OzoneCenterKm) / OzoneHalfWidthKm);

            const glm::vec3 Extinction =
                RayleighScattering * DensityR +
                glm::vec3(MieExtinction) * DensityM +
                OzoneAbsorption * DensityO;
            OpticalDepth += Extinction * StepLen;
        }

        Transmittance = glm::vec3(
            std::exp(-OpticalDepth.r),
            std::exp(-OpticalDepth.g),
            std::exp(-OpticalDepth.b));
    }

    // 太阳光颜色：基于物理透射率并做轻度亮度归一化，确保低仰角呈浓郁金红而非完全熄灭
    const float MaxChannel = std::max(Transmittance.r, std::max(Transmittance.g, Transmittance.b));
    const float DaylightFactor = glm::smoothstep(0.0f, 0.35f, CosZenith);
    const float HorizonFactor = glm::smoothstep(-0.02f, 0.14f, CosZenith);

    if (MaxChannel > 1e-4f)
    {
        const glm::vec3 NormalizedTint = Transmittance / MaxChannel;
        OutSunColor = glm::mix(glm::vec3(1.0f, 0.38f, 0.12f), NormalizedTint, HorizonFactor);
    }
    else
    {
        OutSunColor = glm::vec3(1.0f, 0.32f, 0.10f);
    }

    // 正午约 4.2，日出/日落 4.5°~6° 约 3.2~3.8，保持建筑暖金高光与丰富对比度
    OutSunIntensity = glm::mix(0.4f, glm::mix(3.4f, 4.3f, DaylightFactor), HorizonFactor);

    // 半球天空环境色：正午清澈天蓝 -> 日出/日落深靛暮蓝带暖金漫反射
    const glm::vec3 NoonSky(0.32f, 0.56f, 0.94f);
    const glm::vec3 TwilightSky(0.24f, 0.30f, 0.54f);
    const glm::vec3 WarmHorizonBounce = OutSunColor * 0.22f * (1.0f - DaylightFactor) * HorizonFactor;
    OutSkyColor = glm::mix(TwilightSky, NoonSky, DaylightFactor) + WarmHorizonBounce;

    // 地面反弹环境色：随太阳透射率物理染色
    const glm::vec3 BaseGround = glm::vec3(0.14f, 0.12f, 0.11f);
    OutGroundColor = BaseGround * (0.35f + 0.85f * OutSunColor * (0.35f + 0.65f * DaylightFactor));
}

void FSkyAtmosphere::UpdateFrameData(
    uint32_t InFrameSlot,
    const FCamera& InCamera,
    const glm::vec3& InSunDir,
    uint32_t InScreenWidth,
    uint32_t InScreenHeight,
    uint32_t InVizMode,
    uint32_t InDepthTexBindlessSlot,
    uint32_t InHdrColorUavBindlessSlot)
{
    check(bIsInitialized);
    check(InFrameSlot < MAX_FRAMES_IN_FLIGHT);

    const glm::mat4 ViewProj = InCamera.GetViewProjMatrix();
    const glm::mat4 InvViewProj = glm::inverse(ViewProj);
    const glm::vec3 CamPos = InCamera.GetPosition();
    const float CamAltKm = std::max(CamPos.y * 0.001f, 0.002f);

    FGpuSkyAtmosphereData Data{};
    Data.InvViewProjMatrix = InvViewProj;
    Data.RayleighScatteringAndHeight = glm::vec4(RayleighScattering, RayleighScaleHeightKm);
    Data.MieParams = glm::vec4(MieScattering, MieExtinction, MieScaleHeightKm, MiePhaseG);
    Data.OzoneAbsorptionAndCenter = glm::vec4(OzoneAbsorption, OzoneCenterKm);
    Data.GroundAlbedoAndOzoneHalfWidth = glm::vec4(GroundAlbedo, OzoneHalfWidthKm);
    Data.SolarIrradianceAndRadius = glm::vec4(SolarIrradiance, SunAngularRadiusRad);
    Data.PlanetAndAerialParams = glm::vec4(BottomRadiusKm, TopRadiusKm, AerialMaxDistMeters, AerialDistScale);
    Data.CameraPosAndAltitudeKm = glm::vec4(CamPos, BottomRadiusKm + CamAltKm);
    Data.SunDirAndNearZ = glm::vec4(glm::normalize(InSunDir), InCamera.GetNearZ());
    Data.ScreenAndFarZ = glm::vec4(
        static_cast<float>(InScreenWidth),
        static_cast<float>(InScreenHeight),
        InCamera.GetFarZ(),
        static_cast<float>(InVizMode));
    Data.TransmittanceTexId = TransmittanceTexId;
    Data.MultiScatterTexId = MultiScatterTexId;
    Data.SkyViewTexId = SkyViewTexId;
    Data.AerialTexId = AerialTexId;
    Data.TransmittanceUavId = TransmittanceUavId;
    Data.MultiScatterUavId = MultiScatterUavId;
    Data.SkyViewUavId = SkyViewUavId;
    Data.AerialUavId = AerialUavId;
    Data.LinearClampSamplerId = LinearClampSamplerId;
    Data.SkyWrapSamplerId = SkyWrapSamplerId;
    Data.DepthTexId = InDepthTexBindlessSlot;
    Data.HdrColorUavId = InHdrColorUavBindlessSlot;

    SkyDataBuffers[InFrameSlot].Update(Data);
}

void FSkyAtmosphere::RecordLutUpdatePass(
    FRHICommandList* InCmdList,
    uint32_t InFrameSlot)
{
    check(bIsInitialized);
    check(InCmdList != nullptr);

    FSkyAtmospherePushConstants PC{};
    PC.SkyDataAddr = SkyDataBuffers[InFrameSlot].GetGpuPtr();

    InCmdList->BeginDebugLabel("HillaireSkyLutsPass");

    // 1. 静态 LUT 预计算（Transmittance 256x64 + MultiScattering 32x32，仅首帧或参数变更时执行）
    if (bStaticLutsDirty)
    {
        InCmdList->ResourceBarrier({
            { TransmittanceLut.get(), TransmittanceState, ERHIResourceState::UnorderedAccess }
        });
        TransmittanceState = ERHIResourceState::UnorderedAccess;

        InCmdList->BindPipeline(TransmittancePipeline.get());
        InCmdList->BindBindlessResources(TransmittancePipeline.get());
        InCmdList->PushConstants(0, sizeof(FSkyAtmospherePushConstants), &PC);
        InCmdList->Dispatch(
            (TRANSMITTANCE_WIDTH + 7U) / 8U,
            (TRANSMITTANCE_HEIGHT + 7U) / 8U,
            1U);

        InCmdList->ResourceBarrier({
            { TransmittanceLut.get(), TransmittanceState, ERHIResourceState::ComputeShaderResource },
            { MultiScatterLut.get(), MultiScatterState, ERHIResourceState::UnorderedAccess }
        });
        TransmittanceState = ERHIResourceState::ComputeShaderResource;
        MultiScatterState = ERHIResourceState::UnorderedAccess;

        InCmdList->BindPipeline(MultiScatterPipeline.get());
        InCmdList->BindBindlessResources(MultiScatterPipeline.get());
        InCmdList->PushConstants(0, sizeof(FSkyAtmospherePushConstants), &PC);
        InCmdList->Dispatch(MULTISCATTER_SIZE, MULTISCATTER_SIZE, 1U);

        InCmdList->ResourceBarrier({
            { MultiScatterLut.get(), MultiScatterState, ERHIResourceState::ComputeShaderResource }
        });
        MultiScatterState = ERHIResourceState::ComputeShaderResource;

        bStaticLutsDirty = false;
    }

    // 2. 逐帧并行更新 SkyViewLUT (192x108) 与 AerialPerspectiveLUT (32x32 射线步进写入 1024x32)
    InCmdList->ResourceBarrier({
        { SkyViewLut.get(), SkyViewState, ERHIResourceState::UnorderedAccess },
        { AerialLut.get(), AerialState, ERHIResourceState::UnorderedAccess }
    });
    SkyViewState = ERHIResourceState::UnorderedAccess;
    AerialState = ERHIResourceState::UnorderedAccess;

    InCmdList->BindPipeline(SkyViewPipeline.get());
    InCmdList->BindBindlessResources(SkyViewPipeline.get());
    InCmdList->PushConstants(0, sizeof(FSkyAtmospherePushConstants), &PC);
    InCmdList->Dispatch(
        (SKYVIEW_WIDTH + 7U) / 8U,
        (SKYVIEW_HEIGHT + 7U) / 8U,
        1U);

    InCmdList->BindPipeline(AerialPipeline.get());
    InCmdList->BindBindlessResources(AerialPipeline.get());
    InCmdList->PushConstants(0, sizeof(FSkyAtmospherePushConstants), &PC);
    // [numthreads(4, 4, 1)] 覆盖 32x32 射线 -> 64 工作组填满全部 SM，每线程顺序步进 32 层
    InCmdList->Dispatch(
        (AERIAL_GRID_SIZE + 3U) / 4U,
        (AERIAL_GRID_SIZE + 3U) / 4U,
        1U);

    // 3. 转换 SkyViewLUT 与 AerialLUT 至 ComputeShaderResource（供 RadianceCache GI 与后续全屏合成共享只读）
    InCmdList->ResourceBarrier({
        { SkyViewLut.get(), SkyViewState, ERHIResourceState::ComputeShaderResource },
        { AerialLut.get(), AerialState, ERHIResourceState::ComputeShaderResource }
    });
    SkyViewState = ERHIResourceState::ComputeShaderResource;
    AerialState = ERHIResourceState::ComputeShaderResource;

    InCmdList->EndDebugLabel();
}

void FSkyAtmosphere::RecordCompositePass(
    FRHICommandList* InCmdList,
    uint32_t InFrameSlot,
    FRHITexture* InDepthTexture,
    ERHIResourceState& InOutDepthState,
    FRHITexture* InHdrColorTexture,
    ERHIResourceState& InOutHdrColorState,
    uint32_t InScreenWidth,
    uint32_t InScreenHeight,
    bool bInManagedByRenderGraph)
{
    check(bIsInitialized);
    check(InCmdList != nullptr);
    check(InDepthTexture != nullptr && InHdrColorTexture != nullptr);

    FSkyAtmospherePushConstants PC{};
    PC.SkyDataAddr = SkyDataBuffers[InFrameSlot].GetGpuPtr();

    InCmdList->BeginGpuTimestamp("SkyAtmosphere");
    InCmdList->BeginDebugLabel("HillaireSkyAerialCompositePass");

    // 1. 精确 Sync2 屏障准备全屏合成：若已由 FRenderGraph 托管则跳过冗余屏障
    if (!bInManagedByRenderGraph)
    {
        std::vector<FRHITextureBarrier> CompositeBarriers;
        CompositeBarriers.reserve(2);
        if (InOutDepthState != ERHIResourceState::ComputeShaderResource)
        {
            CompositeBarriers.push_back({ InDepthTexture, InOutDepthState, ERHIResourceState::ComputeShaderResource });
            InOutDepthState = ERHIResourceState::ComputeShaderResource;
        }
        CompositeBarriers.push_back({ InHdrColorTexture, InOutHdrColorState, ERHIResourceState::UnorderedAccess });
        InCmdList->ResourceBarrier(CompositeBarriers);
        InOutHdrColorState = ERHIResourceState::UnorderedAccess;
    }

    // 2. 全屏 Compute 合成天空穹顶、物理太阳圆盘与几何体空气透视至 HdrColorTexture
    InCmdList->BindPipeline(CompositePipeline.get());
    InCmdList->BindBindlessResources(CompositePipeline.get());
    InCmdList->PushConstants(0, sizeof(FSkyAtmospherePushConstants), &PC);
    InCmdList->Dispatch(
        (InScreenWidth + 7U) / 8U,
        (InScreenHeight + 7U) / 8U,
        1U);

    InCmdList->EndDebugLabel();
    InCmdList->EndGpuTimestamp("SkyAtmosphere");
}

void FSkyAtmosphere::RecordPass(
    FRHICommandList* InCmdList,
    uint32_t InFrameSlot,
    FRHITexture* InDepthTexture,
    ERHIResourceState& InOutDepthState,
    FRHITexture* InHdrColorTexture,
    ERHIResourceState& InOutHdrColorState,
    uint32_t InScreenWidth,
    uint32_t InScreenHeight)
{
    RecordLutUpdatePass(InCmdList, InFrameSlot);
    RecordCompositePass(
        InCmdList,
        InFrameSlot,
        InDepthTexture,
        InOutDepthState,
        InHdrColorTexture,
        InOutHdrColorState,
        InScreenWidth,
        InScreenHeight);
}
