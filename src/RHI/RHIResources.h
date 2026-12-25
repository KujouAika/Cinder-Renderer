#pragma once
#include "RHI/RHIDefinitions.h"

class FRHIResource
{
public:
    virtual ~FRHIResource() = default;
};

// 1. Buffer 基类
class FRHIBuffer : public FRHIResource
{
public:
    explicit FRHIBuffer(const FRHIBufferDesc& InDesc) : Desc(InDesc) {}
    const FRHIBufferDesc& GetDesc() const { return Desc; }

    virtual uint64_t GetDeviceAddress() const { return 0; }
    virtual void* Map() { return nullptr; }
    virtual void Unmap() {}
    virtual void Flush(uint64_t InOffset = 0, uint64_t InSize = UINT64_MAX) const {}
    virtual void Invalidate(uint64_t InOffset = 0, uint64_t InSize = UINT64_MAX) const {}

protected:
    FRHIBufferDesc Desc;
};

// 2. 纹理视图基类
class FRHITextureView : public FRHIResource
{
public:
    virtual ~FRHITextureView() = default;
};

// 3. 纹理基类
class FRHITexture : public FRHIResource
{
public:
    explicit FRHITexture(const FRHITextureDesc& InDesc) : Desc(InDesc) {}
    const FRHITextureDesc& GetDesc() const { return Desc; }

    virtual FRHITextureView* GetDefaultView() const { return nullptr; }

protected:
    FRHITextureDesc Desc;
};

// 4. 采样器基类
class FRHISampler : public FRHIResource
{
public:
    explicit FRHISampler(const FRHISamplerDesc& InDesc) : Desc(InDesc) {}
    const FRHISamplerDesc& GetDesc() const { return Desc; }

protected:
    FRHISamplerDesc Desc;
};

// 5. 管线基类
class FRHIPipeline : public FRHIResource
{
public:
    virtual ~FRHIPipeline() = default;
};

// 6. Shader 基类
class FRHIShader : public FRHIResource
{
public:
    virtual ~FRHIShader() = default;
};
