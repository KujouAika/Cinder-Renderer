#pragma once

#include "Scene/Mesh.h"
#include "Scene/MeshletBuilder.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>
#include <glm/glm.hpp>

// .cmesh 二进制资产格式常量
constexpr uint32_t CMESH_MAGIC           = 0x48534D43U; // "CMSH" (小端)
constexpr uint32_t CMESH_VERSION         = 1U;
constexpr uint32_t CMESH_SDF_RESOLUTION  = 32U;
constexpr uint32_t CMESH_SDF_VOXEL_COUNT = CMESH_SDF_RESOLUTION * CMESH_SDF_RESOLUTION * CMESH_SDF_RESOLUTION;

// .cmesh 资产标志位
constexpr uint32_t CMESH_FLAG_NONE              = 0U;
constexpr uint32_t CMESH_FLAG_HIGH_POLY         = 1U << 0;
constexpr uint32_t CMESH_FLAG_ANALYTICAL_GROUND = 1U << 1;

// =============================================================================
// FCmeshHeader: 严格 64 字节的 .cmesh 二进制文件头
//   - 包含 Magic / Version / Flags / LOD 数 / 局部 SDF 分辨率与包围盒 / FNV-1a 64-Bit 载荷校验和
// =============================================================================
struct FCmeshHeader
{
    uint32_t Magic = CMESH_MAGIC;
    uint32_t Version = CMESH_VERSION;
    uint32_t Flags = CMESH_FLAG_NONE;
    uint32_t LodCount = MAX_LOD_LEVELS;
    uint32_t SdfResolution = CMESH_SDF_RESOLUTION;
    uint32_t Reserved0 = 0;
    uint64_t PayloadHash64 = 0;
    glm::vec3 SdfBoundsMin = glm::vec3(0.0f);
    float Reserved1 = 0.0f;
    glm::vec3 SdfBoundsMax = glm::vec3(0.0f);
    uint32_t PayloadSizeBytes = 0;
};
static_assert(sizeof(FCmeshHeader) == 64, "FCmeshHeader 必须严格为 64 字节");
static_assert(offsetof(FCmeshHeader, PayloadHash64) == 24, "FCmeshHeader::PayloadHash64 偏移必须为 24");
static_assert(offsetof(FCmeshHeader, SdfBoundsMin) == 32, "FCmeshHeader::SdfBoundsMin 偏移必须为 32");
static_assert(offsetof(FCmeshHeader, SdfBoundsMax) == 48, "FCmeshHeader::SdfBoundsMax 偏移必须为 48");

// =============================================================================
// FCmeshLodHeader: 严格 80 字节的逐 LOD 序列化头
// =============================================================================
struct FCmeshLodHeader
{
    uint32_t VertexCount = 0;
    uint32_t IndexCount = 0;
    uint32_t MeshletCount = 0;
    uint32_t MeshletVertexCount = 0;
    uint32_t MeshletTriangleCount = 0;
    float LocalGeometricError = 0.0f;
    uint32_t Reserved0 = 0;
    uint32_t Reserved1 = 0;
    glm::vec4 LocalBoundingSphere = glm::vec4(0.0f);
    glm::vec3 BoundsMin = glm::vec3(0.0f);
    float Reserved2 = 0.0f;
    glm::vec3 BoundsMax = glm::vec3(0.0f);
    float Reserved3 = 0.0f;
};
static_assert(sizeof(FCmeshLodHeader) == 80, "FCmeshLodHeader 必须严格为 80 字节");

// 单个 LOD 级别的预构建内存资产（MeshletVertices 存储相对该 LOD 顶点起点的局部索引）
struct FCmeshLodAsset
{
    float LocalGeometricError = 0.0f;
    glm::vec3 BoundsMin = glm::vec3(0.0f);
    glm::vec3 BoundsMax = glm::vec3(0.0f);
    glm::vec4 LocalBoundingSphere = glm::vec4(0.0f);

    std::vector<FVertex> Vertices;
    std::vector<uint32_t> Indices;
    std::vector<FGpuMeshlet> Meshlets;
    std::vector<uint32_t> MeshletVertices;  // 相对本 LOD 顶点起点的局部索引 (加载时叠加 GlobalVertexOffset)
    std::vector<uint32_t> MeshletTriangles; // 每三角形打包为 1 个 uint32_t (i0 | (i1<<8) | (i2<<16))
};

// 单个逻辑 BaseMesh 的完整 .cmesh 资产（4 级 LOD + 预构建 Meshlet + 32^3 局部 SDF）
struct FCmeshAsset
{
    std::string Name;
    uint32_t Flags = CMESH_FLAG_NONE;
    std::array<FCmeshLodAsset, MAX_LOD_LEVELS> Lods;

    uint32_t SdfResolution = CMESH_SDF_RESOLUTION;
    glm::vec3 SdfBoundsMin = glm::vec3(0.0f);
    glm::vec3 SdfBoundsMax = glm::vec3(0.0f);
    std::vector<float> SdfVoxels; // 32 * 32 * 32 = 32768 float32, Z-major: (z * 32 + y) * 32 + x
};

// =============================================================================
// FBinaryMeshAsset: 自定义二进制网格资产管线 (.cmesh) 与通用 32^3 局部 SDF 烘焙器
// =============================================================================
class FBinaryMeshAsset
{
public:
    // 计算任意字节序列的 FNV-1a 64-Bit 校验和
    static uint64_t ComputeFnv1a64(const uint8_t* InData, size_t InSize);

    // 通用三角形网格 32^3 局部 SDF 烘焙器（多线程按 Z 切片并行）：
    //   - 闭合 3D 网格：Ericson RTCD 精确点到三角形最近距离 + 6 方向微扰射线奇偶性多数表决符号
    //   - 开放平面 (Extent.y < 1e-3)：生成解析半空间 SDF (y) 并置位 CMESH_FLAG_ANALYTICAL_GROUND
    static void BakeMeshSdf32(
        const FMeshData& InLod0Mesh,
        glm::vec3& OutSdfBoundsMin,
        glm::vec3& OutSdfBoundsMax,
        std::vector<float>& OutSdfVoxels,
        bool& OutIsAnalyticalGround);

    // 从 4 级 LOD 原始网格构建完整 FCmeshAsset（含包围球、预构建 Meshlet 与 32^3 局部 SDF）
    static FCmeshAsset BuildFromLods(
        const std::string& InName,
        const std::array<FMeshData, MAX_LOD_LEVELS>& InLodMeshes,
        const std::array<float, MAX_LOD_LEVELS>& InErrors,
        bool bInHighPoly);

    // 序列化至内存字节流（含 Header 与 FNV-1a 64-Bit 校验和）
    static std::vector<uint8_t> SerializeToBytes(const FCmeshAsset& InAsset);

    // 从内存字节流反序列化并严格校验 Magic / Version / Flags / FNV-1a 校验和
    static bool DeserializeFromBytes(
        const uint8_t* InBytes,
        size_t InSize,
        FCmeshAsset& OutAsset,
        std::string* OutErrorReason = nullptr);

    // 写入磁盘 .cmesh 文件（自动创建父目录）
    static bool SaveToFile(const std::filesystem::path& InPath, const FCmeshAsset& InAsset);

    // 从磁盘 .cmesh 文件加载并校验完整性（损坏或版本不匹配时返回 false 以便回退重新烘焙）
    static bool LoadFromFile(
        const std::filesystem::path& InPath,
        bool bInExpectedHighPoly,
        FCmeshAsset& OutAsset,
        std::string* OutErrorReason = nullptr);

    // 往返校验：序列化并反序列化资产，断言顶点/索引/Meshlet(含重定位)/几何误差/32^3 SDF 逐比特完全一致
    static bool VerifyRoundTrip(
        const FCmeshAsset& InOriginal,
        uint32_t InTestGlobalVertexOffset,
        std::string& OutFailureMessage);
};
