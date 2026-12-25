cmake_minimum_required(VERSION 3.25)

# ==============================================================================
# 1. 项目基础配置
# ==============================================================================
project(VulkanRenderer CXX)

if(MSVC)
    add_compile_options("/utf-8")
    add_compile_options("/validate-charset") # 额外加这个，验证字符集
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED True)
set(CMAKE_CXX_EXTENSIONS OFF)

# ==============================================================================
# 2. 变量定义 (统一管理路径)
# ==============================================================================
set(SHADER_OUTPUT_DIR "${CMAKE_BINARY_DIR}/Shaders")

# ==============================================================================
# 3. 寻找依赖环境
# ==============================================================================
find_package(Vulkan REQUIRED)

if(NOT DEFINED ENV{VULKAN_SDK})
    message(FATAL_ERROR "VULKAN_SDK environment variable is not set.")
endif()

file(TO_CMAKE_PATH "$ENV{VULKAN_SDK}" VULKAN_SDK_PATH)

# DXC 编译器
find_program(DXC_EXECUTABLE dxc
    HINTS "${VULKAN_SDK_PATH}/Bin"
    DOC "Path to DirectX Shader Compiler"
)
if(NOT DXC_EXECUTABLE)
    message(FATAL_ERROR "Could not find dxc.exe!")
endif()

# SPIR-V 验证器
find_program(SPIRV_VAL_EXECUTABLE spirv-val
    HINTS "${VULKAN_SDK_PATH}/Bin"
    DOC "Path to SPIR-V Validator"
)
if(NOT SPIRV_VAL_EXECUTABLE)
    message(FATAL_ERROR "Could not find spirv-val.exe!")
endif()

# Slang 编译器 (可选：存在时自动编译 shaders/slang/ 模块化着色器并验证 SPIR-V 1.6)
find_program(SLANGC_EXECUTABLE slangc
    HINTS "${VULKAN_SDK_PATH}/Bin"
    DOC "Path to Slang Shader Compiler"
)
if(SLANGC_EXECUTABLE)
    message(STATUS "Found Slang compiler: ${SLANGC_EXECUTABLE}")
else()
    message(WARNING "Could not find slangc! Skipping Slang shader compilation (HLSL toolchain remains fully functional).")
endif()

# ==============================================================================
# 4. 预处理 (创建文件夹)
# ==============================================================================
file(MAKE_DIRECTORY ${SHADER_OUTPUT_DIR})

# ==============================================================================
# 5. 函数定义
# ==============================================================================
function(compile_shader SHADER_SOURCE PROFILE ENTRY_POINT OUTPUT_FILENAME)
    # 拼接完整输出路径
    set(FULL_OUTPUT_PATH "${SHADER_OUTPUT_DIR}/${OUTPUT_FILENAME}")
    set(EXTRA_DXC_ARGS ${ARGN})

    add_custom_command(
        OUTPUT ${FULL_OUTPUT_PATH}
        COMMAND ${DXC_EXECUTABLE} -T ${PROFILE} -E ${ENTRY_POINT} -spirv -fspv-target-env=vulkan1.3 ${EXTRA_DXC_ARGS} -Fo ${FULL_OUTPUT_PATH} ${CMAKE_CURRENT_SOURCE_DIR}/${SHADER_SOURCE}
        COMMAND ${SPIRV_VAL_EXECUTABLE} --target-env vulkan1.3 ${FULL_OUTPUT_PATH}
        MAIN_DEPENDENCY ${CMAKE_CURRENT_SOURCE_DIR}/${SHADER_SOURCE}
        DEPENDS
            ${CMAKE_CURRENT_SOURCE_DIR}/shaders/RadianceCacheCommon.hlsli
            ${CMAKE_CURRENT_SOURCE_DIR}/shaders/SdfCommon.hlsli
            ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ShadowCommon.hlsli
            ${CMAKE_CURRENT_SOURCE_DIR}/shaders/SkyAtmosphereCommon.hlsli
            ${CMAKE_CURRENT_SOURCE_DIR}/shaders/ToneMapping.hlsli
        COMMENT "Compiling & Validating HLSL: ${SHADER_SOURCE} -> ${OUTPUT_FILENAME}"
    )

    # 将生成的完整路径添加到列表
    list(APPEND ALL_GENERATED_SPV_FILES ${FULL_OUTPUT_PATH})
    set(ALL_GENERATED_SPV_FILES ${ALL_GENERATED_SPV_FILES} PARENT_SCOPE)
endfunction()

function(compile_slang_shader SHADER_SOURCE STAGE ENTRY_POINT OUTPUT_FILENAME)
    if(NOT SLANGC_EXECUTABLE)
        return()
    endif()

    set(FULL_SRC "${CMAKE_CURRENT_SOURCE_DIR}/${SHADER_SOURCE}")
    set(FULL_OUTPUT_PATH "${SHADER_OUTPUT_DIR}/${OUTPUT_FILENAME}")

    add_custom_command(
        OUTPUT ${FULL_OUTPUT_PATH}
        COMMAND ${SLANGC_EXECUTABLE} ${FULL_SRC}
            -I "${CMAKE_CURRENT_SOURCE_DIR}/shaders/slang"
            -target spirv
            -profile sm_6_6
            -capability spirv_1_6
            -emit-spirv-directly
            -fvk-use-scalar-layout
            -fvk-use-entrypoint-name
            -entry ${ENTRY_POINT}
            -stage ${STAGE}
            -o ${FULL_OUTPUT_PATH}
        COMMAND ${SPIRV_VAL_EXECUTABLE} --target-env vulkan1.3 ${FULL_OUTPUT_PATH}
        MAIN_DEPENDENCY ${FULL_SRC}
        DEPENDS
            ${CMAKE_CURRENT_SOURCE_DIR}/shaders/slang/CinderInterfaces.slang
            ${CMAKE_CURRENT_SOURCE_DIR}/shaders/slang/ToneMapping.slang
        COMMENT "Compiling & Validating Slang: ${SHADER_SOURCE} (${STAGE}:${ENTRY_POINT}) -> ${OUTPUT_FILENAME}"
    )

    list(APPEND ALL_GENERATED_SPV_FILES ${FULL_OUTPUT_PATH})
    set(ALL_GENERATED_SPV_FILES ${ALL_GENERATED_SPV_FILES} PARENT_SCOPE)
endfunction()

# ==============================================================================
# 6. Shader 编译任务定义
# ==============================================================================
compile_shader("shaders/Triangle.hlsl"    "vs_6_0" "VSMain" "Triangle.vert.spv")
compile_shader("shaders/Triangle.hlsl"    "ps_6_0" "PSMain" "Triangle.frag.spv")
compile_shader("shaders/BdaMesh.hlsl"     "vs_6_6" "VSMain" "BdaMesh.vert.spv")
compile_shader("shaders/BdaMesh.hlsl"     "ps_6_6" "PSMain" "BdaMesh.frag.spv")
compile_shader("shaders/BindlessPbr.hlsl"  "vs_6_6" "VSMain"       "BindlessPbr.vert.spv")
compile_shader("shaders/BindlessPbr.hlsl"  "ps_6_6" "PSMain"       "BindlessPbr.frag.spv" -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/FrustumCull.hlsl"  "cs_6_6" "CSMain"       "FrustumCull.comp.spv")
compile_shader("shaders/HiZBuild.hlsl"          "cs_6_6" "CSMain"          "HiZBuild.comp.spv")
compile_shader("shaders/HiZBuild.hlsl"          "cs_6_6" "CSMainFused"     "HiZBuildFused.comp.spv")
compile_shader("shaders/MeshBatchHelpers.hlsl"  "cs_6_6" "CSPrepareFrame"  "PrepareFrame.comp.spv")
compile_shader("shaders/MeshBatchHelpers.hlsl"  "cs_6_6" "CSCompactPhase1" "CompactPhase1.comp.spv")
compile_shader("shaders/MeshBatchHelpers.hlsl"  "cs_6_6" "CSCompactPhase2" "CompactPhase2.comp.spv")
compile_shader("shaders/TwoPhaseCull.hlsl"      "cs_6_6" "CSMainPhase1"    "TwoPhaseCullPhase1.comp.spv")
compile_shader("shaders/TwoPhaseCull.hlsl"      "cs_6_6" "CSMainPhase2"    "TwoPhaseCullPhase2.comp.spv")
compile_shader("shaders/HiZDebug.hlsl"     "vs_6_6" "VSMain"       "HiZDebug.vert.spv")
compile_shader("shaders/HiZDebug.hlsl"     "ps_6_6" "PSMain"       "HiZDebug.frag.spv")
compile_shader("shaders/MeshletPbr.hlsl"   "as_6_6" "ASMain"       "MeshletPbr.task.spv" -fspv-extension=SPV_EXT_mesh_shader -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/MeshletPbr.hlsl"   "ms_6_6" "MSMain"       "MeshletPbr.mesh.spv" -fspv-extension=SPV_EXT_mesh_shader -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/MeshletPbr.hlsl"   "ps_6_6" "PSMain"       "MeshletPbr.frag.spv" -fspv-extension=SPV_EXT_mesh_shader -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/VisBufferWriteIndirect.hlsl" "vs_6_6" "VSMain" "VisBufferWriteIndirect.vert.spv")
compile_shader("shaders/VisBufferWriteIndirect.hlsl" "ps_6_6" "PSMain" "VisBufferWriteIndirect.frag.spv")
compile_shader("shaders/VisBufferWriteMeshlet.hlsl"  "ms_6_6" "MSMain" "VisBufferWriteMeshlet.mesh.spv" -fspv-extension=SPV_EXT_mesh_shader -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/VisBufferWriteMeshlet.hlsl"  "ps_6_6" "PSMain" "VisBufferWriteMeshlet.frag.spv" -fspv-extension=SPV_EXT_mesh_shader -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/VisBufferShade.hlsl"         "vs_6_6" "VSMain" "VisBufferShade.vert.spv")
compile_shader("shaders/VisBufferShade.hlsl"         "ps_6_6" "PSMain" "VisBufferShade.frag.spv" -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/SwRasterize.hlsl"            "cs_6_6" "CSClearSwVisBuffer" "SwRasterClear.comp.spv" -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/SwRasterize.hlsl"            "cs_6_6" "CSMain"             "SwRasterize.comp.spv"   -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/HybridResolve.hlsl"          "vs_6_6" "VSMain"             "HybridResolve.vert.spv")
compile_shader("shaders/HybridResolve.hlsl"          "ps_6_6" "PSMain"             "HybridResolve.frag.spv" -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/ShadowCull.hlsl"             "cs_6_6" "CSPrepareShadow" "ShadowPrepare.comp.spv")
compile_shader("shaders/ShadowCull.hlsl"             "cs_6_6" "CSCullShadow"    "ShadowCull.comp.spv")
compile_shader("shaders/ShadowCull.hlsl"             "cs_6_6" "CSCompactShadow" "ShadowCompact.comp.spv")
compile_shader("shaders/ShadowDepth.hlsl"            "vs_6_6" "VSMain"          "ShadowDepth.vert.spv")
compile_shader("shaders/SkyAtmosphere.hlsl"          "cs_6_6" "CSTransmittanceLUT"     "SkyTransmittanceLUT.comp.spv")
compile_shader("shaders/SkyAtmosphere.hlsl"          "cs_6_6" "CSMultiScatteringLUT"   "SkyMultiScatteringLUT.comp.spv")
compile_shader("shaders/SkyAtmosphere.hlsl"          "cs_6_6" "CSSkyViewLUT"           "SkyViewLUT.comp.spv")
compile_shader("shaders/SkyAtmosphere.hlsl"          "cs_6_6" "CSAerialPerspectiveLUT" "SkyAerialPerspectiveLUT.comp.spv")
compile_shader("shaders/SkyAtmosphere.hlsl"          "cs_6_6" "CSSkyAerialComposite"   "SkyAerialComposite.comp.spv")
compile_shader("shaders/PostProcessBloom.hlsl"       "cs_6_6" "CSBloomDownsample"      "PostProcessBloomDownsample.comp.spv")
compile_shader("shaders/PostProcessBloom.hlsl"       "cs_6_6" "CSBloomUpsample"        "PostProcessBloomUpsample.comp.spv")
compile_shader("shaders/PostProcessToneMap.hlsl"     "vs_6_6" "VSMain"                 "PostProcessToneMap.vert.spv")
compile_shader("shaders/PostProcessToneMap.hlsl"     "ps_6_6" "PSMain"                 "PostProcessToneMap.frag.spv")
compile_shader("shaders/GlobalSdf.hlsl"              "cs_6_6" "CSClearClipmap"          "GlobalSdfClear.comp.spv" -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/GlobalSdf.hlsl"              "cs_6_6" "CSCullClipmapInstances"  "GlobalSdfCull.comp.spv"  -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/GlobalSdf.hlsl"              "cs_6_6" "CSSplatClipmapInstances" "GlobalSdfSplat.comp.spv" -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/SdfDebug.hlsl"               "vs_6_6" "VSMain"                  "SdfDebug.vert.spv")
compile_shader("shaders/SdfDebug.hlsl"               "ps_6_6" "PSMain"                  "SdfDebug.frag.spv"       -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/RadianceCache.hlsl"          "cs_6_6" "CSUpdateRadianceCache"   "RadianceCacheUpdate.comp.spv" -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/Denoiser.hlsl"               "cs_6_6" "CSTemporalAccumulate"    "DenoiserTemporal.comp.spv"    -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/Denoiser.hlsl"               "cs_6_6" "CSATrousFilter"          "DenoiserATrous.comp.spv"      -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/Denoiser.hlsl"               "cs_6_6" "CSDenoiserComposite"     "DenoiserComposite.comp.spv"   -fspv-extension=SPV_EXT_descriptor_indexing -fspv-extension=SPV_KHR_physical_storage_buffer)
compile_shader("shaders/HardwareRayQuery.hlsl"       "cs_6_6" "CSRayQueryShadowAo"      "RayQueryShadowAo.comp.spv"    -fspv-extension=SPV_KHR_ray_query -fspv-extension=SPV_KHR_physical_storage_buffer)

# Stage 18: Slang 模块化接口与 ParameterBlock 着色器编译任务 (slangc + spirv-val vulkan1.3)
compile_slang_shader("shaders/slang/PostProcessToneMap.slang"   "vertex"   "VSMain" "PostProcessToneMap.slang.vert.spv")
compile_slang_shader("shaders/slang/PostProcessToneMap.slang"   "fragment" "PSMain" "PostProcessToneMap.slang.frag.spv")
compile_slang_shader("shaders/slang/BindlessPbr.slang"          "vertex"   "VSMain" "BindlessPbr.slang.vert.spv")
compile_slang_shader("shaders/slang/BindlessPbr.slang"          "fragment" "PSMain" "BindlessPbr.slang.frag.spv")
compile_slang_shader("shaders/slang/ParameterBlockSample.slang" "compute"  "CSMain" "ParameterBlockSample.comp.spv")

# Target 管理 Shader 任务
add_custom_target(CompileShaders ALL DEPENDS ${ALL_GENERATED_SPV_FILES})

# ==============================================================================
# 7. Core 模块
# ==============================================================================
add_library(CinderCore STATIC
    src/Core/Utils.h
    src/Core/CoreMinimal.h
    src/Core/Macro.h
    src/Core/Config.h
    src/Core/ImageWriter.h
    src/Core/RenderDocCapture.cpp
    src/Core/RenderDocCapture.h
)
target_include_directories(CinderCore PUBLIC src)
target_include_directories(CinderCore SYSTEM PUBLIC "${VULKAN_SDK_PATH}/Include")
target_compile_definitions(CinderCore PUBLIC
    NOMINMAX
    GLM_FORCE_DEPTH_ZERO_TO_ONE
    GLM_FORCE_RADIANS
    GLM_ENABLE_EXPERIMENTAL
    "SHADER_ROOT=\"${SHADER_OUTPUT_DIR}\""
)
if(NOT MSVC)
    target_compile_options(CinderCore PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

# ==============================================================================
# 8. RHI 抽象层与轻量 RenderGraph
# ==============================================================================
add_library(CinderRHI STATIC
    src/RHI/DynamicRHI.h
    src/RHI/GpuPtr.h
    src/RHI/RenderGraph.cpp
    src/RHI/RenderGraph.h
    src/RHI/RHIDefinitions.h
    src/RHI/RHICommandList.h
    src/RHI/RHIDevice.h
    src/RHI/RHIResources.h
    src/RHI/RHISwapchain.h
)
target_link_libraries(CinderRHI PUBLIC CinderCore)
target_include_directories(CinderRHI PUBLIC src)
if(NOT MSVC)
    target_compile_options(CinderRHI PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

# ==============================================================================
# 9. Vulkan RHI 实现
# ==============================================================================
add_library(CinderVulkanRHI STATIC
    src/RHI/Vulkan/VulkanBindlessManager.cpp
    src/RHI/Vulkan/VulkanBindlessManager.h
    src/RHI/Vulkan/VulkanBuffer.h
    src/RHI/Vulkan/VulkanCommandBuffer.cpp
    src/RHI/Vulkan/VulkanCommandBuffer.h
    src/RHI/Vulkan/VulkanCommon.h
    src/RHI/Vulkan/VulkanDevice.cpp
    src/RHI/Vulkan/VulkanDevice.h
    src/RHI/Vulkan/VulkanGplCache.cpp
    src/RHI/Vulkan/VulkanGplCache.h
    src/RHI/Vulkan/VulkanHandle.h
    src/RHI/Vulkan/VulkanPipeline.h
    src/RHI/Vulkan/VulkanProfiler.cpp
    src/RHI/Vulkan/VulkanProfiler.h
    src/RHI/Vulkan/VulkanQueue.cpp
    src/RHI/Vulkan/VulkanQueue.h
    src/RHI/Vulkan/VulkanSampler.h
    src/RHI/Vulkan/VulkanSwapchain.cpp
    src/RHI/Vulkan/VulkanSwapchain.h
    src/RHI/Vulkan/VulkanTexture.h
)
target_link_libraries(CinderVulkanRHI PUBLIC CinderRHI PRIVATE Vulkan::Vulkan)
target_include_directories(CinderVulkanRHI PUBLIC src)
target_include_directories(CinderVulkanRHI SYSTEM PRIVATE src/ThirdParty/VMA)
target_precompile_headers(CinderVulkanRHI PRIVATE
    src/Core/CoreMinimal.h
    src/RHI/Vulkan/VulkanCommon.h
)
target_compile_definitions(CinderVulkanRHI PRIVATE VK_USE_PLATFORM_WIN32_KHR)
if(NOT MSVC)
    target_compile_options(CinderVulkanRHI PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

# ==============================================================================
# 10. Scene 模块 (几何池、程序化网格、Reverse-Z 相机)
# ==============================================================================
add_library(CinderScene STATIC
    src/Scene/BinaryMeshAsset.cpp
    src/Scene/BinaryMeshAsset.h
    src/Scene/Camera.cpp
    src/Scene/Camera.h
    src/Scene/CascadedShadowMap.cpp
    src/Scene/CascadedShadowMap.h
    src/Scene/GeometryPool.cpp
    src/Scene/GeometryPool.h
    src/Scene/GlobalSdfClipmap.cpp
    src/Scene/GlobalSdfClipmap.h
    src/Scene/GpuScene.cpp
    src/Scene/GpuScene.h
    src/Scene/HiZPyramid.cpp
    src/Scene/HiZPyramid.h
    src/Scene/Material.cpp
    src/Scene/Material.h
    src/Scene/Mesh.cpp
    src/Scene/Mesh.h
    src/Scene/MeshletBuilder.cpp
    src/Scene/MeshletBuilder.h
    src/Scene/PostProcess.cpp
    src/Scene/PostProcess.h
    src/Scene/RadianceCache.cpp
    src/Scene/RadianceCache.h
    src/Scene/RayTracingScene.cpp
    src/Scene/RayTracingScene.h
    src/Scene/SceneBuilder.cpp
    src/Scene/SceneBuilder.h
    src/Scene/SkyAtmosphere.cpp
    src/Scene/SkyAtmosphere.h
    src/Scene/SpatioTemporalDenoiser.cpp
    src/Scene/SpatioTemporalDenoiser.h
    src/Scene/TextureGenerator.cpp
    src/Scene/TextureGenerator.h
)
target_link_libraries(CinderScene PUBLIC CinderRHI PRIVATE CinderVulkanRHI Vulkan::Vulkan)
target_include_directories(CinderScene PUBLIC src)
target_include_directories(CinderScene SYSTEM PRIVATE src/ThirdParty/VMA)
if(NOT MSVC)
    target_compile_options(CinderScene PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

# ==============================================================================
# 11. 第三方 Dear ImGui (v1.91.9b 离线内置 STATIC 库)
# ==============================================================================
add_library(CinderImGui STATIC
    src/ThirdParty/ImGui/imgui.cpp
    src/ThirdParty/ImGui/imgui_draw.cpp
    src/ThirdParty/ImGui/imgui_tables.cpp
    src/ThirdParty/ImGui/imgui_widgets.cpp
    src/ThirdParty/ImGui/backends/imgui_impl_sdl2.cpp
    src/ThirdParty/ImGui/backends/imgui_impl_vulkan.cpp
)
target_include_directories(CinderImGui SYSTEM PUBLIC
    src/ThirdParty/ImGui
    src/ThirdParty/ImGui/backends
    "${VULKAN_SDK_PATH}/Include"
)
target_include_directories(CinderImGui SYSTEM PRIVATE
    "${VULKAN_SDK_PATH}/Include/SDL2"
)
target_link_libraries(CinderImGui PRIVATE Vulkan::Vulkan)
target_compile_definitions(CinderImGui PRIVATE NOMINMAX)
if(MSVC)
    target_compile_options(CinderImGui PRIVATE /W0)
else()
    target_compile_options(CinderImGui PRIVATE -w)
endif()

# ==============================================================================
# 12. 主程序
# ==============================================================================
add_executable(${PROJECT_NAME}
    src/main.cpp
    src/Application/Application.cpp
    src/Application/Window.cpp
    src/UI/DebugHud.cpp
)
add_dependencies(${PROJECT_NAME} CompileShaders)
target_include_directories(${PROJECT_NAME} PRIVATE src)
target_link_libraries(${PROJECT_NAME} PRIVATE
    CinderScene
    CinderVulkanRHI
    CinderRHI
    CinderImGui
    "${VULKAN_SDK_PATH}/Lib/SDL2.lib"
)
if(MSVC)
    target_link_libraries(${PROJECT_NAME} PRIVATE
        "${VULKAN_SDK_PATH}/Lib/SDL2main.lib"
    )
else()
    target_compile_definitions(${PROJECT_NAME} PRIVATE SDL_MAIN_HANDLED)
    target_compile_options(${PROJECT_NAME} PRIVATE -Wall -Wextra -Wno-unused-parameter)
    if(MINGW)
        target_link_options(${PROJECT_NAME} PRIVATE -static-libstdc++ -static-libgcc)
    endif()
endif()

target_precompile_headers(${PROJECT_NAME} PRIVATE
    src/Core/CoreMinimal.h
)

# 复制 SDL2.dll 到可执行文件输出目录
add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${VULKAN_SDK_PATH}/Bin/SDL2.dll"
        "$<TARGET_FILE_DIR:${PROJECT_NAME}>/SDL2.dll"
    COMMENT "Copying SDL2.dll to output directory"
)
