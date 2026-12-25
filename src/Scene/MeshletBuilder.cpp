#include "Scene/MeshletBuilder.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace
{
    // 为单个已构建完成的 Meshlet 计算精确局部包围球与 100% 保守背面法线圆锥
    void ComputeMeshletBounds(
        const FVertex* InVertices,
        uint32_t InGlobalVertexOffset,
        const uint32_t* InMeshletVerts,
        uint32_t InVertCount,
        const uint32_t* InPackedTris,
        uint32_t InTriCount,
        FGpuMeshlet& OutMeshlet)
    {
        // 1. 计算局部 AABB 中心与紧密局部包围球半径
        glm::vec3 BoundsMin(std::numeric_limits<float>::max());
        glm::vec3 BoundsMax(std::numeric_limits<float>::lowest());

        for (uint32_t i = 0; i < InVertCount; ++i)
        {
            const uint32_t LocalVertIdx = InMeshletVerts[i] - InGlobalVertexOffset;
            const glm::vec3& Pos = InVertices[LocalVertIdx].Position;
            BoundsMin = glm::min(BoundsMin, Pos);
            BoundsMax = glm::max(BoundsMax, Pos);
        }

        const glm::vec3 Center = 0.5f * (BoundsMin + BoundsMax);
        float MaxRadiusSq = 0.0f;
        for (uint32_t i = 0; i < InVertCount; ++i)
        {
            const uint32_t LocalVertIdx = InMeshletVerts[i] - InGlobalVertexOffset;
            const glm::vec3 Diff = InVertices[LocalVertIdx].Position - Center;
            MaxRadiusSq = std::max(MaxRadiusSq, glm::dot(Diff, Diff));
        }
        const float Radius = std::sqrt(MaxRadiusSq);
        OutMeshlet.BoundingSphere = glm::vec4(Center, Radius);

        // 2. 累加全部非退化三角形的朝外单位法线以确定法线圆锥主轴
        struct FTriPlane
        {
            glm::vec3 Normal;
            glm::vec3 P0;
            glm::vec3 P1;
            glm::vec3 P2;
        };

        std::vector<FTriPlane> TriPlanes;
        TriPlanes.reserve(InTriCount);
        glm::vec3 NormalSum(0.0f);

        for (uint32_t t = 0; t < InTriCount; ++t)
        {
            const uint32_t Packed = InPackedTris[t];
            const uint32_t I0 = Packed & 0xFFU;
            const uint32_t I1 = (Packed >> 8U) & 0xFFU;
            const uint32_t I2 = (Packed >> 16U) & 0xFFU;

            const glm::vec3& P0 = InVertices[InMeshletVerts[I0] - InGlobalVertexOffset].Position;
            const glm::vec3& P1 = InVertices[InMeshletVerts[I1] - InGlobalVertexOffset].Position;
            const glm::vec3& P2 = InVertices[InMeshletVerts[I2] - InGlobalVertexOffset].Position;

            const glm::vec3 Cross = glm::cross(P1 - P0, P2 - P0);
            const float CrossLen = glm::length(Cross);
            if (CrossLen > 1e-8f)
            {
                const glm::vec3 UnitN = Cross / CrossLen;
                TriPlanes.push_back({ UnitN, P0, P1, P2 });
                NormalSum += UnitN;
            }
        }

        const float SumLen = glm::length(NormalSum);
        if (TriPlanes.empty() || SumLen < 1e-5f)
        {
            // 退化或朝向完全分散的 Meshlet：ConeCutoff = 2.0f 表示禁用背面圆锥剔除
            OutMeshlet.ConeAxisAndPad = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
            OutMeshlet.ConeApexAndCutoff = glm::vec4(Center, 2.0f);
            return;
        }

        const glm::vec3 ConeAxis = NormalSum / SumLen;
        float MinDot = 1.0f;
        for (const FTriPlane& Plane : TriPlanes)
        {
            MinDot = std::min(MinDot, glm::dot(Plane.Normal, ConeAxis));
        }

        // 若法线张角过大（cos(alpha) <= 0.1），则放弃背面圆锥剔除以绝对避免误剔除
        if (MinDot <= 0.1f)
        {
            OutMeshlet.ConeAxisAndPad = glm::vec4(ConeAxis, 0.0f);
            OutMeshlet.ConeApexAndCutoff = glm::vec4(Center, 2.0f);
            return;
        }

        // 检查是否所有顶点与三角形严格共面（如立方体单个面、圆柱顶/底盖、地面），
        // 共面簇在任意正行列式非均匀缩放下仍严格保持平面单法线特性！
        bool bIsPlanar = (MinDot > 0.9999f);
        if (bIsPlanar)
        {
            for (uint32_t i = 0; i < InVertCount; ++i)
            {
                const uint32_t LocalVertIdx = InMeshletVerts[i] - InGlobalVertexOffset;
                const float PlaneDist = std::abs(glm::dot(InVertices[LocalVertIdx].Position - Center, ConeAxis));
                if (PlaneDist > 1e-4f)
                {
                    bIsPlanar = false;
                    break;
                }
            }
        }

        if (bIsPlanar)
        {
            OutMeshlet.ConeAxisAndPad = glm::vec4(ConeAxis, 1.0f); // w = 1.0 表示严格共面
            OutMeshlet.ConeApexAndCutoff = glm::vec4(Center, 0.001f);
            return;
        }

        // 精确 meshoptimizer 背面圆锥顶点 (ConeApex) 推导：
        // 选择 ConeApex = Center - ConeAxis * MaxApexOffset，使得对簇内全部三角形 t 均满足：
        //   dot(n_t, v_t - ConeApex) = dot(n_t, v_t - Center) + MaxApexOffset * dot(n_t, ConeAxis) >= 0
        // 由此当 dot(normalize(ConeApex - E), ConeAxis) > sin(alpha) 时，
        // 数学严格保证 dot(n_t, v_t - E) > 0（簇内所有三角形 100% 背面朝向，无半径膨胀损失！）
        float MaxApexOffset = 0.0f;
        for (const FTriPlane& Plane : TriPlanes)
        {
            const float AxisDot = glm::dot(Plane.Normal, ConeAxis);
            if (AxisDot > 1e-5f)
            {
                const float D0 = glm::dot(Center - Plane.P0, Plane.Normal);
                const float D1 = glm::dot(Center - Plane.P1, Plane.Normal);
                const float D2 = glm::dot(Center - Plane.P2, Plane.Normal);
                const float MaxPlaneD = std::max({ D0, D1, D2 });
                MaxApexOffset = std::max(MaxApexOffset, MaxPlaneD / AxisDot);
            }
        }

        const float SinAlpha = std::sqrt(std::max(0.0f, 1.0f - MinDot * MinDot));
        const float SafeCutoff = SinAlpha + 0.005f;
        if (SafeCutoff >= 0.995f)
        {
            OutMeshlet.ConeAxisAndPad = glm::vec4(ConeAxis, 0.0f);
            OutMeshlet.ConeApexAndCutoff = glm::vec4(Center, 2.0f);
            return;
        }

        const glm::vec3 ConeApex = Center - ConeAxis * MaxApexOffset;
        OutMeshlet.ConeAxisAndPad = glm::vec4(ConeAxis, 0.0f);
        OutMeshlet.ConeApexAndCutoff = glm::vec4(ConeApex, SafeCutoff);
    }
}

FMeshletBuildResult FMeshletBuilder::BuildMeshlets(
    const FVertex* InVertices,
    uint32_t InVertexCount,
    const uint32_t* InIndices,
    uint32_t InIndexCount,
    uint32_t InGlobalVertexOffset,
    std::vector<FGpuMeshlet>& OutMeshlets,
    std::vector<uint32_t>& OutMeshletVertices,
    std::vector<uint32_t>& OutMeshletTriangles)
{
    if (InVertices == nullptr || InIndices == nullptr || InVertexCount == 0U || InIndexCount < 3U)
    {
        throw std::runtime_error("错误：FMeshletBuilder::BuildMeshlets 接收到无效网格数据！");
    }

    const uint32_t TriCount = InIndexCount / 3U;
    const uint32_t StartMeshletOffset = static_cast<uint32_t>(OutMeshlets.size());

    // 快速路径：若整张网格本身已满足 <= 64 顶点且 <= 124 三角形（如地面平面或低模立方体），
    // 直接打包为单个高效 Meshlet，避免低模网格产生过多低占用率 Mesh 工作组
    if (InVertexCount <= MAX_MESHLET_VERTICES && TriCount <= MAX_MESHLET_TRIANGLES)
    {
        const uint32_t VertOffset = static_cast<uint32_t>(OutMeshletVertices.size());
        const uint32_t TriOffset = static_cast<uint32_t>(OutMeshletTriangles.size());

        std::vector<int32_t> LocalVertMap(InVertexCount, -1);
        uint32_t LocalVertCount = 0U;

        for (uint32_t t = 0; t < TriCount; ++t)
        {
            const uint32_t V[3] = {
                InIndices[t * 3U + 0U],
                InIndices[t * 3U + 1U],
                InIndices[t * 3U + 2U]
            };

            uint32_t LocalIdx[3] = { 0U, 0U, 0U };
            for (uint32_t k = 0; k < 3U; ++k)
            {
                if (LocalVertMap[V[k]] < 0)
                {
                    LocalVertMap[V[k]] = static_cast<int32_t>(LocalVertCount++);
                    OutMeshletVertices.push_back(InGlobalVertexOffset + V[k]);
                }
                LocalIdx[k] = static_cast<uint32_t>(LocalVertMap[V[k]]);
            }

            const uint32_t PackedTri =
                (LocalIdx[0] & 0xFFU) |
                ((LocalIdx[1] & 0xFFU) << 8U) |
                ((LocalIdx[2] & 0xFFU) << 16U);
            OutMeshletTriangles.push_back(PackedTri);
        }

        FGpuMeshlet Meshlet{};
        Meshlet.VertexOffset = VertOffset;
        Meshlet.TriangleOffset = TriOffset;
        Meshlet.VertexCount = LocalVertCount;
        Meshlet.TriangleCount = TriCount;

        ComputeMeshletBounds(
            InVertices,
            InGlobalVertexOffset,
            OutMeshletVertices.data() + VertOffset,
            LocalVertCount,
            OutMeshletTriangles.data() + TriOffset,
            TriCount,
            Meshlet);

        OutMeshlets.push_back(Meshlet);
        return { StartMeshletOffset, 1U };
    }

    // =========================================================================
    // 通用路径：空间连贯 + 法线相似性引导的贪心邻接三角形聚类
    // =========================================================================
    std::vector<glm::vec3> TriCentroids(TriCount, glm::vec3(0.0f));
    std::vector<glm::vec3> TriNormals(TriCount, glm::vec3(0.0f, 1.0f, 0.0f));
    std::vector<uint32_t> VertTriCounts(InVertexCount, 0U);

    glm::vec3 MeshBoundsMin(std::numeric_limits<float>::max());
    glm::vec3 MeshBoundsMax(std::numeric_limits<float>::lowest());
    for (uint32_t v = 0; v < InVertexCount; ++v)
    {
        MeshBoundsMin = glm::min(MeshBoundsMin, InVertices[v].Position);
        MeshBoundsMax = glm::max(MeshBoundsMax, InVertices[v].Position);
    }
    const float MeshScale = std::max(glm::length(MeshBoundsMax - MeshBoundsMin), 1e-4f);
    const float InvMeshScale = 1.0f / MeshScale;

    for (uint32_t t = 0; t < TriCount; ++t)
    {
        const uint32_t I0 = InIndices[t * 3U + 0U];
        const uint32_t I1 = InIndices[t * 3U + 1U];
        const uint32_t I2 = InIndices[t * 3U + 2U];

        const glm::vec3& P0 = InVertices[I0].Position;
        const glm::vec3& P1 = InVertices[I1].Position;
        const glm::vec3& P2 = InVertices[I2].Position;

        TriCentroids[t] = (P0 + P1 + P2) * (1.0f / 3.0f);

        const glm::vec3 Cross = glm::cross(P1 - P0, P2 - P0);
        const float Len = glm::length(Cross);
        TriNormals[t] = (Len > 1e-8f) ? (Cross / Len) : glm::vec3(0.0f, 1.0f, 0.0f);

        ++VertTriCounts[I0];
        ++VertTriCounts[I1];
        ++VertTriCounts[I2];
    }

    // 构建顶点 -> 邻接三角形 CSR 表
    std::vector<uint32_t> VertAdjOffset(InVertexCount + 1U, 0U);
    for (uint32_t v = 0; v < InVertexCount; ++v)
    {
        VertAdjOffset[v + 1U] = VertAdjOffset[v] + VertTriCounts[v];
    }

    std::vector<uint32_t> VertAdjTris(VertAdjOffset[InVertexCount], 0U);
    std::vector<uint32_t> VertAdjCursor = VertAdjOffset;
    for (uint32_t t = 0; t < TriCount; ++t)
    {
        VertAdjTris[VertAdjCursor[InIndices[t * 3U + 0U]]++] = t;
        VertAdjTris[VertAdjCursor[InIndices[t * 3U + 1U]]++] = t;
        VertAdjTris[VertAdjCursor[InIndices[t * 3U + 2U]]++] = t;
    }

    // 按空间位置（X/Y/Z 字典序）预排序种子优先级，保证各 Meshlet 空间连贯
    std::vector<uint32_t> SeedOrder(TriCount);
    for (uint32_t t = 0; t < TriCount; ++t)
    {
        SeedOrder[t] = t;
    }
    std::sort(SeedOrder.begin(), SeedOrder.end(), [&](uint32_t InA, uint32_t InB)
    {
        const glm::vec3& CA = TriCentroids[InA];
        const glm::vec3& CB = TriCentroids[InB];
        if (std::abs(CA.y - CB.y) > 1e-4f) return CA.y < CB.y;
        if (std::abs(CA.x - CB.x) > 1e-4f) return CA.x < CB.x;
        return CA.z < CB.z;
    });

    std::vector<uint8_t> TriEmitted(TriCount, 0U);
    std::vector<uint32_t> VertStamp(InVertexCount, 0U);
    std::vector<uint8_t> VertLocalIdx(InVertexCount, 0U);
    std::vector<uint32_t> CandidateStamp(TriCount, 0U);
    std::vector<uint32_t> BorderCandidates;
    BorderCandidates.reserve(256);

    uint32_t CurrentStamp = 1U;
    uint32_t CurrentCandStamp = 1U;
    uint32_t EmittedCount = 0U;
    uint32_t SeedCursor = 0U;

    std::vector<uint32_t> CurMeshletVerts;
    CurMeshletVerts.reserve(MAX_MESHLET_VERTICES);

    while (EmittedCount < TriCount)
    {
        while (SeedCursor < TriCount && TriEmitted[SeedOrder[SeedCursor]] != 0U)
        {
            ++SeedCursor;
        }
        if (SeedCursor >= TriCount)
        {
            break;
        }

        const uint32_t SeedTri = SeedOrder[SeedCursor];
        ++CurrentStamp;
        ++CurrentCandStamp;
        CurMeshletVerts.clear();
        BorderCandidates.clear();

        const uint32_t VertOffset = static_cast<uint32_t>(OutMeshletVertices.size());
        const uint32_t TriOffset = static_cast<uint32_t>(OutMeshletTriangles.size());
        uint32_t CurTriCount = 0U;
        glm::vec3 ClusterPosSum(0.0f);
        glm::vec3 ClusterNormalSum(0.0f);

        auto EmitTriangle = [&](uint32_t InTriIdx)
        {
            TriEmitted[InTriIdx] = 1U;
            ++EmittedCount;

            uint32_t LocalIdx[3] = { 0U, 0U, 0U };
            for (uint32_t k = 0; k < 3U; ++k)
            {
                const uint32_t V = InIndices[InTriIdx * 3U + k];
                if (VertStamp[V] != CurrentStamp)
                {
                    const uint32_t NewLocal = static_cast<uint32_t>(CurMeshletVerts.size());
                    VertStamp[V] = CurrentStamp;
                    VertLocalIdx[V] = static_cast<uint8_t>(NewLocal);
                    CurMeshletVerts.push_back(V);
                    OutMeshletVertices.push_back(InGlobalVertexOffset + V);

                    // 将该新顶点的所有未发射邻接三角形加入候选集
                    const uint32_t AdjBegin = VertAdjOffset[V];
                    const uint32_t AdjEnd = VertAdjOffset[V + 1U];
                    for (uint32_t a = AdjBegin; a < AdjEnd; ++a)
                    {
                        const uint32_t NeighTri = VertAdjTris[a];
                        if (TriEmitted[NeighTri] == 0U && CandidateStamp[NeighTri] != CurrentCandStamp)
                        {
                            CandidateStamp[NeighTri] = CurrentCandStamp;
                            BorderCandidates.push_back(NeighTri);
                        }
                    }
                }
                LocalIdx[k] = VertLocalIdx[V];
            }

            const uint32_t PackedTri =
                (LocalIdx[0] & 0xFFU) |
                ((LocalIdx[1] & 0xFFU) << 8U) |
                ((LocalIdx[2] & 0xFFU) << 16U);
            OutMeshletTriangles.push_back(PackedTri);

            ++CurTriCount;
            ClusterPosSum += TriCentroids[InTriIdx];
            ClusterNormalSum += TriNormals[InTriIdx];
        };

        // 先放入种子三角形
        EmitTriangle(SeedTri);

        // 贪心扩展：优先选择共享顶点多、空间靠近且法线一致的邻接三角形
        while (CurTriCount < MAX_MESHLET_TRIANGLES && CurMeshletVerts.size() <= MAX_MESHLET_VERTICES)
        {
            const glm::vec3 ClusterCenter = ClusterPosSum / static_cast<float>(CurTriCount);
            const float NormSumLen = glm::length(ClusterNormalSum);
            const glm::vec3 ClusterNormal = (NormSumLen > 1e-5f) ? (ClusterNormalSum / NormSumLen) : glm::vec3(0.0f, 1.0f, 0.0f);

            uint32_t BestTri = UINT32_MAX;
            float BestScore = std::numeric_limits<float>::max();

            // 扫描候选边界三角形，同步清理已发射条目
            size_t WriteIdx = 0;
            for (size_t i = 0; i < BorderCandidates.size(); ++i)
            {
                const uint32_t CandTri = BorderCandidates[i];
                if (TriEmitted[CandTri] != 0U)
                {
                    continue;
                }
                BorderCandidates[WriteIdx++] = CandTri;

                uint32_t NewVerts = 0U;
                for (uint32_t k = 0; k < 3U; ++k)
                {
                    if (VertStamp[InIndices[CandTri * 3U + k]] != CurrentStamp)
                    {
                        ++NewVerts;
                    }
                }

                if (CurMeshletVerts.size() + NewVerts > MAX_MESHLET_VERTICES)
                {
                    continue;
                }

                const float NormDot = glm::dot(TriNormals[CandTri], ClusterNormal);
                // 避免在法线锐折角处强行合并背向面（保留紧密背面圆锥）
                if (CurTriCount >= 8U && NormDot < 0.25f)
                {
                    continue;
                }

                const float DistNorm = glm::length(TriCentroids[CandTri] - ClusterCenter) * InvMeshScale;
                const float Score =
                    static_cast<float>(NewVerts) * 0.45f +
                    DistNorm * 1.6f +
                    (1.0f - NormDot) * 2.2f;

                if (Score < BestScore)
                {
                    BestScore = Score;
                    BestTri = CandTri;
                }
            }
            BorderCandidates.resize(WriteIdx);

            if (BestTri == UINT32_MAX)
            {
                break;
            }

            EmitTriangle(BestTri);
        }

        FGpuMeshlet Meshlet{};
        Meshlet.VertexOffset = VertOffset;
        Meshlet.TriangleOffset = TriOffset;
        Meshlet.VertexCount = static_cast<uint32_t>(CurMeshletVerts.size());
        Meshlet.TriangleCount = CurTriCount;

        ComputeMeshletBounds(
            InVertices,
            InGlobalVertexOffset,
            OutMeshletVertices.data() + VertOffset,
            Meshlet.VertexCount,
            OutMeshletTriangles.data() + TriOffset,
            Meshlet.TriangleCount,
            Meshlet);

        OutMeshlets.push_back(Meshlet);
    }

    const uint32_t MeshletCount = static_cast<uint32_t>(OutMeshlets.size()) - StartMeshletOffset;
    return { StartMeshletOffset, MeshletCount };
}
