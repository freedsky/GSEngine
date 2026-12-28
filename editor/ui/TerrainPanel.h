#pragma once

#include <array>
#include <string>

namespace gs {
class WorldHost;
}

namespace gs::editor {

struct EditorContext;

// M17.3/M17.4 地形面板（视图 → 地形；进入世界模式自动打开，可关闭后从菜单重开）。
//
// 内容：
//   - 地形编辑开关 + 五笔刷（抬升/降低/平滑/压平/绘制层）、半径/强度/压平采样/绘制层 0..3；
//   - 4 层材质编辑（贴图路径 + uvScale，应用到全部驻留 tile）与 4 层上限提示；
//   - 16bit 灰度高度图导入（生成 16×16 tile 世界）；
//   - 悬停命中/覆盖/缺失/可用/stroke/脏 cell 状态。
//
// 只经 EditorContext 读写 TerrainEdit/WorldHost/TerrainSystem，不直接碰渲染后端。
class TerrainPanel {
public:
    void Draw(EditorContext& ctx);

private:
    const gs::WorldHost* m_SyncedHost = nullptr;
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
