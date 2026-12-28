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
constexpr const char* kOpenWorldTitle = "打开世界##open_world";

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

// M4.2：Ctrl+O / 菜单「打开场景…」→ 列出 assets/scenes/*.scene 的模态框。
// 打开失败保持当前场景不变（SceneFileService::Open 的既有保证），错误显示在框内。
void DrawOpenScene(EditorContext& ctx) {
    static std::vector<std::string> s_Scenes;
    static int s_Selected = -1;
    static std::string s_Error;

    if (ctx.requestOpenScene) {
        ctx.requestOpenScene = false;
        s_Error.clear();
        s_Selected = -1;
        s_Scenes.clear();
        if (const auto root = gs::AssetPaths::AssetsRoot(); root.has_value()) {
            if (const auto entries = gs::FileSystem::ListDirectory(*root + "/scenes")) {
                for (const gs::FileSystem::DirEntry& entry : *entries) {
                    if (entry.isDirectory || !EndsWithSceneNoCase(entry.name)) {
                        continue;
                    }
                    s_Scenes.push_back(entry.name);
                }
            }
        }
        std::sort(s_Scenes.begin(), s_Scenes.end());
        // 预选当前场景（方便看清"现在打开的是哪个"）
        if (ctx.files.HasPath()) {
            for (int i = 0; i < static_cast<int>(s_Scenes.size()); ++i) {
                if ("scenes/" + s_Scenes[static_cast<std::size_t>(i)] == ctx.files.Path()) {
                    s_Selected = i;
                    break;
                }
            }
        }
        ImGui::OpenPopup(kOpenSceneTitle);
    }
    if (!ImGui::BeginPopupModal(kOpenSceneTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    ctx.anyModalOpen = true;

    ImGui::TextUnformatted("选择要打开的场景（assets/scenes/*.scene）：");
    ImGui::Spacing();
    if (s_Scenes.empty()) {
        ImGui::TextDisabled("（assets/scenes 下没有 .scene 文件）");
    } else {
        ImGui::BeginChild("##open_scene_list", ImVec2(360.0f, 180.0f), true);
        for (int i = 0; i < static_cast<int>(s_Scenes.size()); ++i) {
            const bool selected = (s_Selected == i);
            if (ImGui::Selectable(s_Scenes[static_cast<std::size_t>(i)].c_str(), selected,
                                  ImGuiSelectableFlags_AllowDoubleClick)) {
                s_Selected = i;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    const std::string relative =
                        "scenes/" + s_Scenes[static_cast<std::size_t>(i)];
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
        const std::string relative = "scenes/" + s_Scenes[static_cast<std::size_t>(s_Selected)];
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

// M16.5：文件 →「打开世界…」→ 列出 assets/worlds/*/*.world 的模态框。
// 打开失败保持当前场景/世界不变（OpenWorldEditor 先解析与校验清单，再关闭旧世界）。
void DrawOpenWorld(EditorContext& ctx) {
    static std::vector<std::string> s_Worlds;
    static int s_Selected = -1;
    static std::string s_Error;

    if (ctx.requestOpenWorld) {
        ctx.requestOpenWorld = false;
        s_Error.clear();
        s_Selected = -1;
        s_Worlds = ListWorlds();
        // 预选当前世界：ctx.worldPath 是解析后的绝对路径，以 "/<相对路径>" 结尾即命中。
        for (int i = 0; i < static_cast<int>(s_Worlds.size()); ++i) {
            const std::string& relative = s_Worlds[static_cast<std::size_t>(i)];
            if (ctx.worldPath.size() > relative.size() &&
                ctx.worldPath.compare(ctx.worldPath.size() - relative.size(), relative.size(),
                                      relative) == 0 &&
                (ctx.worldPath[ctx.worldPath.size() - relative.size() - 1] == '/' ||
                 ctx.worldPath[ctx.worldPath.size() - relative.size() - 1] == '\\')) {
                s_Selected = i;
                break;
            }
        }
        ImGui::OpenPopup(kOpenWorldTitle);
    }
    if (!ImGui::BeginPopupModal(kOpenWorldTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    ctx.anyModalOpen = true;

    ImGui::TextUnformatted("选择要打开的世界（assets/worlds/*/*.world）：");
    ImGui::Spacing();
    if (s_Worlds.empty()) {
        ImGui::TextDisabled("（assets/worlds 下没有 .world 文件，可用 world.pack 打包当前场景）");
    } else {
        ImGui::BeginChild("##open_world_list", ImVec2(420.0f, 180.0f), true);
        for (int i = 0; i < static_cast<int>(s_Worlds.size()); ++i) {
            const bool selected = (s_Selected == i);
            const std::string& relative = s_Worlds[static_cast<std::size_t>(i)];
            if (ImGui::Selectable(relative.c_str(), selected, ImGuiSelectableFlags_AllowDoubleClick)) {
                s_Selected = i;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    if (OpenWorldEditor(ctx, relative)) {
                        ctx.statusError.clear();
                        s_Error.clear();
                        ImGui::CloseCurrentPopup();
                    } else {
                        s_Error = "打开失败（当前场景/世界保持不变，详见控制台日志）";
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
        const std::string relative = s_Worlds[static_cast<std::size_t>(s_Selected)];
        if (OpenWorldEditor(ctx, relative)) {
            ctx.statusError.clear();
            s_Error.clear();
            ImGui::CloseCurrentPopup();
        } else {
            s_Error = "打开失败（当前场景/世界保持不变，详见控制台日志）";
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
    DrawNewConfirm(ctx);
    DrawSaveAs(ctx);
    DrawOpenScene(ctx);
    DrawOpenWorld(ctx);
}

} // namespace gs::editor
