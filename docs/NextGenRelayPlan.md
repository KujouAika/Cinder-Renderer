# Cinder-Renderer — Phase IV & Phase X 接力开发总控计划 (Stages 13–19)

> 本文档供新一轮指挥官对话无损接力使用，请配合 `docs/ProjectContext.md`、`docs/ProjectStyleGuide.md` 与 `README.md` 共同阅读。
>
> **接力基线**: `main` 分支已完成 Stages 1–12（Phase I / II / III / V + Phase X 核心：Mesh Shaders、64-Bit VisBuffer、3-Cascade CSM、4-Level GPU Multi-LOD、Dear ImGui HUD、RenderDoc API）。

---

## 1. 铁律与环境清单（必须严格遵守）

1. **指挥官协作模式**：
   - 本对话作为指挥官（`Gemini Neon (XHigh)`），每个阶段派发给子代理（`Model: "Gemini Neon (High)"`，`EnableWriteTools: true`）实现，完成后指挥官必须亲自审查代码、屏障、Validation 日志、截屏图像与实测数据，逐阶段提交并推送到 GitHub（注意：如需推送，使用 `git -c http.proxy= -c https.proxy= push origin main` 绕过本地未开启的 7890 代理）。
   - **全局停止条件**：累计运行时长达到 43 小时（始于 `2026-12-25 13:38+08:00`），或全部可在本机落地的 Roadmap 特性（Stages 13–19）均已完成且无实质优化空间；若本对话上下文再次接近瓶颈，提前提交进度并再次通过 `ConversationService/CreateConversation` 接力。
2. **强制无焦点静默验证规则（用户明确要求）**：
   - **严禁传 `--show-window`**！所有 `--frames > 0` 的自动化验证/截图/基准测试默认启用 `SDL_WINDOW_HIDDEN`，**零窗口闪烁、绝不抢占用户桌面焦点**。
   - 所有临时验证截图/抓帧必须输出到 `build-clang\`，严禁污染仓库根目录。
3. **工具链与已验证硬件能力**：
   - **GPU**: NVIDIA GeForce RTX 4070 Ti SUPER (Vulkan 1.4.312)
     - 已实测原生支持：`VK_EXT_descriptor_buffer`、`VK_EXT_mesh_shader`、`shaderBufferInt64Atomics`、`shaderImageInt64Atomics`、`FORMAT_A2B10G10R10_UNORM_PACK32`、`VK_EXT_hdr_metadata`、`VK_EXT_graphics_pipeline_library`、`VK_KHR_acceleration_structure`、`VK_KHR_ray_query`、`VK_NV_ray_tracing_invocation_reorder` (RTX 40 SER)、`VK_EXT_opacity_micromap` (RTX 40 OMM)。
   - **编译器**: Clang 23 + Ninja（同时保持 `CMakeLists.txt` 对 MSVC/VS2022 完整兼容）
     - Clang bin: `C:\Users\wudex\AppData\Local\Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\llvm-mingw-20261215-ucrt-x86_64\bin`
     - Ninja dir: `C:\Users\wudex\AppData\Local\Microsoft\WinGet\Packages\Ninja-build.Ninja_Microsoft.Winget.Source_8wekyb3d8bbwe`
     - Vulkan SDK: `C:\Dev\VulkanSDK\1.4.328`（含 `dxc.exe`、`spirv-val.exe`、`slangc.exe 2025.17.2`、`SDL2`、`glm`）
     - RenderDoc: `C:\Program Files\RenderDoc\renderdoccmd.exe`
   - **质量死线**: Debug & Release 0 警告、`--validation-sync` 下 0 Validation Errors / 0 Warnings、全代码库 0 `VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT`、0 `vkCmdBindVertexBuffers`、遵循 `docs/ProjectStyleGuide.md`。
   - **README 原则**：不要把冗长的性能基准表格放进 `README.md`（性能基准放 `docs/Benchmarks.md`），`README.md` 保持简洁大气的 Showcase + 架构图 + 清晰 Roadmap + 构建指南。

---

## 2. Stages 13–19 分阶段规划（补齐全部原 Roadmap 愿景）

### Stage 13 — HDR 渲染管线（16-bit HDR + 10-bit 输出 + ACES/AgX）与 Hillaire 2020 LUT 大气散射天空
- **核心目标**：
  - 将主渲染目标升级为线性 HDR `R16G16B16A16_SFLOAT` (`HdrColorTexture`)，新增可切换 10-bit Swapchain 格式（`A2B10G10R10_UNORM` + `VK_EXT_hdr_metadata` 查询与支持，`--hdr10` 开关）以及独立全屏 **Post-Process / Tone Mapping Pass**（支持 ACES Filmic / Khronos PBR Neutral / AgX + Exposure 调节 + 轻量 Dual-Kawase HDR Bloom）。
  - 实现 **Sebastien Hillaire (EGSR 2020) 物理大气散射天空系统 (`FSkyAtmosphere`)**：
    - `TransmittanceLUT` (`256×64`, `R16G16B16A16_SFLOAT`)
    - `MultiScatteringLUT` (`32×32`, `R16G16B16A16_SFLOAT`)
    - `SkyViewLUT` (`192×108`, `R16G16B16A16_SFLOAT`，每帧随太阳仰角/方位角动态更新)
    - 天空背景渲染 + 基于距离的物理 Aerial Perspective（替代硬编码蓝色清屏与线性雾），并在 ImGui HUD 中增加实时 **Sun Elevation / Azimuth、Exposure、ToneMapper、Bloom** 滑块！
- **验收门禁**：`--validation-sync` 0 Err/Warn，日出/正午/黄昏三种太阳角度截图视觉检验，HDR+Atmosphere 耗时 `< 0.15 ms`。

### Stage 14 — Nanite 风格 64-Bit 原子 Compute 软件光栅化器 + HW/SW 混合光栅化管线
- **核心目标**：
  - 启用 `shaderBufferInt64Atomics`（与 `shaderImageInt64Atomics`），实现 **64-Bit Atomic Compute Software Rasterizer (`shaders/SwRasterize.hlsl`)**：
    - 对小尺寸/亚像素 Meshlet（屏幕包围盒最大边 `< SwRasterThresholdPx`，默认 `16–24 px`），在 GPU 端动态分流至 `SwRasterWorkBuffer`；大尺寸 Meshlet 分流至硬件 `VK_EXT_mesh_shader`（`HwTaskWorkBuffer`）。
    - Compute 软件光栅化器使用半空间边函数（Half-Space Edge Equations + 精确 Top-Left 填充规则）逐像素计算 Reverse-Z 深度，并执行 `InterlockedMax` 写入 64-bit 原子缓冲 `uint64_t((asuint(Depth) << 32) | PackedVisPayload)`！
    - 新增轻量 `ResolveHybridVisBuffer` Pass 将 SW 64-bit 原子缓冲与 HW `VisBufferTexture` + `DepthTexture` 合并，无缝馈入现有的 `VisBufferShade.hlsl`！
    - 新增 `--pipeline hybrid`、`--viz hybrid`（HW=青色 / SW=洋红分流可视化）与 ImGui HUD 阈值滑块 + `[HybridStats] HwMeshlets / SwMeshlets` 统计！
- **验收门禁**：`--validation-sync` 0 Err/Warn，Hybrid 与纯 HW VisBuffer 画质高 PSNR（`> 45 dB`），100k 高模远景微三角形场景实测 HW vs Hybrid 性能对比。

### Stage 15 — 自定义二进制资产管线 (`.cmesh`) + Per-Mesh SDF 烘焙与 Global 3-Clipmap SDF 合成
- **核心目标**：
  - 设计并实现自定义二进制网格资产格式 **`.cmesh` (`src/Scene/BinaryMeshAsset.h/cpp`)**：一次性烘焙并序列化全部几何数据（`FVertex`、索引、4 级 Multi-LOD、64v/124t Meshlets、包围球、法线圆锥、以及 `32³` 局部 3D Signed Distance Field 体素网格），启动时毫秒级零构建直读缓存（并支持 `--rebake-assets` 强制重建）。
  - 实现 **Global 3-Clipmap SDF (`FGlobalSdfClipmap`)**：围绕相机维护 3 级嵌套 3D `R16_SFLOAT` / `R32_SFLOAT` Clipmap 距离场（如覆盖半径 `24m / 72m / 180m`），GPU Compute 每帧/增量将场景实例的局部 SDF 合成进全局世界空间 SDF 场！
  - 新增 `--viz sdf`（Sphere Tracing 可视化全局距离场表面与等距线）检验 SDF 精度。
- **验收门禁**：`.cmesh` 读写往返零误差校验，`--validation-sync` 0 Err/Warn，`--viz sdf` 清晰还原城市场景与巨墙轮廓。

### Stage 16 — Software Ray Tracing (SWRT Sphere Tracing) + Hybrid Shadows (CSM + SDF 软阴影) + 3D Radiance Cache (SH Probe GI)
- **核心目标**：
  - 基于 Stage 15 Global SDF 实现 **SWRT Sphere Tracing** 软阴影与环境光遮蔽（SDF Penumbra Soft Shadows）。
  - 实现 **Hybrid Shadows**：近景 Cascade 0/1 使用高精度 CSM，中远景/接触阴影平滑混合 SDF Sphere-Traced 软阴影（并在 HUD 可切换 `CSM Only / SDF Only / Hybrid`）。
  - 实现 **Lumen 风格 3D Radiance Cache (`FRadianceCache`)**：围绕相机的世界空间 3D 探针网格（如 `16×8×16` 探针，每探针存 L1 Spherical Harmonics RGB），每帧用 Compute Shader 沿多方向对 Global SDF 执行 Sphere Tracing 并采样天光/太阳光反弹，时间指数滑动更新探针 SH，再在 `VisBufferShade` / `BindlessPbr` 中执行三线性 + 法线方向求值，替换静态半球环境光为真正的动态间接全局光照（GI）！
- **验收门禁**：`--validation-sync` 0 Err/Warn，可清晰看到建筑间彩色漫反射间接光反弹（Color Bleeding）与平滑混合软阴影。

### Stage 17 — 时空降噪管线 (Temporal Reprojection + Variance-Guided À-Trous Spatial Filter)
- **核心目标**：
  - 将间接漫反射 GI / 软阴影输出到半分辨率或全分辨率中间缓冲（`R16G16B16A16_SFLOAT`），实现 **SVGF 风格分离式时空降噪链 (`FSpatioTemporalDenoiser`)**：
    - 屏幕空间 Motion Vectors（由 `CurViewProj` 与 `PrevViewProj` 在全屏 Pass 重建，含深度+法线 Disocclusion Rejection）+ Temporal Accumulation + 方差估计。
    - 3 级 Edge-Stopping **À-Trous Spatial Wavelet Filter**（按深度、法线、亮度方差加权保边滤波）。
  - ImGui HUD 支持开关 Denoiser、查看 Raw Noisy vs Denoised 对比视图。
- **验收门禁**：`--validation-sync` 0 Err/Warn，降噪后画面丝滑无噪点且边缘零拖影。

### Stage 18 — Phase IV 复兴：Slang 着色器工具链 (`slangc 2025.17`) + Graphics Pipeline Library (`VK_EXT_graphics_pipeline_library`)
- **核心目标**：
  - 在 `CMakeLists.txt` 集成 Vulkan SDK 自带的 `slangc.exe` (`2025.17.2`)，编写模块化 Slang 着色器（定义 `IGeometry`、`IMaterial` 接口与 `ParameterBlock` / BDA 封装，编译为标准 SPIR-V 1.3 并通过 `spirv-val`），作为可选/新一代着色器路径（`--shader-lang hlsl|slang` 或核心 Material/PostProcess 模块迁移至 Slang 验证）。
  - 集成 **`VK_EXT_graphics_pipeline_library` (GPL)**：将 Graphics PSO 拆分为可复用子库（Vertex Input / Pre-Rasterization / Fragment Shader / Fragment Output），实测首次链接与增量变体链接时间并打印 `[GplStats]`！
- **验收门禁**：`slangc` + `spirv-val` 零错误编译，GPL 管线在 `--validation-sync` 下 0 Err/Warn 并与单块 PSO 像素一致。

### Stage 19 — RTX 40 硬件光追扩展 (`VK_KHR_ray_query` + SER + OMM) + RenderGraph / Async Compute 最终打磨
- **核心目标**：
  - 利用本机 RTX 4070 Ti SUPER 原生支持的 `VK_KHR_acceleration_structure` + `VK_KHR_ray_query`（并探测/启用 `VK_NV_ray_tracing_invocation_reorder` SER 与 `VK_EXT_opacity_micromap` OMM），为场景 Mega-Buffer 构建底层 BLAS 与顶层 TLAS，提供硬件 **Ray Query 精确软阴影 / RTAO** 模式（与 CSM / SDF Hybrid 实时对比切换！）。
  - 梳理并实现轻量 **RenderGraph (`FRenderGraph`)** 封装核心 Pass 依赖与自动 Sync2 屏障推导，评估并接入 Async Compute 队列重叠（如将 `SkyViewLUT` / `GlobalSDF` / `RadianceCache` 异步调度至 Compute Family 2）。
  - 最终全套 `--validation-sync` 回归、RenderDoc 抓帧、更新 `README.md`（更新 Showcase 图集与勾选项，基准数据归档至 `docs/Benchmarks.md`）、`docs/ProjectContext.md`，并推送 GitHub！
