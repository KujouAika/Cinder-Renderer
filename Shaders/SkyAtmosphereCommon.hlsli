// =============================================================================
// SkyAtmosphereCommon.hlsli - Hillaire (EGSR 2020) 物理天空大气公共数学与 LUT 映射库
//   - 严格匹配 C++ FGpuSkyAtmosphereData (256 字节, 16 字节对齐)
//   - 内部计算统一使用千米 (km) 单位，星球中心位于原点，+Y 为天顶方向
// =============================================================================

static const float SKY_PI = 3.14159265359;
static const float SKY_INV_4PI = 1.0 / (4.0 * 3.14159265359);

static const float2 TRANSMITTANCE_LUT_RES = float2(256.0, 64.0);
static const float2 MULTISCATTER_LUT_RES  = float2(32.0, 32.0);
static const float2 SKYVIEW_LUT_RES       = float2(192.0, 108.0);
static const float  AERIAL_GRID_SIZE      = 32.0;

// FGpuSkyAtmosphereData 字节偏移 (严格 256 字节)
static const uint64_t SKY_INV_VP_OFFSET      = 0ULL;
static const uint64_t SKY_RAYLEIGH_OFFSET    = 64ULL;  // xyz = sigmaS_R, w = H_R
static const uint64_t SKY_MIE_OFFSET         = 80ULL;  // x = sigmaS_M, y = sigmaE_M, z = H_M, w = g
static const uint64_t SKY_OZONE_OFFSET       = 96ULL;  // xyz = sigmaA_O, w = CenterKm
static const uint64_t SKY_GROUND_OFFSET      = 112ULL; // xyz = GroundAlbedo, w = OzoneHalfWidthKm
static const uint64_t SKY_SOLAR_OFFSET       = 128ULL; // xyz = SolarIrradiance, w = SunAngularRadiusRad
static const uint64_t SKY_PLANET_OFFSET      = 144ULL; // x = BotR, y = TopR, z = AerialMaxDistM, w = AerialDistScale
static const uint64_t SKY_CAMERA_OFFSET      = 160ULL; // xyz = WorldCamPos, w = CameraRadiusKm
static const uint64_t SKY_SUNDIR_OFFSET      = 176ULL; // xyz = SunDir, w = NearZ
static const uint64_t SKY_SCREEN_OFFSET      = 192ULL; // x = ScreenW, y = ScreenH, z = FarZ, w = VizMode
static const uint64_t SKY_LUT_TEX_OFFSET     = 208ULL; // x=Trans, y=Multi, z=SkyView, w=Aerial
static const uint64_t SKY_LUT_UAV_OFFSET     = 224ULL; // x=Trans, y=Multi, z=SkyView, w=Aerial
static const uint64_t SKY_SAMPLER_SCENE_OFF  = 240ULL; // x=LinearClamp, y=SkyWrap, z=DepthTex, w=HdrColorUav

struct FSkyAtmosphereParams
{
    float3 RayleighScattering;
    float  RayleighScaleHeight;
    float  MieScattering;
    float  MieExtinction;
    float  MieScaleHeight;
    float  MiePhaseG;
    float3 OzoneAbsorption;
    float  OzoneCenterKm;
    float3 GroundAlbedo;
    float  OzoneHalfWidthKm;
    float3 SolarIrradiance;
    float  SunAngularRadiusRad;
    float  BottomRadiusKm;
    float  TopRadiusKm;
    float  AerialMaxDistMeters;
    float  AerialDistScale;
    float3 CameraPosWorld;
    float  CameraRadiusKm;
    float3 SunDir;
    float  NearZ;
    float2 ScreenSize;
    float  FarZ;
    uint   VizMode;
    uint4  LutTexIds;
    uint4  LutUavIds;
    uint4  SamplerAndSceneIds;
};

FSkyAtmosphereParams LoadSkyParams(uint64_t SkyDataAddr)
{
    FSkyAtmosphereParams P;
    const float4 Ray   = vk::RawBufferLoad<float4>(SkyDataAddr + SKY_RAYLEIGH_OFFSET, 16);
    const float4 Mie   = vk::RawBufferLoad<float4>(SkyDataAddr + SKY_MIE_OFFSET,      16);
    const float4 Ozone = vk::RawBufferLoad<float4>(SkyDataAddr + SKY_OZONE_OFFSET,    16);
    const float4 Gnd   = vk::RawBufferLoad<float4>(SkyDataAddr + SKY_GROUND_OFFSET,   16);
    const float4 Solar = vk::RawBufferLoad<float4>(SkyDataAddr + SKY_SOLAR_OFFSET,    16);
    const float4 Plan  = vk::RawBufferLoad<float4>(SkyDataAddr + SKY_PLANET_OFFSET,   16);
    const float4 Cam   = vk::RawBufferLoad<float4>(SkyDataAddr + SKY_CAMERA_OFFSET,   16);
    const float4 Sun   = vk::RawBufferLoad<float4>(SkyDataAddr + SKY_SUNDIR_OFFSET,   16);
    const float4 Scr   = vk::RawBufferLoad<float4>(SkyDataAddr + SKY_SCREEN_OFFSET,   16);

    P.RayleighScattering  = Ray.xyz;
    P.RayleighScaleHeight = Ray.w;
    P.MieScattering       = Mie.x;
    P.MieExtinction       = Mie.y;
    P.MieScaleHeight      = Mie.z;
    P.MiePhaseG           = Mie.w;
    P.OzoneAbsorption     = Ozone.xyz;
    P.OzoneCenterKm       = Ozone.w;
    P.GroundAlbedo        = Gnd.xyz;
    P.OzoneHalfWidthKm    = Gnd.w;
    P.SolarIrradiance     = Solar.xyz;
    P.SunAngularRadiusRad = Solar.w;
    P.BottomRadiusKm      = Plan.x;
    P.TopRadiusKm         = Plan.y;
    P.AerialMaxDistMeters = Plan.z;
    P.AerialDistScale     = Plan.w;
    P.CameraPosWorld      = Cam.xyz;
    P.CameraRadiusKm      = Cam.w;
    P.SunDir              = normalize(Sun.xyz);
    P.NearZ               = Sun.w;
    P.ScreenSize          = Scr.xy;
    P.FarZ                = Scr.z;
    P.VizMode             = uint(Scr.w + 0.5);
    P.LutTexIds           = vk::RawBufferLoad<uint4>(SkyDataAddr + SKY_LUT_TEX_OFFSET,    16);
    P.LutUavIds           = vk::RawBufferLoad<uint4>(SkyDataAddr + SKY_LUT_UAV_OFFSET,    16);
    P.SamplerAndSceneIds  = vk::RawBufferLoad<uint4>(SkyDataAddr + SKY_SAMPLER_SCENE_OFF, 16);
    return P;
}

float4 SkyLoadMulMat4(uint64_t MatrixAddr, float4 Vec)
{
    const float4 Col0 = vk::RawBufferLoad<float4>(MatrixAddr + 0ULL,  16);
    const float4 Col1 = vk::RawBufferLoad<float4>(MatrixAddr + 16ULL, 16);
    const float4 Col2 = vk::RawBufferLoad<float4>(MatrixAddr + 32ULL, 16);
    const float4 Col3 = vk::RawBufferLoad<float4>(MatrixAddr + 48ULL, 16);
    return Col0 * Vec.x + Col1 * Vec.y + Col2 * Vec.z + Col3 * Vec.w;
}

// 将 [0..1] 单位坐标映射至纹素中心区间，避免边界双线性采样钳位偏差
float2 FromUnitToSubUvs(float2 UV, float2 Resolution)
{
    return (UV + 0.5 / Resolution) * (Resolution / (Resolution + 1.0));
}

float2 FromSubUvsToUnit(float2 UV, float2 Resolution)
{
    return (UV - 0.5 / Resolution) * (Resolution / max(Resolution - 1.0, 1.0));
}

// 射线与原点球体相交：返回最近正向交点距离，无交点返回 -1.0
float RaySphereIntersectNearest(float3 Origin, float3 Dir, float Radius)
{
    const float B = dot(Origin, Dir);
    const float C = dot(Origin, Origin) - Radius * Radius;
    const float Disc = B * B - C;
    if (Disc < 0.0)
    {
        return -1.0;
    }
    const float SqrtDisc = sqrt(Disc);
    const float T0 = -B - SqrtDisc;
    const float T1 = -B + SqrtDisc;
    if (T0 >= 0.0)
    {
        return T0;
    }
    if (T1 >= 0.0)
    {
        return T1;
    }
    return -1.0;
}

// 瑞利相位函数
float RayleighPhase(float CosTheta)
{
    return (3.0 / (16.0 * SKY_PI)) * (1.0 + CosTheta * CosTheta);
}

// Cornette-Shanks 米氏相位函数（在保持物理归一化的同时呈现自然太阳光晕）
float MiePhaseCornetteShanks(float CosTheta, float G)
{
    const float G2 = G * G;
    const float Num = 3.0 * (1.0 - G2) * (1.0 + CosTheta * CosTheta);
    const float Den = (8.0 * SKY_PI) * (2.0 + G2) * pow(max(1.0 + G2 - 2.0 * G * CosTheta, 1e-4), 1.5);
    return Num / Den;
}

// 采样大气介质在高度 H (km) 处的散射与消光系数
struct FMediumSample
{
    float3 ScatteringRayleigh;
    float3 ScatteringMie;
    float3 ScatteringTotal;
    float3 ExtinctionTotal;
};

FMediumSample SampleAtmosphereMedium(float AltitudeKm, FSkyAtmosphereParams P)
{
    const float H = max(AltitudeKm, 0.0);
    const float DensityR = exp(-H / max(P.RayleighScaleHeight, 1e-3));
    const float DensityM = exp(-H / max(P.MieScaleHeight, 1e-3));
    const float DensityO = max(0.0, 1.0 - abs(H - P.OzoneCenterKm) / max(P.OzoneHalfWidthKm, 1e-3));

    FMediumSample M;
    M.ScatteringRayleigh = P.RayleighScattering * DensityR;
    M.ScatteringMie      = float3(P.MieScattering, P.MieScattering, P.MieScattering) * DensityM;
    M.ScatteringTotal    = M.ScatteringRayleigh + M.ScatteringMie;

    const float3 ExtinctionM = float3(P.MieExtinction, P.MieExtinction, P.MieExtinction) * DensityM;
    const float3 AbsorptionO = P.OzoneAbsorption * DensityO;
    M.ExtinctionTotal = M.ScatteringRayleigh + ExtinctionM + AbsorptionO;
    return M;
}

// =============================================================================
// Bruneton / Hillaire 非线性 TransmittanceLUT (r, mu) 参数化映射
// =============================================================================
void UvToTransmittanceRMu(float2 UV, float BotR, float TopR, out float OutR, out float OutMu)
{
    const float H = sqrt(max(TopR * TopR - BotR * BotR, 0.0));
    const float Rho = H * UV.y;
    OutR = sqrt(Rho * Rho + BotR * BotR);

    const float DMin = TopR - OutR;
    const float DMax = Rho + H;
    const float D = DMin + UV.x * (DMax - DMin);
    OutMu = (D <= 1e-5) ? 1.0 : clamp((H * H - Rho * Rho - D * D) / (2.0 * OutR * D), -1.0, 1.0);
}

float2 RMuToTransmittanceUv(float R, float Mu, float BotR, float TopR)
{
    const float H = sqrt(max(TopR * TopR - BotR * BotR, 0.0));
    const float Rho = sqrt(max(R * R - BotR * BotR, 0.0));

    const float Disc = R * R * (Mu * Mu - 1.0) + TopR * TopR;
    const float D = max(0.0, -R * Mu + sqrt(max(Disc, 0.0)));

    const float DMin = TopR - R;
    const float DMax = Rho + H;
    const float U = saturate((D - DMin) / max(DMax - DMin, 1e-5));
    const float V = saturate(Rho / max(H, 1e-5));
    return float2(U, V);
}

// =============================================================================
// Hillaire (EGSR 2020) Eq. 6-7 非线性地平线集中 SkyViewLUT 映射
//   U: 世界空间水平方位角 atan2(z, x) / (2*PI) + 0.5 (环绕无缝)
//   V: 以几何星球地平线 -Beta 为中心 (v=0.5) 的有符号平方根映射
// =============================================================================
float3 UvToSkyViewDir(float2 UV, float CameraRadiusKm, float BotR)
{
    const float Beta = acos(clamp(BotR / max(CameraRadiusKm, BotR), 0.0, 1.0));
    float Elev = 0.0;
    if (UV.y < 0.5)
    {
        const float Coord = 1.0 - 2.0 * UV.y;
        Elev = -Beta - Coord * Coord * (0.5 * SKY_PI - Beta);
    }
    else
    {
        const float Coord = 2.0 * UV.y - 1.0;
        Elev = -Beta + Coord * Coord * (0.5 * SKY_PI + Beta);
    }

    const float Phi = (UV.x - 0.5) * (2.0 * SKY_PI);
    const float CosElev = cos(Elev);
    return float3(CosElev * cos(Phi), sin(Elev), CosElev * sin(Phi));
}

float2 SkyViewDirToUv(float3 Dir, float CameraRadiusKm, float BotR)
{
    const float Beta = acos(clamp(BotR / max(CameraRadiusKm, BotR), 0.0, 1.0));
    const float Elev = asin(clamp(Dir.y, -1.0, 1.0));
    const float Phi = atan2(Dir.z, Dir.x);
    const float U = Phi / (2.0 * SKY_PI) + 0.5;

    const float HalfTexelV = 0.5 / SKYVIEW_LUT_RES.y;
    float V = 0.5;
    if (Elev < -Beta)
    {
        const float Coord = sqrt(saturate((-Beta - Elev) / max(0.5 * SKY_PI - Beta, 1e-5)));
        V = clamp(0.5 - 0.5 * Coord, HalfTexelV, 0.5 - HalfTexelV);
    }
    else
    {
        const float Coord = sqrt(saturate((Elev + Beta) / max(0.5 * SKY_PI + Beta, 1e-5)));
        V = clamp(0.5 + 0.5 * Coord, 0.5 + HalfTexelV, 1.0 - HalfTexelV);
    }
    return float2(U, V);
}
