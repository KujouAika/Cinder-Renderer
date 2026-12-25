#include "RHI/Vulkan/VulkanProfiler.h"
#include <iostream>
#include <stdexcept>

FVulkanProfiler::~FVulkanProfiler()
{
    Destroy();
}

void FVulkanProfiler::Init(
    VkPhysicalDevice InPhysicalDevice,
    VkDevice InLogicalDevice,
    uint32_t InGraphicsQueueFamilyIndex)
{
    Destroy();

    LogicalDevice = InLogicalDevice;
    if (InPhysicalDevice == VK_NULL_HANDLE || LogicalDevice == VK_NULL_HANDLE)
    {
        return;
    }

    // 1. 读取 GPU 时间戳周期 (纳秒/Tick)
    VkPhysicalDeviceProperties DeviceProps{};
    vkGetPhysicalDeviceProperties(InPhysicalDevice, &DeviceProps);
    TimestampPeriodNs = DeviceProps.limits.timestampPeriod;

    // 2. 检查图形队列族是否支持有效时间戳位宽
    uint32_t QueueFamilyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(InPhysicalDevice, &QueueFamilyCount, nullptr);
    if (InGraphicsQueueFamilyIndex < QueueFamilyCount)
    {
        std::vector<VkQueueFamilyProperties> QueueFamilies(QueueFamilyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(InPhysicalDevice, &QueueFamilyCount, QueueFamilies.data());
        TimestampValidBits = QueueFamilies[InGraphicsQueueFamilyIndex].timestampValidBits;
    }

    if (TimestampPeriodNs <= 0.0f || TimestampValidBits == 0U)
    {
        bSupported = false;
        std::cout << "提示：当前 GPU 或图形队列不支持时间戳查询，已禁用 GPU Profiler" << std::endl;
        return;
    }

    // 3. 创建 TIMESTAMP QueryPool (MAX_FRAMES_IN_FLIGHT * 32)
    VkQueryPoolCreateInfo PoolInfo{};
    ZeroVulkanStruct(PoolInfo, VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
    PoolInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
    PoolInfo.queryCount = TOTAL_QUERIES;

    if (vkCreateQueryPool(LogicalDevice, &PoolInfo, nullptr, &QueryPool) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：创建 GPU 时间戳查询池 (VkQueryPool) 失败！");
    }

    bSupported = true;
    std::cout << "GPU 时间戳分析器初始化成功 (Sync2 vkCmdWriteTimestamp2, Period="
              << TimestampPeriodNs << " ns, ValidBits=" << TimestampValidBits
              << ", Queries=" << TOTAL_QUERIES << ")" << std::endl;
}

void FVulkanProfiler::Destroy()
{
    if (QueryPool != VK_NULL_HANDLE && LogicalDevice != VK_NULL_HANDLE)
    {
        vkDestroyQueryPool(LogicalDevice, QueryPool, nullptr);
        QueryPool = VK_NULL_HANDLE;
    }

    for (auto& Slot : FrameSlots)
    {
        Slot.Scopes.clear();
        Slot.OpenScopeStack.clear();
        Slot.UsedQueries = 0;
        Slot.bSubmitted = false;
    }
    LastFrameResults.clear();
    LogicalDevice = VK_NULL_HANDLE;
    TimestampPeriodNs = 0.0f;
    TimestampValidBits = 0;
    bSupported = false;
    ActiveFrameSlot = 0;
}

void FVulkanProfiler::BeginFrameQuery(VkCommandBuffer InCmdBuffer, uint32_t InFrameSlot)
{
    if (!bSupported || InCmdBuffer == VK_NULL_HANDLE || InFrameSlot >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    // 1. 先解析上一周期同槽位的已完成时间戳结果（Timeline Semaphore 已保证完成，零 CPU 停顿）
    if (FrameSlots[InFrameSlot].bSubmitted && FrameSlots[InFrameSlot].UsedQueries > 0U)
    {
        ResolveFrameSlot(InFrameSlot);
    }

    // 2. 清空本帧槽位状态并重置对应区间的 QueryPool
    ActiveFrameSlot = InFrameSlot;
    FFrameSlotState& Slot = FrameSlots[ActiveFrameSlot];
    Slot.Scopes.clear();
    Slot.OpenScopeStack.clear();
    Slot.UsedQueries = 0;
    Slot.bSubmitted = false;

    const uint32_t SlotBase = ActiveFrameSlot * QUERIES_PER_FRAME;
    vkCmdResetQueryPool(InCmdBuffer, QueryPool, SlotBase, QUERIES_PER_FRAME);
}

void FVulkanProfiler::BeginScope(
    VkCommandBuffer InCmdBuffer,
    const char* InName,
    VkPipelineStageFlags2 InStage)
{
    if (!bSupported || InCmdBuffer == VK_NULL_HANDLE || InName == nullptr)
    {
        return;
    }

    FFrameSlotState& Slot = FrameSlots[ActiveFrameSlot];
    // 预留至少 2 个查询槽用于成对的 Begin/End
    if (Slot.UsedQueries + 2U > QUERIES_PER_FRAME)
    {
        return;
    }

    const uint32_t LocalQueryIndex = Slot.UsedQueries++;
    const uint32_t GlobalQueryIndex = ActiveFrameSlot * QUERIES_PER_FRAME + LocalQueryIndex;

    FScopeRecord Record{};
    Record.Name = InName;
    Record.StartQuery = LocalQueryIndex;
    Record.EndQuery = 0;
    Record.bClosed = false;

    const size_t ScopeIndex = Slot.Scopes.size();
    Slot.Scopes.push_back(std::move(Record));
    Slot.OpenScopeStack.push_back(ScopeIndex);
    Slot.bSubmitted = true;

    vkCmdWriteTimestamp2(InCmdBuffer, InStage, QueryPool, GlobalQueryIndex);
}

void FVulkanProfiler::EndScope(
    VkCommandBuffer InCmdBuffer,
    const char* InName,
    VkPipelineStageFlags2 InStage)
{
    if (!bSupported || InCmdBuffer == VK_NULL_HANDLE || InName == nullptr)
    {
        return;
    }

    FFrameSlotState& Slot = FrameSlots[ActiveFrameSlot];
    if (Slot.UsedQueries >= QUERIES_PER_FRAME || Slot.OpenScopeStack.empty())
    {
        return;
    }

    // 从栈顶向下匹配最近的同名未关闭作用域（支持嵌套作用域如 FrameTotal）
    size_t MatchedStackPos = Slot.OpenScopeStack.size();
    for (size_t i = Slot.OpenScopeStack.size(); i > 0; --i)
    {
        const size_t ScopeIdx = Slot.OpenScopeStack[i - 1];
        if (!Slot.Scopes[ScopeIdx].bClosed && Slot.Scopes[ScopeIdx].Name == InName)
        {
            MatchedStackPos = i - 1;
            break;
        }
    }

    if (MatchedStackPos == Slot.OpenScopeStack.size())
    {
        return;
    }

    const size_t ScopeIdx = Slot.OpenScopeStack[MatchedStackPos];
    Slot.OpenScopeStack.erase(Slot.OpenScopeStack.begin() + static_cast<std::ptrdiff_t>(MatchedStackPos));

    const uint32_t LocalQueryIndex = Slot.UsedQueries++;
    const uint32_t GlobalQueryIndex = ActiveFrameSlot * QUERIES_PER_FRAME + LocalQueryIndex;

    Slot.Scopes[ScopeIdx].EndQuery = LocalQueryIndex;
    Slot.Scopes[ScopeIdx].bClosed = true;

    vkCmdWriteTimestamp2(InCmdBuffer, InStage, QueryPool, GlobalQueryIndex);
}

bool FVulkanProfiler::ResolveFrameSlot(uint32_t InFrameSlot)
{
    if (!bSupported || QueryPool == VK_NULL_HANDLE || InFrameSlot >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    FFrameSlotState& Slot = FrameSlots[InFrameSlot];
    if (!Slot.bSubmitted || Slot.UsedQueries == 0U)
    {
        return false;
    }

    std::vector<uint64_t> RawTimestamps(Slot.UsedQueries, 0ULL);
    const uint32_t SlotBase = InFrameSlot * QUERIES_PER_FRAME;
    const VkResult Result = vkGetQueryPoolResults(
        LogicalDevice,
        QueryPool,
        SlotBase,
        Slot.UsedQueries,
        RawTimestamps.size() * sizeof(uint64_t),
        RawTimestamps.data(),
        sizeof(uint64_t),
        VK_QUERY_RESULT_64_BIT);

    if (Result != VK_SUCCESS)
    {
        return false;
    }

    const uint64_t ValidMask = (TimestampValidBits >= 64U)
        ? ~0ULL
        : ((1ULL << TimestampValidBits) - 1ULL);

    LastFrameResults.clear();
    LastFrameResults.reserve(Slot.Scopes.size());

    for (const FScopeRecord& Scope : Slot.Scopes)
    {
        if (!Scope.bClosed || Scope.StartQuery >= RawTimestamps.size() || Scope.EndQuery >= RawTimestamps.size())
        {
            continue;
        }

        const uint64_t StartTick = RawTimestamps[Scope.StartQuery] & ValidMask;
        const uint64_t EndTick = RawTimestamps[Scope.EndQuery] & ValidMask;
        const uint64_t DeltaTicks = (EndTick - StartTick) & ValidMask;
        const double DurationMs = static_cast<double>(DeltaTicks) * static_cast<double>(TimestampPeriodNs) * 1e-6;

        // 同一帧内同名作用域（如 Phase 1 + Phase 2 的 SwRasterize / HybridResolve）按帧聚合累加
        bool bMerged = false;
        for (FGpuTimingResult& Existing : LastFrameResults)
        {
            if (Existing.Name == Scope.Name)
            {
                Existing.DurationMs += DurationMs;
                bMerged = true;
                break;
            }
        }
        if (!bMerged)
        {
            LastFrameResults.push_back(FGpuTimingResult{ Scope.Name, DurationMs });
        }
    }

    // 标记本槽已解析，防止退出阶段重复解析覆盖
    Slot.bSubmitted = false;
    Slot.UsedQueries = 0;
    Slot.Scopes.clear();
    Slot.OpenScopeStack.clear();

    return !LastFrameResults.empty();
}
