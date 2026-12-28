#pragma once

#include <cstddef>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"

namespace gs {

class IVertexBuffer;
class IIndexBuffer;
class IVertexArray;

// 3D 网格的标准顶点布局（36 字节，4 字节对齐）：
//   location 0: position (vec3)
//   location 1: normal   (vec3)
//   location 2: uv       (vec2)
//   location 3: weights  (u8vec4 / normalized UNORM，4 层权重，默认 layer0=255)
// 属性 location 与 assets/shaders/{gl,vk}/mesh.vert 的 layout(location = N) 一一对应。
struct MeshVertex {
    glm::vec3 position{0.0f, 0.0f, 0.0f};
    glm::vec3 normal{0.0f, 1.0f, 0.0f};
    glm::vec2 uv{0.0f, 0.0f};
    glm::u8vec4 weights{255, 0, 0, 0};
};

static_assert(sizeof(MeshVertex) == 36, "MeshVertex 必须保持 36 字节（4 字节对齐）");

// CPU 侧网格数据：用于程序化生成（MakeBoxMeshData / MakePlaneMeshData）后交给 Mesh::Create。
struct MeshData {
    std::vector<MeshVertex> vertices;
    std::vector<u32> indices;
};

// GPU 网格：把"顶点缓冲 + 索引缓冲 + 顶点数组"三件套打包成一个稳定对象。
//
// 为什么不在 render 层新增 GPU 资源接口：
//   现有 IVertexBuffer / IIndexBuffer / IVertexArray 已经覆盖静态网格所需的全部能力
//   （GL 与 VK 的 Static 路径都已实现 staging / barrier），Mesh 只是它们的组合，
//   让 3D 渲染器与上层不必重复管理三份 shared_ptr。
//
// 生命周期：Mesh 由调用方（std::shared_ptr<Mesh>）持有；create 时必须已激活图形后端。
class Mesh {
public:
    Mesh() = default;
    ~Mesh();

    Mesh(const Mesh&) = delete;
    Mesh& operator=(const Mesh&) = delete;

    // 用 CPU 数据创建 GPU 资源（静态顶点/索引缓冲 + 顶点数组）。
    // 失败写 ERROR 日志并返回 nullptr；空数据、非 4 字节对齐无关（顶点大小固定 36）。
    [[nodiscard]] static std::shared_ptr<Mesh> Create(const MeshData& data);

    [[nodiscard]] const IVertexArray* VertexArray() const noexcept { return m_VertexArray.get(); }
    [[nodiscard]] std::size_t IndexCount() const noexcept { return m_IndexCount; }
    [[nodiscard]] std::size_t VertexCount() const noexcept { return m_VertexCount; }
    [[nodiscard]] bool IsValid() const noexcept;

private:
    std::shared_ptr<IVertexBuffer> m_VertexBuffer;
    std::shared_ptr<IIndexBuffer> m_IndexBuffer;
    std::shared_ptr<IVertexArray> m_VertexArray;
    std::size_t m_VertexCount = 0;
    std::size_t m_IndexCount = 0;
};

// ---- 程序化几何（MVP 不引入模型加载器，示例与探针都用它们）----

// 轴对齐立方体，中心在原点，边长为 size.x / size.y / size.z。
// 每个面 4 个独立顶点（各自法线与 0..1 UV），共 24 顶点 / 36 索引 / 12 三角形。
[[nodiscard]] MeshData MakeBoxMeshData(const glm::vec3& size = glm::vec3{1.0f, 1.0f, 1.0f});

// 水平面（XZ 平面，y = 0，法线 +Y），以原点为中心，宽 width（X）深 depth（Z）。
// subdivisions >= 1：每方向细分数（用于 1×1 平面或棋盘格地面）。
// UV：u 沿 +X 从 0 到 1，v 沿 +Z 从 0 到 1。
[[nodiscard]] MeshData MakePlaneMeshData(float width = 1.0f, float depth = 1.0f,
                                         int subdivisions = 1);

// 面向 +Z 的 XY 平面单位四边形（中心原点，宽 width 高 height），法线 +Z、UV (0,0)=左上。
// 供 3D UI 用：外层用模型矩阵把单位四边形缩放/摆放到世界平面。
[[nodiscard]] MeshData MakeQuadMeshData(float width = 1.0f, float height = 1.0f);

} // namespace gs
