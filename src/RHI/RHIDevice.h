#pragma once
#include "RHI/RHICommandList.h"
#include "RHI/RHISwapchain.h"
#include "RHI/RHIResources.h"
#include <memory>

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

    virtual FRHISwapchain* GetSwapchain() = 0;
    virtual FRHIPipeline* GetTrianglePipeline() = 0;

    // 资源创建接口
    virtual std::unique_ptr<FRHIBuffer> CreateBuffer(const FRHIBufferDesc& Desc, const void* InitialData = nullptr) = 0;
    virtual std::unique_ptr<FRHITexture> CreateTexture(const FRHITextureDesc& Desc) = 0;

    //virtual std::shared_ptr<FRHIPipeline> CreateGraphicsPipeline(const FRHIPipelineDesc& desc) = 0;
    //virtual std::shared_ptr<FRHIShader> CreateShader(const std::vector<uint8_t>& code, EShaderType type) = 0;
};