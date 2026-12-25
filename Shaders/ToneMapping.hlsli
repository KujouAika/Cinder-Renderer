// =============================================================================
// ToneMapping.hlsli - 电影级与 PBR 色调映射算子 + Rec.2020 / ST2084 PQ / sRGB 输出编码
//   - ToneMapper 0: ACES Filmic (Stephen Hill 拟合 sRGB -> AP1/RRT+ODT -> sRGB)
//   - ToneMapper 1: AgX (Troy Sobotka Inset/Outset + log2 EV + 6 阶 Sigmoid)
//   - ToneMapper 2: Khronos PBR Neutral (2024 标准)
//   - ToneMapper 3: None / Linear Clamp
// =============================================================================

static const float3x3 ACES_INPUT_MAT = float3x3(
    0.59719, 0.35458, 0.04823,
    0.07600, 0.90834, 0.01566,
    0.02840, 0.13383, 0.83777
);

static const float3x3 ACES_OUTPUT_MAT = float3x3(
     1.60475, -0.53108, -0.07367,
    -0.10208,  1.10813, -0.00605,
    -0.00327, -0.07276,  1.07602
);

float3 RrtAndOdtFit(float3 V)
{
    const float3 A = V * (V + 0.0245786) - 0.000090537;
    const float3 B = V * (0.983729 * V + 0.4329510) + 0.238081;
    return A / B;
}

// 0: Stephen Hill 拟合 ACES Filmic
float3 ToneMapACES(float3 Color)
{
    Color = max(Color, 0.0);
    Color = mul(ACES_INPUT_MAT, Color);
    Color = RrtAndOdtFit(Color);
    Color = mul(ACES_OUTPUT_MAT, Color);
    return saturate(Color);
}

// 1: Troy Sobotka AgX (log2 EV 压缩 + 6 阶多项式 Sigmoid + Outset)
static const float3x3 AGX_INSET_MAT = float3x3(
    0.842479062253094,  0.0784335999999992, 0.0792237451477643,
    0.0423282422610123, 0.878468636469772,  0.0791661274605434,
    0.0423756549057051, 0.0784336,          0.879142973793104
);

static const float3x3 AGX_OUTSET_MAT = float3x3(
     1.19687900512017,   -0.0980208811401368, -0.0990297440797205,
    -0.0528968517574562,  1.15190312990417,   -0.0989611768448433,
    -0.0529716355144438, -0.0980434501171241,  1.15107367264116
);

float3 AgXDefaultContrastApprox(float3 X)
{
    const float3 X2 = X * X;
    const float3 X4 = X2 * X2;
    return  15.5     * X4 * X2
          - 40.14    * X4 * X
          + 31.96    * X4
          - 6.868    * X2 * X
          + 0.4298   * X2
          + 0.1191   * X
          - 0.00232;
}

float3 ToneMapAgX(float3 Color)
{
    const float MinEv = -12.47393;
    const float MaxEv =  4.026069;

    Color = max(Color, 1e-6);
    Color = mul(AGX_INSET_MAT, Color);
    Color = clamp(log2(max(Color, 1e-10)), MinEv, MaxEv);
    Color = (Color - MinEv) / (MaxEv - MinEv);
    Color = AgXDefaultContrastApprox(Color);
    Color = mul(AGX_OUTSET_MAT, Color);
    // AgX Sigmoid 输出为显示编码 (近似 Gamma 2.2)，还原回线性空间以便统一后级 sRGB/PQ 编码
    return pow(saturate(Color), 2.2);
}

// 2: Khronos PBR Neutral (2024 精确规范)
float3 ToneMapPbrNeutral(float3 Color)
{
    Color = max(Color, 0.0);
    const float StartCompression = 0.8 - 0.04;
    const float Desaturation = 0.15;

    const float X = min(Color.r, min(Color.g, Color.b));
    const float Offset = (X < 0.08) ? (X - 6.25 * X * X) : 0.04;
    Color -= Offset;

    const float Peak = max(Color.r, max(Color.g, Color.b));
    if (Peak < StartCompression)
    {
        return max(Color, 0.0);
    }

    const float D = 1.0 - StartCompression;
    const float NewPeak = 1.0 - D * D / (Peak + D - StartCompression);
    Color *= NewPeak / Peak;

    const float G = 1.0 - 1.0 / (Desaturation * (Peak - NewPeak) + 1.0);
    return saturate(lerp(Color, float3(NewPeak, NewPeak, NewPeak), G));
}

float3 ApplySdrToneMapper(float3 HdrLinear, uint ToneMapper)
{
    if (ToneMapper == 0u)
    {
        return ToneMapACES(HdrLinear);
    }
    if (ToneMapper == 1u)
    {
        return ToneMapAgX(HdrLinear);
    }
    if (ToneMapper == 2u)
    {
        return ToneMapPbrNeutral(HdrLinear);
    }
    return saturate(HdrLinear);
}

// HDR10 高动态范围色调映射：中灰遵循所选算子美学曲线，高光向 PeakNits 平滑滚降（不做硬 1.0 SDR 截断）
float3 ApplyHdr10ToneMap(float3 HdrLinear, uint ToneMapper, float PaperWhiteNits, float PeakLuminanceNits)
{
    const float PeakRatio = max(PeakLuminanceNits / max(PaperWhiteNits, 1.0), 1.0);
    const float3 SafeHdr = max(HdrLinear, 0.0);

    if (ToneMapper == 3u)
    {
        return min(SafeHdr, PeakRatio);
    }

    const float3 BaseSdr = ApplySdrToneMapper(SafeHdr, ToneMapper);
    const float PeakIn = max(SafeHdr.r, max(SafeHdr.g, SafeHdr.b));
    const float Excess = max(PeakIn - 0.85, 0.0);
    const float HdrHeadroom = 1.0 + (PeakRatio - 1.0) * (Excess / (Excess + 2.5));
    return BaseSdr * HdrHeadroom;
}

// Rec.709 (sRGB 线性) -> Rec.2020 (BT.2020 线性) 广色域矩阵
static const float3x3 REC709_TO_REC2020_MAT = float3x3(
    0.6274040, 0.3292820, 0.0433136,
    0.0690970, 0.9195400, 0.0113612,
    0.0163916, 0.0880132, 0.8955950
);

float3 ConvertRec709ToRec2020(float3 LinearRec709)
{
    return max(mul(REC709_TO_REC2020_MAT, max(LinearRec709, 0.0)), 0.0);
}

// SMPTE ST 2084 PQ 逆 EOTF (输入为归一化到 [0..1] 的 10000 nits 线性亮度)
float3 LinearToPQ(float3 LinearNorm10000)
{
    const float M1 = 2610.0 / 16384.0;
    const float M2 = 2523.0 / 32.0;
    const float C1 = 3424.0 / 4096.0;
    const float C2 = 2413.0 / 128.0;
    const float C3 = 2392.0 / 128.0;

    const float3 Lp = pow(saturate(LinearNorm10000), M1);
    return pow(saturate((C1 + C2 * Lp) / (1.0 + C3 * Lp)), M2);
}

// IEC 61966-2-1 精确 sRGB 编码（用于非 sRGB 的 10-bit SDR 交换链）
float3 LinearToSrgb(float3 LinearColor)
{
    const float3 C = saturate(LinearColor);
    const float3 Lo = C * 12.92;
    const float3 Hi = 1.055 * pow(max(C, 1e-6), 1.0 / 2.4) - 0.055;
    return lerp(Lo, Hi, step(0.0031308, C));
}
