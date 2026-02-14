#pragma once
#include "RHI/RHICommandList.h"

class FRHIDevice
{
public:
    virtual ~FRHIDevice() = default;
    virtual void Init() = 0;
    virtual void Destroy() = 0;
    virtual void Resize(const uint32_t& width, const uint32_t& height) = 0;

    virtual void WaitUntilIdle() = 0;

    virtual FRHICommandList* BeginFrame() = 0;
    virtual void EndFrame() = 0;

    //virtual std::shared_ptr<FRHIBuffer> CreateBuffer(const FRHIBufferDesc& desc) = 0;
    //virtual std::shared_ptr<FRHITexture> CreateTexture(const FRHITextureDesc& desc) = 0;
    //virtual std::shared_ptr<FRHIPipeline> CreateGraphicsPipeline(const FRHIPipelineDesc& desc) = 0;
    //virtual std::shared_ptr<FRHIShader> CreateShader(const std::vector<uint8_t>& code, EShaderType type) = 0;
};