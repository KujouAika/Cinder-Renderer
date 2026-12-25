#include "UI/DebugHud.h"
#include "Application/Window.h"
#include "RHI/RHICommandList.h"
#include "RHI/RHISwapchain.h"
#include "RHI/Vulkan/VulkanCommandBuffer.h"
#include "RHI/Vulkan/VulkanDevice.h"
#include "RHI/Vulkan/VulkanSwapchain.h"
#include <imgui.h>
#include <imgui_impl_sdl2.h>
#include <imgui_impl_vulkan.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <stdexcept>

namespace
{
    void CheckImGuiVkResult(VkResult InResult)
    {
        if (InResult != VK_SUCCESS)
        {
            std::cerr << "[ImGui Vulkan Error] VkResult=" << static_cast<int>(InResult) << std::endl;
        }
    }

    float SrgbChannelToLinear(float InSrgb)
    {
        if (InSrgb <= 0.04045f)
        {
            return InSrgb / 12.92f;
        }
        return std::pow((InSrgb + 0.055f) / 1.055f, 2.4f);
    }

    float LinearToPqChannel(float InLinearNits)
    {
        constexpr float M1 = 2610.0f / 16384.0f;
        constexpr float M2 = 2523.0f / 32.0f;
        constexpr float C1 = 3424.0f / 4096.0f;
        constexpr float C2 = 2413.0f / 128.0f;
        constexpr float C3 = 2392.0f / 128.0f;
        const float Norm = std::clamp(InLinearNits / 10000.0f, 0.0f, 1.0f);
        const float Lp = std::pow(Norm, M1);
        return std::pow(std::clamp((C1 + C2 * Lp) / (1.0f + C3 * Lp), 0.0f, 1.0f), M2);
    }

    // 统一将目标视觉 sRGB UI 颜色适配至当前交换链色彩空间 (8-bit sRGB / 10-bit SDR / 10-bit HDR10 PQ)
    ImVec4 MakeUiColor(float InR, float InG, float InB, float InA, bool bInConvertSrgbToLinear, bool bInEncodeHdr10Pq)
    {
        if (bInEncodeHdr10Pq)
        {
            const float Lr = SrgbChannelToLinear(InR);
            const float Lg = SrgbChannelToLinear(InG);
            const float Lb = SrgbChannelToLinear(InB);
            // Rec.709 -> Rec.2020 并以 185 nits 纸白编码为 ST2084 PQ，避免 UI 在 HDR 显示器上过曝
            const float R2020 = std::max(0.6274040f * Lr + 0.3292820f * Lg + 0.0433136f * Lb, 0.0f) * 185.0f;
            const float G2020 = std::max(0.0690970f * Lr + 0.9195400f * Lg + 0.0113612f * Lb, 0.0f) * 185.0f;
            const float B2020 = std::max(0.0163916f * Lr + 0.0880132f * Lg + 0.8955950f * Lb, 0.0f) * 185.0f;
            return ImVec4(LinearToPqChannel(R2020), LinearToPqChannel(G2020), LinearToPqChannel(B2020), InA);
        }
        if (!bInConvertSrgbToLinear)
        {
            return ImVec4(InR, InG, InB, InA);
        }
        return ImVec4(
            SrgbChannelToLinear(InR),
            SrgbChannelToLinear(InG),
            SrgbChannelToLinear(InB),
            InA);
    }

    bool IsSrgbVkFormat(VkFormat InFormat)
    {
        return InFormat == VK_FORMAT_B8G8R8A8_SRGB ||
               InFormat == VK_FORMAT_R8G8B8A8_SRGB ||
               InFormat == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
    }

    double FindTimingMs(const std::vector<FGpuTimingResult>& InTimings, const char* InName, bool& OutFound)
    {
        for (const FGpuTimingResult& Item : InTimings)
        {
            if (Item.Name == InName)
            {
                OutFound = true;
                return Item.DurationMs;
            }
        }
        OutFound = false;
        return 0.0;
    }
}

FDebugHud::~FDebugHud()
{
    Destroy();
}

void FDebugHud::Init(FVulkanDevice& InDevice, FWindow& InWindow)
{
    if (bInitialized)
    {
        return;
    }

    LogicalDevice = InDevice.GetLogicalDevice();
    FVulkanSwapchain& VulkanSwapchain = InDevice.GetVulkanSwapchain();
    SwapchainColorFormat = VulkanSwapchain.GetVkFormat();
    bSwapchainIsSrgb = IsSrgbVkFormat(SwapchainColorFormat);
    bSwapchainIsHdr10 = VulkanSwapchain.IsHdr10Active();

    // 1. 创建独立管理的 VkDescriptorPool（仅服务于 ImGui 字体纹理与少量 UI 槽位）
    VkDescriptorPoolSize PoolSizes[] =
    {
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16 }
    };

    VkDescriptorPoolCreateInfo PoolInfo{};
    ZeroVulkanStruct(PoolInfo, VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    PoolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    PoolInfo.maxSets = 16;
    PoolInfo.poolSizeCount = 1;
    PoolInfo.pPoolSizes = PoolSizes;

    if (vkCreateDescriptorPool(LogicalDevice, &PoolInfo, nullptr, &DescriptorPool) != VK_SUCCESS)
    {
        throw std::runtime_error("错误：为 Dear ImGui 创建 VkDescriptorPool 失败！");
    }
    InDevice.SetVulkanObjectName(
        VK_OBJECT_TYPE_DESCRIPTOR_POOL,
        reinterpret_cast<uint64_t>(DescriptorPool),
        "ImGuiDescriptorPool");

    // 2. 初始化 Dear ImGui 上下文并配置暗色现代引擎主题
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();

    ImGuiIO& Io = ImGui::GetIO();
    Io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    Io.IniFilename = nullptr; // 避免在工作目录生成临时 imgui.ini 文件

    ApplyDarkEngineTheme();

    // 3. 绑定 SDL2 平台后端
    if (!ImGui_ImplSDL2_InitForVulkan(InWindow.GetNativeWindow()))
    {
        ImGui::DestroyContext();
        vkDestroyDescriptorPool(LogicalDevice, DescriptorPool, nullptr);
        DescriptorPool = VK_NULL_HANDLE;
        throw std::runtime_error("错误：初始化 ImGui SDL2 Vulkan 后端失败！");
    }

    // 4. 绑定 Vulkan 1.3 Dynamic Rendering 渲染后端（零 VkRenderPass / VkFramebuffer）
    const uint32_t ImageCount = std::max(VulkanSwapchain.GetImageCount(), 2U);

    VkPipelineRenderingCreateInfoKHR PipelineRenderingInfo{};
    ZeroVulkanStruct(PipelineRenderingInfo, VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR);
    PipelineRenderingInfo.colorAttachmentCount = 1;
    PipelineRenderingInfo.pColorAttachmentFormats = &SwapchainColorFormat;
    PipelineRenderingInfo.depthAttachmentFormat = VK_FORMAT_UNDEFINED;
    PipelineRenderingInfo.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;

    ImGui_ImplVulkan_InitInfo InitInfo{};
    InitInfo.ApiVersion = VK_API_VERSION_1_3;
    InitInfo.Instance = InDevice.GetInstance();
    InitInfo.PhysicalDevice = InDevice.GetPhysicalDevice();
    InitInfo.Device = LogicalDevice;
    InitInfo.QueueFamily = InDevice.GetGraphicsQueueFamilyIndex();
    InitInfo.Queue = InDevice.GetGraphicsQueueHandle();
    InitInfo.DescriptorPool = DescriptorPool;
    InitInfo.RenderPass = VK_NULL_HANDLE;
    InitInfo.MinImageCount = 2;
    InitInfo.ImageCount = ImageCount;
    InitInfo.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    InitInfo.UseDynamicRendering = true;
    InitInfo.PipelineRenderingCreateInfo = PipelineRenderingInfo;
    InitInfo.CheckVkResultFn = CheckImGuiVkResult;

    if (!ImGui_ImplVulkan_Init(&InitInfo))
    {
        ImGui_ImplSDL2_Shutdown();
        ImGui::DestroyContext();
        vkDestroyDescriptorPool(LogicalDevice, DescriptorPool, nullptr);
        DescriptorPool = VK_NULL_HANDLE;
        throw std::runtime_error("错误：初始化 ImGui Vulkan 1.3 Dynamic Rendering 后端失败！");
    }

    // 预先上传字体图集，避免首帧渲染中途触发额外队列同步
    if (!ImGui_ImplVulkan_CreateFontsTexture())
    {
        ImGui_ImplVulkan_Shutdown();
        ImGui_ImplSDL2_Shutdown();
        ImGui::DestroyContext();
        vkDestroyDescriptorPool(LogicalDevice, DescriptorPool, nullptr);
        DescriptorPool = VK_NULL_HANDLE;
        throw std::runtime_error("错误：上传 ImGui 字体纹理图集失败！");
    }

    FrameTimeHistory.fill(0.0f);
    FrameHistoryOffset = 0;
    FrameHistoryCount = 0;
    bHasFrameData = false;
    bInitialized = true;

    std::cout << "Dear ImGui (v1.91.9b) Vulkan 1.3 Dynamic Rendering HUD 初始化成功 (SwapchainImages="
              << ImageCount << ", sRGB=" << (bSwapchainIsSrgb ? "Yes" : "No")
              << ", HDR10=" << (bSwapchainIsHdr10 ? "Yes" : "No") << ")" << std::endl;
}

void FDebugHud::Destroy()
{
    if (!bInitialized)
    {
        return;
    }

    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();

    if (DescriptorPool != VK_NULL_HANDLE && LogicalDevice != VK_NULL_HANDLE)
    {
        vkDestroyDescriptorPool(LogicalDevice, DescriptorPool, nullptr);
        DescriptorPool = VK_NULL_HANDLE;
    }

    LogicalDevice = VK_NULL_HANDLE;
    SwapchainColorFormat = VK_FORMAT_UNDEFINED;
    bHasFrameData = false;
    bInitialized = false;
}

void FDebugHud::ProcessEvent(const SDL_Event& InEvent)
{
    if (!bInitialized)
    {
        return;
    }
    ImGui_ImplSDL2_ProcessEvent(&InEvent);
}

bool FDebugHud::WantsCaptureMouse() const
{
    if (!bInitialized)
    {
        return false;
    }
    return ImGui::GetIO().WantCaptureMouse;
}

bool FDebugHud::WantsCaptureKeyboard() const
{
    if (!bInitialized)
    {
        return false;
    }
    return ImGui::GetIO().WantCaptureKeyboard;
}

void FDebugHud::OnSwapchainResized(uint32_t InMinImageCount)
{
    if (!bInitialized)
    {
        return;
    }
    ImGui_ImplVulkan_SetMinImageCount(std::max(InMinImageCount, 2U));
}

void FDebugHud::ApplyDarkEngineTheme() const
{
    ImGui::StyleColorsDark();
    ImGuiStyle& Style = ImGui::GetStyle();

    // 紧凑、现代的暗色渲染引擎面板几何规范
    Style.WindowRounding = 8.0f;
    Style.ChildRounding = 6.0f;
    Style.FrameRounding = 4.0f;
    Style.PopupRounding = 6.0f;
    Style.ScrollbarRounding = 6.0f;
    Style.GrabRounding = 4.0f;
    Style.TabRounding = 4.0f;

    Style.WindowBorderSize = 1.0f;
    Style.FrameBorderSize = 0.0f;
    Style.WindowPadding = ImVec2(10.0f, 8.0f);
    Style.FramePadding = ImVec2(6.0f, 3.0f);
    Style.ItemSpacing = ImVec2(6.0f, 4.0f);
    Style.ItemInnerSpacing = ImVec2(5.0f, 3.0f);
    Style.IndentSpacing = 14.0f;
    Style.ScrollbarSize = 10.0f;

    const bool bLinear = bSwapchainIsSrgb;
    const bool bHdr10 = bSwapchainIsHdr10;
    ImVec4* Colors = Style.Colors;
    Colors[ImGuiCol_Text]                 = MakeUiColor(0.93f, 0.95f, 0.98f, 1.00f, bLinear, bHdr10);
    Colors[ImGuiCol_TextDisabled]         = MakeUiColor(0.52f, 0.57f, 0.65f, 1.00f, bLinear, bHdr10);
    Colors[ImGuiCol_WindowBg]             = MakeUiColor(0.08f, 0.10f, 0.14f, 0.88f, bLinear, bHdr10);
    Colors[ImGuiCol_ChildBg]              = MakeUiColor(0.06f, 0.08f, 0.11f, 0.65f, bLinear, bHdr10);
    Colors[ImGuiCol_PopupBg]              = MakeUiColor(0.09f, 0.11f, 0.16f, 0.96f, bLinear, bHdr10);
    Colors[ImGuiCol_Border]               = MakeUiColor(0.24f, 0.30f, 0.40f, 0.55f, bLinear, bHdr10);
    Colors[ImGuiCol_BorderShadow]         = MakeUiColor(0.00f, 0.00f, 0.00f, 0.00f, bLinear, bHdr10);
    Colors[ImGuiCol_FrameBg]              = MakeUiColor(0.14f, 0.17f, 0.23f, 0.90f, bLinear, bHdr10);
    Colors[ImGuiCol_FrameBgHovered]       = MakeUiColor(0.20f, 0.25f, 0.34f, 0.95f, bLinear, bHdr10);
    Colors[ImGuiCol_FrameBgActive]        = MakeUiColor(0.25f, 0.33f, 0.45f, 1.00f, bLinear, bHdr10);
    Colors[ImGuiCol_TitleBg]              = MakeUiColor(0.06f, 0.08f, 0.12f, 0.94f, bLinear, bHdr10);
    Colors[ImGuiCol_TitleBgActive]        = MakeUiColor(0.10f, 0.14f, 0.21f, 0.96f, bLinear, bHdr10);
    Colors[ImGuiCol_TitleBgCollapsed]     = MakeUiColor(0.06f, 0.08f, 0.12f, 0.78f, bLinear, bHdr10);
    Colors[ImGuiCol_ScrollbarBg]          = MakeUiColor(0.05f, 0.07f, 0.10f, 0.50f, bLinear, bHdr10);
    Colors[ImGuiCol_ScrollbarGrab]        = MakeUiColor(0.26f, 0.32f, 0.42f, 0.85f, bLinear, bHdr10);
    Colors[ImGuiCol_ScrollbarGrabHovered] = MakeUiColor(0.34f, 0.42f, 0.56f, 0.95f, bLinear, bHdr10);
    Colors[ImGuiCol_ScrollbarGrabActive]  = MakeUiColor(0.42f, 0.54f, 0.72f, 1.00f, bLinear, bHdr10);
    Colors[ImGuiCol_CheckMark]            = MakeUiColor(0.32f, 0.78f, 0.98f, 1.00f, bLinear, bHdr10);
    Colors[ImGuiCol_SliderGrab]           = MakeUiColor(0.28f, 0.68f, 0.92f, 0.95f, bLinear, bHdr10);
    Colors[ImGuiCol_SliderGrabActive]     = MakeUiColor(0.42f, 0.80f, 1.00f, 1.00f, bLinear, bHdr10);
    Colors[ImGuiCol_Button]               = MakeUiColor(0.16f, 0.21f, 0.29f, 0.95f, bLinear, bHdr10);
    Colors[ImGuiCol_ButtonHovered]        = MakeUiColor(0.24f, 0.34f, 0.48f, 1.00f, bLinear, bHdr10);
    Colors[ImGuiCol_ButtonActive]         = MakeUiColor(0.28f, 0.48f, 0.68f, 1.00f, bLinear, bHdr10);
    Colors[ImGuiCol_Header]               = MakeUiColor(0.15f, 0.21f, 0.30f, 0.88f, bLinear, bHdr10);
    Colors[ImGuiCol_HeaderHovered]        = MakeUiColor(0.22f, 0.31f, 0.44f, 0.95f, bLinear, bHdr10);
    Colors[ImGuiCol_HeaderActive]         = MakeUiColor(0.26f, 0.39f, 0.56f, 1.00f, bLinear, bHdr10);
    Colors[ImGuiCol_Separator]            = MakeUiColor(0.22f, 0.28f, 0.38f, 0.60f, bLinear, bHdr10);
    Colors[ImGuiCol_PlotLines]            = MakeUiColor(0.34f, 0.82f, 0.98f, 1.00f, bLinear, bHdr10);
    Colors[ImGuiCol_PlotLinesHovered]     = MakeUiColor(0.98f, 0.72f, 0.26f, 1.00f, bLinear, bHdr10);
    Colors[ImGuiCol_PlotHistogram]        = MakeUiColor(0.26f, 0.68f, 0.92f, 0.95f, bLinear, bHdr10);
}

void FDebugHud::RecordFrameTimeSample(float InFrameTimeMs)
{
    FrameTimeHistory[FrameHistoryOffset] = std::max(InFrameTimeMs, 0.0f);
    FrameHistoryOffset = (FrameHistoryOffset + 1U) % FRAME_HISTORY_SIZE;
    if (FrameHistoryCount < FRAME_HISTORY_SIZE)
    {
        ++FrameHistoryCount;
    }
}

void FDebugHud::BeginFrame(FHudState& InOutState)
{
    if (!bInitialized)
    {
        return;
    }

    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL2_NewFrame();

    // 隐藏窗口或刚 Resize 后确保 ImGui 显示尺寸与当前交换链尺寸保持一致
    ImGuiIO& Io = ImGui::GetIO();
    if (InOutState.Width > 0 && InOutState.Height > 0 &&
        (Io.DisplaySize.x <= 0.0f || Io.DisplaySize.y <= 0.0f))
    {
        Io.DisplaySize = ImVec2(static_cast<float>(InOutState.Width), static_cast<float>(InOutState.Height));
        Io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
    }

    ImGui::NewFrame();
    BuildHudWindow(InOutState);
    bHasFrameData = true;
}

void FDebugHud::BuildHudWindow(FHudState& InOutState)
{
    const bool bLinear = bSwapchainIsSrgb;
    const bool bHdr10 = bSwapchainIsHdr10;
    const ImVec4 AccentCyan   = MakeUiColor(0.36f, 0.84f, 0.98f, 1.00f, bLinear, bHdr10);
    const ImVec4 AccentGreen  = MakeUiColor(0.30f, 0.86f, 0.56f, 1.00f, bLinear, bHdr10);
    const ImVec4 AccentAmber  = MakeUiColor(0.96f, 0.74f, 0.28f, 1.00f, bLinear, bHdr10);
    const ImVec4 AccentMuted  = MakeUiColor(0.62f, 0.68f, 0.78f, 1.00f, bLinear, bHdr10);

    const float DisplayHeight = std::max(ImGui::GetIO().DisplaySize.y, 240.0f);
    const float MaxPanelHeight = std::max(DisplayHeight - 24.0f, 180.0f);

    ImGui::SetNextWindowPos(ImVec2(12.0f, 12.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(456.0f, 0.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(440.0f, 120.0f), ImVec2(490.0f, MaxPanelHeight));

    const ImGuiWindowFlags WindowFlags = ImGuiWindowFlags_AlwaysAutoResize;
    if (!ImGui::Begin("Cinder Engine | GPU-Driven HUD", nullptr, WindowFlags))
    {
        ImGui::End();
        return;
    }

    // =========================================================================
    // 1. Header: GPU 型号、分辨率、描述符模式与硬件 Mesh Shader 状态
    // =========================================================================
    ImGui::TextColored(AccentCyan, "%s", InOutState.DeviceName.empty() ? "Vulkan 1.3 GPU" : InOutState.DeviceName.c_str());

    const char* DescModeStr = (InOutState.DescriptorMode == ERHIDescriptorMode::DescriptorBuffer)
        ? "VK_EXT_descriptor_buffer"
        : "descriptorIndexing";
    ImGui::TextColored(AccentMuted, "%ux%u  |  %s", InOutState.Width, InOutState.Height, DescModeStr);

    ImGui::TextColored(AccentMuted, "Mesh Shader HW:");
    ImGui::SameLine();
    ImGui::TextColored(InOutState.bSupportsMeshShader ? AccentGreen : AccentAmber,
                       "%s", InOutState.bSupportsMeshShader ? "Supported" : "Unavailable");
    ImGui::SameLine();
    ImGui::TextColored(AccentMuted, " | Frame #%u", InOutState.FrameIndex);

    // Stage 18: Slang / HLSL 着色器前端与 GPL 模块化管线链接状态行
    const char* ShaderLangStr = (InOutState.ShaderLang == ERHIShaderLang::Slang) ? "Slang" : "HLSL";
    ImGui::TextColored(AccentMuted, "Shader:");
    ImGui::SameLine();
    ImGui::TextColored(InOutState.ShaderLang == ERHIShaderLang::Slang ? AccentCyan : AccentMuted, "%s", ShaderLangStr);
    ImGui::SameLine();
    if (InOutState.GplStats.bEnabled)
    {
        ImGui::TextColored(
            AccentGreen,
            "| PSO: GPL (%u libs, %.3f ms link)",
            InOutState.GplStats.TotalSharedLibs,
            InOutState.GplStats.GplIncrementalLinkMs);
    }
    else
    {
        ImGui::TextColored(AccentAmber, "| PSO: Monolithic");
    }

    // Stage 19: RTX 40 硬件光追 (RayQuery / SER / OMM) 状态徽标
    ImGui::TextColored(AccentMuted, "RTX 40:");
    ImGui::SameLine();
    ImGui::TextColored(InOutState.bSupportsRayQuery ? AccentGreen : AccentAmber,
                       "RayQuery [%s]", InOutState.bSupportsRayQuery ? "Yes" : "No");
    ImGui::SameLine();
    ImGui::TextColored(InOutState.bSupportsSer ? AccentGreen : AccentMuted,
                       "| SER [%s]", InOutState.bSupportsSer ? "Yes" : "No");
    ImGui::SameLine();
    ImGui::TextColored(InOutState.bSupportsOmm ? AccentGreen : AccentMuted,
                       "| OMM [%s]", InOutState.bSupportsOmm ? "Yes" : "No");

    ImGui::Separator();

    // =========================================================================
    // 2. Performance & GPU Pass Breakdown (90-Frame Rolling Graph + Sync2 Pass Bars)
    // =========================================================================
    bool bHasFrameTotal = false;
    const double GpuFrameTotalMs = FindTimingMs(InOutState.GpuTimings, "FrameTotal", bHasFrameTotal);
    const float PlotSampleMs = bHasFrameTotal
        ? static_cast<float>(GpuFrameTotalMs)
        : InOutState.CpuFrameTimeMs;
    RecordFrameTimeSample(PlotSampleMs);

    if (ImGui::CollapsingHeader("Performance & GPU Passes", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::Text("CPU: %.2f ms (%.0f FPS)", InOutState.CpuFrameTimeMs, InOutState.Fps);
        ImGui::SameLine(196.0f);
        if (bHasFrameTotal)
        {
            const double GpuFps = (GpuFrameTotalMs > 1e-4) ? (1000.0 / GpuFrameTotalMs) : 0.0;
            ImGui::TextColored(AccentGreen, "GPU: %.3f ms (%.0f FPS)", GpuFrameTotalMs, GpuFps);
        }
        else
        {
            ImGui::TextColored(AccentMuted, "GPU: warming up...");
        }

        // 计算滚动图动态上限，保证亚毫秒级 RTX 帧时间曲线清晰可见
        float PeakMs = 0.25f;
        for (size_t i = 0; i < FrameHistoryCount; ++i)
        {
            PeakMs = std::max(PeakMs, FrameTimeHistory[i]);
        }
        const float ScaleMax = PeakMs * 1.25f;
        char OverlayBuf[64];
        std::snprintf(
            OverlayBuf,
            sizeof(OverlayBuf),
            bHasFrameTotal ? "GPU FrameTotal: %.3f ms (90f)" : "CPU Frame: %.2f ms (90f)",
            static_cast<double>(PlotSampleMs));

        ImGui::PlotLines(
            "##FrameTimePlot",
            FrameTimeHistory.data(),
            static_cast<int>(FRAME_HISTORY_SIZE),
            static_cast<int>(FrameHistoryOffset),
            OverlayBuf,
            0.0f,
            ScaleMax,
            ImVec2(-1.0f, 38.0f));

        // Per-pass vkCmdWriteTimestamp2 水平进度条分解
        struct FPassVisualSpec
        {
            const char* Name;
            float R;
            float G;
            float B;
        };
        static constexpr std::array<FPassVisualSpec, 19> PassSpecs =
        {{
            { "FrameTotal",     0.32f, 0.78f, 0.96f },
            { "GlobalSdf",      0.24f, 0.92f, 0.84f },
            { "RadianceCache",  0.98f, 0.42f, 0.24f },
            { "ShadowCSM",      0.95f, 0.66f, 0.22f },
            { "Phase1Cull",     0.58f, 0.52f, 0.96f },
            { "Phase1Draw",     0.28f, 0.78f, 0.56f },
            { "SwRasterize",    0.96f, 0.24f, 0.78f },
            { "HybridResolve",  0.80f, 0.36f, 0.96f },
            { "MidFrameHiZ",    0.26f, 0.68f, 0.88f },
            { "Phase2Cull",     0.72f, 0.50f, 0.92f },
            { "Phase2Draw",     0.42f, 0.86f, 0.44f },
            { "PostFrameHiZ",   0.22f, 0.58f, 0.78f },
            { "RtRayQuery",     0.22f, 0.96f, 0.52f },
            { "VisBufferShade", 0.94f, 0.46f, 0.52f },
            { "Denoiser",       0.20f, 0.88f, 0.68f },
            { "SkyAtmosphere",  0.34f, 0.64f, 0.98f },
            { "PostProcess",    0.98f, 0.54f, 0.30f },
            { "SdfDebug",       0.32f, 0.88f, 0.92f },
            { "UiOverlay",      0.66f, 0.74f, 0.86f }
        }};

        if (!InOutState.GpuTimings.empty())
        {
            const double RefTotalMs = std::max(bHasFrameTotal ? GpuFrameTotalMs : 0.1, 0.05);
            if (ImGui::BeginTable("##GpuPassTable", 2, ImGuiTableFlags_SizingFixedFit))
            {
                ImGui::TableSetupColumn("Pass", ImGuiTableColumnFlags_WidthFixed, 106.0f);
                ImGui::TableSetupColumn("Bar", ImGuiTableColumnFlags_WidthStretch);

                for (const FPassVisualSpec& Spec : PassSpecs)
                {
                    bool bFound = false;
                    const double PassMs = FindTimingMs(InOutState.GpuTimings, Spec.Name, bFound);
                    if (!bFound)
                    {
                        continue;
                    }

                    const float Fraction = static_cast<float>(std::clamp(PassMs / RefTotalMs, 0.0, 1.0));
                    char BarText[48];
                    std::snprintf(BarText, sizeof(BarText), "%.3f ms", PassMs);

                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted(Spec.Name);

                    ImGui::TableSetColumnIndex(1);
                    ImGui::PushStyleColor(
                        ImGuiCol_PlotHistogram,
                        MakeUiColor(Spec.R, Spec.G, Spec.B, 0.88f, bLinear, bHdr10));
                    ImGui::ProgressBar(Fraction, ImVec2(-1.0f, 13.0f), BarText);
                    ImGui::PopStyleColor();
                }

                ImGui::EndTable();
            }
        }
    }

    // =========================================================================
    // 3. HDR & Sky Atmosphere (Stage 13: 默认折叠以保证 720p 下 Stage 16 GI 面板完整展示)
    // =========================================================================
    if (ImGui::CollapsingHeader("HDR & Sky Atmosphere"))
    {
        // Swapchain 状态行 + VK_EXT_hdr_metadata 徽标
        ImGui::TextColored(AccentMuted, "Output:");
        ImGui::SameLine();
        ImGui::TextColored(
            InOutState.bHdr10Active ? AccentAmber : AccentCyan,
            "%s | %s",
            InOutState.SwapchainFormatName.empty() ? "Unknown" : InOutState.SwapchainFormatName.c_str(),
            InOutState.SwapchainColorSpaceName.empty() ? "SRGB" : InOutState.SwapchainColorSpaceName.c_str());

        ImGui::TextColored(AccentMuted, "HDR Metadata:");
        ImGui::SameLine();
        ImGui::TextColored(
            InOutState.bHdrMetadataActive ? AccentGreen : AccentMuted,
            "%s",
            InOutState.bHdrMetadataActive ? "VK_EXT_hdr_metadata [Active]" : "Off / SDR");

        // 太阳仰角与方位角
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Sun Elev:");
        ImGui::SameLine(86.0f);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::SliderFloat("##SunElevSlider", &InOutState.SunElevationDeg, 1.0f, 88.0f, "%.1f deg");

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Sun Azim:");
        ImGui::SameLine(86.0f);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::SliderFloat("##SunAzimSlider", &InOutState.SunAzimuthDeg, 0.0f, 360.0f, "%.1f deg");

        // 时间预设按钮: Sunrise / Noon / Sunset
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Time Preset:");
        ImGui::SameLine(86.0f);
        if (ImGui::SmallButton("Sunrise"))
        {
            InOutState.SunElevationDeg = 6.0f;
            InOutState.SunAzimuthDeg = 65.0f;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Noon"))
        {
            InOutState.SunElevationDeg = 62.0f;
            InOutState.SunAzimuthDeg = 38.0f;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Sunset"))
        {
            InOutState.SunElevationDeg = 4.5f;
            InOutState.SunAzimuthDeg = 215.0f;
        }

        // ToneMapper 选择下拉框
        static constexpr const char* ToneMapperLabels[] =
        {
            "ACES Filmic",
            "AgX",
            "Khronos Neutral",
            "Linear"
        };
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("ToneMapper:");
        ImGui::SameLine(86.0f);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::Combo("##ToneMapperCombo", &InOutState.ToneMapper, ToneMapperLabels, 4);

        // 曝光控制 EV
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Exposure:");
        ImGui::SameLine(86.0f);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::SliderFloat("##ExposureSlider", &InOutState.ExposureEv, -4.0f, 4.0f, "%+.2f EV");

        // 大气与 Bloom 开关
        ImGui::Checkbox("Sky Atmosphere & Aerial", &InOutState.bAtmosphereEnabled);
        ImGui::Checkbox("HDR Bloom", &InOutState.bBloomEnabled);
        if (InOutState.bBloomEnabled)
        {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::SliderFloat("##BloomIntensitySlider", &InOutState.BloomIntensity, 0.0f, 0.25f, "Int: %.3f");
        }
    }

    // =========================================================================
    // 3b. SWRT Shadows & Radiance Cache GI (Stage 16)
    // =========================================================================
    if (ImGui::CollapsingHeader("SWRT Shadows & Radiance Cache GI", ImGuiTreeNodeFlags_DefaultOpen))
    {
        static constexpr const char* ShadowModeLabels[] =
        {
            "CSM Only",
            "SDF Only",
            "Hybrid CSM+SDF",
            "RTX RayQuery (HW)"
        };
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Shadow Mode:");
        ImGui::SameLine(98.0f);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::Combo("##ShadowModeCombo", &InOutState.ShadowMode, ShadowModeLabels, InOutState.bSupportsRayQuery ? 4 : 3);

        ImGui::Checkbox("Enable 3D Radiance Cache GI", &InOutState.bGiEnabled);
        ImGui::Checkbox("Enable SVGF Denoiser", &InOutState.bDenoiserEnabled);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("GI Intensity:");
        ImGui::SameLine(98.0f);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::SliderFloat("##GiIntensitySlider", &InOutState.GiIntensity, 0.0f, 3.0f, "%.2f");

        ImGui::TextColored(
            AccentAmber,
            "[RadianceCache] 16x8x16 (2048 probes, %.0f KB) | AlbedoVol: %.0f KB",
            InOutState.RadianceCacheProbeKb,
            InOutState.AlbedoVolumeKb);
    }

    // =========================================================================
    // 4. Culling & Geometry Telemetry (Instances / CSM Shadows / Meshlets)
    // =========================================================================
    if (ImGui::CollapsingHeader("Culling & Geometry Telemetry", ImGuiTreeNodeFlags_DefaultOpen))
    {
        if (InOutState.bHasLiveStats)
        {
            const FGpuCullStats& Stats = InOutState.CullStats;
            const double FrustumPct = (Stats.TotalInstances > 0U)
                ? (100.0 * static_cast<double>(Stats.FrustumPassed) / static_cast<double>(Stats.TotalInstances))
                : 0.0;
            const double OccPct = (Stats.FrustumPassed > 0U)
                ? (100.0 * static_cast<double>(Stats.FinalOccluded) / static_cast<double>(Stats.FrustumPassed))
                : 0.0;
            const uint32_t IndirectDrawCalls = Stats.Phase1DrawCallCount + Stats.Phase2DrawCallCount;
            const uint32_t MeshTaskDraws =
                ((Stats.Phase1DrawnInstances > 0U) ? 1U : 0U) +
                ((Stats.Phase2DrawnInstances > 0U) ? 1U : 0U);
            const uint32_t DisplayDrawCalls = (InOutState.PipelineMode >= 1)
                ? MeshTaskDraws
                : IndirectDrawCalls;

            if (InOutState.PipelineMode == 2 || Stats.SwMeshlets > 0U)
            {
                const uint32_t TotalHybridMeshlets = Stats.HwMeshlets + Stats.SwMeshlets;
                const double SwPct = (TotalHybridMeshlets > 0U)
                    ? (100.0 * static_cast<double>(Stats.SwMeshlets) / static_cast<double>(TotalHybridMeshlets))
                    : 0.0;
                const ImVec4 AccentMagenta = MakeUiColor(0.98f, 0.28f, 0.80f, 1.00f, bLinear, bHdr10);
                ImGui::TextColored(
                    AccentMagenta,
                    "[HybridStats] HW=%u / SW=%u (%.1f%% SW)",
                    Stats.HwMeshlets,
                    Stats.SwMeshlets,
                    SwPct);
                ImGui::TextColored(
                    AccentMuted,
                    "  SwTris=%u  |  Threshold=%.1f px",
                    Stats.SwTrianglesRasterized,
                    static_cast<double>(InOutState.SwRasterThresholdPx));
            }

            ImGui::Text("Instances: %u  |  Frustum: %u (%.1f%%)",
                        Stats.TotalInstances, Stats.FrustumPassed, FrustumPct);
            ImGui::Text("Drawn: P1=%u / P2=%u  |  %s: %u",
                        Stats.Phase1DrawnInstances,
                        Stats.Phase2DrawnInstances,
                        (InOutState.PipelineMode >= 1) ? "TaskDraws" : "Draws",
                        DisplayDrawCalls);
            ImGui::TextColored(
                AccentGreen,
                "Hi-Z Occluded: %u (%.1f%% of Frustum)",
                Stats.FinalOccluded,
                OccPct);
            ImGui::TextColored(
                AccentAmber,
                "LOD Dist: L0=%u  L1=%u  L2=%u  L3=%u",
                Stats.LodDrawnCounts[0],
                Stats.LodDrawnCounts[1],
                Stats.LodDrawnCounts[2],
                Stats.LodDrawnCounts[3]);

            if (InOutState.bHasShadowStats && InOutState.bShadowsEnabled)
            {
                const auto& S = InOutState.ShadowStats;
                const uint32_t ShadowDraws = S[0].DrawCallCount + S[1].DrawCallCount + S[2].DrawCallCount;
                const uint32_t ShadowInsts = S[0].DrawnInstances + S[1].DrawnInstances + S[2].DrawnInstances;
                ImGui::Text("Shadow CSM: Draws=%u  Inst=%u  (C:%u/%u/%u)",
                            ShadowDraws, ShadowInsts,
                            S[0].DrawnInstances, S[1].DrawnInstances, S[2].DrawnInstances);
            }

            if (InOutState.PipelineMode >= 1 || Stats.MeshletsTotal > 0U)
            {
                const double EmittedPct = (Stats.MeshletsTotal > 0U)
                    ? (100.0 * static_cast<double>(Stats.MeshletsEmitted) / static_cast<double>(Stats.MeshletsTotal))
                    : 0.0;
                ImGui::TextColored(
                    AccentCyan,
                    "Meshlets: Total=%u  Emit=%u (%.1f%%)",
                    Stats.MeshletsTotal,
                    Stats.MeshletsEmitted,
                    EmittedPct);
                ImGui::TextColored(
                    AccentMuted,
                    "  Culled -> Frustum:%u  Cone:%u  HiZ:%u",
                    Stats.MeshletsFrustumCulled,
                    Stats.MeshletsConeCulled,
                    Stats.MeshletsHiZCulled);
            }
        }
        else
        {
            ImGui::TextColored(AccentMuted, "Collecting first completed GPU frame...");
        }

        if (!InOutState.AssetCacheSummary.empty())
        {
            ImGui::TextColored(AccentCyan, "[AssetCache] %s", InOutState.AssetCacheSummary.c_str());
        }
        if (InOutState.bHasGlobalSdfComposeTiming)
        {
            ImGui::TextColored(
                AccentGreen,
                "[GlobalSdf] %.0f MB (3x128x64x128) | Reb=%u | %.3f ms",
                InOutState.GlobalSdfMemoryMb,
                InOutState.GlobalSdfRebuildCount,
                InOutState.GlobalSdfLastComposeMs);
        }
        else
        {
            ImGui::TextColored(
                AccentGreen,
                "[GlobalSdf] %.0f MB (3x128x64x128) | Reb=%u",
                InOutState.GlobalSdfMemoryMb,
                InOutState.GlobalSdfRebuildCount);
        }
    }

    // =========================================================================
    // 5. Interactive Runtime Controls (默认折叠以保证 720p 下全 HUD 面板零滚动展示)
    // =========================================================================
    if (ImGui::CollapsingHeader("Runtime Controls"))
    {
        // Pipeline selector
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Pipeline:");
        ImGui::SameLine(86.0f);
        ImGui::RadioButton("Indirect", &InOutState.PipelineMode, 0);
        ImGui::SameLine();
        if (!InOutState.bSupportsMeshShader)
        {
            ImGui::BeginDisabled();
        }
        ImGui::RadioButton("Mesh", &InOutState.PipelineMode, 1);
        if (!InOutState.bSupportsMeshShader)
        {
            ImGui::EndDisabled();
        }
        ImGui::SameLine();
        const bool bSupportsHybrid = InOutState.bSupportsMeshShader && InOutState.bSupportsBufferInt64Atomics;
        if (!bSupportsHybrid)
        {
            ImGui::BeginDisabled();
        }
        ImGui::RadioButton("Hybrid (HW+SW)", &InOutState.PipelineMode, 2);
        if (!bSupportsHybrid)
        {
            ImGui::EndDisabled();
        }

        if (InOutState.PipelineMode == 2)
        {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("SW Thresh:");
            ImGui::SameLine(86.0f);
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::SliderFloat("##SwThreshSlider", &InOutState.SwRasterThresholdPx, 0.0f, 64.0f, "%.1f px");
        }

        // Render Path selector
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Render Path:");
        ImGui::SameLine(86.0f);
        ImGui::RadioButton("Forward PBR", &InOutState.RenderPath, 0);
        ImGui::SameLine();
        ImGui::RadioButton("64-Bit VisBuffer", &InOutState.RenderPath, 1);

        // Debug Visualization combo
        static constexpr const char* VizLabels[] =
        {
            "Shaded (PBR)",
            "Phase 1 vs 2",
            "Hi-Z Pyramid",
            "Meshlet Clusters",
            "VisBuffer IDs",
            "CSM Cascades",
            "Error-Metric LOD",
            "Hybrid (HW/SW)",
            "Global SDF",
            "Indirect GI",
            "Shadow Factor",
            "Denoiser Raw",
            "Denoiser Clean",
            "Denoiser Split",
            "RTX HW RTAO"
        };
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Debug Viz:");
        ImGui::SameLine(86.0f);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::Combo("##DebugVizCombo", &InOutState.VizMode, VizLabels, 15);

        if (InOutState.VizMode == 2)
        {
            const int MaxMip = static_cast<int>(InOutState.HiZMaxMip);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Hi-Z Mip:");
            ImGui::SameLine(86.0f);
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::SliderInt("##HiZMipSlider", &InOutState.HiZDebugMip, 0, MaxMip);
        }

        // 双列实时特性开关
        if (ImGui::BeginTable("##FeatureToggleTable", 2, ImGuiTableFlags_SizingStretchSame))
        {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Checkbox("CSM Soft Shadows", &InOutState.bShadowsEnabled);
            ImGui::TableSetColumnIndex(1);
            ImGui::Checkbox("Frustum Culling", &InOutState.bFrustumCullEnabled);

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Checkbox("Two-Phase Hi-Z", &InOutState.bOcclusionCullEnabled);
            ImGui::TableSetColumnIndex(1);
            ImGui::Checkbox("Post-HiZ Skip", &InOutState.bPostHiZSkipEnabled);

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Checkbox("Meshlet Cone Cull", &InOutState.bConeCullEnabled);
            ImGui::TableSetColumnIndex(1);
            ImGui::Checkbox("Freeze Frustum", &InOutState.bFreezeFrustum);

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Checkbox("GPU Error-Metric LOD", &InOutState.bLodEnabled);
            ImGui::TableSetColumnIndex(1);
            ImGui::Checkbox("Shadow Sub-Texel Cull", &InOutState.bShadowSubTexelCullEnabled);

            ImGui::EndTable();
        }

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("LOD Error:");
        ImGui::SameLine(86.0f);
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::SliderFloat("##LodErrorSlider", &InOutState.LodErrorThresholdPx, 0.25f, 4.0f, "%.2f px");

        // Camera Presets
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Camera:");
        static constexpr std::array<std::pair<const char*, const char*>, 5> CameraPresets =
        {{
            { "Overview", "overview" },
            { "Street",   "street" },
            { "Occluder", "occluder" },
            { "Closeup",  "closeup" },
            { "Side",     "side" }
        }};
        for (size_t i = 0; i < CameraPresets.size(); ++i)
        {
            ImGui::SameLine();
            if (ImGui::SmallButton(CameraPresets[i].first))
            {
                InOutState.RequestedCameraPreset = CameraPresets[i].second;
            }
        }

        // RenderDoc Capture 按钮与挂载状态
        if (ImGui::Button("RenderDoc Capture (F12)"))
        {
            InOutState.bRequestRenderDocCapture = true;
        }
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(
            InOutState.bRenderDocAttached ? AccentGreen : AccentMuted,
            InOutState.bRenderDocAttached ? "[Attached]" : "[Not Attached]");
    }

    ImGui::End();
}

void FDebugHud::Render(FRHICommandList* InCmdList, FRHISwapchain* InSwapchain)
{
    if (!bInitialized || !bHasFrameData || InCmdList == nullptr || InSwapchain == nullptr)
    {
        return;
    }

    ImGui::Render();
    ImDrawData* DrawData = ImGui::GetDrawData();
    bHasFrameData = false;

    if (DrawData == nullptr || DrawData->DisplaySize.x <= 0.0f || DrawData->DisplaySize.y <= 0.0f)
    {
        return;
    }

    const FRHIExtent2D Extent = InSwapchain->GetExtent();
    if (Extent.Width == 0 || Extent.Height == 0)
    {
        return;
    }

    InCmdList->BeginGpuTimestamp("UiOverlay");
    InCmdList->BeginDebugLabel("ImGuiOverlayPass");

    // 显式 Sync2 屏障: Swapchain ColorAttachment(WRITE) -> ColorAttachment(READ|WRITE)，消除 LoadOp::Load 读写冒险
    InCmdList->ResourceBarrier({
        { InSwapchain->GetCurrentTexture(), ERHIResourceState::ColorAttachment, ERHIResourceState::ColorAttachment }
    });

    FRHIColorAttachment ColorAttachment{};
    ColorAttachment.TextureView = InSwapchain->GetCurrentTextureView();
    ColorAttachment.LoadOp = ERHILoadOp::Load;
    ColorAttachment.StoreOp = ERHIStoreOp::Store;

    FRHIRenderingInfo RenderingInfo{};
    RenderingInfo.RenderArea = { 0, 0, Extent.Width, Extent.Height };
    RenderingInfo.LayerCount = 1;
    RenderingInfo.ColorAttachments = &ColorAttachment;
    RenderingInfo.ColorAttachmentCount = 1;
    RenderingInfo.DepthAttachment = nullptr;

    InCmdList->BeginRendering(RenderingInfo);

    auto* VulkanCmdBuffer = static_cast<FVulkanCommandBuffer*>(InCmdList);
    ImGui_ImplVulkan_RenderDrawData(DrawData, VulkanCmdBuffer->GetHandle());

    InCmdList->EndRendering();
    InCmdList->EndDebugLabel();
    InCmdList->EndGpuTimestamp("UiOverlay");
}
