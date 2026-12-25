// =============================================================================
// PostProcessToneMap.slang - Stage 18 全屏 HDR 合成、IToneMapper 色调映射与 SDR/HDR10 编码
//   - 与 PostProcessToneMap.hlsl 严格等价的 Slang 替换着色器
//   - 匹配 Cinder 4-Set Bindless 布局 (Set 0=Samplers, Set 1=Textures) 与 48B Push Constants
//   - 全屏单三角形绘制 (SV_VertexID = 0..2)，零顶点缓冲绑定
// =============================================================================

import CinderInterfaces;
import ToneMapping;

[[vk::binding(0, 0)]] SamplerState gSamplers[];
[[vk::binding(0, 1)]] Texture2D<float4> gTextures[];

struct FToneMapPushConstants
{
    uint HdrColorTexId;
    uint BloomTexId;
    uint LinearSamplerId;
    uint ToneMapper;         // 0=ACES, 1=AgX, 2=Neutral, 3=None
    uint OutputEncodingMode; // 0=HW sRGB, 1=10-bit SDR 手动 sRGB, 2=HDR10 ST2084 PQ
    uint bEnableBloom;
    float Exposure;
    float BloomIntensity;
    float PaperWhiteNits;
    float PeakLuminanceNits;
    uint VizMode;
    uint Pad0;
};

[[vk::push_constant]] FToneMapPushConstants PC;

struct FVSOutput
{
    float4 Position : SV_POSITION;
    float2 UV       : TEXCOORD0;
};

[shader("vertex")]
FVSOutput VSMain(uint VertexID : SV_VulkanVertexID)
{
    FVSOutput Out;
    const float2 UV = float2((VertexID << 1u) & 2u, VertexID & 2u);
    Out.UV = UV;
    Out.Position = float4(UV * 2.0 - 1.0, 0.0, 1.0);
    return Out;
}

[shader("fragment")]
float4 PSMain(FVSOutput Input) : SV_TARGET
{
    const int2 PixelCoord = int2(Input.Position.xy);
    float3 HdrColor = gTextures[NonUniformResourceIndex(PC.HdrColorTexId)].Load(int3(PixelCoord, 0)).rgb;

    // 仅在正常 Shaded 模式下混合 HDR Bloom 并应用交互曝光
    if (PC.VizMode == 0u)
    {
        if (PC.bEnableBloom != 0u)
        {
            SamplerState LinearClamp = gSamplers[NonUniformResourceIndex(PC.LinearSamplerId)];
            const float3 BloomColor = gTextures[NonUniformResourceIndex(PC.BloomTexId)].SampleLevel(LinearClamp, Input.UV, 0.0).rgb;
            HdrColor += BloomColor * PC.BloomIntensity;
        }
        HdrColor *= PC.Exposure;
    }

    // 1. HDR10 ST2084 (10-bit Rec.2020 PQ)
    if (PC.OutputEncodingMode == 2u)
    {
        const float3 HdrMapped = ApplyHdr10ToneMap(HdrColor, PC.ToneMapper, PC.PaperWhiteNits, PC.PeakLuminanceNits);
        const float3 Rec2020Linear = ConvertRec709ToRec2020(HdrMapped);
        const float3 PqEncoded = LinearToPQ(Rec2020Linear * (PC.PaperWhiteNits / 10000.0));
        return float4(PqEncoded, 1.0);
    }

    // 2. SDR 色调映射 (通过 IToneMapper 泛型接口 mapWith<T> 静态单态化分发)
    const float3 SdrLinear = ApplySdrToneMapper(HdrColor, PC.ToneMapper);

    // 2a. 10-bit SDR: 手动执行 sRGB OETF
    if (PC.OutputEncodingMode == 1u)
    {
        return float4(LinearToSrgb(SdrLinear), 1.0);
    }

    // 2b. 8-bit 硬件 sRGB 交换链: 输出线性值由硬件自动转换
    return float4(SdrLinear, 1.0);
}
