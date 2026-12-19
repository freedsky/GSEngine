#include "editor/ui/ProjectPanel.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>

#include "imgui.h"

#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "editor/core/EditorActions.h"
#include "editor/core/EditorContext.h"
#include "editor/ui/EditorLayout.h"

namespace gs::editor {
namespace {

// .scene 扩展名判断不分大小写（与 SceneFileService::NormalizeScenePath / OpenInitial 同口径）。
bool EndsWithSceneNoCase(std::string_view text) {
    constexpr std::string_view kSuffix = ".scene";
    if (text.size() <= kSuffix.size()) {
        return false;
    }
    const std::size_t offset = text.size() - kSuffix.size();
    for (std::size_t i = 0; i < kSuffix.size(); ++i) {
        const auto lhs = static_cast<unsigned char>(text[offset + i]);
        const auto rhs = static_cast<unsigned char>(kSuffix[i]);
        if (std::tolower(lhs) != std::tolower(rhs)) {
            return false;
        }
    }
    return true;
}

std::string JoinRelative(const std::string& dir, const std::string& name) {
    return dir.empty() ? name : dir + "/" + name;
}

bool ContainsIgnoreCase(std::string_view text, std::string_view needle) {
    if (needle.empty() || needle.size() > text.size()) {
        return false;
    }
    for (std::size_t i = 0; i + needle.size() <= text.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            const char a =
                static_cast<char>(std::tolower(static_cast<unsigned char>(text[i + j])));
            const char b =
                static_cast<char>(std::tolower(static_cast<unsigned char>(needle[j])));
            if (a != b) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

struct SearchMatch {
    std::string relative;
    std::string name;
    bool isDirectory = false;
};

// 递归收集路径（相对路径，含子目录）命中关键字的条目：顶层目录名多半对不上
// 用户输入的资源名（如 "atlas"），只过滤顶层会得到空列表。
void CollectMatches(const std::string& root, const std::string& relativeDir,
                    std::string_view needle, std::vector<SearchMatch>& out, int depth) {
    if (depth > 8) {
        return;
    }
    const std::string fullPath = relativeDir.empty() ? root : root + "/" + relativeDir;
    const auto entries = gs::FileSystem::ListDirectory(fullPath);
    if (!entries) {
        return;
    }
    for (const gs::FileSystem::DirEntry& entry : *entries) {
        const std::string relative = JoinRelative(relativeDir, entry.name);
        if (ContainsIgnoreCase(relative, needle)) {
            out.push_back(SearchMatch{relative, entry.name, entry.isDirectory});
        }
        if (entry.isDirectory) {
            CollectMatches(root, relative, needle, out, depth + 1);
        }
    }
}

} // namespace

void ProjectPanel::Refresh() {
    m_Cache.clear();
}

void ProjectPanel::EnsureLoaded(const std::string& relativeDir, const std::string& root) {
    auto it = m_Cache.find(relativeDir);
    if (it != m_Cache.end() && it->second.loaded) {
        return;
    }

    DirCache& cache = m_Cache[relativeDir];
    cache.loaded = true;
    const std::string fullPath = relativeDir.empty() ? root : root + "/" + relativeDir;
    if (const auto entries = gs::FileSystem::ListDirectory(fullPath)) {
        cache.entries = *entries;
        // 目录在前、文件在后；各自按名称排序（ListDirectory 已按名排序，这里只分组，
        // 用 stable_sort 保留原有名称序）。
        std::stable_sort(cache.entries.begin(), cache.entries.end(),
                         [](const gs::FileSystem::DirEntry& a,
                            const gs::FileSystem::DirEntry& b) {
                             if (a.isDirectory != b.isDirectory) {
                                 return a.isDirectory;
                             }
                             return a.name < b.name;
                         });
    } else {
        cache.failed = true;
        // 只在第一次加载失败时告警（缓存住，不会每帧刷屏）
        GS_LOG_WARN("项目面板: 无法读取目录 '{}'", fullPath);
    }
}

void ProjectPanel::DrawEntries(EditorContext& ctx, const std::string& relativeDir,
                               const std::string& root) {
    EnsureLoaded(relativeDir, root);
    auto it = m_Cache.find(relativeDir);
    if (it == m_Cache.end()) {
        return;
    }
    if (it->second.failed) {
        ImGui::TextDisabled("（无法读取该目录）");
        return;
    }

    // 拷贝一份再遍历：递归展开子目录会向 m_Cache 插入新条目，
    // unordered_map 扩容会让指向 entries 的引用失效。
    const std::vector<gs::FileSystem::DirEntry> entries = it->second.entries;

    for (const gs::FileSystem::DirEntry& entry : entries) {
        const std::string relative = JoinRelative(relativeDir, entry.name);
        // 不同目录下可能同名：用完整相对路径做 ID 作用域
        ImGui::PushID(relative.c_str());

        if (entry.isDirectory) {
            ImGuiTreeNodeFlags flags =
                ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
            if (m_SelectedRelative == relative) {
                flags |= ImGuiTreeNodeFlags_Selected;
            }
            const bool open = ImGui::TreeNodeEx(entry.name.c_str(), flags);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
                m_SelectedRelative = relative;
            }
            if (open) {
                DrawEntries(ctx, relative, root);
                ImGui::TreePop();
            }
        } else {
            const bool selected = (m_SelectedRelative == relative);
            if (ImGui::Selectable(entry.name.c_str(), selected,
                                  ImGuiSelectableFlags_AllowDoubleClick)) {
                m_SelectedRelative = relative;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
                    EndsWithSceneNoCase(entry.name)) {
                    // 双击 .scene：打开场景（失败时 SceneFileService 保持原场景不变）；
                    // 走 EditorActions 以便同时清选中/撤销栈并更新存档点。
                    OpenScene(ctx, relative);
                }
            }
            // 右键菜单（M4.3）：把该资源引用到当前选中实体的 SpriteRenderer。
            if (ImGui::BeginPopupContextItem("##project_context")) {
                if (ImGui::MenuItem("引用到选中实体", nullptr, false, ctx.IsEditable())) {
                    m_SelectedRelative = relative;
                    m_PendingAssign = relative;
                }
                ImGui::EndPopup();
            }
        }

        ImGui::PopID();
    }
}

void ProjectPanel::DrawSearchResults(EditorContext& ctx, const std::string& root) {
    std::vector<SearchMatch> matches;
    CollectMatches(root, "", m_SearchBuffer, matches, 0);
    std::stable_sort(matches.begin(), matches.end(),
                     [](const SearchMatch& a, const SearchMatch& b) {
                         if (a.isDirectory != b.isDirectory) {
                             return a.isDirectory;
                         }
                         return a.relative < b.relative;
                     });
    if (matches.empty()) {
        ImGui::TextDisabled("（没有匹配的资源）");
        return;
    }
    for (const SearchMatch& match : matches) {
        ImGui::PushID(match.relative.c_str());
        if (match.isDirectory) {
            ImGui::TextDisabled("%s/", match.relative.c_str());
        } else {
            const bool selected = (m_SelectedRelative == match.relative);
            if (ImGui::Selectable(match.relative.c_str(), selected,
                                  ImGuiSelectableFlags_AllowDoubleClick)) {
                m_SelectedRelative = match.relative;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
                    EndsWithSceneNoCase(match.name)) {
                    OpenScene(ctx, match.relative);
                }
            }
            if (ImGui::BeginPopupContextItem("##project_search_context")) {
                if (ImGui::MenuItem("引用到选中实体", nullptr, false, ctx.IsEditable())) {
                    m_SelectedRelative = match.relative;
                    m_PendingAssign = match.relative;
                }
                ImGui::EndPopup();
            }
        }
        ImGui::PopID();
    }
}

void ProjectPanel::Draw(EditorContext& ctx) {
    if (!ctx.showProject) {
        return; // 面板隐藏（视图菜单/右上角关闭）：不提交窗口，停靠页随之隐藏
    }
    if (!ImGui::Begin(kProjectWindow, &ctx.showProject, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }

    // 外部文件变动（另存为新场景等）→ 清缓存重新列目录，让新文件立刻可见。
    if (m_SeenRefreshSerial != ctx.projectRefreshSerial) {
        m_SeenRefreshSerial = ctx.projectRefreshSerial;
        Refresh();
    }

    const auto rootOpt = gs::AssetPaths::AssetsRoot();
    if (!rootOpt) {
        ImGui::TextWrapped("未找到资源根目录 assets/。请在工程根目录下启动编辑器，或设置环境变量 GS_ASSETS。");
        ImGui::End();
        return;
    }
    m_Root = *rootOpt;

    if (ImGui::SmallButton("刷新")) {
        Refresh();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x));
    ImGui::InputTextWithHint("##project_search", "搜索资源名…", m_SearchBuffer,
                             sizeof(m_SearchBuffer));
    ImGui::Text("当前: %s",
                m_SelectedRelative.empty() ? "(未选择)" : m_SelectedRelative.c_str());
    ImGui::Separator();

    ImGui::BeginChild("##project_tree", ImVec2(0.0f, 0.0f), true);
    if (m_SearchBuffer[0] != '\0') {
        DrawSearchResults(ctx, m_Root);
    } else {
        DrawEntries(ctx, "", m_Root);
    }
    ImGui::EndChild();

    // 把当前选中项发布到上下文：Inspector 的 SpriteRenderer「使用所选」按钮读它。
    ctx.projectSelection = m_SelectedRelative;

    // 右键「引用到选中实体」延后到遍历外执行（可能改写组件并登记撤销命令）。
    if (!m_PendingAssign.empty()) {
        const std::string asset = m_PendingAssign;
        m_PendingAssign.clear();
        AssignAssetToSelected(ctx, asset);
    }

    ImGui::End();
}

} // namespace gs::editor
