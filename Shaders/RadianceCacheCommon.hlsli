// =============================================================================
// RadianceCacheCommon.hlsli - Stage 16 Lumen 风格 3D Radiance Cache (L1 SH) 公共求值库
//   - 严格匹配 C++ FGpuRadianceCacheData (128B) 与 FGpuRadianceProbe (64B = 4 x float4)
//   - 被 RadianceCache.hlsl (多弹射回读) 及 BindlessPbr / MeshletPbr / VisBufferShade 共享
//   - 采用 Peter-Pike Sloan / Geomerics 严格非负 L1 SH 漫反射辐照度重建，杜绝振铃黑边
// =============================================================================

static const uint64_t RADCACHE_ORIGIN_SPACING_OFF = 0ULL;   // float4(Origin.xyz, Spacing)
static const uint64_t RADCACHE_DIMS_COUNT_OFF     = 16ULL;  // uint4(DimX, DimY, DimZ, ProbeCount)
static const uint64_t RADCACHE_SDF_ADDR_OFF       = 32ULL;  // uint64_t SdfDataAddr
static const uint64_t RADCACHE_SKY_ADDR_OFF       = 40ULL;  // uint64_t SkyDataAddr
static const uint64_t RADCACHE_SUN_DIR_OFF        = 48ULL;  // float4(SunDir.xyz, SunIntensity)
static const uint64_t RADCACHE_SUN_COL_GI_OFF     = 64ULL;  // float4(SunColor.rgb, GiIntensity)
static const uint64_t RADCACHE_IDS_ALPHA_OFF      = 80ULL;  // uint4(ReadBufId, WriteBufId, FrameIdx, asuint(Alpha))
static const uint64_t RADCACHE_FLAGS_OFF          = 96ULL;  // uint4(AlbedoVolId, bEnableGi, bEnableSkyLut, Pad0)
static const uint64_t RADCACHE_SKY_FALLBACK_OFF   = 112ULL; // float4(SkyFallback.rgb, GroundLuma)

// 只读 Set 3 别名：每个探针占 4 个 float4 (ShR, ShG, ShB, Meta)
[[vk::binding(0, 3)]] StructuredBuffer<float4> gRadianceProbesRead[];

// Geomerics / Sloan 严格非负、能量守恒 L1 SH 漫反射辐照度求值 (返回值已除 PI，直接乘 Albedo)
//   SH 分量排列: x = L0, y = L1y, z = L1z, w = L1x
float EvaluateGeomericsSH(float4 InSh, float3 InNormal)
{
    const float R0 = max(InSh.x * 0.28209479, 0.0);
    if (R0 <= 1e-6)
    {
        return 0.0;
    }

    const float3 L1 = float3(InSh.w, InSh.y, InSh.z) * 0.48860251;
    const float L1Len = length(L1);
    const float R1 = saturate(L1Len / (3.0 * R0));
    const float Q = (L1Len > 1e-6) ? (0.5 * (1.0 + dot(L1 / L1Len, InNormal))) : 0.5;
    const float P = 1.0 + 2.0 * R1;
    const float A = (1.0 - R1) / (1.0 + R1);
    return R0 * (A + (1.0 - A) * (P + 1.0) * pow(saturate(Q), P));
}

// 核心三线性 + 有效性 + 法线背面可见性加权 L1 SH 探针场采样 (支持指定探针缓冲槽位以供多弹射复用)
float3 SampleRadianceCacheSH(
    uint64_t InRadCacheAddr,
    uint InProbeBufId,
    float3 InWorldPos,
    float3 InGeoN,
    float3 InShadeN,
    out float OutGridCoverage)
{
    OutGridCoverage = 0.0;
    if (InRadCacheAddr == 0ULL)
    {
        return float3(0.0, 0.0, 0.0);
    }

    const float4 OriginAndSpacing = vk::RawBufferLoad<float4>(InRadCacheAddr + RADCACHE_ORIGIN_SPACING_OFF, 16);
    const uint4 DimsAndCount = vk::RawBufferLoad<uint4>(InRadCacheAddr + RADCACHE_DIMS_COUNT_OFF, 16);

    const float3 GridOrigin = OriginAndSpacing.xyz;
    const float Spacing = max(OriginAndSpacing.w, 1e-4);
    const uint3 Dims = DimsAndCount.xyz;
    if (Dims.x < 2u || Dims.y < 2u || Dims.z < 2u)
    {
        return float3(0.0, 0.0, 0.0);
    }

    // 沿几何法线微偏 0.65m 采样，避免表面紧贴薄墙导致的漏光或阴影渗色
    const float3 SamplePos = InWorldPos + InGeoN * 0.65;
    const float3 GridF = (SamplePos - GridOrigin) / Spacing;
    const float3 MaxGrid = float3(Dims - 1u);

    // 水平外缘 2 格平滑淡出至回退半球环境光；地面 y=0 位于最低探针行 y=1.5 下方 0.5 格，保持满权重以呈现地面 Color Bleeding
    const float2 HorizDistMin = GridF.xz;
    const float2 HorizDistMax = MaxGrid.xz - GridF.xz;
    const float2 HorizFade = saturate(min(HorizDistMin, HorizDistMax) / 2.0);
    const float VertFade = saturate((MaxGrid.y - GridF.y) / 1.5) * saturate((GridF.y + 1.2) / 0.5);
    const float GridCoverage = HorizFade.x * HorizFade.y * VertFade;
    if (GridCoverage <= 1e-4)
    {
        return float3(0.0, 0.0, 0.0);
    }

    const float3 ClampedF = clamp(GridF, float3(0.0, 0.0, 0.0), MaxGrid - 0.0001);
    const uint3 Base = uint3(ClampedF);
    const uint3 Next = min(Base + 1u, Dims - 1u);
    const float3 Frac = ClampedF - float3(Base);

    float4 ShRSum = float4(0.0, 0.0, 0.0, 0.0);
    float4 ShGSum = float4(0.0, 0.0, 0.0, 0.0);
    float4 ShBSum = float4(0.0, 0.0, 0.0, 0.0);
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

                const uint ProbeIdx = (Z * Dims.y + Y) * Dims.x + X;
                const uint ElemBase = ProbeIdx * 4u;

                const float4 Meta = gRadianceProbesRead[NonUniformResourceIndex(InProbeBufId)][ElemBase + 3u];
                const float ValidW = saturate(Meta.x);
                if (ValidW <= 1e-4)
                {
                    continue;
                }

                const float3 ProbePos = GridOrigin + float3(X, Y, Z) * Spacing;
                const float3 ToProbe = ProbePos - InWorldPos;
                const float Dist = length(ToProbe);
                const float3 DirToProbe = (Dist > 1e-4) ? (ToProbe / Dist) : InGeoN;

                // 柔和背面可见性权重，抑制薄墙另一侧探针穿墙漏光
                const float BackfaceW = pow(saturate(dot(DirToProbe, InGeoN) * 0.5 + 0.5), 1.5);
                const float W = (Wx * Wy * Wz) * ValidW * (0.04 + 0.96 * BackfaceW);

                const float4 ShR = gRadianceProbesRead[NonUniformResourceIndex(InProbeBufId)][ElemBase + 0u];
                const float4 ShG = gRadianceProbesRead[NonUniformResourceIndex(InProbeBufId)][ElemBase + 1u];
                const float4 ShB = gRadianceProbesRead[NonUniformResourceIndex(InProbeBufId)][ElemBase + 2u];

                ShRSum += ShR * W;
                ShGSum += ShG * W;
                ShBSum += ShB * W;
                WeightSum += W;
            }
        }
    }

    if (WeightSum <= 1e-5)
    {
        return float3(0.0, 0.0, 0.0);
    }

    const float InvW = 1.0 / WeightSum;
    const float4 ShR = ShRSum * InvW;
    const float4 ShG = ShGSum * InvW;
    const float4 ShB = ShBSum * InvW;

    const float3 Irradiance = float3(
        EvaluateGeomericsSH(ShR, InShadeN),
        EvaluateGeomericsSH(ShG, InShadeN),
        EvaluateGeomericsSH(ShB, InShadeN));

    OutGridCoverage = GridCoverage;
    return max(Irradiance, float3(0.0, 0.0, 0.0));
}

// 着色器统一入口：评估 3D Radiance Cache 间接漫反射辐照度 (已乘 GiIntensity，直接乘 Albedo * (1-M) * AO)
float3 EvaluateRadianceCacheGI(
    uint64_t InRadCacheAddr,
    float3 InWorldPos,
    float3 InGeoN,
    float3 InShadeN,
    out float OutGridCoverage)
{
    OutGridCoverage = 0.0;
    if (InRadCacheAddr == 0ULL)
    {
        return float3(0.0, 0.0, 0.0);
    }

    const uint4 Flags = vk::RawBufferLoad<uint4>(InRadCacheAddr + RADCACHE_FLAGS_OFF, 16);
    if (Flags.y == 0u)
    {
        return float3(0.0, 0.0, 0.0);
    }

    const uint4 IdsAlpha = vk::RawBufferLoad<uint4>(InRadCacheAddr + RADCACHE_IDS_ALPHA_OFF, 16);
    const float GiIntensity = vk::RawBufferLoad<float4>(InRadCacheAddr + RADCACHE_SUN_COL_GI_OFF, 16).w;

    const float3 RawIrradiance = SampleRadianceCacheSH(
        InRadCacheAddr,
        IdsAlpha.x,
        InWorldPos,
        InGeoN,
        InShadeN,
        OutGridCoverage);

    return RawIrradiance * GiIntensity;
}
