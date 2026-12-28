#pragma once

#include <optional>
#include <string_view>

#include "assets/Image.h"

namespace gs {

// 用 stb_image 解码图片到 CPU 侧的 Image。
//
// 支持 stb_image 覆盖的格式：PNG / JPG / BMP / TGA / GIF / PSD / HDR / PNM。
// path 可以是绝对路径（通常来自 AssetPaths::PathOf），也可以是相对当前目录的路径。
//
// desiredChannels：
//   1/2/3/4 = 输出该通道数
//   默认 4（RGBA）：纹理上传统一用 RGBA，上层不必处理通道分支。
//   注意：本版 stb 要求 req_comp ∈ [1,4]；传 0 或越界会记录警告并按 4 处理。
//
// 失败返回 nullopt 并记录错误日志；不抛异常。
// 实现内部通过 FileSystem::ReadBinary 读文件，因此支持非 ASCII 路径
//（stbi_load 直接传路径时，在 Windows 上打不开中文路径）。
//
// 线程安全：解码本身无共享状态，可在任意线程并发调用；
// 全局的 flip 设置通过 call_once 初始化一次。
[[nodiscard]] std::optional<Image> LoadImage(std::string_view path,
                                             int desiredChannels = 4);

// 从内存里的编码字节解码图片（glTF 内嵌贴图 / data URI 用）。
// 与 LoadImage 走同一条 stb 解码路径，输出通道数与像素布局完全一致。
// 失败返回 nullopt 并记录错误日志（label 用于日志定位来源）。
[[nodiscard]] std::optional<Image> LoadImageFromMemory(const u8* data, std::size_t size,
                                                       int desiredChannels = 4,
                                                       std::string_view label = "memory");

// M17.4：读取 16bit 灰度 PNG 高度图（输出单通道 u16，保持原始 0..65535）。
// 文件不是 16bit 图像时记录错误并返回 nullopt；中文路径同样走 FileSystem::ReadBinary。
[[nodiscard]] std::optional<Image16Gray> LoadImage16Gray(std::string_view path);
[[nodiscard]] std::optional<Image16Gray> LoadImage16GrayFromMemory(
    const u8* data, std::size_t size, std::string_view label = "memory");

} // namespace gs
