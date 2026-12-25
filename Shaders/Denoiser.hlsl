// =============================================================================
// Denoiser.hlsl - Stage 17 SVGF 风格时空降噪计算管线
//   - 三入口点编译:
//       CSTemporalAccumulate (cs_6_6): 深度逆投影运动向量 + 2x2 双边去遮挡拒绝 + EMA 矩方差估计
//       CSATrousFilter       (cs_6_6): 3 级 (Step=1,2,4) 5x5 B3 样条方差引导保边 À-Trous 小波滤波
//       CSDenoiserComposite  (cs_6_6): 解调反照率重调制合成至 HdrColorTexture UAV 及分屏/调试视图输出
// =============================================================================

[[vk::binding(0, 1)]] Texture2D<float4> gTextures[];
[[vk::binding(0, 2)]] RWTexture2D<float4> gStorageImages[];

// FGpuDenoiserData 字节偏移（严格匹配 C++ static_assert，总长 240 字节）
static const uint64_t DENOISER_INV_VP_OFFSET      = 0ULL;
static const uint64_t DENOISER_PREV_VP_OFFSET     = 64ULL;
static const uint64_t DENOISER_CAMPOS_OFFSET      = 128ULL;
static const uint64_t DENOISER_PREVCAM_OFFSET     = 144ULL;
static const uint64_t DENOISER_META0_OFFSET       = 160ULL; // uint4(ScreenW, ScreenH, bHistoryValid, VizMode)
static const uint64_t DENOISER_META1_OFFSET       = 176ULL; // uint4(bEnableDenoiser, DepthTexId, DirectSpecTexId, RawIndirectTexId)
static const uint64_t DENOISER_META2_OFFSET       = 192ULL; // uint4(DiffuseAlbedoTexId, CurNormalDepthTexId, PrevNormalDepthTexId, PrevHistoryIrradTexId)
static const uint64_t DENOISER_META3_OFFSET       = 208ULL; // uint4(PrevHistoryMomentsTexId, CurHistoryIrradUavId, CurHistoryMomentsUavId, AtrousPingTexId)
static const uint64_t DENOISER_META4_OFFSET       = 224ULL; // uint4(AtrousPongTexId, AtrousPingUavId, AtrousPongUavId, HdrColorUavId)

struct FDenoiserPushConstants
{
    uint64_t DenoiserDataAddr;
    uint StepWidth;
    uint SrcAtrousIndex;
    uint DstAtrousIndex;
    uint PassFlags;
};

[[vk::push_constant]] FDenoiserPushConstants PC;

struct FDenoiserParams
{
    uint ScreenWidth;
    uint ScreenHeight;
    uint bHistoryValid;
    uint VizMode;
    uint bEnableDenoiser;
    uint DepthTexId;
    uint DirectSpecTexId;
    uint RawIndirectTexId;
    uint DiffuseAlbedoTexId;
    uint CurNormalDepthTexId;
    uint PrevNormalDepthTexId;
    uint PrevHistoryIrradTexId;
    uint PrevHistoryMomentsTexId;
    uint CurHistoryIrradUavId;
    uint CurHistoryMomentsUavId;
    uint AtrousPingTexId;
    uint AtrousPongTexId;
    uint AtrousPingUavId;
    uint AtrousPongUavId;
    uint HdrColorUavId;
};

FDenoiserParams LoadDenoiserParams(uint64_t InAddr)
{
    const uint4 M0 = vk::RawBufferLoad<uint4>(InAddr + DENOISER_META0_OFFSET, 16);
    const uint4 M1 = vk::RawBufferLoad<uint4>(InAddr + DENOISER_META1_OFFSET, 16);
    const uint4 M2 = vk::RawBufferLoad<uint4>(InAddr + DENOISER_META2_OFFSET, 16);
    const uint4 M3 = vk::RawBufferLoad<uint4>(InAddr + DENOISER_META3_OFFSET, 16);
    const uint4 M4 = vk::RawBufferLoad<uint4>(InAddr + DENOISER_META4_OFFSET, 16);

    FDenoiserParams P;
    P.ScreenWidth             = M0.x;
    P.ScreenHeight            = M0.y;
    P.bHistoryValid           = M0.z;
    P.VizMode                 = M0.w;
    P.bEnableDenoiser         = M1.x;
    P.DepthTexId              = M1.y;
    P.DirectSpecTexId         = M1.z;
    P.RawIndirectTexId        = M1.w;
    P.DiffuseAlbedoTexId      = M2.x;
    P.CurNormalDepthTexId     = M2.y;
    P.PrevNormalDepthTexId    = M2.z;
    P.PrevHistoryIrradTexId   = M2.w;
    P.PrevHistoryMomentsTexId = M3.x;
    P.CurHistoryIrradUavId    = M3.y;
    P.CurHistoryMomentsUavId  = M3.z;
    P.AtrousPingTexId         = M3.w;
    P.AtrousPongTexId         = M4.x;
    P.AtrousPingUavId         = M4.y;
    P.AtrousPongUavId         = M4.z;
    P.HdrColorUavId           = M4.w;
    return P;
}

float4 DenoiserLoadMulMat4(uint64_t InMatrixAddr, float4 InVec)
{
    const float4 C0 = vk::RawBufferLoad<float4>(InMatrixAddr + 0ULL,  16);
    const float4 C1 = vk::RawBufferLoad<float4>(InMatrixAddr + 16ULL, 16);
    const float4 C2 = vk::RawBufferLoad<float4>(InMatrixAddr + 32ULL, 16);
    const float4 C3 = vk::RawBufferLoad<float4>(InMatrixAddr + 48ULL, 16);
    return C0 * InVec.x + C1 * InVec.y + C2 * InVec.z + C3 * InVec.w;
}

float ComputeLuminance(float3 InColor)
{
    return dot(InColor, float3(0.2126, 0.7152, 0.0722));
}

// =============================================================================
// Pass 1: CSTemporalAccumulate - 运动向量重投影 + 2x2 双边去遮挡拒绝 + 矩方差估计
// =============================================================================
[numthreads(8, 8, 1)]
void CSTemporalAccumulate(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    const FDenoiserParams P = LoadDenoiserParams(PC.DenoiserDataAddr);
    if (DispatchThreadID.x >= P.ScreenWidth || DispatchThreadID.y >= P.ScreenHeight)
    {
        return;
    }

    const int2 Coord = int2(DispatchThreadID.xy);
    const float4 CurNormalDepth = gTextures[NonUniformResourceIndex(P.CurNormalDepthTexId)].Load(int3(Coord, 0));
    const float3 CurNormal = CurNormalDepth.xyz;
    const float CurViewZ = CurNormalDepth.w;

    RWTexture2D<float4> CurHistoryIrradUav   = gStorageImages[NonUniformResourceIndex(P.CurHistoryIrradUavId)];
    RWTexture2D<float4> CurHistoryMomentsUav = gStorageImages[NonUniformResourceIndex(P.CurHistoryMomentsUavId)];
    RWTexture2D<float4> AtrousPingUav        = gStorageImages[NonUniformResourceIndex(P.AtrousPingUavId)];

    // 跳过天空像素
    if (CurViewZ <= 0.0)
    {
        CurHistoryIrradUav[DispatchThreadID.xy]   = float4(0.0, 0.0, 0.0, 0.0);
        CurHistoryMomentsUav[DispatchThreadID.xy] = float4(0.0, 0.0, 0.0, 0.0);
        AtrousPingUav[DispatchThreadID.xy]        = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    const float3 RawIrradiance = max(gTextures[NonUniformResourceIndex(P.RawIndirectTexId)].Load(int3(Coord, 0)).rgb, 0.0);
    const float RawLuma = ComputeLuminance(RawIrradiance);

    // 1. 由 Reverse-Z Depth + InvViewProj 重建世界坐标并投影至上一帧屏幕空间求运动向量
    const float2 ScreenSizeF = float2(float(P.ScreenWidth), float(P.ScreenHeight));
    const float2 CurUV = (float2(Coord) + 0.5) / ScreenSizeF;
    const float2 NDC = CurUV * 2.0 - 1.0;
    const float Depth = gTextures[NonUniformResourceIndex(P.DepthTexId)].Load(int3(Coord, 0)).r;

    const float4 WorldClip = DenoiserLoadMulMat4(PC.DenoiserDataAddr + DENOISER_INV_VP_OFFSET, float4(NDC, Depth, 1.0));
    const float3 WorldPos = WorldClip.xyz / max(abs(WorldClip.w), 1e-6) * sign(WorldClip.w);

    const float4 PrevClip = DenoiserLoadMulMat4(PC.DenoiserDataAddr + DENOISER_PREV_VP_OFFSET, float4(WorldPos, 1.0));
    const float PrevExpectedViewZ = PrevClip.w;
    const float2 PrevNDC = PrevClip.xy / max(abs(PrevClip.w), 1e-6);
    const float2 PrevUV = PrevNDC * 0.5 + 0.5;

    // 2. 2x2 双线性双边重投影采样与深度/法线去遮挡拒绝（消除亚像素拖影与重影）
    float3 PrevIrrSum = float3(0.0, 0.0, 0.0);
    float3 PrevMomSum = float3(0.0, 0.0, 0.0);
    float WeightSum = 0.0;

    if (P.bHistoryValid != 0u &&
        PrevExpectedViewZ > 1e-4 &&
        all(PrevUV >= float2(0.0, 0.0)) &&
        all(PrevUV <= float2(1.0, 1.0)))
    {
        const float2 PrevPixelF = PrevUV * ScreenSizeF - 0.5;
        const int2 BasePx = int2(floor(PrevPixelF));
        const float2 Frac = PrevPixelF - float2(BasePx);

        const float TapWeights[4] = {
            (1.0 - Frac.x) * (1.0 - Frac.y),
            Frac.x * (1.0 - Frac.y),
            (1.0 - Frac.x) * Frac.y,
            Frac.x * Frac.y
        };
        const int2 TapOffsets[4] = {
            int2(0, 0),
            int2(1, 0),
            int2(0, 1),
            int2(1, 1)
        };

        Texture2D<float4> PrevNormalDepthTex = gTextures[NonUniformResourceIndex(P.PrevNormalDepthTexId)];
        Texture2D<float4> PrevIrradTex       = gTextures[NonUniformResourceIndex(P.PrevHistoryIrradTexId)];
        Texture2D<float4> PrevMomentsTex     = gTextures[NonUniformResourceIndex(P.PrevHistoryMomentsTexId)];

        [unroll]
        for (uint t = 0u; t < 4u; ++t)
        {
            const int2 TapPx = BasePx + TapOffsets[t];
            if (TapPx.x < 0 || TapPx.x >= int(P.ScreenWidth) || TapPx.y < 0 || TapPx.y >= int(P.ScreenHeight))
            {
                continue;
            }

            const float4 PrevND = PrevNormalDepthTex.Load(int3(TapPx, 0));
            if (PrevND.w <= 0.0)
            {
                continue;
            }

            const float RelDepthDiff = abs(PrevExpectedViewZ - PrevND.w) / max(PrevExpectedViewZ, 1.0);
            const float NormalDot = dot(CurNormal, PrevND.xyz);
            if (RelDepthDiff < 0.08 && NormalDot > 0.85)
            {
                const float W = TapWeights[t];
                PrevIrrSum += PrevIrradTex.Load(int3(TapPx, 0)).rgb * W;
                PrevMomSum += PrevMomentsTex.Load(int3(TapPx, 0)).rgb * W;
                WeightSum += W;
            }
        }
    }

    // 3. 时序指数移动平均 (EMA) 与一/二阶亮度矩方差估计
    float3 AccumIrradiance = RawIrradiance;
    float M1 = RawLuma;
    float M2 = RawLuma * RawLuma;
    float HistLen = 1.0;
    float Variance = 1.0;

    if (WeightSum > 1e-4)
    {
        const float InvW = 1.0 / WeightSum;
        const float3 PrevIrr = PrevIrrSum * InvW;
        const float3 PrevMom = PrevMomSum * InvW;

        HistLen = min(PrevMom.z + 1.0, 24.0);
        const float Alpha = max(1.0 / HistLen, 0.06);

        AccumIrradiance = lerp(PrevIrr, RawIrradiance, Alpha);
        M1 = lerp(PrevMom.x, RawLuma, Alpha);
        M2 = lerp(PrevMom.y, RawLuma * RawLuma, Alpha);
        Variance = max(0.0, M2 - M1 * M1);
    }

    // 4. 历史帧不足 4 帧时（首帧/去遮挡新显露表面），融合 3x3 局部空间方差以驱动强力 À-Trous 保边降噪
    if (HistLen < 4.0)
    {
        float SumL = 0.0;
        float SumL2 = 0.0;
        float ValidCount = 0.0;

        Texture2D<float4> CurNDTex  = gTextures[NonUniformResourceIndex(P.CurNormalDepthTexId)];
        Texture2D<float4> RawIrrTex = gTextures[NonUniformResourceIndex(P.RawIndirectTexId)];

        [unroll]
        for (int oy = -1; oy <= 1; ++oy)
        {
            [unroll]
            for (int ox = -1; ox <= 1; ++ox)
            {
                const int2 NPx = Coord + int2(ox, oy);
                if (NPx.x < 0 || NPx.x >= int(P.ScreenWidth) || NPx.y < 0 || NPx.y >= int(P.ScreenHeight))
                {
                    continue;
                }

                const float4 N_ND = CurNDTex.Load(int3(NPx, 0));
                if (N_ND.w <= 0.0)
                {
                    continue;
                }

                const float RelZ = abs(CurViewZ - N_ND.w) / max(CurViewZ, 1.0);
                if (RelZ < 0.08 && dot(CurNormal, N_ND.xyz) > 0.85)
                {
                    const float NL = ComputeLuminance(max(RawIrrTex.Load(int3(NPx, 0)).rgb, 0.0));
                    SumL += NL;
                    SumL2 += NL * NL;
                    ValidCount += 1.0;
                }
            }
        }

        if (ValidCount > 1.0)
        {
            const float MeanL = SumL / ValidCount;
            const float SpatialVar = max(0.0, (SumL2 / ValidCount) - MeanL * MeanL);
            Variance = max(Variance, SpatialVar * 1.25);
        }
    }

    CurHistoryIrradUav[DispatchThreadID.xy]   = float4(max(AccumIrradiance, 0.0), 1.0);
    CurHistoryMomentsUav[DispatchThreadID.xy] = float4(M1, M2, HistLen, 1.0);
    AtrousPingUav[DispatchThreadID.xy]        = float4(max(AccumIrradiance, 0.0), max(Variance, 0.0));
}

// =============================================================================
// Pass 2: CSATrousFilter - 5x5 B3 样条方差引导保边 À-Trous 空间小波滤波 (Step=1,2,4)
// =============================================================================
[numthreads(8, 8, 1)]
void CSATrousFilter(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    const FDenoiserParams P = LoadDenoiserParams(PC.DenoiserDataAddr);
    if (DispatchThreadID.x >= P.ScreenWidth || DispatchThreadID.y >= P.ScreenHeight)
    {
        return;
    }

    const int2 Coord = int2(DispatchThreadID.xy);
    const uint SrcTexId = (PC.SrcAtrousIndex == 0u) ? P.AtrousPingTexId : P.AtrousPongTexId;
    const uint DstUavId = (PC.DstAtrousIndex == 0u) ? P.AtrousPingUavId : P.AtrousPongUavId;

    RWTexture2D<float4> DstUav = gStorageImages[NonUniformResourceIndex(DstUavId)];
    Texture2D<float4> CurNDTex = gTextures[NonUniformResourceIndex(P.CurNormalDepthTexId)];
    Texture2D<float4> SrcTex   = gTextures[NonUniformResourceIndex(SrcTexId)];

    const float4 CenterND = CurNDTex.Load(int3(Coord, 0));
    if (CenterND.w <= 0.0)
    {
        DstUav[DispatchThreadID.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    const float4 CenterData = SrcTex.Load(int3(Coord, 0));
    const float3 CenterIrr = max(CenterData.rgb, 0.0);
    const float CenterVar = max(CenterData.a, 0.0);
    const float CenterLuma = ComputeLuminance(CenterIrr);

    // 1. 3x3 高斯预滤波中心方差（SVGF 经典稳健方差估计，抑制单像素噪声尖峰误拒邻域）
    static const float Gauss3[3] = { 0.25, 0.50, 0.25 };
    float FilteredVarSum = 0.0;
    float VarWeightSum = 0.0;
    [unroll]
    for (int vy = -1; vy <= 1; ++vy)
    {
        [unroll]
        for (int vx = -1; vx <= 1; ++vx)
        {
            const int2 VPx = Coord + int2(vx, vy);
            if (VPx.x < 0 || VPx.x >= int(P.ScreenWidth) || VPx.y < 0 || VPx.y >= int(P.ScreenHeight))
            {
                continue;
            }
            const float4 VND = CurNDTex.Load(int3(VPx, 0));
            if (VND.w <= 0.0)
            {
                continue;
            }
            const float GW = Gauss3[vx + 1] * Gauss3[vy + 1];
            FilteredVarSum += max(SrcTex.Load(int3(VPx, 0)).a, 0.0) * GW;
            VarWeightSum += GW;
        }
    }
    const float FilteredVar = (VarWeightSum > 1e-5) ? (FilteredVarSum / VarWeightSum) : CenterVar;
    const float FilteredStd = sqrt(max(FilteredVar, 1e-5));

    // 2. 5x5 B3 样条 À-Trous 空间保边滤波 (权值 [1, 4, 6, 4, 1] / 16)
    static const float B3Kernel[5] = { 1.0 / 16.0, 4.0 / 16.0, 6.0 / 16.0, 4.0 / 16.0, 1.0 / 16.0 };
    const int Step = int(max(PC.StepWidth, 1u));
    const float DepthSigma = 0.045 * max(CenterND.w, 1.0) * float(Step) + 1e-4;
    const float LumaSigma = 4.0 * FilteredStd + 0.008;

    const float CenterKernelW = B3Kernel[2] * B3Kernel[2];
    float3 IrrSum = CenterIrr * CenterKernelW;
    float VarSum = CenterVar * (CenterKernelW * CenterKernelW);
    float WeightSum = CenterKernelW;

    [unroll]
    for (int oy = -2; oy <= 2; ++oy)
    {
        const float Ky = B3Kernel[oy + 2];
        [unroll]
        for (int ox = -2; ox <= 2; ++ox)
        {
            if (ox == 0 && oy == 0)
            {
                continue;
            }

            const int2 SamplePx = Coord + int2(ox, oy) * Step;
            if (SamplePx.x < 0 || SamplePx.x >= int(P.ScreenWidth) || SamplePx.y < 0 || SamplePx.y >= int(P.ScreenHeight))
            {
                continue;
            }

            const float4 Q_ND = CurNDTex.Load(int3(SamplePx, 0));
            if (Q_ND.w <= 0.0)
            {
                continue;
            }

            const float4 Q_Data = SrcTex.Load(int3(SamplePx, 0));
            const float3 Q_Irr = max(Q_Data.rgb, 0.0);
            const float Q_Var = max(Q_Data.a, 0.0);
            const float Q_Luma = ComputeLuminance(Q_Irr);

            // 深度、法线 (pow 64 锐利 90° 拐角) 与方差引导亮度三路保边权重
            const float Wz = exp(-abs(CenterND.w - Q_ND.w) / DepthSigma);
            const float Wn = pow(saturate(dot(CenterND.xyz, Q_ND.xyz)), 64.0);
            const float Wl = exp(-abs(CenterLuma - Q_Luma) / LumaSigma);
            const float W = (B3Kernel[ox + 2] * Ky) * Wz * Wn * Wl;

            IrrSum += Q_Irr * W;
            VarSum += Q_Var * (W * W);
            WeightSum += W;
        }
    }

    const float InvW = 1.0 / max(WeightSum, 1e-6);
    const float3 OutIrr = IrrSum * InvW;
    // SVGF 方差递推反馈：将降噪后的残余方差传递至下一级 À-Trous 迭代
    const float OutVar = VarSum * (InvW * InvW);

    DstUav[DispatchThreadID.xy] = float4(max(OutIrr, 0.0), max(OutVar, 0.0));
}

// =============================================================================
// Pass 3: CSDenoiserComposite - 解调反照率重调制合成至 HdrColorTexture UAV
// =============================================================================
[numthreads(8, 8, 1)]
void CSDenoiserComposite(uint3 DispatchThreadID : SV_DispatchThreadID)
{
    const FDenoiserParams P = LoadDenoiserParams(PC.DenoiserDataAddr);
    if (DispatchThreadID.x >= P.ScreenWidth || DispatchThreadID.y >= P.ScreenHeight)
    {
        return;
    }

    const int2 Coord = int2(DispatchThreadID.xy);
    RWTexture2D<float4> HdrColorUav = gStorageImages[NonUniformResourceIndex(P.HdrColorUavId)];

    // --viz denoiser-split (13): 屏幕正中绘制 1 像素清晰亮白分隔线
    if (P.VizMode == 13u && DispatchThreadID.x == (P.ScreenWidth / 2u))
    {
        HdrColorUav[DispatchThreadID.xy] = float4(6.0, 6.0, 6.0, 1.0);
        return;
    }

    const float4 CurND = gTextures[NonUniformResourceIndex(P.CurNormalDepthTexId)].Load(int3(Coord, 0));
    const float4 DirectSpec = gTextures[NonUniformResourceIndex(P.DirectSpecTexId)].Load(int3(Coord, 0));

    // 天空像素直通 DirectSpec（保持 (0,0,0,1) 留待后续 SkyAtmosphereComposite 填充物理天空）
    if (CurND.w <= 0.0)
    {
        HdrColorUav[DispatchThreadID.xy] = DirectSpec;
        return;
    }

    const float3 RawIndirect = max(gTextures[NonUniformResourceIndex(P.RawIndirectTexId)].Load(int3(Coord, 0)).rgb, 0.0);
    const bool bUseDenoised = (P.bEnableDenoiser != 0u) && (PC.PassFlags != 0u);
    const float3 DenoisedIndirect = bUseDenoised
        ? max(gTextures[NonUniformResourceIndex(P.AtrousPongTexId)].Load(int3(Coord, 0)).rgb, 0.0)
        : RawIndirect;
    const float4 DiffuseAlbedo = gTextures[NonUniformResourceIndex(P.DiffuseAlbedoTexId)].Load(int3(Coord, 0));

    float3 OutColor = DirectSpec.rgb;
    if (P.VizMode == 11u)
    {
        // --viz denoiser-raw: 纯解调噪声 1-spp GI * SDF AO
        OutColor = RawIndirect;
    }
    else if (P.VizMode == 12u)
    {
        // --viz denoiser-clean: 纯 SVGF 时空降噪后解调 GI * SDF AO
        OutColor = DenoisedIndirect;
    }
    else if (P.VizMode == 13u)
    {
        // --viz denoiser-split: 左半屏原始噪声 RawIndirect vs 右半屏降噪 DenoisedIndirect
        OutColor = (DispatchThreadID.x < (P.ScreenWidth / 2u)) ? RawIndirect : DenoisedIndirect;
    }
    else if (P.VizMode == 9u)
    {
        // --viz gi: 间接漫反射辐照度 (受 bEnableDenoiser 控制)
        OutColor = DenoisedIndirect;
    }
    else if (P.VizMode == 14u)
    {
        // --viz rtao: RTX 40 硬件 RayQuery RTAO (经 SVGF 时空降噪平滑呈现细腻接触遮蔽)
        OutColor = DenoisedIndirect;
    }
    else if (P.VizMode == 0u)
    {
        // Shaded: 直接光/高光/自发光 + 解调反照率重调制后的平滑间接 GI
        OutColor = DirectSpec.rgb + DiffuseAlbedo.rgb * DenoisedIndirect;
    }
    else
    {
        // 其他调试可视化 (Phase/Meshlets/VisBuffer/Cascades/LOD/Hybrid/Shadows) 零篡改直通
        OutColor = DirectSpec.rgb;
    }

    HdrColorUav[DispatchThreadID.xy] = float4(max(OutColor, 0.0), 1.0);
}
