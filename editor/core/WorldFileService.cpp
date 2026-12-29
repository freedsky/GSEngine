#include "editor/core/WorldFileService.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "assets/AssetPaths.h"
#include "core/Log.h"
#include "foundation/Terrain/TerrainCodec.h"
#include "foundation/Terrain/TerrainTile.h"
#include "foundation/TerrainFixture.h"
#include "foundation/World/CellPackage.h"
#include "foundation/World/WorldIndex.h"
#include "foundation/World/WorldLayout.h"
#include "framework/Entity.h"
#include "framework/MeshRenderer.h"
#include "framework/Scene.h"
#include "framework/SceneSerializer.h"
#include "framework/Terrain/Terrain.h"
#include "framework/Terrain/TerrainDataAsset.h"
#include "platform/FileSystem.h"

namespace gs::editor {
namespace {

bool IsAbsolutePath(const std::string& path) {
    if (path.empty()) {
        return false;
    }
    if (path[0] == '/' || path[0] == '\\') {
        return true;
    }
    return path.size() >= 2 && path[1] == ':';
}

std::string ResolveAssetPath(const std::string& path) {
    if (path.empty() || IsAbsolutePath(path)) {
        return path;
    }
    return AssetPaths::PathOf(path);
}

std::string TrimWhitespace(std::string text) {
    const std::string::size_type first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const std::string::size_type last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

std::string StripQuotes(std::string text) {
    if (text.size() >= 2 && ((text.front() == '"' && text.back() == '"') ||
                             (text.front() == '\'' && text.back() == '\''))) {
        return text.substr(1, text.size() - 2);
    }
    return text;
}

std::string FileNameOf(std::string path) {
    while (!path.empty() && (path.back() == '/' || path.back() == '\\')) {
        path.pop_back();
    }
    const std::string::size_type slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool EndsWithWorldExt(const std::string& name) {
    return name.size() >= 6 && name.compare(name.size() - 6, 6, ".world") == 0;
}

std::filesystem::path PathFromUtf8(const std::string& text) {
    const std::u8string utf8(reinterpret_cast<const char8_t*>(text.data()), text.size());
    return std::filesystem::path(utf8);
}

std::string PathToUtf8(const std::filesystem::path& path) {
    const std::u8string utf8 = path.u8string();
    return std::string(utf8.begin(), utf8.end());
}

// 提示用：可用世界列表最多列 8 个（模态框直接调 ListWorlds 拿全量）。
std::vector<std::string> ListWorldCandidates() {
    std::vector<std::string> out = ListWorlds();
    if (out.size() > 8) {
        out.resize(8);
    }
    return out;
}


// 资产目录名（组件 assetPath 的末段，净化后作为复制目标目录名）。
std::string TerrainAssetBaseName(const std::string& assetPath, const std::string& fallback) {
    std::string text = assetPath;
    std::replace(text.begin(), text.end(), '\\', '/');
    while (!text.empty() && text.back() == '/') {
        text.pop_back();
    }
    const std::size_t slash = text.find_last_of('/');
    if (slash != std::string::npos) {
        text = text.substr(slash + 1);
    }
    std::string name;
    for (const char ch : text) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        name.push_back(ok ? ch : '_');
    }
    while (!name.empty() && name.front() == '_') {
        name.erase(name.begin());
    }
    if (name.empty()) {
        name = fallback.empty() ? std::string{"terrain"} : fallback;
    }
    return name;
}

// dir 在资源根内 → 返回相对资源根的通用斜杠路径（如 worlds/world_demo/terrains/x）；
// 不在资源根内/资源根不可用 → 空串。
std::string RelativeToAssetRoot(const std::string& dir) {
    const auto rootOpt = AssetPaths::AssetsRoot();
    if (!rootOpt || rootOpt->empty() || dir.empty()) {
        return {};
    }
    std::error_code ec;
    const std::filesystem::path rootAbs = std::filesystem::weakly_canonical(PathFromUtf8(*rootOpt), ec);
    if (ec) {
        return {};
    }
    const std::filesystem::path dirAbs = std::filesystem::weakly_canonical(PathFromUtf8(dir), ec);
    if (ec) {
        return {};
    }
    const std::filesystem::path rel = dirAbs.lexically_relative(rootAbs);
    if (rel.empty()) {
        return {};
    }
    std::string text = PathToUtf8(rel);
    std::replace(text.begin(), text.end(), '\\', '/');
    if (text.empty() || text == "." || text.rfind("..", 0) == 0) {
        return {};
    }
    return text;
}

std::string AbsoluteGenericPath(const std::string& path) {
    std::error_code ec;
    const std::filesystem::path abs = std::filesystem::absolute(PathFromUtf8(path), ec);
    if (ec) {
        return path;
    }
    std::string text = PathToUtf8(abs.lexically_normal());
    std::replace(text.begin(), text.end(), '\\', '/');
    return text;
}

// 复制地形资产目录（terrain.json + 所有 *.bin；目标已存在时先清掉旧文件保证确定性）。
bool CopyTerrainAssetDir(const std::string& srcDir, const std::string& destDir,
                         std::string& failReason) {
    const auto entries = FileSystem::ListDirectory(srcDir);
    if (!entries.has_value()) {
        failReason = "无法列出地形资产目录: " + srcDir;
        return false;
    }
    if (!FileSystem::CreateDirectories(destDir)) {
        failReason = "无法创建地形资产目录: " + destDir;
        return false;
    }
    if (const auto stale = FileSystem::ListDirectory(destDir)) {
        for (const FileSystem::DirEntry& entry : *stale) {
            if (!entry.isDirectory) {
                (void)FileSystem::RemoveFile(destDir + "/" + entry.name);
            }
        }
    }
    for (const FileSystem::DirEntry& entry : *entries) {
        if (entry.isDirectory) {
            continue;
        }
        const bool wanted = entry.name == "terrain.json" ||
                            (entry.name.size() > 4 &&
                             entry.name.compare(entry.name.size() - 4, 4, ".bin") == 0);
        if (!wanted) {
            continue;
        }
        const auto bytes = FileSystem::ReadBinary(srcDir + "/" + entry.name);
        if (!bytes.has_value()) {
            failReason = "读取地形资产文件失败: " + srcDir + "/" + entry.name;
            return false;
        }
        if (!FileSystem::WriteText(destDir + "/" + entry.name,
                                   std::string(reinterpret_cast<const char*>(bytes->data()),
                                               bytes->size()))) {
            failReason = "写入地形资产文件失败: " + destDir + "/" + entry.name;
            return false;
        }
    }
    if (!FileSystem::Exists(destDir + "/terrain.json")) {
        failReason = "源地形资产缺少 terrain.json: " + srcDir;
        return false;
    }
    return true;
}

} // namespace

std::vector<std::string> ListWorlds() {
    std::vector<std::string> out;
    const auto root = AssetPaths::AssetsRoot();
    if (!root || root->empty()) {
        return out;
    }
    std::error_code error;
    const std::filesystem::path worldsDir = PathFromUtf8(*root) / "worlds";
    if (!std::filesystem::is_directory(worldsDir, error) || error) {
        return out;
    }
    for (std::filesystem::directory_iterator it(worldsDir, error), end;
         !error && it != end; it.increment(error)) {
        if (!it->is_directory(error) || error) {
            error.clear();
            continue;
        }
        const std::string dirName = PathToUtf8(it->path().filename());
        for (std::filesystem::directory_iterator fileIt(it->path(), error), fileEnd;
             !error && fileIt != fileEnd; fileIt.increment(error)) {
            if (!fileIt->is_regular_file(error) || error) {
                error.clear();
                continue;
            }
            const std::string fileName = PathToUtf8(fileIt->path().filename());
            if (EndsWithWorldExt(fileName)) {
                out.push_back("worlds/" + dirName + "/" + fileName);
            }
        }
        error.clear();
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::string DefaultWorldNameFromScene(const std::string& scenePath) {
    std::string name = scenePath;
    const std::string::size_type slash = name.find_last_of("/\\");
    if (slash != std::string::npos) {
        name.erase(0, slash + 1);
    }
    const std::string::size_type dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        name.erase(dot);
    }
    if (name.empty()) {
        return "world";
    }
    return name;
}

std::string ResolveWorldPath(const std::string& input, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    std::string raw = TrimWhitespace(StripQuotes(TrimWhitespace(input)));
    if (raw.empty()) {
        if (error != nullptr) {
            *error = "世界清单路径为空";
        }
        return {};
    }
    for (char& c : raw) {
        if (c == '\\') {
            c = '/';
        }
    }
    const auto fail = [&](std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return std::string{};
    };

    auto existsFile = [](const std::string& path) {
        std::error_code ec;
        if (path.empty() || !FileSystem::Exists(path)) {
            return false;
        }
        // 目录不算（例如把 worlds/demo_models 当文件传入时由后续候选补 .world）。
        return !std::filesystem::is_directory(PathFromUtf8(path), ec) || ec;
    };

    if (IsAbsolutePath(raw)) {
        if (existsFile(raw)) {
            return raw;
        }
        return fail("未找到世界清单: " + raw + "（需为 .world 文件的完整路径）");
    }

    const auto root = AssetPaths::AssetsRoot();
    std::vector<std::string> candidates;
    const auto add = [&candidates](std::string path) {
        if (path.empty()) {
            return;
        }
        for (char& c : path) {
            if (c == '\\') {
                c = '/';
            }
        }
        while (path.size() > 1 && path.front() == '/') {
            path.erase(path.begin());
        }
        if (std::find(candidates.begin(), candidates.end(), path) == candidates.end()) {
            candidates.push_back(std::move(path));
        }
    };
    const auto addAsset = [&](const std::string& relative) {
        if (root && !root->empty() && !relative.empty()) {
            std::string path = *root;
            if (path.back() != '/') {
                path.push_back('/');
            }
            path += relative;
            add(std::move(path));
        }
    };

    std::string trimmed = raw;
    while (trimmed.size() > 1 && trimmed.back() == '/') {
        trimmed.pop_back();
    }
    const std::string baseName = FileNameOf(trimmed);
    const std::string stem =
        EndsWithWorldExt(baseName) ? baseName.substr(0, baseName.size() - 6) : baseName;

    // 1) 相对工作目录 / assets 根的直接路径（worlds/demo_models/demo_models.world）。
    add(raw);
    addAsset(raw);
    if (!EndsWithWorldExt(baseName)) {
        add(raw + ".world");
        addAsset(raw + ".world");
    }
    // 2) 按世界名查找：demo_models / demo_models.world → assets/worlds/demo_models/demo_models.world；
    //    worlds/demo_models → assets/worlds/demo_models/demo_models.world。
    if (!baseName.empty()) {
        addAsset("worlds/" + baseName);
        if (!EndsWithWorldExt(baseName)) {
            addAsset("worlds/" + baseName + ".world");
        }
        if (!stem.empty()) {
            addAsset("worlds/" + baseName + "/" + stem + ".world");
            addAsset("worlds/" + baseName + "/" + baseName);
            addAsset("worlds/" + stem + "/" + stem + ".world");
            add(trimmed + "/" + stem + ".world");
            addAsset(trimmed + "/" + stem + ".world");
        }
    }

    for (const std::string& candidate : candidates) {
        if (existsFile(candidate)) {
            return candidate;
        }
    }

    std::string message = "未找到世界清单: " + raw;
    const std::vector<std::string> available = ListWorldCandidates();
    if (!available.empty()) {
        message += "（可用: ";
        for (std::size_t i = 0; i < available.size(); ++i) {
            if (i != 0) {
                message += " / ";
            }
            message += available[i];
        }
        message += "）";
    }
    return fail(std::move(message));
}

bool PackSceneToWorld(Scene& scene, const std::string& worldName, const std::string& outDir,
                      WorldPackStats* stats, std::string* error, bool requireTerrain) {
    const auto fail = [error](std::string message) {
        GS_LOG_ERROR("世界打包失败: {}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (error != nullptr) {
        error->clear();
    }
    if (outDir.empty()) {
        return fail("输出目录为空");
    }
    const std::string resolvedName = worldName.empty() ? std::string{"world"} : worldName;

    scene.RefreshTransforms();

    std::unordered_map<const Transform*, Entity*> owners;
    owners.reserve(scene.EntityCount() * 2 + 1);
    std::vector<Entity*> entities;
    scene.ForEachEntity([&](Entity& entity) {
        owners.emplace(&entity.transform, &entity);
        entities.push_back(&entity);
    });
    const auto byOrder = [](const Entity* a, const Entity* b) {
        if (a->order != b->order) {
            return a->order < b->order;
        }
        return a->id.index < b->id.index;
    };
    std::sort(entities.begin(), entities.end(), byOrder);

    // 1) 分类：
    //    - 带 Terrain 组件的实体（R2.3.4）：普通实体写入 ENTITIES（资产引用/复制随世界）；
    //    - 旧「地形夹具」（MeshRenderer primitive=terrain 且无 modelPath）：仅当场景没有任何
    //      Terrain 组件时按 M16 旧口径采样写 TERRAIN 段（兼容旧世界/旧回归用例）；
    //    - 世界内部实体（world_cell/terrain_chunk/world_terrain）不参与打包。
    std::string terrainTexturePath;
    glm::vec4 terrainTint{0.42f, 0.5f, 0.33f, 1.0f};
    bool terrainReceiveLight = true;
    bool terrainFixtureFound = false;
    std::vector<Entity*> ordinary;
    std::vector<Entity*> terrainEntities;
    for (Entity* entity : entities) {
        if (entity->tag == "world_cell" || entity->tag == "terrain_chunk" ||
            entity->tag == "world_terrain") {
            continue;
        }
        if (Terrain* terrain = entity->Get<Terrain>()) {
            (void)terrain;
            terrainEntities.push_back(entity);
            ordinary.push_back(entity);
            continue;
        }
        const MeshRenderer* mesh = entity->Get<MeshRenderer>();
        if (mesh != nullptr && mesh->modelPath.empty() &&
            mesh->primitive == MeshRenderer::Primitive::Terrain) {
            if (!terrainFixtureFound) {
                terrainFixtureFound = true;
                terrainTexturePath = mesh->texturePath;
                terrainTint = mesh->color;
                terrainReceiveLight = mesh->receiveLight;
            }
            continue;
        }
        ordinary.push_back(entity);
    }
    const bool componentTerrain = !terrainEntities.empty();
    const bool legacyFixtureTerrain = terrainFixtureFound && !componentTerrain;
    if (requireTerrain && !componentTerrain && !terrainFixtureFound) {
        return fail("源场景缺少地形数据（Terrain 组件实体或旧地形夹具）");
    }
    if (ordinary.empty() && !legacyFixtureTerrain) {
        return fail("场景为空，无可打包内容（没有可写入 ENTITIES 的实体，也没有地形）");
    }

    // 1.5) Terrain 组件资产：资源根内资产直接引用；根外资产复制到 <outDir>/terrains/<名>/。
    //      每个唯一 assetPath 一份计划；实体写出时把 assetPath 临时改写为打包后路径。
    std::map<std::string, std::string> packedAssetPath; // 原 assetPath（归一）→ 打包后路径
    int terrainAssetsCopied = 0;
    int terrainAssetsReferenced = 0;
    const auto normalizeAssetKey = [](std::string path) {
        std::replace(path.begin(), path.end(), '\\', '/');
        while (path.size() > 1 && path.back() == '/') {
            path.pop_back();
        }
        return path;
    };
    if (componentTerrain) {
        std::set<std::string> takenNames;
        for (Entity* entity : terrainEntities) {
            const std::string key = normalizeAssetKey(entity->Get<Terrain>()->assetPath);
            if (packedAssetPath.contains(key)) {
                continue;
            }
            if (key.empty()) {
                return fail("Terrain 实体 '" + entity->name + "' 的 asset 路径为空");
            }
            const std::string srcDir = TerrainDataAsset::ResolveDir(key);
            if (srcDir.empty() || !FileSystem::Exists(srcDir + "/terrain.json")) {
                return fail("地形资产目录不存在: " + key +
                            (srcDir.empty() ? std::string{} : "（" + srcDir + "）"));
            }
            {
                TerrainDataAsset probe;
                std::string loadError;
                if (!probe.Load(srcDir, &loadError)) {
                    return fail("地形资产不可读: " + key +
                                (loadError.empty() ? std::string{} : "（" + loadError + "）"));
                }
            }
            const std::string underRoot = RelativeToAssetRoot(srcDir);
            if (!underRoot.empty()) {
                packedAssetPath.emplace(key, underRoot); // 引用资源根内已有资产（不复制）
                ++terrainAssetsReferenced;
                continue;
            }
            // 资源根外：复制到世界目录旁，输出自包含。
            const std::string base = TerrainAssetBaseName(key, resolvedName);
            std::string name = base;
            int suffix = 2;
            while (takenNames.contains(name)) {
                name = base + "_" + std::to_string(suffix++);
            }
            takenNames.insert(name);
            const std::string destDir = outDir + "/terrains/" + name;
            std::string copyError;
            if (!CopyTerrainAssetDir(srcDir, destDir, copyError)) {
                return fail(copyError);
            }
            const std::string rel = RelativeToAssetRoot(destDir);
            const std::string packedRef = !rel.empty() ? rel : AbsoluteGenericPath(destDir);
            packedAssetPath.emplace(key, packedRef);
            ++terrainAssetsCopied;
            GS_LOG_INFO("世界打包: 地形资产 {} → {}（引用为 {}）", srcDir, destDir, packedRef);
        }
    }

    // 2) 父子子树整体归位：根实体世界中心定 cell；子实体跟随根，世界中心跨 cell 时上浮 + WARN。
    //    带 Terrain 组件的实体额外把其覆盖的全部世界格（tile + gridOffset）计入内容 cell。
    std::map<CellCoord, std::vector<EntityId>> cellEntities;
    std::set<CellCoord> contentCells;
    int crossCellMoved = 0;
    for (Entity* entity : ordinary) {
        const Entity* root = entity;
        while (const Transform* parent = root->transform.GetParent()) {
            const auto it = owners.find(parent);
            if (it == owners.end() || it->second == nullptr) {
                break;
            }
            root = it->second;
        }
        const CellCoord rootCell =
            WorldToCell(const_cast<Transform&>(root->transform).WorldPosition3D());
        const CellCoord ownCell =
            WorldToCell(const_cast<Transform&>(entity->transform).WorldPosition3D());
        if (entity->transform.GetParent() != nullptr && ownCell != rootCell) {
            ++crossCellMoved;
            GS_LOG_WARN(
                "世界打包: 实体 '{}' 世界中心 cell ({},{}) 与父子树根 '{}' 的 cell ({},{}) 不同，"
                "已按子树整体上浮归位到 ({},{})",
                entity->name, ownCell.x, ownCell.y, root->name, rootCell.x, rootCell.y, rootCell.x,
                rootCell.y);
        }
        cellEntities[rootCell].push_back(entity->id);
        contentCells.insert(rootCell);
        if (const Terrain* terrain = entity->Get<Terrain>()) {
            for (int ty = terrain->tileMin.y; ty <= terrain->tileMax.y; ++ty) {
                for (int tx = terrain->tileMin.x; tx <= terrain->tileMax.x; ++tx) {
                    contentCells.insert(OffsetCell(CellCoord{tx, ty}, terrain->gridOffset));
                }
            }
        }
    }

    // 3) 旧口径兼容：无 Terrain 组件、仅地形夹具 → 按 1 m 步长采样各 cell 高度写 TERRAIN 段。
    std::map<CellCoord, TerrainTileData> tileByCell;
    if (legacyFixtureTerrain) {
        const int cellsPerAxis =
            static_cast<int>(std::lround(kTerrainWorldExtent / kWorldCellSize));
        const int minCell = -(cellsPerAxis / 2);
        for (int cellY = minCell; cellY < minCell + cellsPerAxis; ++cellY) {
            for (int cellX = minCell; cellX < minCell + cellsPerAxis; ++cellX) {
                const CellCoord coord{cellX, cellY};
                TerrainTileData tile;
                tile.cell = coord;
                tile.layerCount = 1;
                tile.layers[0].texturePath = terrainTexturePath;
                tile.layers[0].uvScale = 8.0f;
                for (int i = 1; i < 4; ++i) {
                    tile.layers[i].texturePath.clear();
                    tile.layers[i].uvScale = 0.0f;
                }
                tile.tint = terrainTint;
                tile.receiveLight = terrainReceiveLight;
                const glm::vec3 origin = CellOrigin(coord);
                for (int row = 0; row < kTerrainTileGrid; ++row) {
                    const float z = origin.z + static_cast<float>(row) * kTerrainVertexPitch;
                    for (int col = 0; col < kTerrainTileGrid; ++col) {
                        const float x = origin.x + static_cast<float>(col) * kTerrainVertexPitch;
                        const usize index =
                            static_cast<usize>(row) * static_cast<usize>(kTerrainTileGrid) +
                            static_cast<usize>(col);
                        tile.heights[index] = TerrainHeight(x, z);
                        tile.weights[index * 4u] = 255;
                    }
                }
                tileByCell[coord] = std::move(tile);
                contentCells.insert(coord);
            }
        }
        if (tileByCell.empty()) {
            return fail("地形 tile 生成失败");
        }
    }

    // 4) cell 范围：内容包围盒外扩 2 cell；不足 8×8 交替两侧补齐。
    if (contentCells.empty()) {
        contentCells.insert(CellCoord{0, 0});
    }
    int minX = contentCells.begin()->x;
    int maxX = minX;
    int minY = contentCells.begin()->y;
    int maxY = minY;
    for (const CellCoord& coord : contentCells) {
        minX = std::min(minX, coord.x);
        maxX = std::max(maxX, coord.x);
        minY = std::min(minY, coord.y);
        maxY = std::max(maxY, coord.y);
    }
    constexpr int kPadding = 2;
    constexpr int kMinSide = 8;
    minX -= kPadding;
    maxX += kPadding;
    minY -= kPadding;
    maxY += kPadding;
    while (maxX - minX + 1 < kMinSide) {
        --minX;
        if (maxX - minX + 1 < kMinSide) {
            ++maxX;
        }
    }
    while (maxY - minY + 1 < kMinSide) {
        --minY;
        if (maxY - minY + 1 < kMinSide) {
            ++maxY;
        }
    }

    // 5) 写包 + 清单（与 M16.3 WorldGen 同格式）。
    const std::string cellsDir = outDir + "/cells";
    if (!FileSystem::CreateDirectories(cellsDir)) {
        return fail("无法创建输出目录: " + cellsDir);
    }

    // Terrain 实体写出前临时改写 assetPath 为打包后路径（无论成败都恢复原值）。
    struct AssetPathRewrite {
        std::vector<std::pair<Terrain*, std::string>> saved;
        void Apply(Scene& scene, const std::vector<Entity*>& list,
                   const std::map<std::string, std::string>& map) {
            for (Entity* entity : list) {
                Terrain* terrain = entity->Get<Terrain>();
                if (terrain == nullptr) {
                    continue;
                }
                std::string key = terrain->assetPath;
                std::replace(key.begin(), key.end(), '\\', '/');
                while (key.size() > 1 && key.back() == '/') {
                    key.pop_back();
                }
                const auto it = map.find(key);
                if (it == map.end()) {
                    continue;
                }
                saved.emplace_back(terrain, terrain->assetPath);
                terrain->assetPath = it->second;
            }
        }
        ~AssetPathRewrite() {
            for (auto& [terrain, original] : saved) {
                if (terrain != nullptr) {
                    terrain->assetPath = original;
                }
            }
        }
    } rewrite;
    rewrite.Apply(scene, terrainEntities, packedAssetPath);

    WorldPackStats outStats;
    outStats.terrainEntities = static_cast<int>(terrainEntities.size());
    outStats.terrainAssetsCopied = terrainAssetsCopied;
    outStats.terrainAssetsReferenced = terrainAssetsReferenced;
    WorldIndex index;
    index.name = resolvedName;
    for (int y = minY; y <= maxY; ++y) {
        for (int x = minX; x <= maxX; ++x) {
            const CellCoord coord{x, y};
            CellPackage package;
            package.coord = coord;
            package.boundsMin = CellMinXZ(coord);
            package.boundsMax = CellMaxXZ(coord);

            const auto tileIt = tileByCell.find(coord);
            if (tileIt != tileByCell.end()) {
                std::vector<u8> terrainBytes = EncodeTerrainTile(tileIt->second);
                if (terrainBytes.empty()) {
                    return fail("TERRAIN 段编码失败: cell (" + std::to_string(x) + "," +
                                std::to_string(y) + ")");
                }
                package.SetSegment(CellSegmentType::Terrain, std::move(terrainBytes));
                ++outStats.terrainCells;
            }

            const auto entitiesIt = cellEntities.find(coord);
            if (entitiesIt != cellEntities.end() && !entitiesIt->second.empty()) {
                const std::string fragment =
                    SceneSerializer::SaveEntityFragment(scene, entitiesIt->second);
                package.SetSegment(CellSegmentType::Entities,
                                   std::vector<u8>(fragment.begin(), fragment.end()));
                ++outStats.entityCells;
                outStats.entities += static_cast<int>(entitiesIt->second.size());
            }

            const std::vector<u8> encoded = package.Encode();
            if (encoded.empty()) {
                return fail("GSCP 包编码失败: cell (" + std::to_string(x) + "," +
                            std::to_string(y) + ")");
            }
            const std::string relative = WorldIndex::DefaultPackagePath(coord);
            if (!FileSystem::WriteText(
                    outDir + "/" + relative,
                    std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size()))) {
                return fail("写入 cell 包失败: " + outDir + "/" + relative);
            }
            index.cells.push_back(MakeWorldCellEntry(coord, relative));
            ++outStats.cells;
            outStats.packageBytes += encoded.size();
        }
    }

    const std::string indexPath = outDir + "/" + resolvedName + ".world";
    if (!index.Save(indexPath)) {
        return fail("写入世界清单失败: " + indexPath);
    }
    outStats.crossCellMoved = crossCellMoved;
    if (stats != nullptr) {
        *stats = outStats;
    }
    GS_LOG_INFO(
        "世界打包完成: {} | {} cell（地形 {} / 实体 {}，写入实体 {} 个含地形实体 {} 个，"
        "地形资产复制 {} / 引用 {}，跨 cell 上浮 {}，包体 {} 字节）",
        indexPath, outStats.cells, outStats.terrainCells, outStats.entityCells, outStats.entities,
        outStats.terrainEntities, outStats.terrainAssetsCopied, outStats.terrainAssetsReferenced,
        outStats.crossCellMoved, outStats.packageBytes);
    return true;
}

bool PackSceneFileToWorld(const std::string& sourceScenePath, const std::string& worldName,
                          const std::string& outDir, WorldPackStats* stats, std::string* error,
                          bool requireTerrain) {
    const auto fail = [error](std::string message) {
        GS_LOG_ERROR("世界打包失败: {}", message);
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    if (error != nullptr) {
        error->clear();
    }
    const std::string sceneFull = ResolveAssetPath(sourceScenePath);
    if (sceneFull.empty()) {
        return fail("无法解析源场景路径: " + sourceScenePath);
    }
    Scene scene;
    if (!SceneSerializer::Load(scene, sceneFull)) {
        return fail("源场景加载失败: " + sourceScenePath);
    }
    return PackSceneToWorld(scene, worldName.empty() ? DefaultWorldNameFromScene(sourceScenePath)
                                                     : worldName,
                            outDir, stats, error, requireTerrain);
}

} // namespace gs::editor
