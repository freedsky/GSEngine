#pragma once

#include <string>
#include <vector>

#include "core/Types.h"
#include "framework/Entity.h" // EntityId

namespace gs {

class Scene;
class ResourceManager;
class AssetManifest;

// 单条资源绑定问题（含 实体/组件/字段/路径/原因）。
struct BindingIssue {
    EntityId entity{};
    std::string entityName;
    std::string component; // "SpriteRenderer" / "MeshRenderer" / "UIImage" / "UIText"
    std::string field;     // "texture" / "model" / "font"
    std::string path;      // 解析后的相对路径
    std::string reason;    // 失败原因 / 处理方式
};

// 一次场景资源绑定的报告。
struct LoadReport {
    std::vector<BindingIssue> issues;

    [[nodiscard]] bool Ok() const noexcept { return issues.empty(); }
    [[nodiscard]] usize IssueCount() const noexcept { return issues.size(); }
    [[nodiscard]] std::string ToString() const;

    void Append(const LoadReport& other) {
        issues.insert(issues.end(), other.issues.begin(), other.issues.end());
    }
};

// 绑定单个实体的全部资源组件（texture/model/font）。供"整场景绑定"与"分帧逐实体绑定"共用。
LoadReport BindEntityResources(Entity& entity, ResourceManager& resources,
                               const AssetManifest* manifest = nullptr);

// 场景加载后的"统一回填"：遍历实体回填运行时指针；缺失/失败绑占位并记报告。
LoadReport BindSceneResources(Scene& scene, ResourceManager& resources,
                              const AssetManifest* manifest = nullptr);

// 保存前调用：把场景内组件引用的路径登记进 manifest，并把生成的 guid 回填到组件
// 的 AssetRef.id（让存档开始携带稳定标识；不改变运行时路径字段）。
void PopulateAssetRefs(Scene& scene, AssetManifest& manifest);

} // namespace gs
