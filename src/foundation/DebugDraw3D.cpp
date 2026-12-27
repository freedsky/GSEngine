#include "foundation/DebugDraw3D.h"

#include <algorithm>
#include <cmath>

// glm::two_pi 在 gtc 扩展里，核心 glm.hpp 不含。
#include <glm/gtc/constants.hpp>

#include "core/Log.h"
#include "foundation/PrimitiveMeshCache.h"
#include "render/Mesh.h"
#include "render/Renderer3D.h"

namespace gs {
namespace {

u32 g_WarnedNoMesh = 0;

} // namespace

void DebugDraw3D::Begin(IRenderer3D& renderer) noexcept {
    m_Renderer = &renderer;
    m_Mesh = PrimitiveMeshCache::Box();
    m_Submitted = 0;
    if (m_Mesh == nullptr) {
        if (g_WarnedNoMesh == 0) {
            g_WarnedNoMesh = 1;
            GS_LOG_WARN("DebugDraw3D: 单位立方体网格不可用，3D 物理线框本帧跳过");
        }
    }
}

void DebugDraw3D::End() noexcept {
    m_Renderer = nullptr;
    m_Mesh = nullptr;
}

void DebugDraw3D::Line(const glm::vec3& from, const glm::vec3& to, const glm::vec4& color,
                       float thickness) {
    if (!Ready() || !(thickness > 0.0f)) {
        return;
    }
    const glm::vec3 delta = to - from;
    const float length = glm::length(delta);
    if (!(length > 1.0e-6f) || !std::isfinite(length)) {
        return;
    }
    const glm::vec3 dir = delta / length;
    // 构造右手正交基 [x y z]，让局部 +Z 指向线段方向；单位立方体沿 Z 拉长。
    const glm::vec3 reference = std::fabs(dir.y) < 0.999f ? glm::vec3{0.0f, 1.0f, 0.0f}
                                                         : glm::vec3{1.0f, 0.0f, 0.0f};
    const glm::vec3 xAxis = glm::normalize(glm::cross(reference, dir));
    const glm::vec3 yAxis = glm::cross(dir, xAxis);

    glm::mat4 model{1.0f};
    model[0] = glm::vec4{xAxis * thickness, 0.0f};
    model[1] = glm::vec4{yAxis * thickness, 0.0f};
    model[2] = glm::vec4{dir * length, 0.0f};
    model[3] = glm::vec4{(from + to) * 0.5f, 1.0f};
    // 3D 渲染器不透明绘制（alpha 不参与混合），只传 rgb。
    if (m_Unlit) {
        m_Renderer->DrawMeshUnlit(*m_Mesh, model, nullptr,
                                  glm::vec4{color.r, color.g, color.b, 1.0f});
    } else {
        m_Renderer->DrawMesh(*m_Mesh, model, nullptr, glm::vec4{color.r, color.g, color.b, 1.0f});
    }
    ++m_Submitted;
}

void DebugDraw3D::Box(const glm::vec3& center, const glm::vec3& size, const glm::quat& rotation,
                      const glm::vec4& color, float thickness) {
    if (!Ready() || !(size.x > 0.0f) || !(size.y > 0.0f) || !(size.z > 0.0f)) {
        return;
    }
    const glm::vec3 half = size * 0.5f;
    const glm::quat normalized = glm::normalize(rotation);
    glm::vec3 corners[8];
    for (int i = 0; i < 8; ++i) {
        const glm::vec3 local{(i & 1) != 0 ? half.x : -half.x,
                              (i & 2) != 0 ? half.y : -half.y,
                              (i & 4) != 0 ? half.z : -half.z};
        corners[i] = center + normalized * local;
    }
    static constexpr int kEdges[12][2] = {
        {0, 1}, {2, 3}, {4, 5}, {6, 7}, // 沿 X 的四条
        {0, 2}, {1, 3}, {4, 6}, {5, 7}, // 沿 Y 的四条
        {0, 4}, {1, 5}, {2, 6}, {3, 7}, // 沿 Z 的四条
    };
    for (const auto& edge : kEdges) {
        Line(corners[edge[0]], corners[edge[1]], color, thickness);
    }
}

void DebugDraw3D::Sphere(const glm::vec3& center, float radius, const glm::vec4& color,
                         int segments, float thickness) {
    if (!Ready() || !(radius > 0.0f) || !std::isfinite(radius)) {
        return;
    }
    const int count = std::clamp(segments, 6, 64);
    const float step = glm::two_pi<float>() / static_cast<float>(count);
    // 三个坐标平面各一圈大圆。
    for (int plane = 0; plane < 3; ++plane) {
        glm::vec3 previous{};
        for (int i = 0; i <= count; ++i) {
            const float angle = step * static_cast<float>(i % count);
            const float c = radius * std::cos(angle);
            const float s = radius * std::sin(angle);
            glm::vec3 point{};
            switch (plane) {
                case 0:
                    point = center + glm::vec3{c, s, 0.0f};
                    break;
                case 1:
                    point = center + glm::vec3{c, 0.0f, s};
                    break;
                default:
                    point = center + glm::vec3{0.0f, c, s};
                    break;
            }
            if (i > 0) {
                Line(previous, point, color, thickness);
            }
            previous = point;
        }
    }
}

void DebugDraw3D::Capsule(const glm::vec3& center, float radius, float height,
                          const glm::quat& rotation, const glm::vec4& color, int segments,
                          float thickness) {
    if (!Ready() || !(radius > 0.0f) || !(height > 0.0f) || !std::isfinite(radius) ||
        !std::isfinite(height)) {
        return;
    }
    const int count = std::clamp(segments, 6, 64);
    const float halfSegment = std::max(height * 0.5f - radius, 0.0f);
    const glm::quat normalized = glm::normalize(rotation);
    const float step = glm::two_pi<float>() / static_cast<float>(count);
    glm::vec3 bottom[64];
    glm::vec3 top[64];
    const int stored = std::min(count, 64);
    for (int i = 0; i < stored; ++i) {
        const float angle = step * static_cast<float>(i);
        const float x = radius * std::cos(angle);
        const float z = radius * std::sin(angle);
        bottom[i] = center + normalized * glm::vec3{x, -halfSegment, z};
        top[i] = center + normalized * glm::vec3{x, halfSegment, z};
    }
    for (int i = 0; i < stored; ++i) {
        const int next = (i + 1) % stored;
        Line(bottom[i], bottom[next], color, thickness);
        Line(top[i], top[next], color, thickness);
    }
    for (int i = 0; i < stored; i += std::max(stored / 4, 1)) {
        Line(bottom[i], top[i], color, thickness);
    }
}

void DebugDraw3D::Cylinder(const glm::vec3& center, float radius, float height,
                           const glm::quat& rotation, const glm::vec4& color, int segments,
                           float thickness) {
    if (!Ready() || !(radius > 0.0f) || !(height > 0.0f) || !std::isfinite(radius) ||
        !std::isfinite(height)) {
        return;
    }
    const int count = std::clamp(segments, 6, 64);
    const float halfHeight = height * 0.5f;
    const glm::quat normalized = glm::normalize(rotation);
    const float step = glm::two_pi<float>() / static_cast<float>(count);
    glm::vec3 bottom[64];
    glm::vec3 top[64];
    const int stored = std::min(count, 64);
    for (int i = 0; i < stored; ++i) {
        const float angle = step * static_cast<float>(i);
        const float x = radius * std::cos(angle);
        const float z = radius * std::sin(angle);
        bottom[i] = center + normalized * glm::vec3{x, -halfHeight, z};
        top[i] = center + normalized * glm::vec3{x, halfHeight, z};
    }
    for (int i = 0; i < stored; ++i) {
        const int next = (i + 1) % stored;
        Line(bottom[i], bottom[next], color, thickness);
        Line(top[i], top[next], color, thickness);
    }
    for (int i = 0; i < stored; i += std::max(stored / 4, 1)) {
        Line(bottom[i], top[i], color, thickness);
    }
}

void DebugDraw3D::Plane(const glm::vec3& point, const glm::vec3& normal, float halfSize,
                       const glm::vec4& color, float thickness) {
    if (!Ready() || !(halfSize > 0.0f) || !std::isfinite(halfSize)) {
        return;
    }
    const float normalLength = glm::length(normal);
    if (!(normalLength > 1.0e-6f) || !std::isfinite(normalLength)) {
        return;
    }
    const glm::vec3 n = normal / normalLength;
    const glm::vec3 reference = std::fabs(n.y) < 0.999f ? glm::vec3{0.0f, 1.0f, 0.0f}
                                                        : glm::vec3{1.0f, 0.0f, 0.0f};
    const glm::vec3 tangent = glm::normalize(glm::cross(reference, n));
    const glm::vec3 bitangent = glm::cross(n, tangent);
    constexpr int kCells = 4;
    for (int i = 0; i <= kCells; ++i) {
        const float t = -halfSize + (2.0f * halfSize) * static_cast<float>(i) /
                                        static_cast<float>(kCells);
        // 沿两方向铺网格，边框由最外侧行列自然覆盖。
        Line(point + tangent * (-halfSize) + bitangent * t,
             point + tangent * halfSize + bitangent * t, color, thickness);
        Line(point + bitangent * (-halfSize) + tangent * t,
             point + bitangent * halfSize + tangent * t, color, thickness);
    }
    Line(point, point + n * (halfSize * 0.35f), color, thickness);
}

void DebugDraw3D::MeshWireframe(const glm::vec3& origin, const glm::quat& rotation,
                                const glm::vec3* vertices, u32 vertexCount, const u32* indices,
                                u32 indexCount, const glm::vec4& color, float thickness) {
    if (!Ready() || vertices == nullptr || indices == nullptr || vertexCount == 0) {
        return;
    }
    const glm::quat normalized = glm::normalize(rotation);
    for (u32 i = 0; i + 2 < indexCount; i += 3) {
        const u32 ia = indices[i];
        const u32 ib = indices[i + 1];
        const u32 ic = indices[i + 2];
        if (ia >= vertexCount || ib >= vertexCount || ic >= vertexCount) {
            continue;
        }
        const glm::vec3 a = origin + normalized * vertices[ia];
        const glm::vec3 b = origin + normalized * vertices[ib];
        const glm::vec3 c = origin + normalized * vertices[ic];
        Line(a, b, color, thickness);
        Line(b, c, color, thickness);
        Line(c, a, color, thickness);
    }
}

} // namespace gs
