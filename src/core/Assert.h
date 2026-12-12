#pragma once

#include "core/Log.h"

// 触发调试断点：
// - MSVC 用编译器内建 __debugbreak()，不需要额外头文件
// - GCC / Clang 用 raise(SIGTRAP)，需要 <csignal>
// - 其他平台退化为空操作
#if defined(_MSC_VER)
    #define EVA_DEBUG_BREAK() __debugbreak()
#elif defined(__clang__) || defined(__GNUC__)
    #include <csignal>
    #define EVA_DEBUG_BREAK() ::raise(SIGTRAP)
#else
    #define EVA_DEBUG_BREAK() ((void)0)
#endif

// MSVC 在 Release 配置下会定义 NDEBUG（项目属性 -> C/C++ -> 预处理器）。
// 因此用 NDEBUG 区分 Debug / Release，而不是自定义宏。
#if !defined(NDEBUG)

// EVA_ASSERT：Debug 下检查条件，失败则记录 FATAL 并断点。
// Release 下整个宏展开为空，条件不会被求值。
// 消息是必填的，可以带格式化参数：
//     EVA_ASSERT(texture != nullptr, "texture is null: {}", path);
#define EVA_ASSERT(condition, ...)                              \
    do {                                                                              \
        if (!(condition)) {                                                     \
            EVA_LOG_FATAL("Assertion failed: {} ({}:{})",  \
                          #condition, __FILE__, __LINE__);         \
            EVA_LOG_FATAL(__VA_ARGS__);                       \
            EVA_DEBUG_BREAK();                                       \
        }                                                                               \
    } while (0)

// EVA_VERIFY：语义与 EVA_ASSERT 相同，但 Release 下仍会求值 condition。
// 用于"必须执行的表达式 + 只在 Debug 检查结果"，例如：
//     EVA_VERIFY(LoadFile(path), "failed to load {}", path);
#define EVA_VERIFY(condition, ...) EVA_ASSERT(condition, __VA_ARGS__)

#else

// Release：断言完全消失，零运行时开销。
// 注意：condition 里的副作用也会一起消失，所以带副作用的表达式要用 EVA_VERIFY。
#define EVA_ASSERT(condition, ...) ((void)0)

// Release：保留求值（副作用不丢失），但不再检查、不再记录。
#define EVA_VERIFY(condition, ...) \
    do {                           \
        (void)(condition);         \
    } while (0)

#endif

// 无条件断点：不依赖 NDEBUG，Debug / Release 都会中断。
// 只用于"确定不该走到这里"的分支。
#define EVA_BREAK() EVA_DEBUG_BREAK()
