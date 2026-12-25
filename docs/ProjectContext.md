# Cinder Renderer — 项目上下文文档

> 本文档用于跨对话继承项目知识，减少重复探索的 token 消耗。
> 每次架构变更后请同步更新对应章节。
>
> **最后更新**: 2026-12-25 (Stages 1–19 全部完成: Phase I / II / III / IV / V + Phase X 核心与前沿光追特性均已落地并通过 RTX 4070 Ti SUPER `--validation-sync` 全量验证)

---

## 1. 项目概览

基于 Vulkan 1.3+ 的现代化 **GPU-Driven 实时渲染器**，采用后端无关 RHI 抽象层设计，完整实现了 **BDA (Buffer Device Address)**、**双模式全局 Bindless 描述符 (`VK_EXT_descriptor_buffer` + `descriptorIndexing`)**、**Reverse-Z Two-Phase Hi-Z 遮挡剔除**、**GPU-Driven 屏幕空间误差度量 4-Level Multi-LOD**、**硬件 `VK_EXT_mesh_shader` Task+Mesh 管线 (64v/124t Meshlets)**、**64-Bit Visibility Buffer (`R32G32_UINT`) + 解析重心 `SampleGrad` 延迟材质重建**、**GPU-Driven 3-Cascade `2048²` CSM 软阴影 (含亚纹素投射体剔除与阴影级联 LOD 偏移)**、**内置 Dear ImGui (`v1.91.9b`) Vulkan 1.3 Dynamic Rendering 实时分析面板**、**Vulkan 1.3 Sync2 零停顿 GPU 时间戳分析器** 以及 **RenderDoc In-App API 集成**。

| 项 | 值 |
|---|---|
| 语言 | C++20 (Clang/LLVM-MinGW + MSVC 双编译器零警告) |
| 图形 API | Vulkan 1.3+ (Dynamic Rendering + Sync2 + BDA + Descriptor Buffer + Mesh Shader) |
| 构建系统 | CMake 3.25+ / Ninja / Visual Studio 2022 |
| 窗口与输入 | SDL2 (定帧/无头模式默认 `SDL_WINDOW_HIDDEN` 零焦点抢占) |
| 内存管理 | VMA (Vulkan Memory Allocator, 启用 BDA 支持) |
| 调试 UI | 离线内置 Dear ImGui `v1.91.9b` (`CinderImGui` STATIC 库, Dynamic Rendering) |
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
├── Scene/                            # CinderScene (STATIC) — GPU-Driven 场景、Meshlet、CSM 与 Hi-Z 子系统
│   ├── Camera.h/cpp                  # FCamera — 右手 Reverse-Z (Near=1, Far=0) 相机与视锥平面提取
│   ├── Mesh.h/cpp                    # FVertex / FMeshData / FMeshGenerator (程序化 3D 网格含 --high-poly)
│   ├── MeshletBuilder.h/cpp          # FMeshletBuilder — 64v/124t 空间连贯 Meshlet 聚类与背面圆锥生成
│   ├── GeometryPool.h/cpp            # FGeometryPool — MegaVertex/MegaIndex + Meshlet/Vert/Tri 缓冲池
│   ├── TextureGenerator.h/cpp        # FTextureGenerator — 5 套 512x512 程序化 PBR 纹理 (Albedo/Normal/ORM)
│   ├── Material.h/cpp                # FMaterialManager / FGpuMaterialData — Texture-ID Bindless 材质系统
│   ├── GpuScene.h/cpp                # FGpuScene — 实例/网格/Indirect 合批/TaskWork/统计缓冲管理
│   ├── HiZPyramid.h/cpp              # FHiZPyramid — 保守奇数尺寸安全 Reverse-Z R32F Hi-Z 金字塔
│   ├── CascadedShadowMap.h/cpp       # FCascadedShadowMap — GPU-Driven 3-Cascade 2048^2 CSM 阴影子系统
│   └── SceneBuilder.h/cpp            # FSceneBuilder — 10k-100k+ 高密度城市与巨型遮挡墙生成器
├── UI/                               # 实时引擎分析面板 (编译入 VulkanRenderer)
│   └── DebugHud.h/cpp                # FDebugHud — Dear ImGui Vulkan 1.3 Dynamic Rendering HUD 与交互控制
├── Application/                      # VulkanRenderer (EXECUTABLE)
│   ├── Application.h/cpp             # FApplication — 主循环、Phase V/X 管线调度、零停顿实时遥测与验证
│   └── Window.h/cpp                  # FWindow — SDL2 窗口、隐藏无头模式、可选事件回调与动态 Resize
└── ThirdParty/
    ├── VMA/vk_mem_alloc.h
    └── ImGui/                        # CinderImGui (STATIC) — 离线内置 Dear ImGui v1.91.9b (SDL2 + Vulkan)

shaders/                              # HLSL SM 6.6 着色器 (编译输出至 ${CMAKE_BINARY_DIR}/Shaders/)
├── Triangle.hlsl                     # Phase I/II 基线三角形着色器
├── BdaMesh.hlsl                      # Stage 1 BDA 顶点拉取验证着色器
├── BindlessPbr.hlsl                  # Indirect 前向 Bindless PBR + CSM 阴影 + 调试可视化
├── FrustumCull.hlsl                  # 单阶段视锥剔除参考着色器
├── HiZBuild.hlsl                     # 融合多级乒乓 LDS (CSMainFused) + 奇数安全 3x3 保守 MIN (CSMain)
├── MeshBatchHelpers.hlsl             # Stage 7/8 辅助核 (CSPrepareFrame / CSCompactPhase1 / CSCompactPhase2)
├── TwoPhaseCull.hlsl                 # Two-Phase Hi-Z 剔除 (Indirect Wave 合批 + MeshShader TaskWork 生成)
├── HiZDebug.hlsl                     # Reverse-Z Hi-Z 全屏高对比度感知深度热力图调试着色器
├── MeshletPbr.hlsl                   # Stage 8 硬件 VK_EXT_mesh_shader (ASMain/MSMain/PSMain) 逐簇剔除与着色
├── VisBufferWriteIndirect.hlsl       # Stage 9 Indirect 路径 64-Bit Visibility Buffer (R32G32_UINT) 写入
├── VisBufferWriteMeshlet.hlsl        # Stage 9 Mesh Shader 路径 64-Bit Visibility Buffer (R32G32_UINT) 写入
├── VisBufferShade.hlsl               # Stage 9 全屏延迟材质重建 (解析重心偏导 SampleGrad + CSM + 调试视图)
├── ShadowCommon.hlsli                # Stage 10 共享 3-Cascade CSM + 9-Tap IGN 旋转 Vogel-Disk PCF 头文件
├── ShadowCull.hlsl                   # Stage 10 阴影逐级联 GPU 合批剔除 (CSPrepare/CSCull/CSCompactShadow)
└── ShadowDepth.hlsl                  # Stage 10 纯顶点硬件深度光栅化阴影贴图着色器
```

---

## 3. 模块依赖关系

```
CinderCore (STATIC: RenderDocCapture, Core headers)
  ↑
CinderRHI (INTERFACE: RHI interfaces, GpuPtr)
  ├── CinderVulkanRHI (STATIC: Vulkan 1.3 backend + VMA + Profiler + Bindless)
  └── CinderScene     (STATIC: Camera, MeshletBuilder, GeometryPool, Material, GpuScene, HiZPyramid, CascadedShadowMap, SceneBuilder)
CinderImGui (STATIC: Vendored Dear ImGui v1.91.9b + SDL2/Vulkan backends, SYSTEM includes)
        ↑
VulkanRenderer (EXECUTABLE: main.cpp, Application, Window, DebugHud, SDL2, CompileShaders)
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

## 5. 全阶段 GPU-Driven 每帧渲染管线 (Two-Phase Hi-Z + Mesh Shaders + 64-Bit VisBuffer + 3-Cascade CSM + ImGui HUD)

每帧（`FrameSlot = CurrentCpuFrame % MAX_FRAMES_IN_FLIGHT`）完全在 GPU 上完成阴影剔除与深度光栅化、主视角双阶段遮挡剔除、Indirect / Mesh Shader 几何写入、融合多级 LDS Hi-Z、全屏 VisBuffer 延迟材质重建与 Dear ImGui 叠加绘制，全程使用精确 **Vulkan 1.3 Sync2 屏障**（绝不使用 `ALL_COMMANDS_BIT`）：

```
BeginFrame()
 ├─ Timeline Semaphore Wait (Frame - MAX_FRAMES_IN_FLIGHT + 1)
 ├─ vkAcquireNextImageKHR (ImageAvailableSemaphores[Slot])
 ├─ FVulkanProfiler::BeginFrameQuery()  // 无停顿回读上一周期同槽位时间戳 + vkCmdResetQueryPool
 ├─ 零停顿回读同槽位 CullStatsReadbackBuf & ShadowStatsReadbackBuf -> 驱动实时 HUD 遥测
 ├─ 可选 FDebugHud::BeginFrame()       // 更新 HUD 控制状态（本帧即刻生效）
 └─ ImageBarrier: Swapchain UNDEFINED → COLOR_ATTACHMENT_OPTIMAL

[FrameTotal Start]
 ├─ 0. [ShadowCSM] (若开启 3-Cascade CSM 阴影)
 │    ├─ 3 级联批量 CSPrepareShadow / CSCullShadow (正交 6 平面 + Wave 合批) / CSCompactShadow
 │    └─ 3 x 2048^2 D32_SFLOAT 纯顶点动态渲染 (每级联 <= 5 次硬件多实例绘制) → ShaderResource
 │
 ├─ 1. [Phase1Cull]
 │    ├─ Dispatch(PrepareFrame): 重置 64B CullStatsBuf + 初始化 Indirect/Task 间接命令缓冲
 │    ├─ Dispatch(TwoPhaseCullPhase1): 视锥 + 上一帧 Hi-Z 重投影 + Wave 合批 (Indirect) 或 TaskWork 发射 (MeshShader)
 │    └─ Indirect 模式下 Dispatch(CompactPhase1) 输出紧凑 Phase1CompactCmdBuf (<= MeshCount)
 │
 ├─ 2. [Phase1Draw] (Forward 写入 Swapchain | VisBuffer 写入 R32G32_UINT VisBufferTexture)
 │    ├─ Indirect: vkCmdDrawIndexedIndirectCount | MeshShader: vkCmdDrawMeshTasksIndirectEXT (逐簇视锥+背面圆锥剔除)
 │    └─ Reverse-Z Depth (Clear=0.0, GreaterOrEqual)
 │
 ├─ 3. [MidFrameHiZ] (若开启 Two-Phase Occlusion)
 │    └─ HiZPyramid.Build(): 融合多级乒乓 LDS (1280x720 一次写出 Mip 0..4) + 奇数安全 3x3 保守 MIN
 │
 ├─ 4. [Phase2Cull]
 │    ├─ Dispatch(TwoPhaseCullPhase2): 仅对 Phase 1 暂拒实例用当前帧 Hi-Z 复测
 │    └─ Dispatch(CompactPhase2): 压缩 Phase2CompactCmdBuf + 根据 Phase2DrawnInstances 生成 PostHiZDispatchBuf (==0 写 0,0,0)
 │
 ├─ 5. [Phase2Draw] (LoadOp::Load 保留 Phase 1 颜色/VisBuffer 与深度，补绘新显露几何；MeshShader 启用逐簇 Hi-Z 剔除)
 │
 ├─ 6. [PostFrameHiZ] (HiZPyramid.BuildIndirect: Phase2Drawn==0 时 GPU 自主启动 0 工作组并保留 MidFrameHiZ)
 │
 ├─ 7. [VisBufferShade] (若开启 64-Bit VisBuffer 且非 --viz hiz)
 │    └─ 全屏单三角形延迟材质重建: 解码 R32G32_UINT → BDA 拉取顶点/索引/Meshlet → 齐次裁剪空间解析重心与偏导 SampleGrad PBR + CSM
 │
 ├─ 8. 可选 HiZDebugVisualizationPass (--viz hiz / 3 键，支持 --hiz-mip N 与 [ / ] 键)
 │
 ├─ 9. [UiOverlay] (若开启 Dear ImGui HUD: --hud / 交互模式默认开启 / H 键)
 │    ├─ 显式 Sync2 屏障: Swapchain ColorAttachment(WRITE) → ColorAttachment(READ|WRITE)
 │    └─ Dynamic Rendering (LoadOp::Load, Depth=nullptr) + ImGui_ImplVulkan_RenderDrawData()
 │
 └─ 10. CopyBuffer(CullStatsBuf → CullStatsReadbackBuf)
[FrameTotal End]

EndFrame()
 ├─ 可选截屏拷贝 (ColorAttachment → TransferSrc → ReadbackBuffer → Present) 或 ColorAttachment → Present
 ├─ Queue Submit2: Wait(ImageAvailable) | Signal(GraphicsTimeline @ BOTTOM_OF_PIPE, PresentSemaphore)
 └─ Queue Present
```

### Stage 7–12 核心数据结构与技术要点
- **Stage 7 (`FGpuMeshInfo` 64 B / `FHiZPyramid` 融合 LDS / `DispatchIndirect` Post-HiZ)**: 按 `MeshId` 分区前缀和 `BaseInstanceSlot` 零额外显存合批；`EvenMipSteps` 自适应融合 LDS 乒乓写 Mip `0..4`；静态帧 `PostFrameHiZ` 自动跳过 (`0.006 ms`)。
- **Stage 8 (Hardware Mesh Shaders — `FMeshletBuilder` + `MeshletPbr.hlsl`)**: 贪心空间连贯聚类（`<= 64` 顶点、`<= 124` 三角形，`FGpuMeshlet` 64 B 含包围球与背面法线圆锥）；`TwoPhaseCull.hlsl` 发射 16 B `FTaskWorkItem`（每 32 线程 Task Group 处理最多 32 个 Meshlet）；Task Shader 执行逐簇视锥、背面圆锥与 Phase 2 Hi-Z 剔除并原子写入 `FGpuCullStats` (`MeshletsTotal/Frustum/Cone/HiZ/Emitted`)。
- **Stage 9 (64-Bit Visibility Buffer — `VisBufferWriteIndirect/Meshlet.hlsl` + `VisBufferShade.hlsl`)**: 全屏 `R32G32_UINT` 编码 `(PhaseBit[31], LodLevel[29..30], InstanceId+1[0..28] | PipelineBit[31], PrimitiveId/MeshletId)`，支持 Indirect 与 Mesh Shader 双路统一解码与 Bit-Exact 输出；全屏着色使用像素中心对齐齐次裁剪空间解析重心坐标与链式法则屏幕空间偏导 (`dLambda/dx, dLambda/dy`) 驱动各向异性 `SampleGrad`，无 `ddx/ddy` 跨边缘伪影、无近平面奇点、零 Overdraw 着色。
- **Stage 10 (GPU-Driven 3-Cascade CSM — `FCascadedShadowMap` + `ShadowCommon.hlsli`)**: 3 张 `2048×2048` `D32_SFLOAT` 级联贴图，实用对数/线性混合分割 (`lambda=0.72`, `140m` 视距)，旋转不变包围球 + 光空间纹素对齐消除相机移动闪烁 + `90m` 上游遮挡延伸；每级联独立 GPU Wave 合批剔除；着色彩样采用法线偏移防痤疮 + 9-Tap IGN 旋转 Vogel-Disk PCF 软阴影。
- **Stage 11 (Vendored Dear ImGui `v1.91.9b` HUD — `FDebugHud`)**: 零外部网络依赖离线内置至 `src/ThirdParty/ImGui/` (`CinderImGui` STATIC + `SYSTEM` include 零警告)；独立 `VkDescriptorPool` (`FREE_DESCRIPTOR_SET_BIT`, `maxSets=16`) 在 `RHIDevice->Destroy()` 之前安全销毁；针对 sRGB 交换链内置 sRGB→Linear 配色转换，提供 90 帧曲线、10 Pass GPU 时间条、实时剔除/LOD/CSM/Meshlet 遥测与全特性交互开关 (`UiOverlay ≈ 0.019 ms`)。
- **Stage 12 (GPU-Driven Multi-LOD + CSM 亚纹素剔除与阴影 LOD 偏移 — `TwoPhaseCull.hlsl` + `ShadowCull.hlsl`)**: 5 种逻辑基础网格 × `MAX_LOD_LEVELS=4` = `20` 个连续 LOD 桶共享统一 Mega-Buffer；`FGpuMeshInfo` (64 B) 嵌入 `LocalGeometricError`，`FGpuFrameData` (640 B) 携带 `LodParams`，`FGpuCullStats` (80 B) 原子统计 `LodDrawnCounts[4]`；`VisibleInstanceIdBuffer` 采用 `4 × InstanceCount` 分区预留实现动态选级 100% 零溢出，并将 `LodLevel` 打包至 `VisibleId[30..31]` / `TaskWorkItem.w` / `VisBuffer.R[29..30]`；阴影剔除跳过地面、对 C1 (`2.0 px`) / C2 (`3.5 px`) 亚纹素非遮挡体自动剔除，并对级联自动施用 `C0: LOD0/1, C1: LOD2, C2: LOD3` 偏移（100k 高面数 `FrameTotal` 从 `7.624 ms` 降至 **`0.887 ms`**, **8.60× 提速**）。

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

# 2. 全功能 Phase X (MeshShader + VisBuffer + CSM + ImGui HUD) + Sync Validation
.\build-clang\VulkanRenderer.exe --width 1280 --height 720 --frames 5 --instances 10000 --pipeline meshshader --render-path visbuffer --hud --validation-sync --descriptor-mode=buffer --camera overview --screenshot build-clang\stage11_hud_overview.png

# 3. 高面数 Meshlet 聚类可视化 + HUD
.\build-clang\VulkanRenderer.exe --width 1280 --height 720 --frames 5 --instances 10000 --pipeline meshshader --render-path visbuffer --viz meshlets --high-poly --hud --validation-sync --descriptor-mode=buffer --camera closeup --screenshot build-clang\stage11_hud_meshlets.png

# 4. 动态 Resize + HUD + Sync Validation (DescriptorBuffer & DescriptorSet)
.\build-clang\VulkanRenderer.exe --width 1280 --height 720 --frames 6 --instances 10000 --pipeline meshshader --render-path visbuffer --hud --test-resize --validation-sync --descriptor-mode=buffer --camera overview --screenshot build-clang\stage11_hud_resize.png
.\build-clang\VulkanRenderer.exe --width 1280 --height 720 --frames 6 --instances 10000 --pipeline meshshader --render-path visbuffer --hud --test-resize --validation-sync --descriptor-mode=set --camera overview

# 5. 反遮挡零延迟补绘 + CPU/GPU 视锥一致性校验
.\build-clang\VulkanRenderer.exe --width 1280 --height 720 --frames 5 --instances 10000 --pipeline meshshader --render-path visbuffer --test-disocclusion --verify-frustum --validation-sync --descriptor-mode=buffer

# 6. RenderDoc CLI 自动截帧 (Full Phase X + HUD)
& "C:\Program Files\RenderDoc\renderdoccmd.exe" capture -w -d . -c build-clang\stage11_phaseX .\build-clang\VulkanRenderer.exe --width 1280 --height 720 --frames 5 --instances 10000 --pipeline meshshader --render-path visbuffer --hud --descriptor-mode=buffer --camera overview --renderdoc-capture

# 7. Release 实机 GPU 基准测试
.\build-clang-release\VulkanRenderer.exe --width 1280 --height 720 --frames 60 --instances 10000 --pipeline meshshader --render-path visbuffer --hud --descriptor-mode=buffer --camera overview
.\build-clang-release\VulkanRenderer.exe --width 1280 --height 720 --frames 60 --instances 100000 --descriptor-mode=buffer --camera occluder
```

---

## 8. 路线图状态与后续优化方向

| 阶段 | 状态 | 内容 |
|---|---|---|
| Phase I | ✅ 完成 | Vulkan 上下文、Swapchain、Hello Triangle、基础 RHI |
| Phase II | ✅ 完成 | Dynamic Rendering、Sync2、Timeline Semaphore、Imageless 查询 |
| Phase III | ✅ 完成 | BDA (`TGpuPtr<T>`)、Bindless 纹理、Texture-ID PBR 材质、`VK_EXT_descriptor_buffer` |
| Phase IV (Stage 18) | ✅ 完成 | Slang `2025.17.2` 工具链 (`IGeometry`/`IMaterial`/`IToneMapper`/`ParameterBlock`)、`VK_EXT_graphics_pipeline_library` (`0.005 ms` 增量链接) |
| Phase V | ✅ 完成 | GPU-Driven Mesh-Batched 合批 (≤5 DrawCalls)、Two-Phase 融合 LDS Hi-Z、DispatchIndirect Post-HiZ 跳过、100k 实例实机基准、GPU Profiler、RenderDoc API |
| Phase X-A~E (Stages 8–12) | ✅ 完成 | 硬件 Mesh Shaders、64-Bit VisBuffer + 解析 `SampleGrad`、3-Cascade CSM 软阴影、Dear ImGui HUD、GPU 4-Level Multi-LOD |
| Phase X Stages 13–17 | ✅ 完成 | 16-bit HDR + 10-bit HDR10 (`VK_EXT_hdr_metadata`) + ACES/AgX/Neutral + Bloom + Hillaire 2020 大气散射、64-Bit 原子 SW 光栅化与 Hybrid 管线 (`.cmesh` + Global 3-Clipmap SDF + AlbedoVol)、SWRT 软阴影 + Hybrid CSM/SDF + 3D Radiance Cache L1 SH GI、SVGF 时空降噪 (`2042×` 方差降低) |
| Phase X Stage 19 | ✅ 完成 | RTX 40 `VK_KHR_ray_query` (零复制 BLAS/TLAS + SER + OMM)、轻量 `FRenderGraph` (自动 Sync2 屏障推导与消除)、Async Compute Queue Family 2 Timeline 重叠 (`+10.9% FPS`) |
| 外部扩展远景 | 🔜 计划 | Meshlet DAG 流式加载 / LRU 内存管理、Streamline SDK DLSS 4 (SR + FG) |

---

## 附录: 快速定位指南

| 想找什么 | 去哪里 |
|---|---|
| Vulkan 初始化、对象命名、帧同步 | `src/RHI/Vulkan/VulkanDevice.cpp` |
| 双模式 Bindless / Descriptor Buffer | `src/RHI/Vulkan/VulkanBindlessManager.cpp` |
| Sync2 GPU 时间戳分析器 | `src/RHI/Vulkan/VulkanProfiler.cpp` |
| RenderDoc In-App API | `src/Core/RenderDocCapture.cpp` |
| 主循环、Phase V/X 管线调度与零停顿遥测 | `src/Application/Application.cpp` |
| Dear ImGui Dynamic Rendering 实时分析 HUD | `src/UI/DebugHud.cpp`, `src/ThirdParty/ImGui/` |
| Meshlet 64v/124t 聚类与背面圆锥生成 | `src/Scene/MeshletBuilder.cpp`, `shaders/MeshletPbr.hlsl` |
| 64-Bit Visibility Buffer 写入与解析梯度着色 | `shaders/VisBufferWriteIndirect.hlsl`, `shaders/VisBufferWriteMeshlet.hlsl`, `shaders/VisBufferShade.hlsl` |
| GPU-Driven 3-Cascade CSM 阴影与 PCF | `src/Scene/CascadedShadowMap.cpp`, `shaders/ShadowCull.hlsl`, `shaders/ShadowDepth.hlsl`, `shaders/ShadowCommon.hlsli` |
| Hi-Z 金字塔构建与原地 Resize | `src/Scene/HiZPyramid.cpp`, `shaders/HiZBuild.hlsl` |
| Two-Phase 剔除 Compute Shader | `shaders/TwoPhaseCull.hlsl`, `src/Scene/GpuScene.cpp` |
| Hi-Z 深度可视化调试 Shader | `shaders/HiZDebug.hlsl` |
| 命令行参数解析 | `src/main.cpp` |
| 编码规范 | `docs/ProjectStyleGuide.md` |
