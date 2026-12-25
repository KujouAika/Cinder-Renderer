#pragma once
#include "RHI/RHIResources.h"
#include "RHI/Vulkan/VulkanCommon.h"
#include <memory>

// 具体的纹理视图 (用于 Descriptor 或 Attachment)
class FVulkanTextureView : public FRHITextureView
{
public:
    // 拥有所有权的构造函数
    FVulkanTextureView(VkImageView InView, VkDevice InDevice)
        : View(InView)
        , LogicalDevice(InDevice)
        , bOwnsView(true)
    {
    }

    // 可选所有权的构造函数（用于交换链图像视图等外部管理场景）
    FVulkanTextureView(VkImageView InView, VkDevice InDevice, bool bInOwnsView)
        : View(InView)
        , LogicalDevice(InDevice)
        , bOwnsView(bInOwnsView)
    {
    }

    virtual ~FVulkanTextureView() override
    {
        if (View != VK_NULL_HANDLE && bOwnsView)
        {
            vkDestroyImageView(LogicalDevice, View, nullptr);
            View = VK_NULL_HANDLE;
        }
    }

    VkImageView GetHandle() const { return View; }

private:
    VkImageView View = VK_NULL_HANDLE;
    VkDevice LogicalDevice = VK_NULL_HANDLE;
    bool bOwnsView = true;
};

class FVulkanTexture : public FRHITexture
{
public:
    FVulkanTexture(
        VkImage InImage,
        VmaAllocation InAllocation,
        VmaAllocator InAllocator,
        const FRHITextureDesc& InDesc)
        : FRHITexture(InDesc)
        , Image(InImage)
        , Allocation(InAllocation)
        , Allocator(InAllocator)
    {
    }

    virtual ~FVulkanTexture() override
    {
        // 先销毁默认视图，再释放底层图像
        OwnedDefaultView.reset();
        ExternalDefaultView = nullptr;

        // 注意：如果是 Swapchain Image，没有 Allocation，不需要销毁
        if (Allocation != VK_NULL_HANDLE && Image != VK_NULL_HANDLE && Allocator != VK_NULL_HANDLE)
        {
            vmaDestroyImage(Allocator, Image, Allocation);
            Image = VK_NULL_HANDLE;
            Allocation = VK_NULL_HANDLE;
        }
    }

    virtual FRHITextureView* GetDefaultView() const override
    {
        if (OwnedDefaultView)
        {
            return OwnedDefaultView.get();
        }
        return ExternalDefaultView;
    }

    void SetOwnedDefaultView(std::unique_ptr<FVulkanTextureView> InView)
    {
        OwnedDefaultView = std::move(InView);
        ExternalDefaultView = nullptr;
    }

    void SetExternalDefaultView(FVulkanTextureView* InView)
    {
        OwnedDefaultView.reset();
        ExternalDefaultView = InView;
    }

    VkImage GetImageHandle() const { return Image; }

private:
    VkImage Image = VK_NULL_HANDLE;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    VmaAllocator Allocator = VK_NULL_HANDLE;
    std::unique_ptr<FVulkanTextureView> OwnedDefaultView;
    FVulkanTextureView* ExternalDefaultView = nullptr;
};
