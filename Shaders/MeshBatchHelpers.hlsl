// =============================================================================
// MeshBatchHelpers.hlsl - Stage 7 GPU-Side Mesh-Batched 合批与 Post-HiZ 条件调度辅助核
//   - 三入口点编译:
//       CSPrepareFrame  -> PrepareFrame.comp.spv  (重置统计缓冲 + 初始化 Phase1/2 按网格间接命令)
//       CSCompactPhase1 -> CompactPhase1.comp.spv (压缩 Phase 1 非空网格绘制命令并计数)
//       CSCompactPhase2 -> CompactPhase2.comp.spv (压缩 Phase 2 非空网格绘制命令 + 生成 Post-HiZ 间接调度参数)
//   - 兼容 VK_EXT_descriptor_buffer 与 descriptorIndexing UpdateAfterBind 双模式
// =============================================================================

static const uint64_t MESH_INFO_STRIDE_BYTES     = 64ULL;
static const uint64_t MESH_BASE_SLOT_OFFSET      = 32ULL;
static const uint64_t INDIRECT_CMD_STRIDE_BYTES  = 20ULL;
static const uint64_t DISPATCH_CMD_STRIDE_BYTES  = 12ULL;
static const uint     MAX_POST_HIZ_ENTRIES       = 16u;

// FGpuCullStats 字节偏移 (严格 64 字节)
static const uint STATS_PHASE1_DRAW_CALLS_OFFSET = 0u;
static const uint STATS_PHASE2_DRAW_CALLS_OFFSET = 4u;
static const uint STATS_TOTAL_INSTANCES_OFFSET   = 8u;
static const uint STATS_FRUSTUM_PASSED_OFFSET    = 12u;
static const uint STATS_PHASE1_DRAWN_INST_OFFSET = 16u;
static const uint STATS_PHASE2_DRAWN_INST_OFFSET = 20u;
static const uint STATS_PHASE1_OCCLUDED_OFFSET   = 24u;
static const uint STATS_FINAL_OCCLUDED_OFFSET    = 28u;

[[vk::binding(0, 3)]] RWByteAddressBuffer gStorageBuffers[];

struct FMeshBatchHelperPushConstants
{
    uint64_t MeshInfoBufferAddr;
    uint64_t Phase1MeshCmdAddr;
    uint64_t Phase2MeshCmdAddr;
    uint64_t CompactCmdDstAddr;
    uint64_t PostHiZDispatchAddr;
    uint StatsBufferBindlessId;
    uint MeshCount;
    uint InstanceCount;
    uint HiZWidth;
    uint HiZHeight;
    uint HiZMipCount;
    uint HiZEvenMipSteps;
    uint ForcePostHiZ;
    uint64_t Phase1TaskCmdAddr;
    uint64_t Phase2TaskCmdAddr;
    uint64_t Phase1SwCmdAddr;
    uint64_t Phase2SwCmdAddr;
};

[[vk::push_constant]] FMeshBatchHelperPushConstants PC;

// =============================================================================
// CSPrepareFrame: 重置 CullStatsBuf 并按 MeshInfo 初始化 Phase1/2 网格命令缓冲
// =============================================================================
[numthreads(64, 1, 1)]
void CSPrepareFrame(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    const uint MeshIdx = DispatchThreadID.x;

    // 线程 0 清零全部 96 字节 CullStatsBuf（含 LodDrawnCounts 与混合光栅化统计），填入 TotalInstances，并重置间接命令
    if (MeshIdx == 0u)
    {
        RWByteAddressBuffer StatsBuf = gStorageBuffers[NonUniformResourceIndex(PC.StatsBufferBindlessId)];
        [unroll]
        for (uint Offset = 0u; Offset < 96u; Offset += 4u)
        {
            StatsBuf.Store(Offset, 0u);
        }
        StatsBuf.Store(STATS_TOTAL_INSTANCES_OFFSET, PC.InstanceCount);

        if (PC.Phase1TaskCmdAddr != 0ULL)
        {
            vk::RawBufferStore<uint>(PC.Phase1TaskCmdAddr + 0ULL, 0u, 4);
            vk::RawBufferStore<uint>(PC.Phase1TaskCmdAddr + 4ULL, 1u, 4);
            vk::RawBufferStore<uint>(PC.Phase1TaskCmdAddr + 8ULL, 1u, 4);
        }
        if (PC.Phase2TaskCmdAddr != 0ULL)
        {
            vk::RawBufferStore<uint>(PC.Phase2TaskCmdAddr + 0ULL, 0u, 4);
            vk::RawBufferStore<uint>(PC.Phase2TaskCmdAddr + 4ULL, 1u, 4);
            vk::RawBufferStore<uint>(PC.Phase2TaskCmdAddr + 8ULL, 1u, 4);
        }
        if (PC.Phase1SwCmdAddr != 0ULL)
        {
            vk::RawBufferStore<uint>(PC.Phase1SwCmdAddr + 0ULL, 0u, 4);
            vk::RawBufferStore<uint>(PC.Phase1SwCmdAddr + 4ULL, 1u, 4);
            vk::RawBufferStore<uint>(PC.Phase1SwCmdAddr + 8ULL, 1u, 4);
        }
        if (PC.Phase2SwCmdAddr != 0ULL)
        {
            vk::RawBufferStore<uint>(PC.Phase2SwCmdAddr + 0ULL, 0u, 4);
            vk::RawBufferStore<uint>(PC.Phase2SwCmdAddr + 4ULL, 1u, 4);
            vk::RawBufferStore<uint>(PC.Phase2SwCmdAddr + 8ULL, 1u, 4);
        }
    }

    if (MeshIdx >= PC.MeshCount)
    {
        return;
    }

    const uint64_t MeshAddr = PC.MeshInfoBufferAddr + uint64_t(MeshIdx) * MESH_INFO_STRIDE_BYTES;
    const uint4 MeshHeader = vk::RawBufferLoad<uint4>(MeshAddr, 16);
    const uint BaseInstanceSlot = vk::RawBufferLoad<uint>(MeshAddr + MESH_BASE_SLOT_OFFSET, 4);

    // 初始化 Phase 1 按 MeshId 索引的多实例命令条目 (InstanceCount = 0, FirstInstance = BaseInstanceSlot)
    if (PC.Phase1MeshCmdAddr != 0ULL)
    {
        const uint64_t P1Addr = PC.Phase1MeshCmdAddr + uint64_t(MeshIdx) * INDIRECT_CMD_STRIDE_BYTES;
        vk::RawBufferStore<uint>(P1Addr + 0ULL,  MeshHeader.x,     4); // IndexCount
        vk::RawBufferStore<uint>(P1Addr + 4ULL,  0u,               4); // InstanceCount
        vk::RawBufferStore<uint>(P1Addr + 8ULL,  MeshHeader.y,     4); // FirstIndex
        vk::RawBufferStore<uint>(P1Addr + 12ULL, MeshHeader.z,     4); // VertexOffset
        vk::RawBufferStore<uint>(P1Addr + 16ULL, BaseInstanceSlot, 4); // FirstInstance
    }

    // 开启 Two-Phase 遮挡剔除时同步初始化 Phase 2 命令条目
    if (PC.Phase2MeshCmdAddr != 0ULL)
    {
        const uint64_t P2Addr = PC.Phase2MeshCmdAddr + uint64_t(MeshIdx) * INDIRECT_CMD_STRIDE_BYTES;
        vk::RawBufferStore<uint>(P2Addr + 0ULL,  MeshHeader.x,     4);
        vk::RawBufferStore<uint>(P2Addr + 4ULL,  0u,               4);
        vk::RawBufferStore<uint>(P2Addr + 8ULL,  MeshHeader.y,     4);
        vk::RawBufferStore<uint>(P2Addr + 12ULL, MeshHeader.z,     4);
        vk::RawBufferStore<uint>(P2Addr + 16ULL, BaseInstanceSlot, 4);
    }
}

// =============================================================================
// CSCompactPhase1: 剔除空网格并将 Phase 1 非空多实例命令压缩至 Phase1CompactCmdBuf
// =============================================================================
[numthreads(64, 1, 1)]
void CSCompactPhase1(uint3 DispatchThreadID : SV_DispatchThreadID)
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
        const uint64_t SrcAddr = PC.Phase1MeshCmdAddr + uint64_t(MeshIdx) * INDIRECT_CMD_STRIDE_BYTES;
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
            gStorageBuffers[NonUniformResourceIndex(PC.StatsBufferBindlessId)].InterlockedAdd(
                STATS_PHASE1_DRAW_CALLS_OFFSET,
                WaveDrawCalls,
                WaveBaseIdx);
        }
        WaveBaseIdx = WaveReadLaneFirst(WaveBaseIdx);
    }

    if (bHasInstances)
    {
        const uint64_t DstAddr = PC.CompactCmdDstAddr + uint64_t(WaveBaseIdx + LanePrefix) * INDIRECT_CMD_STRIDE_BYTES;
        vk::RawBufferStore<uint>(DstAddr + 0ULL,  IndexCount,    4);
        vk::RawBufferStore<uint>(DstAddr + 4ULL,  InstanceCount, 4);
        vk::RawBufferStore<uint>(DstAddr + 8ULL,  FirstIndex,    4);
        vk::RawBufferStore<uint>(DstAddr + 12ULL, VertexOffset,  4);
        vk::RawBufferStore<uint>(DstAddr + 16ULL, FirstInstance, 4);
    }
}

// =============================================================================
// CSCompactPhase2: 压缩 Phase 2 非空多实例命令 + GPU 自主决策是否跳过 Post-Frame Hi-Z
// =============================================================================
[numthreads(64, 1, 1)]
void CSCompactPhase2(uint3 DispatchThreadID : SV_DispatchThreadID)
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
        const uint64_t SrcAddr = PC.Phase2MeshCmdAddr + uint64_t(MeshIdx) * INDIRECT_CMD_STRIDE_BYTES;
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
            gStorageBuffers[NonUniformResourceIndex(PC.StatsBufferBindlessId)].InterlockedAdd(
                STATS_PHASE2_DRAW_CALLS_OFFSET,
                WaveDrawCalls,
                WaveBaseIdx);
        }
        WaveBaseIdx = WaveReadLaneFirst(WaveBaseIdx);
    }

    if (bHasInstances)
    {
        const uint64_t DstAddr = PC.CompactCmdDstAddr + uint64_t(WaveBaseIdx + LanePrefix) * INDIRECT_CMD_STRIDE_BYTES;
        vk::RawBufferStore<uint>(DstAddr + 0ULL,  IndexCount,    4);
        vk::RawBufferStore<uint>(DstAddr + 4ULL,  InstanceCount, 4);
        vk::RawBufferStore<uint>(DstAddr + 8ULL,  FirstIndex,    4);
        vk::RawBufferStore<uint>(DstAddr + 12ULL, VertexOffset,  4);
        vk::RawBufferStore<uint>(DstAddr + 16ULL, FirstInstance, 4);
    }

    // 线程 0 根据 Phase2DrawnInstances 自主生成 Post-Frame Hi-Z 的 VkDispatchIndirectCommand 表
    // 当 Phase2DrawnInstances == 0 时全写 (0,0,0)，Post-Frame Hi-Z 在 GPU 上启动 0 个工作组且保留 MidFrameHiZ
    if (MeshIdx == 0u)
    {
        const uint Phase2DrawnInst = gStorageBuffers[NonUniformResourceIndex(PC.StatsBufferBindlessId)].Load(
            STATS_PHASE2_DRAWN_INST_OFFSET);
        const bool bNeedPostHiZ = (Phase2DrawnInst > 0u) || (PC.ForcePostHiZ != 0u);

        if (!bNeedPostHiZ)
        {
            for (uint EntryIdx = 0u; EntryIdx < MAX_POST_HIZ_ENTRIES; ++EntryIdx)
            {
                const uint64_t EntryAddr = PC.PostHiZDispatchAddr + uint64_t(EntryIdx) * DISPATCH_CMD_STRIDE_BYTES;
                vk::RawBufferStore<uint>(EntryAddr + 0ULL, 0u, 4);
                vk::RawBufferStore<uint>(EntryAddr + 4ULL, 0u, 4);
                vk::RawBufferStore<uint>(EntryAddr + 8ULL, 0u, 4);
            }
        }
        else
        {
            uint EntryIdx = 0u;
            if (PC.HiZEvenMipSteps > 0u)
            {
                // Entry 0: 融合 LDS Pass ([16, 16, 1])，单次写出 Mip 0 .. EvenMipSteps
                const uint64_t EntryAddr = PC.PostHiZDispatchAddr;
                vk::RawBufferStore<uint>(EntryAddr + 0ULL, (PC.HiZWidth  + 15u) / 16u, 4);
                vk::RawBufferStore<uint>(EntryAddr + 4ULL, (PC.HiZHeight + 15u) / 16u, 4);
                vk::RawBufferStore<uint>(EntryAddr + 8ULL, 1u, 4);
                EntryIdx = 1u;
            }
            else
            {
                // Entry 0: 奇数分辨率回退路径 Mode 0 Mip 0 拷贝 ([8, 8, 1])
                const uint64_t EntryAddr = PC.PostHiZDispatchAddr;
                vk::RawBufferStore<uint>(EntryAddr + 0ULL, (PC.HiZWidth  + 7u) / 8u, 4);
                vk::RawBufferStore<uint>(EntryAddr + 4ULL, (PC.HiZHeight + 7u) / 8u, 4);
                vk::RawBufferStore<uint>(EntryAddr + 8ULL, 1u, 4);
                EntryIdx = 1u;
            }

            // 后续粗粒度 Mip (EvenMipSteps + 1 .. HiZMipCount - 1) 使用保守 3x3 Mode 1 ([8, 8, 1])
            for (uint Mip = PC.HiZEvenMipSteps + 1u; Mip < PC.HiZMipCount && EntryIdx < MAX_POST_HIZ_ENTRIES; ++Mip)
            {
                const uint MipW = max(1u, PC.HiZWidth  >> Mip);
                const uint MipH = max(1u, PC.HiZHeight >> Mip);
                const uint64_t EntryAddr = PC.PostHiZDispatchAddr + uint64_t(EntryIdx) * DISPATCH_CMD_STRIDE_BYTES;
                vk::RawBufferStore<uint>(EntryAddr + 0ULL, (MipW + 7u) / 8u, 4);
                vk::RawBufferStore<uint>(EntryAddr + 4ULL, (MipH + 7u) / 8u, 4);
                vk::RawBufferStore<uint>(EntryAddr + 8ULL, 1u, 4);
                ++EntryIdx;
            }

            // 尾部未用条目清零
            for (uint i = EntryIdx; i < MAX_POST_HIZ_ENTRIES; ++i)
            {
                const uint64_t EntryAddr = PC.PostHiZDispatchAddr + uint64_t(i) * DISPATCH_CMD_STRIDE_BYTES;
                vk::RawBufferStore<uint>(EntryAddr + 0ULL, 0u, 4);
                vk::RawBufferStore<uint>(EntryAddr + 4ULL, 0u, 4);
                vk::RawBufferStore<uint>(EntryAddr + 8ULL, 0u, 4);
            }
        }
    }
}
