#include "TestHarness.h"
#include "Tests.h"

#include <string>
#include <vector>

#include "core/GameContext.h"

namespace {

struct PingEvent {
    int value = 0;
};

class AlphaSystem {
public:
    explicit AlphaSystem(int seed) : value(seed) {}
    int value = 0;
};

class BetaSystem {
public:
    explicit BetaSystem(std::vector<std::string>* log) : m_Log(log) {}
    ~BetaSystem() {
        if (m_Log != nullptr) {
            m_Log->push_back("beta");
        }
    }

private:
    std::vector<std::string>* m_Log;
};

class AlphaTracked {
public:
    explicit AlphaTracked(std::vector<std::string>* log) : m_Log(log) {}
    ~AlphaTracked() {
        if (m_Log != nullptr) {
            m_Log->push_back("alpha");
        }
    }

private:
    std::vector<std::string>* m_Log;
};

} // namespace

void RunGameContextTests() {
    tests::BeginTest("core/GameContext");

    {
        jrpg::GameContext context(1234);

        // 种子透传给 Rng；同一上下文内各模块可用。
        jrpg::Rng reference(1234);
        CHECK_INT_EQ(context.Random().NextU32(), reference.NextU32());

        // EventBus / LogicClock / StateStack / SaveManager 都由上下文持有。
        int received = 0;
        context.Events().Subscribe<PingEvent>([&](const PingEvent& event) {
            received += event.value;
        });
        context.Events().Publish(PingEvent{9});
        CHECK_INT_EQ(received, 9);

        context.Clock().SetFixedStep(0.5f);
        CHECK_INT_EQ(context.Clock().Advance(0.5f), 1);
        CHECK_INT_EQ(context.Clock().FixedTicks(), 1);

        context.States().Push(jrpg::GameStateKind::Field);
        CHECK(context.States().Top() == jrpg::GameStateKind::Field);

        context.Saves().SetDirectory("assets/saves");
        CHECK_STR_EQ(context.Saves().Directory(), "assets/saves");

        // system 持有：同类型只构造一次；GetSystem 取回同一实例。
        AlphaSystem& alpha = context.EmplaceSystem<AlphaSystem>(7);
        CHECK_INT_EQ(alpha.value, 7);
        CHECK_INT_EQ(context.SystemCount(), 1);
        CHECK(context.GetSystem<AlphaSystem>() == &alpha);
        CHECK(context.GetSystem<const AlphaSystem>() == &alpha);
        AlphaSystem& alphaAgain = context.EmplaceSystem<AlphaSystem>(99);
        CHECK(&alphaAgain == &alpha);
        CHECK_INT_EQ(alphaAgain.value, 7); // 已存在：参数忽略，不重复构造
        CHECK(context.GetSystem<PingEvent>() == nullptr);

        // 逆序销毁。
        std::vector<std::string> destructionOrder;
        context.EmplaceSystem<BetaSystem>(&destructionOrder);
        context.EmplaceSystem<AlphaTracked>(&destructionOrder);
        CHECK_INT_EQ(context.SystemCount(), 3);
        context.ClearSystems();
        CHECK_INT_EQ(context.SystemCount(), 0);
        CHECK_INT_EQ(destructionOrder.size(), 2);
        if (destructionOrder.size() == 2) {
            CHECK_STR_EQ(destructionOrder[0], "alpha");
            CHECK_STR_EQ(destructionOrder[1], "beta");
        }
        CHECK(context.GetSystem<AlphaSystem>() == nullptr);

        // RemoveSystem 只移除指定类型。
        context.EmplaceSystem<AlphaSystem>(1);
        context.EmplaceSystem<BetaSystem>(nullptr);
        CHECK(context.RemoveSystem<AlphaSystem>());
        CHECK(!context.RemoveSystem<AlphaSystem>());
        CHECK(context.GetSystem<AlphaSystem>() == nullptr);
        CHECK(context.GetSystem<BetaSystem>() != nullptr);
        CHECK_INT_EQ(context.SystemCount(), 1);
    }

    // 两个上下文互不串状态（隔离点：无头测试各建各的）。
    jrpg::GameContext first(1);
    jrpg::GameContext second(2);
    int firstCount = 0;
    first.Events().Subscribe<PingEvent>([&](const PingEvent&) { ++firstCount; });
    second.Events().Publish(PingEvent{1});
    CHECK_INT_EQ(firstCount, 0);
    first.Events().Publish(PingEvent{1});
    CHECK_INT_EQ(firstCount, 1);
    first.States().Push(jrpg::GameStateKind::Battle);
    CHECK(second.States().Empty());
    CHECK_INT_EQ(first.States().Depth(), 1);
}
