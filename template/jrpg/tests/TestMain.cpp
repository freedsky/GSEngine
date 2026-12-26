// 无头测试工程入口：只链接 src/core（F0 骨架）+ tests，不包含任何 src/game 或渲染头。
// 输出格式：每组 [test] 名称，末尾 RESULT checks=<n> failures=<m>；全部通过退出码 0。

#include <cstdio>

#include "TestHarness.h"
#include "Tests.h"

int main() {
    RunEventBusTests();
    RunLogicClockTests();
    RunRngTests();
    RunGameStateStackTests();
    RunRegistryTests();
    RunTableLoaderTests();
    RunSaveManagerTests();
    RunGameContextTests();

    std::printf("RESULT checks=%d failures=%d\n", tests::Checks(), tests::Failures());
    return tests::Failures() == 0 ? 0 : 1;
}
