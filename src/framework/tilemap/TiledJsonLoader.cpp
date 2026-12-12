#include "framework/tilemap/TiledJsonLoader.h"

#include <cstddef>
#include <exception>
#include <format>
#include <nlohmann/json.hpp>
#include <set>
#include <utility>
#include <vector>

#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "platform/FileSystem.h"

namespace eva {
namespace {

using Json = nlohmann::json;

// 翻转/对角标志位。与 Tileset.h 里的常量保持一致（那里是对外语义，这里是掩码）。
constexpr u32 kFlipMask = kGidFlipHorizontal | kGidFlipVertical | kGidFlipDiagonal;

// "maps/town.tmj" → "maps"；没有目录时返回空串。
std::string DirOf(std::string_view path) {
    const usize slash = path.find_last_of('/');
    if (slash == std::string_view::npos) {
        return {};
    }
    return std::string(path.substr(0, slash));
}

std::string JoinPath(std::string_view dir, std::string_view name) {
    if (dir.empty()) {
        return std::string(name);
    }
    return std::format("{}/{}", dir, name);
}

// "maps/../textures/x.png" → "textures/x.png"。
//
// 为什么必须做：Tiled 里图片路径是相对地图文件写的，所以 town.tmj 里必然是
// "../textures/xxx.png"。不化简的话 ResourceManager 会把它和别处加载的
// "textures/xxx.png" 当成两个键——同一张图解码两次、占两份显存，
// 而且"为什么这张图加载了两次"从日志里看不出原因。
std::string NormalizePath(std::string_view path) {
    std::vector<std::string_view> parts;
    usize start = 0;
    for (;;) {
        const usize slash = path.find('/', start);
        const usize end = (slash == std::string_view::npos) ? path.size() : slash;
        const std::string_view part = path.substr(start, end - start);

        if (part == "..") {
            if (!parts.empty()) {
                parts.pop_back();
            }
        } else if (!part.empty() && part != ".") {
            parts.push_back(part);
        }

        if (slash == std::string_view::npos) {
            break;
        }
        start = slash + 1;
    }

    std::string result;
    for (usize i = 0; i < parts.size(); ++i) {
        if (i > 0) {
            result.push_back('/');
        }
        result.append(parts[i]);
    }
    return result;
}

// Tiled 的属性 value 可以是 string / int / float / bool 四种类型，
// 统一转成字符串存（MapObject::properties 是 string→string）。
std::string ValueToString(const Json& value) {
    if (value.is_string()) {
        return value.get<std::string>();
    }
    if (value.is_boolean()) {
        return value.get<bool>() ? "true" : "false";
    }
    if (value.is_number_unsigned()) {
        return std::to_string(value.get<u64>());
    }
    if (value.is_number_integer()) {
        return std::to_string(value.get<i64>());
    }
    if (value.is_number_float()) {
        return std::format("{:.6g}", value.get<double>());
    }
    return {};
}

// 解析一个图块集对象：可能来自地图里内嵌的 tilesets[i]，也可能来自外部 .tsj 的根对象。
// dir 是该定义的所在目录（相对 assets），用来把 image 拼成"相对 assets"的路径。
// 返回 false 表示已有致命错误（报告里已写）。
bool ParseTileset(const Json& j, std::string_view dir, Tilemap& map, TiledLoadReport& report) {
    if (!j.is_object()) {
        report.error = "tileset 不是对象";
        return false;
    }

    Tileset tileset;
    tileset.name = j.value("name", std::string{});
    tileset.firstGid = j.value("firstgid", 1u);
    tileset.tileWidth = j.value("tilewidth", 16);
    tileset.tileHeight = j.value("tileheight", 16);
    tileset.columns = j.value("columns", 0);
    tileset.tileCount = j.value("tilecount", 0);
    tileset.imageSize.width = j.value("imagewidth", 0);
    tileset.imageSize.height = j.value("imageheight", 0);

    const std::string image = j.value("image", std::string{});
    if (image.empty()) {
        report.error = std::format("tileset \"{}\" 没有 image 字段（图块集只能来自图片）", tileset.name);
        return false;
    }
    // Tiled 里 image 相对 .tmj/.tsj 所在目录。归一化成"相对 assets"后，
    // 渲染层可以直接 AssetPaths::PathOf(ts.image)，也才能和别处的同一张图命中同一份纹理。
    tileset.image = NormalizePath(JoinPath(dir, image));

    if (tileset.tileWidth <= 0 || tileset.tileHeight <= 0) {
        report.error = std::format("tileset \"{}\" 的 tilewidth/tileheight 非正数", tileset.name);
        return false;
    }

    // columns 缺失时从图片宽推（Tiled 一定会写，但手写的地图可能没有）。
    if (tileset.columns <= 0) {
        if (tileset.imageSize.width > 0) {
            tileset.columns = tileset.imageSize.width / tileset.tileWidth;
        }
    }
    if (tileset.columns <= 0) {
        report.error = std::format(
            "tileset \"{}\" 没有 columns，且无法从 imagewidth/tilewidth 推出（UV 无从计算）",
            tileset.name);
        return false;
    }

    // 有 margin/spacing 时 UV 会整体偏移。Tileset::UvOf 只按 columns×rows 均分，
    // 所以这里必须警告——否则地图会"每格错一点"，越往右越明显。
    const int margin = j.value("margin", 0);
    const int spacing = j.value("spacing", 0);
    if (margin != 0 || spacing != 0) {
        report.warnings.push_back(std::format(
            "tileset \"{}\" 带 margin={} spacing={}，当前 UV 计算不支持（图块会错位）；"
            "请在 Tiled 里导出无间距图集",
            tileset.name, margin, spacing));
    }

    map.AddTileset(std::move(tileset));
    return true;
}

} // namespace

namespace {

// 真正的解析实现。公开入口 LoadText 只是它的异常护栏（见下方）。
TiledLoadReport ParseMapText(std::string_view json, std::string_view sourceName, Tilemap& out) {
    TiledLoadReport report;
    const std::string where = sourceName.empty() ? std::string("(内存)") : std::string(sourceName);

    // 失败收口：写 error + 打日志，out 保持原样（调用方可以继续用旧地图）。
    const auto fail = [&report, &where](std::string reason) {
        report.ok = false;
        report.error = std::move(reason);
        EVA_LOG_ERROR("[tiled] {}: {}", where, report.error);
        return report;
    };

    Json root = Json::parse(json, nullptr, false);
    if (root.is_discarded()) {
        return fail("JSON 语法错误");
    }
    if (!root.is_object()) {
        return fail("根不是对象（.tmj 的顶层应是一个 map 对象）");
    }

    if (root.value("infinite", false)) {
        return fail("不支持无限地图（Tiled 导出时把地图尺寸设为固定，不要勾选 Infinite）");
    }

    const std::string orientation = root.value("orientation", std::string{"orthogonal"});
    if (orientation != "orthogonal") {
        // 等距 / 六边形地图的坐标换算与正交完全不同，凑合用只会得到错位的一切。
        return fail(std::format("不支持的朝向 \"{}\"（只支持 orthogonal）", orientation));
    }

    const i32 width = root.value("width", 0);
    const i32 height = root.value("height", 0);
    const i32 tileWidth = root.value("tilewidth", 0);
    const i32 tileHeight = root.value("tileheight", 0);
    if (width <= 0 || height <= 0) {
        return fail(std::format("地图宽高缺失或非正数（{}x{}）", width, height));
    }
    if (tileWidth <= 0 || tileHeight <= 0) {
        return fail(std::format("tilewidth/tileheight 缺失或非正数（{}x{}）", tileWidth, tileHeight));
    }

    // 先在局部对象上构建，全部成功才交给 out —— 中途失败不会留下半张地图。
    Tilemap map;
    map.SetSize(width, height, tileWidth, tileHeight);

    // ---- 图块集（必须在图层之前：图层要靠它判断 gid 是否存在）----
    if (root.contains("tilesets")) {
        const Json& sets = root["tilesets"];
        if (!sets.is_array()) {
            return fail("tilesets 不是数组");
        }
        for (const Json& entry : sets) {
            if (!entry.is_object()) {
                return fail("tilesets 里有非对象项");
            }

            if (entry.contains("source")) {
                // 外部 .tsj：路径相对地图文件，这是 Tiled 的规则。
                const std::string source = entry.value("source", std::string{});
                if (source.empty()) {
                    return fail("tileset 的 source 是空串");
                }
                const std::string rel = JoinPath(DirOf(sourceName), source);
                const auto text = FileSystem::ReadText(AssetPaths::PathOf(rel));
                if (!text) {
                    return fail(std::format("读取外部图块集失败: {}", rel));
                }
                Json tsJson = Json::parse(*text, nullptr, false);
                if (tsJson.is_discarded()) {
                    return fail(std::format("外部图块集 JSON 语法错误: {}", rel));
                }
                if (!ParseTileset(tsJson, DirOf(rel), map, report)) {
                    return fail(report.error);
                }
            } else {
                if (!ParseTileset(entry, DirOf(sourceName), map, report)) {
                    return fail(report.error);
                }
            }
        }
    }

    if (map.Tilesets().empty()) {
        report.warnings.push_back("地图没有任何图块集：所有图块都会画不出来");
    }

    // ---- 图层 ----
    if (!root.contains("layers") || !root["layers"].is_array()) {
        return fail("layers 缺失或不是数组");
    }

    for (const Json& layer : root["layers"]) {
        if (!layer.is_object()) {
            report.warnings.push_back("layers 里有非对象项，已跳过");
            continue;
        }

        const std::string name = layer.value("name", std::string{});
        const std::string type = layer.value("type", std::string{});

        if (type == "tilelayer") {
            const i32 layerWidth = layer.value("width", 0);
            const i32 layerHeight = layer.value("height", 0);
            if (layerWidth != width || layerHeight != height) {
                return fail(std::format("图块层 \"{}\" 尺寸 {}x{} 与地图 {}x{} 不一致", name,
                                        layerWidth, layerHeight, width, height));
            }

            if (!layer.contains("data")) {
                return fail(std::format("图块层 \"{}\" 没有 data", name));
            }
            const Json& data = layer["data"];
            if (!data.is_array()) {
                // 这是最值得写清楚的一条：Tiled 默认导出 base64+zlib，
                // 用户不知道要改设置，而错误的默认表现是"打开地图一片空白"。
                const char* actual = data.is_string() ? "字符串（base64/zlib 压缩）" : "非数组";
                return fail(std::format(
                    "图块层 \"{}\" 的 data 是{}。本加载器只支持 CSV：请在 Tiled 里"
                    "（地图属性 → Tile Layer Format）改为 CSV 后重新导出。",
                    name, actual));
            }

            const usize expected = static_cast<usize>(width) * static_cast<usize>(height);
            if (data.size() != expected) {
                return fail(std::format("图块层 \"{}\" 的 data 有 {} 个元素，应为 {}（{}x{}）",
                                        name, data.size(), expected, width, height));
            }

            TileLayer& target = map.AddLayer(name);
            target.visible = layer.value("visible", true);
            target.opacity = layer.value("opacity", 1.0f);

            usize flipped = 0;
            std::set<u32> unknown;  // 找不到图块集的 gid

            for (usize i = 0; i < expected; ++i) {
                const Json& cell = data[i];
                u64 raw = 0;
                if (cell.is_number_unsigned()) {
                    raw = cell.get<u64>();
                } else if (cell.is_number_integer()) {
                    const i64 signedValue = cell.get<i64>();
                    if (signedValue < 0) {
                        return fail(std::format("图块层 \"{}\" 第 {} 个元素是负数 gid", name, i));
                    }
                    raw = static_cast<u64>(signedValue);
                } else {
                    return fail(std::format("图块层 \"{}\" 第 {} 个元素不是整数", name, i));
                }

                if ((raw & kFlipMask) != 0) {
                    ++flipped;
                }
                const u32 gid = StripGidFlags(static_cast<u32>(raw));
                target.gids[i] = gid;

                if (gid != 0 && !map.Tilesets().empty() && map.TilesetOf(gid) == nullptr) {
                    unknown.insert(gid);
                }
            }

            if (flipped > 0) {
                // 垂直切片不需要旋转/翻转。丢弃标志而不是保留，是为了让 gid 能直接
                // 当编号用；代价是画出来的朝向可能与 Tiled 里预览的不同，所以要报出来。
                report.warnings.push_back(std::format(
                    "图块层 \"{}\" 有 {} 个图块带翻转标志，已忽略（暂不支持翻转）", name, flipped));
            }
            if (!unknown.empty()) {
                std::string samples;
                int shown = 0;
                for (u32 gid : unknown) {
                    if (shown == 5) {
                        samples += " …";
                        break;
                    }
                    samples += std::format("{}{}", (shown == 0) ? "" : ", ", gid);
                    ++shown;
                }
                report.warnings.push_back(std::format(
                    "图块层 \"{}\" 有 {} 种 gid 找不到图块集: {}（检查 tileset 的 firstgid/tilecount）",
                    name, unknown.size(), samples));
            }
        } else if (type == "objectgroup") {
            if (!layer.contains("objects") || !layer["objects"].is_array()) {
                report.warnings.push_back(std::format("对象层 \"{}\" 没有 objects，已跳过", name));
                continue;
            }
            for (const Json& entry : layer["objects"]) {
                if (!entry.is_object()) {
                    report.warnings.push_back(std::format("对象层 \"{}\" 里有非对象项，已跳过", name));
                    continue;
                }

                MapObject object;
                object.name = entry.value("name", std::string{});
                // Tiled 1.9 把 type 改名成 class。两个都认，否则老地图的传送点会全部丢失类型。
                object.type = entry.value("type", std::string{});
                if (object.type.empty()) {
                    object.type = entry.value("class", std::string{});
                }
                object.bounds.x = entry.value("x", 0.0f);
                object.bounds.y = entry.value("y", 0.0f);
                object.bounds.width = entry.value("width", 0.0f);
                object.bounds.height = entry.value("height", 0.0f);

                if (entry.contains("properties") && entry["properties"].is_array()) {
                    for (const Json& property : entry["properties"]) {
                        if (!property.is_object()) {
                            continue;
                        }
                        const std::string key = property.value("name", std::string{});
                        if (key.empty() || !property.contains("value")) {
                            continue;
                        }
                        object.properties[key] = ValueToString(property["value"]);
                    }
                }

                map.AddObject(std::move(object));
            }
        } else if (type == "imagelayer") {
            report.warnings.push_back(
                std::format("图层 \"{}\" 是图片层（imagelayer），当前不支持，已跳过", name));
        } else if (type == "group") {
            report.warnings.push_back(
                std::format("图层 \"{}\" 是组（group），当前不支持嵌套，已跳过", name));
        } else {
            report.warnings.push_back(std::format("未知图层类型 \"{}\"，已跳过", type));
        }

        // Tiled 的图层可以整体偏移。忽略它会让所有内容偏移几个像素，
        // 而"偏一点"比"完全错"更难发现，所以必须警告。
        const float offsetX = layer.value("offsetx", 0.0f);
        const float offsetY = layer.value("offsety", 0.0f);
        if (offsetX != 0.0f || offsetY != 0.0f) {
            report.warnings.push_back(std::format("图层 \"{}\" 有偏移 ({}, {})，当前忽略", name,
                                                  offsetX, offsetY));
        }
    }

    if (map.Layers().empty()) {
        return fail("地图没有任何图块层");
    }

    if (map.FindLayer(Tilemap::kCollisionLayer) == nullptr) {
        report.warnings.push_back(std::format(
            "没有 \"{}\" 层：整张地图都会是可走的（如果这不是本意，检查图层名）",
            Tilemap::kCollisionLayer));
    }

    out = std::move(map);
    report.ok = true;

    for (const std::string& warning : report.warnings) {
        EVA_LOG_WARN("[tiled] {}: {}", where, warning);
    }
    EVA_LOG_INFO("[tiled] 地图 {}: {}x{} 格（{}x{}px）| 图层 {} | 对象 {} | 图块集 {}", where,
                 width, height, width * tileWidth, height * tileHeight, out.Layers().size(),
                 out.Objects().size(), out.Tilesets().size());
    return report;
}

} // namespace

TiledLoadReport TiledJsonLoader::LoadText(std::string_view json, std::string_view sourceName,
                                          Tilemap& out) {
    // 为什么要这层 try：
    //   nlohmann 的 value<T>() 在字段类型不符时会**抛** type_error，而工程约定对外不抛异常。
    //   更糟的是异常一旦逃出 main 就会直接终止进程——表现是"打开某张地图就闪退"，
    //   而不是一条能读的错误。地图是手写/工具导出的数据，把 "x" 写成 "abc" 这种错很常见。
    //   所以在这里统一收口成 error，让上层只看到"加载失败"。
    try {
        return ParseMapText(json, sourceName, out);
    } catch (const std::exception& e) {
        TiledLoadReport report;
        const std::string where =
            sourceName.empty() ? std::string("(内存)") : std::string(sourceName);
        report.error = std::format("地图数据格式错误（字段类型不符？）: {}", e.what());
        EVA_LOG_ERROR("[tiled] {}: {}", where, report.error);
        return report;
    }
}

TiledLoadReport TiledJsonLoader::LoadFile(std::string_view path, Tilemap& out) {
    const auto text = FileSystem::ReadText(AssetPaths::PathOf(path));
    if (!text) {
        TiledLoadReport report;
        // ReadText 已经打了"打开文件失败"，这里补"哪个地图"这层上下文。
        report.error = std::format("读取地图文件失败: {}", path);
        EVA_LOG_ERROR("[tiled] {}", report.error);
        return report;
    }
    return LoadText(*text, path, out);
}

} // namespace eva
