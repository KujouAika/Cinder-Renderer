#include "RHI/RenderGraph.h"
#include "Core/Macro.h"
#include <iostream>

bool FRenderGraph::IsWriteState(ERHIResourceState InState)
{
    switch (InState)
    {
    case ERHIResourceState::ColorAttachment:
    case ERHIResourceState::DepthStencilWrite:
    case ERHIResourceState::UnorderedAccess:
    case ERHIResourceState::TaskShaderUnorderedAccess:
    case ERHIResourceState::TransferDst:
        return true;
    default:
        return false;
    }
}

void FRenderGraph::Reset()
{
    ImportedTextures.clear();
    ImportedBuffers.clear();
    Passes.clear();
    Stats = {};
    bCompiled = false;
}

FRGTextureHandle FRenderGraph::ImportTexture(
    const char* InName,
    FRHITexture* InTexture,
    ERHIResourceState InInitialState,
    ERHIResourceState* InOutExternalState)
{
    check(InTexture != nullptr);
    FImportedTexture Entry{};
    Entry.Name = (InName != nullptr) ? InName : "UnnamedRGTexture";
    Entry.Texture = InTexture;
    Entry.InitialState = InInitialState;
    Entry.TrackedState = InInitialState;
    Entry.ExternalStatePtr = InOutExternalState;

    const uint32_t HandleIdx = static_cast<uint32_t>(ImportedTextures.size());
    ImportedTextures.push_back(std::move(Entry));
    return FRGTextureHandle{ HandleIdx };
}

FRGBufferHandle FRenderGraph::ImportBuffer(
    const char* InName,
    FRHIBuffer* InBuffer,
    ERHIResourceState InInitialState,
    ERHIResourceState* InOutExternalState)
{
    check(InBuffer != nullptr);
    FImportedBuffer Entry{};
    Entry.Name = (InName != nullptr) ? InName : "UnnamedRGBuffer";
    Entry.Buffer = InBuffer;
    Entry.InitialState = InInitialState;
    Entry.TrackedState = InInitialState;
    Entry.ExternalStatePtr = InOutExternalState;

    const uint32_t HandleIdx = static_cast<uint32_t>(ImportedBuffers.size());
    ImportedBuffers.push_back(std::move(Entry));
    return FRGBufferHandle{ HandleIdx };
}

void FRenderGraph::AddPass(
    const char* InName,
    ERenderGraphQueue InQueue,
    std::vector<FRGTextureAccess> InTexReads,
    std::vector<FRGTextureAccess> InTexWrites,
    std::vector<FRGBufferAccess> InBufReads,
    std::vector<FRGBufferAccess> InBufWrites,
    std::function<void(FRHICommandList*)> InExecuteFn)
{
    FPassNode Node{};
    Node.Name = (InName != nullptr) ? InName : "UnnamedRGPass";
    Node.Queue = InQueue;
    Node.TexReads = std::move(InTexReads);
    Node.TexWrites = std::move(InTexWrites);
    Node.BufReads = std::move(InBufReads);
    Node.BufWrites = std::move(InBufWrites);
    Node.ExecuteFn = std::move(InExecuteFn);
    Passes.push_back(std::move(Node));
    bCompiled = false;
}

void FRenderGraph::Compile()
{
    Stats = {};
    Stats.TotalPasses = static_cast<uint32_t>(Passes.size());

    // 将全部导入资源重置为初始状态，逐 Pass 推导最小 Sync2 屏障集合
    for (FImportedTexture& Tex : ImportedTextures)
    {
        Tex.TrackedState = Tex.InitialState;
    }
    for (FImportedBuffer& Buf : ImportedBuffers)
    {
        Buf.TrackedState = Buf.InitialState;
    }

    for (FPassNode& Pass : Passes)
    {
        if (Pass.Queue == ERenderGraphQueue::AsyncCompute)
        {
            ++Stats.AsyncComputePasses;
        }
        else
        {
            ++Stats.GraphicsPasses;
        }

        Pass.PreTexBarriers.clear();
        Pass.PreBufBarriers.clear();
        Pass.PostTexStates.clear();
        Pass.PostBufStates.clear();
        Pass.ElidedBarriers = 0;

        auto ProcessTextureAccess = [&](const FRGTextureAccess& InAccess, bool bInForceWrite)
        {
            if (!InAccess.Handle.IsValid() || InAccess.Handle.Index >= ImportedTextures.size())
            {
                return;
            }
            FImportedTexture& Res = ImportedTextures[InAccess.Handle.Index];
            const ERHIResourceState OldState = Res.TrackedState;
            const ERHIResourceState NewState = InAccess.State;
            const bool bNeedsBarrier =
                (OldState != NewState) ||
                bInForceWrite ||
                IsWriteState(NewState);

            if (bNeedsBarrier)
            {
                FRHITextureBarrier Barrier{};
                Barrier.Texture = Res.Texture;
                Barrier.OldState = OldState;
                Barrier.NewState = NewState;
                Barrier.BaseMipLevel = InAccess.BaseMipLevel;
                Barrier.MipCount = InAccess.MipCount;
                Pass.PreTexBarriers.push_back(Barrier);
                ++Stats.EmittedBarriers;
            }
            else
            {
                // 连续只读相同状态：安全消除冗余屏障
                ++Pass.ElidedBarriers;
                ++Stats.SkippedRedundantBarriers;
            }

            Res.TrackedState = NewState;
            Pass.PostTexStates.emplace_back(InAccess.Handle.Index, NewState);
        };

        auto ProcessBufferAccess = [&](const FRGBufferAccess& InAccess, bool bInForceWrite)
        {
            if (!InAccess.Handle.IsValid() || InAccess.Handle.Index >= ImportedBuffers.size())
            {
                return;
            }
            FImportedBuffer& Res = ImportedBuffers[InAccess.Handle.Index];
            const ERHIResourceState OldState = Res.TrackedState;
            const ERHIResourceState NewState = InAccess.State;
            const bool bNeedsBarrier =
                (OldState != NewState) ||
                bInForceWrite ||
                IsWriteState(NewState);

            if (bNeedsBarrier)
            {
                FRHIBufferBarrier Barrier{};
                Barrier.Buffer = Res.Buffer;
                Barrier.OldState = OldState;
                Barrier.NewState = NewState;
                Barrier.Offset = InAccess.Offset;
                Barrier.Size = InAccess.Size;
                Pass.PreBufBarriers.push_back(Barrier);
                ++Stats.EmittedBarriers;
            }
            else
            {
                ++Pass.ElidedBarriers;
                ++Stats.SkippedRedundantBarriers;
            }

            Res.TrackedState = NewState;
            Pass.PostBufStates.emplace_back(InAccess.Handle.Index, NewState);
        };

        for (const FRGTextureAccess& Read : Pass.TexReads)
        {
            ProcessTextureAccess(Read, false);
        }
        for (const FRGTextureAccess& Write : Pass.TexWrites)
        {
            ProcessTextureAccess(Write, true);
        }
        for (const FRGBufferAccess& Read : Pass.BufReads)
        {
            ProcessBufferAccess(Read, false);
        }
        for (const FRGBufferAccess& Write : Pass.BufWrites)
        {
            ProcessBufferAccess(Write, true);
        }
    }

    bCompiled = true;
}

void FRenderGraph::Execute(FRHICommandList* InCmdList)
{
    check(InCmdList != nullptr);
    if (!bCompiled)
    {
        Compile();
    }

    for (const FPassNode& Pass : Passes)
    {
        if (!Pass.PreTexBarriers.empty())
        {
            InCmdList->ResourceBarrier(Pass.PreTexBarriers);
        }
        if (!Pass.PreBufBarriers.empty())
        {
            InCmdList->BufferBarrier(Pass.PreBufBarriers);
        }

        // 在进入 Pass 回调前更新外部状态指针，保证子系统看到的是最新已同步的 Sync2 状态
        for (const auto& [TexIdx, NewState] : Pass.PostTexStates)
        {
            if (ImportedTextures[TexIdx].ExternalStatePtr != nullptr)
            {
                *ImportedTextures[TexIdx].ExternalStatePtr = NewState;
            }
        }
        for (const auto& [BufIdx, NewState] : Pass.PostBufStates)
        {
            if (ImportedBuffers[BufIdx].ExternalStatePtr != nullptr)
            {
                *ImportedBuffers[BufIdx].ExternalStatePtr = NewState;
            }
        }

        if (Pass.ExecuteFn)
        {
            Pass.ExecuteFn(InCmdList);
        }
    }
}

void FRenderGraph::PrintSummary(bool bInVerbose) const
{
    std::cout << "[RenderGraph] Passes=" << Stats.TotalPasses
              << " (Gfx=" << Stats.GraphicsPasses
              << ", AsyncCompute=" << Stats.AsyncComputePasses << ")"
              << ", Barriers=" << Stats.EmittedBarriers
              << ", Elided=" << Stats.SkippedRedundantBarriers
              << std::endl;

    if (bInVerbose)
    {
        for (size_t i = 0; i < Passes.size(); ++i)
        {
            const FPassNode& Pass = Passes[i];
            std::cout << "  - RG[" << i << "] " << Pass.Name
                      << " (" << (Pass.Queue == ERenderGraphQueue::AsyncCompute ? "AsyncCompute" : "Graphics") << ")"
                      << ": TexBarriers=" << Pass.PreTexBarriers.size()
                      << ", BufBarriers=" << Pass.PreBufBarriers.size()
                      << ", Elided=" << Pass.ElidedBarriers
                      << std::endl;
        }
    }
}
