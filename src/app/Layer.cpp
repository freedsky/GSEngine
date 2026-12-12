#include "app/Layer.h"

#include "core/Log.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace eva {

LayerStack::~LayerStack() {
    Clear();
}

void LayerStack::PushLayer(std::unique_ptr<Layer> layer) {
    if (!layer) {
        EVA_LOG_WARN("LayerStack::PushLayer 收到空指针，已忽略");
        return;
    }

    // 插到所有 overlay 之前，保持"普通层在前、overlay 在后"的不变式。
    const auto pos = m_Layers.begin() + static_cast<std::ptrdiff_t>(m_OverlayInsertIndex);
    m_Layers.insert(pos, std::move(layer));
    ++m_OverlayInsertIndex;
}

void LayerStack::PushOverlay(std::unique_ptr<Layer> overlay) {
    if (!overlay) {
        EVA_LOG_WARN("LayerStack::PushOverlay 收到空指针，已忽略");
        return;
    }
    m_Layers.push_back(std::move(overlay));
}

void LayerStack::PopLayer(Layer* layer) {
    const auto begin = m_Layers.begin();
    const auto end = begin + static_cast<std::ptrdiff_t>(m_OverlayInsertIndex);

    const auto it = std::find_if(begin, end, [layer](const std::unique_ptr<Layer>& item) {
        return item.get() == layer;
    });

    if (it == end) {
        EVA_LOG_WARN("LayerStack::PopLayer: 未找到目标层（可能传错指针或已移除）");
        return;
    }

    if (*it) {
        (*it)->OnDetach();
    }
    m_Layers.erase(it);
    --m_OverlayInsertIndex;
}

void LayerStack::PopOverlay(Layer* overlay) {
    const auto begin = m_Layers.begin() + static_cast<std::ptrdiff_t>(m_OverlayInsertIndex);
    const auto end = m_Layers.end();

    const auto it = std::find_if(begin, end, [overlay](const std::unique_ptr<Layer>& item) {
        return item.get() == overlay;
    });

    if (it == end) {
        EVA_LOG_WARN("LayerStack::PopOverlay: 未找到目标层（可能传错指针或已移除）");
        return;
    }

    if (*it) {
        (*it)->OnDetach();
    }
    m_Layers.erase(it);
}

void LayerStack::Clear() {
    // 逆序 Detach：overlay 先退出，和入栈顺序相反，符合资源释放的一般直觉。
    for (auto it = m_Layers.rbegin(); it != m_Layers.rend(); ++it) {
        if (*it) {
            (*it)->OnDetach();
        }
    }
    m_Layers.clear();
    m_OverlayInsertIndex = 0;
}

} // namespace eva
