#include "RHI/Vulkan/VulkanGplCache.h"
#include "Core/Utils.h"
#include "RHI/Vulkan/VulkanBindlessManager.h"
#include "RHI/Vulkan/VulkanDevice.h"
#include <bit>
#include <chrono>
#include <functional>
#include <stdexcept>

namespace
{
    inline void HashCombine(size_t& InOutSeed, size_t InValue) noexcept
    {
        InOutSeed ^= InValue + 0x9e3779b97f4a7c15ULL + (InOutSeed << 6U) + (InOutSeed >> 2U);
    }

    VkCompareOp ToVkCompareOpGpl(ERHICompareOp InOp)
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

    VkCullModeFlags ToVkCullModeGpl(ERHICullMode InMode)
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

    VkFrontFace ToVkFrontFaceGpl(ERHIFrontFace InFace)
    {
        switch (InFace)
        {
        case ERHIFrontFace::CounterClockwise: return VK_FRONT_FACE_COUNTER_CLOCKWISE;
        case ERHIFrontFace::Clockwise:        return VK_FRONT_FACE_CLOCKWISE;
        default:                              return VK_FRONT_FACE_CLOCKWISE;
        }
    }
}

size_t FVulkanGplCache::FVertexInputKeyHash::operator()(const FVertexInputKey& InKey) const noexcept
{
    return std::hash<bool>{}(InKey.bDescriptorBuffer);
}

size_t FVulkanGplCache::FPreRasterKeyHash::operator()(const FPreRasterKey& InKey) const noexcept
{
    size_t Seed = std::hash<std::string>{}(InKey.VertexShaderPath);
    HashCombine(Seed, std::hash<std::string>{}(InKey.VertexEntryPoint));
    HashCombine(Seed, std::hash<uint8_t>{}(static_cast<uint8_t>(InKey.CullMode)));
    HashCombine(Seed, std::hash<uint8_t>{}(static_cast<uint8_t>(InKey.FrontFace)));
    HashCombine(Seed, std::hash<bool>{}(InKey.bDepthBiasEnable));
    HashCombine(Seed, std::hash<uint32_t>{}(InKey.DepthBiasConstantBits));
    HashCombine(Seed, std::hash<uint32_t>{}(InKey.DepthBiasSlopeBits));
    HashCombine(Seed, std::hash<bool>{}(InKey.bDescriptorBuffer));
    return Seed;
}

size_t FVulkanGplCache::FFragmentShaderKeyHash::operator()(const FFragmentShaderKey& InKey) const noexcept
{
    size_t Seed = std::hash<std::string>{}(InKey.FragmentShaderPath);
    HashCombine(Seed, std::hash<std::string>{}(InKey.FragmentEntryPoint));
    HashCombine(Seed, std::hash<bool>{}(InKey.bDepthTest));
    HashCombine(Seed, std::hash<bool>{}(InKey.bDepthWrite));
    HashCombine(Seed, std::hash<uint8_t>{}(static_cast<uint8_t>(InKey.DepthCompareOp)));
    HashCombine(Seed, std::hash<bool>{}(InKey.bDescriptorBuffer));
    return Seed;
}

size_t FVulkanGplCache::FFragmentOutputKeyHash::operator()(const FFragmentOutputKey& InKey) const noexcept
{
    size_t Seed = std::hash<size_t>{}(InKey.ColorAttachmentFormats.size());
    for (ERHIFormat Fmt : InKey.ColorAttachmentFormats)
    {
        HashCombine(Seed, std::hash<uint8_t>{}(static_cast<uint8_t>(Fmt)));
    }
    HashCombine(Seed, std::hash<uint8_t>{}(static_cast<uint8_t>(InKey.DepthAttachmentFormat)));
    HashCombine(Seed, std::hash<bool>{}(InKey.bBlendEnable));
    HashCombine(Seed, std::hash<bool>{}(InKey.bDescriptorBuffer));
    return Seed;
}

FVulkanGplCache::FVulkanGplCache(FVulkanDevice& InDevice, FVulkanBindlessManager& InBindlessManager)
    : DeviceRef(InDevice)
    , BindlessManagerRef(InBindlessManager)
    , LogicalDevice(InDevice.GetLogicalDevice())
{
}

FVulkanGplCache::~FVulkanGplCache()
{
    Destroy();
}

void FVulkanGplCache::Destroy()
{
    if (LogicalDevice == VK_NULL_HANDLE)
    {
        return;
    }

    for (auto& [Key, Lib] : VertexInputLibs)
    {
        if (Lib != VK_NULL_HANDLE)
        {
            vkDestroyPipeline(LogicalDevice, Lib, nullptr);
        }
    }
    VertexInputLibs.clear();

    for (auto& [Key, Lib] : PreRasterLibs)
    {
        if (Lib != VK_NULL_HANDLE)
        {
            vkDestroyPipeline(LogicalDevice, Lib, nullptr);
        }
    }
    PreRasterLibs.clear();

    for (auto& [Key, Lib] : FragmentShaderLibs)
    {
        if (Lib != VK_NULL_HANDLE)
        {
            vkDestroyPipeline(LogicalDevice, Lib, nullptr);
        }
    }
    FragmentShaderLibs.clear();

    for (auto& [Key, Lib] : FragmentOutputLibs)
    {
        if (Lib != VK_NULL_HANDLE)
        {
            vkDestroyPipeline(LogicalDevice, Lib, nullptr);
        }
    }
    FragmentOutputLibs.clear();

    LogicalDevice = VK_NULL_HANDLE;
}

VkShaderModule FVulkanGplCache::CreateTempShaderModule(const std::string& InSpvPath) const
{
    const std::vector<char> Code = Utils::ReadSPV(InSpvPath);
    VkShaderModuleCreateInfo CreateInfo{};
    ZeroVulkanStruct(CreateInfo, VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    CreateInfo.codeSize = Code.size();
    CreateInfo.pCode = reinterpret_cast<const uint32_t*>(Code.data());

    VkShaderModule Module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(LogicalDevice, &CreateInfo, nullptr, &Module) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：GPL 子库创建 ShaderModule 失败: " + InSpvPath);
    }
    return Module;
}

VkPipeline FVulkanGplCache::GetOrCreateVertexInputLib(bool bInDescriptorBuffer, bool bInCountStats)
{
    FVertexInputKey Key{ bInDescriptorBuffer };
    auto It = VertexInputLibs.find(Key);
    if (It != VertexInputLibs.end())
    {
        if (bInCountStats)
        {
            ++CacheHitCount;
        }
        return It->second;
    }

    VkPipelineVertexInputStateCreateInfo VertexInputInfo{};
    ZeroVulkanStruct(VertexInputInfo, VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);

    VkPipelineInputAssemblyStateCreateInfo InputAssembly{};
    ZeroVulkanStruct(InputAssembly, VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    InputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    InputAssembly.primitiveRestartEnable = VK_FALSE;

    VkGraphicsPipelineLibraryCreateInfoEXT LibraryInfo{};
    ZeroVulkanStruct(LibraryInfo, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT);
    LibraryInfo.flags = VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT;

    VkGraphicsPipelineCreateInfo PipelineInfo{};
    ZeroVulkanStruct(PipelineInfo, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    PipelineInfo.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
    if (bInDescriptorBuffer)
    {
        PipelineInfo.flags |= VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
    }
    PipelineInfo.pNext = &LibraryInfo;
    PipelineInfo.pVertexInputState = &VertexInputInfo;
    PipelineInfo.pInputAssemblyState = &InputAssembly;
    PipelineInfo.layout = VK_NULL_HANDLE;

    VkPipeline LibHandle = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(LogicalDevice, VK_NULL_HANDLE, 1, &PipelineInfo, nullptr, &LibHandle) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 GPL Vertex Input Interface 子库失败！");
    }

    DeviceRef.SetVulkanObjectName(
        VK_OBJECT_TYPE_PIPELINE,
        reinterpret_cast<uint64_t>(LibHandle),
        "GplLib_VertexInput_BdaPull");
    VertexInputLibs.emplace(Key, LibHandle);
    return LibHandle;
}

VkPipeline FVulkanGplCache::GetOrCreatePreRasterLib(
    const FRHIGraphicsPipelineDesc& InDesc,
    bool bInDescriptorBuffer,
    bool bInCountStats)
{
    FPreRasterKey Key{};
    Key.VertexShaderPath = InDesc.VertexShaderPath;
    Key.VertexEntryPoint = InDesc.VertexEntryPoint;
    Key.CullMode = InDesc.CullMode;
    Key.FrontFace = InDesc.FrontFace;
    Key.bDepthBiasEnable = InDesc.bDepthBiasEnable;
    Key.DepthBiasConstantBits = InDesc.bDepthBiasEnable ? std::bit_cast<uint32_t>(InDesc.DepthBiasConstantFactor) : 0U;
    Key.DepthBiasSlopeBits = InDesc.bDepthBiasEnable ? std::bit_cast<uint32_t>(InDesc.DepthBiasSlopeFactor) : 0U;
    Key.bDescriptorBuffer = bInDescriptorBuffer;

    auto It = PreRasterLibs.find(Key);
    if (It != PreRasterLibs.end())
    {
        if (bInCountStats)
        {
            ++CacheHitCount;
        }
        return It->second;
    }

    VkShaderModule VertexModule = CreateTempShaderModule(InDesc.VertexShaderPath);

    VkPipelineShaderStageCreateInfo VertexStage{};
    ZeroVulkanStruct(VertexStage, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    VertexStage.stage = VK_SHADER_STAGE_VERTEX_BIT;
    VertexStage.module = VertexModule;
    VertexStage.pName = InDesc.VertexEntryPoint.c_str();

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
    Rasterizer.cullMode = ToVkCullModeGpl(InDesc.CullMode);
    Rasterizer.frontFace = ToVkFrontFaceGpl(InDesc.FrontFace);
    Rasterizer.depthBiasEnable = InDesc.bDepthBiasEnable ? VK_TRUE : VK_FALSE;
    Rasterizer.depthBiasConstantFactor = InDesc.DepthBiasConstantFactor;
    Rasterizer.depthBiasClamp = 0.0f;
    Rasterizer.depthBiasSlopeFactor = InDesc.DepthBiasSlopeFactor;

    const VkDynamicState DynamicStates[] =
    {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR
    };
    VkPipelineDynamicStateCreateInfo DynamicState{};
    ZeroVulkanStruct(DynamicState, VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    DynamicState.dynamicStateCount = 2;
    DynamicState.pDynamicStates = DynamicStates;

    VkPipelineRenderingCreateInfo RenderingInfo{};
    ZeroVulkanStruct(RenderingInfo, VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);

    VkGraphicsPipelineLibraryCreateInfoEXT LibraryInfo{};
    ZeroVulkanStruct(LibraryInfo, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT);
    LibraryInfo.flags = VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT;
    LibraryInfo.pNext = &RenderingInfo;

    VkGraphicsPipelineCreateInfo PipelineInfo{};
    ZeroVulkanStruct(PipelineInfo, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    PipelineInfo.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
    if (bInDescriptorBuffer)
    {
        PipelineInfo.flags |= VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
    }
    PipelineInfo.pNext = &LibraryInfo;
    PipelineInfo.stageCount = 1;
    PipelineInfo.pStages = &VertexStage;
    PipelineInfo.pViewportState = &ViewportState;
    PipelineInfo.pRasterizationState = &Rasterizer;
    PipelineInfo.pDynamicState = &DynamicState;
    PipelineInfo.layout = BindlessManagerRef.GetPipelineLayout();

    VkPipeline LibHandle = VK_NULL_HANDLE;
    const VkResult Result = vkCreateGraphicsPipelines(LogicalDevice, VK_NULL_HANDLE, 1, &PipelineInfo, nullptr, &LibHandle);
    vkDestroyShaderModule(LogicalDevice, VertexModule, nullptr);

    if (Result != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 GPL Pre-Rasterization Shaders 子库失败: " + InDesc.VertexShaderPath);
    }

    const std::string LibName = "GplLib_PreRaster_" + InDesc.VertexShaderPath;
    DeviceRef.SetVulkanObjectName(VK_OBJECT_TYPE_PIPELINE, reinterpret_cast<uint64_t>(LibHandle), LibName.c_str());
    PreRasterLibs.emplace(std::move(Key), LibHandle);
    return LibHandle;
}

VkPipeline FVulkanGplCache::GetOrCreateFragmentShaderLib(
    const FRHIGraphicsPipelineDesc& InDesc,
    bool bInDescriptorBuffer,
    bool bInCountStats)
{
    FFragmentShaderKey Key{};
    Key.FragmentShaderPath = InDesc.FragmentShaderPath;
    Key.FragmentEntryPoint = InDesc.FragmentShaderPath.empty() ? std::string() : InDesc.FragmentEntryPoint;
    Key.bDepthTest = InDesc.bDepthTest;
    Key.bDepthWrite = InDesc.bDepthWrite;
    Key.DepthCompareOp = InDesc.DepthCompareOp;
    Key.bDescriptorBuffer = bInDescriptorBuffer;

    auto It = FragmentShaderLibs.find(Key);
    if (It != FragmentShaderLibs.end())
    {
        if (bInCountStats)
        {
            ++CacheHitCount;
        }
        return It->second;
    }

    VkShaderModule FragmentModule = VK_NULL_HANDLE;
    VkPipelineShaderStageCreateInfo FragmentStage{};
    if (!InDesc.FragmentShaderPath.empty())
    {
        FragmentModule = CreateTempShaderModule(InDesc.FragmentShaderPath);
        ZeroVulkanStruct(FragmentStage, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
        FragmentStage.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        FragmentStage.module = FragmentModule;
        FragmentStage.pName = InDesc.FragmentEntryPoint.c_str();
    }

    VkPipelineMultisampleStateCreateInfo Multisampling{};
    ZeroVulkanStruct(Multisampling, VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    Multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    Multisampling.sampleShadingEnable = VK_FALSE;

    VkPipelineDepthStencilStateCreateInfo DepthStencil{};
    ZeroVulkanStruct(DepthStencil, VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
    DepthStencil.depthTestEnable = InDesc.bDepthTest ? VK_TRUE : VK_FALSE;
    DepthStencil.depthWriteEnable = InDesc.bDepthWrite ? VK_TRUE : VK_FALSE;
    DepthStencil.depthCompareOp = ToVkCompareOpGpl(InDesc.DepthCompareOp);
    DepthStencil.depthBoundsTestEnable = VK_FALSE;
    DepthStencil.stencilTestEnable = VK_FALSE;

    VkPipelineRenderingCreateInfo RenderingInfo{};
    ZeroVulkanStruct(RenderingInfo, VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);

    VkGraphicsPipelineLibraryCreateInfoEXT LibraryInfo{};
    ZeroVulkanStruct(LibraryInfo, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT);
    LibraryInfo.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT;
    LibraryInfo.pNext = &RenderingInfo;

    VkGraphicsPipelineCreateInfo PipelineInfo{};
    ZeroVulkanStruct(PipelineInfo, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    PipelineInfo.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
    if (bInDescriptorBuffer)
    {
        PipelineInfo.flags |= VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
    }
    PipelineInfo.pNext = &LibraryInfo;
    PipelineInfo.stageCount = (FragmentModule != VK_NULL_HANDLE) ? 1U : 0U;
    PipelineInfo.pStages = (FragmentModule != VK_NULL_HANDLE) ? &FragmentStage : nullptr;
    PipelineInfo.pMultisampleState = &Multisampling;
    PipelineInfo.pDepthStencilState = &DepthStencil;
    PipelineInfo.layout = BindlessManagerRef.GetPipelineLayout();

    VkPipeline LibHandle = VK_NULL_HANDLE;
    const VkResult Result = vkCreateGraphicsPipelines(LogicalDevice, VK_NULL_HANDLE, 1, &PipelineInfo, nullptr, &LibHandle);
    if (FragmentModule != VK_NULL_HANDLE)
    {
        vkDestroyShaderModule(LogicalDevice, FragmentModule, nullptr);
    }

    if (Result != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 GPL Fragment Shader 子库失败: " + InDesc.FragmentShaderPath);
    }

    const std::string LibName = InDesc.FragmentShaderPath.empty()
        ? "GplLib_FragShader_DepthOnly"
        : ("GplLib_FragShader_" + InDesc.FragmentShaderPath);
    DeviceRef.SetVulkanObjectName(VK_OBJECT_TYPE_PIPELINE, reinterpret_cast<uint64_t>(LibHandle), LibName.c_str());
    FragmentShaderLibs.emplace(std::move(Key), LibHandle);
    return LibHandle;
}

VkPipeline FVulkanGplCache::GetOrCreateFragmentOutputLib(
    const FRHIGraphicsPipelineDesc& InDesc,
    bool bInDescriptorBuffer,
    bool bInCountStats)
{
    FFragmentOutputKey Key{};
    Key.ColorAttachmentFormats = InDesc.ColorAttachmentFormats;
    Key.DepthAttachmentFormat = InDesc.DepthAttachmentFormat;
    Key.bBlendEnable = InDesc.bBlendEnable;
    Key.bDescriptorBuffer = bInDescriptorBuffer;

    auto It = FragmentOutputLibs.find(Key);
    if (It != FragmentOutputLibs.end())
    {
        if (bInCountStats)
        {
            ++CacheHitCount;
        }
        return It->second;
    }

    std::vector<VkFormat> VkColorFormats;
    VkColorFormats.reserve(InDesc.ColorAttachmentFormats.size());
    for (ERHIFormat Fmt : InDesc.ColorAttachmentFormats)
    {
        VkColorFormats.push_back(VulkanUtils::ToVkFormat(Fmt));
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

    VkPipelineMultisampleStateCreateInfo Multisampling{};
    ZeroVulkanStruct(Multisampling, VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    Multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    Multisampling.sampleShadingEnable = VK_FALSE;

    VkPipelineRenderingCreateInfo RenderingInfo{};
    ZeroVulkanStruct(RenderingInfo, VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
    RenderingInfo.colorAttachmentCount = static_cast<uint32_t>(VkColorFormats.size());
    RenderingInfo.pColorAttachmentFormats = VkColorFormats.empty() ? nullptr : VkColorFormats.data();
    RenderingInfo.depthAttachmentFormat = VulkanUtils::ToVkFormat(InDesc.DepthAttachmentFormat);

    VkGraphicsPipelineLibraryCreateInfoEXT LibraryInfo{};
    ZeroVulkanStruct(LibraryInfo, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT);
    LibraryInfo.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT;
    LibraryInfo.pNext = &RenderingInfo;

    VkGraphicsPipelineCreateInfo PipelineInfo{};
    ZeroVulkanStruct(PipelineInfo, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    PipelineInfo.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
    if (bInDescriptorBuffer)
    {
        PipelineInfo.flags |= VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
    }
    PipelineInfo.pNext = &LibraryInfo;
    PipelineInfo.pMultisampleState = &Multisampling;
    PipelineInfo.pColorBlendState = &ColorBlending;
    PipelineInfo.layout = VK_NULL_HANDLE;

    VkPipeline LibHandle = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(LogicalDevice, VK_NULL_HANDLE, 1, &PipelineInfo, nullptr, &LibHandle) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 GPL Fragment Output Interface 子库失败！");
    }

    const std::string LibName = "GplLib_FragOutput_C" + std::to_string(VkColorFormats.size()) +
        "_D" + std::to_string(static_cast<uint32_t>(InDesc.DepthAttachmentFormat));
    DeviceRef.SetVulkanObjectName(VK_OBJECT_TYPE_PIPELINE, reinterpret_cast<uint64_t>(LibHandle), LibName.c_str());
    FragmentOutputLibs.emplace(std::move(Key), LibHandle);
    return LibHandle;
}

VkPipeline FVulkanGplCache::LinkFromLibraries(
    VkPipeline InViLib,
    VkPipeline InPreRasterLib,
    VkPipeline InFragLib,
    VkPipeline InFoLib,
    bool bInDescriptorBuffer,
    const std::string& InDebugName) const
{
    const VkPipeline Libraries[4] =
    {
        InViLib,
        InPreRasterLib,
        InFragLib,
        InFoLib
    };

    VkPipelineLibraryCreateInfoKHR LinkInfo{};
    ZeroVulkanStruct(LinkInfo, VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR);
    LinkInfo.libraryCount = 4;
    LinkInfo.pLibraries = Libraries;

    VkGraphicsPipelineCreateInfo PipelineInfo{};
    ZeroVulkanStruct(PipelineInfo, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    if (bInDescriptorBuffer)
    {
        PipelineInfo.flags |= VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
    }
    PipelineInfo.pNext = &LinkInfo;
    PipelineInfo.layout = BindlessManagerRef.GetPipelineLayout();

    VkPipeline LinkedHandle = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(LogicalDevice, VK_NULL_HANDLE, 1, &PipelineInfo, nullptr, &LinkedHandle) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：GPL 4-Part 模块化管线链接失败: " + InDebugName);
    }

    return LinkedHandle;
}

VkPipeline FVulkanGplCache::LinkGraphicsPipeline(
    const FRHIGraphicsPipelineDesc& InDesc,
    double& OutTotalBuildMs,
    double& OutLinkOnlyMs)
{
    const bool bDescriptorBuffer = (DeviceRef.GetDescriptorMode() == ERHIDescriptorMode::DescriptorBuffer);

    const auto TotalStart = std::chrono::high_resolution_clock::now();
    VkPipeline ViLib        = GetOrCreateVertexInputLib(bDescriptorBuffer, true);
    VkPipeline PreRasterLib = GetOrCreatePreRasterLib(InDesc, bDescriptorBuffer, true);
    VkPipeline FragLib      = GetOrCreateFragmentShaderLib(InDesc, bDescriptorBuffer, true);
    VkPipeline FoLib        = GetOrCreateFragmentOutputLib(InDesc, bDescriptorBuffer, true);

    const auto LinkStart = std::chrono::high_resolution_clock::now();
    VkPipeline LinkedHandle = LinkFromLibraries(ViLib, PreRasterLib, FragLib, FoLib, bDescriptorBuffer, InDesc.DebugName);
    const auto EndTime = std::chrono::high_resolution_clock::now();

    OutTotalBuildMs = std::chrono::duration<double, std::milli>(EndTime - TotalStart).count();
    OutLinkOnlyMs = std::chrono::duration<double, std::milli>(EndTime - LinkStart).count();
    ++LinkedPsoCount;

    if (!InDesc.DebugName.empty())
    {
        DeviceRef.SetVulkanObjectName(
            VK_OBJECT_TYPE_PIPELINE,
            reinterpret_cast<uint64_t>(LinkedHandle),
            InDesc.DebugName.c_str());
    }

    return LinkedHandle;
}

double FVulkanGplCache::BenchmarkVariantSwapLinkMs(
    const FRHIGraphicsPipelineDesc& InBaseDesc,
    const std::string& InAltFragSpvPath,
    const std::string& InAltFragEntry)
{
    const bool bDescriptorBuffer = (DeviceRef.GetDescriptorMode() == ERHIDescriptorMode::DescriptorBuffer);

    // 复用引擎已缓存的 VI / PreRaster / FO 子库
    VkPipeline ViLib        = GetOrCreateVertexInputLib(bDescriptorBuffer, false);
    VkPipeline PreRasterLib = GetOrCreatePreRasterLib(InBaseDesc, bDescriptorBuffer, false);
    VkPipeline FoLib        = GetOrCreateFragmentOutputLib(InBaseDesc, bDescriptorBuffer, false);

    // 为目标变体 Fragment Shader 单独编译临时 Frag 子库（模拟热切换/材质变体场景）
    VkShaderModule AltFragModule = CreateTempShaderModule(InAltFragSpvPath);
    VkPipelineShaderStageCreateInfo FragStage{};
    ZeroVulkanStruct(FragStage, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    FragStage.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    FragStage.module = AltFragModule;
    FragStage.pName = InAltFragEntry.c_str();

    VkPipelineMultisampleStateCreateInfo Multisampling{};
    ZeroVulkanStruct(Multisampling, VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    Multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    Multisampling.sampleShadingEnable = VK_FALSE;

    VkPipelineDepthStencilStateCreateInfo DepthStencil{};
    ZeroVulkanStruct(DepthStencil, VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
    DepthStencil.depthTestEnable = InBaseDesc.bDepthTest ? VK_TRUE : VK_FALSE;
    DepthStencil.depthWriteEnable = InBaseDesc.bDepthWrite ? VK_TRUE : VK_FALSE;
    DepthStencil.depthCompareOp = ToVkCompareOpGpl(InBaseDesc.DepthCompareOp);
    DepthStencil.depthBoundsTestEnable = VK_FALSE;
    DepthStencil.stencilTestEnable = VK_FALSE;

    VkPipelineRenderingCreateInfo RenderingInfo{};
    ZeroVulkanStruct(RenderingInfo, VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);

    VkGraphicsPipelineLibraryCreateInfoEXT LibraryInfo{};
    ZeroVulkanStruct(LibraryInfo, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT);
    LibraryInfo.flags = VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT;
    LibraryInfo.pNext = &RenderingInfo;

    VkGraphicsPipelineCreateInfo FragLibInfo{};
    ZeroVulkanStruct(FragLibInfo, VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    FragLibInfo.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
    if (bDescriptorBuffer)
    {
        FragLibInfo.flags |= VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
    }
    FragLibInfo.pNext = &LibraryInfo;
    FragLibInfo.stageCount = 1;
    FragLibInfo.pStages = &FragStage;
    FragLibInfo.pMultisampleState = &Multisampling;
    FragLibInfo.pDepthStencilState = &DepthStencil;
    FragLibInfo.layout = BindlessManagerRef.GetPipelineLayout();

    VkPipeline AltFragLib = VK_NULL_HANDLE;
    const VkResult FragRes = vkCreateGraphicsPipelines(LogicalDevice, VK_NULL_HANDLE, 1, &FragLibInfo, nullptr, &AltFragLib);
    vkDestroyShaderModule(LogicalDevice, AltFragModule, nullptr);
    if (FragRes != VK_SUCCESS)
    {
        throw std::runtime_error("错误：GPL 基准测试创建变体 Fragment 子库失败: " + InAltFragSpvPath);
    }

    // 精确测量 4-Part 增量链接耗时（仅包含 vkCreateGraphicsPipelines 链接阶段）
    const auto LinkStart = std::chrono::high_resolution_clock::now();
    VkPipeline TempLinked = LinkFromLibraries(ViLib, PreRasterLib, AltFragLib, FoLib, bDescriptorBuffer, "GplBenchmarkVariant");
    const auto LinkEnd = std::chrono::high_resolution_clock::now();

    vkDestroyPipeline(LogicalDevice, TempLinked, nullptr);
    vkDestroyPipeline(LogicalDevice, AltFragLib, nullptr);

    return std::chrono::duration<double, std::milli>(LinkEnd - LinkStart).count();
}
