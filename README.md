# Cinder

![Vulkan](https://img.shields.io/badge/Vulkan-1.3-%23AC162C?style=flat&logo=vulkan)
![C++](https://img.shields.io/badge/C%2B%2B-20-blue?style=flat&logo=c%2B%2B)
![Platform](https://img.shields.io/badge/Platform-Windows-lightgrey?style=flat&logo=windows)
![License](https://img.shields.io/badge/License-MIT-green)

A modern **Vulkan 1.3+ GPU-Driven Renderer** written in C++20, built around **Buffer Device Address (BDA)**, **Dual-Mode Bindless Descriptors (`VK_EXT_descriptor_buffer` & `descriptorIndexing`)**, **Reverse-Z Two-Phase Hi-Z Occlusion Culling**, **Hardware Mesh Shaders (`VK_EXT_mesh_shader`)**, **64-Bit Visibility Buffer Rendering**, **GPU-Driven 3-Cascade CSM**, **4-Level Screen-Space Error-Metric Multi-LOD**, and a real-time **Dear ImGui** Vulkan 1.3 Dynamic Rendering HUD.

---

## 🖼️ Showcase

![Cinder Engine GPU-Driven HUD & Full Pipeline](docs/images/hud_overview.jpg)

| 3-Cascade CSM Soft Shadows + Bindless PBR | Hardware Mesh Shaders (`VK_EXT_mesh_shader`) |
| :---: | :---: |
| ![3-Cascade CSM Soft Shadows + Bindless PBR](docs/images/csm_pbr_closeup.jpg) | ![Meshlet Cluster Visualization](docs/images/meshlets_closeup.jpg) |
| **64-Bit Visibility Buffer (`R32G32_UINT`)** | **GPU Error-Metric 4-Level Multi-LOD** |
| ![64-Bit Visibility Buffer Triangle IDs](docs/images/visbuffer_ids_closeup.jpg) | ![GPU Screen-Space Error-Metric Multi-LOD](docs/images/gpu_multi_lod_overview.jpg) |
| **Linear HDR + Hillaire 2020 Sky Atmosphere** | **Nanite-Style HW/SW Hybrid Rasterization** |
| ![Linear HDR + Hillaire 2020 Sky Atmosphere Sunrise](docs/images/hdr_atmosphere_sunrise.jpg) | ![HW Mesh Shader vs 64-Bit Atomic SW Rasterizer](docs/images/hybrid_hw_sw_raster.jpg) |
| **Global 3-Clipmap SDF Sphere Tracing** | **3D Radiance Cache GI (Color Bleeding)** |
| ![Global 3-Clipmap SDF Sphere Tracing](docs/images/global_sdf_clipmap.jpg) | ![3D Radiance Cache Indirect GI Color Bleeding](docs/images/radiance_cache_color_bleeding.jpg) |

<details>
<summary><b>Reverse-Z Hi-Z Depth Pyramid Visualization</b></summary>

![Reverse-Z Hi-Z Depth Pyramid](docs/images/hiz_depth_pyramid.jpg)

</details>

---

## 🏗️ Architecture

```mermaid
flowchart LR
    CSM["GPU-Driven 3-Cascade CSM<br/>2048² x 3 | Sub-Texel Cull +<br/>Shadow Cascade LOD Bias"] --> P1C["Phase 1 Cull<br/>Frustum + Prev Hi-Z +<br/>Screen-Space Error Multi-LOD"]
    P1C --> P1D["Phase 1 Geometry<br/>VK_EXT_mesh_shader / Indirect<br/>64-Bit VisBuffer + Reverse-Z"]
    P1D --> MHZ["Mid-Frame Hi-Z<br/>Fused 5-Mip Ping-Pong LDS<br/>+ Odd-Safe 3x3 Coarse Mips"]
    MHZ --> P2C["Phase 2 Cull<br/>Cur Hi-Z Disocclusion +<br/>Multi-LOD + PostHiZ Indirect"]
    P2C --> P2D["Phase 2 Geometry<br/>LoadOp::Load Disocclusion<br/>Task Shader Per-Meshlet Hi-Z"]
    P2D --> PHZ["Post-Frame Hi-Z<br/>vkCmdDispatchIndirect<br/>Auto-Skip When Phase2 == 0"]
    PHZ --> VIS["Fullscreen VisBufferShade<br/>Homogeneous Analytical SampleGrad<br/>Bindless PBR + 9-Tap Vogel PCF"]
    VIS --> HUD["Dear ImGui HUD<br/>Vulkan 1.3 Dynamic Rendering<br/>GPU Timestamp Profiler"]
```

### Core Subsystems

- **Modern RHI (`CinderRHI` / `CinderVulkanRHI`)**: Backend-agnostic `FRHIDevice`, `FRHICommandList`, `FRHISwapchain`, and typed 64-bit BDA wrappers (`TGpuPtr<T>` / `TGpuBuffer<T>`). Built strictly on Vulkan 1.3 Dynamic Rendering, Synchronization2 (`vkCmdPipelineBarrier2`, `VkSubmitInfo2`, `vkCmdWriteTimestamp2`), Timeline Semaphores, and VMA — with zero legacy `VkRenderPass` or `VkFramebuffer` objects.
- **Dual-Mode Global 4-Set Bindless Layout**: Uses `VK_EXT_descriptor_buffer` (explicit GPU-mapped `SamplerDescriptorBuffer` & `ResourceDescriptorBuffer`) with automatic fallback to Vulkan 1.2 `descriptorIndexing` (`UPDATE_AFTER_BIND` + `PARTIALLY_BOUND`) behind an identical shader binding contract (`Set 0` Samplers, `Set 1` Sampled Images, `Set 2` Storage Images, `Set 3` Storage Buffers).
- **GPU-Driven Two-Phase Hi-Z & Multi-LOD (`CinderScene`)**:
  - Unified Mega-Buffer (`MegaVertexBuffer` + `MegaIndexBuffer` + `MeshletBuffer`) and Texture-ID Bindless PBR Material System (`Albedo` / `Normal` / `ORM` with GPU-generated mipmaps).
  - Wave-scalarized mesh-batched multi-instance compaction (`vkCmdDrawIndexedIndirectCount`) + 4-level screen-space pixel-error Multi-LOD selection (`TwoPhaseCull.hlsl`).
  - Fused multi-mip ping-pong LDS Hi-Z pyramid downsampler with odd-dimension conservative 3×3 Reverse-Z `min` fallback, Phase 2 zero-delay disocclusion re-draw, and GPU-driven `vkCmdDispatchIndirect` Post-HiZ skipping.
- **Next-Gen Rendering Features**:
  - **Hardware Mesh Shaders (`VK_EXT_mesh_shader`)**: Spatial-coherent 64-vertex / 124-triangle meshlet builder with Task Shader frustum, conservative backface normal-cone, and Phase 2 Hi-Z culling (`vkCmdDrawMeshTasksIndirectEXT`).
  - **64-Bit Visibility Buffer (`R32G32_UINT`)**: Unified geometry pass for both Indirect and Mesh Shader streams paired with single-pass fullscreen deferred material reconstruction using homogeneous clip-space analytical barycentric derivatives (`SampleGrad`).
  - **GPU-Driven 3-Cascade CSM**: Texel-snapped `2048²` cascades with GPU frustum/sub-texel culling, cascade LOD bias, normal-offset bias, and 9-tap IGN-rotated Vogel-Disk PCF soft shadows.
- **Profiling & Diagnostics**: Zero-stall `FVulkanProfiler` (`vkCmdWriteTimestamp2`), vendored **Dear ImGui (`v1.91.9b`)** Vulkan 1.3 Dynamic Rendering HUD, full `VK_EXT_debug_utils` object/pass labeling, and RenderDoc In-App API 1.x integration.

> Detailed RTX 4070 Ti SUPER profiling notes and hardware telemetry are archived in [docs/Benchmarks.md](docs/Benchmarks.md); cross-module implementation notes are in [docs/ProjectContext.md](docs/ProjectContext.md).

---

## 🗺️ Roadmap

### Phase I: The Foundation
- [x] **Context Initialization**: Instance, Physical Device scoring, Logical Device, and Queue families.
- [x] **Swapchain Architecture**: Swapchain, Image Views, Resize handling, and Frame Presentation.
- [x] **Basic RHI**: Main loop abstraction, Staging Buffers, and Camera (MVP) foundation.

### Phase II: RHI Modernization
- [x] **Dynamic Rendering**: Migrate fully to Vulkan 1.3 `vkCmdBeginRendering` (zero `VkRenderPass` / `VkFramebuffer`).
- [x] **Synchronization 2**: Timeline Semaphores, `VkSubmitInfo2`, and exact `vkCmdPipelineBarrier2` transitions.
- [x] **RHI Abstraction Layer**: Clean separation between high-level rendering passes and Vulkan backend calls.

### Phase III: The Bindless Revolution
- [x] **Buffer Device Address (BDA)**: Type-safe `TGpuPtr<T>` / `TGpuBuffer<T>` physical GPU pointers for geometry, scene, and material pulling.
- [x] **Bindless Textures**: Global descriptor arrays via `descriptorIndexing` (`UpdateAfterBind` + `PartiallyBound`).
- [x] **Material System**: Texture-ID based Bindless PBR material system (`Albedo` / `Normal` / `ORM` + GPU Mipmaps).
- [x] **Descriptor Buffers**: Explicit GPU descriptor memory management via `VK_EXT_descriptor_buffer` with automatic fallback.

### Phase IV: Shader Infrastructure (Slang & GPL)
- [x] **Graphics Pipeline Library (GPL)**: Integrate `VK_EXT_graphics_pipeline_library` 4-part modular PSO linking (`22` shared libs, **`0.005 ms`** Release incremental link / **`124×`** speedup, bit-exact `∞ dB` PSNR).
- [x] **Slang Integration**: Integrate `slangc 2025.17.2` alongside HLSL build chain (`--shader-lang hlsl|slang`, `85.60 dB` PSNR vs HLSL, 56/56 SPIR-V validated).
- [x] **Modern Shader Interface**: Wrap BDA and Bindless resources into Slang `ParameterBlock` (`ParameterBlockSample.slang`) and typed `TBdaPtr<T>` helpers.
- [x] **Shader Modularization**: Refactor core geometry, material & tone-mapping modules using Slang Interfaces (`IGeometry`, `IMaterial`, `IToneMapper`).

### Phase V: GPU-Driven Rendering
- [x] **Indirect Drawing**: Wave-scalarized mesh-batched `vkCmdDrawIndexedIndirectCount`.
- [x] **Compute Culling**: GPU frustum culling and stream compaction (`TwoPhaseCull.hlsl`).
- [x] **Two-Phase Hi-Z Occlusion Culling**: Temporal reprojection, fused LDS + odd-safe Reverse-Z Hi-Z pyramid, zero-popping disocclusion re-draw, and `vkCmdDispatchIndirect` Post-HiZ skip.
- [x] **High-Density Scene Management**: Scalable 10k–100k+ instance rendering with dynamic resize support.
- [x] **Profiling & Diagnostics**: `vkCmdWriteTimestamp2` GPU Profiler, `VK_EXT_debug_utils` naming, and Synchronization Validation cleanliness.

### Phase X: Next-Gen Rendering (Nanite / Lumen / RTX 40)
- [x] **Mesh Shaders**: Hardware `VK_EXT_mesh_shader` Task+Mesh pipeline with 64v/124t meshlets and backface normal-cone culling.
- [x] **Visibility Buffer**: 64-Bit `R32G32_UINT` VisBuffer & fullscreen analytical barycentric `SampleGrad` material reconstruction.
- [x] **Cascaded Shadow Maps (CSM)**: GPU-driven 3-cascade `2048²` CSM with sub-texel culling, cascade LOD bias, and 9-tap rotated Vogel-Disk PCF.
- [x] **GPU Multi-LOD**: 4-level screen-space error-metric LOD selection across Indirect, Mesh Shader, and Shadow passes.
- [x] **Profiling & Runtime Config**: Vendored Dear ImGui (`v1.91.9b`) Dynamic Rendering HUD with live feature toggling and RenderDoc In-App API (`F12`).
- [x] **HDR & Sky Atmosphere**: 16-bit HDR pipeline, 10-bit (`A2B10G10R10`) HDR10 output (`VK_EXT_hdr_metadata`), ACES/AgX/Khronos Neutral tone mapping, Dual-Kawase Bloom, and LUT-based physically based **Sky Atmosphere** (Hillaire 2020) with tiled 32³ Aerial Perspective.
- [x] **Software Rasterizer**: Compute Shader 64-bit atomic rasterizer (`shaderBufferInt64Atomics`, 256× sub-pixel Top-Left fixed-point edge equations) for sub-pixel/micro triangles.
- [x] **Hybrid Pipeline**: Dynamic per-meshlet switching between Hardware Mesh Shaders and Compute Software Rasterization (Nanite-style, `107.78 dB` PSNR, `--pipeline hybrid` / `--viz hybrid`).
- [x] **Asset Pipeline**: Custom binary `.cmesh` asset format (vertices, multi-LODs, meshlets, bounding cones, FNV-1a checksum, and local `32³` SDFs; `2.8 ms` warm load).
- [x] **SDF**: Per-mesh Signed Distance Field baking (`32³`, multi-threaded BVH) & Global 3-Clipmap SDF composition (`3 × 128×64×128 = 12 MB`, `InterlockedMin`, `--viz sdf`).
- [x] **SWRT**: Software Ray Tracing via Global SDF Sphere Tracing (soft penumbra shadows & multi-bounce GI rays).
- [x] **Hybrid Shadows**: Seamless blending of near-field `2048²` CSM (`< 26m`) + far/contact SDF ray-traced soft shadows (`> 48m`, `--shadow-mode csm|sdf|hybrid`).
- [x] **Radiance Cache**: World-space `16×8×16` 3D L1 SH irradiance probe cache (`2,048` probes, `128 KB`) + `64×32×64` Albedo Volume (`512 KB`) for Lumen-style multi-bounce Color Bleeding (`0.15 ms`, `--viz gi`).
- [x] **Denoising**: SVGF-style spatio-temporal filter chain (4-MRT demodulated GI/AO, 2×2 bilateral temporal reprojection with disocclusion rejection, variance-guided 3-level À-Trous wavelet filter; `2042×` Laplacian variance reduction, `--viz denoiser-split`).
- [ ] **RTX 40 Hardware RT**: `VK_KHR_ray_query`, Shader Execution Reordering (`VK_NV_ray_tracing_invocation_reorder` SER), and Opacity Micromaps (`VK_EXT_opacity_micromap` OMM).
- [ ] **Streaming & Optimization**: Render Graph automatic barriers, Async Compute overlap, Meshlet DAG streaming, and TaskGraph / LRU memory management.
- [ ] **DLSS 4**: Streamline SDK integration (SR + FG).

---

## 🚀 Getting Started

### Prerequisites
- **Compiler**: Visual Studio 2022 (MSVC C++20) or LLVM-MinGW Clang (C++20) + Ninja
- **Vulkan SDK**: 1.3+ (includes `dxc`, `spirv-val`, SDL2, GLM; `VULKAN_SDK` environment variable set)
- **CMake**: 3.25+

### Build (Visual Studio 2022 / MSVC)
```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

### Build (Clang + Ninja)
```powershell
cmake -B build-clang-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++
cmake --build build-clang-release -j
```

### Quick Launch
```powershell
# Interactive showcase (50k high-poly instances, Mesh Shaders + 64-Bit VisBuffer + 3-Cascade CSM + ImGui HUD)
.\build-clang-release\VulkanRenderer.exe --width 1280 --height 720 --instances 50000 --high-poly --pipeline meshshader --render-path visbuffer
```

### Controls & CLI Flags
- **Camera**: `W/A/S/D` + `Q/E` + `LShift` (boost), Right Mouse Drag to look around
- **Hotkeys**: `1`–`7` Debug Visualizations (`Shaded` / `Phase` / `Hi-Z` / `Meshlets` / `VisBuffer` / `Cascades` / `LOD`), `M` Mesh Shaders, `V` VisBuffer, `L` Shadows, `H` HUD, `[`/`]` Hi-Z Mip, `F` Freeze Culling, `F12` RenderDoc Capture, `ESC` Quit
- **Key CLI Flags**: `--width`, `--height`, `--frames`, `--instances`, `--camera overview|street|occluder|closeup|side`, `--pipeline indirect|meshshader`, `--render-path forward|visbuffer`, `--high-poly`, `--descriptor-mode=buffer|set`, `--viz shaded|phase|hiz|meshlets|visbuffer|cascades|lod`, `--hud` / `--no-hud`, `--headless` / `--show-window`, `--validation-sync`, `--screenshot <path.png>`, `--renderdoc-capture`
