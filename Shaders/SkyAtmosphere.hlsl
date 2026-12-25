// =============================================================================
// SkyAtmosphere.hlsl - Hillaire (EGSR 2020) 物理天空大气与 2D 平铺空气透视计算着色器
//   5 个独立入口点:
//     1) CSTransmittanceLUT     (256x64)   40 步光学厚度透射率预计算
//     2) CSMultiScatteringLUT   (32x32)    64 方向 Fibonacci 球面多散射积分
//     3) CSSkyViewLUT           (192x108)  Hillaire 非线性地平线高密度天空穹顶积分
//     4) CSAerialPerspectiveLUT (1024x32)  32x32x32 2D 水平平铺 Froxel 空气透视步进
//     5) CSSkyAerialComposite   (WxH)      全屏天空/物理太阳圆盘 + 几何空气透视合成至 HdrColor
// =============================================================================

[[vk::binding(0, 0)]] SamplerState gSamplers[];
[[vk::binding(0, 1)]] Texture2D<float4> gTextures[];
[[vk::image_format("rgba16f")]] [[vk::binding(0, 2)]] RWTexture2D<float4> gStorageImages[];

#include "SkyAtmosphereCommon.hlsli"

struct FSkyAtmospherePushConstants
{
    uint64_t SkyDataAddr;
    uint Param0;
    uint Param1;
};

[[vk::push_constant]] FSkyAtmospherePushConstants PC;

float3 SampleTransmittanceLut(FSkyAtmosphereParams P, float RadiusKm, float CosZenith)
{
    const float2 RawUv = RMuToTransmittanceUv(RadiusKm, CosZenith, P.BottomRadiusKm, P.TopRadiusKm);
    const float2 Uv = clamp(RawUv, 0.5 / TRANSMITTANCE_LUT_RES, 1.0 - 0.5 / TRANSMITTANCE_LUT_RES);
    SamplerState LinearClamp = gSamplers[NonUniformResourceIndex(P.SamplerAndSceneIds.x)];
    return gTextures[NonUniformResourceIndex(P.LutTexIds.x)].SampleLevel(LinearClamp, Uv, 0.0).rgb;
}

float3 SampleMultiScatteringLut(FSkyAtmosphereParams P, float RadiusKm, float SunCosZenith)
{
    const float U = saturate(SunCosZenith * 0.5 + 0.5);
    const float V = saturate((RadiusKm - P.BottomRadiusKm) / max(P.TopRadiusKm - P.BottomRadiusKm, 1e-3));
    const float2 Uv = clamp(float2(U, V), 0.5 / MULTISCATTER_LUT_RES, 1.0 - 0.5 / MULTISCATTER_LUT_RES);
    SamplerState LinearClamp = gSamplers[NonUniformResourceIndex(P.SamplerAndSceneIds.x)];
    return gTextures[NonUniformResourceIndex(P.LutTexIds.y)].SampleLevel(LinearClamp, Uv, 0.0).rgb;
}

// 判定点 Pos 沿太阳方向是否被星球地平线遮挡（平滑地平线过渡）
float ComputePlanetShadow(float3 Pos, float3 SunDir, float BotR)
{
    const float TGround = RaySphereIntersectNearest(Pos, SunDir, BotR - 0.002);
    return (TGround < 0.0) ? 1.0 : 0.0;
}

// =============================================================================
// 1. CSTransmittanceLUT (256 x 64): 40 步积分大气光学厚度 -> exp(-OpticalDepth)
// =============================================================================
[numthreads(8, 8, 1)]
void CSTransmittanceLUT(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    if (DispatchThreadID.x >= uint(TRANSMITTANCE_LUT_RES.x) ||
        DispatchThreadID.y >= uint(TRANSMITTANCE_LUT_RES.y))
    {
        return;
    }

    const FSkyAtmosphereParams P = LoadSkyParams(PC.SkyDataAddr);
    const float2 UV = (float2(DispatchThreadID.xy) + 0.5) / TRANSMITTANCE_LUT_RES;

    float R = P.BottomRadiusKm;
    float Mu = 1.0;
    UvToTransmittanceRMu(UV, P.BottomRadiusKm, P.TopRadiusKm, R, Mu);

    const float3 Pos = float3(0.0, R, 0.0);
    const float3 Dir = float3(sqrt(max(1.0 - Mu * Mu, 0.0)), Mu, 0.0);

    const float TMax = RaySphereIntersectNearest(Pos, Dir, P.TopRadiusKm);
    if (TMax <= 0.0)
    {
        gStorageImages[NonUniformResourceIndex(P.LutUavIds.x)][DispatchThreadID.xy] = float4(1.0, 1.0, 1.0, 1.0);
        return;
    }

    const uint StepCount = 40u;
    const float Dt = TMax / float(StepCount);
    float3 OpticalDepth = float3(0.0, 0.0, 0.0);

    for (uint i = 0u; i < StepCount; ++i)
    {
        const float T = (float(i) + 0.5) * Dt;
        const float3 SamplePos = Pos + Dir * T;
        const float Alt = length(SamplePos) - P.BottomRadiusKm;
        const FMediumSample Med = SampleAtmosphereMedium(Alt, P);
        OpticalDepth += Med.ExtinctionTotal * Dt;
    }

    const float3 Transmittance = exp(-OpticalDepth);
    gStorageImages[NonUniformResourceIndex(P.LutUavIds.x)][DispatchThreadID.xy] = float4(Transmittance, 1.0);
}

// =============================================================================
// 2. CSMultiScatteringLUT (32 x 32): 每工作组 64 线程积分各向同性多散射传递函数 Psi_ms
// =============================================================================
groupshared float3 sMultiLum[64];
groupshared float3 sMultiFms[64];

[numthreads(1, 1, 64)]
void CSMultiScatteringLUT(
    uint3 GroupID : SV_GroupID,
    uint3 GroupThreadID : SV_GroupThreadID)
{
    const FSkyAtmosphereParams P = LoadSkyParams(PC.SkyDataAddr);
    const uint Lane = GroupThreadID.z;

    const float2 UV = (float2(GroupID.xy) + 0.5) / MULTISCATTER_LUT_RES;
    const float SunCosZenith = UV.x * 2.0 - 1.0;
    const float Radius = lerp(P.BottomRadiusKm + 0.002, P.TopRadiusKm - 0.002, UV.y);

    const float3 Pos = float3(0.0, Radius, 0.0);
    const float3 SunDir = float3(sqrt(max(1.0 - SunCosZenith * SunCosZenith, 0.0)), SunCosZenith, 0.0);

    // 64 方向 Fibonacci 均匀球面采样
    const float Z = 1.0 - 2.0 * (float(Lane) + 0.5) / 64.0;
    const float RHoriz = sqrt(max(1.0 - Z * Z, 0.0));
    const float Phi = float(Lane) * 2.39996323;
    const float3 RayDir = float3(RHoriz * cos(Phi), Z, RHoriz * sin(Phi));

    const float TTop = RaySphereIntersectNearest(Pos, RayDir, P.TopRadiusKm);
    const float TGround = RaySphereIntersectNearest(Pos, RayDir, P.BottomRadiusKm);
    const bool bHitGround = (TGround >= 0.0);
    const float TMax = bHitGround ? TGround : TTop;

    float3 Lum = float3(0.0, 0.0, 0.0);
    float3 Fms = float3(0.0, 0.0, 0.0);
    float3 Throughput = float3(1.0, 1.0, 1.0);

    if (TMax > 0.0)
    {
        const uint StepCount = 20u;
        const float Dt = TMax / float(StepCount);

        for (uint i = 0u; i < StepCount; ++i)
        {
            const float T = (float(i) + 0.5) * Dt;
            const float3 SamplePos = Pos + RayDir * T;
            const float SampleR = length(SamplePos);
            const float SampleAlt = SampleR - P.BottomRadiusKm;

            const FMediumSample Med = SampleAtmosphereMedium(SampleAlt, P);
            const float3 SampleTrans = exp(-Med.ExtinctionTotal * Dt);

            const float3 Up = SamplePos / max(SampleR, 1e-4);
            const float MuSun = dot(Up, SunDir);
            const float3 TransToSun = SampleTransmittanceLut(P, SampleR, MuSun);
            const float PlanetVis = ComputePlanetShadow(SamplePos, SunDir, P.BottomRadiusKm);

            // 太阳单次散射各向同性相位 1 / (4*PI)
            const float3 S = Med.ScatteringTotal * SKY_INV_4PI * TransToSun * PlanetVis;
            const float3 Sint = (S - S * SampleTrans) / max(Med.ExtinctionTotal, 1e-6);
            Lum += Throughput * Sint;

            // 单位各向同性辐射传递因子 f_ms（球面平均权重 p_u * dOmega = 1/64 在循环外统一乘入）
            const float3 MS = Med.ScatteringTotal;
            const float3 MSint = (MS - MS * SampleTrans) / max(Med.ExtinctionTotal, 1e-6);
            Fms += Throughput * MSint;

            Throughput *= SampleTrans;
        }

        if (bHitGround)
        {
            const float3 HitPos = Pos + RayDir * TGround;
            const float HitR = length(HitPos);
            const float3 HitUp = HitPos / max(HitR, 1e-4);
            const float NdotL = saturate(dot(HitUp, SunDir));
            const float3 TransSunGround = SampleTransmittanceLut(P, HitR, NdotL);
            Lum += Throughput * TransSunGround * NdotL * (P.GroundAlbedo / SKY_PI);
        }
    }

    // Hillaire Eq. 5-7: p_u * dOmega = (1 / (4*PI)) * (4*PI / 64) = 1 / 64
    const float SphereWeight = 1.0 / 64.0;
    sMultiLum[Lane] = Lum * SphereWeight;
    sMultiFms[Lane] = Fms * SphereWeight;
    GroupMemoryBarrierWithGroupSync();

    // 64 -> 1 树形规约
    [unroll]
    for (uint Stride = 32u; Stride > 0u; Stride >>= 1u)
    {
        if (Lane < Stride)
        {
            sMultiLum[Lane] += sMultiLum[Lane + Stride];
            sMultiFms[Lane] += sMultiFms[Lane + Stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (Lane == 0u)
    {
        const float3 PsiMs = sMultiLum[0] / max(1.0 - sMultiFms[0], float3(1e-4, 1e-4, 1e-4));
        gStorageImages[NonUniformResourceIndex(P.LutUavIds.y)][GroupID.xy] = float4(PsiMs, 1.0);
    }
}

// =============================================================================
// 3. CSSkyViewLUT (192 x 108): 30 步单散射 + 多散射积分天空穹顶辐亮度
// =============================================================================
[numthreads(8, 8, 1)]
void CSSkyViewLUT(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    if (DispatchThreadID.x >= uint(SKYVIEW_LUT_RES.x) ||
        DispatchThreadID.y >= uint(SKYVIEW_LUT_RES.y))
    {
        return;
    }

    const FSkyAtmosphereParams P = LoadSkyParams(PC.SkyDataAddr);
    const float2 UV = (float2(DispatchThreadID.xy) + 0.5) / SKYVIEW_LUT_RES;

    const float3 RayOrigin = float3(0.0, P.CameraRadiusKm, 0.0);
    const float3 RayDir = normalize(UvToSkyViewDir(UV, P.CameraRadiusKm, P.BottomRadiusKm));

    const float TTop = RaySphereIntersectNearest(RayOrigin, RayDir, P.TopRadiusKm);
    const float TGround = RaySphereIntersectNearest(RayOrigin, RayDir, P.BottomRadiusKm);
    const bool bHitGround = (TGround >= 0.0);
    const float TMax = bHitGround ? TGround : TTop;

    float3 Luminance = float3(0.0, 0.0, 0.0);
    if (TMax > 0.0)
    {
        const float CosTheta = dot(RayDir, P.SunDir);
        const float PhaseR = RayleighPhase(CosTheta);
        const float PhaseM = MiePhaseCornetteShanks(CosTheta, P.MiePhaseG);

        const uint StepCount = 30u;
        float3 Throughput = float3(1.0, 1.0, 1.0);
        float PrevT = 0.0;

        for (uint i = 0u; i < StepCount; ++i)
        {
            // 非线性步长分布（近地平线高密度采样，兼顾高层大气）
            const float NextFrac = float(i + 1u) / float(StepCount);
            const float NextT = TMax * (NextFrac * NextFrac);
            const float Dt = NextT - PrevT;
            const float MidT = 0.5 * (PrevT + NextT);
            PrevT = NextT;

            const float3 SamplePos = RayOrigin + RayDir * MidT;
            const float SampleR = length(SamplePos);
            const float SampleAlt = SampleR - P.BottomRadiusKm;

            const FMediumSample Med = SampleAtmosphereMedium(SampleAlt, P);
            const float3 SampleTrans = exp(-Med.ExtinctionTotal * Dt);

            const float3 Up = SamplePos / max(SampleR, 1e-4);
            const float MuSun = dot(Up, P.SunDir);
            const float3 TransToSun = SampleTransmittanceLut(P, SampleR, MuSun);
            const float PlanetVis = ComputePlanetShadow(SamplePos, P.SunDir, P.BottomRadiusKm);
            const float3 MultiScatter = SampleMultiScatteringLut(P, SampleR, MuSun);

            const float3 SingleScatter =
                (Med.ScatteringRayleigh * PhaseR + Med.ScatteringMie * PhaseM) * TransToSun * PlanetVis;
            const float3 TotalScatter = (SingleScatter + MultiScatter * Med.ScatteringTotal) * P.SolarIrradiance;

            const float3 Sint = (TotalScatter - TotalScatter * SampleTrans) / max(Med.ExtinctionTotal, 1e-6);
            Luminance += Throughput * Sint;
            Throughput *= SampleTrans;
        }

        // 地面散射回弹（用于地平线以下方向，避免地平线下方纯黑）
        if (bHitGround)
        {
            const float3 HitPos = RayOrigin + RayDir * TGround;
            const float HitR = length(HitPos);
            const float3 HitUp = HitPos / max(HitR, 1e-4);
            const float NdotL = saturate(dot(HitUp, P.SunDir));
            const float3 TransSun = SampleTransmittanceLut(P, HitR, NdotL);
            const float3 MultiScatter = SampleMultiScatteringLut(P, HitR, NdotL);
            Luminance += Throughput * (TransSun * NdotL + MultiScatter) * (P.GroundAlbedo / SKY_PI) * P.SolarIrradiance * 0.45;
        }
    }

    gStorageImages[NonUniformResourceIndex(P.LutUavIds.z)][DispatchThreadID.xy] = float4(Luminance, 1.0);
}

// =============================================================================
// 4. CSAerialPerspectiveLUT (1024 x 32):
//    32x32 视锥射线每线程顺序积分 32 层深度切片写入 2D 平铺体积图集 (slice * 32 + x, y)
// =============================================================================
[numthreads(4, 4, 1)]
void CSAerialPerspectiveLUT(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    if (DispatchThreadID.x >= uint(AERIAL_GRID_SIZE) ||
        DispatchThreadID.y >= uint(AERIAL_GRID_SIZE))
    {
        return;
    }

    const FSkyAtmosphereParams P = LoadSkyParams(PC.SkyDataAddr);
    const float2 UV = (float2(DispatchThreadID.xy) + 0.5) / AERIAL_GRID_SIZE;
    const float2 NDC = UV * 2.0 - 1.0;

    // 重建视锥射线方向
    const float4 WorldClip = SkyLoadMulMat4(PC.SkyDataAddr + SKY_INV_VP_OFFSET, float4(NDC, 0.5, 1.0));
    const float3 WorldPoint = WorldClip.xyz / max(abs(WorldClip.w), 1e-6) * sign(WorldClip.w);
    const float3 RayDir = normalize(WorldPoint - P.CameraPosWorld);

    const float3 RayOrigin = float3(0.0, P.CameraRadiusKm, 0.0);
    const float CosTheta = dot(RayDir, P.SunDir);
    const float PhaseR = RayleighPhase(CosTheta);
    const float PhaseM = MiePhaseCornetteShanks(CosTheta, P.MiePhaseG);

    // 物理距离映射到大气 km (乘以 AerialDistScale 适配 180m 城市尺度)
    const float MaxDistKm = (P.AerialMaxDistMeters * 0.001) * P.AerialDistScale;

    float3 InScatter = float3(0.0, 0.0, 0.0);
    float3 Throughput = float3(1.0, 1.0, 1.0);
    float PrevDistKm = 0.0;

    RWTexture2D<float4> AerialUav = gStorageImages[NonUniformResourceIndex(P.LutUavIds.w)];

    for (uint Slice = 0u; Slice < uint(AERIAL_GRID_SIZE); ++Slice)
    {
        const float SliceFrac = float(Slice + 1u) / AERIAL_GRID_SIZE;
        const float NextDistKm = MaxDistKm * (SliceFrac * SliceFrac);
        const float Dt = max(NextDistKm - PrevDistKm, 1e-5);
        const float MidT = 0.5 * (PrevDistKm + NextDistKm);
        PrevDistKm = NextDistKm;

        const float3 SamplePos = RayOrigin + RayDir * MidT;
        const float SampleR = max(length(SamplePos), P.BottomRadiusKm + 0.001);
        const float SampleAlt = SampleR - P.BottomRadiusKm;

        const FMediumSample Med = SampleAtmosphereMedium(SampleAlt, P);
        const float3 SampleTrans = exp(-Med.ExtinctionTotal * Dt);

        const float3 Up = SamplePos / SampleR;
        const float MuSun = dot(Up, P.SunDir);
        const float3 TransToSun = SampleTransmittanceLut(P, SampleR, MuSun);
        const float PlanetVis = ComputePlanetShadow(SamplePos, P.SunDir, P.BottomRadiusKm);
        const float3 MultiScatter = SampleMultiScatteringLut(P, SampleR, MuSun);

        const float3 SingleScatter =
            (Med.ScatteringRayleigh * PhaseR + Med.ScatteringMie * PhaseM) * TransToSun * PlanetVis;
        const float3 TotalScatter = (SingleScatter + MultiScatter * Med.ScatteringTotal) * P.SolarIrradiance;

        const float3 Sint = (TotalScatter - TotalScatter * SampleTrans) / max(Med.ExtinctionTotal, 1e-6);
        InScatter += Throughput * Sint;
        Throughput *= SampleTrans;

        const float MeanTransmittance = dot(Throughput, float3(1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0));
        const uint2 AtlasCoord = uint2(Slice * uint(AERIAL_GRID_SIZE) + DispatchThreadID.x, DispatchThreadID.y);
        AerialUav[AtlasCoord] = float4(InScatter, MeanTransmittance);
    }
}

// 从 1024x32 的 2D 水平平铺图集手写三线性采样 32x32x32 空气透视体积（零跨切片渗色）
float4 SampleAerialPerspectiveAtlas(FSkyAtmosphereParams P, float2 ScreenUv, float ViewDistMeters)
{
    const float NormDist = saturate(ViewDistMeters / max(P.AerialMaxDistMeters, 1.0));
    const float SliceCoord = sqrt(NormDist) * AERIAL_GRID_SIZE - 1.0;

    SamplerState LinearClamp = gSamplers[NonUniformResourceIndex(P.SamplerAndSceneIds.x)];
    Texture2D<float4> AerialTex = gTextures[NonUniformResourceIndex(P.LutTexIds.w)];

    // 限制每个 32x32 瓦片内的局部 U 到 [0.5/32, 31.5/32]，彻底防止相邻深度切片双线性串色
    const float LocalU = clamp(ScreenUv.x, 0.5 / AERIAL_GRID_SIZE, 1.0 - 0.5 / AERIAL_GRID_SIZE);
    const float LocalV = clamp(ScreenUv.y, 0.5 / AERIAL_GRID_SIZE, 1.0 - 0.5 / AERIAL_GRID_SIZE);

    if (SliceCoord <= 0.0)
    {
        const float U0 = (0.0 + LocalU) / AERIAL_GRID_SIZE;
        const float4 Slice0 = AerialTex.SampleLevel(LinearClamp, float2(U0, LocalV), 0.0);
        const float Weight = saturate(SliceCoord + 1.0);
        return lerp(float4(0.0, 0.0, 0.0, 1.0), Slice0, Weight);
    }

    const float ClampedSlice = min(SliceCoord, AERIAL_GRID_SIZE - 1.0001);
    const uint S0 = uint(floor(ClampedSlice));
    const uint S1 = min(S0 + 1u, uint(AERIAL_GRID_SIZE) - 1u);
    const float Frac = frac(ClampedSlice);

    const float U0 = (float(S0) + LocalU) / AERIAL_GRID_SIZE;
    const float U1 = (float(S1) + LocalU) / AERIAL_GRID_SIZE;

    const float4 Val0 = AerialTex.SampleLevel(LinearClamp, float2(U0, LocalV), 0.0);
    const float4 Val1 = AerialTex.SampleLevel(LinearClamp, float2(U1, LocalV), 0.0);
    return lerp(Val0, Val1, Frac);
}

// =============================================================================
// 5. CSSkyAerialComposite (ScreenW x ScreenH):
//    - Depth == 0.0 (Reverse-Z 远平面): 采样 SkyViewLUT + 物理太阳圆盘（含临边昏暗）
//    - Depth >  0.0 (场景几何体): Shaded 模式应用 32^3 空气透视 InScatter + Transmittance
// =============================================================================
[numthreads(8, 8, 1)]
void CSSkyAerialComposite(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    const FSkyAtmosphereParams P = LoadSkyParams(PC.SkyDataAddr);
    const uint ScreenW = uint(P.ScreenSize.x + 0.5);
    const uint ScreenH = uint(P.ScreenSize.y + 0.5);

    if (DispatchThreadID.x >= ScreenW || DispatchThreadID.y >= ScreenH)
    {
        return;
    }

    const int2 Coord = int2(DispatchThreadID.xy);
    const float Depth = gTextures[NonUniformResourceIndex(P.SamplerAndSceneIds.z)].Load(int3(Coord, 0)).r;
    const float2 ScreenUv = (float2(Coord) + 0.5) / P.ScreenSize;
    const float2 NDC = ScreenUv * 2.0 - 1.0;

    RWTexture2D<float4> HdrColorUav = gStorageImages[NonUniformResourceIndex(P.SamplerAndSceneIds.w)];

    // 1. 天空像素 (Reverse-Z 远平面 Depth == 0.0)
    if (Depth <= 1e-6)
    {
        // --viz denoiser-split (13): 保留中线 1 像素亮白分隔线贯穿天空区域
        if (P.VizMode == 13u && DispatchThreadID.x == (ScreenW / 2u))
        {
            return;
        }

        const float4 WorldClip = SkyLoadMulMat4(PC.SkyDataAddr + SKY_INV_VP_OFFSET, float4(NDC, 0.5, 1.0));
        const float3 WorldPoint = WorldClip.xyz / max(abs(WorldClip.w), 1e-6) * sign(WorldClip.w);
        const float3 RayDir = normalize(WorldPoint - P.CameraPosWorld);

        // 若俯视越过有限 180m 城市地面边界，平滑延续地平线大气散射，避免硬截断成暗灰星球地面
        const float BelowHorizonT = saturate(-RayDir.y / 0.35);
        const float3 HorizonSafeDir = normalize(float3(RayDir.x, max(RayDir.y, 0.002), RayDir.z));
        const float2 SkyUv = SkyViewDirToUv(HorizonSafeDir, P.CameraRadiusKm, P.BottomRadiusKm);
        SamplerState SkyWrapSampler = gSamplers[NonUniformResourceIndex(P.SamplerAndSceneIds.y)];
        float3 SkyRadiance = gTextures[NonUniformResourceIndex(P.LutTexIds.z)].SampleLevel(SkyWrapSampler, SkyUv, 0.0).rgb;
        SkyRadiance *= lerp(1.0, 0.78, BelowHorizonT);

        // 叠加物理角半径太阳圆盘（含临边昏暗与星球地平线遮挡）
        const float Beta = acos(clamp(P.BottomRadiusKm / max(P.CameraRadiusKm, P.BottomRadiusKm), 0.0, 1.0));
        const float RayElev = asin(clamp(RayDir.y, -1.0, 1.0));
        if (RayElev > -Beta)
        {
            const float CosSunAngle = dot(RayDir, P.SunDir);
            const float CosDiskOuter = cos(P.SunAngularRadiusRad);
            const float CosDiskInner = cos(P.SunAngularRadiusRad * 0.72);
            const float DiskMask = smoothstep(CosDiskOuter, CosDiskInner, CosSunAngle);

            // 柔和日冕光晕增强低仰角日出/日落的 HDR Bloom 层次
            const float Aureole = pow(saturate(CosSunAngle), 240.0) * 0.65;

            if (DiskMask > 0.0 || Aureole > 1e-5)
            {
                const float3 TransSun = SampleTransmittanceLut(P, P.CameraRadiusKm, P.SunDir.y);
                // 临边昏暗：圆心最亮，边缘微暖收敛
                const float Limb = 0.65 + 0.35 * saturate((CosSunAngle - CosDiskOuter) / max(1.0 - CosDiskOuter, 1e-6));
                const float3 SunDiskRadiance = TransSun * P.SolarIrradiance * (DiskMask * Limb * 28.0 + Aureole);
                SkyRadiance += SunDiskRadiance;
            }
        }

        HdrColorUav[DispatchThreadID.xy] = float4(max(SkyRadiance, 0.0), 1.0);
        return;
    }

    // 2. 场景几何像素：仅在正常 Shaded 模式下合成空气透视，调试可视化保持 100% 纯净颜色
    if (P.VizMode != 0u)
    {
        return;
    }

    const float4 WorldClip = SkyLoadMulMat4(PC.SkyDataAddr + SKY_INV_VP_OFFSET, float4(NDC, Depth, 1.0));
    const float3 WorldPos = WorldClip.xyz / max(abs(WorldClip.w), 1e-6) * sign(WorldClip.w);
    const float ViewDist = length(WorldPos - P.CameraPosWorld);

    const float4 Aerial = SampleAerialPerspectiveAtlas(P, ScreenUv, ViewDist);
    const float4 SceneColor = HdrColorUav[DispatchThreadID.xy];
    const float3 FinalHdr = SceneColor.rgb * Aerial.a + Aerial.rgb;
    HdrColorUav[DispatchThreadID.xy] = float4(max(FinalHdr, 0.0), SceneColor.a);
}
