#include "Scene/TextureGenerator.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

namespace
{
    constexpr float TWO_PI = glm::two_pi<float>();

    inline float Clamp01(float InV)
    {
        return std::clamp(InV, 0.0f, 1.0f);
    }

    inline float Smoothstep(float InEdge0, float InEdge1, float InX)
    {
        const float T = Clamp01((InX - InEdge0) / std::max(InEdge1 - InEdge0, 1e-6f));
        return T * T * (3.0f - 2.0f * T);
    }

    inline float Lerp(float InA, float InB, float InT)
    {
        return InA + (InB - InA) * InT;
    }

    inline glm::vec3 LerpVec3(const glm::vec3& InA, const glm::vec3& InB, float InT)
    {
        return InA + (InB - InA) * InT;
    }

    // 线性空间 [0, 1] -> sRGB 编码字节 [0, 255]
    inline uint8_t LinearToSrgbByte(float InLinear)
    {
        const float C = Clamp01(InLinear);
        const float Srgb = (C <= 0.0031308f)
            ? (C * 12.92f)
            : (1.055f * std::pow(C, 1.0f / 2.4f) - 0.055f);
        return static_cast<uint8_t>(std::round(Clamp01(Srgb) * 255.0f));
    }

    inline uint8_t UnormToByte(float InVal)
    {
        return static_cast<uint8_t>(std::round(Clamp01(InVal) * 255.0f));
    }

    // 确定性整数哈希 -> [0, 1]
    inline float Hash2D(int32_t InX, int32_t InY, uint32_t InSeed = 0)
    {
        uint32_t H = static_cast<uint32_t>(InX) * 374761393U
                   + static_cast<uint32_t>(InY) * 668265263U
                   + InSeed * 1442695041U;
        H = (H ^ (H >> 13U)) * 1274126177U;
        H ^= (H >> 16U);
        return static_cast<float>(H & 0x00FFFFFFU) / static_cast<float>(0x01000000U);
    }

    inline int32_t WrapMod(int32_t InVal, int32_t InPeriod)
    {
        int32_t R = InVal % InPeriod;
        return (R < 0) ? (R + InPeriod) : R;
    }

    // 周期无缝 2D 值噪声 (u, v in [0, 1), 按 PeriodX / PeriodY 精确无缝环绕)
    float PeriodicValueNoise(float InU, float InV, int32_t InPeriodX, int32_t InPeriodY, uint32_t InSeed)
    {
        const float X = InU * static_cast<float>(InPeriodX);
        const float Y = InV * static_cast<float>(InPeriodY);

        const int32_t X0 = static_cast<int32_t>(std::floor(X));
        const int32_t Y0 = static_cast<int32_t>(std::floor(Y));
        const float Fx = X - static_cast<float>(X0);
        const float Fy = Y - static_cast<float>(Y0);

        // Quintic 平滑插值曲线，保证梯度连续无网格伪影
        const float U = Fx * Fx * Fx * (Fx * (Fx * 6.0f - 15.0f) + 10.0f);
        const float V = Fy * Fy * Fy * (Fy * (Fy * 6.0f - 15.0f) + 10.0f);

        const int32_t Wx0 = WrapMod(X0, InPeriodX);
        const int32_t Wx1 = WrapMod(X0 + 1, InPeriodX);
        const int32_t Wy0 = WrapMod(Y0, InPeriodY);
        const int32_t Wy1 = WrapMod(Y0 + 1, InPeriodY);

        const float N00 = Hash2D(Wx0, Wy0, InSeed);
        const float N10 = Hash2D(Wx1, Wy0, InSeed);
        const float N01 = Hash2D(Wx0, Wy1, InSeed);
        const float N11 = Hash2D(Wx1, Wy1, InSeed);

        const float Nx0 = Lerp(N00, N10, U);
        const float Nx1 = Lerp(N01, N11, U);
        return Lerp(Nx0, Nx1, V);
    }

    // 周期无缝多倍频 FBM 噪声 -> [0, 1]
    float PeriodicFbm(
        float InU,
        float InV,
        int32_t InBasePeriodX,
        int32_t InBasePeriodY,
        int32_t InOctaves,
        uint32_t InSeed)
    {
        float Sum = 0.0f;
        float Amp = 0.5f;
        float Norm = 0.0f;
        int32_t Px = InBasePeriodX;
        int32_t Py = InBasePeriodY;

        for (int32_t Oct = 0; Oct < InOctaves; ++Oct)
        {
            Sum += Amp * PeriodicValueNoise(InU, InV, Px, Py, InSeed + static_cast<uint32_t>(Oct) * 97U);
            Norm += Amp;
            Amp *= 0.5f;
            Px *= 2;
            Py *= 2;
        }
        return (Norm > 0.0f) ? (Sum / Norm) : 0.0f;
    }

    // 根据无缝环绕的高度场通过 Sobel 卷积生成切线空间法线贴图 (R8G8B8A8_UNORM)
    FTextureData BuildNormalMapFromHeight(
        const std::vector<float>& InHeight,
        uint32_t InWidth,
        uint32_t InHeightPx,
        float InStrength)
    {
        FTextureData NormalTex{};
        NormalTex.Width = InWidth;
        NormalTex.Height = InHeightPx;
        NormalTex.Format = ERHIFormat::R8G8B8A8_UNORM;
        NormalTex.Pixels.resize(static_cast<size_t>(InWidth) * InHeightPx * 4);

        auto SampleH = [&](int32_t InX, int32_t InY) -> float
        {
            const uint32_t Wx = static_cast<uint32_t>(WrapMod(InX, static_cast<int32_t>(InWidth)));
            const uint32_t Wy = static_cast<uint32_t>(WrapMod(InY, static_cast<int32_t>(InHeightPx)));
            return InHeight[static_cast<size_t>(Wy) * InWidth + Wx];
        };

        for (uint32_t y = 0; y < InHeightPx; ++y)
        {
            for (uint32_t x = 0; x < InWidth; ++x)
            {
                const int32_t Ix = static_cast<int32_t>(x);
                const int32_t Iy = static_cast<int32_t>(y);

                const float TL = SampleH(Ix - 1, Iy - 1);
                const float T  = SampleH(Ix,     Iy - 1);
                const float TR = SampleH(Ix + 1, Iy - 1);
                const float L  = SampleH(Ix - 1, Iy);
                const float R  = SampleH(Ix + 1, Iy);
                const float BL = SampleH(Ix - 1, Iy + 1);
                const float B  = SampleH(Ix,     Iy + 1);
                const float BR = SampleH(Ix + 1, Iy + 1);

                // Sobel 导数（OpenGL 切线空间约定：+X = +U, +Y = -V）
                const float DhDu = (TR + 2.0f * R + BR) - (TL + 2.0f * L + BL);
                const float DhDv = (BL + 2.0f * B + BR) - (TL + 2.0f * T + TR);

                glm::vec3 N = glm::normalize(glm::vec3(-DhDu * InStrength, DhDv * InStrength, 1.0f));

                const size_t Idx = (static_cast<size_t>(y) * InWidth + x) * 4;
                NormalTex.Pixels[Idx + 0] = UnormToByte(N.x * 0.5f + 0.5f);
                NormalTex.Pixels[Idx + 1] = UnormToByte(N.y * 0.5f + 0.5f);
                NormalTex.Pixels[Idx + 2] = UnormToByte(N.z * 0.5f + 0.5f);
                NormalTex.Pixels[Idx + 3] = 255;
            }
        }

        return NormalTex;
    }

    FPbrTextureSet AllocatePbrSet(uint32_t InSize)
    {
        FPbrTextureSet Set{};
        const size_t ByteCount = static_cast<size_t>(InSize) * InSize * 4;

        Set.Albedo.Width = InSize;
        Set.Albedo.Height = InSize;
        Set.Albedo.Format = ERHIFormat::R8G8B8A8_SRGB;
        Set.Albedo.Pixels.resize(ByteCount);

        Set.Orm.Width = InSize;
        Set.Orm.Height = InSize;
        Set.Orm.Format = ERHIFormat::R8G8B8A8_UNORM;
        Set.Orm.Pixels.resize(ByteCount);

        return Set;
    }
}

uint32_t FTextureGenerator::CalculateMipLevels(uint32_t InWidth, uint32_t InHeight)
{
    const uint32_t MaxDim = std::max(InWidth, InHeight);
    if (MaxDim <= 1)
    {
        return 1;
    }
    return static_cast<uint32_t>(std::floor(std::log2(static_cast<double>(MaxDim)))) + 1U;
}

FTextureData FTextureGenerator::CreateDefaultWhite()
{
    FTextureData Tex{};
    Tex.Width = 1;
    Tex.Height = 1;
    Tex.Format = ERHIFormat::R8G8B8A8_SRGB;
    Tex.Pixels = { 255, 255, 255, 255 };
    return Tex;
}

FTextureData FTextureGenerator::CreateDefaultNormal()
{
    FTextureData Tex{};
    Tex.Width = 1;
    Tex.Height = 1;
    Tex.Format = ERHIFormat::R8G8B8A8_UNORM;
    Tex.Pixels = { 128, 128, 255, 255 };
    return Tex;
}

FTextureData FTextureGenerator::CreateDefaultOrm()
{
    FTextureData Tex{};
    Tex.Width = 1;
    Tex.Height = 1;
    Tex.Format = ERHIFormat::R8G8B8A8_UNORM;
    Tex.Pixels = { 255, 204, 0, 255 }; // AO=1.0, Roughness=0.8, Metallic=0.0
    return Tex;
}

// =============================================================================
// 1. StoneBrick - 建筑石砌砖墙（深灰浆沟槽、逐块色调变化、粗糙岩石微起伏）
// =============================================================================
FPbrTextureSet FTextureGenerator::CreateStoneBrick(uint32_t InSize)
{
    FPbrTextureSet Set = AllocatePbrSet(InSize);
    std::vector<float> HeightMap(static_cast<size_t>(InSize) * InSize, 0.0f);

    constexpr int32_t Rows = 8;
    constexpr int32_t Cols = 4;

    for (uint32_t y = 0; y < InSize; ++y)
    {
        const float V = static_cast<float>(y) / static_cast<float>(InSize);
        for (uint32_t x = 0; x < InSize; ++x)
        {
            const float U = static_cast<float>(x) / static_cast<float>(InSize);

            // 轻微的低频扰动模拟手工石砖边缘微不规则感
            const float WarpU = (PeriodicFbm(U, V, 8, 8, 2, 101) - 0.5f) * 0.008f;
            const float WarpV = (PeriodicFbm(U, V, 8, 8, 2, 202) - 0.5f) * 0.008f;
            const float Su = U + WarpU;
            const float Sv = V + WarpV;

            const float RowCoord = Sv * static_cast<float>(Rows);
            const int32_t RowIdx = WrapMod(static_cast<int32_t>(std::floor(RowCoord)), Rows);
            const float RowFrac = RowCoord - std::floor(RowCoord);

            const float RowOffset = (RowIdx & 1) ? 0.5f : 0.0f;
            const float ColCoord = Su * static_cast<float>(Cols) + RowOffset;
            const int32_t ColIdx = WrapMod(static_cast<int32_t>(std::floor(ColCoord)), Cols);
            const float ColFrac = ColCoord - std::floor(ColCoord);

            // 砖缝距离与倒角过渡
            const float DistY = std::min(RowFrac, 1.0f - RowFrac);
            const float DistX = std::min(ColFrac, 1.0f - ColFrac) * (static_cast<float>(Rows) / static_cast<float>(Cols));
            const float EdgeDist = std::min(DistX, DistY);

            const float MortarMask = Smoothstep(0.032f, 0.088f, EdgeDist); // 0=灰浆, 1=砖面
            const float BevelMask = Smoothstep(0.055f, 0.145f, EdgeDist);

            // 每块砖的独立色调与高度偏差
            const float BrickRandA = Hash2D(ColIdx, RowIdx, 303);
            const float BrickRandB = Hash2D(ColIdx, RowIdx, 404);
            const float BrickHeightBias = (BrickRandB - 0.5f) * 0.08f;

            // 石材表面颗粒与孔洞噪声
            const float CoarseGrain = PeriodicFbm(U, V, 12, 12, 4, 505);
            const float FinePits = PeriodicFbm(U, V, 32, 32, 3, 606);
            const float MortarGrain = PeriodicFbm(U, V, 24, 24, 3, 707);

            const float BrickHeight = 0.78f + BrickHeightBias + (CoarseGrain - 0.5f) * 0.14f + (FinePits - 0.5f) * 0.07f;
            const float MortarHeight = 0.08f + MortarGrain * 0.08f;
            const float Height = Lerp(MortarHeight, BrickHeight, MortarMask * (0.45f + 0.55f * BevelMask));
            HeightMap[static_cast<size_t>(y) * InSize + x] = Clamp01(Height);

            // 暖砂岩 / 建筑灰石色板 (线性空间)
            const glm::vec3 PaletteA(0.36f, 0.31f, 0.25f);
            const glm::vec3 PaletteB(0.50f, 0.41f, 0.32f);
            const glm::vec3 PaletteC(0.30f, 0.29f, 0.28f);
            glm::vec3 BrickColor = (BrickRandA < 0.65f)
                ? LerpVec3(PaletteA, PaletteB, BrickRandA / 0.65f)
                : LerpVec3(PaletteA, PaletteC, (BrickRandA - 0.65f) / 0.35f);

            BrickColor *= (0.82f + CoarseGrain * 0.34f);
            BrickColor *= (0.90f + FinePits * 0.16f);

            const glm::vec3 MortarColor = glm::vec3(0.14f, 0.135f, 0.125f) * (0.82f + MortarGrain * 0.36f);
            const glm::vec3 Albedo = LerpVec3(MortarColor, BrickColor, MortarMask);

            const float Ao = Lerp(0.30f, 0.88f + 0.12f * BevelMask, MortarMask);
            const float Roughness = Lerp(0.95f, Clamp01(0.64f + (1.0f - CoarseGrain) * 0.22f + BrickRandB * 0.08f), MortarMask);
            const float Metallic = 0.0f;

            const size_t Idx = (static_cast<size_t>(y) * InSize + x) * 4;
            Set.Albedo.Pixels[Idx + 0] = LinearToSrgbByte(Albedo.r);
            Set.Albedo.Pixels[Idx + 1] = LinearToSrgbByte(Albedo.g);
            Set.Albedo.Pixels[Idx + 2] = LinearToSrgbByte(Albedo.b);
            Set.Albedo.Pixels[Idx + 3] = 255;

            Set.Orm.Pixels[Idx + 0] = UnormToByte(Ao);
            Set.Orm.Pixels[Idx + 1] = UnormToByte(Roughness);
            Set.Orm.Pixels[Idx + 2] = UnormToByte(Metallic);
            Set.Orm.Pixels[Idx + 3] = 255;
        }
    }

    Set.Normal = BuildNormalMapFromHeight(HeightMap, InSize, InSize, 3.6f);
    return Set;
}

// =============================================================================
// 2. BrushedMetal - 各向异性拉丝金属（横向细拉丝纹、微划痕、全金属度）
// =============================================================================
FPbrTextureSet FTextureGenerator::CreateBrushedMetal(uint32_t InSize)
{
    FPbrTextureSet Set = AllocatePbrSet(InSize);
    std::vector<float> HeightMap(static_cast<size_t>(InSize) * InSize, 0.0f);

    for (uint32_t y = 0; y < InSize; ++y)
    {
        const float V = static_cast<float>(y) / static_cast<float>(InSize);
        for (uint32_t x = 0; x < InSize; ++x)
        {
            const float U = static_cast<float>(x) / static_cast<float>(InSize);

            // 高纵横比各向异性拉丝条纹
            const float StreakWide = PeriodicValueNoise(U, V, 4, 96, 1101);
            const float StreakFine = PeriodicValueNoise(U, V, 8, 224, 1202);
            const float StreakMicro = PeriodicValueNoise(U, V, 16, 320, 1303);
            const float Brush = StreakWide * 0.45f + StreakFine * 0.38f + StreakMicro * 0.17f;

            // 细微交叉划痕（斜向周期坐标）
            const float ScratchCoordA = U * 2.0f + V * 1.0f;
            const float ScratchCoordB = U * 1.0f - V * 2.0f;
            const float ScratchNoiseA = PeriodicValueNoise(ScratchCoordA, V * 3.0f, 6, 48, 1404);
            const float ScratchNoiseB = PeriodicValueNoise(ScratchCoordB, U * 2.0f, 8, 36, 1505);
            const float Scratch = Smoothstep(0.86f, 0.96f, ScratchNoiseA) * 0.6f
                                + Smoothstep(0.88f, 0.97f, ScratchNoiseB) * 0.4f;

            // 大尺度金属氧化/光泽微变化
            const float MacroVar = PeriodicFbm(U, V, 4, 4, 3, 1606);

            const float Height = 0.55f + (Brush - 0.5f) * 0.34f - Scratch * 0.25f + (MacroVar - 0.5f) * 0.08f;
            HeightMap[static_cast<size_t>(y) * InSize + x] = Clamp01(Height);

            // 保持中性高亮金属基色，方便通过材质 BaseColorFactor 染成金/铜/钢/钴蓝
            const float Lum = Clamp01(0.76f + Brush * 0.18f + (MacroVar - 0.5f) * 0.06f - Scratch * 0.10f);
            const glm::vec3 Albedo(Lum, Lum * 0.99f, Lum * 0.97f);

            const float Ao = Clamp01(0.88f + Brush * 0.12f - Scratch * 0.18f);
            const float Roughness = Clamp01(0.18f + (1.0f - Brush) * 0.16f + Scratch * 0.22f + (MacroVar - 0.5f) * 0.06f);
            const float Metallic = 1.0f;

            const size_t Idx = (static_cast<size_t>(y) * InSize + x) * 4;
            Set.Albedo.Pixels[Idx + 0] = LinearToSrgbByte(Albedo.r);
            Set.Albedo.Pixels[Idx + 1] = LinearToSrgbByte(Albedo.g);
            Set.Albedo.Pixels[Idx + 2] = LinearToSrgbByte(Albedo.b);
            Set.Albedo.Pixels[Idx + 3] = 255;

            Set.Orm.Pixels[Idx + 0] = UnormToByte(Ao);
            Set.Orm.Pixels[Idx + 1] = UnormToByte(Roughness);
            Set.Orm.Pixels[Idx + 2] = UnormToByte(Metallic);
            Set.Orm.Pixels[Idx + 3] = 255;
        }
    }

    Set.Normal = BuildNormalMapFromHeight(HeightMap, InSize, InSize, 1.8f);
    return Set;
}

// =============================================================================
// 3. TechHexPanel - 科幻六边形装甲板（无缝周期六边形拼接、倒角接缝、金属铆钉）
// =============================================================================
FPbrTextureSet FTextureGenerator::CreateTechHexPanel(uint32_t InSize)
{
    FPbrTextureSet Set = AllocatePbrSet(InSize);
    std::vector<float> HeightMap(static_cast<size_t>(InSize) * InSize, 0.0f);

    // 4x7 周期矩形六边形晶格：3*4 / (sqrt(3)*7) ≈ 0.99，严格无缝平铺且接近正六边形
    constexpr int32_t CellCols = 4;
    constexpr int32_t CellRows = 7;
    constexpr float ScaleX = 3.0f;
    constexpr float ScaleY = 1.7320508f; // sqrt(3)

    // 六边形内部铆钉方向（6 个角点方向）
    std::array<glm::vec2, 6> RivetOffsets{};
    for (int i = 0; i < 6; ++i)
    {
        const float Angle = static_cast<float>(i) * (TWO_PI / 6.0f);
        RivetOffsets[i] = glm::vec2(std::cos(Angle), std::sin(Angle)) * 0.62f;
    }

    for (uint32_t y = 0; y < InSize; ++y)
    {
        const float V = static_cast<float>(y) / static_cast<float>(InSize);
        for (uint32_t x = 0; x < InSize; ++x)
        {
            const float U = static_cast<float>(x) / static_cast<float>(InSize);

            const float Gx = U * static_cast<float>(CellCols);
            const float Gy = V * static_cast<float>(CellRows);
            const int32_t BaseIx = static_cast<int32_t>(std::floor(Gx));
            const int32_t BaseIy = static_cast<int32_t>(std::floor(Gy));

            float BestDist1 = 1e9f;
            float BestDist2 = 1e9f;
            glm::vec2 BestLocal(0.0f);
            int32_t BestCellX = 0;
            int32_t BestCellY = 0;

            for (int32_t Dy = -1; Dy <= 1; ++Dy)
            {
                for (int32_t Dx = -1; Dx <= 1; ++Dx)
                {
                    const int32_t Cx = BaseIx + Dx;
                    const int32_t Cy = BaseIy + Dy;

                    // 每个周期矩形晶格含两个六边形中心：(Cx, Cy) 与 (Cx+0.5, Cy+0.5)
                    for (int32_t Sub = 0; Sub < 2; ++Sub)
                    {
                        const float Offset = (Sub == 0) ? 0.0f : 0.5f;
                        const float CenterX = static_cast<float>(Cx) + Offset;
                        const float CenterY = static_cast<float>(Cy) + Offset;

                        const glm::vec2 Diff(
                            (Gx - CenterX) * ScaleX,
                            (Gy - CenterY) * ScaleY);
                        const float Dist = glm::length(Diff);

                        if (Dist < BestDist1)
                        {
                            BestDist2 = BestDist1;
                            BestDist1 = Dist;
                            BestLocal = Diff;
                            BestCellX = WrapMod(Cx * 2 + Sub, CellCols * 2);
                            BestCellY = WrapMod(Cy * 2 + Sub, CellRows * 2);
                        }
                        else if (Dist < BestDist2)
                        {
                            BestDist2 = Dist;
                        }
                    }
                }
            }

            // 到六边形接缝的精确垂直距离
            const float EdgeDist = 0.5f * (BestDist2 - BestDist1);
            const float PanelMask = Smoothstep(0.040f, 0.095f, EdgeDist); // 0=接缝沟槽, 1=装甲板
            const float TrimMask = Smoothstep(0.065f, 0.105f, EdgeDist) * (1.0f - Smoothstep(0.165f, 0.215f, EdgeDist));
            const float InnerRecess = Smoothstep(0.185f, 0.235f, EdgeDist);

            // 检查 6 颗铆钉
            float RivetMask = 0.0f;
            for (const glm::vec2& Offset : RivetOffsets)
            {
                const float D = glm::length(BestLocal - Offset);
                RivetMask = std::max(RivetMask, 1.0f - Smoothstep(0.055f, 0.095f, D));
            }

            // 单元格内部细微纹理与逐片色差
            const float CellHash = Hash2D(BestCellX, BestCellY, 2101);
            const float MicroNoise = PeriodicFbm(U, V, 24, 24, 3, 2202);
            const float FineBrush = PeriodicValueNoise(U, V, 64, 16, 2303);

            // 高度合成：深接缝 -> 凸起金属倒角边框 -> 微凹复合面板 -> 凸起铆钉
            float Height = Lerp(0.06f, 0.88f, PanelMask);
            Height = Lerp(Height, 0.72f + (FineBrush - 0.5f) * 0.04f, InnerRecess);
            Height += TrimMask * 0.10f;
            Height = Lerp(Height, 0.99f, RivetMask);
            HeightMap[static_cast<size_t>(y) * InSize + x] = Clamp01(Height);

            // 颜色合成：暗缝 + 亮钛金属边框/铆钉 + 深枪灰复合材料板芯 + 科技感青蓝细装饰槽
            const glm::vec3 SeamColor(0.03f, 0.04f, 0.055f);
            const glm::vec3 FrameColor(0.56f, 0.60f, 0.66f);
            const glm::vec3 InteriorBase = LerpVec3(
                glm::vec3(0.14f, 0.17f, 0.21f),
                glm::vec3(0.22f, 0.26f, 0.31f),
                CellHash);
            const glm::vec3 InteriorColor = InteriorBase * (0.88f + MicroNoise * 0.20f);
            const glm::vec3 AccentColor(0.10f, 0.52f, 0.72f);

            const float AccentRing = Smoothstep(0.165f, 0.185f, EdgeDist) * (1.0f - Smoothstep(0.185f, 0.205f, EdgeDist));

            glm::vec3 Albedo = LerpVec3(SeamColor, FrameColor, PanelMask);
            Albedo = LerpVec3(Albedo, InteriorColor, InnerRecess);
            Albedo = LerpVec3(Albedo, AccentColor, AccentRing * 0.85f);
            Albedo = LerpVec3(Albedo, glm::vec3(0.74f, 0.77f, 0.82f), RivetMask);

            const float Ao = Clamp01(Lerp(0.22f, 0.96f, PanelMask) - AccentRing * 0.18f + RivetMask * 0.04f);
            float Roughness = Lerp(0.90f, 0.24f, PanelMask);
            Roughness = Lerp(Roughness, 0.44f + MicroNoise * 0.14f, InnerRecess);
            Roughness = Lerp(Roughness, 0.18f, RivetMask);

            float Metallic = Lerp(0.18f, 0.92f, PanelMask);
            Metallic = Lerp(Metallic, 0.32f, InnerRecess);
            Metallic = Lerp(Metallic, 0.96f, RivetMask);

            const size_t Idx = (static_cast<size_t>(y) * InSize + x) * 4;
            Set.Albedo.Pixels[Idx + 0] = LinearToSrgbByte(Albedo.r);
            Set.Albedo.Pixels[Idx + 1] = LinearToSrgbByte(Albedo.g);
            Set.Albedo.Pixels[Idx + 2] = LinearToSrgbByte(Albedo.b);
            Set.Albedo.Pixels[Idx + 3] = 255;

            Set.Orm.Pixels[Idx + 0] = UnormToByte(Ao);
            Set.Orm.Pixels[Idx + 1] = UnormToByte(Roughness);
            Set.Orm.Pixels[Idx + 2] = UnormToByte(Metallic);
            Set.Orm.Pixels[Idx + 3] = 255;
        }
    }

    Set.Normal = BuildNormalMapFromHeight(HeightMap, InSize, InSize, 3.2f);
    return Set;
}

// =============================================================================
// 4. PolishedMarble - 抛光纹理大理石（域扭曲 FBM 矿脉、低粗糙度抛光石面）
// =============================================================================
FPbrTextureSet FTextureGenerator::CreatePolishedMarble(uint32_t InSize)
{
    FPbrTextureSet Set = AllocatePbrSet(InSize);
    std::vector<float> HeightMap(static_cast<size_t>(InSize) * InSize, 0.0f);

    for (uint32_t y = 0; y < InSize; ++y)
    {
        const float V = static_cast<float>(y) / static_cast<float>(InSize);
        for (uint32_t x = 0; x < InSize; ++x)
        {
            const float U = static_cast<float>(x) / static_cast<float>(InSize);

            // 两级域扭曲 FBM 生成有机矿脉
            const float WarpX = PeriodicFbm(U, V, 4, 4, 4, 3101);
            const float WarpY = PeriodicFbm(U + 0.37f, V + 0.19f, 4, 4, 4, 3202);
            const float Turb = PeriodicFbm(U + WarpX * 0.28f, V + WarpY * 0.28f, 6, 6, 5, 3303);

            // 周期相位的正弦脊线提取主矿脉与细金脉
            const float PhaseMain = (U * 2.0f + V * 1.0f + Turb * 1.85f) * TWO_PI;
            const float RidgeMain = 1.0f - std::abs(std::sin(PhaseMain));
            const float PrimaryVein = std::pow(Clamp01(RidgeMain), 7.0f);

            const float PhaseSub = (U * 1.0f - V * 2.0f + Turb * 2.6f) * TWO_PI;
            const float RidgeSub = 1.0f - std::abs(std::sin(PhaseSub));
            const float SecondaryVein = std::pow(Clamp01(RidgeSub), 11.0f);

            const float Cloud = PeriodicFbm(U, V, 5, 5, 4, 3404);
            const float Crystal = PeriodicValueNoise(U, V, 48, 48, 3505);

            // 矿脉处轻微凹陷，形成抛光大理石微裂纹法线
            const float Height = 0.85f - PrimaryVein * 0.28f - SecondaryVein * 0.14f + (Cloud - 0.5f) * 0.06f;
            HeightMap[static_cast<size_t>(y) * InSize + x] = Clamp01(Height);

            const glm::vec3 IvoryBase = LerpVec3(
                glm::vec3(0.74f, 0.72f, 0.68f),
                glm::vec3(0.88f, 0.86f, 0.81f),
                Cloud);
            const glm::vec3 DarkVeinColor(0.16f, 0.17f, 0.19f);
            const glm::vec3 GoldVeinColor(0.56f, 0.44f, 0.24f);

            glm::vec3 Albedo = LerpVec3(IvoryBase, DarkVeinColor, PrimaryVein * 0.82f);
            Albedo = LerpVec3(Albedo, GoldVeinColor, SecondaryVein * 0.65f);
            Albedo *= (0.96f + Crystal * 0.06f);

            const float Ao = Clamp01(0.96f - PrimaryVein * 0.16f - SecondaryVein * 0.06f);
            const float Roughness = Clamp01(0.09f + Cloud * 0.06f + PrimaryVein * 0.28f + SecondaryVein * 0.16f);
            const float Metallic = 0.0f;

            const size_t Idx = (static_cast<size_t>(y) * InSize + x) * 4;
            Set.Albedo.Pixels[Idx + 0] = LinearToSrgbByte(Albedo.r);
            Set.Albedo.Pixels[Idx + 1] = LinearToSrgbByte(Albedo.g);
            Set.Albedo.Pixels[Idx + 2] = LinearToSrgbByte(Albedo.b);
            Set.Albedo.Pixels[Idx + 3] = 255;

            Set.Orm.Pixels[Idx + 0] = UnormToByte(Ao);
            Set.Orm.Pixels[Idx + 1] = UnormToByte(Roughness);
            Set.Orm.Pixels[Idx + 2] = UnormToByte(Metallic);
            Set.Orm.Pixels[Idx + 3] = 255;
        }
    }

    Set.Normal = BuildNormalMapFromHeight(HeightMap, InSize, InSize, 1.5f);
    return Set;
}

// =============================================================================
// 5. CheckeredFloor - 建筑抛光石材地砖（倒角勾缝、交替深浅石板、逐块粗糙度变化）
// =============================================================================
FPbrTextureSet FTextureGenerator::CreateCheckeredFloor(uint32_t InSize)
{
    FPbrTextureSet Set = AllocatePbrSet(InSize);
    std::vector<float> HeightMap(static_cast<size_t>(InSize) * InSize, 0.0f);

    constexpr int32_t TilesPerAxis = 4;

    for (uint32_t y = 0; y < InSize; ++y)
    {
        const float V = static_cast<float>(y) / static_cast<float>(InSize);
        for (uint32_t x = 0; x < InSize; ++x)
        {
            const float U = static_cast<float>(x) / static_cast<float>(InSize);

            const float Tx = U * static_cast<float>(TilesPerAxis);
            const float Ty = V * static_cast<float>(TilesPerAxis);
            const int32_t Ix = WrapMod(static_cast<int32_t>(std::floor(Tx)), TilesPerAxis);
            const int32_t Iy = WrapMod(static_cast<int32_t>(std::floor(Ty)), TilesPerAxis);
            const float Fx = Tx - std::floor(Tx);
            const float Fy = Ty - std::floor(Ty);

            const float EdgeDist = std::min(std::min(Fx, 1.0f - Fx), std::min(Fy, 1.0f - Fy));
            const float GroutMask = Smoothstep(0.018f, 0.042f, EdgeDist); // 0=勾缝, 1=地砖
            const float Bevel = Smoothstep(0.028f, 0.078f, EdgeDist);

            const bool bLightTile = ((Ix + Iy) & 1) == 0;
            const float TileRand = Hash2D(Ix, Iy, 4101);
            const float StoneGrain = PeriodicFbm(U, V, 16, 16, 4, 4202);
            const float FineSpeckle = PeriodicFbm(U, V, 40, 40, 2, 4303);

            const float TileHeight = 0.84f + (TileRand - 0.5f) * 0.04f + (StoneGrain - 0.5f) * 0.05f;
            const float Height = Lerp(0.12f, TileHeight, GroutMask * (0.4f + 0.6f * Bevel));
            HeightMap[static_cast<size_t>(y) * InSize + x] = Clamp01(Height);

            const glm::vec3 LightStone = glm::vec3(0.46f, 0.45f, 0.43f) * (0.88f + StoneGrain * 0.20f) * (0.94f + TileRand * 0.12f);
            const glm::vec3 DarkStone = glm::vec3(0.13f, 0.145f, 0.17f) * (0.84f + StoneGrain * 0.28f) * (0.92f + TileRand * 0.14f);
            const glm::vec3 GroutColor(0.075f, 0.075f, 0.08f);

            glm::vec3 TileColor = bLightTile ? LightStone : DarkStone;
            TileColor *= (0.95f + FineSpeckle * 0.10f);
            const glm::vec3 Albedo = LerpVec3(GroutColor, TileColor, GroutMask);

            const float Ao = Lerp(0.32f, 0.90f + 0.10f * Bevel, GroutMask);
            const float BaseRough = bLightTile ? 0.26f : 0.34f;
            const float TileRough = Clamp01(BaseRough + (TileRand - 0.5f) * 0.12f + (StoneGrain - 0.5f) * 0.12f);
            const float Roughness = Lerp(0.92f, TileRough, GroutMask);
            const float Metallic = Lerp(0.0f, 0.04f, GroutMask);

            const size_t Idx = (static_cast<size_t>(y) * InSize + x) * 4;
            Set.Albedo.Pixels[Idx + 0] = LinearToSrgbByte(Albedo.r);
            Set.Albedo.Pixels[Idx + 1] = LinearToSrgbByte(Albedo.g);
            Set.Albedo.Pixels[Idx + 2] = LinearToSrgbByte(Albedo.b);
            Set.Albedo.Pixels[Idx + 3] = 255;

            Set.Orm.Pixels[Idx + 0] = UnormToByte(Ao);
            Set.Orm.Pixels[Idx + 1] = UnormToByte(Roughness);
            Set.Orm.Pixels[Idx + 2] = UnormToByte(Metallic);
            Set.Orm.Pixels[Idx + 3] = 255;
        }
    }

    Set.Normal = BuildNormalMapFromHeight(HeightMap, InSize, InSize, 2.8f);
    return Set;
}
