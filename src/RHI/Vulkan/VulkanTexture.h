#pragma once
#include "RHI/RHIResources.h"

class FVulkanTexture : public FRHITexture {
public:
    FVulkanTexture(VkImage Image, VmaAllocation Allocation, VmaAllocator Allocator, const FRHITextureDesc& Desc)
        : FRHITexture(Desc), Image(Image), Allocation(Allocation), Allocator(Allocator) {
    }

    virtual ~FVulkanTexture() {
        // 注意：如果是 Swapchain Image，没有 Allocation，不需要销毁
        if (Allocation != VK_NULL_HANDLE && Image != VK_NULL_HANDLE) {
            vmaDestroyImage(Allocator, Image, Allocation);
        }
    }

    VkImage GetImageHandle() const { return Image; }

private:
    VkImage Image;
    VmaAllocation Allocation;
    VmaAllocator Allocator;
};

// 具体的纹理视图 (用于 Descriptor 或 Attachment)
class FVulkanTextureView : public FRHITextureView {
public:
    // 拥有所有权的构造函数
    FVulkanTextureView(VkImageView View, VkDevice Device)
        : View(View), LogicalDevice(Device), bOwnsView(true) {
    }

    // 不拥有所有权的构造函数（用于交换链图像视图）
    FVulkanTextureView(VkImageView View, VkDevice Device, bool bOwnsView)
        : View(View), LogicalDevice(Device), bOwnsView(bOwnsView) {
    }

    virtual ~FVulkanTextureView() {
        if (View != VK_NULL_HANDLE && bOwnsView) {
            vkDestroyImageView(LogicalDevice, View, nullptr);
        }
    }

    VkImageView GetHandle() const { return View; }

private:
    VkImageView View;
    VkDevice LogicalDevice;
    bool bOwnsView;  // 是否拥有 ImageView 的所有权
};