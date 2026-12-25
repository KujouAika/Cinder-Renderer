#include "Scene/GlobalSdfClipmap.h"
#include "Core/Macro.h"
#include "RHI/RHISwapchain.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

void FGlobalSdfClipmap::Init(
    FRHIDevice& InDevice,
    const FGeometryPool& InGeometryPool,
    uint32_t InMaxInstanceCount,
    ERHIFormat InSwapchainFormat)
{
    if (bIsInitialized)
    {
        return;
    }

    const auto& LocalSdfInfos = InGeometryPool.GetLocalSdfInfos();
    const auto& LocalSdfVoxels = InGeometryPool.GetLocalSdfVoxels();
    if (LocalSdfInfos.empty() || LocalSdfVoxels.empty())
    {
        throw std::runtime_error("错误：FGlobalSdfClipmap::Init 未检测到任何 32^3 局部 SDF 数据！");
    }

    BaseMeshCount = static_cast<uint32_t>(LocalSdfInfos.size());
    MaxInstanceCount = std::max(InMaxInstanceCount, 1U);

    // 1. 上传每基础网格 32^3 局部 SDF 体素 (5 x 128 KB = 640 KB) 与元数据
    LocalSdfBuffer.Create(
        InDevice,
        LocalSdfVoxels.size(),
        ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress | ERHIBufferUsage::TransferDst,
        ERHIMemoryUsage::GPUOnly,
        LocalSdfVoxels.data(),
        true);
    InDevice.SetResourceName(LocalSdfBuffer.GetBuffer(), "LocalSdfBuffer32");

    std::vector<FGpuSdfMeshMeta> GpuMetas;
    GpuMetas.reserve(BaseMeshCount);
    for (const FMeshLocalSdfInfo& Info : LocalSdfInfos)
    {
        FGpuSdfMeshMeta Meta{};
        Meta.SdfBoundsMin = Info.SdfBoundsMin;
        Meta.SdfOffset = Info.SdfOffset;
        Meta.SdfBoundsMax = Info.SdfBoundsMax;
        Meta.SdfResolution = Info.SdfResolution;
        Meta.MeshBoundsMin = Info.MeshBoundsMin;
        Meta.Flags = Info.Flags;
        Meta.MeshBoundsMax = Info.MeshBoundsMax;
        GpuMetas.push_back(Meta);
    }

    SdfMeshMetaBuffer.Create(
        InDevice,
        GpuMetas.size(),
        ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress | ERHIBufferUsage::TransferDst,
        ERHIMemoryUsage::GPUOnly,
        GpuMetas.data(),
        true);
    InDevice.SetResourceName(SdfMeshMetaBuffer.GetBuffer(), "SdfMeshMetaBuffer");

    // 2. 分配 3 级嵌套 Global SDF Clipmap (每级 128 x 64 x 128 x 4B = 4 MB，总计 12 MB) 并注册至 Bindless Set 3
    for (uint32_t c = 0; c < CLIPMAP_COUNT; ++c)
    {
        ClipmapBuffers[c].Create(
            InDevice,
            CLIPMAP_VOXEL_COUNT,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly,
            nullptr,
            true);
        const std::string Name = "GlobalSdfClipmap_" + std::to_string(c);
        InDevice.SetResourceName(ClipmapBuffers[c].GetBuffer(), Name.c_str());

        ClipmapBindlessIds[c] = InDevice.RegisterBindlessStorageBuffer(ClipmapBuffers[c].GetBuffer());
        ClipmapStates[c] = ERHIResourceState::Undefined;
        bHasOriginHistory[c] = false;
        bClipmapDirty[c] = true;
    }

    // 2b. 分配粗粒度全局 Albedo 体积 (64 x 32 x 64 x 4B = 512 KB)，匹配 Clipmap 0 范围供真多弹射 Color Bleeding 使用
    AlbedoVolumeBuffer.Create(
        InDevice,
        ALBEDO_VOXEL_COUNT,
        ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
        ERHIMemoryUsage::GPUOnly,
        nullptr,
        true);
    InDevice.SetResourceName(AlbedoVolumeBuffer.GetBuffer(), "GlobalAlbedoVolume64x32x64");
    AlbedoVolumeBindlessId = InDevice.RegisterBindlessStorageBuffer(AlbedoVolumeBuffer.GetBuffer());
    AlbedoVolumeState = ERHIResourceState::Undefined;

    // 3. 分配每 Clipmap 重叠实例列表与 VkDispatchIndirectCommand 缓冲
    InstanceListBuffer.Create(
        InDevice,
        MaxInstanceCount,
        ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
        ERHIMemoryUsage::GPUOnly);
    InDevice.SetResourceName(InstanceListBuffer.GetBuffer(), "GlobalSdfInstanceListBuffer");
    InstanceListState = ERHIResourceState::Undefined;

    DispatchArgsBuffer.Create(
        InDevice,
        CLIPMAP_COUNT,
        ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::IndirectBuffer | ERHIBufferUsage::ShaderDeviceAddress,
        ERHIMemoryUsage::GPUOnly);
    InDevice.SetResourceName(DispatchArgsBuffer.GetBuffer(), "GlobalSdfDispatchArgsBuffer");
    DispatchArgsBindlessId = InDevice.RegisterBindlessStorageBuffer(DispatchArgsBuffer.GetBuffer());
    DispatchArgsState = ERHIResourceState::Undefined;

    // 4. 创建每帧槽位 CPUToGPU FGpuGlobalSdfData BDA 参数缓冲
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i)
    {
        GlobalSdfDataBuffers[i].Create(
            InDevice,
            1,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::CPUToGPU,
            nullptr,
            true);
        const std::string Name = "GlobalSdfDataBuffer_" + std::to_string(i);
        InDevice.SetResourceName(GlobalSdfDataBuffers[i].GetBuffer(), Name.c_str());
    }

    CreatePipelines(InDevice, InSwapchainFormat);

    TotalRebuildCount = 0;
    LastFrameRebuiltClipmaps = 0;
    bIsInitialized = true;

    std::cout << "Global 3-Clipmap SDF 子系统初始化完成: "
              << CLIPMAP_COUNT << " x (" << CLIPMAP_DIM_X << "x" << CLIPMAP_DIM_Y << "x" << CLIPMAP_DIM_Z
              << ") = " << std::fixed << std::setprecision(2) << GetTotalMemoryMb() << " MB"
              << ", AlbedoVol=" << ALBEDO_DIM_X << "x" << ALBEDO_DIM_Y << "x" << ALBEDO_DIM_Z
              << " (" << GetAlbedoVolumeMemoryKb() << " KB, Set3Slot=" << AlbedoVolumeBindlessId << ")"
              << ", LocalSdf=" << (LocalSdfBuffer.GetByteSize() / 1024.0) << " KB (" << BaseMeshCount << " BaseMeshes)"
              << ", Set3Slots=[" << ClipmapBindlessIds[0] << "," << ClipmapBindlessIds[1] << "," << ClipmapBindlessIds[2] << "]"
              << std::defaultfloat << std::endl;
}

void FGlobalSdfClipmap::CreatePipelines(FRHIDevice& InDevice, ERHIFormat InSwapchainFormat)
{
    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "GlobalSdfClear.comp.spv";
        Desc.EntryPoint = "CSClearClipmap";
        Desc.PushConstantSize = sizeof(FGlobalSdfComposePushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "GlobalSdfClearClipmapPipeline";
        ClearClipmapPipeline = InDevice.CreateComputePipeline(Desc);
    }

    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "GlobalSdfCull.comp.spv";
        Desc.EntryPoint = "CSCullClipmapInstances";
        Desc.PushConstantSize = sizeof(FGlobalSdfComposePushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "GlobalSdfCullInstancesPipeline";
        CullInstancesPipeline = InDevice.CreateComputePipeline(Desc);
    }

    {
        FRHIComputePipelineDesc Desc{};
        Desc.ComputeShaderPath = "GlobalSdfSplat.comp.spv";
        Desc.EntryPoint = "CSSplatClipmapInstances";
        Desc.PushConstantSize = sizeof(FGlobalSdfComposePushConstants);
        Desc.bUseBindlessLayout = true;
        Desc.DebugName = "GlobalSdfSplatInstancesPipeline";
        SplatInstancesPipeline = InDevice.CreateComputePipeline(Desc);
    }

    {
        FRHIGraphicsPipelineDesc Desc{};
        Desc.VertexShaderPath = "SdfDebug.vert.spv";
        Desc.VertexEntryPoint = "VSMain";
        Desc.FragmentShaderPath = "SdfDebug.frag.spv";
        Desc.FragmentEntryPoint = "PSMain";
        Desc.ColorAttachmentFormats = { InSwapchainFormat };
        Desc.DepthAttachmentFormat = ERHIFormat::Undefined;
        Desc.CullMode = ERHICullMode::None;
        Desc.FrontFace = ERHIFrontFace::CounterClockwise;
        Desc.bDepthTest = false;
        Desc.bDepthWrite = false;
        Desc.bBlendEnable = false;
        Desc.bUseBindlessLayout = true;
        Desc.PushConstantSize = sizeof(FSdfDebugPushConstants);
        Desc.PushConstantStages = ERHIShaderStage::All;
        Desc.DebugName = "GlobalSdfDebugSphereTracePipeline";
        SdfDebugPipeline = InDevice.CreateGraphicsPipeline(Desc);
    }
}

void FGlobalSdfClipmap::Release()
{
    SdfDebugPipeline.reset();
    SplatInstancesPipeline.reset();
    CullInstancesPipeline.reset();
    ClearClipmapPipeline.reset();

    for (auto& Buf : GlobalSdfDataBuffers)
    {
        Buf.Reset();
    }
    DispatchArgsBuffer.Reset();
    InstanceListBuffer.Reset();
    AlbedoVolumeBuffer.Reset();
    AlbedoVolumeState = ERHIResourceState::Undefined;
    AlbedoVolumeBindlessId = 0;
    for (uint32_t c = 0; c < CLIPMAP_COUNT; ++c)
    {
        ClipmapBuffers[c].Reset();
        ClipmapStates[c] = ERHIResourceState::Undefined;
        bHasOriginHistory[c] = false;
        bClipmapDirty[c] = true;
    }
    SdfMeshMetaBuffer.Reset();
    LocalSdfBuffer.Reset();

    InstanceListState = ERHIResourceState::Undefined;
    DispatchArgsState = ERHIResourceState::Undefined;
    BaseMeshCount = 0;
    MaxInstanceCount = 0;
    TotalRebuildCount = 0;
    LastFrameRebuiltClipmaps = 0;
    bIsInitialized = false;
}

void FGlobalSdfClipmap::MarkAllDirty()
{
    for (uint32_t c = 0; c < CLIPMAP_COUNT; ++c)
    {
        bClipmapDirty[c] = true;
        bHasOriginHistory[c] = false;
    }
}

glm::vec3 FGlobalSdfClipmap::ComputeSnappedOrigin(uint32_t InClipmapIdx, const glm::vec3& InCameraPos) const
{
    const float Voxel = VoxelSizes[InClipmapIdx];
    const float SnapStep = Voxel * 2.0f;
    const float ExtentX = static_cast<float>(CLIPMAP_DIM_X) * Voxel;
    const float ExtentY = static_cast<float>(CLIPMAP_DIM_Y) * Voxel;
    const float ExtentZ = static_cast<float>(CLIPMAP_DIM_Z) * Voxel;

    const float OriginX = std::floor((InCameraPos.x - ExtentX * 0.5f) / SnapStep) * SnapStep;
    const float OriginZ = std::floor((InCameraPos.z - ExtentZ * 0.5f) / SnapStep) * SnapStep;

    // 垂直锚定策略：当相机处于典型建筑高度内时，固定下边界于地表下方 (-4 体素)，
    // 使 Clipmap 0 稳定覆盖 [-2m .. +30m]，同时完整包含地面、巨型城墙、庭院与 overview 高机位相机
    float OriginY = -4.0f * Voxel;
    const float AnchorCeilingY = ExtentY - 4.0f * Voxel - 2.0f;
    if (InCameraPos.y >= AnchorCeilingY)
    {
        OriginY = std::floor((InCameraPos.y - ExtentY * 0.5f) / SnapStep) * SnapStep;
    }

    return glm::vec3(OriginX, OriginY, OriginZ);
}

void FGlobalSdfClipmap::UpdateFrameData(
    uint32_t InFrameSlot,
    const FCamera& InCamera,
    const glm::vec3& InSunDir,
    ERHIFormat InSwapchainFormat,
    bool bInHdr10Active)
{
    if (!bIsInitialized)
    {
        return;
    }

    const glm::vec3 CamPos = InCamera.GetPosition();
    FGpuGlobalSdfData Data{};

    for (uint32_t c = 0; c < CLIPMAP_COUNT; ++c)
    {
        const glm::vec3 Snapped = ComputeSnappedOrigin(c, CamPos);
        if (!bHasOriginHistory[c] ||
            std::abs(Snapped.x - LastSnappedOrigins[c].x) > 1e-4f ||
            std::abs(Snapped.y - LastSnappedOrigins[c].y) > 1e-4f ||
            std::abs(Snapped.z - LastSnappedOrigins[c].z) > 1e-4f)
        {
            bClipmapDirty[c] = true;
            LastSnappedOrigins[c] = Snapped;
            bHasOriginHistory[c] = true;
        }

        CurrentOrigins[c] = Snapped;
        const float Voxel = VoxelSizes[c];

        FGpuGlobalSdfClipmapDesc& Desc = Data.Clipmaps[c];
        Desc.OriginAndVoxelSize = glm::vec4(Snapped, Voxel);
        Desc.ExtentAndMargin = glm::vec4(
            static_cast<float>(CLIPMAP_DIM_X) * Voxel,
            static_cast<float>(CLIPMAP_DIM_Y) * Voxel,
            static_cast<float>(CLIPMAP_DIM_Z) * Voxel,
            InfluenceMargins[c]);
        Desc.DimX = CLIPMAP_DIM_X;
        Desc.DimY = CLIPMAP_DIM_Y;
        Desc.DimZ = CLIPMAP_DIM_Z;
        Desc.BufferBindlessId = ClipmapBindlessIds[c];
    }

    uint32_t EncodingMode = 0U;
    if (bInHdr10Active)
    {
        EncodingMode = 2U;
    }
    else if (InSwapchainFormat == ERHIFormat::A2B10G10R10_UNORM_PACK32)
    {
        EncodingMode = 1U;
    }

    float EncodingBits = 0.0f;
    std::memcpy(&EncodingBits, &EncodingMode, sizeof(float));

    Data.InvViewProjMatrix = glm::inverse(InCamera.GetViewProjMatrix());
    Data.CameraPosAndMaxDist = glm::vec4(CamPos, 220.0f);
    Data.SunDirAndEncoding = glm::vec4(glm::normalize(InSunDir), EncodingBits);
    Data.AlbedoVolumeBindlessId = AlbedoVolumeBindlessId;
    Data.AlbedoDimX = ALBEDO_DIM_X;
    Data.AlbedoDimY = ALBEDO_DIM_Y;
    Data.AlbedoDimZ = ALBEDO_DIM_Z;

    GlobalSdfDataBuffers[InFrameSlot].Update(Data);
}

uint32_t FGlobalSdfClipmap::RecordUpdatePass(
    FRHICommandList* InCmdList,
    uint32_t InFrameSlot,
    const FGpuScene& InGpuScene,
    TGpuPtr<FGpuMaterialData> InMaterialBufferPtr)
{
    if (!bIsInitialized || InCmdList == nullptr)
    {
        return 0U;
    }

    uint32_t DirtyCount = 0U;
    for (uint32_t c = 0; c < CLIPMAP_COUNT; ++c)
    {
        if (bClipmapDirty[c])
        {
            ++DirtyCount;
        }
    }

    LastFrameRebuiltClipmaps = DirtyCount;
    if (DirtyCount == 0U)
    {
        return 0U;
    }

    const uint32_t InstanceCount = std::min(InGpuScene.GetInstanceCount(), MaxInstanceCount);
    const uint32_t ClearGroupCountX = (CLIPMAP_VOXEL_COUNT + 255U) / 256U;
    const uint32_t CullGroupCountX = (InstanceCount + 63U) / 64U;

    InCmdList->BeginGpuTimestamp("GlobalSdf");
    InCmdList->BeginDebugLabel("GlobalSdfClipmapComposePass");

    std::vector<FRHIBufferBarrier> FinalReadBarriers;
    FinalReadBarriers.reserve(DirtyCount + 1U);

    for (uint32_t c = 0; c < CLIPMAP_COUNT; ++c)
    {
        if (!bClipmapDirty[c])
        {
            continue;
        }

        FGlobalSdfComposePushConstants PC{};
        PC.GlobalSdfDataAddr = GlobalSdfDataBuffers[InFrameSlot].GetGpuPtr();
        PC.InstanceBufferAddr = InGpuScene.GetInstanceBufferPtr();
        PC.LocalSdfBufferAddr = LocalSdfBuffer.GetGpuPtr();
        PC.SdfMeshMetaBufferAddr = SdfMeshMetaBuffer.GetGpuPtr();
        PC.InstanceListBufferAddr = InstanceListBuffer.GetGpuPtr();
        PC.MaterialBufferAddr = InMaterialBufferPtr;
        PC.DispatchArgsBindlessId = DispatchArgsBindlessId;
        PC.ClipmapIndex = c;
        PC.InstanceCount = InstanceCount;
        PC.BaseMeshCount = BaseMeshCount;
        PC.MinInstanceRadius = MinInstanceRadii[c];

        // 1. Pass 1: CSClearClipmap（播种解析地面 y=0，Clipmap 0 同步清零/播种 64x32x64 Albedo 体积）
        {
            std::vector<FRHIBufferBarrier> ClearBarriers =
            {
                { ClipmapBuffers[c].GetBuffer(), ClipmapStates[c],  ERHIResourceState::UnorderedAccess },
                { DispatchArgsBuffer.GetBuffer(), DispatchArgsState, ERHIResourceState::UnorderedAccess }
            };
            if (c == 0U)
            {
                ClearBarriers.push_back({ AlbedoVolumeBuffer.GetBuffer(), AlbedoVolumeState, ERHIResourceState::UnorderedAccess });
                AlbedoVolumeState = ERHIResourceState::UnorderedAccess;
            }
            InCmdList->BufferBarrier(ClearBarriers);
            ClipmapStates[c] = ERHIResourceState::UnorderedAccess;
            DispatchArgsState = ERHIResourceState::UnorderedAccess;
        }

        InCmdList->BindPipeline(ClearClipmapPipeline.get());
        InCmdList->BindBindlessResources(ClearClipmapPipeline.get());
        InCmdList->PushConstants(0, sizeof(FGlobalSdfComposePushConstants), &PC);
        InCmdList->Dispatch(ClearGroupCountX, 1U, 1U);

        // 2. Pass 2: CSCullClipmapInstances（筛选与本 Clipmap 重叠的实例列表）
        InCmdList->BufferBarrier({
            { DispatchArgsBuffer.GetBuffer(), ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess },
            { InstanceListBuffer.GetBuffer(), InstanceListState,                  ERHIResourceState::UnorderedAccess }
        });
        InstanceListState = ERHIResourceState::UnorderedAccess;

        InCmdList->BindPipeline(CullInstancesPipeline.get());
        InCmdList->BindBindlessResources(CullInstancesPipeline.get());
        InCmdList->PushConstants(0, sizeof(FGlobalSdfComposePushConstants), &PC);
        InCmdList->Dispatch(CullGroupCountX, 1U, 1U);

        // 3. Pass 3: CSSplatClipmapInstances（Indirect 派发，每工作组 64 线程协作写入局部 SDF 及 Clipmap 0 表面 Albedo）
        {
            std::vector<FRHIBufferBarrier> SplatBarriers =
            {
                { ClipmapBuffers[c].GetBuffer(),  ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess },
                { DispatchArgsBuffer.GetBuffer(), ERHIResourceState::UnorderedAccess, ERHIResourceState::IndirectArgument },
                { InstanceListBuffer.GetBuffer(), ERHIResourceState::UnorderedAccess, ERHIResourceState::ComputeShaderResource }
            };
            if (c == 0U)
            {
                SplatBarriers.push_back({ AlbedoVolumeBuffer.GetBuffer(), ERHIResourceState::UnorderedAccess, ERHIResourceState::UnorderedAccess });
            }
            InCmdList->BufferBarrier(SplatBarriers);
            DispatchArgsState = ERHIResourceState::IndirectArgument;
            InstanceListState = ERHIResourceState::ComputeShaderResource;
        }

        InCmdList->BindPipeline(SplatInstancesPipeline.get());
        InCmdList->BindBindlessResources(SplatInstancesPipeline.get());
        InCmdList->PushConstants(0, sizeof(FGlobalSdfComposePushConstants), &PC);
        InCmdList->DispatchIndirect(
            DispatchArgsBuffer.GetBuffer(),
            static_cast<uint64_t>(c) * sizeof(FDispatchIndirectCommand));

        bClipmapDirty[c] = false;
        FinalReadBarriers.push_back({
            ClipmapBuffers[c].GetBuffer(),
            ERHIResourceState::UnorderedAccess,
            ERHIResourceState::ComputeAndFragmentResource
        });
        ClipmapStates[c] = ERHIResourceState::ComputeAndFragmentResource;

        if (c == 0U)
        {
            FinalReadBarriers.push_back({
                AlbedoVolumeBuffer.GetBuffer(),
                ERHIResourceState::UnorderedAccess,
                ERHIResourceState::ComputeAndFragmentResource
            });
            AlbedoVolumeState = ERHIResourceState::ComputeAndFragmentResource;
        }
    }

    if (!FinalReadBarriers.empty())
    {
        InCmdList->BufferBarrier(FinalReadBarriers);
    }

    InCmdList->EndDebugLabel();
    InCmdList->EndGpuTimestamp("GlobalSdf");

    ++TotalRebuildCount;
    return DirtyCount;
}

void FGlobalSdfClipmap::RecordDebugPass(
    FRHICommandList* InCmdList,
    uint32_t InFrameSlot,
    FRHISwapchain* InSwapchain)
{
    if (!bIsInitialized || InCmdList == nullptr || InSwapchain == nullptr)
    {
        return;
    }

    const FRHIExtent2D Extent = InSwapchain->GetExtent();
    if (Extent.Width == 0 || Extent.Height == 0)
    {
        return;
    }

    InCmdList->BeginGpuTimestamp("SdfDebug");
    InCmdList->BeginDebugLabel("GlobalSdfSphereTraceDebugPass");

    InCmdList->ResourceBarrier({
        { InSwapchain->GetCurrentTexture(), ERHIResourceState::ColorAttachment, ERHIResourceState::ColorAttachment }
    });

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

    InCmdList->BeginRendering(RenderingInfo);
    InCmdList->SetViewport(Viewport);
    InCmdList->SetScissor(Scissor);

    InCmdList->BindPipeline(SdfDebugPipeline.get());
    InCmdList->BindBindlessResources(SdfDebugPipeline.get());

    FSdfDebugPushConstants PC{};
    PC.GlobalSdfDataAddr = GlobalSdfDataBuffers[InFrameSlot].GetGpuPtr();
    PC.ScreenWidth = Extent.Width;
    PC.ScreenHeight = Extent.Height;

    InCmdList->PushConstants(0, sizeof(FSdfDebugPushConstants), &PC);
    InCmdList->Draw(3U, 1U, 0U, 0U);

    InCmdList->EndRendering();
    InCmdList->EndDebugLabel();
    InCmdList->EndGpuTimestamp("SdfDebug");
}
