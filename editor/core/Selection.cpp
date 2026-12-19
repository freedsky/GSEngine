#include "editor/core/Selection.h"

#include <algorithm>

#include "framework/Scene.h"

namespace gs::editor {

void Selection::Select(EntityId id) noexcept {
    if (id.IsNull()) {
        Clear();
        return;
    }
    m_Primary = id;
    m_Selected.clear();
    m_Selected.push_back(id);
}

void Selection::Clear() noexcept {
    m_Primary = EntityId{};
    m_Selected.clear();
}

bool Selection::IsSelected(EntityId id) const noexcept {
    return std::find(m_Selected.begin(), m_Selected.end(), id) != m_Selected.end();
}

void Selection::Prune(const Scene& scene) {
    if (m_Selected.empty()) {
        m_Primary = EntityId{};
        return;
    }
    std::erase_if(m_Selected, [&scene](EntityId id) { return scene.Find(id) == nullptr; });
    if (!m_Primary.IsNull() && scene.Find(m_Primary) == nullptr) {
        m_Primary = EntityId{};
    }
    if (m_Selected.empty()) {
        m_Primary = EntityId{};
    } else if (m_Primary.IsNull()) {
        // 主选中失效但还有别的选中项（多选预留）：退到第一个。
        m_Primary = m_Selected.front();
    }
}

} // namespace gs::editor
