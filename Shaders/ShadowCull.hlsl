// =============================================================================
// ShadowCull.hlsl - Stage 10 (Phase X-C) GPU-Driven 3-Cascade CSM 阴影视锥剔除与合批压缩
//   - 三入口点编译:
//       CSPrepareShadow -> ShadowPrepare.comp.spv (重置级联统计与按网格间接绘制命令)
//       CSCullShadow    -> ShadowCull.comp.spv    (光空间 6 平面视锥剔除 + Wave 标量化按网格合批)
//       CSCompactShadow -> ShadowCompact.comp.spv (压缩非空网格桶至紧凑多实例间接缓冲 <= 5 Draws)
//   - 兼容 VK_EXT_descriptor_buffer 与 descriptorIndexing UpdateAfterBind 双模式
// =============================================================================

static const uint64_t MESH_INFO_STRIDE_BYTES      = 64ULL;
static const uint64_t MESH_BASE_SLOT_OFFSET       = 32ULL;
static const uint64_t INSTANCE_STRIDE_BYTES       = 176ULL;
static const uint64_t INST_SPHERE_OFFSET          = 128ULL;
static const uint64_t INST_META_OFFSET            = 160ULL;
static const uint64_t INDIRECT_CMD_STRIDE_BYTES   = 20ULL;
static const uint     INDIRECT_CMD_STRIDE_UINT    = 20u;

// FGpuShadowData 字节偏移 (严格 544 字节)
static const uint64_t SHADOW_FRUSTUM_PLANES_OFFSET = 224ULL; // float4[3][6]
static const uint64_t SHADOW_CASCADE_PLANES_STRIDE = 96ULL;  // 6 * 16 B

// FShadowDrawStats 字节偏移 (严格 16 字节)
static const uint SHADOW_STATS_DRAW_CALLS_OFFSET   = 0u;
static const uint SHADOW_STATS_DRAWN_INST_OFFSET   = 4u;

[[vk::binding(0, 3)]] RWByteAddressBuffer gStorageBuffers[];

struct FShadowCullPushConstants
{
    uint64_t ShadowDataAddr;
    uint64_t InstanceBufferAddr;
    uint64_t MeshInfoBufferAddr;
    uint64_t MeshCmdAddr;
    uint64_t CompactCmdAddr;
    uint64_t VisibleIdBufferAddr;
    uint MeshCmdBufBindlessId;
    uint DrawCountBufBindlessId;
    uint CascadeIndex;
    uint MeshCount;
    uint InstanceCount;
    uint Pad0;
};

[[vk::push_constant]] FShadowCullPushConstants PC;

// =============================================================================
// CSPrepareShadow: 重置当前级联 DrawCountBuf 并按 MeshInfo 初始化 MeshCmdBuf
// =============================================================================
[numthreads(64, 1, 1)]
void CSPrepareShadow(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    const uint MeshIdx = DispatchThreadID.x;

    if (MeshIdx == 0u)
    {
        RWByteAddressBuffer DrawCountBuf = gStorageBuffers[NonUniformResourceIndex(PC.DrawCountBufBindlessId)];
        DrawCountBuf.Store(0u,  0u);
        DrawCountBuf.Store(4u,  0u);
        DrawCountBuf.Store(8u,  0u);
        DrawCountBuf.Store(12u, 0u);
    }

    if (MeshIdx >= PC.MeshCount)
    {
        return;
    }

    const uint64_t MeshAddr = PC.MeshInfoBufferAddr + uint64_t(MeshIdx) * MESH_INFO_STRIDE_BYTES;
    const uint4 MeshHeader = vk::RawBufferLoad<uint4>(MeshAddr, 16);
    const uint BaseInstanceSlot = vk::RawBufferLoad<uint>(MeshAddr + MESH_BASE_SLOT_OFFSET, 4);

    const uint64_t DstAddr = PC.MeshCmdAddr + uint64_t(MeshIdx) * INDIRECT_CMD_STRIDE_BYTES;
    vk::RawBufferStore<uint>(DstAddr + 0ULL,  MeshHeader.x,     4); // IndexCount
    vk::RawBufferStore<uint>(DstAddr + 4ULL,  0u,               4); // InstanceCount
    vk::RawBufferStore<uint>(DstAddr + 8ULL,  MeshHeader.y,     4); // FirstIndex
    vk::RawBufferStore<uint>(DstAddr + 12ULL, MeshHeader.z,     4); // VertexOffset
    vk::RawBufferStore<uint>(DstAddr + 16ULL, BaseInstanceSlot, 4); // FirstInstance
}

// =============================================================================
// Wave 标量化按 MeshId 合批压缩（必须在 Wave 统一控制流中调用）
// =============================================================================
void WaveCompactShadowMeshBatched(bool bDraw, uint InstanceId, uint MeshId)
{
    bool bPending = bDraw;
    while (WaveActiveAnyTrue(bPending))
    {
        const uint ActiveMesh = WaveActiveMin(bPending ? MeshId : 0xFFFFFFFFu);
        const bool bMatches = bPending && (MeshId == ActiveMesh);
        const uint MatchCount = WaveActiveCountBits(bMatches);
        const uint LanePrefix = WavePrefixCountBits(bMatches);

        uint BaseLocalSlot = 0u;
        if (WaveIsFirstLane())
        {
            gStorageBuffers[NonUniformResourceIndex(PC.MeshCmdBufBindlessId)].InterlockedAdd(
                ActiveMesh * INDIRECT_CMD_STRIDE_UINT + 4u,
                MatchCount,
                BaseLocalSlot);
        }
        BaseLocalSlot = WaveReadLaneFirst(BaseLocalSlot);

        if (bMatches)
        {
            const uint BaseInstanceSlot = vk::RawBufferLoad<uint>(
                PC.MeshInfoBufferAddr + uint64_t(ActiveMesh) * MESH_INFO_STRIDE_BYTES + MESH_BASE_SLOT_OFFSET,
                4);
            const uint WriteSlot = BaseInstanceSlot + BaseLocalSlot + LanePrefix;
            vk::RawBufferStore<uint>(
                PC.VisibleIdBufferAddr + uint64_t(WriteSlot) * 4ULL,
                InstanceId,
                4);
            bPending = false;
        }
    }
}

// =============================================================================
// CSCullShadow: 逐实例测试级联正交光空间 6 平面视锥体 + Wave 标量化按网格合批
// =============================================================================
[numthreads(64, 1, 1)]
void CSCullShadow(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    const uint InstanceId = DispatchThreadID.x;
    const bool bInBounds = (InstanceId < PC.InstanceCount);

    bool bVisible = false;
    uint MeshId = 0u;

    if (bInBounds)
    {
        const uint64_t InstAddr = PC.InstanceBufferAddr + uint64_t(InstanceId) * INSTANCE_STRIDE_BYTES;
        const float4 WorldSphere = vk::RawBufferLoad<float4>(InstAddr + INST_SPHERE_OFFSET, 16);
        const uint64_t CascadePlanesBase =
            PC.ShadowDataAddr +
            SHADOW_FRUSTUM_PLANES_OFFSET +
            uint64_t(PC.CascadeIndex) * SHADOW_CASCADE_PLANES_STRIDE;

        bVisible = true;
        [unroll]
        for (uint PlaneIdx = 0u; PlaneIdx < 6u; ++PlaneIdx)
        {
            const float4 Plane = vk::RawBufferLoad<float4>(
                CascadePlanesBase + uint64_t(PlaneIdx) * 16ULL,
                16);
            const float Dist = dot(Plane.xyz, WorldSphere.xyz) + Plane.w;
            if (Dist < -WorldSphere.w)
            {
                bVisible = false;
                break;
            }
        }

        if (bVisible)
        {
            MeshId = vk::RawBufferLoad<uint>(InstAddr + INST_META_OFFSET, 4);
        }
    }

    const uint WaveVisibleCount = WaveActiveCountBits(bVisible);
    if (WaveVisibleCount > 0u && WaveIsFirstLane())
    {
        uint PrevVal = 0u;
        gStorageBuffers[NonUniformResourceIndex(PC.DrawCountBufBindlessId)].InterlockedAdd(
            SHADOW_STATS_DRAWN_INST_OFFSET,
            WaveVisibleCount,
            PrevVal);
    }

    WaveCompactShadowMeshBatched(bVisible, InstanceId, MeshId);
}

// =============================================================================
// CSCompactShadow: 剔除空网格桶并将非空多实例间接绘制命令压缩至 ShadowCompactCmdBuf
// =============================================================================
[numthreads(64, 1, 1)]
void CSCompactShadow(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    const uint MeshIdx = DispatchThreadID.x;
    bool bHasInstances = false;
    uint IndexCount = 0u;
    uint InstanceCount = 0u;
    uint FirstIndex = 0u;
    uint VertexOffset = 0u;
    uint FirstInstance = 0u;

    if (MeshIdx < PC.MeshCount)
    {
        const uint64_t SrcAddr = PC.MeshCmdAddr + uint64_t(MeshIdx) * INDIRECT_CMD_STRIDE_BYTES;
        IndexCount    = vk::RawBufferLoad<uint>(SrcAddr + 0ULL,  4);
        InstanceCount = vk::RawBufferLoad<uint>(SrcAddr + 4ULL,  4);
        FirstIndex    = vk::RawBufferLoad<uint>(SrcAddr + 8ULL,  4);
        VertexOffset  = vk::RawBufferLoad<uint>(SrcAddr + 12ULL, 4);
        FirstInstance = vk::RawBufferLoad<uint>(SrcAddr + 16ULL, 4);
        bHasInstances = (InstanceCount > 0u);
    }

    const uint WaveDrawCalls = WaveActiveCountBits(bHasInstances);
    const uint LanePrefix    = WavePrefixCountBits(bHasInstances);
    uint WaveBaseIdx = 0u;

    if (WaveDrawCalls > 0u)
    {
        if (WaveIsFirstLane())
        {
            gStorageBuffers[NonUniformResourceIndex(PC.DrawCountBufBindlessId)].InterlockedAdd(
                SHADOW_STATS_DRAW_CALLS_OFFSET,
                WaveDrawCalls,
                WaveBaseIdx);
        }
        WaveBaseIdx = WaveReadLaneFirst(WaveBaseIdx);
    }

    if (bHasInstances)
    {
        const uint64_t DstAddr = PC.CompactCmdAddr + uint64_t(WaveBaseIdx + LanePrefix) * INDIRECT_CMD_STRIDE_BYTES;
        vk::RawBufferStore<uint>(DstAddr + 0ULL,  IndexCount,    4);
        vk::RawBufferStore<uint>(DstAddr + 4ULL,  InstanceCount, 4);
        vk::RawBufferStore<uint>(DstAddr + 8ULL,  FirstIndex,    4);
        vk::RawBufferStore<uint>(DstAddr + 12ULL, VertexOffset,  4);
        vk::RawBufferStore<uint>(DstAddr + 16ULL, FirstInstance, 4);
    }
}
