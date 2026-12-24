#pragma once

#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "framework/Entity.h"

namespace gs {
class Scene;
}

namespace gs::gui {

// UI 场景树：按 Transform 父子关系建立、子序与根序都按创建序稳定排序。
// 渲染、布局、输入命中与编辑器 UI 覆盖层共用同一份遍历顺序，避免各写一套导致
// “画出来的层序”和“点到的层序”出现偏差。
struct UiTree {
    // 父 Transform → 直接子实体（按创建序）。根实体的父指针可能为 nullptr 或非实体。
    std::unordered_map<const Transform*, std::vector<Entity*>> children;
    // Transform → 所属实体；交互命中回退到交互父级时用。
    std::unordered_map<const Transform*, Entity*> ownerByTransform;
    // 带 UIRoot 的实体（按创建序）；嵌套 UIRoot 自成一段，不归入外层子树。
    std::vector<Entity*> roots;

    void Rebuild(Scene& scene);
    [[nodiscard]] const std::vector<Entity*>* ChildrenOf(const Entity& entity) const noexcept;
};

// 参与命中测试的实体表面：图形 / 交互组件 / 滚动区（空 UI 节点不拦截点击）。
[[nodiscard]] bool IsUIHitCandidate(const Entity& entity);

// 单个实体是否被 pointerViewport（视口像素）命中：校验布局有效、裁剪区、滚动视口与矩形。
[[nodiscard]] bool HitTestUIEntity(const Entity& entity, const glm::vec2& pointerViewport);

// 同上，但指针已是 UI 空间坐标（UI 单位）；供 World Space 拾取（世界点逆变换到 UI 空间）复用。
[[nodiscard]] bool HitTestUIEntityUISpace(const Entity& entity, const glm::vec2& uiPoint);

// 按绘制顺序的逆序收集全部命中实体（最上层在前）。
void CollectUIHits(const UiTree& tree, const glm::vec2& pointerViewport,
                   std::vector<EntityId>& out);

} // namespace gs::gui
