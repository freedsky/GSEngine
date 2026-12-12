#pragma once

// 焦点栈 + 输入路由。UI 树的"谁在听键盘"由它决定。
//
// ============================================================================
// 为什么是栈，而不是一个 currentPanel 指针
// ============================================================================
//
// 菜单上开商店、商店里再开确认框——每一层都该"暂停"下面那层，但**不销毁**它。
// 栈天然表达这个：压一层焦点就转移，弹一层就还原到进入前那一个。
// 用单个指针的话，关掉确认框之后要自己记住"刚才焦点在商店的第 3 项"，
// 而那个记忆逻辑写两遍就会有一遍是错的。
//
// ============================================================================
// 所有权：全是借用，宿主必须先 Pop 再销毁
// ============================================================================
//
// 栈里的 `root` 和 `previousFocus` 都是裸指针。UIManager 不持有 UI 树，
// 也不延长任何节点的生命周期。**销毁一棵被压入的树之前必须先 Pop /
// PopAll**，否则 Pop 时会对已释放的指针调 SetFocused —— 就是 M6.4 那个
// use-after-free 的同款。
//
// ============================================================================
// 只路由，不翻译
// ============================================================================
//
// 它不认识 InputAction，也不做"按住多久算连发"。宿主每帧把意图翻译成
// Navigate(-1) / Confirm()，这样 UI 层可以脱离窗口单测，
// 连发/长按这类手感问题也留在输入层解决，不散落到 UI 里。

#include <cstddef>
#include <vector>

#include "framework/ui/UIElement.h"

namespace eva {

class UIManager {
public:
    UIManager() = default;

    // ---- 栈 ----
    //
    // 压入一棵 UI 子树，焦点自动落到它里面第一个"可聚焦且可见"的节点。
    //
    // 注意：压入一个不可见的 root 会把焦点清空（找不到可聚焦节点），
    // 于是 IsCapturing() 为 true 但键盘没处可去。宿主应当在**显示之后**再压栈。
    void Push(UIElement& root);

    // 弹出栈顶。焦点还原到压入前的那个节点。
    void Pop();

    // 清空整栈（换场景、读档）。不调用任何节点的输入钩子。
    void PopAll() noexcept;

    [[nodiscard]] UIElement* TopRoot() const noexcept;
    [[nodiscard]] std::size_t Depth() const noexcept { return m_Stack.size(); }

    // 宿主的"世界输入是否该被屏蔽"：有 UI 在场就该屏蔽。
    //
    // 这是一次**查询**，不是全局开关。控制台用的是 SetEnabled 那种全局布尔，
    // 两边都调就会互相覆盖（关掉控制台顺手把 UI 的屏蔽也解除了）。
    [[nodiscard]] bool IsCapturing() const noexcept { return !m_Stack.empty(); }

    // ---- 焦点 ----
    [[nodiscard]] UIElement* Focused() const noexcept { return m_Focus; }

    // 手动改焦点。传不可聚焦的元素等价于清空焦点。
    void Focus(UIElement* element) noexcept;

    // 让焦点重新合法：UI 显隐变化后调用（隐藏了一个面板、禁用了某个选项）。
    // 焦点不可见/不可聚焦时，重新在栈顶子树里找第一个可聚焦节点。
    void Refresh() noexcept;

    // ---- 输入路由 ----
    //
    // 都返回"是否被消费"。没被消费时宿主可以拿它做别的事
    // （例如 Confirm 没人要 → 世界里的"对话/调查"键）。
    bool Navigate(int delta);
    bool Confirm();
    bool Cancel();

private:
    struct Entry {
        UIElement* root = nullptr;
        UIElement* previousFocus = nullptr;
    };

    std::vector<Entry> m_Stack;
    UIElement* m_Focus = nullptr;
};

} // namespace eva
