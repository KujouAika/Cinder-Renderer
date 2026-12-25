#pragma once

#include "RHI/GpuPtr.h"
#include "RHI/RHIDevice.h"
#include "Scene/BinaryMeshAsset.h"
#include "Scene/Mesh.h"
#include "Scene/MeshletBuilder.h"
#include <cstdint>
#include <memory>
#include <vector>

// 单个逻辑 BaseMesh 对应的 32^3 局部 SDF 元数据（供 GlobalSdfClipmap 上传至 GPU）
struct FMeshLocalSdfInfo
{
    glm::vec3 SdfBoundsMin = glm::vec3(0.0f);
    glm::vec3 SdfBoundsMax = glm::vec3(0.0f);
    glm::vec3 MeshBoundsMin = glm::vec3(0.0f);
    glm::vec3 MeshBoundsMax = glm::vec3(0.0f);
    uint32_t SdfOffset = 0; // 在 StagingLocalSdfVoxels 中的 float 起始偏移
    uint32_t SdfResolution = CMESH_SDF_RESOLUTION;
    uint32_t Flags = CMESH_FLAG_NONE;
};

// =============================================================================
// FGeometryPool: 统一几何 Mega-Buffer 池
// 所有场景网格共享唯一 Mega-Vertex Buffer (BDA 寻址) 与唯一 Mega-Index Buffer
// 支持从预构建 .cmesh 资产零开销导入 Meshlet 与 32^3 局部 SDF
// =============================================================================
class FGeometryPool
{
public:
    FGeometryPool() = default;
    ~FGeometryPool() = default;

    FGeometryPool(const FGeometryPool&) = delete;
    FGeometryPool& operator=(const FGeometryPool&) = delete;

    // 注册原始网格、局部几何误差并计算局部 AABB 与包围球，返回 MeshId
    uint32_t AddMesh(const FMeshData& InData, float InLocalGeometricError = 0.0f);

    // 直接导入预构建 .cmesh 资产（4 级 LOD + 预构建 Meshlet + 32^3 局部 SDF），跳过 FMeshletBuilder，返回 BaseMeshId
    uint32_t AddMeshPrebuilt(const FCmeshAsset& InAsset);

    // 将暂存区所有顶点/索引/Meshlet 一次性上传至 GPUOnly Mega-Buffer
    void BuildGpuBuffers(FRHIDevice& InDevice);

    // 显式释放 GPU 资源（须在 FRHIDevice::Destroy() 之前调用）
    void ReleaseGpuBuffers();

    TGpuPtr<FVertex> GetVertexBufferPtr() const;
    FRHIBuffer* GetIndexBuffer() const { return MegaIndexBuffer.GetBuffer(); }
    TGpuPtr<uint32_t> GetIndexBufferPtr() const { return MegaIndexBuffer.GetGpuPtr(); }
    TGpuPtr<FGpuMeshlet> GetMeshletBufferPtr() const { return MeshletBuffer.GetGpuPtr(); }
    TGpuPtr<uint32_t> GetMeshletVertexBufferPtr() const { return MeshletVertexBuffer.GetGpuPtr(); }
    TGpuPtr<uint32_t> GetMeshletTriangleBufferPtr() const { return MeshletTriangleBuffer.GetGpuPtr(); }
    const FMeshEntry& GetMesh(uint32_t InMeshId) const;

    const std::vector<FMeshLocalSdfInfo>& GetLocalSdfInfos() const { return LocalSdfInfos; }
    const std::vector<float>& GetLocalSdfVoxels() const { return LocalSdfVoxels; }

    uint32_t GetMeshCount() const { return static_cast<uint32_t>(Meshes.size()); }
    uint32_t GetTotalVertexCount() const { return TotalVertexCount; }
    uint32_t GetTotalIndexCount() const { return TotalIndexCount; }
    uint32_t GetTotalMeshletCount() const { return TotalMeshletCount; }

private:
    std::vector<FVertex> StagingVertices;
    std::vector<uint32_t> StagingIndices;
    std::vector<FGpuMeshlet> StagingMeshlets;
    std::vector<uint32_t> StagingMeshletVertices;
    std::vector<uint32_t> StagingMeshletTriangles;
    std::vector<FMeshEntry> Meshes;

    std::vector<FMeshLocalSdfInfo> LocalSdfInfos;
    std::vector<float> LocalSdfVoxels;

    TGpuBuffer<FVertex> MegaVertexBuffer;
    TGpuBuffer<uint32_t> MegaIndexBuffer;
    TGpuBuffer<FGpuMeshlet> MeshletBuffer;
    TGpuBuffer<uint32_t> MeshletVertexBuffer;
    TGpuBuffer<uint32_t> MeshletTriangleBuffer;

    uint32_t TotalVertexCount = 0;
    uint32_t TotalIndexCount = 0;
    uint32_t TotalMeshletCount = 0;
};
