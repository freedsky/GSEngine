#pragma once

// ---- CellPackage（M16.1 GSCP v1 cell 包格式）--------------------------------
// 纯字节编解码，不做文件 IO（IO 归 M16.2 CellIO / M16.4 保存流水）。
//
// 文件布局（little-endian，所有偏移为文件绝对偏移）：
//
//   头（36 字节）:
//     [ 0.. 4)  char  magic    "GSCP"
//     [ 4.. 6)  u16   version  1
//     [ 6.. 7)  u8    compress 0（预留：M16 恒 0；非 0 拒载）
//     [ 7.. 8)  u8    reserved 0（必须为 0）
//     [ 8..12)  i32   cellX    cell 网格 x（= 世界 X 轴格号）
//     [12..16)  i32   cellY    cell 网格 y（= 世界 Z 轴格号）
//     [16..20)  f32   bboxMinX   ↖ XZ 包围盒（世界坐标，米）
//     [20..24)  f32   bboxMinZ   │（与 .world 清单 bbox 同口径）
//     [24..28)  f32   bboxMaxX   │
//     [28..32)  f32   bboxMaxZ   ↙
//     [32..36)  u32   segmentCount（≤ kMaxSegments = 64）
//
//   段表（每项 16 字节，紧接头后）:
//     [+0..+2)  u16 type    段类型（CellSegmentType；同类至多一段）
//     [+2..+4)  u16 flags   预留，必须为 0
//     [+4..+8)  u32 offset  负载起始绝对偏移（≥ 段表末尾）
//     [+8..+12) u32 size    负载字节数（可 0：允许空段）
//     [+12..+16) u32 reserved 预留，必须为 0
//
//   负载区：各段负载按类型升序依次存放，每段起始按 4 字节对齐（填充字节为 0）。
//
// 段类型：
//   Entities = 1  ENTITIES 段：SceneSerializer 实体片段 JSON（UTF-8，version 2），由上层解析
//   Terrain  = 2  TERRAIN 段：地形 patch 数据（M16.3 定稿，本阶段只搬运字节）
//   Lightmap = 3  预留（M19 烘焙），本阶段只搬运字节
//   Probes   = 4  预留（M19 烘焙），本阶段只搬运字节
//
// 解码规则：任何结构/边界/类型/重复段/非有限 bbox 异常 → 返回 false（记录 GS_LOG_ERROR，
// 写 error），out 保持原样；绝不越界读、不抛异常。编码确定性：同一 CellPackage 两次 Encode
// 逐字节相同；Decode 后再 Encode 与原字节一致（规范编码）。

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "core/Types.h"
#include "foundation/World/WorldLayout.h"

namespace gs {

enum class CellSegmentType : u16 {
    Entities = 1, // 实体段（SceneSerializer 实体片段 JSON）
    Terrain = 2,  // 地形段（M16.3 定稿）
    Lightmap = 3, // 预留（M19）
    Probes = 4,   // 预留（M19）
};

// 是否为当前版本认识的段类型（1..4）。
[[nodiscard]] constexpr bool IsKnownCellSegmentType(u16 raw) noexcept {
    return raw >= static_cast<u16>(CellSegmentType::Entities) &&
           raw <= static_cast<u16>(CellSegmentType::Probes);
}

// 段类型名（日志/调试用）。
[[nodiscard]] constexpr const char* CellSegmentTypeName(CellSegmentType type) noexcept {
    switch (type) {
        case CellSegmentType::Entities: return "ENTITIES";
        case CellSegmentType::Terrain: return "TERRAIN";
        case CellSegmentType::Lightmap: return "LIGHTMAP";
        case CellSegmentType::Probes: return "PROBES";
    }
    return "UNKNOWN";
}

struct CellSegment {
    CellSegmentType type = CellSegmentType::Entities;
    std::vector<u8> payload;
};

struct CellPackage {
    static constexpr u16 kVersion = 1;
    static constexpr u8 kCompressNone = 0;
    static constexpr usize kMagicSize = 4;
    static constexpr usize kHeaderSize = 36;
    static constexpr usize kSegmentEntrySize = 16;
    static constexpr u16 kMaxSegments = 64;

    CellCoord coord{};
    glm::vec2 boundsMin{0.0f, 0.0f}; // XZ 包围盒最小角
    glm::vec2 boundsMax{0.0f, 0.0f}; // XZ 包围盒最大角
    std::vector<CellSegment> segments;

    [[nodiscard]] const CellSegment* Find(CellSegmentType type) const noexcept;
    [[nodiscard]] CellSegment* Find(CellSegmentType type) noexcept;

    // 设置/覆盖某类型段负载（同类型只保留一份）。
    void SetSegment(CellSegmentType type, std::vector<u8> payload);

    // 编码为规范字节流（段按类型升序、负载 4 字节对齐）。
    // 段数超上限或总大小超 4 GiB 时记录 GS_LOG_ERROR 并返回空 vector。
    [[nodiscard]] std::vector<u8> Encode() const;

    // 解码。失败返回 false，记录 GS_LOG_ERROR 并写 error（若非空），out 保持原样。
    [[nodiscard]] static bool Decode(const u8* data, usize size, CellPackage& out,
                                     std::string* error = nullptr);
    [[nodiscard]] static bool Decode(const std::vector<u8>& bytes, CellPackage& out,
                                     std::string* error = nullptr);
};

} // namespace gs
