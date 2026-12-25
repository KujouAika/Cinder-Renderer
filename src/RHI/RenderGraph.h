#pragma once

#include "RHI/RHICommandList.h"
#include "RHI/RHIDefinitions.h"
#include "RHI/RHIResources.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// =============================================================================
// ERenderGraphQueue: RenderGraph 节点目标执行队列类型
// =============================================================================
enum class ERenderGraphQueue : uint8_t
{
    Graphics = 0,
    AsyncCompute = 1
};

struct FRGTextureHandle
{
    uint32_t Index = UINT32_MAX;
    bool IsValid() const { return Index != UINT32_MAX; }
};

struct FRGBufferHandle
{
    uint32_t Index = UINT32_MAX;
    bool IsValid() const { return Index != UINT32_MAX; }
};

struct FRGTextureAccess
{
    FRGTextureHandle Handle;
    ERHIResourceState State = ERHIResourceState::Undefined;
    uint32_t BaseMipLevel = 0;
    uint32_t MipCount = UINT32_MAX;
};

struct FRGBufferAccess
{
    FRGBufferHandle Handle;
    ERHIResourceState State = ERHIResourceState::Undefined;
    uint64_t Offset = 0;
    uint64_t Size = UINT64_MAX;
};

// RenderGraph 编译与屏障消除统计遥测
struct FRGStats
{
    uint32_t TotalPasses = 0;
    uint32_t GraphicsPasses = 0;
    uint32_t AsyncComputePasses = 0;
    uint32_t EmittedBarriers = 0;
    uint32_t SkippedRedundantBarriers = 0;
};

// =============================================================================
// FRenderGraph: 轻量零开销 Vulkan 1.3 Sync2 帧图调度与自动屏障编译器
//   - 支持 ImportTexture / ImportBuffer 接管外部持久化资源的实时状态追踪
//   - Compile() 自动计算生产者-消费者精确状态转换，严格消除冗余只读屏障 (Elided)
//   - Execute() 按节点批量发射精确 Sync2 屏障并回写外部状态指针，零 ALL_COMMANDS_BIT
// =============================================================================
class FRenderGraph
{
public:
    FRenderGraph() = default;
    ~FRenderGraph() = default;

    FRenderGraph(const FRenderGraph&) = delete;
    FRenderGraph& operator=(const FRenderGraph&) = delete;

    // 清空当前帧图节点与导入资源（保留预分配容器容量以实现零逐帧堆分配抖动）
    void Reset();

    // 导入外部纹理资源，可选传入外部状态指针以便 Execute 后自动同步最终状态
    FRGTextureHandle ImportTexture(
        const char* InName,
        FRHITexture* InTexture,
        ERHIResourceState InInitialState,
        ERHIResourceState* InOutExternalState = nullptr);

    // 导入外部缓冲资源，可选传入外部状态指针以便 Execute 后自动同步最终状态
    FRGBufferHandle ImportBuffer(
        const char* InName,
        FRHIBuffer* InBuffer,
        ERHIResourceState InInitialState,
        ERHIResourceState* InOutExternalState = nullptr);

    // 注册渲染/计算节点及其读写资源声明
    void AddPass(
        const char* InName,
        ERenderGraphQueue InQueue,
        std::vector<FRGTextureAccess> InTexReads,
        std::vector<FRGTextureAccess> InTexWrites,
        std::vector<FRGBufferAccess> InBufReads,
        std::vector<FRGBufferAccess> InBufWrites,
        std::function<void(FRHICommandList*)> InExecuteFn);

    // 编译帧图 DAG：推导每个节点的精确最小 Sync2 屏障集合并统计冗余消除计数
    void Compile();

    // 执行已编译的帧图节点：发射批量 Sync2 屏障、同步外部状态并调用各 Pass 录制回调
    void Execute(FRHICommandList* InCmdList);

    const FRGStats& GetStats() const { return Stats; }

    // 输出帧图编译汇总日志（bInVerbose=true 时逐 Pass 打印屏障明细）
    void PrintSummary(bool bInVerbose = false) const;

private:
    static bool IsWriteState(ERHIResourceState InState);

    struct FImportedTexture
    {
        std::string Name;
        FRHITexture* Texture = nullptr;
        ERHIResourceState InitialState = ERHIResourceState::Undefined;
        ERHIResourceState TrackedState = ERHIResourceState::Undefined;
        ERHIResourceState* ExternalStatePtr = nullptr;
    };

    struct FImportedBuffer
    {
        std::string Name;
        FRHIBuffer* Buffer = nullptr;
        ERHIResourceState InitialState = ERHIResourceState::Undefined;
        ERHIResourceState TrackedState = ERHIResourceState::Undefined;
        ERHIResourceState* ExternalStatePtr = nullptr;
    };

    struct FPassNode
    {
        std::string Name;
        ERenderGraphQueue Queue = ERenderGraphQueue::Graphics;
        std::vector<FRGTextureAccess> TexReads;
        std::vector<FRGTextureAccess> TexWrites;
        std::vector<FRGBufferAccess> BufReads;
        std::vector<FRGBufferAccess> BufWrites;
        std::function<void(FRHICommandList*)> ExecuteFn;

        // Compile() 生成的精确前导 Sync2 屏障列表与状态更新表
        std::vector<FRHITextureBarrier> PreTexBarriers;
        std::vector<FRHIBufferBarrier> PreBufBarriers;
        std::vector<std::pair<uint32_t, ERHIResourceState>> PostTexStates;
        std::vector<std::pair<uint32_t, ERHIResourceState>> PostBufStates;
        uint32_t ElidedBarriers = 0;
    };

    std::vector<FImportedTexture> ImportedTextures;
    std::vector<FImportedBuffer> ImportedBuffers;
    std::vector<FPassNode> Passes;
    FRGStats Stats{};
    bool bCompiled = false;
};
