#pragma once

#include <cstdint>
#include <string>

// =============================================================================
// FRenderDocCapture: 零外部头文件依赖的 RenderDoc In-Application API 1.x 集成封装
//   - Windows 平台通过 GetModuleHandleA("renderdoc.dll") 动态绑定 RENDERDOC_GetAPI
//   - 未挂载 RenderDoc 时所有方法均安全空操作（零运行时开销）
// =============================================================================
class FRenderDocCapture
{
public:
    FRenderDocCapture() = default;
    ~FRenderDocCapture() = default;

    FRenderDocCapture(const FRenderDocCapture&) = delete;
    FRenderDocCapture& operator=(const FRenderDocCapture&) = delete;

    // 检测当前进程是否注入了 renderdoc.dll 并初始化 API 指针
    bool Init();

    bool IsAttached() const { return ApiPtr != nullptr; }

    // 显式包裹单帧捕获区间（传入 nullptr 表示自动匹配活动设备与窗口）
    void StartFrameCapture(void* InDevice = nullptr, void* InWindow = nullptr);
    void EndFrameCapture(void* InDevice = nullptr, void* InWindow = nullptr);

    // 触发下一帧自动捕获（对应交互式 F12 快捷键）
    void TriggerCapture();

    // 获取最新一次生成的 .rdc 捕获文件路径（若无则返回空字符串）
    std::string GetLastCapturePath() const;

private:
    void* ApiPtr = nullptr;
    int MajorVersion = 0;
    int MinorVersion = 0;
    int PatchVersion = 0;
};
