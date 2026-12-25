#pragma once
#include "RHI/RHIDefinitions.h"
#include "RHI/RHIResources.h"

class FRHICommandList
{
public:
    virtual ~FRHICommandList() = default;

    // --- 生命周期 ---
    virtual void Begin() = 0;
    virtual void End() = 0;

    // --- 渲染流程 ---
    virtual void BeginRendering(const FRHIRenderingInfo& InInfo) = 0;
    virtual void EndRendering() = 0;

    // --- 状态设置 ---
    virtual void BindPipeline(FRHIPipeline* InPipeline) = 0;
    virtual void BindBindlessResources(FRHIPipeline* InPipeline) = 0;
    virtual void BindIndexBuffer(FRHIBuffer* InBuffer, uint64_t InOffset = 0, ERHIIndexType InIndexType = ERHIIndexType::UInt32) = 0;
    virtual void SetViewport(const FRHIViewport& InViewport) = 0;
    virtual void SetScissor(const FRHIScissor& InScissor) = 0;
    virtual void PushConstants(uint32_t InOffset, uint32_t InSize, const void* InData) = 0;
    virtual void PushConstants(ERHIShaderStage InStages, uint32_t InOffset, uint32_t InSize, const void* InData) = 0;

    // --- 绘制与计算调度 ---
    virtual void Draw(uint32_t InVertexCount, uint32_t InInstanceCount, uint32_t InFirstVertex, uint32_t InFirstInstance) = 0;
    virtual void DrawIndexed(uint32_t InIndexCount, uint32_t InInstanceCount, uint32_t InFirstIndex, int32_t InVertexOffset, uint32_t InFirstInstance) = 0;
    virtual void DrawIndexedIndirect(FRHIBuffer* InIndirectBuffer, uint64_t InOffset, uint32_t InDrawCount, uint32_t InStride) = 0;
    virtual void DrawIndexedIndirectCount(FRHIBuffer* InIndirectBuffer, uint64_t InOffset, FRHIBuffer* InCountBuffer, uint64_t InCountOffset, uint32_t InMaxDrawCount, uint32_t InStride) = 0;
    virtual void DrawMeshTasks(uint32_t InGroupCountX, uint32_t InGroupCountY, uint32_t InGroupCountZ) = 0;
    virtual void DrawMeshTasksIndirect(FRHIBuffer* InIndirectBuffer, uint64_t InOffset, uint32_t InDrawCount, uint32_t InStride) = 0;
    virtual void Dispatch(uint32_t InGroupCountX, uint32_t InGroupCountY, uint32_t InGroupCountZ) = 0;
    virtual void DispatchIndirect(FRHIBuffer* InIndirectBuffer, uint64_t InOffset = 0) = 0;

    // --- 传输指令 ---
    virtual void CopyBuffer(FRHIBuffer* InSrcBuffer, FRHIBuffer* InDstBuffer, uint64_t InSrcOffset, uint64_t InDstOffset, uint64_t InSize) = 0;
    virtual void CopyBufferToTexture(FRHIBuffer* InSrcBuffer, FRHITexture* InDstTexture, uint32_t InMipLevel = 0, uint64_t InBufferOffset = 0) = 0;
    virtual void FillBuffer(FRHIBuffer* InDstBuffer, uint64_t InOffset, uint64_t InSize, uint32_t InData) = 0;

    // --- 同步屏障 (Sync2) ---
    virtual void ResourceBarrier(const std::vector<FRHITextureBarrier>& InBarriers) = 0;
    virtual void BufferBarrier(const std::vector<FRHIBufferBarrier>& InBarriers) = 0;

    // --- 调试标记与 GPU 时间戳采样 ---
    virtual void BeginDebugLabel(const char* InName, const float InColor[4] = nullptr) = 0;
    virtual void EndDebugLabel() = 0;
    virtual void BeginGpuTimestamp(const char* InName) = 0;
    virtual void EndGpuTimestamp(const char* InName) = 0;
};
