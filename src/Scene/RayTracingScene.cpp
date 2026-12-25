#include "Scene/RayTracingScene.h"
#include "Core/Macro.h"
#include "Core/Utils.h"
#include "RHI/Vulkan/VulkanBuffer.h"
#include "RHI/Vulkan/VulkanCommandBuffer.h"
#include "RHI/Vulkan/VulkanDevice.h"
#include "RHI/Vulkan/VulkanTexture.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

namespace
{
    uint64_t AlignUpAddress(uint64_t InAddr, uint64_t InAlignment)
    {
        if (InAlignment <= 1ULL)
        {
            return InAddr;
        }
        return (InAddr + InAlignment - 1ULL) & ~(InAlignment - 1ULL);
    }
}

FRayTracingScene::~FRayTracingScene()
{
    Release();
}

bool FRayTracingScene::LoadRayTracingFunctions()
{
#ifdef VK_KHR_acceleration_structure
    CreateAccelerationStructureKHR = reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(
        vkGetDeviceProcAddr(LogicalDevice, "vkCreateAccelerationStructureKHR"));
    DestroyAccelerationStructureKHR = reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(
        vkGetDeviceProcAddr(LogicalDevice, "vkDestroyAccelerationStructureKHR"));
    GetAccelerationStructureBuildSizesKHR = reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(
        vkGetDeviceProcAddr(LogicalDevice, "vkGetAccelerationStructureBuildSizesKHR"));
    CmdBuildAccelerationStructuresKHR = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(
        vkGetDeviceProcAddr(LogicalDevice, "vkCmdBuildAccelerationStructuresKHR"));
    GetAccelerationStructureDeviceAddressKHR = reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(
        vkGetDeviceProcAddr(LogicalDevice, "vkGetAccelerationStructureDeviceAddressKHR"));

    return (CreateAccelerationStructureKHR != nullptr) &&
           (DestroyAccelerationStructureKHR != nullptr) &&
           (GetAccelerationStructureBuildSizesKHR != nullptr) &&
           (CmdBuildAccelerationStructuresKHR != nullptr) &&
           (GetAccelerationStructureDeviceAddressKHR != nullptr);
#else
    return false;
#endif
}

void FRayTracingScene::Init(
    FRHIDevice& InDevice,
    const FGeometryPool& InGeometryPool,
    const FGpuScene& InGpuScene,
    FRHITexture* InDepthTexture,
    uint32_t InWidth,
    uint32_t InHeight)
{
    if (bIsReady)
    {
        return;
    }

    if (!InDevice.SupportsRayQuery())
    {
        std::cout << "[RayTracing] 提示：当前设备不支持 VK_KHR_ray_query，跳过硬件加速结构构建" << std::endl;
        return;
    }

    auto* VulkanDevice = static_cast<FVulkanDevice*>(&InDevice);
    LogicalDevice = VulkanDevice->GetLogicalDevice();

    if (!LoadRayTracingFunctions())
    {
        std::cerr << "[RayTracing] 警告：无法加载 VK_KHR_acceleration_structure 设备函数指针，关闭硬件光追！" << std::endl;
        LogicalDevice = VK_NULL_HANDLE;
        return;
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i)
    {
        RtFrameParamsBuffers[i].Create(
            InDevice,
            1,
            ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress,
            ERHIMemoryUsage::CPUToGPU);
        const std::string BufName = "RtFrameParamsBuffer_" + std::to_string(i);
        InDevice.SetResourceName(RtFrameParamsBuffers[i].GetBuffer(), BufName.c_str());
    }

    BuildAccelerationStructures(InDevice, InGeometryPool, InGpuScene);
    CreateDescriptorResources();
    CreateComputePipeline();

    Resize(InDevice, InDepthTexture, InWidth, InHeight);

    bIsReady = true;

    std::cout << std::fixed << std::setprecision(2)
              << "[RayTracing] BLAS=" << GetBlasCount()
              << ", TLAS Instances=" << TlasInstanceCount
              << ", BuildMs=" << BuildTimeMs
              << ", TotalAsMemMB=" << TotalAsMemoryMb
              << " (Zero Geometry Copy | OMM=" << (InDevice.SupportsOmm() ? "Ready" : "Off")
              << " | SER=" << (InDevice.SupportsSer() ? InDevice.GetSerReorderingHintName() : "Off") << ")"
              << std::defaultfloat << std::endl;
}

void FRayTracingScene::BuildAccelerationStructures(
    FRHIDevice& InDevice,
    const FGeometryPool& InGeometryPool,
    const FGpuScene& InGpuScene)
{
#ifdef VK_KHR_acceleration_structure
    const auto BuildStart = std::chrono::high_resolution_clock::now();

    auto* VulkanDevice = static_cast<FVulkanDevice*>(&InDevice);
    const uint64_t ScratchAlign = std::max<uint64_t>(VulkanDevice->GetMinAsScratchOffsetAlignment(), 256ULL);

    const uint32_t BaseMeshCount = InGpuScene.GetBaseMeshCount();
    const uint64_t MegaVertexBaseAddr = InGeometryPool.GetVertexBufferPtr().GetRawAddress();
    const uint64_t MegaIndexBaseAddr = InGeometryPool.GetIndexBufferPtr().GetRawAddress();
    check(MegaVertexBaseAddr != 0ULL && MegaIndexBaseAddr != 0ULL);

    BlasHandles.resize(BaseMeshCount, VK_NULL_HANDLE);
    BlasBuffers.resize(BaseMeshCount);
    BlasDeviceAddresses.resize(BaseMeshCount, 0ULL);

    std::vector<VkAccelerationStructureGeometryKHR> BlasGeometries(BaseMeshCount);
    std::vector<VkAccelerationStructureBuildGeometryInfoKHR> BlasBuildInfos(BaseMeshCount);
    std::vector<VkAccelerationStructureBuildRangeInfoKHR> BlasRangeInfos(BaseMeshCount);
    std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> BlasRangePtrs(BaseMeshCount);
    std::vector<uint64_t> BlasScratchSizes(BaseMeshCount, 0ULL);

    uint64_t TotalAsBytes = 0ULL;
    uint64_t TotalBlasScratchBytes = 0ULL;

    // 1. 直接指向 GeometryPool MegaVertexBuffer + MegaIndexBuffer 规划 5 个 LOD0 BLAS (零几何复制)
    for (uint32_t BaseIdx = 0; BaseIdx < BaseMeshCount; ++BaseIdx)
    {
        const uint32_t Lod0MeshIdx = BaseIdx * MAX_LOD_LEVELS;
        const FMeshEntry& Entry = InGeometryPool.GetMesh(Lod0MeshIdx);
        const uint32_t TriangleCount = Entry.IndexCount / 3U;

        const uint64_t MeshVertexAddr = MegaVertexBaseAddr +
            static_cast<uint64_t>(Entry.VertexOffset) * static_cast<uint64_t>(sizeof(FVertex));
        const uint64_t MeshIndexAddr = MegaIndexBaseAddr +
            static_cast<uint64_t>(Entry.FirstIndex) * static_cast<uint64_t>(sizeof(uint32_t));

        VkAccelerationStructureGeometryTrianglesDataKHR Triangles{};
        ZeroVulkanStruct(Triangles, VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR);
        Triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        Triangles.vertexData.deviceAddress = MeshVertexAddr;
        Triangles.vertexStride = sizeof(FVertex);
        Triangles.maxVertex = (Entry.VertexCount > 0U) ? (Entry.VertexCount - 1U) : 0U;
        Triangles.indexType = VK_INDEX_TYPE_UINT32;
        Triangles.indexData.deviceAddress = MeshIndexAddr;
        Triangles.transformData.deviceAddress = 0ULL;

        VkAccelerationStructureGeometryKHR& Geometry = BlasGeometries[BaseIdx];
        ZeroVulkanStruct(Geometry, VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR);
        Geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        Geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR; // 预留 OMM 扩展接入点
        Geometry.geometry.triangles = Triangles;

        VkAccelerationStructureBuildGeometryInfoKHR& BuildInfo = BlasBuildInfos[BaseIdx];
        ZeroVulkanStruct(BuildInfo, VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR);
        BuildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        BuildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        BuildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        BuildInfo.geometryCount = 1;
        BuildInfo.pGeometries = &BlasGeometries[BaseIdx];

        VkAccelerationStructureBuildSizesInfoKHR SizeInfo{};
        ZeroVulkanStruct(SizeInfo, VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR);
        GetAccelerationStructureBuildSizesKHR(
            LogicalDevice,
            VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
            &BuildInfo,
            &TriangleCount,
            &SizeInfo);

        FRHIBufferDesc BlasBufDesc{};
        BlasBufDesc.Size = SizeInfo.accelerationStructureSize;
        BlasBufDesc.Usage = ERHIBufferUsage::AccelerationStructureStorage | ERHIBufferUsage::ShaderDeviceAddress;
        BlasBufDesc.MemoryUsage = ERHIMemoryUsage::GPUOnly;
        BlasBuffers[BaseIdx] = InDevice.CreateBuffer(BlasBufDesc);
        const std::string BlasName = "RtBlasBuffer_" + std::to_string(BaseIdx);
        InDevice.SetResourceName(BlasBuffers[BaseIdx].get(), BlasName.c_str());
        TotalAsBytes += SizeInfo.accelerationStructureSize;

        auto* VkBlasBuf = static_cast<FVulkanBuffer*>(BlasBuffers[BaseIdx].get());
        VkAccelerationStructureCreateInfoKHR AsCreateInfo{};
        ZeroVulkanStruct(AsCreateInfo, VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR);
        AsCreateInfo.buffer = VkBlasBuf->GetHandle();
        AsCreateInfo.offset = 0;
        AsCreateInfo.size = SizeInfo.accelerationStructureSize;
        AsCreateInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;

        if (CreateAccelerationStructureKHR(LogicalDevice, &AsCreateInfo, nullptr, &BlasHandles[BaseIdx]) != VK_SUCCESS)
        {
            throw std::runtime_error("错误：创建硬件光线追踪 BLAS 失败！");
        }

        VkAccelerationStructureDeviceAddressInfoKHR AddrInfo{};
        ZeroVulkanStruct(AddrInfo, VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR);
        AddrInfo.accelerationStructure = BlasHandles[BaseIdx];
        BlasDeviceAddresses[BaseIdx] = GetAccelerationStructureDeviceAddressKHR(LogicalDevice, &AddrInfo);

        BuildInfo.dstAccelerationStructure = BlasHandles[BaseIdx];

        BlasRangeInfos[BaseIdx] = {};
        BlasRangeInfos[BaseIdx].primitiveCount = TriangleCount;
        BlasRangeInfos[BaseIdx].primitiveOffset = 0;
        BlasRangeInfos[BaseIdx].firstVertex = 0;
        BlasRangeInfos[BaseIdx].transformOffset = 0;
        BlasRangePtrs[BaseIdx] = &BlasRangeInfos[BaseIdx];

        BlasScratchSizes[BaseIdx] = AlignUpAddress(SizeInfo.buildScratchSize, ScratchAlign);
        TotalBlasScratchBytes += BlasScratchSizes[BaseIdx];
    }

    // 分配合并 BLAS Scratch 缓冲（按 minAccelerationStructureScratchOffsetAlignment 严格对齐）
    FRHIBufferDesc BlasScratchDesc{};
    BlasScratchDesc.Size = TotalBlasScratchBytes + ScratchAlign;
    BlasScratchDesc.Usage = ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress;
    BlasScratchDesc.MemoryUsage = ERHIMemoryUsage::GPUOnly;
    auto BlasScratchBuffer = InDevice.CreateBuffer(BlasScratchDesc);

    uint64_t CurScratchAddr = AlignUpAddress(BlasScratchBuffer->GetDeviceAddress(), ScratchAlign);
    for (uint32_t BaseIdx = 0; BaseIdx < BaseMeshCount; ++BaseIdx)
    {
        BlasBuildInfos[BaseIdx].scratchData.deviceAddress = CurScratchAddr;
        CurScratchAddr += BlasScratchSizes[BaseIdx];
    }

    // 2. 打包全场景全部实例为 64B VkAccelerationStructureInstanceKHR (3x4 行主序矩阵转置)
    const std::vector<FGpuInstanceData>& CpuInstances = InGpuScene.GetCpuInstances();
    TlasInstanceCount = static_cast<uint32_t>(CpuInstances.size());

    std::vector<VkAccelerationStructureInstanceKHR> AsInstances(TlasInstanceCount);
    for (uint32_t i = 0; i < TlasInstanceCount; ++i)
    {
        const FGpuInstanceData& Inst = CpuInstances[i];
        VkAccelerationStructureInstanceKHR& AsInst = AsInstances[i];
        std::memset(&AsInst, 0, sizeof(VkAccelerationStructureInstanceKHR));

        // glm::mat4 为列主序 ModelMatrix[Col][Row]，VkTransformMatrixKHR 为 3x4 行主序 matrix[Row][Col]
        for (int Row = 0; Row < 3; ++Row)
        {
            for (int Col = 0; Col < 4; ++Col)
            {
                AsInst.transform.matrix[Row][Col] = Inst.ModelMatrix[Col][Row];
            }
        }
        AsInst.instanceCustomIndex = i & 0xFFFFFFu;
        AsInst.mask = 0xFFu;
        AsInst.instanceShaderBindingTableRecordOffset = 0u;
        AsInst.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        AsInst.accelerationStructureReference = BlasDeviceAddresses[Inst.MeshId];
    }

    FRHIBufferDesc InstBufDesc{};
    InstBufDesc.Size = static_cast<uint64_t>(AsInstances.size()) * sizeof(VkAccelerationStructureInstanceKHR);
    InstBufDesc.Usage = ERHIBufferUsage::AccelerationStructureInput |
                        ERHIBufferUsage::ShaderDeviceAddress |
                        ERHIBufferUsage::TransferDst;
    InstBufDesc.MemoryUsage = ERHIMemoryUsage::GPUOnly;
    auto TlasInstanceBuffer = InDevice.CreateBuffer(InstBufDesc, AsInstances.data());
    check((TlasInstanceBuffer->GetDeviceAddress() % 16ULL) == 0ULL);

    VkAccelerationStructureGeometryInstancesDataKHR InstancesData{};
    ZeroVulkanStruct(InstancesData, VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR);
    InstancesData.arrayOfPointers = VK_FALSE;
    InstancesData.data.deviceAddress = TlasInstanceBuffer->GetDeviceAddress();

    VkAccelerationStructureGeometryKHR TlasGeometry{};
    ZeroVulkanStruct(TlasGeometry, VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR);
    TlasGeometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    TlasGeometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    TlasGeometry.geometry.instances = InstancesData;

    VkAccelerationStructureBuildGeometryInfoKHR TlasBuildInfo{};
    ZeroVulkanStruct(TlasBuildInfo, VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR);
    TlasBuildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    TlasBuildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    TlasBuildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    TlasBuildInfo.geometryCount = 1;
    TlasBuildInfo.pGeometries = &TlasGeometry;

    VkAccelerationStructureBuildSizesInfoKHR TlasSizeInfo{};
    ZeroVulkanStruct(TlasSizeInfo, VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR);
    GetAccelerationStructureBuildSizesKHR(
        LogicalDevice,
        VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
        &TlasBuildInfo,
        &TlasInstanceCount,
        &TlasSizeInfo);

    FRHIBufferDesc TlasBufDesc{};
    TlasBufDesc.Size = TlasSizeInfo.accelerationStructureSize;
    TlasBufDesc.Usage = ERHIBufferUsage::AccelerationStructureStorage | ERHIBufferUsage::ShaderDeviceAddress;
    TlasBufDesc.MemoryUsage = ERHIMemoryUsage::GPUOnly;
    TlasBuffer = InDevice.CreateBuffer(TlasBufDesc);
    InDevice.SetResourceName(TlasBuffer.get(), "RtTlasBuffer");
    TotalAsBytes += TlasSizeInfo.accelerationStructureSize;

    auto* VkTlasBuf = static_cast<FVulkanBuffer*>(TlasBuffer.get());
    VkAccelerationStructureCreateInfoKHR TlasCreateInfo{};
    ZeroVulkanStruct(TlasCreateInfo, VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR);
    TlasCreateInfo.buffer = VkTlasBuf->GetHandle();
    TlasCreateInfo.offset = 0;
    TlasCreateInfo.size = TlasSizeInfo.accelerationStructureSize;
    TlasCreateInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;

    if (CreateAccelerationStructureKHR(LogicalDevice, &TlasCreateInfo, nullptr, &TlasHandle) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建硬件光线追踪 TLAS 失败！");
    }

    FRHIBufferDesc TlasScratchDesc{};
    TlasScratchDesc.Size = TlasSizeInfo.buildScratchSize + ScratchAlign;
    TlasScratchDesc.Usage = ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress;
    TlasScratchDesc.MemoryUsage = ERHIMemoryUsage::GPUOnly;
    auto TlasScratchBuffer = InDevice.CreateBuffer(TlasScratchDesc);

    TlasBuildInfo.dstAccelerationStructure = TlasHandle;
    TlasBuildInfo.scratchData.deviceAddress = AlignUpAddress(TlasScratchBuffer->GetDeviceAddress(), ScratchAlign);

    VkAccelerationStructureBuildRangeInfoKHR TlasRangeInfo{};
    TlasRangeInfo.primitiveCount = TlasInstanceCount;
    TlasRangeInfo.primitiveOffset = 0;
    TlasRangeInfo.firstVertex = 0;
    TlasRangeInfo.transformOffset = 0;
    const VkAccelerationStructureBuildRangeInfoKHR* TlasRangePtr = &TlasRangeInfo;

    // 3. 单次 ImmediateSubmit 完成全部 5 个 BLAS + Sync2 屏障 + 1 个 TLAS 构建
    VulkanDevice->ImmediateSubmit([&](VkCommandBuffer InCmd)
    {
        CmdBuildAccelerationStructuresKHR(
            InCmd,
            static_cast<uint32_t>(BlasBuildInfos.size()),
            BlasBuildInfos.data(),
            BlasRangePtrs.data());

        VkMemoryBarrier2 BlasToTlasBarrier{};
        ZeroVulkanStruct(BlasToTlasBarrier, VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
        BlasToTlasBarrier.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        BlasToTlasBarrier.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        BlasToTlasBarrier.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        BlasToTlasBarrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;

        VkDependencyInfo DepBlasToTlas{};
        ZeroVulkanStruct(DepBlasToTlas, VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
        DepBlasToTlas.memoryBarrierCount = 1;
        DepBlasToTlas.pMemoryBarriers = &BlasToTlasBarrier;
        vkCmdPipelineBarrier2(InCmd, &DepBlasToTlas);

        CmdBuildAccelerationStructuresKHR(
            InCmd,
            1,
            &TlasBuildInfo,
            &TlasRangePtr);

        VkMemoryBarrier2 TlasToComputeBarrier{};
        ZeroVulkanStruct(TlasToComputeBarrier, VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
        TlasToComputeBarrier.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        TlasToComputeBarrier.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        TlasToComputeBarrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        TlasToComputeBarrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;

        VkDependencyInfo DepTlasReady{};
        ZeroVulkanStruct(DepTlasReady, VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
        DepTlasReady.memoryBarrierCount = 1;
        DepTlasReady.pMemoryBarriers = &TlasToComputeBarrier;
        vkCmdPipelineBarrier2(InCmd, &DepTlasReady);
    });

    const auto BuildEnd = std::chrono::high_resolution_clock::now();
    BuildTimeMs = std::chrono::duration<double, std::milli>(BuildEnd - BuildStart).count();
    TotalAsMemoryMb = static_cast<double>(TotalAsBytes) / (1024.0 * 1024.0);
#else
    (void)InDevice;
    (void)InGeometryPool;
    (void)InGpuScene;
#endif
}

void FRayTracingScene::CreateDescriptorResources()
{
#ifdef VK_KHR_acceleration_structure
    const std::array<VkDescriptorSetLayoutBinding, 3> Bindings =
    {{
        { 0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        { 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        { 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,              1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr }
    }};

    VkDescriptorSetLayoutCreateInfo LayoutInfo{};
    ZeroVulkanStruct(LayoutInfo, VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    LayoutInfo.bindingCount = static_cast<uint32_t>(Bindings.size());
    LayoutInfo.pBindings = Bindings.data();

    if (vkCreateDescriptorSetLayout(LogicalDevice, &LayoutInfo, nullptr, &DescriptorSetLayout) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 RayQuery 描述符集布局失败！");
    }

    const std::array<VkDescriptorPoolSize, 3> PoolSizes =
    {{
        { VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1 },
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              1 },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,              1 }
    }};

    VkDescriptorPoolCreateInfo PoolInfo{};
    ZeroVulkanStruct(PoolInfo, VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    PoolInfo.maxSets = 1;
    PoolInfo.poolSizeCount = static_cast<uint32_t>(PoolSizes.size());
    PoolInfo.pPoolSizes = PoolSizes.data();

    if (vkCreateDescriptorPool(LogicalDevice, &PoolInfo, nullptr, &DescriptorPool) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 RayQuery 描述符池失败！");
    }

    VkDescriptorSetAllocateInfo AllocInfo{};
    ZeroVulkanStruct(AllocInfo, VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    AllocInfo.descriptorPool = DescriptorPool;
    AllocInfo.descriptorSetCount = 1;
    AllocInfo.pSetLayouts = &DescriptorSetLayout;

    if (vkAllocateDescriptorSets(LogicalDevice, &AllocInfo, &DescriptorSet) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：分配 RayQuery 描述符集失败！");
    }
#endif
}

void FRayTracingScene::CreateComputePipeline()
{
    VkPushConstantRange PushRange{};
    PushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    PushRange.offset = 0;
    PushRange.size = sizeof(FRayQueryPushConstants);

    VkPipelineLayoutCreateInfo PipeLayoutInfo{};
    ZeroVulkanStruct(PipeLayoutInfo, VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    PipeLayoutInfo.setLayoutCount = 1;
    PipeLayoutInfo.pSetLayouts = &DescriptorSetLayout;
    PipeLayoutInfo.pushConstantRangeCount = 1;
    PipeLayoutInfo.pPushConstantRanges = &PushRange;

    if (vkCreatePipelineLayout(LogicalDevice, &PipeLayoutInfo, nullptr, &PipelineLayout) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 RayQuery 管线布局失败！");
    }

    const std::vector<char> ShaderCode = Utils::ReadSPV("RayQueryShadowAo.comp.spv");
    VkShaderModuleCreateInfo ModInfo{};
    ZeroVulkanStruct(ModInfo, VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    ModInfo.codeSize = ShaderCode.size();
    ModInfo.pCode = reinterpret_cast<const uint32_t*>(ShaderCode.data());

    VkShaderModule ShaderModule = VK_NULL_HANDLE;
    if (vkCreateShaderModule(LogicalDevice, &ModInfo, nullptr, &ShaderModule) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 RayQueryShadowAo ShaderModule 失败！");
    }

    VkPipelineShaderStageCreateInfo StageInfo{};
    ZeroVulkanStruct(StageInfo, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    StageInfo.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    StageInfo.module = ShaderModule;
    StageInfo.pName = "CSRayQueryShadowAo";

    VkComputePipelineCreateInfo PipeInfo{};
    ZeroVulkanStruct(PipeInfo, VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
    PipeInfo.stage = StageInfo;
    PipeInfo.layout = PipelineLayout;

    const VkResult Result = vkCreateComputePipelines(LogicalDevice, VK_NULL_HANDLE, 1, &PipeInfo, nullptr, &ComputePipeline);
    vkDestroyShaderModule(LogicalDevice, ShaderModule, nullptr);

    if (Result != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 RayQueryShadowAo 计算管线失败！");
    }
}

void FRayTracingScene::UpdateInternalDescriptorSet(FRHITexture* InDepthTexture)
{
#ifdef VK_KHR_acceleration_structure
    if (DescriptorSet == VK_NULL_HANDLE || TlasHandle == VK_NULL_HANDLE ||
        InDepthTexture == nullptr || RtShadowAoTexture == nullptr)
    {
        return;
    }

    auto* DepthView = static_cast<FVulkanTextureView*>(InDepthTexture->GetDefaultView());
    auto* RtOutView = static_cast<FVulkanTextureView*>(RtShadowAoTexture->GetDefaultView());

    VkWriteDescriptorSetAccelerationStructureKHR AsWrite{};
    ZeroVulkanStruct(AsWrite, VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR);
    AsWrite.accelerationStructureCount = 1;
    AsWrite.pAccelerationStructures = &TlasHandle;

    VkDescriptorImageInfo DepthInfo{};
    DepthInfo.sampler = VK_NULL_HANDLE;
    DepthInfo.imageView = DepthView->GetHandle();
    DepthInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkDescriptorImageInfo RtOutInfo{};
    RtOutInfo.sampler = VK_NULL_HANDLE;
    RtOutInfo.imageView = RtOutView->GetHandle();
    RtOutInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

    std::array<VkWriteDescriptorSet, 3> Writes{};
    ZeroVulkanStruct(Writes[0], VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    Writes[0].dstSet = DescriptorSet;
    Writes[0].dstBinding = 0;
    Writes[0].descriptorCount = 1;
    Writes[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    Writes[0].pNext = &AsWrite;

    ZeroVulkanStruct(Writes[1], VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    Writes[1].dstSet = DescriptorSet;
    Writes[1].dstBinding = 1;
    Writes[1].descriptorCount = 1;
    Writes[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    Writes[1].pImageInfo = &DepthInfo;

    ZeroVulkanStruct(Writes[2], VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    Writes[2].dstSet = DescriptorSet;
    Writes[2].dstBinding = 2;
    Writes[2].descriptorCount = 1;
    Writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    Writes[2].pImageInfo = &RtOutInfo;

    vkUpdateDescriptorSets(LogicalDevice, static_cast<uint32_t>(Writes.size()), Writes.data(), 0, nullptr);
#else
    (void)InDepthTexture;
#endif
}

void FRayTracingScene::Resize(
    FRHIDevice& InDevice,
    FRHITexture* InDepthTexture,
    uint32_t InWidth,
    uint32_t InHeight)
{
    if (LogicalDevice == VK_NULL_HANDLE || InDepthTexture == nullptr || InWidth == 0U || InHeight == 0U)
    {
        return;
    }

    const bool bSizeChanged = (Width != InWidth) || (Height != InHeight) || (RtShadowAoTexture == nullptr);
    if (bSizeChanged)
    {
        if (RtShadowAoTexture != nullptr)
        {
            InDevice.WaitUntilIdle();
            RtShadowAoTexture.reset();
        }

        Width = InWidth;
        Height = InHeight;

        FRHITextureDesc TexDesc{};
        TexDesc.Width = Width;
        TexDesc.Height = Height;
        TexDesc.MipLevels = 1;
        TexDesc.Format = ERHIFormat::R16G16B16A16_SFLOAT;
        TexDesc.Usage = ERHITextureUsage::Storage | ERHITextureUsage::ShaderResource;
        TexDesc.bTransient = false;

        RtShadowAoTexture = InDevice.CreateTexture(TexDesc);
        InDevice.SetResourceName(RtShadowAoTexture.get(), "RtShadowAoTexture");
        RtShadowAoState = ERHIResourceState::Undefined;

        // 持久 Bindless Set 1 槽位，Resize 时原地更新零槽位泄漏
        if (RtShadowAoSampledSlot == INVALID_BINDLESS_SLOT)
        {
            RtShadowAoSampledSlot = InDevice.RegisterBindlessTexture(RtShadowAoTexture->GetDefaultView());
        }
        else
        {
            InDevice.UpdateBindlessTexture(RtShadowAoSampledSlot, RtShadowAoTexture->GetDefaultView());
        }
    }

    UpdateInternalDescriptorSet(InDepthTexture);
}

void FRayTracingScene::Release()
{
    if (LogicalDevice != VK_NULL_HANDLE)
    {
        if (ComputePipeline != VK_NULL_HANDLE)
        {
            vkDestroyPipeline(LogicalDevice, ComputePipeline, nullptr);
            ComputePipeline = VK_NULL_HANDLE;
        }
        if (PipelineLayout != VK_NULL_HANDLE)
        {
            vkDestroyPipelineLayout(LogicalDevice, PipelineLayout, nullptr);
            PipelineLayout = VK_NULL_HANDLE;
        }
        if (DescriptorPool != VK_NULL_HANDLE)
        {
            vkDestroyDescriptorPool(LogicalDevice, DescriptorPool, nullptr);
            DescriptorPool = VK_NULL_HANDLE;
            DescriptorSet = VK_NULL_HANDLE;
        }
        if (DescriptorSetLayout != VK_NULL_HANDLE)
        {
            vkDestroyDescriptorSetLayout(LogicalDevice, DescriptorSetLayout, nullptr);
            DescriptorSetLayout = VK_NULL_HANDLE;
        }

#ifdef VK_KHR_acceleration_structure
        if (TlasHandle != VK_NULL_HANDLE && DestroyAccelerationStructureKHR != nullptr)
        {
            DestroyAccelerationStructureKHR(LogicalDevice, TlasHandle, nullptr);
            TlasHandle = VK_NULL_HANDLE;
        }
        TlasBuffer.reset();

        for (VkAccelerationStructureKHR& Blas : BlasHandles)
        {
            if (Blas != VK_NULL_HANDLE && DestroyAccelerationStructureKHR != nullptr)
            {
                DestroyAccelerationStructureKHR(LogicalDevice, Blas, nullptr);
            }
            Blas = VK_NULL_HANDLE;
        }
        BlasHandles.clear();
        BlasBuffers.clear();
        BlasDeviceAddresses.clear();
#endif
    }

    RtShadowAoTexture.reset();
    RtShadowAoState = ERHIResourceState::Undefined;
    RtShadowAoSampledSlot = INVALID_BINDLESS_SLOT;

    for (auto& Buf : RtFrameParamsBuffers)
    {
        Buf.Reset();
    }

    Width = 0;
    Height = 0;
    TlasInstanceCount = 0;
    BuildTimeMs = 0.0;
    TotalAsMemoryMb = 0.0;
    LogicalDevice = VK_NULL_HANDLE;
    bIsReady = false;
}

void FRayTracingScene::UpdateFrameData(
    uint32_t InFrameSlot,
    const FCamera& InCamera,
    const glm::vec3& InSunDir,
    bool bInSoftRtShadow,
    float InAoMaxDist)
{
    if (!bIsReady)
    {
        return;
    }

    FRtFrameParams Params{};
    Params.InvViewProjMatrix = glm::inverse(InCamera.GetViewProjMatrix());
    Params.CameraPosAndSunRadius = glm::vec4(InCamera.GetPosition(), bInSoftRtShadow ? 0.0022f : 0.0f);
    Params.SunDirAndAoMaxDist = glm::vec4(glm::normalize(InSunDir), std::max(InAoMaxDist, 0.25f));
    RtFrameParamsBuffers[InFrameSlot].Update(Params);
}

void FRayTracingScene::RecordRayQueryPass(
    FRHICommandList* InCmdList,
    uint32_t InFrameSlot,
    TGpuPtr<FGpuFrameData> InFrameDataAddr,
    uint32_t InFrameIndex,
    bool bInSoftRtShadow,
    bool bInEnableRtAo,
    FRHITexture* InDepthTexture,
    ERHIResourceState& InOutDepthState,
    bool bInManagedByRenderGraph)
{
    if (!bIsReady || InCmdList == nullptr || ComputePipeline == VK_NULL_HANDLE || Width == 0U || Height == 0U)
    {
        return;
    }

    InCmdList->BeginGpuTimestamp("RtRayQuery");
    InCmdList->BeginDebugLabel("Rtx40HardwareRayQueryPass");

    if (!bInManagedByRenderGraph)
    {
        std::vector<FRHITextureBarrier> PreBarriers;
        PreBarriers.reserve(2);
        if (InDepthTexture != nullptr && InOutDepthState != ERHIResourceState::ComputeShaderResource)
        {
            PreBarriers.push_back({ InDepthTexture, InOutDepthState, ERHIResourceState::ComputeShaderResource });
            InOutDepthState = ERHIResourceState::ComputeShaderResource;
        }
        PreBarriers.push_back({ RtShadowAoTexture.get(), RtShadowAoState, ERHIResourceState::UnorderedAccess });
        RtShadowAoState = ERHIResourceState::UnorderedAccess;
        InCmdList->ResourceBarrier(PreBarriers);
    }

    auto* VulkanCmd = static_cast<FVulkanCommandBuffer*>(InCmdList);
    VkCommandBuffer RawCmd = VulkanCmd->GetHandle();

    vkCmdBindPipeline(RawCmd, VK_PIPELINE_BIND_POINT_COMPUTE, ComputePipeline);
    vkCmdBindDescriptorSets(
        RawCmd,
        VK_PIPELINE_BIND_POINT_COMPUTE,
        PipelineLayout,
        0,
        1,
        &DescriptorSet,
        0,
        nullptr);

    FRayQueryPushConstants PC{};
    PC.FrameDataAddr = InFrameDataAddr;
    PC.RtParamsAddr = RtFrameParamsBuffers[InFrameSlot].GetGpuPtr();
    PC.Width = Width;
    PC.Height = Height;
    PC.FrameIndex = InFrameIndex;
    PC.Flags = (bInSoftRtShadow ? 1U : 0U) | (bInEnableRtAo ? 2U : 0U);

    vkCmdPushConstants(
        RawCmd,
        PipelineLayout,
        VK_SHADER_STAGE_COMPUTE_BIT,
        0,
        sizeof(FRayQueryPushConstants),
        &PC);

    vkCmdDispatch(RawCmd, (Width + 7U) / 8U, (Height + 7U) / 8U, 1U);

    if (!bInManagedByRenderGraph)
    {
        InCmdList->ResourceBarrier({
            { RtShadowAoTexture.get(), RtShadowAoState, ERHIResourceState::ShaderResource }
        });
        RtShadowAoState = ERHIResourceState::ShaderResource;
    }

    InCmdList->EndDebugLabel();
    InCmdList->EndGpuTimestamp("RtRayQuery");
}
