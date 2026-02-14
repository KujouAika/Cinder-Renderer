#include "RHI/Vulkan/VulkanCommandBuffer.h"
#include "RHI/Vulkan/VulkanTexture.h"
#include "RHI/Vulkan/VulkanPipeline.h"

namespace {
    VkAttachmentLoadOp ToVkLoadOp(ERHILoadOp Op) {
        switch (Op) {
        case ERHILoadOp::Load:     return VK_ATTACHMENT_LOAD_OP_LOAD;
        case ERHILoadOp::Clear:    return VK_ATTACHMENT_LOAD_OP_CLEAR;
        case ERHILoadOp::DontCare: return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        default:                   return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        }
    }

    VkAttachmentStoreOp ToVkStoreOp(ERHIStoreOp Op) {
        switch (Op) {
        case ERHIStoreOp::Store:    return VK_ATTACHMENT_STORE_OP_STORE;
        case ERHIStoreOp::DontCare: return VK_ATTACHMENT_STORE_OP_DONT_CARE;
        default:                    return VK_ATTACHMENT_STORE_OP_DONT_CARE;
        }
    }
}

FVulkanCommandBuffer::FVulkanCommandBuffer(VkDevice InLogicalDevice, VkCommandBuffer InCmdBuffer) : LogicalDevice(InLogicalDevice), CmdBuffer(InCmdBuffer)
{
}

FVulkanCommandBuffer::~FVulkanCommandBuffer()
{
}

void FVulkanCommandBuffer::Begin()
{
    VkCommandBufferBeginInfo BeginInfo{};
    ZeroVulkanStruct(BeginInfo, VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    BeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(CmdBuffer, &BeginInfo) != VK_SUCCESS) {
        throw std::runtime_error("failed to begin recording command buffer!");
    }
}

void FVulkanCommandBuffer::BeginRendering(const FRHIRenderingInfo& Info)
{
    std::vector<VkRenderingAttachmentInfo> VkColorAttachments;
    VkColorAttachments.reserve(Info.ColorAttachmentCount);

    for (uint32_t i = 0; i < Info.ColorAttachmentCount; ++i)
    {
        const FRHIColorAttachment& SourceAtt = Info.ColorAttachments[i];

        VkRenderingAttachmentInfo DestAtt{};
        ZeroVulkanStruct(DestAtt, VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
        if (SourceAtt.TextureView)
        {
            auto* VulkanView = static_cast<FVulkanTextureView*>(SourceAtt.TextureView);
            DestAtt.imageView = VulkanView->GetHandle();
        }

        DestAtt.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        DestAtt.loadOp = ToVkLoadOp(SourceAtt.LoadOp);
        DestAtt.storeOp = ToVkStoreOp(SourceAtt.StoreOp);
        DestAtt.clearValue.color = {
            SourceAtt.ClearValue[0],
            SourceAtt.ClearValue[1],
            SourceAtt.ClearValue[2],
            SourceAtt.ClearValue[3]
        };

        VkColorAttachments.push_back(DestAtt);
    }

    VkRenderingInfo RenderingInfo{};
    ZeroVulkanStruct(RenderingInfo, VK_STRUCTURE_TYPE_RENDERING_INFO);
    RenderingInfo.renderArea = {
        { Info.RenderArea.X, Info.RenderArea.Y },
        { Info.RenderArea.Width, Info.RenderArea.Height }
    };
    RenderingInfo.layerCount = Info.LayerCount;
    RenderingInfo.colorAttachmentCount = static_cast<uint32_t>(VkColorAttachments.size());
    RenderingInfo.pColorAttachments = VkColorAttachments.data();
    // RenderingInfo.pDepthAttachment = ...
    vkCmdBeginRendering(CmdBuffer, &RenderingInfo);
}

void FVulkanCommandBuffer::BindPipeline(FRHIPipeline* Pipeline)
{
    auto* VkPipeline = static_cast<FVulkanPipeline*>(Pipeline);
    vkCmdBindPipeline(CmdBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, VkPipeline->GetHandle());
    CurrentPipelineLayout = VkPipeline->GetLayout();
}

void FVulkanCommandBuffer::SetViewport(const FRHIViewport& InViewport)
{
    VkViewport vkViewport{};
    vkViewport.x = InViewport.X;
    vkViewport.y = InViewport.Y; // 如果需要翻转 Y 轴，这里处理 (height 为负)
    vkViewport.width = InViewport.Width;
    vkViewport.height = InViewport.Height;
    vkViewport.minDepth = InViewport.MinDepth;
    vkViewport.maxDepth = InViewport.MaxDepth;

    vkCmdSetViewport(CmdBuffer, 0, 1, &vkViewport);
}

void FVulkanCommandBuffer::SetScissor(const FRHIScissor& InScissor)
{
    VkRect2D Scissor{};
    Scissor.offset = { InScissor.X, InScissor.Y };
    Scissor.extent = { InScissor.Width, InScissor.Height };
    vkCmdSetScissor(CmdBuffer, 0, 1, &Scissor);
}

void FVulkanCommandBuffer::PushConstants(uint32_t Offset, uint32_t Size, const void* Data)
{
    if (CurrentPipelineLayout != VK_NULL_HANDLE)
    {
        vkCmdPushConstants(CmdBuffer, CurrentPipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, Offset, Size, Data);
    }
}

//void FVulkanCommandBuffer::BindVertexBuffer() {}
//
//void FVulkanCommandBuffer::BindIndexBuffer() {}

void FVulkanCommandBuffer::Draw(uint32_t VertexCount, uint32_t InstanceCount, uint32_t FirstVertex, uint32_t FirstInstance)
{
    vkCmdDraw(CmdBuffer, 3, 1, 0, 0);
}

//void VulkanCommandList::DrawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t vertexOffset, uint32_t firstInstance) {
//    vkCmdDrawIndexed(CommandBuffer, indexCount, instanceCount, firstIndex, vertexOffset, firstInstance);
//}

void FVulkanCommandBuffer::EndRendering()
{
    vkCmdEndRendering(CmdBuffer);
}

void FVulkanCommandBuffer::ResourceBarrier(const std::vector<FRHITextureBarrier>& Barriers)
{
}

void FVulkanCommandBuffer::ImageBarrier(VkImage Image, VkImageLayout OldLayout, VkImageLayout NewLayout) const
{
    VkImageMemoryBarrier2 Barrier{};
    ZeroVulkanStruct(Barrier, VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
    Barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    Barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    Barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    Barrier.dstAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
    Barrier.oldLayout = OldLayout;
    Barrier.newLayout = NewLayout;
    Barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    Barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    Barrier.image = Image;
    Barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    Barrier.subresourceRange.baseMipLevel = 0;
    Barrier.subresourceRange.levelCount = 1;
    Barrier.subresourceRange.baseArrayLayer = 0;
    Barrier.subresourceRange.layerCount = 1;

    VkDependencyInfo DependencyInfo{};
    ZeroVulkanStruct(DependencyInfo, VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    DependencyInfo.imageMemoryBarrierCount = 1;
    DependencyInfo.pImageMemoryBarriers = &Barrier;

    vkCmdPipelineBarrier2(CmdBuffer, &DependencyInfo);
}

void FVulkanCommandBuffer::End()
{
    if (vkEndCommandBuffer(CmdBuffer) != VK_SUCCESS) {
        throw std::runtime_error("failed to record command buffer!");
    }
}