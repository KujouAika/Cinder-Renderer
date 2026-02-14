#include "Application/Application.h"
#include "RHI/Vulkan/VulkanDevice.h"
#include <SDL2/SDL.h>
#include <thread>
#include <chrono>
#include <cmath>

FApplication::FApplication()
{
    // 1. 初始化 SDL SDL_INIT_VIDEO 会自动初始化 Events 子系统
    if (SDL_Init(SDL_INIT_VIDEO) != 0)
    {
        throw std::runtime_error("Failed to initialize SDL: " + std::string(SDL_GetError()));
    }
}

FApplication::~FApplication()
{
    // 确保 Window 和 RHIDevice 先被销毁 (智能指针会自动处理，但逻辑上要注意)
    if (RHIDevice)
    {
        RHIDevice->WaitUntilIdle();
        RHIDevice.reset();
    }
    AppWindow.reset();

    SDL_Quit();
    std::cout << "SDL Shutdown successfully." << std::endl;
}

void FApplication::Init()
{
    AppWindow = std::make_unique<FWindow>("Vulkan Renderer", 800, 600);
    RHIDevice = std::make_unique<FVulkanDevice>(*AppWindow);
    RHIDevice->Init();
}

void FApplication::Run()
{
    auto StartTime = std::chrono::high_resolution_clock::now();

    while (!AppWindow->ShouldClose())
    {
        AppWindow->PollEvents();

        if (AppWindow->IsFramebufferResized())
        {
            int NewWidth, NewHeight;
            AppWindow->GetSize(NewWidth, NewHeight);
            RHIDevice->Resize(static_cast<uint32_t>(NewWidth), static_cast<uint32_t>(NewHeight));
        }

        if (AppWindow->ShouldClose()) break;

        try
        {
            FRHICommandList* CmdList = RHIDevice->BeginFrame();
            if (CmdList)
            {
                // Calculate elapsed time
                auto CurrentTime = std::chrono::high_resolution_clock::now();
                float Time = std::chrono::duration<float>(CurrentTime - StartTime).count();

                // Get swapchain info
                auto* VulkanDevice = static_cast<FVulkanDevice*>(RHIDevice.get());
                auto& Swapchain = VulkanDevice->GetSwapchain();
                auto Extent = Swapchain.GetVkExtent();

                // Begin rendering
                FRHIColorAttachment ColorAttachment{};
                ColorAttachment.TextureView = Swapchain.GetCurrentTextureView();
                ColorAttachment.LoadOp = ERHILoadOp::Clear;
                ColorAttachment.StoreOp = ERHIStoreOp::Store;
                ColorAttachment.ClearValue[0] = 0.0f;
                ColorAttachment.ClearValue[1] = 0.2f;
                ColorAttachment.ClearValue[2] = 0.4f;
                ColorAttachment.ClearValue[3] = 1.0f;

                FRHIRenderingInfo RenderingInfo{};
                RenderingInfo.RenderArea = { 0, 0, Extent.width, Extent.height };
                RenderingInfo.LayerCount = 1;
                RenderingInfo.ColorAttachments = &ColorAttachment;
                RenderingInfo.ColorAttachmentCount = 1;

                CmdList->BeginRendering(RenderingInfo);

                // Set viewport and scissor
                FRHIViewport Viewport{};
                Viewport.X = 0.0f;
                Viewport.Y = 0.0f;
                Viewport.Width = static_cast<float>(Extent.width);
                Viewport.Height = static_cast<float>(Extent.height);
                Viewport.MinDepth = 0.0f;
                Viewport.MaxDepth = 1.0f;
                CmdList->SetViewport(Viewport);

                FRHIScissor Scissor{};
                Scissor.X = 0;
                Scissor.Y = 0;
                Scissor.Width = Extent.width;
                Scissor.Height = Extent.height;
                CmdList->SetScissor(Scissor);

                // Bind pipeline and draw triangle
                FRHIPipeline* Pipeline = VulkanDevice->GetTrianglePipeline();
                if (Pipeline)
                {
                    CmdList->BindPipeline(Pipeline);

                    // Push time constant for animation
                    CmdList->PushConstants(0, sizeof(float), &Time);

                    CmdList->Draw(3, 1, 0, 0);
                }

                CmdList->EndRendering();
                RHIDevice->EndFrame();
            }
        }
        catch (const std::exception& e)
        {
            std::cerr << "Render Error: " << e.what() << std::endl;
        }
    }
    RHIDevice->WaitUntilIdle();
}