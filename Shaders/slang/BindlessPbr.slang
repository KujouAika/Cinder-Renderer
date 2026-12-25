// =============================================================================
// BindlessPbr.slang - Stage 18 GPU-Driven 间接绘制 + Bindless PBR Slang 着色器
//   - 与 BindlessPbr.hlsl 严格等价的 Slang 模块化实现
//   - 通过 FMegaBufferGeometry : IGeometry 实现 64-Bit BDA 顶点与实例拉取
//   - 通过 FBindlessPbrMaterial : IMaterial 实现 Bindless 纹理采样与 TBN 法线重建
//   - 完整集成 Cook-Torrance GGX PBR + CSM/SDF/Hybrid 软阴影 + 3D Radiance Cache L1 SH GI
//   - 匹配 Cinder 4-Set Bindless 布局 (Set 0=Samplers, Set 1=Textures, Set 3=StorageBuffers)
// =============================================================================

import CinderInterfaces;

// 全局 Bindless 描述符数组 (与 FVulkanBindlessManager 4-Set 布局严格一致)
[[vk::binding(0, 0)]] SamplerState gSamplers[];
[[vk::binding(0, 1)]] Texture2D<float4> gTextures[];
[[vk::binding(0, 3)]] ByteAddressBuffer gStorageBuffers[];

struct FBindlessPbrPushConstants
{
    uint64_t VertexBufferAddr;
    uint64_t FrameDataAddr;
    uint64_t InstanceBufferAddr;
    uint64_t MaterialBufferAddr;
    uint64_t VisibleIdBufferAddr;
    uint PassPhase; // 1 = Phase 1, 2 = Phase 2 新显露补绘
    uint VizMode;   // 0 = Shaded, 1 = Phase, 5 = Cascades, 6 = LOD, 9 = GI, 10 = Shadows
};

[[vk::push_constant]] FBindlessPbrPushConstants PC;

struct FVSOutput
{
    float4 ClipPos      : SV_POSITION;
    float3 WorldPos     : TEXCOORD0;
    float3 WorldNorm    : TEXCOORD1;
    float4 WorldTangent : TEXCOORD2;
    float2 UV           : TEXCOORD3;
    nointerpolation uint InstanceIndex : TEXCOORD4;
    nointerpolation uint LodLevel      : TEXCOORD5;
};

// =============================================================================
// 1. IGeometry 具体实现: Mega-Buffer BDA 顶点与实例拉取
// =============================================================================
struct FMegaBufferGeometry : IGeometry
{
    TBdaPtr<uint> VisibleIds;
    TBdaPtr<FGpuVertex> Vertices;
    TBdaPtr<FGpuInstanceData> Instances;
    TBdaPtr<FGpuFrameData> FrameData;

    FVertexTransform fetchVertex(uint InVertexId, uint InInstanceId)
    {
        const uint PackedEntry = VisibleIds.loadAt(InInstanceId);
        const uint OriginalInstanceId = PackedEntry & 0x3FFFFFFFu;
        const uint LodLevel           = (PackedEntry >> 30u) & 0x3u;

        const FGpuVertex Vert = Vertices.loadAt(InVertexId);
        const FGpuInstanceData Inst = Instances.loadAt(OriginalInstanceId);
        const FGpuFrameData Frame = FrameData.load();

        const float4 WorldPos     = Inst.ModelMatrix.mulVec4(float4(Vert.PosU.xyz, 1.0));
        const float3 WorldNormal  = normalize(Inst.NormalMatrix.mulVec3(Vert.NormV.xyz));
        const float3 WorldTangent = normalize(Inst.ModelMatrix.mulVec3(Vert.Tangent.xyz));
        const float4 ClipPos      = Frame.ViewProjMatrix.mulVec4(WorldPos);

        FVertexTransform Out;
        Out.ClipPos       = ClipPos;
        Out.WorldPos      = WorldPos.xyz;
        Out.WorldNorm     = WorldNormal;
        Out.WorldTangent  = float4(WorldTangent, Vert.Tangent.w);
        Out.UV            = float2(Vert.PosU.w, Vert.NormV.w);
        Out.InstanceIndex = OriginalInstanceId;
        Out.LodLevel      = LodLevel;
        return Out;
    }
};

FVertexTransform TransformGeometry<G : IGeometry>(G InGeometry, uint InVertexId, uint InInstanceId)
{
    return InGeometry.fetchVertex(InVertexId, InInstanceId);
}

// =============================================================================
// 2. IMaterial 具体实现: Bindless PBR 材质求值 + 正交化 TBN 法线映射
// =============================================================================
struct FBindlessPbrMaterial : IMaterial
{
    FGpuMaterialData Mat;
    float4 ColorTint;

    FMaterialSample evaluate(
        float2 InUv,
        float2 InDdxUv,
        float2 InDdyUv,
        float3 InGeoNormalWS,
        float4 InWorldTangentWS)
    {
        const uint AlbedoTexId = Mat.TexAndSamplerIds.x;
        const uint NormalTexId = Mat.TexAndSamplerIds.y;
        const uint OrmTexId    = Mat.TexAndSamplerIds.z;
        const uint SamplerId   = Mat.TexAndSamplerIds.w;

        const float UvScale = Mat.EmissiveAndUvScale.w * max(ColorTint.a, 0.001);
        const float2 SampleUV = InUv * UvScale;
        const float2 DdxSample = InDdxUv * UvScale;
        const float2 DdySample = InDdyUv * UvScale;

        SamplerState BindlessSampler = gSamplers[NonUniformResourceIndex(SamplerId)];
        const float4 AlbedoSample = gTextures[NonUniformResourceIndex(AlbedoTexId)].SampleGrad(BindlessSampler, SampleUV, DdxSample, DdySample);
        const float3 NormalSample = gTextures[NonUniformResourceIndex(NormalTexId)].SampleGrad(BindlessSampler, SampleUV, DdxSample, DdySample).xyz;
        const float3 OrmSample    = gTextures[NonUniformResourceIndex(OrmTexId)].SampleGrad(BindlessSampler, SampleUV, DdxSample, DdySample).rgb;

        // 重建正交 TBN 基底并解码切线空间法线
        const float3 GeoN = normalize(InGeoNormalWS);
        float3 T = InWorldTangentWS.xyz - dot(InWorldTangentWS.xyz, GeoN) * GeoN;
        const float TLen = length(T);
        T = (TLen > 1e-5)
            ? (T / TLen)
            : normalize(abs(GeoN.y) < 0.99 ? cross(float3(0.0, 1.0, 0.0), GeoN) : cross(float3(1.0, 0.0, 0.0), GeoN));
        const float3 B = cross(GeoN, T) * InWorldTangentWS.w;

        float3 NormalTS = NormalSample * 2.0 - 1.0;
        NormalTS.xy *= Mat.MatFactors.z; // NormalStrength
        NormalTS = normalize(NormalTS);

        FMaterialSample Sample;
        Sample.Albedo    = AlbedoSample.rgb * Mat.BaseColorFactor.rgb * ColorTint.rgb;
        Sample.NormalWS  = normalize(T * NormalTS.x + B * NormalTS.y + GeoN * NormalTS.z);
        Sample.AO        = saturate(OrmSample.r);
        Sample.Roughness = clamp(OrmSample.g * Mat.MatFactors.y, 0.06, 1.0);
        Sample.Metallic  = saturate(OrmSample.b * Mat.MatFactors.x);
        Sample.Emissive  = Mat.EmissiveAndUvScale.xyz;
        return Sample;
    }
};

FMaterialSample EvaluateSurfaceMaterial<M : IMaterial>(
    M InMaterial,
    float2 InUv,
    float2 InDdxUv,
    float2 InDdyUv,
    float3 InGeoNormalWS,
    float4 InWorldTangentWS)
{
    return InMaterial.evaluate(InUv, InDdxUv, InDdyUv, InGeoNormalWS, InWorldTangentWS);
}

// =============================================================================
// 3. Global 3-Clipmap SDF 软阴影追踪 (与 SdfCommon.hlsli 严格一致)
// =============================================================================
static const uint SDF_CLIPMAP_COUNT = 3u;

float SortableUintToFloat(uint InSortable)
{
    const uint Mask = ((InSortable & 0x80000000u) != 0u) ? 0x80000000u : 0xFFFFFFFFu;
    return asfloat(InSortable ^ Mask);
}

float FetchClipmapVoxel(uint InBufSlot, uint3 InDims, uint3 InCoord)
{
    const uint FlatIdx = (InCoord.z * InDims.y + InCoord.y) * InDims.x + InCoord.x;
    const uint Packed = gStorageBuffers[NonUniformResourceIndex(InBufSlot)].Load(FlatIdx * 4u);
    return SortableUintToFloat(Packed);
}

float SampleClipmapSdf(FSdfClipmapDesc InClip, float3 InWorldPos)
{
    const float3 Origin = InClip.OriginAndVoxelSize.xyz;
    const float VoxelSize = InClip.OriginAndVoxelSize.w;
    const uint3 Dims = InClip.DimsAndBufferId.xyz;
    const uint BufSlot = InClip.DimsAndBufferId.w;

    const float3 MaxCoord = float3(Dims) - 1.0001;
    const float3 GridF = clamp((InWorldPos - Origin) / VoxelSize - 0.5, float3(0.0, 0.0, 0.0), MaxCoord);
    const uint3 Base = uint3(GridF);
    const uint3 Next = min(Base + 1u, Dims - 1u);
    const float3 Frac = GridF - float3(Base);

    const float C000 = FetchClipmapVoxel(BufSlot, Dims, uint3(Base.x, Base.y, Base.z));
    const float C100 = FetchClipmapVoxel(BufSlot, Dims, uint3(Next.x, Base.y, Base.z));
    const float C010 = FetchClipmapVoxel(BufSlot, Dims, uint3(Base.x, Next.y, Base.z));
    const float C110 = FetchClipmapVoxel(BufSlot, Dims, uint3(Next.x, Next.y, Base.z));
    const float C001 = FetchClipmapVoxel(BufSlot, Dims, uint3(Base.x, Base.y, Next.z));
    const float C101 = FetchClipmapVoxel(BufSlot, Dims, uint3(Next.x, Base.y, Next.z));
    const float C011 = FetchClipmapVoxel(BufSlot, Dims, uint3(Base.x, Next.y, Next.z));
    const float C111 = FetchClipmapVoxel(BufSlot, Dims, uint3(Next.x, Next.y, Next.z));

    const float C00 = lerp(C000, C100, Frac.x);
    const float C10 = lerp(C010, C110, Frac.x);
    const float C01 = lerp(C001, C101, Frac.x);
    const float C11 = lerp(C011, C111, Frac.x);

    const float C0 = lerp(C00, C10, Frac.y);
    const float C1 = lerp(C01, C11, Frac.y);
    return lerp(C0, C1, Frac.z);
}

float SampleGlobalSdf(uint64_t InSdfDataAddr, float3 InWorldPos, out uint OutClipmapIdx)
{
    TBdaPtr<FSdfClipmapDesc> Clipmaps = TBdaPtr<FSdfClipmapDesc>(InSdfDataAddr);
    [unroll]
    for (uint c = 0u; c < SDF_CLIPMAP_COUNT; ++c)
    {
        const FSdfClipmapDesc Clip = Clipmaps.loadAt(c);
        const float3 Origin = Clip.OriginAndVoxelSize.xyz;
        const float VoxelSize = Clip.OriginAndVoxelSize.w;
        const float3 Extent = Clip.ExtentAndInfluenceMargin.xyz;
        const float EdgeMargin = VoxelSize * ((c < 2u) ? 1.5 : 0.75);
        const float3 SafeMin = Origin + EdgeMargin;
        const float3 SafeMax = Origin + Extent - EdgeMargin;
        if (all(InWorldPos >= SafeMin) && all(InWorldPos <= SafeMax))
        {
            OutClipmapIdx = c;
            return SampleClipmapSdf(Clip, InWorldPos);
        }
    }

    OutClipmapIdx = SDF_CLIPMAP_COUNT;
    return InWorldPos.y;
}

float TraceGlobalSdfSoftShadow(
    uint64_t InSdfDataAddr,
    float3 InWorldPos,
    float3 InGeoN,
    float3 InSunDir,
    float InMaxDist,
    float InPenumbraK,
    uint InMaxSteps)
{
    if (InSdfDataAddr == 0ULL)
    {
        return 1.0;
    }

    if (dot(InGeoN, InSunDir) <= 0.0)
    {
        return 0.0;
    }

    TBdaPtr<FSdfClipmapDesc> Clipmaps = TBdaPtr<FSdfClipmapDesc>(InSdfDataAddr);
    float LocalVoxel = 0.50;
    [unroll]
    for (uint c = 0u; c < SDF_CLIPMAP_COUNT; ++c)
    {
        const FSdfClipmapDesc Clip = Clipmaps.loadAt(c);
        const float3 Origin = Clip.OriginAndVoxelSize.xyz;
        const float VoxelSize = Clip.OriginAndVoxelSize.w;
        const float3 Extent = Clip.ExtentAndInfluenceMargin.xyz;
        const float EdgeMargin = VoxelSize * ((c < 2u) ? 1.5 : 0.75);
        if (all(InWorldPos >= Origin + EdgeMargin) && all(InWorldPos <= Origin + Extent - EdgeMargin))
        {
            LocalVoxel = VoxelSize;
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

        bool bSaturatedAir = false;
        if (ClipIdx < SDF_CLIPMAP_COUNT)
        {
            const float ClipMargin = Clipmaps.loadAt(ClipIdx).ExtentAndInfluenceMargin.w;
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

// =============================================================================
// 4. 3-Cascade CSM + Hybrid CSM/SDF 统一阴影求值 (与 ShadowCommon.hlsli 严格一致)
// =============================================================================
static const uint SHADOW_MODE_CSM    = 0u;
static const uint SHADOW_MODE_SDF    = 1u;
static const uint SHADOW_MODE_HYBRID = 2u;

static const float SHADOW_GOLDEN_ANGLE        = 2.39996323;
static const float SHADOW_PCF_DISK_TEXELS     = 2.25;
static const float SHADOW_RECEIVER_DEPTH_BIAS = 0.00025;

float ShadowInterleavedGradientNoise(float2 InPixelCoord)
{
    return frac(52.9829189 * frac(dot(InPixelCoord, float2(0.06711056, 0.00583715))));
}

float SampleSingleCascadePCF(
    uint64_t InShadowDataAddr,
    uint InCascadeIdx,
    float3 InWorldPos,
    float3 InGeoN,
    float3 InSunL,
    float InTexelSize,
    float InShadowMapRes,
    uint InShadowTexId,
    uint InShadowSamplerId,
    float InRotationAngle)
{
    const float NdotL = saturate(dot(InGeoN, InSunL));
    const float NormalOffset = InTexelSize * (1.25 + 1.50 * (1.0 - NdotL));
    const float3 BiasedWorldPos = InWorldPos + InGeoN * NormalOffset;

    TBdaPtr<FColMat4> LightVPs = TBdaPtr<FColMat4>(InShadowDataAddr);
    const FColMat4 LightVP = LightVPs.loadAt(InCascadeIdx);
    const float4 LightClip = LightVP.mulVec4(float4(BiasedWorldPos, 1.0));
    const float2 UV = LightClip.xy * 0.5 + 0.5;
    const float ReceiverDepth = LightClip.z;

    if (UV.x <= 0.0 || UV.x >= 1.0 || UV.y <= 0.0 || UV.y >= 1.0 ||
        ReceiverDepth <= 0.0 || ReceiverDepth >= 1.0)
    {
        return 1.0;
    }

    SamplerState ShadowSampler = gSamplers[NonUniformResourceIndex(InShadowSamplerId)];
    Texture2D<float4> ShadowTex = gTextures[NonUniformResourceIndex(InShadowTexId)];

    const float FilterRadius = SHADOW_PCF_DISK_TEXELS / max(InShadowMapRes, 1.0);
    const float CompareDepth = ReceiverDepth - SHADOW_RECEIVER_DEPTH_BIAS;

    float LitSum = 0.0;
    [unroll]
    for (uint i = 0u; i < 9u; ++i)
    {
        const float R = sqrt((float(i) + 0.5) / 9.0);
        const float Theta = float(i) * SHADOW_GOLDEN_ANGLE + InRotationAngle;
        const float2 DiskOffset = float2(cos(Theta), sin(Theta)) * (R * FilterRadius);
        const float SampleDepth = ShadowTex.SampleLevel(ShadowSampler, UV + DiskOffset, 0.0).r;
        LitSum += (CompareDepth <= SampleDepth) ? 1.0 : 0.0;
    }

    return LitSum * (1.0 / 9.0);
}

float EvaluateCascadedShadow(
    FGpuFrameData InFrame,
    float3 InWorldPos,
    float3 InGeoN,
    float3 InSunL,
    float2 InScreenPixelPos,
    out uint OutCascadeIdx)
{
    OutCascadeIdx = 3u;
    if (InFrame.ShadowDataAddr == 0ULL)
    {
        return 1.0;
    }

    TBdaPtr<FGpuShadowData> ShadowPtr = TBdaPtr<FGpuShadowData>(InFrame.ShadowDataAddr);
    const FGpuShadowData ShadowData = ShadowPtr.load();

    const float4 SplitDepths = ShadowData.SplitDepths;
    const float ViewZ = InFrame.ViewMatrix.mulVec4(float4(InWorldPos, 1.0)).z;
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

    if (ShadowData.ShadowFlags.x == 0u)
    {
        return 1.0;
    }

    const float4 TexelSizes = ShadowData.TexelSizes;
    const uint4 TexAndSamplerIds = ShadowData.TexAndSamplerIds;
    const float ShadowMapRes = TexelSizes.w;
    const uint ShadowSamplerId = TexAndSamplerIds.w;

    const float Ign = ShadowInterleavedGradientNoise(floor(InScreenPixelPos));
    const float RotationAngle = Ign * (2.0 * PI);

    const float CurTexelSize = (CascadeIdx == 0u) ? TexelSizes.x : ((CascadeIdx == 1u) ? TexelSizes.y : TexelSizes.z);
    const uint CurTexId = (CascadeIdx == 0u) ? TexAndSamplerIds.x : ((CascadeIdx == 1u) ? TexAndSamplerIds.y : TexAndSamplerIds.z);

    float Shadow = SampleSingleCascadePCF(
        InFrame.ShadowDataAddr,
        CascadeIdx,
        InWorldPos,
        InGeoN,
        InSunL,
        CurTexelSize,
        ShadowMapRes,
        CurTexId,
        ShadowSamplerId,
        RotationAngle);

    if (CascadeIdx == 0u)
    {
        const float BlendBand = SplitDepths.x * 0.10;
        const float DistToEnd = SplitDepths.x - ViewDepth;
        if (DistToEnd < BlendBand)
        {
            const float BlendT = saturate(1.0 - DistToEnd / max(BlendBand, 1e-4));
            const float NextShadow = SampleSingleCascadePCF(
                InFrame.ShadowDataAddr,
                1u,
                InWorldPos,
                InGeoN,
                InSunL,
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
                InFrame.ShadowDataAddr,
                2u,
                InWorldPos,
                InGeoN,
                InSunL,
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
        const float FadeStart = SplitDepths.w * 0.90;
        if (ViewDepth > FadeStart)
        {
            const float FadeT = saturate((ViewDepth - FadeStart) / max(SplitDepths.w - FadeStart, 1e-4));
            Shadow = lerp(Shadow, 1.0, FadeT);
        }
    }

    return Shadow;
}

float EvaluateShadow(
    FGpuFrameData InFrame,
    float3 InWorldPos,
    float3 InGeoN,
    float3 InSunL,
    float2 InScreenPixelPos,
    out uint OutCascadeIdx)
{
    OutCascadeIdx = 3u;

    if (InFrame.ShadowDataAddr != 0ULL)
    {
        TBdaPtr<FGpuShadowData> ShadowPtr = TBdaPtr<FGpuShadowData>(InFrame.ShadowDataAddr);
        const FGpuShadowData ShadowData = ShadowPtr.load();
        if (ShadowData.ShadowFlags.x == 0u)
        {
            return 1.0;
        }
    }

    if (InFrame.ShadowMode == SHADOW_MODE_CSM)
    {
        return EvaluateCascadedShadow(InFrame, InWorldPos, InGeoN, InSunL, InScreenPixelPos, OutCascadeIdx);
    }

    const float ViewZ = InFrame.ViewMatrix.mulVec4(float4(InWorldPos, 1.0)).z;
    const float ViewDepth = -ViewZ;

    if (InFrame.ShadowDataAddr != 0ULL)
    {
        TBdaPtr<FGpuShadowData> ShadowPtr = TBdaPtr<FGpuShadowData>(InFrame.ShadowDataAddr);
        const float4 SplitDepths = ShadowPtr.load().SplitDepths;
        if (ViewDepth > 0.0 && ViewDepth < SplitDepths.w)
        {
            OutCascadeIdx = (ViewDepth < SplitDepths.x) ? 0u : ((ViewDepth < SplitDepths.y) ? 1u : 2u);
        }
    }

    if (InFrame.ShadowMode == SHADOW_MODE_HYBRID && ViewDepth < 26.0)
    {
        return EvaluateCascadedShadow(InFrame, InWorldPos, InGeoN, InSunL, InScreenPixelPos, OutCascadeIdx);
    }

    uint64_t SdfDataAddr = 0ULL;
    if (InFrame.RadianceCacheAddr != 0ULL)
    {
        TBdaPtr<FGpuRadianceCacheData> RadPtr = TBdaPtr<FGpuRadianceCacheData>(InFrame.RadianceCacheAddr);
        SdfDataAddr = RadPtr.load().SdfDataAddr;
    }

    if (SdfDataAddr == 0ULL)
    {
        return EvaluateCascadedShadow(InFrame, InWorldPos, InGeoN, InSunL, InScreenPixelPos, OutCascadeIdx);
    }

    if (InFrame.ShadowMode == SHADOW_MODE_SDF)
    {
        return TraceGlobalSdfSoftShadow(SdfDataAddr, InWorldPos, InGeoN, InSunL, 96.0, 12.0, 28u);
    }

    if (ViewDepth < 48.0)
    {
        const float CsmShadow = EvaluateCascadedShadow(InFrame, InWorldPos, InGeoN, InSunL, InScreenPixelPos, OutCascadeIdx);
        const float SdfShadow = TraceGlobalSdfSoftShadow(SdfDataAddr, InWorldPos, InGeoN, InSunL, 96.0, 12.0, 28u);
        const float BlendT = smoothstep(26.0, 48.0, ViewDepth);
        return lerp(CsmShadow, SdfShadow, BlendT);
    }

    return TraceGlobalSdfSoftShadow(SdfDataAddr, InWorldPos, InGeoN, InSunL, 110.0, 12.0, 28u);
}

// =============================================================================
// 5. 3D Radiance Cache (L1 SH) Geomerics 漫反射间接光照求值
// =============================================================================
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

float4 LoadProbeFloat4(uint InBufId, uint InVec4Idx)
{
    return asfloat(gStorageBuffers[NonUniformResourceIndex(InBufId)].Load4(InVec4Idx * 16u));
}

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

    TBdaPtr<FGpuRadianceCacheData> RadPtr = TBdaPtr<FGpuRadianceCacheData>(InRadCacheAddr);
    const FGpuRadianceCacheData Rad = RadPtr.load();
    if (Rad.Flags.y == 0u)
    {
        return float3(0.0, 0.0, 0.0);
    }

    const float3 GridOrigin = Rad.OriginAndSpacing.xyz;
    const float Spacing = max(Rad.OriginAndSpacing.w, 1e-4);
    const uint3 Dims = Rad.DimsAndCount.xyz;
    if (Dims.x < 2u || Dims.y < 2u || Dims.z < 2u)
    {
        return float3(0.0, 0.0, 0.0);
    }

    const float3 SamplePos = InWorldPos + InGeoN * 0.65;
    const float3 GridF = (SamplePos - GridOrigin) / Spacing;
    const float3 MaxGrid = float3(Dims - 1u);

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

    const uint ProbeBufId = Rad.IdsAndAlpha.x;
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

                const float4 Meta = LoadProbeFloat4(ProbeBufId, ElemBase + 3u);
                const float ValidW = saturate(Meta.x);
                if (ValidW <= 1e-4)
                {
                    continue;
                }

                const float3 ProbePos = GridOrigin + float3(X, Y, Z) * Spacing;
                const float3 ToProbe = ProbePos - InWorldPos;
                const float Dist = length(ToProbe);
                const float3 DirToProbe = (Dist > 1e-4) ? (ToProbe / Dist) : InGeoN;

                const float BackfaceW = pow(saturate(dot(DirToProbe, InGeoN) * 0.5 + 0.5), 1.5);
                const float W = (Wx * Wy * Wz) * ValidW * (0.04 + 0.96 * BackfaceW);

                const float4 ShR = LoadProbeFloat4(ProbeBufId, ElemBase + 0u);
                const float4 ShG = LoadProbeFloat4(ProbeBufId, ElemBase + 1u);
                const float4 ShB = LoadProbeFloat4(ProbeBufId, ElemBase + 2u);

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
    const float3 Irradiance = float3(
        EvaluateGeomericsSH(ShRSum * InvW, InShadeN),
        EvaluateGeomericsSH(ShGSum * InvW, InShadeN),
        EvaluateGeomericsSH(ShBSum * InvW, InShadeN));

    OutGridCoverage = GridCoverage;
    return max(Irradiance, float3(0.0, 0.0, 0.0)) * Rad.SunColorGiIntensity.w;
}

// =============================================================================
// 6. Cook-Torrance GGX PBR 与调试着色辅助函数
// =============================================================================
float DistributionGGX(float InNdotH, float InRoughness)
{
    const float A = InRoughness * InRoughness;
    const float A2 = A * A;
    const float Denom = (InNdotH * InNdotH) * (A2 - 1.0) + 1.0;
    return A2 / max(PI * Denom * Denom, 1e-6);
}

float GeometrySchlickGGX(float InNdotX, float InRoughness)
{
    const float R = InRoughness + 1.0;
    const float K = (R * R) / 8.0;
    return InNdotX / max(InNdotX * (1.0 - K) + K, 1e-6);
}

float GeometrySmith(float InNdotV, float InNdotL, float InRoughness)
{
    return GeometrySchlickGGX(InNdotV, InRoughness) * GeometrySchlickGGX(InNdotL, InRoughness);
}

float3 FresnelSchlick(float InCosTheta, float3 InF0)
{
    return InF0 + (1.0 - InF0) * pow(saturate(1.0 - InCosTheta), 5.0);
}

float3 EvaluateDirectionalLight(
    float3 InN,
    float3 InV,
    float3 InL,
    float3 InLightRadiance,
    float3 InAlbedo,
    float InMetallic,
    float InRoughness,
    float3 InF0)
{
    const float NdotL = saturate(dot(InN, InL));
    if (NdotL <= 0.0)
    {
        return float3(0.0, 0.0, 0.0);
    }

    const float3 H = normalize(InV + InL);
    const float NdotV = max(dot(InN, InV), 1e-4);
    const float NdotH = saturate(dot(InN, H));
    const float HdotV = saturate(dot(H, InV));

    const float D = DistributionGGX(NdotH, InRoughness);
    const float G = GeometrySmith(NdotV, NdotL, InRoughness);
    const float3 F = FresnelSchlick(HdotV, InF0);

    const float3 Specular = (D * G * F) / max(4.0 * NdotV * NdotL, 1e-4);
    const float3 Kd = (1.0 - F) * (1.0 - InMetallic);
    const float3 Diffuse = Kd * InAlbedo / PI;

    return (Diffuse + Specular) * InLightRadiance * NdotL;
}

float3 ApplyCascadeVizTint(float3 InMappedColor, uint InCascadeIdx)
{
    if (InCascadeIdx >= 3u)
    {
        return InMappedColor;
    }

    float3 CascadeTint = float3(0.20, 0.50, 0.98);
    if (InCascadeIdx == 0u)
    {
        CascadeTint = float3(0.16, 0.88, 0.45);
    }
    else if (InCascadeIdx == 1u)
    {
        CascadeTint = float3(0.98, 0.68, 0.14);
    }

    const float Luma = dot(InMappedColor, float3(0.299, 0.587, 0.114));
    const float3 ShadedTint = CascadeTint * (0.45 + 0.75 * Luma);
    return saturate(lerp(InMappedColor, ShadedTint, 0.42));
}

float3 EvaluateLodVizColor(uint InLodLevel, float3 InGeoN, float3 InSunL)
{
    float3 LodColor = float3(0.92, 0.08, 0.06);
    if (InLodLevel == 0u)
    {
        LodColor = float3(0.02, 0.72, 0.16);
    }
    else if (InLodLevel == 1u)
    {
        LodColor = float3(0.02, 0.56, 0.96);
    }
    else if (InLodLevel == 2u)
    {
        LodColor = float3(0.96, 0.52, 0.02);
    }

    const float NdotL = saturate(dot(InGeoN, InSunL));
    const float Hemi = InGeoN.y * 0.5 + 0.5;
    const float Shade = 0.28 + 0.22 * Hemi + 0.72 * NdotL;
    return LodColor * Shade * 1.25;
}

// =============================================================================
// 7. 着色器入口点: Vertex Shader + Fragment Shader
// =============================================================================
[shader("vertex")]
FVSOutput VSMain(uint VertexID : SV_VulkanVertexID, uint InstanceID : SV_VulkanInstanceID)
{
    FMegaBufferGeometry Geometry;
    Geometry.VisibleIds = TBdaPtr<uint>(PC.VisibleIdBufferAddr);
    Geometry.Vertices   = TBdaPtr<FGpuVertex>(PC.VertexBufferAddr);
    Geometry.Instances  = TBdaPtr<FGpuInstanceData>(PC.InstanceBufferAddr);
    Geometry.FrameData  = TBdaPtr<FGpuFrameData>(PC.FrameDataAddr);

    const FVertexTransform Tx = TransformGeometry(Geometry, VertexID, InstanceID);

    FVSOutput Out;
    Out.ClipPos       = Tx.ClipPos;
    Out.WorldPos      = Tx.WorldPos;
    Out.WorldNorm     = Tx.WorldNorm;
    Out.WorldTangent  = Tx.WorldTangent;
    Out.UV            = Tx.UV;
    Out.InstanceIndex = Tx.InstanceIndex;
    Out.LodLevel      = Tx.LodLevel;
    return Out;
}

[shader("fragment")]
float4 PSMain(FVSOutput Input) : SV_TARGET
{
    const float2 DdxUv = ddx_coarse(Input.UV);
    const float2 DdyUv = ddy_coarse(Input.UV);

    TBdaPtr<FGpuFrameData> FramePtr = TBdaPtr<FGpuFrameData>(PC.FrameDataAddr);
    const FGpuFrameData Frame = FramePtr.load();

    // GPU-Driven Multi-LOD 调试可视化 (--viz lod)
    if (PC.VizMode == 6u)
    {
        const float3 GeoN = normalize(Input.WorldNorm);
        const float3 SunL = normalize(Frame.SunDirIntensity.xyz);
        return float4(EvaluateLodVizColor(Input.LodLevel, GeoN, SunL), 1.0);
    }

    TBdaPtr<FGpuInstanceData> InstPtr = TBdaPtr<FGpuInstanceData>(PC.InstanceBufferAddr);
    const FGpuInstanceData Inst = InstPtr.loadAt(Input.InstanceIndex);
    const uint MaterialId = Inst.Meta.y;

    TBdaPtr<FGpuMaterialData> MatPtr = TBdaPtr<FGpuMaterialData>(PC.MaterialBufferAddr);
    const FGpuMaterialData MatData = MatPtr.loadAt(MaterialId);

    // 1 & 2 & 3. 通过 IMaterial 接口采样 Bindless 纹理并重建切线空间法线与物理参数
    FBindlessPbrMaterial PbrMat;
    PbrMat.Mat = MatData;
    PbrMat.ColorTint = Inst.ColorTintAndUvScale;

    const FMaterialSample Surf = EvaluateSurfaceMaterial(
        PbrMat,
        Input.UV,
        DdxUv,
        DdyUv,
        Input.WorldNorm,
        Input.WorldTangent);

    const float3 GeoN = normalize(Input.WorldNorm);
    const float3 N = Surf.NormalWS;
    const float3 ViewVec = Frame.CameraPosTime.xyz - Input.WorldPos;
    const float ViewDist = length(ViewVec);
    const float3 V = ViewVec / max(ViewDist, 1e-4);
    const float3 F0 = lerp(float3(0.04, 0.04, 0.04), Surf.Albedo, Surf.Metallic);

    // 4. 直接光（主太阳光 * CSM / SDF / Hybrid 软阴影）
    const float3 SunL = normalize(Frame.SunDirIntensity.xyz);
    const float3 SunRadiance = Frame.SunColorAmbient.rgb * Frame.SunDirIntensity.w;
    uint CascadeIdx = 3u;
    const float ShadowFactor = EvaluateShadow(
        Frame,
        Input.WorldPos,
        GeoN,
        SunL,
        Input.ClipPos.xy,
        CascadeIdx);

    if (PC.VizMode == 10u)
    {
        return float4(ShadowFactor, ShadowFactor, ShadowFactor, 1.0);
    }

    float3 DirectLight = EvaluateDirectionalLight(N, V, SunL, SunRadiance, Surf.Albedo, Surf.Metallic, Surf.Roughness, F0) * ShadowFactor;

    // 5. 3D Radiance Cache (L1 SH 间接漫反射 + Color Bleeding)
    const float HemiFactor = N.y * 0.5 + 0.5;
    const float3 FallbackHemi = lerp(Frame.GroundColor.rgb, Frame.SkyColor.rgb, HemiFactor) * Frame.SunColorAmbient.a;

    float GiCoverage = 0.0;
    float3 IndirectIrradiance = FallbackHemi;
    if ((Frame.GiFlags & 1u) != 0u && Frame.RadianceCacheAddr != 0ULL)
    {
        const float3 GiIrradiance = EvaluateRadianceCacheGI(Frame.RadianceCacheAddr, Input.WorldPos, GeoN, N, GiCoverage);
        IndirectIrradiance = lerp(FallbackHemi, GiIrradiance, GiCoverage);
    }

    if (PC.VizMode == 9u)
    {
        return float4(max(IndirectIrradiance * Surf.AO, 0.0), 1.0);
    }

    const float3 FillL = normalize(float3(-SunL.x, 0.38, -SunL.z));
    const float3 FillRadiance = Frame.SkyColor.rgb * lerp(0.70, 0.12, GiCoverage);
    DirectLight += EvaluateDirectionalLight(N, V, FillL, FillRadiance, Surf.Albedo, Surf.Metallic, Surf.Roughness, F0);

    const float3 AmbientDiff = IndirectIrradiance * Surf.Albedo * (1.0 - Surf.Metallic) * Surf.AO;

    const float3 R = reflect(-V, N);
    const float ReflHemi = saturate(R.y * 0.5 + 0.5);
    float3 EnvReflect = lerp(Frame.GroundColor.rgb * 0.7, Frame.SkyColor.rgb * 1.45, ReflHemi);
    const float SunReflect = pow(saturate(dot(R, SunL)), lerp(72.0, 5.0, Surf.Roughness));
    EnvReflect += Frame.SunColorAmbient.rgb * SunReflect * (1.0 - Surf.Roughness) * 1.35;

    const float NdotV = saturate(dot(N, V));
    const float3 EnvFresnel = F0 + (max(float3(1.0 - Surf.Roughness, 1.0 - Surf.Roughness, 1.0 - Surf.Roughness), F0) - F0) * pow(1.0 - NdotV, 5.0);
    const float SpecAO = saturate(pow(NdotV + Surf.AO, exp2(-16.0 * Surf.Roughness - 1.0)) - 1.0 + Surf.AO);
    const float3 AmbientSpec = EnvReflect * EnvFresnel * (1.0 - Surf.Roughness * 0.52) * Frame.SunColorAmbient.a * SpecAO;

    float3 LinearColor = DirectLight + AmbientDiff + AmbientSpec + Surf.Emissive;

    // 6. 当物理大气关闭时保留回退距离雾化
    if ((Frame.SkyFlags & 1u) == 0u)
    {
        const float FogFactor = 1.0 - exp(-pow(max(ViewDist - 42.0, 0.0) * 0.0085, 2.0));
        const float3 FogColor = Frame.SkyColor.rgb * 0.58;
        LinearColor = lerp(LinearColor, FogColor, saturate(FogFactor * 0.65));
    }

    // 7. 可选 Two-Phase / CSM 级联调试叠色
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
