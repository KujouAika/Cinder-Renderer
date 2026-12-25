// =============================================================================
// SdfCommon.hlsli - Stage 15 全局 3-Clipmap SDF 公共编码、三线性采样、法线梯度与 Sphere Tracing 库
//   - 严格匹配 C++ FGpuGlobalSdfClipmapDesc (48B) 与 FGpuGlobalSdfData (240B)
//   - 采用保序 IEEE-754 float <-> uint32 双射，使 RWStructuredBuffer<uint> InterlockedMin
//     无竞争精确求取有符号浮点最小距离，零 Texture3D RHI 侵入
// =============================================================================

static const uint SDF_CLIPMAP_COUNT = 3u;
static const uint64_t SDF_CLIPMAP_DESC_STRIDE   = 48ULL;
static const uint64_t SDF_DATA_INV_VP_OFFSET    = 144ULL;
static const uint64_t SDF_DATA_CAMERA_OFFSET    = 208ULL;
static const uint64_t SDF_DATA_SUN_OFFSET       = 224ULL;
static const uint64_t SDF_DATA_ALBEDO_META_OFF  = 240ULL; // uint4(AlbedoBufId, DimX, DimY, DimZ)

// Albedo 体积紧凑打包：(DistQuant8 << 24) | (B8 << 16) | (G8 << 8) | R8
// 采用 sqrt (Gamma 2.0) 量化以兼顾暗部与高饱和色彩精度，InterlockedMin 自动保留距表面最近的 Albedo
uint PackAlbedoVoxel(float3 InLinearAlbedo, uint InDistQuant8)
{
    const float3 Enc = saturate(sqrt(max(InLinearAlbedo, float3(0.0, 0.0, 0.0))));
    const uint R8 = uint(Enc.r * 255.0 + 0.5);
    const uint G8 = uint(Enc.g * 255.0 + 0.5);
    const uint B8 = uint(Enc.b * 255.0 + 0.5);
    const uint D8 = min(InDistQuant8, 254u);
    return (D8 << 24u) | (B8 << 16u) | (G8 << 8u) | R8;
}

float3 UnpackAlbedoVoxel(uint InPacked)
{
    const float3 Enc = float3(
        float(InPacked & 0xFFu),
        float((InPacked >> 8u) & 0xFFu),
        float((InPacked >> 16u) & 0xFFu)) * (1.0 / 255.0);
    return Enc * Enc;
}

// IEEE-754 float -> 严格保序 uint32 双射（负数按位取反，非负数翻转符号位）
uint FloatToSortableUint(float InValue)
{
    const uint Bits = asuint(InValue);
    const uint Mask = ((Bits & 0x80000000u) != 0u) ? 0xFFFFFFFFu : 0x80000000u;
    return Bits ^ Mask;
}

// 保序 uint32 -> IEEE-754 float 逆映射
float SortableUintToFloat(uint InSortable)
{
    const uint Mask = ((InSortable & 0x80000000u) != 0u) ? 0x80000000u : 0xFFFFFFFFu;
    return asfloat(InSortable ^ Mask);
}

struct FSdfClipmapDesc
{
    float3 Origin;
    float  VoxelSize;
    float3 Extent;
    float  InfluenceMargin;
    uint3  Dims;
    uint   BufferBindlessId;
};

FSdfClipmapDesc LoadSdfClipmapDesc(uint64_t InSdfDataAddr, uint InClipmapIdx)
{
    const uint64_t BaseAddr = InSdfDataAddr + uint64_t(InClipmapIdx) * SDF_CLIPMAP_DESC_STRIDE;
    const float4 OriginVoxel  = vk::RawBufferLoad<float4>(BaseAddr + 0ULL,  16);
    const float4 ExtentMargin = vk::RawBufferLoad<float4>(BaseAddr + 16ULL, 16);
    const uint4  DimsAndBuf   = vk::RawBufferLoad<uint4>(BaseAddr + 32ULL,  16);

    FSdfClipmapDesc Desc;
    Desc.Origin           = OriginVoxel.xyz;
    Desc.VoxelSize        = OriginVoxel.w;
    Desc.Extent           = ExtentMargin.xyz;
    Desc.InfluenceMargin  = ExtentMargin.w;
    Desc.Dims             = DimsAndBuf.xyz;
    Desc.BufferBindlessId = DimsAndBuf.w;
    return Desc;
}

#ifndef SDF_COMMON_NO_SAMPLING

// 只读 Set 3 别名：供 Fragment / Compute 着色器读取 3-Clipmap 有符号距离场
[[vk::binding(0, 3)]] StructuredBuffer<uint> gSdfClipmapsRead[];

float FetchClipmapVoxel(uint InBufSlot, uint3 InDims, uint3 InCoord)
{
    const uint FlatIdx = (InCoord.z * InDims.y + InCoord.y) * InDims.x + InCoord.x;
    const uint Packed = gSdfClipmapsRead[NonUniformResourceIndex(InBufSlot)][FlatIdx];
    return SortableUintToFloat(Packed);
}

// 单个 Clipmap 手动三线性采样（体素中心对齐：Origin + (i + 0.5) * VoxelSize）
float SampleClipmapSdf(FSdfClipmapDesc InClip, float3 InWorldPos)
{
    const float3 MaxCoord = float3(InClip.Dims) - 1.0001;
    const float3 GridF = clamp((InWorldPos - InClip.Origin) / InClip.VoxelSize - 0.5, float3(0.0, 0.0, 0.0), MaxCoord);
    const uint3 Base = uint3(GridF);
    const uint3 Next = min(Base + 1u, InClip.Dims - 1u);
    const float3 Frac = GridF - float3(Base);

    const float C000 = FetchClipmapVoxel(InClip.BufferBindlessId, InClip.Dims, uint3(Base.x, Base.y, Base.z));
    const float C100 = FetchClipmapVoxel(InClip.BufferBindlessId, InClip.Dims, uint3(Next.x, Base.y, Base.z));
    const float C010 = FetchClipmapVoxel(InClip.BufferBindlessId, InClip.Dims, uint3(Base.x, Next.y, Base.z));
    const float C110 = FetchClipmapVoxel(InClip.BufferBindlessId, InClip.Dims, uint3(Next.x, Next.y, Base.z));
    const float C001 = FetchClipmapVoxel(InClip.BufferBindlessId, InClip.Dims, uint3(Base.x, Base.y, Next.z));
    const float C101 = FetchClipmapVoxel(InClip.BufferBindlessId, InClip.Dims, uint3(Next.x, Base.y, Next.z));
    const float C011 = FetchClipmapVoxel(InClip.BufferBindlessId, InClip.Dims, uint3(Base.x, Next.y, Next.z));
    const float C111 = FetchClipmapVoxel(InClip.BufferBindlessId, InClip.Dims, uint3(Next.x, Next.y, Next.z));

    const float C00 = lerp(C000, C100, Frac.x);
    const float C10 = lerp(C010, C110, Frac.x);
    const float C01 = lerp(C001, C101, Frac.x);
    const float C11 = lerp(C011, C111, Frac.x);

    const float C0 = lerp(C00, C10, Frac.y);
    const float C1 = lerp(C01, C11, Frac.y);
    return lerp(C0, C1, Frac.z);
}

// 3-Clipmap 级联采样：Clipmap 0 -> 1 -> 2 边界留 1.5 体素安全裕量无缝回退，域外解析回退至地面 y=0
float SampleGlobalSdf(uint64_t InSdfDataAddr, float3 InWorldPos, out uint OutClipmapIdx)
{
    [unroll]
    for (uint c = 0u; c < SDF_CLIPMAP_COUNT; ++c)
    {
        const FSdfClipmapDesc Clip = LoadSdfClipmapDesc(InSdfDataAddr, c);
        const float EdgeMargin = Clip.VoxelSize * ((c < 2u) ? 1.5 : 0.75);
        const float3 SafeMin = Clip.Origin + EdgeMargin;
        const float3 SafeMax = Clip.Origin + Clip.Extent - EdgeMargin;
        if (all(InWorldPos >= SafeMin) && all(InWorldPos <= SafeMax))
        {
            OutClipmapIdx = c;
            return SampleClipmapSdf(Clip, InWorldPos);
        }
    }

    OutClipmapIdx = SDF_CLIPMAP_COUNT;
    return InWorldPos.y;
}

// 4-Tap 正四面体 SDF 梯度法线（比 6-Tap 中心差分更省带宽且对称平滑）
float3 ComputeGlobalSdfNormal(uint64_t InSdfDataAddr, float3 InWorldPos, uint InClipmapIdx)
{
    if (InClipmapIdx >= SDF_CLIPMAP_COUNT)
    {
        return float3(0.0, 1.0, 0.0);
    }

    const FSdfClipmapDesc Clip = LoadSdfClipmapDesc(InSdfDataAddr, InClipmapIdx);
    const float H = max(Clip.VoxelSize * 0.65, 0.25);

    const float3 K0 = float3( 1.0, -1.0, -1.0);
    const float3 K1 = float3(-1.0, -1.0,  1.0);
    const float3 K2 = float3(-1.0,  1.0, -1.0);
    const float3 K3 = float3( 1.0,  1.0,  1.0);

    uint DummyIdx = 0u;
    const float D0 = SampleGlobalSdf(InSdfDataAddr, InWorldPos + K0 * H, DummyIdx);
    const float D1 = SampleGlobalSdf(InSdfDataAddr, InWorldPos + K1 * H, DummyIdx);
    const float D2 = SampleGlobalSdf(InSdfDataAddr, InWorldPos + K2 * H, DummyIdx);
    const float D3 = SampleGlobalSdf(InSdfDataAddr, InWorldPos + K3 * H, DummyIdx);

    const float3 Grad = K0 * D0 + K1 * D1 + K2 * D2 + K3 * D3;
    const float Len = length(Grad);
    return (Len > 1e-6) ? (Grad / Len) : float3(0.0, 1.0, 0.0);
}

// 通用 Global SDF Sphere Tracing 步进器（支持跨 Clipmap 0 -> 1 -> 2 无缝追踪）
bool TraceGlobalSdf(
    uint64_t InSdfDataAddr,
    float3 InRayOrigin,
    float3 InRayDir,
    float InTMin,
    float InTMax,
    uint InMaxSteps,
    out float3 OutHitPos,
    out uint OutSteps,
    out uint OutClipmapIdx)
{
    float T = InTMin;
    OutHitPos = InRayOrigin + InRayDir * InTMax;
    OutSteps = 0u;
    OutClipmapIdx = SDF_CLIPMAP_COUNT;

    [loop]
    for (uint Step = 0u; Step < InMaxSteps; ++Step)
    {
        OutSteps = Step + 1u;
        const float3 Pos = InRayOrigin + InRayDir * T;

        uint ClipIdx = SDF_CLIPMAP_COUNT;
        const float Dist = SampleGlobalSdf(InSdfDataAddr, Pos, ClipIdx);

        // 随距离自适应的命中阈值，兼顾近景锐利度与远景收敛速度
        const float HitEps = max(0.015, T * 0.0012);
        if (Dist <= HitEps)
        {
            // 仅在真正接近零等值面时做一次轻微细化
            T = max(InTMin, T + clamp(Dist, -0.25, HitEps));
            OutHitPos = InRayOrigin + InRayDir * T;
            OutClipmapIdx = ClipIdx;
            return true;
        }

        // 严格采用 Lipschitz-1 安全步长，绝不穿透薄墙或细塔柱
        T += max(Dist * 0.96, HitEps * 0.65);
        if (T >= InTMax)
        {
            break;
        }
    }

    return false;
}

// =============================================================================
// Stage 16: 粗粒度全局 Albedo 体积 (64 x 32 x 64, 512 KB) 采样器
//   - 匹配 Clipmap 0 空间边界 (1.0m 体素)，2x2x2 有效体素加权过滤消除块状渗色边界
//   - 域外或空体素安全回退至暖中性石材 (0.48, 0.48, 0.50)
// =============================================================================
float3 SampleGlobalAlbedoVolume(uint64_t InSdfDataAddr, float3 InWorldPos)
{
    static const float3 FALLBACK_ALBEDO = float3(0.48, 0.48, 0.50);
    if (InSdfDataAddr == 0ULL)
    {
        return FALLBACK_ALBEDO;
    }

    const FSdfClipmapDesc Clip0 = LoadSdfClipmapDesc(InSdfDataAddr, 0u);
    const uint4 AlbedoMeta = vk::RawBufferLoad<uint4>(InSdfDataAddr + SDF_DATA_ALBEDO_META_OFF, 16);
    const uint AlbedoBufId = AlbedoMeta.x;
    const uint3 AlbedoDims = AlbedoMeta.yzw;
    if (AlbedoDims.x == 0u || AlbedoDims.y == 0u || AlbedoDims.z == 0u)
    {
        return FALLBACK_ALBEDO;
    }

    const float AlbedoVoxel = Clip0.VoxelSize * 2.0;
    const float3 LocalF = (InWorldPos - Clip0.Origin) / AlbedoVoxel;
    if (any(LocalF < float3(0.0, 0.0, 0.0)) || any(LocalF >= float3(AlbedoDims)))
    {
        return FALLBACK_ALBEDO;
    }

    const float3 GridF = clamp(LocalF - 0.5, float3(0.0, 0.0, 0.0), float3(AlbedoDims) - 1.0001);
    const uint3 Base = uint3(GridF);
    const uint3 Next = min(Base + 1u, AlbedoDims - 1u);
    const float3 Frac = GridF - float3(Base);

    float3 ColorSum = float3(0.0, 0.0, 0.0);
    float WeightSum = 0.0;

    [unroll]
    for (uint dz = 0u; dz < 2u; ++dz)
    {
        const uint Z = (dz == 0u) ? Base.z : Next.z;
        const float Wz = (dz == 0u) ? (1.0 - Frac.z) : Frac.z;
        [unroll]
        for (uint dy = 0u; dy < 2u; ++dy)
        {
            const uint Y = (dy == 0u) ? Base.y : Next.y;
            const float Wy = (dy == 0u) ? (1.0 - Frac.y) : Frac.y;
            [unroll]
            for (uint dx = 0u; dx < 2u; ++dx)
            {
                const uint X = (dx == 0u) ? Base.x : Next.x;
                const float Wx = (dx == 0u) ? (1.0 - Frac.x) : Frac.x;
                const uint FlatIdx = (Z * AlbedoDims.y + Y) * AlbedoDims.x + X;
                const uint Packed = gSdfClipmapsRead[NonUniformResourceIndex(AlbedoBufId)][FlatIdx];
                if (Packed != 0xFFFFFFFFu)
                {
                    const float W = Wx * Wy * Wz;
                    ColorSum += UnpackAlbedoVoxel(Packed) * W;
                    WeightSum += W;
                }
            }
        }
    }

    if (WeightSum > 1e-4)
    {
        return ColorSum / WeightSum;
    }

    return FALLBACK_ALBEDO;
}

// =============================================================================
// Stage 16: SWRT Sphere Tracing 软阴影 (Inigo Quilez 平滑半影)
//   - 按起点所在 Clipmap 体素尺寸自适应法线偏移，消除全部 3 级 Clipmap 自阴影伪影
//   - 最多步进 InMaxSteps (直照 28 步 / GI 弹射 12 步)，命中即早停
// =============================================================================
float TraceGlobalSdfSoftShadow(
    uint64_t InSdfDataAddr,
    float3 InWorldPos,
    float3 InGeoN,
    float3 InSunDir,
    float InMaxDist,
    float InPenumbraK,
    uint InMaxSteps = 28u)
{
    if (InSdfDataAddr == 0ULL)
    {
        return 1.0;
    }

    if (dot(InGeoN, InSunDir) <= 0.0)
    {
        return 0.0;
    }

    // 根据起点所在 Clipmap 自适应偏移，避免 0.5m / 1.5m / 3.75m 级联上的自阴影条纹
    float LocalVoxel = 0.50;
    [unroll]
    for (uint c = 0u; c < SDF_CLIPMAP_COUNT; ++c)
    {
        const FSdfClipmapDesc Clip = LoadSdfClipmapDesc(InSdfDataAddr, c);
        const float EdgeMargin = Clip.VoxelSize * ((c < 2u) ? 1.5 : 0.75);
        if (all(InWorldPos >= Clip.Origin + EdgeMargin) && all(InWorldPos <= Clip.Origin + Clip.Extent - EdgeMargin))
        {
            LocalVoxel = Clip.VoxelSize;
            break;
        }
    }

    const float NormalBias = max(0.35, LocalVoxel * 0.85);
    const float SunBias = max(0.15, LocalVoxel * 0.30);
    const float3 RayOrigin = InWorldPos + InGeoN * NormalBias + InSunDir * SunBias;

    float T = 0.05;
    float Res = 1.0;

    [loop]
    for (uint Step = 0u; Step < InMaxSteps; ++Step)
    {
        const float3 Pos = RayOrigin + InSunDir * T;
        uint ClipIdx = SDF_CLIPMAP_COUNT;
        const float Dist = SampleGlobalSdf(InSdfDataAddr, Pos, ClipIdx);

        if (Dist < 0.02)
        {
            return 0.0;
        }

        // 仅当体素未在 InfluenceMargin 处饱和（即确实邻近真实遮挡几何）时才更新半影，
        // 避免空旷空气中被钳位的 SDF 上限导致受光面出现虚假灰雾与等值带
        bool bSaturatedAir = false;
        if (ClipIdx < SDF_CLIPMAP_COUNT)
        {
            const float ClipMargin = vk::RawBufferLoad<float4>(
                InSdfDataAddr + uint64_t(ClipIdx) * SDF_CLIPMAP_DESC_STRIDE + 16ULL,
                16).w;
            bSaturatedAir = (Dist >= ClipMargin * 0.88);
        }

        if (!bSaturatedAir)
        {
            Res = min(Res, InPenumbraK * Dist / max(T, 0.15));
        }

        T += clamp(Dist * 0.92, 0.08, 12.0);
        if (T >= InMaxDist)
        {
            break;
        }
    }

    return saturate(Res);
}

#endif // SDF_COMMON_NO_SAMPLING
