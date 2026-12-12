#include "framework/ui/UIManager.h"

namespace eva {
namespace {

// 深度优先找第一个"可见且可聚焦"的节点。
//
// 父在前、子在后：面板通常不可聚焦，于是自然落到它内部第一个控件上。
// 不可见的子树整棵跳过——隐藏区域里的按钮不该抢焦点。
UIElement* FindFirstFocusable(UIElement& node) {
    if (!node.IsVisible()) {
        return nullptr;
    }
    if (node.IsFocusable()) {
        return &node;
    }
    for (const auto& child : node.Children()) {
        if (UIElement* found = FindFirstFocusable(*child)) {
            return found;
        }
    }
    return nullptr;
}

} // namespace

void UIManager::Push(UIElement& root) {
    m_Stack.push_back(Entry{&root, m_Focus});
    Focus(FindFirstFocusable(root));
}

void UIManager::Pop() {
    if (m_Stack.empty()) {
        return;
    }

    const Entry entry = m_Stack.back();
    m_Stack.pop_back();

    // 先无条件放开当前焦点：它可能在即将消失的这棵树里。
    // 直接 `Focus(entry.previousFocus)` 也行（内部会清旧焦点），
    // 但那样 m_Focus 在被覆盖前仍是旧指针，中间态更容易被误读。
    if (m_Focus != nullptr) {
        m_Focus->SetFocused(false);
        m_Focus = nullptr;
    }

    Focus(entry.previousFocus);
}

void UIManager::PopAll() noexcept {
    if (m_Focus != nullptr) {
        m_Focus->SetFocused(false);
        m_Focus = nullptr;
    }
    m_Stack.clear();
}

UIElement* UIManager::TopRoot() const noexcept {
    return m_Stack.empty() ? nullptr : m_Stack.back().root;
}

void UIManager::Focus(UIElement* element) noexcept {
    // 不可聚焦的元素当不了焦点：与其信任调用方，不如在这里当它没被传。
    // 这与 UIElement::SetFocused 的 `focused && m_Focusable` 是同一条原则，
    // 只是多给一步：连"记着它"都不做，免得后续 Navigate 调到一个装饰件上。
    if (element != nullptr && !element->IsFocusable()) {
        element = nullptr;
    }

    if (m_Focus == element) {
        return;
    }

    if (m_Focus != nullptr) {
        m_Focus->SetFocused(false);
    }
    m_Focus = element;
    if (m_Focus != nullptr) {
        m_Focus->SetFocused(true);
    }
}

void UIManager::Refresh() noexcept {
    if (m_Stack.empty()) {
        Focus(nullptr);
        return;
    }

    if (m_Focus != nullptr && m_Focus->IsVisible() && m_Focus->IsFocusable()) {
        return;
    }

    Focus(FindFirstFocusable(*m_Stack.back().root));
}

bool UIManager::Navigate(int delta) {
    if (delta == 0 || m_Focus == nullptr) {
        return false;
    }
    return m_Focus->Navigate(delta);
}

bool UIManager::Confirm() {
    if (m_Focus == nullptr) {
        return false;
    }
    return m_Focus->Confirm();
}

bool UIManager::Cancel() {
    if (m_Focus == nullptr) {
        return false;
    }
    return m_Focus->Cancel();
}

} // namespace eva
