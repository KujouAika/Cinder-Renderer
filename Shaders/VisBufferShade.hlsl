// =============================================================================
// VisBufferShade.hlsl - Stage 9 (Phase X-B) 全屏延迟材质重建与精确解析重心梯度着色器
//   - 全屏单三角形绘制 (SV_VertexID = 0..2)，严格保证每屏幕像素仅执行 1 次 PBR 求值（零 Overdraw 着色）
//   - 统一支持 Indirect (bit 31 = 0, MegaIndexBuffer) 与 Mesh Shader (bit 31 = 1, MeshletTriangle/VertexBuffer)
//   - 采用像素中心对齐齐次裁剪空间解析重心坐标 + 解析链式法则屏幕空间偏导 (dLambda/dx, dLambda/dy)
//     驱动各向异性 Bindless SampleGrad 纹理采样，同时对跨近平面大三角形 (w <= 0) 与远距微三角形完全无奇点
//   - 支持全部可视化模式: 0=Shaded, 1=Phase, 3=Meshlets, 4=VisBuffer (逐三角形 ID 彩色调试)
// =============================================================================

static const float PI = 3.14159265359;

// 结构体字节步长（与 C++ static_assert 严格一致）
static const uint     MAX_LOD_LEVELS         = 4u;
static const uint64_t VERTEX_STRIDE_BYTES    = 48ULL;
static const uint64_t INSTANCE_STRIDE_BYTES  = 176ULL;
static const uint64_t MATERIAL_STRIDE_BYTES  = 64ULL;
static const uint64_t MESH_INFO_STRIDE_BYTES = 64ULL;
static const uint64_t MESHLET_STRIDE_BYTES   = 64ULL;

// FGpuFrameData 字节偏移 (严格 672 字节)
static const uint64_t FRAME_VIEWPROJ_OFFSET = 128ULL;
static const uint64_t FRAME_CAMPOS_OFFSET   = 384ULL;
static const uint64_t FRAME_SUNDIR_OFFSET   = 400ULL;
static const uint64_t FRAME_SUNCOLOR_OFFSET = 416ULL;
static const uint64_t FRAME_SKYCOLOR_OFFSET = 432ULL;
static const uint64_t FRAME_GNDCOLOR_OFFSET = 448ULL;
static const uint64_t FRAME_META0_OFFSET    = 576ULL; // uint4(InstanceCount, CullFlags, VizMode, FrameIndex)
static const uint64_t FRAME_SKYFLAGS_OFFSET = 648ULL;

// FGpuInstanceData 字节偏移 (严格 176 字节)
static const uint64_t INST_MODEL_OFFSET     = 0ULL;
static const uint64_t INST_NORMAL_OFFSET    = 64ULL;
static const uint64_t INST_TINT_OFFSET      = 144ULL;
static const uint64_t INST_META_OFFSET      = 160ULL; // x=MeshId, y=MaterialId, z=Flags, w=Padding

// FGpuMaterialData 字节偏移 (严格 64 字节)
static const uint64_t MAT_BASECOLOR_OFFSET  = 0ULL;
static const uint64_t MAT_EMISSIVE_OFFSET   = 16ULL;
static const uint64_t MAT_TEXIDS_OFFSET     = 32ULL;
static const uint64_t MAT_FACTORS_OFFSET    = 48ULL;

// FGpuMeshlet 字节偏移 (严格 64 字节)
static const uint64_t MESHLET_META_OFFSET   = 48ULL; // x=VertexOffset, y=TriangleOffset, z=VertexCount, w=TriangleCount

// 全局 Bindless 描述符数组（Set 1 别名同时支持 float4 PBR 纹理与 R32G32_UINT VisBuffer 纹理）
[[vk::binding(0, 0)]] SamplerState gSamplers[];
[[vk::binding(0, 1)]] Texture2D<float4> gTextures[];
[[vk::binding(0, 1)]] Texture2D<uint2> gUintTextures[];

#include "SdfCommon.hlsli"
#include "ShadowCommon.hlsli"
#include "RadianceCacheCommon.hlsli"

struct FVisBufferShadePushConstants
{
    uint64_t VertexBufferAddr;
    uint64_t IndexBufferAddr;
    uint64_t FrameDataAddr;
    uint64_t InstanceBufferAddr;
    uint64_t MaterialBufferAddr;
    uint64_t MeshInfoBufferAddr;
    uint64_t MeshletBufferAddr;
    uint64_t MeshletVertexBufferAddr;
    uint64_t MeshletTriangleBufferAddr;
    uint VisBufferTexBindlessId;
    uint VizMode;
    uint ScreenWidth;
    uint ScreenHeight;
};

[[vk::push_constant]] FVisBufferShadePushConstants PC;

struct FVSOutput
{
    float4 Position : SV_POSITION;
};

FVSOutput VSMain(uint VertexID : SV_VertexID)
{
    FVSOutput Out;
    const float2 UV = float2((VertexID << 1u) & 2u, VertexID & 2u);
    Out.Position = float4(UV * 2.0 - 1.0, 0.0, 1.0);
    return Out;
}

struct FMat4Cols
{
    float4 C0;
    float4 C1;
    float4 C2;
    float4 C3;
};

FMat4Cols LoadMat4Cols(uint64_t MatrixAddr)
{
    FMat4Cols M;
    M.C0 = vk::RawBufferLoad<float4>(MatrixAddr + 0ULL,  16);
    M.C1 = vk::RawBufferLoad<float4>(MatrixAddr + 16ULL, 16);
    M.C2 = vk::RawBufferLoad<float4>(MatrixAddr + 32ULL, 16);
    M.C3 = vk::RawBufferLoad<float4>(MatrixAddr + 48ULL, 16);
    return M;
}

float4 MulMat4(FMat4Cols M, float4 Vec)
{
    return M.C0 * Vec.x + M.C1 * Vec.y + M.C2 * Vec.z + M.C3 * Vec.w;
}

float3 MulMat3(float3 C0, float3 C1, float3 C2, float3 Vec)
{
    return C0 * Vec.x + C1 * Vec.y + C2 * Vec.z;
}

// =============================================================================
// Cook-Torrance GGX PBR 辅助函数（与 BindlessPbr.hlsl / MeshletPbr.hlsl 严格一致）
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

float3 HashVividColor(uint KeyA, uint KeyB, float SaturationMix)
{
    uint Hash = (KeyA + 1u) * 747796405u + (KeyB + 1u) * 1664525u + 2891336453u;
    Hash = ((Hash >> ((Hash >> 28u) + 4u)) ^ Hash) * 277803737u;
    Hash = (Hash >> 22u) ^ Hash;

    float3 BaseHue = float3(
        float(Hash & 0xFFu) / 255.0,
        float((Hash >> 8u) & 0xFFu) / 255.0,
        float((Hash >> 16u) & 0xFFu) / 255.0);
    float MaxComp = max(max(BaseHue.r, BaseHue.g), BaseHue.b);
    float MinComp = min(min(BaseHue.r, BaseHue.g), BaseHue.b);
    float3 Vivid = (MaxComp - MinComp > 0.05) ? ((BaseHue - MinComp) / (MaxComp - MinComp)) : float3(0.95, 0.55, 0.25);
    return lerp(float3(0.22, 0.22, 0.22), Vivid, SaturationMix);
}

struct FVisBufferShadeOutput
{
    float4 DirectSpec    : SV_TARGET0; // 直接光 + 高光 + 自发光 (以及调试视图直通色)
    float4 RawIndirect   : SV_TARGET1; // 解调间接漫反射辐照度 * 1-spp 随机 SDF AO (a = StochasticSdfAo)
    float4 NormalDepth   : SV_TARGET2; // xyz = 几何世界法线 GeoN, w = 线性相机平面深度 ViewZ (天空 = 0.0)
    float4 DiffuseAlbedo : SV_TARGET3; // rgb = 漫反射反照率 * (1-M) * MaterialAO, a = 1.0 (天空/直通 = 0.0)
};

FVisBufferShadeOutput MakeBypassOutput(float4 InColor, float3 InGeoN, float InViewZ)
{
    FVisBufferShadeOutput Out;
    Out.DirectSpec    = InColor;
    Out.RawIndirect   = float4(0.0, 0.0, 0.0, 0.0);
    Out.NormalDepth   = float4(InGeoN, InViewZ);
    Out.DiffuseAlbedo = float4(0.0, 0.0, 0.0, 0.0);
    return Out;
}

// =============================================================================
// Stage 17: 真实 1-spp 时空旋转随机半球 SDF 短距射线 AO (4 步, 最远 3.2m) + 探针采样抖动
//   - 使用 IGN + 黄金比例/塑胶常数帧旋转，产生真实蒙特卡洛接触阴影与 GI 采样方差
//   - 交由 FSpatioTemporalDenoiser (Temporal + 3-Level À-Trous) 重建细腻平滑的接触 AO 与 GI
// =============================================================================
float EvaluateStochasticSdfAo1Spp(
    uint64_t InSdfDataAddr,
    float3 InWorldPos,
    float3 InGeoN,
    float2 InPixelPos,
    uint InFrameIdx,
    out float3 OutProbeJitter,
    out float3 OutDirJitter)
{
    const float FrameF = float(InFrameIdx & 255u);
    const float Ign0 = frac(52.9829189 * frac(0.06711056 * InPixelPos.x + 0.00583715 * InPixelPos.y));
    const float Ign1 = frac(52.9829189 * frac(0.06711056 * (InPixelPos.x + 17.0) + 0.00583715 * (InPixelPos.y + 31.0)));
    const float Ign2 = frac(52.9829189 * frac(0.06711056 * (InPixelPos.x + 43.0) + 0.00583715 * (InPixelPos.y + 11.0)));

    const float R1 = frac(Ign0 + FrameF * 0.61803398875);
    const float R2 = frac(Ign1 + FrameF * 0.75487766625);
    const float R3 = frac(Ign2 + FrameF * 0.56984029099);

    const float3 UpRef = (abs(InGeoN.y) < 0.99) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    const float3 Tangent = normalize(cross(UpRef, InGeoN));
    const float3 Bitangent = cross(InGeoN, Tangent);

    // RadianceCache 探针采样位置 ±0.28 * Spacing (Spacing = 3.0m) 轻度切向随机抖动
    const float ProbeSpacing = 3.0;
    OutProbeJitter = (Tangent * (R1 * 2.0 - 1.0) + Bitangent * (R2 * 2.0 - 1.0)) * (0.28 * ProbeSpacing)
                   + InGeoN * ((R3 - 0.5) * 0.14 * ProbeSpacing);

    // 对称方位角余弦方向微扰（期望无偏，赋予平坦地面与墙面真实的 1-spp 方向辐射方差）
    const float Phi = 2.0 * PI * R1;
    const float CosPhi = cos(Phi);
    const float SinPhi = sin(Phi);
    OutDirJitter = (Tangent * CosPhi + Bitangent * SinPhi) * 0.34;

    if (InSdfDataAddr == 0ULL)
    {
        return 1.0;
    }

    // 余弦加权半球短距 SDF 射线 (仰角保持 >= 16° 避免 0.5m 体素平地自相交，最大追踪距离 3.2m)
    const float CosTheta = sqrt(max(1.0 - R2 * 0.92, 0.08));
    const float SinTheta = sqrt(max(1.0 - CosTheta * CosTheta, 0.0));
    const float3 RayDir = normalize(
        Tangent * (CosPhi * SinTheta) +
        Bitangent * (SinPhi * SinTheta) +
        InGeoN * CosTheta);

    const float3 RayOrigin = InWorldPos + InGeoN * 0.36;
    const float MaxDist = 3.2;

    float T = 0.22 + 0.16 * R3;
    float MinVis = 1.0;

    [unroll]
    for (uint Step = 0u; Step < 4u; ++Step)
    {
        const float3 SampleP = RayOrigin + RayDir * T;
        uint ClipIdx = SDF_CLIPMAP_COUNT;
        const float Dist = SampleGlobalSdf(InSdfDataAddr, SampleP, ClipIdx);

        if (Dist < 0.08)
        {
            // 命中邻近墙体/柱基/拐角：真实 1-spp 接触阴影蒙特卡洛估计
            const float HitFade = saturate(T / MaxDist);
            return lerp(0.10, 0.68, HitFade * HitFade);
        }

        // 仅当距表面明显小于自由平地预期距离时施加柔和近场遮蔽，平地零虚假变暗
        const float ExpectedFlatDist = 0.36 + T * CosTheta;
        if (Dist < ExpectedFlatDist * 0.72)
        {
            const float ConeRef = max(0.36 * T + 0.14, 0.20);
            const float ConeRatio = saturate(Dist / ConeRef);
            MinVis = min(MinVis, lerp(0.28, 1.0, ConeRatio));
        }

        T += clamp(Dist * 0.88, 0.38, 1.15);
        if (T >= MaxDist)
        {
            break;
        }
    }

    return saturate(MinVis);
}

// =============================================================================
// Pixel Shader: 读取 64-Bit VisBuffer -> 重建三角形 -> 解析重心与导数 -> 4-MRT SVGF 解调输出
// =============================================================================
FVisBufferShadeOutput PSMain(FVSOutput Input)
{
    const int2 PixelCoord = int2(Input.Position.xy);
    const uint2 VisSample = gUintTextures[NonUniformResourceIndex(PC.VisBufferTexBindlessId)].Load(int3(PixelCoord, 0));

    // 1. 天空/远平面背景（NormalDepth.w = 0.0 标识天空，开启物理大气时 DirectSpec 输出 0 等待 SkyAtmosphere 合成）
    const uint SkyFlags = vk::RawBufferLoad<uint>(PC.FrameDataAddr + FRAME_SKYFLAGS_OFFSET, 4);
    if (VisSample.x == 0u)
    {
        const float4 SkyFallback = ((SkyFlags & 1u) != 0u)
            ? float4(0.0, 0.0, 0.0, 1.0)
            : float4(0.08, 0.14, 0.26, 1.0);
        return MakeBypassOutput(SkyFallback, float3(0.0, 0.0, 0.0), 0.0);
    }

    // 2. 解包 Phase 位、LodLevel (bits 29..30)、bIsSwRaster (bit 28)、InstanceId (bits 0..27) 与三角形引用
    const bool bIsPhase2   = (VisSample.x & 0x80000000u) != 0u;
    const uint LodLevel    = (VisSample.x >> 29u) & 0x3u;
    const bool bIsSwRaster = (VisSample.x & 0x10000000u) != 0u;
    const uint InstanceId  = (VisSample.x & 0x0FFFFFFFu) - 1u;
    const bool bIsMeshlet  = (VisSample.y & 0x80000000u) != 0u;

    const uint64_t InstAddr = PC.InstanceBufferAddr + uint64_t(InstanceId) * INSTANCE_STRIDE_BYTES;
    const uint4 InstMeta    = vk::RawBufferLoad<uint4>(InstAddr + INST_META_OFFSET, 16);
    const uint BaseMeshId   = InstMeta.x;
    const uint MaterialId   = InstMeta.y;
    const uint LodMeshId    = BaseMeshId * MAX_LOD_LEVELS + LodLevel;

    uint VIdx0 = 0u;
    uint VIdx1 = 0u;
    uint VIdx2 = 0u;
    uint MeshletId   = 0u;
    uint LocalTriIdx = 0u;
    uint PrimId      = 0u;

    if (bIsMeshlet)
    {
        MeshletId   = (VisSample.y >> 8u) & 0x7FFFFFu;
        LocalTriIdx = VisSample.y & 0xFFu;

        const uint64_t MeshletAddr = PC.MeshletBufferAddr + uint64_t(MeshletId) * MESHLET_STRIDE_BYTES;
        const uint4 MeshletMeta = vk::RawBufferLoad<uint4>(MeshletAddr + MESHLET_META_OFFSET, 16);
        const uint VertexOffset   = MeshletMeta.x;
        const uint TriangleOffset = MeshletMeta.y;

        const uint PackedTri = vk::RawBufferLoad<uint>(
            PC.MeshletTriangleBufferAddr + uint64_t(TriangleOffset + LocalTriIdx) * 4ULL,
            4);
        const uint Local0 = PackedTri & 0xFFu;
        const uint Local1 = (PackedTri >> 8u) & 0xFFu;
        const uint Local2 = (PackedTri >> 16u) & 0xFFu;

        VIdx0 = vk::RawBufferLoad<uint>(PC.MeshletVertexBufferAddr + uint64_t(VertexOffset + Local0) * 4ULL, 4);
        VIdx1 = vk::RawBufferLoad<uint>(PC.MeshletVertexBufferAddr + uint64_t(VertexOffset + Local1) * 4ULL, 4);
        VIdx2 = vk::RawBufferLoad<uint>(PC.MeshletVertexBufferAddr + uint64_t(VertexOffset + Local2) * 4ULL, 4);
    }
    else
    {
        PrimId = VisSample.y & 0x7FFFFFFFu;

        const uint64_t MeshInfoAddr = PC.MeshInfoBufferAddr + uint64_t(LodMeshId) * MESH_INFO_STRIDE_BYTES;
        const uint4 MeshHeader = vk::RawBufferLoad<uint4>(MeshInfoAddr + 0ULL, 16);
        const uint FirstIndex  = MeshHeader.y;
        const int VertexOffset = asint(MeshHeader.z);

        const uint BaseIndex = FirstIndex + PrimId * 3u;
        const uint RawIdx0 = vk::RawBufferLoad<uint>(PC.IndexBufferAddr + uint64_t(BaseIndex + 0u) * 4ULL, 4);
        const uint RawIdx1 = vk::RawBufferLoad<uint>(PC.IndexBufferAddr + uint64_t(BaseIndex + 1u) * 4ULL, 4);
        const uint RawIdx2 = vk::RawBufferLoad<uint>(PC.IndexBufferAddr + uint64_t(BaseIndex + 2u) * 4ULL, 4);

        VIdx0 = uint(int(RawIdx0) + VertexOffset);
        VIdx1 = uint(int(RawIdx1) + VertexOffset);
        VIdx2 = uint(int(RawIdx2) + VertexOffset);
    }

    // 3. 通过 BDA 加载三角形全部 3 个顶点及变换矩阵
    const uint64_t VAddr0 = PC.VertexBufferAddr + uint64_t(VIdx0) * VERTEX_STRIDE_BYTES;
    const uint64_t VAddr1 = PC.VertexBufferAddr + uint64_t(VIdx1) * VERTEX_STRIDE_BYTES;
    const uint64_t VAddr2 = PC.VertexBufferAddr + uint64_t(VIdx2) * VERTEX_STRIDE_BYTES;

    const float4 PosU0    = vk::RawBufferLoad<float4>(VAddr0 + 0ULL,  16);
    const float4 NormV0   = vk::RawBufferLoad<float4>(VAddr0 + 16ULL, 16);
    const float4 Tangent0 = vk::RawBufferLoad<float4>(VAddr0 + 32ULL, 16);

    const float4 PosU1    = vk::RawBufferLoad<float4>(VAddr1 + 0ULL,  16);
    const float4 NormV1   = vk::RawBufferLoad<float4>(VAddr1 + 16ULL, 16);
    const float4 Tangent1 = vk::RawBufferLoad<float4>(VAddr1 + 32ULL, 16);

    const float4 PosU2    = vk::RawBufferLoad<float4>(VAddr2 + 0ULL,  16);
    const float4 NormV2   = vk::RawBufferLoad<float4>(VAddr2 + 16ULL, 16);
    const float4 Tangent2 = vk::RawBufferLoad<float4>(VAddr2 + 32ULL, 16);

    const FMat4Cols ModelMat    = LoadMat4Cols(InstAddr + INST_MODEL_OFFSET);
    const FMat4Cols ViewProjMat = LoadMat4Cols(PC.FrameDataAddr + FRAME_VIEWPROJ_OFFSET);
    const float3 NormCol0 = vk::RawBufferLoad<float4>(InstAddr + INST_NORMAL_OFFSET + 0ULL,  16).xyz;
    const float3 NormCol1 = vk::RawBufferLoad<float4>(InstAddr + INST_NORMAL_OFFSET + 16ULL, 16).xyz;
    const float3 NormCol2 = vk::RawBufferLoad<float4>(InstAddr + INST_NORMAL_OFFSET + 32ULL, 16).xyz;

    const float4 WorldPos0 = MulMat4(ModelMat, float4(PosU0.xyz, 1.0));
    const float4 WorldPos1 = MulMat4(ModelMat, float4(PosU1.xyz, 1.0));
    const float4 WorldPos2 = MulMat4(ModelMat, float4(PosU2.xyz, 1.0));

    const float4 C0 = MulMat4(ViewProjMat, WorldPos0);
    const float4 C1 = MulMat4(ViewProjMat, WorldPos1);
    const float4 C2 = MulMat4(ViewProjMat, WorldPos2);

    // 4. 精确解析透视校正重心坐标 (Lambda) 与屏幕空间偏导数 (dLambda/dx, dLambda/dy)
    //    像素中心对齐齐次坐标 (E_i = C_i.xy - pNDC * C_i.w)：
    //      - 消除远距离微小三角形的大数相减精度损失
    //      - 全程无 1/C.w 奇点，对跨越相机近平面的超大三角形 (如 180m 地面) 依然 100% 精确
    const float2 InvScreen = float2(1.0 / float(max(PC.ScreenWidth, 1u)), 1.0 / float(max(PC.ScreenHeight, 1u)));
    const float2 pNDC = Input.Position.xy * InvScreen * 2.0 - 1.0;

    const float2 E0 = C0.xy - pNDC * C0.w;
    const float2 E1 = C1.xy - pNDC * C1.w;
    const float2 E2 = C2.xy - pNDC * C2.w;

    const float3 u = float3(
        E1.x * E2.y - E1.y * E2.x,
        E2.x * E0.y - E2.y * E0.x,
        E0.x * E1.y - E0.y * E1.x);

    const float3 du_dNdcX = float3(
        E1.y * C2.w - C1.w * E2.y,
        E2.y * C0.w - C2.w * E0.y,
        E0.y * C1.w - C0.w * E1.y);

    const float3 du_dNdcY = float3(
        C1.w * E2.x - E1.x * C2.w,
        C2.w * E0.x - E2.x * C0.w,
        C0.w * E1.x - E0.x * C1.w);

    const float SumU = u.x + u.y + u.z;
    const float InvSumU = (abs(SumU) > 1e-20) ? (1.0 / SumU) : 0.0;
    const float3 Lambda = u * InvSumU;

    const float3 du_dx = du_dNdcX * (2.0 * InvScreen.x);
    const float3 du_dy = du_dNdcY * (2.0 * InvScreen.y);

    const float3 dLambda_dx = (du_dx - Lambda * (du_dx.x + du_dx.y + du_dx.z)) * InvSumU;
    const float3 dLambda_dy = (du_dy - Lambda * (du_dy.x + du_dy.y + du_dy.z)) * InvSumU;

    // 5. 逐顶点归一化后再重心插值（与光栅化管线 VSMain -> 插值器严格一致）
    const float3 WorldNorm0 = normalize(MulMat3(NormCol0, NormCol1, NormCol2, NormV0.xyz));
    const float3 WorldNorm1 = normalize(MulMat3(NormCol0, NormCol1, NormCol2, NormV1.xyz));
    const float3 WorldNorm2 = normalize(MulMat3(NormCol0, NormCol1, NormCol2, NormV2.xyz));

    const float3 InterpWorldNorm = WorldNorm0 * Lambda.x + WorldNorm1 * Lambda.y + WorldNorm2 * Lambda.z;
    // 线性相机平面深度 ViewZ = -ViewPos.z = Clip.w（透视校正重心线性插值严格精确）
    const float ViewZ = max(C0.w * Lambda.x + C1.w * Lambda.y + C2.w * Lambda.z, 0.001);

    // 5a. Meshlet 聚类可视化 (--viz meshlets)
    if (PC.VizMode == 3u)
    {
        const uint ClusterKey = bIsMeshlet ? MeshletId : InstanceId;
        const float3 ClusterColor = HashVividColor(ClusterKey, InstanceId, 0.80);

        const float3 GeoN = normalize(InterpWorldNorm);
        const float4 SunDirIntensity = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_SUNDIR_OFFSET, 16);
        const float3 SunL = normalize(SunDirIntensity.xyz);
        const float NdotL = saturate(dot(GeoN, SunL));
        const float Hemi = GeoN.y * 0.5 + 0.5;
        const float Shade = 0.30 + 0.20 * Hemi + 0.70 * NdotL;

        return MakeBypassOutput(float4(ClusterColor * Shade * 1.35, 1.0), GeoN, ViewZ);
    }

    // 5b. 64-Bit Visibility Buffer 逐三角形 ID 可视化 (--viz visbuffer 或按 5 键)
    if (PC.VizMode == 4u)
    {
        const uint TriKey = bIsMeshlet ? ((MeshletId << 8u) | LocalTriIdx) : PrimId;
        const float3 TriColor = HashVividColor(TriKey, InstanceId * 37u + LodMeshId, 0.86);

        const float3 GeoN = normalize(InterpWorldNorm);
        const float4 SunDirIntensity = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_SUNDIR_OFFSET, 16);
        const float3 SunL = normalize(SunDirIntensity.xyz);
        const float NdotL = saturate(dot(GeoN, SunL));
        const float Hemi = GeoN.y * 0.5 + 0.5;
        const float Shade = 0.28 + 0.22 * Hemi + 0.72 * NdotL;

        return MakeBypassOutput(float4(TriColor * Shade * 1.35, 1.0), GeoN, ViewZ);
    }

    // 5c. GPU-Driven Multi-LOD 分级可视化 (--viz lod 或按 7 键)
    if (PC.VizMode == 6u)
    {
        const float3 GeoN = normalize(InterpWorldNorm);
        const float4 SunDirIntensity = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_SUNDIR_OFFSET, 16);
        const float3 SunL = normalize(SunDirIntensity.xyz);
        return MakeBypassOutput(float4(EvaluateLodVizColor(LodLevel, GeoN, SunL), 1.0), GeoN, ViewZ);
    }

    // 5d. HW/SW 混合光栅化路由可视化 (--viz hybrid 或按 8 键)
    //     亮青色 (Cyan) = 硬件 Mesh Shader 光栅化, 鲜洋红色 (Magenta) = 64-Bit 原子计算软件光栅化
    if (PC.VizMode == 7u)
    {
        const float3 GeoN = normalize(InterpWorldNorm);
        const float4 SunDirIntensity = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_SUNDIR_OFFSET, 16);
        const float3 SunL = normalize(SunDirIntensity.xyz);
        const float NdotL = saturate(dot(GeoN, SunL));
        const float Hemi = GeoN.y * 0.5 + 0.5;
        const float Shade = 0.28 + 0.22 * Hemi + 0.72 * NdotL;
        const float3 RasterColor = bIsSwRaster
            ? float3(0.98, 0.14, 0.78)
            : float3(0.08, 0.86, 0.96);
        return MakeBypassOutput(float4(RasterColor * Shade * 1.25, 1.0), GeoN, ViewZ);
    }

    // 6. 重建世界坐标、切线与 UV，并解析求得屏幕空间 UV 梯度 (dUV_dx, dUV_dy)
    const float3 InterpWorldPos = WorldPos0.xyz * Lambda.x + WorldPos1.xyz * Lambda.y + WorldPos2.xyz * Lambda.z;

    const float3 WorldTan0 = normalize(MulMat3(ModelMat.C0.xyz, ModelMat.C1.xyz, ModelMat.C2.xyz, Tangent0.xyz));
    const float3 WorldTan1 = normalize(MulMat3(ModelMat.C0.xyz, ModelMat.C1.xyz, ModelMat.C2.xyz, Tangent1.xyz));
    const float3 WorldTan2 = normalize(MulMat3(ModelMat.C0.xyz, ModelMat.C1.xyz, ModelMat.C2.xyz, Tangent2.xyz));
    const float3 InterpWorldTan = WorldTan0 * Lambda.x + WorldTan1 * Lambda.y + WorldTan2 * Lambda.z;
    const float  InterpTanSign  = Tangent0.w * Lambda.x + Tangent1.w * Lambda.y + Tangent2.w * Lambda.z;

    const float2 UV0 = float2(PosU0.w, NormV0.w);
    const float2 UV1 = float2(PosU1.w, NormV1.w);
    const float2 UV2 = float2(PosU2.w, NormV2.w);

    const float2 InterpUV = UV0 * Lambda.x + UV1 * Lambda.y + UV2 * Lambda.z;
    const float2 dUV_dx   = UV0 * dLambda_dx.x + UV1 * dLambda_dx.y + UV2 * dLambda_dx.z;
    const float2 dUV_dy   = UV0 * dLambda_dy.x + UV1 * dLambda_dy.y + UV2 * dLambda_dy.z;

    // 7. 加载材质与帧光照参数，使用解析梯度 SampleGrad 采样 Bindless Albedo / Normal / ORM
    const float4 ColorTint = vk::RawBufferLoad<float4>(InstAddr + INST_TINT_OFFSET, 16);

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

    const float UvScaleFactor = EmissiveAndUvScale.w * max(ColorTint.a, 0.001);
    const float2 SampleUV     = InterpUV * UvScaleFactor;
    const float2 dSampleUV_dx = dUV_dx * UvScaleFactor;
    const float2 dSampleUV_dy = dUV_dy * UvScaleFactor;

    SamplerState BindlessSampler = gSamplers[NonUniformResourceIndex(SamplerId)];
    const float4 AlbedoSample = gTextures[NonUniformResourceIndex(AlbedoTexId)].SampleGrad(BindlessSampler, SampleUV, dSampleUV_dx, dSampleUV_dy);
    const float3 NormalSample = gTextures[NonUniformResourceIndex(NormalTexId)].SampleGrad(BindlessSampler, SampleUV, dSampleUV_dx, dSampleUV_dy).xyz;
    const float3 OrmSample    = gTextures[NonUniformResourceIndex(OrmTexId)].SampleGrad(BindlessSampler, SampleUV, dSampleUV_dx, dSampleUV_dy).rgb;

    // 8. 重建正交 TBN 基底并解码切线空间法线
    const float3 GeoN = normalize(InterpWorldNorm);
    float3 T = InterpWorldTan - dot(InterpWorldTan, GeoN) * GeoN;
    const float TLen = length(T);
    T = (TLen > 1e-5) ? (T / TLen) : normalize(abs(GeoN.y) < 0.99 ? cross(float3(0.0, 1.0, 0.0), GeoN) : cross(float3(1.0, 0.0, 0.0), GeoN));
    const float3 B = cross(GeoN, T) * InterpTanSign;

    float3 NormalTS = NormalSample * 2.0 - 1.0;
    NormalTS.xy *= MatFactors.z;
    NormalTS = normalize(NormalTS);
    const float3 N = normalize(T * NormalTS.x + B * NormalTS.y + GeoN * NormalTS.z);

    // 9. Cook-Torrance GGX PBR + 大气雾化 + ACES（与 BindlessPbr.hlsl 完全一致）
    const float3 Albedo = AlbedoSample.rgb * BaseColorFactor.rgb * ColorTint.rgb;
    const float AO = saturate(OrmSample.r);
    const float Roughness = clamp(OrmSample.g * MatFactors.y, 0.06, 1.0);
    const float Metallic = saturate(OrmSample.b * MatFactors.x);
    const float3 Emissive = EmissiveAndUvScale.xyz;

    const float3 ViewVec = CamPosTime.xyz - InterpWorldPos;
    const float ViewDist = length(ViewVec);
    const float3 V = ViewVec / max(ViewDist, 1e-4);

    const float3 F0 = lerp(float3(0.04, 0.04, 0.04), Albedo, Metallic);

    const float3 SunL = normalize(SunDirIntensity.xyz);
    const float3 SunRadiance = SunColorAmbient.rgb * SunDirIntensity.w;
    uint CascadeIdx = 3u;
    const float ShadowFactor = EvaluateShadow(
        PC.FrameDataAddr,
        InterpWorldPos,
        GeoN,
        SunL,
        Input.Position.xy,
        CascadeIdx);

    // 调试可视化: --viz shadows (纯灰度阴影可见度因子 [0..1])
    if (PC.VizMode == 10u)
    {
        return MakeBypassOutput(float4(ShadowFactor, ShadowFactor, ShadowFactor, 1.0), GeoN, ViewZ);
    }

    float3 DirectLight = EvaluateDirectionalLight(N, V, SunL, SunRadiance, Albedo, Metallic, Roughness, F0) * ShadowFactor;

    // Stage 16/17/19: 3D Radiance Cache + 1-spp 时空旋转随机 AO (RTX 40 RayQuery 启用时直接读取硬件 RTAO)
    const uint FrameIdx = vk::RawBufferLoad<uint4>(PC.FrameDataAddr + FRAME_META0_OFFSET, 16).w;
    const uint64_t RadCacheAddr = vk::RawBufferLoad<uint64_t>(PC.FrameDataAddr + FRAME_RADCACHE_OFFSET, 8);
    const uint GiFlags = vk::RawBufferLoad<uint>(PC.FrameDataAddr + FRAME_GIFLAGS_OFFSET, 4);
    const uint64_t SdfDataAddr = (RadCacheAddr != 0ULL)
        ? vk::RawBufferLoad<uint64_t>(RadCacheAddr + RADCACHE_SDF_ADDR_OFF, 8)
        : 0ULL;
    const uint2 RtMeta = vk::RawBufferLoad<uint2>(PC.FrameDataAddr + FRAME_RT_META_OFFSET, 8);
    const bool bUseHwRtAo = (RtMeta.y & 1u) != 0u;

    float3 ProbeJitter = float3(0.0, 0.0, 0.0);
    float3 DirJitter = float3(0.0, 0.0, 0.0);
    float EffectiveAo = 1.0;

    if (bUseHwRtAo)
    {
        // 硬件 RayQuery 已输出精确 1-spp 半球 RTAO，跳过 4 步 SDF AO 射线步进并保留轻度探针抖动
        EffectiveAo = saturate(gTextures[NonUniformResourceIndex(RtMeta.x)].Load(int3(PixelCoord, 0)).g);
        const float FrameF = float(FrameIdx & 255u);
        const float Ign0 = frac(52.9829189 * frac(0.06711056 * Input.Position.x + 0.00583715 * Input.Position.y));
        const float Ign1 = frac(52.9829189 * frac(0.06711056 * (Input.Position.x + 17.0) + 0.00583715 * (Input.Position.y + 31.0)));
        const float R1 = frac(Ign0 + FrameF * 0.61803398875);
        const float R2 = frac(Ign1 + FrameF * 0.75487766625);
        const float3 UpRef = (abs(GeoN.y) < 0.99) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
        const float3 JT = normalize(cross(UpRef, GeoN));
        const float3 JB = cross(GeoN, JT);
        ProbeJitter = (JT * (R1 * 2.0 - 1.0) + JB * (R2 * 2.0 - 1.0)) * (0.28 * 3.0);
        const float Phi = 2.0 * PI * R1;
        DirJitter = (JT * cos(Phi) + JB * sin(Phi)) * 0.26;
    }
    else
    {
        EffectiveAo = EvaluateStochasticSdfAo1Spp(
            SdfDataAddr,
            InterpWorldPos,
            GeoN,
            Input.Position.xy,
            FrameIdx,
            ProbeJitter,
            DirJitter);
    }

    // 调试可视化: --viz rtao (14, RTX 40 硬件 RayQuery RTAO，交由 SVGF 降噪器平滑呈现)
    if (PC.VizMode == 14u)
    {
        FVisBufferShadeOutput AoOut;
        AoOut.DirectSpec    = float4(EffectiveAo, EffectiveAo, EffectiveAo, 1.0);
        AoOut.RawIndirect   = float4(EffectiveAo, EffectiveAo, EffectiveAo, EffectiveAo);
        AoOut.NormalDepth   = float4(GeoN, ViewZ);
        AoOut.DiffuseAlbedo = float4(1.0, 1.0, 1.0, 1.0);
        return AoOut;
    }

    const float3 JitteredShadeN = normalize(N + DirJitter);
    const float HemiFactor = JitteredShadeN.y * 0.5 + 0.5;
    const float3 FallbackHemi = lerp(GroundColor.rgb, SkyColor.rgb, HemiFactor) * SunColorAmbient.a;

    float GiCoverage = 0.0;
    float3 IndirectIrradiance = FallbackHemi;
    if ((GiFlags & 1u) != 0u && RadCacheAddr != 0ULL)
    {
        const float3 GiIrradiance = EvaluateRadianceCacheGI(
            RadCacheAddr,
            InterpWorldPos + ProbeJitter,
            GeoN,
            JitteredShadeN,
            GiCoverage);
        IndirectIrradiance = lerp(FallbackHemi, GiIrradiance, GiCoverage);
    }

    const float3 RawIndirectIrrad = max(IndirectIrradiance * EffectiveAo, 0.0);

    const float3 FillL = normalize(float3(-SunL.x, 0.38, -SunL.z));
    const float3 FillRadiance = SkyColor.rgb * lerp(0.70, 0.12, GiCoverage);
    DirectLight += EvaluateDirectionalLight(N, V, FillL, FillRadiance, Albedo, Metallic, Roughness, F0);

    const float3 DiffuseAlbedoMod = Albedo * (1.0 - Metallic) * AO;

    const float3 R = reflect(-V, N);
    const float ReflHemi = saturate(R.y * 0.5 + 0.5);
    float3 EnvReflect = lerp(GroundColor.rgb * 0.7, SkyColor.rgb * 1.45, ReflHemi);
    const float SunReflect = pow(saturate(dot(R, SunL)), lerp(72.0, 5.0, Roughness));
    EnvReflect += SunColorAmbient.rgb * SunReflect * (1.0 - Roughness) * 1.35;

    const float NdotV = saturate(dot(N, V));
    const float3 EnvFresnel = F0 + (max(float3(1.0 - Roughness, 1.0 - Roughness, 1.0 - Roughness), F0) - F0) * pow(1.0 - NdotV, 5.0);
    const float SpecAO = saturate(pow(NdotV + AO, exp2(-16.0 * Roughness - 1.0)) - 1.0 + AO);
    const float3 AmbientSpec = EnvReflect * EnvFresnel * (1.0 - Roughness * 0.52) * SunColorAmbient.a * SpecAO;

    float3 DirectSpecColor = DirectLight + AmbientSpec + Emissive;
    float3 OutDiffuseAlbedo = DiffuseAlbedoMod;

    // 未开启物理大气时，保持与原线性回退距离雾完全等价的代数拆分
    if ((SkyFlags & 1u) == 0u)
    {
        const float FogFactor = 1.0 - exp(-pow(max(ViewDist - 42.0, 0.0) * 0.0085, 2.0));
        const float FogW = saturate(FogFactor * 0.65);
        const float3 FogColor = SkyColor.rgb * 0.58;
        DirectSpecColor = DirectSpecColor * (1.0 - FogW) + FogColor * FogW;
        OutDiffuseAlbedo *= (1.0 - FogW);
    }

    // Phase / Cascades 调试染色模式：直接在 DirectSpec 输出完整染色结果并置 DiffuseAlbedo.a = 0 直通
    if (PC.VizMode == 1u || PC.VizMode == 5u)
    {
        float3 LinearColor = DirectSpecColor + OutDiffuseAlbedo * RawIndirectIrrad;
        if (PC.VizMode == 1u)
        {
            const float Luma = saturate(dot(LinearColor, float3(0.2126, 0.7152, 0.0722)));
            if (bIsPhase2)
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
        else
        {
            LinearColor = ApplyCascadeVizTint(LinearColor, CascadeIdx);
        }
        return MakeBypassOutput(float4(max(LinearColor, 0.0), 1.0), GeoN, ViewZ);
    }

    // 4-MRT SVGF 解调输出：DirectSpec / RawIndirect / NormalDepth / DiffuseAlbedo
    FVisBufferShadeOutput Out;
    Out.DirectSpec    = float4(max(DirectSpecColor, 0.0), 1.0);
    Out.RawIndirect   = float4(RawIndirectIrrad, EffectiveAo);
    Out.NormalDepth   = float4(GeoN, ViewZ);
    Out.DiffuseAlbedo = float4(max(OutDiffuseAlbedo, 0.0), 1.0);
    return Out;
}
