#pragma once

// 各测试组入口（在 TestMain.cpp 中显式登记，避免全局自注册对象）。
void RunEventBusTests();
void RunLogicClockTests();
void RunRngTests();
void RunGameStateStackTests();
void RunRegistryTests();
void RunTableLoaderTests();
void RunSaveManagerTests();
void RunGameContextTests();
