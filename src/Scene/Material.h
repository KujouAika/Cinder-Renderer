#pragma once

#include "RHI/GpuPtr.h"
#include "RHI/RHIDevice.h"
#include <cstdint>
#include <vector>
#include <glm/glm.hpp>

// =============================================================================
// FGpuMaterialData: 严格 64 字节、16 字节对齐的 Texture-ID Bindless PBR 材质数据
//   Bytes [ 0..15]: float4 BaseColorFactor    (线性基色乘子)
//   Bytes [16..31]: float4 EmissiveAndUvScale (xyz = 线性自发光, w = UV 缩放)
//   Bytes [32..47]: uint4  (AlbedoTexId, NormalTexId, OrmTexId, SamplerId)
//   Bytes [48..63]: float4 (MetallicFactor, RoughnessFactor, NormalStrength, Padding)
// =============================================================================
struct alignas(16) FGpuMaterialData
{
    glm::vec4 BaseColorFactor = glm::vec4(1.0f);
    glm::vec4 EmissiveAndUvScale = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    uint32_t AlbedoTexId = 0;
    uint32_t NormalTexId = 0;
    uint32_t OrmTexId = 0;
    uint32_t SamplerId = 0;
    float MetallicFactor = 1.0f;
    float RoughnessFactor = 1.0f;
    float NormalStrength = 1.0f;
    float Padding = 0.0f;
};

static_assert(sizeof(FGpuMaterialData) == 64, "FGpuMaterialData 必须严格为 64 字节以匹配 BindlessPbr.hlsl");

// =============================================================================
// FMaterialManager: 统一 Texture-ID 材质池，打包上传至 GPUOnly BDA Buffer
// =============================================================================
class FMaterialManager
{
public:
    FMaterialManager() = default;
    ~FMaterialManager() = default;

    FMaterialManager(const FMaterialManager&) = delete;
    FMaterialManager& operator=(const FMaterialManager&) = delete;

    // 注册材质并返回 MaterialId
    uint32_t AddMaterial(const FGpuMaterialData& InMaterial);

    // 上传所有材质至 GPUOnly BDA Buffer
    void BuildGpuBuffer(FRHIDevice& InDevice);

    // 显式释放 GPU 缓冲（须在 FRHIDevice::Destroy() 之前调用）
    void ReleaseGpuBuffer();

    TGpuPtr<FGpuMaterialData> GetMaterialBufferPtr() const;
    uint32_t GetMaterialCount() const { return static_cast<uint32_t>(Materials.size()); }
    const FGpuMaterialData& GetMaterial(uint32_t InMaterialId) const;

private:
    std::vector<FGpuMaterialData> Materials;
    TGpuBuffer<FGpuMaterialData> MaterialBuffer;
};
