#include "Scene/SceneBuilder.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <glm/gtc/matrix_transform.hpp>

namespace
{
    // 确定性 Xorshift32 伪随机数生成器（保证每次运行生成完全一致的高密度场景）
    class FDeterministicRng
    {
    public:
        explicit FDeterministicRng(uint32_t InSeed)
            : State(InSeed != 0U ? InSeed : 0xA341316CU)
        {
        }

        uint32_t NextUInt()
        {
            uint32_t X = State;
            X ^= X << 13;
            X ^= X >> 17;
            X ^= X << 5;
            State = X;
            return X;
        }

        float NextFloat01()
        {
            return static_cast<float>(NextUInt() & 0x00FFFFFFU) / static_cast<float>(0x01000000U);
        }

        float Range(float InMin, float InMax)
        {
            return InMin + (InMax - InMin) * NextFloat01();
        }

        uint32_t RangeUInt(uint32_t InCount)
        {
            return (InCount > 0U) ? (NextUInt() % InCount) : 0U;
        }

    private:
        uint32_t State;
    };

    glm::mat4 MakeTransform(
        const glm::vec3& InPos,
        const glm::vec3& InRotDeg = glm::vec3(0.0f),
        const glm::vec3& InScale = glm::vec3(1.0f))
    {
        glm::mat4 Model(1.0f);
        Model = glm::translate(Model, InPos);
        if (InRotDeg.y != 0.0f)
        {
            Model = glm::rotate(Model, glm::radians(InRotDeg.y), glm::vec3(0.0f, 1.0f, 0.0f));
        }
        if (InRotDeg.x != 0.0f)
        {
            Model = glm::rotate(Model, glm::radians(InRotDeg.x), glm::vec3(1.0f, 0.0f, 0.0f));
        }
        if (InRotDeg.z != 0.0f)
        {
            Model = glm::rotate(Model, glm::radians(InRotDeg.z), glm::vec3(0.0f, 0.0f, 1.0f));
        }
        Model = glm::scale(Model, InScale);
        return Model;
    }

    bool IsInsideRect(float InX, float InZ, float InMinX, float InMaxX, float InMinZ, float InMaxZ)
    {
        return (InX >= InMinX && InX <= InMaxX && InZ >= InMinZ && InZ <= InMaxZ);
    }
}

std::vector<FGpuInstanceData> FSceneBuilder::BuildHighDensityScene(
    const FGeometryPool& InGeometryPool,
    const FSceneMeshPalette& InMeshes,
    const FSceneMaterialPalette& InMaterials,
    uint32_t InTargetInstanceCount)
{
    const uint32_t TargetCount = std::max(InTargetInstanceCount, 1U);
    std::vector<FGpuInstanceData> Instances;
    Instances.reserve(TargetCount);

    const auto MaterialList = InMaterials.AsArray();
    const std::array<uint32_t, 4> PrimitiveMeshes =
    {
        InMeshes.CubeMeshId,
        InMeshes.CylinderMeshId,
        InMeshes.SphereMeshId,
        InMeshes.TorusMeshId
    };

    auto AddInstance = [&](
        uint32_t InBaseMeshId,
        const glm::mat4& InModel,
        uint32_t InMaterialId,
        const glm::vec3& InColorTint = glm::vec3(1.0f),
        float InUvScaleMul = 1.0f,
        uint32_t InFlags = INSTANCE_FLAG_NONE)
    {
        if (Instances.size() >= TargetCount)
        {
            return;
        }

        // 所有逻辑基础网格在 GeometryPool 中占据连续 MAX_LOD_LEVELS 个桶，LOD0 提供最保守包围球
        const FMeshEntry& MeshEntry = InGeometryPool.GetMesh(InBaseMeshId * MAX_LOD_LEVELS);

        FGpuInstanceData Inst{};
        Inst.ModelMatrix = InModel;
        Inst.NormalMatrix = glm::transpose(glm::inverse(InModel));
        Inst.WorldBoundingSphere = FGpuScene::ComputeWorldBoundingSphere(MeshEntry.LocalBoundingSphere, InModel);
        Inst.ColorTintAndUvScale = glm::vec4(InColorTint, InUvScaleMul);
        Inst.MeshId = InBaseMeshId;
        Inst.MaterialId = InMaterialId;
        Inst.Flags = InFlags;
        Inst.Padding = 0;

        Instances.push_back(Inst);
    };

    // =========================================================================
    // 1. 巨型石材广场地面 (180m x 180m, 标记为 Occluder)
    // =========================================================================
    AddInstance(
        InMeshes.PlaneMeshId,
        MakeTransform(glm::vec3(0.0f, 0.0f, -10.0f)),
        InMaterials.Floor,
        glm::vec3(1.0f),
        1.0f,
        INSTANCE_FLAG_OCCLUDER);

    // =========================================================================
    // 2. 中心 PBR 展示庭院 (Hero Pavilion Centerpiece @ (0, 0, 0))
    // =========================================================================
    // 中心六边形科技底座
    AddInstance(
        InMeshes.CylinderMeshId,
        MakeTransform(glm::vec3(0.0f, 0.22f, 0.0f), glm::vec3(0.0f), glm::vec3(2.2f, 0.44f, 2.2f)),
        InMaterials.TechHex,
        glm::vec3(1.0f),
        1.25f);

    // 倾斜拉丝黄金圆环
    AddInstance(
        InMeshes.TorusMeshId,
        MakeTransform(glm::vec3(0.0f, 1.32f, 0.0f), glm::vec3(72.0f, 24.0f, 0.0f), glm::vec3(1.38f)),
        InMaterials.BrushedGold);

    // 悬浮拉丝钛钢球
    AddInstance(
        InMeshes.SphereMeshId,
        MakeTransform(glm::vec3(0.0f, 1.32f, 0.0f), glm::vec3(0.0f), glm::vec3(0.62f)),
        InMaterials.BrushedSteel);

    // 左前景抛光大理石球 & 右前景拉丝玫瑰铜球
    AddInstance(
        InMeshes.SphereMeshId,
        MakeTransform(glm::vec3(-1.90f, 0.72f, 1.05f), glm::vec3(0.0f, 25.0f, 0.0f), glm::vec3(1.44f)),
        InMaterials.PolishedMarble);

    AddInstance(
        InMeshes.SphereMeshId,
        MakeTransform(glm::vec3(1.80f, 0.62f, 0.95f), glm::vec3(0.0f), glm::vec3(1.24f)),
        InMaterials.BrushedCopper);

    // 左中景科幻装甲立方体 + 顶部黄金立方体（0.02m 清晰间距，避免共面重叠）
    AddInstance(
        InMeshes.CubeMeshId,
        MakeTransform(glm::vec3(-2.15f, 0.60f, -1.45f), glm::vec3(0.0f, 32.0f, 0.0f), glm::vec3(1.20f)),
        InMaterials.TechHex,
        glm::vec3(1.0f),
        1.0f);

    AddInstance(
        InMeshes.CubeMeshId,
        MakeTransform(glm::vec3(-2.15f, 1.50f, -1.45f), glm::vec3(0.0f, -18.0f, 0.0f), glm::vec3(0.56f)),
        InMaterials.BrushedGold,
        glm::vec3(1.0f),
        0.75f);

    // 右中景石砖柱 + 顶部绯红大理石球
    AddInstance(
        InMeshes.CylinderMeshId,
        MakeTransform(glm::vec3(2.20f, 0.95f, -1.35f), glm::vec3(0.0f), glm::vec3(1.30f, 1.90f, 1.30f)),
        InMaterials.StoneBrick,
        glm::vec3(1.0f),
        1.5f);

    AddInstance(
        InMeshes.SphereMeshId,
        MakeTransform(glm::vec3(2.20f, 2.34f, -1.35f), glm::vec3(0.0f), glm::vec3(0.82f)),
        InMaterials.CrimsonMarble);

    // 前景钴蓝平放圆环
    AddInstance(
        InMeshes.TorusMeshId,
        MakeTransform(glm::vec3(-0.35f, 0.24f, 2.15f), glm::vec3(8.0f, 0.0f, -6.0f), glm::vec3(1.10f)),
        InMaterials.BrushedCobalt);

    // 庭院四角石砖/科技柱廊
    const float CourtyardZ[] = { -5.0f, -8.5f };
    for (int Idx = 0; Idx < 2; ++Idx)
    {
        const float Z = CourtyardZ[Idx];
        const float Height = 3.6f + static_cast<float>(Idx) * 0.9f;
        AddInstance(
            InMeshes.CylinderMeshId,
            MakeTransform(glm::vec3(-4.6f, Height * 0.5f, Z), glm::vec3(0.0f), glm::vec3(1.15f, Height, 1.15f)),
            InMaterials.StoneBrick,
            glm::vec3(0.98f, 0.95f, 0.91f),
            2.0f);
        AddInstance(
            InMeshes.CubeMeshId,
            MakeTransform(glm::vec3(4.6f, Height * 0.5f, Z), glm::vec3(0.0f, 15.0f * static_cast<float>(Idx), 0.0f), glm::vec3(0.96f, Height, 0.96f)),
            (Idx == 0) ? InMaterials.TechHex : InMaterials.StoneBrick,
            glm::vec3(1.0f),
            1.5f);
    }

    // =========================================================================
    // 3. 巨型石砖/科技遮挡体城墙阵列 (Massive Occluder Monolith Walls)
    //    主墙位于 Z = -12.0，宽 34m、高 18m，为 Stage 5 Hi-Z 提供极强遮挡基准
    // =========================================================================
    // 主遮挡巨墙 (X in [-17, +17], Y in [0, 18], Z in [-13.2, -10.8])
    AddInstance(
        InMeshes.CubeMeshId,
        MakeTransform(glm::vec3(0.0f, 9.0f, -12.0f), glm::vec3(0.0f), glm::vec3(34.0f, 18.0f, 2.4f)),
        InMaterials.StoneBrick,
        glm::vec3(0.96f, 0.94f, 0.90f),
        4.5f,
        INSTANCE_FLAG_OCCLUDER);

    // 主墙顶部科技冠梁 (Y in [18.05, 19.05], 留 0.05m 缝隙绝无共面重叠)
    AddInstance(
        InMeshes.CubeMeshId,
        MakeTransform(glm::vec3(0.0f, 18.55f, -12.0f), glm::vec3(0.0f), glm::vec3(34.6f, 1.0f, 2.8f)),
        InMaterials.TechHex,
        glm::vec3(0.95f, 0.98f, 1.0f),
        3.5f,
        INSTANCE_FLAG_OCCLUDER);

    // 主墙左右双门楼塔柱 (X = ±18.2, 与主墙和侧翼墙均保持间隙)
    AddInstance(
        InMeshes.CubeMeshId,
        MakeTransform(glm::vec3(-18.2f, 10.5f, -12.0f), glm::vec3(0.0f), glm::vec3(2.1f, 21.0f, 3.2f)),
        InMaterials.TechHex,
        glm::vec3(0.92f, 0.95f, 1.0f),
        2.5f,
        INSTANCE_FLAG_OCCLUDER);

    AddInstance(
        InMeshes.CubeMeshId,
        MakeTransform(glm::vec3(18.2f, 10.5f, -12.0f), glm::vec3(0.0f), glm::vec3(2.1f, 21.0f, 3.2f)),
        InMaterials.TechHex,
        glm::vec3(0.92f, 0.95f, 1.0f),
        2.5f,
        INSTANCE_FLAG_OCCLUDER);

    // 左右侧翼堡垒遮挡墙 (X in [-32.5, -19.5] & [+19.5, +32.5])
    AddInstance(
        InMeshes.CubeMeshId,
        MakeTransform(glm::vec3(-26.0f, 7.5f, -13.5f), glm::vec3(0.0f), glm::vec3(13.0f, 15.0f, 2.4f)),
        InMaterials.StoneBrick,
        glm::vec3(0.90f, 0.91f, 0.94f),
        3.0f,
        INSTANCE_FLAG_OCCLUDER);

    AddInstance(
        InMeshes.CubeMeshId,
        MakeTransform(glm::vec3(26.0f, 7.5f, -13.5f), glm::vec3(0.0f), glm::vec3(13.0f, 15.0f, 2.4f)),
        InMaterials.StoneBrick,
        glm::vec3(0.90f, 0.91f, 0.94f),
        3.0f,
        INSTANCE_FLAG_OCCLUDER);

    // 左右外侧纵深堡垒墙 + 后方远景遮挡墙（overview 视角下位于相机后方，直接被视锥剔除）
    AddInstance(
        InMeshes.CubeMeshId,
        MakeTransform(glm::vec3(-35.0f, 8.0f, 12.0f), glm::vec3(0.0f), glm::vec3(2.4f, 16.0f, 22.0f)),
        InMaterials.StoneBrick,
        glm::vec3(0.92f, 0.89f, 0.86f),
        3.5f,
        INSTANCE_FLAG_OCCLUDER);

    AddInstance(
        InMeshes.CubeMeshId,
        MakeTransform(glm::vec3(16.0f, 8.0f, 22.0f), glm::vec3(0.0f), glm::vec3(2.4f, 16.0f, 22.0f)),
        InMaterials.TechHex,
        glm::vec3(0.92f, 0.95f, 1.0f),
        3.5f,
        INSTANCE_FLAG_OCCLUDER);

    AddInstance(
        InMeshes.CubeMeshId,
        MakeTransform(glm::vec3(0.0f, 7.0f, 36.0f), glm::vec3(0.0f), glm::vec3(24.0f, 14.0f, 2.4f)),
        InMaterials.StoneBrick,
        glm::vec3(0.94f, 0.92f, 0.89f),
        3.5f,
        INSTANCE_FLAG_OCCLUDER);

    // =========================================================================
    // 4. 墙后高密度遮挡测试矩阵 (约占剩余实例的 35%，直接排布于 Z = -12 主墙之后)
    //    在非重叠 3D 晶格单元内生成数千几何体，确保 occluder 视角下墙后视锥内密集堆积
    // =========================================================================
    FDeterministicRng Rng(0xC1D30004U);

    const uint32_t RemainingAfterFixed = (TargetCount > Instances.size())
        ? (TargetCount - static_cast<uint32_t>(Instances.size()))
        : 0U;
    const uint32_t VaultTargetCount = (RemainingAfterFixed * 35U) / 100U;

    if (VaultTargetCount > 0U)
    {
        // 根据目标数量自适应计算 3D 晶格维度，确保每个晶格单元严格独立不重叠
        const uint32_t BaseX = 18U;
        const uint32_t BaseZ = 28U;
        const uint32_t GridY = std::max(7U, (VaultTargetCount + (BaseX * BaseZ) - 1U) / (BaseX * BaseZ));
        const float MinX = -22.5f;
        const float MaxX = 22.5f;
        const float MinZ = -86.0f;
        const float MaxZ = -16.0f;
        const float MinY = 1.0f;
        const float MaxY = 16.2f;

        const float StepX = (MaxX - MinX) / static_cast<float>(BaseX);
        const float StepZ = (MaxZ - MinZ) / static_cast<float>(BaseZ);
        const float StepY = (MaxY - MinY) / static_cast<float>(GridY);
        const float MaxDiam = std::min({ StepX, StepY, StepZ }) * 0.64f;

        uint32_t VaultAdded = 0;
        for (uint32_t Iz = 0; Iz < BaseZ && VaultAdded < VaultTargetCount; ++Iz)
        {
            for (uint32_t Ix = 0; Ix < BaseX && VaultAdded < VaultTargetCount; ++Ix)
            {
                for (uint32_t Iy = 0; Iy < GridY && VaultAdded < VaultTargetCount; ++Iy)
                {
                    const float CellCenterX = MinX + (static_cast<float>(Ix) + 0.5f) * StepX;
                    const float CellCenterY = MinY + (static_cast<float>(Iy) + 0.5f) * StepY;
                    const float CellCenterZ = MinZ + (static_cast<float>(Iz) + 0.5f) * StepZ;

                    const float JitterX = Rng.Range(-StepX * 0.14f, StepX * 0.14f);
                    const float JitterY = Rng.Range(-StepY * 0.12f, StepY * 0.12f);
                    const float JitterZ = Rng.Range(-StepZ * 0.14f, StepZ * 0.14f);

                    const uint32_t MeshId = PrimitiveMeshes[Rng.RangeUInt(4U)];
                    const uint32_t MaterialId = MaterialList[1U + Rng.RangeUInt(8U)];

                    const float UniformScale = Rng.Range(MaxDiam * 0.55f, MaxDiam * 0.95f);
                    glm::vec3 Scale(UniformScale);
                    if (MeshId == InMeshes.CylinderMeshId)
                    {
                        Scale = glm::vec3(UniformScale * 0.85f, UniformScale * 1.15f, UniformScale * 0.85f);
                    }

                    const glm::vec3 RotDeg(
                        Rng.Range(-22.0f, 22.0f),
                        Rng.Range(0.0f, 360.0f),
                        Rng.Range(-22.0f, 22.0f));

                    const glm::vec3 Tint(
                        Rng.Range(0.84f, 1.06f),
                        Rng.Range(0.84f, 1.06f),
                        Rng.Range(0.84f, 1.06f));

                    AddInstance(
                        MeshId,
                        MakeTransform(glm::vec3(CellCenterX + JitterX, CellCenterY + JitterY, CellCenterZ + JitterZ), RotDeg, Scale),
                        MaterialId,
                        Tint,
                        1.0f);
                    ++VaultAdded;
                }
            }
        }
    }

    // =========================================================================
    // 5. 3D 巨石塔林与林荫大道城市 (横跨 [-80, +80] x [0, 22] x [-95, +75])
    //    在互不重叠的 4m x 4m 城市地块上构建多层建筑塔柱、悬浮圆环与球体顶饰
    // =========================================================================
    struct FCityLot
    {
        float X = 0.0f;
        float Z = 0.0f;
        bool bBoulevardEdge = false;
    };

    std::vector<FCityLot> CityLots;
    CityLots.reserve(1600);

    constexpr float LotSpacing = 4.0f;
    for (float Z = -94.0f; Z <= 74.0f; Z += LotSpacing)
    {
        for (float X = -78.0f; X <= 78.0f; X += LotSpacing)
        {
            // 排除中心庭院及遮挡墙前方通视区
            if (IsInsideRect(X, Z, -19.8f, 19.8f, -15.5f, 7.0f))
            {
                continue;
            }
            // 排除主墙及左右侧翼堡垒墙区域
            if (IsInsideRect(X, Z, -34.5f, 34.5f, -15.5f, -10.0f))
            {
                continue;
            }
            // 排除墙后遮挡测试阵列区域
            if (IsInsideRect(X, Z, -24.5f, 24.5f, -88.5f, -15.0f))
            {
                continue;
            }
            // 排除外侧纵深堡垒墙与后方遮挡墙
            if (IsInsideRect(X, Z, -38.0f, -32.0f, -0.5f, 24.5f) ||
                IsInsideRect(X, Z, 13.0f, 19.0f, 9.5f, 34.5f) ||
                IsInsideRect(X, Z, -14.0f, 14.0f, 33.0f, 39.0f))
            {
                continue;
            }
            // 保持 street 相机林荫大道中央畅通 (X in [24, 32], Z in [-56, +62])
            if (IsInsideRect(X, Z, 23.5f, 32.5f, -56.0f, 62.0f))
            {
                continue;
            }

            const bool bIsBoulevardEdge =
                ((X >= 19.5f && X <= 23.5f) || (X >= 32.5f && X <= 36.5f)) &&
                (Z >= -56.0f && Z <= 62.0f);

            CityLots.push_back({ X, Z, bIsBoulevardEdge });
        }
    }

    // 计算每个地块需要叠放的层级数以精准覆盖 TargetCount
    const uint32_t RemainingForCity = (TargetCount > Instances.size())
        ? (TargetCount - static_cast<uint32_t>(Instances.size()))
        : 0U;

    if (RemainingForCity > 0U && !CityLots.empty())
    {
        const uint32_t LotCount = static_cast<uint32_t>(CityLots.size());
        const uint32_t BaseTiersPerLot = std::max(1U, (RemainingForCity + LotCount - 1U) / LotCount);

        // 优先构建沿林荫大道两侧的高耸建筑群，再填充其余城市地块
        std::vector<size_t> LotOrder(CityLots.size());
        for (size_t i = 0; i < CityLots.size(); ++i)
        {
            LotOrder[i] = i;
        }
        std::stable_partition(LotOrder.begin(), LotOrder.end(), [&](size_t InIdx)
        {
            return CityLots[InIdx].bBoulevardEdge;
        });

        for (size_t OrderIdx = 0; OrderIdx < LotOrder.size() && Instances.size() < TargetCount; ++OrderIdx)
        {
            const FCityLot& Lot = CityLots[LotOrder[OrderIdx]];
            const uint32_t RemainingLots = static_cast<uint32_t>(LotOrder.size() - OrderIdx);
            const uint32_t RemainingNeeded = TargetCount - static_cast<uint32_t>(Instances.size());

            uint32_t TiersForThisLot = BaseTiersPerLot;
            if (Lot.bBoulevardEdge)
            {
                TiersForThisLot = std::max(BaseTiersPerLot + 2U, 6U);
            }
            else if (RemainingLots > 0U)
            {
                const uint32_t AvgRemaining = (RemainingNeeded + RemainingLots - 1U) / RemainingLots;
                TiersForThisLot = std::clamp(AvgRemaining + Rng.RangeUInt(3U) - 1U, 1U, AvgRemaining + 3U);
            }
            if (OrderIdx + 1 == LotOrder.size())
            {
                TiersForThisLot = RemainingNeeded;
            }
            TiersForThisLot = std::min(TiersForThisLot, RemainingNeeded);

            const float OffsetX = Rng.Range(-0.25f, 0.25f);
            const float OffsetZ = Rng.Range(-0.25f, 0.25f);
            const float BaseX = Lot.X + OffsetX;
            const float BaseZ = Lot.Z + OffsetZ;
            const float BaseYaw = Lot.bBoulevardEdge ? 0.0f : Rng.Range(0.0f, 90.0f);
            const uint32_t TowerMatId = MaterialList[1U + Rng.RangeUInt(8U)];
            const uint32_t AccentMatId = MaterialList[2U + Rng.RangeUInt(7U)];

            float CurrentY = 0.0f;
            float CurrentWidth = Lot.bBoulevardEdge ? Rng.Range(1.85f, 2.25f) : Rng.Range(1.35f, 2.15f);

            for (uint32_t Tier = 0; Tier < TiersForThisLot && Instances.size() < TargetCount; ++Tier)
            {
                const bool bIsTopTier = (Tier + 1 == TiersForThisLot);
                const float TierHeight = bIsTopTier
                    ? Rng.Range(1.0f, 1.8f)
                    : Rng.Range(1.6f, 3.1f);

                // 确保总高度大致落在 [0, 22] 区间内（超大实例数时允许更高天际线）
                const float ClampedHeight = (CurrentY > 19.5f && BaseTiersPerLot <= 8U)
                    ? std::min(TierHeight, 1.2f)
                    : TierHeight;

                uint32_t MeshId = InMeshes.CubeMeshId;
                uint32_t MatId = (Tier % 2U == 0U) ? TowerMatId : AccentMatId;
                glm::vec3 Scale(CurrentWidth, ClampedHeight, CurrentWidth);
                glm::vec3 RotDeg(0.0f, BaseYaw + static_cast<float>(Tier) * 7.5f, 0.0f);

                if (bIsTopTier)
                {
                    const uint32_t CapChoice = Rng.RangeUInt(3U);
                    if (CapChoice == 0U)
                    {
                        MeshId = InMeshes.SphereMeshId;
                        const float Diam = std::min(CurrentWidth * 0.92f, 1.65f);
                        Scale = glm::vec3(Diam);
                    }
                    else if (CapChoice == 1U)
                    {
                        MeshId = InMeshes.TorusMeshId;
                        const float RingScale = std::min(CurrentWidth * 0.85f, 1.55f);
                        Scale = glm::vec3(RingScale);
                        RotDeg = glm::vec3(75.0f, BaseYaw, 0.0f);
                    }
                    else
                    {
                        MeshId = InMeshes.CylinderMeshId;
                        Scale = glm::vec3(CurrentWidth * 0.82f, ClampedHeight, CurrentWidth * 0.82f);
                    }
                }
                else if (Tier % 3U == 1U)
                {
                    MeshId = InMeshes.CylinderMeshId;
                    Scale = glm::vec3(CurrentWidth * 0.95f, ClampedHeight, CurrentWidth * 0.95f);
                }

                // 精确垂直步进，每层之间保留 0.05m 清晰物理间隙，彻底杜绝共面 Z-fighting
                const float HalfHeight = (MeshId == InMeshes.SphereMeshId)
                    ? (Scale.y * 0.5f)
                    : (MeshId == InMeshes.TorusMeshId ? (Scale.y * 0.65f) : (Scale.y * 0.5f));
                const float CenterY = CurrentY + HalfHeight + 0.05f;

                const glm::vec3 Tint(
                    Rng.Range(0.86f, 1.05f),
                    Rng.Range(0.86f, 1.05f),
                    Rng.Range(0.86f, 1.05f));

                AddInstance(
                    MeshId,
                    MakeTransform(glm::vec3(BaseX, CenterY, BaseZ), RotDeg, Scale),
                    MatId,
                    Tint,
                    (MeshId == InMeshes.CubeMeshId || MeshId == InMeshes.CylinderMeshId) ? 1.4f : 1.0f);

                CurrentY = CenterY + HalfHeight;
                CurrentWidth = std::max(0.72f, CurrentWidth * 0.88f);
            }
        }
    }

    std::cout << "高密度场景构建完成: 生成实例=" << Instances.size()
              << " (目标=" << TargetCount << ")" << std::endl;

    return Instances;
}
