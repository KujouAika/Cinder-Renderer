#pragma once
#include "RHI/RHIDefinitions.h"

class FRHIResource {
public:
    virtual ~FRHIResource() = default;
};

// 1. Buffer 基类
class FRHIBuffer : public FRHIResource {
public:
    FRHIBuffer(const FRHIBufferDesc& InDesc) : Desc(InDesc) {}
    const FRHIBufferDesc& GetDesc() const { return Desc; }
protected:
    FRHIBufferDesc Desc;
};

class FRHITexture : public FRHIResource {
public:
    FRHITexture(const FRHITextureDesc& InDesc) : Desc(InDesc) {}
    const FRHITextureDesc& GetDesc() const { return Desc; }
protected:
    FRHITextureDesc Desc;
};

// 纹理视图基类
class FRHITextureView : public FRHIResource {
public:
    virtual ~FRHITextureView() = default;
};

// 管线基类
class FRHIPipeline : public FRHIResource {
public:
    virtual ~FRHIPipeline() = default;
};

// 5. Shader 基类
class FRHIShader : public FRHIResource {
public:
    virtual ~FRHIShader() = default;
};