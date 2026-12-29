#pragma once

// ---- TerrainSceneTools（R2.3/R2.4 地形资产与旧包迁移工具）----------------------
// core 层纯逻辑（不依赖 imgui / 图形后端），供编辑器动作、控制台命令与无头自测共用：
//   - ExtractWorldTerrainAsset：扫描旧世界包全部 cell 的 TERRAIN 段，原字节解码后写出
//     assets/terrains/<name>/ 资产（terrain.json + c_<x>_<y>.bin）；已存在资产时只报告不覆盖；
//   - PrepareWorldTerrainForOpen：打开世界前的统一地形准备（扫描旧包 TERRAIN 段/新包
//     Terrain 实体 → 旧包迁移出资产并给出「需注入地形实体」标记；新格式包实体随流送加载）；
//   - IsWorldFilePath：按扩展名识别 .world（大小写不敏感）。

#include <string>
#include <vector>

#include "foundation/World/WorldLayout.h"

namespace gs {
struct TerrainTileData;
}

namespace gs::editor {

struct TerrainMigrationResult {
    bool assetExisted = false; // terrain.json 已存在 → 未抽取
    int tiles = 0;             // 本次抽取并写入的 tile 数
    CellCoord tileMin{0, 0};
    CellCoord tileMax{0, 0};
};

// 旧包迁移：worldPath 为 .world 绝对路径（内部再 Load WorldIndex 校验）；
// assetDir 为地形资产目录（可相对 assets/ 或绝对）；name 写入 terrain.json。
// 无 TERRAIN 段 → 成功返回 true 且 tiles=0（不创建资产）。解码失败 / IO 失败返回 false。
[[nodiscard]] bool ExtractWorldTerrainAsset(const std::string& worldPath,
                                            const std::string& name,
                                            const std::string& assetDir,
                                            TerrainMigrationResult* result = nullptr,
                                            std::string* error = nullptr);

// 打开世界的统一地形准备结果（R2.3/R2.4）。
struct WorldTerrainOpenInfo {
    bool legacyTerrainSegments = false; // 任一 cell 含旧 TERRAIN 段
    bool hasTerrainEntity = false;      // 任一 cell 的 ENTITIES 段含 Terrain 组件实体（新格式）
    bool injectTerrainEntity = false;   // 旧包且无地形实体 → 调用方在空场景里注入 1 个地形实体
    bool hasTerrainAsset = false;       // injectTerrainEntity 为真时资产可读
    std::string assetRel;               // 资产目录（相对 assets/，terrains/<worldName>）
    CellCoord tileMin{0, 0};
    CellCoord tileMax{0, 0};
    int migratedTiles = 0; // 本次新抽取写入的 tile 数（0 = 复用已有资产/未迁移）
};

// 扫描世界包 + 旧包迁移（规则）：
//   - 有 Terrain 实体（新格式包）→ 不注入（实体随 ENTITIES 流送加载，组件自带 assetPath）；
//   - 有 TERRAIN 段且无 Terrain 实体（旧包）→ 资产 terrains/<worldName>（已有则复用，否则抽取）
//     + injectTerrainEntity=true；
//   - 两者皆无 → 纯实体世界，无地形。
[[nodiscard]] bool PrepareWorldTerrainForOpen(const std::string& worldPath,
                                              const std::string& worldName,
                                              WorldTerrainOpenInfo* info = nullptr,
                                              std::string* error = nullptr);

// 路径扩展名是否为 .world（大小写不敏感）。
[[nodiscard]] bool IsWorldFilePath(const std::string& path);

} // namespace gs::editor
