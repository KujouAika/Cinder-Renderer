#define VMA_IMPLEMENTATION
#include "ThirdParty/VMA/vk_mem_alloc.h"
#include "RHI/Vulkan/VulkanSwapchain.h"
#include "RHI/Vulkan/VulkanDevice.h"
#include "RHI/Vulkan/VulkanQueue.h"
#include "RHI/Vulkan/VulkanBuffer.h"
#include "RHI/Vulkan/VulkanTexture.h"
#include "Application/Window.h"

namespace { // 匿名命名空间，相当于 C 语言的 static 全局变量，只在当前文件可见
    const std::vector<const char*> ValidationLayers =
    {
        "VK_LAYER_KHRONOS_validation",
    };

    const std::vector<const char*> DeviceExtensions =
    {
        VK_KHR_SWAPCHAIN_EXTENSION_NAME,
    };

    // 1. 代理函数 (Proxy Functions)
    VkResult CreateDebugUtilsMessengerEXT(VkInstance Ininstance, const VkDebugUtilsMessengerCreateInfoEXT* InCreateInfo, const VkAllocationCallbacks* InAllocator, VkDebugUtilsMessengerEXT* InDebugMessenger)
    {
        auto func = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(Ininstance, "vkCreateDebugUtilsMessengerEXT");
        if (func != nullptr)
        {
            return func(Ininstance, InCreateInfo, InAllocator, InDebugMessenger);
        }
        else
        {
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        }
    }

    void DestroyDebugUtilsMessengerEXT(VkInstance InInstance, VkDebugUtilsMessengerEXT InDebugMessenger, const VkAllocationCallbacks* InAllocator)
    {
        auto func = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(InInstance, "vkDestroyDebugUtilsMessengerEXT");
        if (func != nullptr)
        {
            func(InInstance, InDebugMessenger, InAllocator);
        }
    }

    // 2. 调试回调函数
    VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT InMessageSeverity,
        VkDebugUtilsMessageTypeFlagsEXT InMessageType,
        const VkDebugUtilsMessengerCallbackDataEXT* InCallbackData,
        void* pUserData)
    {

        if (InMessageSeverity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
        {
            std::cerr << "validation layer: " << InCallbackData->pMessage << std::endl;
        }
        return VK_FALSE;
    }

    void PopulateDebugMessengerCreateInfo(VkDebugUtilsMessengerCreateInfoEXT& InCreateInfo)
    {
        ZeroVulkanStruct(InCreateInfo, VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT);
        InCreateInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        InCreateInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;

        InCreateInfo.pfnUserCallback = DebugCallback;
    }
}

FVulkanDevice::FVulkanDevice(FWindow& WindowObj) : WindowRef(WindowObj) {}

void FVulkanDevice::Init()
{
    CreateInstance();
    SetupDebugMessenger();
    CreateSurface();
    PickPhysicalDevice();
    CreateLogicalDevice();

    CreateAllocator();

    Swapchain = std::make_unique<FVulkanSwapchain>(Instance, WINDOW_DEFAULT_WIDTH, WINDOW_DEFAULT_HEIGHT, *this, WindowRef);

    CreatePipelineLayout();
    CreateGraphicsPipeline();
    CreateCommandPool();
    CreateCommandBuffers();  // 创建命令缓冲区

    CreateSyncObjects();

    CurrentFrameCmdList = std::make_unique<FVulkanCommandBuffer>(LogicalDevice, VK_NULL_HANDLE);
}

void FVulkanDevice::Destroy()
{
}

void FVulkanDevice::Resize(const uint32_t& InWidth, const uint32_t& InHeight)
{
    vkDeviceWaitIdle(LogicalDevice);

    // 释放旧的命令缓冲区
    if (!CommandBuffers.empty())
    {
        vkFreeCommandBuffers(LogicalDevice, CommandPool, static_cast<uint32_t>(CommandBuffers.size()), CommandBuffers.data());
        CommandBuffers.clear();
    }

    // 重新创建交换链
    Swapchain->Resize(InWidth, InHeight);

    // 重新创建命令缓冲区（数量可能已改变）
    CreateCommandBuffers();

    std::cout << "窗口大小调整完成: " << InWidth << "x" << InHeight << std::endl;
}

FVulkanDevice::~FVulkanDevice()
{
    if (LogicalDevice != VK_NULL_HANDLE)
    {
        vkDeviceWaitIdle(LogicalDevice);
    }

    if (GraphicsTimelineSemaphore != VK_NULL_HANDLE)
    {
        vkDestroySemaphore(LogicalDevice, GraphicsTimelineSemaphore, nullptr);
    }

    for (VkSemaphore Semaphore : PresentSemaphores)
    {
        vkDestroySemaphore(LogicalDevice, Semaphore, nullptr);
    }

    for (VkSemaphore Semaphore : ImageAvailableSemaphores)
    {
        vkDestroySemaphore(LogicalDevice, Semaphore, nullptr);
    }

    if (CommandPool != VK_NULL_HANDLE)
    {
        vkDestroyCommandPool(LogicalDevice, CommandPool, nullptr);
    }

    // Reset pipeline wrapper (will destroy pipeline and layout)
    if (TrianglePipeline)
    {
        TrianglePipeline.reset();
        GraphicsPipeline = VK_NULL_HANDLE;
        PipelineLayout = VK_NULL_HANDLE;
    }

    if (Swapchain)
    {
        Swapchain.reset();
    }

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

    if (bEnableRHIValidation)
    {
        DestroyDebugUtilsMessengerEXT(Instance, DebugMessenger, nullptr);
    }

    vkDestroyInstance(Instance, nullptr);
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

    VkDebugUtilsMessengerCreateInfoEXT DebugCreateInfo{};
    if (bEnableRHIValidation)
    {
        Extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        CreateInfo.enabledLayerCount = static_cast<uint32_t>(ValidationLayers.size());
        CreateInfo.ppEnabledLayerNames = ValidationLayers.data();

        PopulateDebugMessengerCreateInfo(DebugCreateInfo);
        CreateInfo.pNext = (VkDebugUtilsMessengerCreateInfoEXT*)&DebugCreateInfo;
    }
    else
    {
        CreateInfo.enabledLayerCount = 0;
        CreateInfo.pNext = nullptr;
    }

    CreateInfo.enabledExtensionCount = static_cast<uint32_t>(Extensions.size());
    CreateInfo.ppEnabledExtensionNames = Extensions.data();

    std::cout << "Creating Vulkan Instance..." << std::endl;
    if (vkCreateInstance(&CreateInfo, nullptr, &Instance) != VK_SUCCESS)
    {
        throw std::runtime_error("failed to create instance!");
    }
    std::cout << "Vulkan Instance created successfully!" << std::endl;
}

void FVulkanDevice::SetupDebugMessenger()
{
    if (!bEnableRHIValidation) return;

    VkDebugUtilsMessengerCreateInfoEXT CreateInfo{};
    // 复用填充逻辑
    PopulateDebugMessengerCreateInfo(CreateInfo);

    if (CreateDebugUtilsMessengerEXT(Instance, &CreateInfo, nullptr, &DebugMessenger) != VK_SUCCESS)
    {
        throw std::runtime_error("failed to set up debug messenger!");
    }
}

void FVulkanDevice::CreateSurface()
{
    if (!SDL_Vulkan_CreateSurface(WindowRef.GetNativeWindow(), Instance, &Surface))
    {
        throw std::runtime_error("failed to create window surface!");
    }
}

void FVulkanDevice::PickPhysicalDevice()
{
    FSelectionResult Result = FVulkanDevice::Select(Instance, Surface);
    PhysicalDevice = Result.PhysicalDevice;
    QueueIndices = Result.Indices;

    VkPhysicalDeviceProperties Props;
    vkGetPhysicalDeviceProperties(PhysicalDevice, &Props);
    std::cout << "Selected GPU: " << Props.deviceName << std::endl;

    std::cout << "Graphics Family Index: " << QueueIndices.GraphicsFamily.value() << std::endl;
    std::cout << "Present Family Index: " << QueueIndices.PresentFamily.value() << std::endl;
    std::cout << "Compute Family Index:  " << QueueIndices.ComputeFamily.value() << std::endl;

    if (QueueIndices.GraphicsFamily.value() != QueueIndices.ComputeFamily.value())
    {
        std::cout << ">> Dedicated Async Compute Queue Found! (True Async)" << std::endl;
    }
    else
    {
        std::cout << ">> Shared Graphics/Compute Queue. (Fallback)" << std::endl;
    }
}

void FVulkanDevice::CreateLogicalDevice()
{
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
        QueueCreateInfo.queueCount = 1; // 每个族我们只需要 1 个队列句柄
        QueueCreateInfo.pQueuePriorities = &QueuePriority;

        QueueCreateInfos.push_back(QueueCreateInfo);
    }

    VkDeviceCreateInfo CreateInfo{};
    ZeroVulkanStruct(CreateInfo, VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
    CreateInfo.queueCreateInfoCount = static_cast<uint32_t>(QueueCreateInfos.size());
    CreateInfo.pQueueCreateInfos = QueueCreateInfos.data();
    CreateInfo.enabledExtensionCount = static_cast<uint32_t>(DeviceExtensions.size());
    CreateInfo.ppEnabledExtensionNames = DeviceExtensions.data();

    VkPhysicalDeviceVulkan12Features vulkan12Features{};
    ZeroVulkanStruct(vulkan12Features, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);
    vulkan12Features.bufferDeviceAddress = VK_TRUE; // BDA
    vulkan12Features.descriptorIndexing = VK_TRUE; // Bindless
    vulkan12Features.timelineSemaphore = VK_TRUE; // Timeline Semaphore
    vulkan12Features.imagelessFramebuffer = VK_TRUE; // Imageless Framebuffer

    VkPhysicalDeviceVulkan13Features vulkan13Features{};
    ZeroVulkanStruct(vulkan13Features, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES);
    vulkan13Features.dynamicRendering = VK_TRUE;
    vulkan13Features.synchronization2 = VK_TRUE;
    vulkan12Features.pNext = &vulkan13Features;

    VkPhysicalDeviceFeatures DeviceFeatures{};
    DeviceFeatures.samplerAnisotropy = VK_TRUE;
    DeviceFeatures.geometryShader = VK_TRUE;
    
    VkPhysicalDeviceFeatures2 physicalDeviceFeatures2{};
    ZeroVulkanStruct(physicalDeviceFeatures2, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
    physicalDeviceFeatures2.features = DeviceFeatures;
    physicalDeviceFeatures2.pNext = &vulkan12Features;

    CreateInfo.pNext = &physicalDeviceFeatures2;

    if (vkCreateDevice(PhysicalDevice, &CreateInfo, nullptr, &LogicalDevice) != VK_SUCCESS)
    {
        throw std::runtime_error("failed to create logical device!");
    }

    // 检测 Imageless Framebuffer 支持
    VkPhysicalDeviceVulkan12Features SupportedVulkan12Features{};
    ZeroVulkanStruct(SupportedVulkan12Features, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);

    VkPhysicalDeviceFeatures2 SupportedFeatures{};
    ZeroVulkanStruct(SupportedFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
    SupportedFeatures.pNext = &SupportedVulkan12Features;

    vkGetPhysicalDeviceFeatures2(PhysicalDevice, &SupportedFeatures);
    bSupportsImagelessFramebuffer = (SupportedVulkan12Features.imagelessFramebuffer == VK_TRUE);

    if (bSupportsImagelessFramebuffer)
    {
        std::cout << "✓ Imageless Framebuffer 支持已启用" << std::endl;
    }
    else
    {
        std::cout << "⚠ Imageless Framebuffer 不支持" << std::endl;
    }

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
    AllocatorInfo.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT; // Buffer Device Address (BDA)

    if (vmaCreateAllocator(&AllocatorInfo, &Allocator) != VK_SUCCESS)
    {
        throw std::runtime_error("failed to create VMA allocator!");
    }

    std::cout << "VMA Initialized Successfully." << std::endl;
}

void FVulkanDevice::TestVMA() const
{
    // 1. 定义 Buffer 信息 (创建一个 1KB 的顶点缓冲区)
    VkBufferCreateInfo bufferInfo {};
    ZeroVulkanStruct(bufferInfo, VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    bufferInfo.size = 1024; // 1KB
    bufferInfo.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

    VmaAllocationCreateInfo allocInfo = {};
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO; // VMA 3.0+ 推荐的用法
    // 如果希望这块内存可以被 CPU 写入 (比如 Staging Buffer)，加上：
    // allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;

    VkBuffer testBuffer;
    VmaAllocation testAlloc;

    check(Allocator != VK_NULL_HANDLE);
    VkResult result = vmaCreateBuffer(Allocator, &bufferInfo, &allocInfo, &testBuffer, &testAlloc, nullptr);

    if (result == VK_SUCCESS)
    {
        std::cout << "[VMA Test] Buffer created successfully via VMA!" << std::endl;
        vmaDestroyBuffer(Allocator, testBuffer, testAlloc);
    }
    else
    {
        throw std::runtime_error("[VMA Test] Failed to create buffer!");
    }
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
        throw std::runtime_error("Failed to create shader module!");
    }
    return ShaderModule;
}

void FVulkanDevice::CreatePipelineLayout()
{
    // Define push constant range for time
    VkPushConstantRange PushConstantRange{};
    PushConstantRange.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    PushConstantRange.offset = 0;
    PushConstantRange.size = sizeof(float); // Just time value

    VkPipelineLayoutCreateInfo PipelineLayoutInfo{};
    ZeroVulkanStruct(PipelineLayoutInfo, VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    PipelineLayoutInfo.setLayoutCount = 0;
    PipelineLayoutInfo.pSetLayouts = nullptr;
    PipelineLayoutInfo.pushConstantRangeCount = 1;
    PipelineLayoutInfo.pPushConstantRanges = &PushConstantRange;

    if (vkCreatePipelineLayout(LogicalDevice, &PipelineLayoutInfo, nullptr, &PipelineLayout) != VK_SUCCESS) {
        throw std::runtime_error("failed to create pipeline layout!");
    }
}

void FVulkanDevice::CreateGraphicsPipeline()
{
    VkPipelineShaderStageCreateInfo VertexShaderStageInfo{};
    ZeroVulkanStruct(VertexShaderStageInfo, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    VertexShaderStageInfo.stage = VK_SHADER_STAGE_VERTEX_BIT;
    VkShaderModule vertexShaderModule = CreateShaderModule(Utils::ReadSPV("Triangle.vert.spv"));
    VertexShaderStageInfo.module = vertexShaderModule;
    VertexShaderStageInfo.pName = "VSMain";

    VkPipelineShaderStageCreateInfo FragmentShaderStageInfo{};
    ZeroVulkanStruct(FragmentShaderStageInfo, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    FragmentShaderStageInfo.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkShaderModule fragmentShaderModule = CreateShaderModule(Utils::ReadSPV("Triangle.frag.spv"));
    FragmentShaderStageInfo.module = fragmentShaderModule;
    FragmentShaderStageInfo.pName = "PSMain";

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
    Rasterizer.cullMode = VK_CULL_MODE_BACK_BIT;
    Rasterizer.frontFace = VK_FRONT_FACE_CLOCKWISE;
    Rasterizer.depthBiasEnable = VK_FALSE;

    VkPipelineMultisampleStateCreateInfo Multisampling{};
    ZeroVulkanStruct(Multisampling, VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    Multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    Multisampling.sampleShadingEnable = VK_FALSE;

    VkPipelineDepthStencilStateCreateInfo DepthStencil{};
    ZeroVulkanStruct(DepthStencil, VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
    DepthStencil.depthTestEnable = VK_TRUE;
    DepthStencil.depthWriteEnable = VK_TRUE;
    DepthStencil.depthCompareOp = VK_COMPARE_OP_LESS;
    DepthStencil.depthBoundsTestEnable = VK_FALSE;
    DepthStencil.stencilTestEnable = VK_FALSE;

    VkPipelineColorBlendStateCreateInfo ColorBlending{};
    ZeroVulkanStruct(ColorBlending, VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    ColorBlending.logicOpEnable = VK_FALSE;
    ColorBlending.attachmentCount = 1;
    
    VkPipelineColorBlendAttachmentState colorBlendAttachment{};
    colorBlendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    colorBlendAttachment.blendEnable = VK_FALSE;
    ColorBlending.pAttachments = &colorBlendAttachment;

    VkPipelineDynamicStateCreateInfo DynamicState{};
    ZeroVulkanStruct(DynamicState, VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    std::vector<VkDynamicState> dynamicStates = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR
    };
    DynamicState.dynamicStateCount = static_cast<uint32_t>(dynamicStates.size());
    DynamicState.pDynamicStates = dynamicStates.data();
    VkPipelineShaderStageCreateInfo shaderStages[] = { VertexShaderStageInfo, FragmentShaderStageInfo };

    VkFormat colorAttachmentFormat = Swapchain->GetVkFormat();
    VkFormat depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;
    VkPipelineRenderingCreateInfo pipelineRenderingInfo{};
    ZeroVulkanStruct(pipelineRenderingInfo, VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
    pipelineRenderingInfo.colorAttachmentCount = 1;
    pipelineRenderingInfo.pColorAttachmentFormats = &colorAttachmentFormat;
    pipelineRenderingInfo.depthAttachmentFormat = depthAttachmentFormat;

    VkGraphicsPipelineCreateInfo pipelineInfo{};
    ZeroVulkanStruct(pipelineInfo, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = shaderStages;
    pipelineInfo.pVertexInputState = &VertexInputInfo;
    pipelineInfo.pInputAssemblyState = &InputAssembly;
    pipelineInfo.pViewportState = &ViewportState;
    pipelineInfo.pRasterizationState = &Rasterizer;
    pipelineInfo.pMultisampleState = &Multisampling;
    pipelineInfo.pDepthStencilState = &DepthStencil;
    pipelineInfo.pColorBlendState = &ColorBlending;
    pipelineInfo.pDynamicState = &DynamicState;
    pipelineInfo.layout = PipelineLayout;
    pipelineInfo.basePipelineHandle = VK_NULL_HANDLE;
    pipelineInfo.basePipelineIndex = -1;
    pipelineInfo.pNext = &pipelineRenderingInfo;
    
    if (vkCreateGraphicsPipelines(LogicalDevice, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &GraphicsPipeline) != VK_SUCCESS)
    {
        throw std::runtime_error("failed to create graphics pipeline!");
    }

    // Wrap in FVulkanPipeline
    TrianglePipeline = std::make_unique<FVulkanPipeline>(GraphicsPipeline, PipelineLayout, LogicalDevice);

    vkDestroyShaderModule(LogicalDevice, vertexShaderModule, nullptr);
    vkDestroyShaderModule(LogicalDevice, fragmentShaderModule, nullptr);
}

void FVulkanDevice::CreateCommandPool()
{
    VkCommandPoolCreateInfo PoolInfo{};
    ZeroVulkanStruct(PoolInfo, VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    PoolInfo.queueFamilyIndex = QueueIndices.GraphicsFamily.value();
    PoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    if (vkCreateCommandPool(LogicalDevice, &PoolInfo, nullptr, &CommandPool) != VK_SUCCESS)
    {
        throw std::runtime_error("failed to create command pool!");
    }
}

void FVulkanDevice::CreateCommandBuffers()
{
    CommandBuffers.resize(Swapchain->GetImages().size());
    VkCommandBufferAllocateInfo AllocInfo{};
    ZeroVulkanStruct(AllocInfo, VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    AllocInfo.commandPool = CommandPool;
    AllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    AllocInfo.commandBufferCount = static_cast<uint32_t>(CommandBuffers.size());
    if (vkAllocateCommandBuffers(LogicalDevice, &AllocInfo, CommandBuffers.data()) != VK_SUCCESS)
    {
        throw std::runtime_error("failed to allocate command buffers!");
    }
}

void FVulkanDevice::CreateSyncObjects()
{
    ImageAvailableSemaphores.clear();
    ImageAvailableSemaphores.resize(MAX_FRAMES_IN_FLIGHT);

    for (size_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        VkSemaphoreCreateInfo SemaphoreInfo{};
        ZeroVulkanStruct(SemaphoreInfo, VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
        if (vkCreateSemaphore(LogicalDevice, &SemaphoreInfo, nullptr, &ImageAvailableSemaphores[i]) != VK_SUCCESS)
        {
            throw std::runtime_error("failed to create synchronization objects for a frame!");
        }
    }

    size_t ImageCount = Swapchain->GetImages().size();
    PresentSemaphores.resize(ImageCount);

    VkSemaphoreCreateInfo PresentSemaphoreInfo{};
    ZeroVulkanStruct(PresentSemaphoreInfo, VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);

    for (size_t i = 0; i < ImageCount; i++) {
        if (vkCreateSemaphore(LogicalDevice, &PresentSemaphoreInfo, nullptr, &PresentSemaphores[i]) != VK_SUCCESS) {
            throw std::runtime_error("failed to create present semaphore!");
        }
    }

    VkSemaphoreTypeCreateInfo TimelineCreateInfo{};
    ZeroVulkanStruct(TimelineCreateInfo, VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO);
    TimelineCreateInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    TimelineCreateInfo.initialValue = 0;

    VkSemaphoreCreateInfo SemaphoreInfo{};
    ZeroVulkanStruct(SemaphoreInfo, VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
    SemaphoreInfo.pNext = &TimelineCreateInfo;
    if (vkCreateSemaphore(LogicalDevice, &SemaphoreInfo, nullptr, &GraphicsTimelineSemaphore) != VK_SUCCESS)
    {
        throw std::runtime_error("failed to create timeline semaphore!");
    }
}

//bool FVulkanDevice::RenderFrame()
//{
//    uint64_t WaitValue = 0;
//    if (CurrentCpuFrame >= MAX_FRAMES_IN_FLIGHT) {
//        WaitValue = CurrentCpuFrame + 1 - MAX_FRAMES_IN_FLIGHT; // 当前帧数减去最大帧数，得到需要等待的值
//
//        VkSemaphoreWaitInfo WaitInfo{};
//        ZeroVulkanStruct(WaitInfo, VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO);
//        WaitInfo.semaphoreCount = 1;
//        WaitInfo.pSemaphores = &GraphicsTimelineSemaphore;
//        WaitInfo.pValues = &WaitValue;
//
//        vkWaitSemaphores(LogicalDevice, &WaitInfo, UINT64_MAX);
//    }
//
//    uint32_t FrameIndex = CurrentCpuFrame % MAX_FRAMES_IN_FLIGHT;
//    uint32_t ImageIndex;
//    
//    VkResult result = vkAcquireNextImageKHR(LogicalDevice, Swapchain->GetHandle(), UINT64_MAX,
//        ImageAvailableSemaphores[FrameIndex], VK_NULL_HANDLE, &ImageIndex);
//
//    if (result == VK_ERROR_OUT_OF_DATE_KHR)
//    {
//        return false;
//    }
//    else if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
//    {
//        throw std::runtime_error("failed to acquire swap chain image!");
//        return false;
//    }
//
//    vkResetCommandBuffer(CommandBuffers[ImageIndex], 0);
//    RecordCommandBuffers(CommandBuffers[ImageIndex], ImageIndex);
//
//    if (CommandBuffers[ImageIndex] == VK_NULL_HANDLE) {
//        throw std::runtime_error("Command Buffer is NULL! Check CreateCommandBuffers.");
//    }
//
//    CurrentCpuFrame++;
//
//    VkSemaphoreSubmitInfo WaitBinary{};
//    ZeroVulkanStruct(WaitBinary, VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
//    WaitBinary.semaphore = ImageAvailableSemaphores[FrameIndex];
//    WaitBinary.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
//
//    VkSemaphoreSubmitInfo SignalInfos[2];
//    ZeroVulkanStruct(SignalInfos[0], VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
//    SignalInfos[0].semaphore = GraphicsTimelineSemaphore;
//    SignalInfos[0].value = CurrentCpuFrame;
//    SignalInfos[0].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
//
//    ZeroVulkanStruct(SignalInfos[1], VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
//    SignalInfos[1].semaphore = PresentSemaphores[ImageIndex]; // 当前图片的信号量
//    SignalInfos[1].value = 0;
//    SignalInfos[1].stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
//
//    VkCommandBufferSubmitInfo CommandBufferInfo{};
//    ZeroVulkanStruct(CommandBufferInfo, VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);
//    CommandBufferInfo.commandBuffer = CommandBuffers[ImageIndex];
//    
//    VkSubmitInfo2 SubmitInfo{};
//    ZeroVulkanStruct(SubmitInfo, VK_STRUCTURE_TYPE_SUBMIT_INFO_2);
//    SubmitInfo.waitSemaphoreInfoCount = 1;
//    SubmitInfo.pWaitSemaphoreInfos = &WaitBinary;
//    SubmitInfo.commandBufferInfoCount = 1;
//    SubmitInfo.pCommandBufferInfos = &CommandBufferInfo;
//    SubmitInfo.signalSemaphoreInfoCount = 2;
//    SubmitInfo.pSignalSemaphoreInfos = SignalInfos;
//
//    if (vkQueueSubmit2(GraphicsQueue, 1, &SubmitInfo, VK_NULL_HANDLE) != VK_SUCCESS)
//    {
//        throw std::runtime_error("failed to submit draw command buffer!");
//    }
//    
//    VkPresentInfoKHR PresentInfo{};
//    ZeroVulkanStruct(PresentInfo, VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
//    PresentInfo.waitSemaphoreCount = 1;
//    PresentInfo.pWaitSemaphores = &PresentSemaphores[ImageIndex];
//    
//    VkSwapchainKHR Swapchains[] = { Swapchain->GetHandle() };
//    PresentInfo.swapchainCount = 1;
//    PresentInfo.pSwapchains = Swapchains;
//    PresentInfo.pImageIndices = &ImageIndex;
//
//    result = vkQueuePresentKHR(PresentQueue, &PresentInfo);
//
//    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR)
//    {
//        return false;
//    }
//    else if (result != VK_SUCCESS)
//    {
//        throw std::runtime_error("failed to present swap chain image!");
//        return false;
//    }
//
//    return true;
//}

FRHICommandList* FVulkanDevice::BeginFrame()
{
    if (CurrentCpuFrame >= MAX_FRAMES_IN_FLIGHT) {
        uint64_t WaitValue = CurrentCpuFrame - MAX_FRAMES_IN_FLIGHT + 1;
        VkSemaphoreWaitInfo WaitInfo{};
        ZeroVulkanStruct(WaitInfo, VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO);
        WaitInfo.semaphoreCount = 1;
        WaitInfo.pSemaphores = &GraphicsTimelineSemaphore;
        WaitInfo.pValues = &WaitValue;
        vkWaitSemaphores(LogicalDevice, &WaitInfo, UINT64_MAX);
    }

    uint32_t FrameIndex = CurrentCpuFrame % MAX_FRAMES_IN_FLIGHT;
    VkResult result = vkAcquireNextImageKHR(LogicalDevice, Swapchain->GetHandle(), UINT64_MAX,
        ImageAvailableSemaphores[FrameIndex], VK_NULL_HANDLE, &CurrentImageIndex);

    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        Resize(WINDOW_DEFAULT_WIDTH, WINDOW_DEFAULT_HEIGHT);
        return nullptr;
    }
    else if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        throw std::runtime_error("failed to acquire swap chain image!");
    }

    VkCommandBuffer CurrentCmdBuffer = CommandBuffers[CurrentImageIndex];
    vkResetCommandBuffer(CurrentCmdBuffer, 0);

    CurrentFrameCmdList->SetHandle(CurrentCmdBuffer);
    CurrentFrameCmdList->Begin();

    // TODO:wdx 改为APP执行
    CurrentFrameCmdList->ImageBarrier(
        Swapchain->GetImages()[CurrentImageIndex],
        VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
    );

    return CurrentFrameCmdList.get();
}

void FVulkanDevice::EndFrame()
{
    // Transition swapchain image to present layout
    CurrentFrameCmdList->ImageBarrier(
        Swapchain->GetImages()[CurrentImageIndex],
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
    );

    CurrentFrameCmdList->End();

    // Submit command buffer
    uint32_t FrameIndex = CurrentCpuFrame % MAX_FRAMES_IN_FLIGHT;
    CurrentCpuFrame++;

    VkSemaphoreSubmitInfo WaitBinary{};
    ZeroVulkanStruct(WaitBinary, VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
    WaitBinary.semaphore = ImageAvailableSemaphores[FrameIndex];
    WaitBinary.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

    VkSemaphoreSubmitInfo SignalInfos[2];
    ZeroVulkanStruct(SignalInfos[0], VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
    SignalInfos[0].semaphore = GraphicsTimelineSemaphore;
    SignalInfos[0].value = CurrentCpuFrame;
    SignalInfos[0].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

    ZeroVulkanStruct(SignalInfos[1], VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO);
    SignalInfos[1].semaphore = PresentSemaphores[CurrentImageIndex];
    SignalInfos[1].value = 0;
    SignalInfos[1].stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

    VkCommandBufferSubmitInfo CommandBufferInfo{};
    ZeroVulkanStruct(CommandBufferInfo, VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO);
    CommandBufferInfo.commandBuffer = CommandBuffers[CurrentImageIndex];

    VkSubmitInfo2 SubmitInfo{};
    ZeroVulkanStruct(SubmitInfo, VK_STRUCTURE_TYPE_SUBMIT_INFO_2);
    SubmitInfo.waitSemaphoreInfoCount = 1;
    SubmitInfo.pWaitSemaphoreInfos = &WaitBinary;
    SubmitInfo.commandBufferInfoCount = 1;
    SubmitInfo.pCommandBufferInfos = &CommandBufferInfo;
    SubmitInfo.signalSemaphoreInfoCount = 2;
    SubmitInfo.pSignalSemaphoreInfos = SignalInfos;

    GraphicsQueue->Submit(SubmitInfo, VK_NULL_HANDLE);

    // Present
    VkPresentInfoKHR PresentInfo{};
    ZeroVulkanStruct(PresentInfo, VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
    PresentInfo.waitSemaphoreCount = 1;
    PresentInfo.pWaitSemaphores = &PresentSemaphores[CurrentImageIndex];

    VkSwapchainKHR Swapchains[] = { Swapchain->GetHandle() };
    PresentInfo.swapchainCount = 1;
    PresentInfo.pSwapchains = Swapchains;
    PresentInfo.pImageIndices = &CurrentImageIndex;

    VkResult result = PresentQueue->Present(PresentInfo);

    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR)
    {
        Resize(WINDOW_DEFAULT_WIDTH, WINDOW_DEFAULT_HEIGHT);
    }
    else if (result != VK_SUCCESS)
    {
        throw std::runtime_error("failed to present swap chain image!");
    }
}

void FVulkanDevice::WaitUntilIdle()
{
    vkDeviceWaitIdle(LogicalDevice);
}

uint32_t FVulkanDevice::GetCurrentImageIndex() const
{
    return CurrentImageIndex;
}

FSelectionResult FVulkanDevice::Select(VkInstance InInstance, VkSurfaceKHR InSurface)
{
    uint32_t DeviceCount = 0;
    vkEnumeratePhysicalDevices(InInstance, &DeviceCount, nullptr);

    if (DeviceCount == 0)
    {
        throw std::runtime_error("failed to find GPUs with Vulkan support!");
    }

    std::vector<VkPhysicalDevice> Devices(DeviceCount);
    vkEnumeratePhysicalDevices(InInstance, &DeviceCount, Devices.data());

    // 使用 map 自动排序
    std::multimap<int, VkPhysicalDevice> Candidates;

    for (const auto& Device : Devices)
    {
        int Score = RateDeviceSuitability(Device, InSurface);
        Candidates.insert(std::make_pair(Score, Device));
    }

    // 检查最佳结果
    if (Candidates.rbegin()->first > 0)
    {
        VkPhysicalDevice BestDevice = Candidates.rbegin()->second;

        FSelectionResult Result;
        Result.PhysicalDevice = BestDevice;
        Result.Score = Candidates.rbegin()->first;
        // 缓存 Indices，避免重复计算
        Result.Indices = FindQueueFamilies(BestDevice, InSurface);

        return Result;
    }

    throw std::runtime_error("failed to find a suitable GPU!");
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

    // 查找图形和呈现队列族
    for (int i = 0; i < QueueFamilies.size(); i++)
    {
        const auto& QueueFamily = QueueFamilies[i];

        if (QueueFamily.queueFlags & VK_QUEUE_GRAPHICS_BIT)
        {
            Indices.GraphicsFamily = i;
        }

        VkBool32 bPresentSupport = false;
        vkGetPhysicalDeviceSurfaceSupportKHR(InDevice, i, InSurface, &bPresentSupport);
        if (bPresentSupport)
        {
            Indices.PresentFamily = i;
        }
    }

    // 计算专用
    for (int i = 0; i < QueueFamilies.size(); i++)
    {
        const auto& QueueFamily = QueueFamilies[i];
        if ((QueueFamily.queueFlags & VK_QUEUE_COMPUTE_BIT) &&
            !(QueueFamily.queueFlags & VK_QUEUE_GRAPHICS_BIT))
        {
            Indices.ComputeFamily = i;
            break;
        }
    }

    // 回退通用
    if (!Indices.ComputeFamily.has_value())
    {
        for (int i = 0; i < QueueFamilies.size(); i++)
        {
            const auto& QueueFamily = QueueFamilies[i];
            if (QueueFamily.queueFlags & VK_QUEUE_COMPUTE_BIT)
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
    uint32_t ExtensionCount;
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
    // 1. 属性 (名字、类型、版本)
    VkPhysicalDeviceProperties DeviceProperties;
    vkGetPhysicalDeviceProperties(InDevice, &DeviceProperties);

    // 2. 特性 (几何着色器、细分曲面等)
    VkPhysicalDeviceFeatures DeviceFeatures;
    vkGetPhysicalDeviceFeatures(InDevice, &DeviceFeatures);

    int Score = 0;
    // A. 完整的队列族
    FQueueFamilyIndices Indices = FindQueueFamilies(InDevice, InSurface);
    if (!Indices.IsComplete()) return 0;

    // B. 所需的扩展 (Swapchain)
    if (!CheckDeviceExtensionSupport(InDevice)) return 0;

    // A. 各向异性过滤
    if (!DeviceFeatures.samplerAnisotropy) return 0;

    // B. 几何着色器
    if (!DeviceFeatures.geometryShader) return 0;

    // 1. 独显 (Discrete GPU) 
    if (DeviceProperties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
    {
        Score += 1000;
    }

    // 2. 最大纹理尺寸
    Score += DeviceProperties.limits.maxImageDimension2D;

    std::cout << "Detected GPU: " << DeviceProperties.deviceName
        << " | Score: " << Score << std::endl;

    return Score;
}

// 实现 CreateBuffer - 支持 Staging Buffer 传输
std::unique_ptr<FRHIBuffer> FVulkanDevice::CreateBuffer(const FRHIBufferDesc& Desc, const void* InitialData)
{
    // 转换 RHI 枚举到 Vulkan 枚举
    VkBufferUsageFlags VkUsage = 0;
    if (Desc.Usage & ERHIBufferUsage::VertexBuffer)
        VkUsage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (Desc.Usage & ERHIBufferUsage::IndexBuffer)
        VkUsage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    if (Desc.Usage & ERHIBufferUsage::UniformBuffer)
        VkUsage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (Desc.Usage & ERHIBufferUsage::TransferSrc)
        VkUsage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (Desc.Usage & ERHIBufferUsage::TransferDst)
        VkUsage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;

    // 如果有初始数据且目标是 GPU Only，需要使用 Staging Buffer
    if (InitialData && Desc.MemoryUsage == ERHIMemoryUsage::GPUOnly)
    {
        // 1. 创建 Staging Buffer (CPU 可写)
        VkBufferCreateInfo StagingBufferInfo{};
        ZeroVulkanStruct(StagingBufferInfo, VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        StagingBufferInfo.size = Desc.Size;
        StagingBufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;

        VmaAllocationCreateInfo StagingAllocInfo{};
        StagingAllocInfo.usage = VMA_MEMORY_USAGE_AUTO;
        StagingAllocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                 VMA_ALLOCATION_CREATE_MAPPED_BIT;

        VkBuffer StagingBuffer;
        VmaAllocation StagingAllocation;
        VmaAllocationInfo StagingAllocInfoResult;

        VkResult Result = vmaCreateBuffer(Allocator, &StagingBufferInfo, &StagingAllocInfo,
                                          &StagingBuffer, &StagingAllocation, &StagingAllocInfoResult);
        if (Result != VK_SUCCESS)
        {
            throw std::runtime_error("创建 Staging Buffer 失败！");
        }

        // 2. 拷贝数据到 Staging Buffer
        memcpy(StagingAllocInfoResult.pMappedData, InitialData, Desc.Size);

        // 3. 创建目标 GPU Buffer
        VkBufferCreateInfo BufferInfo{};
        ZeroVulkanStruct(BufferInfo, VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        BufferInfo.size = Desc.Size;
        BufferInfo.usage = VkUsage | VK_BUFFER_USAGE_TRANSFER_DST_BIT;  // 确保可以作为传输目标

        VmaAllocationCreateInfo AllocInfo{};
        AllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;  // GPU Local Memory

        VkBuffer Buffer;
        VmaAllocation Allocation;

        Result = vmaCreateBuffer(Allocator, &BufferInfo, &AllocInfo, &Buffer, &Allocation, nullptr);
        if (Result != VK_SUCCESS)
        {
            vmaDestroyBuffer(Allocator, StagingBuffer, StagingAllocation);
            throw std::runtime_error("创建 GPU Buffer 失败！");
        }

        // 4. 执行 GPU 拷贝 (Staging -> GPU)
        VkCommandBufferAllocateInfo CmdAllocInfo{};
        ZeroVulkanStruct(CmdAllocInfo, VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        CmdAllocInfo.commandPool = CommandPool;
        CmdAllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        CmdAllocInfo.commandBufferCount = 1;

        VkCommandBuffer CmdBuffer;
        vkAllocateCommandBuffers(LogicalDevice, &CmdAllocInfo, &CmdBuffer);

        VkCommandBufferBeginInfo BeginInfo{};
        ZeroVulkanStruct(BeginInfo, VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        BeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

        vkBeginCommandBuffer(CmdBuffer, &BeginInfo);

        VkBufferCopy CopyRegion{};
        CopyRegion.srcOffset = 0;
        CopyRegion.dstOffset = 0;
        CopyRegion.size = Desc.Size;
        vkCmdCopyBuffer(CmdBuffer, StagingBuffer, Buffer, 1, &CopyRegion);

        vkEndCommandBuffer(CmdBuffer);

        // 5. 提交并等待完成
        VkSubmitInfo SubmitInfo{};
        ZeroVulkanStruct(SubmitInfo, VK_STRUCTURE_TYPE_SUBMIT_INFO);
        SubmitInfo.commandBufferCount = 1;
        SubmitInfo.pCommandBuffers = &CmdBuffer;

        VkQueue GraphicsQueueHandle;
        vkGetDeviceQueue(LogicalDevice, QueueIndices.GraphicsFamily.value(), 0, &GraphicsQueueHandle);
        vkQueueSubmit(GraphicsQueueHandle, 1, &SubmitInfo, VK_NULL_HANDLE);
        vkQueueWaitIdle(GraphicsQueueHandle);

        // 6. 清理
        vkFreeCommandBuffers(LogicalDevice, CommandPool, 1, &CmdBuffer);
        vmaDestroyBuffer(Allocator, StagingBuffer, StagingAllocation);

        std::cout << "✓ Staging Buffer 传输完成: " << Desc.Size << " 字节 (CPU -> GPU)" << std::endl;

        return std::make_unique<FVulkanBuffer>(Buffer, Allocation, Allocator, Desc);
    }
    else
    {
        // 直接创建 Buffer (不使用 Staging)
        VkBufferCreateInfo BufferInfo{};
        ZeroVulkanStruct(BufferInfo, VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        BufferInfo.size = Desc.Size;
        BufferInfo.usage = VkUsage;

        VmaAllocationCreateInfo AllocInfo{};
        if (Desc.MemoryUsage == ERHIMemoryUsage::CPUToGPU)
        {
            AllocInfo.usage = VMA_MEMORY_USAGE_AUTO;
            AllocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                              VMA_ALLOCATION_CREATE_MAPPED_BIT;
        }
        else if (Desc.MemoryUsage == ERHIMemoryUsage::GPUToCPU)
        {
            AllocInfo.usage = VMA_MEMORY_USAGE_AUTO;
            AllocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT |
                              VMA_ALLOCATION_CREATE_MAPPED_BIT;
        }
        else
        {
            AllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        }

        VkBuffer Buffer;
        VmaAllocation Allocation;
        VmaAllocationInfo AllocInfoResult;

        VkResult Result = vmaCreateBuffer(Allocator, &BufferInfo, &AllocInfo, &Buffer, &Allocation, &AllocInfoResult);
        if (Result != VK_SUCCESS)
        {
            throw std::runtime_error("创建 Buffer 失败！");
        }

        // 如果有初始数据且是 CPU 可访问的内存，直接拷贝
        if (InitialData && AllocInfoResult.pMappedData)
        {
            memcpy(AllocInfoResult.pMappedData, InitialData, Desc.Size);
        }

        return std::make_unique<FVulkanBuffer>(Buffer, Allocation, Allocator, Desc);
    }
}

// 实现 CreateTexture - 支持 Transient Attachment
std::unique_ptr<FRHITexture> FVulkanDevice::CreateTexture(const FRHITextureDesc& Desc)
{
    // 转换 RHI 格式到 Vulkan 格式
    VkFormat VkFmt = VK_FORMAT_UNDEFINED;
    switch (Desc.Format)
    {
    case FRHIFormat::R8G8B8A8_UNORM:
        VkFmt = VK_FORMAT_R8G8B8A8_UNORM;
        break;
    case FRHIFormat::B8G8R8A8_UNORM:
        VkFmt = VK_FORMAT_B8G8R8A8_UNORM;
        break;
    default:
        throw std::runtime_error("不支持的纹理格式！");
    }

    // 转换 RHI 使用标志到 Vulkan 使用标志
    VkImageUsageFlags VkUsage = 0;
    if (Desc.Usage & ERHITextureUsage::RenderTarget)
        VkUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (Desc.Usage & ERHITextureUsage::DepthStencil)
        VkUsage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (Desc.Usage & ERHITextureUsage::ShaderResource)
        VkUsage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (Desc.Usage & ERHITextureUsage::TransientAttachment)
        VkUsage |= VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;

    // 创建 VkImage
    VkImageCreateInfo ImageInfo{};
    ZeroVulkanStruct(ImageInfo, VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    ImageInfo.imageType = VK_IMAGE_TYPE_2D;
    ImageInfo.format = VkFmt;
    ImageInfo.extent.width = Desc.Width;
    ImageInfo.extent.height = Desc.Height;
    ImageInfo.extent.depth = 1;
    ImageInfo.mipLevels = Desc.MipLevels;
    ImageInfo.arrayLayers = 1;
    ImageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    ImageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    ImageInfo.usage = VkUsage;
    ImageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ImageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    // VMA 分配信息
    VmaAllocationCreateInfo AllocInfo{};
    if (Desc.bTransient || (Desc.Usage & ERHITextureUsage::TransientAttachment))
    {
        // Transient Attachment: 仅在 GPU 片上内存存在，不分配实际显存
        AllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        AllocInfo.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
        AllocInfo.priority = 1.0f;  // 高优先级

        // 尝试使用 LAZILY_ALLOCATED 内存（移动端 TBDR 架构的关键优化）
        AllocInfo.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        AllocInfo.preferredFlags = VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT;

        std::cout << "创建 Transient Attachment: " << Desc.Width << "x" << Desc.Height
                  << " (仅片上内存)" << std::endl;
    }
    else
    {
        // 普通纹理：分配 GPU 显存
        AllocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    }

    VkImage Image;
    VmaAllocation Allocation;
    VmaAllocationInfo AllocationInfo;

    VkResult Result = vmaCreateImage(Allocator, &ImageInfo, &AllocInfo, &Image, &Allocation, &AllocationInfo);
    if (Result != VK_SUCCESS)
    {
        throw std::runtime_error("创建纹理失败！");
    }

    // 检查是否真的使用了 LAZILY_ALLOCATED 内存
    if (Desc.bTransient && (AllocationInfo.memoryType != UINT32_MAX))
    {
        VkPhysicalDeviceMemoryProperties MemProps;
        vkGetPhysicalDeviceMemoryProperties(PhysicalDevice, &MemProps);

        VkMemoryPropertyFlags MemFlags = MemProps.memoryTypes[AllocationInfo.memoryType].propertyFlags;
        if (MemFlags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)
        {
            std::cout << "  ✓ 使用 LAZILY_ALLOCATED 内存 (移动端优化)" << std::endl;
        }
        else
        {
            std::cout << "  ⚠ 未使用 LAZILY_ALLOCATED 内存 (桌面端 GPU)" << std::endl;
        }
    }

    return std::make_unique<FVulkanTexture>(Image, Allocation, Allocator, Desc);
}
