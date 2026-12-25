#pragma once

#include "RHI/RHIDefinitions.h"
#include <cstdint>
#include <vector>

// 单张 CPU 端纹理像素数据 (RGBA8)
struct FTextureData
{
    uint32_t Width = 0;
    uint32_t Height = 0;
    ERHIFormat Format = ERHIFormat::R8G8B8A8_UNORM;
    std::vector<uint8_t> Pixels; // Width * Height * 4 字节
};

// 完整 PBR 纹理组 (Albedo sRGB + Normal UNORM + ORM UNORM [R=AO, G=Roughness, B=Metallic])
struct FPbrTextureSet
{
    FTextureData Albedo;
    FTextureData Normal;
    FTextureData Orm;
};

// =============================================================================
// FTextureGenerator: 程序化无缝可平铺 PBR 纹理生成器
// 生成 1x1 默认回退纹理及 5 套 512x512 高细节 PBR 材质纹理组
// =============================================================================
class FTextureGenerator
{
public:
    static uint32_t CalculateMipLevels(uint32_t InWidth, uint32_t InHeight);

    // 默认 1x1 回退纹理
    static FTextureData CreateDefaultWhite();
    static FTextureData CreateDefaultNormal();
    static FTextureData CreateDefaultOrm();

    // 5 套程序化 512x512 PBR 纹理组
    static FPbrTextureSet CreateStoneBrick(uint32_t InSize = 512);
    static FPbrTextureSet CreateBrushedMetal(uint32_t InSize = 512);
    static FPbrTextureSet CreateTechHexPanel(uint32_t InSize = 512);
    static FPbrTextureSet CreatePolishedMarble(uint32_t InSize = 512);
    static FPbrTextureSet CreateCheckeredFloor(uint32_t InSize = 512);
};
