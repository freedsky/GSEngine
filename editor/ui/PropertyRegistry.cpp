#include "editor/ui/PropertyRegistry.h"

#include <algorithm>
#include <cstdio>
#include <string>

#include "imgui.h"

#include "editor/ui/ImGuiBackend.h"
#include "editor/ui/GuiDrawers.h"
#include "editor/ui/Widgets.h"
#include "framework/Animator.h"
#include "framework/Component.h"
#include "framework/Components.h"
#include "framework/Entity.h"

namespace gs::editor {
namespace {

using gs::Animator;
using gs::BoxCollider;
using gs::CameraTarget;
using gs::SpriteRenderer;

// ---- 内置组件绘制器 ----------------------------------------------------------
// 约定：
//   - 绘制器只面对具体类型；Disable 包裹由 PropertyRegistry::Draw 统一处理；
//   - 仅 mode == Edit 时把控件值写回组件（拖动中即写即预览，撤销由 Inspector 会话提交）；
//   - 每个可编辑控件画完立即 widgets::TrackEdit(ctx.edit)，让会话知道"手势结束了"；
//     只读态绘制的控件只做展示，不写回。

void DrawSpriteRenderer(SpriteRenderer& sprite, PropertyMode mode, PropertyDrawContext& ctx) {
    // 纹理路径用本地编辑缓冲：回车或失焦才写回组件——逐字符写回会触发
    // 每次按键一次纹理回填 + 一串"加载失败"告警。
    static char s_PathBuffer[256] = {};
    static bool s_EditingPath = false;
    static EntityId s_PathEntity{};

    if (s_PathEntity != ctx.entity) {
        s_PathEntity = ctx.entity;
        s_EditingPath = false; // 切换实体：丢弃上一条未提交的输入
    }
    if (!s_EditingPath) {
        std::snprintf(s_PathBuffer, sizeof(s_PathBuffer), "%s", sprite.texturePath.c_str());
    }

    if (mode == PropertyMode::Edit) {
        ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - 92.0f));
        const bool enter = ImGui::InputText("纹理", s_PathBuffer, sizeof(s_PathBuffer),
                                            ImGuiInputTextFlags_EnterReturnsTrue);
        const bool active = ImGui::IsItemActive();
        const bool deactivatedAfterEdit = ImGui::IsItemDeactivatedAfterEdit();
        const bool deactivated = ImGui::IsItemDeactivated();
        if (enter || (deactivated && deactivatedAfterEdit)) {
            sprite.texturePath = s_PathBuffer;
            s_EditingPath = false;
        } else {
            s_EditingPath = active;
        }
        widgets::TrackEdit(ctx.edit);

        ImGui::SameLine();
        const bool canPick = ctx.pickedAsset != nullptr && !ctx.pickedAsset->empty();
        ImGui::BeginDisabled(!canPick);
        const bool pickClicked = ImGui::Button("使用所选");
        ImGui::EndDisabled();
        if (pickClicked && canPick) {
            sprite.texturePath = *ctx.pickedAsset;
            std::snprintf(s_PathBuffer, sizeof(s_PathBuffer), "%s", sprite.texturePath.c_str());
            s_EditingPath = false;
        }
        if (canPick && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("使用项目面板选中的资源：%s", ctx.pickedAsset->c_str());
        }
        widgets::TrackEdit(ctx.edit);
    } else {
        ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - 92.0f));
        ImGui::InputText("纹理", s_PathBuffer, sizeof(s_PathBuffer),
                         ImGuiInputTextFlags_ReadOnly);
    }

    // 纹理缩略图 32×32（M4.3）：只在已绑定纹理时显示（不在绘制循环里反复调 LoadTexture，
    // 避免无效路径每帧刷 "加载失败" 日志；编辑提交后 Inspector 会立即 BindEntity 回填）。
    if (sprite.texture != nullptr) {
        ImGui::Image(ImGuiBackend::ToTexture(sprite.texture), ImVec2(32.0f, 32.0f));
        ImGui::SameLine();
    }
    widgets::HintText(sprite.texture != nullptr ? "运行时纹理: 已绑定"
                                                : "运行时纹理: 未绑定");

    float uv[4] = {sprite.uv.x, sprite.uv.y, sprite.uv.width, sprite.uv.height};
    if (widgets::DragFloat4Row("UV", uv, 0.01f, 0.0f, 1.0f, "%.3f") && mode == PropertyMode::Edit) {
        sprite.uv = gs::Rect{uv[0], uv[1], uv[2], uv[3]};
    }
    widgets::TrackEdit(ctx.edit);

    float size[2] = {sprite.size.x, sprite.size.y};
    if (widgets::DragFloat2Row("尺寸", size, 1.0f, 0.0f, 0.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        sprite.size = glm::vec2{size[0], size[1]};
    }
    widgets::TrackEdit(ctx.edit);

    int layer = sprite.layer;
    if (widgets::DragIntRow("层级", &layer, 1, 0, 255) && mode == PropertyMode::Edit) {
        sprite.layer = layer;
    }
    widgets::TrackEdit(ctx.edit);

    float color[4] = {sprite.color.r, sprite.color.g, sprite.color.b, sprite.color.a};
    if (ImGui::ColorEdit4("颜色", color) && mode == PropertyMode::Edit) {
        sprite.color = glm::vec4{color[0], color[1], color[2], color[3]};
    }
    widgets::TrackEdit(ctx.edit);
}

void DrawBoxCollider(BoxCollider& box, PropertyMode mode, PropertyDrawContext& ctx) {
    float size[2] = {box.size.x, box.size.y};
    if (widgets::DragFloat2Row("尺寸", size, 1.0f, 0.0f, 0.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        box.size = glm::vec2{size[0], size[1]};
    }
    widgets::TrackEdit(ctx.edit);

    float offset[2] = {box.offset.x, box.offset.y};
    if (widgets::DragFloat2Row("偏移", offset, 1.0f, 0.0f, 0.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        box.offset = glm::vec2{offset[0], offset[1]};
    }
    widgets::TrackEdit(ctx.edit);

    bool isTrigger = box.isTrigger;
    if (ImGui::Checkbox("触发器", &isTrigger) && mode == PropertyMode::Edit) {
        box.isTrigger = isTrigger;
    }
    widgets::TrackEdit(ctx.edit);
}

void DrawCameraTarget(CameraTarget& target, PropertyMode mode, PropertyDrawContext& ctx) {
    float offset[2] = {target.offset.x, target.offset.y};
    if (widgets::DragFloat2Row("偏移", offset, 1.0f, 0.0f, 0.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        target.offset = glm::vec2{offset[0], offset[1]};
    }
    widgets::TrackEdit(ctx.edit);
}

void DrawAnimator(Animator& animator, PropertyMode mode, PropertyDrawContext& ctx) {
    (void)mode;
    (void)ctx;
    // 片段内容（帧列表/帧率/事件帧）由代码 AddClip 注册，不随场景序列化：
    // 这里只展示运行时状态，M3 不提供片段编辑。
    const std::string_view clip = animator.CurrentClipName();
    ImGui::Text("当前片段: %s", clip.empty() ? "（无）" : std::string{clip}.c_str());
    ImGui::Text("状态: %s | 帧 %d", animator.IsPlaying() ? "播放中" : "已停止",
                animator.CurrentFrame());
    widgets::HintText("动画片段内容由代码注册（AddClip），此处仅显示运行时状态");
}

} // namespace

PropertyRegistry& PropertyRegistry::Get() {
    static PropertyRegistry s_Instance;
    return s_Instance;
}

void PropertyRegistry::Register(std::string_view typeName, PropertyDrawFn fn) {
    m_Drawers[std::string{typeName}] = std::move(fn);
}

void PropertyRegistry::RegisterRemove(std::string_view typeName, RemoveComponentFn fn) {
    m_Removers[std::string{typeName}] = std::move(fn);
}

bool PropertyRegistry::RemoveComponent(gs::Entity& entity, std::string_view typeName) const {
    const auto it = m_Removers.find(std::string{typeName});
    if (it == m_Removers.end()) {
        return false;
    }
    it->second(entity);
    return true;
}

bool PropertyRegistry::HasRemover(std::string_view typeName) const {
    return m_Removers.find(std::string{typeName}) != m_Removers.end();
}

bool PropertyRegistry::Draw(gs::Component& component, PropertyMode mode,
                            PropertyDrawContext& drawContext) const {
    const auto it = m_Drawers.find(std::string{component.TypeName()});
    if (it == m_Drawers.end()) {
        return false;
    }
    // 只读态统一禁用：同一套绘制函数复用，不在每个字段上散落条件判断。
    if (mode == PropertyMode::ReadOnly) {
        ImGui::BeginDisabled();
    }
    it->second(component, mode, drawContext);
    if (mode == PropertyMode::ReadOnly) {
        ImGui::EndDisabled();
    }
    return true;
}

bool PropertyRegistry::Has(std::string_view typeName) const {
    return m_Drawers.find(std::string{typeName}) != m_Drawers.end();
}

void PropertyRegistry::RegisterBuiltinDrawers() {
    static const bool s_Done = [] {
        PropertyRegistry& registry = Get();
        // 类型名取自组件自己的 TypeName() 虚函数，避免与序列化注册表两份真相。
        const std::string spriteName{SpriteRenderer{}.TypeName()};
        const std::string boxName{BoxCollider{}.TypeName()};
        const std::string cameraName{CameraTarget{}.TypeName()};
        const std::string animatorName{Animator{}.TypeName()};

        registry.RegisterDrawer<SpriteRenderer>(spriteName, &DrawSpriteRenderer);
        registry.RegisterDrawer<BoxCollider>(boxName, &DrawBoxCollider);
        registry.RegisterDrawer<CameraTarget>(cameraName, &DrawCameraTarget);
        registry.RegisterDrawer<Animator>(animatorName, &DrawAnimator);

        // 类型擦除的移除桥（编辑器自备，不改 Entity.h）。
        registry.RegisterRemove<SpriteRenderer>(spriteName);
        registry.RegisterRemove<BoxCollider>(boxName);
        registry.RegisterRemove<CameraTarget>(cameraName);
        registry.RegisterRemove<Animator>(animatorName);

        // 通用 UI 组件（UIRoot / UILayout / UIImage / UIText）：绘制器与移除桥在独立文件维护。
        RegisterGuiDrawers();
        return true;
    }();
    (void)s_Done;
}

} // namespace gs::editor
