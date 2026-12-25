#include "Scene/RadianceCache.h"
#include "Core/Macro.h"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <string>

void FRadianceCache::Init(FRHIDevice& InDevice)
{
    if (bIsInitialized)
    {
        return;
    }

    // 1. 分配双缓冲 Ping-Pong 探针缓冲 (2 x 2048 x 64B = 2 x 128 KB) 并注册至 Bindless Set 3
    for (uint32_t i = 0; i < 2U; ++i)
    {
        ProbeBuffers[i].Create(
            InDevice,
            PROBE_COUNT,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly,
            nullptr,
            true);
        const std::string Name = "RadianceCacheProbeBuffer_" + std::to_string(i);
        InDevice.SetResourceName(ProbeBuffers[i].GetBuffer(), Name.c_str());

        ProbeBindlessIds[i] = InDevice.RegisterBindlessStorageBuffer(ProbeBuffers[i].GetBuffer());
        ProbeStates[i] = ERHIResourceState::Undefined;
    }

    // 2. 创建每帧槽 CPUToGPU BDA 参数缓冲 (FGpuRadianceCacheData, 128B)
    for (uint32_t FrameIdx = 0; FrameIdx < MAX_FRAMES_IN_FLIGHT; ++FrameIdx)
    {
        RadianceCacheDataBuffers[FrameIdx].Create(
            InDevice,
            1,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::CPUToGPU,
            nullptr,
            true);
        const std::string Name = "RadianceCacheDataBuffer_" + std::to_string(FrameIdx);
        InDevice.SetResourceName(RadianceCacheDataBuffers[FrameIdx].GetBuffer(), Name.c_str());
    }

    // 3. 编译 3D Radiance Cache L1 SH 探针更新计算管线
    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "RadianceCacheUpdate.comp.spv";
        Desc.EntryPoint = "CSUpdateRadianceCache";
        Desc.PushConstantSize = sizeof(FRadianceCachePushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "RadianceCacheUpdatePipeline";
        UpdatePipeline = InDevice.CreateComputePipeline(Desc);
    }

    CurrentReadIdx = 0U;
    bHasHistory = false;
    PendingSubPassCount = 0U;
    bIsInitialized = true;

    std::cout << "3D Radiance Cache (L1 SH Probe GI) 子系统初始化完成: "
              << GRID_DIM_X << "x" << GRID_DIM_Y << "x" << GRID_DIM_Z
              << " (" << PROBE_COUNT << " probes, Spacing=" << PROBE_SPACING << "m, "
              << std::fixed << std::setprecision(1) << GetProbeBufferMemoryKb() << " KB/buf x2, Set3Slots=["
              << ProbeBindlessIds[0] << "," << ProbeBindlessIds[1] << "])"
              << std::defaultfloat << std::endl;
}

void FRadianceCache::Release()
{
    UpdatePipeline.reset();
    for (auto& Buf : RadianceCacheDataBuffers)
    {
        Buf.Reset();
    }
    for (uint32_t i = 0; i < 2U; ++i)
    {
        ProbeBuffers[i].Reset();
        ProbeStates[i] = ERHIResourceState::Undefined;
        ProbeBindlessIds[i] = 0U;
    }

    CurrentReadIdx = 0U;
    bHasHistory = false;
    PendingSubPassCount = 0U;
    bIsInitialized = false;
}

glm::vec3 FRadianceCache::ComputeSnappedOrigin(const FCamera& InCamera) const
{
    const glm::vec3 CamPos = InCamera.GetPosition();
    const glm::vec3 CamFwd = InCamera.GetForward();

    // 沿相机水平视线适度前偏 8m，使 48x48m 探针笼优先覆盖前方可见建筑，同时完整落于 Clipmap 0 (±32m) 内部
    glm::vec2 HorizFwd(CamFwd.x, CamFwd.z);
    const float HorizLen = glm::length(HorizFwd);
    if (HorizLen > 1e-4f)
    {
        HorizFwd /= HorizLen;
    }
    else
    {
        HorizFwd = glm::vec2(0.0f, -1.0f);
    }

    const float FocusX = CamPos.x + HorizFwd.x * 8.0f;
    const float FocusZ = CamPos.z + HorizFwd.y * 8.0f;

    const float HalfSpanX = static_cast<float>(GRID_DIM_X - 1U) * PROBE_SPACING * 0.5f;
    const float HalfSpanZ = static_cast<float>(GRID_DIM_Z - 1U) * PROBE_SPACING * 0.5f;

    const float OriginX = std::round((FocusX - HalfSpanX) / PROBE_SPACING) * PROBE_SPACING;
    const float OriginZ = std::round((FocusZ - HalfSpanZ) / PROBE_SPACING) * PROBE_SPACING;

    // 垂直锚定策略：当相机处于建筑/俯瞰高度 (< 30m) 时固定探针行于 [1.5m .. 22.5m]，
    // 确保庭院地面、街景峡谷与高机位 overview 均拥有完整的多弹射 GI 覆盖
    float OriginY = 1.5f;
    if (CamPos.y >= 30.0f)
    {
        const float HalfSpanY = static_cast<float>(GRID_DIM_Y - 1U) * PROBE_SPACING * 0.5f;
        OriginY = std::max(1.5f, std::round((CamPos.y - HalfSpanY - 1.5f) / PROBE_SPACING) * PROBE_SPACING + 1.5f);
    }

    return glm::vec3(OriginX, OriginY, OriginZ);
}

void FRadianceCache::UpdateFrameData(
    uint32_t InFrameSlot,
    uint32_t InFrameIndex,
    const FCamera& InCamera,
    const glm::vec3& InSunDir,
    const glm::vec3& InSunColor,
    float InSunIntensity,
    const glm::vec3& InSkyFallbackColor,
    float InGroundFallbackLuma,
    float InGiIntensity,
    bool bInEnableGi,
    bool bInEnableSkyLut,
    TGpuPtr<FGpuGlobalSdfData> InSdfDataAddr,
    TGpuPtr<FGpuSkyAtmosphereData> InSkyDataAddr,
    uint32_t InAlbedoVolumeBindlessId)
{
    if (!bIsInitialized)
    {
        return;
    }

    const glm::vec3 NormSunDir = glm::normalize(InSunDir);
    const glm::vec3 SnappedOrigin = ComputeSnappedOrigin(InCamera);

    // 判定是否需要重置历史并执行 4 次低差异抖动累加子通道 (首帧 / 网格跳变 / 太阳角跳变 > 1.0° / 天空开关切换)
    const float CosSunThreshold = std::cos(glm::radians(1.0f));
    const bool bOriginMoved =
        std::abs(SnappedOrigin.x - LastGridOrigin.x) > 1e-3f ||
        std::abs(SnappedOrigin.y - LastGridOrigin.y) > 1e-3f ||
        std::abs(SnappedOrigin.z - LastGridOrigin.z) > 1e-3f;
    const bool bSunJumped = glm::dot(NormSunDir, LastSunDir) < CosSunThreshold;
    const bool bSkyModeFlipped = (bInEnableSkyLut != bLastEnableSkyLut);

    if (!bInEnableGi)
    {
        bHasHistory = false;
        PendingSubPassCount = 0U;
        bPendingReset = true;
    }
    else
    {
        bPendingReset = (!bHasHistory) || bOriginMoved || bSunJumped || bSkyModeFlipped;
        PendingSubPassCount = bPendingReset ? COLD_WARMUP_SUBPASSES : 1U;
        PendingFrameIndex = InFrameIndex;
        PendingSteadyAlpha = 0.15f;

        LastGridOrigin = SnappedOrigin;
        LastSunDir = NormSunDir;
        bLastEnableSkyLut = bInEnableSkyLut;
    }

    // 预计算本帧 RecordUpdatePass 结束后的最终探针可读缓冲索引
    const uint32_t FinalReadIdx = (CurrentReadIdx + PendingSubPassCount) & 1U;
    const uint32_t FinalWriteIdx = 1U - FinalReadIdx;

    FGpuRadianceCacheData Data{};
    Data.GridOriginAndSpacing = glm::vec4(SnappedOrigin, PROBE_SPACING);
    Data.GridDimX = GRID_DIM_X;
    Data.GridDimY = GRID_DIM_Y;
    Data.GridDimZ = GRID_DIM_Z;
    Data.ProbeCount = PROBE_COUNT;
    Data.SdfDataAddr = InSdfDataAddr;
    Data.SkyDataAddr = InSkyDataAddr;
    Data.SunDirAndIntensity = glm::vec4(NormSunDir, InSunIntensity);
    Data.SunColorAndGiIntensity = glm::vec4(InSunColor, std::max(InGiIntensity, 0.0f));
    Data.ProbeReadBindlessId = ProbeBindlessIds[FinalReadIdx];
    Data.ProbeWriteBindlessId = ProbeBindlessIds[FinalWriteIdx];
    Data.FrameIndex = InFrameIndex;
    Data.BlendAlpha = bPendingReset ? 1.0f : PendingSteadyAlpha;
    Data.AlbedoVolumeBindlessId = InAlbedoVolumeBindlessId;
    Data.bEnableGi = bInEnableGi ? 1U : 0U;
    Data.bEnableSkyLut = bInEnableSkyLut ? 1U : 0U;
    Data.SkyFallbackAndGroundLuma = glm::vec4(InSkyFallbackColor, InGroundFallbackLuma);

    RadianceCacheDataBuffers[InFrameSlot].Update(Data);
}

void FRadianceCache::RecordUpdatePass(
    FRHICommandList* InCmdList,
    uint32_t InFrameSlot)
{
    if (!bIsInitialized || InCmdList == nullptr || PendingSubPassCount == 0U)
    {
        return;
    }

    InCmdList->BeginGpuTimestamp("RadianceCache");
    InCmdList->BeginDebugLabel("RadianceCacheProbeUpdatePass");

    InCmdList->BindPipeline(UpdatePipeline.get());
    InCmdList->BindBindlessResources(UpdatePipeline.get());

    uint32_t ActiveReadIdx = CurrentReadIdx;

    for (uint32_t SubIdx = 0U; SubIdx < PendingSubPassCount; ++SubIdx)
    {
        const uint32_t WriteIdx = 1U - ActiveReadIdx;
        const bool bSubPassHasHistory = (!bPendingReset) || (SubIdx > 0U);
        const bool bIsFinalSubPass = (SubIdx + 1U == PendingSubPassCount);
        const float Alpha = bPendingReset
            ? (1.0f / static_cast<float>(SubIdx + 1U))
            : PendingSteadyAlpha;

        // 1. 精确 Sync2 屏障：写缓冲转 UnorderedAccess；若需读历史则确保读缓冲已处只读状态
        std::vector<FRHIBufferBarrier> PreBarriers;
        PreBarriers.reserve(2);
        PreBarriers.push_back({
            ProbeBuffers[WriteIdx].GetBuffer(),
            ProbeStates[WriteIdx],
            ERHIResourceState::UnorderedAccess
        });
        ProbeStates[WriteIdx] = ERHIResourceState::UnorderedAccess;

        if (bSubPassHasHistory &&
            ProbeStates[ActiveReadIdx] != ERHIResourceState::ComputeShaderResource &&
            ProbeStates[ActiveReadIdx] != ERHIResourceState::ComputeAndFragmentResource)
        {
            PreBarriers.push_back({
                ProbeBuffers[ActiveReadIdx].GetBuffer(),
                ProbeStates[ActiveReadIdx],
                ERHIResourceState::ComputeShaderResource
            });
            ProbeStates[ActiveReadIdx] = ERHIResourceState::ComputeShaderResource;
        }
        InCmdList->BufferBarrier(PreBarriers);

        FRadianceCachePushConstants PC{};
        PC.RadianceCacheAddr = RadianceCacheDataBuffers[InFrameSlot].GetGpuPtr();
        PC.ReadBufferBindlessId = ProbeBindlessIds[ActiveReadIdx];
        PC.WriteBufferBindlessId = ProbeBindlessIds[WriteIdx];
        PC.SampleSeed = PendingFrameIndex * COLD_WARMUP_SUBPASSES + SubIdx;
        PC.BlendAlpha = Alpha;
        PC.bHasValidHistory = bSubPassHasHistory ? 1U : 0U;

        InCmdList->PushConstants(0, sizeof(FRadianceCachePushConstants), &PC);
        InCmdList->Dispatch(PROBE_COUNT, 1U, 1U);

        // 2. 写后转只读：中间子通道转 ComputeShaderResource，末子通道转 ComputeAndFragmentResource 供着色 Pass 读取
        const ERHIResourceState PostState = bIsFinalSubPass
            ? ERHIResourceState::ComputeAndFragmentResource
            : ERHIResourceState::ComputeShaderResource;
        InCmdList->BufferBarrier({
            { ProbeBuffers[WriteIdx].GetBuffer(), ERHIResourceState::UnorderedAccess, PostState }
        });
        ProbeStates[WriteIdx] = PostState;

        ActiveReadIdx = WriteIdx;
    }

    CurrentReadIdx = ActiveReadIdx;
    bHasHistory = true;
    PendingSubPassCount = 0U;

    InCmdList->EndDebugLabel();
    InCmdList->EndGpuTimestamp("RadianceCache");
}
