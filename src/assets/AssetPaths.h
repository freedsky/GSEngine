#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace gs {

// 资源根目录定位与路径拼接。
//
// 查找优先级：
//   1. 环境变量 GS_ASSETS（开发/CI 可指向任意目录）
//   2. 从当前工作目录向上最多 5 层，找到包含有效 assets/（含 shaders / scenes / data
//      之一）的目录；若只有残缺的空壳 assets/，跳过它继续向上找，全都没有时才退回第一个
//
// 关于"当前工作目录"而不是"exe 目录"：
//   C++ 标准没有获取可执行文件路径的接口，而 assets 层不允许直接调 SDL/Win32。
//   在 VS 里运行时工作目录是工程根，双击 exe 时是 exe 所在目录——两种场景都能
//   向上找到 assets/。若工作目录被改到别处，用 GS_ASSETS 覆盖即可。
//
// 结果只解析一次并缓存；SetRootForTests 可以覆盖或强制重新探测。
class AssetPaths {
public:
    // 返回 assets 目录的路径（统一用 '/' 分隔）。
    // 找不到时返回 nullopt，并记录一次错误日志（不会重复刷屏）。
    [[nodiscard]] static std::optional<std::string> AssetsRoot();

    // 把相对路径拼到 assets 根下，例如 "textures/player.png"。
    // 根目录不可用时返回空字符串；调用方用 empty() 判断。
    [[nodiscard]] static std::string PathOf(std::string_view relative);

    // 测试专用：直接指定根目录；传空字符串清除覆盖并重新自动探测。
    static void SetRootForTests(std::string root);
};

} // namespace gs
