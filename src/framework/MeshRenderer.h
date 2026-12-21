#pragma once

#include <string>
#include <string_view>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "framework/Component.h"

namespace gs {

class Mesh;
class ITexture;

// ---- MeshRenderer -----------------------------------------------------------
// "把这个实体画成一个 3D 网格。" 位置/旋转/缩放来自 Transform，这里只管"长什么样"。
//
// 与 SpriteRenderer 同构的约定：
//   - 纹理是「路径 + 非拥有指针」两段式：texturePath 进存档，运行时 texture 由宿主
//     （编辑器 SceneTextureBinder / 游戏加载路径）回填；场景不加载也不销毁纹理；
//   - mesh 是运行时借用指针：共享 Mesh 由 foundation::PrimitiveMeshCache 持有，
//     同样由宿主回填（不进存档，不进 ToJson）；
//   - size 是模型尺寸，经模型矩阵缩放（WorldMatrix × Scale(size)），不进网格缓存 key——
//     单位图元 Mesh 全局只有一份。
class MeshRenderer final : public Component {
public:
    enum class Primitive : u8 {
        Box,   // 单位立方体（中心原点，边长 1）
        Plane, // 单位平面（XZ 平面，y=0，法线 +Y，1×1）
    };

    [[nodiscard]] std::string_view TypeName() const noexcept override { return "MeshRenderer"; }

    Primitive primitive = Primitive::Box;
    glm::vec3 size{1.0f, 1.0f, 1.0f};

    std::string texturePath;
    const ITexture* texture = nullptr; // 非拥有：归 ResourceManager

    // 非拥有：归 PrimitiveMeshCache（或宿主网格缓存）；nullptr 表示尚未回填。
    const Mesh* mesh = nullptr;

    glm::vec4 color{1.0f, 1.0f, 1.0f, 1.0f};

    // 图元名 ⇄ 序列化字符串（"box" / "plane"）。未识别值由 FromJson 回落 Box + 告警一次。
    [[nodiscard]] static const char* PrimitiveName(Primitive primitive) noexcept;

    // 模型矩阵：实体世界矩阵 × Scale(size)（尺寸走矩阵缩放，单位图元 Mesh 全局共享）。
    // Scene::CollectDrawables、3D 拾取与选中框共用这一处口径。
    [[nodiscard]] glm::mat4 ModelMatrix(const glm::mat4& worldMatrix) const;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs
