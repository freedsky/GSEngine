#pragma once

// ---- 文件监视（M5.4 / F5-08）-------------------------------------------------
//
// 用途只有一个：改了 `assets/` 里的图，1 秒内看到画面更新，不用重编译不用重启。
//
// ---- 为什么是轮询，不是 ReadDirectoryChangesW/inotify ----
//   - 跨平台：Windows 的 ReadDirectoryChangesW、Linux 的 inotify、macOS 的 FSEvents
//     三套 API 语义各不相同，还要处理"监听线程 → 主线程"的投递；
//   - 成本可控：0.5 秒一次 `last_write_time`，十个资源就是每秒 20 次 stat，
//     在 Windows 上是几微秒的事；
//   - 没有线程：轮询在**主线程**的 OnUpdate 里跑，回调直接就能重载纹理。
//     如果换成事件线程，热重载就变成"跨线程改 GL 对象"——那是另一类 bug 的源头。
//
// ---- 时间由外部喂，不读系统时钟 ----
// `Poll(deltaSeconds)` 收的是帧间隔，和 DebugOverlay::Update 同一个套路。
// 好处是测试可以只调 `Poll(1.0f)` 就跳过轮询间隔，不用真的 sleep 半秒。
//
// ---- 去抖是"延后"，不是"丢弃" ----
// 编辑器保存一次可能连写 2–3 次文件。冷却期内的变化**不更新**记录的时间戳，
// 冷却结束后再比一次——这样丢的是"中间那次写"，拿到的一定是最终内容。
// 反过来"冷却期内直接忽略"的话，最后一次写恰好落在冷却里就永远不生效。

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "core/Types.h"

namespace eva {

class FileWatcher {
public:
    // 回调参数是 Watch() 时传进来的那个路径字符串（原样回传），
    // 这样调用方不用自己拼绝对路径，直接拿去查资源表就行。
    using Callback = std::function<void(const std::string& path)>;

    // pollInterval：多久检查一次；debounce：同一次保存的连写在这段时间内合并。
    explicit FileWatcher(float pollInterval = 0.5f, float debounce = 0.2f);

    FileWatcher(const FileWatcher&) = delete;
    FileWatcher& operator=(const FileWatcher&) = delete;

    // 开始监视。文件暂时不存在也接受（记一个"空"时间戳，出现时算一次变化）——
    // 美术把图存成"另存为"再覆盖的情况不该静默失效。
    // 同一路径重复 Watch 会替换旧回调并保留当前时间戳。
    bool Watch(std::string path, Callback callback);

    void Unwatch(std::string_view path);
    void Clear() noexcept;

    [[nodiscard]] usize Count() const noexcept { return m_Entries.size(); }
    [[nodiscard]] bool IsWatching(std::string_view path) const;

    // 每帧调用。未到轮询间隔时直接返回，返回 0。
    // 返回本次真正触发了多少次回调（调用方可以拿它打日志）。
    usize Poll(float deltaSeconds);

    // 忽略轮询间隔与冷却，立刻检查一遍。只给测试和"手动刷新"用。
    usize PollNow();

    [[nodiscard]] float PollInterval() const noexcept { return m_PollInterval; }
    [[nodiscard]] float Debounce() const noexcept { return m_Debounce; }

private:
    struct Entry {
        std::string path;
        Callback callback;
        std::filesystem::file_time_type mtime{};
        float cooldown = 0.0f; // > 0 表示刚触发过，这段时间内不重复
    };

    // 取文件时间戳。不存在/无权限时返回 false，调用方按"没变化"处理。
    static bool ReadMtime(const std::string& path, std::filesystem::file_time_type* out);

    usize CheckAll();

    std::vector<Entry> m_Entries;
    float m_PollInterval = 0.5f;
    float m_Debounce = 0.2f;
    float m_Accumulator = 0.0f;
};

} // namespace eva
