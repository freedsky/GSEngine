#include "core/Time.h"

#include <chrono>

namespace eva {
namespace {

// 把 steady_clock 的当前时刻换算成"从某个固定起点到现在的秒数"（double）。
// 只在 .cpp 里使用，所以放在匿名命名空间里，链接器外部看不到它。
double SteadySeconds() noexcept {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

} // namespace

Clock::Clock() : m_Start(SteadySeconds()) {}

double Clock::Now() const noexcept {
    return SteadySeconds() - m_Start;
}

void Clock::Reset() noexcept {
    m_Start = SteadySeconds();
}

} // namespace eva
