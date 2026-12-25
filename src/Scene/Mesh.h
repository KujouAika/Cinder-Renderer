#pragma once

#include <cstdint>
#include <vector>
#include <glm/glm.hpp>

// =============================================================================
// FVertex: 严格 48 字节、16 字节对齐的统一几何顶点格式 (适配 BDA Scalar/Vec4 拉取)
//   Bytes [ 0..15]: float4(Position.xyz, U)
//   Bytes [16..31]: float4(Normal.xyz,   V)
//   Bytes [32..47]: float4(Tangent.xyzw)
// =============================================================================
struct FVertex
{
    glm::vec3 Position = glm::vec3(0.0f);
    float U = 0.0f;
    glm::vec3 Normal = glm::vec3(0.0f, 1.0f, 0.0f);
    float V = 0.0f;
    glm::vec4 Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
};

static_assert(sizeof(FVertex) == 48, "FVertex 必须严格为 48 字节");

// CPU 端网格构建中间数据
struct FMeshData
{
    std::vector<FVertex> Vertices;
    std::vector<uint32_t> Indices;
};

// 每个逻辑基础网格的固定 LOD 层级数 (LOD0 = 最精细, LOD3 = 最粗糙)
constexpr uint32_t MAX_LOD_LEVELS = 4U;

// Mega-Buffer 中的单个网格索引、包围盒、几何误差与 Meshlet 元数据
struct FMeshEntry
{
    uint32_t IndexCount = 0;
    uint32_t FirstIndex = 0;
    int32_t VertexOffset = 0;
    uint32_t VertexCount = 0;
    uint32_t MeshletOffset = 0;
    uint32_t MeshletCount = 0;
    float LocalGeometricError = 0.0f; // 相对 LOD0 的局部空间几何误差（供屏幕空间误差度量 LOD 选级）
    glm::vec4 LocalBoundingSphere = glm::vec4(0.0f); // xyz = 局部球心, w = 半径
    glm::vec3 BoundsMin = glm::vec3(0.0f);
    glm::vec3 BoundsMax = glm::vec3(0.0f);
};

// =============================================================================
// FMeshGenerator: 程序化 3D 基础几何体生成器
// 全部图元严格遵循右手坐标系 (+X 右, +Y 上, -Z 前) 与朝外逆时针 (CCW) 绕序
// =============================================================================
class FMeshGenerator
{
public:
    static FMeshData CreateCube(float InSize = 1.0f);
    static FMeshData CreateSubdividedCube(float InSize = 1.0f, uint32_t InSubdiv = 4);
    static FMeshData CreateSphere(float InRadius = 0.5f, uint32_t InSlices = 24, uint32_t InStacks = 16);
    static FMeshData CreateTorus(float InMajorRadius = 0.45f, float InMinorRadius = 0.18f, uint32_t InMajorSegs = 28, uint32_t InMinorSegs = 16);
    static FMeshData CreateCylinder(float InRadius = 0.4f, float InHeight = 1.0f, uint32_t InSegs = 24);
    static FMeshData CreatePlane(float InWidth = 1.0f, float InDepth = 1.0f, float InUvScale = 1.0f);
};
