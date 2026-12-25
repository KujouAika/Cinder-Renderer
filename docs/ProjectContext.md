# Cinder Renderer — 项目上下文文档

> 本文档用于跨对话继承项目知识，减少重复探索的 token 消耗。
> 每次架构变更后请同步更新对应章节。
>
> **最后更新**: 2026-12-25 (Stage 7 / Phase V 终极优化完成)

---

## 1. 项目概览

基于 Vulkan 1.3+ 的现代化 **GPU-Driven 实时渲染器**，采用后端无关 RHI 抽象层设计，完整实现了 **BDA (Buffer Device Address)**、**双模式全局 Bindless 描述符 (`VK_EXT_descriptor_buffer` + `descriptorIndexing`)**、**Reverse-Z Two-Phase Hi-Z 遮挡剔除**、**Vulkan 1.3 Sync2 零停顿 GPU 时间戳分析器** 以及 **RenderDoc In-App API 集成**。

| 项 | 值 |
|---|---|
| 语言 | C++20 (Clang/LLVM-MinGW + MSVC 双编译器零警告) |
| 图形 API | Vulkan 1.3+ (Dynamic Rendering + Sync2 + BDA + Descriptor Buffer) |
| 构建系统 | CMake 3.25+ / Ninja / Visual Studio 2022 |
| 窗口与输入 | SDL2 |
| 内存管理 | VMA (Vulkan Memory Allocator, 启用 BDA 支持) |
| Shader 工具链 | HLSL (SM 6.6) → SPIR-V (DXC `-fspv-target-env=vulkan1.3`) + `spirv-val` 自动校验 |
| 命名风格 | Unreal Engine 风格 (详见 `docs/ProjectStyleGuide.md`) |

---

## 2. 目录结构

```
src/
├── main.cpp                          # 入口、完整 CLI 参数解析、MSVC Debug CRT 断言重定向
├── Core/                             # CinderCore (STATIC)
│   ├── CoreMinimal.h                 # 预编译头聚合 (STL + Core headers)
│   ├── Config.h                      # 全局常量 (MAX_FRAMES_IN_FLIGHT=2, 默认分辨率)
│   ├── Macro.h                       # check() / verify() / VK_CHECK()
│   ├── Utils.h                       # ReadSPV() 加载编译后的 SPIR-V
│   ├── ImageWriter.h                 # 轻量无外部依赖 PNG 截图写出器
│   └── RenderDocCapture.h/cpp        # FRenderDocCapture — 零头文件依赖 RenderDoc 1.x In-App API
├── RHI/                              # CinderRHI (INTERFACE) — 后端无关抽象层
│   ├── DynamicRHI.h                  # GDynamicRHI 全局路由 (预留)
│   ├── GpuPtr.h                      # TGpuPtr<T> / TGpuBuffer<T> — 类型安全 64 位 BDA 封装
│   ├── RHIDefinitions.h              # 枚举、管线/资源描述、Sync2 状态、FGpuTimingResult
│   ├── RHIResources.h                # 资源基类 (FRHIResource, FRHIBuffer, FRHITexture, FRHISampler, FRHIPipeline)
│   ├── RHIDevice.h                   # FRHIDevice — 设备/资源创建/Bindless/调试命名/GPU Profiler 接口
│   ├── RHICommandList.h              # FRHICommandList — 渲染/计算/间接绘制/Sync2 屏障/时间戳/调试标记
│   ├── RHISwapchain.h                # FRHISwapchain — 交换链抽象基类
│   └── Vulkan/                       # CinderVulkanRHI (STATIC) — Vulkan 1.3 后端实现
│       ├── VulkanCommon.h            # ZeroVulkanStruct、格式/阶段转换工具
│       ├── VulkanHandle.h            # TVulkanHandle<T> — Move-only RAII 句柄模板
│       ├── VulkanDevice.h/cpp        # FVulkanDevice — 实例/物理设备评分/逻辑设备/VMA/帧同步/资源命名
│       ├── VulkanBindlessManager.h/cpp # FVulkanBindlessManager — 双模式全局 4-Set Bindless 管理器
│       ├── VulkanProfiler.h/cpp      # FVulkanProfiler — Sync2 vkCmdWriteTimestamp2 零停顿 GPU 分析器
│       ├── VulkanCommandBuffer.h/cpp # FVulkanCommandBuffer — Dynamic Rendering + Sync2 精确屏障录制
│       ├── VulkanSwapchain.h/cpp     # FVulkanSwapchain — Mailbox/SRGB 交换链与安全 Resize
│       ├── VulkanQueue.h/cpp         # FVulkanQueue — 互斥锁保护 VkSubmitInfo2 提交
│       ├── VulkanBuffer.h            # FVulkanBuffer — VMA Buffer + BDA + 持久映射
│       ├── VulkanTexture.h           # FVulkanTexture / FVulkanTextureView (支持单 Mip 视图)
│       ├── VulkanSampler.h           # FVulkanSampler (支持 Anisotropy & MIN/MAX Reduction)
│       └── VulkanPipeline.h          # FVulkanPipeline — Graphics & Compute 管线封装
├── Scene/                            # CinderScene (STATIC) — GPU-Driven 场景与 Hi-Z 子系统
│   ├── Camera.h/cpp                  # FCamera — 右手 Reverse-Z (Near=1, Far=0) 相机与视锥平面提取
│   ├── Mesh.h/cpp                    # FVertex / FMeshData / FMeshGenerator (程序化 3D 基础网格)
│   ├── GeometryPool.h/cpp            # FGeometryPool — 统一 MegaVertexBuffer (BDA) + MegaIndexBuffer
│   ├── TextureGenerator.h/cpp        # FTextureGenerator — 5 套 512x512 程序化 PBR 纹理 (Albedo/Normal/ORM)
│   ├── Material.h/cpp                # FMaterialManager / FGpuMaterialData — Texture-ID Bindless 材质系统
│   ├── GpuScene.h/cpp                # FGpuScene — 实例/网格缓冲、Two-Phase 间接命令/可见性/统计缓冲
│   ├── HiZPyramid.h/cpp              # FHiZPyramid — 保守奇数尺寸安全 Reverse-Z R32F Hi-Z 金字塔
│   └── SceneBuilder.h/cpp            # FSceneBuilder — 10k-50k+ 高密度城市与巨型遮挡墙生成器
├── Application/                      # VulkanRenderer (EXECUTABLE)
│   ├── Application.h/cpp             # FApplication — 主循环、Two-Phase 渲染管线调度、统计与验证
│   └── Window.h/cpp                  # FWindow — SDL2 窗口、键鼠输入与动态 Resize 控制
└── ThirdParty/
    └── VMA/vk_mem_alloc.h

shaders/                              # HLSL SM 6.6 着色器 (编译输出至 ${CMAKE_BINARY_DIR}/Shaders/)
├── Triangle.hlsl                     # Phase I/II 基线三角形着色器
├── BdaMesh.hlsl                      # Stage 1 BDA 顶点拉取验证着色器
├── BindlessPbr.hlsl                  # GPU-Driven Bindless PBR (Cook-Torrance + 法线贴图 + Phase 调试着色)
├── FrustumCull.hlsl                  # 单阶段视锥剔除参考着色器
├── HiZBuild.hlsl                     # 融合多级乒乓 LDS (CSMainFused) + 奇数安全 3x3 保守 MIN (CSMain)
├── MeshBatchHelpers.hlsl             # Stage 7 合批辅助核 (CSPrepareFrame / CSCompactPhase1 / CSCompactPhase2)
├── TwoPhaseCull.hlsl                 # Two-Phase Hi-Z 剔除 + Wave 标量化 Mesh-Batched 合批 (CSMainPhase1 / CSMainPhase2)
└── HiZDebug.hlsl                     # Reverse-Z Hi-Z 全屏高对比度感知深度热力图调试着色器
```

---

## 3. 模块依赖关系

```
CinderCore (STATIC: RenderDocCapture, Core headers)
  ↑
CinderRHI (INTERFACE: RHI interfaces, GpuPtr)
  ├── CinderVulkanRHI (STATIC: Vulkan 1.3 backend + VMA + Profiler + Bindless)
  └── CinderScene     (STATIC: Camera, GeometryPool, Material, GpuScene, HiZPyramid, SceneBuilder)
        ↑
VulkanRenderer (EXECUTABLE: main.cpp, Application, Window, SDL2, CompileShaders)
```

---

## 4. 双模式 Bindless 与 BDA 统一布局

`FVulkanBindlessManager` 同时实现两种硬件后端，且对全部 HLSL 着色器暴露 **100% 相同的 4-Set 绑定契约**：

- **Mode A (默认优先)**: `VK_EXT_descriptor_buffer` (`--descriptor-mode=buffer`)
  - `SamplerDescriptorBuffer` (Buffer 0): 存放 Set 0 (64 个采样器描述符)
  - `ResourceDescriptorBuffer` (Buffer 1): 按 `descriptorBufferOffsetAlignment` 紧凑排布 Set 1 / Set 2 / Set 3
  - 通过 `vkCmdBindDescriptorBuffersEXT` + `vkCmdSetDescriptorBufferOffsetsEXT` 零 CPU 堆分配绑定
- **Mode B (自动回退)**: Vulkan 1.2 `descriptorIndexing` (`--descriptor-mode=set`)
  - 启用 `UPDATE_AFTER_BIND` + `PARTIALLY_BOUND` 的 4 个持久化 `VkDescriptorSet`

| Set | Binding | HLSL 声明 | 容量 | 用途 |
|---:|---:|---|---:|---|
| 0 | 0 | `SamplerState gSamplers[]` | 64 | 各向异性采样器、Hi-Z MIN 归约采样器、点采样器 |
| 1 | 0 | `Texture2D<float4> gTextures[]` | 4,096 | PBR 纹理 (Albedo/Normal/ORM)、Depth、Hi-Z 全链与单级 Mip |
| 2 | 0 | `RWTexture2D<float> gStorageImages[]` | 128 | Hi-Z 每级 Mip 写入目标 (`r32f`) |
| 3 | 0 | `RWByteAddressBuffer gStorageBuffers[]` | 128 | 每帧 `CullStatsBuffer` 与 `Phase1/2MeshCmdBuffer` 硬件原子计数 |
| Push | — | `[[vk::push_constant]]` | 128 B | BDA 64-bit GPU 指针 (`TGpuPtr<T>`) + Bindless ID + 控制标志 |

> Resize 安全性：`FHiZPyramid::Resize()` 原地调用 `UpdateBindlessTexture` / `UpdateBindlessStorageTexture` 覆写既有槽位，确保任意次数窗口 Resize 零描述符槽位泄漏。

---

## 5. Two-Phase Mesh-Batched Hi-Z GPU-Driven 每帧渲染管线

每帧（`FrameSlot = CurrentCpuFrame % MAX_FRAMES_IN_FLIGHT`）完全在 GPU 上完成按网格合批剔除、多实例压缩、融合多级 LDS Hi-Z 与条件间接 Post-HiZ 跳过，全程使用精确 **Vulkan 1.3 Sync2 屏障**（绝不使用 `ALL_COMMANDS_BIT`）：

```
BeginFrame()
 ├─ Timeline Semaphore Wait (Frame - MAX_FRAMES_IN_FLIGHT + 1)
 ├─ vkAcquireNextImageKHR (ImageAvailableSemaphores[Slot])
 ├─ FVulkanProfiler::BeginFrameQuery()  // 无停顿回读上一周期同槽位时间戳 + vkCmdResetQueryPool
 └─ ImageBarrier: Swapchain UNDEFINED → COLOR_ATTACHMENT_OPTIMAL

[FrameTotal Start]
 ├─ 1. [Phase1Cull]
 │    ├─ Dispatch(PrepareFrame): 重置 48B CullStatsBuf + 按 MeshInfo.BaseInstanceSlot 初始化 Phase1/2MeshCmdBuf
 │    ├─ Dispatch(TwoPhaseCullPhase1): 视锥 + 上一帧 Hi-Z 重投影 + Wave 标量化按 MeshId 原子合批写入 VisibleIdBuf
 │    ├─ Dispatch(CompactPhase1): 剔除空网格，输出紧凑 Phase1CompactCmdBuf (<= MeshCount) 与 Phase1DrawCallCount
 │    └─ BufferBarriers: Phase1CompactCmd → IndirectArg, Phase1Visible → ShaderRead, VisState → ComputeRead
 │
 ├─ 2. [Phase1Draw]
 │    ├─ ImageBarrier: DepthTexture → DepthStencilWrite
 │    ├─ Dynamic Rendering (Clear Color + Clear Depth=0.0 Reverse-Z)
 │    └─ vkCmdDrawIndexedIndirectCount(Phase1CompactCmdBuf, CullStatsBuf @ 0, maxDrawCount=MeshCount)
 │
 ├─ 3. [MidFrameHiZ] (若开启 Two-Phase Occlusion)
 │    ├─ ImageBarrier: DepthTexture → ComputeShaderResource
 │    └─ HiZPyramid.Build(): EvenMipSteps>0 时 1 次乒乓 LDS 融合 Pass 写出 Mip 0..EvenMipSteps + 剩余粗粒度 3x3 MIN
 │
 ├─ 4. [Phase2Cull]
 │    ├─ BufferBarrier: CullStatsBuf (IndirectArg → UAV)
 │    ├─ Dispatch(TwoPhaseCullPhase2): 仅对 Phase 1 暂拒实例用当前帧 Hi-Z 复测 + Wave 按 MeshId 合批
 │    ├─ Dispatch(CompactPhase2): 压缩 Phase2CompactCmdBuf + 线程 0 根据 Phase2DrawnInstances 生成 PostHiZDispatchBuf (==0 时全写 0,0,0)
 │    └─ BufferBarriers: Phase2CompactCmd/PostHiZDispatch → IndirectArg, Phase2Visible → ShaderRead, CullStats → IndirectAndTransferSrc
 │
 ├─ 5. [Phase2Draw]
 │    ├─ ImageBarriers: DepthTexture → DepthStencilWrite, Swapchain Color → Color
 │    ├─ Dynamic Rendering (LoadOp::Load 保留 Phase 1 颜色与深度)
 │    └─ vkCmdDrawIndexedIndirectCount(Phase2CompactCmdBuf, CullStatsBuf @ 4, maxDrawCount=MeshCount)
 │
 ├─ 6. [PostFrameHiZ]
 │    ├─ ImageBarrier: DepthTexture → ComputeShaderResource
 │    └─ HiZPyramid.BuildIndirect(PostHiZDispatchBuf): Phase2Drawn==0 时 GPU 启动 0 工作组并保留 MidFrameHiZ；有补绘时自动更新
 │
 ├─ 7. 可选 HiZDebugVisualizationPass (--viz hiz / 3 键，支持 --hiz-mip N 与 [ / ] 键)
 └─ 8. CopyBuffer(CullStatsBuf → CullStatsReadbackBuf)
[FrameTotal End]

EndFrame()
 ├─ 可选截屏拷贝 (ColorAttachment → TransferSrc → ReadbackBuffer → Present) 或 ColorAttachment → Present
 ├─ Queue Submit2: Wait(ImageAvailable) | Signal(GraphicsTimeline @ BOTTOM_OF_PIPE, PresentSemaphore)
 └─ Queue Present
```

### Stage 7 关键数据结构与优化细节
- **`FGpuMeshInfo` (48 B)**: 新增 `BaseInstanceSlot`（各网格实例数独占前缀和）与 `MaxInstanceCount`，零额外显存将 `VisibleInstanceIdBuffer` 划分为按 `MeshId` 隔离的连续区间，与 `BindlessPbr.hlsl` 的 `SV_InstanceID (= FirstInstance + InstanceIdx)` 零改动兼容。
- **`FGpuCullStats` (48 B)**: Byte 0=`Phase1DrawCallCount` (`<= MeshCount`), Byte 4=`Phase2DrawCallCount`, Byte 8=`TotalInstances`, Byte 12=`FrustumPassed`, Byte 16=`Phase1DrawnInstances`, Byte 20=`Phase2DrawnInstances`, Byte 24=`Phase1Occluded`, Byte 28=`FinalOccluded`。
- **`FHiZPyramid` 融合多级 LDS**: `Resize()` 动态计算 `EvenMipSteps`（最大 `K <= 4` 满足 `W, H` 均能被 `2^K` 整除且 `K < MipCount`）：`1280×720 → 4`（1 次调度写出 Mip 0..4 = 99.92% 像素），`960×540 → 2`（写出 Mip 0..2），`801×601 → 0`（自动无缝回退奇数 3×3 保守路径）。使用 `sDepthA[16][16]` / `sDepthB[8][8]` 乒乓共享内存彻底杜绝 WAR 竞争。
- **`DispatchIndirect` 零停顿 Post-HiZ 跳过**: RHI 新增 `FRHICommandList::DispatchIndirect()` (`vkCmdDispatchIndirect`)，`PostFrameHiZ` 使用 `CurrentState → UnorderedAccess`（非 `Undefined`）确保 `{0, 0, 0}` 调度时完整保留 `MidFrameHiZ` 内容，静态帧 `PostFrameHiZ` 耗时降至 `0.006 ms`，支持 `--disable-post-hiz-skip` 关闭跳过。

---

## 6. 调试、性能分析与工具集成

- **GPU 时间戳分析器 (`FVulkanProfiler`)**:
  - `VkQueryPool(VK_QUERY_TYPE_TIMESTAMP)`, 容量 `MAX_FRAMES_IN_FLIGHT * 32` (每帧最多 16 个嵌套/顺序作用域)。
  - 严格使用 Vulkan 1.3 `vkCmdWriteTimestamp2` + `timestampPeriod` + `timestampValidBits` 位宽掩码换算为毫秒。
  - 帧首在 Timeline 等待后零停顿解析，退出时在 `WaitUntilIdle()` 后收尾解析剩余帧槽，输出 `[GpuProfile]` 稳态均值。
- **对象调试命名 (`SetResourceName`)**:
  - 当检测到 `VK_EXT_debug_utils` 可用时（Validation Layer、RenderDoc 或 Nsight 注入，含 Release 构建）自动启用扩展。
  - 为 `DepthTexture`、`HiZTexture` (含逐级 Mip 视图)、`MegaVertexBuffer`、`MegaIndexBuffer`、`MaterialBuffer`、`InstanceBuffer`、`MeshInfoBuffer`、`Phase1/Phase2 Indirect & VisibleId`、`VisibilityState`、`CullStats`、`FrameData`、`SamplerDescriptorBuffer`、`ResourceDescriptorBuffer` 及全部管线标注可读名称。
- **RenderDoc In-App API (`FRenderDocCapture`)**:
  - 零外部头文件依赖，运行时动态绑定 `renderdoc.dll` 的 `RENDERDOC_GetAPI(1.1.2+)`。
  - 支持 `--renderdoc-capture` 自动捕获最终帧及交互式 `F12` 触发；已在 RenderDoc v1.42 下验证 `DescriptorBuffer` 与 `DescriptorSet` 双模式均可成功生成完整 `.rdc` 文件。

---

## 7. 构建与常用验证命令

```powershell
# 1. 配置并构建 Debug 与 Release (Clang + Ninja)
cmake -B build-clang -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER=clang++
cmake --build build-clang -j
cmake -B build-clang-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++
cmake --build build-clang-release -j

# 2. 动态 Resize + Sync Validation 压力测试 (DescriptorBuffer & DescriptorSet)
.\build-clang\VulkanRenderer.exe --width 1280 --height 720 --frames 6 --instances 10000 --validation-sync --descriptor-mode=buffer --camera overview --test-resize --screenshot build-clang\stage6_resize_buffer.png
.\build-clang\VulkanRenderer.exe --width 1280 --height 720 --frames 6 --instances 10000 --validation-sync --descriptor-mode=set --camera overview --test-resize

# 3. Hi-Z 深度金字塔多级 Mip 调试可视化
.\build-clang\VulkanRenderer.exe --width 1280 --height 720 --frames 5 --instances 10000 --validation-sync --descriptor-mode=buffer --camera overview --viz hiz --hiz-mip 0 --screenshot build-clang\stage6_hiz_overview_mip0.png
.\build-clang\VulkanRenderer.exe --width 1280 --height 720 --frames 5 --instances 10000 --validation-sync --descriptor-mode=buffer --camera overview --viz hiz --hiz-mip 3 --screenshot build-clang\stage6_hiz_overview_mip3.png

# 4. 反遮挡零延迟补绘 + CPU/GPU 视锥一致性校验
.\build-clang\VulkanRenderer.exe --width 1280 --height 720 --frames 6 --instances 10000 --validation-sync --descriptor-mode=buffer --test-disocclusion --verify-frustum

# 5. RenderDoc CLI 自动截帧
& "C:\Program Files\RenderDoc\renderdoccmd.exe" capture -w -c build-clang\capture .\build-clang\VulkanRenderer.exe --width 1280 --height 720 --frames 5 --instances 10000 --descriptor-mode=buffer --camera overview --renderdoc-capture

# 6. Release 高密度实机 GPU 基准测试 (50,000 / 100,000 实例)
.\build-clang-release\VulkanRenderer.exe --width 1280 --height 720 --frames 60 --instances 50000 --descriptor-mode=buffer --camera street
.\build-clang-release\VulkanRenderer.exe --width 1280 --height 720 --frames 60 --instances 100000 --descriptor-mode=buffer --camera occluder
.\build-clang-release\VulkanRenderer.exe --width 1280 --height 720 --frames 60 --instances 100000 --descriptor-mode=buffer --camera occluder --disable-occlusion-cull
```

---

## 8. 路线图状态与后续优化方向

| 阶段 | 状态 | 内容 |
|---|---|---|
| Phase I | ✅ 完成 | Vulkan 上下文、Swapchain、Hello Triangle、基础 RHI |
| Phase II | ✅ 完成 | Dynamic Rendering、Sync2、Timeline Semaphore、Imageless 查询 |
| Phase III | ✅ 完成 | BDA (`TGpuPtr<T>`)、Bindless 纹理、Texture-ID PBR 材质、`VK_EXT_descriptor_buffer` |
| Phase V | ✅ 完成 | GPU-Driven Mesh-Batched 合批 (≤5 DrawCalls)、Two-Phase 融合 LDS Hi-Z、DispatchIndirect Post-HiZ 跳过、100k 实例实机基准、GPU Profiler、RenderDoc API |
| Phase X | 🔜 计划 | ImGui 实时调试面板、Mesh Shaders、VisBuffer、LOD 流式加载 |

---

## 附录: 快速定位指南

| 想找什么 | 去哪里 |
|---|---|
| Vulkan 初始化、对象命名、帧同步 | `src/RHI/Vulkan/VulkanDevice.cpp` |
| 双模式 Bindless / Descriptor Buffer | `src/RHI/Vulkan/VulkanBindlessManager.cpp` |
| Sync2 GPU 时间戳分析器 | `src/RHI/Vulkan/VulkanProfiler.cpp` |
| RenderDoc In-App API | `src/Core/RenderDocCapture.cpp` |
| Two-Phase 帧循环与 GPU 统计输出 | `src/Application/Application.cpp` |
| Hi-Z 金字塔构建与原地 Resize | `src/Scene/HiZPyramid.cpp`, `shaders/HiZBuild.hlsl` |
| Two-Phase 剔除 Compute Shader | `shaders/TwoPhaseCull.hlsl`, `src/Scene/GpuScene.cpp` |
| Hi-Z 深度可视化调试 Shader | `shaders/HiZDebug.hlsl` |
| 命令行参数解析 | `src/main.cpp` |
| 编码规范 | `docs/ProjectStyleGuide.md` |
