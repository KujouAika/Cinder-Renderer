#include "Scene/Material.h"
#include <iostream>
#include <stdexcept>

uint32_t FMaterialManager::AddMaterial(const FGpuMaterialData& InMaterial)
{
    const uint32_t MaterialId = static_cast<uint32_t>(Materials.size());
    Materials.push_back(InMaterial);
    return MaterialId;
}

void FMaterialManager::BuildGpuBuffer(FRHIDevice& InDevice)
{
    if (Materials.empty())
    {
        throw std::runtime_error("错误：FMaterialManager 为空，无法构建 GPU 材质缓冲！");
    }

    MaterialBuffer.Create(
        InDevice,
        Materials.size(),
        ERHIBufferUsage::StorageBuffer | ERHIBufferUsage::ShaderDeviceAddress | ERHIBufferUsage::TransferDst,
        ERHIMemoryUsage::GPUOnly,
        Materials.data());
    InDevice.SetResourceName(MaterialBuffer.GetBuffer(), "MaterialBuffer");

    std::cout << "Bindless 材质缓冲上传完成: 材质数=" << Materials.size()
              << ", MaterialBDA=0x" << std::hex << MaterialBuffer.GetGpuPtr().GetRawAddress() << std::dec
              << std::endl;
}

void FMaterialManager::ReleaseGpuBuffer()
{
    MaterialBuffer.Reset();
    Materials.clear();
}

TGpuPtr<FGpuMaterialData> FMaterialManager::GetMaterialBufferPtr() const
{
    return MaterialBuffer.GetGpuPtr();
}

const FGpuMaterialData& FMaterialManager::GetMaterial(uint32_t InMaterialId) const
{
    if (InMaterialId >= Materials.size())
    {
        throw std::out_of_range("错误：请求的 MaterialId 超出范围！");
    }
    return Materials[InMaterialId];
}
