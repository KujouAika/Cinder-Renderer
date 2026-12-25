// =============================================================================
// CinderInterfaces.slang - Stage 18 Slang 模块化接口与 BDA 64-Bit 指针基础库
//   - 定义 IGeometry / IMaterial / IToneMapper 核心着色器接口契约
//   - 严格匹配 C++ static_assert 结构体字节布局:
//       FGpuVertex (48B) / FGpuInstanceData (176B) / FGpuMaterialData (64B)
//       FGpuFrameData (672B) / FGpuShadowData (544B) / FSdfClipmapDesc (48B)
//       FGpuRadianceCacheData (128B)
// =============================================================================

module CinderInterfaces;

public static const float PI = 3.14159265359;

// 结构体字节步长常量（与 C++ static_assert 严格一致）
public static const uint64_t VERTEX_STRIDE_BYTES   = 48ULL;
public static const uint64_t INSTANCE_STRIDE_BYTES = 176ULL;
public static const uint64_t MATERIAL_STRIDE_BYTES = 64ULL;

// =============================================================================
// 1. 列主序 4x4 矩阵 BDA 包装（免疫行列主序歧义，与 glm::mat4 严格一致）
// =============================================================================
public struct FColMat4
{
    public float4 Col0;
    public float4 Col1;
    public float4 Col2;
    public float4 Col3;

    public float4 mulVec4(float4 InVec)
    {
        return Col0 * InVec.x + Col1 * InVec.y + Col2 * InVec.z + Col3 * InVec.w;
    }

    public float3 mulVec3(float3 InVec)
    {
        return Col0.xyz * InVec.x + Col1.xyz * InVec.y + Col2.xyz * InVec.z;
    }
};

// =============================================================================
// 2. 与 C++ 内存布局逐字节一致的 GPU BDA 结构体定义
// =============================================================================

// FVertex: 严格 48 字节
public struct FGpuVertex
{
    public float4 PosU;    // Bytes [ 0..15]: xyz = Position, w = U
    public float4 NormV;   // Bytes [16..31]: xyz = Normal,   w = V
    public float4 Tangent; // Bytes [32..47]: xyz = Tangent,  w = BitangentSign
};

// FGpuInstanceData: 严格 176 字节
public struct FGpuInstanceData
{
    public FColMat4 ModelMatrix;        // Bytes [  0.. 63]
    public FColMat4 NormalMatrix;       // Bytes [ 64..127]
    public float4 WorldBoundingSphere;  // Bytes [128..143]
    public float4 ColorTintAndUvScale;  // Bytes [144..159]
    public uint4 Meta;                  // Bytes [160..175]: x=MeshId, y=MaterialId, z=Flags, w=Pad
};

// FGpuMaterialData: 严格 64 字节
public struct FGpuMaterialData
{
    public float4 BaseColorFactor;    // Bytes [ 0..15]
    public float4 EmissiveAndUvScale; // Bytes [16..31]: xyz = Emissive, w = UvScale
    public uint4 TexAndSamplerIds;    // Bytes [32..47]: x=Albedo, y=Normal, z=ORM, w=Sampler
    public float4 MatFactors;         // Bytes [48..63]: x=Metallic, y=Roughness, z=NormalStrength, w=Pad
};

// FGpuFrameData: 严格 672 字节
public struct FGpuFrameData
{
    public FColMat4 ViewMatrix;          // Bytes [  0.. 63]
    public FColMat4 ProjMatrix;          // Bytes [ 64..127]
    public FColMat4 ViewProjMatrix;      // Bytes [128..191]
    public FColMat4 PrevViewProjMatrix;  // Bytes [192..255]
    public FColMat4 PrevViewMatrix;      // Bytes [256..319]
    public FColMat4 PrevProjMatrix;      // Bytes [320..383]
    public float4 CameraPosTime;         // Bytes [384..399]
    public float4 SunDirIntensity;       // Bytes [400..415]
    public float4 SunColorAmbient;       // Bytes [416..431]
    public float4 SkyColor;              // Bytes [432..447]
    public float4 GroundColor;           // Bytes [448..463]
    public float4 CameraNearFarHiZ;      // Bytes [464..479]
    public float4 FrustumPlanes[6];      // Bytes [480..575]
    public uint4 CountsAndViz;           // Bytes [576..591]: InstanceCount, CullFlags, VizMode, FrameIndex
    public uint4 HiZInfo;                // Bytes [592..607]: HiZMipCount, bHiZValid, Pad0, Pad1
    public uint64_t ShadowDataAddr;      // Bytes [608..615]
    public uint ShadowPad0;              // Bytes [616..619]
    public uint ShadowPad1;              // Bytes [620..623]
    public float4 LodParams;             // Bytes [624..639]
    public uint64_t SkyDataAddr;         // Bytes [640..647]
    public uint SkyFlags;                // Bytes [648..651]
    public uint SkyPad0;                 // Bytes [652..655]
    public uint64_t RadianceCacheAddr;   // Bytes [656..663]
    public uint ShadowMode;              // Bytes [664..667]: 0=CSM, 1=SDF, 2=Hybrid
    public uint GiFlags;                 // Bytes [668..671]: bit0 = bEnableGI
};

// FGpuShadowData: 严格 544 字节
public struct FGpuShadowData
{
    public FColMat4 LightViewProj[3];   // Bytes [  0..191]
    public float4 SplitDepths;          // Bytes [192..207]: split0, split1, split2, maxDist
    public float4 TexelSizes;           // Bytes [208..223]: texel0, texel1, texel2, shadowMapRes
    public float4 LightFrustumPlanes[18]; // Bytes [224..511]: 3 * 6 planes
    public uint4 TexAndSamplerIds;      // Bytes [512..527]: tex0, tex1, tex2, samplerId
    public uint4 ShadowFlags;           // Bytes [528..543]: bEnableShadows, bVizCascades, Pad0, Pad1
};

// FSdfClipmapDesc: 严格 48 字节
public struct FSdfClipmapDesc
{
    public float4 OriginAndVoxelSize;      // Bytes [ 0..15]: xyz = Origin, w = VoxelSize
    public float4 ExtentAndInfluenceMargin;// Bytes [16..31]: xyz = Extent, w = InfluenceMargin
    public uint4 DimsAndBufferId;          // Bytes [32..47]: xyz = Dims, w = BufferBindlessId
};

// FGpuGlobalSdfData 头部 (256 字节: 3 * 48B Clipmap + InvVP 64B + Cam 16B + Sun 16B + AlbedoMeta 16B)
public struct FGpuGlobalSdfData
{
    public FSdfClipmapDesc Clipmaps[3];    // Bytes [  0..143]
    public FColMat4 InvViewProj;           // Bytes [144..207]
    public float4 CameraPos;               // Bytes [208..223]
    public float4 SunDir;                  // Bytes [224..239]
    public uint4 AlbedoMeta;               // Bytes [240..255]: x=AlbedoBufId, yzw=Dims
};

// FGpuRadianceCacheData: 严格 128 字节
public struct FGpuRadianceCacheData
{
    public float4 OriginAndSpacing;    // Bytes [  0.. 15]
    public uint4 DimsAndCount;         // Bytes [ 16.. 31]
    public uint64_t SdfDataAddr;       // Bytes [ 32.. 39]
    public uint64_t SkyDataAddr;       // Bytes [ 40.. 47]
    public float4 SunDirIntensity;     // Bytes [ 48.. 63]
    public float4 SunColorGiIntensity; // Bytes [ 64.. 79]
    public uint4 IdsAndAlpha;          // Bytes [ 80.. 95]: ReadBufId, WriteBufId, FrameIdx, asuint(Alpha)
    public uint4 Flags;                // Bytes [ 96..111]: AlbedoVolId, bEnableGi, bEnableSkyLut, Pad0
    public float4 SkyFallback;         // Bytes [112..127]
};

// =============================================================================
// 3. 64-Bit BDA 指针安全包装（基于 Slang 原生 PhysicalStorageBuffer 指针）
// =============================================================================
public struct TBdaPtr<T>
{
    public uint64_t Address;

    public __init(uint64_t InAddress)
    {
        Address = InAddress;
    }

    public bool isValid()
    {
        return Address != 0ULL;
    }

    public T load()
    {
        return *(T*)Address;
    }

    public T loadAt(uint InIndex)
    {
        T* TypedPtr = (T*)Address;
        return TypedPtr[InIndex];
    }
};

// =============================================================================
// 4. Cinder 模块化核心着色器接口契约
// =============================================================================

// 几何顶点变换结果契约
public struct FVertexTransform
{
    public float4 ClipPos;
    public float3 WorldPos;
    public float3 WorldNorm;
    public float4 WorldTangent;
    public float2 UV;
    public uint InstanceIndex;
    public uint LodLevel;
};

// 几何拉取与世界/裁剪变换接口
public interface IGeometry
{
    FVertexTransform fetchVertex(uint InVertexId, uint InInstanceId);
};

// 物理材质求值结果契约
public struct FMaterialSample
{
    public float3 Albedo;
    public float3 NormalWS;
    public float AO;
    public float Roughness;
    public float Metallic;
    public float3 Emissive;
};

// Bindless PBR 材质求值接口
public interface IMaterial
{
    FMaterialSample evaluate(
        float2 InUv,
        float2 InDdxUv,
        float2 InDdyUv,
        float3 InGeoNormalWS,
        float4 InWorldTangentWS);
};

// 电影级 / PBR 色调映射算子接口
public interface IToneMapper
{
    float3 map(float3 InLinearColor);
};
