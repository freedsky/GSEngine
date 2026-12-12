#pragma once

// UI 元素：位置、尺寸、父子、可见性，以及帧驱动的两个入口。
//
// ============================================================================
// 坐标：**局部**，不是屏幕
// ============================================================================
//
// `position` 是"相对父节点左上角的偏移"，只有根节点才等同屏幕坐标。
// 理由不是美观，是**移动代价**：把面板从 (8,160) 挪到 (8,168) 只改一个数，
// 面板里十几个标签、血条、光标全跟着走。用屏幕绝对坐标的话，
// 每次挪面板都要遍历子树逐个加偏移，漏一个就是"面板动了、字没动"。
//
// 代价是每次绘制/命中都要累加父链（WorldPosition）。链深通常 < 5，
// 这点加法的开销远小于"缓存世界坐标、再想办法让它失效"的复杂度。
//
// ============================================================================
// 为什么 Update/Draw 不是虚函数，OnUpdate/OnDraw 才是
// ============================================================================
//
// 模板方法：基类的 Update 固定做三件事——判可见、调自己的 OnUpdate、
// 递归子节点。如果让子类自己 override Update，那么"忘记调基类"就会
// 变成"子树不再更新"，而且症状是**部分界面不动**，极难定位。
// 把递归写在非虚的壳里，子类就没有犯错的机会。
//
// ============================================================================
// 绘制顺序
// ============================================================================
//
// 先自己（背景），再子节点（内容）——这是 UI 的普遍期望：
// 面板的底一定在它的文字下面。有"前景层"需求的组件（模态压暗、选中框）
// 另开 OnDrawForeground 的时候再说，现在不预留空钩子。

#include <cstddef>
#include <memory>
#include <vector>

#include <glm/vec2.hpp>

#include "core/Types.h"

namespace eva {

class IRenderer2D;
class ITexture;
class TextRenderer;

// 一次 UI 绘制需要的全部外部依赖。
//
// `atlas` 是 UI 图集（textures/ui_atlas.png）；`text` 必须已经绑好覆盖 UI 文本
// 字符集的字体（当前是 yahei16——pixel8 只有 ASCII，画中文会是空白）。
// 两者都做成"由调用方注入"而不是 UI 内部自己去加载：
// framework 层不碰资源管理器，UI 才能脱离文件做单测。
struct UIDrawContext {
    IRenderer2D& renderer;
    TextRenderer& text;
    const ITexture* atlas = nullptr;

    // 覆盖层用较高的 layer（排序键的第一位，见 Renderer2D::DrawQuad 的注释）。
    // UI 在游戏内容之上，所以调用方通常给 100+。
    u8 layer = 0;
};

class UIElement {
public:
    UIElement() = default;
    virtual ~UIElement() = default;

    // 持有子节点（unique_ptr 树），拷贝没有语义：两个 UIElement 不能共享子节点。
    UIElement(const UIElement&) = delete;
    UIElement& operator=(const UIElement&) = delete;

    // ---- 布局（局部坐标）----
    void SetPosition(const glm::vec2& position) noexcept { m_Position = position; }
    void SetSize(const glm::vec2& size) noexcept { m_Size = size; }
    [[nodiscard]] const glm::vec2& Position() const noexcept { return m_Position; }
    [[nodiscard]] const glm::vec2& Size() const noexcept { return m_Size; }
    [[nodiscard]] Rect LocalBounds() const noexcept {
        return Rect{m_Position.x, m_Position.y, m_Size.x, m_Size.y};
    }

    // 累加父链得到的屏幕坐标（左上角）。
    [[nodiscard]] glm::vec2 WorldPosition() const noexcept;
    [[nodiscard]] Rect WorldBounds() const noexcept;

    // ---- 树 ----
    //
    // 返回裸指针是为了调用点能直接 `auto* label = panel->AddChild(...)`。
    // 所有权仍在父节点手里，裸指针只在他用得住的时候用。
    UIElement* AddChild(std::unique_ptr<UIElement> child);
    void ClearChildren() noexcept;
    [[nodiscard]] UIElement* Parent() const noexcept { return m_Parent; }
    [[nodiscard]] std::size_t ChildCount() const noexcept { return m_Children.size(); }
    [[nodiscard]] const std::vector<std::unique_ptr<UIElement>>& Children() const noexcept {
        return m_Children;
    }

    // ---- 状态 ----
    void SetVisible(bool visible) noexcept { m_Visible = visible; }

    // **沿父链判断**：父不可见，子也不可见。
    // 只查自己的话，"藏掉一个面板"之后里面的按钮仍然会被命中与更新。
    [[nodiscard]] bool IsVisible() const noexcept;

    void SetFocusable(bool focusable) noexcept {
        m_Focusable = focusable;
        if (!focusable) {
            // 取消"可聚焦"时必须一起清掉焦点，否则焦点会停在一个不该被选中的元素上，
            // 表现为"按上下键什么都不动"或"高亮框留在装饰性面板上"。
            m_Focused = false;
        }
    }
    [[nodiscard]] bool IsFocusable() const noexcept { return m_Focusable; }

    // 由 UIManager 的焦点栈调用。
    // 不可聚焦的元素设不了焦点（`focused && m_Focusable`）：与其信任调用方，
    // 不如让"焦点落在装饰性元素上"这件事在类型层面不成立。
    void SetFocused(bool focused) noexcept { m_Focused = focused && m_Focusable; }
    [[nodiscard]] bool IsFocused() const noexcept { return m_Focused; }

    // ---- 帧驱动 ----
    void Update(float dt);
    void Draw(UIDrawContext& ctx);

    // ---- 输入 ----
    //
    // 与 Update/Draw 同样的模板方法：public 入口负责**沿父链冒泡**，
    // 子类只实现 OnXxx。返回 true = 这次输入被消费，冒泡到此为止。
    //
    // 为什么要冒泡而不是"焦点元素不处理就丢掉"：焦点常落在列表里的某一项上，
    // 而"按下取消"该由列表或它所在的面板决定。让处理权沿父链往上走，
    // 子组件就不必知道"我的外层是谁"。
    //
    // 不在这里读 InputAction：UI 层不认识键盘映射，也就能脱离窗口单测；
    // 宿主负责把"按了上/下/确认"翻译成 Navigate(-1)/Confirm()。
    bool Navigate(int delta);
    bool Confirm();
    bool Cancel();

    // ---- 命中测试 ----
    //
    // 返回**最上层**的命中元素（自身或后代）；屏幕点不落在自己的矩形里时返回
    // nullptr——这一条同时实现了"只命中父区域内的子节点"的裁剪语义。
    // 后加的子节点在上层，所以反向遍历。
    [[nodiscard]] UIElement* HitTest(const glm::vec2& screenPos);

protected:
    virtual void OnUpdate(float /*dt*/) {}
    virtual void OnDraw(UIDrawContext& /*ctx*/) {}

    // 输入钩子。返回 true = 已消费，不再向父节点冒泡。
    // 默认一律不处理：装饰件、面板、标签对键盘没有意见。
    virtual bool OnNavigate(int /*delta*/) { return false; }
    virtual bool OnConfirm() { return false; }
    virtual bool OnCancel() { return false; }

    // 纯布局容器（不接收点击/焦点）可以覆写返回 false。
    [[nodiscard]] virtual bool IsHitTestable() const { return true; }

private:
    glm::vec2 m_Position{0.0f, 0.0f};
    glm::vec2 m_Size{0.0f, 0.0f};

    bool m_Visible = true;
    bool m_Focusable = false;
    bool m_Focused = false;

    UIElement* m_Parent = nullptr;
    std::vector<std::unique_ptr<UIElement>> m_Children;
};

} // namespace eva
