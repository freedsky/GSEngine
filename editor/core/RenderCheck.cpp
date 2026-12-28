#include "editor/core/RenderCheck.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

namespace gs::editor {

u64 HashPixels(const std::vector<u8>& rgba) noexcept {
    // FNV-1a 64-bit：offset basis 14695981039346656037，prime 1099511628211。
    u64 hash = 14695981039346656037ULL;
    for (const u8 byte : rgba) {
        hash ^= static_cast<u64>(byte);
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::string FormatHash(u64 hash) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out(16, '0');
    for (int i = 0; i < 16; ++i) {
        out[15 - i] = kHex[(hash >> (i * 4)) & 0xFULL];
    }
    return out;
}

bool WriteBmp(const std::string& path, int width, int height, const std::vector<u8>& rgba) {
    if (width <= 0 || height <= 0) {
        return false;
    }
    const std::size_t expected = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;
    if (rgba.size() != expected) {
        return false;
    }
    const std::uint32_t pixelBytes = static_cast<std::uint32_t>(expected);
    const std::uint32_t headerBytes = 14u + 40u;
    const std::uint32_t fileBytes = headerBytes + pixelBytes;

    u8 header[54]{};
    // BITMAPFILEHEADER（14B）
    header[0] = 'B';
    header[1] = 'M';
    std::uint32_t v32 = fileBytes;
    std::memcpy(header + 2, &v32, 4);
    v32 = 0; // bfReserved1/2
    std::memcpy(header + 6, &v32, 4);
    v32 = headerBytes; // bfOffBits
    std::memcpy(header + 10, &v32, 4);
    // BITMAPINFOHEADER（40B）
    v32 = 40u;
    std::memcpy(header + 14, &v32, 4);
    std::int32_t s32 = width;
    std::memcpy(header + 18, &s32, 4);
    s32 = height; // 正数 = 自底向上行序
    std::memcpy(header + 22, &s32, 4);
    std::uint16_t v16 = 1; // planes
    std::memcpy(header + 26, &v16, 2);
    v16 = 32; // bpp
    std::memcpy(header + 28, &v16, 2);
    v32 = 0; // BI_RGB
    std::memcpy(header + 30, &v32, 4);
    v32 = pixelBytes;
    std::memcpy(header + 34, &v32, 4);
    v32 = 2835; // 72 DPI 近似（像素/米）
    std::memcpy(header + 38, &v32, 4);
    std::memcpy(header + 42, &v32, 4);
    v32 = 0; // clrUsed / clrImportant
    std::memcpy(header + 46, &v32, 4);
    std::memcpy(header + 50, &v32, 4);

    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        return false;
    }
    file.write(reinterpret_cast<const char*>(header), sizeof(header));
    const std::size_t rowBytes = static_cast<std::size_t>(width) * 4u;
    std::vector<u8> row(rowBytes);
    for (int y = height - 1; y >= 0; --y) {
        const u8* src = rgba.data() + rowBytes * static_cast<std::size_t>(y);
        for (int x = 0; x < width; ++x) {
            row[static_cast<std::size_t>(x) * 4u + 0u] = src[static_cast<std::size_t>(x) * 4u + 2u];
            row[static_cast<std::size_t>(x) * 4u + 1u] = src[static_cast<std::size_t>(x) * 4u + 1u];
            row[static_cast<std::size_t>(x) * 4u + 2u] = src[static_cast<std::size_t>(x) * 4u + 0u];
            row[static_cast<std::size_t>(x) * 4u + 3u] = src[static_cast<std::size_t>(x) * 4u + 3u];
        }
        file.write(reinterpret_cast<const char*>(row.data()), static_cast<std::streamsize>(rowBytes));
        if (!file) {
            return false;
        }
    }
    return file.good();
}

} // namespace gs::editor
