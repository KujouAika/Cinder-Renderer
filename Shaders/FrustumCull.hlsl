// =============================================================================
// FrustumCull.hlsl - Stage 4 GPU-Driven 视锥体剔除 + Wave 级流压缩 + 间接绘制指令生成
//   - 兼容 VK_EXT_descriptor_buffer 与 descriptorIndexing UpdateAfterBind 两种模式
//   - Set 3, Binding 0: RWByteAddressBuffer gStorageBuffers[] (用于硬件 InterlockedAdd 原子计数)
//   - 通过 BDA 仅拉取每个实例 16 字节 WorldBoundingSphere，命中后追加写入 20 字节间接指令
// =============================================================================

static const uint64_t MESH_INFO_STRIDE_BYTES    = 32ULL;
static const uint64_t INSTANCE_STRIDE_BYTES     = 176ULL;
static const uint64_t INDIRECT_CMD_STRIDE_BYTES = 20ULL;

// FGpuFrameData 偏移 (严格 608 字节)
static const uint64_t FRAME_FRUSTUM_OFFSET      = 480ULL;

// FGpuInstanceData 偏移
static const uint64_t INST_SPHERE_OFFSET        = 128ULL;
static const uint64_t INST_MESHID_OFFSET        = 160ULL;

// FGpuCullStats 偏移 (字节)
static const uint STATS_DRAW_COUNT_OFFSET       = 0u;
static const uint STATS_TOTAL_INSTANCES_OFFSET  = 4u;
static const uint STATS_FRUSTUM_PASSED_OFFSET   = 8u;

// 全局 Bindless StorageBuffer 描述符数组 (Set 3, Binding 0)
[[vk::binding(0, 3)]] RWByteAddressBuffer gStorageBuffers[];

struct FCullPushConstants
{
    uint64_t FrameDataAddr;
    uint64_t InstanceBufferAddr;
    uint64_t MeshInfoBufferAddr;
    uint64_t IndirectCmdBufferAddr;
    uint64_t VisibleIdBufferAddr;
    uint StatsBufferBindlessId;
    uint InstanceCount;
    uint CullFlags;
    uint Padding;
};

[[vk::push_constant]] FCullPushConstants PC;

[numthreads(64, 1, 1)]
void CSMain(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    const uint InstanceId = DispatchThreadID.x;

    // 线程 0 写入场景总实例数到统计缓冲，供回读校验
    if (InstanceId == 0u)
    {
        gStorageBuffers[NonUniformResourceIndex(PC.StatsBufferBindlessId)].Store(
            STATS_TOTAL_INSTANCES_OFFSET,
            PC.InstanceCount);
    }

    const bool bInBounds = (InstanceId < PC.InstanceCount);
    bool bVisible = false;
    uint MeshId = 0u;

    if (bInBounds)
    {
        const uint64_t InstAddr = PC.InstanceBufferAddr + uint64_t(InstanceId) * INSTANCE_STRIDE_BYTES;
        const float4 WorldSphere = vk::RawBufferLoad<float4>(InstAddr + INST_SPHERE_OFFSET, 16);

        bVisible = true;
        if ((PC.CullFlags & 1u) != 0u)
        {
            [unroll]
            for (uint PlaneIdx = 0u; PlaneIdx < 6u; ++PlaneIdx)
            {
                const float4 Plane = vk::RawBufferLoad<float4>(
                    PC.FrameDataAddr + FRAME_FRUSTUM_OFFSET + uint64_t(PlaneIdx) * 16ULL,
                    16);
                const float Dist = dot(Plane.xyz, WorldSphere.xyz) + Plane.w;
                if (Dist < -WorldSphere.w)
                {
                    bVisible = false;
                    break;
                }
            }
        }

        if (bVisible)
        {
            MeshId = vk::RawBufferLoad<uint>(InstAddr + INST_MESHID_OFFSET, 4);
        }
    }

    // Wave 级流压缩：统一控制流下每个 Wave 仅执行一次硬件原子操作，大幅降低原子竞争
    const uint WaveVisibleCount = WaveActiveCountBits(bVisible);
    const uint LanePrefixOffset = WavePrefixCountBits(bVisible);
    uint WaveBaseCompactIdx = 0u;

    if (WaveVisibleCount > 0u)
    {
        if (WaveIsFirstLane())
        {
            gStorageBuffers[NonUniformResourceIndex(PC.StatsBufferBindlessId)].InterlockedAdd(
                STATS_DRAW_COUNT_OFFSET,
                WaveVisibleCount,
                WaveBaseCompactIdx);

            uint PrevPassed = 0u;
            gStorageBuffers[NonUniformResourceIndex(PC.StatsBufferBindlessId)].InterlockedAdd(
                STATS_FRUSTUM_PASSED_OFFSET,
                WaveVisibleCount,
                PrevPassed);
        }
        WaveBaseCompactIdx = WaveReadLaneFirst(WaveBaseCompactIdx);
    }

    if (bVisible)
    {
        const uint CompactIdx = WaveBaseCompactIdx + LanePrefixOffset;

        // 读取网格拓扑元数据: x=IndexCount, y=FirstIndex, z=VertexOffset(raw bits), w=VertexCount
        const uint4 MeshHeader = vk::RawBufferLoad<uint4>(
            PC.MeshInfoBufferAddr + uint64_t(MeshId) * MESH_INFO_STRIDE_BYTES,
            16);

        // 写入紧密排列的 20 字节 FDrawIndexedIndirectCommand (FirstInstance = CompactIdx)
        const uint64_t CmdAddr = PC.IndirectCmdBufferAddr + uint64_t(CompactIdx) * INDIRECT_CMD_STRIDE_BYTES;
        vk::RawBufferStore<uint>(CmdAddr + 0ULL,  MeshHeader.x, 4); // IndexCount
        vk::RawBufferStore<uint>(CmdAddr + 4ULL,  1u,           4); // InstanceCount
        vk::RawBufferStore<uint>(CmdAddr + 8ULL,  MeshHeader.y, 4); // FirstIndex
        vk::RawBufferStore<uint>(CmdAddr + 12ULL, MeshHeader.z, 4); // VertexOffset
        vk::RawBufferStore<uint>(CmdAddr + 16ULL, CompactIdx,   4); // FirstInstance

        // 写入压缩索引 -> 原始场景 InstanceId 映射表
        vk::RawBufferStore<uint>(
            PC.VisibleIdBufferAddr + uint64_t(CompactIdx) * 4ULL,
            InstanceId,
            4);
    }
}
