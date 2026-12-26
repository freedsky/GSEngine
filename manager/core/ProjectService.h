#pragma once

#include <functional>
#include <string>
#include <vector>

#include "manager/core/SettingsStore.h"

namespace gs::manager {

// 一个游戏项目在管理器视角下的全部信息。
struct ProjectInfo {
    std::string name;         // project.json 的 name（缺失时回退目录名）
    std::string dir;          // 项目根绝对路径（'/' 分隔）
    std::string sdkRef;       // project.json 的 sdk 原值
    std::string sdkVersion;   // 解析出的 SDK 版本号
    std::string sdkPath;      // 解析出的快照目录
    std::string sdkError;     // SDK 解析失败原因（sdkOk=false 时有效）
    std::string startupScene; // 相对项目 assets/ 的启动场景
    std::string error;        // project.json 缺失/解析失败原因（valid=false 时有效）
    bool valid = false;       // project.json 存在且可解析
    bool sdkOk = false;
    bool embedded = false;    // sdk 引用为 local://engine-sdk
};

// 管理器视角下的项目创建模板元信息（来自 <引擎>/template/<目录>/template.json）。
struct TemplateInfo {
    std::string id;          // 模板 id（如 game-template / jrpg-template），传给 create_project.ps1 -Template
    std::string name;        // 界面显示名（缺省回退 id）
    std::string description; // 模板说明
    int version = 0;
};

// 项目服务：扫描、校验、通过 tools/create_project.ps1 创建项目（保持模板替换逻辑单一来源）。
class ProjectService {
public:
    // 与 create_project.ps1 同口径的项目名校验。
    [[nodiscard]] static bool ValidateName(const std::string& name, std::string& error);

    // 扫描 <引擎>/template/<目录>/template.json，返回可用模板（game-template 排第一，其余按 id 字典序）。
    [[nodiscard]] static std::vector<TemplateInfo> ListTemplates(const ManagerSettings& settings);

    // 加载单个项目；目录不存在/缺 project.json/JSON 损坏都返回 valid=false 的 ProjectInfo（不崩溃）。
    [[nodiscard]] static ProjectInfo Load(const std::string& projectDir,
                                          const ManagerSettings& settings);

    // 合并最近列表（保持顺序）与 projectsDir 下所有含 project.json 的子目录；按 dir 去重。
    [[nodiscard]] static std::vector<ProjectInfo> Scan(const ManagerSettings& settings,
                                                       const std::vector<RecentProject>& recent);

    // 扫描项目（与 Scan 同源），返回 sdk 引用指向指定 gs-sdk 版本的项目目录列表。
    [[nodiscard]] static std::vector<std::string> FindReferencing(
        const ManagerSettings& settings, const std::vector<RecentProject>& recent,
        const std::string& version);

    // 调 tools/create_project.ps1 创建项目；templateId 为空时用 game-template；output 收集脚本输出（逐行也回调 onLine）。
    [[nodiscard]] static bool Create(const ManagerSettings& settings, const std::string& name,
                                     const std::string& location, const std::string& sdkVersion,
                                     bool embed, bool gitInit, const std::string& templateId,
                                     const std::function<void(const std::string&)>& onLine,
                                     std::string* createdDir = nullptr);

    // 删除项目：安全校验后递归删除项目目录（含 embed 的只读 engine-sdk 快照，先清只读再删）。
    // 拒绝空/磁盘根、引擎目录/SDK 仓库/默认项目位置本身及其上级目录；要求目录内存在 project.json
    // （避免误删任意目录）。二次确认由界面负责。
    [[nodiscard]] static bool Delete(const ManagerSettings& settings,
                                     const std::string& projectDir, std::string& error);

    // 当前本地时间 ISO8601（如 2026-12-22T11:30:00+08:00），用于最近记录的 lastOpened。
    [[nodiscard]] static std::string NowIso8601();
};

} // namespace gs::manager
