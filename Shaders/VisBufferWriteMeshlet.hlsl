// =============================================================================
// VisBufferWriteMeshlet.hlsl - Stage 9 (Phase X-B) 64-Bit Visibility Buffer 几何写入着色器 (Mesh Shader)
//   - 直接复用 MeshletPbr.task.spv (ASMain 逐 Meshlet 视锥/背面圆锥/Hi-Z 剔除)
//   - MSMain 仅输出 ClipPos (16 B/vertex) 与逐图元 64-Bit VisBuffer 编码 (R32G32_UINT):
//       R = ((PassPhase == 2 ? 1 : 0) << 31) | ((InstanceId + 1) & 0x7FFFFFFF)
//       G = (1 << 31) | ((MeshletId & 0x7FFFFF) << 8) | (LocalTriIdx & 0xFF)
//   - PSMain 零纹理采样、零 TBN、零光照，直接透传 64-Bit VisData
// =============================================================================

static const uint64_t VERTEX_STRIDE_BYTES   = 48ULL;
static const uint64_t INSTANCE_STRIDE_BYTES = 176ULL;
static const uint64_t MESHLET_STRIDE_BYTES  = 64ULL;

static const uint64_t FRAME_VIEWPROJ_OFFSET = 128ULL;
static const uint64_t INST_MODEL_OFFSET     = 0ULL;
static const uint64_t MESHLET_META_OFFSET   = 48ULL; // x=VertexOffset, y=TriangleOffset, z=VertexCount, w=TriangleCount

struct FMeshletPbrPushConstants
{
    uint64_t VertexBufferAddr;
    uint64_t FrameDataAddr;
    uint64_t InstanceBufferAddr;
    uint64_t MaterialBufferAddr;
    uint64_t MeshletBufferAddr;
    uint64_t MeshletVertexBufferAddr;
    uint64_t MeshletTriangleBufferAddr;
    uint64_t TaskWorkBufferAddr;
    uint StatsBufferBindlessId;
    uint HiZTexBindlessId;
    uint HiZSamplerBindlessId;
    uint PassPhase;
    uint VizMode;
    uint MeshletCullFlags;
    uint64_t SwWorkBufferAddr;
    uint SwCmdBufBindlessId;
    float SwRasterThresholdPx;
    uint MaxSwWorkItems;
    uint bEnableHybridRouting;
};

[[vk::push_constant]] FMeshletPbrPushConstants PC;

// 与 MeshletPbr.hlsl ASMain 严格一致的 Task -> Mesh 负载
struct FMeshletPayload
{
    uint InstanceId;
    uint MeshletIds[32];
};

// 极简逐顶点输出：仅保留 SV_POSITION (16 B/vertex)，大幅降低 Mesh Shader 共享输出带宽
struct FMSVertexOut
{
    float4 ClipPos : SV_POSITION;
};

// 逐图元 64-Bit Visibility Buffer 编码载荷
struct FMSPrimOut
{
    nointerpolation uint2 VisData : TEXCOORD0;
};

float4 LoadMulMat4(uint64_t MatrixAddr, float4 Vec)
{
    const float4 Col0 = vk::RawBufferLoad<float4>(MatrixAddr + 0ULL,  16);
    const float4 Col1 = vk::RawBufferLoad<float4>(MatrixAddr + 16ULL, 16);
    const float4 Col2 = vk::RawBufferLoad<float4>(MatrixAddr + 32ULL, 16);
    const float4 Col3 = vk::RawBufferLoad<float4>(MatrixAddr + 48ULL, 16);
    return Col0 * Vec.x + Col1 * Vec.y + Col2 * Vec.z + Col3 * Vec.w;
}

[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void MSMain(
    uint3 GroupID : SV_GroupID,
    uint3 GroupThreadID : SV_GroupThreadID,
    in payload FMeshletPayload Payload,
    out vertices FMSVertexOut OutVertices[64],
    out indices uint3 OutIndices[124],
    out primitives FMSPrimOut OutPrimitives[124])
{
    const uint Lane = GroupThreadID.x;
    const uint InstanceId = Payload.InstanceId & 0x3FFFFFFFu;
    const uint LodLevel   = (Payload.InstanceId >> 30u) & 0x3u;
    const uint MeshletId  = Payload.MeshletIds[GroupID.x];

    const uint64_t MeshletAddr = PC.MeshletBufferAddr + uint64_t(MeshletId) * MESHLET_STRIDE_BYTES;
    const uint4 MeshletMeta = vk::RawBufferLoad<uint4>(MeshletAddr + MESHLET_META_OFFSET, 16);

    const uint VertexOffset   = MeshletMeta.x;
    const uint TriangleOffset = MeshletMeta.y;
    const uint VertexCount    = MeshletMeta.z;
    const uint TriangleCount  = MeshletMeta.w;

    SetMeshOutputCounts(VertexCount, TriangleCount);

    // 1. 并行 BDA 拉取并仅变换顶点位置至裁剪空间（数学顺序与 BindlessPbr / MeshletPbr 严格一致）
    if (Lane < VertexCount)
    {
        const uint GlobalVertexIndex = vk::RawBufferLoad<uint>(
            PC.MeshletVertexBufferAddr + uint64_t(VertexOffset + Lane) * 4ULL,
            4);

        const uint64_t VertexAddr = PC.VertexBufferAddr + uint64_t(GlobalVertexIndex) * VERTEX_STRIDE_BYTES;
        const float4 PosU = vk::RawBufferLoad<float4>(VertexAddr + 0ULL, 16);

        const uint64_t InstAddr = PC.InstanceBufferAddr + uint64_t(InstanceId) * INSTANCE_STRIDE_BYTES;
        const float4 WorldPos = LoadMulMat4(InstAddr + INST_MODEL_OFFSET, float4(PosU.xyz, 1.0));
        const float4 ClipPos  = LoadMulMat4(PC.FrameDataAddr + FRAME_VIEWPROJ_OFFSET, WorldPos);

        FMSVertexOut VOut;
        VOut.ClipPos = ClipPos;
        OutVertices[Lane] = VOut;
    }

    // 2. 并行解包三角形索引并写入逐图元 64-Bit VisData
    //    统一 R 编码: bit 31 = Phase2, bits 29..30 = LodLevel (0..3), bit 28 = bIsSwRasterized (0=HW), bits 0..27 = InstanceId + 1
    const uint PhaseBit = (PC.PassPhase == 2u) ? 0x80000000u : 0u;
    const uint LodBits  = (LodLevel & 0x3u) << 29u;
    const uint EncodedInstance = PhaseBit | LodBits | ((InstanceId + 1u) & 0x0FFFFFFFu);
    const uint MeshletTriPrefix = 0x80000000u | ((MeshletId & 0x7FFFFFu) << 8u);

    for (uint TriIdx = Lane; TriIdx < TriangleCount; TriIdx += 64u)
    {
        const uint PackedTri = vk::RawBufferLoad<uint>(
            PC.MeshletTriangleBufferAddr + uint64_t(TriangleOffset + TriIdx) * 4ULL,
            4);
        OutIndices[TriIdx] = uint3(
            PackedTri & 0xFFu,
            (PackedTri >> 8u) & 0xFFu,
            (PackedTri >> 16u) & 0xFFu);

        FMSPrimOut POut;
        POut.VisData = uint2(EncodedInstance, MeshletTriPrefix | (TriIdx & 0xFFu));
        OutPrimitives[TriIdx] = POut;
    }
}

[[vk::ext_extension("SPV_EXT_mesh_shader")]]
[[vk::ext_capability(5283)]]
uint2 PSMain(
    [[vk::ext_decorate(5271)]] nointerpolation uint2 PrimVisData : TEXCOORD0) : SV_TARGET
{
    return PrimVisData;
}
