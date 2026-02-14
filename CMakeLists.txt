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

# ==============================================================================
# 2. 变量定义 (统一管理路径)
# ==============================================================================
set(SHADER_OUTPUT_DIR "${CMAKE_BINARY_DIR}/Shaders")

# ==============================================================================
# 3. 寻找依赖环境
# ==============================================================================
find_package(Vulkan REQUIRED)

if (NOT DEFINED ENV{VULKAN_SDK})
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

    add_custom_command(
        OUTPUT ${FULL_OUTPUT_PATH}
        # 【关键】使用 -Fo 指定完整路径
        COMMAND ${DXC_EXECUTABLE} -T ${PROFILE} -E ${ENTRY_POINT} -Fo ${FULL_OUTPUT_PATH} ${CMAKE_CURRENT_SOURCE_DIR}/${SHADER_SOURCE} -spirv
        MAIN_DEPENDENCY ${CMAKE_CURRENT_SOURCE_DIR}/${SHADER_SOURCE}
        COMMENT "Compiling HLSL: ${SHADER_SOURCE} -> ${OUTPUT_FILENAME}"
    )

    # 将生成的完整路径添加到列表
    list(APPEND ALL_GENERATED_SPV_FILES ${FULL_OUTPUT_PATH})
    set(ALL_GENERATED_SPV_FILES ${ALL_GENERATED_SPV_FILES} PARENT_SCOPE)
endfunction()

# ==============================================================================
# 6. Shader 编译任务定义
# ==============================================================================
compile_shader("Shaders/Triangle.hlsl" "vs_6_0" "VSMain" "Triangle.vert.spv")
compile_shader("Shaders/Triangle.hlsl" "ps_6_0" "PSMain" "Triangle.frag.spv")

# Target 管理 Shader 任务
add_custom_target(CompileShaders ALL DEPENDS ${ALL_GENERATED_SPV_FILES})

# Core
add_library(CinderCore INTERFACE
    src/Core/Utils.h
    src/Core/CoreMinimal.h
    src/Core/Macro.h
    src/Core/Config.h
)
target_include_directories(CinderCore INTERFACE src)
target_compile_definitions(CinderCore INTERFACE NOMINMAX)
target_compile_definitions(CinderCore INTERFACE
    "SHADER_ROOT=\"${SHADER_OUTPUT_DIR}\""
)

# RHI
add_library(CinderRHI INTERFACE
    src/RHI/DynamicRHI.h
    src/RHI/RHIDefinitions.h
    src/RHI/RHICommandList.h
    src/RHI/RHIDevice.h
    src/RHI/RHIResources.h
    src/RHI/RHIGlobals.h
    src/RHI/RHISwapchain.h
)
target_link_libraries(CinderRHI INTERFACE CinderCore)

# Vulkan RHI
add_library(CinderVulkanRHI STATIC
    src/RHI/Vulkan/IVulkanDynamicRHI.h
    src/RHI/Vulkan/VulkanBuffer.h
    src/RHI/Vulkan/VulkanCommandBuffer.cpp
    src/RHI/Vulkan/VulkanCommandBuffer.h
    src/RHI/Vulkan/VulkanCommon.h
    src/RHI/Vulkan/VulkanDevice.cpp
    src/RHI/Vulkan/VulkanDevice.h
    src/RHI/Vulkan/VulkanHandle.h
    src/RHI/Vulkan/VulkanPipeline.h
    src/RHI/Vulkan/VulkanQueue.cpp
    src/RHI/Vulkan/VulkanQueue.h
    src/RHI/Vulkan/VulkanSwapchain.cpp
    src/RHI/Vulkan/VulkanSwapchain.h
    src/RHI/Vulkan/VulkanTexture.h
)
target_link_libraries(CinderVulkanRHI PUBLIC CinderRHI PRIVATE Vulkan::Vulkan)
target_include_directories(CinderVulkanRHI PUBLIC src PRIVATE src/ThirdParty/VMA)
target_precompile_headers(CinderVulkanRHI PRIVATE
    src/Core/CoreMinimal.h
    src/RHI/Vulkan/VulkanCommon.h
)
target_compile_definitions(CinderVulkanRHI PRIVATE VK_USE_PLATFORM_WIN32_KHR)

# 主程序
add_executable(${PROJECT_NAME}
    src/main.cpp 
    src/Application/Application.cpp
    src/Application/Window.cpp
)
add_dependencies(${PROJECT_NAME} CompileShaders)
target_include_directories(${PROJECT_NAME} PRIVATE
    src
    "${VULKAN_SDK_PATH}/Include"
)
target_link_libraries(${PROJECT_NAME} PRIVATE 
    CinderVulkanRHI 
    CinderRHI 
    "${VULKAN_SDK_PATH}/Lib/SDL2.lib"
    "${VULKAN_SDK_PATH}/Lib/SDL2main.lib"
)
target_precompile_headers(${PROJECT_NAME} PRIVATE
    src/Core/CoreMinimal.h
)