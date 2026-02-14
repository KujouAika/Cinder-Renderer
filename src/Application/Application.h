#pragma once
#include "Application/Window.h"
#include "RHI/RHIDevice.h"

class FApplication
{
public:
    FApplication();
    ~FApplication();

    void Init();
    void Run();

private:
    std::unique_ptr<FWindow> AppWindow;
    std::unique_ptr<FRHIDevice> RHIDevice;
};