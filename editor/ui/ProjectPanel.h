#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "platform/FileSystem.h"

namespace gs::editor {

struct EditorContext;

// 项目面板（M2 只读）：懒加载浏览 assets/ 目录树。
//   - 只在目录节点展开时 ListDirectory（不递归预扫），结果缓存在面板成员里；
//   - 「刷新」清空缓存，其余时刻不做磁盘 I/O；
//   - 路径统一为相对 assets/ 的 `/` 形式（与 ResourceManager / texturePath 的键一致）；
//   - 双击 .scene 经 SceneFileService 打开（失败时当前场景保持不变）。
class ProjectPanel {
public:
    void Draw(EditorContext& ctx);

private:
    struct DirCache {
        bool loaded = false;
        bool failed = false;
        std::vector<gs::FileSystem::DirEntry> entries;
    };

    // 确保 relativeDir（空串 = 资源根）的目录项已加载并缓存。
    void EnsureLoaded(const std::string& relativeDir, const std::string& root);
    void Refresh();
    // 绘制 relativeDir 的下一级条目（目录可继续展开）。
    void DrawEntries(EditorContext& ctx, const std::string& relativeDir, const std::string& root);
    // 搜索模式：递归收集全树中相对路径命中的条目并以扁平列表展示。
    void DrawSearchResults(EditorContext& ctx, const std::string& root);

    std::unordered_map<std::string, DirCache> m_Cache;
    std::string m_SelectedRelative; // 单击选中的相对路径（相对 assets/，/ 分隔）
    std::string m_Root;
    // 已看到的外部刷新计数（另存为成功等文件变动后 EditorContext::projectRefreshSerial +1）。
    unsigned long long m_SeenRefreshSerial = 0;

    // M4.3：搜索过滤框（名字子串）+ 右键「引用到选中实体」延后执行意图。
    char m_SearchBuffer[128] = {};
    std::string m_PendingAssign; // 非空 = 本帧要把该资源路径赋给选中实体的 SpriteRenderer
};

} // namespace gs::editor
