#pragma once

// ---- WorldIndex（M16.1 .world 世界清单）-------------------------------------
// 常驻内存的 cell 索引表：世界名 + cell 网格尺度 + cell 条目（坐标 / 包路径 / XZ 包围盒）。
//
// 文件格式（JSON，UTF-8，2 空格缩进，人可读可 diff）：
//   {
//     "version": 1,
//     "cellSize": 16.0,
//     "name": "world_demo",
//     "cells": [
//       { "x": -4, "y": -4, "package": "cells/c_-4_-4.gsc",
//         "bbox": { "min": [-64.0, -64.0], "max": [-48.0, -48.0] } }
//     ]
//   }
//
// 读取规则（与计划书 §M16.1 1.2 对齐）：
//   - 版本（version）必须存在且 == kVersion，否则整份拒绝（不猜字段）；
//   - 根节点 / JSON 语法 / cells 缺失 → 报 ERROR 拒载，out 保持原样；
//   - 其余非法值「钳制 / 回落默认 + WARN」，不阻塞整份清单：
//       cellSize 缺失/非法/与 kWorldCellSize 不一致 → 钳制为 kWorldCellSize；
//       name 缺失/非字符串 → 空串；
//       cell 条目 x/y 缺失/非整数 → 跳过该条；越界整数 → 钳制到 ±kWorldCellCoordLimit；
//       重复坐标 → 只保留首条；package 为空/绝对路径/含 ".." → 回落默认 "cells/c_<x>_<y>.gsc"；
//       反斜杠统一为正斜杠、去前导 "./"；
//       bbox 缺失/非法/非有限 → 回落该 cell 的网格覆盖区；min > max → 交换归一；
//   - 写出确定性：cells 按 (y, x) 规范排序，字段固定顺序。

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "foundation/World/WorldLayout.h"

namespace gs {

struct WorldCellEntry {
    CellCoord coord{};
    std::string package;              // 相对 .world 所在目录的 .gsc 路径（正斜杠）
    glm::vec2 boundsMin{0.0f, 0.0f};  // XZ 包围盒最小角（世界米）
    glm::vec2 boundsMax{0.0f, 0.0f};  // XZ 包围盒最大角（世界米）
};

// 用默认包路径与 cell 网格覆盖区构造条目（生成工具/测试用）。
[[nodiscard]] WorldCellEntry MakeWorldCellEntry(const CellCoord& coord, std::string package = {});

struct WorldIndex {
    static constexpr int kVersion = 1;

    int version = kVersion;
    float cellSize = kWorldCellSize; // 解析后恒为 kWorldCellSize（格式校验用）
    std::string name;
    std::vector<WorldCellEntry> cells;

    [[nodiscard]] const WorldCellEntry* Find(const CellCoord& coord) const noexcept;
    [[nodiscard]] bool Contains(const CellCoord& coord) const noexcept {
        return Find(coord) != nullptr;
    }
    [[nodiscard]] usize CellCount() const noexcept { return cells.size(); }

    // 规范默认包路径："cells/c_<x>_<y>.gsc"（相对 .world 所在目录）。
    [[nodiscard]] static std::string DefaultPackagePath(const CellCoord& coord);

    // ---- JSON / 文件往返 ----
    // 写出规范 JSON 文本（排序 cells；末尾换行）。
    [[nodiscard]] std::string ToJson() const;

    // 解析 JSON 文本。失败（语法错 / 根非对象 / 版本不认识 / 缺 cells）返回 false：
    // 记录 GS_LOG_ERROR，写入 error（若非空），out 保持原样。
    [[nodiscard]] static bool Parse(std::string_view text, WorldIndex& out,
                                    std::string* error = nullptr);

    // 读 .world 文件（UTF-8 路径）。失败时记录 ERROR / 写 error，out 保持原状。
    [[nodiscard]] static bool Load(const std::string& path, WorldIndex& out,
                                   std::string* error = nullptr);

    // 写 .world 文件（UTF-8 路径，UTF-8 文本）。失败记 ERROR。
    [[nodiscard]] bool Save(const std::string& path) const;
};

} // namespace gs
