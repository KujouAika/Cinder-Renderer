# Vulkan Renderer 项目风格指南

本文档记录了 Vulkan Renderer 项目的编码风格和约定，用于保持代码库的一致性。

## 1. 命名约定

### 1.1 类型命名（Types）
- **类（Classes）**: 使用 `F` 前缀 + PascalCase
  ```cpp
  class FVulkanDevice;
  class FRHICommandList;
  class FWindow;
  ```

- **接口（Interfaces）**: 使用 `I` 前缀 + PascalCase（未来可能使用）
  ```cpp
  class IVulkanDynamicRHI;
  ```

- **结构体（Structs）**: 使用 `F` 前缀 + PascalCase
  ```cpp
  struct FQueueFamilyIndices;
  struct FRHIRenderingInfo;
  ```

- **枚举（Enums）**: 使用 `E` 前缀 + PascalCase
  ```cpp
  enum class ERHILoadOp : uint8_t;
  enum class EVulkanQueueType : uint8_t;
  ```

- **模板类（Template Classes）**: 使用 `T` 前缀 + PascalCase
  ```cpp
  template<typename T>
  class TVulkanHandle;
  ```

### 1.2 变量命名
- **成员变量（Member Variables）**: PascalCase（不使用 `m_` 前缀）
  ```cpp
  VkDevice LogicalDevice;
  VkInstance Instance;
  uint32_t CurrentImageIndex;
  ```

- **局部变量（Local Variables）**: PascalCase
  ```cpp
  VkCommandBuffer CmdBuffer;
  uint32_t ImageCount;
  ```

- **函数参数（Function Parameters）**: 使用 `In` 前缀表示输入，`Out` 前缀表示输出
  ```cpp
  void Create(VkInstance& InInstance, const uint32_t& InWidth, const uint32_t& InHeight);
  void GetSize(int& OutWidth, int& OutHeight) const;
  ```

- **布尔变量（Boolean Variables）**: 使用 `b` 前缀 + PascalCase
  ```cpp
  bool bIsRunning;
  bool bFramebufferResized;
  VkBool32 bPresentSupport;
  ```

### 1.3 函数命名
- **函数（Functions）**: PascalCase
  ```cpp
  void Init();
  void BeginFrame();
  FRHICommandList* GetCommandList();
  ```

- **Getter/Setter**: 使用 `Get`/`Set` 前缀
  ```cpp
  VkDevice GetLogicalDevice() const;
  void SetHandle(VkCommandBuffer InCmdBuffer);
  ```

### 1.4 常量命名
- **全局常量**: 使用 `G` 前缀 + PascalCase
  ```cpp
  extern FDynamicRHI* GDynamicRHI;
  ```

- **编译时常量**: 全大写 + 下划线分隔
  ```cpp
  constexpr uint32_t VK_API_VERSION = VK_API_VERSION_1_3;
  constexpr uint32_t MAX_FRAMES_IN_FLIGHT = 2;
  ```

## 2. 文件组织

### 2.1 目录结构
```
src/
├── Core/               # 核心工具和宏
│   ├── CoreMinimal.h   # 预编译头聚合
│   ├── Config.h        # 配置定义
│   ├── Macro.h         # 宏定义
│   └── Utils.h         # 工具函数
├── RHI/                # 渲染硬件接口抽象层
│   ├── RHIDevice.h
│   ├── RHICommandList.h
│   ├── RHIDefinitions.h
│   └── Vulkan/         # Vulkan 实现
│       ├── VulkanDevice.h
│       ├── VulkanDevice.cpp
│       └── ...
├── Application/        # 应用层
│   ├── Application.h
│   ├── Application.cpp
│   ├── Window.h
│   └── Window.cpp
└── ThirdParty/         # 第三方库
    └── VMA/
```

### 2.2 Include 路径规范
- **所有 include 必须使用相对于 `src/` 的完整路径**
  ```cpp
  // ✅ 正确
  #include "Core/CoreMinimal.h"
  #include "RHI/RHIDevice.h"
  #include "RHI/Vulkan/VulkanDevice.h"
  #include "Application/Window.h"

  // ❌ 错误 - 不要使用相对路径
  #include "Window.h"
  #include "VulkanDevice.h"
  #include "../Core/CoreMinimal.h"
  ```

- **Include 顺序**
  1. 对应的头文件（.cpp 文件中）
  2. 项目内部头文件（按字母顺序）
  3. 第三方库头文件
  4. 标准库头文件

  ```cpp
  // VulkanDevice.cpp
  #define VMA_IMPLEMENTATION
  #include "ThirdParty/VMA/vk_mem_alloc.h"
  #include "RHI/Vulkan/VulkanSwapchain.h"
  #include "RHI/Vulkan/VulkanDevice.h"
  #include "RHI/Vulkan/VulkanQueue.h"
  #include "Application/Window.h"
  ```

### 2.3 头文件保护
- 使用 `#pragma once`（不使用传统的 include guards）
  ```cpp
  #pragma once

  class FMyClass {
      // ...
  };
  ```

## 3. 代码风格

### 3.1 大括号风格
- **类和函数**: 大括号另起一行
  ```cpp
  class FVulkanDevice
  {
  public:
      void Init()
      {
          // ...
      }
  };
  ```

- **控制流语句**: 大括号另起一行
  ```cpp
  if (condition)
  {
      // ...
  }
  else
  {
      // ...
  }

  for (int i = 0; i < count; i++)
  {
      // ...
  }
  ```

### 3.2 缩进和空格
- 使用 **4 个空格** 缩进（不使用 Tab）
- 运算符两侧加空格
  ```cpp
  int result = a + b;
  if (x == y)
  ```

### 3.3 指针和引用
- `*` 和 `&` 靠近类型名
  ```cpp
  FRHIDevice* Device;
  const FWindow& WindowRef;
  ```

### 3.4 const 使用
- 成员函数尽可能标记为 `const`
  ```cpp
  VkDevice GetLogicalDevice() const { return LogicalDevice; }
  ```

- 参数传递优先使用 `const&`
  ```cpp
  void Resize(const uint32_t& Width, const uint32_t& Height);
  ```

## 4. 注释风格

### 4.1 中文注释
- **运行时日志和新代码注释使用简体中文**
  ```cpp
  // 错误检查：确保格式列表不为空
  if (AvailableFormats.empty())
  {
      throw std::runtime_error("错误：未找到任何支持的表面格式 (Surface Format)！");
  }

  // 优先寻找：B8G8R8A8_SRGB + SRGB_NONLINEAR
  // SRGB 格式能让 GPU 自动进行线性空间到 SRGB 的 Gamma 校正，这是 PBR 渲染的基础。
  ```

### 4.2 注释位置
- 单行注释在代码上方或行尾
  ```cpp
  // 初始化 SDL
  if (SDL_Init(SDL_INIT_VIDEO) != 0)
  {
      throw std::runtime_error("Failed to initialize SDL");
  }

  uint32_t ImageCount = 3; // 三重缓冲
  ```

### 4.3 函数注释
- 复杂函数添加简要说明
  ```cpp
  // 查找支持图形和呈现的队列族
  static FQueueFamilyIndices FindQueueFamilies(VkPhysicalDevice Device, VkSurfaceKHR Surface);
  ```

## 5. CMake 风格

### 5.1 变量命名
- 使用 UPPER_CASE 命名变量
  ```cmake
  set(SHADER_OUTPUT_DIR "${CMAKE_BINARY_DIR}/Shaders")
  set(VULKAN_SDK_PATH "$ENV{VULKAN_SDK}")
  ```

### 5.2 目标配置
- 使用 INTERFACE 库管理纯头文件模块
  ```cmake
  add_library(CinderCore INTERFACE
      src/Core/Utils.h
      src/Core/CoreMinimal.h
  )
  target_include_directories(CinderCore INTERFACE src)
  ```

- 使用 STATIC 库管理实现代码
  ```cmake
  add_library(CinderVulkanRHI STATIC
      src/RHI/Vulkan/VulkanDevice.cpp
      src/RHI/Vulkan/VulkanDevice.h
  )
  ```

### 5.3 Include 目录配置
- 只添加 `src` 到 include 路径，避免冗余子目录
  ```cmake
  # ✅ 正确
  target_include_directories(${PROJECT_NAME} PRIVATE src)

  # ❌ 错误 - 不要添加子目录
  target_include_directories(${PROJECT_NAME} PRIVATE
      src
      src/Core
      src/RHI
      src/Application
  )
  ```

## 6. 错误处理

### 6.1 异常使用
- 使用 `std::runtime_error` 抛出错误
- 错误信息使用中文
  ```cpp
  if (AvailableFormats.empty())
  {
      throw std::runtime_error("错误：未找到任何支持的表面格式 (Surface Format)！");
  }
  ```

### 6.2 断言使用
- 使用 `check()` 宏进行运行时断言
  ```cpp
  check(Surface != VK_NULL_HANDLE);
  check(AppWindow);
  ```

### 6.3 Windows 调试配置（关键）
- **必须在 `main()` 函数开头重定向 CRT 调试输出到 stderr**
- 这样可以在控制台看到断言失败信息，而不是弹出 GUI 窗口
  ```cpp
  #if defined(_WIN32) && defined(_DEBUG)
  #include <crtdbg.h>
  #endif

  int main(int argc, char* argv[])
  {
  #if defined(_WIN32) && defined(_DEBUG)
      // 核心修正：将断言（Assertion）重定向到标准错误流（stderr），而不是弹出窗口
      // Core Fix: Redirect assertions to stderr instead of opening a popup window
      _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);
      _CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
      _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
      _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
      _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
      _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
  #endif
      // ... 应用程序代码
  }
  ```

## 7. 现代 C++ 特性

### 7.1 智能指针
- 优先使用 `std::unique_ptr` 管理资源
  ```cpp
  std::unique_ptr<FVulkanQueue> GraphicsQueue;
  std::unique_ptr<FVulkanSwapchain> Swapchain;
  ```

### 7.2 类型推导
- 使用 `auto` 简化复杂类型
  ```cpp
  auto StartTime = std::chrono::high_resolution_clock::now();
  auto* VulkanDevice = static_cast<FVulkanDevice*>(RHIDevice.get());
  ```

### 7.3 范围 for 循环
- 优先使用范围 for
  ```cpp
  for (const auto& AvailableFormat : AvailableFormats)
  {
      // ...
  }
  ```

### 7.4 std::optional
- 使用 `std::optional` 表示可选值
  ```cpp
  struct FQueueFamilyIndices
  {
      std::optional<uint32_t> GraphicsFamily;
      std::optional<uint32_t> PresentFamily;
  };
  ```

## 8. Vulkan 特定约定

### 8.1 句柄管理
- 使用 RAII 包装器 `TVulkanHandle` 管理 Vulkan 对象
  ```cpp
  template<typename T>
  class TVulkanHandle
  {
      // 自动管理生命周期
  };
  ```

### 8.2 结构体初始化
- 使用 `ZeroVulkanStruct` 宏初始化 Vulkan 结构体
  ```cpp
  VkCommandBufferBeginInfo BeginInfo{};
  ZeroVulkanStruct(BeginInfo, VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
  ```

### 8.3 API 版本
- 使用 Vulkan 1.3 特性
  ```cpp
  constexpr uint32_t VK_API_VERSION = VK_API_VERSION_1_3;
  ```

## 9. 日志输出

### 9.1 控制台输出
- 使用 `std::cout` 输出信息
- 使用 `std::cerr` 输出错误
- 日志信息使用中文
  ```cpp
  std::cout << "交换链创建成功！" << std::endl;
  std::cout << "  - 格式: " << ImageFormat << std::endl;
  std::cerr << "错误：未找到任何队列族 (Queue Family)！" << std::endl;
  ```

## 10. 总结

本项目遵循 Unreal Engine 风格的命名约定，结合现代 C++ 最佳实践：
- 类型使用前缀（F/E/T/I）+ PascalCase
- 变量使用 PascalCase（布尔值使用 b 前缀）
- 函数使用 PascalCase
- Include 路径相对于 `src/` 目录
- 大括号另起一行
- 使用中文注释和日志
- 优先使用智能指针和 RAII
- 使用 Vulkan 1.3 现代特性

---

**最后更新**: 2026-02-15
**维护者**: Vulkan Renderer 开发团队
