#define VMA_IMPLEMENTATION
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wnullability-completeness"
#pragma clang diagnostic ignored "-Wunused-variable"
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif
#include "ThirdParty/VMA/vk_mem_alloc.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#include "RHI/Vulkan/VulkanDevice.h"
#include "RHI/Vulkan/VulkanBindlessManager.h"
#include "RHI/Vulkan/VulkanBuffer.h"
#include "RHI/Vulkan/VulkanGplCache.h"
#include "RHI/Vulkan/VulkanProfiler.h"
#include "RHI/Vulkan/VulkanQueue.h"
#include "RHI/Vulkan/VulkanSampler.h"
#include "RHI/Vulkan/VulkanSwapchain.h"
#include "RHI/Vulkan/VulkanTexture.h"
#include "Application/Window.h"
#include "Core/ImageWriter.h"
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iomanip>

namespace
{
    const std::vector<const char*> ValidationLayers =
    {
        "VK_LAYER_KHRONOS_validation",
    };

    const std::vector<const char*> DeviceExtensions =
    {
        VK_KHR_SWAPCHAIN_EXTENSION_NAME,
    };

    VkResult CreateDebugUtilsMessengerEXT(
        VkInstance InInstance,
        const VkDebugUtilsMessengerCreateInfoEXT* InCreateInfo,
        const VkAllocationCallbacks* InAllocator,
        VkDebugUtilsMessengerEXT* OutDebugMessenger)
    {
        auto Func = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(InInstance, "vkCreateDebugUtilsMessengerEXT"));
        if (Func != nullptr)
        {
            return Func(InInstance, InCreateInfo, InAllocator, OutDebugMessenger);
        }
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }

    void DestroyDebugUtilsMessengerEXT(
        VkInstance InInstance,
        VkDebugUtilsMessengerEXT InDebugMessenger,
        const VkAllocationCallbacks* InAllocator)
    {
        auto Func = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(InInstance, "vkDestroyDebugUtilsMessengerEXT"));
        if (Func != nullptr)
        {
            Func(InInstance, InDebugMessenger, InAllocator);
        }
    }

    // 调试回调函数：统计 Validation Error/Warning 计数并输出日志
    VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT InMessageSeverity,
        VkDebugUtilsMessageTypeFlagsEXT InMessageType,
        const VkDebugUtilsMessengerCallbackDataEXT* InCallbackData,
        void* InUserData)
    {
        auto* Device = static_cast<FVulkanDevice*>(InUserData);
        if (Device != nullptr)
        {
            if (InMessageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
            {
                Device->IncrementValidationErrorCount();
            }
            else if (InMessageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
            {
                Device->IncrementValidationWarningCount();
            }
        }

        if (InMessageSeverity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
        {
            const char* SeverityTag = (InMessageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
                ? "[VULKAN ERROR]"
                : "[VULKAN WARNING]";
            std::cerr << SeverityTag << " " << InCallbackData->pMessage << std::endl;
        }
        return VK_FALSE;
    }

    void PopulateDebugMessengerCreateInfo(VkDebugUtilsMessengerCreateInfoEXT& OutCreateInfo, void* InUserData)
    {
        ZeroVulkanStruct(OutCreateInfo, VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT);
        OutCreateInfo.messageSeverity =
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        OutCreateInfo.messageType =
            VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        OutCreateInfo.pfnUserCallback = DebugCallback;
        OutCreateInfo.pUserData = InUserData;
    }

    VkCompareOp ToVkCompareOp(ERHICompareOp InOp)
    {
        switch (InOp)
        {
        case ERHICompareOp::Never:          return VK_COMPARE_OP_NEVER;
        case ERHICompareOp::Less:           return VK_COMPARE_OP_LESS;
        case ERHICompareOp::Equal:          return VK_COMPARE_OP_EQUAL;
        case ERHICompareOp::LessOrEqual:    return VK_COMPARE_OP_LESS_OR_EQUAL;
        case ERHICompareOp::Greater:        return VK_COMPARE_OP_GREATER;
        case ERHICompareOp::NotEqual:       return VK_COMPARE_OP_NOT_EQUAL;
        case ERHICompareOp::GreaterOrEqual: return VK_COMPARE_OP_GREATER_OR_EQUAL;
        case ERHICompareOp::Always:         return VK_COMPARE_OP_ALWAYS;
        default:                            return VK_COMPARE_OP_LESS;
        }
    }

    VkCullModeFlags ToVkCullMode(ERHICullMode InMode)
    {
        switch (InMode)
        {
        case ERHICullMode::None:         return VK_CULL_MODE_NONE;
        case ERHICullMode::Front:        return VK_CULL_MODE_FRONT_BIT;
        case ERHICullMode::Back:         return VK_CULL_MODE_BACK_BIT;
        case ERHICullMode::FrontAndBack: return VK_CULL_MODE_FRONT_AND_BACK;
        default:                         return VK_CULL_MODE_BACK_BIT;
        }
    }

    VkFrontFace ToVkFrontFace(ERHIFrontFace InFace)
    {
        switch (InFace)
        {
        case ERHIFrontFace::CounterClockwise: return VK_FRONT_FACE_COUNTER_CLOCKWISE;
        case ERHIFrontFace::Clockwise:        return VK_FRONT_FACE_CLOCKWISE;
        default:                              return VK_FRONT_FACE_CLOCKWISE;
        }
    }

    VkFilter ToVkFilter(ERHISamplerFilter InFilter)
    {
        switch (InFilter)
        {
        case ERHISamplerFilter::Nearest: return VK_FILTER_NEAREST;
        case ERHISamplerFilter::Linear:  return VK_FILTER_LINEAR;
        default:                         return VK_FILTER_LINEAR;
        }
    }

    VkSamplerMipmapMode ToVkMipmapMode(ERHISamplerFilter InFilter)
    {
        switch (InFilter)
        {
        case ERHISamplerFilter::Nearest: return VK_SAMPLER_MIPMAP_MODE_NEAREST;
        case ERHISamplerFilter::Linear:  return VK_SAMPLER_MIPMAP_MODE_LINEAR;
        default:                         return VK_SAMPLER_MIPMAP_MODE_LINEAR;
        }
    }

    VkSamplerAddressMode ToVkAddressMode(ERHISamplerAddressMode InMode)
    {
        switch (InMode)
        {
        case ERHISamplerAddressMode::Repeat:         return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        case ERHISamplerAddressMode::MirroredRepeat: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        case ERHISamplerAddressMode::ClampToEdge:    return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case ERHISamplerAddressMode::ClampToBorder:  return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        default:                                     return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        }
    }
}

FVulkanDevice::FVulkanDevice(
    FWindow& InWindowObj,
    bool bInEnableSyncValidation,
    ERHIDescriptorMode InRequestedDescriptorMode,
    bool bInRequestHdr10,
    ERHIPsoMode InRequestedPsoMode)
    : WindowRef(InWindowObj)
    , bEnableSyncValidation(bInEnableSyncValidation)
    , bValidationActive(bEnableRHIValidation || bInEnableSyncValidation)
    , bRequestHdr10(bInRequestHdr10)
    , RequestedDescriptorMode(InRequestedDescriptorMode)
    , RequestedPsoMode(InRequestedPsoMode)
{
}

FVulkanDevice::~FVulkanDevice()
{
    Destroy();
}

void FVulkanDevice::Init()
{
    bIsDestroyed = false;

    CreateInstance();
    SetupDebugMessenger();
    CreateSurface();
    PickPhysicalDevice();
    CreateLogicalDevice();
    CreateAllocator();

    BindlessManager = std::make_unique<FVulkanBindlessManager>(*this, ActiveDescriptorMode, DescriptorBufferProps);
    BindlessManager->Init();

    if (bSupportsGpl)
    {
        GplCache = std::make_unique<FVulkanGplCache>(*this, *BindlessManager);
    }

    Profiler = std::make_unique<FVulkanProfiler>();
    Profiler->Init(PhysicalDevice, LogicalDevice, QueueIndices.GraphicsFamily.value());

    int InitWidth = WINDOW_DEFAULT_WIDTH;
    int InitHeight = WINDOW_DEFAULT_HEIGHT;
    WindowRef.GetSize(InitWidth, InitHeight);

    Swapchain = std::make_unique<FVulkanSwapchain>(
        Instance,
        static_cast<uint32_t>(std::max(InitWidth, 1)),
        static_cast<uint32_t>(std::max(InitHeight, 1)),
        *this,
        WindowRef,
        bRequestHdr10);

    CreateTrianglePipeline();
    CreateCommandPools();
    CreateCommandBuffers();
    CreateSyncObjects();

    CurrentFrameCmdList = std::make_unique<FVulkanCommandBuffer>(
        LogicalDevice,
        Instance,
        VK_NULL_HANDLE,
        BindlessManager.get(),
        Profiler.get(),
        bSupportsMeshShader,
        false);

    if (HasDedicatedAsyncCompute())
    {
        AsyncComputeCmdList = std::make_unique<FVulkanCommandBuffer>(
            LogicalDevice,
            Instance,
            VK_NULL_HANDLE,
            BindlessManager.get(),
            nullptr, // 独立计算队列不写入 Graphics 查询池，避免跨队列 QueryPool 风险
            false,
            true);
    }
}

void FVulkanDevice::Destroy()
{
    if (bIsDestroyed)
    {
        return;
    }
    bIsDestroyed = true;

    if (LogicalDevice != VK_NULL_HANDLE)
    {
        vkDeviceWaitIdle(LogicalDevice);
    }

    AsyncComputeCmdList.reset();
    CurrentFrameCmdList.reset();

    if (ImmediateFence != VK_NULL_HANDLE)
    {
        vkDestroyFence(LogicalDevice, ImmediateFence, nullptr);
        ImmediateFence = VK_NULL_HANDLE;
    }

    if (AsyncComputeTimelineSemaphore != VK_NULL_HANDLE)
    {
        vkDestroySemaphore(LogicalDevice, AsyncComputeTimelineSemaphore, nullptr);
        AsyncComputeTimelineSemaphore = VK_NULL_HANDLE;
    }

    if (GraphicsTimelineSemaphore != VK_NULL_HANDLE)
    {
        vkDestroySemaphore(LogicalDevice, GraphicsTimelineSemaphore, nullptr);
        GraphicsTimelineSemaphore = VK_NULL_HANDLE;
    }

    for (VkSemaphore Semaphore : PresentSemaphores)
    {
        vkDestroySemaphore(LogicalDevice, Semaphore, nullptr);
    }
    PresentSemaphores.clear();

    for (VkSemaphore Semaphore : ImageAvailableSemaphores)
    {
        vkDestroySemaphore(LogicalDevice, Semaphore, nullptr);
    }
    ImageAvailableSemaphores.clear();

    if (AsyncComputeCommandPool != VK_NULL_HANDLE)
    {
        vkDestroyCommandPool(LogicalDevice, AsyncComputeCommandPool, nullptr);
        AsyncComputeCommandPool = VK_NULL_HANDLE;
    }
    AsyncComputeCommandBuffers.clear();

    if (ImmediateCommandPool != VK_NULL_HANDLE)
    {
        vkDestroyCommandPool(LogicalDevice, ImmediateCommandPool, nullptr);
        ImmediateCommandPool = VK_NULL_HANDLE;
    }

    if (CommandPool != VK_NULL_HANDLE)
    {
        vkDestroyCommandPool(LogicalDevice, CommandPool, nullptr);
        CommandPool = VK_NULL_HANDLE;
    }
    CommandBuffers.clear();
    SecondaryGraphicsCommandBuffers.clear();

    TrianglePipeline.reset();
    if (GplCache)
    {
        GplCache->Destroy();
        GplCache.reset();
    }
    if (Profiler)
    {
        Profiler->Destroy();
        Profiler.reset();
    }
    if (BindlessManager)
    {
        BindlessManager->Destroy();
        BindlessManager.reset();
    }
    Swapchain.reset();
    GraphicsQueue.reset();
    PresentQueue.reset();
    ComputeQueue.reset();

    if (Allocator != VK_NULL_HANDLE)
    {
        vmaDestroyAllocator(Allocator);
        Allocator = VK_NULL_HANDLE;
    }

    if (LogicalDevice != VK_NULL_HANDLE)
    {
        vkDestroyDevice(LogicalDevice, nullptr);
        LogicalDevice = VK_NULL_HANDLE;
    }

    if (Surface != VK_NULL_HANDLE)
    {
        vkDestroySurfaceKHR(Instance, Surface, nullptr);
        Surface = VK_NULL_HANDLE;
    }

    if (bValidationActive && DebugMessenger != VK_NULL_HANDLE)
    {
        DestroyDebugUtilsMessengerEXT(Instance, DebugMessenger, nullptr);
        DebugMessenger = VK_NULL_HANDLE;
    }

    if (Instance != VK_NULL_HANDLE)
    {
        vkDestroyInstance(Instance, nullptr);
        Instance = VK_NULL_HANDLE;
    }
}

void FVulkanDevice::Resize(uint32_t InWidth, uint32_t InHeight)
{
    if (InWidth == 0 || InHeight == 0)
    {
        return;
    }

    vkDeviceWaitIdle(LogicalDevice);

    Swapchain->Resize(InWidth, InHeight);
    RecreatePresentSemaphores();

    std::cout << "窗口大小调整完成: " << InWidth << "x" << InHeight << std::endl;
}

void FVulkanDevice::CreateInstance()
{
    VkApplicationInfo AppInfo{};
    ZeroVulkanStruct(AppInfo, VK_STRUCTURE_TYPE_APPLICATION_INFO);
    AppInfo.pApplicationName = APP_NAME;
    AppInfo.applicationVersion = APP_VERSION;
    AppInfo.pEngineName = ENGINE_NAME;
    AppInfo.engineVersion = ENGINE_VERSION;
    AppInfo.apiVersion = VK_API_VERSION;

    VkInstanceCreateInfo CreateInfo{};
    ZeroVulkanStruct(CreateInfo, VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    CreateInfo.pApplicationInfo = &AppInfo;

    auto Extensions = WindowRef.GetVulkanExtensions();
    Extensions.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);

    // 检测实例是否支持 VK_EXT_debug_utils（用于验证层、RenderDoc、Nsight 的对象命名与调试标记）
    uint32_t AvailExtCount = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &AvailExtCount, nullptr);
    std::vector<VkExtensionProperties> AvailExtensions(AvailExtCount);
    if (AvailExtCount > 0)
    {
        vkEnumerateInstanceExtensionProperties(nullptr, &AvailExtCount, AvailExtensions.data());
    }

    bDebugUtilsEnabled = false;
    bSwapchainColorSpaceEnabled = false;
    for (const auto& Ext : AvailExtensions)
    {
        if (std::strcmp(Ext.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0)
        {
            bDebugUtilsEnabled = true;
        }
        if (std::strcmp(Ext.extensionName, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME) == 0)
        {
            bSwapchainColorSpaceEnabled = true;
        }
    }

    if (bSwapchainColorSpaceEnabled)
    {
        Extensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
    }

    VkDebugUtilsMessengerCreateInfoEXT DebugCreateInfo{};
    VkValidationFeaturesEXT ValidationFeatures{};
    VkValidationFeatureEnableEXT EnabledValidationFeatures[] =
    {
        VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
    };

    if (bValidationActive)
    {
        Extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        bDebugUtilsEnabled = true;
        CreateInfo.enabledLayerCount = static_cast<uint32_t>(ValidationLayers.size());
        CreateInfo.ppEnabledLayerNames = ValidationLayers.data();

        PopulateDebugMessengerCreateInfo(DebugCreateInfo, this);
        CreateInfo.pNext = &DebugCreateInfo;

        if (bEnableSyncValidation)
        {
            ZeroVulkanStruct(ValidationFeatures, VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT);
            ValidationFeatures.enabledValidationFeatureCount = 1;
            ValidationFeatures.pEnabledValidationFeatures = EnabledValidationFeatures;
            DebugCreateInfo.pNext = &ValidationFeatures;
            std::cout << "已启用 Vulkan Synchronization Validation 同步验证层" << std::endl;
        }
    }
    else
    {
        if (bDebugUtilsEnabled)
        {
            Extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }
        CreateInfo.enabledLayerCount = 0;
        CreateInfo.pNext = nullptr;
    }

    CreateInfo.enabledExtensionCount = static_cast<uint32_t>(Extensions.size());
    CreateInfo.ppEnabledExtensionNames = Extensions.data();

    std::cout << "正在创建 Vulkan Instance..." << std::endl;
    if (vkCreateInstance(&CreateInfo, nullptr, &Instance) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 Vulkan Instance 失败！");
    }
    std::cout << "Vulkan Instance 创建成功！" << std::endl;
}

void FVulkanDevice::SetupDebugMessenger()
{
    if (!bValidationActive)
    {
        return;
    }

    VkDebugUtilsMessengerCreateInfoEXT CreateInfo{};
    PopulateDebugMessengerCreateInfo(CreateInfo, this);

    if (CreateDebugUtilsMessengerEXT(Instance, &CreateInfo, nullptr, &DebugMessenger) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 Debug Messenger 失败！");
    }
}

void FVulkanDevice::CreateSurface()
{
    if (!SDL_Vulkan_CreateSurface(WindowRef.GetNativeWindow(), Instance, &Surface))
    {
        throw std::runtime_error("错误：创建窗口 Surface 失败！");
    }
}

void FVulkanDevice::PickPhysicalDevice()
{
    FSelectionResult Result = FVulkanDevice::Select(Instance, Surface);
    PhysicalDevice = Result.PhysicalDevice;
    QueueIndices = Result.Indices;

    VkPhysicalDeviceProperties Props{};
    vkGetPhysicalDeviceProperties(PhysicalDevice, &Props);
    DeviceName = Props.deviceName;
    std::cout << "已选择 GPU: " << DeviceName << std::endl;
    std::cout << "  - Graphics Family: " << QueueIndices.GraphicsFamily.value() << std::endl;
    std::cout << "  - Present Family:  " << QueueIndices.PresentFamily.value() << std::endl;
    std::cout << "  - Compute Family:  " << QueueIndices.ComputeFamily.value() << std::endl;

    if (QueueIndices.GraphicsFamily.value() != QueueIndices.ComputeFamily.value())
    {
        std::cout << "  >> 检测到独立异步计算队列 (Async Compute)" << std::endl;
    }
    else
    {
        std::cout << "  >> 使用共享图形/计算队列" << std::endl;
    }
}

void FVulkanDevice::CreateLogicalDevice()
{
    // 0. 查询物理设备扩展列表，检测 VK_EXT_descriptor_buffer 与 VK_EXT_mesh_shader 支持情况
    uint32_t ExtensionCount = 0;
    vkEnumerateDeviceExtensionProperties(PhysicalDevice, nullptr, &ExtensionCount, nullptr);
    std::vector<VkExtensionProperties> AvailableExtensions(ExtensionCount);
    vkEnumerateDeviceExtensionProperties(PhysicalDevice, nullptr, &ExtensionCount, AvailableExtensions.data());

    bool bHasDescriptorBufferExt = false;
    bool bHasMeshShaderExt = false;
    bool bHasHdrMetadataExt = false;
    bool bHasShaderImageAtomicInt64Ext = false;
    bool bHasPipelineLibraryExt = false;
    bool bHasGplExt = false;
    bool bHasDeferredHostOpsExt = false;
    bool bHasAccelStructExt = false;
    bool bHasRayQueryExt = false;
    bool bHasRayTracingPipelineExt = false;
    bool bHasSerExt = false;
    bool bHasOmmExt = false;
    for (const auto& Ext : AvailableExtensions)
    {
        if (std::strcmp(Ext.extensionName, VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME) == 0)
        {
            bHasDescriptorBufferExt = true;
        }
        if (std::strcmp(Ext.extensionName, VK_EXT_HDR_METADATA_EXTENSION_NAME) == 0)
        {
            bHasHdrMetadataExt = true;
        }
#ifdef VK_EXT_shader_image_atomic_int64
        if (std::strcmp(Ext.extensionName, VK_EXT_SHADER_IMAGE_ATOMIC_INT64_EXTENSION_NAME) == 0)
        {
            bHasShaderImageAtomicInt64Ext = true;
        }
#endif
#ifdef VK_EXT_mesh_shader
        if (std::strcmp(Ext.extensionName, VK_EXT_MESH_SHADER_EXTENSION_NAME) == 0)
        {
            bHasMeshShaderExt = true;
        }
#endif
#ifdef VK_KHR_pipeline_library
        if (std::strcmp(Ext.extensionName, VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME) == 0)
        {
            bHasPipelineLibraryExt = true;
        }
#endif
#ifdef VK_EXT_graphics_pipeline_library
        if (std::strcmp(Ext.extensionName, VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) == 0)
        {
            bHasGplExt = true;
        }
#endif
#ifdef VK_KHR_deferred_host_operations
        if (std::strcmp(Ext.extensionName, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) == 0)
        {
            bHasDeferredHostOpsExt = true;
        }
#endif
#ifdef VK_KHR_acceleration_structure
        if (std::strcmp(Ext.extensionName, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) == 0)
        {
            bHasAccelStructExt = true;
        }
#endif
#ifdef VK_KHR_ray_query
        if (std::strcmp(Ext.extensionName, VK_KHR_RAY_QUERY_EXTENSION_NAME) == 0)
        {
            bHasRayQueryExt = true;
        }
#endif
#ifdef VK_KHR_ray_tracing_pipeline
        if (std::strcmp(Ext.extensionName, VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME) == 0)
        {
            bHasRayTracingPipelineExt = true;
        }
#endif
#ifdef VK_NV_ray_tracing_invocation_reorder
        if (std::strcmp(Ext.extensionName, VK_NV_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME) == 0)
        {
            bHasSerExt = true;
        }
#endif
#ifdef VK_EXT_opacity_micromap
        if (std::strcmp(Ext.extensionName, VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME) == 0)
        {
            bHasOmmExt = true;
        }
#endif
    }

    // 1. 先查询物理设备支持的全部 1.0 / 1.2 / 1.3 及扩展特性
    VkPhysicalDeviceDescriptorBufferFeaturesEXT SupportedDescBufferFeatures{};
    ZeroVulkanStruct(SupportedDescBufferFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT);

#ifdef VK_EXT_shader_image_atomic_int64
    VkPhysicalDeviceShaderImageAtomicInt64FeaturesEXT SupportedImageAtomicInt64Features{};
    ZeroVulkanStruct(SupportedImageAtomicInt64Features, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_IMAGE_ATOMIC_INT64_FEATURES_EXT);
#endif

#ifdef VK_EXT_mesh_shader
    VkPhysicalDeviceMeshShaderFeaturesEXT SupportedMeshShaderFeatures{};
    ZeroVulkanStruct(SupportedMeshShaderFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT);
#endif

#ifdef VK_EXT_graphics_pipeline_library
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT SupportedGplFeatures{};
    ZeroVulkanStruct(SupportedGplFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT);
#endif

#ifdef VK_KHR_acceleration_structure
    VkPhysicalDeviceAccelerationStructureFeaturesKHR SupportedAccelStructFeatures{};
    ZeroVulkanStruct(SupportedAccelStructFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR);
#endif

#ifdef VK_KHR_ray_query
    VkPhysicalDeviceRayQueryFeaturesKHR SupportedRayQueryFeatures{};
    ZeroVulkanStruct(SupportedRayQueryFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR);
#endif

#ifdef VK_NV_ray_tracing_invocation_reorder
    VkPhysicalDeviceRayTracingInvocationReorderFeaturesNV SupportedSerFeatures{};
    ZeroVulkanStruct(SupportedSerFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_NV);
#endif

#ifdef VK_EXT_opacity_micromap
    VkPhysicalDeviceOpacityMicromapFeaturesEXT SupportedOmmFeatures{};
    ZeroVulkanStruct(SupportedOmmFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT);
#endif

    void* SupportedFeatureTail = nullptr;
    if (bHasDescriptorBufferExt)
    {
        SupportedDescBufferFeatures.pNext = SupportedFeatureTail;
        SupportedFeatureTail = &SupportedDescBufferFeatures;
    }
#ifdef VK_EXT_shader_image_atomic_int64
    if (bHasShaderImageAtomicInt64Ext)
    {
        SupportedImageAtomicInt64Features.pNext = SupportedFeatureTail;
        SupportedFeatureTail = &SupportedImageAtomicInt64Features;
    }
#endif
#ifdef VK_EXT_mesh_shader
    if (bHasMeshShaderExt)
    {
        SupportedMeshShaderFeatures.pNext = SupportedFeatureTail;
        SupportedFeatureTail = &SupportedMeshShaderFeatures;
    }
#endif
#ifdef VK_EXT_graphics_pipeline_library
    if (bHasPipelineLibraryExt && bHasGplExt)
    {
        SupportedGplFeatures.pNext = SupportedFeatureTail;
        SupportedFeatureTail = &SupportedGplFeatures;
    }
#endif
#ifdef VK_KHR_acceleration_structure
    if (bHasDeferredHostOpsExt && bHasAccelStructExt)
    {
        SupportedAccelStructFeatures.pNext = SupportedFeatureTail;
        SupportedFeatureTail = &SupportedAccelStructFeatures;
    }
#endif
#ifdef VK_KHR_ray_query
    if (bHasRayQueryExt)
    {
        SupportedRayQueryFeatures.pNext = SupportedFeatureTail;
        SupportedFeatureTail = &SupportedRayQueryFeatures;
    }
#endif
#ifdef VK_NV_ray_tracing_invocation_reorder
    if (bHasSerExt)
    {
        SupportedSerFeatures.pNext = SupportedFeatureTail;
        SupportedFeatureTail = &SupportedSerFeatures;
    }
#endif
#ifdef VK_EXT_opacity_micromap
    if (bHasOmmExt)
    {
        SupportedOmmFeatures.pNext = SupportedFeatureTail;
        SupportedFeatureTail = &SupportedOmmFeatures;
    }
#endif

    VkPhysicalDeviceVulkan13Features SupportedVulkan13{};
    ZeroVulkanStruct(SupportedVulkan13, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    SupportedVulkan13.pNext = SupportedFeatureTail;

    VkPhysicalDeviceVulkan12Features SupportedVulkan12{};
    ZeroVulkanStruct(SupportedVulkan12, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    SupportedVulkan12.pNext = &SupportedVulkan13;

    VkPhysicalDeviceVulkan11Features SupportedVulkan11{};
    ZeroVulkanStruct(SupportedVulkan11, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES);
    SupportedVulkan11.pNext = &SupportedVulkan12;

    VkPhysicalDeviceFeatures2 SupportedFeatures2{};
    ZeroVulkanStruct(SupportedFeatures2, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
    SupportedFeatures2.pNext = &SupportedVulkan11;

    vkGetPhysicalDeviceFeatures2(PhysicalDevice, &SupportedFeatures2);

    // 查询 Descriptor Buffer、Mesh Shader、GPL 与 RTX 40 光追物理设备属性
    ZeroVulkanStruct(DescriptorBufferProps, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT);
#ifdef VK_EXT_mesh_shader
    ZeroVulkanStruct(MeshShaderProps, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT);
#endif
#ifdef VK_EXT_graphics_pipeline_library
    VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT GplProps{};
    ZeroVulkanStruct(GplProps, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT);
#endif
#ifdef VK_KHR_acceleration_structure
    VkPhysicalDeviceAccelerationStructurePropertiesKHR AccelStructProps{};
    ZeroVulkanStruct(AccelStructProps, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR);
#endif
#ifdef VK_NV_ray_tracing_invocation_reorder
    VkPhysicalDeviceRayTracingInvocationReorderPropertiesNV SerProps{};
    ZeroVulkanStruct(SerProps, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_PROPERTIES_NV);
#endif
#ifdef VK_EXT_opacity_micromap
    VkPhysicalDeviceOpacityMicromapPropertiesEXT OmmProps{};
    ZeroVulkanStruct(OmmProps, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_PROPERTIES_EXT);
#endif
    if (bHasDescriptorBufferExt || bHasMeshShaderExt || (bHasPipelineLibraryExt && bHasGplExt) ||
        bHasAccelStructExt || bHasSerExt || bHasOmmExt)
    {
        void* SupportedPropsTail = nullptr;
        if (bHasDescriptorBufferExt)
        {
            DescriptorBufferProps.pNext = SupportedPropsTail;
            SupportedPropsTail = &DescriptorBufferProps;
        }
#ifdef VK_EXT_mesh_shader
        if (bHasMeshShaderExt)
        {
            MeshShaderProps.pNext = SupportedPropsTail;
            SupportedPropsTail = &MeshShaderProps;
        }
#endif
#ifdef VK_EXT_graphics_pipeline_library
        if (bHasPipelineLibraryExt && bHasGplExt)
        {
            GplProps.pNext = SupportedPropsTail;
            SupportedPropsTail = &GplProps;
        }
#endif
#ifdef VK_KHR_acceleration_structure
        if (bHasAccelStructExt)
        {
            AccelStructProps.pNext = SupportedPropsTail;
            SupportedPropsTail = &AccelStructProps;
        }
#endif
#ifdef VK_NV_ray_tracing_invocation_reorder
        if (bHasSerExt)
        {
            SerProps.pNext = SupportedPropsTail;
            SupportedPropsTail = &SerProps;
        }
#endif
#ifdef VK_EXT_opacity_micromap
        if (bHasOmmExt)
        {
            OmmProps.pNext = SupportedPropsTail;
            SupportedPropsTail = &OmmProps;
        }
#endif
        VkPhysicalDeviceProperties2 SupportedProps2{};
        ZeroVulkanStruct(SupportedProps2, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
        SupportedProps2.pNext = SupportedPropsTail;
        vkGetPhysicalDeviceProperties2(PhysicalDevice, &SupportedProps2);
    }

    bSupportsDescriptorBuffer =
        bHasDescriptorBufferExt &&
        (SupportedDescBufferFeatures.descriptorBuffer == VK_TRUE) &&
        (DescriptorBufferProps.maxSamplerDescriptorBufferBindings >= 1) &&
        (DescriptorBufferProps.maxResourceDescriptorBufferBindings >= 1) &&
        (DescriptorBufferProps.maxDescriptorBufferBindings >= 2);

#ifdef VK_EXT_mesh_shader
    bSupportsMeshShader =
        bHasMeshShaderExt &&
        (SupportedMeshShaderFeatures.taskShader == VK_TRUE) &&
        (SupportedMeshShaderFeatures.meshShader == VK_TRUE);
#else
    bSupportsMeshShader = false;
#endif

#ifdef VK_EXT_graphics_pipeline_library
    bSupportsGpl =
        bHasPipelineLibraryExt &&
        bHasGplExt &&
        (SupportedGplFeatures.graphicsPipelineLibrary == VK_TRUE);
    bGplFastLinking = bSupportsGpl && (GplProps.graphicsPipelineLibraryFastLinking == VK_TRUE);
#else
    bSupportsGpl = false;
    bGplFastLinking = false;
#endif
    bGplEnabled = (RequestedPsoMode == ERHIPsoMode::Gpl) && bSupportsGpl;
    if (RequestedPsoMode == ERHIPsoMode::Gpl && !bSupportsGpl)
    {
        std::cout << "提示：当前 GPU 不支持 VK_EXT_graphics_pipeline_library，自动回退至 Monolithic 单体 PSO 模式" << std::endl;
    }

#if defined(VK_KHR_deferred_host_operations) && defined(VK_KHR_acceleration_structure) && defined(VK_KHR_ray_query)
    bSupportsRayQuery =
        bHasDeferredHostOpsExt &&
        bHasAccelStructExt &&
        bHasRayQueryExt &&
        (SupportedAccelStructFeatures.accelerationStructure == VK_TRUE) &&
        (SupportedRayQueryFeatures.rayQuery == VK_TRUE);
    if (bSupportsRayQuery)
    {
        MinAsScratchOffsetAlignment = std::max(AccelStructProps.minAccelerationStructureScratchOffsetAlignment, 256U);
    }
#else
    bSupportsRayQuery = false;
#endif

#if defined(VK_NV_ray_tracing_invocation_reorder) && defined(VK_KHR_ray_tracing_pipeline) && defined(VK_KHR_pipeline_library)
    bSupportsSer =
        bSupportsRayQuery &&
        bHasSerExt &&
        bHasRayTracingPipelineExt &&
        bHasPipelineLibraryExt &&
        (SupportedSerFeatures.rayTracingInvocationReorder == VK_TRUE);
    if (bSupportsSer)
    {
        SerReorderingHint = SerProps.rayTracingInvocationReorderReorderingHint;
    }
#else
    bSupportsSer = false;
#endif

#ifdef VK_EXT_opacity_micromap
    bSupportsOmm =
        bSupportsRayQuery &&
        bHasOmmExt &&
        (SupportedOmmFeatures.micromap == VK_TRUE);
#else
    bSupportsOmm = false;
#endif

    bSupportsBufferInt64Atomics = (SupportedVulkan12.shaderBufferInt64Atomics == VK_TRUE);
#ifdef VK_EXT_shader_image_atomic_int64
    bSupportsImageInt64Atomics =
        bHasShaderImageAtomicInt64Ext &&
        (SupportedImageAtomicInt64Features.shaderImageInt64Atomics == VK_TRUE);
#else
    bSupportsImageInt64Atomics = false;
#endif

    if (RequestedDescriptorMode == ERHIDescriptorMode::DescriptorBuffer && bSupportsDescriptorBuffer)
    {
        ActiveDescriptorMode = ERHIDescriptorMode::DescriptorBuffer;
    }
    else
    {
        if (RequestedDescriptorMode == ERHIDescriptorMode::DescriptorBuffer && !bSupportsDescriptorBuffer)
        {
            std::cout << "提示：当前 GPU 不支持 VK_EXT_descriptor_buffer，自动回退至 descriptorIndexing UpdateAfterBind 模式" << std::endl;
        }
        ActiveDescriptorMode = ERHIDescriptorMode::DescriptorSet;
    }

    auto RequireFeature = [](VkBool32 bSupported, const char* InName)
    {
        if (bSupported != VK_TRUE)
        {
            throw std::runtime_error(std::string("错误：当前 GPU 不支持必需的 Vulkan 特性: ") + InName);
        }
    };

    RequireFeature(SupportedFeatures2.features.samplerAnisotropy, "samplerAnisotropy");
    RequireFeature(SupportedFeatures2.features.shaderInt64, "shaderInt64");
    RequireFeature(SupportedFeatures2.features.multiDrawIndirect, "multiDrawIndirect");

    RequireFeature(SupportedVulkan12.bufferDeviceAddress, "bufferDeviceAddress");
    RequireFeature(SupportedVulkan12.descriptorIndexing, "descriptorIndexing");
    RequireFeature(SupportedVulkan12.runtimeDescriptorArray, "runtimeDescriptorArray");
    RequireFeature(SupportedVulkan12.descriptorBindingPartiallyBound, "descriptorBindingPartiallyBound");
    RequireFeature(SupportedVulkan12.descriptorBindingSampledImageUpdateAfterBind, "descriptorBindingSampledImageUpdateAfterBind");
    RequireFeature(SupportedVulkan12.descriptorBindingStorageImageUpdateAfterBind, "descriptorBindingStorageImageUpdateAfterBind");
    RequireFeature(SupportedVulkan12.descriptorBindingStorageBufferUpdateAfterBind, "descriptorBindingStorageBufferUpdateAfterBind");
    RequireFeature(SupportedVulkan12.shaderSampledImageArrayNonUniformIndexing, "shaderSampledImageArrayNonUniformIndexing");
    RequireFeature(SupportedVulkan12.shaderStorageBufferArrayNonUniformIndexing, "shaderStorageBufferArrayNonUniformIndexing");
    RequireFeature(SupportedVulkan12.descriptorBindingVariableDescriptorCount, "descriptorBindingVariableDescriptorCount");
    RequireFeature(SupportedVulkan12.drawIndirectCount, "drawIndirectCount");
    RequireFeature(SupportedVulkan12.samplerFilterMinmax, "samplerFilterMinmax");
    RequireFeature(SupportedVulkan12.scalarBlockLayout, "scalarBlockLayout");
    RequireFeature(SupportedVulkan12.timelineSemaphore, "timelineSemaphore");

    RequireFeature(SupportedVulkan13.dynamicRendering, "dynamicRendering");
    RequireFeature(SupportedVulkan13.synchronization2, "synchronization2");

    bSupportsImagelessFramebuffer = (SupportedVulkan12.imagelessFramebuffer == VK_TRUE);

    // 2. 配置队列创建信息
    std::vector<VkDeviceQueueCreateInfo> QueueCreateInfos;
    float QueuePriority = 1.0f;
    std::set<uint32_t> UniqueQueueFamilies =
    {
        QueueIndices.GraphicsFamily.value(),
        QueueIndices.PresentFamily.value(),
        QueueIndices.ComputeFamily.value()
    };

    for (uint32_t QueueFamily : UniqueQueueFamilies)
    {
        VkDeviceQueueCreateInfo QueueCreateInfo{};
        ZeroVulkanStruct(QueueCreateInfo, VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
        QueueCreateInfo.queueFamilyIndex = QueueFamily;
        QueueCreateInfo.queueCount = 1;
        QueueCreateInfo.pQueuePriorities = &QueuePriority;
        QueueCreateInfos.push_back(QueueCreateInfo);
    }

    // 3. 启用已验证支持的现代 Vulkan 1.2 / 1.3 及扩展特性
    std::vector<const char*> EnabledExtensions = DeviceExtensions;
    auto AddUniqueExtension = [&EnabledExtensions](const char* InExtName)
    {
        for (const char* Existing : EnabledExtensions)
        {
            if (std::strcmp(Existing, InExtName) == 0)
            {
                return;
            }
        }
        EnabledExtensions.push_back(InExtName);
    };

    VkPhysicalDeviceDescriptorBufferFeaturesEXT EnabledDescBufferFeatures{};
    ZeroVulkanStruct(EnabledDescBufferFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT);

#ifdef VK_EXT_shader_image_atomic_int64
    VkPhysicalDeviceShaderImageAtomicInt64FeaturesEXT EnabledImageAtomicInt64Features{};
    ZeroVulkanStruct(EnabledImageAtomicInt64Features, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_IMAGE_ATOMIC_INT64_FEATURES_EXT);
#endif

#ifdef VK_EXT_mesh_shader
    VkPhysicalDeviceMeshShaderFeaturesEXT EnabledMeshShaderFeatures{};
    ZeroVulkanStruct(EnabledMeshShaderFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT);
#endif

#ifdef VK_EXT_graphics_pipeline_library
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT EnabledGplFeatures{};
    ZeroVulkanStruct(EnabledGplFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT);
#endif

#ifdef VK_KHR_acceleration_structure
    VkPhysicalDeviceAccelerationStructureFeaturesKHR EnabledAccelStructFeatures{};
    ZeroVulkanStruct(EnabledAccelStructFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR);
#endif

#ifdef VK_KHR_ray_query
    VkPhysicalDeviceRayQueryFeaturesKHR EnabledRayQueryFeatures{};
    ZeroVulkanStruct(EnabledRayQueryFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR);
#endif

#ifdef VK_NV_ray_tracing_invocation_reorder
    VkPhysicalDeviceRayTracingInvocationReorderFeaturesNV EnabledSerFeatures{};
    ZeroVulkanStruct(EnabledSerFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_NV);
#endif

#ifdef VK_EXT_opacity_micromap
    VkPhysicalDeviceOpacityMicromapFeaturesEXT EnabledOmmFeatures{};
    ZeroVulkanStruct(EnabledOmmFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT);
#endif

    void* EnabledExtraFeatureTail = nullptr;
    if (bHasHdrMetadataExt)
    {
        AddUniqueExtension(VK_EXT_HDR_METADATA_EXTENSION_NAME);
    }
    if (ActiveDescriptorMode == ERHIDescriptorMode::DescriptorBuffer)
    {
        AddUniqueExtension(VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME);
        EnabledDescBufferFeatures.descriptorBuffer = VK_TRUE;
        EnabledDescBufferFeatures.pNext = EnabledExtraFeatureTail;
        EnabledExtraFeatureTail = &EnabledDescBufferFeatures;
    }

#ifdef VK_EXT_shader_image_atomic_int64
    if (bSupportsImageInt64Atomics)
    {
        AddUniqueExtension(VK_EXT_SHADER_IMAGE_ATOMIC_INT64_EXTENSION_NAME);
        EnabledImageAtomicInt64Features.shaderImageInt64Atomics = VK_TRUE;
        EnabledImageAtomicInt64Features.sparseImageInt64Atomics = SupportedImageAtomicInt64Features.sparseImageInt64Atomics;
        EnabledImageAtomicInt64Features.pNext = EnabledExtraFeatureTail;
        EnabledExtraFeatureTail = &EnabledImageAtomicInt64Features;
    }
#endif

#ifdef VK_EXT_mesh_shader
    if (bSupportsMeshShader)
    {
        AddUniqueExtension(VK_EXT_MESH_SHADER_EXTENSION_NAME);
        EnabledMeshShaderFeatures.taskShader = VK_TRUE;
        EnabledMeshShaderFeatures.meshShader = VK_TRUE;
        EnabledMeshShaderFeatures.pNext = EnabledExtraFeatureTail;
        EnabledExtraFeatureTail = &EnabledMeshShaderFeatures;
    }
#endif

#ifdef VK_EXT_graphics_pipeline_library
    if (bSupportsGpl)
    {
        AddUniqueExtension(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
        AddUniqueExtension(VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME);
        EnabledGplFeatures.graphicsPipelineLibrary = VK_TRUE;
        EnabledGplFeatures.pNext = EnabledExtraFeatureTail;
        EnabledExtraFeatureTail = &EnabledGplFeatures;
    }
#endif

#if defined(VK_KHR_deferred_host_operations) && defined(VK_KHR_acceleration_structure) && defined(VK_KHR_ray_query)
    if (bSupportsRayQuery)
    {
        AddUniqueExtension(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
        AddUniqueExtension(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        AddUniqueExtension(VK_KHR_RAY_QUERY_EXTENSION_NAME);
        EnabledAccelStructFeatures.accelerationStructure = VK_TRUE;
        EnabledAccelStructFeatures.pNext = EnabledExtraFeatureTail;
        EnabledExtraFeatureTail = &EnabledAccelStructFeatures;

        EnabledRayQueryFeatures.rayQuery = VK_TRUE;
        EnabledRayQueryFeatures.pNext = EnabledExtraFeatureTail;
        EnabledExtraFeatureTail = &EnabledRayQueryFeatures;
    }
#endif

#if defined(VK_NV_ray_tracing_invocation_reorder) && defined(VK_KHR_ray_tracing_pipeline) && defined(VK_KHR_pipeline_library)
    if (bSupportsSer)
    {
        AddUniqueExtension(VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
        AddUniqueExtension(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME);
        AddUniqueExtension(VK_NV_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME);
        EnabledSerFeatures.rayTracingInvocationReorder = VK_TRUE;
        EnabledSerFeatures.pNext = EnabledExtraFeatureTail;
        EnabledExtraFeatureTail = &EnabledSerFeatures;
    }
#endif

#ifdef VK_EXT_opacity_micromap
    if (bSupportsOmm)
    {
        AddUniqueExtension(VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME);
        EnabledOmmFeatures.micromap = VK_TRUE;
        EnabledOmmFeatures.pNext = EnabledExtraFeatureTail;
        EnabledExtraFeatureTail = &EnabledOmmFeatures;
    }
#endif

    VkPhysicalDeviceVulkan13Features EnabledVulkan13{};
    ZeroVulkanStruct(EnabledVulkan13, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    EnabledVulkan13.dynamicRendering = VK_TRUE;
    EnabledVulkan13.synchronization2 = VK_TRUE;
    EnabledVulkan13.maintenance4 = SupportedVulkan13.maintenance4;
    EnabledVulkan13.shaderDemoteToHelperInvocation = SupportedVulkan13.shaderDemoteToHelperInvocation;
    EnabledVulkan13.pNext = EnabledExtraFeatureTail;

    VkPhysicalDeviceVulkan12Features EnabledVulkan12{};
    ZeroVulkanStruct(EnabledVulkan12, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    EnabledVulkan12.bufferDeviceAddress = VK_TRUE;
    EnabledVulkan12.descriptorIndexing = VK_TRUE;
    EnabledVulkan12.runtimeDescriptorArray = VK_TRUE;
    EnabledVulkan12.descriptorBindingPartiallyBound = VK_TRUE;
    EnabledVulkan12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
    EnabledVulkan12.descriptorBindingStorageImageUpdateAfterBind = VK_TRUE;
    EnabledVulkan12.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
    EnabledVulkan12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
    EnabledVulkan12.shaderStorageImageArrayNonUniformIndexing = SupportedVulkan12.shaderStorageImageArrayNonUniformIndexing;
    EnabledVulkan12.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;
    EnabledVulkan12.descriptorBindingVariableDescriptorCount = VK_TRUE;
    EnabledVulkan12.drawIndirectCount = VK_TRUE;
    EnabledVulkan12.samplerFilterMinmax = VK_TRUE;
    EnabledVulkan12.scalarBlockLayout = VK_TRUE;
    EnabledVulkan12.timelineSemaphore = VK_TRUE;
    EnabledVulkan12.shaderBufferInt64Atomics = bSupportsBufferInt64Atomics ? VK_TRUE : VK_FALSE;
    EnabledVulkan12.imagelessFramebuffer = bSupportsImagelessFramebuffer ? VK_TRUE : VK_FALSE;
    EnabledVulkan12.pNext = &EnabledVulkan13;

    VkPhysicalDeviceVulkan11Features EnabledVulkan11{};
    ZeroVulkanStruct(EnabledVulkan11, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES);
    EnabledVulkan11.shaderDrawParameters = SupportedVulkan11.shaderDrawParameters;
    EnabledVulkan11.pNext = &EnabledVulkan12;

    VkPhysicalDeviceFeatures2 EnabledFeatures2{};
    ZeroVulkanStruct(EnabledFeatures2, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
    EnabledFeatures2.features.samplerAnisotropy = VK_TRUE;
    EnabledFeatures2.features.geometryShader = SupportedFeatures2.features.geometryShader;
    EnabledFeatures2.features.shaderInt64 = VK_TRUE;
    EnabledFeatures2.features.multiDrawIndirect = VK_TRUE;
    EnabledFeatures2.pNext = &EnabledVulkan11;

    VkDeviceCreateInfo CreateInfo{};
    ZeroVulkanStruct(CreateInfo, VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
    CreateInfo.queueCreateInfoCount = static_cast<uint32_t>(QueueCreateInfos.size());
    CreateInfo.pQueueCreateInfos = QueueCreateInfos.data();
    CreateInfo.enabledExtensionCount = static_cast<uint32_t>(EnabledExtensions.size());
    CreateInfo.ppEnabledExtensionNames = EnabledExtensions.data();
    CreateInfo.pNext = &EnabledFeatures2;

    if (vkCreateDevice(PhysicalDevice, &CreateInfo, nullptr, &LogicalDevice) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建逻辑设备 (VkDevice) 失败！");
    }

    if (bDebugUtilsEnabled)
    {
        SetDebugUtilsObjectNameFn = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(
            vkGetInstanceProcAddr(Instance, "vkSetDebugUtilsObjectNameEXT"));
    }

    bSupportsHdrMetadata = false;
    SetHdrMetadataEXTFn = nullptr;
    if (bHasHdrMetadataExt)
    {
        SetHdrMetadataEXTFn = reinterpret_cast<PFN_vkSetHdrMetadataEXT>(
            vkGetDeviceProcAddr(LogicalDevice, "vkSetHdrMetadataEXT"));
        bSupportsHdrMetadata = (SetHdrMetadataEXTFn != nullptr);
    }

#ifdef VK_EXT_mesh_shader
    if (bSupportsMeshShader)
    {
        CmdDrawMeshTasksEXTFn = reinterpret_cast<PFN_vkCmdDrawMeshTasksEXT>(
            vkGetDeviceProcAddr(LogicalDevice, "vkCmdDrawMeshTasksEXT"));
        CmdDrawMeshTasksIndirectEXTFn = reinterpret_cast<PFN_vkCmdDrawMeshTasksIndirectEXT>(
            vkGetDeviceProcAddr(LogicalDevice, "vkCmdDrawMeshTasksIndirectEXT"));
        CmdDrawMeshTasksIndirectCountEXTFn = reinterpret_cast<PFN_vkCmdDrawMeshTasksIndirectCountEXT>(
            vkGetDeviceProcAddr(LogicalDevice, "vkCmdDrawMeshTasksIndirectCountEXT"));

        if (!CmdDrawMeshTasksEXTFn || !CmdDrawMeshTasksIndirectEXTFn)
        {
            std::cerr << "警告：无法加载 VK_EXT_mesh_shader 设备函数指针，将关闭硬件 Mesh Shader 支持！" << std::endl;
            bSupportsMeshShader = false;
        }
        else
        {
            std::cout << "硬件 Mesh Shader (VK_EXT_mesh_shader) 已启用: "
                      << "maxTaskWorkGroupTotalCount=" << MeshShaderProps.maxTaskWorkGroupTotalCount
                      << ", maxTaskWorkGroupCountX=" << MeshShaderProps.maxTaskWorkGroupCount[0]
                      << ", maxTaskInvocations=" << MeshShaderProps.maxTaskWorkGroupInvocations
                      << ", maxMeshOutVerts=" << MeshShaderProps.maxMeshOutputVertices
                      << ", maxMeshOutPrims=" << MeshShaderProps.maxMeshOutputPrimitives
                      << std::endl;
        }
    }
#endif

    std::cout << "[RTX40] RayQuery=" << (bSupportsRayQuery ? "Yes" : "No")
              << " | SER=" << (bSupportsSer ? "Yes" : "No")
              << " (hint=" << GetSerReorderingHintName() << ")"
              << " | OMM=" << (bSupportsOmm ? "Yes" : "No")
              << std::endl;

    std::cout << "64-Bit 原子能力探测: shaderBufferInt64Atomics="
              << (bSupportsBufferInt64Atomics ? "已启用" : "不支持")
              << ", shaderImageInt64Atomics="
              << (bSupportsImageInt64Atomics ? "已启用" : "不支持")
              << std::endl;

    std::cout << "逻辑设备创建成功 (Vulkan 1.3 Dynamic Rendering + Sync2 + BDA + Bindless"
              << (ActiveDescriptorMode == ERHIDescriptorMode::DescriptorBuffer ? " [VK_EXT_descriptor_buffer]" : " [DescriptorSet]")
              << (bSupportsMeshShader ? " + [VK_EXT_mesh_shader]" : "")
              << (bSupportsBufferInt64Atomics ? " + [shaderBufferInt64Atomics]" : "")
              << (bGplEnabled ? " + [VK_EXT_graphics_pipeline_library]" : (bSupportsGpl ? " + [GPL-Ready/Monolithic]" : ""))
              << ")" << std::endl;

    GraphicsQueue = std::make_unique<FVulkanQueue>(*this, QueueIndices.GraphicsFamily.value(), EVulkanQueueType::Graphics);
    PresentQueue = std::make_unique<FVulkanQueue>(*this, QueueIndices.PresentFamily.value(), EVulkanQueueType::Present);
    ComputeQueue = std::make_unique<FVulkanQueue>(*this, QueueIndices.ComputeFamily.value(), EVulkanQueueType::AsyncCompute);
}

void FVulkanDevice::CreateAllocator()
{
    VmaAllocatorCreateInfo AllocatorInfo{};
    AllocatorInfo.physicalDevice = PhysicalDevice;
    AllocatorInfo.device = LogicalDevice;
    AllocatorInfo.instance = Instance;
    AllocatorInfo.vulkanApiVersion = VK_API_VERSION;
    AllocatorInfo.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;

    if (vmaCreateAllocator(&AllocatorInfo, &Allocator) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 VMA 分配器失败！");
    }

    std::cout << "VMA 显存分配器初始化成功" << std::endl;
}

VkShaderModule FVulkanDevice::CreateShaderModule(const std::vector<char>& InCode) const
{
    VkShaderModuleCreateInfo CreateInfo{};
    ZeroVulkanStruct(CreateInfo, VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    CreateInfo.codeSize = InCode.size();
    CreateInfo.pCode = reinterpret_cast<const uint32_t*>(InCode.data());

    VkShaderModule ShaderModule = VK_NULL_HANDLE;
    if (vkCreateShaderModule(LogicalDevice, &CreateInfo, nullptr, &ShaderModule) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 Shader Module 失败！");
    }
    return ShaderModule;
}

void FVulkanDevice::CreateTrianglePipeline()
{
    FRHIGraphicsPipelineDesc Desc{};
    Desc.VertexShaderPath = "Triangle.vert.spv";
    Desc.VertexEntryPoint = "VSMain";
    Desc.FragmentShaderPath = "Triangle.frag.spv";
    Desc.FragmentEntryPoint = "PSMain";
    Desc.ColorAttachmentFormats = { Swapchain->GetFormat() };
    Desc.DepthAttachmentFormat = ERHIFormat::Undefined;
    Desc.CullMode = ERHICullMode::Back;
    Desc.FrontFace = ERHIFrontFace::Clockwise;
    Desc.bDepthTest = false;
    Desc.bDepthWrite = false;
    Desc.bBlendEnable = false;
    Desc.PushConstantSize = sizeof(float);
    Desc.PushConstantStages = ERHIShaderStage::Fragment;
    Desc.DebugName = "TriangleBaselinePipeline";

    TrianglePipeline = CreateGraphicsPipeline(Desc);
}

void FVulkanDevice::CreateCommandPools()
{
    VkCommandPoolCreateInfo PoolInfo{};
    ZeroVulkanStruct(PoolInfo, VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    PoolInfo.queueFamilyIndex = QueueIndices.GraphicsFamily.value();
    PoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;

    if (vkCreateCommandPool(LogicalDevice, &PoolInfo, nullptr, &CommandPool) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建主帧命令池失败！");
    }

    VkCommandPoolCreateInfo ImmediatePoolInfo{};
    ZeroVulkanStruct(ImmediatePoolInfo, VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    ImmediatePoolInfo.queueFamilyIndex = QueueIndices.GraphicsFamily.value();
    ImmediatePoolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;

    if (vkCreateCommandPool(LogicalDevice, &ImmediatePoolInfo, nullptr, &ImmediateCommandPool) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建即时提交命令池失败！");
    }

    if (HasDedicatedAsyncCompute())
    {
        VkCommandPoolCreateInfo ComputePoolInfo{};
        ZeroVulkanStruct(ComputePoolInfo, VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
        ComputePoolInfo.queueFamilyIndex = QueueIndices.ComputeFamily.value();
        ComputePoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;

        if (vkCreateCommandPool(LogicalDevice, &ComputePoolInfo, nullptr, &AsyncComputeCommandPool) != VK_SUCCESS)
        {
            throw std::runtime_error("错误：创建异步计算命令池失败！");
        }
    }
}

void FVulkanDevice::CreateCommandBuffers()
{
    CommandBuffers.resize(MAX_FRAMES_IN_FLIGHT);
    SecondaryGraphicsCommandBuffers.resize(MAX_FRAMES_IN_FLIGHT);

    VkCommandBufferAllocateInfo AllocInfo{};
    ZeroVulkanStruct(AllocInfo, VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    AllocInfo.commandPool = CommandPool;
    AllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    AllocInfo.commandBufferCount = static_cast<uint32_t>(CommandBuffers.size());

    if (vkAllocateCommandBuffers(LogicalDevice, &AllocInfo, CommandBuffers.data()) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：分配帧命令缓冲失败！");
    }

    if (vkAllocateCommandBuffers(LogicalDevice, &AllocInfo, SecondaryGraphicsCommandBuffers.data()) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：分配第二批次图形命令缓冲失败！");
    }

    if (HasDedicatedAsyncCompute() && AsyncComputeCommandPool != VK_NULL_HANDLE)
    {
        AsyncComputeCommandBuffers.resize(MAX_FRAMES_IN_FLIGHT);
        VkCommandBufferAllocateInfo ComputeAllocInfo{};
        ZeroVulkanStruct(ComputeAllocInfo, VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        ComputeAllocInfo.commandPool = AsyncComputeCommandPool;
        ComputeAllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ComputeAllocInfo.commandBufferCount = static_cast<uint32_t>(AsyncComputeCommandBuffers.size());

        if (vkAllocateCommandBuffers(LogicalDevice, &ComputeAllocInfo, AsyncComputeCommandBuffers.data()) != VK_SUCCESS)
        {
            throw std::runtime_error("错误：分配异步计算命令缓冲失败！");
        }
    }
}

void FVulkanDevice::CreateSyncObjects()
{
    ImageAvailableSemaphores.resize(MAX_FRAMES_IN_FLIGHT);
    for (size_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i)
    {
        VkSemaphoreCreateInfo SemaphoreInfo{};
        ZeroVulkanStruct(SemaphoreInfo, VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
        if (vkCreateSemaphore(LogicalDevice, &SemaphoreInfo, nullptr, &ImageAvailableSemaphores[i]) != VK_SUCCESS)
        {
            throw std::runtime_error("错误：创建 ImageAvailable 信号量失败！");
        }
    }

    RecreatePresentSemaphores();

    VkSemaphoreTypeCreateInfo TimelineCreateInfo{};
    ZeroVulkanStruct(TimelineCreateInfo, VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO);
    TimelineCreateInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    TimelineCreateInfo.initialValue = 0;

    VkSemaphoreCreateInfo SemaphoreInfo{};
    ZeroVulkanStruct(SemaphoreInfo, VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
    SemaphoreInfo.pNext = &TimelineCreateInfo;
    if (vkCreateSemaphore(LogicalDevice, &SemaphoreInfo, nullptr, &GraphicsTimelineSemaphore) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 Timeline 信号量失败！");
    }

    if (HasDedicatedAsyncCompute())
    {
        if (vkCreateSemaphore(LogicalDevice, &SemaphoreInfo, nullptr, &AsyncComputeTimelineSemaphore) != VK_SUCCESS)
        {
            throw std::runtime_error("错误：创建异步计算 Timeline 信号量失败！");
        }
        SlotAsyncComputeValues.fill(0ULL);
    }

    VkFenceCreateInfo FenceInfo{};
    ZeroVulkanStruct(FenceInfo, VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    if (vkCreateFence(LogicalDevice, &FenceInfo, nullptr, &ImmediateFence) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建即时提交 Fence 失败！");
    }
}

void FVulkanDevice::RecreatePresentSemaphores()
{
    for (VkSemaphore Semaphore : PresentSemaphores)
    {
        vkDestroySemaphore(LogicalDevice, Semaphore, nullptr);
    }
    PresentSemaphores.clear();

    const size_t ImageCount = Swapchain->GetImages().size();
    PresentSemaphores.resize(ImageCount);

    VkSemaphoreCreateInfo PresentSemaphoreInfo{};
    ZeroVulkanStruct(PresentSemaphoreInfo, VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);

    for (size_t i = 0; i < ImageCount; ++i)
    {
        if (vkCreateSemaphore(LogicalDevice, &PresentSemaphoreInfo, nullptr, &PresentSemaphores[i]) != VK_SUCCESS)
        {
            throw std::runtime_error("错误：创建 Present 信号量失败！");
        }
    }
}

void FVulkanDevice::ImmediateSubmit(const std::function<void(VkCommandBuffer)>& InRecordFunc)
{
    VkCommandBufferAllocateInfo AllocInfo{};
    ZeroVulkanStruct(AllocInfo, VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    AllocInfo.commandPool = ImmediateCommandPool;
    AllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    AllocInfo.commandBufferCount = 1;

    VkCommandBuffer CmdBuffer = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(LogicalDevice, &AllocInfo, &CmdBuffer) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：ImmediateSubmit 分配命令缓冲失败！");
    }

    VkCommandBufferBeginInfo BeginInfo{};
    ZeroVulkanStruct(BeginInfo, VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    BeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(CmdBuffer, &BeginInfo) != VK_SUCCESS)
    {
        vkFreeCommandBuffers(LogicalDevice, ImmediateCommandPool, 1, &CmdBuffer);
        throw std::runtime_error("错误：ImmediateSubmit 开始录制失败！");
    }

    InRecordFunc(CmdBuffer);

    if (vkEndCommandBuffer(CmdBuffer) != VK_SUCCESS)
    {
        vkFreeCommandBuffers(LogicalDevice, ImmediateCommandPool, 1, &CmdBuffer);
        throw std::runtime_error("错误：ImmediateSubmit 结束录制失败！");
    }

    VkCommandBufferSubmitInfo CmdSubmitInfo{};
    ZeroVulkanStruct(CmdSubmitInfo, VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);
    CmdSubmitInfo.commandBuffer = CmdBuffer;

    VkSubmitInfo2 SubmitInfo{};
    ZeroVulkanStruct(SubmitInfo, VK_STRUCTURE_TYPE_SUBMIT_INFO_2);
    SubmitInfo.commandBufferInfoCount = 1;
    SubmitInfo.pCommandBufferInfos = &CmdSubmitInfo;

    GraphicsQueue->Submit(SubmitInfo, ImmediateFence);

    if (vkWaitForFences(LogicalDevice, 1, &ImmediateFence, VK_TRUE, UINT64_MAX) != VK_SUCCESS)
    {
        vkFreeCommandBuffers(LogicalDevice, ImmediateCommandPool, 1, &CmdBuffer);
        throw std::runtime_error("错误：ImmediateSubmit 等待 Fence 超时或失败！");
    }
    vkResetFences(LogicalDevice, 1, &ImmediateFence);

    vkFreeCommandBuffers(LogicalDevice, ImmediateCommandPool, 1, &CmdBuffer);
}

FRHICommandList* FVulkanDevice::BeginFrame()
{
    if (CurrentCpuFrame >= static_cast<uint64_t>(MAX_FRAMES_IN_FLIGHT))
    {
        uint64_t WaitValue = CurrentCpuFrame - MAX_FRAMES_IN_FLIGHT + 1;
        VkSemaphoreWaitInfo WaitInfo{};
        ZeroVulkanStruct(WaitInfo, VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO);
        WaitInfo.semaphoreCount = 1;
        WaitInfo.pSemaphores = &GraphicsTimelineSemaphore;
        WaitInfo.pValues = &WaitValue;
        vkWaitSemaphores(LogicalDevice, &WaitInfo, UINT64_MAX);
    }

    const uint32_t FrameIndex = static_cast<uint32_t>(CurrentCpuFrame % MAX_FRAMES_IN_FLIGHT);

    // 若本槽位上一周期曾提交异步计算命令，等待其完成再复用 AsyncComputeCommandBuffer
    if (HasDedicatedAsyncCompute() && AsyncComputeTimelineSemaphore != VK_NULL_HANDLE && SlotAsyncComputeValues[FrameIndex] > 0ULL)
    {
        const uint64_t AsyncWaitVal = SlotAsyncComputeValues[FrameIndex];
        VkSemaphoreWaitInfo AsyncWaitInfo{};
        ZeroVulkanStruct(AsyncWaitInfo, VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO);
        AsyncWaitInfo.semaphoreCount = 1;
        AsyncWaitInfo.pSemaphores = &AsyncComputeTimelineSemaphore;
        AsyncWaitInfo.pValues = &AsyncWaitVal;
        vkWaitSemaphores(LogicalDevice, &AsyncWaitInfo, UINT64_MAX);
    }

    bAsyncComputeSubmittedThisFrame = false;
    PendingAsyncComputeWaitValue = 0ULL;
    bSplitGraphicsThisFrame = false;

    VkResult Result = vkAcquireNextImageKHR(
        LogicalDevice,
        Swapchain->GetHandle(),
        UINT64_MAX,
        ImageAvailableSemaphores[FrameIndex],
        VK_NULL_HANDLE,
        &CurrentImageIndex);

    if (Result == VK_ERROR_OUT_OF_DATE_KHR)
    {
        int Width = 0;
        int Height = 0;
        WindowRef.GetSize(Width, Height);
        if (Width > 0 && Height > 0)
        {
            Resize(static_cast<uint32_t>(Width), static_cast<uint32_t>(Height));
        }
        return nullptr;
    }
    else if (Result != VK_SUCCESS && Result != VK_SUBOPTIMAL_KHR)
    {
        throw std::runtime_error("错误：获取交换链图像 (vkAcquireNextImageKHR) 失败！");
    }

    VkCommandBuffer CurrentCmdBuffer = CommandBuffers[FrameIndex];
    vkResetCommandBuffer(CurrentCmdBuffer, 0);

    CurrentFrameCmdList->SetHandle(CurrentCmdBuffer);
    CurrentFrameCmdList->Begin();
    bFrameInProgress = true;

    // 在 Timeline Semaphore 等待完成后解析上一周期同槽位时间戳，并重置本帧查询池
    if (Profiler)
    {
        Profiler->BeginFrameQuery(CurrentCmdBuffer, FrameIndex);
    }

    // 使用精确 Sync2 屏障将交换链图像从 UNDEFINED 转换为 COLOR_ATTACHMENT_OPTIMAL
    CurrentFrameCmdList->ResourceBarrier({
        { Swapchain->GetCurrentTexture(), ERHIResourceState::Undefined, ERHIResourceState::ColorAttachment }
    });

    return CurrentFrameCmdList.get();
}

void FVulkanDevice::CaptureSwapchainToPNG(const std::string& InOutputPath)
{
    PendingScreenshotPath = InOutputPath;
}

void FVulkanDevice::EndFrame()
{
    const uint32_t FrameIndex = static_cast<uint32_t>(CurrentCpuFrame % MAX_FRAMES_IN_FLIGHT);
    const bool bCaptureScreenshot = !PendingScreenshotPath.empty();
    std::string CapturePath;
    std::unique_ptr<FRHIBuffer> ReadbackBuffer;
    const FRHIExtent2D Extent = Swapchain->GetExtent();

    if (bCaptureScreenshot)
    {
        CapturePath = PendingScreenshotPath;
        PendingScreenshotPath.clear();

        if (!Swapchain->SupportsTransferSrc())
        {
            throw std::runtime_error("错误：当前交换链不支持 VK_IMAGE_USAGE_TRANSFER_SRC_BIT，无法截屏！");
        }

        const uint64_t ImageByteSize = static_cast<uint64_t>(Extent.Width) * Extent.Height * 4;
        FRHIBufferDesc ReadbackDesc{};
        ReadbackDesc.Size = ImageByteSize;
        ReadbackDesc.Usage = ERHIBufferUsage::TransferDst;
        ReadbackDesc.MemoryUsage = ERHIMemoryUsage::GPUToCPU;
        ReadbackBuffer = CreateBuffer(ReadbackDesc);

        // 1. 交换链图像: COLOR_ATTACHMENT_OPTIMAL -> TRANSFER_SRC_OPTIMAL
        CurrentFrameCmdList->ResourceBarrier({
            { Swapchain->GetCurrentTexture(), ERHIResourceState::ColorAttachment, ERHIResourceState::TransferSrc }
        });

        // 2. 将当前已渲染的交换链图像拷贝到 CPU 可读 Staging Buffer
        auto* VulkanReadback = static_cast<FVulkanBuffer*>(ReadbackBuffer.get());
        VkBufferImageCopy CopyRegion{};
        CopyRegion.bufferOffset = 0;
        CopyRegion.bufferRowLength = 0;
        CopyRegion.bufferImageHeight = 0;
        CopyRegion.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        CopyRegion.imageSubresource.mipLevel = 0;
        CopyRegion.imageSubresource.baseArrayLayer = 0;
        CopyRegion.imageSubresource.layerCount = 1;
        CopyRegion.imageOffset = { 0, 0, 0 };
        CopyRegion.imageExtent = { Extent.Width, Extent.Height, 1 };

        vkCmdCopyImageToBuffer(
            CurrentFrameCmdList->GetHandle(),
            Swapchain->GetImages()[CurrentImageIndex],
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VulkanReadback->GetHandle(),
            1,
            &CopyRegion);

        // 3. 交换链图像: TRANSFER_SRC_OPTIMAL -> PRESENT_SRC_KHR
        CurrentFrameCmdList->ResourceBarrier({
            { Swapchain->GetCurrentTexture(), ERHIResourceState::TransferSrc, ERHIResourceState::Present }
        });
    }
    else
    {
        // 普通帧：COLOR_ATTACHMENT_OPTIMAL -> PRESENT_SRC_KHR
        CurrentFrameCmdList->ResourceBarrier({
            { Swapchain->GetCurrentTexture(), ERHIResourceState::ColorAttachment, ERHIResourceState::Present }
        });
    }

    CurrentFrameCmdList->End();
    bFrameInProgress = false;

    CurrentCpuFrame++;

    VkSemaphoreSubmitInfo WaitInfos[2]{};
    uint32_t WaitCount = 0;
    if (!bSplitGraphicsThisFrame)
    {
        ZeroVulkanStruct(WaitInfos[WaitCount], VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
        WaitInfos[WaitCount].semaphore = ImageAvailableSemaphores[FrameIndex];
        WaitInfos[WaitCount].stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        ++WaitCount;
    }
    if (bAsyncComputeSubmittedThisFrame && PendingAsyncComputeWaitValue > 0ULL && AsyncComputeTimelineSemaphore != VK_NULL_HANDLE)
    {
        ZeroVulkanStruct(WaitInfos[WaitCount], VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
        WaitInfos[WaitCount].semaphore = AsyncComputeTimelineSemaphore;
        WaitInfos[WaitCount].value = PendingAsyncComputeWaitValue;
        WaitInfos[WaitCount].stageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        ++WaitCount;
    }

    VkSemaphoreSubmitInfo SignalInfos[2];
    ZeroVulkanStruct(SignalInfos[0], VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
    SignalInfos[0].semaphore = GraphicsTimelineSemaphore;
    SignalInfos[0].value = CurrentCpuFrame;
    SignalInfos[0].stageMask = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT;

    ZeroVulkanStruct(SignalInfos[1], VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
    SignalInfos[1].semaphore = PresentSemaphores[CurrentImageIndex];
    SignalInfos[1].value = 0;
    SignalInfos[1].stageMask = bCaptureScreenshot
        ? VK_PIPELINE_STAGE_2_COPY_BIT
        : VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

    VkCommandBufferSubmitInfo CommandBufferInfo{};
    ZeroVulkanStruct(CommandBufferInfo, VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);
    CommandBufferInfo.commandBuffer = bSplitGraphicsThisFrame
        ? SecondaryGraphicsCommandBuffers[FrameIndex]
        : CommandBuffers[FrameIndex];

    VkSubmitInfo2 SubmitInfo{};
    ZeroVulkanStruct(SubmitInfo, VK_STRUCTURE_TYPE_SUBMIT_INFO_2);
    SubmitInfo.waitSemaphoreInfoCount = WaitCount;
    SubmitInfo.pWaitSemaphoreInfos = (WaitCount > 0U) ? WaitInfos : nullptr;
    SubmitInfo.commandBufferInfoCount = 1;
    SubmitInfo.pCommandBufferInfos = &CommandBufferInfo;
    SubmitInfo.signalSemaphoreInfoCount = 2;
    SubmitInfo.pSignalSemaphoreInfos = SignalInfos;

    GraphicsQueue->Submit(SubmitInfo, VK_NULL_HANDLE);

    // 若本帧请求了截屏，等待本帧 Timeline 完成后在 CPU 侧写出 PNG
    if (bCaptureScreenshot && ReadbackBuffer)
    {
        VkSemaphoreWaitInfo WaitInfo{};
        ZeroVulkanStruct(WaitInfo, VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO);
        WaitInfo.semaphoreCount = 1;
        WaitInfo.pSemaphores = &GraphicsTimelineSemaphore;
        WaitInfo.pValues = &CurrentCpuFrame;
        vkWaitSemaphores(LogicalDevice, &WaitInfo, UINT64_MAX);

        auto* VulkanReadback = static_cast<FVulkanBuffer*>(ReadbackBuffer.get());
        VulkanReadback->Invalidate();

        const auto* SrcBytes = static_cast<const uint8_t*>(VulkanReadback->Map());
        const size_t PixelCount = static_cast<size_t>(Extent.Width) * Extent.Height;
        std::vector<uint8_t> RgbaBytes(PixelCount * 4);

        const VkFormat VkFmt = Swapchain->GetVkFormat();
        if (VkFmt == VK_FORMAT_A2B10G10R10_UNORM_PACK32)
        {
            const auto* SrcPixels = reinterpret_cast<const uint32_t*>(SrcBytes);
            const bool bIsHdr10Pq = Swapchain->IsHdr10Active();

            auto LinearToSrgbByte = [](float InLinear) -> uint8_t
            {
                const float Clamped = std::clamp(InLinear, 0.0f, 1.0f);
                const float Srgb = (Clamped <= 0.0031308f)
                    ? (Clamped * 12.92f)
                    : (1.055f * std::pow(Clamped, 1.0f / 2.4f) - 0.055f);
                return static_cast<uint8_t>(std::clamp(std::lround(Srgb * 255.0f), 0L, 255L));
            };

            if (bIsHdr10Pq)
            {
                constexpr double M1 = 2610.0 / 16384.0;
                constexpr double M2 = 2523.0 / 32.0;
                constexpr double C1 = 3424.0 / 4096.0;
                constexpr double C2 = 2413.0 / 128.0;
                constexpr double C3 = 2392.0 / 128.0;

                auto PqToNits = [](double InPq) -> double
                {
                    const double Vp = std::pow(std::clamp(InPq, 0.0, 1.0), 1.0 / M2);
                    const double Num = std::max(Vp - C1, 0.0);
                    const double Den = std::max(C2 - C3 * Vp, 1e-6);
                    return 10000.0 * std::pow(Num / Den, 1.0 / M1);
                };

                for (size_t i = 0; i < PixelCount; ++i)
                {
                    const uint32_t Pixel = SrcPixels[i];
                    const double R2020 = PqToNits(static_cast<double>(Pixel & 0x3FFu) / 1023.0);
                    const double G2020 = PqToNits(static_cast<double>((Pixel >> 10u) & 0x3FFu) / 1023.0);
                    const double B2020 = PqToNits(static_cast<double>((Pixel >> 20u) & 0x3FFu) / 1023.0);
                    const uint32_t A2  = (Pixel >> 30u) & 0x3u;

                    // Rec.2020 线性尼特 -> Rec.709 线性并除以 203 nits 纸白
                    const double R709 = ( 1.6604910 * R2020 - 0.5876411 * G2020 - 0.0728499 * B2020) / 203.0;
                    const double G709 = (-0.1245505 * R2020 + 1.1328999 * G2020 - 0.0083494 * B2020) / 203.0;
                    const double B709 = (-0.0181508 * R2020 - 0.1005789 * G2020 + 1.1187297 * B2020) / 203.0;

                    // 高光平滑压缩至 [0..1] SDR 预览范围，同时保持 0..0.85 纸白以下 1:1 准确还原
                    auto SoftPreview = [](double InVal) -> float
                    {
                        const double V = std::max(InVal, 0.0);
                        if (V <= 0.85)
                        {
                            return static_cast<float>(V);
                        }
                        const double Excess = V - 0.85;
                        return static_cast<float>(0.85 + 0.15 * (Excess / (Excess + 0.35)));
                    };

                    RgbaBytes[i * 4 + 0] = LinearToSrgbByte(SoftPreview(R709));
                    RgbaBytes[i * 4 + 1] = LinearToSrgbByte(SoftPreview(G709));
                    RgbaBytes[i * 4 + 2] = LinearToSrgbByte(SoftPreview(B709));
                    RgbaBytes[i * 4 + 3] = static_cast<uint8_t>((A2 * 255u + 1u) / 3u);
                }

                std::cout << "提示：当前为 HDR10 ST2084 交换链，输出 PNG 为 PQ->Rec.709 色调映射后的 8-bit sRGB 预览图" << std::endl;
            }
            else
            {
                // 10-bit SDR (A2B10G10R10_UNORM_PACK32 + SRGB_NONLINEAR): 像素已由后处理编码为 sRGB
                for (size_t i = 0; i < PixelCount; ++i)
                {
                    const uint32_t Pixel = SrcPixels[i];
                    const uint32_t R10 = Pixel & 0x3FFu;
                    const uint32_t G10 = (Pixel >> 10u) & 0x3FFu;
                    const uint32_t B10 = (Pixel >> 20u) & 0x3FFu;
                    const uint32_t A2  = (Pixel >> 30u) & 0x3u;

                    RgbaBytes[i * 4 + 0] = static_cast<uint8_t>((R10 * 255u + 511u) / 1023u);
                    RgbaBytes[i * 4 + 1] = static_cast<uint8_t>((G10 * 255u + 511u) / 1023u);
                    RgbaBytes[i * 4 + 2] = static_cast<uint8_t>((B10 * 255u + 511u) / 1023u);
                    RgbaBytes[i * 4 + 3] = static_cast<uint8_t>((A2 * 255u + 1u) / 3u);
                }
            }
        }
        else if (VkFmt == VK_FORMAT_B8G8R8A8_SRGB || VkFmt == VK_FORMAT_B8G8R8A8_UNORM)
        {
            for (size_t i = 0; i < PixelCount; ++i)
            {
                RgbaBytes[i * 4 + 0] = SrcBytes[i * 4 + 2]; // R
                RgbaBytes[i * 4 + 1] = SrcBytes[i * 4 + 1]; // G
                RgbaBytes[i * 4 + 2] = SrcBytes[i * 4 + 0]; // B
                RgbaBytes[i * 4 + 3] = SrcBytes[i * 4 + 3]; // A
            }
        }
        else
        {
            std::memcpy(RgbaBytes.data(), SrcBytes, PixelCount * 4);
        }

        VulkanReadback->Unmap();

        if (!Utils::SavePNG(CapturePath, Extent.Width, Extent.Height, RgbaBytes.data()))
        {
            throw std::runtime_error("错误：写入截图 PNG 文件失败: " + CapturePath);
        }
        std::cout << "截图已保存: " << CapturePath << " (" << Extent.Width << "x" << Extent.Height << ")" << std::endl;
    }

    // Present
    VkPresentInfoKHR PresentInfo{};
    ZeroVulkanStruct(PresentInfo, VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
    PresentInfo.waitSemaphoreCount = 1;
    PresentInfo.pWaitSemaphores = &PresentSemaphores[CurrentImageIndex];

    VkSwapchainKHR Swapchains[] = { Swapchain->GetHandle() };
    PresentInfo.swapchainCount = 1;
    PresentInfo.pSwapchains = Swapchains;
    PresentInfo.pImageIndices = &CurrentImageIndex;

    VkResult Result = PresentQueue->Present(PresentInfo);

    if (Result == VK_ERROR_OUT_OF_DATE_KHR || Result == VK_SUBOPTIMAL_KHR)
    {
        int Width = 0;
        int Height = 0;
        WindowRef.GetSize(Width, Height);
        if (Width > 0 && Height > 0)
        {
            Resize(static_cast<uint32_t>(Width), static_cast<uint32_t>(Height));
        }
    }
    else if (Result != VK_SUCCESS)
    {
        throw std::runtime_error("错误：呈现交换链图像 (vkQueuePresentKHR) 失败！");
    }
}

void FVulkanDevice::WaitUntilIdle()
{
    if (LogicalDevice != VK_NULL_HANDLE)
    {
        vkDeviceWaitIdle(LogicalDevice);
    }
}

uint32_t FVulkanDevice::GetCurrentImageIndex() const
{
    return CurrentImageIndex;
}

VkQueue FVulkanDevice::GetGraphicsQueueHandle() const
{
    return GraphicsQueue ? GraphicsQueue->GetHandle() : VK_NULL_HANDLE;
}

FSelectionResult FVulkanDevice::Select(VkInstance InInstance, VkSurfaceKHR InSurface)
{
    uint32_t DeviceCount = 0;
    vkEnumeratePhysicalDevices(InInstance, &DeviceCount, nullptr);
    if (DeviceCount == 0)
    {
        throw std::runtime_error("错误：未检测到支持 Vulkan 的 GPU！");
    }

    std::vector<VkPhysicalDevice> Devices(DeviceCount);
    vkEnumeratePhysicalDevices(InInstance, &DeviceCount, Devices.data());

    std::multimap<int, VkPhysicalDevice> Candidates;
    for (const auto& Device : Devices)
    {
        int Score = RateDeviceSuitability(Device, InSurface);
        Candidates.insert(std::make_pair(Score, Device));
    }

    if (Candidates.rbegin()->first > 0)
    {
        VkPhysicalDevice BestDevice = Candidates.rbegin()->second;

        FSelectionResult Result;
        Result.PhysicalDevice = BestDevice;
        Result.Score = Candidates.rbegin()->first;
        Result.Indices = FindQueueFamilies(BestDevice, InSurface);
        return Result;
    }

    throw std::runtime_error("错误：未找到满足要求的物理设备！");
}

FQueueFamilyIndices FVulkanDevice::FindQueueFamilies(VkPhysicalDevice InDevice, VkSurfaceKHR InSurface)
{
    FQueueFamilyIndices Indices;

    uint32_t QueueFamilyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(InDevice, &QueueFamilyCount, nullptr);
    if (QueueFamilyCount == 0)
    {
        throw std::runtime_error("错误：未找到任何队列族 (Queue Family)！");
    }

    std::vector<VkQueueFamilyProperties> QueueFamilies(QueueFamilyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(InDevice, &QueueFamilyCount, QueueFamilies.data());

    for (uint32_t i = 0; i < QueueFamilyCount; ++i)
    {
        const auto& QueueFamily = QueueFamilies[i];
        VkBool32 bPresentSupport = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(InDevice, i, InSurface, &bPresentSupport);

        if (QueueFamily.queueFlags & VK_QUEUE_GRAPHICS_BIT)
        {
            if (!Indices.GraphicsFamily.has_value())
            {
                Indices.GraphicsFamily = i;
            }
            // 优先选择与 Graphics 同一队列族的 Present 队列（独占模式性能最佳）
            if (bPresentSupport && Indices.GraphicsFamily.value() == i)
            {
                Indices.PresentFamily = i;
            }
        }

        if (bPresentSupport && !Indices.PresentFamily.has_value())
        {
            Indices.PresentFamily = i;
        }
    }

    // 优先查找独立计算队列族
    for (uint32_t i = 0; i < QueueFamilyCount; ++i)
    {
        const auto& QueueFamily = QueueFamilies[i];
        if ((QueueFamily.queueFlags & VK_QUEUE_COMPUTE_BIT) &&
            !(QueueFamily.queueFlags & VK_QUEUE_GRAPHICS_BIT))
        {
            Indices.ComputeFamily = i;
            break;
        }
    }

    // 回退到通用计算队列族
    if (!Indices.ComputeFamily.has_value())
    {
        for (uint32_t i = 0; i < QueueFamilyCount; ++i)
        {
            if (QueueFamilies[i].queueFlags & VK_QUEUE_COMPUTE_BIT)
            {
                Indices.ComputeFamily = i;
                break;
            }
        }
    }

    return Indices;
}

bool FVulkanDevice::CheckDeviceExtensionSupport(VkPhysicalDevice InDevice)
{
    uint32_t ExtensionCount = 0;
    vkEnumerateDeviceExtensionProperties(InDevice, nullptr, &ExtensionCount, nullptr);

    std::vector<VkExtensionProperties> AvailableExtensions(ExtensionCount);
    vkEnumerateDeviceExtensionProperties(InDevice, nullptr, &ExtensionCount, AvailableExtensions.data());

    std::set<std::string> RequiredExtensions(DeviceExtensions.begin(), DeviceExtensions.end());
    for (const auto& Extension : AvailableExtensions)
    {
        RequiredExtensions.erase(Extension.extensionName);
    }

    return RequiredExtensions.empty();
}

int FVulkanDevice::RateDeviceSuitability(VkPhysicalDevice InDevice, VkSurfaceKHR InSurface)
{
    VkPhysicalDeviceProperties DeviceProperties{};
    vkGetPhysicalDeviceProperties(InDevice, &DeviceProperties);

    VkPhysicalDeviceFeatures DeviceFeatures{};
    vkGetPhysicalDeviceFeatures(InDevice, &DeviceFeatures);

    int Score = 0;
    FQueueFamilyIndices Indices = FindQueueFamilies(InDevice, InSurface);
    if (!Indices.IsComplete())
    {
        return 0;
    }
    if (!CheckDeviceExtensionSupport(InDevice))
    {
        return 0;
    }
    if (!DeviceFeatures.samplerAnisotropy)
    {
        return 0;
    }
    if (DeviceProperties.apiVersion < VK_API_VERSION_1_3)
    {
        return 0;
    }

    if (DeviceProperties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
    {
        Score += 10000;
    }

    Score += static_cast<int>(DeviceProperties.limits.maxImageDimension2D);

    std::cout << "检测到 GPU: " << DeviceProperties.deviceName
              << " | 评分: " << Score << std::endl;

    return Score;
}

std::unique_ptr<FRHIBuffer> FVulkanDevice::CreateBuffer(const FRHIBufferDesc& InDesc, const void* InInitialData)
{
    VkBufferUsageFlags VkUsage = 0;
    if (InDesc.Usage & ERHIBufferUsage::VertexBuffer)
    {
        VkUsage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    }
    if (InDesc.Usage & ERHIBufferUsage::IndexBuffer)
    {
        VkUsage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    }
    if (InDesc.Usage & ERHIBufferUsage::UniformBuffer)
    {
        VkUsage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    }
    if (InDesc.Usage & ERHIBufferUsage::TransferSrc)
    {
        VkUsage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    }
    if (InDesc.Usage & ERHIBufferUsage::TransferDst)
    {
        VkUsage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    }
    if (InDesc.Usage & ERHIBufferUsage::StorageBuffer)
    {
        VkUsage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    }
    if (InDesc.Usage & ERHIBufferUsage::IndirectBuffer)
    {
        VkUsage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    }
    if (InDesc.Usage & ERHIBufferUsage::ShaderDeviceAddress)
    {
        VkUsage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
#ifdef VK_EXT_descriptor_buffer
    if (InDesc.Usage & ERHIBufferUsage::ResourceDescriptorBuffer)
    {
        VkUsage |= VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT;
    }
    if (InDesc.Usage & ERHIBufferUsage::SamplerDescriptorBuffer)
    {
        VkUsage |= VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT;
    }
#endif
#ifdef VK_KHR_acceleration_structure
    if ((InDesc.Usage & ERHIBufferUsage::AccelerationStructureInput) && bSupportsRayQuery)
    {
        VkUsage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    }
    if ((InDesc.Usage & ERHIBufferUsage::AccelerationStructureStorage) && bSupportsRayQuery)
    {
        VkUsage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR;
    }
#endif

    const bool bUseConcurrentSharing = InDesc.bConcurrentQueueAccess && HasDedicatedAsyncCompute();
    const uint32_t ConcurrentFamilies[2] =
    {
        QueueIndices.GraphicsFamily.value(),
        QueueIndices.ComputeFamily.value()
    };

    // GPUOnly 且提供初始数据时，通过 Staging Buffer + ImmediateSubmit 上传
    if (InInitialData != nullptr && InDesc.MemoryUsage == ERHIMemoryUsage::GPUOnly)
    {
        VkBufferCreateInfo StagingBufferInfo{};
        ZeroVulkanStruct(StagingBufferInfo, VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        StagingBufferInfo.size = InDesc.Size;
        StagingBufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;

        VmaAllocationCreateInfo StagingAllocInfo{};
        StagingAllocInfo.usage = VMA_MEMORY_USAGE_AUTO;
        StagingAllocInfo.flags =
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
            VMA_ALLOCATION_CREATE_MAPPED_BIT;

        VkBuffer StagingBuffer = VK_NULL_HANDLE;
        VmaAllocation StagingAllocation = VK_NULL_HANDLE;
        VmaAllocationInfo StagingAllocResult{};

        if (vmaCreateBuffer(Allocator, &StagingBufferInfo, &StagingAllocInfo,
            &StagingBuffer, &StagingAllocation, &StagingAllocResult) != VK_SUCCESS)
        {
            throw std::runtime_error("错误：创建 Staging Buffer 失败！");
        }

        std::memcpy(StagingAllocResult.pMappedData, InInitialData, InDesc.Size);
        vmaFlushAllocation(Allocator, StagingAllocation, 0, InDesc.Size);

        VkBufferCreateInfo BufferInfo{};
        ZeroVulkanStruct(BufferInfo, VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        BufferInfo.size = InDesc.Size;
        BufferInfo.usage = VkUsage | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (bUseConcurrentSharing)
        {
            BufferInfo.sharingMode = VK_SHARING_MODE_CONCURRENT;
            BufferInfo.queueFamilyIndexCount = 2;
            BufferInfo.pQueueFamilyIndices = ConcurrentFamilies;
        }
        else
        {
            BufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        }

        VmaAllocationCreateInfo AllocInfo{};
        AllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;

        VkBuffer Buffer = VK_NULL_HANDLE;
        VmaAllocation Allocation = VK_NULL_HANDLE;
        VmaAllocationInfo AllocResult{};

        if (vmaCreateBuffer(Allocator, &BufferInfo, &AllocInfo, &Buffer, &Allocation, &AllocResult) != VK_SUCCESS)
        {
            vmaDestroyBuffer(Allocator, StagingBuffer, StagingAllocation);
            throw std::runtime_error("错误：创建 GPU Buffer 失败！");
        }

        ImmediateSubmit([StagingBuffer, Buffer, Size = InDesc.Size](VkCommandBuffer InCmd)
        {
            VkBufferCopy CopyRegion{};
            CopyRegion.srcOffset = 0;
            CopyRegion.dstOffset = 0;
            CopyRegion.size = Size;
            vkCmdCopyBuffer(InCmd, StagingBuffer, Buffer, 1, &CopyRegion);
        });

        vmaDestroyBuffer(Allocator, StagingBuffer, StagingAllocation);

        return std::make_unique<FVulkanBuffer>(Buffer, Allocation, Allocator, LogicalDevice, InDesc, AllocResult);
    }

    VkBufferCreateInfo BufferInfo{};
    ZeroVulkanStruct(BufferInfo, VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    BufferInfo.size = InDesc.Size;
    BufferInfo.usage = VkUsage;
    if (bUseConcurrentSharing)
    {
        BufferInfo.sharingMode = VK_SHARING_MODE_CONCURRENT;
        BufferInfo.queueFamilyIndexCount = 2;
        BufferInfo.pQueueFamilyIndices = ConcurrentFamilies;
    }
    else
    {
        BufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }

    VmaAllocationCreateInfo AllocInfo{};
    if (InDesc.MemoryUsage == ERHIMemoryUsage::CPUToGPU)
    {
        AllocInfo.usage = VMA_MEMORY_USAGE_AUTO;
        AllocInfo.flags =
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
            VMA_ALLOCATION_CREATE_MAPPED_BIT;
    }
    else if (InDesc.MemoryUsage == ERHIMemoryUsage::GPUToCPU)
    {
        AllocInfo.usage = VMA_MEMORY_USAGE_AUTO;
        AllocInfo.flags =
            VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT |
            VMA_ALLOCATION_CREATE_MAPPED_BIT;
    }
    else
    {
        AllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    }

    VkBuffer Buffer = VK_NULL_HANDLE;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    VmaAllocationInfo AllocResult{};

    if (vmaCreateBuffer(Allocator, &BufferInfo, &AllocInfo, &Buffer, &Allocation, &AllocResult) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 Buffer 失败！");
    }

    if (InInitialData != nullptr && AllocResult.pMappedData != nullptr)
    {
        std::memcpy(AllocResult.pMappedData, InInitialData, InDesc.Size);
        vmaFlushAllocation(Allocator, Allocation, 0, InDesc.Size);
    }

    return std::make_unique<FVulkanBuffer>(Buffer, Allocation, Allocator, LogicalDevice, InDesc, AllocResult);
}

std::unique_ptr<FRHITexture> FVulkanDevice::CreateTexture(const FRHITextureDesc& InDesc)
{
    const VkFormat VkFmt = VulkanUtils::ToVkFormat(InDesc.Format);
    if (VkFmt == VK_FORMAT_UNDEFINED)
    {
        throw std::runtime_error("错误：不支持的纹理格式 (ERHIFormat::Undefined)！");
    }

    VkImageUsageFlags VkUsage = 0;
    if (InDesc.Usage & ERHITextureUsage::RenderTarget)
    {
        VkUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
    if (InDesc.Usage & ERHITextureUsage::DepthStencil)
    {
        VkUsage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    }
    if (InDesc.Usage & ERHITextureUsage::ShaderResource)
    {
        VkUsage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    }
    if (InDesc.Usage & ERHITextureUsage::TransientAttachment)
    {
        VkUsage |= VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
    }
    if (InDesc.Usage & ERHITextureUsage::Storage)
    {
        VkUsage |= VK_IMAGE_USAGE_STORAGE_BIT;
    }
    if (InDesc.Usage & ERHITextureUsage::TransferSrc)
    {
        VkUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    if (InDesc.Usage & ERHITextureUsage::TransferDst)
    {
        VkUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }

    const bool bUseConcurrentSharing = InDesc.bConcurrentQueueAccess && HasDedicatedAsyncCompute();
    const uint32_t ConcurrentFamilies[2] =
    {
        QueueIndices.GraphicsFamily.value(),
        QueueIndices.ComputeFamily.value()
    };

    VkImageCreateInfo ImageInfo{};
    ZeroVulkanStruct(ImageInfo, VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    ImageInfo.imageType = VK_IMAGE_TYPE_2D;
    ImageInfo.format = VkFmt;
    ImageInfo.extent.width = InDesc.Width;
    ImageInfo.extent.height = InDesc.Height;
    ImageInfo.extent.depth = 1;
    ImageInfo.mipLevels = std::max(InDesc.MipLevels, 1U);
    ImageInfo.arrayLayers = 1;
    ImageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    ImageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    ImageInfo.usage = VkUsage;
    if (bUseConcurrentSharing)
    {
        ImageInfo.sharingMode = VK_SHARING_MODE_CONCURRENT;
        ImageInfo.queueFamilyIndexCount = 2;
        ImageInfo.pQueueFamilyIndices = ConcurrentFamilies;
    }
    else
    {
        ImageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }
    ImageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo AllocInfo{};
    if (InDesc.bTransient || (InDesc.Usage & ERHITextureUsage::TransientAttachment))
    {
        AllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        AllocInfo.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
        AllocInfo.priority = 1.0f;
        AllocInfo.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        AllocInfo.preferredFlags = VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT;
    }
    else
    {
        AllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    }

    VkImage Image = VK_NULL_HANDLE;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    VmaAllocationInfo AllocationInfo{};

    if (vmaCreateImage(Allocator, &ImageInfo, &AllocInfo, &Image, &Allocation, &AllocationInfo) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建纹理 (vmaCreateImage) 失败！");
    }

    auto Texture = std::make_unique<FVulkanTexture>(Image, Allocation, Allocator, InDesc);

    // 为每个创建的纹理自动建立覆盖全部 Mip 的默认 ImageView
    VkImageViewCreateInfo ViewInfo{};
    ZeroVulkanStruct(ViewInfo, VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    ViewInfo.image = Image;
    ViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ViewInfo.format = VkFmt;
    ViewInfo.subresourceRange.aspectMask = VulkanUtils::GetImageAspectFlags(InDesc.Format);
    ViewInfo.subresourceRange.baseMipLevel = 0;
    ViewInfo.subresourceRange.levelCount = ImageInfo.mipLevels;
    ViewInfo.subresourceRange.baseArrayLayer = 0;
    ViewInfo.subresourceRange.layerCount = 1;

    VkImageView DefaultViewHandle = VK_NULL_HANDLE;
    if (vkCreateImageView(LogicalDevice, &ViewInfo, nullptr, &DefaultViewHandle) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建纹理默认 ImageView 失败！");
    }
    Texture->SetOwnedDefaultView(std::make_unique<FVulkanTextureView>(DefaultViewHandle, LogicalDevice, true));

    return Texture;
}

std::unique_ptr<FRHITextureView> FVulkanDevice::CreateTextureView(
    FRHITexture* InTexture,
    uint32_t InBaseMip,
    uint32_t InMipCount)
{
    check(InTexture != nullptr);
    auto* VulkanTex = static_cast<FVulkanTexture*>(InTexture);
    const FRHITextureDesc& TexDesc = VulkanTex->GetDesc();

    VkImageViewCreateInfo ViewInfo{};
    ZeroVulkanStruct(ViewInfo, VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    ViewInfo.image = VulkanTex->GetImageHandle();
    ViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ViewInfo.format = VulkanUtils::ToVkFormat(TexDesc.Format);
    ViewInfo.subresourceRange.aspectMask = VulkanUtils::GetImageAspectFlags(TexDesc.Format);
    ViewInfo.subresourceRange.baseMipLevel = InBaseMip;
    ViewInfo.subresourceRange.levelCount = (InMipCount == UINT32_MAX) ? VK_REMAINING_MIP_LEVELS : InMipCount;
    ViewInfo.subresourceRange.baseArrayLayer = 0;
    ViewInfo.subresourceRange.layerCount = 1;

    VkImageView ViewHandle = VK_NULL_HANDLE;
    if (vkCreateImageView(LogicalDevice, &ViewInfo, nullptr, &ViewHandle) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建自定义 TextureView 失败！");
    }

    return std::make_unique<FVulkanTextureView>(ViewHandle, LogicalDevice, true);
}

std::unique_ptr<FRHISampler> FVulkanDevice::CreateSampler(const FRHISamplerDesc& InDesc)
{
    VkSamplerCreateInfo SamplerInfo{};
    ZeroVulkanStruct(SamplerInfo, VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    SamplerInfo.magFilter = ToVkFilter(InDesc.MagFilter);
    SamplerInfo.minFilter = ToVkFilter(InDesc.MinFilter);
    SamplerInfo.mipmapMode = ToVkMipmapMode(InDesc.MipmapMode);
    SamplerInfo.addressModeU = ToVkAddressMode(InDesc.AddressModeU);
    SamplerInfo.addressModeV = ToVkAddressMode(InDesc.AddressModeV);
    SamplerInfo.addressModeW = ToVkAddressMode(InDesc.AddressModeW);
    SamplerInfo.mipLodBias = InDesc.MipLodBias;
    SamplerInfo.anisotropyEnable = InDesc.bEnableAnisotropy ? VK_TRUE : VK_FALSE;
    SamplerInfo.maxAnisotropy = InDesc.MaxAnisotropy;
    SamplerInfo.compareEnable = InDesc.bCompareEnable ? VK_TRUE : VK_FALSE;
    SamplerInfo.compareOp = ToVkCompareOp(InDesc.CompareOp);
    SamplerInfo.minLod = InDesc.MinLod;
    SamplerInfo.maxLod = InDesc.MaxLod;
    SamplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    SamplerInfo.unnormalizedCoordinates = VK_FALSE;

    VkSamplerReductionModeCreateInfo ReductionInfo{};
    if (InDesc.ReductionMode != ERHISamplerReductionMode::Standard)
    {
        ZeroVulkanStruct(ReductionInfo, VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO);
        ReductionInfo.reductionMode = (InDesc.ReductionMode == ERHISamplerReductionMode::Min)
            ? VK_SAMPLER_REDUCTION_MODE_MIN
            : VK_SAMPLER_REDUCTION_MODE_MAX;
        SamplerInfo.pNext = &ReductionInfo;
    }

    VkSampler SamplerHandle = VK_NULL_HANDLE;
    if (vkCreateSampler(LogicalDevice, &SamplerInfo, nullptr, &SamplerHandle) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建采样器 (VkSampler) 失败！");
    }

    return std::make_unique<FVulkanSampler>(SamplerHandle, LogicalDevice, InDesc);
}

VkPipeline FVulkanDevice::CreateGraphicsPipelineMonolithicRaw(
    const FRHIGraphicsPipelineDesc& InDesc,
    VkPipelineLayout& OutLayout,
    bool& OutOwnsLayout,
    VkShaderStageFlags& OutPushConstantStages,
    double& OutBuildMs)
{
    const auto BuildStart = std::chrono::high_resolution_clock::now();

    std::vector<VkPipelineShaderStageCreateInfo> ShaderStages;
    VkShaderModule VertexShaderModule = VK_NULL_HANDLE;
    VkShaderModule TaskShaderModule = VK_NULL_HANDLE;
    VkShaderModule MeshShaderModule = VK_NULL_HANDLE;
    VkShaderModule FragmentShaderModule = VK_NULL_HANDLE;

    auto DestroyTempShaderModules = [&]()
    {
        if (VertexShaderModule != VK_NULL_HANDLE)
        {
            vkDestroyShaderModule(LogicalDevice, VertexShaderModule, nullptr);
            VertexShaderModule = VK_NULL_HANDLE;
        }
        if (TaskShaderModule != VK_NULL_HANDLE)
        {
            vkDestroyShaderModule(LogicalDevice, TaskShaderModule, nullptr);
            TaskShaderModule = VK_NULL_HANDLE;
        }
        if (MeshShaderModule != VK_NULL_HANDLE)
        {
            vkDestroyShaderModule(LogicalDevice, MeshShaderModule, nullptr);
            MeshShaderModule = VK_NULL_HANDLE;
        }
        if (FragmentShaderModule != VK_NULL_HANDLE)
        {
            vkDestroyShaderModule(LogicalDevice, FragmentShaderModule, nullptr);
            FragmentShaderModule = VK_NULL_HANDLE;
        }
    };

    if (InDesc.bUseMeshShader)
    {
#ifdef VK_EXT_mesh_shader
        if (!bSupportsMeshShader)
        {
            throw std::runtime_error("错误：当前设备不支持 VK_EXT_mesh_shader，无法创建 Mesh Shader 管线: " + InDesc.DebugName);
        }

        if (!InDesc.TaskShaderPath.empty())
        {
            TaskShaderModule = CreateShaderModule(Utils::ReadSPV(InDesc.TaskShaderPath));
            VkPipelineShaderStageCreateInfo TaskStage{};
            ZeroVulkanStruct(TaskStage, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
            TaskStage.stage = VK_SHADER_STAGE_TASK_BIT_EXT;
            TaskStage.module = TaskShaderModule;
            TaskStage.pName = InDesc.TaskEntryPoint.c_str();
            ShaderStages.push_back(TaskStage);
        }

        if (!InDesc.MeshShaderPath.empty())
        {
            MeshShaderModule = CreateShaderModule(Utils::ReadSPV(InDesc.MeshShaderPath));
            VkPipelineShaderStageCreateInfo MeshStage{};
            ZeroVulkanStruct(MeshStage, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
            MeshStage.stage = VK_SHADER_STAGE_MESH_BIT_EXT;
            MeshStage.module = MeshShaderModule;
            MeshStage.pName = InDesc.MeshEntryPoint.c_str();
            ShaderStages.push_back(MeshStage);
        }
#else
        throw std::runtime_error("错误：当前 SDK 未包含 VK_EXT_mesh_shader 定义！");
#endif
    }
    else if (!InDesc.VertexShaderPath.empty())
    {
        VertexShaderModule = CreateShaderModule(Utils::ReadSPV(InDesc.VertexShaderPath));
        VkPipelineShaderStageCreateInfo VertexStage{};
        ZeroVulkanStruct(VertexStage, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
        VertexStage.stage = VK_SHADER_STAGE_VERTEX_BIT;
        VertexStage.module = VertexShaderModule;
        VertexStage.pName = InDesc.VertexEntryPoint.c_str();
        ShaderStages.push_back(VertexStage);
    }

    if (!InDesc.FragmentShaderPath.empty())
    {
        FragmentShaderModule = CreateShaderModule(Utils::ReadSPV(InDesc.FragmentShaderPath));
        VkPipelineShaderStageCreateInfo FragmentStage{};
        ZeroVulkanStruct(FragmentStage, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
        FragmentStage.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        FragmentStage.module = FragmentShaderModule;
        FragmentStage.pName = InDesc.FragmentEntryPoint.c_str();
        ShaderStages.push_back(FragmentStage);
    }

    OutPushConstantStages = VulkanUtils::ToVkShaderStageFlags(InDesc.PushConstantStages);
    OutLayout = VK_NULL_HANDLE;
    OutOwnsLayout = false;

    if (InDesc.bUseBindlessLayout)
    {
        check(BindlessManager != nullptr);
        OutLayout = BindlessManager->GetPipelineLayout();
        OutPushConstantStages = BindlessManager->GetPushConstantStages();
        OutOwnsLayout = false;
    }
    else if (InDesc.NativePipelineLayout != nullptr)
    {
        OutLayout = static_cast<VkPipelineLayout>(InDesc.NativePipelineLayout);
        OutOwnsLayout = false;
    }
    else
    {
        VkPushConstantRange PushConstantRange{};
        PushConstantRange.stageFlags = OutPushConstantStages;
        PushConstantRange.offset = 0;
        PushConstantRange.size = InDesc.PushConstantSize;

        VkPipelineLayoutCreateInfo LayoutInfo{};
        ZeroVulkanStruct(LayoutInfo, VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        if (InDesc.PushConstantSize > 0 && OutPushConstantStages != 0)
        {
            LayoutInfo.pushConstantRangeCount = 1;
            LayoutInfo.pPushConstantRanges = &PushConstantRange;
        }

        if (vkCreatePipelineLayout(LogicalDevice, &LayoutInfo, nullptr, &OutLayout) != VK_SUCCESS)
        {
            DestroyTempShaderModules();
            throw std::runtime_error("错误：创建图形管线布局失败！");
        }
        OutOwnsLayout = true;
    }

    VkPipelineVertexInputStateCreateInfo VertexInputInfo{};
    ZeroVulkanStruct(VertexInputInfo, VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);

    VkPipelineInputAssemblyStateCreateInfo InputAssembly{};
    ZeroVulkanStruct(InputAssembly, VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    InputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    InputAssembly.primitiveRestartEnable = VK_FALSE;

    VkPipelineViewportStateCreateInfo ViewportState{};
    ZeroVulkanStruct(ViewportState, VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    ViewportState.viewportCount = 1;
    ViewportState.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo Rasterizer{};
    ZeroVulkanStruct(Rasterizer, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    Rasterizer.depthClampEnable = VK_FALSE;
    Rasterizer.rasterizerDiscardEnable = VK_FALSE;
    Rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    Rasterizer.lineWidth = 1.0f;
    Rasterizer.cullMode = ToVkCullMode(InDesc.CullMode);
    Rasterizer.frontFace = ToVkFrontFace(InDesc.FrontFace);
    Rasterizer.depthBiasEnable = InDesc.bDepthBiasEnable ? VK_TRUE : VK_FALSE;
    Rasterizer.depthBiasConstantFactor = InDesc.DepthBiasConstantFactor;
    Rasterizer.depthBiasClamp = 0.0f;
    Rasterizer.depthBiasSlopeFactor = InDesc.DepthBiasSlopeFactor;

    VkPipelineMultisampleStateCreateInfo Multisampling{};
    ZeroVulkanStruct(Multisampling, VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    Multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    Multisampling.sampleShadingEnable = VK_FALSE;

    VkPipelineDepthStencilStateCreateInfo DepthStencil{};
    ZeroVulkanStruct(DepthStencil, VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
    DepthStencil.depthTestEnable = InDesc.bDepthTest ? VK_TRUE : VK_FALSE;
    DepthStencil.depthWriteEnable = InDesc.bDepthWrite ? VK_TRUE : VK_FALSE;
    DepthStencil.depthCompareOp = ToVkCompareOp(InDesc.DepthCompareOp);
    DepthStencil.depthBoundsTestEnable = VK_FALSE;
    DepthStencil.stencilTestEnable = VK_FALSE;

    std::vector<VkFormat> VkColorFormats;
    VkColorFormats.reserve(InDesc.ColorAttachmentFormats.size());
    for (ERHIFormat Format : InDesc.ColorAttachmentFormats)
    {
        VkColorFormats.push_back(VulkanUtils::ToVkFormat(Format));
    }

    std::vector<VkPipelineColorBlendAttachmentState> BlendAttachments(VkColorFormats.size());
    for (auto& BlendAtt : BlendAttachments)
    {
        BlendAtt = {};
        BlendAtt.colorWriteMask =
            VK_COLOR_COMPONENT_R_BIT |
            VK_COLOR_COMPONENT_G_BIT |
            VK_COLOR_COMPONENT_B_BIT |
            VK_COLOR_COMPONENT_A_BIT;
        BlendAtt.blendEnable = InDesc.bBlendEnable ? VK_TRUE : VK_FALSE;
        if (InDesc.bBlendEnable)
        {
            BlendAtt.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            BlendAtt.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            BlendAtt.colorBlendOp = VK_BLEND_OP_ADD;
            BlendAtt.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            BlendAtt.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            BlendAtt.alphaBlendOp = VK_BLEND_OP_ADD;
        }
    }

    VkPipelineColorBlendStateCreateInfo ColorBlending{};
    ZeroVulkanStruct(ColorBlending, VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    ColorBlending.logicOpEnable = VK_FALSE;
    ColorBlending.attachmentCount = static_cast<uint32_t>(BlendAttachments.size());
    ColorBlending.pAttachments = BlendAttachments.empty() ? nullptr : BlendAttachments.data();

    const VkDynamicState DynamicStates[] =
    {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR
    };
    VkPipelineDynamicStateCreateInfo DynamicState{};
    ZeroVulkanStruct(DynamicState, VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    DynamicState.dynamicStateCount = 2;
    DynamicState.pDynamicStates = DynamicStates;

    VkPipelineRenderingCreateInfo PipelineRenderingInfo{};
    ZeroVulkanStruct(PipelineRenderingInfo, VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
    PipelineRenderingInfo.colorAttachmentCount = static_cast<uint32_t>(VkColorFormats.size());
    PipelineRenderingInfo.pColorAttachmentFormats = VkColorFormats.empty() ? nullptr : VkColorFormats.data();
    PipelineRenderingInfo.depthAttachmentFormat = VulkanUtils::ToVkFormat(InDesc.DepthAttachmentFormat);

    VkGraphicsPipelineCreateInfo PipelineInfo{};
    ZeroVulkanStruct(PipelineInfo, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    if (InDesc.bUseBindlessLayout && ActiveDescriptorMode == ERHIDescriptorMode::DescriptorBuffer)
    {
        PipelineInfo.flags |= VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
    }
    PipelineInfo.stageCount = static_cast<uint32_t>(ShaderStages.size());
    PipelineInfo.pStages = ShaderStages.data();
    // Vulkan VK_EXT_mesh_shader 规范要求：Mesh Shader 管线必须将顶点输入与图元装配状态设为 nullptr
    PipelineInfo.pVertexInputState = InDesc.bUseMeshShader ? nullptr : &VertexInputInfo;
    PipelineInfo.pInputAssemblyState = InDesc.bUseMeshShader ? nullptr : &InputAssembly;
    PipelineInfo.pViewportState = &ViewportState;
    PipelineInfo.pRasterizationState = &Rasterizer;
    PipelineInfo.pMultisampleState = &Multisampling;
    PipelineInfo.pDepthStencilState = &DepthStencil;
    PipelineInfo.pColorBlendState = &ColorBlending;
    PipelineInfo.pDynamicState = &DynamicState;
    PipelineInfo.layout = OutLayout;
    PipelineInfo.basePipelineHandle = VK_NULL_HANDLE;
    PipelineInfo.basePipelineIndex = -1;
    PipelineInfo.pNext = &PipelineRenderingInfo;

    VkPipeline PipelineHandle = VK_NULL_HANDLE;
    VkResult Result = vkCreateGraphicsPipelines(LogicalDevice, VK_NULL_HANDLE, 1, &PipelineInfo, nullptr, &PipelineHandle);

    DestroyTempShaderModules();

    if (Result != VK_SUCCESS)
    {
        if (OutOwnsLayout && OutLayout != VK_NULL_HANDLE)
        {
            vkDestroyPipelineLayout(LogicalDevice, OutLayout, nullptr);
            OutLayout = VK_NULL_HANDLE;
        }
        throw std::runtime_error("错误：创建图形管线失败: " + InDesc.DebugName);
    }

    const auto BuildEnd = std::chrono::high_resolution_clock::now();
    OutBuildMs = std::chrono::duration<double, std::milli>(BuildEnd - BuildStart).count();
    return PipelineHandle;
}

std::unique_ptr<FRHIPipeline> FVulkanDevice::CreateGraphicsPipeline(const FRHIGraphicsPipelineDesc& InDesc)
{
    const bool bEligibleForGpl =
        !InDesc.bUseMeshShader &&
        InDesc.bUseBindlessLayout &&
        InDesc.bAllowGpl &&
        !InDesc.VertexShaderPath.empty();

    if (bEligibleForGpl)
    {
        RecordedBindlessGraphicsDescs.push_back(InDesc);
    }

    // 标准 VS+FS Bindless 管线在 GPL 模式下走 4-Part 模块化子库缓存与快速链接
    if (bEligibleForGpl && bGplEnabled && GplCache != nullptr)
    {
        double TotalBuildMs = 0.0;
        double LinkOnlyMs = 0.0;
        VkPipeline PipelineHandle = GplCache->LinkGraphicsPipeline(InDesc, TotalBuildMs, LinkOnlyMs);
        AccumGplColdBuildMs += TotalBuildMs;
        AccumGplLinkOnlyMs += LinkOnlyMs;

        return std::make_unique<FVulkanPipeline>(
            PipelineHandle,
            BindlessManager->GetPipelineLayout(),
            LogicalDevice,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            BindlessManager->GetPushConstantStages(),
            false);
    }

    VkPipelineLayout Layout = VK_NULL_HANDLE;
    bool bOwnsLayout = false;
    VkShaderStageFlags PushConstantStageFlags = 0;
    double BuildMs = 0.0;
    VkPipeline PipelineHandle = CreateGraphicsPipelineMonolithicRaw(
        InDesc,
        Layout,
        bOwnsLayout,
        PushConstantStageFlags,
        BuildMs);

    if (bEligibleForGpl)
    {
        AccumMonolithicBuildMs += BuildMs;
        ++MonolithicPsoCount;
    }

    if (!InDesc.DebugName.empty())
    {
        SetVulkanObjectName(VK_OBJECT_TYPE_PIPELINE, reinterpret_cast<uint64_t>(PipelineHandle), InDesc.DebugName.c_str());
    }

    return std::make_unique<FVulkanPipeline>(
        PipelineHandle,
        Layout,
        LogicalDevice,
        VK_PIPELINE_BIND_POINT_GRAPHICS,
        PushConstantStageFlags,
        bOwnsLayout);
}

std::unique_ptr<FRHIPipeline> FVulkanDevice::CreateComputePipeline(const FRHIComputePipelineDesc& InDesc)
{
    VkShaderModule ComputeShaderModule = CreateShaderModule(Utils::ReadSPV(InDesc.ComputeShaderPath));

    VkShaderStageFlags PushConstantStageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    bool bOwnsLayout = false;
    if (InDesc.bUseBindlessLayout)
    {
        check(BindlessManager != nullptr);
        Layout = BindlessManager->GetPipelineLayout();
        PushConstantStageFlags = BindlessManager->GetPushConstantStages();
        bOwnsLayout = false;
    }
    else if (InDesc.NativePipelineLayout != nullptr)
    {
        Layout = static_cast<VkPipelineLayout>(InDesc.NativePipelineLayout);
        bOwnsLayout = false;
    }
    else
    {
        VkPushConstantRange PushConstantRange{};
        PushConstantRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        PushConstantRange.offset = 0;
        PushConstantRange.size = InDesc.PushConstantSize;

        VkPipelineLayoutCreateInfo LayoutInfo{};
        ZeroVulkanStruct(LayoutInfo, VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        if (InDesc.PushConstantSize > 0)
        {
            LayoutInfo.pushConstantRangeCount = 1;
            LayoutInfo.pPushConstantRanges = &PushConstantRange;
        }

        if (vkCreatePipelineLayout(LogicalDevice, &LayoutInfo, nullptr, &Layout) != VK_SUCCESS)
        {
            vkDestroyShaderModule(LogicalDevice, ComputeShaderModule, nullptr);
            throw std::runtime_error("错误：创建计算管线布局失败！");
        }
        bOwnsLayout = true;
    }

    VkPipelineShaderStageCreateInfo StageInfo{};
    ZeroVulkanStruct(StageInfo, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    StageInfo.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    StageInfo.module = ComputeShaderModule;
    StageInfo.pName = InDesc.EntryPoint.c_str();

    VkComputePipelineCreateInfo PipelineInfo{};
    ZeroVulkanStruct(PipelineInfo, VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
    if (InDesc.bUseBindlessLayout && ActiveDescriptorMode == ERHIDescriptorMode::DescriptorBuffer)
    {
        PipelineInfo.flags |= VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
    }
    PipelineInfo.stage = StageInfo;
    PipelineInfo.layout = Layout;

    VkPipeline PipelineHandle = VK_NULL_HANDLE;
    VkResult Result = vkCreateComputePipelines(LogicalDevice, VK_NULL_HANDLE, 1, &PipelineInfo, nullptr, &PipelineHandle);

    vkDestroyShaderModule(LogicalDevice, ComputeShaderModule, nullptr);

    if (Result != VK_SUCCESS)
    {
        if (bOwnsLayout && Layout != VK_NULL_HANDLE)
        {
            vkDestroyPipelineLayout(LogicalDevice, Layout, nullptr);
        }
        throw std::runtime_error("错误：创建计算管线失败: " + InDesc.DebugName);
    }

    if (!InDesc.DebugName.empty())
    {
        SetVulkanObjectName(VK_OBJECT_TYPE_PIPELINE, reinterpret_cast<uint64_t>(PipelineHandle), InDesc.DebugName.c_str());
    }

    return std::make_unique<FVulkanPipeline>(
        PipelineHandle,
        Layout,
        LogicalDevice,
        VK_PIPELINE_BIND_POINT_COMPUTE,
        PushConstantStageFlags,
        bOwnsLayout);
}

void FVulkanDevice::UploadTextureData(
    FRHITexture* InTexture,
    const void* InData,
    uint64_t InDataSize,
    uint32_t InMipLevel)
{
    check(InTexture != nullptr && InData != nullptr && InDataSize > 0);
    auto* VulkanTex = static_cast<FVulkanTexture*>(InTexture);
    const FRHITextureDesc& TexDesc = VulkanTex->GetDesc();

    FRHIBufferDesc StagingDesc{};
    StagingDesc.Size = InDataSize;
    StagingDesc.Usage = ERHIBufferUsage::TransferSrc;
    StagingDesc.MemoryUsage = ERHIMemoryUsage::CPUToGPU;
    auto StagingBuffer = CreateBuffer(StagingDesc, InData);
    auto* VulkanStaging = static_cast<FVulkanBuffer*>(StagingBuffer.get());

    const uint32_t MipWidth = std::max(1U, TexDesc.Width >> InMipLevel);
    const uint32_t MipHeight = std::max(1U, TexDesc.Height >> InMipLevel);
    const VkImageAspectFlags AspectMask = VulkanUtils::GetImageAspectFlags(TexDesc.Format);

    ImmediateSubmit([VulkanStaging, VulkanTex, InMipLevel, MipWidth, MipHeight, AspectMask](VkCommandBuffer InCmd)
    {
        // 1. UNDEFINED -> TRANSFER_DST_OPTIMAL
        VkImageMemoryBarrier2 ToTransferDst{};
        ZeroVulkanStruct(ToTransferDst, VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
        ToTransferDst.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
        ToTransferDst.srcAccessMask = VK_ACCESS_2_NONE;
        ToTransferDst.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        ToTransferDst.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        ToTransferDst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ToTransferDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        ToTransferDst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ToTransferDst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ToTransferDst.image = VulkanTex->GetImageHandle();
        ToTransferDst.subresourceRange.aspectMask = AspectMask;
        ToTransferDst.subresourceRange.baseMipLevel = InMipLevel;
        ToTransferDst.subresourceRange.levelCount = 1;
        ToTransferDst.subresourceRange.baseArrayLayer = 0;
        ToTransferDst.subresourceRange.layerCount = 1;

        VkDependencyInfo DepToTransfer{};
        ZeroVulkanStruct(DepToTransfer, VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
        DepToTransfer.imageMemoryBarrierCount = 1;
        DepToTransfer.pImageMemoryBarriers = &ToTransferDst;
        vkCmdPipelineBarrier2(InCmd, &DepToTransfer);

        // 2. Copy Buffer -> Image
        VkBufferImageCopy CopyRegion{};
        CopyRegion.bufferOffset = 0;
        CopyRegion.bufferRowLength = 0;
        CopyRegion.bufferImageHeight = 0;
        CopyRegion.imageSubresource.aspectMask = AspectMask;
        CopyRegion.imageSubresource.mipLevel = InMipLevel;
        CopyRegion.imageSubresource.baseArrayLayer = 0;
        CopyRegion.imageSubresource.layerCount = 1;
        CopyRegion.imageOffset = { 0, 0, 0 };
        CopyRegion.imageExtent = { MipWidth, MipHeight, 1 };

        vkCmdCopyBufferToImage(
            InCmd,
            VulkanStaging->GetHandle(),
            VulkanTex->GetImageHandle(),
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1,
            &CopyRegion);

        // 3. TRANSFER_DST_OPTIMAL -> SHADER_READ_ONLY_OPTIMAL
        VkImageMemoryBarrier2 ToShaderRead{};
        ZeroVulkanStruct(ToShaderRead, VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
        ToShaderRead.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        ToShaderRead.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        ToShaderRead.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        ToShaderRead.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        ToShaderRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        ToShaderRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        ToShaderRead.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ToShaderRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ToShaderRead.image = VulkanTex->GetImageHandle();
        ToShaderRead.subresourceRange.aspectMask = AspectMask;
        ToShaderRead.subresourceRange.baseMipLevel = InMipLevel;
        ToShaderRead.subresourceRange.levelCount = 1;
        ToShaderRead.subresourceRange.baseArrayLayer = 0;
        ToShaderRead.subresourceRange.layerCount = 1;

        VkDependencyInfo DepToShaderRead{};
        ZeroVulkanStruct(DepToShaderRead, VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
        DepToShaderRead.imageMemoryBarrierCount = 1;
        DepToShaderRead.pImageMemoryBarriers = &ToShaderRead;
        vkCmdPipelineBarrier2(InCmd, &DepToShaderRead);
    });
}

void FVulkanDevice::UploadTextureWithMipmaps(
    FRHITexture* InTexture,
    const void* InMip0Data,
    uint64_t InMip0Size)
{
    check(InTexture != nullptr && InMip0Data != nullptr && InMip0Size > 0);
    auto* VulkanTex = static_cast<FVulkanTexture*>(InTexture);
    const FRHITextureDesc& TexDesc = VulkanTex->GetDesc();
    const uint32_t MipLevels = std::max(TexDesc.MipLevels, 1U);

    if (MipLevels <= 1)
    {
        UploadTextureData(InTexture, InMip0Data, InMip0Size, 0);
        return;
    }

    // 验证该格式支持线性 Blit 过滤与源/目标传输
    const VkFormat VkFmt = VulkanUtils::ToVkFormat(TexDesc.Format);
    VkFormatProperties FormatProps{};
    vkGetPhysicalDeviceFormatProperties(PhysicalDevice, VkFmt, &FormatProps);
    const VkFormatFeatureFlags RequiredFeatures =
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
        VK_FORMAT_FEATURE_BLIT_SRC_BIT |
        VK_FORMAT_FEATURE_BLIT_DST_BIT;
    if ((FormatProps.optimalTilingFeatures & RequiredFeatures) != RequiredFeatures)
    {
        throw std::runtime_error("错误：当前纹理格式不支持线性 Mipmap Blit 生成！");
    }

    FRHIBufferDesc StagingDesc{};
    StagingDesc.Size = InMip0Size;
    StagingDesc.Usage = ERHIBufferUsage::TransferSrc;
    StagingDesc.MemoryUsage = ERHIMemoryUsage::CPUToGPU;
    auto StagingBuffer = CreateBuffer(StagingDesc, InMip0Data);
    auto* VulkanStaging = static_cast<FVulkanBuffer*>(StagingBuffer.get());

    const VkImageAspectFlags AspectMask = VulkanUtils::GetImageAspectFlags(TexDesc.Format);

    ImmediateSubmit([VulkanStaging, VulkanTex, TexDesc, MipLevels, AspectMask](VkCommandBuffer InCmd)
    {
        const VkImage Image = VulkanTex->GetImageHandle();

        // 1. Mip 0: UNDEFINED -> TRANSFER_DST_OPTIMAL (为 CopyBufferToImage 准备)
        VkImageMemoryBarrier2 Mip0ToTransferDst{};
        ZeroVulkanStruct(Mip0ToTransferDst, VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
        Mip0ToTransferDst.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
        Mip0ToTransferDst.srcAccessMask = VK_ACCESS_2_NONE;
        Mip0ToTransferDst.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        Mip0ToTransferDst.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        Mip0ToTransferDst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        Mip0ToTransferDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        Mip0ToTransferDst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        Mip0ToTransferDst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        Mip0ToTransferDst.image = Image;
        Mip0ToTransferDst.subresourceRange = { AspectMask, 0, 1, 0, 1 };

        VkDependencyInfo DepCopyInit{};
        ZeroVulkanStruct(DepCopyInit, VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
        DepCopyInit.imageMemoryBarrierCount = 1;
        DepCopyInit.pImageMemoryBarriers = &Mip0ToTransferDst;
        vkCmdPipelineBarrier2(InCmd, &DepCopyInit);

        // 2. 拷贝 Mip 0 原始像素数据
        VkBufferImageCopy CopyRegion{};
        CopyRegion.bufferOffset = 0;
        CopyRegion.bufferRowLength = 0;
        CopyRegion.bufferImageHeight = 0;
        CopyRegion.imageSubresource = { AspectMask, 0, 0, 1 };
        CopyRegion.imageOffset = { 0, 0, 0 };
        CopyRegion.imageExtent = { TexDesc.Width, TexDesc.Height, 1 };

        vkCmdCopyBufferToImage(
            InCmd,
            VulkanStaging->GetHandle(),
            Image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1,
            &CopyRegion);

        // 3. 逐级 Blit 生成 Mip 1 .. MipLevels-1 (精确 Sync2 屏障)
        int32_t MipWidth = static_cast<int32_t>(TexDesc.Width);
        int32_t MipHeight = static_cast<int32_t>(TexDesc.Height);

        for (uint32_t Mip = 1; Mip < MipLevels; ++Mip)
        {
            const int32_t NextWidth = std::max(1, MipWidth / 2);
            const int32_t NextHeight = std::max(1, MipHeight / 2);

            VkImageMemoryBarrier2 PreBlitBarriers[2]{};

            // Mip-1: TRANSFER_DST_OPTIMAL -> TRANSFER_SRC_OPTIMAL
            ZeroVulkanStruct(PreBlitBarriers[0], VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
            PreBlitBarriers[0].srcStageMask = (Mip == 1) ? VK_PIPELINE_STAGE_2_COPY_BIT : VK_PIPELINE_STAGE_2_BLIT_BIT;
            PreBlitBarriers[0].srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            PreBlitBarriers[0].dstStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT;
            PreBlitBarriers[0].dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
            PreBlitBarriers[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            PreBlitBarriers[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            PreBlitBarriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            PreBlitBarriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            PreBlitBarriers[0].image = Image;
            PreBlitBarriers[0].subresourceRange = { AspectMask, Mip - 1, 1, 0, 1 };

            // Mip: UNDEFINED -> TRANSFER_DST_OPTIMAL
            ZeroVulkanStruct(PreBlitBarriers[1], VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
            PreBlitBarriers[1].srcStageMask = VK_PIPELINE_STAGE_2_NONE;
            PreBlitBarriers[1].srcAccessMask = VK_ACCESS_2_NONE;
            PreBlitBarriers[1].dstStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT;
            PreBlitBarriers[1].dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            PreBlitBarriers[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            PreBlitBarriers[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            PreBlitBarriers[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            PreBlitBarriers[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            PreBlitBarriers[1].image = Image;
            PreBlitBarriers[1].subresourceRange = { AspectMask, Mip, 1, 0, 1 };

            VkDependencyInfo DepPreBlit{};
            ZeroVulkanStruct(DepPreBlit, VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
            DepPreBlit.imageMemoryBarrierCount = 2;
            DepPreBlit.pImageMemoryBarriers = PreBlitBarriers;
            vkCmdPipelineBarrier2(InCmd, &DepPreBlit);

            // 线性 Blit 降采样
            VkImageBlit Blit{};
            Blit.srcSubresource = { AspectMask, Mip - 1, 0, 1 };
            Blit.srcOffsets[0] = { 0, 0, 0 };
            Blit.srcOffsets[1] = { MipWidth, MipHeight, 1 };
            Blit.dstSubresource = { AspectMask, Mip, 0, 1 };
            Blit.dstOffsets[0] = { 0, 0, 0 };
            Blit.dstOffsets[1] = { NextWidth, NextHeight, 1 };

            vkCmdBlitImage(
                InCmd,
                Image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                Image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                1, &Blit,
                VK_FILTER_LINEAR);

            // Mip-1 读取完成：TRANSFER_SRC_OPTIMAL -> SHADER_READ_ONLY_OPTIMAL
            VkImageMemoryBarrier2 SrcToShaderRead{};
            ZeroVulkanStruct(SrcToShaderRead, VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
            SrcToShaderRead.srcStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT;
            SrcToShaderRead.srcAccessMask = VK_ACCESS_2_NONE;
            SrcToShaderRead.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            SrcToShaderRead.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            SrcToShaderRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            SrcToShaderRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            SrcToShaderRead.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            SrcToShaderRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            SrcToShaderRead.image = Image;
            SrcToShaderRead.subresourceRange = { AspectMask, Mip - 1, 1, 0, 1 };

            VkDependencyInfo DepPostBlit{};
            ZeroVulkanStruct(DepPostBlit, VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
            DepPostBlit.imageMemoryBarrierCount = 1;
            DepPostBlit.pImageMemoryBarriers = &SrcToShaderRead;
            vkCmdPipelineBarrier2(InCmd, &DepPostBlit);

            MipWidth = NextWidth;
            MipHeight = NextHeight;
        }

        // 4. 最后一级 Mip: TRANSFER_DST_OPTIMAL -> SHADER_READ_ONLY_OPTIMAL
        VkImageMemoryBarrier2 LastToShaderRead{};
        ZeroVulkanStruct(LastToShaderRead, VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2);
        LastToShaderRead.srcStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT;
        LastToShaderRead.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        LastToShaderRead.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        LastToShaderRead.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        LastToShaderRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        LastToShaderRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        LastToShaderRead.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        LastToShaderRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        LastToShaderRead.image = Image;
        LastToShaderRead.subresourceRange = { AspectMask, MipLevels - 1, 1, 0, 1 };

        VkDependencyInfo DepLast{};
        ZeroVulkanStruct(DepLast, VK_STRUCTURE_TYPE_DEPENDENCY_INFO);
        DepLast.imageMemoryBarrierCount = 1;
        DepLast.pImageMemoryBarriers = &LastToShaderRead;
        vkCmdPipelineBarrier2(InCmd, &DepLast);
    });
}

uint32_t FVulkanDevice::RegisterBindlessSampler(FRHISampler* InSampler)
{
    check(BindlessManager != nullptr);
    return BindlessManager->RegisterSampler(InSampler);
}

uint32_t FVulkanDevice::RegisterBindlessTexture(FRHITextureView* InView)
{
    check(BindlessManager != nullptr);
    return BindlessManager->RegisterTexture(InView);
}

void FVulkanDevice::UpdateBindlessTexture(uint32_t InSlot, FRHITextureView* InView)
{
    check(BindlessManager != nullptr);
    BindlessManager->UpdateTexture(InSlot, InView);
}

uint32_t FVulkanDevice::RegisterBindlessStorageTexture(FRHITextureView* InView)
{
    check(BindlessManager != nullptr);
    return BindlessManager->RegisterStorageTexture(InView);
}

void FVulkanDevice::UpdateBindlessStorageTexture(uint32_t InSlot, FRHITextureView* InView)
{
    check(BindlessManager != nullptr);
    BindlessManager->UpdateStorageTexture(InSlot, InView);
}

uint32_t FVulkanDevice::RegisterBindlessStorageBuffer(FRHIBuffer* InBuffer)
{
    check(BindlessManager != nullptr);
    return BindlessManager->RegisterStorageBuffer(InBuffer);
}

void FVulkanDevice::UpdateBindlessStorageBuffer(uint32_t InSlot, FRHIBuffer* InBuffer)
{
    check(BindlessManager != nullptr);
    BindlessManager->UpdateStorageBuffer(InSlot, InBuffer);
}

void FVulkanDevice::SetVulkanObjectName(VkObjectType InObjectType, uint64_t InHandle, const char* InName) const
{
    if (SetDebugUtilsObjectNameFn == nullptr ||
        LogicalDevice == VK_NULL_HANDLE ||
        InHandle == 0ULL ||
        InName == nullptr ||
        InName[0] == '\0')
    {
        return;
    }

    VkDebugUtilsObjectNameInfoEXT NameInfo{};
    ZeroVulkanStruct(NameInfo, VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT);
    NameInfo.objectType = InObjectType;
    NameInfo.objectHandle = InHandle;
    NameInfo.pObjectName = InName;
    SetDebugUtilsObjectNameFn(LogicalDevice, &NameInfo);
}

void FVulkanDevice::SetResourceName(FRHIResource* InResource, const char* InName)
{
    if (InResource == nullptr || InName == nullptr || SetDebugUtilsObjectNameFn == nullptr)
    {
        return;
    }

    if (auto* Buffer = dynamic_cast<FVulkanBuffer*>(InResource))
    {
        SetVulkanObjectName(VK_OBJECT_TYPE_BUFFER, reinterpret_cast<uint64_t>(Buffer->GetHandle()), InName);
    }
    else if (auto* Texture = dynamic_cast<FVulkanTexture*>(InResource))
    {
        SetVulkanObjectName(VK_OBJECT_TYPE_IMAGE, reinterpret_cast<uint64_t>(Texture->GetImageHandle()), InName);
        if (auto* DefaultView = dynamic_cast<FVulkanTextureView*>(Texture->GetDefaultView()))
        {
            const std::string ViewName = std::string(InName) + "_DefaultView";
            SetVulkanObjectName(VK_OBJECT_TYPE_IMAGE_VIEW, reinterpret_cast<uint64_t>(DefaultView->GetHandle()), ViewName.c_str());
        }
    }
    else if (auto* TextureView = dynamic_cast<FVulkanTextureView*>(InResource))
    {
        SetVulkanObjectName(VK_OBJECT_TYPE_IMAGE_VIEW, reinterpret_cast<uint64_t>(TextureView->GetHandle()), InName);
    }
    else if (auto* Sampler = dynamic_cast<FVulkanSampler*>(InResource))
    {
        SetVulkanObjectName(VK_OBJECT_TYPE_SAMPLER, reinterpret_cast<uint64_t>(Sampler->GetHandle()), InName);
    }
    else if (auto* Pipeline = dynamic_cast<FVulkanPipeline*>(InResource))
    {
        SetVulkanObjectName(VK_OBJECT_TYPE_PIPELINE, reinterpret_cast<uint64_t>(Pipeline->GetHandle()), InName);
    }
}

const std::vector<FGpuTimingResult>& FVulkanDevice::GetLastFrameGpuTimings() const
{
    static const std::vector<FGpuTimingResult> EmptyResults;
    return Profiler ? Profiler->GetLastFrameResults() : EmptyResults;
}

void FVulkanDevice::ResolveFinalGpuTimings(uint32_t InFrameSlot)
{
    if (Profiler)
    {
        Profiler->ResolveFrameSlot(InFrameSlot);
    }
}

FGplStats FVulkanDevice::GetGplStats() const
{
    FGplStats Stats{};
    Stats.bSupported = bSupportsGpl;
    Stats.bFastLinking = bGplFastLinking;
    Stats.bEnabled = bGplEnabled;

    if (GplCache && bGplEnabled)
    {
        Stats.VertexInputLibCount = GplCache->GetVertexInputLibCount();
        Stats.PreRasterLibCount = GplCache->GetPreRasterLibCount();
        Stats.FragmentShaderLibCount = GplCache->GetFragmentShaderLibCount();
        Stats.FragmentOutputLibCount = GplCache->GetFragmentOutputLibCount();
        Stats.TotalSharedLibs = GplCache->GetTotalSharedLibCount();
        Stats.LinkedPsoCount = GplCache->GetLinkedPsoCount();
        Stats.CacheHitCount = GplCache->GetCacheHitCount();
        if (Stats.LinkedPsoCount > 0U)
        {
            Stats.GplColdBuildMs = AccumGplColdBuildMs / static_cast<double>(Stats.LinkedPsoCount);
        }
    }

    if (bHasGplBenchmark)
    {
        Stats.MonolithicAvgMs = BenchMonolithicAvgMs;
        Stats.GplIncrementalLinkMs = BenchGplIncrementalLinkMs;
    }
    else if (MonolithicPsoCount > 0U)
    {
        Stats.MonolithicAvgMs = AccumMonolithicBuildMs / static_cast<double>(MonolithicPsoCount);
    }
    else if (Stats.LinkedPsoCount > 0U)
    {
        Stats.GplIncrementalLinkMs = AccumGplLinkOnlyMs / static_cast<double>(Stats.LinkedPsoCount);
    }

    if (Stats.MonolithicAvgMs > 1e-6 && Stats.GplIncrementalLinkMs > 1e-6)
    {
        Stats.LinkSpeedup = Stats.MonolithicAvgMs / Stats.GplIncrementalLinkMs;
    }
    else
    {
        Stats.LinkSpeedup = 1.0;
    }

    return Stats;
}

void FVulkanDevice::RunGplBenchmark()
{
    auto SpvExists = [](const std::string& InFilename) -> bool
    {
        std::error_code Ec;
        return std::filesystem::exists(std::filesystem::path(SHADER_ROOT) / InFilename, Ec);
    };

    if (bGplEnabled && GplCache != nullptr && !RecordedBindlessGraphicsDescs.empty())
    {
        // 在实际活跃的 Bindless VS+FS 管线上执行真实变体基准测试（HLSL <-> Slang Fragment 子库替换）
        struct FVariantPair
        {
            FRHIGraphicsPipelineDesc BaseDesc;
            std::string AltFragPath;
        };
        std::vector<FVariantPair> Variants;

        for (const FRHIGraphicsPipelineDesc& Desc : RecordedBindlessGraphicsDescs)
        {
            if (Desc.FragmentShaderPath == "PostProcessToneMap.frag.spv" && SpvExists("PostProcessToneMap.slang.frag.spv"))
            {
                Variants.push_back({ Desc, "PostProcessToneMap.slang.frag.spv" });
            }
            else if (Desc.FragmentShaderPath == "PostProcessToneMap.slang.frag.spv" && SpvExists("PostProcessToneMap.frag.spv"))
            {
                Variants.push_back({ Desc, "PostProcessToneMap.frag.spv" });
            }
            else if (Desc.FragmentShaderPath == "BindlessPbr.frag.spv" && SpvExists("BindlessPbr.slang.frag.spv"))
            {
                Variants.push_back({ Desc, "BindlessPbr.slang.frag.spv" });
            }
            else if (Desc.FragmentShaderPath == "BindlessPbr.slang.frag.spv" && SpvExists("BindlessPbr.frag.spv"))
            {
                Variants.push_back({ Desc, "BindlessPbr.frag.spv" });
            }
        }

        // 若当前机器未安装 slangc，则回退使用 HiZDebug / SdfDebug 复用相同的 VI/PreRaster/FO 子库进行变体基准
        if (Variants.empty())
        {
            for (const FRHIGraphicsPipelineDesc& Desc : RecordedBindlessGraphicsDescs)
            {
                if (Desc.FragmentShaderPath == "PostProcessToneMap.frag.spv" && SpvExists("SdfDebug.frag.spv"))
                {
                    Variants.push_back({ Desc, "SdfDebug.frag.spv" });
                    break;
                }
            }
        }

        double MonoTotalMs = 0.0;
        uint32_t MonoSamples = 0;
        double IncLinkTotalMs = 0.0;
        uint32_t IncLinkSamples = 0;

        for (const FVariantPair& Pair : Variants)
        {
            // 1. 测量传统 Monolithic 全量构建相同变体管线的真实耗时
            FRHIGraphicsPipelineDesc MonoDesc = Pair.BaseDesc;
            MonoDesc.FragmentShaderPath = Pair.AltFragPath;
            MonoDesc.DebugName = "GplBenchMonoVariant";

            VkPipelineLayout TempLayout = VK_NULL_HANDLE;
            bool bTempOwnsLayout = false;
            VkShaderStageFlags TempStages = 0;
            double MonoMs = 0.0;
            VkPipeline TempMono = CreateGraphicsPipelineMonolithicRaw(
                MonoDesc, TempLayout, bTempOwnsLayout, TempStages, MonoMs);
            vkDestroyPipeline(LogicalDevice, TempMono, nullptr);
            if (bTempOwnsLayout && TempLayout != VK_NULL_HANDLE)
            {
                vkDestroyPipelineLayout(LogicalDevice, TempLayout, nullptr);
            }
            MonoTotalMs += MonoMs;
            ++MonoSamples;

            // 2. 测量 GPL 复用共享 VI/PreRaster/FO 子库并增量链接该变体 Fragment 子库的真实耗时
            const double LinkMs = GplCache->BenchmarkVariantSwapLinkMs(Pair.BaseDesc, Pair.AltFragPath, "PSMain");
            IncLinkTotalMs += LinkMs;
            ++IncLinkSamples;
        }

        if (MonoSamples > 0U)
        {
            BenchMonolithicAvgMs = MonoTotalMs / static_cast<double>(MonoSamples);
        }
        if (IncLinkSamples > 0U)
        {
            BenchGplIncrementalLinkMs = IncLinkTotalMs / static_cast<double>(IncLinkSamples);
        }
        else if (GplCache->GetLinkedPsoCount() > 0U)
        {
            BenchGplIncrementalLinkMs = AccumGplLinkOnlyMs / static_cast<double>(GplCache->GetLinkedPsoCount());
        }
        bHasGplBenchmark = (MonoSamples > 0U || IncLinkSamples > 0U);
    }
    else if (MonolithicPsoCount > 0U)
    {
        BenchMonolithicAvgMs = AccumMonolithicBuildMs / static_cast<double>(MonolithicPsoCount);
        BenchGplIncrementalLinkMs = 0.0;
        bHasGplBenchmark = true;
    }

    const FGplStats Stats = GetGplStats();
    std::cout << std::fixed << std::setprecision(3)
              << "[GplStats] Supported=" << (Stats.bSupported ? "Yes" : "No")
              << ", Mode=" << (Stats.bEnabled ? "GPL" : "Monolithic")
              << ", SharedLibs=" << Stats.TotalSharedLibs
              << " (VI:" << Stats.VertexInputLibCount
              << "/Pre:" << Stats.PreRasterLibCount
              << "/Frag:" << Stats.FragmentShaderLibCount
              << "/FO:" << Stats.FragmentOutputLibCount
              << ", Hits:" << Stats.CacheHitCount << ")"
              << ", LinkedPsos=" << Stats.LinkedPsoCount
              << ", MonolithicAvgMs=" << Stats.MonolithicAvgMs
              << ", GplColdBuildMs=" << Stats.GplColdBuildMs
              << ", GplIncrementalLinkMs=" << Stats.GplIncrementalLinkMs
              << ", LinkSpeedup=" << std::setprecision(2) << Stats.LinkSpeedup << "x"
              << std::defaultfloat << std::endl;
}

const char* FVulkanDevice::GetSerReorderingHintName() const
{
#ifdef VK_NV_ray_tracing_invocation_reorder
    if (!bSupportsSer)
    {
        return "NONE";
    }
    return (SerReorderingHint == VK_RAY_TRACING_INVOCATION_REORDER_MODE_REORDER_NV)
        ? "REORDER"
        : "DONT_REORDER";
#else
    return "NONE";
#endif
}

bool FVulkanDevice::HasDedicatedAsyncCompute() const
{
    return QueueIndices.GraphicsFamily.has_value() &&
           QueueIndices.ComputeFamily.has_value() &&
           (QueueIndices.GraphicsFamily.value() != QueueIndices.ComputeFamily.value());
}

FRHICommandList* FVulkanDevice::BeginAsyncCompute()
{
    if (!HasDedicatedAsyncCompute() || !AsyncComputeCmdList || AsyncComputeCommandBuffers.empty())
    {
        return nullptr;
    }

    const uint32_t FrameIndex = static_cast<uint32_t>(CurrentCpuFrame % MAX_FRAMES_IN_FLIGHT);
    VkCommandBuffer ComputeCmd = AsyncComputeCommandBuffers[FrameIndex];
    vkResetCommandBuffer(ComputeCmd, 0);

    AsyncComputeCmdList->SetHandle(ComputeCmd);
    AsyncComputeCmdList->Begin();
    return AsyncComputeCmdList.get();
}

void FVulkanDevice::SubmitAsyncCompute()
{
    if (!HasDedicatedAsyncCompute() || !AsyncComputeCmdList || !ComputeQueue || AsyncComputeTimelineSemaphore == VK_NULL_HANDLE)
    {
        return;
    }

    const uint32_t FrameIndex = static_cast<uint32_t>(CurrentCpuFrame % MAX_FRAMES_IN_FLIGHT);
    AsyncComputeCmdList->End();

    ++AsyncComputeTimelineValue;
    PendingAsyncComputeWaitValue = AsyncComputeTimelineValue;
    SlotAsyncComputeValues[FrameIndex] = AsyncComputeTimelineValue;
    bAsyncComputeSubmittedThisFrame = true;

    // 等待上一帧 Graphics 完成，避免与上一帧的 SkyComposite / VisBufferShade 产生跨帧读写竞争；
    // 随后与当前帧 Graphics Batch 1 (ShadowCSM + Phase1/2Cull + Phase1/2Draw) 在独立队列族上真正硬件并行！
    VkSemaphoreSubmitInfo WaitPrevGraphics{};
    uint32_t WaitCount = 0;
    if (CurrentCpuFrame > 0ULL)
    {
        ZeroVulkanStruct(WaitPrevGraphics, VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
        WaitPrevGraphics.semaphore = GraphicsTimelineSemaphore;
        WaitPrevGraphics.value = CurrentCpuFrame;
        WaitPrevGraphics.stageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        WaitCount = 1;
    }

    VkCommandBufferSubmitInfo CmdInfo{};
    ZeroVulkanStruct(CmdInfo, VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);
    CmdInfo.commandBuffer = AsyncComputeCommandBuffers[FrameIndex];

    VkSemaphoreSubmitInfo SignalInfo{};
    ZeroVulkanStruct(SignalInfo, VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
    SignalInfo.semaphore = AsyncComputeTimelineSemaphore;
    SignalInfo.value = AsyncComputeTimelineValue;
    SignalInfo.stageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;

    VkSubmitInfo2 SubmitInfo{};
    ZeroVulkanStruct(SubmitInfo, VK_STRUCTURE_TYPE_SUBMIT_INFO_2);
    SubmitInfo.waitSemaphoreInfoCount = WaitCount;
    SubmitInfo.pWaitSemaphoreInfos = (WaitCount > 0U) ? &WaitPrevGraphics : nullptr;
    SubmitInfo.commandBufferInfoCount = 1;
    SubmitInfo.pCommandBufferInfos = &CmdInfo;
    SubmitInfo.signalSemaphoreInfoCount = 1;
    SubmitInfo.pSignalSemaphoreInfos = &SignalInfo;

    ComputeQueue->Submit(SubmitInfo, VK_NULL_HANDLE);
}

void FVulkanDevice::SplitGraphicsBeforeAsyncWait()
{
    if (!bFrameInProgress || bSplitGraphicsThisFrame || !bAsyncComputeSubmittedThisFrame)
    {
        return;
    }

    const uint32_t FrameIndex = static_cast<uint32_t>(CurrentCpuFrame % MAX_FRAMES_IN_FLIGHT);

    // 结束并立即提交 Graphics Batch 1 (与 Async Compute Queue Family 2 硬件并行执行)
    CurrentFrameCmdList->End();

    VkSemaphoreSubmitInfo WaitBinary{};
    ZeroVulkanStruct(WaitBinary, VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
    WaitBinary.semaphore = ImageAvailableSemaphores[FrameIndex];
    WaitBinary.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

    VkCommandBufferSubmitInfo CmdInfo{};
    ZeroVulkanStruct(CmdInfo, VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);
    CmdInfo.commandBuffer = CommandBuffers[FrameIndex];

    VkSubmitInfo2 SubmitInfo{};
    ZeroVulkanStruct(SubmitInfo, VK_STRUCTURE_TYPE_SUBMIT_INFO_2);
    SubmitInfo.waitSemaphoreInfoCount = 1;
    SubmitInfo.pWaitSemaphoreInfos = &WaitBinary;
    SubmitInfo.commandBufferInfoCount = 1;
    SubmitInfo.pCommandBufferInfos = &CmdInfo;
    SubmitInfo.signalSemaphoreInfoCount = 0;
    SubmitInfo.pSignalSemaphoreInfos = nullptr;

    GraphicsQueue->Submit(SubmitInfo, VK_NULL_HANDLE);

    // 切换至 Graphics Batch 2 命令缓冲（将在 EndFrame 时等待 AsyncComputeTimelineSemaphore 后执行后半帧）
    VkCommandBuffer Batch2Cmd = SecondaryGraphicsCommandBuffers[FrameIndex];
    vkResetCommandBuffer(Batch2Cmd, 0);
    CurrentFrameCmdList->SetHandle(Batch2Cmd);
    CurrentFrameCmdList->Begin();
    bSplitGraphicsThisFrame = true;
}
