#pragma once

#include "RHI/RHIDefinitions.h"
#include "RHI/Vulkan/VulkanCommon.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

class FVulkanBindlessManager;
class FVulkanDevice;

// =============================================================================
// FVulkanGplCache: VK_EXT_graphics_pipeline_library (GPL) 4 阶段模块化管线子库缓存
//   所有子库均启用 VK_PIPELINE_CREATE_LIBRARY_BIT_KHR，并共享全局 BindlessPipelineLayout
//   1. Vertex Input Interface Library       (全局 BDA 顶点拉取零绑定状态，跨全部 VS+FS 管线共享)
//   2. Pre-Rasterization Shaders Library    (按键 VertSpv, Entry, Cull, FrontFace, DepthBias 缓存)
//   3. Fragment Shader Library              (按键 FragSpv, Entry, DepthTest, DepthWrite, DepthCompare 缓存)
//   4. Fragment Output Interface Library    (按键 ColorFormats[], DepthFormat, BlendEnable 缓存，Dynamic Rendering)
// =============================================================================
class FVulkanGplCache
{
public:
    FVulkanGplCache(FVulkanDevice& InDevice, FVulkanBindlessManager& InBindlessManager);
    ~FVulkanGplCache();

    FVulkanGplCache(const FVulkanGplCache&) = delete;
    FVulkanGplCache& operator=(const FVulkanGplCache&) = delete;

    // 显式销毁全部缓存的 VkPipeline 子库句柄（须在所有链接管线销毁后、BindlessManager/vkDestroyDevice 之前调用）
    void Destroy();

    // 通过 4 阶段模块化子库缓存并链接生成最终 VkPipeline（记录冷构建与缓存命中统计）
    VkPipeline LinkGraphicsPipeline(
        const FRHIGraphicsPipelineDesc& InDesc,
        double& OutTotalBuildMs,
        double& OutLinkOnlyMs);

    // 基准测试：复用已缓存的 VI/PreRaster/FO 子库，替换单个 Fragment Shader 子库并测量增量链接耗时（毫秒）
    // 临时子库与临时链接管线在测量后立即销毁，不污染引擎正式缓存计数
    double BenchmarkVariantSwapLinkMs(
        const FRHIGraphicsPipelineDesc& InBaseDesc,
        const std::string& InAltFragSpvPath,
        const std::string& InAltFragEntry);

    uint32_t GetVertexInputLibCount() const { return static_cast<uint32_t>(VertexInputLibs.size()); }
    uint32_t GetPreRasterLibCount() const { return static_cast<uint32_t>(PreRasterLibs.size()); }
    uint32_t GetFragmentShaderLibCount() const { return static_cast<uint32_t>(FragmentShaderLibs.size()); }
    uint32_t GetFragmentOutputLibCount() const { return static_cast<uint32_t>(FragmentOutputLibs.size()); }
    uint32_t GetTotalSharedLibCount() const
    {
        return GetVertexInputLibCount() +
               GetPreRasterLibCount() +
               GetFragmentShaderLibCount() +
               GetFragmentOutputLibCount();
    }
    uint32_t GetLinkedPsoCount() const { return LinkedPsoCount; }
    uint32_t GetCacheHitCount() const { return CacheHitCount; }

private:
    struct FVertexInputKey
    {
        bool bDescriptorBuffer = false;
        bool operator==(const FVertexInputKey& InOther) const = default;
    };

    struct FPreRasterKey
    {
        std::string VertexShaderPath;
        std::string VertexEntryPoint;
        ERHICullMode CullMode = ERHICullMode::Back;
        ERHIFrontFace FrontFace = ERHIFrontFace::Clockwise;
        bool bDepthBiasEnable = false;
        uint32_t DepthBiasConstantBits = 0;
        uint32_t DepthBiasSlopeBits = 0;
        bool bDescriptorBuffer = false;
        bool operator==(const FPreRasterKey& InOther) const = default;
    };

    struct FFragmentShaderKey
    {
        std::string FragmentShaderPath;
        std::string FragmentEntryPoint;
        bool bDepthTest = true;
        bool bDepthWrite = true;
        ERHICompareOp DepthCompareOp = ERHICompareOp::Less;
        bool bDescriptorBuffer = false;
        bool operator==(const FFragmentShaderKey& InOther) const = default;
    };

    struct FFragmentOutputKey
    {
        std::vector<ERHIFormat> ColorAttachmentFormats;
        ERHIFormat DepthAttachmentFormat = ERHIFormat::Undefined;
        bool bBlendEnable = false;
        bool bDescriptorBuffer = false;
        bool operator==(const FFragmentOutputKey& InOther) const = default;
    };

    struct FVertexInputKeyHash
    {
        size_t operator()(const FVertexInputKey& InKey) const noexcept;
    };

    struct FPreRasterKeyHash
    {
        size_t operator()(const FPreRasterKey& InKey) const noexcept;
    };

    struct FFragmentShaderKeyHash
    {
        size_t operator()(const FFragmentShaderKey& InKey) const noexcept;
    };

    struct FFragmentOutputKeyHash
    {
        size_t operator()(const FFragmentOutputKey& InKey) const noexcept;
    };

    VkPipeline GetOrCreateVertexInputLib(bool bInDescriptorBuffer, bool bInCountStats);
    VkPipeline GetOrCreatePreRasterLib(const FRHIGraphicsPipelineDesc& InDesc, bool bInDescriptorBuffer, bool bInCountStats);
    VkPipeline GetOrCreateFragmentShaderLib(const FRHIGraphicsPipelineDesc& InDesc, bool bInDescriptorBuffer, bool bInCountStats);
    VkPipeline GetOrCreateFragmentOutputLib(const FRHIGraphicsPipelineDesc& InDesc, bool bInDescriptorBuffer, bool bInCountStats);

    VkPipeline LinkFromLibraries(
        VkPipeline InViLib,
        VkPipeline InPreRasterLib,
        VkPipeline InFragLib,
        VkPipeline InFoLib,
        bool bInDescriptorBuffer,
        const std::string& InDebugName) const;

    VkShaderModule CreateTempShaderModule(const std::string& InSpvPath) const;

    FVulkanDevice& DeviceRef;
    FVulkanBindlessManager& BindlessManagerRef;
    VkDevice LogicalDevice = VK_NULL_HANDLE;

    std::unordered_map<FVertexInputKey, VkPipeline, FVertexInputKeyHash> VertexInputLibs;
    std::unordered_map<FPreRasterKey, VkPipeline, FPreRasterKeyHash> PreRasterLibs;
    std::unordered_map<FFragmentShaderKey, VkPipeline, FFragmentShaderKeyHash> FragmentShaderLibs;
    std::unordered_map<FFragmentOutputKey, VkPipeline, FFragmentOutputKeyHash> FragmentOutputLibs;

    uint32_t LinkedPsoCount = 0;
    uint32_t CacheHitCount = 0;
};
