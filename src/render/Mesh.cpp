#include "render/Mesh.h"

#include <algorithm>
#include <cstddef>
#include <utility>

#include "core/Log.h"
#include "render/Buffer.h"

namespace gs {
namespace {

// 顶点属性 location，与 mesh.vert 对齐。
constexpr u32 kPositionLocation = 0;
constexpr u32 kNormalLocation = 1;
constexpr u32 kUvLocation = 2;
constexpr u32 kWeightsLocation = 3;

} // namespace

Mesh::~Mesh() {
    // 释放顺序：先顶点数组（引用缓冲），再索引/顶点缓冲（shared_ptr 归零时销毁后端对象）。
    m_VertexArray.reset();
    m_IndexBuffer.reset();
    m_VertexBuffer.reset();
}

bool Mesh::IsValid() const noexcept {
    return m_VertexArray != nullptr && m_VertexBuffer != nullptr && m_IndexBuffer != nullptr &&
           m_IndexCount > 0;
}

std::shared_ptr<Mesh> Mesh::Create(const MeshData& data) {
    if (data.vertices.empty()) {
        GS_LOG_ERROR("Mesh: 顶点数据为空");
        return nullptr;
    }
    if (data.indices.empty()) {
        GS_LOG_ERROR("Mesh: 索引数据为空");
        return nullptr;
    }
    constexpr std::size_t kMaxIndex = static_cast<std::size_t>(-1);
    if (data.vertices.size() > kMaxIndex / sizeof(MeshVertex)) {
        GS_LOG_ERROR("Mesh: 顶点数 {} 过大", data.vertices.size());
        return nullptr;
    }

    // 索引必须落在顶点范围内，否则 GPU 读取越界（GL 未定义行为 / VK 校验错误）。
    for (const u32 index : data.indices) {
        if (static_cast<std::size_t>(index) >= data.vertices.size()) {
            GS_LOG_ERROR("Mesh: 索引 {} 越界（顶点数 {}）", index, data.vertices.size());
            return nullptr;
        }
    }

    auto vertexBuffer = CreateVertexBuffer(BufferUsage::Static);
    auto indexBuffer = CreateIndexBuffer(BufferUsage::Static);
    auto vertexArray = CreateVertexArray();
    if (!vertexBuffer || !indexBuffer || !vertexArray) {
        GS_LOG_ERROR("Mesh: 缓冲/顶点数组创建失败（图形后端尚未初始化？）");
        return nullptr;
    }

    // 先挂缓冲再描述属性（GL 的 glVertexAttribPointer 记录到当前绑定的 VAO + VBO）。
    vertexArray->SetVertexBuffer(vertexBuffer);
    vertexArray->SetIndexBuffer(indexBuffer);

    const u32 stride = static_cast<u32>(sizeof(MeshVertex));
    vertexArray->AddAttribute(kPositionLocation, ShaderDataType::Float3, false, stride,
                              offsetof(MeshVertex, position));
    vertexArray->AddAttribute(kNormalLocation, ShaderDataType::Float3, false, stride,
                              offsetof(MeshVertex, normal));
    vertexArray->AddAttribute(kUvLocation, ShaderDataType::Float2, false, stride,
                              offsetof(MeshVertex, uv));
    vertexArray->AddAttribute(kWeightsLocation, ShaderDataType::UByte4, true, stride,
                              offsetof(MeshVertex, weights));

    const std::size_t vertexBytes = data.vertices.size() * sizeof(MeshVertex);
    vertexBuffer->SetData(data.vertices.data(), vertexBytes);
    indexBuffer->SetData(data.indices.data(), data.indices.size());

    // 上传失败的统一判据：两个后端成功时 Size/Count 与请求一致（VK 静态上传失败保留旧值 0）。
    if (vertexBuffer->Size() != vertexBytes || indexBuffer->Count() != data.indices.size()) {
        GS_LOG_ERROR("Mesh: 顶点/索引上传失败（顶点 {} 字节，索引 {} 个）", vertexBytes,
                     data.indices.size());
        return nullptr;
    }

    auto mesh = std::make_shared<Mesh>();
    mesh->m_VertexBuffer = std::move(vertexBuffer);
    mesh->m_IndexBuffer = std::move(indexBuffer);
    mesh->m_VertexArray = std::move(vertexArray);
    mesh->m_VertexCount = data.vertices.size();
    mesh->m_IndexCount = data.indices.size();
    return mesh;
}

MeshData MakeBoxMeshData(const glm::vec3& size) {
    const glm::vec3 half = size * 0.5f;

    // 6 个面：法线、4 个角（逆时针，从外侧看）与对应 UV。
    struct Face {
        glm::vec3 normal;
        glm::vec3 corner[4];
        glm::vec2 uv[4];
    };
    const Face faces[6] = {
        // +X
        {{1.0f, 0.0f, 0.0f},
         {{half.x, -half.y, -half.z}, {half.x, -half.y, half.z},
          {half.x, half.y, half.z}, {half.x, half.y, -half.z}},
         {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
        // -X
        {{-1.0f, 0.0f, 0.0f},
         {{-half.x, -half.y, half.z}, {-half.x, -half.y, -half.z},
          {-half.x, half.y, -half.z}, {-half.x, half.y, half.z}},
         {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
        // +Y
        {{0.0f, 1.0f, 0.0f},
         {{-half.x, half.y, -half.z}, {half.x, half.y, -half.z},
          {half.x, half.y, half.z}, {-half.x, half.y, half.z}},
         {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}}},
        // -Y
        {{0.0f, -1.0f, 0.0f},
         {{-half.x, -half.y, half.z}, {half.x, -half.y, half.z},
          {half.x, -half.y, -half.z}, {-half.x, -half.y, -half.z}},
         {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}}},
        // +Z
        {{0.0f, 0.0f, 1.0f},
         {{-half.x, -half.y, half.z}, {half.x, -half.y, half.z},
          {half.x, half.y, half.z}, {-half.x, half.y, half.z}},
         {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
        // -Z
        {{0.0f, 0.0f, -1.0f},
         {{half.x, -half.y, -half.z}, {-half.x, -half.y, -half.z},
          {-half.x, half.y, -half.z}, {half.x, half.y, -half.z}},
         {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
    };

    MeshData data;
    data.vertices.reserve(24);
    data.indices.reserve(36);
    for (const Face& face : faces) {
        const u32 base = static_cast<u32>(data.vertices.size());
        for (int i = 0; i < 4; ++i) {
            data.vertices.push_back(MeshVertex{face.corner[i], face.normal, face.uv[i]});
        }
        // 逆时针绕序（从外侧看）：0-1-2 / 0-2-3。
        data.indices.push_back(base + 0);
        data.indices.push_back(base + 1);
        data.indices.push_back(base + 2);
        data.indices.push_back(base + 0);
        data.indices.push_back(base + 2);
        data.indices.push_back(base + 3);
    }
    return data;
}

MeshData MakePlaneMeshData(float width, float depth, int subdivisions) {
    const int cells = std::max(1, subdivisions);
    MeshData data;
    data.vertices.reserve(static_cast<std::size_t>((cells + 1) * (cells + 1)));
    data.indices.reserve(static_cast<std::size_t>(cells * cells * 6));

    for (int z = 0; z <= cells; ++z) {
        const float tz = static_cast<float>(z) / static_cast<float>(cells);
        for (int x = 0; x <= cells; ++x) {
            const float tx = static_cast<float>(x) / static_cast<float>(cells);
            MeshVertex vertex;
            vertex.position = glm::vec3{(tx - 0.5f) * width, 0.0f, (tz - 0.5f) * depth};
            vertex.normal = glm::vec3{0.0f, 1.0f, 0.0f};
            vertex.uv = glm::vec2{tx, tz};
            data.vertices.push_back(vertex);
        }
    }

    for (int z = 0; z < cells; ++z) {
        for (int x = 0; x < cells; ++x) {
            const u32 row0 = static_cast<u32>(z * (cells + 1) + x);
            const u32 row1 = row0 + static_cast<u32>(cells + 1);
            // 逆时针（从 +Y 俯视）：row0/x → row1/x → row1/x+1 → row0/x+1
            data.indices.push_back(row0);
            data.indices.push_back(row1);
            data.indices.push_back(row1 + 1);
            data.indices.push_back(row0);
            data.indices.push_back(row1 + 1);
            data.indices.push_back(row0 + 1);
        }
    }
    return data;
}

MeshData MakeQuadMeshData(float width, float height) {
    const float hw = width * 0.5f;
    const float hh = height * 0.5f;
    MeshData data;
    data.vertices.resize(4);
    data.vertices[0] = MeshVertex{glm::vec3{-hw, -hh, 0.0f}, glm::vec3{0.0f, 0.0f, 1.0f},
                                  glm::vec2{0.0f, 1.0f}};
    data.vertices[1] = MeshVertex{glm::vec3{hw, -hh, 0.0f}, glm::vec3{0.0f, 0.0f, 1.0f},
                                  glm::vec2{1.0f, 1.0f}};
    data.vertices[2] = MeshVertex{glm::vec3{hw, hh, 0.0f}, glm::vec3{0.0f, 0.0f, 1.0f},
                                  glm::vec2{1.0f, 0.0f}};
    data.vertices[3] = MeshVertex{glm::vec3{-hw, hh, 0.0f}, glm::vec3{0.0f, 0.0f, 1.0f},
                                  glm::vec2{0.0f, 0.0f}};
    data.indices = {0, 1, 2, 0, 2, 3};
    return data;
}

} // namespace gs
