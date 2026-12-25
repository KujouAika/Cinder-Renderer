#include "Scene/Mesh.h"
#include <algorithm>
#include <cmath>
#include <glm/gtc/constants.hpp>

namespace
{
    constexpr float PI = glm::pi<float>();
    constexpr float TWO_PI = glm::two_pi<float>();
}

FMeshData FMeshGenerator::CreateCube(float InSize)
{
    FMeshData Data;
    Data.Vertices.reserve(24);
    Data.Indices.reserve(36);

    const float Half = InSize * 0.5f;

    struct FFaceBasis
    {
        glm::vec3 Normal;
        glm::vec3 Right;
        glm::vec3 Up;
    };

    // 每个面满足 cross(Right, Up) == Normal，确保 (0,1,2) 与 (0,2,3) 严格朝外 CCW
    const FFaceBasis Faces[6] =
    {
        { {  0.0f,  0.0f,  1.0f }, {  1.0f,  0.0f,  0.0f }, {  0.0f,  1.0f,  0.0f } }, // +Z 前面
        { {  0.0f,  0.0f, -1.0f }, { -1.0f,  0.0f,  0.0f }, {  0.0f,  1.0f,  0.0f } }, // -Z 背面
        { {  1.0f,  0.0f,  0.0f }, {  0.0f,  0.0f, -1.0f }, {  0.0f,  1.0f,  0.0f } }, // +X 右面
        { { -1.0f,  0.0f,  0.0f }, {  0.0f,  0.0f,  1.0f }, {  0.0f,  1.0f,  0.0f } }, // -X 左面
        { {  0.0f,  1.0f,  0.0f }, {  1.0f,  0.0f,  0.0f }, {  0.0f,  0.0f, -1.0f } }, // +Y 顶面
        { {  0.0f, -1.0f,  0.0f }, {  1.0f,  0.0f,  0.0f }, {  0.0f,  0.0f,  1.0f } }, // -Y 底面
    };

    for (const FFaceBasis& Face : Faces)
    {
        const uint32_t BaseVertex = static_cast<uint32_t>(Data.Vertices.size());
        const glm::vec3 Center = Face.Normal * Half;
        const glm::vec4 Tangent(Face.Right, 1.0f);

        FVertex V0{};
        V0.Position = Center - Face.Right * Half - Face.Up * Half;
        V0.U = 0.0f;
        V0.Normal = Face.Normal;
        V0.V = 1.0f;
        V0.Tangent = Tangent;

        FVertex V1{};
        V1.Position = Center + Face.Right * Half - Face.Up * Half;
        V1.U = 1.0f;
        V1.Normal = Face.Normal;
        V1.V = 1.0f;
        V1.Tangent = Tangent;

        FVertex V2{};
        V2.Position = Center + Face.Right * Half + Face.Up * Half;
        V2.U = 1.0f;
        V2.Normal = Face.Normal;
        V2.V = 0.0f;
        V2.Tangent = Tangent;

        FVertex V3{};
        V3.Position = Center - Face.Right * Half + Face.Up * Half;
        V3.U = 0.0f;
        V3.Normal = Face.Normal;
        V3.V = 0.0f;
        V3.Tangent = Tangent;

        Data.Vertices.push_back(V0);
        Data.Vertices.push_back(V1);
        Data.Vertices.push_back(V2);
        Data.Vertices.push_back(V3);

        Data.Indices.push_back(BaseVertex + 0);
        Data.Indices.push_back(BaseVertex + 1);
        Data.Indices.push_back(BaseVertex + 2);

        Data.Indices.push_back(BaseVertex + 0);
        Data.Indices.push_back(BaseVertex + 2);
        Data.Indices.push_back(BaseVertex + 3);
    }

    return Data;
}

FMeshData FMeshGenerator::CreateSubdividedCube(float InSize, uint32_t InSubdiv)
{
    const uint32_t Subdiv = std::max(InSubdiv, 1U);
    if (Subdiv == 1U)
    {
        return CreateCube(InSize);
    }

    FMeshData Data;
    const uint32_t Stride = Subdiv + 1U;
    Data.Vertices.reserve(static_cast<size_t>(6U) * Stride * Stride);
    Data.Indices.reserve(static_cast<size_t>(6U) * Subdiv * Subdiv * 6U);

    const float Half = InSize * 0.5f;

    struct FFaceBasis
    {
        glm::vec3 Normal;
        glm::vec3 Right;
        glm::vec3 Up;
    };

    const FFaceBasis Faces[6] =
    {
        { {  0.0f,  0.0f,  1.0f }, {  1.0f,  0.0f,  0.0f }, {  0.0f,  1.0f,  0.0f } }, // +Z
        { {  0.0f,  0.0f, -1.0f }, { -1.0f,  0.0f,  0.0f }, {  0.0f,  1.0f,  0.0f } }, // -Z
        { {  1.0f,  0.0f,  0.0f }, {  0.0f,  0.0f, -1.0f }, {  0.0f,  1.0f,  0.0f } }, // +X
        { { -1.0f,  0.0f,  0.0f }, {  0.0f,  0.0f,  1.0f }, {  0.0f,  1.0f,  0.0f } }, // -X
        { {  0.0f,  1.0f,  0.0f }, {  1.0f,  0.0f,  0.0f }, {  0.0f,  0.0f, -1.0f } }, // +Y
        { {  0.0f, -1.0f,  0.0f }, {  1.0f,  0.0f,  0.0f }, {  0.0f,  0.0f,  1.0f } }, // -Y
    };

    for (const FFaceBasis& Face : Faces)
    {
        const uint32_t BaseVertex = static_cast<uint32_t>(Data.Vertices.size());
        const glm::vec3 Center = Face.Normal * Half;
        const glm::vec4 Tangent(Face.Right, 1.0f);

        for (uint32_t Row = 0; Row <= Subdiv; ++Row)
        {
            const float T = static_cast<float>(Row) / static_cast<float>(Subdiv);
            const float Y = -Half + T * InSize;
            for (uint32_t Col = 0; Col <= Subdiv; ++Col)
            {
                const float S = static_cast<float>(Col) / static_cast<float>(Subdiv);
                const float X = -Half + S * InSize;

                FVertex Vertex{};
                Vertex.Position = Center + Face.Right * X + Face.Up * Y;
                Vertex.U = S;
                Vertex.Normal = Face.Normal;
                Vertex.V = 1.0f - T;
                Vertex.Tangent = Tangent;
                Data.Vertices.push_back(Vertex);
            }
        }

        for (uint32_t Row = 0; Row < Subdiv; ++Row)
        {
            for (uint32_t Col = 0; Col < Subdiv; ++Col)
            {
                const uint32_t I0 = BaseVertex + Row * Stride + Col;
                const uint32_t I1 = I0 + 1U;
                const uint32_t I2 = I0 + Stride;
                const uint32_t I3 = I2 + 1U;

                Data.Indices.push_back(I0);
                Data.Indices.push_back(I1);
                Data.Indices.push_back(I3);

                Data.Indices.push_back(I0);
                Data.Indices.push_back(I3);
                Data.Indices.push_back(I2);
            }
        }
    }

    return Data;
}

FMeshData FMeshGenerator::CreateSphere(float InRadius, uint32_t InSlices, uint32_t InStacks)
{
    const uint32_t Slices = std::max(InSlices, 3U);
    const uint32_t Stacks = std::max(InStacks, 2U);

    FMeshData Data;
    const uint32_t Stride = Slices + 1;
    Data.Vertices.reserve(static_cast<size_t>(Stacks + 1) * Stride);
    Data.Indices.reserve(static_cast<size_t>(Stacks) * Slices * 6);

    for (uint32_t Stack = 0; Stack <= Stacks; ++Stack)
    {
        const float V = static_cast<float>(Stack) / static_cast<float>(Stacks);
        const float Phi = V * PI; // 0 (+Y 北极) -> PI (-Y 南极)
        const float SinPhi = std::sin(Phi);
        const float CosPhi = std::cos(Phi);

        for (uint32_t Slice = 0; Slice <= Slices; ++Slice)
        {
            const float U = static_cast<float>(Slice) / static_cast<float>(Slices);
            const float Theta = U * TWO_PI;
            const float SinTheta = std::sin(Theta);
            const float CosTheta = std::cos(Theta);

            glm::vec3 Normal(SinPhi * CosTheta, CosPhi, SinPhi * SinTheta);
            Normal = glm::normalize(Normal);

            // 沿 +Theta 方向切线，保证与 Normal 严格正交
            glm::vec3 TangentDir(-SinTheta, 0.0f, CosTheta);

            FVertex Vertex{};
            Vertex.Position = Normal * InRadius;
            Vertex.U = U;
            Vertex.Normal = Normal;
            Vertex.V = V;
            Vertex.Tangent = glm::vec4(TangentDir, 1.0f);
            Data.Vertices.push_back(Vertex);
        }
    }

    // cross(+dTheta, +dPhi) == +Normal，因此 (I0, I1, I2) 与 (I1, I3, I2) 朝外 CCW
    for (uint32_t Stack = 0; Stack < Stacks; ++Stack)
    {
        for (uint32_t Slice = 0; Slice < Slices; ++Slice)
        {
            const uint32_t I0 = Stack * Stride + Slice;
            const uint32_t I1 = I0 + 1;
            const uint32_t I2 = I0 + Stride;
            const uint32_t I3 = I2 + 1;

            if (Stack > 0)
            {
                Data.Indices.push_back(I0);
                Data.Indices.push_back(I1);
                Data.Indices.push_back(I2);
            }
            if (Stack + 1 < Stacks)
            {
                Data.Indices.push_back(I1);
                Data.Indices.push_back(I3);
                Data.Indices.push_back(I2);
            }
        }
    }

    return Data;
}

FMeshData FMeshGenerator::CreateTorus(
    float InMajorRadius,
    float InMinorRadius,
    uint32_t InMajorSegs,
    uint32_t InMinorSegs)
{
    const uint32_t MajorSegs = std::max(InMajorSegs, 3U);
    const uint32_t MinorSegs = std::max(InMinorSegs, 3U);

    FMeshData Data;
    const uint32_t Stride = MinorSegs + 1;
    Data.Vertices.reserve(static_cast<size_t>(MajorSegs + 1) * Stride);
    Data.Indices.reserve(static_cast<size_t>(MajorSegs) * MinorSegs * 6);

    for (uint32_t Major = 0; Major <= MajorSegs; ++Major)
    {
        const float U = static_cast<float>(Major) / static_cast<float>(MajorSegs);
        const float Theta = U * TWO_PI;
        const float CosTheta = std::cos(Theta);
        const float SinTheta = std::sin(Theta);

        const glm::vec3 RadialDir(CosTheta, 0.0f, SinTheta);
        const glm::vec3 TangentDir(-SinTheta, 0.0f, CosTheta);

        for (uint32_t Minor = 0; Minor <= MinorSegs; ++Minor)
        {
            const float V = static_cast<float>(Minor) / static_cast<float>(MinorSegs);
            const float Phi = V * TWO_PI;
            const float CosPhi = std::cos(Phi);
            const float SinPhi = std::sin(Phi);

            const glm::vec3 Normal = glm::normalize(RadialDir * CosPhi + glm::vec3(0.0f, SinPhi, 0.0f));
            const glm::vec3 Position = RadialDir * (InMajorRadius + InMinorRadius * CosPhi)
                                     + glm::vec3(0.0f, InMinorRadius * SinPhi, 0.0f);

            FVertex Vertex{};
            Vertex.Position = Position;
            Vertex.U = U * 2.0f;
            Vertex.Normal = Normal;
            Vertex.V = V;
            Vertex.Tangent = glm::vec4(TangentDir, 1.0f);
            Data.Vertices.push_back(Vertex);
        }
    }

    // cross(+dPhi, +dTheta) == +Normal，故 (I0, I1, I2) 与 (I1, I3, I2) 朝外 CCW
    for (uint32_t Major = 0; Major < MajorSegs; ++Major)
    {
        for (uint32_t Minor = 0; Minor < MinorSegs; ++Minor)
        {
            const uint32_t I0 = Major * Stride + Minor;
            const uint32_t I1 = I0 + 1;
            const uint32_t I2 = I0 + Stride;
            const uint32_t I3 = I2 + 1;

            Data.Indices.push_back(I0);
            Data.Indices.push_back(I1);
            Data.Indices.push_back(I2);

            Data.Indices.push_back(I1);
            Data.Indices.push_back(I3);
            Data.Indices.push_back(I2);
        }
    }

    return Data;
}

FMeshData FMeshGenerator::CreateCylinder(float InRadius, float InHeight, uint32_t InSegs)
{
    const uint32_t Segs = std::max(InSegs, 3U);
    const float HalfHeight = InHeight * 0.5f;

    FMeshData Data;
    Data.Vertices.reserve(static_cast<size_t>(Segs + 1) * 4 + 2);
    Data.Indices.reserve(static_cast<size_t>(Segs) * 12);

    // 1. 侧面顶点 (顶环 + 底环)
    const uint32_t SideBase = static_cast<uint32_t>(Data.Vertices.size());
    for (uint32_t i = 0; i <= Segs; ++i)
    {
        const float U = static_cast<float>(i) / static_cast<float>(Segs);
        const float Theta = U * TWO_PI;
        const float CosTheta = std::cos(Theta);
        const float SinTheta = std::sin(Theta);

        const glm::vec3 Normal(CosTheta, 0.0f, SinTheta);
        const glm::vec4 Tangent(-SinTheta, 0.0f, CosTheta, 1.0f);

        FVertex TopVertex{};
        TopVertex.Position = glm::vec3(InRadius * CosTheta, HalfHeight, InRadius * SinTheta);
        TopVertex.U = U;
        TopVertex.Normal = Normal;
        TopVertex.V = 0.0f;
        TopVertex.Tangent = Tangent;

        FVertex BotVertex{};
        BotVertex.Position = glm::vec3(InRadius * CosTheta, -HalfHeight, InRadius * SinTheta);
        BotVertex.U = U;
        BotVertex.Normal = Normal;
        BotVertex.V = 1.0f;
        BotVertex.Tangent = Tangent;

        Data.Vertices.push_back(TopVertex);
        Data.Vertices.push_back(BotVertex);
    }

    for (uint32_t i = 0; i < Segs; ++i)
    {
        const uint32_t Top0 = SideBase + i * 2;
        const uint32_t Bot0 = Top0 + 1;
        const uint32_t Top1 = Top0 + 2;
        const uint32_t Bot1 = Top0 + 3;

        Data.Indices.push_back(Top0);
        Data.Indices.push_back(Top1);
        Data.Indices.push_back(Bot0);

        Data.Indices.push_back(Top1);
        Data.Indices.push_back(Bot1);
        Data.Indices.push_back(Bot0);
    }

    // 2. 顶盖 (+Y 法线)
    const uint32_t TopCenterIdx = static_cast<uint32_t>(Data.Vertices.size());
    {
        FVertex Center{};
        Center.Position = glm::vec3(0.0f, HalfHeight, 0.0f);
        Center.U = 0.5f;
        Center.Normal = glm::vec3(0.0f, 1.0f, 0.0f);
        Center.V = 0.5f;
        Center.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
        Data.Vertices.push_back(Center);
    }

    const uint32_t TopRingStart = static_cast<uint32_t>(Data.Vertices.size());
    for (uint32_t i = 0; i <= Segs; ++i)
    {
        const float Theta = static_cast<float>(i) / static_cast<float>(Segs) * TWO_PI;
        const float CosTheta = std::cos(Theta);
        const float SinTheta = std::sin(Theta);

        FVertex RingVertex{};
        RingVertex.Position = glm::vec3(InRadius * CosTheta, HalfHeight, InRadius * SinTheta);
        RingVertex.U = 0.5f + 0.5f * CosTheta;
        RingVertex.Normal = glm::vec3(0.0f, 1.0f, 0.0f);
        RingVertex.V = 0.5f + 0.5f * SinTheta;
        RingVertex.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
        Data.Vertices.push_back(RingVertex);
    }

    for (uint32_t i = 0; i < Segs; ++i)
    {
        Data.Indices.push_back(TopCenterIdx);
        Data.Indices.push_back(TopRingStart + i + 1);
        Data.Indices.push_back(TopRingStart + i);
    }

    // 3. 底盖 (-Y 法线)
    const uint32_t BotCenterIdx = static_cast<uint32_t>(Data.Vertices.size());
    {
        FVertex Center{};
        Center.Position = glm::vec3(0.0f, -HalfHeight, 0.0f);
        Center.U = 0.5f;
        Center.Normal = glm::vec3(0.0f, -1.0f, 0.0f);
        Center.V = 0.5f;
        Center.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
        Data.Vertices.push_back(Center);
    }

    const uint32_t BotRingStart = static_cast<uint32_t>(Data.Vertices.size());
    for (uint32_t i = 0; i <= Segs; ++i)
    {
        const float Theta = static_cast<float>(i) / static_cast<float>(Segs) * TWO_PI;
        const float CosTheta = std::cos(Theta);
        const float SinTheta = std::sin(Theta);

        FVertex RingVertex{};
        RingVertex.Position = glm::vec3(InRadius * CosTheta, -HalfHeight, InRadius * SinTheta);
        RingVertex.U = 0.5f + 0.5f * CosTheta;
        RingVertex.Normal = glm::vec3(0.0f, -1.0f, 0.0f);
        RingVertex.V = 0.5f - 0.5f * SinTheta;
        RingVertex.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
        Data.Vertices.push_back(RingVertex);
    }

    for (uint32_t i = 0; i < Segs; ++i)
    {
        Data.Indices.push_back(BotCenterIdx);
        Data.Indices.push_back(BotRingStart + i);
        Data.Indices.push_back(BotRingStart + i + 1);
    }

    return Data;
}

FMeshData FMeshGenerator::CreatePlane(float InWidth, float InDepth, float InUvScale)
{
    const float HalfW = InWidth * 0.5f;
    const float HalfD = InDepth * 0.5f;
    const glm::vec3 Normal(0.0f, 1.0f, 0.0f);
    const glm::vec4 Tangent(1.0f, 0.0f, 0.0f, 1.0f);

    FMeshData Data;
    Data.Vertices =
    {
        { { -HalfW, 0.0f,  HalfD }, 0.0f,      Normal, InUvScale, Tangent },
        { {  HalfW, 0.0f,  HalfD }, InUvScale, Normal, InUvScale, Tangent },
        { {  HalfW, 0.0f, -HalfD }, InUvScale, Normal, 0.0f,      Tangent },
        { { -HalfW, 0.0f, -HalfD }, 0.0f,      Normal, 0.0f,      Tangent },
    };

    // cross(V1 - V0, V2 - V0) == (0, +W*D, 0) == +Y 朝上 CCW
    Data.Indices = { 0, 1, 2, 0, 2, 3 };
    return Data;
}
