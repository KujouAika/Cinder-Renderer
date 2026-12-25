#pragma once

#include "Core/Config.h"
#include "RHI/GpuPtr.h"
#include "RHI/RHICommandList.h"
#include "RHI/RHIDevice.h"
#include "RHI/RHIResources.h"
#include "Scene/Camera.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <glm/glm.hpp>

struct FGpuGlobalSdfData;
struct FGpuSkyAtmosphereData;

// =============================================================================
// EShadowMode: Stage 16/19 阴影模式 (CSM / SDF / Hybrid / RTX 40 RayQuery)
// =============================================================================
enum class EShadowMode : uint8_t
{
    Csm = 0,      // 3-Cascade 2048^2 CSM PCF 软阴影
    Sdf = 1,      // Global 3-Clipmap SDF SWRT Sphere Tracing 软阴影
    Hybrid = 2,   // 混合阴影 (< 26m CSM, 26..48m 平滑融合, >= 48m SDF 无缝延展)
    RayQuery = 3  // Stage 19 RTX 40 硬件 RayQuery 精确光追阴影 + RTAO
};

// =============================================================================
// FGpuRadianceProbe: 严格 64 字节、16 字节对齐的单个 3D Radiance Cache L1 SH 探针
//   - SH 基函数顺序: (L0, L1y, L1z, L1x)
//   - Meta: x = ValidWeight [0..1], y = MeanHitDist, z = InsideSolidFlag, w = Pad
// =============================================================================
struct alignas(16) FGpuRadianceProbe
{
    glm::vec4 ShR = glm::vec4(0.0f);  // Byte  0..15
    glm::vec4 ShG = glm::vec4(0.0f);  // Byte 16..31
    glm::vec4 ShB = glm::vec4(0.0f);  // Byte 32..47
    glm::vec4 Meta = glm::vec4(0.0f); // Byte 48..63
};
static_assert(sizeof(FGpuRadianceProbe) == 64, "FGpuRadianceProbe 必须严格为 64 字节以匹配 HLSL");

// =============================================================================
// FGpuRadianceCacheData: 严格 128 字节、16 字节对齐的 3D Radiance Cache BDA 参数缓冲
//   - 同时汇聚 SdfDataAddr 与 SkyDataAddr，使 BindlessPbr / MeshletPbr / VisBufferShade
//     仅通过 FGpuFrameData::RadianceCacheAddr 单指针即可共享访问 SDF、SkyLUT 与探针缓冲
// =============================================================================
struct alignas(16) FGpuRadianceCacheData
{
    glm::vec4 GridOriginAndSpacing = glm::vec4(0.0f, 1.5f, 0.0f, 3.0f);     // Byte   0.. 15
    uint32_t GridDimX = 16;                                                  // Byte  16.. 19
    uint32_t GridDimY = 8;                                                   // Byte  20.. 23
    uint32_t GridDimZ = 16;                                                  // Byte  24.. 27
    uint32_t ProbeCount = 2048;                                              // Byte  28.. 31
    TGpuPtr<FGpuGlobalSdfData> SdfDataAddr;                                  // Byte  32.. 39
    TGpuPtr<FGpuSkyAtmosphereData> SkyDataAddr;                              // Byte  40.. 47
    glm::vec4 SunDirAndIntensity = glm::vec4(0.5f, 0.8f, 0.3f, 3.5f);        // Byte  48.. 63
    glm::vec4 SunColorAndGiIntensity = glm::vec4(1.0f, 0.96f, 0.88f, 1.0f);  // Byte  64.. 79
    uint32_t ProbeReadBindlessId = 0;                                        // Byte  80.. 83
    uint32_t ProbeWriteBindlessId = 0;                                       // Byte  84.. 87
    uint32_t FrameIndex = 0;                                                 // Byte  88.. 91
    float BlendAlpha = 1.0f;                                                 // Byte  92.. 95
    uint32_t AlbedoVolumeBindlessId = 0;                                     // Byte  96.. 99
    uint32_t bEnableGi = 1;                                                  // Byte 100..103
    uint32_t bEnableSkyLut = 1;                                              // Byte 104..107
    uint32_t Pad0 = 0;                                                       // Byte 108..111
    glm::vec4 SkyFallbackAndGroundLuma = glm::vec4(0.32f, 0.54f, 0.90f, 0.14f); // Byte 112..127
};
static_assert(sizeof(FGpuRadianceCacheData) == 128, "FGpuRadianceCacheData 必须严格为 128 字节以匹配 HLSL");
static_assert(offsetof(FGpuRadianceCacheData, SdfDataAddr) == 32, "SdfDataAddr 偏移必须为 32");
static_assert(offsetof(FGpuRadianceCacheData, SkyDataAddr) == 40, "SkyDataAddr 偏移必须为 40");
static_assert(offsetof(FGpuRadianceCacheData, ProbeReadBindlessId) == 80, "ProbeReadBindlessId 偏移必须为 80");
static_assert(offsetof(FGpuRadianceCacheData, AlbedoVolumeBindlessId) == 96, "AlbedoVolumeBindlessId 偏移必须为 96");
static_assert(offsetof(FGpuRadianceCacheData, SkyFallbackAndGroundLuma) == 112, "SkyFallbackAndGroundLuma 偏移必须为 112");

// =============================================================================
// FRadianceCachePushConstants: CSUpdateRadianceCache 推送常量 (严格 32 字节)
// =============================================================================
struct FRadianceCachePushConstants
{
    TGpuPtr<FGpuRadianceCacheData> RadianceCacheAddr; // Byte  0.. 7
    uint32_t ReadBufferBindlessId = 0;                // Byte  8..11
    uint32_t WriteBufferBindlessId = 0;               // Byte 12..15
    uint32_t SampleSeed = 0;                          // Byte 16..19
    float BlendAlpha = 1.0f;                          // Byte 20..23
    uint32_t bHasValidHistory = 0;                    // Byte 24..27
    uint32_t Pad0 = 0;                                // Byte 28..31
};
static_assert(sizeof(FRadianceCachePushConstants) == 32, "FRadianceCachePushConstants 必须严格为 32 字节");

// =============================================================================
// FRadianceCache: Lumen 风格 3D 世界空间 L1 SH 辐射度缓存子系统
//   - 16 x 8 x 16 = 2,048 探针，间距 3.0m (覆盖 48 x 24 x 48 m)，每探针 64B，单缓冲 128 KB
//   - 双缓冲 Ping-Pong (ProbeBuffers[2]) 严格 Sync2 读写隔离
//   - 冷启动/原点跳变/太阳角突变时自动执行 4 次低差异抖动累加子通道 (128 射线 + 多弹射收敛)
//   - 稳态每帧仅 1 次 Dispatch (2048, 1, 1) x 32 射线 + EMA 时序滤波 (~0.10 ms)
// =============================================================================
class FRadianceCache
{
public:
    static constexpr uint32_t GRID_DIM_X = 16U;
    static constexpr uint32_t GRID_DIM_Y = 8U;
    static constexpr uint32_t GRID_DIM_Z = 16U;
    static constexpr uint32_t PROBE_COUNT = GRID_DIM_X * GRID_DIM_Y * GRID_DIM_Z;
    static constexpr float PROBE_SPACING = 3.0f;
    static constexpr uint32_t COLD_WARMUP_SUBPASSES = 4U;

    FRadianceCache() = default;
    ~FRadianceCache() = default;

    FRadianceCache(const FRadianceCache&) = delete;
    FRadianceCache& operator=(const FRadianceCache&) = delete;

    // 分配双缓冲 ProbeBuffers[2] (2 x 128 KB)、每帧槽 BDA 参数缓冲并编译计算管线
    void Init(FRHIDevice& InDevice);

    // 显式释放全部 GPU 资源（须在 FRHIDevice::Destroy() 之前调用）
    void Release();

    // 强制下一帧重置历史并执行 4 次预热累加子通道
    void InvalidateHistory() { bHasHistory = false; }

    // 更新当前帧槽 FGpuRadianceCacheData 并规划本帧 Ping-Pong 更新策略
    void UpdateFrameData(
        uint32_t InFrameSlot,
        uint32_t InFrameIndex,
        const FCamera& InCamera,
        const glm::vec3& InSunDir,
        const glm::vec3& InSunColor,
        float InSunIntensity,
        const glm::vec3& InSkyFallbackColor,
        float InGroundFallbackLuma,
        float InGiIntensity,
        bool bInEnableGi,
        bool bInEnableSkyLut,
        TGpuPtr<FGpuGlobalSdfData> InSdfDataAddr,
        TGpuPtr<FGpuSkyAtmosphereData> InSkyDataAddr,
        uint32_t InAlbedoVolumeBindlessId);

    // 录制 CSUpdateRadianceCache 计算 Pass（含严格 Ping-Pong Sync2 屏障与 [RadianceCache] 时间戳）
    void RecordUpdatePass(
        FRHICommandList* InCmdList,
        uint32_t InFrameSlot);

    TGpuPtr<FGpuRadianceCacheData> GetRadianceCacheDataPtr(uint32_t InFrameSlot) const
    {
        return RadianceCacheDataBuffers[InFrameSlot].GetGpuPtr();
    }

    bool IsInitialized() const { return bIsInitialized; }
    double GetProbeBufferMemoryKb() const
    {
        return static_cast<double>(PROBE_COUNT * sizeof(FGpuRadianceProbe)) / 1024.0;
    }

private:
    glm::vec3 ComputeSnappedOrigin(const FCamera& InCamera) const;

    bool bIsInitialized = false;
    bool bHasHistory = false;
    bool bLastEnableSkyLut = true;
    glm::vec3 LastGridOrigin = glm::vec3(0.0f);
    glm::vec3 LastSunDir = glm::vec3(0.0f, 1.0f, 0.0f);

    // Ping-Pong 双探针缓冲与当前可读缓冲索引 (0 或 1)
    std::array<TGpuBuffer<FGpuRadianceProbe>, 2> ProbeBuffers;
    std::array<uint32_t, 2> ProbeBindlessIds{};
    std::array<ERHIResourceState, 2> ProbeStates{};
    uint32_t CurrentReadIdx = 0;

    // UpdateFrameData -> RecordUpdatePass 之间的本帧调度计划
    uint32_t PendingSubPassCount = 0;
    uint32_t PendingFrameIndex = 0;
    float PendingSteadyAlpha = 0.15f;
    bool bPendingReset = false;

    std::array<TGpuBuffer<FGpuRadianceCacheData>, MAX_FRAMES_IN_FLIGHT> RadianceCacheDataBuffers;
    std::unique_ptr<FRHIPipeline> UpdatePipeline;
};
