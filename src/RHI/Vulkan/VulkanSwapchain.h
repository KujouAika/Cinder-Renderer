#pragma once
#include "RHI/Vulkan/VulkanCommon.h"
#include "RHI/Vulkan/VulkanHandle.h"
#include "RHI/RHISwapchain.h"
#include "RHI/RHIDefinitions.h"
#include <memory>
#include <span>
#include <vector>

class FVulkanDevice;
class FWindow;
class FVulkanTexture;
class FVulkanTextureView;

// 打包支持信息
struct FSwapchainSupportDetails
{
    VkSurfaceCapabilitiesKHR Capabilities{};    // 基础能力（宽高限制、图片数量限制）
    std::vector<VkSurfaceFormatKHR> Formats;    // 支持的像素格式（SRGB, Linear...）
    std::vector<VkPresentModeKHR> PresentModes; // 支持的呈现模式（FIFO, Mailbox...）
};

class FVulkanSwapchain : public FRHISwapchain
{
public:
    FVulkanSwapchain(
        VkInstance& InInstanceRef,
        uint32_t InWidth,
        uint32_t InHeight,
        FVulkanDevice& InDeviceRef,
        FWindow& InWindowRef,
        bool bInRequestHdr10 = false);
    virtual ~FVulkanSwapchain() override;

    virtual void Resize(uint32_t InWidth, uint32_t InHeight) override;
    virtual bool GetNextImage(uint32_t& OutImageIndex, void* InSignalSemaphore) override;
    virtual bool Present(uint32_t InImageIndex, void* InWaitSemaphore) override;

    void Create(VkInstance& InInstanceRef, uint32_t InWidth, uint32_t InHeight);
    void Cleanup();

    virtual ERHIFormat GetFormat() const override
    {
        return VulkanUtils::FromVkFormat(ImageFormat);
    }

    virtual uint32_t GetImageCount() const override
    {
        return static_cast<uint32_t>(Images.size());
    }

    virtual FRHIExtent2D GetExtent() const override
    {
        return { Extent.width, Extent.height };
    }

    virtual bool IsHdr10Active() const override
    {
        return ImageFormat == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
               ColorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT;
    }

    virtual bool IsSrgbFormat() const override
    {
        return ImageFormat == VK_FORMAT_B8G8R8A8_SRGB ||
               ImageFormat == VK_FORMAT_R8G8B8A8_SRGB ||
               ImageFormat == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
    }

    virtual bool SupportsHdrMetadata() const override { return bHdrMetadataApplied; }
    virtual std::string GetFormatName() const override;
    virtual std::string GetColorSpaceName() const override;

    VkSwapchainKHR GetHandle() const { check(Swapchain != VK_NULL_HANDLE); return Swapchain; }
    VkFormat GetVkFormat() const { return ImageFormat; }
    VkColorSpaceKHR GetVkColorSpace() const { return ColorSpace; }
    VkExtent2D GetVkExtent() const { return Extent; }
    bool SupportsTransferSrc() const { return bSupportsTransferSrc; }

    const std::vector<VkImage>& GetImages() const { return Images; }
    const std::vector<TVulkanHandle<VkImageView>>& GetImageViews() const { return ImageViews; }
    virtual FRHITexture* GetCurrentTexture() override;
    virtual FRHITextureView* GetCurrentTextureView() override;

    static FSwapchainSupportDetails QuerySwapChainSupport(VkPhysicalDevice InPhysicalDevice, VkSurfaceKHR InSurface);
    static VkSurfaceFormatKHR ChooseSwapSurfaceFormat(
        std::span<const VkSurfaceFormatKHR> InAvailableFormats,
        bool bInRequestHdr10,
        bool bInSwapchainColorSpaceEnabled);
    static VkPresentModeKHR ChooseSwapPresentMode(std::span<const VkPresentModeKHR> InAvailablePresentModes);
    static VkExtent2D ChooseSwapExtent(const VkSurfaceCapabilitiesKHR& InCapabilities, FWindow& InWindow, int InWidth, int InHeight);

private:
    FVulkanDevice& DeviceRef;
    FWindow& WindowRef;
    VkInstance& InstanceRef;

    VkDevice LogicalDevice = VK_NULL_HANDLE;
    VkPhysicalDevice PhysicalDevice = VK_NULL_HANDLE;

    VkFormat ImageFormat = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR ColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkExtent2D Extent{};
    VkSwapchainKHR Swapchain = VK_NULL_HANDLE;
    bool bRequestHdr10 = false;
    bool bHdrMetadataApplied = false;
    bool bSupportsTransferSrc = false;

    std::vector<VkImage> Images;
    std::vector<TVulkanHandle<VkImageView>> ImageViews;
    std::vector<std::unique_ptr<FVulkanTextureView>> TextureViewWrappers;
    std::vector<std::unique_ptr<FVulkanTexture>> TextureWrappers;
};
