#pragma once

#include "Scene/Mesh.h"
#include <cstddef>
#include <cstdint>
#include <vector>
#include <glm/glm.hpp>

// Meshlet 硬件最优上限（匹配 NVIDIA/AMD 32/64 线程组与硬件图元输出限制）
constexpr uint32_t MAX_MESHLET_VERTICES  = 64U;
constexpr uint32_t MAX_MESHLET_TRIANGLES = 124U;

// =============================================================================
// FGpuMeshlet: 严格 64 字节、16 字节对齐的 GPU Meshlet 聚类元数据
//   Bytes [ 0..15]: float4 BoundingSphere    (xyz = 局部包围球中心, w = 局部半径)
//   Bytes [16..31]: float4 ConeApexAndCutoff (xyz = 局部圆锥顶点/球心, w = ConeCutoff = sin(alpha)+eps, >1 表示退化不可背面剔除)
//   Bytes [32..47]: float4 ConeAxisAndPad    (xyz = 局部单位法线圆锥轴, w = 0)
//   Bytes [48..51]: uint32_t VertexOffset    (MeshletVertexBuffer 起始索引偏移)
//   Bytes [52..55]: uint32_t TriangleOffset  (MeshletTriangleBuffer 起始索引偏移)
//   Bytes [56..59]: uint32_t VertexCount     (<= 64)
//   Bytes [60..63]: uint32_t TriangleCount   (<= 124)
// =============================================================================
struct alignas(16) FGpuMeshlet
{
    glm::vec4 BoundingSphere = glm::vec4(0.0f);
    glm::vec4 ConeApexAndCutoff = glm::vec4(0.0f, 0.0f, 0.0f, 2.0f);
    glm::vec4 ConeAxisAndPad = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
    uint32_t VertexOffset = 0;
    uint32_t TriangleOffset = 0;
    uint32_t VertexCount = 0;
    uint32_t TriangleCount = 0;
};
static_assert(sizeof(FGpuMeshlet) == 64, "FGpuMeshlet 必须严格为 64 字节以匹配 HLSL");
static_assert(offsetof(FGpuMeshlet, ConeApexAndCutoff) == 16, "FGpuMeshlet::ConeApexAndCutoff 偏移必须为 16");
static_assert(offsetof(FGpuMeshlet, ConeAxisAndPad) == 32, "FGpuMeshlet::ConeAxisAndPad 偏移必须为 32");
static_assert(offsetof(FGpuMeshlet, VertexOffset) == 48, "FGpuMeshlet::VertexOffset 偏移必须为 48");

// Meshlet 构建结果摘要
struct FMeshletBuildResult
{
    uint32_t MeshletOffset = 0;
    uint32_t MeshletCount = 0;
};

// =============================================================================
// FMeshletBuilder: 空间连贯贪心三角形聚类器 + 保守包围球/背面法线圆锥生成器
//   - 将每个网格拆分为 <= 64 顶点、<= 124 三角形的紧密 Meshlet
//   - 每个三角形压缩为单个 uint32_t (i0 | (i1 << 8) | (i2 << 16)) 以支持 Mesh Shader 单次 4B BDA 拉取
//   - MeshletVertexBuffer 直接存储全局 MegaVertexBuffer 顶点索引（已叠加 InGlobalVertexOffset）
// =============================================================================
class FMeshletBuilder
{
public:
    static FMeshletBuildResult BuildMeshlets(
        const FVertex* InVertices,
        uint32_t InVertexCount,
        const uint32_t* InIndices,
        uint32_t InIndexCount,
        uint32_t InGlobalVertexOffset,
        std::vector<FGpuMeshlet>& OutMeshlets,
        std::vector<uint32_t>& OutMeshletVertices,
        std::vector<uint32_t>& OutMeshletTriangles);
};
