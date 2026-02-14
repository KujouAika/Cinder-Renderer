#pragma once
#include "RHI/Vulkan/VulkanCommandBuffer.h"
#include "RHI/Vulkan/VulkanPipeline.h"
#include "RHI/RHIDevice.h"
#include "RHI/Vulkan/VulkanSwapchain.h"

class FVulkanQueue;

struct FQueueFamilyIndices
{
    std::optional<uint32_t> GraphicsFamily;
    std::optional<uint32_t> PresentFamily;
    std::optional<uint32_t> ComputeFamily;

    bool IsComplete() const
    {
        return GraphicsFamily.has_value() && PresentFamily.has_value();
    }
};


struct FSelectionResult
{
    VkPhysicalDevice PhysicalDevice = VK_NULL_HANDLE;
    FQueueFamilyIndices Indices;
    int Score = 0;
};


class FVulkanDevice: public FRHIDevice
{
public:
    FVulkanDevice(FWindow& WindowObj);
    ~FVulkanDevice();

    virtual void Init() override;
    virtual void Destroy() override;
    virtual void Resize(const uint32_t& Width, const uint32_t& Height) override;
    virtual FRHICommandList* BeginFrame() override;
    virtual void EndFrame() override;
    virtual void WaitUntilIdle() override;

    virtual FRHISwapchain* GetSwapchain() override { check(Swapchain); return Swapchain.get(); }
    virtual FRHIPipeline* GetTrianglePipeline() override { return TrianglePipeline.get(); }

    // 资源创建接口
    virtual std::unique_ptr<FRHIBuffer> CreateBuffer(const FRHIBufferDesc& Desc, const void* InitialData = nullptr) override;
    virtual std::unique_ptr<FRHITexture> CreateTexture(const FRHITextureDesc& Desc) override;

    uint32_t GetCurrentImageIndex() const;
    //virtual std::shared_ptr<FRHIPipeline> CreateGraphicsPipeline(const FRHIPipelineDesc& Desc) override;
    //virtual std::shared_ptr<FRHIShader> CreateShader(const std::vector<char>& Code, EShaderType Type) override;

    VkSurfaceKHR GetSurface() const { check(Surface != VK_NULL_HANDLE); return Surface; }
    VkPhysicalDevice GetPhysicalDevice() const { check(PhysicalDevice != VK_NULL_HANDLE); return PhysicalDevice; }
    VkDevice GetLogicalDevice() const { check(LogicalDevice != VK_NULL_HANDLE); return LogicalDevice; }
    FQueueFamilyIndices GetQueueFamilyIndices() const { return QueueIndices; }
    FVulkanSwapchain& GetVulkanSwapchain() const { check(Swapchain); return *Swapchain; }

    // Imageless Framebuffer 支持查询
    bool SupportsImagelessFramebuffer() const { return bSupportsImagelessFramebuffer; }

    static FSelectionResult Select(VkInstance Instance, VkSurfaceKHR Surface);

private:
    static FQueueFamilyIndices FindQueueFamilies(VkPhysicalDevice Device, VkSurfaceKHR Surface);
    static bool CheckDeviceExtensionSupport(VkPhysicalDevice Device);
    static int RateDeviceSuitability(VkPhysicalDevice Device, VkSurfaceKHR Surface);

    void CreateInstance();
    void SetupDebugMessenger();
    void CreateSurface();
    void PickPhysicalDevice();
    void CreateLogicalDevice();

    void CreateAllocator();
    void TestVMA() const;

    VkShaderModule CreateShaderModule(const std::vector<char>& InCode) const;
    void CreatePipelineLayout();
    void CreateGraphicsPipeline();
    void CreateCommandPool();
    void CreateCommandBuffers();
    void CreateSyncObjects();

    FWindow& WindowRef;

    VkInstance Instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT DebugMessenger = VK_NULL_HANDLE;
    VkSurfaceKHR Surface = VK_NULL_HANDLE;
    VkPhysicalDevice PhysicalDevice = VK_NULL_HANDLE;
    VkDevice LogicalDevice = VK_NULL_HANDLE;
    FQueueFamilyIndices QueueIndices;
    VmaAllocator Allocator = VK_NULL_HANDLE;

    VkPipelineLayout PipelineLayout = VK_NULL_HANDLE;
    VkPipeline GraphicsPipeline = VK_NULL_HANDLE;
    std::unique_ptr<FVulkanPipeline> TrianglePipeline;

    std::unique_ptr<FVulkanQueue> GraphicsQueue;
    std::unique_ptr<FVulkanQueue> PresentQueue;
    std::unique_ptr<FVulkanQueue> ComputeQueue;
    std::unique_ptr<FVulkanSwapchain> Swapchain;
    std::unique_ptr<FVulkanCommandBuffer> CurrentFrameCmdList;

    uint32_t CurrentImageIndex = 0;
    VkCommandPool CommandPool = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> CommandBuffers;

    std::vector<VkSemaphore> ImageAvailableSemaphores;
    std::vector<VkSemaphore> PresentSemaphores;
    VkSemaphore GraphicsTimelineSemaphore = VK_NULL_HANDLE;
    uint64_t CurrentCpuFrame = 0;
    uint64_t CurrentGpuFrame = 0;

    // Imageless Framebuffer 扩展支持
    bool bSupportsImagelessFramebuffer = false;
};