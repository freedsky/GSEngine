#pragma once

#include <string>
#include <string_view>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include "core/Types.h"
#include "framework/Component.h"
#include "framework/Entity.h"

namespace gs {
class Entity;
class Scene;
class ITexture;
} // namespace gs

namespace gs::gui {

struct GuiRenderContext;

// 交互状态由 UISystem 的 hover/press 目标 + 本组件的 interactable 共同决定：
// 状态本身不存进组件，避免场景重载后残留旧状态（M2 4.12）。
enum class UIInteractionState : u8 {
    Normal = 0,
    Highlighted = 1,
    Pressed = 2,
    Disabled = 3,
};

// 过渡模式（P2-E1）：ColorTint=按状态色染色（默认）；SpriteSwap=切换本实体 UIImage 每态贴图；
// Tween=状态色之间按 smoothstep 平滑过渡（时长 tweenDurationSeconds）。
enum class UITransitionMode : u8 {
    ColorTint = 0,
    SpriteSwap = 1,
    Tween = 2,
};
[[nodiscard]] const char* UITransitionModeToString(UITransitionMode mode) noexcept;
[[nodiscard]] bool ParseUITransitionMode(std::string_view text, UITransitionMode& out) noexcept;

// 指针回调上下文：rect/pointer 均在所属 UIRoot 的 UI 单位空间（左上原点、y 向下）。
struct UIInteractionContext {
    Scene& scene;
    Entity& owner;
    Rect rect{};
    glm::vec2 pointer{0.0f, 0.0f};
    float rootScale = 1.0f;
};

// UIInteractive：按钮 / 开关 / 滑条共用的交互基类（不注册到序列化表）。
//
// 状态机（normal/highlighted/pressed/disabled）与状态配色集中在这里；
// 派生类只实现“怎么画”与“点击/拖动后做什么”，不直接读写 UISystem 的全局状态。
class UIInteractive : public Component {
public:
    bool interactable = true;
    glm::vec4 normalColor{0.25f, 0.45f, 0.80f, 1.0f};
    glm::vec4 highlightedColor{0.35f, 0.55f, 0.90f, 1.0f};
    glm::vec4 pressedColor{0.15f, 0.30f, 0.60f, 1.0f};
    glm::vec4 disabledColor{0.35f, 0.35f, 0.35f, 1.0f};

    // ---- P2-E1 过渡 ----
    UITransitionMode transition = UITransitionMode::ColorTint;
    float tweenDurationSeconds = 0.12f; // Tween 时长（秒）
    // SpriteSwap：本实体 UIImage 每态贴图路径（相对 assets/）+ 运行时回填指针（不序列化）。
    std::string normalSprite;
    std::string highlightedSprite;
    std::string pressedSprite;
    std::string disabledSprite;
    const gs::ITexture* normalTexture = nullptr;
    const gs::ITexture* highlightedTexture = nullptr;
    const gs::ITexture* pressedTexture = nullptr;
    const gs::ITexture* disabledTexture = nullptr;

    [[nodiscard]] const gs::ITexture* SpriteForState(UIInteractionState state) const;

    // Tween 运行时（不序列化）
    mutable bool tweenInit = false;
    mutable UIInteractionState tweenLastState = UIInteractionState::Normal;
    mutable glm::vec4 tweenLastTarget{1.0f, 1.0f, 1.0f, 1.0f};
    mutable glm::vec4 tweenFromColor{1.0f, 1.0f, 1.0f, 1.0f};
    mutable double tweenEnterSeconds = 0.0;

    [[nodiscard]] virtual UIInteractionState State(const EntityId& id) const;
    [[nodiscard]] glm::vec4 StateColor(const EntityId& id) const;
    // 实体同时带 UGraphic（如 UIImage）时，用状态色相对 normalColor 的比值给底图染色。
    [[nodiscard]] glm::vec4 StateTint(const EntityId& id) const;

    // 自绘视觉：RenderTree 在 UGraphic 之后调用（无 UGraphic 时由它负责完整外观）。
    virtual void DrawVisual(GuiRenderContext& ctx, const Rect& rect, const EntityId& id,
                            bool hasGraphic) const = 0;

    virtual void OnPointerDown(const UIInteractionContext& ctx) { GS_UNUSED(ctx); }
    virtual void OnPointerDrag(const UIInteractionContext& ctx) { GS_UNUSED(ctx); }
    virtual void OnPointerUp(const UIInteractionContext& ctx, bool clicked) {
        if (clicked) {
            OnClick(ctx);
        }
    }
    virtual void OnClick(const UIInteractionContext& ctx) { GS_UNUSED(ctx); }

    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;
};

} // namespace gs::gui
