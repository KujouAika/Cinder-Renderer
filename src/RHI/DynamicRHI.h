#pragma once
#include "RHI/RHICommandList.h"

class FDynamicRHI {
public:
    virtual ~FDynamicRHI() = default;

    virtual void Init() = 0;
    virtual void Shutdown() = 0;
    virtual void Resize(const uint32_t& width, const uint32_t& height) = 0;
    virtual void WaitUntilIdle() = 0;

    virtual class FRHICommandList* BeginFrame() = 0;
    virtual void EndFrame() = 0;
};

// 全局路由指针
extern FDynamicRHI* GDynamicRHI;