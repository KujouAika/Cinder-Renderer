// =============================================================================
// RadianceCache.hlsl - Stage 16 Lumen 风格 3D 世界空间 L1 SH 辐射度缓存计算着色器
//   - Dispatch(2048, 1, 1), [numthreads(32, 1, 1)]:
//     1 工作组 = 1 个 3D 探针，32 线程并行追踪 32 条低差异旋转 Fibonacci 球面射线
//   - 未命中时实时采样 Stage 13 Hillaire SkyViewLUT，命中时采样 64x32x64 全局 Albedo 体积
//     并结合 12 步 SWRT 阴影 + 上一帧探针场多弹射反馈投影至 L1 SH + EMA 时序滤波
// =============================================================================

static const float RC_PI = 3.14159265359;
static const float RC_SPHERE_WEIGHT = (4.0 * 3.14159265359) / 32.0;

// 全局 Bindless Set 0/1/3 描述符数组
[[vk::binding(0, 0)]] SamplerState gSamplers[];
[[vk::binding(0, 1)]] Texture2D<float4> gTextures[];
[[vk::binding(0, 3)]] RWStructuredBuffer<float4> gRadianceProbesWrite[];

#include "SdfCommon.hlsli"
#include "SkyAtmosphereCommon.hlsli"
#include "RadianceCacheCommon.hlsli"

struct FRadianceCachePushConstants
{
    uint64_t RadianceCacheAddr;
    uint ReadBufferBindlessId;
    uint WriteBufferBindlessId;
    uint SampleSeed;
    float BlendAlpha;
    uint bHasValidHistory;
    uint Pad0;
};

[[vk::push_constant]] FRadianceCachePushConstants PC;

groupshared float4 gTraceOriginAndValid;
groupshared float  gInsideSolidFlag;
groupshared float4 sShR[32];
groupshared float4 sShG[32];
groupshared float4 sShB[32];
groupshared float  sHitDist[32];

float3 SampleSkyMissRadiance(
    uint64_t InSkyDataAddr,
    uint InEnableSkyLut,
    float4 InSkyFallback,
    float3 InRayDir)
{
    if (InEnableSkyLut != 0u && InSkyDataAddr != 0ULL)
    {
        const FSkyAtmosphereParams SkyP = LoadSkyParams(InSkyDataAddr);
        const float BelowHorizonT = saturate(-InRayDir.y * 2.5);
        const float3 HorizonSafeDir = normalize(float3(InRayDir.x, max(InRayDir.y, 0.004), InRayDir.z));
        const float2 SkyUv = SkyViewDirToUv(HorizonSafeDir, SkyP.CameraRadiusKm, SkyP.BottomRadiusKm);
        SamplerState SkyWrap = gSamplers[NonUniformResourceIndex(SkyP.SamplerAndSceneIds.y)];
        float3 SkyRad = gTextures[NonUniformResourceIndex(SkyP.LutTexIds.z)].SampleLevel(SkyWrap, SkyUv, 0.0).rgb;
        SkyRad *= lerp(1.0, 0.30, BelowHorizonT);
        return clamp(SkyRad, float3(0.0, 0.0, 0.0), float3(2.8, 2.8, 2.8)) * 0.72;
    }

    const float Hemi = InRayDir.y * 0.5 + 0.5;
    const float3 GroundCol = float3(InSkyFallback.w, InSkyFallback.w, InSkyFallback.w);
    return lerp(GroundCol, InSkyFallback.rgb, Hemi) * 0.72;
}

[numthreads(32, 1, 1)]
void CSUpdateRadianceCache(
    uint3 GroupID : SV_GroupID,
    uint3 GroupThreadID : SV_GroupThreadID)
{
    const uint ProbeIdx = GroupID.x;
    const uint Lane = GroupThreadID.x;

    const float4 OriginAndSpacing = vk::RawBufferLoad<float4>(PC.RadianceCacheAddr + RADCACHE_ORIGIN_SPACING_OFF, 16);
    const uint4 DimsAndCount = vk::RawBufferLoad<uint4>(PC.RadianceCacheAddr + RADCACHE_DIMS_COUNT_OFF, 16);
    if (ProbeIdx >= DimsAndCount.w)
    {
        return;
    }

    const uint3 Dims = DimsAndCount.xyz;
    const uint SliceSize = Dims.x * Dims.y;
    const uint Pz = ProbeIdx / SliceSize;
    const uint Rem = ProbeIdx - Pz * SliceSize;
    const uint Py = Rem / Dims.x;
    const uint Px = Rem - Py * Dims.x;

    const float3 GridOrigin = OriginAndSpacing.xyz;
    const float Spacing = OriginAndSpacing.w;
    const float3 ProbePos = GridOrigin + float3(Px, Py, Pz) * Spacing;

    const uint64_t SdfDataAddr = vk::RawBufferLoad<uint64_t>(PC.RadianceCacheAddr + RADCACHE_SDF_ADDR_OFF, 8);
    const uint64_t SkyDataAddr = vk::RawBufferLoad<uint64_t>(PC.RadianceCacheAddr + RADCACHE_SKY_ADDR_OFF, 8);

    // 1. Lane 0 检测探针是否埋入实体几何内部，并做安全梯度微偏防止墙体漏黑
    if (Lane == 0u)
    {
        uint ProbeClipIdx = SDF_CLIPMAP_COUNT;
        const float ProbeSdf = SampleGlobalSdf(SdfDataAddr, ProbePos, ProbeClipIdx);

        float3 TraceOrigin = ProbePos;
        float ValidWeight = 1.0;
        float InsideFlag = 0.0;

        if (ProbeSdf < -0.50)
        {
            // 深度埋入实体墙体/塔柱内部：直接置无效，避免向邻近表面泄漏纯黑
            ValidWeight = 0.0;
            InsideFlag = 1.0;
        }
        else if (ProbeSdf < 0.35)
        {
            // 贴近或轻微嵌入表面：沿 SDF 外法线推出至空气中并复核
            const float3 PushN = ComputeGlobalSdfNormal(SdfDataAddr, ProbePos, ProbeClipIdx);
            TraceOrigin = ProbePos + PushN * (0.45 - ProbeSdf);
            uint CheckClipIdx = SDF_CLIPMAP_COUNT;
            const float NudgedDist = SampleGlobalSdf(SdfDataAddr, TraceOrigin, CheckClipIdx);
            if (NudgedDist < 0.02)
            {
                ValidWeight = 0.0;
                InsideFlag = 1.0;
            }
            else
            {
                ValidWeight = saturate((NudgedDist + 0.15) / 0.50);
            }
        }

        gTraceOriginAndValid = float4(TraceOrigin, ValidWeight);
        gInsideSolidFlag = InsideFlag;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint ElemBase = ProbeIdx * 4u;
    const float ValidWeight = gTraceOriginAndValid.w;
    if (ValidWeight <= 0.0)
    {
        if (Lane == 0u)
        {
            gRadianceProbesWrite[NonUniformResourceIndex(PC.WriteBufferBindlessId)][ElemBase + 0u] = float4(0.0, 0.0, 0.0, 0.0);
            gRadianceProbesWrite[NonUniformResourceIndex(PC.WriteBufferBindlessId)][ElemBase + 1u] = float4(0.0, 0.0, 0.0, 0.0);
            gRadianceProbesWrite[NonUniformResourceIndex(PC.WriteBufferBindlessId)][ElemBase + 2u] = float4(0.0, 0.0, 0.0, 0.0);
            gRadianceProbesWrite[NonUniformResourceIndex(PC.WriteBufferBindlessId)][ElemBase + 3u] = float4(0.0, 0.0, gInsideSolidFlag, 0.0);
        }
        return;
    }

    const float3 TraceOrigin = gTraceOriginAndValid.xyz;
    const float4 SunDirIntensity = vk::RawBufferLoad<float4>(PC.RadianceCacheAddr + RADCACHE_SUN_DIR_OFF, 16);
    const float4 SunColorGi      = vk::RawBufferLoad<float4>(PC.RadianceCacheAddr + RADCACHE_SUN_COL_GI_OFF, 16);
    const uint4  Flags           = vk::RawBufferLoad<uint4>(PC.RadianceCacheAddr + RADCACHE_FLAGS_OFF, 16);
    const float4 SkyFallback     = vk::RawBufferLoad<float4>(PC.RadianceCacheAddr + RADCACHE_SKY_FALLBACK_OFF, 16);

    const float3 SunDir = normalize(SunDirIntensity.xyz);
    const float3 SunRadiance = SunColorGi.rgb * SunDirIntensity.w;

    // 2. 生成 32 条低差异旋转 Fibonacci 球面方向（跨 4 次冷启动子通道或时序帧覆盖 128..256 均匀方向）
    const float ProbeHash = frac(sin(dot(float3(Px, Py, Pz), float3(12.9898, 78.233, 37.719))) * 43758.5453);
    const float StrataPhase = frac(float(PC.SampleSeed) * 0.61803398875 + ProbeHash);
    const float AzimJitter  = frac(float(PC.SampleSeed) * 0.75487766625 + ProbeHash * 1.6180339) * (2.0 * RC_PI);

    const float Z = clamp(1.0 - 2.0 * (float(Lane) + StrataPhase) / 32.0, -0.9999, 0.9999);
    const float RHoriz = sqrt(max(1.0 - Z * Z, 0.0));
    const float Phi = float(Lane) * 2.39996323 + AzimJitter;
    const float3 RayDir = float3(RHoriz * cos(Phi), Z, RHoriz * sin(Phi));

    // 3. Global 3-Clipmap SDF Sphere Tracing (TMin=0.45m, TMax=36.0m, 28 步)
    float3 HitPos = float3(0.0, 0.0, 0.0);
    uint TraceSteps = 0u;
    uint HitClipIdx = SDF_CLIPMAP_COUNT;
    const bool bHit = TraceGlobalSdf(
        SdfDataAddr,
        TraceOrigin,
        RayDir,
        0.45,
        36.0,
        28u,
        HitPos,
        TraceSteps,
        HitClipIdx);

    float3 RayRadiance = float3(0.0, 0.0, 0.0);
    float HitDist = 36.0;

    if (!bHit)
    {
        // 未命中几何：直接采样实时 Hillaire SkyViewLUT，自动随日出/正午/日落切换物理天光
        RayRadiance = SampleSkyMissRadiance(SkyDataAddr, Flags.z, SkyFallback, RayDir);
    }
    else
    {
        HitDist = length(HitPos - TraceOrigin);
        const float3 HitN = ComputeGlobalSdfNormal(SdfDataAddr, HitPos, HitClipIdx);
        const float3 HitAlbedo = SampleGlobalAlbedoVolume(SdfDataAddr, HitPos);

        // 3a. 一次太阳直照漫反射弹射 (含 12 步 SWRT 软阴影，产生真实高饱和 Color Bleeding)
        const float NdotL = saturate(dot(HitN, SunDir));
        if (NdotL > 0.0)
        {
            const float SunVis = TraceGlobalSdfSoftShadow(SdfDataAddr, HitPos, HitN, SunDir, 42.0, 8.0, 12u);
            RayRadiance += (HitAlbedo / RC_PI) * SunRadiance * NdotL * SunVis * 1.85;
        }

        // 3b. 多弹射 GI 反馈：读取上一帧/上一子通道探针场并乘 0.60 能量守恒衰减因子
        if (PC.bHasValidHistory != 0u)
        {
            float DummyCov = 0.0;
            const float3 PrevIndirect = SampleRadianceCacheSH(
                PC.RadianceCacheAddr,
                PC.ReadBufferBindlessId,
                HitPos + HitN * 0.80,
                HitN,
                HitN,
                DummyCov);
            RayRadiance += HitAlbedo * PrevIndirect * 0.60;
        }

        RayRadiance = min(RayRadiance, float3(6.0, 6.0, 6.0));
    }

    // 4. L1 球谐基函数投影: (Y00, Y1-1=y, Y10=z, Y11=x) * (4*PI / 32)
    const float4 ShBasis = float4(
        0.28209479,
        0.48860251 * RayDir.y,
        0.48860251 * RayDir.z,
        0.48860251 * RayDir.x) * RC_SPHERE_WEIGHT;

    sShR[Lane] = ShBasis * RayRadiance.r;
    sShG[Lane] = ShBasis * RayRadiance.g;
    sShB[Lane] = ShBasis * RayRadiance.b;
    sHitDist[Lane] = HitDist * (1.0 / 32.0);
    GroupMemoryBarrierWithGroupSync();

    // 5. 32 -> 1 树形 LDS 规约（兼容 Wave32 / Wave64）
    [unroll]
    for (uint Stride = 16u; Stride > 0u; Stride >>= 1u)
    {
        if (Lane < Stride)
        {
            sShR[Lane] += sShR[Lane + Stride];
            sShG[Lane] += sShG[Lane + Stride];
            sShB[Lane] += sShB[Lane + Stride];
            sHitDist[Lane] += sHitDist[Lane + Stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    // 6. Lane 0 执行时序 EMA 融合并写回 Ping-Pong 目标缓冲
    if (Lane == 0u)
    {
        float4 OutShR = sShR[0];
        float4 OutShG = sShG[0];
        float4 OutShB = sShB[0];
        float OutHitDist = sHitDist[0];

        if (PC.bHasValidHistory != 0u && PC.BlendAlpha < 0.999)
        {
            const float4 PrevMeta = gRadianceProbesRead[NonUniformResourceIndex(PC.ReadBufferBindlessId)][ElemBase + 3u];
            if (PrevMeta.x > 0.01)
            {
                const float4 PrevShR = gRadianceProbesRead[NonUniformResourceIndex(PC.ReadBufferBindlessId)][ElemBase + 0u];
                const float4 PrevShG = gRadianceProbesRead[NonUniformResourceIndex(PC.ReadBufferBindlessId)][ElemBase + 1u];
                const float4 PrevShB = gRadianceProbesRead[NonUniformResourceIndex(PC.ReadBufferBindlessId)][ElemBase + 2u];
                OutShR = lerp(PrevShR, OutShR, PC.BlendAlpha);
                OutShG = lerp(PrevShG, OutShG, PC.BlendAlpha);
                OutShB = lerp(PrevShB, OutShB, PC.BlendAlpha);
                OutHitDist = lerp(PrevMeta.y, OutHitDist, PC.BlendAlpha);
            }
        }

        gRadianceProbesWrite[NonUniformResourceIndex(PC.WriteBufferBindlessId)][ElemBase + 0u] = OutShR;
        gRadianceProbesWrite[NonUniformResourceIndex(PC.WriteBufferBindlessId)][ElemBase + 1u] = OutShG;
        gRadianceProbesWrite[NonUniformResourceIndex(PC.WriteBufferBindlessId)][ElemBase + 2u] = OutShB;
        gRadianceProbesWrite[NonUniformResourceIndex(PC.WriteBufferBindlessId)][ElemBase + 3u] = float4(
            ValidWeight,
            OutHitDist,
            gInsideSolidFlag,
            0.0);
    }
}
