#include "editor/core/WorldGen.h"

#include <string>
#include <utility>

#include "core/Log.h"
#include "editor/core/WorldFileService.h"

namespace gs::editor {

bool GenerateWorldDemo(const std::string& sourceScenePath, const std::string& outDir,
                       WorldGenStats* stats, std::string* error) {
    const auto fail = [error](std::string message) {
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

    // M16.4：world_demo 与「场景打包为世界」共用同一打包流水（父子子树整体归位、
    // 地形 patch 切分、8×8 网格规则）。demo_lighting 的内容包围盒外扩后正好是
    // [-4,3]² 的 8×8 网格，产物与 M16.3 逐字节一致。
    WorldPackStats packStats;
    if (!PackSceneFileToWorld(sourceScenePath, "world_demo", outDir, &packStats, error,
                              /*requireTerrain=*/true)) {
        GS_LOG_ERROR("世界生成失败: {}", error != nullptr ? *error : std::string{});
        return false;
    }

    WorldGenStats outStats;
    outStats.cells = packStats.cells;
    outStats.terrainCells = packStats.terrainCells;
    outStats.entityCells = packStats.entityCells;
    outStats.entities = packStats.entities;
    outStats.packageBytes = packStats.packageBytes;
    if (stats != nullptr) {
        *stats = outStats;
    }
    GS_LOG_INFO("世界生成完成: {}/world_demo.world | {} cell（地形 {} / 实体 {}，写入实体 {} 个，包体 {} 字节）",
                outDir, outStats.cells, outStats.terrainCells, outStats.entityCells,
                outStats.entities, outStats.packageBytes);
    return true;
}

} // namespace gs::editor
