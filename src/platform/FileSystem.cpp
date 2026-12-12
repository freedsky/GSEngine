#include "platform/FileSystem.h"

#include "core/Log.h"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace eva {
namespace {

namespace fs = std::filesystem;

// std::filesystem::path 接受 string_view 的构造函数在标准里是模板，
// 各实现细节略有差异；先转 std::string 最稳，路径都很短，开销可忽略。
fs::path ToPath(std::string_view path) {
    return fs::path(std::string(path));
}

} // namespace

std::optional<std::string> FileSystem::ReadText(std::string_view path) {
    std::ifstream file(ToPath(path), std::ios::binary);
    if (!file) {
        EVA_LOG_ERROR("打开文件失败: {}", path);
        return std::nullopt;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    if (size < 0) {
        EVA_LOG_ERROR("读取文件大小失败: {}", path);
        return std::nullopt;
    }
    file.seekg(0, std::ios::beg);

    std::string data;
    data.resize(static_cast<std::size_t>(size));

    if (size > 0) {
        file.read(data.data(), static_cast<std::streamsize>(size));
        if (!file) {
            EVA_LOG_ERROR("读取文件失败: {}", path);
            return std::nullopt;
        }
    }

    return data;
}

std::optional<std::vector<u8>> FileSystem::ReadBinary(std::string_view path) {
    std::ifstream file(ToPath(path), std::ios::binary);
    if (!file) {
        EVA_LOG_ERROR("打开文件失败: {}", path);
        return std::nullopt;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    if (size < 0) {
        EVA_LOG_ERROR("读取文件大小失败: {}", path);
        return std::nullopt;
    }
    file.seekg(0, std::ios::beg);

    std::vector<u8> data(static_cast<std::size_t>(size));

    if (size > 0) {
        file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
        if (!file) {
            EVA_LOG_ERROR("读取文件失败: {}", path);
            return std::nullopt;
        }
    }

    return data;
}

bool FileSystem::Exists(std::string_view path) {
    std::error_code error;
    const bool exists = fs::exists(ToPath(path), error);
    // 查询本身失败（权限、路径非法）也当作不存在，避免把错误码漏给上层。
    return !error && exists;
}

std::optional<i64> FileSystem::LastWriteTime(std::string_view path) {
    std::error_code error;
    const fs::file_time_type fileTime = fs::last_write_time(ToPath(path), error);
    if (error) {
        EVA_LOG_WARN("查询修改时间失败: {} ({})", path, error.message());
        return std::nullopt;
    }

    // file_clock 的纪元与 system_clock 不同，必须显式转换。
    const auto systemTime = std::chrono::clock_cast<std::chrono::system_clock>(fileTime);
    const auto seconds =
        std::chrono::duration_cast<std::chrono::seconds>(systemTime.time_since_epoch());
    return static_cast<i64>(seconds.count());
}

} // namespace eva
