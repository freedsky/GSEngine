#include "assets/loaders/StbImageLoader.h"

#include "core/Log.h"
#include "platform/FileSystem.h"

// 整个工程只能有一处定义 STB_IMAGE_IMPLEMENTATION，
// 否则会出现重复符号（stbi_* 的函数体）。
#define STB_IMAGE_IMPLEMENTATION
#include <stb/stb_image.h>

#include <cstddef>
#include <limits>
#include <memory>
#include <mutex>

namespace eva {
namespace {

void ConfigureStbOnce() {
    static std::once_flag once;
    std::call_once(once, [] {
        // 与 Image 的"左上原点、y 向下"保持一致。
        // 显式设置而不是依赖默认值：这是设计决定，不是遗漏。
        stbi_set_flip_vertically_on_load(0);
    });
}

// stb 返回的是 malloc 出来的裸指针，必须用 stbi_image_free 释放。
// 用 unique_ptr 包一层，避免中途 return 时泄漏。
struct StbiDeleter {
    void operator()(stbi_uc* data) const noexcept {
        if (data != nullptr) {
            stbi_image_free(data);
        }
    }
};

using StbiImage = std::unique_ptr<stbi_uc, StbiDeleter>;

} // namespace

std::optional<Image> LoadImage(std::string_view path, int desiredChannels) {
    ConfigureStbOnce();

    if (desiredChannels < 1 || desiredChannels > 4) {
        EVA_LOG_WARN("LoadImage: desiredChannels={} 非法（应为 1-4），按 4 处理", desiredChannels);
        desiredChannels = 4;
    }

    const auto bytes = FileSystem::ReadBinary(path);
    if (!bytes) {
        // ReadBinary 已经记录了具体路径与失败原因，这里不重复刷屏。
        return std::nullopt;
    }

    if (bytes->size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        EVA_LOG_ERROR("图片文件过大: {} ({} 字节)", path, bytes->size());
        return std::nullopt;
    }

    int width = 0;
    int height = 0;
    int channels = 0;

    StbiImage data(stbi_load_from_memory(
        bytes->data(),
        static_cast<int>(bytes->size()),
        &width,
        &height,
        &channels,
        desiredChannels));

    if (!data) {
        const char* reason = stbi_failure_reason();
        EVA_LOG_ERROR("图片解码失败: {} ({})", path,
                      reason != nullptr ? reason : "unknown");
        return std::nullopt;
    }

    Image image;
    image.width = width;
    image.height = height;
    // stb 的 channels 是文件原始通道数；这里我们始终请求了 1-4 的明确值，
    // 所以 Image 的通道数就是 desiredChannels。
    image.channels = desiredChannels;

    const std::size_t pixelCount =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    const std::size_t byteCount =
        pixelCount * static_cast<std::size_t>(image.channels);

    image.pixels.assign(data.get(), data.get() + byteCount);
    return image;
}

} // namespace eva
