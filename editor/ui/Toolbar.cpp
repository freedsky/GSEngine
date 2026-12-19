#include "editor/ui/Toolbar.h"

#include <format>
#include <string>

#include "imgui.h"
// BeginViewportSideBar 在 imgui_internal.h（与 StatusBar 用法一致）。
#include "imgui_internal.h"

#include "editor/core/EditorActions.h"
#include "editor/core/EditorContext.h"

namespace gs::editor {
namespace {

constexpr const char* kToolbarWindow = "##GSEngineToolbar";

void ActionButton(EditorContext& ctx, EditorActionId id, const char* label,
                  const char* tooltip) {
    const bool enabled = IsActionEnabled(ctx, id);
    ImGui::BeginDisabled(!enabled);
    if (ImGui::SmallButton(label)) {
        InvokeAction(ctx, id);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", tooltip);
    }
}

} // namespace

void Toolbar::Draw(EditorContext& ctx) {
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float height = ImGui::GetFrameHeight();
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar |
                                   ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_MenuBar;

    // 注意：BeginViewportSideBar 内部就是 Begin()，无论返回值如何都必须配 End()。
    const bool open = ImGui::BeginViewportSideBar(kToolbarWindow, viewport, ImGuiDir_Up,
                                                  height, flags);
    if (open && ImGui::BeginMenuBar()) {
        ActionButton(ctx, EditorActionId::NewScene, "新建", "新建场景 (Ctrl+N)");
        ImGui::SameLine();
        ActionButton(ctx, EditorActionId::OpenScene, "打开", "打开场景 (Ctrl+O)");
        ImGui::SameLine();
        ActionButton(ctx, EditorActionId::Save, "保存", "保存当前场景 (Ctrl+S)");

        ImGui::SameLine();
        ImGui::TextDisabled("|");
        ImGui::SameLine();
        ActionButton(ctx, EditorActionId::Play, "播放", "播放 / 恢复 (F5)");
        ImGui::SameLine();
        ActionButton(ctx, EditorActionId::Pause, "暂停", "暂停播放 (F6)");
        ImGui::SameLine();
        ActionButton(ctx, EditorActionId::Step, "单步", "单步推进 1/60 秒 (F10，仅暂停时)");
        ImGui::SameLine();
        ActionButton(ctx, EditorActionId::Stop, "停止", "停止并还原场景 (Shift+F5)");

        ImGui::SameLine();
        ImGui::TextDisabled("|");
        ImGui::SameLine();

        const std::string sceneName =
            ctx.files.HasPath() ? ctx.files.Path() : std::string{"(空场景)"};
        const char* playText = "编辑";
        if (ctx.play.IsPlaying()) {
            playText = "播放中";
        } else if (ctx.play.IsPaused()) {
            playText = "已暂停";
        }
        const std::string status = std::format("{}{}  |  {}  |  缩放 {:.0f}%", sceneName,
                                               ctx.IsDirty() ? " *" : "", playText,
                                               ctx.sceneViewZoom * 100.0f);
        ImGui::TextUnformatted(status.c_str());

        ImGui::EndMenuBar();
    }
    ImGui::End();
}

} // namespace gs::editor
