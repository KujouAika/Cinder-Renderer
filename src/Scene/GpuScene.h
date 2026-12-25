#pragma once

#include "Core/Config.h"
#include "RHI/GpuPtr.h"
#include "RHI/RHIDevice.h"
#include "Scene/GeometryPool.h"
#include "Scene/Material.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>
#include <glm/glm.hpp>

// 实例标志位定义
constexpr uint32_t INSTANCE_FLAG_NONE     = 0U;
constexpr uint32_t INSTANCE_FLAG_OCCLUDER = 1U << 0;

// 剔除控制标志位定义
constexpr uint32_t CULL_FLAG_ENABLE_FRUSTUM   = 1U << 0;
constexpr uint32_t CULL_FLAG_ENABLE_OCCLUSION = 1U << 1;

// Post-Frame Hi-Z 间接调度命令缓冲条目上限（支持最高 16K 分辨率 Mip 链）
constexpr uint32_t MAX_POST_HIZ_DISPATCH_ENTRIES = 16U;

// =============================================================================
// FGpuMeshInfo: 严格 48 字节、16 字节对齐的网格几何与合批槽位描述
//   Bytes [ 0.. 3]: uint32_t IndexCount
//   Bytes [ 4.. 7]: uint32_t FirstIndex
//   Bytes [ 8..11]: int32_t  VertexOffset
//   Bytes [12..15]: uint32_t VertexCount
//   Bytes [16..31]: float4   LocalBoundingSphere (xyz = 局部中心, w = 局部半径)
//   Bytes [32..35]: uint32_t BaseInstanceSlot (该网格在 VisibleInstanceIdBuffer 中的预留起始偏移)
//   Bytes [36..39]: uint32_t MaxInstanceCount (场景中引用该网格的实例总数)
//   Bytes [40..47]: uint32_t Pad0, Pad1
// =============================================================================
struct alignas(16) FGpuMeshInfo
{
    uint32_t IndexCount = 0;
    uint32_t FirstIndex = 0;
    int32_t VertexOffset = 0;
    uint32_t VertexCount = 0;
    glm::vec4 LocalBoundingSphere = glm::vec4(0.0f);
    uint32_t BaseInstanceSlot = 0;
    uint32_t MaxInstanceCount = 0;
    uint32_t Pad0 = 0;
    uint32_t Pad1 = 0;
};
static_assert(sizeof(FGpuMeshInfo) == 48, "FGpuMeshInfo 必须严格为 48 字节以匹配 HLSL");
static_assert(offsetof(FGpuMeshInfo, BaseInstanceSlot) == 32, "FGpuMeshInfo::BaseInstanceSlot 偏移必须为 32");

// =============================================================================
// FGpuInstanceData: 严格 176 字节、16 字节对齐的 GPU-Driven 实例数据
//   Bytes [  0.. 63]: float4x4 ModelMatrix
//   Bytes [ 64..127]: float4x4 NormalMatrix
//   Bytes [128..143]: float4   WorldBoundingSphere (xyz = 世界球心, w = 世界半径)
//   Bytes [144..159]: float4   ColorTintAndUvScale (rgb = 逐实例染色, a = UV 缩放倍乘)
//   Bytes [160..175]: uint4    (MeshId, MaterialId, Flags, Padding)
// =============================================================================
struct alignas(16) FGpuInstanceData
{
    glm::mat4 ModelMatrix = glm::mat4(1.0f);
    glm::mat4 NormalMatrix = glm::mat4(1.0f);
    glm::vec4 WorldBoundingSphere = glm::vec4(0.0f);
    glm::vec4 ColorTintAndUvScale = glm::vec4(1.0f);
    uint32_t MeshId = 0;
    uint32_t MaterialId = 0;
    uint32_t Flags = INSTANCE_FLAG_NONE;
    uint32_t Padding = 0;
};
static_assert(sizeof(FGpuInstanceData) == 176, "FGpuInstanceData 必须严格为 176 字节以匹配 HLSL");

// =============================================================================
// FDrawIndexedIndirectCommand: 严格 20 字节，与 VkDrawIndexedIndirectCommand 完全一致
// =============================================================================
struct FDrawIndexedIndirectCommand
{
    uint32_t IndexCount = 0;
    uint32_t InstanceCount = 0;
    uint32_t FirstIndex = 0;
    int32_t VertexOffset = 0;
    uint32_t FirstInstance = 0;
};
static_assert(sizeof(FDrawIndexedIndirectCommand) == 20, "FDrawIndexedIndirectCommand 必须严格为 20 字节");

// =============================================================================
// FDispatchIndirectCommand: 严格 12 字节，与 VkDispatchIndirectCommand 完全一致
// =============================================================================
struct FDispatchIndirectCommand
{
    uint32_t GroupX = 0;
    uint32_t GroupY = 0;
    uint32_t GroupZ = 0;
};
static_assert(sizeof(FDispatchIndirectCommand) == 12, "FDispatchIndirectCommand 必须严格为 12 字节");

// =============================================================================
// FGpuCullStats: 严格 48 字节、16 字节对齐的 Two-Phase Mesh-Batched GPU 剔除统计与计数缓冲
//   Byte 0: Phase1DrawCallCount -> Phase 1 vkCmdDrawIndexedIndirectCount (CountOffset = 0, <= MeshCount)
//   Byte 4: Phase2DrawCallCount -> Phase 2 vkCmdDrawIndexedIndirectCount (CountOffset = 4, <= MeshCount)
// =============================================================================
struct alignas(16) FGpuCullStats
{
    uint32_t Phase1DrawCallCount = 0;  // Byte  0: Phase 1 实际合批间接绘制命令数 (<= MeshCount)
    uint32_t Phase2DrawCallCount = 0;  // Byte  4: Phase 2 实际合批间接绘制命令数 (<= MeshCount)
    uint32_t TotalInstances = 0;       // Byte  8: 场景总实例数
    uint32_t FrustumPassed = 0;        // Byte 12: 通过当前帧视锥体剔除的实例数
    uint32_t Phase1DrawnInstances = 0; // Byte 16: Phase 1 实际绘制实例总数
    uint32_t Phase2DrawnInstances = 0; // Byte 20: Phase 2 补绘实际绘制实例总数
    uint32_t Phase1Occluded = 0;       // Byte 24: Phase 1 被上一帧 Hi-Z 暂拒/延后至 Phase 2 的实例数
    uint32_t FinalOccluded = 0;        // Byte 28: Phase 2 复测后最终被当前帧 Hi-Z 遮挡剔除的实例数
    uint32_t Padding0 = 0;             // Byte 32
    uint32_t Padding1 = 0;             // Byte 36
    uint32_t Padding2 = 0;             // Byte 40
    uint32_t Padding3 = 0;             // Byte 44
};
static_assert(sizeof(FGpuCullStats) == 48, "FGpuCullStats 必须严格为 48 字节");
static_assert(offsetof(FGpuCullStats, Phase2DrawnInstances) == 20, "FGpuCullStats::Phase2DrawnInstances 偏移必须为 20");

// =============================================================================
// FGpuFrameData: 严格 608 字节、16 字节对齐的每帧相机/光照/时序重投影/Hi-Z 参数
//   Bytes [  0.. 63]: ViewMatrix
//   Bytes [ 64..127]: ProjMatrix
//   Bytes [128..191]: ViewProjMatrix
//   Bytes [192..255]: PrevViewProjMatrix
//   Bytes [256..319]: PrevViewMatrix
//   Bytes [320..383]: PrevProjMatrix
//   Bytes [384..399]: CameraPosTime
//   Bytes [400..415]: SunDirIntensity
//   Bytes [416..431]: SunColorAmbient
//   Bytes [432..447]: SkyColor
//   Bytes [448..463]: GroundColor
//   Bytes [464..479]: CameraNearFarHiZ (NearZ, FarZ, HiZWidth, HiZHeight)
//   Bytes [480..575]: FrustumPlanes[6] (6 * 16 = 96 B)
//   Bytes [576..591]: uint4(InstanceCount, CullFlags, VizMode, FrameIndex)
//   Bytes [592..607]: uint4(HiZMipCount, bHiZValid, Padding0, Padding1)
// =============================================================================
struct alignas(16) FGpuFrameData
{
    glm::mat4 ViewMatrix = glm::mat4(1.0f);
    glm::mat4 ProjMatrix = glm::mat4(1.0f);
    glm::mat4 ViewProjMatrix = glm::mat4(1.0f);
    glm::mat4 PrevViewProjMatrix = glm::mat4(1.0f);
    glm::mat4 PrevViewMatrix = glm::mat4(1.0f);
    glm::mat4 PrevProjMatrix = glm::mat4(1.0f);
    glm::vec4 CameraPosTime = glm::vec4(0.0f);
    glm::vec4 SunDirIntensity = glm::vec4(0.5f, 0.8f, 0.3f, 3.0f);
    glm::vec4 SunColorAmbient = glm::vec4(1.0f, 0.96f, 0.88f, 0.45f);
    glm::vec4 SkyColor = glm::vec4(0.32f, 0.52f, 0.88f, 1.0f);
    glm::vec4 GroundColor = glm::vec4(0.14f, 0.12f, 0.10f, 1.0f);
    glm::vec4 CameraNearFarHiZ = glm::vec4(0.1f, 280.0f, 1280.0f, 720.0f);
    std::array<glm::vec4, 6> FrustumPlanes{};
    uint32_t InstanceCount = 0;
    uint32_t CullFlags = CULL_FLAG_ENABLE_FRUSTUM;
    uint32_t VizMode = 0;
    uint32_t FrameIndex = 0;
    uint32_t HiZMipCount = 0;
    uint32_t bHiZValid = 0;
    uint32_t Padding0 = 0;
    uint32_t Padding1 = 0;
};
static_assert(sizeof(FGpuFrameData) == 608, "FGpuFrameData 必须严格为 608 字节以匹配 HLSL");
static_assert(offsetof(FGpuFrameData, PrevViewMatrix) == 256, "FGpuFrameData::PrevViewMatrix 偏移必须为 256");
static_assert(offsetof(FGpuFrameData, PrevProjMatrix) == 320, "FGpuFrameData::PrevProjMatrix 偏移必须为 320");
static_assert(offsetof(FGpuFrameData, CameraPosTime) == 384, "FGpuFrameData::CameraPosTime 偏移必须为 384");
static_assert(offsetof(FGpuFrameData, CameraNearFarHiZ) == 464, "FGpuFrameData::CameraNearFarHiZ 偏移必须为 464");
static_assert(offsetof(FGpuFrameData, FrustumPlanes) == 480, "FGpuFrameData::FrustumPlanes 偏移必须为 480");
static_assert(offsetof(FGpuFrameData, HiZMipCount) == 592, "FGpuFrameData::HiZMipCount 偏移必须为 592");

// =============================================================================
// FMeshBatchHelperPushConstants: MeshBatchHelpers.hlsl 3 个轻量 Compute 核共享推送常量 (严格 72 字节 <= 128 B)
// =============================================================================
struct FMeshBatchHelperPushConstants
{
    TGpuPtr<FGpuMeshInfo> MeshInfoBufferAddr;               // Byte  0: CSPrepareFrame
    TGpuPtr<FDrawIndexedIndirectCommand> Phase1MeshCmdAddr; // Byte  8: CSPrepareFrame (写) / CSCompactPhase1 (读)
    TGpuPtr<FDrawIndexedIndirectCommand> Phase2MeshCmdAddr; // Byte 16: CSPrepareFrame (写, 0=跳过) / CSCompactPhase2 (读)
    TGpuPtr<FDrawIndexedIndirectCommand> CompactCmdDstAddr; // Byte 24: CSCompactPhase1 / CSCompactPhase2 (写)
    TGpuPtr<FDispatchIndirectCommand> PostHiZDispatchAddr;  // Byte 32: CSCompactPhase2 (写)
    uint32_t StatsBufferBindlessId = 0;                     // Byte 40: Set 3 RWByteAddressBuffer (CullStatsBuf)
    uint32_t MeshCount = 0;                                 // Byte 44
    uint32_t InstanceCount = 0;                             // Byte 48: CSPrepareFrame 写入 TotalInstances
    uint32_t HiZWidth = 0;                                  // Byte 52: CSCompactPhase2
    uint32_t HiZHeight = 0;                                 // Byte 56: CSCompactPhase2
    uint32_t HiZMipCount = 0;                               // Byte 60: CSCompactPhase2
    uint32_t HiZEvenMipSteps = 0;                           // Byte 64: CSCompactPhase2
    uint32_t ForcePostHiZ = 0;                              // Byte 68: 1 = 强制执行 Post-Frame Hi-Z (关闭自动跳过)
};
static_assert(sizeof(FMeshBatchHelperPushConstants) == 72, "FMeshBatchHelperPushConstants 必须严格为 72 字节");

// =============================================================================
// FTwoPhaseCullPushConstants: Two-Phase Mesh-Batched Hi-Z 剔除推送常量 (严格 64 字节 <= 128 B)
// =============================================================================
struct FTwoPhaseCullPushConstants
{
    TGpuPtr<FGpuFrameData> FrameDataAddr;         // Byte  0
    TGpuPtr<FGpuInstanceData> InstanceBufferAddr; // Byte  8
    TGpuPtr<FGpuMeshInfo> MeshInfoBufferAddr;     // Byte 16
    TGpuPtr<uint32_t> VisibleIdBufferAddr;        // Byte 24
    TGpuPtr<uint32_t> VisibilityStateBufferAddr;  // Byte 32
    uint32_t MeshCmdBufBindlessId = 0;            // Byte 40: Set 3 RWByteAddressBuffer (Phase1/2MeshCmdBuf)
    uint32_t StatsBufferBindlessId = 0;           // Byte 44: Set 3 RWByteAddressBuffer (CullStatsBuf)
    uint32_t HiZTexBindlessId = 0;                // Byte 48
    uint32_t HiZSamplerBindlessId = 0;            // Byte 52
    uint32_t InstanceCount = 0;                   // Byte 56
    uint32_t CullFlags = 0;                       // Byte 60
};
static_assert(sizeof(FTwoPhaseCullPushConstants) == 64, "FTwoPhaseCullPushConstants 必须严格为 64 字节");

// =============================================================================
// FBindlessPbrPushConstants: GPU-Driven Bindless PBR 渲染管线推送常量 (严格 48 字节)
// =============================================================================
struct FBindlessPbrPushConstants
{
    TGpuPtr<FVertex> VertexBufferAddr;
    TGpuPtr<FGpuFrameData> FrameDataAddr;
    TGpuPtr<FGpuInstanceData> InstanceBufferAddr;
    TGpuPtr<FGpuMaterialData> MaterialBufferAddr;
    TGpuPtr<uint32_t> VisibleIdBufferAddr;
    uint32_t PassPhase = 1; // 1 = Phase 1 常规绘制, 2 = Phase 2 新显露补绘
    uint32_t VizMode = 0;   // 0 = Shaded, 1 = Phase 着色对比, 2 = HiZ
};
static_assert(sizeof(FBindlessPbrPushConstants) == 48, "FBindlessPbrPushConstants 必须严格为 48 字节");

// =============================================================================
// FGpuScene: 管理 GPU-Driven 全场景实例/网格缓冲及 Two-Phase Mesh-Batched 间接绘制缓冲
// =============================================================================
class FGpuScene
{
public:
    FGpuScene() = default;
    ~FGpuScene() = default;

    FGpuScene(const FGpuScene&) = delete;
    FGpuScene& operator=(const FGpuScene&) = delete;

    // 打包网格元数据（含按 MeshId 分区前缀和 BaseInstanceSlot）与实例数组，并分配每帧合批间接缓冲
    void BuildGpuBuffers(
        FRHIDevice& InDevice,
        const FGeometryPool& InGeometryPool,
        std::vector<FGpuInstanceData>&& InInstances);

    // 显式释放全部 GPU 缓冲（须在 FRHIDevice::Destroy() 之前调用）
    void ReleaseGpuBuffers();

    // CPU 参考视锥体包围球测试（用于自动化数值一致性断言验证）
    uint32_t CountCpuFrustumVisible(const std::array<glm::vec4, 6>& InPlanes) const;

    // 读取已完成帧的 GPU 剔除统计回读缓冲
    FGpuCullStats ReadbackCullStats(uint32_t InFrameSlot) const;

    uint32_t GetInstanceCount() const { return static_cast<uint32_t>(CpuInstances.size()); }
    uint32_t GetMeshCount() const { return MeshCount; }
    uint32_t GetOccluderCount() const { return OccluderCount; }

    TGpuPtr<FGpuMeshInfo> GetMeshInfoBufferPtr() const { return MeshInfoBuffer.GetGpuPtr(); }
    TGpuPtr<FGpuInstanceData> GetInstanceBufferPtr() const { return InstanceBuffer.GetGpuPtr(); }

    FRHIBuffer* GetPhase1MeshCmdBuffer(uint32_t InFrameSlot) const { return Phase1MeshCmdBuffers[InFrameSlot].GetBuffer(); }
    TGpuPtr<FDrawIndexedIndirectCommand> GetPhase1MeshCmdBufferPtr(uint32_t InFrameSlot) const { return Phase1MeshCmdBuffers[InFrameSlot].GetGpuPtr(); }
    uint32_t GetPhase1MeshCmdBindlessId(uint32_t InFrameSlot) const { return Phase1MeshCmdBindlessIds[InFrameSlot]; }

    FRHIBuffer* GetPhase2MeshCmdBuffer(uint32_t InFrameSlot) const { return Phase2MeshCmdBuffers[InFrameSlot].GetBuffer(); }
    TGpuPtr<FDrawIndexedIndirectCommand> GetPhase2MeshCmdBufferPtr(uint32_t InFrameSlot) const { return Phase2MeshCmdBuffers[InFrameSlot].GetGpuPtr(); }
    uint32_t GetPhase2MeshCmdBindlessId(uint32_t InFrameSlot) const { return Phase2MeshCmdBindlessIds[InFrameSlot]; }

    FRHIBuffer* GetPhase1CompactCmdBuffer(uint32_t InFrameSlot) const { return Phase1CompactCmdBuffers[InFrameSlot].GetBuffer(); }
    TGpuPtr<FDrawIndexedIndirectCommand> GetPhase1CompactCmdBufferPtr(uint32_t InFrameSlot) const { return Phase1CompactCmdBuffers[InFrameSlot].GetGpuPtr(); }

    FRHIBuffer* GetPhase2CompactCmdBuffer(uint32_t InFrameSlot) const { return Phase2CompactCmdBuffers[InFrameSlot].GetBuffer(); }
    TGpuPtr<FDrawIndexedIndirectCommand> GetPhase2CompactCmdBufferPtr(uint32_t InFrameSlot) const { return Phase2CompactCmdBuffers[InFrameSlot].GetGpuPtr(); }

    FRHIBuffer* GetPostHiZDispatchBuffer(uint32_t InFrameSlot) const { return PostHiZDispatchBuffers[InFrameSlot].GetBuffer(); }
    TGpuPtr<FDispatchIndirectCommand> GetPostHiZDispatchBufferPtr(uint32_t InFrameSlot) const { return PostHiZDispatchBuffers[InFrameSlot].GetGpuPtr(); }

    FRHIBuffer* GetPhase1VisibleIdBuffer(uint32_t InFrameSlot) const { return Phase1VisibleIdBuffers[InFrameSlot].GetBuffer(); }
    TGpuPtr<uint32_t> GetPhase1VisibleIdBufferPtr(uint32_t InFrameSlot) const { return Phase1VisibleIdBuffers[InFrameSlot].GetGpuPtr(); }

    FRHIBuffer* GetPhase2VisibleIdBuffer(uint32_t InFrameSlot) const { return Phase2VisibleIdBuffers[InFrameSlot].GetBuffer(); }
    TGpuPtr<uint32_t> GetPhase2VisibleIdBufferPtr(uint32_t InFrameSlot) const { return Phase2VisibleIdBuffers[InFrameSlot].GetGpuPtr(); }

    FRHIBuffer* GetVisibilityStateBuffer(uint32_t InFrameSlot) const { return VisibilityStateBuffers[InFrameSlot].GetBuffer(); }
    TGpuPtr<uint32_t> GetVisibilityStateBufferPtr(uint32_t InFrameSlot) const { return VisibilityStateBuffers[InFrameSlot].GetGpuPtr(); }

    FRHIBuffer* GetCullStatsBuffer(uint32_t InFrameSlot) const { return CullStatsBuffers[InFrameSlot].GetBuffer(); }
    uint32_t GetCullStatsBindlessId(uint32_t InFrameSlot) const { return CullStatsBindlessIds[InFrameSlot]; }
    FRHIBuffer* GetCullStatsReadbackBuffer(uint32_t InFrameSlot) const { return CullStatsReadbackBuffers[InFrameSlot].get(); }

    // 静态辅助：根据局部包围球与模型矩阵精确计算保守世界空间包围球
    static glm::vec4 ComputeWorldBoundingSphere(const glm::vec4& InLocalSphere, const glm::mat4& InModelMatrix);

private:
    std::vector<FGpuInstanceData> CpuInstances;
    uint32_t MeshCount = 0;
    uint32_t OccluderCount = 0;

    TGpuBuffer<FGpuMeshInfo> MeshInfoBuffer;
    TGpuBuffer<FGpuInstanceData> InstanceBuffer;

    // 按 MeshId 索引的多实例累加缓冲（注册至 Bindless Set 3 以支持硬件原子自增）
    std::array<TGpuBuffer<FDrawIndexedIndirectCommand>, MAX_FRAMES_IN_FLIGHT> Phase1MeshCmdBuffers;
    std::array<TGpuBuffer<FDrawIndexedIndirectCommand>, MAX_FRAMES_IN_FLIGHT> Phase2MeshCmdBuffers;
    std::array<uint32_t, MAX_FRAMES_IN_FLIGHT> Phase1MeshCmdBindlessIds{};
    std::array<uint32_t, MAX_FRAMES_IN_FLIGHT> Phase2MeshCmdBindlessIds{};

    // 剔除空网格后的紧凑间接绘制命令缓冲 (最大条目数 = MeshCount)
    std::array<TGpuBuffer<FDrawIndexedIndirectCommand>, MAX_FRAMES_IN_FLIGHT> Phase1CompactCmdBuffers;
    std::array<TGpuBuffer<FDrawIndexedIndirectCommand>, MAX_FRAMES_IN_FLIGHT> Phase2CompactCmdBuffers;

    // GPU 驱动的 Post-Frame Hi-Z 条件间接调度命令缓冲 (16 条 VkDispatchIndirectCommand)
    std::array<TGpuBuffer<FDispatchIndirectCommand>, MAX_FRAMES_IN_FLIGHT> PostHiZDispatchBuffers;

    std::array<TGpuBuffer<uint32_t>, MAX_FRAMES_IN_FLIGHT> Phase1VisibleIdBuffers;
    std::array<TGpuBuffer<uint32_t>, MAX_FRAMES_IN_FLIGHT> Phase2VisibleIdBuffers;
    std::array<TGpuBuffer<uint32_t>, MAX_FRAMES_IN_FLIGHT> VisibilityStateBuffers;
    std::array<TGpuBuffer<FGpuCullStats>, MAX_FRAMES_IN_FLIGHT> CullStatsBuffers;
    std::array<uint32_t, MAX_FRAMES_IN_FLIGHT> CullStatsBindlessIds{};
    std::array<std::unique_ptr<FRHIBuffer>, MAX_FRAMES_IN_FLIGHT> CullStatsReadbackBuffers;
};
