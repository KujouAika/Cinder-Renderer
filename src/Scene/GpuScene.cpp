#include "Scene/GpuScene.h"
#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>

glm::vec4 FGpuScene::ComputeWorldBoundingSphere(const glm::vec4& InLocalSphere, const glm::mat4& InModelMatrix)
{
    const glm::vec3 WorldCenter = glm::vec3(InModelMatrix * glm::vec4(glm::vec3(InLocalSphere), 1.0f));
    const float ScaleX = glm::length(glm::vec3(InModelMatrix[0]));
    const float ScaleY = glm::length(glm::vec3(InModelMatrix[1]));
    const float ScaleZ = glm::length(glm::vec3(InModelMatrix[2]));
    const float MaxScale = std::max({ ScaleX, ScaleY, ScaleZ });
    return glm::vec4(WorldCenter, InLocalSphere.w * MaxScale);
}

void FGpuScene::BuildGpuBuffers(
    FRHIDevice& InDevice,
    const FGeometryPool& InGeometryPool,
    std::vector<FGpuInstanceData>&& InInstances)
{
    if (InInstances.empty())
    {
        throw std::runtime_error("错误：FGpuScene::BuildGpuBuffers 接收到空实例列表！");
    }

    MeshCount = InGeometryPool.GetMeshCount();
    if (MeshCount == 0U || (MeshCount % MAX_LOD_LEVELS) != 0U)
    {
        throw std::runtime_error("错误：FGpuScene::BuildGpuBuffers 要求 GeometryPool 网格数为 MAX_LOD_LEVELS 的正整数倍！");
    }
    BaseMeshCount = MeshCount / MAX_LOD_LEVELS;

    CpuInstances = std::move(InInstances);
    OccluderCount = 0;

    // 1. 统计各逻辑 BaseMeshId 引用实例数；每个 LodMeshId = BaseMeshId * 4 + Lod 均预留 BaseMeshTotal 槽位
    //    确保 GPU 每帧动态选级时（无论 0% 或 100% 落在任意 LOD）零溢出、零额外前缀和 Pass
    std::vector<uint32_t> BaseMeshInstanceCounts(BaseMeshCount, 0U);
    for (const FGpuInstanceData& Inst : CpuInstances)
    {
        if (Inst.MeshId >= BaseMeshCount)
        {
            throw std::runtime_error("错误：FGpuScene 检测到越界 BaseMeshId=" + std::to_string(Inst.MeshId));
        }
        ++BaseMeshInstanceCounts[Inst.MeshId];
        if ((Inst.Flags & INSTANCE_FLAG_OCCLUDER) != 0U)
        {
            ++OccluderCount;
        }
    }

    std::vector<FGpuMeshInfo> MeshInfos;
    MeshInfos.reserve(MeshCount);
    uint32_t RunningBaseSlot = 0U;
    MaxTaskWorkItems = 0U;
    uint64_t TotalPossibleMeshlets = 0ULL;

    for (uint32_t BaseIdx = 0; BaseIdx < BaseMeshCount; ++BaseIdx)
    {
        const uint32_t BaseInstCount = BaseMeshInstanceCounts[BaseIdx];
        uint32_t MaxGroupsPerInstance = 1U;
        uint32_t MaxMeshletsPerInstance = 1U;
        for (uint32_t Lod = 0; Lod < MAX_LOD_LEVELS; ++Lod)
        {
            const uint32_t LodMeshIdx = BaseIdx * MAX_LOD_LEVELS + Lod;
            const FMeshEntry& Entry = InGeometryPool.GetMesh(LodMeshIdx);

            FGpuMeshInfo Info{};
            Info.IndexCount = Entry.IndexCount;
            Info.FirstIndex = Entry.FirstIndex;
            Info.VertexOffset = Entry.VertexOffset;
            Info.VertexCount = Entry.VertexCount;
            Info.LocalBoundingSphere = Entry.LocalBoundingSphere;
            Info.BaseInstanceSlot = RunningBaseSlot;
            Info.MaxInstanceCount = BaseInstCount;
            Info.MeshletOffset = Entry.MeshletOffset;
            Info.MeshletCount = Entry.MeshletCount;
            Info.LocalGeometricError = Entry.LocalGeometricError;

            RunningBaseSlot += BaseInstCount;
            const uint32_t GroupsThisLod = (Entry.MeshletCount + 31U) / 32U;
            MaxGroupsPerInstance = std::max(MaxGroupsPerInstance, GroupsThisLod);
            MaxMeshletsPerInstance = std::max(MaxMeshletsPerInstance, Entry.MeshletCount);
            MeshInfos.push_back(Info);
        }
        MaxTaskWorkItems += BaseInstCount * MaxGroupsPerInstance;
        TotalPossibleMeshlets += static_cast<uint64_t>(BaseInstCount) * static_cast<uint64_t>(MaxMeshletsPerInstance);
    }

    VisibleIdCapacity = RunningBaseSlot;
    check(VisibleIdCapacity == CpuInstances.size() * MAX_LOD_LEVELS);
    MaxTaskWorkItems = std::max(MaxTaskWorkItems, 1U);
    MaxSwWorkItems = static_cast<uint32_t>(std::clamp<uint64_t>(TotalPossibleMeshlets, 65536ULL, 2097152ULL));

    MeshInfoBuffer.Create(
        InDevice,
        MeshInfos.size(),
        ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress | ERHIBufferUsage::TransferDst,
        ERHIMemoryUsage::GPUOnly,
        MeshInfos.data());
    InDevice.SetResourceName(MeshInfoBuffer.GetBuffer(), "MeshInfoBuffer");

    // 2. 上传全部 FGpuInstanceData 至 GPUOnly BDA Buffer
    const size_t InstanceCount = CpuInstances.size();
    InstanceBuffer.Create(
        InDevice,
        InstanceCount,
        ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress | ERHIBufferUsage::TransferDst,
        ERHIMemoryUsage::GPUOnly,
        CpuInstances.data());
    InDevice.SetResourceName(InstanceBuffer.GetBuffer(), "InstanceBuffer");

    // 3. 为每个 Frame-in-Flight 分配独立的 Mesh-Batched 合批命令、可见索引、Post-HiZ 间接调度及统计缓冲
    for (uint32_t FrameIdx = 0; FrameIdx < MAX_FRAMES_IN_FLIGHT; ++FrameIdx)
    {
        const std::string Suffix = "_" + std::to_string(FrameIdx);

        // 按 MeshId 累加的未压缩命令缓冲（支持 Set 3 原子自增 InstanceCount）
        Phase1MeshCmdBuffers[FrameIdx].Create(
            InDevice,
            MeshCount,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(Phase1MeshCmdBuffers[FrameIdx].GetBuffer(), ("Phase1MeshCmdBuffer" + Suffix).c_str());
        Phase1MeshCmdBindlessIds[FrameIdx] = InDevice.RegisterBindlessStorageBuffer(Phase1MeshCmdBuffers[FrameIdx].GetBuffer());

        Phase2MeshCmdBuffers[FrameIdx].Create(
            InDevice,
            MeshCount,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(Phase2MeshCmdBuffers[FrameIdx].GetBuffer(), ("Phase2MeshCmdBuffer" + Suffix).c_str());
        Phase2MeshCmdBindlessIds[FrameIdx] = InDevice.RegisterBindlessStorageBuffer(Phase2MeshCmdBuffers[FrameIdx].GetBuffer());

        // 剔除空网格后的紧凑间接绘制缓冲（单 Pass 最多 MeshCount 条硬件多实例绘制命令）
        Phase1CompactCmdBuffers[FrameIdx].Create(
            InDevice,
            MeshCount,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::IndirectBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(Phase1CompactCmdBuffers[FrameIdx].GetBuffer(), ("Phase1CompactCmdBuffer" + Suffix).c_str());

        Phase2CompactCmdBuffers[FrameIdx].Create(
            InDevice,
            MeshCount,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::IndirectBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(Phase2CompactCmdBuffers[FrameIdx].GetBuffer(), ("Phase2CompactCmdBuffer" + Suffix).c_str());

        // 硬件 Mesh Shader Task Work 队列与间接任务绘制命令缓冲 (VkDrawMeshTasksIndirectCommandEXT)
        Phase1TaskWorkBuffers[FrameIdx].Create(
            InDevice,
            MaxTaskWorkItems,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(Phase1TaskWorkBuffers[FrameIdx].GetBuffer(), ("Phase1TaskWorkBuffer" + Suffix).c_str());

        Phase2TaskWorkBuffers[FrameIdx].Create(
            InDevice,
            MaxTaskWorkItems,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(Phase2TaskWorkBuffers[FrameIdx].GetBuffer(), ("Phase2TaskWorkBuffer" + Suffix).c_str());

        Phase1TaskCmdBuffers[FrameIdx].Create(
            InDevice,
            1,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::IndirectBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(Phase1TaskCmdBuffers[FrameIdx].GetBuffer(), ("Phase1TaskCmdBuffer" + Suffix).c_str());
        Phase1TaskCmdBindlessIds[FrameIdx] = InDevice.RegisterBindlessStorageBuffer(Phase1TaskCmdBuffers[FrameIdx].GetBuffer());

        Phase2TaskCmdBuffers[FrameIdx].Create(
            InDevice,
            1,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::IndirectBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(Phase2TaskCmdBuffers[FrameIdx].GetBuffer(), ("Phase2TaskCmdBuffer" + Suffix).c_str());
        Phase2TaskCmdBindlessIds[FrameIdx] = InDevice.RegisterBindlessStorageBuffer(Phase2TaskCmdBuffers[FrameIdx].GetBuffer());

        // Stage 14 计算软件光栅化器 Work 队列与 VkDispatchIndirectCommand 缓冲
        Phase1SwWorkBuffers[FrameIdx].Create(
            InDevice,
            MaxSwWorkItems,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(Phase1SwWorkBuffers[FrameIdx].GetBuffer(), ("Phase1SwWorkBuffer" + Suffix).c_str());

        Phase2SwWorkBuffers[FrameIdx].Create(
            InDevice,
            MaxSwWorkItems,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(Phase2SwWorkBuffers[FrameIdx].GetBuffer(), ("Phase2SwWorkBuffer" + Suffix).c_str());

        Phase1SwCmdBuffers[FrameIdx].Create(
            InDevice,
            1,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::IndirectBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(Phase1SwCmdBuffers[FrameIdx].GetBuffer(), ("Phase1SwCmdBuffer" + Suffix).c_str());
        Phase1SwCmdBindlessIds[FrameIdx] = InDevice.RegisterBindlessStorageBuffer(Phase1SwCmdBuffers[FrameIdx].GetBuffer());

        Phase2SwCmdBuffers[FrameIdx].Create(
            InDevice,
            1,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::IndirectBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(Phase2SwCmdBuffers[FrameIdx].GetBuffer(), ("Phase2SwCmdBuffer" + Suffix).c_str());
        Phase2SwCmdBindlessIds[FrameIdx] = InDevice.RegisterBindlessStorageBuffer(Phase2SwCmdBuffers[FrameIdx].GetBuffer());

        // GPU 驱动的 Post-Frame Hi-Z 条件间接调度缓冲（Phase2Drawn == 0 时全写 0，零线程组执行）
        PostHiZDispatchBuffers[FrameIdx].Create(
            InDevice,
            MAX_POST_HIZ_DISPATCH_ENTRIES,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::IndirectBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(PostHiZDispatchBuffers[FrameIdx].GetBuffer(), ("PostHiZDispatchBuffer" + Suffix).c_str());

        Phase1VisibleIdBuffers[FrameIdx].Create(
            InDevice,
            VisibleIdCapacity,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(Phase1VisibleIdBuffers[FrameIdx].GetBuffer(), ("Phase1VisibleIdBuffer" + Suffix).c_str());

        Phase2VisibleIdBuffers[FrameIdx].Create(
            InDevice,
            VisibleIdCapacity,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(Phase2VisibleIdBuffers[FrameIdx].GetBuffer(), ("Phase2VisibleIdBuffer" + Suffix).c_str());

        VisibilityStateBuffers[FrameIdx].Create(
            InDevice,
            InstanceCount,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(VisibilityStateBuffers[FrameIdx].GetBuffer(), ("VisibilityStateBuffer" + Suffix).c_str());

        CullStatsBuffers[FrameIdx].Create(
            InDevice,
            1,
            ERHIBufferUsage::StorageBuffer |
                ERHIBufferUsage::IndirectBuffer |
                ERHIBufferUsage::TransferDst |
                ERHIBufferUsage::TransferSrc |
                ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::GPUOnly);
        InDevice.SetResourceName(CullStatsBuffers[FrameIdx].GetBuffer(), ("CullStatsBuffer" + Suffix).c_str());

        // 注册至 Bindless Set 3 (RWByteAddressBuffer[]) 以支持 Compute Shader 硬件原子自增
        CullStatsBindlessIds[FrameIdx] = InDevice.RegisterBindlessStorageBuffer(CullStatsBuffers[FrameIdx].GetBuffer());

        FRHIBufferDesc ReadbackDesc{};
        ReadbackDesc.Size = sizeof(FGpuCullStats);
        ReadbackDesc.Usage = ERHIBufferUsage::TransferDst;
        ReadbackDesc.MemoryUsage = ERHIMemoryUsage::GPUToCPU;
        const FGpuCullStats ZeroStats{};
        CullStatsReadbackBuffers[FrameIdx] = InDevice.CreateBuffer(ReadbackDesc, &ZeroStats);
        InDevice.SetResourceName(CullStatsReadbackBuffers[FrameIdx].get(), ("CullStatsReadbackBuffer" + Suffix).c_str());
    }

    std::cout << "GPU-Driven Multi-LOD Mesh-Batched Two-Phase 场景缓冲构建完成: 实例数=" << InstanceCount
              << " (Occluder=" << OccluderCount << ", BaseMeshes=" << BaseMeshCount
              << ", LodBuckets=" << MeshCount << ", VisibleIdCap=" << VisibleIdCapacity
              << ", MaxTaskWorkItems=" << MaxTaskWorkItems
              << ", MaxSwWorkItems=" << MaxSwWorkItems << ")"
              << ", InstanceBuffer=" << (InstanceBuffer.GetByteSize() / 1024.0) << " KB"
              << ", VisibleIdBuffer=" << (Phase1VisibleIdBuffers[0].GetByteSize() / 1024.0) << " KB x 2"
              << ", TaskWorkBuffer=" << (Phase1TaskWorkBuffers[0].GetByteSize() / 1024.0) << " KB x 2"
              << ", SwWorkBuffer=" << (Phase1SwWorkBuffers[0].GetByteSize() / (1024.0 * 1024.0)) << " MB x 2"
              << ", StatsBindlessIds=[" << CullStatsBindlessIds[0] << ", " << CullStatsBindlessIds[1] << "]"
              << std::endl;
}

void FGpuScene::ReleaseGpuBuffers()
{
    for (uint32_t FrameIdx = 0; FrameIdx < MAX_FRAMES_IN_FLIGHT; ++FrameIdx)
    {
        CullStatsReadbackBuffers[FrameIdx].reset();
        CullStatsBuffers[FrameIdx].Reset();
        VisibilityStateBuffers[FrameIdx].Reset();
        Phase2VisibleIdBuffers[FrameIdx].Reset();
        Phase1VisibleIdBuffers[FrameIdx].Reset();
        PostHiZDispatchBuffers[FrameIdx].Reset();
        Phase2SwCmdBuffers[FrameIdx].Reset();
        Phase1SwCmdBuffers[FrameIdx].Reset();
        Phase2SwWorkBuffers[FrameIdx].Reset();
        Phase1SwWorkBuffers[FrameIdx].Reset();
        Phase2TaskCmdBuffers[FrameIdx].Reset();
        Phase1TaskCmdBuffers[FrameIdx].Reset();
        Phase2TaskWorkBuffers[FrameIdx].Reset();
        Phase1TaskWorkBuffers[FrameIdx].Reset();
        Phase2CompactCmdBuffers[FrameIdx].Reset();
        Phase1CompactCmdBuffers[FrameIdx].Reset();
        Phase2MeshCmdBuffers[FrameIdx].Reset();
        Phase1MeshCmdBuffers[FrameIdx].Reset();
        Phase1MeshCmdBindlessIds[FrameIdx] = 0;
        Phase2MeshCmdBindlessIds[FrameIdx] = 0;
        Phase1TaskCmdBindlessIds[FrameIdx] = 0;
        Phase2TaskCmdBindlessIds[FrameIdx] = 0;
        Phase1SwCmdBindlessIds[FrameIdx] = 0;
        Phase2SwCmdBindlessIds[FrameIdx] = 0;
        CullStatsBindlessIds[FrameIdx] = 0;
    }

    InstanceBuffer.Reset();
    MeshInfoBuffer.Reset();
    CpuInstances.clear();
    MeshCount = 0;
    BaseMeshCount = 0;
    VisibleIdCapacity = 0;
    OccluderCount = 0;
    MaxTaskWorkItems = 0;
    MaxSwWorkItems = 0;
}

uint32_t FGpuScene::CountCpuFrustumVisible(const std::array<glm::vec4, 6>& InPlanes) const
{
    uint32_t VisibleCount = 0;
    for (const FGpuInstanceData& Inst : CpuInstances)
    {
        const glm::vec3 Center(Inst.WorldBoundingSphere);
        const float Radius = Inst.WorldBoundingSphere.w;

        bool bVisible = true;
        for (const glm::vec4& Plane : InPlanes)
        {
            const float Dist = Plane.x * Center.x + Plane.y * Center.y + Plane.z * Center.z + Plane.w;
            if (Dist < -Radius)
            {
                bVisible = false;
                break;
            }
        }

        if (bVisible)
        {
            ++VisibleCount;
        }
    }
    return VisibleCount;
}

FGpuCullStats FGpuScene::ReadbackCullStats(uint32_t InFrameSlot) const
{
    check(InFrameSlot < MAX_FRAMES_IN_FLIGHT);
    FRHIBuffer* ReadbackBuf = CullStatsReadbackBuffers[InFrameSlot].get();
    check(ReadbackBuf != nullptr);

    ReadbackBuf->Invalidate(0, sizeof(FGpuCullStats));
    void* MappedPtr = ReadbackBuf->Map();
    FGpuCullStats Stats{};
    if (MappedPtr != nullptr)
    {
        std::memcpy(&Stats, MappedPtr, sizeof(FGpuCullStats));
        ReadbackBuf->Unmap();
    }
    return Stats;
}
