#pragma once

#include <array>
#include <string>
#include <glm/glm.hpp>

// =============================================================================
// FCamera: 右手坐标系 (+X 右, +Y 上, -Z 前) + Vulkan Y 翻转 + Reverse-Z 透视相机
//   Near -> NDC Z = 1.0, Far -> NDC Z = 0.0
// =============================================================================
class FCamera
{
public:
    FCamera() = default;

    // 设置透视投影参数
    void SetPerspective(float InFovYDegrees, float InAspect, float InNearZ = 0.1f, float InFarZ = 200.0f);
    void SetAspect(float InAspect);

    // 定位并朝向目标点
    void LookAt(const glm::vec3& InEye, const glm::vec3& InTarget);

    // 应用确定性预设视角: "overview" | "closeup" | "side" | "occluder" | "street"
    void ApplyPreset(const std::string& InPresetName);

    // 交互控制：局部空间平移 (Right/Up/Forward) 与视角旋转 (弧度)
    void MoveLocal(float InForward, float InRight, float InUp, float InDistance);
    void Rotate(float InDeltaYawRadians, float InDeltaPitchRadians);

    glm::mat4 GetViewMatrix() const;
    glm::mat4 GetProjMatrix() const;
    glm::mat4 GetViewProjMatrix() const;

    const glm::vec3& GetPosition() const { return Position; }
    glm::vec3 GetForward() const;
    glm::vec3 GetRight() const;
    glm::vec3 GetUp() const;

    float GetNearZ() const { return NearZ; }
    float GetFarZ() const { return FarZ; }
    float GetFovYRadians() const { return FovYRadians; }
    float GetAspect() const { return Aspect; }

    // 提取 6 个归一化视锥体平面 (法线朝向视锥内部，适配 Reverse-Z 与 Vulkan NDC)
    // 顺序: 0=Left, 1=Right, 2=Bottom, 3=Top, 4=Near, 5=Far
    void ExtractFrustumPlanes(std::array<glm::vec4, 6>& OutPlanes) const;

private:
    glm::vec3 Position = glm::vec3(0.0f, 2.0f, 6.0f);
    float Yaw = 0.0f;   // 0 弧度沿 -Z 观察，正向向右 (+X) 旋转
    float Pitch = 0.0f; // 正向抬头 (+Y)

    float FovYRadians = glm::radians(50.0f);
    float Aspect = 16.0f / 9.0f;
    float NearZ = 0.1f;
    float FarZ = 200.0f;
};
