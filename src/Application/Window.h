#pragma once
#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>
#include <string>
#include <vector>
#include "Core/Macro.h"

class FWindow
{
public:
    FWindow(const std::string& InTitle, int InWidth, int InHeight);
    ~FWindow();

    FWindow(const FWindow&) = delete;
    FWindow& operator=(const FWindow&) = delete;

    SDL_Window* GetNativeWindow() const { return AppWindow; }
    std::vector<const char*> GetVulkanExtensions() const;

    void GetSize(int& OutWidth, int& OutHeight) const;
    void SetSize(int InWidth, int InHeight);

    bool ShouldClose() const { return !bIsRunning; }
    bool IsFramebufferResized() const { return bFramebufferResized; }
    void ResetFramebufferResized() { bFramebufferResized = false; }

    // 交互输入查询（用于自由相机控制）
    bool IsKeyDown(SDL_Scancode InScancode) const;
    bool IsRightMouseDown() const { return bRightMouseDown; }
    void ConsumeMouseDelta(float& OutDeltaX, float& OutDeltaY);

    void PollEvents();

private:
    SDL_Window* AppWindow = nullptr;
    int Width = 0;
    int Height = 0;

    bool bIsRunning = false;
    bool bFramebufferResized = false;
    bool bRightMouseDown = false;
    float MouseDeltaX = 0.0f;
    float MouseDeltaY = 0.0f;
};
