#pragma once

// ---- WorldGen（M16.3 世界生成工具：world_demo 一键生成）----------------------
// 把源场景（默认 scenes/demo_lighting.scene）打成一个 8×8 cell（128 m，cell -4..3）的
// 验收世界 worlds/world_demo：
//   - 地形：TerrainFixture 512²/64 m 整幅网格按 16 m 切 patch → 16 个 TERRAIN 段
//     （覆盖夹具定义域对应 4×4 cell，x,y ∈ [-2,1]）；
//   - 实体：源场景里除「整幅地形夹具实体（MeshRenderer primitive=terrain）」外的全部实体，
//     按世界位置（XZ）归属 cell 写入各 cell 的 ENTITIES 段（复用 SceneSerializer 片段）；
//   - 其余 cell 写合法空包（0 段），清单 64 cell 全部有有效 .gsc。
//
// 输出（outDir 下）：
//   world_demo.world
//   cells/c_<x>_<y>.gsc   （x,y ∈ [-4,3]）
//
// 本文件不依赖 imgui / 图形后端（可在无窗口命令行直接跑）。

#include <cstdint>
#include <string>

namespace gs::editor {

struct WorldGenStats {
    int cells = 0;        // 清单 cell 数
    int terrainCells = 0; // 含 TERRAIN 段的 cell 数
    int entityCells = 0;  // 含 ENTITIES 段的 cell 数
    int entities = 0;     // 写入 ENTITIES 段的实体总数
    unsigned long long packageBytes = 0;
};

// 生成 world_demo 到 outDir（文件系统路径，目录不存在会创建）。
// sourceScenePath 可为相对资源根的路径（如 "scenes/demo_lighting.scene"）或绝对路径。
// 失败返回 false（记录 GS_LOG_ERROR，写 error），不留半成品保证不在本阶段强求（重跑覆盖）。
[[nodiscard]] bool GenerateWorldDemo(const std::string& sourceScenePath, const std::string& outDir,
                                     WorldGenStats* stats = nullptr, std::string* error = nullptr);

} // namespace gs::editor
