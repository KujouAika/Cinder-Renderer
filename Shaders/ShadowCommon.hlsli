// =============================================================================
// ShadowCommon.hlsli - Stage 10 (Phase X-C) 3-Cascade CSM + 9-Tap Rotated Vogel-Disk PCF
//   - 被 BindlessPbr.hlsl / MeshletPbr.hlsl / VisBufferShade.hlsl 共享引用
//   - 要求包含本文件前已声明:
//       static const float PI
//       [[vk::binding(0, 0)]] SamplerState gSamplers[];
//       [[vk::binding(0, 1)]] Texture2D<float4> gTextures[];
// =============================================================================

static const uint64_t FRAME_VIEW_MATRIX_OFFSET   = 0ULL;
static const uint64_t FRAME_RT_META_OFFSET       = 600ULL; // uint2(RtShadowAoTexId, RtFlags)
static const uint64_t FRAME_SHADOW_DATA_OFFSET   = 608ULL;
static const uint64_t FRAME_RADCACHE_OFFSET      = 656ULL;
static const uint64_t FRAME_SHADOWMODE_OFFSET    = 664ULL;
static const uint64_t FRAME_GIFLAGS_OFFSET       = 668ULL;

static const uint SHADOW_MODE_CSM      = 0u;
static const uint SHADOW_MODE_SDF      = 1u;
static const uint SHADOW_MODE_HYBRID   = 2u;
static const uint SHADOW_MODE_RAYQUERY = 3u;

// FGpuShadowData 字节偏移 (严格 544 字节)
static const uint64_t SHADOW_LIGHT_VP_OFFSET     = 0ULL;   // float4x4[3]
static const uint64_t SHADOW_SPLITS_OFFSET       = 192ULL; // float4(split0, split1, split2, maxDist)
static const uint64_t SHADOW_TEXELS_OFFSET       = 208ULL; // float4(texel0, texel1, texel2, res)
static const uint64_t SHADOW_TEXIDS_OFFSET       = 512ULL; // uint4(tex0, tex1, tex2, samplerId)
static const uint64_t SHADOW_FLAGS_OFFSET        = 528ULL; // uint4(bEnableShadows, bVizCascades, Pad0, Pad1)

static const float SHADOW_GOLDEN_ANGLE           = 2.39996323; // PI * (3 - sqrt(5))
static const float SHADOW_PCF_DISK_TEXELS        = 2.25;
static const float SHADOW_RECEIVER_DEPTH_BIAS    = 0.00025;

float4 ShadowLoadMulMat4(uint64_t MatrixAddr, float4 Vec)
{
    const float4 Col0 = vk::RawBufferLoad<float4>(MatrixAddr + 0ULL,  16);
    const float4 Col1 = vk::RawBufferLoad<float4>(MatrixAddr + 16ULL, 16);
    const float4 Col2 = vk::RawBufferLoad<float4>(MatrixAddr + 32ULL, 16);
    const float4 Col3 = vk::RawBufferLoad<float4>(MatrixAddr + 48ULL, 16);
    return Col0 * Vec.x + Col1 * Vec.y + Col2 * Vec.z + Col3 * Vec.w;
}

// Interleaved Gradient Noise (Jimenez 2014): 确定性逐像素旋转角度，消除软阴影条带
float ShadowInterleavedGradientNoise(float2 PixelCoord)
{
    return frac(52.9829189 * frac(dot(PixelCoord, float2(0.06711056, 0.00583715))));
}

float SampleSingleCascadePCF(
    uint64_t ShadowDataAddr,
    uint CascadeIdx,
    float3 WorldPos,
    float3 GeoN,
    float3 SunL,
    float TexelSize,
    float ShadowMapRes,
    uint ShadowTexId,
    uint ShadowSamplerId,
    float RotationAngle)
{
    // 世界空间法线偏移 (Normal Offset Bias)：消除斜角表面阴影痤疮同时避免 Peter-Panning
    const float NdotL = saturate(dot(GeoN, SunL));
    const float NormalOffset = TexelSize * (1.25 + 1.50 * (1.0 - NdotL));
    const float3 BiasedWorldPos = WorldPos + GeoN * NormalOffset;

    const uint64_t LightVPAddr = ShadowDataAddr + SHADOW_LIGHT_VP_OFFSET + uint64_t(CascadeIdx) * 64ULL;
    const float4 LightClip = ShadowLoadMulMat4(LightVPAddr, float4(BiasedWorldPos, 1.0));
    const float2 UV = LightClip.xy * 0.5 + 0.5;
    const float ReceiverDepth = LightClip.z;

    if (UV.x <= 0.0 || UV.x >= 1.0 || UV.y <= 0.0 || UV.y >= 1.0 ||
        ReceiverDepth <= 0.0 || ReceiverDepth >= 1.0)
    {
        return 1.0;
    }

    SamplerState ShadowSampler = gSamplers[NonUniformResourceIndex(ShadowSamplerId)];
    Texture2D<float4> ShadowTex = gTextures[NonUniformResourceIndex(ShadowTexId)];

    const float FilterRadius = SHADOW_PCF_DISK_TEXELS / max(ShadowMapRes, 1.0);
    const float CompareDepth = ReceiverDepth - SHADOW_RECEIVER_DEPTH_BIAS;

    // 9-Tap Rotated Vogel-Disk PCF 软阴影过滤
    float LitSum = 0.0;
    [unroll]
    for (uint i = 0u; i < 9u; ++i)
    {
        const float R = sqrt((float(i) + 0.5) / 9.0);
        const float Theta = float(i) * SHADOW_GOLDEN_ANGLE + RotationAngle;
        const float2 DiskOffset = float2(cos(Theta), sin(Theta)) * (R * FilterRadius);
        const float SampleDepth = ShadowTex.SampleLevel(ShadowSampler, UV + DiskOffset, 0.0).r;
        LitSum += (CompareDepth <= SampleDepth) ? 1.0 : 0.0;
    }

    return LitSum * (1.0 / 9.0);
}

// 计算 3-Cascade CSM 阴影可见度因子 [0..1]，同时返回当前像素所属级联编号 (0/1/2, 3=超出阴影范围)
float EvaluateCascadedShadow(
    uint64_t FrameDataAddr,
    float3 WorldPos,
    float3 GeoN,
    float3 SunL,
    float2 ScreenPixelPos,
    out uint OutCascadeIdx)
{
    OutCascadeIdx = 3u;

    const uint64_t ShadowDataAddr = vk::RawBufferLoad<uint64_t>(FrameDataAddr + FRAME_SHADOW_DATA_OFFSET, 8);
    if (ShadowDataAddr == 0ULL)
    {
        return 1.0;
    }

    const float4 SplitDepths = vk::RawBufferLoad<float4>(ShadowDataAddr + SHADOW_SPLITS_OFFSET, 16);
    const float ViewZ = ShadowLoadMulMat4(FrameDataAddr + FRAME_VIEW_MATRIX_OFFSET, float4(WorldPos, 1.0)).z;
    const float ViewDepth = -ViewZ;

    if (ViewDepth <= 0.0 || ViewDepth >= SplitDepths.w)
    {
        return 1.0;
    }

    uint CascadeIdx = 2u;
    if (ViewDepth < SplitDepths.x)
    {
        CascadeIdx = 0u;
    }
    else if (ViewDepth < SplitDepths.y)
    {
        CascadeIdx = 1u;
    }
    OutCascadeIdx = CascadeIdx;

    const uint4 ShadowFlags = vk::RawBufferLoad<uint4>(ShadowDataAddr + SHADOW_FLAGS_OFFSET, 16);
    if (ShadowFlags.x == 0u)
    {
        return 1.0;
    }

    const float4 TexelSizes = vk::RawBufferLoad<float4>(ShadowDataAddr + SHADOW_TEXELS_OFFSET, 16);
    const uint4 TexAndSamplerIds = vk::RawBufferLoad<uint4>(ShadowDataAddr + SHADOW_TEXIDS_OFFSET, 16);

    const float ShadowMapRes = TexelSizes.w;
    const uint ShadowSamplerId = TexAndSamplerIds.w;

    const float Ign = ShadowInterleavedGradientNoise(floor(ScreenPixelPos));
    const float RotationAngle = Ign * (2.0 * PI);

    const float CurTexelSize = (CascadeIdx == 0u) ? TexelSizes.x : ((CascadeIdx == 1u) ? TexelSizes.y : TexelSizes.z);
    const uint CurTexId = (CascadeIdx == 0u) ? TexAndSamplerIds.x : ((CascadeIdx == 1u) ? TexAndSamplerIds.y : TexAndSamplerIds.z);

    float Shadow = SampleSingleCascadePCF(
        ShadowDataAddr,
        CascadeIdx,
        WorldPos,
        GeoN,
        SunL,
        CurTexelSize,
        ShadowMapRes,
        CurTexId,
        ShadowSamplerId,
        RotationAngle);

    // 级联边界 10% 平滑过渡混合，消除级联切换硬接缝
    if (CascadeIdx == 0u)
    {
        const float BlendBand = SplitDepths.x * 0.10;
        const float DistToEnd = SplitDepths.x - ViewDepth;
        if (DistToEnd < BlendBand)
        {
            const float BlendT = saturate(1.0 - DistToEnd / max(BlendBand, 1e-4));
            const float NextShadow = SampleSingleCascadePCF(
                ShadowDataAddr,
                1u,
                WorldPos,
                GeoN,
                SunL,
                TexelSizes.y,
                ShadowMapRes,
                TexAndSamplerIds.y,
                ShadowSamplerId,
                RotationAngle);
            Shadow = lerp(Shadow, NextShadow, BlendT);
        }
    }
    else if (CascadeIdx == 1u)
    {
        const float BlendBand = (SplitDepths.y - SplitDepths.x) * 0.10;
        const float DistToEnd = SplitDepths.y - ViewDepth;
        if (DistToEnd < BlendBand)
        {
            const float BlendT = saturate(1.0 - DistToEnd / max(BlendBand, 1e-4));
            const float NextShadow = SampleSingleCascadePCF(
                ShadowDataAddr,
                2u,
                WorldPos,
                GeoN,
                SunL,
                TexelSizes.z,
                ShadowMapRes,
                TexAndSamplerIds.z,
                ShadowSamplerId,
                RotationAngle);
            Shadow = lerp(Shadow, NextShadow, BlendT);
        }
    }
    else
    {
        // 远景阴影最大距离最后 10% 柔和淡出
        const float FadeStart = SplitDepths.w * 0.90;
        if (ViewDepth > FadeStart)
        {
            const float FadeT = saturate((ViewDepth - FadeStart) / max(SplitDepths.w - FadeStart, 1e-4));
            Shadow = lerp(Shadow, 1.0, FadeT);
        }
    }

    return Shadow;
}

// =============================================================================
// Stage 16: 统一阴影求值接口 (0=CSM Only, 1=SDF Only, 2=Hybrid CSM+SDF)
//   - bShadowsEnabled == false 时对全部模式立即返回 1.0
//   - Hybrid 模式下 < 26m 仅走 2048^2 CSM（零 SDF 光线步进开销），
//     26..48m smoothstep 平滑融合，>= 48m 无缝交由 Global 3-Clipmap SDF 软阴影延展至 200m+
// =============================================================================
float EvaluateShadow(
    uint64_t FrameDataAddr,
    float3 WorldPos,
    float3 GeoN,
    float3 SunL,
    float2 ScreenPixelPos,
    out uint OutCascadeIdx)
{
    OutCascadeIdx = 3u;

    const uint64_t ShadowDataAddr = vk::RawBufferLoad<uint64_t>(FrameDataAddr + FRAME_SHADOW_DATA_OFFSET, 8);
    if (ShadowDataAddr != 0ULL)
    {
        const uint4 ShadowFlags = vk::RawBufferLoad<uint4>(ShadowDataAddr + SHADOW_FLAGS_OFFSET, 16);
        if (ShadowFlags.x == 0u)
        {
            return 1.0;
        }
    }

    const uint ShadowMode = vk::RawBufferLoad<uint>(FrameDataAddr + FRAME_SHADOWMODE_OFFSET, 4);
    if (ShadowMode == SHADOW_MODE_RAYQUERY)
    {
        const uint2 RtMeta = vk::RawBufferLoad<uint2>(FrameDataAddr + FRAME_RT_META_OFFSET, 8);
        if ((RtMeta.y & 1u) != 0u)
        {
            return saturate(gTextures[NonUniformResourceIndex(RtMeta.x)].Load(int3(int2(ScreenPixelPos), 0)).r);
        }
        return EvaluateCascadedShadow(FrameDataAddr, WorldPos, GeoN, SunL, ScreenPixelPos, OutCascadeIdx);
    }

    if (ShadowMode == SHADOW_MODE_CSM)
    {
        return EvaluateCascadedShadow(FrameDataAddr, WorldPos, GeoN, SunL, ScreenPixelPos, OutCascadeIdx);
    }

    const float ViewZ = ShadowLoadMulMat4(FrameDataAddr + FRAME_VIEW_MATRIX_OFFSET, float4(WorldPos, 1.0)).z;
    const float ViewDepth = -ViewZ;

    // 同步推导级联索引以兼容 --viz cascades
    if (ShadowDataAddr != 0ULL)
    {
        const float4 SplitDepths = vk::RawBufferLoad<float4>(ShadowDataAddr + SHADOW_SPLITS_OFFSET, 16);
        if (ViewDepth > 0.0 && ViewDepth < SplitDepths.w)
        {
            OutCascadeIdx = (ViewDepth < SplitDepths.x) ? 0u : ((ViewDepth < SplitDepths.y) ? 1u : 2u);
        }
    }

    // Hybrid 近场 (< 26m)：仅走高锐度 2048^2 CSM，不触发 SDF Sphere Tracing
    if (ShadowMode == SHADOW_MODE_HYBRID && ViewDepth < 26.0)
    {
        return EvaluateCascadedShadow(FrameDataAddr, WorldPos, GeoN, SunL, ScreenPixelPos, OutCascadeIdx);
    }

    const uint64_t RadCacheAddr = vk::RawBufferLoad<uint64_t>(FrameDataAddr + FRAME_RADCACHE_OFFSET, 8);
    const uint64_t SdfDataAddr = (RadCacheAddr != 0ULL)
        ? vk::RawBufferLoad<uint64_t>(RadCacheAddr + 32ULL, 8)
        : 0ULL;

    if (SdfDataAddr == 0ULL)
    {
        return EvaluateCascadedShadow(FrameDataAddr, WorldPos, GeoN, SunL, ScreenPixelPos, OutCascadeIdx);
    }

    if (ShadowMode == SHADOW_MODE_SDF)
    {
        return TraceGlobalSdfSoftShadow(SdfDataAddr, WorldPos, GeoN, SunL, 96.0, 12.0, 28u);
    }

    // Hybrid 过渡带 (26m .. 48m)：平滑融合 CSM 与 Global SDF 软阴影
    if (ViewDepth < 48.0)
    {
        const float CsmShadow = EvaluateCascadedShadow(FrameDataAddr, WorldPos, GeoN, SunL, ScreenPixelPos, OutCascadeIdx);
        const float SdfShadow = TraceGlobalSdfSoftShadow(SdfDataAddr, WorldPos, GeoN, SunL, 96.0, 12.0, 28u);
        const float BlendT = smoothstep(26.0, 48.0, ViewDepth);
        return lerp(CsmShadow, SdfShadow, BlendT);
    }

    // Hybrid 远场 (>= 48m .. 200m+)：全由 Global 3-Clipmap SDF 软阴影无缝承接
    return TraceGlobalSdfSoftShadow(SdfDataAddr, WorldPos, GeoN, SunL, 110.0, 12.0, 28u);
}

// 级联分布调试叠色 (VizMode == 5: Cascade 0 = Emerald, Cascade 1 = Amber, Cascade 2 = Cobalt)
float3 ApplyCascadeVizTint(float3 MappedColor, uint CascadeIdx)
{
    if (CascadeIdx >= 3u)
    {
        return MappedColor;
    }

    float3 CascadeTint = float3(0.20, 0.50, 0.98); // Cascade 2: Cobalt
    if (CascadeIdx == 0u)
    {
        CascadeTint = float3(0.16, 0.88, 0.45);    // Cascade 0: Emerald
    }
    else if (CascadeIdx == 1u)
    {
        CascadeTint = float3(0.98, 0.68, 0.14);    // Cascade 1: Amber
    }

    const float Luma = dot(MappedColor, float3(0.299, 0.587, 0.114));
    const float3 ShadedTint = CascadeTint * (0.45 + 0.75 * Luma);
    return saturate(lerp(MappedColor, ShadedTint, 0.42));
}

// GPU-Driven Multi-LOD 调试着色 (VizMode == 6: LOD0=Emerald, LOD1=Cyan, LOD2=Amber, LOD3=Coral Red)
float3 EvaluateLodVizColor(uint LodLevel, float3 GeoN, float3 SunL)
{
    float3 LodColor = float3(0.92, 0.08, 0.06); // LOD3: Coral Red
    if (LodLevel == 0u)
    {
        LodColor = float3(0.02, 0.72, 0.16);    // LOD0: Emerald Green
    }
    else if (LodLevel == 1u)
    {
        LodColor = float3(0.02, 0.56, 0.96);    // LOD1: Bright Cyan
    }
    else if (LodLevel == 2u)
    {
        LodColor = float3(0.96, 0.52, 0.02);    // LOD2: Warm Amber
    }

    const float NdotL = saturate(dot(GeoN, SunL));
    const float Hemi = GeoN.y * 0.5 + 0.5;
    const float Shade = 0.28 + 0.22 * Hemi + 0.72 * NdotL;
    return LodColor * Shade * 1.25;
}
