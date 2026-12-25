# Cinder Renderer — Real-GPU Benchmarks

All measurements were recorded on **NVIDIA GeForce RTX 4070 Ti SUPER** (`1280×720`, Release build, `VK_EXT_descriptor_buffer`, `vkCmdWriteTimestamp2` averaged over 58 steady-state frames out of 60).

---

## 1. Two-Phase Hi-Z GPU-Driven Scaling (Mesh-Batched Indirect, Fused 5-Mip LDS Hi-Z, Indirect Post-HiZ Skip)

### 10,000 Instances
| Camera | Two-Phase Hi-Z | Frustum Passed | Total Drawn | Occlusion Culled | DrawCalls | FrameTotal (ms) | Phase1Cull | Phase1Draw | MidHiZ | Phase2Cull | Phase2Draw | PostHiZ | Speedup vs OFF |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `occluder` | **ON** | 4,699 | 11 | 4,688 (99.8%) | **3** | **0.109** | 0.012 | 0.053 | 0.022 | 0.008 | 0.002 | 0.006 | **2.12×** |
| `occluder` | OFF | 4,699 | 4,699 | 0 (0.0%) | 5 | 0.231 | 0.013 | 0.215 | — | — | — | — | 1.00× |
| `street` | **ON** | 6,499 | 679 | 5,820 (89.6%) | **5** | **0.127** | 0.013 | 0.068 | 0.023 | 0.008 | 0.002 | 0.006 | **1.96×** |
| `street` | OFF | 6,499 | 6,499 | 0 (0.0%) | 5 | 0.249 | 0.012 | 0.223 | — | — | — | — | 1.00× |
| `overview` | **ON** | 5,799 | 3,621 | 2,178 (37.6%) | **5** | **0.198** | 0.014 | 0.131 | 0.023 | 0.016 | 0.002 | 0.006 | **1.18×** |
| `overview` | OFF | 5,799 | 5,799 | 0 (0.0%) | 5 | 0.234 | 0.012 | 0.219 | — | — | — | — | 1.00× |

### 50,000 Instances
| Camera | Two-Phase Hi-Z | Frustum Passed | Total Drawn | Occlusion Culled | DrawCalls | FrameTotal (ms) | Phase1Cull | Phase1Draw | MidHiZ | Phase2Cull | Phase2Draw | PostHiZ | Speedup vs OFF |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `occluder` | **ON** | 22,067 | 11 | 22,056 (100.0%) | **3** | **0.115** | 0.015 | 0.055 | 0.023 | 0.009 | 0.002 | 0.006 | **7.42×** |
| `occluder` | OFF | 22,067 | 22,067 | 0 (0.0%) | 5 | 0.853 | 0.024 | 0.825 | — | — | — | — | 1.00× |
| `street` | **ON** | 29,320 | 2,994 | 26,326 (89.8%) | **5** | **0.131** | 0.015 | 0.071 | 0.022 | 0.009 | 0.002 | 0.006 | **6.69×** |
| `street` | OFF | 29,320 | 29,320 | 0 (0.0%) | 5 | 0.877 | 0.019 | 0.855 | — | — | — | — | 1.00× |
| `overview` | **ON** | 22,657 | 7,869 | 14,788 (65.3%) | **5** | **0.313** | 0.017 | 0.248 | 0.025 | 0.009 | 0.002 | 0.006 | **2.70×** |
| `overview` | OFF | 22,657 | 22,657 | 0 (0.0%) | 5 | 0.846 | 0.016 | 0.820 | — | — | — | — | 1.00× |

### 100,000 Instances
| Camera | Two-Phase Hi-Z | Frustum Passed | Total Drawn | Occlusion Culled | DrawCalls | FrameTotal (ms) | Phase1Cull | Phase1Draw | MidHiZ | Phase2Cull | Phase2Draw | PostHiZ | Speedup vs OFF |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `occluder` | **ON** | 38,923 | 11 | 38,912 (100.0%) | **3** | **0.114** | 0.015 | 0.054 | 0.022 | 0.009 | 0.002 | 0.006 | **14.95×** |
| `occluder` | OFF | 38,923 | 38,923 | 0 (0.0%) | 5 | 1.704 | 0.022 | 1.678 | — | — | — | — | 1.00× |
| `street` | **ON** | 47,713 | 3,030 | 44,683 (93.6%) | **3** | **0.139** | 0.016 | 0.077 | 0.022 | 0.010 | 0.002 | 0.007 | **12.99×** |
| `street` | OFF | 47,713 | 47,713 | 0 (0.0%) | 5 | 1.805 | 0.025 | 1.756 | — | — | — | — | 1.00× |
| `overview` | **ON** | 40,143 | 11,500 | 28,643 (71.4%) | **5** | **0.474** | 0.017 | 0.405 | 0.022 | 0.016 | 0.002 | 0.006 | **3.67×** |
| `overview` | OFF | 40,143 | 40,143 | 0 (0.0%) | 5 | 1.740 | 0.050 | 1.681 | — | — | — | — | 1.00× |

---

## 2. Phase X Full-Stack Benchmarks (`--high-poly`, Mesh Shaders + 64-Bit VisBuffer + 3-Cascade `2048²` CSM + GPU Multi-LOD)

| Instances | Camera | Mode | ShadowCSM (ms) | Phase1Draw (ms) | VisBufferShade (ms) | FrameTotal (ms) | Speedup | `[LodStats]` (`L0 / L1 / L2 / L3`) |
|---:|---|---|---:|---:|---:|---:|---:|---|
| 10,000 | `overview` | **Multi-LOD + Shadow Opt ON** | **0.114** | **0.034** | 0.096 | **0.303** | **4.05×** | `9 / 9 / 98 / 3,513` |
| 10,000 | `overview` | Baseline (`--disable-lod --disable-shadow-subtexel`) | 0.812 | 0.252 | 0.098 | 1.227 | 1.00× | `3,621 / 0 / 0 / 0` |
| 10,000 | `street` | **Multi-LOD + Shadow Opt ON** | **0.115** | **0.022** | 0.099 | **0.297** | **3.41×** | `6 / 52 / 116 / 518` |
| 10,000 | `street` | Baseline (`--disable-lod --disable-shadow-subtexel`) | 0.733 | 0.028 | 0.101 | 1.014 | 1.00× | `679 / 0 / 0 / 0` |
| 50,000 | `overview` | **Multi-LOD + Shadow Opt ON** | **0.309** | **0.046** | 0.120 | **0.621** | **6.71×** | `14 / 74 / 164 / 7,652` |
| 50,000 | `overview` | Baseline (`--disable-lod --disable-shadow-subtexel`) | 3.457 | 0.462 | 0.118 | 4.169 | 1.00× | `7,869 / 0 / 0 / 0` |
| 50,000 | `street` | **Multi-LOD + Shadow Opt ON** | **0.255** | **0.025** | 0.103 | **0.521** | **6.09×** | `7 / 57 / 218 / 2,849` |
| 50,000 | `street` | Baseline (`--disable-lod --disable-shadow-subtexel`) | 2.891 | 0.067 | 0.105 | 3.173 | 1.00× | `2,994 / 0 / 0 / 0` |
| 100,000 | `overview` | **Multi-LOD + Shadow Opt ON** | **0.629** | **0.066** | 0.114 | **0.887** | **8.60×** | `14 / 83 / 174 / 11,230` |
| 100,000 | `overview` | Baseline (`--disable-lod --disable-shadow-subtexel`) | 6.678 | 0.705 | 0.115 | 7.624 | 1.00× | `11,499 / 0 / 0 / 0` |
| 100,000 | `street` | **Multi-LOD + Shadow Opt ON** | **0.376** | **0.104** | 0.103 | **0.671** | **8.36×** | `8 / 50 / 209 / 2,824` |
| 100,000 | `street` | Baseline (`--disable-lod --disable-shadow-subtexel`) | 5.341 | 0.053 | 0.104 | 5.611 | 1.00× | `3,028 / 0 / 0 / 0` |

---

## 3. Stage 13 — Linear HDR + Hillaire (2020) Sky Atmosphere + Dual-Kawase Bloom + HDR10

| Config (1280×720, Release, 58 Steady Frames) | Swapchain | SkyAtmosphere (ms) | PostProcess (ms) | Combined (ms) | FrameTotal (ms) |
|---|---|---:|---:|---:|---:|
| 10k High-Poly (MeshShader + VisBuffer + CSM + HUD + ACES) | `BGRA8_SRGB` | 0.027 | 0.052 | **0.079** | 0.673 |
| 10k Standard Sunset (MeshShader + VisBuffer + CSM + HUD + AgX) | `A2B10G10R10 HDR10` | 0.028 | 0.087 | **0.115** | 0.599 |
| 50k High-Poly (MeshShader + VisBuffer + CSM + HUD + AgX) | `BGRA8_SRGB` | 0.120 | 0.046 | 0.166 | 1.067 |

---

## 4. Stage 14 — Nanite-Style 64-Bit Atomic SW Rasterizer + HW/SW Hybrid Pipeline (`100,000` High-Poly Instances, `1280×720`, 58 Steady Frames)

> **Quality Gate (100% HW vs 79.5% SW, `249,388` SW tris)**: RGB **PSNR = `107.78 dB`** (`MSE = 0.000001`, `MaxAbsDiff = 1`).

| Scene / LOD | Pipeline | FrameTotal (ms) | Phase1Draw HW (ms) | SwRasterize (ms) | HybridResolve (ms) | Geometry Raster Total (ms) | HW / SW Meshlets (% SW) |
|---|---|---:|---:|---:|---:|---:|---|
| Overview / LOD ON | `meshshader` | 0.978 | 0.066 | — | — | 0.066 | `13,548 / 0 (0.0%)` |
| Overview / LOD ON | `hybrid` (16 px) | 0.983 | 0.053 | 0.039 | 0.014 | 0.106 | `4,165 / 9,383 (69.3%)` |
| Overview / LOD OFF (Micro-Tri) | `meshshader` | 3.964 | **0.623** | — | — | **0.623** | `125,948 / 0 (0.0%)` |
| Overview / LOD OFF (Micro-Tri) | `hybrid` (16 px) | **3.500** | 0.082 | 0.163 | 0.014 | **0.259 (2.41×)** | `12,347 / 113,601 (90.2%)` |
| Overview / LOD OFF (Micro-Tri) | `hybrid` (24 px) | 4.002 | 0.078 | 0.158 | 0.015 | **0.251 (2.48×)** | `9,839 / 116,109 (92.2%)` |
| Street / LOD OFF | `meshshader` | 1.984 | 0.045 | — | — | 0.045 | `9,697 / 0 (0.0%)` |
| Street / LOD OFF | `hybrid` (24 px) | **1.980** | 0.040 | 0.034 | 0.015 | 0.089 | `5,929 / 3,768 (38.9%)` |

---

## 5. Stage 15 — `.cmesh` Binary Asset Pipeline + Global 3-Clipmap SDF (`3 × 128×64×128 = 12 MB`)

| Metric | Debug (`build-clang`) | Release (`build-clang-release`) | Notes |
|---|---:|---:|---|
| `.cmesh` Cold Bake (5 high-poly meshes + 4 LODs + meshlets + `32³` SDF) | 413.86 ms | **39.99 ms** | Multi-threaded BVH + 6-ray parity sign |
| `.cmesh` Warm Load (5 meshes + FNV-1a verify) | 17.10 ms | **2.81 ms** | Zero `FMeshletBuilder` rebuild |
| Global SDF Cold Compose (10k high-poly, all 3 clipmaps) | 0.806 ms | — | `0.50m / 1.50m / 3.75m` voxels |
| Global SDF Cold Compose (100k high-poly, all 3 clipmaps) | — | **1.071 ms** | Sphere-box + sub-voxel GPU cull |
| Global SDF Steady-State Compose | **0.000 ms** | **0.000 ms** | Incremental snapped-origin dirty tracking |
| `--viz sdf` Sphere Tracing (100k, `1280×720`) | 0.565 ms | **0.579 ms** | 96-step trace + tetrahedron normal + 4-step AO |

---

## 6. Stage 16 — SWRT Soft Shadows + Hybrid CSM/SDF + 3D Radiance Cache L1 SH GI (`1280×720`, Hybrid High-Poly, 58 Steady Frames)

| Workload | `RadianceCache` (ms) | `ShadowCSM` (ms) | `VisBufferShade` (ms) | `FrameTotal` (ms) | Global SDF Cold / Steady |
|---|---:|---:|---:|---:|---|
| 10k high-poly (`street`) | **0.150** | 0.130 | 0.193 | **1.001** | 0.429 ms / 0.000 ms |
| 10k high-poly (`overview`) | **0.160** | 0.109 | 0.386 | **1.581** | 0.557 ms / 0.000 ms |
| 50k high-poly (`street`) | **0.165** | 0.634 | 0.205 | **1.548** | 1.521 ms / 0.000 ms |
| 50k high-poly (`overview`) | **0.178** | 0.633 | 0.352 | **1.746** | 1.348 ms / 0.000 ms |

---

## 7. Stage 17 — SVGF Spatio-Temporal Denoiser (`1280×720`, Hybrid High-Poly, 58 Steady Frames)

> **Quality Gate (`street` flat floor ROI `[260..540, 500..680]`)**: Mean Luma `0.2851 → 0.2891`, Laplacian Variance **`2042.90×` reduction**, High-Freq Variance **`694.81×` reduction**.

| Workload | `Denoiser` (ms) | `VisBufferShade` (ms) | `RadianceCache` (ms) | `ShadowCSM` (ms) | `FrameTotal` (ms) |
|---|---:|---:|---:|---:|---:|
| 10k high-poly (`street`) | **0.754** | 0.255 | 0.153 | 0.135 | **1.915** |
| 50k high-poly (`street`) | **0.840** | 0.269 | 0.163 | 0.651 | **2.208** |

---

## 8. Stage 18 — Slang (`2025.17.2`) + `VK_EXT_graphics_pipeline_library` (GPL) Modular PSO Linking

> **Pixel Equivalence Gates**: `HLSL Monolithic` vs `HLSL GPL` = **`∞ dB` (bit-exact)** | `HLSL GPL` vs `Slang GPL` = **`85.60 dB` (`MaxAbsDiff = 2`)**.

| Mode / Cache State | `MonolithicAvgMs` | `GplColdBuildMs` | `GplIncrementalLinkMs` | Link Speedup | Shared Libs / Linked PSOs |
|---|---:|---:|---:|---:|---|
| Debug `--validation-sync` (cold driver) | 172.066 | 96.111 | **0.063** | **2,739.91×** | `22 (VI:1/Pre:8/Frag:8/FO:5)` / `8` |
| Debug `--validation-sync` (warm driver, Slang) | 3.538 | 2.945 | **0.021** | **171.73×** | `22 (VI:1/Pre:8/Frag:8/FO:5)` / `8` |
| Release (warm driver, Slang Forward) | 0.621 | 0.566 | **0.005** | **124.24×** | `22 (VI:1/Pre:8/Frag:8/FO:5)` / `8` |
| Release (warm driver, Slang Hybrid) | 0.585 | 0.568 | **0.005** | **110.34×** | `22 (VI:1/Pre:8/Frag:8/FO:5)` / `8` |

---

## 9. Stage 19 — RTX 40 Hardware RayQuery (`SER` + `OMM`) + `FRenderGraph` + Async Compute Overlap (`1280×720`, 58 Steady Frames)

> **Hardware Probe**: `RayQuery=Yes | SER=Yes (hint=REORDER) | OMM=Yes` | Zero-copy BLAS/TLAS: `5 BLAS + 10k TLAS = 3.26 MB (7.65 ms)` / `50k TLAS = 14.76 MB (6.32 ms)`.
> **`FRenderGraph`**: `Passes=5, Barriers=6, Elided=3` (`DepthTexture` read-only barriers eliminated automatically).

### A. Shadow Mode Comparison (`10k` High-Poly, Hybrid VisBuffer + GI + SVGF)
| Camera | Shadow Mode | `FrameTotal` (ms) | `ShadowCSM` (ms) | `RtRayQuery` (ms) | `VisBufferShade` (ms) | `Denoiser` (ms) |
|---|---|---:|---:|---:|---:|---:|
| `overview` | `csm` | 1.270 | 0.111 | — | 0.171 | 0.460 |
| `overview` | `sdf` | 1.373 | — | — | 0.442 | 0.388 |
| `overview` | `hybrid` | 1.726 | 0.108 | — | 0.453 | 0.452 |
| `overview` | **`rt` (RTX 40)** | **1.175 (851 FPS)** | *(skipped)* | **0.184** | **0.123** | 0.464 |
| `side` | `csm` | 1.280 | 0.111 | — | 0.196 | 0.503 |
| `side` | `sdf` | 2.048 | — | — | 0.481 | 0.625 |
| `side` | `hybrid` | 1.903 | 0.107 | — | 0.338 | 0.772 |
| `side` | **`rt` (RTX 40)** | **1.438 (695 FPS)** | *(skipped)* | **0.080** | **0.137** | 0.549 |

### B. Async Compute Queue Family 2 Overlap (`50k` High-Poly, `OffloadedFrames=59/60`)
| Camera | Shadow Mode | Async OFF (ms) | Async ON (ms) | Delta (ms) | FPS Gain |
|---|---|---:|---:|---:|---:|
| `overview` | `rt` | 1.585 | **1.429** | **-0.156** | **+10.9%** |
| `overview` | `hybrid` | 2.277 | **2.190** | **-0.087** | **+4.0%** |
| `street` | `rt` | 1.525 | **1.465** | **-0.060** | **+4.1%** |
| `street` | `hybrid` | 2.141 | **1.955** | **-0.186** | **+9.5%** |
