#pragma once

// ---- WorldFileService（M16.4 场景↔世界打包流水）-----------------------------
// 把普通场景打包为世界目录（.world 清单 + cells/*.gsc），供编辑器「场景打包为世界」/
// 控制台 world.pack / 无头 --pack-world 共用。core 层：不依赖 imgui / 图形后端。
//
// 打包规则（计划书 §2.2 / §M16.4 4.1 / R2.3.4）：
//   - Terrain 组件实体（R2.3.4 新口径）：作为普通实体写入 ENTITIES 段；地形资产若已在资源根内
//     则引用（assetPath 保持资源根相对路径），否则复制到 <outDir>/terrains/<名>/ 并把实体
//     assetPath 改写为可解析路径（资源根相对或绝对）；资产覆盖的 tile 格（tile + gridOffset）
//     计入内容 cell；cell 包不写 TERRAIN 段；
//   - 无 Terrain 组件但存在旧「地形夹具」（首个 MeshRenderer primitive=terrain 且无 modelPath
//     的实体）→ 兼容旧 M16 口径：按 cell 切 patch 写 TERRAIN 段（旧世界回归用）；
//   - 其余实体按父子树整体归位：根实体按世界中心（XZ）定 cell，子实体跟随根所在 cell；
//     子的世界中心落在别的 cell 时「上浮」到根 cell 并逐个 WARN（crossCellMoved 计数）；
//   - cell 范围 = 内容 cell 包围盒每边外扩 2 cell；不足 8×8 时交替向两侧补齐到 8×8
//     （demo_choices/world_demo 均得到 [-4,3]² 的 8×8 网格，空 cell 也写合法空包）；
//   - 每 cell 一个 GSCP 包（TERRAIN 段 / ENTITIES 段 / 空包）；清单 cell 按 (y,x) 排序。
//   - 输出确定性：同一场景重复打包逐字节一致。

#include <string>
#include <vector>

namespace gs {
class Scene;
}

namespace gs::editor {

struct WorldPackStats {
    int cells = 0;         // 清单 cell 总数
    int terrainCells = 0;  // 含 TERRAIN 段的 cell 数（仅旧夹具口径；组件口径恒 0）
    int entityCells = 0;   // 含 ENTITIES 段的 cell 数
    int entities = 0;      // 写入 ENTITIES 段的实体总数
    int crossCellMoved = 0; // 因父子跨 cell 上浮而归位到根 cell 的实体数
    unsigned long long packageBytes = 0;
    int terrainEntities = 0;        // 写入 ENTITIES 段的 Terrain 组件实体数
    int terrainAssetsCopied = 0;    // 复制到 <outDir>/terrains/ 的地形资产数
    int terrainAssetsReferenced = 0; // 直接引用资源根内地形资产的数
};

// 打包已加载场景（会先 RefreshTransforms）。worldName 为空时回落 "world"。
// requireTerrain=true 时源场景必须有地形（Terrain 组件实体或旧地形夹具），否则失败。
// outDir 为文件系统路径（相对路径不离工作目录）。
[[nodiscard]] bool PackSceneToWorld(gs::Scene& scene, const std::string& worldName,
                                    const std::string& outDir, WorldPackStats* stats = nullptr,
                                    std::string* error = nullptr, bool requireTerrain = false);

// 读源场景再打包。sourceScenePath 可为相对资源根（scenes/xxx.scene）或绝对路径。
[[nodiscard]] bool PackSceneFileToWorld(const std::string& sourceScenePath,
                                        const std::string& worldName, const std::string& outDir,
                                        WorldPackStats* stats = nullptr,
                                        std::string* error = nullptr, bool requireTerrain = false);

// 场景文件名 → 默认世界名（去目录去扩展名；空/非法回落 "world"）。
[[nodiscard]] std::string DefaultWorldNameFromScene(const std::string& scenePath);

// 列出 assets/worlds/<目录>/*.world（相对 assets 根，正斜杠，按字典序去重）。
// 「打开世界」模态框与 ResolveWorldPath 的可用世界提示共用（modal 用全量，提示截前 8 个）。
[[nodiscard]] std::vector<std::string> ListWorlds();

// 解析世界清单路径（world.open / --world= 共用）：
//   - 绝对路径原样（须存在）；
//   - 相对路径依次尝试：输入本身（工作目录）、assets/<输入>、assets/<输入>.world、
//     assets/worlds/<名字>[.world]、assets/worlds/<去扩展名>/<原名>、
//     assets/<输入>/<同名>.world（如 "demo_models" / "demo_models.world" /
//     "worlds/demo_models" 都能解析到 assets/worlds/demo_models/demo_models.world）；
//   - 找不到时返回空串，error 给出可用世界清单列表（assets/worlds/*/*.world，最多 8 个）。
[[nodiscard]] std::string ResolveWorldPath(const std::string& input, std::string* error = nullptr);

} // namespace gs::editor
