#pragma once

#include "RHI/GpuPtr.h"
#include "RHI/RHIDevice.h"
#include "Scene/Mesh.h"
#include <cstdint>
#include <memory>
#include <vector>

// =============================================================================
// FGeometryPool: 统一几何 Mega-Buffer 池
// 所有场景网格共享唯一 Mega-Vertex Buffer (BDA 寻址) 与唯一 Mega-Index Buffer
// =============================================================================
class FGeometryPool
{
public:
    FGeometryPool() = default;
    ~FGeometryPool() = default;

    FGeometryPool(const FGeometryPool&) = delete;
    FGeometryPool& operator=(const FGeometryPool&) = delete;

    // 注册网格并计算局部 AABB 与包围球，返回 MeshId
    uint32_t AddMesh(const FMeshData& InData);

    // 将暂存区所有顶点/索引一次性上传至 GPUOnly Mega-Buffer
    void BuildGpuBuffers(FRHIDevice& InDevice);

    // 显式释放 GPU 资源（须在 FRHIDevice::Destroy() 之前调用）
    void ReleaseGpuBuffers();

    TGpuPtr<FVertex> GetVertexBufferPtr() const;
    FRHIBuffer* GetIndexBuffer() const { return MegaIndexBuffer.get(); }
    const FMeshEntry& GetMesh(uint32_t InMeshId) const;

    uint32_t GetMeshCount() const { return static_cast<uint32_t>(Meshes.size()); }
    uint32_t GetTotalVertexCount() const { return TotalVertexCount; }
    uint32_t GetTotalIndexCount() const { return TotalIndexCount; }

private:
    std::vector<FVertex> StagingVertices;
    std::vector<uint32_t> StagingIndices;
    std::vector<FMeshEntry> Meshes;

    TGpuBuffer<FVertex> MegaVertexBuffer;
    std::unique_ptr<FRHIBuffer> MegaIndexBuffer;

    uint32_t TotalVertexCount = 0;
    uint32_t TotalIndexCount = 0;
};
