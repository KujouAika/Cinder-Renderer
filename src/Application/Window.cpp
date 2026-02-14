#include "Application/Window.h"
#include <vector>

FWindow::FWindow(const std::string& InTitle, int InWidth, int InHeight)
    : Width(InWidth), Height(InHeight), bIsRunning(true), bFramebufferResized(false)
{
    uint32_t Flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE;

    AppWindow = SDL_CreateWindow(
        InTitle.c_str(),          // 标题
        SDL_WINDOWPOS_CENTERED, // X 位置 (居中)
        SDL_WINDOWPOS_CENTERED, // Y 位置 (居中)
        InWidth,                  // 宽
        InHeight,                 // 高
        Flags                   // 标志位
    );

    if (!AppWindow)
    {
        throw std::runtime_error("Failed to create SDL Window: " + std::string(SDL_GetError()));
    }
}

FWindow::~FWindow()
{
    if (AppWindow)
    {
        SDL_DestroyWindow(AppWindow);
    }
}

std::vector<const char*> FWindow::GetVulkanExtensions() const
{
    unsigned int Count = 0;

    // 参数说明：窗口句柄, 数量指针, 名称数组(传nullptr表示只查数量)
    if (!SDL_Vulkan_GetInstanceExtensions(AppWindow, &Count, nullptr))
    {
        throw std::runtime_error("Failed to get Vulkan extensions count");
    }

    std::vector<const char*> Extensions(Count);

    // 3. 获取扩展名称
    if (!SDL_Vulkan_GetInstanceExtensions(AppWindow, &Count, Extensions.data()))
    {
        throw std::runtime_error("Failed to get Vulkan extensions names");
    }

    return Extensions;
}

void FWindow::GetSize(int& OutWidth, int& OutHeight) const
{
    check(AppWindow);
    SDL_GetWindowSize(AppWindow, &OutWidth, &OutHeight);
}

void FWindow::PollEvents()
{
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_QUIT) {
            bIsRunning = false;
        }
        else if (event.type == SDL_WINDOWEVENT)
        {
            if (event.window.event == SDL_WINDOWEVENT_RESIZED ||
                event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
            {
                bFramebufferResized = true;
            }
        }
    }

    if (bFramebufferResized)
    {
        int NewWidth = 0, NewHeight = 0;
        GetSize(NewWidth, NewHeight);

        // 最小化暂停渲染等待窗口恢复。
        while (NewWidth == 0 || NewHeight == 0)
        {
            SDL_WaitEvent(&event); // 阻塞等待新事件，降低 CPU 占用
            if (event.type == SDL_QUIT)
            {
                bIsRunning = false;
                break;
            }
            GetSize(NewWidth, NewHeight);
        }
    }
}
