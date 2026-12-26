#include "TestHarness.h"
#include "Tests.h"

#include <cstdint>
#include <vector>

#include "core/Rng.h"

void RunRngTests() {
    tests::BeginTest("core/Rng");

    // 同种子可复现；不同种子不同。
    jrpg::Rng a(12345);
    jrpg::Rng b(12345);
    jrpg::Rng c(54321);
    CHECK_INT_EQ(a.NextU32(), b.NextU32());
    CHECK_INT_EQ(a.NextU32(), b.NextU32());
    CHECK_INT_EQ(a.NextU32(), b.NextU64() >> 32); // 同序列：b 的 u64 高 32 位等于 a 的第 3 次 u32
    CHECK(a.NextU32() != c.NextU32());

    // 派生值范围。
    jrpg::Rng r(7);
    bool rangesOk = true;
    bool sawTrue = false;
    bool sawFalse = false;
    for (int i = 0; i < 2000; ++i) {
        const std::uint32_t below = r.Below(10);
        const std::int32_t value = r.UniformInt(5, 8);
        const float unit = r.NextFloat();
        const float ranged = r.UniformFloat(-1.0f, 1.0f);
        if (below >= 10 || value < 5 || value > 8 || !(unit >= 0.0f && unit < 1.0f) ||
            !(ranged >= -1.0f && ranged < 1.0f)) {
            rangesOk = false;
        }
        if (r.Chance(0.5f)) {
            sawTrue = true;
        } else {
            sawFalse = true;
        }
    }
    CHECK(rangesOk);
    CHECK(sawTrue);
    CHECK(sawFalse);
    CHECK(!r.Chance(0.0f));
    CHECK(r.Chance(1.0f));
    CHECK(!r.Chance(-1.0f));
    CHECK_INT_EQ(r.Below(0), 0u);
    CHECK_INT_EQ(r.UniformInt(4, 4), 4);
    CHECK(!(r.UniformFloat(2.0f, 2.0f) != 2.0f));

    // 状态捕获 / 恢复：从同一点继续，结果逐位一致。
    jrpg::Rng saved(999);
    saved.NextU32();
    const jrpg::Rng::State state = saved.Capture();
    const std::uint32_t v1 = saved.NextU32();
    const std::uint32_t v2 = saved.NextU32();
    saved.Restore(state);
    CHECK_INT_EQ(saved.NextU32(), v1);
    CHECK_INT_EQ(saved.NextU32(), v2);

    // 记录 / 重放：记录原始 u32 序列，重放到另一个 Rng 上派生值逐位一致。
    jrpg::Rng recorder(42);
    recorder.BeginRecording();
    CHECK(recorder.Recording());
    std::vector<int> intResults;
    std::vector<float> floatResults;
    std::vector<std::uint32_t> belowResults;
    for (int i = 0; i < 16; ++i) {
        intResults.push_back(recorder.UniformInt(-10, 10));
        floatResults.push_back(recorder.NextFloat());
        belowResults.push_back(recorder.Below(7));
    }
    const std::vector<std::uint32_t> recorded = recorder.EndRecording();
    CHECK(!recorder.Recording());
    CHECK(!recorded.empty());

    jrpg::Rng replayer(777);
    replayer.BeginReplay(recorded);
    CHECK(replayer.Replaying());
    CHECK_INT_EQ(replayer.ReplayRemaining(), recorded.size());
    bool replayOk = true;
    for (int i = 0; i < 16; ++i) {
        if (replayer.UniformInt(-10, 10) != intResults[static_cast<std::size_t>(i)] ||
            replayer.NextFloat() != floatResults[static_cast<std::size_t>(i)] ||
            replayer.Below(7) != belowResults[static_cast<std::size_t>(i)]) {
            replayOk = false;
        }
    }
    CHECK(replayOk);
    CHECK(!replayer.ReplayExhausted());
    CHECK_INT_EQ(replayer.ReplayRemaining(), 0);
    CHECK_INT_EQ(replayer.NextU32(), 0u); // 重放耗尽：返回确定性占位值并标记
    CHECK(replayer.ReplayExhausted());
    CHECK(!replayer.ReplayComplete());
    replayer.EndReplay();
    CHECK(!replayer.Replaying());

    // 空重放序列：立刻耗尽。
    jrpg::Rng emptyReplay(1);
    emptyReplay.BeginReplay({});
    CHECK_INT_EQ(emptyReplay.ReplayRemaining(), 0);
    CHECK_INT_EQ(emptyReplay.NextU32(), 0u);
    CHECK(emptyReplay.ReplayExhausted());
}
