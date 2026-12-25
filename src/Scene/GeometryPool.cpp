#include "Scene/GeometryPool.h"
#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>

uint32_t FGeometryPool::AddMesh(const FMeshData& InData, float InLocalGeometricError)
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
    Entry.LocalGeometricError = InLocalGeometricError;
    Entry.LocalBoundingSphere = glm::vec4(SphereCenter, std::sqrt(MaxRadiusSq));
    Entry.BoundsMin = BoundsMin;
    Entry.BoundsMax = BoundsMax;

    StagingVertices.insert(StagingVertices.end(), InData.Vertices.begin(), InData.Vertices.end());
    StagingIndices.insert(StagingIndices.end(), InData.Indices.begin(), InData.Indices.end());

    const uint32_t MeshId = static_cast<uint32_t>(Meshes.size());
    Meshes.push_back(Entry);
    return MeshId;
}

uint32_t FGeometryPool::AddMeshPrebuilt(const FCmeshAsset& InAsset)
{
    if ((Meshes.size() % MAX_LOD_LEVELS) != 0U)
    {
        throw std::runtime_error("错误：FGeometryPool::AddMeshPrebuilt 要求当前网格数对齐 MAX_LOD_LEVELS！");
    }
    if (InAsset.SdfResolution != CMESH_SDF_RESOLUTION ||
        InAsset.SdfVoxels.size() != CMESH_SDF_VOXEL_COUNT)
    {
        throw std::runtime_error("错误：FGeometryPool::AddMeshPrebuilt 接收到无效局部 SDF 数据！");
    }

    const uint32_t BaseMeshId = static_cast<uint32_t>(Meshes.size() / MAX_LOD_LEVELS);

    for (uint32_t Lod = 0; Lod < MAX_LOD_LEVELS; ++Lod)
    {
        const FCmeshLodAsset& LodAsset = InAsset.Lods[Lod];
        if (LodAsset.Vertices.empty() || LodAsset.Indices.empty() || LodAsset.Meshlets.empty())
        {
            throw std::runtime_error("错误：FGeometryPool::AddMeshPrebuilt 接收到空 LOD 或空 Meshlet 数据！");
        }

        const uint32_t GlobalVertOffset = static_cast<uint32_t>(StagingVertices.size());
        const uint32_t FirstIndex = static_cast<uint32_t>(StagingIndices.size());
        const uint32_t MeshletOffset = static_cast<uint32_t>(StagingMeshlets.size());
        const uint32_t BaseMeshletVertOffset = static_cast<uint32_t>(StagingMeshletVertices.size());
        const uint32_t BaseMeshletTriOffset = static_cast<uint32_t>(StagingMeshletTriangles.size());

        FMeshEntry Entry{};
        Entry.IndexCount = static_cast<uint32_t>(LodAsset.Indices.size());
        Entry.FirstIndex = FirstIndex;
        Entry.VertexOffset = static_cast<int32_t>(GlobalVertOffset);
        Entry.VertexCount = static_cast<uint32_t>(LodAsset.Vertices.size());
        Entry.MeshletOffset = MeshletOffset;
        Entry.MeshletCount = static_cast<uint32_t>(LodAsset.Meshlets.size());
        Entry.LocalGeometricError = LodAsset.LocalGeometricError;
        Entry.LocalBoundingSphere = LodAsset.LocalBoundingSphere;
        Entry.BoundsMin = LodAsset.BoundsMin;
        Entry.BoundsMax = LodAsset.BoundsMax;

        StagingVertices.insert(StagingVertices.end(), LodAsset.Vertices.begin(), LodAsset.Vertices.end());
        StagingIndices.insert(StagingIndices.end(), LodAsset.Indices.begin(), LodAsset.Indices.end());

        // 直接载入预构建 Meshlet 并重定位 VertexOffset / TriangleOffset
        StagingMeshlets.reserve(StagingMeshlets.size() + LodAsset.Meshlets.size());
        for (FGpuMeshlet Meshlet : LodAsset.Meshlets)
        {
            Meshlet.VertexOffset += BaseMeshletVertOffset;
            Meshlet.TriangleOffset += BaseMeshletTriOffset;
            StagingMeshlets.push_back(Meshlet);
        }

        // 将相对本 LOD 的局部顶点索引重定位至全局 Mega-Vertex 偏移
        StagingMeshletVertices.reserve(StagingMeshletVertices.size() + LodAsset.MeshletVertices.size());
        for (uint32_t LocalVertIdx : LodAsset.MeshletVertices)
        {
            StagingMeshletVertices.push_back(LocalVertIdx + GlobalVertOffset);
        }

        StagingMeshletTriangles.insert(
            StagingMeshletTriangles.end(),
            LodAsset.MeshletTriangles.begin(),
            LodAsset.MeshletTriangles.end());

        Meshes.push_back(Entry);
    }

    // 记录该逻辑 BaseMesh 的 32^3 局部 SDF 元数据与体素
    FMeshLocalSdfInfo SdfInfo{};
    SdfInfo.SdfBoundsMin = InAsset.SdfBoundsMin;
    SdfInfo.SdfBoundsMax = InAsset.SdfBoundsMax;
    SdfInfo.MeshBoundsMin = InAsset.Lods[0].BoundsMin;
    SdfInfo.MeshBoundsMax = InAsset.Lods[0].BoundsMax;
    SdfInfo.SdfOffset = static_cast<uint32_t>(LocalSdfVoxels.size());
    SdfInfo.SdfResolution = InAsset.SdfResolution;
    SdfInfo.Flags = InAsset.Flags;

    LocalSdfInfos.push_back(SdfInfo);
    LocalSdfVoxels.insert(LocalSdfVoxels.end(), InAsset.SdfVoxels.begin(), InAsset.SdfVoxels.end());

    return BaseMeshId;
}

void FGeometryPool::BuildGpuBuffers(FRHIDevice& InDevice)
{
    if (StagingVertices.empty() || StagingIndices.empty())
    {
        throw std::runtime_error("错误：FGeometryPool 中没有任何网格数据，无法构建 Mega-Buffer！");
    }

    // 1. 构建统一 Mega-Vertex Buffer (仅支持 BDA/StorageBuffer，支持光追时自动附加 AS 输入位零几何复制)
    ERHIBufferUsage VertexUsage = ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress | ERHIBufferUsage::TransferDst;
    ERHIBufferUsage IndexUsage = ERHIBufferUsage::IndexBuffer | ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress | ERHIBufferUsage::TransferDst;
    if (InDevice.SupportsRayQuery())
    {
        VertexUsage |= ERHIBufferUsage::AccelerationStructureInput;
        IndexUsage |= ERHIBufferUsage::AccelerationStructureInput;
    }

    MegaVertexBuffer.Create(
        InDevice,
        StagingVertices.size(),
        VertexUsage,
        ERHIMemoryUsage::GPUOnly,
        StagingVertices.data());
    InDevice.SetResourceName(MegaVertexBuffer.GetBuffer(), "MegaVertexBuffer");

    // 2. 构建统一 Mega-Index Buffer（同时启用 StorageBuffer 与 BDA，供 VisBuffer 与 BLAS 直接零拷贝拉取）
    MegaIndexBuffer.Create(
        InDevice,
        StagingIndices.size(),
        IndexUsage,
        ERHIMemoryUsage::GPUOnly,
        StagingIndices.data());
    InDevice.SetResourceName(MegaIndexBuffer.GetBuffer(), "MegaIndexBuffer");

    // 3. 对未预构建 Meshlet 的旧路径网格自动构建 Meshlet；预构建 .cmesh 资产直接复用已加载数据
    for (size_t MeshIdx = 0; MeshIdx < Meshes.size(); ++MeshIdx)
    {
        FMeshEntry& Entry = Meshes[MeshIdx];
        if (Entry.MeshletCount > 0U)
        {
            continue;
        }
        const uint32_t GlobalVertOffset = static_cast<uint32_t>(Entry.VertexOffset);
        const FMeshletBuildResult BuildRes = FMeshletBuilder::BuildMeshlets(
            StagingVertices.data() + GlobalVertOffset,
            Entry.VertexCount,
            StagingIndices.data() + Entry.FirstIndex,
            Entry.IndexCount,
            GlobalVertOffset,
            StagingMeshlets,
            StagingMeshletVertices,
            StagingMeshletTriangles);
        Entry.MeshletOffset = BuildRes.MeshletOffset;
        Entry.MeshletCount = BuildRes.MeshletCount;
    }

    MeshletBuffer.Create(
        InDevice,
        StagingMeshlets.size(),
        ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress | ERHIBufferUsage::TransferDst,
        ERHIMemoryUsage::GPUOnly,
        StagingMeshlets.data());
    InDevice.SetResourceName(MeshletBuffer.GetBuffer(), "MeshletBuffer");

    MeshletVertexBuffer.Create(
        InDevice,
        StagingMeshletVertices.size(),
        ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress | ERHIBufferUsage::TransferDst,
        ERHIMemoryUsage::GPUOnly,
        StagingMeshletVertices.data());
    InDevice.SetResourceName(MeshletVertexBuffer.GetBuffer(), "MeshletVertexBuffer");

    MeshletTriangleBuffer.Create(
        InDevice,
        StagingMeshletTriangles.size(),
        ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress | ERHIBufferUsage::TransferDst,
        ERHIMemoryUsage::GPUOnly,
        StagingMeshletTriangles.data());
    InDevice.SetResourceName(MeshletTriangleBuffer.GetBuffer(), "MeshletTriangleBuffer");

    TotalVertexCount = static_cast<uint32_t>(StagingVertices.size());
    TotalIndexCount = static_cast<uint32_t>(StagingIndices.size());
    TotalMeshletCount = static_cast<uint32_t>(StagingMeshlets.size());

    std::cout << "Mega-Buffer & Meshlet 构建完成: 网格数=" << Meshes.size()
              << ", 总顶点数=" << TotalVertexCount
              << " (" << (MegaVertexBuffer.GetByteSize() / 1024.0) << " KB)"
              << ", 总索引数=" << TotalIndexCount
              << " (" << (MegaIndexBuffer.GetByteSize() / 1024.0) << " KB)"
              << ", 总 Meshlet 数=" << TotalMeshletCount
              << " (MeshletVerts=" << StagingMeshletVertices.size()
              << ", MeshletTris=" << StagingMeshletTriangles.size() << ")"
              << std::endl;
    for (size_t MeshIdx = 0; MeshIdx < Meshes.size(); ++MeshIdx)
    {
        std::cout << "  - Mesh[" << MeshIdx << "]: Verts=" << Meshes[MeshIdx].VertexCount
                  << ", Tris=" << (Meshes[MeshIdx].IndexCount / 3U)
                  << ", Meshlets=" << Meshes[MeshIdx].MeshletCount
                  << " (Offset=" << Meshes[MeshIdx].MeshletOffset
                  << ", Err=" << Meshes[MeshIdx].LocalGeometricError << ")" << std::endl;
    }

    // 上传完成后释放 CPU 暂存几何副本（保留轻量化 LocalSdfVoxels 供 GlobalSdfClipmap 初始化上传）
    StagingVertices.clear();
    StagingVertices.shrink_to_fit();
    StagingIndices.clear();
    StagingIndices.shrink_to_fit();
    StagingMeshlets.clear();
    StagingMeshlets.shrink_to_fit();
    StagingMeshletVertices.clear();
    StagingMeshletVertices.shrink_to_fit();
    StagingMeshletTriangles.clear();
    StagingMeshletTriangles.shrink_to_fit();
}

void FGeometryPool::ReleaseGpuBuffers()
{
    MeshletTriangleBuffer.Reset();
    MeshletVertexBuffer.Reset();
    MeshletBuffer.Reset();
    MegaVertexBuffer.Reset();
    MegaIndexBuffer.Reset();
    LocalSdfInfos.clear();
    LocalSdfVoxels.clear();
    TotalMeshletCount = 0;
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
