#include "Application/Window.h"
#include <stdexcept>

FWindow::FWindow(const std::string& InTitle, int InWidth, int InHeight, bool bInHidden)
    : Width(InWidth)
    , Height(InHeight)
    , bIsRunning(true)
    , bIsHidden(bInHidden)
    , bFramebufferResized(false)
{
    uint32_t Flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE;
    if (bInHidden)
    {
        // 无头/定帧自动化模式使用隐藏窗口，避免测试与基准期间窗口闪烁和抢占桌面焦点
        Flags |= SDL_WINDOW_HIDDEN;
    }

    AppWindow = SDL_CreateWindow(
        InTitle.c_str(),
        SDL_WINDOWPOS_CENTERED,
        SDL_WINDOWPOS_CENTERED,
        InWidth,
        InHeight,
        Flags
    );

    if (!AppWindow)
    {
        throw std::runtime_error("错误：创建 SDL 窗口失败: " + std::string(SDL_GetError()));
    }
}

FWindow::~FWindow()
{
    if (AppWindow)
    {
        SDL_DestroyWindow(AppWindow);
        AppWindow = nullptr;
    }
}

std::vector<const char*> FWindow::GetVulkanExtensions() const
{
    unsigned int Count = 0;
    if (!SDL_Vulkan_GetInstanceExtensions(AppWindow, &Count, nullptr))
    {
        throw std::runtime_error("错误：获取 SDL Vulkan 扩展数量失败！");
    }

    std::vector<const char*> Extensions(Count);
    if (!SDL_Vulkan_GetInstanceExtensions(AppWindow, &Count, Extensions.data()))
    {
        throw std::runtime_error("错误：获取 SDL Vulkan 扩展列表失败！");
    }

    return Extensions;
}

void FWindow::GetSize(int& OutWidth, int& OutHeight) const
{
    check(AppWindow);
    SDL_GetWindowSize(AppWindow, &OutWidth, &OutHeight);
}

void FWindow::SetSize(int InWidth, int InHeight)
{
    check(AppWindow);
    if (InWidth <= 0 || InHeight <= 0)
    {
        return;
    }
    SDL_SetWindowSize(AppWindow, InWidth, InHeight);
    SDL_PumpEvents();
    Width = InWidth;
    Height = InHeight;
}

bool FWindow::IsKeyDown(SDL_Scancode InScancode) const
{
    int NumKeys = 0;
    const uint8_t* KeyState = SDL_GetKeyboardState(&NumKeys);
    const int Index = static_cast<int>(InScancode);
    return (KeyState != nullptr && Index >= 0 && Index < NumKeys) ? (KeyState[Index] != 0) : false;
}

void FWindow::ConsumeMouseDelta(float& OutDeltaX, float& OutDeltaY)
{
    OutDeltaX = MouseDeltaX;
    OutDeltaY = MouseDeltaY;
    MouseDeltaX = 0.0f;
    MouseDeltaY = 0.0f;
}

void FWindow::PollEvents()
{
    SDL_Event Event;
    while (SDL_PollEvent(&Event))
    {
        if (EventCallback)
        {
            EventCallback(Event);
        }

        if (Event.type == SDL_QUIT)
        {
            bIsRunning = false;
        }
        else if (Event.type == SDL_KEYDOWN && Event.key.keysym.sym == SDLK_ESCAPE)
        {
            bIsRunning = false;
        }
        else if (Event.type == SDL_MOUSEBUTTONDOWN && Event.button.button == SDL_BUTTON_RIGHT)
        {
            bRightMouseDown = true;
        }
        else if (Event.type == SDL_MOUSEBUTTONUP && Event.button.button == SDL_BUTTON_RIGHT)
        {
            bRightMouseDown = false;
        }
        else if (Event.type == SDL_MOUSEMOTION && bRightMouseDown)
        {
            MouseDeltaX += static_cast<float>(Event.motion.xrel);
            MouseDeltaY += static_cast<float>(Event.motion.yrel);
        }
        else if (Event.type == SDL_WINDOWEVENT)
        {
            if (Event.window.event == SDL_WINDOWEVENT_RESIZED ||
                Event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
            {
                bFramebufferResized = true;
            }
        }
    }

    if (bFramebufferResized)
    {
        int NewWidth = 0;
        int NewHeight = 0;
        GetSize(NewWidth, NewHeight);

        // 最小化时阻塞等待窗口恢复，降低 CPU 占用
        while (NewWidth == 0 || NewHeight == 0)
        {
            SDL_WaitEvent(&Event);
            if (Event.type == SDL_QUIT)
            {
                bIsRunning = false;
                break;
            }
            GetSize(NewWidth, NewHeight);
        }

        Width = NewWidth;
        Height = NewHeight;
    }
}
