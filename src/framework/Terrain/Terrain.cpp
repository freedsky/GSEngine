#include "framework/Terrain/Terrain.h"

#include <algorithm>
#include <string>

#include "core/Log.h"
#include "framework/Terrain/TerrainSystem.h"

namespace gs {
namespace {

bool ReadIntPair(const nlohmann::json& in, const char* key, CellCoord& out, bool& present) {
    present = false;
    const auto it = in.find(key);
    if (it == in.end()) {
        return true; // 缺字段保留默认
    }
    if (!it->is_array() || it->size() != 2 || !(*it)[0].is_number_integer() ||
        !(*it)[1].is_number_integer()) {
        return false;
    }
    const i64 x = (*it)[0].get<i64>();
    const i64 y = (*it)[1].get<i64>();
    const i64 limit = kWorldCellCoordLimit;
    if (x < -limit || x > limit || y < -limit || y > limit) {
        return false;
    }
    out.x = static_cast<int>(x);
    out.y = static_cast<int>(y);
    present = true;
    return true;
}

bool IsValidAssetPath(const std::string& path) {
    if (path.empty() || path.size() > 1024) {
        return false;
    }
    if (path.find("..") != std::string::npos) {
        return false;
    }
    return true;
}

} // namespace

void Terrain::ToJson(nlohmann::json& out) const {
    out["asset"] = assetPath;
    out["min"] = nlohmann::json::array({tileMin.x, tileMin.y});
    out["max"] = nlohmann::json::array({tileMax.x, tileMax.y});
    out["off"] = nlohmann::json::array({gridOffset.x, gridOffset.y});
}

bool Terrain::FromJson(const nlohmann::json& in) {
    if (!in.is_object()) {
        return false;
    }
    Terrain next;
    const auto assetIt = in.find("asset");
    if (assetIt != in.end()) {
        if (!assetIt->is_string()) {
            return false;
        }
        std::string asset = assetIt->get<std::string>();
        std::replace(asset.begin(), asset.end(), '\\', '/');
        while (!asset.empty() && asset.back() == '/') {
            asset.pop_back();
        }
        if (!IsValidAssetPath(asset)) {
            GS_LOG_WARN("Terrain: 组件 asset 路径非法，已跳过");
            return false;
        }
        next.assetPath = std::move(asset);
    } else {
        return false; // 无资产引用的 Terrain 组件没有意义
    }

    bool hasMin = false;
    bool hasMax = false;
    bool hasOff = false;
    if (!ReadIntPair(in, "min", next.tileMin, hasMin) ||
        !ReadIntPair(in, "max", next.tileMax, hasMax) ||
        !ReadIntPair(in, "off", next.gridOffset, hasOff)) {
        return false;
    }
    if (!hasMin && hasMax) {
        next.tileMin = next.tileMax;
    }
    if (hasMin && !hasMax) {
        next.tileMax = next.tileMin;
    }
    if (next.tileMin.x > next.tileMax.x || next.tileMin.y > next.tileMax.y) {
        GS_LOG_WARN("Terrain: 组件 tile 矩形非法 min=({},{}) max=({},{})，已跳过",
                    next.tileMin.x, next.tileMin.y, next.tileMax.x, next.tileMax.y);
        return false;
    }
    if (static_cast<long long>(next.tileMax.x) - next.tileMin.x + 1 > kTerrainMaxTilesPerAxis ||
        static_cast<long long>(next.tileMax.y) - next.tileMin.y + 1 > kTerrainMaxTilesPerAxis) {
        GS_LOG_WARN("Terrain: 组件 tile 矩形过大（单轴上限 {}），已跳过", kTerrainMaxTilesPerAxis);
        return false;
    }
    assetPath = std::move(next.assetPath);
    tileMin = next.tileMin;
    tileMax = next.tileMax;
    gridOffset = next.gridOffset;
    return true;
}

bool Terrain::SampleHeight(float x, float z, float& out) const {
    if (m_System == nullptr) {
        return false;
    }
    return m_System->SampleHeightFor(*this, x, z, out);
}

bool Terrain::IsResident(const CellCoord& tile) const {
    if (m_System == nullptr) {
        return false;
    }
    return m_System->IsTileResident(*this, tile);
}

const TerrainTileData* Terrain::TileOf(const CellCoord& tile) const {
    if (m_System == nullptr) {
        return nullptr;
    }
    return m_System->TileOf(*this, tile);
}

} // namespace gs
