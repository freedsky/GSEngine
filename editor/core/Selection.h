#pragma once

#include <vector>

#include "framework/Entity.h"

namespace gs {
class Scene;
}

namespace gs::editor {

// 选中集（M2：单选；M3 补全 All()/Prune(const Scene&) 接口，结构仍为单选，为 M4 多选预留）。
//
// 只存 EntityId（世代句柄），绝不存 Entity*/Transform*：打开/重载场景会让实体整批
// 重建，裸指针立刻悬空；而世代句柄在槽位被复用时自然失配，最多是"选不中"而不是崩溃。
class Selection {
public:
    // 替换当前选中（传空句柄等价于 Clear）。
    void Select(EntityId id) noexcept;
    // 清空。打开/新建/停止播放后调用方应清一次；Prune 也会兜底清理失效项。
    void Clear() noexcept;

    [[nodiscard]] bool IsSelected(EntityId id) const noexcept;
    [[nodiscard]] EntityId Primary() const noexcept { return m_Primary; }
    [[nodiscard]] bool HasSelection() const noexcept { return !m_Primary.IsNull(); }

    // 全部选中项（首版恒为 0 或 1 项；M4 Ctrl 点选时扩展）。
    [[nodiscard]] const std::vector<EntityId>& All() const noexcept { return m_Selected; }

    // 每帧校验：选中的实体已不在场景里（销毁 / 场景重载 / 世代失配）→ 剔除。
    void Prune(const Scene& scene);

private:
    EntityId m_Primary{};
    std::vector<EntityId> m_Selected;
};

} // namespace gs::editor
