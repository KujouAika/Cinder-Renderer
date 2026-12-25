#include "Application/Application.h"
#include "Core/Macro.h"
#include <filesystem>
#include <iostream>
#include <string>

#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif

namespace
{
    FAppConfig ParseCommandLine(int InArgc, char* InArgv[])
    {
        FAppConfig Config{};

        // 默认将 .cmesh 二进制资产缓存写入可执行文件同级 Assets 目录，保持代码仓库洁净
        if (InArgc > 0 && InArgv[0] != nullptr)
        {
            std::error_code Ec;
            const std::filesystem::path ExePath = std::filesystem::absolute(InArgv[0], Ec);
            if (!Ec && ExePath.has_parent_path())
            {
                Config.AssetCacheDir = (ExePath.parent_path() / "Assets").string();
            }
        }

        for (int i = 1; i < InArgc; ++i)
        {
            std::string Arg = InArgv[i];

            if (Arg == "--frames" && i + 1 < InArgc)
            {
                Config.MaxFrames = static_cast<uint32_t>(std::stoul(InArgv[++i]));
            }
            else if (Arg == "--screenshot" && i + 1 < InArgc)
            {
                Config.ScreenshotPath = InArgv[++i];
            }
            else if (Arg == "--width" && i + 1 < InArgc)
            {
                Config.Width = static_cast<uint32_t>(std::stoul(InArgv[++i]));
            }
            else if (Arg == "--height" && i + 1 < InArgc)
            {
                Config.Height = static_cast<uint32_t>(std::stoul(InArgv[++i]));
            }
            else if (Arg == "--validation-sync")
            {
                Config.bEnableSyncValidation = true;
            }
            else if (Arg == "--camera" && i + 1 < InArgc)
            {
                Config.CameraPreset = InArgv[++i];
            }
            else if (Arg == "--instances" && i + 1 < InArgc)
            {
                Config.InstanceCount = static_cast<uint32_t>(std::stoul(InArgv[++i]));
            }
            else if (Arg == "--disable-frustum-cull")
            {
                Config.bDisableFrustumCull = true;
            }
            else if (Arg == "--disable-occlusion-cull")
            {
                Config.bDisableOcclusionCull = true;
            }
            else if (Arg == "--disable-post-hiz-skip")
            {
                Config.bDisablePostHiZSkip = true;
            }
            else if (Arg == "--disable-cone-cull")
            {
                Config.bDisableConeCull = true;
            }
            else if (Arg == "--disable-shadows")
            {
                Config.bDisableShadows = true;
            }
            else if (Arg == "--disable-lod")
            {
                Config.bDisableLod = true;
            }
            else if (Arg == "--disable-shadow-subtexel")
            {
                Config.bDisableShadowSubTexelCull = true;
            }
            else if (Arg == "--lod-error" && i + 1 < InArgc)
            {
                Config.LodPixelErrorThreshold = std::stof(InArgv[++i]);
            }
            else if (Arg.rfind("--lod-error=", 0) == 0)
            {
                Config.LodPixelErrorThreshold = std::stof(Arg.substr(12));
            }
            else if (Arg == "--high-poly")
            {
                Config.bHighPoly = true;
            }
            else if (Arg == "--pipeline" && i + 1 < InArgc)
            {
                std::string PipeValue = InArgv[++i];
                if (PipeValue == "indirect")
                {
                    Config.PipelineMode = ERenderPipelineMode::Indirect;
                }
                else if (PipeValue == "meshshader")
                {
                    Config.PipelineMode = ERenderPipelineMode::MeshShader;
                }
                else if (PipeValue == "hybrid")
                {
                    Config.PipelineMode = ERenderPipelineMode::Hybrid;
                }
                else
                {
                    throw std::runtime_error("错误：不支持的 --pipeline 参数值: " + PipeValue + "（仅支持 indirect | meshshader | hybrid）");
                }
            }
            else if (Arg == "--pipeline=indirect")
            {
                Config.PipelineMode = ERenderPipelineMode::Indirect;
            }
            else if (Arg == "--pipeline=meshshader")
            {
                Config.PipelineMode = ERenderPipelineMode::MeshShader;
            }
            else if (Arg == "--pipeline=hybrid")
            {
                Config.PipelineMode = ERenderPipelineMode::Hybrid;
            }
            else if (Arg == "--sw-threshold" && i + 1 < InArgc)
            {
                Config.SwRasterThresholdPx = std::stof(InArgv[++i]);
            }
            else if (Arg.rfind("--sw-threshold=", 0) == 0)
            {
                Config.SwRasterThresholdPx = std::stof(Arg.substr(15));
            }
            else if (Arg == "--render-path" && i + 1 < InArgc)
            {
                std::string PathValue = InArgv[++i];
                if (PathValue == "forward")
                {
                    Config.RenderPath = ERenderPath::Forward;
                }
                else if (PathValue == "visbuffer")
                {
                    Config.RenderPath = ERenderPath::VisBuffer;
                }
                else
                {
                    throw std::runtime_error("错误：不支持的 --render-path 参数值: " + PathValue + "（仅支持 forward | visbuffer）");
                }
            }
            else if (Arg == "--render-path=forward")
            {
                Config.RenderPath = ERenderPath::Forward;
            }
            else if (Arg == "--render-path=visbuffer")
            {
                Config.RenderPath = ERenderPath::VisBuffer;
            }
            else if (Arg == "--test-disocclusion")
            {
                Config.bTestDisocclusion = true;
            }
            else if (Arg == "--test-resize")
            {
                Config.bTestResize = true;
            }
            else if (Arg == "--renderdoc-capture")
            {
                Config.bRenderDocCapture = true;
            }
            else if (Arg == "--hiz-mip" && i + 1 < InArgc)
            {
                Config.HiZMipLevel = static_cast<uint32_t>(std::stoul(InArgv[++i]));
            }
            else if (Arg.rfind("--hiz-mip=", 0) == 0)
            {
                Config.HiZMipLevel = static_cast<uint32_t>(std::stoul(Arg.substr(10)));
            }
            else if (Arg == "--viz" && i + 1 < InArgc)
            {
                std::string VizValue = InArgv[++i];
                if (VizValue == "shaded")
                {
                    Config.VizMode = EDebugVizMode::Shaded;
                }
                else if (VizValue == "phase")
                {
                    Config.VizMode = EDebugVizMode::Phase;
                }
                else if (VizValue == "hiz")
                {
                    Config.VizMode = EDebugVizMode::HiZ;
                }
                else if (VizValue == "meshlets")
                {
                    Config.VizMode = EDebugVizMode::Meshlets;
                }
                else if (VizValue == "visbuffer")
                {
                    Config.VizMode = EDebugVizMode::VisBuffer;
                }
                else if (VizValue == "cascades")
                {
                    Config.VizMode = EDebugVizMode::Cascades;
                }
                else if (VizValue == "lod")
                {
                    Config.VizMode = EDebugVizMode::Lod;
                }
                else if (VizValue == "hybrid")
                {
                    Config.VizMode = EDebugVizMode::Hybrid;
                }
                else if (VizValue == "sdf")
                {
                    Config.VizMode = EDebugVizMode::Sdf;
                }
                else if (VizValue == "gi")
                {
                    Config.VizMode = EDebugVizMode::Gi;
                }
                else if (VizValue == "shadows")
                {
                    Config.VizMode = EDebugVizMode::Shadows;
                }
                else if (VizValue == "denoiser-raw")
                {
                    Config.VizMode = EDebugVizMode::DenoiserRaw;
                }
                else if (VizValue == "denoiser-clean")
                {
                    Config.VizMode = EDebugVizMode::DenoiserClean;
                }
                else if (VizValue == "denoiser-split")
                {
                    Config.VizMode = EDebugVizMode::DenoiserSplit;
                }
                else if (VizValue == "rtao")
                {
                    Config.VizMode = EDebugVizMode::RtAo;
                }
                else
                {
                    throw std::runtime_error("错误：不支持的 --viz 参数值: " + VizValue + "（仅支持 shaded | phase | hiz | meshlets | visbuffer | cascades | lod | hybrid | sdf | gi | shadows | denoiser-raw | denoiser-clean | denoiser-split | rtao）");
                }
            }
            else if (Arg == "--viz=shaded")
            {
                Config.VizMode = EDebugVizMode::Shaded;
            }
            else if (Arg == "--viz=phase")
            {
                Config.VizMode = EDebugVizMode::Phase;
            }
            else if (Arg == "--viz=hiz")
            {
                Config.VizMode = EDebugVizMode::HiZ;
            }
            else if (Arg == "--viz=meshlets")
            {
                Config.VizMode = EDebugVizMode::Meshlets;
            }
            else if (Arg == "--viz=visbuffer")
            {
                Config.VizMode = EDebugVizMode::VisBuffer;
            }
            else if (Arg == "--viz=cascades")
            {
                Config.VizMode = EDebugVizMode::Cascades;
            }
            else if (Arg == "--viz=lod")
            {
                Config.VizMode = EDebugVizMode::Lod;
            }
            else if (Arg == "--viz=hybrid")
            {
                Config.VizMode = EDebugVizMode::Hybrid;
            }
            else if (Arg == "--viz=sdf")
            {
                Config.VizMode = EDebugVizMode::Sdf;
            }
            else if (Arg == "--viz=gi")
            {
                Config.VizMode = EDebugVizMode::Gi;
            }
            else if (Arg == "--viz=shadows")
            {
                Config.VizMode = EDebugVizMode::Shadows;
            }
            else if (Arg == "--viz=denoiser-raw")
            {
                Config.VizMode = EDebugVizMode::DenoiserRaw;
            }
            else if (Arg == "--viz=denoiser-clean")
            {
                Config.VizMode = EDebugVizMode::DenoiserClean;
            }
            else if (Arg == "--viz=denoiser-split")
            {
                Config.VizMode = EDebugVizMode::DenoiserSplit;
            }
            else if (Arg == "--viz=rtao")
            {
                Config.VizMode = EDebugVizMode::RtAo;
            }
            else if (Arg == "--shadow-mode" && i + 1 < InArgc)
            {
                std::string ModeVal = InArgv[++i];
                if (ModeVal == "csm")
                {
                    Config.ShadowMode = EShadowMode::Csm;
                }
                else if (ModeVal == "sdf")
                {
                    Config.ShadowMode = EShadowMode::Sdf;
                }
                else if (ModeVal == "hybrid")
                {
                    Config.ShadowMode = EShadowMode::Hybrid;
                }
                else if (ModeVal == "rt")
                {
                    Config.ShadowMode = EShadowMode::RayQuery;
                }
                else
                {
                    throw std::runtime_error("错误：不支持的 --shadow-mode 参数值: " + ModeVal + "（仅支持 csm | sdf | hybrid | rt）");
                }
            }
            else if (Arg.rfind("--shadow-mode=", 0) == 0)
            {
                std::string ModeVal = Arg.substr(14);
                if (ModeVal == "csm")
                {
                    Config.ShadowMode = EShadowMode::Csm;
                }
                else if (ModeVal == "sdf")
                {
                    Config.ShadowMode = EShadowMode::Sdf;
                }
                else if (ModeVal == "hybrid")
                {
                    Config.ShadowMode = EShadowMode::Hybrid;
                }
                else if (ModeVal == "rt")
                {
                    Config.ShadowMode = EShadowMode::RayQuery;
                }
                else
                {
                    throw std::runtime_error("错误：不支持的 --shadow-mode 参数值: " + ModeVal + "（仅支持 csm | sdf | hybrid | rt）");
                }
            }
            else if (Arg == "--async-compute")
            {
                Config.bEnableAsyncCompute = true;
            }
            else if (Arg == "--print-rg")
            {
                Config.bPrintRenderGraph = true;
            }
            else if (Arg == "--disable-gi")
            {
                Config.bDisableGi = true;
            }
            else if (Arg == "--disable-denoiser")
            {
                Config.bDisableDenoiser = true;
            }
            else if (Arg == "--gi-intensity" && i + 1 < InArgc)
            {
                Config.GiIntensity = std::stof(InArgv[++i]);
            }
            else if (Arg.rfind("--gi-intensity=", 0) == 0)
            {
                Config.GiIntensity = std::stof(Arg.substr(15));
            }
            else if (Arg == "--rebake-assets")
            {
                Config.bRebakeAssets = true;
            }
            else if (Arg == "--verify-assets")
            {
                Config.bVerifyAssets = true;
            }
            else if (Arg == "--asset-cache" && i + 1 < InArgc)
            {
                Config.AssetCacheDir = InArgv[++i];
            }
            else if (Arg.rfind("--asset-cache=", 0) == 0)
            {
                Config.AssetCacheDir = Arg.substr(14);
            }
            else if (Arg == "--freeze-cull")
            {
                Config.bFreezeCull = true;
            }
            else if (Arg == "--verify-frustum")
            {
                Config.bVerifyFrustum = true;
            }
            else if (Arg == "--headless")
            {
                Config.bHeadless = true;
            }
            else if (Arg == "--show-window")
            {
                Config.bShowWindow = true;
            }
            else if (Arg == "--hud")
            {
                Config.ShowHudOverride = true;
            }
            else if (Arg == "--no-hud")
            {
                Config.ShowHudOverride = false;
            }
            else if (Arg == "--descriptor-mode=buffer")
            {
                Config.DescriptorMode = ERHIDescriptorMode::DescriptorBuffer;
            }
            else if (Arg == "--descriptor-mode=set")
            {
                Config.DescriptorMode = ERHIDescriptorMode::DescriptorSet;
            }
            else if (Arg == "--descriptor-mode" && i + 1 < InArgc)
            {
                std::string ModeValue = InArgv[++i];
                if (ModeValue == "buffer")
                {
                    Config.DescriptorMode = ERHIDescriptorMode::DescriptorBuffer;
                }
                else if (ModeValue == "set")
                {
                    Config.DescriptorMode = ERHIDescriptorMode::DescriptorSet;
                }
                else
                {
                    throw std::runtime_error("错误：不支持的 --descriptor-mode 参数值: " + ModeValue + "（仅支持 buffer | set）");
                }
            }
            else if (Arg == "--hdr10")
            {
                Config.bRequestHdr10 = true;
            }
            else if (Arg == "--tonemapper" && i + 1 < InArgc)
            {
                std::string TmValue = InArgv[++i];
                if (TmValue == "aces")
                {
                    Config.ToneMapper = EToneMapper::Aces;
                }
                else if (TmValue == "agx")
                {
                    Config.ToneMapper = EToneMapper::AgX;
                }
                else if (TmValue == "neutral")
                {
                    Config.ToneMapper = EToneMapper::Neutral;
                }
                else if (TmValue == "none")
                {
                    Config.ToneMapper = EToneMapper::None;
                }
                else
                {
                    throw std::runtime_error("错误：不支持的 --tonemapper 参数值: " + TmValue + "（仅支持 aces | agx | neutral | none）");
                }
            }
            else if (Arg.rfind("--tonemapper=", 0) == 0)
            {
                std::string TmValue = Arg.substr(13);
                if (TmValue == "aces")
                {
                    Config.ToneMapper = EToneMapper::Aces;
                }
                else if (TmValue == "agx")
                {
                    Config.ToneMapper = EToneMapper::AgX;
                }
                else if (TmValue == "neutral")
                {
                    Config.ToneMapper = EToneMapper::Neutral;
                }
                else if (TmValue == "none")
                {
                    Config.ToneMapper = EToneMapper::None;
                }
                else
                {
                    throw std::runtime_error("错误：不支持的 --tonemapper 参数值: " + TmValue + "（仅支持 aces | agx | neutral | none）");
                }
            }
            else if (Arg == "--exposure" && i + 1 < InArgc)
            {
                Config.ExposureEv = std::stof(InArgv[++i]);
            }
            else if (Arg.rfind("--exposure=", 0) == 0)
            {
                Config.ExposureEv = std::stof(Arg.substr(11));
            }
            else if (Arg == "--sun-elevation" && i + 1 < InArgc)
            {
                Config.SunElevationDeg = std::stof(InArgv[++i]);
            }
            else if (Arg.rfind("--sun-elevation=", 0) == 0)
            {
                Config.SunElevationDeg = std::stof(Arg.substr(16));
            }
            else if (Arg == "--sun-azimuth" && i + 1 < InArgc)
            {
                Config.SunAzimuthDeg = std::stof(InArgv[++i]);
            }
            else if (Arg.rfind("--sun-azimuth=", 0) == 0)
            {
                Config.SunAzimuthDeg = std::stof(Arg.substr(14));
            }
            else if (Arg == "--disable-atmosphere")
            {
                Config.bDisableAtmosphere = true;
            }
            else if (Arg == "--disable-bloom")
            {
                Config.bDisableBloom = true;
            }
            else if (Arg == "--bloom-intensity" && i + 1 < InArgc)
            {
                Config.BloomIntensity = std::stof(InArgv[++i]);
            }
            else if (Arg.rfind("--bloom-intensity=", 0) == 0)
            {
                Config.BloomIntensity = std::stof(Arg.substr(18));
            }
            else if (Arg == "--shader-lang" && i + 1 < InArgc)
            {
                std::string LangVal = InArgv[++i];
                if (LangVal == "hlsl")
                {
                    Config.ShaderLang = ERHIShaderLang::Hlsl;
                }
                else if (LangVal == "slang")
                {
                    Config.ShaderLang = ERHIShaderLang::Slang;
                }
                else
                {
                    throw std::runtime_error("错误：不支持的 --shader-lang 参数值: " + LangVal + "（仅支持 hlsl | slang）");
                }
            }
            else if (Arg.rfind("--shader-lang=", 0) == 0)
            {
                std::string LangVal = Arg.substr(14);
                if (LangVal == "hlsl")
                {
                    Config.ShaderLang = ERHIShaderLang::Hlsl;
                }
                else if (LangVal == "slang")
                {
                    Config.ShaderLang = ERHIShaderLang::Slang;
                }
                else
                {
                    throw std::runtime_error("错误：不支持的 --shader-lang 参数值: " + LangVal + "（仅支持 hlsl | slang）");
                }
            }
            else if (Arg == "--pso-mode" && i + 1 < InArgc)
            {
                std::string PsoVal = InArgv[++i];
                if (PsoVal == "monolithic")
                {
                    Config.PsoMode = ERHIPsoMode::Monolithic;
                }
                else if (PsoVal == "gpl")
                {
                    Config.PsoMode = ERHIPsoMode::Gpl;
                }
                else
                {
                    throw std::runtime_error("错误：不支持的 --pso-mode 参数值: " + PsoVal + "（仅支持 monolithic | gpl）");
                }
            }
            else if (Arg.rfind("--pso-mode=", 0) == 0)
            {
                std::string PsoVal = Arg.substr(11);
                if (PsoVal == "monolithic")
                {
                    Config.PsoMode = ERHIPsoMode::Monolithic;
                }
                else if (PsoVal == "gpl")
                {
                    Config.PsoMode = ERHIPsoMode::Gpl;
                }
                else
                {
                    throw std::runtime_error("错误：不支持的 --pso-mode 参数值: " + PsoVal + "（仅支持 monolithic | gpl）");
                }
            }
            else
            {
                std::cerr << "警告：忽略未知命令行参数: " << Arg << std::endl;
            }
        }

        return Config;
    }
}

int main(int argc, char* argv[])
{
#if defined(_MSC_VER) && defined(_DEBUG)
    // 将 MSVC Debug 断言重定向到 stderr，避免弹窗阻塞自动化验证
    _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif

    try
    {
        FAppConfig Config = ParseCommandLine(argc, argv);
        FApplication App(Config);
        App.Init();
        return App.Run();
    }
    catch (const std::exception& Exception)
    {
        std::cerr << "致命错误: " << Exception.what() << std::endl;
        return -1;
    }
}
