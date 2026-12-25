#pragma once

#include "Scene/GeometryPool.h"
#include "Scene/GpuScene.h"
#include <array>
#include <cstdint>
#include <vector>

// 场景中 5 种基础网格的 Pool 索引集合
struct FSceneMeshPalette
{
    uint32_t PlaneMeshId = 0;
    uint32_t CubeMeshId = 0;
    uint32_t SphereMeshId = 0;
    uint32_t TorusMeshId = 0;
    uint32_t CylinderMeshId = 0;
};

// 场景中 9 种 Bindless PBR 材质的索引集合
struct FSceneMaterialPalette
{
    uint32_t Floor = 0;
    uint32_t StoneBrick = 0;
    uint32_t BrushedGold = 0;
    uint32_t BrushedCopper = 0;
    uint32_t BrushedSteel = 0;
    uint32_t BrushedCobalt = 0;
    uint32_t TechHex = 0;
    uint32_t PolishedMarble = 0;
    uint32_t CrimsonMarble = 0;

    std::array<uint32_t, 9> AsArray() const
    {
        return {
            Floor,
            StoneBrick,
            BrushedGold,
            BrushedCopper,
            BrushedSteel,
            BrushedCobalt,
            TechHex,
            PolishedMarble,
            CrimsonMarble
        };
    }
};

// =============================================================================
// FSceneBuilder: 确定性高密度 3D 建筑庭院与巨型遮挡体城市生成器 (默认 10,000+ 实例)
//   - 所有实例严格分离，杜绝共面 Z-fighting，确保剔除/非剔除渲染逐像素确定性一致
//   - 含大型石砖/科技 Occluder 墙体及墙后密集实例阵列，直接服务 Stage 4 视锥剔除与 Stage 5 Hi-Z 遮挡剔除
// =============================================================================
class FSceneBuilder
{
public:
    static std::vector<FGpuInstanceData> BuildHighDensityScene(
        const FGeometryPool& InGeometryPool,
        const FSceneMeshPalette& InMeshes,
        const FSceneMaterialPalette& InMaterials,
        uint32_t InTargetInstanceCount = 10000);
};
