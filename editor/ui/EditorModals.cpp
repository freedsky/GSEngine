#include "editor/ui/EditorModals.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>
#include <vector>

#include "imgui.h"

#include "assets/AssetPaths.h"
#include "editor/core/EditorActions.h"
#include "editor/core/EditorContext.h"
#include "editor/core/WorldFileService.h"
#include "platform/FileSystem.h"

namespace gs::editor {
namespace {

constexpr const char* kNewConfirmTitle = "未保存修改##new_confirm";
constexpr const char* kSaveAsTitle = "另存为##save_as";
constexpr const char* kOpenSceneTitle = "打开场景##open_scene";

std::string FileNameOf(const std::string& path) {
    const std::string::size_type slash = path.find_last_of("/\\");
    return (slash == std::string::npos) ? path : path.substr(slash + 1);
}

// 与 SceneFileService 的 EndsWithNoCase 同口径：.scene 扩展名不分大小写
// （否则启动时能打开的 Foo.SCENE 在「打开场景」框里会消失）。
bool EndsWithSceneNoCase(const std::string& name) {
    constexpr const char* kSuffix = ".scene";
    constexpr std::size_t kLength = 6;
    if (name.size() <= kLength) {
        return false;
    }
    for (std::size_t i = 0; i < kLength; ++i) {
        const auto lhs = static_cast<unsigned char>(name[name.size() - kLength + i]);
        const auto rhs = static_cast<unsigned char>(kSuffix[i]);
        if (std::tolower(lhs) != std::tolower(rhs)) {
            return false;
        }
    }
    return true;
}

void DrawNewConfirm(EditorContext& ctx) {
    if (ctx.requestNewConfirm) {
        ctx.requestNewConfirm = false;
        ImGui::OpenPopup(kNewConfirmTitle);
    }
    if (!ImGui::BeginPopupModal(kNewConfirmTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    ctx.anyModalOpen = true;

    ImGui::TextUnformatted("当前场景有未保存的修改，放弃并新建？");
    ImGui::Spacing();
    if (ImGui::Button("放弃并新建", ImVec2(120.0f, 0.0f))) {
        NewScene(ctx);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("取消", ImVec2(120.0f, 0.0f))) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void DrawSaveAs(EditorContext& ctx) {
    static char s_Buffer[256] = {};
    static bool s_FocusNext = false;
    static std::string s_LastError;

    if (ctx.requestSaveAs) {
        ctx.requestSaveAs = false;
        s_LastError.clear();
        // 预填当前文件名（有路径时），方便"另存为另一个名字"。
        const std::string prefill = ctx.files.HasPath() ? FileNameOf(ctx.files.Path()) : std::string{};
        std::snprintf(s_Buffer, sizeof(s_Buffer), "%s", prefill.c_str());
        s_FocusNext = true;
        ImGui::OpenPopup(kSaveAsTitle);
    }
    if (!ImGui::BeginPopupModal(kSaveAsTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    ctx.anyModalOpen = true;

    ImGui::TextUnformatted("输入文件名（保存到 assets/scenes/）或相对 assets/ 的路径，自动补 .scene：");
    ImGui::SetNextItemWidth(420.0f);
    if (s_FocusNext) {
        ImGui::SetKeyboardFocusHere();
        s_FocusNext = false;
    }
    const bool enterPressed =
        ImGui::InputText("##save_name", s_Buffer, sizeof(s_Buffer), ImGuiInputTextFlags_EnterReturnsTrue);

    // 实时显示规范化后的目标绝对路径，避免"以为存到了别处"。
    const std::string normalized = SceneFileService::NormalizeScenePath(s_Buffer);
    const std::string fullPath = SceneFileService::ResolveScenePath(normalized);
    if (normalized.empty()) {
        ImGui::TextDisabled("目标: （请输入文件名）");
    } else {
        ImGui::TextDisabled("目标: %s", fullPath.empty() ? "(assets 根目录不可用)" : fullPath.c_str());
    }
    if (!s_LastError.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.42f, 1.0f), "%s", s_LastError.c_str());
    }

    ImGui::Spacing();
    const bool saveClicked = ImGui::Button("保存", ImVec2(120.0f, 0.0f));
    if (saveClicked || enterPressed) {
        if (normalized.empty()) {
            s_LastError = "文件名不能为空";
        } else if (SaveSceneAs(ctx, s_Buffer)) {
            ImGui::CloseCurrentPopup();
        } else {
            s_LastError = "保存失败（详见控制台日志），当前路径与场景保持不变";
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("取消", ImVec2(120.0f, 0.0f))) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// R2.4：统一打开入口——按扩展名识别 .scene / .world（.world = 分片世界 + 地形组件场景）。
// 列出 assets/scenes/*.scene 与 assets/worlds/*/*.world；打开失败保持当前场景不变。
void DrawOpenScene(EditorContext& ctx) {
    static std::vector<std::string> s_Entries;
    static int s_Selected = -1;
    static std::string s_Error;

    const auto matchesCurrentWorld = [&ctx](const std::string& relative) {
        if (ctx.worldPath.size() <= relative.size()) {
            return false;
        }
        if (ctx.worldPath.compare(ctx.worldPath.size() - relative.size(), relative.size(),
                                  relative) != 0) {
            return false;
        }
        const char before = ctx.worldPath[ctx.worldPath.size() - relative.size() - 1];
        return before == '/' || before == '\\';
    };

    if (ctx.requestOpenScene) {
        ctx.requestOpenScene = false;
        s_Error.clear();
        s_Selected = -1;
        s_Entries.clear();
        if (const auto root = gs::AssetPaths::AssetsRoot(); root.has_value()) {
            if (const auto entries = gs::FileSystem::ListDirectory(*root + "/scenes")) {
                for (const gs::FileSystem::DirEntry& entry : *entries) {
                    if (entry.isDirectory || !EndsWithSceneNoCase(entry.name)) {
                        continue;
                    }
                    s_Entries.push_back("scenes/" + entry.name);
                }
            }
        }
        for (const std::string& world : ListWorlds()) {
            s_Entries.push_back(world);
        }
        std::sort(s_Entries.begin(), s_Entries.end());
        // 预选当前场景/世界（方便看清"现在打开的是哪个"）
        for (int i = 0; i < static_cast<int>(s_Entries.size()); ++i) {
            const std::string& relative = s_Entries[static_cast<std::size_t>(i)];
            if ((ctx.files.HasPath() && relative == ctx.files.Path()) ||
                matchesCurrentWorld(relative)) {
                s_Selected = i;
                break;
            }
        }
        ImGui::OpenPopup(kOpenSceneTitle);
    }
    if (!ImGui::BeginPopupModal(kOpenSceneTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    ctx.anyModalOpen = true;

    ImGui::TextUnformatted("选择要打开的场景（assets/scenes/*.scene 或 assets/worlds/*/*.world）：");
    ImGui::Spacing();
    if (s_Entries.empty()) {
        ImGui::TextDisabled("（assets/scenes 下没有 .scene，assets/worlds 下没有 .world 文件）");
    } else {
        ImGui::BeginChild("##open_scene_list", ImVec2(420.0f, 200.0f), true);
        for (int i = 0; i < static_cast<int>(s_Entries.size()); ++i) {
            const bool selected = (s_Selected == i);
            const std::string& relative = s_Entries[static_cast<std::size_t>(i)];
            if (ImGui::Selectable(relative.c_str(), selected,
                                  ImGuiSelectableFlags_AllowDoubleClick)) {
                s_Selected = i;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    if (OpenScene(ctx, relative)) {
                        ctx.statusError.clear();
                        s_Error.clear();
                        ImGui::CloseCurrentPopup();
                    } else {
                        s_Error = "打开失败（当前场景保持不变，详见控制台日志）";
                    }
                }
            }
        }
        ImGui::EndChild();
    }
    if (!s_Error.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.42f, 1.0f), "%s", s_Error.c_str());
    }

    ImGui::Spacing();
    ImGui::BeginDisabled(s_Selected < 0);
    const bool openClicked = ImGui::Button("打开", ImVec2(120.0f, 0.0f));
    ImGui::EndDisabled();
    if (openClicked && s_Selected >= 0) {
        const std::string relative = s_Entries[static_cast<std::size_t>(s_Selected)];
        if (OpenScene(ctx, relative)) {
            ctx.statusError.clear();
            s_Error.clear();
            ImGui::CloseCurrentPopup();
        } else {
            s_Error = "打开失败（当前场景保持不变，详见控制台日志）";
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("取消", ImVec2(120.0f, 0.0f))) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

} // namespace

void EditorModals::Draw(EditorContext& ctx) {
    ctx.anyModalOpen = false;
    if (ctx.requestOpenWorld) { // M16.5 旧入口兼容别名：统一走打开场景列表
        ctx.requestOpenWorld = false;
        ctx.requestOpenScene = true;
    }
    DrawNewConfirm(ctx);
    DrawSaveAs(ctx);
    DrawOpenScene(ctx);
}

} // namespace gs::editor
