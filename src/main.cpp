#include "Application/Application.h"
#include "Core/Macro.h"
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
                else
                {
                    throw std::runtime_error("错误：不支持的 --viz 参数值: " + VizValue + "（仅支持 shaded | phase | hiz）");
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
            else if (Arg == "--freeze-cull")
            {
                Config.bFreezeCull = true;
            }
            else if (Arg == "--verify-frustum")
            {
                Config.bVerifyFrustum = true;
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
