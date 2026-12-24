#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "core/Types.h"
#include "framework/Entity.h" // EntityId

namespace gs {

class Scene;
class ResourceManager;

// 单条资源绑定问题（缺定位信息就无法排查，故记录 实体/组件/字段/路径/原因）。
struct BindingIssue {
    EntityId entity{};
    std::string entityName;
    std::string component; // "SpriteRenderer" / "MeshRenderer"
    std::string field;     // "texture" / "model"
    std::string path;      // 原始相对路径
    std::string reason;    // 失败原因 / 处理方式
};

// 一次场景资源绑定的报告。
struct LoadReport {
    std::vector<BindingIssue> issues;

    [[nodiscard]] bool Ok() const noexcept { return issues.empty(); }
    [[nodiscard]] usize IssueCount() const noexcept { return issues.size(); }

    // 人类可读摘要（用于日志/控制台）。
    [[nodiscard]] std::string ToString() const;
};

// ---- ResourceBinder（T1-B）-------------------------------------------------
// 场景加载完成后的"统一回填"：遍历场景内组件，把 texturePath/modelPath 解析成
// 运行时指针；缺失/失败则绑定占位并记入报告，杜绝"漏回填导致静默不画"。
//
// 分层：本类属 framework（需要认识 SpriteRenderer/MeshRenderer 等组件），
// 只借用 foundation::ResourceManager / ModelCache，不拥有资源、不改序列化格式。
// 宿主在 `SceneSerializer` 载入或自行构建场景后调用一次即可；可重复调用（已回填的跳过）。
LoadReport BindSceneResources(Scene& scene, ResourceManager& resources);

} // namespace gs
