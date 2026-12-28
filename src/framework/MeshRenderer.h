#pragma once

#include <array>
#include <memory>
#include <string>
#include <string_view>

#include <glm/glm.hpp>

#include "assets/AssetRef.h"
#include "core/Types.h"
#include "framework/Component.h"

namespace gs {

class Mesh;
class Model;
class ITexture;

// ---- MeshRenderer -----------------------------------------------------------
// "把这个实体画成一个 3D 网格。" 位置/旋转/缩放来自 Transform，这里只管"长什么样"。
//
// 与 SpriteRenderer 同构的约定：
//   - 纹理是「路径 + 非拥有指针」两段式：texturePath 进存档，运行时 texture 由宿主
//     （编辑器 SceneTextureBinder / 游戏加载路径）回填；场景不加载也不销毁纹理；
//   - mesh 是运行时借用指针：共享 Mesh 由 foundation::PrimitiveMeshCache 持有，
//     同样由宿主回填（不进存档，不进 ToJson）；
//   - modelPath 非空时改用导入模型（M10）：model 是运行时借用指针（归 foundation::ModelCache），
//     同样由宿主回填；一个 MeshRenderer 代表整个模型，Scene 收集时按子网格展开多条 MeshDrawItem；
//   - size 是模型尺寸，经模型矩阵缩放（WorldMatrix × Scale(size)），不进网格缓存 key——
//     单位图元 Mesh 全局只有一份。
//   - textureRef/modelRef 额外携带稳定 guid（可选），供按 guid 解析与旧档兼容。
class MeshRenderer final : public Component {
public:
    enum class Primitive : u8 {
        Box,     // 单位立方体（中心原点，边长 1）
        Plane,   // 单位平面（XZ 平面，y=0，法线 +Y，1×1）
        Terrain, // M15.6 地形夹具（foundation/TerrainFixture.h：64×64 m，512×512 顶点）
    };

    [[nodiscard]] std::string_view TypeName() const noexcept override { return "MeshRenderer"; }

    Primitive primitive = Primitive::Box;
    glm::vec3 size{1.0f, 1.0f, 1.0f};

    std::string texturePath;
    const ITexture* texture = nullptr; // 非拥有：归 ResourceManager
    AssetRef textureRef;               // 稳定标识（id 可空）

    // 非拥有：归 PrimitiveMeshCache（或宿主网格缓存）；nullptr 表示尚未回填。
    const Mesh* mesh = nullptr;

    // M16.3：宿主自建并持有所有权的运行时网格（如流送地形 patch）。非空时优先于
    // primitive 缓存：SceneTextureBinder 不再用图元缓存覆盖 mesh；不进存档、不参与序列化。
    std::shared_ptr<Mesh> ownedMesh;

    // 模型来源（与 primitive 二选一）：非空时忽略 primitive/size 的图元形状，
    // size 仍作为整体等比/非等比缩放乘进模型矩阵；纹理字段作为材质缺贴图时的回退。
    std::string modelPath;            // 相对资源根（如 "models/hero.glb"）或绝对路径；进存档
    const Model* model = nullptr;     // 非拥有：归 foundation::ModelCache；由宿主回填
    AssetRef modelRef;                // 稳定标识（id 可空）

    glm::vec4 color{1.0f, 1.0f, 1.0f, 1.0f};

    // M15.1.4：是否接收场景光照（false = 自发光口径，直接输出 tint × 贴图原色，跳过光照与雾）。
    // 默认 true；进存档但仅在 false 时写出（旧场景存档逐字节不变）。
    bool receiveLight = true;

    // M15.4：材质（轻量）——alpha test 遮罩与半透明。
    //   alphaTest：片元 alpha < alphaCutoff 时 discard，走不透明深度写入（叶片/栅格等十字面片）；
    //   translucent：启用 alpha 混合（color.a 为不透明度），按视深度排序、深度只测不写。
    // 默认关闭；进存档但仅在非默认时写出（旧场景存档逐字节不变）。
    bool alphaTest = false;
    float alphaCutoff = 0.5f;
    bool translucent = false;

    // M17.4：4 层权重材质（layer0 复用 texturePath/texture；layerTexturePaths 对应 1..3 层）。
    // 默认 layered=false，不进旧 JSON（旧场景存档逐字节不变）；地形渲染器由 WorldHost 同步。
    bool layered = false;
    std::array<std::string, 3> layerTexturePaths{};
    std::array<const ITexture*, 3> layerTextures{nullptr, nullptr, nullptr}; // 非拥有：运行时回填
    glm::vec4 layerUvScale{1.0f, 1.0f, 1.0f, 1.0f};

    // 图元名 ⇄ 序列化字符串（"box" / "plane" / "terrain"）。未识别值由 FromJson 回落 Box + 告警一次。
    [[nodiscard]] static const char* PrimitiveName(Primitive primitive) noexcept;

    // 模型矩阵：实体世界矩阵 × Scale(size)（尺寸走矩阵缩放，单位图元 Mesh 全局共享）。
    // Scene::CollectDrawables、3D 拾取与选中框共用这一处口径。
    [[nodiscard]] glm::mat4 ModelMatrix(const glm::mat4& worldMatrix) const;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs
