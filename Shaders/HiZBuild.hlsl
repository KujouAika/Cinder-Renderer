// =============================================================================
// HiZBuild.hlsl - Stage 7 融合多级 LDS + 奇数尺寸安全保守 Reverse-Z Hi-Z 深度金字塔构建
//   - 双入口点编译:
//       CSMain      -> HiZBuild.comp.spv      ([8, 8, 1] Mode 0 深度拷贝 / Mode 1 奇数尺寸安全 3x3 MIN 归约)
//       CSMainFused -> HiZBuildFused.comp.spv ([16, 16, 1] 乒乓 LDS 单 Pass 融合生成 Mip 0..EvenMipSteps)
//   - Set 1, Binding 0: Texture2D<float4> gTextures[] (源深度图或上一级 Mip)
//   - Set 2, Binding 0: RWTexture2D<float> gStorageImages[] (输出 Mip，格式 r32f)
//   - Reverse-Z 约定: Near = 1.0, Far = 0.0 -> 归约取 min(...) 保留最远遮挡深度（100% 保守）
// =============================================================================

[[vk::binding(0, 1)]] Texture2D<float4> gTextures[];
[[vk::image_format("r32f")]] [[vk::binding(0, 2)]] RWTexture2D<float> gStorageImages[];

// 严格 48 字节、全标量 uint 排列（彻底避免 SPIR-V 数组 std140 步长差异）
struct FHiZBuildPushConstants
{
    uint SrcTexBindlessId;
    uint DstStorageSlot0;
    uint DstStorageSlot1;
    uint DstStorageSlot2;
    uint DstStorageSlot3;
    uint DstStorageSlot4;
    uint SrcWidth;
    uint SrcHeight;
    uint DstWidth;
    uint DstHeight;
    uint Mode;
    uint EvenMipSteps;
};

[[vk::push_constant]] FHiZBuildPushConstants PC;

// 乒乓共享内存 (16x16 + 8x8 = 1280 B/工作组)，彻底消除步进间 LDS WAR 竞争
groupshared float sDepthA[16][16];
groupshared float sDepthB[8][8];

// =============================================================================
// CSMain: 经典单级 Pass (Mode 0 = 精确拷贝 Mip 0, Mode 1 = 奇数尺寸安全 3x3 保守 MIN 归约)
// =============================================================================
[numthreads(8, 8, 1)]
void CSMain(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    if (DispatchThreadID.x >= PC.DstWidth || DispatchThreadID.y >= PC.DstHeight)
    {
        return;
    }

    Texture2D<float4> SrcTex = gTextures[NonUniformResourceIndex(PC.SrcTexBindlessId)];
    RWTexture2D<float> DstTex = gStorageImages[NonUniformResourceIndex(PC.DstStorageSlot0)];

    if (PC.Mode == 0u)
    {
        // Pass Mode 0: 从 D32_SFLOAT 深度缓冲精确无损拷贝至 Hi-Z Mip 0
        const float DepthVal = SrcTex.Load(int3(int2(DispatchThreadID.xy), 0)).r;
        DstTex[DispatchThreadID.xy] = DepthVal;
        return;
    }

    // Pass Mode 1: 从 Mip (k-1) 保守 Reverse-Z MIN 归约至 Mip k
    const int2 BaseCoord = int2(DispatchThreadID.xy) * 2;
    const int MaxX = int(PC.SrcWidth) - 1;
    const int MaxY = int(PC.SrcHeight) - 1;

    const int X0 = min(BaseCoord.x,     MaxX);
    const int X1 = min(BaseCoord.x + 1, MaxX);
    const int Y0 = min(BaseCoord.y,     MaxY);
    const int Y1 = min(BaseCoord.y + 1, MaxY);

    const float D00 = SrcTex.Load(int3(X0, Y0, 0)).r;
    const float D10 = SrcTex.Load(int3(X1, Y0, 0)).r;
    const float D01 = SrcTex.Load(int3(X0, Y1, 0)).r;
    const float D11 = SrcTex.Load(int3(X1, Y1, 0)).r;
    float MinDepth = min(min(D00, D10), min(D01, D11));

    const bool bOddW = ((PC.SrcWidth & 1u) != 0u) && (PC.SrcWidth > 1u);
    const bool bOddH = ((PC.SrcHeight & 1u) != 0u) && (PC.SrcHeight > 1u);

    if (bOddW)
    {
        const int X2 = min(BaseCoord.x + 2, MaxX);
        const float D20 = SrcTex.Load(int3(X2, Y0, 0)).r;
        const float D21 = SrcTex.Load(int3(X2, Y1, 0)).r;
        MinDepth = min(MinDepth, min(D20, D21));
    }

    if (bOddH)
    {
        const int Y2 = min(BaseCoord.y + 2, MaxY);
        const float D02 = SrcTex.Load(int3(X0, Y2, 0)).r;
        const float D12 = SrcTex.Load(int3(X1, Y2, 0)).r;
        MinDepth = min(MinDepth, min(D02, D12));
    }

    if (bOddW && bOddH)
    {
        const int X2 = min(BaseCoord.x + 2, MaxX);
        const int Y2 = min(BaseCoord.y + 2, MaxY);
        const float D22 = SrcTex.Load(int3(X2, Y2, 0)).r;
        MinDepth = min(MinDepth, D22);
    }

    DstTex[DispatchThreadID.xy] = MinDepth;
}

// =============================================================================
// CSMainFused: 融合多级 LDS 降采样 Pass (1 次调度写出 Mip 0 .. EvenMipSteps)
//   - 前置保证: SrcWidth 与 SrcHeight 均可被 2^EvenMipSteps 整除 (EvenMipSteps in [1..4])
//   - 示例: 1280x720 -> EvenMipSteps=4 -> 单 Pass 写出 Mip 0/1/2/3/4 (99.92% 像素)
//   - 示例:  960x540 -> EvenMipSteps=2 -> 单 Pass 写出 Mip 0/1/2
// =============================================================================
[numthreads(16, 16, 1)]
void CSMainFused(
    uint3 GroupID : SV_GroupID,
    uint3 GroupThreadID : SV_GroupThreadID,
    uint3 DispatchThreadID : SV_DispatchThreadID)
{
    const uint lx = GroupThreadID.x;
    const uint ly = GroupThreadID.y;
    const uint gx = DispatchThreadID.x;
    const uint gy = DispatchThreadID.y;

    // Step 0: 读取原始深度图并写出 Mip 0，同时存入 sDepthA[16][16]
    float Depth0 = 0.0;
    if (gx < PC.SrcWidth && gy < PC.SrcHeight)
    {
        Texture2D<float4> DepthTex = gTextures[NonUniformResourceIndex(PC.SrcTexBindlessId)];
        Depth0 = DepthTex.Load(int3(int2(gx, gy), 0)).r;
        gStorageImages[NonUniformResourceIndex(PC.DstStorageSlot0)][uint2(gx, gy)] = Depth0;
    }
    sDepthA[ly][lx] = Depth0;
    GroupMemoryBarrierWithGroupSync();

    // Step 1 (16x16 -> 8x8): 读 sDepthA，写 Mip 1 与 sDepthB[8][8]
    if (PC.EvenMipSteps >= 1u)
    {
        if (lx < 8u && ly < 8u)
        {
            const uint2 DstCoord = GroupID.xy * 8u + uint2(lx, ly);
            const uint StepW = PC.SrcWidth >> 1u;
            const uint StepH = PC.SrcHeight >> 1u;
            float D = 0.0;
            if (DstCoord.x < StepW && DstCoord.y < StepH)
            {
                const float D00 = sDepthA[ly * 2u     ][lx * 2u     ];
                const float D10 = sDepthA[ly * 2u     ][lx * 2u + 1u];
                const float D01 = sDepthA[ly * 2u + 1u][lx * 2u     ];
                const float D11 = sDepthA[ly * 2u + 1u][lx * 2u + 1u];
                D = min(min(D00, D10), min(D01, D11));
                gStorageImages[NonUniformResourceIndex(PC.DstStorageSlot1)][DstCoord] = D;
            }
            sDepthB[ly][lx] = D;
        }
        GroupMemoryBarrierWithGroupSync();
    }

    // Step 2 (8x8 -> 4x4): 读 sDepthB，写 Mip 2 与 sDepthA[4][4]
    if (PC.EvenMipSteps >= 2u)
    {
        if (lx < 4u && ly < 4u)
        {
            const uint2 DstCoord = GroupID.xy * 4u + uint2(lx, ly);
            const uint StepW = PC.SrcWidth >> 2u;
            const uint StepH = PC.SrcHeight >> 2u;
            float D = 0.0;
            if (DstCoord.x < StepW && DstCoord.y < StepH)
            {
                const float D00 = sDepthB[ly * 2u     ][lx * 2u     ];
                const float D10 = sDepthB[ly * 2u     ][lx * 2u + 1u];
                const float D01 = sDepthB[ly * 2u + 1u][lx * 2u     ];
                const float D11 = sDepthB[ly * 2u + 1u][lx * 2u + 1u];
                D = min(min(D00, D10), min(D01, D11));
                gStorageImages[NonUniformResourceIndex(PC.DstStorageSlot2)][DstCoord] = D;
            }
            sDepthA[ly][lx] = D;
        }
        GroupMemoryBarrierWithGroupSync();
    }

    // Step 3 (4x4 -> 2x2): 读 sDepthA，写 Mip 3 与 sDepthB[2][2]
    if (PC.EvenMipSteps >= 3u)
    {
        if (lx < 2u && ly < 2u)
        {
            const uint2 DstCoord = GroupID.xy * 2u + uint2(lx, ly);
            const uint StepW = PC.SrcWidth >> 3u;
            const uint StepH = PC.SrcHeight >> 3u;
            float D = 0.0;
            if (DstCoord.x < StepW && DstCoord.y < StepH)
            {
                const float D00 = sDepthA[ly * 2u     ][lx * 2u     ];
                const float D10 = sDepthA[ly * 2u     ][lx * 2u + 1u];
                const float D01 = sDepthA[ly * 2u + 1u][lx * 2u     ];
                const float D11 = sDepthA[ly * 2u + 1u][lx * 2u + 1u];
                D = min(min(D00, D10), min(D01, D11));
                gStorageImages[NonUniformResourceIndex(PC.DstStorageSlot3)][DstCoord] = D;
            }
            sDepthB[ly][lx] = D;
        }
        GroupMemoryBarrierWithGroupSync();
    }

    // Step 4 (2x2 -> 1x1): 读 sDepthB，写 Mip 4
    if (PC.EvenMipSteps >= 4u)
    {
        if (lx == 0u && ly == 0u)
        {
            const uint2 DstCoord = GroupID.xy;
            const uint StepW = PC.SrcWidth >> 4u;
            const uint StepH = PC.SrcHeight >> 4u;
            if (DstCoord.x < StepW && DstCoord.y < StepH)
            {
                const float D00 = sDepthB[0][0];
                const float D10 = sDepthB[0][1];
                const float D01 = sDepthB[1][0];
                const float D11 = sDepthB[1][1];
                const float D = min(min(D00, D10), min(D01, D11));
                gStorageImages[NonUniformResourceIndex(PC.DstStorageSlot4)][DstCoord] = D;
            }
        }
    }
}
