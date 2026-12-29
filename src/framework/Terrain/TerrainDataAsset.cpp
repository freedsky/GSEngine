#include "framework/Terrain/TerrainDataAsset.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "foundation/Terrain/TerrainCodec.h"
#include "platform/FileSystem.h"

namespace gs {
namespace {

using Json = nlohmann::json;

bool IsAbsolutePath(const std::string& path) {
    if (path.size() >= 2 && path[1] == ':') {
        return true;
    }
    return !path.empty() && (path.front() == '/' || path.front() == '\\');
}

std::string NormalizeSlashes(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    while (path.size() > 1 && path.back() == '/') {
        path.pop_back();
    }
    return path;
}

std::string JoinPath(const std::string& dir, const std::string& child) {
    if (dir.empty()) {
        return child;
    }
    if (dir.back() == '/' || dir.back() == '\\') {
        return dir + child;
    }
    return dir + "/" + child;
}

std::string TileFileName(const CellCoord& cell) {
    return "c_" + std::to_string(cell.x) + "_" + std::to_string(cell.y) + ".bin";
}

bool ReadCoordObject(const Json& obj, const char* key, CellCoord& out) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_object()) {
        return false;
    }
    const auto xIt = it->find("x");
    const auto yIt = it->find("y");
    if (xIt == it->end() || yIt == it->end() || !xIt->is_number_integer() ||
        !yIt->is_number_integer()) {
        return false;
    }
    const i64 x = xIt->get<i64>();
    const i64 y = yIt->get<i64>();
    const i64 limit = kWorldCellCoordLimit;
    if (x < -limit || x > limit || y < -limit || y > limit) {
        return false;
    }
    out = CellCoord{static_cast<int>(x), static_cast<int>(y)};
    return true;
}

} // namespace

std::string TerrainDataAsset::ResolveDir(const std::string& dir) {
    if (dir.empty()) {
        return {};
    }
    const std::string normalized = NormalizeSlashes(dir);
    if (IsAbsolutePath(normalized)) {
        return normalized;
    }
    const std::string resolved = AssetPaths::PathOf(normalized);
    return resolved.empty() ? normalized : NormalizeSlashes(resolved);
}

std::string TerrainDataAsset::TileBinPath(const std::string& dir, const CellCoord& cell) {
    return JoinPath(dir, TileFileName(cell));
}

TerrainTileData TerrainDataAsset::MakeFlatTile(const CellCoord& cell, float fillHeight,
                                               const TerrainTileData* style) {
    TerrainTileData tile;
    tile.cell = cell;
    if (style != nullptr) {
        tile.layers = style->layers;
        tile.layerCount = style->layerCount;
        tile.tint = style->tint;
        tile.receiveLight = style->receiveLight;
        // 平地统一权重口径：layer0 全权重（255），未用层 0。
        if (tile.layerCount > 0) {
            for (std::size_t v = 0; v < kTerrainTileHeightCount; ++v) {
                tile.weights[v * 4u] = 255;
            }
        }
    }
    tile.heights.fill(fillHeight);
    return tile;
}

bool TerrainDataAsset::Create(const std::string& dir, const std::string& name,
                              const CellCoord& tileMin, const CellCoord& tileMax,
                              float fillHeight, std::string* error,
                              const TerrainTileData* style) {
    const auto fail = [error](std::string message) {
        GS_LOG_ERROR("地形资产创建失败: {}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (error != nullptr) {
        error->clear();
    }
    if (dir.empty()) {
        return fail("目录为空");
    }
    if (name.empty()) {
        return fail("地形名为空");
    }
    if (tileMin.x > tileMax.x || tileMin.y > tileMax.y) {
        return fail("tile 范围非法");
    }
    const long long tilesX = static_cast<long long>(tileMax.x) - tileMin.x + 1;
    const long long tilesY = static_cast<long long>(tileMax.y) - tileMin.y + 1;
    if (tilesX <= 0 || tilesY <= 0 || tilesX > kTerrainMaxTilesPerAxis ||
        tilesY > kTerrainMaxTilesPerAxis) {
        return fail("tile 范围非法或超出单轴上限 " + std::to_string(kTerrainMaxTilesPerAxis));
    }
    if (!std::isfinite(fillHeight)) {
        return fail("初始高度非法");
    }
    const std::string resolved = ResolveDir(dir);
    const std::string metaPath = JoinPath(resolved, "terrain.json");
    if (FileSystem::Exists(metaPath)) {
        return fail("地形资产已存在: " + resolved);
    }
    if (!FileSystem::CreateDirectories(resolved)) {
        return fail("无法创建目录: " + resolved);
    }
    Json meta;
    meta["version"] = kTerrainAssetVersion;
    meta["name"] = name;
    meta["cellSize"] = kWorldCellSize;
    meta["tileMin"] = Json{{"x", tileMin.x}, {"y", tileMin.y}};
    meta["tileMax"] = Json{{"x", tileMax.x}, {"y", tileMax.y}};
    if (!FileSystem::WriteText(metaPath, meta.dump(2) + "\n")) {
        return fail("写入 terrain.json 失败: " + metaPath);
    }
    // 写出阶段任何失败都回滚（删除已写 tile 与 terrain.json），避免留下半成品资产
    // 让后续重试误判「资产已存在」。
    std::vector<std::string> written;
    const auto rollback = [&written, &metaPath]() {
        for (const std::string& done : written) {
            (void)FileSystem::RemoveFile(done);
        }
        (void)FileSystem::RemoveFile(metaPath);
    };
    for (int y = tileMin.y; y <= tileMax.y; ++y) {
        for (int x = tileMin.x; x <= tileMax.x; ++x) {
            const TerrainTileData tile = MakeFlatTile(CellCoord{x, y}, fillHeight, style);
            const std::vector<u8> bytes = EncodeTerrainTile(tile);
            if (bytes.empty()) {
                rollback();
                return fail("tile 编码失败: (" + std::to_string(x) + "," + std::to_string(y) + ")");
            }
            const std::string path = TileBinPath(resolved, CellCoord{x, y});
            if (!FileSystem::WriteText(
                    path, std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()))) {
                rollback();
                return fail("写入 tile 文件失败: " + path);
            }
            written.push_back(path);
        }
    }
    GS_LOG_INFO("地形资产已创建: {}（{}×{} tile，初始高度 {:.2f} m）", resolved, tilesX, tilesY,
                static_cast<double>(fillHeight));
    return true;
}

bool TerrainDataAsset::CreateWithTiles(const std::string& dir, const std::string& name,
                                       const std::vector<TerrainTileData>& tiles,
                                       std::string* error) {
    const auto fail = [error](std::string message) {
        GS_LOG_ERROR("地形资产创建失败: {}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (error != nullptr) {
        error->clear();
    }
    if (dir.empty()) {
        return fail("目录为空");
    }
    if (name.empty()) {
        return fail("地形名为空");
    }
    if (tiles.empty()) {
        return fail("没有可写入的 tile");
    }
    CellCoord tileMin = tiles.front().cell;
    CellCoord tileMax = tiles.front().cell;
    for (const TerrainTileData& tile : tiles) {
        tileMin.x = std::min(tileMin.x, tile.cell.x);
        tileMin.y = std::min(tileMin.y, tile.cell.y);
        tileMax.x = std::max(tileMax.x, tile.cell.x);
        tileMax.y = std::max(tileMax.y, tile.cell.y);
    }
    const long long tilesX = static_cast<long long>(tileMax.x) - tileMin.x + 1;
    const long long tilesY = static_cast<long long>(tileMax.y) - tileMin.y + 1;
    if (tilesX <= 0 || tilesY <= 0 || tilesX > kTerrainMaxTilesPerAxis ||
        tilesY > kTerrainMaxTilesPerAxis) {
        return fail("tile 范围非法或超出单轴上限 " + std::to_string(kTerrainMaxTilesPerAxis));
    }
    const std::string resolved = ResolveDir(dir);
    const std::string metaPath = JoinPath(resolved, "terrain.json");
    if (FileSystem::Exists(metaPath)) {
        return fail("地形资产已存在: " + resolved);
    }
    std::unordered_set<CellCoord, CellCoordHash> seen;
    seen.reserve(tiles.size() * 2u);
    for (const TerrainTileData& tile : tiles) {
        if (tile.cell.x < tileMin.x || tile.cell.x > tileMax.x || tile.cell.y < tileMin.y ||
            tile.cell.y > tileMax.y) {
            return fail("tile 坐标越界");
        }
        if (!seen.insert(tile.cell).second) {
            return fail("tile 坐标重复: (" + std::to_string(tile.cell.x) + "," +
                        std::to_string(tile.cell.y) + ")");
        }
    }
    if (!FileSystem::CreateDirectories(resolved)) {
        return fail("无法创建目录: " + resolved);
    }
    Json meta;
    meta["version"] = kTerrainAssetVersion;
    meta["name"] = name;
    meta["cellSize"] = kWorldCellSize;
    meta["tileMin"] = Json{{"x", tileMin.x}, {"y", tileMin.y}};
    meta["tileMax"] = Json{{"x", tileMax.x}, {"y", tileMax.y}};
    if (!FileSystem::WriteText(metaPath, meta.dump(2) + "\n")) {
        return fail("写入 terrain.json 失败: " + metaPath);
    }
    std::vector<std::string> written;
    const auto rollback = [&written, &metaPath]() {
        for (const std::string& done : written) {
            (void)FileSystem::RemoveFile(done);
        }
        (void)FileSystem::RemoveFile(metaPath);
    };
    for (const TerrainTileData& tile : tiles) {
        const std::vector<u8> bytes = EncodeTerrainTile(tile);
        if (bytes.empty()) {
            rollback();
            return fail("tile 编码失败: (" + std::to_string(tile.cell.x) + "," +
                        std::to_string(tile.cell.y) + ")");
        }
        const std::string path = TileBinPath(resolved, tile.cell);
        if (!FileSystem::WriteText(
                path, std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()))) {
            rollback();
            return fail("写入 tile 文件失败: " + path);
        }
        written.push_back(path);
    }
    GS_LOG_INFO("地形资产已创建: {}（{} tile，范围 ({},{})..({},{})）", resolved,
                static_cast<int>(tiles.size()), tileMin.x, tileMin.y, tileMax.x, tileMax.y);
    return true;
}

bool TerrainDataAsset::Load(const std::string& dir, std::string* error) {
    const auto fail = [this, error](std::string message) {
        GS_LOG_ERROR("地形资产加载失败: {}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        m_Loaded = false;
        m_Tiles.clear();
        m_Dirty.clear();
        m_Missing.clear();
        m_MetaDirty = false;
        return false;
    };
    if (error != nullptr) {
        error->clear();
    }
    m_Dir = ResolveDir(dir);
    m_Tiles.clear();
    m_Dirty.clear();
    m_Missing.clear();
    m_MetaDirty = false;
    m_Loaded = false;
    if (m_Dir.empty()) {
        return fail("资产目录为空");
    }
    const std::string metaPath = JoinPath(m_Dir, "terrain.json");
    const auto text = FileSystem::ReadText(metaPath);
    if (!text.has_value()) {
        return fail("读取 terrain.json 失败: " + metaPath);
    }
    const Json root = Json::parse(*text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return fail("terrain.json 不是合法 JSON 对象: " + metaPath);
    }
    TerrainAssetMeta meta;
    const auto versionIt = root.find("version");
    if (versionIt == root.end() || !versionIt->is_number_integer() ||
        versionIt->get<int>() != kTerrainAssetVersion) {
        return fail("terrain.json 版本不支持: " + metaPath);
    }
    const auto nameIt = root.find("name");
    if (nameIt != root.end() && nameIt->is_string()) {
        meta.name = nameIt->get<std::string>();
    }
    const auto cellSizeIt = root.find("cellSize");
    if (cellSizeIt != root.end()) {
        if (!cellSizeIt->is_number()) {
            return fail("terrain.json cellSize 非数字");
        }
        const float cellSize = cellSizeIt->get<float>();
        if (!(std::abs(cellSize - kWorldCellSize) < 1.0e-4f)) {
            return fail("terrain.json cellSize 与引擎口径 16 m 不一致");
        }
        meta.cellSize = kWorldCellSize;
    }
    if (!ReadCoordObject(root, "tileMin", meta.tileMin) ||
        !ReadCoordObject(root, "tileMax", meta.tileMax)) {
        return fail("terrain.json 缺少合法 tileMin/tileMax");
    }
    if (meta.tileMin.x > meta.tileMax.x || meta.tileMin.y > meta.tileMax.y) {
        return fail("terrain.json tile 范围非法（min > max）");
    }
    if (static_cast<long long>(meta.tileMax.x) - meta.tileMin.x + 1 > kTerrainMaxTilesPerAxis ||
        static_cast<long long>(meta.tileMax.y) - meta.tileMin.y + 1 > kTerrainMaxTilesPerAxis) {
        return fail("terrain.json tile 范围超出单轴上限 " +
                    std::to_string(kTerrainMaxTilesPerAxis));
    }
    m_Meta = std::move(meta);
    m_Loaded = true;
    return true;
}

bool TerrainDataAsset::IsInRange(const CellCoord& cell) const noexcept {
    return m_Loaded && cell.x >= m_Meta.tileMin.x && cell.x <= m_Meta.tileMax.x &&
           cell.y >= m_Meta.tileMin.y && cell.y <= m_Meta.tileMax.y;
}

int TerrainDataAsset::TileCount() const noexcept {
    if (!m_Loaded) {
        return 0;
    }
    return (m_Meta.tileMax.x - m_Meta.tileMin.x + 1) * (m_Meta.tileMax.y - m_Meta.tileMin.y + 1);
}

std::vector<CellCoord> TerrainDataAsset::AllTiles() const {
    std::vector<CellCoord> out;
    if (!m_Loaded) {
        return out;
    }
    out.reserve(static_cast<std::size_t>(TileCount()));
    for (int y = m_Meta.tileMin.y; y <= m_Meta.tileMax.y; ++y) {
        for (int x = m_Meta.tileMin.x; x <= m_Meta.tileMax.x; ++x) {
            out.push_back(CellCoord{x, y});
        }
    }
    return out;
}

bool TerrainDataAsset::SaveMeta(std::string* error) {
    const auto fail = [error](std::string message) {
        GS_LOG_ERROR("地形资产保存失败: {}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (!m_Loaded) {
        return fail("资产未加载");
    }
    if (!FileSystem::CreateDirectories(m_Dir)) {
        return fail("无法创建目录: " + m_Dir);
    }
    Json meta;
    meta["version"] = kTerrainAssetVersion;
    meta["name"] = m_Meta.name;
    meta["cellSize"] = kWorldCellSize;
    meta["tileMin"] = Json{{"x", m_Meta.tileMin.x}, {"y", m_Meta.tileMin.y}};
    meta["tileMax"] = Json{{"x", m_Meta.tileMax.x}, {"y", m_Meta.tileMax.y}};
    const std::string metaPath = JoinPath(m_Dir, "terrain.json");
    if (!FileSystem::WriteText(metaPath, meta.dump(2) + "\n")) {
        return fail("写入 terrain.json 失败: " + metaPath);
    }
    m_MetaDirty = false;
    return true;
}

bool TerrainDataAsset::SaveDirty(std::string* error) {
    const auto fail = [this, error](std::string message) {
        GS_LOG_ERROR("地形资产保存失败: {}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (!m_Loaded) {
        return fail("资产未加载");
    }
    if (error != nullptr) {
        error->clear();
    }
    if (m_MetaDirty) {
        if (!SaveMeta(error)) {
            return false;
        }
    }
    if (m_Dirty.empty()) {
        return true;
    }
    std::vector<CellCoord> written;
    for (const CellCoord& cell : m_Dirty) {
        const auto it = m_Tiles.find(cell);
        if (it == m_Tiles.end()) {
            return fail("脏 tile 不在缓存: (" + std::to_string(cell.x) + "," +
                        std::to_string(cell.y) + ")");
        }
        const std::vector<u8> bytes = EncodeTerrainTile(it->second);
        if (bytes.empty()) {
            return fail("tile 编码失败: (" + std::to_string(cell.x) + "," +
                        std::to_string(cell.y) + ")");
        }
        const std::string path = TileBinPath(m_Dir, cell);
        if (!FileSystem::WriteText(
                path, std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()))) {
            return fail("写入 tile 文件失败: " + path);
        }
        written.push_back(cell);
    }
    for (const CellCoord& cell : written) {
        m_Dirty.erase(cell);
    }
    return true;
}

const TerrainTileData* TerrainDataAsset::Tile(const CellCoord& cell) {
    if (!IsInRange(cell)) {
        return nullptr;
    }
    const auto cached = m_Tiles.find(cell);
    if (cached != m_Tiles.end()) {
        return &cached->second;
    }
    if (m_Missing.contains(cell)) {
        return nullptr;
    }
    const std::string path = TileBinPath(m_Dir, cell);
    const auto bytes = FileSystem::ReadBinary(path);
    if (!bytes.has_value()) {
        GS_LOG_ERROR("地形 tile 文件不可读: {}", path);
        m_Missing.insert(cell);
        return nullptr;
    }
    TerrainTileData tile;
    std::string decodeError;
    if (!DecodeTerrainTile(*bytes, tile, &decodeError)) {
        GS_LOG_ERROR("地形 tile 解码失败: {}（{}）", path,
                     decodeError.empty() ? std::string{"未知错误"} : decodeError);
        m_Missing.insert(cell);
        return nullptr;
    }
    if (tile.cell != cell) {
        GS_LOG_ERROR("地形 tile 坐标不符: 文件 {} 记录 ({},{})，期望 ({},{})", path, tile.cell.x,
                     tile.cell.y, cell.x, cell.y);
        m_Missing.insert(cell);
        return nullptr;
    }
    const auto [it, inserted] = m_Tiles.emplace(cell, std::move(tile));
    (void)inserted;
    return &it->second;
}

TerrainTileData* TerrainDataAsset::Edit(const CellCoord& cell) {
    const TerrainTileData* tile = Tile(cell);
    if (tile == nullptr) {
        return nullptr;
    }
    m_Dirty.insert(cell);
    return &m_Tiles.at(cell);
}

bool TerrainDataAsset::SetTile(const CellCoord& cell, TerrainTileData data) {
    if (!IsInRange(cell) || data.cell != cell) {
        return false;
    }
    m_Missing.erase(cell);
    m_Tiles[cell] = std::move(data);
    m_Dirty.insert(cell);
    return true;
}

bool TerrainDataAsset::InstallLoadedTile(const CellCoord& cell, TerrainTileData data) {
    if (!IsInRange(cell) || data.cell != cell) {
        return false;
    }
    m_Missing.erase(cell);
    m_Tiles[cell] = std::move(data);
    return true;
}

bool TerrainDataAsset::DropCachedTile(const CellCoord& cell) {
    if (m_Dirty.contains(cell)) {
        return false;
    }
    m_Missing.erase(cell);
    return m_Tiles.erase(cell) > 0u;
}

bool TerrainDataAsset::IsTileDirty(const CellCoord& cell) const {
    return m_Dirty.contains(cell);
}

std::vector<CellCoord> TerrainDataAsset::DirtyTiles() const {
    std::vector<CellCoord> out(m_Dirty.begin(), m_Dirty.end());
    std::sort(out.begin(), out.end());
    return out;
}

void TerrainDataAsset::MarkTileDirty(const CellCoord& cell) {
    if (IsInRange(cell)) {
        m_Dirty.insert(cell);
    }
}

bool TerrainDataAsset::HasTileFile(const CellCoord& cell) const {
    if (!m_Loaded || !IsInRange(cell)) {
        return false;
    }
    if (m_Tiles.contains(cell)) {
        return true;
    }
    return FileSystem::Exists(TileBinPath(m_Dir, cell));
}

bool TerrainDataAsset::EnsureRange(const CellCoord& min, const CellCoord& max, float fillHeight) {
    if (!m_Loaded || min.x > max.x || min.y > max.y || !std::isfinite(fillHeight)) {
        return false;
    }
    const CellCoord newMin{std::min(m_Meta.tileMin.x, min.x), std::min(m_Meta.tileMin.y, min.y)};
    const CellCoord newMax{std::max(m_Meta.tileMax.x, max.x), std::max(m_Meta.tileMax.y, max.y)};
    const CellCoord oldMin = m_Meta.tileMin;
    const CellCoord oldMax = m_Meta.tileMax;
    if (newMin == oldMin && newMax == oldMax) {
        return true;
    }
    const long long spanX = static_cast<long long>(newMax.x) - newMin.x + 1;
    const long long spanY = static_cast<long long>(newMax.y) - newMin.y + 1;
    if (spanX > kTerrainMaxTilesPerAxis || spanY > kTerrainMaxTilesPerAxis) {
        GS_LOG_WARN("地形资产扩容超出单轴上限 {} tile（请求 ({},{})..({},{})），已拒绝",
                    kTerrainMaxTilesPerAxis, min.x, min.y, max.x, max.y);
        return false;
    }
    m_Meta.tileMin = newMin;
    m_Meta.tileMax = newMax;
    m_MetaDirty = true;
    for (int y = newMin.y; y <= newMax.y; ++y) {
        for (int x = newMin.x; x <= newMax.x; ++x) {
            const CellCoord cell{x, y};
            const bool withinOld = x >= oldMin.x && x <= oldMax.x && y >= oldMin.y &&
                                   y <= oldMax.y;
            if (withinOld) {
                continue;
            }
            if (m_Tiles.contains(cell)) {
                continue;
            }
            if (FileSystem::Exists(TileBinPath(m_Dir, cell))) {
                m_Missing.erase(cell); // 已有文件：保持懒读
                continue;
            }
            m_Tiles[cell] = MakeFlatTile(cell, fillHeight);
            m_Dirty.insert(cell);
            m_Missing.erase(cell);
        }
    }
    return true;
}

} // namespace gs
