#pragma once
#include "RHI/Vulkan/VulkanCommon.h"
#include "RHI/RHICommandList.h"

class FVulkanBindlessManager;
class FVulkanProfiler;

class FVulkanCommandBuffer : public FRHICommandList
{
public:
    FVulkanCommandBuffer(
        VkDevice InLogicalDevice,
        VkInstance InInstance = VK_NULL_HANDLE,
        VkCommandBuffer InCmdBuffer = VK_NULL_HANDLE,
        FVulkanBindlessManager* InBindlessManager = nullptr,
        FVulkanProfiler* InProfiler = nullptr,
        bool bInSupportsMeshShader = false,
        bool bInIsComputeOnlyQueue = false);
    virtual ~FVulkanCommandBuffer() override;

    void SetHandle(VkCommandBuffer InCmdBuffer) { CmdBuffer = InCmdBuffer; }
    VkCommandBuffer GetHandle() const { return CmdBuffer; }
    VkDevice GetLogicalDevice() const { return LogicalDevice; }

    virtual void Begin() override;
    virtual void End() override;

    virtual void BeginRendering(const FRHIRenderingInfo& InInfo) override;
    virtual void EndRendering() override;

    virtual void BindPipeline(FRHIPipeline* InPipeline) override;
    virtual void BindBindlessResources(FRHIPipeline* InPipeline) override;
    virtual void BindIndexBuffer(FRHIBuffer* InBuffer, uint64_t InOffset = 0, ERHIIndexType InIndexType = ERHIIndexType::UInt32) override;
    virtual void SetViewport(const FRHIViewport& InViewport) override;
    virtual void SetScissor(const FRHIScissor& InScissor) override;
    virtual void PushConstants(uint32_t InOffset, uint32_t InSize, const void* InData) override;
    virtual void PushConstants(ERHIShaderStage InStages, uint32_t InOffset, uint32_t InSize, const void* InData) override;

    virtual void Draw(uint32_t InVertexCount, uint32_t InInstanceCount, uint32_t InFirstVertex, uint32_t InFirstInstance) override;
    virtual void DrawIndexed(uint32_t InIndexCount, uint32_t InInstanceCount, uint32_t InFirstIndex, int32_t InVertexOffset, uint32_t InFirstInstance) override;
    virtual void DrawIndexedIndirect(FRHIBuffer* InIndirectBuffer, uint64_t InOffset, uint32_t InDrawCount, uint32_t InStride) override;
    virtual void DrawIndexedIndirectCount(FRHIBuffer* InIndirectBuffer, uint64_t InOffset, FRHIBuffer* InCountBuffer, uint64_t InCountOffset, uint32_t InMaxDrawCount, uint32_t InStride) override;
    virtual void DrawMeshTasks(uint32_t InGroupCountX, uint32_t InGroupCountY, uint32_t InGroupCountZ) override;
    virtual void DrawMeshTasksIndirect(FRHIBuffer* InIndirectBuffer, uint64_t InOffset, uint32_t InDrawCount, uint32_t InStride) override;
    virtual void Dispatch(uint32_t InGroupCountX, uint32_t InGroupCountY, uint32_t InGroupCountZ) override;
    virtual void DispatchIndirect(FRHIBuffer* InIndirectBuffer, uint64_t InOffset = 0) override;

    virtual void CopyBuffer(FRHIBuffer* InSrcBuffer, FRHIBuffer* InDstBuffer, uint64_t InSrcOffset, uint64_t InDstOffset, uint64_t InSize) override;
    virtual void CopyBufferToTexture(FRHIBuffer* InSrcBuffer, FRHITexture* InDstTexture, uint32_t InMipLevel = 0, uint64_t InBufferOffset = 0) override;
    virtual void FillBuffer(FRHIBuffer* InDstBuffer, uint64_t InOffset, uint64_t InSize, uint32_t InData) override;

    virtual void ResourceBarrier(const std::vector<FRHITextureBarrier>& InBarriers) override;
    virtual void BufferBarrier(const std::vector<FRHIBufferBarrier>& InBarriers) override;

    virtual void BeginDebugLabel(const char* InName, const float InColor[4] = nullptr) override;
    virtual void EndDebugLabel() override;
    virtual void BeginGpuTimestamp(const char* InName) override;
    virtual void EndGpuTimestamp(const char* InName) override;

private:
    VkDevice LogicalDevice = VK_NULL_HANDLE;
    VkCommandBuffer CmdBuffer = VK_NULL_HANDLE;
    FVulkanBindlessManager* BindlessManager = nullptr;
    FVulkanProfiler* Profiler = nullptr;
    VkPipelineLayout CurrentPipelineLayout = VK_NULL_HANDLE;
    VkPipelineBindPoint CurrentBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    VkShaderStageFlags CurrentPushConstantStages = VK_SHADER_STAGE_ALL_GRAPHICS;

    bool bSupportsMeshShader = false;
    bool bIsComputeOnlyQueue = false;
    PFN_vkCmdBeginDebugUtilsLabelEXT CmdBeginDebugUtilsLabelFn = nullptr;
    PFN_vkCmdEndDebugUtilsLabelEXT CmdEndDebugUtilsLabelFn = nullptr;
#ifdef VK_EXT_mesh_shader
    PFN_vkCmdDrawMeshTasksEXT CmdDrawMeshTasksEXTFn = nullptr;
    PFN_vkCmdDrawMeshTasksIndirectEXT CmdDrawMeshTasksIndirectEXTFn = nullptr;
    PFN_vkCmdDrawMeshTasksIndirectCountEXT CmdDrawMeshTasksIndirectCountEXTFn = nullptr;
#endif
};

class FVulkanCommandBufferPool
{
};
