#pragma once

// 格子移动：把"请求走一格"变成"格坐标 + 补间进度"。
//
// 这个类**不依赖窗口、不依赖地图、不认识输入**。它唯一知道的外部概念是
// "一格有多少像素"。所有"能不能走"的判断由调用方做（查 Tilemap::IsBlocked），
// 这里只管"怎么把一格走得好看"。
//
// 为什么这样切：
//   碰撞查询属于地图数据，属于 gameplay 规则；补间属于表现。混在一起的后果是
//   "想换个补间曲线就要动地图代码"，而且这个类再也没法脱离窗口单测。
//   现在它是纯状态机：给 dt 就推进，给 dx/dy 就排队，没有任何隐式依赖。
//
// 为什么是纯头文件（没有 .cpp）：
//   约 150 行、无外部依赖、只有内联函数。配一个 .cpp 就要同步改两份工程清单，
//   换来的只是"编译隔离"——而它被包含的次数个位数。与 `Tilemap.h` 同一处理。

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include <glm/glm.hpp>

namespace eva {

// 一步的补间时长与输入缓冲窗口。
//
// 为什么 0.15s：16px 一格，0.15s 走完 ≈ 106 px/s，与 FF1 的移动速度接近；
// 更短会有"滑过去"的廉价感，更长会觉得角色拖沓。
// 为什么缓冲 0.08s：补间过半之后再按方向才记入缓冲。窗口给大了（比如 0.15s）
// 会出现"松手后角色还在走一格"的粘滞感；给小了连续走会一顿一顿。
struct GridMoveTuning {
    float stepSeconds = 0.15f;
    float bufferSeconds = 0.08f;
};

class GridMover {
public:
    explicit GridMover(int tileSize = 16) : m_TileSize(tileSize > 0 ? tileSize : 16) {}

    // ---- 配置 ----

    [[nodiscard]] int TileSize() const noexcept { return m_TileSize; }
    [[nodiscard]] float StepSeconds() const noexcept { return m_Tuning.stepSeconds; }

    // 调参入口。手感问题一律改这里，不要在调用点乘系数。
    void SetTuning(const GridMoveTuning& tuning) noexcept {
        // 时长为 0 会让 Progress() 除零；缓冲为负没有意义。夹住而不报错：
        // 调参是高频动作，这里让错误的参数退化成"瞬间移动 / 不缓冲"，好过崩溃。
        m_Tuning.stepSeconds = (tuning.stepSeconds > 0.0f) ? tuning.stepSeconds : 0.01f;
        m_Tuning.bufferSeconds = (tuning.bufferSeconds >= 0.0f) ? tuning.bufferSeconds : 0.0f;
    }

    // ---- 放置 ----

    // 直接放到某格（初始化、传送、读档）。会取消进行中的补间与缓冲。
    void PlaceAt(int tileX, int tileY) noexcept {
        m_TileX = tileX;
        m_TileY = tileY;
        m_FromX = tileX;
        m_FromY = tileY;
        m_StepDx = 0;
        m_StepDy = 0;
        m_Elapsed = 0.0f;
        m_Moving = false;
        m_PendingDx = 0;
        m_PendingDy = 0;
        m_JustArrived = false;
    }

    // ---- 请求与推进 ----

    // 请求向 (dx, dy) 走一格。dx/dy 必须是正交单位方向（|dx| + |dy| == 1）。
    //
    // 返回 false 的两种情况（都**不改动**任何状态，调用方可以安全忽略）：
    //   1. 方向非法（斜向/零向量）——这是编程错误，不是玩家能做出来的输入；
    //   2. 正在走且剩余时间超过缓冲窗口——按早了，丢弃比排队更好：
    //      排队的表现是"松手后还会多走一格"，玩家会以为按键粘住了。
    //
    // **不检查碰撞**：能不能走由调用方查地图决定（见文件头）。这样同一个状态机
    // 也能驱动 NPC 的巡逻，而 NPC 的碰撞规则可以不同（比如不许推箱子）。
    bool RequestStep(int dx, int dy) noexcept {
        if (std::abs(dx) + std::abs(dy) != 1) {
            return false;
        }

        if (!m_Moving) {
            StartStep(dx, dy);
            return true;
        }

        const float remaining = m_Tuning.stepSeconds - m_Elapsed;
        if (remaining <= m_Tuning.bufferSeconds) {
            m_PendingDx = dx;
            m_PendingDy = dy;
            return true;
        }
        return false;
    }

    // 推进补间。dt 是帧间隔（秒）。
    void Update(float dt) noexcept {
        m_JustArrived = false;

        if (!m_Moving) {
            return;
        }

        m_Elapsed += std::max(dt, 0.0f);

        // 用容差判定"到点"，不能用 m_Elapsed < stepSeconds 直接返回。
        // 原因：浮点累加不保证恰好等于。实测 0.06 + 0.06 - 0.1 = 0.0199999958，
        // 再加 0.08 得 0.0999999940 < 0.1 —— 差 7e-9，表现为"这一步多花一帧"。
        // 一帧不致命，但 60fps 下每步都晚一帧就是 10% 的移动速度损失，
        // 而且只在特定帧长组合下出现，靠眼睛永远查不出来。
        constexpr float kArriveEpsilon = 1e-6f;
        if (m_Elapsed + kArriveEpsilon < m_Tuning.stepSeconds) {
            return;
        }

        // 到达。溢出的时间要带走：否则每次衔接都损失不到一帧的时间，
        // 连续走 10 格会明显比 10×0.15s 慢——这是"卡顿感"的另一种来源，
        // 而且它在 165fps 下几乎看不出来，在 60fps 下才明显。
        // 夹到 0：上面的容差允许 m_Elapsed 略小于 stepSeconds，此处会得到负数。
        const float overshoot = std::max(m_Elapsed - m_Tuning.stepSeconds, 0.0f);
        m_Moving = false;
        m_JustArrived = true;

        if (m_PendingDx != 0 || m_PendingDy != 0) {
            const int dx = m_PendingDx;
            const int dy = m_PendingDy;
            m_PendingDx = 0;
            m_PendingDy = 0;
            StartStep(dx, dy);
            // 夹住：掉帧到一帧就超过整步时长时，不能让下一帧立刻"又到达"，
            // 否则一次卡顿会连跳好几格。
            m_Elapsed = std::min(overshoot, m_Tuning.stepSeconds);
        } else {
            m_Elapsed = 0.0f;
        }
    }

    // ---- 状态查询 ----

    // 逻辑所在的格子。**移动中返回的是目标格**：踏进新格的那一刻就算"到了那边"，
    // 否则"走到怪物面前触发对话"会因为半格之差时灵时不灵。
    [[nodiscard]] int TileX() const noexcept { return m_TileX; }
    [[nodiscard]] int TileY() const noexcept { return m_TileY; }

    [[nodiscard]] bool IsMoving() const noexcept { return m_Moving; }

    // 本帧是否刚刚走完一步。只在 Update 内为 true，且只持续这一帧。
    // 步数统计、遇敌判定、脚步声都用它——按"步"触发，而不是按"格变化"。
    [[nodiscard]] bool JustArrived() const noexcept { return m_JustArrived; }

    // 当前补间进度 0..1。动画选帧用它（0 或 1 时玩家看到的是站立帧）。
    [[nodiscard]] float Progress() const noexcept {
        if (!m_Moving) {
            return 1.0f;
        }
        return std::clamp(m_Elapsed / m_Tuning.stepSeconds, 0.0f, 1.0f);
    }

    // 屏幕/世界像素位置（左上原点，y 向下），**已取整到整像素**。
    //
    // 取整是必须的：虚拟分辨率 + NEAREST 采样下，半像素位置会让角色整体字模糊、
    // 边缘闪烁；而"取整到像素"在逻辑上完全无害——格坐标才是真相，这只是显示。
    [[nodiscard]] glm::vec2 PixelPosition() const noexcept {
        if (!m_Moving) {
            return glm::vec2{static_cast<float>(m_TileX * m_TileSize),
                             static_cast<float>(m_TileY * m_TileSize)};
        }

        const float t = Progress();
        const float x = (static_cast<float>(m_FromX) + static_cast<float>(m_StepDx) * t) *
                        static_cast<float>(m_TileSize);
        const float y = (static_cast<float>(m_FromY) + static_cast<float>(m_StepDy) * t) *
                        static_cast<float>(m_TileSize);
        return glm::vec2{std::round(x), std::round(y)};
    }

private:
    void StartStep(int dx, int dy) noexcept {
        m_FromX = m_TileX;
        m_FromY = m_TileY;
        m_TileX += dx;
        m_TileY += dy;
        m_StepDx = dx;
        m_StepDy = dy;
        m_Elapsed = 0.0f;
        m_Moving = true;
    }

    int m_TileSize;

    // 逻辑格 = 目标格；From 是这一步的起点，只有画补间时才需要。
    int m_TileX = 0;
    int m_TileY = 0;
    int m_FromX = 0;
    int m_FromY = 0;
    int m_StepDx = 0;
    int m_StepDy = 0;

    float m_Elapsed = 0.0f;
    bool m_Moving = false;
    bool m_JustArrived = false;

    // 缓冲的一步。(0,0) 表示没有。
    int m_PendingDx = 0;
    int m_PendingDy = 0;

    GridMoveTuning m_Tuning;
};

} // namespace eva
