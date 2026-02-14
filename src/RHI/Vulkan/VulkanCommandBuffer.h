#pragma once
#include "RHI/Vulkan/VulkanCommon.h"
#include "RHI/RHICommandList.h"

class FVulkanCommandBuffer : public FRHICommandList
{
public:
    FVulkanCommandBuffer(VkDevice InLogicalDevice, VkCommandBuffer InCmdBuffer = VK_NULL_HANDLE);
    virtual ~FVulkanCommandBuffer();

    void SetHandle(VkCommandBuffer InCmdBuffer) { CmdBuffer = InCmdBuffer; }

    virtual void Begin() override;
    virtual void BeginRendering(const FRHIRenderingInfo& Info) override;
    virtual void BindPipeline(FRHIPipeline* Pipeline) override;
    virtual void SetViewport(const FRHIViewport& Viewport) override;
    virtual void SetScissor(const FRHIScissor& Scissor) override;
    virtual void PushConstants(uint32_t Offset, uint32_t Size, const void* Data) override;
    virtual void Draw(uint32_t VertexCount, uint32_t InstanceCount, uint32_t FirstVertex, uint32_t FirstInstance) override;
    virtual void EndRendering() override;
    virtual void ResourceBarrier(const std::vector<FRHITextureBarrier>& Barriers) override; // 实现后取代ImageBarrier并由App调用
    void ImageBarrier(VkImage Image, VkImageLayout OldLayout, VkImageLayout NewLayout) const;
    virtual void End() override;

private:
    VkDevice LogicalDevice;
    VkCommandBuffer CmdBuffer;
    VkPipelineLayout CurrentPipelineLayout = VK_NULL_HANDLE;
};


class FVulkanCommandBufferPool
{
};