// =============================================================================
// ShadowDepth.hlsl - Stage 10 (Phase X-C) 纯顶点深度光栅化着色器 (无 Fragment Shader)
//   - 通过 SV_InstanceID 查表 ShadowVisibleIdBuffer -> BDA 拉取顶点位置与实例矩阵
//   - 使用对应级联的 LightViewProj[CascadeIndex] 直接输出 Standard-Z [0..1] 深度
// =============================================================================

static const uint64_t VERTEX_STRIDE_BYTES   = 48ULL;
static const uint64_t INSTANCE_STRIDE_BYTES = 176ULL;
static const uint64_t INST_MODEL_OFFSET     = 0ULL;
static const uint64_t MAT4_STRIDE_BYTES     = 64ULL;

struct FShadowDepthPushConstants
{
    uint64_t VertexBufferAddr;
    uint64_t InstanceBufferAddr;
    uint64_t ShadowDataAddr;
    uint64_t VisibleIdBufferAddr;
    uint CascadeIndex;
    uint Pad0;
};

[[vk::push_constant]] FShadowDepthPushConstants PC;

float4 LoadMulMat4(uint64_t MatrixAddr, float4 Vec)
{
    const float4 Col0 = vk::RawBufferLoad<float4>(MatrixAddr + 0ULL,  16);
    const float4 Col1 = vk::RawBufferLoad<float4>(MatrixAddr + 16ULL, 16);
    const float4 Col2 = vk::RawBufferLoad<float4>(MatrixAddr + 32ULL, 16);
    const float4 Col3 = vk::RawBufferLoad<float4>(MatrixAddr + 48ULL, 16);
    return Col0 * Vec.x + Col1 * Vec.y + Col2 * Vec.z + Col3 * Vec.w;
}

float4 VSMain(uint VertexID : SV_VertexID, uint InstanceID : SV_InstanceID) : SV_POSITION
{
    const uint PackedEntry = vk::RawBufferLoad<uint>(
        PC.VisibleIdBufferAddr + uint64_t(InstanceID) * 4ULL,
        4);
    const uint OriginalInstanceId = PackedEntry & 0x3FFFFFFFu;

    const uint64_t VertexAddr = PC.VertexBufferAddr + uint64_t(VertexID) * VERTEX_STRIDE_BYTES;
    const float3 LocalPos = vk::RawBufferLoad<float4>(VertexAddr + 0ULL, 16).xyz;

    const uint64_t InstAddr = PC.InstanceBufferAddr + uint64_t(OriginalInstanceId) * INSTANCE_STRIDE_BYTES;
    const float4 WorldPos = LoadMulMat4(InstAddr + INST_MODEL_OFFSET, float4(LocalPos, 1.0));

    const uint64_t LightVPAddr = PC.ShadowDataAddr + uint64_t(PC.CascadeIndex) * MAT4_STRIDE_BYTES;
    return LoadMulMat4(LightVPAddr, WorldPos);
}
