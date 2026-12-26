#include "TestHarness.h"

#include <cstdio>
#include <string>

namespace tests {
namespace {
int g_Checks = 0;
int g_Failures = 0;
const char* g_CurrentTest = "";
} // namespace

void BeginTest(const char* name) {
    g_CurrentTest = name != nullptr ? name : "";
    std::printf("[test] %s\n", g_CurrentTest);
}

void Check(bool ok, const char* what, const char* file, int line, const std::string& detail) {
    ++g_Checks;
    if (ok) {
        return;
    }
    ++g_Failures;
    if (detail.empty()) {
        std::printf("  FAIL %s:%d [%s] %s\n", file, line, g_CurrentTest, what);
    } else {
        std::printf("  FAIL %s:%d [%s] %s | %s\n", file, line, g_CurrentTest, what,
                    detail.c_str());
    }
}

void CheckInt(long long actual, long long expected, const char* what, const char* file, int line) {
    const std::string detail = "actual=" + std::to_string(actual) + " expected=" +
                               std::to_string(expected);
    Check(actual == expected, what, file, line, detail);
}

void CheckStr(const std::string& actual, const std::string& expected, const char* what,
              const char* file, int line) {
    const std::string detail = "actual=\"" + actual + "\" expected=\"" + expected + "\"";
    Check(actual == expected, what, file, line, detail);
}

int Checks() {
    return g_Checks;
}

int Failures() {
    return g_Failures;
}

} // namespace tests
