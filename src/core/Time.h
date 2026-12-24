#pragma once

// 注意：这个头文件不包含 <chrono>。
// 时间相关的实现细节全部留在 Time.cpp 里，头文件只暴露接口。

namespace gs {

// 一帧的时间间隔，单位：秒。
// 引擎里所有时间运算统一用秒（float），见 docs/CONVENTIONS.md 第 6 节。
class TimeStep {
public:
    constexpr TimeStep() = default;

    // explicit：禁止 float 被悄悄转换成 TimeStep，
    // 写 TimeStep(0.25f) 才合法，直接 TimeStep ts = 0.25f; 会编译失败。
    explicit constexpr TimeStep(float seconds) noexcept : m_Seconds(seconds) {}

    [[nodiscard]] constexpr float Seconds() const noexcept { return m_Seconds; }
    [[nodiscard]] constexpr float Milliseconds() const noexcept { return m_Seconds * 1000.0f; }

private:
    float m_Seconds = 0.0f;
};

// 单调时钟：构造时清零，Now() 返回"从构造到现在"经过的秒数。
// 用 std::chrono::steady_clock，它的读数只增不减，不受系统对时影响。
class Clock {
public:
    Clock();

    [[nodiscard]] double Now() const noexcept;
    void Reset() noexcept;

private:
    double m_Start = 0.0;
};

// ---- 时间配置（唯一权威源） -------------------------------------------------
// 逻辑固定步与物理子步的统一配置。放在 core（最底层）以便 app 与 framework 共用，
// 不引入任何上层依赖：Application 从 AppConfig 构造它并写入 EngineContext；
// framework 侧（如 SceneManager）经组合根显式注入使用，**禁止反向 include app**。
//
// 语义：
//   fixedDeltaSeconds     逻辑固定步（驱动 Layer::OnFixedUpdate），唯一权威。
//   maxFixedStepsPerFrame 每帧最多补几步（防止追帧卡死）。
//   physicsSubStepSeconds 物理子步；0 表示跟随 fixedDeltaSeconds。
//   maxPhysicsSubSteps    每帧物理最多子步入。
struct TimeSettings {
    double fixedDeltaSeconds = 1.0 / 60.0;
    int maxFixedStepsPerFrame = 5;
    double physicsSubStepSeconds = 0.0; // 0 = 跟随 fixedDeltaSeconds
    int maxPhysicsSubSteps = 5;

    // 物理子步的实际值：显式值优先，否则跟随逻辑固定步。
    [[nodiscard]] double PhysicsSubStep() const noexcept {
        return physicsSubStepSeconds > 0.0 ? physicsSubStepSeconds : fixedDeltaSeconds;
    }
};

} // namespace gs
