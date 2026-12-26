#include "TestHarness.h"
#include "Tests.h"

#include <string>
#include <vector>

#include "core/GameStateStack.h"

namespace {

class RecordingListener final : public jrpg::IGameStateListener {
public:
    void OnStateEntered(jrpg::GameStateKind kind) override { Log("enter", kind); }
    void OnStateSuspended(jrpg::GameStateKind kind) override { Log("suspend", kind); }
    void OnStateResumed(jrpg::GameStateKind kind) override { Log("resume", kind); }
    void OnStateExited(jrpg::GameStateKind kind) override { Log("exit", kind); }

    std::vector<std::string> log;

private:
    void Log(const char* action, jrpg::GameStateKind kind) {
        log.push_back(std::string(action) + ":" + jrpg::GameStateKindName(kind));
    }
};

} // namespace

void RunGameStateStackTests() {
    tests::BeginTest("core/GameStateStack");

    CHECK_STR_EQ(jrpg::GameStateKindName(jrpg::GameStateKind::Title), "title");
    CHECK_STR_EQ(jrpg::GameStateKindName(jrpg::GameStateKind::Field), "field");
    CHECK_STR_EQ(jrpg::GameStateKindName(jrpg::GameStateKind::Battle), "battle");
    CHECK_STR_EQ(jrpg::GameStateKindName(jrpg::GameStateKind::Menu), "menu");
    CHECK_STR_EQ(jrpg::GameStateKindName(jrpg::GameStateKind::Dialogue), "dialogue");

    RecordingListener listener;
    jrpg::GameStateStack stack(&listener);

    CHECK(stack.Empty());
    CHECK(!stack.Top().has_value());
    CHECK(!stack.Pop());
    CHECK(!stack.Replace(jrpg::GameStateKind::Field));
    CHECK(!stack.PopTo(jrpg::GameStateKind::Battle));
    CHECK_INT_EQ(stack.Depth(), 0);

    // Title → Field → Dialogue → Battle 的典型叠放。
    stack.Push(jrpg::GameStateKind::Title);
    CHECK(!stack.Empty());
    CHECK(stack.Top() == jrpg::GameStateKind::Title);
    CHECK_INT_EQ(stack.Depth(), 1);

    stack.Push(jrpg::GameStateKind::Field);
    stack.Push(jrpg::GameStateKind::Dialogue);
    stack.Push(jrpg::GameStateKind::Battle);
    CHECK_INT_EQ(stack.Depth(), 4);
    CHECK(stack.Top() == jrpg::GameStateKind::Battle);
    CHECK(stack.Contains(jrpg::GameStateKind::Title));
    CHECK(stack.Contains(jrpg::GameStateKind::Field));
    CHECK(stack.Contains(jrpg::GameStateKind::Menu) == false);

    const std::vector<jrpg::GameStateKind> snapshot = stack.Snapshot();
    CHECK_INT_EQ(snapshot.size(), 4);
    CHECK(snapshot[0] == jrpg::GameStateKind::Title);
    CHECK(snapshot[1] == jrpg::GameStateKind::Field);
    CHECK(snapshot[2] == jrpg::GameStateKind::Dialogue);
    CHECK(snapshot[3] == jrpg::GameStateKind::Battle);

    // Pop：退出 Battle 后恢复 Dialogue。
    CHECK(stack.Pop());
    CHECK(stack.Top() == jrpg::GameStateKind::Dialogue);

    // PopTo(Field)：一次弹出 Dialogue，恢复到 Field。
    CHECK(stack.PopTo(jrpg::GameStateKind::Field));
    CHECK(stack.Top() == jrpg::GameStateKind::Field);
    CHECK_INT_EQ(stack.Depth(), 2);
    CHECK(!stack.PopTo(jrpg::GameStateKind::Battle)); // 已不在栈中：不动

    // Replace：只替换栈顶，不触发 suspend/resume。
    CHECK(stack.Replace(jrpg::GameStateKind::Menu));
    CHECK(stack.Top() == jrpg::GameStateKind::Menu);
    CHECK_INT_EQ(stack.Depth(), 2);

    // Clear：从栈顶到栈底依次退出。
    stack.Clear();
    CHECK(stack.Empty());
    CHECK_INT_EQ(stack.Depth(), 0);

    // 观察者回调顺序校验。
    const std::vector<std::string> expected = {
        "enter:title",
        "suspend:title",
        "enter:field",
        "suspend:field",
        "enter:dialogue",
        "suspend:dialogue",
        "enter:battle",
        "exit:battle",
        "resume:dialogue",
        "exit:dialogue",
        "resume:field",
        "exit:field",
        "enter:menu",
        "exit:menu",
        "exit:title",
    };
    CHECK_INT_EQ(listener.log.size(), expected.size());
    bool logMatches = listener.log.size() == expected.size();
    for (std::size_t i = 0; logMatches && i < expected.size(); ++i) {
        if (listener.log[i] != expected[i]) {
            logMatches = false;
        }
    }
    CHECK_MSG(logMatches, "状态栈回调顺序应与 enter/suspend/resume/exit 语义一致");

    // 取消监听后不再回调。
    stack.SetListener(nullptr);
    stack.Push(jrpg::GameStateKind::Title);
    CHECK_INT_EQ(listener.log.size(), expected.size());
}
