#include "TestHarness.h"
#include "Tests.h"

#include "core/EventBus.h"

namespace {

struct DamageEvent {
    int amount = 0;
};

struct TurnEvent {
    int round = 0;
};

} // namespace

void RunEventBusTests() {
    tests::BeginTest("core/EventBus");

    jrpg::EventBus bus;
    int sum = 0;
    int turns = 0;

    const jrpg::SubscriptionId damageA =
        bus.Subscribe<DamageEvent>([&](const DamageEvent& event) { sum += event.amount; });
    const jrpg::SubscriptionId damageB = bus.Subscribe<DamageEvent>(
        [&](const DamageEvent& event) { sum += event.amount * 10; });
    const jrpg::SubscriptionId turnSub =
        bus.Subscribe<TurnEvent>([&](const TurnEvent& event) { turns += event.round; });

    CHECK(damageA != jrpg::kInvalidSubscription);
    CHECK(damageB != jrpg::kInvalidSubscription);
    CHECK(turnSub != jrpg::kInvalidSubscription);
    CHECK_INT_EQ(bus.SubscriberCount<DamageEvent>(), 2);
    CHECK_INT_EQ(bus.SubscriberCount<TurnEvent>(), 1);
    CHECK_INT_EQ(bus.HandlerCount(), 3);

    // 类型隔离：发布 DamageEvent 不会触发 TurnEvent 订阅者。
    bus.Publish(DamageEvent{3});
    CHECK_INT_EQ(sum, 33);
    CHECK_INT_EQ(turns, 0);

    bus.Publish(TurnEvent{2});
    CHECK_INT_EQ(turns, 2);

    // 退订后不再接收；重复退订返回 false。
    CHECK(bus.Unsubscribe(damageA));
    CHECK(!bus.Unsubscribe(damageA));
    bus.Publish(DamageEvent{2});
    CHECK_INT_EQ(sum, 33 + 20);
    CHECK_INT_EQ(bus.SubscriberCount<DamageEvent>(), 1);

    // 订阅回调内部退订另一个订阅：本轮快照中的后者被跳过。
    int order = 0;
    int firstCalls = 0;
    int secondCalls = 0;
    bool removedInsidePublish = false;
    jrpg::SubscriptionId second = jrpg::kInvalidSubscription;
    bus.Subscribe<TurnEvent>([&](const TurnEvent&) {
        ++firstCalls;
        order = order * 10 + 1;
        if (second != jrpg::kInvalidSubscription) {
            removedInsidePublish = bus.Unsubscribe(second);
            second = jrpg::kInvalidSubscription;
        }
    });
    second = bus.Subscribe<TurnEvent>([&](const TurnEvent&) {
        ++secondCalls;
        order = order * 10 + 2;
    });
    bus.Publish(TurnEvent{1});
    CHECK(removedInsidePublish);
    CHECK_INT_EQ(firstCalls, 1);
    CHECK_INT_EQ(secondCalls, 0);
    CHECK_INT_EQ(order, 1);
    bus.Publish(TurnEvent{1});
    CHECK_INT_EQ(firstCalls, 2);
    CHECK_INT_EQ(secondCalls, 0);
    CHECK_INT_EQ(order, 11);

    // 空 handler 拒绝订阅。
    CHECK(bus.Subscribe<DamageEvent>(std::function<void(const DamageEvent&)>{}) ==
          jrpg::kInvalidSubscription);

    // Clear 清空全部订阅。
    bus.Clear();
    CHECK_INT_EQ(bus.HandlerCount(), 0);
    const int before = sum;
    bus.Publish(DamageEvent{5});
    CHECK_INT_EQ(sum, before);
}
