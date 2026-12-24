#pragma once

#include <string>

#include "assets/AssetRef.h"
#include "foundation/TextRenderer.h"
#include "framework/gui/UGraphic.h"

namespace gs::gui {

// UIText：在 UILayout 解析出的矩形内绘制位图文本。
//
// 字形来自 BMFont（资源路径：fontPath → .fnt，图集纹理由宿主按 PagePath 回填）。
// 运行时字体/纹理是 ResourceManager 持有的非拥有指针：SceneSerializer 只保存路径，
// 宿主（编辑器 SceneTextureBinder / 游戏层）负责回填并设置 font/fontTexture。
// fontRef 额外携带稳定 guid（可选），供按 guid 解析与旧档兼容。
//
// 字段语义：
//   text    UTF-8 文本（支持 '\n'；按矩形宽度自动换行）
//   font    .fnt 相对 assets/ 的路径；空 = 不绘制
//   size    目标字号（像素/UI 单位），换算成 TextRenderer 的 scale = size / 字体原始像素字号
//   align   在矩形宽度内的水平对齐（left / center / right）
//   color   继承自 UGraphic
//
// 缺字处理：字体里没有的码位用 U+25A1（□）占位并只告警一次，避免排版宽度静默错位。
class UIText final : public UGraphic {
public:
    [[nodiscard]] std::string_view TypeName() const noexcept override { return "UIText"; }

    std::string text;
    std::string fontPath;
    float size = 16.0f;
    TextAlign align = TextAlign::Left;
    AssetRef fontRef; // 稳定标识（id 可空）

    // 运行时回填（不序列化）
    const FontData* font = nullptr;
    const ITexture* fontTexture = nullptr;

    void Draw(GuiRenderContext& ctx, const Rect& rect) const override;

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs::gui
