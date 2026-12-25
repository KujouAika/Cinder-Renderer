// =============================================================================
// SdfDebug.hlsl - Stage 15 Global 3-Clipmap SDF 全屏 Sphere Tracing 可视化调试着色器
//   - 全屏单三角形绘制 (SV_VertexID = 0..2)，直接写入交换链（零 Bloom 干扰，轮廓线锐利）
//   - 每像素通过 InvViewProj 重建世界射线，执行 96 步跨 3-Clipmap Sphere Tracing
//   - 着色融合：四面体 SDF 法线 + 定向太阳光 + 4 步 SDF AO + 世界空间等高线 + 微弱 Clipmap 层级着色
// =============================================================================

#include "SdfCommon.hlsli"
#include "ToneMapping.hlsli"

struct FSdfDebugPushConstants
{
    uint64_t GlobalSdfDataAddr;
    uint ScreenWidth;
    uint ScreenHeight;
};

[[vk::push_constant]] FSdfDebugPushConstants PC;

struct FMat4Cols
{
    float4 C0;
    float4 C1;
    float4 C2;
    float4 C3;
};

FMat4Cols LoadMat4Cols(uint64_t InAddr)
{
    FMat4Cols M;
    M.C0 = vk::RawBufferLoad<float4>(InAddr + 0ULL,  16);
    M.C1 = vk::RawBufferLoad<float4>(InAddr + 16ULL, 16);
    M.C2 = vk::RawBufferLoad<float4>(InAddr + 32ULL, 16);
    M.C3 = vk::RawBufferLoad<float4>(InAddr + 48ULL, 16);
    return M;
}

float4 MulMat4(FMat4Cols InM, float4 InV)
{
    return InM.C0 * InV.x + InM.C1 * InV.y + InM.C2 * InV.z + InM.C3 * InV.w;
}

struct FVSOutput
{
    float4 ClipPos : SV_POSITION;
    float2 UV      : TEXCOORD0;
};

FVSOutput VSMain(uint VertexID : SV_VertexID)
{
    FVSOutput Out;
    const float2 UV = float2((VertexID << 1u) & 2u, VertexID & 2u);
    Out.UV = UV;
    // Vulkan NDC: (-1,-1) 左上角 (UV=0,0)，(+1,+1) 右下角 (UV=1,1)
    Out.ClipPos = float4(UV * 2.0 - 1.0, 0.0, 1.0);
    return Out;
}

// 4 步廉价 SDF 环境光遮蔽（沿法线方向探测近/中距遮挡体）
float ComputeSdfAmbientOcclusion(uint64_t InSdfDataAddr, float3 InHitPos, float3 InNormal)
{
    static const float StepDists[4] = { 0.45, 1.10, 2.35, 4.60 };
    static const float StepWeights[4] = { 0.45, 0.30, 0.17, 0.08 };

    float Occlusion = 0.0;
    uint DummyClip = 0u;
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
    {
        const float Expected = StepDists[i];
        const float Sampled = SampleGlobalSdf(InSdfDataAddr, InHitPos + InNormal * Expected, DummyClip);
        const float Deficit = saturate((Expected - Sampled) / Expected);
        Occlusion += Deficit * StepWeights[i];
    }
    return saturate(1.0 - Occlusion * 1.15);
}

// 柔和天空渐变（地平线浅钢蓝 -> 天顶深湛蓝 + 微弱太阳光晕）
float3 EvaluateDebugSky(float3 InRayDir, float3 InSunDir)
{
    const float Up = saturate(InRayDir.y);
    const float3 HorizonColor = float3(0.46, 0.62, 0.80);
    const float3 MidSkyColor  = float3(0.18, 0.34, 0.62);
    const float3 ZenithColor  = float3(0.06, 0.13, 0.30);

    float3 Sky = lerp(HorizonColor, MidSkyColor, pow(Up, 0.42));
    Sky = lerp(Sky, ZenithColor, smoothstep(0.20, 0.92, Up));

    const float SunDot = saturate(dot(InRayDir, InSunDir));
    const float SunHalo = pow(SunDot, 24.0) * 0.25 + pow(SunDot, 256.0) * 0.95;
    Sky += float3(1.0, 0.92, 0.78) * SunHalo;
    return Sky;
}

float4 EncodeSwapchainOutput(float3 InLinearColor, uint InEncodingMode)
{
    // 轻微 Filmic 压暗高光，保证粘土质感饱满不发白
    const float3 Mapped = ApplySdrToneMapper(InLinearColor, 0u);
    if (InEncodingMode == 2u)
    {
        const float3 Rec2020 = ConvertRec709ToRec2020(Mapped);
        return float4(LinearToPQ(Rec2020 * (200.0 / 10000.0)), 1.0);
    }
    if (InEncodingMode == 1u)
    {
        return float4(LinearToSrgb(Mapped), 1.0);
    }
    return float4(Mapped, 1.0);
}

float4 PSMain(FVSOutput Input) : SV_TARGET
{
    const FMat4Cols InvViewProj = LoadMat4Cols(PC.GlobalSdfDataAddr + SDF_DATA_INV_VP_OFFSET);
    const float4 CamAndMaxDist  = vk::RawBufferLoad<float4>(PC.GlobalSdfDataAddr + SDF_DATA_CAMERA_OFFSET, 16);
    const float4 SunAndEnc      = vk::RawBufferLoad<float4>(PC.GlobalSdfDataAddr + SDF_DATA_SUN_OFFSET,    16);

    const float3 CameraPos    = CamAndMaxDist.xyz;
    const float  MaxTraceDist = CamAndMaxDist.w;
    const float3 SunDir       = normalize(SunAndEnc.xyz);
    const uint   EncodingMode = asuint(SunAndEnc.w);

    // Reverse-Z (Near=1.0, Far=0.0) 世界射线重建
    const float2 NdcXY = Input.UV * 2.0 - 1.0;
    float4 NearWorld = MulMat4(InvViewProj, float4(NdcXY, 1.0, 1.0));
    float4 FarWorld  = MulMat4(InvViewProj, float4(NdcXY, 0.001, 1.0));
    NearWorld.xyz /= max(NearWorld.w, 1e-6);
    FarWorld.xyz  /= max(FarWorld.w, 1e-6);

    const float3 RayDir = normalize(FarWorld.xyz - NearWorld.xyz);
    const float3 SkyColor = EvaluateDebugSky(RayDir, SunDir);

    float3 HitPos = float3(0.0, 0.0, 0.0);
    uint TraceSteps = 0u;
    uint ClipmapIdx = SDF_CLIPMAP_COUNT;

    const bool bHit = TraceGlobalSdf(
        PC.GlobalSdfDataAddr,
        CameraPos,
        RayDir,
        0.10,
        MaxTraceDist,
        96u,
        HitPos,
        TraceSteps,
        ClipmapIdx);

    if (!bHit)
    {
        return EncodeSwapchainOutput(SkyColor, EncodingMode);
    }

    const float HitDist = length(HitPos - CameraPos);
    const float3 N = ComputeGlobalSdfNormal(PC.GlobalSdfDataAddr, HitPos, ClipmapIdx);

    // 柔和雕塑粘土反照率 + 微弱 Clipmap 层级着色（保持高建筑可读性同时可辨识 3 级嵌套范围）
    float3 BaseAlbedo = float3(0.76, 0.78, 0.81);
    float3 ClipTint = float3(0.74, 0.76, 0.80);
    if (ClipmapIdx == 0u)
    {
        ClipTint = float3(0.78, 0.88, 0.94); // Clipmap 0 (0.50m): 清透冷白青
    }
    else if (ClipmapIdx == 1u)
    {
        ClipTint = float3(0.90, 0.84, 0.74); // Clipmap 1 (1.50m): 暖石灰岩金
    }
    else if (ClipmapIdx == 2u)
    {
        ClipTint = float3(0.74, 0.78, 0.92); // Clipmap 2 (3.75m): 远景冷石板蓝
    }
    float3 Albedo = lerp(BaseAlbedo, ClipTint, 0.34);

    // 地面与建筑略微区分明度，突出建筑体块剪影
    const bool bIsGround = (HitPos.y < 0.18) && (N.y > 0.88);
    if (bIsGround)
    {
        Albedo *= 0.84;
    }

    // 世界空间等高轮廓线（建筑每 2m 一条水平等高线；地面 4m 建筑参考网格；随距离平滑淡出消除摩尔纹）
    const float ContourFade = 1.0 - smoothstep(28.0, 125.0, HitDist);
    if (ContourFade > 0.001)
    {
        if (bIsGround)
        {
            const float2 GridFrac = abs(frac(HitPos.xz * 0.25 + 0.5) - 0.5);
            const float GridDist = min(GridFrac.x, GridFrac.y);
            const float GridLine = 1.0 - smoothstep(0.0, 0.024, GridDist);
            Albedo = lerp(Albedo, Albedo * 0.74, GridLine * 0.38 * ContourFade);
        }
        else
        {
            const float HeightFrac = abs(frac(HitPos.y * 0.5 + 0.5) - 0.5);
            const float IsoLine = 1.0 - smoothstep(0.0, 0.036, HeightFrac);
            Albedo = lerp(Albedo, Albedo * 0.70, IsoLine * 0.35 * ContourFade);
        }
    }

    // 定向太阳漫反射 + 柔和背光补光 + 半球环境光 + 4 步 SDF AO
    const float NdotL = saturate(dot(N, SunDir));
    const float WrapDiffuse = saturate((dot(N, SunDir) + 0.22) / 1.22);
    const float3 BackLightDir = normalize(float3(-SunDir.x, 0.35, -SunDir.z));
    const float BackFill = saturate(dot(N, BackLightDir)) * 0.16;

    const float Ao = ComputeSdfAmbientOcclusion(PC.GlobalSdfDataAddr, HitPos, N);
    const float HemiT = N.y * 0.5 + 0.5;
    const float3 AmbientColor = lerp(float3(0.14, 0.15, 0.18), float3(0.36, 0.48, 0.68), HemiT);

    const float3 SunColor = float3(1.18, 1.12, 1.02);
    float3 LitColor = Albedo * (
        SunColor * (NdotL * 0.92 + WrapDiffuse * 0.16) * (0.30 + 0.70 * Ao) +
        AmbientColor * (0.48 * Ao) +
        float3(0.55, 0.68, 0.86) * BackFill * Ao);

    // 微弱菲涅尔轮廓提亮，增强雕塑立体感
    const float Rim = pow(1.0 - saturate(dot(N, -RayDir)), 3.5) * 0.10 * Ao;
    LitColor += float3(0.52, 0.66, 0.85) * Rim;

    // 柔和距离空气透视雾，自然过渡至天空地平线
    const float FogFactor = smoothstep(55.0, MaxTraceDist * 0.98, HitDist);
    const float3 FinalColor = lerp(LitColor, SkyColor, FogFactor * 0.78);

    return EncodeSwapchainOutput(FinalColor, EncodingMode);
}
