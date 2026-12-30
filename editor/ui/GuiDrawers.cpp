#include "editor/ui/GuiDrawers.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

#include "imgui.h"

#include "editor/core/EditorActions.h"
#include "editor/ui/ImGuiBackend.h"
#include "editor/ui/PropertyRegistry.h"
#include "editor/ui/Widgets.h"
#include "framework/Camera.h"
#include "framework/Scene.h"
#include "framework/gui/UIButton.h"
#include "framework/gui/UIInteractive.h"
#include "framework/gui/UIImage.h"
#include "framework/gui/UILayout.h"
#include "framework/gui/UIRoot.h"
#include "framework/gui/UIScrollRect.h"
#include "framework/gui/UISlider.h"
#include "framework/gui/UIStackLayout.h"
#include "framework/gui/UIText.h"
#include "framework/gui/UIToggle.h"

namespace gs::editor {
namespace {

using gs::gui::UIButton;
using gs::gui::UIInteractionState;
using gs::gui::UIInteractive;
using gs::gui::UIImage;
using gs::gui::UILayout;
using gs::gui::UIRoot;
using gs::gui::UIRootRenderMode;
using gs::gui::UIRootScaleMode;
using gs::gui::UIScrollRect;
using gs::gui::UISlider;
using gs::gui::UIStackAlignment;
using gs::gui::UIStackDirection;
using gs::gui::UIStackLayout;
using gs::gui::UIGridLayout;
using gs::gui::UIContentSizeFitter;
using gs::gui::UIRectMask;
using gs::gui::UIShadow;
using gs::gui::UIOutline;
using gs::gui::UIText;
using gs::gui::UIToggle;
using gs::gui::UIToggleGroup;

const char* InteractionStateLabel(UIInteractionState state) noexcept {
    switch (state) {
    case UIInteractionState::Highlighted:
        return "悬停高亮";
    case UIInteractionState::Pressed:
        return "按下";
    case UIInteractionState::Disabled:
        return "禁用";
    case UIInteractionState::Normal:
    default:
        return "常态";
    }
}

void DrawColorRow(const char* label, glm::vec4& color, PropertyMode mode,
                  PropertyDrawContext& ctx) {
    float values[4] = {color.r, color.g, color.b, color.a};
    if (ImGui::ColorEdit4(label, values) && mode == PropertyMode::Edit) {
        color = glm::vec4{values[0], values[1], values[2], values[3]};
    }
    widgets::TrackEdit(ctx.edit);
}

// 受控文本编辑缓冲：编辑中不覆写用户输入，失焦/回车提交后再与外部字段同步。
template <std::size_t N>
struct TextEditBuffer {
    char buffer[N] = {};
    bool editing = false;
    EntityId entity{};
};

template <std::size_t N>
void SyncTextBuffer(TextEditBuffer<N>& state, EntityId entity, const std::string& value) {
    if (state.entity != entity) {
        state.entity = entity;
        state.editing = false;
    }
    if (!state.editing) {
        std::snprintf(state.buffer, N, "%s", value.c_str());
    }
}

template <std::size_t N>
void DrawCommittedTextField(TextEditBuffer<N>& state, EntityId entity, const char* label,
                            std::string& value, PropertyMode mode, PropertyDrawContext& ctx) {
    SyncTextBuffer(state, entity, value);
    if (mode == PropertyMode::Edit) {
        const bool enter = ImGui::InputText(label, state.buffer, N,
                                            ImGuiInputTextFlags_EnterReturnsTrue);
        const bool active = ImGui::IsItemActive();
        const bool deactivatedAfterEdit = ImGui::IsItemDeactivatedAfterEdit();
        const bool deactivated = ImGui::IsItemDeactivated();
        if (enter || (deactivated && deactivatedAfterEdit)) {
            value = state.buffer;
            state.editing = false;
        } else {
            state.editing = active;
        }
        widgets::TrackEdit(ctx.edit);
    } else {
        ImGui::InputText(label, state.buffer, N, ImGuiInputTextFlags_ReadOnly);
    }
}

template <std::size_t N>
void DrawMultilineTextField(TextEditBuffer<N>& state, EntityId entity, const char* label,
                            std::string& value, PropertyMode mode, PropertyDrawContext& ctx) {
    SyncTextBuffer(state, entity, value);
    const ImVec2 inputSize{-1.0f, 64.0f};
    if (mode == PropertyMode::Edit) {
        ImGui::InputTextMultiline(label, state.buffer, N, inputSize);
        const bool active = ImGui::IsItemActive();
        const bool deactivatedAfterEdit = ImGui::IsItemDeactivatedAfterEdit();
        const bool deactivated = ImGui::IsItemDeactivated();
        if (deactivated && deactivatedAfterEdit) {
            value = state.buffer;
            state.editing = false;
        } else {
            state.editing = active;
        }
        widgets::TrackEdit(ctx.edit);
    } else {
        ImGui::InputTextMultiline(label, state.buffer, N, inputSize,
                                  ImGuiInputTextFlags_ReadOnly);
    }
}

// 资源路径字段 +「使用所选」按钮（UIRoot 默认纹理 / UIImage 纹理 / UIText 字体共用）。
template <std::size_t N>
void DrawAssetPathField(TextEditBuffer<N>& state, EntityId entity, const char* label,
                        std::string& value, PropertyMode mode, PropertyDrawContext& ctx) {
    SyncTextBuffer(state, entity, value);
    if (mode == PropertyMode::Edit) {
        ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - 92.0f));
        const bool enter = ImGui::InputText(label, state.buffer, N,
                                            ImGuiInputTextFlags_EnterReturnsTrue);
        const bool active = ImGui::IsItemActive();
        const bool deactivatedAfterEdit = ImGui::IsItemDeactivatedAfterEdit();
        const bool deactivated = ImGui::IsItemDeactivated();
        if (enter || (deactivated && deactivatedAfterEdit)) {
            value = state.buffer;
            state.editing = false;
        } else {
            state.editing = active;
        }
        widgets::TrackEdit(ctx.edit);

        ImGui::SameLine();
        const bool canPick = ctx.pickedAsset != nullptr && !ctx.pickedAsset->empty();
        ImGui::BeginDisabled(!canPick);
        const bool pickClicked = ImGui::Button("使用所选");
        ImGui::EndDisabled();
        if (pickClicked && canPick) {
            value = *ctx.pickedAsset;
            std::snprintf(state.buffer, N, "%s", value.c_str());
            state.editing = false;
        }
        if (canPick && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("使用项目面板选中的资源：%s", ctx.pickedAsset->c_str());
        }
        widgets::TrackEdit(ctx.edit);
    } else {
        ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x - 92.0f));
        ImGui::InputText(label, state.buffer, N, ImGuiInputTextFlags_ReadOnly);
    }
}

void DrawInteractiveBase(UIInteractive& interactive, PropertyMode mode, PropertyDrawContext& ctx) {
    char stateInfo[64] = {};
    std::snprintf(stateInfo, sizeof(stateInfo), "当前状态: %s",
                  InteractionStateLabel(interactive.State(ctx.entity)));
    ImGui::TextDisabled("%s", stateInfo);

    bool interactable = interactive.interactable;
    if (ImGui::Checkbox("可交互", &interactable) && mode == PropertyMode::Edit) {
        interactive.interactable = interactable;
    }
    widgets::TrackEdit(ctx.edit);

    DrawColorRow("常态色", interactive.normalColor, mode, ctx);
    DrawColorRow("悬停高亮色", interactive.highlightedColor, mode, ctx);
    DrawColorRow("按下色", interactive.pressedColor, mode, ctx);
    DrawColorRow("禁用色", interactive.disabledColor, mode, ctx);

    const char* transItems[] = {"colorTint（颜色染色）", "spriteSwap（切换贴图）",
                                "tween（补间颜色）"};
    int transIndex = interactive.transition == gs::gui::UITransitionMode::SpriteSwap
                         ? 1
                         : (interactive.transition == gs::gui::UITransitionMode::Tween ? 2 : 0);
    if (ImGui::Combo("过渡模式", &transIndex, transItems, 3) && mode == PropertyMode::Edit) {
        interactive.transition = transIndex == 1
                                     ? gs::gui::UITransitionMode::SpriteSwap
                                     : (transIndex == 2 ? gs::gui::UITransitionMode::Tween
                                                        : gs::gui::UITransitionMode::ColorTint);
    }
    widgets::TrackEdit(ctx.edit);
    if (interactive.transition == gs::gui::UITransitionMode::Tween) {
        float dur = interactive.tweenDurationSeconds;
        if (widgets::DragFloatRow("补间时长(秒)", &dur, 0.01f, 0.0f, 2.0f, "%.2f") &&
            mode == PropertyMode::Edit) {
            interactive.tweenDurationSeconds = std::clamp(dur, 0.0f, 2.0f);
        }
        widgets::TrackEdit(ctx.edit);
        widgets::HintText("Tween：四态颜色按 smoothstep 平滑过渡；编辑态显示目标态");
    } else if (interactive.transition == gs::gui::UITransitionMode::SpriteSwap) {
        static TextEditBuffer<256> s_Normal{};
        static TextEditBuffer<256> s_High{};
        static TextEditBuffer<256> s_Press{};
        static TextEditBuffer<256> s_Dis{};
        DrawAssetPathField(s_Normal, ctx.entity, "常态图", interactive.normalSprite, mode, ctx);
        DrawAssetPathField(s_High, ctx.entity, "高亮图", interactive.highlightedSprite, mode, ctx);
        DrawAssetPathField(s_Press, ctx.entity, "按下图", interactive.pressedSprite, mode, ctx);
        DrawAssetPathField(s_Dis, ctx.entity, "禁用图", interactive.disabledSprite, mode, ctx);
        widgets::HintText("SpriteSwap：按状态切换本实体 UIImage 的贴图（每态需指定图片）");
    } else {
        widgets::HintText("实体带 UIImage/UIText 时按状态色相对常态色给底图/文字染色");
    }
    widgets::HintText("无 UGraphic 时由交互组件自绘状态色块；悬停/按下状态只在播放时生效");
}

void DrawUIButton(UIButton& button, PropertyMode mode, PropertyDrawContext& ctx) {
    DrawInteractiveBase(button, mode, ctx);

    static TextEditBuffer<128> s_EventState{};
    DrawCommittedTextField(s_EventState, ctx.entity, "onClick 占位", button.onClickEvent, mode,
                           ctx);
    widgets::HintText(button.onClick ? "运行时回调: 已注册（onClick）"
                                     : "运行时回调: 未注册（点击仍记日志）");
    widgets::HintText("onClick 仅保留 JSON 占位，回调由代码注册；播放时按下与松开须在同一按钮才触发");
}

void DrawUIToggle(gs::gui::UIToggle& toggle, PropertyMode mode, PropertyDrawContext& ctx) {
    DrawInteractiveBase(toggle, mode, ctx);

    bool isOn = toggle.isOn;
    if (ImGui::Checkbox("选中 (isOn)", &isOn) && mode == PropertyMode::Edit) {
        toggle.isOn = isOn;
    }
    widgets::TrackEdit(ctx.edit);

    DrawColorRow("选中标记色", toggle.checkColor, mode, ctx);
    widgets::HintText(toggle.onValueChanged ? "运行时回调: 已注册（onValueChanged）"
                                            : "运行时回调: 未注册（切换仍记日志）");
    widgets::HintText("父实体带 UIToggleGroup 时，同父开关互斥（Unity ToggleGroup 语义）");
}

void DrawUIToggleGroup(gs::gui::UIToggleGroup& group, PropertyMode mode, PropertyDrawContext& ctx) {
    bool allow = group.allowSwitchOff;
    if (ImGui::Checkbox("允许全部关闭 (allowSwitchOff)", &allow) && mode == PropertyMode::Edit) {
        group.allowSwitchOff = allow;
    }
    widgets::TrackEdit(ctx.edit);
    widgets::HintText("挂在父实体上：其直接子实体中的 UIToggle 互斥");
    widgets::HintText("allowSwitchOff=false（默认）：点击当前选中项不会取消，始终保留一个选中");
}

void DrawUISlider(UISlider& slider, PropertyMode mode, PropertyDrawContext& ctx) {
    DrawInteractiveBase(slider, mode, ctx);

    float minValue = slider.minValue;
    if (widgets::DragFloatRow("最小值", &minValue, 0.01f, 0.0f, 0.0f, "%.3f") &&
        mode == PropertyMode::Edit) {
        slider.minValue = minValue;
        if (slider.maxValue <= slider.minValue) {
            slider.value = slider.minValue;
        } else {
            slider.value = std::clamp(slider.value, slider.minValue, slider.maxValue);
        }
    }
    widgets::TrackEdit(ctx.edit);

    float maxValue = slider.maxValue;
    if (widgets::DragFloatRow("最大值", &maxValue, 0.01f, 0.0f, 0.0f, "%.3f") &&
        mode == PropertyMode::Edit) {
        slider.maxValue = maxValue;
        if (slider.maxValue <= slider.minValue) {
            slider.value = slider.minValue;
        } else {
            slider.value = std::clamp(slider.value, slider.minValue, slider.maxValue);
        }
    }
    widgets::TrackEdit(ctx.edit);

    float value = slider.value;
    const bool rangeValid = slider.maxValue > slider.minValue;
    const float dragMin = rangeValid ? slider.minValue : 0.0f;
    const float dragMax = rangeValid ? slider.maxValue : 0.0f;
    if (widgets::DragFloatRow("值 (value)", &value, 0.01f, dragMin, dragMax, "%.3f") &&
        mode == PropertyMode::Edit) {
        slider.value = rangeValid ? std::clamp(value, slider.minValue, slider.maxValue)
                                  : slider.minValue;
    }
    widgets::TrackEdit(ctx.edit);

    DrawColorRow("填充色", slider.fillColor, mode, ctx);
    widgets::HintText(slider.onValueChanged ? "运行时回调: 已注册（onValueChanged）"
                                            : "运行时回调: 未注册（拖动仍记日志）");
    widgets::HintText("轨道（常态/悬停/按下色）+ 填充（填充色）；播放时按下/拖动改 value");
}

void DrawUIStackLayout(UIStackLayout& stack, PropertyMode mode, PropertyDrawContext& ctx) {
    int directionIndex = stack.direction == UIStackDirection::Horizontal ? 1 : 0;
    const char* directionItems[] = {"vertical（纵向）", "horizontal（横向）"};
    if (ImGui::Combo("方向", &directionIndex, directionItems, 2) && mode == PropertyMode::Edit) {
        stack.direction =
            directionIndex == 1 ? UIStackDirection::Horizontal : UIStackDirection::Vertical;
    }
    widgets::TrackEdit(ctx.edit);

    float spacing = stack.spacing;
    if (widgets::DragFloatRow("间距 (spacing)", &spacing, 0.5f, 0.0f, 4096.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        stack.spacing = spacing;
    }
    widgets::TrackEdit(ctx.edit);

    float padding[4] = {stack.padding.x, stack.padding.y, stack.padding.z, stack.padding.w};
    if (widgets::DragFloat4Row("内边距 (左/上/右/下)", padding, 1.0f, 0.0f, 4096.0f, "%.0f") &&
        mode == PropertyMode::Edit) {
        stack.padding = glm::vec4{padding[0], padding[1], padding[2], padding[3]};
    }
    widgets::TrackEdit(ctx.edit);

    int alignIndex = std::clamp(static_cast<int>(stack.childAlignment), 0, 8);
    const char* alignItems[] = {"左上", "上中", "右上", "左中", "居中",
                                "右中", "左下", "下中", "右下"};
    if (ImGui::Combo("子元素对齐", &alignIndex, alignItems, 9) && mode == PropertyMode::Edit) {
        stack.childAlignment = static_cast<UIStackAlignment>(alignIndex);
    }
    widgets::TrackEdit(ctx.edit);
    widgets::HintText("每帧布局时按子序重排直接子实体中「两轴都是定点锚」的 UILayout");
    widgets::HintText("被排布子元素的 UILayout.offset.x/y 会被覆写；拉伸子元素跳过，交给原锚点布局");
}

void DrawUIGridLayout(UIGridLayout& grid, PropertyMode mode, PropertyDrawContext& ctx) {
    float cell[2] = {grid.cellSize.x, grid.cellSize.y};
    if (widgets::DragFloat2Row("单元格尺寸", cell, 1.0f, 1.0f, 4096.0f, "%.0f") &&
        mode == PropertyMode::Edit) {
        grid.cellSize = glm::vec2{cell[0], cell[1]};
    }
    widgets::TrackEdit(ctx.edit);

    float spacing[2] = {grid.spacing.x, grid.spacing.y};
    if (widgets::DragFloat2Row("间距 (x/y)", spacing, 0.5f, 0.0f, 4096.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        grid.spacing = glm::vec2{spacing[0], spacing[1]};
    }
    widgets::TrackEdit(ctx.edit);

    float padding[4] = {grid.padding.x, grid.padding.y, grid.padding.z, grid.padding.w};
    if (widgets::DragFloat4Row("内边距 (左/上/右/下)", padding, 1.0f, 0.0f, 4096.0f, "%.0f") &&
        mode == PropertyMode::Edit) {
        grid.padding = glm::vec4{padding[0], padding[1], padding[2], padding[3]};
    }
    widgets::TrackEdit(ctx.edit);

    int constraintIndex = grid.constraint == gs::gui::UIGridConstraint::FixedColumns
                              ? 1
                              : (grid.constraint == gs::gui::UIGridConstraint::FixedRows ? 2 : 0);
    const char* constraintItems[] = {"flexible（按父宽自动列）", "fixedColumns（固定列）",
                                     "fixedRows（固定行）"};
    if (ImGui::Combo("约束", &constraintIndex, constraintItems, 3) && mode == PropertyMode::Edit) {
        grid.constraint = constraintIndex == 1
                              ? gs::gui::UIGridConstraint::FixedColumns
                              : (constraintIndex == 2 ? gs::gui::UIGridConstraint::FixedRows
                                                      : gs::gui::UIGridConstraint::Flexible);
    }
    widgets::TrackEdit(ctx.edit);
    if (grid.constraint != gs::gui::UIGridConstraint::Flexible) {
        int cnt = grid.count;
        if (ImGui::DragInt("数量", &cnt, 0.1f, 1, 1024) && mode == PropertyMode::Edit) {
            grid.count = cnt < 1 ? 1 : cnt;
        }
        widgets::TrackEdit(ctx.edit);
    }

    int alignIndex = std::clamp(static_cast<int>(grid.childAlignment), 0, 8);
    const char* alignItems[] = {"左上", "上中", "右上", "左中", "居中",
                                "右中", "左下", "下中", "右下"};
    if (ImGui::Combo("子元素对齐", &alignIndex, alignItems, 9) && mode == PropertyMode::Edit) {
        grid.childAlignment = static_cast<UIStackAlignment>(alignIndex);
    }
    widgets::TrackEdit(ctx.edit);
    widgets::HintText("每帧按子序把「两轴都是定点锚」的固定尺寸子元素排进网格；块整体按对齐放置");
}

void DrawUIContentSizeFitter(UIContentSizeFitter& fitter, PropertyMode mode,
                             PropertyDrawContext& ctx) {
    const char* items[] = {"unconstrained（不约束）", "minSize", "preferredSize（按内容）"};
    int h = static_cast<int>(fitter.horizontalFit);
    int v = static_cast<int>(fitter.verticalFit);
    if (ImGui::Combo("横向适配", &h, items, 3) && mode == PropertyMode::Edit) {
        fitter.horizontalFit = static_cast<gs::gui::UIContentFitMode>(h);
    }
    widgets::TrackEdit(ctx.edit);
    if (ImGui::Combo("纵向适配", &v, items, 3) && mode == PropertyMode::Edit) {
        fitter.verticalFit = static_cast<gs::gui::UIContentFitMode>(v);
    }
    widgets::TrackEdit(ctx.edit);
    widgets::HintText("按内容首选尺寸改写自身尺寸（仅定点锚轴）：UIText 测量文本；Grid/Stack 取子项推算");
}

void DrawUIRectMask(UIRectMask& mask, PropertyMode mode, PropertyDrawContext& ctx) {
    bool show = mask.showMaskGraphic;
    if (ImGui::Checkbox("显示遮罩图形 (showMaskGraphic)", &show) && mode == PropertyMode::Edit) {
        mask.showMaskGraphic = show;
    }
    widgets::TrackEdit(ctx.edit);
    widgets::HintText("矩形裁剪：本实体 UILayout 矩形作为裁剪窗口，后代超出部分被裁剪（CPU，复用滚动区 clipper）");
}

void DrawUIShadow(UIShadow& shadow, PropertyMode mode, PropertyDrawContext& ctx) {
    float off[2] = {shadow.offset.x, shadow.offset.y};
    if (widgets::DragFloat2Row("偏移", off, 0.5f, -128.0f, 128.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        shadow.offset = glm::vec2{off[0], off[1]};
    }
    widgets::TrackEdit(ctx.edit);
    DrawColorRow("阴影颜色", shadow.color, mode, ctx);
    widgets::HintText("主体图形之前偏移一次、加深色重绘（CPU，不改着色器）");
}

void DrawUIOutline(UIOutline& outline, PropertyMode mode, PropertyDrawContext& ctx) {
    float t = outline.thickness;
    if (widgets::DragFloatRow("描边厚度", &t, 0.1f, 0.0f, 16.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        outline.thickness = t;
    }
    widgets::TrackEdit(ctx.edit);
    DrawColorRow("描边颜色", outline.color, mode, ctx);
    widgets::HintText("四向偏移重复绘制描边（CPU）；与阴影叠加时先阴影后描边");
}

void DrawUIScrollRect(UIScrollRect& scroll, PropertyMode mode, PropertyDrawContext& ctx) {
    bool horizontal = scroll.horizontal;
    if (ImGui::Checkbox("横向滚动 (horizontal)", &horizontal) && mode == PropertyMode::Edit) {
        scroll.horizontal = horizontal;
    }
    widgets::TrackEdit(ctx.edit);

    bool vertical = scroll.vertical;
    if (ImGui::Checkbox("纵向滚动 (vertical)", &vertical) && mode == PropertyMode::Edit) {
        scroll.vertical = vertical;
    }
    widgets::TrackEdit(ctx.edit);

    float wheelStep = scroll.wheelStep;
    if (widgets::DragFloatRow("滚轮步长", &wheelStep, 1.0f, 0.0f, 4096.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        scroll.wheelStep = wheelStep;
    }
    widgets::TrackEdit(ctx.edit);

    if (!scroll.contentOverflow) {
        ImGui::TextDisabled("内容未超出视口：不裁剪、不滚动");
    } else {
        char info[256] = {};
        std::snprintf(info, sizeof(info),
                      "偏移=(%.1f, %.1f) 范围=(%.1f, %.1f)~(%.1f, %.1f) 内容=%.0fx%.0f",
                      scroll.scrollOffset.x, scroll.scrollOffset.y, scroll.minOffset.x,
                      scroll.minOffset.y, scroll.maxOffset.x, scroll.maxOffset.y,
                      scroll.contentRect.width, scroll.contentRect.height);
        ImGui::TextDisabled("%s", info);
    }
    if (mode == PropertyMode::Edit && (scroll.scrollOffset.x != 0.0f || scroll.scrollOffset.y != 0.0f)) {
        if (ImGui::SmallButton("重置滚动偏移")) {
            scroll.scrollOffset = glm::vec2{0.0f, 0.0f};
        }
    }
    widgets::HintText("视口矩形取自本实体 UILayout；超出视口的后代在提交渲染前按视口 CPU 裁剪");
    widgets::HintText("播放时左键拖拽或滚轮滚动；scrollOffset 为运行时状态，停止播放后归零");
}

void DrawUIRoot(UIRoot& root, PropertyMode mode, PropertyDrawContext& ctx) {
    float reference[2] = {root.referenceResolution.x, root.referenceResolution.y};
    if (widgets::DragFloat2Row("参考分辨率", reference, 1.0f, 1.0f, 16384.0f, "%.0f") &&
        mode == PropertyMode::Edit) {
        root.referenceResolution = glm::vec2{reference[0], reference[1]};
    }
    widgets::TrackEdit(ctx.edit);

    int scaleIndex = root.scaleMode == UIRootScaleMode::MatchWidthOrHeight ? 1 : 0;
    const char* scaleItems[] = {"constantPixel", "matchWidthOrHeight"};
    if (ImGui::Combo("缩放模式", &scaleIndex, scaleItems, 2) && mode == PropertyMode::Edit) {
        root.scaleMode =
            scaleIndex == 1 ? UIRootScaleMode::MatchWidthOrHeight : UIRootScaleMode::ConstantPixel;
    }
    widgets::TrackEdit(ctx.edit);
    widgets::HintText("constantPixel：1 UI 单位 = 1 像素；matchWidthOrHeight：按参考分辨率缩放");

    // 渲染模式：Overlay（屏幕空间叠加）/ WorldSpace（世界坐标平面）/ ScreenSpaceCamera（跟随目标相机，E3）。
    const char* renderModeItems[] = {"overlay（屏幕空间叠加）", "worldSpace（世界坐标平面）",
                                     "screenSpaceCamera（跟随目标相机）"};
    int renderModeIndex = 0;
    if (root.renderMode == UIRootRenderMode::WorldSpace) {
        renderModeIndex = 1;
    } else if (root.renderMode == UIRootRenderMode::ScreenSpaceCamera) {
        renderModeIndex = 2;
    }
    if (ImGui::Combo("渲染模式", &renderModeIndex, renderModeItems, 3) && mode == PropertyMode::Edit) {
        if (renderModeIndex == 1) {
            root.renderMode = UIRootRenderMode::WorldSpace;
        } else if (renderModeIndex == 2) {
            root.renderMode = UIRootRenderMode::ScreenSpaceCamera;
        } else {
            root.renderMode = UIRootRenderMode::Overlay;
        }
    }
    widgets::TrackEdit(ctx.edit);
    const bool overlayTransformIgnored = [&ctx]() {
        if (ctx.transform == nullptr) {
            return false;
        }
        const glm::vec3 position = ctx.transform->GetLocalPosition();
        const glm::vec3 scale = ctx.transform->GetLocalScale();
        const glm::quat rotation = ctx.transform->GetLocalQuat();
        const bool moved = glm::dot(position, position) > 1.0e-8f;
        const bool scaled = std::abs(scale.x - 1.0f) > 1.0e-4f ||
                            std::abs(scale.y - 1.0f) > 1.0e-4f ||
                            std::abs(scale.z - 1.0f) > 1.0e-4f;
        const bool rotated = std::abs(std::abs(rotation.w) - 1.0f) > 1.0e-4f ||
                             rotation.x * rotation.x + rotation.y * rotation.y +
                                     rotation.z * rotation.z > 1.0e-8f;
        return moved || scaled || rotated;
    }();
    if (root.renderMode == UIRootRenderMode::WorldSpace) {
        float worldScaleValue = root.worldScale;
        if (widgets::DragFloatRow("世界缩放(UI→世界)", &worldScaleValue, 0.001f, 0.0001f, 10.0f,
                                  "%.4f") &&
            mode == PropertyMode::Edit) {
            root.worldScale = worldScaleValue > 0.0001f ? worldScaleValue : 0.0001f;
        }
        widgets::TrackEdit(ctx.edit);
        widgets::HintText("需相机渲染才在游戏内可见；编辑器场景视图始终可见可编辑");
    } else if (root.renderMode == UIRootRenderMode::ScreenSpaceCamera) {
        // 渲染相机选择器：下拉列出场景内全部 Camera 实体（像 Unity Render Camera 一样任意指定）。
        std::vector<gs::Entity*> cameraEntities;
        if (ctx.scene != nullptr) {
            ctx.scene->ForEachEntity([&cameraEntities](gs::Entity& entity) {
                if (entity.Get<gs::Camera>() != nullptr) {
                    cameraEntities.push_back(&entity);
                }
            });
        }
        std::string targetPreview = "自动（活动相机）";
        if (!root.targetCamera.IsNull()) {
            if (ctx.scene == nullptr) {
                targetPreview = "（无场景上下文）";
            } else if (const gs::Entity* target = ctx.scene->Find(root.targetCamera);
                       target == nullptr) {
                targetPreview = "（引用失效，将回落活动相机）";
            } else {
                targetPreview = target->name;
                int sameNameCount = 0;
                for (gs::Entity* cameraEntity : cameraEntities) {
                    if (cameraEntity->name == target->name) {
                        ++sameNameCount;
                    }
                }
                if (sameNameCount > 1) {
                    targetPreview += " #" + std::to_string(target->id.index);
                }
                if (!target->active) {
                    targetPreview += "（已禁用，不绘制）";
                } else if (target->Get<gs::Camera>() == nullptr) {
                    targetPreview += "（非 Camera 组件，不绘制）";
                }
            }
        }
        if (ImGui::BeginCombo("渲染相机", targetPreview.c_str())) {
            ImGui::PushID("auto");
            if (ImGui::Selectable("自动（活动相机）", root.targetCamera.IsNull())) {
                if (mode == PropertyMode::Edit) {
                    root.targetCamera = EntityId{};
                }
            }
            ImGui::PopID();
            for (gs::Entity* cameraEntity : cameraEntities) {
                std::string label = cameraEntity->name;
                // 同名相机（如多个默认 "Camera"）追加序号，便于区分且避免 ImGui 列表项 ID 冲突。
                int sameNameCount = 0;
                for (gs::Entity* other : cameraEntities) {
                    if (other->name == cameraEntity->name) {
                        ++sameNameCount;
                    }
                }
                if (sameNameCount > 1) {
                    label += " #" + std::to_string(cameraEntity->id.index);
                }
                if (!cameraEntity->active) {
                    label += "（已禁用）";
                }
                const bool selected = root.targetCamera == cameraEntity->id;
                ImGui::PushID(static_cast<int>(cameraEntity->id.index));
                if (ImGui::Selectable(label.c_str(), selected)) {
                    if (mode == PropertyMode::Edit) {
                        root.targetCamera = cameraEntity->id;
                    }
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        widgets::TrackEdit(ctx.edit);
        if (ctx.scene != nullptr) {
            if (root.targetCamera.IsNull()) {
                if (const gs::Entity* active = gs::Camera::FindActive(*ctx.scene);
                    active != nullptr) {
                    ImGui::TextDisabled("当前解析: 活动相机 '%s'", active->name.c_str());
                } else {
                    ImGui::TextDisabled("当前解析: 场景无可用相机，编辑器 3D 视图使用场景视图相机");
                }
            } else if (const gs::Entity* target = ctx.scene->Find(root.targetCamera);
                       target == nullptr) {
                ImGui::TextDisabled("当前解析: 引用失效，回落活动相机（无则场景视图相机）");
            } else if (!target->active) {
                ImGui::TextDisabled("当前解析: '%s' 已禁用，不绘制", target->name.c_str());
            } else if (target->Get<gs::Camera>() == nullptr) {
                ImGui::TextDisabled("当前解析: '%s' 非 Camera 组件，不绘制", target->name.c_str());
            } else {
                ImGui::TextDisabled("当前解析: 指定相机 '%s'", target->name.c_str());
            }
        }
        if (ImGui::SmallButton("使用所选")) {
            if (mode == PropertyMode::Edit && !ctx.selectedEntity.IsNull()) {
                root.targetCamera = ctx.selectedEntity;
            }
        }
        widgets::TrackEdit(ctx.edit);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("把 targetCamera 设为层级/场景中当前选中的实体");
        }
        float planeDistanceValue = root.planeDistance;
        if (widgets::DragFloatRow("平面距离", &planeDistanceValue, 0.1f, 0.05f, 1000.0f,
                                  "%.2f") &&
            mode == PropertyMode::Edit) {
            root.planeDistance = std::max(planeDistanceValue, 0.05f);
        }
        widgets::TrackEdit(ctx.edit);
        if (cameraEntities.empty()) {
            widgets::HintText("场景中没有 Camera 实体：可先在「创建 → 相机」创建后在此指定；编辑器视图暂用场景视图相机预览");
        }
        widgets::HintText("画布每帧跟随所选渲染相机，自身 Transform 位姿不参与");
        widgets::HintText("未指定时取活动相机；按视锥重缩放，屏幕大小恒定");
    } else {
        widgets::HintText("overlay：独立屏幕相机、恒画在世界之上");
        if (overlayTransformIgnored) {
            widgets::HintText("Overlay 模式下 Transform 不参与渲染");
        }
    }

    if (root.scaleMode == UIRootScaleMode::MatchWidthOrHeight) {
        float match = root.match;
        if (widgets::DragFloatRow("宽/高权重", &match, 0.01f, 0.0f, 1.0f, "%.2f") &&
            mode == PropertyMode::Edit) {
            root.match = std::clamp(match, 0.0f, 1.0f);
        }
        widgets::TrackEdit(ctx.edit);
        widgets::HintText("0 = 按宽匹配，1 = 按高匹配，0.5 = 折中（同 Unity CanvasScaler）");
    }

    static TextEditBuffer<256> s_DefaultTexState{};
    DrawAssetPathField(s_DefaultTexState, ctx.entity, "默认主题纹理", root.defaultTexturePath,
                       mode, ctx);
    if (root.defaultTexture != nullptr) {
        ImGui::Image(ImGuiBackend::ToTexture(root.defaultTexture), ImVec2(32.0f, 32.0f));
        ImGui::SameLine();
        widgets::HintText("运行时默认纹理: 已绑定（本画布下 UIImage 缺纹理时回退到它）");
    } else {
        widgets::HintText("运行时默认纹理: 未绑定（UIImage 缺纹理时回退纯色块）");
    }
    widgets::HintText("可选：assets/textures/gui/ 提供中性九宫格主题；引擎模块不硬编码资源路径");

    if (!root.canvasRect.IsEmpty()) {
        char info[128] = {};
        std::snprintf(info, sizeof(info), "当前缩放 %.3fx，画布 %.0f x %.0f（UI 单位）",
                      root.runtimeScale, root.canvasRect.width, root.canvasRect.height);
        ImGui::TextDisabled("%s", info);
    }
    if (root.renderMode == UIRootRenderMode::Overlay) {
        widgets::HintText("UI 使用独立屏幕空间相机绘制，不受场景相机平移/缩放影响");
    }
}

void DrawUILayout(UILayout& layout, PropertyMode mode, PropertyDrawContext& ctx) {
    float anchorMin[2] = {layout.anchorMin.x, layout.anchorMin.y};
    if (widgets::DragFloat2Row("锚点最小", anchorMin, 0.01f, 0.0f, 1.0f, "%.2f") &&
        mode == PropertyMode::Edit) {
        layout.anchorMin = glm::vec2{anchorMin[0], anchorMin[1]};
    }
    widgets::TrackEdit(ctx.edit);

    float anchorMax[2] = {layout.anchorMax.x, layout.anchorMax.y};
    if (widgets::DragFloat2Row("锚点最大", anchorMax, 0.01f, 0.0f, 1.0f, "%.2f") &&
        mode == PropertyMode::Edit) {
        layout.anchorMax = glm::vec2{anchorMax[0], anchorMax[1]};
    }
    widgets::TrackEdit(ctx.edit);

    if (layout.layoutControlled) {
        ImGui::TextDisabled("由布局组控制");
        widgets::HintText("offset.x/y 每帧由父级 UIStackLayout 覆写；宽/高 (z/w) 仍有效");
    }

    float offset[4] = {layout.offset.x, layout.offset.y, layout.offset.z, layout.offset.w};
    if (widgets::DragFloat4Row("偏移", offset, 1.0f, 0.0f, 0.0f, "%.1f") &&
        mode == PropertyMode::Edit) {
        layout.offset = glm::vec4{offset[0], offset[1], offset[2], offset[3]};
    }
    widgets::TrackEdit(ctx.edit);
    widgets::HintText("定点轴（min==max）：x/y 为相对锚点的左/上偏移，z/w 为宽/高");
    widgets::HintText("拉伸轴（min!=max）：x/y 为左/上内缩，z/w 为右/下内缩");

    float pivot[2] = {layout.pivot.x, layout.pivot.y};
    if (widgets::DragFloat2Row("轴心 Pivot", pivot, 0.01f, 0.0f, 1.0f, "%.2f") &&
        mode == PropertyMode::Edit) {
        layout.pivot = glm::vec2{pivot[0], pivot[1]};
    }
    widgets::TrackEdit(ctx.edit);

    if (layout.layoutValid) {
        char info[160] = {};
        std::snprintf(info, sizeof(info), "解析矩形: x=%.1f y=%.1f w=%.1f h=%.1f（缩放 %.2fx）",
                      layout.worldRect.x, layout.worldRect.y, layout.worldRect.width,
                      layout.worldRect.height, layout.rootScale);
        ImGui::TextDisabled("%s", info);
        if (layout.hasClip) {
            char clipInfo[160] = {};
            std::snprintf(clipInfo, sizeof(clipInfo), "裁剪矩形: x=%.1f y=%.1f w=%.1f h=%.1f",
                          layout.clipRect.x, layout.clipRect.y, layout.clipRect.width,
                          layout.clipRect.height);
            ImGui::TextDisabled("%s", clipInfo);
        }
    } else {
        widgets::HintText("解析矩形: 未布局（实体需挂在 UIRoot/Canvas 的 Transform 子树下）");
    }
    widgets::HintText("UI 布局不读取 Transform 位置/旋转/缩放");
}

void DrawUIImage(UIImage& image, PropertyMode mode, PropertyDrawContext& ctx) {
    static TextEditBuffer<256> s_PathState{};
    DrawAssetPathField(s_PathState, ctx.entity, "纹理", image.texturePath, mode, ctx);

    if (image.texture != nullptr) {
        ImGui::Image(ImGuiBackend::ToTexture(image.texture), ImVec2(32.0f, 32.0f));
        ImGui::SameLine();
    }
    widgets::HintText(image.texture != nullptr ? "运行时纹理: 已绑定"
                                               : "运行时纹理: 未绑定（按纯色块显示）");

    bool sliced = image.sliced;
    if (ImGui::Checkbox("九宫格", &sliced) && mode == PropertyMode::Edit) {
        image.sliced = sliced;
    }
    widgets::TrackEdit(ctx.edit);

    float border[4] = {image.border.x, image.border.y, image.border.z, image.border.w};
    if (widgets::DragFloat4Row("九宫格边框", border, 1.0f, 0.0f, 4096.0f, "%.0f") &&
        mode == PropertyMode::Edit) {
        image.border = glm::vec4{border[0], border[1], border[2], border[3]};
    }
    widgets::TrackEdit(ctx.edit);
    widgets::HintText("边框顺序：左 / 上 / 右 / 下，单位是纹理像素；未勾选九宫格时忽略");

    DrawColorRow("颜色", image.color, mode, ctx);
}

void DrawUIText(UIText& text, PropertyMode mode, PropertyDrawContext& ctx) {
    static TextEditBuffer<1024> s_TextState{};
    DrawMultilineTextField(s_TextState, ctx.entity, "文本", text.text, mode, ctx);

    static TextEditBuffer<256> s_FontState{};
    DrawAssetPathField(s_FontState, ctx.entity, "字体", text.fontPath, mode, ctx);

    if (text.font != nullptr && text.fontTexture != nullptr) {
        char info[160] = {};
        std::snprintf(info, sizeof(info), "字体绑定: 已绑定（%zu 字形，原始字号 %dpx）",
                      text.font->GlyphCount(), text.font->PixelSize());
        ImGui::TextDisabled("%s", info);
    } else {
        widgets::HintText("字体绑定: 未绑定（为空或加载失败时不绘制文字）");
    }
    widgets::HintText("通用字体：fonts/gui/noto16.fnt（Noto Sans SC / OFL-1.1 子集）");

    float size = text.size;
    if (widgets::DragFloatRow("字号", &size, 1.0f, 1.0f, 512.0f, "%.0f") &&
        mode == PropertyMode::Edit) {
        text.size = size;
    }
    widgets::TrackEdit(ctx.edit);
    widgets::HintText("字号相对字体原始像素缩放；noto16 为 16px（16 为 1 倍）");

    int alignIndex = 0;
    if (text.align == gs::TextAlign::Center) {
        alignIndex = 1;
    } else if (text.align == gs::TextAlign::Right) {
        alignIndex = 2;
    }
    const char* alignItems[] = {"左对齐", "居中", "右对齐"};
    if (ImGui::Combo("对齐", &alignIndex, alignItems, 3) && mode == PropertyMode::Edit) {
        text.align = alignIndex == 1   ? gs::TextAlign::Center
                     : alignIndex == 2 ? gs::TextAlign::Right
                                       : gs::TextAlign::Left;
    }
    widgets::TrackEdit(ctx.edit);

    DrawColorRow("颜色", text.color, mode, ctx);
}

} // namespace

void RegisterGuiDrawers() {
    PropertyRegistry& registry = PropertyRegistry::Get();
    using namespace gs::gui;

    const std::string rootName{UIRoot{}.TypeName()};
    const std::string layoutName{UILayout{}.TypeName()};
    const std::string imageName{UIImage{}.TypeName()};
    const std::string textName{UIText{}.TypeName()};
    const std::string buttonName{UIButton{}.TypeName()};
    const std::string toggleName{UIToggle{}.TypeName()};
    const std::string toggleGroupName{UIToggleGroup{}.TypeName()};
    const std::string sliderName{UISlider{}.TypeName()};
    const std::string stackName{UIStackLayout{}.TypeName()};
    const std::string gridName{UIGridLayout{}.TypeName()};
    const std::string csfName{UIContentSizeFitter{}.TypeName()};
    const std::string maskName{UIRectMask{}.TypeName()};
    const std::string shadowName{UIShadow{}.TypeName()};
    const std::string outlineName{UIOutline{}.TypeName()};
    const std::string scrollName{UIScrollRect{}.TypeName()};

    registry.RegisterDrawer<UIRoot>(rootName, &DrawUIRoot);
    registry.RegisterDrawer<UILayout>(layoutName, &DrawUILayout);
    registry.RegisterDrawer<UIImage>(imageName, &DrawUIImage);
    registry.RegisterDrawer<UIText>(textName, &DrawUIText);
    registry.RegisterDrawer<UIButton>(buttonName, &DrawUIButton);
    registry.RegisterDrawer<UIToggle>(toggleName, &DrawUIToggle);
    registry.RegisterDrawer<UIToggleGroup>(toggleGroupName, &DrawUIToggleGroup);
    registry.RegisterDrawer<UISlider>(sliderName, &DrawUISlider);
    registry.RegisterDrawer<UIStackLayout>(stackName, &DrawUIStackLayout);
    registry.RegisterDrawer<UIGridLayout>(gridName, &DrawUIGridLayout);
    registry.RegisterDrawer<UIContentSizeFitter>(csfName, &DrawUIContentSizeFitter);
    registry.RegisterDrawer<UIRectMask>(maskName, &DrawUIRectMask);
    registry.RegisterDrawer<UIShadow>(shadowName, &DrawUIShadow);
    registry.RegisterDrawer<UIOutline>(outlineName, &DrawUIOutline);
    registry.RegisterDrawer<UIScrollRect>(scrollName, &DrawUIScrollRect);

    registry.RegisterRemove<UIRoot>(rootName);
    registry.RegisterRemove<UILayout>(layoutName);
    registry.RegisterRemove<UIImage>(imageName);
    registry.RegisterRemove<UIText>(textName);
    registry.RegisterRemove<UIButton>(buttonName);
    registry.RegisterRemove<UIToggle>(toggleName);
    registry.RegisterRemove<UIToggleGroup>(toggleGroupName);
    registry.RegisterRemove<UISlider>(sliderName);
    registry.RegisterRemove<UIStackLayout>(stackName);
    registry.RegisterRemove<UIGridLayout>(gridName);
    registry.RegisterRemove<UIContentSizeFitter>(csfName);
    registry.RegisterRemove<UIRectMask>(maskName);
    registry.RegisterRemove<UIShadow>(shadowName);
    registry.RegisterRemove<UIOutline>(outlineName);
    registry.RegisterRemove<UIScrollRect>(scrollName);
}

} // namespace gs::editor
