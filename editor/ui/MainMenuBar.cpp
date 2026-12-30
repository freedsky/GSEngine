#include "editor/ui/MainMenuBar.h"

#include <string>

#include "imgui.h"

#include "core/Log.h"
#include "editor/core/EditorActions.h"
#include "editor/core/EditorContext.h"
#include "editor/ui/EditorLayout.h"
#include "platform/Window.h"

namespace gs::editor {
namespace {

// 菜单项统一走动作表（M4.2）：名称/快捷键/可用条件/执行体都来自 EditorActions。
// labelOverride 用于动态文案（如「撤销 修改 Transform」）。
void ActionMenuItem(EditorContext& ctx, EditorActionId id, const char* labelOverride = nullptr) {
    const EditorActionEntry* entry = FindEditorAction(id);
    if (entry == nullptr) {
        return;
    }
    const char* label = (labelOverride != nullptr) ? labelOverride : entry->label;
    const bool enabled = IsActionEnabled(ctx, id);
    if (ImGui::MenuItem(label, entry->shortcutLabel, false, enabled)) {
        InvokeAction(ctx, id);
    }
}

} // namespace

void MainMenuBar::Draw(EditorContext& ctx) {
    if (!ImGui::BeginMainMenuBar()) {
        return;
    }

    const bool editable = ctx.IsEditable();

    if (ImGui::BeginMenu("文件")) {
        ActionMenuItem(ctx, EditorActionId::NewScene);
        ActionMenuItem(ctx, EditorActionId::OpenScene);
        if (ImGui::MenuItem("重新加载当前场景", nullptr, false, editable && ctx.files.HasPath())) {
            ReloadScene(ctx);
        }
        if (ctx.IsWorldMode()) {
            ActionMenuItem(ctx, EditorActionId::CloseWorld); // M16.5：退出世界编辑模式
        }
        ImGui::Separator();
        ActionMenuItem(ctx, EditorActionId::Save, ctx.IsWorldMode() ? "保存世界" : nullptr);
        ActionMenuItem(ctx, EditorActionId::SaveAs);
        ImGui::Separator();
        if (ImGui::MenuItem("退出", "Alt+F4")) {
            ctx.engine.window.RequestClose();
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("编辑")) {
        const std::string undoLabel =
            ctx.undo.CanUndo() ? std::string{"撤销 "} + ctx.undo.UndoName() : std::string{"撤销"};
        ActionMenuItem(ctx, EditorActionId::Undo, undoLabel.c_str());
        const std::string redoLabel =
            ctx.undo.CanRedo() ? std::string{"重做 "} + ctx.undo.RedoName() : std::string{"重做"};
        ActionMenuItem(ctx, EditorActionId::Redo, redoLabel.c_str());
        ImGui::Separator();
        ActionMenuItem(ctx, EditorActionId::Delete);
        ActionMenuItem(ctx, EditorActionId::Duplicate);
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("播放")) {
        ActionMenuItem(ctx, EditorActionId::Play);
        ActionMenuItem(ctx, EditorActionId::Pause);
        // 「继续」只暂停态可用：动作表里 F5 兼任播放/恢复，这里给菜单一个独立入口。
        if (ImGui::MenuItem("继续", nullptr, false, ctx.play.IsPaused())) {
            PlayResume(ctx);
        }
        ActionMenuItem(ctx, EditorActionId::Step);
        ImGui::Separator();
        ActionMenuItem(ctx, EditorActionId::Stop);
        ImGui::Separator();
        // S4.5：热重载策略开关（默认停播后重载；勾选=播放中立即重载，Play 不中断）。
        if (ImGui::MenuItem("脚本热重载：播放中立即重载", nullptr,
                            &ctx.scriptHotReloadImmediate)) {
            GS_LOG_INFO("编辑器: 脚本热重载策略 → {}",
                        ctx.scriptHotReloadImmediate ? "播放中立即重载"
                                                     : "停播后重载（默认）");
        }
        if (!ctx.scriptHotReloadStatus.empty()) {
            if (ctx.scriptHotReloadFailed) {
                ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.45f, 1.0f), "脚本: %s",
                                   ctx.scriptHotReloadStatus.c_str());
            } else {
                ImGui::TextDisabled("脚本: %s", ctx.scriptHotReloadStatus.c_str());
            }
        }
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("视图")) {
        // 面板右上角关闭只是隐藏，勾选这里重新显示。
        ImGui::MenuItem(kHierarchyWindow, nullptr, &ctx.showHierarchy);
        ImGui::MenuItem(kInspectorWindow, nullptr, &ctx.showInspector);
        ImGui::MenuItem(kSceneViewWindow, nullptr, &ctx.showSceneView);
        ImGui::MenuItem(kProjectWindow, nullptr, &ctx.showProject);
        ImGui::MenuItem(kConsoleWindow, nullptr, &ctx.showConsole);
        ImGui::MenuItem(kTerrainWindow, nullptr, &ctx.showTerrain); // M17.3/R2.4：地形面板
        ImGui::Separator();
        ActionMenuItem(ctx, EditorActionId::Focus);
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("调试")) {
        // R2.4：世界面板降级为默认隐藏的流送调试浮窗（不随打开世界自动弹出）。
        ImGui::MenuItem("流送", nullptr, &ctx.showWorld);
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("设置")) {
        // 渲染设置浮窗：整合调试视图 / 阴影 / 后处理 / GPU 统计（关闭只是隐藏，可再打开）。
        ImGui::MenuItem(kRenderSettingsWindow, nullptr, &ctx.showRenderSettings);
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu("帮助")) {
        ImGui::MenuItem("关于 GSEngine 编辑器", nullptr, false, false);
        ImGui::EndMenu();
    }

    ImGui::EndMainMenuBar();
}

} // namespace gs::editor
