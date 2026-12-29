#pragma once

// ---- Terrain（R2 地形场景组件）-----------------------------------------------
// 场景中的「地形实体」：轻组件只存资产引用 + tile 矩形 + 格偏移，重数据在
// TerrainDataAsset（assets/terrains/<name>/terrain.json + c_<x>_<y>.bin）。
//
// 语义（计划书 §4）：
//   - assetPath：相对资源根的地形资产目录，如 "terrains/world_demo"（也接受绝对路径）；
//   - tileMin/tileMax：资产内 tile 矩形（含端，绝对格号，与 tile.cell 同口径）；
//   - gridOffset：整数格平移（i32），tile 世界坐标 = CellOrigin(tile.cell + gridOffset)；
//     等价于实体位置吸附 16 m 网格后的平移（Transform position = gridOffset * 16）；
//   - Transform：允许平移（吸附 16 m 网格 → gridOffset），旋转/缩放锁定（同 Unity）。
//
// 运行态（SampleHeight / IsResident / TileOf）由 TerrainSystem 在 Attach 后回填；
// 未绑定/未驻留返回 false / nullptr。组件不持有任何资产内存所有权。

#include <cmath>
#include <string>
#include <string_view>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include "framework/Component.h"
#include "framework/Entity.h"
#include "foundation/Terrain/TerrainTile.h"
#include "foundation/World/WorldLayout.h"

namespace gs {

// 地形实体 Transform 位置 ↔ gridOffset（D3/R2-H）：位置吸附 16 m 网格（XZ），Y 恒 0；
// 旋转/缩放锁定为单位值。世界坐标派生统一走 TileWorldOrigin(cell, gridOffset)。
[[nodiscard]] inline CellCoord TerrainOffsetFromPosition(const glm::vec3& position) noexcept {
    const long long ox = std::llround(static_cast<double>(position.x) / kWorldCellSize);
    const long long oy = std::llround(static_cast<double>(position.z) / kWorldCellSize);
    return CellCoord{static_cast<int>(ox), static_cast<int>(oy)};
}
[[nodiscard]] inline glm::vec3 TerrainPositionFromOffset(const CellCoord& offset) noexcept {
    return glm::vec3{static_cast<float>(offset.x) * kWorldCellSize, 0.0f,
                     static_cast<float>(offset.y) * kWorldCellSize};
}

class TerrainSystem;

class Terrain final : public Component {
public:
    static constexpr const char* kTypeName = "Terrain";

    std::string assetPath;             // 地形资产目录（相对资源根或绝对路径）
    CellCoord tileMin{0, 0};           // 覆盖 tile 矩形（含端，资产格号）
    CellCoord tileMax{0, 0};
    CellCoord gridOffset{0, 0};        // 平移格偏移（i32，初值 0）

    [[nodiscard]] std::string_view TypeName() const noexcept override { return kTypeName; }

    // ---- 序列化（{"asset":..,"min":[x,y],"max":[x,y],"off":[x,y]}）----
    void ToJson(nlohmann::json& out) const override;
    bool FromJson(const nlohmann::json& in) override;

    // ---- 矩形辅助 ----
    [[nodiscard]] bool IsCellInRange(const CellCoord& tile) const noexcept {
        return tile.x >= tileMin.x && tile.x <= tileMax.x && tile.y >= tileMin.y &&
               tile.y <= tileMax.y;
    }
    [[nodiscard]] int TilesX() const noexcept { return tileMax.x - tileMin.x + 1; }
    [[nodiscard]] int TilesY() const noexcept { return tileMax.y - tileMin.y + 1; }
    [[nodiscard]] int TileCount() const noexcept { return TilesX() * TilesY(); }

    // ---- 坐标派生（统一入口，默认 offset=0 与 CellOrigin 逐位一致）----
    [[nodiscard]] glm::vec3 TileWorldOrigin(const CellCoord& tile) const noexcept {
        return gs::TileWorldOrigin(tile, gridOffset);
    }
    // 世界 XZ → 资产 tile 格号（反算，含 offset）。
    [[nodiscard]] CellCoord WorldToTileCell(float worldX, float worldZ) const noexcept {
        return gs::WorldToTileCell(worldX, worldZ, gridOffset);
    }

    // ---- 运行态（转发 TerrainSystem；未绑定返回 false / nullptr）----
    [[nodiscard]] bool SampleHeight(float x, float z, float& out) const;
    [[nodiscard]] bool IsResident(const CellCoord& tile) const;
    [[nodiscard]] const TerrainTileData* TileOf(const CellCoord& tile) const;

    // ---- 运行态绑定（由 TerrainSystem 维护；不属于序列化字段）----
    void BindRuntime(TerrainSystem* system, EntityId owner) noexcept {
        m_System = system;
        m_Owner = owner;
    }
    void UnbindRuntime() noexcept {
        m_System = nullptr;
        m_Owner = EntityId{};
    }
    [[nodiscard]] TerrainSystem* RuntimeSystem() const noexcept { return m_System; }
    [[nodiscard]] EntityId OwnerEntity() const noexcept { return m_Owner; }

private:
    TerrainSystem* m_System = nullptr;
    EntityId m_Owner{};
};

} // namespace gs
