#include "framework/ui/UIElement.h"

namespace eva {

Rect UIElement::WorldBounds() const noexcept {
    const glm::vec2 world = WorldPosition();
    return Rect{world.x, world.y, m_Size.x, m_Size.y};
}

glm::vec2 UIElement::WorldPosition() const noexcept {
    // 循环而不是递归：树再深也不吃栈，而且这里没有"回溯"的需求。
    glm::vec2 world{0.0f, 0.0f};
    for (const UIElement* node = this; node != nullptr; node = node->m_Parent) {
        world += node->m_Position;
    }
    return world;
}

bool UIElement::IsVisible() const noexcept {
    for (const UIElement* node = this; node != nullptr; node = node->m_Parent) {
        if (!node->m_Visible) {
            return false;
        }
    }
    return true;
}

UIElement* UIElement::AddChild(std::unique_ptr<UIElement> child) {
    if (child == nullptr) {
        return nullptr;
    }
    child->m_Parent = this;
    m_Children.push_back(std::move(child));
    return m_Children.back().get();
}

void UIElement::ClearChildren() noexcept {
    // 先断父指针再清空：万一某个子类析构时回头问"我的父节点还在吗"，
    // 拿到的是 nullptr 而不是一个即将消失的 this。
    for (const std::unique_ptr<UIElement>& child : m_Children) {
        child->m_Parent = nullptr;
    }
    m_Children.clear();
}

void UIElement::Update(float dt) {
    // 不可见就不更新。这条同时让"藏起来的菜单"不再吃逻辑——
    // 但反过来也意味着**不能靠 OnUpdate 把自己变可见**，
    // 可见性只能由外部（UIManager / 所属界面）开关。
    if (!IsVisible()) {
        return;
    }

    OnUpdate(dt);
    for (const std::unique_ptr<UIElement>& child : m_Children) {
        child->Update(dt);
    }
}

void UIElement::Draw(UIDrawContext& ctx) {
    if (!IsVisible()) {
        return;
    }

    // 先自己（面板底），再子节点（面板上的字与控件）。
    OnDraw(ctx);
    for (const std::unique_ptr<UIElement>& child : m_Children) {
        child->Draw(ctx);
    }
}

UIElement* UIElement::HitTest(const glm::vec2& screenPos) {
    if (!IsVisible()) {
        return nullptr;
    }

    // 先看自己这一层：点不在自己的矩形里，整棵子树都不用试了。
    // 这同时实现了"子节点超出父区域时不响应"的裁剪语义。
    const Rect bounds = WorldBounds();
    if (!bounds.Contains(screenPos.x, screenPos.y)) {
        return nullptr;
    }

    // 后加的子节点画在上层，所以反向遍历才能返回"最上面那个"。
    for (auto it = m_Children.rbegin(); it != m_Children.rend(); ++it) {
        if (UIElement* hit = (*it)->HitTest(screenPos)) {
            return hit;
        }
    }

    return IsHitTestable() ? this : nullptr;
}

bool UIElement::Navigate(int delta) {
    if (OnNavigate(delta)) {
        return true;
    }
    // 自己不要这次输入，交给父节点——"焦点在列表项上、取消键归面板管"就是这条路径。
    return m_Parent != nullptr && m_Parent->Navigate(delta);
}

bool UIElement::Confirm() {
    if (OnConfirm()) {
        return true;
    }
    return m_Parent != nullptr && m_Parent->Confirm();
}

bool UIElement::Cancel() {
    if (OnCancel()) {
        return true;
    }
    return m_Parent != nullptr && m_Parent->Cancel();
}

} // namespace eva
