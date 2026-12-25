// =============================================================================
// VisBufferWriteIndirect.hlsl - Stage 9 (Phase X-B) 64-Bit Visibility Buffer 几何写入着色器 (Indirect)
//   - 仅变换顶点位置至裁剪空间并输出 64-Bit VisBuffer (R32G32_UINT):
//       R = ((PassPhase == 2 ? 1 : 0) << 31) | ((InstanceId + 1) & 0x7FFFFFFF)  (0 表示天空背景)
//       G = SV_PrimitiveID & 0x7FFFFFFF                                         (bit 31 = 0 表示 Indirect 路径)
//   - 零纹理采样、零 TBN 计算、零光照求值，彻底消除 Overdraw PBR 着色浪费
// =============================================================================

static const uint64_t VERTEX_STRIDE_BYTES   = 48ULL;
static const uint64_t INSTANCE_STRIDE_BYTES = 176ULL;
static const uint64_t FRAME_VIEWPROJ_OFFSET = 128ULL;
static const uint64_t INST_MODEL_OFFSET     = 0ULL;

struct FBindlessPbrPushConstants
{
    uint64_t VertexBufferAddr;
    uint64_t FrameDataAddr;
    uint64_t InstanceBufferAddr;
    uint64_t MaterialBufferAddr;
    uint64_t VisibleIdBufferAddr;
    uint PassPhase;
    uint VizMode;
};

[[vk::push_constant]] FBindlessPbrPushConstants PC;

struct FVSOutput
{
    float4 ClipPos : SV_POSITION;
    nointerpolation uint EncodedInstance : TEXCOORD0;
};

float4 LoadMulMat4(uint64_t MatrixAddr, float4 Vec)
{
    const float4 Col0 = vk::RawBufferLoad<float4>(MatrixAddr + 0ULL,  16);
    const float4 Col1 = vk::RawBufferLoad<float4>(MatrixAddr + 16ULL, 16);
    const float4 Col2 = vk::RawBufferLoad<float4>(MatrixAddr + 32ULL, 16);
    const float4 Col3 = vk::RawBufferLoad<float4>(MatrixAddr + 48ULL, 16);
    return Col0 * Vec.x + Col1 * Vec.y + Col2 * Vec.z + Col3 * Vec.w;
}

FVSOutput VSMain(uint VertexID : SV_VertexID, uint InstanceID : SV_InstanceID)
{
    const uint PackedEntry = vk::RawBufferLoad<uint>(
        PC.VisibleIdBufferAddr + uint64_t(InstanceID) * 4ULL,
        4);
    const uint OriginalInstanceId = PackedEntry & 0x3FFFFFFFu;
    const uint LodLevel           = (PackedEntry >> 30u) & 0x3u;

    const uint64_t VertexAddr = PC.VertexBufferAddr + uint64_t(VertexID) * VERTEX_STRIDE_BYTES;
    const float4 PosU = vk::RawBufferLoad<float4>(VertexAddr + 0ULL, 16);

    const uint64_t InstAddr = PC.InstanceBufferAddr + uint64_t(OriginalInstanceId) * INSTANCE_STRIDE_BYTES;
    const float4 WorldPos = LoadMulMat4(InstAddr + INST_MODEL_OFFSET, float4(PosU.xyz, 1.0));
    const float4 ClipPos  = LoadMulMat4(PC.FrameDataAddr + FRAME_VIEWPROJ_OFFSET, WorldPos);

    // 统一 64-Bit VisBuffer R 编码: bit 31 = Phase2, bits 29..30 = LodLevel (0..3), bit 28 = bIsSwRasterized (0=HW), bits 0..27 = InstanceId + 1
    const uint PhaseBit = (PC.PassPhase == 2u) ? 0x80000000u : 0u;
    const uint LodBits  = (LodLevel & 0x3u) << 29u;

    FVSOutput Out;
    Out.ClipPos = ClipPos;
    Out.EncodedInstance = PhaseBit | LodBits | ((OriginalInstanceId + 1u) & 0x0FFFFFFFu);
    return Out;
}

uint2 PSMain(FVSOutput Input, uint PrimId : SV_PrimitiveID) : SV_TARGET
{
    return uint2(Input.EncodedInstance, PrimId & 0x7FFFFFFFu);
}
