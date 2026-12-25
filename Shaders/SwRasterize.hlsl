// =============================================================================
// SwRasterize.hlsl - Stage 14 Nanite 风格 64-Bit 原子计算软件光栅化器
//   - 双入口点编译:
//       CSClearSwVisBuffer (cs_6_6) -> SwRasterClear.comp.spv: 清零 ScreenWidth * ScreenHeight uint64_t 软光栅缓冲
//       CSMain             (cs_6_6) -> SwRasterize.comp.spv:   单工作组 64 线程光栅化 1 个微簇 Meshlet
//   - 256x (8-bit) 子像素定点捕捉 + 严格 Top-Left 填充规则，确保相邻三角形共享边零裂缝、零双写
//   - Reverse-Z IEEE-754 浮点深度存于高 32 位，单条 64-Bit InterlockedMax (OpAtomicUMax) 无锁保留最近片元
//   - 兼容 VK_EXT_descriptor_buffer 与 descriptorIndexing UpdateAfterBind 双模式 (Set 3 描述符别名)
// =============================================================================

static const uint64_t VERTEX_STRIDE_BYTES   = 48ULL;
static const uint64_t INSTANCE_STRIDE_BYTES = 176ULL;
static const uint64_t MESHLET_STRIDE_BYTES  = 64ULL;
static const uint64_t SW_WORK_STRIDE_BYTES  = 16ULL;

static const uint64_t FRAME_VIEWPROJ_OFFSET = 128ULL;
static const uint64_t INST_MODEL_OFFSET     = 0ULL;
static const uint64_t MESHLET_META_OFFSET   = 48ULL; // x=VertexOffset, y=TriangleOffset, z=VertexCount, w=TriangleCount

// FGpuCullStats 字节偏移 (严格 96 字节结构体)
static const uint STATS_SW_TRIANGLES_OFFSET = 88u;

// 全局 Bindless Set 3 描述符别名（同时支持 64-Bit 原子软光栅缓冲与 32-Bit 统计缓冲）
[[vk::binding(0, 3)]] RWStructuredBuffer<uint64_t> gStorageBuffersU64[];
[[vk::binding(0, 3)]] RWByteAddressBuffer gStorageBuffers[];

struct FSwRasterizePushConstants
{
    uint64_t VertexBufferAddr;
    uint64_t FrameDataAddr;
    uint64_t InstanceBufferAddr;
    uint64_t MeshletBufferAddr;
    uint64_t MeshletVertexBufferAddr;
    uint64_t MeshletTriangleBufferAddr;
    uint64_t SwWorkBufferAddr;
    uint SwVisBufBindlessId;
    uint StatsBufferBindlessId;
    uint ScreenWidth;
    uint ScreenHeight;
    uint MaxSwWorkItems;
    uint Pad0;
};

[[vk::push_constant]] FSwRasterizePushConstants PC;

struct FMat4Cols
{
    float4 C0;
    float4 C1;
    float4 C2;
    float4 C3;
};

FMat4Cols LoadMat4Cols(uint64_t MatrixAddr)
{
    FMat4Cols M;
    M.C0 = vk::RawBufferLoad<float4>(MatrixAddr + 0ULL,  16);
    M.C1 = vk::RawBufferLoad<float4>(MatrixAddr + 16ULL, 16);
    M.C2 = vk::RawBufferLoad<float4>(MatrixAddr + 32ULL, 16);
    M.C3 = vk::RawBufferLoad<float4>(MatrixAddr + 48ULL, 16);
    return M;
}

float4 MulMat4(FMat4Cols M, float4 Vec)
{
    return M.C0 * Vec.x + M.C1 * Vec.y + M.C2 * Vec.z + M.C3 * Vec.w;
}

// =============================================================================
// CSClearSwVisBuffer: 并行将 ScreenWidth * ScreenHeight 条 64-Bit 软光栅像素清零
// =============================================================================
[numthreads(256, 1, 1)]
void CSClearSwVisBuffer(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    const uint PixelIdx = DispatchThreadID.x;
    const uint TotalPixels = PC.ScreenWidth * PC.ScreenHeight;
    if (PixelIdx >= TotalPixels)
    {
        return;
    }

    gStorageBuffersU64[NonUniformResourceIndex(PC.SwVisBufBindlessId)][PixelIdx] = 0ULL;
}

// =============================================================================
// CSMain: 1 Workgroup (64 线程) 处理 1 条 FSwRasterWorkItem (<= 64 顶点, <= 124 三角形)
//   Phase 1: 64 线程并行通过 BDA 变换顶点至屏幕像素坐标并写入 LDS
//   Phase 2: 64 线程并行遍历三角形，执行 8-bit 子像素定点捕捉 + Top-Left 边方程 + 64-Bit 原子最大深度写入
// =============================================================================
groupshared float4 gScreenVerts[64]; // xy = 屏幕像素坐标, z = Reverse-Z NDC 深度, w = ClipW

[numthreads(64, 1, 1)]
void CSMain(
    uint3 GroupID : SV_GroupID,
    uint3 GroupThreadID : SV_GroupThreadID)
{
    const uint SwItemIdx = GroupID.x;
    if (SwItemIdx >= PC.MaxSwWorkItems)
    {
        return;
    }

    const uint Lane = GroupThreadID.x;
    const uint4 WorkItem = vk::RawBufferLoad<uint4>(
        PC.SwWorkBufferAddr + uint64_t(SwItemIdx) * SW_WORK_STRIDE_BYTES,
        16);

    const uint InstanceId = WorkItem.x;
    const uint MeshletId  = WorkItem.y;

    const uint64_t MeshletAddr = PC.MeshletBufferAddr + uint64_t(MeshletId) * MESHLET_STRIDE_BYTES;
    const uint4 MeshletMeta = vk::RawBufferLoad<uint4>(MeshletAddr + MESHLET_META_OFFSET, 16);

    const uint VertexOffset   = MeshletMeta.x;
    const uint TriangleOffset = MeshletMeta.y;
    const uint VertexCount    = MeshletMeta.z;
    const uint TriangleCount  = MeshletMeta.w;

    // -------------------------------------------------------------------------
    // Phase 1: 并行 BDA 顶点变换并缓存至 LDS (数学顺序与 HW VisBufferWriteMeshlet 严格一致)
    // -------------------------------------------------------------------------
    if (Lane < VertexCount)
    {
        const uint GlobalVertexIndex = vk::RawBufferLoad<uint>(
            PC.MeshletVertexBufferAddr + uint64_t(VertexOffset + Lane) * 4ULL,
            4);

        const uint64_t VertexAddr = PC.VertexBufferAddr + uint64_t(GlobalVertexIndex) * VERTEX_STRIDE_BYTES;
        const float4 PosU = vk::RawBufferLoad<float4>(VertexAddr + 0ULL, 16);

        const uint64_t InstAddr = PC.InstanceBufferAddr + uint64_t(InstanceId) * INSTANCE_STRIDE_BYTES;
        const FMat4Cols ModelMat    = LoadMat4Cols(InstAddr + INST_MODEL_OFFSET);
        const FMat4Cols ViewProjMat = LoadMat4Cols(PC.FrameDataAddr + FRAME_VIEWPROJ_OFFSET);

        const float4 WorldPos = MulMat4(ModelMat, float4(PosU.xyz, 1.0));
        const float4 ClipPos  = MulMat4(ViewProjMat, WorldPos);

        const float InvW = (ClipPos.w > 1e-6) ? (1.0 / ClipPos.w) : 0.0;
        const float ScreenX = (ClipPos.x * InvW * 0.5 + 0.5) * float(PC.ScreenWidth);
        const float ScreenY = (ClipPos.y * InvW * 0.5 + 0.5) * float(PC.ScreenHeight);
        const float DepthZ  = ClipPos.z * InvW;

        gScreenVerts[Lane] = float4(ScreenX, ScreenY, DepthZ, ClipPos.w);
    }

    GroupMemoryBarrierWithGroupSync();

    // -------------------------------------------------------------------------
    // Phase 2: 并行三角形建立 + 8-bit 子像素定点 Top-Left 扫描光栅化
    // -------------------------------------------------------------------------
    uint LocalRasterTris = 0u;
    const uint SwVisSlot = PC.SwVisBufBindlessId;
    const int MaxScreenX = int(PC.ScreenWidth) - 1;
    const int MaxScreenY = int(PC.ScreenHeight) - 1;

    for (uint TriIdx = Lane; TriIdx < TriangleCount; TriIdx += 64u)
    {
        const uint PackedTri = vk::RawBufferLoad<uint>(
            PC.MeshletTriangleBufferAddr + uint64_t(TriangleOffset + TriIdx) * 4ULL,
            4);
        const uint Local0 = PackedTri & 0xFFu;
        const uint Local1 = (PackedTri >> 8u) & 0xFFu;
        const uint Local2 = (PackedTri >> 16u) & 0xFFu;

        const float4 V0 = gScreenVerts[Local0];
        const float4 V1 = gScreenVerts[Local1];
        const float4 V2 = gScreenVerts[Local2];

        // 额外安全防护：跳过任意位于相机平面后的顶点（跨近平面簇已由 Task Shader 路由至 HW）
        if (V0.w <= 1e-6 || V1.w <= 1e-6 || V2.w <= 1e-6)
        {
            continue;
        }

        // 8-bit (256x) 子像素定点捕捉，精确对齐硬件子像素光栅化网格
        const int2 P0 = int2(floor(V0.xy * 256.0 + 0.5));
        const int2 P1 = int2(floor(V1.xy * 256.0 + 0.5));
        const int2 P2 = int2(floor(V2.xy * 256.0 + 0.5));

        const int2 d01 = P1 - P0;
        const int2 d12 = P2 - P1;
        const int2 d20 = P0 - P2;

        // Vulkan Y-Down 帧缓冲坐标系下 FrontFace=CCW 的正面三角形满足 Area2 > 0
        const int64_t Area2 =
            int64_t(d01.y) * int64_t(P2.x - P0.x) -
            int64_t(d01.x) * int64_t(P2.y - P0.y);
        if (Area2 <= 0LL)
        {
            continue;
        }

        // 像素中心 (px + 0.5, py + 0.5) 对应的精确包围盒，直接剔除落于像素中心间隙的亚像素微三角形
        const int MinSubX = min(P0.x, min(P1.x, P2.x));
        const int MaxSubX = max(P0.x, max(P1.x, P2.x));
        const int MinSubY = min(P0.y, min(P1.y, P2.y));
        const int MaxSubY = max(P0.y, max(P1.y, P2.y));

        const int MinX = max((MinSubX + 127) >> 8, 0);
        const int MaxX = min((MaxSubX - 128) >> 8, MaxScreenX);
        const int MinY = max((MinSubY + 127) >> 8, 0);
        const int MaxY = min((MaxSubY - 128) >> 8, MaxScreenY);

        if (MinX > MaxX || MinY > MaxY)
        {
            continue;
        }

        const int BboxW = MaxX - MinX + 1;
        const int BboxH = MaxY - MinY + 1;
        if (BboxW * BboxH > 16384)
        {
            continue;
        }

        // Top-Left 填充规则偏置（Y-Down 坐标系 CCW 边 A->B: Left 边 d.y > 0, Top 边 d.y == 0 && d.x < 0）
        const int64_t Bias01 = ((d01.y > 0) || (d01.y == 0 && d01.x < 0)) ? 0LL : -1LL;
        const int64_t Bias12 = ((d12.y > 0) || (d12.y == 0 && d12.x < 0)) ? 0LL : -1LL;
        const int64_t Bias20 = ((d20.y > 0) || (d20.y == 0 && d20.x < 0)) ? 0LL : -1LL;

        const int StartX = (MinX << 8) + 128;
        const int StartY = (MinY << 8) + 128;

        const int64_t E01_Unbiased = int64_t(d01.y) * int64_t(StartX - P0.x) - int64_t(d01.x) * int64_t(StartY - P0.y);
        const int64_t E12_Unbiased = int64_t(d12.y) * int64_t(StartX - P1.x) - int64_t(d12.x) * int64_t(StartY - P1.y);
        const int64_t E20_Unbiased = int64_t(d20.y) * int64_t(StartX - P2.x) - int64_t(d20.x) * int64_t(StartY - P2.y);

        int64_t E01_Row = E01_Unbiased + Bias01;
        int64_t E12_Row = E12_Unbiased + Bias12;
        int64_t E20_Row = E20_Unbiased + Bias20;

        const int64_t StepX_01 = int64_t(d01.y) * 256LL;
        const int64_t StepY_01 = -int64_t(d01.x) * 256LL;
        const int64_t StepX_12 = int64_t(d12.y) * 256LL;
        const int64_t StepY_12 = -int64_t(d12.x) * 256LL;
        const int64_t StepX_20 = int64_t(d20.y) * 256LL;
        const int64_t StepY_20 = -int64_t(d20.x) * 256LL;

        // 屏幕空间仿射深度平面方程（透视投影下 NDC Z 在屏幕空间严格线性，无需 1/w 校正）
        const float InvArea2 = 1.0 / float(Area2);
        const float D0 = V0.z;
        const float D1 = V1.z;
        const float D2 = V2.z;
        const float dD0 = D0 - D2;
        const float dD1 = D1 - D2;

        float D_Row = D2 + (float(E12_Unbiased) * dD0 + float(E20_Unbiased) * dD1) * InvArea2;
        const float dD_dx = (float(StepX_12) * dD0 + float(StepX_20) * dD1) * InvArea2;
        const float dD_dy = (float(StepY_12) * dD0 + float(StepY_20) * dD1) * InvArea2;

        // 低 32 位打包: bits 7..31 = SwItemIdx + 1, bits 0..6 = LocalTriIdx (0..123)
        const uint64_t PayloadLow32 = uint64_t(((SwItemIdx + 1u) << 7u) | (TriIdx & 0x7Fu));
        ++LocalRasterTris;

        for (int py = MinY; py <= MaxY; ++py)
        {
            int64_t E01 = E01_Row;
            int64_t E12 = E12_Row;
            int64_t E20 = E20_Row;
            float D = D_Row;
            const uint RowBase = uint(py) * PC.ScreenWidth;

            for (int px = MinX; px <= MaxX; ++px)
            {
                if ((E01 | E12 | E20) >= 0LL)
                {
                    if (D > 0.0 && D <= 1.0)
                    {
                        const uint64_t Packed64 = (uint64_t(asuint(D)) << 32ULL) | PayloadLow32;
                        const uint PixelIdx = RowBase + uint(px);
                        if (Packed64 > gStorageBuffersU64[NonUniformResourceIndex(SwVisSlot)][PixelIdx])
                        {
                            InterlockedMax(gStorageBuffersU64[NonUniformResourceIndex(SwVisSlot)][PixelIdx], Packed64);
                        }
                    }
                }

                E01 += StepX_01;
                E12 += StepX_12;
                E20 += StepX_20;
                D += dD_dx;
            }

            E01_Row += StepY_01;
            E12_Row += StepY_12;
            E20_Row += StepY_20;
            D_Row += dD_dy;
        }
    }

    // Wave 级聚合累加实际光栅化三角形计数至 FGpuCullStats::SwTrianglesRasterized (Byte 88)
    const uint WaveRasterTris = WaveActiveSum(LocalRasterTris);
    if (WaveRasterTris > 0u && WaveIsFirstLane())
    {
        uint PrevVal = 0u;
        gStorageBuffers[NonUniformResourceIndex(PC.StatsBufferBindlessId)].InterlockedAdd(
            STATS_SW_TRIANGLES_OFFSET,
            WaveRasterTris,
            PrevVal);
    }
}
