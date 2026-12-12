#pragma once

#include <cstddef>
#include <memory>
#include <vector>

namespace eva {

struct EngineContext;
class Event;

// Layer 是引擎与游戏之间的唯一扩展点。
// 加功能 = 往 LayerStack 里 push 一个 Layer，不需要修改引擎已有文件。
//
// 生命周期：
//   OnAttach → (OnFixedUpdate / OnUpdate / OnRender / OnEvent)* → OnDetach
//
// 约定：
//   - OnAttach 之后才能使用 m_Ctx；
//   - OnDetach 之后不得再访问 m_Ctx（包括异步回调）；
//   - 不要在回调里 PushLayer，需要切换时延迟到帧末处理。
class Layer {
public:
    Layer() = default;
    virtual ~Layer() = default;

    Layer(const Layer&) = delete;
    Layer& operator=(const Layer&) = delete;

    // 拿到服务集合。默认实现只保存指针，派生类可以覆盖并在首尾做初始化/清理。
    // 覆盖时必须先调用 Layer::OnAttach(ctx)，否则 m_Ctx 为空。
    virtual void OnAttach(EngineContext& ctx) { m_Ctx = &ctx; }
    virtual void OnDetach() { m_Ctx = nullptr; }

    // 固定步长逻辑：每帧执行 0~5 次，dt 恒为 1/60。
    // 移动、战斗结算、物理等"结果必须可复现"的逻辑放这里。
    virtual void OnFixedUpdate(float fixedDt) { (void)fixedDt; }

    // 可变步长：每帧一次，dt 是真实帧间隔（已钳制到 0.25s）。
    // 动画、UI、相机平滑等"只影响观感"的逻辑放这里。
    virtual void OnUpdate(float dt) { (void)dt; }

    // 提交绘制。M0 通过 m_Ctx->device 清屏；M2 起通过 m_Ctx->renderer 画精灵。
    virtual void OnRender() {}

    // 事件分发。返回 true 表示"本层已处理"，分发循环会停止，不再传给更下层。
    // 通常配合 EventDispatcher 使用，并把 handler 的返回值写入 Handled。
    virtual bool OnEvent(Event& event) {
        (void)event;
        return false;
    }

    // 仅用于日志与调试面板。
    [[nodiscard]] virtual const char* GetName() const noexcept { return "Layer"; }

protected:
    // 由 OnAttach 赋值。派生类通过它访问 window/input/device/frameTime。
    EngineContext* m_Ctx = nullptr;
};

// Layer 栈：普通层在前，overlay 在后。
//
//   [ FieldLayer ][ UILayer ][ DebugConsole(overlay) ]
//                              ↑ m_OverlayInsertIndex
//
// 更新/渲染按正序遍历（overlay 最后画，天然盖在上面）；
// 事件按逆序遍历（overlay 最先拿到，可以拦截）。
//
// 不直接持有 EngineContext：OnAttach 由 Application 在 push 之前调用，
// 因为栈本身不需要知道服务，也不该负责生命周期。
class LayerStack {
public:
    LayerStack() = default;
    ~LayerStack();

    LayerStack(const LayerStack&) = delete;
    LayerStack& operator=(const LayerStack&) = delete;

    // 插入到所有 overlay 之前。
    void PushLayer(std::unique_ptr<Layer> layer);
    // 追加到末尾，永远在普通层之上。
    void PushOverlay(std::unique_ptr<Layer> overlay);

    // 按指针移除；会先调用 OnDetach。找不到时记警告，不崩。
    void PopLayer(Layer* layer);
    void PopOverlay(Layer* overlay);

    // 逆序 Detach 全部并清空（析构时自动调用）。
    void Clear();

    [[nodiscard]] std::size_t Size() const noexcept { return m_Layers.size(); }
    [[nodiscard]] bool Empty() const noexcept { return m_Layers.empty(); }

    // 正序：更新与渲染
    [[nodiscard]] auto begin() noexcept { return m_Layers.begin(); }
    [[nodiscard]] auto end() noexcept { return m_Layers.end(); }
    [[nodiscard]] auto begin() const noexcept { return m_Layers.begin(); }
    [[nodiscard]] auto end() const noexcept { return m_Layers.end(); }

    // 逆序：事件分发
    [[nodiscard]] auto rbegin() noexcept { return m_Layers.rbegin(); }
    [[nodiscard]] auto rend() noexcept { return m_Layers.rend(); }
    [[nodiscard]] auto rbegin() const noexcept { return m_Layers.rbegin(); }
    [[nodiscard]] auto rend() const noexcept { return m_Layers.rend(); }

private:
    std::vector<std::unique_ptr<Layer>> m_Layers;
    std::size_t m_OverlayInsertIndex = 0;
};

} // namespace eva
