#pragma once

// 极小无头测试支架：不引入第三方测试框架，输出统一 RESULT 行供脚本/日志判定。

#include <string>

namespace tests {

void BeginTest(const char* name);
void Check(bool ok, const char* what, const char* file, int line,
           const std::string& detail = {});
void CheckInt(long long actual, long long expected, const char* what, const char* file, int line);
void CheckStr(const std::string& actual, const std::string& expected, const char* what,
              const char* file, int line);

[[nodiscard]] int Checks();
[[nodiscard]] int Failures();

} // namespace tests

#define CHECK(cond) \
    ::tests::Check(static_cast<bool>(cond), #cond, __FILE__, __LINE__)
#define CHECK_MSG(cond, msg) \
    ::tests::Check(static_cast<bool>(cond), #cond, __FILE__, __LINE__, (msg))
#define CHECK_INT_EQ(actual, expected)                                                    \
    ::tests::CheckInt(static_cast<long long>(actual), static_cast<long long>(expected),   \
                      #actual " == " #expected, __FILE__, __LINE__)
#define CHECK_STR_EQ(actual, expected) \
    ::tests::CheckStr((actual), (expected), #actual " == " #expected, __FILE__, __LINE__)
