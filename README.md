# Cinder

![Vulkan](https://img.shields.io/badge/Vulkan-1.3-%23AC162C?style=flat&logo=vulkan)
![C++](https://img.shields.io/badge/C%2B%2B-20-blue?style=flat&logo=c%2B%2B)
![Platform](https://img.shields.io/badge/Platform-Windows-lightgrey?style=flat&logo=windows)
![License](https://img.shields.io/badge/License-MIT-green)

Modern **Vulkan 1.3+ GPU-Driven Renderer** built with C++20, featuring **Buffer Device Address (BDA)**, **Dual-Mode Bindless Descriptors (`VK_EXT_descriptor_buffer` + `descriptorIndexing`)**, **Reverse-Z Two-Phase Hi-Z Occlusion Culling**, **GPU-Driven 4-Level Error-Metric Multi-LOD**, **Hardware `VK_EXT_mesh_shader` Task+Mesh Pipeline**, **64-Bit Visibility Buffer (`R32G32_UINT`) with Analytical Barycentric `SampleGrad` Shading**, **GPU-Driven 3-Cascade `2048²` CSM Soft Shadows (Sub-Texel Culling & Shadow LOD Bias)**, **Dear ImGui (`v1.91.9b`) Vulkan 1.3 Dynamic Rendering HUD**, **Synchronization2**, and **Zero-Stall GPU Timestamp Profiling**.

---

## 🖼️ Showcase

![Cinder Engine GPU-Driven HUD & Full Phase X Stack](docs/images/hud_overview.jpg)

| 3-Cascade CSM Soft Shadows + Bindless PBR | Hardware Mesh Shaders (`VK_EXT_mesh_shader`) |
| :---: | :---: |
| ![3-Cascade CSM Soft Shadows + Bindless PBR](docs/images/csm_pbr_closeup.jpg) | ![Meshlet Cluster Visualization](docs/images/meshlets_closeup.jpg) |
| **64-Bit Visibility Buffer (`R32G32_UINT`)** | **GPU Error-Metric 4-Level Multi-LOD** |
| ![64-Bit Visibility Buffer Triangle IDs](docs/images/visbuffer_ids_closeup.jpg) | ![GPU Screen-Space Error-Metric Multi-LOD](docs/images/gpu_multi_lod_overview.jpg) |

<details>
<summary><b>Reverse-Z Hi-Z Depth Pyramid Visualization (Click to expand)</b></summary>

![Reverse-Z Hi-Z Depth Pyramid](docs/images/hiz_depth_pyramid.jpg)

</details>

---

## 🏗️ Architecture Overview

```mermaid
flowchart LR
    CSM["GPU-Driven 3-Cascade CSM<br/>2048² x 3 | Sub-Texel Cull +<br/>Auto Shadow LOD (C1:L2, C2:L3)"] --> P1C["Phase 1 Cull<br/>Frustum + Prev Hi-Z +<br/>Screen-Space Error Multi-LOD"]
    P1C --> P1D["Phase 1 Geometry<br/>VK_EXT_mesh_shader / Indirect<br/>64-Bit VisBuffer + Reverse-Z"]
    P1D --> MHZ["Mid-Frame Hi-Z<br/>Fused 5-Mip Ping-Pong LDS<br/>+ Odd-Safe 3x3 Coarse Mips"]
    MHZ --> P2C["Phase 2 Cull<br/>Cur Hi-Z Disocclusion +<br/>Multi-LOD + PostHiZ Indirect"]
    P2C --> P2D["Phase 2 Geometry<br/>LoadOp::Load Disocclusion<br/>Task Shader Per-Meshlet Hi-Z"]
    P2D --> PHZ["Post-Frame Hi-Z<br/>vkCmdDispatchIndirect<br/>0.006 ms Skip / Auto-Run"]
    PHZ --> VIS["Fullscreen VisBufferShade<br/>Homogeneous Analytical SampleGrad<br/>Bindless PBR + 9-Tap Vogel PCF"]
    VIS --> HUD["Dear ImGui HUD<br/>Vulkan 1.3 Dynamic Rendering<br/>10 Live GPU Pass Bars (16 us)"]
```

- **Modern RHI Abstraction (`CinderRHI` / `CinderVulkanRHI`)**: Backend-agnostic `FRHIDevice`, `FRHICommandList`, `FRHISwapchain`, and typed BDA handle `TGpuPtr<T>` / `TGpuBuffer<T>`.
- **Zero-Legacy Vulkan 1.3 Core**: Dynamic Rendering (`vkCmdBeginRendering`), Synchronization2 (`vkCmdPipelineBarrier2`, `VkSubmitInfo2`, `vkCmdWriteTimestamp2`), Timeline Semaphores, VMA memory allocation, and zero `VkRenderPass` / `VkFramebuffer` objects.
- **Dual-Mode Global 4-Set Bindless Layout**:
  - **Primary**: `VK_EXT_descriptor_buffer` (explicit GPU-mapped `SamplerDescriptorBuffer` + `ResourceDescriptorBuffer` via BDA).
  - **Fallback**: Vulkan 1.2 `descriptorIndexing` (`UPDATE_AFTER_BIND` + `PARTIALLY_BOUND` `VkDescriptorSet`).
  - Unified Shader ABI across both modes: `Set 0` Samplers (64), `Set 1` Sampled Textures (4,096), `Set 2` Storage Images (128), `Set 3` Storage Buffers (128), plus 128-byte Push Constants.
- **GPU-Driven Two-Phase Hi-Z Occlusion Culling (`CinderScene`)**:
  - Unified Mega-Buffer (`MegaVertexBuffer` via BDA + `MegaIndexBuffer`) & Texture-ID Bindless PBR Material System (`Albedo` / `Normal` / `ORM` with GPU-generated 10-level Mipmaps).
  - **GPU-Side Mesh-Batched Multi-Instance Compaction (`TwoPhaseCull.hlsl` + `MeshBatchHelpers.hlsl`)**: Wave-scalarized per-`MeshId` atomic batching compacts 10k–100k+ visible instances into **≤ 5 hardware-instanced draw calls** (`vkCmdDrawIndexedIndirectCount`, 100 B command buffer) with zero extra `VisibleInstanceIdBuffer` memory via prefix-sum `BaseInstanceSlot` partitioning.
  - **Fused Multi-Mip LDS Mid-Frame Hi-Z (`HiZBuild.hlsl::CSMainFused`)**: Dynamically detects `EvenMipSteps` (`0..4`) per resolution (`1280×720 → EvenMipSteps=4`, writing Mips `0..4` = 99.92% of pixels in 1 ping-pong LDS dispatch + 1 Sync2 barrier) with exact odd-dimension 3×3 conservative Reverse-Z `min` fallback for remaining coarse mips & odd resolutions (`801×601`).
  - **Phase 2 Disocclusion & GPU-Driven `vkCmdDispatchIndirect` Post-HiZ Skip**: Exact current-frame Hi-Z re-test + `LoadOp::Load` disocclusion draw (zero-frame popping); `CSCompactPhase2` autonomously writes `{0, 0, 0}` into `PostHiZDispatchBuffer` when `Phase2DrawnInstances == 0`, skipping Post-Frame Hi-Z with **0 GPU warps and 0 CPU readback**.
- **Next-Gen Phase X Pipeline (`VK_EXT_mesh_shader` + 64-Bit VisBuffer + 3-Cascade CSM + Multi-LOD)**:
  - **GPU-Driven Screen-Space Error-Metric Multi-LOD (`TwoPhaseCull.hlsl` + `FGeometryPool`)**: 4-level LOD hierarchy per base mesh (`5 × 4 = 20` buckets inside the single Mega-Buffer & MeshletBuffer), per-instance screen-space pixel error projection (`ScreenErrorPx <= 1.25 px`), overflow-free `4×` `BaseInstanceSlot` partitioning, unified `R[29..30]` VisBuffer LOD encoding (bit-exact Indirect vs MeshShader parity), and `--viz lod` debug visualization.
  - **Hardware Mesh Shaders (`MeshletBuilder` + `MeshletPbr.hlsl`)**: Greedy spatial-coherent meshlet clustering (`<= 64` verts / `<= 124` tris, 64 B `FGpuMeshlet` with conservative sphere + backface normal cone), GPU-driven `vkCmdDrawMeshTasksIndirectEXT` Task+Mesh execution with per-meshlet frustum, backface cone, and Phase 2 Hi-Z culling.
  - **64-Bit Visibility Buffer (`VisBufferWriteIndirect.hlsl` / `VisBufferWriteMeshlet.hlsl` + `VisBufferShade.hlsl`)**: Compact `R32G32_UINT` visibility ID target supporting both Indirect and Mesh Shader geometry streams, paired with a single-pass fullscreen deferred material reconstruction shader using homogeneous clip-space analytical barycentrics and chain-rule screen-space derivatives (`SampleGrad`) for zero overdraw shading.
  - **GPU-Driven 3-Cascade CSM (`CascadedShadowMap` + `ShadowCull.hlsl` / `ShadowDepth.hlsl` / `ShadowCommon.hlsli`)**: Three texel-snapped `2048×2048` `D32_SFLOAT` cascades with rotation-invariant bounding spheres, GPU-side Wave-scalarized mesh-batched culling (`<= 20` LOD buckets/cascade), flat-plane skip, cascade sub-texel caster culling (`C1: 2.0 px`, `C2: 3.5 px`), automatic cascade LOD bias (`C0: LOD0/1`, `C1: LOD2`, `C2: LOD3`), normal-offset bias, and 9-tap IGN-rotated Vogel-Disk PCF soft shadows.
- **Diagnostics, Profiling & Real-Time HUD**:
  - Zero-stall `FVulkanProfiler` (`vkCmdWriteTimestamp2`, per-pass steady-state ms telemetry).
  - Vendored **Dear ImGui (`v1.91.9b`)** Vulkan 1.3 Dynamic Rendering Profiling & Control HUD (`FDebugHud`, `--hud` / `H`) with 90-frame plot, per-pass GPU bars, live culling/meshlet/CSM telemetry, and runtime feature toggles.
  - Full `vkSetDebugUtilsObjectNameEXT` resource labeling & `vkCmdBeginDebugUtilsLabelEXT` pass markers.
  - Self-contained RenderDoc In-Application API 1.x integration (`FRenderDocCapture`, `--renderdoc-capture` & `F12`).

---

## 📊 Real-GPU Benchmarks (RTX 4070 Ti SUPER)

Measured on **NVIDIA GeForce RTX 4070 Ti SUPER** (`1280×720`, Release build, `VK_EXT_descriptor_buffer`, `vkCmdWriteTimestamp2` averaged over 58 steady-state frames out of 60) with **Stage 7 Mesh-Batched Multi-Instance Compaction (≤ 5 draw calls)**, **Fused 5-Mip LDS Hi-Z**, and **GPU-Driven `DispatchIndirect` Post-HiZ Skip**:

### 10,000 Instances
| Camera | Two-Phase Hi-Z | Frustum Passed | Total Drawn | Occlusion Culled | DrawCalls | FrameTotal (ms) | Phase1Cull | Phase1Draw | MidHiZ | Phase2Cull | Phase2Draw | PostHiZ | Speedup vs OFF | vs Stage 6 |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `occluder` | **ON** | 4,699 | 11 | 4,688 (99.8%) | **3** | **0.109** | 0.012 | 0.053 | 0.022 | 0.008 | 0.002 | 0.006 | **2.12×** | **1.68×** (0.183 ms) |
| `occluder` | OFF | 4,699 | 4,699 | 0 (0.0%) | 5 | 0.231 | 0.013 | 0.215 | — | — | — | — | 1.00× | — |
| `street` | **ON** | 6,499 | 679 | 5,820 (89.6%) | **5** | **0.127** | 0.013 | 0.068 | 0.023 | 0.008 | 0.002 | 0.006 | **1.96×** | **1.42×** (0.180 ms) |
| `street` | OFF | 6,499 | 6,499 | 0 (0.0%) | 5 | 0.249 | 0.012 | 0.223 | — | — | — | — | 1.00× | — |
| `overview` | **ON** | 5,799 | 3,621 | 2,178 (37.6%) | **5** | **0.198** | 0.014 | 0.131 | 0.023 | 0.016 | 0.002 | 0.006 | **1.18×** | **1.30×** (0.257 ms) |
| `overview` | OFF | 5,799 | 5,799 | 0 (0.0%) | 5 | 0.234 | 0.012 | 0.219 | — | — | — | — | 1.00× | — |

### 50,000 Instances
| Camera | Two-Phase Hi-Z | Frustum Passed | Total Drawn | Occlusion Culled | DrawCalls | FrameTotal (ms) | Phase1Cull | Phase1Draw | MidHiZ | Phase2Cull | Phase2Draw | PostHiZ | Speedup vs OFF | vs Stage 6 |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `occluder` | **ON** | 22,067 | 11 | 22,056 (100.0%) | **3** | **0.115** | 0.015 | 0.055 | 0.023 | 0.009 | 0.002 | 0.006 | **7.42×** | **1.41×** (0.162 ms) |
| `occluder` | OFF | 22,067 | 22,067 | 0 (0.0%) | 5 | 0.853 | 0.024 | 0.825 | — | — | — | — | 1.00× | — |
| `street` | **ON** | 29,320 | 2,994 | 26,326 (89.8%) | **5** | **0.131** | 0.015 | 0.071 | 0.022 | 0.009 | 0.002 | 0.006 | **6.69×** | **1.26×** (0.165 ms) |
| `street` | OFF | 29,320 | 29,320 | 0 (0.0%) | 5 | 0.877 | 0.019 | 0.855 | — | — | — | — | 1.00× | — |
| `overview` | **ON** | 22,657 | 7,869 | 14,788 (65.3%) | **5** | **0.313** | 0.017 | 0.248 | 0.025 | 0.009 | 0.002 | 0.006 | **2.70×** | **1.23×** (0.384 ms) |
| `overview` | OFF | 22,657 | 22,657 | 0 (0.0%) | 5 | 0.846 | 0.016 | 0.820 | — | — | — | — | 1.00× | — |

### 100,000 Instances
| Camera | Two-Phase Hi-Z | Frustum Passed | Total Drawn | Occlusion Culled | DrawCalls | FrameTotal (ms) | Phase1Cull | Phase1Draw | MidHiZ | Phase2Cull | Phase2Draw | PostHiZ | Speedup vs OFF |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `occluder` | **ON** | 38,923 | 11 | 38,912 (100.0%) | **3** | **0.114** | 0.015 | 0.054 | 0.022 | 0.009 | 0.002 | 0.006 | **14.95×** |
| `occluder` | OFF | 38,923 | 38,923 | 0 (0.0%) | 5 | 1.704 | 0.022 | 1.678 | — | — | — | — | 1.00× |
| `street` | **ON** | 47,713 | 3,030 | 44,683 (93.6%) | **3** | **0.139** | 0.016 | 0.077 | 0.022 | 0.010 | 0.002 | 0.007 | **12.99×** |
| `street` | OFF | 47,713 | 47,713 | 0 (0.0%) | 5 | 1.805 | 0.025 | 1.756 | — | — | — | — | 1.00× |
| `overview` | **ON** | 40,143 | 11,500 | 28,643 (71.4%) | **5** | **0.474** | 0.017 | 0.405 | 0.022 | 0.016 | 0.002 | 0.006 | **3.67×** |
| `overview` | OFF | 40,143 | 40,143 | 0 (0.0%) | 5 | 1.740 | 0.050 | 1.681 | — | — | — | — | 1.00× |

> **Key Stage 7 Optimization Wins**:
> - Combined Hi-Z pyramid cost (`MidHiZ + PostHiZ`) dropped from `0.074–0.108 ms` (Stage 6, 22 dispatches) down to **`0.028–0.031 ms`** (**2.6×–3.8× faster**), flipping even 10k `overview` from `0.92×` overhead into a **`1.18×` net speedup**.
> - At **100,000 instances**, Two-Phase Hi-Z renders `occluder` in **0.114 ms** (**14.95× faster**) and `street` in **0.139 ms** (**12.99× faster**) using only **3–5 hardware-instanced draw calls**.

### Phase X Stack Highlights (10,000 Instances, `overview`, `1280×720`, Release, `VK_EXT_descriptor_buffer`)
| Configuration | ShadowCSM (ms) | Phase1Draw (ms) | VisBufferShade (ms) | UiOverlay (ms) | FrameTotal (ms) | Meshlet Culled |
|---|---:|---:|---:|---:|---:|---:|
| `Indirect + Forward PBR` (CSM OFF) | — | 0.126 | — | — | **0.184** | — |
| `MeshShader + Forward PBR` (CSM OFF) | — | 0.123 | — | — | **0.181** | 14.9% (3,252 / 21,792) |
| `MeshShader + 64-Bit VisBuffer` (CSM OFF) | — | **0.075** | 0.065 | — | **0.198** | 14.9% (3,252 / 21,792) |
| `MeshShader + 64-Bit VisBuffer + 3-Cascade CSM` | 0.286 | 0.077 | 0.094 | — | **0.820** | 14.9% (15 shadow draws) |
| `Full Phase X Stack + ImGui HUD` (`--hud`) | 0.287 | 0.092 | 0.094 | **0.019** | **0.829–0.903** | 14.9% (`UiOverlay = 19 µs`) |
| `High-Poly` (`--high-poly`) `MeshShader + VisBuffer + CSM` (Stage 11 LOD OFF) | 0.812 | 0.252 | 0.098 | — | 1.227 | 27.6% (12,820 / 46,501) |
| **`High-Poly` + Stage 12 Multi-LOD & Shadow Opt** | **0.114** | **0.034** | **0.096** | — | **0.303** | **4.05× faster** (`4,279` meshlets) |

### Stage 12 GPU Multi-LOD & Optimized CSM Benchmarks (`--high-poly`, `MeshShader + 64-Bit VisBuffer + 3-Cascade CSM`, `1280×720`, Release, `VK_EXT_descriptor_buffer`)
| Instances | Camera | Mode | ShadowCSM (ms) | Phase1Draw (ms) | VisBufferShade (ms) | FrameTotal (ms) | Speedup | `[LodStats]` (`L0 / L1 / L2 / L3`) |
|---:|---|---|---:|---:|---:|---:|---:|---|
| 10,000 | `overview` | **Stage 12 (LOD + Shadow Opt ON)** | **0.114** | **0.034** | 0.096 | **0.303** | **4.05×** | `9 / 9 / 98 / 3,513` |
| 10,000 | `overview` | Stage 11 (`--disable-lod --disable-shadow-subtexel`) | 0.812 | 0.252 | 0.098 | 1.227 | 1.00× | `3,621 / 0 / 0 / 0` |
| 10,000 | `street` | **Stage 12 (LOD + Shadow Opt ON)** | **0.115** | **0.022** | 0.099 | **0.297** | **3.41×** | `6 / 52 / 116 / 518` |
| 10,000 | `street` | Stage 11 (`--disable-lod --disable-shadow-subtexel`) | 0.733 | 0.028 | 0.101 | 1.014 | 1.00× | `679 / 0 / 0 / 0` |
| 50,000 | `overview` | **Stage 12 (LOD + Shadow Opt ON)** | **0.309** | **0.046** | 0.120 | **0.621** | **6.71×** | `14 / 74 / 164 / 7,652` |
| 50,000 | `overview` | Stage 11 (`--disable-lod --disable-shadow-subtexel`) | 3.457 | 0.462 | 0.118 | 4.169 | 1.00× | `7,869 / 0 / 0 / 0` |
| 50,000 | `street` | **Stage 12 (LOD + Shadow Opt ON)** | **0.255** | **0.025** | 0.103 | **0.521** | **6.09×** | `7 / 57 / 218 / 2,849` |
| 50,000 | `street` | Stage 11 (`--disable-lod --disable-shadow-subtexel`) | 2.891 | 0.067 | 0.105 | 3.173 | 1.00× | `2,994 / 0 / 0 / 0` |
| 100,000 | `overview` | **Stage 12 (LOD + Shadow Opt ON)** | **0.629** | **0.066** | 0.114 | **0.887** | **8.60×** | `14 / 83 / 174 / 11,230` |
| 100,000 | `overview` | Stage 11 (`--disable-lod --disable-shadow-subtexel`) | 6.678 | 0.705 | 0.115 | 7.624 | 1.00× | `11,499 / 0 / 0 / 0` |
| 100,000 | `street` | **Stage 12 (LOD + Shadow Opt ON)** | **0.376** | **0.104** | 0.103 | **0.671** | **8.36×** | `8 / 50 / 209 / 2,824` |
| 100,000 | `street` | Stage 11 (`--disable-lod --disable-shadow-subtexel`) | 5.341 | 0.053 | 0.104 | 5.611 | 1.00× | `3,028 / 0 / 0 / 0` |

> **Key Stage 12 Multi-LOD & CSM Optimization Wins**:
> - At **100,000 high-poly instances** with full 3-Cascade `2048²` CSM soft shadows + Mesh Shaders + 64-Bit VisBuffer, Stage 12 achieves **sub-millisecond rendering (`0.887 ms` = 1,127 FPS `overview`, `0.671 ms` = 1,490 FPS `street`)** — up to **8.60× overall speedup** and **10.6×–14.2× faster `ShadowCSM`**.
> - Sub-texel shadow caster culling drops ~35,000 sub-texel instances in Cascade 2 at 100k (`99,996 → 65,005`), while Indirect + VisBuffer and MeshShader + VisBuffer remain **bit-exact SHA-256 identical** with LOD enabled.

---

## 🗺️ Roadmap

### Phase I: The Foundation (Legacy & Basics)
*Establish the baseline Vulkan context and get geometry on the screen.*

- [x] **Context Initialization**: Setup Instance, Physical Device, Logical Device, and Queue families.
- [x] **Swapchain Architecture**: Implement Swapchain, Image Views, and Frame Presentation logic.
- [x] **Hello Triangle**: Render the first triangle using Legacy RenderPass/Framebuffer compatibility path.
- [x] **Basic RHI**: Abstract the main loop, implement Staging Buffers, and basic Camera (MVP) logic.

### Phase II: RHI Modernization
*Transition from legacy Vulkan 1.0 constructs to modern 1.3+ standards.*

- [x] **Dynamic Rendering**: Remove all `VkRenderPass` and `VkFramebuffer` objects; migrate to `VK_KHR_dynamic_rendering`.
- [x] **Synchronization 2**: Replace binary semaphores with **Timeline Semaphores** and implement `vkCmdPipelineBarrier2`.
- [x] **Imageless Framebuffers**: Implement fallback architecture for mobile tile-based rendering optimizations.
- [x] **RHI Abstraction layer**: Finalize the separation between high-level rendering logic and low-level Vulkan calls.

### Phase III: The Bindless Revolution
*Overhaul resource management to enable "Bindless" workflows.*

- [x] **Buffer Device Address (BDA)**: Implement `TGpuPtr<T>` / `TGpuBuffer<T>` to access vertex/scene/material buffers via 64-bit physical GPU pointers.
- [x] **Bindless Textures**: Implement `descriptorIndexing` (`UpdateAfterBind` + `PartiallyBound`) for global texture/sampler/storage arrays.
- [x] **Material System**: Design a Texture-ID based PBR material system (`Albedo`/`Normal`/`ORM` + GPU Mipmaps) utilizing the bindless heap.
- [x] **Descriptor Buffers**: Integrate `VK_EXT_descriptor_buffer` for manual GPU descriptor memory management with automatic fallback.

~~### Phase IV: Shader Infrastructure (Slang)~~
<!-- *Integrate Slang language to manage complexity and compile times.*

- [ ] **Graphics Pipeline Library (GPL)**: Implement fast pipeline linking to solve PSO compilation stuttering.
- [ ] **Slang Integration**: Embed the Slang compiler and replace HLSL build chain.
- [ ] **Modern Shader Interface**: Wrap BDA and Bindless resources into Slang `Parameter Blocks`.
- [ ] **Shader Modularization**: Refactor core generic logic using Slang Interfaces (`IGeometry`, `IMaterial`). -->

### Phase V: GPU-Driven Rendering
*Move scene management and culling from CPU to GPU.*

- [x] **Indirect Drawing**: Implement `vkCmdDrawIndexedIndirectCount` with GPU-side Wave-scalarized mesh-batched multi-instance compaction (`<= 5` draw calls for 10k–100k+ instances).
- [x] **Compute Culling (Basic)**: Implement Frustum Culling and Instance Culling using Compute Shaders (`TwoPhaseCull.hlsl` + `MeshBatchHelpers.hlsl`).
- [x] **Two-Phase Culling**: Implement Fused Multi-Mip LDS + odd-dimension-safe Reverse-Z Hi-Z Occlusion Culling with temporal reprojection, disocclusion re-draw, and GPU-driven `vkCmdDispatchIndirect` Post-HiZ skip.
- [x] **Scene Management**: Support 10,000–100,000+ high-density instance rendering with GPU-side mesh-batched compaction and dynamic resize support.
- [x] **Performance Polish**: Vulkan 1.3 `vkCmdWriteTimestamp2` GPU Profiler, `VK_EXT_debug_utils` object naming, Synchronization Validation verification, and real-GPU 10k/50k/100k benchmarks.

### Phase X: Next-Gen Others
- [x] **VisBuffer**: 64-Bit Visibility Buffer (`R32G32_UINT`) & Analytical Barycentric `SampleGrad` Material Reconstruction.
- [ ] **Optimization**: TaskGraph load balancing & LRU streaming.
- [x] **Mesh Shaders**: Hardware `VK_EXT_mesh_shader` Task+Mesh Pipeline (64v/124t Meshlets, Backface Cone + Hi-Z Culling).
- [ ] **DLSS 4**: Streamline SDK integration (SR + FG).
- [x] **Cascaded Shadow Maps (CSM)**: GPU-Driven 3-Cascade `2048²` CSM + 9-Tap Rotated Vogel-Disk PCF.
- [ ] **Hybrid Shadows**: SDF Shadows blending.
- [x] **RenderDoc In-App API**: Self-contained RenderDoc 1.x integration (`--renderdoc-capture` & `F12`) with full resource labeling.
- [x] **Profiling UI**: Real-Time Dear ImGui (`v1.91.9b`) Vulkan 1.3 Dynamic Rendering HUD & Runtime Toggles.
- [x] **LOD Selection**: GPU-Driven Screen-Space Error-Metric Multi-LOD (4-Level Hierarchy) & Shadow LOD Bias.
- [ ] ~~**HDR**: 10-bit Output & Tone Mapping.~~
- [ ] ~~**Asset Pipeline**: Custom binary mesh loader.~~
- [ ] ~~**Visuals**: Disney PBR lighting & CSM with PCF & LUT based **Sky Atmosphere**.~~
- [ ] ~~**Software Rasterizer**: Compute Shader rasterizer (64-bit Atomics).~~
- [ ] ~~**Hybrid Pipeline**: Dynamic switching between HW/SW Rasterization.~~
- [ ] **Streaming**: Meshlet DAG / virtual geometry streaming.
- [ ] ~~**SDF**: Mesh Distance Field & Global Clipmap generation.~~
- [ ] ~~**SWRT**: Software Ray Tracing (Sphere Tracing).~~
- [ ] ~~**Radiance Cache**: Probe hierarchy update.~~
- [ ] ~~**RTX 40**: Integration of **SER** and **OMM**.~~
- [ ] ~~**Denoising**: Separate Temporal/Spatial filter chain.~~
- [ ] ~~**Runtime Config**: Full ImGui-based feature toggling system.~~

---

## 🚀 Getting Started

### Prerequisites
* **Compiler**: Visual Studio 2022 (MSVC C++20) or LLVM-MinGW Clang (C++20) + Ninja
* **Vulkan SDK** (1.3+ with `dxc`, `spirv-val`, SDL2, GLM; `VULKAN_SDK` env var set)
* **CMake** (3.25+)

### Build (Clang + Ninja)
```powershell
# Debug build
cmake -B build-clang -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER=clang++
cmake --build build-clang -j

# Release build (for GPU benchmarks)
cmake -B build-clang-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++
cmake --build build-clang-release -j
```

### Build (Visual Studio 2022 / MSVC)
```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

### Quick Launch (Interactive Full Phase X Showcase)
```powershell
.\build-clang-release\VulkanRenderer.exe --width 1280 --height 720 --instances 50000 --high-poly --pipeline meshshader --render-path visbuffer
```

### CLI Options
| Flag | Description |
|---|---|
| `--width <W>` / `--height <H>` | Initial window resolution (default `1280×720`) |
| `--frames <N>` | Run `N` deterministic frames and exit (`0` = interactive mode; `> 0` runs hidden by default) |
| `--instances <N>` | Scene instance count (default `10000`, benchmarked up to `100000`) |
| `--camera <preset>` | Camera preset: `overview` \| `street` \| `occluder` \| `closeup` \| `side` |
| `--pipeline <mode>` | Geometry pipeline: `indirect` (Mesh-Batched Indirect) \| `meshshader` (`VK_EXT_mesh_shader`) |
| `--render-path <path>` | Shading path: `forward` (Bindless PBR) \| `visbuffer` (64-Bit Visibility Buffer) |
| `--high-poly` | Use high-subdivision procedural meshes (Cube 4×4/face, Sphere 48×32, Torus 48×24, Cylinder 48) |
| `--descriptor-mode=<mode>` | Bindless backend: `buffer` (`VK_EXT_descriptor_buffer`) \| `set` (`descriptorIndexing`) |
| `--viz <mode>` | Debug visualization: `shaded` \| `phase` \| `hiz` \| `meshlets` \| `visbuffer` \| `cascades` \| `lod` |
| `--hiz-mip <N>` | Hi-Z mip level to inspect in `--viz hiz` mode (default `0`) |
| `--disable-lod` | Disable GPU-driven error-metric Multi-LOD & shadow LOD bias (forces LOD0 everywhere) |
| `--lod-error <px>` | Screen-space geometric error threshold in pixels (default `1.25`) |
| `--disable-shadow-subtexel` | Disable sub-texel shadow caster culling in Cascades 1 & 2 |
| `--disable-shadows` | Disable GPU-driven 3-Cascade CSM soft shadows |
| `--disable-frustum-cull` | Disable GPU frustum culling |
| `--disable-occlusion-cull` | Disable Two-Phase Hi-Z occlusion culling (baseline comparison) |
| `--disable-post-hiz-skip` | Force Post-Frame Hi-Z execution even when `Phase2Drawn == 0` |
| `--disable-cone-cull` | Disable per-meshlet backface normal cone culling in Task Shader |
| `--freeze-cull` | Freeze frustum culling planes at initial camera |
| `--hud` / `--no-hud` | Explicitly enable/disable Dear ImGui HUD (default: ON in interactive mode, OFF in `--frames > 0`) |
| `--headless` / `--show-window` | Control `SDL_WINDOW_HIDDEN` mode (`--frames > 0` defaults to hidden; `--show-window` forces visible) |
| `--verify-frustum` | Cross-check GPU frustum culling counts against CPU reference |
| `--test-disocclusion` | Stress-test Phase 2 zero-delay disocclusion (`occluder` -> `overview` snap) |
| `--test-resize` | Stress-test dynamic `1280×720` -> `960×540` swapchain/depth/VisBuffer/Hi-Z/HUD resize after frame 2 |
| `--validation-sync` | Enable Vulkan Synchronization Validation layer |
| `--screenshot <path.png>` | Capture final swapchain frame to PNG |
| `--renderdoc-capture` | Capture final frame via RenderDoc In-App API when launched under RenderDoc |

### Interactive Controls (`--frames 0`)
* **`W / A / S / D` + `Q / E` + `LShift`**: Free-fly camera movement (hold `LShift` for fast speed)
* **Right Mouse Drag**: Look around (automatically suppressed while hovering/interacting with HUD)
* **`1` / `2` / `3` / `4` / `5` / `6` / `7`**: Switch debug visualization (`Shaded` / `Phase 1 vs 2` / `Hi-Z` / `Meshlets` / `VisBuffer IDs` / `CSM Cascades` / `Error-Metric LOD`)
* **`M`**: Toggle geometry pipeline (`Indirect` vs `VK_EXT_mesh_shader`)
* **`V`**: Toggle shading path (`Forward PBR` vs `64-Bit VisBuffer`)
* **`L`**: Toggle 3-Cascade CSM soft shadows
* **`H`**: Toggle Dear ImGui Profiling & Control HUD
* **`[` / `]`**: Step Hi-Z debug mip level down / up
* **`F`**: Toggle frustum culling freeze
* **`F12`**: Trigger RenderDoc frame capture (when attached)
* **`ESC`**: Exit
