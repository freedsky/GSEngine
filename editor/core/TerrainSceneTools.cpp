#include "editor/core/TerrainSceneTools.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "foundation/Terrain/TerrainCodec.h"
#include "foundation/Terrain/TerrainTile.h"
#include "foundation/World/CellPackage.h"
#include "foundation/World/WorldIndex.h"
#include "framework/Terrain/TerrainDataAsset.h"
#include "platform/FileSystem.h"

namespace gs::editor {
namespace {

bool EndsWithNoCase(const std::string& text, const std::string& suffix) {
    if (text.size() < suffix.size()) {
        return false;
    }
    const std::size_t offset = text.size() - suffix.size();
    for (std::size_t i = 0; i < suffix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[offset + i])) !=
            std::tolower(static_cast<unsigned char>(suffix[i]))) {
            return false;
        }
    }
    return true;
}

std::string DirNameOf(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    if (slash == std::string::npos) {
        return {};
    }
    return path.substr(0, slash);
}

bool ScanWorldPackages(const std::string& worldPath, const WorldIndex& index,
                       bool& legacyTerrain, bool& terrainEntity, std::string& failReason) {
    legacyTerrain = false;
    terrainEntity = false;
    const std::string worldDir = DirNameOf(worldPath);
    for (const WorldCellEntry& entry : index.cells) {
        const std::string packagePath =
            worldDir.empty() ? entry.package : worldDir + "/" + entry.package;
        const auto bytes = FileSystem::ReadBinary(packagePath);
        if (!bytes.has_value()) {
            failReason = "读取 cell 包失败: " + packagePath;
            return false;
        }
        CellPackage package;
        if (!CellPackage::Decode(*bytes, package)) {
            failReason = "cell 包解码失败: " + packagePath;
            return false;
        }
        if (package.Find(CellSegmentType::Terrain) != nullptr) {
            legacyTerrain = true;
        }
        const CellSegment* entities = package.Find(CellSegmentType::Entities);
        if (entities != nullptr && !entities->payload.empty()) {
            const std::string text(entities->payload.begin(), entities->payload.end());
            const nlohmann::json root = nlohmann::json::parse(text, nullptr, false);
            if (root.is_discarded() || !root.is_object()) {
                continue; // 坏片段交由 WorldHost 挂载时报错；扫描只做能力探测
            }
            const auto itemsIt = root.find("entities");
            if (itemsIt == root.end() || !itemsIt->is_array()) {
                continue;
            }
            for (const nlohmann::json& item : *itemsIt) {
                if (!item.is_object()) {
                    continue;
                }
                const auto compsIt = item.find("components");
                if (compsIt == item.end() || !compsIt->is_array()) {
                    continue;
                }
                for (const nlohmann::json& comp : *compsIt) {
                    if (!comp.is_object()) {
                        continue;
                    }
                    const auto typeIt = comp.find("type");
                    if (typeIt != comp.end() && typeIt->is_string() &&
                        typeIt->get<std::string>() == "Terrain") {
                        terrainEntity = true;
                    }
                }
            }
        }
    }
    return true;
}

} // namespace

bool IsWorldFilePath(const std::string& path) {
    return EndsWithNoCase(path, ".world");
}

bool ExtractWorldTerrainAsset(const std::string& worldPath, const std::string& name,
                              const std::string& assetDir, TerrainMigrationResult* result,
                              std::string* error) {
    const auto fail = [error](std::string message) {
        GS_LOG_ERROR("旧包地形迁移失败: {}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (result != nullptr) {
        *result = TerrainMigrationResult{};
    }
    if (error != nullptr) {
        error->clear();
    }
    WorldIndex index;
    std::string parseError;
    if (!WorldIndex::Load(worldPath, index, &parseError)) {
        return fail("世界清单不可读: " + worldPath +
                    (parseError.empty() ? std::string{} : "（" + parseError + "）"));
    }
    const std::string dir = TerrainDataAsset::ResolveDir(assetDir);
    if (dir.empty()) {
        return fail("资产目录为空");
    }
    if (FileSystem::Exists(dir + "/terrain.json")) {
        if (result != nullptr) {
            result->assetExisted = true;
        }
        return true;
    }
    const std::string worldDir = DirNameOf(worldPath);
    std::vector<TerrainTileData> tiles;
    for (const WorldCellEntry& entry : index.cells) {
        const std::string packagePath =
            worldDir.empty() ? entry.package : worldDir + "/" + entry.package;
        const auto bytes = FileSystem::ReadBinary(packagePath);
        if (!bytes.has_value()) {
            return fail("读取 cell 包失败: " + packagePath);
        }
        CellPackage package;
        if (!CellPackage::Decode(*bytes, package)) {
            return fail("cell 包解码失败: " + packagePath);
        }
        const CellSegment* segment = package.Find(CellSegmentType::Terrain);
        if (segment == nullptr) {
            continue;
        }
        TerrainTileData tile;
        std::string decodeError;
        if (!DecodeTerrainTile(segment->payload, tile, &decodeError)) {
            return fail("TERRAIN 段解码失败（cell " + std::to_string(entry.coord.x) + "," +
                        std::to_string(entry.coord.y) + "）: " + decodeError);
        }
        if (tile.cell != entry.coord) {
            return fail("TERRAIN 段 cell 坐标与包不一致: (" + std::to_string(tile.cell.x) + "," +
                        std::to_string(tile.cell.y) + ") vs (" + std::to_string(entry.coord.x) +
                        "," + std::to_string(entry.coord.y) + ")");
        }
        tiles.push_back(std::move(tile));
    }
    if (tiles.empty()) {
        return true; // 纯实体世界：无地形可迁移，不建资产
    }
    std::string createError;
    if (!TerrainDataAsset::CreateWithTiles(dir, name, tiles, &createError)) {
        return fail(createError.empty() ? std::string{"写入地形资产失败"} : createError);
    }
    if (result != nullptr) {
        result->tiles = static_cast<int>(tiles.size());
        result->tileMin = tiles.front().cell;
        result->tileMax = tiles.front().cell;
        for (const TerrainTileData& tile : tiles) {
            result->tileMin.x = std::min(result->tileMin.x, tile.cell.x);
            result->tileMin.y = std::min(result->tileMin.y, tile.cell.y);
            result->tileMax.x = std::max(result->tileMax.x, tile.cell.x);
            result->tileMax.y = std::max(result->tileMax.y, tile.cell.y);
        }
    }
    GS_LOG_WARN("旧世界包地形已迁移: {} → {}（{} tile，保存后写新格式）", worldPath, dir,
                static_cast<int>(tiles.size()));
    return true;
}

bool PrepareWorldTerrainForOpen(const std::string& worldPath, const std::string& worldName,
                                WorldTerrainOpenInfo* info, std::string* error) {
    const auto fail = [error](std::string message) {
        GS_LOG_ERROR("世界地形准备失败: {}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (info != nullptr) {
        *info = WorldTerrainOpenInfo{};
    }
    if (error != nullptr) {
        error->clear();
    }
    WorldIndex index;
    std::string parseError;
    if (!WorldIndex::Load(worldPath, index, &parseError)) {
        return fail("世界清单不可读: " + worldPath +
                    (parseError.empty() ? std::string{} : "（" + parseError + "）"));
    }
    bool legacyTerrain = false;
    bool terrainEntity = false;
    std::string scanError;
    if (!ScanWorldPackages(worldPath, index, legacyTerrain, terrainEntity, scanError)) {
        return fail(scanError);
    }
    WorldTerrainOpenInfo out;
    out.legacyTerrainSegments = legacyTerrain;
    out.hasTerrainEntity = terrainEntity;
    // 新格式包（实体带 Terrain 组件）随 ENTITIES 流送加载，不再注入；旧包（仅 TERRAIN 段）
    // 迁移出资产后由调用方注入 1 个地形实体。
    if (legacyTerrain && !terrainEntity) {
        const std::string name = worldName.empty() ? std::string{"world"} : worldName;
        out.assetRel = "terrains/" + name;
        const std::string assetDir = TerrainDataAsset::ResolveDir(out.assetRel);
        if (assetDir.empty()) {
            return fail("资产目录为空: " + out.assetRel);
        }
        TerrainMigrationResult migration;
        std::string migrationError;
        if (!ExtractWorldTerrainAsset(worldPath, name, assetDir, &migration, &migrationError)) {
            return fail(migrationError.empty() ? std::string{"旧包地形迁移失败"} : migrationError);
        }
        if (migration.tiles > 0 || migration.assetExisted) {
            TerrainDataAsset probe;
            std::string loadError;
            if (!probe.Load(assetDir, &loadError)) {
                return fail("地形资产不可读: " + assetDir +
                            (loadError.empty() ? std::string{} : "（" + loadError + "）"));
            }
            out.tileMin = probe.Meta().tileMin;
            out.tileMax = probe.Meta().tileMax;
            out.hasTerrainAsset = true;
            out.injectTerrainEntity = true;
            out.migratedTiles = migration.tiles;
        }
    }
    if (info != nullptr) {
        *info = out;
    }
    return true;
}

} // namespace gs::editor
