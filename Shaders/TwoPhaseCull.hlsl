// =============================================================================
// TwoPhaseCull.hlsl - Stage 7 真 Two-Phase Hi-Z 遮挡剔除 + Wave 标量化 Mesh-Batched 合批压缩
//   - 双入口点编译:
//       CSMainPhase1 -> TwoPhaseCullPhase1.comp.spv (当前帧视锥 + 上一帧 Hi-Z 重投影)
//       CSMainPhase2 -> TwoPhaseCullPhase2.comp.spv (对 Phase 1 暂拒对象用当前帧 Hi-Z 精确补测)
//   - 采用 Mara & McGuire (2013) 解析切线包围球屏幕投影 + Reverse-Z 严格保守深度比较
//   - Wave 标量化按 MeshId 合批: 每 Wave 对每种活跃 Mesh 仅 1 次全局原子加，
//     直接写入 VisibleIdBuffer[BaseInstanceSlot + LocalSlot]，消除数千条单实例间接指令瓶颈
//   - 兼容 VK_EXT_descriptor_buffer 与 descriptorIndexing UpdateAfterBind 双模式
// =============================================================================

static const uint INSTANCE_FLAG_OCCLUDER     = 1u << 0;
static const uint CULL_FLAG_ENABLE_FRUSTUM   = 1u << 0;
static const uint CULL_FLAG_ENABLE_OCCLUSION = 1u << 1;

// VisibilityState 枚举
static const uint VIS_STATE_FRUSTUM_CULLED   = 0u;
static const uint VIS_STATE_DRAWN_PHASE1     = 1u;
static const uint VIS_STATE_TEST_IN_PHASE2   = 2u;

// 结构体字节步长 (与 C++ static_assert 严格一致)
static const uint     MAX_LOD_LEVELS            = 4u;
static const uint64_t MESH_INFO_STRIDE_BYTES    = 64ULL;
static const uint64_t MESH_SPHERE_OFFSET        = 16ULL;
static const uint64_t MESH_BASE_SLOT_OFFSET     = 32ULL;
static const uint64_t MESH_MESHLET_OFFSET       = 40ULL;
static const uint64_t MESH_MESHLET_COUNT        = 44ULL;
static const uint64_t MESH_ERROR_OFFSET         = 48ULL;
static const uint64_t INSTANCE_STRIDE_BYTES     = 176ULL;
static const uint64_t TASK_WORK_STRIDE_BYTES    = 16ULL;
static const uint     INDIRECT_CMD_STRIDE_BYTES = 20u;

// FGpuFrameData 字节偏移 (严格 640 字节)
static const uint64_t FRAME_VIEW_OFFSET         = 0ULL;
static const uint64_t FRAME_PROJ_OFFSET         = 64ULL;
static const uint64_t FRAME_PREV_VIEW_OFFSET    = 256ULL;
static const uint64_t FRAME_PREV_PROJ_OFFSET    = 320ULL;
static const uint64_t FRAME_CAMPOS_OFFSET       = 384ULL;
static const uint64_t FRAME_NEARFAR_HIZ_OFFSET  = 464ULL; // float4(NearZ, FarZ, HiZWidth, HiZHeight)
static const uint64_t FRAME_FRUSTUM_OFFSET      = 480ULL; // float4[6]
static const uint64_t FRAME_HIZ_META_OFFSET     = 592ULL; // uint4(HiZMipCount, bHiZValid, Pad0, Pad1)
static const uint64_t FRAME_LOD_PARAMS_OFFSET   = 624ULL; // float4(PixelErrorThreshold, bEnableLod, ShadowSubTexelMin, bEnableShadowSubTexelCull)

// FGpuInstanceData 字节偏移 (严格 176 字节)
static const uint64_t INST_SPHERE_OFFSET        = 128ULL;
static const uint64_t INST_META_OFFSET          = 160ULL; // x=BaseMeshId, y=MaterialId, z=Flags, w=Padding

// FGpuCullStats 字节偏移 (严格 80 字节)
static const uint STATS_PHASE1_DRAW_CALLS_OFFSET = 0u;
static const uint STATS_PHASE2_DRAW_CALLS_OFFSET = 4u;
static const uint STATS_TOTAL_INSTANCES_OFFSET   = 8u;
static const uint STATS_FRUSTUM_PASSED_OFFSET    = 12u;
static const uint STATS_PHASE1_DRAWN_INST_OFFSET = 16u;
static const uint STATS_PHASE2_DRAWN_INST_OFFSET = 20u;
static const uint STATS_PHASE1_OCCLUDED_OFFSET   = 24u;
static const uint STATS_FINAL_OCCLUDED_OFFSET    = 28u;
static const uint STATS_LOD_COUNTS_OFFSET        = 64u; // uint[4] at bytes 64..79

// 全局 Bindless 描述符数组
[[vk::binding(0, 0)]] SamplerState gSamplers[];
[[vk::binding(0, 1)]] Texture2D<float4> gTextures[];
[[vk::binding(0, 3)]] RWByteAddressBuffer gStorageBuffers[];

struct FTwoPhaseCullPushConstants
{
    uint64_t FrameDataAddr;
    uint64_t InstanceBufferAddr;
    uint64_t MeshInfoBufferAddr;
    uint64_t VisibleIdBufferAddr;
    uint64_t VisibilityStateBufferAddr;
    uint MeshCmdBufBindlessId;
    uint StatsBufferBindlessId;
    uint HiZTexBindlessId;
    uint HiZSamplerBindlessId;
    uint InstanceCount;
    uint CullFlags;
    uint64_t TaskWorkBufferAddr;
    uint TaskCmdBufBindlessId;
    uint bEmitTaskWork;
};

[[vk::push_constant]] FTwoPhaseCullPushConstants PC;

// 从列主序 4x4 矩阵地址加载并计算 Matrix * Vector
float4 LoadMulMat4(uint64_t MatrixAddr, float4 Vec)
{
    const float4 Col0 = vk::RawBufferLoad<float4>(MatrixAddr + 0ULL,  16);
    const float4 Col1 = vk::RawBufferLoad<float4>(MatrixAddr + 16ULL, 16);
    const float4 Col2 = vk::RawBufferLoad<float4>(MatrixAddr + 32ULL, 16);
    const float4 Col3 = vk::RawBufferLoad<float4>(MatrixAddr + 48ULL, 16);
    return Col0 * Vec.x + Col1 * Vec.y + Col2 * Vec.z + Col3 * Vec.w;
}

// =============================================================================
// Mara & McGuire (2013) 解析包围球屏幕投影 + Reverse-Z 4 角保守 Hi-Z 遮挡测试
// 返回值: true 表示 100% 被遮挡（或在 Phase 1 中位于上一帧视野之外，需延后至 Phase 2）
//         false 表示保守判定可见
// =============================================================================
bool IsSphereOccludedByHiZ(
    float4 WorldSphere,
    uint64_t ViewMatAddr,
    uint64_t ProjMatAddr,
    float NearZ,
    float HiZWidth,
    float HiZHeight,
    uint HiZMipCount,
    bool bIsPhase1)
{
    const float3 ViewCenter = LoadMulMat4(ViewMatAddr, float4(WorldSphere.xyz, 1.0)).xyz;
    const float Radius = WorldSphere.w;

    // 1. 相机后方与近平面保守保护
    if (bIsPhase1 && (ViewCenter.z - Radius >= 0.0))
    {
        // 上一帧完全位于相机后方，不在历史 Hi-Z 范围内 -> 延后至 Phase 2 用当前帧 Hi-Z 复测
        return true;
    }

    if (ViewCenter.z + Radius >= -NearZ)
    {
        // 包围球接触或跨越近平面 -> 保守判定可见（绝不误剔除）
        return false;
    }

    // 右手系视角朝向 -Z，前向正距离 cz = -ViewCenter.z > Radius
    const float cz = -ViewCenter.z;

    // 2. 加载列主序投影矩阵关键项 (GLM: Col0.x=P00, Col1.y=-P11, Col2.z=Near/(Far-Near), Col3.z=Near*Far/(Far-Near))
    const float P00 = abs(vk::RawBufferLoad<float4>(ProjMatAddr + 0ULL,  16).x);
    const float P11 = abs(vk::RawBufferLoad<float4>(ProjMatAddr + 16ULL, 16).y);
    const float P22 = vk::RawBufferLoad<float4>(ProjMatAddr + 32ULL, 16).z;
    const float P32 = vk::RawBufferLoad<float4>(ProjMatAddr + 48ULL, 16).z;

    // 3. Reverse-Z 包围球最近点精确 NDC Z（越大越近）
    const float zNear = cz - Radius;
    const float SphereNearestZ = P32 / zNear - P22;

    // 4. Mara & McGuire 解析切线边界 (XZ 水平面与 YZ 垂直面)
    const float cx = ViewCenter.x;
    const float cy = ViewCenter.y;
    const float r  = Radius;

    const float tx = sqrt(max(cx * cx + cz * cz - r * r, 0.0));
    const float LeftDenom  = tx * cz + r * cx;
    const float RightDenom = tx * cz - r * cx;
    const float MinNdcX = (LeftDenom  > 0.0) ? (((tx * cx - r * cz) / LeftDenom)  * P00) : -1.0;
    const float MaxNdcX = (RightDenom > 0.0) ? (((tx * cx + r * cz) / RightDenom) * P00) :  1.0;

    const float ty = sqrt(max(cy * cy + cz * cz - r * r, 0.0));
    const float BotDenom = ty * cz + r * cy;
    const float TopDenom = ty * cz - r * cy;
    const float MinViewY = (BotDenom > 0.0) ? ((ty * cy - r * cz) / BotDenom) : -1e6;
    const float MaxViewY = (TopDenom > 0.0) ? ((ty * cy + r * cz) / TopDenom) :  1e6;

    // Vulkan Y 翻转 (Proj[1][1] < 0): +Y 映射到屏幕顶部 (V=0)，-Y 映射到屏幕底部 (V=1)
    const float MinU = clamp(MinNdcX * 0.5 + 0.5, 0.0, 1.0);
    const float MaxU = clamp(MaxNdcX * 0.5 + 0.5, 0.0, 1.0);
    const float MinV = clamp((-MaxViewY * P11) * 0.5 + 0.5, 0.0, 1.0);
    const float MaxV = clamp((-MinViewY * P11) * 0.5 + 0.5, 0.0, 1.0);

    // 屏幕外保护：Phase 1 中若在上一帧完全离屏则交由 Phase 2 复测；Phase 2 中保守判定可见
    if (MaxU <= 0.0 || MinU >= 1.0 || MaxV <= 0.0 || MinV >= 1.0)
    {
        return bIsPhase1;
    }

    // 5. 保守 Mip 级别选择（保证屏幕包围盒在所选 Mip 下跨度 <= 1 个纹素）
    const float BoxWidthPx  = (MaxU - MinU) * HiZWidth;
    const float BoxHeightPx = (MaxV - MinV) * HiZHeight;
    const float MaxDimPx    = max(BoxWidthPx, BoxHeightPx);
    const float MipLevel    = clamp(ceil(log2(max(MaxDimPx, 1.0))), 0.0, float(HiZMipCount - 1u));

    // 6. 使用 Linear + VK_SAMPLER_REDUCTION_MODE_MIN 采样器采样 4 角并取最小值
    SamplerState HiZMinSampler = gSamplers[NonUniformResourceIndex(PC.HiZSamplerBindlessId)];
    Texture2D<float4> HiZTex   = gTextures[NonUniformResourceIndex(PC.HiZTexBindlessId)];

    const float D00 = HiZTex.SampleLevel(HiZMinSampler, float2(MinU, MinV), MipLevel).r;
    const float D10 = HiZTex.SampleLevel(HiZMinSampler, float2(MaxU, MinV), MipLevel).r;
    const float D01 = HiZTex.SampleLevel(HiZMinSampler, float2(MinU, MaxV), MipLevel).r;
    const float D11 = HiZTex.SampleLevel(HiZMinSampler, float2(MaxU, MaxV), MipLevel).r;
    const float HiZMinDepth = min(min(D00, D10), min(D01, D11));

    // 7. Reverse-Z 遮挡裁决：仅当包围球最近点严格远于足迹内最远深度时才判定 100% 被遮挡
    return (SphereNearestZ < HiZMinDepth);
}

// =============================================================================
// GPU-Driven 屏幕空间误差度量 Multi-LOD 选择器
//   - 根据投影像素误差 ScreenErrorPx = (LocalError * WorldScale * ProjScale) / SafeDist
//     自粗向细 (LOD3 -> LOD1) 选取满足 ScreenErrorPx <= PixelErrorThreshold 的最粗层级
//   - 若 LocalError == 0（如地面/标准立方体无简化层级）则跳过，保底使用 LOD0
// =============================================================================
uint SelectScreenSpaceLod(uint BaseMeshId, float4 WorldSphere)
{
    const float4 LodParams = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_LOD_PARAMS_OFFSET, 16);
    const float PixelErrorThreshold = LodParams.x;
    const bool bEnableLod = (LodParams.y > 0.5);

    if (!bEnableLod)
    {
        return 0u;
    }

    const float3 CameraPos = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_CAMPOS_OFFSET, 16).xyz;
    const float4 NearFarHiZ = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_NEARFAR_HIZ_OFFSET, 16);
    const float NearZ = NearFarHiZ.x;
    const float ScreenHeight = NearFarHiZ.w;

    const float P11 = abs(vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_PROJ_OFFSET + 16ULL, 16).y);
    const float ProjScale = P11 * ScreenHeight * 0.5;

    const float ViewDist = length(WorldSphere.xyz - CameraPos);
    const float SafeDist = max(ViewDist - WorldSphere.w, NearZ);

    const uint Lod0MeshId = BaseMeshId * MAX_LOD_LEVELS;
    const float LocalRadius = vk::RawBufferLoad<float4>(
        PC.MeshInfoBufferAddr + uint64_t(Lod0MeshId) * MESH_INFO_STRIDE_BYTES + MESH_SPHERE_OFFSET,
        16).w;
    const float WorldScale = WorldSphere.w / max(LocalRadius, 1e-4);

    [unroll]
    for (int Lod = 3; Lod >= 1; --Lod)
    {
        const uint CandidateMeshId = Lod0MeshId + uint(Lod);
        const float LocalError = vk::RawBufferLoad<float>(
            PC.MeshInfoBufferAddr + uint64_t(CandidateMeshId) * MESH_INFO_STRIDE_BYTES + MESH_ERROR_OFFSET,
            4);
        if (LocalError > 0.0)
        {
            const float ScreenErrorPx = (LocalError * WorldScale * ProjScale) / SafeDist;
            if (ScreenErrorPx <= PixelErrorThreshold)
            {
                return uint(Lod);
            }
        }
    }

    return 0u;
}

// =============================================================================
// Wave 级 LOD 分布原子统计（每 Wave 至多 4 次标量原子加）
// =============================================================================
void WaveAccumulateLodStats(bool bDraw, uint SelectedLod)
{
    const uint WaveLod0 = WaveActiveCountBits(bDraw && (SelectedLod == 0u));
    const uint WaveLod1 = WaveActiveCountBits(bDraw && (SelectedLod == 1u));
    const uint WaveLod2 = WaveActiveCountBits(bDraw && (SelectedLod == 2u));
    const uint WaveLod3 = WaveActiveCountBits(bDraw && (SelectedLod == 3u));

    if (WaveIsFirstLane())
    {
        RWByteAddressBuffer StatsBuf = gStorageBuffers[NonUniformResourceIndex(PC.StatsBufferBindlessId)];
        uint PrevVal = 0u;
        if (WaveLod0 > 0u) { StatsBuf.InterlockedAdd(STATS_LOD_COUNTS_OFFSET + 0u,  WaveLod0, PrevVal); }
        if (WaveLod1 > 0u) { StatsBuf.InterlockedAdd(STATS_LOD_COUNTS_OFFSET + 4u,  WaveLod1, PrevVal); }
        if (WaveLod2 > 0u) { StatsBuf.InterlockedAdd(STATS_LOD_COUNTS_OFFSET + 8u,  WaveLod2, PrevVal); }
        if (WaveLod3 > 0u) { StatsBuf.InterlockedAdd(STATS_LOD_COUNTS_OFFSET + 12u, WaveLod3, PrevVal); }
    }
}

// =============================================================================
// Wave 标量化按 LodMeshId 合批流压缩（必须在 Wave 统一控制流中调用）
//   - 每 Wave 对每种活跃 LodMeshId 仅执行 1 次全局原子加 MeshCmdBuf[LodMeshId].InstanceCount
//   - 将打包后的 ((SelectedLod & 0x3) << 30) | (InstanceId & 0x3FFFFFFF) 写入 VisibleIdBuffer
// =============================================================================
void WaveCompactMeshBatched(bool bDraw, uint InstanceId, uint LodMeshId, uint SelectedLod)
{
    bool bPending = bDraw;
    while (WaveActiveAnyTrue(bPending))
    {
        const uint ActiveMesh = WaveActiveMin(bPending ? LodMeshId : 0xFFFFFFFFu);
        const bool bMatches = bPending && (LodMeshId == ActiveMesh);
        const uint MatchCount = WaveActiveCountBits(bMatches);
        const uint LanePrefix = WavePrefixCountBits(bMatches);

        uint BaseLocalSlot = 0u;
        if (WaveIsFirstLane())
        {
            gStorageBuffers[NonUniformResourceIndex(PC.MeshCmdBufBindlessId)].InterlockedAdd(
                ActiveMesh * INDIRECT_CMD_STRIDE_BYTES + 4u,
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
            const uint PackedEntry = ((SelectedLod & 0x3u) << 30u) | (InstanceId & 0x3FFFFFFFu);
            vk::RawBufferStore<uint>(
                PC.VisibleIdBufferAddr + uint64_t(WriteSlot) * 4ULL,
                PackedEntry,
                4);
            bPending = false;
        }
    }
}

// =============================================================================
// Wave 级 Task Work 发射器（用于 VK_EXT_mesh_shader 硬件管线）
//   - 每个存活实例按选定 LodMeshId 的 ceil(MeshletCount / 32) 发射 1..N 个 16B FTaskWorkItem
//   - TaskWorkItem.w 携带 SelectedLod，每 Wave 仅执行 1 次全局原子加 TaskCmdBuf.GroupCountX
// =============================================================================
void WaveEmitTaskWork(bool bDraw, uint InstanceId, uint LodMeshId, uint SelectedLod)
{
    uint MeshletOffset = 0u;
    uint MeshletCount  = 0u;
    uint GroupCount    = 0u;

    if (bDraw)
    {
        const uint64_t MeshAddr = PC.MeshInfoBufferAddr + uint64_t(LodMeshId) * MESH_INFO_STRIDE_BYTES;
        MeshletOffset = vk::RawBufferLoad<uint>(MeshAddr + MESH_MESHLET_OFFSET, 4);
        MeshletCount  = vk::RawBufferLoad<uint>(MeshAddr + MESH_MESHLET_COUNT, 4);
        GroupCount    = (MeshletCount + 31u) >> 5;
    }

    const uint WaveTotalGroups = WaveActiveSum(GroupCount);
    if (WaveTotalGroups == 0u)
    {
        return;
    }

    const uint LaneGroupOffset = WavePrefixSum(GroupCount);
    uint WaveBaseSlot = 0u;
    if (WaveIsFirstLane())
    {
        gStorageBuffers[NonUniformResourceIndex(PC.TaskCmdBufBindlessId)].InterlockedAdd(
            0u,
            WaveTotalGroups,
            WaveBaseSlot);
    }
    WaveBaseSlot = WaveReadLaneFirst(WaveBaseSlot);

    if (bDraw)
    {
        for (uint GroupIdx = 0u; GroupIdx < GroupCount; ++GroupIdx)
        {
            const uint LocalBase = GroupIdx * 32u;
            const uint Count = min(32u, MeshletCount - LocalBase);
            const uint64_t DstAddr = PC.TaskWorkBufferAddr + uint64_t(WaveBaseSlot + LaneGroupOffset + GroupIdx) * TASK_WORK_STRIDE_BYTES;
            vk::RawBufferStore<uint4>(DstAddr, uint4(InstanceId, MeshletOffset + LocalBase, Count, SelectedLod), 16);
        }
    }
}

// =============================================================================
// Phase 1 Compute Entry: 当前帧视锥剔除 + 上一帧 Hi-Z 时序重投影预测 + Multi-LOD 选级与合批压缩
// =============================================================================
[numthreads(64, 1, 1)]
void CSMainPhase1(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    const uint InstanceId = DispatchThreadID.x;
    const bool bInBounds = (InstanceId < PC.InstanceCount);

    bool bFrustumVisible = false;
    bool bPhase1Rejected = false;
    bool bDrawPhase1 = false;
    uint LodMeshId = 0u;
    uint SelectedLod = 0u;

    if (bInBounds)
    {
        const uint64_t InstAddr = PC.InstanceBufferAddr + uint64_t(InstanceId) * INSTANCE_STRIDE_BYTES;
        const float4 WorldSphere = vk::RawBufferLoad<float4>(InstAddr + INST_SPHERE_OFFSET, 16);

        // 1. 当前帧 6 平面视锥体剔除
        bFrustumVisible = true;
        if ((PC.CullFlags & CULL_FLAG_ENABLE_FRUSTUM) != 0u)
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
                    bFrustumVisible = false;
                    break;
                }
            }
        }

        if (!bFrustumVisible)
        {
            vk::RawBufferStore<uint>(
                PC.VisibilityStateBufferAddr + uint64_t(InstanceId) * 4ULL,
                VIS_STATE_FRUSTUM_CULLED,
                4);
        }
        else
        {
            const uint4 InstMeta = vk::RawBufferLoad<uint4>(InstAddr + INST_META_OFFSET, 16);
            const uint BaseMeshId = InstMeta.x;
            const uint InstFlags  = InstMeta.z;

            const uint4 HiZMeta = vk::RawBufferLoad<uint4>(PC.FrameDataAddr + FRAME_HIZ_META_OFFSET, 16);
            const uint HiZMipCount = HiZMeta.x;
            const uint bHiZValid   = HiZMeta.y;

            const bool bRunOcclusion =
                ((PC.CullFlags & CULL_FLAG_ENABLE_OCCLUSION) != 0u) &&
                (bHiZValid != 0u) &&
                (HiZMipCount > 0u) &&
                ((InstFlags & INSTANCE_FLAG_OCCLUDER) == 0u);

            if (bRunOcclusion)
            {
                const float4 NearFarHiZ = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_NEARFAR_HIZ_OFFSET, 16);
                const bool bOccludedPrev = IsSphereOccludedByHiZ(
                    WorldSphere,
                    PC.FrameDataAddr + FRAME_PREV_VIEW_OFFSET,
                    PC.FrameDataAddr + FRAME_PREV_PROJ_OFFSET,
                    NearFarHiZ.x,
                    NearFarHiZ.z,
                    NearFarHiZ.w,
                    HiZMipCount,
                    true);

                if (bOccludedPrev)
                {
                    bPhase1Rejected = true;
                }
            }

            if (bPhase1Rejected)
            {
                vk::RawBufferStore<uint>(
                    PC.VisibilityStateBufferAddr + uint64_t(InstanceId) * 4ULL,
                    VIS_STATE_TEST_IN_PHASE2,
                    4);
            }
            else
            {
                bDrawPhase1 = true;
                SelectedLod = SelectScreenSpaceLod(BaseMeshId, WorldSphere);
                LodMeshId   = BaseMeshId * MAX_LOD_LEVELS + SelectedLod;
                vk::RawBufferStore<uint>(
                    PC.VisibilityStateBufferAddr + uint64_t(InstanceId) * 4ULL,
                    VIS_STATE_DRAWN_PHASE1,
                    4);
            }
        }
    }

    // 统一控制流下的 Wave 级原子统计
    const uint WaveFrustumCount  = WaveActiveCountBits(bFrustumVisible);
    const uint WaveRejectedCount = WaveActiveCountBits(bPhase1Rejected);
    const uint WaveDrawCount     = WaveActiveCountBits(bDrawPhase1);

    if (WaveFrustumCount > 0u && WaveIsFirstLane())
    {
        uint PrevVal = 0u;
        gStorageBuffers[NonUniformResourceIndex(PC.StatsBufferBindlessId)].InterlockedAdd(
            STATS_FRUSTUM_PASSED_OFFSET,
            WaveFrustumCount,
            PrevVal);
    }

    if (WaveRejectedCount > 0u && WaveIsFirstLane())
    {
        uint PrevVal = 0u;
        gStorageBuffers[NonUniformResourceIndex(PC.StatsBufferBindlessId)].InterlockedAdd(
            STATS_PHASE1_OCCLUDED_OFFSET,
            WaveRejectedCount,
            PrevVal);
    }

    if (WaveDrawCount > 0u && WaveIsFirstLane())
    {
        uint PrevVal = 0u;
        gStorageBuffers[NonUniformResourceIndex(PC.StatsBufferBindlessId)].InterlockedAdd(
            STATS_PHASE1_DRAWN_INST_OFFSET,
            WaveDrawCount,
            PrevVal);
    }

    WaveAccumulateLodStats(bDrawPhase1, SelectedLod);

    // 按当前渲染模式分派：Mesh Shader 发射 TaskWorkItem 或 Indirect 按 LodMeshId 合批压缩
    if (PC.bEmitTaskWork != 0u)
    {
        WaveEmitTaskWork(bDrawPhase1, InstanceId, LodMeshId, SelectedLod);
    }
    else
    {
        WaveCompactMeshBatched(bDrawPhase1, InstanceId, LodMeshId, SelectedLod);
    }
}

// =============================================================================
// Phase 2 Compute Entry: 对 Phase 1 暂拒实例用当前帧 Hi-Z 精确复测 + Multi-LOD 选级与合批压缩
// =============================================================================
[numthreads(64, 1, 1)]
void CSMainPhase2(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    const uint InstanceId = DispatchThreadID.x;
    const bool bInBounds = (InstanceId < PC.InstanceCount);

    bool bDrawPhase2 = false;
    bool bFinalOccluded = false;
    uint LodMeshId = 0u;
    uint SelectedLod = 0u;

    if (bInBounds)
    {
        const uint VisState = vk::RawBufferLoad<uint>(
            PC.VisibilityStateBufferAddr + uint64_t(InstanceId) * 4ULL,
            4);

        if (VisState == VIS_STATE_TEST_IN_PHASE2)
        {
            const uint64_t InstAddr = PC.InstanceBufferAddr + uint64_t(InstanceId) * INSTANCE_STRIDE_BYTES;
            const float4 WorldSphere = vk::RawBufferLoad<float4>(InstAddr + INST_SPHERE_OFFSET, 16);
            const uint4 HiZMeta      = vk::RawBufferLoad<uint4>(PC.FrameDataAddr + FRAME_HIZ_META_OFFSET, 16);
            const float4 NearFarHiZ  = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_NEARFAR_HIZ_OFFSET, 16);

            const bool bStillOccluded = IsSphereOccludedByHiZ(
                WorldSphere,
                PC.FrameDataAddr + FRAME_VIEW_OFFSET,
                PC.FrameDataAddr + FRAME_PROJ_OFFSET,
                NearFarHiZ.x,
                NearFarHiZ.z,
                NearFarHiZ.w,
                HiZMeta.x,
                false);

            if (bStillOccluded)
            {
                bFinalOccluded = true;
            }
            else
            {
                bDrawPhase2 = true;
                const uint BaseMeshId = vk::RawBufferLoad<uint>(InstAddr + INST_META_OFFSET, 4);
                SelectedLod = SelectScreenSpaceLod(BaseMeshId, WorldSphere);
                LodMeshId   = BaseMeshId * MAX_LOD_LEVELS + SelectedLod;
            }
        }
    }

    // 统一控制流下的 Wave 级原子统计
    const uint WaveFinalOccludedCount = WaveActiveCountBits(bFinalOccluded);
    const uint WaveDrawCount          = WaveActiveCountBits(bDrawPhase2);

    if (WaveFinalOccludedCount > 0u && WaveIsFirstLane())
    {
        uint PrevVal = 0u;
        gStorageBuffers[NonUniformResourceIndex(PC.StatsBufferBindlessId)].InterlockedAdd(
            STATS_FINAL_OCCLUDED_OFFSET,
            WaveFinalOccludedCount,
            PrevVal);
    }

    if (WaveDrawCount > 0u && WaveIsFirstLane())
    {
        uint PrevVal = 0u;
        gStorageBuffers[NonUniformResourceIndex(PC.StatsBufferBindlessId)].InterlockedAdd(
            STATS_PHASE2_DRAWN_INST_OFFSET,
            WaveDrawCount,
            PrevVal);
    }

    WaveAccumulateLodStats(bDrawPhase2, SelectedLod);

    // 按当前渲染模式分派：Mesh Shader 发射 TaskWorkItem 或 Indirect 按 LodMeshId 合批压缩
    if (PC.bEmitTaskWork != 0u)
    {
        WaveEmitTaskWork(bDrawPhase2, InstanceId, LodMeshId, SelectedLod);
    }
    else
    {
        WaveCompactMeshBatched(bDrawPhase2, InstanceId, LodMeshId, SelectedLod);
    }
}
