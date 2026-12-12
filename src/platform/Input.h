#pragma once

#include <memory>
#include <string_view>

#include <glm/glm.hpp>

#include "core/Event.h"

namespace eva {

// 输入接口。上层只依赖它，不认识 SDL。
//
// 提供三类查询，语义严格分开：
//   1. 键位（Key）    —— 物理键，"按了印着 A 的键"，与键盘布局/输入法无关；
//   2. 按钮（MouseButton）—— 鼠标键，独立枚举，不和 Key 混用；
//   3. 文本（Text）   —— 输入法产出的最终字符，中文一次可能是多个字。
// 移动/射击读 Key，输入名字读 Text。两者混用是最常见的"输入法开着就走不动路"。
//
// 坐标约定：鼠标坐标是**窗口逻辑像素**，原点左上、y 向下，与引擎全局约定一致。
// 但开了虚拟分辨率（M2.5）时它是 1280×720 的窗口坐标，喂给 Camera2D 之前
// 需要先减 letterbox 偏移、除以缩放倍数——那是 Presenter 逆变换的职责。
class IInput {
public:
    virtual ~IInput() = default;

    // 每帧开头调用，清空"本帧按下/抬起"的边沿标记、移动增量、滚轮累积与文本缓冲。
    // 必须在 PollEvents 与事件分发之前调用，否则边沿会被立刻清掉。
    virtual void NewFrame() = 0;

    // 观察一个事件，更新内部状态。
    // 参数是 const Event&：输入只是旁观者，不消费事件、不修改 Handled。
    // 这与 Layer::OnEvent(Event&) 不同——后者有权把事件标记为已处理。
    virtual void OnEvent(const Event& event) = 0;

    // ---- 焦点屏蔽 ----
    // 控制台/菜单/暂停菜单抢到键盘时调用 SetEnabled(false)：
    // 之后 OnEvent 不再更新状态，所有查询返回"没按"，本帧文本缓冲为空。
    //
    // 为什么在输入层做，而不是让游戏层各自判断"控制台开没开"：
    //   - 事件路径可以靠 overlay 拦截（Layer::OnEvent 返回 true），
    //     但**轮询路径**（IsKeyDown）拦不住——SandboxLayer 就是每帧查 W，
    //     控制台开着照样会走。逐个调用点加判断必然漏。
    //   - 关掉再打开时状态是干净的：屏蔽那一刻就把按下表清零，
    //     不会出现"打开控制台时正按着 W，关掉后 W 永远算按下"。
    //
    // 默认空实现：不关心这个概念的实现（测试替身）不用改。
    virtual void SetEnabled(bool enabled) { (void)enabled; }

    // ---- 键盘 ----
    // IsKeyDown      ：当前是否按住（电平）
    // WasKeyPressed  ：本帧是否刚按下（上升沿，只 true 一帧）
    // WasKeyReleased ：本帧是否刚抬起（下降沿，只 true 一帧）

    [[nodiscard]] virtual bool IsKeyDown(Key key) const = 0;
    [[nodiscard]] virtual bool WasKeyPressed(Key key) const = 0;
    [[nodiscard]] virtual bool WasKeyReleased(Key key) const = 0;

    // 任意键是否按住。用途：标题画面"按任意键继续"。
    // 不包含鼠标键——名字里写的是 Key。
    [[nodiscard]] virtual bool AnyKeyDown() const = 0;

    // ---- 鼠标 ----
    // 位置是窗口逻辑像素；Delta 是本帧的移动增量（NewFrame 时归零）。

    [[nodiscard]] virtual glm::vec2 MousePosition() const = 0;
    [[nodiscard]] virtual glm::vec2 MouseDelta() const = 0;

    [[nodiscard]] virtual bool IsMouseButtonDown(MouseButton button) const = 0;
    [[nodiscard]] virtual bool WasMouseButtonPressed(MouseButton button) const = 0;
    [[nodiscard]] virtual bool WasMouseButtonReleased(MouseButton button) const = 0;

    // 滚轮增量，本帧累积。y > 0 表示向上滚（远离用户），与 SDL 原生方向一致。
    // 一帧内可能收到多个滚轮事件，这里返回它们的和，不是最后一个。
    [[nodiscard]] virtual glm::vec2 ScrollDelta() const = 0;

    // ---- 文本 ----
    // 本帧通过输入法/键盘产生的 UTF-8 文本，多次 TextInput 事件会拼接。
    //
    // 返回的 view 指向 IInput 内部缓冲，**只在下一帧 NewFrame() 之前有效**。
    // 想跨帧保存就自己拷成 std::string——这是刻意的：文本输入频率低（人打字），
    // 但每帧返回一个 std::string 会让所有不关心文本的调用点也付一次分配。
    [[nodiscard]] virtual std::string_view TextThisFrame() const = 0;
};

// 工厂：具体实现由 platform/backend 决定（M0 是 SDLInput）。
[[nodiscard]] std::unique_ptr<IInput> CreateInput();

} // namespace eva
