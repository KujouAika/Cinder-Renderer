#pragma once
#include "RHI/RHIDefinitions.h"
#include <string>

class FRHISwapchain
{
public:
    virtual ~FRHISwapchain() = default;
    virtual void Resize(uint32_t InWidth, uint32_t InHeight) = 0;
    virtual bool GetNextImage(uint32_t& OutImageIndex, void* InSignalSemaphore) = 0;
    virtual bool Present(uint32_t InImageIndex, void* InWaitSemaphore) = 0;

    virtual ERHIFormat GetFormat() const = 0;
    virtual FRHIExtent2D GetExtent() const = 0;
    virtual uint32_t GetImageCount() const = 0;

    // HDR10 / 色彩空间与元数据查询接口
    virtual bool IsHdr10Active() const { return false; }
    virtual bool IsSrgbFormat() const { return true; }
    virtual bool SupportsHdrMetadata() const { return false; }
    virtual std::string GetFormatName() const { return "Unknown"; }
    virtual std::string GetColorSpaceName() const { return "SRGB_NONLINEAR"; }

    virtual FRHITexture* GetCurrentTexture() = 0;
    virtual FRHITextureView* GetCurrentTextureView() = 0;
};