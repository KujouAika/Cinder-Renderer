#pragma once

#include "Core/Config.h"
#include "RHI/RHIDefinitions.h"
#include "RHI/Vulkan/VulkanCommon.h"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

// =============================================================================
// FVulkanProfiler: 基于 Vulkan 1.3 vkCmdWriteTimestamp2 的零停顿 GPU 时间戳性能分析器
//   - 为每个 Frame-in-Flight 预分配 32 个时间戳查询槽（单帧最多 16 个命名 GPU 作用域）
//   - 帧首在 Timeline Semaphore 等待完成后回读同一帧槽上一周期结果（零额外 CPU 停顿）
//   - 退出阶段支持在 WaitUntilIdle() 后显式解析剩余帧槽，确保短帧测试也能采集完整耗时
// =============================================================================
class FVulkanProfiler
{
public:
    static constexpr uint32_t QUERIES_PER_FRAME = 48;
    static constexpr uint32_t TOTAL_QUERIES = MAX_FRAMES_IN_FLIGHT * QUERIES_PER_FRAME;

    FVulkanProfiler() = default;
    ~FVulkanProfiler();

    FVulkanProfiler(const FVulkanProfiler&) = delete;
    FVulkanProfiler& operator=(const FVulkanProfiler&) = delete;

    void Init(VkPhysicalDevice InPhysicalDevice, VkDevice InLogicalDevice, uint32_t InGraphicsQueueFamilyIndex);
    void Destroy();

    // 在每帧录制开始时调用：先解析上一周期同一帧槽结果，再重置本帧槽查询池
    void BeginFrameQuery(VkCommandBuffer InCmdBuffer, uint32_t InFrameSlot);

    // 写入作用域起始/结束时间戳（使用 Vulkan 1.3 vkCmdWriteTimestamp2）
    void BeginScope(
        VkCommandBuffer InCmdBuffer,
        const char* InName,
        VkPipelineStageFlags2 InStage = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);
    void EndScope(
        VkCommandBuffer InCmdBuffer,
        const char* InName,
        VkPipelineStageFlags2 InStage = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);

    // 解析指定帧槽的已完成时间戳查询（可用于正常帧首或 WaitUntilIdle 后的收尾解析）
    bool ResolveFrameSlot(uint32_t InFrameSlot);

    bool IsSupported() const { return bSupported; }
    const std::vector<FGpuTimingResult>& GetLastFrameResults() const { return LastFrameResults; }

private:
    struct FScopeRecord
    {
        std::string Name;
        uint32_t StartQuery = 0;
        uint32_t EndQuery = 0;
        bool bClosed = false;
    };

    struct FFrameSlotState
    {
        std::vector<FScopeRecord> Scopes;
        std::vector<size_t> OpenScopeStack;
        uint32_t UsedQueries = 0;
        bool bSubmitted = false;
    };

    VkDevice LogicalDevice = VK_NULL_HANDLE;
    VkQueryPool QueryPool = VK_NULL_HANDLE;
    float TimestampPeriodNs = 0.0f;
    uint32_t TimestampValidBits = 0;
    bool bSupported = false;

    uint32_t ActiveFrameSlot = 0;
    std::array<FFrameSlotState, MAX_FRAMES_IN_FLIGHT> FrameSlots;
    std::vector<FGpuTimingResult> LastFrameResults;
};
