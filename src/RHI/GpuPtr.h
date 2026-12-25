#pragma once

#include "Core/Macro.h"
#include "RHI/RHIDevice.h"
#include "RHI/RHIResources.h"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <type_traits>

// =============================================================================
// TGpuPtr<T>: 类型安全的 64 位 GPU Buffer Device Address (BDA) 指针
// 严格满足 8 字节且 Trivially Copyable，可直接嵌入 Push Constants 与 GPU 结构缓冲
// =============================================================================
template<typename T>
class TGpuPtr
{
public:
    constexpr TGpuPtr() = default;

    constexpr explicit TGpuPtr(uint64_t InAddress)
        : Address(InAddress)
    {
    }

    explicit TGpuPtr(const FRHIBuffer* InBuffer)
    {
        check(InBuffer != nullptr);
        if (InBuffer != nullptr)
        {
            Address = InBuffer->GetDeviceAddress();
        }
        check(Address != 0);
    }

    constexpr TGpuPtr<T> OffsetElements(size_t InCount) const
    {
        return TGpuPtr<T>(Address + static_cast<uint64_t>(InCount) * static_cast<uint64_t>(sizeof(T)));
    }

    constexpr TGpuPtr<T> operator+(size_t InCount) const
    {
        return OffsetElements(InCount);
    }

    constexpr TGpuPtr<T> OffsetBytes(uint64_t InBytes) const
    {
        return TGpuPtr<T>(Address + InBytes);
    }

    constexpr uint64_t GetRawAddress() const
    {
        return Address;
    }

    constexpr bool IsValid() const
    {
        return Address != 0;
    }

    constexpr explicit operator bool() const
    {
        return IsValid();
    }

    static constexpr TGpuPtr<T> Null()
    {
        return TGpuPtr<T>(0ULL);
    }

    constexpr bool operator==(const TGpuPtr<T>& InOther) const = default;
    constexpr bool operator!=(const TGpuPtr<T>& InOther) const = default;

private:
    uint64_t Address = 0;
};

template<typename T>
using GpuPtr = TGpuPtr<T>;

static_assert(sizeof(TGpuPtr<uint32_t>) == 8, "TGpuPtr<T> 必须严格为 8 字节");
static_assert(std::is_trivially_copyable_v<TGpuPtr<uint32_t>>, "TGpuPtr<T> 必须是 Trivially Copyable");

// =============================================================================
// TGpuBuffer<T>: 支持 BDA 寻址的类型化 GPU 缓冲 RAII 封装
// =============================================================================
template<typename T>
class TGpuBuffer
{
public:
    TGpuBuffer() = default;

    TGpuBuffer(
        FRHIDevice& InDevice,
        size_t InCount,
        ERHIBufferUsage InUsage,
        ERHIMemoryUsage InMemoryUsage,
        const T* InInitialData = nullptr)
    {
        Create(InDevice, InCount, InUsage, InMemoryUsage, InInitialData);
    }

    TGpuBuffer(const TGpuBuffer&) = delete;
    TGpuBuffer& operator=(const TGpuBuffer&) = delete;

    TGpuBuffer(TGpuBuffer&&) noexcept = default;
    TGpuBuffer& operator=(TGpuBuffer&&) noexcept = default;

    ~TGpuBuffer() = default;

    // 分配底层 RHI Buffer 并强制开启 ShaderDeviceAddress 标志
    void Create(
        FRHIDevice& InDevice,
        size_t InCount,
        ERHIBufferUsage InUsage,
        ERHIMemoryUsage InMemoryUsage,
        const T* InInitialData = nullptr,
        bool bInConcurrentQueueAccess = false)
    {
        if (InCount == 0)
        {
            throw std::runtime_error("错误：TGpuBuffer 创建元素数量不能为 0！");
        }

        FRHIBufferDesc Desc{};
        Desc.Size = static_cast<uint64_t>(InCount) * static_cast<uint64_t>(sizeof(T));
        Desc.Usage = InUsage | ERHIBufferUsage::ShaderDeviceAddress;
        Desc.MemoryUsage = InMemoryUsage;
        Desc.bConcurrentQueueAccess = bInConcurrentQueueAccess;

        Buffer = InDevice.CreateBuffer(Desc, InInitialData);
        ElementCount = InCount;
    }

    void Reset()
    {
        Buffer.reset();
        ElementCount = 0;
    }

    // 向 CPUToGPU 缓冲写入数据并刷新显存可见性
    void Update(const T* InData, size_t InCount, size_t InElementOffset = 0)
    {
        check(Buffer != nullptr);
        check(InData != nullptr);
        check(InElementOffset + InCount <= ElementCount);
        check(Buffer->GetDesc().MemoryUsage == ERHIMemoryUsage::CPUToGPU);

        if (InCount == 0)
        {
            return;
        }

        void* MappedPtr = Buffer->Map();
        if (MappedPtr == nullptr)
        {
            throw std::runtime_error("错误：TGpuBuffer::Update 无法映射缓冲内存！");
        }

        const uint64_t ByteOffset = static_cast<uint64_t>(InElementOffset) * static_cast<uint64_t>(sizeof(T));
        const uint64_t ByteSize = static_cast<uint64_t>(InCount) * static_cast<uint64_t>(sizeof(T));
        std::memcpy(static_cast<uint8_t*>(MappedPtr) + ByteOffset, InData, static_cast<size_t>(ByteSize));
        Buffer->Flush(ByteOffset, ByteSize);
        Buffer->Unmap();
    }

    void Update(const T& InValue)
    {
        Update(&InValue, 1, 0);
    }

    TGpuPtr<T> GetGpuPtr() const
    {
        return Buffer ? TGpuPtr<T>(Buffer.get()) : TGpuPtr<T>::Null();
    }

    FRHIBuffer* GetBuffer() const
    {
        return Buffer.get();
    }

    size_t GetCount() const
    {
        return ElementCount;
    }

    uint64_t GetByteSize() const
    {
        return static_cast<uint64_t>(ElementCount) * static_cast<uint64_t>(sizeof(T));
    }

    bool IsValid() const
    {
        return Buffer != nullptr;
    }

private:
    std::unique_ptr<FRHIBuffer> Buffer;
    size_t ElementCount = 0;
};
