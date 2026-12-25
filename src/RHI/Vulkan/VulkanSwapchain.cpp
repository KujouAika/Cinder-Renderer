#include "RHI/Vulkan/VulkanSwapchain.h"
#include "RHI/Vulkan/VulkanDevice.h"
#include "RHI/Vulkan/VulkanTexture.h"

FVulkanSwapchain::FVulkanSwapchain(
    VkInstance& InInstanceRef,
    uint32_t InWidth,
    uint32_t InHeight,
    FVulkanDevice& InDeviceRef,
    FWindow& InWindowRef,
    bool bInRequestHdr10)
    : DeviceRef(InDeviceRef)
    , WindowRef(InWindowRef)
    , InstanceRef(InInstanceRef)
    , LogicalDevice(InDeviceRef.GetLogicalDevice())
    , PhysicalDevice(InDeviceRef.GetPhysicalDevice())
    , bRequestHdr10(bInRequestHdr10)
{
    Create(InInstanceRef, InWidth, InHeight);
}

FVulkanSwapchain::~FVulkanSwapchain()
{
    Cleanup();
}

void FVulkanSwapchain::Resize(uint32_t InWidth, uint32_t InHeight)
{
    Create(InstanceRef, InWidth, InHeight);
}

bool FVulkanSwapchain::GetNextImage(uint32_t& OutImageIndex, void* InSignalSemaphore)
{
    VkSemaphore Sem = static_cast<VkSemaphore>(InSignalSemaphore);
    VkResult Result = vkAcquireNextImageKHR(LogicalDevice, Swapchain, UINT64_MAX, Sem, VK_NULL_HANDLE, &OutImageIndex);
    return Result != VK_ERROR_OUT_OF_DATE_KHR;
}

bool FVulkanSwapchain::Present(uint32_t InImageIndex, void* InWaitSemaphore)
{
    return false;
}

void FVulkanSwapchain::Create(VkInstance& InInstanceRef, uint32_t InWidth, uint32_t InHeight)
{
    FSwapchainSupportDetails SupportDetails = QuerySwapChainSupport(PhysicalDevice, DeviceRef.GetSurface());
    VkSurfaceFormatKHR SurfaceFormat = ChooseSwapSurfaceFormat(
        SupportDetails.Formats,
        bRequestHdr10,
        DeviceRef.IsSwapchainColorSpaceEnabled());
    VkPresentModeKHR PresentMode = ChooseSwapPresentMode(SupportDetails.PresentModes);
    VkExtent2D SwapchainExtent = ChooseSwapExtent(SupportDetails.Capabilities, WindowRef, static_cast<int>(InWidth), static_cast<int>(InHeight));

    uint32_t ImageCount = SupportDetails.Capabilities.minImageCount + 1;
    if (SupportDetails.Capabilities.maxImageCount > 0 && ImageCount > SupportDetails.Capabilities.maxImageCount)
    {
        ImageCount = SupportDetails.Capabilities.maxImageCount;
    }

    VkSwapchainCreateInfoKHR CreateInfo{};
    ZeroVulkanStruct(CreateInfo, VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
    CreateInfo.surface = DeviceRef.GetSurface();
    CreateInfo.minImageCount = ImageCount;
    CreateInfo.imageFormat = SurfaceFormat.format;
    CreateInfo.imageColorSpace = SurfaceFormat.colorSpace;
    CreateInfo.imageExtent = SwapchainExtent;
    CreateInfo.imageArrayLayers = 1; // 非 VR 始终为 1
    CreateInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

    if (SupportDetails.Capabilities.supportedUsageFlags & VK_IMAGE_USAGE_SAMPLED_BIT)
    {
        CreateInfo.imageUsage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    }

    // 支持截屏与回读需要 TRANSFER_SRC
    bSupportsTransferSrc = (SupportDetails.Capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    if (bSupportsTransferSrc)
    {
        CreateInfo.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }

    FQueueFamilyIndices Indices = DeviceRef.GetQueueFamilyIndices();
    uint32_t QueueFamilyIndices[] = { Indices.GraphicsFamily.value(), Indices.PresentFamily.value() };

    if (Indices.GraphicsFamily != Indices.PresentFamily)
    {
        // 如果图形和呈现不是同一个队列，使用并发模式避免显式所有权转移
        CreateInfo.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        CreateInfo.queueFamilyIndexCount = 2;
        CreateInfo.pQueueFamilyIndices = QueueFamilyIndices;
    }
    else
    {
        // 最常见情况：独占模式 (性能最佳)
        CreateInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        CreateInfo.queueFamilyIndexCount = 0;
        CreateInfo.pQueueFamilyIndices = nullptr;
    }

    CreateInfo.preTransform = SupportDetails.Capabilities.currentTransform;
    CreateInfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    CreateInfo.presentMode = PresentMode;
    CreateInfo.clipped = VK_TRUE;

    // Resize 复用旧交换链
    VkSwapchainKHR OldSwapchain = Swapchain;
    VkSwapchainKHR NewSwapchain = VK_NULL_HANDLE;
    if (OldSwapchain != VK_NULL_HANDLE)
    {
        CreateInfo.oldSwapchain = OldSwapchain;
    }

    if (vkCreateSwapchainKHR(LogicalDevice, &CreateInfo, nullptr, &NewSwapchain) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建交换链 (Swapchain) 失败！");
    }

    // 先清理旧视图与包装器，再销毁旧交换链
    TextureWrappers.clear();
    TextureViewWrappers.clear();
    ImageViews.clear();

    Swapchain = NewSwapchain;
    if (OldSwapchain != VK_NULL_HANDLE)
    {
        vkDestroySwapchainKHR(LogicalDevice, OldSwapchain, nullptr);
    }

    ImageFormat = SurfaceFormat.format;
    ColorSpace = SurfaceFormat.colorSpace;
    Extent = SwapchainExtent;
    bHdrMetadataApplied = false;

    // 当 HDR10 ST2084 激活且设备支持 VK_EXT_hdr_metadata 时，下发 Rec.2020 主控显示元数据
    if (IsHdr10Active() && DeviceRef.HasHdrMetadataExtension() && DeviceRef.GetSetHdrMetadataEXTFn() != nullptr)
    {
        VkHdrMetadataEXT HdrMetadata{};
        ZeroVulkanStruct(HdrMetadata, VK_STRUCTURE_TYPE_HDR_METADATA_EXT);
        HdrMetadata.displayPrimaryRed = { 0.708f, 0.292f };
        HdrMetadata.displayPrimaryGreen = { 0.170f, 0.797f };
        HdrMetadata.displayPrimaryBlue = { 0.131f, 0.046f };
        HdrMetadata.whitePoint = { 0.3127f, 0.3290f };
        HdrMetadata.maxLuminance = 1000.0f;
        HdrMetadata.minLuminance = 0.001f;
        HdrMetadata.maxContentLightLevel = 1000.0f;
        HdrMetadata.maxFrameAverageLightLevel = 400.0f;

        DeviceRef.GetSetHdrMetadataEXTFn()(LogicalDevice, 1, &Swapchain, &HdrMetadata);
        bHdrMetadataApplied = true;
    }

    vkGetSwapchainImagesKHR(LogicalDevice, Swapchain, &ImageCount, nullptr);
    Images.resize(ImageCount);
    vkGetSwapchainImagesKHR(LogicalDevice, Swapchain, &ImageCount, Images.data());

    const char* OutputModeLabel = IsHdr10Active()
        ? "HDR10 ST2084 (10-bit PQ Rec.2020)"
        : ((ImageFormat == VK_FORMAT_A2B10G10R10_UNORM_PACK32) ? "10-bit SDR (Manual sRGB)" : "8-bit sRGB");

    std::cout << "交换链创建成功！" << std::endl;
    std::cout << "  - 格式: " << GetFormatName() << " (" << ImageFormat << ")" << std::endl;
    std::cout << "  - 色彩空间: " << GetColorSpaceName() << " -> " << OutputModeLabel << std::endl;
    std::cout << "  - VK_EXT_hdr_metadata: "
              << (bHdrMetadataApplied ? "已应用 (1000 nits Rec.2020)" : (DeviceRef.HasHdrMetadataExtension() ? "已支持(未激活HDR10)" : "不可用"))
              << std::endl;
    std::cout << "  - 分辨率: " << Extent.width << "x" << Extent.height << std::endl;
    std::cout << "  - 图像数量: " << Images.size() << std::endl;

    VkImageViewCreateInfo ImageViewCreateInfo{};
    ZeroVulkanStruct(ImageViewCreateInfo, VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    ImageViewCreateInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ImageViewCreateInfo.format = ImageFormat;
    ImageViewCreateInfo.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
    ImageViewCreateInfo.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
    ImageViewCreateInfo.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
    ImageViewCreateInfo.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
    ImageViewCreateInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ImageViewCreateInfo.subresourceRange.baseMipLevel = 0;
    ImageViewCreateInfo.subresourceRange.levelCount = 1;
    ImageViewCreateInfo.subresourceRange.baseArrayLayer = 0;
    ImageViewCreateInfo.subresourceRange.layerCount = 1;

    TVulkanHandle<VkImageView>::FDeleter ImageViewDeleter =
        [](VkDevice InDevice, VkImageView InImageView, const VkAllocationCallbacks* InAllocator)
        {
            vkDestroyImageView(InDevice, InImageView, InAllocator);
        };

    for (size_t i = 0; i < Images.size(); ++i)
    {
        ImageViewCreateInfo.image = Images[i];
        VkImageView ImageViewHandle = VK_NULL_HANDLE;
        if (vkCreateImageView(LogicalDevice, &ImageViewCreateInfo, nullptr, &ImageViewHandle) != VK_SUCCESS)
        {
            throw std::runtime_error("错误：创建交换链 ImageView 失败！");
        }
        ImageViews.emplace_back(LogicalDevice, ImageViewHandle, ImageViewDeleter);
    }

    // 创建非拥有型的 RHI 纹理视图与纹理包装器
    FRHITextureDesc SwapchainTexDesc{};
    SwapchainTexDesc.Width = Extent.width;
    SwapchainTexDesc.Height = Extent.height;
    SwapchainTexDesc.MipLevels = 1;
    SwapchainTexDesc.Format = GetFormat();
    SwapchainTexDesc.Usage = ERHITextureUsage::RenderTarget;
    if (bSupportsTransferSrc)
    {
        SwapchainTexDesc.Usage |= ERHITextureUsage::TransferSrc;
    }

    TextureViewWrappers.reserve(Images.size());
    TextureWrappers.reserve(Images.size());
    for (size_t i = 0; i < ImageViews.size(); ++i)
    {
        auto ViewWrapper = std::make_unique<FVulkanTextureView>(ImageViews[i].Get(), LogicalDevice, false);
        auto TexWrapper = std::make_unique<FVulkanTexture>(Images[i], VK_NULL_HANDLE, VK_NULL_HANDLE, SwapchainTexDesc);
        TexWrapper->SetExternalDefaultView(ViewWrapper.get());

        TextureViewWrappers.push_back(std::move(ViewWrapper));
        TextureWrappers.push_back(std::move(TexWrapper));
    }
}

void FVulkanSwapchain::Cleanup()
{
    TextureWrappers.clear();
    TextureViewWrappers.clear();
    ImageViews.clear();
    Images.clear();

    if (Swapchain != VK_NULL_HANDLE)
    {
        vkDestroySwapchainKHR(LogicalDevice, Swapchain, nullptr);
        Swapchain = VK_NULL_HANDLE;
    }
}

FRHITexture* FVulkanSwapchain::GetCurrentTexture()
{
    const uint32_t CurrentImageIndex = DeviceRef.GetCurrentImageIndex();
    if (CurrentImageIndex < TextureWrappers.size())
    {
        return TextureWrappers[CurrentImageIndex].get();
    }
    return nullptr;
}

FRHITextureView* FVulkanSwapchain::GetCurrentTextureView()
{
    const uint32_t CurrentImageIndex = DeviceRef.GetCurrentImageIndex();
    if (CurrentImageIndex < TextureViewWrappers.size())
    {
        return TextureViewWrappers[CurrentImageIndex].get();
    }
    return nullptr;
}

FSwapchainSupportDetails FVulkanSwapchain::QuerySwapChainSupport(VkPhysicalDevice InPhysicalDevice, VkSurfaceKHR InSurface)
{
    FSwapchainSupportDetails Details;

    // 1. 获取基础能力 (Capabilities)
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(InPhysicalDevice, InSurface, &Details.Capabilities);

    // 2. 获取格式 (Formats)
    uint32_t FormatCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(InPhysicalDevice, InSurface, &FormatCount, nullptr);
    if (FormatCount != 0)
    {
        Details.Formats.resize(FormatCount);
        vkGetPhysicalDeviceSurfaceFormatsKHR(InPhysicalDevice, InSurface, &FormatCount, Details.Formats.data());
    }

    // 3. 获取呈现模式 (Present Modes)
    uint32_t PresentModeCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(InPhysicalDevice, InSurface, &PresentModeCount, nullptr);
    if (PresentModeCount != 0)
    {
        Details.PresentModes.resize(PresentModeCount);
        vkGetPhysicalDeviceSurfacePresentModesKHR(InPhysicalDevice, InSurface, &PresentModeCount, Details.PresentModes.data());
    }

    return Details;
}

std::string FVulkanSwapchain::GetFormatName() const
{
    switch (ImageFormat)
    {
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return "A2B10G10R10_UNORM_PACK32";
    case VK_FORMAT_B8G8R8A8_SRGB:            return "B8G8R8A8_SRGB";
    case VK_FORMAT_B8G8R8A8_UNORM:           return "B8G8R8A8_UNORM";
    case VK_FORMAT_R8G8B8A8_SRGB:            return "R8G8B8A8_SRGB";
    case VK_FORMAT_R8G8B8A8_UNORM:           return "R8G8B8A8_UNORM";
    case VK_FORMAT_R16G16B16A16_SFLOAT:      return "R16G16B16A16_SFLOAT";
    default:                                 return "VkFormat(" + std::to_string(static_cast<int>(ImageFormat)) + ")";
    }
}

std::string FVulkanSwapchain::GetColorSpaceName() const
{
    switch (ColorSpace)
    {
    case VK_COLOR_SPACE_SRGB_NONLINEAR_KHR:  return "SRGB_NONLINEAR_KHR";
    case VK_COLOR_SPACE_HDR10_ST2084_EXT:    return "HDR10_ST2084_EXT";
    case VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT: return "EXTENDED_SRGB_LINEAR_EXT";
    default:                                 return "VkColorSpace(" + std::to_string(static_cast<int>(ColorSpace)) + ")";
    }
}

VkSurfaceFormatKHR FVulkanSwapchain::ChooseSwapSurfaceFormat(
    std::span<const VkSurfaceFormatKHR> InAvailableFormats,
    bool bInRequestHdr10,
    bool bInSwapchainColorSpaceEnabled)
{
    if (InAvailableFormats.empty())
    {
        throw std::runtime_error("错误：未找到任何支持的表面格式 (Surface Format)！");
    }

    if (bInRequestHdr10)
    {
        // 1. 优先寻找 10-bit HDR10 ST2084（仅在启用 VK_EXT_swapchain_colorspace 实例扩展时有效）
        if (bInSwapchainColorSpaceEnabled)
        {
            for (const auto& AvailableFormat : InAvailableFormats)
            {
                if (AvailableFormat.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
                    AvailableFormat.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT)
                {
                    std::cout << "交换链格式: VK_FORMAT_A2B10G10R10_UNORM_PACK32 + HDR10_ST2084_EXT (HDR10 激活)" << std::endl;
                    return AvailableFormat;
                }
            }
        }

        // 2. 次选 10-bit SDR 输出（A2B10G10R10_UNORM_PACK32 + SRGB_NONLINEAR）
        for (const auto& AvailableFormat : InAvailableFormats)
        {
            if (AvailableFormat.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
                AvailableFormat.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            {
                std::cout << "交换链格式: VK_FORMAT_A2B10G10R10_UNORM_PACK32 + SRGB_NONLINEAR (10-bit SDR 回退)" << std::endl;
                return AvailableFormat;
            }
        }

        std::cout << "提示：当前显示器/Surface 未暴露 10-bit 格式，回退至 8-bit sRGB 交换链" << std::endl;
    }

    // 默认优先寻找：B8G8R8A8_SRGB + SRGB_NONLINEAR
    for (const auto& AvailableFormat : InAvailableFormats)
    {
        if (AvailableFormat.format == VK_FORMAT_B8G8R8A8_SRGB &&
            AvailableFormat.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
        {
            std::cout << "交换链格式: VK_FORMAT_B8G8R8A8_SRGB (8-bit sRGB)" << std::endl;
            return AvailableFormat;
        }
    }

    std::cout << "交换链格式: 回退到第一个可用格式" << std::endl;
    return InAvailableFormats[0];
}

VkPresentModeKHR FVulkanSwapchain::ChooseSwapPresentMode(std::span<const VkPresentModeKHR> InAvailablePresentModes)
{
    if (InAvailablePresentModes.empty())
    {
        throw std::runtime_error("错误：未找到任何支持的呈现模式 (Present Mode)！");
    }

    // 优先 Mailbox (三缓冲低延迟无撕裂)
    for (const auto& AvailablePresentMode : InAvailablePresentModes)
    {
        if (AvailablePresentMode == VK_PRESENT_MODE_MAILBOX_KHR)
        {
            std::cout << "呈现模式: Mailbox (最佳)" << std::endl;
            return AvailablePresentMode;
        }
    }

    // 保底 FIFO (垂直同步)
    std::cout << "呈现模式: FIFO (垂直同步)" << std::endl;
    return VK_PRESENT_MODE_FIFO_KHR;
}

VkExtent2D FVulkanSwapchain::ChooseSwapExtent(
    const VkSurfaceCapabilitiesKHR& InCapabilities,
    FWindow& InWindow,
    int InWidth,
    int InHeight)
{
    if (InCapabilities.currentExtent.width != std::numeric_limits<uint32_t>::max())
    {
        return InCapabilities.currentExtent;
    }
    else
    {
        VkExtent2D ActualExtent = {
            static_cast<uint32_t>(InWidth),
            static_cast<uint32_t>(InHeight)
        };

        ActualExtent.width = std::clamp(ActualExtent.width, InCapabilities.minImageExtent.width, InCapabilities.maxImageExtent.width);
        ActualExtent.height = std::clamp(ActualExtent.height, InCapabilities.minImageExtent.height, InCapabilities.maxImageExtent.height);

        return ActualExtent;
    }
}
