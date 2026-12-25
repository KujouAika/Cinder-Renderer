#pragma once

#include "Core/Config.h"
#include "RHI/GpuPtr.h"
#include "RHI/RHICommandList.h"
#include "RHI/RHIDevice.h"
#include "RHI/RHIResources.h"
#include "Scene/Camera.h"
#include "Scene/GeometryPool.h"
#include "Scene/GpuScene.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <glm/glm.hpp>

// =============================================================================
// FShadowDrawStats: 单级联阴影绘制与实例统计缓冲结构 (严格 16 字节)
//   Byte 0: DrawCallCount  -> vkCmdDrawIndexedIndirectCount (CountOffset = 0, <= MeshCount)
//   Byte 4: DrawnInstances -> 该级联实际投射阴影的实例总数
// =============================================================================
struct alignas(16) FShadowDrawStats
{
    uint32_t DrawCallCount = 0;
    uint32_t DrawnInstances = 0;
    uint32_t Pad0 = 0;
    uint32_t Pad1 = 0;
};
static_assert(sizeof(FShadowDrawStats) == 16, "FShadowDrawStats 必须严格为 16 字节");

// =============================================================================
// FGpuShadowData: 严格 560 字节、16 字节对齐的 3-Cascade CSM GPU 统一参数缓冲
//   Bytes [  0..191]: LightViewProj[3]           (3 * 64 = 192 B)
//   Bytes [192..207]: CascadeSplitDepths         (split0, split1, split2, maxShadowDist)
//   Bytes [208..223]: CascadeTexelSizes          (texel0, texel1, texel2, shadowMapRes)
//   Bytes [224..511]: CascadeFrustumPlanes[3][6] (18 * 16 = 288 B)
//   Bytes [512..527]: ShadowTexIds[3] + ShadowSamplerId (16 B)
//   Bytes [528..543]: bEnableShadows, bVizCascades, Pad0, Pad1 (16 B)
//   Bytes [544..559]: ShadowLodParams (ShadowSubTexelMin, bEnableLod, bEnableShadowSubTexelCull, Pad)
// =============================================================================
struct alignas(16) FGpuShadowData
{
    std::array<glm::mat4, 3> LightViewProj{};
    glm::vec4 CascadeSplitDepths = glm::vec4(14.0f, 36.0f, 140.0f, 140.0f);
    glm::vec4 CascadeTexelSizes = glm::vec4(0.01f, 0.03f, 0.10f, 2048.0f);
    std::array<std::array<glm::vec4, 6>, 3> CascadeFrustumPlanes{};
    uint32_t ShadowTexIds[3] = { 0, 0, 0 };
    uint32_t ShadowSamplerId = 0;
    uint32_t bEnableShadows = 1;
    uint32_t bVizCascades = 0;
    uint32_t Pad0 = 0;
    uint32_t Pad1 = 0;
    glm::vec4 ShadowLodParams = glm::vec4(2.0f, 1.0f, 1.0f, 0.0f);
};
static_assert(sizeof(FGpuShadowData) == 560, "FGpuShadowData 必须严格为 560 字节以匹配 HLSL");
static_assert(offsetof(FGpuShadowData, CascadeSplitDepths) == 192, "FGpuShadowData::CascadeSplitDepths 偏移必须为 192");
static_assert(offsetof(FGpuShadowData, CascadeTexelSizes) == 208, "FGpuShadowData::CascadeTexelSizes 偏移必须为 208");
static_assert(offsetof(FGpuShadowData, CascadeFrustumPlanes) == 224, "FGpuShadowData::CascadeFrustumPlanes 偏移必须为 224");
static_assert(offsetof(FGpuShadowData, ShadowTexIds) == 512, "FGpuShadowData::ShadowTexIds 偏移必须为 512");
static_assert(offsetof(FGpuShadowData, bEnableShadows) == 528, "FGpuShadowData::bEnableShadows 偏移必须为 528");
static_assert(offsetof(FGpuShadowData, ShadowLodParams) == 544, "FGpuShadowData::ShadowLodParams 偏移必须为 544");

// =============================================================================
// FShadowCullPushConstants: ShadowCull.hlsl 3 个计算核共享推送常量 (严格 72 字节 <= 128 B)
// =============================================================================
struct FShadowCullPushConstants
{
    TGpuPtr<FGpuShadowData> ShadowDataAddr;              // Byte  0
    TGpuPtr<FGpuInstanceData> InstanceBufferAddr;        // Byte  8
    TGpuPtr<FGpuMeshInfo> MeshInfoBufferAddr;            // Byte 16
    TGpuPtr<FDrawIndexedIndirectCommand> MeshCmdAddr;    // Byte 24
    TGpuPtr<FDrawIndexedIndirectCommand> CompactCmdAddr; // Byte 32
    TGpuPtr<uint32_t> VisibleIdBufferAddr;               // Byte 40
    uint32_t MeshCmdBufBindlessId = 0;                   // Byte 48: Set 3 RWByteAddressBuffer
    uint32_t DrawCountBufBindlessId = 0;                 // Byte 52: Set 3 RWByteAddressBuffer
    uint32_t CascadeIndex = 0;                           // Byte 56
    uint32_t MeshCount = 0;                              // Byte 60
    uint32_t InstanceCount = 0;                          // Byte 64
    uint32_t Pad0 = 0;                                   // Byte 68
};
static_assert(sizeof(FShadowCullPushConstants) == 72, "FShadowCullPushConstants 必须严格为 72 字节以匹配 HLSL");

// =============================================================================
// FShadowDepthPushConstants: ShadowDepth.hlsl 纯顶点深度光栅化推送常量 (严格 40 字节)
// =============================================================================
struct FShadowDepthPushConstants
{
    TGpuPtr<FVertex> VertexBufferAddr;            // Byte  0
    TGpuPtr<FGpuInstanceData> InstanceBufferAddr; // Byte  8
    TGpuPtr<FGpuShadowData> ShadowDataAddr;       // Byte 16
    TGpuPtr<uint32_t> VisibleIdBufferAddr;        // Byte 24
    uint32_t CascadeIndex = 0;                    // Byte 32
    uint32_t Pad0 = 0;                            // Byte 36
};
static_assert(sizeof(FShadowDepthPushConstants) == 40, "FShadowDepthPushConstants 必须严格为 40 字节以匹配 HLSL");

// =============================================================================
// FCascadedShadowMap: GPU-Driven 3-Cascade CSM 级联阴影子系统
//   - 3 张 2048x2048 D32_SFLOAT 级联深度贴图 + Nearest/ClampToEdge Bindless 采样器
//   - 旋转不变包围球 + 阴影纹素对齐正交投影 (零相机移动闪烁) + 90m 上游遮挡延伸
//   - 每帧槽独立的 Wave 标量化按网格合批阴影剔除与多实例间接绘制 (每级联 <= 5 Draw)
// =============================================================================
class FCascadedShadowMap
{
public:
    static constexpr uint32_t CASCADE_COUNT = 3;
    static constexpr uint32_t SHADOW_MAP_RESOLUTION = 2048;
    static constexpr float SPLIT_LAMBDA = 0.72f;
    static constexpr float MAX_SHADOW_DISTANCE = 140.0f;
    static constexpr float UPSTREAM_CASTER_EXTENSION = 90.0f;
    static constexpr float DOWNSTREAM_RECEIVER_MARGIN = 20.0f;

    FCascadedShadowMap() = default;
    ~FCascadedShadowMap() = default;

    FCascadedShadowMap(const FCascadedShadowMap&) = delete;
    FCascadedShadowMap& operator=(const FCascadedShadowMap&) = delete;

    // 创建 3 级联深度贴图、采样器、管线及每帧槽 GPU 阴影剔除缓冲（VisibleIdCapacity = InstanceCount * MAX_LOD_LEVELS）
    void Init(FRHIDevice& InDevice, uint32_t InMeshCount, uint32_t InInstanceCount, uint32_t InVisibleIdCapacity);

    // 显式释放全部 GPU 纹理、管线与缓冲（须在 FRHIDevice::Destroy() 之前调用）
    void Release();

    // 计算 texel-snapped 3-Cascade 光空间矩阵与 6 平面视锥体，并更新当前帧槽 FGpuShadowData BDA 缓冲
    void UpdateFrameData(
        uint32_t InFrameSlot,
        const FCamera& InCamera,
        const glm::vec3& InSunDir,
        bool bInEnableShadows,
        bool bInVizCascades,
        bool bInEnableLod = true,
        bool bInEnableSubTexelCull = true,
        float InShadowSubTexelMin = 2.0f);

    // 录制完整 GPU-Driven 3-Cascade 阴影剔除 + 深度光栅化 Pass（含精确 Sync2 屏障与 GPU 时间戳）
    void RecordShadowPass(
        FRHICommandList* InCmdList,
        uint32_t InFrameSlot,
        const FGeometryPool& InGeometryPool,
        const FGpuScene& InGpuScene);

    // 读取已完成帧槽的 3 级联阴影绘制与实例统计
    std::array<FShadowDrawStats, CASCADE_COUNT> ReadbackShadowStats(uint32_t InFrameSlot) const;

    TGpuPtr<FGpuShadowData> GetShadowDataPtr(uint32_t InFrameSlot) const
    {
        return ShadowDataBuffers[InFrameSlot].GetGpuPtr();
    }

    uint32_t GetShadowTexBindlessId(uint32_t InCascadeIndex) const { return ShadowTexBindlessIds[InCascadeIndex]; }
    uint32_t GetShadowSamplerBindlessId() const { return ShadowSamplerBindlessId; }

private:
    void CreatePipelines(FRHIDevice& InDevice);
    void ComputeCascades(
        const FCamera& InCamera,
        const glm::vec3& InSunDir,
        FGpuShadowData& OutShadowData) const;

    static void ExtractOrthoFrustumPlanes(const glm::mat4& InLightViewProj, std::array<glm::vec4, 6>& OutPlanes);

    uint32_t MeshCount = 0;
    uint32_t InstanceCount = 0;
    bool bIsInitialized = false;

    // 3 张 2048x2048 D32_SFLOAT 级联深度纹理及跨帧同步状态
    std::array<std::unique_ptr<FRHITexture>, CASCADE_COUNT> ShadowMaps;
    std::array<ERHIResourceState, CASCADE_COUNT> ShadowCascadeStates =
    {
        ERHIResourceState::Undefined,
        ERHIResourceState::Undefined,
        ERHIResourceState::Undefined
    };
    std::array<uint32_t, CASCADE_COUNT> ShadowTexBindlessIds{};

    std::unique_ptr<FRHISampler> ShadowSampler;
    uint32_t ShadowSamplerBindlessId = 0;

    // 阴影剔除计算管线 + 纯顶点深度光栅化管线
    std::unique_ptr<FRHIPipeline> ShadowPreparePipeline;
    std::unique_ptr<FRHIPipeline> ShadowCullPipeline;
    std::unique_ptr<FRHIPipeline> ShadowCompactPipeline;
    std::unique_ptr<FRHIPipeline> ShadowDepthPipeline;

    // 每帧槽 CPUToGPU 阴影参数 BDA 缓冲
    std::array<TGpuBuffer<FGpuShadowData>, MAX_FRAMES_IN_FLIGHT> ShadowDataBuffers;

    // 每帧槽 x 3 级联 GPU 阴影剔除与多实例间接绘制缓冲
    std::array<std::array<TGpuBuffer<FDrawIndexedIndirectCommand>, CASCADE_COUNT>, MAX_FRAMES_IN_FLIGHT> ShadowMeshCmdBuffers;
    std::array<std::array<uint32_t, CASCADE_COUNT>, MAX_FRAMES_IN_FLIGHT> ShadowMeshCmdBindlessIds{};
    std::array<std::array<TGpuBuffer<FDrawIndexedIndirectCommand>, CASCADE_COUNT>, MAX_FRAMES_IN_FLIGHT> ShadowCompactCmdBuffers;
    std::array<std::array<TGpuBuffer<FShadowDrawStats>, CASCADE_COUNT>, MAX_FRAMES_IN_FLIGHT> ShadowDrawCountBuffers;
    std::array<std::array<uint32_t, CASCADE_COUNT>, MAX_FRAMES_IN_FLIGHT> ShadowDrawCountBindlessIds{};
    std::array<std::array<TGpuBuffer<uint32_t>, CASCADE_COUNT>, MAX_FRAMES_IN_FLIGHT> ShadowVisibleIdBuffers;

    // 每帧槽 3 级联阴影统计 CPU 回读缓冲 (3 * 16 B = 48 B)
    std::array<std::unique_ptr<FRHIBuffer>, MAX_FRAMES_IN_FLIGHT> ShadowStatsReadbackBuffers;
};
