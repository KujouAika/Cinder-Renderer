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

// =============================================================================
// FGpuSkyAtmosphereData: Hillaire (EGSR 2020) 物理天空大气与空气透视 GPU 参数结构
//   严格 256 字节、16 字节对齐，全部字段与 shaders/SkyAtmosphereCommon.hlsli 逐字节对齐
//   Bytes [  0.. 63]: InvViewProjMatrix
//   Bytes [ 64.. 79]: RayleighScatteringAndHeight   (xyz = sigmaS_R [km^-1], w = H_R [km])
//   Bytes [ 80.. 95]: MieParams                     (x = sigmaS_M, y = sigmaE_M, z = H_M, w = PhaseG)
//   Bytes [ 96..111]: OzoneAbsorptionAndCenter      (xyz = sigmaA_O [km^-1], w = OzoneCenterKm)
//   Bytes [112..127]: GroundAlbedoAndOzoneHalfWidth (xyz = GroundAlbedo, w = OzoneHalfWidthKm)
//   Bytes [128..143]: SolarIrradianceAndRadius      (xyz = SolarIrradiance, w = SunAngularRadiusRad)
//   Bytes [144..159]: PlanetAndAerialParams         (x = BottomRadiusKm, y = TopRadiusKm, z = AerialMaxDistMeters, w = AerialDistScale)
//   Bytes [160..175]: CameraPosAndAltitudeKm        (xyz = WorldCamPos, w = CameraRadiusKm)
//   Bytes [176..191]: SunDirAndNearZ                (xyz = SunDir, w = CameraNearZ)
//   Bytes [192..207]: ScreenAndFarZ                 (x = ScreenW, y = ScreenH, z = CameraFarZ, w = VizMode)
//   Bytes [208..223]: LutSampledIds                 (Transmittance, MultiScatter, SkyView, Aerial)
//   Bytes [224..239]: LutStorageIds                 (Transmittance, MultiScatter, SkyView, Aerial)
//   Bytes [240..255]: SamplerAndSceneIds            (LinearClampSampler, SkyWrapSampler, DepthTexId, HdrColorUavId)
// =============================================================================
struct alignas(16) FGpuSkyAtmosphereData
{
    glm::mat4 InvViewProjMatrix = glm::mat4(1.0f);
    glm::vec4 RayleighScatteringAndHeight = glm::vec4(5.802e-3f, 13.558e-3f, 33.100e-3f, 8.0f);
    glm::vec4 MieParams = glm::vec4(3.996e-3f, 4.440e-3f, 1.2f, 0.80f);
    glm::vec4 OzoneAbsorptionAndCenter = glm::vec4(0.650e-3f, 1.881e-3f, 0.085e-3f, 25.0f);
    glm::vec4 GroundAlbedoAndOzoneHalfWidth = glm::vec4(0.30f, 0.30f, 0.30f, 15.0f);
    glm::vec4 SolarIrradianceAndRadius = glm::vec4(14.0f, 13.79f, 13.37f, 0.0115f);
    glm::vec4 PlanetAndAerialParams = glm::vec4(6360.0f, 6460.0f, 280.0f, 12.0f);
    glm::vec4 CameraPosAndAltitudeKm = glm::vec4(0.0f, 10.0f, 0.0f, 6360.01f);
    glm::vec4 SunDirAndNearZ = glm::vec4(0.55f, 0.78f, 0.42f, 0.1f);
    glm::vec4 ScreenAndFarZ = glm::vec4(1280.0f, 720.0f, 280.0f, 0.0f);
    uint32_t TransmittanceTexId = 0;
    uint32_t MultiScatterTexId = 0;
    uint32_t SkyViewTexId = 0;
    uint32_t AerialTexId = 0;
    uint32_t TransmittanceUavId = 0;
    uint32_t MultiScatterUavId = 0;
    uint32_t SkyViewUavId = 0;
    uint32_t AerialUavId = 0;
    uint32_t LinearClampSamplerId = 0;
    uint32_t SkyWrapSamplerId = 0;
    uint32_t DepthTexId = 0;
    uint32_t HdrColorUavId = 0;
};
static_assert(sizeof(FGpuSkyAtmosphereData) == 256, "FGpuSkyAtmosphereData 必须严格为 256 字节以匹配 HLSL");
static_assert(offsetof(FGpuSkyAtmosphereData, RayleighScatteringAndHeight) == 64, "RayleighScatteringAndHeight 偏移必须为 64");
static_assert(offsetof(FGpuSkyAtmosphereData, PlanetAndAerialParams) == 144, "PlanetAndAerialParams 偏移必须为 144");
static_assert(offsetof(FGpuSkyAtmosphereData, TransmittanceTexId) == 208, "TransmittanceTexId 偏移必须为 208");
static_assert(offsetof(FGpuSkyAtmosphereData, TransmittanceUavId) == 224, "TransmittanceUavId 偏移必须为 224");
static_assert(offsetof(FGpuSkyAtmosphereData, LinearClampSamplerId) == 240, "LinearClampSamplerId 偏移必须为 240");

// =============================================================================
// FSkyAtmospherePushConstants: SkyAtmosphere.hlsl 5 个计算核共享推送常量 (严格 16 字节)
// =============================================================================
struct FSkyAtmospherePushConstants
{
    TGpuPtr<FGpuSkyAtmosphereData> SkyDataAddr; // Byte  0..7
    uint32_t Param0 = 0;                        // Byte  8..11
    uint32_t Param1 = 0;                        // Byte 12..15
};
static_assert(sizeof(FSkyAtmospherePushConstants) == 16, "FSkyAtmospherePushConstants 必须严格为 16 字节");

// =============================================================================
// FSkyAtmosphere: Hillaire (EGSR 2020) LUT 驱动物理天空大气与 2D 平铺空气透视体积子系统
//   - TransmittanceLUT     (256 x 64,  R16G16B16A16_SFLOAT) 仅初始化/参数变更时预计算
//   - MultiScatteringLUT   ( 32 x 32,  R16G16B16A16_SFLOAT) 64 方向球面积分，仅静态预计算
//   - SkyViewLUT           (192 x 108, R16G16B16A16_SFLOAT) Hillaire 非线性地平线纬度映射，逐帧更新
//   - AerialPerspectiveLUT (1024 x 32, R16G16B16A16_SFLOAT) 32x32x32 Froxel 2D 水平平铺，逐帧更新
//   - CSSkyAerialComposite 全屏 Compute 合成天空穹顶/太阳圆盘与几何体空气透视至 HdrColorTexture
// =============================================================================
class FSkyAtmosphere
{
public:
    static constexpr uint32_t TRANSMITTANCE_WIDTH  = 256;
    static constexpr uint32_t TRANSMITTANCE_HEIGHT = 64;
    static constexpr uint32_t MULTISCATTER_SIZE    = 32;
    static constexpr uint32_t SKYVIEW_WIDTH        = 192;
    static constexpr uint32_t SKYVIEW_HEIGHT       = 108;
    static constexpr uint32_t AERIAL_GRID_SIZE     = 32;
    static constexpr uint32_t AERIAL_ATLAS_WIDTH   = AERIAL_GRID_SIZE * AERIAL_GRID_SIZE; // 1024
    static constexpr uint32_t AERIAL_ATLAS_HEIGHT  = AERIAL_GRID_SIZE;                    // 32

    FSkyAtmosphere() = default;
    ~FSkyAtmosphere() = default;

    FSkyAtmosphere(const FSkyAtmosphere&) = delete;
    FSkyAtmosphere& operator=(const FSkyAtmosphere&) = delete;

    // 初始化 4 张 LUT 纹理、采样器、5 条 Compute 管线与每帧槽参数缓冲
    void Init(FRHIDevice& InDevice);

    // 显式释放全部 GPU 资源（须在 FRHIDevice::Destroy() 之前调用）
    void Release();

    // 根据太阳仰角与方位角计算归一化世界空间太阳方向向量
    static glm::vec3 ComputeSunDirection(float InElevationDeg, float InAzimuthDeg);

    // 物理透射率 CPU 辅助求值：随太阳仰角自动推导直接太阳光色、强度、天空半球与地面反射 tint
    void ComputeSunAndSkyColors(
        const glm::vec3& InSunDir,
        glm::vec3& OutSunColor,
        float& OutSunIntensity,
        glm::vec3& OutSkyColor,
        glm::vec3& OutGroundColor) const;

    // 更新当前帧槽 FGpuSkyAtmosphereData BDA 参数缓冲
    void UpdateFrameData(
        uint32_t InFrameSlot,
        const FCamera& InCamera,
        const glm::vec3& InSunDir,
        uint32_t InScreenWidth,
        uint32_t InScreenHeight,
        uint32_t InVizMode,
        uint32_t InDepthTexBindlessSlot,
        uint32_t InHdrColorUavBindlessSlot);

    // Stage 16: 拆分 LUT 预计算/逐帧更新 Pass（须在 Radiance Cache GI 之前运行，确保首帧 SkyViewLUT 就绪）
    void RecordLutUpdatePass(
        FRHICommandList* InCmdList,
        uint32_t InFrameSlot);

    // 录制全屏天空穹顶、物理太阳圆盘与空气透视合成 Pass（含精确 Sync2 屏障与 [SkyAtmosphere] 时间戳）
    void RecordCompositePass(
        FRHICommandList* InCmdList,
        uint32_t InFrameSlot,
        FRHITexture* InDepthTexture,
        ERHIResourceState& InOutDepthState,
        FRHITexture* InHdrColorTexture,
        ERHIResourceState& InOutHdrColorState,
        uint32_t InScreenWidth,
        uint32_t InScreenHeight,
        bool bInManagedByRenderGraph = false);

    // 兼容聚合入口：依次录制 LUT 更新与全屏合成 Pass
    void RecordPass(
        FRHICommandList* InCmdList,
        uint32_t InFrameSlot,
        FRHITexture* InDepthTexture,
        ERHIResourceState& InOutDepthState,
        FRHITexture* InHdrColorTexture,
        ERHIResourceState& InOutHdrColorState,
        uint32_t InScreenWidth,
        uint32_t InScreenHeight);

    TGpuPtr<FGpuSkyAtmosphereData> GetSkyDataPtr(uint32_t InFrameSlot) const
    {
        return SkyDataBuffers[InFrameSlot].GetGpuPtr();
    }

    bool IsInitialized() const { return bIsInitialized; }
    bool AreStaticLutsDirty() const { return bStaticLutsDirty; }
    void MarkStaticLutsDirty() { bStaticLutsDirty = true; }

private:
    void CreatePipelines(FRHIDevice& InDevice);

    bool bIsInitialized = false;
    bool bStaticLutsDirty = true;

    // 物理大气常量（地球标准参数，单位 km / km^-1）
    float BottomRadiusKm = 6360.0f;
    float TopRadiusKm = 6460.0f;
    glm::vec3 RayleighScattering = glm::vec3(5.802e-3f, 13.558e-3f, 33.100e-3f);
    float RayleighScaleHeightKm = 8.0f;
    float MieScattering = 3.996e-3f;
    float MieExtinction = 4.440e-3f;
    float MieScaleHeightKm = 1.2f;
    float MiePhaseG = 0.80f;
    glm::vec3 OzoneAbsorption = glm::vec3(0.650e-3f, 1.881e-3f, 0.085e-3f);
    float OzoneCenterKm = 25.0f;
    float OzoneHalfWidthKm = 15.0f;
    glm::vec3 GroundAlbedo = glm::vec3(0.30f, 0.30f, 0.30f);
    glm::vec3 SolarIrradiance = glm::vec3(1.0f, 0.985f, 0.955f) * 14.0f;
    float SunAngularRadiusRad = glm::radians(0.68f);
    float AerialMaxDistMeters = 280.0f;
    float AerialDistScale = 12.0f;

    // 4 张 LUT 纹理与对应 Sync2 状态
    std::unique_ptr<FRHITexture> TransmittanceLut;
    std::unique_ptr<FRHITexture> MultiScatterLut;
    std::unique_ptr<FRHITexture> SkyViewLut;
    std::unique_ptr<FRHITexture> AerialLut;

    ERHIResourceState TransmittanceState = ERHIResourceState::Undefined;
    ERHIResourceState MultiScatterState = ERHIResourceState::Undefined;
    ERHIResourceState SkyViewState = ERHIResourceState::Undefined;
    ERHIResourceState AerialState = ERHIResourceState::Undefined;

    // Bindless 槽位（Set 1 Sampled + Set 2 Storage）
    uint32_t TransmittanceTexId = 0;
    uint32_t MultiScatterTexId = 0;
    uint32_t SkyViewTexId = 0;
    uint32_t AerialTexId = 0;

    uint32_t TransmittanceUavId = 0;
    uint32_t MultiScatterUavId = 0;
    uint32_t SkyViewUavId = 0;
    uint32_t AerialUavId = 0;

    // 线性采样器（ClampToEdge 用于 Transmittance/MultiScatter/Aerial；RepeatU+ClampV 用于 SkyView）
    std::unique_ptr<FRHISampler> LinearClampSampler;
    std::unique_ptr<FRHISampler> SkyWrapSampler;
    uint32_t LinearClampSamplerId = 0;
    uint32_t SkyWrapSamplerId = 0;

    // 5 条 Compute 管线
    std::unique_ptr<FRHIPipeline> TransmittancePipeline;
    std::unique_ptr<FRHIPipeline> MultiScatterPipeline;
    std::unique_ptr<FRHIPipeline> SkyViewPipeline;
    std::unique_ptr<FRHIPipeline> AerialPipeline;
    std::unique_ptr<FRHIPipeline> CompositePipeline;

    // 每帧槽 CPUToGPU BDA 参数缓冲
    std::array<TGpuBuffer<FGpuSkyAtmosphereData>, MAX_FRAMES_IN_FLIGHT> SkyDataBuffers;
};
