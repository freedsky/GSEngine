#include "foundation/TerrainFixture.h"

#include <algorithm>
#include <cmath>

namespace gs {
namespace {

float Smoothstep(float edge0, float edge1, float x) noexcept {
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// 未被中央广场压平前的原始高度场（纯解析式，方便与场景作者/测试手算对照）。
float RawHeight(float x, float z) noexcept {
    // 起伏丘陵：三组正弦叠加（约 0.8 m 量级起伏）。
    const float rolling = 1.15f * std::sin(x * 0.13f) * std::cos(z * 0.11f) +
                          0.65f * std::sin((x + z) * 0.085f + 0.7f) +
                          0.30f * std::sin(x * 0.27f - z * 0.21f);
    float h = rolling;

    // 北侧远山脊：z 从 -10 到 -26 平滑抬升，再加横向起伏。
    const float ridge = Smoothstep(0.0f, 1.0f, std::clamp((-z - 10.0f) / 16.0f, 0.0f, 1.0f));
    h += ridge * (4.5f + 1.4f * std::sin(x * 0.18f + 1.1f));

    // 聚光洞穴盆地：中心 (-11, -7)，半径 2→6.5 平滑下沉 2.4 m，外缘 d≈7 处环形岩唇 +1.1 m。
    const float dx = x + 11.0f;
    const float dz = z + 7.0f;
    const float d = std::sqrt(dx * dx + dz * dz);
    const float bowl = 1.0f - Smoothstep(2.0f, 6.5f, d);
    h -= bowl * 2.4f;
    const float ring = (d - 7.0f) / 1.8f;
    h += 1.1f * std::exp(-ring * ring);

    // 远南缓坡（z > 8 逐渐抬起）。
    h += 0.9f * std::sin(z * 0.06f - x * 0.05f + 2.0f) * Smoothstep(8.0f, 24.0f, z);
    return h;
}

} // namespace

float TerrainHeight(float worldX, float worldZ) noexcept {
    // 中央广场：半径 5 m 内完全平坦到 RawHeight(0,0)，5→9 m 平滑接回丘陵。
    const float r = std::sqrt(worldX * worldX + worldZ * worldZ);
    const float flat = 1.0f - Smoothstep(5.0f, 9.0f, r);
    const float plaza = RawHeight(0.0f, 0.0f);
    return RawHeight(worldX, worldZ) * (1.0f - flat) + plaza * flat;
}

glm::vec3 TerrainNormal(float worldX, float worldZ) noexcept {
    constexpr float kStep = 0.25f;
    const float hL = TerrainHeight(worldX - kStep, worldZ);
    const float hR = TerrainHeight(worldX + kStep, worldZ);
    const float hD = TerrainHeight(worldX, worldZ - kStep);
    const float hU = TerrainHeight(worldX, worldZ + kStep);
    const glm::vec3 normal{-((hR - hL) / (2.0f * kStep)), 1.0f,
                           -((hU - hD) / (2.0f * kStep))};
    const float length = glm::length(normal);
    return length > 1.0e-6f ? normal / length : glm::vec3{0.0f, 1.0f, 0.0f};
}

MeshData MakeTerrainMeshData() {
    MeshData data;
    const int gridSize = kTerrainGridSize;
    const int cellsPerSide = gridSize - 1;
    const float halfExtent = kTerrainWorldExtent * 0.5f;

    data.vertices.resize(static_cast<std::size_t>(gridSize) * static_cast<std::size_t>(gridSize));
    for (int row = 0; row < gridSize; ++row) {
        const float v = static_cast<float>(row) / static_cast<float>(cellsPerSide);
        const float z = -halfExtent + v * kTerrainWorldExtent;
        for (int col = 0; col < gridSize; ++col) {
            const float u = static_cast<float>(col) / static_cast<float>(cellsPerSide);
            const float x = -halfExtent + u * kTerrainWorldExtent;
            MeshVertex& vertex =
                data.vertices[static_cast<std::size_t>(row) * static_cast<std::size_t>(gridSize) +
                              static_cast<std::size_t>(col)];
            vertex.position = glm::vec3{x, TerrainHeight(x, z), z};
            vertex.normal = TerrainNormal(x, z);
            vertex.uv = glm::vec2{u, v};
        }
    }

    data.indices.reserve(static_cast<std::size_t>(cellsPerSide) *
                         static_cast<std::size_t>(cellsPerSide) * 6u);
    for (int row = 0; row < cellsPerSide; ++row) {
        for (int col = 0; col < cellsPerSide; ++col) {
            const u32 topLeft = static_cast<u32>(row * gridSize + col);
            const u32 topRight = topLeft + 1u;
            const u32 bottomLeft = static_cast<u32>((row + 1) * gridSize + col);
            const u32 bottomRight = bottomLeft + 1u;
            // 逆时针绕序（从 +Y 俯视）：上左 → 下左 → 上右 / 上右 → 下左 → 下右。
            data.indices.push_back(topLeft);
            data.indices.push_back(bottomLeft);
            data.indices.push_back(topRight);
            data.indices.push_back(topRight);
            data.indices.push_back(bottomLeft);
            data.indices.push_back(bottomRight);
        }
    }
    return data;
}

} // namespace gs
