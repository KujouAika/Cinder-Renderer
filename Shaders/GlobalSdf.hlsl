// =============================================================================
// GlobalSdf.hlsl - Stage 15 全局 3-Clipmap SDF GPU 合成计算管线
//   - 三入口点编译:
//       CSClearClipmap          (cs_6_6): 写入解析地面 y=0 初始距离并重置本 Clipmap 间接调度参数
//       CSCullClipmapInstances  (cs_6_6): 按包围球与亚体素阈值剔除实例，构建本 Clipmap 存活实例表
//       CSSplatClipmapInstances (cs_6_6): 1 Workgroup(64 线程) 协作将 1 个实例的 32^3 局部 SDF
//                                         经解析 3x3 逆变换与 Lipschitz-1 安全缩放 InterlockedMin 写入全局场
// =============================================================================

#define SDF_COMMON_NO_SAMPLING
#include "SdfCommon.hlsli"

static const uint64_t INSTANCE_STRIDE_BYTES = 176ULL;
static const uint64_t INST_MODEL_OFFSET     = 0ULL;
static const uint64_t INST_SPHERE_OFFSET    = 128ULL;
static const uint64_t INST_TINT_OFFSET      = 144ULL;
static const uint64_t INST_IDS_OFFSET       = 160ULL; // x=MeshId(BaseMeshId), y=MaterialId, z=Flags, w=Pad

static const uint64_t MATERIAL_STRIDE_BYTES = 64ULL;
static const uint64_t MAT_BASECOLOR_OFFSET  = 0ULL;
static const uint64_t MAT_TEXIDS_OFFSET     = 32ULL;

static const uint64_t SDF_META_STRIDE_BYTES = 64ULL;
static const uint CMESH_FLAG_ANALYTICAL_GROUND = 2u;

// 全局 Bindless Set 0/1/3 别名：采样器 + PBR 纹理（取顶层 Mip 平均色）+ Clipmap/AlbedoVolume + DispatchIndirect
[[vk::binding(0, 0)]] SamplerState gSamplers[];
[[vk::binding(0, 1)]] Texture2D<float4> gTextures[];
[[vk::binding(0, 3)]] RWStructuredBuffer<uint> gSdfClipmaps[];
[[vk::binding(0, 3)]] RWByteAddressBuffer gStorageBuffers[];

struct FGlobalSdfComposePushConstants
{
    uint64_t GlobalSdfDataAddr;
    uint64_t InstanceBufferAddr;
    uint64_t LocalSdfBufferAddr;
    uint64_t SdfMeshMetaBufferAddr;
    uint64_t InstanceListBufferAddr;
    uint64_t MaterialBufferAddr;
    uint DispatchArgsBindlessId;
    uint ClipmapIndex;
    uint InstanceCount;
    uint BaseMeshCount;
    float MinInstanceRadius;
    uint Pad0;
};

[[vk::push_constant]] FGlobalSdfComposePushConstants PC;

// 局部 32^3 SDF 三线性采样（顶点对齐网格：[SdfBoundsMin, SdfBoundsMax] -> [0 .. SdfRes-1]）
float SampleLocalSdf32(
    uint64_t InLocalSdfAddr,
    uint InSdfOffset,
    uint InSdfRes,
    float3 InBoundsMin,
    float3 InBoundsMax,
    float3 InLocalPos)
{
    const float3 Extent = max(InBoundsMax - InBoundsMin, float3(1e-5, 1e-5, 1e-5));
    const float3 Uvw = saturate((InLocalPos - InBoundsMin) / Extent);
    const float3 GridF = Uvw * float(InSdfRes - 1u);
    const uint3 Base = min(uint3(GridF), uint3(InSdfRes - 2u, InSdfRes - 2u, InSdfRes - 2u));
    const float3 Frac = GridF - float3(Base);

    const uint SliceStride = InSdfRes * InSdfRes;
    const uint BaseIdx000 = InSdfOffset + Base.z * SliceStride + Base.y * InSdfRes + Base.x;

    const float C000 = vk::RawBufferLoad<float>(InLocalSdfAddr + uint64_t(BaseIdx000) * 4ULL, 4);
    const float C100 = vk::RawBufferLoad<float>(InLocalSdfAddr + uint64_t(BaseIdx000 + 1u) * 4ULL, 4);
    const float C010 = vk::RawBufferLoad<float>(InLocalSdfAddr + uint64_t(BaseIdx000 + InSdfRes) * 4ULL, 4);
    const float C110 = vk::RawBufferLoad<float>(InLocalSdfAddr + uint64_t(BaseIdx000 + InSdfRes + 1u) * 4ULL, 4);

    const uint BaseIdx001 = BaseIdx000 + SliceStride;
    const float C001 = vk::RawBufferLoad<float>(InLocalSdfAddr + uint64_t(BaseIdx001) * 4ULL, 4);
    const float C101 = vk::RawBufferLoad<float>(InLocalSdfAddr + uint64_t(BaseIdx001 + 1u) * 4ULL, 4);
    const float C011 = vk::RawBufferLoad<float>(InLocalSdfAddr + uint64_t(BaseIdx001 + InSdfRes) * 4ULL, 4);
    const float C111 = vk::RawBufferLoad<float>(InLocalSdfAddr + uint64_t(BaseIdx001 + InSdfRes + 1u) * 4ULL, 4);

    const float C00 = lerp(C000, C100, Frac.x);
    const float C10 = lerp(C010, C110, Frac.x);
    const float C01 = lerp(C001, C101, Frac.x);
    const float C11 = lerp(C011, C111, Frac.x);
    return lerp(lerp(C00, C10, Frac.y), lerp(C01, C11, Frac.y), Frac.z);
}

// =============================================================================
// Pass 1: CSClearClipmap - 播种解析地面 y=0 并重置本 Clipmap 间接派发参数
// =============================================================================
[numthreads(256, 1, 1)]
void CSClearClipmap(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    const FSdfClipmapDesc Clip = LoadSdfClipmapDesc(PC.GlobalSdfDataAddr, PC.ClipmapIndex);
    const uint TotalVoxels = Clip.Dims.x * Clip.Dims.y * Clip.Dims.z;
    const uint Idx = DispatchThreadID.x;

    // 线程 0 同步清零本 Clipmap 的 VkDispatchIndirectCommand (GroupX=0, GroupY=1, GroupZ=1)
    if (Idx == 0u)
    {
        const uint ByteOffset = PC.ClipmapIndex * 12u;
        gStorageBuffers[NonUniformResourceIndex(PC.DispatchArgsBindlessId)].Store3(ByteOffset, uint3(0u, 1u, 1u));
    }

    if (Idx >= TotalVoxels)
    {
        return;
    }

    const uint SliceSize = Clip.Dims.x * Clip.Dims.y;
    const uint Z = Idx / SliceSize;
    const uint Rem = Idx - Z * SliceSize;
    const uint Y = Rem / Clip.Dims.x;

    // 体素中心世界 Y 坐标，直接作为解析地面 (y=0) 距离，上限钳位至 InfluenceMargin 保证全空间 Lipschitz-1 安全
    const float VoxelWorldY = Clip.Origin.y + (float(Y) + 0.5) * Clip.VoxelSize;
    const float SeedDist = clamp(VoxelWorldY, -Clip.InfluenceMargin * 2.0, Clip.InfluenceMargin);

    gSdfClipmaps[NonUniformResourceIndex(Clip.BufferBindlessId)][Idx] = FloatToSortableUint(SeedDist);

    // Stage 16: Clipmap 0 同步清零并播种 64x32x64 全局 Albedo 体积 (512 KB)
    if (PC.ClipmapIndex == 0u)
    {
        const uint4 AlbedoMeta = vk::RawBufferLoad<uint4>(PC.GlobalSdfDataAddr + SDF_DATA_ALBEDO_META_OFF, 16);
        const uint AlbedoBufId = AlbedoMeta.x;
        const uint3 AlbedoDims = AlbedoMeta.yzw;
        const uint AlbedoTotal = AlbedoDims.x * AlbedoDims.y * AlbedoDims.z;
        if (Idx < AlbedoTotal)
        {
            const uint ASlice = AlbedoDims.x * AlbedoDims.y;
            const uint Az = Idx / ASlice;
            const uint ARem = Idx - Az * ASlice;
            const uint Ay = ARem / AlbedoDims.x;
            const float AlbedoVoxel = Clip.VoxelSize * 2.0;
            const float AWorldY = Clip.Origin.y + (float(Ay) + 0.5) * AlbedoVoxel;

            // 地面邻近体素播种暖中性石砖广场色 (0.54, 0.56, 0.60)，距离量化值 220 确保落地柱体优先覆盖
            uint SeedAlbedo = 0xFFFFFFFFu;
            if (abs(AWorldY) <= AlbedoVoxel * 0.85)
            {
                SeedAlbedo = PackAlbedoVoxel(float3(0.54, 0.56, 0.60), 220u);
            }
            gSdfClipmaps[NonUniformResourceIndex(AlbedoBufId)][Idx] = SeedAlbedo;
        }
    }
}

// =============================================================================
// Pass 2: CSCullClipmapInstances - 实例与 Clipmap 盒体相交及亚体素过滤
// =============================================================================
[numthreads(64, 1, 1)]
void CSCullClipmapInstances(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    const uint InstanceId = DispatchThreadID.x;
    if (InstanceId >= PC.InstanceCount)
    {
        return;
    }

    const uint64_t InstAddr = PC.InstanceBufferAddr + uint64_t(InstanceId) * INSTANCE_STRIDE_BYTES;
    const uint4 InstIds = vk::RawBufferLoad<uint4>(InstAddr + INST_IDS_OFFSET, 16);
    const uint BaseMeshId = InstIds.x;
    if (BaseMeshId >= PC.BaseMeshCount)
    {
        return;
    }

    // 跳过解析地面网格（已在 Pass 1 以无限分辨率精确写入 y=0）
    const uint64_t MetaAddr = PC.SdfMeshMetaBufferAddr + uint64_t(BaseMeshId) * SDF_META_STRIDE_BYTES;
    const uint MeshFlags = vk::RawBufferLoad<uint>(MetaAddr + 44ULL, 4);
    if ((MeshFlags & CMESH_FLAG_ANALYTICAL_GROUND) != 0u)
    {
        return;
    }

    const float4 WorldSphere = vk::RawBufferLoad<float4>(InstAddr + INST_SPHERE_OFFSET, 16);
    if (WorldSphere.w < PC.MinInstanceRadius)
    {
        return;
    }

    const FSdfClipmapDesc Clip = LoadSdfClipmapDesc(PC.GlobalSdfDataAddr, PC.ClipmapIndex);
    const float3 BoxMin = Clip.Origin - Clip.InfluenceMargin;
    const float3 BoxMax = Clip.Origin + Clip.Extent + Clip.InfluenceMargin;

    // 精确球-AABB 相交测试
    const float3 Clamped = clamp(WorldSphere.xyz, BoxMin, BoxMax);
    const float3 Diff = WorldSphere.xyz - Clamped;
    if (dot(Diff, Diff) > WorldSphere.w * WorldSphere.w)
    {
        return;
    }

    uint WriteSlot = 0u;
    const uint ByteOffset = PC.ClipmapIndex * 12u;
    gStorageBuffers[NonUniformResourceIndex(PC.DispatchArgsBindlessId)].InterlockedAdd(ByteOffset, 1u, WriteSlot);
    if (WriteSlot < PC.InstanceCount)
    {
        vk::RawBufferStore<uint>(PC.InstanceListBufferAddr + uint64_t(WriteSlot) * 4ULL, InstanceId, 4);
    }
}

// =============================================================================
// Pass 3: CSSplatClipmapInstances - 1 Workgroup (64 线程) 协作泼溅 1 个实例的局部 SDF (+ Clipmap 0 表面 Albedo)
// =============================================================================
groupshared float3 gInstanceLinearAlbedo;

[numthreads(64, 1, 1)]
void CSSplatClipmapInstances(
    uint3 GroupID : SV_GroupID,
    uint3 GroupThreadID : SV_GroupThreadID)
{
    const uint ListIdx = GroupID.x;
    if (ListIdx >= PC.InstanceCount)
    {
        return;
    }

    const uint InstanceId = vk::RawBufferLoad<uint>(PC.InstanceListBufferAddr + uint64_t(ListIdx) * 4ULL, 4);
    const uint64_t InstAddr = PC.InstanceBufferAddr + uint64_t(InstanceId) * INSTANCE_STRIDE_BYTES;

    const float3 C0 = vk::RawBufferLoad<float4>(InstAddr + INST_MODEL_OFFSET + 0ULL,  16).xyz;
    const float3 C1 = vk::RawBufferLoad<float4>(InstAddr + INST_MODEL_OFFSET + 16ULL, 16).xyz;
    const float3 C2 = vk::RawBufferLoad<float4>(InstAddr + INST_MODEL_OFFSET + 32ULL, 16).xyz;
    const float3 T  = vk::RawBufferLoad<float4>(InstAddr + INST_MODEL_OFFSET + 48ULL, 16).xyz;

    // 解析 3x3 伴随矩阵与行列式求逆（全面支持旋转与任意非均匀缩放，包括巨型遮挡体城墙）
    const float3 R0 = cross(C1, C2);
    const float3 R1 = cross(C2, C0);
    const float3 R2 = cross(C0, C1);
    const float Det = dot(C0, R0);
    if (abs(Det) < 1e-8)
    {
        return;
    }
    const float InvDet = 1.0 / Det;

    // Lipschitz-1 安全缩放因子：取 3 轴最小尺度，确保非均匀缩放绝不造成 Sphere Tracing 过步穿透
    const float ScaleX = length(C0);
    const float ScaleY = length(C1);
    const float ScaleZ = length(C2);
    const float MinScale = min(ScaleX, min(ScaleY, ScaleZ));
    if (MinScale < 1e-5)
    {
        return;
    }

    const float4 WorldSphere = vk::RawBufferLoad<float4>(InstAddr + INST_SPHERE_OFFSET, 16);
    const uint4 InstIds = vk::RawBufferLoad<uint4>(InstAddr + INST_IDS_OFFSET, 16);
    const uint BaseMeshId = InstIds.x;
    const uint MaterialId = InstIds.y;

    const uint64_t MetaAddr = PC.SdfMeshMetaBufferAddr + uint64_t(BaseMeshId) * SDF_META_STRIDE_BYTES;
    const float4 SdfMinAndOff = vk::RawBufferLoad<float4>(MetaAddr + 0ULL,  16);
    const float4 SdfMaxAndRes = vk::RawBufferLoad<float4>(MetaAddr + 16ULL, 16);
    const float4 MeshMinFlags = vk::RawBufferLoad<float4>(MetaAddr + 32ULL, 16);
    const float4 MeshMaxPad   = vk::RawBufferLoad<float4>(MetaAddr + 48ULL, 16);

    const float3 SdfBoundsMin  = SdfMinAndOff.xyz;
    const uint   SdfOffset     = asuint(SdfMinAndOff.w);
    const float3 SdfBoundsMax  = SdfMaxAndRes.xyz;
    const uint   SdfRes        = asuint(SdfMaxAndRes.w);
    const float3 MeshBoundsMin = MeshMinFlags.xyz;
    const float3 MeshBoundsMax = MeshMaxPad.xyz;

    const FSdfClipmapDesc Clip = LoadSdfClipmapDesc(PC.GlobalSdfDataAddr, PC.ClipmapIndex);

    // 计算紧凑的世界空间 OBB 包围盒并外扩 InfluenceMargin
    const float3 LocalCenter = 0.5 * (MeshBoundsMin + MeshBoundsMax);
    const float3 LocalHalf   = 0.5 * (MeshBoundsMax - MeshBoundsMin);
    const float3 WorldCenter = C0 * LocalCenter.x + C1 * LocalCenter.y + C2 * LocalCenter.z + T;
    const float3 WorldHalf   = abs(C0) * LocalHalf.x + abs(C1) * LocalHalf.y + abs(C2) * LocalHalf.z;

    const float Margin = Clip.InfluenceMargin;
    const float3 AabbMin = WorldCenter - WorldHalf - Margin;
    const float3 AabbMax = WorldCenter + WorldHalf + Margin;

    const float InvVoxel = 1.0 / Clip.VoxelSize;
    const int3 MinV = max(int3(floor((AabbMin - Clip.Origin) * InvVoxel)), int3(0, 0, 0));
    const int3 MaxV = min(int3(floor((AabbMax - Clip.Origin) * InvVoxel)), int3(Clip.Dims) - 1);

    if (any(MinV > MaxV))
    {
        return;
    }

    // Stage 16: 仅在 Clipmap 0 合成时由 Lane 0 计算本实例真实线性 Albedo (顶层 Mip 纹理均色 * BaseColorFactor * ColorTint)
    const uint Lane = GroupThreadID.x;
    const uint4 AlbedoMeta = (PC.ClipmapIndex == 0u)
        ? vk::RawBufferLoad<uint4>(PC.GlobalSdfDataAddr + SDF_DATA_ALBEDO_META_OFF, 16)
        : uint4(0u, 0u, 0u, 0u);
    if (PC.ClipmapIndex == 0u)
    {
        if (Lane == 0u)
        {
            float3 LinAlbedo = float3(0.55, 0.55, 0.55);
            if (PC.MaterialBufferAddr != 0ULL)
            {
                const float3 ColorTint = vk::RawBufferLoad<float4>(InstAddr + INST_TINT_OFFSET, 16).rgb;
                const uint64_t MatAddr = PC.MaterialBufferAddr + uint64_t(MaterialId) * MATERIAL_STRIDE_BYTES;
                const float3 BaseColor = vk::RawBufferLoad<float4>(MatAddr + MAT_BASECOLOR_OFFSET, 16).rgb;
                const uint4 TexIds = vk::RawBufferLoad<uint4>(MatAddr + MAT_TEXIDS_OFFSET, 16);
                SamplerState Smp = gSamplers[NonUniformResourceIndex(TexIds.w)];
                const float3 TexAvg = gTextures[NonUniformResourceIndex(TexIds.x)].SampleLevel(Smp, float2(0.5, 0.5), 10.0).rgb;
                LinAlbedo = saturate(TexAvg * BaseColor * ColorTint);
            }
            gInstanceLinearAlbedo = LinAlbedo;
        }
        GroupMemoryBarrierWithGroupSync();
    }
    const float3 InstAlbedo = (PC.ClipmapIndex == 0u) ? gInstanceLinearAlbedo : float3(0.0, 0.0, 0.0);
    const float AlbedoBand = Clip.VoxelSize * 1.4;

    const uint SizeX = uint(MaxV.x - MinV.x + 1);
    const uint SizeY = uint(MaxV.y - MinV.y + 1);
    const uint SizeZ = uint(MaxV.z - MinV.z + 1);
    const uint BoxVoxelCount = SizeX * SizeY * SizeZ;
    const uint SizeXY = SizeX * SizeY;

    const uint BufSlot = Clip.BufferBindlessId;
    const float SphereCutoff = WorldSphere.w + Margin;
    const float SphereCutoffSq = SphereCutoff * SphereCutoff;

    // 64 线程协作遍历重叠体素盒 [MinV..MaxV]（巨型遮挡墙亦可完整无截断写入）
    for (uint LocalIdx = Lane; LocalIdx < BoxVoxelCount; LocalIdx += 64u)
    {
        const uint Lz = LocalIdx / SizeXY;
        const uint Rem = LocalIdx - Lz * SizeXY;
        const uint Ly = Rem / SizeX;
        const uint Lx = Rem - Ly * SizeX;

        const uint Vx = uint(MinV.x) + Lx;
        const uint Vy = uint(MinV.y) + Ly;
        const uint Vz = uint(MinV.z) + Lz;

        const float3 VoxelWorldPos = Clip.Origin + (float3(Vx, Vy, Vz) + 0.5) * Clip.VoxelSize;

        // 外接球快剪枝：跳过明显超出影响半径的盒角体素，避免无谓的 8-Tap 局部 SDF 拉取
        const float3 ToSphere = VoxelWorldPos - WorldSphere.xyz;
        if (dot(ToSphere, ToSphere) >= SphereCutoffSq)
        {
            continue;
        }

        // 世界坐标 -> 实例局部空间
        const float3 Delta = VoxelWorldPos - T;
        const float3 LocalPos = float3(dot(R0, Delta), dot(R1, Delta), dot(R2, Delta)) * InvDet;

        float WorldDist = 0.0;
        if (all(LocalPos >= SdfBoundsMin) && all(LocalPos <= SdfBoundsMax))
        {
            const float LocalDist = SampleLocalSdf32(
                PC.LocalSdfBufferAddr,
                SdfOffset,
                SdfRes,
                SdfBoundsMin,
                SdfBoundsMax,
                LocalPos);
            WorldDist = LocalDist * MinScale;
        }
        else
        {
            // 盒外保守距离延拓：精确世界空间到 OBB 距离与边界 SDF 正交合成（数学严格满足 Lipschitz-1）
            const float3 ClampedLocal = clamp(LocalPos, SdfBoundsMin, SdfBoundsMax);
            const float3 DeltaLocal = LocalPos - ClampedLocal;
            const float3 DeltaWorld = C0 * DeltaLocal.x + C1 * DeltaLocal.y + C2 * DeltaLocal.z;
            const float BoundaryLocalDist = SampleLocalSdf32(
                PC.LocalSdfBufferAddr,
                SdfOffset,
                SdfRes,
                SdfBoundsMin,
                SdfBoundsMax,
                ClampedLocal);
            const float BoundaryWorldDist = max(0.0, BoundaryLocalDist) * MinScale;
            WorldDist = sqrt(dot(DeltaWorld, DeltaWorld) + BoundaryWorldDist * BoundaryWorldDist);
        }

        // 仅当严格小于 InfluenceMargin 时才尝试更新体素（空旷体素初值 <= Margin）
        if (WorldDist < Margin)
        {
            const uint FlatIdx = (Vz * Clip.Dims.y + Vy) * Clip.Dims.x + Vx;
            const uint SortableDist = FloatToSortableUint(WorldDist);

            // 读前测试避免无意义原子写竞争，大幅加速高密度重叠城市场景合成
            const uint Existing = gSdfClipmaps[NonUniformResourceIndex(BufSlot)][FlatIdx];
            if (SortableDist < Existing)
            {
                uint IgnoredOld = 0u;
                InterlockedMin(gSdfClipmaps[NonUniformResourceIndex(BufSlot)][FlatIdx], SortableDist, IgnoredOld);
            }

            // Stage 16: Clipmap 0 表面薄壳 (|WorldDist| < 1.4 * VoxelSize) 同步原子写入粗粒度 Albedo 体积
            if (PC.ClipmapIndex == 0u && abs(WorldDist) < AlbedoBand)
            {
                const uint3 ACoord = uint3(Vx >> 1u, Vy >> 1u, Vz >> 1u);
                const uint3 ADims = AlbedoMeta.yzw;
                if (all(ACoord < ADims))
                {
                    const uint AFlatIdx = (ACoord.z * ADims.y + ACoord.y) * ADims.x + ACoord.x;
                    const uint DistQuant8 = min(uint((abs(WorldDist) / AlbedoBand) * 200.0), 200u);
                    const uint PackedAlbedo = PackAlbedoVoxel(InstAlbedo, DistQuant8);
                    const uint ExistingAlbedo = gSdfClipmaps[NonUniformResourceIndex(AlbedoMeta.x)][AFlatIdx];
                    if (PackedAlbedo < ExistingAlbedo)
                    {
                        uint IgnoredAlbedo = 0u;
                        InterlockedMin(gSdfClipmaps[NonUniformResourceIndex(AlbedoMeta.x)][AFlatIdx], PackedAlbedo, IgnoredAlbedo);
                    }
                }
            }
        }
    }
}
