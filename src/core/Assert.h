#pragma once

#include "core/Log.h"

// 触发调试断点：
// - MSVC 用编译器内建 __debugbreak()，不需要额外头文件
// - GCC / Clang 用 raise(SIGTRAP)，需要 <csignal>
// - 其他平台退化为空操作
#if defined(_MSC_VER)
    #define GS_DEBUG_BREAK() __debugbreak()
#elif defined(__clang__) || defined(__GNUC__)
    #include <csignal>
    #define GS_DEBUG_BREAK() ::raise(SIGTRAP)
#else
    #define GS_DEBUG_BREAK() ((void)0)
#endif

// MSVC 在 Release 配置下会定义 NDEBUG（项目属性 -> C/C++ -> 预处理器）。
// 因此用 NDEBUG 区分 Debug / Release，而不是自定义宏。
#if !defined(NDEBUG)

// GS_ASSERT：Debug 下检查条件，失败则记录 FATAL 并断点。
// Release 下整个宏展开为空，条件不会被求值。
// 消息是必填的，可以带格式化参数：
//     GS_ASSERT(texture != nullptr, "texture is null: {}", path);
#define GS_ASSERT(condition, ...)                              \
    do {                                                                              \
        if (!(condition)) {                                                     \
            GS_LOG_FATAL("Assertion failed: {} ({}:{})",  \
                          #condition, __FILE__, __LINE__);         \
            GS_LOG_FATAL(__VA_ARGS__);                       \
            GS_DEBUG_BREAK();                                       \
        }                                                                               \
    } while (0)

// GS_VERIFY：语义与 GS_ASSERT 相同，但 Release 下仍会求值 condition。
// 用于"必须执行的表达式 + 只在 Debug 检查结果"，例如：
//     GS_VERIFY(LoadFile(path), "failed to load {}", path);
#define GS_VERIFY(condition, ...) GS_ASSERT(condition, __VA_ARGS__)

#else

// Release：断言完全消失，零运行时开销。
// 注意：condition 里的副作用也会一起消失，所以带副作用的表达式要用 GS_VERIFY。
#define GS_ASSERT(condition, ...) ((void)0)

// Release：保留求值（副作用不丢失），但不再检查、不再记录。
#define GS_VERIFY(condition, ...) \
    do {                           \
        (void)(condition);         \
    } while (0)

#endif

// 无条件断点：不依赖 NDEBUG，Debug / Release 都会中断。
// 只用于"确定不该走到这里"的分支。
#define GS_BREAK() GS_DEBUG_BREAK()
