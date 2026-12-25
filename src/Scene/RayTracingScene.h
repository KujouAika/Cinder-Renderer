#pragma once

#include "Core/Config.h"
#include "RHI/GpuPtr.h"
#include "RHI/RHICommandList.h"
#include "RHI/RHIDefinitions.h"
#include "RHI/RHIDevice.h"
#include "RHI/RHIResources.h"
#include "RHI/Vulkan/VulkanCommon.h"
#include "Scene/Camera.h"
#include "Scene/GeometryPool.h"
#include "Scene/GpuScene.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>
#include <glm/glm.hpp>

// =============================================================================
// FRtFrameParams: HardwareRayQuery.hlsl 每帧只读 BDA 参数缓冲 (严格 96 字节、16 字节对齐)
//   Bytes [ 0..63]: InvViewProjMatrix
//   Bytes [64..79]: CameraPosAndSunRadius (xyz = CameraPos, w = SunJitterRad)
//   Bytes [80..95]: SunDirAndAoMaxDist    (xyz = SunDir,    w = AoMaxDist)
// =============================================================================
struct alignas(16) FRtFrameParams
{
    glm::mat4 InvViewProjMatrix = glm::mat4(1.0f);
    glm::vec4 CameraPosAndSunRadius = glm::vec4(0.0f);
    glm::vec4 SunDirAndAoMaxDist = glm::vec4(0.5f, 0.8f, 0.3f, 4.5f);
};
static_assert(sizeof(FRtFrameParams) == 96, "FRtFrameParams 必须严格为 96 字节以匹配 HLSL");

// =============================================================================
// FRayQueryPushConstants: HardwareRayQuery.hlsl 超轻量推送常量 (严格 32 字节)
// =============================================================================
struct FRayQueryPushConstants
{
    TGpuPtr<FGpuFrameData> FrameDataAddr;   // Byte  0.. 7
    TGpuPtr<FRtFrameParams> RtParamsAddr;   // Byte  8..15
    uint32_t Width = 0;                     // Byte 16..19
    uint32_t Height = 0;                    // Byte 20..23
    uint32_t FrameIndex = 0;                // Byte 24..27
    uint32_t Flags = 0;                     // Byte 28..31 (bit 0 = SoftRtShadow, bit 1 = EnableRtAo)
};
static_assert(sizeof(FRayQueryPushConstants) == 32, "FRayQueryPushConstants 必须严格为 32 字节");

// =============================================================================
// FRayTracingScene: Stage 19 RTX 40 硬件光线追踪子系统
//   - 零几何复制：直接从 GeometryPool MegaVertexBuffer (48B stride) + MegaIndexBuffer 构建 5 个 LOD0 BLAS
//   - 构建覆盖全场景全部实例 (10k~50k+) 的 1 个 TLAS (PREFER_FAST_TRACE + GEOMETRY_OPAQUE)
//   - 独立极简 Set 0 描述符集与计算管线 (零侵入全局 FVulkanBindlessManager)
//   - 输出 R16G16B16A16_SFLOAT (R=RtShadow, G=RtAo) 注册至持久 Bindless Set 1 槽位（Resize 原地更新）
// =============================================================================
class FRayTracingScene
{
public:
    static constexpr uint32_t INVALID_BINDLESS_SLOT = UINT32_MAX;

    FRayTracingScene() = default;
    ~FRayTracingScene();

    FRayTracingScene(const FRayTracingScene&) = delete;
    FRayTracingScene& operator=(const FRayTracingScene&) = delete;

    // 构建 BLAS/TLAS 加速结构、自包含描述符集、计算管线及初始分辨率 RtShadowAo 纹理
    void Init(
        FRHIDevice& InDevice,
        const FGeometryPool& InGeometryPool,
        const FGpuScene& InGpuScene,
        FRHITexture* InDepthTexture,
        uint32_t InWidth,
        uint32_t InHeight);

    // 响应分辨率变更重建 RtShadowAoTexture，原地更新 Bindless Set 1 与内部 Set 0 描述符
    void Resize(
        FRHIDevice& InDevice,
        FRHITexture* InDepthTexture,
        uint32_t InWidth,
        uint32_t InHeight);

    // 显式释放全部加速结构、描述符集、管线与显存缓冲（须在 FRHIDevice::Destroy() 之前调用）
    void Release();

    // 更新当前帧槽 FRtFrameParams BDA 缓冲
    void UpdateFrameData(
        uint32_t InFrameSlot,
        const FCamera& InCamera,
        const glm::vec3& InSunDir,
        bool bInSoftRtShadow,
        float InAoMaxDist = 4.5f);

    // 录制 CSRayQueryShadowAo 硬件光追阴影与 RTAO 计算 Pass（包装于 [RtRayQuery] GPU 时间戳内）
    void RecordRayQueryPass(
        FRHICommandList* InCmdList,
        uint32_t InFrameSlot,
        TGpuPtr<FGpuFrameData> InFrameDataAddr,
        uint32_t InFrameIndex,
        bool bInSoftRtShadow,
        bool bInEnableRtAo,
        FRHITexture* InDepthTexture,
        ERHIResourceState& InOutDepthState,
        bool bInManagedByRenderGraph = false);

    bool IsReady() const { return bIsReady; }
    FRHITexture* GetRtShadowAoTexture() const { return RtShadowAoTexture.get(); }
    ERHIResourceState& GetRtShadowAoStateRef() { return RtShadowAoState; }
    uint32_t GetRtShadowAoBindlessSlot() const { return RtShadowAoSampledSlot; }

    uint32_t GetBlasCount() const { return static_cast<uint32_t>(BlasHandles.size()); }
    uint32_t GetTlasInstanceCount() const { return TlasInstanceCount; }
    double GetBuildTimeMs() const { return BuildTimeMs; }
    double GetTotalAsMemoryMb() const { return TotalAsMemoryMb; }

private:
    bool LoadRayTracingFunctions();
    void BuildAccelerationStructures(
        FRHIDevice& InDevice,
        const FGeometryPool& InGeometryPool,
        const FGpuScene& InGpuScene);
    void CreateDescriptorResources();
    void CreateComputePipeline();
    void UpdateInternalDescriptorSet(FRHITexture* InDepthTexture);

    VkDevice LogicalDevice = VK_NULL_HANDLE;
    bool bIsReady = false;
    uint32_t Width = 0;
    uint32_t Height = 0;
    uint32_t TlasInstanceCount = 0;
    double BuildTimeMs = 0.0;
    double TotalAsMemoryMb = 0.0;

    // 动态加载的 VK_KHR_acceleration_structure 设备函数指针
#ifdef VK_KHR_acceleration_structure
    PFN_vkCreateAccelerationStructureKHR CreateAccelerationStructureKHR = nullptr;
    PFN_vkDestroyAccelerationStructureKHR DestroyAccelerationStructureKHR = nullptr;
    PFN_vkGetAccelerationStructureBuildSizesKHR GetAccelerationStructureBuildSizesKHR = nullptr;
    PFN_vkCmdBuildAccelerationStructuresKHR CmdBuildAccelerationStructuresKHR = nullptr;
    PFN_vkGetAccelerationStructureDeviceAddressKHR GetAccelerationStructureDeviceAddressKHR = nullptr;

    std::vector<VkAccelerationStructureKHR> BlasHandles;
    std::vector<std::unique_ptr<FRHIBuffer>> BlasBuffers;
    std::vector<VkDeviceAddress> BlasDeviceAddresses;

    VkAccelerationStructureKHR TlasHandle = VK_NULL_HANDLE;
    std::unique_ptr<FRHIBuffer> TlasBuffer;
#endif

    // 自包含极简 Set 0 描述符与管线 (零侵入全局 BindlessManager)
    VkDescriptorSetLayout DescriptorSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool DescriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet DescriptorSet = VK_NULL_HANDLE;
    VkPipelineLayout PipelineLayout = VK_NULL_HANDLE;
    VkPipeline ComputePipeline = VK_NULL_HANDLE;

    // 输出纹理 (R=RtShadow, G=RtAo, R16G16B16A16_SFLOAT) 及持久 Bindless Set 1 槽位
    std::unique_ptr<FRHITexture> RtShadowAoTexture;
    ERHIResourceState RtShadowAoState = ERHIResourceState::Undefined;
    uint32_t RtShadowAoSampledSlot = INVALID_BINDLESS_SLOT;

    // 每帧槽 CPUToGPU BDA 参数缓冲
    std::array<TGpuBuffer<FRtFrameParams>, MAX_FRAMES_IN_FLIGHT> RtFrameParamsBuffers;
};
