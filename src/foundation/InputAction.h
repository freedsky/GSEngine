#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/Event.h"
#include "core/Types.h"

namespace eva {

class IInput;

// ===========================================================================
// 数据结构
// ===========================================================================

// 一个动作的所有绑定来源。**任意一个**触发，这个动作就算按下。
//
// 为什么是 vector 而不是单个 Key：一个动作通常有多个来源
// （Confirm = 空格 + 回车 + 鼠标左键），让调用点去逐个判断
// 等于把"什么算确认"的知识散到整个代码库。
struct ActionBinding {
    std::vector<Key> keys;
    std::vector<MouseButton> mouseButtons;

    [[nodiscard]] bool Empty() const noexcept {
        return keys.empty() && mouseButtons.empty();
    }
};

// 一个动作在本帧的状态。
// 三个字段是同一份"聚合电平"的三种投影，由 Update 一次性算出。
struct ActionState {
    bool down = false;
    bool pressed = false;
    bool released = false;
};

// ===========================================================================
// InputActionMap：把"物理按键"翻译成"游戏意图"
// ===========================================================================
//
// 为什么不直接在游戏代码里写 input.WasKeyPressed(Key::Space)？
//
//   1. 改键要改代码。玩家想用 Z 而不是空格，你得重新编译；
//   2. 同一件事在键盘和鼠标上各有一个来源，调用点要么写两遍、要么漏一个；
//   3. 菜单和角色对"按住"的需求是**相反**的（见下），各写各的迟早不一致。
//
// 这一层之后，游戏代码只写：
//
//     actions.Update(ctx.input);              // 每帧一次，位置很关键
//     if (actions.WasPressed("Confirm")) …    // 菜单
//     if (actions.IsDown("MoveLeft"))   …     // 角色
//
// ---------------------------------------------------------------------------
// 三种状态对应三种场景（这是我上一轮提的那个问题）
// ---------------------------------------------------------------------------
//
//   IsDown     —— 电平。按住期间**每一帧**都为真。
//                 用于"持续动作"：角色移动、蓄力、加速。
//
//   WasPressed —— 上升沿。只在"从没按到按下"的那一帧为真。
//                 用于"一次性动作"：菜单选一项、确认、跳跃、开火一次。
//                 按住不放不会连发——菜单一格一格走靠的就是它。
//
//   WasReleased—— 下降沿。用于"松手才生效"：拉弓射箭、蓄力释放。
//
// 所以同一个 "Up" 动作，菜单用 WasPressed，角色用 IsDown，**不需要两套绑定表**。
//
// ---------------------------------------------------------------------------
// Update 必须放在 Layer::OnUpdate，不能放 OnFixedUpdate
// ---------------------------------------------------------------------------
// Application 的固定步长循环在 330fps 下大部分帧执行 0 次（60/330 ≈ 0.18 步/帧）。
// 若动作更新放在 OnFixedUpdate 里，那些帧的按键边沿会**整帧丢失**，
// 表现为"偶尔按空格没反应"——而且频率随帧率变化，极难复现。
// OnUpdate 是每帧恰好一次，与 IInput::NewFrame() 同频，这是唯一正确的位置。
//
// 另一个约定：**每个 Layer 持有自己的 map**。若两个 Layer 共享一个 map 并各自
// Update，后一次调用会把边沿覆盖掉。
//
// ---------------------------------------------------------------------------
// 暂不支持手柄
// ---------------------------------------------------------------------------
// 计划里写了手柄绑定，但当前环境没有硬件可以验证。
// 写一个"能解析 gamepad 字段但永远不触发"的实现，比不写更糟——
// 调用方会以为已经支持了。等有手柄时再加，改动点很集中：
//   ActionBinding 加 gamepadButtons / axis，
//   Update 里多查一次 input.IsGamepadButtonDown()，
//   解析时多认一个 "gamepad" 字段。
// 键盘与鼠标现在已经够做 Pong 和菜单了。
class InputActionMap {
public:
    InputActionMap() = default;

    InputActionMap(const InputActionMap&) = delete;
    InputActionMap& operator=(const InputActionMap&) = delete;

    // 从 JSON 解析绑定表。格式：
    //   {
    //     "actions": {
    //       "Confirm": { "keys": ["Space", "Enter"], "mouse": ["Left"] },
    //       "Up":      { "keys": ["W", "Up"] }
    //     }
    //   }
    //
    // 键名大小写敏感，支持：A–Z、0–9、F1–F12、Up/Down/Left/Right、
    // Space/Enter/Escape/Tab/Backspace/Delete/Insert/Home/End/PageUp/PageDown、
    // LeftShift/LeftControl/LeftAlt/RightShift/RightControl/RightAlt。
    // 鼠标名：Left / Middle / Right / X1 / X2。
    //
    // 解析失败返回 false 并记录原因（路径 / 语法错误 / 缺 actions）。
    // 单个动作解析失败**不会**让整体失败：跳过它、记警告、其余照常。
    // 理由和 TextureAtlas 一样——几百行动作表里错一个，不该让整张表作废。
    [[nodiscard]] bool LoadFromJson(std::string_view json);

    // 每帧刷新所有动作的状态。放在 Layer::OnUpdate 里调用。
    void Update(const IInput& input);

    // ---- 查询 ----
    // 动作不存在时返回 false，并**只警告一次**（每帧查一个拼错的动作名
    // 会把日志刷满，而第一次警告已经足够定位问题）。

    [[nodiscard]] bool IsDown(std::string_view action) const;
    [[nodiscard]] bool WasPressed(std::string_view action) const;
    [[nodiscard]] bool WasReleased(std::string_view action) const;

    // 动作是否已定义。用于启动自检：
    //   EVA_ASSERT(actions.HasAction("Confirm"), "input.json 缺少 Confirm");
    // 这类检查放在加载之后一次性做，比在游戏逻辑里判空好得多。
    [[nodiscard]] bool HasAction(std::string_view action) const;

    [[nodiscard]] const ActionBinding* GetBinding(std::string_view action) const;

    [[nodiscard]] std::size_t ActionCount() const noexcept { return m_Actions.size(); }

    void Clear();

private:
    struct Entry {
        ActionBinding binding;
        ActionState state;
    };

    // 只在"查不到"时调用：记录一次警告，避免刷屏。
    void WarnMissingOnce(std::string_view action) const;

    // 统一入口：所有查询都走它，避免四处重复构造 key。
    [[nodiscard]] const Entry* Find(std::string_view action) const;

    // 用 std::string 做 key 而不是"字符串哈希 + 自己的哈希表"：
    // 动作查询每帧几十次，每次一次短字符串哈希（多数走 SSO，不分配）约 20–30ns，
    // 完全可以忽略。等剖面真的显示它是热点，再换 flat_map + 透明哈希。
    // 现在换，只是把一个还没出现的问题提前解决掉。
    std::unordered_map<std::string, Entry> m_Actions;

    // 已警告过的缺失动作名。mutable：查询是 const 的，但"提醒一次"是诊断行为，
    // 不改变逻辑状态。用 set 而不是计数器，这样每个拼错的名字各提醒一次。
    mutable std::unordered_set<std::string> m_WarnedMissing;
};

} // namespace eva
