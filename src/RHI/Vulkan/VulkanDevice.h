#pragma once
#include "RHI/Vulkan/VulkanCommandBuffer.h"
#include "RHI/Vulkan/VulkanPipeline.h"
#include "RHI/Vulkan/VulkanSwapchain.h"
#include "RHI/RHIDevice.h"
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class FVulkanBindlessManager;
class FVulkanGplCache;
class FVulkanProfiler;
class FVulkanQueue;
class FWindow;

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

class FVulkanDevice : public FRHIDevice
{
public:
    explicit FVulkanDevice(
        FWindow& InWindowObj,
        bool bInEnableSyncValidation = false,
        ERHIDescriptorMode InRequestedDescriptorMode = ERHIDescriptorMode::DescriptorBuffer,
        bool bInRequestHdr10 = false,
        ERHIPsoMode InRequestedPsoMode = ERHIPsoMode::Gpl);
    virtual ~FVulkanDevice() override;

    virtual void Init() override;
    virtual void Destroy() override;
    virtual void Resize(uint32_t InWidth, uint32_t InHeight) override;
    virtual FRHICommandList* BeginFrame() override;
    virtual void EndFrame() override;
    virtual void WaitUntilIdle() override;

    virtual FRHISwapchain* GetSwapchain() override { check(Swapchain); return Swapchain.get(); }
    virtual FRHIPipeline* GetTrianglePipeline() override { return TrianglePipeline.get(); }
    virtual uint32_t GetCurrentFrameIndex() const override { return static_cast<uint32_t>(CurrentCpuFrame % MAX_FRAMES_IN_FLIGHT); }

    // 资源创建接口
    virtual std::unique_ptr<FRHIBuffer> CreateBuffer(const FRHIBufferDesc& InDesc, const void* InInitialData = nullptr) override;
    virtual std::unique_ptr<FRHITexture> CreateTexture(const FRHITextureDesc& InDesc) override;
    virtual std::unique_ptr<FRHITextureView> CreateTextureView(FRHITexture* InTexture, uint32_t InBaseMip = 0, uint32_t InMipCount = 1) override;
    virtual std::unique_ptr<FRHISampler> CreateSampler(const FRHISamplerDesc& InDesc) override;
    virtual std::unique_ptr<FRHIPipeline> CreateGraphicsPipeline(const FRHIGraphicsPipelineDesc& InDesc) override;
    virtual std::unique_ptr<FRHIPipeline> CreateComputePipeline(const FRHIComputePipelineDesc& InDesc) override;
    virtual void UploadTextureData(FRHITexture* InTexture, const void* InData, uint64_t InDataSize, uint32_t InMipLevel = 0) override;
    virtual void UploadTextureWithMipmaps(FRHITexture* InTexture, const void* InMip0Data, uint64_t InMip0Size) override;

    // Bindless 描述符与硬件特性查询接口
    virtual ERHIDescriptorMode GetDescriptorMode() const override { return ActiveDescriptorMode; }
    virtual bool SupportsDescriptorBuffer() const override { return bSupportsDescriptorBuffer; }
    virtual bool SupportsMeshShader() const override { return bSupportsMeshShader; }
    virtual bool SupportsBufferInt64Atomics() const override { return bSupportsBufferInt64Atomics; }
    virtual bool SupportsGraphicsPipelineLibrary() const override { return bSupportsGpl; }
    virtual bool IsGplEnabled() const override { return bGplEnabled; }
    virtual FGplStats GetGplStats() const override;
    virtual void RunGplBenchmark() override;

    // Stage 19: RTX 40 硬件光线追踪 (RayQuery / SER / OMM) 与独立异步计算队列能力查询
    virtual bool SupportsRayQuery() const override { return bSupportsRayQuery; }
    virtual bool SupportsSer() const override { return bSupportsSer; }
    virtual bool SupportsOmm() const override { return bSupportsOmm; }
    virtual const char* GetSerReorderingHintName() const override;
    virtual bool HasDedicatedAsyncCompute() const override;
    virtual FRHICommandList* BeginAsyncCompute() override;
    virtual void SubmitAsyncCompute() override;
    virtual void SplitGraphicsBeforeAsyncWait() override;
    uint32_t GetMinAsScratchOffsetAlignment() const { return MinAsScratchOffsetAlignment; }
    bool SupportsImageInt64Atomics() const { return bSupportsImageInt64Atomics; }
    virtual uint32_t RegisterBindlessSampler(FRHISampler* InSampler) override;
    virtual uint32_t RegisterBindlessTexture(FRHITextureView* InView) override;
    virtual void UpdateBindlessTexture(uint32_t InSlot, FRHITextureView* InView) override;
    virtual uint32_t RegisterBindlessStorageTexture(FRHITextureView* InView) override;
    virtual void UpdateBindlessStorageTexture(uint32_t InSlot, FRHITextureView* InView) override;
    virtual uint32_t RegisterBindlessStorageBuffer(FRHIBuffer* InBuffer) override;
    virtual void UpdateBindlessStorageBuffer(uint32_t InSlot, FRHIBuffer* InBuffer) override;

    // 调试对象命名与 GPU 时间戳性能分析接口
    virtual void SetResourceName(FRHIResource* InResource, const char* InName) override;
    virtual const std::vector<FGpuTimingResult>& GetLastFrameGpuTimings() const override;
    virtual void ResolveFinalGpuTimings(uint32_t InFrameSlot) override;

    // 自动化验证与截图接口
    virtual void CaptureSwapchainToPNG(const std::string& InOutputPath) override;
    virtual uint32_t GetValidationErrorCount() const override { return ValidationErrorCount.load(); }
    virtual uint32_t GetValidationWarningCount() const override { return ValidationWarningCount.load(); }

    void SetVulkanObjectName(VkObjectType InObjectType, uint64_t InHandle, const char* InName) const;

    void IncrementValidationErrorCount() { ValidationErrorCount.fetch_add(1); }
    void IncrementValidationWarningCount() { ValidationWarningCount.fetch_add(1); }

    // 同步提交一次性命令缓冲 (基于 Sync2 + Fence + GraphicsQueue)
    void ImmediateSubmit(const std::function<void(VkCommandBuffer)>& InRecordFunc);

    uint32_t GetCurrentImageIndex() const;

    VkInstance GetInstance() const { check(Instance != VK_NULL_HANDLE); return Instance; }
    VkSurfaceKHR GetSurface() const { check(Surface != VK_NULL_HANDLE); return Surface; }
    VkPhysicalDevice GetPhysicalDevice() const { check(PhysicalDevice != VK_NULL_HANDLE); return PhysicalDevice; }
    VkDevice GetLogicalDevice() const { check(LogicalDevice != VK_NULL_HANDLE); return LogicalDevice; }
    VmaAllocator GetAllocator() const { check(Allocator != VK_NULL_HANDLE); return Allocator; }
    FQueueFamilyIndices GetQueueFamilyIndices() const { return QueueIndices; }
    FVulkanSwapchain& GetVulkanSwapchain() const { check(Swapchain); return *Swapchain; }
    FVulkanQueue* GetGraphicsQueue() const { return GraphicsQueue.get(); }
    FVulkanQueue* GetComputeQueue() const { return ComputeQueue.get(); }
    VkQueue GetGraphicsQueueHandle() const;
    uint32_t GetGraphicsQueueFamilyIndex() const { return QueueIndices.GraphicsFamily.value(); }
    const std::string& GetDeviceName() const { return DeviceName; }

    // Imageless Framebuffer 与 HDR10 扩展支持查询
    bool SupportsImagelessFramebuffer() const { return bSupportsImagelessFramebuffer; }
    bool IsSwapchainColorSpaceEnabled() const { return bSwapchainColorSpaceEnabled; }
    bool HasHdrMetadataExtension() const { return bSupportsHdrMetadata; }
    PFN_vkSetHdrMetadataEXT GetSetHdrMetadataEXTFn() const { return SetHdrMetadataEXTFn; }

    static FSelectionResult Select(VkInstance InInstance, VkSurfaceKHR InSurface);

private:
    static FQueueFamilyIndices FindQueueFamilies(VkPhysicalDevice InDevice, VkSurfaceKHR InSurface);
    static bool CheckDeviceExtensionSupport(VkPhysicalDevice InDevice);
    static int RateDeviceSuitability(VkPhysicalDevice InDevice, VkSurfaceKHR InSurface);

    void CreateInstance();
    void SetupDebugMessenger();
    void CreateSurface();
    void PickPhysicalDevice();
    void CreateLogicalDevice();
    void CreateAllocator();

    VkShaderModule CreateShaderModule(const std::vector<char>& InCode) const;
    VkPipeline CreateGraphicsPipelineMonolithicRaw(
        const FRHIGraphicsPipelineDesc& InDesc,
        VkPipelineLayout& OutLayout,
        bool& OutOwnsLayout,
        VkShaderStageFlags& OutPushConstantStages,
        double& OutBuildMs);
    void CreateTrianglePipeline();
    void CreateCommandPools();
    void CreateCommandBuffers();
    void CreateSyncObjects();
    void RecreatePresentSemaphores();

    FWindow& WindowRef;
    bool bEnableSyncValidation = false;
    bool bValidationActive = false;
    bool bRequestHdr10 = false;
    bool bIsDestroyed = false;

    bool bSwapchainColorSpaceEnabled = false;
    bool bSupportsHdrMetadata = false;
    PFN_vkSetHdrMetadataEXT SetHdrMetadataEXTFn = nullptr;

    ERHIDescriptorMode RequestedDescriptorMode = ERHIDescriptorMode::DescriptorBuffer;
    ERHIDescriptorMode ActiveDescriptorMode = ERHIDescriptorMode::DescriptorSet;
    ERHIPsoMode RequestedPsoMode = ERHIPsoMode::Gpl;
    bool bSupportsDescriptorBuffer = false;
    VkPhysicalDeviceDescriptorBufferPropertiesEXT DescriptorBufferProps{};
    bool bSupportsMeshShader = false;
    bool bSupportsBufferInt64Atomics = false;
    bool bSupportsImageInt64Atomics = false;
    bool bSupportsGpl = false;
    bool bGplFastLinking = false;
    bool bGplEnabled = false;

    // Stage 19: RTX 40 硬件光追 (VK_KHR_acceleration_structure + VK_KHR_ray_query + SER + OMM)
    bool bSupportsRayQuery = false;
    bool bSupportsSer = false;
    bool bSupportsOmm = false;
    uint32_t MinAsScratchOffsetAlignment = 256;
#ifdef VK_NV_ray_tracing_invocation_reorder
    VkRayTracingInvocationReorderModeNV SerReorderingHint = VK_RAY_TRACING_INVOCATION_REORDER_MODE_NONE_NV;
#endif
#ifdef VK_EXT_mesh_shader
    VkPhysicalDeviceMeshShaderPropertiesEXT MeshShaderProps{};
    PFN_vkCmdDrawMeshTasksEXT CmdDrawMeshTasksEXTFn = nullptr;
    PFN_vkCmdDrawMeshTasksIndirectEXT CmdDrawMeshTasksIndirectEXTFn = nullptr;
    PFN_vkCmdDrawMeshTasksIndirectCountEXT CmdDrawMeshTasksIndirectCountEXTFn = nullptr;
#endif

    VkInstance Instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT DebugMessenger = VK_NULL_HANDLE;
    VkSurfaceKHR Surface = VK_NULL_HANDLE;
    VkPhysicalDevice PhysicalDevice = VK_NULL_HANDLE;
    VkDevice LogicalDevice = VK_NULL_HANDLE;
    FQueueFamilyIndices QueueIndices;
    std::string DeviceName;
    VmaAllocator Allocator = VK_NULL_HANDLE;

    std::unique_ptr<FVulkanBindlessManager> BindlessManager;
    std::unique_ptr<FVulkanGplCache> GplCache;
    std::unique_ptr<FVulkanProfiler> Profiler;
    std::unique_ptr<FRHIPipeline> TrianglePipeline;

    // Stage 18: GPL 统计与基准测试累计量
    double AccumMonolithicBuildMs = 0.0;
    uint32_t MonolithicPsoCount = 0;
    double AccumGplColdBuildMs = 0.0;
    double AccumGplLinkOnlyMs = 0.0;
    double BenchMonolithicAvgMs = 0.0;
    double BenchGplIncrementalLinkMs = 0.0;
    bool bHasGplBenchmark = false;
    std::vector<FRHIGraphicsPipelineDesc> RecordedBindlessGraphicsDescs;

    std::unique_ptr<FVulkanQueue> GraphicsQueue;
    std::unique_ptr<FVulkanQueue> PresentQueue;
    std::unique_ptr<FVulkanQueue> ComputeQueue;
    std::unique_ptr<FVulkanSwapchain> Swapchain;
    std::unique_ptr<FVulkanCommandBuffer> CurrentFrameCmdList;
    std::unique_ptr<FVulkanCommandBuffer> AsyncComputeCmdList;

    uint32_t CurrentImageIndex = 0;
    VkCommandPool CommandPool = VK_NULL_HANDLE;
    VkCommandPool ImmediateCommandPool = VK_NULL_HANDLE;
    VkCommandPool AsyncComputeCommandPool = VK_NULL_HANDLE;
    VkFence ImmediateFence = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> CommandBuffers;
    std::vector<VkCommandBuffer> SecondaryGraphicsCommandBuffers;
    std::vector<VkCommandBuffer> AsyncComputeCommandBuffers;

    std::vector<VkSemaphore> ImageAvailableSemaphores;
    std::vector<VkSemaphore> PresentSemaphores;
    VkSemaphore GraphicsTimelineSemaphore = VK_NULL_HANDLE;
    VkSemaphore AsyncComputeTimelineSemaphore = VK_NULL_HANDLE;
    uint64_t CurrentCpuFrame = 0;
    uint64_t AsyncComputeTimelineValue = 0;
    std::array<uint64_t, MAX_FRAMES_IN_FLIGHT> SlotAsyncComputeValues{};
    bool bAsyncComputeSubmittedThisFrame = false;
    uint64_t PendingAsyncComputeWaitValue = 0;
    bool bSplitGraphicsThisFrame = false;

    bool bSupportsImagelessFramebuffer = false;
    bool bFrameInProgress = false;
    bool bDebugUtilsEnabled = false;
    PFN_vkSetDebugUtilsObjectNameEXT SetDebugUtilsObjectNameFn = nullptr;
    std::string PendingScreenshotPath;

    std::atomic<uint32_t> ValidationErrorCount{ 0 };
    std::atomic<uint32_t> ValidationWarningCount{ 0 };
};
