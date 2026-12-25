// =============================================================================
// HybridResolve.hlsl - Stage 14 软光栅 64-Bit VisBuffer -> 硬件 VisBuffer + Reverse-Z Depth 合并着色器
//   - 全屏单三角形绘制 (SV_VertexID = 0..2)，使用 LoadOp::Load + Reverse-Z GreaterOrEqual 硬件深度测试
//   - 若 SwVisBuffer[Pixel] == 0ULL 则 discard，完全保留 HW VisBuffer 与 HW Depth
//   - 否则解包 SwDepth + SwWorkItem，设置 bit 28 (bIsSwRasterized = 1) 输出至 R32G32_UINT 与 SV_Depth
// =============================================================================

static const uint64_t SW_WORK_STRIDE_BYTES = 16ULL;

[[vk::binding(0, 3)]] StructuredBuffer<uint64_t> gStorageBuffersU64[];

struct FHybridResolvePushConstants
{
    uint64_t SwWorkBufferAddr;
    uint SwVisBufBindlessId;
    uint ScreenWidth;
    uint ScreenHeight;
    uint MaxSwWorkItems;
};

[[vk::push_constant]] FHybridResolvePushConstants PC;

struct FVSOutput
{
    float4 Position : SV_POSITION;
};

struct FPSOutput
{
    uint2 VisData : SV_TARGET;
    float Depth   : SV_Depth;
};

FVSOutput VSMain(uint VertexID : SV_VertexID)
{
    FVSOutput Out;
    const float2 UV = float2((VertexID << 1u) & 2u, VertexID & 2u);
    Out.Position = float4(UV * 2.0 - 1.0, 0.0, 1.0);
    return Out;
}

FPSOutput PSMain(FVSOutput Input)
{
    FPSOutput Out;
    Out.VisData = uint2(0u, 0u);
    Out.Depth = 0.0;

    const uint PixelX = uint(Input.Position.x);
    const uint PixelY = uint(Input.Position.y);
    if (PixelX >= PC.ScreenWidth || PixelY >= PC.ScreenHeight)
    {
        discard;
        return Out;
    }

    const uint PixelIdx = PixelY * PC.ScreenWidth + PixelX;
    const uint64_t SwPacked = gStorageBuffersU64[NonUniformResourceIndex(PC.SwVisBufBindlessId)][PixelIdx];
    if (SwPacked == 0ULL)
    {
        discard;
        return Out;
    }

    const float SwDepth = asfloat(uint(SwPacked >> 32ULL));
    const uint Low32 = uint(SwPacked & 0xFFFFFFFFULL);
    const uint RawItemPlus1 = Low32 >> 7u;
    const uint LocalTriIdx = Low32 & 0x7Fu;

    if (RawItemPlus1 == 0u || (RawItemPlus1 - 1u) >= PC.MaxSwWorkItems)
    {
        discard;
        return Out;
    }

    const uint SwItemIdx = RawItemPlus1 - 1u;
    const uint4 WorkItem = vk::RawBufferLoad<uint4>(
        PC.SwWorkBufferAddr + uint64_t(SwItemIdx) * SW_WORK_STRIDE_BYTES,
        16);

    const uint InstanceId = WorkItem.x;
    const uint MeshletId  = WorkItem.y;
    const uint LodLevel   = WorkItem.z & 0x3u;
    const uint PassPhase  = WorkItem.w;

    // 统一 64-Bit VisBuffer R 编码:
    //   bit 31 = Phase2, bits 29..30 = LodLevel, bit 28 = bIsSwRasterized (1=SW), bits 0..27 = InstanceId + 1
    const uint PhaseBit = (PassPhase == 2u) ? 0x80000000u : 0u;
    const uint LodBits  = (LodLevel & 0x3u) << 29u;
    const uint SwBit    = 0x10000000u;

    Out.VisData = uint2(
        PhaseBit | LodBits | SwBit | ((InstanceId + 1u) & 0x0FFFFFFFu),
        0x80000000u | ((MeshletId & 0x7FFFFFu) << 8u) | (LocalTriIdx & 0xFFu));
    Out.Depth = SwDepth;
    return Out;
}
