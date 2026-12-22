#pragma once

#include <string>
#include <vector>

namespace gs::manager {

// 管理器全局设置：唯一允许持有绝对路径配置的地方（方案书 §2.2 / §6.2）。
// 持久化到 exe 同目录 manager.settings.json；读取失败/缺字段一律回退默认值。
struct ManagerSettings {
    std::string engineDir;   // 引擎仓库根（模板、工具脚本、编辑器 exe 的基准）
    std::string sdkRepo;     // SDK 全局仓根（registry.json + <version>/ 目录）
    std::string projectsDir; // 默认项目位置（新建项目默认填这里，可改）
    std::string editorExe;   // GSEngineEditor.exe 路径

    // 默认值：D:/GSEngine、<engineDir>/gs-sdk、D:/games、<engineDir>/x64/Debug/GSEngineEditor.exe
    [[nodiscard]] static ManagerSettings Defaults();

    // 规范化路径分隔符并补齐依赖默认值（engineDir 为空时取默认真值后推导 sdkRepo 等）。
    void Normalize();

    // 文件不存在返回默认值（不告警）；JSON 损坏记 WARN 并返回默认值。
    [[nodiscard]] static ManagerSettings Load(const std::string& path);

    // UTF-8 缩进 JSON 写入。失败记 WARN 并返回 false。
    [[nodiscard]] bool Save(const std::string& path) const;
};

// 最近项目列表（recent_projects.json）：按最近使用倒序保存，绝对路径 + 名称 + 最后打开时间。
struct RecentProject {
    std::string path;
    std::string name;
    std::string lastOpened; // ISO8601 本地时间或空串
};

struct RecentStore {
    [[nodiscard]] static std::vector<RecentProject> Load(const std::string& path);
    [[nodiscard]] static bool Save(const std::string& path,
                                   const std::vector<RecentProject>& recent);
};

} // namespace gs::manager
