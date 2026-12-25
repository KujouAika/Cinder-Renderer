// =============================================================================
// BindlessPbr.hlsl - Stage 4 GPU-Driven 间接绘制 + Bindless PBR 着色器
//   - 兼容 VK_EXT_descriptor_buffer 与 descriptorIndexing UpdateAfterBind 两种后端模式
//   - 全局 Bindless 资源槽位:
//       Set 0, Binding 0: SamplerState gSamplers[]
//       Set 1, Binding 0: Texture2D<float4> gTextures[]
//   - 通过 SV_InstanceID (= FirstInstance = CompactIdx) 查表 VisibleInstanceIdBuffer
//     获得 OriginalInstanceId，再通过 BDA 拉取 FGpuInstanceData / FVertex / FGpuMaterialData
//   - 正交化 TBN 切线空间法线映射 + ORM (R=AO, G=Roughness, B=Metallic) + Cook-Torrance GGX + ACES
// =============================================================================

static const float PI = 3.14159265359;

// 结构体字节步长（与 C++ static_assert 严格一致）
static const uint64_t VERTEX_STRIDE_BYTES   = 48ULL;
static const uint64_t INSTANCE_STRIDE_BYTES = 176ULL;
static const uint64_t MATERIAL_STRIDE_BYTES = 64ULL;

// FGpuFrameData 字节偏移 (严格 656 字节)
static const uint64_t FRAME_VIEWPROJ_OFFSET = 128ULL;
static const uint64_t FRAME_CAMPOS_OFFSET   = 384ULL;
static const uint64_t FRAME_SUNDIR_OFFSET   = 400ULL;
static const uint64_t FRAME_SUNCOLOR_OFFSET = 416ULL;
static const uint64_t FRAME_SKYCOLOR_OFFSET = 432ULL;
static const uint64_t FRAME_GNDCOLOR_OFFSET = 448ULL;
static const uint64_t FRAME_SKYFLAGS_OFFSET = 648ULL;

// FGpuInstanceData 字节偏移 (严格 176 字节)
static const uint64_t INST_MODEL_OFFSET     = 0ULL;
static const uint64_t INST_NORMAL_OFFSET    = 64ULL;
static const uint64_t INST_SPHERE_OFFSET    = 128ULL;
static const uint64_t INST_TINT_OFFSET      = 144ULL;
static const uint64_t INST_META_OFFSET      = 160ULL; // x=MeshId, y=MaterialId, z=Flags, w=Padding

// FGpuMaterialData 字节偏移 (严格 64 字节)
static const uint64_t MAT_BASECOLOR_OFFSET  = 0ULL;
static const uint64_t MAT_EMISSIVE_OFFSET   = 16ULL;
static const uint64_t MAT_TEXIDS_OFFSET     = 32ULL;
static const uint64_t MAT_FACTORS_OFFSET    = 48ULL;

// 全局 Bindless 描述符数组 (与 FVulkanBindlessManager 严格一致)
[[vk::binding(0, 0)]] SamplerState gSamplers[];
[[vk::binding(0, 1)]] Texture2D<float4> gTextures[];

#include "SdfCommon.hlsli"
#include "ShadowCommon.hlsli"
#include "RadianceCacheCommon.hlsli"

struct FBindlessPbrPushConstants
{
    uint64_t VertexBufferAddr;
    uint64_t FrameDataAddr;
    uint64_t InstanceBufferAddr;
    uint64_t MaterialBufferAddr;
    uint64_t VisibleIdBufferAddr;
    uint PassPhase; // 1 = Phase 1, 2 = Phase 2 新显露补绘
    uint VizMode;   // 0 = Shaded, 1 = Phase 对比着色, 2 = HiZ
};

[[vk::push_constant]] FBindlessPbrPushConstants PC;

struct FVSOutput
{
    float4 ClipPos      : SV_POSITION;
    float3 WorldPos     : TEXCOORD0;
    float3 WorldNorm    : TEXCOORD1;
    float4 WorldTangent : TEXCOORD2; // xyz = 世界空间切线, w = 副切线手性
    float2 UV           : TEXCOORD3;
    nointerpolation uint InstanceIndex : TEXCOORD4;
    nointerpolation uint LodLevel      : TEXCOORD5;
};

// 从列主序 4x4 矩阵地址加载并执行 Matrix * Vector
float4 LoadMulMat4(uint64_t MatrixAddr, float4 Vec)
{
    float4 Col0 = vk::RawBufferLoad<float4>(MatrixAddr + 0ULL,  16);
    float4 Col1 = vk::RawBufferLoad<float4>(MatrixAddr + 16ULL, 16);
    float4 Col2 = vk::RawBufferLoad<float4>(MatrixAddr + 32ULL, 16);
    float4 Col3 = vk::RawBufferLoad<float4>(MatrixAddr + 48ULL, 16);
    return Col0 * Vec.x + Col1 * Vec.y + Col2 * Vec.z + Col3 * Vec.w;
}

float3 LoadMulMat3(uint64_t MatrixAddr, float3 Vec)
{
    float3 Col0 = vk::RawBufferLoad<float4>(MatrixAddr + 0ULL,  16).xyz;
    float3 Col1 = vk::RawBufferLoad<float4>(MatrixAddr + 16ULL, 16).xyz;
    float3 Col2 = vk::RawBufferLoad<float4>(MatrixAddr + 32ULL, 16).xyz;
    return Col0 * Vec.x + Col1 * Vec.y + Col2 * Vec.z;
}

// =============================================================================
// Vertex Shader: 通过 SV_InstanceID (= CompactIdx) 查表映射至原始实例，再 BDA 拉取顶点
// =============================================================================
FVSOutput VSMain(uint VertexID : SV_VertexID, uint InstanceID : SV_InstanceID)
{
    const uint PackedEntry = vk::RawBufferLoad<uint>(
        PC.VisibleIdBufferAddr + uint64_t(InstanceID) * 4ULL,
        4);
    const uint OriginalInstanceId = PackedEntry & 0x3FFFFFFFu;
    const uint LodLevel           = (PackedEntry >> 30u) & 0x3u;

    const uint64_t VertexAddr = PC.VertexBufferAddr + uint64_t(VertexID) * VERTEX_STRIDE_BYTES;
    const float4 PosU    = vk::RawBufferLoad<float4>(VertexAddr + 0ULL,  16);
    const float4 NormV   = vk::RawBufferLoad<float4>(VertexAddr + 16ULL, 16);
    const float4 Tangent = vk::RawBufferLoad<float4>(VertexAddr + 32ULL, 16);

    const uint64_t InstAddr = PC.InstanceBufferAddr + uint64_t(OriginalInstanceId) * INSTANCE_STRIDE_BYTES;

    const float4 WorldPos     = LoadMulMat4(InstAddr + INST_MODEL_OFFSET, float4(PosU.xyz, 1.0));
    const float3 WorldNormal  = normalize(LoadMulMat3(InstAddr + INST_NORMAL_OFFSET, NormV.xyz));
    const float3 WorldTangent = normalize(LoadMulMat3(InstAddr + INST_MODEL_OFFSET, Tangent.xyz));
    const float4 ClipPos      = LoadMulMat4(PC.FrameDataAddr + FRAME_VIEWPROJ_OFFSET, WorldPos);

    FVSOutput Out;
    Out.ClipPos = ClipPos;
    Out.WorldPos = WorldPos.xyz;
    Out.WorldNorm = WorldNormal;
    Out.WorldTangent = float4(WorldTangent, Tangent.w);
    Out.UV = float2(PosU.w, NormV.w);
    Out.InstanceIndex = OriginalInstanceId;
    Out.LodLevel = LodLevel;
    return Out;
}

// =============================================================================
// Cook-Torrance GGX PBR 辅助函数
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
// Pixel Shader: BDA 拉取实例与材质 ID -> Bindless 采样 Albedo/Normal/ORM -> 线性 HDR 输出
// =============================================================================
float4 PSMain(FVSOutput Input) : SV_TARGET
{
    // GPU-Driven Multi-LOD 调试可视化 (--viz lod 或按 7 键)
    if (PC.VizMode == 6u)
    {
        const float3 GeoN = normalize(Input.WorldNorm);
        const float4 SunDirIntensity = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_SUNDIR_OFFSET, 16);
        const float3 SunL = normalize(SunDirIntensity.xyz);
        return float4(EvaluateLodVizColor(Input.LodLevel, GeoN, SunL), 1.0);
    }

    const uint64_t InstAddr = PC.InstanceBufferAddr + uint64_t(Input.InstanceIndex) * INSTANCE_STRIDE_BYTES;
    const float4 ColorTint  = vk::RawBufferLoad<float4>(InstAddr + INST_TINT_OFFSET, 16);
    const uint4 InstMeta    = vk::RawBufferLoad<uint4>(InstAddr + INST_META_OFFSET, 16);
    const uint MaterialId   = InstMeta.y; // x=MeshId, y=MaterialId, z=Flags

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

    // 1. Bindless 采样 Albedo / Normal / ORM 纹理
    const uint AlbedoTexId = TexAndSamplerIds.x;
    const uint NormalTexId = TexAndSamplerIds.y;
    const uint OrmTexId    = TexAndSamplerIds.z;
    const uint SamplerId   = TexAndSamplerIds.w;

    const float2 SampleUV = Input.UV * EmissiveAndUvScale.w * max(ColorTint.a, 0.001);

    SamplerState BindlessSampler = gSamplers[NonUniformResourceIndex(SamplerId)];
    const float4 AlbedoSample = gTextures[NonUniformResourceIndex(AlbedoTexId)].Sample(BindlessSampler, SampleUV);
    const float3 NormalSample = gTextures[NonUniformResourceIndex(NormalTexId)].Sample(BindlessSampler, SampleUV).xyz;
    const float3 OrmSample    = gTextures[NonUniformResourceIndex(OrmTexId)].Sample(BindlessSampler, SampleUV).rgb;

    // 2. 重建正交 TBN 基底并解码切线空间法线
    const float3 GeoN = normalize(Input.WorldNorm);
    float3 T = Input.WorldTangent.xyz - dot(Input.WorldTangent.xyz, GeoN) * GeoN;
    const float TLen = length(T);
    T = (TLen > 1e-5) ? (T / TLen) : normalize(abs(GeoN.y) < 0.99 ? cross(float3(0.0, 1.0, 0.0), GeoN) : cross(float3(1.0, 0.0, 0.0), GeoN));
    const float3 B = cross(GeoN, T) * Input.WorldTangent.w;

    float3 NormalTS = NormalSample * 2.0 - 1.0;
    NormalTS.xy *= MatFactors.z; // NormalStrength
    NormalTS = normalize(NormalTS);
    const float3 N = normalize(T * NormalTS.x + B * NormalTS.y + GeoN * NormalTS.z);

    // 3. 合成物理材质参数
    const float3 Albedo = AlbedoSample.rgb * BaseColorFactor.rgb * ColorTint.rgb;
    const float AO = saturate(OrmSample.r);
    const float Roughness = clamp(OrmSample.g * MatFactors.y, 0.06, 1.0);
    const float Metallic = saturate(OrmSample.b * MatFactors.x);
    const float3 Emissive = EmissiveAndUvScale.xyz;

    const float3 ViewVec = CamPosTime.xyz - Input.WorldPos;
    const float ViewDist = length(ViewVec);
    const float3 V = ViewVec / max(ViewDist, 1e-4);

    const float3 F0 = lerp(float3(0.04, 0.04, 0.04), Albedo, Metallic);

    // 4. 直接光（主太阳光 * CSM / SDF / Hybrid 软阴影）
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

    // 调试可视化: --viz shadows (纯灰度阴影可见度因子 [0..1])
    if (PC.VizMode == 10u)
    {
        return float4(ShadowFactor, ShadowFactor, ShadowFactor, 1.0);
    }

    float3 DirectLight = EvaluateDirectionalLight(N, V, SunL, SunRadiance, Albedo, Metallic, Roughness, F0) * ShadowFactor;

    // 5. Stage 16 Lumen 风格 3D Radiance Cache (L1 SH 间接漫反射 + 真多弹射 Color Bleeding)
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

    // 调试可视化: --viz gi (纯间接漫反射辐照度 * AO，无 Bloom，直显 Color Bleeding)
    if (PC.VizMode == 9u)
    {
        return float4(max(IndirectIrradiance * AO, 0.0), 1.0);
    }

    // 启用 Radiance Cache GI 时衰减静态冷色补光，避免人工补光冲淡真实间接弹射色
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

    // 6. 当物理大气关闭时保留回退距离雾化；开启物理大气时由 CSSkyAerialComposite 统一合成空气透视
    const uint SkyFlags = vk::RawBufferLoad<uint>(PC.FrameDataAddr + FRAME_SKYFLAGS_OFFSET, 4);
    if ((SkyFlags & 1u) == 0u)
    {
        const float FogFactor = 1.0 - exp(-pow(max(ViewDist - 42.0, 0.0) * 0.0085, 2.0));
        const float3 FogColor = SkyColor.rgb * 0.58;
        LinearColor = lerp(LinearColor, FogColor, saturate(FogFactor * 0.65));
    }

    // 7. 可选 Two-Phase / CSM 级联调试叠色（保持线性 HDR 空间，由后处理统一 ToneMapping）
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
