#pragma once
#include "RHI/RHIDefinitions.h"

class FRHISwapchain {
public:
    virtual ~FRHISwapchain() = default;
    virtual void Resize(const uint32_t& Width, const uint32_t& Height) = 0;
    virtual bool GetNextImage(uint32_t& OutImageIndex, void* SignalSemaphore) = 0;
    virtual bool Present(uint32_t ImageIndex, void* InWaitSemaphore) = 0;

    virtual FRHIFormat GetFormat() const = 0;
    virtual FRHIExtent2D GetExtent() const = 0;
    virtual uint32_t GetImageCount() const = 0;

    virtual FRHITexture* GetCurrentTexture() = 0;
    virtual FRHITextureView* GetCurrentTextureView() = 0;
};