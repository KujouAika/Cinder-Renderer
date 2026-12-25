#include "Scene/CascadedShadowMap.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <glm/gtc/matrix_transform.hpp>

void FCascadedShadowMap::Init(
    FRHIDevice& InDevice,
    uint32_t InMeshCount,
    uint32_t InInstanceCount,
    uint32_t InVisibleIdCapacity)
{
    if (InMeshCount == 0U || InInstanceCount == 0U || InVisibleIdCapacity < InInstanceCount)
    {
        throw std::runtime_error("错误：FCascadedShadowMap::Init 需要有效的 MeshCount、InstanceCount 与 VisibleIdCapacity！");
    }

    MeshCount = InMeshCount;
    InstanceCount = InInstanceCount;

    // 1. 创建 3 张 2048x2048 D32_SFLOAT 阴影级联深度纹理并注册至 Bindless Set 1
    for (uint32_t CascadeIdx = 0; CascadeIdx < CASCADE_COUNT; ++CascadeIdx)
    {
        FRHITextureDesc TexDesc{};
        TexDesc.Width = SHADOW_MAP_RESOLUTION;
        TexDesc.Height = SHADOW_MAP_RESOLUTION;
        TexDesc.MipLevels = 1;
        TexDesc.Format = ERHIFormat::D32_SFLOAT;
        TexDesc.Usage = ERHITextureUsage::DepthStencil | ERHITextureUsage::ShaderResource;
        TexDesc.bTransient = false;

        ShadowMaps[CascadeIdx] = InDevice.CreateTexture(TexDesc);
        const std::string TexName = "ShadowCascade" + std::to_string(CascadeIdx);
        InDevice.SetResourceName(ShadowMaps[CascadeIdx].get(), TexName.c_str());

        ShadowTexBindlessIds[CascadeIdx] = InDevice.RegisterBindlessTexture(ShadowMaps[CascadeIdx]->GetDefaultView());
        ShadowCascadeStates[CascadeIdx] = ERHIResourceState::Undefined;
    }

    // 2. 创建 Nearest + ClampToEdge 阴影采样器并注册至 Bindless Set 0（供 9-Tap Vogel-Disk 手动深度比较）
    FRHISamplerDesc SamplerDesc{};
    SamplerDesc.MagFilter = ERHISamplerFilter::Nearest;
    SamplerDesc.MinFilter = ERHISamplerFilter::Nearest;
    SamplerDesc.MipmapMode = ERHISamplerFilter::Nearest;
    SamplerDesc.AddressModeU = ERHISamplerAddressMode::ClampToEdge;
    SamplerDesc.AddressModeV = ERHISamplerAddressMode::ClampToEdge;
    SamplerDesc.AddressModeW = ERHISamplerAddressMode::ClampToEdge;
    SamplerDesc.MinLod = 0.0f;
    SamplerDesc.MaxLod = 0.0f;
    SamplerDesc.bEnableAnisotropy = false;
    SamplerDesc.MaxAnisotropy = 1.0f;
    SamplerDesc.bCompareEnable = false;
    SamplerDesc.ReductionMode = ERHISamplerReductionMode::Standard;

    ShadowSampler = InDevice.CreateSampler(SamplerDesc);
    InDevice.SetResourceName(ShadowSampler.get(), "ShadowSampler");
    ShadowSamplerBindlessId = InDevice.RegisterBindlessSampler(ShadowSampler.get());

    // 3. 创建每帧槽 FGpuShadowData BDA 缓冲及 3 级联 GPU 剔除/合批间接缓冲
    for (uint32_t FrameIdx = 0; FrameIdx < MAX_FRAMES_IN_FLIGHT; ++FrameIdx)
    {
        const std::string FrameSuffix = "_" + std::to_string(FrameIdx);

        ShadowDataBuffers[FrameIdx].Create(
            InDevice,
            1,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::CPUToGPU);
        InDevice.SetResourceName(ShadowDataBuffers[FrameIdx].GetBuffer(), ("ShadowDataBuffer" + FrameSuffix).c_str());

        for (uint32_t CascadeIdx = 0; CascadeIdx < CASCADE_COUNT; ++CascadeIdx)
        {
            const std::string Suffix = "_F" + std::to_string(FrameIdx) + "_C" + std::to_string(CascadeIdx);

            ShadowMeshCmdBuffers[FrameIdx][CascadeIdx].Create(
                InDevice,
                MeshCount,
                ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
                ERHIMemoryUsage::GPUOnly);
            InDevice.SetResourceName(
                ShadowMeshCmdBuffers[FrameIdx][CascadeIdx].GetBuffer(),
                ("ShadowMeshCmdBuffer" + Suffix).c_str());
            ShadowMeshCmdBindlessIds[FrameIdx][CascadeIdx] = InDevice.RegisterBindlessStorageBuffer(
                ShadowMeshCmdBuffers[FrameIdx][CascadeIdx].GetBuffer());

            ShadowCompactCmdBuffers[FrameIdx][CascadeIdx].Create(
                InDevice,
                MeshCount,
                ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::IndirectBuffer | ERHIBufferUsage::ShaderDeviceAddress,
                ERHIMemoryUsage::GPUOnly);
            InDevice.SetResourceName(
                ShadowCompactCmdBuffers[FrameIdx][CascadeIdx].GetBuffer(),
                ("ShadowCompactCmdBuffer" + Suffix).c_str());

            ShadowDrawCountBuffers[FrameIdx][CascadeIdx].Create(
                InDevice,
                1,
                ERHIBufferUsage::StorageBuffer |
                    ERHIBufferUsage::IndirectBuffer |
                    ERHIBufferUsage::TransferSrc |
                    ERHIBufferUsage::ShaderDeviceAddress,
                ERHIMemoryUsage::GPUOnly);
            InDevice.SetResourceName(
                ShadowDrawCountBuffers[FrameIdx][CascadeIdx].GetBuffer(),
                ("ShadowDrawCountBuffer" + Suffix).c_str());
            ShadowDrawCountBindlessIds[FrameIdx][CascadeIdx] = InDevice.RegisterBindlessStorageBuffer(
                ShadowDrawCountBuffers[FrameIdx][CascadeIdx].GetBuffer());

            ShadowVisibleIdBuffers[FrameIdx][CascadeIdx].Create(
                InDevice,
                InVisibleIdCapacity,
                ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
                ERHIMemoryUsage::GPUOnly);
            InDevice.SetResourceName(
                ShadowVisibleIdBuffers[FrameIdx][CascadeIdx].GetBuffer(),
                ("ShadowVisibleIdBuffer" + Suffix).c_str());
        }

        // 3 级联统计 CPU 回读缓冲 (3 * 16 B = 48 B)
        FRHIBufferDesc ReadbackDesc{};
        ReadbackDesc.Size = sizeof(FShadowDrawStats) * CASCADE_COUNT;
        ReadbackDesc.Usage = ERHIBufferUsage::TransferDst;
        ReadbackDesc.MemoryUsage = ERHIMemoryUsage::GPUToCPU;
        const std::array<FShadowDrawStats, CASCADE_COUNT> ZeroStats{};
        ShadowStatsReadbackBuffers[FrameIdx] = InDevice.CreateBuffer(ReadbackDesc, ZeroStats.data());
        InDevice.SetResourceName(
            ShadowStatsReadbackBuffers[FrameIdx].get(),
            ("ShadowStatsReadbackBuffer" + FrameSuffix).c_str());
    }

    // 4. 创建阴影剔除计算管线与纯顶点深度光栅化管线
    CreatePipelines(InDevice);
    bIsInitialized = true;

    std::cout << "GPU-Driven 3-Cascade CSM 阴影子系统初始化完成: "
              << CASCADE_COUNT << " x " << SHADOW_MAP_RESOLUTION << "x" << SHADOW_MAP_RESOLUTION
              << " (D32_SFLOAT, BindlessTexIds=[" << ShadowTexBindlessIds[0]
              << ", " << ShadowTexBindlessIds[1]
              << ", " << ShadowTexBindlessIds[2]
              << "], SamplerId=" << ShadowSamplerBindlessId << ")"
              << std::endl;
}

void FCascadedShadowMap::CreatePipelines(FRHIDevice& InDevice)
{
    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "ShadowPrepare.comp.spv";
        Desc.EntryPoint = "CSPrepareShadow";
        Desc.PushConstantSize = sizeof(FShadowCullPushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "ShadowPrepareComputePipeline";
        ShadowPreparePipeline = InDevice.CreateComputePipeline(Desc);
    }

    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "ShadowCull.comp.spv";
        Desc.EntryPoint = "CSCullShadow";
        Desc.PushConstantSize = sizeof(FShadowCullPushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "ShadowCullComputePipeline";
        ShadowCullPipeline = InDevice.CreateComputePipeline(Desc);
    }

    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "ShadowCompact.comp.spv";
        Desc.EntryPoint = "CSCompactShadow";
        Desc.PushConstantSize = sizeof(FShadowCullPushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "ShadowCompactComputePipeline";
        ShadowCompactPipeline = InDevice.CreateComputePipeline(Desc);
    }

    // 纯顶点深度光栅化管线：零颜色附件、零片段着色器、Standard-Z [0..1]、斜率深度偏移抑制阴影痤疮
    {
        FRHIGraphicsPipelineDesc Desc{};
        Desc.VertexShaderPath = "ShadowDepth.vert.spv";
        Desc.VertexEntryPoint = "VSMain";
        Desc.FragmentShaderPath.clear();
        Desc.ColorAttachmentFormats.clear();
        Desc.DepthAttachmentFormat = ERHIFormat::D32_SFLOAT;
        Desc.CullMode = ERHICullMode::Back;
        Desc.FrontFace = ERHIFrontFace::CounterClockwise;
        Desc.bDepthTest = true;
        Desc.bDepthWrite = true;
        Desc.DepthCompareOp = ERHICompareOp::LessOrEqual;
        Desc.bDepthBiasEnable = true;
        Desc.DepthBiasConstantFactor = 1.25f;
        Desc.DepthBiasSlopeFactor = 1.75f;
        Desc.bBlendEnable = false;
        Desc.bUseBindlessLayout = true;
        Desc.PushConstantSize = sizeof(FShadowDepthPushConstants);
        Desc.PushConstantStages = ERHIShaderStage::All;
        Desc.DebugName = "ShadowDepthOnlyGraphicsPipeline";
        ShadowDepthPipeline = InDevice.CreateGraphicsPipeline(Desc);
    }
}

void FCascadedShadowMap::Release()
{
    ShadowDepthPipeline.reset();
    ShadowCompactPipeline.reset();
    ShadowCullPipeline.reset();
    ShadowPreparePipeline.reset();

    for (uint32_t FrameIdx = 0; FrameIdx < MAX_FRAMES_IN_FLIGHT; ++FrameIdx)
    {
        ShadowStatsReadbackBuffers[FrameIdx].reset();
        ShadowDataBuffers[FrameIdx].Reset();

        for (uint32_t CascadeIdx = 0; CascadeIdx < CASCADE_COUNT; ++CascadeIdx)
        {
            ShadowVisibleIdBuffers[FrameIdx][CascadeIdx].Reset();
            ShadowDrawCountBuffers[FrameIdx][CascadeIdx].Reset();
            ShadowCompactCmdBuffers[FrameIdx][CascadeIdx].Reset();
            ShadowMeshCmdBuffers[FrameIdx][CascadeIdx].Reset();
            ShadowMeshCmdBindlessIds[FrameIdx][CascadeIdx] = 0;
            ShadowDrawCountBindlessIds[FrameIdx][CascadeIdx] = 0;
        }
    }

    ShadowSampler.reset();
    ShadowSamplerBindlessId = 0;

    for (uint32_t CascadeIdx = 0; CascadeIdx < CASCADE_COUNT; ++CascadeIdx)
    {
        ShadowMaps[CascadeIdx].reset();
        ShadowCascadeStates[CascadeIdx] = ERHIResourceState::Undefined;
        ShadowTexBindlessIds[CascadeIdx] = 0;
    }

    MeshCount = 0;
    InstanceCount = 0;
    bIsInitialized = false;
}

void FCascadedShadowMap::ExtractOrthoFrustumPlanes(
    const glm::mat4& InLightViewProj,
    std::array<glm::vec4, 6>& OutPlanes)
{
    // 提取列主序正交 VP 矩阵的行向量
    const glm::vec4 Row0(InLightViewProj[0][0], InLightViewProj[1][0], InLightViewProj[2][0], InLightViewProj[3][0]);
    const glm::vec4 Row1(InLightViewProj[0][1], InLightViewProj[1][1], InLightViewProj[2][1], InLightViewProj[3][1]);
    const glm::vec4 Row2(InLightViewProj[0][2], InLightViewProj[1][2], InLightViewProj[2][2], InLightViewProj[3][2]);
    const glm::vec4 Row3(InLightViewProj[0][3], InLightViewProj[1][3], InLightViewProj[2][3], InLightViewProj[3][3]);

    // Vulkan Standard-Z [0..1] 裁剪空间 (Y 翻转): -w <= x <= w, -w <= y <= w, 0 <= z <= w
    OutPlanes[0] = Row3 + Row0; // Left   (x + w >= 0)
    OutPlanes[1] = Row3 - Row0; // Right  (w - x >= 0)
    OutPlanes[2] = Row3 - Row1; // Bottom (w - y >= 0, Vulkan Y 翻转)
    OutPlanes[3] = Row3 + Row1; // Top    (y + w >= 0, Vulkan Y 翻转)
    OutPlanes[4] = Row2;        // Near   (z >= 0, Standard-Z)
    OutPlanes[5] = Row3 - Row2; // Far    (w - z >= 0, Standard-Z)

    for (glm::vec4& Plane : OutPlanes)
    {
        const float NormalLen = glm::length(glm::vec3(Plane));
        if (NormalLen > 1e-6f)
        {
            Plane /= NormalLen;
        }
    }
}

void FCascadedShadowMap::ComputeCascades(
    const FCamera& InCamera,
    const glm::vec3& InSunDir,
    FGpuShadowData& OutShadowData) const
{
    const float NearZ = InCamera.GetNearZ();
    const float MaxShadowDist = std::min(InCamera.GetFarZ(), MAX_SHADOW_DISTANCE);

    // 1. Practical Split Scheme (对数与线性混合，lambda = 0.72)
    std::array<float, CASCADE_COUNT> Splits{};
    for (uint32_t i = 0; i < CASCADE_COUNT; ++i)
    {
        const float P = static_cast<float>(i + 1U) / static_cast<float>(CASCADE_COUNT);
        const float LogSplit = NearZ * std::pow(MaxShadowDist / NearZ, P);
        const float UniSplit = NearZ + (MaxShadowDist - NearZ) * P;
        Splits[i] = SPLIT_LAMBDA * LogSplit + (1.0f - SPLIT_LAMBDA) * UniSplit;
    }

    OutShadowData.CascadeSplitDepths = glm::vec4(Splits[0], Splits[1], Splits[2], MaxShadowDist);

    const glm::vec3 CamPos = InCamera.GetPosition();
    const glm::vec3 CamForward = InCamera.GetForward();
    const glm::vec3 CamRight = InCamera.GetRight();
    const glm::vec3 CamUp = InCamera.GetUp();
    const float TanHalfFovY = std::tan(InCamera.GetFovYRadians() * 0.5f);
    const float TanHalfFovX = TanHalfFovY * InCamera.GetAspect();

    // SunDir 指向太阳方向，光线沿 -SunDir 照射场景
    const glm::vec3 SunDir = glm::normalize(InSunDir);
    const glm::vec3 LightUp = (std::abs(SunDir.y) > 0.99f)
        ? glm::vec3(0.0f, 0.0f, 1.0f)
        : glm::vec3(0.0f, 1.0f, 0.0f);

    // 纯旋转光空间矩阵（原点位于世界原点，用于光空间纹素对齐）
    const glm::mat4 LightRot = glm::lookAt(glm::vec3(0.0f), -SunDir, LightUp);
    const glm::mat3 InvLightRot = glm::transpose(glm::mat3(LightRot));

    std::array<float, CASCADE_COUNT> TexelSizes{};

    float PrevSplit = NearZ;
    for (uint32_t CascadeIdx = 0; CascadeIdx < CASCADE_COUNT; ++CascadeIdx)
    {
        const float SliceNear = PrevSplit;
        const float SliceFar = Splits[CascadeIdx];
        PrevSplit = SliceFar;

        // 2. 计算当前级联视锥体切片的 8 个世界空间角点
        const float NearHalfH = SliceNear * TanHalfFovY;
        const float NearHalfW = SliceNear * TanHalfFovX;
        const float FarHalfH = SliceFar * TanHalfFovY;
        const float FarHalfW = SliceFar * TanHalfFovX;

        const glm::vec3 NearCenter = CamPos + CamForward * SliceNear;
        const glm::vec3 FarCenter = CamPos + CamForward * SliceFar;

        const std::array<glm::vec3, 8> Corners =
        {
            NearCenter - CamRight * NearHalfW - CamUp * NearHalfH,
            NearCenter + CamRight * NearHalfW - CamUp * NearHalfH,
            NearCenter - CamRight * NearHalfW + CamUp * NearHalfH,
            NearCenter + CamRight * NearHalfW + CamUp * NearHalfH,
            FarCenter  - CamRight * FarHalfW  - CamUp * FarHalfH,
            FarCenter  + CamRight * FarHalfW  - CamUp * FarHalfH,
            FarCenter  - CamRight * FarHalfW  + CamUp * FarHalfH,
            FarCenter  + CamRight * FarHalfW  + CamUp * FarHalfH
        };

        // 3. 计算切片包围球并向上量化半径（旋转不变性，彻底消除相机旋转引起的阴影边缘呼吸抖动）
        glm::vec3 Center(0.0f);
        for (const glm::vec3& Corner : Corners)
        {
            Center += Corner;
        }
        Center *= 0.125f;

        float Radius = 0.0f;
        for (const glm::vec3& Corner : Corners)
        {
            Radius = std::max(Radius, glm::length(Corner - Center));
        }
        Radius = std::ceil(Radius * 16.0f) / 16.0f;

        const float WorldUnitsPerTexel = (2.0f * Radius) / static_cast<float>(SHADOW_MAP_RESOLUTION);
        TexelSizes[CascadeIdx] = WorldUnitsPerTexel;

        // 4. 在光空间内按阴影纹素步长对齐包围球中心，消除相机平移造成的阴影游走闪烁
        glm::vec3 CenterLS = glm::vec3(LightRot * glm::vec4(Center, 1.0f));
        CenterLS.x = std::floor(CenterLS.x / WorldUnitsPerTexel) * WorldUnitsPerTexel;
        CenterLS.y = std::floor(CenterLS.y / WorldUnitsPerTexel) * WorldUnitsPerTexel;
        const glm::vec3 SnappedCenter = InvLightRot * CenterLS;

        // 5. 构建正交光空间 ViewProj (Standard-Z [0..1] + Vulkan Y 翻转 + 90m 上游遮挡延伸)
        const glm::mat4 LightView = glm::lookAt(SnappedCenter, SnappedCenter - SunDir, LightUp);
        const float OrthoNear = -Radius - UPSTREAM_CASTER_EXTENSION;
        const float OrthoFar = Radius + DOWNSTREAM_RECEIVER_MARGIN;

        glm::mat4 LightProj = glm::orthoRH_ZO(-Radius, Radius, -Radius, Radius, OrthoNear, OrthoFar);
        LightProj[1][1] *= -1.0f;

        const glm::mat4 LightViewProj = LightProj * LightView;
        OutShadowData.LightViewProj[CascadeIdx] = LightViewProj;

        // 6. 提取 6 个归一化朝内正交视锥平面供 Compute Shader 逐级联剔除
        ExtractOrthoFrustumPlanes(LightViewProj, OutShadowData.CascadeFrustumPlanes[CascadeIdx]);
    }

    OutShadowData.CascadeTexelSizes = glm::vec4(
        TexelSizes[0],
        TexelSizes[1],
        TexelSizes[2],
        static_cast<float>(SHADOW_MAP_RESOLUTION));
}

void FCascadedShadowMap::UpdateFrameData(
    uint32_t InFrameSlot,
    const FCamera& InCamera,
    const glm::vec3& InSunDir,
    bool bInEnableShadows,
    bool bInVizCascades,
    bool bInEnableLod,
    bool bInEnableSubTexelCull,
    float InShadowSubTexelMin)
{
    check(bIsInitialized);
    check(InFrameSlot < MAX_FRAMES_IN_FLIGHT);

    FGpuShadowData ShadowData{};
    ComputeCascades(InCamera, InSunDir, ShadowData);
    ShadowData.ShadowTexIds[0] = ShadowTexBindlessIds[0];
    ShadowData.ShadowTexIds[1] = ShadowTexBindlessIds[1];
    ShadowData.ShadowTexIds[2] = ShadowTexBindlessIds[2];
    ShadowData.ShadowSamplerId = ShadowSamplerBindlessId;
    ShadowData.bEnableShadows = bInEnableShadows ? 1U : 0U;
    ShadowData.bVizCascades = bInVizCascades ? 1U : 0U;
    ShadowData.ShadowLodParams = glm::vec4(
        InShadowSubTexelMin,
        bInEnableLod ? 1.0f : 0.0f,
        bInEnableSubTexelCull ? 1.0f : 0.0f,
        0.0f);

    ShadowDataBuffers[InFrameSlot].Update(ShadowData);
}

void FCascadedShadowMap::RecordShadowPass(
    FRHICommandList* InCmdList,
    uint32_t InFrameSlot,
    const FGeometryPool& InGeometryPool,
    const FGpuScene& InGpuScene)
{
    check(bIsInitialized);
    check(InCmdList != nullptr);
    check(InFrameSlot < MAX_FRAMES_IN_FLIGHT);

    const uint32_t ActiveMeshCount = InGpuScene.GetMeshCount();
    const uint32_t ActiveInstanceCount = InGpuScene.GetInstanceCount();
    const uint32_t MeshGroupCountX = (std::max(ActiveMeshCount, 1U) + 63U) / 64U;
    const uint32_t InstanceGroupCountX = (std::max(ActiveInstanceCount, 1U) + 63U) / 64U;
    const TGpuPtr<FGpuShadowData> ShadowDataAddr = ShadowDataBuffers[InFrameSlot].GetGpuPtr();

    InCmdList->BeginGpuTimestamp("ShadowCSM");
    InCmdList->BeginDebugLabel("ShadowCSM_3CascadePass");

    // =========================================================================
    // 1. 批量重置全部 3 个级联的 ShadowDrawCountBuf 与 ShadowMeshCmdBuf
    // =========================================================================
    InCmdList->BindPipeline(ShadowPreparePipeline.get());
    InCmdList->BindBindlessResources(ShadowPreparePipeline.get());

    for (uint32_t c = 0; c < CASCADE_COUNT; ++c)
    {
        FShadowCullPushConstants PC{};
        PC.ShadowDataAddr = ShadowDataAddr;
        PC.InstanceBufferAddr = InGpuScene.GetInstanceBufferPtr();
        PC.MeshInfoBufferAddr = InGpuScene.GetMeshInfoBufferPtr();
        PC.MeshCmdAddr = ShadowMeshCmdBuffers[InFrameSlot][c].GetGpuPtr();
        PC.CompactCmdAddr = ShadowCompactCmdBuffers[InFrameSlot][c].GetGpuPtr();
        PC.VisibleIdBufferAddr = ShadowVisibleIdBuffers[InFrameSlot][c].GetGpuPtr();
        PC.MeshCmdBufBindlessId = ShadowMeshCmdBindlessIds[InFrameSlot][c];
        PC.DrawCountBufBindlessId = ShadowDrawCountBindlessIds[InFrameSlot][c];
        PC.CascadeIndex = c;
        PC.MeshCount = ActiveMeshCount;
        PC.InstanceCount = ActiveInstanceCount;

        InCmdList->PushConstants(0, sizeof(FShadowCullPushConstants), &PC);
        InCmdList->Dispatch(MeshGroupCountX, 1U, 1U);
    }

    {
        std::vector<FRHIBufferBarrier> PrepareBarriers;
        PrepareBarriers.reserve(CASCADE_COUNT * 2);
        for (uint32_t c = 0; c < CASCADE_COUNT; ++c)
        {
            PrepareBarriers.push_back({
                ShadowMeshCmdBuffers[InFrameSlot][c].GetBuffer(),
                ERHIResourceState::UnorderedAccess,
                ERHIResourceState::UnorderedAccess
            });
            PrepareBarriers.push_back({
                ShadowDrawCountBuffers[InFrameSlot][c].GetBuffer(),
                ERHIResourceState::UnorderedAccess,
                ERHIResourceState::UnorderedAccess
            });
        }
        InCmdList->BufferBarrier(PrepareBarriers);
    }

    // =========================================================================
    // 2. 批量 GPU 光空间正交视锥剔除 + Wave 标量化按网格合批压缩 (3 级联)
    // =========================================================================
    InCmdList->BindPipeline(ShadowCullPipeline.get());
    InCmdList->BindBindlessResources(ShadowCullPipeline.get());

    for (uint32_t c = 0; c < CASCADE_COUNT; ++c)
    {
        FShadowCullPushConstants PC{};
        PC.ShadowDataAddr = ShadowDataAddr;
        PC.InstanceBufferAddr = InGpuScene.GetInstanceBufferPtr();
        PC.MeshInfoBufferAddr = InGpuScene.GetMeshInfoBufferPtr();
        PC.MeshCmdAddr = ShadowMeshCmdBuffers[InFrameSlot][c].GetGpuPtr();
        PC.CompactCmdAddr = ShadowCompactCmdBuffers[InFrameSlot][c].GetGpuPtr();
        PC.VisibleIdBufferAddr = ShadowVisibleIdBuffers[InFrameSlot][c].GetGpuPtr();
        PC.MeshCmdBufBindlessId = ShadowMeshCmdBindlessIds[InFrameSlot][c];
        PC.DrawCountBufBindlessId = ShadowDrawCountBindlessIds[InFrameSlot][c];
        PC.CascadeIndex = c;
        PC.MeshCount = ActiveMeshCount;
        PC.InstanceCount = ActiveInstanceCount;

        InCmdList->PushConstants(0, sizeof(FShadowCullPushConstants), &PC);
        InCmdList->Dispatch(InstanceGroupCountX, 1U, 1U);
    }

    {
        std::vector<FRHIBufferBarrier> CullBarriers;
        CullBarriers.reserve(CASCADE_COUNT * 3);
        for (uint32_t c = 0; c < CASCADE_COUNT; ++c)
        {
            CullBarriers.push_back({
                ShadowMeshCmdBuffers[InFrameSlot][c].GetBuffer(),
                ERHIResourceState::UnorderedAccess,
                ERHIResourceState::ComputeShaderResource
            });
            CullBarriers.push_back({
                ShadowDrawCountBuffers[InFrameSlot][c].GetBuffer(),
                ERHIResourceState::UnorderedAccess,
                ERHIResourceState::UnorderedAccess
            });
            CullBarriers.push_back({
                ShadowVisibleIdBuffers[InFrameSlot][c].GetBuffer(),
                ERHIResourceState::UnorderedAccess,
                ERHIResourceState::ShaderResource
            });
        }
        InCmdList->BufferBarrier(CullBarriers);
    }

    // =========================================================================
    // 3. 批量压缩非空网格桶至 ShadowCompactCmdBuf (每级联 <= 5 条间接多实例绘制)
    // =========================================================================
    InCmdList->BindPipeline(ShadowCompactPipeline.get());
    InCmdList->BindBindlessResources(ShadowCompactPipeline.get());

    for (uint32_t c = 0; c < CASCADE_COUNT; ++c)
    {
        FShadowCullPushConstants PC{};
        PC.ShadowDataAddr = ShadowDataAddr;
        PC.InstanceBufferAddr = InGpuScene.GetInstanceBufferPtr();
        PC.MeshInfoBufferAddr = InGpuScene.GetMeshInfoBufferPtr();
        PC.MeshCmdAddr = ShadowMeshCmdBuffers[InFrameSlot][c].GetGpuPtr();
        PC.CompactCmdAddr = ShadowCompactCmdBuffers[InFrameSlot][c].GetGpuPtr();
        PC.VisibleIdBufferAddr = ShadowVisibleIdBuffers[InFrameSlot][c].GetGpuPtr();
        PC.MeshCmdBufBindlessId = ShadowMeshCmdBindlessIds[InFrameSlot][c];
        PC.DrawCountBufBindlessId = ShadowDrawCountBindlessIds[InFrameSlot][c];
        PC.CascadeIndex = c;
        PC.MeshCount = ActiveMeshCount;
        PC.InstanceCount = ActiveInstanceCount;

        InCmdList->PushConstants(0, sizeof(FShadowCullPushConstants), &PC);
        InCmdList->Dispatch(MeshGroupCountX, 1U, 1U);
    }

    {
        std::vector<FRHIBufferBarrier> CompactBarriers;
        CompactBarriers.reserve(CASCADE_COUNT * 2);
        for (uint32_t c = 0; c < CASCADE_COUNT; ++c)
        {
            CompactBarriers.push_back({
                ShadowCompactCmdBuffers[InFrameSlot][c].GetBuffer(),
                ERHIResourceState::UnorderedAccess,
                ERHIResourceState::IndirectArgument
            });
            CompactBarriers.push_back({
                ShadowDrawCountBuffers[InFrameSlot][c].GetBuffer(),
                ERHIResourceState::UnorderedAccess,
                ERHIResourceState::IndirectAndTransferSrc
            });
        }
        InCmdList->BufferBarrier(CompactBarriers);
    }

    // =========================================================================
    // 4. 转换全部 3 张阴影级联纹理至 DepthStencilWrite (跨帧 WAR 精确同步)
    // =========================================================================
    {
        std::vector<FRHITextureBarrier> PreDepthBarriers;
        PreDepthBarriers.reserve(CASCADE_COUNT);
        for (uint32_t c = 0; c < CASCADE_COUNT; ++c)
        {
            PreDepthBarriers.push_back({
                ShadowMaps[c].get(),
                ShadowCascadeStates[c],
                ERHIResourceState::DepthStencilWrite
            });
            ShadowCascadeStates[c] = ERHIResourceState::DepthStencilWrite;
        }
        InCmdList->ResourceBarrier(PreDepthBarriers);
    }

    // =========================================================================
    // 5. 纯顶点深度光栅化渲染 3 个级联 (每级联 <= 5 Draw, 零片段着色器)
    // =========================================================================
    FRHIViewport ShadowViewport{};
    ShadowViewport.X = 0.0f;
    ShadowViewport.Y = 0.0f;
    ShadowViewport.Width = static_cast<float>(SHADOW_MAP_RESOLUTION);
    ShadowViewport.Height = static_cast<float>(SHADOW_MAP_RESOLUTION);
    ShadowViewport.MinDepth = 0.0f;
    ShadowViewport.MaxDepth = 1.0f;

    FRHIScissor ShadowScissor{};
    ShadowScissor.X = 0;
    ShadowScissor.Y = 0;
    ShadowScissor.Width = SHADOW_MAP_RESOLUTION;
    ShadowScissor.Height = SHADOW_MAP_RESOLUTION;

    for (uint32_t c = 0; c < CASCADE_COUNT; ++c)
    {
        FRHIDepthAttachment DepthAttachment{};
        DepthAttachment.TextureView = ShadowMaps[c]->GetDefaultView();
        DepthAttachment.LoadOp = ERHILoadOp::Clear;
        DepthAttachment.StoreOp = ERHIStoreOp::Store;
        // Standard-Z 阴影贴图: 远平面清空为 1.0
        DepthAttachment.ClearDepth = 1.0f;
        DepthAttachment.ClearStencil = 0;
        DepthAttachment.bReadOnly = false;

        FRHIRenderingInfo RenderingInfo{};
        RenderingInfo.RenderArea = { 0, 0, SHADOW_MAP_RESOLUTION, SHADOW_MAP_RESOLUTION };
        RenderingInfo.LayerCount = 1;
        RenderingInfo.ColorAttachments = nullptr;
        RenderingInfo.ColorAttachmentCount = 0;
        RenderingInfo.DepthAttachment = &DepthAttachment;

        const std::string CascadeLabel = "ShadowDepth_Cascade" + std::to_string(c);
        InCmdList->BeginDebugLabel(CascadeLabel.c_str());
        InCmdList->BeginRendering(RenderingInfo);
        InCmdList->SetViewport(ShadowViewport);
        InCmdList->SetScissor(ShadowScissor);

        InCmdList->BindPipeline(ShadowDepthPipeline.get());
        InCmdList->BindBindlessResources(ShadowDepthPipeline.get());
        InCmdList->BindIndexBuffer(InGeometryPool.GetIndexBuffer(), 0, ERHIIndexType::UInt32);

        FShadowDepthPushConstants DepthPC{};
        DepthPC.VertexBufferAddr = InGeometryPool.GetVertexBufferPtr();
        DepthPC.InstanceBufferAddr = InGpuScene.GetInstanceBufferPtr();
        DepthPC.ShadowDataAddr = ShadowDataAddr;
        DepthPC.VisibleIdBufferAddr = ShadowVisibleIdBuffers[InFrameSlot][c].GetGpuPtr();
        DepthPC.CascadeIndex = c;

        InCmdList->PushConstants(0, sizeof(FShadowDepthPushConstants), &DepthPC);
        InCmdList->DrawIndexedIndirectCount(
            ShadowCompactCmdBuffers[InFrameSlot][c].GetBuffer(),
            0,
            ShadowDrawCountBuffers[InFrameSlot][c].GetBuffer(),
            0,
            ActiveMeshCount,
            sizeof(FDrawIndexedIndirectCommand));

        InCmdList->EndRendering();
        InCmdList->EndDebugLabel();
    }

    // =========================================================================
    // 6. 转换全部 3 张阴影级联纹理至 ShaderResource 供主渲染/VisBufferShade 采样
    // =========================================================================
    {
        std::vector<FRHITextureBarrier> PostDepthBarriers;
        PostDepthBarriers.reserve(CASCADE_COUNT);
        for (uint32_t c = 0; c < CASCADE_COUNT; ++c)
        {
            PostDepthBarriers.push_back({
                ShadowMaps[c].get(),
                ERHIResourceState::DepthStencilWrite,
                ERHIResourceState::ShaderResource
            });
            ShadowCascadeStates[c] = ERHIResourceState::ShaderResource;
        }
        InCmdList->ResourceBarrier(PostDepthBarriers);
    }

    // 7. 拷贝 3 级联阴影统计至 CPU 回读缓冲 (3 x 16 B)
    FRHIBuffer* ReadbackBuf = ShadowStatsReadbackBuffers[InFrameSlot].get();
    for (uint32_t c = 0; c < CASCADE_COUNT; ++c)
    {
        InCmdList->CopyBuffer(
            ShadowDrawCountBuffers[InFrameSlot][c].GetBuffer(),
            ReadbackBuf,
            0,
            static_cast<uint64_t>(c) * sizeof(FShadowDrawStats),
            sizeof(FShadowDrawStats));
    }

    InCmdList->EndDebugLabel();
    InCmdList->EndGpuTimestamp("ShadowCSM");
}

std::array<FShadowDrawStats, FCascadedShadowMap::CASCADE_COUNT> FCascadedShadowMap::ReadbackShadowStats(
    uint32_t InFrameSlot) const
{
    std::array<FShadowDrawStats, CASCADE_COUNT> Result{};
    if (!bIsInitialized || InFrameSlot >= MAX_FRAMES_IN_FLIGHT)
    {
        return Result;
    }

    FRHIBuffer* ReadbackBuf = ShadowStatsReadbackBuffers[InFrameSlot].get();
    if (ReadbackBuf == nullptr)
    {
        return Result;
    }

    const uint64_t TotalBytes = sizeof(FShadowDrawStats) * CASCADE_COUNT;
    ReadbackBuf->Invalidate(0, TotalBytes);
    void* MappedPtr = ReadbackBuf->Map();
    if (MappedPtr != nullptr)
    {
        std::memcpy(Result.data(), MappedPtr, TotalBytes);
        ReadbackBuf->Unmap();
    }
    return Result;
}
