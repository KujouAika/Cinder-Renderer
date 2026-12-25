#include "Scene/BinaryMeshAsset.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

namespace
{
    struct FBakeTriangle
    {
        glm::vec3 A;
        glm::vec3 B;
        glm::vec3 C;
        glm::vec3 EdgeAB;
        glm::vec3 EdgeAC;
        glm::vec3 FaceNormal;
        glm::vec3 BoundsMin;
        glm::vec3 BoundsMax;
        glm::vec3 Centroid;
    };

    // 轻量级扁平二叉 BVH 节点（加速点到三角形最近距离与射线奇偶性查询）
    struct FBakeBvhNode
    {
        glm::vec3 BoundsMin = glm::vec3(std::numeric_limits<float>::max());
        glm::vec3 BoundsMax = glm::vec3(std::numeric_limits<float>::lowest());
        uint32_t LeftOrFirst = 0; // TriCount == 0 时为左子节点索引，否则为三角形索引表起始位置
        uint32_t TriCount = 0;
    };

    void BuildBakeBvh(
        const std::vector<FBakeTriangle>& InTriangles,
        std::vector<uint32_t>& OutTriIndices,
        std::vector<FBakeBvhNode>& OutNodes)
    {
        OutTriIndices.resize(InTriangles.size());
        for (uint32_t i = 0; i < static_cast<uint32_t>(InTriangles.size()); ++i)
        {
            OutTriIndices[i] = i;
        }
        OutNodes.clear();
        OutNodes.reserve(InTriangles.size() * 2U);

        if (InTriangles.empty())
        {
            return;
        }

        FBakeBvhNode Root{};
        Root.LeftOrFirst = 0U;
        Root.TriCount = static_cast<uint32_t>(InTriangles.size());
        OutNodes.push_back(Root);

        auto UpdateBounds = [&](uint32_t InNodeIdx)
        {
            FBakeBvhNode& Node = OutNodes[InNodeIdx];
            glm::vec3 BMin(std::numeric_limits<float>::max());
            glm::vec3 BMax(std::numeric_limits<float>::lowest());
            for (uint32_t i = 0; i < Node.TriCount; ++i)
            {
                const FBakeTriangle& Tri = InTriangles[OutTriIndices[Node.LeftOrFirst + i]];
                BMin = glm::min(BMin, Tri.BoundsMin);
                BMax = glm::max(BMax, Tri.BoundsMax);
            }
            Node.BoundsMin = BMin;
            Node.BoundsMax = BMax;
        };

        UpdateBounds(0U);

        std::vector<uint32_t> BuildStack;
        BuildStack.reserve(64);
        BuildStack.push_back(0U);

        while (!BuildStack.empty())
        {
            const uint32_t NodeIdx = BuildStack.back();
            BuildStack.pop_back();

            const uint32_t First = OutNodes[NodeIdx].LeftOrFirst;
            const uint32_t Count = OutNodes[NodeIdx].TriCount;
            if (Count <= 6U)
            {
                continue;
            }

            // 沿质心包围盒最长轴中点划分
            glm::vec3 CMin(std::numeric_limits<float>::max());
            glm::vec3 CMax(std::numeric_limits<float>::lowest());
            for (uint32_t i = 0; i < Count; ++i)
            {
                const glm::vec3& C = InTriangles[OutTriIndices[First + i]].Centroid;
                CMin = glm::min(CMin, C);
                CMax = glm::max(CMax, C);
            }
            const glm::vec3 CExtent = CMax - CMin;
            int Axis = 0;
            if (CExtent.y > CExtent.x) Axis = 1;
            if (CExtent.z > CExtent[Axis]) Axis = 2;
            if (CExtent[Axis] < 1e-6f)
            {
                continue;
            }

            const float SplitPos = 0.5f * (CMin[Axis] + CMax[Axis]);
            auto MidIt = std::partition(
                OutTriIndices.begin() + static_cast<std::ptrdiff_t>(First),
                OutTriIndices.begin() + static_cast<std::ptrdiff_t>(First + Count),
                [&](uint32_t InTriIdx)
                {
                    return InTriangles[InTriIdx].Centroid[Axis] < SplitPos;
                });

            uint32_t LeftCount = static_cast<uint32_t>(
                MidIt - (OutTriIndices.begin() + static_cast<std::ptrdiff_t>(First)));
            if (LeftCount == 0U || LeftCount == Count)
            {
                LeftCount = Count / 2U;
            }

            const uint32_t LeftIdx = static_cast<uint32_t>(OutNodes.size());
            FBakeBvhNode LeftNode{};
            LeftNode.LeftOrFirst = First;
            LeftNode.TriCount = LeftCount;
            FBakeBvhNode RightNode{};
            RightNode.LeftOrFirst = First + LeftCount;
            RightNode.TriCount = Count - LeftCount;

            OutNodes.push_back(LeftNode);
            OutNodes.push_back(RightNode);

            OutNodes[NodeIdx].LeftOrFirst = LeftIdx;
            OutNodes[NodeIdx].TriCount = 0U;

            UpdateBounds(LeftIdx);
            UpdateBounds(LeftIdx + 1U);

            BuildStack.push_back(LeftIdx);
            BuildStack.push_back(LeftIdx + 1U);
        }
    }

    // 点到轴对齐包围盒的精确平方距离（用于跳过不可能更近的远端三角形）
    float SquaredDistPointAabb(const glm::vec3& InPoint, const glm::vec3& InMin, const glm::vec3& InMax)
    {
        float DistSq = 0.0f;
        for (int Axis = 0; Axis < 3; ++Axis)
        {
            const float V = InPoint[Axis];
            if (V < InMin[Axis])
            {
                const float D = InMin[Axis] - V;
                DistSq += D * D;
            }
            else if (V > InMax[Axis])
            {
                const float D = V - InMax[Axis];
                DistSq += D * D;
            }
        }
        return DistSq;
    }

    // Christer Ericson, Real-Time Collision Detection (5.1.5): 点到三角形最近点精确求解
    glm::vec3 ClosestPointOnTriangle(
        const glm::vec3& InP,
        const glm::vec3& InA,
        const glm::vec3& InB,
        const glm::vec3& InC)
    {
        const glm::vec3 Ab = InB - InA;
        const glm::vec3 Ac = InC - InA;
        const glm::vec3 Ap = InP - InA;

        const float D1 = glm::dot(Ab, Ap);
        const float D2 = glm::dot(Ac, Ap);
        if (D1 <= 0.0f && D2 <= 0.0f)
        {
            return InA; // 顶点 A 区域
        }

        const glm::vec3 Bp = InP - InB;
        const float D3 = glm::dot(Ab, Bp);
        const float D4 = glm::dot(Ac, Bp);
        if (D3 >= 0.0f && D4 <= D3)
        {
            return InB; // 顶点 B 区域
        }

        const float Vc = D1 * D4 - D3 * D2;
        if (Vc <= 0.0f && D1 >= 0.0f && D3 <= 0.0f)
        {
            const float V = D1 / (D1 - D3);
            return InA + V * Ab; // 边 AB 区域
        }

        const glm::vec3 Cp = InP - InC;
        const float D5 = glm::dot(Ab, Cp);
        const float D6 = glm::dot(Ac, Cp);
        if (D6 >= 0.0f && D5 <= D6)
        {
            return InC; // 顶点 C 区域
        }

        const float Vb = D5 * D2 - D1 * D6;
        if (Vb <= 0.0f && D2 >= 0.0f && D6 <= 0.0f)
        {
            const float W = D2 / (D2 - D6);
            return InA + W * Ac; // 边 AC 区域
        }

        const float Va = D3 * D6 - D5 * D4;
        if (Va <= 0.0f && (D4 - D3) >= 0.0f && (D5 - D6) >= 0.0f)
        {
            const float W = (D4 - D3) / ((D4 - D3) + (D5 - D6));
            return InB + W * (InC - InB); // 边 BC 区域
        }

        // 三角形内部区域
        const float Denom = 1.0f / (Va + Vb + Vc);
        const float V = Vb * Denom;
        const float W = Vc * Denom;
        return InA + Ab * V + Ac * W;
    }

    // 射线与 AABB 相交快检（slab 方法）
    bool RayIntersectsAabb(
        const glm::vec3& InOrigin,
        const glm::vec3& InInvDir,
        const glm::vec3& InMin,
        const glm::vec3& InMax)
    {
        float TMin = 0.0f;
        float TMax = std::numeric_limits<float>::max();
        for (int Axis = 0; Axis < 3; ++Axis)
        {
            const float T0 = (InMin[Axis] - InOrigin[Axis]) * InInvDir[Axis];
            const float T1 = (InMax[Axis] - InOrigin[Axis]) * InInvDir[Axis];
            const float TNear = std::min(T0, T1);
            const float TFar = std::max(T0, T1);
            TMin = std::max(TMin, TNear);
            TMax = std::min(TMax, TFar);
            if (TMax < TMin)
            {
                return false;
            }
        }
        return TMax >= 0.0f;
    }

    enum class ERayHitResult : uint8_t
    {
        Miss = 0,
        Hit = 1,
        Grazing = 2
    };

    // Möller-Trumbore 射线-三角形相交测试（检测擦边/顶点退化以便表决回退）
    ERayHitResult RayIntersectTriangle(
        const glm::vec3& InOrigin,
        const glm::vec3& InDir,
        const FBakeTriangle& InTri)
    {
        constexpr float DetEps = 1e-7f;
        constexpr float EdgeEps = 1e-5f;

        const glm::vec3 PVec = glm::cross(InDir, InTri.EdgeAC);
        const float Det = glm::dot(InTri.EdgeAB, PVec);
        if (std::abs(Det) < DetEps)
        {
            return ERayHitResult::Miss;
        }

        const float InvDet = 1.0f / Det;
        const glm::vec3 TVec = InOrigin - InTri.A;
        const float U = glm::dot(TVec, PVec) * InvDet;
        if (U < -EdgeEps || U > 1.0f + EdgeEps)
        {
            return ERayHitResult::Miss;
        }

        const glm::vec3 QVec = glm::cross(TVec, InTri.EdgeAB);
        const float V = glm::dot(InDir, QVec) * InvDet;
        if (V < -EdgeEps || (U + V) > 1.0f + EdgeEps)
        {
            return ERayHitResult::Miss;
        }

        const float T = glm::dot(InTri.EdgeAC, QVec) * InvDet;
        if (T <= 1e-6f)
        {
            return ERayHitResult::Miss;
        }

        // 若射线命中共享边或顶点极窄邻域，标记为擦边以排除出本次奇偶投票
        const float W = 1.0f - U - V;
        if (U < EdgeEps || V < EdgeEps || W < EdgeEps)
        {
            return ERayHitResult::Grazing;
        }

        return ERayHitResult::Hit;
    }

    template<typename T>
    void AppendPod(std::vector<uint8_t>& InOutBuf, const T& InValue)
    {
        const size_t OldSize = InOutBuf.size();
        InOutBuf.resize(OldSize + sizeof(T));
        std::memcpy(InOutBuf.data() + OldSize, &InValue, sizeof(T));
    }

    template<typename T>
    void AppendArray(std::vector<uint8_t>& InOutBuf, const std::vector<T>& InArray)
    {
        if (InArray.empty())
        {
            return;
        }
        const size_t ByteCount = InArray.size() * sizeof(T);
        const size_t OldSize = InOutBuf.size();
        InOutBuf.resize(OldSize + ByteCount);
        std::memcpy(InOutBuf.data() + OldSize, InArray.data(), ByteCount);
    }

    template<typename T>
    bool ReadPod(const uint8_t* InData, size_t InSize, size_t& InOutOffset, T& OutValue)
    {
        if (InOutOffset + sizeof(T) > InSize)
        {
            return false;
        }
        std::memcpy(&OutValue, InData + InOutOffset, sizeof(T));
        InOutOffset += sizeof(T);
        return true;
    }

    template<typename T>
    bool ReadArray(const uint8_t* InData, size_t InSize, size_t& InOutOffset, uint32_t InCount, std::vector<T>& OutArray)
    {
        const size_t ByteCount = static_cast<size_t>(InCount) * sizeof(T);
        if (InOutOffset + ByteCount > InSize)
        {
            return false;
        }
        OutArray.resize(InCount);
        if (ByteCount > 0)
        {
            std::memcpy(OutArray.data(), InData + InOutOffset, ByteCount);
            InOutOffset += ByteCount;
        }
        return true;
    }
}

uint64_t FBinaryMeshAsset::ComputeFnv1a64(const uint8_t* InData, size_t InSize)
{
    uint64_t Hash = 14695981039346656037ULL;
    for (size_t i = 0; i < InSize; ++i)
    {
        Hash ^= static_cast<uint64_t>(InData[i]);
        Hash *= 1099511628211ULL;
    }
    return Hash;
}

void FBinaryMeshAsset::BakeMeshSdf32(
    const FMeshData& InLod0Mesh,
    glm::vec3& OutSdfBoundsMin,
    glm::vec3& OutSdfBoundsMax,
    std::vector<float>& OutSdfVoxels,
    bool& OutIsAnalyticalGround)
{
    if (InLod0Mesh.Vertices.empty() || InLod0Mesh.Indices.size() < 3U)
    {
        throw std::runtime_error("错误：BakeMeshSdf32 接收到空网格数据！");
    }

    glm::vec3 MeshMin(std::numeric_limits<float>::max());
    glm::vec3 MeshMax(std::numeric_limits<float>::lowest());
    for (const FVertex& Vertex : InLod0Mesh.Vertices)
    {
        MeshMin = glm::min(MeshMin, Vertex.Position);
        MeshMax = glm::max(MeshMax, Vertex.Position);
    }

    const glm::vec3 Extent = MeshMax - MeshMin;
    OutSdfVoxels.assign(CMESH_SDF_VOXEL_COUNT, 0.0f);

    // 1. 开放平面快路径（如地面 Plane）：存储解析半空间有向距离 y，保证 .cmesh 载荷格式 100% 统一
    if (Extent.y < 1e-3f)
    {
        OutIsAnalyticalGround = true;
        OutSdfBoundsMin = MeshMin - glm::vec3(1.0f, 1.0f, 1.0f);
        OutSdfBoundsMax = MeshMax + glm::vec3(1.0f, 1.0f, 1.0f);
        const glm::vec3 SdfExtent = OutSdfBoundsMax - OutSdfBoundsMin;
        const float InvResMinus1 = 1.0f / static_cast<float>(CMESH_SDF_RESOLUTION - 1U);

        for (uint32_t Z = 0; Z < CMESH_SDF_RESOLUTION; ++Z)
        {
            for (uint32_t Y = 0; Y < CMESH_SDF_RESOLUTION; ++Y)
            {
                const float PosY = OutSdfBoundsMin.y + (static_cast<float>(Y) * InvResMinus1) * SdfExtent.y;
                const size_t RowOffset = (static_cast<size_t>(Z) * CMESH_SDF_RESOLUTION + Y) * CMESH_SDF_RESOLUTION;
                for (uint32_t X = 0; X < CMESH_SDF_RESOLUTION; ++X)
                {
                    OutSdfVoxels[RowOffset + X] = PosY;
                }
            }
        }
        return;
    }

    // 2. 通用闭合三角形网格 32^3 局部 SDF 烘焙
    OutIsAnalyticalGround = false;
    const glm::vec3 Pad = glm::max(Extent * 0.15f, glm::vec3(0.08f));
    OutSdfBoundsMin = MeshMin - Pad;
    OutSdfBoundsMax = MeshMax + Pad;
    const glm::vec3 SdfExtent = OutSdfBoundsMax - OutSdfBoundsMin;
    const float InvResMinus1 = 1.0f / static_cast<float>(CMESH_SDF_RESOLUTION - 1U);

    // 预构建加速三角形表（含面法线与每三角形 AABB）
    const size_t TriCount = InLod0Mesh.Indices.size() / 3U;
    std::vector<FBakeTriangle> Triangles;
    Triangles.reserve(TriCount);
    for (size_t t = 0; t < TriCount; ++t)
    {
        const glm::vec3& A = InLod0Mesh.Vertices[InLod0Mesh.Indices[t * 3U + 0U]].Position;
        const glm::vec3& B = InLod0Mesh.Vertices[InLod0Mesh.Indices[t * 3U + 1U]].Position;
        const glm::vec3& C = InLod0Mesh.Vertices[InLod0Mesh.Indices[t * 3U + 2U]].Position;
        const glm::vec3 EdgeAB = B - A;
        const glm::vec3 EdgeAC = C - A;
        const glm::vec3 Cross = glm::cross(EdgeAB, EdgeAC);
        const float CrossLen = glm::length(Cross);
        if (CrossLen <= 1e-8f)
        {
            continue;
        }

        FBakeTriangle Tri{};
        Tri.A = A;
        Tri.B = B;
        Tri.C = C;
        Tri.EdgeAB = EdgeAB;
        Tri.EdgeAC = EdgeAC;
        Tri.FaceNormal = Cross / CrossLen;
        Tri.BoundsMin = glm::min(A, glm::min(B, C));
        Tri.BoundsMax = glm::max(A, glm::max(B, C));
        Tri.Centroid = (A + B + C) * (1.0f / 3.0f);
        Triangles.push_back(Tri);
    }

    std::vector<uint32_t> BvhTriIndices;
    std::vector<FBakeBvhNode> BvhNodes;
    BuildBakeBvh(Triangles, BvhTriIndices, BvhNodes);

    // 6 个确定性微扰主轴方向（避免射线沿共享边或对称顶点擦过）
    const std::array<glm::vec3, 6> RayDirs =
    {
        glm::normalize(glm::vec3( 1.0f,  0.000137f,  0.000293f)),
        glm::normalize(glm::vec3(-1.0f,  0.000191f, -0.000113f)),
        glm::normalize(glm::vec3( 0.000173f,  1.0f, -0.000251f)),
        glm::normalize(glm::vec3(-0.000229f, -1.0f,  0.000157f)),
        glm::normalize(glm::vec3(-0.000163f,  0.000271f,  1.0f)),
        glm::normalize(glm::vec3( 0.000211f, -0.000149f, -1.0f))
    };
    std::array<glm::vec3, 6> RayInvDirs{};
    for (size_t r = 0; r < 6; ++r)
    {
        RayInvDirs[r] = 1.0f / RayDirs[r];
    }

    const glm::vec3 InsideTestMin = MeshMin - glm::vec3(1e-4f);
    const glm::vec3 InsideTestMax = MeshMax + glm::vec3(1e-4f);

    auto BakeSliceRange = [&](uint32_t InZBegin, uint32_t InZEnd)
    {
        uint32_t Stack[64];

        for (uint32_t Z = InZBegin; Z < InZEnd; ++Z)
        {
            const float PosZ = OutSdfBoundsMin.z + (static_cast<float>(Z) * InvResMinus1) * SdfExtent.z;
            for (uint32_t Y = 0; Y < CMESH_SDF_RESOLUTION; ++Y)
            {
                const float PosY = OutSdfBoundsMin.y + (static_cast<float>(Y) * InvResMinus1) * SdfExtent.y;
                const size_t RowOffset = (static_cast<size_t>(Z) * CMESH_SDF_RESOLUTION + Y) * CMESH_SDF_RESOLUTION;

                for (uint32_t X = 0; X < CMESH_SDF_RESOLUTION; ++X)
                {
                    const float PosX = OutSdfBoundsMin.x + (static_cast<float>(X) * InvResMinus1) * SdfExtent.x;
                    const glm::vec3 P(PosX, PosY, PosZ);

                    // 1. BVH 加速精确无符号距离（优先访问更近子节点）
                    float BestDistSq = std::numeric_limits<float>::max();
                    glm::vec3 BestClosestPt(0.0f);
                    uint32_t BestTriIdx = 0;

                    if (!BvhNodes.empty())
                    {
                        uint32_t StackPtr = 0;
                        Stack[StackPtr++] = 0U;

                        while (StackPtr > 0U)
                        {
                            const FBakeBvhNode& Node = BvhNodes[Stack[--StackPtr]];
                            if (SquaredDistPointAabb(P, Node.BoundsMin, Node.BoundsMax) >= BestDistSq)
                            {
                                continue;
                            }

                            if (Node.TriCount > 0U)
                            {
                                for (uint32_t i = 0; i < Node.TriCount; ++i)
                                {
                                    const uint32_t TriIdx = BvhTriIndices[Node.LeftOrFirst + i];
                                    const FBakeTriangle& Tri = Triangles[TriIdx];
                                    if (SquaredDistPointAabb(P, Tri.BoundsMin, Tri.BoundsMax) >= BestDistSq)
                                    {
                                        continue;
                                    }
                                    const glm::vec3 Closest = ClosestPointOnTriangle(P, Tri.A, Tri.B, Tri.C);
                                    const glm::vec3 Diff = P - Closest;
                                    const float DistSq = glm::dot(Diff, Diff);
                                    if (DistSq < BestDistSq)
                                    {
                                        BestDistSq = DistSq;
                                        BestClosestPt = Closest;
                                        BestTriIdx = TriIdx;
                                    }
                                }
                            }
                            else
                            {
                                const uint32_t LeftIdx = Node.LeftOrFirst;
                                const uint32_t RightIdx = LeftIdx + 1U;
                                const float DistL = SquaredDistPointAabb(P, BvhNodes[LeftIdx].BoundsMin, BvhNodes[LeftIdx].BoundsMax);
                                const float DistR = SquaredDistPointAabb(P, BvhNodes[RightIdx].BoundsMin, BvhNodes[RightIdx].BoundsMax);
                                if (DistL < DistR)
                                {
                                    if (DistR < BestDistSq) Stack[StackPtr++] = RightIdx;
                                    if (DistL < BestDistSq) Stack[StackPtr++] = LeftIdx;
                                }
                                else
                                {
                                    if (DistL < BestDistSq) Stack[StackPtr++] = LeftIdx;
                                    if (DistR < BestDistSq) Stack[StackPtr++] = RightIdx;
                                }
                            }
                        }
                    }

                    const float UnsignedDist = std::sqrt(BestDistSq);

                    // 2. 符号判定：网格 AABB 外侧必然为正；内部使用 BVH 加速 6 方向射线奇偶性多数表决 + 法线回退
                    float Sign = 1.0f;
                    const bool bInsideMeshAabb =
                        (P.x >= InsideTestMin.x && P.x <= InsideTestMax.x) &&
                        (P.y >= InsideTestMin.y && P.y <= InsideTestMax.y) &&
                        (P.z >= InsideTestMin.z && P.z <= InsideTestMax.z);

                    if (bInsideMeshAabb && !BvhNodes.empty())
                    {
                        uint32_t ValidVotes = 0;
                        uint32_t InsideVotes = 0;

                        for (size_t r = 0; r < 6; ++r)
                        {
                            uint32_t HitCount = 0;
                            bool bRayGrazing = false;
                            uint32_t StackPtr = 0;
                            Stack[StackPtr++] = 0U;

                            while (StackPtr > 0U && !bRayGrazing)
                            {
                                const FBakeBvhNode& Node = BvhNodes[Stack[--StackPtr]];
                                if (!RayIntersectsAabb(P, RayInvDirs[r], Node.BoundsMin, Node.BoundsMax))
                                {
                                    continue;
                                }

                                if (Node.TriCount > 0U)
                                {
                                    for (uint32_t i = 0; i < Node.TriCount; ++i)
                                    {
                                        const FBakeTriangle& Tri = Triangles[BvhTriIndices[Node.LeftOrFirst + i]];
                                        if (!RayIntersectsAabb(P, RayInvDirs[r], Tri.BoundsMin, Tri.BoundsMax))
                                        {
                                            continue;
                                        }
                                        const ERayHitResult Res = RayIntersectTriangle(P, RayDirs[r], Tri);
                                        if (Res == ERayHitResult::Grazing)
                                        {
                                            bRayGrazing = true;
                                            break;
                                        }
                                        if (Res == ERayHitResult::Hit)
                                        {
                                            ++HitCount;
                                        }
                                    }
                                }
                                else
                                {
                                    Stack[StackPtr++] = Node.LeftOrFirst;
                                    Stack[StackPtr++] = Node.LeftOrFirst + 1U;
                                }
                            }

                            if (!bRayGrazing)
                            {
                                ++ValidVotes;
                                if ((HitCount & 1U) != 0U)
                                {
                                    ++InsideVotes;
                                }
                            }
                        }

                        if (ValidVotes > 0U && (InsideVotes * 2U != ValidVotes))
                        {
                            Sign = (InsideVotes * 2U > ValidVotes) ? -1.0f : 1.0f;
                        }
                        else if (!Triangles.empty())
                        {
                            // 擦边平票回退：最近三角形朝外法线点积判定
                            const glm::vec3 ToPoint = P - BestClosestPt;
                            Sign = (glm::dot(ToPoint, Triangles[BestTriIdx].FaceNormal) < 0.0f) ? -1.0f : 1.0f;
                        }
                    }

                    OutSdfVoxels[RowOffset + X] = Sign * UnsignedDist;
                }
            }
        }
    };

    const uint32_t HardwareThreads = std::max(1U, std::thread::hardware_concurrency());
    const uint32_t WorkerCount = std::min({ HardwareThreads, 8U, CMESH_SDF_RESOLUTION });

    if (WorkerCount <= 1U)
    {
        BakeSliceRange(0U, CMESH_SDF_RESOLUTION);
    }
    else
    {
        std::vector<std::thread> Workers;
        Workers.reserve(WorkerCount);
        const uint32_t SlicesPerWorker = (CMESH_SDF_RESOLUTION + WorkerCount - 1U) / WorkerCount;

        for (uint32_t w = 0; w < WorkerCount; ++w)
        {
            const uint32_t ZBegin = w * SlicesPerWorker;
            const uint32_t ZEnd = std::min(ZBegin + SlicesPerWorker, CMESH_SDF_RESOLUTION);
            if (ZBegin < ZEnd)
            {
                Workers.emplace_back(BakeSliceRange, ZBegin, ZEnd);
            }
        }

        for (std::thread& Worker : Workers)
        {
            Worker.join();
        }
    }
}

FCmeshAsset FBinaryMeshAsset::BuildFromLods(
    const std::string& InName,
    const std::array<FMeshData, MAX_LOD_LEVELS>& InLodMeshes,
    const std::array<float, MAX_LOD_LEVELS>& InErrors,
    bool bInHighPoly)
{
    FCmeshAsset Asset{};
    Asset.Name = InName;
    Asset.Flags = bInHighPoly ? CMESH_FLAG_HIGH_POLY : CMESH_FLAG_NONE;
    Asset.SdfResolution = CMESH_SDF_RESOLUTION;

    for (uint32_t Lod = 0; Lod < MAX_LOD_LEVELS; ++Lod)
    {
        const FMeshData& Src = InLodMeshes[Lod];
        if (Src.Vertices.empty() || Src.Indices.empty())
        {
            throw std::runtime_error("错误：FBinaryMeshAsset::BuildFromLods 接收到空 LOD 网格: " + InName);
        }

        FCmeshLodAsset& Dst = Asset.Lods[Lod];
        Dst.LocalGeometricError = InErrors[Lod];
        Dst.Vertices = Src.Vertices;
        Dst.Indices = Src.Indices;

        // 计算局部 AABB 与紧密局部包围球
        glm::vec3 BoundsMin(std::numeric_limits<float>::max());
        glm::vec3 BoundsMax(std::numeric_limits<float>::lowest());
        for (const FVertex& Vertex : Dst.Vertices)
        {
            BoundsMin = glm::min(BoundsMin, Vertex.Position);
            BoundsMax = glm::max(BoundsMax, Vertex.Position);
        }
        const glm::vec3 SphereCenter = 0.5f * (BoundsMin + BoundsMax);
        float MaxRadiusSq = 0.0f;
        for (const FVertex& Vertex : Dst.Vertices)
        {
            const glm::vec3 Diff = Vertex.Position - SphereCenter;
            MaxRadiusSq = std::max(MaxRadiusSq, glm::dot(Diff, Diff));
        }

        Dst.BoundsMin = BoundsMin;
        Dst.BoundsMax = BoundsMax;
        Dst.LocalBoundingSphere = glm::vec4(SphereCenter, std::sqrt(MaxRadiusSq));

        // 预构建相对本 LOD 局部起点 (InGlobalVertexOffset = 0) 的 Meshlet 聚类
        FMeshletBuilder::BuildMeshlets(
            Dst.Vertices.data(),
            static_cast<uint32_t>(Dst.Vertices.size()),
            Dst.Indices.data(),
            static_cast<uint32_t>(Dst.Indices.size()),
            0U,
            Dst.Meshlets,
            Dst.MeshletVertices,
            Dst.MeshletTriangles);
    }

    // 烘焙 LOD0 精确 32^3 局部有向距离场
    bool bIsAnalyticalGround = false;
    BakeMeshSdf32(
        InLodMeshes[0],
        Asset.SdfBoundsMin,
        Asset.SdfBoundsMax,
        Asset.SdfVoxels,
        bIsAnalyticalGround);
    if (bIsAnalyticalGround)
    {
        Asset.Flags |= CMESH_FLAG_ANALYTICAL_GROUND;
    }

    return Asset;
}

std::vector<uint8_t> FBinaryMeshAsset::SerializeToBytes(const FCmeshAsset& InAsset)
{
    if (InAsset.SdfResolution != CMESH_SDF_RESOLUTION ||
        InAsset.SdfVoxels.size() != CMESH_SDF_VOXEL_COUNT)
    {
        throw std::runtime_error("错误：SerializeToBytes 接收到无效局部 SDF 尺寸！");
    }

    std::vector<uint8_t> Payload;
    Payload.reserve(256U * 1024U);

    // 1. 写入 4 级 LOD 数据
    for (uint32_t Lod = 0; Lod < MAX_LOD_LEVELS; ++Lod)
    {
        const FCmeshLodAsset& LodAsset = InAsset.Lods[Lod];

        FCmeshLodHeader LodHeader{};
        LodHeader.VertexCount = static_cast<uint32_t>(LodAsset.Vertices.size());
        LodHeader.IndexCount = static_cast<uint32_t>(LodAsset.Indices.size());
        LodHeader.MeshletCount = static_cast<uint32_t>(LodAsset.Meshlets.size());
        LodHeader.MeshletVertexCount = static_cast<uint32_t>(LodAsset.MeshletVertices.size());
        LodHeader.MeshletTriangleCount = static_cast<uint32_t>(LodAsset.MeshletTriangles.size());
        LodHeader.LocalGeometricError = LodAsset.LocalGeometricError;
        LodHeader.LocalBoundingSphere = LodAsset.LocalBoundingSphere;
        LodHeader.BoundsMin = LodAsset.BoundsMin;
        LodHeader.BoundsMax = LodAsset.BoundsMax;

        AppendPod(Payload, LodHeader);
        AppendArray(Payload, LodAsset.Vertices);
        AppendArray(Payload, LodAsset.Indices);
        AppendArray(Payload, LodAsset.Meshlets);
        AppendArray(Payload, LodAsset.MeshletVertices);
        AppendArray(Payload, LodAsset.MeshletTriangles);
    }

    // 2. 写入 32^3 float32 局部 SDF 载荷 (128 KB)
    AppendArray(Payload, InAsset.SdfVoxels);

    // 3. 构造 64 字节文件头并计算完整载荷 FNV-1a 64-Bit 校验和
    FCmeshHeader Header{};
    Header.Magic = CMESH_MAGIC;
    Header.Version = CMESH_VERSION;
    Header.Flags = InAsset.Flags;
    Header.LodCount = MAX_LOD_LEVELS;
    Header.SdfResolution = InAsset.SdfResolution;
    Header.PayloadHash64 = ComputeFnv1a64(Payload.data(), Payload.size());
    Header.SdfBoundsMin = InAsset.SdfBoundsMin;
    Header.SdfBoundsMax = InAsset.SdfBoundsMax;
    Header.PayloadSizeBytes = static_cast<uint32_t>(Payload.size());

    std::vector<uint8_t> FileBytes;
    FileBytes.resize(sizeof(FCmeshHeader) + Payload.size());
    std::memcpy(FileBytes.data(), &Header, sizeof(FCmeshHeader));
    if (!Payload.empty())
    {
        std::memcpy(FileBytes.data() + sizeof(FCmeshHeader), Payload.data(), Payload.size());
    }
    return FileBytes;
}

bool FBinaryMeshAsset::DeserializeFromBytes(
    const uint8_t* InBytes,
    size_t InSize,
    FCmeshAsset& OutAsset,
    std::string* OutErrorReason)
{
    auto Fail = [&](const std::string& InReason) -> bool
    {
        if (OutErrorReason != nullptr)
        {
            *OutErrorReason = InReason;
        }
        return false;
    };

    if (InBytes == nullptr || InSize < sizeof(FCmeshHeader))
    {
        return Fail("文件字节数不足 64B 文件头");
    }

    FCmeshHeader Header{};
    std::memcpy(&Header, InBytes, sizeof(FCmeshHeader));

    if (Header.Magic != CMESH_MAGIC)
    {
        return Fail("Magic 不匹配（非合法 .cmesh 文件）");
    }
    if (Header.Version != CMESH_VERSION)
    {
        return Fail("版本号不匹配");
    }
    if (Header.LodCount != MAX_LOD_LEVELS)
    {
        return Fail("LodCount 不等于 4");
    }
    if (Header.SdfResolution != CMESH_SDF_RESOLUTION)
    {
        return Fail("SdfResolution 不等于 32");
    }

    const size_t PayloadBytes = InSize - sizeof(FCmeshHeader);
    if (PayloadBytes != static_cast<size_t>(Header.PayloadSizeBytes))
    {
        return Fail("载荷长度与文件头声明不符");
    }

    const uint8_t* PayloadPtr = InBytes + sizeof(FCmeshHeader);
    const uint64_t ActualHash = ComputeFnv1a64(PayloadPtr, PayloadBytes);
    if (ActualHash != Header.PayloadHash64)
    {
        return Fail("FNV-1a 64-Bit 载荷校验和失败（缓存已损坏）");
    }

    FCmeshAsset Loaded{};
    Loaded.Flags = Header.Flags;
    Loaded.SdfResolution = Header.SdfResolution;
    Loaded.SdfBoundsMin = Header.SdfBoundsMin;
    Loaded.SdfBoundsMax = Header.SdfBoundsMax;

    size_t Offset = 0;
    for (uint32_t Lod = 0; Lod < MAX_LOD_LEVELS; ++Lod)
    {
        FCmeshLodHeader LodHeader{};
        if (!ReadPod(PayloadPtr, PayloadBytes, Offset, LodHeader))
        {
            return Fail("读取 LOD 文件头越界");
        }
        if (LodHeader.VertexCount == 0U || LodHeader.IndexCount < 3U || LodHeader.MeshletCount == 0U)
        {
            return Fail("LOD 几何或 Meshlet 计数无效");
        }

        FCmeshLodAsset& Dst = Loaded.Lods[Lod];
        Dst.LocalGeometricError = LodHeader.LocalGeometricError;
        Dst.LocalBoundingSphere = LodHeader.LocalBoundingSphere;
        Dst.BoundsMin = LodHeader.BoundsMin;
        Dst.BoundsMax = LodHeader.BoundsMax;

        if (!ReadArray(PayloadPtr, PayloadBytes, Offset, LodHeader.VertexCount, Dst.Vertices) ||
            !ReadArray(PayloadPtr, PayloadBytes, Offset, LodHeader.IndexCount, Dst.Indices) ||
            !ReadArray(PayloadPtr, PayloadBytes, Offset, LodHeader.MeshletCount, Dst.Meshlets) ||
            !ReadArray(PayloadPtr, PayloadBytes, Offset, LodHeader.MeshletVertexCount, Dst.MeshletVertices) ||
            !ReadArray(PayloadPtr, PayloadBytes, Offset, LodHeader.MeshletTriangleCount, Dst.MeshletTriangles))
        {
            return Fail("读取 LOD 载荷数组越界");
        }
    }

    if (!ReadArray(PayloadPtr, PayloadBytes, Offset, CMESH_SDF_VOXEL_COUNT, Loaded.SdfVoxels))
    {
        return Fail("读取 32^3 局部 SDF 载荷越界");
    }

    if (Offset != PayloadBytes)
    {
        return Fail("载荷尾部存在未消费多余字节");
    }

    OutAsset = std::move(Loaded);
    return true;
}

bool FBinaryMeshAsset::SaveToFile(const std::filesystem::path& InPath, const FCmeshAsset& InAsset)
{
    try
    {
        if (InPath.has_parent_path())
        {
            std::filesystem::create_directories(InPath.parent_path());
        }

        const std::vector<uint8_t> Bytes = SerializeToBytes(InAsset);
        std::ofstream File(InPath, std::ios::binary | std::ios::trunc);
        if (!File.is_open())
        {
            return false;
        }
        File.write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
        return File.good();
    }
    catch (const std::exception& Exception)
    {
        std::cerr << "[AssetCache] 警告：写入 .cmesh 失败 (" << InPath.string() << "): " << Exception.what() << std::endl;
        return false;
    }
}

bool FBinaryMeshAsset::LoadFromFile(
    const std::filesystem::path& InPath,
    bool bInExpectedHighPoly,
    FCmeshAsset& OutAsset,
    std::string* OutErrorReason)
{
    std::ifstream File(InPath, std::ios::binary | std::ios::ate);
    if (!File.is_open())
    {
        if (OutErrorReason != nullptr)
        {
            *OutErrorReason = "文件不存在或无法打开";
        }
        return false;
    }

    const std::streamsize FileSize = File.tellg();
    if (FileSize < static_cast<std::streamsize>(sizeof(FCmeshHeader)))
    {
        if (OutErrorReason != nullptr)
        {
            *OutErrorReason = "文件截断";
        }
        return false;
    }

    std::vector<uint8_t> Bytes(static_cast<size_t>(FileSize));
    File.seekg(0, std::ios::beg);
    if (!File.read(reinterpret_cast<char*>(Bytes.data()), FileSize))
    {
        if (OutErrorReason != nullptr)
        {
            *OutErrorReason = "读取文件失败";
        }
        return false;
    }

    FCmeshAsset Loaded{};
    if (!DeserializeFromBytes(Bytes.data(), Bytes.size(), Loaded, OutErrorReason))
    {
        return false;
    }

    const bool bFileHighPoly = (Loaded.Flags & CMESH_FLAG_HIGH_POLY) != 0U;
    if (bFileHighPoly != bInExpectedHighPoly)
    {
        if (OutErrorReason != nullptr)
        {
            *OutErrorReason = "HighPoly 标志位与当前运行模式不匹配";
        }
        return false;
    }

    OutAsset = std::move(Loaded);
    return true;
}

bool FBinaryMeshAsset::VerifyRoundTrip(
    const FCmeshAsset& InOriginal,
    uint32_t InTestGlobalVertexOffset,
    std::string& OutFailureMessage)
{
    const std::vector<uint8_t> Serialized = SerializeToBytes(InOriginal);
    FCmeshAsset RoundTrip{};
    std::string ErrorReason;
    if (!DeserializeFromBytes(Serialized.data(), Serialized.size(), RoundTrip, &ErrorReason))
    {
        OutFailureMessage = "反序列化失败: " + ErrorReason;
        return false;
    }

    if (RoundTrip.Flags != InOriginal.Flags ||
        RoundTrip.SdfResolution != InOriginal.SdfResolution ||
        std::memcmp(&RoundTrip.SdfBoundsMin, &InOriginal.SdfBoundsMin, sizeof(glm::vec3)) != 0 ||
        std::memcmp(&RoundTrip.SdfBoundsMax, &InOriginal.SdfBoundsMax, sizeof(glm::vec3)) != 0)
    {
        OutFailureMessage = "文件头 Flags 或 SDF 包围盒不一致";
        return false;
    }

    for (uint32_t Lod = 0; Lod < MAX_LOD_LEVELS; ++Lod)
    {
        const FCmeshLodAsset& A = InOriginal.Lods[Lod];
        const FCmeshLodAsset& B = RoundTrip.Lods[Lod];

        if (A.Vertices.size() != B.Vertices.size() ||
            A.Indices.size() != B.Indices.size() ||
            A.Meshlets.size() != B.Meshlets.size() ||
            A.MeshletVertices.size() != B.MeshletVertices.size() ||
            A.MeshletTriangles.size() != B.MeshletTriangles.size())
        {
            OutFailureMessage = "LOD" + std::to_string(Lod) + " 数组长度不一致";
            return false;
        }

        if (std::memcmp(&A.LocalGeometricError, &B.LocalGeometricError, sizeof(float)) != 0 ||
            std::memcmp(&A.BoundsMin, &B.BoundsMin, sizeof(glm::vec3)) != 0 ||
            std::memcmp(&A.BoundsMax, &B.BoundsMax, sizeof(glm::vec3)) != 0 ||
            std::memcmp(&A.LocalBoundingSphere, &B.LocalBoundingSphere, sizeof(glm::vec4)) != 0)
        {
            OutFailureMessage = "LOD" + std::to_string(Lod) + " 几何误差或包围体不一致";
            return false;
        }

        if (!A.Vertices.empty() &&
            std::memcmp(A.Vertices.data(), B.Vertices.data(), A.Vertices.size() * sizeof(FVertex)) != 0)
        {
            OutFailureMessage = "LOD" + std::to_string(Lod) + " FVertex 字节流不一致";
            return false;
        }

        if (!A.Indices.empty() &&
            std::memcmp(A.Indices.data(), B.Indices.data(), A.Indices.size() * sizeof(uint32_t)) != 0)
        {
            OutFailureMessage = "LOD" + std::to_string(Lod) + " Indices 字节流不一致";
            return false;
        }

        if (!A.Meshlets.empty() &&
            std::memcmp(A.Meshlets.data(), B.Meshlets.data(), A.Meshlets.size() * sizeof(FGpuMeshlet)) != 0)
        {
            OutFailureMessage = "LOD" + std::to_string(Lod) + " FGpuMeshlet 字节流不一致";
            return false;
        }

        if (!A.MeshletTriangles.empty() &&
            std::memcmp(A.MeshletTriangles.data(), B.MeshletTriangles.data(), A.MeshletTriangles.size() * sizeof(uint32_t)) != 0)
        {
            OutFailureMessage = "LOD" + std::to_string(Lod) + " MeshletTriangles 字节流不一致";
            return false;
        }

        // 模拟加载期顶点重定位 (+InTestGlobalVertexOffset)，并与重新运行 FMeshletBuilder 的结果逐比特比对
        std::vector<FGpuMeshlet> FreshMeshlets;
        std::vector<uint32_t> FreshMeshletVerts;
        std::vector<uint32_t> FreshMeshletTris;
        FMeshletBuilder::BuildMeshlets(
            A.Vertices.data(),
            static_cast<uint32_t>(A.Vertices.size()),
            A.Indices.data(),
            static_cast<uint32_t>(A.Indices.size()),
            InTestGlobalVertexOffset,
            FreshMeshlets,
            FreshMeshletVerts,
            FreshMeshletTris);

        if (FreshMeshlets.size() != B.Meshlets.size() ||
            FreshMeshletVerts.size() != B.MeshletVertices.size() ||
            FreshMeshletTris.size() != B.MeshletTriangles.size())
        {
            OutFailureMessage = "LOD" + std::to_string(Lod) + " 重定位 Meshlet 数量与实时构建不一致";
            return false;
        }

        if (!FreshMeshlets.empty() &&
            std::memcmp(FreshMeshlets.data(), B.Meshlets.data(), FreshMeshlets.size() * sizeof(FGpuMeshlet)) != 0)
        {
            OutFailureMessage = "LOD" + std::to_string(Lod) + " 重定位 FGpuMeshlet 字节流与实时构建不一致";
            return false;
        }

        for (size_t i = 0; i < B.MeshletVertices.size(); ++i)
        {
            if (B.MeshletVertices[i] + InTestGlobalVertexOffset != FreshMeshletVerts[i])
            {
                OutFailureMessage = "LOD" + std::to_string(Lod) + " MeshletVertices 重定位索引不一致";
                return false;
            }
        }
    }

    // 校验 32^3 局部 SDF 体素逐比特一致 (max diff == 0.0f)
    if (InOriginal.SdfVoxels.size() != CMESH_SDF_VOXEL_COUNT ||
        RoundTrip.SdfVoxels.size() != CMESH_SDF_VOXEL_COUNT)
    {
        OutFailureMessage = "局部 SDF 体素数量不等于 32768";
        return false;
    }

    float MaxDiff = 0.0f;
    for (size_t i = 0; i < CMESH_SDF_VOXEL_COUNT; ++i)
    {
        const float Diff = std::abs(InOriginal.SdfVoxels[i] - RoundTrip.SdfVoxels[i]);
        MaxDiff = std::max(MaxDiff, Diff);
    }

    if (MaxDiff != 0.0f ||
        std::memcmp(
            InOriginal.SdfVoxels.data(),
            RoundTrip.SdfVoxels.data(),
            CMESH_SDF_VOXEL_COUNT * sizeof(float)) != 0)
    {
        OutFailureMessage = "局部 SDF 体素数据不一致 (MaxDiff=" + std::to_string(MaxDiff) + ")";
        return false;
    }

    return true;
}
