#include "TestHarness.h"
#include "Tests.h"

#include <cmath>

#include "core/LogicClock.h"

void RunLogicClockTests() {
    tests::BeginTest("core/LogicClock");

    jrpg::LogicClock clock(0.25f);
    CHECK(!clock.Paused());
    CHECK(std::fabs(clock.FixedStep() - 0.25f) < 1e-6f);

    // 固定步 0.25：单次 0.1 不足一步 → 累积；第 3 次达到 0.3 → 吐出 1 步并留余量。
    CHECK_INT_EQ(clock.Advance(0.1f), 0);
    CHECK_INT_EQ(clock.Advance(0.1f), 0);
    CHECK_INT_EQ(clock.Advance(0.1f), 1);
    CHECK_INT_EQ(clock.FixedTicks(), 1);
    CHECK_INT_EQ(clock.Advance(0.2f), 1);
    CHECK_INT_EQ(clock.FixedTicks(), 2);
    CHECK(std::fabs(clock.ElapsedSeconds() - 0.5) < 1e-6);
    CHECK(clock.Accumulator() < 0.25);

    // 暂停：不产生逻辑步、不推进累计时间；恢复后正常。
    clock.SetPaused(true);
    CHECK_INT_EQ(clock.Advance(1.0f), 0);
    CHECK_INT_EQ(clock.FixedTicks(), 2);
    CHECK(std::fabs(clock.ElapsedSeconds() - 0.5) < 1e-6);
    clock.TogglePause();
    CHECK(!clock.Paused());

    // 倍速：2× 时 0.25 真实秒 → 0.5 逻辑秒 → 2 步。
    clock.SetTimeScale(2.0f);
    CHECK_INT_EQ(clock.Advance(0.25f), 2);
    CHECK_INT_EQ(clock.FixedTicks(), 4);
    CHECK(std::fabs(clock.ElapsedSeconds() - 1.0) < 1e-6);

    // 倍率 0 等价冻结；负值/超限被钳制。
    clock.SetTimeScale(0.0f);
    CHECK_INT_EQ(clock.Advance(1.0f), 0);
    clock.SetTimeScale(100.0f);
    CHECK(std::fabs(clock.TimeScale() - jrpg::LogicClock::kMaxTimeScale) < 1e-6f);
    clock.SetTimeScale(-3.0f);
    CHECK(std::fabs(clock.TimeScale()) < 1e-6f);

    // 掉帧保护：单次最多吐出 kMaxStepsPerAdvance 步，超额累积丢弃。
    clock.SetTimeScale(1.0f);
    clock.Reset();
    CHECK_INT_EQ(clock.FixedTicks(), 0);
    CHECK_INT_EQ(clock.Advance(100.0f), jrpg::LogicClock::kMaxStepsPerAdvance);
    CHECK_INT_EQ(clock.Advance(0.01f), 0); // 超额余量已丢弃，不足一步不再追击

    // 非正 dt 直接忽略。
    CHECK_INT_EQ(clock.Advance(0.0f), 0);
    CHECK_INT_EQ(clock.Advance(-1.0f), 0);

    // 默认步长 1/60：连续 60 个 1/60 应得到 60 步（容差比较防浮点丢步）。
    jrpg::LogicClock defaultClock;
    int total = 0;
    for (int i = 0; i < 60; ++i) {
        total += defaultClock.Advance(1.0f / 60.0f);
    }
    CHECK_INT_EQ(total, 60);
    CHECK_INT_EQ(defaultClock.FixedTicks(), 60);
}
