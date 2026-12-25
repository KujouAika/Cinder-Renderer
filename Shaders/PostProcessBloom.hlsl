// =============================================================================
// PostProcessBloom.hlsl - Dual-Kawase 5 级 HDR Bloom 计算着色器
//   - CSBloomDownsample:
//       Mip 0: 13-Tap Jiménez Karis 加权降采样 + Soft-Knee 阈值（彻底消除单像素高光萤火虫）
//       Mip 1..4: Dual-Kawase 5-Tap 高效降采样
//   - CSBloomUpsample:
//       Dual-Kawase 8-Tap 帐篷滤镜升采样并原地累加至上一级 Bloom Mip
// =============================================================================

[[vk::binding(0, 0)]] SamplerState gSamplers[];
[[vk::binding(0, 1)]] Texture2D<float4> gTextures[];
[[vk::image_format("rgba16f")]] [[vk::binding(0, 2)]] RWTexture2D<float4> gStorageImages[];

struct FBloomPushConstants
{
    uint SrcTexBindlessId;
    uint DstUavBindlessId;
    uint LinearSamplerId;
    uint MipIndex;
    uint DstWidth;
    uint DstHeight;
    float InvSrcWidth;
    float InvSrcHeight;
    float Threshold;
    float Knee;
};

[[vk::push_constant]] FBloomPushConstants PC;

float3 SafeClampHdr(float3 C)
{
    // 防止 NaN/Inf 或极端单像素奇点污染整个 Bloom 金字塔
    return clamp(max(C, 0.0), 0.0, 64.0);
}

float KarisWeight(float3 C)
{
    const float Luma = dot(C, float3(0.2126, 0.7152, 0.0722));
    return 1.0 / (1.0 + Luma);
}

float3 ApplySoftThreshold(float3 Color, float Threshold, float Knee)
{
    const float Br = max(Color.r, max(Color.g, Color.b));
    const float Soft = clamp(Br - Threshold + Knee, 0.0, 2.0 * Knee);
    const float SoftQuad = (Soft * Soft) / max(4.0 * Knee, 1e-5);
    const float Contrib = max(SoftQuad, Br - Threshold) / max(Br, 1e-5);
    return Color * max(Contrib, 0.0);
}

// =============================================================================
// CSBloomDownsample: Mip 0 = 13-Tap Karis + Soft-Knee, Mip 1..4 = Dual-Kawase 5-Tap
// =============================================================================
[numthreads(8, 8, 1)]
void CSBloomDownsample(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    if (DispatchThreadID.x >= PC.DstWidth || DispatchThreadID.y >= PC.DstHeight)
    {
        return;
    }

    Texture2D<float4> SrcTex = gTextures[NonUniformResourceIndex(PC.SrcTexBindlessId)];
    SamplerState LinearClamp = gSamplers[NonUniformResourceIndex(PC.LinearSamplerId)];

    const float2 UV = (float2(DispatchThreadID.xy) + 0.5) / float2(float(PC.DstWidth), float(PC.DstHeight));
    const float2 Texel = float2(PC.InvSrcWidth, PC.InvSrcHeight);

    float3 Result = float3(0.0, 0.0, 0.0);

    if (PC.MipIndex == 0u)
    {
        // Jiménez (2014) 13-Tap 采样布局 + 5 组 Karis 亮度逆加权平均
        const float3 A = SafeClampHdr(SrcTex.SampleLevel(LinearClamp, UV + Texel * float2(-2.0, -2.0), 0.0).rgb);
        const float3 B = SafeClampHdr(SrcTex.SampleLevel(LinearClamp, UV + Texel * float2( 0.0, -2.0), 0.0).rgb);
        const float3 C = SafeClampHdr(SrcTex.SampleLevel(LinearClamp, UV + Texel * float2( 2.0, -2.0), 0.0).rgb);

        const float3 D = SafeClampHdr(SrcTex.SampleLevel(LinearClamp, UV + Texel * float2(-1.0, -1.0), 0.0).rgb);
        const float3 E = SafeClampHdr(SrcTex.SampleLevel(LinearClamp, UV + Texel * float2( 1.0, -1.0), 0.0).rgb);

        const float3 F = SafeClampHdr(SrcTex.SampleLevel(LinearClamp, UV + Texel * float2(-2.0,  0.0), 0.0).rgb);
        const float3 G = SafeClampHdr(SrcTex.SampleLevel(LinearClamp, UV,                              0.0).rgb);
        const float3 H = SafeClampHdr(SrcTex.SampleLevel(LinearClamp, UV + Texel * float2( 2.0,  0.0), 0.0).rgb);

        const float3 I = SafeClampHdr(SrcTex.SampleLevel(LinearClamp, UV + Texel * float2(-1.0,  1.0), 0.0).rgb);
        const float3 J = SafeClampHdr(SrcTex.SampleLevel(LinearClamp, UV + Texel * float2( 1.0,  1.0), 0.0).rgb);

        const float3 K = SafeClampHdr(SrcTex.SampleLevel(LinearClamp, UV + Texel * float2(-2.0,  2.0), 0.0).rgb);
        const float3 L = SafeClampHdr(SrcTex.SampleLevel(LinearClamp, UV + Texel * float2( 0.0,  2.0), 0.0).rgb);
        const float3 M = SafeClampHdr(SrcTex.SampleLevel(LinearClamp, UV + Texel * float2( 2.0,  2.0), 0.0).rgb);

        const float3 G0 = (D + E + I + J) * 0.25;
        const float3 G1 = (A + B + F + G) * 0.25;
        const float3 G2 = (B + C + G + H) * 0.25;
        const float3 G3 = (F + G + K + L) * 0.25;
        const float3 G4 = (G + H + L + M) * 0.25;

        const float W0 = 0.5   * KarisWeight(G0);
        const float W1 = 0.125 * KarisWeight(G1);
        const float W2 = 0.125 * KarisWeight(G2);
        const float W3 = 0.125 * KarisWeight(G3);
        const float W4 = 0.125 * KarisWeight(G4);

        const float3 AvgColor = (G0 * W0 + G1 * W1 + G2 * W2 + G3 * W3 + G4 * W4) / max(W0 + W1 + W2 + W3 + W4, 1e-5);
        Result = ApplySoftThreshold(AvgColor, PC.Threshold, PC.Knee);
    }
    else
    {
        // Dual-Kawase 5-Tap 降采样核
        const float3 C0 = SrcTex.SampleLevel(LinearClamp, UV, 0.0).rgb;
        const float3 C1 = SrcTex.SampleLevel(LinearClamp, UV + Texel * float2(-1.0, -1.0), 0.0).rgb;
        const float3 C2 = SrcTex.SampleLevel(LinearClamp, UV + Texel * float2( 1.0, -1.0), 0.0).rgb;
        const float3 C3 = SrcTex.SampleLevel(LinearClamp, UV + Texel * float2(-1.0,  1.0), 0.0).rgb;
        const float3 C4 = SrcTex.SampleLevel(LinearClamp, UV + Texel * float2( 1.0,  1.0), 0.0).rgb;

        Result = C0 * 0.5 + (C1 + C2 + C3 + C4) * 0.125;
    }

    gStorageImages[NonUniformResourceIndex(PC.DstUavBindlessId)][DispatchThreadID.xy] = float4(max(Result, 0.0), 1.0);
}

// =============================================================================
// CSBloomUpsample: Dual-Kawase 8-Tap 帐篷滤镜升采样并原地累加至目标 Mip
// =============================================================================
[numthreads(8, 8, 1)]
void CSBloomUpsample(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    if (DispatchThreadID.x >= PC.DstWidth || DispatchThreadID.y >= PC.DstHeight)
    {
        return;
    }

    Texture2D<float4> SrcTex = gTextures[NonUniformResourceIndex(PC.SrcTexBindlessId)];
    SamplerState LinearClamp = gSamplers[NonUniformResourceIndex(PC.LinearSamplerId)];
    RWTexture2D<float4> DstUav = gStorageImages[NonUniformResourceIndex(PC.DstUavBindlessId)];

    const float2 UV = (float2(DispatchThreadID.xy) + 0.5) / float2(float(PC.DstWidth), float(PC.DstHeight));
    const float2 HalfPixel = float2(PC.InvSrcWidth, PC.InvSrcHeight) * 0.5;

    // 4 个主轴采样 (权重各 1/12) + 4 个对角采样 (权重各 2/12)，总和严格为 1.0
    float3 Sum = float3(0.0, 0.0, 0.0);
    Sum += SrcTex.SampleLevel(LinearClamp, UV + float2(-HalfPixel.x * 2.0,  0.0), 0.0).rgb;
    Sum += SrcTex.SampleLevel(LinearClamp, UV + float2( HalfPixel.x * 2.0,  0.0), 0.0).rgb;
    Sum += SrcTex.SampleLevel(LinearClamp, UV + float2( 0.0, -HalfPixel.y * 2.0), 0.0).rgb;
    Sum += SrcTex.SampleLevel(LinearClamp, UV + float2( 0.0,  HalfPixel.y * 2.0), 0.0).rgb;

    Sum += SrcTex.SampleLevel(LinearClamp, UV + float2(-HalfPixel.x, -HalfPixel.y), 0.0).rgb * 2.0;
    Sum += SrcTex.SampleLevel(LinearClamp, UV + float2( HalfPixel.x, -HalfPixel.y), 0.0).rgb * 2.0;
    Sum += SrcTex.SampleLevel(LinearClamp, UV + float2(-HalfPixel.x,  HalfPixel.y), 0.0).rgb * 2.0;
    Sum += SrcTex.SampleLevel(LinearClamp, UV + float2( HalfPixel.x,  HalfPixel.y), 0.0).rgb * 2.0;

    const float3 Upsampled = Sum * (1.0 / 12.0);
    const float3 PrevMip = DstUav[DispatchThreadID.xy].rgb;
    DstUav[DispatchThreadID.xy] = float4(PrevMip + Upsampled, 1.0);
}
