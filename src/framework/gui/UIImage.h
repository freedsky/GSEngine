#pragma once

#include <string>

#include "assets/AssetRef.h"
#include "framework/gui/UGraphic.h"

namespace gs {
class ITexture;
}

namespace gs::gui {

// UIImage：纯色块 / 单张纹理 / 九宫格贴图。
//
// 与 SpriteRenderer 相同的资源约定：texturePath 进序列化，texture 是运行时非拥有指针，
// 由宿主的资源绑定器（编辑器 SceneTextureBinder / 游戏层）按路径回填。
// texture 为空或失效时回退为纯色 quad（颜色取 color），不会静默消失。
// textureRef 额外携带稳定 guid（可选），供按 guid 解析与旧档兼容。
class UIImage final : public UGraphic {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "UIImage"; }

    std::string texturePath;
    const ITexture* texture = nullptr; // 运行时回填，不序列化
    AssetRef textureRef;               // 稳定标识（id 可空；path 与 texturePath 语义一致）

    bool sliced = false;
    // 九宫格边框：左 / 上 / 右 / 下，单位是纹理像素。sliced=false 时忽略。
    glm::vec4 border{8.0f, 8.0f, 8.0f, 8.0f};

    void Draw(GuiRenderContext& ctx, const Rect& rect) const override;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs::gui
