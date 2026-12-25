#include "RHI/Vulkan/VulkanCommandBuffer.h"
#include "RHI/Vulkan/VulkanBindlessManager.h"
#include "RHI/Vulkan/VulkanBuffer.h"
#include "RHI/Vulkan/VulkanPipeline.h"
#include "RHI/Vulkan/VulkanProfiler.h"
#include "RHI/Vulkan/VulkanTexture.h"

namespace
{
    struct FSync2ImageState
    {
        VkPipelineStageFlags2 StageMask = VK_PIPELINE_STAGE_2_NONE;
        VkAccessFlags2 AccessMask = VK_ACCESS_2_NONE;
        VkImageLayout Layout = VK_IMAGE_LAYOUT_UNDEFINED;
    };

    struct FSync2BufferState
    {
        VkPipelineStageFlags2 StageMask = VK_PIPELINE_STAGE_2_NONE;
        VkAccessFlags2 AccessMask = VK_ACCESS_2_NONE;
    };

    VkAttachmentLoadOp ToVkLoadOp(ERHILoadOp InOp)
    {
        switch (InOp)
        {
        case ERHILoadOp::Load:     return VK_ATTACHMENT_LOAD_OP_LOAD;
        case ERHILoadOp::Clear:    return VK_ATTACHMENT_LOAD_OP_CLEAR;
        case ERHILoadOp::DontCare: return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        default:                   return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        }
    }

    VkAttachmentStoreOp ToVkStoreOp(ERHIStoreOp InOp)
    {
        switch (InOp)
        {
        case ERHIStoreOp::Store:    return VK_ATTACHMENT_STORE_OP_STORE;
        case ERHIStoreOp::DontCare: return VK_ATTACHMENT_STORE_OP_DONT_CARE;
        default:                    return VK_ATTACHMENT_STORE_OP_DONT_CARE;
        }
    }

    FSync2ImageState TranslateImageState(ERHIResourceState InState, bool bIsSource, bool bSupportsMeshShader, bool bIsComputeOnlyQueue)
    {
        const VkPipelineStageFlags2 MeshStages =
#ifdef VK_EXT_mesh_shader
            (bSupportsMeshShader && !bIsComputeOnlyQueue)
                ? (VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT | VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT)
                : VK_PIPELINE_STAGE_2_NONE;
#else
            VK_PIPELINE_STAGE_2_NONE;
#endif
        const VkPipelineStageFlags2 TaskStage =
#ifdef VK_EXT_mesh_shader
            (bSupportsMeshShader && !bIsComputeOnlyQueue)
                ? VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT
                : VK_PIPELINE_STAGE_2_NONE;
#else
            VK_PIPELINE_STAGE_2_NONE;
#endif
        const VkPipelineStageFlags2 FragStage = bIsComputeOnlyQueue
            ? VK_PIPELINE_STAGE_2_NONE
            : VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        const VkPipelineStageFlags2 VertStage = bIsComputeOnlyQueue
            ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT
            : VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;

        switch (InState)
        {
        case ERHIResourceState::Undefined:
            return { VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE, VK_IMAGE_LAYOUT_UNDEFINED };

        case ERHIResourceState::ColorAttachment:
            return {
                VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                bIsSource
                    ? VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT
                    : (VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT),
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
            };

        case ERHIResourceState::DepthStencilWrite:
            return {
                VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                bIsSource
                    ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                    : (VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT),
                VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
            };

        case ERHIResourceState::DepthStencilRead:
            return {
                VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                bIsSource
                    ? VK_ACCESS_2_NONE
                    : (VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT),
                VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
            };

        case ERHIResourceState::ShaderResource:
            return {
                VertStage | FragStage | MeshStages,
                bIsSource ? VK_ACCESS_2_NONE : VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
            };

        case ERHIResourceState::ComputeShaderResource:
            return {
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | TaskStage,
                bIsSource ? VK_ACCESS_2_NONE : VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
            };

        case ERHIResourceState::ComputeAndFragmentResource:
            return {
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | FragStage | TaskStage,
                bIsSource ? VK_ACCESS_2_NONE : VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
            };

        case ERHIResourceState::UnorderedAccess:
            return {
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                bIsSource
                    ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT
                    : (VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT),
                VK_IMAGE_LAYOUT_GENERAL
            };

        case ERHIResourceState::TransferSrc:
            return {
                VK_PIPELINE_STAGE_2_COPY_BIT,
                bIsSource ? VK_ACCESS_2_NONE : VK_ACCESS_2_TRANSFER_READ_BIT,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
            };

        case ERHIResourceState::TransferDst:
            return {
                VK_PIPELINE_STAGE_2_COPY_BIT,
                VK_ACCESS_2_TRANSFER_WRITE_BIT,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
            };

        case ERHIResourceState::Present:
            return { VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR };

        default:
            return { VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE, VK_IMAGE_LAYOUT_UNDEFINED };
        }
    }

    FSync2BufferState TranslateBufferState(ERHIResourceState InState, bool bIsSource, bool bSupportsMeshShader, bool bIsComputeOnlyQueue)
    {
        const VkPipelineStageFlags2 MeshStages =
#ifdef VK_EXT_mesh_shader
            (bSupportsMeshShader && !bIsComputeOnlyQueue)
                ? (VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT | VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT)
                : VK_PIPELINE_STAGE_2_NONE;
#else
            VK_PIPELINE_STAGE_2_NONE;
#endif
        const VkPipelineStageFlags2 TaskStage =
#ifdef VK_EXT_mesh_shader
            (bSupportsMeshShader && !bIsComputeOnlyQueue)
                ? VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT
                : VK_PIPELINE_STAGE_2_NONE;
#else
            VK_PIPELINE_STAGE_2_NONE;
#endif
        const VkPipelineStageFlags2 FragStage = bIsComputeOnlyQueue
            ? VK_PIPELINE_STAGE_2_NONE
            : VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        const VkPipelineStageFlags2 VertStage = bIsComputeOnlyQueue
            ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT
            : VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;

        switch (InState)
        {
        case ERHIResourceState::Undefined:
            return { VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE };

        case ERHIResourceState::ShaderResource:
            return {
                VertStage | FragStage | MeshStages,
                bIsSource ? VK_ACCESS_2_NONE : (VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_UNIFORM_READ_BIT)
            };

        case ERHIResourceState::ComputeShaderResource:
            return {
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | TaskStage,
                bIsSource ? VK_ACCESS_2_NONE : (VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_UNIFORM_READ_BIT)
            };

        case ERHIResourceState::ComputeAndFragmentResource:
            return {
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | FragStage | TaskStage,
                bIsSource ? VK_ACCESS_2_NONE : (VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_UNIFORM_READ_BIT)
            };

        case ERHIResourceState::UnorderedAccess:
            return {
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                bIsSource
                    ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT
                    : (VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT)
            };

        case ERHIResourceState::TaskShaderUnorderedAccess:
            return {
                (TaskStage != VK_PIPELINE_STAGE_2_NONE) ? TaskStage : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                bIsSource
                    ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT
                    : (VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT)
            };

        case ERHIResourceState::TransferSrc:
            return {
                VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                bIsSource ? VK_ACCESS_2_NONE : VK_ACCESS_2_TRANSFER_READ_BIT
            };

        case ERHIResourceState::TransferDst:
            return {
                VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                VK_ACCESS_2_TRANSFER_WRITE_BIT
            };

        case ERHIResourceState::IndirectArgument:
            return {
                VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
                bIsSource ? VK_ACCESS_2_NONE : VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT
            };

        case ERHIResourceState::IndirectAndTransferSrc:
            return {
                VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
                bIsSource
                    ? VK_ACCESS_2_NONE
                    : (VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT)
            };

        case ERHIResourceState::VertexBuffer:
            return {
                VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT,
                bIsSource ? VK_ACCESS_2_NONE : VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT
            };

        case ERHIResourceState::IndexBuffer:
            return {
                VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT,
                bIsSource ? VK_ACCESS_2_NONE : VK_ACCESS_2_INDEX_READ_BIT
            };

        default:
            return { VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE };
        }
    }
}

FVulkanCommandBuffer::FVulkanCommandBuffer(
    VkDevice InLogicalDevice,
    VkInstance InInstance,
    VkCommandBuffer InCmdBuffer,
    FVulkanBindlessManager* InBindlessManager,
    FVulkanProfiler* InProfiler,
    bool bInSupportsMeshShader,
    bool bInIsComputeOnlyQueue)
    : LogicalDevice(InLogicalDevice)
    , CmdBuffer(InCmdBuffer)
    , BindlessManager(InBindlessManager)
    , Profiler(InProfiler)
    , bSupportsMeshShader(bInSupportsMeshShader)
    , bIsComputeOnlyQueue(bInIsComputeOnlyQueue)
{
    if (InInstance != VK_NULL_HANDLE)
    {
        CmdBeginDebugUtilsLabelFn = reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(
            vkGetInstanceProcAddr(InInstance, "vkCmdBeginDebugUtilsLabelEXT"));
        CmdEndDebugUtilsLabelFn = reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(
            vkGetInstanceProcAddr(InInstance, "vkCmdEndDebugUtilsLabelEXT"));
    }

#ifdef VK_EXT_mesh_shader
    if (bSupportsMeshShader && LogicalDevice != VK_NULL_HANDLE)
    {
        CmdDrawMeshTasksEXTFn = reinterpret_cast<PFN_vkCmdDrawMeshTasksEXT>(
            vkGetDeviceProcAddr(LogicalDevice, "vkCmdDrawMeshTasksEXT"));
        CmdDrawMeshTasksIndirectEXTFn = reinterpret_cast<PFN_vkCmdDrawMeshTasksIndirectEXT>(
            vkGetDeviceProcAddr(LogicalDevice, "vkCmdDrawMeshTasksIndirectEXT"));
        CmdDrawMeshTasksIndirectCountEXTFn = reinterpret_cast<PFN_vkCmdDrawMeshTasksIndirectCountEXT>(
            vkGetDeviceProcAddr(LogicalDevice, "vkCmdDrawMeshTasksIndirectCountEXT"));
    }
#endif
}

FVulkanCommandBuffer::~FVulkanCommandBuffer() = default;

void FVulkanCommandBuffer::Begin()
{
    VkCommandBufferBeginInfo BeginInfo{};
    ZeroVulkanStruct(BeginInfo, VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    BeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

    if (vkBeginCommandBuffer(CmdBuffer, &BeginInfo) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：开始录制 CommandBuffer 失败！");
    }

    CurrentPipelineLayout = VK_NULL_HANDLE;
    CurrentBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    CurrentPushConstantStages = VK_SHADER_STAGE_ALL_GRAPHICS;
}

void FVulkanCommandBuffer::End()
{
    if (vkEndCommandBuffer(CmdBuffer) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：结束录制 CommandBuffer 失败！");
    }
}

void FVulkanCommandBuffer::BeginRendering(const FRHIRenderingInfo& InInfo)
{
    std::vector<VkRenderingAttachmentInfo> VkColorAttachments;
    VkColorAttachments.reserve(InInfo.ColorAttachmentCount);

    for (uint32_t i = 0; i < InInfo.ColorAttachmentCount; ++i)
    {
        const FRHIColorAttachment& SourceAtt = InInfo.ColorAttachments[i];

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
        if (SourceAtt.bUseUintClear)
        {
            DestAtt.clearValue.color.uint32[0] = SourceAtt.ClearUint[0];
            DestAtt.clearValue.color.uint32[1] = SourceAtt.ClearUint[1];
            DestAtt.clearValue.color.uint32[2] = SourceAtt.ClearUint[2];
            DestAtt.clearValue.color.uint32[3] = SourceAtt.ClearUint[3];
        }
        else
        {
            DestAtt.clearValue.color = { {
                SourceAtt.ClearValue[0],
                SourceAtt.ClearValue[1],
                SourceAtt.ClearValue[2],
                SourceAtt.ClearValue[3]
            } };
        }

        VkColorAttachments.push_back(DestAtt);
    }

    VkRenderingAttachmentInfo VkDepthAttachment{};
    bool bHasDepthAttachment = false;
    if (InInfo.DepthAttachment != nullptr && InInfo.DepthAttachment->TextureView != nullptr)
    {
        const FRHIDepthAttachment& SourceDepth = *InInfo.DepthAttachment;
        auto* VulkanDepthView = static_cast<FVulkanTextureView*>(SourceDepth.TextureView);

        ZeroVulkanStruct(VkDepthAttachment, VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO);
        VkDepthAttachment.imageView = VulkanDepthView->GetHandle();
        VkDepthAttachment.imageLayout = SourceDepth.bReadOnly
            ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
            : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        VkDepthAttachment.loadOp = ToVkLoadOp(SourceDepth.LoadOp);
        VkDepthAttachment.storeOp = ToVkStoreOp(SourceDepth.StoreOp);
        VkDepthAttachment.clearValue.depthStencil.depth = SourceDepth.ClearDepth;
        VkDepthAttachment.clearValue.depthStencil.stencil = SourceDepth.ClearStencil;
        bHasDepthAttachment = true;
    }

    VkRenderingInfo RenderingInfo{};
    ZeroVulkanStruct(RenderingInfo, VK_STRUCTURE_TYPE_RENDERING_INFO);
    RenderingInfo.renderArea = {
        { InInfo.RenderArea.X, InInfo.RenderArea.Y },
        { InInfo.RenderArea.Width, InInfo.RenderArea.Height }
    };
    RenderingInfo.layerCount = InInfo.LayerCount;
    RenderingInfo.colorAttachmentCount = static_cast<uint32_t>(VkColorAttachments.size());
    RenderingInfo.pColorAttachments = VkColorAttachments.empty() ? nullptr : VkColorAttachments.data();
    RenderingInfo.pDepthAttachment = bHasDepthAttachment ? &VkDepthAttachment : nullptr;

    vkCmdBeginRendering(CmdBuffer, &RenderingInfo);
}

void FVulkanCommandBuffer::EndRendering()
{
    vkCmdEndRendering(CmdBuffer);
}

void FVulkanCommandBuffer::BindPipeline(FRHIPipeline* InPipeline)
{
    check(InPipeline != nullptr);
    auto* VulkanPipeline = static_cast<FVulkanPipeline*>(InPipeline);
    CurrentBindPoint = VulkanPipeline->GetBindPoint();
    CurrentPipelineLayout = VulkanPipeline->GetLayout();
    CurrentPushConstantStages = VulkanPipeline->GetPushConstantStages();

    vkCmdBindPipeline(CmdBuffer, CurrentBindPoint, VulkanPipeline->GetHandle());
}

void FVulkanCommandBuffer::BindBindlessResources(FRHIPipeline* InPipeline)
{
    check(BindlessManager != nullptr);
    VkPipelineBindPoint BindPoint = CurrentBindPoint;
    if (InPipeline != nullptr)
    {
        auto* VulkanPipeline = static_cast<FVulkanPipeline*>(InPipeline);
        BindPoint = VulkanPipeline->GetBindPoint();
    }
    BindlessManager->Bind(CmdBuffer, BindPoint);
}

void FVulkanCommandBuffer::BindIndexBuffer(FRHIBuffer* InBuffer, uint64_t InOffset, ERHIIndexType InIndexType)
{
    check(InBuffer != nullptr);
    auto* VulkanBuf = static_cast<FVulkanBuffer*>(InBuffer);
    VkIndexType VkIdxType = (InIndexType == ERHIIndexType::UInt16) ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    vkCmdBindIndexBuffer(CmdBuffer, VulkanBuf->GetHandle(), InOffset, VkIdxType);
}

void FVulkanCommandBuffer::SetViewport(const FRHIViewport& InViewport)
{
    VkViewport Viewport{};
    Viewport.x = InViewport.X;
    Viewport.y = InViewport.Y;
    Viewport.width = InViewport.Width;
    Viewport.height = InViewport.Height;
    Viewport.minDepth = InViewport.MinDepth;
    Viewport.maxDepth = InViewport.MaxDepth;

    vkCmdSetViewport(CmdBuffer, 0, 1, &Viewport);
}

void FVulkanCommandBuffer::SetScissor(const FRHIScissor& InScissor)
{
    VkRect2D Scissor{};
    Scissor.offset = { InScissor.X, InScissor.Y };
    Scissor.extent = { InScissor.Width, InScissor.Height };
    vkCmdSetScissor(CmdBuffer, 0, 1, &Scissor);
}

void FVulkanCommandBuffer::PushConstants(uint32_t InOffset, uint32_t InSize, const void* InData)
{
    if (CurrentPipelineLayout != VK_NULL_HANDLE && InData != nullptr && InSize > 0)
    {
        vkCmdPushConstants(CmdBuffer, CurrentPipelineLayout, CurrentPushConstantStages, InOffset, InSize, InData);
    }
}

void FVulkanCommandBuffer::PushConstants(ERHIShaderStage InStages, uint32_t InOffset, uint32_t InSize, const void* InData)
{
    if (CurrentPipelineLayout != VK_NULL_HANDLE && InData != nullptr && InSize > 0)
    {
        VkShaderStageFlags StageFlags = VulkanUtils::ToVkShaderStageFlags(InStages);
        vkCmdPushConstants(CmdBuffer, CurrentPipelineLayout, StageFlags, InOffset, InSize, InData);
    }
}

void FVulkanCommandBuffer::Draw(uint32_t InVertexCount, uint32_t InInstanceCount, uint32_t InFirstVertex, uint32_t InFirstInstance)
{
    vkCmdDraw(CmdBuffer, InVertexCount, InInstanceCount, InFirstVertex, InFirstInstance);
}

void FVulkanCommandBuffer::DrawIndexed(
    uint32_t InIndexCount,
    uint32_t InInstanceCount,
    uint32_t InFirstIndex,
    int32_t InVertexOffset,
    uint32_t InFirstInstance)
{
    vkCmdDrawIndexed(CmdBuffer, InIndexCount, InInstanceCount, InFirstIndex, InVertexOffset, InFirstInstance);
}

void FVulkanCommandBuffer::DrawIndexedIndirect(
    FRHIBuffer* InIndirectBuffer,
    uint64_t InOffset,
    uint32_t InDrawCount,
    uint32_t InStride)
{
    check(InIndirectBuffer != nullptr);
    auto* VulkanIndirect = static_cast<FVulkanBuffer*>(InIndirectBuffer);
    vkCmdDrawIndexedIndirect(CmdBuffer, VulkanIndirect->GetHandle(), InOffset, InDrawCount, InStride);
}

void FVulkanCommandBuffer::DrawIndexedIndirectCount(
    FRHIBuffer* InIndirectBuffer,
    uint64_t InOffset,
    FRHIBuffer* InCountBuffer,
    uint64_t InCountOffset,
    uint32_t InMaxDrawCount,
    uint32_t InStride)
{
    check(InIndirectBuffer != nullptr);
    check(InCountBuffer != nullptr);
    auto* VulkanIndirect = static_cast<FVulkanBuffer*>(InIndirectBuffer);
    auto* VulkanCount = static_cast<FVulkanBuffer*>(InCountBuffer);
    vkCmdDrawIndexedIndirectCount(
        CmdBuffer,
        VulkanIndirect->GetHandle(),
        InOffset,
        VulkanCount->GetHandle(),
        InCountOffset,
        InMaxDrawCount,
        InStride);
}

void FVulkanCommandBuffer::DrawMeshTasks(uint32_t InGroupCountX, uint32_t InGroupCountY, uint32_t InGroupCountZ)
{
#ifdef VK_EXT_mesh_shader
    check(CmdDrawMeshTasksEXTFn != nullptr);
    CmdDrawMeshTasksEXTFn(CmdBuffer, InGroupCountX, InGroupCountY, InGroupCountZ);
#else
    (void)InGroupCountX;
    (void)InGroupCountY;
    (void)InGroupCountZ;
    throw std::runtime_error("错误：当前编译环境不支持 VK_EXT_mesh_shader！");
#endif
}

void FVulkanCommandBuffer::DrawMeshTasksIndirect(
    FRHIBuffer* InIndirectBuffer,
    uint64_t InOffset,
    uint32_t InDrawCount,
    uint32_t InStride)
{
#ifdef VK_EXT_mesh_shader
    check(InIndirectBuffer != nullptr);
    check(CmdDrawMeshTasksIndirectEXTFn != nullptr);
    auto* VulkanIndirect = static_cast<FVulkanBuffer*>(InIndirectBuffer);
    CmdDrawMeshTasksIndirectEXTFn(CmdBuffer, VulkanIndirect->GetHandle(), InOffset, InDrawCount, InStride);
#else
    (void)InIndirectBuffer;
    (void)InOffset;
    (void)InDrawCount;
    (void)InStride;
    throw std::runtime_error("错误：当前编译环境不支持 VK_EXT_mesh_shader！");
#endif
}

void FVulkanCommandBuffer::Dispatch(uint32_t InGroupCountX, uint32_t InGroupCountY, uint32_t InGroupCountZ)
{
    vkCmdDispatch(CmdBuffer, InGroupCountX, InGroupCountY, InGroupCountZ);
}

void FVulkanCommandBuffer::DispatchIndirect(FRHIBuffer* InIndirectBuffer, uint64_t InOffset)
{
    check(InIndirectBuffer != nullptr);
    auto* VulkanIndirect = static_cast<FVulkanBuffer*>(InIndirectBuffer);
    vkCmdDispatchIndirect(CmdBuffer, VulkanIndirect->GetHandle(), InOffset);
}

void FVulkanCommandBuffer::CopyBuffer(
    FRHIBuffer* InSrcBuffer,
    FRHIBuffer* InDstBuffer,
    uint64_t InSrcOffset,
    uint64_t InDstOffset,
    uint64_t InSize)
{
    check(InSrcBuffer != nullptr && InDstBuffer != nullptr);
    auto* VulkanSrc = static_cast<FVulkanBuffer*>(InSrcBuffer);
    auto* VulkanDst = static_cast<FVulkanBuffer*>(InDstBuffer);

    VkBufferCopy CopyRegion{};
    CopyRegion.srcOffset = InSrcOffset;
    CopyRegion.dstOffset = InDstOffset;
    CopyRegion.size = InSize;
    vkCmdCopyBuffer(CmdBuffer, VulkanSrc->GetHandle(), VulkanDst->GetHandle(), 1, &CopyRegion);
}

void FVulkanCommandBuffer::CopyBufferToTexture(
    FRHIBuffer* InSrcBuffer,
    FRHITexture* InDstTexture,
    uint32_t InMipLevel,
    uint64_t InBufferOffset)
{
    check(InSrcBuffer != nullptr && InDstTexture != nullptr);
    auto* VulkanSrc = static_cast<FVulkanBuffer*>(InSrcBuffer);
    auto* VulkanDst = static_cast<FVulkanTexture*>(InDstTexture);
    const FRHITextureDesc& TexDesc = VulkanDst->GetDesc();

    const uint32_t MipWidth = std::max(1U, TexDesc.Width >> InMipLevel);
    const uint32_t MipHeight = std::max(1U, TexDesc.Height >> InMipLevel);

    VkBufferImageCopy CopyRegion{};
    CopyRegion.bufferOffset = InBufferOffset;
    CopyRegion.bufferRowLength = 0;
    CopyRegion.bufferImageHeight = 0;
    CopyRegion.imageSubresource.aspectMask = VulkanUtils::GetImageAspectFlags(TexDesc.Format);
    CopyRegion.imageSubresource.mipLevel = InMipLevel;
    CopyRegion.imageSubresource.baseArrayLayer = 0;
    CopyRegion.imageSubresource.layerCount = 1;
    CopyRegion.imageOffset = { 0, 0, 0 };
    CopyRegion.imageExtent = { MipWidth, MipHeight, 1 };

    vkCmdCopyBufferToImage(
        CmdBuffer,
        VulkanSrc->GetHandle(),
        VulkanDst->GetImageHandle(),
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        &CopyRegion);
}

void FVulkanCommandBuffer::FillBuffer(FRHIBuffer* InDstBuffer, uint64_t InOffset, uint64_t InSize, uint32_t InData)
{
    check(InDstBuffer != nullptr);
    auto* VulkanDst = static_cast<FVulkanBuffer*>(InDstBuffer);
    const VkDeviceSize ActualSize = (InSize == UINT64_MAX) ? VK_WHOLE_SIZE : InSize;
    vkCmdFillBuffer(CmdBuffer, VulkanDst->GetHandle(), InOffset, ActualSize, InData);
}

void FVulkanCommandBuffer::ResourceBarrier(const std::vector<FRHITextureBarrier>& InBarriers)
{
    if (InBarriers.empty())
    {
        return;
    }

    std::vector<VkImageMemoryBarrier2> VkBarriers;
    VkBarriers.reserve(InBarriers.size());

    for (const FRHITextureBarrier& Barrier : InBarriers)
    {
        if (Barrier.Texture == nullptr)
        {
            continue;
        }

        auto* VulkanTex = static_cast<FVulkanTexture*>(Barrier.Texture);
        FSync2ImageState Src = TranslateImageState(Barrier.OldState, true, bSupportsMeshShader, bIsComputeOnlyQueue);
        FSync2ImageState Dst = TranslateImageState(Barrier.NewState, false, bSupportsMeshShader, bIsComputeOnlyQueue);

        // 交换链或新建渲染目标从 Undefined 转换到 ColorAttachment 时：
        // srcStage 使用 COLOR_ATTACHMENT_OUTPUT 与 Acquire 信号量等待阶段对齐，避免布局转换竞争
        if (Barrier.OldState == ERHIResourceState::Undefined &&
            Barrier.NewState == ERHIResourceState::ColorAttachment)
        {
            Src.StageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            Src.AccessMask = VK_ACCESS_2_NONE;
            Dst.StageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            Dst.AccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        }
        // 深度缓冲每帧从 Undefined 转换到 DepthStencilWrite (配合 LoadOp::Clear 丢弃旧深度)：
        // 同步上一帧在 EARLY/LATE_FRAGMENT_TESTS 的深度写入，避免跨帧 WAW 竞争
        else if (Barrier.OldState == ERHIResourceState::Undefined &&
                 Barrier.NewState == ERHIResourceState::DepthStencilWrite)
        {
            Src.StageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
            Src.AccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            Dst.StageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
            Dst.AccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        }
        // 转换至 Present 布局时：将 dstStage 与 srcStage 对齐（例如 COLOR_ATTACHMENT_OUTPUT 或 COPY），
        // 使后续 Submit 中 Present 信号量在对应 stage 触发时能够正确链式覆盖该布局转换，避免 PRESENT_AFTER_WRITE 竞争
        else if (Barrier.NewState == ERHIResourceState::Present && Src.StageMask != VK_PIPELINE_STAGE_2_NONE)
        {
            Dst.StageMask = Src.StageMask;
            Dst.AccessMask = VK_ACCESS_2_NONE;
        }

        VkImageMemoryBarrier2 VkBarrier{};
        ZeroVulkanStruct(VkBarrier, VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
        VkBarrier.srcStageMask = Src.StageMask;
        VkBarrier.srcAccessMask = Src.AccessMask;
        VkBarrier.dstStageMask = Dst.StageMask;
        VkBarrier.dstAccessMask = Dst.AccessMask;
        VkBarrier.oldLayout = Src.Layout;
        VkBarrier.newLayout = Dst.Layout;
        VkBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        VkBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        VkBarrier.image = VulkanTex->GetImageHandle();
        VkBarrier.subresourceRange.aspectMask = VulkanUtils::GetImageAspectFlags(VulkanTex->GetDesc().Format);
        VkBarrier.subresourceRange.baseMipLevel = Barrier.BaseMipLevel;
        VkBarrier.subresourceRange.levelCount = (Barrier.MipCount == UINT32_MAX) ? VK_REMAINING_MIP_LEVELS : Barrier.MipCount;
        VkBarrier.subresourceRange.baseArrayLayer = 0;
        VkBarrier.subresourceRange.layerCount = 1;

        VkBarriers.push_back(VkBarrier);
    }

    if (VkBarriers.empty())
    {
        return;
    }

    VkDependencyInfo DependencyInfo{};
    ZeroVulkanStruct(DependencyInfo, VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    DependencyInfo.imageMemoryBarrierCount = static_cast<uint32_t>(VkBarriers.size());
    DependencyInfo.pImageMemoryBarriers = VkBarriers.data();

    vkCmdPipelineBarrier2(CmdBuffer, &DependencyInfo);
}

void FVulkanCommandBuffer::BufferBarrier(const std::vector<FRHIBufferBarrier>& InBarriers)
{
    if (InBarriers.empty())
    {
        return;
    }

    std::vector<VkBufferMemoryBarrier2> VkBarriers;
    VkBarriers.reserve(InBarriers.size());

    for (const FRHIBufferBarrier& Barrier : InBarriers)
    {
        if (Barrier.Buffer == nullptr)
        {
            continue;
        }

        auto* VulkanBuf = static_cast<FVulkanBuffer*>(Barrier.Buffer);
        FSync2BufferState Src = TranslateBufferState(Barrier.OldState, true, bSupportsMeshShader, bIsComputeOnlyQueue);
        FSync2BufferState Dst = TranslateBufferState(Barrier.NewState, false, bSupportsMeshShader, bIsComputeOnlyQueue);

        VkBufferMemoryBarrier2 VkBarrier{};
        ZeroVulkanStruct(VkBarrier, VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2);
        VkBarrier.srcStageMask = Src.StageMask;
        VkBarrier.srcAccessMask = Src.AccessMask;
        VkBarrier.dstStageMask = Dst.StageMask;
        VkBarrier.dstAccessMask = Dst.AccessMask;
        VkBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        VkBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        VkBarrier.buffer = VulkanBuf->GetHandle();
        VkBarrier.offset = Barrier.Offset;
        VkBarrier.size = (Barrier.Size == UINT64_MAX) ? VK_WHOLE_SIZE : Barrier.Size;

        VkBarriers.push_back(VkBarrier);
    }

    if (VkBarriers.empty())
    {
        return;
    }

    VkDependencyInfo DependencyInfo{};
    ZeroVulkanStruct(DependencyInfo, VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
    DependencyInfo.bufferMemoryBarrierCount = static_cast<uint32_t>(VkBarriers.size());
    DependencyInfo.pBufferMemoryBarriers = VkBarriers.data();

    vkCmdPipelineBarrier2(CmdBuffer, &DependencyInfo);
}

void FVulkanCommandBuffer::BeginDebugLabel(const char* InName, const float InColor[4])
{
    if (CmdBeginDebugUtilsLabelFn != nullptr && InName != nullptr)
    {
        VkDebugUtilsLabelEXT Label{};
        ZeroVulkanStruct(Label, VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT);
        Label.pLabelName = InName;
        if (InColor != nullptr)
        {
            Label.color[0] = InColor[0];
            Label.color[1] = InColor[1];
            Label.color[2] = InColor[2];
            Label.color[3] = InColor[3];
        }
        else
        {
            Label.color[0] = 0.2f;
            Label.color[1] = 0.6f;
            Label.color[2] = 1.0f;
            Label.color[3] = 1.0f;
        }
        CmdBeginDebugUtilsLabelFn(CmdBuffer, &Label);
    }
}

void FVulkanCommandBuffer::EndDebugLabel()
{
    if (CmdEndDebugUtilsLabelFn != nullptr)
    {
        CmdEndDebugUtilsLabelFn(CmdBuffer);
    }
}

void FVulkanCommandBuffer::BeginGpuTimestamp(const char* InName)
{
    if (Profiler != nullptr && InName != nullptr)
    {
        Profiler->BeginScope(CmdBuffer, InName, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);
    }
}

void FVulkanCommandBuffer::EndGpuTimestamp(const char* InName)
{
    if (Profiler != nullptr && InName != nullptr)
    {
        Profiler->EndScope(CmdBuffer, InName, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);
    }
}
