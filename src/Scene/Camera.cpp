#include "Scene/Camera.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <glm/gtc/matrix_transform.hpp>

namespace
{
    constexpr float MAX_PITCH_RADIANS = glm::radians(89.0f);
    const glm::vec3 WORLD_UP(0.0f, 1.0f, 0.0f);
}

void FCamera::SetPerspective(float InFovYDegrees, float InAspect, float InNearZ, float InFarZ)
{
    FovYRadians = glm::radians(std::clamp(InFovYDegrees, 10.0f, 120.0f));
    Aspect = std::max(InAspect, 0.01f);
    NearZ = std::max(InNearZ, 0.001f);
    FarZ = std::max(InFarZ, NearZ + 0.1f);
}

void FCamera::SetAspect(float InAspect)
{
    if (InAspect > 0.01f)
    {
        Aspect = InAspect;
    }
}

void FCamera::LookAt(const glm::vec3& InEye, const glm::vec3& InTarget)
{
    Position = InEye;
    glm::vec3 Dir = InTarget - InEye;
    const float Len = glm::length(Dir);
    if (Len < 1e-6f)
    {
        Yaw = 0.0f;
        Pitch = 0.0f;
        return;
    }

    Dir /= Len;
    Pitch = std::clamp(std::asin(std::clamp(Dir.y, -1.0f, 1.0f)), -MAX_PITCH_RADIANS, MAX_PITCH_RADIANS);
    Yaw = std::atan2(Dir.x, -Dir.z);
}

void FCamera::ApplyPreset(const std::string& InPresetName)
{
    if (InPresetName == "closeup")
    {
        LookAt(glm::vec3(2.60f, 1.75f, 3.90f), glm::vec3(-0.15f, 0.90f, -0.10f));
        std::cout << "相机预设已切换: closeup" << std::endl;
    }
    else if (InPresetName == "side")
    {
        LookAt(glm::vec3(15.0f, 4.6f, 3.0f), glm::vec3(0.0f, 2.2f, -8.0f));
        std::cout << "相机预设已切换: side" << std::endl;
    }
    else if (InPresetName == "occluder")
    {
        // 正对 Z=-12 巨型遮挡体墙面：墙体占据屏幕主体，墙后方视锥内密集排布数千实例（为 Stage 5 Hi-Z 遮挡剔除构建强测试基准）
        LookAt(glm::vec3(0.0f, 5.2f, -1.2f), glm::vec3(0.0f, 5.8f, -12.0f));
        std::cout << "相机预设已切换: occluder" << std::endl;
    }
    else if (InPresetName == "street")
    {
        // 低机位高密度摩天塔林大道视角
        LookAt(glm::vec3(28.0f, 2.4f, 48.0f), glm::vec3(28.0f, 4.2f, -30.0f));
        std::cout << "相机预设已切换: street" << std::endl;
    }
    else
    {
        if (InPresetName != "overview" && !InPresetName.empty())
        {
            std::cerr << "警告：未知相机预设 '" << InPresetName << "'，回退至 overview" << std::endl;
        }
        LookAt(glm::vec3(14.0f, 26.0f, 26.0f), glm::vec3(0.0f, 3.0f, -22.0f));
        std::cout << "相机预设已切换: overview" << std::endl;
    }
}

void FCamera::MoveLocal(float InForward, float InRight, float InUp, float InDistance)
{
    const glm::vec3 Forward = GetForward();
    const glm::vec3 Right = GetRight();
    Position += (Forward * InForward + Right * InRight + WORLD_UP * InUp) * InDistance;
}

void FCamera::Rotate(float InDeltaYawRadians, float InDeltaPitchRadians)
{
    Yaw += InDeltaYawRadians;
    Pitch = std::clamp(Pitch + InDeltaPitchRadians, -MAX_PITCH_RADIANS, MAX_PITCH_RADIANS);
}

glm::vec3 FCamera::GetForward() const
{
    const float CosPitch = std::cos(Pitch);
    return glm::normalize(glm::vec3(
        CosPitch * std::sin(Yaw),
        std::sin(Pitch),
        -CosPitch * std::cos(Yaw)));
}

glm::vec3 FCamera::GetRight() const
{
    return glm::normalize(glm::cross(GetForward(), WORLD_UP));
}

glm::vec3 FCamera::GetUp() const
{
    return glm::normalize(glm::cross(GetRight(), GetForward()));
}

glm::mat4 FCamera::GetViewMatrix() const
{
    const glm::vec3 Forward = GetForward();
    return glm::lookAt(Position, Position + Forward, WORLD_UP);
}

glm::mat4 FCamera::GetProjMatrix() const
{
    const float TanHalfFovY = std::tan(FovYRadians * 0.5f);

    // 右手坐标系 + Vulkan Y 轴翻转 + Reverse-Z (Near -> 1.0, Far -> 0.0)
    glm::mat4 Proj(0.0f);
    Proj[0][0] = 1.0f / (Aspect * TanHalfFovY);
    Proj[1][1] = -1.0f / TanHalfFovY;
    Proj[2][2] = NearZ / (FarZ - NearZ);
    Proj[2][3] = -1.0f;
    Proj[3][2] = (NearZ * FarZ) / (FarZ - NearZ);
    Proj[3][3] = 0.0f;
    return Proj;
}

glm::mat4 FCamera::GetViewProjMatrix() const
{
    return GetProjMatrix() * GetViewMatrix();
}

void FCamera::ExtractFrustumPlanes(std::array<glm::vec4, 6>& OutPlanes) const
{
    const glm::mat4 VP = GetViewProjMatrix();

    // 提取列主序矩阵的行向量
    const glm::vec4 Row0(VP[0][0], VP[1][0], VP[2][0], VP[3][0]);
    const glm::vec4 Row1(VP[0][1], VP[1][1], VP[2][1], VP[3][1]);
    const glm::vec4 Row2(VP[0][2], VP[1][2], VP[2][2], VP[3][2]);
    const glm::vec4 Row3(VP[0][3], VP[1][3], VP[2][3], VP[3][3]);

    // Vulkan + Reverse-Z 裁剪空间条件: -w <= x <= w, -w <= y <= w, 0 <= z <= w
    OutPlanes[0] = Row3 + Row0; // Left   (x + w >= 0)
    OutPlanes[1] = Row3 - Row0; // Right  (w - x >= 0)
    OutPlanes[2] = Row3 - Row1; // Bottom (w - y >= 0, Vulkan Y 翻转)
    OutPlanes[3] = Row3 + Row1; // Top    (y + w >= 0, Vulkan Y 翻转)
    OutPlanes[4] = Row3 - Row2; // Near   (w - z >= 0, Reverse-Z z <= w)
    OutPlanes[5] = Row2;        // Far    (z >= 0, Reverse-Z)

    for (glm::vec4& Plane : OutPlanes)
    {
        const float NormalLen = glm::length(glm::vec3(Plane));
        if (NormalLen > 1e-6f)
        {
            Plane /= NormalLen;
        }
    }
}
