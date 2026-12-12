#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "framework/tilemap/Tilemap.h"

namespace eva {

// Tiled 地图加载结果。
//
// 刻意分成"致命 error"和"可容忍 warnings"两级：
//   - error  ：地图不能用（文件读不到、不是固定尺寸、图块层数据是 base64、数据长度对不上）
//   - warning：能用但与预期不符（有图块带翻转标志被忽略、有 gid 找不到图块集、
//              未知图层类型被跳过、tileset 带 margin/spacing）
//
// 为什么不分级不行：地图少画一个装饰层不该让整张图加载失败（warning），
// 但"数据格式不支持"也绝不能静默跳过——那会画出一张空白地图，而空白地图
// 看起来和"图层全填 0"一模一样，排查方向会完全错。
struct TiledLoadReport {
    bool ok = false;
    std::string error;
    std::vector<std::string> warnings;
};

// Tiled JSON（.tmj）加载器。
//
// 只支持 **CSV 格式的图块层数据**（Tiled 导出时 Tile Layer Format 选 CSV，
// 导出成数字数组）。base64 / base64+zlib 需要解码器与解压库，
// 为一个能靠导出设置解决的问题拖进依赖不值得；遇到时会明确报错并指出改哪里。
//
// 路径约定：一律相对 assets/（"maps/town.tmj"），与 TextureAtlas / DataTable 一致。
// 外部 tileset 的 source 相对**地图文件**解析，这是 Tiled 的规则。
class TiledJsonLoader {
public:
    // 读文件并解析。失败时 out 保持原样（调用方可以继续用旧地图）。
    [[nodiscard]] static TiledLoadReport LoadFile(std::string_view path, Tilemap& out);

    // 直接解析文本：单测不落盘，也方便以后从网络/存档里读地图。
    // sourceName 只用于错误信息与外部 tileset 的相对路径解析，可以是空串。
    [[nodiscard]] static TiledLoadReport LoadText(std::string_view json,
                                                  std::string_view sourceName, Tilemap& out);
};

} // namespace eva
