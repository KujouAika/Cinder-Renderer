#pragma once
#include <cstdint>

// -----------------------------------------------------------------------------
// 1. 版本控制工具 (替代 VK_MAKE_VERSION)
// -----------------------------------------------------------------------------
// 采用与 Vulkan 相同的位布局 (Major 10b, Minor 10b, Patch 12b)，方便后续无缝转换
#define CA_MAKE_VERSION(major, minor, patch) \
    ((((uint32_t)(major)) << 22) | (((uint32_t)(minor)) << 12) | ((uint32_t)(patch)))

#define CA_GET_VERSION_MAJOR(version) ((uint32_t)(version) >> 22)
#define CA_GET_VERSION_MINOR(version) (((uint32_t)(version) >> 12) & 0x3ff)
#define CA_GET_VERSION_PATCH(version) ((uint32_t)(version) & 0xfff)

// -----------------------------------------------------------------------------
// 2. 引擎与应用标识
// -----------------------------------------------------------------------------
constexpr const char* APP_NAME = "Cinder Renderer";
constexpr uint32_t APP_VERSION = CA_MAKE_VERSION(3, 0, 0);

constexpr const char* ENGINE_NAME = "Cinder Engine";
constexpr uint32_t ENGINE_VERSION = CA_MAKE_VERSION(18, 0, 0);

// -----------------------------------------------------------------------------
// 3. 全局渲染配置
// -----------------------------------------------------------------------------
const int MAX_FRAMES_IN_FLIGHT = 2;

const int WINDOW_DEFAULT_WIDTH = 800;
const int WINDOW_DEFAULT_HEIGHT = 600;

// -----------------------------------------------------------------------------
// 4. 调试配置
// -----------------------------------------------------------------------------
#ifdef NDEBUG
constexpr bool bEnableRHIValidation = false;
#else
constexpr bool bEnableRHIValidation = true;
#endif
