#pragma once

#include <array>
#include <string>

#include "framework/Entity.h"

namespace gs {
class TerrainDataAsset;
}

namespace gs::editor {

struct EditorContext;

// R2.4 地形面板（视图 → 地形；只在选中带 Terrain 组件的实体时可用，笔刷目标即该组件）。
//
// 内容：
//   - 地形编辑开关 + 五笔刷（抬升/降低/平滑/压平/绘制层）、半径/强度/压平采样/绘制层 0..3；
//   - 4 层材质编辑（贴图路径 + uvScale，应用到当前地形资产全部 tile）与 4 层上限提示；
//   - 16bit 灰度高度图导入（生成 16×16 tile 世界）；
//   - 悬停命中/覆盖/缺失/可用/stroke/脏 tile 状态。
//
// 只经 EditorContext 读写 TerrainEdit/TerrainSystem/当前选中实体的 Terrain 组件，不直接碰渲染后端。
class TerrainPanel {
public:
    void Draw(EditorContext& ctx);

private:
    EntityId m_SyncedTerrain{};
    const gs::TerrainDataAsset* m_SyncedAsset = nullptr;
    bool m_LayerSynced = false;
    std::array<std::string, 4> m_LayerPaths{};
    std::array<float, 4> m_LayerUvScales{8.0f, 8.0f, 8.0f, 8.0f};
    std::string m_LayerStatus;

    std::string m_HeightmapPath = "textures/terrain/heightmap_256.png";
    std::string m_ImportWorldName = "heightmap_world";
    std::string m_ImportLayer0 = "textures/terrain/checker_a.png";
    std::string m_ImportLayer1 = "textures/terrain/checker_b.png";
    float m_ImportHeightScale = 16.0f;
    std::string m_ImportStatus;
};

} // namespace gs::editor
