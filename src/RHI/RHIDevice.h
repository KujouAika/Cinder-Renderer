#pragma once
#include "RHI/RHICommandList.h"
#include "RHI/RHISwapchain.h"
#include "RHI/RHIResources.h"
#include <memory>
#include <string>

class FRHIDevice
{
public:
    virtual ~FRHIDevice() = default;
    virtual void Init() = 0;
    virtual void Destroy() = 0;
    virtual void Resize(uint32_t InWidth, uint32_t InHeight) = 0;

    virtual void WaitUntilIdle() = 0;

    virtual FRHICommandList* BeginFrame() = 0;
    virtual void EndFrame() = 0;

    virtual FRHISwapchain* GetSwapchain() = 0;
    virtual FRHIPipeline* GetTrianglePipeline() = 0;
    virtual uint32_t GetCurrentFrameIndex() const = 0;

    // 资源创建接口
    virtual std::unique_ptr<FRHIBuffer> CreateBuffer(const FRHIBufferDesc& InDesc, const void* InInitialData = nullptr) = 0;
    virtual std::unique_ptr<FRHITexture> CreateTexture(const FRHITextureDesc& InDesc) = 0;
    virtual std::unique_ptr<FRHITextureView> CreateTextureView(FRHITexture* InTexture, uint32_t InBaseMip = 0, uint32_t InMipCount = 1) = 0;
    virtual std::unique_ptr<FRHISampler> CreateSampler(const FRHISamplerDesc& InDesc) = 0;
    virtual std::unique_ptr<FRHIPipeline> CreateGraphicsPipeline(const FRHIGraphicsPipelineDesc& InDesc) = 0;
    virtual std::unique_ptr<FRHIPipeline> CreateComputePipeline(const FRHIComputePipelineDesc& InDesc) = 0;
    virtual void UploadTextureData(FRHITexture* InTexture, const void* InData, uint64_t InDataSize, uint32_t InMipLevel = 0) = 0;
    virtual void UploadTextureWithMipmaps(FRHITexture* InTexture, const void* InMip0Data, uint64_t InMip0Size) = 0;

    // Bindless 描述符与硬件特性查询接口
    virtual ERHIDescriptorMode GetDescriptorMode() const = 0;
    virtual bool SupportsDescriptorBuffer() const = 0;
    virtual bool SupportsMeshShader() const = 0;
    virtual bool SupportsBufferInt64Atomics() const = 0;
    virtual bool SupportsGraphicsPipelineLibrary() const = 0;
    virtual bool IsGplEnabled() const = 0;
    virtual FGplStats GetGplStats() const = 0;
    virtual void RunGplBenchmark() = 0;

    // Stage 19: RTX 40 硬件光线追踪 (RayQuery / SER / OMM) 与独立异步计算队列能力查询
    virtual bool SupportsRayQuery() const = 0;
    virtual bool SupportsSer() const = 0;
    virtual bool SupportsOmm() const = 0;
    virtual const char* GetSerReorderingHintName() const = 0;
    virtual bool HasDedicatedAsyncCompute() const = 0;
    virtual FRHICommandList* BeginAsyncCompute() = 0;
    virtual void SubmitAsyncCompute() = 0;
    virtual void SplitGraphicsBeforeAsyncWait() = 0;
    virtual uint32_t RegisterBindlessSampler(FRHISampler* InSampler) = 0;
    virtual uint32_t RegisterBindlessTexture(FRHITextureView* InView) = 0;
    virtual void UpdateBindlessTexture(uint32_t InSlot, FRHITextureView* InView) = 0;
    virtual uint32_t RegisterBindlessStorageTexture(FRHITextureView* InView) = 0;
    virtual void UpdateBindlessStorageTexture(uint32_t InSlot, FRHITextureView* InView) = 0;
    virtual uint32_t RegisterBindlessStorageBuffer(FRHIBuffer* InBuffer) = 0;
    virtual void UpdateBindlessStorageBuffer(uint32_t InSlot, FRHIBuffer* InBuffer) = 0;

    // 调试对象命名与 GPU 时间戳性能分析接口
    virtual void SetResourceName(FRHIResource* InResource, const char* InName) = 0;
    virtual const std::vector<FGpuTimingResult>& GetLastFrameGpuTimings() const = 0;
    virtual void ResolveFinalGpuTimings(uint32_t InFrameSlot) = 0;

    // 自动化验证与截图接口
    virtual void CaptureSwapchainToPNG(const std::string& InOutputPath) = 0;
    virtual uint32_t GetValidationErrorCount() const = 0;
    virtual uint32_t GetValidationWarningCount() const = 0;
};
