#include "Core/RenderDocCapture.h"
#include <iostream>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#endif

namespace
{
    // 最小自包含 RenderDoc In-Application API 1.1.2+ ABI（与官方 renderdoc_app.h 二进制布局完全一致）
    constexpr int RENDERDOC_API_VERSION_1_1_2 = 10102;

    using FGetAPIVersionFn = void (*)(int* OutMajor, int* OutMinor, int* OutPatch);
    using FGetNumCapturesFn = uint32_t (*)();
    using FGetCaptureFn = uint32_t (*)(uint32_t InIdx, char* OutFilename, uint32_t* InOutPathLength, uint64_t* OutTimestamp);
    using FTriggerCaptureFn = void (*)();
    using FStartFrameCaptureFn = void (*)(void* InDevice, void* InWindow);
    using FIsFrameCapturingFn = uint32_t (*)();
    using FEndFrameCaptureFn = uint32_t (*)(void* InDevice, void* InWindow);
    using FRenderDocGetAPIFn = int (*)(int InVersion, void** OutApiPointers);

    struct FMinimalRenderDocApi112
    {
        FGetAPIVersionFn GetAPIVersion;
        void* SetCaptureOptionU32;
        void* SetCaptureOptionF32;
        void* GetCaptureOptionU32;
        void* GetCaptureOptionF32;
        void* SetFocusToggleKeys;
        void* SetCaptureKeys;
        void* GetOverlayBits;
        void* MaskOverlayBits;
        void* RemoveHooks;
        void* UnloadCrashHandler;
        void* SetCaptureFilePathTemplate;
        void* GetCaptureFilePathTemplate;
        FGetNumCapturesFn GetNumCaptures;
        FGetCaptureFn GetCapture;
        FTriggerCaptureFn TriggerCapture;
        void* IsTargetControlConnected;
        void* LaunchReplayUI;
        void* SetActiveWindow;
        FStartFrameCaptureFn StartFrameCapture;
        FIsFrameCapturingFn IsFrameCapturing;
        FEndFrameCaptureFn EndFrameCapture;
    };
}

bool FRenderDocCapture::Init()
{
    ApiPtr = nullptr;
    MajorVersion = 0;
    MinorVersion = 0;
    PatchVersion = 0;

#if defined(_WIN32)
    HMODULE RenderDocModule = GetModuleHandleA("renderdoc.dll");
    if (RenderDocModule == nullptr)
    {
        return false;
    }

    auto GetApiFunc = reinterpret_cast<FRenderDocGetAPIFn>(
        reinterpret_cast<void*>(GetProcAddress(RenderDocModule, "RENDERDOC_GetAPI")));
    if (GetApiFunc == nullptr)
    {
        std::cerr << "[RenderDoc] 警告：已检测到 renderdoc.dll，但未找到 RENDERDOC_GetAPI 导出符号！" << std::endl;
        return false;
    }

    void* RawApi = nullptr;
    const int Result = GetApiFunc(RENDERDOC_API_VERSION_1_1_2, &RawApi);
    if (Result != 1 || RawApi == nullptr)
    {
        std::cerr << "[RenderDoc] 警告：RENDERDOC_GetAPI(1.1.2) 初始化失败！" << std::endl;
        return false;
    }

    ApiPtr = RawApi;
    const auto* Api = static_cast<const FMinimalRenderDocApi112*>(ApiPtr);
    if (Api->GetAPIVersion != nullptr)
    {
        Api->GetAPIVersion(&MajorVersion, &MinorVersion, &PatchVersion);
    }

    std::cout << "[RenderDoc] 已检测到 RenderDoc 注入 (API v"
              << MajorVersion << "." << MinorVersion << "." << PatchVersion
              << ")，In-App Capture API 就绪" << std::endl;
    return true;
#else
    return false;
#endif
}

void FRenderDocCapture::StartFrameCapture(void* InDevice, void* InWindow)
{
    if (ApiPtr == nullptr)
    {
        return;
    }

    const auto* Api = static_cast<const FMinimalRenderDocApi112*>(ApiPtr);
    if (Api->StartFrameCapture != nullptr)
    {
        Api->StartFrameCapture(InDevice, InWindow);
        std::cout << "[RenderDoc] 开始录制当前帧捕获 (StartFrameCapture)..." << std::endl;
    }
}

void FRenderDocCapture::EndFrameCapture(void* InDevice, void* InWindow)
{
    if (ApiPtr == nullptr)
    {
        return;
    }

    const auto* Api = static_cast<const FMinimalRenderDocApi112*>(ApiPtr);
    if (Api->EndFrameCapture != nullptr)
    {
        const uint32_t Success = Api->EndFrameCapture(InDevice, InWindow);
        if (Success != 0U)
        {
            const std::string LastPath = GetLastCapturePath();
            std::cout << "[RenderDoc] 帧捕获完成 (EndFrameCapture=OK)"
                      << (LastPath.empty() ? "" : (", 文件: " + LastPath)) << std::endl;
        }
        else
        {
            std::cerr << "[RenderDoc] 警告：EndFrameCapture 返回失败 (0)" << std::endl;
        }
    }
}

void FRenderDocCapture::TriggerCapture()
{
    if (ApiPtr == nullptr)
    {
        std::cout << "[RenderDoc] 提示：当前进程未挂载 RenderDoc，忽略帧捕获触发" << std::endl;
        return;
    }

    const auto* Api = static_cast<const FMinimalRenderDocApi112*>(ApiPtr);
    if (Api->TriggerCapture != nullptr)
    {
        Api->TriggerCapture();
        std::cout << "[RenderDoc] 已触发下一帧捕获 (TriggerCapture)" << std::endl;
    }
}

std::string FRenderDocCapture::GetLastCapturePath() const
{
    if (ApiPtr == nullptr)
    {
        return {};
    }

    const auto* Api = static_cast<const FMinimalRenderDocApi112*>(ApiPtr);
    if (Api->GetNumCaptures == nullptr || Api->GetCapture == nullptr)
    {
        return {};
    }

    const uint32_t NumCaptures = Api->GetNumCaptures();
    if (NumCaptures == 0U)
    {
        return {};
    }

    uint32_t PathLength = 0;
    if (Api->GetCapture(NumCaptures - 1U, nullptr, &PathLength, nullptr) == 0U || PathLength == 0U)
    {
        return {};
    }

    std::vector<char> Buffer(PathLength + 1U, '\0');
    uint64_t Timestamp = 0;
    if (Api->GetCapture(NumCaptures - 1U, Buffer.data(), &PathLength, &Timestamp) == 0U)
    {
        return {};
    }

    return std::string(Buffer.data());
}
