#pragma once

#include "RHI/RHIResources.h"
#include "RHI/Vulkan/VulkanCommon.h"
#include <array>
#include <cstdint>
#include <memory>

class FVulkanDevice;

// =============================================================================
// FVulkanBindlessManager: 双模式全局 Bindless 描述符管理器
//   - Mode A: VK_EXT_descriptor_buffer (SamplerBuffer + ResourceBuffer)
//   - Mode B: Vulkan 1.2 descriptorIndexing UpdateAfterBind (VkDescriptorSet)
// 全局 4-Set 统一布局 (两种模式 Shader 绑定完全一致):
//   - Set 0, Binding 0: SamplerState[]         (最大 64)
//   - Set 1, Binding 0: Texture2D[]            (最大 4096)
//   - Set 2, Binding 0: RWTexture2D[]          (最大 128)
//   - Set 3, Binding 0: RWByteAddressBuffer[]  (最大 128)
//   - Push Constants:   offset=0, size=128B, stages=VERTEX|FRAGMENT|COMPUTE
// =============================================================================
class FVulkanBindlessManager
{
public:
    static constexpr uint32_t MAX_BINDLESS_SAMPLERS = 64;
    static constexpr uint32_t MAX_BINDLESS_TEXTURES = 4096;
    static constexpr uint32_t MAX_BINDLESS_STORAGE_TEXTURES = 128;
    static constexpr uint32_t MAX_BINDLESS_STORAGE_BUFFERS = 128;
    static constexpr uint32_t BINDLESS_PUSH_CONSTANT_SIZE = 128;
    static constexpr VkShaderStageFlags BINDLESS_PUSH_CONSTANT_STAGES =
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;

    FVulkanBindlessManager(
        FVulkanDevice& InDevice,
        ERHIDescriptorMode InMode,
        const VkPhysicalDeviceDescriptorBufferPropertiesEXT& InDescBufferProps);
    ~FVulkanBindlessManager();

    FVulkanBindlessManager(const FVulkanBindlessManager&) = delete;
    FVulkanBindlessManager& operator=(const FVulkanBindlessManager&) = delete;

    void Init();
    void Destroy();

    uint32_t RegisterSampler(FRHISampler* InSampler);
    uint32_t RegisterTexture(FRHITextureView* InView);
    void UpdateTexture(uint32_t InSlot, FRHITextureView* InView);
    uint32_t RegisterStorageTexture(FRHITextureView* InView);
    void UpdateStorageTexture(uint32_t InSlot, FRHITextureView* InView);
    uint32_t RegisterStorageBuffer(FRHIBuffer* InBuffer);
    void UpdateStorageBuffer(uint32_t InSlot, FRHIBuffer* InBuffer);

    void Bind(VkCommandBuffer InCmdBuffer, VkPipelineBindPoint InBindPoint) const;

    ERHIDescriptorMode GetMode() const { return Mode; }
    VkPipelineLayout GetPipelineLayout() const { return BindlessPipelineLayout; }
    VkShaderStageFlags GetPushConstantStages() const { return BINDLESS_PUSH_CONSTANT_STAGES; }

private:
    static VkDeviceSize AlignUp(VkDeviceSize InValue, VkDeviceSize InAlignment);

    void LoadDescriptorBufferFunctions();
    void CreateSetLayouts();
    void CreatePipelineLayout();
    void CreateDescriptorBuffers();
    void CreateDescriptorPoolAndSets();

    void WriteSamplerDescriptor(uint32_t InSlot, VkSampler InSampler);
    void WriteSampledImageDescriptor(uint32_t InSlot, VkImageView InImageView);
    void WriteStorageImageDescriptor(uint32_t InSlot, VkImageView InImageView);
    void WriteStorageBufferDescriptor(uint32_t InSlot, FRHIBuffer* InBuffer);

    FVulkanDevice& DeviceRef;
    VkDevice LogicalDevice = VK_NULL_HANDLE;
    ERHIDescriptorMode Mode = ERHIDescriptorMode::DescriptorSet;
    VkPhysicalDeviceDescriptorBufferPropertiesEXT DescBufferProps{};
    bool bIsInitialized = false;

    // 共享布局：Set 0 (Sampler), Set 1 (SampledImage), Set 2 (StorageImage), Set 3 (StorageBuffer)
    std::array<VkDescriptorSetLayout, 4> SetLayouts{ VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE };
    VkPipelineLayout BindlessPipelineLayout = VK_NULL_HANDLE;

    // Mode A: VK_EXT_descriptor_buffer 函数指针与显存缓冲
    PFN_vkGetDescriptorSetLayoutSizeEXT GetDescriptorSetLayoutSizeEXT = nullptr;
    PFN_vkGetDescriptorSetLayoutBindingOffsetEXT GetDescriptorSetLayoutBindingOffsetEXT = nullptr;
    PFN_vkGetDescriptorEXT GetDescriptorEXT = nullptr;
    PFN_vkCmdBindDescriptorBuffersEXT CmdBindDescriptorBuffersEXT = nullptr;
    PFN_vkCmdSetDescriptorBufferOffsetsEXT CmdSetDescriptorBufferOffsetsEXT = nullptr;

    std::unique_ptr<FRHIBuffer> SamplerDescriptorBuffer;
    std::unique_ptr<FRHIBuffer> ResourceDescriptorBuffer;
    uint8_t* SamplerMappedPtr = nullptr;
    uint8_t* ResourceMappedPtr = nullptr;

    VkDeviceSize Set0Binding0Offset = 0;
    VkDeviceSize Set1Binding0Offset = 0;
    VkDeviceSize Set2Binding0Offset = 0;
    VkDeviceSize Set3Binding0Offset = 0;
    VkDeviceSize Set2BufferOffset = 0;
    VkDeviceSize Set3BufferOffset = 0;

    // Mode B: Vulkan 1.2 descriptorIndexing UpdateAfterBind 池与描述符集
    VkDescriptorPool DescriptorPool = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, 4> DescriptorSets{ VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE };

    // 线性槽位分配计数器
    uint32_t NextSamplerSlot = 0;
    uint32_t NextTextureSlot = 0;
    uint32_t NextStorageTextureSlot = 0;
    uint32_t NextStorageBufferSlot = 0;
};
