#include "platform/FileWatcher.h"

#include <algorithm>
#include <system_error>
#include <utility>

#include "core/Log.h"

namespace eva {

FileWatcher::FileWatcher(float pollInterval, float debounce)
    : m_PollInterval(std::max(pollInterval, 0.01f)), m_Debounce(std::max(debounce, 0.0f)) {
}

bool FileWatcher::ReadMtime(const std::string& path, std::filesystem::file_time_type* out) {
    // 用 error_code 重载：本项目不开异常，抛出来的 filesystem_error 没人接。
    std::error_code ec;
    const auto mtime = std::filesystem::last_write_time(path, ec);
    if (ec || mtime == std::filesystem::file_time_type{}) {
        return false;
    }
    *out = mtime;
    return true;
}

bool FileWatcher::Watch(std::string path, Callback callback) {
    if (path.empty() || !callback) {
        EVA_LOG_WARN("FileWatcher::Watch 忽略空路径或空回调");
        return false;
    }

    std::filesystem::file_time_type mtime{};
    const bool exists = ReadMtime(path, &mtime);

    for (Entry& entry : m_Entries) {
        if (entry.path == path) {
            // 重复监视同一路径：换回调，但**保留**当前时间戳。
            // 重新取一次的话，"刚改完文件又 Watch 一遍"会被当成没有变化。
            entry.callback = std::move(callback);
            if (exists) {
                entry.mtime = mtime;
            }
            return true;
        }
    }

    m_Entries.push_back(Entry{std::move(path), std::move(callback), mtime, 0.0f});
    if (!exists) {
        EVA_LOG_WARN("FileWatcher: 监视的文件当前不存在，等它出现 {}", m_Entries.back().path);
    }
    return true;
}

void FileWatcher::Unwatch(std::string_view path) {
    const auto it = std::find_if(m_Entries.begin(), m_Entries.end(),
                                 [path](const Entry& e) { return e.path == path; });
    if (it != m_Entries.end()) {
        m_Entries.erase(it);
    }
}

void FileWatcher::Clear() noexcept {
    m_Entries.clear();
    m_Accumulator = 0.0f;
}

bool FileWatcher::IsWatching(std::string_view path) const {
    return std::any_of(m_Entries.begin(), m_Entries.end(),
                       [path](const Entry& e) { return e.path == path; });
}

usize FileWatcher::Poll(float deltaSeconds) {
    // 冷却按真实帧间隔走，不受轮询间隔影响。
    for (Entry& entry : m_Entries) {
        if (entry.cooldown > 0.0f) {
            entry.cooldown = std::max(0.0f, entry.cooldown - deltaSeconds);
        }
    }

    m_Accumulator += deltaSeconds;
    if (m_Accumulator < m_PollInterval) {
        return 0;
    }
    // 减去而不是清零：帧间隔抖动时不会把"多出来的时间"算丢。
    // 一次只检查一轮（不是 loop 追帧）：文件监视延迟几帧无所谓，
    // 而追帧会在长时间卡顿后连续 stat 好几十次。
    m_Accumulator -= m_PollInterval;
    if (m_Accumulator > m_PollInterval) {
        m_Accumulator = m_PollInterval; // 卡顿后不攒下几十轮
    }

    return CheckAll();
}

usize FileWatcher::PollNow() {
    for (Entry& entry : m_Entries) {
        entry.cooldown = 0.0f;
    }
    return CheckAll();
}

usize FileWatcher::CheckAll() {
    usize fired = 0;

    for (Entry& entry : m_Entries) {
        std::filesystem::file_time_type mtime{};
        if (!ReadMtime(entry.path, &mtime)) {
            continue; // 暂时读不到（文件正在被写、被删）：这次当没变化
        }

        if (mtime == entry.mtime) {
            continue;
        }

        if (entry.cooldown > 0.0f) {
            // 冷却中：**不更新**时间戳，等冷却结束再比一次。
            // 这样延迟触发时拿到的是最后一次写入的内容，而不是中间那次。
            continue;
        }

        entry.mtime = mtime;
        entry.cooldown = m_Debounce;

        // 先拷一份再调用：回调里很可能 Unwatch / Clear（比如资源已卸载），
        // 那样 entry 就悬空了。
        const Callback callback = entry.callback;
        const std::string path = entry.path;
        if (callback) {
            callback(path);
        }
        ++fired;
    }

    return fired;
}

} // namespace eva
