#pragma once
#include "RHI/Vulkan/VulkanCommon.h"
#include "RHI/Vulkan/VulkanHandle.h"
#include "RHI/RHISwapchain.h"
#include "RHI/RHIDefinitions.h"

class FVulkanDevice;
class FWindow;
class FVulkanTextureView;

// 打包支持信息
struct FSwapchainSupportDetails
{
    VkSurfaceCapabilitiesKHR Capabilities;      // 基础能力（宽高限制、图片数量限制）
    std::vector<VkSurfaceFormatKHR> Formats;    // 支持的像素格式（SRGB, Linear...）
    std::vector<VkPresentModeKHR> PresentModes; // 支持的呈现模式（FIFO, Mailbox...）
};

class FVulkanSwapchain: public FRHISwapchain
{
public:
    FVulkanSwapchain(VkInstance& InstanceRef, const uint32_t& InWidth, const uint32_t& InHeight, FVulkanDevice& InDeviceRef, FWindow& InWindowRef);
    virtual ~FVulkanSwapchain();

    virtual void Resize(const uint32_t& Width, const uint32_t& Height) override;
    virtual bool GetNextImage(uint32_t& OutImageIndex, void* InSignalSemaphore) override;
    virtual bool Present(uint32_t ImageIndex, void* InWaitSemaphore) override;

    void Create(VkInstance& InstanceRef, const uint32_t& Width, const uint32_t& Height);
    void Cleanup();

    virtual FRHIFormat GetFormat() const override
    {
        return FRHIFormat::R8G8B8A8_UNORM; // TODO: FRHIFormat 需匹配 SwapchainImageFormat
    }
    virtual uint32_t GetImageCount() const override
    {
        return static_cast<uint32_t>(Images.size());
    }
    virtual FRHIExtent2D GetExtent() const override { return { Extent.width, Extent.height }; }

    VkSwapchainKHR GetHandle() const { check(Swapchain != VK_NULL_HANDLE); return Swapchain; }
    VkFormat GetVkFormat() const { return ImageFormat; }
    VkExtent2D GetVkExtent() const { return Extent; }

    const std::vector<VkImage>& GetImages() const { return Images; }
    const std::vector<TVulkanHandle<VkImageView>>& GetImageViews() const { return ImageViews; }
    virtual FRHITexture* GetCurrentTexture() override;
    virtual FRHITextureView* GetCurrentTextureView() override;

    static FSwapchainSupportDetails QuerySwapChainSupport(VkPhysicalDevice PhysicalDevice, VkSurfaceKHR Surface);
    static VkSurfaceFormatKHR ChooseSwapSurfaceFormat(std::span<const VkSurfaceFormatKHR> AvailableFormats);
    static VkPresentModeKHR ChooseSwapPresentMode(std::span<const VkPresentModeKHR> AvailablePresentModes);
    static VkExtent2D ChooseSwapExtent(const VkSurfaceCapabilitiesKHR& Capabilities, FWindow& Window, const int& Width, const int& Height);

private:
    FVulkanDevice& DeviceRef;
    FWindow& WindowRef;
    VkInstance& InstanceRef;

    VkDevice LogicalDevice;
    VkPhysicalDevice PhysicalDevice;

    VkFormat ImageFormat;
    VkExtent2D Extent;
    VkSwapchainKHR Swapchain = VK_NULL_HANDLE;
    std::vector<VkImage> Images;
    std::vector<TVulkanHandle<VkImageView>> ImageViews;
    std::vector<std::unique_ptr<FVulkanTextureView>> TextureViewWrappers;  // 用于 RHI 抽象
};