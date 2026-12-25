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
// FGpuSdfMeshMeta: 严格 64 字节、16 字节对齐的逐 BaseMesh 局部 32^3 SDF 描述符
// =============================================================================
struct alignas(16) FGpuSdfMeshMeta
{
    glm::vec3 SdfBoundsMin = glm::vec3(0.0f);  // Byte  0..11
    uint32_t SdfOffset = 0;                    // Byte 12..15 (LocalSdfBuffer 中 float 偏移)
    glm::vec3 SdfBoundsMax = glm::vec3(0.0f);  // Byte 16..27
    uint32_t SdfResolution = 32;               // Byte 28..31
    glm::vec3 MeshBoundsMin = glm::vec3(0.0f); // Byte 32..43 (紧密未外扩网格局部 AABB)
    uint32_t Flags = 0;                        // Byte 44..47
    glm::vec3 MeshBoundsMax = glm::vec3(0.0f); // Byte 48..59
    uint32_t Pad0 = 0;                         // Byte 60..63
};
static_assert(sizeof(FGpuSdfMeshMeta) == 64, "FGpuSdfMeshMeta 必须严格为 64 字节以匹配 HLSL");
static_assert(offsetof(FGpuSdfMeshMeta, SdfOffset) == 12, "SdfOffset 偏移必须为 12");
static_assert(offsetof(FGpuSdfMeshMeta, SdfBoundsMax) == 16, "SdfBoundsMax 偏移必须为 16");
static_assert(offsetof(FGpuSdfMeshMeta, MeshBoundsMin) == 32, "MeshBoundsMin 偏移必须为 32");
static_assert(offsetof(FGpuSdfMeshMeta, Flags) == 44, "Flags 偏移必须为 44");

// =============================================================================
// FGpuGlobalSdfClipmapDesc: 严格 48 字节、16 字节对齐的单级 Clipmap 空间描述
// =============================================================================
struct alignas(16) FGpuGlobalSdfClipmapDesc
{
    glm::vec4 OriginAndVoxelSize = glm::vec4(0.0f); // xyz = 世界原点, w = VoxelSize
    glm::vec4 ExtentAndMargin = glm::vec4(0.0f);    // xyz = Dim * VoxelSize, w = InfluenceMargin
    uint32_t DimX = 128;
    uint32_t DimY = 64;
    uint32_t DimZ = 128;
    uint32_t BufferBindlessId = 0;                  // Set 3 RWStructuredBuffer<uint> 槽位
};
static_assert(sizeof(FGpuGlobalSdfClipmapDesc) == 48, "FGpuGlobalSdfClipmapDesc 必须严格为 48 字节以匹配 HLSL");

// =============================================================================
// FGpuGlobalSdfData: 严格 256 字节、16 字节对齐的全局 3-Clipmap SDF + 粗粒度 Albedo 体积参数缓冲
//   - 与 shaders/SdfCommon.hlsli 逐字节对齐，供 GlobalSdf / SdfDebug / SWRT 阴影 / Radiance Cache 共享读取
// =============================================================================
struct alignas(16) FGpuGlobalSdfData
{
    std::array<FGpuGlobalSdfClipmapDesc, 3> Clipmaps{};                      // Byte   0..143
    glm::mat4 InvViewProjMatrix = glm::mat4(1.0f);                           // Byte 144..207
    glm::vec4 CameraPosAndMaxDist = glm::vec4(0.0f, 0.0f, 0.0f, 220.0f);     // Byte 208..223
    glm::vec4 SunDirAndEncoding = glm::vec4(0.5f, 0.8f, 0.3f, 0.0f);         // Byte 224..239 (w = asfloat(EncodingMode))
    uint32_t AlbedoVolumeBindlessId = 0;                                     // Byte 240..243 (Set 3 64x32x64 RWStructuredBuffer<uint>)
    uint32_t AlbedoDimX = 64;                                                // Byte 244..247
    uint32_t AlbedoDimY = 32;                                                // Byte 248..251
    uint32_t AlbedoDimZ = 64;                                                // Byte 252..255
};
static_assert(sizeof(FGpuGlobalSdfData) == 256, "FGpuGlobalSdfData 必须严格为 256 字节以匹配 HLSL");
static_assert(offsetof(FGpuGlobalSdfData, InvViewProjMatrix) == 144, "InvViewProjMatrix 偏移必须为 144");
static_assert(offsetof(FGpuGlobalSdfData, CameraPosAndMaxDist) == 208, "CameraPosAndMaxDist 偏移必须为 208");
static_assert(offsetof(FGpuGlobalSdfData, SunDirAndEncoding) == 224, "SunDirAndEncoding 偏移必须为 224");
static_assert(offsetof(FGpuGlobalSdfData, AlbedoVolumeBindlessId) == 240, "AlbedoVolumeBindlessId 偏移必须为 240");

// =============================================================================
// FGlobalSdfComposePushConstants: GlobalSdf.hlsl 3 个计算核共享推送常量 (严格 72 字节 <= 128B)
// =============================================================================
struct FGlobalSdfComposePushConstants
{
    TGpuPtr<FGpuGlobalSdfData> GlobalSdfDataAddr;   // Byte  0.. 7
    TGpuPtr<FGpuInstanceData> InstanceBufferAddr;   // Byte  8..15
    TGpuPtr<float> LocalSdfBufferAddr;              // Byte 16..23
    TGpuPtr<FGpuSdfMeshMeta> SdfMeshMetaBufferAddr; // Byte 24..31
    TGpuPtr<uint32_t> InstanceListBufferAddr;       // Byte 32..39
    TGpuPtr<FGpuMaterialData> MaterialBufferAddr;   // Byte 40..47
    uint32_t DispatchArgsBindlessId = 0;            // Byte 48..51
    uint32_t ClipmapIndex = 0;                      // Byte 52..55
    uint32_t InstanceCount = 0;                     // Byte 56..59
    uint32_t BaseMeshCount = 0;                     // Byte 60..63
    float MinInstanceRadius = 0.0f;                 // Byte 64..67
    uint32_t Pad0 = 0;                              // Byte 68..71
};
static_assert(sizeof(FGlobalSdfComposePushConstants) == 72, "FGlobalSdfComposePushConstants 必须严格为 72 字节");
static_assert(offsetof(FGlobalSdfComposePushConstants, MaterialBufferAddr) == 40, "MaterialBufferAddr 偏移必须为 40");

// =============================================================================
// FSdfDebugPushConstants: SdfDebug.hlsl 全屏 Sphere Tracing 调试推送常量 (严格 16 字节)
// =============================================================================
struct FSdfDebugPushConstants
{
    TGpuPtr<FGpuGlobalSdfData> GlobalSdfDataAddr; // Byte  0..7
    uint32_t ScreenWidth = 0;                     // Byte  8..11
    uint32_t ScreenHeight = 0;                    // Byte 12..15
};
static_assert(sizeof(FSdfDebugPushConstants) == 16, "FSdfDebugPushConstants 必须严格为 16 字节");

// =============================================================================
// FGlobalSdfClipmap: 全局 3 级嵌套 SDF Clipmap 合成与 Sphere Tracing 可视化子系统
//   - 3 x (128 x 64 x 128) uint32 RWStructuredBuffer (总显存 12 MB)，保序浮点原子 InterlockedMin
//   - Clipmap 0: 0.50m (64 x 32 x 64 m)
//   - Clipmap 1: 1.50m (192 x 96 x 192 m)
//   - Clipmap 2: 3.75m (480 x 240 x 480 m)
//   - 增量脏标记更新：相机未跨越对齐步长时稳态重建 0 次 (~0.000 ms)
// =============================================================================
class FGlobalSdfClipmap
{
public:
    static constexpr uint32_t CLIPMAP_COUNT = 3U;
    static constexpr uint32_t CLIPMAP_DIM_X = 128U;
    static constexpr uint32_t CLIPMAP_DIM_Y = 64U;
    static constexpr uint32_t CLIPMAP_DIM_Z = 128U;
    static constexpr uint32_t CLIPMAP_VOXEL_COUNT = CLIPMAP_DIM_X * CLIPMAP_DIM_Y * CLIPMAP_DIM_Z;

    // Stage 16: 粗粒度全局 Albedo 体积 (匹配 Clipmap 0 64x32x64m 范围, 体素 1.0m, 总计 512 KB)
    static constexpr uint32_t ALBEDO_DIM_X = 64U;
    static constexpr uint32_t ALBEDO_DIM_Y = 32U;
    static constexpr uint32_t ALBEDO_DIM_Z = 64U;
    static constexpr uint32_t ALBEDO_VOXEL_COUNT = ALBEDO_DIM_X * ALBEDO_DIM_Y * ALBEDO_DIM_Z;

    FGlobalSdfClipmap() = default;
    ~FGlobalSdfClipmap() = default;

    FGlobalSdfClipmap(const FGlobalSdfClipmap&) = delete;
    FGlobalSdfClipmap& operator=(const FGlobalSdfClipmap&) = delete;

    // 上传每基础网格 32^3 局部 SDF、分配 3-Clipmap 缓冲与编译合成/调试管线
    void Init(
        FRHIDevice& InDevice,
        const FGeometryPool& InGeometryPool,
        uint32_t InMaxInstanceCount,
        ERHIFormat InSwapchainFormat);

    // 显式释放全部 GPU 资源（须在 FRHIDevice::Destroy() 之前调用）
    void Release();

    // 强制下一帧重算全部 3 级 Clipmap
    void MarkAllDirty();

    // 根据相机位置对齐计算 3 级 Clipmap 原点、标记脏级联并更新当前帧槽 BDA 参数缓冲
    void UpdateFrameData(
        uint32_t InFrameSlot,
        const FCamera& InCamera,
        const glm::vec3& InSunDir,
        ERHIFormat InSwapchainFormat,
        bool bInHdr10Active);

    // 若存在脏 Clipmap，执行 3-Pass GPU 合成 (Clear -> Cull -> Splat) 并同步转入只读状态；返回本帧重建的 Clipmap 数
    uint32_t RecordUpdatePass(
        FRHICommandList* InCmdList,
        uint32_t InFrameSlot,
        const FGpuScene& InGpuScene,
        TGpuPtr<FGpuMaterialData> InMaterialBufferPtr);

    // 全屏 Sphere Tracing 调试可视化 Pass (--viz sdf / 快捷键 9)，直接写入交换链
    void RecordDebugPass(
        FRHICommandList* InCmdList,
        uint32_t InFrameSlot,
        FRHISwapchain* InSwapchain);

    TGpuPtr<FGpuGlobalSdfData> GetGlobalSdfDataPtr(uint32_t InFrameSlot) const
    {
        return GlobalSdfDataBuffers[InFrameSlot].GetGpuPtr();
    }

    uint32_t GetAlbedoVolumeBindlessId() const { return AlbedoVolumeBindlessId; }
    bool HasPendingRebuild() const { return bClipmapDirty[0] || bClipmapDirty[1] || bClipmapDirty[2]; }
    double GetAlbedoVolumeMemoryKb() const
    {
        return static_cast<double>(ALBEDO_VOXEL_COUNT * sizeof(uint32_t)) / 1024.0;
    }

    bool IsInitialized() const { return bIsInitialized; }
    uint32_t GetTotalRebuildCount() const { return TotalRebuildCount; }
    uint32_t GetLastFrameRebuiltClipmaps() const { return LastFrameRebuiltClipmaps; }
    double GetTotalMemoryMb() const
    {
        const double ClipBytes = static_cast<double>(CLIPMAP_COUNT) * static_cast<double>(CLIPMAP_VOXEL_COUNT) * sizeof(uint32_t);
        return ClipBytes / (1024.0 * 1024.0);
    }

private:
    void CreatePipelines(FRHIDevice& InDevice, ERHIFormat InSwapchainFormat);
    glm::vec3 ComputeSnappedOrigin(uint32_t InClipmapIdx, const glm::vec3& InCameraPos) const;

    static constexpr std::array<float, CLIPMAP_COUNT> VoxelSizes = { 0.50f, 1.50f, 3.75f };
    static constexpr std::array<float, CLIPMAP_COUNT> InfluenceMargins = { 2.00f, 5.00f, 12.00f };
    static constexpr std::array<float, CLIPMAP_COUNT> MinInstanceRadii = { 0.08f, 0.52f, 1.65f };

    bool bIsInitialized = false;
    uint32_t BaseMeshCount = 0;
    uint32_t MaxInstanceCount = 0;
    uint32_t TotalRebuildCount = 0;
    uint32_t LastFrameRebuiltClipmaps = 0;

    std::array<glm::vec3, CLIPMAP_COUNT> CurrentOrigins{};
    std::array<glm::vec3, CLIPMAP_COUNT> LastSnappedOrigins{};
    std::array<bool, CLIPMAP_COUNT> bHasOriginHistory{};
    std::array<bool, CLIPMAP_COUNT> bClipmapDirty{};

    // GPU 资源：3 x 4 MB Clipmap (Set 3) + 512 KB 粗粒度 Albedo 体积 (Set 3) + 640 KB 局部 SDF + 元数据 + 剔除队列 + 间接派发参数
    std::array<TGpuBuffer<uint32_t>, CLIPMAP_COUNT> ClipmapBuffers;
    std::array<uint32_t, CLIPMAP_COUNT> ClipmapBindlessIds{};
    std::array<ERHIResourceState, CLIPMAP_COUNT> ClipmapStates{};

    TGpuBuffer<uint32_t> AlbedoVolumeBuffer;
    uint32_t AlbedoVolumeBindlessId = 0;
    ERHIResourceState AlbedoVolumeState = ERHIResourceState::Undefined;

    TGpuBuffer<float> LocalSdfBuffer;
    TGpuBuffer<FGpuSdfMeshMeta> SdfMeshMetaBuffer;
    TGpuBuffer<uint32_t> InstanceListBuffer;
    ERHIResourceState InstanceListState = ERHIResourceState::Undefined;
    TGpuBuffer<FDispatchIndirectCommand> DispatchArgsBuffer;
    uint32_t DispatchArgsBindlessId = 0;
    ERHIResourceState DispatchArgsState = ERHIResourceState::Undefined;

    std::array<TGpuBuffer<FGpuGlobalSdfData>, MAX_FRAMES_IN_FLIGHT> GlobalSdfDataBuffers;

    // 3 条合成计算管线 + 1 条全屏 Sphere Tracing 调试图形管线
    std::unique_ptr<FRHIPipeline> ClearClipmapPipeline;
    std::unique_ptr<FRHIPipeline> CullInstancesPipeline;
    std::unique_ptr<FRHIPipeline> SplatInstancesPipeline;
    std::unique_ptr<FRHIPipeline> SdfDebugPipeline;
};
