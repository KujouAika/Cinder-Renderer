#pragma once
#include "RHI/RHIDefinitions.h"
#include "RHI/RHIResources.h"

class FRHICommandList {
public:
    virtual ~FRHICommandList() = default;

    // --- 生命周期 ---
    virtual void Begin() = 0;
    virtual void End() = 0;

    // --- 渲染流程 ---
    virtual void BeginRendering(const FRHIRenderingInfo& Info) = 0;
    virtual void EndRendering() = 0;

    // --- 状态设置 ---
    virtual void BindPipeline(FRHIPipeline* Pipeline) = 0;
    virtual void SetViewport(const FRHIViewport& Viewport) = 0;
    virtual void SetScissor(const FRHIScissor& Scissor) = 0;
    virtual void PushConstants(uint32_t Offset, uint32_t Size, const void* Data) = 0;

    // --- 绘制 ---
    virtual void Draw(uint32_t VertexCount, uint32_t InstanceCount, uint32_t FirstVertex, uint32_t FirstInstance) = 0;
    virtual void ResourceBarrier(const std::vector<FRHITextureBarrier>& Barriers) = 0;
};