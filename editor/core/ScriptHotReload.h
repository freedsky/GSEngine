#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>

#include "core/Types.h"

namespace gs {
class Scene;
}

namespace gs::editor {

// ---- ScriptHotReload（S4.5，不依赖 imgui）------------------------------------
// 文件监视（scripts 目录 *.cs）→ 连续保存 debounce（默认 0.5s 无新改动）→ dotnet build →
// 成功则按「立即重载 / 停播后重载」策略在安全点请求 ScriptSystem 重载：
//   FlushSnapshots（导出字段）→ 卸旧 ALC → 装新 ALC → 按字段块重建实例。
// 构建失败保留上次成功版本（不请求重载、旧实例继续跑），状态文本供菜单/状态栏提示。
class ScriptHotReload {
public:
    enum class Timing : u8 {
        OnStop = 0,   // 默认：播放中只编译，停播后再重载（对齐 Unity）
        Immediate = 1, // 播放中构建成功即在安全点重载（Play 不中断）
    };

    // 构建回调：成功返回 true，log 追加编译器输出。默认实现调用 dotnet build。
    using BuildRunner = std::function<bool(const std::string& csproj, const std::string& config,
                                           const std::string& logPath, std::string* log)>;

    // scriptsDir: 被监视的 .cs 目录；csprojPath: 构建工程；
    // builtDllPath: dotnet build 产出的 Scripts.dll；stagedDllPath: 装载用副本（避免旧 ALC 锁文件）。
    void Configure(std::string scriptsDir, std::string csprojPath, std::string config,
                   std::string builtDllPath, std::string stagedDllPath);

    void SetBuildRunner(BuildRunner runner);
    void SetTiming(Timing timing) noexcept { m_Timing = timing; }
    [[nodiscard]] Timing GetTiming() const noexcept { return m_Timing; }
    [[nodiscard]] bool IsConfigured() const noexcept { return m_Configured; }

    // 每帧调用（dt 由外部喂，便于测试跳过真实等待）。返回 true 表示本帧触发了构建。
    bool Update(float deltaSeconds, bool playing, Scene* scene);

    // 忽略 debounce 立刻构建一次（控制台/测试用）。
    bool BuildNow(bool playing, Scene* scene);

    // 测试/调试：模拟脚本文件被改动（置脏并清零静默计时）。
    void MarkDirtyForTest() noexcept { m_Dirty = true; m_QuietSeconds = 0.0f; }

    [[nodiscard]] bool WaitingForStop() const noexcept { return m_WaitingForStop; }
    [[nodiscard]] int BuildCount() const noexcept { return m_BuildCount; }
    [[nodiscard]] int SuccessCount() const noexcept { return m_SuccessCount; }
    [[nodiscard]] int FailureCount() const noexcept { return m_FailureCount; }
    [[nodiscard]] bool LastBuildSucceeded() const noexcept { return m_LastBuildSucceeded; }
    [[nodiscard]] bool LastBuildFailed() const noexcept { return m_LastBuildFailed; }
    [[nodiscard]] const std::string& Status() const noexcept { return m_Status; }
    [[nodiscard]] const std::string& LastBuildLog() const noexcept { return m_LastBuildLog; }

    [[nodiscard]] float PollInterval() const noexcept { return m_PollInterval; }
    [[nodiscard]] float DebounceSeconds() const noexcept { return m_DebounceSeconds; }
    void SetDebounceSeconds(float seconds) noexcept { m_DebounceSeconds = seconds; }
    void SetPollInterval(float seconds) noexcept { m_PollInterval = seconds; }

private:
    using FileTime = std::int64_t;

    void ScanBaseline();
    bool PollFiles(); // 有变化返回 true
    bool RunBuild();
    void RequestApply(bool playing, Scene* scene);
    static FileTime ReadMtime(const std::string& path);

    bool m_Configured = false;
    std::string m_ScriptsDir;
    std::string m_CsprojPath;
    std::string m_Config;
    std::string m_BuiltDllPath;
    std::string m_StagedDllPath;
    std::string m_CurrentStagedDll;
    BuildRunner m_BuildRunner;
    Timing m_Timing = Timing::OnStop;

    std::map<std::string, FileTime> m_Mtimes;
    float m_PollInterval = 0.2f;
    float m_DebounceSeconds = 0.5f;
    float m_PollAccumulator = 0.0f;
    float m_QuietSeconds = 0.0f;
    bool m_Dirty = false;
    bool m_WaitingForStop = false;

    int m_BuildCount = 0;
    int m_SuccessCount = 0;
    int m_FailureCount = 0;
    int m_ReloadRequestCount = 0;
    bool m_LastBuildSucceeded = false;
    bool m_LastBuildFailed = false;
    std::string m_Status = "空闲";
    std::string m_LastBuildLog;
};

} // namespace gs::editor
