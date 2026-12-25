#include "Scene/GeometryPool.h"
#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>

uint32_t FGeometryPool::AddMesh(const FMeshData& InData)
{
    if (InData.Vertices.empty() || InData.Indices.empty())
    {
        throw std::runtime_error("错误：FGeometryPool::AddMesh 接收到空顶点或空索引数据！");
    }

    // 计算局部 AABB
    glm::vec3 BoundsMin(std::numeric_limits<float>::max());
    glm::vec3 BoundsMax(std::numeric_limits<float>::lowest());
    for (const FVertex& Vertex : InData.Vertices)
    {
        BoundsMin = glm::min(BoundsMin, Vertex.Position);
        BoundsMax = glm::max(BoundsMax, Vertex.Position);
    }

    // 基于 AABB 中心计算紧密局部包围球
    const glm::vec3 SphereCenter = 0.5f * (BoundsMin + BoundsMax);
    float MaxRadiusSq = 0.0f;
    for (const FVertex& Vertex : InData.Vertices)
    {
        const glm::vec3 Diff = Vertex.Position - SphereCenter;
        MaxRadiusSq = std::max(MaxRadiusSq, glm::dot(Diff, Diff));
    }

    FMeshEntry Entry{};
    Entry.IndexCount = static_cast<uint32_t>(InData.Indices.size());
    Entry.FirstIndex = static_cast<uint32_t>(StagingIndices.size());
    Entry.VertexOffset = static_cast<int32_t>(StagingVertices.size());
    Entry.VertexCount = static_cast<uint32_t>(InData.Vertices.size());
    Entry.LocalBoundingSphere = glm::vec4(SphereCenter, std::sqrt(MaxRadiusSq));
    Entry.BoundsMin = BoundsMin;
    Entry.BoundsMax = BoundsMax;

    StagingVertices.insert(StagingVertices.end(), InData.Vertices.begin(), InData.Vertices.end());
    StagingIndices.insert(StagingIndices.end(), InData.Indices.begin(), InData.Indices.end());

    const uint32_t MeshId = static_cast<uint32_t>(Meshes.size());
    Meshes.push_back(Entry);
    return MeshId;
}

void FGeometryPool::BuildGpuBuffers(FRHIDevice& InDevice)
{
    if (StagingVertices.empty() || StagingIndices.empty())
    {
        throw std::runtime_error("错误：FGeometryPool 中没有任何网格数据，无法构建 Mega-Buffer！");
    }

    // 1. 构建统一 Mega-Vertex Buffer (仅支持 BDA/StorageBuffer，无需传统 VertexBuffer 绑定)
    MegaVertexBuffer.Create(
        InDevice,
        StagingVertices.size(),
        ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress | ERHIBufferUsage::TransferDst,
        ERHIMemoryUsage::GPUOnly,
        StagingVertices.data());
    InDevice.SetResourceName(MegaVertexBuffer.GetBuffer(), "MegaVertexBuffer");

    // 2. 构建统一 Mega-Index Buffer
    FRHIBufferDesc IndexDesc{};
    IndexDesc.Size = static_cast<uint64_t>(StagingIndices.size()) * sizeof(uint32_t);
    IndexDesc.Usage = ERHIBufferUsage::IndexBuffer | ERHIBufferUsage::TransferDst;
    IndexDesc.MemoryUsage = ERHIMemoryUsage::GPUOnly;
    MegaIndexBuffer = InDevice.CreateBuffer(IndexDesc, StagingIndices.data());
    InDevice.SetResourceName(MegaIndexBuffer.get(), "MegaIndexBuffer");

    TotalVertexCount = static_cast<uint32_t>(StagingVertices.size());
    TotalIndexCount = static_cast<uint32_t>(StagingIndices.size());

    std::cout << "Mega-Buffer 构建完成: 网格数=" << Meshes.size()
              << ", 总顶点数=" << TotalVertexCount
              << " (" << (MegaVertexBuffer.GetByteSize() / 1024.0) << " KB)"
              << ", 总索引数=" << TotalIndexCount
              << " (" << (IndexDesc.Size / 1024.0) << " KB)"
              << ", VertexBDA=0x" << std::hex << MegaVertexBuffer.GetGpuPtr().GetRawAddress() << std::dec
              << std::endl;

    // 上传完成后释放 CPU 暂存副本
    StagingVertices.clear();
    StagingVertices.shrink_to_fit();
    StagingIndices.clear();
    StagingIndices.shrink_to_fit();
}

void FGeometryPool::ReleaseGpuBuffers()
{
    MegaVertexBuffer.Reset();
    MegaIndexBuffer.reset();
}

TGpuPtr<FVertex> FGeometryPool::GetVertexBufferPtr() const
{
    return MegaVertexBuffer.GetGpuPtr();
}

const FMeshEntry& FGeometryPool::GetMesh(uint32_t InMeshId) const
{
    if (InMeshId >= Meshes.size())
    {
        throw std::out_of_range("错误：FGeometryPool::GetMesh 传入了越界的 MeshId！");
    }
    return Meshes[InMeshId];
}
