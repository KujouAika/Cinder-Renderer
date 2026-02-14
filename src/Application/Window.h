#pragma once
#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>
#include <string>
#include "Core/Macro.h"
#include <vector>

class FWindow
{
public:
    FWindow(const std::string& title, int width, int height);
    ~FWindow();

    FWindow(const FWindow&) = delete;
    FWindow& operator=(const FWindow&) = delete;

    SDL_Window* GetNativeWindow() const { return AppWindow; }
    std::vector<const char*> GetVulkanExtensions() const;

    void GetSize(int& OutWidth, int& OutHeight) const;

    bool ShouldClose() const { return !bIsRunning; }
    bool IsFramebufferResized() const { return bFramebufferResized; }

    void PollEvents();

private:
    SDL_Window* AppWindow = nullptr;
    int Width;
    int Height;

    bool bIsRunning = false;
    bool bFramebufferResized = false;
};