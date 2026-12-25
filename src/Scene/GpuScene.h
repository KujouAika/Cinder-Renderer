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

// Meshlet Task Shader 逐簇剔除控制标志位
constexpr uint32_t MESHLET_CULL_FLAG_FRUSTUM  = 1U << 0;
constexpr uint32_t MESHLET_CULL_FLAG_CONE     = 1U << 1;
constexpr uint32_t MESHLET_CULL_FLAG_HIZ      = 1U << 2;

// Post-Frame Hi-Z 间接调度命令缓冲条目上限（支持最高 16K 分辨率 Mip 链）
constexpr uint32_t MAX_POST_HIZ_DISPATCH_ENTRIES = 16U;

// =============================================================================
// FGpuMeshInfo: 严格 64 字节、16 字节对齐的网格几何、合批槽位、Meshlet 与 LOD 误差描述
//   Bytes [ 0.. 3]: uint32_t IndexCount
//   Bytes [ 4.. 7]: uint32_t FirstIndex
//   Bytes [ 8..11]: int32_t  VertexOffset
//   Bytes [12..15]: uint32_t VertexCount
//   Bytes [16..31]: float4   LocalBoundingSphere (xyz = 局部中心, w = 局部半径)
//   Bytes [32..35]: uint32_t BaseInstanceSlot (该 LOD 网格桶在 VisibleInstanceIdBuffer 中的预留起始偏移)
//   Bytes [36..39]: uint32_t MaxInstanceCount (场景中引用所属 BaseMesh 的实例总数)
//   Bytes [40..43]: uint32_t MeshletOffset (在 MeshletBuffer 中的起始索引)
//   Bytes [44..47]: uint32_t MeshletCount (该 LOD 网格包含的 Meshlet 总数)
//   Bytes [48..51]: float    LocalGeometricError (相对 LOD0 的局部几何误差)
//   Bytes [52..63]: uint32_t Pad1..Pad3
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
    uint32_t MeshletOffset = 0;
    uint32_t MeshletCount = 0;
    float LocalGeometricError = 0.0f;
    uint32_t Pad1 = 0;
    uint32_t Pad2 = 0;
    uint32_t Pad3 = 0;
};
static_assert(sizeof(FGpuMeshInfo) == 64, "FGpuMeshInfo 必须严格为 64 字节以匹配 HLSL");
static_assert(offsetof(FGpuMeshInfo, BaseInstanceSlot) == 32, "FGpuMeshInfo::BaseInstanceSlot 偏移必须为 32");
static_assert(offsetof(FGpuMeshInfo, MeshletOffset) == 40, "FGpuMeshInfo::MeshletOffset 偏移必须为 40");
static_assert(offsetof(FGpuMeshInfo, MeshletCount) == 44, "FGpuMeshInfo::MeshletCount 偏移必须为 44");
static_assert(offsetof(FGpuMeshInfo, LocalGeometricError) == 48, "FGpuMeshInfo::LocalGeometricError 偏移必须为 48");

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
// FDrawMeshTasksIndirectCommand: 严格 12 字节，与 VkDrawMeshTasksIndirectCommandEXT 完全一致
// =============================================================================
struct FDrawMeshTasksIndirectCommand
{
    uint32_t GroupCountX = 0;
    uint32_t GroupCountY = 1;
    uint32_t GroupCountZ = 1;
};
static_assert(sizeof(FDrawMeshTasksIndirectCommand) == 12, "FDrawMeshTasksIndirectCommand 必须严格为 12 字节");

// =============================================================================
// FTaskWorkItem: 严格 16 字节、16 字节对齐的 GPU-Driven Task Shader 工作单元
//   每个 Task WorkGroup (32 线程) 处理同一实例在选定 LOD 下的最多 32 个连续 Meshlet
// =============================================================================
struct alignas(16) FTaskWorkItem
{
    uint32_t InstanceId = 0;
    uint32_t MeshletOffset = 0;
    uint32_t MeshletCount = 0;
    uint32_t LodLevel = 0;
};
static_assert(sizeof(FTaskWorkItem) == 16, "FTaskWorkItem 必须严格为 16 字节以匹配 HLSL");

// =============================================================================
// FSwRasterWorkItem: 严格 16 字节、16 字节对齐的计算软件光栅化器单 Meshlet 工作项
//   由 Task Shader 按屏幕投影尺寸动态路由至 SwRasterize.hlsl
// =============================================================================
struct alignas(16) FSwRasterWorkItem
{
    uint32_t InstanceId = 0;
    uint32_t MeshletId = 0;
    uint32_t LodLevel = 0;
    uint32_t PassPhase = 1; // 1 = Phase 1, 2 = Phase 2
};
static_assert(sizeof(FSwRasterWorkItem) == 16, "FSwRasterWorkItem 必须严格为 16 字节以匹配 HLSL");

// =============================================================================
// FGpuCullStats: 严格 96 字节、16 字节对齐的 Two-Phase GPU 剔除、Meshlet、Multi-LOD 与混合光栅化统计缓冲
//   Byte 0: Phase1DrawCallCount -> Phase 1 vkCmdDrawIndexedIndirectCount (CountOffset = 0, <= MeshCount)
//   Byte 4: Phase2DrawCallCount -> Phase 2 vkCmdDrawIndexedIndirectCount (CountOffset = 4, <= MeshCount)
//   Bytes [32..51]: Hardware Mesh Shader 逐 Meshlet 剔除统计
//   Bytes [64..79]: Multi-LOD 逐级绘制实例分布统计 LodDrawnCounts[0..3]
//   Bytes [80..95]: Stage 14 HW/SW 混合光栅化路由与软光栅三角形统计
// =============================================================================
struct alignas(16) FGpuCullStats
{
    uint32_t Phase1DrawCallCount = 0;   // Byte  0: Phase 1 实际合批间接绘制命令数 (<= MeshCount)
    uint32_t Phase2DrawCallCount = 0;   // Byte  4: Phase 2 实际合批间接绘制命令数 (<= MeshCount)
    uint32_t TotalInstances = 0;        // Byte  8: 场景总实例数
    uint32_t FrustumPassed = 0;         // Byte 12: 通过当前帧视锥体剔除的实例数
    uint32_t Phase1DrawnInstances = 0;  // Byte 16: Phase 1 实际绘制实例总数
    uint32_t Phase2DrawnInstances = 0;  // Byte 20: Phase 2 补绘实际绘制实例总数
    uint32_t Phase1Occluded = 0;        // Byte 24: Phase 1 被上一帧 Hi-Z 暂拒/延后至 Phase 2 的实例数
    uint32_t FinalOccluded = 0;         // Byte 28: Phase 2 复测后最终被当前帧 Hi-Z 遮挡剔除的实例数
    uint32_t MeshletsTotal = 0;         // Byte 32: Task Shader 输入 Meshlet 总数
    uint32_t MeshletsFrustumCulled = 0; // Byte 36: 逐 Meshlet 视锥剔除数
    uint32_t MeshletsConeCulled = 0;    // Byte 40: 逐 Meshlet 背面法线圆锥剔除数
    uint32_t MeshletsHiZCulled = 0;     // Byte 44: 逐 Meshlet Hi-Z 遮挡剔除数
    uint32_t MeshletsEmitted = 0;       // Byte 48: 最终派发至 HW/SW 光栅化的存活 Meshlet 总数
    uint32_t Padding0 = 0;              // Byte 52
    uint32_t Padding1 = 0;              // Byte 56
    uint32_t Padding2 = 0;              // Byte 60
    uint32_t LodDrawnCounts[MAX_LOD_LEVELS] = { 0, 0, 0, 0 }; // Bytes 64..79: LOD0..LOD3 实际绘制实例数
    uint32_t HwMeshlets = 0;            // Byte 80: 路由至硬件 Mesh Shader 光栅化的 Meshlet 数
    uint32_t SwMeshlets = 0;            // Byte 84: 路由至计算软件光栅化器的 Meshlet 数
    uint32_t SwTrianglesRasterized = 0; // Byte 88: 软件光栅化器实际光栅化的三角形数
    uint32_t HybridPad0 = 0;            // Byte 92
};
static_assert(sizeof(FGpuCullStats) == 96, "FGpuCullStats 必须严格为 96 字节");
static_assert(offsetof(FGpuCullStats, Phase2DrawnInstances) == 20, "FGpuCullStats::Phase2DrawnInstances 偏移必须为 20");
static_assert(offsetof(FGpuCullStats, MeshletsTotal) == 32, "FGpuCullStats::MeshletsTotal 偏移必须为 32");
static_assert(offsetof(FGpuCullStats, MeshletsEmitted) == 48, "FGpuCullStats::MeshletsEmitted 偏移必须为 48");
static_assert(offsetof(FGpuCullStats, LodDrawnCounts) == 64, "FGpuCullStats::LodDrawnCounts 偏移必须为 64");
static_assert(offsetof(FGpuCullStats, HwMeshlets) == 80, "FGpuCullStats::HwMeshlets 偏移必须为 80");
static_assert(offsetof(FGpuCullStats, SwMeshlets) == 84, "FGpuCullStats::SwMeshlets 偏移必须为 84");
static_assert(offsetof(FGpuCullStats, SwTrianglesRasterized) == 88, "FGpuCullStats::SwTrianglesRasterized 偏移必须为 88");

// 天空大气与全局光照控制标志位
constexpr uint32_t SKY_FLAG_ENABLE_ATMOSPHERE = 1U << 0;
constexpr uint32_t GI_FLAG_ENABLE_GI          = 1U << 0;

struct FGpuShadowData;
struct FGpuSkyAtmosphereData;
struct FGpuRadianceCacheData;

// =============================================================================
// FGpuFrameData: 严格 672 字节、16 字节对齐的每帧相机/光照/时序重投影/Hi-Z/CSM/LOD/大气/GI 参数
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
//   Bytes [608..623]: TGpuPtr<FGpuShadowData> ShadowDataAddr + uint2 ShadowPad
//   Bytes [624..639]: float4 LodParams (PixelErrorThreshold, bEnableLod, ShadowSubTexelMin, bEnableShadowSubTexelCull)
//   Bytes [640..655]: TGpuPtr<FGpuSkyAtmosphereData> SkyDataAddr + uint2(SkyFlags, SkyPad0)
//   Bytes [656..671]: TGpuPtr<FGpuRadianceCacheData> RadianceCacheAddr + uint2(ShadowMode, GiFlags)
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
    uint32_t RtShadowAoTexId = 0; // Byte 600: Stage 19 RTX 40 RayQuery Shadow+RTAO 纹理 Bindless Set 1 槽位
    uint32_t RtFlags = 0;         // Byte 604: bit 0 = bRtShadowAoValid
    TGpuPtr<FGpuShadowData> ShadowDataAddr;
    uint32_t ShadowPad0 = 0;
    uint32_t ShadowPad1 = 0;
    glm::vec4 LodParams = glm::vec4(1.25f, 1.0f, 2.0f, 1.0f);
    TGpuPtr<FGpuSkyAtmosphereData> SkyDataAddr;
    uint32_t SkyFlags = 0;
    uint32_t SkyPad0 = 0;
    TGpuPtr<FGpuRadianceCacheData> RadianceCacheAddr;
    uint32_t ShadowMode = 2; // 0=CSM, 1=SDF, 2=Hybrid
    uint32_t GiFlags = GI_FLAG_ENABLE_GI;
};
static_assert(sizeof(FGpuFrameData) == 672, "FGpuFrameData 必须严格为 672 字节以匹配 HLSL");
static_assert(offsetof(FGpuFrameData, PrevViewMatrix) == 256, "FGpuFrameData::PrevViewMatrix 偏移必须为 256");
static_assert(offsetof(FGpuFrameData, PrevProjMatrix) == 320, "FGpuFrameData::PrevProjMatrix 偏移必须为 320");
static_assert(offsetof(FGpuFrameData, CameraPosTime) == 384, "FGpuFrameData::CameraPosTime 偏移必须为 384");
static_assert(offsetof(FGpuFrameData, CameraNearFarHiZ) == 464, "FGpuFrameData::CameraNearFarHiZ 偏移必须为 464");
static_assert(offsetof(FGpuFrameData, FrustumPlanes) == 480, "FGpuFrameData::FrustumPlanes 偏移必须为 480");
static_assert(offsetof(FGpuFrameData, HiZMipCount) == 592, "FGpuFrameData::HiZMipCount 偏移必须为 592");
static_assert(offsetof(FGpuFrameData, ShadowDataAddr) == 608, "FGpuFrameData::ShadowDataAddr 偏移必须为 608");
static_assert(offsetof(FGpuFrameData, LodParams) == 624, "FGpuFrameData::LodParams 偏移必须为 624");
static_assert(offsetof(FGpuFrameData, SkyDataAddr) == 640, "FGpuFrameData::SkyDataAddr 偏移必须为 640");
static_assert(offsetof(FGpuFrameData, SkyFlags) == 648, "FGpuFrameData::SkyFlags 偏移必须为 648");
static_assert(offsetof(FGpuFrameData, RadianceCacheAddr) == 656, "FGpuFrameData::RadianceCacheAddr 偏移必须为 656");
static_assert(offsetof(FGpuFrameData, ShadowMode) == 664, "FGpuFrameData::ShadowMode 偏移必须为 664");
static_assert(offsetof(FGpuFrameData, GiFlags) == 668, "FGpuFrameData::GiFlags 偏移必须为 668");

// =============================================================================
// FMeshBatchHelperPushConstants: MeshBatchHelpers.hlsl 3 个轻量 Compute 核共享推送常量 (严格 104 字节 <= 128 B)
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
    TGpuPtr<FDrawMeshTasksIndirectCommand> Phase1TaskCmdAddr; // Byte 72: CSPrepareFrame 重置 Phase 1 Task 间接命令
    TGpuPtr<FDrawMeshTasksIndirectCommand> Phase2TaskCmdAddr; // Byte 80: CSPrepareFrame 重置 Phase 2 Task 间接命令
    TGpuPtr<FDispatchIndirectCommand> Phase1SwCmdAddr;        // Byte 88: CSPrepareFrame 重置 Phase 1 SW 光栅化间接命令
    TGpuPtr<FDispatchIndirectCommand> Phase2SwCmdAddr;        // Byte 96: CSPrepareFrame 重置 Phase 2 SW 光栅化间接命令
};
static_assert(sizeof(FMeshBatchHelperPushConstants) == 104, "FMeshBatchHelperPushConstants 必须严格为 104 字节");
static_assert(offsetof(FMeshBatchHelperPushConstants, Phase1TaskCmdAddr) == 72, "Phase1TaskCmdAddr 偏移必须为 72");
static_assert(offsetof(FMeshBatchHelperPushConstants, Phase1SwCmdAddr) == 88, "Phase1SwCmdAddr 偏移必须为 88");

// =============================================================================
// FTwoPhaseCullPushConstants: Two-Phase Hi-Z 剔除推送常量 (严格 80 字节 <= 128 B)
//   支持 Indirect Mesh-Batched 合批模式与 Hardware Mesh Shader Task Work 生成模式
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
    TGpuPtr<FTaskWorkItem> TaskWorkBufferAddr;    // Byte 64: Mesh Shader 模式输出 TaskWorkItem[]
    uint32_t TaskCmdBufBindlessId = 0;            // Byte 72: Set 3 RWByteAddressBuffer (Phase1/2TaskCmdBuf)
    uint32_t bEmitTaskWork = 0;                   // Byte 76: 0 = Indirect 模式, 1 = Mesh Shader 模式
};
static_assert(sizeof(FTwoPhaseCullPushConstants) == 80, "FTwoPhaseCullPushConstants 必须严格为 80 字节");
static_assert(offsetof(FTwoPhaseCullPushConstants, TaskWorkBufferAddr) == 64, "TaskWorkBufferAddr 偏移必须为 64");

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
// FMeshletPbrPushConstants: 硬件 Mesh Shader + 动态 HW/SW 混合路由推送常量 (严格 112 字节 <= 128 B)
// =============================================================================
struct FMeshletPbrPushConstants
{
    TGpuPtr<FVertex> VertexBufferAddr;             // Byte   0
    TGpuPtr<FGpuFrameData> FrameDataAddr;          // Byte   8
    TGpuPtr<FGpuInstanceData> InstanceBufferAddr;  // Byte  16
    TGpuPtr<FGpuMaterialData> MaterialBufferAddr;  // Byte  24
    TGpuPtr<FGpuMeshlet> MeshletBufferAddr;        // Byte  32
    TGpuPtr<uint32_t> MeshletVertexBufferAddr;     // Byte  40
    TGpuPtr<uint32_t> MeshletTriangleBufferAddr;   // Byte  48
    TGpuPtr<FTaskWorkItem> TaskWorkBufferAddr;     // Byte  56
    uint32_t StatsBufferBindlessId = 0;            // Byte  64
    uint32_t HiZTexBindlessId = 0;                 // Byte  68
    uint32_t HiZSamplerBindlessId = 0;             // Byte  72
    uint32_t PassPhase = 1;                        // Byte  76: 1 = Phase 1, 2 = Phase 2
    uint32_t VizMode = 0;                          // Byte  80: 0..7
    uint32_t MeshletCullFlags = 0;                 // Byte  84: MESHLET_CULL_FLAG_*
    TGpuPtr<FSwRasterWorkItem> SwWorkBufferAddr;   // Byte  88: SW 光栅化工作项缓冲 BDA 地址
    uint32_t SwCmdBufBindlessId = 0;               // Byte  96: Set 3 RWByteAddressBuffer (SwCmdBuf)
    float SwRasterThresholdPx = 16.0f;             // Byte 100: 小于此像素尺寸的 Meshlet 路由至 SW 光栅化
    uint32_t MaxSwWorkItems = 0;                   // Byte 104: SW 工作项容量上限（溢出自动安全回退 HW）
    uint32_t bEnableHybridRouting = 0;             // Byte 108: 0 = 纯 HW MeshShader, 1 = 动态 HW/SW 分流
};
static_assert(sizeof(FMeshletPbrPushConstants) == 112, "FMeshletPbrPushConstants 必须严格为 112 字节");
static_assert(offsetof(FMeshletPbrPushConstants, SwWorkBufferAddr) == 88, "SwWorkBufferAddr 偏移必须为 88");
static_assert(offsetof(FMeshletPbrPushConstants, bEnableHybridRouting) == 108, "bEnableHybridRouting 偏移必须为 108");

// =============================================================================
// FSwRasterizePushConstants: Stage 14 64-Bit 原子计算软件光栅化器推送常量 (严格 80 字节 <= 128 B)
// =============================================================================
struct FSwRasterizePushConstants
{
    TGpuPtr<FVertex> VertexBufferAddr;             // Byte  0
    TGpuPtr<FGpuFrameData> FrameDataAddr;          // Byte  8
    TGpuPtr<FGpuInstanceData> InstanceBufferAddr;  // Byte 16
    TGpuPtr<FGpuMeshlet> MeshletBufferAddr;        // Byte 24
    TGpuPtr<uint32_t> MeshletVertexBufferAddr;     // Byte 32
    TGpuPtr<uint32_t> MeshletTriangleBufferAddr;   // Byte 40
    TGpuPtr<FSwRasterWorkItem> SwWorkBufferAddr;   // Byte 48
    uint32_t SwVisBufBindlessId = 0;               // Byte 56: Set 3 RWStructuredBuffer<uint64_t>
    uint32_t StatsBufferBindlessId = 0;            // Byte 60: Set 3 RWByteAddressBuffer (CullStatsBuf)
    uint32_t ScreenWidth = 0;                      // Byte 64
    uint32_t ScreenHeight = 0;                     // Byte 68
    uint32_t MaxSwWorkItems = 0;                   // Byte 72
    uint32_t Pad0 = 0;                             // Byte 76
};
static_assert(sizeof(FSwRasterizePushConstants) == 80, "FSwRasterizePushConstants 必须严格为 80 字节");

// =============================================================================
// FHybridResolvePushConstants: Stage 14 SW->VisBuffer+Depth 合并 Pass 推送常量 (严格 24 字节 <= 128 B)
// =============================================================================
struct FHybridResolvePushConstants
{
    TGpuPtr<FSwRasterWorkItem> SwWorkBufferAddr;   // Byte  0
    uint32_t SwVisBufBindlessId = 0;               // Byte  8: Set 3 RWStructuredBuffer<uint64_t>
    uint32_t ScreenWidth = 0;                      // Byte 12
    uint32_t ScreenHeight = 0;                     // Byte 16
    uint32_t MaxSwWorkItems = 0;                   // Byte 20
};
static_assert(sizeof(FHybridResolvePushConstants) == 24, "FHybridResolvePushConstants 必须严格为 24 字节");

// =============================================================================
// FVisBufferShadePushConstants: 64-Bit Visibility Buffer 全屏延迟材质重建推送常量 (严格 88 字节 <= 128 B)
// =============================================================================
struct FVisBufferShadePushConstants
{
    TGpuPtr<FVertex> VertexBufferAddr;           // Byte  0
    TGpuPtr<uint32_t> IndexBufferAddr;           // Byte  8
    TGpuPtr<FGpuFrameData> FrameDataAddr;        // Byte 16
    TGpuPtr<FGpuInstanceData> InstanceBufferAddr;// Byte 24
    TGpuPtr<FGpuMaterialData> MaterialBufferAddr;// Byte 32
    TGpuPtr<FGpuMeshInfo> MeshInfoBufferAddr;    // Byte 40
    TGpuPtr<FGpuMeshlet> MeshletBufferAddr;      // Byte 48
    TGpuPtr<uint32_t> MeshletVertexBufferAddr;   // Byte 56
    TGpuPtr<uint32_t> MeshletTriangleBufferAddr; // Byte 64
    uint32_t VisBufferTexBindlessId = 0;         // Byte 72
    uint32_t VizMode = 0;                        // Byte 76: 0=Shaded, 1=Phase, 3=Meshlets, 4=VisBuffer
    uint32_t ScreenWidth = 0;                    // Byte 80
    uint32_t ScreenHeight = 0;                   // Byte 84
};
static_assert(sizeof(FVisBufferShadePushConstants) == 88, "FVisBufferShadePushConstants 必须严格为 88 字节");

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
    const std::vector<FGpuInstanceData>& GetCpuInstances() const { return CpuInstances; }
    uint32_t GetMeshCount() const { return MeshCount; }
    uint32_t GetBaseMeshCount() const { return BaseMeshCount; }
    uint32_t GetVisibleIdCapacity() const { return VisibleIdCapacity; }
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

    // 硬件 Mesh Shader Task Work 与间接任务命令缓冲访问器
    FRHIBuffer* GetPhase1TaskWorkBuffer(uint32_t InFrameSlot) const { return Phase1TaskWorkBuffers[InFrameSlot].GetBuffer(); }
    TGpuPtr<FTaskWorkItem> GetPhase1TaskWorkBufferPtr(uint32_t InFrameSlot) const { return Phase1TaskWorkBuffers[InFrameSlot].GetGpuPtr(); }
    FRHIBuffer* GetPhase2TaskWorkBuffer(uint32_t InFrameSlot) const { return Phase2TaskWorkBuffers[InFrameSlot].GetBuffer(); }
    TGpuPtr<FTaskWorkItem> GetPhase2TaskWorkBufferPtr(uint32_t InFrameSlot) const { return Phase2TaskWorkBuffers[InFrameSlot].GetGpuPtr(); }

    FRHIBuffer* GetPhase1TaskCmdBuffer(uint32_t InFrameSlot) const { return Phase1TaskCmdBuffers[InFrameSlot].GetBuffer(); }
    TGpuPtr<FDrawMeshTasksIndirectCommand> GetPhase1TaskCmdBufferPtr(uint32_t InFrameSlot) const { return Phase1TaskCmdBuffers[InFrameSlot].GetGpuPtr(); }
    uint32_t GetPhase1TaskCmdBindlessId(uint32_t InFrameSlot) const { return Phase1TaskCmdBindlessIds[InFrameSlot]; }

    FRHIBuffer* GetPhase2TaskCmdBuffer(uint32_t InFrameSlot) const { return Phase2TaskCmdBuffers[InFrameSlot].GetBuffer(); }
    TGpuPtr<FDrawMeshTasksIndirectCommand> GetPhase2TaskCmdBufferPtr(uint32_t InFrameSlot) const { return Phase2TaskCmdBuffers[InFrameSlot].GetGpuPtr(); }
    uint32_t GetPhase2TaskCmdBindlessId(uint32_t InFrameSlot) const { return Phase2TaskCmdBindlessIds[InFrameSlot]; }

    uint32_t GetMaxTaskWorkItems() const { return MaxTaskWorkItems; }

    // Stage 14 计算软件光栅化器 Work 队列与 VkDispatchIndirectCommand 访问器
    FRHIBuffer* GetPhase1SwWorkBuffer(uint32_t InFrameSlot) const { return Phase1SwWorkBuffers[InFrameSlot].GetBuffer(); }
    TGpuPtr<FSwRasterWorkItem> GetPhase1SwWorkBufferPtr(uint32_t InFrameSlot) const { return Phase1SwWorkBuffers[InFrameSlot].GetGpuPtr(); }
    FRHIBuffer* GetPhase2SwWorkBuffer(uint32_t InFrameSlot) const { return Phase2SwWorkBuffers[InFrameSlot].GetBuffer(); }
    TGpuPtr<FSwRasterWorkItem> GetPhase2SwWorkBufferPtr(uint32_t InFrameSlot) const { return Phase2SwWorkBuffers[InFrameSlot].GetGpuPtr(); }

    FRHIBuffer* GetPhase1SwCmdBuffer(uint32_t InFrameSlot) const { return Phase1SwCmdBuffers[InFrameSlot].GetBuffer(); }
    TGpuPtr<FDispatchIndirectCommand> GetPhase1SwCmdBufferPtr(uint32_t InFrameSlot) const { return Phase1SwCmdBuffers[InFrameSlot].GetGpuPtr(); }
    uint32_t GetPhase1SwCmdBindlessId(uint32_t InFrameSlot) const { return Phase1SwCmdBindlessIds[InFrameSlot]; }

    FRHIBuffer* GetPhase2SwCmdBuffer(uint32_t InFrameSlot) const { return Phase2SwCmdBuffers[InFrameSlot].GetBuffer(); }
    TGpuPtr<FDispatchIndirectCommand> GetPhase2SwCmdBufferPtr(uint32_t InFrameSlot) const { return Phase2SwCmdBuffers[InFrameSlot].GetGpuPtr(); }
    uint32_t GetPhase2SwCmdBindlessId(uint32_t InFrameSlot) const { return Phase2SwCmdBindlessIds[InFrameSlot]; }

    uint32_t GetMaxSwWorkItems() const { return MaxSwWorkItems; }

    // 静态辅助：根据局部包围球与模型矩阵精确计算保守世界空间包围球
    static glm::vec4 ComputeWorldBoundingSphere(const glm::vec4& InLocalSphere, const glm::mat4& InModelMatrix);

private:
    std::vector<FGpuInstanceData> CpuInstances;
    uint32_t MeshCount = 0;
    uint32_t BaseMeshCount = 0;
    uint32_t VisibleIdCapacity = 0;
    uint32_t OccluderCount = 0;
    uint32_t MaxTaskWorkItems = 0;
    uint32_t MaxSwWorkItems = 0;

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

    // 硬件 Mesh Shader 逐帧 Task Work 队列与 VkDrawMeshTasksIndirectCommandEXT 缓冲
    std::array<TGpuBuffer<FTaskWorkItem>, MAX_FRAMES_IN_FLIGHT> Phase1TaskWorkBuffers;
    std::array<TGpuBuffer<FTaskWorkItem>, MAX_FRAMES_IN_FLIGHT> Phase2TaskWorkBuffers;
    std::array<TGpuBuffer<FDrawMeshTasksIndirectCommand>, MAX_FRAMES_IN_FLIGHT> Phase1TaskCmdBuffers;
    std::array<TGpuBuffer<FDrawMeshTasksIndirectCommand>, MAX_FRAMES_IN_FLIGHT> Phase2TaskCmdBuffers;
    std::array<uint32_t, MAX_FRAMES_IN_FLIGHT> Phase1TaskCmdBindlessIds{};
    std::array<uint32_t, MAX_FRAMES_IN_FLIGHT> Phase2TaskCmdBindlessIds{};

    // Stage 14 计算软件光栅化器逐帧 Work 队列与 VkDispatchIndirectCommand 缓冲
    std::array<TGpuBuffer<FSwRasterWorkItem>, MAX_FRAMES_IN_FLIGHT> Phase1SwWorkBuffers;
    std::array<TGpuBuffer<FSwRasterWorkItem>, MAX_FRAMES_IN_FLIGHT> Phase2SwWorkBuffers;
    std::array<TGpuBuffer<FDispatchIndirectCommand>, MAX_FRAMES_IN_FLIGHT> Phase1SwCmdBuffers;
    std::array<TGpuBuffer<FDispatchIndirectCommand>, MAX_FRAMES_IN_FLIGHT> Phase2SwCmdBuffers;
    std::array<uint32_t, MAX_FRAMES_IN_FLIGHT> Phase1SwCmdBindlessIds{};
    std::array<uint32_t, MAX_FRAMES_IN_FLIGHT> Phase2SwCmdBindlessIds{};

    // GPU 驱动的 Post-Frame Hi-Z 条件间接调度命令缓冲 (16 条 VkDispatchIndirectCommand)
    std::array<TGpuBuffer<FDispatchIndirectCommand>, MAX_FRAMES_IN_FLIGHT> PostHiZDispatchBuffers;

    std::array<TGpuBuffer<uint32_t>, MAX_FRAMES_IN_FLIGHT> Phase1VisibleIdBuffers;
    std::array<TGpuBuffer<uint32_t>, MAX_FRAMES_IN_FLIGHT> Phase2VisibleIdBuffers;
    std::array<TGpuBuffer<uint32_t>, MAX_FRAMES_IN_FLIGHT> VisibilityStateBuffers;
    std::array<TGpuBuffer<FGpuCullStats>, MAX_FRAMES_IN_FLIGHT> CullStatsBuffers;
    std::array<uint32_t, MAX_FRAMES_IN_FLIGHT> CullStatsBindlessIds{};
    std::array<std::unique_ptr<FRHIBuffer>, MAX_FRAMES_IN_FLIGHT> CullStatsReadbackBuffers;
};
