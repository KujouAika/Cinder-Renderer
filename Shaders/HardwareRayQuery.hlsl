// =============================================================================
// HardwareRayQuery.hlsl - Stage 19 RTX 40 硬件光追阴影与 1-spp 半球 RTAO 计算着色器
//   - 使用 VK_KHR_ray_query (Inline RayQuery) 直接在 RTX 40 RT Cores 上追踪 TLAS
//   - 独立极简 Set 0 描述符布局（零修改全局 BindlessManager）：
//       Binding 0: gTlas          (RaytracingAccelerationStructure)
//       Binding 1: gDepthTex      (Reverse-Z D32_SFLOAT 深度纹理)
//       Binding 2: gRtShadowAoOut (R16G16B16A16_SFLOAT: R=RtShadow, G=RtAo)
//   - 通过最小深度差 3-Tap 有限差分重建无轮廓伪影几何法线 GeoN，零额外 G-Buffer 开销
// =============================================================================

static const float PI = 3.14159265359;

// FRtFrameParams BDA 缓冲字节偏移 (严格 96 字节)
static const uint64_t RT_INV_VP_OFFSET     = 0ULL;  // float4x4 InvViewProjMatrix
static const uint64_t RT_CAMPOS_OFFSET     = 64ULL; // float4(CameraPos.xyz, SunJitterRad)
static const uint64_t RT_SUNDIR_OFFSET     = 80ULL; // float4(SunDir.xyz, AoMaxDist)

[[vk::binding(0, 0)]] RaytracingAccelerationStructure gTlas;
[[vk::binding(1, 0)]] Texture2D<float4> gDepthTex;
[[vk::image_format("rgba16f")]] [[vk::binding(2, 0)]] RWTexture2D<float4> gRtShadowAoOut;

struct FRayQueryPushConstants
{
    uint64_t FrameDataAddr;
    uint64_t RtParamsAddr;
    uint Width;
    uint Height;
    uint FrameIndex;
    uint Flags; // bit 0: bSoftRtShadow, bit 1: bEnableRtAo
};

[[vk::push_constant]] FRayQueryPushConstants PC;

float4 LoadMulMat4(uint64_t InMatrixAddr, float4 InVec)
{
    const float4 C0 = vk::RawBufferLoad<float4>(InMatrixAddr + 0ULL,  16);
    const float4 C1 = vk::RawBufferLoad<float4>(InMatrixAddr + 16ULL, 16);
    const float4 C2 = vk::RawBufferLoad<float4>(InMatrixAddr + 32ULL, 16);
    const float4 C3 = vk::RawBufferLoad<float4>(InMatrixAddr + 48ULL, 16);
    return C0 * InVec.x + C1 * InVec.y + C2 * InVec.z + C3 * InVec.w;
}

float3 ReconstructWorldPos(int2 InCoord, float InDepth, float2 InInvScreen, uint64_t InInvVpAddr)
{
    const float2 UV = (float2(InCoord) + 0.5) * InInvScreen;
    const float2 NDC = UV * 2.0 - 1.0;
    const float4 WorldClip = LoadMulMat4(InInvVpAddr, float4(NDC, InDepth, 1.0));
    return WorldClip.xyz / max(abs(WorldClip.w), 1e-6) * sign(WorldClip.w);
}

// 最小深度差 3-Tap 有限差分重建几何法线：自动选择同平面邻域，消除物体边缘跨轮廓法线跳变
float3 ReconstructGeoNormalFromDepth(
    int2 InCoord,
    float InCenterDepth,
    float3 InCenterPos,
    float3 InCameraPos,
    int2 InScreenSize,
    float2 InInvScreen,
    uint64_t InInvVpAddr)
{
    const int2 MaxCoord = InScreenSize - int2(1, 1);
    const int2 CoordL = clamp(InCoord + int2(-1,  0), int2(0, 0), MaxCoord);
    const int2 CoordR = clamp(InCoord + int2( 1,  0), int2(0, 0), MaxCoord);
    const int2 CoordU = clamp(InCoord + int2( 0, -1), int2(0, 0), MaxCoord);
    const int2 CoordD = clamp(InCoord + int2( 0,  1), int2(0, 0), MaxCoord);

    const float DepthL = gDepthTex.Load(int3(CoordL, 0)).r;
    const float DepthR = gDepthTex.Load(int3(CoordR, 0)).r;
    const float DepthU = gDepthTex.Load(int3(CoordU, 0)).r;
    const float DepthD = gDepthTex.Load(int3(CoordD, 0)).r;

    const float DiffL = (DepthL > 1e-6) ? abs(DepthL - InCenterDepth) : 1e6;
    const float DiffR = (DepthR > 1e-6) ? abs(DepthR - InCenterDepth) : 1e6;
    const float DiffU = (DepthU > 1e-6) ? abs(DepthU - InCenterDepth) : 1e6;
    const float DiffD = (DepthD > 1e-6) ? abs(DepthD - InCenterDepth) : 1e6;

    const float3 ViewDir = normalize(InCameraPos - InCenterPos);
    if (min(DiffL, DiffR) >= 1e5 || min(DiffU, DiffD) >= 1e5)
    {
        return ViewDir;
    }

    float3 dPdx;
    if (DiffR <= DiffL)
    {
        const float3 PosR = ReconstructWorldPos(CoordR, DepthR, InInvScreen, InInvVpAddr);
        dPdx = PosR - InCenterPos;
    }
    else
    {
        const float3 PosL = ReconstructWorldPos(CoordL, DepthL, InInvScreen, InInvVpAddr);
        dPdx = InCenterPos - PosL;
    }

    float3 dPdy;
    if (DiffD <= DiffU)
    {
        const float3 PosD = ReconstructWorldPos(CoordD, DepthD, InInvScreen, InInvVpAddr);
        dPdy = PosD - InCenterPos;
    }
    else
    {
        const float3 PosU = ReconstructWorldPos(CoordU, DepthU, InInvScreen, InInvVpAddr);
        dPdy = InCenterPos - PosU;
    }

    float3 GeoN = cross(dPdy, dPdx);
    const float LenSq = dot(GeoN, GeoN);
    if (LenSq < 1e-12)
    {
        return ViewDir;
    }

    GeoN *= rsqrt(LenSq);
    if (dot(GeoN, ViewDir) < 0.0)
    {
        GeoN = -GeoN;
    }
    return GeoN;
}

void BuildOrthonormalBasis(float3 InNormal, out float3 OutTangent, out float3 OutBitangent)
{
    const float3 UpRef = (abs(InNormal.y) < 0.99) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    OutTangent = normalize(cross(UpRef, InNormal));
    OutBitangent = cross(InNormal, OutTangent);
}

[numthreads(8, 8, 1)]
void CSRayQueryShadowAo(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    if (DispatchThreadID.x >= PC.Width || DispatchThreadID.y >= PC.Height)
    {
        return;
    }

    const int2 Coord = int2(DispatchThreadID.xy);
    const float Depth = gDepthTex.Load(int3(Coord, 0)).r;

    // 跳过 Reverse-Z 天空远平面 (Depth == 0.0)
    if (Depth <= 1e-6)
    {
        gRtShadowAoOut[DispatchThreadID.xy] = float4(1.0, 1.0, 0.0, 1.0);
        return;
    }

    const float2 InvScreen = float2(1.0 / float(max(PC.Width, 1u)), 1.0 / float(max(PC.Height, 1u)));
    const float4 CamPosAndSunRad = vk::RawBufferLoad<float4>(PC.RtParamsAddr + RT_CAMPOS_OFFSET, 16);
    const float4 SunDirAndAoMax  = vk::RawBufferLoad<float4>(PC.RtParamsAddr + RT_SUNDIR_OFFSET, 16);

    const float3 CameraPos   = CamPosAndSunRad.xyz;
    const float SunJitterRad = CamPosAndSunRad.w;
    const float3 SunDir      = normalize(SunDirAndAoMax.xyz);
    const float AoMaxDist    = max(SunDirAndAoMax.w, 0.25);

    const float3 WorldPos = ReconstructWorldPos(Coord, Depth, InvScreen, PC.RtParamsAddr + RT_INV_VP_OFFSET);
    const float3 GeoN = ReconstructGeoNormalFromDepth(
        Coord,
        Depth,
        WorldPos,
        CameraPos,
        int2(int(PC.Width), int(PC.Height)),
        InvScreen,
        PC.RtParamsAddr + RT_INV_VP_OFFSET);

    // 极小硬件偏移（随视距微调抵抗远距浮点量化），彻底杜绝自相交与 Peter-Panning
    const float ViewDist = length(CameraPos - WorldPos);
    const float Bias = max(0.04, ViewDist * 0.0012);
    const float3 RayOrigin = WorldPos + GeoN * Bias;

    // 时空低差异蓝噪近似（IGN + 黄金比例/塑胶常数帧旋转）
    const float2 PixelF = float2(Coord);
    const float FrameF = float(PC.FrameIndex & 255u);
    const float Ign0 = frac(52.9829189 * frac(0.06711056 * PixelF.x + 0.00583715 * PixelF.y));
    const float Ign1 = frac(52.9829189 * frac(0.06711056 * (PixelF.x + 19.0) + 0.00583715 * (PixelF.y + 37.0)));
    const float R1 = frac(Ign0 + FrameF * 0.61803398875);
    const float R2 = frac(Ign1 + FrameF * 0.75487766625);

    // =========================================================================
    // 1. 硬件 RT Core 精确太阳阴影射线 (RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | FORCE_OPAQUE)
    // =========================================================================
    float RtShadow = 1.0;
    if (dot(GeoN, SunDir) > -0.05)
    {
        float3 ShadowDir = SunDir;
        if ((PC.Flags & 1u) != 0u && SunJitterRad > 1e-5)
        {
            float3 SunT, SunB;
            BuildOrthonormalBasis(SunDir, SunT, SunB);
            const float DiskR = sqrt(R1) * SunJitterRad;
            const float DiskPhi = 2.0 * PI * R2;
            ShadowDir = normalize(SunDir + (SunT * cos(DiskPhi) + SunB * sin(DiskPhi)) * DiskR);
        }

        RayDesc ShadowRay;
        ShadowRay.Origin    = RayOrigin;
        ShadowRay.Direction = ShadowDir;
        ShadowRay.TMin      = 0.01;
        ShadowRay.TMax      = 240.0;

        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_OPAQUE> QShadow;
        QShadow.TraceRayInline(gTlas, RAY_FLAG_NONE, 0xFF, ShadowRay);
        QShadow.Proceed();
        RtShadow = (QShadow.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? 0.0 : 1.0;
    }
    else
    {
        RtShadow = 0.0;
    }

    // =========================================================================
    // 2. 1-spp 余弦加权半球硬件 RTAO 射线 (tMin = 0.02, tMax = 4.5 m, 供 SVGF 降噪器平滑重建)
    // =========================================================================
    float RtAo = 1.0;
    if ((PC.Flags & 2u) != 0u)
    {
        float3 Tangent, Bitangent;
        BuildOrthonormalBasis(GeoN, Tangent, Bitangent);

        const float Phi = 2.0 * PI * R1;
        const float CosTheta = sqrt(max(1.0 - R2 * 0.96, 0.04));
        const float SinTheta = sqrt(max(1.0 - CosTheta * CosTheta, 0.0));
        const float3 AoDir = normalize(
            Tangent * (cos(Phi) * SinTheta) +
            Bitangent * (sin(Phi) * SinTheta) +
            GeoN * CosTheta);

        RayDesc AoRay;
        AoRay.Origin    = RayOrigin;
        AoRay.Direction = AoDir;
        AoRay.TMin      = 0.02;
        AoRay.TMax      = AoMaxDist;

        RayQuery<RAY_FLAG_FORCE_OPAQUE> QAo;
        QAo.TraceRayInline(gTlas, RAY_FLAG_NONE, 0xFF, AoRay);
        QAo.Proceed();
        if (QAo.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        {
            const float HitNorm = saturate(QAo.CommittedRayT() / AoMaxDist);
            RtAo = lerp(0.05, 1.0, HitNorm * HitNorm);
        }
    }

    gRtShadowAoOut[DispatchThreadID.xy] = float4(RtShadow, RtAo, 0.0, 1.0);
}
