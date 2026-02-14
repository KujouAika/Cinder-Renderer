#include "RHI/Vulkan/VulkanQueue.h"

FVulkanQueue::FVulkanQueue(FVulkanDevice& InDevice, uint32_t InFamilyIndex, EVulkanQueueType InQueueType)
{
    vkGetDeviceQueue(InDevice.GetLogicalDevice(), InFamilyIndex, 0, &Handle);
}

void FVulkanQueue::Submit(const VkSubmitInfo2& SubmitInfo, VkFence Fence)
{
    Submit(1, &SubmitInfo, Fence);
}

void FVulkanQueue::Submit(uint32_t SubmitCount, const VkSubmitInfo2* pSubmits, VkFence Fence)
{
    // 加锁，确保多线程下不会同时向同一个 Queue 提交指令
    std::lock_guard<std::mutex> Lock(Mutex);
    vkQueueSubmit2(Handle, SubmitCount, pSubmits, Fence);
}

VkResult FVulkanQueue::Present(const VkPresentInfoKHR& PresentInfo)
{
    // Present 同样需要对 Queue 加锁
    std::lock_guard<std::mutex> Lock(Mutex);
    return vkQueuePresentKHR(Handle, &PresentInfo);
}
