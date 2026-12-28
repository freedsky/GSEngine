#include "foundation/World/WorldIndex.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <utility>

#include <nlohmann/json.hpp>

#include "core/Log.h"
#include "platform/FileSystem.h"

namespace gs {
namespace {

using Json = nlohmann::json;

// XZ 坐标有限范围（±2^20 cell × 16 m ≈ ±16,777 km）：超出视为非法回落默认。
constexpr double kWorldCoordLimit =
    static_cast<double>(kWorldCellCoordLimit) * static_cast<double>(kWorldCellSize);

// 读 2 元组 [a, b]：要求恰 2 个有限数字且在合法世界坐标范围内。
bool ReadVec2(const Json& object, const char* key, glm::vec2& out) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_array() || it->size() != 2) {
        return false;
    }
    if (!(*it)[0].is_number() || !(*it)[1].is_number()) {
        return false;
    }
    const double a = (*it)[0].get<double>();
    const double b = (*it)[1].get<double>();
    if (!std::isfinite(a) || !std::isfinite(b) || std::abs(a) > kWorldCoordLimit ||
        std::abs(b) > kWorldCoordLimit) {
        return false;
    }
    out = glm::vec2{static_cast<float>(a), static_cast<float>(b)};
    return true;
}

// 读整数格坐标并钳制到 ±kWorldCellCoordLimit；非整数返回 false。
bool ReadCellInt(const Json& value, int& out, bool& clamped) {
    clamped = false;
    if (!value.is_number_integer()) {
        return false;
    }
    if (value.is_number_unsigned()) {
        const u64 raw = value.get<u64>();
        if (raw > static_cast<u64>(kWorldCellCoordLimit)) {
            out = kWorldCellCoordLimit;
            clamped = true;
        } else {
            out = static_cast<int>(raw);
        }
        return true;
    }
    const i64 raw = value.get<i64>();
    if (raw > static_cast<i64>(kWorldCellCoordLimit)) {
        out = kWorldCellCoordLimit;
        clamped = true;
    } else if (raw < -static_cast<i64>(kWorldCellCoordLimit)) {
        out = -kWorldCellCoordLimit;
        clamped = true;
    } else {
        out = static_cast<int>(raw);
    }
    return true;
}

// 包路径规范化：反斜杠 → 正斜杠；去前导 "./"。
std::string NormalizePackagePath(std::string raw) {
    for (char& ch : raw) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    while (raw.size() >= 2 && raw[0] == '.' && raw[1] == '/') {
        raw.erase(0, 2);
    }
    return raw;
}

// 拒绝空/绝对路径/盘符/URI/含 ".." 段（防越出 .world 目录）。
bool IsSafePackagePath(const std::string& path) {
    if (path.empty() || path.front() == '/' || path.find(':') != std::string::npos) {
        return false;
    }
    usize start = 0;
    while (start <= path.size()) {
        const usize slash = path.find('/', start);
        const usize end = (slash == std::string::npos) ? path.size() : slash;
        if (end - start == 2 && path[start] == '.' && path[start + 1] == '.') {
            return false;
        }
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }
    return true;
}

} // namespace

WorldCellEntry MakeWorldCellEntry(const CellCoord& coord, std::string package) {
    WorldCellEntry entry;
    entry.coord = coord;
    entry.package = package.empty() ? WorldIndex::DefaultPackagePath(coord) : std::move(package);
    entry.boundsMin = CellMinXZ(coord);
    entry.boundsMax = CellMaxXZ(coord);
    return entry;
}

std::string WorldIndex::DefaultPackagePath(const CellCoord& coord) {
    return "cells/c_" + std::to_string(coord.x) + "_" + std::to_string(coord.y) + ".gsc";
}

const WorldCellEntry* WorldIndex::Find(const CellCoord& coord) const noexcept {
    for (const auto& entry : cells) {
        if (entry.coord == coord) {
            return &entry;
        }
    }
    return nullptr;
}

std::string WorldIndex::ToJson() const {
    // 规范顺序：按 (y, x) 排序，保证同一集合两次写出逐字节一致（便于 diff / 哈希）。
    std::vector<const WorldCellEntry*> sorted;
    sorted.reserve(cells.size());
    for (const auto& entry : cells) {
        sorted.push_back(&entry);
    }
    std::sort(sorted.begin(), sorted.end(), [](const WorldCellEntry* a, const WorldCellEntry* b) {
        return a->coord < b->coord;
    });

    Json root;
    root["version"] = kVersion;
    root["cellSize"] = kWorldCellSize;
    root["name"] = name;
    Json array = Json::array();
    for (const WorldCellEntry* entry : sorted) {
        Json item;
        item["x"] = entry->coord.x;
        item["y"] = entry->coord.y;
        item["package"] =
            entry->package.empty() ? DefaultPackagePath(entry->coord) : entry->package;
        Json bbox;
        bbox["min"] = {entry->boundsMin.x, entry->boundsMin.y};
        bbox["max"] = {entry->boundsMax.x, entry->boundsMax.y};
        item["bbox"] = std::move(bbox);
        array.push_back(std::move(item));
    }
    root["cells"] = std::move(array);
    return root.dump(2) + "\n";
}

bool WorldIndex::Parse(std::string_view text, WorldIndex& out, std::string* error) {
    const auto fail = [error](std::string reason) {
        GS_LOG_ERROR("世界清单解析失败: {}", reason);
        if (error != nullptr) {
            *error = std::move(reason);
        }
        return false;
    };
    if (error != nullptr) {
        error->clear();
    }

    const std::string buffer(text);
    const Json root = Json::parse(buffer, nullptr, false);
    if (root.is_discarded()) {
        return fail("JSON 语法错误");
    }
    if (!root.is_object()) {
        return fail("根节点不是对象");
    }

    // 版本先校验：不认识就整份拒绝，绝不猜字段（与 SceneSerializer 同一规则）。
    const auto versionIt = root.find("version");
    if (versionIt == root.end() || !versionIt->is_number_integer()) {
        return fail("缺少整数 \"version\" 字段");
    }
    const i64 version = versionIt->get<i64>();
    if (version != kVersion) {
        return fail("不认识的世界清单版本 " + std::to_string(version) + "（本引擎支持 " +
                    std::to_string(kVersion) + "）");
    }

    const auto cellsIt = root.find("cells");
    if (cellsIt == root.end() || !cellsIt->is_array()) {
        return fail("缺少 \"cells\" 数组");
    }

    WorldIndex result;
    result.version = kVersion;
    result.cellSize = kWorldCellSize;

    // ---- 以下为可容错字段：非法值钳制/回落默认 + WARN，不拒载整份清单 ----
    const auto sizeIt = root.find("cellSize");
    if (sizeIt == root.end()) {
        GS_LOG_WARN("世界清单: 缺少 cellSize，按引擎常量 {:.1f} 处理", kWorldCellSize);
    } else if (!sizeIt->is_number()) {
        GS_LOG_WARN("世界清单: cellSize 不是数字，已钳制为 {:.1f}", kWorldCellSize);
    } else {
        const double parsedSize = sizeIt->get<double>();
        if (!std::isfinite(parsedSize) ||
            parsedSize != static_cast<double>(kWorldCellSize)) {
            GS_LOG_WARN("世界清单: cellSize={} 与引擎常量 {:.1f} 不一致，已钳制为 {:.1f}",
                        parsedSize, kWorldCellSize, kWorldCellSize);
        }
    }

    const auto nameIt = root.find("name");
    if (nameIt != root.end() && nameIt->is_string()) {
        result.name = nameIt->get<std::string>();
    } else if (nameIt == root.end()) {
        GS_LOG_WARN("世界清单: 缺少 name，按空名处理");
    } else {
        GS_LOG_WARN("世界清单: name 不是字符串，按空名处理");
    }

    std::unordered_set<CellCoord, CellCoordHash> seen;
    result.cells.reserve(cellsIt->size());
    for (const Json& item : *cellsIt) {
        if (!item.is_object()) {
            GS_LOG_WARN("世界清单: cells 里有一项不是对象，已跳过");
            continue;
        }
        const auto xIt = item.find("x");
        const auto yIt = item.find("y");
        int x = 0;
        int y = 0;
        bool xClamped = false;
        bool yClamped = false;
        if (xIt == item.end() || yIt == item.end() || !ReadCellInt(*xIt, x, xClamped) ||
            !ReadCellInt(*yIt, y, yClamped)) {
            GS_LOG_WARN("世界清单: cell 条目缺少整数 x/y，已跳过");
            continue;
        }
        if (xClamped || yClamped) {
            GS_LOG_WARN("世界清单: cell 坐标越界，已钳制到 (±{})", kWorldCellCoordLimit);
        }
        const CellCoord coord{x, y};
        if (!seen.insert(coord).second) {
            GS_LOG_WARN("世界清单: cell ({},{}) 重复，后者已跳过", coord.x, coord.y);
            continue;
        }

        WorldCellEntry entry;
        entry.coord = coord;

        const auto pkgIt = item.find("package");
        if (pkgIt != item.end() && pkgIt->is_string()) {
            std::string pkg = NormalizePackagePath(pkgIt->get<std::string>());
            if (IsSafePackagePath(pkg)) {
                entry.package = std::move(pkg);
            } else {
                GS_LOG_WARN("世界清单: cell ({},{}) 的 package 非法，回落默认路径", x, y);
                entry.package = DefaultPackagePath(coord);
            }
        } else {
            GS_LOG_WARN("世界清单: cell ({},{}) 缺少 package，回落默认路径", x, y);
            entry.package = DefaultPackagePath(coord);
        }

        // bbox：缺失/非法 → cell 网格覆盖区；min>max → 逐轴交换归一。
        entry.boundsMin = CellMinXZ(coord);
        entry.boundsMax = CellMaxXZ(coord);
        const auto bboxIt = item.find("bbox");
        if (bboxIt != item.end() && bboxIt->is_object()) {
            glm::vec2 bmin{0.0f, 0.0f};
            glm::vec2 bmax{0.0f, 0.0f};
            if (ReadVec2(*bboxIt, "min", bmin) && ReadVec2(*bboxIt, "max", bmax)) {
                if (bmin.x > bmax.x) {
                    GS_LOG_WARN("世界清单: cell ({},{}) 的 bbox min.x>max.x，已交换归一", x, y);
                    std::swap(bmin.x, bmax.x);
                }
                if (bmin.y > bmax.y) {
                    GS_LOG_WARN("世界清单: cell ({},{}) 的 bbox min.y>max.y，已交换归一", x, y);
                    std::swap(bmin.y, bmax.y);
                }
                entry.boundsMin = bmin;
                entry.boundsMax = bmax;
            } else {
                GS_LOG_WARN("世界清单: cell ({},{}) 的 bbox 非法，回落 cell 网格范围", x, y);
            }
        } else {
            GS_LOG_WARN("世界清单: cell ({},{}) 缺少 bbox，回落 cell 网格范围", x, y);
        }

        result.cells.push_back(std::move(entry));
    }

    out = std::move(result);
    return true;
}

bool WorldIndex::Load(const std::string& path, WorldIndex& out, std::string* error) {
    const auto text = FileSystem::ReadText(path);
    if (!text.has_value()) {
        GS_LOG_ERROR("世界清单加载失败: 无法读取 {}", path);
        if (error != nullptr) {
            *error = "文件读取失败";
        }
        return false;
    }
    if (!Parse(*text, out, error)) {
        return false; // 具体原因已由 Parse 记录
    }
    GS_LOG_INFO("世界清单已加载: {}（{} 个 cell，cellSize={:.1f}m）", path, out.cells.size(),
                out.cellSize);
    return true;
}

bool WorldIndex::Save(const std::string& path) const {
    if (!FileSystem::WriteText(path, ToJson())) {
        GS_LOG_ERROR("世界清单保存失败: {}", path);
        return false;
    }
    GS_LOG_INFO("世界清单已保存: {}（{} 个 cell）", path, cells.size());
    return true;
}

} // namespace gs
