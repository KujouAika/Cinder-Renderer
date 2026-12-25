// =============================================================================
// MeshletPbr.hlsl - Stage 8 (Phase X-A) 硬件 Mesh Shader (VK_EXT_mesh_shader) 管线
//   - 三入口点编译:
//       ASMain (as_6_6) -> MeshletPbr.task.spv: 逐 Meshlet 视锥 / 背面法线圆锥 / Hi-Z 剔除 + Payload 压缩
//       MSMain (ms_6_6) -> MeshletPbr.mesh.spv: 纯 BDA 顶点拉取 + 压缩三角形解包 + 逐图元 MeshletId 输出
//       PSMain (ps_6_6) -> MeshletPbr.frag.spv: 完整 Bindless PBR 着色 + --viz meshlets 聚类调试着色
//   - 兼容 VK_EXT_descriptor_buffer 与 descriptorIndexing UpdateAfterBind 双模式
// =============================================================================

static const float PI = 3.14159265359;

// 逐 Meshlet 剔除标志位（与 C++ MESHLET_CULL_FLAG_* 严格一致）
static const uint MESHLET_CULL_FLAG_FRUSTUM = 1u << 0;
static const uint MESHLET_CULL_FLAG_CONE    = 1u << 1;
static const uint MESHLET_CULL_FLAG_HIZ     = 1u << 2;

// 结构体字节步长（与 C++ static_assert 严格一致）
static const uint64_t VERTEX_STRIDE_BYTES    = 48ULL;
static const uint64_t INSTANCE_STRIDE_BYTES  = 176ULL;
static const uint64_t MATERIAL_STRIDE_BYTES  = 64ULL;
static const uint64_t MESHLET_STRIDE_BYTES   = 64ULL;
static const uint64_t TASK_WORK_STRIDE_BYTES = 16ULL;

// FGpuFrameData 字节偏移 (严格 656 字节)
static const uint64_t FRAME_VIEW_OFFSET        = 0ULL;
static const uint64_t FRAME_PROJ_OFFSET        = 64ULL;
static const uint64_t FRAME_VIEWPROJ_OFFSET    = 128ULL;
static const uint64_t FRAME_CAMPOS_OFFSET      = 384ULL;
static const uint64_t FRAME_SUNDIR_OFFSET      = 400ULL;
static const uint64_t FRAME_SUNCOLOR_OFFSET    = 416ULL;
static const uint64_t FRAME_SKYCOLOR_OFFSET    = 432ULL;
static const uint64_t FRAME_GNDCOLOR_OFFSET    = 448ULL;
static const uint64_t FRAME_NEARFAR_HIZ_OFFSET = 464ULL;
static const uint64_t FRAME_FRUSTUM_OFFSET     = 480ULL;
static const uint64_t FRAME_HIZ_META_OFFSET    = 592ULL;
static const uint64_t FRAME_SKYFLAGS_OFFSET    = 648ULL;

// FGpuInstanceData 字节偏移 (严格 176 字节)
static const uint64_t INST_MODEL_OFFSET        = 0ULL;
static const uint64_t INST_NORMAL_OFFSET       = 64ULL;
static const uint64_t INST_TINT_OFFSET         = 144ULL;
static const uint64_t INST_META_OFFSET         = 160ULL;

// FGpuMaterialData 字节偏移 (严格 64 字节)
static const uint64_t MAT_BASECOLOR_OFFSET     = 0ULL;
static const uint64_t MAT_EMISSIVE_OFFSET      = 16ULL;
static const uint64_t MAT_TEXIDS_OFFSET        = 32ULL;
static const uint64_t MAT_FACTORS_OFFSET       = 48ULL;

// FGpuMeshlet 字节偏移 (严格 64 字节)
static const uint64_t MESHLET_SPHERE_OFFSET    = 0ULL;
static const uint64_t MESHLET_CONE_APEX_OFFSET = 16ULL;
static const uint64_t MESHLET_CONE_AXIS_OFFSET = 32ULL;
static const uint64_t MESHLET_META_OFFSET      = 48ULL; // x=VertexOffset, y=TriangleOffset, z=VertexCount, w=TriangleCount

// FGpuCullStats Meshlet 与混合光栅化统计字节偏移 (严格 96 字节结构体)
static const uint STATS_MESHLETS_TOTAL_OFFSET          = 32u;
static const uint STATS_MESHLETS_FRUSTUM_CULLED_OFFSET = 36u;
static const uint STATS_MESHLETS_CONE_CULLED_OFFSET    = 40u;
static const uint STATS_MESHLETS_HIZ_CULLED_OFFSET     = 44u;
static const uint STATS_MESHLETS_EMITTED_OFFSET        = 48u;
static const uint STATS_HW_MESHLETS_OFFSET             = 80u;
static const uint STATS_SW_MESHLETS_OFFSET             = 84u;

// 全局 Bindless 描述符数组
[[vk::binding(0, 0)]] SamplerState gSamplers[];
[[vk::binding(0, 1)]] Texture2D<float4> gTextures[];
[[vk::binding(0, 3)]] RWByteAddressBuffer gStorageBuffers[];

#include "SdfCommon.hlsli"
#include "ShadowCommon.hlsli"
#include "RadianceCacheCommon.hlsli"

struct FMeshletPbrPushConstants
{
    uint64_t VertexBufferAddr;
    uint64_t FrameDataAddr;
    uint64_t InstanceBufferAddr;
    uint64_t MaterialBufferAddr;
    uint64_t MeshletBufferAddr;
    uint64_t MeshletVertexBufferAddr;
    uint64_t MeshletTriangleBufferAddr;
    uint64_t TaskWorkBufferAddr;
    uint StatsBufferBindlessId;
    uint HiZTexBindlessId;
    uint HiZSamplerBindlessId;
    uint PassPhase;
    uint VizMode;
    uint MeshletCullFlags;
    uint64_t SwWorkBufferAddr;
    uint SwCmdBufBindlessId;
    float SwRasterThresholdPx;
    uint MaxSwWorkItems;
    uint bEnableHybridRouting;
};

[[vk::push_constant]] FMeshletPbrPushConstants PC;

// Task -> Mesh 负载（单组最多派发 32 个存活 Meshlet）
struct FMeshletPayload
{
    uint InstanceId;
    uint MeshletIds[32];
};

// 逐顶点输出（与 BindlessPbr.hlsl 完全对齐以确保像素级一致性）
struct FMSVertexOut
{
    float4 ClipPos      : SV_POSITION;
    float3 WorldPos     : TEXCOORD0;
    float3 WorldNorm    : TEXCOORD1;
    float4 WorldTangent : TEXCOORD2;
    float2 UV           : TEXCOORD3;
    nointerpolation uint InstanceIndex : TEXCOORD4;
};

// 逐图元输出（传递 MeshletId 用于 --viz meshlets 聚类可视化）
struct FMSPrimOut
{
    nointerpolation uint MeshletId : TEXCOORD5;
};

// 从列主序 4x4 矩阵地址加载并计算 Matrix * Vector
float4 LoadMulMat4(uint64_t MatrixAddr, float4 Vec)
{
    const float4 Col0 = vk::RawBufferLoad<float4>(MatrixAddr + 0ULL,  16);
    const float4 Col1 = vk::RawBufferLoad<float4>(MatrixAddr + 16ULL, 16);
    const float4 Col2 = vk::RawBufferLoad<float4>(MatrixAddr + 32ULL, 16);
    const float4 Col3 = vk::RawBufferLoad<float4>(MatrixAddr + 48ULL, 16);
    return Col0 * Vec.x + Col1 * Vec.y + Col2 * Vec.z + Col3 * Vec.w;
}

float3 LoadMulMat3(uint64_t MatrixAddr, float3 Vec)
{
    const float3 Col0 = vk::RawBufferLoad<float4>(MatrixAddr + 0ULL,  16).xyz;
    const float3 Col1 = vk::RawBufferLoad<float4>(MatrixAddr + 16ULL, 16).xyz;
    const float3 Col2 = vk::RawBufferLoad<float4>(MatrixAddr + 32ULL, 16).xyz;
    return Col0 * Vec.x + Col1 * Vec.y + Col2 * Vec.z;
}

// =============================================================================
// Mara & McGuire (2013) 解析包围球屏幕投影 + Reverse-Z 4 角保守 Hi-Z 遮挡测试
// 用于 Phase 2 逐 Meshlet 遮挡剔除（针对当前帧 Mid-Frame Hi-Z）
// =============================================================================
bool IsSphereOccludedByHiZ(
    float4 WorldSphere,
    uint64_t ViewMatAddr,
    uint64_t ProjMatAddr,
    float NearZ,
    float HiZWidth,
    float HiZHeight,
    uint HiZMipCount)
{
    const float3 ViewCenter = LoadMulMat4(ViewMatAddr, float4(WorldSphere.xyz, 1.0)).xyz;
    const float Radius = WorldSphere.w;

    if (ViewCenter.z + Radius >= -NearZ)
    {
        return false;
    }

    const float cz = -ViewCenter.z;

    const float P00 = abs(vk::RawBufferLoad<float4>(ProjMatAddr + 0ULL,  16).x);
    const float P11 = abs(vk::RawBufferLoad<float4>(ProjMatAddr + 16ULL, 16).y);
    const float P22 = vk::RawBufferLoad<float4>(ProjMatAddr + 32ULL, 16).z;
    const float P32 = vk::RawBufferLoad<float4>(ProjMatAddr + 48ULL, 16).z;

    const float zNear = cz - Radius;
    const float SphereNearestZ = P32 / zNear - P22;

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

    const float MinU = clamp(MinNdcX * 0.5 + 0.5, 0.0, 1.0);
    const float MaxU = clamp(MaxNdcX * 0.5 + 0.5, 0.0, 1.0);
    const float MinV = clamp((-MaxViewY * P11) * 0.5 + 0.5, 0.0, 1.0);
    const float MaxV = clamp((-MinViewY * P11) * 0.5 + 0.5, 0.0, 1.0);

    if (MaxU <= 0.0 || MinU >= 1.0 || MaxV <= 0.0 || MinV >= 1.0)
    {
        return false;
    }

    const float BoxWidthPx  = (MaxU - MinU) * HiZWidth;
    const float BoxHeightPx = (MaxV - MinV) * HiZHeight;
    const float MaxDimPx    = max(BoxWidthPx, BoxHeightPx);
    const float MipLevel    = clamp(ceil(log2(max(MaxDimPx, 1.0))), 0.0, float(HiZMipCount - 1u));

    SamplerState HiZMinSampler = gSamplers[NonUniformResourceIndex(PC.HiZSamplerBindlessId)];
    Texture2D<float4> HiZTex   = gTextures[NonUniformResourceIndex(PC.HiZTexBindlessId)];

    const float D00 = HiZTex.SampleLevel(HiZMinSampler, float2(MinU, MinV), MipLevel).r;
    const float D10 = HiZTex.SampleLevel(HiZMinSampler, float2(MaxU, MinV), MipLevel).r;
    const float D01 = HiZTex.SampleLevel(HiZMinSampler, float2(MinU, MaxV), MipLevel).r;
    const float D11 = HiZTex.SampleLevel(HiZMinSampler, float2(MaxU, MaxV), MipLevel).r;
    const float HiZMinDepth = min(min(D00, D10), min(D01, D11));

    return (SphereNearestZ < HiZMinDepth);
}

// =============================================================================
// Mara & McGuire (2013) 保守屏幕空间投影尺寸计算（供动态 HW/SW 分流路由使用）
//   - 若包围球触及或跨越近平面，设置 OutCrossesNearPlane = true，强制路由至 HW
//   - 使用未裁剪 NDC 宽高计算屏幕像素直径，防止屏幕边缘超大簇被误判为微簇
// =============================================================================
float ComputeSphereScreenDimPx(
    float4 WorldSphere,
    uint64_t ViewMatAddr,
    uint64_t ProjMatAddr,
    float NearZ,
    float ScreenWidth,
    float ScreenHeight,
    out bool OutCrossesNearPlane)
{
    OutCrossesNearPlane = false;
    const float3 ViewCenter = LoadMulMat4(ViewMatAddr, float4(WorldSphere.xyz, 1.0)).xyz;
    const float Radius = WorldSphere.w;

    if (ViewCenter.z + Radius >= -NearZ)
    {
        OutCrossesNearPlane = true;
        return 0.0;
    }

    const float cz = -ViewCenter.z;
    const float cx = ViewCenter.x;
    const float cy = ViewCenter.y;
    const float r  = Radius;

    const float P00 = abs(vk::RawBufferLoad<float4>(ProjMatAddr + 0ULL,  16).x);
    const float P11 = abs(vk::RawBufferLoad<float4>(ProjMatAddr + 16ULL, 16).y);

    const float tx = sqrt(max(cx * cx + cz * cz - r * r, 0.0));
    const float LeftDenom  = tx * cz + r * cx;
    const float RightDenom = tx * cz - r * cx;

    const float ty = sqrt(max(cy * cy + cz * cz - r * r, 0.0));
    const float BotDenom = ty * cz + r * cy;
    const float TopDenom = ty * cz - r * cy;

    if (LeftDenom <= 0.0 || RightDenom <= 0.0 || BotDenom <= 0.0 || TopDenom <= 0.0)
    {
        OutCrossesNearPlane = true;
        return 0.0;
    }

    const float MinNdcX = ((tx * cx - r * cz) / LeftDenom)  * P00;
    const float MaxNdcX = ((tx * cx + r * cz) / RightDenom) * P00;
    const float MinViewY = (ty * cy - r * cz) / BotDenom;
    const float MaxViewY = (ty * cy + r * cz) / TopDenom;

    const float WidthPx  = max(MaxNdcX - MinNdcX, 0.0) * 0.5 * ScreenWidth;
    const float HeightPx = max(MaxViewY - MinViewY, 0.0) * P11 * 0.5 * ScreenHeight;
    return max(WidthPx, HeightPx);
}

// =============================================================================
// Task / Amplification Shader (ASMain):
//   每 32 线程组读取 1 条 FTaskWorkItem，并行测试最多 32 个 Meshlet 的:
//     1) 6 平面视锥体剔除
//     2) 100% 数学保守背面法线圆锥剔除（仅对等比缩放且 ConeCutoff < 1 的簇启用）
//     3) 逐 Meshlet 当前帧 Hi-Z 遮挡剔除（Phase 2）
//   通过 Wave + LDS 压缩存活 MeshletId 至 Payload，动态调用 DispatchMesh(VisibleCount, 1, 1, Payload)
// =============================================================================
groupshared FMeshletPayload gPayload;
groupshared uint gVisibleCount;

[numthreads(32, 1, 1)]
void ASMain(
    uint3 GroupID : SV_GroupID,
    uint3 GroupThreadID : SV_GroupThreadID)
{
    const uint Lane = GroupThreadID.x;
    const uint4 WorkItem = vk::RawBufferLoad<uint4>(
        PC.TaskWorkBufferAddr + uint64_t(GroupID.x) * TASK_WORK_STRIDE_BYTES,
        16);

    const uint InstanceId    = WorkItem.x;
    const uint MeshletOffset = WorkItem.y;
    const uint MeshletCount  = WorkItem.z;
    const uint LodLevel      = WorkItem.w & 0x3u;

    if (Lane == 0u)
    {
        gVisibleCount = 0u;
        // 打包 ((LodLevel & 0x3) << 30) | (InstanceId & 0x3FFFFFFF) 以零负载增重透传 LOD 级别
        gPayload.InstanceId = (LodLevel << 30u) | (InstanceId & 0x3FFFFFFFu);
    }
    GroupMemoryBarrierWithGroupSync();

    const bool bActive = (Lane < MeshletCount);
    const uint MeshletId = MeshletOffset + Lane;

    bool bFrustumCulled = false;
    bool bConeCulled    = false;
    bool bHiZCulled     = false;
    bool bVisible       = false;
    bool bWantSw        = false;

    if (bActive)
    {
        const uint64_t InstAddr = PC.InstanceBufferAddr + uint64_t(InstanceId) * INSTANCE_STRIDE_BYTES;
        const float4 ModelCol0 = vk::RawBufferLoad<float4>(InstAddr + INST_MODEL_OFFSET + 0ULL,  16);
        const float4 ModelCol1 = vk::RawBufferLoad<float4>(InstAddr + INST_MODEL_OFFSET + 16ULL, 16);
        const float4 ModelCol2 = vk::RawBufferLoad<float4>(InstAddr + INST_MODEL_OFFSET + 32ULL, 16);
        const float4 ModelCol3 = vk::RawBufferLoad<float4>(InstAddr + INST_MODEL_OFFSET + 48ULL, 16);

        const float ScaleX = length(ModelCol0.xyz);
        const float ScaleY = length(ModelCol1.xyz);
        const float ScaleZ = length(ModelCol2.xyz);
        const float MaxScale = max(max(ScaleX, ScaleY), ScaleZ);
        const float MinScale = min(min(ScaleX, ScaleY), ScaleZ);
        const bool bPositiveDet = (dot(cross(ModelCol0.xyz, ModelCol1.xyz), ModelCol2.xyz) > 0.0);
        const bool bUniformScale =
            bPositiveDet &&
            (MinScale > 1e-5) &&
            (MaxScale <= MinScale * 1.05);

        const uint64_t MeshletAddr = PC.MeshletBufferAddr + uint64_t(MeshletId) * MESHLET_STRIDE_BYTES;
        const float4 LocalSphere = vk::RawBufferLoad<float4>(MeshletAddr + MESHLET_SPHERE_OFFSET, 16);

        const float3 WorldCenter =
            ModelCol0.xyz * LocalSphere.x +
            ModelCol1.xyz * LocalSphere.y +
            ModelCol2.xyz * LocalSphere.z +
            ModelCol3.xyz;
        const float WorldRadius = LocalSphere.w * MaxScale;
        const float4 WorldSphere = float4(WorldCenter, WorldRadius);

        // 1. 逐 Meshlet 6 平面视锥体剔除
        if ((PC.MeshletCullFlags & MESHLET_CULL_FLAG_FRUSTUM) != 0u)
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
                    bFrustumCulled = true;
                    break;
                }
            }
        }

        // 2. 逐 Meshlet 精确保守背面法线圆锥剔除（精确 ConeApex 推导 + 共面簇支持非均匀缩放）
        if (!bFrustumCulled &&
            ((PC.MeshletCullFlags & MESHLET_CULL_FLAG_CONE) != 0u) &&
            bPositiveDet)
        {
            const float4 ConeApexCutoff = vk::RawBufferLoad<float4>(MeshletAddr + MESHLET_CONE_APEX_OFFSET, 16);
            const float ConeCutoff = ConeApexCutoff.w;
            if (ConeCutoff < 1.0)
            {
                const float4 ConeAxisPlanar = vk::RawBufferLoad<float4>(MeshletAddr + MESHLET_CONE_AXIS_OFFSET, 16);
                const bool bIsPlanar = (ConeAxisPlanar.w > 0.5);
                if (bUniformScale || bIsPlanar)
                {
                    const float3 WorldConeApex =
                        ModelCol0.xyz * ConeApexCutoff.x +
                        ModelCol1.xyz * ConeApexCutoff.y +
                        ModelCol2.xyz * ConeApexCutoff.z +
                        ModelCol3.xyz;
                    const float3 WorldConeAxis = normalize(LoadMulMat3(InstAddr + INST_NORMAL_OFFSET, ConeAxisPlanar.xyz));
                    const float3 CameraPos = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_CAMPOS_OFFSET, 16).xyz;
                    const float3 ViewDir = WorldConeApex - CameraPos;
                    const float Dist = length(ViewDir);

                    if ((Dist > 1e-4) && (dot(ViewDir, WorldConeAxis) > ConeCutoff * Dist))
                    {
                        bConeCulled = true;
                    }
                }
            }
        }

        // 3. 逐 Meshlet 当前帧 Hi-Z 遮挡剔除（仅在 Phase 2 且 Hi-Z 有效时启用，确保 0 帧反遮挡伪影）
        if (!bFrustumCulled && !bConeCulled &&
            ((PC.MeshletCullFlags & MESHLET_CULL_FLAG_HIZ) != 0u))
        {
            const uint4 HiZMeta = vk::RawBufferLoad<uint4>(PC.FrameDataAddr + FRAME_HIZ_META_OFFSET, 16);
            if (HiZMeta.x > 0u)
            {
                const float4 NearFarHiZ = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_NEARFAR_HIZ_OFFSET, 16);
                if (IsSphereOccludedByHiZ(
                    WorldSphere,
                    PC.FrameDataAddr + FRAME_VIEW_OFFSET,
                    PC.FrameDataAddr + FRAME_PROJ_OFFSET,
                    NearFarHiZ.x,
                    NearFarHiZ.z,
                    NearFarHiZ.w,
                    HiZMeta.x))
                {
                    bHiZCulled = true;
                }
            }
        }

        bVisible = (!bFrustumCulled && !bConeCulled && !bHiZCulled);

        // 4. Stage 14 动态 HW/SW 分流路由：小于 SwRasterThresholdPx 且不跨近平面的微簇送入计算软光栅队列
        if (bVisible &&
            PC.bEnableHybridRouting != 0u &&
            PC.SwRasterThresholdPx > 0.0 &&
            PC.MaxSwWorkItems > 0u)
        {
            const float4 NearFarHiZ = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_NEARFAR_HIZ_OFFSET, 16);
            bool bCrossesNearPlane = false;
            const float MaxDimPx = ComputeSphereScreenDimPx(
                WorldSphere,
                PC.FrameDataAddr + FRAME_VIEW_OFFSET,
                PC.FrameDataAddr + FRAME_PROJ_OFFSET,
                NearFarHiZ.x,
                NearFarHiZ.z,
                NearFarHiZ.w,
                bCrossesNearPlane);
            if (!bCrossesNearPlane && MaxDimPx > 0.0 && MaxDimPx < PC.SwRasterThresholdPx)
            {
                bWantSw = true;
            }
        }
    }

    // 5. Wave 级聚合分配 SW 光栅化工作项槽位；若队列溢出则在同一线程组内自动安全回退至 HW 管线
    const uint WaveWantSw   = WaveActiveCountBits(bWantSw);
    const uint SwLanePrefix = WavePrefixCountBits(bWantSw);
    uint SwWaveBase = 0u;

    if (WaveWantSw > 0u)
    {
        if (WaveIsFirstLane())
        {
            gStorageBuffers[NonUniformResourceIndex(PC.SwCmdBufBindlessId)].InterlockedAdd(0u, WaveWantSw, SwWaveBase);
        }
        SwWaveBase = WaveReadLaneFirst(SwWaveBase);
    }

    const uint SwSlot = SwWaveBase + SwLanePrefix;
    const bool bRouteSw = bWantSw && (SwSlot < PC.MaxSwWorkItems);
    const bool bRouteHw = bVisible && !bRouteSw;

    if (bRouteSw)
    {
        const uint64_t DstAddr = PC.SwWorkBufferAddr + uint64_t(SwSlot) * 16ULL;
        vk::RawBufferStore<uint4>(DstAddr, uint4(InstanceId, MeshletId, LodLevel, PC.PassPhase), 16);
    }

    // 统一控制流下的 Wave 级原子统计 (Total == FrustumCulled + ConeCulled + HiZCulled + Emitted, Emitted == Hw + Sw)
    const uint WaveTotal   = WaveActiveCountBits(bActive);
    const uint WaveFrustum = WaveActiveCountBits(bFrustumCulled);
    const uint WaveCone    = WaveActiveCountBits(bConeCulled);
    const uint WaveHiZ     = WaveActiveCountBits(bHiZCulled);
    const uint WaveVis     = WaveActiveCountBits(bVisible);
    const uint WaveHw      = WaveActiveCountBits(bRouteHw);
    const uint WaveSw      = WaveActiveCountBits(bRouteSw);
    const uint LanePrefix  = WavePrefixCountBits(bRouteHw);

    if (WaveIsFirstLane())
    {
        RWByteAddressBuffer StatsBuf = gStorageBuffers[NonUniformResourceIndex(PC.StatsBufferBindlessId)];
        uint PrevVal = 0u;
        if (WaveTotal > 0u)
        {
            StatsBuf.InterlockedAdd(STATS_MESHLETS_TOTAL_OFFSET, WaveTotal, PrevVal);
        }
        if (WaveFrustum > 0u)
        {
            StatsBuf.InterlockedAdd(STATS_MESHLETS_FRUSTUM_CULLED_OFFSET, WaveFrustum, PrevVal);
        }
        if (WaveCone > 0u)
        {
            StatsBuf.InterlockedAdd(STATS_MESHLETS_CONE_CULLED_OFFSET, WaveCone, PrevVal);
        }
        if (WaveHiZ > 0u)
        {
            StatsBuf.InterlockedAdd(STATS_MESHLETS_HIZ_CULLED_OFFSET, WaveHiZ, PrevVal);
        }
        if (WaveVis > 0u)
        {
            StatsBuf.InterlockedAdd(STATS_MESHLETS_EMITTED_OFFSET, WaveVis, PrevVal);
        }
        if (WaveHw > 0u)
        {
            StatsBuf.InterlockedAdd(STATS_HW_MESHLETS_OFFSET, WaveHw, PrevVal);
        }
        if (WaveSw > 0u)
        {
            StatsBuf.InterlockedAdd(STATS_SW_MESHLETS_OFFSET, WaveSw, PrevVal);
        }
    }

    uint WaveBase = 0u;
    if (WaveHw > 0u && WaveIsFirstLane())
    {
        InterlockedAdd(gVisibleCount, WaveHw, WaveBase);
    }
    WaveBase = WaveReadLaneFirst(WaveBase);

    if (bRouteHw)
    {
        gPayload.MeshletIds[WaveBase + LanePrefix] = MeshletId;
    }

    GroupMemoryBarrierWithGroupSync();
    DispatchMesh(gVisibleCount, 1u, 1u, gPayload);
}

// =============================================================================
// Mesh Shader (MSMain):
//   64 线程并行拉取 <= 64 个顶点并经 Model/Normal/ViewProj 变换，
//   循环解包 <= 124 个 4B 压缩三角形索引并输出逐图元 MeshletId
// =============================================================================
[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void MSMain(
    uint3 GroupID : SV_GroupID,
    uint3 GroupThreadID : SV_GroupThreadID,
    in payload FMeshletPayload Payload,
    out vertices FMSVertexOut OutVertices[64],
    out indices uint3 OutIndices[124],
    out primitives FMSPrimOut OutPrimitives[124])
{
    const uint Lane = GroupThreadID.x;
    const uint InstanceId = Payload.InstanceId & 0x3FFFFFFFu;
    const uint LodLevel   = (Payload.InstanceId >> 30u) & 0x3u;
    const uint MeshletId  = Payload.MeshletIds[GroupID.x];

    const uint64_t MeshletAddr = PC.MeshletBufferAddr + uint64_t(MeshletId) * MESHLET_STRIDE_BYTES;
    const uint4 MeshletMeta = vk::RawBufferLoad<uint4>(MeshletAddr + MESHLET_META_OFFSET, 16);

    const uint VertexOffset   = MeshletMeta.x;
    const uint TriangleOffset = MeshletMeta.y;
    const uint VertexCount    = MeshletMeta.z;
    const uint TriangleCount  = MeshletMeta.w;

    SetMeshOutputCounts(VertexCount, TriangleCount);

    // 1. 并行 BDA 拉取并变换最多 64 个顶点（数学顺序与 BindlessPbr.hlsl VSMain 严格一致）
    if (Lane < VertexCount)
    {
        const uint GlobalVertexIndex = vk::RawBufferLoad<uint>(
            PC.MeshletVertexBufferAddr + uint64_t(VertexOffset + Lane) * 4ULL,
            4);

        const uint64_t VertexAddr = PC.VertexBufferAddr + uint64_t(GlobalVertexIndex) * VERTEX_STRIDE_BYTES;
        const float4 PosU    = vk::RawBufferLoad<float4>(VertexAddr + 0ULL,  16);
        const float4 NormV   = vk::RawBufferLoad<float4>(VertexAddr + 16ULL, 16);
        const float4 Tangent = vk::RawBufferLoad<float4>(VertexAddr + 32ULL, 16);

        const uint64_t InstAddr = PC.InstanceBufferAddr + uint64_t(InstanceId) * INSTANCE_STRIDE_BYTES;

        const float4 WorldPos     = LoadMulMat4(InstAddr + INST_MODEL_OFFSET, float4(PosU.xyz, 1.0));
        const float3 WorldNormal  = normalize(LoadMulMat3(InstAddr + INST_NORMAL_OFFSET, NormV.xyz));
        const float3 WorldTangent = normalize(LoadMulMat3(InstAddr + INST_MODEL_OFFSET, Tangent.xyz));
        const float4 ClipPos      = LoadMulMat4(PC.FrameDataAddr + FRAME_VIEWPROJ_OFFSET, WorldPos);

        FMSVertexOut VOut;
        VOut.ClipPos = ClipPos;
        VOut.WorldPos = WorldPos.xyz;
        VOut.WorldNorm = WorldNormal;
        VOut.WorldTangent = float4(WorldTangent, Tangent.w);
        VOut.UV = float2(PosU.w, NormV.w);
        VOut.InstanceIndex = InstanceId;
        OutVertices[Lane] = VOut;
    }

    // 2. 并行解包最多 124 个三角形索引 (每三角形单次 4B BDA 读取) 并输出逐图元 MeshletId
    for (uint TriIdx = Lane; TriIdx < TriangleCount; TriIdx += 64u)
    {
        const uint PackedTri = vk::RawBufferLoad<uint>(
            PC.MeshletTriangleBufferAddr + uint64_t(TriangleOffset + TriIdx) * 4ULL,
            4);
        OutIndices[TriIdx] = uint3(
            PackedTri & 0xFFu,
            (PackedTri >> 8u) & 0xFFu,
            (PackedTri >> 16u) & 0xFFu);

        FMSPrimOut POut;
        POut.MeshletId = ((LodLevel & 0x3u) << 30u) | (MeshletId & 0x3FFFFFFFu);
        OutPrimitives[TriIdx] = POut;
    }
}

// =============================================================================
// Cook-Torrance GGX PBR 辅助函数（与 BindlessPbr.hlsl 完全一致）
// =============================================================================
float DistributionGGX(float NdotH, float Roughness)
{
    float A = Roughness * Roughness;
    float A2 = A * A;
    float Denom = (NdotH * NdotH) * (A2 - 1.0) + 1.0;
    return A2 / max(PI * Denom * Denom, 1e-6);
}

float GeometrySchlickGGX(float NdotX, float Roughness)
{
    float R = Roughness + 1.0;
    float K = (R * R) / 8.0;
    return NdotX / max(NdotX * (1.0 - K) + K, 1e-6);
}

float GeometrySmith(float NdotV, float NdotL, float Roughness)
{
    return GeometrySchlickGGX(NdotV, Roughness) * GeometrySchlickGGX(NdotL, Roughness);
}

float3 FresnelSchlick(float CosTheta, float3 F0)
{
    return F0 + (1.0 - F0) * pow(saturate(1.0 - CosTheta), 5.0);
}

float3 EvaluateDirectionalLight(
    float3 N,
    float3 V,
    float3 L,
    float3 LightRadiance,
    float3 Albedo,
    float Metallic,
    float Roughness,
    float3 F0)
{
    float NdotL = saturate(dot(N, L));
    if (NdotL <= 0.0)
    {
        return float3(0.0, 0.0, 0.0);
    }

    float3 H = normalize(V + L);
    float NdotV = max(dot(N, V), 1e-4);
    float NdotH = saturate(dot(N, H));
    float HdotV = saturate(dot(H, V));

    float D = DistributionGGX(NdotH, Roughness);
    float G = GeometrySmith(NdotV, NdotL, Roughness);
    float3 F = FresnelSchlick(HdotV, F0);

    float3 Specular = (D * G * F) / max(4.0 * NdotV * NdotL, 1e-4);
    float3 Kd = (1.0 - F) * (1.0 - Metallic);
    float3 Diffuse = Kd * Albedo / PI;

    return (Diffuse + Specular) * LightRadiance * NdotL;
}

// =============================================================================
// Pixel Shader (PSMain):
//   - 输出纯线性 HDR 场景辐亮度至 R16G16B16A16_SFLOAT (后处理统一执行 ToneMapping)
//   - VizMode == 3: Nanite 风格 Meshlet 聚类高对比度着色 + 方向光 NdotL 立体感调制
// =============================================================================
[[vk::ext_extension("SPV_EXT_mesh_shader")]]
[[vk::ext_capability(5283)]]
float4 PSMain(
    FMSVertexOut Input,
    [[vk::ext_decorate(5271)]] nointerpolation uint PrimMeshletId : TEXCOORD5) : SV_TARGET
{
    const uint MeshletId = PrimMeshletId & 0x3FFFFFFFu;
    const uint LodLevel  = (PrimMeshletId >> 30u) & 0x3u;

    // GPU-Driven Multi-LOD 调试可视化 (--viz lod 或按 7 键)
    if (PC.VizMode == 6u)
    {
        const float3 GeoN = normalize(Input.WorldNorm);
        const float4 SunDirIntensity = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_SUNDIR_OFFSET, 16);
        const float3 SunL = normalize(SunDirIntensity.xyz);
        return float4(EvaluateLodVizColor(LodLevel, GeoN, SunL), 1.0);
    }

    // Meshlet 聚类调试可视化 (--viz meshlets 或按 4 键)
    if (PC.VizMode == 3u)
    {
        uint Hash = (MeshletId + 1u) * 747796405u + (Input.InstanceIndex + 1u) * 1664525u + 2891336453u;
        Hash = ((Hash >> ((Hash >> 28u) + 4u)) ^ Hash) * 277803737u;
        Hash = (Hash >> 22u) ^ Hash;

        // 构造鲜明且高对比度的 Nanite 风格粉彩/饱和聚类调色板
        float3 BaseHue = float3(
            float(Hash & 0xFFu) / 255.0,
            float((Hash >> 8u) & 0xFFu) / 255.0,
            float((Hash >> 16u) & 0xFFu) / 255.0);
        // 提升色彩饱和度并避免过暗聚类
        float MaxComp = max(max(BaseHue.r, BaseHue.g), BaseHue.b);
        float MinComp = min(min(BaseHue.r, BaseHue.g), BaseHue.b);
        float3 Vivid = (MaxComp - MinComp > 0.05) ? ((BaseHue - MinComp) / (MaxComp - MinComp)) : float3(0.95, 0.55, 0.25);
        float3 ClusterColor = lerp(float3(0.22, 0.22, 0.22), Vivid, 0.80);

        const float3 GeoN = normalize(Input.WorldNorm);
        const float4 SunDirIntensity = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_SUNDIR_OFFSET, 16);
        const float3 SunL = normalize(SunDirIntensity.xyz);
        const float NdotL = saturate(dot(GeoN, SunL));
        const float Hemi = GeoN.y * 0.5 + 0.5;
        const float Shade = 0.30 + 0.20 * Hemi + 0.70 * NdotL;

        return float4(ClusterColor * Shade * 1.35, 1.0);
    }

    const uint64_t InstAddr = PC.InstanceBufferAddr + uint64_t(Input.InstanceIndex) * INSTANCE_STRIDE_BYTES;
    const float4 ColorTint  = vk::RawBufferLoad<float4>(InstAddr + INST_TINT_OFFSET, 16);
    const uint4 InstMeta    = vk::RawBufferLoad<uint4>(InstAddr + INST_META_OFFSET, 16);
    const uint MaterialId   = InstMeta.y;

    const uint64_t MatAddr = PC.MaterialBufferAddr + uint64_t(MaterialId) * MATERIAL_STRIDE_BYTES;
    const float4 BaseColorFactor    = vk::RawBufferLoad<float4>(MatAddr + MAT_BASECOLOR_OFFSET, 16);
    const float4 EmissiveAndUvScale = vk::RawBufferLoad<float4>(MatAddr + MAT_EMISSIVE_OFFSET,  16);
    const uint4 TexAndSamplerIds    = vk::RawBufferLoad<uint4>(MatAddr + MAT_TEXIDS_OFFSET,     16);
    const float4 MatFactors         = vk::RawBufferLoad<float4>(MatAddr + MAT_FACTORS_OFFSET,   16);

    const float4 CamPosTime      = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_CAMPOS_OFFSET,   16);
    const float4 SunDirIntensity = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_SUNDIR_OFFSET,   16);
    const float4 SunColorAmbient = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_SUNCOLOR_OFFSET, 16);
    const float4 SkyColor        = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_SKYCOLOR_OFFSET, 16);
    const float4 GroundColor     = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_GNDCOLOR_OFFSET, 16);

    const uint AlbedoTexId = TexAndSamplerIds.x;
    const uint NormalTexId = TexAndSamplerIds.y;
    const uint OrmTexId    = TexAndSamplerIds.z;
    const uint SamplerId   = TexAndSamplerIds.w;

    const float2 SampleUV = Input.UV * EmissiveAndUvScale.w * max(ColorTint.a, 0.001);

    SamplerState BindlessSampler = gSamplers[NonUniformResourceIndex(SamplerId)];
    const float4 AlbedoSample = gTextures[NonUniformResourceIndex(AlbedoTexId)].Sample(BindlessSampler, SampleUV);
    const float3 NormalSample = gTextures[NonUniformResourceIndex(NormalTexId)].Sample(BindlessSampler, SampleUV).xyz;
    const float3 OrmSample    = gTextures[NonUniformResourceIndex(OrmTexId)].Sample(BindlessSampler, SampleUV).rgb;

    const float3 GeoN = normalize(Input.WorldNorm);
    float3 T = Input.WorldTangent.xyz - dot(Input.WorldTangent.xyz, GeoN) * GeoN;
    const float TLen = length(T);
    T = (TLen > 1e-5) ? (T / TLen) : normalize(abs(GeoN.y) < 0.99 ? cross(float3(0.0, 1.0, 0.0), GeoN) : cross(float3(1.0, 0.0, 0.0), GeoN));
    const float3 B = cross(GeoN, T) * Input.WorldTangent.w;

    float3 NormalTS = NormalSample * 2.0 - 1.0;
    NormalTS.xy *= MatFactors.z;
    NormalTS = normalize(NormalTS);
    const float3 N = normalize(T * NormalTS.x + B * NormalTS.y + GeoN * NormalTS.z);

    const float3 Albedo = AlbedoSample.rgb * BaseColorFactor.rgb * ColorTint.rgb;
    const float AO = saturate(OrmSample.r);
    const float Roughness = clamp(OrmSample.g * MatFactors.y, 0.06, 1.0);
    const float Metallic = saturate(OrmSample.b * MatFactors.x);
    const float3 Emissive = EmissiveAndUvScale.xyz;

    const float3 ViewVec = CamPosTime.xyz - Input.WorldPos;
    const float ViewDist = length(ViewVec);
    const float3 V = ViewVec / max(ViewDist, 1e-4);

    const float3 F0 = lerp(float3(0.04, 0.04, 0.04), Albedo, Metallic);

    const float3 SunL = normalize(SunDirIntensity.xyz);
    const float3 SunRadiance = SunColorAmbient.rgb * SunDirIntensity.w;
    uint CascadeIdx = 3u;
    const float ShadowFactor = EvaluateShadow(
        PC.FrameDataAddr,
        Input.WorldPos,
        GeoN,
        SunL,
        Input.ClipPos.xy,
        CascadeIdx);

    if (PC.VizMode == 10u)
    {
        return float4(ShadowFactor, ShadowFactor, ShadowFactor, 1.0);
    }

    float3 DirectLight = EvaluateDirectionalLight(N, V, SunL, SunRadiance, Albedo, Metallic, Roughness, F0) * ShadowFactor;

    const float HemiFactor = N.y * 0.5 + 0.5;
    const float3 FallbackHemi = lerp(GroundColor.rgb, SkyColor.rgb, HemiFactor) * SunColorAmbient.a;

    const uint64_t RadCacheAddr = vk::RawBufferLoad<uint64_t>(PC.FrameDataAddr + FRAME_RADCACHE_OFFSET, 8);
    const uint GiFlags = vk::RawBufferLoad<uint>(PC.FrameDataAddr + FRAME_GIFLAGS_OFFSET, 4);
    float GiCoverage = 0.0;
    float3 IndirectIrradiance = FallbackHemi;
    if ((GiFlags & 1u) != 0u && RadCacheAddr != 0ULL)
    {
        const float3 GiIrradiance = EvaluateRadianceCacheGI(RadCacheAddr, Input.WorldPos, GeoN, N, GiCoverage);
        IndirectIrradiance = lerp(FallbackHemi, GiIrradiance, GiCoverage);
    }

    if (PC.VizMode == 9u)
    {
        return float4(max(IndirectIrradiance * AO, 0.0), 1.0);
    }

    const float3 FillL = normalize(float3(-SunL.x, 0.38, -SunL.z));
    const float3 FillRadiance = SkyColor.rgb * lerp(0.70, 0.12, GiCoverage);
    DirectLight += EvaluateDirectionalLight(N, V, FillL, FillRadiance, Albedo, Metallic, Roughness, F0);

    const float3 AmbientDiff = IndirectIrradiance * Albedo * (1.0 - Metallic) * AO;

    const float3 R = reflect(-V, N);
    const float ReflHemi = saturate(R.y * 0.5 + 0.5);
    float3 EnvReflect = lerp(GroundColor.rgb * 0.7, SkyColor.rgb * 1.45, ReflHemi);
    const float SunReflect = pow(saturate(dot(R, SunL)), lerp(72.0, 5.0, Roughness));
    EnvReflect += SunColorAmbient.rgb * SunReflect * (1.0 - Roughness) * 1.35;

    const float NdotV = saturate(dot(N, V));
    const float3 EnvFresnel = F0 + (max(float3(1.0 - Roughness, 1.0 - Roughness, 1.0 - Roughness), F0) - F0) * pow(1.0 - NdotV, 5.0);
    const float SpecAO = saturate(pow(NdotV + AO, exp2(-16.0 * Roughness - 1.0)) - 1.0 + AO);
    const float3 AmbientSpec = EnvReflect * EnvFresnel * (1.0 - Roughness * 0.52) * SunColorAmbient.a * SpecAO;

    float3 LinearColor = DirectLight + AmbientDiff + AmbientSpec + Emissive;

    const uint SkyFlags = vk::RawBufferLoad<uint>(PC.FrameDataAddr + FRAME_SKYFLAGS_OFFSET, 4);
    if ((SkyFlags & 1u) == 0u)
    {
        const float FogFactor = 1.0 - exp(-pow(max(ViewDist - 42.0, 0.0) * 0.0085, 2.0));
        const float3 FogColor = SkyColor.rgb * 0.58;
        LinearColor = lerp(LinearColor, FogColor, saturate(FogFactor * 0.65));
    }

    if (PC.VizMode == 1u)
    {
        const float Luma = saturate(dot(LinearColor, float3(0.2126, 0.7152, 0.0722)));
        if (PC.PassPhase == 2u)
        {
            const float3 Phase2Tint = float3(1.15, 0.16, 0.68) * (0.45 + 0.85 * Luma);
            LinearColor = lerp(LinearColor, Phase2Tint, 0.80);
        }
        else
        {
            const float3 Phase1Tint = float3(0.16, 0.50, 0.92) * (0.35 + 0.75 * Luma);
            LinearColor = lerp(LinearColor, Phase1Tint, 0.40);
        }
    }
    else if (PC.VizMode == 5u)
    {
        LinearColor = ApplyCascadeVizTint(LinearColor, CascadeIdx);
    }

    return float4(max(LinearColor, 0.0), 1.0);
}
