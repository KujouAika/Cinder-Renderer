#include "RHI/Vulkan/VulkanBindlessManager.h"
#include "RHI/Vulkan/VulkanBuffer.h"
#include "RHI/Vulkan/VulkanDevice.h"
#include "RHI/Vulkan/VulkanSampler.h"
#include "RHI/Vulkan/VulkanTexture.h"
#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>

FVulkanBindlessManager::FVulkanBindlessManager(
    FVulkanDevice& InDevice,
    ERHIDescriptorMode InMode,
    const VkPhysicalDeviceDescriptorBufferPropertiesEXT& InDescBufferProps)
    : DeviceRef(InDevice)
    , LogicalDevice(InDevice.GetLogicalDevice())
    , Mode(InMode)
    , DescBufferProps(InDescBufferProps)
{
}

FVulkanBindlessManager::~FVulkanBindlessManager()
{
    Destroy();
}

VkDeviceSize FVulkanBindlessManager::AlignUp(VkDeviceSize InValue, VkDeviceSize InAlignment)
{
    if (InAlignment <= 1)
    {
        return InValue;
    }
    return (InValue + InAlignment - 1) & ~(InAlignment - 1);
}

void FVulkanBindlessManager::Init()
{
    if (bIsInitialized)
    {
        return;
    }

    LogicalDevice = DeviceRef.GetLogicalDevice();

    // 当硬件与设备启用 VK_EXT_mesh_shader 时，为全 4 个 Bindless Set 及 Push Constants 开放 Task/Mesh 阶段访问权限
    BindlessStageFlags =
        VK_SHADER_STAGE_VERTEX_BIT |
        VK_SHADER_STAGE_FRAGMENT_BIT |
        VK_SHADER_STAGE_COMPUTE_BIT;
#ifdef VK_EXT_mesh_shader
    if (DeviceRef.SupportsMeshShader())
    {
        BindlessStageFlags |= VK_SHADER_STAGE_TASK_BIT_EXT | VK_SHADER_STAGE_MESH_BIT_EXT;
    }
#endif

    if (Mode == ERHIDescriptorMode::DescriptorBuffer)
    {
        LoadDescriptorBufferFunctions();
    }

    CreateSetLayouts();
    CreatePipelineLayout();

    if (Mode == ERHIDescriptorMode::DescriptorBuffer)
    {
        CreateDescriptorBuffers();
        std::cout << "Bindless 描述符管理器初始化完成 [模式: VK_EXT_descriptor_buffer]" << std::endl;
    }
    else
    {
        CreateDescriptorPoolAndSets();
        std::cout << "Bindless 描述符管理器初始化完成 [模式: descriptorIndexing UpdateAfterBind VkDescriptorSet]" << std::endl;
    }

    bIsInitialized = true;
}

void FVulkanBindlessManager::Destroy()
{
    if (!bIsInitialized && BindlessPipelineLayout == VK_NULL_HANDLE)
    {
        return;
    }

    SamplerMappedPtr = nullptr;
    ResourceMappedPtr = nullptr;
    SamplerDescriptorBuffer.reset();
    ResourceDescriptorBuffer.reset();

    if (DescriptorPool != VK_NULL_HANDLE && LogicalDevice != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorPool(LogicalDevice, DescriptorPool, nullptr);
        DescriptorPool = VK_NULL_HANDLE;
    }
    DescriptorSets = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE };

    if (BindlessPipelineLayout != VK_NULL_HANDLE && LogicalDevice != VK_NULL_HANDLE)
    {
        vkDestroyPipelineLayout(LogicalDevice, BindlessPipelineLayout, nullptr);
        BindlessPipelineLayout = VK_NULL_HANDLE;
    }

    for (VkDescriptorSetLayout& Layout : SetLayouts)
    {
        if (Layout != VK_NULL_HANDLE && LogicalDevice != VK_NULL_HANDLE)
        {
            vkDestroyDescriptorSetLayout(LogicalDevice, Layout, nullptr);
            Layout = VK_NULL_HANDLE;
        }
    }

    NextSamplerSlot = 0;
    NextTextureSlot = 0;
    NextStorageTextureSlot = 0;
    NextStorageBufferSlot = 0;
    bIsInitialized = false;
}

void FVulkanBindlessManager::LoadDescriptorBufferFunctions()
{
    GetDescriptorSetLayoutSizeEXT = reinterpret_cast<PFN_vkGetDescriptorSetLayoutSizeEXT>(
        vkGetDeviceProcAddr(LogicalDevice, "vkGetDescriptorSetLayoutSizeEXT"));
    GetDescriptorSetLayoutBindingOffsetEXT = reinterpret_cast<PFN_vkGetDescriptorSetLayoutBindingOffsetEXT>(
        vkGetDeviceProcAddr(LogicalDevice, "vkGetDescriptorSetLayoutBindingOffsetEXT"));
    GetDescriptorEXT = reinterpret_cast<PFN_vkGetDescriptorEXT>(
        vkGetDeviceProcAddr(LogicalDevice, "vkGetDescriptorEXT"));
    CmdBindDescriptorBuffersEXT = reinterpret_cast<PFN_vkCmdBindDescriptorBuffersEXT>(
        vkGetDeviceProcAddr(LogicalDevice, "vkCmdBindDescriptorBuffersEXT"));
    CmdSetDescriptorBufferOffsetsEXT = reinterpret_cast<PFN_vkCmdSetDescriptorBufferOffsetsEXT>(
        vkGetDeviceProcAddr(LogicalDevice, "vkCmdSetDescriptorBufferOffsetsEXT"));

    if (!GetDescriptorSetLayoutSizeEXT ||
        !GetDescriptorSetLayoutBindingOffsetEXT ||
        !GetDescriptorEXT ||
        !CmdBindDescriptorBuffersEXT ||
        !CmdSetDescriptorBufferOffsetsEXT)
    {
        throw std::runtime_error("错误：加载 VK_EXT_descriptor_buffer 设备函数指针失败！");
    }
}

void FVulkanBindlessManager::CreateSetLayouts()
{
    struct FSetSpec
    {
        VkDescriptorType Type;
        uint32_t Count;
    };

    const std::array<FSetSpec, 4> Specs =
    {
        FSetSpec{ VK_DESCRIPTOR_TYPE_SAMPLER,        MAX_BINDLESS_SAMPLERS },
        FSetSpec{ VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  MAX_BINDLESS_TEXTURES },
        FSetSpec{ VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  MAX_BINDLESS_STORAGE_TEXTURES },
        FSetSpec{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, MAX_BINDLESS_STORAGE_BUFFERS },
    };

    for (size_t SetIndex = 0; SetIndex < Specs.size(); ++SetIndex)
    {
        VkDescriptorSetLayoutBinding Binding{};
        Binding.binding = 0;
        Binding.descriptorType = Specs[SetIndex].Type;
        Binding.descriptorCount = Specs[SetIndex].Count;
        Binding.stageFlags = BindlessStageFlags;
        Binding.pImmutableSamplers = nullptr;

        VkDescriptorSetLayoutCreateInfo LayoutInfo{};
        ZeroVulkanStruct(LayoutInfo, VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        LayoutInfo.bindingCount = 1;
        LayoutInfo.pBindings = &Binding;

        VkDescriptorBindingFlags BindingFlags =
            VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
            VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
        VkDescriptorSetLayoutBindingFlagsCreateInfo BindingFlagsInfo{};

        if (Mode == ERHIDescriptorMode::DescriptorBuffer)
        {
            // Vulkan 规范要求：Descriptor Buffer 布局严禁同时设置 UPDATE_AFTER_BIND 或 PARTIALLY_BOUND 标志
            LayoutInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
            LayoutInfo.pNext = nullptr;
        }
        else
        {
            ZeroVulkanStruct(BindingFlagsInfo, VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO);
            BindingFlagsInfo.bindingCount = 1;
            BindingFlagsInfo.pBindingFlags = &BindingFlags;

            LayoutInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
            LayoutInfo.pNext = &BindingFlagsInfo;
        }

        if (vkCreateDescriptorSetLayout(LogicalDevice, &LayoutInfo, nullptr, &SetLayouts[SetIndex]) != VK_SUCCESS)
        {
            throw std::runtime_error("错误：创建 Bindless DescriptorSetLayout 失败 (Set " + std::to_string(SetIndex) + ")！");
        }
    }
}

void FVulkanBindlessManager::CreatePipelineLayout()
{
    VkPushConstantRange PushConstantRange{};
    PushConstantRange.stageFlags = BindlessStageFlags;
    PushConstantRange.offset = 0;
    PushConstantRange.size = BINDLESS_PUSH_CONSTANT_SIZE;

    VkPipelineLayoutCreateInfo LayoutInfo{};
    ZeroVulkanStruct(LayoutInfo, VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    LayoutInfo.setLayoutCount = static_cast<uint32_t>(SetLayouts.size());
    LayoutInfo.pSetLayouts = SetLayouts.data();
    LayoutInfo.pushConstantRangeCount = 1;
    LayoutInfo.pPushConstantRanges = &PushConstantRange;

    if (vkCreatePipelineLayout(LogicalDevice, &LayoutInfo, nullptr, &BindlessPipelineLayout) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建全局 Bindless PipelineLayout 失败！");
    }
}

void FVulkanBindlessManager::CreateDescriptorBuffers()
{
    VkDeviceSize Set0Size = 0;
    VkDeviceSize Set1Size = 0;
    VkDeviceSize Set2Size = 0;
    VkDeviceSize Set3Size = 0;

    GetDescriptorSetLayoutSizeEXT(LogicalDevice, SetLayouts[0], &Set0Size);
    GetDescriptorSetLayoutSizeEXT(LogicalDevice, SetLayouts[1], &Set1Size);
    GetDescriptorSetLayoutSizeEXT(LogicalDevice, SetLayouts[2], &Set2Size);
    GetDescriptorSetLayoutSizeEXT(LogicalDevice, SetLayouts[3], &Set3Size);

    GetDescriptorSetLayoutBindingOffsetEXT(LogicalDevice, SetLayouts[0], 0, &Set0Binding0Offset);
    GetDescriptorSetLayoutBindingOffsetEXT(LogicalDevice, SetLayouts[1], 0, &Set1Binding0Offset);
    GetDescriptorSetLayoutBindingOffsetEXT(LogicalDevice, SetLayouts[2], 0, &Set2Binding0Offset);
    GetDescriptorSetLayoutBindingOffsetEXT(LogicalDevice, SetLayouts[3], 0, &Set3Binding0Offset);

    const VkDeviceSize Alignment = std::max<VkDeviceSize>(DescBufferProps.descriptorBufferOffsetAlignment, 1);
    const VkDeviceSize SamplerBufferSize = AlignUp(Set0Size, Alignment);
    const VkDeviceSize Set1AlignedSize = AlignUp(Set1Size, Alignment);
    const VkDeviceSize Set2AlignedSize = AlignUp(Set2Size, Alignment);
    const VkDeviceSize Set3AlignedSize = AlignUp(Set3Size, Alignment);

    Set2BufferOffset = Set1AlignedSize;
    Set3BufferOffset = AlignUp(Set2BufferOffset + Set2AlignedSize, Alignment);
    const VkDeviceSize ResourceBufferSize = Set3BufferOffset + Set3AlignedSize;

    // 1. Sampler Descriptor Buffer (Buffer 0: Set 0)
    FRHIBufferDesc SamplerBufDesc{};
    SamplerBufDesc.Size = SamplerBufferSize;
    SamplerBufDesc.Usage = ERHIBufferUsage::SamplerDescriptorBuffer | ERHIBufferUsage::ShaderDeviceAddress;
    SamplerBufDesc.MemoryUsage = ERHIMemoryUsage::CPUToGPU;
    SamplerBufDesc.bConcurrentQueueAccess = true;
    SamplerDescriptorBuffer = DeviceRef.CreateBuffer(SamplerBufDesc);
    DeviceRef.SetResourceName(SamplerDescriptorBuffer.get(), "SamplerDescriptorBuffer");

    SamplerMappedPtr = static_cast<uint8_t*>(SamplerDescriptorBuffer->Map());
    std::memset(SamplerMappedPtr, 0, static_cast<size_t>(SamplerBufferSize));
    SamplerDescriptorBuffer->Flush(0, SamplerBufferSize);

    // 2. Resource Descriptor Buffer (Buffer 1: Set 1 @ 0, Set 2 @ Set2BufferOffset, Set 3 @ Set3BufferOffset)
    FRHIBufferDesc ResourceBufDesc{};
    ResourceBufDesc.Size = ResourceBufferSize;
    ResourceBufDesc.Usage = ERHIBufferUsage::ResourceDescriptorBuffer | ERHIBufferUsage::ShaderDeviceAddress;
    ResourceBufDesc.MemoryUsage = ERHIMemoryUsage::CPUToGPU;
    ResourceBufDesc.bConcurrentQueueAccess = true;
    ResourceDescriptorBuffer = DeviceRef.CreateBuffer(ResourceBufDesc);
    DeviceRef.SetResourceName(ResourceDescriptorBuffer.get(), "ResourceDescriptorBuffer");

    ResourceMappedPtr = static_cast<uint8_t*>(ResourceDescriptorBuffer->Map());
    std::memset(ResourceMappedPtr, 0, static_cast<size_t>(ResourceBufferSize));
    ResourceDescriptorBuffer->Flush(0, ResourceBufferSize);

    std::cout << "  - DescriptorBuffer 对齐: " << Alignment << " B"
              << " | SamplerDescSize=" << DescBufferProps.samplerDescriptorSize << " B"
              << ", SampledImgDescSize=" << DescBufferProps.sampledImageDescriptorSize << " B"
              << ", StorageImgDescSize=" << DescBufferProps.storageImageDescriptorSize << " B"
              << ", StorageBufDescSize=" << DescBufferProps.storageBufferDescriptorSize << " B" << std::endl;
    std::cout << "  - SamplerBuffer=" << SamplerBufferSize << " B (BDA=0x"
              << std::hex << SamplerDescriptorBuffer->GetDeviceAddress()
              << "), ResourceBuffer=" << std::dec << ResourceBufferSize << " B (BDA=0x"
              << std::hex << ResourceDescriptorBuffer->GetDeviceAddress() << std::dec
              << ", Set2Offset=" << Set2BufferOffset << " B"
              << ", Set3Offset=" << Set3BufferOffset << " B)" << std::endl;
}

void FVulkanBindlessManager::CreateDescriptorPoolAndSets()
{
    const std::array<VkDescriptorPoolSize, 4> PoolSizes =
    {
        VkDescriptorPoolSize{ VK_DESCRIPTOR_TYPE_SAMPLER,        MAX_BINDLESS_SAMPLERS },
        VkDescriptorPoolSize{ VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  MAX_BINDLESS_TEXTURES },
        VkDescriptorPoolSize{ VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  MAX_BINDLESS_STORAGE_TEXTURES },
        VkDescriptorPoolSize{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, MAX_BINDLESS_STORAGE_BUFFERS },
    };

    VkDescriptorPoolCreateInfo PoolInfo{};
    ZeroVulkanStruct(PoolInfo, VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    PoolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    PoolInfo.maxSets = 4;
    PoolInfo.poolSizeCount = static_cast<uint32_t>(PoolSizes.size());
    PoolInfo.pPoolSizes = PoolSizes.data();

    if (vkCreateDescriptorPool(LogicalDevice, &PoolInfo, nullptr, &DescriptorPool) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 Bindless DescriptorPool 失败！");
    }

    VkDescriptorSetAllocateInfo AllocInfo{};
    ZeroVulkanStruct(AllocInfo, VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    AllocInfo.descriptorPool = DescriptorPool;
    AllocInfo.descriptorSetCount = static_cast<uint32_t>(SetLayouts.size());
    AllocInfo.pSetLayouts = SetLayouts.data();

    if (vkAllocateDescriptorSets(LogicalDevice, &AllocInfo, DescriptorSets.data()) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：分配 Bindless DescriptorSets 失败！");
    }
}

uint32_t FVulkanBindlessManager::RegisterSampler(FRHISampler* InSampler)
{
    check(InSampler != nullptr);
    if (NextSamplerSlot >= MAX_BINDLESS_SAMPLERS)
    {
        throw std::runtime_error("错误：Bindless Sampler 槽位已满 (上限 64)！");
    }

    const uint32_t Slot = NextSamplerSlot++;
    auto* VulkanSampler = static_cast<FVulkanSampler*>(InSampler);
    WriteSamplerDescriptor(Slot, VulkanSampler->GetHandle());
    return Slot;
}

uint32_t FVulkanBindlessManager::RegisterTexture(FRHITextureView* InView)
{
    check(InView != nullptr);
    if (NextTextureSlot >= MAX_BINDLESS_TEXTURES)
    {
        throw std::runtime_error("错误：Bindless Texture 槽位已满 (上限 4096)！");
    }

    const uint32_t Slot = NextTextureSlot++;
    auto* VulkanView = static_cast<FVulkanTextureView*>(InView);
    WriteSampledImageDescriptor(Slot, VulkanView->GetHandle());
    return Slot;
}

void FVulkanBindlessManager::UpdateTexture(uint32_t InSlot, FRHITextureView* InView)
{
    check(InView != nullptr);
    if (InSlot >= MAX_BINDLESS_TEXTURES)
    {
        throw std::runtime_error("错误：UpdateBindlessTexture 槽位越界！");
    }

    auto* VulkanView = static_cast<FVulkanTextureView*>(InView);
    WriteSampledImageDescriptor(InSlot, VulkanView->GetHandle());
}

uint32_t FVulkanBindlessManager::RegisterStorageTexture(FRHITextureView* InView)
{
    check(InView != nullptr);
    if (NextStorageTextureSlot >= MAX_BINDLESS_STORAGE_TEXTURES)
    {
        throw std::runtime_error("错误：Bindless StorageTexture 槽位已满 (上限 128)！");
    }

    const uint32_t Slot = NextStorageTextureSlot++;
    auto* VulkanView = static_cast<FVulkanTextureView*>(InView);
    WriteStorageImageDescriptor(Slot, VulkanView->GetHandle());
    return Slot;
}

void FVulkanBindlessManager::UpdateStorageTexture(uint32_t InSlot, FRHITextureView* InView)
{
    check(InView != nullptr);
    if (InSlot >= MAX_BINDLESS_STORAGE_TEXTURES)
    {
        throw std::runtime_error("错误：UpdateBindlessStorageTexture 槽位越界！");
    }

    auto* VulkanView = static_cast<FVulkanTextureView*>(InView);
    WriteStorageImageDescriptor(InSlot, VulkanView->GetHandle());
}

uint32_t FVulkanBindlessManager::RegisterStorageBuffer(FRHIBuffer* InBuffer)
{
    check(InBuffer != nullptr);
    if (NextStorageBufferSlot >= MAX_BINDLESS_STORAGE_BUFFERS)
    {
        throw std::runtime_error("错误：Bindless StorageBuffer 槽位已满 (上限 128)！");
    }

    const uint32_t Slot = NextStorageBufferSlot++;
    WriteStorageBufferDescriptor(Slot, InBuffer);
    return Slot;
}

void FVulkanBindlessManager::UpdateStorageBuffer(uint32_t InSlot, FRHIBuffer* InBuffer)
{
    check(InBuffer != nullptr);
    if (InSlot >= MAX_BINDLESS_STORAGE_BUFFERS)
    {
        throw std::runtime_error("错误：UpdateBindlessStorageBuffer 槽位越界！");
    }

    WriteStorageBufferDescriptor(InSlot, InBuffer);
}

void FVulkanBindlessManager::WriteSamplerDescriptor(uint32_t InSlot, VkSampler InSampler)
{
    if (Mode == ERHIDescriptorMode::DescriptorBuffer)
    {
        VkDescriptorGetInfoEXT GetInfo{};
        ZeroVulkanStruct(GetInfo, VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT);
        GetInfo.type = VK_DESCRIPTOR_TYPE_SAMPLER;
        GetInfo.data.pSampler = &InSampler;

        const VkDeviceSize DescSize = DescBufferProps.samplerDescriptorSize;
        const VkDeviceSize Offset = Set0Binding0Offset + static_cast<VkDeviceSize>(InSlot) * DescSize;
        GetDescriptorEXT(LogicalDevice, &GetInfo, static_cast<size_t>(DescSize), SamplerMappedPtr + Offset);
        SamplerDescriptorBuffer->Flush(Offset, DescSize);
    }
    else
    {
        VkDescriptorImageInfo ImageInfo{};
        ImageInfo.sampler = InSampler;
        ImageInfo.imageView = VK_NULL_HANDLE;
        ImageInfo.imageLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        VkWriteDescriptorSet Write{};
        ZeroVulkanStruct(Write, VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        Write.dstSet = DescriptorSets[0];
        Write.dstBinding = 0;
        Write.dstArrayElement = InSlot;
        Write.descriptorCount = 1;
        Write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        Write.pImageInfo = &ImageInfo;

        vkUpdateDescriptorSets(LogicalDevice, 1, &Write, 0, nullptr);
    }
}

void FVulkanBindlessManager::WriteSampledImageDescriptor(uint32_t InSlot, VkImageView InImageView)
{
    VkDescriptorImageInfo ImageInfo{};
    ImageInfo.sampler = VK_NULL_HANDLE;
    ImageInfo.imageView = InImageView;
    ImageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    if (Mode == ERHIDescriptorMode::DescriptorBuffer)
    {
        VkDescriptorGetInfoEXT GetInfo{};
        ZeroVulkanStruct(GetInfo, VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT);
        GetInfo.type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        GetInfo.data.pSampledImage = &ImageInfo;

        const VkDeviceSize DescSize = DescBufferProps.sampledImageDescriptorSize;
        const VkDeviceSize Offset = Set1Binding0Offset + static_cast<VkDeviceSize>(InSlot) * DescSize;
        GetDescriptorEXT(LogicalDevice, &GetInfo, static_cast<size_t>(DescSize), ResourceMappedPtr + Offset);
        ResourceDescriptorBuffer->Flush(Offset, DescSize);
    }
    else
    {
        VkWriteDescriptorSet Write{};
        ZeroVulkanStruct(Write, VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        Write.dstSet = DescriptorSets[1];
        Write.dstBinding = 0;
        Write.dstArrayElement = InSlot;
        Write.descriptorCount = 1;
        Write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        Write.pImageInfo = &ImageInfo;

        vkUpdateDescriptorSets(LogicalDevice, 1, &Write, 0, nullptr);
    }
}

void FVulkanBindlessManager::WriteStorageImageDescriptor(uint32_t InSlot, VkImageView InImageView)
{
    VkDescriptorImageInfo ImageInfo{};
    ImageInfo.sampler = VK_NULL_HANDLE;
    ImageInfo.imageView = InImageView;
    ImageInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

    if (Mode == ERHIDescriptorMode::DescriptorBuffer)
    {
        VkDescriptorGetInfoEXT GetInfo{};
        ZeroVulkanStruct(GetInfo, VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT);
        GetInfo.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        GetInfo.data.pStorageImage = &ImageInfo;

        const VkDeviceSize DescSize = DescBufferProps.storageImageDescriptorSize;
        const VkDeviceSize Offset = Set2BufferOffset + Set2Binding0Offset + static_cast<VkDeviceSize>(InSlot) * DescSize;
        GetDescriptorEXT(LogicalDevice, &GetInfo, static_cast<size_t>(DescSize), ResourceMappedPtr + Offset);
        ResourceDescriptorBuffer->Flush(Offset, DescSize);
    }
    else
    {
        VkWriteDescriptorSet Write{};
        ZeroVulkanStruct(Write, VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        Write.dstSet = DescriptorSets[2];
        Write.dstBinding = 0;
        Write.dstArrayElement = InSlot;
        Write.descriptorCount = 1;
        Write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        Write.pImageInfo = &ImageInfo;

        vkUpdateDescriptorSets(LogicalDevice, 1, &Write, 0, nullptr);
    }
}

void FVulkanBindlessManager::WriteStorageBufferDescriptor(uint32_t InSlot, FRHIBuffer* InBuffer)
{
    auto* VulkanBuffer = static_cast<FVulkanBuffer*>(InBuffer);

    if (Mode == ERHIDescriptorMode::DescriptorBuffer)
    {
        const uint64_t DeviceAddress = VulkanBuffer->GetDeviceAddress();
        if (DeviceAddress == 0)
        {
            throw std::runtime_error("错误：DescriptorBuffer 模式下注册 StorageBuffer 必须启用 ShaderDeviceAddress！");
        }

        VkDescriptorAddressInfoEXT AddressInfo{};
        ZeroVulkanStruct(AddressInfo, VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT);
        AddressInfo.address = DeviceAddress;
        AddressInfo.range = VulkanBuffer->GetDesc().Size;
        AddressInfo.format = VK_FORMAT_UNDEFINED;

        VkDescriptorGetInfoEXT GetInfo{};
        ZeroVulkanStruct(GetInfo, VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT);
        GetInfo.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        GetInfo.data.pStorageBuffer = &AddressInfo;

        const VkDeviceSize DescSize = DescBufferProps.storageBufferDescriptorSize;
        const VkDeviceSize Offset = Set3BufferOffset + Set3Binding0Offset + static_cast<VkDeviceSize>(InSlot) * DescSize;
        GetDescriptorEXT(LogicalDevice, &GetInfo, static_cast<size_t>(DescSize), ResourceMappedPtr + Offset);
        ResourceDescriptorBuffer->Flush(Offset, DescSize);
    }
    else
    {
        VkDescriptorBufferInfo BufferInfo{};
        BufferInfo.buffer = VulkanBuffer->GetHandle();
        BufferInfo.offset = 0;
        BufferInfo.range = VulkanBuffer->GetDesc().Size;

        VkWriteDescriptorSet Write{};
        ZeroVulkanStruct(Write, VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        Write.dstSet = DescriptorSets[3];
        Write.dstBinding = 0;
        Write.dstArrayElement = InSlot;
        Write.descriptorCount = 1;
        Write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        Write.pBufferInfo = &BufferInfo;

        vkUpdateDescriptorSets(LogicalDevice, 1, &Write, 0, nullptr);
    }
}

void FVulkanBindlessManager::Bind(VkCommandBuffer InCmdBuffer, VkPipelineBindPoint InBindPoint) const
{
    check(bIsInitialized);

    if (Mode == ERHIDescriptorMode::DescriptorBuffer)
    {
        VkDescriptorBufferBindingInfoEXT BindingInfos[2]{};
        ZeroVulkanStruct(BindingInfos[0], VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT);
        BindingInfos[0].address = SamplerDescriptorBuffer->GetDeviceAddress();
        BindingInfos[0].usage = VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT;

        ZeroVulkanStruct(BindingInfos[1], VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT);
        BindingInfos[1].address = ResourceDescriptorBuffer->GetDeviceAddress();
        BindingInfos[1].usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT;

        CmdBindDescriptorBuffersEXT(InCmdBuffer, 2, BindingInfos);

        const uint32_t BufferIndices[4] = { 0, 1, 1, 1 };
        const VkDeviceSize Offsets[4] = { 0, 0, Set2BufferOffset, Set3BufferOffset };
        CmdSetDescriptorBufferOffsetsEXT(
            InCmdBuffer,
            InBindPoint,
            BindlessPipelineLayout,
            0,
            4,
            BufferIndices,
            Offsets);
    }
    else
    {
        vkCmdBindDescriptorSets(
            InCmdBuffer,
            InBindPoint,
            BindlessPipelineLayout,
            0,
            static_cast<uint32_t>(DescriptorSets.size()),
            DescriptorSets.data(),
            0,
            nullptr);
    }
}
