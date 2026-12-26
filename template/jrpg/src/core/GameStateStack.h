#pragma once

// 游戏状态栈：title / field / battle / menu / dialogue。
//
// 与引擎 SceneManager 的栈语义对齐（push=挂起上层，pop=恢复下层），但独立于场景对象：
//   存档只关心「玩家当时处于哪些状态（比如 field 上叠着 battle）」，不关心场景实体；
//   F1/F2 系统可据此决定谁响应 tick/输入，表现层再各自切自己的场景/镜头。
//
// 规则：
//   - 栈空时不能 Pop/Replace；
//   - Push 新状态时：先通知旧栈顶「挂起」，再通知新栈顶「进入」；
//   - Pop 栈顶时：通知被弹出者「退出」，若下面还有状态再通知新栈顶「恢复」；
//   - Replace 只替换栈顶（不触发挂起/恢复）；
//   - 监听器只观察，不参与决定栈结构（回调里不要改栈，避免递归重入）。

#include <cstddef>
#include <optional>
#include <vector>

namespace jrpg {

enum class GameStateKind {
    Title = 0,
    Field,
    Battle,
    Menu,
    Dialogue,
};

[[nodiscard]] const char* GameStateKindName(GameStateKind kind) noexcept;

// 状态切换观察者（表现层/系统可挂监听；不需要时可不设置）。
class IGameStateListener {
public:
    virtual ~IGameStateListener() = default;
    virtual void OnStateEntered(GameStateKind /*kind*/) {}
    virtual void OnStateSuspended(GameStateKind /*kind*/) {}
    virtual void OnStateResumed(GameStateKind /*kind*/) {}
    virtual void OnStateExited(GameStateKind /*kind*/) {}
};

class GameStateStack {
public:
    explicit GameStateStack(IGameStateListener* listener = nullptr) noexcept;
    ~GameStateStack() = default;
    GameStateStack(const GameStateStack&) = delete;
    GameStateStack& operator=(const GameStateStack&) = delete;

    void SetListener(IGameStateListener* listener) noexcept { m_Listener = listener; }

    // 压入新状态；原栈顶被挂起（若有）。
    void Push(GameStateKind kind);

    // 弹出栈顶；空栈返回 false。
    bool Pop();

    // 替换栈顶（空栈返回 false，需先 Push）。
    bool Replace(GameStateKind kind);

    // 弹出直到 kind 位于栈顶（若 kind 在栈中）；找不到则不动并返回 false。
    bool PopTo(GameStateKind kind);

    // 清空整个栈：从栈顶到栈底依次通知退出，不触发恢复。
    void Clear();

    [[nodiscard]] std::optional<GameStateKind> Top() const noexcept;
    [[nodiscard]] bool Empty() const noexcept { return m_Stack.empty(); }
    [[nodiscard]] std::size_t Depth() const noexcept { return m_Stack.size(); }
    [[nodiscard]] bool Contains(GameStateKind kind) const noexcept;

    // 栈底 → 栈顶快照。
    [[nodiscard]] std::vector<GameStateKind> Snapshot() const { return m_Stack; }

private:
    void NotifyEntered(GameStateKind kind);
    void NotifySuspended(GameStateKind kind);
    void NotifyResumed(GameStateKind kind);
    void NotifyExited(GameStateKind kind);

    std::vector<GameStateKind> m_Stack;
    IGameStateListener* m_Listener = nullptr;
};

} // namespace jrpg
