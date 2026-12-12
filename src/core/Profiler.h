#pragma once

// ---- 作用域计时（M5.1）------------------------------------------------------
//
// 目的：把"为什么这帧慢"从猜测变成数字——每个区段各花了多少毫秒。
//
// 用法（离开作用域自动记账，不需要配对调用）：
//
//     void Scene::Update(float dt) {
//         EVA_PROFILE_SCOPE("Scene::Update");   // 名字要能一眼看出是哪个区段
//         ...
//     }
//
//     void Renderer2D::Flush() {
//         EVA_PROFILE_FUNCTION();               // 用 __func__ 当名字
//     }
//
// 主循环每帧开头调一次 Profiler::Get().FrameMark()：结算上一帧、开始本帧。
// 忘了调的话什么都记不到——第一次 FrameMark 之前没有"当前帧"，
// 首次埋点时会打一条 WARN，不至于让人对着空 HUD 猜半天。
//
// 四条刻意的取舍：
//
//   1. **名字存 const char*，不拷贝字符串**。作用域名都是编译期字面量，
//      每帧几百次 std::string 构造是白花的钱，也会污染 profiler 自己的耗时。
//   2. **样本上限 512/帧**，超了直接丢。profiler 不能成为卡顿源——
//      宁可数字不全，也不能因为埋点太多让帧率下降。
//   3. **非线程安全**（同 ResourceManager）：只在主线程埋点。逻辑与渲染都在
//      主线程，工作线程的活要另外单独计时。
//   4. **不统计 GPU**。glBeginQuery(GL_TIME_ELAPSED) 需要按帧回读，
//      会把管线拖成同步；等真有 GPU 瓶颈时再单独开开关。

#include <array>
#include <string_view>
#include <vector>

#include "core/Types.h"

namespace eva {

// 一条区段样本。startMs 相对**本帧起点**，不是绝对时间。
struct ProfileSample {
    const char* name = nullptr;
    double startMs = 0.0;
    double durationMs = 0.0;
    u16 depth = 0; // 0 = 最外层
};

// 一帧的全部样本。
struct FrameData {
    // 递增帧号。环形缓冲回绕后仍然单调递增，导 CSV 时能对着看。
    u32 serial = 0;
    // 本帧总时长：上一次 FrameMark 到这一次的间隔。
    double frameMs = 0.0;
    std::vector<ProfileSample> samples;
};

class Profiler {
public:
    static constexpr usize kMaxFrames = 240;         // 60fps 下约 4 秒
    static constexpr usize kMaxSamplesPerFrame = 512; // 超出的样本直接丢

    [[nodiscard]] static Profiler& Get();

    // 关掉后 ProfileScope 构造只做一次分支判断，不记任何样本。
    // Release 想彻底关掉就在启动时 SetEnabled(false)。
    void SetEnabled(bool value) noexcept { m_Enabled = value; }
    [[nodiscard]] bool IsEnabled() const noexcept { return m_Enabled; }

    // 每帧一次（主循环最开头）：把上一帧推进环形缓冲，然后开始本帧。
    // 第一次调用只开帧，不结算（没有上一帧）。
    void FrameMark();

    // ---- 查询（给 HUD / CSV 用）----

    [[nodiscard]] usize FrameCount() const noexcept { return m_Count; }

    // 最近一帧；还没记录过任何完整帧时返回 nullptr。
    [[nodiscard]] const FrameData* LastFrame() const;

    // back = 0 是最近一帧，1 是上一帧……超出已记录范围返回 nullptr。
    [[nodiscard]] const FrameData* FrameFromEnd(usize back) const;

    // 最近 frames 帧的平均帧时间（不足则按实际数量算）。没有样本时返回 0。
    [[nodiscard]] double AverageFrameMs(usize frames) const;

    // 导出最近 frames 帧。
    // 列：frame,frameMs,sample,depth,durationMs（按帧序、帧内按开始时间）。
    [[nodiscard]] bool SaveCsv(std::string_view path, usize frames = kMaxFrames) const;

    void Reset();

    // ---- 供 ProfileScope 调用，业务代码不要直接用 ----
    // 返回 false 表示"这次不计"（已禁用 / 超上限 / 还没 FrameMark），
    // 此时调用方不要成对 End。
    // BeginScope 不标 noexcept：它在"忘了 FrameMark"时要打一次告警，
    // 而日志格式化会分配内存。
    [[nodiscard]] bool BeginScope(double* outStartMs, u16* outDepth);
    void EndScope(const char* name, double startMs, u16 depth) noexcept;

    // steady_clock 毫秒时间戳（进程启动以来的相对时间）。
    [[nodiscard]] static double NowMs() noexcept;

private:
    Profiler() = default;

    void PushSample(const ProfileSample& sample) noexcept;

    bool m_Enabled = true;
    bool m_FrameOpen = false;
    double m_FrameStartMs = 0.0;
    u16 m_Depth = 0;
    u32 m_Serial = 0;

    // 环形缓冲：m_Head 是"下一次写入"的位置，m_Count 是已填数量（≤ kMaxFrames）。
    std::array<FrameData, kMaxFrames> m_Frames{};
    usize m_Head = 0;
    usize m_Count = 0;

    // 当前帧的在途样本。留作成员是为了复用容量，避免每帧重新分配。
    std::vector<ProfileSample> m_Current;
};

// RAII 计时器。宏展开成一个具名局部变量，离开作用域自动 EndScope。
class ProfileScope {
public:
    // 不标 noexcept：BeginScope 可能打日志（见上）。析构函数保持隐式 noexcept，
    // 所以 EndScope 里不做任何可能分配的事。
    explicit ProfileScope(const char* name) : m_Name(name) {
        m_Active = Profiler::Get().BeginScope(&m_StartMs, &m_Depth);
    }

    ~ProfileScope() {
        if (m_Active) {
            Profiler::Get().EndScope(m_Name, m_StartMs, m_Depth);
        }
    }

    ProfileScope(const ProfileScope&) = delete;
    ProfileScope& operator=(const ProfileScope&) = delete;
    ProfileScope(ProfileScope&&) = delete;
    ProfileScope& operator=(ProfileScope&&) = delete;

private:
    const char* m_Name = nullptr;
    double m_StartMs = 0.0;
    u16 m_Depth = 0;
    bool m_Active = false;
};

} // namespace eva

// 同一行/同一作用域里要埋两个点时必须用不同名字。
// 用 __COUNTER__ 而不是 __LINE__：一行写两个埋点（`PROFILE_SCOPE("a"); PROFILE_SCOPE("b");`）
// 用行号会撞名，计数器不会。
#define EVA_PROFILE_CONCAT_(a, b) a##b
#define EVA_PROFILE_CONCAT(a, b) EVA_PROFILE_CONCAT_(a, b)

#define EVA_PROFILE_SCOPE(name)                                                        \
    ::eva::ProfileScope EVA_PROFILE_CONCAT(eva_profile_scope_, __COUNTER__)(name)

#define EVA_PROFILE_FUNCTION() EVA_PROFILE_SCOPE(__func__)
