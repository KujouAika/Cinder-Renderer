#pragma once
#include "RHI/RHIResources.h"

class FVulkanPipeline : public FRHIPipeline {
public:
    FVulkanPipeline(VkPipeline pipeline, VkPipelineLayout layout, VkDevice device)
        : Pipeline(pipeline), Layout(layout), LogicalDevice(device) {
    }

    virtual ~FVulkanPipeline() {
        if (Pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(LogicalDevice, Pipeline, nullptr);
        }
        // PipelineLayout 通常由 Cache 或单独管理，简单起见这里也可以销毁
        if (Layout != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(LogicalDevice, Layout, nullptr);
        }
    }

    VkPipeline GetHandle() const { return Pipeline; }
    VkPipelineLayout GetLayout() const { return Layout; }

private:
    VkPipeline Pipeline;
    VkPipelineLayout Layout;
    VkDevice LogicalDevice;
};