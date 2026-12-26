#include "TestHarness.h"
#include "Tests.h"

#include <memory>
#include <string>
#include <vector>

#include "core/Registry.h"

namespace {

class Strategy {
public:
    virtual ~Strategy() = default;
    [[nodiscard]] virtual int Calc(int input) const = 0;
};

class AddStrategy final : public Strategy {
public:
    explicit AddStrategy(int bias) : m_Bias(bias) {}
    [[nodiscard]] int Calc(int input) const override { return input + m_Bias; }

private:
    int m_Bias;
};

class DoubleStrategy final : public Strategy {
public:
    [[nodiscard]] int Calc(int input) const override { return input * 2; }
};

} // namespace

void RunRegistryTests() {
    tests::BeginTest("core/Registry");

    jrpg::Registry<Strategy, int> registry;
    std::string error;

    CHECK(registry.Empty());
    CHECK_INT_EQ(registry.Size(), 0);
    CHECK(!registry.Register<DoubleStrategy>("", &error));
    CHECK(!error.empty());
    error.clear();

    CHECK(!registry.Register("nil", jrpg::Registry<Strategy, int>::Factory{}, &error));
    CHECK(!error.empty());
    error.clear();

    CHECK(registry.Register<AddStrategy>("add", &error));
    CHECK(error.empty());
    CHECK(registry.Register<DoubleStrategy>("double", &error));
    CHECK(registry.Register("triple", [](int input) -> std::unique_ptr<Strategy> {
        return std::make_unique<AddStrategy>(input);
    }));
    CHECK_INT_EQ(registry.Size(), 3);
    CHECK(registry.Contains("add"));
    CHECK(!registry.Contains("missing"));
    CHECK(registry.Find("add") != nullptr);

    // 重复键拒绝，不覆盖旧工厂。
    error.clear();
    CHECK(!registry.Register<DoubleStrategy>("add", &error));
    CHECK(!error.empty());
    CHECK_INT_EQ(registry.Size(), 3);

    const std::unique_ptr<Strategy> add = registry.Create("add", 10);
    CHECK(add != nullptr);
    CHECK_INT_EQ(add->Calc(5), 15);

    const std::unique_ptr<Strategy> twice = registry.Create("double", 0);
    CHECK(twice != nullptr);
    CHECK_INT_EQ(twice->Calc(5), 10);

    const std::unique_ptr<Strategy> triple = registry.Create("triple", 12);
    CHECK(triple != nullptr);
    CHECK_INT_EQ(triple->Calc(5), 17);

    CHECK(registry.Create("missing", 1) == nullptr);

    // Keys 字典序、确定性。
    const std::vector<std::string> keys = registry.Keys();
    CHECK_INT_EQ(keys.size(), 3);
    CHECK_STR_EQ(keys[0], "add");
    CHECK_STR_EQ(keys[1], "double");
    CHECK_STR_EQ(keys[2], "triple");

    registry.Clear();
    CHECK(registry.Empty());
    CHECK(registry.Create("add", 1) == nullptr);
}
