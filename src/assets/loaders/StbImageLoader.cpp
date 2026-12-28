#include "assets/loaders/StbImageLoader.h"

#include "core/Log.h"
#include "platform/FileSystem.h"

// 整个工程只能有一处定义 STB_IMAGE_IMPLEMENTATION，
// 否则会出现重复符号（stbi_* 的函数体）。
#define STB_IMAGE_IMPLEMENTATION
#include <stb/stb_image.h>

#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>

namespace gs {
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

struct Stbi16Deleter {
    void operator()(stbi_us* data) const noexcept {
        if (data != nullptr) {
            stbi_image_free(data);
        }
    }
};

using StbiImage16 = std::unique_ptr<stbi_us, Stbi16Deleter>;

} // namespace

std::optional<Image> LoadImage(std::string_view path, int desiredChannels) {
    ConfigureStbOnce();

    if (desiredChannels < 1 || desiredChannels > 4) {
        GS_LOG_WARN("LoadImage: desiredChannels={} 非法（应为 1-4），按 4 处理", desiredChannels);
        desiredChannels = 4;
    }

    const auto bytes = FileSystem::ReadBinary(path);
    if (!bytes) {
        // ReadBinary 已经记录了具体路径与失败原因，这里不重复刷屏。
        return std::nullopt;
    }

    if (bytes->size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        GS_LOG_ERROR("图片文件过大: {} ({} 字节)", path, bytes->size());
        return std::nullopt;
    }

    auto image = LoadImageFromMemory(bytes->data(), bytes->size(), desiredChannels, path);
    return image;
}

std::optional<Image> LoadImageFromMemory(const u8* data, std::size_t size, int desiredChannels,
                                         std::string_view label) {
    ConfigureStbOnce();

    if (desiredChannels < 1 || desiredChannels > 4) {
        GS_LOG_WARN("LoadImageFromMemory: desiredChannels={} 非法（应为 1-4），按 4 处理",
                    desiredChannels);
        desiredChannels = 4;
    }
    if (data == nullptr || size == 0) {
        GS_LOG_ERROR("图片内存数据为空: {}", label);
        return std::nullopt;
    }
    if (size > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        GS_LOG_ERROR("图片内存数据过大: {} ({} 字节)", label, size);
        return std::nullopt;
    }

    int width = 0;
    int height = 0;
    int channels = 0;

    StbiImage decoded(stbi_load_from_memory(
        data,
        static_cast<int>(size),
        &width,
        &height,
        &channels,
        desiredChannels));

    if (!decoded) {
        const char* reason = stbi_failure_reason();
        GS_LOG_ERROR("图片解码失败: {} ({})", label,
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

    image.pixels.assign(decoded.get(), decoded.get() + byteCount);
    return image;
}

std::optional<Image16Gray> LoadImage16Gray(std::string_view path) {
    ConfigureStbOnce();
    const auto bytes = FileSystem::ReadBinary(path);
    if (!bytes) {
        return std::nullopt;
    }
    return LoadImage16GrayFromMemory(bytes->data(), bytes->size(), path);
}

std::optional<Image16Gray> LoadImage16GrayFromMemory(const u8* data, std::size_t size,
                                                     std::string_view label) {
    ConfigureStbOnce();
    if (data == nullptr || size == 0) {
        GS_LOG_ERROR("16bit 高度图内存数据为空: {}", label);
        return std::nullopt;
    }
    if (size > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        GS_LOG_ERROR("16bit 高度图内存数据过大: {} ({})", label, size);
        return std::nullopt;
    }
    // 仅接受 PNG 16bit 灰度（color type 0）：stb 的 is_16_bit 对 16bit RGB/RGBA 或
    // 非 PNG 也会返回真，直接按灰度加载会丢通道/误判格式，这里先校验 PNG 签名与 IHDR。
    static constexpr u8 kPngSignature[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    const bool isPng = size >= 26u &&
                       std::memcmp(data, kPngSignature, sizeof(kPngSignature)) == 0 &&
                       data[12] == 'I' && data[13] == 'H' && data[14] == 'D' && data[15] == 'R';
    if (!isPng) {
        GS_LOG_ERROR("高度图解码失败: {}（要求 16bit 灰度 PNG）", label);
        return std::nullopt;
    }
    const u8 bitDepth = data[24];
    const u8 colorType = data[25];
    if (bitDepth != 16u || colorType != 0u ||
        stbi_is_16_bit_from_memory(data, static_cast<int>(size)) == 0) {
        GS_LOG_ERROR("高度图解码失败: {}（要求 16bit 灰度 PNG，实际 bitDepth={} colorType={}）",
                     label, bitDepth, colorType);
        return std::nullopt;
    }
    int width = 0;
    int height = 0;
    int channels = 0;
    StbiImage16 decoded(stbi_load_16_from_memory(data, static_cast<int>(size), &width, &height,
                                                 &channels, 1));
    if (!decoded) {
        const char* reason = stbi_failure_reason();
        GS_LOG_ERROR("16bit 高度图解码失败: {} ({})", label,
                     reason != nullptr ? reason : "unknown");
        return std::nullopt;
    }
    if (width <= 0 || height <= 0) {
        GS_LOG_ERROR("16bit 高度图尺寸非法: {} ({}x{})", label, width, height);
        return std::nullopt;
    }
    Image16Gray out;
    out.width = width;
    out.height = height;
    const std::size_t count =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    out.pixels.assign(decoded.get(), decoded.get() + count);
    return out;
}

} // namespace gs
