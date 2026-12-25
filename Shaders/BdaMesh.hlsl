// =============================================================================
// BdaMesh.hlsl - Stage 2 纯 Buffer Device Address (BDA) 3D 网格渲染着色器
//   - 零 Vertex Input Binding / 零 Descriptor Set
//   - 通过 64 位物理显存地址直接拉取 FVertex / FGpuFrameData / FGpuObjectData
//   - 基于物理的 Cook-Torrance GGX 方向光 + 半球环境光 + ACES Filmic 色调映射
// =============================================================================

static const float PI = 3.14159265359;

// 结构体字节步长（与 C++ static_assert 严格一致）
static const uint64_t VERTEX_STRIDE_BYTES = 48ULL;
static const uint64_t OBJECT_STRIDE_BYTES = 160ULL;

// FGpuFrameData 字节偏移
static const uint64_t FRAME_VIEWPROJ_OFFSET = 128ULL;
static const uint64_t FRAME_CAMPOS_OFFSET   = 192ULL;
static const uint64_t FRAME_SUNDIR_OFFSET   = 208ULL;
static const uint64_t FRAME_SUNCOLOR_OFFSET = 224ULL;
static const uint64_t FRAME_SKYCOLOR_OFFSET = 240ULL;
static const uint64_t FRAME_GNDCOLOR_OFFSET = 256ULL;

// FGpuObjectData 字节偏移
static const uint64_t OBJ_MODEL_OFFSET      = 0ULL;
static const uint64_t OBJ_NORMAL_OFFSET     = 64ULL;
static const uint64_t OBJ_BASECOLOR_OFFSET  = 128ULL;
static const uint64_t OBJ_MATPARAMS_OFFSET  = 144ULL;

struct FBdaPushConstants
{
    uint64_t VertexBufferAddr;
    uint64_t FrameDataAddr;
    uint64_t ObjectBufferAddr;
    uint ObjectIndex;
    uint Padding;
};

[[vk::push_constant]] FBdaPushConstants PC;

struct FVSOutput
{
    float4 ClipPos    : SV_POSITION;
    float3 WorldPos   : TEXCOORD0;
    float3 WorldNorm  : TEXCOORD1;
    float2 UV         : TEXCOORD2;
    nointerpolation uint ObjectIndex : TEXCOORD3;
};

// 从列主序 4x4 矩阵地址加载并执行 Matrix * Vector，避免矩阵主序歧义
float4 LoadMulMat4(uint64_t MatrixAddr, float4 Vec)
{
    float4 Col0 = vk::RawBufferLoad<float4>(MatrixAddr + 0ULL,  16);
    float4 Col1 = vk::RawBufferLoad<float4>(MatrixAddr + 16ULL, 16);
    float4 Col2 = vk::RawBufferLoad<float4>(MatrixAddr + 32ULL, 16);
    float4 Col3 = vk::RawBufferLoad<float4>(MatrixAddr + 48ULL, 16);
    return Col0 * Vec.x + Col1 * Vec.y + Col2 * Vec.z + Col3 * Vec.w;
}

float3 LoadMulMat3(uint64_t MatrixAddr, float3 Vec)
{
    float3 Col0 = vk::RawBufferLoad<float4>(MatrixAddr + 0ULL,  16).xyz;
    float3 Col1 = vk::RawBufferLoad<float4>(MatrixAddr + 16ULL, 16).xyz;
    float3 Col2 = vk::RawBufferLoad<float4>(MatrixAddr + 32ULL, 16).xyz;
    return Col0 * Vec.x + Col1 * Vec.y + Col2 * Vec.z;
}

// =============================================================================
// Vertex Shader: 通过 SV_VertexID (自动包含 VertexOffset) 从 Mega-Vertex Buffer 拉取顶点
// =============================================================================
FVSOutput VSMain(uint VertexID : SV_VertexID)
{
    uint64_t VertexAddr = PC.VertexBufferAddr + uint64_t(VertexID) * VERTEX_STRIDE_BYTES;
    float4 PosU  = vk::RawBufferLoad<float4>(VertexAddr + 0ULL,  16);
    float4 NormV = vk::RawBufferLoad<float4>(VertexAddr + 16ULL, 16);

    uint64_t ObjAddr = PC.ObjectBufferAddr + uint64_t(PC.ObjectIndex) * OBJECT_STRIDE_BYTES;

    float4 WorldPos = LoadMulMat4(ObjAddr + OBJ_MODEL_OFFSET, float4(PosU.xyz, 1.0));
    float3 WorldNormal = normalize(LoadMulMat3(ObjAddr + OBJ_NORMAL_OFFSET, NormV.xyz));
    float4 ClipPos = LoadMulMat4(PC.FrameDataAddr + FRAME_VIEWPROJ_OFFSET, WorldPos);

    FVSOutput Out;
    Out.ClipPos = ClipPos;
    Out.WorldPos = WorldPos.xyz;
    Out.WorldNorm = WorldNormal;
    Out.UV = float2(PosU.w, NormV.w);
    Out.ObjectIndex = PC.ObjectIndex;
    return Out;
}

// =============================================================================
// Cook-Torrance GGX PBR 辅助函数
// =============================================================================
float DistributionGGX(float NdotH, float Roughness)
{
    float A = Roughness * Roughness;
    float A2 = A * A;
    float Denom = (NdotH * NdotH) * (A2 - 1.0) + 1.0;
    return A2 / max(PI * Denom * Denom, 1e-6);
}

float GeometrySchlickGGX(float NdotX, float Roughness)
{
    float R = Roughness + 1.0;
    float K = (R * R) / 8.0;
    return NdotX / max(NdotX * (1.0 - K) + K, 1e-6);
}

float GeometrySmith(float NdotV, float NdotL, float Roughness)
{
    return GeometrySchlickGGX(NdotV, Roughness) * GeometrySchlickGGX(NdotL, Roughness);
}

float3 FresnelSchlick(float CosTheta, float3 F0)
{
    return F0 + (1.0 - F0) * pow(saturate(1.0 - CosTheta), 5.0);
}

float3 EvaluateDirectionalLight(
    float3 N,
    float3 V,
    float3 L,
    float3 LightRadiance,
    float3 Albedo,
    float Metallic,
    float Roughness,
    float3 F0)
{
    float NdotL = saturate(dot(N, L));
    if (NdotL <= 0.0)
    {
        return float3(0.0, 0.0, 0.0);
    }

    float3 H = normalize(V + L);
    float NdotV = max(dot(N, V), 1e-4);
    float NdotH = saturate(dot(N, H));
    float HdotV = saturate(dot(H, V));

    float D = DistributionGGX(NdotH, Roughness);
    float G = GeometrySmith(NdotV, NdotL, Roughness);
    float3 F = FresnelSchlick(HdotV, F0);

    float3 Specular = (D * G * F) / max(4.0 * NdotV * NdotL, 1e-4);
    float3 Kd = (1.0 - F) * (1.0 - Metallic);
    float3 Diffuse = Kd * Albedo / PI;

    return (Diffuse + Specular) * LightRadiance * NdotL;
}

// 抗锯齿程序化地面棋盘格 + 细网格线
float3 EvaluateGroundPattern(float3 WorldPos, float3 BaseAlbedo, float UvTiling)
{
    float2 Coord = WorldPos.xz * max(UvTiling, 0.25);
    float2 Fw = max(fwidth(Coord), float2(1e-4, 1e-4));

    // 抗锯齿平滑棋盘格过渡（远处根据屏幕导数淡化至均值，避免莫尔纹）
    float2 Cell = floor(Coord);
    float Checker = fmod(abs(Cell.x + Cell.y), 2.0);
    float Fade = saturate(1.0 - max(Fw.x, Fw.y) * 0.85);
    float Pattern = lerp(0.5, Checker, Fade);

    float3 TileA = BaseAlbedo * 0.72;
    float3 TileB = BaseAlbedo * 1.18;
    float3 Color = lerp(TileA, TileB, Pattern);

    // 细网格分隔线
    float2 Grid = abs(frac(Coord - 0.5) - 0.5) / Fw;
    float LineFactor = 1.0 - saturate(min(Grid.x, Grid.y));
    Color = lerp(Color, BaseAlbedo * 0.38, LineFactor * 0.45 * Fade);

    return Color;
}

// ACES Filmic 色调映射（输入线性 HDR，输出线性 [0, 1]，由 SRGB 交换链硬件完成 Gamma 编码）
float3 ACESFilm(float3 X)
{
    const float A = 2.51;
    const float B = 0.03;
    const float C = 2.43;
    const float D = 0.59;
    const float E = 0.14;
    return saturate((X * (A * X + B)) / (X * (C * X + D) + E));
}

// =============================================================================
// Pixel Shader: BDA 拉取材质与帧光照数据，执行 PBR 渲染
// =============================================================================
float4 PSMain(FVSOutput Input) : SV_TARGET
{
    uint64_t ObjAddr = PC.ObjectBufferAddr + uint64_t(Input.ObjectIndex) * OBJECT_STRIDE_BYTES;

    float4 BaseColorData   = vk::RawBufferLoad<float4>(ObjAddr + OBJ_BASECOLOR_OFFSET, 16);
    float4 MaterialParams  = vk::RawBufferLoad<float4>(ObjAddr + OBJ_MATPARAMS_OFFSET, 16);

    float4 CamPosTime      = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_CAMPOS_OFFSET,   16);
    float4 SunDirIntensity = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_SUNDIR_OFFSET,   16);
    float4 SunColorAmbient = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_SUNCOLOR_OFFSET, 16);
    float4 SkyColor        = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_SKYCOLOR_OFFSET, 16);
    float4 GroundColor     = vk::RawBufferLoad<float4>(PC.FrameDataAddr + FRAME_GNDCOLOR_OFFSET, 16);

    float3 N = normalize(Input.WorldNorm);
    float3 ViewVec = CamPosTime.xyz - Input.WorldPos;
    float ViewDist = length(ViewVec);
    float3 V = ViewVec / max(ViewDist, 1e-4);

    float3 Albedo = BaseColorData.rgb;
    float Metallic = saturate(MaterialParams.x);
    float Roughness = clamp(MaterialParams.y, 0.06, 1.0);
    float EmissiveStrength = MaterialParams.z;
    float UvTiling = MaterialParams.w;

    // 地面程序化棋盘格材质标记
    if (BaseColorData.a > 0.5)
    {
        Albedo = EvaluateGroundPattern(Input.WorldPos, Albedo, UvTiling);
    }

    float3 F0 = lerp(float3(0.04, 0.04, 0.04), Albedo, Metallic);

    // 1. 主方向太阳光
    float3 SunL = normalize(SunDirIntensity.xyz);
    float3 SunRadiance = SunColorAmbient.rgb * SunDirIntensity.w;
    float3 DirectLight = EvaluateDirectionalLight(N, V, SunL, SunRadiance, Albedo, Metallic, Roughness, F0);

    // 2. 辅助冷色背/补光，勾勒暗部轮廓与金属反射层次
    float3 FillL = normalize(float3(-SunL.x, 0.35, -SunL.z));
    float3 FillRadiance = SkyColor.rgb * 0.65;
    DirectLight += EvaluateDirectionalLight(N, V, FillL, FillRadiance, Albedo, Metallic, Roughness, F0);

    // 3. 半球环境漫反射 + 近似天空镜面反射
    float HemiFactor = N.y * 0.5 + 0.5;
    float3 AmbientDiff = lerp(GroundColor.rgb, SkyColor.rgb, HemiFactor) * Albedo * (1.0 - Metallic) * SunColorAmbient.a;

    float3 R = reflect(-V, N);
    float ReflHemi = saturate(R.y * 0.5 + 0.5);
    float3 EnvReflect = lerp(GroundColor.rgb * 0.7, SkyColor.rgb * 1.4, ReflHemi);
    // 太阳高光环境近似反射（让高金属度物体在无 IBL 贴图时仍有真实金属质感）
    float SunReflect = pow(saturate(dot(R, SunL)), lerp(64.0, 4.0, Roughness));
    EnvReflect += SunColorAmbient.rgb * SunReflect * (1.0 - Roughness) * 1.2;

    float NdotV = saturate(dot(N, V));
    float3 EnvFresnel = F0 + (max(float3(1.0 - Roughness, 1.0 - Roughness, 1.0 - Roughness), F0) - F0) * pow(1.0 - NdotV, 5.0);
    float3 AmbientSpec = EnvReflect * EnvFresnel * (1.0 - Roughness * 0.55) * SunColorAmbient.a;

    float3 Emissive = Albedo * EmissiveStrength;
    float3 LinearColor = DirectLight + AmbientDiff + AmbientSpec + Emissive;

    // 轻微远景大气雾化，平滑过渡至地平线天空色
    float FogFactor = 1.0 - exp(-pow(max(ViewDist - 12.0, 0.0) * 0.022, 2.0));
    float3 FogColor = SkyColor.rgb * 0.55;
    LinearColor = lerp(LinearColor, FogColor, saturate(FogFactor * 0.75));

    // ACES Filmic 色调映射（线性输出，B8G8R8A8_SRGB 自动执行 sRGB 编码）
    float3 MappedColor = ACESFilm(LinearColor);
    return float4(MappedColor, 1.0);
}
