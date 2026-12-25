#pragma once
#include "RHI/RHIResources.h"
#include "RHI/Vulkan/VulkanCommon.h"

class FVulkanPipeline : public FRHIPipeline
{
public:
    FVulkanPipeline(
        VkPipeline InPipeline,
        VkPipelineLayout InLayout,
        VkDevice InLogicalDevice,
        VkPipelineBindPoint InBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        VkShaderStageFlags InPushConstantStages = VK_SHADER_STAGE_ALL_GRAPHICS,
        bool bInOwnsLayout = true)
        : Pipeline(InPipeline)
        , Layout(InLayout)
        , LogicalDevice(InLogicalDevice)
        , BindPoint(InBindPoint)
        , PushConstantStages(InPushConstantStages)
        , bOwnsLayout(bInOwnsLayout)
    {
    }

    virtual ~FVulkanPipeline() override
    {
        if (Pipeline != VK_NULL_HANDLE)
        {
            vkDestroyPipeline(LogicalDevice, Pipeline, nullptr);
            Pipeline = VK_NULL_HANDLE;
        }

        if (bOwnsLayout && Layout != VK_NULL_HANDLE)
        {
            vkDestroyPipelineLayout(LogicalDevice, Layout, nullptr);
            Layout = VK_NULL_HANDLE;
        }
    }

    VkPipeline GetHandle() const { return Pipeline; }
    VkPipelineLayout GetLayout() const { return Layout; }
    VkPipelineBindPoint GetBindPoint() const { return BindPoint; }
    VkShaderStageFlags GetPushConstantStages() const { return PushConstantStages; }
    bool OwnsLayout() const { return bOwnsLayout; }

private:
    VkPipeline Pipeline = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkDevice LogicalDevice = VK_NULL_HANDLE;
    VkPipelineBindPoint BindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    VkShaderStageFlags PushConstantStages = VK_SHADER_STAGE_ALL_GRAPHICS;
    bool bOwnsLayout = true;
};
