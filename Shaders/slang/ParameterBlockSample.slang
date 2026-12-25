// =============================================================================
// ParameterBlockSample.slang - Stage 18 现代 Slang ParameterBlock<T> 端到端验证示例
//   - 将 64-Bit BDA 指针、相机/光照常量与纹理/采样器句柄统一封装于 ParameterBlock<FCinderFrameBlock>
//   - 通过 IToneMapper 接口 (FAgxToneMapper) 执行线性 HDR -> SDR 色调映射
//   - 由 slangc 2025.17.2 编译为 SPIR-V 并经 spirv-val --target-env vulkan1.3 严格验证
// =============================================================================

import CinderInterfaces;
import ToneMapping;

struct FCinderFrameBlock
{
    // 64-Bit BDA 物理存储缓冲指针（4 x 8B = 32B，严格 16B 对齐 Uniform Block 布局）
    FGpuFrameData* FrameDataPtr;
    FGpuInstanceData* InstanceBufferPtr;
    FGpuMaterialData* MaterialBufferPtr;
    uint64_t ReservedAddr;

    // 相机、光照与色调映射标量常量
    float4 ExposureAndResolution; // x = Exposure, y = InvWidth, z = InvHeight, w = ToneMapperIdx
    uint2 OutputDimensions;
    uint InstanceCount;
    uint Flags;

    // 现代 Slang 参数块内置描述符资源（自动映射到独立 Vulkan Descriptor Set）
    SamplerState LinearSampler;
    Texture2D<float4> HdrInputTex;
    RWTexture2D<float4> LdrOutputTex;
};

ParameterBlock<FCinderFrameBlock> gFrameBlock;

[shader("compute")]
[numthreads(8, 8, 1)]
void CSMain(uint3 InDispatchThreadId : SV_DispatchThreadID)
{
    if (InDispatchThreadId.x >= gFrameBlock.OutputDimensions.x ||
        InDispatchThreadId.y >= gFrameBlock.OutputDimensions.y)
    {
        return;
    }

    const float2 UV = (float2(InDispatchThreadId.xy) + 0.5) * gFrameBlock.ExposureAndResolution.yz;
    float3 HdrColor = gFrameBlock.HdrInputTex.SampleLevel(gFrameBlock.LinearSampler, UV, 0.0).rgb;

    // 通过 ParameterBlock 中的 BDA 指针读取每帧太阳与环境光参数，验证 BDA + ParameterBlock 协同
    if (gFrameBlock.FrameDataPtr != nullptr)
    {
        const float SunIntensity = gFrameBlock.FrameDataPtr->SunDirIntensity.w;
        HdrColor *= max(gFrameBlock.ExposureAndResolution.x, 0.001) * clamp(SunIntensity * 0.25, 0.5, 2.0);
    }
    else
    {
        HdrColor *= max(gFrameBlock.ExposureAndResolution.x, 0.001);
    }

    // 通过 IToneMapper 泛型接口分发 AgX / ACES 色调映射
    const uint MapperIdx = uint(gFrameBlock.ExposureAndResolution.w + 0.5);
    const float3 SdrLinear = ApplySdrToneMapper(HdrColor, MapperIdx);
    const float3 SrgbOut = LinearToSrgb(SdrLinear);

    gFrameBlock.LdrOutputTex[InDispatchThreadId.xy] = float4(SrgbOut, 1.0);
}
