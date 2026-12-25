// =============================================================================
// HiZDebug.hlsl - Stage 6 Reverse-Z Hi-Z 深度金字塔高对比度全屏可视化调试着色器
//   - 全屏单三角形无顶点缓冲绘制 (SV_VertexID = 0..2)
//   - 通过 Bindless Set 0/Set 1 精确点采样任意 Mip 级别 (--hiz-mip N 或 [ / ] 键)
//   - 线性化 Reverse-Z 深度 + 场景动态范围对数映射 + 感知高对比度色谱，确保 overview/street/occluder 均层次分明
// =============================================================================

[[vk::binding(0, 0)]] SamplerState gSamplers[];
[[vk::binding(0, 1)]] Texture2D<float4> gTextures[];

struct FHiZDebugPushConstants
{
    uint HiZTexBindlessId;
    uint PointSamplerBindlessId;
    uint MipLevel;
    uint HiZMipCount;
    float NearZ;
    float FarZ;
    uint Padding0;
    uint Padding1;
};

[[vk::push_constant]] FHiZDebugPushConstants PC;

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
    // Vulkan NDC: (-1,-1) 为左上角 (UV=0,0)，(+1,+1) 为右下角 (UV=1,1)
    Out.ClipPos = float4(UV * 2.0 - 1.0, 0.0, 1.0);
    return Out;
}

// 感知高对比度多段色谱（Turbo/Magma 融合风格：远景深靛紫 -> 青蓝 -> 翠绿 -> 亮金 -> 近景暖白）
float3 PerceptualDepthRamp(float T)
{
    const float3 C0 = float3(0.08, 0.05, 0.24);
    const float3 C1 = float3(0.12, 0.34, 0.78);
    const float3 C2 = float3(0.06, 0.74, 0.72);
    const float3 C3 = float3(0.56, 0.90, 0.26);
    const float3 C4 = float3(0.99, 0.72, 0.14);
    const float3 C5 = float3(0.99, 0.97, 0.92);

    const float S = saturate(T) * 5.0;
    if (S < 1.0) return lerp(C0, C1, S);
    if (S < 2.0) return lerp(C1, C2, S - 1.0);
    if (S < 3.0) return lerp(C2, C3, S - 2.0);
    if (S < 4.0) return lerp(C3, C4, S - 3.0);
    return lerp(C4, C5, S - 4.0);
}

float4 PSMain(FVSOutput Input) : SV_TARGET
{
    SamplerState PointSampler = gSamplers[NonUniformResourceIndex(PC.PointSamplerBindlessId)];
    Texture2D<float4> HiZTex  = gTextures[NonUniformResourceIndex(PC.HiZTexBindlessId)];

    const float ClampedMip = min(float(PC.MipLevel), float(max(PC.HiZMipCount, 1u) - 1u));
    const float RawDepth = HiZTex.SampleLevel(PointSampler, Input.UV, ClampedMip).r;

    if (RawDepth <= 1e-6)
    {
        // 天空/远平面背景（深夜蓝，与最远几何轮廓形成清晰分界）
        return float4(0.015, 0.02, 0.055, 1.0);
    }

    // Reverse-Z (Near=1, Far=0) 线性深度反解: d = (Near * Far) / (RawDepth * (Far - Near) + Near)
    const float LinearDist = (PC.NearZ * PC.FarZ) / max(RawDepth * (PC.FarZ - PC.NearZ) + PC.NearZ, 1e-6);

    // 对数距离感知映射：将典型视距 [1.0m .. 0.65*FarZ] 充分展开至完整色谱动态范围
    const float MinLog = log2(1.0 + max(PC.NearZ * 10.0, 1.0));
    const float MaxLog = log2(1.0 + max(PC.FarZ * 0.65, 8.0));
    const float LogNorm = 1.0 - saturate((log2(1.0 + LinearDist) - MinLog) / max(MaxLog - MinLog, 1e-4));

    // 轻微 S 曲线增强中远景层次感，同时保留微弱等深线纹路便于辨识建筑前后遮挡关系
    const float Contrast = saturate(smoothstep(0.0, 1.0, pow(LogNorm, 0.92)));
    float3 Color = PerceptualDepthRamp(Contrast);

    // 仅在精细 Mip (0..1) 叠加微弱等深轮廓高亮，粗 Mip (2+) 保留纯净块状像素格以展示保守金字塔结构
    if (PC.MipLevel <= 1u)
    {
        const float IsoBand = abs(frac(log2(max(LinearDist, 0.25)) * 2.5) - 0.5);
        const float Contour = 1.0 - smoothstep(0.0, 0.045, IsoBand);
        Color = lerp(Color, Color * 1.25 + float3(0.05, 0.05, 0.06), Contour * 0.22);
    }

    return float4(Color, 1.0);
}
